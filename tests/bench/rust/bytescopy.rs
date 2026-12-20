// Mirrors tests/bench/bytescopy.nife: 30 rounds of 1 MiB copy and overlapping move.
use std::hint::black_box;

fn main() {
    let size = 1_048_576usize;
    let mut source = vec![0u8; size];
    let mut work = vec![0u8; size];
    let mut i = 0usize;
    while i < size {
        source[i] = ((i * 7 + 3) & 255) as u8;
        i += 1;
    }
    let mut ok: i32 = 0;
    let mut round = 0;
    while round < 30 {
        work.copy_from_slice(&source);
        ok += 1;
        work.copy_within(1..size, 0);
        ok += 1;
        let _ = black_box(work.as_ptr());
        round += 1;
    }
    let _ = black_box(&work);
    let _ = black_box(&source);
    println!("{}", ok);
}
