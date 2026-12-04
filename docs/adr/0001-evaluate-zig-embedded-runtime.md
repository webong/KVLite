---
status: accepted
---

# Build Zig as the KVLite host; guests may be in Go

KVLite is embedded-first and language-neutral. The **host** is implemented in Zig, exposing the C interface in `capi/kvlite.h`. **Guests** (plugins, engine drivers, codecs, transport stores) may be written in Go or any other language that implements ext's guest bindings, and are loaded by the Zig host through ext's plugin infrastructure (`pkg/ext-zig`, `ext.host.CShared`, `ext.host.Session`).

The Zig host implements the C ABI v1 subset (`kvlite_open`, `kvlite_close`, `kvlite_put`, `kvlite_get`, `kvlite_delete`, `kvlite_free`, raw operations, scans, multi ops, batch apply) backed by vendored LMDB 0.9.35. Plugins are C shared libraries exporting the ext C ABI (`ext_plugin_abi_version`, `ext_plugin_open`, `ext_plugin_call`, `ext_plugin_close`); KVLite's wire protocol rides inside `ext_plugin_call`'s JSON request/response. Go guests use ext's Go guest bindings (`pkg/ext-go`) to implement the same ext plugin ABI and are loaded identically.

Build incrementally behind the existing C interface. Each implemented operation must honor its documented status codes, buffer ownership, error handling, driver selection, concurrency, and persistence semantics, with conformance tests through the same interface used by language bindings. Extend from the initial LMDB slice toward engine-neutral storage, collections, TTL, raw operations, atomic batches, scans, and independently installable engine and transport extensions. Keep code, tests, build tooling, and packaging suitable for eventual production use, even while the candidate is incomplete.

Measure the Zig host against the Go host using the same engine implementation where feasible, machine, durability settings, data sizes, workload, and language-binding path. Record raw results and build flags; distinguish engine, host, and binding costs. Use benchmarks to guide implementation, not as a reason to leave the Zig implementation deliberately shallow.

The Zig host is **the** runtime candidate under this ADR. The Go host remains the shipped implementation until the Zig host passes the required correctness, compatibility, on-disk migration, platform, extension-loading, and binding checks and a separate release decision is made. Until compatibility is demonstrated, use isolated directories and do not open existing Go-host data with Zig. Do not silently change the C or module ABI.

## Candidate platform gate (2026-12-04)

The tested Zig candidate targets macOS and glibc Linux on ARM64 and x86-64
(x86-64 checks ran under Rosetta/emulation, not native hardware). Windows
x86-64 now **cross-builds** with a Zig-host Windows image/symbol-lookup shim:
the pinned ext-zig 0.2.0 calls `std.DynLib.open`, unsupported on Windows by
Zig 0.17.1, while the shim constructs the same `ext.host.CShared` object
using UTF-8 → UTF-16 conversion, `LoadLibraryW`, and `GetProcAddress`. ext still owns the session and
wire protocol. The upstream gap is tracked in
[webong/ext#260](https://github.com/webong/ext/issues/260).
The Zig candidate's real Windows runner passed 94/94 C-ABI checks at one and
four read threads, five Go binding tests, and five Go-written C-ABI guest
calls. This establishes a tested Windows candidate subset, **not a Windows
release decision**: the Windows migration tool, ext-go guest bindings, and
broader correctness audit are outstanding. The shipped Go host continues to
support Windows. Keep the candidate CI job non-gating until repeat passes and
the remaining release gates are addressed.

An offline Go-LMDB → isolated Zig-LMDB migration is available through
`zig-proto/tools/migrate_validated`: it calls Go's logical archive `Export`
validator before the raw copier checks all stored record shapes. The copier
verifies copied engine records without issuing source record writes and
rejects unknown storage kinds or malformed encodings before staging. A
fixture also refuses mixed logical types before creating a destination.
A fixture seeds real Go-host JSON/bytes
scalars and hash/set/list records and reads the migrated records through the
Go logical core over Zig's raw ABI on macOS ARM64 and Linux ARM64. This proves
record preservation, **not Zig-native logical feature parity**: Zig still
lacks the Go host's collection and codec APIs. Keep migration opt-in and
reversible; do not reinterpret the source database in place.

## Host/Guest Language Split

| Component | Language | Mechanism |
|-----------|----------|-----------|
| Host (C ABI, registry, LMDB engine, plugin loader) | Zig | `zig-proto/`, `ext.host` |
| Guests / plugins | Go or any ext guest language | ext C ABI + ext guest bindings |
| Go host (existing, shipped) | Go | `kvlite/` root package |
