#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
typedef HMODULE LibHandle;
#else
#include <dlfcn.h>
typedef void* LibHandle;
#endif

typedef struct {
    int32_t a;
    int32_t b;
} InterfacePair;

_Static_assert(sizeof(InterfacePair) == 8, "InterfacePair size");

typedef int32_t (*FnInterfaceScore)(InterfacePair);

static LibHandle open_library(const char* path) {
#if defined(_WIN32)
    return LoadLibraryA(path);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void close_library(LibHandle lib) {
#if defined(_WIN32)
    FreeLibrary(lib);
#else
    dlclose(lib);
#endif
}

static void* find_symbol(LibHandle lib, const char* name) {
#if defined(_WIN32)
    FARPROC proc = GetProcAddress(lib, name);
    void* raw = NULL;
    memcpy(&raw, &proc, sizeof(raw) < sizeof(proc) ? sizeof(raw) : sizeof(proc));
    return raw;
#else
    return dlsym(lib, name);
#endif
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "interface_abi_host: missing library path\n");
        return 2;
    }
    LibHandle lib = open_library(argv[1]);
    if (lib == NULL) {
        fprintf(stderr, "interface_abi_host: cannot open %s\n", argv[1]);
        return 2;
    }
    void* raw = find_symbol(lib, "InterfaceScore");
    if (raw == NULL) {
        fprintf(stderr, "interface_abi_host: missing export InterfaceScore\n");
        close_library(lib);
        return 2;
    }
    FnInterfaceScore score = NULL;
    memcpy(&score, &raw, sizeof(score) < sizeof(raw) ? sizeof(score) : sizeof(raw));
    InterfacePair input = {20, 22};
    int32_t got = score(input);
    int ok = got == 42;
    printf("interface_abi_host: %s\n", ok ? "PASS" : "FAIL");
    if (!ok) {
        printf("FAIL InterfaceScore: got %d expected 42\n", (int)got);
    }
    close_library(lib);
    return ok ? 0 : 1;
}
