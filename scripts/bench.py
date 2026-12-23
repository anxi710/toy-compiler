"""Compare default and optimized IR, RV64 assembly and executed instructions."""

import shutil
import sys
import tempfile
from pathlib import Path

if __name__ == "__main__":
    sys.dont_write_bytecode = True
import fuzz_diff as fuzz


ROOT = Path(__file__).resolve().parents[1]


def cases():
    for name, expected in [("test/all_in_one.rs", 20), ("test/6-2.rs", None),
                           ("examples/showcase.rs", 156)]:
        yield name, (ROOT / name).read_text(), expected

    yield "Global propagation", """
        fn choose(flag: bool) -> i32 {
            let n = if flag { 20 + 1 } else { 7 * 3 };
            n * 2
        }
        fn probe() -> i32 { choose(true) + choose(false) }
    """, 84
    yield "CSE", """
        fn probe() -> i32 {
            let mut sum = 0;
            for i in 0..16 { sum = sum + i * i + i * i + i * i; }
            sum
        }
    """, 3720
    yield "LICM", """
        fn scale(a: i32, b: i32) -> i32 {
            let mut sum = 0;
            for i in 0..32 { sum = sum + i * (a * b + a); }
            sum
        }
        fn probe() -> i32 { scale(3, 4) }
    """, 7440
    yield "Helper inlining", """
        fn bump(n: i32) -> i32 { n * 3 + 1 }
        fn probe() -> i32 {
            let mut sum = 0;
            for i in 0..16 { sum = sum + bump(i); }
            sum
        }
    """, 376
    yield "Tail call (sum_acc)", """
        fn sum_acc(n: i32, sum: i32) -> i32 {
            if n == 0 { return sum; }
            sum_acc(n - 1, sum + n)
        }
        fn probe() -> i32 { sum_acc(100, 0) }
    """, 5050
    yield "Array for (BCE)", """
        fn probe() -> i32 {
            let mut sum = 0;
            for v in [1, 2, 3, 4, 5, 6, 7, 8] { sum = sum + v; }
            sum
        }
    """, 36


def executed(directory, asm, expected):
    # Enter the function directly. Map a stop address for its final ret.
    entry = "main0" if b"\nmain0:" in asm else "probe"
    cpu, start = fuzz.load_unicorn(fuzz.assemble(directory, asm, entry))
    stop = 0x1000
    cpu.mem_map(stop, 4096)
    cpu.reg_write(fuzz.rv.UC_RISCV_REG_RA, stop)
    count = 0

    def tick(cpu, address, size, data):
        nonlocal count
        count += 1

    cpu.hook_add(fuzz.unicorn.UC_HOOK_CODE, tick)
    cpu.emu_start(start, stop, count=200000)
    if cpu.reg_read(fuzz.rv.UC_RISCV_REG_PC) != stop:
        raise RuntimeError(f"{entry} did not return")
    result = fuzz.i32(cpu.reg_read(fuzz.rv.UC_RISCV_REG_A0))
    if result != expected:
        raise RuntimeError(f"{entry} returned {result}, expected {expected}")
    return count


def measure(source, expected, *opts):
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / "input.rs").write_text(source)
        fuzz.run(directory, fuzz.COMPILER, "--ir", "--asm", *opts, "-i", "input.rs")
        quads = (directory / "output.ir").read_bytes().splitlines()
        asm = (directory / "output.s").read_bytes()
        ops = []
        for line in asm.splitlines():
            words = line.split()
            if words and not words[0].startswith((b".", b"#")) and not words[0].endswith(b":"):
                ops.append(words[0])
        dynamic = executed(directory, asm, expected) if expected is not None else None
        return len(quads), len(ops), ops.count(b"mv"), ops.count(b"j"), dynamic


def main():
    if not fuzz.COMPILER.is_file():
        raise SystemExit("Run make all to build the compiler first.")
    dynamic = fuzz.unicorn and shutil.which("llvm-mc") and shutil.which("ld.lld")
    if not dynamic:
        print("Skipping executed counts. They require Unicorn, llvm-mc and ld.lld.", file=sys.stderr)
    print("Each pair shows -O0 / -O")
    row = "| {:20} | {:>9} | {:>9} | {:>7} | {:>7} | {:>9} |"
    print(row.format("Case", "IR", "RV64", "mv", "j", "Executed"))
    print("|----------------------|----------:|----------:|--------:|--------:|----------:|")
    for name, source, expected in cases():
        if not dynamic:
            expected = None
        before = measure(source, expected)
        after = measure(source, expected, "-O")
        cells = [f"{a}/{b}" if a is not None else "-" for a, b in zip(before, after)]
        print(row.format(name, *cells))


if __name__ == "__main__":
    main()
