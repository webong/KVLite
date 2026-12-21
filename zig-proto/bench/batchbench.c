/* Benchmark actual kvlite_raw_multi_get calls vs individual raw gets.
 * KVLITE_READ_THREADS=1|4 bin/batchbench <library> [batch] [rounds] [value]
 */
#include "../../capi/kvlite.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const void *key;
    size_t key_length;
    void *value;
    size_t value_length;
    int status;
} result;
typedef int (*open_fn)(const char *, const char *, unsigned long long *, char **);
typedef int (*close_fn)(unsigned long long, char **);
typedef int (*apply_fn)(unsigned long long, const kvlite_mutation *, size_t, char **);
typedef int (*multi_fn)(unsigned long long, result *, size_t, char **);
typedef int (*get_fn)(unsigned long long, const void *, size_t, void **, size_t *, char **);
typedef void (*free_fn)(void *);

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: batchbench <library> [batch] [rounds] [value]\n"); return 2; }
    size_t count = argc > 2 ? (size_t)atoll(argv[2]) : 256;
    size_t rounds = argc > 3 ? (size_t)atoll(argv[3]) : 1000;
    size_t size = argc > 4 ? (size_t)atoll(argv[4]) : 64;
    if (!count || count > 100000 || !rounds || !size || size > 65536) return 2;
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
#define SYM(type, var, symbol) type var = (type)dlsym(lib, symbol); if (!var) return 2
    SYM(open_fn, open_db, "kvlite_open_with_driver");
    SYM(close_fn, close_db, "kvlite_close");
    SYM(apply_fn, apply, "kvlite_raw_apply");
    SYM(multi_fn, multi, "kvlite_raw_multi_get");
    SYM(get_fn, get, "kvlite_raw_get");
    SYM(free_fn, release, "kvlite_free");
    char path[] = "/tmp/kvlite-batchbench-XXXXXX";
    if (!mkdtemp(path)) return 2;
    char *error = NULL;
    unsigned long long db = 0;
    if (open_db(path, "lmdb", &db, &error) != KVLITE_OK) goto fail;
    char (*keys)[32] = calloc(count, sizeof(*keys));
    char *data = malloc(size);
    kvlite_mutation *writes = calloc(count, sizeof(*writes));
    result *reads = calloc(count, sizeof(*reads));
    if (!keys || !data || !writes || !reads) goto fail;
    memset(data, 'v', size);
    for (size_t i = 0; i < count; ++i) {
        snprintf(keys[i], sizeof(*keys), "key-%08zu", i);
        writes[i] = (kvlite_mutation){keys[i], strlen(keys[i]), data, size, 0};
        reads[i].key = keys[i];
        reads[i].key_length = strlen(keys[i]);
    }
    if (apply(db, writes, count, &error) != KVLITE_OK) goto fail;
    for (int variant = 0; variant < 2; ++variant) {
        double start = now_seconds();
        for (size_t round = 0; round < rounds; ++round) {
            if (variant == 0) {
                if (multi(db, reads, count, &error) != KVLITE_OK) goto fail;
                for (size_t i = 0; i < count; ++i) {
                    if (reads[i].status != KVLITE_OK || reads[i].value_length != size ||
                        memcmp(reads[i].value, data, size)) goto fail;
                    release(reads[i].value);
                    reads[i].value = NULL;
                }
            } else {
                for (size_t i = 0; i < count; ++i) {
                    void *value = NULL;
                    size_t length = 0;
                    if (get(db, keys[i], strlen(keys[i]), &value, &length, &error) != KVLITE_OK ||
                        length != size || memcmp(value, data, size)) goto fail;
                    release(value);
                }
            }
        }
        double seconds = now_seconds() - start;
        printf("batchbench,mode=%s,internal_threads=%s,batch=%zu,rounds=%zu,value=%zu,seconds=%.6f,ops_per_sec=%.0f\n",
               variant == 0 ? "raw_multi_get" : "individual_raw_get",
               getenv("KVLITE_READ_THREADS") ? getenv("KVLITE_READ_THREADS") : "default",
               count, rounds, size, seconds, (double)(count * rounds) / seconds);
    }
    if (close_db(db, &error) != KVLITE_OK) goto fail;
    free(keys); free(data); free(writes); free(reads);
    char command[256];
    snprintf(command, sizeof(command), "rm -rf '%s'", path);
    if (system(command) != 0) return 2;
    return 0;
fail:
    fprintf(stderr, "batchbench failed: %s\n", error ? error : "unexpected result");
    if (error) release(error);
    return 1;
}
