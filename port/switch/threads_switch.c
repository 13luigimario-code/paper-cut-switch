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
#include <string.h>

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
    void* (*start)(void*); /* (its function: which thread it is, in a report) */
    u32 serial;            /* (the profiler's name for it: 1, 2, ... in the order the threads were made) */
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
    r->start = start;
    {
        static u32 sSerial;
        r->serial = __atomic_add_fetch(&sSerial, 1, __ATOMIC_RELAXED);
    }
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

/* Where a thread is: paused (svcSetThreadActivity, which a process may do to its own threads), its registers read
 * (svcGetThreadContext3), and let go again at once, before anything that could want a lock it holds (printf,
 * malloc); then its frame records walked from the copy (clang's code keeps them: -fno-omit-frame-pointer). */
extern char _start[];

static void reportThread(Handle handle, const char* what, u64 start) {
    const u64 base = (u64)(uintptr_t)_start;
    ThreadContext ctx;
    Result rc;
    u64 fp;
    int i;
    if (handle == INVALID_HANDLE || handle == CUR_THREAD_HANDLE) {
        return;
    }
    rc = svcSetThreadActivity(handle, ThreadActivity_Paused);
    if (R_FAILED(rc)) {
        printf("[threads] %s: can't be paused (0x%x)\n", what, rc);
        return;
    }
    memset(&ctx, 0, sizeof(ctx));
    rc = svcGetThreadContext3(&ctx, handle);
    svcSetThreadActivity(handle, ThreadActivity_Runnable);
    if (R_FAILED(rc)) {
        printf("[threads] %s: no registers (0x%x)\n", what, rc);
        return;
    }
    printf("[threads] %s", what);
    if (start != 0) {
        printf(" (started at program+0x%llx)", (unsigned long long)(start - base));
    }
    printf(": pc program+0x%llx, lr program+0x%llx\n", (unsigned long long)(ctx.pc.x - base),
           (unsigned long long)(ctx.lr - base));
    fp = ctx.fp;
    for (i = 0; i < 40 && fp != 0 && (fp & 7) == 0; i++) {
        u64 record[2];
        if (portSwitchReadHost(fp, (unsigned char*)record, sizeof(record)) != sizeof(record)) {
            break;
        }
        printf("[threads]   program+0x%llx\n", (unsigned long long)(record[1] - base));
        if (record[0] <= fp) {
            break;
        }
        fp = record[0];
    }
}

/* every thread's place: main's (its handle from platform_switch.c) and each the program started */
void portSwitchThreadsReport(Handle mainThread) {
    enum { MAX = 64 };
    Handle handles[MAX];
    u64 starts[MAX];
    int n = 0, i;
    Record* r;
    reportThread(mainThread, "main", 0);
    mutexLock(&sRecordsLock);
    for (r = sRecords; r != NULL && n < MAX; r = r->next) {
        if (r->known && !r->finished) {
            handles[n] = ((Thread*)r->id)->handle; /* (libnx's struct __pthread_t starts with its Thread) */
            starts[n] = (u64)(uintptr_t)r->start;
            n++;
        }
    }
    mutexUnlock(&sRecordsLock);
    for (i = 0; i < n; i++) {
        char what[32];
        snprintf(what, sizeof(what), "thread %d", i + 1);
        reportThread(handles[i], what, starts[i]);
    }
    fflush(stdout);
}

/* $TTYD_SWITCH_PROFILE=1 (env.txt): a sampling profiler of every thread, as the Windows build's TTYD_PROFILE.
 * Every 2 ms each thread is paused, its pc and six callers (frame records, read while it is paused) counted,
 * and it is let go; /switch/papercut/profile.txt is rewritten every 5 s: "@<thread> <start offset>" lines, then
 * "<thread> <count> <pc> <caller>..." (six), offsets in the program (the build's symbol map names them).
 * Threads are re-listed every second. */
#define PROFILE_SLOTS 32768u
#define PROFILE_THREADS 64
#define PROFILE_SERIALS 512 /* (threads named by their serial; one made after the 511th is counted as the 511th) */
#define PROFILE_KEY 8

typedef struct {
    u64 key[PROFILE_KEY]; /* thread, pc, six return addresses (offsets; 0: none) */
    u32 count;
} ProfileSlot;

static ProfileSlot* sProfile;
static u64 sProfileStarts[PROFILE_SERIALS];
static u8 sProfileSeen[PROFILE_SERIALS];
static u32 sProfileSamples;

static void profileAdd(const u64 key[PROFILE_KEY]) {
    u64 h = key[0] * 0x9E3779B97F4A7C15ull;
    u32 i, n;
    for (i = 1; i < PROFILE_KEY; i++) {
        h = (h ^ key[i]) * 0x9E3779B97F4A7C15ull;
    }
    for (n = 0, i = (u32)(h >> 49) & (PROFILE_SLOTS - 1); n < PROFILE_SLOTS; n++, i = (i + 1) & (PROFILE_SLOTS - 1)) {
        ProfileSlot* s = &sProfile[i];
        if (s->count == 0) {
            memcpy(s->key, key, sizeof(s->key));
        } else if (memcmp(s->key, key, sizeof(s->key)) != 0) {
            continue;
        }
        s->count++;
        return;
    }
}

static void profileSample(Handle handle, u64 thread) {
    const u64 base = (u64)(uintptr_t)_start;
    ThreadContext ctx;
    u64 key[PROFILE_KEY] = {thread};
    u64 fp;
    int i;
    if (R_FAILED(svcSetThreadActivity(handle, ThreadActivity_Paused))) {
        return;
    }
    if (R_SUCCEEDED(svcGetThreadContext3(&ctx, handle))) {
        key[1] = ctx.pc.x - base;
        fp = ctx.fp;
        for (i = 2; i < PROFILE_KEY && fp != 0 && (fp & 7) == 0; i++) {
            u64 record[2];
            if (portSwitchReadHost(fp, (unsigned char*)record, sizeof(record)) != sizeof(record)) {
                break;
            }
            key[i] = record[1] - base;
            if (record[0] <= fp) {
                break;
            }
            fp = record[0];
        }
    }
    svcSetThreadActivity(handle, ThreadActivity_Runnable);
    if (key[1] != 0) {
        profileAdd(key);
        sProfileSamples++;
    }
}

static void profileDump(void) {
    FILE* f = fopen(PORT_SWITCH_DIR "/profile.txt.tmp", "w");
    u32 i;
    int t;
    if (f == NULL) {
        return;
    }
    fprintf(f, "# Paper Cut Switch profile: %u samples (every 2 ms, each thread); offsets in the program\n",
            (unsigned)sProfileSamples);
    for (t = 0; t < PROFILE_SERIALS; t++) {
        if (sProfileSeen[t]) {
            fprintf(f, "@%d %llx\n", t, (unsigned long long)sProfileStarts[t]);
        }
    }
    for (i = 0; i < PROFILE_SLOTS; i++) {
        const ProfileSlot* s = &sProfile[i];
        if (s->count != 0) {
            int k;
            fprintf(f, "%llu %u", (unsigned long long)s->key[0], (unsigned)s->count);
            for (k = 1; k < PROFILE_KEY; k++) {
                fprintf(f, " %llx", (unsigned long long)s->key[k]);
            }
            fputc('\n', f);
        }
    }
    fclose(f);
    rename(PORT_SWITCH_DIR "/profile.txt.tmp", PORT_SWITCH_DIR "/profile.txt");
}

static Handle sProfileMain;

static void profiler(void* arg) {
    const u64 base = (u64)(uintptr_t)_start;
    Handle handles[PROFILE_THREADS];
    u32 serials[PROFILE_THREADS];
    int threads = 0, tick = 0, i;
    (void)arg;
    for (;;) {
        if (tick % 500 == 0) { /* (every second: the threads again) */
            Record* r;
            threads = 0;
            handles[threads] = sProfileMain;
            serials[threads++] = 0;
            sProfileSeen[0] = 1;
            mutexLock(&sRecordsLock);
            for (r = sRecords; r != NULL && threads < PROFILE_THREADS; r = r->next) {
                if (r->known && !r->finished) {
                    const u32 serial = r->serial < PROFILE_SERIALS ? r->serial : PROFILE_SERIALS - 1;
                    handles[threads] = ((Thread*)r->id)->handle;
                    serials[threads++] = serial;
                    sProfileStarts[serial] = (u64)(uintptr_t)r->start - base;
                    sProfileSeen[serial] = 1;
                }
            }
            mutexUnlock(&sRecordsLock);
        }
        for (i = 0; i < threads; i++) {
            if (handles[i] != INVALID_HANDLE) {
                profileSample(handles[i], (u64)serials[i]);
            }
        }
        if (++tick % 2500 == 0) {
            profileDump();
        }
        svcSleepThread(2000000ll);
    }
}

void portSwitchProfileStart(Handle mainThread) {
    static Thread thread;
    const char* v = getenv("TTYD_SWITCH_PROFILE");
    if (v == NULL || v[0] != '1') {
        return;
    }
    sProfile = (ProfileSlot*)calloc(PROFILE_SLOTS, sizeof(ProfileSlot));
    sProfileMain = mainThread;
    if (sProfile != NULL &&
        R_SUCCEEDED(threadCreate(&thread, profiler, NULL, NULL, 0x10000, 0x2A, 2))) {
        threadStart(&thread);
        printf("[profile] sampling every thread every 2 ms: /switch/papercut/profile.txt every 5 s\n");
    }
}

/* pthread_rwlock_*: devkitPro's newlib signals its condition variable on every unlock, a system call (SDL's
 * object table is behind one, looked up for every controller button asked: 9% of the game's thread in a
 * profile). This one fits the 16 bytes of newlib's pthread_rwlock_t (libnx's RwLock is 32): the state is an
 * atomic word (the readers' count, or the writer's bit), taken and given back with one atomic operation; the
 * mutex and the condition variable only for a thread that has to wait, and an unlock wakes only when one does.
 * All zero is unlocked (PTHREAD_RWLOCK_INITIALIZER). Readers may keep a writer waiting while more come. */
#define RW_WRITER 0x80000000u

typedef struct {
    u32 state;   /* readers, or RW_WRITER */
    u32 waiters; /* threads in the slow path */
    Mutex mutex;
    CondVar cond;
} FastRwLock;

_Static_assert(sizeof(FastRwLock) <= sizeof(pthread_rwlock_t), "the lock must fit newlib's pthread_rwlock_t");

static int rwTryRead(FastRwLock* l) {
    u32 s = __atomic_load_n(&l->state, __ATOMIC_RELAXED);
    while ((s & RW_WRITER) == 0) {
        if (__atomic_compare_exchange_n(&l->state, &s, s + 1, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return 1;
        }
    }
    return 0;
}

static int rwTryWrite(FastRwLock* l) {
    u32 s = 0;
    return __atomic_compare_exchange_n(&l->state, &s, RW_WRITER, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static void rwWait(FastRwLock* l, int (*take)(FastRwLock*)) {
    mutexLock(&l->mutex);
    __atomic_add_fetch(&l->waiters, 1, __ATOMIC_SEQ_CST);
    /* (counted before the last try: an unlock after it sees the count, and wakes under the mutex, which this
       thread holds till it waits) */
    while (!take(l)) {
        condvarWait(&l->cond, &l->mutex);
    }
    __atomic_sub_fetch(&l->waiters, 1, __ATOMIC_SEQ_CST);
    mutexUnlock(&l->mutex);
}

int __wrap_pthread_rwlock_init(pthread_rwlock_t* lock, const pthread_rwlockattr_t* attr) {
    (void)attr;
    memset(lock, 0, sizeof(*lock));
    return 0;
}

int __wrap_pthread_rwlock_destroy(pthread_rwlock_t* lock) {
    (void)lock;
    return 0;
}

int __wrap_pthread_rwlock_rdlock(pthread_rwlock_t* lock) {
    FastRwLock* l = (FastRwLock*)lock;
    if (!rwTryRead(l)) {
        rwWait(l, rwTryRead);
    }
    return 0;
}

int __wrap_pthread_rwlock_tryrdlock(pthread_rwlock_t* lock) {
    return rwTryRead((FastRwLock*)lock) ? 0 : EBUSY;
}

int __wrap_pthread_rwlock_wrlock(pthread_rwlock_t* lock) {
    FastRwLock* l = (FastRwLock*)lock;
    if (!rwTryWrite(l)) {
        rwWait(l, rwTryWrite);
    }
    return 0;
}

int __wrap_pthread_rwlock_trywrlock(pthread_rwlock_t* lock) {
    return rwTryWrite((FastRwLock*)lock) ? 0 : EBUSY;
}

int __wrap_pthread_rwlock_unlock(pthread_rwlock_t* lock) {
    FastRwLock* l = (FastRwLock*)lock;
    const u32 s = __atomic_load_n(&l->state, __ATOMIC_RELAXED);
    if (s & RW_WRITER) {
        __atomic_store_n(&l->state, 0, __ATOMIC_SEQ_CST); /* (a writer holds it alone: its unlock) */
    } else {
        __atomic_sub_fetch(&l->state, 1, __ATOMIC_SEQ_CST);
    }
    if (__atomic_load_n(&l->waiters, __ATOMIC_SEQ_CST) != 0) {
        mutexLock(&l->mutex);
        condvarWakeAll(&l->cond);
        mutexUnlock(&l->mutex);
    }
    return 0;
}
