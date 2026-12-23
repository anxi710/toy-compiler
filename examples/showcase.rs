struct Point {
    x: i32,
    y: i32,
}

enum Step {
    Move(i32, i32),
    Reflect,
}

fn advance(p: &mut Point, step: Step) {
    match step {
        Step::Move(dx, dy) => {
            (*p).x = (*p).x + dx;
            (*p).y = (*p).y + dy;
        }
        Step::Reflect => (*p).x = -(*p).x,
    }
}

fn abs(n: i32) -> i32 {
    if n < 0 { -n } else { n }
}

fn distance(p: &Point) -> i32 {
    abs((*p).x) + abs((*p).y)
}

fn even(n: i32) -> bool {
    n == 0 || odd(n - 1)
}

fn odd(n: i32) -> bool {
    n != 0 && even(n - 1)
}

fn main0() -> i32 {
    let path = [
        Step::Move(3, -2),
        Step::Reflect,
        Step::Move(1, 4),
        Step::Move(-2, 1)
    ];
    let mut p = Point { x: 0, y: 0 };
    let mut checksum = 0;
    for step in path {
        advance(&mut p, step);
        let d = distance(&p);
        let weight = if !even(d) { 3 } else { 1 };
        checksum = (checksum * 7 + weight * d) % 251;
    }
    checksum
}
