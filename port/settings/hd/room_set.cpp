// Remake maps, the room's light set: our own reader of the player's settings files and our own channel light
// (room_set.h). The files' layout comes from our own look at the player's files: a text file, a hex count of sets,
// that many "<set>:<size>" index lines, then each set as a "<set>" line followed by "<key>:<value>" lines (a value is
// an integer, a float's bits as 0x..., a list of decimals, or a string). Sets are named by the CRC-32 of their
// names. The sub-params file keeps twelve slots a set, each slot the same run of keys in the same order (one key
// number per slot and role, the same in every set), so the slot keys are found from the file itself: the first
// slot's key at a place in the run names the role of the keys at that place in the others.
#include "room_set.h"

#include "remake_tex.h"
#include "port/remake_names.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

#define RSLOG(...) (std::printf("[remake3d] " __VA_ARGS__), std::putchar('\n'), std::fflush(stdout))

namespace rset {

namespace {

// ---- the keys: the 32-bit numbers the set files store (file-format identifiers), by the role we give each ----
// (remake_shader_lint.py lets these numbers stand in this file only: they are the file's own key numbers)
// the room sets
constexpr uint32_t kSunUp = 0x51debc92u, kSunTurn = 0xdc24eacdu, kSunRgb = 0x3708a746u;
constexpr uint32_t kSkyTint = 0x8b1d00f2u, kSkyGain = 0x7c289a23u, kFlat = 0x5a3bec59u, kBounce = 0x5a2f08edu;
constexpr uint32_t kStops = 0x2caa701fu, kCube = 0xc8327726u, kShade = 0x4adffd00u, kK1384 = 0x1384ff2fu;
constexpr uint32_t kShadowA = 0xee69d8a5u, kShadowB = 0xd185da40u, kShadowOwn = 0xcdcf68eau;
constexpr uint32_t kShadowUp = 0xb6f88c4du, kShadowTurn = 0x423932c3u, kShadowDark = 0x9a5c1f92u;
constexpr uint32_t kPaperOn = 0x0d593a67u, kPaperOwn = 0x672eb21eu, kPaperUp = 0x7adc514bu;
constexpr uint32_t kPaperTurn = 0x6a93a177u, kPaperFace = 0xe139cdbau, kPaperLimit = 0x2c9cce2eu;
constexpr uint32_t kFogShown = 0xa058998bu, kFogDist = 0x4baacaffu, kFogNear = 0x28de97b8u, kFogFar = 0x442430a5u;
constexpr uint32_t kFogRgb = 0xa70ec531u, kFogGain = 0x7dbe844du, kFogLaid = 0x6ac5fcf0u;
constexpr uint32_t kBloomShown = 0x80dae758u, kBloomCut = 0x62defc2cu, kBloomGain = 0x60166e28u;
constexpr uint32_t kVigShown = 0x54a61759u, kVigSize = 0x998eef27u, kVigSoft = 0xb0294ae9u, kVigRound = 0x6215796au;
// the characters' sets
constexpr uint32_t kChIndirect = 0x05ba4124u, kChDirect = 0xdd91c2b1u, kChLit = 0x29d784a8u, kChFloor = 0x3e17c777u;
constexpr uint32_t kChWrap = 0xfcd12393u, kChAddOn = 0xaa614455u, kChAdd = 0x1588f5bcu;
// the first slot's keys of the sub-params roles we take (found by comparing each slot's values with its set's over
// the player's files: the same units and the same values where a slot keeps its set's light)
constexpr uint32_t kSlotSunUp = 0xffcf366cu, kSlotSunTurn = 0x1cc45e25u, kSlotSunRgb = 0x8ae5cfb1u;
constexpr uint32_t kSlotSkyTint = 0x6f5f9353u, kSlotSkyGain = 0x2cb271d3u, kSlotFlat = 0x42afcfa4u;
constexpr uint32_t kSlotBounce = 0x794b823au, kSlotStops = 0x60f1a557u, kSlotCube = 0x1c99eb5bu;
constexpr uint32_t kSlotPlace = 0x56822107u, kSlotFogNear = 0x3c45c2b5u, kSlotFogFar = 0xf2d59a24u;
constexpr uint32_t kSlotFogRgb = 0xb998ef05u, kSlotFogGain = 0xea393872u;
constexpr int kSlots = 12;

// the files, by the keys of their names (port/remake_names.h): the settings folder's three, the cube maps' folder
constexpr uint64_t kRoomFile = 0xfe391a344bd886c6ull, kSubFile = 0x20e608ca1248b2d1ull;
constexpr uint64_t kCharFile = 0xd6847445d6670d4eull, kCubeDir = 0x2b9207192bc8987aull;

using Entries = std::vector<std::pair<uint32_t, std::string>>;
struct File {
  bool read = false;
  std::unordered_map<uint32_t, Entries> sets;
};

uint32_t hexOf(const std::string& s) { return uint32_t(std::strtoul(s.c_str(), nullptr, 16)); }

void parse(const std::vector<uint8_t>& bytes, File& f) {
  std::string t(bytes.begin(), bytes.end());
  if (t.size() >= 3 && uint8_t(t[0]) == 0xEF && uint8_t(t[1]) == 0xBB && uint8_t(t[2]) == 0xBF) {
    t.erase(0, 3);
  }
  size_t at = 0;
  auto line = [&](std::string& out) {
    if (at >= t.size()) {
      return false;
    }
    size_t e = t.find('\n', at);
    if (e == std::string::npos) {
      e = t.size();
    }
    out.assign(t, at, e - at);
    if (!out.empty() && out.back() == '\r') {
      out.pop_back();
    }
    at = e + 1;
    return true;
  };
  std::string l;
  if (!line(l)) {
    return;
  }
  const uint32_t count = hexOf(l);
  for (uint32_t i = 0; i < count && line(l); i++) {
  }
  Entries* cur = nullptr;
  while (line(l)) {
    if (l.empty()) {
      continue;
    }
    const size_t c = l.find(':');
    if (c == std::string::npos) {
      cur = &f.sets[hexOf(l)];
      continue;
    }
    if (cur != nullptr) {
      cur->emplace_back(hexOf(l.substr(0, c)), l.substr(c + 1));
    }
  }
}

// a file of a folder whose name has the key (the folder listed once)
std::string fileByKey(const fs::path& dir, uint64_t key, bool folders = false) {
  static std::map<std::pair<std::string, uint64_t>, std::string> found;
  const auto id = std::make_pair(dir.string(), key);
  if (const auto it = found.find(id); it != found.end()) {
    return it->second;
  }
  std::string hit;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    const std::string n = e.path().filename().string();
    if (e.is_directory(ec) != folders) {
      continue;
    }
    if (rtNameHash(n.c_str(), n.size()) == key) {
      hit = e.path().string();
      break;
    }
  }
  found[id] = hit;
  return hit;
}

File& fileFor(const std::string& root, uint64_t key) {
  static std::map<std::pair<std::string, uint64_t>, std::unique_ptr<File>> files;
  auto& f = files[{root, key}];
  if (f == nullptr) {
    f = std::make_unique<File>();
  }
  if (!f->read) {
    f->read = true;
    const std::string p = fileByKey(fs::path(root) / "graphics" / "settings", key);
    std::vector<uint8_t> bytes;
    if (!p.empty() && rtex::readFile(p, bytes)) {
      parse(bytes, *f);
      RSLOG("light set file %s: %zu sets", fs::path(p).filename().string().c_str(), f->sets.size());
    }
  }
  return *f;
}

const Entries* setOf(const std::string& root, uint64_t file, const std::string& name) {
  File& f = fileFor(root, file);
  const auto it = f.sets.find(crc(name.c_str()));
  return it == f.sets.end() ? nullptr : &it->second;
}

// ---- values ----
bool isBits(const std::string& v) { return v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X'); }
float num(const std::string& v) {
  if (isBits(v)) {
    const uint32_t b = hexOf(v.substr(2));
    float f;
    std::memcpy(&f, &b, 4);
    return std::isfinite(f) ? f : 0.0f;
  }
  return std::strtof(v.c_str(), nullptr);
}
bool flag(const std::string& v) { return num(v) != 0.0f; }
int list(const std::string& v, float* out, int max) {
  int n = 0;
  const char* p = v.c_str();
  while (n < max && *p != '\0') {
    char* e = nullptr;
    const float f = std::strtof(p, &e);
    if (e == p) {
      break;
    }
    out[n++] = f;
    p = *e == ',' ? e + 1 : e;
  }
  return n;
}
void rgb(const std::string& v, float out[3]) {
  float c[3];
  if (list(v, c, 3) == 3) {
    std::copy(c, c + 3, out);
  }
}

// ---- the diffuse cube's mean: the mean of its six faces' smallest stored level (a box filter of the cube) ----
float f11(uint32_t v, int mant) { // (an unsigned small float: 5 exponent bits over `mant` mantissa bits)
  const uint32_t e = (v >> mant) & 0x1F, m = v & ((1u << mant) - 1u);
  if (e == 0) {
    return std::ldexp(float(m) / float(1u << mant), -14);
  }
  if (e == 31) {
    return 0.0f;
  }
  return std::ldexp(1.0f + float(m) / float(1u << mant), int(e) - 15);
}
bool cubeMean(const std::string& root, const std::string& set, const std::string& name, float out[3]) {
  static std::map<std::string, std::pair<bool, std::array<float, 3>>> cache;
  if (const auto it = cache.find(name); it != cache.end()) {
    std::copy(it->second.second.begin(), it->second.second.end(), out);
    return it->second.first;
  }
  auto& slotC = cache[name];
  slotC = {false, {0, 0, 0}};
  const std::string dir = fileByKey(fs::path(root) / "graphics" / "textures", kCubeDir, true);
  if (dir.empty() || name.empty()) {
    return false;
  }
  // which file holds it: the cube's own name's area, its first word, the set's, then the shared one
  std::vector<std::string> tries;
  auto add = [&](const std::string& s) {
    if (!s.empty() && std::find(tries.begin(), tries.end(), s) == tries.end()) {
      tries.push_back(s);
    }
  };
  for (const std::string& n : {name, set}) {
    const size_t a = n.find('_'), b = a == std::string::npos ? a : n.find('_', a + 1);
    add(b == std::string::npos ? std::string() : n.substr(0, b));
    add(a == std::string::npos ? std::string() : n.substr(0, a));
  }
  add("Common");
  for (const std::string& t : tries) {
    std::vector<uint8_t> bytes;
    if (!rtex::readFile((fs::path(dir) / (t + ".bntx.zst")).string(), bytes)) {
      continue;
    }
    rtex::Bntx b;
    std::string err;
    if (!rtex::parseBntx(bytes.data(), bytes.size(), b, err)) {
      continue;
    }
    for (const rtex::Texture& tx : b.textures) {
      if (tx.name != name || tx.mipOffsets.empty() || tx.arrays < 1) {
        continue;
      }
      // the top level of each face (4 bytes a texel, block-linear: its GOBs undone with the texture's block height)
      const int w = tx.w, h = tx.h;
      if (w <= 0 || h <= 0 || w > 1024 || h > 1024) {
        continue;
      }
      const size_t layer = tx.dataSize / size_t(tx.arrays);
      double acc[3] = {0, 0, 0};
      int n = 0;
      for (int f = 0; f < std::min(tx.arrays, 6); f++) {
        const size_t off = tx.dataOffset + size_t(f) * layer;
        if (off >= bytes.size()) {
          continue;
        }
        const std::vector<uint8_t> lin =
            rtex::deswizzle(bytes.data() + off, bytes.size() - off, w, h, 4, tx.blockHeightLog2);
        for (int i = 0; i + 4 <= int(lin.size()) && i < w * h * 4; i += 4) {
          uint32_t v;
          std::memcpy(&v, &lin[size_t(i)], 4);
          acc[0] += f11(v & 0x7FF, 6);
          acc[1] += f11((v >> 11) & 0x7FF, 6);
          acc[2] += f11((v >> 22) & 0x3FF, 5);
          n++;
        }
      }
      if (n == 0) {
        continue;
      }
      for (int k = 0; k < 3; k++) {
        slotC.second[size_t(k)] = out[k] = float(acc[k] / double(n));
      }
      slotC.first = true;
      RSLOG("light cube %s (%s): mean %.3f %.3f %.3f", name.c_str(), t.c_str(), out[0], out[1], out[2]);
      return true;
    }
  }
  RSLOG("light cube %s: not found", name.c_str());
  return false;
}

Set sNow;

// a set whose own diffuse cube isn't in the player's files (aji_00_IBL_Diffuse-CC) takes a neutral grey for its
// mean (ours: 0.45, about the shared cubes' level), so its sky still lights the room (with none, aji_00's 1.43 sky
// gave nothing and its ceiling drew black)
bool cubeShared(const std::string& root, const std::string& set, float out[3]) {
  (void)root;
  for (int k = 0; k < 3; k++) {
    out[k] = 0.45f;
  }
  RSLOG("light cube for %s: none of its own, a neutral one", set.c_str());
  return true;
}

void apply(Set& s, uint32_t key, const std::string& v, float& skyGain, bool& shA, bool& shB) {
  switch (key) {
  case kSunUp: s.sunUp = num(v), s.sunSet = true; break;
  case kSunTurn: s.sunTurn = num(v), s.sunSet = true; break;
  case kSunRgb: rgb(v, s.sunRgb); break;
  case kSkyTint: rgb(v, s.skyRgb); break;
  case kSkyGain: skyGain = num(v); break;
  case kFlat: rgb(v, s.flat); break;
  case kBounce: s.bounce = num(v); break;
  case kStops: s.stops = num(v); break;
  case kShade: s.shade = std::max(0.0f, num(v)); break;
  case kK1384: s.k1384 = std::max(0.0f, num(v)); break;
  case kShadowA: shA = flag(v); break;
  case kShadowB: shB = flag(v); break;
  case kShadowOwn: s.shadowOwn = flag(v); break;
  case kShadowUp: s.shadowUp = num(v); break;
  case kShadowTurn: s.shadowTurn = num(v); break;
  case kShadowDark: s.shadowDark = std::clamp(num(v) / 100.0f, 0.0f, 1.0f); break;
  case kPaperOn: s.paper = flag(v); break;
  case kPaperOwn: s.paperOwn = flag(v); break;
  case kPaperUp: s.paperUp = num(v); break;
  case kPaperTurn: s.paperTurn = num(v); break;
  case kPaperFace: s.paperFace = flag(v); break;
  case kPaperLimit: s.paperLimit = num(v); break;
  case kBloomCut: s.bloomCut = num(v); break;
  case kBloomGain: s.bloomGain = std::clamp(num(v), 0.0f, 1.0f); break;
  case kVigShown: s.vignette = flag(v); break;
  case kVigSize: s.vigSize = num(v); break;
  case kVigSoft: s.vigSoft = num(v); break;
  case kVigRound: s.vigRound = flag(v); break;
  default: break;
  }
}

void readChars(const std::string& root, Set& s) {
  // the characters' set: "P_" and the set's name, else its room's
  std::string room = s.name;
  const Entries* e = setOf(root, kCharFile, "P_" + room);
  if (e == nullptr) {
    const size_t a = room.find('_'), b = a == std::string::npos ? a : room.find('_', a + 1);
    if (b != std::string::npos) {
      e = setOf(root, kCharFile, "P_" + room.substr(0, b));
    }
  }
  if (e == nullptr) {
    return;
  }
  s.chars = true;
  bool addOn = false;
  float add[3] = {0, 0, 0};
  for (const auto& [k, v] : *e) {
    switch (k) {
    case kChIndirect: s.chIndirect = num(v); break;
    case kChDirect: s.chDirect = num(v); break;
    case kChLit: s.chLit = std::clamp(num(v) / 100.0f, 0.0f, 1.0f); break;
    case kChFloor: s.chFloor = num(v); break;
    case kChWrap: s.chWrap = std::clamp(num(v), 0.0f, 1.0f); break;
    case kChAddOn: addOn = flag(v); break;
    case kChAdd: rgb(v, add); break;
    default: break;
    }
  }
  for (int k = 0; k < 3; k++) {
    s.chAdd[k] = addOn ? add[k] : 0.0f;
  }
}

// the sub-params file's slot keys: key -> (its first slot's key, its slot), from the file's own runs
using SlotMap = std::unordered_map<uint32_t, std::pair<uint32_t, int>>;
const SlotMap& slotMap(const std::string& root) {
  static std::map<std::string, SlotMap> maps;
  const auto it = maps.find(root);
  if (it != maps.end()) {
    return it->second;
  }
  SlotMap& m = maps[root];
  for (const auto& [set, e] : fileFor(root, kSubFile).sets) {
    if (e.empty() || e.size() % kSlots != 0) {
      continue;
    }
    const size_t run = e.size() / kSlots;
    for (size_t j = 0; j < run; j++) {
      for (int s = 0; s < kSlots; s++) {
        m.emplace(e[size_t(s) * run + j].first, std::make_pair(e[j].first, s));
      }
    }
  }
  return m;
}
int slotIndex(const std::string& slot) {
  if (slot.size() < 2 || (slot[0] != 'C' && slot[0] != 'c')) {
    return -1;
  }
  const int n = std::atoi(slot.c_str() + 1);
  return n >= 1 && n <= kSlots ? n - 1 : -1;
}

} // namespace

uint32_t crc(const char* s) {
  uint32_t c = 0xFFFFFFFFu;
  for (; *s != '\0'; s++) {
    c ^= uint8_t(*s);
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
  }
  return ~c;
}

const Set& now() { return sNow; }
void clear() { sNow = Set{}; }
void put(const Set& s) { sNow = s; }

bool has(const std::string& root, const std::string& name) {
  return !root.empty() && setOf(root, kRoomFile, name) != nullptr;
}

bool read(const std::string& root, const std::string& name) {
  const Entries* e = root.empty() ? nullptr : setOf(root, kRoomFile, name);
  if (e == nullptr) {
    return false;
  }
  Set s;
  s.ok = true;
  s.name = name;
  float skyGain = 1.0f;
  bool shA = true, shB = true, fogShown = false, fogDist = true, bloomShown = false;
  float fogGain = 1.0f, fogRgb[3] = {0, 0, 0};
  std::string cube;
  for (const auto& [k, v] : *e) {
    switch (k) {
    case kFogShown: fogShown = flag(v); break;
    case kFogDist: fogDist = flag(v); break;
    case kFogNear: s.fogNear = num(v); break;
    case kFogFar: s.fogFar = num(v); break;
    case kFogRgb: rgb(v, fogRgb); break;
    case kFogGain: fogGain = num(v); break;
    case kFogLaid: s.fogLaid = flag(v); break;
    case kBloomShown: bloomShown = flag(v); break;
    case kCube: cube = v; break;
    default: apply(s, k, v, skyGain, shA, shB); break;
    }
  }
  for (int k = 0; k < 3; k++) {
    s.skyRgb[k] *= skyGain;
    s.fogRgb[k] = fogRgb[k] * fogGain;
  }
  s.shadow = shA && shB;
  s.fog = fogShown && fogDist && s.fogFar > s.fogNear;
  s.bloom = bloomShown;
  if (!s.bloom) {
    s.bloomGain = 0.0f;
  } else if (s.bloomGain <= 0.0f) {
    s.bloomGain = 0.35f; // (ours: the sets keep no strength we read; a soft glow)
  }
  s.cube = cubeMean(root, name, cube, s.cubeRgb) || cubeShared(root, name, s.cubeRgb);
  readChars(root, s);
  sNow = s;
  RSLOG("light set %s: sun %.0f/%.0f (%.2f %.2f %.2f), sky %.2f %.2f %.2f%s, flat %.2f, bounce %.2f, %+.1f stops, "
        "shadow %s, fog %s, bloom %s %.2f",
        name.c_str(), s.sunUp, s.sunTurn, s.sunRgb[0], s.sunRgb[1], s.sunRgb[2], s.skyRgb[0], s.skyRgb[1],
        s.skyRgb[2], s.cube ? "" : " (no cube)", s.flat[1], s.bounce, s.stops, s.shadow ? "on" : "off",
        s.fog ? "on" : "off", s.bloom ? "on" : "off", s.bloomCut);
  return true;
}

bool slot(const std::string& root, const std::string& slotName) {
  const int want = slotIndex(slotName);
  if (want < 0 || !sNow.ok || root.empty()) {
    return false;
  }
  const Entries* e = setOf(root, kSubFile, sNow.name + "_Sub");
  if (e == nullptr) {
    return false;
  }
  const SlotMap& m = slotMap(root);
  Set s = sNow;
  float skyGain = 1.0f, skyTint[3] = {-1, -1, -1}, fogGain = -1.0f, fogRgb[3] = {-1, -1, -1};
  bool any = false;
  std::string cube;
  for (const auto& [k, v] : *e) {
    const auto it = m.find(k);
    if (it == m.end() || it->second.second != want) {
      continue;
    }
    any = true;
    switch (it->second.first) {
    case kSlotSunUp: s.sunUp = num(v), s.sunSet = true; break;
    case kSlotSunTurn: s.sunTurn = num(v), s.sunSet = true; break;
    case kSlotSunRgb: rgb(v, s.sunRgb); break;
    case kSlotSkyTint: rgb(v, skyTint); break;
    case kSlotSkyGain: skyGain = num(v); break;
    case kSlotFlat: rgb(v, s.flat); break;
    case kSlotBounce: s.bounce = num(v); break;
    case kSlotStops: s.stops = num(v); break;
    case kSlotCube: cube = v; break;
    case kSlotFogNear: s.fogNear = num(v); break;
    case kSlotFogFar: s.fogFar = num(v); break;
    case kSlotFogRgb: rgb(v, fogRgb); break;
    case kSlotFogGain: fogGain = num(v); break;
    default: break;
    }
  }
  if (!any) {
    return false;
  }
  if (skyTint[0] >= 0.0f) {
    for (int k = 0; k < 3; k++) {
      s.skyRgb[k] = skyTint[k] * skyGain;
    }
  }
  // (a slot's fog colour of pure magenta is an unset one in the player's files: the set's fog stays)
  const bool fogUnset = fogRgb[0] == 1.0f && fogRgb[1] == 0.0f && fogRgb[2] == 1.0f;
  if (fogRgb[0] >= 0.0f && !fogUnset && s.fog) {
    for (int k = 0; k < 3; k++) {
      s.fogRgb[k] = fogRgb[k] * (fogGain >= 0.0f ? fogGain : 1.0f);
    }
  }
  if (!cube.empty()) {
    s.cube = cubeMean(root, s.name, cube, s.cubeRgb) || cubeShared(root, s.name, s.cubeRgb);
  }
  s.slot = slotName;
  sNow = s;
  return true;
}

std::string slotAt(const std::string& root, const std::string& place) {
  if (!sNow.ok || root.empty() || place.empty()) {
    return {};
  }
  const Entries* e = setOf(root, kSubFile, sNow.name + "_Sub");
  if (e == nullptr) {
    return {};
  }
  const SlotMap& m = slotMap(root);
  int best = kSlots;
  for (const auto& [k, v] : *e) {
    const auto it = m.find(k);
    if (it != m.end() && it->second.first == kSlotPlace && v == place) {
      best = std::min(best, it->second.second);
    }
  }
  return best < kSlots ? "C" + std::to_string(best + 1) : std::string();
}

// ---- the channel light ----
namespace {
constexpr float kKnee = 0.8f;      // ours: the tone curve is the light as it is up to here
constexpr float kGamma = 2.2f;     // the display's gamma
float curve(float x) {
  x = std::max(x, 0.0f);
  if (x <= kKnee) {
    return x;
  }
  return kKnee + (1.0f - kKnee) * (1.0f - std::exp(-(x - kKnee) / (1.0f - kKnee))); // (slope 1 at the knee)
}

float tune(const char* name, float def) {
  const char* e = std::getenv(name);
  return e != nullptr && e[0] != '\0' ? std::strtof(e, nullptr) : def;
}
// ours, by eye against the stills the owner approved: an exposure bias (stops) over the set's, the sun's gain, and
// the wrap of the sun's lit side (w: N.L -> (N.L + w) / (1 + w), GX's line through the ambient end). $TTYD_RL_EXPO,
// $TTYD_RL_SUN, $TTYD_RL_WRAP override them for tuning
const float kExpoBias = tune("TTYD_RL_EXPO", 0.0f);
const float kSunGain = tune("TTYD_RL_SUN", 1.0f);
const float kSunWrap = std::clamp(tune("TTYD_RL_WRAP", 0.0f), 0.0f, 1.0f);

// ours: the share of a set's shade that lifts its probes' light (x1.8 at gor_01's and the stages' 2), and the
// exposure bias, by eye against the approved stills; $TTYD_RL_SHADE, $TTYD_RL_EXPO for tuning
const float kShadeShare = tune("TTYD_RL_SHADE", 0.4f);
} // namespace

// (a lift only: under the usual 0.5 (rsh_00's night, 0.2) it darkened a night room the old look read)
float skyGain(const Set& s) {
  static const float share = tune("TTYD_RL_K1384", 0.5f);
  return share > 0.0f && s.k1384 > 0.5f ? std::pow(s.k1384 / 0.5f, share) : 1.0f;
}
// ours: the set's bounce to the power 0.5 ($TTYD_RL_BOUNCEPOW; 1: as read): the strong bounces (eki_01 1.35, tou_02 1.15,
// usu_00 1.2) burned their warm probes orange and the weak ones (moo_00 0.2, the stages' 0.16) left the room grey
float probeGain(const Set& s) {
  static const float pw = tune("TTYD_RL_BOUNCEPOW", 0.5f);
  const float b = pw == 1.0f ? s.bounce : std::pow(std::max(s.bounce, 0.0f), pw);
  return b * (1.0f + kShadeShare * s.shade) * skyGain(s);
}

float shown(float hdr) {
  const float e = std::exp2(std::clamp((sNow.ok ? sNow.stops : 0.0f) + kExpoBias, -4.0f, 4.0f));
  return std::pow(curve(hdr * e), 1.0f / kGamma);
}

namespace {
float sHead = 1.0f;
bool sunCap() {
  static const bool on = tune("TTYD_RL_SUNCAP", 1.0f) > 0.5f; // ($TTYD_RL_SUNCAP=0: the sun takes the headroom too)
  return on;
}
}
void setHeadroom(float h) { sHead = std::max(h, 1.0f); }
float headroom() { return sHead; }
float shownGx(float hdr) {
  if (sHead <= 1.0f) {
    return shown(hdr);
  }
  // (the gamma'd light without the knee, then a soft shoulder from 0.9 toward the headroom: under 0.9 as shown())
  const float e = std::exp2(std::clamp((sNow.ok ? sNow.stops : 0.0f) + kExpoBias, -4.0f, 4.0f));
  float v = std::pow(std::max(hdr * e, 0.0f), 1.0f / kGamma);
  constexpr float kS = 0.9f;
  if (v > kS) {
    const float r = sHead - kS;
    v = kS + r * (1.0f - std::exp(-(v - kS) / r));
  }
  return v / sHead;
}

void channel(const float a[3], const float s[3], GXColor& amb, GXColor& diff) {
  uint8_t ac[3], dc[3];
  for (int k = 0; k < 3; k++) {
    const float sun = std::max(s[k], 0.0f) * kSunGain;
    const float lo = shownGx(a[k] + sun * kSunWrap / (1.0f + kSunWrap));
    float hi = shownGx(a[k] + sun);
    if (sHead > 1.0f && sunCap()) {
      // (the headroom is the ambient's: the sun lifts a face up to full as before, past it only where the ambient
      // already is; with the sun in it too, the day rooms' lit floors blew out: tik_00, pik_00, tou_02)
      hi = std::min(hi, std::max(lo, 1.0f / sHead));
    }
    ac[k] = uint8_t(std::clamp(lo, 0.0f, 1.0f) * 255.0f + 0.5f);
    dc[k] = uint8_t(std::clamp(hi - lo, 0.0f, 1.0f) * 255.0f + 0.5f);
  }
  amb = GXColor{ac[0], ac[1], ac[2], 0xFF};
  diff = GXColor{dc[0], dc[1], dc[2], 0xFF};
}

float bloomShown() { return sNow.ok && sNow.bloom ? shown(sNow.bloomCut) : 1.0f; }

bool skyColour(float out[3]) {
  if (!sNow.ok) {
    return false;
  }
  for (int k = 0; k < 3; k++) {
    out[k] = (sNow.cube ? sNow.skyRgb[k] * sNow.cubeRgb[k] : 0.0f) + sNow.flat[k];
  }
  return sNow.cube || sNow.flat[0] + sNow.flat[1] + sNow.flat[2] > 0.0f;
}

} // namespace rset
