# Package indexes and repositories

Nife publishes package metadata through several independent indexes:

- Signed self-hosted repositories: https://dauphindm.github.io/nife-packages/
  (apt, dnf/rpm, pacman) backed by `DauphinDM/nife-packages` and the dedicated
  `Nife Package Signing` GPG key.
- Homebrew tap: `DauphinDM/homebrew-nife` (`brew tap DauphinDM/nife`).
- Scoop bucket: `DauphinDM/scoop-nife` (`scoop bucket add nife ...`).
- winget manifests under `packaging/winget/` and Chocolatey package under
  `packaging/chocolatey/` (Chocolatey publish needs an API key).
- Nix flake at the repository root (pinned by `flake.lock`).
- AUR packages remain staged in `packaging/aur/` and are not uploaded because
  AUR account registration is on hold.

Source copies of the standalone tap/bucket/index repositories live under this
directory so they are versioned with Nife; the standalone repositories receive
matching files and commits.
