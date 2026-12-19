// Mirrors examples/tone.nife (example-tone): synthesize a 3-note triangle-wave
// chord PCM buffer and write a 16-bit mono 44100 Hz WAV file.
// Pure std port of Audio.SampleCount + Wav.Encode header layout.
use std::env;
use std::fs;
use std::process;

fn note(frame: i32, frequency: i32) -> i32 {
    if frame < 0 || frame >= 44_100 {
        return 0;
    }
    let phase = (frame * frequency) % 44_100;
    let triangle = if phase < 22_050 { phase } else { 44_100 - phase };
    let wave = triangle * 32_000 / 44_100 - 8_000;
    if frame < 441 {
        return wave * frame / 441;
    }
    wave * (44_100 - frame) / 43_659
}

fn clamp16(v: i32) -> i32 {
    if v < -32_768 {
        -32_768
    } else if v > 32_767 {
        32_767
    } else {
        v
    }
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let usage = "usage: tone [output.wav]\n";
    if args.len() > 1 {
        eprint!("{}", usage);
        process::exit(2);
    }
    let path = if args.is_empty() {
        "tone.wav".to_string()
    } else {
        args[0].clone()
    };
    if path == "--help" || path == "-h" {
        print!("{}", usage);
        return;
    }

    let rate = 44_100i32;
    let beat = rate / 4;
    let frames = rate + 2 * beat;
    let mut pcm = vec![0u8; (2 * frames) as usize];
    let mut i = 0i32;
    while i + 1 < frames {
        let chord0 = note(i, 262) + note(i - beat, 330) + note(i - 2 * beat, 392);
        let clamped0 = clamp16(chord0);
        let chord1 = note(i + 1, 262) + note(i + 1 - beat, 330) + note(i + 1 - 2 * beat, 392);
        let clamped1 = clamp16(chord1);
        let word = ((clamped0 & 65535) | ((clamped1 & 65535) << 16)) as u32;
        let pos = ((i >> 1) * 4) as usize;
        pcm[pos..pos + 4].copy_from_slice(&word.to_le_bytes());
        i += 2;
    }
    if i < frames {
        let chord = note(i, 262) + note(i - beat, 330) + note(i - 2 * beat, 392);
        let clamped = clamp16(chord);
        let pos = (i << 1) as usize;
        pcm[pos] = (clamped & 255) as u8;
        pcm[pos + 1] = ((clamped >> 8) & 255) as u8;
    }

    let bytes = pcm.len() as u32;
    let mut wav = Vec::with_capacity(pcm.len() + 44);
    wav.extend_from_slice(&0x4646_4952u32.to_le_bytes());
    wav.extend_from_slice(&(bytes + 36).to_le_bytes());
    wav.extend_from_slice(&0x4556_4157u32.to_le_bytes());
    wav.extend_from_slice(&0x2074_6D66u32.to_le_bytes());
    wav.extend_from_slice(&16u32.to_le_bytes());
    wav.extend_from_slice(&0x0001_0001u32.to_le_bytes());
    wav.extend_from_slice(&(rate as u32).to_le_bytes());
    wav.extend_from_slice(&((rate * 2) as u32).to_le_bytes());
    wav.extend_from_slice(&0x0010_0002u32.to_le_bytes());
    wav.extend_from_slice(&0x6174_6164u32.to_le_bytes());
    wav.extend_from_slice(&bytes.to_le_bytes());
    wav.extend_from_slice(&pcm);

    if fs::write(&path, &wav).is_err() {
        eprint!("tone: write failed\n");
        process::exit(1);
    }
}
