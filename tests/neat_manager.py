#!/usr/bin/env python3
"""Deterministic checks for the native Neat Nife Installation Manager."""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import xml.etree.ElementTree as ET
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANAGER_NATIVE = ROOT / "manager-native"
HELPERS = ("libneatui.so", "libnifeinstall.so")
FORBIDDEN = ("libnifeweb.so", "nifeweb.dll", ".nwap")

REQUIRED_IDS = (
    "refresh-releases", "refresh-root", "select-all", "install", "repair", "uninstall",
    "set-default", "open-folder", "banner", "banner-text", "banner-dismiss",
    "release-title", "release-notes", "badge-channel", "badge-state", "release-meta",
    "root-path", "root-hint", "status-text", "progress", "release-list",
    "components-count", "components-note", "components-scroll",
)
for _i in range(8):
    REQUIRED_IDS += (f"release-slot-{_i}", f"release-{_i}", f"release-{_i}-channel",
                     f"release-{_i}-status", f"release-{_i}-meta")
for _name in ("compiler", "libraries", "examples", "engine", "docs"):
    REQUIRED_IDS += (f"comp-slot-{_name}", f"comp-{_name}")
for _i in range(48):
    REQUIRED_IDS += (f"comp-slot-lib-{_i}", f"comp-lib-{_i}")

REQUIRED_ACTIONS = {
    "refresh-releases": "refresh-releases",
    "refresh-root": "refresh-root",
    "select-all": "select-all",
    "install": "install",
    "repair": "repair",
    "uninstall": "uninstall",
    "set-default": "set-default",
    "open-folder": "open-folder",
    "banner-dismiss": "dismiss-banner",
}
for _i in range(8):
    REQUIRED_ACTIONS[f"release-{_i}"] = "select-release"


def run(cmd, *, cwd=None, env=None, timeout=180, status=0):
    proc = subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None, env=env,
                          capture_output=True, text=True, timeout=timeout)
    if proc.returncode != status:
        raise AssertionError(
            f"{cmd} failed with {proc.returncode} (expected {status})\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return proc


def tool_exists(name: str) -> bool:
    return shutil.which(name) is not None


def find_build_helpers(build_dir: Path) -> Path:
    candidates = [
        build_dir / "share" / "nife" / "native" / "linux-x64",
        build_dir,
    ]
    for directory in candidates:
        if all((directory / name).is_file() for name in HELPERS):
            return directory
    raise AssertionError(
        f"missing Linux Neat/installer helpers under {build_dir}; build targets nifec, neatui, nifeinstall"
    )


def readelf_needed(path: Path) -> set[str] | None:
    if not tool_exists("readelf"):
        return None
    proc = run(["readelf", "-d", path])
    needed = set()
    for line in proc.stdout.splitlines():
        match = re.search(r"\(NEEDED\).*\[([^\]]+)\]", line)
        if match:
            needed.add(match.group(1))
    return needed


def readelf_runpaths(path: Path) -> list[str] | None:
    if not tool_exists("readelf"):
        return None
    proc = run(["readelf", "-d", path])
    paths: list[str] = []
    for line in proc.stdout.splitlines():
        match = re.search(r"\((?:RUNPATH|RPATH)\).*\[([^\]]*)\]", line)
        if match:
            paths.extend(part for part in match.group(1).split(":") if part)
    return paths


def undefined_symbols(path: Path) -> set[str] | None:
    if not tool_exists("nm"):
        return None
    proc = run(["nm", "-D", "--undefined-only", path])
    names = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2:
            names.add(parts[-1].split("@")[0])
    return names


def check_no_forbidden(paths: list[Path], where: str) -> None:
    for path in paths:
        lower = path.name.lower()
        if any(token in lower for token in FORBIDDEN):
            raise AssertionError(f"forbidden WebFrame/asset file in {where}: {path.name}")


def check_elf_no_webframe(executable: Path, where: str) -> None:
    needed = readelf_needed(executable)
    if needed is not None:
        for name in needed:
            if "nifeweb" in name.lower() or "webframe" in name.lower():
                raise AssertionError(f"{where} links WebFrame library {name}")
        missing = [name for name in HELPERS if name not in needed]
        if missing:
            raise AssertionError(f"{where} missing DT_NEEDED helpers: {missing}")
        runpaths = readelf_runpaths(executable) or []
        if "$ORIGIN" not in runpaths:
            raise AssertionError(f"{where} RUNPATH lacks $ORIGIN: {runpaths}")
    data = executable.read_bytes().lower()
    if b"libnifeweb" in data or b"nifeweb.dll" in data:
        raise AssertionError(f"{where} references libnifeweb")
    undefined = undefined_symbols(executable)
    if undefined:
        for name in undefined:
            if "nifeweb" in name.lower():
                raise AssertionError(f"{where} has undefined WebFrame symbol {name}")


def build_manager_app(nifec: Path, native_dir: Path, out_dir: Path, target: str = "linux-x64") -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    executable = out_dir / ("nife-installation-manager-native" if target == "linux-x64"
                            else "nife-installation-manager-native.exe")
    proc = run([
        nifec, "--target", target, "--lib-dir", ROOT / "lib", "--native-dir", native_dir,
        "-o", executable,
        MANAGER_NATIVE / "src" / "main.nife",
        MANAGER_NATIVE / "src" / "manager_core.nife",
    ], timeout=240)
    if not executable.is_file():
        raise AssertionError(f"nifec did not produce {executable}: {proc.stdout} {proc.stderr}")
    return executable


def check_sources() -> None:
    main_src = (MANAGER_NATIVE / "src" / "main.nife").read_text(encoding="utf-8")
    core_src = (MANAGER_NATIVE / "src" / "manager_core.nife").read_text(encoding="utf-8")
    for source_name, source in (("main.nife", main_src), ("manager_core.nife", core_src)):
        if re.search(r"^\s*using\s+WebFrame\s*;", source, re.M):
            raise AssertionError(f"{source_name} imports WebFrame")
        if "WebFrame." in source or ".nwap" in source:
            raise AssertionError(f"{source_name} references WebFrame/.nwap")
    if "using Neat;" not in main_src or "nifeinstall_send" not in main_src:
        raise AssertionError("main.nife must use Neat and the nifeinstall ABI")
    vis_start = main_src.find("private bool AppendVisibilityItem")
    vis_end = main_src.find("private void SendVisibilityList", vis_start)
    if vis_start < 0 or vis_end <= vis_start:
        raise AssertionError("main.nife visibility builder not found")
    vis_block = main_src[vis_start:vis_end]
    if "AppendReleaseContainerId" not in vis_block or "AppendComponentContainerId" not in vis_block:
        raise AssertionError("visibility commands must target slot containers (release-slot-N/comp-slot-*)")
    if "AppendReleaseSlotId" in vis_block or "AppendComponentSlotId" in vis_block:
        raise AssertionError("visibility commands must not target controls instead of hidden slot containers")
    for helper in ("IsValidRange", "TryGetField", "ArrayLengthBytes", "ArrayItemBytes",
                   "DecodeStringBytes"):
        json_src = (ROOT / "lib" / "Json.nife").read_text(encoding="utf-8")
        if f" {helper}(" not in json_src:
            raise AssertionError(f"lib/Json.nife is missing helper {helper}")


def check_ui_assets(work: Path) -> None:
    xml_path = MANAGER_NATIVE / "app.ui.xml"
    css_path = MANAGER_NATIVE / "app.ui.css"
    icon_path = MANAGER_NATIVE / "icon.png"
    for path in (xml_path, css_path, icon_path):
        if not path.is_file() or path.stat().st_size == 0:
            raise AssertionError(f"missing native manager asset: {path.relative_to(ROOT)}")
    if not icon_path.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"):
        raise AssertionError("manager-native/icon.png is not a PNG")
    tree = ET.parse(xml_path)
    root = tree.getroot()
    if root.tag != "ui":
        raise AssertionError("app.ui.xml root must be <ui>")
    elements = {}
    for element in root.iter():
        node_id = element.attrib.get("id")
        if node_id:
            if node_id in elements:
                raise AssertionError(f"duplicate id in app.ui.xml: {node_id}")
            elements[node_id] = element
        if element.tag in ("webview", "webframe"):
            raise AssertionError("native manager markup must not contain webview/webframe")
    missing = [node_id for node_id in REQUIRED_IDS if node_id not in elements]
    if missing:
        raise AssertionError(f"app.ui.xml missing required ids: {missing[:12]}")
    for node_id, action in REQUIRED_ACTIONS.items():
        actual = elements[node_id].attrib.get("action")
        if actual != action:
            raise AssertionError(f"{node_id} action is {actual!r}, expected {action!r}")
    for node_id in ("comp-compiler", "comp-lib-0", "comp-lib-47"):
        if elements[node_id].tag != "checkbox":
            raise AssertionError(f"{node_id} must be a checkbox")
    if elements["progress"].tag != "progress" or elements["progress"].attrib.get("max") != "100":
        raise AssertionError("progress must be a 0..100 progress bar")
    css = css_path.read_text(encoding="utf-8")
    if ".hidden" not in css or "display: none" not in css:
        raise AssertionError("app.ui.css must define .hidden { display: none; }")
    if ".neat-theme-light" not in css:
        raise AssertionError("app.ui.css must include light theme variable overrides")
    preview = work / "ui-preview"
    run([sys.executable, ROOT / "tools" / "neat" / "neat.py", "build", xml_path,
         "--css", css_path, "-o", preview], timeout=60)
    run([sys.executable, ROOT / "tools" / "neat" / "neat.py", "build", xml_path,
         "--css", css_path, "-o", work / "ui-preview-strict"], timeout=60)


def check_native_doc_probe(work: Path) -> None:
    compiler = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        print("neat_manager: native doc probe skipped (no C++ compiler)")
        return
    source = work / "neat_doc_probe.cpp"
    source.write_text(
        '#include "neat_doc.h"\n'
        '#include <cstdio>\n'
        '#include <string>\n'
        'int main(int argc, char **argv) {\n'
        '  std::string error;\n'
        '  auto doc = neatu::loadDocument(argv[1], argv[2], error);\n'
        '  if (!doc) { std::fprintf(stderr, "%s\\n", error.c_str()); return 1; }\n'
        '  neatu::layoutDocument(*doc, 1200, 780);\n'
        '  if (!doc->root || doc->root->rect.w != 1200 || doc->root->rect.h != 780) return 2;\n'
        '  if (argc > 3 && doc->root->style.bg != argv[3]) return 6;\n'
        '  const char *ids[] = {"release-list", "release-0", "release-slot-0", "comp-compiler",\n'
        '    "comp-lib-0", "comp-lib-47", "progress", "install", "banner"};\n'
        '  for (int i = 0; i < 9; ++i) if (!neatu::findById(*doc, ids[i])) {\n'
        '    std::fprintf(stderr, "missing id %s\\n", ids[i]); return 3;\n'
        '  }\n'
        '  auto *releaseSlot = neatu::findById(*doc, "release-slot-0");\n'
        '  auto *standard = neatu::findById(*doc, "comp-slot-compiler");\n'
        '  auto *library = neatu::findById(*doc, "comp-slot-lib-0");\n'
        '  auto *banner = neatu::findById(*doc, "banner");\n'
        '  if (!releaseSlot->style.hidden || standard->style.hidden || !library->style.hidden ||\n'
        '      !banner->style.hidden) return 4;\n'
        '  if (neatu::findById(*doc, "progress")->style.min_h <= 0) return 5;\n'
        '  auto *releaseButton = neatu::findById(*doc, "release-0");\n'
        '  if (!releaseButton || !releaseButton->parent || releaseButton->parent->id != "release-slot-0") return 7;\n'
        '  auto *libraryCheck = neatu::findById(*doc, "comp-lib-0");\n'
        '  if (!libraryCheck || !libraryCheck->parent || libraryCheck->parent->id != "comp-slot-lib-0") return 8;\n'
        '  auto *standardCheck = neatu::findById(*doc, "comp-compiler");\n'
        '  if (!standardCheck || !standardCheck->parent || standardCheck->parent->id != "comp-slot-compiler") return 9;\n'
        '  std::printf("neat-doc-probe: ok\\n");\n'
        '  return 0;\n'
        '}\n',
        encoding="utf-8",
    )
    probe = work / "neat_doc_probe"
    run([compiler, "-std=c++20", "-I", ROOT / "native" / "neat", source,
         ROOT / "native" / "neat" / "neat_doc.cpp", "-o", probe], timeout=120)
    proc = run([probe, MANAGER_NATIVE / "app.ui.xml", MANAGER_NATIVE / "app.ui.css", "#1f222a"], timeout=30)
    if "neat-doc-probe: ok" not in proc.stdout:
        raise AssertionError(f"native doc probe did not report ok: {proc.stdout} {proc.stderr}")
    light_xml = work / "app.light.ui.xml"
    light_xml.write_text(
        (MANAGER_NATIVE / "app.ui.xml").read_text(encoding="utf-8").replace('theme="dark"', 'theme="light"', 1),
        encoding="utf-8",
    )
    proc = run([probe, light_xml, MANAGER_NATIVE / "app.ui.css", "#f3f4f7"], timeout=30)
    if "neat-doc-probe: ok" not in proc.stdout:
        raise AssertionError(f"native doc light probe did not report ok: {proc.stdout} {proc.stderr}")
    cmd_source = work / "host_command_probe.cpp"
    cmd_source.write_text(r"""#include "neat_doc.h"
#include <cstdio>
#include <string>
int main() {
  neatu::HostCommand c;
  if (!neatu::parseHostCommand("{\"neat\":\"visible\",\"visible\":true,\"ids\":[\"comp-slot-lib-0\",\"comp-slot-lib-1\"]}", c)) return 1;
  if (c.kind != "visible" || !c.visible || c.ids.size() != 2 || c.ids[0] != "comp-slot-lib-0" || c.ids[1] != "comp-slot-lib-1") return 2;
  if (!neatu::parseHostCommand("{\"neat\":\"class\",\"ids\":[\"release-0\",\"release-1\"],\"add\":[\"selected\"]}", c)) return 3;
  if (c.kind != "class" || c.ids.size() != 2 || c.add_classes.size() != 1 || c.add_classes[0] != "selected") return 4;
  if (!neatu::parseHostCommand("{\"neat\":\"value\",\"id\":\"progress\",\"value\":42}", c)) return 5;
  if (c.kind != "value" || !c.has_value || c.value != "42") return 6;
  if (!neatu::parseHostCommand("{\"neat\":\"update\",\"id\":\"comp-compiler\",\"text\":\"Compiler\"}", c)) return 7;
  if (c.kind != "update" || !c.has_text || c.text != "Compiler") return 8;
  if (!neatu::parseHostCommand("{\"neat\":\"visible\",\"ids\":[\"ok\",\"bad id\",\"1bad\",\"\"],\"visible\":true}", c)) return 9;
  if (c.ids.size() != 1 || c.ids[0] != "ok") return 10;
  if (!neatu::parseHostCommand("{\"neat\":\"value\",\"id\":\"comp-compiler\",\"checked\":true,\"disabled\":false}", c)) return 11;
  if (!c.has_checked || !c.checked || !c.has_disabled || c.disabled) return 12;
  std::printf("host-command-probe: ok\n");
  return 0;
}
""", encoding="utf-8")
    cmd_probe = work / "host_command_probe"
    run([compiler, "-std=c++20", "-I", ROOT / "native" / "neat", cmd_source,
         ROOT / "native" / "neat" / "neat_doc.cpp", "-o", cmd_probe], timeout=120)
    proc = run([cmd_probe], timeout=30)
    if "host-command-probe: ok" not in proc.stdout:
        raise AssertionError(f"host command parser probe did not report ok: {proc.stdout} {proc.stderr}")


def check_core_tests(nifec: Path, build_dir: Path, work: Path, args) -> None:
    core_sources = [ROOT / "tests" / "apps" / "native_manager_core.nife",
                    MANAGER_NATIVE / "src" / "manager_core.nife"]
    linux_bin = work / "core_test"
    run([nifec, "--target", "linux-x64", "--lib-dir", ROOT / "lib", "-o", linux_bin, *core_sources],
        timeout=180)
    proc = run([linux_bin], timeout=60)
    if "native-manager-core: ok" not in proc.stdout:
        raise AssertionError(f"Linux core test did not report ok: {proc.stdout} {proc.stderr}")
    print("neat_manager: Linux core/state/protocol tests passed")

    windows_bin = work / "core_test.exe"
    run([nifec, "--target", "windows-x64", "--lib-dir", ROOT / "lib", "-o", windows_bin, *core_sources],
        timeout=180)
    if args.no_windows:
        print("neat_manager: Windows core compile passed; Wine run skipped (--no-windows)")
        return
    wine = shutil.which("wine")
    if not wine:
        print("neat_manager: Windows core compile passed; Wine unavailable, run skipped")
        return
    env = os.environ.copy()
    env["WINEDEBUG"] = "-all"
    proc = run([wine, windows_bin], env=env, timeout=90)
    if "native-manager-core: ok" not in proc.stdout:
        raise AssertionError(f"Windows core test did not report ok: {proc.stdout} {proc.stderr}")
    print("neat_manager: Windows core test passed under Wine")


def check_linux_build(nifec: Path, build_helpers: Path, work: Path) -> None:
    out = work / "linux-out"
    executable = build_manager_app(nifec, build_helpers, out, "linux-x64")
    for name in HELPERS:
        staged = out / name
        if not staged.is_file():
            raise AssertionError(f"nifec did not stage {name}")
        if staged.read_bytes() != (build_helpers / name).read_bytes():
            raise AssertionError(f"staged {name} differs from build helper")
    entries = sorted(path.name for path in out.iterdir())
    check_no_forbidden([out / name for name in entries], "nifec output")
    check_elf_no_webframe(executable, "native manager executable")
    print("neat_manager: Linux app build/staging passed")


def check_windows_build(nifec: Path, build_dir: Path, win_native: Path | None, work: Path) -> None:
    native = win_native
    if native is None:
        candidate = build_dir / "share" / "nife" / "native" / "windows-x64"
        if (candidate / "neatui.dll").is_file():
            native = candidate
    if native is None or not (native / "neatui.dll").is_file():
        print("neat_manager: Windows app compile skipped (no Windows neatui.dll staged)")
        return
    out = work / "windows-out"
    out.mkdir(parents=True, exist_ok=True)
    executable = build_manager_app(nifec, native, out, "windows-x64")
    if not executable.is_file() or (executable.stat().st_size < 1024):
        raise AssertionError("Windows app.exe was not produced")
    if not (out / "neatui.dll").is_file():
        raise AssertionError("Windows app compile did not stage neatui.dll")
    staged_names = [p.name for p in out.iterdir()]
    check_no_forbidden(list(out.iterdir()), "Windows nifec output")
    if any("webframe" in name.lower() for name in staged_names):
        raise AssertionError(f"Windows app staged WebFrame files: {staged_names}")
    if b"nifeweb.dll" in executable.read_bytes().lower():
        raise AssertionError("Windows app.exe references nifeweb.dll")
    print("neat_manager: Windows app compile/staging passed")


def check_packaging(nifec: Path, build_dir: Path, work: Path) -> None:
    out = work / "packaged-native-manager"
    script = ROOT / "packaging" / "linux" / "build_native_manager.py"
    run([sys.executable, script, "--build-dir", build_dir, "--skip-build", "--output", out],
        timeout=300)
    required = [
        out / "AppRun",
        out / "app.ui.xml",
        out / "app.ui.css",
        out / "icon.png",
        out / "nife-installation-manager-native",
        out / HELPERS[0],
        out / HELPERS[1],
        out / "nife-installation-manager-native.desktop",
        out / "nife-installation-manager-native.png",
    ]
    for path in required:
        if not path.is_file():
            raise AssertionError(f"packaged app directory missing {path.name}")
    check_no_forbidden(list(out.rglob("*")), "packaged app directory")
    check_elf_no_webframe(out / "nife-installation-manager-native", "packaged native manager")
    run([sys.executable, script, "--build-dir", build_dir, "--skip-build", "--output", out], timeout=300)
    unsafe = work / "unsafe-output-target"
    unsafe.mkdir()
    sentinel = unsafe / "keep.txt"
    sentinel.write_text("keep", encoding="utf-8")
    proc = subprocess.run(
        [sys.executable, str(script), "--build-dir", str(build_dir), "--skip-build", "--output", str(unsafe)],
        capture_output=True, text=True, timeout=120,
    )
    if proc.returncode == 0:
        raise AssertionError("packaging script should refuse to replace a non-manager output directory")
    if not sentinel.is_file() or sentinel.read_text(encoding="utf-8") != "keep":
        raise AssertionError("packaging script modified an existing non-manager output directory")
    print("neat_manager: packaging appdir passed")


def load_helper_module():
    spec = importlib.util.spec_from_file_location(
        "installation_manager_linux", ROOT / "tests" / "installation_manager_linux.py"
    )
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


def check_helper_fixtures(helper: Path, work: Path) -> None:
    mod = load_helper_module()
    home = work / "helper-home"
    web = work / "helper-web"
    home.mkdir()
    handler = partial(SimpleHTTPRequestHandler, directory=str(web))
    saved = {key: os.environ.get(key) for key in (
        "HOME", "XDG_DATA_HOME", "NIFE_MANAGER_API_BASE", "NIFE_MANAGER_RAW_BASE",
        "NIFE_MANAGER_NO_DESKTOP", "NIFE_INSTALL_ROOT", "no_proxy",
    )}
    try:
        with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            base = f"http://127.0.0.1:{server.server_port}"
            mod.fixtures(web, base)
            os.environ.pop("NIFE_INSTALL_ROOT", None)
            os.environ.update(
                HOME=str(home), XDG_DATA_HOME=str(home / "data"),
                NIFE_MANAGER_API_BASE=base, NIFE_MANAGER_RAW_BASE=base,
                NIFE_MANAGER_NO_DESKTOP="1", no_proxy="127.0.0.1",
            )
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                manager = mod.Manager(helper)
                try:
                    request = manager.request
                    snapshot = request("snapshot")
                    if Path(snapshot["root"]) != home / "data" / "nife" or snapshot["installed"]:
                        raise AssertionError(f"unexpected initial snapshot: {snapshot}")
                    error = request("set_default", mod.STABLE, fail=True)
                    if "compiler" not in error.lower():
                        raise AssertionError(f"unexpected set_default error: {error!r}")
                    releases = {item["id"]: item for item in request("refresh")["releases"]}
                    for key in (mod.STABLE, "nightly", mod.LEGACY):
                        if key not in releases:
                            raise AssertionError(f"fixture release missing: {key}")
                    catalog = request("catalog", mod.STABLE)
                    components = {item["id"]: item for item in catalog["components"]}
                    if catalog["legacy"] or "lib-vector" not in components:
                        raise AssertionError("unexpected stable catalog")
                    if "lib-math" not in components["lib-vector"]["requires"]:
                        raise AssertionError("fixture dependency missing in catalog")
                    snapshot = request("install", mod.STABLE, components=["compiler", "lib-vector"])
                    installed = {item["id"]: item for item in snapshot["installed"]}
                    if mod.STABLE not in installed:
                        raise AssertionError("installed stable release missing from snapshot")
                    expected = {"compiler", "lib-math", "lib-vector"}
                    if not expected.issubset(set(installed[mod.STABLE]["components"])):
                        raise AssertionError(f"dependencies not installed: {installed[mod.STABLE]}")
                    if request("set_default", mod.STABLE)["defaultVersion"] != mod.STABLE:
                        raise AssertionError("set_default did not update defaultVersion")
                    catalog = request("catalog", mod.STABLE)
                    installed_flags = {item["id"]: item["installed"] for item in catalog["components"]}
                    if not all(installed_flags.get(item) for item in expected):
                        raise AssertionError("catalog installed flags did not update")
                    snapshot = request("repair", mod.STABLE)
                    if mod.STABLE not in {item["id"] for item in snapshot["installed"]}:
                        raise AssertionError("repair dropped installed release")
                    snapshot = request("uninstall", mod.STABLE)
                    if snapshot["installed"] or snapshot["defaultVersion"]:
                        raise AssertionError(f"uninstall did not clear release/default: {snapshot}")
                finally:
                    manager.destroy(manager.handle)
            finally:
                server.shutdown()
                thread.join(timeout=5)
    finally:
        for key, value in saved.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value
    print("neat_manager: helper fixture integration passed")


def check_gui_optional(nifec: Path, helper_dir: Path, work: Path, args) -> int:
    xvfb = shutil.which("xvfb-run")
    if not xvfb:
        if args.require_gui:
            print("neat_manager: GUI runtime skipped (no isolated xvfb-run; skip 77)")
            return 77
        print("neat_manager: GUI runtime skipped (no isolated Xvfb display available)")
        return 0
    # Isolated Xvfb smoke with local fixtures; never uses the live desktop.
    mod = load_helper_module()
    home = work / "gui-home"
    web = work / "gui-web"
    home.mkdir()
    handler = partial(SimpleHTTPRequestHandler, directory=str(web))
    env = os.environ.copy()
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        base = f"http://127.0.0.1:{server.server_port}"
        mod.fixtures(web, base)
        env.update({
            "HOME": str(home), "XDG_DATA_HOME": str(home / "data"),
            "NIFE_MANAGER_API_BASE": base, "NIFE_MANAGER_RAW_BASE": base,
            "NIFE_MANAGER_NO_DESKTOP": "1", "no_proxy": "127.0.0.1",
            "GDK_BACKEND": "x11",
        })
        for key in ("NIFE_INSTALL_ROOT", "WAYLAND_DISPLAY", "WAYLAND_SOCKET",
                    "MOZ_ENABLE_WAYLAND", "APPIMAGE", "NIFE_MANAGER_ICON"):
            env.pop(key, None)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            out = work / "gui-out"
            executable = build_manager_app(nifec, helper_dir, out, "linux-x64")
            shutil.copy2(MANAGER_NATIVE / "app.ui.xml", out / "app.ui.xml")
            shutil.copy2(MANAGER_NATIVE / "app.ui.css", out / "app.ui.css")
            shutil.copy2(MANAGER_NATIVE / "icon.png", out / "icon.png")
            cmd = [xvfb, "-a", str(executable), str(out / "app.ui.xml"), str(out / "app.ui.css")]
            proc = subprocess.Popen(cmd, cwd=str(out), env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, text=True, start_new_session=True)
            try:
                stdout, stderr = proc.communicate(timeout=6)
                raise AssertionError(
                    f"GUI smoke exited before interaction rc={proc.returncode}\nstdout:\n{stdout}\nstderr:\n{stderr}"
                )
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                    stdout, stderr = proc.communicate(timeout=3)
                except subprocess.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGKILL)
                    stdout, stderr = proc.communicate(timeout=3)
            except BaseException:
                if proc.poll() is None:
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait(timeout=3)
                raise
            if "manager-native:" in stderr:
                raise AssertionError(f"GUI smoke reported an error under Xvfb:\n{stderr}")
            print("neat_manager: GUI runtime launched under isolated Xvfb (stopped after smoke interval)")
        finally:
            server.shutdown()
            thread.join(timeout=5)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nifec", type=Path, default=ROOT / "build" / "nifec")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--no-windows", action="store_true", help="skip Wine execution checks")
    parser.add_argument("--windows-native-dir", type=Path, default=None,
                        help="directory with cross-built neatui.dll for Windows app compile check")
    parser.add_argument("--require-gui", action="store_true",
                        help="return 77 if an isolated Xvfb GUI check is unavailable")
    args = parser.parse_args()
    if not args.nifec.is_file():
        raise AssertionError(f"nifec not found: {args.nifec}")
    build_dir = args.build_dir.expanduser().resolve()
    helper_dir = find_build_helpers(build_dir)
    with tempfile.TemporaryDirectory(prefix="nife-neat-manager-") as tmp:
        work = Path(tmp)
        check_sources()
        check_ui_assets(work)
        check_native_doc_probe(work)
        print("neat_manager: UI markup/CSS/native doc layout checks passed")
        check_linux_build(args.nifec, helper_dir, work)
        check_windows_build(args.nifec, build_dir, args.windows_native_dir, work)
        check_core_tests(args.nifec, build_dir, work, args)
        check_packaging(args.nifec, build_dir, work)
        check_helper_fixtures(helper_dir / "libnifeinstall.so", work)
        gui_rc = check_gui_optional(args.nifec, helper_dir, work, args)
        if gui_rc != 0:
            return gui_rc
    print("neat_manager: PASS")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, subprocess.TimeoutExpired) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
