# Release 0.9.0

## Goal

Prepare Nife 0.9.0 covering pass 73 loop/vector and fast-return optimizations plus the fair `bytescopy` oracle, structs M3.3 payload enums/binding patterns/match expressions (diagnostics `E0426`–`E0434`, retired `E0425`, internal `MEMORY`/by-reference class ABI), `Arena` plus 43 libraries in 8 groups, memory roadmaps/baseline fixtures, the changelog/release-notes pipeline, and M3.3 tests/review/docs, with Linux/Nix/Windows packages, an 8-release Windows installer catalog (0.9.0 latest + 0.8.0/0.7.0/0.6.2/0.6.1/0.6.0 granular + 0.5.0/0.4.0 bundles), and unchanged AUR hold.

## Findings

- `release-0.9.0` at `a690c94` is `feature/library-catalog` plus all 0.9.0 work; `VERSION` still `0.8.0`.
- `CHANGELOG.md` has the 0.9.0 notes under `[Unreleased]`; links still point `v0.8.0...HEAD`.
- `packaging/windows/installer.cpp` compact release sidebar (`> 6` releases, pitch 68/height 58) puts an eighth row at y 620–678, overlapping the footer line at y 636 and footer text at 646–682.
- `PREVIOUS_RELEASES` lacks 0.8.0 (`31d4d92`); `tests/windows_installer.py` expects 7 releases; AUR metadata is 0.8.0 with the 0.8.0 checksum.
- The server restart wiped `/tmp/opencode`; the worktree was recreated from existing branch `release-0.9.0` at `a690c94` (no edits lost).

## Steps

1. Bump `VERSION` and release-facing metadata/docs 0.8.0 -> 0.9.0: Debian/RPM changelogs, AUR stable `PKGBUILD`/`.SRCINFO`, READMEs, release guide, installer usage strings. Keep `nife-git` unchanged.
2. Fold `[Unreleased]` into `## [0.9.0] - 2026-12-20`, leave an empty `[Unreleased]`, update compare links, and verify `python3 packaging/release_notes.py v0.9.0` is non-empty.
3. Add 0.8.0 (`31d4d92`) to the Windows installer previous releases; fit 8 sidebar rows above the footer with compact row sizing; update installer docs/tests and add granular 0.8.0 CLI lifecycle coverage.
4. Rebuild the source tarball and refresh AUR `PKGBUILD`/`.SRCINFO` checksum from the final tree.
5. Configure/build Release in `/tmp/opencode/nife-release-090-build` with `BUILD_TESTING=ON`; verify `nifec --version` is `nifec 0.9.0`.
6. Build Windows installer and run Wine CLI tests (`--no-gui`) and GUI tests (`--require-gui`) when Xvfb/xdotool/ImageMagick are available; run `tests/libraries.py --nifec <build>/nifec --no-windows`.
7. Commit release preparation on `release-0.9.0` with Conventional Commits; do not tag, push, or run the release workflow.

## Result

- Local checks:
  - Release configure/build in `/tmp/opencode/nife-release-090-build` with `BUILD_TESTING=ON` passed; `nifec --version` reports `nifec 0.9.0`.
  - `python3 packaging/release_notes.py v0.9.0` prints the non-empty 0.9.0 section.
  - `python3 tests/libraries.py --nifec /tmp/opencode/nife-release-090-build/nifec --no-windows` passed: 43 libraries, 8 groups, `Str.ToBuffer` and examples.
  - Windows installer built with 8 releases (286 components, 670 files): 0.9.0 latest, 0.8.0/0.7.0/0.6.2/0.6.1/0.6.0 granular, 0.5.0/0.4.0 bundles. Dense 60px/52px sidebar keeps all 8 rows above the footer.
  - `tests/windows_installer.py --no-gui` passed all CLI/catalog/legacy lifecycle checks including 0.8.0; `--require-gui` passed the isolated Xvfb picker and 0.4.0 legacy UI checks, with screenshots in `/tmp/opencode/nife-release-090-screens`.
  - Source tarball/AUR checksum refreshed from the final tree with `python3 packaging/build_linux.py --format src --update-aur-checksum`; `PKGBUILD`/`.SRCINFO` checksum matches the rebuilt source tar.
- Commit: release-prep commit on `release-0.9.0` (hash reported by conductor).
- Tag/push/Release workflow: pending conductor; no tags created here.
- Out-of-scope follow-ups: `examples/README.md` and `tests/README.md` still mention 0.8.0/7 releases; full CTest and final push/tag/workflow remain for the conductor.
