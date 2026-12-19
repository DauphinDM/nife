# Pass 57: direct buffer pixel/audio loops in benchmark examples

## Goal

Remove high-frequency `Graphics.GetPixel`/`SetPixel` and `Audio.SetSample` call overhead plus runtime-variable divisions in the example programs while preserving byte-identical generated BMP/PPM/WAV artifacts and CLI behavior.

## Scope and file ownership

One implementer owns:

- `examples/landscape.nife`
- `examples/tone.nife`
- `examples/terrain.nife`

No runtime/compiler/library/test files change. Use copied compiler `/tmp/opencode/nife-loop-p56-base/nifec` with its own staged `share` directory for isolated compile/hash checks (do not run repo CMake/build/packaging while pass 56 runs).

## Changes

### landscape.nife

- In `Sky`: compute `row = y * 800 * 4`; replace the `x` loop's `Graphics.SetPixel(ref image, x, y, color)` with `Buffer.Write32(ref image, row + x * 4, color & 0xFFFFFF)`. Bounds proven: x in 280..760, y 0..281, canvas 800x450.
- In `Lake`: compute `dest = (282 + depth) * 800 * 4` per depth row; replace `Graphics.GetPixel(in image, sx, 281 - depth - jitter / 2)` with `Buffer.Read32(in image, ((281 - depth - jitter / 2) * 800 + sx) * 4)` and `Graphics.SetPixel(ref image, x, 282 + depth, color)` with `Buffer.Write32(ref image, dest + x * 4, color & 0xFFFFFF)`. Keep sx mirroring and color math unchanged; `sx` stays in 0..799 and source row is valid.
- Specialize `Mix` divisions by literal call-site scales (120,162,60000,96,256,168) via private literal-scale helpers or equivalent, so compiler uses shift/magic multiply instead of runtime `idiv`; keep exact arithmetic/formula/order and byte-identical BMP. Keep low-frequency Graphics calls unchanged.
- Required artifact: `landscape.bmp` size 1,440,054 bytes sha256 `bed931cd259940d041f4e5fa7ec8fcacfa57d65266a174bf4ce3b46703d7a9bc`.

### tone.nife

- Specialize private `Note` to the fixed 44100 Hz constants used by `Main` so divisions/modulo use compile-time constant magic-number lowering: period 44100, half 22050, attack 441, release divisor 43659. Preserve exact arithmetic/truncation and output samples for all calls from `Main` (frequency parameters remain 262/330/392). Do not change the WAV sample-rate argument.
- Process two samples per loop iteration and pack them with one `Buffer.Write32(ref pcm, (i >> 1) * 4, (clamped0 & 65535) | ((clamped1 & 65535) << 16))`, where each chord value is clamped exactly like `Audio.SetSample` (`<-32768 -> -32768`, `>32767 -> 32767`). Handle odd sample count tail if needed by structure (current frame count 132300 is even, but keep exact general loop behavior ideally).
- Keep CLI/help/write-failure behavior unchanged.
- Required artifact: `tone.wav` size 132,344 bytes sha256 `078861f36ab809ab049fb0bb9a361c7d424a8cede4fff874fac67b4d98e16c82`.

### terrain.nife

- Inspect pixel loop; if direct `Buffer.Write32(in canvas, (y * width + X) * 4, color & 0xFFFFFF)` is clearly valid and preserves exact ordering/bounds, replace `Graphics.SetPixel` calls in the hottest map loop. Otherwise leave unchanged.
- Required artifact: `terrain.ppm` size 172,815 bytes sha256 `e345a37930f6117179e0455cf4da9c979cb8c6d133857af7367f64c283b3aa62`.

## Verification

- Compile each example Linux and Windows with baseline compiler to `/tmp/opencode`, run Linux outputs, verify exact sizes/SHA-256 above and CLI `--help`/arg behavior; check Windows compile success and smoke run under wine if practical.
- Conductor will run full 53-fixture benchmark, full non-GPU CTest, packaging and publish later.

## Results

- Landed direct `Buffer.Read32`/`Write32` pixel loops in landscape Sky/Lake and terrain map loop, fixed-rate tone `Note` constants with two-sample packed writes/clamping, and literal-scale `Mix96/120/162/168/256/60000` helpers.
- Exact artifact hashes verified Linux + Wine: landscape `bed931cd...` 1,440,054 B, tone `078861f3...` 132,344 B, terrain `e345a379...` 172,815 B.
- Same-compiler source timing: landscape 9.453 -> 6.93 ms (~-27%), tone 2.297 -> 1.304 ms (-43.2%), terrain direct-write gain noise-level; landscape Mix specialization 8.12 -> 6.93 ms (~17%).
