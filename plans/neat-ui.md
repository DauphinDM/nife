# Neat UI library and Arc UI editor (M9)

> Historical design record: Neat no longer uses WebFrame or `.nwap` packs at
> runtime. The current native GTK 3/Win32 architecture is in
> [neat-native-ui.md](neat-native-ui.md). The markup, Arc editor, and optional
> embed requirements below still describe the product surface.

Status: implemented on `feature/neat-ui` (Nife) and `feature/ui-editor` (Arc
Nife). This document records the research, design, assumptions, and verification
for the optional XML+CSS UI layer and its drag-and-drop editor.

## Request and goals

- Add a **fully optional** UI library using XML markup and CSS styling without
  changing the Nife language, ABI, diagnostics, or non-UI programs.
- Let Arc Nife users place elements by drag-and-drop, edit properties/CSS,
  preview, save, and create a new UI application from the plugin.
- Add a webpage-loader element (WebFrame) that can be embedded once or many
  times inside a native Nife app UI, wrapping online sites in an independent
  interface instead of replacing the app shell.
- Keep the existing WebFrame security posture for ordinary packs: strict fixed
  CSP, no remote scripts/fetches, no new windows, no arbitrary navigation.

## Design

### Neat markup and compiler

- Library name: `Neat` (the previously deferred “Neat UI markup” note). It is
  an optional `Graphics` catalog module that depends on `WebFrame`; normal Nife
  builds still do not require WebKit/WebView2.
- Compiler: `tools/neat/neat.py` compiles `*.ui.xml` + optional `*.ui.css`
  into a standard WebFrame project (`webframe.json`, `web/index.html`,
  `web/app.css`, `web/app.js`) plus `web/neat-frames.json`; `--pack` invokes
  `nifeweb-pack`, `--assets DIR` copies local assets under `web/<DIR>/`.
  `tools/neat/base.css` and `runtime.js` are staged/installed with the
  compiler under `share/nife/neat/`.
- Markup root: `<ui title name width height theme class>`. Supported elements:
  - Layout: `row`, `col`, `panel`, `card`, `grid cols=1..8`, `scroll`, `spacer`,
    `divider`.
  - Text: `text`, `label`, `heading level=1..6`, `badge`.
  - Controls: `button action kind disabled`, `input type name value placeholder
    min max step disabled readonly required events`, `textarea`, `checkbox`,
    `select`/`option`, `slider`, `progress`.
  - Media: `image src alt` (local safe relative asset path only).
  - Webpage loader: `webview` (alias `webframe`) with `src` (http(s) URL or
    local asset path), `title`, `toolbar`, `sandbox`. Multiple elements are
    allowed; each renders as an independent sandboxed `<iframe>` with
    `referrerpolicy="no-referrer"` and an optional title/reload bar.
- Strict validation: HTML-escaped text/attributes; duplicate/invalid ids;
  allowed element tags and per-element attributes; boolean parsing accepts
  `true/false/1/0/yes/no/on/off`; no inline `style` attributes; CSS rejects
  `@import`, `</style`, `javascript:`, `expression()`, and remote `url(...)`.
- `lib/Neat.nife` wraps the ABI v2 `WebFrame` host functions (`Version`, `Run`,
  `Open`, `RunPack`, `OpenPack`, `Load`, `Wait`, `Poll`, `PollMessage`,
  `SendBuffer`, `Send`, `LastError`, `Close`, event constants). `Run`/`Open`
  accept markup and stylesheet paths; the WebFrame helpers resolve a `*.xml`
  argument to the generated sidecar pack (`app.ui.xml` -> `app.ui.nwap`).
  `RunPack`/`OpenPack` are low-level helpers for direct pack callers. `Send`
  builds a UTF-8 buffer and forwards to `WebFrame.SendBuffer` for host-to-page
  Neat commands.

### Runtime bridge

- `runtime.js` sends JSON through `window.nife.send`:
  - `{"neat":"event","event":"click|input|change","id":...,"action":...,
    "name":...,"value":...}`
  - `{"neat":"ready","version":1}` on init.
  - `{"neat":"webview","event":"loaded","id":...,"src":...}` on each WebFrame
    iframe load.
- Host messages (`window.nife.onmessage`) accept `update` (`text`), `value`
  (`value`/`checked`/`disabled`), `class` (`add`/`remove` arrays with safe class
  tokens), `visible` (`visible` boolean), and `navigate` (`src`) targeting a
  `webview` wrapper or iframe. `action="close"` also calls `window.close()`.
- An `action="close"` button has been verified on Linux WebKit to fire
  WebFrame's close request and let `Neat.Run` return `0`; Windows WebView2's
  `window.close()`/`WindowCloseRequested` path is compile-checked only.

### WebFrame webpage-loader security model

- Ordinary WebFrame packs keep the original fixed policy unchanged:
  `frame-src 'none'`, remote navigation/requests denied, zero remote hits in the
  existing security fixtures.
- Neat-generated packs contain the `web/neat-frames.json` marker
  (`{"frames":true}`). When the marker is present, both helpers opt into the
  frame policy:
  - CSP uses `frame-src 'self' https: http:` while retaining
    `script-src 'self'`, `style-src 'self'`, `img-src 'self' data:`,
    `connect-src 'none'`, `object-src 'none'`, `base-uri 'none'`, and
    `form-action 'none'` for the top-level app.
  - Linux allows remote `http(s)` iframe navigations and non-main-frame remote
    responses; main-frame remote responses are still rejected, so top-level
    remote navigation never replaces the app. Windows `FrameNavigationStarting`
    allows remote http(s)/data frames, while top-level `NavigationStarting`
    continues to cancel anything outside `nife://app/` pack entries. Windows
    `WebResourceRequested` passes remote GET requests through in marker packs
    and keeps pack serving/rejections for local assets.
  - Popups (`new-window`/`NewWindowRequested`), downloads, permissions,
    external URI launch, parent-origin fetch/connect, inline script/style, and
    unknown pack paths remain denied. Sandbox tokens are allowlisted; generated
    content uses `sandbox` plus `referrerpolicy="no-referrer"`.
- Chosen assumption: marker opt-in is safer than globally relaxing `frame-src`
  for every existing WebFrame pack; it is deterministic, readable from the
  mapped pack, and requires no ABI change (`nifeweb_abi_version` stays `2`).
  Linux distinguishes top-level vs subframe remote navigation only at response
  policy (public WebKitGTK 4.1 `decide-policy` exposes no main-frame flag for
  navigation actions); a top-level remote attempt may make one request but does
  not load, and ordinary (non-Neat) packs still make zero requests.

### Arc Nife UI editor

- `src/65-neat.js` adds `NifeNeat`:
  - Browser-side XML parser/serializer and compiler mirroring `neat.py`
    (strict attributes, boolean parsing, CSS validation, asset path rules,
    WebFrame element rendering, multiple webviews).
  - Embedded base CSS and runtime script kept in sync with the Nife toolchain
    copies (verified by runtime/compiler tests).
  - Pure-JS NWPK v1 packer (`packBytes`) with CRC-32, deterministic sorted
    entries, 16-byte alignment, `index.html` entry index, and the
    `neat-frames.json` marker so Arc-created packs work in WebFrame helpers.
  - Drag-and-drop controller (`createController`): palette (layout/text/
    controls/media including WebFrame), hierarchical tree with drop zones
    before/inside containers, selection, property inspector for common and
    per-tag attributes, text editor, CSS editor, live sandboxed preview,
    up/down/duplicate/remove actions, project folder input, Save, and Create App.
  - `Create App` writes `src/main.nife` using `Neat.Run` with only the markup
    and stylesheet paths, plus README, XML/CSS, `ui/webframe.json`, generated
    `ui/web/*`, and the sidecar pack `src/app.ui.nwap`, then refreshes the
    workspace and opens `src/main.nife` when available. Arc's compile path
    recompiles referenced `Neat.Run`/`Neat.Open` markup+stylesheet pairs before
    invoking `nifec`, so text edits and preset sources rebuild the sidecar
    automatically.
- Wiring: `scripts/build.mjs` includes `65-neat.js`; `src/90-activate.js`
  registers panel `ui-editor` (“Neat UI Editor”), command `ui-editor`
  (“Nife: Open UI Editor”), toolbar action `ui-editor` (distinct `layout` icon
  fallback), and disposes the controller on deactivate.
- Editor packs include generated HTML/CSS/JS/marker only; automatic copying of
  arbitrary workspace binary assets into `app.ui.nwap` is not implemented in Arc
  yet (use `neat.py --assets DIR` for local images when packing externally).
  `image` src is still validated as a safe relative path.

## Verification

- Nife:
  - `python3 tests/neat.py --nifec build/nifec --nifeweb-pack build/nifeweb-pack`
    (compiler, strict validation, assets, multiple iframes, pack inspect,
    `Neat.Run` compile).
  - `python3 tests/neat_runtime.py --nifec build/nifec --nifeweb-pack
    build/nifeweb-pack --build-dir build --allow-display` (Linux WebKitGTK:
    two remote loopback sites in embedded iframes load, host navigate command
    changes the second iframe, loaded events arrive). CTest registers
    `neat_runtime` using `xvfb-run` when available and skipping `77` otherwise.
  - `python3 tests/libraries.py --nifec build/nifec --require-windows` (48
    libraries, 10 groups, Linux + Wine).
  - `python3 tests/webframe.py --nifec build/nifec --nifeweb-pack
    build/nifeweb-pack --build-dir build --mode pack,abi --require-windows`
    (pack determinism/security cases, Linux/Windows ABI/staging, Wine loader).
  - Existing WebFrame runtime security fixtures remain structurally unchanged
    for non-marker packs; this host lacks `xvfb-run`/`Xvfb`, so they cannot be
    re-run in an isolated Xvfb here. Local manual WebKit probes verified normal
    packs still deny remote navigation and marker packs gate remote frames.
- Arc Nife:
  - `node scripts/build.mjs --check`
  - `node --test tests/*.test.mjs`: 114 of 115 tests pass. The only failure is
    the pre-existing `parser.test.mjs` "parses every Nife repository source
    without diagnostics" check, because the Arc parser slice does not yet parse
    structs/generics/enums/constants used by current Nife example/library files
    (it parses `lib/Neat.nife` cleanly). All new `neat.test.mjs` and updated
    activation tests pass (5 toolbar actions including `ui-editor`, new
    compiler/packer/runtime/editor coverage, generated `main.nife` compiles with
    `nifec` when present).
  - A JS-generated Neat pack (Arc compiler + `packBytes`) was manually run
    through `nifec` and the Linux WebKit helper: both loopback iframes loaded,
    the host navigate command worked, and the app exited with its success
    message.
- Native Windows interactive UI execution remains unverified; Wine is the
  runtime oracle. Linux runtime smoke was run on the current X display because
  isolated Xvfb tooling is unavailable in this environment.

## Limitations and follow-ups

- Arc editor does not yet import local binary assets into its generated pack.
- No visual UI test/screenshot of the Arc panel exists; DOM/mount and behavior
  are covered by the mock-Arc test suite.
- Linux marker-pack top-level remote navigation is rejected at response policy
  rather than navigation policy due to WebKitGTK 4.1 API limits.
- Python and JS compiler/runtime/CSS copies are intentionally duplicated for
  toolchain and Arc independence; tests cover parity behavior, not byte-for-byte
  generated HTML equality.
