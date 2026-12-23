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
    cc: tuple = ()


C_WRAPPER = """
typedef struct { int x; } One;
typedef struct { int v[2]; } Two;
typedef struct { int x, y; } Pair;
typedef struct { int x; const int *p; } Tagged;
typedef struct { int v[3]; } Three;
typedef struct { int v[4]; } Four;
typedef struct { int v[5]; } Five;
typedef struct { int tag; } Color;
typedef struct { int tag; union { int n; Pair p; } data; } Message;
typedef struct { int tag; union { int n; Tagged t; } data; } Wide;
extern Pair named_pair(Pair);
extern Tagged named_tagged(Tagged);
extern Five named_five(Five);
extern Color next_color(Color);
extern Message message(Message);
extern Wide wide(Wide, const int *);
extern One single(One);
extern Two twice(Two);
extern Pair swap_pair(Pair);
extern Tagged tagged(Tagged);
extern Three split(int, int, int, int, int, int, int, Three, Four, int);
extern Four reverse(Four);
extern Five large(Five, int);
extern Four outbound(const int *);

Four __wrap_foreign(One a, Two b, Pair c, Tagged d, Three e, Four f, Five g) {
    return (Four){{a.x + b.v[1], c.y + *d.p, e.v[2] + f.v[0], f.v[3] + g.v[4]}};
}

int probe(void) {
    int val = 37;
    One a = single((One){-9});
    Two b = twice((Two){{-1, 19}});
    Pair c = swap_pair((Pair){13, -21});
    Tagged d = tagged((Tagged){5, &val});
    Four e = reverse((Four){{-3, 4, 7, -8}});
    Three f = split(1, 2, 3, 4, 5, 6, 7, (Three){{8, 9, -10}}, e, 11);
    Five g = large((Five){{-1, 2, 3, 4, 5}}, 6);
    Four h = outbound(&val);
    Pair i = named_pair((Pair){7, -9});
    Tagged j = named_tagged((Tagged){-4, &val});
    Five k = named_five((Five){{11, 12, 13, 14, 15}});
    Color l = next_color((Color){1});
    Message m = message((Message){1, {.p = {17, -20}}});
    Wide n = wide((Wide){1, {.n = -7}}, &val);
    Wide o = wide(n, &val);
    return i.x == -9 && i.y == 7 && j.x == 33 && j.p == &val
        && k.v[0] == 11 && k.v[4] == 26 && l.tag == 0
        && m.tag == 0 && m.data.n == -3 && n.tag == 2 && n.data.t.x == -7
        && n.data.t.p == &val && o.tag == 1 && o.data.n == 30
        && a.x == -8 && b.v[0] == -2 && b.v[1] == 38
        && c.x == -21 && c.y == 13 && d.x == 42 && d.p == &val
        && e.v[0] == -8 && e.v[1] == 7 && e.v[2] == 4 && e.v[3] == -3
        && f.v[0] == 36 && f.v[1] == 1 && f.v[2] == -2
        && g.v[0] == -1 && g.v[1] == 2 && g.v[2] == 3 && g.v[3] == 4 && g.v[4] == 11
        && h.v[0] == 4 && h.v[1] == 42 && h.v[2] == 19 && h.v[3] == 31;
}
"""


def c_compiler():
    if shutil.which("clang"):
        targets = subprocess.run(["clang", "--print-targets"], capture_output=True, text=True)
        if "riscv64" in targets.stdout:
            return ("clang", "--target=riscv64-linux-gnu")
    if shutil.which("riscv64-linux-gnu-gcc"):
        return ("riscv64-linux-gnu-gcc",)


def cases():
    fixtures = ROOT / "test"
    yield Case("all_in_one", fixtures / "all_in_one.rs", 20, entry="main0")
    for name, args in [("8-1", ()), ("8-2", ((7, 8, 9),)), ("9-1", ()),
                       ("9-2", ((7, 8),)), ("redefine", (3, (7, 8)))]:
        yield Case(name, fixtures / f"{name}.rs", None, args, "main")
    for fn in ("foo1", "foo2"):
        yield Case(f"6-2/{fn}", fixtures / "6-2.rs", entry=fn)

    if cc := c_compiler():
        yield Case("C interop", """
            struct Pair { x:i32, y:i32 }
            struct Tagged { x:i32, p:&i32 }
            struct Five { v:[i32;5] }
            fn named_pair(p:Pair) -> Pair { Pair { y:p.x, x:p.y } }
            fn named_tagged(t:Tagged) -> Tagged { Tagged { p:t.p, x:t.x + *t.p } }
            fn named_five(mut f:Five) -> Five { f.v[4] = f.v[0] + f.v[4]; f }
            enum Color { Red, Blue }
            fn next_color(c:Color) -> Color {
                match c { Color::Red => Color::Blue, Color::Blue => Color::Red }
            }
            enum Message { N(i32), P(i32,i32) }
            fn message(m:Message) -> Message {
                match m { Message::P(x,y) => Message::N(x+y), Message::N(n) => Message::P(0,n) }
            }
            enum Wide { Empty, N(i32), T(i32,&i32) }
            fn wide(w:Wide, p:&i32) -> Wide {
                match w {
                    Wide::Empty => Wide::Empty,
                    Wide::N(n) => Wide::T(n,p),
                    Wide::T(x,q) => Wide::N(x + *q),
                }
            }
            fn single(a:(i32,)) -> (i32,) { (a.0 + 1,) }
            fn twice(a:[i32;2]) -> [i32;2] { [a[0] * 2, a[1] * 2] }
            fn swap_pair(p:(i32,i32)) -> (i32,i32) { (p.1, p.0) }
            fn tagged(t:(i32,&i32)) -> (i32,&i32) { (t.0 + *t.1, t.1) }
            fn reverse(a:[i32;4]) -> [i32;4] { [a[3], a[2], a[1], a[0]] }
            fn split(a:i32,b:i32,c:i32,d:i32,e:i32,f:i32,g:i32,
                     t:[i32;3], q:[i32;4], n:i32) -> [i32;3] {
                [a + b + c + d + e + f + g + t[0], t[1] + q[0], t[2] + q[3] + n]
            }
            fn large(mut a:[i32;5], n:i32) -> [i32;5] {
                a[4] = a[4] + n;
                a
            }
            fn foreign(a:(i32,), b:[i32;2], c:(i32,i32), d:(i32,&i32),
                       e:[i32;3], f:[i32;4], g:[i32;5]) -> [i32;4] { [0,0,0,0] }
            fn outbound(p:&i32) -> [i32;4] {
                foreign((1,),[2,3],(4,5),(6,p),[7,8,9],[10,11,12,13],[14,15,16,17,18])
            }""", 1, cc=cc)
    else:
        print("SKIP C interop: no C compiler for RV64")

    minimum = -(2**31)
    for expr, arg, result in [
        ("17 - x", 5, 12), ("30 / x", 6, 5),
        ("x + 2047", 10, 2057), ("x - 2048", 10, -2038),
        ("x + 2048", 10, 2058), ("x - 2049", 10, -2039),
        ("x + 1", 2147483647, minimum), ("x - 1", minimum, 2147483647),
        ("65536 * x", 32768, minimum), ("x * 2", minimum, 0),
        ("x * 3", 2147483647, 2147483645), ("42 / x", 0, -1),
        ("x / (0 - 1)", minimum, minimum), ("x / 0", 17, -1),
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
        fn probe(i: i32) -> bool {
            let a = [true];
            false && a[i] || true || a[i + 1]
        }""", 1, (1,))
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
    yield Case("stack args and pair result", many, (650, -4), tuple(range(1, 13)), "many")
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
    yield Case("singleton result", "fn probe(x: i32) -> (i32,) { (x,) }", (43,), (43,))
    yield Case("array result", "fn probe(x: i32) -> [i32; 2] { [x, x + 1] }", (7, 8), (7,))

    yield Case("empty array and unit tuple", """
        fn empty(a: [i32; 0], b: ((),)) -> [i32; 0] { a }
        fn tail(a: [i32; 0], x: i32, b: ((),), y: i32) -> i32 { x * 10 + y }
        fn probe(a: [i32; 0], x: i32, y: i32) -> i32 {
            tail(empty(a, ((),)), x, ((),), y)
        }""", 73, ((), 7, 3))
    yield Case("12-byte result", """
        fn probe(mut a: [i32; 3], n: i32) -> [i32; 3] {
            a[1] = a[1] + n;
            a
        }""", (-7, 11, -5), ((-7, 9, -5), 2))
    yield Case("16-byte tuple argument", """
        fn probe(x: (i32, &i32)) -> (i32, &i32) { (x.0 + *x.1, x.1) }
        """, (39, REF), ((2, REF),))
    yield Case("large input and sret", """
        fn probe(mut a: [i32; 5], x: i32) -> [i32; 5] {
            a[3] = a[0] + x;
            a
        }""", (1, 2, 3, 10, 5), ((1, 2, 3, 4, 5), 9))
    yield Case("sret shifts split argument", """
        fn probe(a:i32,b:i32,c:i32,d:i32,e:i32,f:i32,p:[i32;4],x:i32) -> [i32;5] {
            [a + f, p[0], p[1], p[2], p[3] + x]
        }""", (7, 7, 8, 9, 21), (1, 2, 3, 4, 5, 6, (7, 8, 9, 10), 11))
    yield Case("outgoing sret and split argument", """
        fn build(a:i32,b:i32,c:i32,d:i32,e:i32,f:i32,p:[i32;4],x:i32) -> [i32;5] {
            [a + f, p[0], p[1], p[2], p[3] + x]
        }
        fn probe(x:i32) -> i32 {
            let r = build(x,2,3,4,5,6,[7,8,9,10],x);
            r[0] + r[1] + r[2] + r[3] + r[4]
        }""", 62, (11,))
    yield Case("split and stacked aggregates", """
        fn calc(a:i32,b:i32,c:i32,d:i32,e:i32,f:i32,g:i32,p:[i32;3],
                q:[i32;4],r:(i32,i32),mut s:[i32;5],t:i32) -> i32 {
            s[0] = s[0] + t;
            a + g + p[0] + p[2] + q[0] + q[3] + r.0 + r.1 + s[0]
        }
        fn probe(x:i32) -> i32 {
            let s = [17,18,19,20,21];
            let y = calc(1,2,3,4,5,6,7,[8,9,10],[11,12,13,14],(15,16),s,x);
            y + s[0]
        }""", 138, (22,))
    yield Case("argument cycles and repeated sources", """
        fn f(a:i32,b:i32,c:i32,d:i32,e:i32,f:i32,g:i32,h:i32,i:i32) -> i32 {
            a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i
        }
        fn probe(a:i32,b:i32,c:i32,d:i32,e:i32,f:i32,g:i32,h:i32) -> i32 {
            f(b,c,a,e,d,h,a,f,b)
        }""", 172, tuple(range(1, 9)))
    refs = "".join(f"let r{i} = &x;" for i in indices)
    derefs = " + ".join(f"*r{i}" for i in indices)
    yield Case("reference spills across call", f"""
        fn identity(n: i32) -> i32 {{ n }}
        fn probe(x: i32) -> i32 {{ {refs} identity(x) + {derefs} }}
        """, 99, (3,))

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
    yield Case("aligned pair result", "fn probe(x: &i32) -> (i32, &i32) { (*x, x) }",
               (37, REF), (REF,))
    yield Case("pointer array result", "fn probe(x: &i32) -> [&i32; 2] { [x, x] }",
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

    yield Case("struct places and snapshot", """
        fn probe(i:i32) -> i32 {
            let mut a = [(Box { p: Pair { y:4, x:3, } },), (Box { p: Pair { x:1, y:2 } },)];
            let r = &mut a[i].0.p.y;
            *r = *r + 5;
            bump(&mut a[0].0);
            let mut items = [a[0].0, a[1].0];
            let mut n = 0;
            for mut v in items {
                items[1].p.y = 100;
                v.p.x = v.p.x * 10;
                n = n + v.p.x + v.p.y;
            }
            let q = &items[0].p.x;
            n + *q
        }
        struct Box { p:Pair }
        fn bump(b:&mut Box) { (*b).p.x = (*b).p.x + 1; }
        struct Pair { x:i32, y:i32 }
        """, 65, (1,))
    yield Case("struct initialization order", """
        struct S { a:i32, b:i32 }
        fn probe(mut n:i32) -> i32 {
            let s = S { b:n, a:{ n = 7; n } };
            s.a * 10 + s.b
        }""", 73, (3,))
    yield Case("nested enum iteration", """
        fn score(e:E) -> i32 {
            match e {
                E::Empty => return 1,
                E::One(x) => x,
                E::Two(mut x, _) => { let p = &mut x; *p = *p + 3; x }
            }
        }
        struct Row { data:(i32, E) }
        fn probe() -> i32 {
            let a = [Row { data:(2,E::Empty) }, Row { data:(3,E::One(5)) },
                     Row { data:(4,E::Two(7,9)) }];
            let mut n = 0;
            for r in a { n = n + r.data.0 * score(r.data.1); }
            n
        }
        enum E { Empty, One(i32), Two(i32,i32), }
        """, 57)
    yield Case("enum array and reference", """
        enum E { Empty, Ref(&i32), Number(i32) }
        fn read(e:&E) -> i32 {
            match *e { E::Ref(x) => *x, E::Number(x) => x, _ => 0 }
        }
        fn set(e:&mut E) { *e = E::Number(5); }
        fn probe(i:i32) -> i32 {
            let mut a = [E::Empty, E::Ref(&i)];
            set(&mut a[0]);
            read(&a[0]) * 10 + read(&a[1])
        }""", 54, (4,))
    yield Case("unit enum stride", """
        enum Bit { Off, On }
        fn probe() -> [Bit;3] { [Bit::On, Bit::Off, Bit::On] }
        """, (1, 0, 1))
    yield Case("padded aggregate payload", """
        struct Data { p:&i32, n:i32 }
        enum State { Empty, Full(Data,i32) }
        fn wrap(d:Data) -> State { State::Full(d, 9) }
        fn probe(i:i32) -> i32 {
            let a = [State::Empty, wrap(Data { n:2, p:&i })];
            match a[1] { State::Full(d, n) => *d.p * d.n + n, _ => 0 }
        }""", 17, (4,))
    yield Case("match once and scoped bindings", """
        enum E { A(i32), B(i32) }
        fn take(r:&mut i32) -> E { *r = *r + 1; E::B(*r) }
        fn probe() -> i32 {
            let mut x = 3;
            let y = match take(&mut x) { E::A(x) => x, E::B(mut x) => { x = 8; x } };
            x * 10 + y
        }""", 48)
    for value, result in [(-1, 11), (0, 12), (1, 23), (-2147483648, 14)]:
        yield Case(f"literal match {value}", """
            fn probe(i:i32) -> i32 {
                let n = match i { -1 => 1, 0 => 2, -2147483648 => 4, _ => 3, };
                n + match i > 0 { true => { 20 } false => { 10 } }
            }""", result, (value,))
    for flag, result in [(0, 13), (1, 6)]:
        yield Case(f"diverging match arms {flag}", """
            fn probe(b:bool) -> i32 {
                loop {
                    let x = match b { true => break 6, false => 3 };
                    match x { 3 => return 10 + x, _ => break 0 }
                }
            }""", result, (flag,))
    yield Case("struct dynamic bounds", """
        struct S { n:i32 }
        fn probe(i:i32) -> i32 {
            let mut n = 0;
            let a = [S { n:2 }, S { n:3 }];
            for v in a { n = n + v.n + a[i].n; }
            n
        }""", TRAP, (2,))
    for index in (2, -1):
        yield Case(f"dynamic read bounds {index}", """
            fn probe(i: i32) -> i32 { let a = [1, 2]; a[i] }
            """, TRAP, (index,))
        yield Case(f"dynamic write bounds {index}", """
            fn probe(i: i32) -> i32 { let mut a = [1, 2]; a[i] = 7; a[0] }
            """, TRAP, (index,))


def layout(values):
    fields = []
    offset = 0
    for value in values:
        width = 8 if value == REF else 4
        offset = (offset + width - 1) & -width
        fields.append((offset, value))
        offset += width
    return fields, (offset + 7) // 8


def wrapper(case):
    # The first 56 bytes hold outgoing slots. Keep saved sp, return data,
    # a shared pointee, and copies of aggregate arguments above them.
    code = [".text", ".option norvc", ".globl _start", "_start:",
            "addi sp, sp, -512", "sd sp, 56(sp)", "li t1, 37", "sw t1, 128(sp)"]
    checks = [("ld t0, 56(sp)", "sp"), ("lla t0, .Lreturned", "ra")]
    for i in range(12):
        value = 0x1234567800 + i
        code.append(f"li s{i}, {value}")
        checks.append((f"li t0, {value}", f"s{i}"))

    def field(base, offset, value, initialize=False):
        addr = f"{base + offset}(sp)"
        load = "addi t1, sp, 128" if value == REF else f"li t1, {value}"
        width = "d" if value == REF else "w"
        if initialize:
            code.extend([load, f"s{width} t1, {addr}"])
        checks.append((f"l{width} t0, {addr}\n{load}", "t1"))

    slot = 0
    returned = []
    result = case.expected
    if isinstance(result, tuple):
        fields, words = layout(result)
        assert words <= 8
        if words > 2:
            code.append("addi a0, sp, 64")
            checks.append(("addi t0, sp, 64", "a0"))
            slot = 1
        else:
            returned = [f"sd a{i}, {64 + 8*i}(sp)" for i in range(words)]
        for offset, value in fields:
            field(64, offset, value)
    elif isinstance(result, int):
        checks.append((f"li t0, {result}", "a0"))

    def argument(op, source):
        nonlocal slot
        reg = f"a{slot}" if slot < 8 else "t0"
        code.append(f"{op} {reg}, {source}")
        if slot >= 8:
            assert (slot - 8)*8 < 56
            code.append(f"sd t0, {(slot - 8)*8}(sp)")
        slot += 1

    base = 136
    for arg in case.args:
        if arg == REF:
            argument("addi", "sp, 128")
        elif isinstance(arg, tuple):
            fields, words = layout(arg)
            assert base + 8*words <= 512
            for offset, value in fields:
                field(base, offset, value, initialize=True)
            if words > 2:
                argument("addi", f"sp, {base}")
            else:
                for i in range(words):
                    argument("ld", f"{base + 8*i}(sp)")
            base += 8*words
        else:
            argument("li", arg)

    code.extend([f"call {case.entry}", ".Lreturned:", *returned])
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
    objects = ["test.o"]
    if case.cc:
        subprocess.run([*case.cc, "-march=rv64im", "-mabi=lp64", "-O2", "-ffreestanding",
                        "-fno-stack-protector", "-c", "-x", "c", "-", "-o", "wrapper.o"],
                       cwd=directory, input=C_WRAPPER, text=True, check=True, timeout=10)
        # The language has no extern declarations. Redirect the typed stub
        # to the C callee, whose four-element array starts in a7 and ends on the stack.
        objects.extend(["wrapper.o", "--wrap=foreign"])
    subprocess.run([*linker, "-m", "elf64lriscv", "-o", "test.elf", *objects],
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
                        if case.cc:
                            print(f"PASS {case.name} {case.cc[0]} {mode} {backend}")
                    except Exception as exc:
                        print(f"FAIL {case.name} {mode} {backend}: {exc}")
                        failed += 1
    for backend in backends:
        print(f"{backend}: {passed[backend, 'default']} default, {passed[backend, '-O']} -O")
    print(f"{sum(passed.values())} passed, {failed} failed")
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
