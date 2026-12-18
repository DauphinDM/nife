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
    for option in ("--lib", "--lib-dir"):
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

    staged = root / "build" / compiler.name
    write(staged.parent / relative, "Stage", "namespace Stage;")
    shutil.copy2(compiler, staged)
    listing(["Stage"], exe=staged)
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

    selected = root / "selected"
    expected = set()
    compiler = install(selected, expected, "compiler")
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
    for file in files:
        if (full / "share/nife/lib" / file.name).read_bytes() != file.read_bytes():
            raise RuntimeError(f"installed library differs from source: {file.name}")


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
