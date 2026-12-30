# Nife release guide

## Project release configuration

- Version source: root `VERSION` (currently `0.9.0`) is the base version for both channels. Nightly builds leave `VERSION` and tracked stable packaging metadata untouched, setting build-time `NIFE_BUILD_VERSION` / CMake cache `NIFE_BUILD_VERSION` to `<base>-nightly.<YYYYMMDD>` (validated as the root base or that nightly form with a real calendar date, including leap-year rules) for `nifec --version`, `nifeweb-pack --version`, artifact names, and package metadata. Default builds do not set it and keep stable `<base>` identity and artifact names unchanged.
- Changelog source: root `CHANGELOG.md`; `packaging/release_notes.py <tag>` extracts the matching `## [<version>]` section for GitHub release notes. Every stable release must have a non-empty section; nightly release notes extract `## [Unreleased]` and use a fallback notice if that section is missing or empty.
- Branch model: `main` is stable; stable code advances only for releases, plus workflow-only commits needed to host `.github/workflows/nightly.yml` for scheduled runs (without changing stable code or `VERSION`). `development` is the long-lived integration branch. Specialists create short-lived local `dev/<topic>` branches from `development` (Git disallows `development/<topic>` alongside `development`), merge verified changes into `development`, and remove merged temporary branches. Normal pushes go to `development` only.
- Default release branch: `main`; promote verified, clean, frozen `development` to `main` by fast-forward only before tagging (see Release procedure).
- Release channels:
  - **Stable** (`main`): immutable annotated `v<VERSION>` tags (message `Nife <VERSION>`, for example `v0.9.0` / `Nife 0.9.0`) published by `.github/workflows/release.yml` (`Release`). Triggers: pushing any `v*` tag, or `workflow_dispatch` with input `tag`. Stable release types are stable semver releases only; there is no beta/alpha/RC semver tag. The tag commit must have `VERSION` matching the tag.
  - **Nightly** (`development`): rolling lightweight `nightly` tag force-moved to the exact `development` commit built by `.github/workflows/nightly.yml` (`Nightly`). Triggers: daily schedule at `17 3 * * *` UTC and `workflow_dispatch`. Publishes a GitHub prerelease titled `Nife nightly <YYYYMMDD>`, never marked latest, using root `VERSION` as its base version and `<base>-nightly.<YYYYMMDD>` as the distinct nightly build version. Nightlies never publish AUR packages, update package indexes, or move stable `v*` tags.
- Release automation: `.github/workflows/release.yml` (`Release`) for stable tags; `.github/workflows/nightly.yml` (`Nightly`) for the nightly channel.

## Stable workflow jobs

1. `linux`: builds portable Linux tarball, source tarball, `.deb`, and compiler AppImage; runs `tests/libraries.py` and WebFrame checks from the portable toolchain; verifies `packaging/aur` has no checksum diff; uploads the compiler AppImage and other Linux assets.
2. `rpm`: builds the RPM from the source tarball and uploads `rpm-artifact`.
3. `arch`: builds the Arch package from source with `makepkg` and verifies the AUR checksum diff is clean; uploads `arch-artifact`.
4. `windows`: builds the portable Windows x64 ZIP (`nife-<VERSION>-windows-x64.zip`) and its `.sha256` directly from current build outputs with `packaging/windows/build_portable.py`, verifies the staged payload under Wine, and uploads the ZIP and checksum.
5. `release`: downloads all artifacts, extracts the matching `CHANGELOG.md` section with `packaging/release_notes.py` (plus a compare link), and creates or updates the GitHub release notes and assets for the tag (`gh release create --notes-file` or `gh release edit --notes-file` + `gh release upload --clobber`).
6. `aur-publish`: on tag-push events only, publishes `packaging/aur/nife` and `packaging/aur/nife-git` to AUR when `AUR_SSH_PRIVATE_KEY` is configured; otherwise it prints a skip message and exits successfully.

AUR publication is currently on hold. Do not configure `AUR_SSH_PRIVATE_KEY` or publish AUR package updates while that hold is in effect.

## Nightly workflow jobs

1. `prepare`: checks out `development` (`fetch-depth: 0`) and records the exact commit SHA, UTC date (`YYYYMMDD`), base `VERSION` (`base_version`), and derived nightly display version (`version`, `<base>-nightly.<YYYYMMDD>`) as job outputs.
2. `linux`: needs `prepare`, sets `NIFE_BUILD_VERSION` to the derived version, checks out that exact commit, builds the portable tarball, source tarball, `.deb`, and compiler AppImage with `python3 packaging/build_linux.py --format tarball,src,deb,appimage --no-containers`, runs `tests/libraries.py` and `tests/webframe.py --mode pack,abi,runtime --require-runtime` from the portable toolchain named `nife-<nightly version>-linux-x64`, and uploads the compiler AppImage and `linux-artifacts`. It does not update tracked AUR metadata or verify an AUR checksum diff.
3. `rpm`: needs `prepare` and `linux`, sets `NIFE_BUILD_VERSION`, checks out the exact commit, finds the derived display source tarball `nife-<nightly version>.tar.gz`, renders an ephemeral RPM spec with `Version: <base>~nightly.<YYYYMMDD>` and the display source directory, builds the RPM, and uploads `rpm-artifact`.
4. `arch`: needs `prepare`, sets `NIFE_BUILD_VERSION`, checks out the exact commit in the Arch container, and builds the source and Arch package with `--format src,arch`; the builder renders an ephemeral PKGBUILD with ordering-safe `pkgver=<base>nightly.<YYYYMMDD>` and display source directory/checksum in the temporary build directory instead of editing tracked AUR metadata. It does not verify or publish the AUR diff and uploads `arch-artifact`.
5. `windows`: needs `prepare`, sets `NIFE_BUILD_VERSION`, checks out the exact commit, builds the portable Windows ZIP (`nife-<nightly version>-windows-x64.zip`) and `.sha256` directly with `packaging/windows/build_portable.py`, verifies both `nifec --version` and `nifeweb-pack --version` against the derived identity, and uploads those assets. It does not build or publish `NifeInstaller.exe`.
6. `publish`: needs `prepare`, `linux`, `rpm`, `arch`, and `windows`; checks out the exact commit, downloads all artifacts, and generates notes with the nightly channel warning, UTC date, base `VERSION`, nightly display version, full commit link, compare link to the last reachable stable `v*` tag, the `[Unreleased]` changelog section (with a fallback), and recent commits. Only `publish` gets `contents: write` (workflow default is `contents: read`; build/test checkouts disable persisted credentials). For an existing `nightly` release, it captures current remote asset names through a checked `gh release view`, uploads replacements with `--clobber` first (using the renamed display assets), prunes only stale remote asset names not present in the new asset set, edits title/notes with `--prerelease --latest=false --verify-tag`, and force-updates the rolling lightweight `nightly` tag last (`git tag -f nightly <sha>` and `git push --force origin refs/tags/nightly`). For a missing release, it pushes the rolling tag first and creates the `nightly` prerelease with `--prerelease --latest=false --verify-tag`; if creation fails, it deletes the just-pushed remote tag best-effort and exits nonzero. There is no nightly AUR job.

## Nightly channel

Nightly builds provide unpinned preview artifacts from the latest `development` commit. One `prepare` run pins the commit SHA, and every build and publish job checks out that same SHA. GitHub schedule events run workflow definitions from the default branch, so `.github/workflows/nightly.yml` must be present on `main` for the daily schedule to fire. Promote a workflow-only commit adding or updating `nightly.yml` to `main` without changing stable code or root `VERSION`, then merge `main` back into `development` so future stable promotion remains fast-forwardable. Manual dispatch uses the same workflow:

- `gh workflow run Nightly`
- `gh run list --workflow Nightly --limit 5`
- `gh run watch <run-id>`

Concurrency group `nightly` uses `cancel-in-progress: false`, so an in-progress nightly is not cancelled by a later trigger. Each run replaces the assets on the rolling `nightly` GitHub prerelease (title `Nife nightly <YYYYMMDD>`). The `nightly` tag is intentionally mutable and lightweight; stable annotated `v*` tags remain immutable. Nightly identity is `<base>-nightly.<YYYYMMDD>` from the UTC date captured by `prepare`: `nifec --version` and `nifeweb-pack --version` print it, Linux/source tarball and Windows ZIP/SHA256 names and top-level directories use it, and package metadata is mapped to ordering-safe prerelease versions: Debian `0.9.0~nightly.<YYYYMMDD>-1` (`nife_<version>_amd64.deb`), RPM `0.9.0~nightly.<YYYYMMDD>-1` (`nife-<rpm version>-1.x86_64.rpm`), and Arch `pkgver=0.9.0nightly.<YYYYMMDD>` with `pkgrel=1` (`nife-<pkgver>-1-x86_64.pkg.tar.zst`). These sort before the stable base version. Nightly builders render Debian/RPM/Arch metadata ephemerally in temporary/package build directories instead of mutating tracked `packaging/debian/`, `packaging/rpm/`, or `packaging/aur/` files; root `VERSION` and `CHANGELOG.md` remain untouched. `src/driver/driver.cpp` keeps `.default` markers containing the base version working for library/native lookup on nightly toolchains. Nightlies never mark the release as latest, never publish AUR, and never update package repositories or indexes. The AUR hold above remains in effect. Workflow definition changes (including `nightly.yml`) only take effect for scheduled events after they are present on `main`; stable `release.yml` and stable artifact naming remain unchanged.

Verify a nightly before claiming it exists:

- Confirm the `Nightly` workflow run succeeded and its `prepare` job output has the exact `development` commit, UTC date, base version, and derived nightly version.
- Confirm `git ls-remote --tags origin refs/tags/nightly` points at that exact commit and that stable `v*` tags are unchanged.
- Confirm `gh release view nightly --json tagName,isPrerelease,assets,url` reports `isPrerelease: true` and assets covering the renamed Linux tarball (`nife-<base>-nightly.<YYYYMMDD>-linux-x64.tar.gz`), source tarball, `.deb`, compiler AppImage, RPM, Arch package, and Windows portable ZIP plus `.sha256`, and that release notes list both the base and nightly versions.
- Confirm the latest non-prerelease release remains stable (`gh api repos/{owner}/{repo}/releases/latest --jq .tag_name` returns a `v*` tag), and confirm no AUR or package-index publication ran.

## Release procedure

1. Prepare the release metadata on a short-lived `dev/<topic>` branch, merge it into `development`, and push `development`. Confirm `VERSION`, `CHANGELOG.md` (move the release section from `[Unreleased]` to `[<version>] - <date>`), `README.md`, `packaging/README.md`, and release-facing docs describe the new version and `packaging/aur/nife/PKGBUILD`/`.SRCINFO` checksum matches the source tarball built from the final tree. Verify `python3 packaging/release_notes.py v<VERSION>` prints the non-empty release section.
2. Verify `development` is clean and frozen: the working tree has no uncommitted changes, the release commit is the tip of `development`, and local `development` matches `origin/development` (`git status --short --branch`, `git rev-parse development origin/development`). Do not add changes to `development` while promoting the release; restart verification and promotion if the frozen commit changes.
3. Run the full local verification on frozen `development` before promoting it to `main`:
   - Release build and non-GPU CTest (`ctest --test-dir build --output-on-failure -E '^(opengl|vulkan)$'`).
   - `python3 packaging/build_linux.py --format all --update-aur-checksum`.
   - `python3 packaging/build_linux.py --format nix --nix-build`.
   - `env -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u DISPLAY python3 packaging/windows/build_portable.py`.

   `build_portable.py` runs standalone from the worktree, stages the payload and verifies it under Wine, and writes the deterministic ZIP and `.sha256`. Legacy `NifeInstaller.exe` is no longer published by releases or nightlies; `packaging/windows/build_installer.py`, `packaging/windows/installer.cpp`, and `tests/windows_installer.py` remain local-only legacy tooling. Use [Nife Installation Manager](https://github.com/DauphinDM/nife-installation-manager/releases/latest) for component installs and updates.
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
   Expected assets include the Linux tarball, source tarball, `.deb`, compiler AppImage, RPM, Arch package, and Windows portable ZIP plus its `.sha256`.
9. After the release is verified, start the next development cycle at the exact released `main` commit with a fast-forward-only sync of `development`:
   - `git switch development`
   - `git merge --ff-only main`
   - Confirm `git rev-parse development main` reports the same release commit, then `git push origin development`
   This is the safe fast-forward equivalent of recreating `development`. If `development` has new work or cannot fast-forward to the released `main` commit, do not delete or reset it; stop and resolve the divergence first.
10. If the workflow fails on transient infrastructure with the tag unchanged, rerun it for that same tag with `gh workflow run Release -f tag=v<VERSION>` (`workflow_dispatch` skips `aur-publish`). If a source fix is required before any release is published, bump `VERSION` to a new patch version and release that commit instead; never move a tag once a GitHub release has been published, and do not create duplicate tags or releases.

## Verification rules

- Do not claim a stable release exists until the remote tag, successful Release workflow, GitHub release, and expected assets are verified. Do not claim a nightly exists until the remote `nightly` tag, successful Nightly workflow, prerelease metadata, and expected assets are verified as described in Nightly channel.
- Keep `v0.5.0`, `v0.6.0`, `v0.6.1`, `v0.6.2`, `v0.7.0`, `v0.8.0`, `v0.8.1`, and all previously published stable tags/releases untouched; each stable release adds a new annotated `v*` tag. The rolling lightweight `nightly` tag and `nightly` prerelease are the only release objects updated in place.
- Stable code on `main` advances only for release commits, promoted by fast-forward from verified, clean, frozen `development`; a workflow-only commit that adds or updates `.github/workflows/nightly.yml` may also be promoted to `main` for schedule events without changing stable code or `VERSION` and must be merged back into `development`. Normal pushes go to `development` only.
- `main` and stable tag commits must match; rerun checks rather than moving a published stable tag. Nightly is a mutable preview channel and must never be presented as stable or latest.
