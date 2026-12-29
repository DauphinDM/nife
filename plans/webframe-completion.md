# WebFrame completion and manager migration (#11, #20)

ABI v3 window controls and custom title bars were added after this completion record; see [webframe-window-controls.md](webframe-window-controls.md). The completion record below remains historical for ABI v2.

At ea2c6ef the Linux manager uses manager/manager.nife and NWPK. Windows ships a Win32 UI and an unsupported WebFrame DLL. Keep WebFrame a component. Preserve ABI 2 and the existing text bridge. No bundled browser, compiler dependencies, public HTTP server, or UI redesign.

## Assumptions

Use the system Evergreen runtime on Windows, isolated Xvfb on Linux, and native Windows CI for actual WebView2 validation. Keep existing installation scopes, explicit install actions, digest checks and the command-line lifecycle harness. Do not publish a stable release. Use one integrated review and focused tests.

## Framework first

1. Windows backend owner: native/webframe/windows and SDK acquisition. Implement the existing ABI with WebView2, restrict navigation and resource access to the pack, verify MinGW exports and dependencies.
2. IPC owner: tools/webframe_bridge, tests/webframe_bridge.py. Generate typed Nife and JS bindings with IDs, explicit capability grants, validation at the receiving host, event and binary support over bounded transport. Test denied and malformed messages and round trips.
3. Bundle owner: packaging/webframe and tests/webframe_bundle.py. Build Linux and Windows portable bundles from Nife apps with staged helpers and assets. Test clean layouts, missing dependencies and paths.
4. Benchmark owner: benchmarks/webframe. Measure equivalent local workloads and process trees, recording versions, unavailable tools and measured results separately. Never invent baselines.
5. Conductor: connect backend build, staging and tests, coordinate shared contracts and review platform checks.

## Manager second

After framework integration, adapt Windows manager_core to the nifeinstall ABI and Linux JSON protocol, run the shared manager host/assets and package the required files in setup and portable layouts. Verify both installation scopes, default and nightly selection, repair and removal, preserve toolchains. Check Linux regressions and Windows build, lifecycle, navigation and IPC. Record any missing native evidence and keep release gates explicit.

## Verification record (2026-12-22)

- Full default Linux Release CTest (`/tmp/opencode/wf-build`, Wine + isolated Xvfb) passed 31/31 in 1336.25 s: 19 C++ unit targets (including `error_try_unit`) and 12 Python-driven targets (`integration`, `applications`, `library_driver`, `libraries`, `window`, `engine`, `struct_interop`, `webframe_bridge`, `webframe_bundle`, `webframe_pack`, `webframe_abi`, `webframe`).
- Native Windows GitHub Actions `webframe-windows.yml` run `50967441240` passed all jobs: `webview2` (`tests/webframe_windows.py` against real WebView2), `manager-build` (default CMake configure/build path produces manager, host, NWPK pack, worker/WebFrame DLLs, loader/license and setup), and `manager` (`tests/manager_webview2.py` shared UI smoke against the packaged manager).
- Windows manager/setup lifecycle tests under Wine passed after the shared host/UI migration, including the `nifeinstall` worker ABI probe and per-user/all-users setup payload checks.
- Linux manager helper fixtures passed; the rebuilt `NifeManager-WF.AppImage` under isolated Xvfb loaded fixture releases/catalog and installed fixture release `0.8.1` via a real UI click, including `Math`/`Vector` libraries.
- Remaining unverified/deferred: native Windows interactive UAC/setup click-through; visual manager redesign (Neat XML/CSS UI markup landed in `plans/neat-ui.md`; manager adoption remains open). Repair/modify can still replace unmanaged files inside a version directory.
