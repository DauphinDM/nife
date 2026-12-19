// Mirrors tests/bench/add.nife: a simple inlinable Add called in a loop.
// LLVM collapses `t += 1` repeated N times into `t = N`; black_box on the
// update keeps the 50M-iteration loop doing the same work as the Nife fixture.
use std::hint::black_box;

#[inline]
fn add(a: i32, b: i32) -> i32 {
    a.wrapping_add(b)
}

fn main() {
    let limit = black_box(50_000_000i32);
    let mut i: i32 = 0;
    let mut t: i32 = 0;
    while i < limit {
        t = black_box(add(t, 1));
        i += 1;
    }
    println!("{}", t & 1);
}
