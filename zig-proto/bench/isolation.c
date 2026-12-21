/* Verify neither host can adopt a database directory created by the other.
 * isolation <zig-library> <go-lmdb-bundle>
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int (*open_fn)(const char *, const char *, unsigned long long *, char **);
typedef int (*close_fn)(unsigned long long, char **);
typedef void (*free_fn)(void *);
typedef struct {
    void *lib;
    open_fn open;
    close_fn close;
    free_fn release;
} host;

static host load(const char *path) {
    host h = {0};
    h.lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h.lib) { fprintf(stderr, "dlopen %s: %s\n", path, dlerror()); exit(2); }
    h.open = (open_fn)dlsym(h.lib, "kvlite_open_with_driver");
    h.close = (close_fn)dlsym(h.lib, "kvlite_close");
    h.release = (free_fn)dlsym(h.lib, "kvlite_free");
    if (!h.open || !h.close || !h.release) exit(2);
    return h;
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: isolation <zig> <go>\n"); return 2; }
    host hosts[] = {load(argv[1]), load(argv[2])};
    char base[] = "/tmp/kvlite-isolation-XXXXXX";
    if (!mkdtemp(base)) return 2;
    for (int creator = 0; creator < 2; ++creator) {
        char dir[256];
        snprintf(dir, sizeof(dir), "%s/%d", base, creator);
        unsigned long long handle = 0;
        char *error = NULL;
        int rc = hosts[creator].open(dir, "lmdb", &handle, &error);
        if (rc != 0) {
            fprintf(stderr, "create %d: %s\n", creator, error ? error : "unknown");
            return 1;
        }
        if (hosts[creator].close(handle, &error) != 0) return 1;
        int other = 1 - creator;
        handle = 0;
        rc = hosts[other].open(dir, "lmdb", &handle, &error);
        if (rc == 0) {
            fprintf(stderr, "unsafe adoption: host %d opened host %d's database\n", other, creator);
            hosts[other].close(handle, &error);
            return 1;
        }
        if (error) hosts[other].release(error);
    }
    char command[320];
    snprintf(command, sizeof(command), "rm -rf '%s'", base);
    if (system(command) != 0) return 2;
    puts("isolation,host_pairs=2,result=PASS");
    return 0;
}
