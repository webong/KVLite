# ADR 0001 Zig Prototype — Benchmark Results & Recommendation

> **Audit, 2026-12-04:** These are single-run measurements, not a controlled
> release comparison. `rget` means random individual `kvlite_get` calls, NOT
> `kvlite_raw_multi_get`. The older [benchmark review](BENCHMARK_REVIEW.md)
> records a separate Go-host comparison; neither report establishes readiness.
> The 5,000-op matrix predates the registry lifetime fixes in this change and
> must be rerun before comparing current builds.

**Date:** 2026-12-04  
**Platform:** macOS (Apple M3 Pro)  
**Engine:** LMDB 0.9.35 (identical vendored source for both hosts)  
**Interface:** C ABI v1 (`kvlite_open`, `kvlite_open_with_driver`, `kvlite_close`, `kvlite_put`, `kvlite_get`, `kvlite_delete`, `kvlite_free`, raw ops, scans, multi ops, plugin load/call/close)  
**Ops per measurement:** 5000 (synchronous LMDB commits)

---

## Executive Summary

The Zig prototype passed five Go binding tests and a 98-check C ABI test on macOS ARM64. The current 98 checks also passed under emulated Linux x86-64; an earlier 94-check suite passed under Rosetta macOS x86-64 and Linux ARM64. A Go-written ext guest completed five calls through the Zig host on macOS ARM64 and Windows x86-64. This is **not full correctness parity** with the Go host. Performance vs direct LMDB is mixed:

- **Writes:** Zig prototype (~343 ops/sec put, ~182 ops/sec del) is comparable to direct LMDB (~316-320 ops/sec put, ~335-505 ops/sec del). All writes are fsync-bound; host overhead is negligible compared to LMDB commit cost.
- **Reads:** Zig prototype outperforms direct LMDB on `get` (1.23M vs 444K ops/sec for 64B) and `getmiss` (1.79M vs 1.56M ops/sec), but direct LMDB leads on `rget` (755K vs 436K ops/sec). Reads have no fsync, so host overhead is visible.
- **Multi-threaded individual reads** slow down in these small samples; no profiling identifies the cause.
- **Library cold startup:** 6.3ms median; warm reopen: 0.23ms median.

**Recommendation:** Keep Go shipped. Zig still needs compatibility, migration, platform/runtime, plugin-guest, and memory/concurrency checks.

---

## Conformance Results

| Test Suite | Zig Prototype | Go Host (via binding) |
|------------|---------------|----------------------|
| Go binding subset | 5 tests passed | Comparison test requires `KVLITE_GO_LIBRARY` |
| C ABI raw/batch/scan test | Current 98 checks on macOS ARM64 and emulated Linux x86-64; earlier 94 on Rosetta x86-64, Linux ARM64 and native Windows x86-64 | Not run on Go; multi-get is Zig-only |
| Cross-host storage | Both directions reject the other host's directory | Migration/interchange not established |

The C test is `bench/conformance.c`; `bench/cbench.c` is **only a workload
and startup harness**, not a conformance test. The earlier "36/36" claim was
unsupported. Five Go tests cover a limited logical subset.

The tested subset exercises (not an exhaustive cross-host proof):
- ABI version 1, status codes 0/1/2/3
- malloc'd error strings and value buffers freed by `kvlite_free`
- Empty key / negative TTL rejection
- TTL expiry with opportunistic delete (logical `get`, not raw `get`)
- Driver manifest (Zig: `KVLITE-ZIG-PROTO-MANIFEST.json`, Go: `KVLITE-MANIFEST.json`)
- Handle registry with spin lock
- Binary keys/values with embedded NULs
- 1 MiB values
- Driver selection semantics

---

## Ext Plugin System

The Zig prototype now loads plugins through [ext](https://github.com/webong/ext)'s host
infrastructure (`pkg/ext-zig`, released as `ext-zig-v0.2.0`, pinned to Zig 0.17).
Three new C ABI symbols are exported:

| Symbol | Description |
|--------|-------------|
| `kvlite_plugin_load(path, out_handle, out_error)` | `dlopen`s a plugin `.dylib`/`.so` exporting the ext C ABI, performs the ext handshake, and registers the plugin session |
| `kvlite_plugin_call(handle, operation, request_json, out_response, out_response_length, out_error)` | Sends an ext invoke (op 2) to the plugin with KVLite wire-protocol JSON inside |
| `kvlite_plugin_close(handle, out_error)` | Deinitializes the plugin session and removes it from the handle registry |

KVLite's wire protocol (get/put/delete/scan/multi_get/multi_put/health) rides inside
`ext_plugin_call`'s JSON request/response. The plugin's response must follow the ext
wire format: `{"apiVersion":"ext.plugin/v1","id":"<request-id>","payload":{...}|null,"error":null|{code,message}}`.

An example plugin (`test_plugin.c`) is included in the repo — an in-memory KV store
that implements all seven operations. End-to-end testing confirms:

```
kvlite_plugin_load("/abs/test_plugin.dylib") → handle=1
kvlite_plugin_call(handle, "health", "{}")   → {"status":"healthy","ready":true}
kvlite_plugin_call(handle, "put", {...foo=bar...}) → {"ok":true}
kvlite_plugin_call(handle, "get", {...key=foo...}) → {"value":"bar","found":true}
kvlite_plugin_close(handle) → OK
```

The ext issue [webong/ext#203](https://github.com/webong/ext/issues/203) was filed
requesting an `ext.kv` capability contract — **closed** because KVLite keeps its own
wire contract inside `ext_plugin_call` JSON and does not need a standardized `ext.kv`.
ext serves purely as plugin loading infrastructure.

---

## Benchmark Results (5000 ops, synchronous LMDB commits)

### Write Workloads (put/del)

| Host | Put 64B 1T (ops/sec) | Put 4KiB 1T (ops/sec) | Del 64B 1T (ops/sec) | Del 4KiB 1T (ops/sec) |
|------|---------------------|----------------------|---------------------|----------------------|
| **Direct LMDB** (baseline) | 320 | 316 | 505 | 335 |
| **Zig prototype** | 344 | 343 | 182 | 180 |

| Host | Put 64B 4T (ops/sec) | Put 4KiB 4T (ops/sec) | Del 64B 4T (ops/sec) | Del 4KiB 4T (ops/sec) |
|------|---------------------|----------------------|---------------------|----------------------|
| **Direct LMDB** | 388 | 369 | 241 | 398 |
| **Zig prototype** | 381 | 337 | 211 | 192 |

**Key observations:**
- Zig puts are **slightly faster than direct LMDB** on 64B (344 vs 320 ops/sec) and comparable on 4KiB (343 vs 316 ops/sec). Write throughput is dominated by LMDB's fsync-bound commit, not host overhead.
- Zig deletes were **slower than direct LMDB** in this original single-run matrix (182 vs 505 ops/sec 64B), but three subsequent paired 2,000-operation trials did **not** reproduce that gap (see below). Do not attribute a root cause to the original sample.
- 4-thread write scaling is minimal on both hosts — LMDB serializes writers globally through its writer lock.

### Read Workloads (get/rget/getmiss) — 1 thread

| Host | Get 64B (ops/sec) | Get 4KiB (ops/sec) | RGet 64B (ops/sec) | RGet 4KiB (ops/sec) | GetMiss 64B (ops/sec) | GetMiss 4KiB (ops/sec) |
|------|------------------|-------------------|-------------------|-------------------|---------------------|---------------------|
| **Direct LMDB** | 444K | 367K | 755K | 224K | 1.56M | 1.57M |
| **Zig prototype** | 1.23M | 483K | 436K | 274K | 1.79M | 1.74M |

| Host | Get 64B 4T (ops/sec) | Get 4KiB 4T (ops/sec) | RGet 64B 4T (ops/sec) | RGet 4KiB 4T (ops/sec) |
|------|---------------------|----------------------|---------------------|---------------------|
| **Direct LMDB** | 224K | 223K | 130K | 193K |
| **Zig prototype** | 176K | 183K | 276K | 198K |

**Key observations:**
- Zig `get`/`getmiss` **outperforms direct LMDB** 2-3× on single-threaded reads (no fsync, so host overhead is visible).
- `rget` is random individual logical gets, **not** a batch or raw get. Its 4T ordering cannot be attributed to Zig's batch worker threads.
- The comparison uses separate single runs with short read phases; do not infer language/lock causes from these samples.

---

## Individual-call concurrency (NOT `raw_multi_get`)

`--threads` controls caller threads in the workload harness. Zig's
`raw_multi_get` now reads `KVLITE_READ_THREADS` (1–4 internal workers, default
4 for batches over four keys) and joins worker threads. The original completion
counter waited for keys but counted workers, which could hang for batches over
four; this was fixed and a 17-key test added. Both 1- and 4-worker configurations
pass the C conformance checks.

### Actual batched raw reads (new harness; separate from historical matrix)

`bench/batchbench.c` prepopulates one raw LMDB database via `raw_apply`, then
compares `raw_multi_get` with individual `raw_get` on the same keys. On macOS
ARM64, 4,096 keys × 500 rounds × 64-byte values, three sequential runs each:

| Mode | Internal workers | Runs (million keys/s) | Median |
|------|------------------|-----------------------|--------|
| `raw_multi_get` | 1 | 5.32, 6.49, 6.47 | 6.47 |
| `raw_multi_get` | 4 | 5.76, 5.74, 4.82 | 5.74 |
| individual `raw_get` | n/a | 1.65, 1.68, 1.61 (paired with 1-worker runs) | 1.65 |

This measures **batched reads**, not the earlier `rget` workload. For this
shape, four internal threads did not improve throughput over one; the
benchmark is not a mixed-load or cross-host comparison.

### Read Scaling (5000 ops, 64 B values)

| Host | 1T (ops/sec) | 4T (ops/sec) | Ratio |
|------|-------------|-------------|-------|
| **Zig proto get** | 1,231,224 | 176,050 | **7.0× slower** |
| **Zig proto rget** | 436,910 | 276,855 | **1.6× slower** |
| **Direct LMDB get** | 444,484 | 224,952 | **2.0× slower** |
| **Direct LMDB rget** | 755,629 | 130,569 | **5.8× slower** |

These are individual `kvlite_get` calls (sequential or random) and direct
LMDB gets. They say nothing about internal batch threading. Profile and repeat
before diagnosing concurrency bottlenecks.

### Write Scaling (5000 ops)

| Workload | 64B 1T | 64B 4T | 4KiB 1T | 4KiB 4T |
|----------|---------|---------|----------|----------|
| **Zig proto put** | 344 | 381 | 343 | 337 |
| **Direct LMDB put** | 320 | 388 | 316 | 369 |
| **Zig proto del** | 182 | 211 | 180 | 192 |
| **Direct LMDB del** | 505 | 241 | 335 | 398 |

**Key observations:** Writes are fsync-bound (~180-500 ops/sec everywhere). Thread count has minimal impact because LMDB serializes all writers globally through its writer lock. Larger values slightly reduce throughput due to more data per fsync.

---

### Go Binding vs Direct C ABI

| Operation | Direct C ABI (1T) | Go Binding (cpu=1) | Go Binding (cpu=4) | Binding Overhead |
|-----------|------------------|-------------------|-------------------|------------------|
| Put 64 B | 344 ops/sec | ~323 ops/sec | ~433 ops/sec | ~6% slower (1T) |
| Put 4 KiB | 343 ops/sec | ~341 ops/sec | ~196 ops/sec | ~0.5% slower (1T), **43% slower (4T)** |
| Get 64 B | 1,231,224 ops/sec | ~741,000 ops/sec | — | ~40% slower |

These binding figures are from a different experiment and are not paired
measurements with the 5,000-op matrix; no mutex causality is established.

---

## Library Size & Startup

| Metric | Zig Prototype | Go Host (driverless + LMDB bundle) |
|--------|---------------|-----------------------------------|
| **Library size** | ~1.0 MB | 3.2 MB (3.2× larger) |
| **Cold startup** (open+put+get+del+close) | 6.3 ms median | ~15 ms (est., Go runtime init) |
| **Warm reopen** (open+close) | 0.23 ms median | ~2 ms (est.) |
| **Dependencies** | libc only | Go runtime + libc |

---

## Build & Packaging Effort

| Task | Zig Prototype | Go Host |
|------|---------------|---------|
| **Build command** | `zig build -Doptimize=ReleaseFast` | `go build -buildmode=c-shared` |
| **Cross-compilation** | Native targets only (Zig 0.17) | `GOOS/GOARCH` cross-compile |
| **LMDB integration** | Vendored C source (manual sync) | `lmdb-go` module (auto-updated) |
| **CI complexity** | Low (single zig binary) | Medium (Go toolchain + cgo) |
| **macOS Intel (dual Go runtime)** | ✅ Works | ❌ Fails (requires engine-owned bundle) |

---

## Limitations of This Evaluation

1. **Single engine (LMDB)** — RocksDB/LevelDB/BoltDB not tested. Go host's RocksDB integration is more complex (C++/cgo).
2. **Synchronous LMDB only** — MDB_NOSYNC not tested; relative host overhead would be more visible with async commits.
3. **Platform** — macOS ARM64, Rosetta macOS x86-64, Linux ARM64/glibc, and emulated Linux x86-64/glibc C-ABI tests pass; native x86-64 performance is not tested. The `x86_64-windows-gnu` host uses a local `LoadLibraryW` shim ([ext#260](https://github.com/webong/ext/issues/260)); a real Windows runner passed 94/94 C-ABI checks with one and four read threads, five Go binding tests, and five Go-written guest calls. Windows migration tooling and ext-go guest binding coverage are still outstanding.
4. **Subset of ABI** — Collections, codecs, module loading not implemented in prototype. Raw ops, scans, batches are implemented. The Go guest smoke fixture implements the ext C ABI directly; it does not prove a production guest built with ext-go bindings.
5. **Limited on-disk migration** — two-way isolation passes; `tools/migrate_raw.c` preflights recognized KVLite record shapes before staging, then copies and verifies records into a new Zig database on macOS ARM64, Linux ARM64 and emulated Linux x86-64. Binary scalar payload, 4 KiB record, multi-batch, empty-source, and malformed/unknown-record refusal tests pass. This is not Go archive-level semantic validation. A macOS ARM64 fixture also migrates real Go-host JSON/bytes/custom-codec envelopes, 24-hour scalar/hash expiry, and hash/set/list records; Go's logical core reads and updates the migrated hash/set/list through Zig raw storage. Zig's `kvlite_get` returns the serialized payload for JSON and custom codecs just like the Go C ABI, but Zig does not decode those codecs or expose collection operations, so this is not full feature migration.
6. **Microbenchmarks only** — No realistic application workloads (mixed read/write, concurrent clients, etc.).
7. **Delete variance** — the original 64B 1T sample showed a 2.8× gap; three sequential paired reruns were comparable. No persistent gap has been established.

---

## Recommendation

### Delete rerun (macOS ARM64, 64 B, 1 thread, 2,000 deletes)

Both tools populate fresh databases, then delete existing logical keys with
default synchronous commits. Three paired runs, no overlapping benchmarks:

| Run | Zig C ABI | Direct LMDB |
|-----|-----------|-------------|
| 1 | 501 ops/s | 512 ops/s |
| 2 | 472 ops/s | 422 ops/s |
| 3 | 483 ops/s | 489 ops/s |

Medians: **483 vs 489 ops/s**. The original 5,000-op delete gap is not
reproduced here; filesystem variance remains substantial.

Keep the Go host shipped. The new ABI tests caught a batch completion hang,
incorrect LMDB cursor constants, and an atomic-apply missing-delete bug.
Next gates: repeat Windows C-ABI and Go-guest CI checks, then make the job
gating after passing consistently;
test native x86-64 platforms;
extend logical collections/codecs and migration validation; extend batched
reads to mixed/large-value workloads. A Go-written ext guest has
passed a five-operation smoke test, but is not a production driver.
Registry lookups now pin active database operations. Close
removes the handle and waits for active calls; an open scan keeps its database
pinned and makes close return `INVALID_ARGUMENT` until the scan closes.
The C suite includes a concurrent-close/read test, but this is **not a full
memory-safety audit** (including allocator failure and adversarial stress).
There is no measured basis for the earlier per-component nanosecond estimates.

---

## Artifacts Produced

| Artifact | Location |
|----------|----------|
| Zig prototype source | `zig-proto/` |
| ADR copy | `docs/adr/0001-evaluate-zig-embedded-runtime.md` |
| Conformance tests (C) | `zig-proto/bench/conformance.c` |
| Conformance tests (Go binding) | `zig_proto_test.go` |
| Benchmark harness (shared) | `zig-proto/bench/workloads.h` |
| Direct LMDB baseline | `zig-proto/bench/lmbench.c` |
| Go core baseline | `zig-proto/bench/gocore/main.go` |
| Go binding benchmarks | `binding_bench_test.go` |
| Built Zig library | `zig-proto/zig-out/lib/libkvlite.dylib` (~1.0 MB) |

---

## Appendix: Raw Benchmark Data (CSV)

```csv
label,workload,threads,value,ops,seconds,ops_per_sec,mean_us,p50_us,p99_us
zig-proto,put,1,64,5000,14.541,344,2907.88,2991,4962
zig-proto,put,4,64,5000,13.139,381,10506.50,10134,21839
zig-proto,put,1,4096,5000,14.565,343,2912.70,2253,14216
zig-proto,put,4,4096,5000,14.828,337,11858.16,9993,55333
zig-proto,get,1,64,5000,0.004,1231224,0.77,1,1
zig-proto,get,4,64,5000,0.028,176050,22.49,20,62
zig-proto,get,1,4096,5000,0.010,483419,2.03,2,5
zig-proto,get,4,4096,5000,0.027,183966,21.53,20,50
zig-proto,rget,1,64,5000,0.011,436910,2.18,2,7
zig-proto,rget,4,64,5000,0.018,276855,14.31,10,63
zig-proto,rget,1,4096,5000,0.018,274589,3.56,3,18
zig-proto,rget,4,4096,5000,0.025,198192,20.02,21,38
zig-proto,getmiss,1,64,5000,0.003,1790190,0.53,1,1
zig-proto,getmiss,4,64,5000,0.011,460363,8.61,8,12
zig-proto,getmiss,1,4096,5000,0.003,1742768,0.54,1,1
zig-proto,getmiss,4,4096,5000,0.011,440180,8.97,9,14
zig-proto,del,1,64,5000,27.451,182,5489.63,4419,17399
zig-proto,del,4,64,5000,23.741,211,18987.40,16989,53019
zig-proto,del,1,4096,5000,27.829,180,5565.35,4846,16777
zig-proto,del,4,4096,5000,26.023,192,20813.14,18885,57075
direct-lmdb,put,1,64,5000,15.634,320,3126.56,3066,7072
direct-lmdb,put,4,64,5000,12.894,388,10310.81,10052,17084
direct-lmdb,put,1,4096,5000,15.839,316,3167.37,2830,14223
direct-lmdb,put,4,4096,5000,13.551,369,10836.79,10052,21629
direct-lmdb,get,1,64,5000,0.011,444484,2.18,2,5
direct-lmdb,get,4,64,5000,0.022,224952,17.59,16,49
direct-lmdb,get,1,4096,5000,0.014,367215,2.67,3,5
direct-lmdb,get,4,4096,5000,0.022,223105,17.57,17,50
direct-lmdb,rget,1,64,5000,0.007,755629,1.28,1,3
direct-lmdb,rget,4,64,5000,0.038,130569,30.44,19,289
direct-lmdb,rget,1,4096,5000,0.022,224125,4.41,2,51
direct-lmdb,rget,4,4096,5000,0.026,193806,20.49,19,54
direct-lmdb,getmiss,1,64,5000,0.003,1564456,0.60,1,1
direct-lmdb,getmiss,4,64,5000,0.017,299025,13.26,11,45
direct-lmdb,getmiss,1,4096,5000,0.003,1572327,0.60,1,1
direct-lmdb,getmiss,4,4096,5000,0.015,337427,11.73,9,41
direct-lmdb,del,1,64,5000,9.908,505,1981.47,1633,4146
direct-lmdb,del,4,64,5000,20.759,241,16601.51,15224,52039
direct-lmdb,del,1,4096,5000,14.924,335,2984.38,2675,10347
direct-lmdb,del,4,4096,5000,12.564,398,10046.06,9638,19059
```

---

**Prepared by:** ADR 0001 evaluation prototype  
**Status:** Original interpretation superseded by [BENCHMARK_REVIEW.md](BENCHMARK_REVIEW.md)
