# Linux packaging

Everything under `packaging/` builds release `VERSION` (`0.5.0`) into ignored
`dist/` directories. Packaging files do not choose a license; metadata uses
`LicenseRef-Nife` and does not claim license terms.

## Build

Requirements: Python 3, CMake and a C++20 compiler (existing `build/nifec` or
the script configures a temporary build), `makepkg` for the Arch package,
rootless `podman` for RPM and Nix checks, and `curl` for `appimagetool`.
Nothing is installed on the host.

```sh
# all dist artifacts (uses podman for RPM and Nix evaluation)
python3 packaging/build_linux.py --format all

# one or more formats: tarball,src,arch,deb,rpm,appimage,nix
python3 packaging/build_linux.py --format tarball,deb
python3 packaging/build_linux.py --format src,arch
python3 packaging/build_linux.py --format appimage
python3 packaging/build_linux.py --format nix --nix-build

# skip podman-based work (skips rpm, only checks Nix files)
python3 packaging/build_linux.py --format all --no-containers
```

Temporary work lives under `tempfile` (`/tmp/opencode` when present);
generated files only go to `dist/`.

| Format | Artifact |
| --- | --- |
| `tarball` | `dist/linux/nife-0.5.0-linux-x64.tar.gz` |
| `src` | `dist/src/nife-0.5.0.tar.gz` |
| `arch` | `dist/arch/nife-0.5.0-1-x86_64.pkg.tar.zst` |
| `deb` | `dist/deb/nife_0.5.0-1_amd64.deb` |
| `rpm` | `dist/rpm/nife-0.5.0-1.x86_64.rpm` |
| `appimage` | `dist/appimage/Nife-0.5.0-x86_64.AppImage` |

`src` is deterministic (sorted entries, mtime 0, uid/gid 0, uname/gname
`root`, gzip mtime 0). It excludes `.git`, `build`, `dist`, ignored temp
artifacts, `packaging/aur`, and `packaging/indexes`: the AUR PKGBUILD and
Homebrew formula store the sha256 of this tarball, so including them inside it
would make the checksums self-referential. Everything else, including the
other packaging metadata, is included. `dist/src/nife-0.5.0.tar.gz` is the file to upload as the GitHub
release asset `nife-0.5.0.tar.gz`; its sha256 must match
`packaging/aur/nife/PKGBUILD`.

## Layouts

- Portable tarball: top-level `nife-0.5.0-linux-x64/` containing the CMake
  install prefix (`bin/nifec`, `share/nife/{lib,examples,shaders,engine}`,
  `share/doc/nife`).
- Arch: built from the source tarball with CMake via
  `packaging/aur/nife/PKGBUILD`; runtime `depends=('gcc-libs')`,
  `makedepends=('cmake')`, `license=('LicenseRef-Nife')`.
- Debian: metadata in `packaging/debian/` (`control`, `changelog`,
  `copyright`); the Python builder creates a valid `ar` with
  `debian-binary`, `control.tar.xz` (control + md5sums), and `data.tar.xz`.
  Installs `/usr/bin/nifec`, `/usr/share/nife`, `/usr/share/doc/nife`.
- RPM: `packaging/rpm/nife.spec`, built from the source tarball inside a
  Fedora container with `rpm-build cmake gcc-c++ make`. Installs `/usr/bin/nifec`,
  `/usr/share/nife`, `/usr/share/doc/nife`.
- AppImage: `packaging/appimage/AppRun` dispatches to `usr/bin/nifec`;
  desktop file and 256x256 PNG icon are installed in the AppDir. The pinned
  official `appimagetool` 1.9.1 binary is downloaded to the temporary work
  directory (SHA-256 `ed4ce84f...384eb0` is verified; set
  `APPIMAGETOOL=/path/to/tool` to reuse a local copy with the same hash) and
  run with `APPIMAGE_EXTRACT_AND_RUN=1`.
- Nix: root `flake.nix` exposes `packages.x86_64-linux.nife` and
  `packages.x86_64-linux.default`, built by `nix/package.nix` with
  `stdenv` and `cmake` from `./`; `meta.mainProgram = "nifec"`. No license is
  claimed. `flake.lock` pins `nixos-unstable` to a fixed `nixpkgs` revision.
  `--format nix` evaluates the flake in `nixos/nix:latest`; add `--nix-build`
  to also build and run the package in the container.

## AUR

`packaging/aur/nife/` targets release tag `v0.5.0`; `source` is
`https://github.com/DauphinDM/nife/releases/download/v$pkgver/nife-$pkgver.tar.gz`
and `sha256sums` matches `dist/src/nife-0.5.0.tar.gz`.
`packaging/aur/nife-git/` builds the default branch via
`git+https://github.com/DauphinDM/nife.git` with a `pkgver()` derived from
`git describe` (falling back to `VERSION`, commit count, and short hash).

```sh
# after any source change outside packaging/aur, refresh the source tarball,
# PKGBUILD/.SRCINFO checksum, then rebuild the Arch package
python3 packaging/build_linux.py --format src --update-aur-checksum
python3 packaging/build_linux.py --format arch

# regenerate .SRCINFO from scratch after editing either PKGBUILD
(cd packaging/aur/nife && makepkg --printsrcinfo > .SRCINFO)
(cd packaging/aur/nife-git && makepkg --printsrcinfo > .SRCINFO)
```

Publishing is blocked here because the available SSH key is rejected by
`aur@aur.archlinux.org`. Once credentials exist, create the AUR git repos and
push these files:

```sh
git clone ssh://aur@aur.archlinux.org/nife.git
cp packaging/aur/nife/{PKGBUILD,.SRCINFO} nife/
git -C nife add PKGBUILD .SRCINFO && git -C nife commit -m "nife 0.5.0-1" && git -C nife push
git clone ssh://aur@aur.archlinux.org/nife-git.git
cp packaging/aur/nife-git/{PKGBUILD,.SRCINFO} nife-git/
git -C nife-git add PKGBUILD .SRCINFO && git -C nife-git commit -m "Initial import" && git -C nife-git push
```

## Verification commands

```sh
# portable tarball
tar -xzf dist/linux/nife-0.5.0-linux-x64.tar.gz -C /tmp/check
/tmp/check/nife-0.5.0-linux-x64/bin/nifec --version

# Arch
tar --zstd -tf dist/arch/nife-0.5.0-1-x86_64.pkg.tar.zst
mkdir -p /tmp/nife-arch && tar --zstd -xf dist/arch/nife-0.5.0-1-x86_64.pkg.tar.zst -C /tmp/nife-arch
cat /tmp/nife-arch/.PKGINFO && /tmp/nife-arch/usr/bin/nifec --version

# Debian
podman run --rm -v "$PWD/dist/deb:/d:ro" debian:stable bash -lc \
  'dpkg-deb -I /d/nife_0.5.0-1_amd64.deb && dpkg-deb -c /d/nife_0.5.0-1_amd64.deb &&
   dpkg -i /d/nife_0.5.0-1_amd64.deb && nifec --version'

# RPM (Fedora's container dnf.conf sets tsflags=nodocs; opt out to install docs)
podman run --rm -v "$PWD/dist/rpm:/r:ro" fedora:latest bash -lc \
  'rpm -qip /r/nife-0.5.0-1.x86_64.rpm && rpm -qlp /r/nife-0.5.0-1.x86_64.rpm &&
   dnf --setopt=tsflags= install -y /r/nife-0.5.0-1.x86_64.rpm && nifec --version'

# AppImage
APPIMAGE_EXTRACT_AND_RUN=1 dist/appimage/Nife-0.5.0-x86_64.AppImage --version

# Nix
python3 packaging/build_linux.py --format nix --nix-build
```

For every extracted/installed compiler, compile and run a sample:

```sh
printf 'using std;\npublic i32 Main() { Console.WriteLine("hello"); return 0; }\n' > /tmp/hello.nife
nifec --target linux-x64 -o /tmp/hello /tmp/hello.nife && /tmp/hello
```
