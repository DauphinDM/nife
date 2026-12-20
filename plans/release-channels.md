# Release channels: stable and nightly

## Goal

Provide two distinct GitHub release channels:

- **Stable** (`v*` tags, `main`): existing `.github/workflows/release.yml`,
  immutable semver tags, package-manager artifacts, and AUR hold behavior.
- **Nightly** (`nightly` rolling prerelease, `development`): automated daily
  builds from the latest `development` commit with manual dispatch fallback.

## Findings

- `.github/workflows/release.yml` is tag-gated (`v*`) and manual dispatch only;
  it verifies `v<VERSION>` equals the tag commit, builds Linux tarball/source/
  deb/AppImage, RPM, Arch, Windows installer/portable ZIP, tests the portable
  toolchain and Windows installer under Wine, publishes stable assets, and
  optionally publishes AUR on tag pushes.
- GitHub schedule events run workflow definitions from the default branch
  (`main`). The nightly workflow must therefore be present on `main` to run on
  schedule, while it checks out and builds `development`.
- Packaging scripts derive artifact names and installed versions from root
  `VERSION`; this change does not invent a nightly semver suffix.

## Scope

- Add `.github/workflows/nightly.yml`: daily schedule (03:17 UTC) plus
  `workflow_dispatch`, serialized by concurrency, checks out the exact
  `development` commit captured by a prepare job, runs the same Linux/rpm/arch/
  Windows build and test matrix as stable, and publishes a rolling `nightly`
  GitHub prerelease (never marked latest).
- Nightly release notes include channel warning, date, base `VERSION`, commit,
  compare link to the last stable `v*` tag, `[Unreleased]` changelog fallback,
  and recent commit list.
- Nightly must not push AUR, publish package indexes, update stable tags, or
  change `VERSION`/`CHANGELOG.md`.
- Update `RELEASE_GUIDE.md`, `packaging/README.md`, `README.md`,
  `plans/language-completeness.md`, and `CHANGELOG.md` `[Unreleased]` for the
  two-channel model and stable/nightly rules.
- Promote the workflow-only commit to `main` so schedule events work, then
  merge `main` back into `development` to keep release promotion
  fast-forwardable; stable code at `v0.8.1` remains unchanged.

## Non-goals

- No stable tag movement (`v0.5.0`-`v0.8.1` stay untouched), no version bump,
  no nightly semver/version suffix, no new package repositories or AUR publish,
  no changes to compiler/runtime/libraries.

## Work packages

1. **Conductor** (`dev/release-channels`): plan and integration; validate YAML
   syntax and packaging/notes behavior, merge into `development`, publish
   workflow file to `main` and merge main back.
2. **CI/release implementer** (`orchestra-implementer`, DeepSeek Go): own
   `.github/workflows/nightly.yml` and the listed docs/changelog files. Keep
   stable `release.yml` unchanged. Run YAML parse and local `release_notes.py
   Unreleased` check; report exact results and gaps.
3. **Integrated review** (`orchestra-reviewer`): verify job dependencies,
   checkout refs/fetch depth, token permissions, rolling tag/asset update
   ordering, prerelease/latest semantics, no AUR/stable side effects, docs
   accuracy.

## Acceptance

- `.github/workflows/nightly.yml` parses and defines schedule + manual dispatch,
  builds from one pinned `development` commit, publishes all expected assets
  as a `nightly` prerelease, and never triggers stable/AUR publishing.
- `release.yml` remains byte-for-byte unchanged.
- All existing local checks remain unaffected; docs describe both channels.
- `main` contains the workflow definition for schedule; `development` remains
  the integration branch and is fast-forwardable from `main`.

## Review follow-up

Integrated review found:

- `gh release edit/create --target` is ineffective or rejected with the
  workflow token when the target's workflow files differ from the default
  branch. Rely on the pushed rolling tag and `--verify-tag`, not `--target`.
- Do not delete all previous assets before replacements upload. Upload with
  `--clobber`, prune only stale names afterwards, edit metadata, and move the
  rolling tag last. On first-release creation failure, remove the just-pushed
  tag. Capture `gh release view` output through a checked command rather than
  process substitution so failures cannot masquerade as an empty asset list.
- Use workflow-level read permissions; grant `contents: write` only to the
  `publish` job and disable persisted credentials on build/test checkouts.
- Stable compare links and `nife-git` package versioning must ignore the
  rolling `nightly` tag (`git describe --match 'v*'`).
- Documentation must verify tag commit and prerelease metadata, not
  `targetCommitish`.

`release.yml` and `packaging/aur/nife-git/PKGBUILD` are limited to those
tag-match fixes; no stable release behavior otherwise changes.
