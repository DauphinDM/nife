# {{TITLE}}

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
