# Linux local echo benchmark

Run from `benchmarks/webframe` with Python 3, procps, Xvfb, xauth, D-Bus,
WebKitGTK 4.1 and a Nife build containing `nifec`, `nifeweb-pack` and the
staged Linux WebFrame helper. Use the Electron ELF, not a launcher script.
The optional Tauri build needs Cargo, GTK/WebKit development files and more
than 1 GB of build space. Omit an unavailable adapter's flag.

```sh
cargo build --locked --release
env -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS xvfb-run -d dbus-run-session -- \
  sh -c 'python3 run.py "$@" > results.json' bench /path/to/nife-build \
  --electron /usr/lib/electron43/electron --tauri target/release/echo-bench
```

The private display is required. Each adapter uses a separate temporary
profile and six sequential launches. The first warms caches. All load the
same local 800×600 page. Startup measures process launch through receipt on
stdout of the host's first frame-callback message after load, not first paint.
One second later `ps` samples the host and its current descendants. Summed
RSS double-counts shared pages and excludes detached helpers and external
services. At 1.5 seconds the page warms the bridge with 20 echoes, then
times 1,000 sequential validated 64-byte text echoes. Elapsed milliseconds
for 1,000 calls equal mean microseconds per round trip. This includes JS,
serialization and host dispatch, not just transport.

## Measured medians (five launches)

Linux 7.2.15-1-omarchy x86_64, Ryzen 5 3600, software GL, Xvfb,
WebKitGTK 2.54.1. Nife build `/tmp/opencode/final-dev-build`.

| Adapter | Startup ms | Tree RSS KiB | Processes | Executable bytes | Echo µs |
|---|---:|---:|---:|---:|---:|
| WebFrame ABI 2, nifec 0.8.1 | 288.86 | 470860 | 3 | 5192 | 75.0 |
| Electron 43.8.3 | 430.34 | 678176 | 8 | 248736776 | 88.9 |

Executable bytes are not deployment sizes. WebFrame also used 162144 bytes
for `libnifeweb.so`, 1038 for `app.nwap` and system WebKitGTK. Electron's
ELF includes Chromium but excludes its other runtime files and app sources.
These measurements describe this workload and host only.

## Unavailable

Tauri 2.13.1: no cached Rust runtime or compiled dependencies. The first
Cargo build failed unpacking `soup3` with `Disk quota exceeded (os error 122)`.
A clean `cargo build --locked --release -j6` retry outside tmpfs reached
901 MiB including the registry and was stopped before linking to respect
the 1 GB workspace budget. The adapter is unverified; no Tauri numbers.
