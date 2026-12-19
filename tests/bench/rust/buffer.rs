// Mirrors tests/bench/buffer.nife: fill and read a 4 MB byte buffer.
use std::hint::black_box;

fn main() {
    let size = 4_000_000usize;
    let mut data = vec![0u8; size];
    let mut i = 0usize;
    while i < size {
        data[i] = ((i * 31 + 7) & 255) as u8;
        i += 1;
    }
    let data = black_box(data);
    let mut sum: i32 = 0;
    i = 0;
    while i < size {
        sum = sum.wrapping_add(data[i] as i32);
        i += 1;
    }
    println!("{}", sum);
}
