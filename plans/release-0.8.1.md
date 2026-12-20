# Release 0.8.1

## Goal

Prepare the pending Nife release as patch version 0.8.1 under 0.x, covering pass 73 loop/vector and fast-return optimizations plus the fair `bytescopy` oracle, structs M3.3 payload enums/binding patterns/match expressions (diagnostics `E0426`–`E0434`, retired `E0425`, internal `MEMORY`/by-reference class ABI), `Arena` plus 43 libraries in 8 groups, memory roadmaps/baseline fixtures, the changelog/release-notes pipeline, and M3.3 tests/review/docs, with Linux/Nix/Windows packages, an 8-release Windows installer catalog (0.8.1 latest + 0.8.0/0.7.0/0.6.2/0.6.1/0.6.0 granular + 0.5.0/0.4.0 bundles), and unchanged AUR hold. Slower semantic versioning: patch releases stay under 0.x; 0.9.0 is reserved for a later major milestone, and 1.0.0 for a stable API.

## Findings

- `release-0.8.1` at `d16c01a` contains the previous release-prep commit `e1e7c02` plus follow-up docs/CI updates; current release metadata still uses the rejected version string and must be retargeted to patch 0.8.1.
- Current release metadata, docs, packaging, AUR stable recipe, installer help text, and the release plan reference the rejected version. Windows installer already has `0.8.0` (`31d4d92`) in `PREVIOUS_RELEASES` and 8-row dense sidebar support; tests use dynamic `LATEST_VERSION` and cover 0.8.0 lifecycle.
- Keep 0.8.0 as a legacy granular catalog release while 0.8.1 is latest.

## Steps

1. Rename the release plan to `plans/release-0.8.1.md` and update goal/version text for the patch-release policy.
2. Replace current release-facing references with 0.8.1: `VERSION`, `CHANGELOG.md` heading/links, `README.md`, `RELEASE_GUIDE.md`, `packaging/README.md`, `packaging/linux/README.md`, `packaging/windows/README.md`, `examples/README.md`, `tests/README.md`, Debian/RPM changelogs, AUR stable `PKGBUILD`/`.SRCINFO`, and installer usage strings. Keep 0.8.0 legacy catalog row/lifecycle.
3. Verify `python3 packaging/release_notes.py v0.8.1` is non-empty and no stale rejected-version references remain; the only allowed mention is the version-policy note in the plan.
4. Configure/build Release in `/tmp/opencode/nife-release-081-build` with `BUILD_TESTING=ON`; verify `nifec --version` is `nifec 0.8.1`; run `tests/libraries.py --no-windows`.
5. Build the 8-release Windows installer, run Wine CLI (`--no-gui`) and GUI (`--require-gui`) tests with screenshots in `/tmp/opencode/nife-release-081-screens`, and build the portable Windows ZIP.
6. Refresh the source tarball/AUR checksum from the final tree; verify checksum matches `PKGBUILD`/`.SRCINFO`.
7. Commit all release-preparation changes on `release-0.8.1` with `chore: prepare 0.8.1 release`; do not tag, push, or run the release workflow.

## Result

- Local verification:
  - Release configure/build in `/tmp/opencode/nife-release-081-build` with `BUILD_TESTING=ON` passed; `nifec --version` reports `nifec 0.8.1`.
  - `python3 packaging/release_notes.py v0.8.1` prints the non-empty 0.8.1 section (3002 bytes); `rg` finds no stale rejected-version references outside the intentional policy note in this plan.
  - `python3 tests/libraries.py --nifec /tmp/opencode/nife-release-081-build/nifec --no-windows` passed: 43 libraries, 8 groups, `Str.ToBuffer` and examples.
  - Windows installer built with 8 releases (286 components, 670 files): 0.8.1 latest, 0.8.0/0.7.0/0.6.2/0.6.1/0.6.0 granular, 0.5.0/0.4.0 bundles; dense 60px/52px sidebar keeps all 8 rows above the footer.
  - `tests/windows_installer.py --no-gui` passed all CLI/catalog/legacy lifecycle checks including 0.8.0; `--require-gui` passed the isolated Xvfb picker and 0.4.0 legacy UI checks, with screenshots in `/tmp/opencode/nife-release-081-screens`.
  - `build_portable.py --installer dist/windows/NifeInstaller.exe` built `dist/windows/nife-0.8.1-windows-x64.zip` (1466759 bytes, 118 files) and its `.sha256`.
  - Source tarball/AUR checksum refreshed from the final tree with `python3 packaging/build_linux.py --format src --update-aur-checksum`; `PKGBUILD`/`.SRCINFO` checksum matches the rebuilt source tar.
- Commit: `5e6571b` on `feature/library-catalog` and `main`; annotated tag `v0.8.1` object `7b5147fb1f2c23b5eb6ac6c74cadff7604298579` -> commit `5e6571b4b321ce5fbab3dcd511a69902ae300ffb`.
- Final verification: release build `nifec 0.8.1`; full non-GPU CTest 16/16 passed (939.29 s; integration 319.12 s, applications 493.09 s under raised 600/900 s Wine timeouts); Linux packaging all (portable, source tar `f9e9238da532d1f2edeca068e44976f9f6b19879022814a3cdca238ecd2fb2b6`, Arch, Debian, RPM, AppImage, Nix flake evaluation); Windows installer/portable + Wine CLI/GUI passed on identical tree; AUR checksum matched source tar and prior tags untouched.
- Release workflow `50614453093` succeeded all 6 jobs (`linux`, `windows`, `arch`, `rpm`, `release`, `aur-publish` skipped without `AUR_SSH_PRIVATE_KEY`); 9 assets published at https://github.com/DauphinDM/nife/releases/tag/v0.8.1; release body was populated from the curated `CHANGELOG.md` section; `v0.5.0`, `v0.6.0`, `v0.6.1`, `v0.6.2`, `v0.7.0`, and `v0.8.0` tags remain untouched.
