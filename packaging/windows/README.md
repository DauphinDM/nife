# Nife Windows packaging

## Portable toolchain ZIP

Release and nightly Windows assets are built directly from the current worktree:

```sh
python3 packaging/windows/build_portable.py
```

The builder stages the compiler (`bin/nifec.exe`), WebFrame/Neat helpers and DLLs, libraries, examples, engine, and docs directly, verifies the staged payload under Wine (including `nifec --version` and `nifeweb-pack.exe --version`), and writes `dist/windows/nife-<VERSION>-windows-x64.zip` plus its `.sha256`. Default builds use stable root `VERSION` (`nife-0.9.0-windows-x64.zip`); set `NIFE_BUILD_VERSION=0.9.0-nightly.20261230` to build the distinct nightly assets `nife-0.9.0-nightly.20261230-windows-x64.zip` and `.sha256` while root `VERSION` and stable builds remain unchanged. The ZIP uses sorted paths, fixed timestamps, and fixed permissions for deterministic output. Release and nightly workflows call this builder; they do not build or publish `NifeInstaller.exe`.

For a managed install, use [Nife Installation Manager](https://github.com/DauphinDM/nife-installation-manager/releases/latest). For a manual install, extract the entire ZIP so the compiler can find its libraries and `share\nife\native\windows-x64\nifeweb.dll`.

## Legacy offline installer (local-only)

`NifeInstaller.exe` is no longer built, tested, or published by release or nightly workflows and is not a release asset. `packaging/windows/build_installer.py`, `installer.cpp`, and `tests/windows_installer.py` remain in the repository as local legacy tooling for reproducing and migrating old release catalogs. The sections below describe that legacy installer and its historical catalog.

## Choose libraries in the installer

1. Run `NifeInstaller.exe` without arguments. Select `0.9.0` and check the
   install location (default `%LOCALAPPDATA%\Nife`). A new install starts
   with all components checked. An installed version starts with its current
   selection.
2. Click **Choose libraries** on the **Standard libraries** row. Its checkbox
   toggles the entire set instead of opening the picker.
3. Use **All libraries** to clear the initial selection for a minimal install.
   Choose a group in the sidebar, read the module descriptions and check
   individual libraries or **This group**. The counts reflect the selection
   including dependencies. For example, choosing `Json` adds `Utf8`, and
   choosing `Ppm` adds `Graphics`. Clear dependent modules first to remove
   a required library.
4. Return with **Components**. Check **Nife compiler** and any other components
   you want to keep, then choose **Install** or **Modify**. **Modify removes
   previously installed components you leave unchecked.**

Use `Tab` or `Shift+Tab` to move focus, `Right` on the library row to open the
picker, `Up`/`Down` to navigate, `Right` to enter a group, `Left` to return
to the groups and `Space` to toggle a selection. `0.5.0` and `0.4.0` offer a
single **Standard libraries** bundle.

## Command line

Run `NifeInstaller.exe --list` to see the actual IDs for each version.
The builder reads `lib/catalog.json` and generates `lib-<lowercase-name>`
IDs. For 0.9.0, 0.8.4, 0.8.3, 0.8.1, 0.8.0, 0.7.0, 0.6.2, 0.6.1 and 0.6.0, `libraries` is shorthand for every library,
not a separate payload. `all` selects every component of the requested version.

```text
NifeInstaller.exe --list
NifeInstaller.exe --status <root>
NifeInstaller.exe --install <root> <version> <components>
NifeInstaller.exe --install <root> 0.9.0 compiler,lib-json,lib-ppm
NifeInstaller.exe --repair <root> <version>
NifeInstaller.exe --default <root> <version>
NifeInstaller.exe --uninstall <root> <version>
```

Replace `<root>` with a Windows directory. For example, in `cmd.exe`:

```bat
NifeInstaller.exe --install "%LOCALAPPDATA%\Nife" 0.9.0 compiler,lib-json,lib-ppm
NifeInstaller.exe --status "%LOCALAPPDATA%\Nife"
"%LOCALAPPDATA%\Nife\0.9.0\bin\nifec.exe" --list-libs
```

The compiler lists `Graphics`, `Json`, `Ppm` and `Utf8` for this selection.
Use `using Json;` or `using Ppm;` in your program. The compiler loads their
dependencies automatically.

`--install` takes the **complete desired set** as comma-separated IDs. Repeating
it with `compiler,libraries` installs all libraries but removes any previously
installed examples, engine and docs for that version. Other versions are
unaffected. Use `--repair` to restore files without changing the selection.
Commands return zero on success and report errors on stderr.

## Files and default compiler

Each version has its own `<root>\<version>\` tree:

| Component | Relative path |
| --- | --- |
| `compiler` | `bin\nifec.exe`; latest 0.9.0 and 0.8.4 also add `bin\nifeweb-pack.exe`, `share\nife\native\windows-x64\nifeweb.dll`, `neatui.dll`, `WebView2Loader.dll`, `WebView2-LICENSE.txt`, and `share\nife\webframe\` bridge/bundle files |
| `lib-*` or legacy `libraries` | `share\nife\lib\*.nife` |
| `examples` | `share\nife\examples\` and `share\nife\shaders\` |
| `engine` (0.9.0, 0.8.4, 0.8.3, 0.8.1, 0.8.0, 0.7.0, 0.6.2, 0.6.1, 0.6.0 and 0.5.0) | `engine\NifeEngine.exe`, `gameplay.dll` and host files |
| `docs` | `share\doc\nife\` |

The installer tracks components in `<root>\<version>\.installed\`. The first
compiler becomes the default. **Set default** or `--default` requires an
installed compiler, records its version in `<root>\.default`, copies it to
`<root>\bin\nifec.exe` and adds `<root>\bin` to the user `Path` if missing.
Open a new terminal to use the updated path. Removing the default compiler
clears the marker and copy; select another installed compiler explicitly.

`0.9.0`, `0.8.4` and `0.8.3` include `nifeweb-pack.exe`, `nifeweb.dll`, and
`neatui.dll`; `0.9.0` and `0.8.4` also add the WebView2 loader/license and
WebFrame bridge/bundle files. Earlier versions and legacy releases do not
include helper files. The `0.9.0` and `0.8.4` catalogs have 48 modules in 10
groups (`core` has 2, `containers` has 1, and Graphics has 6, including `WebFrame`). The library
picker builds its groups and module rows from the catalog and scrolls when
they exceed the visible area, so adding catalog groups or modules needs no
fixed picker cap (issue #18, `1a99cfc`).
The latest compiler payload includes `nifeweb-pack.exe`, the WebView2-backed
`nifeweb.dll`, `neatui.dll`, its loader and license, and WebFrame bridge/bundle
tools; `0.8.4` keeps the same WebView2 helpers, `0.8.3` keeps its earlier
WebFrame/Neat helpers, earlier releases remain unchanged, and no WebView2
runtime is bundled. `nifec --target windows-x64` stages those sidecars beside
generated executables.

## Build and verify from Linux

The portable ZIP and the local legacy installer need Python 3, CMake, Git, `tar`, MinGW-w64 (`x86_64-w64-mingw32-g++`, `windres`, and `strip`; `x86_64-w64-mingw32-gcc` enables the extra loader probe), the .NET 10 SDK, and Wine.

### Portable ZIP (release artifact)

```sh
python3 packaging/windows/build_portable.py
```

It builds the current compiler and WebFrame/Neat helpers, stages compiler, helpers, libraries, examples, engine, and docs directly without building or invoking `NifeInstaller.exe`, validates library contents, `nifec --list-libs`, `nifec --version`, and `nifeweb-pack.exe --version` against the derived build identity under Wine, checks `nifeweb-pack.exe` create/pack/inspect and the `nifeweb.dll` export/ABI surface, then writes the deterministic `dist/windows/nife-<build version>-windows-x64.zip` and `.sha256` (stable `nife-0.9.0-windows-x64.zip`; nightly `nife-0.9.0-nightly.<YYYYMMDD>-windows-x64.zip` when `NIFE_BUILD_VERSION` is set). The release and nightly workflows run this command directly; they do not run `build_installer.py` or `tests/windows_installer.py`.

### Legacy installer (local-only)

Use a checkout containing the legacy commits:

```sh
python3 packaging/windows/build_installer.py
python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe --require-gui
```

Rebuild `dist/windows/NifeInstaller.exe` after changing the legacy catalog or payload sources. Use a disposable Wine prefix for CLI tests. The GUI checks use a private Xvfb display and require `xauth`, `xdotool`, and ImageMagick `import`; `--no-gui` skips them. Wine checks do not establish native Windows behavior, including DPI scaling, the Browse dialog, or how running applications handle `Path` changes.

The legacy installer and all Windows binaries are unsigned, so SmartScreen may warn. Neither the installer nor the compiler needs .NET. Running the optional engine host requires the .NET 10 Windows runtime.
