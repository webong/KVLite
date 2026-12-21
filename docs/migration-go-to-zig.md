# Migrating a Go-host KVLite database to the Zig host (offline)

This is the opt-in path for moving data from the shipped Go host to the Zig
runtime candidate ([ADR 0001](adr/0001-evaluate-zig-embedded-runtime.md)).
The Zig and Go hosts use different on-disk manifests and refuse each other's
directories by construction; migration copies records into a **new** Zig
database and never modifies the source. Keep the source directory as your
rollback copy until you have independently verified the destination.

## What is migrated

All raw engine records of the recognized KVLite logical keyspace: scalar
values (any codec, kept as stored envelope bytes), hashes, sets, lists, and
collection expiry metadata. The destination is verified record-for-record
against a source snapshot scan before it is published with a no-overwrite
rename. Arbitrary engine records outside KVLite's keyspace are refused.

**Not migrated by this tool:** nothing is deleted or rewritten in place, and
the Zig host does not yet implement the Go package's collection/codec APIs
natively. Clients that need `HGetAll`, `SMembers`, `LRange`, or codec
decoding can use the Go logical core over the migrated Zig raw storage (see
`src/zig_migration_collections_test.go` for the tested pattern).

## Procedure (POSIX: macOS or Linux)

Run only while **no process is writing** to the source database, and with a
destination path that does not exist. Requires the Go LMDB c-shared bundle
(the Go host's `libkvlite` library) and the Zig host library.

1. Recommended preflight — Go's logical archive validator (catches mixed
   logical types and invalid codec metadata before anything is created):

   ```bash
   go run -tags kvlite_migration_tool \
     github.com/webong/kvlite/zig-proto/tools/migrate_validated \
     <migrate_raw> <go-libkvlite> <zig-libkvlite> <source-db> <new-zig-db>
   ```

   (From a KVLite source checkout, use
   `go run -tags kvlite_migration_tool ./zig-proto/tools/migrate_validated ...`.)

2. The release tree ships the copier source. Build it against the installed
   C ABI header and run it directly for shape-checked migration:

   ```bash
   cc -O2 -Wall -Wextra -o migrate_raw migration/migrate_raw.c -I<prefix>/include -ldl
   ./migrate_raw <go-libkvlite> <zig-libkvlite> <source-db> <new-zig-db>
   ```

3. Verify before switching clients: open the destination with the Zig host
   and spot-check records; the tool itself already compares every key/value
   pair against the source snapshot.

## Rollback and failure behavior

- The source database is never written (opening LMDB may touch reader-lock
  metadata only). Rollback is: keep using the source directory.
- The destination is staged in a temporary directory beside its target and
  published only after verification. If staging cleanup fails, its path is
  printed for manual inspection.
- Every failure mode tested by `zig-proto/tools/test_migrate_raw.py` refuses
  to publish: existing destination, wrong host library, unknown or malformed
  records, and mixed logical types (with the Go preflight).

## Windows

Not supported yet by the migration tool (POSIX rename primitives) or by the
Zig candidate's migration path. The shipped Go host continues to serve
Windows; keep Windows databases on the Go host until a Windows migration
path is shipped.
