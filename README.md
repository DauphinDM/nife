<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/nife-lockup-dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/nife-lockup-light.png">
    <img src="assets/nife-lockup-light.png" alt="Nife, an x86-64 systems language" width="100%">
  </picture>
</p>

# Nife

Nife is a small systems programming language and compiler. `nifec` compiles `.nife` source into x86-64 Linux ELF64 or Windows PE32+ executables, or C-ABI shared libraries with `--shared`, without LLVM, an external linker, or a separate runtime for standalone programs.

It is currently at the working v0.5 milestone. You can write command-line tools, process files and images, build SDL2, OpenGL, and Vulkan programs, and load Nife gameplay code as a native plugin in a Unity-style C# engine host. The compiler is C++20; the reusable libraries and the gameplay plugin are written in Nife.

## Examples

| Landscape | Preview | Crystal | Vulkan |
| :---: | :---: | :---: | :---: |
| [<img src="assets/screenshots/landscape.png" width="190" alt="Procedural landscape rendered by Nife">](examples/README.md#landscape) | [<img src="assets/screenshots/orbit.png" width="190" alt="Orbit demo in an SDL2 window">](examples/README.md#preview) | [<img src="assets/screenshots/prism.png" width="190" alt="Prism OpenGL crystal demo">](examples/README.md#crystal) | [<img src="assets/screenshots/vulkan.png" width="190" alt="Vulkan crystal scene with orbiting shards">](examples/README.md#vulkan) |
| Software rasterizer | SDL2 window | OpenGL | Vulkan |

Six runnable examples live in [`examples/`](examples/README.md), from a streaming `wc` clone to those graphical demos.

## Engine plugin

[`engine/`](engine/README.md) contains a small Unity-style C# host that loads Nife gameplay code as a native plugin. `nifec --shared` emits `libgameplay.so` or `gameplay.dll` with exported C-ABI functions; the .NET 10 host loads that library at runtime, calls the gameplay functions every frame, and renders 12 animated crystal, cube, and octahedron entities with SDL2 + OpenGL. The same DLL can be dropped into Unity as a native plugin and called with P/Invoke.

```sh
cmake --build build --target engine_plugin
cmake --build build --target engine_host   # when dotnet is found at configure time
./build/engine/host/NifeEngine --plugin ./build/engine/linux-x64/libgameplay.so --test
```

The headless check prints `NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames`. See [`engine/README.md`](engine/README.md) for controls, the plugin ABI, exit codes, and the Unity `DllImport` wrapper.

## Build

Requirements are CMake 3.20+ and a C++20 compiler. SDL2, OpenGL, and Vulkan are only needed at runtime for the graphical examples; building the compiler and examples doesn't require their headers or libraries. Building the engine host also needs the .NET 10 SDK.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --build build --target examples
```

The compiler is created at `build/nifec`. The examples are built for both targets under `build/examples/linux-x64/` and `build/examples/windows-x64/`. For a multi-config generator, add `--config Release` to the build commands.

To install the compiler and the Nife libraries:

```sh
cmake --install build --prefix /usr/local
```

This installs `nifec` under `bin/`, copies the `.nife` libraries, examples, shaders, and engine sources under `share/nife/`, and installs the README files under `share/doc/nife/`.

## Install and packages

Release `0.5.0` packages are built from source with the scripts under [`packaging/`](packaging/README.md). Generated artifacts go under the ignored `dist/` directory.

| Format | Build / artifact |
| --- | --- |
| Arch / AUR | `packaging/aur/nife/` (release source build) and `packaging/aur/nife-git/`; local package `dist/arch/nife-0.5.0-1-x86_64.pkg.tar.zst` |
| Debian / Ubuntu | `packaging/debian/`; `dist/deb/nife_0.5.0-1_amd64.deb` |
| Fedora / RPM | `packaging/rpm/nife.spec`; `dist/rpm/nife-0.5.0-1.x86_64.rpm` |
| AppImage | `packaging/appimage/`; `dist/appimage/Nife-0.5.0-x86_64.AppImage` |
| Nix | root `flake.nix` + `nix/package.nix`; `nix build .#nife` |
| Portable Linux | `dist/linux/nife-0.5.0-linux-x64.tar.gz` |
| Windows | `dist/windows/NifeInstaller.exe` — native component manager with ticks for releases `0.5.0` and `0.4.0` and their compiler, libraries, examples, and docs (plus the engine host in `0.5.0`) |

```sh
python3 packaging/build_linux.py --format all --update-aur-checksum
python3 packaging/windows/build_installer.py
```

The Linux builder needs Python 3, CMake/C++20, `makepkg`, `podman`, and `curl`; it does not install anything on the host. The Windows component manager is a static Win32 executable built with MinGW-w64, with payloads embedded for offline installs. The AUR `PKGBUILD` and `.SRCINFO` files are ready in [`packaging/aur/`](packaging/aur/); uploading them to AUR requires AUR account SSH access. See [`packaging/README.md`](packaging/README.md) for the full package matrix, install instructions, and tests.

### Package repositories and indexes

Signed APT, DNF/RPM, and pacman repositories are hosted on GitHub Pages at
<https://dauphindm.github.io/nife-packages/> with the public signing key
`https://dauphindm.github.io/nife-packages/nife-packages.asc` (fingerprint
`6956B753A5C1751DA32C42AB6CB270459AF64E01`).

Debian / Ubuntu:

```sh
sudo install -d /etc/apt/keyrings
curl -fsSL https://dauphindm.github.io/nife-packages/nife-packages.asc | sudo gpg --dearmor -o /etc/apt/keyrings/nife.gpg
echo "deb [signed-by=/etc/apt/keyrings/nife.gpg] https://dauphindm.github.io/nife-packages/apt stable main" | sudo tee /etc/apt/sources.list.d/nife.list
sudo apt update && sudo apt install nife
```

Fedora / RHEL-family:

```sh
sudo tee /etc/yum.repos.d/nife.repo <<'EOF'
[nife]
name=Nife
baseurl=https://dauphindm.github.io/nife-packages/rpm/x86_64
enabled=1
gpgcheck=1
gpgkey=https://dauphindm.github.io/nife-packages/nife-packages.asc
EOF
sudo dnf install nife
```

Arch Linux:

```sh
curl -fsSL https://dauphindm.github.io/nife-packages/nife-packages.asc -o /tmp/nife-packages.asc
sudo pacman-key --add /tmp/nife-packages.asc
sudo pacman-key --lsign-key 6956B753A5C1751DA32C42AB6CB270459AF64E01
sudo tee -a /etc/pacman.conf <<'EOF'
[nife]
SigLevel = Required DatabaseRequired
Server = https://dauphindm.github.io/nife-packages/arch/x86_64
EOF
sudo pacman -Sy nife
```

If your keyring was never initialized, run `sudo pacman-key --init && sudo pacman-key --populate archlinux` before adding the key.

Other indexes:

- Homebrew tap: `brew tap DauphinDM/nife && brew trust --formula dauphindm/nife/nife && brew install nife`
- Scoop bucket: `scoop bucket add nife https://github.com/DauphinDM/scoop-nife && scoop install nife`
- Nix flake: `nix build github:DauphinDM/nife#nife`
- winget and Chocolatey manifests live under [`packaging/winget/`](packaging/winget/README.md) and [`packaging/chocolatey/`](packaging/chocolatey/README.md); official submissions depend on account/license acceptance.

## Hello, Nife

Save this as `hello.nife`:

```nife
using std;

public void Main() {
    Console.WriteLine("Hello from Nife");
}
```

Compile it for either target:

```sh
./build/nifec --target linux-x64 -o hello hello.nife
./build/nifec --target windows-x64 -o hello.exe hello.nife
./hello
```

On Windows, run `nifec.exe` instead (it is under `build\Release\` for a multi-config build) and run `hello.exe`.

Here is a slightly larger program that prints `42`:

```nife
namespace Demo;
using std;

private i32 Double(i32 n) => n * 2;

public i32 Main() {
    mut buffer data = Buffer.New(4);
    Buffer.Write32(ref data, 0, Double(21));
    Console.WriteLine(Buffer.Read32(in data, 0));
    return 0;
}
```

Nife keeps the rules small and explicit. Types are `i32`, `i64`, `u32`, `u64`, `f32`, `f64`, `bool`, `str`, and `buffer`. Locals are immutable unless marked `mut`, numbers do not convert implicitly (use `as`), and a `buffer` has one owner. Pass a buffer as `in` to read it or `ref` to change it; it is released when its scope ends. Native calls are declared with `extern` and must be called from an `unsafe` block or an `unsafe` function.

The full API and library reference is in [`lib/README.md`](lib/README.md).

## Command line

```text
usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] <input.nife> [other.nife ...]
```

`--target` and `-o` are required. Pass all source and library files in one invocation. By default `nifec` emits an executable with a `Main` entry point. Add `--shared` to emit an ELF shared object (`.so`) on Linux or a PE32+ DLL on Windows instead; shared libraries do not need `Main`, and top-level functions marked `export` become plain C-ABI exports. Exported functions take and return value scalars only (`void`, `i32`, `i64`, `u32`, `u64`, `f32`, `f64`), and `Args` built-ins are unavailable in shared mode. `--help` prints the usage line and `--version` prints the release version (`nifec 0.5.0`).

Exit status is `0` on success, `1` for a compile, emission, or file write error, and `2` for an invalid command line. Compiler diagnostics look like `path:line:column: error[Ecode]: message`. The driver will not overwrite an input file, including through a symlink or hard link.

## Status

The current language supports multi-file programs, namespaces and `using`, functions and recursion, `if`/`else`, `while`, `break`, `continue`, fixed-width integers, floating point, UTF-8 strings, owned buffers, console and file I/O, `export` functions in C-ABI shared libraries, and native calls to Linux and Windows libraries. The libraries under [`lib/`](lib/README.md) add software drawing, BMP loading and saving, SDL2 windows, OpenGL, and a Vulkan 1.0 3D renderer with SPIR-V shaders and depth testing.

Not implemented yet: structs, enums, interfaces, generics, user-defined destructors, general lifetime annotations, aggregate or variadic native calls, an optimizing IR, and `match`, `Result`, or `Option`. Code generation lowers the typed syntax tree directly to x86-64 using stack slots.

Linux output with no native imports is a static syscall-only ELF64 executable. With native imports it uses the system glibc interpreter and the libraries named by `extern`. Shared Linux output is `ET_DYN` with `.dynsym` exports and eager `GLOB_DAT` imports and no interpreter. Windows output is PE32+ executables or DLLs with an export directory and IAT imports. Linux and Windows output are tested on Linux with native execution and Wine; native Windows execution has not been verified yet. The Vulkan example's offscreen readback test passes on both Linux and Wine, and its Linux swapchain window was verified under Xvfb. The engine plugins load with `ctypes` on Linux and with a native test loader under Wine on Windows; the C# host's headless test passes on Linux, and its interactive window was verified under an isolated Xvfb + Mesa setup.

## Repository guide

GitHub renders the README in each directory as you browse it. The main ones are:

| Directory | Contents |
| --- | --- |
| [`engine/`](engine/README.md) | Unity-style C# engine host, Nife gameplay plugin, plugin ABI, and Unity notes |
| [`examples/`](examples/README.md) | Commands, controls, and notes for the six sample programs |
| [`lib/`](lib/README.md) | Built-ins, buffer rules, native calls, and reusable libraries |
| [`shaders/`](shaders/README.md) | GLSL shader sources compiled to SPIR-V and embedded in `lib/Vulkan.nife` |
| [`src/`](src/README.md) | Compiler architecture and source map |
| [`tests/`](tests/README.md) | Test layout, commands, and optional runtime checks |
| [`plans/`](plans/README.md) | Milestone notes and design history |
| [`packaging/`](packaging/README.md) | AUR/Arch, Debian, RPM, AppImage, Nix, and Windows component-manager packaging |

## Tests

```sh
ctest --test-dir build --output-on-failure
```

See [`tests/README.md`](tests/README.md) for Wine, SDL2, Vulkan, and optional OpenGL checks.
