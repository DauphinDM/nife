# Packaging and installation

These scripts build Nife `0.5.0` release artifacts from the source tree into the
git-ignored `dist/` directory. No script installs anything on the host; container
formats use rootless `podman`.

| Artifact | Path | Build |
| --- | --- | --- |
| Release source tarball | `dist/src/nife-0.5.0.tar.gz` | `python3 packaging/build_linux.py --format src --update-aur-checksum` |
| Portable Linux tarball | `dist/linux/nife-0.5.0-linux-x64.tar.gz` | `python3 packaging/build_linux.py --format tarball` |
| Arch package | `dist/arch/nife-0.5.0-1-x86_64.pkg.tar.zst` | `python3 packaging/build_linux.py --format arch` |
| Debian package | `dist/deb/nife_0.5.0-1_amd64.deb` | `python3 packaging/build_linux.py --format deb` |
| RPM package | `dist/rpm/nife-0.5.0-1.x86_64.rpm` | `python3 packaging/build_linux.py --format rpm` |
| AppImage | `dist/appimage/Nife-0.5.0-x86_64.AppImage` | `python3 packaging/build_linux.py --format appimage` |
| Nix package/flake | `flake.nix`, `nix/package.nix` | `nix build .#nife` or `python3 packaging/build_linux.py --format nix --nix-build` |
| Windows component manager | `dist/windows/NifeInstaller.exe` | `python3 packaging/windows/build_installer.py` |
| Portable Windows toolchain | `dist/windows/nife-0.5.0-windows-x64.zip` (+ `.sha256`) | `python3 packaging/windows/build_portable.py` |

The release version comes from the root `VERSION` file (`0.5.0`) and is compiled
into `nifec --version`.

## Linux packages

```sh
python3 packaging/build_linux.py --format all --update-aur-checksum
python3 packaging/build_linux.py --format nix --nix-build
```

`all` builds tarball, source tarball, Arch package, `.deb`, `.rpm`, AppImage, and
Nix flake evaluation. Requirements: Python 3, CMake and a C++20 compiler,
`makepkg` for the Arch package, rootless `podman` for RPM and Nix checks, and
`curl` for `appimagetool`. `--no-containers` skips RPM and Nix container work.
`--format` accepts a comma-separated subset: `tarball,src,arch,deb,rpm,appimage,nix`.

The CMake install prefix is the package layout for Linux:
`bin/nifec`, `share/nife/{lib,examples,shaders,engine}`, and
`share/doc/nife/`. Arch, Debian, RPM, the portable tarball, AppImage, and Nix
all install or bundle that same layout.

### AUR

`packaging/aur/nife/` is the release-source PKGBUILD (`nife 0.5.0-1`), and
`packaging/aur/nife-git/` is the VCS package. Both include a `.SRCINFO`.

The stable PKGBUILD downloads the GitHub release asset
`https://github.com/DauphinDM/nife/releases/download/v0.5.0/nife-0.5.0.tar.gz`.
The source tarball is deterministic and deliberately excludes `packaging/aur`
(its checksum is stored in those files). After any source change outside
`packaging/aur`, regenerate the source tarball and sync the checksum:

```sh
python3 packaging/build_linux.py --format all --update-aur-checksum
git diff --exit-code packaging/aur   # should be clean when already synced
```

Uploading to AUR is not automated here because the available SSH key is rejected
by `aur@aur.archlinux.org`. Once an AUR account/SSH key is configured, push the
two prepared packages:

```sh
git clone ssh://aur@aur.archlinux.org/nife.git
cp packaging/aur/nife/PKGBUILD packaging/aur/nife/.SRCINFO nife/
git -C nife add PKGBUILD .SRCINFO
git -C nife commit -m "nife 0.5.0-1"
git -C nife push
# repeat with packaging/aur/nife-git for nife-git.git
```

After the AUR package repositories exist and `AUR_SSH_PRIVATE_KEY` is set in
GitHub repository secrets, `.github/workflows/release.yml` can push updates on
tagged releases. The first repository creation still needs the AUR web account.

Detailed commands and container verification examples are in
[`linux/README.md`](linux/README.md).

### Nix

The root `flake.nix` exposes `packages.x86_64-linux.nife` and
`packages.x86_64-linux.default`, built with `stdenv` and CMake by
`nix/package.nix`; `meta.mainProgram` is `nifec`. `flake.lock` pins the
`nixpkgs` input to a fixed revision. There is no license metadata, because the
repository has not selected a license.

## Package indexes and repositories

Beyond release assets, Nife publishes package metadata through:

| Index | Location | Notes |
| --- | --- | --- |
| Signed APT / DNF / pacman repositories | <https://dauphindm.github.io/nife-packages/> | Source/workflow under `packaging/indexes/nife-packages/`; standalone repo `DauphinDM/nife-packages`; signed by key `6956B753A5C1751DA32C42AB6CB270459AF64E01`; private key stored as repo secret `NIFE_GPG_PRIVATE_KEY`. |
| Homebrew tap | `DauphinDM/homebrew-nife` | `Formula/nife.rb` builds the release source tarball; Homebrew 4.6+ asks for `brew trust --formula dauphindm/nife/nife` after tapping; source copy under `packaging/indexes/homebrew-nife/`. |
| Scoop bucket | `DauphinDM/scoop-nife` | `bucket/nife.json` installs the portable Windows ZIP; source copy under `packaging/indexes/scoop-nife/`. |
| winget | `packaging/winget/` | Manifest set `DauphinDM.Nife` `0.5.0` for the portable ZIP; official `microsoft/winget-pkgs` PR attempt recorded in `plans/v0.7-indexes.md`. |
| Chocolatey | `packaging/chocolatey/` | nuspec + install/uninstall scripts prepared; publishing needs a Chocolatey API key. |
| Nix | root `flake.nix` + `flake.lock` | `nix build github:DauphinDM/nife#nife`; official nixpkgs PR blocked by missing LICENSE. |

The repositories are built from release assets by
`packaging/indexes/nife-packages/.github/workflows/publish.yml` using
`scripts/build_repo.py`; the public key is served at the Pages root. The
nife-packages workflow runs on a daily schedule and `workflow_dispatch` (trigger
it after each release). Signing-key rotation: generate a new key, update
`NIFE_GPG_PRIVATE_KEY` in `DauphinDM/nife-packages`, update the public key and
fingerprint files in the repo, then rerun the workflow.

## Windows component manager

`dist/windows/NifeInstaller.exe` is a single native Win32 x64 executable built
with MinGW-w64 (static, no third-party libraries, no .NET UI runtime). It
embeds its catalog, icon, manifest, and all payloads, so installation works
offline.

Catalog:

| Version | Components |
| --- | --- |
| `0.5.0` (Latest) | `compiler`, `libraries`, `examples`, `engine`, `docs` |
| `0.4.0` | `compiler`, `libraries`, `examples`, `docs` |

Components install under `<installRoot>\<version>\`:

| Component | Files |
| --- | --- |
| `compiler` | `bin\nifec.exe` (Windows x64 build of `nifec`) |
| `libraries` | `share\nife\lib\*.nife` |
| `examples` | `share\nife\examples\*.nife`, `share\nife\shaders\*` |
| `engine` (`0.5.0` only) | `engine\NifeEngine.exe`, `NifeEngine.dll`, `NifeEngine.deps.json`, `NifeEngine.runtimeconfig.json`, `gameplay.dll`, `README.md` |
| `docs` | `share\doc\nife\**` READMEs and plans |

The engine host is framework-dependent: it needs the .NET 10 Windows runtime.
The compiler and libraries need no runtime beyond Windows system DLLs.

### GUI

Run `NifeInstaller.exe` with no arguments. The window is modeled on the Visual
Studio Installer:

- Left sidebar: releases `0.5.0 (Latest)` and `0.4.0`, with Installed/Default
  badges.
- Main panel: tickable component rows with descriptions, sizes, and installed
  status; Select all; install location field with Browse (default
  `%LOCALAPPDATA%\Nife`).
- Actions: **Install** / **Modify** (installs ticked components and removes
  unticked installed components), **Repair**, **Uninstall** (with confirmation),
  and **Set default**.
- The first installed compiler becomes the default: its `nifec.exe` is copied
  to `<root>\bin\nifec.exe`, and `<root>\bin` is appended to the user `Path`
  registry value if missing. Changing the default replaces that copy.
- Component markers live in `<root>\<version>\.installed\`; the default version
  is recorded in `<root>\.default`.

### Headless CLI

```text
NifeInstaller.exe --list
NifeInstaller.exe --status <root>
NifeInstaller.exe --install <root> <version> <components>
NifeInstaller.exe --repair <root> <version>
NifeInstaller.exe --uninstall <root> <version>
NifeInstaller.exe --default <root> <version>
```

`<components>` is a comma-separated list such as `compiler,libraries,engine`, or
`all`. `--install` on an already installed release installs newly listed
components and removes installed components that are no longer listed. Commands
print plain text and return `0` on success and nonzero with an error on stderr
for invalid versions, components, or arguments.

### Build and test

```sh
python3 packaging/windows/build_installer.py
python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe
```

The build needs MinGW-w64 (`x86_64-w64-mingw32-g++`, `windres`, `strip`),
CMake, Git, Wine, Python 3, and the .NET 10 SDK. `build_portable.py` installs
the `0.5.0` components from `NifeInstaller.exe` into a temporary Wine root and
zips the staging tree for Scoop, winget, and Chocolatey. It cross-builds `nifec.exe`
from the current worktree and from commit `8f69ed1` (`0.4.0`), publishes the
engine host for `win-x64`, compiles `gameplay.dll`, embeds all payloads, and
strips the result. Temporary build files stay outside the repository.

`tests/windows_installer.py` runs Wine with a private Wine prefix and temporary
install roots. It verifies the CLI lifecycle for both versions, installed
`nifec.exe --version` and sample compile/run, modify/repair/uninstall/default,
the user `Path` entry, and error handling. When `Xvfb`, `xauth`, `xdotool`, and
ImageMagick `import` are available it also launches a fresh private Xvfb display
and drives the real window (screenshots under `/tmp/opencode` by default; never
the caller's display). Use `--no-gui` to skip the window test or `--require-gui`
to fail when GUI tools are missing. See
[`windows/README.md`](windows/README.md) for more details.

## Release workflow

`.github/workflows/release.yml` runs on pushed `v*` tags or manual dispatch with
a tag matching `v$(cat VERSION)`. It builds:

- Linux tarball, deterministic source tarball, `.deb`, AppImage (Ubuntu job)
- `.rpm` (Ubuntu `rpmbuild` job)
- Arch `.pkg.tar.zst` (Arch container job, non-root `makepkg`)
- `NifeInstaller.exe` and runs the Wine/Xvfb test (Ubuntu job)

The `release` job downloads those artifacts and creates or updates the GitHub
release for the tag. When `AUR_SSH_PRIVATE_KEY` is configured, the optional
`aur-publish` job pushes the prepared `nife` and `nife-git` packages to AUR.
Without the secret it skips cleanly.

## Tests and verification

```sh
# Existing compiler/library checks
ctest --test-dir build --output-on-failure
python3 tests/engine.py --nifec build/nifec --require-windows

# Distribution checks
python3 packaging/build_linux.py --format all --update-aur-checksum
python3 packaging/build_linux.py --format nix --nix-build
python3 packaging/windows/build_installer.py
python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe
```

Generated `dist/` artifacts and container images are not committed. The source
tarball, AUR metadata, packaging scripts, installer source, and tests are
tracked.

## License note

The Nife repository has no LICENSE file and no license has been selected.
Package metadata uses `LicenseRef-Nife` solely as a placeholder; it does not
grant or imply license terms. Windows binaries are not code-signed.
