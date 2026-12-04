/* Nintendo Switch: start-up, the clocks, docked and handheld, and the first start's preset
 * (port/include/port/horizon.h; docs/SWITCH.md). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <sys/stat.h>

#include <switch.h>

#include "port/horizon.h"
#include "port/settings.h"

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
    makeDir("sdmc:/switch");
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
            /* (stderr into the same file, unbuffered: what a crash leaves is there) */
            if (freopen(PORT_SWITCH_DIR "/log.txt", "a", stderr) != NULL) {
                setvbuf(stderr, NULL, _IONBF, 0);
            }
        }
        socketInitializeDefault(); /* (online play, the relays, LiveSplit) */
    }
    romfsInit(); /* the symbol table (dl_switch.c: mods, and crash reports' names), the pipeline seed */
    printf("[switch] started; the C++ constructors next\n");
}

int portSwitchStartup(void) {
    printf("[switch] main\n");
    setvbuf(stdout, NULL, _IOLBF, 0);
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

int portSwitchPoll(void) {
    static unsigned sFrame;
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
static Thread* sMainThread;

void __appExit(void);
void NX_NORETURN __nx_exit(Result rc, LoaderReturnFn retaddr);

/* exit() ends in libnx's __libnx_exit, which puts the loader's stack back and returns to it: from main's own thread
 * that would carry on the loader there, so it ends that thread instead, and the loader's thread, waiting on it,
 * finishes the exit (newlib's exit has already run the atexit handlers and flushed the files) */
void NX_NORETURN __libnx_exit(int rc) {
    if (sMainThread != NULL && threadGetSelf() == sMainThread) {
        sMainResult = rc;
        threadExit();
    }
    __appExit();
    __nx_exit(0, envGetExitFuncPtr());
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
