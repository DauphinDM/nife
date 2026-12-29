# Neat UI compiler (Nife M9 UI library)

Neat is Nife's optional XML/CSS UI markup layer on top of Nife.WebFrame. It
compiles `*.ui.xml` + optional `*.ui.css` into a normal WebFrame asset project
(`webframe.json`, `web/index.html`, `web/app.css`, `web/app.js`) and can pack
it with `nifeweb-pack`.

```sh
python3 tools/neat/neat.py build src/app.ui.xml --css src/app.ui.css -o build/neat --pack src/app.ui.nwap
nifec --target linux-x64 --lib-dir lib -o build/app src/main.nife
./build/app
```

`src/main.nife` uses the optional `Neat` library and references only the markup and stylesheet:

```nife
using Neat;
public i32 Main() => Neat.Run("Neat App", 960, 640, "src/app.ui.xml", "src/app.ui.css");
```

The compiler writes the runtime sidecar pack beside the markup (`src/app.ui.xml` -> `src/app.ui.nwap`). The WebFrame helper resolves that sidecar when `Neat.Run`/`Neat.Open` passes the markup path; Nife source never names the pack. Arc Nife rebuilds the sidecar before Build/Run, the UI editor refreshes it on Save, and `neat.py --pack` builds it from the terminal. `--pack` should target the matching sidecar path. Advanced callers that manage a pack directly can use `Neat.RunPack`/`Neat.OpenPack`.

## Markup

Root: `<ui title="..." width="960" height="640" theme="auto|dark|light" name="...">`.
Containers: `row`, `col`, `panel`, `card`, `grid cols="1..8"`, `scroll`, `spacer`, `divider`.
Text: `text`, `label`, `heading level="1..6"`, `badge`, `button action="..." kind="primary|secondary|ghost|danger"`.
Inputs: `input type="text|password|email|number|search|url|tel"`, `textarea`, `checkbox`, `select`/`option`, `slider min max step value`, `progress value max`.
Media: `image src="local/path" alt="..."`.
Special WebFrame element: `webview` (alias `webframe`) embeds an OS-WebView iframe in the UI; multiple elements are allowed. Attributes: `src` (http/https or local asset path), `title`, `toolbar="true"`, `sandbox="allow-scripts allow-forms allow-same-origin ..."`. The generated page keeps the parent app UI independent of each loaded website and isolates frames with `sandbox` + `referrerpolicy="no-referrer"`.

Common attributes: `id`, `class`, `aria-label`; booleans accept `true/false`, `1/0`, `yes/no`, and `on/off`. Element-specific attributes are validated (`events` overrides default DOM events on inputs). Inline `style` attributes are rejected (WebFrame CSP is strict); use the CSS file. CSS rejects `@import`, remote `url(...)`, `javascript:`, `expression()`, and `</style>`.

## Runtime bridge

`runtime.js` sends JSON events through the WebFrame text bridge:
`{"neat":"event","event":"click|input|change","id":"...","action":"...","name":"...","value":"..."}`.
Host messages (`window.nife.onmessage`) accept `update` (`text`), `value`
(`value`/`checked`/`disabled`), `class` (`add`/`remove` arrays), `visible`
(`visible`), and `navigate` (`src` for a WebFrame wrapper or iframe). The runtime
also sends `{"neat":"ready","version":1}` and a
`{"neat":"webview","event":"loaded","id":...,"src":...}` message whenever a
WebFrame iframe loads. An `action="close"` button also requests window close.
Host loops should drain WebFrame events with `Poll` while waiting for messages.

The compiler writes `web/neat-frames.json` into the generated project. That
marker opts the WebFrame helper into an iframe-capable CSP (`frame-src 'self'
https: http:`) and allows remote http(s) frame loads/responses, while ordinary
WebFrame packs keep `frame-src 'none'` and deny remote requests. Parent-origin
`connect-src`, inline scripts/styles, popups, downloads, permissions, and
top-level remote loading remain denied (Linux rejects remote main-frame
responses at response policy; Windows cancels top-level navigation outside
`nife://app/` pack entries). `--assets DIR` copies local files into the
generated `web/` tree under `<DIR basename>/`. The Arc Nife plugin embeds a
browser-side copy of this compiler, CSS, runtime, and NWPK packer so its
drag-and-drop UI editor can save packs without Python; local binary assets
still need `--assets` or a separate pack step.
