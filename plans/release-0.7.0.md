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

- Pending.
