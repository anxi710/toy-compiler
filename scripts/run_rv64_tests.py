"""Compile, assemble, link and execute freestanding RV64IM regression cases."""

from __future__ import annotations

import argparse
import ctypes as ct
import ctypes.util
import shutil
import struct
import subprocess
import tempfile
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

from run_tests import COMPILER, ROOT

try:
    import unicorn
    from unicorn import riscv_const as rv
except ImportError:
    unicorn = None


TRAP = "ebreak"
REF = "pointer to caller stack"


@dataclass
class Case:
    name: str
    source: str | Path
    expected: int | tuple | str | None = None
    args: tuple = ()
    entry: str = "probe"


def cases():
    fixtures = ROOT / "test"
    yield Case("all_in_one", fixtures / "all_in_one.rs", 20, entry="main0")
    for name, args in [("8-1", ()), ("8-2", ((7, 8, 9),)), ("9-1", ()),
                       ("9-2", ((7, 8),)), ("redefine", (3, (7, 8)))]:
        yield Case(name, fixtures / f"{name}.rs", None, args, "main")
    for fn in ("foo1", "foo2"):
        yield Case(f"6-2/{fn}", fixtures / "6-2.rs", entry=fn)

    minimum = -(2**31)
    for expr, arg, result in [
        ("17 - x", 5, 12), ("30 / x", 6, 5),
        ("x + 2047", 10, 2057), ("x - 2048", 10, -2038),
        ("x + 2048", 10, 2058), ("x - 2049", 10, -2039),
        ("x + 1", 2147483647, minimum), ("x - 1", minimum, 2147483647),
        ("x * 3", 2147483647, 2147483645), ("42 / x", 0, -1),
        ("x / (0 - 1)", minimum, minimum),
        ("x % 0", -17, -17), ("x % 1", -7, 0), ("x % -1", minimum, 0),
        ("x % 5", -17, -2), ("17 % x", -5, 2), ("0 % x", 0, 0),
        ("x % 7 * 2 / 3 + 1", 11, 3), ("x * 2 % 7", 5, 3),
        ("-x", minimum, minimum), ("--x", -7, -7), ("2 * -x + (-x)", 7, -21),
        ("-x * 2 % 5", 9, -3),
    ]:
        yield Case(expr, f"fn probe(x: i32) -> i32 {{ {expr} }}", result, (arg,))
    for expr, result in [
        ("-2147483648", minimum), ("--2147483648", minimum),
        ("-2147483648 % -1", 0), ("-17 % 0", -17), ("-17 % -5", -2),
    ]:
        yield Case(expr, f"fn probe() -> i32 {{ {expr} }}", result)
    yield Case("dynamic remainder", "fn probe(x: i32, y: i32) -> i32 { x % y }",
               minimum, (minimum, 0))
    yield Case("negate dereference", "fn probe(b: &i32) -> i32 { -*b }", -37, (REF,))
    yield Case("negate projection", "fn probe() -> i32 { -[(3, 7)][0].1 }", -7)
    yield Case("constant not", "fn probe() -> bool { !false }", 1)
    yield Case("not dereference", "fn probe(b: bool) -> bool { !*&b }", 0, (1,))
    yield Case("logical precedence", """
        fn probe(x: i32) -> bool { x == 7 || x % 2 == 1 && !!false }
        """, 1, (7,))
    for flag, expected in [(0, 2), (1, 101)]:
        yield Case(f"short-circuit calls {flag}", """
            fn probe(b: bool) -> i32 {
                let mut n = 0;
                let left = b && touch(&mut n, 1);
                let right = b || touch(&mut n, 2);
                if left && right { n = n + 100; }
                n
            }
            fn touch(n: &mut i32, digit: i32) -> bool {
                *n = *n * 10 + digit;
                true
            }""", expected, (flag,))
    yield Case("short-circuit bounds", """
        fn probe(i: i32) -> bool {
            let a = [4, 5];
            !(i < 2 && a[i] == 4) && (i >= 2 || a[i] == 5)
        }""", 1, (2,))
    yield Case("constant short circuit", """
        fn probe() -> bool {
            let a = [true];
            false && a[1] || true || a[2]
        }""", 1)
    yield Case("short-circuit blocks", """
        fn probe(b: bool) -> i32 {
            let mut x = 0;
            b && { x = 1; true };
            b || { x = 2; false };
            loop { x == 2 && { break x; true }; break 0; }
        }""", 2, (0,))
    yield Case("logical loop guards", """
        fn probe(n: i32) -> i32 {
            let mut sum = 0;
            for i in 0..n {
                let mut j = 0;
                while j < i && (j < 2 || i == 3) {
                    if i % 2 == 1 && !(j == 1 || j == 3) { sum = sum + i; }
                    j = j + 1;
                }
            }
            loop { if n == 0 || sum > 0 && n > 0 { break sum; } }
        }""", 7, (5,))
    yield Case("constant-left comparison", "fn probe(x: i32) -> bool { 5 < x }", 1, (6,))
    yield Case("bool branches", """
        fn probe(a: bool, b: bool) -> bool {
            if a == b { return false; }
            a != b
        }""", 1, (1, 0))

    # Keep all bindings live together, even after propagation.
    indices = range(32)
    scalars = "".join(f"let v{i} = x + {i};" for i in indices)
    total = " + ".join(f"v{i}" for i in indices)
    yield Case("scalar spills", f"fn probe(x: i32) -> i32 {{ {scalars} {total} }}", 592, (3,))
    flags = "".join(f"let b{i} = x < {i};" for i in indices)
    count = "".join(f"if b{i} {{ n = n + {i}; }}" for i in indices)
    yield Case("bool spills", f"fn probe(x: i32) -> i32 {{ {flags} let mut n = 0; {count} n }}",
               sum(range(18, 32)), (17,))

    yield Case("recursion", """
        fn probe(n: i32) -> i32 {
            if n < 2 { return n; }
            probe(n - 1) + probe(n - 2)
        }""", 55, (10,))
    for n in (10, 11):
        yield Case(f"mutual recursion {n}", """
            fn is_even(n: i32) -> bool { n == 0 || is_odd(n - 1) }
            fn is_odd(n: i32) -> bool { n != 0 && is_even(n - 1) }
            """, int(n % 2 == 0), (n,), "is_even")
    yield Case("forward aggregate return", """
        fn probe(x: i32) -> (i32, i32) { pair(x) }
        fn pair(n: i32) -> (i32, i32) { (n + 1, -n) }
        """, (8, -7), (7,))
    yield Case("nested loops", """
        fn probe() -> i32 {
            let mut n = 0;
            for i in 0..4 {
                let mut j = 0;
                while j < 4 {
                    j = j + 1;
                    if j == 2 { continue; }
                    n = n + i * j;
                }
            }
            loop { break n }
        }""", 48)
    yield Case("swap", """
        fn f(a: i32, b: i32) -> i32 { a * 10 + b }
        fn probe(a: i32, b: i32) -> i32 { f(b, a) }""", 73, (3, 7))

    params = ", ".join(f"x{i}: i32" for i in range(1, 13))
    terms = " + ".join(f"x{i} * {i}" for i in range(1, 13))
    many = f"fn many({params}) -> (i32, i32) {{ ({terms}, x8 - x12) }}"
    yield Case("stack args", f"fn probe({params}) -> i32 {{ {terms} }}", 650, tuple(range(1, 13)))
    yield Case("stack args and sret", many, (650, -4), tuple(range(1, 13)), "many")
    yield Case("outgoing stack args", many + """
        fn probe() -> i32 {
            let a = many(1,2,3,4,5,6,7,8,9,10,11,12);
            a.0 + a.1
        }""", 646)
    large = ",".join(map(str, range(540)))
    yield Case("large frame", f"""
        fn probe(i: i32) -> i32 {{
            let mut a = [{large}];
            a[i] = a[i] + 3;
            a[539]
        }}""", 542, (539,))
    yield Case("nested aggregates", """
        fn change(mut a: [([i32; 2], i32); 2], i: i32) -> i32 {
            a[i].0[i] = a[0].1 + 10;
            a[i].0[i]
        }
        fn probe(i: i32) -> i32 {
            let a = [([2, 3], 4), ([5, 6], 7)];
            let n = change(a, i);
            n + a[i].0[i]
        }""", 20, (1,))
    yield Case("singleton sret", "fn probe(x: i32) -> (i32,) { (x,) }", (43,), (43,))
    yield Case("array sret", "fn probe(x: i32) -> [i32; 2] { [x, x + 1] }", (7, 8), (7,))

    yield Case("scalar alias across calls", """
        fn update(x: &mut i32) { *x = *x * 2; }
        fn probe(mut x: i32) -> i32 {
            let old = x;
            { let r = &mut x; *r = *r + 1; }
            update(&mut x);
            old * 100 + x
        }""", 410, (4,))
    yield Case("bool ref", """
        fn probe(mut b: bool) -> bool {
            { let r = &mut b; *r = *r == false; }
            b
        }""", 0, (1,))
    yield Case("nested shared refs", """
        fn id(p: &i32) -> &i32 { p }
        fn probe(x: i32) -> i32 { let r = id(&x); let p: &&i32 = &r; **p }
        """, 13, (13,))
    yield Case("nested mutable refs", """
        fn probe(mut x: i32) -> i32 {
            let mut p = &mut x;
            let rr = &mut p;
            **rr = 31;
            **rr
        }""", 31, (3,))
    yield Case("ref tuple and array returns", """
        fn pair(a: &i32, b: &i32) -> (&i32, &i32) { (b, a) }
        fn array(a: &i32, b: &i32) -> [&i32; 2] { [a, b] }
        fn probe(x: i32, y: i32) -> i32 {
            let p = pair(&x, &y);
            let a = array(p.0, p.1);
            *a[0] * 10 + *a[1]
        }""", 83, (3, 8))
    yield Case("aligned sret", "fn probe(x: &i32) -> (i32, &i32) { (*x, x) }",
               (37, REF), (REF,))
    yield Case("pointer array sret", "fn probe(x: &i32) -> [&i32; 2] { [x, x] }",
               (REF, REF), (REF,))
    yield Case("aligned tuples", """
        fn left(x: &i32) -> (i32, &i32) { (4, x) }
        fn right(x: &i32) -> (&i32, i32) { (x, 7) }
        fn probe(i: i32) -> i32 {
            let a = 3;
            let b = 6;
            let u = [left(&a), left(&b)];
            let v = [right(&b), right(&a)];
            u[i].0 + *u[i].1 * 10 + *v[i].0 + v[i].1
        }""", 74, (1,))
    yield Case("tuple projection", """
        fn probe() -> i32 {
            let mut t = (7, 9);
            let r = &mut t;
            (*r).0 = 1;
            let p = &(*r).0;
            *p
        }""", 1)
    yield Case("array projection", """
        fn probe(i: i32) -> i32 {
            let mut a = [7, 9];
            let r = &mut a;
            (*r)[i] = 2;
            let p = &mut (*r)[i];
            *p = *p + 10;
            *p
        }""", 12, (1,))
    yield Case("nested projection", """
        fn probe(i: i32, x: i32) -> i32 {
            let mut a = [(1, 2), (3, 4)];
            { let mut r = &mut a; let rr = &mut r; (**rr)[i].1 = x; }
            a[1].1
        }""", 25, (1, 25))

    for name, array, body, expected in [
        ("bool", "[true, false, true]", "if e { sum = sum + 1; }", 2),
        ("array", "[[1,2],[3,4],[5,6]]", "sum = sum + e[1];", 12),
        ("tuple", "[(1,2),(3,4)]", "sum = sum + e.0 * e.1;", 14),
        ("ref", "[&x,&y,&x]", "sum = sum + *e;", 13),
        ("mixed", "[(2,&x),(3,&y)]", "sum = sum + e.0 * *e.1;", 27),
    ]:
        yield Case(f"for {name}", f"""
            fn probe(x: i32, y: i32) -> i32 {{
                let a = {array};
                let mut sum = 0;
                for e in a {{ {body} }}
                sum
            }}""", expected, (3, 7))

    yield Case("constant bounds", "fn probe() -> i32 { let a = [1, 2]; a[2] }", TRAP)
    for index in (2, -1):
        yield Case(f"dynamic bounds {index}", """
            fn probe(i: i32) -> i32 { let mut a = [1, 2]; a[i] = 7; a[0] }
            """, TRAP, (index,))


def wrapper(case):
    # Reserve stack arguments, saved sp, a result buffer and caller-owned inputs.
    code = [".text", ".option norvc", ".globl _start", "_start:",
            "addi sp, sp, -256", "sd sp, 56(sp)"]
    checks = [("ld t0, 56(sp)", "sp"), ("lla t0, .Lreturned", "ra")]
    for i in range(12):
        value = 0x1234567800 + i
        code.append(f"li s{i}, {value}")
        checks.append((f"li t0, {value}", f"s{i}"))

    result = case.expected
    sret = isinstance(result, tuple)
    if sret:
        code.append("addi a0, sp, 64")
        offset = 64
        for value in result:
            if value == REF:
                offset = (offset + 7) & ~7
                checks.append((f"ld t0, {offset}(sp)\naddi t1, sp, 128", "t1"))
                offset += 8
            else:
                checks.append((f"lw t0, {offset}(sp)\nli t1, {value}", "t1"))
                offset += 4
    elif isinstance(result, int):
        checks.append((f"li t0, {result}", "a0"))

    for slot, arg in enumerate(case.args, start=int(sret)):
        reg = f"a{slot}" if slot < 8 else "t0"
        if arg == REF:
            code.extend([f"addi {reg}, sp, 128", "li t1, 37", "sw t1, 128(sp)"])
        elif isinstance(arg, tuple):
            base = 128 + 16 * slot
            code.append(f"addi {reg}, sp, {base}")
            for i, value in enumerate(arg):
                addr = f"{base + 4*i}(sp)"
                code.extend([f"li t1, {value}", f"sw t1, {addr}"])
                checks.append((f"lw t0, {addr}\nli t1, {value}", "t1"))
        else:
            code.append(f"li {reg}, {arg}")
        if slot >= 8:
            code.append(f"sd t0, {(slot - 8)*8}(sp)")

    code.extend([f"call {case.entry}", ".Lreturned:"])
    # Exit 1 for sp, 2 for ra, 3..14 for s0..s11 and 15+ for data mismatches.
    for status, (load, reg) in enumerate(checks, 1):
        code.extend([load, f"li t2, {status}", f"bne t0, {reg}, .Lfail"])
    code.extend(["li t2, 0", ".Lfail:", "mv a0, t2", "li a7, 93", "ecall"])
    return "\n".join(code) + "\n"


def run_unicorn(elf, trap):
    # Load the linked ELF64 PT_LOAD segments, including their zero-filled tails.
    data = elf.read_bytes()
    entry, phoff = struct.unpack_from("<QQ", data, 24)
    size, count = struct.unpack_from("<HH", data, 54)
    cpu = unicorn.Uc(unicorn.UC_ARCH_RISCV, unicorn.UC_MODE_RISCV64)
    for i in range(count):
        kind, _, offset, addr, _, length, memory = struct.unpack_from("<II5Q", data, phoff + i*size)
        if kind == 1 and memory:
            start = addr & ~4095
            cpu.mem_map(start, (addr + memory - start + 4095) & ~4095)
            cpu.mem_write(addr, data[offset:offset+length])

    base = 0x200000000
    cpu.mem_map(base, 1 << 20)
    cpu.reg_write(rv.UC_RISCV_REG_SP, base + (1 << 20))
    interrupt = None

    def on_interrupt(cpu, number, user):
        nonlocal interrupt
        interrupt = number
        cpu.emu_stop()

    cpu.hook_add(unicorn.UC_HOOK_INTR, on_interrupt)
    try:
        cpu.emu_start(entry, 0, count=200000)
    except unicorn.UcError as exc:
        # Unicorn 2 reports ebreak as an invalid instruction at the faulting PC.
        if not trap or exc.errno != unicorn.UC_ERR_INSN_INVALID:
            raise
    if trap:
        pc = cpu.reg_read(rv.UC_RISCV_REG_PC)
        if cpu.mem_read(pc, 4) != b"\x73\x00\x10\x00":
            raise RuntimeError("expected ebreak")
        return 0
    if interrupt != 8 or cpu.reg_read(rv.UC_RISCV_REG_A7) != 93:
        raise RuntimeError("did not reach Linux exit")
    return cpu.reg_read(rv.UC_RISCV_REG_A0)


def llvm_assembler():
    # LLVM's C API can assemble module-level inline assembly without llvm-mc.
    libraries = [ctypes.util.find_library("LLVM")]
    for directory in ("lib", "lib64", "lib/*-linux-gnu", "lib/llvm-*/lib"):
        libraries.extend(Path("/usr").glob(directory + "/libLLVM[-.]*so*"))
    for library in filter(None, libraries):
        try:
            llvm = ct.CDLL(library)
            for part in ("TargetInfo", "Target", "TargetMC", "AsmPrinter", "AsmParser"):
                getattr(llvm, "LLVMInitializeRISCV" + part)()
            break
        except (OSError, AttributeError):
            continue
    else:
        return None
    triple = b"riscv64-unknown-linux-gnu"
    target, error = ct.c_void_p(), ct.c_char_p()
    if llvm.LLVMGetTargetFromTriple(triple, ct.byref(target), ct.byref(error)):
        return None
    llvm.LLVMCreateTargetMachine.restype = ct.c_void_p
    llvm.LLVMModuleCreateWithName.restype = ct.c_void_p

    def assemble(directory):
        module = ct.c_void_p(llvm.LLVMModuleCreateWithName(b"test"))
        machine = ct.c_void_p(llvm.LLVMCreateTargetMachine(
            target, triple, b"generic-rv64", b"+m", 0, 0, 0))
        try:
            if not machine:
                raise RuntimeError("LLVM could not create a RISC-V target machine")
            asm = (directory / "test.s").read_bytes()
            llvm.LLVMSetTarget(module, triple)
            llvm.LLVMSetModuleInlineAsm2(module, asm, ct.c_size_t(len(asm)))
            path = bytes(directory / "test.o")
            if llvm.LLVMTargetMachineEmitToFile(machine, module, path, 1, ct.byref(error)):
                message = error.value.decode()
                llvm.LLVMDisposeMessage(error)
                raise RuntimeError(message)
        finally:
            llvm.LLVMDisposeModule(module)
            if machine:
                llvm.LLVMDisposeTargetMachine(machine)

    return assemble


def assemble_mc(directory):
    subprocess.run(["llvm-mc", "-triple=riscv64", "-mattr=+m", "-filetype=obj",
                    "test.s", "-o", "test.o"], cwd=directory, check=True, timeout=10)


def find_linker():
    if shutil.which("ld.lld"):
        return ["ld.lld"]
    rust_lld = shutil.which("rust-lld")
    if not rust_lld and shutil.which("rustc"):
        result = subprocess.run(["rustc", "--print", "sysroot"], capture_output=True, text=True)
        if result.returncode == 0:
            path = Path(result.stdout.strip()) / "lib/rustlib"
            rust_lld = next(path.glob("*/bin/rust-lld"), None)
    if rust_lld:
        return [rust_lld, "-flavor", "gnu"]


def build(case, opt, directory, assemble, linker):
    source = case.source
    if isinstance(source, str):
        source = directory / "input.rs"
        source.write_text(case.source)
    subprocess.run([COMPILER, "--asm", *opt, "-i", source], cwd=directory,
                   check=True, timeout=10)
    (directory / "test.s").write_text(wrapper(case) + (directory / "output.s").read_text())
    assemble(directory)
    subprocess.run([*linker, "-m", "elf64lriscv", "-o", "test.elf", "test.o"],
                   cwd=directory, check=True, timeout=10)
    return directory / "test.elf"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=["auto", "unicorn", "qemu", "both"], default="auto")
    parser.add_argument("--require-runtime", action="store_true")
    args = parser.parse_args()
    available = {"unicorn": unicorn is not None, "qemu": bool(shutil.which("qemu-riscv64"))}
    if args.backend == "auto":
        backends = [name for name in available if available[name]]
    else:
        backends = list(available) if args.backend == "both" else [args.backend]
    missing = [name for name in backends if not available[name]]
    if not backends:
        missing.append("Unicorn or qemu-riscv64")
    assemble = assemble_mc if shutil.which("llvm-mc") else llvm_assembler()
    linker = find_linker()
    if not assemble:
        missing.append("llvm-mc or libLLVM")
    if not linker:
        missing.append("ld.lld or rust-lld")
    if missing:
        action = "FAIL" if args.require_runtime else "SKIP"
        print(f"{action} RV64 tests: missing {', '.join(missing)}")
        return int(args.require_runtime)
    if not COMPILER.is_file():
        raise SystemExit("Run make all to build the compiler first.")

    passed = Counter()
    failed = 0
    for case in cases():
        trap = case.expected == TRAP
        if trap and "unicorn" not in backends:
            continue
        for opt in ([], ["-O"]):
            mode = opt[0] if opt else "default"
            with tempfile.TemporaryDirectory() as tmp:
                try:
                    elf = build(case, opt, Path(tmp), assemble, linker)
                except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
                    print(f"FAIL {case.name} {mode} build: {exc}")
                    failed += 1
                    continue
                for backend in backends:
                    if trap and backend == "qemu":
                        continue
                    try:
                        if backend == "unicorn":
                            status = run_unicorn(elf, trap)
                        else:
                            status = subprocess.run(["qemu-riscv64", elf], timeout=5).returncode
                        if status:
                            raise RuntimeError(f"wrapper status {status}")
                        passed[backend, mode] += 1
                    except Exception as exc:
                        print(f"FAIL {case.name} {mode} {backend}: {exc}")
                        failed += 1
    for backend in backends:
        print(f"{backend}: {passed[backend, 'default']} default, {passed[backend, '-O']} -O")
    print(f"{sum(passed.values())} passed, {failed} failed")
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
