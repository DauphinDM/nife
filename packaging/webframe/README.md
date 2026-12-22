# Portable WebFrame apps

Use Python 3.9+, `nifec` and `nifeweb-pack` on PATH. From the repository root,
with target helpers under `build/share/nife/native`:

```sh
nifeweb-pack create demo --name Demo
python3 packaging/webframe/build_bundle.py demo --target linux-x64 \
  --native-dir build/share/nife/native/linux-x64 -o dist/demo-linux
python3 packaging/webframe/build_bundle.py demo --target windows-x64 \
  --native-dir build/share/nife/native/windows-x64 -o dist/demo-windows
```

Copy the whole output directory. Launch `run` on Linux (GTK 3 and WebKitGTK
4.1 required) or `run.cmd` on Windows (WebView2 Evergreen required). Each
launcher passes `app.nwap` as the first host argument, followed by user
arguments. The bundle does not include a browser or compiler.

The project contains `webframe.json`, `web/` and `app.nife`. The packer
validates the manifest and packs the assets; it does not rewrite host code.
Keep the host's entry page and window settings in sync with the manifest.
Repeat `--source PATH` to replace the default host with one or more Nife
sources. Override tool locations with `--nifec`, `--packer` and `--lib-dir`.
All explicit paths are relative to the calling directory unless absolute.

Use a new output directory outside `web/`. Supply a target native directory
containing `libnifeweb.so` or `nifeweb.dll`. The compiler stages imported
helpers found there. Windows requires `WebView2Loader.dll` and `WebView2-LICENSE.txt` beside the helper.
Repeat `--helper PATH` for additional required files not already staged.
Missing explicit helpers and filename collisions fail the build. Check
transitive dependencies on the target system before distributing.

Run `python3 tests/webframe_bundle.py --build-dir build` with both target
helpers available to check packaging without opening a window.
