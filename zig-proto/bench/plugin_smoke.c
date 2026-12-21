/* Load a Zig KVLite host and exercise an ext C-shared guest (C or Go). */
#ifdef _WIN32
#include <windows.h>
#define RTLD_NOW 0
#define RTLD_LOCAL 0
#define dlopen(path, flags) ((void *)LoadLibraryA(path))
#define dlsym(handle, name) ((void *)GetProcAddress((HMODULE)(handle), (name)))
#else
#include <dlfcn.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*load_fn)(const char *, unsigned long long *, char **);
typedef int (*call_fn)(unsigned long long, const char *, const char *, char **, size_t *, char **);
typedef int (*close_fn)(unsigned long long, char **);
typedef void (*free_fn)(void *);

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: plugin_smoke <host> <guest>\n"); return 2; }
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
#ifdef _WIN32
        fprintf(stderr, "LoadLibrary failed: %lu\n", (unsigned long)GetLastError());
#else
        fprintf(stderr, "dlopen: %s\n", dlerror());
#endif
        return 2;
    }
    load_fn load = (load_fn)dlsym(lib, "kvlite_plugin_load");
    call_fn call = (call_fn)dlsym(lib, "kvlite_plugin_call");
    close_fn close_plugin = (close_fn)dlsym(lib, "kvlite_plugin_close");
    free_fn release = (free_fn)dlsym(lib, "kvlite_free");
    if (!load || !call || !close_plugin || !release) return 2;
    unsigned long long handle = 0;
    char *error = NULL;
    if (load(argv[2], &handle, &error) != 0) {
        fprintf(stderr, "load: %s\n", error ? error : "unknown");
        if (error) release(error);
        return 1;
    }
    struct { const char *operation, *request, *expect; } cases[] = {
        {"health", "{}", "\"ready\":true"},
        {"put", "{\"key\":\"go-key\",\"value\":\"go-value\"}", "\"ok\":true"},
        {"get", "{\"key\":\"go-key\"}", "\"value\":\"go-value\""},
        {"delete", "{\"key\":\"go-key\"}", "\"existed\":true"},
        {"get", "{\"key\":\"go-key\"}", "\"found\":false"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char *response = NULL;
        size_t length = 0;
        int rc = call(handle, cases[i].operation, cases[i].request, &response, &length, &error);
        char *text = malloc(length + 1);
        if (!text) return 2;
        if (response) memcpy(text, response, length);
        text[length] = '\0';
        if (rc != 0 || !response || !strstr(text, cases[i].expect)) {
            fprintf(stderr, "%s: status=%d error=%s response=%.*s\n", cases[i].operation, rc,
                    error ? error : "none", (int)length, response ? response : "");
            free(text);
            return 1;
        }
        free(text);
        release(response);
    }
    if (close_plugin(handle, &error) != 0) {
        fprintf(stderr, "close: %s\n", error ? error : "unknown");
        return 1;
    }
    if (close_plugin(handle, &error) != 2 || !error) {
        fprintf(stderr, "double close was not rejected\n");
        return 1;
    }
    release(error);
    printf("plugin_smoke,guest=%s,operations=5,result=PASS\n", argv[2]);
    return 0;
}
