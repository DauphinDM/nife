#ifndef NIFEWEB_PACK_SCAFFOLD_TEMPLATES_H
#define NIFEWEB_PACK_SCAFFOLD_TEMPLATES_H

namespace nifewebpack {

inline constexpr char kTemplateManifest[] = R"NWPKTPL({
  "name": "{{NAME}}",
  "entry": "index.html",
  "width": 1280,
  "height": 720
}
)NWPKTPL";

inline constexpr char kTemplateIndexHtml[] = R"NWPKTPL(<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>{{TITLE}}</title>
  <link rel="stylesheet" href="app.css">
</head>
<body>
  <main class="shell">
    <p class="eyebrow">Nife WebFrame</p>
    <h1>{{TITLE}}</h1>
    <p class="lead" id="status">Starting local assets...</p>
    <button id="counter" type="button">Clicks: 0</button>
  </main>
  <script src="app.js"></script>
</body>
</html>
)NWPKTPL";

inline constexpr char kTemplateAppCss[] = R"NWPKTPL(:root {
  color-scheme: dark;
  font-family: system-ui, -apple-system, "Segoe UI", sans-serif;
}

* {
  box-sizing: border-box;
}

body {
  margin: 0;
  min-height: 100vh;
  display: grid;
  place-items: center;
  background: #0f172a;
  color: #e2e8f0;
}

.shell {
  width: min(36rem, 90vw);
  padding: 2rem;
  border: 1px solid #334155;
  border-radius: 1rem;
  background: #111827;
  box-shadow: 0 1.5rem 3rem rgb(0 0 0 / 35%);
}

.eyebrow {
  margin: 0 0 0.5rem;
  color: #38bdf8;
  font-size: 0.75rem;
  font-weight: 700;
  letter-spacing: 0.12em;
  text-transform: uppercase;
}

h1 {
  margin: 0 0 1rem;
  font-size: clamp(1.75rem, 4vw, 2.5rem);
  line-height: 1.1;
}

.lead {
  margin: 0 0 1.5rem;
  color: #94a3b8;
  line-height: 1.6;
}

button {
  padding: 0.75rem 1rem;
  border: 0;
  border-radius: 0.6rem;
  background: #38bdf8;
  color: #082f49;
  font: inherit;
  font-weight: 700;
  cursor: pointer;
}

button:hover {
  background: #7dd3fc;
}

button:focus-visible {
  outline: 3px solid #f8fafc;
  outline-offset: 3px;
}
)NWPKTPL";

inline constexpr char kTemplateAppJs[] = R"NWPKTPL("use strict";

const status = document.getElementById("status");
const counter = document.getElementById("counter");
let clicks = 0;

if (status) {
  status.textContent = "Local assets loaded over nife://app/.";
}

if (counter) {
  counter.addEventListener("click", () => {
    clicks += 1;
    counter.textContent = `Clicks: ${clicks}`;
  });
}
)NWPKTPL";

inline constexpr char kTemplateAppNife[] = R"NWPKTPL(namespace WebFrameApp;
using std;
using WebFrame;

private bool TestMode() {
    mut i32 i = 0;
    while (i < Args.Count()) {
        if (Args.Get(i) == "--test") { return true; }
        i += 1;
    }
    return false;
}

private str PackPath() {
    mut i32 i = 0;
    while (i < Args.Count()) {
        str arg = Args.Get(i);
        if (arg != "--test") { return arg; }
        i += 1;
    }
    return "app.nwap";
}

private i32 RunSession(u64 host, bool test) {
    mut buffer event = Buffer.New(WebFrame.EventMaxSize());
    mut i32 status = 0;
    mut bool running = true;
    mut i32 remaining = 50;
    while (running) {
        i32 slice = test ? 200 : 1000;
        i32 waited = WebFrame.Wait(host, slice);
        if (waited < 0) { status = 5; break; }
        if (test) {
            remaining -= 1;
            if (remaining <= 0) { status = 3; break; }
        }
        if (waited == 0) { continue; }
        mut bool draining = true;
        while (draining) {
            i32 written = WebFrame.Poll(host, ref event, WebFrame.EventMaxSize());
            if (written < 0) {
                status = 5;
                draining = false;
                running = false;
                continue;
            }
            if (written == 0) {
                draining = false;
                continue;
            }
            i32 size = WebFrame.EventSize(in event);
            i32 kind = WebFrame.EventKind(in event);
            if (size < WebFrame.EventHeaderSize() || size > written || kind < 0) {
                status = 5;
                draining = false;
                running = false;
                continue;
            }
            if (kind == WebFrame.EventLoadFinished()) {
                if (test) {
                    status = 0;
                    draining = false;
                    running = false;
                }
            } else if (kind == WebFrame.EventLoadFailed()) {
                status = 2;
                draining = false;
                running = false;
            } else if (kind == WebFrame.EventCloseRequested()) {
                status = 0;
                draining = false;
                running = false;
            } else if (kind == WebFrame.EventHostError()) {
                status = 5;
                draining = false;
                running = false;
            }
        }
    }
    WebFrame.Close(host);
    return status;
}

public i32 Main() {
    bool test = TestMode();
    str packPath = PackPath();
    str title = "{{TITLE}}";
    u64 host = WebFrame.Open(title, {{WIDTH}}, {{HEIGHT}}, packPath);
    if (host == 0) {
        Console.Error("app: failed to open window or pack\n");
        return 4;
    }
    if (WebFrame.Load(host, "{{ENTRY}}") != 0) {
        WebFrame.Close(host);
        Console.Error("app: failed to load entry asset\n");
        return 2;
    }
    i32 status = RunSession(host, test);
    if (status == 2) { Console.Error("app: load failed\n"); }
    else if (status == 3) { Console.Error("app: timed out waiting for load\n"); }
    else if (status == 5) { Console.Error("app: host error\n"); }
    return status;
}
)NWPKTPL";

inline constexpr char kTemplateReadme[] = R"NWPKTPL(# {{TITLE}}

Nife WebFrame starter project. `webframe.json` is the strict manifest, `web/` is the static asset root, and `app.nife` opens the pack with the `WebFrame` library. No Node, npm, bundler, or remote origin is used.

## Create, pack, build, and run

From a checkout or toolchain directory that has `nifeweb-pack`, `nifec`, and `lib/`:

```sh
nifeweb-pack create demo --name Demo
nifeweb-pack pack demo -o demo.nwap
nifec --target linux-x64 --lib-dir lib -o demo-app demo/app.nife
./demo-app demo.nwap
./demo-app demo.nwap --test
```

Windows target compile:

```sh
nifec --target windows-x64 --lib-dir lib -o demo-app.exe demo/app.nife
```

With an installed toolchain, omit `--lib-dir` (libraries and native helpers are discovered from `share/nife/`). From inside the generated project, the equivalent sequence is:

```sh
nifeweb-pack pack . -o app.nwap
nifec --target linux-x64 -o app app.nife
./app app.nwap
./app app.nwap --test
```

`app.nife` accepts an optional pack path (default `app.nwap`) and `--test` in any argument position. Test exit codes: `0` load finished, `2` load failed, `3` timeout, `4` open failed, `5` unexpected host error. A real window needs a display and the WebKitGTK 4.1/GTK 3 helper on Linux; the phase 1 Windows helper is an unsupported stub, so `--test` exits `4` there.

Keep the window title, entry asset path, and dimensions in `app.nife` aligned with `name`, `entry`, `width`, and `height` in `webframe.json` when you edit this project. The generated scaffold uses {{WIDTH}}x{{HEIGHT}} in both files. `pack` reads `webframe.json` and does not modify `app.nife`.
)NWPKTPL";

}

#endif
