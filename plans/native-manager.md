# Native Neat Installation Manager

Status: implementation plan on `feature/neat-install-manager` (base `2590340`).

## Goal

Add a native Nife desktop Installation Manager under `manager-native/` using
`Nife.Neat` (XML + CSS rendered by `libneatui.so` / `neatui.dll`) and the real
Linux `nifeinstall` helper. Keep the existing WebFrame `manager/` app, its
AppImage builder, and its tests unchanged.

User-visible behavior:

- Native window with a Visual Studio Installer-inspired dark/light layout:
  brand/subtitle/refresh and release cards in the left sidebar, install
  location, selected release header/notes, component checkboxes (fixed
  standard slots + fixed 48 library rows), progress bar/status, and gated
  Install/Modify, Repair, Uninstall, Set Default, Open Folder, Refresh, and
  Select All actions.
- Host logic sends `snapshot`, `refresh`, `catalog`, `install`, `repair`,
  `uninstall`, `set_default`, and `open_folder` to `libnifeinstall.so`, shows
  progress/events, correlates ids, handles errors in the UI, and gates actions
  from real state.
- Packaging builds a portable app directory under `dist/linux` (or `--output`)
  with the compiled manager executable, `app.ui.xml`, `app.ui.css`, icon,
  `libneatui.so`, and `libnifeinstall.so`; never stages WebFrame helpers.
- Deterministic tests build/compile the app, verify staged helpers and no
  `libnifeweb` linkage, run pure Nife state/protocol tests on Linux and Windows
  (Wine when available), and exercise the helper against local fixtures. GUI
  runtime test skips with 77 without an isolated display.

## Current findings

- `lib/Neat.nife` binds `neatui_*` directly, has no WebFrame dependency, and
  `nifec` stages `libneatui.so`/`neatui.dll` for `extern("libneatui.so", ...)`.
- `native/installer/nifeinstall.h` is ABI v1: `nifeinstall_create/send/poll/
  last_error/destroy`, max request/response 262144; JSON request/response with
  `id`, `ok`, `data`/`error`, and async `progress` events.
- `lib/Json.nife` validates JSON and reads top-level object members, but has no
  bounded value-slice property lookup, array length/item access, or string
  decoding. The native manager needs those to parse helper responses in Nife.
- `native/neat` host commands support `update` text on labels/buttons,
  `value` for input/select/slider/checkbox/disabled, `class`, `visible`, and
  `navigate`. Gaps for this UI: progress bars do not react to `value`, checkbox
  labels do not react to `update`, and `visible`/`class` only target one id and
  rebuild per command.
- Neat has no templating: fixed markup slots and host `visible`/`update`/
  `value`/`class` commands must drive all dynamic rows. Repeated visibility
  changes need a batched multi-id command to avoid one full rebuild per row.
- `tests/installation_manager_linux.py` already builds deterministic GitHub
  release/tarball fixtures and `Manager` ctypes wrapper; the new tests reuse
  those helpers without editing that file.
- Toolchain build dir `/tmp/opencode/nife-manager-build` configures with
  `-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF` and builds `nifec`,
  `neatui`, `nifeinstall`; no Xvfb is available on this host, so GUI runtime
  checks will skip 77.

## Scope and non-goals

In scope:

- `manager-native/src/main.nife`, `manager-native/src/manager_core.nife`,
  `manager-native/app.ui.xml`, `manager-native/app.ui.css`,
  `manager-native/icon.png`, `manager-native/README.md`.
- `lib/Json.nife` general bounded helpers + docs/tests.
- Minimal general Neat host-command extensions (progress `value`, checkbox
  label `update`, batched `visible`/`class` via optional `ids`) with Linux +
  Windows backends and README updates.
- `packaging/linux/build_native_manager.py`, `tests/neat_manager.py`, docs,
  changelog, plan notes.
- Optional Windows compile checks; Windows native manager runtime is not
  required (Linux helper only exists).

Non-goals:

- Replacing or modifying `manager/` WebFrame app, `packaging/linux/build_manager.py`,
  `tests/windows_manager.py`, or existing WebFrame tests.
- Cancel command in `libnifeinstall` (protocol has none; closing the window
  stops the worker best-effort). No keyboard shortcuts or drag interactions.
- Full 512-library catalog rendering; 48 library slots cover the current
  catalog (`lib/catalog.json`) and overflow is reported in the UI/README.
- Windows installation helper or Windows native runtime verification.

## Stable UI contract

Root: `<ui title="Nife Installation Manager" width="1200" height="780"
theme="dark" name="native-manager">`; CSS also supports `.neat-theme-light`.

Button/action ids (`action` attribute):

- `refresh-releases` / `refresh-releases`
- `refresh-root` / `refresh-root`
- `select-all` / `select-all`
- `install` / `install` (label Install or Modify)
- `repair` / `repair`
- `uninstall` / `uninstall` (two-click confirm label)
- `set-default` / `set-default`
- `open-folder` / `open-folder`
- `banner-dismiss` / `dismiss-banner`

Release cards: slots 0..7 with ids `release-0`..`release-7` (buttons,
`action="select-release"`), `release-N-channel` (badge), `release-N-status`
(badge), `release-N-meta` (text). Slot containers `release-slot-N` carry
`hidden` initially.

Header/location/status: `release-title`, `release-notes`, `badge-channel`,
`badge-state`, `root-path`, `root-hint`, `status-text`, `progress` (max 100),
`banner` (panel, hidden initially), `banner-text`, `components-count`,
`components-note`.

Components (checkboxes, ids are slot ids used directly in events):

- Standard slots: `comp-compiler`, `comp-libraries`, `comp-examples`,
  `comp-engine`, `comp-docs`.
- Library slots: `comp-lib-0`..`comp-lib-47` inside slot containers
  `comp-slot-lib-0`..`comp-slot-lib-47` (slot containers hidden initially);
  standard slot containers `comp-slot-compiler`, etc.

Host uses only Neat commands: `update` (text on text/badge/button/checkbox),
`value` (`value` on progress 0..100, `checked`, `disabled`), `class` (selected
button class), and batched `visible` (`ids` array + `visible`).

## Work packages

| WP | Owner | Files | Deliverable |
| --- | --- | --- | --- |
| WP1 | Json implementer | `lib/Json.nife`, `lib/README.md`, `tests/libraries/formats.nife` | Add bounded range APIs: `IsValidRange`, `TryGetField[Bytes|ValidBytes]`, `ArrayLength[Bytes|ValidBytes]`, `ArrayItem[Bytes|ValidBytes]`, `DecodeStringBytes`; preserve existing APIs/semantics and 48-module catalog; add focused cases |
| WP2 | Neat helper implementer | `native/neat/neat_doc.h`, `neat_doc.cpp`, `neat_gtk.cpp`, `neat_win32.cpp`, `native/neat/README.md`, `tools/neat/README.md` | Extend `HostCommand` with `ids`; batched `visible`/`class` with one rebuild; progress `value` updates GTK/Win32 progress bars; `update` text updates checkbox labels; document; keep Linux and Windows compiling |
| WP3 | UI implementer | `manager-native/app.ui.xml`, `manager-native/app.ui.css`, `manager-native/icon.png` | Polished dark/light Visual Studio Installer layout matching stable ids/actions; validate with `tools/neat/neat.py build`; `hidden` class works with Neat `display:none` |
| WP4 | Conductor | `manager-native/src/manager_core.nife`, `manager-native/src/main.nife` | Pure state/request/response helpers + Neat/nifeinstall host loop using WP1/WP2/WP3 contracts |
| WP5 | Packaging implementer | `packaging/linux/build_native_manager.py` | Build/stage/validate portable app dir under `dist/linux/...` or `--output`; no network required; no `libnifeweb` staged; optional AppImage only with cached/`--appimagetool` |
| WP6 | Tests implementer | `tests/neat_manager.py`, `tests/apps/native_manager_core.nife` | Build app/test binary, staging/ELF checks, core Nife tests Linux + Windows/Wine, helper fixture integration, optional skip-77 GUI smoke |
| WP7 | Docs/scribe | `manager-native/README.md`, `packaging/linux/README.md`, `README.md`, `CHANGELOG.md`, `plans/native-manager.md`, `plans/installation-manager.md` | Native manager docs, IDs/actions, architecture, build, limits, status |

Dependencies/waves:

1. Wave 1 (parallel): WP1, WP2, WP3, WP5 (packaging script can target agreed paths).
2. Wave 2: WP4 after WP1/WP2/WP3 contracts; WP6 after WP4 core exists.
3. Wave 3: WP7, conductor integration/verification/review.

## Assumptions

- Native manager is Linux-first (only Linux `nifeinstall` exists). `nifec`
  still compiles the Nife app for `windows-x64` to catch compiler portability
  issues; runtime requires Linux helper. Platform status documented.
- Fixed sidebar slots: 8 releases; fixed component slots: 5 standard + 48
  libraries (current catalog maximum). Extra releases/libraries beyond slots
  are not rendered; overflow note documented.
- Release parsing uses helper-provided order (newest API order) rather than
  re-sorting in Nife. Installed-only releases absent from a successful refresh
  are not fabricated; refresh failure shows error and installed versions from
  snapshot drive gating only where they match releases.
- UI selects all components by default for a not-installed release; installed
  release selects components flagged installed by `catalog`. Dependencies are
  expanded by `nifeinstall` on install, then the catalog is reloaded to show
  the resulting installed set.
- Two-click uninstall confirmation resets after ~4 seconds or on other action.
- No new third-party dependencies; no changes to existing packaging/test
  expectations for `manager/`.

## Verification

- Configure/build: `cmake -S . -B /tmp/opencode/nife-manager-build -G Ninja
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF`; build `nifec neatui
  nifeinstall`.
- `python3 tests/neat_manager.py --nifec /tmp/opencode/nife-manager-build/nifec
  --build-dir /tmp/opencode/nife-manager-build` (the new test builds app/tests
  and exercises core/fixtures; GUI window test skips 77 without display).
- `python3 tests/neat.py --nifec /tmp/opencode/nife-manager-build/nifec
  --nifeweb-pack <path if built>`; `tests/libraries.py`/formats group as
  applicable.
- `python3 tests/installation_manager_linux.py --lib
  /tmp/opencode/nife-manager-build/share/nife/native/linux-x64/libnifeinstall.so`
  (regression, unchanged).
- Packaging: `python3 packaging/linux/build_native_manager.py --build-dir
  /tmp/opencode/nife-manager-build --output /tmp/opencode/native-manager-dist`
  and inspect staged files/ELF deps.
- Windows compile checks: cross-compile app/core test via `nifec --target
  windows-x64` and build/verify `neatui.dll` if cross build works; run core test
  under Wine if available.

## Acceptance criteria

- `manager-native` app compiles with `nifec`, opens a Neat native window from
  `app.ui.xml` + `app.ui.css`, has no WebFrame import and no `.nwap`.
- Real helper integration: refresh/snapshot/catalog/install/repair/uninstall/
  set_default/open_folder commands sent and correlated; progress bar/status and
  errors update the UI; buttons gated by real state.
- Staged app dir contains manager executable, UI files/icon, `libneatui.so`,
  `libnifeinstall.so`, and no `libnifeweb.so`; executable does not link
  `libnifeweb`.
- `tests/neat_manager.py` passes deterministically on this host (with any GUI
  runtime portion skipped 77), and existing Neat/helper tests do not regress.
- Docs/changelog explain native manager, IDs/actions, build, and limits.

## Risks / limits

- GUI visual/interactive behavior cannot be checked on this host (no Xvfb or
  isolated display); runtime test skips 77 and visual polish is verified only
  by markup/CSS validation and deterministic doc/layout checks.
- Neat layout rebuilds on class/visible still capture widget values; batched
  visibility minimizes rebuild count to at most two per catalog/refresh.
- Native manager shares `libnifeinstall.so` with the existing WebFrame manager;
  no ABI changes.

## Implementation status

Implemented on `feature/neat-install-manager` (native manager, Json helpers,
Neat host-command extensions, build script, tests, and docs). Existing
WebFrame `manager/`, `packaging/linux/build_manager.py`, and their tests are
untouched.

Verified on this host with `/tmp/opencode/nife-manager-build` configured as
`-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF`:

- `cmake --build /tmp/opencode/nife-manager-build --target nifec neatui
  nifeinstall nifeweb nifeweb-pack --parallel 4` passed.
- `python3 tests/neat_manager.py --nifec
  /tmp/opencode/nife-manager-build/nifec --build-dir
  /tmp/opencode/nife-manager-build --windows-native-dir
  /tmp/opencode/nife-manager-cross` passed: UI validation + native
  `neat_doc` layout/dark+light probe, Linux app build/staging/no-WebFrame checks,
  Windows app compile/stage, Linux core tests, Windows core tests under Wine,
  packaging appdir validation, helper fixture integration, GUI runtime skipped
  (no isolated Xvfb display).
- `python3 tests/neat.py --nifec /tmp/opencode/nife-manager-build/nifec
  --nifeweb-pack /tmp/opencode/nife-manager-build/nifeweb-pack` passed.
- `python3 tests/installation_manager_linux.py --lib
  /tmp/opencode/nife-manager-build/share/nife/native/linux-x64/libnifeinstall.so`
  passed.
- `python3 tests/libraries.py --nifec
  /tmp/opencode/nife-manager-build/nifec` passed (48 libraries/10 groups on
  Linux and Windows; includes new `formats.nife` Json helper cases).
- `python3 tests/library_driver.py --nifec
  /tmp/opencode/nife-manager-build/nifec --build-dir
  /tmp/opencode/nife-manager-build --cmake cmake` passed.
- `python3 packaging/linux/build_native_manager.py --build-dir
  /tmp/opencode/nife-manager-build --skip-build --output
  /tmp/opencode/native-manager-dist` produced the validated portable app
  directory (`AppRun`, UI assets/icon, executable with `$ORIGIN`, both
  helpers, no WebFrame artifacts).
- `python3 tests/neat_runtime.py ...` skipped with exit 77 (no `xvfb-run`).

An ad-hoc fake-Neat host probe (not committed) drove the compiled manager
binary against the real helper and local fixture server through initial load,
component checkbox toggles, install, Modify label, two-click uninstall
confirmation, and uninstall completion; it exited 0 and removed the installed
version. Visual GTK/Win32 interaction remains unverified on a real display.

Limitations: visual GUI runtime/polish unverified without Xvfb;
Windows native manager runtime requires a Windows `nifeinstall` helper; 8
release slots and 48 library slots; no in-app cancel; `nifeinstall` does not
synthesize installed-only releases when refresh omits them.
