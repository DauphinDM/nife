# Release 0.8.4

## Goal

Prepare the pending Nife stable release as patch version **0.8.4** under the 0.x policy (0.9.0 reserved for a later major milestone, 1.0.0 for a stable API). The release includes language features landed since 0.8.3 (inline constant expressions in const generic arguments, structural equality for Copy fixed arrays and Copy aggregates, user-defined equality operators for array elements, and conditional expressions for Copy aggregates) plus the README rewrite in project voice and the updated Windows installer catalog (0.8.4 latest plus 0.8.3/0.8.1/0.8.0/0.7.0/0.6.2/0.6.1/0.6.0/0.5.0/0.4.0).

## Steps

1. Update `VERSION` to `0.8.4`; move `CHANGELOG.md` `[Unreleased]` to `[0.8.4] - 2026-12-30` and add compare links.
2. Update release-facing version references and artifacts: `README.md`, `RELEASE_GUIDE.md`, `packaging/README.md`, `packaging/linux/README.md`, `packaging/windows/README.md`, `examples/README.md`, `examples/webframe/tauri-vanilla/README.md`, `tests/README.md`, `tools/webframe/{README.md,main.cpp}`, Debian/RPM changelogs, AUR stable recipe, and installer usage text.
3. Add `0.8.3` (`1488d38`) to the Windows installer legacy catalog, tighten the ultra-dense sidebar layout for ten releases, and extend `tests/windows_installer.py` for the 0.8.3 catalog/lifecycle/native helpers and ten-row GUI tab count.
4. Refresh the source tarball/AUR checksum from the final tree with `python3 packaging/build_linux.py --format src --update-aur-checksum`; verify `packaging/release_notes.py v0.8.4` is non-empty.
5. Freeze clean `development`, run the release verification commands in `RELEASE_GUIDE.md`, then promote frozen `development` to `main` by fast-forward, tag annotated `v0.8.4` (`Nife 0.8.4`), push, watch the Release workflow, verify assets, and sync `development` to the released `main` commit.

## Notes

- AUR publication remains on hold; `AUR_SSH_PRIVATE_KEY` stays unconfigured.
- Stable tags/releases through `v0.8.3` remain untouched; only `nightly` is mutable. The orphaned `0.8.2` tag is not part of the installer catalog.
- Local verification results and workflow status are recorded in the release report; if a required local tool (e.g. GUI Xvfb/xdotool or Nix) is unavailable, document the limitation and rely on the Release workflow jobs only after they pass.
