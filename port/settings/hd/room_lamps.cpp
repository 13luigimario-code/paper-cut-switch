// Remake maps, the room's lamps (room_lamps.h): our own reader and light. The lamp file is a BFRES holding scene
// animations, each a list of light animations; the layout below is the public BFRES format (scene and light
// animations, animation curves), confirmed by our own look at the player's files:
//   file: +0x98 the scene array, +0xA0 its dictionary (a dictionary's entry count at +4); offsets are from the file's
//         start, strings a u16 length and the bytes;
//   scene (0x60 bytes): +0x08 its name, +0x28 the light array, +0x30 its dictionary;
//   light (0x58 bytes): +0x04 flags, +0x08 name, +0x10 curves, +0x18 base values, +0x20 user data, +0x30 its kind's
//         name ("point", "spot"), +0x50 the user data count, +0x52 the curve count. Flags bit 2: looping; bits 9..15:
//         which base values are stored, in order (on, place, aim, distance falloff, angle falloff, colour, colour 2);
//   curve (0x30 bytes): +0x00 frames, +0x08 keys, +0x10 flags (frame type, key type, curve kind), +0x12 key count,
//         +0x14 the value it drives (a byte offset into the full value block), +0x18 start, +0x1C end frame, +0x20
//         scale, +0x24 offset;
//   user data (0x40 bytes): +0x00 name, +0x08 values, +0x10 count, +0x14 type (0 int, 1 float, 2 string). The
//         float list "LightParams" holds the lamp's strength, the start and end of its reach and its spot cone.
// What the lamps' x means where something else places them (a bone, a placed object) is our reading of the data:
// those lamps sit at x 0 or 1 with their other place values 0 (bones) or the room's (objects), and their curves drive
// that x up and down as torches flicker, so there it is a dimmer.
#include "room_lamps.h"
#include "room_set.h"

#include "remake_3d_stage.h"
#include "remake_tex.h"
#include "port/remake_names.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

extern "C" int portRemakeLampCap(void); // (remake_perf.cpp: the lamps lit at once at the room's tier)

#define RLLOG(...) (std::printf("[remake3d] " __VA_ARGS__), std::putchar('\n'), std::fflush(stdout))

namespace rlamp {

namespace {

constexpr uint64_t kLampSuffix = 0x4ee10c4282370a5full; // (the lamp file's suffix, by its key)
constexpr uint64_t kLevelUp = 0x5049dbcfb4193d38ull;    // (the battle's level-up spot file, by its key)
const char* const kBonePrefix = "Lct_";                 // (a lamp's bone, and a placed object's lamp, by this word)

// ours: the lamps' gain (brightOf)
const float kGain = [] {
  const char* e = std::getenv("TTYD_RL_LAMP"); // ($TTYD_RL_LAMP: tuning)
  return e != nullptr && e[0] >= '0' && e[0] <= '9' ? std::strtof(e, nullptr) : 0.35f;
}();
// ours: a spot's cone at least this wide (degrees, half angle): GX lights per vertex, and a narrow cone between the
// vertices of a big face lights nothing
constexpr float kMinCone = 12.0f;
constexpr int kMaxGx = 7;           // GX_LIGHT1..7 (GX_LIGHT0 is the sun)
constexpr float kFadeStep = 1.0f / 12.0f; // ours: a lamp eases in or out of the set over 12 frames (0.2 s)
constexpr float kPeakKeep = 0.97f;  // ours: the held rank falls 3% a frame, so a flicker's dips don't drop a lamp
constexpr float kStay = 1.25f;      // ours: a lit lamp keeps its place until another outranks it by a quarter

struct Rd {
  const std::vector<uint8_t>& d;
  bool ok(uint64_t o, size_t n) const { return o + n <= d.size(); }
  uint8_t u8(uint64_t o) const { return ok(o, 1) ? d[o] : 0; }
  uint16_t u16(uint64_t o) const { return ok(o, 2) ? uint16_t(d[o] | d[o + 1] << 8) : 0; }
  uint32_t u32(uint64_t o) const { return ok(o, 4) ? uint32_t(u16(o)) | uint32_t(u16(o + 2)) << 16 : 0; }
  uint64_t u64(uint64_t o) const { return ok(o, 8) ? uint64_t(u32(o)) | uint64_t(u32(o + 4)) << 32 : 0; }
  float f32(uint64_t o) const {
    const uint32_t v = u32(o);
    float f;
    std::memcpy(&f, &v, 4);
    return std::isfinite(f) ? f : 0.0f;
  }
  std::string str(uint64_t o) const {
    if (o == 0 || !ok(o, 2)) {
      return {};
    }
    const uint16_t n = u16(o);
    return ok(o + 2, n) ? std::string(reinterpret_cast<const char*>(d.data() + o + 2), n) : std::string();
  }
  uint32_t dictCount(uint64_t o) const { return o == 0 ? 0 : u32(o + 4); }
};

// the value block a light animates (float slots): 0 on, 1-3 place, 4-6 aim, 7-8 distance, 9-10 angle, 11-13 colour,
// 14-16 colour 2
constexpr int kSlots = 17;
constexpr int kPlace = 1, kAim = 4, kColour = 11;
const int kGroup[7][2] = {{0, 1}, {1, 3}, {4, 3}, {7, 2}, {9, 2}, {11, 3}, {14, 3}};

struct Curve {
  int slot = 0, per = 1;
  float start = 0, end = 0;
  std::vector<float> frames, keys;
  float at(float f, bool loop) const {
    const size_t n = frames.size();
    if (n == 0) {
      return 0.0f;
    }
    if (loop && end > start) {
      f = start + std::fmod(std::fmod(f - start, end - start) + (end - start), end - start);
    }
    size_t i = 0;
    if (f <= frames[0]) {
      f = frames[0];
    } else if (f >= frames[n - 1]) {
      i = n - 1;
      f = frames[n - 1];
    } else {
      while (i + 1 < n && frames[i + 1] <= f) {
        i++;
      }
    }
    const float* c = &keys[i * size_t(per)];
    if (per == 1) {
      return c[0];
    }
    const float span = i + 1 < n ? frames[i + 1] - frames[i] : 0.0f;
    const float t = span > 0.0f ? (f - frames[i]) / span : 0.0f;
    return per == 2 ? c[0] + c[1] * t : c[0] + t * (c[1] + t * (c[2] + t * c[3])); // (Hermite, in power form)
  }
};

struct Lamp {
  std::string name;
  bool spot = false, loop = false;
  float base[kSlots] = {};
  float strength = 1.0f, start = 0.0f, end = 10.0f, cone = 30.0f;
  std::vector<Curve> curves;
  // placed by a bone or an object (the dimmer is then its x)
  bool byBone = false, byHost = false;
  float bone[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  float hostX = 0.0f;
  // this frame, the GameCube world
  float val[kSlots] = {};
  float pos[3] = {}, dir[3] = {0, -1, 0}, rgb[3] = {}, bright = 0.0f, reach = 1.0f;
  // the stable choice
  float rank = 0.0f, fade = 0.0f;
  bool chosen = false;
};

std::string sRoom, sRoot;
std::vector<Lamp> sAll;
uint32_t sMask = 0;
bool sAny = false;
// the level-up spot (a battle's): its offset from where it aims, in the theatre's units, and its colour and strength
bool sLvRead = false, sLvHave = false, sLvNow = false;
float sLvOff[3] = {0, 12, 0}, sLvRgb[3] = {1, 1, 1}, sLvStrength = 3.0f, sLvCone = 20.0f;
std::deque<unsigned> sChanges; // (frames of the set's changes, the last 10 s)
unsigned sFrame = 0;

bool envOn(const char* k) {
  const char* e = std::getenv(k);
  return e != nullptr && e[0] == '1';
}

std::string suffixIn(const fs::path& dir) {
  static std::map<std::string, std::string> found;
  if (const auto it = found.find(dir.string()); it != found.end()) {
    return it->second;
  }
  std::string hit;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    std::string n = e.path().filename().string();
    if (n.size() < 5 || n.compare(n.size() - 4, 4, ".zst") != 0) {
      continue;
    }
    n.resize(n.size() - 4);
    const size_t dot = n.find('.');
    if (dot != std::string::npos && rtNameHash(n.c_str() + dot + 1, n.size() - dot - 1) == kLampSuffix) {
      hit = n.substr(dot); // (".<suffix>")
      break;
    }
  }
  found[dir.string()] = hit;
  return hit;
}

// the lights of one scene (`want`: its name; empty: by the rules in room_lamps.h)
void readScenes(const std::vector<uint8_t>& bytes, const std::string& state, std::vector<Lamp>& out,
                std::string& chosen) {
  const Rd r{bytes};
  if (!r.ok(0, 0xA8) || std::memcmp(bytes.data(), "FRES", 4) != 0) {
    return;
  }
  const uint64_t arr = r.u64(0x98);
  const uint32_t n = std::min<uint32_t>(r.dictCount(r.u64(0xA0)), 256);
  std::vector<std::string> names;
  for (uint32_t i = 0; i < n; i++) {
    const uint64_t s = arr + uint64_t(i) * 0x60;
    names.push_back(r.ok(s, 4) && std::memcmp(bytes.data() + s, "FSCN", 4) == 0 ? r.str(r.u64(s + 8)) : std::string());
  }
  int pick = -1;
  if (const char* e = std::getenv("TTYD_REMAKE_LAMPSCENE"); e != nullptr && e[0] != '\0') {
    for (uint32_t i = 0; i < n && pick < 0; i++) {
      pick = names[i] == e ? int(i) : -1;
    }
    if (pick < 0 && e[0] >= '0' && e[0] <= '9' && std::atoi(e) < int(n)) {
      pick = std::atoi(e);
    }
  }
  if (pick < 0 && !state.empty()) {
    const std::string tail = "_" + state;
    for (uint32_t i = 0; i < n && pick < 0; i++) {
      const std::string& s = names[i];
      pick = s.size() > tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0 ? int(i) : -1;
    }
  }
  for (uint32_t i = 0; i < n && pick < 0; i++) {
    std::string low = names[i];
    std::transform(low.begin(), low.end(), low.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
    pick = !names[i].empty() && low.find("off") == std::string::npos ? int(i) : -1;
  }
  if (pick < 0) {
    return;
  }
  chosen = names[size_t(pick)];
  const uint64_t sc = arr + uint64_t(pick) * 0x60;
  const uint64_t la = r.u64(sc + 0x28);
  const uint32_t nl = std::min<uint32_t>(r.dictCount(r.u64(sc + 0x30)), 4096);
  for (uint32_t j = 0; j < nl; j++) {
    const uint64_t L = la + uint64_t(j) * 0x58;
    if (!r.ok(L, 0x58) || std::memcmp(bytes.data() + L, "FLIT", 4) != 0) {
      continue;
    }
    Lamp l;
    const uint16_t fl = r.u16(L + 4);
    l.loop = (fl & 4) != 0;
    l.name = r.str(r.u64(L + 8));
    l.spot = r.str(r.u64(L + 0x30)) == "spot";
    l.base[0] = 1.0f;
    l.base[11] = l.base[12] = l.base[13] = 1.0f;
    uint64_t b = r.u64(L + 0x18);
    for (int g = 0; g < 7; g++) {
      if ((fl & (1u << (9 + g))) == 0) {
        continue;
      }
      for (int q = 0; q < kGroup[g][1]; q++, b += 4) {
        l.base[kGroup[g][0] + q] = g == 0 ? float(r.u32(b)) : r.f32(b);
      }
    }
    // the user data: the lamp's strength, reach and cone
    const uint64_t ud = r.u64(L + 0x20);
    for (uint32_t q = 0; q < r.u16(L + 0x50) && q < 32; q++) {
      const uint64_t U = ud + uint64_t(q) * 0x40;
      if (r.str(r.u64(U)) != "LightParams" || r.u32(U + 0x14) != 1) {
        continue;
      }
      const uint64_t v = r.u64(U + 8);
      const uint32_t cnt = r.u32(U + 0x10);
      if (cnt >= 3) {
        l.strength = std::max(0.0f, r.f32(v));
        l.start = std::max(0.0f, r.f32(v + 4));
        l.end = std::max(l.start + 0.01f, r.f32(v + 8));
      }
      if (cnt >= 5) {
        l.cone = std::max(r.f32(v + 12), r.f32(v + 16));
      }
    }
    // the curves
    const uint64_t ca = r.u64(L + 0x10);
    for (int q = 0; q < r.u8(L + 0x52); q++) {
      const uint64_t C = ca + uint64_t(q) * 0x30;
      const uint16_t cf = r.u16(C + 0x10), nk = r.u16(C + 0x12);
      const uint32_t tgt = r.u32(C + 0x14);
      const int ft = cf & 3, kt = (cf >> 2) & 3, kind = (cf >> 4) & 7;
      if (nk == 0 || nk > 4096 || (tgt & 3) != 0 || tgt / 4 >= uint32_t(kSlots) || ft == 3 || kt == 3 || kind > 2) {
        continue;
      }
      Curve c;
      c.slot = int(tgt / 4);
      c.per = kind == 0 ? 4 : kind == 1 ? 2 : 1;
      c.start = r.f32(C + 0x18);
      c.end = r.f32(C + 0x1C);
      const float scale = r.f32(C + 0x20), offset = r.f32(C + 0x24);
      const uint64_t fa = r.u64(C), ka = r.u64(C + 8);
      for (uint32_t k = 0; k < nk; k++) {
        c.frames.push_back(ft == 0 ? r.f32(fa + 4 * k) : ft == 1 ? float(int16_t(r.u16(fa + 2 * k))) / 32.0f
                                                                  : float(r.u8(fa + k)));
      }
      for (uint32_t k = 0; k < uint32_t(nk) * uint32_t(c.per); k++) {
        float v = kt == 0 ? r.f32(ka + 4 * k) : kt == 1 ? float(int16_t(r.u16(ka + 2 * k))) : float(int8_t(r.u8(ka + k)));
        v *= scale;
        if (k % uint32_t(c.per) == 0) {
          v += offset;
        }
        c.keys.push_back(v);
      }
      l.curves.push_back(std::move(c));
    }
    std::copy(l.base, l.base + kSlots, l.val);
    out.push_back(std::move(l));
  }
}

float luma(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
// ours, against the approved stills: a lamp's strength 3 is full light, its brightness grows as the root of it
// (strength 5 is 1.3, 1 is 0.58); kGain scales it ($TTYD_RL_LAMP)
float brightOf(float strength) { return std::sqrt(std::max(strength, 0.0f) / 3.0f) * (kGain / 0.35f); }

void levelUpRead() {
  if (sLvRead) {
    return;
  }
  sLvRead = true;
  if (sRoot.empty()) {
    sLvRead = false; // (asked again once a load has given the folder)
    return;
  }
  const fs::path dir = fs::path(sRoot) / "mobj" / "battle";
  const std::string suffix = suffixIn(dir);
  std::error_code ec;
  if (suffix.empty()) {
    return;
  }
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    const std::string n = e.path().filename().string();
    const size_t dot = n.find('.');
    if (dot == std::string::npos || rtNameHash(n.c_str(), dot) != kLevelUp || n.find(suffix) != dot) {
      continue;
    }
    std::vector<uint8_t> bytes;
    if (!rtex::readFile(e.path().string(), bytes)) {
      return;
    }
    std::vector<Lamp> ls;
    std::string sc;
    readScenes(bytes, "", ls, sc);
    for (const Lamp& l : ls) {
      if (!l.spot) {
        continue;
      }
      for (int k = 0; k < 3; k++) {
        sLvOff[k] = l.base[kPlace + k] - l.base[kAim + k];
        sLvRgb[k] = l.base[kColour + k];
      }
      sLvStrength = l.strength;
      sLvCone = std::max(l.cone, kMinCone);
      sLvHave = true;
      RLLOG("lamps: level-up spot read (%s)", l.name.c_str());
      return;
    }
  }
}

} // namespace

void load(const std::string& root, const std::string& room, const std::string& state) {
  sAll.clear();
  sMask = 0;
  sRoom = room;
  sRoot = root;
  sChanges.clear();
  if (room.empty() || root.empty() || envOn("TTYD_REMAKE_LAMPSOFF")) {
    sAny = false;
    return;
  }
  const fs::path dir = fs::path(root) / "map" / "field";
  const std::string suffix = suffixIn(dir);
  std::vector<uint8_t> bytes;
  if (suffix.empty() || !rtex::readFile((dir / (room + suffix + ".zst")).string(), bytes)) {
    sAny = false;
    return;
  }
  std::string scene;
  readScenes(bytes, state, sAll, scene);
  int animated = 0;
  for (const Lamp& l : sAll) {
    animated += l.curves.empty() ? 0 : 1;
  }
  sAny = !sAll.empty();
  RLLOG("lamps %s: %zu loaded, %d animated (scene %s)", room.c_str(), sAll.size(), animated, scene.c_str());
  if (envOn("TTYD_RL_LAMPLOG")) {
    for (const Lamp& l : sAll) {
      RLLOG("lamp %s: %s rgb %.2f %.2f %.2f strength %.2f reach %.1f..%.1f cone %.1f at %.1f %.1f %.1f aim %.1f %.1f %.1f on %.0f",
            l.name.c_str(), l.spot ? "spot" : "point", l.base[kColour], l.base[kColour + 1], l.base[kColour + 2],
            l.strength, l.start, l.end, l.cone, l.base[kPlace], l.base[kPlace + 1], l.base[kPlace + 2], l.base[kAim],
            l.base[kAim + 1], l.base[kAim + 2], l.base[0]);
    }
  }
}

int bindBones(const std::function<bool(const std::string&, float[12])>& bone) {
  int n = 0;
  for (Lamp& l : sAll) {
    float m[12];
    if (!l.byHost && bone(kBonePrefix + l.name, m)) {
      std::memcpy(l.bone, m, sizeof(m));
      l.byBone = true;
      n++;
    }
  }
  if (n > 0) {
    RLLOG("lamps %s: %d on the room's bones", sRoom.c_str(), n);
  }
  return n;
}

namespace {
// a placed record is the lamp's object: its name (past a "Mobj_" the records may carry) is the object's, or the
// object's followed by a number or "_" (its copies); "LampE" is not "LampEGapA"
bool hostIs(const std::string& record, const std::string& object) {
  const size_t from = record.compare(0, 5, "Mobj_") == 0 ? 5 : 0;
  if (record.size() < from + object.size() || record.compare(from, object.size(), object) != 0) {
    return false;
  }
  const size_t next = from + object.size();
  return next == record.size() || record[next] == '_' || (record[next] >= '0' && record[next] <= '9');
}
} // namespace

int bindHosts(const std::vector<Host>& hosts) {
  int n = 0;
  const std::string mark = std::string("_") + kBonePrefix;
  // the hosts by x, so a group of like lamps (the same object, kind and place values: rsh_04's spotLight_C1..C3)
  // take one host each in their names' order; else three lamps sat on one host, three times as bright
  std::vector<size_t> byX(hosts.size());
  for (size_t i = 0; i < byX.size(); i++) {
    byX[i] = i;
  }
  std::stable_sort(byX.begin(), byX.end(), [&](size_t a, size_t b) { return hosts[a].pos[0] < hosts[b].pos[0]; });
  std::vector<size_t> order(sAll.size());
  for (size_t i = 0; i < order.size(); i++) {
    order[i] = i;
  }
  std::stable_sort(order.begin(), order.end(), [](size_t a, size_t b) { return sAll[a].name < sAll[b].name; });
  std::map<std::string, std::vector<bool>> used; // (group -> hosts taken)
  for (size_t li : order) {
    Lamp& l = sAll[li];
    const size_t at = l.name.find(mark);
    if (at == std::string::npos || at == 0) {
      continue;
    }
    const std::string object = l.name.substr(0, at);
    char key[160];
    std::snprintf(key, sizeof(key), "%s|%d|%.2f|%.2f", object.c_str(), l.spot ? 1 : 0, l.base[kPlace + 1],
                  l.base[kPlace + 2]);
    std::vector<bool>& taken = used[key];
    taken.resize(hosts.size(), false);
    const Host* best = nullptr;
    size_t bestI = 0;
    float bd = 1e30f;
    for (int pass = 0; pass < 2 && best == nullptr; pass++) {
      for (size_t i : byX) {
        const Host& h = hosts[i];
        if (!hostIs(h.record, object) || (pass == 0 && taken[i])) {
          continue;
        }
        const float d = std::fabs(h.pos[1] - l.base[kPlace + 1]) + std::fabs(h.pos[2] - l.base[kPlace + 2]);
        if (d < bd - 1e-3f) {
          bd = d;
          best = &h;
          bestI = i;
        }
      }
    }
    if (best != nullptr) {
      taken[bestI] = true;
      l.byHost = true;
      l.hostX = best->pos[0];
      n++;
    }
  }
  if (n > 0) {
    RLLOG("lamps %s: %d on placed objects", sRoom.c_str(), n);
  } else if (!hosts.empty()) {
    for (const Lamp& l : sAll) {
      const size_t at = l.name.find(mark);
      if (at != std::string::npos && at != 0) {
        RLLOG("lamps %s: no placed object for %s (%zu records, the first %s)", sRoom.c_str(), l.name.c_str(),
              hosts.size(), hosts.front().record.c_str());
        break;
      }
    }
  }
  return n;
}

void place(const Mtx m, float k, float frame) {
  sFrame++;
  static const bool still = envOn("TTYD_REMAKE_LAMPFREEZE");
  for (Lamp& l : sAll) {
    std::copy(l.base, l.base + kSlots, l.val);
    if (!still) {
      for (const Curve& c : l.curves) {
        l.val[c.slot] = c.at(frame, l.loop);
      }
    }
    float p[3] = {l.val[kPlace], l.val[kPlace + 1], l.val[kPlace + 2]};
    float aim[3] = {l.val[kAim], l.val[kAim + 1], l.val[kAim + 2]};
    float dim = 1.0f;
    if (l.byBone || l.byHost) {
      dim = std::clamp(p[0], 0.0f, 1.0f);
      if (l.byBone) {
        const float* b = l.bone;
        for (int q = 0; q < 3; q++) {
          p[q] = b[q * 4 + 3];
        }
        // (a spot on a bone aims down its bone's -y)
        for (int q = 0; q < 3; q++) {
          aim[q] = p[q] - b[q * 4 + 1];
        }
      } else {
        aim[0] += l.hostX - p[0];
        p[0] = l.hostX;
      }
    }
    if (l.val[0] == 0.0f) {
      dim = 0.0f;
    }
    Vec a = {p[0], p[1], p[2]}, w;
    PSMTXMultVec(m, &a, &w);
    Vec t = {aim[0], aim[1], aim[2]}, tw;
    PSMTXMultVec(m, &t, &tw);
    l.pos[0] = w.x, l.pos[1] = w.y, l.pos[2] = w.z;
    const float d[3] = {tw.x - w.x, tw.y - w.y, tw.z - w.z};
    const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dl > 1e-5f) {
      for (int q = 0; q < 3; q++) {
        l.dir[q] = d[q] / dl;
      }
    }
    l.bright = brightOf(l.strength) * dim;
    for (int q = 0; q < 3; q++) {
      l.rgb[q] = std::clamp(l.val[kColour + q], 0.0f, 4.0f);
    }
    l.reach = std::max(l.end * k, 1.0f);
  }
}

bool held() {
  static const bool off = [] {
    const char* e = std::getenv("TTYD_REMAKE_LAMPHOLD");
    return e != nullptr && e[0] == '0';
  }();
  return !off;
}
bool any() { return sAny || sLvNow; }
uint32_t mask() { return sMask; }

uint32_t toGx(const Mtx view) {
  sMask = 0;
  levelUpRead();
  float mario[3], alpha = 0.0f;
  const bool lvUp = portRemakeLvUpSpot(mario, &alpha) != 0 && alpha > 0.0f && sLvHave;
  sLvNow = lvUp;
  if (sAll.empty() && !lvUp) {
    return 0;
  }
  const int cap = std::clamp(portRemakeLampCap(), 0, kMaxGx);
  int slot = 1;
  bool wide = false; // (the room's lamps: wide; the level-up spot keeps its own cone)
  const float hd = rset::headroom(); // (the light's headroom: GX takes the colour at 1/hd, the pass gives it back)
  auto load = [&](const float pos[3], const float dir[3], bool spot, float cone, float reach, const float rgb[3],
                  float b) {
    if (slot > kMaxGx) {
      return;
    }
    GXLightObj lo;
    uint8_t c[3];
    for (int k = 0; k < 3; k++) {
      c[k] = uint8_t(std::clamp(rgb[k] * std::min(b, hd) / hd, 0.0f, 1.0f) * 255.0f + 0.5f); // (hd: rset::headroom)
    }
    GXInitLightColor(&lo, GXColor{c[0], c[1], c[2], 0xFF});
    Vec p = {pos[0], pos[1], pos[2]}, pv;
    PSMTXMultVec(view, &p, &pv);
    GXInitLightPos(&lo, pv.x, pv.y, pv.z);
    Vec dv0 = {dir[0], dir[1], dir[2]}, dv;
    PSMTXMultVecSR(view, &dv0, &dv);
    GXInitLightDir(&lo, dv.x, dv.y, dv.z);
    // the falloff: 1 / (1 + 9 (d / reach)^2), a tenth at the lamp's reach (GX's distance terms k0 1, k2 9 / reach^2)
    // (a spot's light falls off within a quarter of its file reach: ours, by the approved frames' wall pools; its
    // full reach lit the far end of rsh_04's car as brightly as below the lamp)
    const float fall = spot && wide ? reach * 0.25f : reach;
    const float k2 = 9.0f / (fall * fall);
    const float k0 = b > hd ? hd / b : 1.0f; // (past full: the colour stays, the light's near term carries it)
    if (spot) {
      // full inside the inner part of the cone, none past its edge (GX's angle terms: a straight ramp in cos)
      // (the outer edge at least 35 degrees: GX lights per vertex, and the remake's frames show its spots' light
      // spread wide over the walls and floor; full inside 0.6 of the cone)
      const float outer = std::cos(std::max(std::max(cone, kMinCone), wide ? 35.0f : 0.0f) * 3.14159265f / 180.0f);
      const float inner = std::cos(std::max(cone, kMinCone) * 0.6f * 3.14159265f / 180.0f);
      const float a1 = 1.0f / std::max(inner - outer, 1e-3f);
      GXInitLightAttn(&lo, -outer * a1, a1, 0.0f, k0, 0.0f, k2);
    } else {
      GXInitLightAttn(&lo, 1.0f, 0.0f, 0.0f, k0, 0.0f, k2);
    }
    const GXLightID id = GXLightID(GX_LIGHT0 << slot);
    GXLoadLightObjImm(&lo, id);
    sMask |= uint32_t(id);
    slot++;
  };
  if (lvUp) {
    const float at[3] = {mario[0] + sLvOff[0] * 10.0f, mario[1] + sLvOff[1] * 10.0f, mario[2] + sLvOff[2] * 10.0f};
    float d[3] = {mario[0] - at[0], mario[1] - at[1], mario[2] - at[2]};
    const float dl = std::max(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), 1e-3f);
    for (float& v : d) {
      v /= dl;
    }
    load(at, d, true, sLvCone, dl * 2.0f, sLvRgb, brightOf(sLvStrength) * std::clamp(alpha, 0.0f, 1.0f));
  }
  wide = true;
  // the stable choice, once a frame (the first lit draw's): rank by the light each lamp gives the middle of the view
  static unsigned chosenAt = ~0u;
  if (chosenAt != sFrame) {
    chosenAt = sFrame;
    float mid[3];
    if (portRemakePlayerPos(mid) == 0) {
      // (no player: a point ahead of the eye)
      Mtx inv;
      PSMTXInverse(view, inv);
      Vec ahead = {0.0f, 0.0f, -300.0f}, w;
      PSMTXMultVec(inv, &ahead, &w);
      mid[0] = w.x, mid[1] = w.y, mid[2] = w.z;
    }
    const int want = std::max(0, cap - (lvUp ? 1 : 0));
    std::vector<int> order;
    for (size_t i = 0; i < sAll.size(); i++) {
      Lamp& l = sAll[i];
      const float d[3] = {l.pos[0] - mid[0], l.pos[1] - mid[1], l.pos[2] - mid[2]};
      const float q = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) / (4.0f * l.reach * l.reach);
      // (ours: an event's lamp, ..._Evt<n>, waits for its event; a downlight under 6 degrees lights a spot, not
      // the room: rsh_04's LampF)
      const float weight = l.name.find("_Evt") != std::string::npos || (l.spot && l.cone < 6.0f) ? 0.0f : 1.0f;
      const float score = weight * l.bright * luma(l.rgb) / (1.0f + q);
      l.rank = held() ? std::max(score, l.rank * kPeakKeep) : score;
      if (l.rank > 1e-4f) {
        order.push_back(int(i));
      }
    }
    auto key = [&](int i) { return sAll[size_t(i)].rank * (sAll[size_t(i)].chosen && held() ? kStay : 1.0f); };
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return key(a) > key(b); });
    bool changed = false;
    std::vector<bool> pick(sAll.size(), false);
    for (size_t r = 0; r < order.size() && int(r) < want; r++) {
      pick[size_t(order[r])] = true;
    }
    for (size_t i = 0; i < sAll.size(); i++) {
      Lamp& l = sAll[i];
      if (pick[i] != l.chosen) {
        changed = true;
      }
      l.chosen = pick[i];
      l.fade = held() ? std::clamp(l.fade + (l.chosen ? kFadeStep : -kFadeStep), 0.0f, 1.0f) : (l.chosen ? 1.0f : 0.0f);
    }
    if (changed) {
      sChanges.push_back(sFrame);
      while (!sChanges.empty() && sFrame - sChanges.front() > 600u) {
        sChanges.pop_front();
      }
      int n = 0;
      for (const Lamp& l : sAll) {
        n += l.chosen ? 1 : 0;
      }
      std::string names;
      for (const Lamp& l : sAll) {
        if (l.chosen && names.size() < 400) {
          names += " " + l.name;
        }
      }
      RLLOG("lamps %s: set of %d (%zu changes in 10 s):%s", sRoom.c_str(), n, sChanges.size(), names.c_str());
      if (sChanges.size() > 6) {
        RLLOG("lamps %s: set churn", sRoom.c_str());
        sChanges.clear();
      }
    }
  }
  // the chosen ones, then those still fading out while slots are free
  for (int pass = 0; pass < 2; pass++) {
    for (const Lamp& l : sAll) {
      if ((pass == 0) != l.chosen || l.fade <= 0.0f || l.bright <= 0.0f) {
        continue;
      }
      const float e = l.fade * l.fade * (3.0f - 2.0f * l.fade);
      load(l.pos, l.dir, l.spot, l.cone, l.reach, l.rgb, l.bright * e);
    }
  }
  return sMask;
}

namespace {
bool poolCone() { // ($TTYD_RL_POOLCONE=1: tuning)
  static const bool on = envOn("TTYD_RL_POOLCONE");
  return on;
}
} // namespace

int pools(const float lo[3], const float hi[3], Pool* out, int max) {
  struct Hit {
    float score;
    const Lamp* l;
  };
  std::vector<Hit> hits;
  for (const Lamp& l : sAll) {
    if (l.bright <= 0.0f || (held() && l.fade <= 0.0f && !l.chosen)) {
      continue;
    }
    float d2 = 0.0f;
    for (int k = 0; k < 3; k++) {
      const float c = std::clamp(l.pos[k], lo[k], hi[k]);
      d2 += (l.pos[k] - c) * (l.pos[k] - c);
    }
    if (d2 > l.reach * l.reach) {
      continue;
    }
    const float e = held() ? l.fade * l.fade * (3.0f - 2.0f * l.fade) : 1.0f;
    hits.push_back({l.bright * e * luma(l.rgb) * std::exp(-2.3026f * d2 / (l.reach * l.reach)), &l});
  }
  std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
  int n = 0;
  for (const Hit& h : hits) {
    if (n >= max) {
      break;
    }
    Pool& p = out[n++];
    std::copy(h.l->pos, h.l->pos + 3, p.p);
    p.end = h.l->reach;
    if (h.l->spot && poolCone()) {
      // (a spot's pool: the disc its cone lights at its reach, not a ball of its whole reach)
      p.end = std::max(h.l->reach * std::tan(std::clamp(std::max(h.l->cone, kMinCone), 1.0f, 80.0f) * 3.14159265f / 180.0f), 1.0f);
    }
    const float e = held() ? h.l->fade * h.l->fade * (3.0f - 2.0f * h.l->fade) : 1.0f;
    for (int k = 0; k < 3; k++) {
      p.rgb[k] = std::clamp(h.l->rgb[k] * h.l->bright * e, 0.0f, 1.0f);
    }
    p.score = h.score;
  }
  return n;
}

} // namespace rlamp
