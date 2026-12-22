# Nife WebFrame pack tooling (WP4)

`nifeweb-pack` is the standalone phase 1 scaffold, pack, and inspect tool for
Nife.WebFrame. It is the precursor to a later `nife` CLI subcommand and has no
external dependencies. Format and policy details follow the frozen contract in
[`plans/webframe-phase1.md`](../../plans/webframe-phase1.md); this file records
the concrete CLI, interface, and verification surface.

## Build wiring for WP5

- Sources: `tools/webframe/main.cpp`, `tools/webframe/manifest.cpp`,
  `tools/webframe/scaffold.cpp`, `tools/webframe/scaffold_templates.hpp`.
- Link the WP1 static codec target (`native/webframe/nifeweb_pack.cpp`,
  target `nifeweb_pack` in `cmake/WebFrame.cmake`). Include
  `native/webframe` and `tools/webframe`, use C++20, and apply the project
  warning flags (`-Wall -Wextra -Wpedantic` or `/W4 /permissive- /utf-8`).
- `NIFEWEB_PACK_VERSION` defaults to `0.8.1`; pass
  `-DNIFEWEB_PACK_VERSION="${NIFE_VERSION}"` so `nifeweb-pack --version`
  tracks `VERSION`.
- Install the executable as `bin/nifeweb-pack` (Windows:
  `bin/nifeweb-pack.exe`) in the `compiler` component.
- `create` uses embedded templates generated from `scaffold/webframe/`; the
  executable does not read scaffold files at runtime. Keep
  `tools/webframe/scaffold_templates.hpp` in sync when the canonical files in
  `scaffold/webframe/` change. The scaffold tree can also be installed as
  documentation/examples, but it is not required for `create` to work.
- Verified as a direct C++20 build on Linux and cross-compiled with MinGW:
  `g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Inative/webframe -Itools/webframe native/webframe/nifeweb_pack.cpp tools/webframe/manifest.cpp tools/webframe/scaffold.cpp tools/webframe/main.cpp -o nifeweb-pack`.

## CLI

```text
nifeweb-pack --version
nifeweb-pack create <dir> --name <Name>
nifeweb-pack pack <dir> -o <file.nwap>
nifeweb-pack inspect <file.nwap> [--json]
```

`create` accepts the options in either order (`create --name Demo demo` and
`--name=Demo` also work). `pack` accepts `--output` as an alias for `-o`.
`inspect` accepts `--json` before or after the pack path. Exit status is `0` on
success, `1` for input/validation/I/O failures, and `2` for usage errors.
Diagnostics go to stderr; failing commands do not leave partial output files.

### `create`

```sh
nifeweb-pack create demo --name Demo
```

`<dir>` must not already exist (including as a symlink); missing parent
directories are created, and the project is built in a sibling temporary
directory and renamed into place atomically. It emits:

```text
webframe.json
web/index.html
web/app.css
web/app.js
app.nife
README.md
```

`--name` must be 1..64 bytes of printable UTF-8. `create` substitutes the
JSON-escaped name into `webframe.json`, HTML-escaped title into
`web/index.html`, Nife-escaped title into `app.nife`, and the template
manifest's entry (`index.html`) and dimensions (`1280x720`) into `app.nife`.
The template files are:

- `scaffold/webframe/webframe.json` — valid manifest with `{{NAME}}`.
- `scaffold/webframe/web/index.html` — local page using `{{TITLE}}`, external
  `app.css` and `app.js` only, no inline event handlers or remote origins.
- `scaffold/webframe/web/app.css`, `scaffold/webframe/web/app.js` — local
  styles and one button listener; no Node, npm, bundler, or network use.
- `scaffold/webframe/app.nife` — uses `std` and `WebFrame` only; placeholders
  `{{TITLE}}`, `{{ENTRY}}`, `{{WIDTH}}`, `{{HEIGHT}}`.
- `scaffold/webframe/README.md` — scaffold instructions with exact commands.

Keep `name`/`width`/`height` in `webframe.json` aligned with the title and
dimensions in `app.nife`; `pack` reads the manifest and never edits
`app.nife`.

Generated `app.nife` behavior:

- Usage: `./app [<pack.nwap>] [--test]` (the pack path defaults to
  `app.nwap`; `--test` may appear anywhere).
- Calls `WebFrame.Open`, `Load(entry)`, `Wait`, `Poll`, and `Close` with a
  caller-owned 1024-byte event buffer and blocking `Wait` slices.
- Normal mode stays open until `CLOSE_REQUESTED` (returns `0`) or an error.
- `--test` auto-exits on the first terminal load event and returns:
  `0` `LOAD_FINISHED`, `2` `LOAD_FAILED` (or `Load` rejection), `3` timeout
  (about 10 seconds: 50 × 200 ms wait slices), `4` `Open` failed. `5` is
  reserved for an unexpected host/poll/frame error.
- `WebFrame.Run` loads the default `index.html` entry. The scaffold still
  runs the explicit `Open`/`Load(entry)`/`Wait`/`Poll`/`Close` loop for both
  normal and `--test` modes so its manifest-selected entry, timeout, and
  exit codes match `app.nife`; the phase 1 helper does not auto-load the
  manifest entry.
- The compiled program imports only `libnifeweb.so` / `nifeweb.dll` from the
  native helper side plus normal C runtime/static std support.

### `pack`

```sh
nifeweb-pack pack demo -o demo.nwap
```

Reads `<dir>/webframe.json`, collects every regular file recursively under
`<dir>/web` as a pack asset (relative to `web/`), validates the manifest,
paths, extension/MIME allowlist, content format, and caps, then writes the
NWPK v1 file deterministically through the WP1 codec (`buildPack` sorts entries
and computes CRC32). Identical inputs produce byte-identical output.

Output rules:

- Output is written to a temporary sibling file and atomically renamed into
  place; existing regular output files are replaced only after the whole pack
  validates and is built.
- Output must be a regular file path (not an existing directory or symlink),
  its parent directory must exist, it must be outside `<dir>/web/`, and it must
  not resolve/equal the manifest or any input asset (including hard links).
- Rejected inputs leave no output or temporary file behind and leave any
  previous output untouched.
- The `.nwap` output is an external file passed to the app; it is not embedded
  in the executable.

### `inspect`

```sh
nifeweb-pack inspect demo.nwap
nifeweb-pack inspect demo.nwap --json
```

Reads the pack through WP1's `readPackFileBytes` (rejecting symlinks,
non-regular files, and files over 64 MiB) and `parsePack` with default full
validation: header, version/flags/reserved, bounds, directory, canonical sorted
unique paths, MIME/extension agreement, exact 16-byte alignment, zero padding,
exact `file_size`/no trailing bytes, CRC32, and content signatures/UTF-8.
Any mismatch is a nonzero error.

Human output is deterministic, one field per line:

```text
format: NWPK
version: 1
flags: 0
file_size: 1994
payload_offset: 128
entry_count: 3
entry_index: 2
entry: index.html
entries:
  app.css
    mime_id: 2
    mime_type: text/css; charset=utf-8
    data_offset: 128
    data_size: 1036
    crc32: 0xc37c027b
```

`--json` prints one deterministic JSON object with stable key order. Entries
are in strictly sorted path order. `crc32` is an unsigned 32-bit integer;
human output shows the same value as zero-padded hex.

```json
{
  "format": "NWPK",
  "version": 1,
  "flags": 0,
  "file_size": 1994,
  "payload_offset": 128,
  "entry_count": 3,
  "entry_index": 2,
  "entry": "index.html",
  "entries": [
    {
      "path": "app.css",
      "mime_id": 2,
      "mime_type": "text/css; charset=utf-8",
      "data_offset": 128,
      "data_size": 1036,
      "crc32": 3279684219
    }
  ]
}
```

Top-level keys: `format`, `version`, `flags`, `file_size`, `payload_offset`,
`entry_count`, `entry_index`, `entry`, `entries`. Entry keys: `path`,
`mime_id`, `mime_type`, `data_offset`, `data_size`, `crc32`.

## Manifest schema (`webframe.json`)

The manifest is a flat UTF-8 JSON object, at most 4096 bytes, with no UTF-8
BOM, no raw NUL/control bytes, no duplicate decoded keys, no unknown keys, no
nested values/arrays, and no trailing data after the closing object (JSON
whitespace is allowed). Exactly these four keys are required:

| Key | Type | Rule |
| --- | --- | --- |
| `name` | string | 1..64 bytes, valid UTF-8, printable: no Unicode `Cc` control code points (`U+0000..U+001F`, `U+007F..U+009F`). JSON escapes are decoded, including surrogate pairs. |
| `entry` | string | Canonical relative asset path present in the pack and ending in `.html` (`mime_id` 1). |
| `width` | integer | JSON integer literal in `1..16384` (no fraction, exponent, leading zero, or plus sign). |
| `height` | integer | Same as `width`. |

Example:

```json
{
  "name": "Demo",
  "entry": "index.html",
  "width": 1280,
  "height": 720
}
```

The packer verifies that `entry` exists under `web/` after collection. The
manifest itself is never packed or served over `nife://`.

## NWPK v1 pack format and caps

All integers are little-endian. A pack is a single read-only file.

Header (32 bytes):

| Offset | Type | Value |
| --- | --- | --- |
| 0 | `char[4]` | magic `NWPK` |
| 4 | `u16` | version `1` |
| 6 | `u16` | flags `0` |
| 8 | `u32` | `entry_count` (`1..4096`) |
| 12 | `u32` | `entry_index` (must be `< entry_count`) |
| 16 | `u64` | `file_size` (must equal actual file length) |
| 24 | `u32` | `payload_offset` (16-byte aligned, `>= 32`) |
| 28 | `u32` | reserved `0` |

Directory from byte 32: `entry_count` records sorted strictly by path bytes
(ASCII byte order). Each record is a 20-byte fixed header plus path bytes:

| Offset | Type | Value |
| --- | --- | --- |
| 0 | `u16` | `path_len` (`1..512`) |
| 2 | `u8` | `mime_id` (allowlist below) |
| 3 | `u8` | flags `0` |
| 4 | `u32` | `data_offset` (16-byte aligned) |
| 8 | `u32` | `data_size` |
| 12 | `u32` | `crc32` (IEEE, zlib polynomial) |
| 16 | `u32` | reserved `0` |
| 20 | `path_len` bytes | canonical path |

`payload_offset` is `align16(32 + directory bytes)` with zero padding. Payloads
are stored uncompressed, contiguous, in directory order, each starting at a
16-byte aligned offset with zero padding between entries and no trailing bytes
after the last entry.

Path rules: 1..512 bytes, relative ASCII only `[A-Za-z0-9._/-]`; no leading or
trailing `/`, no empty/`.`/`..` segments, no backslash, colon, NUL, control,
percent, or whitespace bytes; duplicate paths rejected; `webframe.json` is
rejected as an asset path.

Caps (raising any requires updating tests and docs): 4096 entries, 64 MiB total
pack file, 512-byte paths, 4096-byte manifest.

MIME allowlist (`mime_id`, extension, Content-Type):

| ID | Extensions | Type | Content check |
| --- | --- | --- | --- |
| 0 | — | invalid | always rejected |
| 1 | `.html` | `text/html; charset=utf-8` | strict UTF-8, no NUL |
| 2 | `.css` | `text/css; charset=utf-8` | strict UTF-8, no NUL |
| 3 | `.js` | `text/javascript; charset=utf-8` | strict UTF-8, no NUL |
| 4 | `.json` | `application/json; charset=utf-8` | strict UTF-8, no NUL |
| 5 | `.svg` | `image/svg+xml` | strict UTF-8, no NUL |
| 6 | `.png` | `image/png` | PNG 8-byte signature |
| 7 | `.jpg`, `.jpeg` | `image/jpeg` | JPEG `FF D8 FF` signature |

Text formats must be valid UTF-8 with no NUL byte. Unknown extensions and
missing files are rejected. CRC32 is computed by the WP1 writer (IEEE/zlib
polynomial); `inspect` recomputes and verifies it.

## Scaffold workflow

From a checkout/toolchain directory containing `lib/`:

```sh
nifeweb-pack create demo --name Demo
nifeweb-pack pack demo -o demo.nwap
nifec --target linux-x64 --lib-dir lib -o demo-app demo/app.nife
./demo-app demo.nwap
./demo-app demo.nwap --test
```

Windows target uses the installed WebView2 Evergreen runtime. `nifec` stages
`nifeweb.dll`, `WebView2Loader.dll` and `WebView2-LICENSE.txt` beside the app:

```sh
nifec --target windows-x64 --lib-dir lib -o demo-app.exe demo/app.nife
```

With an installed toolchain, omit `--lib-dir`; `nifec` discovers
`share/nife/lib` and stages helpers from `share/nife/native/<target>/`. From
inside the generated project:

```sh
nifeweb-pack pack . -o app.nwap
nifec --target linux-x64 -o app app.nife
./app app.nwap
./app app.nwap --test
```

Linux execution requires a display and the real WebKitGTK 4.1/GTK 3 helper.
Windows requires the installed WebView2 Evergreen runtime and its staged loader
and license. Tests without a display/helper should report skip `77` or record
runtime unverified rather than claiming a window passed.

## Security behavior

- Inputs are untrusted: enforce manifest size and pack caps before allocating;
  guard all size/offset arithmetic with overflow checks; use locale-independent
  sorting and fixed field formatting.
- Strict manifest parsing rejects BOM, invalid UTF-8, raw NUL/control, nested
  values, duplicate/unknown keys, wrong types, out-of-range dimensions, bad
  `entry`, and trailing garbage.
- Web-root collection rejects symlinks (project root, `web`, manifest, and any
  file/directory below `web`), non-regular files, special directory entries,
  paths escaping via canonicalization/root-containment checks, invalid
  characters/segments, unknown extensions, bad text UTF-8/NUL, and bad PNG/JPEG
  signatures.
- No network calls, localhost server, shell execution, or external
  dependencies exist in the tool or scaffold. The generated page uses only
  local `app.css`/`app.js`, has no inline event handlers or external origins,
  and needs no Node/npm.
- Output writing is atomic via a unique sibling temp file and rename; the tool
  refuses to overwrite inputs, output inside `web/`, existing symlinks, or
  directories. Errors go to stderr with a nonzero exit and no partial output.
- The packer refuses to pack `webframe.json`; pack paths are canonical and
  always compared by exact byte match by the helper's `nife://app/` handler.
