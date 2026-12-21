# Nife release guide

## Project release configuration

- Version source: root `VERSION` (currently `0.8.1`). It is the base version for both channels; nightly builds do not append a version suffix or change `VERSION`.
- Changelog source: root `CHANGELOG.md`; `packaging/release_notes.py <tag>` extracts the matching `## [<version>]` section for GitHub release notes. Every stable release must have a non-empty section; nightly release notes extract `## [Unreleased]` and use a fallback notice if that section is missing or empty.
- Branch model: `main` is stable; stable code advances only for releases, plus workflow-only commits needed to host `.github/workflows/nightly.yml` for scheduled runs (without changing stable code or `VERSION`). `development` is the long-lived integration branch. Specialists create short-lived local `dev/<topic>` branches from `development` (Git disallows `development/<topic>` alongside `development`), merge verified changes into `development`, and remove merged temporary branches. Normal pushes go to `development` only.
- Default release branch: `main`; promote verified, clean, frozen `development` to `main` by fast-forward only before tagging (see Release procedure).
- Release channels:
  - **Stable** (`main`): immutable annotated `v<VERSION>` tags (message `Nife <VERSION>`, for example `v0.8.1` / `Nife 0.8.1`) published by `.github/workflows/release.yml` (`Release`). Triggers: pushing any `v*` tag, or `workflow_dispatch` with input `tag`. Stable release types are stable semver releases only; there is no beta/alpha/RC semver tag. The tag commit must have `VERSION` matching the tag.
  - **Nightly** (`development`): rolling lightweight `nightly` tag force-moved to the exact `development` commit built by `.github/workflows/nightly.yml` (`Nightly`). Triggers: daily schedule at `17 3 * * *` UTC and `workflow_dispatch`. Publishes a GitHub prerelease titled `Nife nightly <YYYYMMDD>`, never marked latest, using root `VERSION` as its base version. Nightlies never publish AUR packages, update package indexes, or move stable `v*` tags.
- Release automation: `.github/workflows/release.yml` (`Release`) for stable tags; `.github/workflows/nightly.yml` (`Nightly`) for the nightly channel.

## Stable workflow jobs

1. `linux`: builds portable Linux tarball, source tarball, `.deb`, and compiler AppImage; tests the Linux Installation Manager helper and builds `NifeInstallationManager-<VERSION>-x86_64.AppImage`; runs `tests/libraries.py` and WebFrame checks from the portable toolchain; verifies `packaging/aur` has no checksum diff; uploads both AppImages and other Linux assets.
2. `rpm`: builds the RPM from the source tarball and uploads `rpm-artifact`.
3. `arch`: builds the Arch package from source with `makepkg` and verifies the AUR checksum diff is clean; uploads `arch-artifact`.
4. `windows`: builds the legacy offline `NifeInstaller.exe`, runs its Wine CLI/GUI checks, builds the portable ZIP, builds `NifeInstallationManager.exe` plus `NifeInstallationManagerSetup.exe`, runs Wine manager/setup lifecycle checks, and uploads the legacy installer/ZIP plus manager setup.
5. `release`: downloads all artifacts, extracts the matching `CHANGELOG.md` section with `packaging/release_notes.py` (plus a compare link), and creates or updates the GitHub release notes and assets for the tag (`gh release create --notes-file` or `gh release edit --notes-file` + `gh release upload --clobber`).
6. `aur-publish`: on tag-push events only, publishes `packaging/aur/nife` and `packaging/aur/nife-git` to AUR when `AUR_SSH_PRIVATE_KEY` is configured; otherwise it prints a skip message and exits successfully.

AUR publication is currently on hold. Do not configure `AUR_SSH_PRIVATE_KEY` or publish AUR package updates while that hold is in effect.

## Nightly workflow jobs

1. `prepare`: checks out `development` (`fetch-depth: 0`) and records the exact commit SHA, UTC date (`YYYYMMDD`), and base `VERSION` as job outputs.
2. `linux`: needs `prepare`, checks out that exact commit, builds the portable tarball, source tarball, `.deb`, and compiler AppImage with `python3 packaging/build_linux.py --format tarball,src,deb,appimage --no-containers`, builds/tests the Linux Installation Manager helper and AppImage, runs `tests/libraries.py` and `tests/webframe.py --mode pack,abi,runtime --require-runtime` from the portable toolchain, and uploads both AppImages and `linux-artifacts`. It does not update AUR metadata or verify an AUR checksum diff.
3. `rpm`: needs `prepare` and `linux`, checks out the exact commit, builds the RPM from the source tarball, and uploads `rpm-artifact`.
4. `arch`: needs `prepare`, checks out the exact commit in the Arch container, and builds the source and Arch package with `--update-aur-checksum` in the ephemeral workspace only (because the development tree can differ from the committed stable AUR checksum); it does not verify or publish the AUR diff and uploads `arch-artifact`.
5. `windows`: needs `prepare`, checks out the exact commit, builds/tests legacy `NifeInstaller.exe` and its portable ZIP, builds the Windows Installation Manager and setup, runs manager/setup lifecycle tests under Wine, and uploads `NifeInstallationManagerSetup.exe` with existing Windows assets.
6. `publish`: needs `prepare`, `linux`, `rpm`, `arch`, and `windows`; checks out the exact commit, downloads all artifacts, and generates notes with the nightly channel warning, UTC date, base `VERSION`, full commit link, compare link to the last reachable stable `v*` tag, the `[Unreleased]` changelog section (with a fallback), and recent commits. Only `publish` gets `contents: write` (workflow default is `contents: read`; build/test checkouts disable persisted credentials). For an existing `nightly` release, it captures current remote asset names through a checked `gh release view`, uploads replacements with `--clobber` first, prunes only stale remote asset names not present in the new asset set, edits title/notes with `--prerelease --latest=false --verify-tag`, and force-updates the rolling lightweight `nightly` tag last (`git tag -f nightly <sha>` and `git push --force origin refs/tags/nightly`). For a missing release, it pushes the rolling tag first and creates the `nightly` prerelease with `--prerelease --latest=false --verify-tag`; if creation fails, it deletes the just-pushed remote tag best-effort and exits nonzero. There is no nightly AUR job.

## Nightly channel

Nightly builds provide unpinned preview artifacts from the latest `development` commit. One `prepare` run pins the commit SHA, and every build and publish job checks out that same SHA. GitHub schedule events run workflow definitions from the default branch, so `.github/workflows/nightly.yml` must be present on `main` for the daily schedule to fire. Promote a workflow-only commit adding or updating `nightly.yml` to `main` without changing stable code or root `VERSION`, then merge `main` back into `development` so future stable promotion remains fast-forwardable. Manual dispatch uses the same workflow:

- `gh workflow run Nightly`
- `gh run list --workflow Nightly --limit 5`
- `gh run watch <run-id>`

Concurrency group `nightly` uses `cancel-in-progress: false`, so an in-progress nightly is not cancelled by a later trigger. Each run replaces the assets on the rolling `nightly` GitHub prerelease (title `Nife nightly <YYYYMMDD>`). The `nightly` tag is intentionally mutable and lightweight; stable annotated `v*` tags remain immutable. Nightly artifacts use base `VERSION` in their names and installed metadata, do not invent a nightly semver suffix, do not modify `VERSION` or `CHANGELOG.md`, never mark the nightly release as latest, never publish AUR, and never update package repositories or indexes. The AUR hold above remains in effect.

Verify a nightly before claiming it exists:

- Confirm the `Nightly` workflow run succeeded and its `prepare` job output has the exact `development` commit, UTC date, and base version.
- Confirm `git ls-remote --tags origin refs/tags/nightly` points at that exact commit and that stable `v*` tags are unchanged.
- Confirm `gh release view nightly --json tagName,isPrerelease,assets,url` reports `isPrerelease: true` and assets covering the Linux tarball, source tarball, `.deb`, compiler AppImage, Installation Manager AppImage, RPM, Arch package, `NifeInstaller.exe`, `NifeInstallationManagerSetup.exe`, and Windows portable ZIP plus `.sha256`.
- Confirm the latest non-prerelease release remains stable (`gh api repos/{owner}/{repo}/releases/latest --jq .tag_name` returns a `v*` tag), and confirm no AUR or package-index publication ran.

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
   - `python3 packaging/linux/build_manager.py --build-dir build-manager` and `python3 tests/installation_manager_linux.py --lib build-manager/share/nife/native/linux-x64/libnifeinstall.so`.
   - `python3 packaging/windows/build_manager.py` and `python3 tests/windows_manager.py --manager dist/windows/NifeInstallationManager.exe --setup dist/windows/NifeInstallationManagerSetup.exe`.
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
   Expected assets include the Linux tarball, source tarball, `.deb`, compiler AppImage, Installation Manager AppImage, RPM, Arch package, `NifeInstaller.exe`, `NifeInstallationManagerSetup.exe`, and Windows portable ZIP plus its `.sha256`.
9. After the release is verified, start the next development cycle at the exact released `main` commit with a fast-forward-only sync of `development`:
   - `git switch development`
   - `git merge --ff-only main`
   - Confirm `git rev-parse development main` reports the same release commit, then `git push origin development`
   This is the safe fast-forward equivalent of recreating `development`. If `development` has new work or cannot fast-forward to the released `main` commit, do not delete or reset it; stop and resolve the divergence first.
10. If the workflow fails on transient infrastructure with the tag unchanged, rerun it for that same tag with `gh workflow run Release -f tag=v<VERSION>` (`workflow_dispatch` skips `aur-publish`). If a source fix is required before any release is published, bump `VERSION` to a new patch version and release that commit instead; never move a tag once a GitHub release has been published, and do not create duplicate tags or releases.

## Verification rules

- Do not claim a stable release exists until the remote tag, successful Release workflow, GitHub release, and expected assets are verified. Do not claim a nightly exists until the remote `nightly` tag, successful Nightly workflow, prerelease metadata, and expected assets are verified as described in Nightly channel.
- Keep `v0.5.0`, `v0.6.0`, `v0.6.1`, `v0.6.2`, `v0.7.0`, `v0.8.0`, and all previously published stable tags/releases untouched; each stable release adds a new annotated `v*` tag. The rolling lightweight `nightly` tag and `nightly` prerelease are the only release objects updated in place.
- Stable code on `main` advances only for release commits, promoted by fast-forward from verified, clean, frozen `development`; a workflow-only commit that adds or updates `.github/workflows/nightly.yml` may also be promoted to `main` for schedule events without changing stable code or `VERSION` and must be merged back into `development`. Normal pushes go to `development` only.
- `main` and stable tag commits must match; rerun checks rather than moving a published stable tag. Nightly is a mutable preview channel and must never be presented as stable or latest.
