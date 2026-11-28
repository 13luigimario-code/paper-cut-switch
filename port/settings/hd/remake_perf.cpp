// Remake look: quality tier and cost log (remake_perf.h).
#include "remake_perf.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <aurora/aurora.h>
#include <aurora/gfx.h>
#include <dolphin/gx.h>
#include <dolphin/gx/GXAurora.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include <os/proc.h>
#endif
#endif

#include "port/handheld.h"
#include "port/remake_look.h"
#include "port/remake_tiers.h"
#include "port/settings.h"
#include "port/thermal.h"

extern "C" int portRemakeMapsChosen(void); // remake_3d.cpp
extern "C" double portProcessCpuMs(void);  // cpu_time_pc.c

namespace rperf {
namespace {

int sTier = -1;
bool sMemTight = false; // (setMemoryTight: sticky for the session)

// a phone, or a desktop measuring with a phone's caps ($TTYD_REMAKE_PHONE=1: the tiers' phone rows and the phone's
// resolution; =0: a phone as a desktop)
bool phone() {
  static const bool v = [] {
    if (const char* e = std::getenv("TTYD_REMAKE_PHONE"); e != nullptr && e[0] != '\0') {
      return e[0] != '0';
    }
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    return true;
#else
    return false;
#endif
  }();
  return v;
}

void tierCheck();

// the setting (0 Auto, 1 High, 2 Balanced, 3 Light), or the test override, to the tier
int readTier() {
  static int* setting = portSettingsDeclare("remake_quality", 0, 0, 3);
  int v = setting != nullptr ? *setting : 0;
  if (const char* e = std::getenv("TTYD_REMAKE_QUALITY"); e != nullptr && e[0] != '\0') {
    v = std::strcmp(e, "high") == 0 ? 1 : std::strcmp(e, "balanced") == 0 ? 2 : std::strcmp(e, "light") == 0 ? 3
        : std::strcmp(e, "auto") == 0 ? 0 : std::clamp(std::atoi(e), 0, 3);
  }
  // (once memory ran short, Light for the rest of the session: no flip back and forth, each a reload)
  static bool sMemLight = false;
  if (v == 0) {
    sMemLight = sMemLight || memoryLeft() < (uint64_t(1536) << 20);
  }
  // the table (port/remake_tiers.h): Auto is High on a desktop, Balanced on a phone, Light on low memory; a hot
  // device's Auto one tier lighter (port/thermal.h)
  // A Steam Deck or a Linux handheld: Auto is Light, as with little memory (a tester's Deck ran the remake look at a
  // few frames a second on Auto, High there as on any computer; on a PC, Light took the remake rooms' frame from
  // about 120 ms to 60 ms of work)
  const bool handheldPc = portSteamDeck() != 0 || portHandheld() != 0;
  return portRemakeTierPick(v, phone() ? 1 : 0, portLowMemoryGfx() || handheldPc, sMemLight ? 1 : 0,
                            portThermalStep());
}

using Clock = std::chrono::steady_clock;

struct Window {
  uint64_t c[kCounters]{};
  double texUs = 0, modelUs = 0, roomUs = 0;
  double texWorst = 0, modelWorst = 0;
  std::string texName, modelName, roomName;
  void clear() { *this = Window{}; }
};

Window sFrame, sSecond;
std::string sRoom = "-";
Clock::time_point sLast{}, sSecondStart{};
unsigned sFrames = 0, sSlow = 0;
double sSum = 0, sWorst = 0, sAvg = 0, sDrawModel = 0, sDrawMap = 0;
uint32_t sPipesWas = 0, sPipesSecond = 0;
uint64_t sFramesSeen = 0;

void note(double us, const char* name, double& total, double& worst, std::string& worstName) {
  total += us;
  if (us > worst) {
    worst = us;
    worstName = name != nullptr ? name : "?";
  }
}

} // namespace

uint64_t memoryLeft() {
  if (const char* e = std::getenv("TTYD_REMAKE_MEMLEFT"); e != nullptr && e[0] != '\0') {
    return uint64_t(std::strtoull(e, nullptr, 10)) << 20;
  }
#if defined(__APPLE__) && TARGET_OS_IPHONE
  if (__builtin_available(iOS 13.0, *)) {
    return uint64_t(os_proc_available_memory());
  }
  return UINT64_MAX;
#elif defined(__ANDROID__) || defined(__linux__)
  FILE* f = std::fopen("/proc/meminfo", "r");
  if (f == nullptr) {
    return UINT64_MAX;
  }
  char line[128];
  uint64_t kb = 0;
  bool found = false;
  while (std::fgets(line, sizeof(line), f) != nullptr) {
    if (std::sscanf(line, "MemAvailable: %llu kB", reinterpret_cast<unsigned long long*>(&kb)) == 1) {
      found = true;
      break;
    }
  }
  std::fclose(f);
  return found ? kb << 10 : UINT64_MAX;
#else
  return UINT64_MAX;
#endif
}

bool memoryShort() { return memoryLeft() < (uint64_t(700) << 20); }

int tier() {
  if (sTier < 0) {
    sTier = readTier();
    tierCheck();
  }
  return sTier;
}

namespace {
int sRoomLight = -1, sRoomShadows = 2; // (latched once a room: tierRefresh)
} // namespace

bool tierRefresh() {
  const int was = sTier;
  sTier = readTier();
  if (was != sTier && on()) {
    std::printf("[remakeperf] quality %s\n", tierName(sTier));
    std::fflush(stdout);
  }
  // the rooms' lighting and shadows (Remake rooms, remake_look.h), latched here so a room keeps one way all through
  const int lightWas = sRoomLight, shadowsWas = sRoomShadows;
  sRoomLight = portRemakeRoomLight();
  sRoomShadows = portRemakeLookPart(PORT_RM_SHADOWS);
  if (lightWas != sRoomLight || shadowsWas != sRoomShadows) {
    std::printf("[remakeperf] room lighting %s, shadows %s\n",
                sRoomLight == 0 ? "full" : sRoomLight == 1 ? "lighter" : "off",
                sRoomShadows >= 2 ? "all" : sRoomShadows == 1 ? "characters" : "none");
    std::fflush(stdout);
  }
  return (was >= 0 && was != sTier) || (lightWas >= 0 && lightWas != sRoomLight);
}

int roomLight() { return sRoomLight < 0 ? portRemakeRoomLight() : sRoomLight; }
int roomShadows() { return sRoomLight < 0 ? portRemakeLookPart(PORT_RM_SHADOWS) : sRoomShadows; }
int roomTier() { return roomLight() >= 1 ? 2 : tier(); }

const char* tierName(int t) { return portRemakeTierName(t); }

bool phoneRows() { return phone(); }

int texCap() {
  static const int forced = [] {
    const char* e = std::getenv("TTYD_REMAKE_TEXCAP"); // (tests: any power of two)
    return e != nullptr ? std::atoi(e) : 0;
  }();
  if (forced >= 16) {
    return forced;
  }
  if (sMemTight) {
    return 128;
  }
  PortRemakeTierPlan plan;
  portRemakeTierPlan(tier(), phone() ? 1 : 0, &plan);
  return plan.texCap;
}

void setMemoryTight() {
  if (!sMemTight) {
    sMemTight = true;
    std::printf("[remakeperf] little memory left: remake textures at 128 for the rest of the session\n");
    std::fflush(stdout);
  }
}

bool on() {
  static const bool v = [] {
    const char* e = std::getenv("TTYD_REMAKE_PERF");
    return e != nullptr && e[0] != '\0' && e[0] != '0';
  }();
  return v;
}

void add(Counter c, uint64_t n) {
  sFrame.c[c] += n;
}

void texTime(double us, const char* name) { note(us, name, sFrame.texUs, sFrame.texWorst, sFrame.texName); }
void modelTime(double us, const char* name) {
  note(us, name, sFrame.modelUs, sFrame.modelWorst, sFrame.modelName);
}
void roomTime(double us, const char* name) {
  sFrame.roomUs += us;
  sFrame.roomName = name != nullptr ? name : "?";
}
void setRoom(const char* name) { sRoom = name != nullptr && name[0] != '\0' ? name : "-"; }

void frame(double modelUs, double mapUs) {
  if (!on()) {
    sFrame.clear();
    return;
  }
  const Clock::time_point now = Clock::now();
  const AuroraStats* a = aurora_get_stats();
  const uint32_t pipes = a != nullptr ? a->createdPipelines : 0;
  const uint32_t newPipes = pipes >= sPipesWas ? pipes - sPipesWas : 0;
  sPipesWas = pipes;
  if (sLast.time_since_epoch().count() == 0) {
    sLast = sSecondStart = now;
    sFrame.clear();
    return;
  }
  const double ms = std::chrono::duration<double, std::milli>(now - sLast).count();
  sLast = now;
  sFramesSeen++;
  // a spike: much slower than the frames before it (their running average), and slow enough to be felt
  if (sFramesSeen > 30 && ms > std::max(25.0, sAvg * 1.6)) {
    char tex[200] = "", mdl[200] = "", room[160] = "";
    if (sFrame.c[kTexDecoded] > 0) {
      std::snprintf(tex, sizeof(tex), ", textures %llu decoded in %.1f ms (slowest %s %.1f ms, %llu KB)",
                    (unsigned long long)sFrame.c[kTexDecoded], sFrame.texUs / 1000.0, sFrame.texName.c_str(),
                    sFrame.texWorst / 1000.0, (unsigned long long)(sFrame.c[kTexBytes] >> 10));
    }
    if (sFrame.c[kModelLoads] > 0) {
      std::snprintf(mdl, sizeof(mdl), ", models %llu loaded in %.1f ms (slowest %s %.1f ms; %llu texture files read)",
                    (unsigned long long)sFrame.c[kModelLoads], sFrame.modelUs / 1000.0, sFrame.modelName.c_str(),
                    sFrame.modelWorst / 1000.0, (unsigned long long)sFrame.c[kBntxReads]);
    }
    if (sFrame.roomUs > 0) {
      std::snprintf(room, sizeof(room), ", room %s loaded in %.1f ms", sFrame.roomName.c_str(), sFrame.roomUs / 1000.0);
    }
    std::printf("[remakeperf] spike %.1f ms (running %.1f) in %s: remake draw %.1f ms (room %.1f, models %.1f), "
                "aurora draws %u, new pipelines %u (queued %u), upload %u KB%s%s%s\n",
                ms, sAvg, sRoom.c_str(), (modelUs + mapUs) / 1000.0, mapUs / 1000.0, modelUs / 1000.0,
                a != nullptr ? a->drawCallCount : 0, newPipes, a != nullptr ? a->queuedPipelines : 0,
                a != nullptr ? a->lastTextureUploadSize >> 10 : 0, tex, mdl, room);
    std::fflush(stdout);
    sSlow++;
  }
  sAvg = sAvg == 0 ? ms : sAvg * 0.95 + ms * 0.05;
  sFrames++;
  sSum += ms;
  sWorst = std::max(sWorst, ms);
  sDrawModel += modelUs;
  sDrawMap += mapUs;
  sPipesSecond += newPipes;
  for (int i = 0; i < kCounters; i++) {
    sSecond.c[i] += sFrame.c[i];
  }
  sSecond.texUs += sFrame.texUs;
  sSecond.modelUs += sFrame.modelUs;
  sSecond.roomUs += sFrame.roomUs;
  const uint64_t draws = sFrame.c[kDraws], tris = sFrame.c[kTris];
  sFrame.clear();
  if (std::chrono::duration<double>(now - sSecondStart).count() < 1.0) {
    return;
  }
  AuroraResourceStats r{};
  if (aurora_get_backend() != BACKEND_AUTO) {
    AuroraGetResourceStats(&r);
  }
  const double n = sFrames > 0 ? double(sFrames) : 1.0;
  // (the process's CPU time a frame: what the frame costs this machine, whatever else runs on it)
  static double cpuWas = portProcessCpuMs();
  const double cpuNow = portProcessCpuMs(), cpuFrame = (cpuNow - cpuWas) / n;
  cpuWas = cpuNow;
  std::printf("[remakeperf] second in %s, quality %s: %u frames, %.1f ms avg, worst %.1f, %u spikes, cpu %.1f ms a "
              "frame | remake draw "
              "%.2f ms (room %.2f, models %.2f), last frame %llu shapes %llu k tris | decoded %llu textures (%.1f ms, "
              "%llu MB), %llu shared; %llu models (%.1f ms), %llu texture files read, %llu shared; room load %.1f ms | "
              "aurora draws %u, new pipelines %u (queued %u), uploads %u, textures %u (%llu MB), content %llu MB\n",
              sRoom.c_str(), tierName(tier()), sFrames, sSum / n, sWorst, sSlow, cpuFrame,
              (sDrawModel + sDrawMap) / n / 1000.0,
              sDrawMap / n / 1000.0, sDrawModel / n / 1000.0, (unsigned long long)draws,
              (unsigned long long)(tris / 1000), (unsigned long long)sSecond.c[kTexDecoded], sSecond.texUs / 1000.0,
              (unsigned long long)(sSecond.c[kTexBytes] >> 20), (unsigned long long)sSecond.c[kTexShared],
              (unsigned long long)sSecond.c[kModelLoads], sSecond.modelUs / 1000.0,
              (unsigned long long)sSecond.c[kBntxReads], (unsigned long long)sSecond.c[kBntxShared],
              sSecond.roomUs / 1000.0, a != nullptr ? a->drawCallCount : 0, sPipesSecond,
              a != nullptr ? a->queuedPipelines : 0, r.textureUploads, r.textures,
              (unsigned long long)(r.textureBytes >> 20), (unsigned long long)(r.contentBytes >> 20));
  std::fflush(stdout);
  sSecond.clear();
  sSecondStart = now;
  sFrames = sSlow = 0;
  sSum = sWorst = sDrawModel = sDrawMap = 0;
  sPipesSecond = 0;
}

namespace {

// the post pass's and bloom's work in a frame of w x h pixels at a tier: texture fetches per frame (millions). The
// contact shade: its rays plus 5 depth loads per pixel; the rim its taps; the background blur its taps on about a
// third of the pixels; bloom a full-frame pass per tap (18 or 7)
double frameMtaps(const PortRemakeTierPlan& p, double w, double h) {
  const double px = w * h;
  const double post = px * (p.aoSamples + 5 + p.rimTaps + 1) + px / 3.0 * p.dofTaps;
  const double bloom = px * (p.bloomRadius > 2.0f ? 18 : 7);
  const double sun = px * (p.sunTaps * 4 + 5); // (each tap a 2x2 compare, and the depth around for the normal)
  return (post + bloom + sun) / 1e6;
}

// $TTYD_REMAKE_TIERCHECK=1: the tiers' table as this build has it, once, at the first tier read: the Auto pick for
// each device, memory and heat, then each tier's parts (all drawn at every tier), costs, and a frame's work at
// the phone's and a desktop's size; tests/port/remake_tier_test.c asserts the same table
void tierCheck() {
  static bool done = false;
  const char* e = std::getenv("TTYD_REMAKE_TIERCHECK");
  if (done || e == nullptr || e[0] != '1') {
    return;
  }
  done = true;
  for (int ph = 0; ph < 2; ph++) {
    for (int mem = 0; mem < 2; mem++) {
      for (int th = 0; th <= 2; th++) {
        std::printf("[tiercheck] auto %s %s heat %d: %s\n", ph ? "phone" : "desktop", mem ? "low memory" : "memory ok",
                    th, portRemakeTierName(portRemakeTierPick(0, ph, 0, mem, th)));
      }
    }
  }
  for (int t = 0; t <= 2; t++) {
    for (int ph = 0; ph < 2; ph++) {
      PortRemakeTierPlan p;
      portRemakeTierPlan(t, ph, &p);
      // a 2622x1206 iPhone at the tier's resolution (Auto), or a 1920x1080 desktop
      const float res = ph ? portRemakePhoneResolution(0, t, 0, 1206.0f) : 0.0f;
      const double h = ph ? (res > 0 ? res * 480.0 : 1206.0) : 1080.0, w = ph ? h * 2622.0 / 1206.0 : 1920.0;
      std::printf("[tiercheck] %s %s: parts textures %d shade %d rim %d grading %d blur %d bloom %d fx %d sun %d | "
                  "textures %d aniso %d lamps %d | shade %d rays, blur %d taps, rim %d taps, bloom %.1f, sun map %d "
                  "x%d %d taps | resolution %.2f (%.0fx%.0f) | %.1f M fetches a frame\n",
                  portRemakeTierName(t), ph ? "phone" : "desktop", p.textures, p.contactShade, p.rim, p.grading,
                  p.backgroundBlur, p.bloom, p.ambientFx, p.sunShadow, p.texCap, p.aniso, p.lampCap, p.aoSamples,
                  p.dofTaps, p.rimTaps, p.bloomRadius, p.sunMap, p.sunCascades, p.sunTaps, res, w, h,
                  frameMtaps(p, w, h));
    }
  }
  std::fflush(stdout);
}

} // namespace

} // namespace rperf

extern "C" int portRemakeQualityTier(void) { return rperf::tier(); }

// remaster_aurora.c: the remake look's post pass at the room's tier (its samples per pixel)
extern "C" void portRemakePostSamples(int* aoSamples, int* dofTaps, int* rimTaps) {
  PortRemakeTierPlan p;
  portRemakeTierPlan(rperf::tier(), rperf::phone() ? 1 : 0, &p);
  *aoSamples = p.aoSamples;
  *dofTaps = p.dofTaps;
  *rimTaps = p.rimTaps;
}

// room_lamps.cpp: the lamps lit at once at the room's tier
extern "C" int portRemakeLampCap(void) {
  PortRemakeTierPlan p;
  portRemakeTierPlan(rperf::tier(), rperf::phone() ? 1 : 0, &p);
  return p.lampCap;
}

// settings_aurora.c: a phone's internal resolution with the remake on (port/remake_tiers.h), read when the settings
// apply (a change of setting, tier or heat): Auto resolution at most the tier's lines; a resolution picked by hand
// stays; $TTYD_REMAKE_PHONERES=0 the screen's own as before
extern "C" float portRemakeResolution(int resolution) {
  static const bool off = [] {
    const char* e = std::getenv("TTYD_REMAKE_PHONERES");
    return e != nullptr && e[0] == '0';
  }();
  if (off || resolution > 0 || !rperf::phone() || !portRemakeMapsChosen()) {
    return float(resolution);
  }
  const AuroraWindowSize size = aurora_get_window_size();
  const float lines = float(std::min(size.native_fb_width, size.native_fb_height));
  const int t = rperf::readTier();
  const float r = portRemakePhoneResolution(resolution, t, portThermalStep(), lines);
  static float sTold = -1.0f;
  if (r != sTold) {
    sTold = r;
    std::printf("[remakeperf] phone resolution %s: %.2f (%s, heat step %d, screen %.0f lines)\n",
                r > 0 ? "capped" : "the screen's own", r, rperf::tierName(t), portThermalStep(), lines);
    std::fflush(stdout);
  }
  return r;
}
