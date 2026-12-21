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

## Graduation plan: making Zig the shipped host

"The host" that consumers load is the C-shared library installed from
`dist/<version>/<target>/host/lib/libkvlite.<dylib|so>` / `kvlite.dll`
(built today by `make release-c-shared` → `scripts/build-release.sh
--component c-shared` from the Go `capi` package). Every language binding
loads that library through `capi/kvlite.h`; the Zig candidate exports the same
v1 surface from `zig-proto/zig-out/lib`. Switching hosts is therefore a
release-engineering change plus validation gates — the Go *package*
(`import "kvlite"`) remains an in-process Go library for Go users and is not
"the host". The gates below are ordered; the default switches only when all of
G1–G6 pass and a separate release decision lands (G7).

- [x] **G1 — Real bindings against the Zig library.** The Python/Rust/PHP/
  Ruby/Node suites currently run against `lib/bindings/test-fixtures/
  mock_kvlite.c`; only the Go binding tests point at the real Zig library.
  Parametrize each binding suite with `KVLITE_*_LIBRARY` and run it against
  the Zig build in CI. **Python is done** (2026-12-05): `run.sh` honors
  `KVLITE_TEST_LIBRARY` + `KVLITE_TEST_DRIVER`, the suite and the
  default-driver `real_native.py` path pass against the Zig library on macOS
  ARM64 and run in the Linux CI job. **Rust is done** (2026-12-05):
  `native.rs` honors `KVLITE_RUST_TEST_LIBRARY` + `KVLITE_RUST_TEST_DRIVER`,
  both native tests pass against the Zig library on macOS ARM64 and run in
  the Linux CI job. **PHP is done** (2026-12-17): `run.sh` honors
  `KVLITE_PHP_TEST_LIBRARY` + `KVLITE_PHP_TEST_DRIVER`; the FFI suite passes
  against the Zig library on macOS ARM64 and runs in the Linux CI job. The
  legacy-ABI scenario (a library *without* `kvlite_open_with_driver`) stays
  mock-only by design. **Ruby is done** (2026-12-17): the opt-in real-library
  test honors `KVLITE_TEST_NATIVE_LIBRARY` + `KVLITE_TEST_NATIVE_DRIVER` and
  covers JSON/TTL, binary keys, delete/NotFound, argument validation, close,
  and reopen persistence; it passes against the Zig library on macOS ARM64 and
  runs in the Linux CI job. **Node is done** (2026-12-17): `run.sh` honors
  `KVLITE_NODE_TEST_LIBRARY` + `KVLITE_TEST_DRIVER`; the N-API suite passes
  against the Zig library on macOS ARM64 and runs in the Linux CI job.
  **Closed 2026-12-17:** CI run 50022552957 (commit `b2e2550`) passed all
  five suites against the Zig `libkvlite.so` on Linux x86-64. Follow-up:
  run the same suites against the Zig DLL in the Windows candidate job.
- [ ] **G2 — Release packaging.** `scripts/build-release.sh --host-impl zig`
  builds the Zig candidate into the same `dist/<version>/<target>/host`
  layout (library, header, LMDB license notices, checksums); the driverless
  host bundle refuses a `cli` component under the Zig implementation.
  `make test-install-components` proves the installed Zig library serves the
  Python ctypes binding from a real prefix. Remaining: native-runner runtime
  validation for macOS x86-64 and Linux x86-64 (today Rosetta/emulation
  only); Windows x86-64 and macOS/Linux ARM64 are already native-verified.
- [x] **G3 — CLI and modules.** **Decided (2026-12-17):** the `kvlite` CLI
  stays a Go program and is a *client* shipped separately from the embedded
  host library; the Zig library is the host. **Implemented 2026-12-21:**
  `scripts/install.sh` gains `cli` (owns `bin/kvlite`, no library) and
  `host-lib` (library + header, no CLI) components beside the unchanged
  combined `host`; `make test-install-components` proves CLI-only,
  host-lib-only, combined, and expected-failure installs.
- [ ] **G4 — Migration shipped.** **Implemented 2026-12-21:** the host bundle
  gains a `migration` component staging `migration/migrate_raw.c` (patched to
  build against the installed C ABI header) and `migration/MIGRATION.md`
  ([docs/migration-go-to-zig.md](../docs/migration-go-to-zig.md): procedure,
  the Go `Export` preflight, rollback guarantees, and the Windows gap).
  `make test-install-components` compiles the shipped source against the
  installed header and runs it. Remaining: publish the guide link in release
  notes at cutover (G7) and a Windows migration path.
- [ ] **G5 — Candidate CI gating.** Make the Zig jobs (Linux x86-64, Windows,
  plus a new macOS ARM64 job) required for release, after they pass
  consistently.
- [ ] **G6 — Assurance.** Memory-safety runs (ASAN/TSAN or valgrind) over the
  conformance and stress suites; rerun the 5,000-op matrix on native x86-64
  with current code; prove a guest built with the ext-go bindings loads
  through the Zig host (direct C-ABI exports are proven; ext-go is not); land
  upstream ext-zig Windows support ([ext#260](https://github.com/webong/ext/issues/260))
  or keep the documented local shim.
- [ ] **G7 — Cutover.** Flip `build-release.sh`'s default host to Zig, publish
  a migration guide, keep the Go c-shared bundle available for one deprecation
  window, then stop publishing it and update this ADR.

## Host/Guest Language Split

| Component | Language | Mechanism |
|-----------|----------|-----------|
| Host (C ABI, registry, LMDB engine, plugin loader) | Zig | `zig-proto/`, `ext.host` |
| Guests / plugins | Go or any ext guest language | ext C ABI + ext guest bindings |
| Go host (existing, shipped) | Go | `kvlite/` root package |
