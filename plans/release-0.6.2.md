# Release 0.6.2

## Goal

Publish Nife 0.6.2 covering passes 63-68 (two-slot allocator + uninitialized buffers, R15 loop register, canonical/relative loop bounds, JSON scanners, hardware Math/float codegen, string-literal folding, Endian bswap/inline bounds, CSV single-load pair scan, Rust parity harness) with Linux/Nix/Windows packages and unchanged AUR hold.

## Steps

1. Bump VERSION and release-facing docs/package metadata 0.6.1 -> 0.6.2; add Debian/RPM changelog entries; update AUR pkgver/source URL.
2. Windows installer catalog: add 0.6.1 (`8464a5c`) legacy granular release alongside 0.6.0/0.5.0/0.4.0; update CLI/GUI tests for 5 releases (Tab count/sidebar click); docs.
3. Reconfigure Release build (`nifec --version` = nifec 0.6.2); run full non-GPU CTest.
4. Package Linux all with updated AUR checksum, Nix build, Windows installer, portable ZIP, Wine CLI/GUI tests.
5. Commit release prep, push feature and main, verify tag v0.6.2 absent, create annotated tag `v0.6.2` (`Nife 0.6.2`), push, watch Release workflow, verify all jobs + 9 assets + AUR skip; keep prior tags untouched.

## Result

- Prepared `3d6ce3b`, pushed both branches, annotated tag `v0.6.2` -> `12ab627eceaf002718b986f18c1dd86bc2abbf50` (commit `3d6ce3b`).
- Local checks: full non-GPU CTest 10/10; Linux/Nix packaging; Windows installer with 5 releases (0.6.2 latest, 0.6.1/0.6.0 granular legacy, 0.5.0/0.4.0 bundles), portable ZIP, Wine CLI/GUI tests passed; AUR checksum `45fc1cf8...` matched rebuilt source tar.
- Release workflow `50548970898` succeeded all 6 jobs (arch, windows, linux, rpm, release, aur-publish skip); 9 assets published at https://github.com/DauphinDM/nife/releases/tag/v0.6.2; `v0.5.0`/`v0.6.0`/`v0.6.1` untouched.
