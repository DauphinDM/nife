#!/usr/bin/env python3
"""Verify stable/nightly build identity derivation, metadata, workflow, binaries."""

from __future__ import annotations

import argparse
import contextlib
import gzip
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import types
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
PACKAGING = ROOT / "packaging"
if str(PACKAGING) not in sys.path:
    sys.path.insert(0, str(PACKAGING))
import version_identity as vi


def check(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def ok(message: str) -> None:
    print(f"version_identity: {message}", flush=True)


@contextlib.contextmanager
def env_override(value: str | None):
    previous = os.environ.pop("NIFE_BUILD_VERSION", None)
    if value is not None:
        os.environ["NIFE_BUILD_VERSION"] = value
    try:
        yield
    finally:
        os.environ.pop("NIFE_BUILD_VERSION", None)
        if previous is not None:
            os.environ["NIFE_BUILD_VERSION"] = previous


def load_module(name: str, path: Path, build_version: str | None = None):
    with env_override(build_version):
        spec = importlib.util.spec_from_file_location(name, path)
        assert spec and spec.loader
        module = importlib.util.module_from_spec(spec)
        sys.modules[name] = module
        spec.loader.exec_module(module)
    return module


def run_vercmp(a: str, b: str) -> int | None:
    tool = shutil.which("vercmp")
    if not tool:
        return None
    proc = subprocess.run([tool, a, b], capture_output=True, text=True, check=False)
    if proc.returncode != 0 or not proc.stdout.strip():
        return None
    return int(proc.stdout.strip())


def check_identity_helpers(base: str, display_date: str) -> tuple[vi.BuildIdentity, vi.BuildIdentity]:
    stable = vi.make_identity(base)
    check(stable.stable and not stable.is_nightly, "stable identity marked nightly")
    check(stable.display == base, f"stable display changed: {stable.display!r}")
    check(stable.deb_version == f"{base}-1", f"stable deb version changed: {stable.deb_version!r}")
    check(stable.rpm_version == base and stable.arch_version == base, "stable package version changed")
    check(stable.linux_tarball == f"nife-{base}-linux-x64.tar.gz", "stable linux tarball name changed")
    check(stable.source_tarball == f"nife-{base}.tar.gz", "stable source tarball name changed")
    check(stable.deb_package == f"nife_{base}-1_amd64.deb", "stable deb name changed")
    check(stable.rpm_package == f"nife-{base}-1.x86_64.rpm", "stable rpm name changed")
    check(stable.arch_package == f"nife-{base}-1-x86_64.pkg.tar.zst", "stable arch name changed")
    check(stable.windows_zip == f"nife-{base}-windows-x64.zip", "stable Windows ZIP name changed")
    check(stable.windows_sha256 == f"nife-{base}-windows-x64.zip.sha256", "stable Windows SHA name changed")
    env = {key: value for key, value in os.environ.items() if key != "NIFE_BUILD_VERSION"}
    check(vi.identity_from_env(ROOT, env) == stable, "default environment did not derive stable identity")
    check(vi.make_identity(base, base) == stable, "explicit base override changed stable identity")

    display = vi.nightly_version(base, display_date)
    check(display == f"{base}-nightly.{display_date}", f"unexpected nightly version: {display!r}")
    nightly = vi.make_identity(base, display)
    check(nightly.is_nightly and not nightly.stable, "nightly identity not marked nightly")
    check(nightly.base == base, "nightly identity changed base version")
    check(nightly.display == display, "nightly identity changed display version")
    check(nightly.deb_version == f"{base}~nightly.{display_date}-1", "unexpected nightly deb version")
    check(nightly.rpm_version == f"{base}~nightly.{display_date}", "unexpected nightly rpm version")
    check(nightly.arch_version == f"{base}nightly.{display_date}", "unexpected nightly arch version")
    check("-" not in nightly.arch_version, "Arch pkgver must not contain a hyphen")
    check(nightly.linux_tarball == f"nife-{display}-linux-x64.tar.gz", "unexpected nightly Linux name")
    check(nightly.source_tarball == f"nife-{display}.tar.gz", "unexpected nightly source name")
    check(nightly.deb_package == f"nife_{base}~nightly.{display_date}-1_amd64.deb", "unexpected nightly deb name")
    check(nightly.rpm_package == f"nife-{base}~nightly.{display_date}-1.x86_64.rpm", "unexpected nightly rpm name")
    check(nightly.arch_package == f"nife-{base}nightly.{display_date}-1-x86_64.pkg.tar.zst", "unexpected nightly arch name")
    check(nightly.appimage == f"Nife-{display}-x86_64.AppImage", "unexpected nightly AppImage name")
    check(nightly.windows_zip == f"nife-{display}-windows-x64.zip", "unexpected nightly Windows ZIP name")
    check(nightly.windows_sha256 == f"nife-{display}-windows-x64.zip.sha256", "unexpected nightly Windows SHA name")
    check(nightly.nifec_version == f"nifec {display}", "unexpected nightly nifec version output")
    check(nightly.nifeweb_pack_version == f"nifeweb-pack {display}", "unexpected nightly pack version output")
    check(vi.identity_from_env(ROOT, {"NIFE_BUILD_VERSION": display}) == nightly,
          "NIFE_BUILD_VERSION did not derive nightly identity")

    later = vi.make_identity(base, f"{base}-nightly.20261231")
    check_run = run_vercmp(nightly.arch_version, base)
    if check_run is not None:
        check(check_run < 0, f"Arch nightly {nightly.arch_version} does not sort before {base}")
        check((run_vercmp(later.arch_version, nightly.arch_version) or 0) > 0,
              "Arch nightly versions do not sort by date")
    else:
        check(nightly.arch_version.startswith(base), "Arch nightly prefix missing")

    for bad in (
        f"1.0.0-nightly.{display_date}",
        f"{base}-nightly.20261340",
        f"{base}-nightly.2026123",
        f"{base}-rc.1",
        f"{base}-other",
    ):
        try:
            vi.make_identity(base, bad)
        except ValueError:
            continue
        raise AssertionError(f"invalid override accepted: {bad!r}")
    ok(f"identity derivation stable={base} nightly={display}")
    return stable, nightly


def check_rendered_metadata(base: str, stable: vi.BuildIdentity, nightly: vi.BuildIdentity) -> None:
    deb_source = (ROOT / "packaging/debian/changelog").read_text(encoding="utf-8")
    rpm_source = (ROOT / "packaging/rpm/nife.spec").read_text(encoding="utf-8")
    pkg_source = (ROOT / "packaging/aur/nife/PKGBUILD").read_text(encoding="utf-8")
    before = {
        "deb": (ROOT / "packaging/debian/changelog").read_bytes(),
        "rpm": (ROOT / "packaging/rpm/nife.spec").read_bytes(),
        "pkg": (ROOT / "packaging/aur/nife/PKGBUILD").read_bytes(),
    }
    check(deb_source.startswith(f"nife ({base}-1)"), "stable Debian changelog version changed")
    check(re.search(rf"^Version:\s+{re.escape(base)}$", rpm_source, re.MULTILINE),
          "stable RPM spec version changed")
    check(f"pkgver={base}\n" in pkg_source, "stable PKGBUILD version changed")

    check(vi.render_deb_changelog(deb_source, stable) == deb_source, "stable Debian changelog rendered differently")
    check(vi.render_rpm_spec(rpm_source, stable) == rpm_source, "stable RPM spec rendered differently")
    check(vi.render_pkgbuild(pkg_source, stable, "0" * 64) == pkg_source,
          "stable PKGBUILD rendered differently")

    rendered_deb = vi.render_deb_changelog(deb_source, nightly)
    check(rendered_deb.startswith(f"nife ({nightly.deb_version}) unstable; urgency=medium\n\n"),
          "nightly Debian changelog header missing")
    check(nightly.display in rendered_deb and rendered_deb.endswith(deb_source),
          "nightly Debian changelog did not preserve existing entries")

    rendered_rpm = vi.render_rpm_spec(rpm_source, nightly, nightly.source_tarball)
    check(f"Version:        {nightly.rpm_version}\n" in rendered_rpm, "nightly RPM Version missing")
    check(f"Source0:        {nightly.source_tarball}\n" in rendered_rpm, "nightly RPM Source0 missing")
    check(f"%setup -q -n {nightly.source_top}\n" in rendered_rpm, "nightly RPM setup directory missing")
    check(f"-DNIFE_BUILD_VERSION={nightly.display}" in rendered_rpm, "nightly RPM CMake override missing")
    check(f"{nightly.rpm_version}-1" in rendered_rpm, "nightly RPM changelog version missing")

    digest = hashlib.sha256(nightly.source_tarball.encode()).hexdigest()
    rendered_pkg = vi.render_pkgbuild(pkg_source, nightly, digest, nightly.source_tarball)
    check(f"pkgver={nightly.arch_version}\n" in rendered_pkg, "nightly PKGBUILD pkgver missing")
    check(f'_nife_srcdir="{nightly.source_top}"\n' in rendered_pkg, "nightly PKGBUILD source dir missing")
    check(f'source=("{nightly.source_tarball}")\n' in rendered_pkg, "nightly PKGBUILD source missing")
    check(f"sha256sums=('{digest}')\n" in rendered_pkg, "nightly PKGBUILD checksum missing")
    check('cd "${srcdir}/${_nife_srcdir}"' in rendered_pkg and "nife-${pkgver}" not in rendered_pkg,
          "nightly PKGBUILD still references mismatched source directory")
    check(f"-DNIFE_BUILD_VERSION={nightly.display}" in rendered_pkg, "nightly PKGBUILD CMake override missing")
    bash = shutil.which("bash")
    if bash:
        with tempfile.TemporaryDirectory(prefix="nife-pkgbuild-") as tmp:
            path = Path(tmp) / "PKGBUILD"
            path.write_text(rendered_pkg, encoding="utf-8")
            subprocess.run([bash, "-n", str(path)], check=True)
    after = {
        "deb": (ROOT / "packaging/debian/changelog").read_bytes(),
        "rpm": (ROOT / "packaging/rpm/nife.spec").read_bytes(),
        "pkg": (ROOT / "packaging/aur/nife/PKGBUILD").read_bytes(),
    }
    check(before == after, "rendering nightly metadata mutated tracked stable metadata")
    ok("ephemeral Debian/RPM/Arch metadata rendering and stable templates")


class FakeStager:
    def __init__(self, root: Path):
        self.root = root

    def stage(self, name: str) -> Path:
        stage = self.root / name
        (stage / "bin").mkdir(parents=True, exist_ok=True)
        (stage / "share").mkdir(parents=True, exist_ok=True)
        (stage / "bin/nifec").write_bytes(b"fake nifec")
        (stage / "share/README.md").write_bytes(b"fake docs")
        return stage


def read_ar(data: bytes) -> dict[str, bytes]:
    check(data.startswith(b"!<arch>\n"), "deb is not an ar archive")
    members: dict[str, bytes] = {}
    offset = 8
    while offset < len(data):
        header = data[offset:offset + 60]
        offset += 60
        check(len(header) == 60, "truncated deb ar header")
        name = header[:16].decode("ascii").strip()
        size = int(header[48:58].decode("ascii").strip())
        members[name] = data[offset:offset + size]
        offset += size + (size % 2)
    return members


def deb_control(members: dict[str, bytes]) -> tuple[str, str]:
    with tarfile.open(fileobj=io.BytesIO(members["control.tar.xz"]), mode="r:xz") as control:
        control_text = ""
        for member in control.getmembers():
            if member.isfile() and member.name.endswith("/control"):
                control_text = control.extractfile(member).read().decode("utf-8")
    changelog = ""
    with tarfile.open(fileobj=io.BytesIO(members["data.tar.xz"]), mode="r:xz") as data:
        for member in data.getmembers():
            if member.isfile() and member.name.endswith("/changelog.Debian.gz"):
                changelog = gzip.decompress(data.extractfile(member).read()).decode("utf-8")
    return control_text, changelog


def make_builder_repo(tmp: Path, base: str) -> Path:
    repo = tmp / "repo"
    repo.mkdir()
    (repo / "VERSION").write_text(base + "\n", encoding="utf-8")
    (repo / ".gitignore").write_text("build/\ndist/\n", encoding="utf-8")
    (repo / "README.md").write_text("test repository\n", encoding="utf-8")
    for rel in (
        "packaging/debian/changelog",
        "packaging/debian/control",
        "packaging/debian/copyright",
        "packaging/rpm/nife.spec",
        "packaging/aur/nife/PKGBUILD",
    ):
        dest = repo / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / rel, dest)
    return repo


def check_build_linux_builder(base: str, nightly: vi.BuildIdentity) -> None:
    for label, build_version, identity in (
        ("stable", None, vi.make_identity(base)),
        ("nightly", nightly.display, nightly),
    ):
        module = load_module(
            f"nife_build_linux_{label}",
            ROOT / "packaging/build_linux.py",
            build_version,
        )
        check(module.BASE_VERSION == base, f"{label} builder base changed")
        check(module.VERSION == identity.display, f"{label} builder display changed")
        check(module.IDENTITY == identity, f"{label} builder identity mismatch")
        with tempfile.TemporaryDirectory(prefix=f"nife-{label}-builder-") as raw:
            tmp = Path(raw)
            repo = make_builder_repo(tmp, base)
            module.REPO = repo
            module.DIST = repo / "dist"
            work = tmp / "work"
            work.mkdir()
            args = types.SimpleNamespace(update_aur_checksum=False, no_containers=False)

            source = module.build_src(work, args)
            check(source == repo / "dist/src" / identity.source_tarball,
                  f"{label} source archive name mismatch: {source.name}")
            with tarfile.open(source, "r:gz") as archive:
                names = archive.getnames()
                check(names[0] == identity.source_top, f"{label} source top dir mismatch: {names[0]}")
                version_member = archive.extractfile(f"{identity.source_top}/VERSION")
                check(version_member is not None and version_member.read().decode().strip() == base,
                      f"{label} source archive changed VERSION")
                check(not any("/packaging/aur/" in name for name in names),
                      f"{label} source archive unexpectedly included packaging/aur")

            tarball = module.build_tarball(work, args, FakeStager(tmp / "stage-tarball"))
            check(tarball == repo / "dist/linux" / identity.linux_tarball,
                  f"{label} Linux tarball name mismatch: {tarball.name}")
            with tarfile.open(tarball, "r:gz") as archive:
                names = archive.getnames()
                check(names[0] == identity.linux_top, f"{label} Linux top dir mismatch: {names[0]}")
                check(f"{identity.linux_top}/bin/nifec" in names, f"{label} Linux payload missing")

            deb = module.build_deb(work, args, FakeStager(tmp / "stage-deb"))
            check(deb.name == identity.deb_package, f"{label} deb filename mismatch: {deb.name}")
            control_text, packaged_changelog = deb_control(read_ar(deb.read_bytes()))
            check(f"Version: {identity.deb_version}\n" in control_text,
                  f"{label} deb control Version mismatch")
            check(packaged_changelog.startswith(f"nife ({identity.deb_version})"),
                  f"{label} deb changelog version mismatch")

            expected_arch = identity.arch_package
            captured: dict[str, str] = {}

            def fake_run(cmd, *, cwd=None, env=None, **kwargs):
                if isinstance(cmd, list) and str(cmd[0]).endswith("makepkg"):
                    captured["pkgbuild"] = (Path(cwd) / "PKGBUILD").read_text(encoding="utf-8")
                    outdir = Path(env["PKGDEST"])
                    outdir.mkdir(parents=True, exist_ok=True)
                    (outdir / expected_arch).write_bytes(b"fake arch package")
                return subprocess.CompletedProcess(cmd, 0, "", "")

            if not identity.is_nightly:
                actual_source = repo / "dist/src" / identity.source_tarball
                digest = hashlib.sha256(actual_source.read_bytes()).hexdigest()
                pkgbuild = repo / "packaging/aur/nife/PKGBUILD"
                text = pkgbuild.read_text(encoding="utf-8")
                text, count = re.subn(
                    r"^sha256sums=\('[0-9a-f]{64}'\)$",
                    f"sha256sums=('{digest}')",
                    text,
                    flags=re.MULTILINE,
                )
                check(count == 1, "test setup failed to update stable PKGBUILD checksum")
                pkgbuild.write_text(text, encoding="utf-8")
            original_which = shutil.which
            with mock.patch.object(module.shutil, "which",
                                   side_effect=lambda name: "/usr/bin/makepkg" if name == "makepkg" else original_which(name)):
                with mock.patch.object(module, "run", side_effect=fake_run):
                    arch = module.build_arch(work, args)
            check(arch == repo / "dist/arch" / expected_arch,
                  f"{label} Arch package name mismatch: {arch.name}")
            if identity.is_nightly:
                rendered = captured["pkgbuild"]
                check(f"pkgver={identity.arch_version}\n" in rendered,
                      "nightly Arch build did not use ephemeral pkgver")
                check(f"source=(\"{identity.source_tarball}\")\n" in rendered,
                      "nightly Arch build did not use nightly source tarball")
                check(f"-DNIFE_BUILD_VERSION={identity.display}" in rendered,
                      "nightly Arch build missing CMake override")
                check(not (repo / "packaging/aur/nife/.SRCINFO").exists(),
                      "nightly Arch build unexpectedly wrote AUR metadata")
            else:
                check(captured["pkgbuild"] == (repo / "packaging/aur/nife/PKGBUILD").read_text(encoding="utf-8"),
                      "stable Arch build did not preserve stable PKGBUILD")

            expected_rpm = identity.rpm_package
            rpm_captured: dict[str, str] = {}

            def fake_podman(cmd, **kwargs):
                if isinstance(cmd, list) and str(cmd[0]) == "podman":
                    mount = next(str(part) for part in cmd if str(part).endswith(":/work"))
                    topdir = Path(mount[:-len(":/work")])
                    rpm_captured["spec"] = (topdir / "SPECS/nife.spec").read_text(encoding="utf-8")
                    rpms = topdir / "RPMS/x86_64"
                    rpms.mkdir(parents=True, exist_ok=True)
                    (rpms / expected_rpm).write_bytes(b"fake rpm")
                return subprocess.CompletedProcess(cmd, 0, "", "")

            with mock.patch.object(module, "podman_available", return_value=True):
                with mock.patch.object(module, "run", side_effect=fake_podman):
                    rpm = module.build_rpm(work, args)
            check(rpm == repo / "dist/rpm" / expected_rpm, f"{label} RPM name mismatch: {rpm.name}")
            if identity.is_nightly:
                spec = rpm_captured["spec"]
                check(f"Version:        {identity.rpm_version}\n" in spec,
                      "nightly RPM build did not use ephemeral spec version")
                check(f"%setup -q -n {identity.source_top}\n" in spec,
                      "nightly RPM build did not use display source directory")
                check(f"-DNIFE_BUILD_VERSION={identity.display}" in spec,
                      "nightly RPM build missing CMake override")
        ok(f"{label} Linux builder tarball/source/deb/arch/rpm identity")


def check_build_portable(base: str, nightly: vi.BuildIdentity) -> None:
    stable = load_module("nife_build_portable_stable",
                         ROOT / "packaging/windows/build_portable.py")
    check(stable.BASE_VERSION == base and stable.VERSION == base,
          "stable Windows portable identity changed")
    check(stable.DEFAULT_OUTPUT.name == f"nife-{base}-windows-x64.zip",
          "stable Windows portable output name changed")
    mod = load_module("nife_build_portable_nightly",
                      ROOT / "packaging/windows/build_portable.py", nightly.display)
    check(mod.BASE_VERSION == base and mod.VERSION == nightly.display,
          "nightly Windows portable identity mismatch")
    check(mod.DEFAULT_OUTPUT.name == f"nife-{nightly.display}-windows-x64.zip",
          "nightly Windows portable output name mismatch")
    source = (ROOT / "packaging/windows/build_portable.py").read_text(encoding="utf-8")
    check("nifec --version" in source and "nifeweb-pack --version" in source,
          "Windows portable verification checks missing version assertions")
    check("build_version=VERSION" in source, "Windows portable build did not pass version override")
    ok("Windows portable builder identity and output names")


def check_cmake_and_workflow(base: str, nightly: vi.BuildIdentity, display_date: str) -> None:
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    check("NIFE_BASE_VERSION" in cmake and "NIFE_BUILD_VERSION" in cmake,
          "CMake build version override path missing")
    check('ENV{NIFE_BUILD_VERSION}' in cmake, "CMake env override missing")
    check('NIFE_VERSION="${NIFE_VERSION}"' in cmake, "CMake nifec display version definition missing")
    check('NIFEWEB_PACK_VERSION="${NIFE_VERSION}"' in cmake,
          "CMake nifeweb-pack display version definition missing")
    driver = (ROOT / "src/driver/driver.cpp").read_text(encoding="utf-8")
    check("NIFE_BASE_VERSION" in driver and "versionedDir" in driver,
          "driver .default base-version compatibility missing")

    nightly_yaml = (ROOT / ".github/workflows/nightly.yml").read_text(encoding="utf-8")
    release_yaml = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
    expected_display = vi.nightly_version(base, display_date)
    check(nightly.display == expected_display, "nightly display mismatch in workflow test")
    check('base_version="$(tr -d \'[:space:]\' < VERSION)"' in nightly_yaml,
          "nightly prepare does not read base VERSION")
    check('version="${base_version}-nightly.${date}"' in nightly_yaml,
          "nightly prepare does not derive nightly version")
    check('echo "base_version=$base_version"' in nightly_yaml and
          'echo "version=$version"' in nightly_yaml,
          "nightly prepare outputs missing base/nightly versions")
    check(nightly_yaml.count("NIFE_BUILD_VERSION: ${{ needs.prepare.outputs.version }}") >= 4,
          "nightly build jobs do not all set NIFE_BUILD_VERSION")
    check('toolchain="nife-${NIFE_BUILD_VERSION}-linux-x64"' in nightly_yaml,
          "nightly Linux tests do not use derived toolchain name")
    check('source_tar="$(find incoming -name "nife-${version}.tar.gz" -print -quit)"' in nightly_yaml,
          "nightly RPM job does not find derived source tarball")
    check("python3 packaging/version_identity.py rpm-spec packaging/rpm/nife.spec" in nightly_yaml,
          "nightly RPM job does not render ephemeral spec")
    check("--update-aur-checksum" not in nightly_yaml,
          "nightly workflow still updates tracked AUR checksums")
    check("--format src,arch" in nightly_yaml,
          "nightly Arch job did not switch to ephemeral source/arch build")
    check("**Base version:**" in nightly_yaml and "**Nightly version:**" in nightly_yaml,
          "nightly release notes missing base/nightly version lines")
    check("NIGHTLY_BASE_VERSION" in nightly_yaml and "NIGHTLY_VERSION" in nightly_yaml,
          "nightly release notes env missing versions")
    check('gh release upload nightly "${assets[@]}" --clobber' in nightly_yaml,
          "nightly publish lost clobber upload handling")
    check('gh release delete-asset nightly "$old_asset" --yes' in nightly_yaml,
          "nightly publish lost stale asset pruning")
    check("NIFE_BUILD_VERSION" not in release_yaml,
          "stable release workflow must remain unchanged")
    try:
        import yaml  # type: ignore
    except ImportError:
        yaml = None
    if yaml is not None:
        parsed = yaml.safe_load(nightly_yaml)
        check(isinstance(parsed, dict) and parsed.get("name") == "Nightly",
              "nightly YAML did not parse as expected")
        yaml.safe_load(release_yaml)
    ok("CMake override wiring and nightly workflow propagation")


def check_binaries(args, identity: vi.BuildIdentity) -> None:
    if args.nifec:
        proc = subprocess.run([str(args.nifec), "--version"], capture_output=True,
                              text=True, timeout=30, check=False)
        check(proc.returncode == 0 and proc.stdout.strip() == identity.nifec_version,
              f"nifec --version mismatch: exit {proc.returncode} stdout {proc.stdout!r} "
              f"expected {identity.nifec_version!r}")
        ok(f"nifec --version = {identity.nifec_version}")
        check_default_marker(args.nifec, identity)
        check_default_native_marker(args.nifec, identity)
    if args.nifeweb_pack:
        proc = subprocess.run([str(args.nifeweb_pack), "--version"], capture_output=True,
                              text=True, timeout=30, check=False)
        check(proc.returncode == 0 and proc.stdout.strip() == identity.nifeweb_pack_version,
              f"nifeweb-pack --version mismatch: exit {proc.returncode} stdout {proc.stdout!r} "
              f"expected {identity.nifeweb_pack_version!r}")
        ok(f"nifeweb-pack --version = {identity.nifeweb_pack_version}")


def check_default_marker(nifec: Path, identity: vi.BuildIdentity) -> None:
    suffix = ".exe" if nifec.suffix.lower() == ".exe" else ""
    cases = (
        ("base", identity.base, identity.base, "BaseMarker"),
        ("display", identity.display, identity.display, "DisplayMarker"),
        ("nightly", "nightly", "nightly", "NightlyMarker"),
    )
    for label, marker, directory, library_name in cases:
        with tempfile.TemporaryDirectory(prefix=f"nife-default-{label}-") as raw:
            root = Path(raw)
            (root / "bin").mkdir()
            binary = root / "bin" / f"nifec{suffix}"
            shutil.copy2(nifec, binary)
            binary.chmod(binary.stat().st_mode | 0o111)
            (root / ".default").write_text(marker + "\n", encoding="utf-8")
            libdir = root / directory / "share/nife/lib"
            libdir.mkdir(parents=True)
            (libdir / f"{library_name}.nife").write_text(
                f"namespace {library_name}; public i32 Candidate() => 0;\n",
                encoding="utf-8",
            )
            proc = subprocess.run([str(binary), "--list-libs"], cwd=root,
                                  capture_output=True, text=True, timeout=30,
                                  check=False)
            check(proc.returncode == 0 and proc.stdout.splitlines() == [library_name],
                  f".default marker {label} ({marker}) lookup failed: "
                  f"exit {proc.returncode} stdout {proc.stdout!r} stderr {proc.stderr!r}")
    ok(".default base/display/nightly marker library lookup compatibility")


def check_default_native_marker(nifec: Path, identity: vi.BuildIdentity) -> None:
    if os.name == "nt" or nifec.suffix.lower() == ".exe":
        return
    helper_source = nifec.parent / "share/nife/native/linux-x64/libnifeweb.so"
    if not helper_source.is_file():
        return
    with tempfile.TemporaryDirectory(prefix="nife-default-native-") as raw:
        root = Path(raw)
        (root / "bin").mkdir()
        binary = root / "bin/nifec"
        shutil.copy2(nifec, binary)
        binary.chmod(binary.stat().st_mode | 0o111)
        (root / ".default").write_text(identity.base + "\n", encoding="utf-8")
        native_dir = root / identity.base / "share/nife/native/linux-x64"
        native_dir.mkdir(parents=True)
        helper = native_dir / "libnifeweb.so"
        shutil.copy2(helper_source, helper)
        probe = root / "probe.nife"
        probe.write_text(
            'namespace MarkerNative;\n'
            'extern("libnifeweb.so", "nifeweb.dll") i32 nifeweb_abi_version();\n'
            'public i32 Main() { unsafe { return nifeweb_abi_version() == 3 ? 0 : 1; } }\n',
            encoding="utf-8",
        )
        proc = subprocess.run(
            [str(binary), "--target", "linux-x64", "-o", str(root / "probe"), str(probe)],
            cwd=root, capture_output=True, text=True, timeout=60, check=False,
        )
        check(proc.returncode == 0, f".default base native lookup compile failed: {proc.stderr!r}")
        staged = root / "libnifeweb.so"
        check(staged.is_file() and staged.read_bytes() == helper.read_bytes(),
              ".default base native lookup did not stage libnifeweb.so")
    ok(".default base marker native helper lookup compatibility")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nifec", type=Path)
    parser.add_argument("--nifeweb-pack", type=Path)
    parser.add_argument("--display-date", default="20261230")
    args = parser.parse_args(argv)
    base = vi.read_base_version(ROOT)
    check(bool(vi.BASE_VERSION_PATTERN.fullmatch(base)), f"invalid root VERSION: {base!r}")
    stable, nightly = check_identity_helpers(base, args.display_date)
    check_rendered_metadata(base, stable, nightly)
    check_build_linux_builder(base, nightly)
    check_build_portable(base, nightly)
    check_cmake_and_workflow(base, nightly, args.display_date)
    identity = vi.identity_from_env(ROOT)
    check_binaries(args, identity)
    print("version_identity: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
