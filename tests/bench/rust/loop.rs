// Mirrors tests/bench/loop.nife.
// The loop bound passes through black_box so LLVM cannot fold the whole loop
// to a closed-form constant; the loop body itself is unchanged.
use std::hint::black_box;

fn main() {
    let limit = black_box(20_000_000i32);
    let mut sum: i32 = 0;
    let mut i: i32 = 0;
    while i < limit {
        sum = sum.wrapping_add(i.wrapping_mul(3).wrapping_add(i >> 1));
        i += 1;
    }
    println!("{}", sum);
}
