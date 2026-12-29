# Nife.Neat native helper

`libneatui.so` (Linux, GTK 3) and `neatui.dll` (Windows, Win32/GDI) implement
the `neatui_*` C ABI in `neatui.h`. They parse Neat XML markup and CSS
directly and render native controls; there is no Nife.WebFrame dependency and
no asset pack.

| File | Purpose |
| --- | --- |
| `neatui.h`, `neatui.map` | Frozen C ABI and Linux export map. |
| `neat_doc.{h,cpp}` | XML/CSS parser, base styles, selector matching, flex/grid layout, JSON host commands. |
| `neat_common.h` | Bounded event-frame and message queues. |
| `neat_gtk.cpp` | Linux GTK 3 controls/window and shared ABI. Optional WebKitGTK embed only for `<webview>`/`<webframe>`. |
| `neat_win32.cpp` | Windows Win32 controls, GDI-drawn surfaces, and optional WebView2 embed. |
| `neat_stub.cpp` | Unsupported fallback built when GTK 3 is absent. |

Build with `cmake --build build --target neatui` (Linux) or
`cmake --build build --target nifeweb_windows` (also builds the cross Windows
`neatui.dll`). CMake stages helpers under
`build/share/nife/native/<target>/`; `nifec` stages the imported helper beside
compiled executables automatically and adds WebView2 loader/license sidecars
for `neatui.dll`.

## Native-only styling

- `align-self` (and, for compatibility, `align-items`) positions the element
  itself within its parent, not its children.
- `accent-color` colors checkbox and progress fills and focus rings;
  `detail-color` colors `detail` text. Defaults: `--neat-accent`, `--neat-muted`.
- `label-width` on a checkbox reserves a label column so `detail` text aligns.
- Text is vertically centered in its box. Root `min-width`/`min-height` set the
  smallest layout size.

## ABI

Same scalar/UTF-8/buffer conventions as the other Nife native helpers:
`neatui_abi_version`, `neatui_host_create(title, width, height, markup_path,
css_path)`, `neatui_host_load` (compatibility no-op), `neatui_host_wait`,
`neatui_poll_event`, `neatui_host_poll_message`, `neatui_host_send_buffer`,
`neatui_last_error`, `neatui_metrics`, `neatui_host_destroy`.

Event kinds and framing match the Neat/WebFrame bridge: 16-byte little-endian
header, 1024-byte max event, kinds 1..5 (`LOAD_STARTED`, `LOAD_FINISHED`,
`LOAD_FAILED`, `CLOSE_REQUESTED`, `HOST_ERROR`). Host creation queues
`LOAD_STARTED` + `LOAD_FINISHED` for the markup path and a
`{"neat":"ready","version":1}` message. Native controls emit the existing JSON
`event` messages; optional embeds emit `webview` loaded messages. Host sends
accept `update`, `value`, `class`, `visible`, and `navigate` JSON commands.
`update` accepts `text` and, on buttons and checkboxes, `detail` (secondary
text; also a markup attribute). `update` sets `text` on text/label/heading/badge nodes and on button and
checkbox labels. `value` sets `value` on inputs/textareas/selects/sliders and
on `<progress>` (`value` clamped to `0..max` using the node's `max`
attribute, default 100), toggles checkbox `checked`, and updates `disabled`
on buttons, checkboxes, progress bars, and other controls. `class` (`add`/`remove` arrays) and `visible` target
`id` and/or an optional `ids` array of ids, applying to every matched node
in one restyle that keeps the existing controls. `navigate` sets `src` for a
`webview`/`webframe`.

Call all functions for one host from the thread that created it (GTK/Win32
window affinity). `host_destroy` tears down the window and any embedded
WebView controller. `metrics` returns a compact JSON object with node count,
rebuild count, and message counters.

Linux builds link GTK 3 and, when available, WebKitGTK 4.1 for optional
embedded views. Windows builds link the pinned WebView2 SDK for optional
embeds and stage `WebView2Loader.dll` / `WebView2-LICENSE.txt` beside
`neatui.dll`. Core Neat layout, panels, text, and controls are always native
GTK 3 / Win32 and never load HTML or a web engine.
