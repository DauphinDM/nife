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
    args = parser.parse_args()
    compiler = args.nifec.resolve()
    root = Path(__file__).resolve().parents[1]
    sources = [
        root / "examples" / "vulkan_scene.nife",
        root / "lib" / "Vulkan.nife",
        root / "lib" / "Window.nife",
        root / "lib" / "Graphics.nife",
    ]
    env = os.environ.copy()
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    env.update(WINEDEBUG="-all", LIBGL_ALWAYS_SOFTWARE="1")
    env.setdefault("WINEDLLOVERRIDES", "mscoree,mshtml=")
    host = platform.system()
    host_windows = host == "Windows"
    wine = shutil.which("wine") if host == "Linux" else None
    expected = b"Vulkan: verified 3 frames at 640x360 by offscreen color readback"
    ran = 0

    with tempfile.TemporaryDirectory(prefix="nife-vulkan-") as directory:
        work = Path(directory)
        env.setdefault("WINEPREFIX", str(work / "wine"))
        for target in ("linux-x64", "windows-x64"):
            windows = target == "windows-x64"
            out = work / ("Vulkan" + (".exe" if windows else ""))
            result = subprocess.run([compiler, "--target", target, "-o", out, *sources],
                                    capture_output=True, text=True, timeout=60)
            if result.returncode != 0:
                raise RuntimeError(f"{target}: compile failed: {result.stderr[:1000]}")
            image = out.read_bytes()
            if windows:
                required = (b"vulkan-1.dll", b"SDL2.dll", b"vkCreateInstance", b"SDL_Vulkan_CreateSurface")
            else:
                required = (b"libvulkan.so.1", b"libSDL2-2.0.so.0", b"vkCreateInstance", b"SDL_Vulkan_CreateSurface")
            if any(item not in image for item in required):
                raise RuntimeError(f"{target}: missing Vulkan/SDL2 imports")
            print(f"{target}: compiled {len(image)} bytes, Vulkan/SDL2 imports present")

            if windows:
                dll = env.get("NIFE_SDL2_DLL")
                if dll:
                    shutil.copyfile(dll, work / "SDL2.dll")
                if host_windows:
                    if not (dll or ctypes.util.find_library("SDL2")):
                        print("windows-x64: runtime skipped (SDL2 unavailable)")
                        continue
                    cmd = [str(out), "--test"]
                elif wine and dll:
                    cmd = [wine, str(out), "--test"]
                else:
                    print("windows-x64: runtime skipped (requires Wine and NIFE_SDL2_DLL)")
                    continue
            else:
                if host_windows:
                    print("linux-x64: runtime skipped (needs a Linux host)")
                    continue
                if not (ctypes.util.find_library("vulkan") and ctypes.util.find_library("SDL2-2.0")):
                    print("linux-x64: runtime skipped (requires Vulkan and SDL2)")
                    continue
                cmd = [str(out), "--test"]

            run = subprocess.run(cmd, cwd=work, env=env, capture_output=True, timeout=90)
            if run.returncode != 0 or run.stdout.strip() != expected:
                raise RuntimeError(f"{target}: run exited {run.returncode}: "
                                   f"stdout={run.stdout!r} stderr={run.stderr!r}")
            print(f"{target}: {run.stdout.decode().strip()}")
            ran += 1

    if args.require_both and ran != 2:
        raise RuntimeError("Both Vulkan runtimes are required")
    return 0 if ran else 77


if __name__ == "__main__":
    raise SystemExit(main())
