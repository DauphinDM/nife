// Mirrors tests/bench/base64.nife: encode 3 MB then TryDecode 3 times into a
// preallocated 3 MB buffer and compare with the original.
// Nife calls its stdlib Base64.nife/native Buffer codecs; this is a scalar
// table-driven Rust std equivalent (no external crates).
use std::hint::black_box;

const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

const fn make_dec() -> [u8; 256] {
    let mut t = [255u8; 256];
    let mut i = 0usize;
    while i < 64 {
        t[TABLE[i] as usize] = i as u8;
        i += 1;
    }
    t
}

static DEC: [u8; 256] = make_dec();

fn encode(data: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; (data.len() + 2) / 3 * 4];
    let mut i = 0usize;
    let mut j = 0usize;
    while i + 3 <= data.len() {
        let a = data[i] as u32;
        let b = data[i + 1] as u32;
        let c = data[i + 2] as u32;
        let v = (a << 16) | (b << 8) | c;
        out[j] = TABLE[((v >> 18) & 63) as usize];
        out[j + 1] = TABLE[((v >> 12) & 63) as usize];
        out[j + 2] = TABLE[((v >> 6) & 63) as usize];
        out[j + 3] = TABLE[(v & 63) as usize];
        i += 3;
        j += 4;
    }
    if i < data.len() {
        let a = data[i] as u32;
        let b = if i + 1 < data.len() { data[i + 1] as u32 } else { 0 };
        let c = if i + 2 < data.len() { data[i + 2] as u32 } else { 0 };
        let v = (a << 16) | (b << 8) | c;
        out[j] = TABLE[((v >> 18) & 63) as usize];
        out[j + 1] = TABLE[((v >> 12) & 63) as usize];
        out[j + 2] = if i + 1 < data.len() { TABLE[((v >> 6) & 63) as usize] } else { b'=' };
        out[j + 3] = if i + 2 < data.len() { TABLE[(v & 63) as usize] } else { b'=' };
    }
    out
}

fn try_decode(text: &[u8], dest: &mut [u8]) -> Option<usize> {
    if text.is_empty() {
        return Some(0);
    }
    if text.len() % 4 != 0 {
        return None;
    }
    let mut end = text.len();
    let mut padding = 0usize;
    if text[end - 1] == b'=' {
        end -= 1;
        padding += 1;
        if text[end - 1] == b'=' {
            end -= 1;
            padding += 1;
        }
    }
    if text[..end].iter().any(|&c| DEC[c as usize] == 255) {
        return None;
    }
    if padding > 0 {
        if text[end..].iter().any(|&c| c != b'=') {
            return None;
        }
        let last = DEC[text[end - 1] as usize] as u32;
        let mask = (1u32 << (padding * 2)) - 1;
        if last & mask != 0 {
            return None;
        }
    }
    let out_len = text.len() / 4 * 3 - padding;
    if out_len > dest.len() {
        return None;
    }
    let mut i = 0usize;
    let mut j = 0usize;
    while i + 4 <= end {
        let d0 = DEC[text[i] as usize] as u32;
        let d1 = DEC[text[i + 1] as usize] as u32;
        let d2 = DEC[text[i + 2] as usize] as u32;
        let d3 = DEC[text[i + 3] as usize] as u32;
        dest[j] = ((d0 << 2) | (d1 >> 4)) as u8;
        dest[j + 1] = ((d1 << 4) | (d2 >> 2)) as u8;
        dest[j + 2] = ((d2 << 6) | d3) as u8;
        i += 4;
        j += 3;
    }
    if i < end {
        let mut bits = 0u32;
        let mut pending = 0u32;
        while i < end {
            pending = (pending << 6) | DEC[text[i] as usize] as u32;
            bits += 6;
            if bits >= 8 {
                bits -= 8;
                dest[j] = (pending >> bits) as u8;
                j += 1;
                pending &= (1u32 << bits) - 1;
            }
            i += 1;
        }
    }
    Some(j)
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
    let size = 3_000_000usize;
    let mut data = vec![0u8; size];
    let mut i = 0usize;
    while i < size {
        data[i] = ((i * 13) & 255) as u8;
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
