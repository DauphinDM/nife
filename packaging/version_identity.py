#!/usr/bin/env python3
"""Derive stable and nightly Nife build and package metadata identities.

The root `VERSION` file is always the stable base version.  Nightly builds use
an explicit build-time override (`NIFE_BUILD_VERSION`) of the form
`<base>-nightly.<YYYYMMDD>` and map it to ordering-safe distro package
versions without mutating tracked packaging metadata.
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime
import os
import pathlib
import re
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent
BASE_VERSION_PATTERN = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+$")
NIGHTLY_SUFFIX_PATTERN = re.compile(r"^nightly\.([0-9]{8})$")
WEEKDAYS = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")
MONTHS = (
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
)


@dataclasses.dataclass(frozen=True)
class BuildIdentity:
    base: str
    display: str
    nightly_date: str | None
    deb_version: str
    rpm_version: str
    arch_version: str

    @property
    def is_nightly(self) -> bool:
        return self.display != self.base

    @property
    def stable(self) -> bool:
        return not self.is_nightly

    @property
    def source_top(self) -> str:
        return f"nife-{self.display}"

    @property
    def source_tarball(self) -> str:
        return f"{self.source_top}.tar.gz"

    @property
    def linux_top(self) -> str:
        return f"nife-{self.display}-linux-x64"

    @property
    def linux_tarball(self) -> str:
        return f"{self.linux_top}.tar.gz"

    @property
    def deb_package(self) -> str:
        return f"nife_{self.deb_version}_amd64.deb"

    @property
    def rpm_package(self) -> str:
        return f"nife-{self.rpm_version}-1.x86_64.rpm"

    @property
    def arch_package(self) -> str:
        return f"nife-{self.arch_version}-1-x86_64.pkg.tar.zst"

    @property
    def appimage(self) -> str:
        return f"Nife-{self.display}-x86_64.AppImage"

    @property
    def windows_zip(self) -> str:
        return f"nife-{self.display}-windows-x64.zip"

    @property
    def windows_sha256(self) -> str:
        return f"{self.windows_zip}.sha256"

    @property
    def nifec_version(self) -> str:
        return f"nifec {self.display}"

    @property
    def nifeweb_pack_version(self) -> str:
        return f"nifeweb-pack {self.display}"


def read_base_version(repo: pathlib.Path = REPO) -> str:
    return (pathlib.Path(repo) / "VERSION").read_text(encoding="utf-8").strip()


def _validate_base(base: str) -> str:
    if not BASE_VERSION_PATTERN.fullmatch(base):
        raise ValueError(f"base VERSION must be semantic x.y.z, got {base!r}")
    return base


def _validate_date(date: str) -> str:
    if not re.fullmatch(r"[0-9]{8}", date):
        raise ValueError(f"nightly date must be YYYYMMDD, got {date!r}")
    try:
        datetime.datetime.strptime(date, "%Y%m%d")
    except ValueError as exc:
        raise ValueError(f"invalid nightly date: {date!r}") from exc
    return date


def nightly_version(base: str, date: str) -> str:
    base = _validate_base(base)
    date = _validate_date(date)
    return f"{base}-nightly.{date}"


def make_identity(base: str, override: str | None = None) -> BuildIdentity:
    base = _validate_base(base)
    override = override.strip() if override is not None else ""
    if not override or override == base:
        return BuildIdentity(
            base=base,
            display=base,
            nightly_date=None,
            deb_version=f"{base}-1",
            rpm_version=base,
            arch_version=base,
        )
    expected_prefix = f"{base}-nightly."
    if not override.startswith(expected_prefix):
        raise ValueError(
            f"NIFE_BUILD_VERSION must be {base} or {base}-nightly.YYYYMMDD, "
            f"got {override!r}"
        )
    match = NIGHTLY_SUFFIX_PATTERN.fullmatch(override[len(base) + 1:])
    if not match:
        raise ValueError(
            f"NIFE_BUILD_VERSION must be {base} or {base}-nightly.YYYYMMDD, "
            f"got {override!r}"
        )
    date = _validate_date(match.group(1))
    suffix = f"nightly.{date}"
    return BuildIdentity(
        base=base,
        display=f"{base}-{suffix}",
        nightly_date=date,
        deb_version=f"{base}~{suffix}-1",
        rpm_version=f"{base}~{suffix}",
        arch_version=f"{base}{suffix}",
    )


def identity_from_env(
    repo: pathlib.Path = REPO,
    env: dict[str, str] | None = None,
) -> BuildIdentity:
    base = read_base_version(repo)
    environment = os.environ if env is None else env
    return make_identity(base, environment.get("NIFE_BUILD_VERSION"))


def _replace_once(text: str, pattern: str, replacement, label: str) -> str:
    updated, count = re.subn(
        pattern, replacement, text, count=1, flags=re.MULTILINE
    )
    if count != 1:
        raise ValueError(f"could not find {label} in metadata template")
    return updated


def _nightly_date_parts(identity: BuildIdentity) -> tuple[str, str]:
    assert identity.nightly_date is not None
    date = datetime.datetime.strptime(identity.nightly_date, "%Y%m%d")
    weekday = WEEKDAYS[date.weekday()]
    month = MONTHS[date.month - 1]
    return (
        f"{weekday}, {date.day:02d} {month} {date.year} 00:00:00 +0000",
        f"{weekday} {month} {date.day:02d} {date.year}",
    )


def render_deb_changelog(changelog_text: str, identity: BuildIdentity) -> str:
    if not identity.is_nightly:
        return changelog_text
    rfc2822, _ = _nightly_date_parts(identity)
    stanza = (
        f"nife ({identity.deb_version}) unstable; urgency=medium\n\n"
        f"  * Automated nightly build {identity.display}.\n\n"
        " -- Nife Maintainers <noreply@users.noreply.github.com>  "
        f"{rfc2822}\n\n"
    )
    return stanza + changelog_text


def render_rpm_spec(
    spec_text: str,
    identity: BuildIdentity,
    source_tarball: str | None = None,
) -> str:
    if not identity.is_nightly:
        return spec_text
    _, rpm_date = _nightly_date_parts(identity)
    source_name = source_tarball or identity.source_tarball
    text = _replace_once(
        spec_text,
        r"^Version:[ \t]*[^\n]*$",
        f"Version:        {identity.rpm_version}",
        "Version field",
    )
    text = _replace_once(
        text,
        r"^Source0:[ \t]*[^\n]*$",
        f"Source0:        {source_name}",
        "Source0 field",
    )
    text = _replace_once(
        text,
        r"^%setup .*$",
        f"%setup -q -n {identity.source_top}",
        "%setup line",
    )
    text = _replace_once(
        text,
        r"^(cmake -S \. -B build .*)$",
        lambda match: f"{match.group(1)} -DNIFE_BUILD_VERSION={identity.display}",
        "cmake build line",
    )
    changelog_entry = (
        f"* {rpm_date} Nife Maintainers <noreply@users.noreply.github.com> - "
        f"{identity.rpm_version}-1\n"
        f"- Automated nightly build {identity.display}.\n"
    )
    text = _replace_once(
        text,
        r"^%changelog[ \t]*$",
        "%changelog\n" + changelog_entry,
        "%changelog marker",
    )
    return text


def render_pkgbuild(
    pkgbuild_text: str,
    identity: BuildIdentity,
    sha256sum: str,
    source_tarball: str | None = None,
) -> str:
    if not identity.is_nightly:
        return pkgbuild_text
    if not re.fullmatch(r"[0-9a-f]{64}", sha256sum):
        raise ValueError(f"invalid sha256 digest: {sha256sum!r}")
    source_name = source_tarball or identity.source_tarball
    text = _replace_once(
        pkgbuild_text,
        r"^pkgver=.*$",
        f"pkgver={identity.arch_version}",
        "pkgver line",
    )
    text = _replace_once(
        text,
        r"^(pkgrel=.*)$",
        lambda match: f'{match.group(1)}\n_nife_srcdir="{identity.source_top}"',
        "pkgrel line",
    )
    text = _replace_once(
        text,
        r"^source=\(.*\)$",
        f'source=("{source_name}")',
        "source line",
    )
    text = _replace_once(
        text,
        r"^sha256sums=\(.*\)$",
        f"sha256sums=('{sha256sum}')",
        "sha256sums line",
    )
    old_cd = 'cd "${srcdir}/nife-${pkgver}"'
    new_cd = 'cd "${srcdir}/${_nife_srcdir}"'
    if old_cd not in text:
        raise ValueError("could not find source cd lines in PKGBUILD template")
    text = text.replace(old_cd, new_cd)
    text = _replace_once(
        text,
        r"^([ \t]*cmake -S \. -B build .*)$",
        lambda match: (
            f"{match.group(1)} -DNIFE_BUILD_VERSION={identity.display}"
        ),
        "cmake build line",
    )
    return text


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    rpm = subparsers.add_parser(
        "rpm-spec", help="render an ephemeral RPM spec for the current identity"
    )
    rpm.add_argument("spec", type=pathlib.Path)
    rpm.add_argument("--repo", type=pathlib.Path, default=REPO)
    args = parser.parse_args(argv)
    if args.command == "rpm-spec":
        identity = identity_from_env(args.repo)
        sys.stdout.write(
            render_rpm_spec(
                args.spec.read_text(encoding="utf-8"),
                identity,
                identity.source_tarball,
            )
        )
        return 0
    return 2


if __name__ == "__main__":
    sys.exit(main())
