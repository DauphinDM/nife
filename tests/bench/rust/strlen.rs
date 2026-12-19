// Mirrors tests/bench/strlen.nife: repeated length of an immutable string.
// LLVM turns `t += len` into `t = n * len`; black_box on the length keeps the
// per-iteration add that the Nife fixture measures.
use std::hint::black_box;

fn main() {
    let s = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    let limit = black_box(20_000_000i32);
    let mut i: i32 = 0;
    let mut t: i32 = 0;
    while i < limit {
        t = t.wrapping_add(black_box(s.len() as i32));
        i += 1;
    }
    println!("{}", t & 65535);
}
