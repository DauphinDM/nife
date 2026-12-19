// Mirrors tests/bench/magicdiv64.nife: constant 64-bit division/modulo.
fn main() {
    let mut acc: i32 = 0;
    let mut x: i64 = -1_000_000_000_000;
    let mut u: u64 = 18_446_744_073_709_551_615;
    let mut i: i32 = 0;
    while i < 3_000_000 {
        let q = x / 97;
        let r = x % 97;
        let uq = u / 1000;
        let ur = u % 1000;
        acc = acc
            .wrapping_mul(31)
            .wrapping_add(q as i32)
            .wrapping_add(r as i32)
            .wrapping_add(uq as i32)
            .wrapping_add(ur as i32)
            & 2_147_483_647;
        x = x.wrapping_mul(48271).wrapping_add(11);
        u = u.wrapping_mul(48271).wrapping_add(11);
        i += 1;
    }
    println!("{}", acc);
}
