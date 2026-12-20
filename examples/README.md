# Examples

These eleven programs use the local Nife 0.8.1 toolchain. Each builds from a single example path: `using` directives load the required [libraries](../lib/README.md).

From the repository root, build everything with:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --build build --target examples
```

Linux binaries go in `build/examples/linux-x64/` and Windows binaries in `build/examples/windows-x64/`. The commands below use the Linux paths; on Windows use the matching `.exe` from `build\examples\windows-x64\`. The [last section](#building-one-directly) shows how to compile a single example without CMake.

## Landscape

![Mountain lake landscape rendered by landscape.nife](../assets/screenshots/landscape.png)

`landscape.nife` draws an 800×450 sunset lake scene with a software rasterizer from `lib/Graphics.nife`, then saves it as a BMP. It does not need a graphics driver.

```sh
./build/examples/linux-x64/landscape
./build/examples/linux-x64/landscape sunset.bmp
```

With no argument it writes `landscape.bmp` in the current directory. The output is a top-down, uncompressed 32-bit BMP. You can pass it straight to `bmp` to make a grayscale or rotated copy.

## Preview

![Orbit animation in an SDL2 window](../assets/screenshots/orbit.png)

`preview.nife` opens a 640×360 SDL2 window and animates an orbiting planet scene. The scene is drawn in software using `lib/Graphics.nife`, uploaded to a streaming texture, and copied to the window by `lib/Window.nife`.

| Input | Action |
| --- | --- |
| <kbd>Space</kbd> | Pause or resume |
| <kbd>C</kbd> | Switch palette |
| <kbd>←</kbd> / <kbd>→</kbd> | Slow down / speed up |
| <kbd>Esc</kbd> | Quit |

```sh
./build/examples/linux-x64/preview
./build/examples/linux-x64/preview --test
```

At runtime this example needs SDL2: `libSDL2-2.0.so.0` on Linux, or an x64 `SDL2.dll` next to the executable on Windows. The repository does not download the DLL.

`--test` runs without showing a window, renders three frames using SDL's dummy video driver, reads each frame back, and checks the RGB pixels against the software canvas before exiting. It prints `SDL2: verified 3 frames at 640x360 by RGB readback` on success.

## Crystal

![Prism, a rotating faceted crystal drawn with OpenGL](../assets/screenshots/prism.png)

`crystal.nife` draws a faceted crystal, orbit rings, and a star field in an 800×500 OpenGL window. It uses `lib/OpenGL.nife` for the context and compatibility-profile draw calls, alongside `lib/Window.nife` for SDL2 events and the window handle.

| Input | Action |
| --- | --- |
| <kbd>←</kbd> / <kbd>→</kbd> | Rotate the crystal |
| <kbd>↑</kbd> / <kbd>↓</kbd> | Tilt it |
| <kbd>Space</kbd> | Pause or resume |
| <kbd>Esc</kbd> | Quit |

```sh
./build/examples/linux-x64/crystal
./build/examples/linux-x64/crystal --test
```

This example needs SDL2 plus an OpenGL compatibility context: `libGL.so.1` on Linux or `opengl32.dll` on Windows.

`--test` creates a hidden SDL2/OpenGL window, renders three frames, reads pixels with `glReadPixels`, checks the background corner, the bright pixels near the center, and the frame-to-frame change, then exits. It prints `OpenGL: verified 3 rotating crystal frames by RGBA readback` on success.

## Vulkan

![A faceted crystal and orbiting shards rendered with Vulkan](../assets/screenshots/vulkan.png)

`vulkan_scene.nife` builds a warm crystal-and-shards 3D scene with Vulkan 1.0. It uses `lib/Vulkan.nife` for the instance, device, swapchain, depth buffer, SPIR-V shaders, vertex buffer, push-constant transforms, command submission, and cleanup. The GLSL shader sources live in `shaders/vulkan.vert` and `shaders/vulkan.frag`; their compiled SPIR-V is embedded in `lib/Vulkan.nife` so the executable stays standalone. The frame loop allocates one reusable 512-byte matrix scratch buffer and one 128-byte push-constant buffer outside the loop; `Vulkan.Frame` uses a 512-byte arena embedded in its state buffer.

| Input | Action |
| --- | --- |
| <kbd>Space</kbd> | Pause or resume |
| <kbd>←</kbd> / <kbd>→</kbd> | Slow down / speed up rotation |
| <kbd>Esc</kbd> | Quit |

```sh
./build/examples/linux-x64/vulkan_scene
./build/examples/linux-x64/vulkan_scene --test
```

Interactive mode needs SDL2 and a Vulkan loader with a graphics device: `libSDL2-2.0.so.0` and `libvulkan.so.1` on Linux, or an x64 `SDL2.dll` with `vulkan-1.dll` available on Windows.

`--test` needs no window or display. It creates a 640×360 offscreen color target with depth, renders three animated frames, copies the image to a host buffer, and checks the background corner, lit pixels in the center region, and frame-to-frame change. It prints `Vulkan: verified 3 frames at 640x360 by offscreen color readback` on success.

## BMP

`bmp.nife` is a small command-line image utility using `lib/Graphics.nife`.

```sh
./build/examples/linux-x64/bmp grayscale input.bmp output.bmp
./build/examples/linux-x64/bmp invert input.bmp output.bmp
./build/examples/linux-x64/bmp rotate input.bmp output.bmp
```

`rotate` turns the image clockwise by 90°. The tool reads uncompressed 24- or 32-bit BMP files with a `BI_RGB` pixel format and a 40-, 52-, 56-, 108-, or 124-byte DIB header. Rows may be top-down or bottom-up, and 24-bit row padding is handled. The declared file size must match the file. Input files and decoded canvases are each limited to 64 MiB, alpha is ignored, and output is always a top-down 32-bit BMP.

Exit status is `2` for a bad command line and `1` for an invalid input, a decoding error, or a write failure. Invalid input is rejected before the output file is written.

## wc

`wc.nife` is a streaming word counter. It reads stdin in 16 KiB chunks and prints the number of lines, whitespace-separated words, and bytes.

```sh
printf 'hello Nife\n' | ./build/examples/linux-x64/wc
```

```text
1 2 11
```

It handles arbitrary bytes, including NULs and lines split across reads. If writing to stdout fails, it prints `wc: write failed` to stderr and exits with status `1`.

## Codec

`codec.nife` encodes or decodes Base64 and hex, or prints a CRC-32 checksum. Decoding writes raw bytes without adding a newline, so you can redirect them to a file.

```sh
./build/examples/linux-x64/codec base64 Nife
./build/examples/linux-x64/codec unbase64 TmlmZQ== > decoded.txt
./build/examples/linux-x64/codec hex Nife
./build/examples/linux-x64/codec unhex 4e696665 > decoded.txt
./build/examples/linux-x64/codec crc32 Nife
```

## Stats

`stats.nife` uses `Numbers` and `Sort` to report the count, minimum, median, and maximum of signed 32-bit integers. For an even count it averages the two middle values.

```sh
./build/examples/linux-x64/stats 9 -3 4 1
```

## Terrain

`terrain.nife` combines seeded noise, elevation colors, and slope shading to draw a 320×180 island map without a display. It writes `terrain.ppm` unless you supply a path.

```sh
./build/examples/linux-x64/terrain island.ppm
```

## Tone

`tone.nife` layers three triangle waves with staggered starts and writes 1.5 seconds of mono PCM audio at 44.1 kHz. No audio device is needed. The default output is `tone.wav`.

```sh
./build/examples/linux-x64/tone chord.wav
```

## Generics

`generics.nife` demonstrates generic value structs (`Box<T>`, `Pair<A, B>`), generic functions, explicit turbofish arguments, conservative inference, nested generic fields (`Box<Pair<i64, i64>>`), and methods on a generic struct (`Get`, `Set`, `Swapped`). It uses only supported value types and the built-in `std` module; there is no `Stack<T>` or generic container library yet.

```sh
./build/examples/linux-x64/generics
```

It checks its computed values, prints `generics: ok`, and exits `0`. `cmake --build build --target example_generics` (or the `examples` target) builds both the Linux binary and the Windows `.exe`; `tests/libraries.py` compiles and runs it on both targets, including Windows/Wine.

## Engine plugin

The Unity-style C# host and its Nife gameplay plugin live in [`engine/`](../engine/README.md). The plugin is built as a shared library with `nifec --shared`, not as an executable:

```sh
cmake --build build --target engine_plugin
cmake --build build --target engine_host
./build/nifec --shared --target linux-x64 -o libgameplay.so engine/gameplay.nife
./build/nifec --shared --target windows-x64 -o gameplay.dll engine/gameplay.nife
```

The CMake target writes `build/engine/linux-x64/libgameplay.so` and `build/engine/windows-x64/gameplay.dll`. The host loads the library with `NativeLibrary`, calls its eight exported gameplay functions every frame, and renders 12 animated entities in an SDL2 + OpenGL window. Run its headless check with:

```sh
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
```

It prints `NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames`. See [`engine/README.md`](../engine/README.md) for controls, exit codes, the plugin ABI, and the Unity `DllImport` wrapper.

## Building one directly

From the repository root with a full build, compile and run one example on Linux:

```sh
./build/nifec --target linux-x64 -o scene examples/landscape.nife
./scene sunset.bmp
```

On Windows with `nifec.exe` on `PATH`:

```powershell
nifec.exe --target windows-x64 -o scene.exe examples\landscape.nife
.\scene.exe sunset.bmp
```

With a [partial install](../README.md#selecting-libraries), use `nifec --list-libs` to check availability. `landscape` needs `Graphics`; `tone` needs `Audio` and `Wav`; `generics` needs only the built-in `std` module. Add `--lib-dir lib` to compile against the repository's full library directory instead.
