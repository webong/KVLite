#!/usr/bin/env python3
"""Seed Go collections, migrate offline, verify through Go core over Zig raw IO."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_migrate_raw import close, get, library, open_db


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: test_migrate_collections.py <migrate_raw> <go-bundle> <zig-library>")
    tool, go_bundle, zig_lib = [str(Path(path).resolve()) for path in sys.argv[1:]]
    root = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="kvlite-migrate-collections-",
                                     dir=os.environ.get("TMPDIR")) as tmp:
        source = Path(tmp) / "go-db"
        dest = Path(tmp) / "zig-db"
        subprocess.run(["go", "run", "./zig-proto/tools/seed_go_collections", str(source)],
                       cwd=root, check=True)
        subprocess.run([tool, go_bundle, zig_lib, str(source), str(dest)], check=True)
        go = library(go_bundle)
        source_handle = open_db(go, source)
        try:
            assert get(go, source_handle, "kvlite_get", b"user") == b'{"name":"Ada"}'
            assert get(go, source_handle, "kvlite_get", b"opaque") == b"\x09\x08\x07"
        finally:
            close(go, source_handle)
        zig = library(zig_lib)
        handle = open_db(zig, dest)
        try:
            assert get(zig, handle, "kvlite_get", b"user") == b'{"name":"Ada"}'
            assert get(zig, handle, "kvlite_get", b"\xff\x00") == b"\x00\x01\xff"
            assert get(zig, handle, "kvlite_get", b"opaque") == b"\x09\x08\x07"
        finally:
            close(zig, handle)
        env = os.environ.copy()
        env.update(KVLITE_ZIG_LIBRARY=zig_lib, KVLITE_MIGRATED_ZIG_DB=str(dest))
        subprocess.run(["go", "test", "-run", "^TestZigMigrationCollectionsViaGoCore$",
                        "-count=1", "-v", "./src"], cwd=root, env=env, check=True)
        print("migration_collections,types=json,bytes,custom-codec,hash,set,list,"
              "zig_scalar_reads=PASS,result=PASS")


if __name__ == "__main__":
    main()
