"""Run the compiler on each fixture without assembling or executing RISC-V code."""

import os
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
COMPILER = ROOT / os.environ.get("TOY_COMPILER", "build/toy_compiler")

# Only these fixtures must fail with a specific diagnostic and no output files.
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

SYNTAX_ERRORS = {
    "missing-brace": "fn f() {",
    "invalid-type": "fn f(x: unknown_ty) {}",
    "missing-semicolon": "fn f() { 1 2; }",
    "missing-expression": "fn f() { let a = ; }",
    "invalid-index": "fn f() { (1, 2).x; }",
    "large-index": "fn f() { (1, 2).2147483648; }",
    "large-integer": "fn f() { 2147483648; }",
    "large-parenthesized": "fn f() { -(2147483648); }",
    "integer-underflow": "fn f() { -2147483649; }",
    "missing-remainder": "fn f() { 1 % ; }",
    "missing-logical": "fn f() { true && ; }",
    "missing-if-body": "fn f() { if 1 }",
    "missing-else-if-body": "fn f() { if 1 {} else if 2 }",
    "missing-while-body": "fn f() { while 1 }",
    "missing-for-body": "fn f() { for i in 0..1 }",
}

FRONTEND_CASES = {
    "duplicate-function": ("fn f() {} fn f() {}", "DuplicateFunction"),
    "duplicate-signature-change": ("fn f() {} fn f(x: i32) -> i32 { x }", "DuplicateFunction"),
    "duplicate-before-body": ("fn f() { missing(); } fn f() {}", "DuplicateFunction"),
    "forward": ("fn a() -> i32 { b() } fn b() -> i32 { 1 }", None),
    "forward-aggregate": ("fn f() -> i32 { pair(3).1 } "
                          "fn pair(n: i32) -> (i32, i32) { (n, -n) }", None),
    "forward-argument": ("fn f() { g(1); } fn g(b: bool) {}", "ArgTypeMismatch"),
    "forward-count": ("fn f() { g(); } fn g(b: bool) {}", "ArgMismatch"),
    "undefined": ("fn f() { missing(); }", "UndefinedFunction"),
    "mutual": ("fn even(n: i32) -> bool { n == 0 || odd(n - 1) } "
               "fn odd(n: i32) -> bool { n != 0 && even(n - 1) }", None),
    "remainder": ("fn f(x: i32) -> i32 { -2147483648 % -1 + x % 0 + 7 % x * 3 }", None),
    "remainder-bool": ("fn f() { true % 2; }", "Non-ComputableTypes"),
    "negate": ("fn f(x: i32, b: &i32) -> i32 { --x + -x * 2 + 2 * -x - (-x) + -*b }", None),
    "negate-bool": ("fn f() { -true; }", "TypeMismatch"),
    "not-int": ("fn f() { !1; }", "TypeMismatch"),
    "not-ref": ("fn f(b: &bool) { !b; }", "TypeMismatch"),
    "logical": ("fn f(b: &bool, x: i32) -> bool { !*b || x % 2 == 0 && !!false }", None),
    "and-left": ("fn f() { 0 && true; }", "TypeMismatch"),
    "and-right": ("fn f() { false && 0; }", "TypeMismatch"),
    "or-left": ("fn f() { 1 || false; }", "TypeMismatch"),
    "or-right": ("fn f() { true || 1; }", "TypeMismatch"),
    "single-pipe": ("fn f() { true | false; }", "UnknownToken"),
    "uninitialized-not": ("fn f() { let b: bool; !b; }", "UninitializedVariable"),
    "uninitialized-and": ("fn f() { let b: bool; b && false; }", "UninitializedVariable"),
    "uninitialized-or": ("fn f() { let b: bool; true || b; }", "UninitializedVariable"),
    "uninitialized-before-rhs": ("fn f() { let b: bool; b && { b = true; b }; }",
                                 "UninitializedVariable"),
    "uninitialized-after-rhs": ("fn f(a: bool) -> bool { let b: bool; "
                                "a || { b = true; b }; b }", "UninitializedVariable"),
    "conditional-immutable": ("fn f(a: bool) { let b: bool; a && { b = true; b }; b = false; }",
                              "AssignImmutable"),
    "conditional-mutable": ("fn f(a: bool) -> bool { let mut b: bool; "
                            "a && { b = true; b || a }; b = false; b }", None),
    "logical-borrow": ("fn f(mut b: bool) { let p = &b; false && flip(&mut b); } "
                       "fn flip(b: &mut bool) -> bool { *b = !*b; *b }", "BorrowConflict"),
    "unary-borrow": ("fn f(mut x: i32) { let r = &mut x; -x; }", "BorrowConflict"),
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
    "bool-equality": ("fn f() { let a: bool = true == false; let b: bool = true != false; }", None),
    "bool-order": ("fn f() { true < false; }", "IncomparableTypes"),
    "bool-mixed": ("fn f() { true == 1; }", "IncomparableTypes"),
    "ref-return": ("fn id(x: &i32) -> &i32 { x } fn f(x: i32) -> i32 { *id(&x) }", None),
    "nested-ref": ("fn f(x: i32) -> i32 { let r = &x; let p: &&i32 = &r; **p }", None),
    "mutable-ref": ("fn f(mut x: i32) { let r = &mut x; *r = *r + 1; }", None),
    "ref-fields": ("fn f(r: &mut (i32, i32), a: &mut [i32; 2], i: i32) { "
                   "(*r).0 = 1; (*a)[i] = (*r).0; }", None),
    "borrow-literal": ("fn f() { let r = &1; }", "InvalidBorrow"),
    "borrow-immutable": ("fn f(x: i32) { let r = &mut x; }", "BorrowImmutable"),
    "invalid-deref": ("fn f(x: i32) { *x; }", "InvalidDereference"),
    "borrow-conflict": ("fn f(mut x: i32) { let r = &x; let s = &mut x; }", "BorrowConflict"),
    "dangling": ("fn f() -> &i32 { let x = 1; &x }", "DanglingReference"),
    "for-bool": ("fn f(a: [bool; 3]) { for b in a { let x: bool = b; } }", None),
    "for-array": ("fn f(a: [[i32; 2]; 3]) { for row in a { row[1]; } }", None),
    "for-tuple": ("fn f(a: [(i32, i32); 2]) { for t in a { t.0; } }", None),
    "for-ref": ("fn f(a: [&i32; 2]) { for r in a { *r; } }", None),
}


def run(source, mode, error, opt="", expected=None):
    flags = [mode] + ([opt] if opt else [])
    name = " ".join([source.name, *flags])
    with tempfile.TemporaryDirectory() as tmp:
        try:
            result = subprocess.run(
                [COMPILER, *flags, "-i", source], cwd=tmp, timeout=5,
                capture_output=True, text=True,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            print(f"FAIL {name} {exc}")
            return "FAIL", None

        data = None
        outputs = list(Path(tmp).iterdir()) if error else list(Path(tmp).glob("output.*"))
        if error:
            ok = result.returncode == 1 and not outputs and error in result.stderr
            if error == "Error[DuplicateFunction]":
                ok = ok and result.stderr.count("Error[") == 1
        else:
            output = Path(tmp) / ("output.ir" if mode == "--ir" else "output.s")
            ok = result.returncode == 0 and outputs == [output] and output.stat().st_size > 0

            if ok:
                data = output.read_bytes()
                if expected is not None and expected != data:
                    print(f"FAIL {name} output differs from equivalent option")
                    return "FAIL", None

        if not ok:
            print(f"FAIL {name} expected {error or 'output'}, "
                  f"got exit {result.returncode}, files {[p.name for p in outputs]}")
            print(result.stdout + result.stderr)
            return "FAIL", None

        print(f"PASS {name} {error or ''}".rstrip())
        return "PASS", data


def main():
    if not COMPILER.is_file():
        raise SystemExit("Run make all to build the compiler first.")
    counts = Counter()

    def test(source, mode, error=None, opt="", expected=None):
        if error and opt != "-O2":
            error = f"Error[{error}]"
        status, data = run(source, mode, error, opt, expected)
        counts[status] += 1
        return data

    for source in sorted((ROOT / "test").glob("*.rs")):
        error = ERRORS.get(source.name)
        for mode in ("--ir", "--asm"):
            default = test(source, mode, error)
            if error:
                continue
            optimized = test(source, mode, opt="-O")
            if source.name in ("all_in_one.rs", "6-2.rs"):
                test(source, mode, opt="-O0", expected=default)
                for opt in ("-O1", "--opt"):
                    test(source, mode, opt=opt, expected=optimized)
                if mode == "--ir" and default and optimized:
                    before, after = len(default.splitlines()), len(optimized.splitlines())
                    status = "PASS" if after < before else "FAIL"
                    print(f"{status} {source.name} -O quads {before} -> {after}")
                    counts[status] += 1

    test(ROOT / "test/all_in_one.rs", "--ir", "Expected -O, -O0 or -O1", "-O2")

    with tempfile.TemporaryDirectory() as tmp:
        for name, code in SYNTAX_ERRORS.items():
            source = Path(tmp) / f"{name}.rs"
            source.write_text(code)
            test(source, "--asm", "UnexpectedToken")

        for name, (code, error) in FRONTEND_CASES.items():
            source = Path(tmp) / f"{name}.rs"
            source.write_text(code)
            for mode in ("--ir", "--asm"):
                test(source, mode, error)
                if not error:
                    test(source, mode, opt="-O")

    print(f"{counts['PASS']} passed, {counts['FAIL']} failed, {counts['XFAIL']} xfailed")
    return int(counts["FAIL"] != 0)


if __name__ == "__main__":
    raise SystemExit(main())
