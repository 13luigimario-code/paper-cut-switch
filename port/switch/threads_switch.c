/* Threads on Nintendo Switch: spread over the cores the game is given, with stacks deep enough for Tint.
 *
 * libnx starts every new thread on the process's default core (core 0, the game's own), so left alone the
 * renderer, the audio, Dawn's and Aurora's shader compilers and the disc reader would all queue behind the
 * game on one core while cores 1 and 2 sit idle. Every pthread_create (std::thread's, SDL's, Dawn's) goes
 * through __wrap_pthread_create (-Wl,--wrap=pthread_create, cmake/Switch.cmake), which starts the thread on
 * cores 1 and 2 in turn, free to move to any of the process's cores. Aurora names its own threads' roles
 * (thread::set_current, port/patches/aurora/0100): portSwitchThreadRole puts the renderer on core 1 and
 * background work on core 2 at a lower priority.
 *
 * A new thread's stack is at least 8 MiB unless asked otherwise: Tint (Dawn's shader compiler) recurses deeply,
 * and libnx's default overflowed compiling large shaders in another Aurora port. */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <switch.h>

#include "port/horizon.h"

#define MIN_STACK (8u << 20)

int __real_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg);

typedef struct {
    void* (*start)(void*);
    void* arg;
    int core;
} Start;

static u32 sCoreMask; /* the cores this process may use (cores 0-2 for a game) */
static int sNextCore;

static u32 coreMask(void) {
    if (sCoreMask == 0) {
        u64 mask = 0;
        if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || (mask & 7) == 0) {
            mask = 7;
        }
        sCoreMask = (u32)mask & 7;
    }
    return sCoreMask;
}

/* core 1, 2, 1, 2... (of those the process has; core 0 when it has only that) */
static int nextCore(void) {
    const u32 mask = coreMask();
    int i;
    for (i = 0; i < 3; i++) {
        const int core = 1 + (__atomic_fetch_add(&sNextCore, 1, __ATOMIC_RELAXED) & 1);
        if (mask & (1u << core)) {
            return core;
        }
    }
    return 0;
}

static void* trampoline(void* p) {
    Start s = *(Start*)p;
    free(p);
    /* preferred core s.core, any of the process's cores allowed (the kernel moves it to an idle one) */
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, s.core, coreMask());
    return s.start(s.arg);
}

int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg) {
    pthread_attr_t own;
    size_t stack = 0, defaultStack = 0;
    int rc;
    Start* s = (Start*)malloc(sizeof(Start));
    if (s == NULL) {
        return EAGAIN;
    }
    s->start = start;
    s->arg = arg;
    s->core = nextCore();
    /* the default stack (attr NULL, or one never given a size) raised to MIN_STACK */
    pthread_attr_init(&own);
    pthread_attr_getstacksize(&own, &defaultStack);
    if (attr != NULL) {
        own = *attr;
    }
    pthread_attr_getstacksize(&own, &stack);
    if (stack == defaultStack && stack < MIN_STACK) {
        pthread_attr_setstacksize(&own, MIN_STACK);
    }
    rc = __real_pthread_create(thread, &own, trampoline, s);
    if (rc != 0) {
        free(s);
    }
    return rc;
}

void portSwitchThreadRole(int role) {
    const u32 mask = coreMask();
    switch (role) {
    case PORT_SWITCH_THREAD_RENDER:
        /* the frame's GPU work: beside the game on a core of its own, a little ahead of it */
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, (mask & 2) ? 1 : 0, mask);
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
        break;
    case PORT_SWITCH_THREAD_BACKGROUND:
        /* shader compiles, texture loads, caches: core 2, behind everything else */
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, (mask & 4) ? 2 : (mask & 2) ? 1 : 0, mask);
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2E);
        break;
    case PORT_SWITCH_THREAD_GAME:
    default:
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, 0, mask);
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);
        break;
    }
}
