#!/usr/bin/env bash
set -euo pipefail

# With KVLITE_TEST_LIBRARY set, run against that real host library (gate G1);
# the driver it registers is selected with KVLITE_TEST_DRIVER (default leveldb
# for the C mock). Without it, build the dependency-free C mock as before.
package_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
fixture="$package_dir/../test-fixtures/mock_kvlite.c"
temporary_dir="$(mktemp -d "${TMPDIR:-/tmp}/kvlite-python-test.XXXXXX")"
trap 'rm -rf "$temporary_dir"' EXIT

if [[ -n "${KVLITE_TEST_LIBRARY:-}" ]]; then
  library="${KVLITE_TEST_LIBRARY}"
else
  case "$(uname -s)" in
    Darwin)
      library="$temporary_dir/libkvlite.dylib"
      cc -dynamiclib -fPIC "$fixture" -o "$library"
      ;;
    Linux)
      library="$temporary_dir/libkvlite.so"
      cc -shared -fPIC "$fixture" -o "$library"
      ;;
    *)
      echo "Python ctypes mock-library test is supported on macOS and Linux only" >&2
      exit 0
      ;;
  esac
fi

PYTHONPATH="$package_dir/src" KVLITE_TEST_LIBRARY="$library" \
  KVLITE_TEST_DRIVER="${KVLITE_TEST_DRIVER:-leveldb}" \
  python3 -m unittest discover -s "$package_dir/tests" -p 'test_*.py'
