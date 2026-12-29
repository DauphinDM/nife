# Neat native UI runtime (no WebFrame dependency)

Status: implementation plan on `feature/neat-native-ui`.

## Goal

Neat is Nife's optional XML/CSS UI library and must render with native controls
and layout, without depending on the Nife.WebFrame library or `.nwap` packs.
WebFrame stays a separate low-level library. The Arc `WebFrame App` preset is
removed, while optional `<webview>`/`<webframe>` markup elements remain
available as embeds inside Neat UIs.

## User-visible behavior

- `using Neat; Neat.Run("App", 1120, 720, "src/app.ui.xml", "src/app.ui.css")`
  parses the XML and CSS at runtime and shows a native window. No pack or
  generated runtime files are required.
- Linux uses GTK 3 native widgets; Windows uses Win32 native controls/GDI.
  Native containers implement the Neat row/col/panel/card/grid/scroll layout
  and the common CSS subset (theme variables, colors, borders, radii, padding,
  margins, gaps, flex, sizes, font sizes/weights, text alignment).
- Native widgets emit the existing JSON event bridge messages and accept
  `update`, `value`, `class`, `visible`, and `navigate` host messages.
- `<webview>`/`<webframe>` remains optional. On Linux the native helper embeds
  a WebKitGTK widget; on Windows it embeds a WebView2 controller. Core Neat
  layout/controls never use a web engine and `lib/Neat.nife` never imports
  `WebFrame`; `catalog.json` lists no `Neat` dependency.
- The WebFrame library and its ABI/tests remain intact; Neat-only hooks in
  WebFrame (`*.xml` sidecar lookup) are reverted.

## Architecture

### Nife runtime ABI

- `native/neat/neatui.h` / `neatui.map`: prefix `neatui_`, ABI version 1.
  - `neatui_abi_version`
  - `neatui_host_create(title, width, height, markup_path, css_path)`
  - `neatui_host_load` (compatibility no-op, returns 0)
  - `neatui_host_wait`, `neatui_poll_event`, `neatui_host_poll_message`,
    `neatui_host_send_buffer`, `neatui_last_error`, `neatui_metrics`,
    `neatui_host_destroy`
- Event frame/message limits/event kinds match the existing Neat/WebFrame
  bridge (16-byte header, 1024 bytes/event, 65536-byte messages, event kinds
  1..5), so `Neat.Event*` and polling code keep working.
- `lib/Neat.nife` declares `extern("libneatui.so", "neatui.dll")` directly,
  implements `Run` with its own wait/poll loop, keeps `Open`, `Load`, `Wait`,
  `Poll`, `PollMessage`, `SendBuffer`, `Send`, `LastError`, `Close`, event
  helpers. `RunPack`/`OpenPack` are removed; no pack API remains.

### Shared document engine (`native/neat/neat_doc.{h,cpp}`)

- XML parser for the existing Neat markup dialect, strict enough to reject
  malformed tags/attributes and return an error from host creation.
- CSS parser for rules/declarations, custom properties (`--name` + `var()`),
  theme variables, colors, shorthands, selector matching (tag/class/id,
  descendant, `*`, `:root`/`html`/`body` mapped to root), and the common
  subset used by Neat apps.
- Base styles for every Neat tag/theme and fixed-size/flex layout engine that
  computes absolute pixel rectangles for every node.
- JSON message helpers: event/ready/webview message formatting and flat
  host-command parsing.

### Backends

- `native/neat/neat_gtk.cpp`: GTK 3 widgets (`GtkWindow`, `GtkFixed`,
  `GtkEventBox`, `GtkLabel`, `GtkButton`, `GtkEntry`, `GtkTextView`,
  `GtkCheckButton`, `GtkComboBoxText`, `GtkScale`, `GtkProgressBar`,
  `GtkImage`, `GtkScrolledWindow`, plus optional `WebKitWebView` when built
  with WebKitGTK). Native CSS provider per widget applies computed colors,
  border, radius, font. Shared host ABI exported here.
- `native/neat/neat_win32.cpp`: Win32 window/message loop, native `BUTTON`,
  `EDIT`, `COMBOBOX`, trackbar/progress controls, GDI-drawn text/panels, and
  optional WebView2 child controller. Shared ABI exported here. Compiled with
  MinGW under Wine-compatible build; native Windows interactive execution
  remains unverified.
- `native/neat/neat_stub.cpp`: builds an unsupported stub when GTK 3 is
  unavailable so the rest of the toolchain still builds.

### Build/staging

- `cmake/Neat.cmake` builds `neatui` (Linux shared lib, Windows DLL/stub) and
  stages it beside `nifec` under `share/nife/native/<target>/`.
- Linux links GTK 3 and, when available, WebKitGTK 4.1 for optional embeds.
- Windows cross target reuses the existing pinned WebView2 SDK/loader staging;
  `nifec` stages `WebView2Loader.dll`/license beside `neatui.dll`.
- Install rules install the Neat helper in the compiler component.
- Root CMake build-tree staging and Windows cross-build copy `libneatui.so` /
  `neatui.dll`.

### Arc Nife (parallel package)

- Remove `WebFrame App` preset; keep `Neat UI App`, `Console`, `Data`, `Blank`.
- Neat UI preset becomes a native UI showcase without `<webframe>`.
- Editor Save writes only `src/app.ui.xml` + `src/app.ui.css` (plus
  `src/main.nife`/README on Create App); no `ui/` intermediates, no `.nwap`,
  no pack preparation hook.
- Keep optional `<webview>`/`<webframe>` palette items and editor preview.
- README/version bump (0.3.0); marketplace update after merge.

## Verification

- Build Nife: `cmake --build build --target nifec nifeweb nifeweb_windows neatui -j4`.
- `python3 tests/neat.py --nifec build/nifec` (compiler validation, native
  helper/public API compile, catalog independence checks).
- `python3 tests/neat_runtime.py --nifec build/nifec --build-dir build --allow-display`
  (real GTK native window, helper ABI, host update/value/class/visible/clipboard
  commands, optional embed load/navigate events).
- `python3 tests/libraries.py --nifec build/nifec --require-windows` and
  `python3 tests/library_driver.py --build-dir build` (staging/install layout).
- `python3 tests/webframe.py --mode pack,abi --require-windows` (WebFrame
  unaffected).
- Arc Nife: build check, targeted Neat/template/activation tests, full suite
  minus pre-existing parser failure.
- Visual check only if the caller confirms opening a native window on the live
  display; otherwise helper increments/host command round-trip and build/tests
  are the verification.

## Assumptions and risks

- Pure native means Neat's own layout and controls use GTK/Win32, not HTML or
  WebView. Optional `<webview>` embeds necessarily use the platform WebView,
  but only when that element appears and without any Nife.WebFrame import.
- Existing Neat apps that call `Neat.RunPack`/`OpenPack` or rely on `.nwap`
  asset packs are migrated to source paths by this unreleased change.
- CSS coverage is the practical subset used by Neat templates/tests (flex,
  spacing, colors, borders, fonts); unsupported browser-only properties are
  ignored rather than failing the app.
- Native Windows interactive rendering remains unverified here; Linux GTK is
  the runtime oracle.

## Verification results (2026-12-29)

- `cmake --build build --target nifec neatui nifeweb nifeweb_pack nifeweb_windows -j4`:
  built Linux `libneatui.so` (GTK 3 + optional WebKitGTK embeds), Windows
  `neatui.dll` (Win32/GDI + optional WebView2), `nifeweb` helpers, and staged
  all under `build/share/nife/native/<target>/`.
- `python3 tests/neat.py --nifec build/nifec`: preview compiler validation,
  native helper staging for Linux and Windows, catalog `Neat.requires == []`,
  and no `using WebFrame` / `nifeweb_` / pack APIs in `lib/Neat.nife` passed.
- `python3 tests/neat_runtime.py --nifec build/nifec --build-dir build --allow-display`:
  PASS under X11/XWayland: native GTK window from markup+CSS, ready/load
  events, host `update`/`value`/`class`/`visible`/`navigate` commands, and two
  embedded WebKitGTK loopback views loaded `/one`, `/two`, and navigated `/three`.
- `python3 tests/library_driver.py --nifec build/nifec --build-dir build`:
  installed `libneatui.so` layout and installed-compiler staging passed.
- `python3 tests/libraries.py --nifec build/nifec --require-windows`: 48
  libraries, 10 groups on Linux and Windows/Wine passed.
- `python3 tests/webframe.py --mode pack,abi --require-windows`: WebFrame pack,
  ABI, and Wine loader checks unchanged/passed.
- Windows cross helper loaded under Wine; `neatui_abi_version() == 1`,
  missing-markup error reporting, and a valid native `neatui_host_create`
  startup returned a live handle. Interactive Win32 layout/event behavior
  remains unverified under native Windows/Wine.
