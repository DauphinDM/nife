# Release 0.6.1

## Goal

Publish Nife 0.6.1 covering passes 53-62 (native CSV/codecs/trim, codegen bounds/SIB/multiply, JSON compact, I64 two-digit, example/path optimizations, console formatting if kept) with Linux/Nix/Windows packages and unchanged AUR hold.

## Steps

1. Finish/commit/push passes 59-62 on `feature/library-catalog` and `main`.
2. Bump version `0.6.0` -> `0.6.1` in: `VERSION`, Debian changelog (new `0.6.1-1` stanza), RPM spec `Version`/changelog, AUR stable `PKGBUILD` `pkgver`/`.SRCINFO` (regenerate source URL/pkgver/checksum after packaging), README/examples/packaging/RELEASE_GUIDE/installer usage docs.
3. Windows installer catalog: add `0.6.0` legacy release (`3308ec1`) alongside `0.5.0`/`0.4.0` (or intentionally document if omitted); preserve granular lib components where feasible; update `tests/windows_installer.py` expectations and docs, run Wine CLI/GUI tests.
4. Reconfigure fresh Release build with new `VERSION`; run full non-GPU CTest 10/10; confirm `nifec --version` = `nifec 0.6.1`.
5. Run packaging builders with `--update-aur-checksum`; Nix build; Windows installer/portable + Wine tests; verify source tar checksum matches PKGBUILD/.SRCINFO and package/smoke checks.
6. Update RELEASE_GUIDE protection line for prior tags `v0.5.0`, `v0.6.0`; ensure README/package docs accurate (published release after verification; AUR hold unchanged/no secret).
7. Commit release prep, push both branches, verify tag `v0.6.1` absent, create annotated tag `v0.6.1` (`Nife 0.6.1`), push tag, watch Release workflow all jobs, verify 9 assets and AUR skip; optionally curated release notes matching actual commits.
