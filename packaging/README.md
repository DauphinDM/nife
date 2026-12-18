# Packaging and installation

The root `VERSION` file sets the local development version to `0.6.0`.
**This build is unpublished.** Build it from the repository root rather than
using the [published 0.5.0 source archive](https://github.com/DauphinDM/nife/releases/download/v0.5.0/nife-0.5.0.tar.gz)
or existing package indexes.

## Local builds

| Artifact | Build command |
| --- | --- |
| Linux portable tarball and native packages | `python3 packaging/build_linux.py --format tarball,deb,rpm,appimage` |
| Source archive and local Arch package | `python3 packaging/build_linux.py --format src,arch --update-aur-checksum` |
| Nix package | `nix build .#nife` or `python3 packaging/build_linux.py --format nix --nix-build` |
| Offline Windows installer | `python3 packaging/windows/build_installer.py` |
| Portable Windows ZIP (build the installer first) | `python3 packaging/windows/build_portable.py` |

The Python builders write distribution files under `dist/`. The checksum
option also updates the local Arch recipe and `.SRCINFO`; it does not publish
to AUR. See the [Linux guide](linux/README.md) for prerequisites, paths and
package checks, or the [Windows guide](windows/README.md) for the picker,
command line and side-by-side installation.

## Choosing libraries

Linux binary packages, a full CMake install and the Windows portable ZIP
include all libraries. For a smaller install, use CMake components or the
Windows installer. Both use `lib/catalog.json` to define `lib-<lowercase-name>`
components and include their dependencies. For example, `lib-ppm` includes
`Graphics` and `lib-json` includes `Utf8`.

Run `nifec --list-libs` with the installed 0.6.0 compiler to see available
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

The tagged release workflow is defined in `.github/workflows/release.yml`.
Building these artifacts locally does not create a release or change any tag.

## License and signing

The repository has no `LICENSE` file. `LicenseRef-Nife` is a metadata
placeholder, not a license grant. Windows binaries are not code-signed.
