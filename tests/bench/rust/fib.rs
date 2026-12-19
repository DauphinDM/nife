// Mirrors tests/bench/fib.nife (naive recursive Fibonacci).
use std::hint::black_box;

fn fib(n: i32) -> i32 {
    if n < 2 {
        n
    } else {
        fib(n - 1).wrapping_add(fib(n - 2))
    }
}

fn main() {
    println!("{}", fib(black_box(32)));
}
