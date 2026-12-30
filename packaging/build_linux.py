#!/usr/bin/env python3
"""Build Nife Linux distribution artifacts under dist/.

The script never installs host packages. Container formats use rootless
podman; pass --no-containers to skip them.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import lzma
import os
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
import version_identity

REPO = Path(__file__).resolve().parent.parent
IDENTITY = version_identity.identity_from_env(REPO)
BASE_VERSION = IDENTITY.base
VERSION = IDENTITY.display
DIST = REPO / "dist"
TMP_BASE = Path("/tmp/opencode") if Path("/tmp/opencode").is_dir() else None

APPIMAGETOOL_URL = (
    "https://github.com/AppImage/appimagetool/releases/download/1.9.1/"
    "appimagetool-x86_64.AppImage"
)
APPIMAGETOOL_SHA256 = "ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"
FEDORA_IMAGE = os.environ.get("NIFE_FEDORA_IMAGE", "docker.io/library/fedora:latest")
NIX_IMAGE = os.environ.get("NIFE_NIX_IMAGE", "docker.io/nixos/nix:latest")

ALL_FORMATS = ["tarball", "src", "arch", "deb", "rpm", "appimage", "nix"]

# packaging/aur contains PKGBUILD files whose sha256sums identify the source
# tarball, and packaging/indexes contains standalone tap/bucket/repository
# sources (including a Homebrew formula that checksums this tarball). Including
# either in the source archive would make those checksums self-referential, so
# they are excluded from the release source archive. The files remain tracked
# in the repository and in their standalone repositories.
SOURCE_EXTRA_PREFIXES = {"packaging/aur", "packaging/indexes"}


def log(message: str) -> None:
    print(f"[build_linux] {message}", flush=True)


def run(
    cmd: list[str | Path],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    capture: bool = False,
    timeout: float | None = None,
) -> subprocess.CompletedProcess[str]:
    argv = [str(part) for part in cmd]
    pretty = " ".join(shlex.quote(part) for part in argv)
    if not capture:
        log(f"$ {pretty}")
    try:
        result = subprocess.run(
            argv,
            cwd=str(cwd) if cwd else None,
            env=env,
            text=True,
            capture_output=capture,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as exc:
        raise SystemExit(f"command timed out after {timeout}s: {pretty}") from exc
    if result.returncode != 0:
        if capture:
            output = ((result.stdout or "") + (result.stderr or "")).strip()
            if output:
                print(output[-6000:], file=sys.stderr)
        raise SystemExit(f"command failed ({result.returncode}): {pretty}")
    return result


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def podman_available() -> bool:
    if not shutil.which("podman"):
        return False
    try:
        result = subprocess.run(
            ["podman", "info"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=20,
        )
    except (OSError, subprocess.TimeoutExpired):
        return False
    return result.returncode == 0


# ---------------------------------------------------------------------------
# Deterministic archives
# ---------------------------------------------------------------------------

def gitignore_excludes() -> tuple[set[str], set[str], list[str], set[str]]:
    """Return simple dir names, path prefixes, suffixes and names to exclude."""
    dirs = {".git", "build", "dist", "__pycache__", ".direnv"}
    prefixes = set(SOURCE_EXTRA_PREFIXES) | {"engine/bin", "engine/obj", "engine/artifacts"}
    suffixes: list[str] = [".pyc", ".pyo", "~", ".swp", ".tmp", ".orig", ".rej"]
    names = {".DS_Store"}
    gitignore = REPO / ".gitignore"
    if gitignore.is_file():
        for raw in gitignore.read_text(encoding="utf-8").splitlines():
            line = raw.strip()
            if not line or line.startswith("#") or line.startswith("!"):
                continue
            line = line.lstrip("/")
            if line.endswith("/"):
                entry = line.rstrip("/")
                if "/" in entry:
                    prefixes.add(entry)
                else:
                    dirs.add(entry)
            elif line.startswith("*."):
                suffixes.append(line[1:])
            elif any(char in line for char in "*?["):
                continue
            elif "/" in line:
                prefixes.add(line)
            else:
                names.add(line)
    return dirs, prefixes, suffixes, names


def collect_tree(
    base: Path,
    prefix: str,
    exclude=None,
) -> list[tuple[str, Path, str]]:
    """Collect sorted (arcname, source path, kind) entries for a tree."""
    base = Path(base)
    entries: list[tuple[str, Path, str]] = []

    def recurse(directory: Path, arc: str) -> None:
        entries.append((arc, directory, "dir"))
        for name in sorted(os.listdir(directory)):
            child = directory / name
            rel = child.relative_to(base).as_posix()
            is_link = child.is_symlink()
            is_dir = child.is_dir() and not is_link
            if exclude is not None and exclude(rel, is_dir):
                continue
            child_arc = f"./{name}" if arc == "." else f"{arc}/{name}"
            if is_link:
                entries.append((child_arc, child, "symlink"))
            elif is_dir:
                recurse(child, child_arc)
            elif child.is_file():
                entries.append((child_arc, child, "file"))

    recurse(base, prefix)
    entries.sort(key=lambda item: item[0].rstrip("/"))
    return entries


def _write_tar_stream(stream, entries: list[tuple[str, Path, str]]) -> None:
    with tarfile.open(fileobj=stream, mode="w", format=tarfile.GNU_FORMAT) as archive:
        for arc, source, kind in entries:
            stat_result = os.lstat(source)
            name = arc + "/" if kind == "dir" and not arc.endswith("/") else arc
            info = tarfile.TarInfo(name)
            info.uid = 0
            info.gid = 0
            info.uname = "root"
            info.gname = "root"
            info.mtime = 0
            if kind == "dir":
                info.type = tarfile.DIRTYPE
                info.mode = 0o755
                archive.addfile(info)
            elif kind == "symlink":
                info.type = tarfile.SYMTYPE
                info.linkname = os.readlink(source)
                info.mode = 0o777
                archive.addfile(info)
            else:
                info.type = tarfile.REGTYPE
                info.mode = 0o755 if stat_result.st_mode & 0o111 else 0o644
                info.size = stat_result.st_size
                with open(source, "rb") as handle:
                    archive.addfile(info, handle)


def write_tar_gz(output: Path, entries: list[tuple[str, Path, str]]) -> None:
    output.parent.mkdir(parents=True, exist_ok=True)
    temp = output.with_name(output.name + ".tmp")
    with temp.open("wb") as raw:
        with gzip.GzipFile(
            filename="", mode="wb", fileobj=raw, mtime=0, compresslevel=9
        ) as compressed:
            _write_tar_stream(compressed, entries)
    temp.replace(output)


def tar_xz_bytes(entries: list[tuple[str, Path, str]]) -> bytes:
    buffer = io.BytesIO()
    with lzma.LZMAFile(
        buffer, mode="wb", format=lzma.FORMAT_XZ, preset=6
    ) as compressed:
        _write_tar_stream(compressed, entries)
    return buffer.getvalue()


def gzip_bytes(data: bytes) -> bytes:
    buffer = io.BytesIO()
    with gzip.GzipFile(
        filename="", mode="wb", fileobj=buffer, mtime=0, compresslevel=9
    ) as compressed:
        compressed.write(data)
    return buffer.getvalue()


# ---------------------------------------------------------------------------
# CMake install staging
# ---------------------------------------------------------------------------

WEBFRAME_SYSTEM_NEEDED = ("libwebkit2gtk-4.1.so.0", "libgtk-3.so.0")
BUNDLED_RUNTIME_NAMES = (
    "libcef.",
    "chrome",
    "chromium",
    "icudtl.dat",
    "libnode.",
    "node",
    "nodejs",
    "webview2loader.dll",
)


def elf_needed(path: Path) -> set[str]:
    readelf = shutil.which("readelf")
    if readelf:
        result = run([readelf, "-d", str(path)], capture=True)
        needed: set[str] = set()
        for line in result.stdout.splitlines():
            match = re.search(r"\(NEEDED\).*\[([^\]]+)\]", line)
            if match:
                needed.add(match.group(1))
        return needed
    data = path.read_bytes()
    return {name for name in WEBFRAME_SYSTEM_NEEDED if name.encode() in data}


def check_webframe(prefix: Path, work: Path) -> None:
    tool = prefix / "bin/nifeweb-pack"
    helper = prefix / "share/nife/native/linux-x64/libnifeweb.so"
    neat_helper = prefix / "share/nife/native/linux-x64/libneatui.so"
    for path, label in ((tool, "nifeweb-pack"), (helper, "Linux WebFrame helper"),
                        (neat_helper, "Linux Neat helper")):
        if not path.is_file():
            raise SystemExit(f"staged payload missing {label}: {path}")
    version = run([tool, "--version"], capture=True).stdout.strip()
    if version != f"nifeweb-pack {VERSION}":
        raise SystemExit(
            f"staged nifeweb-pack reports {version!r}, expected {f'nifeweb-pack {VERSION}'!r}"
        )
    needed = elf_needed(helper)
    missing = [name for name in WEBFRAME_SYSTEM_NEEDED if name not in needed]
    if missing:
        raise SystemExit(
            "staged libnifeweb.so is the unsupported stub (missing system "
            f"{', '.join(missing)}); install pkg-config, libwebkit2gtk-4.1-dev "
            "and libgtk-3-dev and rebuild with NIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON"
        )
    for entry in prefix.rglob("*"):
        if not entry.is_file():
            continue
        name = entry.name.lower()
        if any(pattern in name for pattern in BUNDLED_RUNTIME_NAMES):
            raise SystemExit(f"staged toolchain bundles a runtime artifact: {entry}")
    with tempfile.TemporaryDirectory(dir=work) as temp:
        cwd = Path(temp)
        run([tool, "create", "demo", "--name", "Demo"], cwd=cwd, capture=True)
        run([tool, "pack", "demo", "-o", "demo.nwap"], cwd=cwd, capture=True)
        pack = cwd / "demo.nwap"
        if not pack.is_file() or not pack.read_bytes().startswith(b"NWPK"):
            raise SystemExit("staged nifeweb-pack did not produce an NWPK pack")
        probe = cwd / "webframe_probe.nife"
        probe.write_text(
            "namespace WebFrameProbe;\n"
            "using std;\n"
            "using WebFrame;\n"
            "public i32 Main() {\n"
            "    u64 host = WebFrame.Open(\"Probe\", 320, 200, \"missing.nwap\");\n"
            "    if (host != 0) { WebFrame.Close(host); }\n"
            "    return WebFrame.EventHeaderSize() == 16 ? 0 : 1;\n"
            "}\n",
            encoding="utf-8",
        )
        run([prefix / "bin/nifec", "--target", "linux-x64", "-o", cwd / "probe", probe], cwd=cwd)
        staged = cwd / "libnifeweb.so"
        if not staged.is_file():
            raise SystemExit("installed nifec did not stage libnifeweb.so from the native layout")
        if staged.read_bytes() != helper.read_bytes():
            raise SystemExit("staged libnifeweb.so differs from the installed helper")
        neat_probe = cwd / "neat_probe.nife"
        neat_probe.write_text(
            "namespace NeatProbe;\n"
            "using Neat;\n"
            "public i32 Main() { return Neat.Load(0, \"x\"); }\n",
            encoding="utf-8",
        )
        run([prefix / "bin/nifec", "--target", "linux-x64", "--native-dir",
             str(prefix / "share/nife/native/linux-x64"), "-o", cwd / "neat_probe", neat_probe], cwd=cwd)
        if not (cwd / "libneatui.so").is_file():
            raise SystemExit("installed nifec did not stage libneatui.so")


def check_libraries(prefix: Path, work: Path) -> None:
    source = REPO / "lib"
    installed = prefix / "share/nife/lib"
    names = sorted(path.stem for path in source.glob("*.nife"))
    actual = sorted(path.stem for path in installed.glob("*.nife"))
    if actual != names:
        raise SystemExit(f"staged library mismatch: {sorted(set(names) ^ set(actual))}")
    for name in names:
        filename = f"{name}.nife"
        if (installed / filename).read_bytes() != (source / filename).read_bytes():
            raise SystemExit(f"staged library differs from source: {filename}")

    nifec = prefix / "bin/nifec"
    with tempfile.TemporaryDirectory(dir=work) as temp:
        cwd = Path(temp)
        listed = run([nifec, "--list-libs"], cwd=cwd, capture=True).stdout.splitlines()
        if listed != names:
            raise SystemExit(f"staged --list-libs returned {listed!r}, expected {names!r}")
        probe = cwd / "probe.nife"
        probe.write_text(
            "using Graphics;\n"
            "public i32 Main() {\n"
            "    mut buffer canvas = Graphics.Create(3, 2);\n"
            "    return Graphics.Width(in canvas) - 3;\n"
            "}\n",
            encoding="utf-8",
        )
        run([nifec, "--target", "linux-x64", "-o", cwd / "probe", probe], cwd=cwd)
        run([cwd / "probe"], cwd=cwd)


class Stager:
    def __init__(self, work: Path, args: argparse.Namespace) -> None:
        self.work = work
        self.args = args
        self._build_dir: Path | None = None

    def build_dir(self) -> Path:
        if self._build_dir is not None:
            return self._build_dir
        if self.args.build_dir:
            candidate = Path(self.args.build_dir).resolve()
        else:
            repo_build = REPO / "build"
            candidate = repo_build if (repo_build / "CMakeCache.txt").exists() else self.work / "build"
        cache_exists = (candidate / "CMakeCache.txt").is_file()
        configure = ["cmake", "-S", str(REPO), "-B", str(candidate)]
        if not cache_exists:
            candidate.mkdir(parents=True, exist_ok=True)
            configure += ["-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF"]
        configure += [
            "-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON",
            f"-DNIFE_BUILD_VERSION={IDENTITY.display}",
        ]
        run(configure)
        run([
            "cmake", "--build", str(candidate),
            "--target", "nifec", "nifeweb", "neatui", "nifeweb-pack", "--parallel",
        ])
        for name in ("nifec", "nifeweb-pack"):
            if not (candidate / name).is_file():
                raise SystemExit(f"CMake build did not produce {candidate / name}")
        self._build_dir = candidate
        return candidate

    def stage(self, name: str) -> Path:
        prefix = self.work / name
        if prefix.exists():
            shutil.rmtree(prefix)
        run(["cmake", "--install", str(self.build_dir()), "--prefix", str(prefix)], capture=True)
        nifec = prefix / "bin" / "nifec"
        if not nifec.is_file():
            raise SystemExit("cmake install did not create bin/nifec")
        version = run([str(nifec), "--version"], capture=True).stdout.strip()
        expected = f"nifec {VERSION}"
        if version != expected:
            raise SystemExit(
                f"staged binary reports {version!r}, expected {expected!r}; "
                "rebuild the CMake build directory first"
            )
        required = [
            "share/nife/examples/wc.nife",
            "share/nife/shaders/vulkan.vert",
            "share/nife/engine/gameplay.nife",
            "share/doc/nife/README.md",
            "share/doc/nife/plans/README.md",
            "bin/nifeweb-pack",
            "share/nife/native/linux-x64/libnifeweb.so",
            "share/nife/native/linux-x64/libneatui.so",
        ]
        missing = [rel for rel in required if not (prefix / rel).is_file()]
        if missing:
            raise SystemExit(f"install staging missing: {', '.join(missing)}")
        check_libraries(prefix, self.work)
        check_webframe(prefix, self.work)
        return prefix


# ---------------------------------------------------------------------------
# Formats
# ---------------------------------------------------------------------------

def build_tarball(work: Path, args: argparse.Namespace, stager: Stager) -> Path:
    stage = stager.stage("stage-tarball")
    top = f"nife-{VERSION}-linux-x64"
    entries = collect_tree(stage, top)
    output = DIST / "linux" / f"{top}.tar.gz"
    write_tar_gz(output, entries)
    log(f"wrote {output.relative_to(REPO)}")
    return output


def build_src(work: Path, args: argparse.Namespace, stager: Stager | None = None) -> Path:
    del work, args, stager
    dirs, prefixes, suffixes, names = gitignore_excludes()

    def exclude(rel: str, is_dir: bool) -> bool:
        parts = rel.split("/")
        if any(part in dirs for part in parts):
            return True
        if any(rel == prefix or rel.startswith(prefix + "/") for prefix in prefixes):
            return True
        if not is_dir:
            name = parts[-1]
            if name in names or any(name.endswith(suffix) for suffix in suffixes):
                return True
        return False

    top = f"nife-{VERSION}"
    entries = collect_tree(REPO, top, exclude)
    output = DIST / "src" / f"{top}.tar.gz"
    write_tar_gz(output, entries)
    log(f"wrote {output.relative_to(REPO)}")
    return output


def ensure_src(work: Path, args: argparse.Namespace) -> Path:
    output = build_src(work, args)
    if getattr(args, "update_aur_checksum", False):
        if IDENTITY.is_nightly:
            log("nightly: skipping tracked packaging/aur checksum update")
        else:
            update_aur_checksum(sha256_file(output))
    return output


def pkgbuild_sha256() -> str:
    path = REPO / "packaging" / "aur" / "nife" / "PKGBUILD"
    match = re.search(
        r"^sha256sums=\('([0-9a-f]{64})'\)$",
        path.read_text(encoding="utf-8"),
        re.MULTILINE,
    )
    if not match:
        raise SystemExit(f"could not find sha256sums in {path.relative_to(REPO)}")
    return match.group(1)


def update_aur_checksum(digest: str) -> None:
    pkgbuild = REPO / "packaging" / "aur" / "nife" / "PKGBUILD"
    text = pkgbuild.read_text(encoding="utf-8")
    updated, count = re.subn(
        r"^sha256sums=\('[0-9a-f]{64}'\)$",
        f"sha256sums=('{digest}')",
        text,
        flags=re.MULTILINE,
    )
    if count != 1:
        raise SystemExit(f"could not update sha256sums in {pkgbuild.relative_to(REPO)}")
    pkgbuild.write_text(updated, encoding="utf-8")

    srcinfo = pkgbuild.with_name(".SRCINFO")
    if srcinfo.is_file():
        text = srcinfo.read_text(encoding="utf-8")
        updated, count = re.subn(
            r"^\tsha256sums = [0-9a-f]{64}$",
            f"\tsha256sums = {digest}",
            text,
            flags=re.MULTILINE,
        )
        if count != 1:
            raise SystemExit(f"could not update sha256sums in {srcinfo.relative_to(REPO)}")
        srcinfo.write_text(updated, encoding="utf-8")
    log(f"updated AUR checksum to {digest}")


def build_arch(work: Path, args: argparse.Namespace, stager: Stager | None = None) -> Path:
    del stager
    if not shutil.which("makepkg"):
        raise SystemExit("makepkg not found; Arch package can only be built on an Arch host")
    source_tar = ensure_src(work, args)
    pkgbuild_source = REPO / "packaging" / "aur" / "nife" / "PKGBUILD"
    pkgbuild_text: str | None = None
    if IDENTITY.is_nightly:
        digest = sha256_file(source_tar)
        pkgbuild_text = version_identity.render_pkgbuild(
            pkgbuild_source.read_text(encoding="utf-8"),
            IDENTITY,
            digest,
            source_tar.name,
        )
    else:
        expected = pkgbuild_sha256()
        actual = sha256_file(source_tar)
        if expected != actual:
            if args.update_aur_checksum:
                update_aur_checksum(actual)
                expected = actual
            else:
                raise SystemExit(
                    f"packaging/aur/nife/PKGBUILD sha256sums ({expected}) does not match "
                    f"{source_tar.relative_to(REPO)} ({actual}); rebuild the source tarball "
                    "and pass --update-aur-checksum (or update the PKGBUILD checksum)"
                )

    build_dir = work / "arch-build"
    output_dir = work / "arch-out"
    build_dir.mkdir(parents=True, exist_ok=True)
    output_dir.mkdir(parents=True, exist_ok=True)
    if pkgbuild_text is not None:
        (build_dir / "PKGBUILD").write_text(pkgbuild_text, encoding="utf-8")
    else:
        shutil.copy2(pkgbuild_source, build_dir / "PKGBUILD")
    shutil.copy2(source_tar, build_dir / source_tar.name)

    env = os.environ.copy()
    env["PKGDEST"] = str(output_dir)
    env.setdefault("PACKAGER", "Nife Maintainers <noreply@users.noreply.github.com>")
    run(
        ["makepkg", "--noconfirm", "--cleanbuild", "--clean"],
        cwd=build_dir,
        env=env,
    )
    expected_name = IDENTITY.arch_package
    built = output_dir / expected_name
    if not built.is_file():
        candidates = sorted(output_dir.glob("*.pkg.tar.*"))
        raise SystemExit(
            f"expected {expected_name}, found: {', '.join(p.name for p in candidates) or 'nothing'}"
        )
    output = DIST / "arch" / expected_name
    output.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built, output)
    log(f"wrote {output.relative_to(REPO)}")
    return output


def parse_control_stanzas(text: str) -> list[tuple[list[str], dict[str, str]]]:
    stanzas: list[tuple[list[str], dict[str, str]]] = []
    for block in re.split(r"\n[ \t]*\n", text.strip()):
        order: list[str] = []
        fields: dict[str, str] = {}
        last: str | None = None
        for line in block.splitlines():
            if line[:1] in (" ", "\t") and last is not None:
                fields[last] += "\n" + line
            elif ":" in line:
                key, value = line.split(":", 1)
                key = key.strip()
                if key not in fields:
                    order.append(key)
                fields[key] = value.strip()
                last = key
            else:
                raise SystemExit(f"invalid control line: {line!r}")
        stanzas.append((order, fields))
    return stanzas


def write_ar(output: Path, members: list[tuple[str, bytes]]) -> None:
    output.parent.mkdir(parents=True, exist_ok=True)
    temp = output.with_name(output.name + ".tmp")
    with temp.open("wb") as handle:
        handle.write(b"!<arch>\n")
        for name, data in members:
            if len(name) > 16:
                raise SystemExit(f"ar member name too long: {name}")
            header = (
                f"{name:<16}{0:<12}{0:<6}{0:<6}{'100644':<8}{len(data):<10}`\n"
            ).encode("ascii")
            assert len(header) == 60
            handle.write(header)
            handle.write(data)
            if len(data) % 2:
                handle.write(b"\n")
    temp.replace(output)


def md5_file(path: Path) -> str:
    digest = hashlib.md5()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def build_deb(work: Path, args: argparse.Namespace, stager: Stager) -> Path:
    del args
    stage = stager.stage("stage-deb")
    package_root = work / "deb-root"
    if package_root.exists():
        shutil.rmtree(package_root)
    (package_root / "usr").mkdir(parents=True)
    shutil.copytree(stage / "bin", package_root / "usr" / "bin")
    shutil.copytree(stage / "share", package_root / "usr" / "share")

    doc_dir = package_root / "usr" / "share" / "doc" / "nife"
    doc_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(REPO / "packaging" / "debian" / "copyright", doc_dir / "copyright")
    changelog_source = REPO / "packaging" / "debian" / "changelog"
    if IDENTITY.is_nightly:
        changelog_text = version_identity.render_deb_changelog(
            changelog_source.read_text(encoding="utf-8"), IDENTITY
        )
        version_match = re.search(
            r"^nife \(([^)]+)\)", changelog_text, re.MULTILINE
        )
        if not version_match:
            raise SystemExit("cannot parse generated nightly Debian changelog version")
        deb_version = version_match.group(1)
        if deb_version != IDENTITY.deb_version:
            raise SystemExit(
                f"generated Debian version {deb_version} does not match "
                f"{IDENTITY.deb_version}"
            )
        changelog = changelog_text.encode("utf-8")
    else:
        changelog = changelog_source.read_bytes()
        version_match = re.search(
            r"^nife \(([^)]+)\)", changelog.decode("utf-8"), re.MULTILINE
        )
        if not version_match:
            raise SystemExit("cannot parse package version from packaging/debian/changelog")
        deb_version = version_match.group(1)
        if not deb_version.startswith(f"{BASE_VERSION}-"):
            raise SystemExit(
                f"packaging/debian/changelog version {deb_version} does not match "
                f"VERSION {BASE_VERSION}"
            )
    (doc_dir / "changelog.Debian.gz").write_bytes(gzip_bytes(changelog))
    os.chmod(doc_dir / "copyright", 0o644)
    os.chmod(doc_dir / "changelog.Debian.gz", 0o644)

    stanzas = parse_control_stanzas(
        (REPO / "packaging" / "debian" / "control").read_text(encoding="utf-8")
    )
    source = next((fields for _, fields in stanzas if "Source" in fields), {})
    binary = next((fields for _, fields in stanzas if fields.get("Package") == "nife"), None)
    if binary is None:
        raise SystemExit("packaging/debian/control has no Package: nife stanza")
    if binary.get("Architecture") != "amd64":
        raise SystemExit("packaging/debian/control Architecture must be amd64")

    entries = collect_tree(package_root, ".")
    files = [
        (arc[2:] if arc.startswith("./") else arc, source_path)
        for arc, source_path, kind in entries
        if kind == "file"
    ]
    files.sort(key=lambda item: item[0])

    total_bytes = sum(source_path.stat().st_size for _, source_path in files)
    installed_size = (total_bytes + 1023) // 1024
    md5_lines = [f"{md5_file(source_path)}  {rel}" for rel, source_path in files]

    def field(key: str, default: str | None = None) -> str | None:
        return binary.get(key) or source.get(key) or default

    control_fields: list[tuple[str, str]] = [
        ("Package", "nife"),
        ("Version", deb_version),
        ("Architecture", "amd64"),
        ("Maintainer", field("Maintainer", "Nife Maintainers <noreply@users.noreply.github.com>") or ""),
        ("Installed-Size", str(installed_size)),
    ]
    for key in ("Depends", "Section", "Priority", "Homepage", "Description"):
        value = field(key)
        if value:
            control_fields.append((key, value))
    control_text = "".join(f"{key}: {value}\n" for key, value in control_fields)

    control_dir = work / "deb-control"
    if control_dir.exists():
        shutil.rmtree(control_dir)
    control_dir.mkdir(parents=True)
    (control_dir / "control").write_text(control_text, encoding="utf-8")
    (control_dir / "md5sums").write_text("\n".join(md5_lines) + "\n", encoding="utf-8")
    os.chmod(control_dir / "control", 0o644)
    os.chmod(control_dir / "md5sums", 0o644)

    control_entries = collect_tree(control_dir, ".")
    control_xz = tar_xz_bytes(control_entries)
    data_xz = tar_xz_bytes(entries)

    output = DIST / "deb" / f"nife_{deb_version}_amd64.deb"
    write_ar(output, [
        ("debian-binary", b"2.0\n"),
        ("control.tar.xz", control_xz),
        ("data.tar.xz", data_xz),
    ])
    log(f"wrote {output.relative_to(REPO)}")
    return output


def build_rpm(work: Path, args: argparse.Namespace, stager: Stager | None = None) -> Path:
    del stager
    if args.no_containers:
        raise SystemExit("RPM format requires podman (do not pass --no-containers)")
    if not podman_available():
        raise SystemExit("podman is not available; RPM build needs a Fedora container")
    source_tar = ensure_src(work, args)
    topdir = work / "rpmbuild"
    for name in ("BUILD", "BUILDROOT", "RPMS", "SOURCES", "SPECS", "SRPMS"):
        (topdir / name).mkdir(parents=True, exist_ok=True)
    shutil.copy2(source_tar, topdir / "SOURCES" / source_tar.name)
    spec_source = REPO / "packaging" / "rpm" / "nife.spec"
    if IDENTITY.is_nightly:
        spec_text = version_identity.render_rpm_spec(
            spec_source.read_text(encoding="utf-8"), IDENTITY, source_tar.name
        )
        (topdir / "SPECS" / "nife.spec").write_text(spec_text, encoding="utf-8")
    else:
        shutil.copy2(spec_source, topdir / "SPECS" / "nife.spec")

    script = (
        "set -euo pipefail; "
        "dnf install -y rpm-build cmake gcc-c++ libstdc++-static make "
        "pkgconf-pkg-config webkit2gtk4.1-devel gtk3-devel >/dev/null; "
        "rpmbuild -ba --define '_topdir /work' /work/SPECS/nife.spec"
    )
    log(f"building RPM in {FEDORA_IMAGE}")
    run(
        [
            "podman", "run", "--rm", "-v", f"{topdir}:/work",
            FEDORA_IMAGE, "bash", "-lc", script,
        ],
        capture=True,
        timeout=1800,
    )
    expected_name = IDENTITY.rpm_package
    candidates = sorted(
        path for path in (topdir / "RPMS").rglob("*.rpm")
        if not path.name.endswith(".src.rpm")
    )
    built = next((path for path in candidates if path.name == expected_name), None)
    if built is None:
        raise SystemExit(
            f"expected {expected_name}, found: "
            f"{', '.join(p.name for p in candidates) or 'nothing'}"
        )
    output = DIST / "rpm" / expected_name
    output.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built, output)
    log(f"wrote {output.relative_to(REPO)}")
    return output


def build_appimage(work: Path, args: argparse.Namespace, stager: Stager) -> Path:
    stage = stager.stage("stage-appimage")
    appdir = work / "AppDir"
    if appdir.exists():
        shutil.rmtree(appdir)
    (appdir / "usr").mkdir(parents=True)
    shutil.copytree(stage / "bin", appdir / "usr" / "bin")
    shutil.copytree(stage / "share", appdir / "usr" / "share")

    assets = REPO / "packaging" / "appimage"
    shutil.copy2(assets / "AppRun", appdir / "AppRun")
    os.chmod(appdir / "AppRun", 0o755)
    shutil.copy2(assets / "nife.desktop", appdir / "nife.desktop")
    shutil.copy2(assets / "nife.png", appdir / "nife.png")
    os.chmod(appdir / "nife.desktop", 0o644)
    os.chmod(appdir / "nife.png", 0o644)
    (appdir / "usr" / "share" / "applications").mkdir(parents=True, exist_ok=True)
    (appdir / "usr" / "share" / "icons" / "hicolor" / "256x256" / "apps").mkdir(
        parents=True, exist_ok=True
    )
    shutil.copy2(assets / "nife.desktop", appdir / "usr" / "share" / "applications" / "nife.desktop")
    shutil.copy2(
        assets / "nife.png",
        appdir / "usr" / "share" / "icons" / "hicolor" / "256x256" / "apps" / "nife.png",
    )

    tool_override = os.environ.get("APPIMAGETOOL")
    if tool_override:
        tool = Path(tool_override).resolve()
        if not tool.is_file():
            raise SystemExit(f"APPIMAGETOOL does not exist: {tool}")
    else:
        tool = work / "appimagetool-x86_64.AppImage"
        log(f"downloading {APPIMAGETOOL_URL}")
        run([
            "curl", "-fL", "--retry", "3", "--connect-timeout", "20",
            "--max-time", "240", "-o", str(tool), APPIMAGETOOL_URL,
        ], capture=True, timeout=300)
        os.chmod(tool, 0o755)
    actual_tool_sha = sha256_file(tool)
    if actual_tool_sha != APPIMAGETOOL_SHA256:
        raise SystemExit(
            f"appimagetool sha256 mismatch: got {actual_tool_sha}, expected {APPIMAGETOOL_SHA256}"
        )

    output = DIST / "appimage" / f"Nife-{VERSION}-x86_64.AppImage"
    output.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["ARCH"] = "x86_64"
    env["APPIMAGE_EXTRACT_AND_RUN"] = "1"
    run([str(tool), "--no-appstream", str(appdir), str(output)], env=env, timeout=600)
    if not output.is_file():
        raise SystemExit(f"appimagetool did not produce {output}")
    os.chmod(output, 0o755)
    log(f"wrote {output.relative_to(REPO)}")
    return output


def build_nix(work: Path, args: argparse.Namespace, stager: Stager | None = None) -> Path | None:
    del stager
    for rel in ("flake.nix", "nix/package.nix"):
        if not (REPO / rel).is_file():
            raise SystemExit(f"missing Nix packaging file: {rel}")
    if args.no_containers or not podman_available():
        log("nix: flake files present; container validation skipped")
        return None

    source_tar = ensure_src(work, args)
    source_root = work / "nix-src"
    if source_root.exists():
        shutil.rmtree(source_root)
    source_root.mkdir(parents=True)
    with tarfile.open(source_tar, "r:gz") as archive:
        try:
            archive.extractall(source_root, filter="data")
        except TypeError:
            archive.extractall(source_root)
    extracted = source_root / IDENTITY.source_top

    nix_flags = "--extra-experimental-features 'nix-command flakes'"
    steps = [
        f"nix {nix_flags} eval --no-write-lock-file --raw "
        "path:/src#packages.x86_64-linux.default.name; echo",
        f"nix {nix_flags} eval --no-write-lock-file --raw "
        "path:/src#packages.x86_64-linux.default.meta.mainProgram; echo",
    ]
    if args.nix_build:
        steps.extend([
            f"out=$(nix {nix_flags} build --no-link --no-write-lock-file "
            "path:/src#packages.x86_64-linux.default --print-out-paths)",
            '"$out/bin/nifec" --version',
            '"$out/bin/nifec" --list-libs',
            f'test "$("$out/bin/nifeweb-pack" --version)" = "nifeweb-pack {BASE_VERSION}"',
            'test -f "$out/share/nife/native/linux-x64/libnifeweb.so"',
            'test -f "$out/share/nife/native/linux-x64/libneatui.so"',
            '"$out/bin/nifec" --target linux-x64 -o /tmp/codec "$out/share/nife/examples/codec.nife"',
            'test "$(/tmp/codec base64 nife)" = bmlmZQ==',
        ])
    script = "set -euo pipefail; export NIX_CONFIG='experimental-features = nix-command flakes'; " + "; ".join(steps)
    log(f"validating Nix flake in {NIX_IMAGE}{' (including build)' if args.nix_build else ''}")
    result = run(
        [
            "podman", "run", "--rm", "-v", f"{extracted}:/src:ro",
            NIX_IMAGE, "bash", "-lc", script,
        ],
        capture=True,
        timeout=2400 if args.nix_build else 900,
    )
    lines = [line.strip() for line in (result.stdout or "").splitlines() if line.strip()]
    if len(lines) < 2:
        raise SystemExit(f"unexpected nix eval output: {lines!r}")
    if lines[0] != f"nife-{BASE_VERSION}" or lines[1] != "nifec":
        raise SystemExit(f"unexpected nix eval values: {lines[:2]!r}")
    if args.nix_build:
        expected = [f"nifec {BASE_VERSION}", *sorted(path.stem for path in (REPO / "lib").glob("*.nife"))]
        if lines[2:] != expected:
            raise SystemExit(f"unexpected Nix compiler version or library list: {lines[2:]!r}")
    log("nix: flake evaluation passed" + (" and package build passed" if args.nix_build else ""))
    return None


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def parse_formats(value: str) -> tuple[list[str], bool]:
    requested = {part.strip().lower() for part in value.split(",") if part.strip()}
    if not requested:
        raise SystemExit("--format must not be empty")
    all_requested = "all" in requested
    if all_requested:
        requested = set(ALL_FORMATS)
    unknown = requested - set(ALL_FORMATS)
    if unknown:
        raise SystemExit(
            f"unknown format(s): {', '.join(sorted(unknown))}; "
            f"choose from all, {', '.join(ALL_FORMATS)}"
        )
    return [name for name in ALL_FORMATS if name in requested], all_requested


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--format",
        default="all",
        help="comma-separated formats: all,tarball,src,arch,deb,rpm,appimage,nix "
             "(default: all)",
    )
    parser.add_argument(
        "--no-containers",
        action="store_true",
        help="skip podman-based work (RPM build and Nix container validation)",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        help="existing CMake build directory containing nifec "
             "(default: repo/build if built, otherwise a temporary build)",
    )
    parser.add_argument(
        "--nix-build",
        action="store_true",
        help="with the nix format, build the Nix package in the container",
    )
    parser.add_argument(
        "--update-aur-checksum",
        action="store_true",
        help="write the source tarball sha256 into packaging/aur/nife/{PKGBUILD,.SRCINFO}",
    )
    args = parser.parse_args()

    formats, all_requested = parse_formats(args.format)
    if args.no_containers and "rpm" in formats:
        if all_requested:
            log("skipping rpm format (--no-containers)")
            formats.remove("rpm")
        else:
            raise SystemExit("rpm format requires podman; remove --no-containers")

    if not formats:
        log("nothing to do")
        return 0

    if TMP_BASE is not None:
        TMP_BASE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="nife-linux-", dir=TMP_BASE) as temp:
        work = Path(temp)
        stager = Stager(work, args)
        artifacts: list[Path] = []
        for fmt in formats:
            log(f"=== {fmt} ===")
            if fmt == "tarball":
                artifacts.append(build_tarball(work, args, stager))
            elif fmt == "src":
                artifacts.append(ensure_src(work, args))
            elif fmt == "arch":
                artifacts.append(build_arch(work, args))
            elif fmt == "deb":
                artifacts.append(build_deb(work, args, stager))
            elif fmt == "rpm":
                artifacts.append(build_rpm(work, args))
            elif fmt == "appimage":
                artifacts.append(build_appimage(work, args, stager))
            elif fmt == "nix":
                result = build_nix(work, args)
                if result is not None:
                    artifacts.append(result)

    if artifacts:
        log("artifacts:")
        for path in artifacts:
            size = path.stat().st_size
            log(f"  {path.relative_to(REPO)}  {size} bytes  sha256={sha256_file(path)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
