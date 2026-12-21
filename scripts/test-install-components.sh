#!/usr/bin/env bash
#
# ADR 0001 graduation gates G2/G3, end to end:
#   - G3: the driverless host CLI and the embedded host library install as
#     separate components (cli, host-lib) and the combined host install keeps
#     working;
#   - G2: the Zig candidate builds into the same release host layout and the
#     installed library serves a real language binding (Python ctypes).
#
# Usage: scripts/test-install-components.sh

set -euo pipefail

fail() {
  printf 'test-install-components: %s\n' "$*" >&2
  exit 1
}

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
target="$(go env GOHOSTOS)-$(go env GOHOSTARCH)"
temporary_dir="$(mktemp -d "${TMPDIR:-/tmp}/kvlite-install-components.XXXXXX")"
trap 'rm -rf "$temporary_dir"' EXIT
go_version="install-components-go"
zig_version="install-components-zig"
cd "$repo_root"

command -v zig >/dev/null 2>&1 || fail "zig is not on PATH (install Zig 0.17.1 and export PATH)"
python3 --version >/dev/null 2>&1 || fail "python3 is required for the binding check"

echo "== Building the Go driverless host (cli + c-shared) =="
bash scripts/build-release.sh --version "$go_version" --driver none \
  --component cli --component c-shared

echo "== Building the Zig host library into the same layout (G2) =="
bash scripts/build-release.sh --version "$zig_version" --driver none \
  --host-impl zig --component c-shared

echo "== Staging the offline migration tool (G4) =="
migration_version="install-components-migration"
bash scripts/build-release.sh --version "$migration_version" --driver none \
  --component migration

host_library="libkvlite.so"
case "$target" in
  darwin-*) host_library="libkvlite.dylib" ;;
  windows-*) host_library="kvlite.dll" ;;
esac
cli_name="kvlite"
[[ "$target" == windows-* ]] && cli_name="kvlite.exe"

check() {
  [[ -e "$1" ]] && return 0
  fail "missing: $1"
}
check_absent() {
  [[ ! -e "$1" ]] && return 0
  fail "unexpectedly present: $1"
}

install_into() {
  local prefix="$1" version="$2"
  shift 2
  bash scripts/install.sh --prefix "$prefix" --version "$version" \
    --target "$target" "$@"
}

echo "== Combined host install (regression) =="
prefix="$temporary_dir/combined"
install_into "$prefix" "$go_version" --component host
check "$prefix/bin/$cli_name"
check "$prefix/lib/kvlite/lib/$host_library"
check "$prefix/include/kvlite.h"

echo "== CLI-only install (G3): owns bin/kvlite, installs no library =="
prefix="$temporary_dir/cli-only"
install_into "$prefix" "$go_version" --component cli
check "$prefix/bin/$cli_name"
check_absent "$prefix/lib/kvlite/lib/$host_library"

echo "== Host-library-only install (G3): no CLI =="
prefix="$temporary_dir/hostlib-only"
install_into "$prefix" "$go_version" --component host-lib
check "$prefix/lib/kvlite/lib/$host_library"
check "$prefix/include/kvlite.h"
check_absent "$prefix/bin/$cli_name"

echo "== Zig host-library-only install (G2 + G3) =="
prefix="$temporary_dir/zig-hostlib"
install_into "$prefix" "$zig_version" --component host-lib
check "$prefix/lib/kvlite/lib/$host_library"
check "$prefix/include/kvlite.h"
check_absent "$prefix/bin/$cli_name"

echo "== Zig host bundle refuses a combined host install (no CLI exists) =="
if install_into "$temporary_dir/zig-refused" "$zig_version" --component host 2>"$temporary_dir/refused.err"; then
  fail "expected the combined host install to fail on a Zig library-only bundle"
fi
grep -q "host bundle has no executable" "$temporary_dir/refused.err" \
  || fail "unexpected refusal message: $(cat "$temporary_dir/refused.err")"

echo "== Installed Zig library serves the Python ctypes binding =="
KVLITE_TEST_LIBRARY="$prefix/lib/kvlite/lib/$host_library" \
  KVLITE_TEST_DRIVER=lmdb \
  bash lib/bindings/python/tests/run.sh

echo "== Shipped migration source builds against the installed header (G4) =="
migration_dir="$repo_root/dist/$migration_version/$target/host/migration"
check "$migration_dir/migrate_raw.c"
check "$migration_dir/MIGRATION.md"
grep -q '#include "kvlite.h"' "$migration_dir/migrate_raw.c" \
  || fail "migrate_raw.c was not patched to include the installed header"
cc -O2 -Wall -Wextra -o "$temporary_dir/migrate_raw" \
  "$migration_dir/migrate_raw.c" -I"$prefix/include" -ldl \
  || fail "shipped migrate_raw.c did not compile against the installed header"
migration_usage="$("$temporary_dir/migrate_raw" 2>&1 || true)"
echo "$migration_usage" | grep -q "usage: migrate_raw" \
  || fail "shipped migrate_raw binary did not run"

echo "test-install-components: PASS"
