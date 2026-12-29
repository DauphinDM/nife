# Packaging and installation

The root `VERSION` file sets the version to `0.8.1`.
Published artifacts and source archives for each tagged version are listed on
the [GitHub releases page](https://github.com/DauphinDM/nife/releases).
Build from a checkout when testing changes not yet tagged.

## Release channels

- **Stable** (`main`, immutable annotated `v*` tags): built by
  `.github/workflows/release.yml`, producing the Linux portable tarball, source
  tarball, `.deb`, compiler AppImage, Installation Manager AppImage, RPM, Arch
  package, legacy Windows installer, Installation Manager setup, and portable
  ZIP.
- **Nightly** (`development`, rolling lightweight `nightly` tag): built by
  `.github/workflows/nightly.yml` on a daily schedule or manual dispatch. The
  prerelease is never marked latest, reuses the base `VERSION` in artifact and
  installed metadata without a nightly suffix, replaces its previous assets on
  each run, and never publishes AUR or updates package indexes. See the
  [release guide](../RELEASE_GUIDE.md) for channel rules and verification.

## Local builds

| Artifact | Build command |
| --- | --- |
| Linux portable tarball and native packages | `python3 packaging/build_linux.py --format tarball,deb,rpm,appimage` |
| Source archive and local Arch package | `python3 packaging/build_linux.py --format src,arch --update-aur-checksum` |
| Nix package | `nix build .#nife` or `python3 packaging/build_linux.py --format nix --nix-build` |
| Legacy offline Windows installer | `python3 packaging/windows/build_installer.py` |
| Windows Installation Manager and setup | `python3 packaging/windows/build_manager.py` |
| Portable Windows ZIP (build the legacy installer first) | `python3 packaging/windows/build_portable.py` |
| Linux Installation Manager AppImage | `python3 packaging/linux/build_manager.py` |

The Python builders write distribution files under `dist/`. The checksum
option also updates the local Arch recipe and `.SRCINFO`; it does not publish
to AUR. See the [Linux guide](linux/README.md) for prerequisites, paths and
package checks, or the [Windows guide](windows/README.md) for the legacy picker,
manager setup, and side-by-side installations. The new Windows setup installs
`NifeInstallationManager.exe` per-user or machine-wide. On Linux, the manager is
an AppImage built with `Nife.WebFrame`; both managers check stable and nightly
GitHub releases on launch and install only when requested. The manager assets
are present in development workflows; published `v0.8.1` assets remain unchanged.

Linux packages build and stage the real WebFrame helper
`share/nife/native/linux-x64/libnifeweb.so`, the native Neat helper
`share/nife/native/linux-x64/libneatui.so`, the `bin/nifeweb-pack` tool, and the
`WebFrame`/`Neat` libraries. Packaging configures CMake with
`-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON`, so it fails instead of shipping the
unsupported stub. The WebFrame helper and optional Neat embeds link the system
WebKitGTK 4.1 and GTK 3 runtime declared by the Debian, RPM, Arch, and Nix
recipes; Neat's own controls are native GTK 3, no WebKit/Chromium or Node
engine is bundled. The Windows compiler component includes `bin\nifeweb-pack.exe`,
`share\nife\native\windows-x64\nifeweb.dll`, `neatui.dll` (Win32 native Neat),
`WebView2Loader.dll`, and `WebView2-LICENSE.txt`; the installed Evergreen
WebView2 runtime is a system prerequisite for WebFrame and optional embeds, and
legacy releases are unchanged.

## Choosing libraries

Linux binary packages, a full CMake install and the Windows portable ZIP
include all libraries. For a smaller install, use CMake components or the
Windows installer. Both use `lib/catalog.json` to define `lib-<lowercase-name>`
components and include their dependencies. For example, `lib-ppm` includes
`Graphics` and `lib-json` includes `Utf8`.

Run `nifec --list-libs` with the installed 0.8.1 compiler to see available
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
