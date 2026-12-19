// Mirrors tests/bench/stats.nife: MinMax, Mean and population Variance over
// 500,000 packed i32s, 10 rounds. Variance uses the same compensated summation
// order as Nife's native Buffer.Variance32 (mean from exact i64 sum, then
// Kahan-style correction per element).
fn main() {
    let count = 500_000usize;
    let mut data = vec![0i32; count];
    let mut i = 0usize;
    while i < count {
        data[i] = (i as i32)
            .wrapping_mul(1_103_515)
            .wrapping_add(12_345)
            & 0x7FFF_FFFF;
        i += 1;
    }

    let mut total: f64 = 0.0;
    let mut round = 0;
    while round < 10 {
        let mut mn = data[0];
        let mut mx = data[0];
        let mut sum_i64: i64 = 0;
        for &x in &data {
            if x < mn {
                mn = x;
            }
            if x > mx {
                mx = x;
            }
            sum_i64 += x as i64;
        }
        let mean = sum_i64 as f64 / count as f64;

        let mut sum = 0.0f64;
        let mut correction = 0.0f64;
        for &x in &data {
            let mut term = x as f64 - mean;
            term *= term;
            term -= correction;
            let previous = sum;
            sum += term;
            correction = sum - previous;
            correction -= term;
        }
        let variance = sum / count as f64;

        total += mean + variance + (mn as f64) + (mx as f64);
        round += 1;
    }
    println!("{}", total as i32);
}
