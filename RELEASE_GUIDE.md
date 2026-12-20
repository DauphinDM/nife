# Nife release guide

## Project release configuration

- Version source: root `VERSION` (currently `0.8.1`).
- Changelog source: root `CHANGELOG.md`; `packaging/release_notes.py <tag>` extracts the matching `## [<version>]` section for GitHub release notes. Every release must have a non-empty section.
- Branch model: `main` is stable and advances only for releases; `development` is the long-lived integration branch. Specialists create short-lived local `dev/<topic>` branches from `development` (Git disallows `development/<topic>` alongside `development`), merge verified changes into `development`, and remove merged temporary branches. Normal pushes go to `development` only.
- Default release branch: `main`; promote verified, clean, frozen `development` to `main` by fast-forward only before tagging (see Release procedure).
- Tag format: annotated `v<VERSION>` tag with message `Nife <VERSION>` (for example `v0.8.1` / `Nife 0.8.1`).
- Tag commit requirement: the tag must point at the commit whose `VERSION` matches the tag.
- Release automation: `.github/workflows/release.yml` (workflow name `Release`).
- Triggers: pushing any `v*` tag, or `workflow_dispatch` with input `tag`.
- Supported release type: stable releases only. There is no beta/alpha/RC or pre-release channel in the workflow.

## Workflow jobs

1. `linux`: builds portable Linux tarball, source tarball, `.deb`, and AppImage; runs `tests/libraries.py` from the portable toolchain; verifies `packaging/aur` has no checksum diff; uploads `linux-artifacts`.
2. `rpm`: builds the RPM from the source tarball and uploads `rpm-artifact`.
3. `arch`: builds the Arch package from source with `makepkg` and verifies the AUR checksum diff is clean; uploads `arch-artifact`.
4. `windows`: builds `NifeInstaller.exe`, runs the Wine CLI/GUI installer tests, builds the portable Windows zip, and uploads `windows-artifact`.
5. `release`: downloads all artifacts, extracts the matching `CHANGELOG.md` section with `packaging/release_notes.py` (plus a compare link), and creates or updates the GitHub release notes and assets for the tag (`gh release create --notes-file` or `gh release edit --notes-file` + `gh release upload --clobber`).
6. `aur-publish`: on tag-push events only, publishes `packaging/aur/nife` and `packaging/aur/nife-git` to AUR when `AUR_SSH_PRIVATE_KEY` is configured; otherwise it prints a skip message and exits successfully.

AUR publication is currently on hold. Do not configure `AUR_SSH_PRIVATE_KEY` or publish AUR package updates while that hold is in effect.

## Release procedure

1. Prepare the release metadata on a short-lived `dev/<topic>` branch, merge it into `development`, and push `development`. Confirm `VERSION`, `CHANGELOG.md` (move the release section from `[Unreleased]` to `[<version>] - <date>`), `README.md`, `packaging/README.md`, and release-facing docs describe the new version and `packaging/aur/nife/PKGBUILD`/`.SRCINFO` checksum matches the source tarball built from the final tree. Verify `python3 packaging/release_notes.py v<VERSION>` prints the non-empty release section.
2. Verify `development` is clean and frozen: the working tree has no uncommitted changes, the release commit is the tip of `development`, and local `development` matches `origin/development` (`git status --short --branch`, `git rev-parse development origin/development`). Do not add changes to `development` while promoting the release; restart verification and promotion if the frozen commit changes.
3. Run the full local verification on frozen `development` before promoting it to `main`:
   - Release build and non-GPU CTest (`ctest --test-dir build --output-on-failure -E '^(opengl|vulkan)$'`).
   - `python3 packaging/build_linux.py --format all --update-aur-checksum`.
   - `python3 packaging/build_linux.py --format nix --nix-build`.
   - `python3 packaging/windows/build_installer.py`.
   - `env -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u DISPLAY python3 packaging/windows/build_portable.py --installer dist/windows/NifeInstaller.exe`.
   - `env -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u DISPLAY python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe --require-gui`.
4. Confirm the intended version is not already tagged locally or remotely (`git rev-parse -q --verify refs/tags/v<VERSION>` and `git ls-remote --tags origin v<VERSION>`).
5. Promote frozen `development` to `main` by fast-forward only and push `main`:
   - `git switch main`
   - `git merge --ff-only development`
   - `git push origin main`
   - Confirm `git rev-parse main development origin/main` reports the same release commit. If the merge is not a fast-forward, stop; do not force or create a merge commit.
6. Create the annotated tag at the final `main` commit and push it:
   - `git tag -a v<VERSION> -m "Nife <VERSION>"`
   - `git push origin v<VERSION>`
7. Watch the Release workflow until all jobs finish:
   - `gh run list --workflow Release --limit 5`
   - `gh run watch <run-id>`
8. Verify the published release and assets:
   - `git ls-remote --tags origin v<VERSION>`
   - `gh release view v<VERSION>`
   - `gh release view v<VERSION> --json tagName,isPrerelease,assets,url`
   Expected assets include the Linux tarball, source tarball, `.deb`, AppImage, RPM, Arch package, `NifeInstaller.exe`, and Windows portable zip plus its `.sha256`.
9. After the release is verified, start the next development cycle at the exact released `main` commit with a fast-forward-only sync of `development`:
   - `git switch development`
   - `git merge --ff-only main`
   - Confirm `git rev-parse development main` reports the same release commit, then `git push origin development`
   This is the safe fast-forward equivalent of recreating `development`. If `development` has new work or cannot fast-forward to the released `main` commit, do not delete or reset it; stop and resolve the divergence first.
10. If the workflow fails on transient infrastructure with the tag unchanged, rerun it for that same tag with `gh workflow run Release -f tag=v<VERSION>` (`workflow_dispatch` skips `aur-publish`). If a source fix is required before any release is published, bump `VERSION` to a new patch version and release that commit instead; never move a tag once a GitHub release has been published, and do not create duplicate tags or releases.

## Verification rules

- Do not claim a release exists until the remote tag, successful Release workflow, GitHub release, and expected assets are verified.
- Keep `v0.5.0`, `v0.6.0`, `v0.6.1`, `v0.6.2`, `v0.7.0`, `v0.8.0`, and all previously published tags/releases untouched; each release adds a new tag.
- Only release commits advance `main`, promoted by fast-forward from verified, clean, frozen `development`; normal pushes go to `development` only.
- `main` and tag commits must match; rerun checks rather than moving a published tag.
