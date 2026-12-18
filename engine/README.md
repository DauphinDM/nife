# Nife Engine Demo

A small Unity-style native-plugin host that drives a Nife gameplay library from C#.
The Nife code is compiled into a C-ABI shared library (`libgameplay.so` or `gameplay.dll`), loaded at runtime with `NativeLibrary`, and rendered in a fixed 960x600 SDL2 + desktop OpenGL window.

No NuGet packages are used. The host targets .NET 10.

## Files

| File | Role |
| --- | --- |
| `gameplay.nife` | Nife gameplay plugin. Exports the entity table and deterministic orbit, bob, spin, scale-pulse, and palette math. |
| `NifeEngine.csproj` | .NET 10 console project. |
| `Program.cs` | Command line, headless test, interactive loop, input, and exit codes. |
| `Plugin.cs` | `NativeLibrary` loading and C-ABI delegate binding. |
| `Simulation.cs` | Entity sampling and validation for `--test` and the live loop. |
| `Renderer.cs` | OpenGL fixed-function renderer: ground grid and per-face shaded crystal, cube, and octahedron meshes. |
| `Native.cs` | SDL2 and OpenGL P/Invoke declarations and cross-platform library resolver. |

## Build

Build the compiler and the two plugin targets from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --build build --target engine_plugin
```

`engine_plugin` is also part of the `examples` target. Its outputs are `build/engine/linux-x64/libgameplay.so` and `build/engine/windows-x64/gameplay.dll`. To compile one output directly:

```sh
./build/nifec --shared --target linux-x64 -o libgameplay.so engine/gameplay.nife
./build/nifec --shared --target windows-x64 -o gameplay.dll engine/gameplay.nife
```

Build the C# host with CMake (when `dotnet` is found at configure time):

```sh
cmake --build build --target engine_host
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
```

Or build it directly:

```sh
dotnet build engine/NifeEngine.csproj -c Release
```

The host is written to `engine/bin/Release/net10.0/NifeEngine` (or `NifeEngine.exe` on Windows). To build without creating `engine/obj` or `engine/bin`, pass `--artifacts-path <dir>` to `dotnet build` or use `dotnet publish ... -o <dir> --artifacts-path <dir>`.

Runtime requirements: .NET 10 runtime, SDL2 (`libSDL2-2.0.so.0` on Linux, `SDL2.dll` on Windows), and desktop OpenGL (`libGL.so.1` on Linux, `opengl32.dll` on Windows). The resolver maps those names automatically. On macOS it maps to `libSDL2-2.0.0.dylib` and the OpenGL framework; macOS is untested.

## Usage

```text
NifeEngine [--plugin <path>] [--test]
```

- `--plugin <path>` loads the gameplay library from `<path>`. The default is `libgameplay.so` on Unix and `gameplay.dll` on Windows. A relative name without a directory is checked in the current directory and next to the host executable, then falls back to the system loader search path.
- `--plugin=<path>` is accepted as well.
- `--test` runs the headless 120-frame simulation check and exits without opening a window or touching SDL2/OpenGL. On success it prints exactly:

  ```text
  NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames
  ```

  The count comes from the plugin's `EntityCount` export.

Run the headless check after placing the plugin next to the host or passing its path:

```sh
engine/bin/Release/net10.0/NifeEngine --plugin ./libgameplay.so --test
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
```

The test prints `NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames` and exits `0`. It is also registered with CTest:

```sh
ctest --test-dir build -R engine --output-on-failure
```

Run the interactive demo:

```sh
engine/bin/Release/net10.0/NifeEngine --plugin ./libgameplay.so
```

### Interactive controls

| Input | Action |
| --- | --- |
| `Space` | Pause or resume simulation time. |
| `Left` | Decrease time scale (0.125x, 0.25x, 0.5x, 1x, 2x, 4x). |
| `Right` | Increase time scale. |
| `Esc` | Quit. |
| Window close | Quit. |

The window title shows the entity count, controls, current time scale, and a `PAUSED` marker. The scene renders a dark warm background, a ground grid at depth-tested ground level, and 12 entities on three concentric rings: tall six-sided crystals (kind 0), cubes (kind 1), and octahedra (kind 2). Each face is flat-shaded from its outward normal against a fixed warm key light and the entity color returned by the plugin.

## Plugin ABI

All exports use the platform C calling convention (`cdecl` on x86-64), plain exported names, and scalar value parameters and returns only. There are no pointers, structs, callbacks, strings, or buffers in the ABI. Entity IDs are `0 .. EntityCount() - 1`; `time` is simulation time in seconds.

| Export | C signature | Meaning |
| --- | --- | --- |
| `EntityCount` | `int32_t EntityCount(void)` | Number of entities. The host requires `1..4096`. |
| `EntityKind` | `int32_t EntityKind(int32_t id)` | Mesh kind: `0` tall crystal, `1` cube, `2` octahedron. |
| `EntityX` | `float EntityX(int32_t id, float time)` | World X position. |
| `EntityY` | `float EntityY(int32_t id, float time)` | World Y position. |
| `EntityZ` | `float EntityZ(int32_t id, float time)` | World Z position. |
| `EntityScale` | `float EntityScale(int32_t id, float time)` | Uniform scale. Must be finite and greater than zero. |
| `EntitySpin` | `float EntitySpin(int32_t id, float time)` | Rotation in degrees around the Y axis. |
| `EntityColor` | `int32_t EntityColor(int32_t id, float time)` | Base color as `0xRRGGBB` (`0 .. 0xFFFFFF`). |

The host validates every sample: kind in range, finite positions/scale/spin, positive scale, and color in range. `--test` additionally simulates 120 frames at 1/60 s steps and requires every entity to move between frames. A plugin is loaded once and kept loaded for the lifetime of the process; no shutdown export is called.

The Nife plugin lives in `namespace Gameplay`, marks only the exported C-ABI functions with `export`, and keeps its math helpers `private`. It implements its own sine/cosine helpers so `gameplay.nife` compiles standalone with `nifec --shared` without linking `lib/Vulkan.nife`. Rebuild it for each target with `nifec --shared --target <target> -o <output> engine/gameplay.nife`.

## Exit codes and errors

| Code | Meaning |
| --- | --- |
| `0` | Success, or `--help`. |
| `1` | Invalid command line. |
| `2` | Plugin could not be loaded, or a required export is missing. |
| `3` | Invalid simulation data, entity count, or failed verification. |
| `4` | SDL2 or OpenGL initialization failed. |

Errors are written to stderr with the prefix `NifeEngine: error:`. Missing plugins, missing exports, invalid entity values, and SDL/OpenGL failures exit cleanly without a stack trace. In interactive mode, SDL and GL resources are released in a `finally` block.

## Unity integration

The gameplay library is a normal native plugin with a C ABI, so Unity can load the same artifact without the SDL2/GL host:

1. Build the plugin for the target platform:
   - Windows: `gameplay.dll`
   - Linux: `libgameplay.so`
2. Copy it into the Unity project:
   - `Assets/Plugins/x86_64/gameplay.dll`
   - `Assets/Plugins/Linux/x86_64/libgameplay.so`
3. In the Inspector for each plugin asset, enable the matching platform, disable other platforms, and leave CPU set to x86_64. Do not enable "Load on startup" only if you prefer lazy loading; the P/Invoke wrapper works either way.
4. Wrap the exports with `DllImport`:

```csharp
using System.Runtime.InteropServices;

public static class Gameplay
{
    private const string Library = "gameplay";

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern int EntityCount();

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern int EntityKind(int id);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern float EntityX(int id, float time);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern float EntityY(int id, float time);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern float EntityZ(int id, float time);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern float EntityScale(int id, float time);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern float EntitySpin(int id, float time);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    public static extern int EntityColor(int id, float time);
}
```

Use `Gameplay` from a `MonoBehaviour` to drive transforms and materials each frame. Calling the exports from Unity's main thread is recommended; the plugin has no global mutable state, so read-only calls from jobs or other threads are safe as long as the plugin stays loaded.

## Limitations

- The ABI is scalar-only. There is no way to pass entity arrays, strings, buffers, structs, or callbacks across the boundary.
- The plugin exports only query functions. There is no init, tick, event, or shutdown entry point, so the gameplay state is a pure function of entity ID and time.
- The host is a standalone C# demo, not a Unity Editor project. Unity was not installed in the build environment; the P/Invoke wrapper above is the integration path, but Editor import and Play Mode behavior were not executed here.
- Rendering uses deprecated fixed-function OpenGL (matrix stack, `glBegin`/`glEnd`) for a dependency-free GL 2.1 compatibility context. It is not portable to OpenGL ES or a core profile.
- The interactive window is fixed at 960x600 and has no resize handling, text HUD, or asset pipeline.
- `--test` verification is smoke-level: finite values, positive scale, color range, entity count, and motion. It does not validate gameplay balance or rendering output.
- Verified on Linux with native execution and an isolated Xvfb + Mesa software GL server. The Windows DLL was compiled, its export table checked, and all eight exports were called through a native Wine test loader; the C# host itself and the Wine/Windows rendering path were not run on a Windows desktop in this environment.
