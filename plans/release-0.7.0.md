# Release 0.7.0

## Goal

Publish Nife 0.7.0 covering value structs M1, pass 69 branch relaxation and static-linked `nifec`, and integrated review fixes (constructor/function lookup, private type visibility, builtin conflicts) with Linux/Nix/Windows packages, a 6-release Windows installer catalog (0.7.0 latest + 0.6.2/0.6.1/0.6.0 granular + 0.5.0/0.4.0 bundles), and unchanged AUR hold.

## Steps

1. Bump VERSION and release-facing docs/package metadata 0.6.2 -> 0.7.0; add Debian/RPM changelog entries; update AUR pkgver/source URL and Windows installer previous releases with `0.6.2` (`3d6ce3b`).
2. Update Windows installer CLI/GUI tests and docs for six releases, including granular 0.6.2 lifecycle and sidebar/tab changes.
3. Reconfigure Release build (`nifec --version` = nifec 0.7.0); run full non-GPU CTest (11/11).
4. Package Linux all with updated AUR checksum, Nix build, Windows installer, portable ZIP, Wine CLI/GUI tests.
5. Commit release prep, push feature and main, verify tag v0.7.0 absent, create annotated tag `v0.7.0` (`Nife 0.7.0`), push, watch Release workflow, verify all jobs + 9 assets + AUR skip; keep prior tags untouched.

## Result

- Prepared `799991c`, pushed both branches, annotated tag `v0.7.0` -> `bc919a76cd5c8805e3b4ea6f9d25cdb939e15423` (commit `799991c`).
- Local checks: full non-GPU CTest 11/11 (682.8 s); Linux packages all + Nix build; AUR checksum `64c52c4f4b7cd43ba9111084fe46c803da8ee18875263ea72094111b3d55a1ef` matched rebuilt source tar; Windows installer with 6 releases (0.7.0 latest, 0.6.2/0.6.1/0.6.0 granular, 0.5.0/0.4.0 bundles), portable ZIP + checksum, Wine CLI/GUI tests passed.
- Release workflow `50556527508` succeeded all 6 jobs (arch, windows, linux, rpm, release, aur-publish skipped without `AUR_SSH_PRIVATE_KEY`); 9 assets published at https://github.com/DauphinDM/nife/releases/tag/v0.7.0; `v0.5.0`/`v0.6.0`/`v0.6.1`/`v0.6.2` untouched.
