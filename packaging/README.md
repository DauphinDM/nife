# Packaging and installation

The root `VERSION` file sets the version to `0.9.0`.
Published artifacts and source archives for each tagged version are listed on
the [GitHub releases page](https://github.com/DauphinDM/nife/releases).
Build from a checkout when testing changes not yet tagged.

## Release channels

- **Stable** (`main`, immutable annotated `v*` tags): built by
  `.github/workflows/release.yml`, producing the Linux portable tarball, source
  tarball, `.deb`, compiler AppImage, RPM, Arch package, and portable Windows
  ZIP plus `.sha256`.
- **Nightly** (`development`, rolling lightweight `nightly` tag): built by
  `.github/workflows/nightly.yml` on a daily schedule or manual dispatch. The
  prerelease is never marked latest, derives `<base>-nightly.<YYYYMMDD>` from
  root `VERSION` and the UTC date for `nifec`/`nifeweb-pack` versions, artifact
  names, and ordering-safe package metadata without changing tracked `VERSION`
  or stable packaging metadata files, replaces its previous assets on each run,
  and never publishes AUR or updates package indexes. See the
  [release guide](../RELEASE_GUIDE.md) for channel rules and verification.

## Local builds

| Artifact | Build command |
| --- | --- |
| Linux portable tarball and native packages | `python3 packaging/build_linux.py --format tarball,deb,rpm,appimage` |
| Source archive and local Arch package | `python3 packaging/build_linux.py --format src,arch --update-aur-checksum` |
| Nix package | `nix build .#nife` or `python3 packaging/build_linux.py --format nix --nix-build` |
| Portable Windows ZIP (direct from worktree) | `python3 packaging/windows/build_portable.py` |
| Legacy offline Windows installer (local-only, not published) | `python3 packaging/windows/build_installer.py` |

The Python builders write distribution files under `dist/`. Set
`NIFE_BUILD_VERSION=<base>-nightly.<YYYYMMDD>` (for example
`NIFE_BUILD_VERSION=0.9.0-nightly.20261230`) when running
`packaging/build_linux.py` or `packaging/windows/build_portable.py` to exercise
nightly versions without editing root `VERSION`; CMake accepts the same name as
a cache variable (`-DNIFE_BUILD_VERSION=...`) or environment fallback and
requires a real calendar `YYYYMMDD` date (including leap-year validation).
Default builds keep stable `<base>` versions and artifact names. Nightly builds render
Debian, RPM, and Arch metadata ephemerally instead of changing tracked source
files, and never update AUR metadata or checksums. The checksum option on a
stable build also updates the local Arch recipe and `.SRCINFO`; it does not
publish to AUR. See the [Linux guide](linux/README.md) for prerequisites, paths
and package checks, or the [Windows guide](windows/README.md) for the portable
ZIP and local legacy installer. Legacy `build_installer.py` remains local-only for
reproducing and migrating old release catalogs; release and nightly workflows
do not build or publish `NifeInstaller.exe`. The Nife Installation Manager
lives in its own repository ([DauphinDM/nife-installation-manager](https://github.com/DauphinDM/nife-installation-manager))
and is no longer built or packaged in Nife releases.

Linux packages build and stage the real WebFrame helper
`share/nife/native/linux-x64/libnifeweb.so`, the native Neat helper
`share/nife/native/linux-x64/libneatui.so`, the `bin/nifeweb-pack` tool, and the
`WebFrame`/`Neat` libraries. Packaging configures CMake with
`-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON`, so it fails instead of shipping the
unsupported stub. The WebFrame helper and optional Neat embeds link the system
WebKitGTK 4.1 and GTK 3 runtime declared by the Debian, RPM, Arch, and Nix
recipes; Neat's own controls are native GTK 3, no WebKit/Chromium or Node
engine is bundled. The portable Windows ZIP's compiler component includes `bin\nifeweb-pack.exe`,
`share\nife\native\windows-x64\nifeweb.dll`, `neatui.dll` (Win32 native Neat),
`WebView2Loader.dll`, and `WebView2-LICENSE.txt`; the installed Evergreen
WebView2 runtime is a system prerequisite for WebFrame and optional embeds, and
legacy releases are unchanged.

## Choosing libraries

Linux binary packages, a full CMake install and the Windows portable ZIP
include all libraries. For a smaller install, use CMake components, Nife
Installation Manager, or the local-only legacy Windows installer. Component
selection uses `lib/catalog.json` to define `lib-<lowercase-name>` components
and includes their dependencies. For example, `lib-ppm` includes
`Graphics` and `lib-json` includes `Utf8`.

Run `nifec --list-libs` with the installed 0.9.0 compiler to see available
names. Use the spelling shown there in source, for example `using Ppm;`.
The compiler loads required modules from `share/nife/lib` automatically.

## Package indexes and repositories

Local builds do not update these distribution channels:

| Index | Metadata |
| --- | --- |
| [Signed APT, DNF and pacman repositories](https://dauphindm.github.io/nife-packages/) | `packaging/indexes/nife-packages/` mirrors `DauphinDM/nife-packages`; signing key fingerprint `6956B753A5C1751DA32C42AB6CB270459AF64E01`. |
| Homebrew | `packaging/indexes/homebrew-nife/` contains the `DauphinDM/homebrew-nife` formula. |
| Scoop | `packaging/indexes/scoop-nife/` contains the `DauphinDM/scoop-nife` bucket manifest. |
| winget | `packaging/winget/` contains the `DauphinDM.Nife` 0.5.0 portable ZIP manifests. |
| Chocolatey | `packaging/chocolatey/` contains the package specification and install scripts. |
| Nix | `flake.nix` and `flake.lock` define the local flake and pin `nixpkgs`. |

Stable tagged releases use `.github/workflows/release.yml`; rolling nightly
prereleases use `.github/workflows/nightly.yml`. Nightly builds never publish
AUR or update package indexes, and stable AUR publication remains on hold as
described in the [release guide](../RELEASE_GUIDE.md). Building these artifacts
locally does not create a release or change any tag.

## License and signing

The repository has no `LICENSE` file. `LicenseRef-Nife` is a metadata
placeholder, not a license grant. Windows binaries are not code-signed.
