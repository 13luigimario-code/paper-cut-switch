/* Nintendo Switch: start-up, the clocks, docked and handheld, and the first start's preset
 * (port/include/port/horizon.h; docs/SWITCH.md). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#include "port/horizon.h"
#include "port/settings.h"

extern char _start[]; /* (the program's load address: crt0's first instruction, the ELF's 0; libnx's __start__ is an
                        * absolute 0, never relocated) */

static Thread* sMainThread; /* (main's own thread, below: the watchdog's report pauses it to see where it is) */
static void watchdogStart(void);
void portSwitchProfileStart(Handle mainThread); /* (threads_switch.c) */

/* --- start-up ------------------------------------------------------------------------------------------------- */

static int sDocked = -1;
static int sNxlink;
static int sExitLocked;

static void makeDir(const char* path) {
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        printf("[switch] couldn't make %s (%s)\n", path, strerror(errno));
    }
}

/* the album's applet mode: about 400 MiB, not enough for the game's memory, its textures and Vulkan's buffers.
 * Said on the console's screen (libnx's text console, before anything else draws), then quit on a press. */
static void refuseAppletMode(void) {
    PadState pad;
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    printf("\n\n  Paper Cut needs the console's full memory.\n\n"
           "  Start it from a game instead of the album: hold R while you start any game\n"
           "  from the HOME menu, then choose Paper Cut in the homebrew menu.\n\n"
           "  (Set TTYD_SWITCH_APPLET=1 in sdmc:/switch/papercut/env.txt to try anyway.)\n\n"
           "  Press + to quit.\n");
    consoleUpdate(NULL);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) {
            break;
        }
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
}

/* sdmc:/switch/papercut/env.txt: NAME=value lines into the environment (Horizon has none to set them from;
 * the switches docs/TESTING.md and docs/SWITCH.md list) */
static void loadEnv(void) {
    char line[512];
    FILE* f = fopen(PORT_SWITCH_DIR "/env.txt", "r");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        char* eq = strchr(line, '=');
        char* end = line + strlen(line);
        while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) {
            *--end = '\0';
        }
        if (line[0] == '#' || eq == NULL || eq == line) {
            continue;
        }
        *eq = '\0';
        setenv(line, eq + 1, 1);
    }
    fclose(f);
}

/* libnx calls this once its services are up and the SD card is mounted, before the program's C++ constructors
 * and main: the log starts here, so a failure anywhere after leaves one */
void userAppInit(void) {
    makeDir("/switch");
    makeDir(PORT_SWITCH_DIR);
    makeDir(PORT_SWITCH_DIR "/cache");
    makeDir(PORT_SWITCH_DIR "/discs");
    loadEnv();
    /* nxlink (make run / nxlink -s): stdout to the computer; otherwise the last run's log on the card */
    if (__nxlink_host.s_addr != 0 && socketInitializeDefault() == 0 && nxlinkStdio() >= 0) {
        sNxlink = 1;
    } else {
        if (freopen(PORT_SWITCH_DIR "/log.txt", "w", stdout) != NULL) {
            /* (unbuffered until main: a crash in the constructors loses nothing) */
            setvbuf(stdout, NULL, _IONBF, 0);
            /* stderr into the same file, unbuffered: what a crash leaves is there. As descriptor 2 made a copy of
               stdout's, not the file opened again: Horizon's file system opens a file for writing once, so a
               second open failed, and its freopen left descriptor 2 closed. The next file opened then got it,
               and everything written to stderr went into that file: SQLite refuses a database on 0-2 for that
               reason ("attempt to open ... as file descriptor 2", then /dev/null, which isn't here), and
               the GPU caches, opened through SDL, read back "malformed". Descriptor 0 (stdin, unused)
               held the same way, so no file lands there either. */
            fflush(stdout);
            if (dup2(fileno(stdout), STDERR_FILENO) >= 0) {
                setvbuf(stderr, NULL, _IONBF, 0);
            }
            dup2(fileno(stdout), STDIN_FILENO);
        }
        socketInitializeDefault(); /* (online play, the relays, LiveSplit) */
    }
    romfsInit(); /* the symbol table (dl_switch.c: mods, and crash reports' names), the pipeline seed */
    printf("[switch] started; the C++ constructors next\n");
    fprintf(stderr, "[switch] stderr: into the log too\n");
}

/* SQLite (Aurora's GPU caches). libnx gives every file inode 0, and SQLite's default unix VFS keys its open files
 * by inode: every database taken for the same file, closed files kept open while "another" holds a lock (and an
 * open file can't be renamed or deleted on Horizon: a damaged cache couldn't be moved aside), and the caches
 * read back "malformed". unix-none keeps no such table: made the default here, at run time (the build's
 * SQLITE_DEFAULT_UNIX_VFS too). The process is the caches' only user, so no locks are needed. */
typedef struct sqlite3_vfs sqlite3_vfs;
sqlite3_vfs* sqlite3_vfs_find(const char* name);
int sqlite3_vfs_register(sqlite3_vfs* vfs, int makeDefault);

typedef struct sqlite3 sqlite3;
int sqlite3_config(int option, ...);
int sqlite3_open(const char* path, sqlite3** db);
int sqlite3_close(sqlite3* db);
int sqlite3_exec(sqlite3* db, const char* sql, int (*cb)(void*, int, char**, char**), void* arg, char** err);
int sqlite3_extended_errcode(sqlite3* db);
int sqlite3_system_errno(sqlite3* db);
const char* sqlite3_errmsg(sqlite3* db);
#define PORT_SQLITE_CONFIG_LOG 16

/* SQLite's own log (its errors, with the line of its source that found a corruption), the first 60 lines */
static void sqliteLog(void* arg, int code, const char* message) {
    static int sLines;
    (void)arg;
    if (sLines++ < 60) {
        printf("[sqlite] (%d) %s\n", code, message);
    }
}

/* each step of a database made, written, closed and read again, with SQLite's and the C library's error: what
 * the caches' "malformed" is (once a run, a scratch file in the cache folder) */
static int sqliteProbeRow(void* arg, int n, char** values, char** names) {
    (void)arg;
    (void)names;
    printf("[sqlite] probe: read back %s\n", n > 0 && values[0] != NULL ? values[0] : "(null)");
    return 0;
}

static void sqliteProbeStep(sqlite3* db, const char* what, int rc) {
    struct stat st;
    const int size = stat(PORT_SWITCH_DIR "/cache/sqlite-probe.db", &st) == 0 ? (int)st.st_size : -1;
    printf("[sqlite] probe: %s: %d (extended %d, errno %d: %s), the file %d bytes\n", what, rc,
           db != NULL ? sqlite3_extended_errcode(db) : -1, db != NULL ? sqlite3_system_errno(db) : errno,
           db != NULL ? sqlite3_errmsg(db) : "-", size);
}

/* the C library's own file calls on the SD card, as SQLite makes them: what each returns (and errno) */
static void posixProbe(void) {
    const char* path = PORT_SWITCH_DIR "/cache/posix-probe.bin";
    char buf[4096];
    struct stat st;
    long long r;
    int fd;
    memset(buf, 0x5A, sizeof(buf));
    unlink(path);
    errno = 0;
    fd = open(path, O_RDWR | O_CREAT, 0644);
    printf("[posix] probe: open (new) -> fd %d, errno %d\n", fd, errno);
    if (fd < 0) {
        return;
    }
#define PROBE(what, expr)                                                                                             \
    do {                                                                                                              \
        errno = 0;                                                                                                    \
        r = (long long)(expr);                                                                                        \
        printf("[posix] probe: %s -> %lld, errno %d\n", what, r, errno);                                              \
    } while (0)
    PROBE("fstat (empty)", fstat(fd, &st) == 0 ? (long long)st.st_size : -1);
    PROBE("read at 0 (empty)", read(fd, buf, 100));
    PROBE("lseek 0", lseek(fd, 0, SEEK_SET));
    PROBE("write 4096", write(fd, buf, sizeof(buf)));
    PROBE("fstat", fstat(fd, &st) == 0 ? (long long)st.st_size : -1);
    PROBE("lseek 8192 (past the end)", lseek(fd, 8192, SEEK_SET));
    PROBE("write 10 there", write(fd, buf, 10));
    PROBE("fstat", fstat(fd, &st) == 0 ? (long long)st.st_size : -1);
    PROBE("lseek 0", lseek(fd, 0, SEEK_SET));
    PROBE("read 100", read(fd, buf, 100));
    PROBE("lseek 20000 (past the end)", lseek(fd, 20000, SEEK_SET));
    PROBE("read there", read(fd, buf, 100));
    PROBE("ftruncate 1024", ftruncate(fd, 1024));
    PROBE("fsync", fsync(fd));
    PROBE("close", close(fd));
#undef PROBE
    unlink(path);
    fflush(stdout);
}

static void sqliteProbe(void) {
    posixProbe();
    const char* path = PORT_SWITCH_DIR "/cache/sqlite-probe.db";
    sqlite3* db = NULL;
    int rc;
    unlink(path);
    unlink(PORT_SWITCH_DIR "/cache/sqlite-probe.db-journal");
    rc = sqlite3_open(path, &db);
    sqliteProbeStep(db, "open (new)", rc);
    if (rc == 0) {
        rc = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
        sqliteProbeStep(db, "begin immediate", rc);
        rc = sqlite3_exec(db, "CREATE TABLE t(x); INSERT INTO t VALUES(42)", NULL, NULL, NULL);
        sqliteProbeStep(db, "create, insert", rc);
        rc = sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
        sqliteProbeStep(db, "commit", rc);
    }
    rc = sqlite3_close(db);
    sqliteProbeStep(NULL, "close", rc);
    db = NULL;
    rc = sqlite3_open(path, &db);
    sqliteProbeStep(db, "open again", rc);
    if (rc == 0) {
        rc = sqlite3_exec(db, "SELECT x FROM t", sqliteProbeRow, NULL, NULL);
        sqliteProbeStep(db, "select", rc);
    }
    sqlite3_close(db);
    fflush(stdout);
}

static void sqliteVfs(void) {
    sqlite3_vfs* none;
    /* (before SQLite starts: sqlite3_vfs_find below starts it) */
    sqlite3_config(PORT_SQLITE_CONFIG_LOG, sqliteLog, (void*)NULL);
    none = sqlite3_vfs_find("unix-none");
    const int rc = none != NULL ? sqlite3_vfs_register(none, 1) : -1;
    printf("[switch] SQLite: the %s VFS%s\n", rc == 0 ? "unix-none" : "default",
           rc == 0 ? " (no locks, no inode table)" : ": unix-none not found");
    sqliteProbe();
}

/* the GPU caches written by the builds before the VFS above: damaged, and kept so by that. Deleted once (the
 * marker: cache/.sqlite-v3); they are caches, built again as the game runs */
static void clearOldCaches(void) {
    static const char* const kEnds[] = {".db", ".db-journal", ".db-wal", ".db-shm", ".corrupt"};
    const char* marker = PORT_SWITCH_DIR "/cache/.sqlite-v3"; /* (v3: the ones stderr wrote into) */
    FILE* f = fopen(marker, "rb");
    DIR* dir;
    struct dirent* e;
    int removed = 0;
    if (f != NULL) {
        fclose(f);
        return;
    }
    dir = opendir(PORT_SWITCH_DIR "/cache");
    while (dir != NULL && (e = readdir(dir)) != NULL) {
        const size_t n = strlen(e->d_name);
        size_t i;
        for (i = 0; i < sizeof(kEnds) / sizeof(kEnds[0]); i++) {
            const size_t m = strlen(kEnds[i]);
            if (n > m && strcmp(e->d_name + n - m, kEnds[i]) == 0) {
                char path[512];
                snprintf(path, sizeof(path), PORT_SWITCH_DIR "/cache/%s", e->d_name);
                removed += unlink(path) == 0;
                break;
            }
        }
    }
    if (dir != NULL) {
        closedir(dir);
    }
    f = fopen(marker, "wb");
    if (f != NULL) {
        fclose(f);
    }
    printf("[switch] the caches from before: %d files removed\n", removed);
}

int portSwitchStartup(void) {
    static char sOutBuffer[64 * 1024];
    printf("[switch] main\n");
    /* the log in 64 KiB writes, not one per line (each write to the SD card is a call to the file system
     * service, and the game logs a lot): flushed by the watchdog's thread every second, by any explicit
     * fflush, and at a crash or the end */
    setvbuf(stdout, sOutBuffer, _IOFBF, sizeof(sOutBuffer));
    /* SDL's checks of the objects passed to it: NULL checks only. The full check looks each object up in a
     * global table behind a read-write lock, whose unlock is a system call on Horizon: 11% of the game's
     * thread went to it, the game asking every controller's buttons each frame (SDL 3.4's hint; env.txt can
     * set it back to 2) */
    setenv("SDL_INVALID_PARAM_CHECKS", "1", 0);
    sqliteVfs();
    clearOldCaches();
    watchdogStart();
    portSwitchProfileStart(sMainThread != NULL ? sMainThread->handle : INVALID_HANDLE);
    {
        u64 total = 0;
        const AppletType type = appletGetAppletType();
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        printf("[switch] %s, %llu MiB, %s%s\n",
               type == AppletType_Application || type == AppletType_SystemApplication ? "title takeover" : "applet mode",
               (unsigned long long)(total >> 20), appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld",
               sNxlink ? ", nxlink" : "");
        if (type != AppletType_Application && type != AppletType_SystemApplication &&
            getenv("TTYD_SWITCH_APPLET") == NULL) {
            refuseAppletMode();
            return 0;
        }
    }
    /* HOME > Close: an exit request (SDL's quit, so quick resume and the settings are saved) instead of the
     * process just ending */
    if (R_SUCCEEDED(appletLockExit())) {
        sExitLocked = 1;
    }
    /* (the screen stays on while the game runs, as a game's does) */
    appletSetMediaPlaybackState(true);
    portSwitchClocksApply();
    atexit(portSwitchShutdown);
    fflush(stdout);
    return 1;
}

/* --- clocks --------------------------------------------------------------------------------------------------- */

typedef struct {
    PcvModuleId id;
    PcvModule legacy;
    u32 original; /* 0: not changed */
} Clock;

static Clock sClocks[] = {
    {PcvModuleId_CpuBus, PcvModule_CpuBus, 0},
    {PcvModuleId_GPU, PcvModule_GPU, 0},
    {PcvModuleId_EMC, PcvModule_EMC, 0},
};
enum { CLOCK_CPU, CLOCK_GPU, CLOCK_MEM };
static int sClockService = -1; /* 1 clkrst (8.0.0+), 0 pcv, -2 neither */

static int clockService(void) {
    if (sClockService == -1) {
        if (hosversionAtLeast(8, 0, 0)) {
            sClockService = R_SUCCEEDED(clkrstInitialize()) ? 1 : -2;
        } else {
            sClockService = R_SUCCEEDED(pcvInitialize()) ? 0 : -2;
        }
    }
    return sClockService;
}

static u32 getRate(Clock* c) {
    u32 hz = 0;
    if (clockService() == 1) {
        ClkrstSession s;
        if (R_SUCCEEDED(clkrstOpenSession(&s, c->id, 3))) {
            clkrstGetClockRate(&s, &hz);
            clkrstCloseSession(&s);
        }
    } else if (clockService() == 0) {
        pcvGetClockRate(c->legacy, &hz);
    }
    return hz;
}

static void setRate(Clock* c, u32 hz) {
    if (c->original == 0) {
        c->original = getRate(c);
        if (c->original == 0) {
            return;
        }
    }
    if (clockService() == 1) {
        ClkrstSession s;
        if (R_SUCCEEDED(clkrstOpenSession(&s, c->id, 3))) {
            clkrstSetClockRate(&s, hz);
            clkrstCloseSession(&s);
        }
    } else if (clockService() == 0) {
        pcvSetClockRate(c->legacy, hz);
    }
}

static int* clockProfile(void) {
    static int* sProfile;
    if (sProfile == NULL) {
        sProfile = portSettingsDeclare("switch_clocks", 1, 0, 2);
    }
    return sProfile;
}

void portSwitchClocksApply(void) {
    const int docked = portSwitchDocked();
    int profile = *clockProfile();
    const char* env = getenv("TTYD_SWITCH_CLOCKS");
    size_t i;
    if (env != NULL && env[0] >= '0' && env[0] <= '2') {
        profile = env[0] - '0';
    }
    if (clockService() < 0) {
        return;
    }
    if (profile == 0) {
        /* the system's own: what was there before */
        for (i = 0; i < sizeof(sClocks) / sizeof(sClocks[0]); i++) {
            if (sClocks[i].original != 0) {
                setRate(&sClocks[i], sClocks[i].original);
            }
        }
        printf("[switch] clocks: the system's\n");
        return;
    }
    /* the fastest the console runs its own games at (no overclock): the CPU's boost clock, the GPU's docked or
     * handheld top, the memory's top */
    setRate(&sClocks[CLOCK_CPU], 1785000000u);
    if (profile == 1) {
        setRate(&sClocks[CLOCK_GPU], docked ? 768000000u : 460800000u);
        setRate(&sClocks[CLOCK_MEM], 1600000000u);
    } else {
        /* (the CPU's only: the GPU and memory as the system had them) */
        for (i = CLOCK_GPU; i <= CLOCK_MEM; i++) {
            if (sClocks[i].original != 0) {
                setRate(&sClocks[i], sClocks[i].original);
            }
        }
    }
    printf("[switch] clocks: CPU %u MHz, GPU %u MHz, memory %u MHz (%s)\n", getRate(&sClocks[CLOCK_CPU]) / 1000000,
           getRate(&sClocks[CLOCK_GPU]) / 1000000, getRate(&sClocks[CLOCK_MEM]) / 1000000, docked ? "docked" : "handheld");
}

void portSwitchShutdown(void) {
    size_t i;
    for (i = 0; i < sizeof(sClocks) / sizeof(sClocks[0]); i++) {
        if (sClocks[i].original != 0) {
            setRate(&sClocks[i], sClocks[i].original);
            sClocks[i].original = 0;
        }
    }
    if (sClockService == 1) {
        clkrstExit();
    } else if (sClockService == 0) {
        pcvExit();
    }
    sClockService = -1;
    appletSetMediaPlaybackState(false);
    if (sExitLocked) {
        sExitLocked = 0;
        appletUnlockExit();
    }
    fflush(stdout);
}

/* --- docked and handheld -------------------------------------------------------------------------------------- */

int portSwitchDocked(void) {
    if (sDocked < 0) {
        sDocked = appletGetOperationMode() == AppletOperationMode_Console;
    }
    return sDocked;
}

/* the internal resolution kept for each mode (multiples of 480 lines; 0: the screen's own) */
static int* resolutionFor(int docked) {
    static int *sDockedRes, *sHandheldRes;
    if (sDockedRes == NULL) {
        sDockedRes = portSettingsDeclare("switch_res_docked", 2, 0, 4);
        sHandheldRes = portSettingsDeclare("switch_res_handheld", 1, 0, 4);
    }
    return docked ? sDockedRes : sHandheldRes;
}

static void applyModeResolution(void) {
    char text[8];
    snprintf(text, sizeof(text), "%d", *resolutionFor(portSwitchDocked()));
    portSettingsSetKey("resolution", text);
}

/* The watchdog: no frame for TTYD_SWITCH_WATCHDOG seconds (10 unless env.txt says; 0: off), paused time aside,
 * and every thread's place goes to the log (port/switch/threads_switch.c), once per stall: a hang names itself,
 * where on a computer a debugger would. The game is left as it is (HOME, Close still end it). */
static volatile u32 sPolls;
int portIsPaused(void);
void portSwitchThreadsReport(Handle mainThread);

static void watchdog(void* arg) {
    const int secs = (int)(intptr_t)arg;
    int idle = 0, reported = 0;
    for (;;) {
        const u32 polls = sPolls;
        svcSleepThread(1000000000ll);
        fflush(stdout); /* (the log's buffer, once a second: portSwitchStartup) */
        if (polls != sPolls || polls == 0 || portIsPaused()) {
            idle = 0;
            reported = 0;
            continue;
        }
        if (++idle >= secs && !reported) {
            reported = 1;
            printf("[threads] no frame for %d s (frame %u): where every thread is\n", secs, (unsigned)polls);
            portSwitchThreadsReport(sMainThread != NULL ? sMainThread->handle : INVALID_HANDLE);
            printf("[threads] (the report's end; the game left running)\n");
            fflush(stdout);
        }
    }
}

static void watchdogStart(void) {
    static Thread thread;
    const char* v = getenv("TTYD_SWITCH_WATCHDOG");
    const int secs = v != NULL ? atoi(v) : 10;
    if (secs <= 0) {
        /* (off: the thread still runs, for the log's flush, but never reports) */
        if (R_SUCCEEDED(threadCreate(&thread, watchdog, (void*)(intptr_t)0x7FFFFFFF, NULL, 0x10000, 0x2A, 2))) {
            threadStart(&thread);
        }
        return;
    }
    /* (above the game's priority, on core 2: it sleeps but for a moment each second) */
    if (R_SUCCEEDED(threadCreate(&thread, watchdog, (void*)(intptr_t)secs, NULL, 0x10000, 0x2A, 2))) {
        threadStart(&thread);
    }
}

int portSwitchPoll(void) {
    static unsigned sFrame;
    sPolls++;
    static int sProfile = -1, sRes = -1;
    int docked;
    if (++sFrame % 30 != 0) {
        return 0;
    }
    docked = appletGetOperationMode() == AppletOperationMode_Console;
    if (docked == portSwitchDocked()) {
        /* (the settings page's Console clocks, or this mode's resolution, changed) */
        if (sProfile >= 0 && sProfile != *clockProfile()) {
            portSwitchClocksApply();
        }
        if (sRes >= 0 && sRes != *resolutionFor(docked)) {
            applyModeResolution();
            portSettingsApply();
        }
        sProfile = *clockProfile();
        sRes = *resolutionFor(docked);
        return 0;
    }
    sDocked = docked;
    printf("[switch] %s\n", docked ? "docked" : "handheld");
    portSwitchClocksApply();
    applyModeResolution();
    portSettingsApply();
    sProfile = *clockProfile();
    sRes = *resolutionFor(docked);
    fflush(stdout);
    return 1;
}

void portSwitchPreset(void) {
    static const struct {
        const char* key;
        int value;
    } kPreset[] = {
        /* what costs the Tegra X1 most for least: off (each can go back on in Graphics) */
        {"msaa", 0},          {"supersample", 0},   {"post_filter", 0}, {"aniso", 2},
        {"texture_upscale", 0}, {"bloom", 0},       {"hdr", 0},         {"rt_lighting", 0},
        {"paper_shadows", 0}, {"paper_edges", 0},   {"paper_physics", 0}, {"rewind", 0},
        /* 16:9 like the screen, the sides filled */
        {"widescreen", 1},    {"side_bars", 0},
        /* vsync (the console's only present mode); Battery saver "On battery": drawn at 30 frames a second in
         * handheld mode (the game still runs at 60), all 60 docked */
        {"vsync", 1},         {"battery_saver", 1},
        /* shaders built in the background rather than holding the frame (a new room's first seconds) */
        {"no_pop_in", 0},
    };
    char text[16];
    size_t i;
    for (i = 0; i < sizeof(kPreset) / sizeof(kPreset[0]); i++) {
        snprintf(text, sizeof(text), "%d", kPreset[i].value);
        portSettingsSetKey(kPreset[i].key, text);
    }
    portSettingsSetKey("framerate", "60"); /* no in-between frames: the screen is 60 Hz */
    portSettingsSetKey("switch_clocks", "1");
    applyModeResolution();
    printf("[switch] the Switch preset: %s, %dx inside\n", portSwitchDocked() ? "docked" : "handheld",
           *resolutionFor(portSwitchDocked()));
}

/* --- memory --------------------------------------------------------------------------------------------------- */

unsigned long portSwitchReadHost(unsigned long long p, unsigned char* out, unsigned long n) {
    unsigned long got = 0;
    while (got < n) {
        MemoryInfo info;
        u32 page = 0;
        const u64 at = p + got;
        u64 end;
        unsigned long chunk;
        if (R_FAILED(svcQueryMemory(&info, &page, at)) || info.type == MemType_Unmapped ||
            (info.perm & Perm_R) == 0 || (info.attr & MemAttr_IsUncached) != 0) {
            break;
        }
        end = info.addr + info.size;
        chunk = (unsigned long)(end - at < n - got ? end - at : n - got);
        memcpy(out + got, (const void*)(uintptr_t)at, chunk);
        got += chunk;
    }
    return got;
}

/* --- randomness ----------------------------------------------------------------------------------------------- */

void portSwitchRandom(void* out, unsigned long n) {
    randomGet(out, n);
}

/* Mbed TLS's entropy (built with MBEDTLS_ENTROPY_HARDWARE_ALT and MBEDTLS_NO_PLATFORM_ENTROPY on Switch,
 * cmake/Switch.cmake): the kernel's */
int mbedtls_hardware_poll(void* data, unsigned char* output, size_t len, size_t* olen) {
    (void)data;
    randomGet(output, len);
    *olen = len;
    return 0;
}

/* Mbed TLS's millisecond clock (MBEDTLS_PLATFORM_MS_TIME_ALT, cmake/Switch.cmake): newlib gives it no POSIX
 * version to find clock_gettime by */
int64_t mbedtls_ms_time(void) {
    return (int64_t)(armTicksToNs(armGetSystemTick()) / 1000000);
}

/* main on a stack of its own: the main thread the homebrew loader hands over has 1 MiB, and the game's loop (its
 * renderer, the decoders, SQLite) was written for a desktop's 8; on core 0, the game's, at the main thread's priority */
#define PORT_SWITCH_MAIN_STACK (8u * 1024u * 1024u)

int __real_main(int argc, char* argv[]);

static int sMainArgc;
static char** sMainArgv;
static int sMainResult;


/* exit() ends in libnx's __libnx_exit, which puts the loader's stack back and returns to it: from main's own thread
 * that would carry on the loader there, so it ends that thread instead, and the loader's thread, waiting on it,
 * finishes the exit (newlib's exit has already run the atexit handlers and flushed the files) */
/* who asked to exit: the caller chain by frame records, as offsets into the program (tools/switch's ctors.txt and the
 * build's map name them) */
static void logExitCallers(int rc) {
    u64 base = (u64)(uintptr_t)_start;
    u64 fp = (u64)(uintptr_t)__builtin_frame_address(0);
    int i;
    printf("[switch] exit(%d) on thread %p, called from:\n", rc, (void*)threadGetSelf());
    for (i = 0; i < 24 && fp != 0 && (fp & 7) == 0; i++) {
        u64 record[2];
        if (portSwitchReadHost(fp, (unsigned char*)record, sizeof(record)) != sizeof(record)) {
            break;
        }
        printf("[switch]   program+0x%llx\n", (unsigned long long)(record[1] - base));
        if (record[0] <= fp) {
            break;
        }
        fp = record[0];
    }
}

/* The end: the whole process, not a return to the homebrew loader. libnx's own exit returns to the loader, which
 * then runs the next program (the homebrew menu) in this same process: any of the game's threads still running
 * (the audio, the GPU's, the network's, the detached workers) ran on in the unloaded program and crashed, and
 * the system's socket service, whose transfer memory those threads still had in use, aborted with them and
 * took the console down (a 2162-0002 in bsdsocket). svcExitProcess stops every thread at once, and the system
 * closes the process's sessions as for any app's end. The console goes back to the HOME menu. (newlib's exit
 * has already run the atexit handlers, the clocks put back among them, and flushed the files.) */
void NX_NORETURN __libnx_exit(int rc) {
    if (rc != 0) {
        logExitCallers(rc);
    }
    if (sMainThread != NULL && threadGetSelf() == sMainThread) {
        sMainResult = rc;
        threadExit();
    }
    printf("[switch] the end (%d): the process, with its threads\n", rc);
    fflush(stdout);
    svcExitProcess();
}

static void mainThread(void* arg) {
    (void)arg;
    sMainResult = __real_main(sMainArgc, sMainArgv);
}

int __wrap_main(int argc, char* argv[]) {
    Thread thread;
    s32 priority = 0x2C;
    Result rc;
    sMainArgc = argc;
    sMainArgv = argv;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    rc = threadCreate(&thread, mainThread, NULL, NULL, PORT_SWITCH_MAIN_STACK, priority, 0);
    if (R_FAILED(rc)) {
        printf("[switch] no thread for main (0x%x): on the loader's stack\n", rc);
        return __real_main(argc, argv);
    }
    printf("[switch] main on its own thread, %u MiB of stack\n", PORT_SWITCH_MAIN_STACK >> 20);
    sMainThread = &thread;
    rc = threadStart(&thread);
    if (R_FAILED(rc)) {
        sMainThread = NULL;
        threadClose(&thread);
        printf("[switch] its thread didn't start (0x%x): on the loader's stack\n", rc);
        return __real_main(argc, argv);
    }
    threadWaitForExit(&thread);
    sMainThread = NULL;
    threadClose(&thread);
    return sMainResult; /* (into crt0's exit: here, on the loader's thread) */
}

/* the program's constructors, run here instead of in newlib's __libc_init_array (which runs the same arrays, the same
 * way): each logged by name before it runs, so a start-up that ends before main names the one it ended in. The names
 * are romfs:/ctors.txt, written at packing by tools/switch/ctors.py in the arrays' order. */
typedef void (*InitFunction)(void);
extern InitFunction __preinit_array_start[] __attribute__((visibility("hidden")));
extern InitFunction __preinit_array_end[] __attribute__((visibility("hidden")));
extern InitFunction __init_array_start[] __attribute__((visibility("hidden")));
extern InitFunction __init_array_end[] __attribute__((visibility("hidden")));
void _init(void) __attribute__((weak));

static char* sCtorNames;     /* ctors.txt, its lines split in place */
static char** sCtorLines;
static size_t sCtorLineCount;

static void loadCtorNames(void) {
    FILE* f = fopen("romfs:/ctors.txt", "rb");
    long size;
    size_t i, line = 0;
    if (f == NULL) {
        printf("[switch] no romfs:/ctors.txt: constructors by address only\n");
        return;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    sCtorNames = size > 0 ? (char*)malloc((size_t)size + 1) : NULL;
    if (sCtorNames == NULL || fread(sCtorNames, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(sCtorNames);
        sCtorNames = NULL;
        return;
    }
    fclose(f);
    sCtorNames[size] = '\0';
    for (i = 0; i < (size_t)size; i++) {
        sCtorLineCount += sCtorNames[i] == '\n';
    }
    sCtorLines = (char**)calloc(sCtorLineCount + 1, sizeof(char*));
    if (sCtorLines == NULL) {
        sCtorLineCount = 0;
        return;
    }
    sCtorLines[line++] = sCtorNames;
    for (i = 0; i < (size_t)size && line < sCtorLineCount; i++) {
        if (sCtorNames[i] == '\n') {
            sCtorNames[i] = '\0';
            sCtorLines[line++] = &sCtorNames[i + 1];
        }
    }
    if (size > 0 && sCtorNames[size - 1] == '\n') {
        sCtorNames[size - 1] = '\0';
    }
}

/* the name ctors.txt gives entry <index> (its line "<offset> <name>"), if its offset is this function's */
static const char* ctorName(size_t index, u64 offset) {
    char* end;
    unsigned long long listed;
    if (index >= sCtorLineCount) {
        return "?";
    }
    listed = strtoull(sCtorLines[index], &end, 16);
    if (listed != offset || *end != ' ') {
        return "? (ctors.txt is another build's)";
    }
    return end + 1;
}

static int sCtorLog; /* ($TTYD_SWITCH_CTORS=1 in env.txt: each constructor named as it runs) */

static void runCtors(InitFunction* start, InitFunction* end, size_t* index, size_t total) {
    const u64 base = (u64)(uintptr_t)_start;
    InitFunction* it;
    for (it = start; it != end; it++, (*index)++) {
        u64 offset = (u64)(uintptr_t)*it - base;
        if (sCtorLog) {
            printf("[ctor %zu/%zu] program+0x%llx %s\n", *index + 1, total, (unsigned long long)offset,
                   ctorName(*index, offset));
        }
        (*it)();
    }
}

void __wrap___libc_init_array(void) {
    size_t preinit = (size_t)(__preinit_array_end - __preinit_array_start);
    size_t init = (size_t)(__init_array_end - __init_array_start);
    size_t index = 0;
    const char* log = getenv("TTYD_SWITCH_CTORS");
    sCtorLog = log != NULL && log[0] == '1';
    if (sCtorLog) {
        loadCtorNames();
    }
    printf("[switch] %zu constructors\n", preinit + init);
    runCtors(__preinit_array_start, __preinit_array_end, &index, preinit + init);
    if (_init != NULL) {
        printf("[switch] _init\n");
        _init();
    }
    runCtors(__init_array_start, __init_array_end, &index, preinit + init);
    printf("[switch] constructors done\n");
    free(sCtorLines);
    free(sCtorNames);
    sCtorLines = NULL;
    sCtorNames = NULL;
    sCtorLineCount = 0;
}
