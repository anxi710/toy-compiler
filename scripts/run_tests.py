"""Run the compiler on each fixture without assembling or executing RISC-V code."""

import os
import re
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
    "malformed-struct": "struct S { x i32 }",
    "malformed-variant": "enum E { V(i32,,bool) }",
    "mut-wildcard": "enum E { A(i32) } fn f(e:E) { match e { E::A(mut _) => () } }",
    "malformed-pattern": "fn f(b:bool) { match b { true -> 1, false => 2 } }",
    "missing-arm-comma": "fn f(b:bool) { match b { true => 1 false => 2 } }",
    "missing-brace": "fn f() {",
    "missing-brace-newline": "fn f() {\n",
    "missing-semicolon": "fn f() { 1 2; }",
    "missing-expression": "fn f() { let a = ; }",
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
    "invalid-type": ("fn f(x: unknown_ty) {}", "UnknownType"),
    "invalid-index": ("fn f() { (1, 2).x; }", "UnknownField"),
    "unknown-local-type": ("fn f() { let x: Missing; }", "UnknownType"),
    "forward-types": ("fn f(m: Msg) -> Point { match m { Msg::At(p) => p, "
                      "Msg::Reset => Point { y: 2, x: 1, }, } } enum Msg { Reset, At(Point), } "
                      "fn g() -> i32 { f(Msg::At(Point { x: 3, y: 4 })).x } "
                      "struct Point { x: i32, y: i32, }", None),
    "duplicate-struct": ("struct S {} struct S {}", "DuplicateType"),
    "duplicate-enum": ("enum E { A } enum E { B }", "DuplicateType"),
    "duplicate-type": ("enum E { A } struct E {}", "DuplicateType"),
    "struct-function": ("struct S {} fn S() {}", "DuplicateType"),
    "function-enum": ("fn E() {} enum E { A }", "DuplicateType"),
    "duplicate-field-decl": ("struct S { x: i32, x: bool }", "DuplicateField"),
    "duplicate-variant": ("enum E { V, V(i32) }", "DuplicateVariant"),
    "recursive-struct": ("struct S { next: S }", "RecursiveType"),
    "recursive-enum": ("enum E { None, More(E) }", "RecursiveType"),
    "recursive-nested": ("struct S { data: [(i32, E); 2] } enum E { More(S) }", "RecursiveType"),
    "recursive-references": ("struct Node { next: Link } enum Link { Nil, More(&Node) } "
                             "fn f(n: &Node) -> Node { Node { next: Link::More(n) } }", None),
    "unknown-struct": ("fn f() { Missing { x:1 }; }", "UnknownType"),
    "shadow-type": ("struct S { x:i32 } fn f(S:i32) -> S { S { x:S } }", None),
    "field-init-order": ("struct S { x:i32, y:i32 } fn f() -> S { let mut x:i32; "
                         "S { x:x, y:{ x=1; x } } }", "UninitializedVariable"),
    "missing-field": ("struct S { x:i32 } fn f() { S {}; }", "MissingField"),
    "unknown-field": ("struct S { x:i32 } fn f() { S { y:1 }; }", "UnknownField"),
    "duplicate-field": ("struct S { x:i32 } fn f() { S { x:1, x:2 }; }", "DuplicateField"),
    "wrong-field": ("struct S { x:i32 } fn f() { S { x:true }; }", "TypeMismatch"),
    "unknown-projection": ("struct S { x:i32 } fn f(s:S) { s.y; }", "UnknownField"),
    "immutable-field": ("struct S { x:i32 } fn f(s:S) { s.x = 1; }", "AssignImmutable"),
    "shared-field": ("struct S { x:i32 } fn f(r:&S) { (*r).x = 1; }", "AssignImmutable"),
    "wrong-field-write": ("struct S { x:i32 } fn f(mut s:S) { s.x = true; }", "AssignMismatch"),
    "field-borrow": ("struct S { x:i32 } fn f(mut s:S) { let r = &mut s.x; *r = 1; "
                     "let p = &s.x; *p; let t = &mut s; (*t).x = 3; }", None),
    "field-conflict": ("struct S { x:i32 } fn f(mut s:S) { let r = &s.x; s.x = 1; *r; }",
                       "BorrowConflict"),
    "field-escape": ("struct S { x:&i32 } fn f() -> S { let n = 3; S { x:&n } }", "DanglingReference"),
    "nominal": ("struct A { x:i32 } struct B { x:i32 } fn f(a:A) -> B { a }", "FuncReturnMismatch"),
    "unknown-variant": ("enum E { A } fn f() { E::B; }", "UnknownVariant"),
    "payload-missing": ("enum E { A(i32) } fn f() { E::A; }", "ArgMismatch"),
    "payload-extra": ("enum E { A } fn f() { E::A(1); }", "ArgMismatch"),
    "payload-type": ("enum E { A(i32) } fn f() { E::A(true); }", "TypeMismatch"),
    "pattern-type": ("enum E { A } enum G { A } fn f(e:E) { match e { G::A => 1, _ => 2 }; }",
                     "TypeMismatch"),
    "pattern-arity": ("enum E { A(i32) } fn f(e:E) { match e { E::A => 1 }; }", "ArgMismatch"),
    "pattern-duplicate-binding": ("enum E { A(i32,i32) } fn f(e:E) { match e { E::A(x,x) => x }; }",
                                  "DuplicateBinding"),
    "match-bool-type": ("fn f(b:bool) { match b { 0 => 1, _ => 2 }; }", "TypeMismatch"),
    "match-unify": ("fn f(b:bool) { match b { true => 1, false => false }; }", "TypeMismatch"),
    "match-empty": ("fn f(i:i32) { match i {} }", "NonExhaustiveMatch"),
    "match-incomplete-int": ("fn f(i:i32) { match i { -1 => 1 }; }", "NonExhaustiveMatch"),
    "match-incomplete-bool": ("fn f(b:bool) { match b { true => 1 }; }", "NonExhaustiveMatch"),
    "match-incomplete-enum": ("enum E { A,B } fn f(e:E) { match e { E::A => 1 }; }",
                              "NonExhaustiveMatch"),
    "pattern-repeat": ("fn f(i:i32) { match i { -1 => 1, -1 => 2, _ => 3 }; }", "UnreachablePattern"),
    "pattern-unreachable": ("fn f(b:bool) { match b { false => 1, true => 2, _ => 3 }; }",
                            "UnreachablePattern"),
    "pattern-after-wildcard": ("enum E { A,B } fn f(e:E) { match e { _ => 1, E::A => 2 }; }",
                               "UnreachablePattern"),
    "arm-scope": ("enum E { A(i32), B } fn f(e:E) { match e { E::A(x) => x, E::B => x }; }",
                  "UndeclaredVariable"),
    "arm-immutable": ("enum E { A(i32) } fn f(e:E) { match e { E::A(x) => x = 3 } }",
                      "AssignImmutable"),
    "arm-escape": ("enum E { A(i32) } fn f(e:E) -> &i32 { match e { E::A(x) => &x } }",
                   "DanglingReference"),
    "payload-escape": ("enum E { A(&i32) } fn f() -> E { let x = 2; E::A(&x) }", "DanglingReference"),
    "arm-borrow": ("enum E { A(i32) } fn f(e:E) { match e { E::A(mut x) => "
                   "{ let r = &x; x = 2; *r; } } }", "BorrowConflict"),
    "arm-exclusive": ("fn f(b:bool, mut x:i32) -> i32 { let r = match b { true => &mut x, "
                      "false => &mut x }; *r }", None),
    "arm-break-types": ("fn f(b:bool) { loop { match b { true => break 1, _ => break false } } }",
                        "BreakTypeMismatch"),
    "nested-arm-loan": ("enum E { A(&i32) } fn f(mut x:i32) -> i32 { "
                        "let p = match E::A(&x) { E::A(r) => match E::A(r) { E::A(s) => s } }; "
                        "x=2; *p }", "BorrowConflict"),
    "arm-result-loan": ("enum E { A(&i32) } fn f(mut x:i32) -> i32 { "
                        "let p = match E::A(&x) { E::A(r) => r }; x = 2; *p }", "BorrowConflict"),
    "arm-result-local": ("enum E { A(&i32) } fn f(x:i32) -> &i32 { "
                         "match E::A(&x) { E::A(r) => r } }", "DanglingReference"),
    "arm-result-forward": ("enum E { A(&i32) } fn f(e:E) -> &i32 { "
                           "match e { E::A(r) => r } }", None),
    "arm-read-before-init": ("fn f(b:bool) { let x:i32; match b { true => x = 1, false => { x; } } }",
                             "UninitializedVariable"),
    "arm-partial-init": ("fn f(b:bool) -> i32 { let x:i32; match b { true => x = 1, false => () } x }",
                         "UninitializedVariable"),
    "arm-complete-init": ("fn f(b:bool) -> i32 { let x:i32; match b { true => x = 1, false => x = 2 } x }",
                          None),
    "arm-skip-init": ("fn f(b:bool) -> i32 { let x:i32; match b { true => return 1, _ => x = 2 } x }",
                      None),
    "arm-nested-break": ("fn f(b:bool) -> i32 { loop { break match b { "
                         "true => break 1, false => break 2 } } }", None),
    "arm-break-operand": ("fn f(b:bool) -> i32 { loop { let n = 2 + match b { "
                          "true => break false, false => 1 }; break n; } }", "BreakTypeMismatch"),
    "arm-returns": ("fn f(b:bool) -> i32 { match b { true => return 1, false => { return 2; } } }", None),
    "for-struct": ("struct S { x:i32 } fn f(a:[S;2]) -> i32 { let mut n = 0; "
                   "for v in a { n = n + v.x; } n }", None),
    "constant-index": ("fn f(a:[i32;2]) -> i32 { a[1] }", None),
    "index-edges": ("fn f(a:[i32;2]) -> i32 { a[0] + a[1] + a[2 - 1] }", None),
    "index-wrapping": ("fn f(a:[i32;2]) -> i32 { a[65536 * 65536] + a[-2147483648 % -1] }", None),
    "index-end": ("fn probe() -> i32 { let a = [1, 2]; a[2] }", "OutOfBoundsAccess"),
    "index-large": ("fn f(a:[i32;2]) { a[3]; }", "OutOfBoundsAccess"),
    "index-negative": ("fn f(a:[i32;2]) { a[-1]; }", "OutOfBoundsAccess"),
    "index-min": ("fn f(a:[i32;2]) { a[-2147483648]; }", "OutOfBoundsAccess"),
    "index-parentheses": ("fn f(a:[i32;2]) { a[(2)]; }", "OutOfBoundsAccess"),
    "index-negate": ("fn f(a:[i32;2]) { a[-(1)]; }", "OutOfBoundsAccess"),
    "index-add": ("fn f(a:[i32;2]) { a[1 + 2]; }", "OutOfBoundsAccess"),
    "index-overflow": ("fn f(a:[i32;2]) { a[-2147483648 / -1]; }", "OutOfBoundsAccess"),
    "index-div-zero": ("fn f(a:[i32;2]) { a[1 / 0]; }", "OutOfBoundsAccess"),
    "index-empty": ("fn f(a:[i32;0]) { a[0]; }", "OutOfBoundsAccess"),
    "index-nested": ("fn f(m:[[i32;2];3]) { m[0][2]; }", "OutOfBoundsAccess"),
    "index-write": ("fn f() { let mut a = [1, 2]; a[2] = 0; }", "OutOfBoundsAccess"),
    "dynamic-index": ("fn f(a:[i32;2],i:i32) -> i32 { a[i] }", None),
    "unit-binding": ("fn a() {} fn b() { let mut x = a(); }", None),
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
    "shared-let": ("fn f(mut a: i32) -> i32 { let r = &mut a; let s: &i32 = r; "
                   "let t: &i32 = r; *s + *t }", None),
    "shared-direct": ("fn f(mut x: i32) -> i32 { let s: &i32 = &mut x; *s }", None),
    "shared-call": ("fn read(x: &i32) -> i32 { *x } fn f(mut a: i32) -> i32 { "
                    "let r = &mut a; let b = read(r); *r = 3; read(r) + b }", None),
    "shared-return": ("fn f(x: &mut i32) -> &i32 { x } "
                      "fn g(x: &mut i32) -> &i32 { return x; }", None),
    "shared-assign": ("fn f(r: &mut i32) -> i32 { let s: &i32; s = r; *s }", None),
    "shared-aggregate": ("fn f(x: &mut i32, y: &mut i32) -> i32 { "
                         "let t: (&i32, [&i32; 2]) = (x, [x, y]); *t.0 + *t.1[1] }", None),
    "shared-mixed": ("fn f(mut x: i32, y: i32) -> i32 { "
                     "let a: [&i32; 2] = [&mut x, &y]; *a[0] }", None),
    "shared-branch": ("fn f(b: bool, x: &mut i32, y: &i32) -> &i32 { if b { x } else { y } }", None),
    "shared-mutation": ("fn f(x: &mut i32) { let s: &i32 = x; *s = 2; }", "AssignImmutable"),
    "shared-conflict": ("fn f(x: &mut i32) { let s: &i32 = x; *x = 2; *s; }", "BorrowConflict"),
    "shared-dangling": ("fn f() -> &i32 { let mut a = 1; let r = &mut a; r }", "DanglingReference"),
    "reverse-let": ("fn f(r: &i32) { let s: &mut i32 = r; }", "TypeMismatch"),
    "reverse-arg": ("fn f(r: &i32) { g(r); } fn g(x: &mut i32) {}", "ArgTypeMismatch"),
    "reverse-return": ("fn f(r: &i32) -> &mut i32 { r }", "FuncReturnMismatch"),
    "reverse-array": ("fn f(r: &i32) { let a: [&mut i32; 1] = [r]; }", "TypeMismatch"),
    "invariant-target": ("fn f(r: &mut &mut i32) { let s: &mut &i32 = r; }", "TypeMismatch"),
    "last-write": ("fn f() -> i32 { let mut a = 1; let r = &mut a; *r = 2; let b = a; b }", None),
    "last-read": ("fn f(mut a: i32) { let r = &a; *r; let s = &mut a; *s = 2; }", None),
    "last-call": ("fn read(x: &i32) -> i32 { *x } fn f(mut a: i32) -> i32 { "
                  "let r = &mut a; read(r); a }", None),
    "last-reborrow": ("fn f(r: &mut i32) { let s: &i32 = r; *s; *r = 2; }", None),
    "last-chain": ("fn f(mut a: i32) -> i32 { let r = &mut a; let s: &i32 = r; "
                   "let b = *s; *r = 2; b + a }", None),
    "last-explicit": ("fn f(mut a: i32) -> i32 { let r = &mut a; let s = &mut *r; "
                      "*s = 1; *r = 2; a }", None),
    "last-projection": ("fn f(mut a: [i32; 2]) -> i32 { let r = &mut a[0]; *r = 1; a[0] }", None),
    "live-chain": ("fn f(mut a: i32) { let r = &mut a; let s: &i32 = r; "
                   "let t = s; *s; a = 1; *t; }", "BorrowConflict"),
    "still-live": ("fn f(mut a: i32) { let r = &mut a; *r = 2; a; *r; }", "BorrowConflict"),
    "live-reborrow": ("fn f(mut a: i32) { let r = &a; let s = &mut a; *r; }", "BorrowConflict"),
    "live-alias": ("fn f(mut a: i32) { let r = &a; let s = r; *r; a = 1; *s; }", "BorrowConflict"),
    "live-aggregate": ("fn f(mut a: i32) { let r = &a; let t = (r,); *r; a = 2; *t.0; }",
                       "BorrowConflict"),
    "live-returned-ref": ("fn id(r: &i32) -> &i32 { r } fn f(mut a: i32) { "
                          "let r = &a; let s = id(r); *r; a = 2; *s; }", "BorrowConflict"),
    "live-loop": ("fn f(mut a: i32) { let r = &mut a; while true { *r = 1; a; } }",
                  "BorrowConflict"),
    "shadow-loan": ("fn f(mut a: i32) { let r = &mut a; { let r = 1; r; } a; *r; }",
                    "BorrowConflict"),
    "same-statement": ("fn f(mut a: i32) { let r = &mut a; *r = a; }", "BorrowConflict"),
    "for-counter": ("fn f() -> i32 { let mut x = 0; for mut i in 0..2 { i = i + 1; x = i; } x }", None),
    "for-end": ("fn f() -> i32 { let mut n = 2; for i in 0..n { n = n - 1; } n }", None),
    "for-start": ("fn f(mut n: i32) { for i in n..{ n = 5; 2 } { n = n + i; } }", None),
    "for-copy": ("fn f() -> i32 { let mut a = [0, 1]; for v in a { a[1] = v; } a[1] }", None),
    "for-control": ("fn f() { for i in 2..2 { break; } for i in 5..2 { continue; } "
                    "for i in 0..3 { for j in [0, 1] { if i == j { continue; } break; } } }", None),
    "recover-statements": ("fn f() { let a = ; let b = ; } fn g() { let c = ; }", "UnexpectedToken"),
    "recover-items": ("fn bad(x: ) {} fn a() { let x = ; fn b() { let y = ; }", "UnexpectedToken"),
    "recover-scopes": ("fn f() { true && ; if true {} else ; while true ; let a = ; }",
                       "UnexpectedToken"),
    "warn-return": ("fn f() { return; 1; 2; }", None),
    "warn-zero": ("fn f(x:i32) -> i32 { x / 0 + x % 0 + x / (1 - 1) }", None),
    "warn-divisor": ("fn f(x:i32) -> i32 { 1 / x + x % (3 - 1) }", None),
    "warn-tabs": ("fn f() {\n\t1 /\t0;\n}", None),
    "warn-mixed": ("fn f() { let a = 1; return; 2; }", None),
    "warn-short-circuit": ("fn f(b: bool) -> i32 { loop { b && { break 1; true }; break 0; } }", None),
    "warn-unreachable-tail": ("fn f(x: &i32) { return; (x, x) }", None),
    "warn-conditional-break": ("fn f(b: bool) -> i32 { loop { if b { break; } return 1; } 2 }", None),
    "warn-jumps": ("fn f() { while true { continue; 1; } loop { break; 1; } 2; }", None),
    "warn-shadow": ("fn f() { let x = 1; let x = 2; let _quiet = 3; &x; }", None),
    "warn-with-error": ("fn f() { let a = 1; return; missing(); }", "UndefinedFunction"),
    "warn-none": ("fn f(x: i32) { let mut a = x; &mut a; let b = 1; &b; {} }", None),
    "for-bool": ("fn f(a: [bool; 3]) { for b in a { let x: bool = b; } }", None),
    "for-array": ("fn f(a: [[i32; 2]; 3]) { for row in a { row[1]; } }", None),
    "for-tuple": ("fn f(a: [(i32, i32); 2]) { for t in a { t.0; } }", None),
    "for-ref": ("fn f(a: [&i32; 2]) { for r in a { *r; } }", None),
}


DIAGNOSTICS = {
    "missing-brace": {"(row: 1, col: 9)": 1, "|         ^": 1},
    "missing-brace-newline": {"(row: 2, col: 1)": 1, "| ^": 1},
    "index-add": {"数组长度为 2，索引 3 越界": 1},
    "index-min": {"数组长度为 2，索引 -2147483648 越界": 1},
    "index-div-zero": {"Warning[DivisionByZero]": 1, "数组长度为 2，索引 -1 越界": 1},
    "recover-statements": {"Error[UnexpectedToken]": 3},
    "recover-items": {"Error[UnexpectedToken]": 4},
    "recover-scopes": {"Error[UnexpectedToken]": 4},
    "warn-return": {"Warning[UnreachableCode]": 1},
    "warn-zero": {"Warning[DivisionByZero]": 3},
    "warn-divisor": {"Warning[": 0},
    "warn-tabs": {"(row: 2, col: 9)": 1, "    1 / 0;": 1, "|         ^": 1},
    "warn-mixed": {"Warning[UnusedVariable]": 1, "Warning[UnreachableCode]": 1},
    "warn-short-circuit": {"Warning[UnreachableCode]": 1},
    "warn-unreachable-tail": {"Warning[UnreachableCode]": 1},
    "warn-conditional-break": {"Warning[": 0},
    "warn-jumps": {"Warning[UnreachableCode]": 2},
    "warn-shadow": {"Warning[UnusedVariable]": 1},
    "warn-with-error": {"Warning[UnusedVariable]": 1, "Warning[UnreachableCode]": 1},
    "warn-none": {"Warning[": 0},
}

# Match the values used inside the loop against the snapshots before its header.
LOOP_IR = {
    "for-counter": rb"(%\d+) = 0.*?_start:.*?if \1 >= .*?::i = \1\b.*?\1 = \1 \+ 1",
    "for-end": rb"(%\d+) = f::n.*?_start:.*?if %\d+ >= \1 goto",
    "for-start": rb"(%\d+) = f::n.*?f::n = 5.*?_start:.*?if \1 >=",
    "for-copy": rb"(%\d+) = f::a.*?_start:.*?::v = \1\[",
}


def run(source, mode, error, opt="", expected=None, diagnostics=None):
    flags = [*mode.split(), *opt.split()]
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
        outputs = list(Path(tmp).iterdir()) if error or not mode else list(Path(tmp).glob("output.*"))
        if error:
            ok = result.returncode == 1 and not outputs and error in result.stderr
            if error == "Error[DuplicateFunction]":
                ok = ok and result.stderr.count("Error[") == 1
        elif not mode:
            ok = result.returncode == 0 and not outputs
        else:
            output = Path(tmp) / ("output.ir" if mode == "--ir" else "output.s")
            ok = result.returncode == 0 and outputs == [output] and output.stat().st_size > 0

            if ok:
                data = output.read_bytes()
                if expected is not None and expected != data:
                    print(f"FAIL {name} output differs from equivalent option")
                    return "FAIL", None

        if diagnostics is None:
            diagnostics = DIAGNOSTICS.get(source.stem, {})
        for diagnostic, count in diagnostics.items():
            if result.stderr.count(diagnostic) != count:
                print(f"FAIL {name} expected {count} occurrences of {diagnostic}")
                ok = False
        if data and mode == "--asm" and source.stem in ("for-struct", "constant-index", "dynamic-index"):
            for op in (b"bltu", b"ebreak"):
                if (op in data) != (source.stem == "dynamic-index"):
                    print(f"FAIL {name} unexpected bounds code for {op!r}")
                    ok = False
        if data and mode == "--ir" and not opt and source.stem in LOOP_IR:
            if not re.search(LOOP_IR[source.stem], data, re.DOTALL):
                print(f"FAIL {name} missing loop snapshot")
                ok = False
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

    def test(source, mode, error=None, opt="", expected=None, diagnostics=None):
        if error and opt != "-O2":
            error = f"Error[{error}]"
        status, data = run(source, mode, error, opt, expected, diagnostics)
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

        for name, suppress, kind in [
            ("warn-zero", "-Wno-div-by-zero", "DivisionByZero"),
            ("warn-shadow", "-Wno-unused", "UnusedVariable"),
            ("warn-return", "-Wno-unreachable", "UnreachableCode"),
        ]:
            source = Path(tmp) / f"{name}.rs"
            for mode in ("--ir", "--asm"):
                for flags in (suppress, "-w", f"{suppress} -Werror", "-Werror --no-warnings"):
                    test(source, mode, opt=flags, diagnostics={"Warning[": 0})
                test(source, mode, kind, "-Werror", diagnostics={"Warning[": 0})

        mixed = Path(tmp) / "warn-mixed.rs"
        test(mixed, "--ir --asm", "UnreachableCode", "-Werror -Wno-unused",
             diagnostics={"UnusedVariable": 0, "1 error emitted": 1})
        test(mixed, "", "UnusedVariable", "-Werror",
             diagnostics={"Error[UnreachableCode]": 1, "2 errors emitted": 1})
        test(mixed, "", opt="-Wno-unused -Wno-unreachable -Werror", diagnostics={"Warning[": 0})

    print(f"{counts['PASS']} passed, {counts['FAIL']} failed, {counts['XFAIL']} xfailed")
    return int(counts["FAIL"] != 0)


if __name__ == "__main__":
    raise SystemExit(main())
