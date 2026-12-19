// Mirrors tests/bench/cond.nife.
// The bound is opaque so the trip count is not constant-folded; LLVM is free
// to vectorize the conditional loop (a legitimate Rust compiler advantage).
use std::hint::black_box;

fn main() {
    let limit = black_box(20_000_000i32);
    let mut i: i32 = 0;
    let mut t: i32 = 0;
    while i < limit {
        if (i & 3) == 0 && (i & 7) != 1 {
            t = t.wrapping_add(1);
        }
        i += 1;
    }
    println!("{}", t);
}
