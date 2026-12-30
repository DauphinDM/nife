# Nightly version identity (issue #13)

## Goal

Give nightly artifacts a distinct, valid, ordering-safe build/version identity
without changing stable builds, stable tags, root `VERSION`, or
`.github/workflows/release.yml`.

## Decisions

- Root `VERSION` (`0.9.0`) remains the stable base for both channels. Never
  mutate it for nightly builds.
- Add build-time override `NIFE_BUILD_VERSION` (CMake cache variable
  `-DNIFE_BUILD_VERSION=...`, with environment fallback for cache/scripts).
  Accepted values are `<base>` or `<base>-nightly.<YYYYMMDD>` where the date
  is a real calendar date (year > 0, month/day bounds, leap-year rules incl.
  `20240229`; invalid shapes/dates like `20261340`, `20260231`, `00000000`,
  and non-leap `20260229` are rejected); defaults to `<base>`. CMake keeps
  `project(nife VERSION <base>)` and passes `NIFE_VERSION=<display>` plus
  `NIFE_BASE_VERSION=<base>` to `nifec`, and `NIFEWEB_PACK_VERSION=<display>`
  to `nifeweb-pack`. CMake passes resolved `${NIFE_VERSION}` to
  `integration`, `version_identity`, and webframe tests via explicit
  `--expected-version` so cache-only nightly builds (or conflicting exported
  `NIFE_BUILD_VERSION`) cannot make tests expect the wrong binary version;
  env remains fallback for packaging/builder derivation.
- Nightly display identity is `<base>-nightly.<YYYYMMDD>` from the UTC date
  already captured by the `prepare` job. Package-manager mappings:
  - Debian: `0.9.0~nightly.YYYYMMDD-1` (`~` sorts before stable `0.9.0-1`).
  - RPM: `0.9.0~nightly.YYYYMMDD` with `Release: 1` (`~` prerelease).
  - Arch policy: `pkgver=0.9.0nightly.YYYYMMDD`, `pkgrel=1` (no hyphen in
    `pkgver`). Pacman `vercmp` treats the trailing alpha segment as a
    prerelease (`0.9.0nightly.YYYYMMDD-1` sorts below `0.9.0-1`, above
    `0.8.9-1`, below `0.9.1-1`, and dates sort ascending); no epoch change is
    needed. Tests include a pure-Python pacman `vercmp` oracle used on every
    platform, cross-checked against system `vercmp` when present.
  - Tarballs, source archive, AppImage, and Windows ZIP/SHA256 use the display
    identity in names and top-level directories.
- Tracked stable metadata (`packaging/debian/changelog`,
  `packaging/rpm/nife.spec`, `packaging/aur/nife/{PKGBUILD,.SRCINFO}`) stays
  unchanged on disk. Nightly builds render ephemeral Debian changelog, RPM
  spec, and Arch PKGBUILD in temporary/package build directories; nightly
  Arch builds skip tracked AUR checksum updates and never publish AUR.
- `packaging/version_identity.py` centrally defines identities, package
  versions, and ephemeral metadata renderers used by builders and tests.
- `src/driver/driver.cpp` accepts `.default` markers containing either the
  display version or the base version (and legacy `nightly`), resolving the
  versioned library/native directory and preferring an existing matching
  layout. `--version` prints the display identity.
- `.github/workflows/nightly.yml` `prepare` exports `base_version` and
  `version`; all build/test jobs set `NIFE_BUILD_VERSION`; RPM finds the
  display source tarball and renders the ephemeral spec; Arch builds source +
  package without `--update-aur-checksum`; Windows builds the renamed ZIP/SHA256;
  `publish` notes show both `Base version` and `Nightly version`, upload the
  renamed assets with `--clobber`, and prune stale remote assets. Stable
  `release.yml` is untouched.
- Docs cover the nightly identity, ephemeral metadata, AUR exclusion, and the
  existing caveat that scheduled workflows run from `main`.

## Verification

- Default Release build and `nifec 0.9.0` / `nifeweb-pack 0.9.0` output
  unchanged.
- Override cache-only build `-DNIFE_BUILD_VERSION=0.9.0-nightly.20261230`
  reports the nightly identity from both tools; valid/invalid calendar dates
  configure-tested (`20240229`/`20261230` accepted; `20261340`, `20260231`,
  `20260229`, `00000000`, `20260000` rejected).
- `tests/version_identity.py` checks stable/nightly identity derivation,
  Arch `vercmp` oracle ordering with next-day calendar arithmetic (including
  month/year rollover and future dates such as `20261231 -> 20270101` and
  `20991231 -> 21000101`; valid `99991231` is accepted and skips the
  later-day assertion while still checking ordering against `99991230` and
  stable; display date follows `--display-date` or nightly
  `--expected-version`), ephemeral metadata rendering without source file
  mutation (including nightly `--update-aur-checksum` skip log and
  PKGBUILD/.SRCINFO snapshots), isolated stable/nightly Linux builder
  naming/metadata (tar/source/deb/arch/rpm with fake staging/packaging
  commands; no podman/network), Windows mocked-run `verify_staging`
  `--version` positive/negative assertions and CMake override propagation,
  workflow wiring, compiled `--version` checks with explicit expected version
  winning over conflicting env, and `.default` marker lookup.
- CTest `version_identity` and `webframe_pack` pass on both default and
  cache-only nightly builds and with conflicting exported
  `NIFE_BUILD_VERSION`; filtered `run_tests.py --filter option_result
  --no-windows` passes 25/0; Python `py_compile` and workflow YAML parse pass.
- Limits: full `integration` CTest timed out at 600 s locally (conductor full
  suite pending); full containerized RPM/Arch/Nix builds, Windows cross-build
  under Wine, and live GitHub Actions runs were not executed locally; builder
  checks use isolated staging and fake packaging commands.
