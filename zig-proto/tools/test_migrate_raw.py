#!/usr/bin/env python3
"""End-to-end offline Go -> isolated Zig raw-record migration smoke test."""
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def library(path):
    lib = ctypes.CDLL(str(path))
    lib.kvlite_open_with_driver.argtypes = [
        ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_ulonglong),
        ctypes.POINTER(ctypes.c_void_p),
    ]
    lib.kvlite_close.argtypes = [ctypes.c_ulonglong, ctypes.POINTER(ctypes.c_void_p)]
    for name in ("kvlite_put", "kvlite_raw_put"):
        fn = getattr(lib, name)
        fn.argtypes = [ctypes.c_ulonglong, ctypes.c_void_p, ctypes.c_size_t,
                       ctypes.c_void_p, ctypes.c_size_t]
        if name == "kvlite_put":
            fn.argtypes += [ctypes.c_longlong]
        fn.argtypes += [ctypes.POINTER(ctypes.c_void_p)]
    for name in ("kvlite_get", "kvlite_raw_get"):
        getattr(lib, name).argtypes = [
            ctypes.c_ulonglong, ctypes.c_void_p, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_size_t),
            ctypes.POINTER(ctypes.c_void_p),
        ]
    lib.kvlite_free.argtypes = [ctypes.c_void_p]
    return lib


def check(lib, status, error):
    if status != 0:
        text = ctypes.string_at(error.value).decode() if error.value else "no error text"
        if error.value:
            lib.kvlite_free(error)
        raise RuntimeError(f"status={status}: {text}")
    if error.value:
        lib.kvlite_free(error)


def open_db(lib, path):
    handle = ctypes.c_ulonglong()
    error = ctypes.c_void_p()
    check(lib, lib.kvlite_open_with_driver(os.fsencode(path), b"lmdb",
                                            ctypes.byref(handle), ctypes.byref(error)), error)
    return handle.value


def put(lib, handle, name, key, value):
    error = ctypes.c_void_p()
    keybuf = ctypes.create_string_buffer(key)
    valbuf = ctypes.create_string_buffer(value)
    args = [handle, keybuf, len(key), valbuf, len(value)]
    if name == "kvlite_put":
        args.append(0)
    check(lib, getattr(lib, name)(*args, ctypes.byref(error)), error)


def get(lib, handle, name, key):
    value = ctypes.c_void_p()
    length = ctypes.c_size_t()
    error = ctypes.c_void_p()
    keybuf = ctypes.create_string_buffer(key)
    check(lib, getattr(lib, name)(handle, keybuf, len(key), ctypes.byref(value),
                                  ctypes.byref(length), ctypes.byref(error)), error)
    result = ctypes.string_at(value, length.value)
    lib.kvlite_free(value)
    return result


def close(lib, handle):
    error = ctypes.c_void_p()
    check(lib, lib.kvlite_close(handle, ctypes.byref(error)), error)


def rejects_open(lib, path):
    handle = ctypes.c_ulonglong()
    error = ctypes.c_void_p()
    status = lib.kvlite_open_with_driver(os.fsencode(path), b"lmdb",
                                         ctypes.byref(handle), ctypes.byref(error))
    if error.value:
        lib.kvlite_free(error)
    if status == 0:
        close(lib, handle.value)
        return False
    return True


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: test_migrate_raw.py <migrate_raw> <go-bundle> <zig-library>")
    tool, go_path, zig_path = map(lambda p: Path(p).resolve(), sys.argv[1:])
    go, zig = library(go_path), library(zig_path)
    with tempfile.TemporaryDirectory(prefix="kvlite-migrate-test-",
                                     dir=os.environ.get("TMPDIR")) as tmp:
        source = Path(tmp) / "go-db"
        dest = Path(tmp) / "zig-db"
        source_handle = open_db(go, source)
        logical_key, logical_value = b"logical\x00key", b"value\x00binary"
        raw_key = b"\x01opaque\x00record"
        raw_value = b"KVL1" + b"\x00" * 8 + b"\x00\x05bytes" + bytes(range(256)) * 16
        put(go, source_handle, "kvlite_put", logical_key, logical_value)
        put(go, source_handle, "kvlite_raw_put", raw_key, raw_value)
        for index in range(257):  # cross two 128-mutation flush boundaries
            put(go, source_handle, "kvlite_raw_put",
                b"\x01batch" + index.to_bytes(2, "big"),
                b"KVL1" + b"\x00" * 8 + b"\x00\x05bytes" + index.to_bytes(2, "big"))
        close(go, source_handle)
        command = [str(tool), str(go_path), str(zig_path), str(source), str(dest)]
        subprocess.run(command, check=True)
        assert (dest / "KVLITE-ZIG-PROTO-MANIFEST.json").is_file()
        assert (source / "KVLITE-MANIFEST.json").is_file()
        assert rejects_open(go, dest) and rejects_open(zig, source)
        dst = open_db(zig, dest)
        assert get(zig, dst, "kvlite_get", logical_key) == logical_value
        assert get(zig, dst, "kvlite_raw_get", raw_key) == raw_value
        assert get(zig, dst, "kvlite_raw_get", b"\x01batch" + (256).to_bytes(2, "big")) == (
            b"KVL1" + b"\x00" * 8 + b"\x00\x05bytes" + (256).to_bytes(2, "big"))
        close(zig, dst)
        src = open_db(go, source)
        assert get(go, src, "kvlite_get", logical_key) == logical_value
        close(go, src)
        refused = subprocess.run(command, capture_output=True, text=True)
        assert refused.returncode != 0 and "destination must not exist" in refused.stderr
        assert get(zig, open_handle := open_db(zig, dest), "kvlite_get", logical_key) == logical_value
        close(zig, open_handle)

        empty_source = Path(tmp) / "empty-go"
        close(go, open_db(go, empty_source))
        empty_dest = Path(tmp) / "empty-zig"
        subprocess.run([str(tool), str(go_path), str(zig_path),
                        str(empty_source), str(empty_dest)], check=True)
        close(zig, open_db(zig, empty_dest))

        unmanifested = Path(tmp) / "unmanifested"
        unmanifested.mkdir()
        invalid_dest = Path(tmp) / "never-publish"
        invalid = subprocess.run([str(tool), str(go_path), str(zig_path),
                                  str(unmanifested), str(invalid_dest)],
                                 capture_output=True, text=True)
        assert invalid.returncode != 0 and not invalid_dest.exists()
        wrong_host = Path(tmp) / "wrong-host"
        invalid = subprocess.run([str(tool), str(go_path), str(go_path),
                                  str(source), str(wrong_host)],
                                 capture_output=True, text=True)
        assert invalid.returncode != 0 and not wrong_host.exists()

        malformed = [
            (b"\xffunsupported", b"opaque"),
            (b"\x01broken-envelope", b"not KVL1"),
            (b"\x04broken-list", b"\x00\x00\x00\x01\xff\xff\xff\xff"),
            (b"\x05broken-expiry", b"\x00" * 8),
        ]
        for index, (key, value) in enumerate(malformed):
            bad_source = Path(tmp) / f"bad-go-{index}"
            bad_dest = Path(tmp) / f"bad-zig-{index}"
            bad_handle = open_db(go, bad_source)
            if index == 0:
                for n in range(130):  # invalid record sorts after a full batch
                    put(go, bad_handle, "kvlite_raw_put",
                        b"\x01valid-" + n.to_bytes(2, "big"),
                        b"KVL1" + b"\x00" * 8 + b"\x00\x05bytes" + b"v")
            put(go, bad_handle, "kvlite_raw_put", key, value)
            close(go, bad_handle)
            rejected = subprocess.run([str(tool), str(go_path), str(zig_path),
                                       str(bad_source), str(bad_dest)],
                                      capture_output=True, text=True)
            assert rejected.returncode != 0 and "malformed source record" in rejected.stderr, rejected.stderr
            assert not bad_dest.exists()
            bad_handle = open_db(go, bad_source)
            assert get(go, bad_handle, "kvlite_raw_get", key) == value
            close(go, bad_handle)
        assert not list(Path(tmp).glob(".kvlite-zig-migrate-*"))
        print("migration_smoke,logical_binary=PASS,raw_4KiB=PASS,batches=PASS,empty=PASS,isolation=PASS,"
              "source_unchanged=PASS,refuse_overwrite=PASS,refuse_unmanifested=PASS,"
              "refuse_wrong_host=PASS,preflight_malformed=PASS,staging_cleanup=PASS")


if __name__ == "__main__":
    main()
