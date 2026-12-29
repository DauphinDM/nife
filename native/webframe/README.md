# Nife.WebFrame native helper (ABI v3)

Internal notes for the frozen C ABI (`nifeweb.h`), Linux WebKitGTK 4.1 + GTK 3
backend (`linux/nifeweb_linux.cpp`), Windows WebView2 backend
(`windows/nifeweb_windows.cpp`, `windows/webview2_com.h`), shared NWPK v1 pack
codec (`nifeweb_pack.{h,cpp}`), and `cmake/WebFrame.cmake`.

## Native helper C ABI (version 3)

`nifeweb.h` is the frozen contract. Only scalar integers, UTF-8 NUL-terminated
input strings, and caller-owned byte buffers cross the boundary. No callbacks,
struct-by-value, helper-owned pointers, or returned allocated memory exist.
All exports catch C++ exceptions and return error codes; handle values are
validated against a live-handle registry before use.

ABI v3 keeps all v1/v2 entry points and semantics and adds seven window-control
exports (`nifeweb_window_*`), each returning `0` on success and `-1` for
invalid handles, arguments, or closed/unavailable windows:

| Export | Behavior |
| --- | --- |
| `nifeweb_window_set_decorations(host, decorations)` | `1` selects system title bar/borders, `0` frameless/custom title bar; other values return `-1`. |
| `nifeweb_window_set_title(host, title)` | Sets the native window title from UTF-8 up to 4096 bytes; null, invalid UTF-8, or oversized titles return `-1`. |
| `nifeweb_window_minimize(host)` | Minimizes/iconifies the window. |
| `nifeweb_window_toggle_maximize(host)` | Toggles between maximized and restored. |
| `nifeweb_window_begin_move(host)` | Starts a native move drag (for custom title bars). |
| `nifeweb_window_request_close(host)` | Hides the window and queues `CLOSE_REQUESTED` through the close path without destroying the host handle; repeated calls are idempotent. |
| `nifeweb_window_begin_resize(host, edge)` | Starts a native resize drag; edges are `0` left, `1` right, `2` top, `3` bottom, `4` top-left, `5` top-right, `6` bottom-left, `7` bottom-right; other values return `-1`. |

The injected JS bridge exposes `window.nife.window` with `minimize()`,
`maximize()`, `toggleMaximize()`, `restore()`, `close()`, `drag()`, and
`resize(edge)`. Methods post internal messages with the reserved
`__nife_window:<action>` prefix through the existing page-to-helper channel.
Both native message handlers intercept that exact prefix before enqueueing to
the host message queue; unknown actions and invalid resize edges are dropped
and never appear in `nifeweb_host_poll_message`. `close()` requests native
close (hiding plus `CLOSE_REQUESTED`) instead of relying on JS `window.close()`.

Error codes (`i32`):

| Value | Macro | Meaning |
| --- | --- | --- |
| `0` | `NIFEWEB_OK` | success / no event / timeout |
| `-1` | `NIFEWEB_ERROR_INVALID_ARGUMENT` | invalid argument or handle |
| `-2` | `NIFEWEB_ERROR_UNSUPPORTED` | unsupported (stub/unavailable SDK) |
| `-3` | `NIFEWEB_ERROR_PACK` | pack/I/O/format error (missing asset) |
| `-4` | `NIFEWEB_ERROR_POLICY` | policy/security rejection |
| `-5` | `NIFEWEB_ERROR_BUFFER_TOO_SMALL` | caller buffer too small/overflow |
| `-6` | `NIFEWEB_ERROR_INTERNAL` | internal/display/load failure |

Buffer helpers (`last_error`, `metrics`, `poll_event`):

- `out == nullptr` or `capacity < 0` returns `-1`.
- Text helpers return `-5` when `capacity == 0` or the NUL-terminated text does
  not fit; when `capacity > 0` the buffer is always NUL-terminated (`out[0] =
  0` on failure, no partial string).
- `poll_event` returns bytes written (`> 0`), `0` when empty, `-5` when
  `capacity` cannot hold the oldest frame (the frame is left queued).
- `nifeweb_last_error(0, ...)` returns the thread-local startup error set by
  `nifeweb_host_create`. Passing a nonzero invalid handle returns `-1`.
- Calls on one host must come from the thread that created it (GTK/WebKit
  main-thread affinity). The helper creates no threads of its own.

### Event frames (little-endian, max 1024 bytes)

Header (16 bytes): `u32 total_size` (includes header, `16..1024`), `u16 kind`,
`u16 flags=0`, `u64 request_id=0` (reserved for phase 2 IPC). Payload follows.

| Kind | Value | Payload |
| --- | --- | --- |
| `LOAD_STARTED` | `1` | UTF-8 asset path bytes (no NUL) |
| `LOAD_FINISHED` | `2` | UTF-8 asset path bytes (no NUL) |
| `LOAD_FAILED` | `3` | little-endian `i32` error code + UTF-8 message |
| `CLOSE_REQUESTED` | `4` | empty (window close, `nifeweb_window_request_close`, or JS `window.nife.window.close()`) |
| `HOST_ERROR` | `5` | UTF-8 message (e.g. web process crash) |

`host_load` validates the canonical relative path against the pack, then asks
WebKit to load `nife://app/<path>`. `LOAD_STARTED` is queued from WebKit's
`load-changed` STARTED event and `LOAD_FINISHED`/`LOAD_FAILED` from the
terminal events. `host_wait` is a manual GLib main-context iteration
(`prepare`/`query`/`g_poll`/`check`/`dispatch`) and has no sleep loop. Queue
bounds: 64 events and 64 KiB total; on overflow the newest event is dropped
and `events_dropped` increments.

### Metrics JSON

`nifeweb_metrics` writes a compact deterministic-key-order object:

```json
{"abi_version":3,"asset_requests":0,"asset_bytes":0,"asset_rejects":0,
 "asset_copies":0,"events_queued":0,"events_dropped":0,"pack_entries":0,
 "pack_bytes":0,"pack_open_ns":0,"load_start_ns":0,"load_finish_ns":0}
```

(actual output is one line, no spaces). Definitions:

- `asset_requests`: total `nife://` scheme callback invocations (served +
  rejected).
- `asset_bytes`: bytes served successfully from mapped pack storage.
- `asset_rejects`: rejected scheme requests (bad method/body/URI, missing
  entry, unavailable host); subset of `asset_requests`.
- `asset_copies`: per-asset payload heap copies (always `0` for mapped serve).
- `events_queued` / `events_dropped`: accepted / dropped event frames.
- `pack_entries` / `pack_bytes`: validated pack directory count and file size.
- `pack_open_ns`: duration of pack open/validate/map in nanoseconds.
- `load_start_ns` / `load_finish_ns`: monotonic nanoseconds since host
  creation for the most recent load (0 before any load; finish 0 while active).

## Linux backend behavior

- Private ephemeral WebKit context, `nife` registered as secure + local
  before view creation; GTK 3 `GtkWindow` + `WebKitWebView`.
- Scheme handler accepts only bodyless `GET nife://app/<path>`; rejects other
  methods (405), bodies (400), non-canonical/ambiguous URIs (403), and
  missing entries (404). Strict parser requires exact lowercase scheme/host,
  no credentials/port/query/fragment/backslash/control/non-ASCII, splits raw
  path segments, percent-decodes each segment exactly once, rejects
  empty/`.`/`..` segments and encoded slashes, and matches only canonical pack
  entries (never `webframe.json`).
- Successful responses stream the read-only mapped bytes through
  `GMemoryInputStream` without copying (`asset_copies=0`); the mapping
  lifetime is held by a `g_object_set_data_full` reference until WebKit
  releases the stream. Headers on every response: exact fixed CSP
  (`default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'
  data:; connect-src 'none'; object-src 'none'; frame-src 'none'; base-uri
  'none'; form-action 'none'`), `X-Content-Type-Options: nosniff`,
  `Cache-Control: no-store`, and `Content-Length`; `Content-Type` comes from
  the pack MIME id.
- Navigation policy allows only `nife://app/` canonical entries present in
  the pack; new-window actions and the `create` signal are denied; response
  policy allows only pack entries and `data:`; permission requests are
  denied. Window `delete-event` and WebView `close` queue `CLOSE_REQUESTED`.
  Packs containing `neat-frames.json` opt into `frame-src 'self' https: http:`
  and remote http(s)
  subframe navigation/responses while main-frame remote responses remain
  denied; all other packs keep the `frame-src 'none'` policy.
- Pack open uses `open(O_RDONLY|O_CLOEXEC|O_NOFOLLOW)`, rejects symlinks,
  non-regular files, and files over 64 MiB, checks `fstat` identity/size,
  maps `PROT_READ|MAP_PRIVATE`, and validates with `parsePack`.
- Window controls use `gtk_window_set_decorated`, `gtk_window_set_title`,
  `gtk_window_iconify`, `gtk_window_maximize`/`gtk_window_unmaximize`, and
  `gtk_window_begin_move_drag`/`gtk_window_begin_resize_drag` with button 1,
  the current event time, and the root pointer position from
  `gdk_device_get_position`. Drag/resize deiconify first; JS `restore()`
  deiconifies and unmaximizes. Request close hides the GTK window and queues
  `CLOSE_REQUESTED` without destroying the handle.
- `host_destroy` destroys the window/view, drains the context, releases the
  WebKit context, clears the queue, releases the mapping, and unregisters the
  handle; repeated calls are ignored.

## Deterministic pack codec (NWPK v1)

`nifeweb_pack.h`/`.cpp` are portable C++20 with no GTK/WebKit dependency.

- Header 32 bytes: `NWPK` magic, `u16 version=1`, `u16 flags=0`,
  `u32 entry_count` (1..4096), `u32 entry_index`, `u64 file_size`,
  `u32 payload_offset` (16-byte aligned), `u32 reserved=0`.
- Directory from byte 32: strictly sorted, unique canonical paths; each
  record is 20 fixed bytes (`u16 path_len`, `u8 mime_id`, `u8 flags=0`,
  `u32 data_offset`, `u32 data_size`, `u32 crc32`, `u32 reserved=0`) plus
  path bytes. Payload starts at `align16(directory end)`, entries are stored
  contiguously in directory order, each 16-byte aligned with zero padding,
  no compression, no trailing bytes after the last entry.
- Caps exposed as constants: `kPackMaxEntries=4096`,
  `kPackMaxFileSize=64 MiB`, `kPackMaxPathBytes=512`,
  `kManifestMaxBytes=4096`, `kPackAlignment=16`.
- MIME ids (`nifeweb::MimeId`): `0` invalid, `1` `.html` →
  `text/html; charset=utf-8`, `2` `.css` → `text/css; charset=utf-8`,
  `3` `.js` → `text/javascript; charset=utf-8`, `4` `.json` →
  `application/json; charset=utf-8`, `5` `.svg` → `image/svg+xml`, `6`
  `.png` → `image/png`, `7` `.jpg`/`.jpeg` → `image/jpeg`.
- Path bytes are ASCII `[A-Za-z0-9._/-]`, no leading/trailing `/`, no
  empty/`.`/`..` segments, no backslash/colon/NUL/percent, length 1..512,
  and `webframe.json` is rejected as an asset entry.
- Text assets must be strict UTF-8 with no NUL; PNG/JPEG must carry their
  signatures. CRC32 is IEEE (zlib polynomial) and verified by default.

Reader API: `parsePack(span, options)` → `PackView` (entries, binary-search
`find`, `entryBytes`, `verifyEntryCrc`); `readPackFileBytes(path)` rejects
symlinks/non-regular/oversized files for tooling. Writer API for WP4:
`buildPack(entries, initialEntryPath)` / `buildPackByIndex(entries, index)`
takes `PackDataEntry{path, span data}`, derives MIME/CRC, validates content
and caps, sorts deterministically, and returns the exact NWPK bytes. The
caller writes them atomically.

## CMake fragment (wired by WP5)

`include(cmake/WebFrame.cmake)` defines:

- `nifeweb` (`SHARED`, output `libnifeweb.so` on Linux or `nifeweb.dll` on
  Windows with hidden visibility and explicit exports). Linux links
  `PkgConfig::NIFEWEB_WEBKITGTK`. Windows includes `windows/backend.cmake`:
  `nife_webview2(nifeweb)` fetches Microsoft.Web.WebView2 **1.0.2903.40** (or
  uses `-DNIFE_WEBVIEW2_NUPKG=/path/package.nupkg`), verifies SHA-256
  `ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74`,
  exposes the generated header, and stages `WebView2Loader.dll` plus
  `WebView2-LICENSE.txt` beside the helper. The runtime itself is the
  machine's installed WebView2 Evergreen runtime, not bundled.
- Cross-compiling from Linux uses `-DNIFE_WEBFRAME_WINDOWS=required` (or
  `auto` when MinGW is present) to configure and build the nested Windows
  target and stage `nifeweb.dll`, loader, and license under
  `<build>/share/nife/native/windows-x64/`.
- Build-tree staging: `<build>/share/nife/native/linux-x64/libnifeweb.so` or
  `<build>/share/nife/native/windows-x64/{nifeweb.dll,WebView2Loader.dll,WebView2-LICENSE.txt}`.
- `nifec` stages imported helpers and their sidecars next to generated
  executables; `packaging/webframe/build_bundle.py` builds portable app
  directories and requires the correct loader/license set for Windows.
- Windows calls are thread-affine and use an `nife://app/` custom scheme with
  the same fixed CSP, canonical path checks, denied navigation/popups, and
  bounded UTF-8 bridge as Linux. Packs containing `neat-frames.json` opt into
  `frame-src 'self' https: http:` and remote http(s)/data subframe requests in
  the WebView2 helper while top-level navigation stays restricted to pack
  entries. Window controls use `SetWindowTextW`, `ShowWindow` (`SW_MINIMIZE`,
  `SW_MAXIMIZE`/`SW_RESTORE`, toggle via `IsZoomed`), `ReleaseCapture` plus
  `SendMessageW(..., WM_NCLBUTTONDOWN, HTCAPTION, 0)` for move, and
  `WM_NCLBUTTONDOWN` with `HTLEFT`/`HTRIGHT`/`HTTOP`/`HTBOTTOM` and corner hit
  codes for resize. Frameless mode keeps `WS_THICKFRAME`/`WS_MINIMIZEBOX`/
  `WS_MAXIMIZEBOX`, removes `WS_CAPTION`, handles `WM_NCCALCSIZE` to make the
  client area fill the window, and re-applies WebView2 bounds after decoration
  changes; `request_close` uses the existing `Host::close()` hide+event path.
  Native Windows WebView2 smoke tests run in
  `.github/workflows/webframe-windows.yml`; the Linux/Wine fixtures still cover
  pack, ABI, and isolated runtime checks.
- Variables exposed to root CMake: `NIFE_WEBFRAME_SOURCE_DIR`,
  `NIFE_WEBFRAME_USE_WEBKITGTK`, `NIFE_WEBFRAME_TARGET`,
  `NIFE_WEBFRAME_STAGE_DIR`, `NIFE_WEBFRAME_STAGED_HELPER`.

Install rules (WP5): install `nifeweb` to
`share/nife/native/${NIFE_WEBFRAME_TARGET}` in component `compiler`; install
contents of `NIFE_WEBFRAME_STAGE_DIR` (or `nifeweb` output) accordingly.
WP4's `nifeweb-pack` executable should `target_link_libraries(nifeweb-pack
PRIVATE nifeweb_pack)` and include `nifeweb_pack.h`.
