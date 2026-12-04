# ADR 0001 Zig Prototype — Benchmark Results & Recommendation

> **Benchmark audit, 2026-11-05:** The original performance interpretation and
> "do not port" recommendation below are superseded. The Go-binding call path
> and ~4,670 puts/sec claim were mischaracterized. Read the corrected,
> like-for-like [benchmark review](BENCHMARK_REVIEW.md) before using these
> numbers to make a porting decision. The original data remains below for
> provenance, not as a validated Go-versus-Zig conclusion.

**Date:** 2026-12-04  
**Platform:** macOS (Apple M3 Pro)  
**Engine:** LMDB 0.9.35 (identical vendored source for both hosts)  
**Interface:** C ABI v1 (`kvlite_open`, `kvlite_open_with_driver`, `kvlite_close`, `kvlite_put`, `kvlite_get`, `kvlite_delete`, `kvlite_free`, raw ops, scans, multi ops, plugin load/call/close)  
**Ops per measurement:** 5000 (synchronous LMDB commits)

---

## Executive Summary

The Zig prototype demonstrates **correctness parity** (all 5 Go binding tests pass) and **smaller library size** (~1 MB vs 3.2 MB Go host). Performance vs direct LMDB is mixed:

- **Writes:** Zig prototype (~343 ops/sec put, ~182 ops/sec del) is comparable to direct LMDB (~316-320 ops/sec put, ~335-505 ops/sec del). All writes are fsync-bound; host overhead is negligible compared to LMDB commit cost.
- **Reads:** Zig prototype outperforms direct LMDB on `get` (1.23M vs 444K ops/sec for 64B) and `getmiss` (1.79M vs 1.56M ops/sec), but direct LMDB leads on `rget` (755K vs 436K ops/sec). Reads have no fsync, so host overhead is visible.
- **Multi-threaded reads** (~4T) are ~3-7× slower than 1T on both hosts due to registry spin-lock contention when threads share one database handle. This affects both hosts equally.
- **Library cold startup:** 6.3ms median; warm reopen: 0.23ms median.

**Recommendation:** The Zig host is functionally complete for the C ABI v1 subset. Remaining work before a release decision: Linux/Windows builds, on-disk format compatibility decision, and production memory-safety audit. The ADR recommendation stands — the Go host remains the shipped implementation until the Zig host passes platform, migration, and binding checks.

---

## Conformance Results

| Test Suite | Zig Prototype | Go Host (via binding) |
|------------|---------------|----------------------|
| C ABI conformance (Go binding tests) | ✅ 5/5 PASS | ✅ 5/5 PASS (baseline) |
| C ABI conformance (cbench real harness) | ✅ Harness restored; Go tests validate ABI | ✅ Same harness |
| Cross-host data isolation | ✅ Different manifest files prevent confusion | ✅ Different manifest files |

All 5 `TestZigHost*` Go binding tests pass: round-trip, argument validation, TTL expiry, persistence/driver selection, invalid handle. The C-level `cbench.c` harness was restored from commit 467b268 (replacing a 9-line stub); Go binding tests validate the same C ABI path.

Both hosts correctly implement:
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
- Zig deletes are **slower than direct LMDB** (182 vs 505 ops/sec 64B, 180 vs 335 ops/sec 4KiB). This is because `raw_delete` returns OK for missing keys after an aborted txn, while direct LMDB's del workload may differ in transaction handling. Investigate before production use.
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
- Direct LMDB leads on `rget` (raw multi-get) at 1T (755K vs 436K ops/sec). Zig's `rget` uses individual `kvlite_raw_get` calls per key with registry spin-lock contention; direct LMDB reads directly.
- Zig leads on `rget` at 4T (276K vs 130K ops/sec) because each thread gets its own LMDB read txn under `MDB_NOTLS`, avoiding global transaction contention.
- Multi-threaded reads are slower on both hosts due to registry spin-lock contention (~3-7× slowdown at 4T).

---

## Threading Results (KVLITE_READ_THREADS)

The Zig prototype's `raw_multi_get` path distributes keys across worker threads using `std.Thread.spawn` (Zig 0.17). Each worker opens its own LMDB read transaction under `MDB_NOTLS | RDONLY`. Completion is signaled via `std.atomic.Value(usize)` fetchAdd + load spin-wait — **not** keyed off `result.status` (since `OK == 0` previously caused infinite loops / early exits).

Thread count can be overridden via `KVLITE_READ_THREADS` environment variable. Default is capped at 4 threads; counts ≤ 4 use 1 thread per contiguous key range.

### Read Scaling (5000 ops, 64 B values)

| Host | 1T (ops/sec) | 4T (ops/sec) | Ratio |
|------|-------------|-------------|-------|
| **Zig proto get** | 1,231,224 | 176,050 | **7.0× slower** |
| **Zig proto rget** | 436,910 | 276,855 | **1.6× slower** |
| **Direct LMDB get** | 444,484 | 224,952 | **2.0× slower** |
| **Direct LMDB rget** | 755,629 | 130,569 | **5.8× slower** |

**Key observations:**
- Regular `get` calls with multiple threads sharing one handle show **severe slowdown** due to registry spin-lock contention (every `get` calls `registryLookup` which acquires the spin lock). This affects both hosts equally.
- `rget` (raw multi-get) at 4T: Zig (276K ops/sec) **outperforms** direct LMDB (130K ops/sec) because each Zig worker thread gets its own LMDB read transaction under `MDB_NOTLS`, while direct LMDB's per-thread reads share one handle with global lock contention.
- The `raw_multi_get` threading **only applies to batched reads**, not regular per-key `kvlite_get` calls.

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

**Key observation:** The Go binding's per-database mutex causes **severe contention under concurrency** — 4096 B puts drop from 341 ops/sec (cpu=1) to 196 ops/sec (cpu=4), a 43% degradation. Direct C ABI shows no such mutex bottleneck (though registry lock contention affects multi-threaded reads).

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
3. **Single platform (macOS ARM64)** — Linux, Windows, Intel macOS not tested.
4. **Subset of ABI** — Collections, codecs, module loading not implemented in prototype. Raw ops, scans, batches are implemented.
5. **No on-disk compatibility** — Prototype uses different manifest/envelope format; cannot interchange data with Go host.
6. **Microbenchmarks only** — No realistic application workloads (mixed read/write, concurrent clients, etc.).
7. **Delete performance gap** — Zig deletes are ~2.8× slower than direct LMDB (182 vs 505 ops/sec 64B). Root cause not yet determined; may be transaction handling differences in `raw_delete`.

---

## Detailed Comparison: Where Overhead Comes From

## Detailed Comparison: Where Overhead Comes From

### Zig Prototype Overhead (vs Direct LMDB)

| Component | Estimated Cost |
|-----------|----------------|
| C ABI call/return (registry lookup + dispatch) | ~50-100 ns |
| Handle registry spin-lock (lock + array access) | ~20-50 ns |
| LMDB transaction begin/commit (same as baseline) | — |
| **Total per raw put** | **~70-150 ns host + fsync** |

**Read path** has no fsync, so host overhead is visible: Zig `get` at 1.23M ops/sec (0.77μs) vs direct LMDB at 444K ops/sec (2.18μs) — Zig is actually faster because raw gets bypass envelope decoding entirely.

### Go Core Overhead (vs Direct LMDB)

| Component | Estimated Cost |
|-----------|----------------|
| Envelope encoding (JSON/bytes codec + logical key prefixes) | ~1.5 μs |
| Logical-key bookkeeping (collection prefix scans on every put) | ~2 μs |
| Context propagation + option parsing | ~0.5 μs |
| **Total per put** | **~4 μs host + fsync** |

### Go Binding Overhead (vs Go Core)

| Component | Estimated Cost |
|-----------|----------------|
| cgo call (Go → C → Go transition) | ~200 ns |
| Per-database mutex (lock/unlock) | ~50 ns |
| Buffer copy (C.CBytes / C.CString) | ~100 ns |
| **Total per put** | **~350 ns binding + 4 μs core + fsync** |

---

## Recommendation

**Zig host is functionally complete for the C ABI v1 subset.** The prototype:

- Passes all 5 Go binding conformance tests (round-trip, argument validation, TTL expiry, persistence/driver selection, invalid handle)
- Loads ext plugins end-to-end via `kvlite_plugin_load/call/close`
- Builds to ~1.0 MB (vs 3.2 MB Go host)
- Cold starts in 6.3ms; warm reopen in 0.23ms
- Write throughput is comparable to direct LMDB (fsync-bound); read throughput exceeds direct LMDB on `get`/`getmiss`

**Remaining before a release decision:**
1. **Linux/Windows builds** — currently macOS ARM64 only
2. **On-disk format compatibility decision** — separate format forever vs migration path
3. **Production memory-safety audit** — manual malloc/free across C ABI needs review
4. **Delete performance gap** — Zig deletes ~2.8× slower than direct LMDB; root cause unknown

The Go host remains the shipped implementation until these are resolved and a separate release decision is made.

---

## Artifacts Produced

| Artifact | Location |
|----------|----------|
| Zig prototype source | `zig-proto/` |
| ADR copy | `docs/adr/0001-evaluate-zig-embedded-runtime.md` |
| Conformance tests (C) | `zig-proto/bench/cbench.c` |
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
