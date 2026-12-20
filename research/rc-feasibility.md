# Gate G3 RC feasibility spike (WP3.1)

Date: 2026-12-20
Branch: `dev/rc-feasibility`, base `321aab129cb232b7788367009e9c23fe598d3b0c` (`321aab1`)
Plan: `plans/memory-model.md` (G3 design and decision gate)
Owned artifacts: `tests/bench/mem_shared_probe.nife`, `tests/bench.py` (fixture registration), this note.
No compiler, runtime, ABI, or plan files were changed.

## Verdict

**Gate G3 is not satisfied; defer RC and do not add GC as a fallback.**

The spike found two concrete candidate multi-owner workloads that current owned values/local
views cannot express directly: a shared mutable event handler with multiple subscribers and a
resource graph with shared targets plus parent back-pointers. Both can be expressed today with
`Arena` offsets and manual lifetime discipline. A simulated 16-byte RC header and non-atomic
retain/release logic was benchmarked against manual borrow and payload-copy baselines:

- Borrow-dominated copy-light paths stayed within the 10% budget: events +7.30% and graph
  traversal without per-edge weak checks +4.18% versus manual borrow.
- Copy-heavy paths exceeded the 10% budget: one temporary handle copy per event dispatch was
  +25.55% total (+17.01% over the borrow-dispatch RC variant), and a weak-liveness check on
  every graph edge made graph traversal +37.92% total (+32.39% over the no-weak-check RC
  variant). Graph copy-dispatch was +52.83% total.
- The 16-byte header costs +33.3% to +60.0% for the 48-byte handler and 40-byte graph node
  once 16-byte alignment is applied, and more for small objects (table below).
- The classes milestone is not ready: there is no `class` syntax, no user destructors or field
  drop glue, no owned/class fields in structs, no generic owning type arguments, no escaping
  shared handles, and no `Option`/nullable form for a failed weak upgrade. No compiler
  prototype exists; this probe only simulates count operations using bounds-checked buffer
  accesses, so its measured retain/release cost is a conservative upper bound.
- Weak/cycle semantics are workable on paper (weak back-edge breaks strong cycles; strong
  cycles leak under a documented rule), but require class ABI, field-drop glue, weak-handle
  representation and upgrade semantics to be designed with the classes milestone.

Revisit RC only when the classes milestone is active and a real compiler prototype can be
measured against this fixture and the amended plan's ownership/ABI table.

## Probe design and current-language constraints

`tests/bench/mem_shared_probe.nife` uses only current Nife: `Arena` for slab/fixture setup,
`buffer` reads/writes in hot loops, owned buffers with scope drop, and value/arena offsets as
manual handles. Generic type arguments cannot hold `buffer` or owning types (`E0503`), structs
cannot contain `buffer` fields (`E0319`), local views cannot be stored, returned, or escape
(`E0604`/`E0608`/`E0609`), and `class`/`impl`/`interface` are unsupported (`E0210`). Those
limits are why the shared-owner cases need manual arena handles today.

Each mode uses the same payload update arithmetic and produces the same checksum as its
borrow/copy/RC counterparts, so the counts and timing compare equivalent work. The fixture
accepts a mode argument via `Args.Get(0)`; no argument runs the registered `all` mode used by
`tests/bench.py`.

### Use case 1: shared handler/event owner

16 handler objects (48-byte payload: id, dispatch count, accumulator, state, eight lane words)
are shared by 128 subscribers (8 subscribers per handler), across 8,000 rounds, for
1,024,000 dispatch operations.

- `events-copy`: each dispatch copies the 48-byte handler payload to a scratch buffer,
  mutates it, and copies it back (`Buffer.Copy`, 2,048,000 copies / 98,304,000 bytes).
- `events-borrow`: subscriber slots hold 32-bit arena offsets; dispatch mutates the shared
  handler through borrowed `buffer` accesses with no counts.
- `events-rc`: simulated class object is 16-byte header + 48-byte payload at 16-byte-aligned
  64-byte stride. Setup gives each handler strong=1, weak=1, tag, reserved; each subscriber
  retain increments strong (128 retains). Dispatch only borrows (no transient copy or count).
  Teardown releases all 128 subscriber handles and 16 registry handles; the last release
  reaches strong=0, releases the implicit weak, frees all 16 objects.
- `events-rc-copy`: same setup/teardown, but every dispatch takes a temporary strong handle
  (1,024,000 retain/release pairs) around the borrow.

### Use case 2: resource graph with shared targets and back-pointers

48 node objects (40-byte payload: id, value, weak parent index, edge start/count, state, four
lane words) with 16 roots having 6 outgoing edges each (96 edges). The 32 non-root nodes are
shared targets receiving multiple incoming edges; each target stores a weak parent index.
5,000 rounds traverse all 96 edges = 480,000 edge visits.

- `graph-copy`: each edge visit copies the 40-byte target payload to scratch, mutates it, and
  copies it back (38,400,000 bytes copied).
- `graph-borrow`: edge table holds 32-bit target indices; traversal borrows node payloads via
  arena offsets with no counts. Manual lifetime discipline holds roots until teardown.
- `graph-rc-nocheck`: simulated 16-byte header + 40-byte payload at 64-byte aligned stride.
  Nodes start strong=1/weak=1; 96 edges retain targets; 32 non-root construction handles are
  released after setup; traversal borrows strong edges without per-edge weak checks; releasing
  16 roots cascades through 96 edge releases, frees all 48 nodes, and weak upgrade after death
  fails.
- `graph-rc`: same as `graph-rc-nocheck` plus a weak liveness check on the parent back-pointer
  for every edge visit (480,000 checks reading the parent's strong count).
- `graph-rc-copy`: `graph-rc` plus a temporary retain/release around every edge visit
  (480,000 pairs).

## Linux benchmark results

Machine: Linux x86-64 (`7.2.15-1-omarchy`, 12 CPUs); compiler built from `321aab1` as Release
with `BUILD_TESTING=OFF` at `/tmp/opencode/rc-probe-build`. Mode timings use the `tests/bench.py`
protocol (11 runs, 3 warmups, median wall time including the same ~0.2 ms process startup);
all modes returned their expected deterministic checksum.

| Mode | Median (ms) | Min (ms) | Max (ms) | vs manual borrow | Output |
| --- | ---: | ---: | ---: | ---: | ---: |
| `events-copy` | 20.158 | 19.880 | 20.434 | +116.92% | 681423248 |
| `events-borrow` | 9.293 | 9.093 | 9.495 | baseline | 681423248 |
| `events-rc` | 9.971 | 9.714 | 12.024 | +7.30% | 681423248 |
| `events-rc-copy` | 11.667 | 11.496 | 11.823 | +25.55% | 681423248 |
| `graph-copy` | 10.824 | 10.687 | 11.014 | +103.00% | 1487710718 |
| `graph-borrow` | 5.332 | 5.102 | 5.929 | baseline | 1487710718 |
| `graph-rc-nocheck` | 5.555 | 5.465 | 5.780 | +4.18% | 1487710718 |
| `graph-rc` | 7.354 | 7.259 | 7.981 | +37.92% | 1487710718 |
| `graph-rc-copy` | 8.149 | 8.046 | 9.041 | +52.83% | 1487710718 |

Additional deltas:

- Events temporary copy (`events-rc-copy` vs `events-rc`): +1.696 ms (+17.01%) for
  1,024,000 retain/release pairs = ~1.66 ns per pair in bounds-checked simulation.
- Graph temporary copy (`graph-rc-copy` vs `graph-rc`): +0.795 ms (+10.81%) for 480,000
  retain/release pairs = ~1.66 ns per pair.
- Graph weak check (`graph-rc` vs `graph-rc-nocheck`): +1.799 ms (+32.39%) for 480,000
  weak-liveness checks = ~3.75 ns per check.

Interpretation: pure borrow dispatch/traversal plus lifecycle counts is within the 10% budget,
but the budget fails if hot dispatch copies a handle by value or a tight traversal upgrades or
checks a weak handle per edge. The simulated counts/checks use bounds-checked `Buffer.Read32`
and `Buffer.Write32`; an inline x64 non-atomic fast path (`add dword [ptr],1`;
`sub dword [ptr],1; jz cold`; weak check `cmp dword [ptr],0; je fail`) should be cheaper, so
these percentages are conservative estimates, not a compiler prototype measurement. The events
+7.30% median had one 12.024 ms outlier; a separate 21-run sample was +4.6%, still inside the
budget but showing the measurement margin is narrow.

Official fixture run:

```sh
python3 tests/bench.py --nifec /tmp/opencode/rc-probe-build/nifec \
  --filter mem_shared_probe --runs 11 --warmup 3 --no-examples
# mem_shared_probe compile=3.90ms median=30.832ms min=30.250ms binary=18904 bytes
```

The registered expected stdout is `16310623854364927088`. The fixture also compiled for
`windows-x64` (19,968 bytes) and the default mode printed the same checksum under Wine:
`16310623854364927088`; native Windows execution was not exercised.

### Weak/cycle check

`mem_shared_probe weak-cycle` prints `220` (`leaked * 100 + freed * 10 + weakAlive`):

- 2 nodes in a strong 2-node cycle remain alive (leak) after external handles are released;
- 2 nodes connected with one strong edge and one weak back-edge are both freed when external
  handles are released;
- weak upgrade/liveness after strong reaches zero reports not alive (0).

This encodes the expected RC tradeoff: cycles require a weak edge and otherwise leak
deterministically; no tracing cycle collector is added.

## Header and byte growth

Proposed layout is a 16-byte control header before object data at 16-byte alignment (counts
non-atomic in the first RC milestone). Exact size is `16 + payload`; arena/class-stride size
with 16-byte alignment is `align16(16 + payload)`. Object sizes for common payloads:

| Payload bytes | Exact RC bytes | Exact growth | 16-aligned stride | Aligned growth |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 24 | +200.0% | 32 | +300.0% |
| 16 | 32 | +100.0% | 32 | +100.0% |
| 24 | 40 | +66.7% | 48 | +100.0% |
| 40 | 56 | +40.0% | 64 | +60.0% |
| 48 | 64 | +33.3% | 64 | +33.3% |
| 64 | 80 | +25.0% | 80 | +25.0% |

Concrete fixture impact:

- Event handlers: 16 × 48 = 768 B manual vs 16 × 64 = 1,024 B RC (+256 B, +33.3%).
  Subscriber table with 4-byte offsets is 128 × 4 = 512 B vs 8-byte handles 1,024 B
  (+512 B, +100%); combined objects+table 1,280 B vs 2,048 B (+60.0%), excluding the shared
  arena header. The probe keeps subscriber entries at 4-byte offsets on both sides to isolate
  count operations; handle storage growth is listed separately.
- Graph nodes: 48 × 40 = 1,920 B manual vs 48 × 56 = 2,688 B exact (+40.0%) or 48 × 64 =
  3,072 B aligned (+60.0%). Edge entries in the probe are 8 bytes on both sides; an index-only
  4-byte edge table would double to 8-byte handles (384 B to 768 B, +100%).

The header is exactly 16 bytes as required, but the combined header + 16-byte alignment growth
is material for the intended handler/node sizes and poor for small objects. "Acceptable" is a
product/plan decision that has not been established; the classes milestone would need to
specify whether 16-byte alignment rounding applies to every class object and how handles
(8-byte pointers vs 4-byte offsets) affect collections.

## Retain/release, weak, and cycle requirements

Required semantics if RC moves forward:

- **Header layout:** 16 bytes, 16-byte aligned: non-atomic strong count, weak count, class/tag
  or flags metadata and reserved space. Object data begins at +16. Construct sets strong=1 and
  implicit weak=1 while strong is nonzero. Copy/field-store/argument-copy retains strong;
  overwrite and scope exit release; moves transfer without count changes; `in`/`ref` borrows
  perform no count operations. Overflow/underflow behavior and invalid handles must be specified.
- **Fast paths and drop glue:** codegen emits inline increment; decrement branches to a
  per-class cold helper on zero. Strong zero runs deterministic field drops in frozen order
  (owned buffers, nested classes, weak fields), then releases the implicit weak reference;
  allocation is freed when weak reaches zero. The helper is emitted only for modules using RC;
  non-RC binaries remain byte-identical. Class handles are rejected at exports/native
  declarations; raw FFI use remains unsafe with manual lifetime. Counts are non-atomic and
  single-thread only; a future threading model needs explicit atomic shared/send types rather
  than retrofitting atomics onto every reference.
- **Weak handles:** weak copy retains only weak count; weak release decrements weak and frees
  memory only when strong is already zero and weak reaches zero. Upgrade checks strong != 0
  and returns a strong handle or a defined failure; a weak handle must not resurrect an object
  whose strong already reached zero while weak memory is alive. The failure form needs
  `Option`/nullable class syntax with the classes milestone; no implicit nullable references.
  Weak upgrade during field-drop/reentrant release must see strong=0 and fail; the object
  header/weak count must remain valid until weak is zero. Weak fields need release glue on
  owner drop.
- **Cycles:** strong cycles leak; weak edges are the required cycle-breaking mechanism and
  must be documented as a leak rule. Debug allocation/leak counters can come later for tests;
  production correctness cannot depend on a tracing collector.
- **Missing prerequisites:** class declarations, class fields in structs/classes, owned buffer
  fields, destructor/drop glue, generic/owned containers, weak/option syntax, and class ABI
  (including aggregate passing/return and C ABI rejection) do not exist yet. `class` is not
  parsed; `impl`/`interface` report `E0210`. The classes milestone is not ready, and no RC
  compiler prototype exists to measure actual inline insertions, move elision, or drop glue.

## Gate recommendation

Do not start RC or classes-from-RC source work from this evidence. Keep the current model:
owned buffers, non-escaping local views, and `Arena` offsets with manual checkpoint discipline
cover the two modeled workloads today without binary/runtime changes. When the classes
milestone becomes active:

1. Amend `plans/memory-model.md` with class syntax, handle representation and size, weak upgrade
   syntax/return type, header/drop glue ABI on Linux and Windows, runtime/helper file ownership,
   and diagnostics.
2. Implement a small compiler prototype with inline non-atomic retain/release fast paths, move
   elision/borrow inference, per-class cold drop helper, and weak upgrade, then rerun
   `tests/bench/mem_shared_probe.nife` (same modes and 10% budget) plus Windows/Wine checks.
3. Re-evaluate header/alignment growth and handle-table growth against concrete app/engine
   consumers; if only borrow-dominated copy-light paths fit while copies/weak checks fail,
   require borrow inference or avoid per-edge weak upgrades before adopting RC.

No GC fallback is proposed.

## Reproduction commands

```sh
git rev-parse HEAD
# 321aab129cb232b7788367009e9c23fe598d3b0c

cmake -S . -B /tmp/opencode/rc-probe-build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build /tmp/opencode/rc-probe-build -j12

/tmp/opencode/rc-probe-build/nifec --target linux-x64 \
  -o /tmp/opencode/mem_shared_probe tests/bench/mem_shared_probe.nife

python3 tests/bench.py --nifec /tmp/opencode/rc-probe-build/nifec \
  --filter mem_shared_probe --runs 11 --warmup 3 --no-examples

/tmp/opencode/rc-probe-build/nifec --target windows-x64 \
  -o /tmp/opencode/mem_shared_probe.exe tests/bench/mem_shared_probe.nife
WINEDEBUG=-all wine /tmp/opencode/mem_shared_probe.exe all
```

Mode breakdown used direct runs of `/tmp/opencode/mem_shared_probe <mode>` with 3 warmups
and 11 timed runs, taking the median of wall-clock times (`time.perf_counter` around each
subprocess), for the nine modes in the results table; `weak-cycle` was run once for its
deterministic `220` output. All four event modes returned `681423248`, all five graph modes
returned `1487710718`, and the registered default `all` mode returned
`16310623854364927088`.
