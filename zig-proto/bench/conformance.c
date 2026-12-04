/* ABI smoke/conformance checks against an isolated database.
 * cc -O2 -Wall -Wextra -pthread -o bin/conformance bench/conformance.c -ldl
 * bin/conformance zig-out/lib/libkvlite.dylib
 */
#include "../../capi/kvlite.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#define RTLD_NOW 0
#define RTLD_LOCAL 0
#define dlopen(path, flags) ((void *)LoadLibraryA(path))
#define dlsym(handle, name) ((void *)GetProcAddress((HMODULE)(handle), (name)))
#define dlclose(handle) FreeLibrary((HMODULE)(handle))
#define unlink _unlink
#define rmdir _rmdir
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

typedef struct {
    const void *key;
    size_t key_length;
    void *value;
    size_t value_length;
    int status;
} multi_result;
typedef int (*multi_get_fn)(unsigned long long, multi_result *, size_t, char **);
typedef int (*open_fn)(const char *, const char *, unsigned long long *, char **);
typedef int (*close_fn)(unsigned long long, char **);
typedef int (*put_fn)(unsigned long long, const void *, size_t, const void *, size_t, char **);
typedef int (*get_fn)(unsigned long long, const void *, size_t, void **, size_t *, char **);
typedef int (*apply_fn)(unsigned long long, const kvlite_mutation *, size_t, char **);
typedef int (*scan_open_fn)(unsigned long long, const void *, size_t, unsigned long long *, char **);
typedef int (*scan_next_fn)(unsigned long long, void **, size_t *, void **, size_t *, char **);
typedef int (*scan_close_fn)(unsigned long long, char **);
typedef void (*free_fn)(void *);

#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL line %d: %s (error: %s)\n", __LINE__, #expr, error ? error : "none"); \
    if (error && release) { release(error); } \
    return 1; \
} checks++; } while (0)
#define LOAD(name, type) type name = (type)dlsym(lib, "kvlite_" #name); REQUIRE(name != NULL)

typedef struct {
    get_fn get;
    free_fn release;
    unsigned long long db;
    atomic_int *go;
    int failed;
} race_job;

static void *race_get(void *arg) {
    race_job *job = arg;
    while (!atomic_load(job->go)) { /* start together */ }
    for (int i = 0; i < 1000; ++i) {
        void *value = NULL;
        size_t len = 0;
        char *error = NULL;
        int rc = job->get(job->db, "race", 4, &value, &len, &error);
        if (rc != KVLITE_OK && rc != KVLITE_INVALID_ARGUMENT) job->failed = 1;
        if (rc == KVLITE_OK && (len != 1 || *(char *)value != 'v')) job->failed = 1;
        if (value) job->release(value);
        if (error) job->release(error);
    }
    return NULL;
}

static int make_temp_dir(char *path, size_t capacity) {
#ifdef _WIN32
    char root[MAX_PATH], file[MAX_PATH];
    DWORD length = GetTempPathA(sizeof(root), root);
    if (length == 0 || length >= sizeof(root) ||
        GetTempFileNameA(root, "kvl", 0, file) == 0) return -1;
    if (!DeleteFileA(file) || !CreateDirectoryA(file, NULL) ||
        strlen(file) >= capacity) return -1;
    strcpy(path, file);
    return 0;
#else
    const char *template = "/tmp/kvlite-conformance-XXXXXX";
    if (strlen(template) >= capacity) return -1;
    strcpy(path, template);
    return mkdtemp(path) ? 0 : -1;
#endif
}

static int remove_temp_dir(const char *path) {
    const char *files[] = {"data.mdb", "lock.mdb", "KVLITE-ZIG-PROTO-MANIFEST.json"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        char name[1024];
        if (snprintf(name, sizeof(name), "%s/%s", path, files[i]) >= (int)sizeof(name))
            return -1;
        if (unlink(name) != 0) return -1;
    }
    return rmdir(path);
}

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: conformance <library>\n"); return 2; }
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
#ifdef _WIN32
        fprintf(stderr, "LoadLibrary failed: %lu\n", (unsigned long)GetLastError());
#else
        fprintf(stderr, "dlopen: %s\n", dlerror());
#endif
        return 2;
    }
    char *error = NULL;
    int checks = 0;
    free_fn release = NULL;
    LOAD(free, free_fn);
    release = free;
    LOAD(open_with_driver, open_fn);
    LOAD(close, close_fn);
    LOAD(raw_put, put_fn);
    LOAD(raw_get, get_fn);
    LOAD(get, get_fn);
    LOAD(raw_apply, apply_fn);
    LOAD(raw_multi_get, multi_get_fn);
    LOAD(raw_scan_open, scan_open_fn);
    LOAD(raw_scan_next, scan_next_fn);
    LOAD(raw_scan_close, scan_close_fn);

    char path[512];
    REQUIRE(make_temp_dir(path, sizeof(path)) == 0);
    unsigned long long db = 0;
    REQUIRE(open_with_driver(path, "lmdb", &db, &error) == KVLITE_OK);
    unsigned long long empty_cursor = 0;
    REQUIRE(raw_scan_open(db, NULL, 0, &empty_cursor, &error) == KVLITE_OK);
    void *empty_key = NULL, *empty_value = NULL;
    size_t empty_key_len = 0, empty_value_len = 0;
    REQUIRE(raw_scan_next(empty_cursor, &empty_key, &empty_key_len,
                          &empty_value, &empty_value_len, &error) == KVLITE_NOT_FOUND);
    REQUIRE(error == NULL);
    REQUIRE(raw_scan_close(empty_cursor, &error) == KVLITE_OK);
    const char key[] = {'a', '\0', 'b'};
    const char value[] = {'x', '\0', 'y'};
    REQUIRE(raw_put(db, key, sizeof(key), value, sizeof(value), &error) == KVLITE_OK);
    void *got = NULL;
    size_t len = 0;
    REQUIRE(raw_get(db, key, sizeof(key), &got, &len, &error) == KVLITE_OK);
    REQUIRE(len == sizeof(value) && memcmp(got, value, len) == 0);
    release(got);

    /* C ABI get returns payload bytes regardless of the envelope codec. */
    static const unsigned char json_envelope[] = {
        'K', 'V', 'L', '1', 0, 0, 0, 0, 0, 0, 0, 0, 0, 4,
        'j', 's', 'o', 'n', '{', '}'
    };
    REQUIRE(raw_put(db, "\1json", 5, json_envelope, sizeof(json_envelope), &error) == KVLITE_OK);
    got = NULL; len = 0;
    REQUIRE(get(db, "json", 4, &got, &len, &error) == KVLITE_OK);
    REQUIRE(len == 2 && memcmp(got, "{}", len) == 0);
    release(got);

    /* More than four results exercises all worker ranges and completion. */
    multi_result results[17] = {0};
    for (size_t i = 0; i < 17; ++i) {
        results[i].key = i % 2 ? "missing" : key;
        results[i].key_length = i % 2 ? 7 : sizeof(key);
    }
    REQUIRE(raw_multi_get(db, results, 17, &error) == KVLITE_OK);
    for (size_t i = 0; i < 17; ++i) {
        REQUIRE(results[i].status == (i % 2 ? KVLITE_NOT_FOUND : KVLITE_OK));
        if (i % 2 == 0) {
            REQUIRE(results[i].value_length == sizeof(value) &&
                    memcmp(results[i].value, value, sizeof(value)) == 0);
            release(results[i].value);
        } else REQUIRE(results[i].value == NULL);
    }
    REQUIRE(raw_multi_get(db, NULL, 0, &error) == KVLITE_OK);
    REQUIRE(raw_multi_get(db, NULL, 1, &error) == KVLITE_INVALID_ARGUMENT);
    REQUIRE(error != NULL);
    release(error); error = NULL;

    /* Missing delete must not abort the rest of an atomic batch. */
    const kvlite_mutation mutations[] = {
        {"missing", 7, NULL, 0, 1},
        {"prefix-one", 10, "one", 3, 0},
        {"prefix-two", 10, "two", 3, 0},
    };
    REQUIRE(raw_apply(db, mutations, 3, &error) == KVLITE_OK);
    const kvlite_mutation invalid_batch[] = {
        {"rollback", 8, "no", 2, 0},
        {NULL, 0, "bad", 3, 0},
    };
    REQUIRE(raw_apply(db, invalid_batch, 2, &error) == KVLITE_INVALID_ARGUMENT);
    REQUIRE(error != NULL);
    release(error); error = NULL;
    got = NULL; len = 0;
    REQUIRE(raw_get(db, "rollback", 8, &got, &len, &error) == KVLITE_NOT_FOUND);
    if (error) { release(error); error = NULL; }
    unsigned long long cursor = 0;
    REQUIRE(raw_scan_open(db, "prefix-", 7, &cursor, &error) == KVLITE_OK);
    REQUIRE(close(db, &error) == KVLITE_INVALID_ARGUMENT);
    REQUIRE(error != NULL);
    release(error); error = NULL;
    for (int i = 0; i < 2; ++i) {
        void *scan_key = NULL, *scan_value = NULL;
        size_t key_len = 0, value_len = 0;
        REQUIRE(raw_scan_next(cursor, &scan_key, &key_len, &scan_value, &value_len, &error) == KVLITE_OK);
        REQUIRE(key_len == 10 && value_len == 3);
        release(scan_key); release(scan_value);
    }
    void *scan_key = NULL, *scan_value = NULL;
    size_t key_len = 0, value_len = 0;
    REQUIRE(raw_scan_next(cursor, &scan_key, &key_len, &scan_value, &value_len, &error) == KVLITE_NOT_FOUND);
    REQUIRE(error == NULL);
    REQUIRE(raw_scan_close(cursor, &error) == KVLITE_OK);
    REQUIRE(raw_scan_close(cursor, &error) == KVLITE_INVALID_ARGUMENT);
    if (error) { release(error); error = NULL; }
    REQUIRE(raw_scan_open(db, "zzz", 3, &cursor, &error) == KVLITE_OK);
    REQUIRE(raw_scan_next(cursor, &scan_key, &key_len, &scan_value, &value_len, &error) == KVLITE_NOT_FOUND);
    REQUIRE(error == NULL);
    REQUIRE(raw_scan_close(cursor, &error) == KVLITE_OK);
    REQUIRE(close(db, &error) == KVLITE_OK);
    REQUIRE(close(db, &error) == KVLITE_INVALID_ARGUMENT);
    if (error) { release(error); error = NULL; }
    REQUIRE(raw_get(db, key, sizeof(key), &got, &len, &error) == KVLITE_INVALID_ARGUMENT);
    if (error) { release(error); error = NULL; }

    /* Closing while readers race must wait for outstanding pinned operations. */
    REQUIRE(open_with_driver(path, "lmdb", &db, &error) == KVLITE_OK);
    REQUIRE(raw_put(db, "race", 4, "v", 1, &error) == KVLITE_OK);
    pthread_t readers[4];
    atomic_int go = 0;
    race_job jobs[4];
    for (int i = 0; i < 4; ++i) {
        jobs[i] = (race_job){raw_get, release, db, &go, 0};
        REQUIRE(pthread_create(&readers[i], NULL, race_get, &jobs[i]) == 0);
    }
    atomic_store(&go, 1);
    REQUIRE(close(db, &error) == KVLITE_OK);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(pthread_join(readers[i], NULL) == 0);
        REQUIRE(!jobs[i].failed);
    }
    printf("conformance,total=%d,passed=%d,result=PASS\n", checks, checks);
    dlclose(lib);
    /* Delete only the files created inside this test's private directory. */
    if (remove_temp_dir(path) != 0) {
        fprintf(stderr, "cleanup failed: %s\n", path);
        return 2;
    }
    return 0;
}
