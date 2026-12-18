import argparse
import ctypes.util
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, required=True)
    parser.add_argument("--require-both", action="store_true")
    parser.add_argument("--opengl", action="store_true")
    args = parser.parse_args()
    compiler = args.nifec.resolve()
    root = Path(__file__).resolve().parents[1]
    app = "crystal" if args.opengl else "preview"
    sources = [root / f"examples/{app}.nife", root / "lib/Graphics.nife", root / "lib/Window.nife"]
    if args.opengl:
        sources.append(root / "lib/OpenGL.nife")
    env = os.environ.copy()
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    env.update(SDL_VIDEODRIVER="dummy", SDL_VIDEO_DRIVER="dummy", SDL_AUDIODRIVER="dummy",
               SDL_AUDIO_DRIVER="dummy", SDL_RENDER_DRIVER="software", WINEDEBUG="-all")
    env.setdefault("WINEDLLOVERRIDES", "mscoree,mshtml=")
    host = platform.system()
    wine = shutil.which("wine") if host == "Linux" else None
    ran = 0
    with tempfile.TemporaryDirectory(prefix="nife-window-") as directory:
        work = Path(directory)
        env.setdefault("WINEPREFIX", str(work / "wine"))
        for target in ("linux-x64", "windows-x64"):
            windows = target == "windows-x64"
            out = work / (app + (".exe" if windows else ""))
            subprocess.run([compiler, "--target", target, "-o", out, *sources], check=True, timeout=30)
            image = out.read_bytes()
            library = b"SDL2.dll" if windows else b"libSDL2-2.0.so.0"
            imports = [library, b"SDL_CreateWindow"]
            if args.opengl:
                imports.extend([b"opengl32.dll" if windows else b"libGL.so.1", b"glReadPixels"])
            else:
                imports.append(b"SDL_RenderReadPixels")
            if any(name not in image for name in imports):
                raise RuntimeError(f"{target}: missing graphics imports")
            print(f"{target}: compiled {len(image)} bytes, graphics imports present")
            if windows:
                dll = env.get("NIFE_SDL2_DLL")
                if dll:
                    shutil.copyfile(dll, work / "SDL2.dll")
                if host != "Windows" and not (wine and dll):
                    print("windows-x64: runtime skipped (requires Wine and NIFE_SDL2_DLL)")
                    continue
                if host == "Windows" and not (dll or ctypes.util.find_library("SDL2")):
                    print("windows-x64: runtime skipped (SDL2.dll unavailable)")
                    continue
            elif host != "Linux" or not ctypes.util.find_library("SDL2-2.0"):
                print("linux-x64: runtime skipped (requires Linux and libSDL2-2.0.so.0)")
                continue
            if args.opengl:
                if windows and wine:
                    if "NIFE_TEST_DISPLAY" not in env:
                        print("windows-x64: OpenGL skipped (set NIFE_TEST_DISPLAY to an isolated X server)")
                        continue
                    env["DISPLAY"] = env["NIFE_TEST_DISPLAY"]
                driver = "windows" if windows else "offscreen"
                env.update(SDL_VIDEODRIVER=driver, SDL_VIDEO_DRIVER=driver)
            cmd = [wine, out] if windows and wine else [out]
            result = subprocess.run([*cmd, "--test"], cwd=work, env=env, capture_output=True, timeout=90)
            expected = (b"OpenGL: verified 3 rotating crystal frames by RGBA readback" if args.opengl else
                        b"SDL2: verified 3 frames at 640x360 by RGB readback")
            if result.returncode or result.stdout.strip() != expected:
                raise RuntimeError(f"{target}: {app} --test exited {result.returncode}: "
                                   f"stdout={result.stdout!r} stderr={result.stderr!r}")
            print(f"{target}: {result.stdout.decode().strip()}")
            ran += 1
    if args.require_both and ran != 2:
        raise RuntimeError("Both SDL2 runtimes are required")
    return 0 if ran else 77


if __name__ == "__main__":
    raise SystemExit(main())
