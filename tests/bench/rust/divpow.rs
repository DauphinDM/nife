// Mirrors tests/bench/divpow.nife: division/modulo by powers of two.
fn main() {
    let mut i: i32 = -10_000_000;
    let mut sum: i32 = 0;
    while i < 10_000_000 {
        sum = sum.wrapping_add((i / 8).wrapping_add(i % 8));
        i += 1;
    }
    println!("{}", sum);
    let u: u32 = 4_000_000_000;
    println!("{}", (u / 16).wrapping_add(u % 16));
    let x: i64 = -900_000_000_000;
    println!("{}", (x / 1024).wrapping_add(x % 1024));
}
