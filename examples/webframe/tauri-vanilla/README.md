# Tauri vanilla app ported to Nife WebFrame

This is the default `create-tauri-app` vanilla HTML/CSS/JavaScript template
ported to Nife WebFrame phase 1. It keeps the Tauri logos, "Welcome to Tauri"
heading, copy, and greet form, and runs as a local static WebFrame app with no
Node, npm, bundler, localhost server, or remote origin.

## Provenance and license

Upstream source: [`tauri-apps/create-tauri-app`](https://github.com/tauri-apps/create-tauri-app),
`templates/template-vanilla` and its `_base_`/`_assets_` dependencies, fetched
from the `dev` branch at commit
[`5f10a6ea4e50fd0a6838abcbcada682313cdd714`](https://github.com/tauri-apps/create-tauri-app/tree/5f10a6ea4e50fd0a6838abcbcada682313cdd714)
on 2026-12-20. The original reference files are kept under `upstream/` (not
packed into `app.nwap`) so the port is auditable:

- `upstream/template-vanilla/src/index.html` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/template-vanilla/src/index.html)
- `upstream/template-vanilla/src/styles.css` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/template-vanilla/src/styles.css)
- `upstream/template-vanilla/src/main.js.lte` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/template-vanilla/src/main.js.lte)
- `upstream/template-vanilla/src/assets/javascript.svg` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/template-vanilla/src/assets/javascript.svg)
- `upstream/_assets_/tauri.svg` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/_assets_/tauri.svg) (copied into `src/assets/tauri.svg` by the template manifest)
- `upstream/_assets_/styles.css` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/_assets_/styles.css) (shared base styles)
- `upstream/_base_/src-tauri/tauri.conf.json.lte` — [raw v2 config template](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/_base_/src-tauri/%25(v2)%25tauri.conf.json.lte)
- `upstream/_base_/src-tauri/src/main.rs.lte` and `lib.rs.lte` — [main](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/_base_/src-tauri/src/main.rs.lte), [lib](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/templates/_base_/src-tauri/src/%25(v2)%25lib.rs.lte) (contain the Rust `greet` command)
- `upstream/LICENSE_MIT` — [raw](https://raw.githubusercontent.com/tauri-apps/create-tauri-app/5f10a6ea4e50fd0a6838abcbcada682313cdd714/LICENSE_MIT)

`create-tauri-app` is dual-licensed under MIT or Apache-2.0; Copyright (c)
2019-2022 Tauri Programme within the Commons Conservancy. This port copies the
template assets under the MIT option (license text in `upstream/LICENSE_MIT`);
see upstream `LICENSE.spdx`/`LICENSE_APACHE-2.0` for the full dual-license terms.
The `tauri.svg` and `javascript.svg` logos remain upstream branding assets and
are used only to preserve the example's look.

The generated Tauri vanilla `styles.css` is the concatenation of the shared
`_assets_/styles.css` and the template's small `.logo.vanilla:hover` override
(create-tauri-app's `src/template.rs` writes the shared file first and appends
`templates/template-vanilla/src/styles.css`). `web/styles.css` is that combined
file; both inputs are preserved separately under `upstream/`.

## Tauri to WebFrame mapping

| Tauri / create-tauri-app | This example | Notes |
| --- | --- | --- |
| `tauri.conf.json` (`productName`, window `width`/`height` 800x600, `frontendDist`) | `webframe.json` (`name`, `entry`, `width`, `height`) | Strict 4-key manifest, 800x600, entry `index.html`; the manifest is never packed or served. `app.nife` repeats the same title, dimensions, and entry. |
| `src/index.html` | `web/index.html` | Leading `/` removed from `main.js` and asset URLs so pack paths stay canonical relative paths. External logo `<a href="https://...">` links become `href="#"` with click prevention; no `target="_blank"`. Script is a classic deferred `main.js` rather than a `/main.js` module. |
| `src/styles.css` (combined with shared styles) | `web/styles.css` | Same CSS, local relative link. |
| `src/assets/tauri.svg`, `src/assets/javascript.svg` | `web/assets/*.svg` | Copied unchanged; relative image paths. |
| `src/main.js.lte` (`window.__TAURI__.core.invoke("greet")`) | `web/main.js` local `greet()` | Form `submit` calls `preventDefault()` and writes the greeting with `textContent`; no `window.__TAURI__`, no `innerHTML`, no inline script or event handlers. |
| Rust `#[tauri::command] fn greet(name: &str) -> String` in `src-tauri/src/lib.rs` (v2) / `main.rs` (v1) | Local JS only in phase 1 | Functional deviation: output is `Hello <name>, you have been greeted from WebFrame!` computed in the page. Phase 1 has no JS-to-Nife IPC, so no Nife command or native helper call is made; typed IPC is the phase 2 gap. |
| Tauri `main()` + builder/`invoke_handler` | `app.nife` + `WebFrame` + `libnifeweb.so`/`nifeweb.dll` | Uses `std` and `WebFrame`; optional pack path defaults to `app.nwap`; `--test` exits 0 load finished, 2 load failed, 3 timeout, 4 open failed, 5 host error; closes the host on every path. |
| Tauri asset packaging/dev server | `webframe.json` + `web/` packed by `nifeweb-pack` into external `app.nwap` | Read-only mapped pack served by the helper over `nife://app/`; no Node, Chromium, localhost listener, or bundler. |
| Tauri `security.csp: null` / allowlist | Fixed phase 1 WebFrame CSP | `default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'none'; object-src 'none'; frame-src 'none'; base-uri 'none'; form-action 'none'`. Outbound navigation and new windows are denied, hence the sanitized logo links. |

`upstream/` is reference material only: it is outside `web/`, so `nifeweb-pack`
never packs or serves it. No `package.json`, `node_modules`, `package-lock.json`,
or build output is committed.

## Build, pack, and run from the repo root

Build the phase 1 pack tool once (same sources as the CMake target):

```sh
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic \
  -Inative/webframe -Itools/webframe \
  native/webframe/nifeweb_pack.cpp tools/webframe/manifest.cpp \
  tools/webframe/scaffold.cpp tools/webframe/main.cpp \
  -o /tmp/opencode/tauri-port-nifeweb-pack
```

Optional scaffold check (creates a fresh unrelated project; do not overwrite
this example):

```sh
/tmp/opencode/tauri-port-nifeweb-pack create /tmp/opencode/tauri-demo --name Demo
```

Pack this example and inspect it:

```sh
/tmp/opencode/tauri-port-nifeweb-pack pack examples/webframe/tauri-vanilla \
  -o /tmp/opencode/tauri-vanilla.nwap
/tmp/opencode/tauri-port-nifeweb-pack inspect /tmp/opencode/tauri-vanilla.nwap --json
```

Compile the Linux host with `--lib-dir lib` and stage the helper with
`--native-dir` (a flat directory containing `libnifeweb.so`; installed
toolchains instead discover `share/nife/native/linux-x64/libnifeweb.so`, and
the helper can also be copied beside the executable manually):

```sh
mkdir -p /tmp/opencode/tauri-port-app
/home/snobbledev/src/nife/build/nifec --target linux-x64 --lib-dir lib \
  --native-dir /tmp/opencode/wp5-build \
  -o /tmp/opencode/tauri-port-app/tauri-vanilla \
  examples/webframe/tauri-vanilla/app.nife
```

Run under an isolated Xvfb display (do not use the caller's `DISPLAY` or
`WAYLAND_DISPLAY`; use private `HOME`, `XDG_RUNTIME_DIR`, and `TMPDIR`):

```sh
LD_LIBRARY_PATH=/tmp/opencode/tgr-verify/x/usr/lib \
  /tmp/opencode/tgr-verify/x/usr/bin/Xvfb :77 -screen 0 1024x768x24 \
  -nolisten tcp -ac &
env -i HOME=/tmp/opencode/tauri-port-verify/home \
  XDG_RUNTIME_DIR=/tmp/opencode/tauri-port-verify/xdg-runtime \
  TMPDIR=/tmp/opencode/tauri-port-verify/tmp \
  PATH=/usr/bin:/bin DISPLAY=:77 GDK_BACKEND=x11 \
  /tmp/opencode/tauri-port-app/tauri-vanilla \
  /tmp/opencode/tauri-vanilla.nwap --test
```

The executable finds its staged helper through ELF `DT_RUNPATH=$ORIGIN`.
With an installed toolchain the project-local form is:

```sh
nifeweb-pack pack examples/webframe/tauri-vanilla -o /tmp/opencode/app.nwap
nifec --target linux-x64 -o /tmp/opencode/app examples/webframe/tauri-vanilla/app.nife
/tmp/opencode/app /tmp/opencode/app.nwap --test
```

Windows target uses the same WebFrame runtime through the installed WebView2
Evergreen runtime; stage `WebView2Loader.dll`, `WebView2-LICENSE.txt` and
`nifeweb.dll` beside the app:

```sh
mkdir -p /tmp/opencode/tauri-port-app-win
/home/snobbledev/src/nife/build/nifec --target windows-x64 --lib-dir lib \
  --native-dir /tmp/opencode/wp5-build/share/nife/native/windows-x64 \
  -o /tmp/opencode/tauri-port-app-win/tauri-vanilla.exe \
  examples/webframe/tauri-vanilla/app.nife
objdump -p /tmp/opencode/tauri-port-app-win/tauri-vanilla.exe | grep 'DLL Name'
```

## Verification results

All artifacts were written under `/tmp/opencode`; nothing built was committed.

- Pack tool compiled cleanly with the command above and reported
  `nifeweb-pack 0.8.1`.
- `pack` wrote `/tmp/opencode/tauri-vanilla.nwap`: 7295 bytes, 5 entries in
  sorted order (`assets/javascript.svg`, `assets/tauri.svg`, `index.html`,
  `main.js`, `styles.css`), entry index 2 `index.html`, payload offset 208.
  `inspect --json` passed full validation (MIME/extension match, content
  signatures/UTF-8, alignment/padding, CRC32, exact file size); it contains no
  `webframe.json`, `upstream/` files, or build output. Two independent packs
  were byte-identical with SHA-256
  `8dc095a9f414abd62cb658d8e0b956fbd57cfc6a83df8856b459bc30e492e74f`.
- Linux build: exit 0; host size 9280 bytes. ELF dynamic section needs only
  `libc.so.6` and `libnifeweb.so`, with `RUNPATH: [$ORIGIN]`; undefined imports
  are `__libc_start_main` plus the six `nifeweb_*` functions used by
  `WebFrame` (no event-buffer ABI imports). Staged `libnifeweb.so` was 155808
  bytes.
- Real Linux runtime under isolated Xvfb (`:77`, `GDK_BACKEND=x11`, private
  `HOME`/`XDG_RUNTIME_DIR`/`TMPDIR`): `--test` exited `0`; stderr had only
  Mesa DRI3 warnings. Missing pack path exited `4` with
  `app: failed to open window or pack`. No helper/Xvfb processes were left.
- Window geometry/title under Xvfb were 800x600 and `Welcome to WebFrame`.
  A helper metrics probe loaded 5 assets, 7054 bytes, 0 rejects, 0 copies.
- **Runtime helper gap found (outside this package):** with the WP1 helper
  staged from commit `7e45357`, the page HTML and SVG images render, but the
  linked CSS and JS are not applied because the helper's scheme response does
  not expose a `Content-Type` HTTP header (the page still fires
  `LOAD_FINISHED` and `--test` exits 0). This was diagnosed in `/tmp` only by
  copying `native/webframe/linux/nifeweb_linux.cpp` and adding `Content-Type`
  to the response `SoupMessageHeaders`: with that diagnostic copy, the styled
  Tauri page rendered, submitting `Nife <b>&</b>` displayed
  `Hello Nife <b>&</b>, you have been greeted from WebFrame!` literally (safe
  `textContent` escaping), and clicking a logo did not navigate. This is a
  phase 1 helper issue (`native/webframe/**`) that must be fixed and
  re-verified by the helper owner/conductor; this example's web files and
  pack were verified correct.
- Windows target build: exit 0; `tauri-vanilla.exe` is 6144 bytes and imports
  `kernel32.dll`, `nifeweb.dll`, and `shell32.dll` (helper symbols:
  `nifeweb_abi_version`, `nifeweb_host_create`, `nifeweb_host_load`,
  `nifeweb_host_destroy`, `nifeweb_host_wait`, `nifeweb_poll_event`); staged
  `nifeweb.dll` is 14336 bytes. Not executed natively or under Wine.
- No Node, Chromium, npm, bundler, localhost server, or network resource is
  referenced by the app or pack; `window.__TAURI__` and `innerHTML` are absent
  from `web/`. `git diff --check` is clean.

## Remaining phase 2 gaps

- No JS-to-Nife command IPC; `greet` runs locally instead of calling a Nife
  command equivalent to the Rust `greet` function. The Tauri command name
  `greet` is preserved in the UI and JS function, ready to map onto typed IPC.
- Real Windows WebView2 smoke execution runs in native CI; the full
  interactive app behavior remains to be verified on Windows hardware.
- The phase 1 CSP and navigation policy are fixed and deny remote origins and
  new windows, so the two external documentation links are intentionally
  non-navigating.
