# Nife Windows Installer

`NifeInstaller.exe` is a native Windows x64 component manager modeled on the Visual Studio Installer. It is a single, statically linked Win32 C++20 GUI executable built with MinGW-w64, with no third-party libraries and no .NET/WinForms dependency in the installer itself.

The executable embeds its icon, DPI-aware manifest, component catalog metadata, and every payload file as Windows resources, so it works completely offline. Releases are installed side by side under one install root and can be selected, modified, repaired, removed, and set as the default compiler version.

## Build

From the repository root on a Linux host:

```sh
python3 packaging/windows/build_installer.py
```

Output: `dist/windows/NifeInstaller.exe` (ignored by git). After building the
installer, `python3 packaging/windows/build_portable.py` installs `0.5.0` with
all components into a temporary Wine root and writes the portable
`dist/windows/nife-0.5.0-windows-x64.zip` used by the Scoop, winget, and
Chocolatey manifests.

Requirements:

- CMake 3.20+, a C++20 host compiler, `git`, `tar`, Python 3
- `x86_64-w64-mingw32-g++`, `x86_64-w64-mingw32-windres`, `x86_64-w64-mingw32-strip`
- .NET 10 SDK (`dotnet publish` for the framework-dependent Windows engine host)
- Wine (`wine`, `wineboot`, `wineserver`) to build `gameplay.dll` with the cross-compiled Windows `nifec.exe`

What the script does:

1. Cross-builds `nifec.exe` for Windows x64 from the current worktree and strips it.
2. Extracts commit `8f69ed1` with `git archive` into a temporary directory, cross-builds and strips its `nifec.exe`, and keeps its source tree separate.
3. Publishes `engine/NifeEngine.csproj` with `dotnet publish -c Release -r win-x64 --self-contained false`.
4. Builds `gameplay.dll` by running the new Windows `nifec.exe --target windows-x64 --shared -o gameplay.dll engine/gameplay.nife` under Wine.
5. Stages the component files, writes one uncompressed payload blob (`NIFEPAY1` magic plus concatenated files), a catalog JSON resource, a generated `catalog_data.h`, and a generated resource script in a temporary directory.
6. Compiles and links `installer.cpp` and the resources with `-municode -mwindows -static -static-libgcc -static-libstdc++`, strips the result, and writes `dist/windows/NifeInstaller.exe`.
7. Removes temporary build directories and stops the temporary Wine prefix's `wineserver`; no generated C++ or resource intermediates are left in the source tree.

Both compilers are built from their source tree root (`cmake -S <tree> -B <build>`). The CMake cross-build options used for each tree are:

```sh
cmake -S <tree> -B <build> \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ \
  -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXE_LINKER_FLAGS='-static -static-libgcc -static-libstdc++' \
  -DBUILD_TESTING=OFF
cmake --build <build> --target nifec -j 2
```

The resulting installer has a ~4.04 MB embedded payload across 2 releases, 9 components, and 55 files; the stripped executable is about 5.5 MB. The only DLL imports are Windows system libraries (kernel32, user32, gdi32, shell32, ole32, advapi32, and the Windows UCRT API sets). No MinGW runtime DLLs are required.

A fresh build should be produced after payload sources change; the test suite compares installed payload files against the worktree and commit `8f69ed1`.

## Releases and components

| Release | Source | Components |
| --- | --- | --- |
| `0.5.0` (Latest) | current worktree (`VERSION`) | `compiler`, `libraries`, `examples`, `engine`, `docs` |
| `0.4.0` | git commit `8f69ed1` | `compiler`, `libraries`, `examples`, `docs` (no `engine`) |

Payload paths under `<installRoot>\<version>\`:

| Component | Files |
| --- | --- |
| `compiler` | `bin\nifec.exe` |
| `libraries` | `share\nife\lib\*.nife` (Graphics, OpenGL, Vulkan, Window) |
| `examples` | `share\nife\examples\*.nife` and `share\nife\shaders\*` |
| `engine` (0.5.0 only) | `engine\NifeEngine.exe`, `engine\NifeEngine.dll`, `engine\NifeEngine.deps.json`, `engine\NifeEngine.runtimeconfig.json`, `engine\gameplay.dll`, `engine\README.md` |
| `docs` | `share\doc\nife\README.md`, component READMEs (`lib`, `examples`, `src`, `tests`, and `engine` when present), and `share\doc\nife\plans\*.md` |

The `0.5.0` compiler prints `nifec 0.5.0` for `--version`. The `0.4.0` compiler predates `--version` and is validated with `--help`.

### Install root state

- Default GUI root: `%LOCALAPPDATA%\Nife`. The CLI always takes an explicit `<root>` argument.
- Installed component markers: `<root>\<version>\.installed\<component>`.
- Default release marker: `<root>\.default` (contains the version id).
- Default compiler copy: `<root>\bin\nifec.exe` (copied from the selected default version's `bin\nifec.exe`).
- User PATH: `<root>\bin` is appended to `HKCU\Environment\Path` with its existing value type (`REG_SZ` or `REG_EXPAND_SZ`), only if absent, followed by a `WM_SETTINGCHANGE` broadcast for `Environment`.
- Auto-default: the first compiler install into a root with no `.default` sets that release as default. Installing a compiler into an already-defaulted root does not change the default. Removing the compiler from the default release clears `.default` and deletes the default compiler copy. Uninstalling the default release clears both as well.
- Modify semantics: ticking newly listed components installs them; installed components that are no longer ticked (or listed) are removed along with their files and markers. Unrelated components stay untouched. Use Repair to re-extract installed components.
- Long paths: filesystem operations use extended-length (`\\?\`) paths, and the manifest declares `longPathAware`.

## GUI

Run `NifeInstaller.exe` with no arguments.

- Window title: **Nife Installer**; default client area 1040x700 at 96 DPI, scaled from PerMonitorV2 DPI awareness; custom-drawn with double-buffered GDI and a Segoe UI type scale.
- Dark sidebar: release rows for `0.5.0` (with a `Latest` badge) and `0.4.0`, with `Default` / `Installed` / `Not installed` badges. Click a release to switch; installed releases show their installed components checked, while not-installed releases start with every component checked.
- Main panel: heading with status badges; component checklist with large rounded rows (checkbox, name, description, installed status, size); `Select all` checkbox (shows a mixed state when only some components are ticked). Hover/pressed states and a hand cursor cover release rows, component rows, checkboxes, buttons, and Select all.
- Install location: editable path field and Browse button (native `SHBrowseForFolderW` folder picker). Changing the path rescans installed state and resets the checklist to match that root.
- Bottom bar: primary button (`Install` for a not-installed release, `Modify` for an installed one), `Set default`, `Repair`, `Uninstall` (with a Yes/No confirmation that defaults to No), a status line, and a progress bar. Buttons are disabled when not applicable.
- Operation errors appear in the status line and a MessageBox; validation errors appear in the status line. Exceptions are caught so the window does not crash.
- Keyboard: `Escape` closes the window unless busy; `Enter` triggers the primary Install/Modify action (including while the path field is focused); `Tab` / `Shift+Tab` cycle focus with a visible focus ring; `Space` toggles the focused component, Select all, or selects the focused release; `Up` / `Down` move focus between component or release rows.

## Command line

The executable is a GUI-subsystem binary, but CLI mode attaches to or writes to the parent console/pipes when invoked with arguments.

```text
NifeInstaller.exe                                      Launch the GUI
NifeInstaller.exe --help                               Print usage
NifeInstaller.exe --list                               List releases and components
NifeInstaller.exe --status <root>                      Show installed state and default
NifeInstaller.exe --install <root> <version> <components>
NifeInstaller.exe --repair <root> <version>
NifeInstaller.exe --uninstall <root> <version>
NifeInstaller.exe --default <root> <version>
```

- `<components>` is a comma-separated list of component ids (for example `compiler,libraries`); `all` selects every component of that release. Whitespace around tokens is trimmed; empty tokens are rejected.
- `--install` on a release that is already installed applies the given set like Modify: adds new components, removes installed components that are not listed.
- `--repair` re-extracts every component with an installed marker and restores the default compiler copy when that release is the default.
- `--default` requires the compiler component to be installed in that release.
- Exit code is `0` on success, nonzero on errors (usage/catalog validation errors use `2`; filesystem/operation errors use `1`). Errors are written to stderr prefixed with `error:`.
- CLI roots are Windows paths (for example `C:\Users\me\AppData\Local\Nife`). Under Wine, convert a Linux temporary path with `winepath -w`; for paths longer than `MAX_PATH`, pass a `Z:\...` path directly.

Examples:

```text
$ NifeInstaller.exe --list
Nife Installer catalog
0.5.0 (Latest)
  compiler - Nife compiler: ...
  libraries - Standard libraries: ...
  examples - Examples and shaders: ...
  engine - NifeEngine host: ...
  docs - Documentation: ...
0.4.0
  compiler - Nife compiler: ...
  libraries - Standard libraries: ...
  examples - Examples and shaders: ...
  docs - Documentation: ...

$ NifeInstaller.exe --install C:\Users\me\AppData\Local\Nife 0.5.0 all
Installed Nife 0.5.0: compiler, libraries, examples, engine, docs

$ NifeInstaller.exe --status C:\Users\me\AppData\Local\Nife
Root: C:\Users\me\AppData\Local\Nife
Default: 0.5.0
0.5.0: installed compiler, libraries, examples, engine, docs
0.4.0: not installed

$ NifeInstaller.exe --install C:\Users\me\AppData\Local\Nife 0.5.0 compiler,libraries
Modified Nife 0.5.0: compiler, libraries

$ NifeInstaller.exe --default C:\Users\me\AppData\Local\Nife 0.4.0
Default version set to 0.4.0.
```

## Tests

```sh
python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe --require-gui
```

Options: `--no-gui` skips the window drive; `--require-gui` fails instead of skipping when Xvfb/xdotool/ImageMagick tools are missing; `--screenshots-dir` changes where GUI screenshots are written (default `/tmp/opencode`); `--verbose` prints CLI commands.

Environment and cleanup:

- Wine runs with `WINEDEBUG=-all`, `WINEDLLOVERRIDES=mscoree,mshtml=`, and without `DISPLAY`, `WAYLAND_DISPLAY`, or `WAYLAND_SOCKET` for CLI tests.
- If `WINEPREFIX` is set in the environment, the CLI tests use that prefix (it is not killed); otherwise a temporary prefix is created and cleaned up. GUI tests always create and clean up their own fresh prefix so the default `%LOCALAPPDATA%\Nife` root is isolated and the prefix is initialised with the X display available.
- GUI tests start their own private Xvfb display with a generated `xauth` cookie (looking first for tools in `/tmp/opencode/tgr-verify/x/usr/bin` and their libraries in `/tmp/opencode/tgr-verify/x/usr/lib`, then in `PATH`). They never use the caller's `DISPLAY`, and they terminate the Xvfb, GUI process, and owned `wineserver` instances on exit.
- GUI screenshots are saved as `windows-installer-initial.png`, `windows-installer-installed.png`, `windows-installer-release-040.png`, `windows-installer-unticked.png`, and `windows-installer-040-installed.png` in the screenshots directory.

Coverage:

- CLI: `--help`, `--list` (both releases and exact component sets), empty `--status`, installing all five `0.5.0` components, payload and marker verification against worktree files, `nifec.exe --version` output `nifec 0.5.0`, compiling and running a sample `.nife` Windows program under Wine, installing `0.4.0` compiler + libraries and validating `--help` and library bytes against commit `8f69ed1`, side-by-side versions, `--status`, `--default` switching (file and `bin\nifec.exe` copy), `--repair` restoring deleted library/engine/default-copy files, modify add/remove including compiler removal and default clearing, PATH registry presence and deduplication, `--uninstall` removing version files/markers/default copies, long roots over `MAX_PATH`, and bad version/component/argument/not-installed/default-without-compiler error cases.
- GUI: selects the `0.4.0` sidebar row, ticks/untick components, clicks `Install`/`Modify`, verifies installed files and default behavior, captures screenshots, and closes with `Escape`. The native Browse folder dialog is not automated.

## Runtime and verification limits

- The installer is unsigned; no code-signing certificate is configured. Windows SmartScreen may warn.
- The engine component is a framework-dependent `win-x64` publish of `NifeEngine`: it needs the .NET 10 Windows runtime installed to run `NifeEngine.exe`. The host, `gameplay.dll`, and their `.deps.json`/`.runtimeconfig.json` files are installed but are not executed by the Wine tests.
- The `nifec.exe` compilers are statically linked with libgcc/libstdc++ and depend only on Windows system/UCRT APIs; they have no .NET or MinGW runtime DLL requirement.
- All verification was performed on Linux under Wine 11 on isolated Xvfb displays. Native Windows 10/11 execution, native DPI scaling, the Browse dialog, DWM dark title-bar theming, and actual `WM_SETTINGCHANGE` consumers were not independently verified. The registry write itself is checked under Wine.
- Long-path behavior is verified under Wine using extended-length paths; physical path limits depend on the Windows filesystem/configuration.
- `LicenseRef-Nife`: the repository has no `LICENSE` file. Package and installer metadata use `LicenseRef-Nife` and do not assert a specific license.
