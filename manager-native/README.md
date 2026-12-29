# Native Nife Installation Manager

`manager-native/` is a native Linux desktop Installation Manager built with
Nife and the native `Neat` XML/CSS UI library. It opens a GTK 3 window through
`libneatui.so` and talks to the existing Linux `libnifeinstall.so` helper.
There is no WebFrame import, no `.nwap` pack, and no embedded browser.

The existing WebFrame manager under `manager/`, its AppImage builder
(`packaging/linux/build_manager.py`), and its tests remain unchanged.

## Architecture

| File | Role |
| --- | --- |
| `app.ui.xml`, `app.ui.css` | Native Neat layout and theme. Dark by default; `.neat-theme-light` variables support `<ui theme="light">`. |
| `icon.png` | 256x256 manager icon reused from `manager/desktop/nife-installation-manager.png`. |
| `src/main.nife` | Neat host window loop, `nifeinstall` C ABI calls, UI command generation, event/progress/error handling, and action gating. |
| `src/manager_core.nife` | Pure Nife state machine, JSON protocol parsing, request builders, component selection, and gating predicates. It has no Neat/native imports and is tested independently. |
| `packaging/linux/build_native_manager.py` | Builds `nifec`, `neatui`, and `nifeinstall`; compiles the manager; stages helpers/UI into a portable app directory and validates no WebFrame artifact is present. |
| `tests/neat_manager.py` | Deterministic app build/staging/ELF checks, UI/native layout checks, Linux + Wine pure-Nife core tests, packaging check, helper fixture integration, and optional Xvfb GUI smoke (skips without an isolated display). |

`main.nife` builds every screen update as a host JSON command sent through
`Neat.SendBuffer` (`update`, `value`, batched `visible`, and `class`) and
correlates helper responses by request id. Helper async `progress` events drive
the status text and 0..100 progress bar. Errors appear in the native banner and
status line.

The helper protocol used is `nifeinstall` ABI v1 (`native/installer/nifeinstall.h`):
`snapshot`, `refresh`, `catalog`, `install`, `repair`, `uninstall`,
`set_default`, and `open_folder`. Requests are `{"id":N,"command":"..."}` JSON
objects; responses carry `ok`, `data` or `error`; progress events carry
`operation`, `phase`, `done`, `total`, and `message`.

### Neat helper additions used by this app

`native/neat` gained three small general host-command capabilities required by
this UI (documented in `native/neat/README.md` and `tools/neat/README.md`):

- `value` updates `<progress>` (fraction for GTK `GtkProgressBar`, `PBM_SETPOS`
  on Win32) in addition to input/select/slider/checkbox/disabled.
- `update` text also updates `<checkbox>` labels.
- `class` and `visible` accept an optional `"ids"` array to target multiple
  nodes with a single rebuild; the manager batches row visibility changes so
  catalog/refresh updates do not rebuild once per row.

`lib/Json.nife` gained general bounded helpers used by the host parser:
`IsValidRange`, `TryGetField`/`TryGetFieldBytes`/`TryGetFieldValidBytes`,
`ArrayLengthBytes`/`ArrayLengthValidBytes`,
`ArrayItemBytes`/`ArrayItemValidBytes`, and `DecodeStringBytes`. Existing
`Json` APIs and catalog counts are unchanged.

## UI controls and stable ids/actions

Root: `<ui title="Nife Installation Manager" width="1200" height="780"
theme="dark" name="native-manager">`.

| Id | Action / event | Purpose |
| --- | --- | --- |
| `refresh-releases` | `refresh-releases` | Send `refresh` to the helper. |
| `refresh-root` | `refresh-root` | Send `snapshot` to reload installed versions/root. |
| `release-0`..`release-7` | `select-release` click (id identifies slot) | Select a release card; host loads its `catalog`. |
| `comp-compiler`, `comp-libraries`, `comp-examples`, `comp-engine`, `comp-docs` | `change` (id identifies component) | Standard component selection. |
| `comp-lib-0`..`comp-lib-47` | `change` (id identifies component) | Library component selection (up to 48 catalog libraries). |
| `select-all` | `select-all` | Select all valid components or clear all. |
| `install` | `install` | Primary button; label `Install`/`Modify`; sends `install` with selected component ids. |
| `repair` | `repair` | Sends `repair` for the selected installed release. |
| `uninstall` | `uninstall` | Two-click confirmation (`Confirm uninstall`, resets after ~4 s or another action); sends `uninstall`. |
| `set-default` | `set-default` | Sends `set_default` when the installed release has the compiler. |
| `open-folder` | `open-folder` | Sends `open_folder` for the install root. |
| `banner-dismiss` | `dismiss-banner` | Hides the error banner. |

Display/status ids updated by the host: `release-slot-0`..`release-slot-7`
(containers), `release-N-channel`, `release-N-status`, `release-N-meta`,
`release-title`, `release-notes`, `badge-channel`, `badge-state`,
`release-meta`, `root-path`, `root-hint`, `banner`, `banner-text`,
`components-count`, `components-note`, `status-text`, and `progress`
(`max="100"`).

State/gating rules:

- All requests and operations disable the action buttons, release cards, and
  component checkboxes while pending.
- `install` requires a ready catalog and at least one selected component; its
  label is `Modify` when the selected release is installed.
- `repair`/`uninstall` require an installed selected release; `set-default`
  also requires the installed compiler and rejects the current default.
- `open-folder` requires loaded snapshot/root state.
- Dependencies listed by the catalog are expanded by `nifeinstall` on install;
  after every snapshot-changing operation, the host reloads `catalog` so
  installed flags and the selection reflect the helper's final state.
- The sidebar shows up to 8 releases; the current `lib/catalog.json` has 48
  libraries, fitting the 48 library rows. Releases beyond 8 and libraries
  beyond 48 are not rendered (the UI shows a note when libraries overflow).

## Build and run

Requirements: Linux with GTK 3 development packages and the `nifeinstall`
dependencies (`libcurl`, `libarchive`, GLib, json-c), CMake, Ninja/Make, and a
C++20 compiler.

```sh
cmake -S . -B /tmp/opencode/nife-manager-build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build /tmp/opencode/nife-manager-build --target nifec neatui nifeinstall --parallel
/tmp/opencode/nife-manager-build/nifec --target linux-x64 --lib-dir lib \
  --native-dir /tmp/opencode/nife-manager-build/share/nife/native/linux-x64 \
  -o /tmp/opencode/nife-installation-manager-native \
  manager-native/src/main.nife manager-native/src/manager_core.nife
/tmp/opencode/nife-installation-manager-native manager-native/app.ui.xml manager-native/app.ui.css [root-override]
```

`Main` arguments are `[markupPath] [cssPath] [rootOverride]`, defaulting to
`app.ui.xml`, `app.ui.css` (with a `manager-native/app.ui.xml` +
`manager-native/app.ui.css` fallback when run from the repo root), and the
helper's normal root selection (`NIFE_INSTALL_ROOT`, `$XDG_DATA_HOME/nife`, or
`~/.local/share/nife`).

Portable app directory (no network required):

```sh
python3 packaging/linux/build_native_manager.py --build-dir /tmp/opencode/nife-manager-build
```

This writes `dist/linux/nife-installation-manager-native/` containing the
executable, `AppRun`, desktop entry, icon, `app.ui.xml`, `app.ui.css`,
`libneatui.so`, and `libnifeinstall.so`. The script validates ELF helper
exports, `$ORIGIN` RUNPATH, required UI ids, and rejects WebFrame artifacts.
`--output DIR` selects another directory; the script refuses to overwrite a
non-empty directory unless it is a recognized previous native-manager appdir
and rejects unsafe paths or symlinks. An optional `--appimage OUT
--appimagetool TOOL` path embeds the portable directory using a caller-supplied
pinned/cached `appimagetool`; the script never downloads tools or assets.

## Tests

```sh
python3 tests/neat_manager.py --nifec build/nifec --build-dir build
# optional: add --windows-native-dir DIR when a cross-built neatui.dll is available
```

The test validates the UI markup/CSS with `tools/neat/neat.py`, a native
`neat_doc` layout probe (hidden slots/containers, root size, required ids), and
a host-command parser probe (batched `ids`, progress `value`, update/checked/
disabled fields), builds the
Linux app, verifies staged helpers and that no `libnifeweb.so` is linked or
staged, compiles/runs `tests/apps/native_manager_core.nife` on Linux and under
Wine, checks Windows app compilation when a Windows `neatui.dll` directory is
provided, runs the packaging script, and exercises the real helper against
local GitHub/tarball fixtures. A GUI smoke runs only under an isolated
`xvfb-run`; without it the script prints a skip note (or returns 77 with
`--require-gui`). It never opens a window on the caller's live desktop.

## Current limits and platform status

- Linux-first: only Linux has the `nifeinstall` helper; the Nife app and core
  compile for `windows-x64`/Wine, but a native Windows manager runtime would
  need a Windows helper. The Neat Win32 backend command additions compile but
  were not runtime-interacted on this host.
- Visual/runtime interaction was not exercised on a live display in this
  branch's verification environment (no Xvfb/display available); markup/CSS
  validation and native `neat_doc` layout checks passed, and GUI smoke skips
  cleanly. The existing WebFrame manager remains the verified GUI path.
- No in-app cancellation: the helper ABI has no cancel command. Closing the
  window stops the worker and cancels downloads/extraction best-effort; no
  keyboard shortcut layer is implemented.
- Release parsing preserves helper order (GitHub API order); releases are not
  re-sorted in Nife. Installed-only releases absent from a successful refresh
  are not synthesized into the sidebar.
- `open_folder` relies on desktop integration; local fixture tests set
  `NIFE_MANAGER_NO_DESKTOP=1` and do not launch a file manager.
- Fixed 48 library rows cover the current 48-module catalog; larger future
  catalogs show the overflow note and only the first 48 libraries are
  selectable from the UI.
- Card selection styling uses Neat `class`, which rebuilds the native layout
  (one or two rebuilds per selection); visibility changes are batched to one
  rebuild per show/hide group.
