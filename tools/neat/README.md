# Neat UI markup and native runtime

Neat is Nife's optional XML/CSS UI library. The native helper (`libneatui.so`
on Linux with GTK 3, `neatui.dll` on Windows with Win32 controls/GDI) parses
`*.ui.xml` and `*.ui.css` at runtime and renders native controls. Neat does
not depend on `Nife.WebFrame` and needs no asset pack or build step.

```sh
nifec --target linux-x64 --lib-dir lib -o build/app src/main.nife
./build/app
```

`src/main.nife` uses the optional `Neat` library and references only the markup and stylesheet:

```nife
using Neat;
public i32 Main() => Neat.Run("Neat App", 960, 640, "src/app.ui.xml", "src/app.ui.css");
```

`nifec` stages `libneatui.so` or `neatui.dll` (plus `WebView2Loader.dll` and
`WebView2-LICENSE.txt` for Windows) beside the executable from
`share/nife/native/<target>/` or `--native-dir DIR`. `Neat.Open`/`Neat.Run`
return `0` on failure; `Neat.LastError(0, ...)` reports startup errors.

## Markup

Root: `<ui title="..." width="960" height="640" theme="auto|dark|light" name="...">`.
Containers: `row`, `col`, `panel`, `card`, `grid cols="1..8"`, `scroll`, `spacer`, `divider`.
Text: `text`, `label`, `heading level="1..6"`, `badge`, `button action="..." kind="primary|secondary|ghost|danger"`.
Inputs: `input type="text|password|email|number|search|url|tel"`, `textarea`, `checkbox`, `select`/`option`, `slider min max step value`, `progress value max`.
Media: `image src="local/path" alt="..."`.
Optional embedded view: `webview` (alias `webframe`) embeds the platform WebView inside the native layout; multiple elements are allowed. Attributes: `src` (http/https or local asset path), `title`, `toolbar="true"`, `sandbox`. The native UI around each view stays independent. Linux builds use WebKitGTK 4.1 when available; Windows builds use WebView2 with `WebView2Loader.dll` staged beside `neatui.dll`. Core Neat controls never load a page or depend on Nife.WebFrame.

Common attributes: `id`, `class`, `aria-label`; booleans accept `true/false`, `1/0`, `yes/no`, and `on/off`. Element-specific attributes are validated (`events` overrides default DOM events on inputs). Inline `style` attributes are rejected; use the CSS file. CSS rejects `@import`, remote `url(...)`, `javascript:`, `expression()`, and `</style>`.

Native CSS support covers the practical Neat subset: theme variables and
`var()`, descendant/tag/class/id selectors, colors, borders, border radius,
padding/margin/gap, flex row/column sizing, widths/heights/min/max sizes,
font size/weight, text alignment, opacity, visibility, and scroll containers.
Unsupported browser-only properties are ignored by the native renderer.

## Runtime bridge

Native controls emit JSON messages polled with `Neat.PollMessage`:
`{"neat":"event","event":"click|input|change","id":"...","action":"...","name":"...","value":"..."}`.
The helper also sends `{"neat":"ready","version":1}` after startup. An
`action="close"` button requests window close and makes `Neat.Run` return `0`.
Optional embedded views send `{"neat":"webview","event":"loaded","id":...,"src":...}`
when a page finishes loading.

Host messages sent with `Neat.Send`/`Neat.SendBuffer` accept `update` (`text`),
`value` (`value`/`checked`/`disabled`), `class` (`add`/`remove` arrays),
`visible` (`visible`), and `navigate` (`src` for a `webview`/`webframe`).
Call `Neat.Wait` and drain `Neat.Poll` lifecycle frames (`EventLoadStarted`,
`EventLoadFinished`, `EventLoadFailed`, `EventCloseRequested`, `EventHostError`)
as well as messages. Event/message limits match the JSON bridge: 16-byte event
header, 1024-byte events, 65,536-byte messages, and 64 queued messages.

`tools/neat/neat.py` remains a strict markup/CSS validator and browser-preview
generator (`build app.ui.xml --css app.ui.css -o OUT`) used by tooling and
tests. Its generated HTML/CSS/JS files and optional `--pack` output are only
for browser previews, never for the native runtime; Arc Nife keeps its own
browser-side preview compiler for the editor canvas.
