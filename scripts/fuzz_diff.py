"""Compare random Rust-subset programs on RV64 at -O0 and -O with Python and optionally rustc."""

import argparse
import operator
import random
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

try:
    import unicorn
    from unicorn import riscv_const as rv
except ImportError:
    unicorn = None


COMPILER = Path(__file__).resolve().parents[1] / "build/toy_compiler"
MIN = -(1 << 31)
MAX = (1 << 31) - 1


def i32(n):
    return ((n - MIN) & 0xffffffff) + MIN


def divw(a, b):
    if b == 0:
        return -1
    q = abs(a) // abs(b)
    return i32(-q if (a < 0) != (b < 0) else q)


ARITH = {"+": operator.add, "-": operator.sub, "*": operator.mul, "/": divw}
CMP = {"==": operator.eq, "!=": operator.ne, "<": operator.lt, "<=": operator.le,
       ">": operator.gt, ">=": operator.ge}


def evaluate(tree, x, y):
    if isinstance(tree, int):
        return tree
    if isinstance(tree, str):
        return {"x": x, "y": y}[tree]
    op, left, right, *rest = tree
    a = evaluate(left, x, y)
    if op == "if":
        return evaluate(right if a else rest[0], x, y)
    b = evaluate(right, x, y)
    if op in CMP:
        return CMP[op](a, b)
    return i32(ARITH[op](a, b))


def render(tree, rust=False):
    if isinstance(tree, int):
        if tree == MIN:
            return "(0 - 2147483647 - 1)"
        return f"(0 - {-tree})" if tree < 0 else str(tree)
    if isinstance(tree, str):
        return tree
    op, left, right, *rest = tree
    a, b = render(left, rust), render(right, rust)
    if op == "if":
        tail = render(rest[0], rust)
        if not tail.startswith("if "):
            tail = f"{{ {tail} }}"
        return f"if {a} {{ {b} }} else {tail}"
    if rust and op == "/":
        return f"divw({a}, {b})"
    return f"({a} {op} {b})"


def number(rng):
    return rng.choice([MIN, MAX, -2049, -2048, -1, 0, 1, 2, 2047, 2048,
                       rng.randint(-20, 20), rng.randint(MIN, MAX)])


def expression(rng, depth):
    if not depth or rng.randrange(4) == 0:
        return rng.choice(["x", "y", number(rng)])
    return (rng.choice(list(ARITH)), expression(rng, depth - 1), expression(rng, depth - 1))


def generate(rng):
    def condition():
        return (rng.choice(list(CMP)), expression(rng, 1), expression(rng, 1))

    def branch():
        return ("if", condition(), expression(rng, 3), expression(rng, 3))

    test = (rng.choice(["==", "!="]), condition(), condition())
    tree = ("if", test, branch(), branch())
    factor = rng.choice([3, 7, 31, 257])

    def mix(x, y):
        return i32(x * factor + y + evaluate(tree, x, y))

    x, y = number(rng), number(rng)
    start = rng.choice([("/", MIN, -1), ("/", "x", 0), expression(rng, 4)])
    body = [f"let x = {render(x)};", f"let y = {render(y)};",
            "let x = x + START;", "let mut x = mix(x, y);", "let mut sum = x;"]
    x = mix(i32(x + evaluate(start, x, y)), y)
    total = x
    helpers = []
    values = []

    # Each block transforms x. Keep earlier results observable even if a later block loses bits.
    blocks = ["while", "range", "loop", "array", "matrix", "pair", "ref", "update"]
    for block in rng.sample(blocks, rng.randint(2, 5)):
        n = rng.randint(2, 6)
        if block == "while":
            skip = rng.randint(1, n)
            body.append(f"""let mut i = 0;
    while i < {n} {{
        i = i + 1;
        if i == {skip} {{ continue; }}
        x = mix(x, i);
    }}""")
            for i in range(1, n + 1):
                if i != skip:
                    x = mix(x, i)
        elif block == "range":
            lo = rng.randint(0, 3)
            # Rust captures the range once. Its counter is independent of the binding.
            if rng.randrange(4) == 0:
                edit = rng.choice(["i = i + 1;", "end = end - 1;"])
                body.append(f"""let mut end = {n};
    for mut i in {lo}..end {{ x = mix(i, x); {edit} }}""")
            else:
                body.append(f"for mut i in {lo}..{n} {{ x = mix(i, x); }}")
            for i in range(lo, n):
                x = mix(i, x)
        elif block == "loop":
            body.append(f"""let mut i = 0;
    x = loop {{
        if i == {n} {{ break mix(x, y); }}
        x = mix(x, i);
        i = i + 1;
    }};""")
            for i in range(n):
                x = mix(x, i)
            x = mix(x, y)
        elif block == "array":
            values = [expression(rng, 2) for _ in range(n)]
            # The iterator owns a copy, so writes to a cannot affect later elements.
            edit = " a[i] = v;" if rng.randrange(4) == 0 else ""
            body.append(f"""let mut a: [i32; {n}] = [VALUES];
    let i = if x < y {{ 0 }} else {{ {n - 1} }};
    {{ let r = &mut a; (*r)[i] = mix((*r)[i], x); }}
    for v in a {{ x = mix(x, v);{edit} }}""")
            a = [evaluate(v, x, y) for v in values]
            i = 0 if x < y else n - 1
            a[i] = mix(a[i], x)
            for v in a:
                x = mix(x, v)
        elif block == "matrix":
            helpers.append("""fn matrix(input: [i32; 2]) -> [[i32; 2]; 2] {
    let a = input[0];
    let b = input[1];
    [[a, b], [mix(a, b), mix(b, a)]]
}""")
            body.append("""let grid = matrix([x, y]);
    for row in grid { x = mix(x + row[0], row[1]); }""")
            for a, b in [(x, y), (mix(x, y), mix(y, x))]:
                x = mix(i32(x + a), b)
        elif block == "pair":
            helpers.append("fn pair(p: (i32, i32)) -> (i32, bool) { (mix(p.0, p.1), p.0 < p.1) }")
            body.append("""let mut p = pair((x, y));
    { let r = &mut p; (*r).0 = mix((*r).0, x); }
    let flags: [bool; 3] = [p.1, x == y, false];
    for flag in flags {
        x = if flag != true { mix(x, p.0) } else { mix(p.0, x) };
    }""")
            v = mix(mix(x, y), x)
            for flag in [x < y, x == y, False]:
                x = mix(v, x) if flag else mix(x, v)
        elif block == "ref":
            helpers.append("fn tagged(p: (&i32, i32)) -> (i32, &i32) { (mix(*p.0, p.1), p.0) }")
            body.append("""let old = x;
    let t = tagged((&old, y));
    x = mix(t.0, *t.1);""")
            x = mix(mix(x, y), x)
        elif block == "update":
            helpers.append("fn update(r: &mut i32, b: i32) { *r = mix(*r, b); }")
            body.append(f"""let old = x;
    {{ let r = &mut x; *r = *r + {n}; }}
    update(&mut x, y);
    x = mix(old, x);""")
            x = mix(x, mix(i32(x + n), y))
        body.append("sum = sum * 31 + x;")
        total = i32(total * 31 + x)

    def source(rust):
        first = f"""fn mix(x: i32, y: i32) -> i32 {{
    let t = {render(tree, rust)};
    x * {factor} + y + t
}}"""
        code = "\n    ".join(body).replace("START", render(start, rust))
        code = code.replace("VALUES", ", ".join(render(v, rust) for v in values))
        probe = f"fn probe() -> i32 {{\n    {code}\n    sum\n}}\n"
        return "\n\n".join([first, *helpers, probe])

    return source(False), source(True), total


def wrapper():
    code = [".text", ".globl _start", "_start:", "addi sp, sp, -16", "sd sp, 0(sp)"]
    checks = [("ld t0, 0(sp)", "sp"), ("lla t0, .Lback", "ra")]
    for i in range(12):
        sentinel = 0x1234567800 + i
        code.append(f"li s{i}, {sentinel}")
        checks.append((f"li t0, {sentinel}", f"s{i}"))
    code.extend(["call probe", ".Lback:"])
    for status, (load, reg) in enumerate(checks, 1):
        code.extend([load, f"li t2, {status}", f"bne t0, {reg}, .Lfail"])
    # Write the entire sign-extended result. A Linux exit code only carries eight bits.
    code.extend(["sd a0, 0(sp)", "mv a1, sp", "li a0, 1", "li a2, 8", "li a7, 64",
                 "ecall", "li t2, 0", ".Lfail:", "mv a0, t2", "li a7, 93", "ecall"])
    return "\n".join(code) + "\n"


def run_unicorn(elf):
    data = elf.read_bytes()
    entry, phoff = struct.unpack_from("<QQ", data, 24)
    size, count = struct.unpack_from("<HH", data, 54)
    cpu = unicorn.Uc(unicorn.UC_ARCH_RISCV, unicorn.UC_MODE_RISCV64)
    for i in range(count):
        kind, _, offset, addr, _, length, memory = struct.unpack_from("<II5Q", data, phoff + i*size)
        if kind == 1 and memory:  # ELF64 PT_LOAD
            start = addr & ~4095
            cpu.mem_map(start, (addr + memory - start + 4095) & ~4095)
            cpu.mem_write(addr, data[offset:offset+length])

    base = 0x200000000
    cpu.mem_map(base, 1 << 20)
    cpu.reg_write(rv.UC_RISCV_REG_SP, base + (1 << 20))
    interrupt = None

    def stop(cpu, number, user):
        nonlocal interrupt
        interrupt = number
        cpu.emu_stop()

    cpu.hook_add(unicorn.UC_HOOK_INTR, stop)
    cpu.emu_start(entry, 0, count=200000)
    if interrupt != 8:
        raise RuntimeError(f"expected ecall, got interrupt {interrupt}")
    if cpu.reg_read(rv.UC_RISCV_REG_A7) != 64:
        raise RuntimeError(f"register preservation failure {cpu.reg_read(rv.UC_RISCV_REG_A0)}")
    return cpu.mem_read(cpu.reg_read(rv.UC_RISCV_REG_A1), 8)


def run(directory, *cmd, data=None):
    result = subprocess.run(cmd, cwd=directory, input=data, capture_output=True, timeout=10)
    if result.returncode:
        error = result.stderr.decode(errors="replace").strip()
        raise RuntimeError(f"{cmd[0]} exited with {result.returncode} {error}")
    return result.stdout


def rv64(directory, backend, *opts):
    (directory / "output.s").unlink(missing_ok=True)
    run(directory, COMPILER, "--asm", *opts, "-i", "input.rs")
    asm = wrapper().encode() + (directory / "output.s").read_bytes()
    run(directory, "llvm-mc", "-triple=riscv64", "-mattr=+m", "-filetype=obj",
        "-o", "test.o", data=asm)
    run(directory, "ld.lld", "-m", "elf64lriscv", "-o", "test.elf", "test.o")
    if backend == "unicorn":
        result = run_unicorn(directory / "test.elf")
    else:
        result = run(directory, "qemu-riscv64", "test.elf")
    return struct.unpack("<q", result)[0]


def rustc(directory, source):
    source += """
fn divw(a: i32, b: i32) -> i32 {
    if b == 0 { -1 } else { a.wrapping_div(b) }
}
fn main() { println!("{}", probe()); }
"""
    (directory / "reference.rs").write_text(source)
    run(directory, "rustc", "-C", "overflow-checks=off", "-A", "arithmetic_overflow",
        "-A", "unused", "reference.rs")
    return int(run(directory, "./reference"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--count", type=int, default=50)
    parser.add_argument("--backend", choices=["auto", "unicorn", "qemu"], default="unicorn")
    parser.add_argument("--rustc", action="store_true", help="also run each program with rustc")
    args = parser.parse_args()
    if args.count < 1:
        parser.error("--count must be positive")
    if not COMPILER.is_file():
        parser.error("build/toy_compiler is missing. Run make all first.")
    if args.backend == "auto":
        args.backend = "unicorn" if unicorn else "qemu"
    if args.backend == "unicorn" and not unicorn:
        parser.error("the unicorn Python package is missing")
    tools = ["llvm-mc", "ld.lld"]
    if args.backend == "qemu":
        tools.append("qemu-riscv64")
    if args.rustc:
        tools.append("rustc")
    for tool in tools:
        if not shutil.which(tool):
            parser.error(f"{tool} is missing from PATH")

    assert i32(MAX + 1) == MIN and i32(MIN - 1) == MAX
    assert divw(-7, 2) == -3 and divw(MIN, -1) == MIN and divw(7, 0) == -1
    rng = random.Random(args.seed)
    failed = 0
    for index in range(args.count):
        source, native, expected = generate(rng)
        results = {}
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / "input.rs").write_text(source)
            runs = {"-O0": (rv64, args.backend), "-O": (rv64, args.backend, "-O")}
            if args.rustc:
                runs["rustc"] = (rustc, native)
            for mode, (execute, *params) in runs.items():
                try:
                    results[mode] = execute(directory, *params)
                except Exception as exc:
                    results[mode] = f"{type(exc).__name__}: {exc}"
        if any(value != expected for value in results.values()):
            print(f"FAIL seed={args.seed} index={index} (zero-based) backend={args.backend}")
            print(source)
            print(f"expected={expected}")
            for mode, value in results.items():
                print(f"{mode}={value}")
            failed += 1
    print(f"seed={args.seed} count={args.count} backend={args.backend} rustc={args.rustc} "
          f"passed={args.count - failed} failed={failed}")
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
