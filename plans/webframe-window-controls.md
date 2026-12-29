# WebFrame custom title bars and window controls (ABI v3)

## Scope

Extend Nife.WebFrame so WebFrame apps can draw a custom/frameless title bar and
drive OS window controls on Linux (GTK 3/WebKitGTK 4.1) and Windows
(Win32/WebView2), while preserving all ABI v1/v2 entry points and semantics.

## Assumptions

- `Close(host)` remains destroy. `RequestClose(host)` hides the window and
  queues `CLOSE_REQUESTED` without destroying the handle and is idempotent; the
  handle stays valid for polling and must be released with `Close`.
- Closed or shut-down windows reject further title/decorations/control calls
  with `-1`; invalid handles, `decorations` outside `{0,1}`, null/invalid/over-
  long titles, and resize edges outside `0..7` return `-1`.
- The JS `close` action uses the native close path (`hide` +
  `CLOSE_REQUESTED`) rather than JS `window.close()`. JS `maximize` uses native
  maximize semantics, `toggleMaximize` toggles, and `restore` deiconifies and
  unmaximizes (Windows `SW_RESTORE`).
- `window.nife.window` methods post reserved internal messages prefixed
  `__nife_window:` through the existing page-to-helper channel. Both native
  handlers intercept that exact prefix before the host message queue; unknown
  actions and invalid resize edges are ignored and never become host messages.
  JS `resize` validates integer edges `0..7` before posting.
- Linux drag/resize use button 1, current event time, and root pointer position
  from `gdk_device_get_position`; drag/resize deiconify first. `SetDecorations`
  calls `gtk_window_set_decorated`.
- Windows frameless mode keeps the resizable frame (`WS_THICKFRAME` plus
  minimize/maximize styles), removes `WS_CAPTION`, handles `WM_NCCALCSIZE` to
  fill the client area, and refreshes WebView2 bounds after decoration changes.
  Move uses `ReleaseCapture` + `SendMessageW(WM_NCLBUTTONDOWN, HTCAPTION, 0)`;
  resize uses the matching `HTLEFT`/`HTRIGHT`/... hit code. The window class
  name `Nife.WebFrame.2` stays unchanged for manager compatibility.
- No new dependencies, bundled browser, or public protocol beyond the existing
  helper C ABI and injected page bridge.

## Implementation

1. Header/ABI: bump `NIFEWEB_ABI_VERSION` to `3`, document and declare the
   seven `nifeweb_window_*` exports; update the explicit Linux version-script
   symbol list; return `3` from `nifeweb_abi_version` and metrics.
2. Linux helper: validate handles/args, implement GTK title/decorations,
   iconify, maximize/unmaximize toggle, drag/resize with root pointer, close
   request helper, reserved-prefix JS message interception, and inject
   `window.nife.window`. Extend the Windows unsupported stub with the same
   exported symbols and validation.
3. Windows helper: UTF-8 title conversion/validation with `SetWindowTextW`,
   decoration style toggle with `WM_NCCALCSIZE` and WebView2 `resize`,
   `ShowWindow` controls, native drag/resize hit tests, `Host::close` request
   path, reserved-prefix interception in `WebMessageReceived`, and
   `window.nife.window` injection.
4. Nife wrapper: declare and expose `SetDecorations(host, bool)`,
   `SetTitle(host, str)`, `Minimize(host)`, `ToggleMaximize(host)`,
   `BeginMove(host)`, `RequestClose(host)`, and `BeginResize(host, edge)`;
   require ABI 3 in `Open`.
5. Tests: update export/ABI assertions to 3 and 17 exports; add ctypes and
   Win32 loader invalid-handle/arg checks; add Nife wrapper probes compiled for
   Linux and Windows/Wine; verify reserved `__nife_window:` messages never
   reach the host queue; add isolated-Xvfb window probe covering
   title/decorations, controls, request-close, and JS close; update native
   Windows WebView2 smoke to assert ABI 3, window bridge methods, reserved
   prefix interception, and `SetTitle`.
6. Docs: update `native/webframe/README.md`, `lib/README.md`, `tests/README.md`,
   `CHANGELOG.md`, `plans/webframe.md`, `plans/webframe-completion.md`,
   `plans/README.md`, and the root README.

## Verification record

Build directory: `/tmp/opencode/nife-wf-build` (isolated, Release, Ninja,
`-DNIFE_WEBVIEW2_NUPKG=/home/snobbledev/src/nife/build/webview2-cross/webview2-1.0.2903.40.zip`).

Commands and results:

- `cmake -S . -B /tmp/opencode/nife-wf-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DNIFE_WEBVIEW2_NUPKG=...` -> configured.
- `cmake --build /tmp/opencode/nife-wf-build --target nifec nifeweb nifeweb-pack nifeweb_windows` -> success, no warnings.
- `python3 tests/webframe.py --nifec /tmp/opencode/nife-wf-build/nifec --nifeweb-pack /tmp/opencode/nife-wf-build/nifeweb-pack --build-dir /tmp/opencode/nife-wf-build --mode pack,abi --require-windows` -> PASS: 17 exports ELF/PE, ctypes invalid handle/args, Nife wrapper probes Linux/Wine, Win32 loader 17 exports, clean scaffold exit 4.
- `python3 tests/libraries.py --nifec /tmp/opencode/nife-wf-build/nifec --require-windows` -> pass on Linux and Windows/Wine (48 libraries, 10 groups).
- `python3 tests/webframe_bundle.py --build-dir /tmp/opencode/nife-wf-build` -> pass.
- `python3 tests/webframe_bridge.py /tmp/opencode/nife-wf-build/nifec` -> pass.

Unverified here:

- `tests/webframe.py --mode runtime` (including the new window-control probe)
  was not executed because `Xvfb`/`xauth` isolation tools are not installed in
  this environment; the code path is covered by the existing CTest/private-Xvfb
  pattern and skips with code 77 when prerequisites are missing.
- Native Windows interactive WebView2 behavior (frameless visual rendering,
  live drag loops, maximize/taskbar behavior) was not run on a Windows desktop;
  MinGW cross-build, PE exports, Wine loader/wrapper probes, and source checks
  passed only.
