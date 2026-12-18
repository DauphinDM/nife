# Package indexes and repositories

Status at Nife `0.5.0` (2026-12-18):

## Live installable indexes

| Index | Location | Install |
| --- | --- | --- |
| Signed APT repository | https://dauphindm.github.io/nife-packages/apt | See commands in the [root README](../../README.md#package-repositories-and-indexes); key fingerprint `6956B753A5C1751DA32C42AB6CB270459AF64E01` |
| Signed DNF/RPM repository | https://dauphindm.github.io/nife-packages/rpm/x86_64 | `gpgcheck=1`, `repo_gpgcheck=1`, key `https://dauphindm.github.io/nife-packages/nife-packages.asc` |
| Signed pacman repository | https://dauphindm.github.io/nife-packages/arch/x86_64 | Import + locally sign key, `SigLevel = Required DatabaseRequired` |
| Homebrew tap | https://github.com/DauphinDM/homebrew-nife | `brew tap DauphinDM/nife && brew trust --formula dauphindm/nife/nife && brew install nife` |
| Scoop bucket | https://github.com/DauphinDM/scoop-nife | `scoop bucket add nife https://github.com/DauphinDM/scoop-nife && scoop install nife` |
| Nix flake | https://github.com/DauphinDM/nife (`flake.nix` + `flake.lock`) | `nix build github:DauphinDM/nife#nife` |
| Portable Windows ZIP | Release asset `nife-0.5.0-windows-x64.zip` (+ `.sha256`) | Extract and run `bin\nifec.exe` |

The signed repositories are built from each `DauphinDM/nife` release by the
`DauphinDM/nife-packages` workflow (`workflow_dispatch` + daily schedule). The
public key and fingerprint are served from the Pages root. Source copies of the
index repositories live under this directory and are excluded from the release
source tarball so checksums never become self-referential.

Verified from the live Pages URLs in containers: Debian stable (apt with
`signed-by`), Fedora (dnf with package + repo signatures), and Arch
(`pacman-key` + `SigLevel = Required DatabaseRequired`) all installed `nife`,
ran `nifec --version` -> `nifec 0.5.0`, and compiled samples. The Homebrew tap
was installed/tested in a Homebrew 4.6.20 container, and the portable Windows
ZIP was extracted and run under Wine.

## Official index submissions

- **winget-pkgs**: PR https://github.com/microsoft/winget-pkgs/pull/511013 is
  open with manifests under `manifests/d/DauphinDM/Nife/0.5.0/`. It is currently
  labelled `Needs-CLA`; the repository owner must reply to the Microsoft CLA bot
  (and complete the CLA) before validation can merge it.
- **Scoop Extras**: package request https://github.com/ScoopInstaller/Extras/issues/19858
  and PR https://github.com/ScoopInstaller/Extras/pull/19859 are open. Nife was
  published on 2026-12-18 and currently has 0 stars/forks, below the Extras
  bucket's 100-star/50-fork guideline, so maintainers may decline; the custom
  Scoop bucket works now.
- **Homebrew core**: not submitted. `brew audit --strict` on the formula fails
  with `Formula nife contains non-standard SPDX licenses: ["LicenseRef-Nife"]`,
  and there is no LICENSE file/notability record; the Homebrew tap is live.
- **nixpkgs**: not submitted. Nixpkgs requires valid `meta.license` metadata and
  rejects unfree packages; no LICENSE has been chosen. The flake is installable
  from GitHub today.
- **Chocolatey**: `packaging/chocolatey/` contains the nuspec and install/uninstall
  scripts pinned to the portable ZIP; pushing to the community repository needs a
  Chocolatey account/API key.
- **AUR**: `packaging/aur/nife/` and `packaging/aur/nife-git/` are prepared and
  tested, but upload is on hold while the user cannot register an AUR account. The
  release workflow will publish when `AUR_SSH_PRIVATE_KEY` is configured and the
  AUR repositories exist.

## Signing key

`Nife Package Signing <53043033+DauphinDM@users.noreply.github.com>`
(`6956B753A5C1751DA32C42AB6CB270459AF64E01`). The private key is stored in the
local protected backup (`~/.config/nife/nife-packages-private.asc`, mode 600)
and in the `NIFE_GPG_PRIVATE_KEY` Actions secret of `DauphinDM/nife-packages`.
To rotate: generate a new key, update that secret, replace
`site-src/nife-packages.asc` + `site-src/fingerprint.txt` in the index repo and
the fingerprint in the root README, then rerun the publish workflow.
