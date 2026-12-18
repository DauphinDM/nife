# Linux packaging

`0.6.0` is an unpublished development build. Run these commands from the
repository root. Linux binary packages include the full library catalog.

## Install selected libraries from source

Use a fresh prefix for a minimal installation. CMake adds components to the
prefix; it does not remove previously installed modules.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target nifec --parallel
prefix="$HOME/.local/nife-0.6.0"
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

Use Python 3, CMake and a C++20 compiler. The builder rebuilds `nifec` in
the configured `build/` directory or configures a temporary build. Arch
requires `makepkg` on an Arch host. RPM and Nix checks use rootless `podman`.
AppImage uses `curl` to fetch the pinned `appimagetool` unless you supply a
matching binary via `APPIMAGETOOL`.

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
| `tarball` | `dist/linux/nife-0.6.0-linux-x64.tar.gz` |
| `src` | `dist/src/nife-0.6.0.tar.gz` |
| `arch` | `dist/arch/nife-0.6.0-1-x86_64.pkg.tar.zst` |
| `deb` | `dist/deb/nife_0.6.0-1_amd64.deb` |
| `rpm` | `dist/rpm/nife-0.6.0-1.x86_64.rpm` |
| `appimage` | `dist/appimage/Nife-0.6.0-x86_64.AppImage` |

Native packages use `/usr/bin/nifec`, `/usr/share/nife/` and
`/usr/share/doc/nife/`. The portable tarball contains the same layout under
`nife-0.6.0-linux-x64/` instead of `/usr`. AppImage runs `usr/bin/nifec`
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
need a published 0.6.0 archive or upload anything to AUR. The separate
`packaging/aur/nife-git/` recipe tracks the upstream default branch, not this
local checkout.

## Check the packages

During CMake staging the builder compares installed modules with `lib/*.nife`,
checks `--list-libs` and compiles a `Graphics` probe outside the source tree.
To inspect the resulting packages separately:

```sh
check=$(mktemp -d)
tar -xzf dist/linux/nife-0.6.0-linux-x64.tar.gz -C "$check"
"$check/nife-0.6.0-linux-x64/bin/nifec" --version
"$check/nife-0.6.0-linux-x64/bin/nifec" --list-libs

tar --zstd -xf dist/arch/nife-0.6.0-1-x86_64.pkg.tar.zst -C "$check"
"$check/usr/bin/nifec" --list-libs

podman run --rm -v "$PWD/dist/deb:/d:ro" debian:stable bash -lc \
  'dpkg -i /d/nife_0.6.0-1_amd64.deb && nifec --list-libs'
podman run --rm -v "$PWD/dist/rpm:/r:ro" fedora:latest bash -lc \
  'dnf --setopt=tsflags= install -y /r/nife-0.6.0-1.x86_64.rpm && nifec --list-libs'

APPIMAGE_EXTRACT_AND_RUN=1 dist/appimage/Nife-0.6.0-x86_64.AppImage --list-libs
```
