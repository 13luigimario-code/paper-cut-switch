#ifndef PORT_HORIZON_H
#define PORT_HORIZON_H
/* Nintendo Switch (Horizon) homebrew: the platform's own pieces (port/switch, docs/SWITCH.md).
 *
 * Paper Cut runs there as an NRO started from the homebrew menu in title takeover (hold R while starting a
 * game), with the whole of the game's memory; from the album (applet mode, about 400 MiB) it says how to start
 * it and stops. Everything lives in sdmc:/switch/papercut/: settings and memory cards (saves/), disc images
 * (discs/), caches (cache/), mods, and log.txt (the last run's).
 *
 * The console is treated as a handheld (port/handheld.h): Vulkan (Mesa's NVK), the smaller graphics buffers,
 * full screen, and at the first start the Switch preset (portSwitchPreset). Docked and handheld differ: the
 * screen (1920x1080 or 1280x720), the internal resolution the preset picks for each, the GPU's clock, and
 * Battery saver's "On battery" meaning "in handheld mode". */
#ifdef __cplusplus
extern "C" {
#endif

/* where everything is kept: sdmc:/switch/papercut, named without the device (libnx's default, the SD card):
 * SQLite and std::filesystem take a path starting "sdmc:" for a relative one, and put the working folder before it */
#define PORT_SWITCH_DIR "/switch/papercut"

/* main_aurora.c, first thing: the log file, romfs, sockets, the applet check, the clocks. 0: stop (applet
 * mode was told and refused, or the SD card can't be written) */
int portSwitchStartup(void);
/* atexit: the clocks as they were */
void portSwitchShutdown(void);

/* 1 docked (on a TV), 0 handheld (or a Lite) */
int portSwitchDocked(void);
/* once a frame (vi_aurora.c): a dock or undock changes the window's size, the clocks and the preset's
 * resolution for that mode; 1 when it changed */
int portSwitchPoll(void);

/* the clock profile (setting switch_clocks): 0 the system's (as homebrew starts), 1 the fastest the console
 * runs official games at in this mode (the default: CPU 1785 MHz, GPU 460.8 MHz handheld / 768 MHz docked,
 * memory 1600 MHz), 2 the fastest CPU only */
void portSwitchClocksApply(void);

/* the first start's Switch preset (handheld_aurora.c's portHandheldPreset calls it on Switch), and the
 * resolution kept per mode afterwards (switch_res_docked, switch_res_handheld) */
void portSwitchPreset(void);

/* thread roles (threads_switch.c): which core and priority the calling thread gets */
enum {
    PORT_SWITCH_THREAD_GAME = 0,
    PORT_SWITCH_THREAD_RENDER = 1,
    PORT_SWITCH_THREAD_BACKGROUND = 2,
};
void portSwitchThreadRole(int role);

/* n random bytes from the kernel's entropy (no /dev/urandom on Horizon) */
void portSwitchRandom(void* out, unsigned long n);

/* up to n readable bytes at p, copied to out without faulting (low_address_pc.c): svcQueryMemory says which
 * pages are mapped and readable */
unsigned long portSwitchReadHost(unsigned long long p, unsigned char* out, unsigned long n);

#ifdef __cplusplus
}
#endif
#endif
