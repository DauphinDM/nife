# Linux packaging

`0.8.1` is the current version. Run these commands from the
repository root. Linux binary packages include the full library catalog.

## Nife Installation Manager AppImage

Build the graphical release and library manager with:

```sh
python3 packaging/linux/build_manager.py --build-dir build-manager
```

This produces `dist/appimage/NifeInstallationManager-0.8.1-x86_64.AppImage`.
The AppImage embeds the manager UI pack and Nife host, and uses the installed
system WebKitGTK 4.1 + GTK 3 runtime; it does not bundle WebKit, Chromium, or
Node. The manager helper additionally requires system libcurl, libarchive,
GLib, and json-c runtime libraries. Build dependencies include
`libwebkit2gtk-4.1-dev`, `libgtk-3-dev`, `libcurl4-openssl-dev`,
`libarchive-dev`, `libglib2.0-dev`, and `libjson-c-dev` on Debian/Ubuntu.

On launch, the manager checks stable and nightly GitHub releases. On a fresh
install it selects newest stable release by default; nightly remains available
as a preview. Choose a release, pick components and libraries (dependencies
are included), then click Install or Modify. Downloads are verified against GitHub's SHA-256 asset digest;
repair, default-version switching, and uninstall are also manual actions. The
default root is `$XDG_DATA_HOME/nife` or `~/.local/share/nife`. The current
published `v0.8.1` release does not yet include this manager AppImage.

## Native Nife Installation Manager (Neat)

The native manager under `manager-native/` renders XML/CSS natively with GTK 3
through `libneatui.so` and uses the same `libnifeinstall.so` helper, without
WebKitGTK, WebFrame, or a `.nwap` pack. Build a portable app directory
(no network required) with:

```sh
cmake -S . -B build-native -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
python3 packaging/linux/build_native_manager.py --build-dir build-native
```

This writes `dist/linux/nife-installation-manager-native/` with
`nife-installation-manager-native`, `AppRun`, desktop entry, icon,
`app.ui.xml`, `app.ui.css`, `libneatui.so`, and `libnifeinstall.so`. The script
validates helper exports, `$ORIGIN` linkage, required UI ids, and rejects any
WebFrame helper/pack artifact. Use `--output DIR` for another location and
`--skip-build` with an existing build directory. An optional
`--appimage OUT --appimagetool TOOL` path uses a caller-supplied cached/pinned
`appimagetool`; it never downloads tools. Build/test details and limits are in
[`manager-native/README.md`](../../manager-native/README.md).

The existing WebFrame manager AppImage above remains unchanged and supported.

## Install selected libraries from source

Use a fresh prefix for a minimal installation. CMake adds components to the
prefix; it does not remove previously installed modules.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target nifec --parallel
prefix="$HOME/.local/nife-0.8.1"
cmake --install build --prefix "$prefix" --component compiler
cmake --install build --prefix "$prefix" --component lib-ppm
"$prefix/bin/nifec" --list-libs
```

In a fresh prefix, the list contains `Graphics` and `Ppm`: `Ppm` requires
`Graphics`. Use `using Ppm;` in your program. Repeat the library install step
for other `lib-<lowercase-name>` IDs from `lib/catalog.json`, or run
`cmake --install build --prefix "$prefix"` without `--component` for the
complete toolchain, examples, shaders, engine files and documentation.
Keep `bin/nifec` and `share/nife/lib` under the same prefix.

## Build packages

Use Python 3, CMake, a C++20 compiler, `pkg-config`, and the WebKitGTK 4.1
and GTK 3 development packages (Debian/Ubuntu: `libwebkit2gtk-4.1-dev`,
`libgtk-3-dev`; Fedora: `webkit2gtk4.1-devel`, `gtk3-devel`; Arch:
`pkgconf`, `webkit2gtk-4.1`, `gtk3`). The builder reconfigures the selected
build directory with `-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON`, builds `nifec`,
`nifeweb`, `neatui`, and `nifeweb-pack`, and fails instead of packaging the unsupported
helper stub. Installed Linux packages depend on the system runtime
(`libwebkit2gtk-4.1-0` and `libgtk-3-0`/`libgtk-3-0t64`; RPM `webkit2gtk4.1`
and `gtk3`; Arch `webkit2gtk-4.1` and `gtk3`; Nix `webkitgtk_4_1` and `gtk3`),
not a bundled engine. The builder rebuilds `nifec` in the configured `build/`
directory or configures a temporary build. Arch requires `makepkg` on an Arch
host. RPM and Nix checks use rootless `podman`. AppImage uses `curl` to fetch
the pinned `appimagetool` unless you supply a matching binary via `APPIMAGETOOL`.

```sh
python3 packaging/build_linux.py --format tarball,deb
python3 packaging/build_linux.py --format all --update-aur-checksum
python3 packaging/build_linux.py --format nix --nix-build
```

`--format` accepts a comma-separated subset. `all` includes Nix evaluation;
add `--nix-build` to build the derivation too. `--no-containers` skips RPM
and limits Nix checks to local files.

| Format | Local artifact |
| --- | --- |
| `tarball` | `dist/linux/nife-0.8.1-linux-x64.tar.gz` |
| `src` | `dist/src/nife-0.8.1.tar.gz` |
| `arch` | `dist/arch/nife-0.8.1-1-x86_64.pkg.tar.zst` |
| `deb` | `dist/deb/nife_0.8.1-1_amd64.deb` |
| `rpm` | `dist/rpm/nife-0.8.1-1.x86_64.rpm` |
| `appimage` | `dist/appimage/Nife-0.8.1-x86_64.AppImage` |

Native packages use `/usr/bin/nifec`, `/usr/share/nife/` and
`/usr/share/doc/nife/`. The portable tarball contains the same layout under
`nife-0.8.1-linux-x64/` instead of `/usr`. AppImage runs `usr/bin/nifec`
inside the image. The Nix flake exposes `packages.x86_64-linux.nife` and
`packages.x86_64-linux.default` via `nix/package.nix`.

### Local Arch recipe

The deterministic source archive excludes build outputs, `packaging/aur/`
and `packaging/indexes/` to avoid including its own checksums. After changing
archive inputs, refresh the local `packaging/aur/nife/PKGBUILD` and `.SRCINFO`
checksums before building:

```sh
python3 packaging/build_linux.py --format src --update-aur-checksum
python3 packaging/build_linux.py --format arch
```

The builder copies the archive next to the recipe for `makepkg`; it does not
need a published 0.8.1 archive or upload anything to AUR. The separate
`packaging/aur/nife-git/` recipe tracks the upstream default branch, not this
local checkout. This development branch intentionally keeps the committed
`packaging/aur/nife` checksum matching the published v0.8.1 tag; the release
conductor refreshes it with `--update-aur-checksum` once source changes settle.

## Check the packages

During CMake staging the builder compares installed modules with `lib/*.nife`,
checks `--list-libs` and compiles a `Graphics` probe outside the source tree.
It also verifies `bin/nifeweb-pack`, `share/nife/native/linux-x64/libnifeweb.so`,
`share/nife/native/linux-x64/libneatui.so`, the WebFrame helper's dynamic
`libwebkit2gtk-4.1.so.0`/`libgtk-3.so.0` dependencies (rejecting the stub),
and compiles `WebFrame` and `Neat` probes that stage the installed helpers; `nifeweb-pack create`/`pack` are exercised without a display. To
inspect the resulting packages separately:

```sh
check=$(mktemp -d)
tar -xzf dist/linux/nife-0.8.1-linux-x64.tar.gz -C "$check"
"$check/nife-0.8.1-linux-x64/bin/nifec" --version
"$check/nife-0.8.1-linux-x64/bin/nifec" --list-libs
"$check/nife-0.8.1-linux-x64/bin/nifeweb-pack" --version
test -f "$check/nife-0.8.1-linux-x64/share/nife/native/linux-x64/libnifeweb.so"
test -f "$check/nife-0.8.1-linux-x64/share/nife/native/linux-x64/libneatui.so"

tar --zstd -xf dist/arch/nife-0.8.1-1-x86_64.pkg.tar.zst -C "$check"
"$check/usr/bin/nifec" --list-libs

podman run --rm -v "$PWD/dist/deb:/d:ro" debian:stable bash -lc \
  'dpkg -i /d/nife_0.8.1-1_amd64.deb && nifec --list-libs'
podman run --rm -v "$PWD/dist/rpm:/r:ro" fedora:latest bash -lc \
  'dnf --setopt=tsflags= install -y /r/nife-0.8.1-1.x86_64.rpm && nifec --list-libs'

APPIMAGE_EXTRACT_AND_RUN=1 dist/appimage/Nife-0.8.1-x86_64.AppImage --list-libs
```
