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

- Local checks: full non-GPU CTest 15/15 (895.97 s) with 0.8.0 + WP3; Linux packages all + Nix build; Windows installer with 7 versions (0.8.0 latest, 0.7.0/0.6.2/0.6.1/0.6.0 granular, 0.5.0/0.4.0 bundles) with compact sidebar layout; portable ZIP + checksum; Wine CLI/GUI tests passed; AUR checksum refreshed to final tree.
- Remote release/tag verification pending.
