# Nife Windows installation

## Nife Installation Manager

Build `dist/windows/NifeInstallationManager.exe` and its setup program with:

```sh
python3 packaging/windows/build_manager.py
```

Run `NifeInstallationManagerSetup.exe` and choose **Install for me only** or
**Install for all users**. Per-user setup does not require elevation. The
all-users choice requires administrator approval. Setup adds a Start Menu
shortcut and an Apps & Features uninstall entry; removing the manager does not
remove installed Nife toolchains.

The manager checks GitHub Releases when opened and offers stable versions plus
the nightly preview. It selects newest stable release by default. Select a
release and the compiler, libraries, examples,
engine, or documentation you want. Required library dependencies are selected
automatically. Downloads are checked against the SHA-256 digest published with
each release. Install, modify, repair, set the default compiler, and uninstall
are explicit actions; no release updates are installed silently. The default
toolchain root is `%LOCALAPPDATA%\Nife`.

The CLI is available for automation:

```text
NifeInstallationManager.exe --list
NifeInstallationManager.exe --status <root>
NifeInstallationManager.exe --install <root> <version> <components>
NifeInstallationManager.exe --repair <root> <version>
NifeInstallationManager.exe --default <root> <version>
NifeInstallationManager.exe --uninstall <root> <version>
```

The manager is a Nife.WebFrame component app: the installed launcher and CLI
live in `NifeInstallationManager.exe`, while `NifeManagerHost.exe` (compiled
from `manager/manager.nife`) opens the shared web UI from `manager.nwap`.
`nifeinstall.dll` performs background downloads and verified installs;
`nifeweb.dll` uses the system's installed Microsoft Edge WebView2 Evergreen
runtime. Setup embeds and deploys all six sidecars in both installation scopes
and removes only its managed files on uninstall.

These manager assets are prepared by development/nightly workflows but are
not included in already-published `v0.8.1` release. The Wine lifecycle checks
cover manager downloads, install, repair, default selection, setup scopes and
uninstall; `tests/manager_webview2.py` is the native Windows WebView2 smoke
check and passed in `.github/workflows/webframe-windows.yml` run `50967441240`.
Native Windows interactive UAC verification remains unverified.

## Legacy offline installer

`NifeInstaller.exe` remains an offline Windows x64 component manager. It embeds
the catalog and all payloads. **0.8.1 is the current version.**
“Latest” refers to the newest version in the locally built installer.

| Version | Source | Components in `--list` order |
| --- | --- | --- |
| `0.8.1` (Latest) | Current worktree | `compiler`, individual `lib-*` IDs in catalog order, `examples`, `engine`, `docs` |
| `0.8.0` | Commit `31d4d92` | `compiler`, individual `lib-*` IDs in catalog order, `examples`, `engine`, `docs` |
| `0.7.0` | Commit `799991c` | `compiler`, individual `lib-*` IDs in catalog order, `examples`, `engine`, `docs` |
| `0.6.2` | Commit `3d6ce3b` | `compiler`, individual `lib-*` IDs in catalog order, `examples`, `engine`, `docs` |
| `0.6.1` | Commit `8464a5c` | `compiler`, individual `lib-*` IDs in catalog order, `examples`, `engine`, `docs` |
| `0.6.0` | Commit `3308ec1` | `compiler`, individual `lib-*` IDs in catalog order, `examples`, `engine`, `docs` |
| `0.5.0` | Commit `569af62` | `compiler`, `libraries`, `examples`, `engine`, `docs` |
| `0.4.0` | Commit `8f69ed1` | `compiler`, `libraries`, `examples`, `docs` |

Releases `0.8.0`, `0.7.0`, `0.6.2`, `0.6.1` and `0.6.0` use the individual library picker; `0.5.0` and `0.4.0` expose a single `libraries` bundle. Every release except `0.4.0` includes `engine`.

## Choose libraries in the installer

1. Run `NifeInstaller.exe` without arguments. Select `0.8.1` and check the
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
IDs. For 0.8.1, 0.8.0, 0.7.0, 0.6.2, 0.6.1 and 0.6.0, `libraries` is shorthand for every library,
not a separate payload. `all` selects every component of the requested version.

```text
NifeInstaller.exe --list
NifeInstaller.exe --status <root>
NifeInstaller.exe --install <root> <version> <components>
NifeInstaller.exe --install <root> 0.8.1 compiler,lib-json,lib-ppm
NifeInstaller.exe --repair <root> <version>
NifeInstaller.exe --default <root> <version>
NifeInstaller.exe --uninstall <root> <version>
```

Replace `<root>` with a Windows directory. For example, in `cmd.exe`:

```bat
NifeInstaller.exe --install "%LOCALAPPDATA%\Nife" 0.8.1 compiler,lib-json,lib-ppm
NifeInstaller.exe --status "%LOCALAPPDATA%\Nife"
"%LOCALAPPDATA%\Nife\0.8.1\bin\nifec.exe" --list-libs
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
| `compiler` | `bin\nifec.exe`; latest 0.8.1 also adds `bin\nifeweb-pack.exe` and `share\nife\native\windows-x64\nifeweb.dll` |
| `lib-*` or legacy `libraries` | `share\nife\lib\*.nife` |
| `examples` | `share\nife\examples\` and `share\nife\shaders\` |
| `engine` (0.8.1, 0.8.0, 0.7.0, 0.6.2, 0.6.1, 0.6.0 and 0.5.0) | `engine\NifeEngine.exe`, `gameplay.dll` and host files |
| `docs` | `share\doc\nife\` |

The installer tracks components in `<root>\<version>\.installed\`. The first
compiler becomes the default. **Set default** or `--default` requires an
installed compiler, records its version in `<root>\.default`, copies it to
`<root>\bin\nifec.exe` and adds `<root>\bin` to the user `Path` if missing.
Open a new terminal to use the updated path. Removing the default compiler
clears the marker and copy; select another installed compiler explicitly.

`0.8.1` is the only release that includes `nifeweb-pack.exe` and
`share\nife\native\windows-x64\nifeweb.dll`; earlier versions and legacy
releases do not include helper files. The `0.8.1` catalog has 46 modules in 9
groups (`core` has 2 and Graphics has 5, including `WebFrame`). The library
picker builds its groups and module rows from the catalog and scrolls when
they exceed the visible area, so adding catalog groups or modules needs no
fixed picker cap (issue #18, `1a99cfc`).
The latest compiler payload includes `nifeweb-pack.exe`, the WebView2-backed
`nifeweb.dll`, its loader and license; previous releases remain unchanged and
no WebView2 runtime is bundled. `nifec --target windows-x64` stages those
sidecars beside generated executables.

## Build and test from Linux

Use a checkout containing the legacy commits. Requirements: Python 3,
CMake, Git, `tar`, MinGW-w64 (`x86_64-w64-mingw32-g++`, `windres` and
`strip` with the same prefix), the .NET 10 SDK and Wine.

```sh
python3 packaging/windows/build_installer.py
python3 packaging/windows/build_portable.py
python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe --require-gui
```

Rebuild `dist/windows/NifeInstaller.exe` after changing the catalog or payload
sources. The portable builder installs `0.8.1 all` into a temporary Wine root,
verifies `bin/nifeweb-pack.exe` runs under Wine and `nifeweb.dll` loads and
answers its exported symbols, and writes `dist/windows/nife-0.8.1-windows-x64.zip`
and its checksum. Extract the entire ZIP so the compiler can find its libraries
and `share\nife\native\windows-x64\nifeweb.dll`.

Use a disposable Wine prefix for CLI tests. The GUI checks use a private Xvfb
display and require `xauth`, `xdotool` and ImageMagick `import`. `--no-gui`
skips them. Wine checks do not establish native Windows behavior, including
DPI scaling, the Browse dialog or how running applications handle `Path` changes.

The installer is unsigned, so SmartScreen may warn. Neither the installer nor
the compiler needs .NET. Running the optional engine host requires the .NET 10
Windows runtime.
