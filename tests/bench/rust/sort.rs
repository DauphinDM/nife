// Mirrors tests/bench/sort.nife: LCG-fill 50,000 packed i32s and sort 10 rounds.
// Algorithmic difference: Nife's Sort.Ascending is a library 3-pass 11-bit LSD
// radix sort; idiomatic Rust std uses Vec::sort_unstable (comparison sort).
use std::hint::black_box;

fn fill(data: &mut [i32]) {
    let mut seed: i32 = 123_456_789;
    let mut i = 0usize;
    while i < data.len() {
        seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345) & 0x7FFF_FFFF;
        data[i] = seed;
        i += 1;
    }
}

fn main() {
    let count = 50_000usize;
    let mut data = vec![0i32; count];
    fill(&mut data);
    let mut sum: i32 = 0;
    let mut r = 0;
    while r < 10 {
        fill(&mut data);
        data.sort_unstable();
        let ends = data[0].wrapping_add(data[count - 1]);
        sum = sum.wrapping_add(ends) & 0x7FFF_FFFF;
        r += 1;
    }
    let _ = black_box(&data);
    println!("{}", sum);
}
