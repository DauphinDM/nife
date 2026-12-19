# Per-file refactor campaign

Goal: one subagent owns each of the 287 tracked non-binary, non-lock text files and performs a conservative, behavior-preserving refactor. The conductor integrates and verifies the combined tree.

## Scope

- Assigned files: `git ls-files` excluding `*.png`, `*.ico`, and `flake.lock` (287 files).
- Binary assets, generated caches, build/dist outputs are out of scope.
- This plan file is conductor-owned and not assigned to a refactor subagent.

## Rules for each file-owning subagent

- Edit only the assigned file.
- Preserve public APIs, signatures, syntax, semantics, exact outputs/exit codes, generated binary/artifact bytes and hashes, checksums, CLI flags, and test expectations.
- No new dependencies. No explanatory comments. Keep existing style.
- C++: no ABI/struct/layout/symbol/protocol or emitted-code changes.
- Nife libraries: public behavior unchanged; only local clarity/dead-code/hoisting cleanup.
- Nife tests/fixtures: preserve stdout, exit codes, artifact hashes, coverage.
- Python/C#/packaging/config: preserve behavior, messages, artifacts, discovery, and formats.
- Docs: preserve verified numbers, commands, links, and claims; fix only unambiguous typos/formatting, otherwise leave unchanged.
- Do not run repo-wide builds, CMake, packaging, or tests that write into the repository. Lightweight checks in `/tmp/opencode` only.
- Report one concise line: `DONE <path>: <summary>` or `NOCHANGE <path>: <reason>`.

## Integration and verification

1. Conductor waits for all file owners; accidental out-of-scope edits are reverted.
2. Build Release compiler and libraries; fix failures with smallest safe patch or by reverting offending file change.
3. Run full non-GPU CTest (`ctest --test-dir build --output-on-failure -E '^(opengl|vulkan)$'`) and `tests/run_tests.py` page-guard/oracle coverage.
4. Verify benchmark fixture outputs and deterministic example artifact hashes (`tests/bench.py` or selected full run); reject refactors causing behavior/output drift.
5. Rebuild Linux/Nix/Windows packages, update AUR checksum, run package smoke tests, review integrated diff, document results, commit and push both task branches while preserving `v0.5.0` and the new README logos.

## Results

- All 287 assigned files completed; 86 files changed with 201 justified `NOCHANGE` and no out-of-scope edits.
- Changes were conservative: dead local/helper removal, validation/lookup helper reuse, hoisted repeated reads and invariant casts, shared SIMD encoding helpers, deduplicated scripts/formatting, and two unambiguous documentation typos.
- Integration found one regression: a nested `mut i32 n` in `lib/Checksum.nife` triggered the language's shadowing error; restored the outer `n = 0` reuse, rebuilding and passing `libraries`.
- `cmake --build build --parallel 4` succeeded and full non-GPU CTest passed 10/10 (`binary_emitters`, `elf_imports`, `pe_imports`, `shared_emitters`, `integration`, `applications`, `library_driver`, `libraries`, `window`, `engine`).
- Packaging rebuild passed: Linux tarball/deb/rpm/Arch/AppImage, Nix flake build, Windows installer and portable zip, and CLI plus isolated GUI installer smoke tests. The refreshed AUR checksum matches the rebuilt source tarball.
- All 53 benchmark fixture outputs matched the pass 50 baseline.
- Integrated review found no code issues. Pending: commit and push both branches; `v0.5.0` tag/assets and new README lockups are untouched.
