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
  Accepted values are `<base>` or `<base>-nightly.<YYYYMMDD>`; defaults to
  `<base>`. CMake keeps `project(nife VERSION <base>)` and passes
  `NIFE_VERSION=<display>` plus `NIFE_BASE_VERSION=<base>` to `nifec`, and
  `NIFEWEB_PACK_VERSION=<display>` to `nifeweb-pack`.
- Nightly display identity is `<base>-nightly.<YYYYMMDD>` from the UTC date
  already captured by the `prepare` job. Package-manager mappings:
  - Debian: `0.9.0~nightly.YYYYMMDD-1` (`~` sorts before stable `0.9.0-1`).
  - RPM: `0.9.0~nightly.YYYYMMDD` with `Release: 1` (`~` prerelease).
  - Arch: `pkgver=0.9.0nightly.YYYYMMDD`, `pkgrel=1` (no hyphen in `pkgver`;
    `vercmp` confirms prerelease sorting below `0.9.0` and date ordering).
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
- Override build `-DNIFE_BUILD_VERSION=0.9.0-nightly.20261230` reports the
  nightly identity from both tools; invalid overrides rejected by CMake.
- `tests/version_identity.py` checks stable/nightly identity derivation,
  package-version ordering, ephemeral metadata rendering without source file
  mutation, isolated stable/nightly Linux builder naming/metadata (tar/source/
  deb/arch/rpm with fake staging/packaging commands; no podman/network),
  Windows builder default output names, CMake/workflow wiring, `--version`
  checks, and `.default` base/display/nightly marker lookup.
- Targeted existing tests (`tests/webframe.py --mode pack`, `run_tests.py`
  filter) and Python `py_compile`; workflow YAML parsed with PyYAML.
- Limits: full containerized RPM/Arch/Nix builds, Windows cross-build under
  Wine, and live GitHub Actions runs were not executed locally; builder checks
  use isolated staging and fake packaging commands.
