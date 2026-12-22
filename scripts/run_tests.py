"""Run the compiler on each fixture without assembling or executing RISC-V code."""

import subprocess
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
COMPILER = ROOT / "build/toy_compiler"

# pass-ir by default. Cases 1-5 cover functions, variables, operators and control
# flow. Cases 7-9 cover expression values, arrays and tuples. all_in_one combines
# scalar operations and calls. redefine uses permitted variable shadowing.
# expect-err requires a specific diagnostic, exit 1 and no generated files.
ERRORS = {
    "6-1.rs": "MissingReturnValue",     # main declares i32 but returns nothing
    "break.rs": "BreakContextError",    # break outside a loop
    "comma.rs": "UnexpectedToken",      # trailing commas in parameter and argument lists
    "condition.rs": "UnexpectedToken",  # for consumes the block as its iterable
    "expr.rs": "ArgMismatch",           # foo expects two arguments
    "loop.rs": "BreakTypeMismatch",     # breaks with and without values
    "return.rs": "MissingElse",         # return uses an if without an else
    "uninitialized.rs": "UninitializedVariable",  # reads b before assignment
}
# xfail-unsupported requires the lexer to reject '&' in a reference.
UNSUPPORTED = {"6-2.rs": "UnknownToken"}

# The backend lacks array and tuple operations.
IR_ONLY = {"8-1.rs", "8-2.rs", "9-1.rs", "9-2.rs", "redefine.rs"}

SYNTAX_ERRORS = {
    "missing-brace": "fn f() {",
    "invalid-type": "fn f(x: unknown_ty) {}",
    "missing-semicolon": "fn f() { 1 2; }",
    "missing-expression": "fn f() { let a = ; }",
    "invalid-index": "fn f() { (1, 2).x; }",
    "large-index": "fn f() { (1, 2).2147483648; }",
    "missing-if-body": "fn f() { if 1 }",
    "missing-else-if-body": "fn f() { if 1 {} else if 2 }",
    "missing-while-body": "fn f() { while 1 }",
    "missing-for-body": "fn f() { for i in 0..1 }",
}

FRONTEND_CASES = {
    "duplicate-function": ("fn f() {} fn f() {}", "DuplicateFunction"),
    "duplicate-signature-change": ("fn f() {} fn f(x: i32) -> i32 { x }", "DuplicateFunction"),
    "bare-return": ("fn f() { return }", None),
    "missing-return-value": ("fn f() -> i32 { return }", "MissingReturnValue"),
    "unclosed-comment": ("/* unclosed", "UnterminatedBlockComment"),
    "unclosed-nested-comment": ("fn f() {} /* /* */", "UnterminatedBlockComment"),
    "nested-comment": ("/* outer\n/* inner */\n*/ fn f() {}", None),
    "bool-type": ("fn f(x: bool) -> bool { let y: bool = x; return y; }", None),
    "bool-literals": ("fn f() -> bool { if true { return false; } true }", None),
    "bool-argument": ("fn f(b: bool) {} fn g() { f(1); }", "ArgTypeMismatch"),
    "bool-explicit-return": ("fn f() -> i32 { return true }", "FuncReturnMismatch"),
    "bool-return": ("fn f() -> bool { 1 }", "FuncReturnMismatch"),
    "bool-type-mismatch": ("fn f() { let x: i32 = false; }", "TypeMismatch"),
}


def run(source, mode, error):
    with tempfile.TemporaryDirectory() as tmp:
        try:
            result = subprocess.run(
                [COMPILER, mode, "-i", source], cwd=tmp, timeout=5,
                capture_output=True, text=True,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            print(f"FAIL {source.name} {mode} {exc}")
            return "FAIL"

        outputs = list(Path(tmp).iterdir()) if error else list(Path(tmp).glob("output.*"))
        if error:
            ok = (result.returncode == 1 and not outputs
                  and f"Error[{error}]" in result.stderr)
        else:
            output = Path(tmp) / ("output.ir" if mode == "--ir" else "output.s")
            ok = result.returncode == 0 and outputs == [output] and output.stat().st_size > 0

        if not ok:
            print(f"FAIL {source.name} {mode} expected {error or 'output'}, "
                  f"got exit {result.returncode}, files {[p.name for p in outputs]}")
            print(result.stdout + result.stderr)
            return "FAIL"

        status = "XFAIL" if source.name in UNSUPPORTED else "PASS"
        print(f"{status} {source.name} {mode} {error or ''}".rstrip())
        return status


def main():
    if not COMPILER.is_file():
        raise SystemExit("Run make all to build the compiler first.")
    counts = Counter()
    for source in sorted((ROOT / "test").glob("*.rs")):
        error = ERRORS.get(source.name) or UNSUPPORTED.get(source.name)
        counts[run(source, "--ir", error)] += 1
        if source.name not in IR_ONLY and source.name not in UNSUPPORTED:
            counts[run(source, "--asm", error)] += 1

    with tempfile.TemporaryDirectory() as tmp:
        for name, code in SYNTAX_ERRORS.items():
            source = Path(tmp) / f"{name}.rs"
            source.write_text(code)
            counts[run(source, "--asm", "UnexpectedToken")] += 1

        for name, (code, error) in FRONTEND_CASES.items():
            source = Path(tmp) / f"{name}.rs"
            source.write_text(code)
            for mode in ("--ir", "--asm"):
                counts[run(source, mode, error)] += 1

    print(f"{counts['PASS']} passed, {counts['FAIL']} failed, {counts['XFAIL']} xfailed")
    return int(counts["FAIL"] != 0)


if __name__ == "__main__":
    raise SystemExit(main())
