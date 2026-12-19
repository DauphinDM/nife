// Mirrors tests/bench/hex.nife: hex encode 2 MB then TryDecode 3 times into a
// preallocated 2 MB buffer and compare with the original.
// Rust std has no hex codec; table-driven scalar encode/decode equivalent.
use std::hint::black_box;

const HEX: &[u8; 16] = b"0123456789abcdef";

fn encode(data: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; data.len() * 2];
    let mut i = 0usize;
    while i < data.len() {
        let b = data[i];
        out[i * 2] = HEX[(b >> 4) as usize];
        out[i * 2 + 1] = HEX[(b & 15) as usize];
        i += 1;
    }
    out
}

fn try_decode(text: &[u8], dest: &mut [u8]) -> Option<usize> {
    if text.len() % 2 != 0 || text.len() / 2 > dest.len() {
        return None;
    }
    let mut i = 0usize;
    while i < text.len() {
        let high = match text[i] {
            b'0'..=b'9' => text[i] - b'0',
            b'a'..=b'f' => text[i] - b'a' + 10,
            b'A'..=b'F' => text[i] - b'A' + 10,
            _ => return None,
        };
        let low = match text[i + 1] {
            b'0'..=b'9' => text[i + 1] - b'0',
            b'a'..=b'f' => text[i + 1] - b'a' + 10,
            b'A'..=b'F' => text[i + 1] - b'A' + 10,
            _ => return None,
        };
        dest[i / 2] = (high << 4) | low;
        i += 2;
    }
    Some(text.len() / 2)
}

fn compare(a: &[u8], b: &[u8]) -> i32 {
    let n = a.len().min(b.len());
    let mut i = 0;
    while i < n {
        if a[i] != b[i] {
            return a[i] as i32 - b[i] as i32;
        }
        i += 1;
    }
    a.len() as i32 - b.len() as i32
}

fn main() {
    let size = 2_000_000usize;
    let mut data = vec![0u8; size];
    let mut i = 0usize;
    while i < size {
        data[i] = ((i * 17 + 5) & 255) as u8;
        i += 1;
    }
    let encoded = encode(&data);
    let mut decoded = vec![0u8; size];
    let mut total = 0usize;
    let mut runs = 0;
    while runs < 3 {
        if let Some(n) = try_decode(&encoded, &mut decoded) {
            total += n;
        }
        runs += 1;
    }
    let _ = black_box(total);
    println!("{}", compare(&data, &decoded));
}
