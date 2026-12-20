# Release 0.8.0

## Goal

Publish Nife 0.8.0 covering Rust-gap phases 1-2 plus 64-bit magic division/expression-temp fixes, non-loop register placement and Sort radix cleanup, value-struct milestones M2a (internal by-value ABI), M2b (numeric-only C ABI exports/extern interop), M3.1 (methods/`this`), and M3.2 (C-like enums with exhaustive `match`), with Linux/Nix/Windows packages, a 7-release Windows installer catalog (0.8.0 latest + 0.7.0/0.6.2/0.6.1/0.6.0 granular + 0.5.0/0.4.0 bundles), and unchanged AUR hold.

## Steps

1. Bump VERSION and release-facing docs/package metadata 0.7.0 -> 0.8.0; add Debian/RPM changelog entries; update AUR pkgver/source URL and Windows installer previous releases with `0.7.0` (`799991c`).
2. Update Windows installer CLI/GUI tests and docs for seven releases, including granular 0.7.0 lifecycle and sidebar/tab changes.
3. Reconfigure Release build (`nifec --version` = nifec 0.8.0); run full non-GPU CTest (15/15).
4. Package Linux all with updated AUR checksum, Nix build, Windows installer, portable ZIP, Wine CLI/GUI tests.
5. Commit release prep, push feature and main, verify tag v0.8.0 absent, create annotated tag `v0.8.0` (`Nife 0.8.0`), push, watch Release workflow, verify all jobs + 9 assets + AUR skip; keep prior tags untouched.

## Result

- Prepared `31d4d92`, pushed both branches, annotated tag `v0.8.0` -> `0bf39a78ff5496005532e58499f660b1497809bb` (commit `31d4d92`).
- Local checks: full non-GPU CTest 15/15 (895.97 s); Linux packages all + Nix build; AUR checksum `ee8e8edaa2e0723b1a5e600fe2d30b65f6e3096290ef68b10c9f9aeb2a2577ba` matched rebuilt source tar; Windows installer with 7 versions (0.8.0 latest, 0.7.0/0.6.2/0.6.1/0.6.0 granular, 0.5.0/0.4.0 bundles) and compact 7-row sidebar, portable ZIP + checksum, Wine CLI/GUI tests passed.
- Release workflow `50590883548` succeeded all 6 jobs (arch, windows, linux, rpm, release, aur-publish skipped without `AUR_SSH_PRIVATE_KEY`); 9 assets published at https://github.com/DauphinDM/nife/releases/tag/v0.8.0; `v0.5.0`/`v0.6.0`/`v0.6.1`/`v0.6.2`/`v0.7.0` untouched.
