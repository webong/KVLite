.PHONY: test test-race test-rocksdb test-rocksdb-docker test-rocksdb-compat test-berkeleydb test-bindings-docker test-bindings-leveldb test-standalone-modules test-bundle-runtime test-install-online test-install-components test-packaging test-publishing stamp-packaging vet build-cli build-c-shared release release-cli release-c-shared release-berkeleydb release-http release-redis release-runtime dist-tarballs install

RELEASE_VERSION ?= dev
RELEASE_TARGET ?= $(shell go env GOHOSTOS)-$(shell go env GOHOSTARCH)
ROCKSDB_VERSION ?= v10.8.3
# These default to any cgo flags already supplied by the application owner.
# The Berkeley DB target below only consumes them for DRIVER=berkeleydb.
BERKELEYDB_CFLAGS ?= $(CGO_CFLAGS)
BERKELEYDB_LDFLAGS ?= $(CGO_LDFLAGS)
DRIVER ?= rocksdb

ifeq ($(DRIVER),berkeleydb)
DRIVER_CGO_ENV = CGO_CFLAGS="$(BERKELEYDB_CFLAGS)" CGO_LDFLAGS="$(BERKELEYDB_LDFLAGS)"
else
DRIVER_CGO_ENV =
endif

test:
	go test . ./src/... ./capi ./cmd/kvlite ./extensions/badgerdb/... ./extensions/berkeleydb/... ./extensions/boltdb/... ./extensions/leveldb/... ./extensions/lmdb/... ./extensions/rocksdb/... ./extensions/http/... ./extensions/redis/...

test-race:
	go test -race . ./src/... ./capi ./cmd/kvlite ./extensions/badgerdb/... ./extensions/berkeleydb/... ./extensions/boltdb/... ./extensions/leveldb/... ./extensions/lmdb/... ./extensions/rocksdb/... ./extensions/http/... ./extensions/redis/...

test-rocksdb:
	go test -tags rocksdb . ./src/... ./capi ./cmd/kvlite ./extensions/rocksdb/... ./extensions/http/... ./extensions/redis/... ./examples/basic

# Berkeley DB is intentionally not part of the default or release suites.
# Supply headers and a library from a Berkeley DB distribution you are licensed
# to use, for example CGO_CFLAGS=-I... CGO_LDFLAGS=-L.../lib -ldb.
test-berkeleydb:
	CGO_CFLAGS="$(BERKELEYDB_CFLAGS)" CGO_LDFLAGS="$(BERKELEYDB_LDFLAGS)" go test -tags berkeleydb . ./src/... ./capi ./cmd/kvlite ./extensions/berkeleydb/...

test-rocksdb-docker:
	ROCKSDB_VERSION="$(ROCKSDB_VERSION)" bash ./scripts/test-rocksdb-docker.sh

# Exercise KVLite's portable native adapter at both ends of the supported
# RocksDB 10.x range. The source builds are cached separately by Docker.
test-rocksdb-compat:
	ROCKSDB_VERSION=v10.8.3 bash ./scripts/test-rocksdb-docker.sh
	ROCKSDB_VERSION=v10.10.1 bash ./scripts/test-rocksdb-docker.sh

# Build a real c-shared library in the RocksDB container and load it through
# the Python ctypes package. This complements the dependency-free ABI mocks.
test-bindings-docker:
	bash ./scripts/test-bindings-docker.sh

# Build a pure-Go LevelDB c-shared library and exercise the real Python ctypes
# driver-selection path without requiring RocksDB headers or Docker.
test-bindings-leveldb:
	bash ./scripts/test-bindings-leveldb.sh

vet:
	go vet . ./src/... ./capi ./cmd/kvlite ./extensions/badgerdb/... ./extensions/berkeleydb/... ./extensions/boltdb/... ./extensions/leveldb/... ./extensions/lmdb/... ./extensions/rocksdb/... ./extensions/http/... ./extensions/redis/...

build-cli:
	mkdir -p dist
ifeq ($(DRIVER),none)
	go build -o dist/kvlite ./cmd/kvlite
else
	$(DRIVER_CGO_ENV) bash ./scripts/build-driver-artifact.sh "$(DRIVER)" cli dist/kvlite
endif

build-c-shared:
	mkdir -p dist
ifeq ($(DRIVER),none)
	go build -buildmode=c-shared -o dist/libkvlite.so ./capi
else
	$(DRIVER_CGO_ENV) bash ./scripts/build-driver-artifact.sh "$(DRIVER)" c-shared dist/libkvlite.so
endif

# Build distributable artifacts for the current native platform. RocksDB uses
# cgo, so release builds intentionally run on the matching OS and CPU.
release:
	bash ./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --driver "$(DRIVER)"

release-cli:
	bash ./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --driver "$(DRIVER)" --component cli

release-c-shared:
	bash ./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --driver "$(DRIVER)" --component c-shared

release-berkeleydb:
	ALLOW_BERKELEYDB_BUNDLE=1 \
	./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --driver berkeleydb --allow-berkeleydb

# Standalone protocol extension bundles. The executables contain only core
# plus their protocol implementation and open an installed driver C-shared
# module at runtime; they never statically link a storage driver.
release-http:
	bash ./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --extension http

release-redis:
	bash ./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --extension redis

# Standalone extension integration check (default driver: LevelDB): builds a
# driver bundle plus both protocol executables, assembles them under a
# temporary KVLITE_HOME, and proves discovery, verification, sole-owner HTTP
# and Redis operation, shared-owner operation, and the missing-driver error.
# KVLITE_STANDALONE_DRIVER=rocksdb runs the identical flow against RocksDB
# (needs its native toolchain). Needs loopback networking and CGO_ENABLED=1;
# run on a native runner, not in a restricted sandbox.
test-standalone-modules:
	bash ./scripts/test-standalone-modules.sh

# Functional check for native runtime bundling using a synthetic C library:
# proves non-system dependencies are copied, re-pointed, and executable from
# the bundle on the current native target.
test-bundle-runtime:
	bash ./scripts/test-bundle-runtime.sh

# Self-contained driver bundle with native runtime libraries and license
# notices, e.g.:
#   make release-runtime RELEASE_VERSION=v0.1.0 DRIVER=rocksdb \
#     RELEASE_NOTICES="third-party/NOTICE-rocksdb third-party/NOTICE-snappy"
release-runtime:
	bash ./scripts/build-release.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)" --driver "$(DRIVER)" --bundle-runtime $(foreach notice,$(RELEASE_NOTICES),--notice-file "$(notice)")

# Install prebuilt release bundles into an FHS-style prefix. Build first
# (make release ... release-http release-redis), then e.g.:
#   make install INSTALL_PREFIX=/usr/local INSTALL_VERSION=v0.1.0
#   DESTDIR=/tmp/stage make install   # for packagers
INSTALL_PREFIX ?= /usr/local
INSTALL_VERSION ?= $(RELEASE_VERSION)
INSTALL_TARGET ?= $(RELEASE_TARGET)
# Driver bundle whose CLI becomes bin/kvlite when no host is installed.
# Empty means: host owns the link, else the only installed driver, else fail.
INSTALL_LINK_CLI ?=
install:
	bash ./scripts/install.sh --prefix "$(INSTALL_PREFIX)" \
	  $(if $(INSTALL_DESTDIR),--destdir "$(INSTALL_DESTDIR)") \
	  --version "$(INSTALL_VERSION)" --target "$(INSTALL_TARGET)" \
	  $(if $(INSTALL_LINK_CLI),--link-cli "$(INSTALL_LINK_CLI)")

# Pack per-target release tarballs plus checksums for GitHub release assets
# and the online installer, e.g.:
#   make dist-tarballs RELEASE_VERSION=v0.1.0
dist-tarballs:
	bash ./scripts/make-release-tarballs.sh --version "$(RELEASE_VERSION)" --target "$(RELEASE_TARGET)"

# End-to-end online-installer check against a local asset server.
test-install-online:
	bash ./scripts/test-install-online.sh

# ADR 0001 gates G2/G3: the driverless host CLI and the embedded host library
# install as separate components, and the Zig candidate builds the same host
# release layout and serves a real language binding from an installed prefix.
# Needs Zig 0.17.1 on PATH and CGO_ENABLED=1 for the Go host build.
test-install-components:
	bash ./scripts/test-install-components.sh

# Packaging recipes: every Homebrew formula and both Debian files must agree
# on one version, and every bundle the Debian rules build must have a Debian
# package, a formula, and a row in the packaging/README.md table.
test-packaging:
	python3 -m unittest scripts/test_stamp_packaging.py scripts/test_windows_bundling.py

# Registry publication contract: every destination stays opt-in, environment
# gated, OIDC based (no registry secret in the workflow), and downstream of a
# published GitHub Release.
test-publishing:
	python3 -m unittest scripts/test_registry_publication.py

# Point the recipes at a release tag and prepend its Debian changelog entry,
# e.g.: make stamp-packaging RELEASE_VERSION=v0.2.0
stamp-packaging:
	python3 scripts/stamp-packaging.py "$(RELEASE_VERSION)"
