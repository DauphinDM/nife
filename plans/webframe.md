# Nife.WebFrame (Tauri-style, low memory)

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
- Catalog metadata is validated exactly and the Windows installer library picker is capped at 8 groups × 6 modules; adding framework modules needs catalog/packaging/test updates.

## Incremental phase 1 slices

1. **Native WebFrame helper contract (Linux + Windows):** a small C/C++ helper with identical exported C symbol names on both platforms, scalar/u64/UTF-8/buffer-pointer ABI, owning GTK/WebKitGTK signals and WebView2 COM handlers. Linux helper links WebKitGTK 4.1; Windows helper needs WebView2 SDK headers/Loader DLL and runtime staging. This unlocks callbacks and `nife://` without changing Nife FFI first.
2. **Callback-free Linux slice:** build helper-backed basic window + WebView view + load HTML/URI + event pump + destroy, with a `--test` mode under Xvfb (skip 77 when unavailable) and PE/ELF import checks; keep Windows compile/export stub tests until WebView2 runtime exists.
3. **Asset pack + `nife://` serving:** deterministic read-only asset pack with index/manifest read via existing File APIs (or a later embedded resource blob), validated content types, CSP and navigation allowlist.
4. **Typed IPC envelope:** versioned request/response/event framing, request IDs, binary payloads, schema/capability checks; pure-Nife codec oracles on Linux + Wine before binding to WebKit message handlers.
5. **CLI and packaging:** `nife create`/manifest validation scaffold first; `dev`/`bundle`, icons, installers and runtime DLL/so discovery after helper and assets land. Keep Linux and Windows packaging/tests updated together.
6. **Callback/FFI follow-up (compiler):** if pure-Nife callbacks/indirect calls are needed beyond helper wrappers, add a tiny callback ABI and target-conditional extern/group support with Linux + Windows tests.
