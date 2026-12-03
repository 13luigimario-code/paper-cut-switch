/* dlopen, dlsym and dladdr on Nintendo Switch (port/switch/include/dlfcn.h): the program's own symbols, from
 * the table tools/switch/symtab.py writes into the NRO's romfs at link time (romfs:/symbols.txt).
 *
 * The table's lines are "<offset> <name>", the offset from the program's load address (an NRO is linked at 0
 * and loaded anywhere), sorted by name; its first line, "@anchor <offset>", is portSwitchDlAnchor's, from which
 * the load address follows. Read once, on the first lookup. */
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a symbol whose offset the table records: where the program was loaded follows from its address */
const char portSwitchDlAnchor = 0;

typedef struct {
    const char* name;
    uintptr_t address;
} Symbol;

static pthread_once_t sOnce = PTHREAD_ONCE_INIT;
static char* sText;
static Symbol* sByName;
static Symbol* sByAddress;
static size_t sCount;
static uintptr_t sBase;
static const char* sError;
static const char kSelf = 0; /* the handle dlopen(NULL) returns */

static int byAddress(const void* a, const void* b) {
    const uintptr_t x = ((const Symbol*)a)->address, y = ((const Symbol*)b)->address;
    return x < y ? -1 : x > y;
}

static void load(void) {
    FILE* f = fopen("romfs:/symbols.txt", "rb");
    long size;
    size_t lines = 0, i;
    char *p, *end;
    if (f == NULL) {
        printf("[dl] no romfs:/symbols.txt: mods can't find the game's functions by name\n");
        return;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    sText = (char*)malloc((size_t)size + 1);
    if (sText == NULL || fread(sText, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(sText);
        sText = NULL;
        return;
    }
    fclose(f);
    sText[size] = '\0';
    for (p = sText; *p != '\0'; p++) {
        lines += *p == '\n';
    }
    sByName = (Symbol*)malloc(sizeof(Symbol) * (lines + 1));
    sByAddress = (Symbol*)malloc(sizeof(Symbol) * (lines + 1));
    if (sByName == NULL || sByAddress == NULL) {
        return;
    }
    p = sText;
    end = sText + size;
    while (p < end) {
        char* nl = memchr(p, '\n', (size_t)(end - p));
        char* space;
        uintptr_t offset;
        if (nl == NULL) {
            nl = end;
        }
        *nl = '\0';
        if (p[0] == '@' && strncmp(p, "@anchor ", 8) == 0) {
            sBase = (uintptr_t)&portSwitchDlAnchor - (uintptr_t)strtoull(p + 8, NULL, 16);
        } else if ((space = strchr(p, ' ')) != NULL) {
            *space = '\0';
            offset = (uintptr_t)strtoull(p, NULL, 16);
            sByName[sCount].name = space + 1;
            sByName[sCount].address = offset;
            sCount++;
        }
        p = nl + 1;
    }
    for (i = 0; i < sCount; i++) {
        sByName[i].address += sBase;
    }
    memcpy(sByAddress, sByName, sizeof(Symbol) * sCount);
    qsort(sByAddress, sCount, sizeof(Symbol), byAddress);
    printf("[dl] %zu symbols, the program at %p\n", sCount, (void*)sBase);
}

void* dlopen(const char* file, int mode) {
    (void)mode;
    if (file == NULL) {
        return (void*)&kSelf;
    }
    sError = "Horizon loads no libraries at run time";
    return NULL;
}

int dlclose(void* handle) {
    (void)handle;
    return 0;
}

char* dlerror(void) {
    const char* e = sError;
    sError = NULL;
    return (char*)e;
}

void* dlsym(void* handle, const char* name) {
    size_t lo = 0, hi;
    (void)handle;
    pthread_once(&sOnce, load);
    if (name == NULL) {
        return NULL;
    }
    hi = sCount;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const int c = strcmp(sByName[mid].name, name);
        if (c == 0) {
            return (void*)sByName[mid].address;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    sError = "symbol not found";
    return NULL;
}

int dladdr(const void* address, Dl_info* info) {
    const uintptr_t a = (uintptr_t)address;
    size_t lo = 0, hi;
    pthread_once(&sOnce, load);
    if (info == NULL || sCount == 0 || a < sByAddress[0].address) {
        return 0;
    }
    hi = sCount;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (sByAddress[mid].address <= a) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    info->dli_fname = "papercut.nro";
    info->dli_fbase = (void*)sBase;
    info->dli_sname = sByAddress[lo].name;
    info->dli_saddr = (void*)sByAddress[lo].address;
    return 1;
}
