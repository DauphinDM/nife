import hashlib
import io
from pathlib import Path
import sys
import urllib.request
import zipfile


VERSION = "3.1.0"
SHA256 = "89ce8fc6012b1f48407bb1422dd75701bb639e00fc235090cd8b47283fe6197b"
URL = f"https://codeload.github.com/richgel999/miniz/zip/refs/tags/{VERSION}"


def fetch_miniz(build_dir: Path) -> Path:
    base = f"miniz-{VERSION}"
    dest = Path(build_dir) / base
    dest.mkdir(parents=True, exist_ok=True)
    cache = dest.parent / f"{base}.zip"
    if cache.exists():
        data = cache.read_bytes()
    else:
        with urllib.request.urlopen(URL, timeout=60) as response:
            data = response.read()
    if hashlib.sha256(data).hexdigest() != SHA256:
        raise SystemExit(f"miniz SHA-256 mismatch; remove {cache} before retrying")
    if not cache.exists():
        cache.write_bytes(data)
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        for name in ("miniz.h", "miniz_common.h", "miniz_tdef.h", "miniz_tinfl.h",
                     "miniz_zip.h", "miniz.c", "miniz_tinfl.c", "miniz_zip.c", "LICENSE"):
            (dest / name).write_bytes(archive.read(f"{base}/{name}"))
    (dest / "miniz_export.h").write_text(
        "#define MINIZ_EXPORT\n#define MINIZ_NO_DEFLATE_APIS\n"
        "#define MINIZ_NO_ARCHIVE_WRITING_APIS\n#define MINIZ_NO_STDIO\n"
        "#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES\n", encoding="ascii")
    license_text = (dest / "LICENSE").read_text(encoding="ascii")
    (dest / "miniz_license.h").write_text(
        f'constexpr char miniz_license[] = R"miniz({license_text})miniz";\n', encoding="ascii")
    return dest


if __name__ == "__main__":
    print(fetch_miniz(Path(sys.argv[1])))
