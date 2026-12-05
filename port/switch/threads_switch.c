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
int __real_pthread_join(pthread_t thread, void** result);

/* Detached threads. libnx has no pthread_detach (its __syscall_thread_detach is left out: "Unsupported"), so
 * newlib's fails, and std::thread::detach throws on it: every std::thread(...).detach() ended the program (from a
 * constructor, before main, with no word). Here each thread the program starts has a record; pthread_detach marks it,
 * and a detached thread that has returned is joined (its stack and handle freed) by the next pthread_create,
 * pthread_detach or pthread_join, any thread's. A thread made detached (pthread_attr_setdetachstate) is the same. */
typedef struct Record {
    struct Record* next;
    pthread_t id;
    int known;    /* (id set: pthread_create has returned) */
    int detached;
    int finished; /* (its function has returned: a join now is only the wait for its exit) */
} Record;

static Mutex sRecordsLock;
static Record* sRecords;

/* takes the detached, finished threads off the list (with the lock held); the caller joins them, without it */
static Record* takeZombies(void) {
    Record* zombies = NULL;
    Record** at = &sRecords;
    while (*at != NULL) {
        Record* r = *at;
        if (r->known && r->detached && r->finished) {
            *at = r->next;
            r->next = zombies;
            zombies = r;
        } else {
            at = &r->next;
        }
    }
    return zombies;
}

static void reap(void) {
    Record* zombies;
    mutexLock(&sRecordsLock);
    zombies = takeZombies();
    mutexUnlock(&sRecordsLock);
    while (zombies != NULL) {
        Record* next = zombies->next;
        __real_pthread_join(zombies->id, NULL);
        free(zombies);
        zombies = next;
    }
}

typedef struct {
    void* (*start)(void*);
    void* arg;
    int core;
    Record* record;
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
    void* result;
    free(p);
    /* preferred core s.core, any of the process's cores allowed (the kernel moves it to an idle one) */
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, s.core, coreMask());
    result = s.start(s.arg);
    mutexLock(&sRecordsLock);
    s.record->finished = 1; /* (a detached one is joined by whichever thread next starts, detaches or joins one) */
    mutexUnlock(&sRecordsLock);
    return result;
}

int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg) {
    pthread_attr_t own;
    size_t stack = 0, defaultStack = 0;
    int rc, detachState = PTHREAD_CREATE_JOINABLE, defaultDetach = PTHREAD_CREATE_JOINABLE;
    Start* s;
    Record* r;
    reap();
    s = (Start*)malloc(sizeof(Start));
    r = (Record*)calloc(1, sizeof(Record));
    if (s == NULL || r == NULL) {
        free(s);
        free(r);
        return EAGAIN;
    }
    s->start = start;
    s->arg = arg;
    s->core = nextCore();
    s->record = r;
    /* the default stack (attr NULL, or one never given a size) raised to MIN_STACK */
    pthread_attr_init(&own);
    pthread_attr_getstacksize(&own, &defaultStack);
    pthread_attr_getdetachstate(&own, &defaultDetach);
    if (attr != NULL) {
        own = *attr;
    }
    pthread_attr_getstacksize(&own, &stack);
    if (stack == defaultStack && stack < MIN_STACK) {
        pthread_attr_setstacksize(&own, MIN_STACK);
    }
    /* (made detached: started joinable, and detached here). Only an attr set so: newlib's PTHREAD_CREATE_DETACHED
     * is 0, and devkitPro's pthread_attr_init leaves the field 0, so a fresh attr reads as detached */
    if (attr != NULL) {
        pthread_attr_getdetachstate(&own, &detachState);
        if (detachState == defaultDetach) {
            detachState = PTHREAD_CREATE_JOINABLE;
        }
    }
    pthread_attr_setdetachstate(&own, PTHREAD_CREATE_JOINABLE);
    mutexLock(&sRecordsLock);
    r->next = sRecords;
    sRecords = r;
    mutexUnlock(&sRecordsLock);
    rc = __real_pthread_create(thread, &own, trampoline, s);
    mutexLock(&sRecordsLock);
    if (rc != 0) {
        Record** at = &sRecords;
        while (*at != r) {
            at = &(*at)->next;
        }
        *at = r->next;
    } else {
        r->id = *thread;
        r->known = 1;
        r->detached = detachState == PTHREAD_CREATE_DETACHED;
    }
    mutexUnlock(&sRecordsLock);
    if (rc != 0) {
        free(s);
        free(r);
    }
    return rc;
}

int __wrap_pthread_detach(pthread_t thread) {
    Record* r;
    mutexLock(&sRecordsLock);
    for (r = sRecords; r != NULL && !(r->known && pthread_equal(r->id, thread)); r = r->next) {
    }
    if (r != NULL) {
        r->detached = 1;
    }
    mutexUnlock(&sRecordsLock);
    if (r == NULL) {
        return ESRCH; /* (not one of the program's: the main thread, or one already detached and gone) */
    }
    reap();
    return 0;
}

int __wrap_pthread_join(pthread_t thread, void** result) {
    Record** at;
    Record* r = NULL;
    int rc;
    mutexLock(&sRecordsLock);
    for (at = &sRecords; *at != NULL; at = &(*at)->next) {
        if ((*at)->known && pthread_equal((*at)->id, thread)) {
            r = *at;
            break;
        }
    }
    if (r != NULL && r->detached) {
        mutexUnlock(&sRecordsLock);
        return EINVAL;
    }
    if (r != NULL) {
        *at = r->next;
    }
    mutexUnlock(&sRecordsLock);
    rc = __real_pthread_join(thread, result);
    free(r);
    reap();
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
