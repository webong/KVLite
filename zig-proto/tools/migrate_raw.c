/*
 * Offline Go-LMDB -> Zig-LMDB raw-record migration. No source record writes
 * are issued (opening LMDB may update reader-lock metadata).
 * Run only while no other process writes to either database. Zig's logical
 * collection API is not implemented: preserving records is NOT feature parity.
 *
 * cc -O2 -Wall -Wextra -o migrate_raw migrate_raw.c -ldl
 * migrate_raw <Go LMDB bundle> <Zig library> <source DB> <new destination DB>
 */
#define _GNU_SOURCE
#include "../../capi/kvlite.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/stdio.h>
#elif defined(__linux__)
#include <linux/fs.h>
#endif

typedef int (*open_fn)(const char *, const char *, unsigned long long *, char **);
typedef int (*close_fn)(unsigned long long, char **);
typedef int (*scan_open_fn)(unsigned long long, const void *, size_t, unsigned long long *, char **);
typedef int (*scan_next_fn)(unsigned long long, void **, size_t *, void **, size_t *, char **);
typedef int (*scan_close_fn)(unsigned long long, char **);
typedef int (*apply_fn)(unsigned long long, const kvlite_mutation *, size_t, char **);
typedef void (*free_fn)(void *);

typedef struct {
    void *lib;
    open_fn open;
    close_fn close;
    scan_open_fn scan_open;
    scan_next_fn scan_next;
    scan_close_fn scan_close;
    apply_fn apply;
    free_fn release;
    unsigned long long db;
} host;

static int load(host *h, const char *path) {
    h->lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h->lib) { fprintf(stderr, "load %s: %s\n", path, dlerror()); return -1; }
#define LOAD(field, type, symbol) h->field = (type)dlsym(h->lib, symbol); if (!h->field) { \
    fprintf(stderr, "missing %s in %s\n", symbol, path); return -1; }
    LOAD(open, open_fn, "kvlite_open_with_driver");
    LOAD(close, close_fn, "kvlite_close");
    LOAD(scan_open, scan_open_fn, "kvlite_raw_scan_open");
    LOAD(scan_next, scan_next_fn, "kvlite_raw_scan_next");
    LOAD(scan_close, scan_close_fn, "kvlite_raw_scan_close");
    LOAD(apply, apply_fn, "kvlite_raw_apply");
    LOAD(release, free_fn, "kvlite_free");
    return 0;
}

static int status(host *h, int rc, char **error, const char *operation) {
    if (rc == KVLITE_OK) return 0;
    fprintf(stderr, "%s: status %d: %s\n", operation, rc, *error ? *error : "no detail");
    if (*error) { h->release(*error); *error = NULL; }
    return -1;
}

static int next(host *h, unsigned long long cursor, void **key, size_t *key_len,
                void **value, size_t *value_len) {
    char *error = NULL;
    int rc = h->scan_next(cursor, key, key_len, value, value_len, &error);
    if (rc == KVLITE_NOT_FOUND && error == NULL) return 0;
    if (rc != KVLITE_OK) { status(h, rc, &error, "scan next"); return -1; }
    if (error) h->release(error);
    return 1;
}

static unsigned int be32(const unsigned char *p) {
    return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) |
           ((unsigned int)p[2] << 8) | p[3];
}

static int valid_envelope(const unsigned char *value, size_t length) {
    if (length < 14 || memcmp(value, "KVL1", 4) != 0) return 0;
    size_t codec_length = ((size_t)value[12] << 8) | value[13];
    return codec_length > 0 && codec_length <= length - 14;
}

/* Reject storage kinds and corrupt encodings that the Go logical exporter
 * cannot understand. This does not validate user codecs or semantic type
 * collisions: the Go logical archive remains the authority for those.
 */
static int valid_record(const void *key_ptr, size_t key_length,
                        const void *value_ptr, size_t value_length) {
    if (!key_ptr || key_length < 1 || (!value_ptr && value_length)) return 0;
    const unsigned char *key = key_ptr, *value = value_ptr;
    if (key[0] == 1) return valid_envelope(value, value_length);
    if (key[0] == 2 || key[0] == 3) {
        if (key_length < 5 || (size_t)be32(key + 1) > key_length - 5) return 0;
        return key[0] == 2 ? valid_envelope(value, value_length) :
               value_length == 1 && value[0] == 1;
    }
    if (key[0] == 4) {
        if (value_length < 4) return 0;
        size_t count = be32(value), offset = 4;
        if (count > (value_length - 4) / 4) return 0;
        for (size_t i = 0; i < count; ++i) {
            if (offset > value_length || value_length - offset < 4) return 0;
            size_t item_length = be32(value + offset);
            offset += 4;
            if (item_length > value_length - offset ||
                !valid_envelope(value + offset, item_length)) return 0;
            offset += item_length;
        }
        return offset == value_length;
    }
    if (key[0] == 5) {
        if (value_length != 8) return 0;
        /* Go's archive requires a strictly positive signed expiry. */
        if (value[0] & 0x80) return 0;
        for (size_t i = 0; i < 8; ++i) if (value[i]) return 1;
        return 0;
    }
    return 0;
}

static int preflight(host *source, size_t *total) {
    unsigned long long cursor = 0;
    char *error = NULL;
    if (status(source, source->scan_open(source->db, NULL, 0, &cursor, &error),
               &error, "preflight scan open") != 0) return -1;
    int ok = 0;
    for (;;) {
        void *key = NULL, *value = NULL;
        size_t key_len = 0, value_len = 0;
        int rc = next(source, cursor, &key, &key_len, &value, &value_len);
        if (rc <= 0) { if (rc < 0) ok = -1; break; }
        if (!valid_record(key, key_len, value, value_len)) {
            fprintf(stderr, "unsupported or malformed source record at index %zu\n", *total);
            ok = -1;
        }
        source->release(key);
        source->release(value);
        if (ok != 0) break;
        ++*total;
    }
    if (status(source, source->scan_close(cursor, &error), &error, "preflight scan close") != 0) ok = -1;
    return ok;
}

static void release_batch(host *source, kvlite_mutation *batch, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        source->release((void *)batch[i].key);
        source->release((void *)batch[i].value);
    }
}

static int flush(host *source, host *destination, kvlite_mutation *batch, size_t *count) {
    if (*count == 0) return 0;
    char *error = NULL;
    int rc = destination->apply(destination->db, batch, *count, &error);
    if (status(destination, rc, &error, "destination raw apply") != 0) return -1;
    release_batch(source, batch, *count);
    *count = 0;
    return 0;
}

static int migrate(host *source, host *destination, size_t *total) {
    unsigned long long cursor = 0;
    char *error = NULL;
    if (status(source, source->scan_open(source->db, NULL, 0, &cursor, &error),
               &error, "source scan open") != 0) return -1;
    kvlite_mutation batch[128] = {0};
    size_t count = 0;
    int ok = 0;
    for (;;) {
        void *key = NULL, *value = NULL;
        size_t key_len = 0, value_len = 0;
        int rc = next(source, cursor, &key, &key_len, &value, &value_len);
        if (rc <= 0) { if (rc < 0) ok = -1; break; }
        if (key_len == 0) { fprintf(stderr, "invalid empty source storage key\n"); ok = -1; break; }
        batch[count++] = (kvlite_mutation){key, key_len, value, value_len, 0};
        ++*total;
        if (count == 128 && flush(source, destination, batch, &count) != 0) { ok = -1; break; }
    }
    if (ok == 0 && flush(source, destination, batch, &count) != 0) ok = -1;
    release_batch(source, batch, count);
    if (status(source, source->scan_close(cursor, &error), &error, "source scan close") != 0) ok = -1;
    return ok;
}

static int verify(host *source, host *destination, size_t expected) {
    unsigned long long src_cursor = 0, dst_cursor = 0;
    char *error = NULL;
    if (status(source, source->scan_open(source->db, NULL, 0, &src_cursor, &error),
               &error, "verify source open") != 0) return -1;
    if (status(destination, destination->scan_open(destination->db, NULL, 0, &dst_cursor, &error),
               &error, "verify destination open") != 0) {
        source->scan_close(src_cursor, &error);
        return -1;
    }
    size_t seen = 0;
    int ok = 0;
    for (;;) {
        void *sk = NULL, *sv = NULL, *dk = NULL, *dv = NULL;
        size_t skn = 0, svn = 0, dkn = 0, dvn = 0;
        int a = next(source, src_cursor, &sk, &skn, &sv, &svn);
        int b = next(destination, dst_cursor, &dk, &dkn, &dv, &dvn);
        if (a < 0 || b < 0 || a != b || (a == 1 &&
            (skn != dkn || svn != dvn || memcmp(sk, dk, skn) || memcmp(sv, dv, svn)))) {
            fprintf(stderr, "raw-record verification failed at index %zu\n", seen);
            ok = -1;
        }
        if (a == 1) { source->release(sk); source->release(sv); }
        if (b == 1) { destination->release(dk); destination->release(dv); }
        if (ok != 0 || a == 0) break;
        ++seen;
    }
    if (seen != expected) ok = -1;
    if (status(source, source->scan_close(src_cursor, &error), &error, "verify source close") != 0) ok = -1;
    if (status(destination, destination->scan_close(dst_cursor, &error), &error, "verify destination close") != 0) ok = -1;
    return ok;
}

static void remove_staging(const char *dir) {
    const char *names[] = {"data.mdb", "lock.mdb", "KVLITE-ZIG-PROTO-MANIFEST.json", "KVLITE-MANIFEST.json"};
    char path[PATH_MAX];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    if (rmdir(dir) != 0)
        fprintf(stderr, "partial staging directory remains at %s; remove it manually\n", dir);
}

static int publish_exclusive(const char *staging, const char *target) {
#if defined(__APPLE__)
    return renameatx_np(AT_FDCWD, staging, AT_FDCWD, target, RENAME_EXCL);
#elif defined(__linux__)
    return renameat2(AT_FDCWD, staging, AT_FDCWD, target, RENAME_NOREPLACE);
#else
    (void)staging; (void)target;
    errno = ENOTSUP;
    return -1;
#endif
}

int main(int argc, char **argv) {
    if (argc != 5) {
        fprintf(stderr, "usage: migrate_raw <Go LMDB bundle> <Zig library> <source DB> <new destination DB>\n");
        return 2;
    }
    char source_path[PATH_MAX], parent_path[PATH_MAX], staging[PATH_MAX], destination[PATH_MAX], name_copy[PATH_MAX];
    if (!realpath(argv[3], source_path) || strlen(argv[4]) >= sizeof(destination)) {
        perror("source path or destination length"); return 2;
    }
    strcpy(destination, argv[4]);
    char *slash = strrchr(destination, '/');
    const char *name = slash ? slash + 1 : destination;
    if (!*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 2;
    strcpy(name_copy, name);
    if (slash) { *slash = '\0'; if (!*destination) strcpy(destination, "/"); }
    else strcpy(destination, ".");
    if (!realpath(destination, parent_path)) { perror("destination parent"); return 2; }
    if (strncmp(parent_path, source_path, strlen(source_path)) == 0 &&
        (parent_path[strlen(source_path)] == '/' || parent_path[strlen(source_path)] == '\0')) {
        fprintf(stderr, "destination must not be inside the source database\n"); return 2;
    }
    char target[PATH_MAX];
    if (snprintf(target, sizeof(target), "%s/%s", parent_path, name_copy) >= (int)sizeof(target) ||
        snprintf(staging, sizeof(staging), "%s/.kvlite-zig-migrate-XXXXXX", parent_path) >= (int)sizeof(staging)) return 2;
    struct stat st;
    char source_manifest[PATH_MAX];
    if (snprintf(source_manifest, sizeof(source_manifest), "%s/KVLITE-MANIFEST.json", source_path) >= (int)sizeof(source_manifest) ||
        stat(source_manifest, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "source is not an existing Go-host KVLite database\n"); return 2;
    }
    if (lstat(target, &st) == 0 || errno != ENOENT) {
        fprintf(stderr, "destination must not exist: %s\n", target); return 2;
    }
    host src = {0}, dst = {0};
    int ok = -1;
    char *error = NULL;
    size_t total = 0, copied = 0;
    int staged = 0;
    if (load(&src, argv[1]) != 0 || load(&dst, argv[2]) != 0) goto done;
    if (status(&src, src.open(source_path, "lmdb", &src.db, &error), &error, "source open") != 0) goto done;
    if (preflight(&src, &total) != 0) goto done;
    if (!mkdtemp(staging)) { perror("staging directory"); goto done; }
    staged = 1;
    if (status(&dst, dst.open(staging, "lmdb", &dst.db, &error), &error, "destination open") != 0) goto done;
    char zig_manifest[PATH_MAX];
    if (snprintf(zig_manifest, sizeof(zig_manifest), "%s/KVLITE-ZIG-PROTO-MANIFEST.json", staging) >=
        (int)sizeof(zig_manifest) || stat(zig_manifest, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "destination library did not create a Zig prototype manifest\n");
        goto done;
    }
    if (migrate(&src, &dst, &copied) != 0 || copied != total ||
        verify(&src, &dst, total) != 0) goto done;
    ok = 0;
done:
    if (dst.db && status(&dst, dst.close(dst.db, &error), &error, "destination close") != 0) ok = -1;
    if (src.db && status(&src, src.close(src.db, &error), &error, "source close") != 0) ok = -1;
    if (ok == 0 && publish_exclusive(staging, target) == 0) {
        printf("migration,records=%zu,verified=%zu,result=PASS,destination=%s\n", total, total, target);
        return 0;
    }
    if (ok == 0) perror("publish destination (must remain absent)");
    if (staged) remove_staging(staging);
    return 1;
}
