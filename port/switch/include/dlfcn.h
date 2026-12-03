/* <dlfcn.h> on Nintendo Switch (port/switch/dl_switch.c): Horizon loads no libraries at run time, so dlopen
 * opens nothing but the program itself (dlopen(NULL)), and dlsym and dladdr look names up in the program's own
 * symbol table, written into the NRO's romfs at link time (tools/switch/symtab.py). That is what the port asks
 * of them: mods and the randomizers find the game's functions and statics by name, and crash reports name the
 * function an address is in. */
#ifndef PORT_SWITCH_DLFCN_H
#define PORT_SWITCH_DLFCN_H

#ifdef __cplusplus
extern "C" {
#endif

#define RTLD_LAZY 0x0001
#define RTLD_NOW 0x0002
#define RTLD_LOCAL 0x0000
#define RTLD_GLOBAL 0x0100
#define RTLD_NOLOAD 0x0004
#define RTLD_NODELETE 0x1000
#define RTLD_DEFAULT ((void*)0)
#define RTLD_SELF ((void*)-3)

typedef struct {
    const char* dli_fname; /* the program's path */
    void* dli_fbase;       /* where it is loaded */
    const char* dli_sname; /* the nearest symbol at or below the address, or NULL */
    void* dli_saddr;       /* its address */
} Dl_info;

void* dlopen(const char* file, int mode);
int dlclose(void* handle);
void* dlsym(void* handle, const char* name);
char* dlerror(void);
int dladdr(const void* address, Dl_info* info);

#ifdef __cplusplus
}
#endif
#endif
