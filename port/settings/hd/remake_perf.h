// Remake look: its quality tier (Graphics > Remake look quality) and its cost log ($TTYD_REMAKE_PERF=1).
//
// The tier: Auto (0, the setting's default) picks Balanced on phones and High elsewhere, Light on low-memory
// graphics (portLowMemoryGfx); High keeps the remake's look as it is (textures to 1024, the remake's own bloom),
// Balanced caps textures at 512 and draws a lighter bloom, Light caps them at 256 and draws no remake bloom and at
// most two lamps. Read once per room: a change shows from the next room. $TTYD_REMAKE_QUALITY=auto|high|balanced|
// light overrides the setting (tests).
//
// The log: once a second a line of what the remake drew and loaded (draws, triangles, textures decoded and their
// time, models loaded, Aurora's draws, new pipelines and uploads), and a "spike" line for every frame much slower
// than the ones before it, with what happened in it (the hitches an average hides).
#pragma once

#include <cstdint>

extern "C" {
/* 0 High, 1 Balanced, 2 Light: the tier in use (Auto resolved) */
int portRemakeQualityTier(void);
}

namespace rperf {

int tier();
// read the setting again (portRemake3dRoomSet, once per room): true when the tier in use changed
bool tierRefresh();
const char* tierName(int t);
// Remake rooms' lighting as this room has it (portRemakeRoomLight, latched by tierRefresh once a room): 0 full,
// 1 lighter (Light's costs), 2 off (the room's base light); a change is a change of tier (every model again from
// the next room)
int roomLight();
// the sun's shadows as this room has them (PORT_RM_SHADOWS): 2 all, 1 the paper characters' only, 0 none
int roomShadows();
// the tier the room's lighting takes: Light with the lighting lighter, else tier()
int roomTier();
// the largest texture side the tier keeps (High 1024, Balanced 512, Light 256)
int texCap();
// the tiers' phone rows apply (a phone, or $TTYD_REMAKE_PHONE=1)
bool phoneRows();

bool on(); // $TTYD_REMAKE_PERF=1

// memory the system still gives the game (iOS: os_proc_available_memory; Android and Linux: MemAvailable), or
// UINT64_MAX where it isn't known. Auto picks Light under 1.5 GB; under 700 MB (memoryShort) the room stays the
// remake's (all or nothing) with its textures at 128 from then on (setMemoryTight; $TTYD_REMAKE_MEMGC=1: the
// GameCube room, as before). $TTYD_REMAKE_MEMLEFT=<MB> fakes it.
uint64_t memoryLeft();
bool memoryShort();
void setMemoryTight();

enum Counter {
  kDraws,       // remake shapes drawn
  kTris,        // their triangles
  kTexDecoded,  // textures decoded from the folder
  kTexBytes,    // their bytes kept for the GPU
  kTexShared,   // textures another model had already decoded (no decode)
  kModelLoads,  // models read
  kBntxReads,   // texture files read and unpacked
  kBntxShared,  // texture files another model had already read
  kCounters
};
void add(Counter c, uint64_t n);
// time spent (microseconds) on one texture decode / one model load / one room load, with its name (the slowest of
// the frame is named in a spike line)
void texTime(double us, const char* name);
void modelTime(double us, const char* name);
void roomTime(double us, const char* name);
void setRoom(const char* name);
// once a frame (portRemake3dFrame): the last frame's remake draw time (microseconds)
void frame(double modelUs, double mapUs);

} // namespace rperf
