import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def exercise(compiler, root):
    cwd = root / "project"
    cwd.mkdir()
    prefix = root / "installed tools"
    binary = prefix / "bin" / compiler.name
    binary.parent.mkdir(parents=True)
    shutil.copy2(compiler, binary)
    relative = Path("share/nife/lib")
    installed = prefix / relative
    override = root / "local libraries"

    def run(*args, exe=binary, status=0, error="", env=None):
        result = subprocess.run([exe, *args], cwd=cwd, env=env, timeout=15, text=True, capture_output=True)
        if result.returncode != status or error not in result.stderr:
            raise RuntimeError(f"{result.args}: {result.returncode}\n{result.stdout}\n{result.stderr}")
        return result.stdout

    def listing(expected, *args, **kwargs):
        output = run("--list-libs", *args, **kwargs).splitlines()
        if output != expected:
            raise RuntimeError(f"expected library list {expected}, got {output}")

    def write(directory, name, source):
        directory.mkdir(parents=True, exist_ok=True)
        file = directory / f"{name}.nife"
        file.write_text(source, encoding="utf-8")
        return file

    version = run("--version").split()[1]
    main = write(cwd, "main", "using std; using Top; using Top; public i32 Main() => Top.Get();")
    build = ["--target", "linux-x64", "-o", "app", main]
    for location in (cwd, cwd / "lib", cwd / relative):
        write(location, "Top", "namespace Top; public i32 Get() => 0;")
    listing([])
    run(*build, status=1, error="library 'Top' not found")
    run(*build, "--lib-dir", "missing", status=1, error="missing")
    run(*build, "--native-dir", "missing", status=1, error="not a native directory")
    for option in ("--lib", "--lib-dir", "--native-dir"):
        run(*build, option, status=2, error=f"missing value after {option}")
    for invalid in ("../Top", "a/b", "a\\b", "Top.nife", "0Top", "a b", "return"):
        run(*build, "--lib", invalid, status=2, error="invalid library name")

    write(installed, "Top", "namespace Top; using Base; public i32 Get() => Base.Get();")
    run(*build, status=1, error="library 'Base' not found")
    base = write(installed, "Base", "namespace Base; using Top; public i32 Get() => 0;")
    write(installed, "std", "invalid")
    write(installed, "bad-name", "invalid")
    (installed / "Directory.nife").mkdir()
    listing(["Base", "Top"])
    run(*build)
    qualified = write(cwd, "qualified", "public i32 Main() => Top.Get();")
    run("--target=windows-x64", "-oapp.exe", qualified, "--lib", "Top", "--lib", "Top", "--lib", "Base")
    plugin = write(cwd, "plugin", "using Top; public export i32 Value() => Top.Get();")
    run("--shared", "--target", "linux-x64", "-o", "plugin.so", plugin)
    before = base.read_bytes()
    run("--target", "linux-x64", "-o", base, main, status=1, error="overwrite source")
    if base.read_bytes() != before:
        raise RuntimeError("compiler overwrote an imported source")

    if os.name != "nt":
        link = root / "alias"
        link.symlink_to(binary)
        run(*build, exe=link)
        (cwd / compiler.name).touch()
        env = dict(os.environ, PATH=os.pathsep.join([str(cwd), str(binary.parent)]))
        run(*build, exe=compiler.name, env=env)

    write(override, "Only", "namespace Only;")
    local = ["--lib-dir", override]
    listing(["Only"], *local)
    run(*build, *local, status=1, error="library 'Top' not found")
    write(override, "Top", "namespace Wrong;")
    run(*build, *local, status=1, error="must declare namespace 'Top'")
    write(override, "Top", "namespace Top;\n@")
    run(*build, *local, status=1, error="Top.nife:2:")
    write(override, "Top", "namespace Top;\npublic i32 Get() => Missing();")
    run(*build, *local, status=1, error="Top.nife:2:")
    explicit = write(cwd, "alternate", "namespace Top; public i32 Get() => 0;")
    run(*build, *local, explicit, "--lib", "Top")
    run(*build, explicit)

    prefixlib = root / "prefix libraries"
    write(prefixlib, "Top", "namespace Top;\npublic i32 Get() => 7;")
    prefix_args = ["--lib-dir", prefixlib]
    host_target = "windows-x64" if os.name == "nt" else "linux-x64"
    suffix = ".exe" if os.name == "nt" else ""

    def run_app(name, *args):
        out = cwd / f"{name}{suffix}"
        run("--target", host_target, "-o", out, *args)
        run(exe=out)

    prefix_single = write(
        cwd, "prefix_single",
        "namespace Top.Client;\n"
        "using Top;\n"
        "public i32 Main() => Top.Get() == 7 ? 0 : 1;",
    )
    prefix_explicit = write(
        cwd, "prefix_explicit",
        "namespace Top.Client;\n"
        "public i32 Main() => Top.Get() == 7 ? 0 : 1;",
    )
    prefix_multi_ns = write(
        cwd, "prefix_multi_ns",
        "namespace Top.Internal;\n"
        "public i32 Internal() => 1;",
    )
    prefix_multi_app = write(
        cwd, "prefix_multi_app",
        "namespace App;\n"
        "using Top;\n"
        "public i32 Main() => Top.Get() == 7 ? 0 : 1;",
    )
    prefix_selective = write(
        cwd, "prefix_selective",
        "namespace Top.Client;\n"
        "using Top.Get;\n"
        "public i32 Main() => Get() == 7 ? 0 : 1;",
    )
    prefix_alias = write(
        cwd, "prefix_alias",
        "namespace Top.Client;\n"
        "using Top as T;\n"
        "public i32 Main() => T.Get() == 7 ? 0 : 1;",
    )
    prefix_whole_ns = write(
        cwd, "prefix_whole_ns",
        "namespace A.B;\n"
        "public i32 F() => 5;",
    )
    prefix_whole_app = write(
        cwd, "prefix_whole_app",
        "using A.B;\n"
        "public i32 Main() => F() == 5 ? 0 : 1;",
    )
    run_app("prefix_auto", *prefix_args, prefix_single)
    run_app("prefix_explicit", *prefix_args, prefix_explicit, "--lib", "Top")
    run_app("prefix_multi", *prefix_args, prefix_multi_ns, prefix_multi_app)
    run_app("prefix_selective", *prefix_args, prefix_selective)
    run_app("prefix_alias", *prefix_args, prefix_alias)
    run_app("prefix_whole", *prefix_args, prefix_whole_ns, prefix_whole_app, "--lib", "A")
    run("--target", "windows-x64", "-o", "prefix_windows.exe", *prefix_args, prefix_single)

    native = root / "native tools"
    native.mkdir()
    linux_helper = native / "libhelper.so"
    windows_helper = native / "helper.dll"
    linux_bytes = b"\x7fELFnative-helper-test"
    windows_bytes = b"MZnative-helper-test"
    linux_helper.write_bytes(linux_bytes)
    windows_helper.write_bytes(windows_bytes)
    helper_probe = (
        'namespace NativeProbe;\n'
        'extern("libhelper.so", "helper.dll") i32 helper_ping();\n'
        'public i32 Main() {\n'
        '    mut i32 result = 0;\n'
        '    unsafe { result = helper_ping(); }\n'
        '    return result;\n'
        '}\n'
    )
    probe_file = write(cwd, "native_probe", helper_probe)
    native_out = root / "native out"
    native_out.mkdir()
    run("--target", "linux-x64", "--native-dir", native, "-o", native_out / "probe", probe_file)
    if (native_out / "libhelper.so").read_bytes() != linux_bytes:
        raise RuntimeError("--native-dir did not stage libhelper.so")
    run("--target", "linux-x64", "--native-dir", native, "-o", native_out / "probe", probe_file)
    run("--target", "windows-x64", "--native-dir", native, "-o", native_out / "probe.exe", probe_file)
    if (native_out / "helper.dll").read_bytes() != windows_bytes:
        raise RuntimeError("--native-dir did not stage helper.dll")

    conflict = root / "native conflict"
    conflict.mkdir()
    (conflict / "libhelper.so").write_bytes(b"different helper bytes")
    run("--target", "linux-x64", "--native-dir", native, "-o", conflict / "probe", probe_file,
        status=1, error="differs from toolchain copy")
    if (conflict / "libhelper.so").read_bytes() != b"different helper bytes":
        raise RuntimeError("conflicting native destination was modified")
    if (conflict / "probe").exists():
        raise RuntimeError("compile wrote output despite native staging conflict")

    if os.name != "nt":
        outside = root / "outside-helper"
        outside.write_bytes(b"outside")
        symlink_dest = root / "native symlink"
        symlink_dest.mkdir()
        (symlink_dest / "libhelper.so").symlink_to(outside)
        run("--target", "linux-x64", "--native-dir", native, "-o", symlink_dest / "probe", probe_file,
            status=1, error="not a regular file")
        if not (symlink_dest / "libhelper.so").is_symlink() or outside.read_bytes() != b"outside":
            raise RuntimeError("symlink native destination was altered")
        symlink_source = root / "native symlink source"
        symlink_source.mkdir()
        (symlink_source / "libhelper.so").symlink_to(linux_helper)
        symlink_out = root / "native symlink out"
        symlink_out.mkdir()
        run("--target", "linux-x64", "--native-dir", symlink_source, "-o", symlink_out / "probe", probe_file)
        if (symlink_out / "libhelper.so").exists():
            raise RuntimeError("nifec followed a symlink native helper")
        run("--list-libs", "--native-dir", native, status=2, error="--list-libs only accepts --lib-dir")

    shared_source = write(
        cwd, "native_shared",
        'namespace NativeShared;\n'
        'extern("libhelper.so", "helper.dll") i32 helper_ping();\n'
        'public export i32 Value() {\n'
        '    mut i32 result = 0;\n'
        '    unsafe { result = helper_ping(); }\n'
        '    return result;\n'
        '}\n',
    )
    shared_out = root / "native shared out"
    shared_out.mkdir()
    run("--shared", "--target", "linux-x64", "--native-dir", native, "-o", shared_out / "plugin.so",
        shared_source)
    if not (shared_out / "plugin.so").is_file() or (shared_out / "libhelper.so").exists():
        raise RuntimeError("--shared staged a native helper or skipped output")

    staged = root / "build" / compiler.name
    write(staged.parent / relative, "Stage", "namespace Stage;")
    staged_native = staged.parent / "share" / "nife" / "native" / "linux-x64"
    staged_native.mkdir(parents=True)
    (staged_native / "libhelper.so").write_bytes(linux_bytes)
    shutil.copy2(compiler, staged)
    listing(["Stage"], exe=staged)
    staged_out = root / "staged out"
    staged_out.mkdir()
    run("--target", "linux-x64", "-o", staged_out / "probe", probe_file, exe=staged)
    if (staged_out / "libhelper.so").read_bytes() != linux_bytes:
        raise RuntimeError("build-tree native helper discovery failed")
    shutil.rmtree(installed)
    write(prefix / version / relative, "Top", "namespace Top; public i32 Get() => 0;")
    marker = prefix / ".default"
    marker.write_bytes(f"{version}\r\n".encode())
    listing(["Top"])
    run(*build)
    marker.write_text("0.0.1\n", encoding="utf-8")
    listing([])
    marker.write_text("../project\n", encoding="utf-8")
    listing([])


def check_install(args, root):
    sources = Path(__file__).resolve().parents[1] / "lib"
    catalog = json.loads((sources / "catalog.json").read_text(encoding="utf-8"))
    dependencies = {item["name"]: item["requires"] for item in catalog}
    command = [args.cmake, "--install", args.build_dir.resolve()]
    if args.config:
        command.extend(["--config", args.config])

    def install(prefix, expected, component=None):
        cmd = [*command, "--prefix", prefix]
        if component:
            cmd.extend(["--component", component])
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, timeout=60)
        compiler = prefix / "bin" / args.nifec.name
        names = subprocess.check_output([compiler, "--list-libs"], cwd=root, text=True, timeout=15).splitlines()
        if names != sorted(expected):
            raise RuntimeError(f"{component or 'full install'}: expected {sorted(expected)}, got {names}")
        return compiler

    windows_host = os.name == "nt"
    target = "windows-x64" if windows_host else "linux-x64"
    tool_name = "nifeweb-pack.exe" if windows_host else "nifeweb-pack"
    helper_target = "windows-x64" if windows_host else "linux-x64"
    helper_name = "nifeweb.dll" if windows_host else "libnifeweb.so"
    neat_name = "neatui.dll" if windows_host else "libneatui.so"

    def check_native_payload(prefix):
        tool = prefix / "bin" / tool_name
        helper = prefix / "share" / "nife" / "native" / helper_target / helper_name
        neat_helper = prefix / "share" / "nife" / "native" / helper_target / neat_name
        if not tool.is_file() or tool.stat().st_size <= 1024:
            raise RuntimeError(f"compiler component missing nifeweb-pack: {tool}")
        if not helper.is_file() or helper.stat().st_size <= 1024:
            raise RuntimeError(f"compiler component missing native helper: {helper}")
        if not neat_helper.is_file() or neat_helper.stat().st_size <= 1024:
            raise RuntimeError(f"compiler component missing Neat native helper: {neat_helper}")
        version = subprocess.check_output([tool, "--version"], text=True, timeout=15).strip()
        if not version.startswith("nifeweb-pack "):
            raise RuntimeError(f"unexpected installed nifeweb-pack --version: {version!r}")
        return tool, helper

    selected = root / "selected"
    expected = set()
    compiler = install(selected, expected, "compiler")
    check_native_payload(selected)
    for name in ("Ppm", "Json", "Vector"):
        expected.add(name)
        expected.update(dependencies[name])
        install(selected, expected, f"lib-{name.lower()}")
    source = root / "consumer.nife"
    source.write_text(
        'using Ppm; using Json; using Vector;\n'
        'public i32 Main() { if (Json.IsValid("null")) { return 0; } return 1; }\n',
        encoding="utf-8",
    )
    subprocess.run([compiler, "--target", "linux-x64", "-o", "consumer", source], cwd=root, check=True, timeout=30)

    full = root / "full"
    files = list(sources.glob("*.nife"))
    install(full, [file.stem for file in files])
    _, installed_helper = check_native_payload(full)
    for file in files:
        if (full / "share/nife/lib" / file.name).read_bytes() != file.read_bytes():
            raise RuntimeError(f"installed library differs from source: {file.name}")
    native_source = root / "installed_native.nife"
    native_source.write_text(
        'namespace InstalledNative;\nusing std;\nusing WebFrame;\n'
        'public i32 Main() {\n'
        '    u64 host = WebFrame.Open("Installed", 320, 200, "missing.nwap");\n'
        '    if (host != 0) { WebFrame.Close(host); }\n'
        '    return 0;\n'
        '}\n',
        encoding="utf-8",
    )
    installed_out = root / "installed out"
    installed_out.mkdir()
    output_name = "native-app.exe" if windows_host else "native-app"
    subprocess.run(
        [full / "bin" / args.nifec.name, "--target", target, "-o", installed_out / output_name,
         native_source],
        cwd=root, check=True, timeout=30,
    )
    staged_helper = installed_out / helper_name
    if not staged_helper.is_file() or staged_helper.read_bytes() != installed_helper.read_bytes():
        raise RuntimeError("installed compiler did not stage helper from installed native layout")
    neat_source = root / "installed_neat.nife"
    neat_source.write_text(
        'namespace InstalledNeat;\nusing Neat;\npublic i32 Main() { return Neat.Load(0, "x"); }\n',
        encoding="utf-8",
    )
    neat_out = root / "installed neat out"
    neat_out.mkdir()
    subprocess.run(
        [full / "bin" / args.nifec.name, "--target", target, "-o", neat_out / output_name,
         neat_source],
        cwd=root, check=True, timeout=30,
    )
    if not (neat_out / neat_name).is_file():
        raise RuntimeError("installed compiler did not stage Neat helper")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--config")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        exercise(args.nifec.resolve(), Path(directory))
        if args.build_dir:
            check_install(args, Path(directory))
    print("Library driver checks passed")


if __name__ == "__main__":
    main()
