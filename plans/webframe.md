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
