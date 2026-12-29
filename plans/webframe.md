# Nife.WebFrame (Tauri-style, low memory)

## ABI v3 window controls (2026-12-29)

ABI v3 bumps `NIFEWEB_ABI_VERSION` to `3` and adds seven C ABI exports without changing v1/v2 semantics: `nifeweb_window_set_decorations`, `nifeweb_window_set_title`, `nifeweb_window_minimize`, `nifeweb_window_toggle_maximize`, `nifeweb_window_begin_move`, `nifeweb_window_request_close`, and `nifeweb_window_begin_resize`. `lib/WebFrame.nife` exposes matching wrappers (`SetDecorations`, `SetTitle`, `Minimize`, `ToggleMaximize`, `BeginMove`, `RequestClose`, `BeginResize`), requires ABI 3 in `Open`, and keeps `Close` as destroy. Invalid handles/arguments and closed windows return `-1`; `RequestClose` hides the window and queues `CLOSE_REQUESTED` without destroying the host handle and is idempotent.

Both helpers inject `window.nife.window` with `minimize()`, `maximize()`, `toggleMaximize()`, `restore()`, `close()`, `drag()`, and `resize(edge)`. The JS methods post reserved `__nife_window:<action>` messages through the existing page-to-helper channel; both native handlers intercept that prefix before the host message queue, drop unknown actions/invalid edges, and never surface them in `nifeweb_host_poll_message`. `close()` uses the native close path.

Linux uses GTK 3 `gtk_window_set_decorated`, `gtk_window_set_title`, `gtk_window_iconify`, `gtk_window_maximize`/`unmaximize`, and `gtk_window_begin_move_drag`/`gtk_window_begin_resize_drag` with button 1, current event time, and `gdk_device_get_position` root coordinates; drag/resize deiconify first. Windows uses `SetWindowTextW`, `ShowWindow`, `IsZoomed`, and `ReleaseCapture` + `WM_NCLBUTTONDOWN` (`HTCAPTION` or resize `HT*` hit codes); frameless mode removes the caption while keeping `WS_THICKFRAME`/minimize/maximize styles, handles `WM_NCCALCSIZE` so the client area fills the window, and refreshes WebView2 bounds after decoration changes. The existing window class name (`Nife.WebFrame.2`) is retained for manager WebView2 compatibility.

Verification: built `nifec nifeweb nifeweb-pack nifeweb_windows` in `/tmp/opencode/nife-wf-build` with the pinned WebView2 NuGet; `tests/webframe.py --mode pack,abi --require-windows` passes (17-export ELF/PE checks, ctypes invalid-handle/arg checks, Win32 loader under Wine, Nife wrapper probes on Linux and Wine), `tests/libraries.py --require-windows` passes both targets, and the bundle/bridge suites pass. Isolated-Xvfb runtime/window-probe coverage was added under the existing `--mode runtime` pattern but not executed in this environment because `Xvfb`/`xauth` isolation tools were unavailable; native Windows WebView2 interactive window behavior remains unverified. See [webframe-window-controls.md](webframe-window-controls.md).

## ABI v2 and phase 2 completion (2026-12-22)

Linux (`linux/nifeweb_linux.cpp`) and native Windows (`windows/nifeweb_windows.cpp` + `windows/webview2_com.h`) both implement the ten ABI v2 exports. Both restrict requests to canonical `nife://app/` pack entries, apply the fixed CSP, deny remote navigation/popups/permissions/downloads, and support bounded 65,536-byte UTF-8 messages in both directions.

- **Windows backend:** Windows requires the installed Microsoft Edge WebView2 Evergreen runtime, not a bundled browser. The build fetches Microsoft.Web.WebView2 1.0.2903.40 with SHA-256 verification (or accepts `-DNIFE_WEBVIEW2_NUPKG=...`), builds a MinGW COM helper, and stages `WebView2Loader.dll`, `WebView2-LICENSE.txt`, and `nifeweb.dll` beside generated executables and in packages. `nifec` stages those sidecars with the helper.
- **Typed bridge:** `tools/webframe_bridge/generate.py` reads a trusted schema and emits JS client plus Nife host dispatchers for `bool`, `i32`, and binary `bytes` commands/events. Capability grants are explicit at generation time; ungranted handlers are absent, malformed or oversized input is dropped, request IDs correlate replies, and the 65,536-byte ABI message limit bounds frames.
- **Portable packaging:** `packaging/webframe/build_bundle.py` stages a host executable, `app.nwap`, target runtime helper and, on Windows, loader/license in a relocatable app directory with a launcher; `--helper` adds required native dependencies. Linux bundle checks and Windows layout checks pass.
- **Measurements:** five-launch Linux Xvfb medians in `benchmarks/webframe/README.md`: WebFrame 287.92 ms startup / 470736 KiB tree RSS / 5192 B EXE / 67.0 µs echo; Tauri 383.27 ms / 615180 KiB / 4068120 B / 184.0 µs; Electron 444.42 ms / 677148 KiB / 248736776 B / 93.4 µs.
- **Verification:** full default Linux Release CTest passes 31/31 (1336.25 s, Wine + isolated Xvfb), including `error_try_unit`, `webframe_pack`, `webframe_abi`, `webframe_bridge`, `webframe_bundle`, and `webframe`. Native Windows workflow `webframe-windows.yml` run `50967441240` passed all jobs: `webview2` (`tests/webframe_windows.py` against real WebView2 for pack load, CSP/navigation, and message round trip) and `manager-build` + `manager` (`tests/manager_webview2.py` against the shared manager host/UI and worker). A fresh isolated-Xvfb click-through of `NifeManager-WF.AppImage` installed fixture release `0.8.1` through the shared UI.

## Phase 1 record (historical)

Phase 1 implementation landed on branch `webframe-wp6` (WP1-WP6): native helper ABI v1, Linux WebKitGTK 4.1 + GTK 3 backend, Windows identical-symbol unsupported stub (since replaced by the WebView2 backend above), deterministic NWPK v1 pack codec and `nifeweb-pack`, `WebFrame` wrapper/catalog entry, `nifec` helper staging with `DT_RUNPATH=$ORIGIN`, CTest coverage, release packaging/CI, and documentation. Phase 1 review follow-ups landed config-relative build staging, Linux-only test registration, isolated runtime security regression probes, and `WebFrame.Run` loading the default `index.html` (custom entries use `Open`/`Load`). `VERSION` remains `0.8.1`; no release or tag was cut. See [the phase 1 plan](webframe-phase1.md) for the original contract and work-package split.

- **Linux:** real `share/nife/native/linux-x64/libnifeweb.so` linked against system WebKitGTK 4.1/GTK 3; `tests/webframe.py --mode runtime` passes on an isolated private Xvfb display (scaffold `--test` exits `0` on `LOAD_FINISHED`, manifest/traversal/absolute paths rejected, metrics `asset_copies=0`, no listening TCP socket in the helper process tree, and the Content-Type regression probe confirms CSS/JS apply).
- **Windows (phase 1 stub, ABI v2):** identical ten-symbol `share/nife/native/windows-x64/nifeweb.dll` loads and returns unsupported results under Wine; there is no WebView2 SDK/runtime or `WebView2Loader.dll`, and native Windows WebView execution is unverified and not claimed.
- **Packaging and CI:** the Linux builder builds `nifec`, `nifeweb`, and `nifeweb-pack`, configures `-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON`, rejects a stub helper, and the Debian/RPM/Arch/Nix recipes declare system WebKitGTK 4.1/GTK 3 runtime dependencies. The latest Windows installer/portable `compiler` component includes `bin/nifeweb-pack.exe` and `share/nife/native/windows-x64/nifeweb.dll`; the Windows picker renders catalog groups dynamically with no fixed 8×6 cap (issue #18), while legacy releases and their catalogs are preserved. `.github/workflows/release.yml` installs WebKitGTK/GTK 3/Xvfb tooling and runs the WebFrame checks.
- **Measured baseline:** [`webframe-baseline.json`](webframe-baseline.json) records `python3 tests/webframe.py --nifec build/nifec --nifeweb-pack build/nifeweb-pack --build-dir build --bench` on Linux 7.2.15 x86-64 (WebKitGTK 2.54.1, GTK 3.24.52, Wine 11.20, isolated Xvfb): host EXE 9,280 B, hello EXE 488 B, Linux helper 155,816 B, Windows stub 14,336 B, pack 1,994 B (3 entries); 11-run startup median 334.472 ms (min 327.816, max 341.932); helper metrics `asset_requests=3`, `asset_bytes=1856`, `asset_copies=0`, `events_dropped=0`. Tauri/Electron/Rust/C# baselines are "not measured here"; host/helper process-tree memory is not measured by the current harness. [`examples/webframe/tauri-vanilla`](../examples/webframe/tauri-vanilla/README.md) ports the Tauri vanilla template with local JavaScript only because phase 1 has no JS↔Nife IPC.
- **Remaining phase 2-4 gaps:** typed JS↔Nife command/event APIs and capability permissions (the ABI now transports bounded UTF-8 messages, with typed bridge generation in phase 2), binary payloads and streaming, embedded/compressed packs and dev hot reload, multi-window/tray/dialogs/menus (single-window custom title bars and window controls landed in ABI v3), native Windows interactive validation for all window operations, paired same-host Tauri/Rust/C#/Electron baselines, host/helper memory measurement, and app-specific bundling/icons/updater support.

## Goal

Let Nife build small, fast, memory-friendly desktop apps with a web UI without bundling Chromium or Node, using the OS-native WebView plus a tiny compiled Nife host process. Nife.WebFrame is the app framework/runtime name; it connects native Nife backend code with OS-WebView UI.

## Architecture

- **Host binary:** AOT-compiled Nife executable (~small static/dynamic binary), no JS runtime/GC/Node, owns app lifecycle, native commands, filesystem/network access, background work, and window management.
- **Webview backend:** OS-provided WebView:
  - Linux: WebKitGTK (`libwebkit2gtk-4.1` / compatible) via `extern` C ABI wrapper.
  - Windows: WebView2 (`WebView2Loader.dll` / SDK COM ABI) via `extern` wrapper.
  - Fallback: SDL2/OpenGL native UI (`Window`/`OpenGL`/`Vulkan` libraries) for tiny apps with no web layer.
- **No bundled browser engine:** single shared OS webview install; no per-app Chromium/Node binary; optional pure-native backend for apps that need even lower memory.
- **Frontend assets:** HTML/CSS/JS compiled/minified and embedded into the executable or a read-only resource pack; served via custom `nife://` scheme, not a public HTTP port. CSP and asset origin locked down.
- **IPC:** typed command/event bridge between JS and Nife:
  - request/response IDs, JSON or compact binary payloads, async events/streams.
  - serialization generated from a schema; no reflection-heavy runtime.
  - capability allowlists: filesystem scopes, shell/process, clipboard, notifications, network origins, tray/dialogs; denied by default.
  - direct shared buffers for large payloads where platform allows; avoid base64 copies for binary data.
- **Memory/performance goals:**
  - host process overhead target: a few MB above the OS WebView;
  - lazy-create/destroy windows and webviews; release native resources on close;
  - no background polling loops; event-driven wakeup;
  - fast cold start and minimal IPC copies; benchmark against Tauri/Electron baselines on Linux and Windows;
  - single-instance and optional shared webview process behavior.
- **CLI/build:** `nifec` companion `nife create app`, `nife dev` (hot reload frontend + rebuild backend), `nife bundle` for AppImage/deb/rpm/Windows installer/portable ZIP with icons, manifest, capabilities and signing hooks.
- **Security:** explicit commands, per-window capabilities, CSP, navigation allowlist, no remote content by default, safe path resolution, updater signing later.
- **Testing:** WebView smoke tests in headless/Xvfb environments when available; fallback compile/tests for both Linux and Windows; IPC schema serialization oracles; memory/startup benchmarks.

## Phases

1. Manifest/app scaffold, asset embedding, Linux WebKitGTK + Windows WebView2 C ABI wrappers, basic window + `nife://` asset loading.
2. IPC commands/events, capability permissions, binary payloads, native dialogs/menus/tray, dev reload.
3. Bundling/packaging/installers/icons/updater hooks, multi-window/lifecycle, security audit, memory/performance benchmarks vs Tauri/Electron.
4. Native Nife UI widgets alternative on SDL2/OpenGL/Vulkan for ultra-light apps; shared backend with web UI mode.

## Rules

- Keep host tiny and deterministic; no GC, no bundled Chromium/Node, no default localhost server.
- Same app code can target Linux and Windows; native-only fallback remains available.
- Measure memory, startup, binary size and IPC throughput in every release touching Nife.WebFrame.

## Feasibility findings (2026-12-20)

- Linux host has WebKitGTK 4.1 (`pkg-config webkit2gtk-4.1` 2.54.1) and GTK3; WebKitGTK 4.0/GTK4 are absent.
- Windows has MinGW-w64, Wine 11.20 and .NET 10, but no WebView2 headers, `WebView2Loader.dll` or WebView2 runtime. WebView2 also requires COM vtables, completion handlers and UTF-16 APIs that the current scalar/u64/UTF-8 extern subset cannot express directly.
- Nife externs always name both Linux and Windows libraries for the same symbol; there is no target-conditional compilation. WebKitGTK and WebView2 symbol sets differ, so a single pure-Nife wrapper cannot implement both without an identical-symbol native helper or target-conditional FFI.
- Current FFI lacks function pointers/callbacks, variadics, aggregate C ABI, string/buffer exports, and indirect calls. A pure-Nife wrapper can only handle callback-free calls (`load_uri`/`load_html`, GTK main iteration) until a helper or callback ABI exists. `nife://` scheme handlers, JS result callbacks, IPC handlers and navigation policies all need callbacks.
- There is no embedded resource/rodata mechanism (`MachineModule` has text plus zero-init data), no `nife` CLI companion, no RPATH emission and no generic Windows runtime DLL staging. Files are read whole-buffer via built-ins without size query/seek.
- Catalog metadata is validated exactly and the Windows installer library picker renders groups and module rows from the catalog without a fixed cap (issue #18); adding framework modules still needs catalog/packaging/test updates.

## Incremental phase 1 slices

1. **Native WebFrame helper contract (Linux + Windows):** a small C/C++ helper with identical exported C symbol names on both platforms, scalar/u64/UTF-8/buffer-pointer ABI, owning GTK/WebKitGTK signals and WebView2 COM handlers. Linux helper links WebKitGTK 4.1; Windows helper needs WebView2 SDK headers/Loader DLL and runtime staging. This unlocks callbacks and `nife://` without changing Nife FFI first.
2. **Callback-free Linux slice:** build helper-backed basic window + WebView view + load HTML/URI + event pump + destroy, with a `--test` mode under Xvfb (skip 77 when unavailable) and PE/ELF import checks; keep Windows compile/export stub tests until WebView2 runtime exists.
3. **Asset pack + `nife://` serving:** deterministic read-only asset pack with index/manifest read via existing File APIs (or a later embedded resource blob), validated content types, CSP and navigation allowlist.
4. **Typed IPC envelope:** versioned request/response/event framing, request IDs, binary payloads, schema/capability checks; pure-Nife codec oracles on Linux + Wine before binding to WebKit message handlers.
5. **CLI and packaging:** `nife create`/manifest validation scaffold first; `dev`/`bundle`, icons, installers and runtime DLL/so discovery after helper and assets land. Keep Linux and Windows packaging/tests updated together.
6. **Callback/FFI follow-up (compiler):** if pure-Nife callbacks/indirect calls are needed beyond helper wrappers, add a tiny callback ABI and target-conditional extern/group support with Linux + Windows tests.
