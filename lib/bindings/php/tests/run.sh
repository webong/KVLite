#!/usr/bin/env bash
set -euo pipefail

# With KVLITE_PHP_TEST_LIBRARY set, run against that real host library (gate
# G1); the driver it registers is selected with KVLITE_PHP_TEST_DRIVER
# (default leveldb for the C mock). The legacy-ABI scenario needs a library
# that lacks kvlite_open_with_driver, so it only runs against the mock.
package_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
fixture="$package_dir/../test-fixtures/mock_kvlite.c"
temporary_dir="$(mktemp -d "${TMPDIR:-/tmp}/kvlite-php-test.XXXXXX")"
trap 'rm -rf "$temporary_dir"' EXIT

if [[ -n "${KVLITE_PHP_TEST_LIBRARY:-}" ]]; then
  library="${KVLITE_PHP_TEST_LIBRARY}"
  php -d ffi.enable=1 "$package_dir/tests/run.php" "$library"
  exit 0
fi

case "$(uname -s)" in
  Darwin)
    library="$temporary_dir/libkvlite.dylib"
    cc -dynamiclib -fPIC "$fixture" -o "$library"
    legacy_library="$temporary_dir/libkvlite-legacy.dylib"
    cc -dynamiclib -fPIC -DKVLITE_MOCK_LEGACY_ABI "$fixture" -o "$legacy_library"
    ;;
  Linux)
    library="$temporary_dir/libkvlite.so"
    cc -shared -fPIC "$fixture" -o "$library"
    legacy_library="$temporary_dir/libkvlite-legacy.so"
    cc -shared -fPIC -DKVLITE_MOCK_LEGACY_ABI "$fixture" -o "$legacy_library"
    ;;
  *)
    echo "PHP FFI mock-library test is supported on macOS and Linux only" >&2
    exit 0
    ;;
esac

php -d ffi.enable=1 "$package_dir/tests/run.php" "$library"
php -d ffi.enable=1 "$package_dir/tests/legacy_default.php" "$legacy_library"
