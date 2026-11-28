// Remake models and Remake maps (port/include/port/remake_3d.h): the Switch remake's BFRES models, skeletons and
// animations read from the folder the player extracted from their own copy, and drawn through GX in place of the
// GameCube's. Written from public format descriptions (nintendo-formats.com's BFRES/BNTX pages) and from looking at
// the layouts in the player's files; no code copied. Names and numbers only in the repository.
#include "port/remake_3d.h"
#include "port/remake_bridge.h" // portRemakeBridgeRoomPart: the pairs below answer the bridge's part lookups
#include "port/remake_elf.h" // rtRemakeVersion: the player's remake files are the supported release
#include "port/remake_script_prep.h" // the room scripts' prep thread (started from portRemake3dFrame)
#include "port/remake_states.h"      // the room scripts' load-time states, made at run time
#include "port/aurora_pc.h"          // portPreparingGraphicsWait: the first room's wait for them, on a stage
#include "port/remake_flowers.h"    // the GameCube flowers' colours, read from the disc
#include "port/remake_roadcam.h"    // portRemakeRoadFogEye: the eye the set's fog is measured from
#include "remake_3d_internal.h"
#include "remake_fx.h"

#include "remake_material.h"
#include "remake_matclass.h"
#include "remake_tex.h"
#include "room_lamps.h"
#include "room_set.h"
#include "remake_retarget.h"
#include "remake_tint.h"
#include "remake_perf.h"
extern "C" {
#include "port/split_screen.h"
#include "port/stereo.h"
#include "port/widescreen.h"
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <thread>

#include <dolphin/dvd.h> // the GameCube room's map file, for its flowers (flowersOf)
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <dolphin/gx/GXAurora.h>

#include "port/anim_recipe.h"
#include "port/cosmetics.h"
#include "port/labs.h"
#include "port/practice.h"
#include "port/remake_elf.h"
#include "port/remake_models.h"
#include "port/remake_music.h"
#include "port/remake_names.h" // the tables' remake names are keys: rtNameOf / rtNameEq at each use
#include "port/remake_elf.h"
#include "port/remake_script.h"
#include "port/remake_subparams.h"
#include "port/remake_toggle.h"
#include "port/remake_look.h" // the look's parts (Custom: characters, enemies, items, objects)
#include "port/settings.h"
#include "port/remake_tiers.h"
#include "port/room_light.h"

extern "C" int camGetCurNo(void); // driver/camdrv.h: the camera drawing now (a CameraId)
extern "C" int swStoryPeek(void); // driver/swdrv.h: the story (GSW 0), read with no side effects
extern "C" void* mapGetMapObj(const char* name); // driver/mapdrv.h: the room's MapObject by joint name, or null
extern "C" int portRemake3dRoomActive(void);      // (defined below)
extern "C" int portRemakeShotActive(void); // remake_roadcam.h: 1 while the shown camera is the remake's (road or paired shot)
extern "C" void portRemake3dSubParamsTick(void);  // (remake_3d_api/sublight.inc)
namespace subp {
std::string fieldSlot(const std::string& room); // (remake_3d_api/sublight.inc: the slot the room holds)
}
// story steps the room's light state reads (include/evt/evt_story.h; the game's headers aren't on this file's path)
constexpr int kStoryBaggageCarSmorgs = 330; // STORY_STG6_47_00_BAGGAGE_CAR_SMORGS
constexpr int kStorySmorgMiasma = 332;      // STORY_STG6_48_SMORG_MIASMA
constexpr int kStoryTheLastMail = 376;      // STORY_STG7_25_THE_LAST_MAIL
constexpr int kStoryMovingPlanets = 390;    // STORY_STG8_06_MOVING_PLANETS
constexpr int kStoryOffToTheKeys = 229;     // STORY_STG4_END_OFF_TO_THE_KEYS
constexpr int kStoryAfterTheBattle = 402;   // STORY_STG8_END_AFTER_THE_BATTLE (gor_00's epilogue on the dock)
constexpr int kStoryGrubbasPlans = 163;     // STORY_STG3_31_GRUBBAS_PLANS (tou_03's Grubba finale)

namespace fs = std::filesystem;

namespace {

#define RLOG(...) (std::printf("[remake3d] " __VA_ARGS__), std::putchar('\n'), std::fflush(stdout))
// a remake name as the log lines give it: its key (rows match keys, port/remake_names.h). "dir/<name>.ext" ->
// "dir/#h....ext" (the last part up to its first '.'); a key already stays
std::string logKey(const std::string& s) {
  if (s.empty() || rtNameHasKey(s.c_str())) {
    return s;
  }
  const size_t slash = s.rfind('/');
  const size_t a = slash == std::string::npos ? 0 : slash + 1;
  const size_t b = s.find('.', a);
  char k[20];
  rtNameKey(s.substr(a, b == std::string::npos ? std::string::npos : b - a).c_str(), k);
  return s.substr(0, a) + k + (b == std::string::npos ? std::string() : s.substr(b));
}
#define RK(s) logKey(s).c_str()

// ---------------------------------------------------------------------------------------------- the folder ---

// The tests' and tuners' variables, each read from the environment once (they're set before the start: env_tidy_pc.c)
// and kept by name: dozens are asked for per model or map object drawn, and getenv takes the C runtime's lock and walks
// the whole environment each time (with the remake look on, a quarter of the game thread's frame went there)
const char* envGet(const char* k) {
  struct Hash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
  };
  static std::mutex sLock;
  static std::unordered_map<std::string, std::unique_ptr<std::string>, Hash, std::equal_to<>> sKept;
  std::lock_guard lock(sLock);
  auto it = sKept.find(std::string_view(k));
  if (it == sKept.end()) {
    const char* v = std::getenv(k);
    it = sKept.emplace(k, v != nullptr ? std::make_unique<std::string>(v) : nullptr).first;
  }
  return it->second ? it->second->c_str() : nullptr;
}
bool envOn(const char* k) {
  const char* v = envGet(k);
  return v != nullptr && v[0] == '1';
}
bool envOff(const char* k); // (below: "0" set)

const std::string& root() {
  static std::string r;
  static bool looked = false;
  if (looked) {
    return r;
  }
  looked = true;
  // another remake release than 1.0.0 or 1.0.1 US: nothing of the remake's is loaded (every reader here goes through this
  // folder); settings shows rtRemakeVersionMessage()
  if (rtRemakeVersion() == RT_REMAKE_UNSUPPORTED) {
    RLOG("folder: %s", rtRemakeVersionMessage());
    return r;
  }
  std::vector<fs::path> tries;
  if (const char* e = envGet("TTYD_REMAKE_ROOT"); e != nullptr && e[0] != '\0') {
    tries.emplace_back(e);
  }
  if (const char* m = portRemakeMusicFolder(); m != nullptr && m[0] != '\0') {
    for (fs::path p = fs::path(m); !p.empty() && p != p.parent_path(); p = p.parent_path()) {
      tries.push_back(p);
      tries.push_back(p / "romfs");
    }
  }
  std::error_code ec;
  for (const auto& p : tries) {
    if (fs::is_directory(p / "character" / "pera", ec) || fs::is_directory(p / "map" / "field", ec)) {
      // only the release the port reads (port/remake_elf.h): another one's models, animations and maps stay unread
      rtRemakeSetRoot(p.string().c_str());
      const int version = rtRemakeVersion();
      rtRemakeSetRoot(nullptr);
      if (version == RT_REMAKE_UNSUPPORTED) {
        RLOG("%s: %s", p.string().c_str(), rtRemakeVersionMessage());
        return r;
      }
      r = p.string();
      RLOG("folder %s", r.c_str());
      return r;
    }
  }
  RLOG("no remake folder (character/pera) found");
  return r;
}

// ------------------------------------------------------------------------------------------------- reading ---

struct Rd {
  const uint8_t* d = nullptr;
  size_t n = 0;
  bool ok(uint64_t o, size_t k) const { return o + k <= n; }
  uint8_t u8(uint64_t o) const { return ok(o, 1) ? d[o] : 0; }
  uint16_t u16(uint64_t o) const { return ok(o, 2) ? uint16_t(d[o] | d[o + 1] << 8) : 0; }
  int16_t s16(uint64_t o) const { return int16_t(u16(o)); }
  uint32_t u32(uint64_t o) const { return ok(o, 4) ? uint32_t(u16(o)) | uint32_t(u16(o + 2)) << 16 : 0; }
  uint64_t u64(uint64_t o) const { return ok(o, 8) ? uint64_t(u32(o)) | uint64_t(u32(o + 4)) << 32 : 0; }
  float f32(uint64_t o) const {
    uint32_t v = u32(o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
  std::string str(uint64_t o) const {
    if (o == 0 || !ok(o, 2)) {
      return {};
    }
    const uint16_t k = u16(o);
    return ok(o + 2, k) ? std::string(reinterpret_cast<const char*>(d + o + 2), k) : std::string();
  }
  std::vector<std::string> dict(uint64_t o) const {
    std::vector<std::string> v;
    if (o == 0) {
      return v;
    }
    const uint32_t c = u32(o + 4);
    for (uint32_t i = 0; i < c && i < 65536; i++) {
      v.push_back(str(u64(o + 8 + 16 * (i + 1) + 8)));
    }
    return v;
  }
};

// a curve: frames, and per key its coefficients (cubic 4, linear 2, step/baked 1), values already scaled
struct Curve {
  int target = 0, kind = 0; // kind: 0 cubic, 1 linear, 2 baked float, 4 step int, 5 baked int, 6 step bool, 7 baked bool
  float start = 0, end = 0;
  std::vector<float> frames, coef;
  float eval(float f) const {
    const int nk = int(frames.size());
    if (nk == 0) {
      return 0;
    }
    const int per = kind == 0 ? 4 : kind == 1 ? 2 : 1;
    if (kind == 2 || kind == 5 || kind == 7) { // baked: one value a frame from start
      int i = int(f - start);
      i = i < 0 ? 0 : i >= nk ? nk - 1 : i;
      return coef[size_t(i)];
    }
    int i = 0;
    while (i + 1 < nk && frames[size_t(i + 1)] <= f) {
      i++;
    }
    const float* c = &coef[size_t(i) * per];
    if (per == 1) {
      return c[0];
    }
    const float f0 = frames[size_t(i)], f1 = i + 1 < nk ? frames[size_t(i + 1)] : end;
    float t = f1 > f0 ? (f - f0) / (f1 - f0) : 0.0f;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    if (per == 2) {
      return c[0] + c[1] * t;
    }
    return c[0] + t * (c[1] + t * (c[2] + t * c[3]));
  }
};

Curve readCurve(const Rd& r, uint64_t o) {
  Curve c;
  const uint64_t fr = r.u64(o), ky = r.u64(o + 8);
  const uint16_t fl = r.u16(o + 0x10), nk = r.u16(o + 0x12);
  c.target = int(r.u32(o + 0x14));
  c.start = r.f32(o + 0x18);
  c.end = r.f32(o + 0x1C);
  c.kind = (fl >> 4) & 7;
  const int ft = fl & 3, kt = (fl >> 2) & 3;
  const bool isInt = c.kind >= 4;
  float scale = r.f32(o + 0x20), offset = r.f32(o + 0x24);
  int ioffset = int(r.u32(o + 0x24));
  if (!isInt && scale == 0.0f) {
    scale = 1.0f;
  }
  const bool baked = c.kind == 2 || c.kind == 5 || c.kind == 7;
  for (int i = 0; i < nk; i++) {
    float f = 0;
    if (!baked) {
      f = ft == 0 ? r.f32(fr + 4 * i) : ft == 1 ? float(r.s16(fr + 2 * i)) / 32.0f : float(r.u8(fr + i));
    }
    c.frames.push_back(f);
  }
  const int per = c.kind == 0 ? 4 : c.kind == 1 ? 2 : 1;
  for (int i = 0; i < nk * per; i++) {
    float v;
    if (c.kind == 6 || c.kind == 7) {
      v = float((r.u8(ky + (i >> 3)) >> (i & 7)) & 1);
    } else if (isInt) {
      const int raw = kt == 0 ? int(r.u32(ky + 4 * i)) : kt == 1 ? r.s16(ky + 2 * i) : int(int8_t(r.u8(ky + i)));
      v = float(raw + ioffset);
    } else {
      const float raw = kt == 0 ? r.f32(ky + 4 * i) : kt == 1 ? float(r.s16(ky + 2 * i)) : float(int8_t(r.u8(ky + i)));
      v = raw * scale + ((i % per) == 0 ? offset : 0.0f);
    }
    c.coef.push_back(v);
  }
  return c;
}

struct Bone {
  std::string name;
  int parent = -1;
  float s[3]{1, 1, 1}, r[4]{0, 0, 0, 1}, t[3]{};
  bool visible = true;
  int shadowType = -1; // its user data's shadow type (-1: none); 9 = a shadow model, cast only (see the shapes)
  // its user data's mask list holds the no-sun-shadow word (449 bones in the dump: bti_01's front floor and walls,
  // the eki battle fences): the remake's sun shadow doesn't fall on it
  bool noSunShadow = false;
  // its user data has the decal-shield key (tou_03's shield planes, the arena doors' and stairs' planes): a
  // decal shield (the bone's user data looked up for that key, beside the reflection and decal keys), never a
  // drawn surface.
  // Drawn, its black planes covered tou_03's stage. $TTYD_REMAKE_SHIELDS=1: drawn (the old way)
  bool decalShield = false;
  // ... the custom-bloom word (element flag 0x20 at +0x50): drawn into the bloom's mesh
  // mask, which takes the set's custom_threshold and custom_power instead
  bool customBloom = false;
  // its user data's mesh fog key (two floats: the mesh fog's thickness scale k1, in the remake's units, and its
  // exponent k2; gfx::MeshFogRenderer's per-shape pair)
  bool fogParams = false;
  float fogK[2] = {1.0f, 1.0f};
};
struct Shape {
  std::string name;
  int mat = 0, bone = 0, skin = 0;
  bool rigidRest = false; // rigid (skin 1) over several bones: bi/bw hold them, positions still bone-local until
                          // loadModel moves them to model space at rest
  std::vector<float> pos, uv, nrm; // xyz, uv, xyz (empty: none)
  std::vector<float> uv1;          // the second UV set (_u1: the baked shadow map's), when its material has one
  std::vector<float> uv3;          // the fourth UV set (_u3: the paper pattern's), when its material draws one
  std::vector<float> uv2;          // the third UV set (_u2: the paper edge's), when its material draws one
  std::vector<uint8_t> clr;       // rgba (maps; empty: white)
  std::vector<uint32_t> idx;
  // a shadow model's triangles (its bone's shadow type 9): never drawn (idx stays empty), cast into the sun shadow
  // (remake_sunshadow.cpp)
  std::vector<uint32_t> castIdx;
  // smooth skinning (skin >= 2): per vertex 4 skeleton matrices (bone indices) and weights; the positions are the
  // bind pose in model space, posed on the CPU each draw
  std::vector<uint16_t> bi;
  std::vector<float> bw;
  float zMid = 0;
  signed char coverFlat = -1; // a backdrop cover that is one flat frame facing sideways (coverAtOwnDepth): -1 unknown
  // its ambient light per vertex (rgba, shown: the probes at each vertex through the tone; GIVTX, drawModel), the
  // key it was made for (place, probes, set) and the frame; empty: the one light a shape
  std::vector<uint8_t> giClr;
  uint64_t giKey = 0;
  unsigned giFrame = 0;
  GXColor giMean{0, 0, 0, 0xFF};
  float giMeanA[3]{}; // (the per-vertex light's HDR mean: the sun's step is taken from it)
  float lo[3]{}, hi[3]{}; // bounds in its bone's space (culling)
  // an object's decal hung above its own model: how far down its bone's y the quad is laid (0: where it hangs),
  // found once, on the first pose drawn
  float decalDrop = 0;
  bool decalDropSet = false;
  // a decal: the model's surface shapes its box lies on (found once, on the first pose drawn); while any of them is
  // hidden (a story step's Before/After group: tik_01's bombed wall), the decal draws only on what is there
  std::vector<int> decalUnder;
  // ... and of those, the ones beside it on its parent bone (the wall it is painted on: a house's Outside/Wall)
  std::vector<int> decalOwn;
  bool decalUnderSet = false;
  bool decalGoneLogged = false;
  // the cached display list (indices into the shape's arrays), for the vertex layout it was made for
  int dlDesc = -1;
  std::vector<uint8_t> dlBuf;
  size_t dlOff = 0;
  uint32_t dlSize = 0;
  // the room light's shadow map draws it with positions and its first UVs alone (remake_3d_api/room_light.inc)
  std::vector<uint8_t> castBuf;
  size_t castOff = 0;
  uint32_t castSize = 0;
};
enum Blend { kOpaque, kTrans, kAdd, kMul };
struct Material {
  std::string name;
  std::vector<std::string> tex; // texture references in order (the first, the colour)
  int texA0 = 0;                // which one is the colour sampler's (_a0)
  Blend blend = kOpaque;        // render info "blend": opaque (alpha-tested), trans, transadd
  bool cullBack = false;        // render info "culling": back
  bool sky = false;             // a sky dome (drawn unlit, behind)
  bool skyGrad = false;         // ...drawn as our gradient (its own picture is a stand-in or an overlay), not its albedo
  bool unlit = false;           // the sky and clouds: no light on them
  bool helper = false;          // an object's projected decal or shadow caster (no render infos, lambert1,
                                // the shadow material, a Cmn_R128G128 first texture): left out of objects
  bool groundShadow = false;    // a character's own ground shadow (the decal material with texture "Shadow", 37 models): the
                                // GameCube draws the shadow; this one sits at the model's feet, so a flyer's floated
                                // as a white plate over a pale box (r62_remakelook: the Paragoomba in battle)
  rmc::Class cls;               // its class (remake_matclass.cpp): decal kind, vertex colours, baked map, alpha test
  int bakeTex = -1;             // the baked shadow map's texture (an index into tex), or -1
  int patternTex = -1;          // the pattern seen through the albedo's alpha (las_10's stars), or -1
  int mulPatternTex = -1;       // the paper pattern multiplied on _u3 (its pattern switch; $TTYD_REMAKE_PATTERN=1), or -1
  // light states (stateHidden()): the one its name carries (_Noon, _Evening, _Night, _Moamoa, _Morning; any case),
  // or -1; for a plain material, the states one of its named variants stands in for (bits); and whether it is a
  // background object's sky or mountains, left out at night
  int8_t state = -1;
  // its metalness (0..1) from a constant data map named Cmn_R<r>G<g>_DM (r/255; 128 is the stand-in every decal and
  // helper wears, so only r > 128 counts): the X-Naut walls are Cmn_R204G179 (0.8 metal, 0.7 rough). 0: not metal
  float metal = 0.0f;
  // its roughness (0..1) from the same data map's G (g/255), when it has one; -1 none. The room light's highlight
  // (port/include/port/room_light.h) shows on the smoother ones
  float rough = -1.0f;
  mutable bool metalLogged = false;
  uint8_t variants = 0;
  bool nightOff = false;
  bool cover = false;           // a backdrop cover (forward/clearcolor, the cover material) drawn as unlit black (coverTex)
  bool noDraw = false;          // never drawn, rooms too: a reflection plane (the reflection materials: an opaque quad with
                                // a dark baked reflection, aji_01's floors), or no colour texture at all (colour
                                // the stand-in albedo with nothing baked under its name: the shadow and light decals,
                                // whose picture is a mask in a later slot; drawn, a parameter map stood in: hei_07's
                                // green quad, aji's flat quads), or a decal (no render infos, below).
                                // $TTYD_REMAKE_DECALS=1 draws the decals and the colourless ones as before.
};
struct BoneAnim {
  int bone = -1;
  uint32_t flags = 0;
  float base[10]{1, 1, 1, 0, 0, 0, 1, 0, 0, 0}; // s xyz, r xyzw, t xyz
  std::vector<Curve> curves;
};
struct TexPat {
  int mat = -1;
  int slot = 0; // the sampler it swaps: 0 the albedo (_a0), 1 the baked map (_m0), 2 another (_d0: not drawn by us)
  int constIdx = -1;
  Curve curve;
  bool hasCurve = false;
};
struct Anim {
  std::string name;
  float frames = 0;
  bool loop = false;
  std::vector<BoneAnim> bones;
  std::vector<TexPat> pats;
  std::vector<std::string> patTex;
  std::vector<std::pair<int, bool>> visBase; // bone, visible
  std::vector<std::pair<int, Curve>> visCurves;
};

struct Tex {
  std::vector<uint8_t> gx; // GX RGBA8 tiles
  GXTexObj obj;
  bool ok = false;
  GXTexObj clampObj; // the same picture, level 0 only and clamped (baked maps: no mips bleeding their black
                     // background across UV-island edges as dark seams)
  GXTexObj skyObj;   // the same picture repeating across, clamped top and bottom (grown sky cards)
  bool flat = false; // one colour throughout (a decal's stand-in footprint: the remake's projection shapes it)
  bool blackRamp = false; // black throughout, one texel wide, alpha varying: a 1-D darkness ramp, no picture
  bool blackMask = false; // grey, opaque, black at every edge texel, white somewhere: a mask on black (the save
                          // block's S, its decal map), not a white-backed picture
  bool linear = false; // gx is linear RGBA8 rows (GX_TF_RGBA8_PC), else GameCube RGBA8 tiles
  bool packed = false; // gx is the remake's own compressed blocks (pcFmt: BC or ASTC, packInto), its stored mips
  GXTexFmt pcFmt = GX_TF_RGBA8_PC;
  bool srcBc1 = false; // stored as BC1 in the remake's file (its alpha on or off), whether packed or decoded here
  bool mip = false;    // gx holds a full mip chain
  int w = 0, h = 0, levels = 0;
};

// one texture prewarm hands to the decoders (prewarm, texture()): its own copy of the texture's bytes (a model freed
// mid-decode takes nothing from under it), decoded by whichever claims it first, a worker or the main thread
struct PrewarmJob {
  std::string want, name, key;
  std::vector<uint8_t> bytes; // the texture's stored bytes (all its levels); freed once decoded
  rtex::Bntx b;               // over `bytes`
  rtex::Texture bt;           // its offsets into `bytes`
  bool keyed = false;
  bool lin = false; // a surface's colour in a UNORM block format (decodeInto)
  uint8_t keyc[3]{};
  int cap = 0; // the tier's texture size when queued (workers never read the tier themselves)
  std::shared_ptr<Tex> t = std::make_shared<Tex>();
  std::atomic<int> state{0}; // 0 queued, 1 being decoded, 2 decoded
  double us = 0;             // the decode's time (written before state 2)
  bool finished = false;     // (main thread) its GX objects made, in sTexShared
};

// the next draw's field item picture (portRemake3dItemDraw): the item's icon on the common item model's paper card, whose
// own picture slot is the stand-in the remake fills with the item's icon at run time; nullptr otherwise
const GXTexObj* sItemAlbedo = nullptr;

struct Model {
  std::string file;
  std::vector<std::string> pattern; // the colour-pattern material's colour variants ("Main_Albedo_<colour>")
  std::vector<uint8_t> raw;
  std::vector<Bone> bones;
  std::vector<int> mtxBone;                    // a skinning matrix index to its bone (smooth, then rigid)
  std::vector<std::array<float, 12>> invBind; // per bone: the inverse of its rest pose (model space)
  std::vector<Shape> shapes;
  std::vector<Material> mats;
  std::vector<Anim> anims;
  std::unordered_map<std::string, int> animByName;
  // textures: the BNTX files that may hold this model's, and what was decoded
  std::vector<std::shared_ptr<std::vector<uint8_t>>> bntxRaw;
  std::vector<rtex::Bntx> bntx;
  std::unordered_map<std::string, std::shared_ptr<Tex>> tex; // (shared between models: sTexShared)
  std::unordered_map<std::string, std::shared_ptr<PrewarmJob>> pending; // prewarm's, not yet drawn (texture())
  float minY = 0, maxY = 0, bbMin[3]{}, bbMax[3]{};
  bool wrap = false;    // map textures repeat
  // a grass tuft's colour key (modelFor's "path#RRGGBB"): the remake's Gobj_Grass* atlas holds a flat cyan square
  // (145,251,255) that the remake's pictures show recoloured; its texels are painted `key` here (keyTexel)
  bool keyed = false;
  uint8_t key[3]{};
  unsigned lastUse = 0; // the room generation it was last drawn in (models not drawn for a room are freed)
  // GameCube animation name (with "@b" in battle) -> the remake's, once looked up
  std::unordered_map<std::string, std::pair<const Anim*, const char*>> animPick;
  std::shared_ptr<rmat::Mats> matAnim; // its material parameters and animations (remake_material.cpp)
  // its textures in Wardrobe colours (remake_tint.cpp): by the colours' key, each texture's copy (null: that texture
  // has none of the coloured parts, drawn as it is); the few keys drawn last kept (two players' Marios, a picker)
  struct Tinted {
    std::unordered_map<std::string, std::unique_ptr<Tex>> tex;
    unsigned lastUse = 0;
  };
  std::map<std::string, Tinted> tinted;
};

void attrRead(const Rd& r, uint64_t at, uint32_t fmt, float* out, int want) {
  const int type = int(fmt >> 8), kind = int(fmt & 0xFF);
  for (int i = 0; i < want; i++) {
    out[i] = 0;
  }
  switch (type) {
  case 0x18: // 32_32_32
  case 0x17: // 32_32
  case 0x19:
    for (int i = 0; i < want && i < (type == 0x17 ? 2 : type == 0x18 ? 3 : 4); i++) {
      out[i] = r.f32(at + 4 * i);
    }
    break;
  case 0x02: // 8
  case 0x09: // 8_8
  case 0x0B: // 8 8 8 8 (four channels)
    for (int i = 0; i < want && i < (type == 0x02 ? 1 : type == 0x09 ? 2 : 4); i++) {
      const uint8_t b = r.u8(at + i);
      out[i] = kind == 2 ? float(int8_t(b)) / 127.0f : kind == 1 ? float(b) / 255.0f : float(b);
    }
    break;
  case 0x0E: { // 10_10_10_2 (normals: signed)
    const uint32_t v = r.u32(at);
    for (int i = 0; i < want && i < 3; i++) {
      int x = int((v >> (10 * i)) & 0x3FF);
      if (kind == 2 && x >= 512) {
        x -= 1024;
      }
      out[i] = kind == 2 ? std::fmax(float(x) / 511.0f, -1.0f) : float(x) / 1023.0f;
    }
    break;
  }
  case 0x0A: // 16
  case 0x12: // 16_16
  case 0x15: // 16_16_16_16
    for (int i = 0; i < want && i < (type == 0x0A ? 1 : type == 0x12 ? 2 : 4); i++) {
      const uint16_t h = r.u16(at + 2 * i);
      if (kind == 5) { // half float
        const int e = (h >> 10) & 31, m = h & 1023;
        float v = e == 0 ? std::ldexp(float(m), -24) : std::ldexp(float(m | 1024), e - 25);
        out[i] = (h & 0x8000) ? -v : v;
      } else {
        out[i] = kind == 2 ? float(int16_t(h)) / 32767.0f : kind == 1 ? float(h) / 65535.0f : float(h);
      }
    }
    break;
  default:
    break;
  }
}

// ------------------------------------------------------------------ materials made for one light state ---
// The Excess Express's cabins carry every state's decals and window shadows at once (materials ending "_Evening",
// "_Night"), and its background record carries a plain mountain beside "_evening" and
// "_Morning" copies on the same geometry. The states, as lightState() names them; "morning" is read as the Smorgs'
// "moamoa" (a GUESS: the remake's own state list has no morning, and rsh's only other daytime state is moamoa).
const char* const kMatStates[] = {"noon", "evening", "night", "moamoa"};
constexpr int kMatStateNight = 2;

// the state a material's name ends a "_<state>" word with (any case), or -1; `base` is the name without it
int matStateOf(const std::string& name, std::string* base) {
  std::string s = name;
  for (char& c : s) {
    c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  }
  static const std::pair<const char*, int> kTokens[] = {
      {"#h9cb7a873b4467a68", 0}, {"#h56d2110146b139f6", 1}, {"#h635f706ac1feca90", 2}, {"_moamoa", 3}, {"_morning", 3}};
  for (const auto& [tok0, st] : kTokens) {
    const char* tok = rtNameOf(tok0);
    const size_t n = std::strlen(tok);
    for (size_t at = s.find(tok); at != std::string::npos; at = s.find(tok, at + 1)) {
      const size_t e = at + n;
      if (e == s.size() || s[e] == '_') {
        if (base != nullptr) {
          *base = name.substr(0, at) + name.substr(e);
        }
        return st;
      }
    }
  }
  return -1;
}

// after a model's materials are read: each one's state, the plain materials its variants stand in for, and a
// background object's sky and mountains (it has no night copies; owner #8's call: hidden at night)
void matStatesTag(Model& m) {
  const bool bg = m.file.rfind("Mobj_Bg", 0) == 0;
  for (Material& mt : m.mats) {
    std::string base;
    mt.state = int8_t(matStateOf(mt.name, &base));
    if (mt.state >= 0) {
      for (Material& plain : m.mats) {
        if (plain.name == base) {
          plain.variants = uint8_t(plain.variants | (1u << mt.state));
        }
      }
    }
    mt.nightOff = bg && (mt.name.find("Sky") != std::string::npos || mt.name.find("Mountain") != std::string::npos);
  }
}

// model `modelIndex` of the file (an effect file's G3PR holds one per primitive, 0x78 apart) from `data` (m.raw, or
// bytes kept elsewhere)
bool parseBfresAt(Model& m, const uint8_t* data, size_t size, int modelIndex) {
  Rd r{data, size};
  if (size < 0x100 || std::memcmp(data, "FRES    ", 8) != 0) {
    return false;
  }
  if (modelIndex < 0 || modelIndex >= int(r.u16(0xDC))) {
    return false;
  }
  const uint64_t mdl = r.u64(0x28) + uint64_t(modelIndex) * 0x78;
  if (!r.ok(mdl, 4) || std::memcmp(data + mdl, "FMDL", 4) != 0) {
    return false;
  }
  // the buffers: the memory pool's data (the relocation table's last section)
  const uint64_t pool = r.u64(r.u64(0xB0) + 8); // (the buffer info: its data offset)
  const uint64_t sk = r.u64(mdl + 0x18);
  const uint16_t nBones = r.u16(sk + 0x3A) ? r.u16(sk + 0x3A) : 0;
  const auto boneNames = r.dict(r.u64(sk + 8));
  const uint64_t boneArr = r.u64(sk + 0x10);
  for (size_t i = 0; i < boneNames.size(); i++) {
    const uint64_t b = boneArr + i * 0x60;
    Bone bn;
    bn.name = r.str(r.u64(b));
    bn.parent = r.u16(b + 0x2A) == 0xFFFF ? -1 : r.u16(b + 0x2A);
    const uint32_t fl = r.u32(b + 0x34);
    bn.visible = (fl & 1) != 0;
    for (int k = 0; k < 3; k++) {
      bn.s[k] = r.f32(b + 0x38 + 4 * k);
      bn.t[k] = r.f32(b + 0x54 + 4 * k);
    }
    for (int k = 0; k < 4; k++) {
      bn.r[k] = r.f32(b + 0x44 + 4 * k);
    }
    // its skinning matrix indices (smooth, rigid; -1 none): the vertices' _i0 name these
    for (const int16_t mi : {int16_t(r.u16(b + 0x2C)), int16_t(r.u16(b + 0x2E))}) {
      if (mi >= 0 && mi < 4096) {
        if (m.mtxBone.size() <= size_t(mi)) {
          m.mtxBone.resize(size_t(mi) + 1, -1);
        }
        m.mtxBone[size_t(mi)] = int(i);
      }
    }
    // its user data (0x40 each: name, data, count u32 @0x10, type u8 @0x14: 0 int): the shadow type
    if (const uint64_t ud = r.u64(b + 0x10), ua = r.u64(b + 8); ud != 0 && ua != 0) {
      const auto keys = r.dict(ud);
      for (size_t k = 0; k < keys.size() && k < 64; k++) {
        const uint64_t e = ua + uint64_t(k) * 0x40;
        const std::string key = r.str(r.u64(e));
        if (rtNameEq("#hc4d9f900a89729c3", key.c_str())) {
          static const bool shields = envOn("TTYD_REMAKE_SHIELDS");
          bn.decalShield = !shields;
        } else if (rtNameEq("#h9b7aa806d546a3e9", key.c_str()) && r.u8(e + 0x14) == 0 && r.u32(e + 0x10) >= 1) {
          bn.shadowType = int(r.u32(r.u64(e + 8)));
        } else if (rtNameEq("#he51fe6d9667cc708", key.c_str()) && (r.u8(e + 0x14) == 2 || r.u8(e + 0x14) == 3)) {
          // (strings: the mask words, one or several)
          const uint64_t dp = r.u64(e + 8);
          for (uint32_t j = 0; j < r.u32(e + 0x10) && j < 8; j++) {
            const std::string sm = r.str(r.u64(dp + 8 * uint64_t(j)));
            if (rtNameEq("#h05ce3b969791d6b3", sm.c_str())) {
              bn.noSunShadow = true;
            } else if (rtNameEq("#h36e8f3109f60ba39", sm.c_str())) {
              bn.customBloom = true;
              static int cbTold = 0;
              if (cbTold < 20) {
                cbTold++;
                RLOG("bloom mask: a custom bloom bone (%s)", bn.name.c_str());
              }
            }
          }
        } else if (rtNameEq("#hbbc6e17f9c60388a", key.c_str()) && r.u8(e + 0x14) == 1 && r.u32(e + 0x10) >= 2) {
          const uint64_t dp = r.u64(e + 8);
          bn.fogParams = true;
          bn.fogK[0] = r.f32(dp);
          bn.fogK[1] = r.f32(dp + 4);
        }
      }
    }
    m.bones.push_back(bn);
  }
  (void)nBones;
  // a model with its words in every language (the save block's letter: a "LANG" bone with one group per language,
  // "de__", "en_US__", "ja__" ...; all are visible at rest, so the 13 letters and shells drew over each other and the
  // block came out black with a white S): only the game's language shows, else US English, else the first. Each
  // LANG bone is its own set: gor_03's casino sign has a second LANG bone with its own language groups (the sweep
  // o18/varsweep.py: the save block, DSNAnswerSeat, the casino x2, pik_04's inn, a shop board, ElectricMOTA/B/C).
  // The language the files were authored in is also the only group at full size: the save block's de__, en_US__ ...
  // rest at scale 0 and only ja__ at 1 (the player's group has to be sized up). Shown at scale 0, the US
  // block's rainbow panels (its outside material's aurora picture) collapsed to a point and the block drew as its black
  // backing with the white inner box through the S cut-out. The kept group takes the authored one's size (its
  // animations' keyed scale too, below); $TTYD_REMAKE_LANGSCALE=0 leaves the sizes as stored (the old look).
  std::vector<std::pair<size_t, std::array<float, 3>>> langSized; // kept groups resized: bone, size
  {
    std::map<int, std::vector<size_t>> sets; // LANG bone -> its language groups
    for (size_t i = 0; i < m.bones.size(); i++) {
      const int p = m.bones[i].parent;
      if (p < 0 || size_t(p) >= m.bones.size() || m.bones[size_t(p)].name.rfind("LANG", 0) != 0) {
        continue;
      }
      std::string n = m.bones[i].name;
      while (!n.empty() && n.back() >= '0' && n.back() <= '9') {
        n.pop_back();
      }
      if (n.size() > 2 && n.compare(n.size() - 2, 2, "__") == 0) {
        sets[p].push_back(i);
      }
    }
    const char* want = portRemake3dLang();
    for (const auto& set : sets) {
      const std::vector<size_t>& langs = set.second;
      size_t keep = langs[0];
      bool found = false;
      for (const char* w : {want, "en_US__"}) {
        for (size_t i : langs) {
          std::string n = m.bones[i].name;
          while (!n.empty() && n.back() >= '0' && n.back() <= '9') {
            n.pop_back();
          }
          if (!found && w != nullptr && n == w) {
            keep = i;
            found = true;
          }
        }
      }
      for (size_t i : langs) {
        m.bones[i].visible = i == keep;
      }
      static const bool langScale = [] {
        const char* e = envGet("TTYD_REMAKE_LANGSCALE");
        return e == nullptr || e[0] != '0';
      }();
      Bone& kb = m.bones[keep];
      // ("0" is 1e-6 in the files: the save block's en_US__ rests at 0.000001, so an exact test never fired and the US
      // rainbow panels stayed collapsed; anything under a thousandth counts as folded away)
      auto folded = [](const float* s) {
        return std::fabs(s[0]) < 1.0e-3f && std::fabs(s[1]) < 1.0e-3f && std::fabs(s[2]) < 1.0e-3f;
      };
      if (langScale && folded(kb.s)) {
        std::array<float, 3> size = {1.0f, 1.0f, 1.0f};
        for (size_t i : langs) {
          const Bone& b = m.bones[i];
          if (!folded(b.s)) {
            size = {b.s[0], b.s[1], b.s[2]}; // (the authored language's: ja__ at 1)
            break;
          }
        }
        for (int k = 0; k < 3; k++) {
          kb.s[k] = size[size_t(k)];
        }
        langSized.emplace_back(keep, size);
      }
    }
  }
  const uint16_t nShapes = r.u16(mdl + 0x6A), nMats = r.u16(mdl + 0x6C);
  const uint64_t matArr = r.u64(mdl + 0x38);
  for (int i = 0; i < nMats; i++) {
    const uint64_t o = matArr + uint64_t(i) * 0xA8;
    Material mt;
    mt.name = r.str(r.u64(o + 8));
    const int nTex = r.u8(o + 0x9D);
    const uint64_t texNames = r.u64(o + 0x30);
    for (int k = 0; k < nTex; k++) {
      mt.tex.push_back(r.str(r.u64(texNames + 8 * k)));
    }
    // the colour sampler: the first texture that isn't a stand-in
    mt.texA0 = 0;
    for (int k = 0; k < nTex; k++) {
      if (mt.tex[size_t(k)].find("Dummy") == std::string::npos) {
        mt.texA0 = k;
        break;
      }
    }
    // its class, from its own shader program, options, render infos and samplers (remake_matclass.cpp: the census of
    // every material in the player's files decided the rules): blending, culling, alpha test, decal kinds, fog cards,
    // covers, the grass boxes, the baked shadow map
    mt.cls = rmc::read(data, size, o, false);
    const rmc::Class& cl = mt.cls;
    mt.blend = cl.blend == rmc::Blend::Trans ? kTrans
               : cl.blend == rmc::Blend::Add ? kAdd
               : cl.blend == rmc::Blend::Mul ? kMul
                                             : kOpaque;
    // a screen model's shadow (ui/basic, a material named for a shadow: the stage curtain's Mt_Shadow and
    // Mt_CurtainUpperShadow, white where nothing is shaded) multiplies what is under it; drawn opaque it was white
    // cards behind the valance's panels and a white band under them
    if (cl.program == "ui/basic" && mt.blend == kOpaque && mt.name.find("Shadow") != std::string::npos) {
      mt.blend = kMul;
    }
    mt.cullBack = cl.cullBack;
    const bool decal = cl.kind == rmc::Kind::DecalAdd || cl.kind == rmc::Kind::DecalMul ||
                       cl.kind == rmc::Kind::DecalMM || cl.kind == rmc::Kind::DecalAlbedo;
    // the colour sampler is _a0 itself when it is the stand-in (a colour baked under the material's name, below, or
    // nothing: the first non-stand-in was a parameter map, hei_07's green quad); a multimap decal's picture is its _m0
    if (cl.colourSlot >= 0 && cl.colourSlot < nTex &&
        (decal || mt.tex[size_t(cl.colourSlot)].find("Dummy_AM") != std::string::npos)) {
      mt.texA0 = cl.colourSlot;
    }
    mt.bakeTex = cl.bakeSlot >= 0 && cl.bakeSlot < nTex ? cl.bakeSlot : -1;
    mt.patternTex = cl.patternSlot >= 0 && cl.patternSlot < nTex ? cl.patternSlot : -1;
    mt.mulPatternTex = cl.mulPatternSlot >= 0 && cl.mulPatternSlot < nTex ? cl.mulPatternSlot : -1;
    // objects: their shadow casters and stand-in shapes stay out (decals are drawn now, as on rooms)
    mt.helper = mt.name == "lambert1" || rtNamePrefixIs(mt.name.c_str(), "#p3e251e8d4271f185", 9) ||
                (!decal && !mt.tex.empty() && mt.tex[0].rfind("Cmn_R128G128", 0) == 0) ||
                (!decal && r.u16(o + 0x9A) == 0);
    mt.groundShadow = rtNameEq("#h1ce7ead5cc60216a", mt.name.c_str()) && !mt.tex.empty() && mt.tex[0] == "Shadow";
    for (const std::string& tn : mt.tex) {
      int mr = 0, mg = 0;
      char tail[8] = {};
      if (std::sscanf(tn.c_str(), "Cmn_R%dG%d%7s", &mr, &mg, tail) == 3 && std::strcmp(tail, "_DM") == 0) {
        mt.metal = mr > 128 ? std::clamp(float(mr) / 255.0f, 0.0f, 1.0f) : 0.0f;
        // (a G of 128, the stand-in, or near 0, a map with no roughness in it: none)
        mt.rough = mr > 128 || (mg != 128 && mg > 20) ? std::clamp(float(mg) / 255.0f, 0.0f, 1.0f) : -1.0f;
        break;
      }
    }
    if (rtNameEq("#h2d8dd355b2d89df6", mt.name.c_str())) {
      m.pattern = mt.tex; // a list of the colour variants, not a drawn surface
      mt.helper = true;
    }
    // left out by class: fog cards (a depth-faded card in the remake's pictures; drawn opaque, mri_00's cream wall),
    // backdrop covers (clearcolor), the grass boxes (filled by grassLoad), decals with no picture; and by name,
    // reflection planes (the reflection materials: base/base quads of a dark baked reflection, aji_01's floors).
    // $TTYD_REMAKE_DECALS=1 draws decals as plain surfaces again (the old look); $TTYD_REMAKE_NODECALS=1 leaves them out.
    static const bool decalsPlain = envOn("TTYD_REMAKE_DECALS"), noDecals = envOn("TTYD_REMAKE_NODECALS");
    if (decal && decalsPlain) {
      mt.blend = kOpaque;
      mt.cls.kind = rmc::Kind::Surface;
    }
    // ($TTYD_REMAKE_COVERS=1 draws the clearcolor covers as surfaces, for A/B)
    static const bool covers = envOn("TTYD_REMAKE_COVERS");
    // the backdrop covers: a frame in front of the room (muj_11's cover: 8 vertices, outer 48.5 x 40, a window
    // x -17.8..9.8, y -8.8..8.1, on bone Cover at z 10, the room's front) that paints the clear colour outside the
    // stage's opening. Left out, the GameCube's clear colour showed there: muj_11/muj_12's band below the floor
    // drew pure green (0,255,0) where the GameCube shows black. Drawn as unlit black (the remake's clear colour is
    // not in the dump: black is the GameCube's look there). $TTYD_REMAKE_COVERBLACK=0: left out (the old way)
    static const bool coverBlack = [] {
      const char* e = envGet("TTYD_REMAKE_COVERBLACK");
      return e == nullptr || e[0] != '0';
    }();
    // Only a room's own covers: a placed object's (the Pianta Parlor's unfolded house: covers in the
    // shape of its props, which the GameCube's kept props stand inside) drew black over the props, so the Pianta, the
    // slot machines and the palm showed as black silhouettes; left out as before. $TTYD_REMAKE_OBJCOVER=1: black too
    static const bool objCover = envOn("TTYD_REMAKE_OBJCOVER");
    const bool objectFile = m.file.rfind("Mobj_", 0) == 0 || m.file.rfind("Gobj_", 0) == 0;
    if (cl.kind == rmc::Kind::Cover && coverBlack && !covers && (!objectFile || objCover)) {
      mt.cover = true;
      mt.cls.kind = rmc::Kind::Surface;
      mt.cls.unlit = true;
      mt.cls.bakeSlot = -1;
      mt.cls.bakeWant = false;
      mt.blend = kOpaque;
    }
    // (the reflection cards under other names: the numbered reflect materials (win_00..06, mri_01..20, gra_00..06,
    // dou_00/02, usu_01: a unit quad on a scaled bone, an opaque picture of the room's own reflection: win_00's is the
    // sky with the fence row, stood in front of the hedges and pearl strands and hid them), bom_04's misspelt
    // and the misspelt and "_ReflectionPlane" ones. Not the puddle's (jin_09, trans) or the transadd
    // sheens (cushions, wood tiles). $TTYD_REMAKE_REFLECTCARDS=1 draws them (the old way)
    static const bool reflectCards = envOn("TTYD_REMAKE_REFLECTCARDS");
    const bool reflectCard = [&] {
      const std::string& n = mt.name;
      if (rtNamePrefixIs(n.c_str(), "#pb825aaf7863d8cb6", 10) && n.find_first_not_of("0123456789", 10) == std::string::npos) {
        return true; // the reflect material and its numbered copies
      }
      return n.rfind("Mt_Refrection", 0) == 0 || n.find("_ReflectionPlane") != std::string::npos;
    }();
    mt.noDraw = rtNamePrefixIs(mt.name.c_str(), "#p0cb8074554e5c918", 13) || rtNamePrefixIs(mt.name.c_str(), "#p5f991ab2d36d7e78", 10) ||
                (reflectCard && !reflectCards) ||
                rtNameEq("#h14d1815f3662d05b", mt.name.c_str()) || cl.kind == rmc::Kind::Fog || (cl.kind == rmc::Kind::Cover && !covers) ||
                (cl.kind == rmc::Kind::Hidden && !decalsPlain) || (decal && noDecals);
    // (diagnosis: $TTYD_REMAKE_HIDEMAT="<material>,<material>": materials whose name holds one of these, left out)
    bool hiddenByName = false;
    if (const char* e = envGet("TTYD_REMAKE_HIDEMAT"); e != nullptr) {
      for (const char* t = e; *t != '\0';) {
        const char* c = std::strchr(t, ',');
        const std::string one = c != nullptr ? std::string(t, size_t(c - t)) : std::string(t);
        if (!one.empty() && mt.name.find(one) != std::string::npos) {
          mt.noDraw = true;
          hiddenByName = true;
        }
        t = c != nullptr ? c + 1 : "";
      }
    }
    mt.sky = mt.name.find("Sky") != std::string::npos;
    // the sky's colour: forward/base and base/base skies paint it in their albedo (no gradient parameter in their
    // shader: muj_00's sky picture is a 1x64 blue ramp on the dome's v, aaa_00's a teal picture, pik_02's one pale blue,
    // gon_01's dark navy), drawn as painted like the clouds. Our gradient stays where the albedo is a stand-in (gon_00)
    // or the sky is an emission overlay (ext_emission_trans: gor_01's long sky is mostly clear black), and everywhere
    // with $TTYD_REMAKE_SKY set (its colours) or $TTYD_REMAKE_SKYGRAD=1 (the old look: muj_00's horizon went white)
    static const bool skyGradAll = envOn("TTYD_REMAKE_SKYGRAD") || envGet("TTYD_REMAKE_SKY") != nullptr;
    mt.skyGrad = mt.sky && (skyGradAll || mt.tex.empty() ||
                            mt.tex[size_t(mt.texA0)].find("Dummy") != std::string::npos ||
                            mt.cls.program.rfind("ext/", 0) == 0);
    mt.unlit = mt.sky || mt.name.find("Cloud") != std::string::npos || mt.cls.unlit; // (as painted; decals that add or darken)
    m.mats.push_back(mt);
  }
  matStatesTag(m);
  const uint64_t shArr = r.u64(mdl + 0x28);
  for (int i = 0; i < nShapes; i++) {
    const uint64_t so = shArr + uint64_t(i) * 0x60;
    Shape s;
    s.name = r.str(r.u64(so + 8));
    s.mat = r.u16(so + 0x52);
    s.bone = r.u16(so + 0x54);
    const uint64_t fv = r.u64(so + 0x10), me = r.u64(so + 0x18);
    s.skin = r.u8(fv + 0x54);
    const int nAttr = r.u8(fv + 0x4C), nBuf = r.u8(fv + 0x4D);
    const uint32_t nVtx = r.u32(fv + 0x50);
    std::vector<uint64_t> bufAt(static_cast<size_t>(nBuf));
    uint64_t at = pool + r.u32(fv + 0x48);
    for (int b = 0; b < nBuf; b++) {
      bufAt[size_t(b)] = at;
      const uint32_t sz = r.u32(r.u64(fv + 0x30) + 16 * b);
      at += (sz + 7) & ~7u;
    }
    struct A {
      uint32_t fmt;
      int off, buf;
    };
    std::map<std::string, A> attrs;
    const uint64_t aArr = r.u64(fv + 8);
    for (int k = 0; k < nAttr; k++) {
      const uint64_t ao = aArr + 16 * k;
      attrs[r.str(r.u64(ao))] = A{r.u32(ao + 8), r.u16(ao + 0xC), r.u16(ao + 0xE)};
    }
    auto stride = [&](int b) { return r.u32(r.u64(fv + 0x38) + 16 * b); };
    s.pos.resize(size_t(nVtx) * 3);
    s.uv.resize(size_t(nVtx) * 2);
    const auto pa = attrs.find("_p0"), ua = attrs.find("_u0"), ca = attrs.find("_c0"), na = attrs.find("_n0");
    if (pa == attrs.end()) {
      continue;
    }
    const auto u1a = attrs.find("_u1");
    if (u1a != attrs.end() && s.mat < int(m.mats.size()) &&
        (m.mats[size_t(s.mat)].bakeTex >= 0 || m.mats[size_t(s.mat)].cls.bakeWant)) {
      s.uv1.resize(size_t(nVtx) * 2);
      for (uint32_t v = 0; v < nVtx; v++) {
        attrRead(r, bufAt[size_t(u1a->second.buf)] + uint64_t(v) * stride(u1a->second.buf) + u1a->second.off,
                 u1a->second.fmt, &s.uv1[size_t(v) * 2], 2);
      }
    }
    const auto u3a = attrs.find("_u3");
    if (u3a != attrs.end() && s.mat < int(m.mats.size()) && m.mats[size_t(s.mat)].mulPatternTex >= 0) {
      s.uv3.resize(size_t(nVtx) * 2);
      for (uint32_t v = 0; v < nVtx; v++) {
        attrRead(r, bufAt[size_t(u3a->second.buf)] + uint64_t(v) * stride(u3a->second.buf) + u3a->second.off,
                 u3a->second.fmt, &s.uv3[size_t(v) * 2], 2);
      }
    }
    const auto u2a = attrs.find("_u2");
    if (u2a != attrs.end() && s.mat < int(m.mats.size()) && m.mats[size_t(s.mat)].cls.edge) {
      s.uv2.resize(size_t(nVtx) * 2);
      for (uint32_t v = 0; v < nVtx; v++) {
        attrRead(r, bufAt[size_t(u2a->second.buf)] + uint64_t(v) * stride(u2a->second.buf) + u2a->second.off,
                 u2a->second.fmt, &s.uv2[size_t(v) * 2], 2);
      }
    }
    const auto ia = attrs.find("_i0"), wa = attrs.find("_w0");
    if (s.skin >= 2 && ia != attrs.end()) {
      s.bi.resize(size_t(nVtx) * 4, 0);
      s.bw.resize(size_t(nVtx) * 4, 0.0f);
      const int nk = std::min<int>(s.skin, 4);
      for (uint32_t v = 0; v < nVtx; v++) {
        float iv[4] = {0, 0, 0, 0}, wv[4] = {1, 0, 0, 0};
        attrRead(r, bufAt[size_t(ia->second.buf)] + uint64_t(v) * stride(ia->second.buf) + ia->second.off,
                 ia->second.fmt, iv, nk);
        if (wa != attrs.end()) {
          attrRead(r, bufAt[size_t(wa->second.buf)] + uint64_t(v) * stride(wa->second.buf) + wa->second.off,
                   wa->second.fmt, wv, nk);
        }
        float sum = 0;
        for (int k = 0; k < nk; k++) {
          sum += wv[k];
        }
        for (int k = 0; k < nk; k++) {
          s.bi[size_t(v) * 4 + size_t(k)] = uint16_t(iv[k]);
          s.bw[size_t(v) * 4 + size_t(k)] = sum > 0 ? wv[k] / sum : (k == 0 ? 1.0f : 0.0f);
        }
      }
    }
    // rigid skinning (one influence): the vertices sit in the space of the bone their _i0 names through the rigid
    // matrix list, which need not be the shape's own bone. nok_00's inn: its wall flowers and the window
    // hang on bones of their own but are skinned to the inn's joint bone, the
    // unfold joint; drawn on their own bones they sat 3.6 left and 4 up, over the window: the black leaf "scorch"
    // and the swung shutter (r60_houses (d)). A shape on one such bone takes it as its bone; one spread over several
    // stays as it was (logged). $TTYD_REMAKE_RIGID=0 = the old way
    static const bool rigidOn = [] {
      const char* e = envGet("TTYD_REMAKE_RIGID");
      return e == nullptr || e[0] != '0';
    }();
    if (rigidOn && s.skin == 1 && ia != attrs.end()) {
      int one = -2;
      bool mixed = false;
      for (uint32_t v = 0; v < nVtx && !mixed; v++) {
        float iv[4] = {0, 0, 0, 0};
        attrRead(r, bufAt[size_t(ia->second.buf)] + uint64_t(v) * stride(ia->second.buf) + ia->second.off,
                 ia->second.fmt, iv, 1);
        const size_t mi = size_t(iv[0]);
        const int b = mi < m.mtxBone.size() ? m.mtxBone[mi] : -1;
        if (b < 0 || (one >= 0 && b != one)) {
          mixed = true;
        } else {
          one = b;
        }
      }
      if (!mixed && one >= 0 && one != s.bone && size_t(one) < m.bones.size()) {
        RLOG("rigid %s %s: on bone %s (was %s)", m.file.c_str(), s.name.c_str(), m.bones[size_t(one)].name.c_str(),
             s.bone >= 0 && size_t(s.bone) < m.bones.size() ? m.bones[size_t(s.bone)].name.c_str() : "?");
        s.bone = one;
      } else if (mixed) {
        // spread over several bones (the POW block's boxes, the fire flower's leaves, aji's battle walls): skinned
        // with one full weight each; loadModel moves the vertices to model space at rest (rigidRest)
        s.bi.assign(size_t(nVtx) * 4, 0);
        s.bw.assign(size_t(nVtx) * 4, 0.0f);
        bool bad = false;
        for (uint32_t v = 0; v < nVtx; v++) {
          float iv[4] = {0, 0, 0, 0};
          attrRead(r, bufAt[size_t(ia->second.buf)] + uint64_t(v) * stride(ia->second.buf) + ia->second.off,
                   ia->second.fmt, iv, 1);
          const size_t mi = size_t(iv[0]);
          bad = bad || mi >= m.mtxBone.size() || m.mtxBone[mi] < 0;
          s.bi[size_t(v) * 4] = uint16_t(mi);
          s.bw[size_t(v) * 4] = 1.0f;
        }
        if (bad) {
          s.bi.clear();
          s.bw.clear();
          RLOG("rigid %s %s: over several bones, one unknown: left on its own", m.file.c_str(), s.name.c_str());
        } else {
          s.rigidRest = true;
        }
      }
    }
    if (ca != attrs.end()) {
      s.clr.resize(size_t(nVtx) * 4);
    }
    if (na != attrs.end()) {
      s.nrm.resize(size_t(nVtx) * 3);
    }
    for (uint32_t v = 0; v < nVtx; v++) {
      attrRead(r, bufAt[size_t(pa->second.buf)] + uint64_t(v) * stride(pa->second.buf) + pa->second.off,
               pa->second.fmt, &s.pos[size_t(v) * 3], 3);
      for (int k = 0; k < 3; k++) {
        const float c = s.pos[size_t(v) * 3 + k];
        s.lo[k] = v == 0 ? c : std::fmin(s.lo[k], c);
        s.hi[k] = v == 0 ? c : std::fmax(s.hi[k], c);
      }
      if (na != attrs.end()) {
        attrRead(r, bufAt[size_t(na->second.buf)] + uint64_t(v) * stride(na->second.buf) + na->second.off,
                 na->second.fmt, &s.nrm[size_t(v) * 3], 3);
      }
      if (ua != attrs.end()) {
        attrRead(r, bufAt[size_t(ua->second.buf)] + uint64_t(v) * stride(ua->second.buf) + ua->second.off,
                 ua->second.fmt, &s.uv[size_t(v) * 2], 2);
      }
      if (ca != attrs.end()) {
        float c[4];
        attrRead(r, bufAt[size_t(ca->second.buf)] + uint64_t(v) * stride(ca->second.buf) + ca->second.off,
                 ca->second.fmt, c, 4);
        for (int k = 0; k < 4; k++) {
          s.clr[size_t(v) * 4 + k] = uint8_t(std::fmin(std::fmax(c[k], 0.0f), 1.0f) * 255.0f + 0.5f);
        }
      }
    }
    // the first mesh (the finest level of detail): triangles
    const uint32_t prim = r.u32(me + 0x24), ifmt = r.u32(me + 0x28), nIdx = r.u32(me + 0x2C);
    const uint32_t first = r.u32(me + 0x30);
    const uint64_t ib = pool + r.u32(me + 0x20);
    if (prim != 3) {
      RLOG("%s: primitive %u not drawn", s.name.c_str(), prim);
      continue;
    }
    for (uint32_t k = 0; k < nIdx; k++) {
      const uint32_t ix = first + (ifmt == 2 ? r.u32(ib + 4 * k) : ifmt == 1 ? r.u16(ib + 2 * k) : r.u8(ib + k));
      s.idx.push_back(ix < nVtx ? ix : 0);
    }
    s.idx.resize(s.idx.size() / 3 * 3);
    // a shadow model: its bone's user data says shadow type 9 (the visible parts say 1, 0, 8 or nothing). The remake
    // casts its real-time sun shadow from it and never draws it in the colour pass: 338 of the dump's 357 are on
    // the shadow material / lambert1 (helpers, never drawn here either) and all are named so ("<part>_SM", "SM1" and
    // the like). The other 19 wear a real material and drew as a second copy of their part: hei's battle
    // Mobj_heiMountain1 (its _SM shapes, the part extruded back with its front where the hill's front is, so the
    // two fought for the depth and hei_00's battle hill showed the pines behind it through it), Mobj_mujRockB
    // (its _SM shapes), Mobj_mujTreasureA (SM1/SM2), Mobj_tikTownA (SM1-4), the theatre floors bti_01..04
    // and the shadow shapes of gon_10, moo_06 and hei_08. The port has no sun shadow map (the
    // remake's shadows come through the baked maps and the game's own shadows), so they are left out of every pass.
    // $TTYD_REMAKE_SHADOWMESH=1 draws them (the old way)
    // The same for the blocks' and coins' own shadow models (shadow type 5: the blocks' shadow shapes,
    // SwitchBlockFlow; shadow type 2: the coins' and fake stars'), all the shadow material or
    // lambert1. (Shadow type 4 is a character's ground shadow, the Shadow model's decal: not a caster.)
    if (s.bone >= 0 && size_t(s.bone) < m.bones.size() && !s.idx.empty()) {
      const int st = m.bones[size_t(s.bone)].shadowType;
      static const bool drawShadowMesh = envOn("TTYD_REMAKE_SHADOWMESH");
      if ((st == 9 && !drawShadowMesh) || st == 5 || st == 2) {
        RLOG("%s: shadow model (shadow type %d), not drawn; casts the sun shadow", s.name.c_str(), st);
        s.castIdx.swap(s.idx);
      }
    }
    if (nVtx <= 0xFFFF) {
      m.shapes.push_back(std::move(s));
      continue;
    }
    // more vertices than 16-bit indices reach: split into parts that each use fewer
    std::vector<int32_t> remap(nVtx, -1);
    Shape part;
    auto flush = [&]() {
      if (!part.idx.empty()) {
        m.shapes.push_back(std::move(part));
      }
      part = Shape();
      std::fill(remap.begin(), remap.end(), -1);
    };
    for (size_t t = 0; t < s.idx.size(); t += 3) {
      if (part.pos.size() / 3 + 3 > 0xFFFF) {
        flush();
      }
      if (part.pos.empty()) {
        part.name = s.name;
        part.mat = s.mat;
        part.bone = s.bone;
        part.skin = s.skin;
        std::memcpy(part.lo, s.lo, sizeof s.lo);
        std::memcpy(part.hi, s.hi, sizeof s.hi);
      }
      for (int c = 0; c < 3; c++) {
        const uint32_t v = s.idx[t + size_t(c)];
        if (remap[v] < 0) {
          remap[v] = int32_t(part.pos.size() / 3);
          part.pos.insert(part.pos.end(), &s.pos[size_t(v) * 3], &s.pos[size_t(v) * 3] + 3);
          part.uv.insert(part.uv.end(), &s.uv[size_t(v) * 2], &s.uv[size_t(v) * 2] + 2);
          if (!s.uv1.empty()) {
            part.uv1.insert(part.uv1.end(), &s.uv1[size_t(v) * 2], &s.uv1[size_t(v) * 2] + 2);
          }
          if (!s.uv3.empty()) {
            part.uv3.insert(part.uv3.end(), &s.uv3[size_t(v) * 2], &s.uv3[size_t(v) * 2] + 2);
          }
          if (!s.uv2.empty()) {
            part.uv2.insert(part.uv2.end(), &s.uv2[size_t(v) * 2], &s.uv2[size_t(v) * 2] + 2);
          }
          if (!s.nrm.empty()) {
            part.nrm.insert(part.nrm.end(), &s.nrm[size_t(v) * 3], &s.nrm[size_t(v) * 3] + 3);
          }
          if (!s.clr.empty()) {
            part.clr.insert(part.clr.end(), &s.clr[size_t(v) * 4], &s.clr[size_t(v) * 4] + 4);
          }
          if (!s.bi.empty()) {
            part.bi.insert(part.bi.end(), &s.bi[size_t(v) * 4], &s.bi[size_t(v) * 4] + 4);
            part.bw.insert(part.bw.end(), &s.bw[size_t(v) * 4], &s.bw[size_t(v) * 4] + 4);
          }
        }
        part.idx.push_back(uint32_t(remap[v]));
      }
    }
    flush();
  }
  // skeletal animations, texture patterns, visibility
  const uint16_t nSka = r.u16(0xE2), nMaa = r.u16(0xE4), nBva = r.u16(0xE6);
  auto boneIndex = [&](const std::string& n) {
    for (size_t i = 0; i < m.bones.size(); i++) {
      if (m.bones[i].name == n) {
        return int(i);
      }
    }
    return -1;
  };
  auto matIndex = [&](const std::string& n) {
    for (size_t i = 0; i < m.mats.size(); i++) {
      if (m.mats[i].name == n) {
        return int(i);
      }
    }
    return -1;
  };
  const uint64_t skaArr = r.u64(0x58);
  for (int i = 0; i < nSka; i++) {
    const uint64_t o = skaArr + uint64_t(i) * 0x50;
    Anim a;
    a.name = r.str(r.u64(o + 8));
    a.loop = (r.u32(o + 4) & 4) != 0;
    a.frames = float(r.u32(o + 0x40));
    const uint64_t ba = r.u64(o + 0x28);
    for (int k = 0; k < r.u16(o + 0x4C); k++) {
      const uint64_t bo = ba + uint64_t(k) * 0x38;
      BoneAnim b;
      b.bone = boneIndex(r.str(r.u64(bo)));
      b.flags = r.u32(bo + 0x28);
      if (b.bone >= 0) {
        const Bone& rb = m.bones[size_t(b.bone)];
        float def[10] = {rb.s[0], rb.s[1], rb.s[2], rb.r[0], rb.r[1], rb.r[2], rb.r[3], rb.t[0], rb.t[1], rb.t[2]};
        std::memcpy(b.base, def, sizeof def);
      }
      uint64_t bd = r.u64(bo + 0x10);
      if (b.flags & 0x8) {
        for (int c = 0; c < 3; c++, bd += 4) b.base[c] = r.f32(bd);
      }
      if (b.flags & 0x10) {
        for (int c = 0; c < 4; c++, bd += 4) b.base[3 + c] = r.f32(bd);
      }
      if (b.flags & 0x20) {
        for (int c = 0; c < 3; c++, bd += 4) b.base[7 + c] = r.f32(bd);
      }
      const uint64_t cv = r.u64(bo + 8);
      for (int c = 0; c < r.u8(bo + 0x2E); c++) {
        b.curves.push_back(readCurve(r, cv + uint64_t(c) * 0x30));
      }
      a.bones.push_back(std::move(b));
    }
    // a resized language group (above) keeps its size through the animations that key it at 0
    for (BoneAnim& b : a.bones) {
      for (const auto& ls : langSized) {
        if (b.bone != int(ls.first)) {
          continue;
        }
        if (std::fabs(b.base[0]) < 1.0e-3f && std::fabs(b.base[1]) < 1.0e-3f && std::fabs(b.base[2]) < 1.0e-3f) {
          for (int k = 0; k < 3; k++) {
            b.base[k] = ls.second[size_t(k)];
          }
        }
        b.curves.erase(std::remove_if(b.curves.begin(), b.curves.end(),
                                      [](const Curve& c) { return c.target == 0x04 || c.target == 0x08 || c.target == 0x0C; }),
                       b.curves.end());
      }
    }
    m.animByName[a.name] = int(m.anims.size());
    m.anims.push_back(std::move(a));
  }
  const uint64_t maaArr = r.u64(0x68);
  for (int i = 0; i < nMaa; i++) {
    const uint64_t o = maaArr + uint64_t(i) * 0x70;
    const std::string name = r.str(r.u64(o + 8));
    auto it = m.animByName.find(name);
    if (it == m.animByName.end()) {
      Anim a;
      a.name = name;
      a.frames = float(r.u32(o + 0x58));
      a.loop = (r.u32(o + 4) & 4) != 0;
      m.animByName[name] = int(m.anims.size());
      m.anims.push_back(std::move(a));
      it = m.animByName.find(name);
    }
    Anim& a = m.anims[size_t(it->second)];
    const uint64_t texNames = r.u64(o + 0x38);
    for (int k = 0; k < r.u16(o + 0x6C); k++) {
      a.patTex.push_back(r.str(r.u64(texNames + 8 * k)));
    }
    const uint64_t md = r.u64(o + 0x28);
    for (int k = 0; k < r.u16(o + 0x62); k++) {
      const uint64_t mo = md + uint64_t(k) * 0x40;
      const uint64_t tp = r.u64(mo + 0x10);
      if (tp == 0) {
        continue;
      }
      TexPat p;
      p.mat = matIndex(r.str(r.u64(mo)));
      // its sampler: a pattern on the baked map (_m0: aaa_00's inside C1/C2 lamp states, rsh's noon/evening/night,
      // aji's DSNMechaStand, the battle stage devices) or the detail map (_d0: the piano, ShelfJ) swapped the
      // ALBEDO before, drawing that map as the surface's colour (grey, black)
      {
        const std::string sm = r.str(r.u64(tp));
        p.slot = sm.empty() || sm == "_a0" ? 0 : sm == "_m0" ? 1 : 2;
      }
      const uint16_t ci = r.u16(tp + 8), ki = r.u16(tp + 0xA);
      if (ci != 0xFFFF && r.u64(mo + 0x18) != 0) {
        p.curve = readCurve(r, r.u64(mo + 0x18) + uint64_t(ci) * 0x30);
        p.hasCurve = true;
      } else if (ki != 0xFFFF && r.u64(mo + 0x20) != 0) {
        p.constIdx = int(r.u32(r.u64(mo + 0x20) + 8 * ki + 4));
      }
      a.pats.push_back(std::move(p));
    }
  }
  const uint64_t bvaArr = r.u64(0x78);
  for (int i = 0; i < nBva; i++) {
    const uint64_t o = bvaArr + uint64_t(i) * 0x60;
    const std::string name = r.str(r.u64(o + 8));
    auto it = m.animByName.find(name);
    if (it == m.animByName.end()) {
      // visibility alone (the effect models' digit animations, EffAm_*_Num01..06: frame = the digit)
      Anim a;
      a.name = name;
      a.frames = float(r.u32(o + 0x50));
      a.loop = (r.u32(o + 4) & 4) != 0;
      m.animByName[name] = int(m.anims.size());
      m.anims.push_back(std::move(a));
      it = m.animByName.find(name);
    }
    Anim& a = m.anims[size_t(it->second)];
    const uint64_t names = r.u64(o + 0x38), base = r.u64(o + 0x30), cv = r.u64(o + 0x28);
    const int n = r.u16(o + 0x58), nc = r.u16(o + 0x5A);
    std::vector<int> idx;
    for (int k = 0; k < n; k++) {
      idx.push_back(boneIndex(r.str(r.u64(names + 8 * k))));
      a.visBase.emplace_back(idx.back(), ((r.u8(base + (k >> 3)) >> (k & 7)) & 1) != 0);
    }
    for (int k = 0; k < nc && cv != 0; k++) {
      Curve c = readCurve(r, cv + uint64_t(k) * 0x30);
      const int t = c.target;
      if (t >= 0 && t < n) {
        a.visCurves.emplace_back(idx[size_t(t)], std::move(c));
      }
    }
  }
  return true;
}

bool parseBfres(Model& m, int modelIndex = 0) { return parseBfresAt(m, m.raw.data(), m.raw.size(), modelIndex); }

// ----------------------------------------------------------------------------------------------- the poses ---

void eulerMtx(const float s[3], const float r[3], const float t[3], Mtx out) {
  const float cx = std::cos(r[0]), sx = std::sin(r[0]), cy = std::cos(r[1]), sy = std::sin(r[1]);
  const float cz = std::cos(r[2]), sz = std::sin(r[2]);
  // R = Rz * Ry * Rx
  const float m[3][3] = {{cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx},
                         {sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx},
                         {-sy, cy * sx, cy * cx}};
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      out[i][j] = m[i][j] * s[j];
    }
    out[i][3] = t[i];
  }
}

struct Pose {
  std::vector<std::array<float, 10>> local; // s, r(xyz w), t
  std::vector<bool> vis;
  std::vector<int> texOverride;             // per material: a texture name index into patNames, -1 none
  std::vector<const Anim*> texFrom;         // per material: the animation whose patTex texOverride indexes
  std::vector<int> bakeOverride;            // per material: the baked map (_m0) a pattern names, -1 none
  std::vector<const Anim*> bakeFrom;        // per material: the animation whose patTex bakeOverride indexes
  std::vector<std::string> texName;         // per material: a drawing by name, over the above (the retarget's
                                            // drawing map, remake_retarget.h); empty or "" none
  const Anim* anim = nullptr;
  float frame = 0; // the anim's frame (material animations play on it)
};

// overlays: visibility-only animations (a placed object's resting state or pattern) applied on top at their frame 0,
// before a hidden bone hides what hangs from it
// blendFrom/blendW: a cross-fade (the remake's chr anime change with a fade, charBlend below): each bone's local
// scale, rotation and place moved from blendFrom's toward the new clip's by blendW (0 = all blendFrom, 1 = new)
void poseEval(const Model& m, const Anim* a, float f, Pose& p, std::vector<std::array<float, 12>>& world,
              const Anim* const* overlays = nullptr, int nOverlays = 0,
              const std::vector<std::array<float, 10>>* blendFrom = nullptr, float blendW = 1.0f) {
  const size_t nb = m.bones.size();
  p.local.resize(nb);
  p.vis.assign(nb, true);
  p.texOverride.assign(m.mats.size(), -1);
  p.texFrom.assign(m.mats.size(), a);
  p.bakeOverride.assign(m.mats.size(), -1);
  p.bakeFrom.assign(m.mats.size(), a);
  p.anim = a;
  p.frame = f;
  for (size_t i = 0; i < nb; i++) {
    const Bone& b = m.bones[i];
    p.local[i] = {b.s[0], b.s[1], b.s[2], b.r[0], b.r[1], b.r[2], b.r[3], b.t[0], b.t[1], b.t[2]};
    p.vis[i] = b.visible;
  }
  if (a != nullptr) {
    for (const auto& ba : a->bones) {
      if (ba.bone < 0) {
        continue;
      }
      auto& l = p.local[size_t(ba.bone)];
      for (int k = 0; k < 10; k++) {
        l[size_t(k)] = ba.base[k];
      }
      for (const auto& c : ba.curves) {
        const float v = c.eval(f);
        switch (c.target) {
        case 0x04: l[0] = v; break;
        case 0x08: l[1] = v; break;
        case 0x0C: l[2] = v; break;
        case 0x10: l[7] = v; break;
        case 0x14: l[8] = v; break;
        case 0x18: l[9] = v; break;
        case 0x20: l[3] = v; break;
        case 0x24: l[4] = v; break;
        case 0x28: l[5] = v; break;
        case 0x2C: l[6] = v; break;
        default: break;
        }
      }
    }
    for (const auto& vb : a->visBase) {
      if (vb.first >= 0) {
        p.vis[size_t(vb.first)] = vb.second;
      }
    }
    for (const auto& vc : a->visCurves) {
      if (vc.first >= 0) {
        p.vis[size_t(vc.first)] = vc.second.eval(f) > 0.5f;
      }
    }
    for (const auto& tp : a->pats) {
      if (tp.mat >= 0 && size_t(tp.mat) < p.texOverride.size() && tp.slot < 2) {
        (tp.slot == 0 ? p.texOverride : p.bakeOverride)[size_t(tp.mat)] =
            tp.hasCurve ? int(tp.curve.eval(f)) : tp.constIdx;
      }
    }
  }
  for (int k = 0; k < nOverlays && overlays != nullptr; k++) {
    const Anim* o = overlays[k];
    if (o == nullptr) {
      continue;
    }
    for (const auto& vb : o->visBase) {
      if (vb.first >= 0 && size_t(vb.first) < nb) {
        p.vis[size_t(vb.first)] = vb.second;
      }
    }
    for (const auto& vc : o->visCurves) {
      if (vc.first >= 0 && size_t(vc.first) < nb) {
        p.vis[size_t(vc.first)] = vc.second.eval(0.0f) > 0.5f;
      }
    }
    // a still state's texture pattern too (the Great Tree's lights: C1 red .01, C2 green .02)
    for (const auto& tp : o->pats) {
      if (tp.mat >= 0 && size_t(tp.mat) < p.texOverride.size() && tp.slot < 2) {
        (tp.slot == 0 ? p.texOverride : p.bakeOverride)[size_t(tp.mat)] =
            tp.hasCurve ? int(tp.curve.eval(0.0f)) : tp.constIdx;
        (tp.slot == 0 ? p.texFrom : p.bakeFrom)[size_t(tp.mat)] = o;
      }
    }
  }
  if (blendFrom != nullptr && blendFrom->size() == nb && blendW < 1.0f) {
    const float bw = std::fmax(blendW, 0.0f);
    for (size_t i = 0; i < nb; i++) {
      auto& l = p.local[i];
      const auto& o = (*blendFrom)[i];
      for (size_t k = 0; k < 10; k++) {
        float d = l[k] - o[k];
        if (k >= 3 && k <= 5) {
          d = std::remainder(d, 6.2831853f); // Euler angles: the short way round
        }
        l[k] = o[k] + d * bw;
      }
    }
  }
  world.resize(nb);
  for (size_t i = 0; i < nb; i++) {
    const auto& l = p.local[i];
    Mtx lm, w;
    const float s[3] = {l[0], l[1], l[2]}, rr[3] = {l[3], l[4], l[5]}, t[3] = {l[7], l[8], l[9]};
    eulerMtx(s, rr, t, lm);
    const int par = m.bones[i].parent;
    if (par >= 0 && size_t(par) < i) {
      Mtx pm;
      std::memcpy(pm, world[size_t(par)].data(), sizeof(Mtx));
      PSMTXConcat(pm, lm, w);
      if (!p.vis[size_t(par)]) {
        p.vis[i] = false; // a hidden bone hides what hangs from it
      }
    } else {
      PSMTXCopy(lm, w);
    }
    std::memcpy(world[i].data(), w, sizeof(Mtx));
  }
}

// --------------------------------------------------------------------------------------------- the textures ---

void tileRgba8(const hd::Image& im, int w, int h, std::vector<uint8_t>& out) {
  const int tw = (w + 3) & ~3, th = (h + 3) & ~3;
  out.assign(size_t(tw) * size_t(th) * 4, 0);
  size_t o = 0;
  for (int by = 0; by < th; by += 4) {
    for (int bx = 0; bx < tw; bx += 4) {
      uint8_t* ar = &out[o];
      uint8_t* gb = &out[o + 32];
      for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
          const int sx = std::min(bx + x, w - 1) * im.w / w, sy = std::min(by + y, h - 1) * im.h / h;
          const uint8_t* px = im.px.data() + (size_t(sy) * size_t(im.w) + size_t(sx)) * 4;
          const int k = (y * 4 + x) * 2;
          ar[k] = px[3];
          ar[k + 1] = px[0];
          gb[k] = px[1];
          gb[k + 1] = px[2];
        }
      }
      o += 64;
    }
  }
}

// half size, each texel the average of four (alpha too)
hd::Image halfImage(const hd::Image& a) {
  hd::Image b;
  b.resize(std::max(1, a.w / 2), std::max(1, a.h / 2));
  for (int y = 0; y < b.h; y++) {
    for (int x = 0; x < b.w; x++) {
      int acc[4] = {0, 0, 0, 0};
      for (int k = 0; k < 4; k++) {
        const int sx = std::min(x * 2 + (k & 1), a.w - 1), sy = std::min(y * 2 + (k >> 1), a.h - 1);
        const uint8_t* p = a.px.data() + (size_t(sy) * size_t(a.w) + size_t(sx)) * 4;
        for (int c = 0; c < 4; c++) {
          acc[c] += p[c];
        }
      }
      uint8_t* o = b.at(x, y);
      for (int c = 0; c < 4; c++) {
        o[c] = uint8_t((acc[c] + 2) / 4);
      }
    }
  }
  return b;
}

bool pow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

// the grass atlas's colour key: its flat cyan square (145,251,255 in the grass tufts' material)
bool keyTexel(const uint8_t* p) {
  return std::abs(int(p[0]) - 145) <= 24 && p[1] >= 236 && p[2] >= 236;
}
// the square's place in the atlas (u 0.70..1, v 0..0.29, u wrapped)
bool keyUv(float u, float v) {
  u -= std::floor(u);
  return u >= 0.69f && v >= -0.01f && v <= 0.30f;
}

Tex* texture(Model& m, const std::string& want);

// a multimap decal's footprint (rmc::Class::decay): the shared decay ramp (1 at its left, 0 at its right) turned
// about the quad's middle: 64x64, the ramp at twice the distance from the middle, 0 past the rim; one per model
Tex* decayTex(Model& m) {
  static const std::string key = "decay#footprint";
  auto it = m.tex.find(key);
  if (it != m.tex.end()) {
    return it->second->ok ? it->second.get() : nullptr;
  }
  auto t = std::make_unique<Tex>();
  for (const auto& b : m.bntx) {
    for (const auto& bt : b.textures) {
      if (!rtNameEq("#h74cd01952b8347af", bt.name.c_str()) || t->ok) {
        continue;
      }
      hd::Image ramp;
      std::string err;
      if (!rtex::decodeTexture(b, bt, ramp, err) || ramp.w < 2) {
        continue;
      }
      const int n = 64;
      hd::Image im;
      im.resize(n, n);
      for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
          const float dx = (float(x) + 0.5f) / float(n) - 0.5f, dy = (float(y) + 0.5f) / float(n) - 0.5f;
          const float r = std::min(1.0f, 2.0f * std::sqrt(dx * dx + dy * dy));
          const float fx = r * float(ramp.w - 1);
          const int i0 = int(fx), i1 = std::min(i0 + 1, ramp.w - 1);
          const float f = fx - float(i0);
          const uint8_t v = uint8_t(float(ramp.at(i0, 0)[0]) * (1.0f - f) + float(ramp.at(i1, 0)[0]) * f + 0.5f);
          uint8_t* o = im.at(x, y);
          o[0] = o[1] = o[2] = v;
          o[3] = 255;
        }
      }
      tileRgba8(im, n, n, t->gx);
      GXInitTexObj(&t->obj, t->gx.data(), u16(n), u16(n), GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
      GXInitTexObjLOD(&t->obj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
      t->clampObj = t->skyObj = t->obj;
      t->ok = true;
    }
  }
  Tex* out = t->ok ? t.get() : nullptr;
  m.tex.emplace(key, std::move(t));
  return out;
}

// a backdrop cover's colour (forward/clearcolor, the cover material): black, 4x4, one per model
Tex* coverTex(Model& m) {
  static const std::string key = "#cover-black";
  auto it = m.tex.find(key);
  if (it != m.tex.end()) {
    return it->second->ok ? it->second.get() : nullptr;
  }
  auto t = std::make_unique<Tex>();
  hd::Image im;
  im.resize(4, 4);
  for (int y = 0; y < 4; y++) {
    for (int x = 0; x < 4; x++) {
      uint8_t* o = im.at(x, y);
      o[0] = o[1] = o[2] = 0;
      o[3] = 255;
    }
  }
  tileRgba8(im, 4, 4, t->gx);
  GXInitTexObj(&t->obj, t->gx.data(), 4, 4, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
  GXInitTexObjLOD(&t->obj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
  t->clampObj = t->obj;
  t->skyObj = t->obj;
  t->ok = true;
  Tex* out = t.get();
  m.tex.emplace(key, std::move(t));
  return out;
}

// ---- textures shared between models (remake perf, remake_perf.h) ----
// Every placed object of a room reads its area's common set, the gobj set and default.bntx: each model read and
// unpacked those files again and decoded the same textures again, a copy each (gor_01 on an iPhone: +2 GB in four
// seconds, killed at the next room change). Files are now read once while any model holds them, and a texture
// decoded once is shared by every model that finds the same one in the same file.
std::unordered_map<std::string, std::weak_ptr<std::vector<uint8_t>>> sBntxFiles;
std::unordered_map<std::string, std::weak_ptr<Tex>> sTexShared;
std::vector<std::shared_ptr<std::vector<uint8_t>>> sBntxKeep; // (the area's sets, across a room change)
int sBntxKeepFrames = 0;
// prewarm's jobs by shared key while queued (another model wanting the same texture takes the same job)
std::unordered_map<std::string, std::weak_ptr<PrewarmJob>> sPendingByKey;

// the tier's texture size for a decode: a prewarm job's own (set on the thread decoding it), else the tier's now
thread_local int tJobCap = 0;
int decodeCap() { return tJobCap > 0 ? tJobCap : rperf::texCap(); }

// one colour throughout, as a decal's stand-in footprint is (Tex::flat): every channel within 12 of its mean in all
// but one texel in a hundred. A compressed picture's block noise put stray texels past that: hei stg2's
// Mobj_heiArchA's decal map (ASTC 8x8, black, red up to 24 in a few texels) counted as a picture, and its
// multimap quad zeroed the occlusion and the sun over the whole lower backdrop (the arches drew black)
bool nearFlat(const hd::Image& im) {
  const size_t n = im.px.size() / 4;
  if (n == 0) {
    return false;
  }
  double mean[4] = {0, 0, 0, 0};
  for (size_t k = 0; k < n; k++) {
    for (int c = 0; c < 4; c++) {
      mean[c] += im.px[k * 4 + size_t(c)];
    }
  }
  for (double& m : mean) {
    m /= double(n);
  }
  size_t off = 0;
  for (size_t k = 0; k < n; k++) {
    for (int c = 0; c < 4; c++) {
      if (std::abs(double(im.px[k * 4 + size_t(c)]) - mean[c]) > 12.0) {
        off++;
        break;
      }
    }
  }
  return off * 100 <= n;
}

// the file's texture `bt` kept compressed as the remake stores it, where this device samples its format (Aurora
// patch 0087: GX_TF_BC1/BC3/BC7_PC, GX_TF_ASTC*_PC): a quarter (BC3, BC7, ASTC 4x4) to a sixteenth (ASTC 8x8) of
// RGBA8's memory and bandwidth, and no decode. Still all or nothing: the same remake picture at the tier's size,
// with its own stored mips. Not for: colour-keyed models, channel-swizzled maps (BC4/BC5), RGBA8 sources (their
// colour encode), a size off the format's block or with no stored level within the cap, and pictures whose checks
// need texels (flat, or grey: decoded as before, a small stored level tells). False: decoded as before.
// $TTYD_REMAKE_TEXPACK=0 decodes every texture as before. (Pure as decodeInto: worker threads)
bool packInto(const rtex::Bntx& b, const rtex::Texture& bt, Tex& t) {
  static const bool off = envOff("TTYD_REMAKE_TEXPACK");
  if (off) {
    return false;
  }
  const uint32_t ty = bt.format >> 8, var = bt.format & 0xFF;
  GXTexFmt fmt;
  if (ty == rtex::kBC1) {
    fmt = GX_TF_BC1_PC;
  } else if (ty == rtex::kBC3) {
    fmt = GX_TF_BC3_PC;
  } else if (ty == rtex::kBC7) {
    fmt = GX_TF_BC7_PC;
  } else if (ty >= rtex::kASTC4x4 && ty <= rtex::kASTC12x12) {
    fmt = GXTexFmt(int(GX_TF_ASTC4x4_PC) + int(ty - rtex::kASTC4x4));
  } else {
    return false;
  }
  // unorm or sRGB (both sampled as stored, as the decode gives them), channels as stored, a 2D picture
  if ((var != 1 && var != 6) || (bt.compSel != 0 && bt.compSel != 0x05040302u) || bt.depth > 1 || bt.dim > 2 ||
      !AuroraTextureFormatSupported(fmt)) {
    return false;
  }
  int bw = 0, bh = 0, bpb = 0;
  if (!rtex::fmtBlock(bt.format, bw, bh, bpb)) {
    return false;
  }
  const int cap = decodeCap();
  const int stored = std::max<int>(1, int(bt.mipOffsets.size()));
  int level = 0;
  while (level + 1 < stored && ((bt.w >> level) > cap || (bt.h >> level) > cap)) {
    level++;
  }
  const int lw = std::max(1, bt.w >> level), lh = std::max(1, bt.h >> level);
  if (lw > cap || lh > cap || lw % bw != 0 || lh % bh != 0) {
    return false;
  }
  {
    // the checks decodeInto makes on texels, on a small stored level: a flat or grey picture is decoded as before
    int s = level;
    while (s + 1 < stored && std::max(bt.w >> s, bt.h >> s) > 64 && std::min(bt.w >> (s + 1), bt.h >> (s + 1)) >= 8) {
      s++;
    }
    hd::Image im;
    std::string err;
    if (!rtex::decodeTextureLevel(b, bt, s, im, err) || im.px.size() < 4) {
      return false;
    }
    const bool flat = nearFlat(im);
    bool grey = true;
    for (size_t k = 0; k + 3 < im.px.size() && grey; k += 4) {
      const uint8_t* p = &im.px[k];
      grey = grey && std::abs(int(p[0]) - int(p[1])) <= 4 && std::abs(int(p[0]) - int(p[2])) <= 4 && p[3] >= 250;
    }
    if (flat || grey) {
      return false;
    }
  }
  std::vector<uint8_t> lin;
  std::string err;
  int n = 0;
  for (int l = level; l < stored; l++) {
    int w = 0, h = 0;
    if (!rtex::levelBlocks(b, bt, l, lin, w, h, err)) {
      break; // (a misread smaller level: the chain ends before it)
    }
    t.gx.insert(t.gx.end(), lin.begin(), lin.end());
    n++;
  }
  if (n == 0) {
    t.gx.clear();
    return false;
  }
  t.w = lw;
  t.h = lh;
  t.levels = n;
  t.mip = n > 1;
  t.linear = true;
  t.packed = true;
  t.pcFmt = fmt;
  t.ok = true;
  return true;
}

// a surface's colour stored in linear numbers: a UNORM block format (BC1-BC5, BC7; R8G8B8A8 UNORM is encoded for
// every use, below). A shader sampling a UNORM texel gets it as it is, a linear albedo, where an _SRGB one is
// decoded first, so a UNORM albedo is a linear colour like the RGBA8 ones. 277 surface albedos (base/base and
// forward/base) are BC4/BC5 UNORM: the train's black metal, one BC4 texel of 4 (0.016 linear, 33 on screen), was
// taken as 4 on screen (0.0001 linear) and the Excess Express's engine drew flat black
// (gor_04, pik_00). The decals' own maps (shadow, occlusion, light masks) keep their numbers. $TTYD_REMAKE_UNORMLIN=0:
// the old way
bool unormColour(const rtex::Texture& bt) {
  static const bool off = envOff("TTYD_REMAKE_UNORMLIN");
  const uint32_t ty = bt.format >> 8;
  return !off && (bt.format & 0xFF) == 1 &&
         (ty == rtex::kBC1 || ty == rtex::kBC2 || ty == rtex::kBC3 || ty == rtex::kBC4 || ty == rtex::kBC5 ||
          ty == rtex::kBC7);
}

// whether model m draws texture `want` as a surface's colour (a lit or unlit surface material's colour slot) and as
// no decal's
bool surfaceColour(const Model& m, const std::string& want) {
  bool surface = false;
  for (const Material& mt : m.mats) {
    if (!mt.tex.empty() && mt.tex[size_t(mt.texA0)] == want) {
      if (mt.cls.kind != rmc::Kind::Surface) {
        return false;
      }
      surface = true;
    }
  }
  return surface;
}

// the file's texture `bt` decoded as texture() keeps it (pure: no GX, no shared state; prewarm runs it on worker
// threads); kept compressed instead where it can be (packInto), unless rgba (the Wardrobe's recolouring). lin: a
// surface's colour in a UNORM block format (unormColour), encoded as the RGBA8 colours are
void decodeInto(bool keyed, const uint8_t* key, const rtex::Bntx& b, const rtex::Texture& bt, const std::string& name,
                const std::string& want, Tex& t, bool lin, bool rgba = false) {
  t.srcBc1 = (bt.format >> 8) == rtex::kBC1; // (packed or decoded: the stored picture's own format)
  if (!rgba && !keyed && !lin && packInto(b, bt, t)) {
    return;
  }
  hd::Image im;
  std::string err;
  // the tier's size: the texture's own smaller mip when it has one (a 2048 picture is never decoded whole for a
  // 512 cap: a sixteenth of the work and of the passing memory); $TTYD_REMAKE_TEXMIP=0 decodes mip 0 and halves
  const int cap = decodeCap();
  static const bool noTexMip = envOff("TTYD_REMAKE_TEXMIP");
  int level = 0;
  while (!noTexMip && size_t(level + 1) < bt.mipOffsets.size() && ((bt.w >> level) > cap || (bt.h >> level) > cap)) {
    level++;
  }
  if (level > 0 && !rtex::decodeTextureLevel(b, bt, level, im, err)) {
    level = 0;
  }
  if (level == 0 && !rtex::decodeTexture(b, bt, im, err)) {
    RLOG("texture %s: %s", want.c_str(), err.c_str());
    return;
  }
  // a colour kept in linear numbers: the remake's uncompressed colours are R8G8B8A8 UNORM where its pictures
  // are sRGB (BC1/BC3/ASTC _SRGB), so the shader takes them as linear light and the frame encodes them for the
  // screen. Drawn raw they were too dark and too saturated: hei_00's sky ramp (7,39,73)..(37,97,126) a night
  // navy over a sunny field (encoded: the remake's day blue (46,110,146)..(107,165,186)), the pipes'
  // the green albedo (0,100,3) a dark green (encoded: (0,169,28)), and the 59 others (skies, Desk, Door, Wood,
  // stone, baked floor and wall maps: a multiplier in linear light is its encoded value on screen).
  // Data maps (normal _NM, _DM, pattern _PM, Lut) are left as they are, and alpha always.
  // $TTYD_REMAKE_SKYRAW=1 draws them all raw.
  static const bool skyRaw = envOn("TTYD_REMAKE_SKYRAW");
  auto dataMap = [](const std::string& n) {
    for (const char* k : {"_NM", "_DM", "_PM", "Lut"}) {
      if (n.find(k) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  auto encodeRgb = [](hd::Image& img) {
    static const std::array<uint8_t, 256> enc = [] {
      std::array<uint8_t, 256> e{};
      for (int i = 0; i < 256; i++) {
        const float l = float(i) / 255.0f;
        const float sv = l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
        e[size_t(i)] = uint8_t(std::clamp(int(sv * 255.0f + 0.5f), 0, 255));
      }
      return e;
    }();
    for (size_t k = 0; k + 3 < img.px.size(); k += 4) {
      for (int c = 0; c < 3; c++) {
        img.px[k + size_t(c)] = enc[img.px[k + size_t(c)]];
      }
    }
  };
  if (!skyRaw && bt.format == 0x0B01 && !dataMap(name)) {
    encodeRgb(im);
  }
  // (a UNORM block colour: encoded after the checks below, which keep reading the stored numbers)
  lin = lin && !keyed && !skyRaw && bt.format != 0x0B01 && !dataMap(name);
  {
    // (diagnosis: $TTYD_REMAKE_TEXLOG=<part of a name> logs the decoded pictures it names: format and mean colour)
    static const char* texLog = envGet("TTYD_REMAKE_TEXLOG");
    if (texLog != nullptr && texLog[0] != '\0' && name.find(texLog) != std::string::npos && !im.px.empty()) {
      double m[4] = {0, 0, 0, 0};
      const size_t n = im.px.size() / 4;
      for (size_t k = 0; k < n; k++) {
        for (int c = 0; c < 4; c++) {
          m[c] += im.px[k * 4 + size_t(c)];
        }
      }
      RLOG("texlog %s: format %04x %dx%d mean %.1f %.1f %.1f a %.1f", name.c_str(), bt.format, im.w, im.h,
           m[0] / double(n), m[1] / double(n), m[2] / double(n), m[3] / double(n));
    }
  }
  if (keyed) {
    for (size_t k = 0; k + 3 < im.px.size(); k += 4) {
      if (keyTexel(&im.px[k])) {
        im.px[k] = key[0];
        im.px[k + 1] = key[1];
        im.px[k + 2] = key[2];
      }
    }
  }
  t.flat = nearFlat(im);
  if (!t.flat && im.w >= 8 && im.h >= 8) {
    bool grey = true, edgeBlack = true, white = false;
    for (int y = 0; y < im.h && grey && edgeBlack; y++) {
      for (int x = 0; x < im.w; x++) {
        const uint8_t* p = &im.px[(size_t(y) * size_t(im.w) + size_t(x)) * 4];
        grey = grey && std::abs(int(p[0]) - int(p[1])) <= 4 && std::abs(int(p[0]) - int(p[2])) <= 4 && p[3] >= 250;
        if (x == 0 || y == 0 || x == im.w - 1 || y == im.h - 1) {
          edgeBlack = edgeBlack && p[0] <= 16;
        }
        white = white || p[0] >= 200;
      }
    }
    t.blackMask = grey && edgeBlack && white;
  }
  if (!t.flat && (im.w == 1 || im.h == 1)) {
    t.blackRamp = true;
    for (size_t k = 0; k + 3 < im.px.size() && t.blackRamp; k += 4) {
      t.blackRamp = im.px[k] <= 8 && im.px[k + 1] <= 8 && im.px[k + 2] <= 8;
    }
  }
  if (lin) {
    encodeRgb(im);
  }
  // linear RGBA8 (GX_TF_RGBA8_PC): Aurora uploads it as it is, with no GameCube tile conversion on either side and
  // no texture upscaler (the remake's pictures are their own size); $TTYD_REMAKE_TEXTILED=1 keeps GameCube tiles
  static const bool tiled = envOn("TTYD_REMAKE_TEXTILED");
  t.linear = !tiled;
  static const bool noMips = envOn("TTYD_REMAKE_NOMIPS");
  if (pow2(im.w) && pow2(im.h) && !noMips) {
    // a full mip chain (box-filtered), trilinear and anisotropic: no shimmer on far ground at high resolution
    hd::Image lv = std::move(im);
    while (lv.w > cap || lv.h > cap) {
      lv = halfImage(lv);
    }
    t.w = lv.w;
    t.h = lv.h;
    size_t total = 0;
    for (int w = t.w, h = t.h;; w = std::max(1, w / 2), h = std::max(1, h / 2)) {
      total += size_t(t.linear ? w : (w + 3) & ~3) * size_t(t.linear ? h : (h + 3) & ~3) * 4;
      if (w == 1 && h == 1) {
        break;
      }
    }
    t.gx.reserve(total);
    std::vector<uint8_t> one;
    for (;;) {
      if (t.linear) {
        t.gx.insert(t.gx.end(), lv.px.begin(), lv.px.end());
      } else {
        tileRgba8(lv, lv.w, lv.h, one);
        t.gx.insert(t.gx.end(), one.begin(), one.end());
      }
      t.levels++;
      if (lv.w == 1 && lv.h == 1) {
        break;
      }
      lv = halfImage(lv);
    }
    t.mip = true;
  } else {
    while (im.w > cap || im.h > cap) {
      im = halfImage(im);
    }
    t.levels = 1;
    if (t.linear) {
      t.w = im.w;
      t.h = im.h;
      t.gx = std::move(im.px);
    } else {
      tileRgba8(im, im.w, im.h, t.gx);
      t.w = (im.w + 3) & ~3;
      t.h = (im.h + 3) & ~3;
    }
  }
  t.ok = true;
}

// the GX objects of a decoded texture (main thread: GXInitTexObj numbers its objects)
void finishTex(Tex& t, bool wrap) {
  if (!t.ok) {
    return;
  }
  const GXTexFmt fmt = t.packed ? t.pcFmt : t.linear ? GX_TF_RGBA8_PC : GX_TF_RGBA8;
  const GXTexWrapMode wm = wrap ? GX_REPEAT : GX_CLAMP;
  if (t.mip) {
    GXInitTexObj(&t.obj, t.gx.data(), u16(t.w), u16(t.h), fmt, wm, wm, GX_TRUE);
    GXInitTexObjLOD(&t.obj, GX_LIN_MIP_LIN, GX_LINEAR, 0.0f, float(t.levels - 1), 0.0f, GX_FALSE, GX_TRUE,
                    rperf::tier() >= 2 ? GX_ANISO_1 : rperf::tier() == 1 ? GX_ANISO_2 : GX_ANISO_4);
  } else {
    GXInitTexObj(&t.obj, t.gx.data(), u16(t.w), u16(t.h), fmt, wm, wm, GX_FALSE);
    GXInitTexObjLOD(&t.obj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
  }
  GXInitTexObj(&t.clampObj, t.gx.data(), u16(t.w), u16(t.h), fmt, GX_CLAMP, GX_CLAMP, GX_FALSE);
  GXInitTexObjLOD(&t.clampObj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
  if (t.mip) {
    GXInitTexObj(&t.skyObj, t.gx.data(), u16(t.w), u16(t.h), fmt, wm, GX_CLAMP, GX_TRUE);
    GXInitTexObjLOD(&t.skyObj, GX_LIN_MIP_LIN, GX_LINEAR, 0.0f, float(t.levels - 1), 0.0f, GX_FALSE, GX_TRUE,
                    GX_ANISO_1);
  } else {
    GXInitTexObj(&t.skyObj, t.gx.data(), u16(t.w), u16(t.h), fmt, wm, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&t.skyObj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
  }
}

// where texture `want` of model m is (the exact name first, in every set, then the short one: a set may hold both
// as different pictures; Mario's "<prefix>_Eye.001" is the open eyes and its "Eye.001" the closed: whichever came first
// drew Mario with his eyes shut)
bool findTex(const Model& m, const std::string& want, const rtex::Bntx*& fb, const rtex::Texture*& ft,
             std::string& name) {
  std::string alt = want;
  if (const size_t u = want.find('_'); u != std::string::npos) {
    alt = want.substr(u + 1); // "<prefix>_Eye.001" in a material, "Eye.001" in the texture set
  }
  for (int pass = 0; pass < 2; pass++) {
    const std::string& n = pass == 0 ? want : alt;
    if (pass == 1 && alt == want) {
      break;
    }
    for (const auto& b : m.bntx) {
      for (const auto& bt : b.textures) {
        if (bt.name == n) {
          fb = &b;
          ft = &bt;
          name = n;
          return true;
        }
      }
    }
  }
  return false;
}

// the shared texture's key: the file's bytes (alive while any model holding the texture holds the file), the
// texture, and what makes one model's copy differ (wrap, colour key, the tier's size)
std::string sharedKey(const Model& m, const rtex::Bntx& b, const rtex::Texture& bt, bool lin) {
  char k[128];
  std::snprintf(k, sizeof(k), "%p|%s|%d|%d%02X%02X%02X|%d%s", static_cast<const void*>(b.base), bt.name.c_str(),
                m.wrap ? 1 : 0, m.keyed ? 1 : 0, m.key[0], m.key[1], m.key[2], rperf::texCap(), lin ? "|lin" : "");
  return k;
}

// a decoded texture made drawable (main thread): its GX objects, the counters, shared from now on
void texReady(Model& m, const std::string& want, const std::string& key, const std::shared_ptr<Tex>& t, double us) {
  finishTex(*t, m.wrap);
  rperf::add(rperf::kTexDecoded, 1);
  rperf::add(rperf::kTexBytes, t->gx.size());
  if (t->packed) {
    static bool sTold = false;
    if (!sTold) {
      sTold = true;
      RLOG("textures kept compressed on this device (packInto; the first %s, GX format 0x%X, %dx%d, %d levels)",
           want.c_str(), unsigned(t->pcFmt), t->w, t->h, t->levels);
    }
  }
  rperf::texTime(us, want.c_str());
  sTexShared[key] = t;
}

// a prewarm job decoded by the thread that claims it first; false if another thread has it (never waited for)
bool runJob(PrewarmJob& j) {
  int queued = 0;
  if (!j.state.compare_exchange_strong(queued, 1, std::memory_order_acq_rel)) {
    return false;
  }
  const auto t0 = std::chrono::steady_clock::now();
  tJobCap = j.cap;
  decodeInto(j.keyed, j.keyc, j.b, j.bt, j.name, j.want, *j.t, j.lin);
  tJobCap = 0;
  j.us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  std::vector<uint8_t>().swap(j.bytes);
  j.state.store(2, std::memory_order_release);
  return true;
}

Tex* texture(Model& m, const std::string& want) {
  auto it = m.tex.find(want);
  if (it != m.tex.end()) {
    return it->second->ok ? it->second.get() : nullptr;
  }
  // queued by prewarm: taken as the workers left it. Decoded: made drawable. Not started: decoded here (the worker
  // that reaches it later skips it). A worker mid-way: decoded here again below, not waited for.
  if (auto p = m.pending.find(want); p != m.pending.end()) {
    const std::shared_ptr<PrewarmJob> j = std::move(p->second);
    m.pending.erase(p);
    if (!j->finished && (j->state.load(std::memory_order_acquire) == 2 || runJob(*j))) {
      j->finished = true;
      texReady(m, want, j->key, j->t, j->us);
    }
    if (j->finished) {
      m.tex[want] = j->t;
      return j->t->ok ? j->t.get() : nullptr;
    }
  }
  const rtex::Bntx* b = nullptr;
  const rtex::Texture* bt = nullptr;
  std::string name;
  if (!findTex(m, want, b, bt, name)) {
    m.tex[want] = std::make_shared<Tex>();
    return nullptr;
  }
  const bool lin = unormColour(*bt) && surfaceColour(m, want);
  const std::string key = sharedKey(m, *b, *bt, lin);
  if (auto sh = sTexShared.find(key); sh != sTexShared.end()) {
    if (std::shared_ptr<Tex> t = sh->second.lock()) {
      rperf::add(rperf::kTexShared, 1);
      m.tex[want] = t;
      return t->ok ? t.get() : nullptr;
    }
  }
  const auto t0 = std::chrono::steady_clock::now();
  auto t = std::make_shared<Tex>();
  decodeInto(m.keyed, m.key, *b, *bt, name, want, *t, lin);
  texReady(m, want, key, t,
           std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
  m.tex[want] = t;
  return t->ok ? t.get() : nullptr;
}

#if !defined(__EMSCRIPTEN__)
// prewarm's decoders: a few threads started once and never waited for (detached; the pool is never freed, so they
// outlive the game's statics at exit). They only decode (decodeInto: no GX, no sockets, no shared state), from the
// job's own bytes; the main thread makes the result drawable when a shape first wants it (texture()).
struct PrewarmPool {
  std::mutex mu;
  std::condition_variable cv;
  std::deque<std::shared_ptr<PrewarmJob>> q;
  bool started = false;
};
PrewarmPool& prewarmPool() {
  static PrewarmPool* const p = new PrewarmPool; // (leaked on purpose: see above)
  return *p;
}
void prewarmQueue(std::vector<std::shared_ptr<PrewarmJob>>& jobs) {
  PrewarmPool& p = prewarmPool();
  {
    std::lock_guard<std::mutex> lk(p.mu);
    if (!p.started) {
      p.started = true;
      const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
      const unsigned n = std::clamp(hw > 2 ? hw - 1 : 1u, 1u, 4u);
      for (unsigned i = 0; i < n; i++) {
        std::thread([&p] {
          for (;;) {
            std::shared_ptr<PrewarmJob> j;
            {
              std::unique_lock<std::mutex> lk(p.mu);
              p.cv.wait(lk, [&p] { return !p.q.empty(); });
              j = std::move(p.q.front());
              p.q.pop_front();
            }
            if (j.use_count() > 1) {
              runJob(*j); // (else its model was freed before the job came up: nothing wants it)
            }
          }
        }).detach();
      }
    }
    for (std::shared_ptr<PrewarmJob>& j : jobs) {
      p.q.push_back(j);
    }
  }
  p.cv.notify_all();
}
#endif

// a job over texture bt's own bytes (its levels rebased onto the copy); false if they aren't all inside the file
bool prewarmJob(const Model& m, const rtex::Bntx& b, const rtex::Texture& bt, PrewarmJob& j) {
  const size_t start = bt.dataOffset;
  if (bt.dataSize == 0 || start >= b.size) {
    return false;
  }
  // (up to the next texture's bytes, or the file's end, and never short of its own size: the decoders' bounds
  // checks give what they gave over the whole file)
  size_t next = b.size;
  for (const rtex::Texture& o : b.textures) {
    if (o.dataOffset > start && o.dataOffset < next) {
      next = o.dataOffset;
    }
  }
  const size_t end = std::min(b.size, std::max(next, start + size_t(bt.dataSize)));
  for (const size_t o : bt.mipOffsets) {
    if (o < start || o >= end) {
      return false;
    }
  }
  j.bytes.assign(b.base + start, b.base + end);
  j.bt = bt;
  j.bt.dataOffset = 0;
  for (size_t& o : j.bt.mipOffsets) {
    o -= start;
  }
  j.b.base = j.bytes.data();
  j.b.size = j.bytes.size();
  j.keyed = m.keyed;
  std::memcpy(j.keyc, m.key, sizeof j.keyc);
  j.cap = rperf::texCap();
  return true;
}

// every texture model m's materials draw with, handed to the decoder threads now (each with its own copy of the
// texture's bytes), not decoded one by one as each shape first comes into view: a camera turn no longer stalls on a
// picture (the hitches a 60 fps counter hides). Nothing here or in texture() waits for a decoder: a shape that wants
// a texture no worker has started decodes it on the main thread as before, one a worker is decoding decodes again.
// $TTYD_REMAKE_PREWARM=0 decodes on first sight as before.
void prewarm(Model& m) {
  static const bool off = envOff("TTYD_REMAKE_PREWARM");
  if (off) {
    return;
  }
  if (sPendingByKey.size() > 512) {
    for (auto it = sPendingByKey.begin(); it != sPendingByKey.end();) {
      it = it->second.expired() ? sPendingByKey.erase(it) : std::next(it);
    }
  }
  std::vector<std::shared_ptr<PrewarmJob>> jobs;
  size_t shared = 0, bytes = 0;
  auto want = [&](const std::string& w) {
    if (w.empty() || m.tex.count(w) != 0 || m.pending.count(w) != 0) {
      return;
    }
    const rtex::Bntx* b = nullptr;
    const rtex::Texture* bt = nullptr;
    std::string name;
    if (!findTex(m, w, b, bt, name)) {
      return;
    }
    const bool lin = unormColour(*bt) && surfaceColour(m, w);
    std::string key = sharedKey(m, *b, *bt, lin);
    if (auto sh = sTexShared.find(key); sh != sTexShared.end()) {
      if (std::shared_ptr<Tex> t = sh->second.lock()) {
        rperf::add(rperf::kTexShared, 1);
        m.tex[w] = t;
        return;
      }
    }
    if (auto pj = sPendingByKey.find(key); pj != sPendingByKey.end()) {
      if (std::shared_ptr<PrewarmJob> j = pj->second.lock()) {
        m.pending[w] = std::move(j); // (another model's, or this one's under another name)
        shared++;
        return;
      }
    }
    auto j = std::make_shared<PrewarmJob>();
    if (!prewarmJob(m, *b, *bt, *j)) {
      return; // (decoded on first sight)
    }
    j->want = w;
    j->lin = lin;
    j->name = std::move(name);
    j->key = std::move(key);
    bytes += j->bytes.size();
    sPendingByKey[j->key] = j;
    m.pending[w] = j;
    jobs.push_back(std::move(j));
  };
  for (const Material& mt : m.mats) {
    if (mt.noDraw || mt.cover || mt.tex.empty() || mt.state >= 0) {
      continue; // (a light state's own material, _Noon/_Night...: only one shows, decoded when it does)
    }
    want(mt.tex[size_t(mt.texA0)]);
    for (const int k : {mt.bakeTex, mt.patternTex, mt.mulPatternTex}) {
      if (k >= 0 && size_t(k) < mt.tex.size()) {
        want(mt.tex[size_t(k)]);
      }
    }
  }
  if (jobs.empty()) {
    return;
  }
#if defined(__EMSCRIPTEN__)
  for (std::shared_ptr<PrewarmJob>& j : jobs) {
    runJob(*j); // (no threads: decoded now, made drawable when first wanted)
  }
#else
  prewarmQueue(jobs);
#endif
  if (rperf::on()) {
    RLOG("prewarm %s: %zu textures queued (%.1f MB stored), %zu already queued", m.file.c_str(), jobs.size(),
         double(bytes) / 1048576.0, shared);
  }
}

// The remake's words in pictures (signs, shop boards, posters, screens): a model whose textures say something carries
// one texture file per language beside its own "<model>.bntx", named "<model>.ja", "<model>.en-US", "<model>.de" ...
// (13: ja en-US en-GB fr-CA fr de it nl es-419 es ko zh-Hans zh-Hant; embedded in the bfres, each a BNTX with the same
// "lg_" texture names), and the remake binds the player's. All 13 were read before and the first, Japanese, won every
// lookup, so the Japanese words showed on every version (tou_01's arch, its roof's sign, read OOLONGTOWN on US,
// not GLITZVILLE: r60_houses). Kept now: the game's language (portRemake3dLang: JP ja, US en-US or Text language's, EU by
// gp->language), else US English, else the first; files with no language suffix all stay. The remake's own data
// read on the device; the sweep of the remake's files for language variants found them in mobj/ only.
// $TTYD_REMAKE_LANGTEX=0 keeps every language (the old look, for A/B).
const char* const kTexLocales[] = {"ja", "en-US", "en-GB", "fr-CA", "fr", "de", "it", "nl", "es-419", "es",
                                   "ko", "zh-Hans", "zh-Hant"};

// the language of the BNTX at p (its file name's suffix after the last '.'), or "" (no language: the model's own)
std::string bntxLocale(const uint8_t* p, size_t size) {
  if (size < 0x20) {
    return {};
  }
  const size_t off = size_t(p[0x10]) | size_t(p[0x11]) << 8 | size_t(p[0x12]) << 16 | size_t(p[0x13]) << 24;
  if (off == 0 || off >= size) {
    return {};
  }
  const char* s = reinterpret_cast<const char*>(p + off);
  const std::string name(s, strnlen(s, std::min<size_t>(size - off, 256)));
  const size_t dot = name.rfind('.');
  if (dot == std::string::npos) {
    return {};
  }
  const std::string suffix = name.substr(dot + 1);
  for (const char* l : kTexLocales) {
    if (suffix == l) {
      return suffix;
    }
  }
  return {};
}

// the remake's name for the game's language ("ja__" -> "ja", "en_US__" -> "en-US")
std::string gameTexLocale() {
  const char* g = portRemake3dLang();
  std::string l = g != nullptr ? g : "en_US__";
  while (!l.empty() && l.back() == '_') {
    l.pop_back();
  }
  std::replace(l.begin(), l.end(), '_', '-');
  return l;
}

// every BNTX in data (a texture set, or a model with its own) into out, of the language files only the game's
void addBntxFrom(std::vector<rtex::Bntx>& out, const uint8_t* data, size_t size, const std::string& file) {
  static const bool langTex = [] {
    const char* e = envGet("TTYD_REMAKE_LANGTEX");
    return e == nullptr || e[0] != '0';
  }();
  std::vector<std::pair<rtex::Bntx, std::string>> found; // the BNTX, its language ("" none)
  for (size_t off : rtex::findBntx(data, size)) {
    rtex::Bntx b;
    std::string err;
    if (rtex::parseBntx(data + off, size - off, b, err)) {
      found.emplace_back(b, bntxLocale(data + off, size - off));
    }
  }
  std::string pick;
  size_t langs = 0;
  for (const auto& f : found) {
    langs += f.second.empty() ? 0 : 1;
  }
  if (langTex && langs != 0) {
    const std::string want = gameTexLocale();
    for (const std::string& w : {want, std::string("en-US")}) {
      for (const auto& f : found) {
        if (pick.empty() && f.second == w) {
          pick = w;
        }
      }
    }
    for (const auto& f : found) {
      if (pick.empty() && !f.second.empty()) {
        pick = f.second;
      }
    }
    static std::set<std::string> said;
    if (said.insert(file).second) {
      RLOG("%s: words in %s (wanted %s; %zu languages)", RK(file), pick.c_str(), want.c_str(), langs);
    }
  }
  for (const auto& f : found) {
    if (!langTex || f.second.empty() || f.second == pick) {
      out.push_back(f.first);
    }
  }
}

// the per-vertex probe light (GIVTX, drawModel) needs vertices where the light changes: a room's walls and floors are
// often a few big quads (tik_12's floor 38 vertices for the whole room, its ceiling 8, dou_02's back walls 4), and a
// vertex light across a quad loses everything between its corners (tik_12's lit pool on the carpet). Triangles
// whose edges are longer than len (remake room units, the bone's scale applied; the probes stand 1.8-4 apart) are
// split at their long edges' middles, every attribute interpolated (shared middles: no cracks), up to 4 halvings and
// 4096 new vertices a shape. The surface is the same; the GameCube never sees it.
// $TTYD_REMAKE_GISUBDIV=<len> (0: off); default by the quality tier: High 3, Balanced 4.5, Light off (the corners only)
bool giVtxOn(); // (below, with the probes)

float giSubdivLen() {
  if (const char* e = envGet("TTYD_REMAKE_GISUBDIV"); e != nullptr && e[0] != '\0') {
    return std::max(0.0f, std::strtof(e, nullptr));
  }
  const int t = rperf::tier();
  return t == 0 ? 3.0f : t == 1 ? 4.5f : 0.0f;
}

int giSubdivide(Shape& s, const Mtx w, float len) {
  const size_t nv0 = s.pos.size() / 3;
  if (len <= 0.0f || s.idx.empty() || s.nrm.size() != s.pos.size() || !s.bi.empty() || s.uv.size() != nv0 * 2) {
    return 0;
  }
  const size_t cap = std::min<size_t>(0xFFFF, nv0 + 4096);
  const float l2 = len * len;
  auto edgeLen2 = [&](uint32_t a, uint32_t b) {
    if (a > b) {
      std::swap(a, b); // (the same number from both triangles sharing the edge)
    }
    Vec d = {s.pos[a * 3] - s.pos[b * 3], s.pos[a * 3 + 1] - s.pos[b * 3 + 1], s.pos[a * 3 + 2] - s.pos[b * 3 + 2]}, e;
    PSMTXMultVecSR(w, &d, &e);
    return e.x * e.x + e.y * e.y + e.z * e.z;
  };
  auto lerp2 = [](std::vector<float>& v, uint32_t a, uint32_t b, int n) {
    if (v.empty()) {
      return;
    }
    for (int k = 0; k < n; k++) {
      v.push_back(0.5f * (v[size_t(a) * n + k] + v[size_t(b) * n + k]));
    }
  };
  int passes = 0;
  for (; passes < 4; passes++) {
    // the long edges first: stop before a pass would pass the cap
    std::unordered_map<uint64_t, uint32_t> mid;
    for (size_t t = 0; t + 2 < s.idx.size(); t += 3) {
      for (int e = 0; e < 3; e++) {
        const uint32_t a = s.idx[t + size_t(e)], b = s.idx[t + size_t((e + 1) % 3)];
        if (edgeLen2(a, b) > l2) {
          mid.emplace((uint64_t(std::min(a, b)) << 32) | std::max(a, b), 0u);
        }
      }
    }
    if (mid.empty() || s.pos.size() / 3 + mid.size() > cap) {
      break;
    }
    for (auto& [k, at] : mid) {
      const uint32_t a = uint32_t(k >> 32), b = uint32_t(k & 0xFFFFFFFFu);
      at = uint32_t(s.pos.size() / 3);
      lerp2(s.pos, a, b, 3);
      lerp2(s.nrm, a, b, 3);
      float* n = &s.nrm[s.nrm.size() - 3];
      const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (nl > 1e-6f) {
        n[0] /= nl;
        n[1] /= nl;
        n[2] /= nl;
      } else {
        std::memcpy(n, &s.nrm[size_t(a) * 3], sizeof(float) * 3);
      }
      lerp2(s.uv, a, b, 2);
      lerp2(s.uv1, a, b, 2);
      lerp2(s.uv2, a, b, 2);
      lerp2(s.uv3, a, b, 2);
      if (!s.clr.empty()) {
        for (int c = 0; c < 4; c++) {
          s.clr.push_back(uint8_t((int(s.clr[size_t(a) * 4 + c]) + int(s.clr[size_t(b) * 4 + c]) + 1) / 2));
        }
      }
    }
    auto midOf = [&](uint32_t a, uint32_t b) -> int64_t {
      const auto it = mid.find((uint64_t(std::min(a, b)) << 32) | std::max(a, b));
      return it == mid.end() ? -1 : int64_t(it->second);
    };
    std::vector<uint32_t> out;
    out.reserve(s.idx.size() * 2);
    auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
      out.push_back(a);
      out.push_back(b);
      out.push_back(c);
    };
    for (size_t t = 0; t + 2 < s.idx.size(); t += 3) {
      const uint32_t v[3] = {s.idx[t], s.idx[t + 1], s.idx[t + 2]};
      const int64_t m[3] = {midOf(v[0], v[1]), midOf(v[1], v[2]), midOf(v[2], v[0])}; // (edge i: v[i] -> v[i+1])
      const int marked = int(m[0] >= 0) + int(m[1] >= 0) + int(m[2] >= 0);
      if (marked == 0) {
        tri(v[0], v[1], v[2]);
      } else if (marked == 3) {
        const uint32_t a = uint32_t(m[0]), b = uint32_t(m[1]), c = uint32_t(m[2]);
        tri(v[0], a, c);
        tri(a, v[1], b);
        tri(c, b, v[2]);
        tri(a, b, c);
      } else if (marked == 1) {
        const int i = m[0] >= 0 ? 0 : m[1] >= 0 ? 1 : 2; // (turned so the split edge is r0 -> r1; winding kept)
        const uint32_t r0 = v[i], r1 = v[(i + 1) % 3], r2 = v[(i + 2) % 3], a = uint32_t(m[i]);
        tri(r0, a, r2);
        tri(a, r1, r2);
      } else {
        const int i = m[0] < 0 ? 0 : m[1] < 0 ? 1 : 2; // the unsplit edge v[i] -> v[i+1]; turned so it is r2 -> r0
        const uint32_t r0 = v[(i + 1) % 3], r1 = v[(i + 2) % 3], r2 = v[i];
        const uint32_t a = uint32_t(m[(i + 1) % 3]), b = uint32_t(m[(i + 2) % 3]); // (r0 -> r1, r1 -> r2)
        tri(a, r1, b);
        tri(r0, a, b);
        tri(r0, b, r2);
      }
    }
    s.idx.swap(out);
  }
  s.dlDesc = -1; // (any display list made before is stale)
  return int(s.pos.size() / 3 - nv0);
}

void addBntx(Model& m, const fs::path& p) {
  const std::string path = p.string();
  std::shared_ptr<std::vector<uint8_t>> raw;
  if (auto it = sBntxFiles.find(path); it != sBntxFiles.end()) {
    raw = it->second.lock();
  }
  if (raw) {
    rperf::add(rperf::kBntxShared, 1);
  } else {
    raw = std::make_shared<std::vector<uint8_t>>();
    if (!rtex::readFile(path, *raw)) {
      return;
    }
    sBntxFiles[path] = raw;
    rperf::add(rperf::kBntxReads, 1);
  }
  addBntxFrom(m.bntx, raw->data(), raw->size(), p.filename().string());
  m.bntxRaw.push_back(raw);
}

std::unique_ptr<Model> loadModel(const fs::path& bfres, const std::vector<fs::path>& texFiles, bool wrap,
                                 int modelIndex = 0) {
  const auto t0 = std::chrono::steady_clock::now();
  auto m = std::make_unique<Model>();
  m->file = bfres.filename().string();
  m->wrap = wrap;
  if (!rtex::readFile(bfres.string(), m->raw) || !parseBfres(*m, modelIndex)) {
    RLOG("%s: unreadable or not a model", bfres.string().c_str());
    return nullptr;
  }
  m->matAnim = rmat::load(m->raw.data(), m->raw.size(), m->file);
  for (const auto& tf : texFiles) {
    std::error_code ec;
    if (fs::exists(tf, ec)) {
      addBntx(*m, tf);
    }
  }
  // the model's own (often stand-ins; after the sets)
  {
    // (m->raw itself, not a copy: the model holds it as long as these; a copy doubled every model's bytes)
    std::shared_ptr<std::vector<uint8_t>> own(std::shared_ptr<std::vector<uint8_t>>(), &m->raw);
    addBntxFrom(m->bntx, own->data(), own->size(), m->file);
    m->bntxRaw.push_back(own);
  }
  // a material whose colour sampler is the stand-in albedo takes a texture its sets bake under the
  // material's own name (the grass tufts' sets; "<model>_<material>") when one exists
  {
    const std::string stem = m->file.substr(0, m->file.find('.'));
    for (Material& mt : m->mats) {
      // (the common item model's paper card, its item program, is left alone: its picture is the item's icon, given at
      // draw time (portRemake3dItemAlbedo); hidden here, every shop shelf and field item kept the GameCube picture)
      if (mt.tex.empty() || mt.tex[0].find("Dummy_AM") == std::string::npos || mt.cls.kind != rmc::Kind::Surface ||
          mt.cover || rtNameEq("#h37ece27eac0612c8/#h1ca6a21bed950a6f", mt.cls.program.c_str())) {
        continue; // (decals: their picture is in their own slot, remake_matclass.cpp; covers: black)
      }
      bool found = false;
      for (const auto& b : m->bntx) {
        for (const auto& bt : b.textures) {
          if (!found && (bt.name == mt.name || bt.name == stem + "_" + mt.name)) {
            mt.tex.push_back(bt.name);
            mt.texA0 = int(mt.tex.size()) - 1;
            found = true;
          }
        }
      }
      static const bool decals = envOn("TTYD_REMAKE_DECALS");
      if (!found && !decals) {
        mt.noDraw = true;
      }
    }
    // (diagnosis: $TTYD_REMAKE_MATLOG=1 lists each material: its colour texture, drawn or not, blend, culling)
    static const bool matLog = envOn("TTYD_REMAKE_MATLOG");
    for (const Material& mt : m->mats) {
      if (matLog) {
        RLOG("%s: material %s [%s: %s] colour %s%s blend %d cull %d%s%s%s metal %.2f",
             m->file.c_str(), mt.name.c_str(), mt.cls.program.c_str(), mt.cls.why,
             mt.tex.empty() ? "-" : mt.tex[size_t(mt.texA0)].c_str(), mt.noDraw ? " (not drawn)" : "",
             int(mt.blend), int(mt.cullBack), mt.sky ? " sky" : "", mt.unlit ? " unlit" : "",
             mt.bakeTex >= 0 ? " baked" : "", mt.metal);
      }
    }
  }
  // rest-pose bounds (the size against the GameCube model's)
  Pose p;
  std::vector<std::array<float, 12>> world;
  poseEval(*m, nullptr, 0, p, world);
  // skinning: each bone's rest pose inverted (smooth skinned vertices are stored at rest, in model space)
  m->invBind.assign(world.size(), {});
  for (size_t i = 0; i < world.size(); i++) {
    Mtx w, inv;
    std::memcpy(w, world[i].data(), sizeof(Mtx));
    if (!PSMTXInverse(w, inv)) {
      PSMTXIdentity(inv);
    }
    std::memcpy(m->invBind[i].data(), inv, sizeof(Mtx));
  }
  // rigid shapes over several bones (rigidRest): each vertex from its bone's space to model space at rest, as smooth
  // skinned vertices are stored, so the skinning (world x inverse rest) poses them
  for (auto& s : m->shapes) {
    if (!s.rigidRest) {
      continue;
    }
    s.rigidRest = false;
    const size_t n = s.pos.size() / 3;
    for (size_t v = 0; v < n && v * 4 < s.bi.size(); v++) {
      const uint16_t mi = s.bi[v * 4];
      const int b = mi < m->mtxBone.size() ? m->mtxBone[mi] : -1;
      if (b < 0 || size_t(b) >= world.size()) {
        continue;
      }
      Mtx w;
      std::memcpy(w, world[size_t(b)].data(), sizeof(Mtx));
      Vec a = {s.pos[v * 3], s.pos[v * 3 + 1], s.pos[v * 3 + 2]}, o;
      PSMTXMultVec(w, &a, &o);
      s.pos[v * 3] = o.x;
      s.pos[v * 3 + 1] = o.y;
      s.pos[v * 3 + 2] = o.z;
      if (s.nrm.size() >= v * 3 + 3) {
        Vec na = {s.nrm[v * 3], s.nrm[v * 3 + 1], s.nrm[v * 3 + 2]}, no;
        PSMTXMultVecSR(w, &na, &no);
        s.nrm[v * 3] = no.x;
        s.nrm[v * 3 + 1] = no.y;
        s.nrm[v * 3 + 2] = no.z;
      }
    }
    for (size_t v = 0; v < n; v++) { // (its bounds in model space, as a smooth skinned shape's)
      for (int k = 0; k < 3; k++) {
        const float c = s.pos[v * 3 + size_t(k)];
        s.lo[k] = v == 0 ? c : std::fmin(s.lo[k], c);
        s.hi[k] = v == 0 ? c : std::fmax(s.hi[k], c);
      }
    }
    RLOG("rigid %s %s: over several bones, skinned from them", m->file.c_str(), s.name.c_str());
  }
  bool any = false;
  for (auto& s : m->shapes) {
    Mtx w;
    if (s.bi.empty()) {
      std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
    } else {
      PSMTXIdentity(w); // (model space already)
    }
    float zs = 0;
    for (size_t v = 0; v + 2 < s.pos.size(); v += 3) {
      Vec a = {s.pos[v], s.pos[v + 1], s.pos[v + 2]}, b;
      PSMTXMultVec(w, &a, &b);
      zs += b.z;
      if (s.name.rfind("Hammer", 0) == 0 || s.name.rfind("Title", 0) == 0 || !p.vis[size_t(s.bone)]) {
        continue;
      }
      const float c[3] = {b.x, b.y, b.z};
      for (int k = 0; k < 3; k++) {
        m->bbMin[k] = any ? std::fmin(m->bbMin[k], c[k]) : c[k];
        m->bbMax[k] = any ? std::fmax(m->bbMax[k], c[k]) : c[k];
      }
      any = true;
    }
    s.zMid = s.pos.empty() ? 0 : zs / float(s.pos.size() / 3);
  }
  // vertex colours: rooms and objects never multiply them (remake_matclass.cpp: where a shader binds _c0 they are
  // the paper edge's colour, not a tint; the albedo holds the colour. Multiplied in they drew hei_00's cliff rims and
  // nok_00's house front black, a tree's trunk dark, the Gobj grass maroon and the battle floor orange-brown).
  // Characters keep theirs where a character's shader (chara/*) draws them; a character's material on a room's
  // shader (base/base, forward/base: the bosses' heavy parts) has the edge colour there too, and multiplied in it drew
  // Cortez's sword, rapier, sabre and hook solid black (11-27). $TTYD_REMAKE_MASKCLR=1 keeps them all (tests);
  // $TTYD_REMAKE_CHARCLR=1 keeps every character's (as before)
  static const bool keepMask = envOn("TTYD_REMAKE_MASKCLR");
  static const bool charClr = envOn("TTYD_REMAKE_CHARCLR");
  const bool character = bfres.generic_string().find("/character/") != std::string::npos || !wrap;
  int charDropped = 0;
  for (auto& s : m->shapes) {
    const Material& smt = m->mats[size_t(s.mat)];
    if (keepMask || s.clr.empty() || smt.cls.vtxColour ||
        (character && (charClr || smt.cls.program.rfind("chara/", 0) == 0))) {
      continue;
    }
    charDropped += character ? 1 : 0;
    s.clr.clear();
  }
  if (charDropped > 0) {
    RLOG("%s: vertex colours left out on %d character shapes (a room's shader: the edge colour)", m->file.c_str(),
         charDropped);
  }
  // a room's big triangles split for the per-vertex probe light (giSubdivide): the field rooms' own models only
  // (the light per vertex is the room's alone, drawModel)
  if (!character && giVtxOn() && bfres.generic_string().find("/map/field/") != std::string::npos) {
    const float len = giSubdivLen();
    int added = 0, shapes = 0;
    for (auto& s : m->shapes) {
      const Material& mt = m->mats[size_t(s.mat)];
      if (mt.noDraw || mt.sky || mt.unlit || mt.cover || mt.helper || mt.cls.kind != rmc::Kind::Surface ||
          size_t(s.bone) >= world.size()) {
        continue;
      }
      Mtx w;
      std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
      const int a = giSubdivide(s, w, len);
      added += a;
      shapes += a > 0 ? 1 : 0;
    }
    if (added > 0) {
      RLOG("gi subdivide %s: %d vertices more in %d shapes (edges over %.1f)", m->file.c_str(), added, shapes,
           double(len));
    }
  }
  // a sky dome: its colour is the remake shader's gradient (unusable here): one of our own in its vertex colours,
  // the horizon to the top ($TTYD_REMAKE_SKY="r g b r g b": horizon, top)
  for (auto& s : m->shapes) {
    if (!m->mats[size_t(s.mat)].skyGrad || s.pos.empty()) {
      continue;
    }
    int c[6] = {196, 230, 252, 86, 158, 232};
    if (const char* e = envGet("TTYD_REMAKE_SKY"); e != nullptr) {
      std::sscanf(e, "%d %d %d %d %d %d", &c[0], &c[1], &c[2], &c[3], &c[4], &c[5]);
    }
    const size_t n = s.pos.size() / 3;
    s.clr.assign(n * 4, 0xFF);
    const float span = std::fmax(s.hi[1] - s.lo[1], 1e-3f);
    for (size_t v = 0; v < n; v++) {
      // the lower third stays the horizon's, then up to the top
      float t = (s.pos[v * 3 + 1] - s.lo[1]) / span;
      t = std::clamp((t - 0.15f) / 0.7f, 0.0f, 1.0f);
      for (int k = 0; k < 3; k++) {
        s.clr[v * 4 + size_t(k)] = uint8_t(float(c[k]) + (float(c[3 + k]) - float(c[k])) * t);
      }
    }
  }
  // a painted sky card (a 4-vertex sky quad drawn in its own albedo) grown about its middle, its UVs with it, the
  // picture clamped top and bottom (Tex::skyObj): inside the old edges it is the same picture, outside them its edge
  // rows run on. The GameCube's cameras sit wider and higher than the remake's, so a card cut to the remake's view
  // showed its edge: a light line along the top (the repeat wrapping the bottom row in) and the clear colour past
  // it. $TTYD_REMAKE_SKYEXT=<factor> (default 4; 1 or 0: as modelled)
  static const float skyExt = [] {
    const char* e = envGet("TTYD_REMAKE_SKYEXT");
    const float k = e != nullptr && e[0] != '\0' ? float(std::atof(e)) : 4.0f;
    return k > 1.0f ? k : 1.0f;
  }();
  // Rooms only (placed objects carry window skies and star cards: pik_04's hotel, MoonA), opaque surfaces only (not
  // gon's sky glow cards or the decal skies).
  const bool roomFile = m->file.rfind("Mobj_", 0) != 0 && m->file.rfind("Gobj_", 0) != 0;
  for (auto& s : m->shapes) {
    const Material& smt = m->mats[size_t(s.mat)];
    if (skyExt <= 1.0f || !roomFile || !smt.sky || smt.skyGrad || smt.blend != kOpaque ||
        smt.cls.kind != rmc::Kind::Surface || smt.name.find("Bloom") != std::string::npos ||
        s.pos.size() != 12 || s.uv.size() != 8) {
      continue;
    }
    float c[3] = {0, 0, 0}, uc[2] = {0, 0};
    for (size_t v = 0; v < 4; v++) {
      for (int k = 0; k < 3; k++) {
        c[k] += s.pos[v * 3 + size_t(k)] * 0.25f;
      }
      for (int k = 0; k < 2; k++) {
        uc[k] += s.uv[v * 2 + size_t(k)] * 0.25f;
      }
    }
    for (int k = 0; k < 3; k++) {
      s.lo[k] = 1e30f;
      s.hi[k] = -1e30f;
    }
    for (size_t v = 0; v < 4; v++) {
      for (int k = 0; k < 3; k++) {
        float& p = s.pos[v * 3 + size_t(k)];
        p = c[k] + (p - c[k]) * skyExt;
        s.lo[k] = std::min(s.lo[k], p);
        s.hi[k] = std::max(s.hi[k], p);
      }
      for (int k = 0; k < 2; k++) {
        float& u = s.uv[v * 2 + size_t(k)];
        u = uc[k] + (u - uc[k]) * skyExt;
      }
    }
    s.dlDesc = -1; // (no display list yet; made from these on its first draw)
  }
  m->minY = m->bbMin[1];
  m->maxY = m->bbMax[1];
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  RLOG("%s: %zu bones, %zu shapes, %zu materials, %zu animations, %zu texture sets; bounds %.2f..%.2f x "
       "%.2f..%.2f y %.2f..%.2f z; %.1f ms",
       m->file.c_str(), m->bones.size(), m->shapes.size(), m->mats.size(), m->anims.size(), m->bntx.size(),
       m->bbMin[0], m->bbMax[0], m->bbMin[1], m->bbMax[1], m->bbMin[2], m->bbMax[2], ms);
  return m;
}

// ------------------------------------------------------------------------------------------------ drawing ---

double sModelUs = 0, sMapUs = 0, sModelAcc = 0, sMapAcc = 0;
unsigned sStatFrame = 0;
unsigned sLightFrame0 = 0; // sStatFrame when the room's light (its lamp scene) was last loaded
unsigned sShapesDrawn = 0, sShapesCulled = 0, sStatDrawn = 0, sStatCulled = 0;
// the display lists' bytes called this frame (each is copied into the frame's vertex buffer): the room's and objects'
// draws ($TTYD_REMAKE_DLLOG=1: a line every 300 frames)
uint64_t sDlBytes[2] = {0, 0};

struct DrawOpts {
  GXColor tint{0xFF, 0xFF, 0xFF, 0xFF};
  bool paper = false; // characters: paper parts, farthest first, soft edges blended, unlit
  bool lit = false;   // the room's light on it (rooms, map objects)
  bool cull = false;  // shapes outside the view left out (rooms)
  bool object = false; // a map object: its decals and shadow casters left out
  bool character = false; // a character pose: its own ground-shadow decal left out (the GameCube's shadow draws)
  bool capture = false;   // into a paper form's offscreen capture (portRemake3dCharCapture): no room light, cut at
                          // the capture's alpha
  GXColor post{0xFF, 0xFF, 0xFF, 0xFF}; // multiplied over the result (the room's scripted blend colour)
  int only = -1;      // one shape of the model alone (a clump out of a set: the flowers), or all
  // see-through bones (sBoneFade: per bone, 255 = drawn as itself): pass 0 leaves them out, pass 1 draws only them,
  // blended at their alpha over the rest (farthest first, depth not written)
  const std::vector<uint8_t>* fade = nullptr;
  int fadePass = 0;
  // see-through regions (sRegionNow: the GameCube's see-through walls the remake's whole-room shapes stand for):
  // pass 0 cuts each region out of the opaque shapes it crosses, pass 1 draws only those shapes, only there,
  // blended at the region's alpha (depth not written)
  bool region = false;
  int regionPass = 0;
  bool noCast = false; // left out of the sun shadow's casters (the grass tufts: the remake's grass casts none)
  // a scene of several models (a battle's theatre and set): 1 draws only the opaque shapes, 2 only the blended ones
  // (no casting), 0 both. Every model's opaque shapes first, then every model's blended ones, as the remake draws
  // forward after the whole G-buffer: a blended shape writes no depth, so a later model's opaque one behind it drew
  // over it (the string lights' bulbs under the set's backdrop)
  int blendPass = 0;
  // a placed record the remake has see-through (translucentAlpha: its fade-out clip): drawn at this alpha.
  // 255: as itself
  uint8_t seeAlpha = 0xFF;
  // shapes by their material's name: with matPrefix set, matPass 1 leaves out the materials whose name holds it,
  // 2 draws only them (the title's characters: their drop shadows apart)
  const char* matPrefix = nullptr;
  int matPass = 0;
  // into the room light's shadow map (remake_3d_api/room_light.inc): depth alone, opaque surfaces only, cut at the
  // texture's alpha where the material cuts
  bool caster = false;
};

// ------------------------------------------------------------------------------- see-through regions ---
// A GameCube part drawn see-through (blend mode 2, its vertex alpha under 230: las_1x's and aji's walls and doors,
// aaa_00's turning roof) whose place the remake's room stands for: the remake's copy is part of a whole-room shape
// (aji_00 S_yokokabe -> a shape of the room's export), so it can't be faded as a bone. Its box, reported each frame the game draws it
// (mapdrv.c, with its script's colour alpha), fades that region of the room's opaque shapes instead.
// $TTYD_REMAKE_REGIONFADE=0 leaves them opaque.
// Only see-through WALLS and DOORS fade the room (owner #25's ruling): scenery the GameCube always draws at a low
// alpha is not a wall (hei_01's distant cut-out pillars pPlane480/487 at a76 turned the remake's solid candy-bar
// pillars see-through; 652 such parts in about 100 rooms). A part fades the room when it is
//  - a judged wall or door: kRegionWalls names the room and a group on the part's path (the census of see-through
//    wall groups: aji's X-Naut rooms' okukabe/yokokabe/tokukabe and their doors, aaa_00's opening house), or
//  - its alpha is driven at run time: a script's colour alpha makes it see-through (mapObjSetColor; its vertices are
//    opaque), or its alpha has changed while the room has been up (a camera or script fade).
// Every other part is dropped; each part's verdict and reason is logged once (again if it changes).
struct RegionWall {
  const char* map;   // the room
  const char* group; // a group on the part's path, matched whole
};
const RegionWall kRegionWalls[] = {
    {"aji_00", "S_yokokabe"},       {"aji_00", "S_f1_tokukabe"},     {"aji_01", "S_aji_01_okukabe"},
    {"aji_01", "S_aji_01_yokokabe"}, {"aji_01", "S_b1_tokukabe"},     {"aji_01", "S_b1_tyokokabe"},
    {"aji_02", "S_yokokabe"},       {"aji_04", "S_yokokabe"},        {"aji_05", "S_yokokabe"},
    {"aji_06", "S_okukabe"},        {"aji_06", "S_door"},            {"aji_07", "S_okukabe"},
    {"aji_07", "S_door"},           {"aji_08", "S_okukabe"},         {"aji_08", "S_door"},
    {"aji_08", "S_ten1_okukabe"},   {"aji_08", "S_ten2_okukabe"},    {"aji_08", "S_ten3_okukabe"},
    {"aji_08", "S_ten4_okukabe"},   {"aji_09", "S_okukabe"},         {"aji_09", "S_door"},
    {"aji_12", "S_yokokabe"},       {"aji_14", "S_yokokabe1"},       {"aji_15", "S_okukabe"},
    {"aji_15", "S_yokokabe1"},      {"aji_16", "S_16_okukabe"},      {"aji_16", "S_16_door"},
    {"aji_18", "S_okukabe"},        {"aji_18", "S_yokokabe"},        {"aaa_00", "S_ie_kaiten"},
    {"jin_04", "door00"},           {"las_10", "S_door"},
};
// the judged group on `path` for `room` (nullptr: none)
const char* regionWall(const std::string& room, const char* path) {
  if (path == nullptr) {
    return nullptr;
  }
  for (const RegionWall& w : kRegionWalls) {
    if (room != w.map) {
      continue;
    }
    const size_t n = std::strlen(w.group);
    for (const char* p = path; (p = std::strstr(p, w.group)) != nullptr; p += n) {
      if ((p == path || p[-1] == '/') && (p[n] == '\0' || p[n] == '/')) {
        return w.group;
      }
    }
  }
  return nullptr;
}
struct RegionSeen {
  int lo = 256, hi = -1; // the part's alpha range while the room has been up
  int verdict = -1;      // last logged (0 dropped, 1 kept), with its reason
  std::string why;
};
std::map<std::string, RegionSeen> sRegionSeen; // by part name, this room (cleared on a room change)
struct RegionBox {
  float lo[3], hi[3]; // GameCube map units
  float alpha;        // 0..1, the part's lowest vertex alpha x its colour's
};
std::vector<RegionBox> sRegionNext; // reported while the GameCube draws (its see-through pass comes after the room)
std::vector<RegionBox> sRegionAll;  // last frame's, taken once a frame (portRemake3dFrame): every view draws by them
std::vector<RegionBox> sRegionNow;  // the ones this draw's view fades (between its eye and its player)
// the player this draw's view follows (split screen's second view: players 2 to 4; else Mario), for the fade;
// unset: Mario's (sMarioAt)
float sViewAt[3] = {};
bool sViewOk = false;
extern float sMarioAt[3]; // (where Mario is, GameCube world: the regions nearest him win; defined with the houses)
extern bool sMarioOk;

// the remake's look comes from its own shaders and light probes, which can't run here: one directional light and
// an ambient instead, over the remake's vertex colours (the painted shading stays the texture's).
// $TTYD_REMAKE_LIGHT="ambient diffuse dx dy dz" (0..255, 0..255, a world direction towards the light) for tests.
struct Light {
  uint8_t amb = 0xB4, diff = 0x5A;
  float dir[3] = {-0.35f, 0.85f, 0.4f};
  GXColor diffC{0x5A, 0x5A, 0x5A, 0xFF}; // diff in the room's sun colour (the remake's set; grey without one)
  GXColor ambC{0xB4, 0xB4, 0xB4, 0xFF};  // amb as a colour (the channel light's, rset::channel; else grey amb)
  float sunHdr[3] = {0, 0, 0};           // the HDR path's sun: its colour x intensity x the sun gain
  float noProbe[3] = {0.3f, 0.3f, 0.3f}; // the HDR path's light where no probes reach (a battle's stage)
  float sky[3] = {0, 0, 0};              // the HDR path's sky light, added to the probes' (AmbientColor x IBL)
  float skyScale = 1.0f;                 // what roomLightFit scaled sky by (SKYVIS), for skyAt's too
};
Light sLight;     // the room's (lookLoad); the fixed one until a set is read
bool sLightEnv = false; // $TTYD_REMAKE_LIGHT given: it wins over the room's set
void lightNormalize(Light& l) {
  const float n = std::sqrt(l.dir[0] * l.dir[0] + l.dir[1] * l.dir[1] + l.dir[2] * l.dir[2]);
  for (float& c : l.dir) {
    c = n > 0 ? c / n : 0;
  }
}
const Light& light() {
  static bool read = false;
  if (!read) {
    read = true;
    if (const char* e = envGet("TTYD_REMAKE_LIGHT"); e != nullptr) {
      sLightEnv = true;
      int a = sLight.amb, d = sLight.diff;
      std::sscanf(e, "%d %d %f %f %f", &a, &d, &sLight.dir[0], &sLight.dir[1], &sLight.dir[2]);
      sLight.amb = uint8_t(std::clamp(a, 0, 255));
      sLight.diff = uint8_t(std::clamp(d, 0, 255));
      sLight.diffC = GXColor{sLight.diff, sLight.diff, sLight.diff, 0xFF};
      sLight.ambC = GXColor{sLight.amb, sLight.amb, sLight.amb, 0xFF};
    }
    lightNormalize(sLight);
  }
  return sLight;
}

// ------------------------------------------------------------------------ the room's light set (room_set.h) ---
// room_set.cpp reads the set (sun, sky, fog, bloom, shadow, characters) and room_lamps.cpp the room's lamps from the
// player's own files; here the set's sun becomes the room's light.
const rset::Set& sLook = rset::now();
float sShadowDir[3] = {0, 1, 0}; // the set's own sun shadow direction (toward the sun), when sShadowDirSet
bool sShadowDirSet = false;
float sPaperDir[3] = {0, 1, 0}; // the paper characters' shadow light (toward it): the set's own, else the lit sun
bool sPaperDirSet = false;

// the light of set `name` (a room, or a battle's theatre bti_0N); lamps: the room whose lamps light it ("" none), in
// its scene for state (the room's light state, "" none). $TTYD_REMAKE_SUNFLIP=1 turns the sun around
bool sSunTurned = false; // roomLightFit turned the set's sun round to match the bake (the shadow's sun turns with it)
void lookLight(float rotYDeg);
bool sSubSlotPending = false; // lookLoad's sub-params slot couldn't be read yet: asked again each frame
void lookLoad(const std::string& room, float rotYDeg, const std::string& lamps = std::string(),
              const std::string& state = std::string()) {
  light();
  sSunTurned = false;
  if (!sLightEnv) {
    sLight = Light{};
    lightNormalize(sLight);
  }
  rlamp::load(root(), lamps, state);
  if (!rset::read(root(), room)) {
    return;
  }
  sSubSlotPending = false;
  if (!lamps.empty()) {
    // the slot of its sub render params the room's script switches to as it loads (port/remake_subparams.h;
    // gon_11 after Hooktail, jon_06 by Zonbaba's flag ...), over the set: before the sun and sky below take it.
    // Not answerable yet (a first launch's bridge table still building): the room's light loads again once it is
    const char* slot = portRemakeSubSlot(lamps.c_str());
    sSubSlotPending = portRemakeSubSlotPending() != 0;
    if (slot != nullptr && slot[0] != '\0' && rset::slot(root(), slot)) {
      RLOG("light %s: sub params %s (set %s)", lamps.c_str(), slot, room.c_str());
    }
    // a house's own slot (the first slot whose place is "<room>_<house>"); $TTYD_REMAKE_HOUSESUB=0 off
    if (!state.empty() && !envOff("TTYD_REMAKE_HOUSESUB")) {
      const std::string placed = rset::slotAt(root(), lamps + "_" + state);
      if (!placed.empty() && rset::slot(root(), placed)) {
        RLOG("light %s: house %s sub params %s (set %s)", lamps.c_str(), state.c_str(), placed.c_str(), room.c_str());
      }
    }
    // then the switch an event made in this room and the room holds (gor_01's bar and inn: portRemakeSubParamsField)
    if (const std::string held = subp::fieldSlot(lamps); held == "default" && rset::read(root(), room)) {
      RLOG("light %s: held sub params: the set itself (%s)", lamps.c_str(), room.c_str()); // (an event's "default")
    } else if (!held.empty() && rset::slot(root(), held)) {
      RLOG("light %s: held sub params %s (set %s)", lamps.c_str(), held.c_str(), room.c_str());
    }
  }
  lookLight(rotYDeg);
}

// a direction toward a light in the GameCube's world from its height and turn in the remake room (degrees)
void dirFrom(float upDeg, float turnDeg, float rotYDeg, float out[3]) {
  const float flip = envOn("TTYD_REMAKE_SUNFLIP") ? 180.0f : 0.0f;
  const float p = upDeg * 3.14159265f / 180.0f, y = (turnDeg + flip + rotYDeg) * 3.14159265f / 180.0f;
  out[0] = std::cos(p) * std::sin(y);
  out[1] = std::sin(p);
  out[2] = std::cos(p) * std::cos(y);
}

// the room's light (sLight) from the set as it is now: lookLoad's last step, and every frame of a sub-params blend
// (remake_3d_api/sublight.inc). Ours: the sun at its colour, the sky as its tint over the diffuse cube's mean plus
// the constant ambient; where no probes reach (a battle stage without its own), the sky alone, else a neutral grey
void lookLight(float rotYDeg) {
  const rset::Set& k = sLook;
  if (sLightEnv) {
    return;
  }
  if (k.sunSet) {
    dirFrom(k.sunUp, k.sunTurn, rotYDeg, sLight.dir);
    lightNormalize(sLight);
  }
  // the sun shadow's own direction where the set gives one: the room light's map is drawn from there
  // (remake_3d_api/room_light.inc)
  sShadowDirSet = k.shadow && k.shadowOwn;
  if (sShadowDirSet) {
    dirFrom(k.shadowUp, k.shadowTurn, rotYDeg, sShadowDir);
  }
  sPaperDirSet = k.paper && (k.paperOwn || k.sunSet);
  if (sPaperDirSet) {
    dirFrom(k.paperOwn ? k.paperUp : k.sunUp, k.paperOwn ? k.paperTurn : k.sunTurn, rotYDeg, sPaperDir);
  }
  constexpr float kNoSky = 0.3f; // ours: the grey a shape takes where neither probes nor a sky reach
  const bool sky = k.cube || k.flat[0] + k.flat[1] + k.flat[2] > 0.0f;
  for (int i = 0; i < 3; i++) {
    sLight.sunHdr[i] = std::max(0.0f, k.sunRgb[i]);
    sLight.sky[i] = ((k.cube ? std::max(0.0f, k.skyRgb[i] * k.cubeRgb[i]) : 0.0f) + std::max(0.0f, k.flat[i])) * rset::skyGain(k);
  }
  // (a set with a cube but a black sky (the battle stages' bti_01_hei_stg0: sky 0, flat 0) is no sky: the shapes no
  // probe reaches, a lit object on the stage (the level-up plates), took a 0 ambient and drew black off the sun)
  const bool skyLit = sky && sLight.sky[0] + sLight.sky[1] + sLight.sky[2] > 0.01f;
  for (int i = 0; i < 3; i++) {
    sLight.noProbe[i] = skyLit ? sLight.sky[i] : kNoSky;
  }
  rset::channel(sLight.noProbe, sLight.sunHdr, sLight.ambC, sLight.diffC);
}

// ------------------------------------------------------------- the remake's light probes (packet L1's finding) ---
// map/field/<room>.probe.header + .probe.bntx: the room's baked indirect light on a grid (in the remake's room units):
// four RGB lobes (R11G11B10 float 3-D textures axis0..3, nx x nz x ny, block-linear with a block depth). Their
// average at a shape's middle becomes its ambient, and paper characters take its colour, so things take the room's
// light as in the remake. $TTYD_REMAKE_GI="room character saturation floor" (giGains; "0 0" off).
struct GiVolume {
  int nx = 0, ny = 0, nz = 0;
  float org[3]{}, step[3]{};
  std::vector<float> rgb; // ((y * nz + z) * nx + x) * 3; a probe inside a wall is black (left out)
  float ref = 1.0f;       // the bright end (95th percentile of the probes' luma): what full light is
  float mean[3] = {0, 0, 0}; // the probes' mean (unnormalised, walls left out)
  // the probe file's "shadowLight" (R16 float, same grid): how much of the sun
  // reaches each probe, 0..1. rsh_04's noon slices show the three windows' light shafts as bright wedges in a dark car,
  // as the remake's gallery render shows the sun only in window patches. One float a probe (empty: the
  // file has none). Read always; shapes use it only with SUNVIS, characters by default (CHARVIS)
  std::vector<float> sunVis;
  float visMean = -1.0f; // sunVis's mean over the probes in the open (-1: no shadowLight): how open the room is (SKYVIS)
};
GiVolume sGi;
extern std::string sRoomName; // (the remake room's name, for the logs: defined with the rooms)
unsigned sGiGen = 0; // (giLoad: a new probe set; the shapes' per-vertex light is made again)
Mtx sToRemake; // GameCube world to the remake room's units (the room transform's inverse)
bool sToRemakeOk = false;
bool sStageGi = false; // sGi holds a battle stage's probes (stageLook), in the theatre's units (the world / 10)
// the theatre's own set (bti_0N) in a battle whose stage has a set of its own: the hall, its drapes and floor take the
// theatre's light (its even ambient), the stage's scenery the stage's (stageDraw). ok false: the stage's for all
rset::Set sTheatreLook;
bool sStageGiBorrowed = false; // a stage set's probes are the theatre's (no own set): its sky is not cut by their openness

// $TTYD_REMAKE_GI="room character saturation floor": the room's ambient gain, the characters' tint gain, how much
// of the probes' colour the ambient keeps (0 grey .. 1 all) and its floor (the share of full ambient a probe at no
// light still gets). r60_light (hei_00): at 0.8 with the colour kept whole and a 0.25 floor, lit shapes came out
// darker and greener than unlit ones (fences olive, mean luma 100 vs 116); r60_light_T: even 35% of hei_00's green
// probes left the fences olive (saturation 0 gave them back their tan), and an ambient near 0.85 plus the sun clamped
// every face to full, so the sun's side never showed. Now grey-ish and lower, so faces away from the sun fall
// below its side.
const float* giGains() {
  static float g[4] = {0.7f, 0.45f, 0.1f, 0.7f};
  static bool read = false;
  if (!read) {
    read = true;
    if (const char* e = envGet("TTYD_REMAKE_GI"); e != nullptr) {
      std::sscanf(e, "%f %f %f %f", &g[0], &g[1], &g[2], &g[3]);
    }
  }
  return g;
}

// ours: the probes' colour 0.75 of the way from its own grey ($TTYD_RL_PSAT: 1 as baked, 0 grey), for the warm bounce that the
// remake's tone takes out where our per-channel curve keeps it
void probeSat(float p[3]) {
  static const float sat = [] {
    const char* e = std::getenv("TTYD_RL_PSAT");
    return e != nullptr && e[0] != '\0' ? std::strtof(e, nullptr) : 0.75f;
  }();
  if (sat == 1.0f) {
    return;
  }
  const float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
  for (int k = 0; k < 3; k++) {
    p[k] = std::max(0.0f, y + sat * (p[k] - y));
  }
}

// ours: an enclosed room's fill (class B: aji_02, dou_00). A closed room the sky does not reach (its sky term, after
// SKYVIS, under a tenth of its probes' mean) is lit by its probes alone, and the surfaces whose probes are dim (aji_02's
// steel walls: 0.05 against the room's 0.16) drew crushed to black where the GameCube's are lit steel. There a
// vertex's probe light is raised to at least this share of the room's mean, in its colour (1.5: by eye on aji_02
// and dou_00; 0.6 moved neither by a luma point, aji_02's steel is dark in its own texture).
// $TTYD_RL_FILL=<share> (0: off)
void probeFill(float p[3], const float sky[3]) {
  static const float share = [] {
    const char* e = std::getenv("TTYD_RL_FILL");
    return e != nullptr && e[0] != '\0' ? std::strtof(e, nullptr) : 1.5f;
  }();
  const float my = 0.2126f * sGi.mean[0] + 0.7152f * sGi.mean[1] + 0.0722f * sGi.mean[2];
  const float sy = 0.2126f * sky[0] + 0.7152f * sky[1] + 0.0722f * sky[2];
  // (enclosed: the probes' openness (SKYVIS) under 0.6 too; jin_00's courtyard (0.71, a weak magenta sky) took the
  // fill and lost its night: the pillars went flat purple)
  if (share <= 0.0f || my <= 1e-4f || sy >= 0.1f * my || sGi.visMean < 0.0f || sGi.visMean >= 0.6f) {
    return;
  }
  const float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
  const float lift = share * my - y;
  if (lift > 0.0f) {
    for (int k = 0; k < 3; k++) {
      p[k] += lift * sGi.mean[k] / my;
    }
  }
}

float f11(uint32_t v, int mb) {
  const uint32_t e = (v >> mb) & 0x1F, m = v & ((1u << mb) - 1);
  return e == 0 ? std::ldexp(float(m) / float(1u << mb), -14)
                : std::ldexp(1.0f + float(m) / float(1u << mb), int(e) - 15);
}

// a 3-D block-linear texture's texel (x, y, z) bytes: GOBs of 64 bytes x 8 rows, blocks of 8 << bhl rows x bd slices
uint64_t texel3d(int x, int y, int z, int w, int h, int bpp, int bhl, int bdl) {
  const int gw = (w * bpp + 63) / 64, gh = 8 << bhl, bd = 1 << bdl, by = (h + gh - 1) / gh;
  const int xb = x * bpp;
  const uint64_t blk = (uint64_t(z / bd) * uint64_t(by) + uint64_t(y / gh)) * uint64_t(gw) + uint64_t(xb / 64);
  const uint64_t gob =
      uint64_t(((xb % 64) / 32) * 256 + ((y % 8) / 2) * 64 + ((xb % 32) / 16) * 32 + (y % 2) * 16 + (xb % 16));
  return blk * (512ull << bhl) * uint64_t(bd) + uint64_t(z % bd) * (512ull << bhl) + uint64_t((y % gh) / 8) * 512 +
         gob;
}

void giLoad(const std::string& room, const char* folder = "field") {
  sGi = GiVolume{};
  sGiGen++;
  if (giGains()[0] <= 0.0f && giGains()[1] <= 0.0f) {
    return;
  }
  const fs::path dir = fs::path(root()) / "map" / folder; // (map/field/<room>, map/battle/<stage set>)
  std::vector<uint8_t> h, d;
  if (!rtex::readFile((dir / (room + ".probe.header.zst")).string(), h) || h.size() < 48 ||
      !rtex::readFile((dir / (room + ".probe.bntx.zst")).string(), d) || d.size() < 0x30) {
    return;
  }
  const Rd hr{h.data(), h.size()}, r{d.data(), d.size()};
  GiVolume g;
  g.nx = int(hr.u32(12));
  g.ny = int(hr.u32(16));
  g.nz = int(hr.u32(20));
  for (int k = 0; k < 3; k++) {
    g.org[k] = hr.f32(24 + 4 * k);
    g.step[k] = hr.f32(36 + 4 * k);
  }
  const size_t n = size_t(g.nx) * size_t(g.ny) * size_t(g.nz);
  if (n == 0 || n > 4000000 || g.step[0] <= 0 || g.step[1] <= 0 || g.step[2] <= 0) {
    return;
  }
  g.rgb.assign(n * 3, 0.0f);
  int lobes = 0;
  const uint32_t cnt = r.u32(0x24);
  const uint64_t arr = r.u64(0x28);
  for (uint32_t i = 0; i < cnt && i < 64; i++) {
    const uint64_t ti = r.u64(arr + 8 * i);
    const std::string name = r.str(r.u64(ti + 0x60));
    const uint32_t fmt = r.u32(ti + 0x1C);
    const int w = int(r.u32(ti + 0x24)), hh = int(r.u32(ti + 0x28)), dep = int(r.u32(ti + 0x2C));
    const uint32_t lay = r.u32(ti + 0x34);
    // (the characters take their sun through it: CHARVIS in charColorAt)
    if (name == "shadowLight" && fmt == 0x0A05 && w == g.nx && hh == g.nz && dep == g.ny) {
      const uint64_t off = r.u64(r.u64(ti + 0x70));
      g.sunVis.assign(n, 1.0f);
      for (int y = 0; y < g.ny; y++) {
        for (int z = 0; z < g.nz; z++) {
          for (int x = 0; x < g.nx; x++) {
            const uint16_t v = r.u16(off + texel3d(x, z, y, w, hh, 2, int(lay & 7), int((lay >> 4) & 7)));
            const float f = (v & 0x7C00) == 0x7C00 ? 1.0f : f11(v & 0x7FFF, 10) * ((v & 0x8000) != 0 ? -1.0f : 1.0f);
            g.sunVis[(size_t(y) * size_t(g.nz) + size_t(z)) * size_t(g.nx) + size_t(x)] = std::clamp(f, 0.0f, 1.0f);
          }
        }
      }
      continue;
    }
    if (name.rfind("axis", 0) != 0 || (fmt >> 8) != 0x0F || w != g.nx || hh != g.nz || dep != g.ny) {
      continue;
    }
    const uint64_t off = r.u64(r.u64(ti + 0x70));
    for (int y = 0; y < g.ny; y++) {
      for (int z = 0; z < g.nz; z++) {
        for (int x = 0; x < g.nx; x++) {
          const uint32_t v = r.u32(off + texel3d(x, z, y, w, hh, 4, int(lay & 7), int((lay >> 4) & 7)));
          const size_t at = (size_t(y) * size_t(g.nz) + size_t(z)) * size_t(g.nx) + size_t(x);
          float* o = &g.rgb[at * 3];
          const float c[3] = {f11(v & 0x7FF, 6), f11((v >> 11) & 0x7FF, 6), f11((v >> 22) & 0x3FF, 5)};
          for (int k = 0; k < 3; k++) {
            o[k] += c[k];
          }
        }
      }
    }
    lobes++;
  }
  if (lobes == 0) {
    return;
  }
  std::vector<float> luma;
  for (size_t i = 0; i < n; i++) {
    for (int k = 0; k < 3; k++) {
      g.rgb[i * 3 + size_t(k)] /= float(lobes);
    }
    const float l = 0.3f * g.rgb[i * 3] + 0.59f * g.rgb[i * 3 + 1] + 0.11f * g.rgb[i * 3 + 2];
    if (l > 1e-4f) {
      luma.push_back(l);
      for (int k = 0; k < 3; k++) {
        g.mean[k] += g.rgb[i * 3 + size_t(k)];
      }
    }
  }
  if (luma.empty()) {
    return;
  }
  for (float& m : g.mean) {
    m /= float(luma.size());
  }
  std::nth_element(luma.begin(), luma.begin() + ptrdiff_t(luma.size() * 95 / 100), luma.end());
  g.ref = std::max(luma[luma.size() * 95 / 100], 1e-3f);
  if (!g.sunVis.empty()) {
    double vs = 0.0;
    size_t vn = 0;
    for (size_t i = 0; i < n; i++) {
      if (g.rgb[i * 3] + g.rgb[i * 3 + 1] + g.rgb[i * 3 + 2] > 1e-4f) {
        vs += g.sunVis[i];
        vn++;
      }
    }
    g.visMean = vn > 0 ? float(vs / double(vn)) : -1.0f;
  }
  // (diagnosis: $TTYD_REMAKE_GILOG=1: the grid's place and each layer up its mean and brightest probe, and how many
  // are black)
  if (envOn("TTYD_REMAKE_GILOG")) {
    RLOG("probes %s: org %.2f %.2f %.2f step %.2f %.2f %.2f", room.c_str(), g.org[0], g.org[1], g.org[2], g.step[0],
         g.step[1], g.step[2]);
    for (int y = 0; y < g.ny; y++) {
      double sum = 0;
      float mx = 0;
      int black = 0, cnt = 0;
      for (int z = 0; z < g.nz; z++) {
        for (int x = 0; x < g.nx; x++) {
          const float* c = &g.rgb[((size_t(y) * size_t(g.nz) + size_t(z)) * size_t(g.nx) + size_t(x)) * 3];
          const float l = 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2];
          sum += l;
          mx = std::max(mx, l);
          black += l <= 1e-4f ? 1 : 0;
          cnt++;
        }
      }
      RLOG("probes %s y%d: mean %.3f max %.3f black %d/%d", room.c_str(), y, sum / std::max(cnt, 1), mx, black, cnt);
    }
  }
  sGi = std::move(g);
  RLOG("probes: %s, %dx%dx%d, %d lobes%s%s, full light %.3f, mean %.3f %.3f %.3f", room.c_str(), sGi.nx, sGi.ny,
       sGi.nz, lobes, "", sGi.sunVis.empty() ? "" : " (sun by shadowLight)", sGi.ref,
       sGi.mean[0], sGi.mean[1], sGi.mean[2]);
}

// a GameCube world direction (a shape's mean normal, length <= 1) into the remake room's axes, its length kept
bool toRemakeDir(const float w[3], float out[3]) {
  out[0] = out[1] = out[2] = 0.0f;
  const float l = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
  if (!sToRemakeOk || l < 1e-4f) {
    return false;
  }
  Vec a = {w[0], w[1], w[2]}, b;
  PSMTXMultVecSR(sToRemake, &a, &b);
  const float m = std::sqrt(b.x * b.x + b.y * b.y + b.z * b.z);
  if (m < 1e-8f) {
    return false;
  }
  out[0] = b.x / m * l;
  out[1] = b.y / m * l;
  out[2] = b.z / m * l;
  return true;
}

// the probes' light at a GameCube world place, over full light (1: the room's bright end); false: none here. The
// four lobes are averaged. vis (when the probes carry shadowLight): the sun's share reaching that place, 0..1
// a probe inside geometry. The remake's bake leaves those near black, not 0: tik_19's chest platform is a block of
// them (lobes ~0.005 against the room's 0.3-0.4, its total light a flat 0.03), so Mario and Goombella standing on it took
// a mean of buried and open probes and drew near black. Below this share of the room's full light (sGi.ref) a probe
// counts as inside a wall. $TTYD_REMAKE_GIBURIED=<share> (0: exact zeros only, the old way)
float giBuriedShare() {
  static const float share = [] {
    const char* e = envGet("TTYD_REMAKE_GIBURIED");
    return e != nullptr && e[0] != '\0' ? std::strtof(e, nullptr) : 0.015f;
  }();
  return share;
}

bool giBuried(const float* v) {
  return v[0] + v[1] + v[2] <= 1e-4f || 0.3f * v[0] + 0.59f * v[1] + 0.11f * v[2] < giBuriedShare() * sGi.ref;
}

bool giSample(const Vec& gc, float out[3], float* vis = nullptr) {
  if (sGi.rgb.empty() || !sToRemakeOk) {
    return false;
  }
  Vec p;
  Vec in = gc;
  PSMTXMultVec(sToRemake, &in, &p);
  const float f[3] = {(p.x - sGi.org[0]) / sGi.step[0], (p.y - sGi.org[1]) / sGi.step[1],
                      (p.z - sGi.org[2]) / sGi.step[2]};
  const int n[3] = {sGi.nx, sGi.ny, sGi.nz};
  int i0[3];
  float t[3];
  for (int k = 0; k < 3; k++) {
    const float c = std::clamp(f[k], 0.0f, float(n[k] - 1));
    i0[k] = std::min(int(c), std::max(n[k] - 2, 0));
    t[k] = n[k] > 1 ? c - float(i0[k]) : 0.0f;
  }
  float acc[3] = {0, 0, 0}, wsum = 0, vacc = 0;
  const bool wantVis = vis != nullptr && !sGi.sunVis.empty();
  // (a place among near-black probes only, a dark passage: those, as before, not the room's mean)
  int buried = 0, pass = 0;
  for (; pass < 2 && wsum <= 1e-4f; pass++) {
    acc[0] = acc[1] = acc[2] = 0;
    wsum = vacc = 0;
    buried = 0;
    for (int c = 0; c < 8; c++) {
      const int ix = std::min(i0[0] + (c & 1), n[0] - 1), iy = std::min(i0[1] + ((c >> 1) & 1), n[1] - 1),
                iz = std::min(i0[2] + ((c >> 2) & 1), n[2] - 1);
      const float w =
          ((c & 1) ? t[0] : 1 - t[0]) * (((c >> 1) & 1) ? t[1] : 1 - t[1]) * (((c >> 2) & 1) ? t[2] : 1 - t[2]);
      const size_t at = (size_t(iy) * size_t(sGi.nz) + size_t(iz)) * size_t(sGi.nx) + size_t(ix);
      const float* v = &sGi.rgb[at * 3];
      if (pass == 0 && w > 0 && giBuried(v) && v[0] + v[1] + v[2] > 1e-4f) {
        buried++;
      }
      if ((pass == 0 ? giBuried(v) : v[0] + v[1] + v[2] <= 1e-4f) || w <= 0) {
        continue; // inside a wall
      }
      for (int k = 0; k < 3; k++) {
        acc[k] += v[k] * w;
      }
      if (wantVis) {
        vacc += sGi.sunVis[at] * w;
      }
      wsum += w;
    }
  }
  if (buried > 0) {
    // (once a room and outcome: the GIBURIED rule fired here)
    static std::set<std::string> logged;
    const std::string key = sRoomName + (pass == 1 ? " left out" : " kept (all near black)");
    if (logged.insert(key).second) {
      RLOG("gi buried %s: %d near-black probes about %.0f %.0f %.0f %s (below %.3f of full light %.3f)",
           sRoomName.c_str(), buried, double(gc.x), double(gc.y), double(gc.z),
           pass == 1 ? "left out" : "kept: none open around", double(giBuriedShare()), double(sGi.ref));
    }
  }
  if (wsum <= 1e-4f) {
    return false;
  }
  for (int k = 0; k < 3; k++) {
    out[k] = acc[k] / wsum / sGi.ref;
  }
  if (wantVis) {
    *vis = vacc / wsum;
  }
  return true;
}

// the probes' light on a surface point (gc: GameCube world; nr: its unit normal in the remake room's axes), over
// full light, as the remake lights each pixel: from the probes around the point on its own side. One sample a shape
// at its middle (giSample) took the light of whatever the middle sat among: tik_12's right wall (x 5) sits
// 0.8 of a probe step from the dark entrance passage's probes behind it (luma 0.01 vs the room side's 0.15) and drew
// black; its floor's middle sits by the carpet's lit pool (4x full light) and drew the whole floor lit; aji_01's
// room-wide shapes (Black, Bomb, Caution and the like: one shape spans the hall) took a middle inside a wall (no probe:
// the room's mean) or 1/10 of their surface's light. Here: half a probe step out along the normal, and of the
// eight probes around it only those in front of the surface (behind it: the far side of the wall, another room's
// light) and outside geometry (black). GUESS (no shader source): normal offset + back-face rejection is the common
// way a probe grid is read per pixel; the 3-D textures carry no validity of their own beyond black probes.
// false: no probe in front (the caller keeps the shape's light)
bool giSurf(const Vec& gc, const float nr[3], float out[3]) {
  if (sGi.rgb.empty() || !sToRemakeOk) {
    return false;
  }
  Vec p;
  Vec in = gc;
  PSMTXMultVec(sToRemake, &in, &p);
  const float st = std::min({sGi.step[0], sGi.step[1], sGi.step[2]});
  const float q[3] = {p.x + nr[0] * 0.5f * st, p.y + nr[1] * 0.5f * st, p.z + nr[2] * 0.5f * st};
  const int n[3] = {sGi.nx, sGi.ny, sGi.nz};
  int i0[3];
  float t[3];
  for (int k = 0; k < 3; k++) {
    const float c = std::clamp((q[k] - sGi.org[k]) / sGi.step[k], 0.0f, float(n[k] - 1));
    i0[k] = std::min(int(c), std::max(n[k] - 2, 0));
    t[k] = n[k] > 1 ? c - float(i0[k]) : 0.0f;
  }
  const float slack = -0.05f * st; // (a probe on the surface's own plane counts)
  float acc[3] = {0, 0, 0}, wsum = 0;
  for (int pass = 0; pass < 2 && wsum <= 1e-4f; pass++) { // (near-black probes only: those, as before)
    acc[0] = acc[1] = acc[2] = 0;
    wsum = 0;
    for (int c = 0; c < 8; c++) {
      const int ix = std::min(i0[0] + (c & 1), n[0] - 1), iy = std::min(i0[1] + ((c >> 1) & 1), n[1] - 1),
                iz = std::min(i0[2] + ((c >> 2) & 1), n[2] - 1);
      const float w =
          ((c & 1) ? t[0] : 1 - t[0]) * (((c >> 1) & 1) ? t[1] : 1 - t[1]) * (((c >> 2) & 1) ? t[2] : 1 - t[2]);
      if (w <= 0) {
        continue;
      }
      const size_t at = (size_t(iy) * size_t(sGi.nz) + size_t(iz)) * size_t(sGi.nx) + size_t(ix);
      const float* v = &sGi.rgb[at * 3];
      if (pass == 0 ? giBuried(v) : v[0] + v[1] + v[2] <= 1e-4f) {
        continue; // inside a wall
      }
      const float d = (sGi.org[0] + float(ix) * sGi.step[0] - p.x) * nr[0] +
                      (sGi.org[1] + float(iy) * sGi.step[1] - p.y) * nr[1] +
                      (sGi.org[2] + float(iz) * sGi.step[2] - p.z) * nr[2];
      if (d < slack) {
        continue; // behind the surface
      }
      for (int k = 0; k < 3; k++) {
        acc[k] += v[k] * w;
      }
      wsum += w;
    }
  }
  if (wsum <= 1e-4f) {
    return false;
  }
  for (int k = 0; k < 3; k++) {
    out[k] = acc[k] / wsum / sGi.ref;
  }
  return true;
}

// a rough metal's environment light: metal x the IBL cube's mean, added to its ambient (materials #16).
// $TTYD_REMAKE_METALENV=<gain> (1; 0 = off)
float metalEnvGain() {
  static const float g = [] {
    const char* e = envGet("TTYD_REMAKE_METALENV");
    return e != nullptr && e[0] != '\0' ? std::clamp(std::strtof(e, nullptr), 0.0f, 4.0f) : 1.0f;
  }();
  return g;
}

// $TTYD_REMAKE_GIVTX=0: one probe light a shape again (its middle's, the old way). On by default
bool giVtxOn() {
  static const bool v = [] {
    const char* e = envGet("TTYD_REMAKE_GIVTX");
    return e == nullptr || e[0] != '0';
  }();
  return v;
}

// a shape's ambient per vertex (Shape::giClr) for its place mw (its bone's space to the GameCube world): each
// vertex's probe light on its own side (giSurf; where none is in front, the plain sample there, then the room's mean)
// times the probe gain, plus the sky term and add (a metal's environment), through the tone as the shape's one
// ambient was. HDR mean -> meanA (the sun's step is taken from it). Made again when the place, the probes or the set
// change; a shape that moves every frame (a lift, a door swing) is made again at most every 8 frames. false: none
bool giVtxBuild(Shape& s, const Mtx mw, const float add[3], float meanA[3]) {
  const size_t nv = s.pos.size() / 3;
  if (nv == 0 || s.nrm.size() != s.pos.size() || nv > 0xFFFF) {
    return false;
  }
  // the key: the place, the probe set, the set's sky and tone, the extra
  uint64_t key = 1469598103934665603ull;
  auto mix = [&](const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; i++) {
      key = (key ^ b[i]) * 1099511628211ull;
    }
  };
  mix(mw, sizeof(Mtx));
  mix(&sGiGen, sizeof(sGiGen));
  mix(light().sky, sizeof(float) * 3);
  mix(add, sizeof(float) * 3);
  const float tk[3] = {sLook.stops, rset::probeGain(sLook), rset::headroom()};
  mix(tk, sizeof(tk));
  if (key == 0) {
    key = 1;
  }
  if (!s.giClr.empty() && (s.giKey == key || sStatFrame - s.giFrame < 8u)) {
    std::memcpy(meanA, s.giMeanA, sizeof(s.giMeanA));
    return true; // (as made; or moving: the last one for a few frames)
  }
  s.giKey = key;
  s.giFrame = sStatFrame;
  s.giClr.resize(nv * 4);
  double sum[3] = {0, 0, 0}, sumA[3] = {0, 0, 0};
  size_t surf = 0, mid = 0; // (diagnosis: how each vertex found its probes)
  for (size_t v = 0; v < nv; v++) {
    Vec a = {s.pos[v * 3], s.pos[v * 3 + 1], s.pos[v * 3 + 2]}, b;
    PSMTXMultVec(mw, &a, &b);
    Vec na = {s.nrm[v * 3], s.nrm[v * 3 + 1], s.nrm[v * 3 + 2]}, nb;
    PSMTXMultVecSR(mw, &na, &nb);
    const float nl = std::sqrt(nb.x * nb.x + nb.y * nb.y + nb.z * nb.z);
    float nw[3] = {0, 0, 0}, nr[3];
    if (nl > 1e-8f) {
      nw[0] = nb.x / nl;
      nw[1] = nb.y / nl;
      nw[2] = nb.z / nl;
    }
    float g[3];
    bool have = toRemakeDir(nw, nr) && giSurf(b, nr, g);
    surf += have ? 1 : 0;
    if (!have) {
      have = giSample(b, g);
      mid += have ? 1 : 0;
    }
    float hdr[3], pr[3];
    for (int k = 0; k < 3; k++) {
      pr[k] = have ? g[k] * sGi.ref : sGi.mean[k];
    }
    probeSat(pr);
    probeFill(pr, light().sky);
    for (int k = 0; k < 3; k++) {
      hdr[k] = pr[k] * rset::probeGain(sLook) + light().sky[k] + add[k];
      sumA[k] += hdr[k];
    }
    uint8_t* c = &s.giClr[v * 4];
    for (int k = 0; k < 3; k++) {
      c[k] = u8(std::clamp(rset::shownGx(hdr[k]), 0.0f, 1.0f) * 255.0f + 0.5f); // (the channel's ambient end)
      sum[k] += c[k];
    }
    c[3] = 0xFF;
  }
  s.giMean = GXColor{u8(sum[0] / double(nv) + 0.5), u8(sum[1] / double(nv) + 0.5), u8(sum[2] / double(nv) + 0.5), 0xFF};
  for (int k = 0; k < 3; k++) {
    meanA[k] = float(sumA[k] / double(nv));
  }
  s.giMeanA[0] = meanA[0];
  s.giMeanA[1] = meanA[1];
  s.giMeanA[2] = meanA[2];
  // (diagnosis: $TTYD_REMAKE_GISHAPELOG=1: each shape's mean ambient and how its vertices found probes)
  static const bool shapeLog = envOn("TTYD_REMAKE_GISHAPELOG");
  if (shapeLog) {
    RLOG("gishape %s %s: %zu vertices, %zu on their side, %zu by place, %zu the room's mean; mean %u %u %u (light %.3f %.3f %.3f)",
         sRoomName.c_str(), s.name.c_str(), nv, surf, mid, nv - surf - mid, unsigned(s.giMean.r), unsigned(s.giMean.g),
         unsigned(s.giMean.b), double(meanA[0]), double(meanA[1]), double(meanA[2]));
  }
  return true;
}

// a paper character's light where it stands (at: its middle, GameCube world): the whole decision, so the remake's
// models and the PM64 sprites (portRemakeCharLight) take the same light. false: none to give (the GameCube tint
// stays as it is). Ours: the probes' light there (x the set's bounce, x the characters' indirect share) plus the sky,
// and the sun (x its share reaching there, x the characters' direct share) through a half-Lambert wrap, so a paper
// sheet seen at any angle to the sun keeps a lit side (the wrap's mean over the sheet: (1 + w) / 2 of the sun);
// the self-light floor as a minimum, the add colour on top, and the lit share mixing toward the plain drawn colour
bool charColorAt(const Vec& at, GXColor& c, float* ext = nullptr) {
  // only over a remake room or battle stage: with the maps off the GameCube's room lights the scene
  if (!portRemake3dRoomActive() || sLightEnv) {
    return false;
  }
  // (CHARVIS: the sun times its share reaching where the character stands, the probes' shadowLight: a character
  // has no baked shadow to take the sun away. $TTYD_REMAKE_CHARVIS=0: the whole sun)
  static const bool charVis = !envOff("TTYD_REMAKE_CHARVIS");
  float g[3] = {0, 0, 0}, vis = 1.0f;
  const bool have = giSample(at, g, charVis ? &vis : nullptr);
  const rset::Set& lk = sLook;
  static const bool chara = !envOff("TTYD_REMAKE_CHARA"); // ($TTYD_REMAKE_CHARA=0: the room's light as is)
  const bool useCh = chara && lk.ok && lk.chars;
  const float ind = useCh ? lk.chIndirect : 1.0f, dir = useCh ? lk.chDirect : 1.0f;
  const float wrap = useCh ? std::min(1.0f, 0.63f + 0.5f * lk.chWrap) : 1.0f; // (ours, by eye: 0.88 at the sets' 0.5)
  float a[3], sun[3], pr[3];
  const bool anyProbe = have || (sToRemakeOk && !sGi.rgb.empty());
  for (int k = 0; k < 3; k++) {
    pr[k] = have ? g[k] * sGi.ref : sGi.mean[k];
  }
  probeSat(pr);
  // (the set's probe gain as the room's shapes take it (probeGain: the shade lift too): with the bounce alone, gor_01's
  // characters drew 0.10-0.16 darker than its walls; $TTYD_RL_CHBOUNCE=1: the bounce alone)
  static const bool chBounce = envOn("TTYD_RL_CHBOUNCE");
  const float pg = chBounce ? lk.bounce : rset::probeGain(lk);
  // the room's lamps on the character (CHLAMP): the lamps light the room's shapes through GX but a paper character
  // takes one colour, and an indoor room's characters (eki_01: probes x the characters' indirect 0.30, no sun in) drew
  // a dull 90 grey under the station's lamps where its walls glow orange. Each lamp reaching the character adds its
  // colour x strength with the lamps' own falloff (1 / (1 + 9 (d / reach)^2)), as direct light through the wrap.
  // $TTYD_RL_CHLAMP=<gain> (ours: 1; 0 off)
  static const float chLamp = [] {
    const char* e = std::getenv("TTYD_RL_CHLAMP");
    return e != nullptr && e[0] != '\0' ? std::strtof(e, nullptr) : 1.0f;
  }();
  float lamp[3] = {0, 0, 0};
  if (chLamp > 0.0f && rlamp::any()) {
    const float p0[3] = {at.x, at.y, at.z};
    rlamp::Pool pl[8];
    const int n = rlamp::pools(p0, p0, pl, 8);
    for (int i = 0; i < n; i++) {
      const float d2 = (pl[i].p[0] - at.x) * (pl[i].p[0] - at.x) + (pl[i].p[1] - at.y) * (pl[i].p[1] - at.y) +
                       (pl[i].p[2] - at.z) * (pl[i].p[2] - at.z);
      const float f = 1.0f / (1.0f + 9.0f * d2 / std::max(pl[i].end * pl[i].end, 1e-3f));
      for (int k = 0; k < 3; k++) {
        lamp[k] += pl[i].rgb[k] * f * chLamp;
      }
    }
  }
  for (int k = 0; k < 3; k++) {
    a[k] = anyProbe ? (pr[k] * pg + light().sky[k]) * ind : light().noProbe[k] * ind;
    sun[k] = (light().sunHdr[k] * vis + lamp[k]) * dir * wrap;
    if (useCh) {
      a[k] = std::max(a[k], lk.chFloor) + lk.chAdd[k];
    }
  }
  float shownC[3];
  for (int k = 0; k < 3; k++) {
    float v = rset::shown(a[k] + sun[k]);
    if (useCh) {
      v = 1.0f + (v - 1.0f) * lk.chLit; // (the lit share: 0 leaves the drawn colour as it is)
    }
    shownC[k] = std::clamp(v, 0.0f, 1.0f);
  }
  c = GXColor{u8(shownC[0] * 255.0f + 0.5f), u8(shownC[1] * 255.0f + 0.5f), u8(shownC[2] * 255.0f + 0.5f), 0xFF};
  {
    static std::string logged;
    if (useCh && have && logged != lk.name) { // (the first with its probes: before them it is the grey)
      logged = lk.name;
      RLOG("characters' light %s: indirect %.2f direct %.2f wrap %.2f floor %.2f, sun share %.2f, lamps %.2f %.2f %.2f "
           "-> %u %u %u", lk.name.c_str(), double(ind), double(dir), double(lk.chWrap), double(lk.chFloor), double(vis),
           double(lamp[0]), double(lamp[1]), double(lamp[2]), c.r, c.g, c.b);
    }
  }
  {
    // the characters' floor (ours): in a dark set Mario, the partner and the NPCs would go near black; below the
    // floor the light is raised toward it, its hue kept, at most x2, so they stay readable and a dark room still
    // reads dark. $TTYD_REMAKE_CHARFLOOR=<luma 0..255> (default 112; 0: off)
    static const float floorLuma = [] {
      const char* e = envGet("TTYD_REMAKE_CHARFLOOR");
      return std::clamp(e != nullptr && e[0] != '\0' ? std::strtof(e, nullptr) : 112.0f, 0.0f, 255.0f);
    }();
    const float luma = 0.3f * c.r + 0.59f * c.g + 0.11f * c.b;
    if (floorLuma > 0.0f && luma < floorLuma) {
      const float s = luma > 1.0f ? std::min(floorLuma / luma, 2.0f) : 2.0f;
      const float base = floorLuma * 0.35f; // (a black light still gets a dim grey, not x2 of nothing)
      auto up = [&](u8 v) { return u8(std::clamp(std::max(float(v) * s, base), 0.0f, 255.0f)); };
      c = GXColor{up(c.r), up(c.g), up(c.b), c.a};
    }
  }
  if (ext != nullptr) {
    // the light past 1 (the caller's TEV doubles): where a channel reaches 1 its light goes on, shown without the
    // shoulder (the exposure, then the display gamma), up to 2; below 1 the light is as above.
    // $TTYD_REMAKE_CHARHDR=0: capped at 1
    const float ex = std::exp2(std::clamp(lk.ok ? lk.stops : 0.0f, -4.0f, 4.0f));
    const u8 ch[3] = {c.r, c.g, c.b};
    for (int k = 0; k < 3; k++) {
      const float s = float(ch[k]) / 255.0f;
      const float past = std::pow(std::max(0.0f, ex * (a[k] + sun[k])), 1.0f / 2.2f);
      ext[k] = s < 0.999f ? s : std::clamp(past, 1.0f, 2.0f);
    }
  }
  return true;
}

// the sun's share of the room's light at full face, in eighths (8: all sun): the room's mean probe light (the set's
// no-probe light without probes) against the set's sun, through the channel light, as a lit shape's bake splits it.
// For what lies on many surfaces at once (a baked-shadow decal), which has no light of its own to split
int roomSunEighths() {
  if (sLightEnv) {
    const Light& l = light();
    return l.amb + l.diff > 0 ? int(8.0f * l.diff / float(l.amb + l.diff) + 0.5f) : 8;
  }
  float a[3];
  for (int k = 0; k < 3; k++) {
    a[k] = sToRemakeOk && !sGi.rgb.empty() ? sGi.mean[k] * rset::probeGain(sLook) + light().sky[k] : light().noProbe[k];
  }
  GXColor amb, diff;
  rset::channel(a, light().sunHdr, amb, diff);
  auto luma = [](GXColor c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; };
  const float la = luma(amb), ls = luma(diff);
  return la + ls > 0.0f ? int(8.0f * ls / (la + ls) + 0.5f) : 8;
}

// lighting #11 (BAKESUN): which way the room's baked sun shadows fall, for the sun pair (pitch, yaw) in the remake
// room's axes: over the probes inside geometry (black), the shadowLight a few probe steps towards the sun minus as
// far away from it, both in the open. Positive: the shadows lie on the far side, so the pair points at the sun the
// bake used. 0 without a shadowLight
float bakeSunScore(float pitchDeg, float yawDeg) {
  if (sGi.sunVis.empty() || sGi.rgb.empty()) {
    return 0.0f;
  }
  const float p = pitchDeg * 3.14159265f / 180.0f, y = yawDeg * 3.14159265f / 180.0f;
  const float d[3] = {std::cos(p) * std::sin(y), std::sin(p), std::cos(p) * std::cos(y)};
  const float sm = std::min({sGi.step[0], sGi.step[1], sGi.step[2]});
  const float c[3] = {d[0] * sm / sGi.step[0], d[1] * sm / sGi.step[1], d[2] * sm / sGi.step[2]}; // (cells a step)
  const int nx = sGi.nx, ny = sGi.ny, nz = sGi.nz;
  auto at = [&](int x, int yy, int z) { return (size_t(yy) * size_t(nz) + size_t(z)) * size_t(nx) + size_t(x); };
  auto open = [&](int x, int yy, int z, size_t& i) {
    if (x < 0 || yy < 0 || z < 0 || x >= nx || yy >= ny || z >= nz) {
      return false;
    }
    i = at(x, yy, z);
    return sGi.rgb[i * 3] + sGi.rgb[i * 3 + 1] + sGi.rgb[i * 3 + 2] > 1e-4f;
  };
  const size_t n = size_t(nx) * size_t(ny) * size_t(nz);
  const size_t stride = std::max<size_t>(1, n / 1000000); // (a million probes looked at, at most)
  double sum = 0.0;
  long cnt = 0;
  for (size_t i = 0; i < n; i += stride) {
    const float* v = &sGi.rgb[i * 3];
    if (v[0] + v[1] + v[2] > 1e-4f) {
      continue; // (in the open)
    }
    const int x = int(i % size_t(nx)), z = int((i / size_t(nx)) % size_t(nz)), yy = int(i / (size_t(nx) * size_t(nz)));
    for (const float k : {1.5f, 2.5f, 3.5f}) {
      size_t a = 0, b = 0;
      if (open(int(std::lround(x + k * c[0])), int(std::lround(yy + k * c[1])), int(std::lround(z + k * c[2])), a) &&
          open(int(std::lround(x - k * c[0])), int(std::lround(yy - k * c[1])), int(std::lround(z - k * c[2])), b)) {
        sum += double(sGi.sunVis[a]) - double(sGi.sunVis[b]);
        cnt++;
      }
    }
  }
  return cnt > 0 ? float(sum / double(cnt)) : 0.0f;
}

// after a field room's lookLoad (its probes loaded): the sun turned to the side its baked shadows say (BAKESUN)
void roomLightFit(float rotYDeg) {
  const rset::Set& k = sLook;
  if (sLightEnv || !k.ok) {
    return;
  }
  // lighting #11 (BAKESUN): a set's sun pair and the room's bake disagree about the sun's side in many rooms. Over
  // the 238 probe rooms with a shadowLight (scratch light11/sunall.py), the pair as read wins in 86 and turned round
  // (yaw + 180) in 104: neither reading holds for every set. gra_01 is one of the turned: its pair
  // (45/0) lights the camera's side, while its shadows (as is +0.01, turned +0.16) and the gallery render (
  // the sun behind the shack, the fronts in shade) both put the sun on the far side. Others: rsh_04's evening
  // (-0.09 / +0.11), jin_00, eki_04, mri_01, mri_04, aji_13, muj_11, tik_03/04, tou_02. The baked light (the shapes'
  // bakes, the shadow decals) was made with the bake's sun, so the live sun is turned to match it when the turned
  // pair's score beats the pair's by 0.05. $TTYD_REMAKE_BAKESUN=0: the pair as read. $TTYD_REMAKE_SUNFLIP (either
  // value) decides on its own
  static const bool bakeSun = [] {
    const char* e = envGet("TTYD_REMAKE_BAKESUN");
    return (e == nullptr || e[0] != '0') && envGet("TTYD_REMAKE_SUNFLIP") == nullptr;
  }();
  if (bakeSun && k.sunSet && !sGi.sunVis.empty()) {
    const float s0 = bakeSunScore(k.sunUp, k.sunTurn), s1 = bakeSunScore(k.sunUp, k.sunTurn + 180.0f);
    const bool turn = s1 > s0 + 0.05f && s1 > 0.05f;
    sSunTurned = turn;
    if (turn) {
      const float p = k.sunUp * 3.14159265f / 180.0f, y = (k.sunTurn + 180.0f + rotYDeg) * 3.14159265f / 180.0f;
      sLight.dir[0] = std::cos(p) * std::sin(y);
      sLight.dir[1] = std::sin(p);
      sLight.dir[2] = std::cos(p) * std::cos(y);
      lightNormalize(sLight);
    }
    RLOG("bakesun %s: pair %.0f/%.0f scores %.3f, turned %.3f: %s", k.name.c_str(), k.sunUp, k.sunTurn, s0, s1,
         turn ? "turned" : "as read");
  }
  // lighting #11 (SKYVIS): the sky term (AmbientColor x the IBL cube, added on top of the probes) times how open
  // the room is (its shadowLight's mean over the probes in the open). Every room reads the sky at full strength,
  // which holds outdoors (r60_light7's gallery checks, mri_00, bom_01 and muj_11, have shares of 0.86, 0.79 and 0.80,
  // so they move little) but floods enclosed rooms whose probes are dim. rsh_04's evening adds (0.45, 0.09, 0), twice its
  // probes' (0.21, 0.05, 0.03), and draws clipped red walls where the gallery shows brown wood (share 0.32).
  // mri_04 adds (0.90, 1.28, 1.34) to green-blue probes and draws a lime floor (share 0.19). mri_17 adds
  // (0.48, 0.74, 0.82), 3 to 5 times its probes, and draws a yellow floor (0.64). mri_13's floor is yellow where
  // the render shows it dark (0.38). $TTYD_REMAKE_SKYVIS=0: the whole sky (the old way)
  static const bool skyVis = [] {
    const char* e = envGet("TTYD_REMAKE_SKYVIS");
    return e == nullptr || e[0] != '0';
  }();
  sLight.skyScale = 1.0f;
  // (a stage set lit through the theatre's probes: their openness is the closed hall's (0.09), not the set's, and the
  // set's sky (bti_0N_bom_stg0: 1.0) went to a tenth: grey snow and dark rocks where the GameCube's read white)
  if (skyVis && sGi.visMean >= 0.0f && !sStageGiBorrowed) {
    sLight.skyScale = std::clamp(sGi.visMean, 0.0f, 1.0f);
    for (float& v : sLight.sky) {
      v *= sLight.skyScale;
    }
    RLOG("skyvis %s: sky x %.2f (%.3f %.3f %.3f)", k.name.c_str(), sLight.skyScale, sLight.sky[0], sLight.sky[1],
         sLight.sky[2]);
  }
}

constexpr int kDescNrm = 1, kDescClr = 2, kDescUv1 = 4; // (kDescUv1: the second UVs, for the baked map)
constexpr int kDescUv3 = 8; // (the fourth UVs, for the paper pattern: GX_VA_TEX2)
constexpr int kDescUv2 = 16; // (the third UVs, for the paper edge: GX_VA_TEX3)
// (the per-vertex ambient light in GX_VA_CLR0, Shape::giClr: the channel's ambient from the vertex; never with kDescClr)
constexpr int kDescGi = 32;
constexpr int kDescAnyClr = kDescClr | kDescGi;

// the vertex layout for a shape: positions, [normals], [colours], uvs, all indexed (16-bit) into its own arrays
void setDesc(int desc) {
  GXClearVtxDesc();
  GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
  if (desc & kDescNrm) {
    GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
  }
  if (desc & kDescAnyClr) {
    GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
  }
  GXSetVtxDesc(GX_VA_TEX0, GX_INDEX16);
  if (desc & kDescUv1) {
    GXSetVtxDesc(GX_VA_TEX1, GX_INDEX16);
  }
  if (desc & kDescUv3) {
    GXSetVtxDesc(GX_VA_TEX2, GX_INDEX16);
  }
  if (desc & kDescUv2) {
    GXSetVtxDesc(GX_VA_TEX3, GX_INDEX16);
  }
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_TEX2, GX_TEX_ST, GX_F32, 0);
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_TEX3, GX_TEX_ST, GX_F32, 0);
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
  GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
}

// the shape's display list for this layout, made once (the next draws replay it)
void buildDl(const Shape& s, int desc, std::vector<uint8_t>& buf, size_t& off, uint32_t& size) {
  const size_t per = 2 * (2 + ((desc & kDescNrm) ? 1 : 0) + ((desc & kDescAnyClr) ? 1 : 0) + ((desc & kDescUv1) ? 1 : 0) +
                      ((desc & kDescUv3) ? 1 : 0) + ((desc & kDescUv2) ? 1 : 0));
  constexpr size_t kChunk = 65532 /* (a multiple of 3 below 0xFFFF, which is GX_AUTO) */;
  const size_t n = s.idx.size(), begins = n / kChunk + 1;
  const size_t cap = (n * per + begins * 3 + 64 + 31) & ~size_t(31);
  buf.assign(cap + 32, 0);
  off = (32 - (reinterpret_cast<uintptr_t>(buf.data()) & 31)) & 31;
  setDesc(desc);
  GXBeginDisplayList(buf.data() + off, uint32_t(cap));
  for (size_t at = 0; at < n; at += kChunk) {
    const size_t cnt = std::min(kChunk, n - at);
    GXBegin(GX_TRIANGLES, GX_VTXFMT7, u16(cnt));
    for (size_t k = at; k < at + cnt; k++) {
      const u16 i = u16(s.idx[k]);
      GXPosition1x16(i);
      if (desc & kDescNrm) {
        GXNormal1x16(i);
      }
      if (desc & kDescAnyClr) {
        GXColor1x16(i);
      }
      GXTexCoord1x16(i);
      if (desc & kDescUv1) {
        GXTexCoord1x16(i);
      }
      if (desc & kDescUv3) {
        GXTexCoord1x16(i);
      }
      if (desc & kDescUv2) {
        GXTexCoord1x16(i);
      }
    }
    GXEnd();
  }
  size = GXEndDisplayList();
}

void shapeDl(Shape& s, int desc) {
  if (s.dlDesc == desc && s.dlSize != 0) {
    return;
  }
  buildDl(s, desc, s.dlBuf, s.dlOff, s.dlSize);
  s.dlDesc = desc;
}

// whether a shape's bounds (its bone's space, on mv) are outside the current projection's view
bool culled(const Shape& s, const Mtx mv, const float proj[7]) {
  int out[6] = {};
  for (int c = 0; c < 8; c++) {
    Vec a = {(c & 1) ? s.hi[0] : s.lo[0], (c & 2) ? s.hi[1] : s.lo[1], (c & 4) ? s.hi[2] : s.lo[2]}, b;
    PSMTXMultVec(mv, &a, &b);
    float x, y, w;
    if (proj[0] == 0.0f) { // perspective: w = -z
      x = proj[1] * b.x + proj[2] * b.z;
      y = proj[3] * b.y + proj[4] * b.z;
      w = -b.z;
    } else {
      x = proj[1] * b.x + proj[2];
      y = proj[3] * b.y + proj[4];
      w = 1.0f;
    }
    out[0] += x > w;
    out[1] += x < -w;
    out[2] += y > w;
    out[3] += y < -w;
    out[4] += w <= 0.0f;
  }
  for (int k = 0; k < 5; k++) {
    if (out[k] == 8) {
      return true;
    }
  }
  return false;
}

GXLightObj sSunObj; // the sun as gxCommon last loaded it (GX_LIGHT0)
// the ambient and the sun colours the shape being drawn is lit with (the baked map splits its light between them)
GXColor sLitAmb{0xB4, 0xB4, 0xB4, 0xFF}, sLitSun{0x5A, 0x5A, 0x5A, 0xFF};

void gxCommon(const DrawOpts& o, Mtx view) {
  GXSetNumChans(1);
  GXSetChanMatColor(GX_COLOR0A0, o.tint);
  GXSetChanAmbColor(GX_COLOR0A0, GXColor{0xFF, 0xFF, 0xFF, 0xFF});
  if (o.lit) {
    const Light& l = light();
    GXLightObj lo;
    GXInitLightColor(&lo, l.diffC);
    sLitSun = l.diffC;
    // a light far off along the direction, in view space
    Vec d = {l.dir[0], l.dir[1], l.dir[2]}, dv;
    PSMTXMultVecSR(view, &d, &dv);
    GXInitLightPos(&lo, dv.x * 1.0e6f, dv.y * 1.0e6f, dv.z * 1.0e6f);
    GXInitLightAttn(&lo, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
    GXLoadLightObjImm(&lo, GX_LIGHT0);
    sSunObj = lo; // (the HDR path recolours it per shape)
    rlamp::toGx(view); // the room's chosen lamps in GX_LIGHT1.. (room_lamps.cpp)
  }
  GXSetNumTexGens(1);
  GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetNumIndStages(0);
  const bool post = o.post.r != 0xFF || o.post.g != 0xFF || o.post.b != 0xFF || o.post.a != 0xFF;
  GXSetNumTevStages(post ? 2 : 1);
  GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
  GXSetTevOp(GX_TEVSTAGE0, GX_MODULATE);
  GXSetTevDirect(GX_TEVSTAGE0);
  GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
  if (post) {
    // a second stage: the result times a constant (the room's scripted darkness or tint)
    GXSetTevKColor(GX_KCOLOR0, o.post);
    GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
    GXSetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K0);
    GXSetTevKAlphaSel(GX_TEVSTAGE1, GX_TEV_KASEL_K0_A);
    GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
    GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_APREV, GX_CA_KONST, GX_CA_ZERO);
    GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevDirect(GX_TEVSTAGE1);
    GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
  }
  GXSetZCompLoc(GX_FALSE);
  GXSetCurrentMtx(GX_PNMTX0);
}

// the channel for a shape: lit or not, its vertex colours or the tint
// (gi: the ambient from the vertices' colour, the per-vertex probe light Shape::giClr; lit only, never with clr)
void gxChannel(const DrawOpts& o, bool lit, bool clr, bool gi = false) {
  const GXColorSrc mat = clr ? GX_SRC_VTX : GX_SRC_REG;
  if (lit) {
    const Light& l = light();
    GXSetChanAmbColor(GX_COLOR0A0, l.ambC);
    sLitAmb = l.ambC;
    const uint32_t lamps = rlamp::mask(); // (spot attenuation: the sun's is 1 by its own a0 and k0)
    // (held: spot attenuation whenever the room has lamps, even with none in this frame's set: the channel's attenuation
    // is part of the pipeline, and one built mid-room is skipped while it builds when draws don't wait)
    const bool spot = rlamp::held() ? rlamp::any() || lamps != 0 : lamps != 0;
    GXSetChanCtrl(GX_COLOR0, GX_TRUE, gi && !clr ? GX_SRC_VTX : GX_SRC_REG, mat, GXLightID(GX_LIGHT0 | lamps),
                  GX_DF_CLAMP, spot ? GX_AF_SPOT : GX_AF_NONE);
  } else if (rset::headroom() > 1.0f && !o.paper) {
    // (the light's headroom: an unlit shape at 1/h as the lit ones are (lighting on with no lights: the ambient's
    // 1/h x the material); the pass gives it back. Not a paper form: the pass leaves paper pixels as drawn (their
    // light is the characters' own, charColorAt), and Mario and the partner drew at 1/h, 2/3 as bright, in every room)
    const u8 v = u8(255.0f / rset::headroom() + 0.5f);
    GXSetChanAmbColor(GX_COLOR0A0, GXColor{v, v, v, 0xFF});
    GXSetChanCtrl(GX_COLOR0, GX_TRUE, GX_SRC_REG, mat, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
  } else {
    GXSetChanAmbColor(GX_COLOR0A0, GXColor{0xFF, 0xFF, 0xFF, 0xFF});
    GXSetChanCtrl(GX_COLOR0, GX_FALSE, GX_SRC_REG, mat, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
  }
  GXSetChanCtrl(GX_ALPHA0, GX_FALSE, GX_SRC_REG, mat, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
}

// how a material blends: paper (soft edges blended over), opaque (alpha-tested at half: leaves, grass cut
// out), trans (blended, not writing depth), transadd (added)
void gxBlend(const DrawOpts& o, const Material& mt) {
  if (o.paper && o.capture) {
    // a paper form's capture: cut where the GameCube's capture cuts (alpha 0x80, port/paper_box.h), so the copied
    // texture's edge is as hard as the GameCube's; layered parts still blend
    GXSetAlphaCompare(GX_GEQUAL, 0x80, GX_AOP_AND, GX_ALWAYS, 0);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
  } else if (o.paper) {
    GXSetAlphaCompare(GX_GREATER, 8, GX_AOP_AND, GX_ALWAYS, 0);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
  } else if (mt.blend == kOpaque) {
    // alpha-tested only when its shader says so (its alpha test option, at its reference): an opaque material's alpha
    // is something else (las_10's star tiles hold the stars there: cut out, they drew black).
    // $TTYD_REMAKE_ALPHA_REF=<0..255> tests every opaque one at that (the old way, 128)
    static const char* const refEnv = envGet("TTYD_REMAKE_ALPHA_REF");
    if (refEnv != nullptr && refEnv[0] != '\0') {
      GXSetAlphaCompare(GX_GEQUAL, u8(std::atoi(refEnv)), GX_AOP_AND, GX_ALWAYS, 0);
    } else if (mt.cls.alphaTest || mt.cls.program.rfind("chara", 0) == 0 || mt.cls.program == "/") {
      GXSetAlphaCompare(GX_GEQUAL, mt.cls.alphaTest ? mt.cls.alphaRef : u8(128), GX_AOP_AND, GX_ALWAYS, 0);
    } else {
      GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    }
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
  } else if (mt.blend == kMul) {
    // a decal that darkens: the surface times its colour
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_DSTCLR, GX_BL_ZERO, GX_LO_CLEAR);
  } else {
    // (a blended forward/base with the alpha test cuts too: the shader discards where texture alpha x opacity <=
    // the reference, blended or not. The string lights' bulbs: a 24x8 strip, lit third at alpha 0.8, the rest 0.19, the
    // texsrt chase stepping it: the unlit ones are cut, not drawn faint)
    const bool fwdCut = mt.cls.alphaTest && mt.cls.program.rfind("forward/", 0) == 0;
    GXSetAlphaCompare(GX_GREATER, fwdCut ? std::max(mt.cls.alphaRef, u8(2)) : u8(2), GX_AOP_AND, GX_ALWAYS, 0);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
    // (a light decal adds light the surface's own colour reflects, as the remake's lighting buffer does: dst x (1 +
    // its colour); $TTYD_REMAKE_DECALADD=plain adds the colour itself)
    static const bool addPlain = [] {
      const char* e = envGet("TTYD_REMAKE_DECALADD");
      return e != nullptr && std::strcmp(e, "plain") == 0;
    }();
    if (mt.cls.kind == rmc::Kind::DecalAdd && !addPlain) {
      GXSetBlendMode(GX_BM_BLEND, GX_BL_DSTCLR, GX_BL_ONE, GX_LO_CLEAR);
    } else {
      GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, mt.blend == kAdd ? GX_BL_ONE : GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    }
  }
  static const bool noCull = envOn("TTYD_REMAKE_NOCULL");
  // the remake's front faces wind counter-clockwise, GX's clockwise: its "back" is GX's front
  GXSetCullMode(!o.paper && mt.cullBack && !noCull ? GX_CULL_FRONT : GX_CULL_NONE);
}

extern std::string sRoomName; // (the remake room's name: its material sets; defined with the rooms)
extern std::string sMatState; // (the state the room's game state asks for, before a missing light set falls back)

// a material left out for the light state: one made for another state; a plain one whose named variant is the
// current state's (the variant draws instead); a background's sky or mountains at night. The state is the one the
// game asks for (rsh_04_b's "evening" though rsh has no evening light set); with none, noon.
// $TTYD_REMAKE_ALLSTATES=1 draws them all (the old way).
bool stateHidden(const Material& mt) {
  static const bool all = envOn("TTYD_REMAKE_ALLSTATES");
  if (all || (mt.state < 0 && mt.variants == 0 && !mt.nightOff)) {
    return false;
  }
  int cur = 0;
  for (int i = 0; i < 4; i++) {
    if (sMatState == kMatStates[i]) {
      cur = i;
    }
  }
  if (mt.state >= 0) {
    return mt.state != cur;
  }
  return (mt.variants & (1u << cur)) != 0 || (mt.nightOff && cur == kMatStateNight);
}

// the placed record's variant being drawn (its name past the model's: "_nosheet_green" of a green pipe),
// lower case, or empty: disposDraw sets it around each placement
std::string sDrawVariant;
// the placed record's own name, set around each placement like the variant, and the room's
// per-placement baked maps (graphics/textures/dispos/<room>.bntx: "<room>_<record>_<material>_MM", 6263 across 230
// rooms): a placed object whose material reads a baked map (its own _m0 the stand-in, as aji_01's doors and consoles,
// or its own) takes the one baked where it stands. $TTYD_REMAKE_NODISPOSBAKE=1: its own map or none (the old way)
std::string sDrawRecord;
std::unique_ptr<Model> sDisposBake;
extern std::vector<rlamp::Host> sHosts;
// Each placed map was baked with the record posed as the remake shows it: the pieces its state hides there have no
// texels, black (occlusion 0, sun 0). The port shows some of those pieces: gor_04's Excess Express is the remake's
// the train's engine record and its back record (the same model at the same place, the cream end car: its body, its
// starred roof, its gold trim, the far wheels) together, drawn by the port as the engine alone, so the cream car
// took the engine's map and drew near black; pik_00's train runs in C1 there, hiding its far wheels the
// port's parked train shows. A shape whose footprint (its _u1 vertices, on the map at 256 wide or less) is unbaked
// (fewer than 1 in 10 over 8 in red or green; a baked shape, even in deep shade, 44% or more) takes the map of a
// record at the same place whose footprint is baked (the twin's), else none (its own _m0 or none, as before the
// placed maps). Each drop is logged once ("placed map: ..."). $TTYD_REMAKE_DISPOSHOLE=0: the record's map always.
std::map<std::pair<std::string, const Shape*>, float> sDisposCover; // (map name, shape) -> share baked; -1: no map
float disposCover(const Model& m, const std::string& want, const Shape& s) {
  if (const auto it = sDisposCover.find({want, &s}); it != sDisposCover.end()) {
    return it->second;
  }
  const rtex::Bntx* b = nullptr;
  const rtex::Texture* bt = nullptr;
  std::string name;
  hd::Image img;
  std::string err;
  bool ok = sDisposBake != nullptr && findTex(*sDisposBake, want, b, bt, name);
  if (ok) {
    int level = 0;
    while (level + 1 < int(bt->mips) && std::max(bt->w, bt->h) >> level > 256) {
      level++;
    }
    ok = rtex::decodeTextureLevel(*b, *bt, level, img, err) && img.w > 0 && img.h > 0;
  }
  // (every shape of the model on that material at once: the picture is decoded once and dropped)
  for (const Shape& o : m.shapes) {
    if (o.mat != s.mat) {
      continue;
    }
    float share = -1.0f;
    if (ok && o.uv1.size() >= 2) {
      int baked = 0, n = 0;
      for (size_t v = 0; v + 1 < o.uv1.size(); v += 2, n++) {
        const int x = std::clamp(int(o.uv1[v] * float(img.w)), 0, img.w - 1);
        const int y = std::clamp(int(o.uv1[v + 1] * float(img.h)), 0, img.h - 1);
        const uint8_t* p = img.at(x, y);
        baked += (p[0] > 8 || p[1] > 8) ? 1 : 0;
      }
      share = float(baked) / float(std::max(n, 1));
    }
    sDisposCover[{want, &o}] = share;
  }
  return sDisposCover[{want, &s}];
}
// the placed map for this shape of the record being drawn (nullptr: none)
Tex* disposBakeFor(Model& m, const Material& mt, const Shape& s) {
  const std::string want = sRoomName + "_" + sDrawRecord + "_" + mt.name + "_MM";
  Tex* own = texture(*sDisposBake, want);
  static const bool holeOff = envOff("TTYD_REMAKE_DISPOSHOLE");
  if (own == nullptr || holeOff) {
    return own;
  }
  constexpr float kBaked = 0.1f;
  if (disposCover(m, want, s) >= kBaked) {
    return own;
  }
  static std::set<std::string> told;
  const float* at = nullptr;
  for (const rlamp::Host& h : sHosts) {
    if (h.record == sDrawRecord) {
      at = h.pos;
    }
  }
  for (const rlamp::Host& h : sHosts) {
    if (at == nullptr || h.record == sDrawRecord || std::fabs(h.pos[0] - at[0]) > 0.05f ||
        std::fabs(h.pos[1] - at[1]) > 0.05f || std::fabs(h.pos[2] - at[2]) > 0.05f) {
      continue;
    }
    const std::string twin = sRoomName + "_" + h.record + "_" + mt.name + "_MM";
    if (disposCover(m, twin, s) >= kBaked) {
      if (told.insert(want + "/" + s.name).second) {
        RLOG("placed map: %s %s %s unbaked in its record's map, %s's taken", sRoomName.c_str(), sDrawRecord.c_str(),
             s.name.c_str(), h.record.c_str());
      }
      return texture(*sDisposBake, twin);
    }
  }
  if (told.insert(want + "/" + s.name).second) {
    RLOG("placed map: %s %s %s unbaked in its record's map, none taken", sRoomName.c_str(), sDrawRecord.c_str(),
         s.name.c_str());
  }
  return nullptr;
}
bool variantHas(const std::string& word) { // (word in lower case, as one "_"-separated part)
  const std::string v = sDrawVariant + "_";
  return v.find("_" + word + "_") != std::string::npos;
}
// a placed variant without its sheet ("Nosheet": hei_00's, aji_13's and dou_11's pipes): the sheet is the model's
// base plate material (the yellow hexagon under hei_00's pipe), left out
bool variantHidden(const Material& mt) {
  return !sDrawVariant.empty() && variantHas("nosheet") && mt.name.size() > 7 &&
         mt.name.compare(mt.name.size() - 4, 4, "Base") == 0;
}

const std::string& shapeTexName(const Model& m, const Pose& p, const Shape& s) {
  static const std::string none;
  const Material& mt = m.mats[size_t(s.mat)];
  if (size_t(s.mat) < p.texName.size() && !p.texName[size_t(s.mat)].empty()) {
    return p.texName[size_t(s.mat)];
  }
  const int ov = p.texOverride.empty() ? -1 : p.texOverride[size_t(s.mat)];
  const Anim* from = size_t(s.mat) < p.texFrom.size() ? p.texFrom[size_t(s.mat)] : p.anim;
  if (ov >= 0 && from != nullptr && size_t(ov) < from->patTex.size()) {
    return from->patTex[size_t(ov)];
  }
  if (mt.tex.empty()) {
    return none;
  }
  const std::string& t = mt.tex[size_t(mt.texA0)];
  if (!m.pattern.empty() && t.rfind("Main_Albedo_", 0) == 0 && !(!sDrawVariant.empty() && variantHas("own"))) {
    // ("_own": a map object row whose colour is the material's own albedo, not on the list: remake_3d_objs.inc)
    // a colour-variant object (pipes, blocks): the colour its placed record names ("Green" of
    // a green pipe's, "tikNum3", "usuBrown"), else the variant named for the room's area ("usuGreen" in
    // usu), else the list's first (green pipes in Petal Meadows)
    for (const std::string& v : m.pattern) {
      std::string c = v.size() > 12 ? v.substr(12) : std::string();
      for (char& ch : c) {
        ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
      }
      if (!c.empty() && !sDrawVariant.empty() && variantHas(c)) {
        return v;
      }
    }
    const std::string area = sRoomName.substr(0, sRoomName.find('_'));
    for (const std::string& v : m.pattern) {
      if (!area.empty() && v.find(area) != std::string::npos) {
        return v;
      }
    }
    return m.pattern[0];
  }
  return t;
}

// the see-through regions a shape crosses (world = its model space to GameCube world): at most two, the nearest
// Mario first (else the largest overlap)
int regionHits(const Shape& s, const float (*w)[4], const RegionBox* out[2]) {
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  for (int c = 0; c < 8; c++) {
    Vec a = {(c & 1) ? s.hi[0] : s.lo[0], (c & 2) ? s.hi[1] : s.lo[1], (c & 4) ? s.hi[2] : s.lo[2]}, b;
    PSMTXMultVec(w, &a, &b);
    const float v[3] = {b.x, b.y, b.z};
    for (int k = 0; k < 3; k++) {
      lo[k] = std::min(lo[k], v[k]);
      hi[k] = std::max(hi[k], v[k]);
    }
  }
  int n = 0;
  float score[2] = {0, 0};
  for (const RegionBox& r : sRegionNow) {
    float vol = 1.0f;
    for (int k = 0; k < 3 && vol > 0.0f; k++) {
      vol *= std::min(hi[k], r.hi[k]) - std::max(lo[k], r.lo[k]);
    }
    if (vol <= 0.0f) {
      continue;
    }
    float sc = vol;
    if (sMarioOk) {
      float d2 = 0;
      for (int k = 0; k < 3; k++) {
        const float c = (r.lo[k] + r.hi[k]) * 0.5f - sMarioAt[k];
        d2 += c * c;
      }
      sc = 1.0f / (1.0f + d2);
    }
    if (n < 2) {
      out[n] = &r;
      score[n++] = sc;
    } else if (sc > std::min(score[0], score[1])) {
      const int k = score[0] < score[1] ? 0 : 1;
      out[k] = &r;
      score[k] = sc;
    }
  }
  if (n == 2 && score[1] > score[0]) {
    std::swap(out[0], out[1]);
  }
  return n;
}

// the paper edge's mask: the edge texture as the remake's default.bntx holds it (8x8, one channel: the left half 0, the
// right half 1), bilinear, clamped; the edge vertices' _u2 sit at u ~0.77, the faces' at ~0.2
GXTexObj* edgeMask() {
  static std::vector<uint8_t> gx;
  static GXTexObj obj;
  if (gx.empty()) {
    hd::Image im;
    im.resize(8, 8);
    for (int y = 0; y < 8; y++) {
      for (int x = 0; x < 8; x++) {
        uint8_t* px = im.at(x, y);
        px[0] = px[1] = px[2] = px[3] = x >= 4 ? 0xFF : 0;
      }
    }
    tileRgba8(im, 8, 8, gx);
    GXInitTexObj(&obj, gx.data(), 8, 8, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&obj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
  }
  return &obj;
}

// the mask the regions are read through, in its alpha: 1 inside, 0 on its border texels, bilinear and clamped (a soft
// edge one fourteenth of the box deep). Its colour is the lamp pools' falloff (poolStages): exp(-ln 10 r^2), r in
// lamp ends, the texture +-1.5 ends across, 0 on the border texels (both share TEXMAP7: every other map is taken)
GXTexObj* regionMask() {
  static std::vector<uint8_t> gx;
  static GXTexObj obj;
  if (gx.empty()) {
    hd::Image im;
    im.resize(16, 16);
    for (int y = 0; y < 16; y++) {
      for (int x = 0; x < 16; x++) {
        const bool in = x > 0 && x < 15 && y > 0 && y < 15;
        const float dx = ((float(x) + 0.5f) / 16.0f - 0.5f) * 3.0f, dy = ((float(y) + 0.5f) / 16.0f - 0.5f) * 3.0f;
        const float g = in ? std::exp(-2.302585f * (dx * dx + dy * dy)) : 0.0f;
        uint8_t* px = im.at(x, y);
        px[0] = px[1] = px[2] = uint8_t(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
        px[3] = in ? 0xFF : 0;
      }
    }
    tileRgba8(im, 16, 16, gx);
    GXInitTexObj(&obj, gx.data(), 16, 16, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&obj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
  }
  return &obj;
}

// the region stages after the shape's own (stages st on, texture coordinates gens on): each region's weight w (its
// box through the mask: x and y, then z) and the alpha 1 - w x (1 - its alpha); pass 0 cuts the whole region
// (alpha 1 - w), pass 1 draws it. The first region's alpha replaces an opaque material's (its alpha means something
// else) or multiplies an alpha-tested one's. Returns how many regions it laid (0: the stages don't fit).
int regionStages(const RegionBox* const* hits, int n, const float (*w)[4], int st, int gens, int pass, bool keepA) {
  n = std::min(n, std::min((16 - st) / 4, (8 - gens) / 2));
  if (n <= 0) {
    return 0;
  }
  static const GXTevKAlphaSel kFrac[9] = {GX_TEV_KASEL_1_8, GX_TEV_KASEL_1_8, GX_TEV_KASEL_1_4, GX_TEV_KASEL_3_8,
                                          GX_TEV_KASEL_1_2, GX_TEV_KASEL_5_8, GX_TEV_KASEL_3_4, GX_TEV_KASEL_7_8,
                                          GX_TEV_KASEL_1};
  GXLoadTexObj(regionMask(), GX_TEXMAP7); // (TEXMAP6 is the paper pattern's: on 6 the mask took its place)
  auto stage = [](int s, int tc, GXTevAlphaArg a, GXTevAlphaArg b, GXTevAlphaArg c, GXTevAlphaArg d,
                  GXTevKAlphaSel k, GXTevRegID out) {
    const GXTevStageID id = GXTevStageID(s);
    GXSetTevDirect(id);
    GXSetTevSwapMode(id, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetTevOrder(id, tc >= 0 ? GXTexCoordID(tc) : GX_TEXCOORD_NULL, tc >= 0 ? GX_TEXMAP7 : GX_TEXMAP_NULL,
                  GX_COLOR_NULL);
    GXSetTevColorIn(id, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);
    GXSetTevColorOp(id, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevAlphaIn(id, a, b, c, d);
    GXSetTevKAlphaSel(id, k);
    GXSetTevAlphaOp(id, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, out);
  };
  static const u32 kMtx[4] = {GX_TEXMTX6, GX_TEXMTX7, GX_TEXMTX8, GX_TEXMTX9};
  for (int i = 0; i < n; i++) {
    const RegionBox& r = *hits[i];
    // the box to 1/16..15/16 of the mask (its edge halfway down the soft border): s, t = x, y; then s = z, t = 1/2
    float k[3], a[3];
    for (int c = 0; c < 3; c++) {
      k[c] = (14.0f / 16.0f) / std::max(1e-3f, r.hi[c] - r.lo[c]);
      a[c] = 1.0f / 16.0f - r.lo[c] * k[c];
    }
    Mtx xy = {}, z = {};
    for (int c = 0; c < 4; c++) {
      xy[0][c] = w[0][c] * k[0];
      xy[1][c] = w[1][c] * k[1];
      z[0][c] = w[2][c] * k[2];
    }
    xy[0][3] += a[0];
    xy[1][3] += a[1];
    z[0][3] += a[2];
    z[1][3] = 0.5f;
    const int g = gens + 2 * i;
    GXLoadTexMtxImm(xy, kMtx[2 * i], GX_MTX2x4);
    GXLoadTexMtxImm(z, kMtx[2 * i + 1], GX_MTX2x4);
    GXSetTexCoordGen(GXTexCoordID(g), GX_TG_MTX2x4, GX_TG_POS, kMtx[2 * i]);
    GXSetTexCoordGen(GXTexCoordID(g + 1), GX_TG_MTX2x4, GX_TG_POS, kMtx[2 * i + 1]);
    const float beta = pass == 0 ? 1.0f : 1.0f - r.alpha;
    // REG2.a = the mask at x, y; then x its z; then x (1 - its alpha) in eighths
    stage(st++, g, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA, GX_TEV_KASEL_1, GX_TEVREG2);
    stage(st++, g + 1, GX_CA_ZERO, GX_CA_A2, GX_CA_TEXA, GX_CA_ZERO, GX_TEV_KASEL_1, GX_TEVREG2);
    stage(st++, -1, GX_CA_ZERO, GX_CA_A2, GX_CA_KONST, GX_CA_ZERO,
          kFrac[std::clamp(int(beta * 8.0f + 0.5f), 1, 8)], GX_TEVREG2);
    // PREV.a = 1 - REG2.a (the first, over an opaque material) or PREV.a x (1 - REG2.a)
    if (i == 0 && !keepA) {
      stage(st++, -1, GX_CA_KONST, GX_CA_ZERO, GX_CA_A2, GX_CA_ZERO, GX_TEV_KASEL_1, GX_TEVPREV);
    } else {
      stage(st++, -1, GX_CA_APREV, GX_CA_ZERO, GX_CA_A2, GX_CA_ZERO, GX_TEV_KASEL_1, GX_TEVPREV);
    }
  }
  GXSetNumTexGens(u8(gens + 2 * n));
  GXSetNumTevStages(u8(st));
  return n;
}

// lighting #10 (POOL): the lamps' pools, per pixel. GX lights per vertex, and a room's wall or floor is a few big
// triangles: rsh_04's night wall lamps lit nothing of the walls they hang on (the remake's render: warm pools around
// each). Each pool is a falloff about the lamp in the GameCube's world, exp(-ln 10 (r / end)^2) (a tenth at the
// lamp's end, as lampsGx's), laid as two lookups of regionMask's colour (x and y, then z: a Gaussian separates), the
// pools summed, times one colour (COLOR1, the lamps' mean), times the albedo (TEXMAP0 through TEXCOORD0), added over
// the result. No facing: a pool lights the wall behind its lamp too, as the remake's soft pools read. Stages st on,
// texture coordinates gens on, after the regions (`regions` of them: their matrices are 6..). Returns the stages laid.
int poolStages(const rlamp::Pool* p, int n, const float (*w)[4], int st, int gens, int regions, GXColor col) {
  n = std::min(n, regions >= 2 ? 1 : 2);
  n = std::min(n, std::min((16 - st - 2) / 2, (8 - gens) / 2));
  if (n <= 0) {
    return 0;
  }
  GXLoadTexObj(regionMask(), GX_TEXMAP7);
  GXSetNumChans(2);
  GXSetChanCtrl(GX_COLOR1, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
  GXSetChanCtrl(GX_ALPHA1, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
  {
    // (the light's headroom: the pools at 1/h too, as the channel's light; the pass gives it back)
    const float hd = rset::headroom();
    if (hd > 1.0f) {
      col.r = u8(float(col.r) / hd + 0.5f);
      col.g = u8(float(col.g) / hd + 0.5f);
      col.b = u8(float(col.b) / hd + 0.5f);
    }
  }
  GXSetChanMatColor(GX_COLOR1A1, col);
  auto stage = [](int s, GXTexCoordID tc, GXTexMapID map, GXChannelID ch, GXTevColorArg a, GXTevColorArg b,
                  GXTevColorArg c, GXTevColorArg d, GXTevRegID out) {
    const GXTevStageID id = GXTevStageID(s);
    GXSetTevDirect(id);
    GXSetTevSwapMode(id, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetTevOrder(id, tc, map, ch);
    GXSetTevColorIn(id, a, b, c, d);
    GXSetTevColorOp(id, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, out);
    GXSetTevAlphaIn(id, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GXSetTevAlphaOp(id, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  };
  static const u32 kMtx[4] = {GX_TEXMTX4, GX_TEXMTX5, GX_TEXMTX8, GX_TEXMTX9};
  for (int i = 0; i < n; i++) {
    // world -> the falloff's texture: 0.5 at the lamp, +-1.5 ends to its edges
    const float k = 1.0f / (3.0f * std::max(p[i].end, 1.0f));
    Mtx xy = {}, z = {};
    for (int c = 0; c < 4; c++) {
      xy[0][c] = w[0][c] * k;
      xy[1][c] = w[1][c] * k;
      z[0][c] = w[2][c] * k;
    }
    xy[0][3] += 0.5f - p[i].p[0] * k;
    xy[1][3] += 0.5f - p[i].p[1] * k;
    z[0][3] += 0.5f - p[i].p[2] * k;
    z[1][3] = 0.5f;
    const int g = gens + 2 * i;
    GXLoadTexMtxImm(xy, kMtx[2 * i], GX_MTX2x4);
    GXLoadTexMtxImm(z, kMtx[2 * i + 1], GX_MTX2x4);
    GXSetTexCoordGen(GXTexCoordID(g), GX_TG_MTX2x4, GX_TG_POS, kMtx[2 * i]);
    GXSetTexCoordGen(GXTexCoordID(g + 1), GX_TG_MTX2x4, GX_TG_POS, kMtx[2 * i + 1]);
    // the first pool into REG0 (x, y; then x its z); a second into REG1, then REG0 += REG1 x its z
    const GXTevRegID r = i == 0 ? GX_TEVREG0 : GX_TEVREG1;
    if (i == 0) {
      stage(st++, GXTexCoordID(g), GX_TEXMAP7, GX_COLOR_NULL, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC, r);
    } else {
      // (x its share: the colour's alpha, eased in as it nears the first's strength)
      stage(st++, GXTexCoordID(g), GX_TEXMAP7, GX_COLOR1A1, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASA, GX_CC_ZERO, r);
    }
    stage(st++, GXTexCoordID(g + 1), GX_TEXMAP7, GX_COLOR_NULL, GX_CC_ZERO, i == 0 ? GX_CC_C0 : GX_CC_C1, GX_CC_TEXC,
          i == 0 ? GX_CC_ZERO : GX_CC_C0, GX_TEVREG0);
  }
  // REG0 x the pools' colour; then the result += REG0 x the albedo
  stage(st++, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR1A1, GX_CC_ZERO, GX_CC_C0, GX_CC_RASC, GX_CC_ZERO, GX_TEVREG0);
  stage(st++, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL, GX_CC_ZERO, GX_CC_C0, GX_CC_TEXC, GX_CC_CPREV, GX_TEVPREV);
  GXSetNumTexGens(u8(gens + 2 * n));
  GXSetNumTevStages(u8(st));
  return 2 * n + 2;
}

// the model drawn on `place` (model space to world), seen by the current camera
// --- Wardrobe colours on the remake's characters (remake_tint.cpp): this char draw's colours (slot -> 0xRRGGBB, -1
// the game's own), set by portRemake3dCharTint; sTintKey "" while none of the drawn row's parts is coloured
int sTintColours[rtint::kSlots];
bool sTintGiven = false;
std::string sTintKey, sTintRow;
unsigned sTintUse = 0;

// texture name of m (base, as texture() made it) in this draw's colours: a copy made once per colours, from base's
// own texels (level 0 untiled, recoloured, tiled again with its mips); base itself when nothing of it changes
Tex* tinted(Model& m, const std::string& name, Tex* base) {
  if (base == nullptr || sTintKey.empty() || base->gx.empty()) {
    return base;
  }
  m.tinted[sTintKey].lastUse = ++sTintUse;
  if (m.tinted.size() > 3) {
    // (the least recently drawn colours let go)
    auto old = m.tinted.begin();
    for (auto it = m.tinted.begin(); it != m.tinted.end(); ++it) {
      if (it->second.lastUse < old->second.lastUse) {
        old = it;
      }
    }
    m.tinted.erase(old);
  }
  Model::Tinted& cur = m.tinted[sTintKey];
  auto it = cur.tex.find(name);
  if (it != cur.tex.end()) {
    return it->second ? it->second.get() : base;
  }
  // (a picture kept compressed, packInto: its texels decoded once for this, as texture() would have)
  Tex* const orig = base;
  std::unique_ptr<Tex> unpacked;
  if (base->packed) {
    const rtex::Bntx* fb = nullptr;
    const rtex::Texture* ft = nullptr;
    std::string fname;
    if (findTex(m, name, fb, ft, fname)) {
      unpacked = std::make_unique<Tex>();
      decodeInto(m.keyed, m.key, *fb, *ft, fname, name, *unpacked, false, true);
    }
    if (!unpacked || !unpacked->ok) {
      cur.tex.emplace(name, nullptr);
      return base;
    }
    base = unpacked.get(); // (its texels below; the copy made from them is this draw's)
  }
  const int w = base->w, h = base->h;
  std::unique_ptr<Tex> t;
  if (w > 0 && h > 0 && base->gx.size() >= size_t(w) * size_t(h) * 4 && (base->linear || ((w % 4) == 0 && (h % 4) == 0))) {
    hd::Image im;
    im.resize(w, h);
    if (base->linear) {
      std::memcpy(im.px.data(), base->gx.data(), size_t(w) * size_t(h) * 4); // (level 0: the chain's first)
    } else {
      size_t o = 0;
      for (int by = 0; by < h; by += 4) {
        for (int bx = 0; bx < w; bx += 4) {
          const uint8_t* ar = &base->gx[o];
          const uint8_t* gb = &base->gx[o + 32];
          for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
              const int k = (y * 4 + x) * 2;
              uint8_t* px = im.at(bx + x, by + y);
              px[0] = ar[k + 1];
              px[1] = gb[k];
              px[2] = gb[k + 1];
              px[3] = ar[k];
            }
          }
          o += 64;
        }
      }
    }
    if (rtint::apply(root(), sTintRow, name, im.px, w, h, sTintColours)) {
      t = std::make_unique<Tex>();
      t->flat = base->flat;
      t->blackRamp = base->blackRamp;
      t->blackMask = base->blackMask;
      t->linear = base->linear;
      t->w = w;
      t->h = h;
      t->mip = base->mip && pow2(w) && pow2(h);
      std::vector<uint8_t> one;
      hd::Image lv = std::move(im);
      for (;;) {
        if (t->linear) {
          t->gx.insert(t->gx.end(), lv.px.begin(), lv.px.end());
        } else {
          tileRgba8(lv, lv.w, lv.h, one);
          t->gx.insert(t->gx.end(), one.begin(), one.end());
        }
        t->levels++;
        if (!t->mip || (lv.w == 1 && lv.h == 1)) {
          break;
        }
        lv = halfImage(lv);
      }
      t->ok = true;
      finishTex(*t, m.wrap);
    }
  }
  Tex* r = t ? t.get() : orig;
  cur.tex.emplace(name, std::move(t));
  return r;
}

// Luigi's L the right way round while his remake model shows mirrored (port/include/port/emblem.h: the GameCube
// model's L is a texture of its own, mirrored back in animdrv.c; the remake's is drawn into his cap's picture, LUG's
// the cap material, inside its white circle). A copy of the cap's picture (base: as drawn, the Wardrobe's colours too) with
// the circle mirrored in place: the circle is round, so only the letter turns; drawn mirrored, it reads L again.
// The circle: the largest blob of near-white texels (the letter's own texels inside it are taken with it, row by
// row between its left and right edges). Made once per picture.
Tex* emblemMirrored(Model& m, const std::string& name, Tex* base) {
  static std::unordered_map<const void*, std::unique_ptr<Tex>> made; // by the picture's texels
  if (base == nullptr || base->gx.empty()) {
    return base;
  }
  if (auto it = made.find(base->gx.data()); it != made.end()) {
    return it->second ? it->second.get() : base;
  }
  if (made.size() > 16) {
    made.clear(); // (a few pictures at most: Luigi's cap in a colour or two)
  }
  std::unique_ptr<Tex> unpacked;
  const void* const key = base->gx.data();
  if (base->packed) {
    const rtex::Bntx* fb = nullptr;
    const rtex::Texture* ft = nullptr;
    std::string fname;
    if (findTex(m, name, fb, ft, fname)) {
      unpacked = std::make_unique<Tex>();
      decodeInto(m.keyed, m.key, *fb, *ft, fname, name, *unpacked, false, true);
    }
    if (!unpacked || !unpacked->ok) {
      made.emplace(key, nullptr);
      return base;
    }
  }
  const Tex* src = unpacked ? unpacked.get() : base;
  const int w = src->w, h = src->h;
  if (w <= 0 || h <= 0 || src->gx.size() < size_t(w) * size_t(h) * 4 || (!src->linear && ((w % 4) || (h % 4)))) {
    made.emplace(key, nullptr);
    return base;
  }
  hd::Image im;
  im.resize(w, h);
  if (src->linear) {
    std::memcpy(im.px.data(), src->gx.data(), size_t(w) * size_t(h) * 4);
  } else {
    size_t o = 0;
    for (int by = 0; by < h; by += 4) {
      for (int bx = 0; bx < w; bx += 4) {
        const uint8_t* ar = &src->gx[o];
        const uint8_t* gb = &src->gx[o + 32];
        for (int y = 0; y < 4; y++) {
          for (int x = 0; x < 4; x++) {
            const int k = (y * 4 + x) * 2;
            uint8_t* px = im.at(bx + x, by + y);
            px[0] = ar[k + 1];
            px[1] = gb[k];
            px[2] = gb[k + 1];
            px[3] = ar[k];
          }
        }
        o += 64;
      }
    }
  }
  // the largest 4-connected blob of near-white opaque texels
  std::vector<int> comp(size_t(w) * size_t(h), -1);
  auto white = [&](int x, int y) {
    const uint8_t* p = im.at(x, y);
    return p[3] >= 128 && p[0] >= 215 && p[1] >= 215 && p[2] >= 215;
  };
  int best = -1, bestN = 0, n = 0;
  std::vector<int> stack;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      if (comp[size_t(y) * w + x] >= 0 || !white(x, y)) {
        continue;
      }
      int count = 0;
      stack.assign(1, y * w + x);
      comp[size_t(y) * w + x] = n;
      while (!stack.empty()) {
        const int q = stack.back();
        stack.pop_back();
        count++;
        const int qx = q % w, qy = q / w;
        const int nb[4][2] = {{qx - 1, qy}, {qx + 1, qy}, {qx, qy - 1}, {qx, qy + 1}};
        for (const auto& c : nb) {
          if (c[0] >= 0 && c[1] >= 0 && c[0] < w && c[1] < h && comp[size_t(c[1]) * w + c[0]] < 0 && white(c[0], c[1])) {
            comp[size_t(c[1]) * w + c[0]] = n;
            stack.push_back(c[1] * w + c[0]);
          }
        }
      }
      if (count > bestN) {
        bestN = count;
        best = n;
      }
      n++;
    }
  }
  if (best < 0 || bestN < 16) {
    made.emplace(key, nullptr);
    return base;
  }
  // each row's span between the blob's leftmost and rightmost texels mirrored about the circle's middle column
  int x0 = w, x1 = -1;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      if (comp[size_t(y) * w + x] == best) {
        x0 = std::min(x0, x);
        x1 = std::max(x1, x);
      }
    }
  }
  for (int y = 0; y < h; y++) {
    int l = w, r = -1;
    for (int x = x0; x <= x1; x++) {
      if (comp[size_t(y) * w + x] == best) {
        l = std::min(l, x);
        r = std::max(r, x);
      }
    }
    if (r < l) {
      continue;
    }
    // (the row's own span, mirrored about the circle's middle: a letter's texels between its white edges go too)
    const int a = std::max(l, x0 + x1 - r), b = std::min(r, x0 + x1 - l);
    for (int x = a; x < (a + b + 1) / 2; x++) {
      const int xm = a + b - x;
      for (int c = 0; c < 4; c++) {
        std::swap(im.at(x, y)[c], im.at(xm, y)[c]);
      }
    }
  }
  auto t = std::make_unique<Tex>();
  t->linear = src->linear;
  t->w = w;
  t->h = h;
  t->mip = src->mip && pow2(w) && pow2(h);
  std::vector<uint8_t> one;
  hd::Image lv = std::move(im);
  for (;;) {
    if (t->linear) {
      t->gx.insert(t->gx.end(), lv.px.begin(), lv.px.end());
    } else {
      tileRgba8(lv, lv.w, lv.h, one);
      t->gx.insert(t->gx.end(), one.begin(), one.end());
    }
    t->levels++;
    if (!t->mip || (lv.w == 1 && lv.h == 1)) {
      break;
    }
    lv = halfImage(lv);
  }
  t->ok = true;
  finishTex(*t, m.wrap);
  Tex* r = t.get();
  made.emplace(key, std::move(t));
  return r;
}

void lookFog(); // (with the rooms, below)
// A backdrop cover that is one flat frame facing sideways (the room's front: a window, x -400..400 in las_00, with the
// black round it) stays at its own depth, so it blacks out what lies outside the window as the remake's does: the
// annexes and far ground behind the walls (las_00's ground and walls), the ceilings and wall tops the stage's cut
// hides. Those frames are made for the remake's camera: only while it is the one shown (its road, or a cutscene
// shot it films the same moment with: portRemakeShotActive); under the GameCube's own cutscene cameras, and for the
// other covers (volumes: eki_03's and dou_05's masks; frames of other models), the far background stays
// (drawModel: scaled 20x about the eye). A frame: one room model, area-weighted normals within
// 18 degrees of their mean, horizontal (|y| < 0.3), vertices within 0.3 model units of one plane.
// $TTYD_REMAKE_COVERDEPTH=0: all covers far behind, as before.
bool coverAtOwnDepth(const Model& m, Shape& s, const std::array<float, 12>& w) {
  static const bool off = envOff("TTYD_REMAKE_COVERDEPTH");
  const std::string& f = m.file;
  const bool room = f.size() >= 6 && f[3] == '_' && std::isdigit(uint8_t(f[4])) && std::isdigit(uint8_t(f[5]));
  if (off || !room || s.skin >= 2 || !portRemakeShotActive()) {
    return false;
  }
  if (s.coverFlat < 0) {
    s.coverFlat = 0;
    std::vector<std::array<float, 3>> v(s.pos.size() / 3);
    for (size_t i = 0; i < v.size(); i++) {
      const float* p = &s.pos[i * 3];
      v[i] = {w[0] * p[0] + w[1] * p[1] + w[2] * p[2] + w[3], w[4] * p[0] + w[5] * p[1] + w[6] * p[2] + w[7],
              w[8] * p[0] + w[9] * p[1] + w[10] * p[2] + w[11]};
    }
    std::vector<std::array<float, 3>> n;
    double sum[3] = {};
    for (size_t t = 0; t + 2 < s.idx.size(); t += 3) {
      if (s.idx[t] >= v.size() || s.idx[t + 1] >= v.size() || s.idx[t + 2] >= v.size()) {
        continue;
      }
      const auto &a = v[s.idx[t]], &b = v[s.idx[t + 1]], &c = v[s.idx[t + 2]];
      const float e0[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e1[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
      const std::array<float, 3> cr = {e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2],
                                       e0[0] * e1[1] - e0[1] * e1[0]};
      n.push_back(cr);
      for (int i = 0; i < 3; i++) {
        sum[i] += cr[size_t(i)];
      }
    }
    const double len = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
    if (n.empty() || len < 1e-6 || std::fabs(sum[1] / len) >= 0.3) {
      return false;
    }
    double area = 0.0, aligned = 0.0, lo = 1e30, hi = -1e30;
    for (const auto& c : n) {
      const double a = std::sqrt(double(c[0]) * c[0] + double(c[1]) * c[1] + double(c[2]) * c[2]);
      area += a;
      aligned += (c[0] * sum[0] + c[1] * sum[1] + c[2] * sum[2]) / len > 0.95 * a ? a : 0.0;
    }
    for (const auto& p : v) {
      const double d = (p[0] * sum[0] + p[1] * sum[1] + p[2] * sum[2]) / len;
      lo = std::min(lo, d), hi = std::max(hi, d);
    }
    s.coverFlat = area > 0.0 && aligned >= 0.98 * area && hi - lo <= 0.3 ? 1 : 0;
  }
  return s.coverFlat == 1;
}

// (remake_3d_api/feet_probe.inc: the feet probe's copy of each placed object drawn, while $TTYD_REMAKE_FEETLOG is on)
void feetCapture(const Model& m, const Pose& p, const std::vector<std::array<float, 12>>& world, Mtx place,
                 const DrawOpts& o);
void feetForget(); // (its lists dropped: modelFor's cache freed models)
// (remake_objfeet.inc: each placed object drawn this frame, for the feet on it, while the automatic floor fit is on;
// objfeetDrawn: the feet offset portRemake3dCharDraw draws a character with)
void objfeetCapture(const Model& m, const Pose& p, const std::vector<std::array<float, 12>>& world, Mtx place,
                    const DrawOpts& o);
float objfeetDrawn(float x, float y, float z);

// the room light's shadow casters (remake_3d_api/room_light.inc): a draw of this frame kept for the map, and
// whether a material casts
void castRecord(Model& m, const Pose& p, const std::vector<std::array<float, 12>>& world, Mtx place,
                const DrawOpts& o);
bool castShape(const Model& m, const Material& mt);
// the room light's marks in the scene's alpha (gloss levels, paper without an edge of its own): set for this shape,
// or left off
void lightMark(const Material& mt, const DrawOpts& o, float emission);
void lightMarkEnd();

void drawModel(Model& m, const Pose& p, const std::vector<std::array<float, 12>>& world, Mtx place,
               const DrawOpts& o, Mtx view) {
  if (!o.caster) {
    castRecord(m, p, world, place, o);
    feetCapture(m, p, world, place, o);
    objfeetCapture(m, p, world, place, o);
  }
  struct Item {
    int shape, group;
    float z;
  };
  std::vector<Item> order;
  float proj[7] = {};
  GXGetProjectionv(proj);
  // (the view's culling with the frame as it shows: the game's projection is 4:3, and widescreen (Aurora's
  // GXSetProjectionScaleX, every phone) shows more each side, so shapes there were culled while on screen and
  // came and went at the edges as the camera turned; owner, iPhone. Mirror mode's negative scale: its size)
  if (const float ws = std::fabs(portWidescreenScaleX()); ws > 0.0f && ws < 1.0f) {
    proj[1] *= ws;
    proj[2] *= ws;
  }
  std::vector<std::array<float, 12>> mvs(world.size());
  std::vector<bool> mvDone(world.size(), false);
  auto mvOf = [&](int bone) -> const float(*)[4] {
    if (!mvDone[size_t(bone)]) {
      Mtx w, mw, mv;
      std::memcpy(w, world[size_t(bone)].data(), sizeof(Mtx));
      PSMTXConcat(place, w, mw);
      PSMTXConcat(view, mw, mv);
      std::memcpy(mvs[size_t(bone)].data(), mv, sizeof(Mtx));
      mvDone[size_t(bone)] = true;
    }
    return reinterpret_cast<const float(*)[4]>(mvs[size_t(bone)].data());
  };
  // smooth skinned shapes are posed on the CPU into model space: drawn with the place alone
  static const bool noSkin = envOn("TTYD_REMAKE_NOSKIN");
  Mtx mvPlace;
  PSMTXConcat(view, place, mvPlace);
  auto skinned = [&](const Shape& s) { return !s.bi.empty() && !noSkin && !m.invBind.empty(); };
  auto shapeMv = [&](const Shape& s) -> const float(*)[4] { return skinned(s) ? mvPlace : mvOf(s.bone); };
  // a shape's model space to the GameCube world (the see-through regions are boxes there)
  std::vector<std::array<float, 12>> wos(o.region ? world.size() : 0);
  std::vector<bool> woDone(o.region ? world.size() : 0, false);
  auto worldOf = [&](const Shape& s) -> const float(*)[4] {
    if (skinned(s)) {
      return place;
    }
    if (!woDone[size_t(s.bone)]) {
      Mtx w, pw;
      std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
      PSMTXConcat(place, w, pw);
      std::memcpy(wos[size_t(s.bone)].data(), pw, sizeof(Mtx));
      woDone[size_t(s.bone)] = true;
    }
    return reinterpret_cast<const float(*)[4]>(wos[size_t(s.bone)].data());
  };
  // (only the room's opaque surfaces take a region: decals, glass and the sky are left as they are)
  auto regionable = [&](const Material& mt) {
    return o.region && mt.blend == kOpaque && mt.cls.kind == rmc::Kind::Surface && !mt.sky;
  };
  std::vector<std::array<float, 12>> skinMtx;
  // each draw's posed vertices in buffers of their own, kept two frames: Aurora reads an array by its address,
  // and two objects of one model (two ? blocks) must not share one
  static std::vector<std::vector<float>> arena[2];
  static unsigned arenaFrame = ~0u;
  if (arenaFrame != sStatFrame) {
    arenaFrame = sStatFrame;
    arena[sStatFrame & 1].clear();
  }
  auto skin = [&](Shape& s, const float*& outPos, const float*& outNrm) {
    auto& slot = arena[sStatFrame & 1];
    slot.emplace_back();
    slot.emplace_back();
    std::vector<float>& skPos = slot[slot.size() - 2];
    std::vector<float>& skNrm = slot[slot.size() - 1];
    if (skinMtx.empty()) {
      skinMtx.resize(world.size());
      for (size_t i = 0; i < world.size() && i < m.invBind.size(); i++) {
        Mtx w, ib, k;
        std::memcpy(w, world[i].data(), sizeof(Mtx));
        std::memcpy(ib, m.invBind[i].data(), sizeof(Mtx));
        PSMTXConcat(w, ib, k);
        std::memcpy(skinMtx[i].data(), k, sizeof(Mtx));
      }
    }
    const size_t n = s.pos.size() / 3;
    skPos.resize(n * 3);
    skNrm.resize(s.nrm.size());
    for (size_t v = 0; v < n; v++) {
      float k[12] = {};
      for (int j = 0; j < 4; j++) {
        const float wt = s.bw[v * 4 + size_t(j)];
        const uint16_t mi = s.bi[v * 4 + size_t(j)];
        if (wt <= 0.0f || mi >= m.mtxBone.size() || m.mtxBone[mi] < 0 || size_t(m.mtxBone[mi]) >= skinMtx.size()) {
          continue;
        }
        const float* bm = skinMtx[size_t(m.mtxBone[mi])].data();
        for (int e = 0; e < 12; e++) {
          k[e] += bm[e] * wt;
        }
      }
      const float* q = &s.pos[v * 3];
      for (int r = 0; r < 3; r++) {
        skPos[v * 3 + size_t(r)] = k[r * 4] * q[0] + k[r * 4 + 1] * q[1] + k[r * 4 + 2] * q[2] + k[r * 4 + 3];
      }
      if (!s.nrm.empty()) {
        const float* nn = &s.nrm[v * 3];
        float o[3];
        for (int r = 0; r < 3; r++) {
          o[r] = k[r * 4] * nn[0] + k[r * 4 + 1] * nn[1] + k[r * 4 + 2] * nn[2];
        }
        const float l = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        for (int r = 0; r < 3; r++) {
          skNrm[v * 3 + size_t(r)] = l > 0 ? o[r] / l : o[r];
        }
      }
    }
    outPos = skPos.data();
    outNrm = skNrm.data();
  };
  for (size_t i = 0; i < m.shapes.size(); i++) {
    const Shape& s = m.shapes[i];
    if (s.idx.empty() || (size_t)s.bone >= world.size() || !p.vis[size_t(s.bone)] || m.bones[size_t(s.bone)].decalShield ||
        (o.object && m.mats[size_t(s.mat)].helper) || (o.character && m.mats[size_t(s.mat)].groundShadow) ||
        m.mats[size_t(s.mat)].noDraw || (o.only >= 0 && int(i) != o.only) ||
        (o.matPrefix != nullptr &&
         (m.mats[size_t(s.mat)].name.find(o.matPrefix) != std::string::npos) != (o.matPass == 2)) ||
        stateHidden(m.mats[size_t(s.mat)]) || variantHidden(m.mats[size_t(s.mat)]) ||
        (o.blendPass != 0 &&
         (m.mats[size_t(s.mat)].blend == kOpaque) != (o.blendPass == 1))) {
      continue;
    }
    const bool faded = o.fade != nullptr && size_t(s.bone) < o.fade->size() && (*o.fade)[size_t(s.bone)] < 0xFF;
    if (o.fade != nullptr && (faded != (o.fadePass == 1) ||
                              (faded && m.mats[size_t(s.mat)].cls.kind != rmc::Kind::Surface))) {
      continue; // (see-through: in its own pass; its decals left out)
    }
    if (o.region && o.regionPass == 1) {
      const RegionBox* h[2];
      if (!regionable(m.mats[size_t(s.mat)]) || regionHits(s, worldOf(s), h) == 0) {
        continue; // (the regions' pass: only the shapes they cross)
      }
    }
    float z = 0;
    int group = 0;
    if (o.paper) {
      // paper parts: farthest first (model space z of the posed card's middle, the parts' layering), stable. The
      // card's own depth, not its bone's: a card can sit well off its bone (Flurrie's Face card 0.08 in front of
      // its bone, in front of her eye whites and pupils as posed). Sorted by bone she drew her face first; its eye
      // holes still wrote depth, the whites and pupils behind them failed the depth test and the holes showed
      // what was behind her (review_1123/remake_faces). In the posed card's order, what lies behind a hole is
      // drawn before it. Smooth-skinned cards: their rest middle (model space already).
      // $TTYD_REMAKE_PAPERBONEZ=1: sorted by bone, the old way
      static const bool boneZ = envOn("TTYD_REMAKE_PAPERBONEZ");
      Vec a = {(s.lo[0] + s.hi[0]) * 0.5f, (s.lo[1] + s.hi[1]) * 0.5f, (s.lo[2] + s.hi[2]) * 0.5f}, b;
      if (boneZ) {
        a = Vec{0, 0, 0};
      }
      if (skinned(s) && !boneZ) {
        b = a;
      } else {
        Mtx w;
        std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
        PSMTXMultVec(w, &a, &b);
      }
      z = b.z;
    } else {
      static const bool noFrustum = envOn("TTYD_REMAKE_NOFRUSTUM");
      if (o.cull && !noFrustum && culled(s, shapeMv(s), proj)) {
        sShapesCulled++;
        continue;
      }
      const Material& mt = m.mats[size_t(s.mat)];
      if (mt.sky) {
        group = -1; // first, under everything
      } else if (mt.blend != kOpaque || o.fadePass == 1 || o.regionPass == 1) {
        // after the opaque ones, farthest first (view space z of its middle): the decals on the surfaces, then
        // what blends over them
        Vec a = {(s.lo[0] + s.hi[0]) * 0.5f, (s.lo[1] + s.hi[1]) * 0.5f, (s.lo[2] + s.hi[2]) * 0.5f}, b;
        PSMTXMultVec(shapeMv(s), &a, &b);
        group = mt.cls.kind == rmc::Kind::Surface ? 2 : 1;
        z = b.z;
      }
    }
    order.push_back(Item{int(i), group, z});
  }
  std::stable_sort(order.begin(), order.end(),
                   [](const Item& a, const Item& b) { return a.group != b.group ? a.group < b.group : a.z < b.z; });
  if (o.caster) {
    // the shadow map's draw: positions and the first UVs, the texture's alpha cutting where the material cuts
    GXSetNumChans(0);
    GXSetNumTexGens(1);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetNumIndStages(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
    GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetZCompLoc(GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
    GXSetCurrentMtx(GX_PNMTX0);
    for (const Item& it : order) {
      Shape& s = m.shapes[size_t(it.shape)];
      const Material& mt = m.mats[size_t(s.mat)];
      if (mt.sky || mt.cover || mt.cls.kind != rmc::Kind::Surface || (mt.blend != kOpaque && !o.paper) ||
          !castShape(m, mt)) {
        continue;
      }
      const std::string& tn = shapeTexName(m, p, s);
      Tex* t = tn.empty() ? nullptr : texture(m, tn);
      if (t == nullptr) {
        continue;
      }
      const bool cut = o.paper || mt.cls.alphaTest || mt.cls.program.rfind("chara", 0) == 0;
      GXSetAlphaCompare(cut ? GX_GEQUAL : GX_ALWAYS, cut ? (mt.cls.alphaTest ? mt.cls.alphaRef : u8(128)) : u8(0),
                        GX_AOP_AND, GX_ALWAYS, 0);
      GXLoadTexObj(&t->obj, GX_TEXMAP0);
      GXLoadPosMtxImm(const_cast<float(*)[4]>(shapeMv(s)), GX_PNMTX0);
      if (skinned(s)) {
        const float *sp = nullptr, *sn = nullptr;
        skin(s, sp, sn);
        GXSetArray(GX_VA_POS, sp, u32(s.pos.size() * 4), 12, true);
      } else {
        GXSetArray(GX_VA_POS, s.pos.data(), u32(s.pos.size() * 4), 12, true);
      }
      GXSetArray(GX_VA_TEX0, s.uv.data(), u32(s.uv.size() * 4), 8, true);
      if (s.castSize == 0) {
        buildDl(s, 0, s.castBuf, s.castOff, s.castSize);
      }
      setDesc(0);
      GXCallDisplayList(s.castBuf.data() + s.castOff, s.castSize);
      rperf::add(rperf::kTris, s.idx.size() / 3);
    }
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    return;
  }
  gxCommon(o, view);
  {
    // the material animations (remake_material.cpp): after the drawer's stages (its own, the post colour's)
    const bool post = o.post.r != 0xFF || o.post.g != 0xFF || o.post.b != 0xFF || o.post.a != 0xFF;
    Vec ld = {light().dir[0], light().dir[1], light().dir[2]}, lv;
    PSMTXMultVecSR(view, &ld, &lv);
    const float lightView[3] = {lv.x, lv.y, lv.z};
    rmat::begin(m.matAnim.get(), p.anim != nullptr ? p.anim->name.c_str() : nullptr, p.frame,
                float(sStatFrame) * 0.5f, sRoomName.c_str(), post ? 2 : 1, o.post, lightView);
  }
  // the material system's per-shape stages (remake_matclass.cpp): a baked map after the drawer's, decals over them
  const int baseStages = (o.post.r != 0xFF || o.post.g != 0xFF || o.post.b != 0xFF || o.post.a != 0xFF) ? 2 : 1;
  bool clsDirty = false;
  bool paperX2 = false; // (a paper character's light past 1: its mat colour halved, stage 0 x2)
  if (o.paper && !o.capture && giGains()[1] > 0.0f) {
    // a paper character takes the room's light where it stands (the probes at its middle), over its own tint (not
    // in a paper form's capture: drawn offscreen, white; the overlay takes the room's look as the GameCube's does)
    Vec at = {place[0][3], place[1][3] + (m.maxY - m.minY) * 0.5f * place[1][1], place[2][3]};
    GXColor c;
    float ext[3];
    static const bool hdrOff = envOff("TTYD_REMAKE_CHARHDR");
    if (charColorAt(at, c, hdrOff ? nullptr : ext)) {
      if (!hdrOff) {
        // (the light up to 2: the mat colour at half, stage 0 doubled below)
        paperX2 = true;
        GXSetChanMatColor(GX_COLOR0A0,
                          GXColor{u8(std::clamp(o.tint.r * ext[0] * 0.5f, 0.0f, 255.0f)),
                                  u8(std::clamp(o.tint.g * ext[1] * 0.5f, 0.0f, 255.0f)),
                                  u8(std::clamp(o.tint.b * ext[2] * 0.5f, 0.0f, 255.0f)), o.tint.a});
      } else {
        GXSetChanMatColor(GX_COLOR0A0, GXColor{u8(o.tint.r * c.r / 255), u8(o.tint.g * c.g / 255),
                                               u8(o.tint.b * c.b / 255), o.tint.a});
      }
    }
  }
  int lastDesc = -1, lastMat = -1;
  bool lastLit = false;
  for (const Item& it : order) {
    Shape& s = m.shapes[size_t(it.shape)];
    const Material& mt = m.mats[size_t(s.mat)];
    const std::string& tn = shapeTexName(m, p, s);
    Tex* t = mt.cover ? coverTex(m) : tn.empty() ? nullptr : texture(m, tn);
    if (!sTintKey.empty() && !mt.cover && !tn.empty()) {
      t = tinted(m, tn, t); // (a character in Wardrobe colours: remake_tint.cpp)
    }
    if (sItemAlbedo != nullptr && rtNameEq("#h37ece27eac0612c8/#h1ca6a21bed950a6f", mt.cls.program.c_str()) && tn.find("Dummy") != std::string::npos) {
      // a field item's paper card with no picture of its own (the common item model): the item's icon on it, as the
      // remake fills the card (the Remake icons set's picture where that set is on)
      static Tex card;
      card.obj = *sItemAlbedo;
      card.ok = true;
      t = &card;
    }
    const bool decal = mt.cls.kind != rmc::Kind::Surface;
    Tex* decay = mt.cls.decay ? decayTex(m) : nullptr;
    if (decal && t != nullptr && t->flat && decay == nullptr) {
      continue; // (a decal of one flat colour: its footprint is the remake's projection, not drawn here)
    }
    // a black 1-D ramp decal stood upright (its box's axis, the bone's y, lies sideways): las_11's placed
    // the treasure box decal record (Decal bone x 90 deg; texture "Black" BC5 1x128, RGB 1, alpha 0..255 along v) and
    // the Palace key monument's Decal (same texture, also turned upright). The remake projects the box sideways onto
    // whatever lies inside it; drawn as its quad it stood as a black sheet in the air around Mario. Of the 353 decal
    // base/detail materials (scratch mat7/rampcensus.py) only these two are black, one texel wide and upright; the
    // floor ramps (eki_05's, aji_18's and tik_04's) lie flat and still draw.
    // $TTYD_REMAKE_BLACKRAMP=0 draws them (the old way)
    // a darkening decal (shadow, occlusion) whose picture is a mask on black: the remake lays it on its receiver
    // alone (the save block's S occlusion on the white inside box, seen through the S cut in the rainbow panels);
    // drawn as its quad times the surface it blacked out everything around the S (black block, white S).
    // $TTYD_REMAKE_MASKDECAL=1 draws them (the old way)
    if (decal && mt.cls.kind == rmc::Kind::DecalMul && t != nullptr && t->blackMask) {
      static const bool maskOn = envOn("TTYD_REMAKE_MASKDECAL");
      if (!maskOn) {
        static int maskLogged = 0;
        if (maskLogged < 20) {
          maskLogged++;
          RLOG("mask decal: %s shape %s (%s) skipped: darkening mask on black", m.file.c_str(), s.name.c_str(),
               tn.c_str());
        }
        continue;
      }
    }
    if (decal && mt.cls.kind == rmc::Kind::DecalAlbedo && t != nullptr && t->blackRamp) {
      static const bool rampOn = [] {
        const char* e = envGet("TTYD_REMAKE_BLACKRAMP");
        return e == nullptr || e[0] != '0';
      }();
      const auto& w = world[size_t(s.bone)];
      const float ax = w[1], ay = w[5], az = w[9]; // (the bone's y axis in model space)
      const float len = std::sqrt(ax * ax + ay * ay + az * az);
      if (rampOn && len > 1e-6f && std::abs(ay) < 0.5f * len) {
        static int rampLogged = 0;
        if (rampLogged < 20) {
          rampLogged++;
          RLOG("black ramp: %s shape %s (%s) skipped: upright 1-D black decal (axis y %.2f)", m.file.c_str(),
               s.name.c_str(), tn.c_str(), double(ay / len));
        }
        continue;
      }
    }
    if (t == nullptr) {
      static int missLogged = 0;
      if (missLogged < 40) {
        missLogged++;
        RLOG("%s: shape %s has no texture (%s; material %s, %zu references)", m.file.c_str(), s.name.c_str(),
             tn.c_str(), mt.name.c_str(), mt.tex.size());
      }
      continue;
    }
    const bool lit = o.lit && !mt.unlit && !s.nrm.empty();
    const bool chanLit = lit;
    // its baked occlusion and sun shadow (the second UVs; lit surfaces only)
    Tex* bake = nullptr;
    if (!s.uv1.empty() && !o.paper && lit && rmc::bakeOn()) {
      static const bool noPlaced = envOn("TTYD_REMAKE_NODISPOSBAKE");
      if (o.object && mt.cls.bakeWant && !noPlaced && sDisposBake != nullptr && !sDrawRecord.empty()) {
        bake = disposBakeFor(m, mt, s);
      }
      if (bake == nullptr && mt.bakeTex >= 0) {
        // (a pattern's baked map for this state first: an object's resting C1/C2 lamp state)
        const int bo = size_t(s.mat) < p.bakeOverride.size() ? p.bakeOverride[size_t(s.mat)] : -1;
        const Anim* bf = size_t(s.mat) < p.bakeFrom.size() ? p.bakeFrom[size_t(s.mat)] : nullptr;
        if (bo >= 0 && bf != nullptr && size_t(bo) < bf->patTex.size()) {
          bake = texture(m, bf->patTex[size_t(bo)]);
        }
        if (bake == nullptr) {
          bake = texture(m, mt.tex[size_t(mt.bakeTex)]);
        }
      }
    }
    static const bool noClr = envOn("TTYD_REMAKE_NOCLR");
    // the paper pattern (its pattern switch, $TTYD_REMAKE_PATTERN=1): on the shape's _u3
    Tex* mulPattern = mt.mulPatternTex >= 0 && !s.uv3.empty() ? texture(m, mt.tex[size_t(mt.mulPatternTex)]) : nullptr;
    // the paper edge ($TTYD_REMAKE_EDGE): on the shape's _u2
    const bool edge = mt.cls.edge && !s.uv2.empty() && !o.paper;
    // the probes' light per vertex (giVtxBuild): each vertex lit from the probes on its own side, as the remake lights
    // each pixel, not the whole shape from its middle's (GIVTX; the room's own shapes: a placed object's model is
    // drawn at many places a frame, one cache a shape; decals (light pools, shadows: laid over many surfaces, their
    // corners often inside walls), skinned and vertex-coloured shapes keep one light too)
    bool giVtx = false;
    float giA[3] = {0, 0, 0};
    if (chanLit && giVtxOn() && !sLightEnv && giGains()[0] > 0.0f && !sGi.rgb.empty() && sToRemakeOk && !o.paper &&
        !o.object && mt.cls.kind == rmc::Kind::Surface &&
        (s.clr.empty() || noClr) && !skinned(s)) {
      Mtx w0, mw0;
      std::memcpy(w0, world[size_t(s.bone)].data(), sizeof(Mtx));
      PSMTXConcat(place, w0, mw0);
      float add[3] = {0, 0, 0};
      if (mt.metal > 0.0f && metalEnvGain() > 0.0f && sLook.cube) {
        for (int k = 0; k < 3; k++) {
          add[k] = mt.metal * metalEnvGain() * sLook.skyRgb[k] * sLook.cubeRgb[k];
        }
      }
      giVtx = giVtxBuild(s, mw0, add, giA);
    }
    const int desc = (lit ? kDescNrm : 0) | (s.clr.empty() || noClr ? 0 : kDescClr) | (bake != nullptr ? kDescUv1 : 0) |
                     (mulPattern != nullptr ? kDescUv3 : 0) | (edge ? kDescUv2 : 0) | (giVtx ? kDescGi : 0);
    shapeDl(s, desc);
    if (desc != lastDesc) {
      setDesc(desc);
    }
    if (desc != lastDesc || chanLit != lastLit) {
      gxChannel(o, chanLit, (desc & kDescClr) != 0, (desc & kDescGi) != 0);
    }
    if (s.mat != lastMat) {
      gxBlend(o, mt);
      GXSetTevOp(GX_TEVSTAGE0, mt.skyGrad ? GX_PASSCLR : GX_MODULATE); // (our sky gradient alone)
      if (paperX2 && !mt.skyGrad) {
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
      }
      // a room's opaque sky (drawn first, under everything) writes no depth: the remake's sky is the backdrop, and
      // its painted cards (tou_00/tou_20's sky, grown x4 by SKYEXT) stood in front of the cloud models behind
      // them, which failed the depth test there: see-through squares over the clouds. Placed objects' window skies
      // keep it. $TTYD_REMAKE_SKYZ=1: written, as before
      static const bool skyZ = envOn("TTYD_REMAKE_SKYZ");
      if (mt.sky && mt.blend == kOpaque && !skyZ && !o.paper && m.file.rfind("Mobj_", 0) != 0 &&
          m.file.rfind("Gobj_", 0) != 0) {
        GXSetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
      }
    }
    if (chanLit && giGains()[0] > 0.0f && !sGi.rgb.empty()) {
      Mtx w, mw;
      std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
      PSMTXConcat(place, w, mw);
      Vec a = {(s.lo[0] + s.hi[0]) * 0.5f, (s.lo[1] + s.hi[1]) * 0.5f, (s.lo[2] + s.hi[2]) * 0.5f}, b;
      PSMTXMultVec(mw, &a, &b);
      float g[3];
      bool have = giSample(b, g);
      static const bool giMax = envOn("TTYD_REMAKE_GIMAX"); // (off until an A/B capture judges it)
      if (o.object && giMax) {
        // a placed object: the brightest of its middle, its foot, its top and its sides' middles (one middle can
        // sit in the dark: a tree's trunk reaches into its canopy)
        const float ex[3] = {(s.hi[0] - s.lo[0]) * 0.5f, (s.hi[1] - s.lo[1]) * 0.5f, (s.hi[2] - s.lo[2]) * 0.5f};
        const float off[6][3] = {{0, -0.9f, 0}, {0, 0.9f, 0}, {1.1f, 0, 0}, {-1.1f, 0, 0}, {0, 0, 1.1f}, {0, 0, -1.1f}};
        float best = have ? 0.2126f * g[0] + 0.7152f * g[1] + 0.0722f * g[2] : -1.0f;
        for (const auto& d : off) {
          Vec a2 = {a.x + d[0] * ex[0], a.y + d[1] * ex[1], a.z + d[2] * ex[2]}, b2;
          PSMTXMultVec(mw, &a2, &b2);
          float g2[3];
          if (giSample(b2, g2)) {
            const float l = 0.2126f * g2[0] + 0.7152f * g2[1] + 0.0722f * g2[2];
            if (l > best) {
              best = l;
              std::memcpy(g, g2, sizeof(g));
              have = true;
            }
          }
        }
      }
      if (!sLightEnv) {
        // the channel light (room_set.h): the probes' light at the shape (x the set's bounce) plus the sky, or the
        // room's mean probe where none reach; the sun on top, Lambert through our tone
        float a3[3], pr[3];
        for (int k = 0; k < 3; k++) {
          pr[k] = have ? g[k] * sGi.ref : sGi.mean[k];
        }
        probeSat(pr);
        for (int k = 0; k < 3; k++) {
          a3[k] = have || sToRemakeOk ? pr[k] * rset::probeGain(sLook) + light().sky[k] : light().noProbe[k];
        }
        // a metal surface's look is its reflection, which GX has none of: a rough metal takes about the room's sky
        // colour (the diffuse cube's mean x its tint), x its metalness, on its ambient. $TTYD_REMAKE_METALENV=<gain>
        const float metalEnv = metalEnvGain();
        if (mt.metal > 0.0f && metalEnv > 0.0f && sLook.cube) {
          for (int k = 0; k < 3; k++) {
            a3[k] += mt.metal * metalEnv * sLook.skyRgb[k] * sLook.cubeRgb[k];
          }
        }
        if (giVtx) {
          std::memcpy(a3, giA, sizeof(a3)); // (the vertices' mean: the sun's step over it; the ambient is theirs)
        }
        GXColor amb, diff;
        rset::channel(a3, light().sunHdr, amb, diff);
        GXSetChanAmbColor(GX_COLOR0A0, amb);
        GXInitLightColor(&sSunObj, diff);
        sLitAmb = giVtx ? s.giMean : amb;
        sLitSun = diff;
        GXLoadLightObjImm(&sSunObj, GX_LIGHT0);
      } else {
        sLitAmb = light().ambC; // ($TTYD_REMAKE_LIGHT: the fixed test light)
        GXSetChanAmbColor(GX_COLOR0A0, sLitAmb);
      }
    }
    lastDesc = desc;
    lastLit = chanLit;
    lastMat = s.mat;
    Mtx mv;
    std::memcpy(mv, shapeMv(s), sizeof(Mtx));
    if (mt.cover && !coverAtOwnDepth(m, s, world[size_t(s.bone)])) {
      // (the covers coverAtOwnDepth does not name:) a cover is a background: scaled 20x about the eye (the same on screen, far beyond the room, inside the far
      // plane at 32768), so it fills only where nothing of the room draws and never hides what the GameCube's
      // camera sees past the remake's own framing
      for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 4; c++) {
          mv[r][c] *= 20.0f;
        }
      }
    }
    // a decal is a box the remake projects along its quad's normal (local y; the quad, x and z in +-0.5, is its middle
    // slice) onto whatever lies inside it; drawn here as the quad itself, a hair nearer the eye, LEQUAL. A box in the
    // open then shows as a sheet (GUESS for rsh_01_a's cyan view: a wall-wide pillar light over the cut-away front).
    // A/B, not default until a capture says so ($TTYD_REMAKE_DECALBOX):
    //   plane: the quad a hair beyond, GEQUAL, no depth write: only where something lies at or nearer than the quad
    //          (never over open space; but over what stands in front of it: furniture over a floor shadow)
    //   far:   the box's far face (half the bone's y scale beyond: a GUESS at the box depth), GEQUAL; slides the
    //          picture with the view on oblique surfaces (the UVs stay the quad's)
    static const int decalBox = [] {
      const char* e = envGet("TTYD_REMAKE_DECALBOX");
      return e == nullptr ? 0 : std::strcmp(e, "plane") == 0 ? 1 : std::strcmp(e, "far") == 0 ? 2 : 0;
    }();
    // a decal on a surface a story step hides: tik_01's gold scroll frieze (a decal outside the bomb wall's
    // groups) lies on the whole wall (its before group); once the wall is bombed (its after group: rubble, holes),
    // its quads hung over the holes as a pale sheet with the scroll on it, the bricks and sky seen through. The remake
    // projects it onto what is there. So while any surface shape its box lies on is hidden (bone or state), it is
    // drawn as "plane" (below): only where something lies at or nearer than its quad. $TTYD_REMAKE_DECALSTATE=0: off
    bool overGone = false;
    static const bool stateDecalOn = [] {
      const char* e = envGet("TTYD_REMAKE_DECALSTATE");
      return e == nullptr || e[0] != '0';
    }();
    if (decal && mt.blend != kOpaque && decalBox == 0 && stateDecalOn && !skinned(s)) {
      auto boxOf = [&](const Shape& t, float* lo, float* hi) {
        Mtx w;
        std::memcpy(w, world[size_t(t.bone)].data(), sizeof(Mtx));
        for (int k = 0; k < 3; k++) {
          lo[k] = 1e30f;
          hi[k] = -1e30f;
        }
        for (int c = 0; c < 8; c++) {
          Vec a = {(c & 1) ? t.hi[0] : t.lo[0], (c & 2) ? t.hi[1] : t.lo[1], (c & 4) ? t.hi[2] : t.lo[2]}, b;
          PSMTXMultVec(w, &a, &b);
          const float v[3] = {b.x, b.y, b.z};
          for (int k = 0; k < 3; k++) {
            lo[k] = std::min(lo[k], v[k]);
            hi[k] = std::max(hi[k], v[k]);
          }
        }
      };
      if (!s.decalUnderSet) {
        s.decalUnderSet = true;
        // the decal's box in model space, grown by a quarter of its widest side (its projection depth: a GUESS)
        float dlo[3], dhi[3];
        boxOf(s, dlo, dhi);
        // (the quad's own footprint, before the pad: its two widest sides; the thinnest is its facing)
        float flo[3], fhi[3];
        std::memcpy(flo, dlo, sizeof(flo));
        std::memcpy(fhi, dhi, sizeof(fhi));
        int thin = 0;
        for (int k = 1; k < 3; k++) {
          thin = fhi[k] - flo[k] < fhi[thin] - flo[thin] ? k : thin;
        }
        const float pad = 0.25f * std::max({dhi[0] - dlo[0], dhi[1] - dlo[1], dhi[2] - dlo[2]});
        for (int k = 0; k < 3; k++) {
          dlo[k] -= pad;
          dhi[k] += pad;
        }
        // ... and only a surface that lies under at least half of that footprint is one it lies on: a house's
        // back-wall graffiti (gor_01's inn's outside decals, facing the alley) took the hidden inside's
        // barrels and cans near the wall (hidden with the inside: a corner of the footprint each) for its wall gone, and the
        // "plane" draw (everything nearer than its quad) painted it over the house's front, seen from the street.
        // tik_01's bombed wall lies under the whole frieze. $TTYD_REMAKE_DECALCOVER=0: any overlap (the old rule)
        static const bool coverOff = envOff("TTYD_REMAKE_DECALCOVER");
        int dropped = 0;
        const int decalParent = size_t(s.bone) < m.bones.size() ? m.bones[size_t(s.bone)].parent : -1;
        for (size_t u = 0; u < m.shapes.size(); u++) {
          const Shape& t = m.shapes[u];
          const Material& tm = m.mats[size_t(t.mat)];
          if (&t == &s || tm.cls.kind != rmc::Kind::Surface || tm.helper || tm.noDraw || skinned(t) ||
              t.idx.empty() || size_t(t.bone) >= world.size()) {
            continue;
          }
          float tlo[3], thi[3];
          boxOf(t, tlo, thi);
          if (tlo[0] <= dhi[0] && thi[0] >= dlo[0] && tlo[1] <= dhi[1] && thi[1] >= dlo[1] && tlo[2] <= dhi[2] &&
              thi[2] >= dlo[2]) {
            float cover = 1.0f;
            for (int k = 0; k < 3; k++) {
              const float ext = fhi[k] - flo[k];
              if (k == thin || ext <= 1e-6f) {
                continue;
              }
              cover *= std::max(0.0f, std::min(thi[k], fhi[k]) - std::max(tlo[k], flo[k])) / ext;
            }
            if (cover < 0.5f && !coverOff) {
              dropped++;
              continue;
            }
            s.decalUnder.push_back(int(u));
            // (a shape on the decal's parent bone itself or one of its direct children: not the whole subtree, so a
            // decal hung high up (under Export) never takes a story state's group for its own wall)
            if (decalParent >= 0 && (t.bone == decalParent || (size_t(t.bone) < m.bones.size() &&
                                                               m.bones[size_t(t.bone)].parent == decalParent))) {
              s.decalOwn.push_back(int(u));
            }
          }
        }
        if (dropped > 0) {
          static int coverLogged = 0;
          if (coverLogged < 40) {
            coverLogged++;
            RLOG("decal cover: %s %s lies on %zu surfaces (%d near it under less than half of it left out)",
                 RK(m.file), RK(s.name), s.decalUnder.size(), dropped);
          }
        }
      }
      // a wall of its own still up (a surface under the decal's parent bone, under half its footprint or more: the
      // house's Outside/Wall its back-wall graffiti is painted on) is the surface it lies on: what else near it is
      // hidden (the house's inside behind that wall: its shelves, bar props and posters, as wide as the
      // decal) changes nothing. tik_01's frieze has no surface of its own; its wall is a story state's.
      // $TTYD_REMAKE_DECALOWN=0: not checked (any hidden neighbour, the old rule)
      static const bool ownOff = envOff("TTYD_REMAKE_DECALOWN");
      bool ownUp = false;
      for (int u : s.decalOwn) {
        const Shape& t = m.shapes[size_t(u)];
        ownUp = ownUp || (!ownOff && p.vis[size_t(t.bone)] && !stateHidden(m.mats[size_t(t.mat)]) &&
                          !variantHidden(m.mats[size_t(t.mat)]));
      }
      for (int u : ownUp ? std::vector<int>{} : s.decalUnder) {
        const Shape& t = m.shapes[size_t(u)];
        if (!p.vis[size_t(t.bone)] || stateHidden(m.mats[size_t(t.mat)]) || variantHidden(m.mats[size_t(t.mat)])) {
          overGone = true;
          static int goneLogged = 0;
          if (goneLogged < 40 && !s.decalGoneLogged) {
            goneLogged++;
            s.decalGoneLogged = true;
            RLOG("decal over a hidden surface: %s %s (under it: %s) drawn only on what is there", RK(m.file),
                 RK(s.name), RK(t.name));
          }
          break;
        }
      }
      // ... but only a decal with a picture (tik_01's frieze). One that darkens or adds light (shadow, occlusion,
      // baked-shadow maps, light pools) drawn so changed everything standing in front of its quad: bom_01's
      // the outer gate's shadow decals (decal/occlusion, a flat "black", 20 x 40, a hair under the gate's lids, one of
      // them hidden) blacked the yard in front of the gate and Mario on it (r67_rgate_pilot bom_01: 13-35%
      // of each outside still). Those draw as their quad again, as before the rule (bom_01's lies under the ground;
      // rsh_01's noon shadows and aaa_00's lights, whose hidden neighbour is only another state's shadow plane or a
      // folded frame, keep their pre-rule look). $TTYD_REMAKE_DECALGONEDARK=1: the rule for every decal (as before)
      static const bool goneDark = envOn("TTYD_REMAKE_DECALGONEDARK");
      if (overGone && !goneDark && mt.cls.kind != rmc::Kind::DecalAlbedo) {
        overGone = false;
      }
    }
    if (decal && mt.blend != kOpaque && (decalBox != 0 || overGone)) {
      if (decalBox == 2) {
        const float ny[3] = {mv[0][1], mv[1][1], mv[2][1]};
        const float side = ny[0] * mv[0][3] + ny[1] * mv[1][3] + ny[2] * mv[2][3] >= 0 ? 0.5f : -0.5f;
        for (int r = 0; r < 3; r++) {
          mv[r][3] += side * ny[r];
        }
      }
      for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 4; c++) {
          mv[r][c] *= 1.002f; // (a hair beyond, so the surface the decal lies on passes)
        }
      }
      GXSetZMode(GX_TRUE, GX_GEQUAL, GX_FALSE);
    } else if (decal && mt.blend != kOpaque) {
      // an object's decal hung above its own model: the pipe's mouth decals (multimap) hang at y 4.1 and
      // 4.5 over a rim at 3.0, their boxes as deep as wide (every clip scales the bones 5.53 / 4.25 on all three
      // axes) so the remake darkens the pipe's mouth from above; drawn where they hang, a black sheet floated over
      // the pipe (hei_00). Laid instead on the highest top of the model's other drawn shapes inside the quad's
      // footprint, when every one of them lies below it within the box (as deep as the quad is wide). A decal with
      // nothing of its own under it (a shadow on the room's ground) or lying in a shape stays where it is.
      // $TTYD_REMAKE_DECALDROP=0: where they hang (the old way)
      static const bool dropOff = [] {
        const char* e = envGet("TTYD_REMAKE_DECALDROP");
        return e != nullptr && e[0] == '0';
      }();
      if (o.object && !dropOff && !skinned(s)) {
        if (!s.decalDropSet) {
          s.decalDropSet = true;
          Mtx wd, inv;
          std::memcpy(wd, world[size_t(s.bone)].data(), sizeof(Mtx));
          const float sx = std::sqrt(wd[0][0] * wd[0][0] + wd[1][0] * wd[1][0] + wd[2][0] * wd[2][0]);
          const float sy = std::sqrt(wd[0][1] * wd[0][1] + wd[1][1] * wd[1][1] + wd[2][1] * wd[2][1]);
          if (sy > 1e-6f && PSMTXInverse(wd, inv) != 0) {
            const float lim = -0.5f * std::max(1.0f, sx / sy); // (the box's depth below, in the bone's y units)
            float top = -1e30f;
            bool inside = false;
            for (const Shape& t : m.shapes) {
              const Material& tm = m.mats[size_t(t.mat)];
              if (&t == &s || tm.cls.kind != rmc::Kind::Surface || tm.helper || tm.noDraw || skinned(t) ||
                  t.pos.empty()) {
                continue;
              }
              Mtx wt, rel;
              std::memcpy(wt, world[size_t(t.bone)].data(), sizeof(Mtx));
              PSMTXConcat(inv, wt, rel);
              float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
              for (int c = 0; c < 8; c++) {
                Vec a = {(c & 1) ? t.hi[0] : t.lo[0], (c & 2) ? t.hi[1] : t.lo[1], (c & 4) ? t.hi[2] : t.lo[2]}, b;
                PSMTXMultVec(rel, &a, &b);
                const float v[3] = {b.x, b.y, b.z};
                for (int k = 0; k < 3; k++) {
                  lo[k] = std::min(lo[k], v[k]);
                  hi[k] = std::max(hi[k], v[k]);
                }
              }
              if (hi[0] < -0.5f || lo[0] > 0.5f || hi[2] < -0.5f || lo[2] > 0.5f || hi[1] < lim) {
                continue; // (outside the footprint, or below the box)
              }
              inside = inside || hi[1] >= 0.0f;
              top = std::max(top, hi[1]);
            }
            s.decalDrop = !inside && top > lim && top < 0.0f ? top : 0.0f;
          }
        }
        if (s.decalDrop != 0.0f) {
          for (int r = 0; r < 3; r++) {
            mv[r][3] += mv[r][1] * s.decalDrop; // (down the bone's y, in its own units)
          }
        }
      }
      // a decal lies on its surface: drawn a hair nearer the eye (view space scaled about it) so it wins the depth test
      for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 4; c++) {
          mv[r][c] *= 0.998f;
        }
      }
    }
    GXLoadPosMtxImm(mv, GX_PNMTX0);
    if (lit) {
      // normals: the rotation alone (the scale divided out; the remake's are uniform)
      Mtx nm;
      PSMTXCopy(mv, nm);
      const float k = std::sqrt(nm[0][0] * nm[0][0] + nm[1][0] * nm[1][0] + nm[2][0] * nm[2][0]);
      for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
          nm[i][j] = k > 0 ? nm[i][j] / k : nm[i][j];
        }
        nm[i][3] = 0;
      }
      GXLoadNrmMtxImm(nm, GX_PNMTX0);
    }
    if (rtNameEq("#h2293fd76c5a2fa6f", mt.name.c_str()) && mv[0][0] * mv[1][1] - mv[0][1] * mv[1][0] < 0.0f &&
        m.file.find("LUG.bfres") != std::string::npos) {
      t = emblemMirrored(m, tn, t); // (Luigi seen mirrored: his cap's L turned back, emblemMirrored)
    }
    GXLoadTexObj(mt.sky && !mt.skyGrad ? &t->skyObj : &t->obj, GX_TEXMAP0); // (a grown sky card's edges run on)
    if (clsDirty) {
      rmc::restore(baseStages);
      clsDirty = false;
    }
    Tex* pattern = mt.patternTex >= 0 ? texture(m, mt.tex[size_t(mt.patternTex)]) : nullptr;
    if (bake != nullptr || pattern != nullptr || mulPattern != nullptr || edge) {
      int n = 0;
      if (mulPattern != nullptr) {
        GXLoadTexObj(&mulPattern->obj, GX_TEXMAP6);
        const uint8_t* pc = mt.cls.patternColour; // (the pattern's colour, x the room's post colour as the result is)
        GXSetTevKColor(GX_KCOLOR2, GXColor{u8(pc[0] * o.post.r / 255), u8(pc[1] * o.post.g / 255),
                                           u8(pc[2] * o.post.b / 255), 0xFF});
        n += rmc::mulPatternStage(baseStages + n, bake != nullptr);
      }
      if (pattern != nullptr) {
        GXLoadTexObj(&pattern->obj, GX_TEXMAP4);
        n += mt.cls.aurora ? rmc::auroraStages(baseStages + n, (desc & kDescClr) != 0, mt.cls.auroraGlint)
                           : rmc::patternStage(baseStages + n);
      }
      if (edge) {
        // the edge colour in place of the albedo (times the room's post colour, as the result already is), or
        // ($TTYD_REMAKE_EDGE=mul) the result times it; before the bake, so the edge takes the baked shadow too
        const bool mul = rmc::edgeMul();
        const uint8_t* ec = mt.cls.edgeColour;
        GXSetTevKColor(GX_KCOLOR1, mul ? GXColor{ec[0], ec[1], ec[2], 0xFF}
                                       : GXColor{u8(ec[0] * o.post.r / 255), u8(ec[1] * o.post.g / 255),
                                                 u8(ec[2] * o.post.b / 255), 0xFF});
        GXLoadTexObj(edgeMask(), GX_TEXMAP5);
        n += rmc::edgeStages(baseStages + n, mul);
      }
      if (bake != nullptr) {
        GXLoadTexObj(&bake->clampObj, GX_TEXMAP3);
        // the sun's share of the light at full face (luma): the baked shadow darkens that share, the occlusion
        // the rest (the ambient and the probes' bounce light)
        auto luma = [](GXColor c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; };
        const float la = luma(sLitAmb), ls = luma(sLitSun);
        const int sunEighths = la + ls > 0.0f ? int(8.0f * ls / (la + ls) + 0.5f) : 0;
        // (per colour channel by default: the shade keeps the ambient's hue, rmc::bakeStageRgb)
        auto share = [](uint8_t am, uint8_t su) {
          return am + su > 0 ? u8((255 * su + (am + su) / 2) / (am + su)) : u8(0);
        };
        const int nb = rmc::bakeRgbOn()
                           ? rmc::bakeStageRgb(baseStages + n, mt.cls.bakeOcc, mt.cls.bakeShadow,
                                               GXColor{share(sLitAmb.r, sLitSun.r), share(sLitAmb.g, sLitSun.g),
                                                       share(sLitAmb.b, sLitSun.b), 0xFF})
                           : rmc::bakeStage(baseStages + n, mt.cls.bakeOcc, mt.cls.bakeShadow, sunEighths);
        n += nb;
      }
      if (edge) {
        // (the stages after the edge's set TEXCOORD1 to the first UVs: the edge's is the third)
        GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX3, GX_IDENTITY);
      }
      int gens = mulPattern != nullptr || (pattern != nullptr && mt.cls.aurora) ? 6 : bake != nullptr ? 4 : 1;
      gens = edge ? std::max(gens, 2) : gens;
      GXSetNumTexGens(u8(gens));
      GXSetNumTevStages(u8(baseStages + n));
      rmat::baseStages(baseStages + n, gens);
      clsDirty = true;
    } else {
      rmat::baseStages(baseStages, 1);
    }
    if (mt.cls.greenGrey) {
      // tracing-paper leaves: a packed map; white paper shaded by its green, cut by its alpha
      GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_GREEN, GX_CH_GREEN, GX_CH_GREEN, GX_CH_ALPHA);
      GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP2);
      clsDirty = true;
    }
    rmat::shape(m.matAnim.get(), s.mat, it.shape, mv, s.nrm.empty() ? nullptr : s.nrm.data(), s.nrm.size() / 3,
                mt.blend != kOpaque);
    if (mt.cls.kind == rmc::Kind::DecalAdd || mt.cls.kind == rmc::Kind::DecalMul || mt.cls.kind == rmc::Kind::DecalMM) {
      if (mt.cls.kind == rmc::Kind::DecalMM && decay == nullptr && mt.cls.decay) {
        continue; // (its footprint ramp isn't in the model's texture sets: not drawn as a hard-edged sheet)
      }
      if (decay != nullptr) {
        GXLoadTexObj(&decay->obj, GX_TEXMAP5);
      }
      // (its own stages over the drawer's: added, darkening, the baked-shadow map; a shadow darkens the room's sun
      // share only)
      rmc::decalStages(mt.cls, o.post, mt.cls.kind == rmc::Kind::DecalAdd ? 8 : roomSunEighths());
      clsDirty = true;
    }
    int regionsLaid = 0;
    if (regionable(mt)) {
      // the see-through regions it crosses: cut out of it (pass 0), or drawn there alone, blended (pass 1)
      const RegionBox* h[2];
      const int nh = regionHits(s, worldOf(s), h);
      int st = 1, gens = 1;
      rmat::current(st, gens);
      if (nh > 0 && (regionsLaid = regionStages(h, nh, worldOf(s), st, gens, o.regionPass, mt.cls.alphaTest)) > 0) {
        if (o.regionPass == 0) {
          if (!mt.cls.alphaTest) {
            GXSetAlphaCompare(GX_GEQUAL, 250, GX_AOP_AND, GX_ALWAYS, 0); // (only outside every region)
          }
        } else {
          GXSetAlphaCompare(GX_LEQUAL, 252, GX_AOP_AND, GX_ALWAYS, 0); // (only inside one)
          GXSetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
          GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
        }
        lastMat = -1; // (the next shape sets its material's blend again)
        clsDirty = true;
      }
    }
    // the lamps' pools on the room's lit surfaces (poolStages; $TTYD_REMAKE_POOL=0 none, POOLGAIN their strength)
    static const bool poolOn = [] {
      const char* e = envGet("TTYD_REMAKE_POOL");
      return e == nullptr || e[0] != '0';
    }();
    if (poolOn && chanLit && !o.paper && mt.cls.kind == rmc::Kind::Surface && !mt.sky && !mt.cover && !mt.cls.greenGrey &&
        mt.cls.program.rfind("chara", 0) != 0 && (mt.blend == kOpaque || mt.cls.alphaTest) &&
        (rlamp::held() ? rlamp::any() : rlamp::mask() != 0)) {
      Mtx pw;
      if (skinned(s)) {
        PSMTXCopy(place, pw);
      } else {
        Mtx w;
        std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
        PSMTXConcat(place, w, pw);
      }
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      for (int c = 0; c < 8; c++) {
        Vec a = {(c & 1) ? s.hi[0] : s.lo[0], (c & 2) ? s.hi[1] : s.lo[1], (c & 4) ? s.hi[2] : s.lo[2]}, b;
        PSMTXMultVec(pw, &a, &b);
        const float v[3] = {b.x, b.y, b.z};
        for (int k = 0; k < 3; k++) {
          lo[k] = std::min(lo[k], v[k]);
          hi[k] = std::max(hi[k], v[k]);
        }
      }
      rlamp::Pool pools[2];
      int np = rlamp::pools(lo, hi, pools, 2);
      // the second pool's share: none under 0.35 of the first's score, all of it over 0.65, eased between (one colour
      // for both: a weak second lamp would show at the first's strength; a hard cut at 0.5 popped as weights moved).
      // $TTYD_REMAKE_LAMPHOLD=0: the hard cut
      float share2 = np == 2 ? 1.0f : 0.0f; // (one pool: no second share)
      if (np == 2) {
        static const bool hard = [] {
          const char* e = envGet("TTYD_REMAKE_LAMPHOLD");
          return e != nullptr && e[0] == '0';
        }();
        const float ratio = pools[0].score > 0.0f ? pools[1].score / pools[0].score : 0.0f;
        share2 = hard ? (ratio < 0.5f ? 0.0f : 1.0f) : std::clamp((ratio - 0.35f) / 0.3f, 0.0f, 1.0f);
        share2 = share2 * share2 * (3.0f - 2.0f * share2);
        // (held: the two pools' stages stay laid at a share of 0, so the shape's pipeline doesn't change as a torch's
        // share comes and goes; a new pipeline mid-room is skipped while it builds when draws don't wait, a flicker)
        if (share2 <= 0.0f && !rlamp::held()) {
          np = 1;
        }
      }
      if (np > 0) {
        static const float gain = [] {
          const char* e = envGet("TTYD_REMAKE_POOLGAIN");
          return std::clamp(e != nullptr && *e != 0 ? std::strtof(e, nullptr) : 0.6f, 0.0f, 4.0f);
        }();
        // a pool reads in the dark: where the shape's own light is bright, the remake's exposure leaves it faint
        auto luma = [](GXColor c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; };
        const float dark = std::clamp(1.25f - (luma(sLitAmb) + luma(sLitSun)) / 255.0f, 0.25f, 1.0f);
        float c[3] = {0, 0, 0};
        const float wsum = np == 2 ? 1.0f + share2 : 1.0f;
        for (int i = 0; i < np; i++) {
          for (int k = 0; k < 3; k++) {
            c[k] += pools[i].rgb[k] * (i == 1 ? share2 : 1.0f) / wsum;
          }
        }
        const u8 post[3] = {o.post.r, o.post.g, o.post.b};
        // (alpha: the second pool's share, poolStages)
        GXColor col{0, 0, 0, u8(std::clamp(share2, 0.0f, 1.0f) * 255.0f + 0.5f)};
        u8* cp[3] = {&col.r, &col.g, &col.b};
        for (int k = 0; k < 3; k++) {
          *cp[k] = u8(std::clamp(c[k] * gain * dark * float(post[k]) / 255.0f, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
        int st = 1, gens = 1;
        rmat::current(st, gens);
        if (regionsLaid > 0) {
          st += 4 * regionsLaid;
          gens += 2 * regionsLaid;
        }
        // (held: laid at black too, as above: a torch dipping to nothing keeps the shape's stages)
        if (((col.r | col.g | col.b) != 0 || rlamp::held()) &&
            poolStages(pools, np, reinterpret_cast<const float(*)[4]>(pw), st, gens, regionsLaid, col) > 0) {
          clsDirty = true;
        }
      }
    }
    const float* drawPos = s.pos.data();
    const float* drawNrm = s.nrm.data();
    if (skinned(s)) {
      const float *sp = nullptr, *sn = nullptr;
      skin(s, sp, sn);
      drawPos = sp;
      drawNrm = sn;
      GXSetArray(GX_VA_POS, sp, u32(s.pos.size() * 4), 12, true);
      if (desc & kDescNrm) {
        GXSetArray(GX_VA_NRM, sn, u32(s.nrm.size() * 4), 12, true);
      }
    } else {
      GXSetArray(GX_VA_POS, s.pos.data(), u32(s.pos.size() * 4), 12, true);
      if (desc & kDescNrm) {
        GXSetArray(GX_VA_NRM, s.nrm.data(), u32(s.nrm.size() * 4), 12, true);
      }
    }
    if (desc & kDescClr) {
      GXSetArray(GX_VA_CLR0, s.clr.data(), u32(s.clr.size()), 4, false); // (bytes: no swap)
    } else if (desc & kDescGi) {
      GXSetArray(GX_VA_CLR0, s.giClr.data(), u32(s.giClr.size()), 4, false);
    }
    GXSetArray(GX_VA_TEX0, s.uv.data(), u32(s.uv.size() * 4), 8, true);
    if (desc & kDescUv1) {
      GXSetArray(GX_VA_TEX1, s.uv1.data(), u32(s.uv1.size() * 4), 8, true);
    }
    if (desc & kDescUv3) {
      GXSetArray(GX_VA_TEX2, s.uv3.data(), u32(s.uv3.size() * 4), 8, true);
    }
    if (desc & kDescUv2) {
      GXSetArray(GX_VA_TEX3, s.uv2.data(), u32(s.uv2.size() * 4), 8, true);
    }
    if (o.fadePass == 1) {
      // see-through: the result's alpha is the bone's (the post stage's konst alone; an opaque material's own alpha
      // means something else), blended over what's drawn, depth tested, not written
      const GXColor k{o.post.r, o.post.g, o.post.b, (*o.fade)[size_t(s.bone)]};
      GXSetTevKColor(GX_KCOLOR0, k);
      GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
      GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
      GXSetZMode(GX_TRUE, GX_LEQUAL, GX_FALSE);
      GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
      lastMat = -1; // (the next shape sets its material's blend again)
    }
    static const bool noDl = envOn("TTYD_REMAKE_NODL");
    auto drawShape = [&] {
      if (noDl) {
        const size_t n = s.idx.size();
        for (size_t at = 0; at < n; at += 65532) {
          const size_t cnt = std::min<size_t>(65532, n - at);
          GXBegin(GX_TRIANGLES, GX_VTXFMT7, u16(cnt));
          for (size_t k = at; k < at + cnt; k++) {
            const u16 i = u16(s.idx[k]);
            GXPosition1x16(i);
            if (desc & kDescNrm) {
              GXNormal1x16(i);
            }
            if (desc & kDescAnyClr) {
              GXColor1x16(i);
            }
            GXTexCoord1x16(i);
            if (desc & kDescUv1) {
              GXTexCoord1x16(i);
            }
            if (desc & kDescUv3) {
              GXTexCoord1x16(i);
            }
            if (desc & kDescUv2) {
              GXTexCoord1x16(i);
            }
          }
          GXEnd();
        }
      } else {
        GXCallDisplayList(s.dlBuf.data() + s.dlOff, s.dlSize);
        sDlBytes[0] += s.dlSize;
      }
    };
    lightMark(mt, o, rmat::lastEmission());
    drawShape();
    sShapesDrawn++;
    rperf::add(rperf::kDraws, 1);
    rperf::add(rperf::kTris, s.idx.size() / 3);
  }
  if (clsDirty) {
    rmc::restore(baseStages);
  }
  rmat::baseStages(baseStages, 1);
  rmat::end();
  GXSetCullMode(GX_CULL_NONE);
  lightMarkEnd();
}

// --------------------------------------------------------------------------------------- remake models ---

struct AnimAlias {
  const char* gc;
  const char* remake;
};

// a GameCube model file drawn as a remake model (remake_3d_chars.inc)
enum CharFlags : unsigned {
  kPaper = 1,  // a paper character: parts layered, soft edges, unlit, turned with the paper
  kLit = 2,    // an object: the room's light, alpha-tested
  kBattle = 4, // the battle model: "@b" aliases first
  kBackFile = 8, // a GameCube file seen from behind throughout (a_mario_lr, a_mario_wlr: not named "_r")
  kFitHeight = 16, // a lit object sized as a character is (fit x the GameCube height / its own): one drawn in
                   // place of a GameCube model or icon that isn't in mobj units (the star bomb, the field items)
};
struct CharRow {
  const char* gc;     // the GameCube model file (animdrv's file name)
  const char* model;  // the remake model under the folder, without ".bfres.zst" (its "<model>.M" texture set, if
                      // there is one, is read too)
  const char* back;   // the model for animations seen from behind (a name ending in R, not _R), or nullptr
  const char* sizeOf; // the GameCube file of the row whose remake model sets the size (nullptr: this one)
  float gcHeight;     // the GameCube height it is drawn at (0: the GameCube model's own bounds)
  float fit;          // times this (by eye, on stills; $TTYD_REMAKE_MODEL_FIT overrides for tests)
  unsigned flags;
  const AnimAlias* anims; // GameCube animation -> remake animation
  size_t nAnims;
  const char* also;       // a row (GameCube file) whose aliases are tried next (Play as: "a_mario"), or nullptr
  const char* prefix;     // only the file's animations named so ("PTK_": its Paragoombas), or nullptr: the rest
  const char* tex;        // the texture set in the model's folder in place of "<model>.M" ("MAR.L": the L Emblem's
                          // overalls), or nullptr; its model is cached apart from the plain one's
};
#define REMAKE_ANIMS(a) a, sizeof(a) / sizeof(a[0])
#define REMAKE_NO_ANIMS nullptr, 0
// the usual rows: a character from character/pera, its size the GameCube model's own times fit
#define REMAKE_CHAR(gc, code, anims, fit) {gc, "character/pera/" code, nullptr, nullptr, 0.0f, fit, kPaper, REMAKE_ANIMS(anims), nullptr}
#define REMAKE_CHAR_BACK(gc, code, backCode, anims, fit)                                                                {gc, "character/pera/" code, "character/pera/" backCode, nullptr, 0.0f, fit, kPaper, REMAKE_ANIMS(anims), nullptr}
#define REMAKE_CHAR_AS(gc, code, backCode, anims, fit, alsoGc)                                                          {gc, "character/pera/" code, backCode, nullptr, 0.0f, fit, kPaper, REMAKE_ANIMS(anims), alsoGc}
#define REMAKE_PC(code) "character/pera/" code
// an object (mobj/, gobj/): lit, its size the GameCube object's
// one of several characters a GameCube file holds, by its animations' prefix (c_kuribo: KUR_ Goomba, PTK_ Paragoomba)
#define REMAKE_CHAR_PRE(gc, pre, code, anims, fit)                                                                    {gc, "character/pera/" code, nullptr, nullptr, 0.0f, fit, kPaper, REMAKE_ANIMS(anims), nullptr, pre}
#define REMAKE_CHAR_PRE_BACK(gc, pre, code, backCode, anims, fit)                                                     {gc, "character/pera/" code, "character/pera/" backCode, nullptr, 0.0f, fit, kPaper, REMAKE_ANIMS(anims), nullptr, pre}
#define REMAKE_OBJ(gc, path, fit) {gc, path, nullptr, nullptr, 0.0f, fit, kLit, REMAKE_NO_ANIMS, nullptr}
#include "../../src/common/remake_3d_chars.inc"
#undef REMAKE_ANIMS
#undef REMAKE_NO_ANIMS

// a map object row's extras (remake_3d_objs.inc, pass 3): its colour variant, bones shown or hidden, a lift, a second
// model at its place
struct ObjExtra {
  const char* gc;
  const char* variant; // a colour-pattern word in lower case ("red"), "own" (the material's own albedo), or nullptr
  const char* only;    // ','-separated bones drawn with what hangs from them (the rest hidden), or nullptr
  const char* hide;    // ','-separated bones hidden with what hangs from them, or nullptr
  float dy;            // moved up, in the remake model's units
  const char* with;    // a second model drawn still at the same place ("mobj/kpa/<model>"), or nullptr
};
const ObjExtra kObjExtras[] = {
#define REMAKE_OBJ_PASS 3
#include "../../src/common/remake_3d_objs.inc"
#undef REMAKE_OBJ_PASS
};
const ObjExtra* objExtra(const char* gc) {
  for (const ObjExtra& x : kObjExtras) {
    if (std::strcmp(x.gc, gc) == 0) {
      return &x;
    }
  }
  return nullptr;
}
bool nameInList(const std::string& name, const char* list) {
  list = rtNameOf(list);
  for (const char* t = list; t != nullptr && *t != '\0';) {
    const char* c = std::strchr(t, ',');
    const size_t n = c != nullptr ? size_t(c - t) : std::strlen(t);
    if (name.size() == n && name.compare(0, n, t, n) == 0) {
      return true;
    }
    t = c != nullptr ? c + 1 : "";
  }
  return false;
}

// the name's kind's stand-in (<who>_<letter>_...: the letter after the first '_'), when the table hasn't the name
const char* kindStandIn(const char* gc) {
  const char* u = std::strchr(gc, '_');
  const char k = u != nullptr && u[1] != '\0' ? u[1] : 'S';
  switch (k) {
  case 'W': return "#h83f8958fca94a795";
  case 'R': return "#h7e2726eb49dfb9fd";
  case 'J': return "N_JumpA1";
  case 'H': return "#hfe9e1404c0ac6500";
  case 'D': return "#h4beebfd0860d9b79";
  case 'I': return "#h6d2446296d90eb43";
  case 'N': return "#h7bffb49cf9be6499";
  default: return "N_WaitA1";
  }
}

// models by file (loaded on first draw, freed when a room passes without drawing them)
std::unordered_map<std::string, std::unique_ptr<Model>> sModels;
std::unordered_map<std::string, bool> sModelMissing;
unsigned sRoomGen = 1;
bool sInBattle = false;
// the pose being drawn (portRemake3dCharInstance; -1 none): its cross-fade apart from others of its file
int sCharInst = -1;
// a Bros. Attack or duo move under way (portRemake3dHoldModels): each file's model (remake or not) as first drawn in it
bool sHold = false;
std::unordered_map<std::string, bool> sHeld;
// the retarget's query (portRemake3dSetRetargetCovers): on by default; with $TTYD_REMAKE_RETARGET=0 the query
// itself answers 0 (portRemakeRetargetCovers asks rtgt::on())
int (*sRetargetCovers)(const char* file, const char* anim) = nullptr;
bool retargetCovers(const char* file, const char* anim) {
  return sRetargetCovers != nullptr && sRetargetCovers(file, anim) != 0;
}

bool settingOn(const char* lab, const char* key) {
  static int* models = portSettingsDeclare("remake_models_on", 1, 0, 1);
  static int* maps = portSettingsDeclare("remake_maps_on", 1, 0, 1);
  const int* v = std::strcmp(key, "remake_models_on") == 0 ? models : maps;
  return portLabOn(lab) && v != nullptr && *v != 0;
}
// chosen: the player's settings (or the tests' env); on: chosen and not held off by the live toggle
// (port/include/port/remake_toggle.h). Loads go by chosen, so a flip back shows the remake on the next frame;
// draws go by on.
// (the tests' "0" wins over the setting: a GameCube control row, TTYD_REMAKE_MAPS=0 TTYD_REMAKE_MODELS=0, drew the
// remake once the settings defaulted on: r60_o18a's G*g rows matched the remake rows pixel for pixel)
bool envOff(const char* k) {
  const char* v = envGet(k);
  return v != nullptr && v[0] == '0';
}
// (the tests' variables read once: these are asked for every map object and model drawn, and a getenv each time
// was a quarter of the game thread's frame with the remake look on)
bool modelsChosen() {
  static const bool off = envOff("TTYD_REMAKE_MODELS"), on = envOn("TTYD_REMAKE_MODELS");
  return !off && (on || settingOn("remake_models", "remake_models_on"));
}
bool mapsChosen() {
  // (Remake rooms stashed in 0.6.0, labs.h PORT_REMAKE_ROOMS: never, $TTYD_REMAKE_MAPS=1 too)
  static const bool off = envOff("TTYD_REMAKE_MAPS") || portLabStashed("remake_maps") != 0,
                    on = envOn("TTYD_REMAKE_MAPS");
  return !off && (on || settingOn("remake_maps", "remake_maps_on"));
}
// (on = chosen, a remake folder linked and not held: the settings are on by default, and with no folder there is
// nothing of the remake's to draw, so no GameCube-look behaviour may change for them: the file select's curtain,
// the partners' battle jump, the effects, Curtain Call's heights, the phone's resolution all keyed on these)
bool modelsOn() { return modelsChosen() && !portRemakeLookHeld() && !root().empty(); }
bool mapsOn() { return mapsChosen() && !portRemakeLookHeld() && !root().empty(); }

// a remake model by its path under the folder ("character/pera/MAR"), its texture sets ';'-separated (missing
// ones skipped)
Model* modelFor(const std::string& path0, const char* tex, bool wrap) {
  const char* const named = rtNameOf(path0.c_str()); // (the rows' keys made names: a copy only when one changed)
  const std::string resolved = named != path0.c_str() ? std::string(named) : std::string();
  const std::string& path = named != path0.c_str() ? resolved : path0;
  tex = rtNameOf(tex);
  auto it = sModels.find(path);
  if (it != sModels.end()) {
    it->second->lastUse = sRoomGen;
    return it->second.get();
  }
  if (sModelMissing.count(path) != 0) {
    return nullptr;
  }
  const std::string& r = root();
  if (r.empty()) {
    sModelMissing[path] = true;
    return nullptr;
  }
  // "path#RRGGBB": a grass tuft with its colour key painted (a model of its own, as its texture differs); "#" then
  // "F" = the keyed triangles drawn last (a flower's petals, over the green layer they lie on), else first (plain
  // grass: the keyed layer under its green twin)
  const size_t hash = path.find('#');
  // "path@SET": the same model with another texture set (rowModel: an Emblem Mario), cached under its own key
  const size_t at = path.find('@');
  const std::string file = path.substr(0, std::min(hash, at));
  if (const char* e = envGet("TTYD_REMAKE_GRASSKEY"); e != nullptr && e[0] == '0' && hash != std::string::npos) {
    return modelFor(file, tex, wrap); // tests: the atlas as it is (cyan)
  }
  std::vector<fs::path> sets;
  for (const char* t = tex; t != nullptr && *t != '\0';) {
    const char* e = std::strchr(t, ';');
    const std::string one = e != nullptr ? std::string(t, size_t(e - t)) : std::string(t);
    sets.push_back(fs::path(r) / (one + ".bntx.zst"));
    t = e != nullptr ? e + 1 : "";
  }
  const auto loadT0 = std::chrono::steady_clock::now();
  auto m = loadModel(fs::path(r) / (file + ".bfres.zst"), sets, wrap);
  if (!m) {
    sModelMissing[path] = true;
    RLOG("missing: %s.bfres.zst (the GameCube model is drawn instead)", RK(file));
    return nullptr;
  }
  if (hash != std::string::npos && hash + 7 <= path.size()) {
    const unsigned long c = std::strtoul(path.substr(hash + 1, 6).c_str(), nullptr, 16);
    m->keyed = true;
    m->key[0] = uint8_t(c >> 16);
    m->key[1] = uint8_t(c >> 8);
    m->key[2] = uint8_t(c);
    // every tuft is two coincident layers, one sampling the key square (A1 44 of 84 triangles, A4 85 of 460: its
    // petal rings): the order picks the one shown (LEQUAL: the later wins at equal depth)
    const bool last = path.size() > hash + 7 && path[hash + 7] == 'F';
    for (Shape& s : m->shapes) {
      if (s.uv.empty()) {
        continue;
      }
      std::vector<uint32_t> keyTris, rest;
      for (size_t i = 0; i + 2 < s.idx.size(); i += 3) {
        bool k = true;
        for (size_t c3 = 0; c3 < 3 && k; c3++) {
          const size_t v = s.idx[i + c3];
          k = v * 2 + 1 < s.uv.size() && keyUv(s.uv[v * 2], s.uv[v * 2 + 1]);
        }
        (k ? keyTris : rest).insert((k ? keyTris : rest).end(), &s.idx[i], &s.idx[i] + 3);
      }
      s.idx = last ? rest : keyTris;
      s.idx.insert(s.idx.end(), last ? keyTris.begin() : rest.begin(), last ? keyTris.end() : rest.end());
    }
  }
  m->lastUse = sRoomGen;
  prewarm(*m); // (its textures now, with the colour key set: not as each shape first shows)
  rperf::add(rperf::kModelLoads, 1);
  rperf::modelTime(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - loadT0).count(),
                   file.c_str());
  Model* p = m.get();
  sModels[path] = std::move(m);
  return p;
}

// a room changed: models no room drew since the last change are freed
void modelsRoomChanged() {
  // the old room's objects (map models: wrap) go now, before the next room's load, as do characters no room drew
  // since the last change: the old set and the new one never stand together (an iPhone was killed at every room
  // change, the next set loading over the last). The shared area sets stay a little (sBntxKeep), as the next room
  // of the same area reads them again. GX first catches up (AuroraGXSync, as the game's own draw sync before a
  // teardown): Aurora's thread reads texture bytes from these models as it goes.
  // (none freed while the live toggle holds the GameCube look: they weren't drawn, and a flip back shows them at
  // once; the first room change after it frees the ones still unused)
  static const bool keepObjects = envOn("TTYD_REMAKE_KEEPOBJECTS"); // (tests: the old way)
  sBntxKeep.clear();
  for (auto& [path, w] : sBntxFiles) {
    if (path.find("common") != std::string::npos || path.find("gobj") != std::string::npos) {
      if (auto raw = w.lock()) {
        sBntxKeep.push_back(raw);
      }
    }
  }
  sBntxKeepFrames = 180;
  bool synced = false;
  for (auto it = sModels.begin(); it != sModels.end() && !portRemakeLookHeld();) {
    if (it->second->lastUse < sRoomGen || (it->second->wrap && !keepObjects)) {
      if (!synced) {
        AuroraGXSync();
        synced = true;
      }
      RLOG("freed %s", it->second->file.c_str());
      feetForget();
      it = sModels.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = sTexShared.begin(); it != sTexShared.end();) {
    it = it->second.expired() ? sTexShared.erase(it) : std::next(it);
  }
  for (auto it = sBntxFiles.begin(); it != sBntxFiles.end();) {
    it = it->second.expired() ? sBntxFiles.erase(it) : std::next(it);
  }
  sRoomGen++;
}

// the row for a GameCube file (and the animation playing: a row with its prefix first, then the file's own)
const CharRow* charRow(const char* file, const char* anim = nullptr) {
  static std::unordered_map<std::string, const CharRow*> byFile;
  if (byFile.empty()) {
    for (const CharRow& c : kRemakeChars) {
      byFile.emplace(c.prefix != nullptr ? std::string(c.gc) + "|" + c.prefix : std::string(c.gc), &c);
    }
  }
  if (anim != nullptr) {
    // a row for this very animation first (a "prefix" that is a whole name: d_mario's W_2 is Goombella's 8-bit
    // walk, its W_1 Mario's: one GameCube file, a remake model per character)
    auto exact = byFile.find(std::string(file) + "|" + anim);
    if (exact != byFile.end()) {
      return exact->second;
    }
    if (const char* u = std::strchr(anim, '_')) {
      auto it = byFile.find(std::string(file) + "|" + std::string(anim, size_t(u - anim) + 1));
      if (it != byFile.end()) {
        return it->second;
      }
    }
  }
  auto it = byFile.find(file);
  if (it == byFile.end()) {
    return nullptr;
  }
  // a map object (blocks, switches, pipes, chests: the mobj rows, not the battle items' mobj/battle) belongs with the
  // rooms (Remake rooms: remake_look.cpp): with the rooms off the GameCube's draws on the GameCube room
  // (Remake rooms' Objects: portRemakeLookPart; $TTYD_REMAKE_MAPS=1, the tests' rooms without the setting, as before)
  const std::string_view model = it->second->model;
  static const bool mapsForced = envOn("TTYD_REMAKE_MAPS") && !envOff("TTYD_REMAKE_MAPS") &&
                                 portLabStashed("remake_maps") == 0;
  if (model.rfind("mobj/", 0) == 0 && model.rfind("mobj/battle/", 0) != 0 &&
      !(mapsForced || portRemakeLookPart(PORT_RM_OBJECTS) != 0)) {
    return nullptr;
  }
  return it->second;
}

// an object row's texture sets (kLit rows and their extra models): the ones a placed object takes (the room area's
// common set, gobj, common/default), plus the set of an area's own mobj folder ("mobj/kpa/<model>" reads
// common/kpa). Empty with $TTYD_REMAKE_ROWSETS=0 (no sets: the old way)
std::string objectRowSets(const std::string& model) {
  static const bool off = envOff("TTYD_REMAKE_ROWSETS");
  if (off) {
    return std::string();
  }
  const std::string area = sRoomName.substr(0, sRoomName.find('_'));
  std::string sets = "graphics/textures/common/" + area;
  if (model.rfind("mobj/", 0) == 0) {
    const size_t e = model.find('/', 5);
    const std::string folder = e == std::string::npos ? std::string() : model.substr(5, e - 5);
    if (folder.size() == 3 && folder != area) {
      sets += ";graphics/textures/common/" + folder;
    }
  }
  return sets + ";graphics/textures/gobj;graphics/textures/common/default";
}

// a row's front or back model, with its texture sets ("<model>.M"; the back one's, then the front's). A row's own
// set (c.tex: "MAR.L") goes first and keys the model apart ("character/pera/MAR@MAR.L"), so Emblem Mario and plain
// Mario can both be loaded (the Start menu's preview beside the field)
Model* rowModel(const CharRow& c, bool back) {
  const size_t n = std::strlen(c.gc);
  back = back || (c.flags & kBackFile) != 0 ||
         (n > 2 && std::strcmp(c.gc + n - 2, "_r") == 0); // a back file (a_mario_r): from behind throughout
  std::string own, key;
  if (c.tex != nullptr) {
    const char* slash = std::strrchr(c.model, '/');
    own = (slash != nullptr ? std::string(c.model, size_t(slash - c.model) + 1) : std::string()) + c.tex + ";";
    key = std::string("@") + c.tex;
  }
  // the shared sets after a row's own (missing-texture class, as the swap rows in swapsDraw): a character's decals
  // read the shared decay ramp from common/default (15 models: their footprints went undrawn), and
  // an object row (kLit) had no sets at all, so a shape whose colour lives in the area's set drew nothing (kpa's
  // step pipes' bodies) and the treasure box, switch and block decals lost their footprint.
  // An object row with no set of its own takes the sets a placed object takes, under the same key (one model for
  // both: whichever loaded first used to decide). $TTYD_REMAKE_ROWSETS=0: as before
  static const bool rowSetsOff = envOff("TTYD_REMAKE_ROWSETS");
  const std::string shared = rowSetsOff ? std::string() : std::string(";graphics/textures/common/default");
  if (back && c.back != nullptr) {
    const std::string sets = own + c.back + ".M;" + c.model + ".M" + shared;
    if (Model* m = modelFor(c.back + key, sets.c_str(), false)) {
      return m;
    }
  }
  if ((c.flags & kLit) != 0) {
    const std::string sets = c.tex == nullptr ? objectRowSets(c.model) : std::string();
    return modelFor(c.model + key, sets.c_str(), true);
  }
  const std::string set = own + c.model + ".M" + shared;
  return modelFor(c.model + key, set.c_str(), false);
}

bool backAnim(const char* n) {
  const size_t k = std::strlen(n);
  return k > 4 && n[k - 1] == 'R' && n[k - 2] != '_';
}

const Anim* animNamed(Model& m, const char* name) {
  auto it = m.animByName.find(rtNameOf(name));
  return it == m.animByName.end() ? nullptr : &m.anims[size_t(it->second)];
}

/* The remake's own animation aliases, read at run time from the player's remake files (port/remake_models.h: every
 * model entry's states -> faces -> groups -> aliases, cached in the user folder; nothing of it is shipped), keyed by
 * the group's model file and the GameCube name, every row's clip kept in the tables' order, so a clip the
 * model lacks falls to the next as the committed tables do. Built once, on first use. Empty without remake files or
 * Zstandard (headless): the committed tables alone, as before.
 *   byContext: the non-battle families' rows as the plain name, the battle family's as "name@b" and, where no
 *     non-battle row has that name, as the plain name too;
 *   field / battle: the non-battle families' rows / the battle family's, by the plain name;
 *   part: the battle family's by the group's key, which is a GameCube file ("c_buki1": Cortez's sword, the battle
 *     unit part that model draws), then the plain name. */
using RtNameMap = std::unordered_map<std::string, std::vector<const char*>>; // name -> clips
using RtAliasMap = std::unordered_map<std::string, RtNameMap>;                 // file -> name -> clips
struct RtAliasSets {
  RtAliasMap byContext, field, battle;
  std::unordered_map<std::string, RtAliasMap> part; // file -> GameCube file -> name -> clips (RtAliasMap's shape)
};
const RtAliasSets& rtAliasSets() {
  static const RtAliasSets sets = [] {
    RtAliasSets out;
    // the models' folder (root(): $TTYD_REMAKE_ROOT or the picked music folder's romfs), else the reader's own
    const int n = rtModelsLoad(root().empty() ? nullptr : root().c_str(), portPracticeUserDir());
    std::set<std::pair<std::string, std::string>> plainNb;
    for (int pass = 0; pass < 3; pass++) { // non-battle plain, battle "@b", battle plain where non-battle has none
      for (int i = 0; i < n; i++) {
        const RtModelAlias* a = rtModelAliasAt(i);
        if (a == nullptr || a->file == nullptr || a->from == nullptr || a->to == nullptr) {
          continue;
        }
        const bool bt = std::strcmp(a->family, "battle") == 0;
        if (pass == 0 && !bt) {
          out.byContext[a->file][a->from].push_back(a->to);
          out.field[a->file][a->from].push_back(a->to);
          plainNb.emplace(a->file, a->from);
        } else if (pass == 1 && bt) {
          out.byContext[a->file][std::string(a->from) + "@b"].push_back(a->to);
          out.battle[a->file][a->from].push_back(a->to);
          if (a->key != nullptr) {
            out.part[a->file][a->key][a->from].push_back(a->to);
          }
        } else if (pass == 2 && bt && plainNb.count({a->file, a->from}) == 0) {
          out.byContext[a->file][a->from].push_back(a->to);
        }
      }
    }
    RLOG("anim aliases: %d from the remake's model tables, %zu model files", n, out.byContext.size());
    return out;
  }();
  return sets;
}

// the clips of `map` under file and name, or nullptr
const std::vector<const char*>* rtFind(const RtAliasMap& map, const std::string& file, const std::string& name) {
  auto f = map.find(file);
  if (f == map.end()) {
    return nullptr;
  }
  auto r = f->second.find(name);
  return r == f->second.end() ? nullptr : &r->second;
}

std::string rtBaseName(const std::string& k) {
  const size_t at = k.find('@');
  return at == std::string::npos ? k : k.substr(0, at);
}

/* A table's rule rows (our side only, never a remake name): {"@part", "<GameCube file>"}: the remake's battle group
 * keyed by that file is the table's part (Cortez's second form, c_korutesu2, plays c_korutesu1's); {"@field",
 * "battle"}: outside battle too the part's clips come first (Cortez's and Kammy's battle models in a cutscene). */
const char* tableRule(const CharRow& t, const char* name) {
  for (size_t i = 0; i < t.nAnims; i++) {
    if (std::strcmp(t.anims[i].gc, name) == 0) {
      return t.anims[i].remake;
    }
  }
  return nullptr;
}

// the first row drawing with this row's table (one table for every Yoshi colour or Vivian's enemy model: the
// remake's aliases are the first row's model's, YOSB, VVA); the row itself without a table
const CharRow& tableHome(const CharRow& t) {
  if (t.nAnims == 0) {
    return t;
  }
  for (const CharRow& c : kRemakeChars) {
    // (the same count too: a table left with no rows of its own is a zero-length array at its neighbour's address,
    // and Bobbery's empty one took Peach's table home: every Peach pick by Bobbery's aliases, none found)
    if (c.anims == t.anims && c.nAnims == t.nAnims) {
      return c;
    }
  }
  return t;
}

// a remake model drawn by rows with different tables (Cortez's or Kammy's sub-parts, a shell and its rider): the
// file's aliases are the whole model's, so such rows take the part's (rtAliasesFor)
bool sharedModel(const CharRow& t) {
  static const std::set<std::string> sharedModels = [] {
    std::map<std::string, std::set<const AnimAlias*>> tables;
    for (const CharRow& c : kRemakeChars) {
      if (c.nAnims != 0) {
        tables[c.model].insert(c.anims);
      }
    }
    std::set<std::string> out;
    for (const auto& [model, ts] : tables) {
      if (ts.size() > 1) {
        out.insert(model);
      }
    }
    return out;
  }();
  return sharedModels.count(t.model) != 0;
}

std::string modelFileOf(const CharRow& t) {
  const char* model = rtNameOf(t.model);
  const char* slash = std::strrchr(model, '/');
  return slash != nullptr ? slash + 1 : model;
}

/* The part of a sub-part row's model: the table's "@part", else the row's own GameCube file when the remake's battle
 * family has a group keyed by it, else the first such file among the rows drawing with the same table (c_karon's
 * table is c_karon_h's too: the field Dull Bones play the battle one's group); nullptr: none */
const RtNameMap* rtPartOf(const CharRow& t, const std::string& file) {
  const auto& parts = rtAliasSets().part;
  auto f = parts.find(file);
  if (f == parts.end()) {
    return nullptr;
  }
  auto keyed = [&](const char* gc) -> const RtNameMap* {
    auto p = f->second.find(gc);
    return p == f->second.end() ? nullptr : &p->second;
  };
  if (const char* pk = tableRule(t, "@part")) {
    return keyed(pk);
  }
  if (const RtNameMap* p = keyed(t.gc)) {
    return p;
  }
  for (const CharRow& c : kRemakeChars) {
    if (c.anims == t.anims && c.nAnims != 0) {
      if (const RtNameMap* p = keyed(c.gc)) {
        return p;
      }
    }
  }
  return nullptr;
}

void appendClips(std::vector<const char*>& out, const std::vector<const char*>* v) {
  if (v != nullptr) {
    out.insert(out.end(), v->begin(), v->end());
  }
}

/* The run-time aliases of a row for a key ("M_W_1" or "M_W_1@b"), in the order they are tried: the remake's own
 * pairs for the table's model file (tableHome), by context; a sub-part's model (sharedModel) its part's battle
 * clips in battle, and outside battle the field families' then the part's ("@field battle": the part's first).
 * Empty: none (objects keep their resting state: no alias table) */
std::vector<const char*> rtAliasesFor(const CharRow& t, const std::string& k) {
  std::vector<const char*> out;
  if ((t.flags & kPaper) == 0) {
    return out;
  }
  const CharRow& home = tableHome(t);
  const std::string file = modelFileOf(home);
  const RtAliasSets& sets = rtAliasSets();
  if (!sharedModel(home)) {
    appendClips(out, rtFind(sets.byContext, file, k));
    return out;
  }
  const std::string name = rtBaseName(k);
  const RtNameMap* part = rtPartOf(t, file);
  const std::vector<const char*>* own = nullptr;
  if (part != nullptr) {
    auto p = part->find(name);
    own = p == part->end() ? nullptr : &p->second;
  }
  if (k.size() > 2 && k.compare(k.size() - 2, 2, "@b") == 0) {
    appendClips(out, own);
    return out;
  }
  const char* fieldRule = tableRule(t, "@field");
  const bool partFirst = fieldRule != nullptr && std::strcmp(fieldRule, "battle") == 0;
  if (partFirst) {
    appendClips(out, own);
  }
  appendClips(out, rtFind(sets.field, file, name));
  if (!partFirst) {
    appendClips(out, own);
  }
  return out;
}

/* A committed row's rule for one of the remake's own aliases, by our side only: "=" [FILE] ["/b" | "/f" [N]], the
 * remake's alias for the row's own GameCube name g (without "@b") in model file FILE (default: the table's), by
 * context (as rtAliasesFor; another FILE: its plain or "@b" pairs as g says), or from the battle (/b) or field (/f)
 * families only, N: the N-th distinct clip of those (0 first). No remake name is committed: the rows that keep a
 * pick the run-time rule would not make say how to find it (Bowser's battle stand takes Mario's field one,
 * "=MAR/f"; Mario's hammer moves the hammer file's, "=<file>"). */
std::vector<const char*> rtAliasToken(const CharRow& t, const char* g, const char* tok) {
  std::vector<const char*> out;
  std::string body = rtNameOf(tok) + 1;
  char fam = 0;
  int nth = -1;
  const size_t slash = body.find('/');
  if (slash != std::string::npos) {
    fam = slash + 1 < body.size() ? body[slash + 1] : 0;
    if (slash + 2 < body.size()) {
      nth = std::atoi(body.c_str() + slash + 2);
    }
    body.resize(slash);
  }
  const std::string own = modelFileOf(tableHome(t));
  const std::string file = body.empty() ? own : body;
  const RtAliasSets& sets = rtAliasSets();
  if (fam == 'b' || fam == 'f') {
    const std::vector<const char*>* v = rtFind(fam == 'b' ? sets.battle : sets.field, file, rtBaseName(g));
    std::vector<const char*> distinct;
    if (v != nullptr) {
      for (const char* c : *v) {
        if (std::find_if(distinct.begin(), distinct.end(), [&](const char* d) { return std::strcmp(c, d) == 0; }) ==
            distinct.end()) {
          distinct.push_back(c);
        }
      }
    }
    if (nth < 0) {
      return distinct;
    }
    if (size_t(nth) < distinct.size()) {
      out.push_back(distinct[size_t(nth)]);
    }
    return out;
  }
  if (file == own) {
    return rtAliasesFor(t, g);
  }
  appendClips(out, rtFind(sets.byContext, file, g));
  return out;
}

// whether a row's committed table has a GameCube name (with or without "@b"): then it alone answers for that name
// (our own rows, and the rule rows beside them in their order); the "@" rule rows are no names
bool tableHasName(const CharRow& t, const std::string& k) {
  const size_t at = k.find('@');
  const size_t n = at == std::string::npos ? k.size() : at;
  for (size_t i = 0; i < t.nAnims; i++) {
    const char* g = t.anims[i].gc;
    if (g[0] != '@' && std::strncmp(g, k.c_str(), n) == 0 && (g[n] == '\0' || g[n] == '@')) {
      return true;
    }
  }
  return false;
}

const PortRecipe* pickRecipeOf(const char* gc);

// the remake animation for the GameCube one, in battle or not (and how it was found, for the log)
const Anim* pickAnimFor(Model& m, const CharRow& c, const char* gc, bool battle, const char** how) {
  gc = rtNameOf(gc); // (a remake battle pose table's own names: "*" + an alias, or a clip)
  std::string key = battle ? std::string(gc) + "@b" : std::string(gc);
  auto cached = m.animPick.find(key);
  if (cached != m.animPick.end()) {
    *how = cached->second.second;
    return cached->second.first;
  }
  const Anim* a = nullptr;
  *how = "table";
  const CharRow* also = c.also != nullptr ? charRow(c.also) : nullptr;
  // a row's own: its committed rows for k, else (no committed row of that name) the remake's aliases of its model
  auto byRow = [&](const CharRow& t, const std::string& k) -> const Anim* {
    for (size_t i = 0; i < t.nAnims; i++) {
      if (k != t.anims[i].gc) {
        continue;
      }
      if (t.anims[i].remake[0] != '=') {
        if (const Anim* f = animNamed(m, t.anims[i].remake)) {
          return f;
        }
        continue;
      }
      for (const char* to : rtAliasToken(t, t.anims[i].gc, t.anims[i].remake)) { // a rule row: by our side only
        if (const Anim* f = animNamed(m, to)) {
          return f;
        }
      }
    }
    if (!tableHasName(t, k)) {
      for (const char* to : rtAliasesFor(t, k)) {
        if (const Anim* f = animNamed(m, to)) {
          return f;
        }
      }
    }
    return nullptr;
  };
  // a recipe-made Play-as pick (Goombella, Yoshi, Vivian on their remake models): Mario's name -> the recipe's
  // "from" (the partner's own disc animation) -> the partner row's (c.also) clip for it: its battle row first for a
  // battle-only "M_X@b", then plain, then a back "PKR_W_1R" as "PKR_W_1" (tools/port/gen_remake_pick_anims.py's
  // rule, now at run time: the partner's remake rows are read from the player's files)
  const PortRecipe* recipe = also != nullptr ? pickRecipeOf(c.gc) : nullptr;
  auto byRecipe = [&](const std::string& k) -> const Anim* {
    for (int i = 0; i < recipe->nAnims; i++) {
      const PortRecipeAnim& s = recipe->anims[i];
      if (k != s.name || s.from == nullptr) {
        continue;
      }
      const std::string src = s.from;
      const size_t n = k.size();
      std::vector<std::string> keys;
      if (n > 2 && k.compare(n - 2, 2, "@b") == 0) {
        keys.push_back(src + "@b");
      }
      keys.push_back(src);
      if (src.size() > 1 && src.back() == 'R' && src[src.size() - 2] != '_') {
        keys.push_back(src.substr(0, src.size() - 1));
      }
      for (const std::string& key : keys) {
        if (const Anim* f = byRow(*also, key)) {
          return f;
        }
      }
      return nullptr; // the first step of that name only, as the generated table had one row per name
    }
    return nullptr;
  };
  auto byTable = [&](const std::string& k) -> const Anim* {
    if (const Anim* f = recipe != nullptr ? byRecipe(k) : byRow(c, k)) {
      return f;
    }
    return also != nullptr ? byRow(*also, k) : nullptr;
  };
  if (battle) {
    a = byTable(key);
  }
  if (a == nullptr) {
    a = byTable(gc);
  }
  if (a == nullptr) {
    std::string bare = gc;
    if (bare.size() > 1 && bare.back() == 'R' && bare[bare.size() - 2] != '_') {
      bare.pop_back(); // a back model's "M_W_1R" is the front's "M_W_1"
      a = byTable(bare);
    }
  }
  if (a == nullptr && (gc[0] == '*' || (gc[0] == 'N' && gc[1] == '_' && gc[2] >= 'A' && gc[2] <= 'Z'))) {
    // one of the remake's own names (a remake battle pose table's: animdrv.c's remake-only names) no table or alias
    // answers: the model's clip of that name ("*<name>" is the model tables' alias, else its clip <name>)
    if ((a = animNamed(m, gc[0] == '*' ? gc + 1 : gc)) != nullptr) {
      *how = "own";
    }
  }
  if (a == nullptr) {
    *how = "kind";
    a = animNamed(m, kindStandIn(gc));
    if (a == nullptr) {
      a = animNamed(m, "N_WaitA1");
    }
    if (a == nullptr) {
      a = animNamed(m, "C1"); // an object's resting state
    }
    if (a == nullptr && !m.anims.empty()) {
      a = &m.anims[0];
    }
  }
  m.animPick[key] = {a, *how};
  return a;
}

const Anim* pickAnim(Model& m, const CharRow& c, const char* gc, const char** how) {
  return pickAnimFor(m, c, gc, (c.flags & kBattle) != 0 || sInBattle, how);
}

// Mario's animations (field, then battle: anim_parity.py cnames), every one a Play-as pick can play
const struct {
  const char* name;
  int battle;
} kMarioAnimNames[] = {
#include "../../src/common/play_as_mario_anims.inc"
};

/* Whether a Play-as row (one with "also": Luigi, Peach, Bowser, Brothers Luigi and the Bros. Attacks on
 * c_luigi_pc, the recipe picks) draws its remake model at all: only when every one of Mario's animations has a real
 * or mapped remake clip on it. Otherwise the GameCube model plays every move for the whole session, so a pick never
 * flips models mid-move (REMAKE_MODES_AUDIT.md gap 5). Decided once per row and logged once, tagged "rowcover".
 * M_H_12 (Hammer Throw's flight) is never drawn as the pick (luigi_pc.c thrownDraw), so it doesn't count. */
std::unordered_map<const CharRow*, bool> sRowCovered; // (namesRetry forgets it when the names arrive)
bool rowCovered(const CharRow& c) {
  auto& decided = sRowCovered;
  auto it = decided.find(&c);
  if (it != decided.end()) {
    return it->second;
  }
  int missing = 0, total = 0;
  std::string names;
  bool model = true;
  for (const auto& n : kMarioAnimNames) {
    if (std::strcmp(n.name, "M_H_12") == 0) {
      continue;
    }
    total++;
    Model* m = rowModel(c, backAnim(n.name));
    if (m == nullptr) {
      model = false;
      break;
    }
    const char* how = "";
    pickAnimFor(*m, c, n.name, n.battle != 0 || (c.flags & kBattle) != 0, &how);
    if (std::strcmp(how, "kind") == 0 && !retargetCovers(c.gc, n.name)) {
      missing++;
      if (missing <= 12) {
        names += std::string(" ") + n.name + (n.battle ? "@b" : "");
      }
    }
  }
  const bool ok = model && missing == 0;
  decided[&c] = ok;
  if (!model) {
    RLOG("rowcover %s: GameCube model all session (no remake model %s)", c.gc, c.model);
  } else if (ok) {
    RLOG("rowcover %s: remake model %s, all %d of Mario's animations have a remake clip", c.gc, c.model, total);
  } else {
    RLOG("rowcover %s: GameCube model all session; %d of Mario's %d animations have no remake clip on %s:%s%s", c.gc,
         missing, total, c.model, names.c_str(), missing > 12 ? " ..." : "");
  }
  return ok;
}

/* $TTYD_REMAKE_ANIM_DUMP=1 (tests): once, every one of Mario's animations as his own rows pick it (a_mario, from
 * behind a_mario_r, in battle b_mario), one "[remake3d] mariopick" line each with how it was found. A "kind" pick
 * the retarget doesn't pose is a move the GameCube model plays mid-walk (gcMove): a model flip on screen. */
void marioPickDump() {
  static bool done = false;
  if (done || !envOn("TTYD_REMAKE_ANIM_DUMP")) {
    return;
  }
  done = true;
  int flips = 0;
  for (const auto& n : kMarioAnimNames) {
    const char* file = n.battle ? "b_mario" : backAnim(n.name) ? "a_mario_r" : "a_mario";
    const CharRow* c = charRow(file);
    Model* m = c != nullptr ? rowModel(*c, backAnim(n.name)) : nullptr;
    if (m == nullptr) {
      RLOG("mariopick %s %s: no model", file, n.name);
      continue;
    }
    const char* how = "";
    const Anim* a = pickAnimFor(*m, *c, n.name, n.battle != 0, &how);
    const bool rt = retargetCovers(file, n.name);
    const bool flip = std::strcmp(how, "kind") == 0 && !rt;
    flips += flip ? 1 : 0;
    RLOG("mariopick %s %s -> %s %s (%s%s)%s", file, n.name, m->file.c_str(), a != nullptr ? a->name.c_str() : "-", how,
         rt ? ", retarget" : "", flip ? " FLIP" : "");
  }
  RLOG("mariopick done: %d of Mario's animations flip to the GameCube model", flips);
}

/* The recipe picks (Goombella, Yoshi, Vivian) on their remake models with our timing (REMAKE_CUSTOM_ANIMS.md path
 * (a)): each of Mario's names plays its recipe's source clip (pickAnimFor: the partner row's clip for the recipe's "from") on the recipe's own
 * clock: its range of the source, its length, loop and turns, as anim_recipe_pc.c makes the GameCube one. Our
 * numbers only (the recipes' tables, play_as_recipes.inc); the remake's curves are read on the player's device and
 * never stored. The recipes' "add" offsets (tilts, squashes, hops on GameCube groups) move the whole remake model as
 * the GameCube's body group moves its card (recipeBodyMtx). $TTYD_REMAKE_RECIPE_TIME=0 plays the source clips
 * untimed, as before. */
#include "../../src/common/play_as_recipes.inc"
const struct {
  const char* gc;
  const PortRecipe* recipe;
} kPickRecipes[] = {
    {"c_pkr_pc", &kGoombellaRecipe},       {"c_babyyoshi_pc", &kYoshiRecipe},  {"c_babyyoshi2_pc", &kYoshiRecipe},
    {"c_babyyoshi3_pc", &kYoshiRecipe},    {"c_babyyoshi4_pc", &kYoshiRecipe}, {"c_babyyoshi5_pc", &kYoshiRecipe},
    {"c_babyyoshi6_pc", &kYoshiRecipe},    {"c_babyyoshi7_pc", &kYoshiRecipe}, {"c_vivian_pc", &kVivianRecipe},
};

// the recipe a Play-as pick's row is made by (its remake animations: pickAnimFor), or nullptr
const PortRecipe* pickRecipeOf(const char* gc) {
  for (const auto& p : kPickRecipes) {
    if (std::strcmp(p.gc, gc) == 0) {
      return p.recipe;
    }
  }
  return nullptr;
}

// the recipe step a pick's row plays for a GameCube name (battle: "M_X@b" first; a back "M_W_1R" as "M_W_1")
const PortRecipeAnim* recipeStep(const CharRow& c, const char* gc, bool battle, const PortRecipe** outRecipe = nullptr) {
  static const bool on = [] {
    const char* e = envGet("TTYD_REMAKE_RECIPE_TIME");
    return e == nullptr || e[0] != '0';
  }();
  if (!on || c.also == nullptr) {
    return nullptr;
  }
  const PortRecipe* r = nullptr;
  for (const auto& p : kPickRecipes) {
    if (std::strcmp(p.gc, c.gc) == 0) {
      r = p.recipe;
      break;
    }
  }
  if (r == nullptr) {
    return nullptr;
  }
  const std::string plain = gc;
  std::vector<std::string> keys;
  if (battle) {
    keys.push_back(plain + "@b");
  }
  keys.push_back(plain);
  if (plain.size() > 1 && plain.back() == 'R' && plain[plain.size() - 2] != '_') {
    keys.push_back(plain.substr(0, plain.size() - 1));
  }
  for (const std::string& k : keys) {
    for (int i = 0; i < r->nAnims; i++) {
      if (k == r->anims[i].name) {
        if (outRecipe != nullptr) {
          *outRecipe = r;
        }
        return &r->anims[i];
      }
    }
  }
  return nullptr;
}

/* frame `frame` of our animation (the GameCube pose's clock, 0 .. our length) as a frame of the remake clip it plays
 * `a`: anim_recipe_pc.c's mapping (the range played `turns` times over our length; a one-frame range holds that
 * pose). With no range, the clip's whole length (the GameCube's loop range: the remake keeps the partners' timing) */
float recipeFrame(const PortRecipeAnim& s, const Anim& a, float frame) {
  const double ra = s.hasRange ? s.a : 0.0;
  const double rb = s.hasRange ? s.b : double(a.frames);
  const double span = rb - ra;
  const double end = s.hasEnd ? s.end : span;
  const bool loop = s.hasLoop ? s.loop != 0 : a.loop;
  int turns = 1;
  if (span > 0 && end > 0 && (loop || s.turns > 0)) {
    const double t = std::nearbyint(end / span); // (Python's round: halves to even, the default rounding mode)
    turns = s.turns > 0 ? s.turns : (t > 1 ? int(t) : 1);
  }
  const double scale = span > 0 ? end / (span * turns) : 0.0;
  if (span <= 0 || scale <= 0 || end <= 0) {
    return float(std::fmin(std::fmax(ra, 0.0), double(a.frames)));
  }
  double t = frame;
  if (loop) {
    t = std::fmod(t, end);
    if (t < 0) {
      t += end;
    }
  } else {
    t = std::fmin(std::fmax(t, 0.0), end);
  }
  int p = int(t / (span * scale));
  p = p < turns - 1 ? p : turns - 1;
  const double sigma = ra + (t - p * span * scale) / scale;
  return float(std::fmin(std::fmax(sigma, 0.0), double(a.frames)));
}

/* A recipe's offset track at our time t (anim_recipe.py _track, anim_recipe_pc.c trackEval: Hermite with
 * Catmull-Rom slopes at smooth inner points, linear, or step). */
double recipeTrackAt(const PortRecipe& r, const PortRecipeTrack& tr, double t) {
  const PortRecipePoint* p = r.points + tr.first;
  const int n = tr.count;
  if (n <= 0) {
    return 0.0;
  }
  if (t <= p[0].t) {
    return p[0].v;
  }
  if (t >= p[n - 1].t) {
    return p[n - 1].v;
  }
  int j = 0;
  while (j + 2 < n && p[j + 1].t <= t) {
    j++;
  }
  const double t0 = p[j].t, v0 = p[j].v, t1 = p[j + 1].t, v1 = p[j + 1].v, dt = t1 - t0;
  if (dt <= 0.0) {
    return v1;
  }
  const double u = (t - t0) / dt;
  if (p[j].ease == 2) {
    return v0;
  }
  if (p[j].ease == 1) {
    return v0 + u * (v1 - v0);
  }
  auto slope = [&](int i) {
    return i > 0 && i < n - 1 && p[i].ease == 0 ? (p[i + 1].v - p[i - 1].v) / (p[i + 1].t - p[i - 1].t) : 0.0;
  };
  const double m0 = slope(j) * dt, m1 = slope(j + 1) * dt, u2 = u * u, u3 = u2 * u;
  return (2 * u3 - 3 * u2 + 1) * v0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * v1 + (u3 - u2) * m1;
}

/* The GameCube groups whose recipe offsets move the whole remake model: each pick's body group (the tilt of
 * Goombella's headbutt, Yoshi's lean, a hop) about its own rotation and scale centres in the card's units (the disc's
 * node values: c_pkr locator5 sits at (0, 3.79, 0.4) on its feet group; c_babyyoshi locator1 turns about
 * (2.03, 4.06) and scales about the origin), and its root group (the squash, about the feet). Not taken: the groups
 * that only follow those on the GameCube (Goombella's |locator6 = |group1's numbers, Yoshi's |pPlane2/13, Vivian's
 * |pPlane20) and the small ones (locator2: Goombella's and Yoshi's eyes). */
struct RecipeBody {
  const PortRecipe* recipe;
  const char* group;
  float rc[3]; // rotation centre
  float sc[3]; // scale centre
};
const RecipeBody kRecipeBodies[] = {
    {&kGoombellaRecipe, "|group1", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
    {&kGoombellaRecipe, "locator5", {0.0f, 3.79f, 0.4f}, {0.0f, 3.79f, 0.4f}},
    {&kYoshiRecipe, "|locator4", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
    {&kYoshiRecipe, "locator1", {2.03f, 4.06f, 0.0f}, {0.0f, 0.0f, 0.0f}},
    {&kVivianRecipe, "|locator5", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
};

/* the recipe step's body offsets at our frame as one matrix in the GameCube card's units (identity: none; false
 * then). Root first, then the body inside it, as the GameCube's tree: T(t) . [rc] Rz Ry Rx [-rc] . [sc] S [-sc]
 * (anim_recipe_pc.c transformMatrix; the recipe's r* are degrees). $TTYD_REMAKE_RECIPE_ADD=0: none, as before. */
bool recipeBodyMtx(const PortRecipe& r, const PortRecipeAnim& s, bool srcLoop, float frame, Mtx out) {
  static const bool on = [] {
    const char* e = envGet("TTYD_REMAKE_RECIPE_ADD");
    return e == nullptr || e[0] != '0';
  }();
  PSMTXIdentity(out);
  if (!on || s.nTracks <= 0 || r.tracks == nullptr) {
    return false;
  }
  // our clock as the track's: inside the step's length (looped or held at the ends)
  const double span = s.hasRange ? s.b - s.a : 0.0;
  const double end = s.hasEnd ? s.end : span;
  double t = frame;
  if (end > 0.0) {
    const bool loop = s.hasLoop ? s.loop != 0 : srcLoop;
    t = loop ? std::fmod(t, end) : std::fmin(std::fmax(t, 0.0), end);
    if (t < 0.0) {
      t += end;
    }
  }
  bool any = false;
  for (const RecipeBody& b : kRecipeBodies) {
    if (b.recipe != &r) {
      continue;
    }
    double v[9] = {0, 0, 0, 1, 1, 1, 0, 0, 0};
    bool has = false;
    for (int i = 0; i < s.nTracks; i++) {
      const PortRecipeTrack& tr = r.tracks[s.firstTrack + i];
      if (std::strcmp(tr.group, b.group) != 0 || tr.channel < 0 || tr.channel > 8) {
        continue;
      }
      const double x = recipeTrackAt(r, tr, t);
      v[tr.channel] = tr.channel >= 3 && tr.channel <= 5 ? v[tr.channel] * x : v[tr.channel] + x;
      has = true;
    }
    if (!has) {
      continue;
    }
    any = true;
    Mtx m, q;
    constexpr float kRad = 3.14159265f / 180.0f;
    PSMTXTrans(m, float(v[0]) + b.rc[0], float(v[1]) + b.rc[1], float(v[2]) + b.rc[2]);
    PSMTXRotRad(q, 'z', float(v[8]) * kRad);
    PSMTXConcat(m, q, m);
    PSMTXRotRad(q, 'y', float(v[7]) * kRad);
    PSMTXConcat(m, q, m);
    PSMTXRotRad(q, 'x', float(v[6]) * kRad);
    PSMTXConcat(m, q, m);
    PSMTXTrans(q, b.sc[0] - b.rc[0], b.sc[1] - b.rc[1], b.sc[2] - b.rc[2]);
    PSMTXConcat(m, q, m);
    PSMTXScale(q, float(v[3]), float(v[4]), float(v[5]));
    PSMTXConcat(m, q, m);
    PSMTXTrans(q, -b.sc[0], -b.sc[1], -b.sc[2]);
    PSMTXConcat(m, q, m);
    PSMTXConcat(out, m, out);
  }
  return any;
}

/* How far a character that floats is lifted off the floor, as a share of its model's height (bounds, as rowScale
 * takes them). None by default: the remake's VVA clips already hang Vivian's tail down to the place the game hands
 * over, which is how the remake draws her; the GameCube's hover (a third of her height) added on top left her
 * floating well above the floor (playtest 1, Rogueport plaza, 11-23). $TTYD_REMAKE_LIFT=<share> lifts the VVA /
 * enemy rows for a side-by-side check against the GameCube (0.30 = its hover). */
float rowLift(const CharRow& c, const Model& m) {
  static const char* env = envGet("TTYD_REMAKE_LIFT");
  if (env == nullptr || c.model == nullptr ||
      (std::strcmp(rtNameOf(c.model), "character/pera/VVA") != 0 &&
       std::strcmp(rtNameOf(c.model), rtNameOf("character/pera/#ha5c27f6e64a0b48c")) != 0)) {
    return 0.0f;
  }
  return float(std::atof(env)) * std::fmax(m.maxY - std::fmin(m.minY, 0.0f), 0.01f);
}

/* Whether a character row is drawn at the one size every character shares, 5.00 GameCube units per remake unit (Mario
 * 1.3 x 23.5 over his 6.11, the partners' measured fits): the remake's own characters stand to each other as they do
 * in the remake, so lookalike NPCs match whatever their GameCube models' heights. Not: the recipe Play-as picks, rows sized by another's model or a set height (Mario's files, the paper forms), the sub-parts of a
 * model other tables share (Cortez's, Kammy's ...: the GameCube part's height is no measure of the whole), the 8-bit
 * models, and the rows below whose GameCube model holds something else than the remake one at the same scale (a
 * shadow card, a crowd, a model of two: by their measured k far from 5, kept as fitted).
 * $TTYD_REMAKE_UNIFORM=0: every row by its fit (as before) */
/* A sub-part row whose remake model is the whole rig with every piece on its own bones, shown by the clip: drawn at
 * the whole's size (the shared 5.00), so every piece stands where the whole has it. Cortez's CRTZ holds his forms,
 * the bone pile, his four weapons and the falling sword; each row fitted to its own GameCube piece drew the whole rig
 * 242-925 units tall, once per piece (11-27 audit A2). Measured against its piece's GameCube bounds such a row is
 * meaningless, so the size log says "part" */
bool wholeScalePart(const CharRow& c) {
  // (his third form is his skull and hands alone: 58 units on the GameCube, the whole rig's size on the remake).
  // The Shadow Queen's true form alike: KAG_Whirl holds her body, tiara, faces and hair, which the GameCube splits
  // into c_q_kage_b / _f / _h; each fitted to its own piece drew three tiaras at three sizes
  static const char* const kParts[] = {"c_korutesu3", "c_honezuka", "c_buki1",   "c_buki2",   "c_buki3",
                                       "c_buki4",     "c_otitabuki", "c_q_kage_b", "c_q_kage_f", "c_q_kage_h"};
  for (const char* p : kParts) {
    if (std::strcmp(c.gc, p) == 0) {
      return true;
    }
  }
  return false;
}

bool uniformSize(const CharRow& c) {
  static const bool off = envOff("TTYD_REMAKE_UNIFORM");
  static const char* const kOwnFit[] = {
      "c_gonbaba3",  // Hooktail's shadow card
      "c_gonbaba4",  // the audience Hooktail eats
      "c_bom_sen",   // the parachuting Bob-omb (its rest pose holds the parachute)
      "c_sinemon_a", // two of the Clefts (fitted at 0.59)
      "c_sinemon_m",
      "c_koopa2",    // Bowser in the side-view stages
      "c_bomhey",    // the Bob-omb enemy (BOM: k 7.7 as fitted)
      // the three dragons: at the shared 5.00 Hooktail stood 1.6x the GameCube's on the battle stage, her head over
      // the battle menu and through the proscenium (11-27 audit A1); fitted to the GameCube model's bounds by eye
      // (GBB, GBBBK, GBBZ: 41 remake units, k 3.8 against the GameCube's 174: her head as wide as the GameCube's)
      "c_gonbaba",   // Hooktail
      "c_gonbaba_b", // Gloomtail
      "c_gonbaba_z", // Bonetail
  };
  // Play as Luigi, Peach and Bowser too ("shared scale": each the same size as the remake's own model
  // beside Mario, front and back, never a second size of the same character); the recipe picks keep their partner's
  static const char* const kPlayAsShared[] = {"c_peach_pc", "c_peach_r_pc", "c_koopa_pc", "c_koopa_r_pc", "c_luigi_pc"};
  if (!off && (c.flags & kPaper) != 0) {
    for (const char* pa : kPlayAsShared) {
      if (std::strcmp(c.gc, pa) == 0) {
        return true;
      }
    }
  }
  // whole characters whose remake model other rows' tables also draw (field and battle tables, a family's forms): the
  // GameCube file holds the whole character, so it shares the size as well. Their siblings already did (a Paragoomba at
  // 5.00 beside a Goomba at 6.02, a Parabuzzy at 5.00 beside a Buzzy at 3.07, Red/Dark Bones beside Dull Bones at
  // 4.5-6.0, the Elite X-Naut beside X-Nauts at 3.8). The sub-part rows of such models stay fitted: thrown bones,
  // Hooktail's flying card, a Koopa's lone shell, a lit bomb, Smorg's bone body (Cortez's and the Shadow Queen's
  // pieces are one rig: wholeScalePart)
  static const char* const kSharedWhole[] = {
      "c_kuribo",     "c_kuri_kn",                     // Goombas, field and 2D (KUR)
      "c_met",        "c_met_h",                       // Buzzy Beetles, Spike Tops
      "c_karon",      "c_karon_h",  "c_karon_g", "c_karon_g_h", // Dull Bones
      "c_zako_n",     "c_zako_kn",  "c_zako_m",  "c_zako_km",   // X-Nauts
      "c_kanbu",      "c_kanbu_ibt",                   // Lord Crump (PKD)
      "c_kamek_bb",   "c_kamek_be",                    // Kammy on her broom
      "c_gonbaba",                                     // Hooktail (GBB)
      "c_gesso",      "c_gesso4",                      // Blooper (GES)
      "c_gesso2",     "c_gesso3",                      // Blooper's feet (the left's GameCube box is 0.1 tall)
      "c_mb_robo_1a", "c_mb_robo_1b", "c_mb_robo_2a", "c_mb_robo_2b", // Magnus von Grapple 1.0, 2.0 (BTD, BTDS)
      "c_mb_robo_c",                                   // Magnus 1.0's cross mark (mri_01; never drawn: kCarried)
      "c_q_kage",     "c_q_kage_m",                    // the Shadow Queen (KAG)
      "c_b_hand",     "c_s_hand",                      // her hands
      "c_n_moa_a",    "c_n_moa_b",  "c_moa_a",   "c_moa_b",     // Smorg's Moamoas (MOA, MOAB)
      "c_bteresa",    "c_bteresa2",                    // the Boo clerk, JP and US models (TRSC)
      // Cortez's first two forms (CRTZ, 42 remake units: 210 at 5.00 against form 1's 215 on the GameCube)
      "c_korutesu1",  "c_korutesu2",
  };
  bool shared = sharedModel(tableHome(c));
  if (shared) {
    for (const char* w : kSharedWhole) {
      if (std::strcmp(c.gc, w) == 0) {
        shared = false;
        break;
      }
    }
    if (wholeScalePart(c)) {
      shared = false;
    }
  }
  if (off || (c.flags & kPaper) == 0 || (c.flags & kLit) != 0 || c.also != nullptr || c.sizeOf != nullptr ||
      c.gcHeight > 0.0f || shared) {
    return false;
  }
  const char* cm = rtNameOf(c.model);
  const size_t n = std::strlen(cm), g = std::strlen(c.gc);
  if ((n > 4 && std::strcmp(cm + n - 4, "_Dot") == 0) || (g > 3 && std::strcmp(c.gc + g - 3, "_pc") == 0)) {
    return false;
  }
  for (const char* own : kOwnFit) {
    if (std::strcmp(c.gc, own) == 0) {
      return false;
    }
  }
  return true;
}

// remake units to GameCube ones for a row: its GameCube height over the size model's, times the fit
float rowScale(const CharRow& c, Model& m, float gcH) {
  if ((c.flags & kLit) && !(c.flags & kFitHeight)) {
    // objects: mobjdrv's own 10x comes in as the draw's scale, and the GameCube MOBJ_* models and the remake's
    // mobjs share units (the ? block is 2.5 tall on both); their own bounds hold far-off helper bones
    return c.fit;
  }
  if (uniformSize(c) && envGet("TTYD_REMAKE_MODEL_FIT") == nullptr) {
    return 5.0f;
  }
  Model* sz = &m;
  if (c.sizeOf != nullptr) {
    const CharRow* so = charRow(c.sizeOf);
    if (Model* o = so != nullptr ? rowModel(*so, false) : nullptr) {
      sz = o;
    }
  }
  const float h = std::fmax(sz->maxY - std::fmin(sz->minY, 0.0f), 0.01f);
  float fit = c.fit;
  if (const char* e = envGet("TTYD_REMAKE_MODEL_FIT"); e != nullptr && (c.flags & kPaper)) {
    fit = float(std::atof(e));
  }
  return fit * (c.gcHeight > 0.0f ? c.gcHeight : gcH) / h;
}

bool sCapture = false; // portRemake3dCharCapture's draw is under way
void lookFog();             // (with the rooms, below)
extern bool sInBattleStage; // (remake_3d_stage.inc)
extern std::string sTheatreName; // (remake_3d_stage.inc)

// the GameCube drawn with the remake look on ("are we rendering both the GC and remake assets?"):
// one line per room, kind, name and reason, "gcdraw <room> <kind> <name>: <reason>", read by remake_gates.py into
// REMAKE_COVERAGE.md's GameCube inventory. Kinds: room (no remake room: all of it), part (a map part), stage (a
// battle stage object), char (a character or object model), prop (a GameCube part over a remake model)
void gcDrawLog(const char* kind, const std::string& name, const std::string& reason) {
  static std::set<std::string> said;
  const std::string room = sInBattleStage ? "battle:" + sTheatreName : sRoomName.empty() ? "-" : sRoomName;
  if (said.size() < 50000 && said.insert(room + "|" + kind + "|" + name + "|" + reason).second) {
    RLOG("gcdraw %s %s %s: %s", room.c_str(), kind, name.c_str(), reason.c_str());
  }
}
// ------------------------------------------------------------------------- the retarget (prototype) ---
// the retarget (remake_retarget.h, on unless $TTYD_REMAKE_RETARGET=0): one of our own motions the map names (Play
// as Luigi's hammer, spin jump, battle guard) drawn on the remake model from the GameCube pose the game's side hands
// over just before the draw (portRemake3dRetargetPose), posed in memory each draw; with the map's held model (the
// remake's hammer)
rtgt::GcPose sRtPose;
std::string sRtFile; // the GameCube file the pose is of
// the GameCube group the last char draw keeps over its retargeted remake model (portRemake3dRetargetKeepPart)
const char* sRtKeep = nullptr;
// where that draw's remake hand holding it is, in the world (portRemake3dRetargetKeepAt)
float sRtKeepAt[3];
bool sRtKeepAtOk = false;

// the retarget move for this draw, or nullptr (the usual way)
const rtgt::MoveRow* retargetMove(const CharRow& c, Model& m, const char* file, const char* gcName,
                                  const rtgt::CharMap** map) {
  if (!rtgt::on() || sRtPose.n <= 0 || sRtFile != file) {
    return nullptr;
  }
  const rtgt::CharMap* rt = rtgt::charFor(file);
  if (rt == nullptr) {
    return nullptr;
  }
  *map = rt;
  const bool battle = (c.flags & kBattle) != 0 || sInBattle;
  const rtgt::MoveRow* mv = rtgt::moveFor(*rt, gcName, battle);
  if (mv == nullptr) {
    // a name the map lists for the other context only (a field move played in a battle, versus or a mode), here
    // with no remake clip: rowCovered counted it covered (field or battle), so it's posed rather than flipped to the
    // GameCube model mid-session. A name with a clip of its own here keeps it (Peach's field M_J_1D, M_Z_10/11)
    const char* how = "";
    pickAnimFor(m, c, gcName, battle, &how);
    if (std::strcmp(how, "kind") == 0) {
      mv = rtgt::moveFor(*rt, gcName, !battle);
    }
  }
  return mv;
}

rtgt::M34 m34(const std::array<float, 12>& a) {
  rtgt::M34 r;
  std::memcpy(r.m, a.data(), sizeof r.m);
  return r;
}

bool retargetDraw(const CharRow& c, Model& m, const rtgt::CharMap& rt, const rtgt::MoveRow& mv, const char* file,
                  const char* gcName, float (*matrix)[4], float (*view)[4], float gcH, float rotY, float scale,
                  const unsigned char* tint, bool draw = true) {
  const auto t0 = std::chrono::steady_clock::now();
  if (!(gcH > 0.5f && gcH < 5000.0f)) {
    gcH = 32.0f;
  }
  // the base clip's frame 0: the bones and drawings the map leaves alone ($TTYD_REMAKE_RETARGET_BASE: one for every
  // move, for tests)
  const char* baseName = envGet("TTYD_REMAKE_RETARGET_BASE");
  const Anim* base = animNamed(m, baseName != nullptr && *baseName ? baseName : mv.base);
  if (base == nullptr) {
    base = animNamed(m, "N_WaitA1");
  }
  Pose p, rp;
  std::vector<std::array<float, 12>> world, restWorld;
  poseEval(m, nullptr, 0.0f, rp, restWorld);
  poseEval(m, base, 0.0f, p, world);
  const size_t nb = m.bones.size();
  std::vector<std::string> names(nb);
  std::vector<int> parent(nb);
  std::vector<rtgt::M34> local(nb), rest(nb), out;
  for (size_t i = 0; i < nb; i++) {
    names[i] = m.bones[i].name;
    parent[i] = m.bones[i].parent;
    const auto& l = p.local[i];
    const float s[3] = {l[0], l[1], l[2]}, r[3] = {l[3], l[4], l[5]}, t[3] = {l[7], l[8], l[9]};
    Mtx lm;
    eulerMtx(s, r, t, lm);
    std::memcpy(local[i].m, lm, sizeof(Mtx));
    rest[i] = m34(restWorld[i]);
  }
  const float k = rowScale(c, m, gcH);
  if (!rtgt::solve(rt, sRtPose, k, names, parent, local, rest, out)) {
    return false;
  }
  for (size_t i = 0; i < nb; i++) {
    std::memcpy(world[i].data(), out[i].m, sizeof(Mtx));
  }
  for (const auto& d : rtgt::drawings(rt, sRtPose)) {
    for (size_t mi = 0; mi < m.mats.size(); mi++) {
      if (m.mats[mi].name == d.first) {
        p.texName.resize(m.mats.size());
        p.texName[mi] = d.second;
      }
    }
  }
  static std::string lastLogged;
  if (lastLogged != std::string(file) + gcName) {
    lastLogged = std::string(file) + gcName;
    RLOG("retarget %s %s -> %s (base %s)", file, gcName, m.file.c_str(), base != nullptr ? base->name.c_str() : "-");
  }
  // the animation audit ($TTYD_REMAKE_RETARGET_PARTS=1): once per move, the GameCube groups it shows (with their
  // drawing) that the map carries to no remake bone or drawing: a part that moves or swaps on the GameCube and sits
  // still on the remake (Peach's raised arm and puffed skirt in her battle jump, r65)
  static const bool partsLog = envOn("TTYD_REMAKE_RETARGET_PARTS");
  if (partsLog) {
    static std::unordered_map<std::string, bool> said;
    if (!said[std::string(file) + gcName]) {
      said[std::string(file) + gcName] = true;
      std::string un, mapped;
      for (int g = 0; g < sRtPose.n; g++) {
        if (!rtgt::gcShown(sRtPose, g) || sRtPose.names[g] == nullptr || sRtPose.tex == nullptr ||
            sRtPose.tex[g] < 0) {
          continue;
        }
        bool part = false, draw = false;
        for (size_t i = 0; i < rt.nParts; i++) {
          part = part || std::strcmp(rt.parts[i].gc, sRtPose.names[g]) == 0;
        }
        for (size_t i = 0; i < rt.nDraws; i++) {
          draw = draw || (std::strcmp(rt.draws[i].gc, sRtPose.names[g]) == 0 && rt.draws[i].gcTex == sRtPose.tex[g]);
        }
        (part ? mapped : un) += std::string(" ") + sRtPose.names[g] + ":" + std::to_string(sRtPose.tex[g]) +
                                (part && !draw ? "(no drawing row)" : "");
      }
      RLOG("retarget parts %s %s: unmapped%s; mapped%s", file, gcName, un.empty() ? " -" : un.c_str(),
           mapped.empty() ? " -" : mapped.c_str());
    }
  }
  // placed as the usual draw places it
  Mtx place, t;
  PSMTXCopy(matrix, place);
  PSMTXRotRad(t, 'y', rotY * 3.14159265f / 180.0f);
  PSMTXConcat(place, t, place);
  PSMTXScale(t, scale * k, scale * k, scale * k);
  PSMTXConcat(place, t, place);
  if (const float lift = rowLift(c, m); lift != 0.0f) {
    PSMTXTrans(t, 0.0f, lift, 0.0f);
    PSMTXConcat(place, t, place);
  }
  // the hand that holds a kept GameCube part (the hammer, Peach's parasol), in the world: the game's side draws the
  // part at its depth (remake_3d_pc.c keepPartDraw), in every pass, so this is worked out in the passes the model
  // isn't drawn in too
  sRtKeepAtOk = false;
  if ((mv.flags & rtgt::kHammer) && rt.attach != nullptr && rt.attach->model == nullptr && rt.attach->hand != nullptr) {
    for (size_t i = 0; i < nb; i++) {
      if (rtNameEq(rt.attach->hand, names[i].c_str())) {
        Vec hl = {out[i].m[0][3], out[i].m[1][3], out[i].m[2][3]}, hw;
        PSMTXMultVec(place, &hl, &hw);
        sRtKeepAt[0] = hw.x;
        sRtKeepAt[1] = hw.y;
        sRtKeepAt[2] = hw.z;
        sRtKeepAtOk = true;
        break;
      }
    }
  }
  if (!draw) {
    return true;
  }
  DrawOpts o;
  o.paper = (c.flags & kPaper) != 0;
  o.character = !envOn("TTYD_REMAKE_CHARSHADOW");
  if (tint != nullptr) {
    o.tint = GXColor{tint[0], tint[1], tint[2], tint[3]};
  }
  drawModel(m, p, world, place, o, view);
  // the held model (the hammer), while its GameCube part shows
  if ((mv.flags & rtgt::kHammer) && rt.attach != nullptr && rt.attach->model != nullptr) {
    const std::string set = std::string(rt.attach->model) + ".M";
    Model* h = modelFor(rt.attach->model, set.c_str(), false);
    size_t hb = nb;
    for (size_t i = 0; i < nb; i++) {
      if (rtNameEq(rt.attach->hand, names[i].c_str())) {
        hb = i;
      }
    }
    rtgt::M34 hw;
    const float height = std::fmax(m.maxY - std::fmin(m.minY, 0.0f), 0.01f);
    if (h != nullptr && hb < nb &&
        rtgt::attachWorld(rt, sRtPose, k, out[hb], rest[hb], height, h->bbMin, h->bbMax, hw)) {
      Pose hp;
      std::vector<std::array<float, 12>> hWorld;
      poseEval(*h, nullptr, 0.0f, hp, hWorld);
      const std::string tex = rtgt::attachDrawing(*rt.attach, sRtPose, gcName);
      if (!tex.empty()) {
        hp.texName.assign(h->mats.size(), tex);
      }
      Mtx hm, hplace;
      std::memcpy(hm, hw.m, sizeof(Mtx));
      PSMTXConcat(place, hm, hplace);
      drawModel(*h, hp, hWorld, hplace, o, view);
    }
  }
  sModelAcc += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  return true;
}

} // namespace

extern "C" {

void portRemake3dSetBattle(int battle) {
  if ((battle != 0) != sInBattle) {
  }
  sInBattle = battle != 0;
  if (sInBattle) {
    sToRemakeOk = false; // the field room's probes don't light a battle
  }
}

void portRemake3dSetRetargetCovers(int (*covers)(const char* file, const char* anim)) { sRetargetCovers = covers; }

void portRemake3dHoldModels(int on) {
  if ((on != 0) != sHold) {
    sHold = on != 0;
    sHeld.clear();
  }
}

int portRemake3dRetargetWants(const char* file) { return rtgt::on() && rtgt::charFor(file) != nullptr ? 1 : 0; }

const char* portRemake3dRetargetKeepPart(void) { return sRtKeep; }

int portRemake3dRetargetKeepAt(float out[3]) {
  if (sRtKeep == nullptr || !sRtKeepAtOk) {
    return 0;
  }
  out[0] = sRtKeepAt[0];
  out[1] = sRtKeepAt[1];
  out[2] = sRtKeepAt[2];
  return 1;
}

void portRemake3dRetargetPose(const char* file, int n, const char* const* names, const float (*now)[3][4],
                              const float (*rest)[3][4], const int* tex) {
  if (n <= 0 || file == nullptr) {
    sRtPose = rtgt::GcPose();
    sRtFile.clear();
    return;
  }
  sRtPose.n = n;
  sRtPose.names = names;
  sRtPose.now = now;
  sRtPose.rest = rest;
  sRtPose.tex = tex;
  sRtFile = file;
}

int portRemakeRetargetCovers(const char* file, const char* anim) {
  if (!rtgt::on()) {
    return 0;
  }
  const rtgt::CharMap* rt = rtgt::charFor(file);
  return rt != nullptr && (rtgt::moveFor(*rt, anim, false) != nullptr || rtgt::moveFor(*rt, anim, true) != nullptr)
             ? 1
             : 0;
}

int portRemakeModelsOn(void) { return modelsOn() ? 1 : 0; }
int portRemakeMapsOn(void) { return mapsOn() ? 1 : 0; }

// the PM64 sprites' light in the remake look (pm64_partner_pc.c, pm64_enemy_pc.c): charColorAt at worldPos (the
// character's middle); 0 none (no remake room or stage drawn, no probes): the GameCube light stays
int portRemake3dRoomActive(void);
int portRemakeCharLight(const float worldPos[3], unsigned char rgbOut[3]) {
  // (lighting #9: no "no probes" gate of its own. charColorAt decides for both, so a PM64 sprite and a remake model
  // side by side take the same light: in a battle stage, which never has probes, the sprites took the GameCube's
  // light when the field room before it had none and the stage's when it had some, while the remake models always
  // took the stage's)
  if (worldPos == nullptr || rgbOut == nullptr || !portRemake3dRoomActive()) {
    return 0;
  }
  const Vec at = {worldPos[0], worldPos[1], worldPos[2]};
  GXColor c;
  if (!charColorAt(at, c)) {
    return 0;
  }
  rgbOut[0] = c.r;
  rgbOut[1] = c.g;
  rgbOut[2] = c.b;
  return 1;
}
int portRemakeMapsChosen(void) { return mapsChosen() && !root().empty() ? 1 : 0; } // (no folder: nothing to load)
int portRemakeLookParts(void) {
  if (root().empty()) {
    return 0;
  }
  return (modelsChosen() ? 1 : 0) | (mapsChosen() ? 2 : 0);
}

// ---------------------------------------------------------------------------- field items (packet F4) ---
// remake_items_pc.c's half: the size of an item row's model as it is seen, and the picture for the common item model's
// card. A field item's model is sized by what shows of it, as the GameCube picture's is (the drawn texels, not the
// frame): the heart and flower items are paper cards (the item program) whose picture has margins,
// and sizing their whole card (or the coin) to the GameCube icon's whole frame drew them about twice the size.

const char* portRemake3dRowModel(const char* row) {
  const CharRow* c = row != nullptr ? charRow(row) : nullptr;
  return c != nullptr ? rtNameOf(c->model) : nullptr;
}

void portRemake3dItemAlbedo(const void* texObj) { sItemAlbedo = static_cast<const GXTexObj*>(texObj); }

int portRemake3dItemBox(const char* row, float* full, float* lo, float* hi) {
  struct Box {
    float full = 0, lo = 1e30f, hi = -1e30f;
    bool ok = false;
  };
  static std::unordered_map<std::string, Box> cache;
  if (row == nullptr) {
    return 0;
  }
  auto it = cache.find(row);
  if (it == cache.end()) {
    const CharRow* c = charRow(row);
    Model* m = c != nullptr ? rowModel(*c, false) : nullptr;
    if (m == nullptr) {
      return 0; // (not cached: the folder may come later)
    }
    Box b;
    b.full = std::fmax(m->maxY - std::fmin(m->minY, 0.0f), 0.01f); // (rowScale's height)
    // its pose as drawn ("C1" through the row's aliases: a bomb item's Broken card hidden), its first frame
    const char* how = "";
    const Anim* a = pickAnim(*m, *c, "C1", &how);
    Pose p;
    std::vector<std::array<float, 12>> world;
    poseEval(*m, a, 0.0f, p, world);
    // a paper card's picture: the first and last rows (0..1 from the top) with a texel at the alpha test
    auto opaqueRows = [&](const std::string& name, int ref, float& top, float& bottom) {
      for (const auto& bx : m->bntx) {
        for (const auto& bt : bx.textures) {
          if (bt.name != name) {
            continue;
          }
          hd::Image im;
          std::string err;
          if (!rtex::decodeTexture(bx, bt, im, err) || im.w <= 0 || im.h <= 0) {
            return false;
          }
          int first = -1, last = -1;
          for (int y = 0; y < im.h; y++) {
            for (int x = 0; x < im.w; x++) {
              if (im.at(x, y)[3] >= ref) {
                first = first < 0 ? y : first;
                last = y;
                break;
              }
            }
          }
          if (first < 0) {
            return false;
          }
          top = float(first) / float(im.h);
          bottom = float(last + 1) / float(im.h);
          return true;
        }
      }
      return false;
    };
    for (const Shape& s : m->shapes) {
      const Material& mt = m->mats[size_t(s.mat)];
      if (s.idx.empty() || mt.helper || mt.noDraw || mt.cls.kind != rmc::Kind::Surface ||
          size_t(s.bone) >= world.size() || !p.vis[size_t(s.bone)]) {
        continue; // (the shadow caster material, stand-ins, decals, hidden parts)
      }
      const auto& w = world[size_t(s.bone)];
      const size_t nv = s.pos.size() / 3;
      auto vy = [&](size_t v) {
        const float* q = &s.pos[v * 3];
        return s.skin >= 2 ? q[1] : w[4] * q[0] + w[5] * q[1] + w[6] * q[2] + w[7];
      };
      float slo = 1e30f, shi = -1e30f;
      for (size_t v = 0; v < nv; v++) {
        slo = std::fmin(slo, vy(v));
        shi = std::fmax(shi, vy(v));
      }
      float top = 0, bottom = 1;
      if (rtNameEq("#h37ece27eac0612c8/#h1ca6a21bed950a6f", mt.cls.program.c_str()) && !mt.tex.empty() && s.uv.size() >= nv * 2 && nv > 0 &&
          mt.tex[size_t(mt.texA0)].find("Dummy") == std::string::npos &&
          opaqueRows(mt.tex[size_t(mt.texA0)], mt.cls.alphaTest ? mt.cls.alphaRef : 128, top, bottom)) {
        // the card's height runs along its v: the vertex at its least v and the one at its most
        size_t v0 = 0, v1 = 0;
        for (size_t v = 1; v < nv; v++) {
          v0 = s.uv[v * 2 + 1] < s.uv[v0 * 2 + 1] ? v : v0;
          v1 = s.uv[v * 2 + 1] > s.uv[v1 * 2 + 1] ? v : v1;
        }
        const float va = s.uv[v0 * 2 + 1], vb = s.uv[v1 * 2 + 1];
        if (vb - va > 1e-4f) {
          auto at = [&](float v) { return vy(v0) + (v - va) / (vb - va) * (vy(v1) - vy(v0)); };
          // (a texel row's place in the picture is its v, 0 at the top)
          const float y0 = at(std::clamp(top, va, vb)), y1 = at(std::clamp(bottom, va, vb));
          slo = std::fmin(y0, y1);
          shi = std::fmax(y0, y1);
        }
      }
      b.lo = std::fmin(b.lo, slo);
      b.hi = std::fmax(b.hi, shi);
      b.ok = true;
    }
    RLOG("item %s -> %s: drawn %.2f..%.2f of its %.2f (%s)", row, RK(m->file), double(b.lo), double(b.hi),
         double(b.full), b.ok ? "sized by what shows" : "nothing drawn");
    it = cache.emplace(row, b).first;
  }
  if (!it->second.ok || it->second.hi - it->second.lo < 1e-3f) {
    return 0;
  }
  *full = it->second.full;
  *lo = it->second.lo;
  *hi = it->second.hi;
  return 1;
}

int portRemake3dSameClip(const char* file, const char* a, const char* b) {
  const CharRow* c = file != nullptr && a != nullptr && b != nullptr ? charRow(file) : nullptr;
  Model* m = c != nullptr && (c->flags & kPaper) != 0 ? rowModel(*c, false) : nullptr;
  if (m == nullptr) {
    return 0;
  }
  const char* howA = "";
  const char* howB = "";
  const Anim* pa = pickAnimFor(*m, *c, a, true, &howA);
  const Anim* pb = pickAnimFor(*m, *c, b, true, &howB);
  return pa != nullptr && pa == pb && std::strcmp(howA, "kind") != 0 && std::strcmp(howB, "kind") != 0;
}

// the row drawn now is one Remake characters' Custom keeps (remake_look.h): a map object's went by Objects (charRow)
bool lookPartOn(const CharRow& c) {
  const std::string_view model = c.model;
  int part = portRemakeDrawingEnemy() ? PORT_RM_ENEMIES : PORT_RM_PEOPLE;
  if (model.rfind("mobj/", 0) == 0) {
    if (model.rfind("mobj/battle/", 0) != 0) {
      return true;
    }
    part = PORT_RM_ITEMS;
  }
  if (portRemakeLookPart(part) != 0) {
    return true;
  }
  static std::unordered_map<std::string, bool> said; // (once a model and part: the tests' proof)
  const char* what = part == PORT_RM_ENEMIES ? "Enemies" : part == PORT_RM_ITEMS ? "Items" : "Characters";
  bool& done = said[std::string(c.model) + "|" + what];
  if (!done) {
    done = true;
    RLOG("%s: the GameCube's (Remake characters: %s off)", c.model, what);
  }
  return false;
}

/* $TTYD_REMAKE_SIZE_DUMP=1 (tests, tools/port/remake_size_check.py): once, every character row's remake model loaded
 * and one "[remake3d] rowsize" line each: its k at a GameCube height of 1 (a fitted row's k grows with the GameCube
 * height; a shared or set-height one's is final) and the remake model's height, so the check can put each row's
 * drawn height beside its GameCube model's bounds (read from the disc). $TTYD_REMAKE_SIZE_BONES=<file>,<file> (the
 * remake model files, "CRTZ"): those models' bones and shapes too, "[remake3d] rowbone" / "rowshape" lines */
void rowSizeDump() {
  static bool done = false;
  if (done || !envOn("TTYD_REMAKE_SIZE_DUMP")) {
    return;
  }
  done = true;
  const char* bonesOf = envGet("TTYD_REMAKE_SIZE_BONES");
  std::set<std::string> boned;
  int n = 0;
  for (const CharRow& c : kRemakeChars) {
    if ((c.flags & kPaper) == 0 || (c.flags & kLit) != 0) {
      continue;
    }
    Model* m = rowModel(c, false);
    if (m == nullptr) {
      RLOG("rowsize %s %s: no model", c.gc, c.model);
      continue;
    }
    const float h = std::fmax(m->maxY - std::fmin(m->minY, 0.0f), 0.01f);
    const bool fixed = uniformSize(c) || c.gcHeight > 0.0f;
    RLOG("rowsize %s %s: %s k1 %.5f h %.3f", c.gc, modelFileOf(c).c_str(), fixed ? "final" : "pergc",
         rowScale(c, *m, 1.0f), h);
    n++;
    const std::string mf = modelFileOf(c);
    if (bonesOf != nullptr && nameInList(mf.c_str(), bonesOf) && boned.insert(mf).second) {
      for (size_t i = 0; i < m->bones.size(); i++) {
        RLOG("rowbone %s %zu %s parent %d %s", mf.c_str(), i, m->bones[i].name.c_str(), m->bones[i].parent,
             m->bones[i].visible ? "shown" : "hidden");
      }
      for (const Shape& s : m->shapes) {
        RLOG("rowshape %s %s bone %s skin %d mat %s lo %.1f %.1f %.1f hi %.1f %.1f %.1f", mf.c_str(), s.name.c_str(),
             size_t(s.bone) < m->bones.size() ? m->bones[size_t(s.bone)].name.c_str() : "-", s.skin,
             m->mats[size_t(s.mat)].name.c_str(), s.lo[0], s.lo[1], s.lo[2], s.hi[0], s.hi[1], s.hi[2]);
      }
      for (const Anim& a : m->anims) {
        RLOG("rowanim %s %s frames %.0f vis %zu", mf.c_str(), a.name.c_str(), a.frames, a.visCurves.size());
      }
    }
  }
  RLOG("rowsize done: %d rows", n);
}

extern "C" float portRemake3dFeetOffset(float x, float y, float z); // (remake_autofit.inc)

int portRemake3dCharDraw(const char* file, const char* gcName, float frame, float (*matrix)[4], float (*view)[4],
                         float gcH, float rotY, float scale, const unsigned char* tint) {
  sRtKeep = nullptr;
  sRtKeepAtOk = false;
  const CharRow* c = charRow(file, gcName);
  // Remake characters' Custom (remake_look.cpp): a character's or an enemy's draw (the field and battle draws say
  // which: portRemakeDrawingEnemy), the battle items' objects by Items; map objects went by Objects above (charRow)
  if (c != nullptr && !lookPartOn(*c)) {
    return 0;
  }
  if (c == nullptr) {
    if (envOn("TTYD_REMAKE_MODEL_LOG")) {
      static std::unordered_map<std::string, bool> seen;
      if (!seen[file]) {
        seen[file] = true;
        RLOG("no remake model for GameCube model %s (%s; height %.1f)", file, gcName, gcH);
      }
    }
    if (view != nullptr) {
      gcDrawLog("char", file, "no remake row");
    }
    return 0;
  }
  // a GameCube piece drawn as a model of its own that the remake's model carries itself: answered drawn, nothing
  // drawn. Magnus von Grapple's chest frame (the X, 2.0's "2"; the battle's part 3 "waku" and the field's frame NPCs,
  // L_1 / MGN_L_1 kept at the body's locator17 by the game; mri_01's cross mark c_mb_robo_c, any animation, drawn at
  // locator23): the remake's BTD / BTDS have it on the chest box, and the remake clip drawn a second time stood a lone
  // X on the stage floor (11-27 audit B1), the cross mark a whole second robot. $TTYD_REMAKE_CARRIED=0: drawn.
  // (Rows listed here keep their table: a size check, the anim gates still see them)
  static const bool carriedOn = !envOff("TTYD_REMAKE_CARRIED");
  static const char* const kCarried[][2] = {{"c_mb_robo_1a", "L_1"}, {"c_mb_robo_1b", "MGN_L_1"},
                                            {"c_mb_robo_2a", "L_1"}, {"c_mb_robo_2b", "MGN_L_1"},
                                            {"c_mb_robo_c", "*"},
                                            // the Shadow Queen's true form: KAG_Whirl (drawn by her body, c_q_kage_b)
                                            // holds her face and hair pieces, which the GameCube draws apart at their
                                            // own places: drawn again there, two tiaras stood side by side
                                            {"c_q_kage_f", "*"}, {"c_q_kage_h", "*"}};
  for (const auto& cp : kCarried) {
    if (carriedOn && std::strcmp(c->gc, cp[0]) == 0 && (cp[1][0] == '*' || std::strcmp(gcName, cp[1]) == 0)) {
      return 1;
    }
  }
  // a remake model that is only a skeleton the remake hangs other models on, drawn here as nothing: the GameCube's.
  // Smorg (c_g_moamoa, _b: MOA_Bone, 66 bones and one 0.1-unit helper shape; the remake places a Moamoa on each bone)
  // stood invisible on the battle stage (11-27). $TTYD_REMAKE_RIGONLY=1: drawn anyway (tests)
  static const bool rigOnly = envOn("TTYD_REMAKE_RIGONLY");
  if (!rigOnly && (std::strcmp(c->gc, "c_g_moamoa") == 0 || std::strcmp(c->gc, "c_g_moamoa_b") == 0)) {
    if (view != nullptr) {
      gcDrawLog("char", file, "remake model is a bare skeleton (its models placed on it are not drawn here)");
    }
    return 0;
  }
  // objects (O1's fits and state aliases); $TTYD_REMAKE_NOOBJECTS=1 leaves them the GameCube's, for tests
  static const bool objects = !envOn("TTYD_REMAKE_NOOBJECTS");
  if ((c->flags & kLit) && !objects) {
    return 0;
  }
  if (std::strncmp(c->gc, "a_mario", 7) == 0) {
    marioPickDump();
  }
  rowSizeDump();
  // a Play-as pick: the remake model only if it has every one of Mario's animations, else GameCube all session
  // ($TTYD_REMAKE_STANDINS=1 draws the remake with its stand-ins anyway, for checking them)
  static const bool keepStandIns = envOn("TTYD_REMAKE_STANDINS");
  if ((c->flags & kPaper) && c->also != nullptr && !keepStandIns && !rowCovered(*c)) {
    if (view != nullptr) {
      gcDrawLog("char", file, "play-as pick lacks remake animations (GameCube all session)");
    }
    return 0;
  }
  // the model's own sets, then the row's; the size model's is loaded by rowScale
  Model* m = rowModel(*c, backAnim(gcName));
  if (m == nullptr) {
    if (view != nullptr) {
      gcDrawLog("char", file, std::string("remake model file missing (") + c->model + ")");
    }
    return 0;
  }
  if ((c->flags & kLit) && envOn("TTYD_REMAKE_NOSKIN")) {
    // (tests, skinning off: a skinned object, the ? and brick blocks' folded sheet or the springs, is the GameCube's)
    for (const Shape& s : m->shapes) {
      if (s.skin > 0 && !m->mats[size_t(s.mat)].helper) {
        return 0;
      }
    }
  }
  // Wardrobe colours (portRemake3dCharTint): the remake's model always wears them, retargeted moves too
  // (remake_tint.cpp: a slot with no rule for this model takes the generic one, logged); never the GameCube body
  // for a colour. $TTYD_REMAKE_TINT=0 (a debug switch): the remake's own colours
  std::string tintKey;
  if (sTintGiven && rtint::covers(c->model, sTintColours)) {
    tintKey = rtint::key(c->model, sTintColours);
    // (whose colours they are now, by the first slot: "own", or "player N's" while another player plays that
    // character here in co-op: tests tell this player's colours on a character another player holds from the
    // same colours once the seat is free again)
    const int whose = tintKey.empty() ? 0 : portCosmeticsSlotPlayer(std::atoi(tintKey.c_str()));
    const std::string tag = whose > 0 ? "(player " + std::to_string(whose) + "'s)" : std::string("(own)");
    // logged each time a model's colours change: a set of colours is logged again once it hasn't been drawn on that
    // model for half a second (a colour that went wrong and came back, the guest's Goombella in the host's pink for
    // a shared battle's first frames, was never logged a second time when each set was logged once); two of a model
    // drawn every frame in different colours (two Marios) stay one line each
    static std::map<std::string, std::chrono::steady_clock::time_point> seen;
    if (!tintKey.empty()) {
      const auto now = std::chrono::steady_clock::now();
      const std::string k = std::string(c->model) + "|" + tintKey + tag;
      const auto it = seen.find(k);
      if (it == seen.end() || now - it->second > std::chrono::milliseconds(500)) {
        RLOG("tint: %s wears %s %s", c->model, tintKey.c_str(), tag.c_str());
      }
      if (seen.size() >= 1024) {
        seen.clear(); // (a long session's many colours: forget, at worst one line again each)
      }
      seen[k] = now;
    }
  }
  // the retarget (on by default; $TTYD_REMAKE_RETARGET=0 off): one of our motions the map plays from the GameCube pose
  {
    const rtgt::CharMap* rt = nullptr;
    if (const rtgt::MoveRow* mv = retargetMove(*c, *m, file, gcName, &rt)) {
      // the GameCube's own part kept over the remake model (the hammer, Peach's parasol: the remake has no hammer
      // of their own), drawn by the game's side after this (portRemake3dRetargetKeepPart)
      const char* keep = (mv->flags & rtgt::kHammer) && rt->attach != nullptr && rt->attach->model == nullptr
                             ? rt->attach->gc
                             : nullptr;
      if (view == nullptr) {
        // (a pass it isn't drawn in; a kept part may be: posed without a draw for where its hand is)
        if (keep != nullptr) {
          retargetDraw(*c, *m, *rt, *mv, file, gcName, matrix, nullptr, gcH, rotY, scale, tint, false);
        }
        sRtKeep = keep;
        return 1;
      }
      sTintKey = tintKey;
      sTintRow = c->model;
      const bool drawn = retargetDraw(*c, *m, *rt, *mv, file, gcName, matrix, view, gcH, rotY, scale, tint);
      sTintKey.clear();
      if (!drawn) {
        gcDrawLog("char", std::string(file) + " " + gcName, "retarget did not draw (GameCube for this move)");
        return 0;
      }
      if (keep != nullptr) {
        gcDrawLog("prop", std::string(file) + " " + keep, "GameCube part over the remake model (no remake prop)");
      }
      sRtKeep = keep;
      return 1;
    }
  }
  const char* how = "";
  const Anim* a = pickAnim(*m, *c, gcName, &how);
  // a character move the remake has no animation for (Play as Luigi's hammer): the GameCube model plays it,
  // not a stand-in pose ($TTYD_REMAKE_STANDINS=1 keeps the stand-ins, for checking them)
  // (a move the Luigi retarget draws, unless $TTYD_REMAKE_RETARGET=0, isn't one: the retarget poses the remake model)
  const bool gcMove =
      (c->flags & kPaper) && std::strcmp(how, "kind") == 0 && !keepStandIns && !retargetCovers(c->gc, gcName);
  if (sHold && (c->flags & kPaper)) {
    // in a Bros. Attack or duo move (Mario and his brother): the model it started the attack with, all through it;
    // a remake one plays a move it has no clip for by its kind's stand-in rather than flipping to the GameCube's
    auto held = sHeld.emplace(file, !gcMove);
    if (held.second) {
      RLOG("rowcover hold %s: the %s model through the attack (first %s)", file, held.first->second ? "remake" :
           "GameCube", gcName);
    } else if (held.first->second && gcMove) {
      static std::unordered_map<std::string, bool> said;
      if (!said[std::string(file) + gcName]) {
        said[std::string(file) + gcName] = true;
        RLOG("rowcover hold %s %s: no remake clip, its kind's stand-in (no flip mid-attack)", file, gcName);
      }
    }
    if (!held.first->second) {
      if (view != nullptr) {
        gcDrawLog("char", std::string(file) + " " + gcName, "held GameCube through a Bros. attack (no remake clip)");
      }
      return 0;
    }
  } else if (gcMove) {
    if (view != nullptr) {
      gcDrawLog("char", std::string(file) + " " + gcName, "no remake clip for this move");
    }
    return 0;
  }
  if (view == nullptr) {
    return 1; // (a pass it isn't drawn in)
  }
  if (!sInBattleStage && portRemake3dRoomActive()) {
    lookFog(); // (over the fog remake_3d_pc.c set for this model: the room's, as the room has it)
  }
  const auto t0 = std::chrono::steady_clock::now();
  if (!(gcH > 0.5f && gcH < 5000.0f)) {
    gcH = 32.0f;
  }
  float f = frame;
  const PortRecipe* stepRecipe = nullptr;
  const PortRecipeAnim* step = a != nullptr && std::strcmp(how, "table") == 0
                                   ? recipeStep(*c, gcName, (c->flags & kBattle) != 0 || sInBattle, &stepRecipe)
                                   : nullptr;
  if (step != nullptr && a->frames > 0) {
    f = recipeFrame(*step, *a, frame); // a recipe pick: our clock on the remake clip
  } else if (a != nullptr && a->frames > 0) {
    f = a->loop ? std::fmod(f, a->frames) : std::fmin(f, a->frames);
  }
  static std::string lastLogged;
  if (envOn("TTYD_REMAKE_MODEL_LOG") && lastLogged != std::string(file) + gcName) {
    lastLogged = std::string(file) + gcName;
    RLOG("%s %s -> %s %s (%s)", file, gcName, m->file.c_str(), a ? a->name.c_str() : "-", how);
  }
  Pose p;
  std::vector<std::array<float, 12>> world;
  {
    // cross-fades: the player's rows (Mario, the Play-as picks), in the field, a change of clip on the same model
    // into its wait, walk or run fades $TTYD_REMAKE_XFADE frames (default 4; 0 = a cut, the old way); every other
    // change cuts. In battle a battle character's change between its talk and stay poses (GameCube T_ and S_) fades
    // $TTYD_REMAKE_XFADE_BTL frames (default 30; 0 = a cut); every other pose change cuts
    struct CharBlend {
      const Model* m = nullptr;
      const Anim* a = nullptr;
      char kind = 0; // the GameCube name's kind letter (T talk, S stay...)
      std::vector<std::array<float, 10>> last, from;
      int left = 0, n = 0;
    };
    static std::unordered_map<std::string, CharBlend> blends;
    auto envFrames = [](const char* name, int def) {
      const char* e = envGet(name);
      return e == nullptr || e[0] == '\0' ? def : std::max(0, std::atoi(e));
    };
    static const int fadeN = envFrames("TTYD_REMAKE_XFADE", 4);
    static const int fadeBtl = envFrames("TTYD_REMAKE_XFADE_BTL", 30);
    const char* us = std::strchr(gcName, '_');
    const char kind = us != nullptr && us[1] != '\0' ? us[1] : gcName[0];
    const bool player = std::strncmp(c->gc, "a_mario", 7) == 0 || (c->also != nullptr && std::strcmp(c->also, "a_mario") == 0);
    auto loco = [&](const Anim* x) {
      if (x == nullptr) {
        return false;
      }
      static const char* const kLoco[] = {"N_WaitA1", "#h83f8958fca94a795", "#h7e2726eb49dfb9fd", "#h8f8375eb07db803e",
                                          "#h402e08771180932e", "#ha47fa75a3e88d34e", "#h7060694f846f5ab8"};
      for (const char* n : kLoco) {
        if (rtNameEq(n, x->name.c_str())) {
          return true;
        }
      }
      // the back model's ヘロヘロ wait
      return x->name == "N_WaitB1" && m->file.find(rtNameOf("#ha3f8b6ccb37afa4d")) != std::string::npos;
    };
    const bool battle = sInBattle || (c->flags & kBattle) != 0;
    CharBlend* st = nullptr;
    if ((c->flags & kPaper) && ((!battle && player && fadeN > 0) || (battle && fadeBtl > 0))) {
      char key[64];
      std::snprintf(key, sizeof key, "|%p|%d", static_cast<void*>(view), sCharInst);
      st = &blends[std::string(file) + key];
      if (st->m != m) {
        st->left = 0; // another model (front/back, a pick): a cut, as a new chr
      } else if (st->a != a && !st->last.empty()) {
        const bool talk = (kind == 'T' || kind == 'S') && (st->kind == 'T' || st->kind == 'S');
        const int n = battle ? (talk ? fadeBtl : 0) : (loco(a) ? fadeN : 0);
        if (n > 0) {
          st->from = st->last;
          st->left = st->n = n;
        } else {
          st->left = 0; // a cut, as the remake's
        }
      }
    }
    const bool fading = st != nullptr && st->left > 0;
    const float w = fading ? float(st->n - st->left + 1) / float(st->n + 1) : 1.0f;
    poseEval(*m, a, f, p, world, nullptr, 0, fading ? &st->from : nullptr, w);
    if (st != nullptr) {
      if (fading) {
        st->left--;
      }
      st->m = m;
      st->a = a;
      st->kind = kind;
      st->last = p.local;
    }
  }
  // a map object's extras (remake_3d_objs.inc pass 3: the goal flag's two halves, colour variants, a lift);
  // $TTYD_REMAKE_OBJEXTRA=0 leaves them out (every colour kind the list's first, the goal pole drawn twice), for A/B
  static const bool extrasOn = [] {
    const char* e = envGet("TTYD_REMAKE_OBJEXTRA");
    return e == nullptr || e[0] != '0';
  }();
  const ObjExtra* x = (c->flags & kLit) && extrasOn ? objExtra(c->gc) : nullptr;
  if (x != nullptr && (x->only != nullptr || x->hide != nullptr)) {
    // (parents come before their children in the remake's skeletons, as poseEval takes them)
    std::vector<bool> inOnly(m->bones.size()), hidden(m->bones.size());
    for (size_t i = 0; i < m->bones.size(); i++) {
      const int par = m->bones[i].parent;
      const bool hasPar = par >= 0 && size_t(par) < i;
      inOnly[i] = x->only == nullptr || nameInList(m->bones[i].name, x->only) || (hasPar && inOnly[size_t(par)]);
      hidden[i] = nameInList(m->bones[i].name, x->hide) || (hasPar && hidden[size_t(par)]);
      if (!inOnly[i] || hidden[i]) {
        p.vis[i] = false;
      }
    }
  }
  // the remake's model at the GameCube model's place: its size, standing on its feet, turned as the game turns it
  const float k = rowScale(*c, *m, gcH);
  static std::set<std::string> sized;
  if (envOn("TTYD_REMAKE_MODEL_LOG") && sized.size() < 4096 && sized.insert(c->gc).second) {
    // each row's size once (judging sizes: drawn height in GameCube units = k x the remake model's height), beside
    // the GameCube model's own bounds: "FAR" outside 0.6-1.6x of them (the boss-size rows fail on it; a row sized by
    // a set height or another's model is measured against that)
    const float h = std::fmax(m->maxY - std::fmin(m->minY, 0.0f), 0.01f);
    const float ref = c->gcHeight > 0.0f ? c->gcHeight : gcH, ratio = k * h / ref;
    RLOG("size %s: k %.3f (%s), remake height %.2f, drawn %.2f GameCube units, GameCube height %.2f, ratio %.2f %s",
         c->gc, k, uniformSize(*c) ? "shared" : "fit", h, k * h, ref, ratio,
         wholeScalePart(*c) ? "part" : ratio >= 0.6f && ratio <= 1.6f ? "ok" : "FAR");
  }
  Mtx place, t;
  PSMTXCopy(matrix, place);
  // on stairs the automatic floor fit left as drawn (remake treads on a GameCube ramp): the feet on the visible tread;
  // on a placed object (a lift, a crate) on its visible top, eased per pose (remake_autofit.inc, remake_objfeet.inc;
  // 0 elsewhere, and with $TTYD_REMAKE_AUTOFIT off)
  place[1][3] += objfeetDrawn(place[0][3], place[1][3], place[2][3]);
  PSMTXRotRad(t, 'y', rotY * 3.14159265f / 180.0f);
  PSMTXConcat(place, t, place);
  // a recipe pick's body offsets (Goombella's headbutt tilt, Yoshi's lean, squashes), in the card's units
  if (Mtx body; step != nullptr && stepRecipe != nullptr &&
                recipeBodyMtx(*stepRecipe, *step, a != nullptr && a->loop, frame, body)) {
    PSMTXScale(t, scale, scale, scale);
    PSMTXConcat(place, t, place);
    PSMTXConcat(place, body, place);
    PSMTXScale(t, k, k, k);
    PSMTXConcat(place, t, place);
    static std::string said;
    if (envOn("TTYD_REMAKE_MODEL_LOG") && said != std::string(file) + gcName) {
      said = std::string(file) + gcName;
      RLOG("[animaudit] recipe add %s %s: body offsets on the whole model", file, gcName);
    }
  } else {
    PSMTXScale(t, scale * k, scale * k, scale * k);
    PSMTXConcat(place, t, place);
  }
  if (const float lift = rowLift(*c, *m); lift != 0.0f) {
    PSMTXTrans(t, 0.0f, lift, 0.0f);
    PSMTXConcat(place, t, place);
  }
  if (x != nullptr && x->dy != 0.0f) {
    PSMTXTrans(t, 0.0f, x->dy, 0.0f);
    PSMTXConcat(place, t, place);
  }
  DrawOpts o;
  o.paper = (c->flags & kPaper) != 0;
  o.lit = (c->flags & kLit) != 0;
  o.object = o.lit;
  o.character = !envOn("TTYD_REMAKE_CHARSHADOW"); // (=1: the remake's own shadow decal too, the old way)
  o.capture = sCapture;
  if (tint != nullptr) {
    o.tint = GXColor{tint[0], tint[1], tint[2], tint[3]};
  }
  // the colour variant as a placed record's ("_red": shapeTexName picks the red albedo from the pattern list)
  const bool variant = x != nullptr && x->variant != nullptr && sDrawVariant.empty();
  if (variant) {
    sDrawVariant = std::string("_") + rtNameOf(x->variant);
  }
  sTintKey = tintKey;
  sTintRow = c->model;
  drawModel(*m, p, world, place, o, view);
  sTintKey.clear();
  if (x != nullptr && x->with != nullptr) {
    if (Model* w = modelFor(x->with, objectRowSets(x->with).c_str(), true)) {
      Pose wp;
      std::vector<std::array<float, 12>> ww;
      poseEval(*w, animNamed(*w, "C1"), 0.0f, wp, ww);
      drawModel(*w, wp, ww, place, o, view);
    }
  }
  if (variant) {
    sDrawVariant.clear();
  }
  sModelAcc += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  return 1;
}

int portRemake3dCharCapture(const char* file, const char* anim, float frame, float (*matrix)[4], float (*view)[4],
                            float gcH, float scale) {
  // (a character row only: an object's lit draw has no paper form)
  const CharRow* c = charRow(file, anim);
  if (c == nullptr || !(c->flags & kPaper) || view == nullptr) {
    return 0;
  }
  static const unsigned char white[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  sCapture = true;
  const int drawn = portRemake3dCharDraw(file, anim, frame, matrix, view, gcH, 0.0f, scale, white);
  sCapture = false;
  if (drawn && envOn("TTYD_REMAKE_MODEL_LOG")) {
    static std::unordered_map<std::string, bool> said;
    if (!said[std::string(file) + anim]) {
      said[std::string(file) + anim] = true;
      RLOG("paper capture %s %s: the remake model in the paper form", file, anim);
    }
  }
  return drawn;
}

void portRemake3dCharTint(const int* rgb, int n) {
  sTintGiven = rgb != nullptr && n > 0;
  for (int i = 0; i < rtint::kSlots; i++) {
    sTintColours[i] = sTintGiven && i < n ? rgb[i] : -1;
  }
}

void portRemake3dCharInstance(int id) { sCharInst = id; }

void portRemake3dStats(double* modelUs, double* mapUs) {
  if (modelUs) *modelUs = sModelUs;
  if (mapUs) *mapUs = sMapUs;
}

} // extern "C"

// ---------------------------------------------------------------------------------------- remake maps ---

namespace {

// a GameCube map object drawn as one of the remake's separate objects (mobj/, gobj/), at its place
struct Swap {
  const char* part;  // the GameCube object (its joint's name)
  const char* model; // the remake model under the folder, without ".bfres.zst"
  const char* tex;   // texture sets, ';'-separated ("" none)
  float scale;       // times the room's scale (0: 1)
  float rotY;        // degrees, turned on its place
  float dy;          // moved up (GameCube units)
  float dx, dz;      // moved along the part's own x and z (its units): where the remake places it differs (aaa_00's
                     // curtain trees stand 4 nearer the house than the GameCube's)
  // model "": the part isn't drawn and nothing stands for it (the leaves of a GameCube tree the remake's one tree,
  // swapped onto its trunk, replaces)
};
// a remake bone that follows a GameCube part: hidden (with its subtree) while the game doesn't draw the part (a
// script hid it, or the camera's view left it out); the part is a joint's name as the keep lists use them. "!part":
// drawn only while the game doesn't draw the part (a broken state the GameCube shows by hiding the whole one);
// "@story:LO-HI" / "@story!:LO-HI": by the story alone (see StoryGate)
struct HideLink {
  const char* part;
  const char* bone;
};
struct Room {
  const char* map;       // the GameCube room
  const char* remake;    // the remake's file (map/field/<name>.bfres.zst)
  float scale;           // remake units to GameCube map units
  float tx, ty, tz;      // then moved
  float rotY;            // degrees
  const char* const* keep; // GameCube objects the scripts move or hide: still drawn as the GameCube's
  const Swap* swaps;       // GameCube objects drawn as the remake's objects (nullptr-ended), or nullptr
  const char* const* hide; // the remake's bones never drawn (with what hangs from them; another time of day, a
                           // story state the GameCube draws itself), nullptr-ended, or nullptr
  const HideLink* links;   // the remake's bones drawn only while a GameCube part is ({}-ended), or nullptr
  const char* const* claims; // the remake's placed objects (data_Mobj record names) the room leaves out, as a
                             // GameCube part it keeps or swaps stands for them (nullptr-ended), or nullptr
  const char* const* shows;  // the remake's placed objects hidden until its own scripts show them (the word at +48)
                             // that the room draws anyway, as the port's code for the room plays their part
                             // (end_00's credits spotlight: port/remake_end.h), nullptr-ended, or nullptr
};
#define REMAKE_ROOM_HIDE 1
#define REMAKE_ROOM_CLAIMS 1
#define REMAKE_ROOM_SHOWS 1
#include "../../src/common/remake_3d_rooms.inc"

std::unique_ptr<Model> sRoomModel;
const Room* sRoom = nullptr;
std::string sRoomName;
Pose sRoomPose;
std::vector<std::array<float, 12>> sRoomWorld;
// where each swapped object was last seen (its world matrix, the bounds' bottom middle) and on which frame
struct Placed {
  const Swap* swap;
  std::array<float, 12> at;
  unsigned frame;
};
std::vector<Placed> sPlaced;
// flowers: the remake's field rooms hold no flower placements (data/map/<room> has none; its grass boxes cover the
// whole meadow), so the GameCube room's own flowers say where. The remake's meadow flowers are the petal rings
// built into its tall tufts, the fourth to seventh (mapping audit), drawn in the atlas's cyan key square, which the remake's
// shader colours. The rule: one flowered tuft per GameCube flower, at its
// position, its key painted that flower's colour; the box fill leaves those tufts out where these stand (grassLoad).
// The colour is read from the player's disc at room load (flowersOf, port/remake_flowers.h: per GameCube part, its
// petals' vertex colour on the white flower of the hei_ine_hana / nok_ine_03 sheet). The tuft's size is the box
// fill's tall size (a GUESS); a joint holding a whole flower bed (nok_00 S_hana_04..07) still gets one tuft (thin).
// TTYD_REMAKE_FLOWERS=0 turns it off; TTYD_REMAKE_GRASSKEY=0 shows the raw cyan key.
// A part is a flower when the room's read flowers have a row for it (not by its group: several groups mix flowers
// and plain grass on one sheet, and nok_01's flowers hang right under world_root).
struct DecoKind {
  const char* area;      // the GameCube area
  const char* models[4]; // the remake's flowered tufts (one per part by its name's hash)
  float scale;           // of a tuft, against the room's scale
};
const DecoKind kDecoKinds[] = {
    {"hei",
     {"gobj/Common/#h6f9efe783e722bfb", "gobj/Common/#h6f9efd783e722a48", "gobj/Common/#h6f9f00783e722f61", "gobj/Common/#h6f9eff783e722dae"},
     0.65f},
    {"nok",
     {"gobj/Common/#h6f9efe783e722bfb", "gobj/Common/#h6f9efd783e722a48", "gobj/Common/#h6f9f00783e722f61", "gobj/Common/#h6f9eff783e722dae"},
     0.65f},
};
struct FlowerColour {
  std::string room;
  std::string part;
  uint8_t r, g, b;
  int guess;
};
// a room's flowers, read from the player's own disc the first time the room asks (port/remake_flowers.h: the
// petals' vertex colours, never committed), kept for the session; only rooms of an area in kDecoKinds
struct RoomFlowers {
  std::vector<FlowerColour> rows;
  std::unordered_map<std::string, const FlowerColour*> byPart;
};
const RoomFlowers& flowersOf(const std::string& room) {
  static std::unordered_map<std::string, RoomFlowers> rooms;
  const auto it = rooms.find(room);
  if (it != rooms.end()) {
    return it->second;
  }
  RoomFlowers& rf = rooms[room];
  static const bool off = envOff("TTYD_REMAKE_FLOWERS");
  bool area = false;
  for (const DecoKind& k : kDecoKinds) {
    area = area || room.compare(0, std::strlen(k.area), k.area) == 0;
  }
  if (off || !area || room.size() > 32) {
    return rf;
  }
  const std::string path = "/m/" + room + "/d";
  DVDFileInfo info;
  if (!DVDOpen(path.c_str(), &info)) {
    RLOG("flowers %s: no %s on the disc", room.c_str(), path.c_str());
    return rf;
  }
  const s32 length = static_cast<s32>(info.length);
  std::vector<uint8_t> bytes(size_t((length + 31) & ~31));
  const bool read = DVDReadPrio(&info, bytes.data(), static_cast<s32>(bytes.size()), 0, 2) >= length;
  DVDClose(&info);
  if (!read) {
    RLOG("flowers %s: %s could not be read", room.c_str(), path.c_str());
    return rf;
  }
  bytes.resize(size_t(length));
  for (const PortRemakeFlower& f : portRemakeFlowersRead(bytes.data(), bytes.size())) {
    rf.rows.push_back(FlowerColour{room, f.part, f.r, f.g, f.b, f.guess});
  }
  for (const FlowerColour& f : rf.rows) {
    rf.byPart.emplace(f.part, &f); // (the first of a name, as the old table)
  }
  RLOG("flowers %s: %zu read from the disc's map", room.c_str(), rf.rows.size());
  return rf;
}
// a room's part -> its row
const FlowerColour* flowerRow(const std::string& room, const char* part) {
  const RoomFlowers& rf = flowersOf(room);
  const auto it = rf.byPart.find(part);
  return it == rf.byPart.end() ? nullptr : it->second;
}
struct Deco {
  const DecoKind* kind;
  const FlowerColour* colour;
  float pos[3];
  unsigned frame;
};
std::unordered_map<std::string, Deco> sDecos; // by the GameCube part's name
std::string sLeafName;                        // the last drawn GameCube part (its groups are reported after it)
float sLeafPos[3]{};
GXColor sRoomTint{0xFF, 0xFF, 0xFF, 0xFF}; // the map's scripted blend colours (portRemake3dRoomTint)
// the room's hidden bones: always (Room::hide) and by a GameCube part (Room::links), and the parts' last frame drawn
std::vector<bool> sRoomVisBase;
std::vector<int> sHideAlways;
std::vector<std::pair<std::string, int>> sHideLinks;
// a link whose part starts with '!': the bone shows only once a script has hidden that part (MAPOBJ_FLAG_HIDE on its
// MapObject, whose first word is the flags), the after-state of something that breaks; read from the flag, not from
// drawing, so the camera leaving the part out doesn't show it
std::vector<std::pair<std::string, int>> sHideLinksAfter;
std::unordered_map<std::string, unsigned> sPartSeen;
// a link whose part is "@story:LO-HI" (or "@story!:LO-HI"): the bone is drawn while the story (GSW 0) is within
// LO..HI inclusive (or outside it), even where the remake's rest pose hides it, and hidden otherwise. For a state the
// remake's own scripts switch by story where no GameCube part marks it (the aji alarm at 376).
struct StoryGate {
  int lo, hi;
  bool outside;
  int bone;
};
std::vector<StoryGate> sStoryGates;
std::string sPlacedGate; // a link with the bone "@placed": the room's placed objects show only while this part does
// a link with the bone "@root": the remake room moves as this GameCube part moves (a train car's sway, "yure"): its
// world matrix as first seen and now
std::string sRootFollow;
bool sRootBaseOk = false;
Mtx sRootBase, sRootNow;
// walls that give way to the camera: the GameCube room hides its near walls each frame (las_10.c temae_kesu shows
// only the walls of the camera's octant and its two neighbours, the far side; S14/S115/S116_hashira likewise), and
// the remake's mesh holds the same walls as its own groups (eight walls around the tower, the pillars at its
// front). A group shows only while its middle lies within 67.5 degrees of the camera's look across the ring's
// middle (3 of 8 octants, as the GameCube's). The ring is the first `ring` groups; the rest follow the same rule.
struct CamSide {
  const char* map;
  int ring;
  const char* bones[12];
};
const CamSide kCamSide[] = {
    {"las_10",
     8,
     {"#h73a8ccf0b7d7aef6", "#h73a8cbf0b7d7ad43", "#h73a8caf0b7d7ab90", "#h73a8d1f0b7d7b775", "#h73a8d0f0b7d7b5c2", "#h73a8cff0b7d7b40f", "#h73a8cef0b7d7b25c", "#h73a8d5f0b7d7be41",
      "#he36e34b509a786e4", nullptr}},
};
struct CamSideBone {
  int bone;
  float mid[3]; // the group's middle in the room model's space
};
std::vector<CamSideBone> sCamSide;
int sCamSideRing = 0;
int sCamSideLog = 0;       // changes of the camera-side choice still to log after a room loads (diagnosis)
std::string sCamSideLast; // the hidden groups last logged

int boneIndex(const Model& m, const char* name) {
  name = rtNameOf(name);
  for (size_t i = 0; i < m.bones.size(); i++) {
    if (m.bones[i].name == name) {
      return int(i);
    }
  }
  return -1;
}

// see-through bones: the remake's copy of a GameCube part the GameCube draws see-through (las_10's near doors: blend
// mode 2 and vertex alpha 153), drawn blended at that alpha with what hangs from it. The table names them per room
// (filled from the remake owner's bisect); $TTYD_REMAKE_FADE="Bone:alpha,Bone2:alpha" adds some for tests.
struct BoneFade {
  const char* map;
  const char* bone;
  uint8_t alpha;
};
const BoneFade kBoneFade[] = {
    {nullptr, nullptr, 0},
};
std::vector<uint8_t> sBoneFade; // per room bone (empty: none in this room)

void fadeSetup() {
  sBoneFade.clear();
  std::vector<std::pair<std::string, int>> picks;
  for (const BoneFade* f = kBoneFade; f->map != nullptr; f++) {
    if (std::strcmp(f->map, sRoom->map) == 0) {
      picks.emplace_back(f->bone, f->alpha);
    }
  }
  if (const char* e = envGet("TTYD_REMAKE_FADE"); e != nullptr) {
    std::string all = e;
    size_t at = 0;
    while (at < all.size()) {
      size_t c = all.find(',', at);
      const std::string one = all.substr(at, c == std::string::npos ? std::string::npos : c - at);
      const size_t colon = one.find(':');
      if (colon != std::string::npos) {
        picks.emplace_back(one.substr(0, colon), std::clamp(std::atoi(one.c_str() + colon + 1), 0, 255));
      }
      at = c == std::string::npos ? all.size() : c + 1;
    }
  }
  const size_t nb = sRoomModel->bones.size();
  for (const auto& [name, alpha] : picks) {
    const int gb = boneIndex(*sRoomModel, name.c_str());
    if (gb < 0) {
      RLOG("%s: no bone %s to see through", sRoom->map, name.c_str());
      continue;
    }
    if (sBoneFade.empty()) {
      sBoneFade.assign(nb, 0xFF);
    }
    for (size_t b = 0; b < nb; b++) {
      for (int up = int(b); up >= 0; up = sRoomModel->bones[size_t(up)].parent) {
        if (up == gb) {
          sBoneFade[b] = uint8_t(std::min<int>(sBoneFade[b], alpha));
          break;
        }
      }
    }
    RLOG("%s: bone %s seen through at %d", sRoom->map, name.c_str(), alpha);
  }
}

// sections at their own heights: a remake bone (and what hangs from it) raised by dy GameCube units in one GameCube
// room, where the remake built that floor at another height than the GameCube's (the alignment check's per-section
// findings, REMAKE_ALIGN.md: each bone's floor offset agrees over 70-100% of where it meets a GameCube floor, so the
// one move fixes it; dy = -(remake - GameCube)). Mario walks on the GameCube's collision, so its floors set the height.
// $TTYD_REMAKE_NOMOVE=1: none; $TTYD_REMAKE_MOVE="Bone:dy,...": more (tests).
struct BoneMove {
  const char* map;
  const char* bone;
  float dy;
  bool bent = false; // (the old whole-bone move of a part kVertBend now bends: used only with $TTYD_REMAKE_BEND=0)
};
const BoneMove kBoneMove[] = {
    {"las_09", "#h7fa04ca1c06fbcad", -13.2f},     {"las_09", "#h39558964e570a58f", -8.1f},  {"las_09", "#h39558c64e570aaa8", -9.3f},
    {"las_09", "#hdced1771de5afd60", -9.5f},   {"las_09", "#h43f6f4ef2cd337f6", -9.3f}, {"las_09", "#hdced1871de5aff13", -6.5f},
    {"las_09", "#h39558464e5709d10", -5.7f},    {"las_09", "#h6306b7734b54b19e", 6.2f},  {"las_09", "#h553e8ac7b460dd4b", 6.2f},
    {"las_09", "#hd3b04de86646b664", 6.2f},    {"eki_02", "#h06f3a4592d29629f", -7.5f},     {"eki_02", "#h06f3a5592d296452", -7.5f},
    {"eki_02", "Stairs", 16.4f, true},  {"pik_01", "#h4eaceec3896cc9fa", -19.0f, true}, {"pik_01", "#h96ee01edf0c857e6", -19.0f, true},
    {"tik_02", "#hd2027a13cc712f9a", 21.4f},         {nullptr, nullptr, 0.0f},
};
#include "remake_floorfit.inc" // kFloorFit: the measured per-bone floor fits (drawn only)
#include "remake_floorfit_col.inc" // kFloorFitCol: more of them, from the collision owner's drawn-floor pass
bool sBonesMoved = false; // the room's pose holds moves (evaluated again before the next room's)

// stairs at the GameCube's heights by bending them, not lifting them whole: each vertex of a bone's subtree gets a
// new GameCube height from a piecewise-linear map of its own (points y -> y', a plain shift past the end points),
// so a stair's treads, its brick sides, its rail and the black fill behind it all keep meeting. The whole-bone moves
// they replace left gaps: eki_02's Stairs +16.4 showed the black cover fill (a stair-profile face at z 23 under
// the treads) through the holes between the raised treads and the unmoved wall sides; pik_01's stairs and entrance
// -19 dropped the treads below the unmoved riser layers (dark grey faces over every step) and left the
// shrine's walls and pillars standing 19 above the carpet (a strip open behind the landing).
// The maps come from the GameCube's hit floors under the remake's (align/prof.py): eki_02's treads 6.7, 25.4 ... 101.8, 120.3 stand on a_kaidan's 20, 40 ... 120, 140 (a 20/19 slope);
// pik_01's 14.4, 24.1, 34 (landing, carpet) on polySurface502's 5, 10, 15 (ground -6 kept, the roof from 184 up kept,
// the walls and pillars between stretched 1.13 to meet both). Moves are in GameCube units, as kBoneMove's.
// The deepest row naming a bone above (or at) a shape's bone wins; a row with no points leaves its subtree alone (the
// shrine's ground pillars: their bases stay unsquashed). $TTYD_REMAKE_BEND=0: none (the old whole-bone moves).
struct VertBend {
  const char* map;
  const char* bone;
  float box[6];      // GameCube x0, x1, y0, y1, z0, z1 a vertex must be in to bend (all 0: any)
  int n;             // points (0: this subtree left alone)
  float pts[4][2];   // GameCube y -> y, rising
  int story = 0;     // only from this story step on (read when the room loads; 0: always)
};
const VertBend kVertBend[] = {
    {"eki_02", "Stairs", {}, 3, {{-13.0f, -20.0f}, {6.7f, 20.0f}, {120.3f, 139.6f}}},
    {"eki_02", "#h1b8f6ddbc356b76c", {}, 3, {{-13.0f, -20.0f}, {6.7f, 20.0f}, {120.3f, 139.6f}}},
    {"eki_02", "#h2b5f28824b1590a8", {}, 3, {{-13.0f, -20.0f}, {6.7f, 20.0f}, {120.3f, 139.6f}}},
    {"eki_02", "Black", {-637.0f, -423.0f, -16.0f, 125.0f, -33.0f, 30.0f}, 3,
     {{-13.0f, -20.0f}, {6.7f, 20.0f}, {120.3f, 139.6f}}},
    // the brick skirting (Tile) along the lower floor, which the floors lower 7.5 (kBoneMove): with it, so it stands
    // on the floor again (the walls behind reach down to -13, below the skirting's lowered top, so no gap opens);
    // the upper floor's skirting (y 140..152) stays
    {"eki_02", "Tile", {-680.0f, -170.0f, -16.0f, 0.0f, -110.0f, 200.0f}, 2, {{-13.0f, -20.5f}, {-3.0f, -10.5f}}},
    {"pik_01", "#h16de86e6a349b0ba", {-300.0f, 533.0f, -200.0f, 400.0f, -700.0f, 300.0f}, 3,
     {{-6.0f, -6.0f}, {34.0f, 15.0f}, {184.0f, 184.0f}}},
    {"pik_01", "#hed8de813e1ec5a40", {}, 0, {}},
    {"pik_01", "#h7790dd5e17fa63fa", {}, 0, {}},
    {"pik_01", "#hed8deb13e1ec5f59", {}, 0, {}},
    {"pik_01", "#h7790dc5e17fa6247", {}, 0, {}},
    {"pik_01", "#h947bccc8e49db169", {}, 0, {}},
    {"pik_01", "#h258befe2be778e8b", {}, 0, {}},
    {"pik_01", "#h947bcdc8e49db31c", {}, 0, {}},
    {"pik_01", "#h258bf4e2be77970a", {}, 0, {}},
    // las_26's secret room floor after Grodus (STORY_STG8_15_GRODUS, 400): the GameCube swaps S_yukamae (y 0) for
    // S_yukaato, the broken floor (its pieces at y 0 around a hole down to y -100, x 900..1462; las_26.c's init, a
    // load-time swap), and Mario walks down into the hole; the remake has one floor (Secretroom's, one shape with the
    // room's walls). Its floor vertices in that stretch go down 104 with the walls' feet, under the GameCube's broken
    // floor, which draws there in the remake's light (kOverlayGroups): nothing of the remake's floor stays above
    // where Mario walks, and the walls reach the hole's bottom.
    {"las_26", "#h796770777ea54b2e", {899.5f, 1470.0f, -3.0f, 3.0f, -230.0f, 90.0f}, 2, {{-3.0f, -107.0f}, {3.0f, -101.0f}}, 400},
    {nullptr, nullptr, {}, 0, {}},
};
// the shapes bent now, with their own positions and bounds (put back before another room's bends; forgotten, not
// put back, when the room model itself goes)
struct BentShape {
  Shape* s;
  std::vector<float> pos;
  float lo[3], hi[3];
  std::vector<float> nrm;
};
std::vector<BentShape> sBent;

void bendForget() {
  sBent.clear();
}

float bendMap(const VertBend& vb, float y) {
  if (y <= vb.pts[0][0]) {
    return y + vb.pts[0][1] - vb.pts[0][0];
  }
  for (int i = 1; i < vb.n; i++) {
    if (y <= vb.pts[i][0]) {
      const float a = vb.pts[i - 1][0], b = vb.pts[i][0];
      return vb.pts[i - 1][1] + (y - a) * (vb.pts[i][1] - vb.pts[i - 1][1]) / (b - a);
    }
  }
  return y + vb.pts[vb.n - 1][1] - vb.pts[vb.n - 1][0];
}

// the map's slope at y (dy'/dy; 1 past the end points): how much the bend stretches there
float bendSlope(const VertBend& vb, float y) {
  if (y <= vb.pts[0][0]) {
    return 1.0f;
  }
  for (int i = 1; i < vb.n; i++) {
    if (y <= vb.pts[i][0]) {
      return (vb.pts[i][1] - vb.pts[i - 1][1]) / (vb.pts[i][0] - vb.pts[i - 1][0]);
    }
  }
  return 1.0f;
}

// (sRoomWorld holds the rest pose here: before this room's moves)
void bendSetup() {
  for (BentShape& b : sBent) {
    if (!b.nrm.empty()) {
      b.s->nrm = std::move(b.nrm);
    }
    b.s->pos = std::move(b.pos);
    std::memcpy(b.s->lo, b.lo, sizeof b.lo);
    std::memcpy(b.s->hi, b.hi, sizeof b.hi);
  }
  sBent.clear();
  if (envOff("TTYD_REMAKE_BEND") || envOn("TTYD_REMAKE_NOMOVE")) {
    return;
  }
  Model& m = *sRoomModel;
  std::vector<std::pair<const VertBend*, int>> rows; // (the row, its bone)
  for (const VertBend* vb = kVertBend; vb->map != nullptr; vb++) {
    if (std::strcmp(vb->map, sRoom->map) == 0 && (vb->story == 0 || swStoryPeek() >= vb->story)) {
      const int b = boneIndex(m, vb->bone);
      if (b < 0) {
        RLOG("%s: no bone %s to bend", sRoom->map, vb->bone);
      } else {
        rows.emplace_back(vb, b);
      }
    }
  }
  if (rows.empty()) {
    return;
  }
  const float k = sRoom->scale != 0.0f ? sRoom->scale : 1.0f;
  const float ry = sRoom->rotY * 3.14159265f / 180.0f, c = std::cos(ry), sn = std::sin(ry);
  int bentShapes = 0, bentVerts = 0;
  for (Shape& s : m.shapes) {
    if (s.skin >= 2 || s.pos.empty() || s.bone < 0 || size_t(s.bone) >= sRoomWorld.size()) {
      continue;
    }
    const VertBend* vb = nullptr;
    int best = 1 << 30;
    for (const auto& [row, rb] : rows) {
      int d = 0;
      for (int up = s.bone; up >= 0; up = m.bones[size_t(up)].parent, d++) {
        if (up == rb) {
          if (d < best) {
            best = d;
            vb = row;
          }
          break;
        }
      }
    }
    if (vb == nullptr || vb->n < 2) {
      continue;
    }
    const auto& w = sRoomWorld[size_t(s.bone)];
    // the bone's 3x3 inverted: a model-space step up in its own space
    const float a00 = w[0], a01 = w[1], a02 = w[2], a10 = w[4], a11 = w[5], a12 = w[6], a20 = w[8], a21 = w[9],
                a22 = w[10];
    const float det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    if (std::fabs(det) < 1e-12f) {
      continue;
    }
    // (the inverse; its middle column is a model-space step up in the bone's own space)
    const float inv[9] = {(a11 * a22 - a12 * a21) / det, (a02 * a21 - a01 * a22) / det, (a01 * a12 - a02 * a11) / det,
                          (a12 * a20 - a10 * a22) / det, (a00 * a22 - a02 * a20) / det, (a02 * a10 - a00 * a12) / det,
                          (a10 * a21 - a11 * a20) / det, (a01 * a20 - a00 * a21) / det, (a00 * a11 - a01 * a10) / det};
    const float up[3] = {inv[1], inv[4], inv[7]};
    const bool boxed = vb->box[0] != 0.0f || vb->box[1] != 0.0f || vb->box[4] != 0.0f || vb->box[5] != 0.0f;
    // normals too, unless $TTYD_REMAKE_BENDNRM=0: a stretch a along y turns a normal (nx, ny, nz) to (nx, ny / a, nz)
    // (the inverse transpose), so the slanted faces the bend tilts (pik_01's squashed stair mask and step bevels) light
    // at their new slope; flat and upright faces keep theirs. Per vertex from its own normal, so the remake's smoothing
    // stays (a rebuild from the faces would have lost it).
    static const bool bendNrm = !envOff("TTYD_REMAKE_BENDNRM");
    const bool doNrm = bendNrm && s.nrm.size() == s.pos.size();
    BentShape saved{&s, s.pos, {s.lo[0], s.lo[1], s.lo[2]}, {s.hi[0], s.hi[1], s.hi[2]}, {}};
    if (doNrm) {
      saved.nrm = s.nrm;
    }
    int nv = 0;
    for (size_t v = 0; v + 2 < s.pos.size(); v += 3) {
      const float* p = &saved.pos[v];
      const float mx = w[0] * p[0] + w[1] * p[1] + w[2] * p[2] + w[3];
      const float my = w[4] * p[0] + w[5] * p[1] + w[6] * p[2] + w[7];
      const float mz = w[8] * p[0] + w[9] * p[1] + w[10] * p[2] + w[11];
      const float gx = sRoom->tx + k * (c * mx + sn * mz), gy = sRoom->ty + k * my,
                  gz = sRoom->tz + k * (-sn * mx + c * mz);
      if (boxed && (gx < vb->box[0] || gx > vb->box[1] || gy < vb->box[2] || gy > vb->box[3] || gz < vb->box[4] ||
                    gz > vb->box[5])) {
        continue;
      }
      const float d = (bendMap(*vb, gy) - gy) / k;
      if (d == 0.0f) {
        continue;
      }
      for (int i = 0; i < 3; i++) {
        s.pos[v + size_t(i)] += up[i] * d;
      }
      const float a = bendSlope(*vb, gy);
      if (doNrm && a > 1e-4f && a != 1.0f) {
        const float* n = &saved.nrm[v];
        const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        // to model space, the stretch's inverse transpose, back to the bone's space; its length kept
        float t[3];
        for (int i = 0; i < 3; i++) {
          t[i] = w[size_t(i * 4)] * n[0] + w[size_t(i * 4 + 1)] * n[1] + w[size_t(i * 4 + 2)] * n[2];
        }
        t[1] /= a;
        float o[3];
        for (int i = 0; i < 3; i++) {
          o[i] = inv[i * 3] * t[0] + inv[i * 3 + 1] * t[1] + inv[i * 3 + 2] * t[2];
        }
        const float ol = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        if (ol > 1e-12f && len > 1e-12f) {
          for (int i = 0; i < 3; i++) {
            s.nrm[v + size_t(i)] = o[i] * (len / ol);
          }
        }
      }
      nv++;
    }
    if (nv == 0) {
      continue;
    }
    for (int i = 0; i < 3; i++) {
      s.lo[i] = s.hi[i] = s.pos[size_t(i)];
    }
    for (size_t v = 0; v + 2 < s.pos.size(); v += 3) {
      for (int i = 0; i < 3; i++) {
        s.lo[i] = std::fmin(s.lo[i], s.pos[v + size_t(i)]);
        s.hi[i] = std::fmax(s.hi[i], s.pos[v + size_t(i)]);
      }
    }
    sBent.push_back(std::move(saved));
    bentShapes++;
    bentVerts += nv;
  }
  RLOG("%s: %d shapes bent (%d vertices) to the GameCube's stair heights", sRoom->map, bentShapes, bentVerts);
}
#include "remake_floorbend.inc" // kFloorBend: drawn bones bent onto the GameCube's floor (floorBendArm/Tick)
#include "remake_autofit.inc"   // the automatic floor fit, every room ($TTYD_REMAKE_AUTOFIT=1, prototype)
#include "remake_wallfit.inc"  // the automatic wall fit, every room ($TTYD_REMAKE_WALLFIT=1, prototype)

std::string roomClipName(); // (below, with the records' states: the room model's own resting clip, "" none)
void moveSetup() {
  std::vector<std::pair<std::string, float>> picks;
  const bool bend = !envOff("TTYD_REMAKE_BEND");
  if (!envOn("TTYD_REMAKE_NOMOVE")) {
    for (const BoneMove* mv = kBoneMove; mv->map != nullptr; mv++) {
      if (std::strcmp(mv->map, sRoom->map) == 0 && !(bend && mv->bent)) {
        picks.emplace_back(mv->bone, mv->dy);
      }
    }
    if (!envOff("TTYD_REMAKE_FLOORFIT")) {
      for (const BoneMove* mv = kFloorFit; mv->map != nullptr; mv++) {
        if (std::strcmp(mv->map, sRoom->map) == 0) {
          picks.emplace_back(mv->bone, mv->dy);
        }
      }
      for (const BoneMove* mv = kFloorFitCol; mv->map != nullptr; mv++) {
        if (std::strcmp(mv->map, sRoom->map) == 0) {
          picks.emplace_back(mv->bone, mv->dy);
        }
      }
    }
  }
  if (const char* e = envGet("TTYD_REMAKE_MOVE"); e != nullptr) {
    std::string all = e;
    size_t at = 0;
    while (at < all.size()) {
      size_t c = all.find(',', at);
      const std::string one = all.substr(at, c == std::string::npos ? std::string::npos : c - at);
      const size_t colon = one.find(':');
      if (colon != std::string::npos) {
        picks.emplace_back(one.substr(0, colon), float(std::atof(one.c_str() + colon + 1)));
      }
      at = c == std::string::npos ? all.size() : c + 1;
    }
  }
  // the room script's resting clip for the room model itself (nodeStatesApply's "@map" row), when it moves
  // bones: the room posed at its first frame; else the rest pose (again, when the last room's moves are on)
  const Anim* clip = nullptr;
  if (!envOff("TTYD_REMAKE_NODES")) {
    const std::string want = roomClipName();
    for (const Anim& an : sRoomModel->anims) {
      clip = clip == nullptr && !want.empty() && an.name == want && !an.bones.empty() ? &an : clip;
    }
  }
  if (sBonesMoved || clip != nullptr) {
    poseEval(*sRoomModel, clip, 0, sRoomPose, sRoomWorld); // (the rest pose again: the last room's moves off)
    sBonesMoved = clip != nullptr;
    if (clip != nullptr) {
      RLOG("%s: the room posed by its clip %s (%zu bones)", sRoom->map, clip->name.c_str(), clip->bones.size());
    }
  }
  bendSetup();
  floorBendArm();
  autofit::arm();
  wallfit::arm();
  const float k = sRoom->scale != 0.0f ? sRoom->scale : 1.0f;
  const size_t nb = sRoomModel->bones.size();
  for (const auto& [name, dy] : picks) {
    const int gb = boneIndex(*sRoomModel, name.c_str());
    if (gb < 0) {
      RLOG("%s: no bone %s to move", sRoom->map, name.c_str());
      continue;
    }
    for (size_t b = 0; b < nb && b < sRoomWorld.size(); b++) {
      for (int up = int(b); up >= 0; up = sRoomModel->bones[size_t(up)].parent) {
        if (up == gb) {
          sRoomWorld[b][7] += dy / k; // (row 1, column 3 of the 3x4: model y; the room turns only about y)
          break;
        }
      }
    }
    sBonesMoved = true;
    RLOG("%s: bone %s moved %.1f up", sRoom->map, name.c_str(), dy);
  }
}

void sweepRelink(); // the kept-GameCube sweep's room pieces linked again (below, keepSweep)

void nodeStatesApply(); // (below, with the records' states)

// A linked bone follows its GameCube part both ways (playtest 11-24, gon_04's paper bridges): the room script's load
// state (nodeStatesApply: a bone hidden at story 47, before the switch) or the model's rest hid the bone, or a bone
// above it, for the whole visit, and the link can only hide: the switch showed tuuro_02 and turned its collision on,
// and Mario walked on a bridge that never drew until the room was entered again. Every link-driven bone (and the path
// down to it) is taken out of the always-hidden list and the rest's hiding; the link then shows it exactly while its
// part is up. Everything else under a bone opened on the way stays hidden. Bones named for off-screen use are left alone
// (the remake's paper-capture copies, never the thing itself). $TTYD_REMAKE_LINKLEAD=0: off (as before)
void linksLead() {
  static const bool off = envOff("TTYD_REMAKE_LINKLEAD");
  if (off || !sRoomModel || sRoom == nullptr) {
    return;
  }
  const Model& m = *sRoomModel;
  const size_t nb = std::min(m.bones.size(), sRoomVisBase.size());
  std::vector<uint8_t> path(nb, 0); // 1: on the way to a linked bone, 2: a linked bone
  size_t nLed = 0;
  auto add = [&](int b) {
    if (b < 0 || size_t(b) >= nb || m.bones[size_t(b)].name.find(rtNameOf("#h6be6965f56028776")) != std::string::npos) {
      return;
    }
    nLed++;
    for (int up = m.bones[size_t(b)].parent; up >= 0 && size_t(up) < nb; up = m.bones[size_t(up)].parent) {
      path[size_t(up)] = std::max<uint8_t>(path[size_t(up)], 1);
    }
    path[size_t(b)] = 2;
  };
  for (const auto& [part, b] : sHideLinks) {
    add(b);
  }
  for (const auto& [part, b] : sHideLinksAfter) {
    add(b);
  }
  if (nLed == 0) {
    return;
  }
  // under an opened bone, everything off the way to the linked bones stays hidden (a linked bone's own subtree is
  // its link's)
  std::vector<int> hide;
  std::function<void(int)> closeOthers = [&](int a) {
    if (path[size_t(a)] == 2) {
      return;
    }
    for (size_t c = 0; c < nb; c++) {
      if (m.bones[c].parent != a) {
        continue;
      }
      if (path[c] == 0) {
        hide.push_back(int(c));
      } else {
        closeOthers(int(c));
      }
    }
  };
  int opened = 0;
  std::vector<int> keep;
  for (int h : sHideAlways) {
    if (h < 0 || size_t(h) >= nb || path[size_t(h)] == 0) {
      keep.push_back(h); // (nothing linked under it: hidden as before)
      continue;
    }
    opened++;
    closeOthers(h);
  }
  for (size_t a = 0; a < nb; a++) {
    if (path[a] == 0 || sRoomVisBase[a]) {
      continue;
    }
    sRoomVisBase[a] = true; // (hidden at rest)
    if (a < sRoomPose.vis.size()) {
      sRoomPose.vis[a] = true;
    }
    opened++;
    closeOthers(int(a));
  }
  keep.insert(keep.end(), hide.begin(), hide.end());
  sHideAlways.swap(keep);
  if (opened > 0) {
    RLOG("linklead %s: %d hidden bones on the way to %zu linked bones opened (the links show and hide them)",
         sRoom->map, opened, nLed);
  }
}

void hideSetup() {
  moveSetup();
  fadeSetup();
  sHideAlways.clear();
  sHideLinks.clear();
  sHideLinksAfter.clear();
  sPartSeen.clear();
  sRoomVisBase = sRoomPose.vis;
  for (const char* const* h = sRoom->hide; h != nullptr && *h != nullptr; h++) {
    const int b = boneIndex(*sRoomModel, *h);
    if (b < 0) {
      RLOG("%s: no bone %s to hide", sRoom->map, *h);
    } else {
      sHideAlways.push_back(b);
    }
  }
  nodeStatesApply(); // (the room script's own hides and shows at load)
  sPlacedGate.clear();
  sStoryGates.clear();
  sRootFollow.clear();
  sRootBaseOk = false;
  for (const HideLink* l = sRoom->links; l != nullptr && l->part != nullptr; l++) {
    if (std::strncmp(l->part, "@story", 6) == 0) {
      const bool outside = l->part[6] == '!';
      int lo = 0, hi = 0;
      const int b = boneIndex(*sRoomModel, l->bone);
      if (std::sscanf(l->part + (outside ? 8 : 7), "%d-%d", &lo, &hi) != 2) {
        RLOG("%s: bad story gate %s", sRoom->map, l->part);
      } else if (b < 0) {
        RLOG("%s: no bone %s for %s", sRoom->map, l->bone, l->part);
      } else {
        sStoryGates.push_back({lo, hi, outside, b});
      }
      continue;
    }
    if (std::strcmp(l->bone, "@placed") == 0) {
      sPlacedGate = l->part;
      sPartSeen[l->part] = 0;
      continue;
    }
    if (std::strcmp(l->bone, "@root") == 0) {
      sRootFollow = l->part;
      continue;
    }
    const int b = boneIndex(*sRoomModel, l->bone);
    if (b < 0) {
      RLOG("%s: no bone %s to follow %s", sRoom->map, l->bone, l->part);
    } else if (l->part[0] == '!') {
      sHideLinksAfter.emplace_back(l->part + 1, b); // (looked up as drawn: this runs before the GameCube map loads)
    } else {
      sHideLinks.emplace_back(l->part, b);
    }
  }
  linksLead();
  // the walls that give way to the camera: each group's middle, from its shapes' bounds through their bones
  sCamSide.clear();
  sCamSideRing = 0;
  for (const CamSide& c : kCamSide) {
    if (std::strcmp(c.map, sRoom->map) != 0 || envOn("TTYD_REMAKE_NOCAMSIDE")) {
      continue;
    }
    for (int k = 0; k < 12 && c.bones[k] != nullptr; k++) {
      const int gb = boneIndex(*sRoomModel, c.bones[k]);
      if (gb < 0) {
        RLOG("%s: no bone %s to give way to the camera", sRoom->map, c.bones[k]);
        continue;
      }
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      for (const Shape& s : sRoomModel->shapes) {
        int b = s.bone;
        while (b >= 0 && b != gb) {
          b = sRoomModel->bones[size_t(b)].parent;
        }
        if (b != gb || !s.bi.empty() || size_t(s.bone) >= sRoomWorld.size()) {
          continue;
        }
        const float* w = sRoomWorld[size_t(s.bone)].data();
        for (int corner = 0; corner < 8; corner++) {
          const float p[3] = {(corner & 1) ? s.hi[0] : s.lo[0], (corner & 2) ? s.hi[1] : s.lo[1],
                              (corner & 4) ? s.hi[2] : s.lo[2]};
          for (int a = 0; a < 3; a++) {
            const float q = w[a * 4] * p[0] + w[a * 4 + 1] * p[1] + w[a * 4 + 2] * p[2] + w[a * 4 + 3];
            lo[a] = std::min(lo[a], q);
            hi[a] = std::max(hi[a], q);
          }
        }
      }
      if (lo[0] > hi[0]) {
        continue;
      }
      sCamSide.push_back({gb, {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f}});
      if (k < c.ring) {
        sCamSideRing++;
      }
      RLOG("%s: camside %s middle %.0f %.0f %.0f", sRoom->map, c.bones[k], sCamSide.back().mid[0],
           sCamSide.back().mid[1], sCamSide.back().mid[2]);
    }
    sCamSideLog = 20;
    sCamSideLast = "-";
  }
  sweepRelink();
}

// the room pose's visibility this frame: the base, less the hidden bones, then their subtrees. view and place (the
// camera's and the room's matrices) decide the walls that give way to the camera.
// Inside a house, once its door has opened, the house and its own objects are drawn alone (the room's shapes and
// the other records left out; the rest is the clear colour): a house that doesn't unfold (muj_01) at once, keeping
// only its "Remain" bone; the others once their unfold clip has played. The GameCube
// blends its town black there, but the remake's room and the other houses drew over the inside, black (usu_00 d1
// the town over the hotel, gor_03 d3/d4, gor_01 d3 the Shop's walls in front of the badge shop).
// $TTYD_REMAKE_HOUSEONLY=0: only the no-unfold houses (the old way)
unsigned sNoUnfoldIn = 0;     // the frame disposDraw last drew, from inside, a house whose inside is drawn alone
std::string sNoUnfoldHouse;   // its house id (the record's name past "Mobj_")
bool noUnfoldInside() { return sNoUnfoldIn != 0 && sNoUnfoldIn + 1 >= sStatFrame; }
bool houseOnlyAll() {
  static const bool on = !envOff("TTYD_REMAKE_HOUSEONLY");
  return on;
}
// per-frame node cutaways: bones the remake's room scripts hide by the camera or the player each frame
// (remake_3d_api/node_cutaways.inc); 0: none in this room
extern "C" int portRemakeNodeCutaways(const float (*view)[4], const float (*place)[4], int* bones, unsigned char* shown,
                                      int max);
namespace taudit {
void tick(); // (below: the toggle audit, a test)
bool on();
extern std::set<std::string> gcNow, drawNow;
} // namespace taudit
void hideApply(const float (*view)[4], const float (*place)[4]) {
  taudit::tick();
  floorBendTick(); // (the floor bends wait for the GameCube's collision: remake_floorbend.inc)
  autofit::tick(); // (then the automatic fit, on what they leave: remake_autofit.inc)
  wallfit::tick(); // (then the walls, on what the floor fit leaves: remake_wallfit.inc)
  // inside such a house the room's map shapes are left out:
  // muj_01's palm leaves drew black between the camera and the shop
  static bool wasIn = false;
  if (noUnfoldInside()) {
    sRoomPose.vis.assign(sRoomPose.vis.size(), false);
    wasIn = true;
    return;
  }
  if (wasIn) {
    wasIn = false;
    sRoomPose.vis = sRoomVisBase;
  }
  int cutBones[8];
  unsigned char cutShown[8];
  const int cuts = portRemakeNodeCutaways(view, place, cutBones, cutShown, 8);
  if (sHideAlways.empty() && sHideLinks.empty() && sHideLinksAfter.empty() && sCamSide.empty() &&
      sStoryGates.empty() && cuts == 0) {
    return;
  }
  std::vector<bool>& v = sRoomPose.vis;
  v = sRoomVisBase;
  for (int b : sHideAlways) {
    v[size_t(b)] = false;
  }
  for (const auto& [part, b] : sHideLinksAfter) {
    const void* obj = mapGetMapObj(part.c_str()); // (a short list; null when the room lacks it: never shown)
    if (obj == nullptr || (*static_cast<const uint32_t*>(obj) & 0x1u) == 0) {
      v[size_t(b)] = false; // the part still stands (MAPOBJ_FLAG_HIDE clear): its after-state stays hidden
    }
  }
  if (!sStoryGates.empty()) {
    const int story = swStoryPeek();
    for (const StoryGate& g : sStoryGates) {
      const bool in = story >= g.lo && story <= g.hi;
      v[size_t(g.bone)] = in != g.outside;
    }
  }
  for (const auto& [part, b] : sHideLinks) {
    // "!part": the bone is drawn only while the part is NOT (the state after the GameCube hides it)
    const bool inverse = !part.empty() && part[0] == '!';
    const std::string pn = inverse ? part.substr(1) : part;
    const auto it = sPartSeen.find(pn);
    bool seen = it != sPartSeen.end() && it->second + 1 >= sStatFrame;
    static const bool linkUpOff = envOff("TTYD_REMAKE_LINKUP");
    if (!seen && !linkUpOff) {
      // ... or up in the room though the game culled it: mapDisp's box test (corners only) drops a big floor whose
      // corners all lie off screen with the camera close, as the remake's camera often is (rsh_00's and
      // rsh_05's floors follow s_yuka1/s_yuka, which the game asked about once and never again: the cars drew
      // floorless). Up = in the room with neither MAPOBJ_FLAG_HIDE nor DISABLE ($TTYD_REMAKE_LINKUP=0: drawn only)
      const void* obj = mapGetMapObj(pn.c_str());
      seen = obj != nullptr && (*static_cast<const uint32_t*>(obj) & (0x1u | 0x4000u)) == 0;
    }
    if (seen == inverse) {
      v[size_t(b)] = false;
    }
  }
  if (!sCamSide.empty() && sCamSideRing > 0) {
    // the eye in world space (the view's rotation is orthonormal: eye = -R^T t), then in the room model's space
    const float eye[3] = {-(view[0][0] * view[0][3] + view[1][0] * view[1][3] + view[2][0] * view[2][3]),
                          -(view[0][1] * view[0][3] + view[1][1] * view[1][3] + view[2][1] * view[2][3]),
                          -(view[0][2] * view[0][3] + view[1][2] * view[1][3] + view[2][2] * view[2][3])};
    Mtx inv;
    Mtx pl;
    std::memcpy(pl, place, sizeof(Mtx));
    if (PSMTXInverse(pl, inv)) {
      Vec e = {eye[0], eye[1], eye[2]}, el;
      PSMTXMultVec(inv, &e, &el);
      float cx = 0.0f, cz = 0.0f;
      for (int k = 0; k < sCamSideRing; k++) {
        cx += sCamSide[size_t(k)].mid[0];
        cz += sCamSide[size_t(k)].mid[2];
      }
      cx /= float(sCamSideRing);
      cz /= float(sCamSideRing);
      // the look: the camera's own facing on the floor plane, as the GameCube's temae_kesu takes the octant from
      // camGetPtr(CAMERA_3D)->viewYaw (las_10.c). From the eye to the ring's middle instead (the old rule) was the same
      // only with the camera on the middle line: off to a side (las_10's corners, its exits) it hid the far walls the
      // camera looks straight at (the fourth wall at corner1) and the room showed the void behind them.
      // $TTYD_REMAKE_CAMSIDE_MIDDLE=1: the old rule
      static const bool oldRule = envOn("TTYD_REMAKE_CAMSIDE_MIDDLE");
      float ax = cx - el.x, az = cz - el.z;
      if (!oldRule) {
        Vec f = {-view[2][0], -view[2][1], -view[2][2]}, fl;
        PSMTXMultVecSR(inv, &f, &fl);
        ax = fl.x;
        az = fl.z;
      }
      const float an = std::sqrt(ax * ax + az * az);
      if (an > 1e-4f) {
        const float cosMax = std::cos(67.5f * 3.14159265f / 180.0f);
        std::string hid;
        for (const CamSideBone& g : sCamSide) {
          const float gx = g.mid[0] - cx, gz = g.mid[2] - cz, gn = std::sqrt(gx * gx + gz * gz);
          if (gn > 1e-4f && (gx * ax + gz * az) / (gn * an) < cosMax) {
            v[size_t(g.bone)] = false;
            hid += " " + sRoomModel->bones[size_t(g.bone)].name;
          }
        }
        if (sCamSideLog > 0 && hid != sCamSideLast) {
          sCamSideLog--;
          sCamSideLast = hid;
          RLOG("%s: camside eye %.0f %.0f %.0f middle %.0f %.0f; hidden:%s", sRoom->map, el.x, el.y, el.z, cx, cz,
               hid.c_str());
        }
      }
    }
  }
  for (int k = 0; k < cuts; k++) {
    if (size_t(cutBones[k]) < v.size()) {
      v[size_t(cutBones[k])] = cutShown[k] != 0;
    }
  }
  for (size_t i = 0; i < v.size(); i++) {
    const int par = sRoomModel->bones[i].parent;
    if (par >= 0 && size_t(par) < i && !v[size_t(par)]) {
      v[i] = false;
    }
  }
}

// ------------------------------------------------- the remake's own placement of a room's objects (item 10) ---
// data/map/<room>/data_Mobj.elf: the remake's table of the room's separate objects (trees, fences, pipes, houses),
// one record each: the room, a name, the model (a variant name: a green pipe's is the pipe's), its place
// and turn (degrees) in the room model's own units, and the scripts that make it interactive. Drawn with the room's
// transform; the scripted ones stand for GameCube parts the room keeps, so they're left out.
struct Dispos {
  std::string model;   // under the folder, without ".bfres.zst"
  std::string variant; // the record's name past the model's ("_nosheet_green"), lower case
  std::string record;  // the record's own name (its baked maps' key)
  std::string group;   // the house or place it belongs to ("<room>_<house>"; empty: none)
  std::string parent;  // the record it hangs on (+208: the rope on the gallows; empty: none)
  // the remake's attachment (+0x90 parent, +0x98 its locator bone; remake_tables/map mobj.csv "attach"): a record
  // whose pos is 0 sits at that bone of that placed record (attachPlace)
  std::string attach, attachLoc;
  float pos[3], rot[3];
  // the kept-GameCube sweep (keepSweep): a scripted record (+280/+296) is drawn only once it follows a kept GameCube
  // part (followed); swept: a record the room's claims named, drawn now and following the GameCube parts it covers
  bool scripted = false;
  bool evtOnly = false; // (scripted by its hit/hammer events alone: drawn where placed when nothing alike is kept)
  std::string initState; // the remake's initial state clip (+0x108, "C2"; restOverlays), empty: none
  std::vector<std::string> layerStates; // the clips its room script rests its higher layers in (recStateFor .layers)
  bool stateHidden = false; // its room script's init hides it (recStateFor): drawn only while it follows a GC part
  bool gcLed = false;       // a GameCube part or group leads it (door leaves, the sweep's follow), so shows/hides it
  bool swept = false;
  bool followed = false;
};
std::vector<Dispos> sDispos;
// attachments ("record@locator"): the parents' locator worlds as last drawn, and which ones children ask for
std::unordered_map<std::string, std::array<float, 12>> sAttachAt;
std::set<std::string> sAttachWant;
// houses (kHouseStates, below): the remake's own house records ("Mobj_<room>_<house>") are drawn, not claimed
// (everything the remake's). Their front (bone "Outside") hides while Mario is inside that house, their doors
// ("Door", "Door<n>", ...) follow the GameCube's kept doors, and the GameCube's house parts are left out.
// $TTYD_REMAKE_HOUSECLAIM=1: the rows' house claims hold (the GameCube's houses, the old way)
bool houseRecord(const std::string& record); // a house record of this room
const char* houseInside();                   // the house state Mario is inside ("Hotel"), or nullptr
const char* houseNear();                     // the house he is going into / out of (town black, not inside)
bool houseClaimOld() {
  static const bool old = [] {
    const char* e = envGet("TTYD_REMAKE_HOUSECLAIM");
    return e != nullptr && e[0] == '1';
  }();
  return old;
}
// the house Mario is inside, its front (disposDraw): 1 unfolds as the remake's and leaves out what lies over the room
// (default), 2 ("hide") leaves the whole front ("Unfold") out as the GameCube does, 0 neither (the front drew over the
// room). $TTYD_REMAKE_HOUSEUNFOLD
int houseUnfoldMode() {
  static const int mode = [] {
    const char* e = envGet("TTYD_REMAKE_HOUSEUNFOLD");
    if (e == nullptr || e[0] == '\0') {
      return 1;
    }
    return e[0] == '0' ? 0 : e[0] == 'h' || e[0] == '2' ? 2 : 1;
  }();
  return mode;
}
// the records the room claims (drawn as their GameCube parts), with their world boxes once their models are in: a
// GameCube part inside one is kept though its keep list lacks it. The keep lists were cut by coverage against the
// remake's room AND its placed objects, so the parts a claimed house's model held were dropped as "the remake draws
// them", and with the house claimed nothing drew them (gor_01: the arch building's front, the water tower's legs,
// window frames). $TTYD_REMAKE_CLAIMKEEP=0: the keep lists alone.
std::vector<Dispos> sClaimed;
struct ClaimBox {
  float lo[3], hi[3];
  // its shapes' world boxes at rest: a GameCube part is kept only where these cover most of it. The record's own box
  // also held the street around a house (gor_01's Hotel: the GameCube's barrels, cans, bottles and grass by the water
  // tower), which the remake draws as its own placed props, so both sets drew. $TTYD_REMAKE_CLAIMSHAPE=0: the box alone
  std::vector<std::array<float, 6>> shapes;
  // a drawn house's triangles at rest (world), binned in x/z cells (houseTris): the shape boxes alone reached the
  // planters, flower beds and hanging baskets outside its walls (gor_03, nok_00, pik_00)
  std::vector<std::array<float, 9>> tris;
  float cell = 24.0f;
  int nx = 0, nz = 0;
  std::vector<std::vector<uint32_t>> cells;
};
std::vector<ClaimBox> sClaimBoxes;
bool sClaimBoxesOk = false;
Mtx sClaimRoom0;
bool sClaimRoom0Ok = false;
std::set<std::string> sClaimKept; // the GameCube parts found inside a claimed record (this room)
// a placed record's animation that the port's code for the room plays in place of the remake's script (end_00's
// credits curtain: Wait, Open, Close; port/remake_end.h): the remake animation's name, the frame (sStatFrame) it
// started on, and whether it loops (else its last frame holds). Cleared when the room changes (portRemake3dRoomSet).
struct RecPlay {
  std::string anim;
  unsigned start = 0;
  bool loop = false;
};
std::map<std::string, RecPlay> sRecPlay;
std::set<std::string> sClaimNot;  // and those found not to be (asked once: the shape test is not cheap)
std::vector<ClaimBox> sHouseBoxes; // the drawn houses' boxes (houseRecord): their GameCube doors are kept
bool sHouseBoxesOk = false;
std::set<std::string> sHouseDoorNot; // GameCube parts asked: neither a house's door nor covered by a house
std::set<std::string> sHouseCovered; // GameCube parts a drawn house covers (left out)
// a placed record's model-to-world matrix as disposDraw last drew it, for the port's code that draws on it (the
// credits' back screen: port/settings/hd/remake_credits.cpp): only the records asked for
// (portRemake3dRecordPlace) are kept, with the frame (sStatFrame) they were drawn on. Cleared when the room changes.
struct RecPlace {
  std::array<float, 12> place{};
  unsigned frame = 0;
  bool drawn = false;
};
std::map<std::string, RecPlace> sRecPlace;
// door follow: a placed remake door (Mobj_Door*, not scripted) on a kept, opaque GameCube door the scripts swing or
// slide. Each of its leaves (a "Sync_N" bone with no Sync below it) is paired with the kept part whose box at rest
// matches the leaf's; the GameCube part isn't drawn and the leaf moves as that part moves from its rest (its joints'
// own matrices: the door shut, even when the room is entered with it open). $TTYD_REMAKE_DOORFOLLOW=0: both draw.
// A see-through kept door (las_10's entrance S_door1_1/1_2, blend mode 2 at vertex alpha 153) pairs too, its record
// unclaimed: its leaf draws blended at the part's alpha, after the room (the GameCube's see-through look, in the
// remake's art: r60_matregion2 showed the kept GameCube door's orange and pink box). $TTYD_REMAKE_SEEDOOR=0: such
// parts don't pair (the remake's door draws opaque over the kept one; claim it again for the old look).
struct DoorLeaf {
  size_t rec;       // into sDispos
  int sync;         // the leaf's bone
  std::string part; // the GameCube part it follows
  int see = 0;      // the part's alpha when see-through (1..255), else 0
  bool group = false; // part names a GameCube group (kGroupFollows: the whole record follows it)
  // the leaf's middle less the part's at rest (GameCube units), for a named follow that turns about its own middle
  // (kNamedFollows' pivot rows: a gear or door the remake placed apart from the GameCube's), else 0
  float shift[3] = {0.0f, 0.0f, 0.0f};
  // a hinge follow (kHingeFollows): the leaf turns about its own hinge (GameCube world, hinge[]) about the world z
  // axis by the GameCube leaf's angle now; part is then that leaf's group
  bool hinge = false;
  float hingeAt[3] = {0.0f, 0.0f, 0.0f};
  float side = 1.0f;      // +1 the hinge at the leaf's -x end (raising turns it +z), -1 at its +x end
  float restLift = 0.0f;  // the GameCube leaf's lift at its rest (radians, above level)
  float restTurn = 0.0f;  // the GameCube group's turn about z at its rest (radians)
};
// group follow: a placed record that stands for a whole GameCube group the scripts show, hide and move (gor_00's
// ships: S_fune_a/b/c, kept and moved per story step). The record's root follows the group's motion from its rest,
// hides while every part under the group is hidden, and the group's parts aren't drawn. Pairs by box at rest
// (r2/rooms.py vs the records' bounds, o21): ShipCRTZ x -233..362 y -105..385 on S_fune_b x -150..396 y -103..388;
// ShipMRK y -123..480 on S_fune_c y -92..421; ShipMAR z ~355 on S_fune_a z 281..439. "door follow ... group" lines
// log each pair's boxes. $TTYD_REMAKE_GROUPFOLLOW=0: off (the records are claimed again: '^' rows in the claims).
struct GroupFollow {
  const char* room;
  const char* record;
  const char* group;
};
// reveal follows: the GameCube map animations the room scripts play once (evt_map_playanim, mode 0 or 2: a bush
// slid aside, a gate raised, a statue turned, a lid opened) rather than as a loop. Each animated joint whose box at
// rest is alike a placed remake record's (middles within 0.35 of the larger size, sizes within 2x, the boxes sharing a
// quarter or more) has that record follow it as a group follow does: the remake's piece moves as the GameCube's
// would have, where before it stood still over what the animation reveals (hei_01's bush over the pipe, playtest 1
// 11-23). Generated from rels/*/src (evt_map_playanim with a literal name and mode 0 or 2, plus hei_07's statue
// steps named through LW(0)); a "door follow ... reveal" log line names each pair. $TTYD_REMAKE_REVEALFOLLOW=0: off
struct RevealAnim {
  const char* room;
  const char* anim;
};
const RevealAnim kRevealAnims[] = {
    {"aji_04", "anm_fuseikai"}, {"aji_04", "anm_seikai"}, {"aji_06", "mizu"}, {"aji_06", "ren1"}, {"aji_06", "ren2"},
    {"aji_06", "ren3"}, {"aji_07", "anm_saisho"}, {"aji_10", "monitore_1"}, {"aji_10", "monitore_2"}, {"aji_11",
    "monitor_01"}, {"aji_11", "monitor_03"}, {"aji_15", "fuku"}, {"aji_15", "fuku2"}, {"aji_15", "taoru"}, {"aji_15",
    "taoru2"}, {"aji_17", "mel"}, {"aji_17", "moni_1"}, {"dou_03", "mon"}, {"dou_03", "mon_up"}, {"eki_00",
    "anm_ere_1"}, {"eki_00", "anm_ere_2"}, {"eki_00", "anm_ere_door_1"}, {"eki_00", "anm_ere_door_2"}, {"eki_00",
    "anm_ori"}, {"eki_01", "anm_kaidan"}, {"eki_05", "anm_mizu"}, {"eki_05", "anm_nata"}, {"eki_05", "anm_tana"},
    {"eki_06", "anm_hako"}, {"eki_06", "anm_kaidan167"}, {"gon_03", "m_door01_a"}, {"gon_03", "m_door01_b"}, {"gon_07",
    "a_to_shita"}, {"gon_07", "a_to_ue"}, {"gor_01", "sizuku"}, {"hei_01", "anm_kusa_1"}, {"hei_03", "anm_mon"},
    {"hei_05", "anm_mon"}, {"hei_07", "anm_dossun_1"}, {"hei_07", "anm_dossun_2"}, {"hei_07", "anm_fuseikai"},
    {"hei_07", "anm_kaiten1"}, {"hei_07", "anm_kaiten3"}, {"hei_07", "anm_kuti_1"}, {"hei_07", "anm_seikai"},
    {"hei_07", "anm_sekizou"}, {"hei_13", "anm_kan_1"}, {"hom_00", "hasi"}, {"hom_00", "n_1_door_close"}, {"hom_00",
    "n_1_door_open"}, {"hom_00", "shadanki"}, {"jin_09", "sizuku_01"}, {"jin_09", "sizuku_02"}, {"las_29", "hihi"},
    {"mri_00", "light"}, {"mri_01", "doalight01"}, {"mri_01", "doalight02"}, {"mri_05", "doalight"}, {"mri_06",
    "light"}, {"mri_15", "light"}, {"mri_16", "mizu_guru"}, {"muj_05", "S-dkr_iwa"}, {"muj_05", "S_ki"}, {"muj_20",
    "hiru_yoru"}, {"muj_20", "onryou"}, {"muj_20", "yoru_hiru"}, {"muj_21", "ake"}, {"nok_01", "S_mon"}, {"rsh_03",
    "mise_door_close"}, {"rsh_03", "mise_door_open"}, {"tik_00", "anm_saisho"}, {"tik_03", "anm_para"}, {"tik_03",
    "anm_rapa"}, {"tik_05", "anm_hibi"}, {"tik_12", "anm_men"}, {"tik_12", "anm_sen"}, {"tik_12", "anm_ten"},
    {"tik_13", "anm_mizu"}, {"tou_01", "anm_kan"}, {"tou_03", "souti"}, {"tou_04", "anm_mizu"}, {"tou_07", "anm_futa"},
    {"tou_08", "anm_futa"}, {"tou_08", "anm_mizu"}, {"tou_09", "anm_futa"}, {"tou_09", "anm_mizu"}, {"yuu_00",
    "neon_01"},
};

const GroupFollow kGroupFollows[] = {
    {"gor_00", "#he9322e32d91c1e43", "S_fune_b"},
    {"gor_00", "#hd29bca925bf6508f", "S_fune_b"},
    {"gor_00", "#h2386a4454954a568", "S_fune_c"},
    {"gor_00", "#h23c053454985940c", "S_fune_a"},
    // gor_04's Excess Express: the GameCube's "train" group the station scripts bring in and take out (kept). The
    // remake's train record (and its uncoated copy) and its back record stand at the same place (-89 1.55
    // -12.3, a script shows one): the first follows, the second stays claimed; likewise the train's door and
    // its second. The train rests by restOverlays' run rule; its wheels turn while the group
    // moves. Unverified: that the group's rest is the station pose the records stand at (the "door follow ... group"
    // log line gives both boxes)
    {"gor_04", "#hfd1d3caa42ddfc37", "train"},
    {"gor_04", "#hb43e4586f3c74294", "train"},
    // eki_03's west-wall posters that Flurrie blows off (evt_cloud_ent; the room's init hides each one already seen,
    // eki_03.c 420-477): the remake's Mobj_PosterStationE_r_c stand on them to a few units (kami_12 y 17..53 z 37..68:
    // E_1_3 at y 35 z 57). The sweep paired the other eight; these four it left to the room mesh, so they stayed up
    // after the GameCube's were gone (toggle audit STATIC; framed stills, 060-remakereveal2)
    // tou_01's blimp gondola: the room's scripts raise the GameCube's gondora 300 up to the blimp (evt_gondora,
    // tou_01.c 2687-2690), ride it down and up and hide it (2642). Only the remake's door leaf (its second leaf on g_mon)
    // followed; the car stood landed in the plaza in every state (toggle audit noisy; framed stills,
    // 060-remakereveal2). The car now moves and hides with the group; the door's leaf nests under it (doorApply)
    {"tou_01", "#ha7c981ef458165ff", "gondora"},
    // mri_00's pipe to Rogueport: hidden until it is opened from tik_16 (GSWF_TIK16_PIPE_MRI_OPEN, mri_00.c
    // evt_switch_init); its leaves followed parts inside and the pipe stood in every state (framed stills,
    // 060-remakereveal2)
    {"mri_00", "#hcd41da5968955997", "S_dakan"},
    {"eki_03", "#ha42e7be3c68550be", "kami_12"},
    {"eki_03", "#hc00d7de3d6d74864", "kami_13"},
    {"eki_03", "#hb63247e3d0eba562", "kami_15"},
    {"eki_03", "#hb63245e3d0eba1fc", "kami_8"},
    // tik_12's charm cube: the GameCube's group majinai_BOX, hidden by the room's setup (rels tik_12.c) and shown,
    // moved and turned only in the charm-caster's spell. Claimed and paired with no shown part, the remake's
    // the magic box drew where placed at every visit, a teal glass box round the partner (r67_rgate_pilot), and its
    // claim box (the cube's stars spread wide) kept 29 GameCube parts round it drawn
    {"tik_12", "#h73f7e3fdb5481915", "majinai_BOX"},
    // aji_13's moving lifts (aji_13.c 820-839: evt_mapobj_trans per S_ugoku_* group, a platform and its 4 or 2
    // rails): the remake's placed, unscripted step bases (4 and 9 of them) stand at each group's rest
    // (GameCube units: StepBaseA_1 x -314 y 198 on S_ugoku_1 x -340..-260 y 190; StepBaseB_9 x -372 y 219 on
    // S_ugoku_h_3 x -390..-360 y 214). The sweep's cover took the leaves (static), so the lifts stood still.
    {"aji_13", "#h255ed55356250404", "S_ugoku_1"},
    {"aji_13", "#h255ed8535625091d", "S_ugoku_2"},
    {"aji_13", "#h255ed7535625076a", "S_ugoku_3"},
    {"aji_13", "#h255ed2535624feeb", "S_ugoku_4"},
    {"aji_13", "#h413dbc536676cdc9", "S_ugoku_h_1"},
    {"aji_13", "#h413db9536676c8b0", "S_ugoku_h_2"},
    {"aji_13", "#h413dc4536676db61", "S_ugoku_h_3"},
    {"aji_13", "#h413dba536676ca63", "S_ugoku_h_4"},
    {"aji_13", "#h413dbf536676d2e2", "S_ugoku_h_5"},
    {"aji_13", "#h413dc0536676d495", "S_ugoku_h_6"},
    {"aji_13", "#h413dbd536676cf7c", "S_ugoku_h_7"},
    {"aji_13", "#h413dbe536676d12f", "S_ugoku_h_8"},
    {"aji_13", "#h413dc3536676d9ae", "S_ugoku_h_9"},
    // the Pirate's Grotto's bobbing boats (dou_puka_event on s09_fune01 / s11fune1) and dou_11's rocking far ship
    // (S_h_fune, evt_mapobj_rotate +-10 deg, dou_11.c 2024-2050): StepShipC at x 54 on s09_fune01 x 1..109,
    // StepShipD x 170 on s11fune1 x 100..220, the next x 393 on S_h_fune x 279..487. Claimed, each followed only the
    // leaves inside its shapes; the group's motion is the whole boat's ('^' in the claims)
    {"dou_09", "#h319799657bd58c57", "s09_fune01"},
    {"dou_11", "#h319796657bd5873e", "s11fune1"},
    {"dou_11", "#h319797657bd588f1", "S_h_fune"},
    // aaa_00's mailbox: the scripts shake the whole S_posuto group (aaa_00.c 273-324, evt_mapobj_trans x 2/0); the
    // remake's mailbox stands on it to the unit (x 250 z -100, turned -45, which kept the claim's box test
    // from taking the post's two parts: pCube304/305 drew GameCube, ms01 audit #7)
    {"aaa_00", "#h0a5927ff77ba0e22", "S_posuto"},
    // gor_10's far ship and blimp over the harbour: the GameCube's marukongou and pukupuku, which the waking-up scene
    // hides (gor_10.c mezame_init_evt). Placed apart from them (the remake's town stands ten times farther than the
    // GameCube's miniature), so the claim sweep's cover never paired them and they drew on in that scene
    {"gor_10", "#hc8c1c8ffbc4e8719", "marukongou"},
    {"gor_10", "#hf50a198f06afb2a1", "pukupuku"},
    // mri_16's Great Tree water: the scripts show S_mizu_before (full) until the blue switch, S_mizu_now while
    // mizu_guru drains it, then S_mizu_after (mri_16.c 258-290, 450-467). The remake's two water records stood
    // at full height in every state while left unpaired, so they were skipped and the GameCube's water drew. A
    // (y 0..77) is the full level, B (y -402..-324, the pit) the drained one (m16 rows: A shown before the
    // switch, B after). S_mizu_now, the drain event's whirlpool, stays the GameCube's (kept)
    {"mri_16", "#hc64f96952d20cd9c", "S_mizu_before"},
    {"mri_16", "#hc64f99952d20d2b5", "S_mizu_after"},
};
bool groupFollowOff() {
  static const bool off = [] {
    const char* e = envGet("TTYD_REMAKE_GROUPFOLLOW");
    return e != nullptr && e[0] == '0';
  }();
  return off;
}
const char* groupFollowOf(const std::string& room, const std::string& record) {
  if (groupFollowOff()) {
    return nullptr;
  }
  // $TTYD_REMAKE_TRAINFOLLOW=0: gor_04's train rows off (the GameCube's train draws, the records claimed again)
  static const bool trainOff = [] {
    const char* e = envGet("TTYD_REMAKE_TRAINFOLLOW");
    return e != nullptr && e[0] == '0';
  }();
  for (const GroupFollow& g : kGroupFollows) {
    if (room == g.room && rtNameEq(g.record, record.c_str()) && !(trainOff && std::strcmp(g.group, "train") == 0)) {
      return g.group;
    }
  }
  return nullptr;
}
// hinge follows: a placed record whose leaves (Sync bones) stand for a GameCube drawbridge's leaves the scripts raise
// and lower by a map animation. The remake's leaves rest level and hinge apart from the GameCube's, so neither the
// box rule nor a plain named follow turns them right: each leaf turns about its OWN hinge (its box's outer end at its
// lowest point, through the room fit) about the world z axis, by the GameCube leaf's lift now: its lift at rest
// (from its deck part's box at rest) plus how far its group has turned since. The GameCube leaves' drawing parts are
// left out (their collision stays the GameCube's: the remake collision rule). {room, record, bone, GameCube leaf group,
// its deck part, hinge end: +1 the leaf's -x end, -1 its +x end}.
// hom_00 (the Excess Express platform): the drawbridge hasi, the map animation "hasi" (hom_00.c 399-414, 893);
// hasi_L's deck polySurface306_q00201 rests at x 147..220 y -5..106 (raised ~57 degrees about its bank end x 147),
// hasi_R's polySurface306_q00223 at 340..413 (about x 413); the remake's railway bridge rests level, its first leaf
// x 159..279 and its second 279..399 through the fit (they meet at the GameCube's middle, 280). GUESS, unverified in a
// run: the deck boxes' lift (their thickness tilts it a few degrees; $TTYD_REMAKE_HINGELIFT=<degrees> sets it), the
// turn's sign, and that the remake's own clips (C1 raised before STG6_42, C2 level: the record's state rows) turn the
// leaf about the same hinge (doorApply takes their turn off the GameCube's lift). $TTYD_REMAKE_HINGEFOLLOW=0: off (the record is claimed again: the GameCube's bridge alone)
struct HingeFollow {
  const char* room;
  const char* record;
  const char* bone;
  const char* group;
  const char* deck;
  float side;
};
const HingeFollow kHingeFollows[] = {
    {"hom_00", "#ha141c4099ebe5ddd", "#ha8a387c39520cbca", "hasi_L", "polySurface306_q00201", 1.0f},
    {"hom_00", "#ha141c4099ebe5ddd", "#ha8a386c39520ca17", "hasi_R", "polySurface306_q00223", -1.0f},
};
bool hingeFollowOff() {
  static const bool off = envOff("TTYD_REMAKE_HINGEFOLLOW");
  return off;
}
bool hingeFollowRecord(const std::string& room, const std::string& record) {
  if (hingeFollowOff()) {
    return false;
  }
  for (const HingeFollow& h : kHingeFollows) {
    if (room == h.room && rtNameEq(h.record, record.c_str())) {
      return true;
    }
  }
  return false;
}
// The kept-GameCube sweep (with the remake look on, everything is the remake's; nothing GameCube
// draws "by design"; collision and scripts keep the GameCube map, only the drawing changes). Every room, by rule:
//   claims    a plain claim no longer leaves the remake's record out: the record draws and follows the kept GameCube
//             parts its shapes cover (their motion and visibility; the parts aren't drawn). A claim whose record's
//             model one of the room's swaps draws stays (the swap is already the remake's model on the GameCube part).
//   scripted  a scripted record (+280/+296) is placed too, but drawn only once it follows a kept GameCube part
//             (a door's Sync leaves alike its part, or the whole record alike one): the remake's own scripts show the
//             rest, which ours don't run.
//   records   any placed record without a paired leaf, alike a kept part (box middles and sizes close), follows it.
//   bones     a kept part still drawn after those, alike a piece of the remake's room (a bone's subtree), is left out
//             and that piece follows it (shown while the part is, moved as it moves, see-through at its alpha); an
//             always-hidden piece it pairs with shows again.
//   cover     a kept part still drawn after that, which the remake room's own shapes cover, is left out (the remake's
//             mesh draws it, static).
//   bg        the GameCube's backdrop (bgdrv) isn't drawn in a remake room that has its own sky.
// What is still drawn after all that logs "keepsweep kept <room> <part>: ..." (REMAKE_EVERYTHING.md's list).
// $TTYD_REMAKE_KEEPSWEEP=0: all off (the claims, scripted skips and keep lists as before); "-claims,-bones" etc.: the
// named steps off.
bool doorFollowOff() { // $TTYD_REMAKE_DOORFOLLOW=0
  static const bool off = [] {
    const char* e = envGet("TTYD_REMAKE_DOORFOLLOW");
    return e != nullptr && e[0] == '0';
  }();
  return off;
}
// how much of the smaller of two boxes lies in the other (0..1), each side padded to at least 4 units and to a tenth
// of its box's longest side (a door leaf and its GameCube door are planes that may stand a little apart in depth)
float boxShare(const float* alo, const float* ahi, const float* blo, const float* bhi) {
  const float al = std::fmax(ahi[0] - alo[0], std::fmax(ahi[1] - alo[1], ahi[2] - alo[2]));
  const float bl = std::fmax(bhi[0] - blo[0], std::fmax(bhi[1] - blo[1], bhi[2] - blo[2]));
  double inter = 1.0, va = 1.0, vb = 1.0;
  for (int c = 0; c < 3; c++) {
    const float am = 0.5f * (alo[c] + ahi[c]), ah = std::fmax(std::fmax(2.0f, 0.05f * al), 0.5f * (ahi[c] - alo[c]));
    const float bm = 0.5f * (blo[c] + bhi[c]), bh = std::fmax(std::fmax(2.0f, 0.05f * bl), 0.5f * (bhi[c] - blo[c]));
    const float lo = std::fmax(am - ah, bm - bh), hi = std::fmin(am + ah, bm + bh);
    inter *= hi > lo ? double(hi - lo) : 0.0;
    va *= double(2.0f * ah);
    vb *= double(2.0f * bh);
  }
  const double small = std::fmin(va, vb);
  return small > 0.0 ? float(inter / small) : 0.0f;
}
// door follow pairs a leaf "alike" a part only when their boxes share at least 30% of the smaller one: alike alone
// (middles within half the size, sizes within 2x) paired nok_00's river waves (four of the river's leaves) with the
// inn's GameCube walls (S_yad_kabe03, S_yad_dai), the far-pairing class capped for the sweep's bones.
// $TTYD_REMAKE_DOORSHARE=0: alike alone
bool doorShareLoose() {
  static const bool loose = [] {
    const char* e = envGet("TTYD_REMAKE_DOORSHARE");
    return e != nullptr && e[0] == '0';
  }();
  return loose;
}
bool keepSweep(const char* step) {
  static const std::string e = [] {
    const char* v = envGet("TTYD_REMAKE_KEEPSWEEP");
    return v != nullptr ? std::string(v) : std::string();
  }();
  if (e == "0") {
    return false;
  }
  return step == nullptr || e.find("-" + std::string(step)) == std::string::npos;
}
// a GameCube part's pair, as the keep sweep, the claims and the door follow find it, told to the bridge (its part
// lookups and coverage; port/remake_bridge.h): "rec:<record>", "bone:<room bone>", "@room", "@kept"
void bridgePart(const std::string& part, const std::string& value, int conf) {
  if (sRoom != nullptr && !part.empty()) {
    portRemakeBridgeRoomPart(sRoom->map, part.c_str(), rtNameOf(value.c_str()), conf);
  }
}
// a room piece that follows a kept GameCube part (the sweep's "bones")
struct SweepBone {
  int bone;
  std::string part;
  int see; // the part's alpha when see-through (the piece draws faded at it), else 0
  // moved this far first (GameCube units; a named piece the remake placed apart from the GameCube's: jon_06's ceiling
  // pipe), else 0
  float shift[3] = {0.0f, 0.0f, 0.0f};
};
std::vector<SweepBone> sSweepBones;
std::vector<std::array<float, 12>> sSweepBase; // sRoomWorld as paired (the moves before the follows')
std::map<std::string, std::string> sTileLit; // tile records -> the GameCube lit panel they stand for (sweepPair)
std::set<std::string> sSweepHide; // kept GameCube parts a room piece follows or the room's mesh covers (not drawn)
bool sSweepSky = false;           // the remake room has a sky of its own (bg)
bool sSweepAskAll = false;        // quietPartRest answers for a part the remake room stands for too (sweepPair)
std::map<std::string, int> sSweepSee; // the covered see-through parts' alphas (their region fades: RoomSwap)

bool boneUnder(const Model& m, int b, int top) {
  for (int up = b; up >= 0; up = m.bones[size_t(up)].parent) {
    if (up == top) {
      return true;
    }
  }
  return false;
}

// after hideSetup (each room set, which rebuilds the links, the always-hidden bones and the fades): the sweep's
// pieces follow their parts again, an always-hidden bone over a piece shows (its other children stay hidden), the
// see-through parts' pieces fade; and whether the room has a sky of its own
void sweepRelink() {
  sSweepSky = false;
  if (!sRoomModel || sRoom == nullptr) {
    return;
  }
  const Model& m = *sRoomModel;
  const size_t nb = m.bones.size();
  if (keepSweep("bg")) {
    for (size_t b = 0; b < nb && !sSweepSky; b++) {
      std::string low = m.bones[b].name;
      for (char& c : low) {
        c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
      }
      if (low.find("sky") == std::string::npos && low != "bg" && low != "background") {
        continue;
      }
      bool shown = b < sRoomVisBase.size() && sRoomVisBase[b];
      for (int h : sHideAlways) {
        shown = shown && !boneUnder(m, int(b), h);
      }
      sSweepSky = shown;
    }
  }
  if (sSweepBones.empty()) {
    return;
  }
  for (const SweepBone& sb : sSweepBones) {
    sHideLinks.emplace_back(sb.part, sb.bone);
    if (sb.see != 0) {
      if (sBoneFade.empty()) {
        sBoneFade.assign(nb, 0xFF);
      }
      for (size_t b = 0; b < nb; b++) {
        if (boneUnder(m, int(b), sb.bone)) {
          sBoneFade[b] = uint8_t(std::min<int>(sBoneFade[b], std::clamp(sb.see, 1, 255)));
        }
      }
    }
  }
  // an always-hidden bone over a piece (tou_06's event bone over its containers): it shows, and so does the path
  // down to each piece; every other child on the way stays hidden
  std::vector<int> keep;
  std::function<void(int)> hideExcept = [&](int a) {
    bool over = false;
    for (const SweepBone& sb : sSweepBones) {
      if (sb.bone == a) {
        return; // (the piece: its link shows and hides it)
      }
      over = over || boneUnder(m, sb.bone, a);
    }
    if (!over) {
      keep.push_back(a);
      return;
    }
    for (size_t c = 0; c < nb; c++) {
      if (m.bones[c].parent == a) {
        hideExcept(int(c));
      }
    }
  };
  for (int h : sHideAlways) {
    hideExcept(h);
  }
  if (keep.size() != sHideAlways.size()) {
    RLOG("keepsweep %s: always-hidden bones over followed pieces opened (%zu -> %zu hidden)", sRoom->map,
         sHideAlways.size(), keep.size());
  }
  sHideAlways.swap(keep);
}

std::vector<DoorLeaf> sDoorLeaves;
// the room's door links (the link table, kind ドア): {GameCube entrance name, the remake's door record (+0x38)}
std::vector<std::pair<std::string, std::string>> sLinkDoors;
std::set<std::string> sDoorHide; // the paired GameCube parts (not drawn)
int sDoorState = 0;              // 0: none, 1: to pair on the next draw, 2: paired
unsigned sDoorDrawn = ~0u;
int sDoorTries = 0;              // draws spent waiting for the placed models (past 120 the missing ones are left out)       // the frame the placed doors last drew (the GameCube parts hide only then)
bool sSkipQuiet = false;         // portRemake3dRoomSkip asked by the door follow: don't mark the part drawn
// $TTYD_REMAKE_WATERLOG=1: the remake's water placements (drawn or not) whose world boxes are logged once per room,
// against the GameCube water parts' (portRemake3dRoomSwap), so a scorer can tell where the remake's water covers
std::vector<Dispos> sWaterLog;
bool sWaterLogged = false;
// a box (lo, hi in its own space) through a 3x4 matrix: the world box of its 8 corners
void worldBox(const float (*w)[4], const float lo[3], const float hi[3], float outLo[3], float outHi[3]) {
  for (int c = 0; c < 8; c++) {
    const float p[3] = {(c & 1) ? hi[0] : lo[0], (c & 2) ? hi[1] : lo[1], (c & 4) ? hi[2] : lo[2]};
    for (int r = 0; r < 3; r++) {
      const float v = w[r][0] * p[0] + w[r][1] * p[1] + w[r][2] * p[2] + w[r][3];
      outLo[r] = c == 0 ? v : std::fmin(outLo[r], v);
      outHi[r] = c == 0 ? v : std::fmax(outHi[r], v);
    }
  }
}
std::vector<rlamp::Host> sHosts; // every data_Mobj record of the room (name, place, turn about y)
std::string sDisposRoom; // the data/map/<room> sDispos came from

// one ELF64 symbol's bytes, with the strings its pointer slots name (offset in the symbol -> the string)
struct ElfSym {
  uint64_t off = 0, size = 0;
  std::map<uint64_t, std::string> strs;
};
bool elfSyms(const std::vector<uint8_t>& raw, std::map<std::string, ElfSym>& out) {
  const Rd r{raw.data(), raw.size()};
  if (raw.size() < 64 || r.u32(0) != 0x464C457F) {
    return false;
  }
  const uint64_t shoff = r.u64(0x28);
  const uint16_t shsz = r.u16(0x3A), shn = r.u16(0x3C);
  struct Sec {
    uint32_t type, link, info;
    uint64_t off, size;
  };
  std::vector<Sec> secs;
  for (uint16_t i = 0; i < shn; i++) {
    const uint64_t h = shoff + uint64_t(i) * shsz;
    secs.push_back({r.u32(h + 4), r.u32(h + 40), r.u32(h + 44), r.u64(h + 24), r.u64(h + 32)});
  }
  auto cstr = [&](uint64_t o) {
    std::string s;
    while (o < raw.size() && raw[o] != 0) {
      s.push_back(char(raw[o++]));
    }
    return s;
  };
  const Sec* symtab = nullptr;
  for (const Sec& s : secs) {
    if (s.type == 2) {
      symtab = &s;
    }
  }
  if (symtab == nullptr || symtab->link >= secs.size()) {
    return false;
  }
  struct Sym {
    std::string name;
    uint16_t shn;
    uint64_t val, size;
  };
  std::vector<Sym> syms;
  for (uint64_t o = 0; o + 24 <= symtab->size; o += 24) {
    const uint64_t e = symtab->off + o;
    syms.push_back({cstr(secs[symtab->link].off + r.u32(e)), r.u16(e + 6), r.u64(e + 8), r.u64(e + 16)});
  }
  for (const Sym& s : syms) {
    if (!s.name.empty() && s.size != 0 && s.shn < secs.size()) {
      out[s.name] = {secs[s.shn].off + s.val, s.size, {}};
    }
  }
  // pointer slots: RELA entries into a symbol's section; a string is the target section's bytes there
  for (const Sec& rs : secs) {
    if (rs.type != 4 || rs.info >= secs.size()) {
      continue;
    }
    for (uint64_t o = 0; o + 24 <= rs.size; o += 24) {
      const uint64_t e = rs.off + o, at = secs[rs.info].off + r.u64(e);
      const uint64_t si = r.u64(e + 8) >> 32;
      if (si >= syms.size() || syms[si].shn >= secs.size()) {
        continue;
      }
      const uint64_t target = secs[syms[si].shn].off + syms[si].val + r.u64(e + 16);
      for (auto& [name, es] : out) {
        if (at >= es.off && at < es.off + es.size) {
          es.strs[at - es.off] = cstr(target);
          break;
        }
      }
    }
  }
  return true;
}

// a record's model name to a file: the room's area folder, then common; a variant's suffixes dropped one by one, then
// a numbered variant's digit (sweep "placement: no model for", r67_rgate b01-b03: eki_02/eki_04's
// the station doors' colour variants needed a fourth drop; dou_*'s numbered puddles are the plain puddle in its
// C1..C3 look, bom_02's numbered condensers the plain one in its patterns: restOverlays). Not in the dump
// under any name: bom_02's shelves 2 and 3, gor_01's and gor_00's buckets.
// $TTYD_REMAKE_MODELNUM=0: three drops, no digit (as before)
std::string disposModel(const std::string& rt, const std::string& area, std::string name) {
  static const bool numOff = envOff("TTYD_REMAKE_MODELNUM");
  auto find = [&](const std::string& n) {
    for (const std::string dir : {"mobj/" + area + "/", std::string("mobj/common/"), "gobj/" + area + "/"}) {
      std::error_code ec;
      if (fs::exists(fs::path(rt) / (dir + n + ".bfres.zst"), ec)) {
        return dir + n;
      }
    }
    return std::string();
  };
  // names the dump has no file for but whose model is plain (gor_00's water bucket stands on the GameCube's
  // S_baket to the unit as the plain bucket with its Water shown, restOverlays' kRecState C2; gor_01's bucket is the
  // same bucket, at rest C1 hides the water)
  static const char* const kAlias[][2] = {{"#h1695c36d05a3c9a7", "#h4f0b90cc51637a83"}, {"#h77a8466647fc1bb0", "#h4f0b90cc51637a83"}};
  for (const auto& al : kAlias) {
    if (!numOff && rtNameEq(al[0], name.c_str())) {
      if (std::string f = find(rtNameOf(al[1])); !f.empty()) {
        return f;
      }
    }
  }
  const std::string full = name;
  for (int tries = 0; tries < (numOff ? 3 : 6); tries++) {
    if (std::string f = find(name); !f.empty()) {
      return f;
    }
    const size_t u = name.rfind('_');
    if (u == std::string::npos || u <= 5) {
      break;
    }
    name.resize(u);
  }
  if (!numOff) {
    std::string n = full; // (the digits off the end: "<name>2" -> "<name>")
    while (!n.empty() && n.back() >= '0' && n.back() <= '9') {
      n.pop_back();
    }
    if (n.size() < full.size() && n.size() > 5 && n.back() != '_') {
      if (std::string f = find(n); !f.empty()) {
        return f;
      }
      // ... or the family's first, whose Ptn<n> patterns are the others (bom_02's shelves 2 and 3: no files, the
      // first shelf's model holds the three patterns; the record's number picks the pattern, as the variant below)
      if (std::string f = find(n + "1"); !f.empty()) {
        return f;
      }
    }
    // ... or a pattern written into the name: the model "<name>Ptn<n>" of gor_10's and gor_12's near sea is
    // "<name>"; the "Ptn<n>" left over is the record's variant, which restOverlays reads as that pattern.
    // Without it the sea in front of the town was a void. Only the families listed: the dump's other such names
    // (las_20/22/24's palace steps beside the moving stairs the scripts move, las_29/30's 78
    // candlesticks where the scripts show and hide S_rou) would draw for the first time over kept or
    // toggled GameCube parts, so their rooms' owner judges them first. No room places a base model of a listed
    // family as well (checked over every data_Mobj), so nothing draws twice
    // las_29/30's candlesticks (78 records): the candle stands the remake places; their
    // flames (an effect on each) are claimed by las_29's GameCube flames (remake_3d_fx.inc), so the
    // script's hiding and scaling still drives them
    static const char* const kPtnFamilies[] = {"#hb23324d55b538ee5", "#h21122f2aad87b797", "#h2112302aad87b94a"};
    const size_t p = full.rfind("Ptn");
    const bool listed = p != std::string::npos &&
                        std::any_of(std::begin(kPtnFamilies), std::end(kPtnFamilies),
                                    [&](const char* f) { return rtNameEq(f, full.substr(0, p).c_str()); });
    if (listed && p > 5 && full[p - 1] != '_' && p + 3 < full.size() &&
        full.find_first_not_of("0123456789", p + 3) == std::string::npos) {
      if (std::string f = find(full.substr(0, p)); !f.empty()) {
        return f;
      }
    }
  }
  return {};
}

// the room's effect table (data/map/<room>): the remake's table of the room's own effects, 80 bytes a record: the room, a name,
// the set, its place and turn (degrees) in the room model's units, its size (+48). Placed through the room's fit
std::vector<rfx3d::RoomFx> sRoomFx;
unsigned sRoomFxGen = 1; // counts the changes of sRoomFx: the ambient effects (remake_fx.cpp) start again on a new list
void roomFxClear() {
  if (!sRoomFx.empty()) {
    sRoomFx.clear();
    sRoomFxGen++;
  }
}
void roomFxRead(const std::string& room, std::vector<rfx3d::RoomFx>& out);
void roomFxLoad(const std::string& room) {
  std::vector<rfx3d::RoomFx> now;
  roomFxRead(room, now);
  // (the same list again, as another GameCube room on the same remake room loads it: the ambient effects burn on)
  bool same = now.size() == sRoomFx.size();
  for (size_t i = 0; same && i < now.size(); i++) {
    same = now[i].name == sRoomFx[i].name && now[i].set == sRoomFx[i].set &&
           std::memcmp(now[i].pos, sRoomFx[i].pos, sizeof now[i].pos) == 0 && now[i].scale == sRoomFx[i].scale;
  }
  if (!same) {
    sRoomFx.swap(now);
    sRoomFxGen++;
  }
}
// a room effect hung on a placed record's locator (the effect table's +0x40 record, +0x38 its bone; 344 of the 383 attached
// ones at 0,0,0 relative to it: las_* chandelier flames on Mobj_ChandelierB*, tou_03's spotlights, bom_02's stove
// sparks and cup steam): held back until its parent is drawn, then placed at the parent's bone (once) and the room's
// list renewed. They burned at the room's origin. $TTYD_REMAKE_TABLES=0: as before
struct FxPending {
  rfx3d::RoomFx f;
  std::string key; // "record@locator"
  float rel[3];    // in the parent bone's space (remake units)
  bool done = false;
};
std::vector<FxPending> sFxPending;
void roomFxRead(const std::string& room, std::vector<rfx3d::RoomFx>& out) {
  sFxPending.clear();
  static const bool tablesOff = envOff("TTYD_REMAKE_TABLES");
  std::vector<uint8_t> raw;
  std::map<std::string, ElfSym> syms;
  if (sRoom == nullptr ||
      !rtex::readFile((fs::path(root()) / "data" / "map" / room / rtNameOf("#h37c2aa62f95c1703.elf.zst")).string(), raw) ||
      !elfSyms(raw, syms)) {
    return;
  }
  const auto tab = syms.find(rtNameOf("#h50f4bdbd272cdbd2"));
  if (tab == syms.end()) {
    return;
  }
  const Rd r{raw.data(), raw.size()};
  const float ry = sRoom->rotY * 3.14159265f / 180.0f, c = std::cos(ry), sn = std::sin(ry);
  for (uint64_t b = 0; b + 80 <= tab->second.size; b += 80) {
    const auto set = tab->second.strs.find(b + 16);
    if (set == tab->second.strs.end()) {
      continue;
    }
    rfx3d::RoomFx f;
    f.set = set->second;
    const auto name = tab->second.strs.find(b + 8);
    f.name = name != tab->second.strs.end() ? name->second : f.set;
    if (const auto grp = tab->second.strs.find(b + 0x48); grp != tab->second.strs.end()) {
      f.group = grp->second; // (the house it is inside: roomFxShown)
    }
    for (int k = 0; k < 3; k++) {
      f.rot[k] = r.f32(tab->second.off + b + 36 + 4 * k);
    }
    f.yaw = sRoom->rotY;
    float p[3];
    for (int k = 0; k < 3; k++) {
      p[k] = r.f32(tab->second.off + b + 24 + 4 * k) * sRoom->scale;
    }
    // (PSMTXRotRad 'y', as the room is placed)
    f.pos[0] = c * p[0] + sn * p[2] + sRoom->tx;
    f.pos[1] = p[1] + sRoom->ty;
    f.pos[2] = -sn * p[0] + c * p[2] + sRoom->tz;
    f.scale = r.f32(tab->second.off + b + 48);
    if (!(f.scale > 0.0f)) {
      f.scale = 1.0f;
    }
    if (const auto at = tab->second.strs.find(b + 0x40); !tablesOff && at != tab->second.strs.end()) {
      const auto loc = tab->second.strs.find(b + 0x38);
      FxPending pf;
      pf.f = f;
      pf.key = at->second + "@" + (loc != tab->second.strs.end() ? loc->second : std::string());
      for (int k = 0; k < 3; k++) {
        pf.rel[k] = r.f32(tab->second.off + b + 24 + 4 * k);
      }
      sAttachWant.insert(pf.key);
      sFxPending.push_back(pf);
      continue;
    }
    out.push_back(f);
  }
}

// a parent's locator now drawn at `at` (its model space to the world): its pending effects placed there
void fxAttachPlace(const std::string& key, Mtx at) {
  for (FxPending& pf : sFxPending) {
    if (pf.done || pf.key != key) {
      continue;
    }
    Vec p{pf.rel[0], pf.rel[1], pf.rel[2]}, q;
    PSMTXMultVec(at, &p, &q);
    pf.f.pos[0] = q.x;
    pf.f.pos[1] = q.y;
    pf.f.pos[2] = q.z;
    pf.done = true;
    sRoomFx.push_back(pf.f);
    sRoomFxGen++;
    static std::set<std::string> said;
    if (said.insert(sRoomName + "/" + pf.f.name).second) {
      RLOG("room fx %s %s on %s at %.0f %.0f %.0f", sRoomName.c_str(), pf.f.name.c_str(), key.c_str(), q.x, q.y,
           q.z);
    }
  }
}

// the remake's own load-time states (mapping #7: the tables replace hand data): what its room scripts' init
// does to each placed record by story step, flag, word and the entrance Mario came by (chr::Show / Hide /
// ChangeAnime "Cn"), made at run time from the player's own remake files (port/remake_states.h: the room scripts
// read on the prep thread; the rules of tools/port/gen_remake_states.py, row for row, plus the story steps a term
// leaves out of its window, e.g. a tou_03 row's "seq != STG3_31"). Only records whose every row the port can
// test are in it (flags matched to GameCube numbers: the bridge table); the rest keep the old path (the +48
// hidden bit, claims, keep lists), and so does every record until the tables are made. $TTYD_REMAKE_STATES=0: off
// (Words: (GSW + add) % mod op value, the Pit's floor rules; peach/koopa: player::IsPeachSide/IsKoopaSide)
struct RecStateOut {
  bool any = false;  // the table has rows for it
  bool shown = true; // what they leave it as
  std::string clip;  // its resting clip ("" none): its lowest layer's
  std::vector<std::string> layers; // the clips its higher layers rest in, layer by layer (chr::ChangeAnime's 3rd
                                   // argument: each layer keeps its own last clip; the sky stars' C1..C9)
};
// the room model's own bones the remake's room scripts hide or show at load (generated with
// the records' rows: PortRemakeStates::nodes), the same row format; recStateFor reads them with `nodes`
std::string lightState(const Room& r, int story, int sig); // (below, with the room's light)
RecStateOut recStateFor(const std::string& room, const std::string& record, bool hiddenBit, bool nodes = false) {
  RecStateOut o;
  std::map<int, std::string> byLayer; // ('C' rows: each layer's last clip)
  o.shown = !hiddenBit;
  static const bool off = envOff("TTYD_REMAKE_STATES");
  if (off) {
    return o;
  }
  const int story = swStoryPeek();
  const char* bero = portRemake3dEntryBero();
  const char* gcMap = sRoom != nullptr ? sRoom->map : "";
  auto test = [](const std::string& t, const char* now) {
    if (t.empty()) {
      return true;
    }
    const bool eq = std::strcmp(t.c_str() + 1, now != nullptr ? now : "") == 0;
    return t[0] == '=' ? eq : !eq;
  };
  const std::shared_ptr<const PortRemakeStates> tables = portRemakeStatesGet();
  if (!tables) {
    static bool said = false;
    if (!said) {
      said = true;
      RLOG("states: the room scripts are not read yet (or no remake files): the old path for now");
    }
    return o;
  }
  for (const PortRemakeStateRow& r : nodes ? tables->nodes : tables->records) {
    if (room != r.room || record != r.record) {
      continue;
    }
    o.any = true;
    if (story < r.lo || story > r.hi ||
        std::find(r.exclGc.begin(), r.exclGc.end(), story) != r.exclGc.end()) {
      continue; // (outside the window, or a story step it leaves out: "seq != STG3_31")
    }
    bool ok = true;
    for (const auto& f : r.flags) {
      ok = ok && (f.flag < 0 || portRemake3dFlag(f.flag) == f.want);
    }
    for (const auto& t : r.words) {
      if (t.word < 0 || !ok) {
        continue;
      }
      int w = portRemake3dWord(t.word) + t.add;
      if (t.mod > 0) {
        w %= t.mod;
      }
      ok = t.op == 0 ? w == t.val : t.op == 1 ? w != t.val : t.op == 2 ? w > t.val
         : t.op == 3 ? w >= t.val : t.op == 4 ? w < t.val : w <= t.val;
    }
    for (const auto& it : r.items) {
      ok = ok && (it.item < 0 || portRemake3dItem(it.item) == it.want); // (item::CheckPouch)
    }
    const int who = portRemake3dPlayerChar(); // (0 Mario, 1 Peach, 2 Bowser)
    ok = ok && (r.peach < 0 || (who == 1) == (r.peach == 1)) && (r.koopa < 0 || (who == 2) == (r.koopa == 1));
    if (!ok) {
      continue;
    }
    for (const std::string& t : r.bero) {
      ok = ok && test(t, bero);
    }
    for (const std::string& t : r.map) {
      ok = ok && test(t, gcMap);
    }
    if (!ok) {
      continue;
    }
    if (r.act == 'S') {
      o.shown = true;
    } else if (r.act == 'H') {
      o.shown = false;
    } else {
      byLayer[r.layer] = r.clip;
    }
  }
  for (const auto& [layer, clip] : byLayer) {
    if (o.clip.empty()) {
      o.clip = clip;
    } else {
      o.layers.push_back(clip);
    }
  }
  if (o.any && sRoom != nullptr && record.rfind("Evt_", 0) == 0) {
    // the time-of-day groups (Evt_noon, Evt_evening, Evt_night, Evt_moamoa) follow the time the room's light set is
    // chosen by (lightState: rsh's cars by the GameCube map's variant, rsh_04_c the night car), not the story
    // window alone: at story 290 the rows left rsh_04_c's noon group up under its night set, and the car drew warm
    // brown, or blue when the tables came a frame late (the old path)
    static const char* const kTimes[] = {"noon", "evening", "night", "moamoa"};
    const std::string t = record.substr(4);
    const std::string now = lightState(*sRoom, story, 0);
    if (!now.empty() && std::find(std::begin(kTimes), std::end(kTimes), t) != std::end(kTimes) &&
        std::find(std::begin(kTimes), std::end(kTimes), now) != std::end(kTimes)) {
      o.shown = t == now;
    }
  }
  if (o.any) {
    RLOG("states %s %s: %s%s%s (story %d, came by \"%s\")", room.c_str(), record.c_str(), o.shown ? "shown" : "hidden",
         o.clip.empty() ? "" : ", clip ", o.clip.c_str(), story, bero != nullptr ? bero : "");
  }
  return o;
}

// hideSetup's node states (PortRemakeStates::nodes): each of the room model's bones its room script hides at load
// joins the always-hidden ones (with what hangs from it), each it shows is drawn though the model's rest hides it. The
// rows are the GameCube room's script room's (rsh_00_a -> rsh_00). $TTYD_REMAKE_NODES=0: off
// The record "@map" is the room model itself (chr::ChangeAnime on gmap::GetHandle() / chr::GetHandle("<room>")): its
// resting clip (gon_11's once Hooktail is beaten: the roof gone, the sky's bakes; tou_03's) sets the
// bones' visibility here, before the node rows, and its texture and baked-map patterns (roomBakeState)
std::string sRoomClip;
std::string roomClipName() {
  return sRoom != nullptr ? recStateFor(std::string(sRoom->map).substr(0, 6), "@map", false, true).clip : "";
}
void nodeStatesApply() {
  static const bool off = envOff("TTYD_REMAKE_NODES");
  sRoomClip.clear();
  if (off || sRoom == nullptr || !sRoomModel) {
    return;
  }
  const std::string room = std::string(sRoom->map).substr(0, 6);
  {
    const RecStateOut c = recStateFor(room, "@map", false, true);
    const Anim* a = nullptr;
    for (const Anim& an : sRoomModel->anims) {
      a = a == nullptr && !c.clip.empty() && an.name == c.clip ? &an : a;
    }
    if (a != nullptr) {
      sRoomClip = c.clip;
      const size_t nb = std::min(sRoomVisBase.size(), sRoomPose.vis.size());
      for (const auto& vb : a->visBase) {
        if (vb.first >= 0 && size_t(vb.first) < nb) {
          sRoomVisBase[size_t(vb.first)] = vb.second;
          sRoomPose.vis[size_t(vb.first)] = vb.second;
        }
      }
      for (const auto& vc : a->visCurves) {
        if (vc.first >= 0 && size_t(vc.first) < nb) {
          sRoomVisBase[size_t(vc.first)] = sRoomPose.vis[size_t(vc.first)] = vc.second.eval(0.0f) > 0.5f;
        }
      }
      RLOG("node states %s: the room's clip %s (%zu bones shown or hidden, %zu moved, %zu patterns)", room.c_str(),
           c.clip.c_str(), a->visBase.size() + a->visCurves.size(), a->bones.size(), a->pats.size());
    } else if (!c.clip.empty()) {
      RLOG("node states %s: no clip %s in the room model", room.c_str(), c.clip.c_str());
    }
  }
  std::set<std::string> done;
  const std::shared_ptr<const PortRemakeStates> tables = portRemakeStatesGet();
  static const std::vector<PortRemakeStateRow> kNone;
  for (const PortRemakeStateRow& r : tables ? tables->nodes : kNone) {
    if (room != r.room || r.record[0] == '@' || !done.insert(r.record).second) {
      continue;
    }
    const int b = boneIndex(*sRoomModel, r.record.c_str());
    if (b < 0 || size_t(b) >= sRoomVisBase.size()) {
      RLOG("node states %s: no bone %s", room.c_str(), r.record.c_str());
      continue;
    }
    const RecStateOut o = recStateFor(room, r.record, !sRoomVisBase[size_t(b)], true);
    if (!o.shown) {
      sHideAlways.push_back(b);
    } else if (!sRoomVisBase[size_t(b)]) {
      sRoomVisBase[size_t(b)] = true;
      sRoomPose.vis[size_t(b)] = true;
    }
  }
}

// the room whose placed-object tables a remake room takes (data/map/<it>/data_Mobj, its other object table and the dispos bake): its
// own, or where it has none the one the remake's MapId names for its data (+0x80): the Pit's floors jon_01..05 take
// jon_00's (their pipes, the floor sign Mobj_SlateB_*, the pop-up pipe and its pad), which drew without any of them
// (a black hole in the wall where the sign hangs, no pads). $TTYD_REMAKE_MAPDATA=0: the room's own only
std::string mapDataRoom(const std::string& room) {
  static const bool off = envOff("TTYD_REMAKE_MAPDATA");
  std::error_code ec;
  if (off || fs::exists(fs::path(root()) / "data" / "map" / room / "data_Mobj.elf.zst", ec)) {
    return room;
  }
  static std::map<std::string, std::string> table;
  static bool read = false;
  if (!read) {
    rtRemakeSetRoot(root().c_str()); // (the models' folder, as the dispos and Mobj reads below)
    RtElf* e = rtElfLoad("data/map/MapId.elf.zst");
    rtRemakeSetRoot(nullptr);
    read = e != nullptr;
    if (e != nullptr) {
      const RtSym* s = rtElfSymSuffix(e, "4data6s_dataE");
      const long num = rtElfNum(e, "4kNumE");
      if (rtElfCheckTable("data/map/MapId.elf.zst", s, 152, num)) {
        for (long i = 0; i < num; i++) {
          const char* name = rtElfStr(e, s, uint64_t(i) * 152);
          const char* data = rtElfStr(e, s, uint64_t(i) * 152 + 0x80);
          if (name != nullptr && data != nullptr && data[0] != 0 && std::strcmp(name, data) != 0) {
            table[name] = data;
          }
        }
      }
      rtElfFree(e);
    }
  }
  const auto it = table.find(room);
  if (it != table.end() && fs::exists(fs::path(root()) / "data" / "map" / it->second / "data_Mobj.elf.zst", ec)) {
    static std::set<std::string> said;
    if (said.insert(room).second) {
      RLOG("placed objects %s: the remake's MapId takes %s's tables", room.c_str(), it->second.c_str());
    }
    return it->second;
  }
  return room;
}

void disposLoad(const std::string& room) {
  sAttachAt.clear();
  sAttachWant.clear(); // (before the effects: they ask for their parents too)
  roomFxLoad(room);
  sDispos.clear();
  sClaimed.clear();
  sClaimBoxes.clear();
  sClaimBoxesOk = false;
  sClaimRoom0Ok = false;
  sClaimKept.clear();
  sClaimNot.clear();
  sHouseBoxes.clear();
  sHouseBoxesOk = false;
  sHouseDoorNot.clear();
  sHouseCovered.clear();
  sDoorLeaves.clear();
  sDoorHide.clear();
  sDoorState = 0;
  // the sweep's pieces (the same mesh, another GameCube room: its moved pieces back at rest first)
  if (!sSweepBase.empty() && sSweepBase.size() == sRoomWorld.size()) {
    sRoomWorld = sSweepBase;
  }
  sSweepBase.clear();
  sSweepBones.clear();
  sSweepHide.clear();
  sSweepSee.clear();
  if (keepSweep(nullptr)) {
    sDoorState = 1; // (pairs on the first draw, placed records or none: the room's own pieces pair there too)
    sDoorTries = 0;
  }
  sWaterLog.clear();
  sWaterLogged = false;
  static const bool waterLog = envOn("TTYD_REMAKE_WATERLOG");
  sHosts.clear();
  // (the last room's: GX catches up first, as frames in flight may still read it; it was kept one room longer)
  if (sDisposBake) {
    AuroraGXSync();
    sDisposBake.reset();
  }
  sDisposCover.clear();
  if (envOn("TTYD_REMAKE_NODISPOS")) {
    return;
  }
  const std::string& rt = root();
  sLinkDoors.clear();
  {
    // the room's link table (data/map/<room>): the room's entrances, 200 bytes a node (maplink::<room>_nodes): +0x08 the
    // GameCube entrance's name (w_bero), +0x30 its kind, +0x38 for a door its data_Mobj record
    std::vector<uint8_t> lraw;
    std::map<std::string, ElfSym> lsyms;
    if (rtex::readFile((fs::path(rt) / "data" / "map" / room / rtNameOf("#hf9257d58a9f19698.elf.zst")).string(), lraw) &&
        elfSyms(lraw, lsyms)) {
      for (const auto& [sym, es] : lsyms) {
        if (sym.size() < 7 || sym.compare(sym.size() - 7, 7, "_nodesE") != 0) {
          continue;
        }
        for (uint64_t b = 0; b + 200 <= es.size; b += 200) {
          const auto nm = es.strs.find(b + 0x08), kind = es.strs.find(b + 0x30), rec = es.strs.find(b + 0x38);
          if (nm != es.strs.end() && kind != es.strs.end() && rec != es.strs.end() &&
              kind->second == "\xE3\x83\x89\xE3\x82\xA2" /* ドア */) {
            sLinkDoors.emplace_back(nm->second, rec->second);
          }
        }
      }
    }
  }
  {
    // the placed objects' own baked maps (read when drawn: texture() decodes each on first use)
    std::error_code ec;
    const std::string dr = mapDataRoom(room);
    const fs::path p = fs::path(rt) / "graphics" / "textures" / "dispos" / (dr + ".bntx.zst");
    if (fs::exists(p, ec)) {
      sDisposBake = std::make_unique<Model>();
      sDisposBake->file = "dispos/" + dr;
      addBntx(*sDisposBake, p);
    }
  }
  std::vector<uint8_t> raw;
  if (!rtex::readFile((fs::path(rt) / "data" / "map" / mapDataRoom(room) / "data_Mobj.elf.zst").string(), raw)) {
    return;
  }
  std::map<std::string, ElfSym> syms;
  if (!elfSyms(raw, syms)) {
    return;
  }
  const auto tab = syms.find(rtNameOf("#hbe96215f418922db"));
  const auto num = syms.find(rtNameOf("#h84fdc904ae58eaa6"));
  if (tab == syms.end() || num == syms.end()) {
    return;
  }
  const Rd r{raw.data(), raw.size()};
  const uint32_t n = r.u32(num->second.off);
  if (n == 0 || tab->second.size % n != 0) {
    return;
  }
  const uint64_t stride = tab->second.size / n;
  const std::string area = room.substr(0, room.find('_'));
  int skipped = 0, missing = 0;
  std::set<std::string> claimedRecs; // the records the room claims (their GameCube parts stand for them)
  std::set<std::string> sweptRecs;   // claims the kept-GameCube sweep lifted (drawn, following the kept parts)
  std::set<std::string> hiddenRecs;  // records hidden until the remake's scripts show them (+48), not drawn
  for (uint32_t i = 0; i < n; i++) {
    const uint64_t b = uint64_t(i) * stride;
    const auto& s = tab->second.strs;
    if (const auto rn = s.find(b + 8); rn != s.end()) {
      // every record, drawn or not, for the lamps that hang on placed objects (rlamp::bindHosts)
      rlamp::Host h{rn->second, {}, r.f32(tab->second.off + b + 40)};
      for (int k = 0; k < 3; k++) {
        h.pos[k] = r.f32(tab->second.off + b + 24 + 4 * k);
      }
      sHosts.push_back(h);
    }
    const bool scripted = s.count(b + 280) != 0 || s.count(b + 296) != 0;
    static const bool sweepScripted = keepSweep("scripted");
    if (scripted && !sweepScripted) {
      skipped++; // scripted: the room keeps the GameCube's
      continue;
    }
    // the records whose only events are the hit/hammer/second-init ones (+0x130 evt_init2, +0x138 evt_hit, +0x140;
    // 44 in the tables: aji_09/tou_10 lockers, moo rocks, rsh shelves, usu trees, mri bushes, gor_01's BoxBadgeA):
    // the remake's scripts move them, so they follow the GameCube part alike them as a scripted record does; one
    // with none alike stays drawn where placed (evtOnly: never left out). $TTYD_REMAKE_TABLES=0: plain records
    static const bool evtTablesOff = envOff("TTYD_REMAKE_TABLES");
    const bool evtOnly = !scripted && sweepScripted && !evtTablesOff &&
                         (s.count(b + 0x130) != 0 || s.count(b + 0x138) != 0 || s.count(b + 0x140) != 0);
    const auto mn = s.find(b + 16);
    if (mn == s.end()) {
      continue;
    }
    if (mn->second.rfind("Mobj_WaterBigTree", 0) == 0 && groupFollowOf(room, mn->second) == nullptr) {
      skipped++; // the Great Tree's water levels when they follow no group (kGroupFollows, $TTYD_REMAKE_GROUPFOLLOW=0):
                 // unpaired, the remake's stood at full height over mri_16 in every state
      continue;
    }
    if (mn->second.rfind("Mobj_DarknessHand", 0) == 0) {
      skipped++; // the finale's shadow hands over gor_01, mri_00, nok_01 and tou_01: placed in every story state,
                 // shown only by the remake's own ending scripts; drawn always they were a pale haze over the rooms
      continue;
    }
    // a record hidden until the remake's own scripts show it (the word at +48 is 1 on 102 records in 41 rooms, among
    // them all four shadow hands above): the warp pipes that open after a chapter, tik_05's seven Crystal Star
    // landmarks, muj_00's cannonballs, end_00's credits spotlight and bubbles, the Palace's treasure-box decals,
    // tik_00's tarot cards, the Glitz Pit screens and fake stars. They drew in every story state; the GameCube's own
    // parts and scripts stand for them. $TTYD_REMAKE_HIDDENREC=1 draws them again. The room's "shows" list is drawn
    // all the same: the port's own code for that room stands in for the remake's script (end_00: the credits
    // stage's spotlight, port/remake_end.h).
    static const bool hiddenRec = envOn("TTYD_REMAKE_HIDDENREC");
    // the remake's own init states (recStateFor) decide where its table has rows for the record: shown, hidden, and
    // its resting clip, by story, flags and the entrance
    RecStateOut st;
    if (const auto rn = s.find(b + 8); rn != s.end()) {
      st = recStateFor(room, rn->second, r.u32(tab->second.off + b + 48) != 0);
    }
    // (hidden by its init: kept placed but drawn only while it follows a GameCube part, whose own scripts then show
    // and hide it, e.g. tou_01's gondola, hidden at init and seen in the arrival scene with the GameCube's
    // gondola; Dispos::stateHidden)
    if (st.any && !hiddenRec) {
      // (nothing more: stateHidden below)
    } else if (!hiddenRec && r.u32(tab->second.off + b + 48) != 0) {
      bool shown = false;
      if (const auto rn = s.find(b + 8); rn != s.end() && sRoom != nullptr && room == sRoom->remake) {
        for (const char* const* c = sRoom->shows; c != nullptr && *c != nullptr && !shown; c++) {
          shown = rtNameEq(*c, rn->second.c_str());
        }
      }
      if (!shown) {
        skipped++;
        if (const auto rn = s.find(b + 8); rn != s.end()) {
          hiddenRecs.insert(rn->second);
        }
        continue;
      }
    }
    if (waterLog && rmat::isRemakeWater(mn->second.c_str())) {
      Dispos w;
      w.model = disposModel(rt, area, mn->second);
      for (int k = 0; k < 3; k++) {
        w.pos[k] = r.f32(tab->second.off + b + 24 + 4 * k);
        w.rot[k] = r.f32(tab->second.off + b + 36 + 4 * k);
      }
      if (!w.model.empty()) {
        sWaterLog.push_back(w);
      }
    }
    bool swept = false; // (a plain claim the sweep lifts: the record draws and follows the parts it covers)
    if (const auto rn = s.find(b + 8); rn != s.end() && sRoom != nullptr) {
      bool claimed = false;
      static const bool sweepClaims = keepSweep("claims");
      // a claim stays when one of the room's swaps draws this record's model on its GameCube part (hei_00's trees)
      auto swapDraws = [&]() {
        const std::string model = disposModel(rt, area, mn->second);
        for (const Swap* sw = sRoom->swaps; sw != nullptr && sw->part != nullptr; sw++) {
          if (sw->model != nullptr && model == rtNameOf(sw->model)) {
            return true;
          }
        }
        return false;
      };
      // ("~Name": claimed only with $TTYD_REMAKE_SEEDOOR=0, a door that otherwise follows its see-through kept part)
      static const bool seeDoorOff = [] {
        const char* e = envGet("TTYD_REMAKE_SEEDOOR");
        return e != nullptr && e[0] == '0';
      }();
      for (const char* const* c = sRoom->claims; c != nullptr && *c != nullptr && !claimed; c++) {
        const char* name = *c;
        if (name[0] == '~') {
          if (!seeDoorOff) {
            continue;
          }
          name++;
        }
        if (name[0] == '^') { // ("^Name": claimed only while it follows no group: $TTYD_REMAKE_GROUPFOLLOW=0 or
                              // $TTYD_REMAKE_TRAINFOLLOW=0)
          if (groupFollowOf(room, rtNameOf(name + 1)) != nullptr || hingeFollowRecord(room, rtNameOf(name + 1))) {
            continue; // (or while it hinge-follows: kHingeFollows, $TTYD_REMAKE_HINGEFOLLOW=0 claims it)
          }
          name++;
        }
        claimed = rtNameEq(name, rn->second.c_str()) && rmat::claimRemake(room.c_str(), rtNameOf(name)); // (unless its water wins)
        if (claimed && !houseClaimOld() && houseRecord(rn->second)) {
          claimed = false; // (the remake's house is drawn: houseRecord)
        }
        if (claimed && sweepClaims && name == *c && !swapDraws()) {
          claimed = false; // (the sweep: drawn, following the kept parts it covers; doorPair)
          swept = true;
          sweptRecs.insert(rn->second);
        }
      }
      if (claimed) {
        skipped++; // the room draws this one as a GameCube part (kept or swapped)
        claimedRecs.insert(rn->second);
        Dispos c;
        c.model = disposModel(rt, area, mn->second);
        c.record = rn->second;
        for (int k = 0; k < 3; k++) {
          c.pos[k] = r.f32(tab->second.off + b + 24 + 4 * k);
          c.rot[k] = r.f32(tab->second.off + b + 36 + 4 * k);
        }
        if (!c.model.empty()) {
          sClaimed.push_back(c);
        }
        continue;
      }
    }
    if (rmat::dropRemake(room.c_str(), mn->second.c_str())) {
      skipped++; // the GameCube's water wins in this room (remake_material.cpp's picks)
      continue;
    }
    Dispos d;
    d.model = disposModel(rt, area, mn->second);
    {
      const size_t slash = d.model.rfind('/');
      const size_t n = d.model.size() - (slash == std::string::npos ? 0 : slash + 1);
      d.variant = mn->second.size() > n ? mn->second.substr(n) : std::string();
      // (a family's other number drawn as its first, disposModel: "<name>2" on "<name>1" -> variant "2")
      if (const std::string base = d.model.substr(d.model.size() - n);
          d.variant.empty() && base != mn->second && base.back() == '1' && mn->second.size() >= base.size() &&
          mn->second.compare(0, base.size() - 1, base, 0, base.size() - 1) == 0) {
        d.variant = mn->second.substr(base.size() - 1);
      }
      for (char& ch : d.variant) {
        ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
      }
    }
    if (const auto rn = s.find(b + 8); rn != s.end()) {
      d.record = rn->second;
    }
    if (const auto gn = s.find(b + 64); gn != s.end()) {
      d.group = gn->second;
    }
    if (const auto pn = s.find(b + 208); pn != s.end()) {
      d.parent = pn->second;
    }
    if (const auto an = s.find(b + 0x90); an != s.end()) {
      d.attach = an->second;
      if (const auto al = s.find(b + 0x98); al != s.end()) {
        d.attachLoc = al->second;
      }
    }
    if (const auto is = s.find(b + 0x108); is != s.end() && !evtTablesOff) {
      d.initState = is->second;
    }
    if (!st.clip.empty()) {
      d.initState = st.clip; // (the init script's ChangeAnime over the table's initial clip)
    }
    d.layerStates = st.layers;
    d.stateHidden = st.any && !st.shown && !hiddenRec;
    if (d.model.empty()) {
      missing++;
      RLOG("placement: no model for %s", mn->second.c_str());
      continue;
    }
    for (int k = 0; k < 3; k++) {
      d.pos[k] = r.f32(tab->second.off + b + 24 + 4 * k);
      d.rot[k] = r.f32(tab->second.off + b + 36 + 4 * k);
    }
    d.scripted = scripted || evtOnly;
    d.evtOnly = evtOnly;
    d.swept = swept;
    // (diagnosis: $TTYD_REMAKE_PLACELOG=<record name part>: those records' place and turn as the table has them)
    if (const char* want = envGet("TTYD_REMAKE_PLACELOG"); want != nullptr && d.record.find(want) != std::string::npos) {
      RLOG("placelog %s %s: pos %.2f %.2f %.2f rot %.1f %.1f %.1f%s%s", room.c_str(), d.record.c_str(), d.pos[0], d.pos[1],
           d.pos[2], d.rot[0], d.rot[1], d.rot[2], d.scripted ? " scripted" : "", d.swept ? " swept" : "");
    }
    sDispos.push_back(d);
    // (any placed record may have Sync leaves: doors, traps, springs; the sweep pairs with the door follow off too)
    sDoorState = doorFollowOff() && !keepSweep(nullptr) ? 0 : 1;
    sDoorTries = 0;
  }
  // a claimed house's contents: a record whose house string (+64, "<room>_<house>") names a record the room
  // claims ("Mobj_<room>_<house>") belongs to that house, and the GameCube's house drawn in its place has its own
  // (S_ie_01_naka: shelves, pots, barrels). Drawn as well they doubled inside and poked out through the GameCube's
  // walls and roofs (the owner's gor_01: cans and sacks on a roof and a ledge). $TTYD_REMAKE_CLAIMGROUP=0 keeps them.
  static const bool claimGroupOff = [] {
    const char* e = envGet("TTYD_REMAKE_CLAIMGROUP");
    return e != nullptr && e[0] == '0';
  }();
  // a record hung (+208) on a claim the sweep lifted stays out as when it was claimed: gor_01's rope on the
  // swept gallows drew a second, see-through noose beside the Gallows' own (the claim was lifted).
  // $TTYD_REMAKE_SWEPTPARENT=0 draws them.
  static const bool sweptParentOff = [] {
    const char* e = envGet("TTYD_REMAKE_SWEPTPARENT");
    return e != nullptr && e[0] == '0';
  }();
  // a record attached (+0x90, at any pos) to one hidden until the remake's scripts show it is hidden with it: gor_04's
  // the train's second door on its hidden back record (its twin door on the engine drew twice; the old hand claims
  // of the two did this). $TTYD_REMAKE_TABLES=0: drawn
  static const bool attachTablesOff = envOff("TTYD_REMAKE_TABLES");
  if (!attachTablesOff && !hiddenRecs.empty()) {
    for (size_t i = 0; i < sDispos.size();) {
      if (!sDispos[i].attach.empty() && hiddenRecs.count(sDispos[i].attach) != 0) {
        RLOG("placement: %s, %s hangs on the hidden %s: left out", room.c_str(), sDispos[i].record.c_str(),
             sDispos[i].attach.c_str());
        hiddenRecs.insert(sDispos[i].record);
        sDispos.erase(sDispos.begin() + std::ptrdiff_t(i));
        skipped++;
        i = 0; // (its own children next)
        continue;
      }
      i++;
    }
  }
  if (!sweptParentOff && !sweptRecs.empty()) {
    for (size_t i = 0; i < sDispos.size();) {
      if (!sDispos[i].parent.empty() && sweptRecs.count(sDispos[i].parent) != 0) {
        RLOG("placement: %s, %s hangs on the swept %s: left out", room.c_str(), sDispos[i].record.c_str(),
             sDispos[i].parent.c_str());
        sDispos.erase(sDispos.begin() + std::ptrdiff_t(i));
        skipped++;
        continue;
      }
      i++;
    }
  }
  if (!claimGroupOff && !claimedRecs.empty()) {
    int inHouses = 0;
    for (size_t i = 0; i < sDispos.size();) {
      // (and a record hung on a claimed one, +208: gor_01's rope on the claimed gallows drew a second
      // noose beside the GameCube's)
      if ((!sDispos[i].group.empty() && claimedRecs.count("Mobj_" + sDispos[i].group) != 0) ||
          (!sDispos[i].parent.empty() && claimedRecs.count(sDispos[i].parent) != 0)) {
        sDispos.erase(sDispos.begin() + std::ptrdiff_t(i));
        inHouses++;
        continue;
      }
      i++;
    }
    if (inHouses > 0) {
      RLOG("placement: %s, %d objects inside claimed houses left to the GameCube's", room.c_str(), inHouses);
      skipped += inHouses;
    }
  }
  RLOG("placement: %s, %zu objects (%d scripted ones left to the GameCube, %d without a model)", room.c_str(),
       sDispos.size(), skipped, missing);
}

// remake_3d_pc.c's part query, without marking the part drawn (it asks portRemake3dRoomSkip whether it is kept)
int quietPartRest(const char* name, Mtx world, Mtx rest, float* lo, float* hi, int* see) {
  sSkipQuiet = true;
  const int r = portRemake3dMapPartRest(name, world, rest, lo, hi, see);
  sSkipQuiet = false;
  return r;
}

// door follow (sDoorLeaves): the leaves of each placed door, paired once with the kept GameCube parts, nearest
// first and one to one. A leaf and a part pair when their boxes at rest (world) are alike: middles closer than half
// the larger box's longest side, longest sides within 2x of each other, the part no longer than 400 across (not a
// wall or a sky dome) and opaque (see-through doors are claimed: the remake's door is left out, kept as the
// GameCube's). Returns false while a door's model is still loading.
// a leaf pairs "inside" a part (many to one, the part then hidden) only on what the scripts move as a whole: traps
// (Mobj_Trap*: las_03's needle rows, tik_21, gon_07), elevators (aji_01's on its platform) and buttons
// (eki_00's ButtonElevator, aji_07's ButtonBaseA). Every other placed prop has Sync leaves for its own hit wobble:
// bottles, cans, boxes, plants, cabinets, photo frames, lamps, trees, water and tents paired inside the house walls,
// porches, floors, skies and water around them, which then went undrawn (r60_gor: gor_03's door stoops, gor_01's
// S_i01_hon_kabe_02A wall; rsh_04's sora_3, mri_17's S_hako_hako, the dou caves' water, muj_01's tents: about 400
// pairs in 30 rooms). $TTYD_REMAKE_INSIDEANY=1: any record (the old way)
bool insideOk(const Dispos& d) {
  static const bool any = envOn("TTYD_REMAKE_INSIDEANY");
  for (const char* k : {"Mobj_Trap", "Elevator", "Button"}) {
    if (d.model.find(k) != std::string::npos) {
      return true;
    }
  }
  return any;
}

// Boggly Woods' trees (win_00..03, win_06): the remake's Mobj_TreeC* stand on the GameCube's trees, whose canopies
// (S_tree_haNN) and trunks (S_tree_mki_NN) stay kept because the scripts shake them when hammered (win_00.c 1006-1014,
// the ki data). Kept and unpaired, both trees drew. A tree record's Sync leaves (its seven leaf cards and its trunk)
// now pair inside those parts like a trap's needles (many to one): the GameCube's tree is left out and the remake's
// leaves move with its shake. Guess, unverified in a run: the leaf cards' boxes inside the canopies' (both come from
// the same tree positions). $TTYD_REMAKE_TREEFOLLOW=0: off (both draw, the old way)
bool treeOnCanopy(const Dispos& d, const char* part) {
  static const bool off = envOff("TTYD_REMAKE_TREEFOLLOW");
  return !off && d.model.rfind("Mobj_Tree", 0) == 0 &&
         (std::strncmp(part, "S_tree_ha", 9) == 0 || std::strncmp(part, "S_tree_mki", 10) == 0);
}

// (defined below, in the extern "C" block: the same functions)
extern "C" void recordBox(const Dispos& d, Model& m, Mtx room0, ClaimBox& cb);
extern "C" double shapeCover(const ClaimBox& cb, const float* lo, const float* hi, double enough);

// the sweep's last step: pair, folded, gone or keep for each part still kept, then the support check
#include "remake_3d_partmatch.inc"

// ------------------------------------------------------------------------------------------ toggle audit ---
// $TTYD_REMAKE_TOGGLE_AUDIT=1 (tests, the reveal sweep): once the room is paired, each GameCube part or group its
// scripts show and hide (kPartToggles) is shown, hidden and shown again as evt_mapobj_flag_onoff does, a few frames
// each, and what the screen holds for it is compared: the GameCube's own parts under it that drew, the remake room's
// bone visibility, the placed records and swap models drawn. One line a part: "follows" (the shown and hidden states
// differ, the same both times shown), "kept" (the GameCube draws it, off screen now), "STATIC" (the remake stands for
// it and nothing changed: a reveal or a removal the remake look would not show), "noisy", "none" (nothing to draw).
// The flags are put back after each part.
extern "C" int portRemake3dMapFlags(unsigned* out, const unsigned* in, int max);
extern "C" void portRemake3dMapGroupHide(const char* name, int hide);
extern "C" void portRemake3dMapGroupAlpha(const char* name, int a);
// the parts the room scripts fade or colour (evt_mapobj_color with a part's name, from the decomp): their alpha
// 255 and 0 compared the same way
struct ColourPart {
  const char* room;
  const char* part;
};
const ColourPart kColourParts[] = {
    {"aji_07", "wa_pu"},         {"dou_07", "s02_moku"},       {"gor_01", "S_ie_03_f21_doa"},
    {"gor_02", "S_ie_01"},       {"gor_02", "S_i01_kmnC"},     {"gor_02", "S_i01_sui"},
    {"hei_00", "s_moji"},        {"las_09", "S_daizadai1_1"},  {"las_09", "S_daizadai1_2"},
    {"las_09", "S_daizadai1_3"}, {"las_09", "S_daizadai2_1"},  {"las_09", "S_daizadai2_2"},
    {"las_09", "S_daizadai2_3"}, {"las_10", "S_hoshihoshi"},   {"las_29", "S_yukahikari01"},
    {"las_29", "S_yukahikari02"}, {"las_29", "S_o_hikari1"},   {"las_29", "S_o_hika"},
    {"mri_00", "S_yuka_hika_02"}, {"muj_21", "S_nami_kira"},   {"muj_21", "S_sun_hika"},
    {"tik_00", "uranai_mae"},    {"tik_00", "ie_1_door"},      {"tik_00", "supotto"},
    {"tik_00", "wa_pu"},         {"tik_11", "S"},              {"tik_11", "down_pira"},
    {"tik_11", "ie_naka"},
};
extern "C" const char* portRemake3dMapPartName(int i);
extern "C" const char* portRemake3dMapPartKeptBy(const char* name);
extern "C" void portShotRequest(const char* name); // port/platform.h
namespace taudit {
bool on() {
  static const bool v = envOn("TTYD_REMAKE_TOGGLE_AUDIT");
  return v;
}
std::set<std::string> gcNow, gcLast;     // GameCube parts drawn this frame / the last whole frame
std::set<std::string> drawNow, drawLast; // records ("rec:<name>:<vis hash>") and swap models drawn
std::string room;
std::vector<std::string> list;
size_t nToggles = 0; // list[0..nToggles): shown/hidden; the rest: alpha 255/0
size_t idx = 0;
int phase = 0, wait = 0;
unsigned start = 0;
std::vector<unsigned> flags;
std::string sig[3];
bool gcSeen[3];
int nFollow = 0, nKept = 0, nStatic = 0, nNoisy = 0, nNone = 0;
std::string staticNames;
bool hiddenAtLoad = false;

bool under(const char* leaf, const std::string& top) {
  for (int up = 0; up < 32; up++) {
    const char* n = portRemake3dMapPartUp(leaf, up);
    if (n == nullptr) {
      return false;
    }
    if (top == n) {
      return true;
    }
  }
  return false;
}
// the frame just drawn, as seen for part t: (signature, whether a GameCube part under t drew)
std::string snapshot(const std::string& t, bool& gcDrew) {
  std::string s;
  gcDrew = false;
  for (const std::string& g : gcLast) {
    if (under(g.c_str(), t)) {
      s += "gc:" + g + ";";
      gcDrew = true;
    }
  }
  for (const std::string& d : drawLast) {
    s += d + ";";
  }
  s += "vis:";
  for (bool b : sRoomPose.vis) {
    s += b ? '1' : '0';
  }
  return s;
}
// a part under t the GameCube draws (not one the remake room stands for)
bool keptUnder(const std::string& t) {
  for (int i = 0;; i++) {
    const char* n = portRemake3dMapPartName(i);
    if (n == nullptr) {
      return false;
    }
    if (!under(n, t)) {
      continue;
    }
    const char* k = portRemake3dMapPartKeptBy(n);
    if (k != nullptr && sSweepHide.count(n) == 0 && sDoorHide.count(n) == 0) {
      return true;
    }
  }
}
bool drawsUnder(const std::string& t) {
  for (int i = 0;; i++) {
    const char* n = portRemake3dMapPartName(i);
    if (n == nullptr) {
      return false;
    }
    if (under(n, t)) {
      return true;
    }
  }
}
void tick() {
  gcLast.swap(gcNow);
  gcNow.clear();
  drawLast.swap(drawNow);
  drawNow.clear();
  if (!on() || sRoom == nullptr || !sRoomModel || sInBattleStage) {
    return;
  }
  if (room != sRoomName) {
    room = sRoomName;
    list.clear();
    for (const PartMove* m = kPartToggles; m->room != nullptr; m++) {
      if (sRoomName == m->room && mapGetMapObj(m->part) != nullptr) {
        list.push_back(m->part);
      }
    }
    nToggles = list.size();
    for (const ColourPart& c : kColourParts) {
      if (sRoomName == c.room && mapGetMapObj(c.part) != nullptr) {
        list.push_back(c.part);
      }
    }
    idx = 0;
    phase = 0;
    start = sStatFrame;
    nFollow = nKept = nStatic = nNoisy = nNone = 0;
    staticNames.clear();
    RLOG("toggleaudit %s: %zu toggled parts to check", room.c_str(), list.size());
  }
  if (idx >= list.size() || sDoorState != 2 || sStatFrame < start + 150) {
    return;
  }
  if (wait > 0) {
    wait--;
    return;
  }
  const std::string& t = list[idx];
  const bool colour = idx >= nToggles;
  auto set = [&](bool shown) {
    if (colour) {
      portRemake3dMapGroupAlpha(t.c_str(), shown ? 255 : 0);
    } else {
      portRemake3dMapGroupHide(t.c_str(), shown ? 0 : 1);
    }
  };
  // (a part named in $TTYD_REMAKE_TOGGLE_AUDIT_SHOTS, comma-separated: a still of each state, <room>__<part>_shown
  // and _hidden, for the judges)
  static const std::string shots = [] {
    const char* e = envGet("TTYD_REMAKE_TOGGLE_AUDIT_SHOTS");
    return e != nullptr ? "," + std::string(e) + "," : std::string();
  }();
  const bool shoot = shots.find("," + t + ",") != std::string::npos;
  switch (phase) {
  case 0:
    hiddenAtLoad = (*static_cast<const uint32_t*>(mapGetMapObj(t.c_str())) & 0x1u) != 0;
    flags.assign(8192, 0);
    flags.resize(size_t(portRemake3dMapFlags(flags.data(), nullptr, 8192)));
    set(true);
    break;
  case 1:
    sig[0] = snapshot(t, gcSeen[0]);
    if (shoot) {
      portShotRequest((room + "__" + t + "_shown").c_str());
    }
    break;
  case 2:
    set(false);
    break;
  case 3:
    sig[1] = snapshot(t, gcSeen[1]);
    if (shoot) {
      portShotRequest((room + "__" + t + "_hidden").c_str());
    }
    break;
  case 4:
    set(true);
    break;
  case 5: {
    sig[2] = snapshot(t, gcSeen[2]);
    portRemake3dMapFlags(nullptr, flags.data(), int(flags.size()));
    const char* verdict;
    if (!drawsUnder(t)) {
      verdict = "none (nothing under it draws)";
      nNone++;
    } else if (sig[0] != sig[2]) {
      verdict = "noisy (the two shown frames differ)";
      nNoisy++;
    } else if (sig[0] != sig[1]) {
      verdict = gcSeen[0] ? "follows (the GameCube's parts draw)" : "follows (the remake's)";
      nFollow++;
    } else if (colour && gcSeen[0]) {
      verdict = "kept (the GameCube draws it at its alpha)";
      nKept++;
    } else if (keptUnder(t)) {
      verdict = "kept (the GameCube draws it; off screen)";
      nKept++;
    } else {
      verdict = "STATIC (the remake stands for it; shown and hidden look the same)";
      nStatic++;
      staticNames += " " + t;
    }
    RLOG("toggleaudit %s: %s%s %s; %s when the audit began", room.c_str(), colour ? "(alpha) " : "", t.c_str(), verdict,
         hiddenAtLoad ? "hidden" : "shown");
    idx++;
    phase = 0;
    wait = 2;
    if (idx == list.size()) {
      RLOG("toggleaudit %s: done, %zu parts: %d follow, %d kept, %d STATIC, %d noisy, %d none;%s", room.c_str(),
           list.size(), nFollow, nKept, nStatic, nNoisy, nNone, staticNames.c_str());
    }
    return;
  }
  }
  phase++;
  wait = 4;
}
} // namespace taudit

// the kept-GameCube sweep's pairing (keepSweep), once a room after the door leaves and the group follows: the GameCube
// parts still drawn go to a placed record (claims, scripted, records), then to a piece of the remake's room (bones),
// then to the room's mesh (cover); what is left is logged as kept
void sweepPair(Mtx room0, const char* tex) {
  if (!keepSweep(nullptr) || sRoom == nullptr) {
    return;
  }
  struct Kept {
    std::string name;
    float lo[3], hi[3];
    int see;
    bool listed; // on the room's keep list, itself or by a group above it (else kept by a claimed record or a house)
    std::string by; // the keep-list joint that keeps it: itself or that group (aji_13's lift S_ugoku_1)
    int shown = 1;  // drawn when the room was paired (0: hidden or disabled then)
    bool toggled = false; // the room's scripts show or hide it (or a joint above it): remake_3d_parttoggles.inc
    bool alone = false;   // stays the GameCube's and pairs with nothing (the toggled-part rule below)
  };
  // (las_29's S_kuro keeps pPlane2_q00767/768, flat dark sheets on the floor: as keep-list parts the cover takes them;
  // left drawn they fought the remake's floor for depth as the camera moved, a jagged dark wedge flipping every frame
  // while walking, r68_flicker1; $TTYD_REMAKE_KEEPUP=0: the part's own name only, as before)
  static const bool keepUpOff = [] {
    const char* e = envGet("TTYD_REMAKE_KEEPUP");
    return e != nullptr && e[0] == '0';
  }();
  auto onList = [](const char* n) {
    for (const char* const* k = sRoom->keep; k != nullptr && *k != nullptr; k++) {
      if (std::strcmp(*k, n) == 0) {
        return true;
      }
    }
    return false;
  };
  auto swapped = [](const char* n) {
    for (const Swap* sw = sRoom->swaps; sw != nullptr && sw->part != nullptr; sw++) {
      if (std::strcmp(sw->part, n) == 0) {
        return true;
      }
    }
    return false;
  };
  std::vector<Kept> kept;
  for (int i = 0;; i++) {
    const char* name = portRemake3dMapPartName(i);
    if (name == nullptr) {
      break;
    }
    // (not: what follows already, what a swap draws as the remake's, the GameCube's water the material picks keep,
    // flowers the tufts stand on)
    if (sDoorHide.count(name) != 0 || swapped(name) || rmat::isGcWater(name) ||
        flowerRow(sRoomName, name) != nullptr) {
      continue;
    }
    // (a part under a keep-list group is a keep-list part too: it was logged "inside a claimed record or a house" and
    // the cover never asked about it; 1212 such parts in the first gcdraw batches were mostly these)
    sSkipQuiet = true;
    const char* keptBy = portRemake3dMapPartKeptBy(name);
    sSkipQuiet = false;
    const std::string by = keptBy != nullptr && !keepUpOff ? keptBy : name; // (KEEPUP=0: its own name only)
    if (by != name && rmat::isGcWater(by.c_str())) {
      continue;
    }
    // The toggled-part rule (mapping #12, 2026-11-19; three bugs of one class: win_04's floor and rails, aji_03's crane
    // console, gor_01's chest board): a remake piece that follows a GameCube part the room's scripts show and hide
    // (remake_3d_parttoggles.inc, from the GameCube game's code) vanishes whenever the script hides that part. Such a part stays the
    // GameCube's, drawn while the script shows it, and pairs with nothing when it is
    //  - see-through: an overlay over solid geometry (win_04's hika_, the glitter over the stage in Flurrie's show,
    //    win_04.c 742/748 show, 854/1539 hide: its copies stood on the remake's wood tiles, hand rails,
    //    floors, a wall and Cover, which hid with it and opened a hole onto the sky): no room piece, cover or record
    //    takes it;
    //  - or, for a placed record, much smaller than the record (under a quarter of its box's volume): a lamp or a
    //    needle on it, not the thing itself (aji_03's crane console followed S_pato4, the siren lamp on it the
    //    room hides until the crane is powered, aji_03.c:1158).
    // Not changed, on purpose: an opaque toggled part a room piece or a record of about its size stands for (a house's
    // inside, S_ie_*_naka, shown only while Mario is in; a box or a wall the scripts hide for good, tik_12's
    // majinai_BOX, gon_04's float boxes): there the remake's thing should hide with it. Door follow and the named
    // pieces are their own rules. kOverlayGroups forces the first case where the decomp table can't see the toggle.
    // Every part the rule leaves alone logs "keepsweep <room>: <part> stays the GameCube's (...)".
    // $TTYD_REMAKE_TOGGLEFOLLOW=0: off (paired as before)
    struct OverlayGroup {
      const char* room;
      const char* group;
    };
    // gor_03's seasonal flower beds (S_kou_kusas01..03: their flowers S_kou_hana0n and grass S_son_kusa0n, one bed
    // per chapter group, gor_03.c's init): the remake's flowers there are GrassDispos emitters we have no model for,
    // so the park's flat grass "covered" them and no flowers drew at all; they draw as the GameCube's in the remake's
    // light (framed stills, 060-remakereveal2)
    static const OverlayGroup kOverlayGroups[] = {{"win_04", "hika_"},
                                                  {"gor_03", "S_kou_kusas01"},
                                                  {"gor_03", "S_kou_kusas02"},
                                                  {"gor_03", "S_kou_kusas03"},
                                                  {"las_26", "S_yukaato"},
                                                  // tou_02's rank posters (p_p_1..3, tou_02.c's rank sets): the
                                                  // lobby wall "covered" them and the remake has none there
                                                  {"tou_02", "p_p_1"}, {"tou_02", "p_p_1_e"},
                                                  {"tou_02", "p_p_2"}, {"tou_02", "p_p_2_e"},
                                                  {"tou_02", "p_p_3"}, {"tou_02", "p_p_3_e"}};
    static const bool toggleOff = envOff("TTYD_REMAKE_TOGGLEFOLLOW");
    bool forced = false;
    for (const OverlayGroup& og : kOverlayGroups) {
      forced = forced || (!toggleOff && sRoomName == og.room && by == og.group);
    }
    Kept k{name, {}, {}, 0, onList(by.c_str()), by};
    Mtx w, rest;
    k.shown = quietPartRest(name, w, rest, k.lo, k.hi, &k.see);
    if (k.shown < 0) {
      continue;
    }
    k.toggled = !toggleOff && (forced || partToggled(sRoomName.c_str(), name));
    if (k.toggled && (forced || k.see != 0)) {
      k.alone = true;
      RLOG("keepsweep %s: %s stays the GameCube's (see-through, the scripts show and hide it: pairs with nothing)",
           sRoomName.c_str(), name);
    }
    // a part under a part a remake leaf follows (door follow, named follows) goes with it: the leaf's bones are the
    // whole piece (eki_02's first gear's first leaf is zanmai_1's hub and its paddles ha_1/pCube*; the second gear's sixth is gia16 and
    // the gear face gia14 under it), so the leaves under the followed part drew GameCube, turning through the
    // remake's. Only a part whose middle lies within the followed part's box, padded by its longest side.
    // $TTYD_REMAKE_DOORKIDS=0: such parts stay in the sweep. A part that stays the GameCube's on its own (k.alone: the
    // scripts show and hide it apart from the door) is no piece of the door: pik_01's notice kami on the shrine door
    // went with the door and the room showed no notice at all (the remake's shrine poster never draws there;
    // framed stills, 060-remakereveal2)
    static const bool kidsOff = envOff("TTYD_REMAKE_DOORKIDS");
    const char* under = nullptr;
    for (int up = 1; !kidsOff && !k.alone && under == nullptr && up < 32; up++) {
      const char* n = portRemake3dMapPartUp(name, up);
      if (n == nullptr) {
        break;
      }
      if (sDoorHide.count(n) == 0) {
        continue;
      }
      Mtx pw, pr;
      float plo[3], phi[3];
      int psee = 0;
      if (quietPartRest(n, pw, pr, plo, phi, &psee) < 0) {
        break;
      }
      const float pad = std::fmax(phi[0] - plo[0], std::fmax(phi[1] - plo[1], phi[2] - plo[2]));
      bool in = true;
      for (int c = 0; c < 3; c++) {
        const float mid = 0.5f * (k.lo[c] + k.hi[c]);
        in = in && mid >= plo[c] - pad && mid <= phi[c] + pad;
      }
      under = in ? n : nullptr;
      break; // (the nearest followed part above decides)
    }
    if (under != nullptr) {
      sDoorHide.insert(k.name);
      RLOG("keepsweep %s: %s left out (under %s, which a remake leaf follows)", sRoomName.c_str(), name, under);
      continue;
    }
    kept.push_back(k);
  }
  auto longest = [](const float* lo, const float* hi) {
    return std::fmax(hi[0] - lo[0], std::fmax(hi[1] - lo[1], hi[2] - lo[2]));
  };
  // boxes alike: each longest side within `ratio` of the other's, middles nearer than `near` x the longer: the
  // distance, else -1
  auto alike = [&](const float* alo, const float* ahi, const float* blo, const float* bhi, float near, float ratio) {
    const float la = longest(alo, ahi), lb = longest(blo, bhi);
    if (la <= 0.0f || lb <= 0.0f || la > ratio * lb || lb > ratio * la) {
      return -1.0f;
    }
    float d2 = 0.0f;
    for (int c = 0; c < 3; c++) {
      const float dc = (alo[c] + ahi[c]) * 0.5f - (blo[c] + bhi[c]) * 0.5f;
      d2 += dc * dc;
    }
    const float d = std::sqrt(d2);
    return d < near * std::fmax(la, lb) ? d : -1.0f;
  };
  std::vector<bool> taken(kept.size(), false);
  // kept parts no room piece follows, singly or as a group: the GameCube draws them only into an offscreen capture,
  // never the main view, so a piece following them stays hidden. las_14's S_ten (pCube1_q00214/215, las_14.c
  // capturemap for the cloud): the floors and then a wall followed them and the room drew floorless / wall-less
  static const char* const kNeverFollowParts[][2] = {{"las_14", "pCube1_q00214"}, {"las_14", "pCube1_q00215"}};
  for (size_t k = 0; k < kept.size(); k++) {
    taken[k] = kept[k].alone; // (the toggled-part rule: drawn as the GameCube's, paired with nothing)
    for (const auto& nf : kNeverFollowParts) {
      taken[k] = taken[k] || (sRoomName == nf[0] && kept[k].name == nf[1]);
    }
    // a Plane or Boat Mode panel (evt_map_entry_airport_harbor's group, by its hand rule): the remake places its own
    // panel from its scripts, so nothing of its room stands for it; every leaf stays the GameCube's, never covered,
    // folded or followed by a room piece (tik_02's rafts were covered by the water but for one leaf; gor_00's were
    // followed by its PlaceshipDecal pieces, leaving the GameCube water's white foam ring bare, a plain white slab)
    if (!taken[k] && kept[k].listed) {
      const PartRule* pr = partRule(sRoomName.c_str(), kept[k].name);
      pr = pr != nullptr ? pr : partRule(sRoomName.c_str(), kept[k].by);
      if (pr != nullptr && std::strcmp(pr->value, "@kept") == 0 &&
          (std::strncmp(pr->why, "the Plane Mode panel", 20) == 0 ||
           std::strncmp(pr->why, "the Boat Mode panel", 19) == 0)) {
        taken[k] = true;
        RLOG("keepsweep %s: %s stays the GameCube's (hand: %s)", sRoomName.c_str(), kept[k].name.c_str(), pr->why);
      }
    }
  }
  // the toggled-part rule for a placed record: a part the scripts show and hide, under a quarter of the record's box
  // by volume, is a lamp or a needle on it, not the thing itself; the record never takes it (see the rule above)
  auto toggledAlone = [&](size_t k, const ClaimBox& cb, const Dispos& d) {
    Kept& kp = kept[k];
    if (kp.alone) {
      return true;
    }
    if (!kp.toggled) {
      return false;
    }
    auto vol = [](const float* lo, const float* hi) {
      return double(hi[0] - lo[0] + 1.0f) * double(hi[1] - lo[1] + 1.0f) * double(hi[2] - lo[2] + 1.0f);
    };
    if (vol(kp.lo, kp.hi) >= 0.25 * vol(cb.lo, cb.hi)) {
      return false;
    }
    kp.alone = true;
    taken[k] = true;
    RLOG("keepsweep %s: %s stays the GameCube's (the scripts show and hide it; under a quarter of %s: pairs with "
         "nothing)", sRoomName.c_str(), kp.name.c_str(), d.record.c_str());
    return true;
  };
  int nRec = 0, nBone = 0, nCover = 0, nKept = 0;
  // named cover: a kept part the remake draws with something of its own that the sweep can't pair by box (it stands
  // beside the part, is bigger, or is the room's backdrop), checked by hand per part (mapping #2, 2026-11-17: the
  // keep-list leftovers of the gcmix gate): the part isn't drawn. Its evidence is the row's comment.
  // $TTYD_REMAKE_NAMEDCOVER=0: the parts are kept again
  struct NamedCover {
    const char* room;
    const char* part;
    const char* by; // what of the remake's draws it (for the log)
  };
  static const NamedCover kNamedCovers[] = {
      // hei_00: the plinths' inset sun/moon (the GameCube's own decal on isi_3/isi_4, moved with them): the swapped
      // StoneMonumentA/B carry them as their Sun/Moon bones; the centre stone's letters are the third stone's
      // Alphabet, shown in its C3 state while the GameCube shows s_moji (restOverlays' kRecPartState)
      {"hei_00", "taiyou_ana", "#h16b01f137a86b641 Sun"},
      {"hei_00", "tuki_ana", "#h16b01c137a86b128 Moon"},
      {"hei_00", "s_moji", "#h16b01d137a86b2db #h27689c7297057a5a (C3)"},
      // muj_12: the GameCube's right wall stands at x 145, the remake's (Wall, its window frame, the ship's window)
      // ends at 131: the GameCube wall showed through the remake's window
      {"muj_12", "S_kabe_r", "Wall + #h05a907e83ecceb35 + #h4a556872255ece0f"},
      // aji_00/aji_01: the GameCube's star backdrop cylinders (x -1800..1200, y -1600..3800); the remake's rooms
      // draw their own far backdrop (its far ground, its sky)
      {"aji_00", "pCylinder6_q00080", "#hc76e1397d7898521/sky"},
      {"aji_00", "pCylinder7_q00081", "#hc76e1397d7898521/sky"},
      {"aji_00", "pCylinder8_q00082", "#hc76e1397d7898521/sky"},
      {"aji_00", "pCylinder9_q00083", "#hc76e1397d7898521/sky"},
      {"aji_01", "pCylinder6_q00080", "#hc76e1397d7898521/sky"},
      {"aji_01", "pCylinder7_q00081", "#hc76e1397d7898521/sky"},
      {"aji_01", "pCylinder8_q00082", "#hc76e1397d7898521/sky"},
      // dou_03/dou_05: water-surface layers (under s03_suimen / S_mizu_ata: the river's edge and reflection strips);
      // the remake's water is its Mobj_WaterCave* records
      {"dou_03", "hashi03", "Mobj_WaterCave*"},
      {"dou_03", "hashi04", "Mobj_WaterCave*"},
      {"dou_03", "hashi05", "Mobj_WaterCave*"},
      {"dou_03", "hashi06", "Mobj_WaterCave*"},
      {"dou_03", "hashi07", "Mobj_WaterCave*"},
      {"dou_03", "polySurface443_q00142", "Mobj_WaterCave*"},
      {"dou_03", "polySurface444_q00065", "Mobj_WaterCave*"},
      {"dou_03", "polySurface444_q00143", "Mobj_WaterCave*"},
      {"dou_05", "hashi023", "#h83ece2859570aa43 / #hb6a0ac659d5112c0"},
      {"dou_05", "hashi024", "#h83ece2859570aa43 / #hb6a0ac659d5112c0"},
      // tik_12: the left incense burner's last leg (the rest of okou_1 went with the claim); the remake's burner
      // is the remake's incense burner
      {"tik_12", "mise_okou_asi_1", "#h60266fe1ed6acfc4"},
      // gor_01: junk-pile props (S_gomi: a crate, cans) and the stall's plank between its posts (S_hasira_hasi);
      // the remake re-dressed both spots with its own records (Mobj_CanA*, Mobj_BoxWood*) and stall mesh
      // (a wooden box, Wood). GUESS for the judge: nothing of the GameCube's junk is missing at these spots
      {"gor_01", "pCube164_q00206", "#hde126d5ce1ef1d02 (25 units over)"},
      {"gor_01", "pCube165_q00181", "the remake's junk records"},
      {"gor_01", "pCylinder2_q00162", "the remake's junk records"},
      {"gor_01", "pPlane357_q00163", "the remake's junk records"},
      {"gor_01", "pCube65_q00226", "stall mesh #hc2759b9ac9d98dbd/#h9b0c180237f7fb88"},
      {"gor_01", "pCube65_q00228", "stall mesh #hc2759b9ac9d98dbd/#h9b0c180237f7fb88"},
      {"gor_01", "pCube67_q00231", "stall mesh #hc2759b9ac9d98dbd/#h9b0c180237f7fb88"},
      // aji_01: the key-slot lamps (S_ekagiN_mid/_aka, S_kagi1_*; aji_01.c 805-808/1555-1573 swap them per key) sit
      // on the remake's placed consoles to the unit (ConsoleBaseA_LightBlue_1..3 x -500 y 3022/2022/1022,
      // _Pink_1..3 x 600 y 1022/22/-978, ConsoleBaseB_Brown x -172 y 2000); the consoles show the lamp in their
      // state (kRecPartState: C2 while _mid shows). The alarm lamps S_lightsN_m/_r (1699-1711) sit on
      // four light bases (y 1081, x -850/-250/250/850) and a fifth (x -104 y 2093)
      {"aji_01", "S_ekagi1_mid", "#h4c5065a8c6e182a6"},
      {"aji_01", "S_ekagi1_aka", "#h4c5065a8c6e182a6"},
      {"aji_01", "S_ekagi2_mid", "#h4c5064a8c6e180f3"},
      {"aji_01", "S_ekagi2_aka", "#h4c5064a8c6e180f3"},
      {"aji_01", "S_ekagi3_mid", "#h4c5063a8c6e17f40"},
      {"aji_01", "S_ekagi3_aka", "#h4c5063a8c6e17f40"},
      {"aji_01", "S_ekagi4_mid", "#hb43f59c8f76468ae"},
      {"aji_01", "S_ekagi4_aka", "#hb43f59c8f76468ae"},
      {"aji_01", "S_ekagi5_mid", "#hb43f58c8f76466fb"},
      {"aji_01", "S_ekagi5_aka", "#hb43f58c8f76466fb"},
      {"aji_01", "S_ekagi6_mid", "#hb43f57c8f7646548"},
      {"aji_01", "S_ekagi6_aka", "#hb43f57c8f7646548"},
      {"aji_01", "S_kagi1_mid", "#h18d775ffa8d4ee57"},
      {"aji_01", "S_kagi1_aka", "#h18d775ffa8d4ee57"},
      {"aji_01", "l1m1", "#he7faf9b5bcdca9d6"},
      {"aji_01", "l1m2", "#he7faf9b5bcdca9d6"},
      {"aji_01", "l1r1", "#he7faf9b5bcdca9d6"},
      {"aji_01", "l1r2", "#he7faf9b5bcdca9d6"},
      {"aji_01", "l2m1", "#h951fb51caa83357a"},
      {"aji_01", "l2m2", "#h951fb51caa83357a"},
      {"aji_01", "l2r1", "#h951fb51caa83357a"},
      {"aji_01", "l2r3", "#h951fb51caa83357a"},
      {"aji_01", "l3m1", "#h951fb61caa83372d"},
      {"aji_01", "l3m3", "#h951fb61caa83372d"},
      {"aji_01", "l3r1", "#h951fb61caa83372d"},
      {"aji_01", "l3r2", "#h951fb61caa83372d"},
      {"aji_01", "l4m1", "#h951fa71caa831db0"},
      {"aji_01", "l4m2", "#h951fa71caa831db0"},
      {"aji_01", "l4r1", "#h951fa71caa831db0"},
      {"aji_01", "l4r2", "#h951fa71caa831db0"},
      {"aji_01", "l5m1", "#h951faa1caa8322c9"},
      {"aji_01", "l5m3", "#h951faa1caa8322c9"},
      {"aji_01", "l5r1", "#h951faa1caa8322c9"},
      {"aji_01", "l5r2", "#h951faa1caa8322c9"},
      // gon_04: the floating boxes, hidden by the room's init (gon_04.c 1123-1126) where the float blocks
      // mobj_fltbl01/02 appear: never seen; the sweep met them before the init ran
      {"gon_04", "fuyu_box01", "nothing (hidden at init; the float blocks stand there)"},
      {"gon_04", "fuyu_box02", "nothing (hidden at init; the float blocks stand there)"},
      // dou_04: the water ring under the big floating box (box_trans moves it with s04_m_hako_a, x/z only); the
      // remake's wooden step box (claimed, at x -73 over its middle -75) follows the box with its waterline
      {"dou_04", "mizuhashi", "#h5aef2a5003837163"},
      // eki_02 (mapping #4): the contraptions' flat shadows at the floor (y 140-141) under parts the remake's records
      // follow: the gear train's (polySurface173's five strips under gia6..10) is a gear record's shadow decal;
      // sikake_2's and sikake_4's are the cylinder records' shadow shapes; the trap wall's
      // (pPlane14 x 412..432 z -51..99) the trap wall record's shadow decal (x 414..436 z -46..99); sikake_3's disc
      // shadow has no record bone (GUESS: the remake's floor bake under it)
      {"eki_02", "polySurface178", "#hfebe5a437b390386 #h8763649f10f4f3fd"},
      {"eki_02", "polySurface180", "#hfebe5a437b390386 #h8763649f10f4f3fd"},
      {"eki_02", "polySurface182", "#hfebe5a437b390386 #h8763649f10f4f3fd"},
      {"eki_02", "polySurface183", "#hfebe5a437b390386 #h8763649f10f4f3fd"},
      {"eki_02", "polySurface184", "#hfebe5a437b390386 #h8763649f10f4f3fd"},
      {"eki_02", "pCylinder23_q00103", "#hf3978a3ecbcdbce6 #h6769f59bdb06e0d4"},
      {"eki_02", "pCylinder25_q00112", "#hf3978c3ecbcdc04c #he635f98ddf3cff02"},
      {"eki_02", "pPlane14", "#h73998dd94558cc8c #h819b73192b2410e9"},
      {"eki_02", "pCylinder24_q00109", "#hfebe5d437b39089f (floor bake under it)"},
      // the trap wall's three cog discs (sikake_10 group9/10/11 pCylinder27_*, z -36..87, one each) are a gear record's
      // one long Gear (z -32..86); its first leaf follows the middle one (q00098) by box, the outer two go with it
      {"eki_02", "pCylinder27_q00100", "#hfebe5e437b390a52 Gear"},
      {"eki_02", "pCylinder27_q00102", "#hfebe5e437b390a52 Gear"},
      // gor_02's junk-pile bottles (S_gomi/group23192, x -356..-335 z -487..-454): the remake re-dressed the spot with
      // the junk town chair (x -338) and its bottles; GUESS like gor_01's junk (ms01 audit #7: drawn GameCube)
      {"gor_02", "pCylinder2_q00156", "#hbde3d3980124b0b9 / Mobj_BottleH_*"},
      {"gor_02", "pCylinder2_q00160", "#hbde3d3980124b0b9 / Mobj_BottleH_*"},
      // gor_00's breakwater: seven GameCube tetrapods (S_tetora_r pCone1..7, x 146..327 z 460..612); the remake's
      // the remake's tetrapod pile (x 152..305 z 504..602) holds six of the spots, pCone2 (x 264..327 z 460..527) sticks out
      {"gor_00", "pCone2_q00347", "#ha9f10b05cd1db24c (the remake's pile)"},
      // gor_00's bucket handle (S_baket02, a thin bar over the rim): the remake's bucket (the water bucket as
      // the plain one, x -532..-500 y 15..36) is one mesh with its handle; its Sync leaves take S_baket01/03 by box
      {"gor_00", "S_baket02", "#h1695c36d05a3c9a7 (#h4f0b90cc51637a83)"},
      // nok_01's flowering bushes by the houses (S_ie_kusa02 by the yellow house's steps, S_son_kusa03, S_taro_kusa01:
      // stacked flat cut-outs, taller than the remake's): the remake room's Hedge mesh stands on every one's footprint
      // (917-4221 Hedge points inside each box, y 46..138), too low for the cover's 50% (audit #7 nok_01 clip 6)
      // gor_00's TV screen (S_kmn/TV/gamen, x -418..-397 y 53..69, no script names it): the remake's television (x -434..-374
      // y 37..104) draws its screen as its Monitor bone (its first leaf, with the set)
      {"gor_00", "gamen", "#h8f91ed37c595c6dc Monitor"},
      // aaa_00's ground dressing at the front-right tree (S_deco group3713002 polySurface975, x 54..171 y 0..20
      // z 330..380, and the grass card S_kusa_ pPlane54, x 137..148 z 355): kept only as inside the claimed
      // the remake tree's box (x -8..191 z 314..427); the remake's Ground and the tree's own base stand there
      // (audit #7 ms01: drawn GameCube). GUESS for the judge: nothing of the GameCube's is missing at the tree's foot
      {"aaa_00", "polySurface975_q00321", "Ground + #h542929f655f8446a"},
      {"aaa_00", "pPlane54_q00292", "Ground + #h542929f655f8446a"},
      {"nok_01", "S_ie_kusa02_kage", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_ie_kusa02a", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_ie_kusa02b", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_ie_kusa02c", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_ie_kusa02d", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_ie_kusa02e", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_son_kusa03a", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_son_kusa03b", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_taro_kusa01a", "#h1c2f71acc968ab32 (room mesh)"},
      {"nok_01", "S_taro_kusa01b", "#h1c2f71acc968ab32 (room mesh)"},
  };
  static const bool namedCoverOff = envOff("TTYD_REMAKE_NAMEDCOVER");
  // group covers: every kept part under a keep-list group (by name prefix) whose remake stand-in is a placed record
  // family of the room: Boggly Woods' trees (S_tree_mki trunks, S_tree_ha canopies with their S_oku_01H* leaf cards)
  // are the remake's tree records, each trunk and its own leaf canopy (offline: the first tree's leaf shapes
  // y 4.7..31.3, Trunk 0..13.1; the remake rooms have no canopy mesh). The canopies drew GameCube over the
  // remake's trees (audit #7 gcmix: win_00 60 parts, win_01 28, win_02 62, win_03 32). The trunks the remake's
  // leaves follow move as before (a covered part still leads its follower). $TTYD_REMAKE_NAMEDCOVER=0: kept
  struct GroupCover {
    const char* room;
    const char* by;     // the keep-list joint's prefix
    const char* record; // the room's placed record family that stands for it
  };
  static const GroupCover kGroupCovers[] = {
      {"win_00", "S_tree_", "Mobj_TreeC"}, {"win_01", "S_tree_", "Mobj_TreeC"}, {"win_02", "S_tree_", "Mobj_TreeC"},
      {"win_03", "S_tree_", "Mobj_TreeC"}, {"win_06", "S_tree_", "Mobj_TreeC"},
  };
  for (const GroupCover& gc : kGroupCovers) {
    if (namedCoverOff || sRoomName != gc.room ||
        std::none_of(sDispos.begin(), sDispos.end(),
                     [&](const Dispos& d) { return d.record.rfind(gc.record, 0) == 0; })) {
      continue;
    }
    int n = 0;
    for (size_t k = 0; k < kept.size(); k++) {
      if (!taken[k] && (kept[k].by.rfind(gc.by, 0) == 0 || kept[k].name.rfind(gc.by, 0) == 0)) {
        taken[k] = true;
        sSweepHide.insert(kept[k].name);
        nCover++;
        n++;
      }
    }
    RLOG("keepsweep %s: %d parts under %s* left out (the remake's %s* records draw them)", sRoomName.c_str(), n, gc.by,
         gc.record);
  }
  for (const NamedCover& nc : kNamedCovers) {
    if (namedCoverOff || sRoomName != nc.room) {
      continue;
    }
    for (size_t k = 0; k < kept.size(); k++) {
      if (!taken[k] && kept[k].name == nc.part) {
        taken[k] = true;
        sSweepHide.insert(kept[k].name);
        nCover++;
        RLOG("keepsweep %s: %s left out (named: the remake's %s draws it)", sRoomName.c_str(), nc.part, nc.by);
        bridgePart(nc.part, std::string("rec:") + nc.by, PORT_RB_EXACT);
      }
    }
  }
  // floor tiles: aji_02/05/12's panel floors (hikaru_yuka: hikaru_NN lit, nashi_NN unlit, the scripts swap them per
  // route) are the remake's placed tile records, one a panel: each record takes the kept panels whose
  // middles lie over it (not drawn), and shows its lit state C2 while its hikaru_ panel shows (sTileLit, read with
  // kRecPartState). $TTYD_REMAKE_TILES=0: off
  sTileLit.clear();
  static const bool tilesOff = envOff("TTYD_REMAKE_TILES");
  for (size_t i = 0; !tilesOff && i < sDispos.size(); i++) {
    const Dispos& d = sDispos[i];
    if (d.model.size() < 20 || !rtNameEq("#h8d6280918da4da50", d.model.c_str() + d.model.size() - 20)) {
      continue;
    }
    Model* m = modelFor(d.model, tex, true);
    if (m == nullptr) {
      continue;
    }
    ClaimBox cb;
    recordBox(d, *m, room0, cb);
    for (size_t k = 0; k < kept.size(); k++) {
      const Kept& kp = kept[k];
      if (taken[k] || (kp.by.rfind("hikaru_", 0) != 0 && kp.by.rfind("nashi_", 0) != 0)) {
        continue;
      }
      const float mx = 0.5f * (kp.lo[0] + kp.hi[0]), mz = 0.5f * (kp.lo[2] + kp.hi[2]);
      if (mx < cb.lo[0] || mx > cb.hi[0] || mz < cb.lo[2] || mz > cb.hi[2] || longest(kp.lo, kp.hi) > 2.0f * longest(cb.lo, cb.hi)) {
        continue;
      }
      taken[k] = true;
      sSweepHide.insert(kp.name);
      nCover++;
      if (kp.by.rfind("hikaru_", 0) == 0) {
        sTileLit[d.record] = kp.by;
      }
      RLOG("keepsweep %s: %s left out (the remake's tile %s)", sRoomName.c_str(), kp.name.c_str(), d.record.c_str());
      bridgePart(kp.name, "rec:" + d.record, PORT_RB_POSITION);
    }
  }
  // records: a swept record takes every kept part its shapes cover; a scripted or plain one the one part alike it
  if (keepSweep("records") || keepSweep("claims") || keepSweep("scripted")) {
    std::vector<bool> hasLeaf(sDispos.size(), false);
    for (const DoorLeaf& l : sDoorLeaves) {
      if (l.rec < hasLeaf.size()) {
        hasLeaf[l.rec] = true;
      }
    }
    std::vector<std::vector<size_t>> parts(sDispos.size());
    struct Cand {
      float dist;
      size_t rec, part;
    };
    std::vector<Cand> cands;
    std::vector<ClaimBox> boxes(sDispos.size());
    std::vector<bool> boxOk(sDispos.size(), false);
    for (size_t i = 0; i < sDispos.size(); i++) {
      Dispos& d = sDispos[i];
      // (a claimed record with leaves paired goes on when the sweep may take the rest of it: tou_01's gondola,
      // whose door leaf follows g_mon while the car leaf, too tall for norutokoro, drew landed in the plaza with
      // the GameCube's gondora raised and hidden; audit #7 clip 3. $TTYD_REMAKE_LEAFREST=0: such records skip, as
      // before)
      static const bool leafRestOff = envOff("TTYD_REMAKE_LEAFREST");
      if ((hasLeaf[i] && (!d.swept || leafRestOff)) || groupFollowOf(sRoomName, d.record) != nullptr ||
          (!houseClaimOld() && houseRecord(d.record))) {
        continue;
      }
      if (!d.swept && !d.scripted && !keepSweep("records")) {
        continue;
      }
      Model* m = modelFor(d.model, tex, true);
      if (m == nullptr) {
        continue;
      }
      recordBox(d, *m, room0, boxes[i]);
      boxOk[i] = true;
      const ClaimBox& cb = boxes[i];
      for (size_t k = 0; k < kept.size(); k++) {
        const Kept& kp = kept[k];
        if (d.swept) {
          // (as the claim keep tests a claimed record: inside its box, most of it inside its shapes)
          bool in = true;
          for (int c = 0; c < 3 && in; c++) {
            const float pad = 5.0f + 0.05f * (cb.hi[c] - cb.lo[c]);
            in = kp.lo[c] >= cb.lo[c] - pad && kp.hi[c] <= cb.hi[c] + pad;
          }
          if (in && (cb.shapes.empty() || shapeCover(cb, kp.lo, kp.hi, 0.5) >= 0.5) && !toggledAlone(k, cb, d)) {
            parts[i].push_back(k);
          }
          continue;
        }
        if (kp.see != 0 || longest(kp.lo, kp.hi) > 400.0f || toggledAlone(k, cb, d)) {
          continue;
        }
        // a plain record (always shown in the remake) never takes a part hidden or disabled when the room loads:
        // tou_01's hot dog balloons (four records) paired with the stand's other-language signs (J_hot, E_hot,
        // D_hot ... disabled on the US disc) and drew never (audit #7 clip 3). $TTYD_REMAKE_RECSHOWN=0: they may
        static const bool recShownOff = envOff("TTYD_REMAKE_RECSHOWN");
        if (!d.scripted && kp.shown == 0 && !recShownOff) {
          continue;
        }
        const float dist = d.scripted ? alike(cb.lo, cb.hi, kp.lo, kp.hi, 0.5f, 2.0f)
                                      : alike(cb.lo, cb.hi, kp.lo, kp.hi, 0.25f, 1.5f);
        if (dist >= 0.0f) {
          cands.push_back({dist, i, k});
        }
      }
      // a claimed record placed beside its GameCube part rather than over it (tik_12's magic box stands 20 units
      // from majinai_BOX, which the room's init hides): none of the part inside its box, it drew where placed while
      // the GameCube's box was hidden. It takes the kept parts whose middles lie within half its size of its box and
      // no bigger than it, so it hides and moves with them. $TTYD_REMAKE_CLAIMNEAR=0: as before
      static const bool nearOff = envOff("TTYD_REMAKE_CLAIMNEAR");
      if (d.swept && parts[i].empty() && !nearOff && !hasLeaf[i]) {
        const float lc = longest(cb.lo, cb.hi);
        for (size_t k = 0; k < kept.size(); k++) {
          const Kept& kp = kept[k];
          bool in = longest(kp.lo, kp.hi) <= lc;
          for (int c = 0; c < 3 && in; c++) {
            const float mid = (kp.lo[c] + kp.hi[c]) * 0.5f;
            in = mid >= cb.lo[c] - 0.5f * lc && mid <= cb.hi[c] + 0.5f * lc;
          }
          if (in && !toggledAlone(k, cb, d)) {
            parts[i].push_back(k);
          }
        }
        if (!parts[i].empty()) {
          RLOG("keepsweep %s: claimed %s takes %zu kept parts near it (none inside its box)", sRoomName.c_str(),
               d.record.c_str(), parts[i].size());
        }
      }
    }
    // (the swept records first, in the room's order; then the alike pairs, nearest first, one to one)
    for (size_t i = 0; i < sDispos.size(); i++) {
      std::vector<size_t> mine;
      for (size_t k : parts[i]) {
        if (!taken[k]) {
          mine.push_back(k);
        }
      }
      if (mine.empty()) {
        continue;
      }
      parts[i] = mine;
      for (size_t k : mine) {
        taken[k] = true;
      }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.dist < b.dist; });
    for (const Cand& c : cands) {
      if (taken[c.part] || !parts[c.rec].empty()) {
        continue;
      }
      taken[c.part] = true;
      parts[c.rec].push_back(c.part);
    }
    // a scripted record alike a GameCube part the room doesn't keep (tou_05's desk: the scripts leave
    // that part alone, so the remake's record draws where placed, as the part does)
    std::vector<std::string> unkeptLike(sDispos.size());
    {
      std::set<std::string> keptNames;
      for (const Kept& kp : kept) {
        keptNames.insert(kp.name);
      }
      struct Box {
        std::string name;
        float lo[3], hi[3];
      };
      std::vector<Box> all;
      sSweepAskAll = true;
      for (int i = 0;; i++) {
        const char* name = portRemake3dMapPartName(i);
        if (name == nullptr) {
          break;
        }
        Box bx{name, {}, {}};
        Mtx w, rest;
        int see = 0;
        if (keptNames.count(name) == 0 && quietPartRest(name, w, rest, bx.lo, bx.hi, &see) >= 0) {
          all.push_back(bx);
        }
      }
      sSweepAskAll = false;
      for (size_t i = 0; i < sDispos.size(); i++) {
        if (!sDispos[i].scripted || !parts[i].empty() || !boxOk[i]) {
          continue;
        }
        float best = -1.0f;
        for (const Box& bx : all) {
          if (longest(bx.lo, bx.hi) > 400.0f) {
            continue;
          }
          const float dist = alike(boxes[i].lo, boxes[i].hi, bx.lo, bx.hi, 0.5f, 2.0f);
          if (dist >= 0.0f && (best < 0.0f || dist < best)) {
            best = dist;
            unkeptLike[i] = bx.name;
          }
        }
      }
    }
    for (size_t i = 0; i < sDispos.size(); i++) {
      Dispos& d = sDispos[i];
      if (parts[i].empty() && !unkeptLike[i].empty()) {
        d.followed = true;
        nRec++;
        RLOG("keepsweep %s: scripted %s stands for %s (not kept: drawn where placed)", sRoomName.c_str(),
             d.record.c_str(), unkeptLike[i].c_str());
        continue;
      }
      if (parts[i].empty() && hasLeaf[i]) {
        continue; // (its leaves follow already)
      }
      if (parts[i].empty()) {
        if (d.swept || d.scripted) {
          RLOG("keepsweep %s: %s %s follows no kept part (%s)", sRoomName.c_str(),
               d.swept ? "claimed" : (d.evtOnly ? "hit-scripted" : "scripted"), d.record.c_str(),
               d.swept || d.evtOnly ? "drawn where placed" : "left out, as the remake's own scripts show it");
        }
        if (d.swept || d.evtOnly) {
          d.followed = true; // (drawn where placed: the claim stood for a GameCube part the room no longer keeps)
        }
        continue;
      }
      // the record's root bones follow the biggest of its parts; every one of them is left out
      size_t main = parts[i][0];
      float best = -1.0f;
      for (size_t k : parts[i]) {
        const Kept& kp = kept[k];
        const float v = (kp.hi[0] - kp.lo[0] + 1.0f) * (kp.hi[1] - kp.lo[1] + 1.0f) * (kp.hi[2] - kp.lo[2] + 1.0f);
        if (v > best) {
          best = v;
          main = k;
        }
        sDoorHide.insert(kp.name);
      }
      Model* m = modelFor(d.model, tex, true);
      // (a record whose leaves follow already: the rest of it follows the keep-list group that keeps its parts, the
      // gondola as a whole, shown while any part under it is; its paired leaves keep their own parts, doorApply)
      const bool byGroup = hasLeaf[i] && kept[main].listed && kept[main].by != kept[main].name;
      for (size_t b = 0; m != nullptr && b < m->bones.size(); b++) {
        if (m->bones[b].parent < 0) {
          sDoorLeaves.push_back({i, int(b), byGroup ? kept[main].by : kept[main].name, kept[main].see, byGroup});
        }
      }
      d.followed = true;
      nRec++;
      std::string also;
      for (size_t k : parts[i]) {
        if (k != main) {
          also += " " + kept[k].name;
        }
        bridgePart(kept[k].name, "rec:" + d.record, d.swept ? PORT_RB_EXACT : PORT_RB_POSITION); // (claimed: EXACT)
      }
      RLOG("keepsweep %s: %s %s follows %s%s%s", sRoomName.c_str(),
           d.swept ? "claimed" : (d.scripted ? "scripted" : "placed"), d.record.c_str(), kept[main].name.c_str(),
           also.empty() ? "" : "; also left out:", also.c_str());
    }
  }
  // the room's own shapes at rest (world), for the pieces and the cover
  struct RoomShape {
    int bone;
    float lo[3], hi[3];
  };
  std::vector<RoomShape> shapes;
  const size_t nb = sRoomModel ? sRoomModel->bones.size() : 0;
  if (sRoomModel) {
    for (const Shape& s : sRoomModel->shapes) {
      if (s.skin >= 2 || !s.bi.empty() || size_t(s.bone) >= sRoomWorld.size()) {
        continue;
      }
      Mtx w, pw;
      std::memcpy(w, sRoomWorld[size_t(s.bone)].data(), sizeof(Mtx));
      PSMTXConcat(room0, w, pw);
      RoomShape rs{s.bone, {}, {}};
      worldBox(pw, s.lo, s.hi, rs.lo, rs.hi);
      shapes.push_back(rs);
    }
  }
  // a bone shown at rest with every bone above it (an always-hidden one allowed: sweepRelink opens it)
  auto shownAtRest = [&](int b) {
    for (int up = b; up >= 0; up = sRoomModel->bones[size_t(up)].parent) {
      if (size_t(up) >= sRoomVisBase.size() || !sRoomVisBase[size_t(up)]) {
        return false;
      }
    }
    return true;
  };
  if (keepSweep("bones") && sRoomModel) {
    const Model& m = *sRoomModel;
    std::vector<std::array<float, 6>> bb(nb);
    std::vector<bool> has(nb, false);
    for (const RoomShape& rs : shapes) {
      for (int up = rs.bone; up >= 0; up = m.bones[size_t(up)].parent) {
        std::array<float, 6>& x = bb[size_t(up)];
        for (int c = 0; c < 3; c++) {
          x[size_t(c)] = has[size_t(up)] ? std::fmin(x[size_t(c)], rs.lo[c]) : rs.lo[c];
          x[size_t(c) + 3] = has[size_t(up)] ? std::fmax(x[size_t(c) + 3], rs.hi[c]) : rs.hi[c];
        }
        has[size_t(up)] = true;
      }
    }
    // (not a bone a link, a story gate or the camera-side walls already drive, nor one over or under such a bone)
    std::vector<int> driven;
    for (const auto& [part, b] : sHideLinks) {
      driven.push_back(b);
    }
    for (const auto& [part, b] : sHideLinksAfter) {
      driven.push_back(b);
    }
    for (const StoryGate& g : sStoryGates) {
      driven.push_back(g.bone);
    }
    for (const CamSideBone& g : sCamSide) {
      driven.push_back(g.bone);
    }
    auto freeBone = [&](int b) {
      for (int d : driven) {
        if (boneUnder(m, b, d) || boneUnder(m, d, b)) {
          return false;
        }
      }
      return true;
    };
    struct Cand {
      float dist;
      int bone;
      size_t part;
      float iou;
    };
    // the piece and the part must also share most of their boxes (each side at least 4 units: planes are thin):
    // alike alone paired pik_00's parasol, table and rose arch, and gor_01's bottle and wall, with GameCube parts
    // 8 to 113 units off, so the pieces hid or moved with the wrong part while the GameCube's drew.
    // $TTYD_REMAKE_SWEEPIOU=0: alike alone
    static const bool bonesLoose = [] {
      const char* e = envGet("TTYD_REMAKE_SWEEPIOU");
      return e != nullptr && e[0] == '0';
    }();
    auto boxOverlap = [](const float* alo, const float* ahi, const float* blo, const float* bhi) {
      double inter = 1.0, va = 1.0, vb = 1.0;
      for (int c = 0; c < 3; c++) {
        const float am = 0.5f * (alo[c] + ahi[c]), ah = std::fmax(2.0f, 0.5f * (ahi[c] - alo[c]));
        const float bm = 0.5f * (blo[c] + bhi[c]), bh = std::fmax(2.0f, 0.5f * (bhi[c] - blo[c]));
        const float lo = std::fmax(am - ah, bm - bh), hi = std::fmin(am + ah, bm + bh);
        inter *= hi > lo ? double(hi - lo) : 0.0;
        va *= double(2.0f * ah);
        vb *= double(2.0f * bh);
      }
      return float(inter / (va + vb - inter));
    };
    // named pieces: a room piece that follows a keep-list group, checked by hand where the box rules can't pair it
    // ({room, piece, group}): the piece follows the group's biggest leaf, every leaf of the group is left out.
    // dou_09 (mapping #4): the rope bridge S_hasi_m (20 leaves x -438..-122 y 0..25, the "moku" map animation sways
    // it) is the room's Bridge (its two bridge bones + Chain x -423..-126 y 3..59); its union shares 35% of the box with Bridge
    // (the chains stand 30 units over the GameCube's ropes), under the group rule's 40%. The bridge was hidden and
    // the GameCube's kept (kHideDou09). $TTYD_REMAKE_NAMEDPIECE=0: off (the GameCube's bridge draws again)
    // A group may also be a joint under the keep-list one (jon_06's dokan_2_s under dokan). A part no kept leaf
    // matches (a placed record already follows it and leaves it out) is followed by its name alone: muj_11's door
    // ornaments go with S_doa_rb, which the ship's door record follows. shift: the piece moved by it first (GameCube
    // units), where the remake placed it apart. A hidden bone (Room::hide) shows once it follows (hideExcept).
    // Hidden-remake-piece rows (mapping #6; were kHide + keep): las_09's chain chomp statues follow wan3/wan1 (the
    // bomb hides them); jon_06's ceiling pipe and its rim (the remake's hung 150 west of the GameCube's, which Mario
    // comes out of) follow dokan_2_s, moved 150 east; muj_11's east-door ornaments swing with the door; dou_02's
    // needle tips (a plane at the spikes' top) move with the spikes (S_yari, the needle trap record's)
    struct NamedPiece {
      const char* room;
      const char* bone;
      const char* group;
      float shift[3];
    };
    static const NamedPiece kNamedPieces[] = {
        {"dou_09", "Bridge", "S_hasi_m", {0, 0, 0}},
        {"las_09", "#h26e09b72c95a9694", "wan3", {0, 0, 0}},
        {"las_09", "#hda3a932b49a3e6fd", "wan1", {0, 0, 0}},
        {"jon_06", "#h9e57c20d24471b3e", "dokan_2_s", {150, 0, 0}},
        {"jon_06", "#h45ef640b4d3f11e1", "polySurface1_q00020", {150, 0, 0}},
        {"muj_11", "#h859a761e0f4d275f", "S_doa_rb", {0, 0, 0}},
        {"muj_11", "#hf153706623884c25", "S_doa_rb", {0, 0, 0}},
        {"dou_02", "#h01512693569caaff", "polySurface410_q00137", {0, 0, 0}},
    };
    static const bool namedPieceOff = envOff("TTYD_REMAKE_NAMEDPIECE");
    auto underGroup = [](const std::string& part, const char* group) {
      for (int up = 0; up < 32; up++) {
        const char* n = portRemake3dMapPartUp(part.c_str(), up);
        if (n == nullptr) {
          return false;
        }
        if (std::strcmp(n, group) == 0) {
          return true;
        }
      }
      return false;
    };
    for (const NamedPiece& np : kNamedPieces) {
      if (namedPieceOff || sRoomName != np.room) {
        continue;
      }
      const int bone = boneIndex(m, np.bone);
      size_t main = kept.size();
      float best = -1.0f;
      int n = 0;
      for (size_t k = 0; bone >= 0 && k < kept.size(); k++) {
        const Kept& kp = kept[k];
        if ((taken[k] && !kp.alone) || (kp.by != np.group && kp.name != np.group && !underGroup(kp.name, np.group))) {
          continue;
        }
        const float v = (kp.hi[0] - kp.lo[0] + 1.0f) * (kp.hi[1] - kp.lo[1] + 1.0f) * (kp.hi[2] - kp.lo[2] + 1.0f);
        if (v > best) {
          best = v;
          main = k;
        }
        taken[k] = true;
        sSweepHide.insert(kp.name);
        n++;
      }
      Mtx pw, prest;
      float plo[3], phi[3];
      int psee = 0;
      if (main < kept.size()) {
        sSweepBones.push_back({bone, kept[main].name, kept[main].see, {np.shift[0], np.shift[1], np.shift[2]}});
        nBone++;
        RLOG("keepsweep %s: room piece %s follows group %s (%d parts, by %s; named)", sRoomName.c_str(), np.bone,
             np.group, n, kept[main].name.c_str());
        bridgePart(np.group, std::string("bone:") + np.bone, PORT_RB_EXACT);
      } else if (bone >= 0 && quietPartRest(np.group, pw, prest, plo, phi, &psee) >= 0) {
        sSweepBones.push_back({bone, np.group, psee, {np.shift[0], np.shift[1], np.shift[2]}});
        nBone++;
        RLOG("keepsweep %s: room piece %s follows %s (named; the part is already left out)", sRoomName.c_str(),
             np.bone, np.group);
        bridgePart(np.group, std::string("bone:") + np.bone, PORT_RB_EXACT);
      } else {
        RLOG("keepsweep %s: named piece %s for %s: %s", sRoomName.c_str(), np.bone, np.group,
             bone < 0 ? "no such bone" : "no kept part of the group");
      }
    }
    std::vector<Cand> cands;
    for (size_t k = 0; k < kept.size(); k++) {
      const Kept& kp = kept[k];
      if (taken[k] || longest(kp.lo, kp.hi) > 600.0f) {
        continue;
      }
      for (size_t b = 0; b < nb; b++) {
        if (!has[b] || m.bones[b].parent < 0) {
          continue;
        }
        const float dist = alike(bb[b].data(), bb[b].data() + 3, kp.lo, kp.hi, 0.35f, 1.6f);
        const float iou = dist >= 0.0f ? boxOverlap(bb[b].data(), bb[b].data() + 3, kp.lo, kp.hi) : 0.0f;
        if (dist >= 0.0f && (bonesLoose || iou >= 0.4f)) {
          cands.push_back({dist, int(b), k, iou});
        }
      }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.dist < b.dist; });
    // room pieces that never follow a kept part: the part is hidden from the main view for reasons of its own, and the
    // piece is the room's floor. las_14's S_ten (pCube1_q00214/215) is drawn into the cloud's offscreen capture
    // (las_14.c capturemap), not the main view, so the floors following it left the room floorless (the lower half
    // black at spawn and every corner)
    // (by the kept part: no other piece may take it either, or the room's walls follow it instead)
    static const char* const kNeverFollow[][2] = {{"las_14", "pCube1_q00214"}, {"las_14", "pCube1_q00215"}};
    auto neverFollow = [&](size_t part) {
      for (const auto& nf : kNeverFollow) {
        if (sRoomName == nf[0] && kept[part].name == nf[1]) {
          return true;
        }
      }
      return false;
    };
    for (const Cand& c : cands) {
      if (taken[c.part] || !shownAtRest(c.bone) || !freeBone(c.bone) || neverFollow(c.part)) {
        continue;
      }
      bool clash = false; // (one piece per part; none inside another's)
      for (const SweepBone& sb : sSweepBones) {
        clash = clash || boneUnder(m, c.bone, sb.bone) || boneUnder(m, sb.bone, c.bone);
      }
      if (clash) {
        continue;
      }
      taken[c.part] = true;
      sSweepBones.push_back({c.bone, kept[c.part].name, kept[c.part].see});
      sSweepHide.insert(kept[c.part].name);
      nBone++;
      RLOG("keepsweep %s: room piece %s follows %s (%.1f apart, boxes %.0f%% shared%s)", sRoomName.c_str(),
           m.bones[size_t(c.bone)].name.c_str(), kept[c.part].name.c_str(), c.dist, 100.0f * c.iou,
           kept[c.part].see != 0 ? ", see-through" : "");
      bridgePart(kept[c.part].name, "bone:" + m.bones[size_t(c.bone)].name, PORT_RB_POSITION);
    }
    // groups: a keep-list group's leaves still drawn, together alike a piece of the remake's room (the remake built
    // aji_13's lifts S_ugoku_*, gor_01's stall S_roten, dou_09's bridge S_hasi_m as one piece where the GameCube has
    // 2-20 leaves, so no leaf alone is alike it): the piece follows the group's biggest leaf (the leaves move with
    // their group), every leaf is left out. $TTYD_REMAKE_SWEEPGROUPS=0: off
    static const bool groupsOff = envOff("TTYD_REMAKE_SWEEPGROUPS");
    if (!groupsOff) {
      std::map<std::string, std::vector<size_t>> groups;
      for (size_t k = 0; k < kept.size(); k++) {
        if (!taken[k] && kept[k].listed && kept[k].by != kept[k].name) {
          groups[kept[k].by].push_back(k);
        }
      }
      struct GCand {
        float dist;
        int bone;
        const std::string* group;
        float iou;
      };
      std::vector<GCand> gcands;
      for (const auto& [g, ks] : groups) {
        if (ks.size() < 2) {
          continue; // (one leaf: the leaf pass asked about that same box)
        }
        std::array<float, 6> u{kept[ks[0]].lo[0], kept[ks[0]].lo[1], kept[ks[0]].lo[2],
                               kept[ks[0]].hi[0], kept[ks[0]].hi[1], kept[ks[0]].hi[2]};
        for (size_t k : ks) {
          for (int c = 0; c < 3; c++) {
            u[size_t(c)] = std::fmin(u[size_t(c)], kept[k].lo[c]);
            u[size_t(c) + 3] = std::fmax(u[size_t(c) + 3], kept[k].hi[c]);
          }
        }
        if (longest(u.data(), u.data() + 3) > 600.0f) {
          continue;
        }
        for (size_t b = 0; b < nb; b++) {
          if (!has[b] || m.bones[b].parent < 0) {
            continue;
          }
          const float dist = alike(bb[b].data(), bb[b].data() + 3, u.data(), u.data() + 3, 0.35f, 1.6f);
          const float iou = dist >= 0.0f ? boxOverlap(bb[b].data(), bb[b].data() + 3, u.data(), u.data() + 3) : 0.0f;
          if (dist >= 0.0f && iou >= 0.4f) {
            gcands.push_back({dist, int(b), &g, iou});
          }
        }
      }
      std::sort(gcands.begin(), gcands.end(), [](const GCand& a, const GCand& b) { return a.dist < b.dist; });
      std::set<std::string> done;
      for (const GCand& c : gcands) {
        if (done.count(*c.group) != 0 || !shownAtRest(c.bone) || !freeBone(c.bone)) {
          continue;
        }
        bool clash = false;
        for (const SweepBone& sb : sSweepBones) {
          clash = clash || boneUnder(m, c.bone, sb.bone) || boneUnder(m, sb.bone, c.bone);
        }
        if (clash) {
          continue;
        }
        const std::vector<size_t>& ks = groups[*c.group];
        size_t main = ks[0];
        float best = -1.0f;
        for (size_t k : ks) {
          const Kept& kp = kept[k];
          const float v = (kp.hi[0] - kp.lo[0] + 1.0f) * (kp.hi[1] - kp.lo[1] + 1.0f) * (kp.hi[2] - kp.lo[2] + 1.0f);
          if (v > best) {
            best = v;
            main = k;
          }
          taken[k] = true;
          sSweepHide.insert(kp.name);
        }
        done.insert(*c.group);
        sSweepBones.push_back({c.bone, kept[main].name, kept[main].see});
        nBone++;
        RLOG("keepsweep %s: room piece %s follows group %s (%zu parts, by %s; %.1f apart, boxes %.0f%% shared)",
             sRoomName.c_str(), m.bones[size_t(c.bone)].name.c_str(), c.group->c_str(), ks.size(),
             kept[main].name.c_str(), c.dist, 100.0f * c.iou);
      }
    }
    if (!sSweepBones.empty()) {
      sSweepBase = sRoomWorld;
      sweepRelink(); // (the links now: hideSetup ran before the GameCube map was in)
    }
  }
  // cover: a kept part the room's own shapes (of about its size or smaller, shown at rest) cover
  if (keepSweep("cover") && sRoomModel) {
    for (size_t k = 0; k < kept.size(); k++) {
      const Kept& kp = kept[k];
      if (taken[k] || !kp.listed) {
        continue;
      }
      const float pl = longest(kp.lo, kp.hi);
      ClaimBox cb;
      for (const RoomShape& rs : shapes) {
        bool hidden = !shownAtRest(rs.bone);
        for (int h : sHideAlways) {
          hidden = hidden || boneUnder(*sRoomModel, rs.bone, h);
        }
        if (!hidden && longest(rs.lo, rs.hi) <= 3.0f * pl) {
          cb.shapes.push_back({rs.lo[0], rs.lo[1], rs.lo[2], rs.hi[0], rs.hi[1], rs.hi[2]});
        }
      }
      if (!cb.shapes.empty() && shapeCover(cb, kp.lo, kp.hi, 0.6) >= 0.6) {
        taken[k] = true;
        sSweepHide.insert(kp.name);
        if (kp.see != 0) {
          sSweepSee[kp.name] = kp.see; // (its region of the room fades as the GameCube's part did: RoomSwap)
        }
        nCover++;
        RLOG("keepsweep %s: %s left out (the remake room's mesh covers it)", sRoomName.c_str(), kp.name.c_str());
        bridgePart(kp.name, "@room", PORT_RB_POSITION);
      }
    }
  }
  partMatch(kept, taken, room0, tex, nCover); // (remake_3d_partmatch.inc)
  for (size_t k = 0; k < kept.size(); k++) {
    if (!taken[k]) {
      nKept++;
      RLOG("keepsweep kept %s %s: %s%s%s%s", sRoomName.c_str(), kept[k].name.c_str(),
           kept[k].listed ? "no remake record, piece or mesh there" : "inside a claimed record or a house (its rule)",
           kept[k].by != kept[k].name ? " (via " : "", kept[k].by != kept[k].name ? kept[k].by.c_str() : "",
           kept[k].by != kept[k].name ? ")" : "");
      bridgePart(kept[k].name, "@kept", PORT_RB_NOEQUIV);
    }
  }
  RLOG("keepsweep %s: %d parts to records, %d to room pieces, %d covered, %d kept", sRoomName.c_str(), nRec, nBone,
       nCover, nKept);
}

// the sweep's room pieces where their GameCube parts are now (as doorApply moves a door's leaves): each piece's bones
// from their rest (sSweepBase) by the part's motion from its rest, taken into the room model's space; place is the
// room's matrix this frame, place0 without a followed part's sway
void sweepMove(Mtx place, Mtx place0) {
  if (sSweepBones.empty() || !sRoomModel || sSweepBase.size() != sRoomWorld.size() || sDoorState != 2) {
    return;
  }
  const Model& m = *sRoomModel;
  Mtx placeInv;
  if (!PSMTXInverse(place, placeInv)) {
    return;
  }
  for (const SweepBone& sb : sSweepBones) {
    Mtx w, rest, inv, mo, mm;
    float lo[3], hi[3];
    int see = 0;
    const int shown = quietPartRest(sb.part.c_str(), w, rest, lo, hi, &see);
    bool moved = false;
    if (shown >= 0 && PSMTXInverse(rest, inv)) {
      PSMTXConcat(w, inv, mo);
      for (int r = 0; r < 3 && !moved; r++) {
        for (int k = 0; k < 4 && !moved; k++) {
          moved = std::fabs(mo[r][k] - (r == k ? 1.0f : 0.0f)) > 1e-3f;
        }
      }
      if (sb.shift[0] != 0.0f || sb.shift[1] != 0.0f || sb.shift[2] != 0.0f) {
        Mtx s;
        PSMTXTrans(s, sb.shift[0], sb.shift[1], sb.shift[2]);
        PSMTXConcat(mo, s, mo);
        moved = true;
      }
    }
    if (moved) {
      PSMTXConcat(mo, place0, mm);
      PSMTXConcat(placeInv, mm, mm);
    }
    for (size_t b = 0; b < m.bones.size(); b++) {
      if (!boneUnder(m, int(b), sb.bone)) {
        continue;
      }
      if (!moved) {
        sRoomWorld[b] = sSweepBase[b]; // (at rest, or back there)
        continue;
      }
      Mtx bw;
      std::memcpy(bw, sSweepBase[b].data(), sizeof(Mtx));
      PSMTXConcat(mm, bw, bw);
      std::memcpy(sRoomWorld[b].data(), bw, sizeof(Mtx));
    }
  }
}

bool doorPair(Mtx room0) {
  struct Leaf {
    size_t rec;
    int sync;
    std::string name;
    float lo[3], hi[3];
  };
  std::vector<Leaf> leaves;
  const std::string area = sRoomName.substr(0, sRoomName.find('_'));
  const std::string tex = "graphics/textures/common/" + area + ";graphics/textures/gobj;graphics/textures/common/default";
  sDoorTries++;
  for (size_t i = 0; i < sDispos.size(); i++) {
    const Dispos& d = sDispos[i];
    Model* m = modelFor(d.model, tex.c_str(), true);
    if (m == nullptr) {
      if (sDoorTries < 120) {
        return false; // (still loading: pair once every model is in)
      }
      continue;
    }
    if (groupFollowOf(sRoomName, d.record) != nullptr || hingeFollowRecord(sRoomName, d.record) ||
        doorFollowOff()) {
      continue; // (the whole record follows its group, or its leaves their hinges, below: none pair on their own)
    }
    Pose pose;
    std::vector<std::array<float, 12>> world;
    poseEval(*m, nullptr, 0, pose, world);
    const float one[3] = {1.0f, 1.0f, 1.0f};
    const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                          d.rot[2] * 3.14159265f / 180.0f};
    Mtx local, place;
    eulerMtx(one, rad, d.pos, local);
    PSMTXConcat(room0, local, place);
    const size_t nb = m->bones.size();
    auto under = [&](size_t b, size_t top) {
      for (int up = int(b); up >= 0; up = m->bones[size_t(up)].parent) {
        if (size_t(up) == top) {
          return true;
        }
      }
      return false;
    };
    // a house's doors (houseRecord): its bones "Door", "Door<n>" (not the frame) are its leaves.
    // A house with no such bone names its door's swinging bone otherwise (bom_02's inn, HouseBOMWH and
    // Shop: the door and its knob; gor_03's Game and Shop; nok_00; usu_01's Shop). There the topmost bones with "Door" in their name
    // (not a frame, locator, shadow mesh, knob, window or shop-window door) are the leaves, so the whole door with
    // its knob follows (every house model's door bones checked offline, 11-19: these 8 records are all that lack
    // the plain names; muj_01's tents have no door and tik_00's doors are their own 家ドア records). Before, nothing
    // followed their kept GameCube doors and both drew. $TTYD_REMAKE_HOUSEDOORNAMES=0: the plain names alone
    static const bool doorNamesOff = envOff("TTYD_REMAKE_HOUSEDOORNAMES");
    const bool house = !houseClaimOld() && houseRecord(d.record);
    auto plainDoor = [](const std::string& n) {
      if (n.rfind("Door", 0) != 0) {
        return false;
      }
      for (size_t c = 4; c < n.size(); c++) {
        if (n[c] < '0' || n[c] > '9') {
          return false;
        }
      }
      return true;
    };
    auto doorWord = [](const std::string& n) {
      static const char* const kNot[] = {"Frame", "Lct_", "_SM", "#h778dcede3e3a5fe1", "Konb", "Mini", "Window"};
      if (n.find("Door") == std::string::npos) {
        return false;
      }
      for (const char* k : kNot) {
        if (n.find(rtNameOf(k)) != std::string::npos) {
          return false;
        }
      }
      return true;
    };
    bool plainAny = false;
    for (size_t b = 0; house && b < nb; b++) {
      plainAny = plainAny || plainDoor(m->bones[b].name);
    }
    const bool otherNames = house && !plainAny && !doorNamesOff;
    auto leafName = [&](size_t b) {
      const std::string& n = m->bones[b].name;
      if (n.rfind("Sync_", 0) == 0) {
        return true;
      }
      if (!house) {
        return false;
      }
      if (!otherNames) {
        return plainDoor(n);
      }
      const int up = m->bones[b].parent;
      return doorWord(n) && (up < 0 || !doorWord(m->bones[size_t(up)].name)); // (the topmost: its kids come along)
    };
    for (size_t sb = 0; sb < nb; sb++) {
      if (!leafName(sb)) {
        continue;
      }
      bool inner = false; // (a Sync above other Syncs: they are the leaves)
      for (size_t b = 0; b < nb && !inner; b++) {
        inner = b != sb && leafName(b) && under(b, sb);
      }
      if (inner) {
        continue;
      }
      Leaf lf{i, int(sb), m->bones[sb].name, {}, {}};
      bool any = false;
      for (const Shape& s : m->shapes) {
        if (s.skin >= 2 || size_t(s.bone) >= nb || !under(size_t(s.bone), sb)) {
          continue;
        }
        Mtx w, pw;
        std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
        PSMTXConcat(place, w, pw);
        float lo[3], hi[3];
        worldBox(pw, s.lo, s.hi, lo, hi);
        for (int k = 0; k < 3; k++) {
          lf.lo[k] = any ? std::fmin(lf.lo[k], lo[k]) : lo[k];
          lf.hi[k] = any ? std::fmax(lf.hi[k], hi[k]) : hi[k];
        }
        any = true;
      }
      if (any) {
        leaves.push_back(lf);
      }
    }
  }
  struct Cand {
    float dist;
    size_t leaf;
    std::string part;
    bool alike; // boxes alike (a door leaf on its door part: one to one), else the leaf inside the part (a trap's
                // needles in its moving row: many to one)
    int see;    // the part's alpha when see-through (alike only), else 0
    float share = 0.0f; // (alike: how much of the smaller box the other holds; boxShare)
    bool pivot = false; // (a named follow turning about the leaf's own middle: DoorLeaf::shift)
    bool whole = false; // (a named follow of the record's roots ("*"): the part's whole group, every part under it)
  };
  static const bool seeDoors = [] {
    const char* e = envGet("TTYD_REMAKE_SEEDOOR");
    return !(e != nullptr && e[0] == '0');
  }();
  std::vector<Cand> cands;
  int refused = 0; // (alike pairs the box share turned down; the first 40 logged)
  auto longest = [](const float* lo, const float* hi) {
    return std::fmax(hi[0] - lo[0], std::fmax(hi[1] - lo[1], hi[2] - lo[2]));
  };
  for (int i = 0;; i++) {
    const char* name = portRemake3dMapPartName(i);
    if (name == nullptr) {
      break;
    }
    Mtx w, rest;
    float lo[3], hi[3];
    int see = 0;
    if (quietPartRest(name, w, rest, lo, hi, &see) < 0) {
      continue;
    }
    if (see != 0) {
      // a see-through part pairs only as a door ("door" in its name: S_door1_1, door00), one to one
      std::string low = name;
      for (char& ch : low) {
        ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
      }
      if (!seeDoors || low.find("door") == std::string::npos) {
        continue;
      }
    }
    const float pl = longest(lo, hi);
    if (pl > 800.0f || pl < 1.0f) {
      continue;
    }
    for (size_t k = 0; k < leaves.size(); k++) {
      const Leaf& lf = leaves[k];
      const float ll = longest(lf.lo, lf.hi);
      float d2 = 0;
      bool inside = true;
      for (int c = 0; c < 3; c++) {
        const float mid = (lf.lo[c] + lf.hi[c]) * 0.5f;
        const float dc = (lo[c] + hi[c]) * 0.5f - mid;
        d2 += dc * dc;
        inside = inside && mid >= lo[c] - 10.0f && mid <= hi[c] + 10.0f;
      }
      const float dist = std::sqrt(d2);
      const bool alikeBox =
          pl <= 400.0f && ll > 0.0f && dist < 0.5f * std::fmax(pl, ll) && pl < 2.0f * ll && ll < 2.0f * pl;
      const float share = alikeBox ? boxShare(lf.lo, lf.hi, lo, hi) : 0.0f;
      // (middles within a tenth of the size, or 10 units, are the same piece whatever the boxes' shapes: hei_01's
      // bridge deck, five of the bridge record's leaves on pPlane2..6, 4 to 8 units apart, share 0.06-0.08 as thin planes)
      const bool sameSpot = dist <= std::fmax(10.0f, 0.1f * std::fmax(pl, ll));
      // (or the same piece moved along one axis by the record's resting state: las_03's eight needle traps
      // rest with their needles (the first leaf) sunk 35 under the GameCube's raised S_toge_0N, boxes sharing 0 though
      // stacked; r66_houses2b H2_doorshare_las_03. Two axes overlapping 60% of the smaller extent, the third apart by
      // under half the size. $TTYD_REMAKE_DOORAXIS=0 off). The overlap counts against the LARGER extent on each axis:
      // against the smaller one, gor_01's treasure box stage board (x 318..398, y 100..111) "lined up" with the
      // badge shop's thin front post polySurface490 (x 333..351, y 0..150) and hid with the shop's wall: the Ultra
      // Hammer chest stood on nothing. $TTYD_REMAKE_DOORAXIS=small: the smaller extent (the old way)
      static const bool axisOk = !(envGet("TTYD_REMAKE_DOORAXIS") != nullptr &&
                                   envGet("TTYD_REMAKE_DOORAXIS")[0] == '0');
      static const bool axisSmall = envGet("TTYD_REMAKE_DOORAXIS") != nullptr &&
                                    std::strcmp(envGet("TTYD_REMAKE_DOORAXIS"), "small") == 0;
      bool sameLine = false;
      if (axisOk && alikeBox && share < 0.3f && !sameSpot) {
        int over = 0, apart = -1;
        for (int c = 0; c < 3; c++) {
          const float la = lf.hi[c] - lf.lo[c], pa = hi[c] - lo[c];
          const float ext = std::fmax(axisSmall ? std::fmin(la, pa) : std::fmax(la, pa), 1.0f);
          const float ov = std::fmin(lf.hi[c], hi[c]) - std::fmax(lf.lo[c], lo[c]);
          if (ov >= 0.6f * ext) {
            over++;
          } else {
            apart = c;
          }
        }
        sameLine = over == 2 && apart >= 0 &&
                   std::fabs((lf.lo[apart] + lf.hi[apart]) - (lo[apart] + hi[apart])) * 0.5f <
                       0.5f * std::fmax(pl, ll);
      }
      if (alikeBox && !doorShareLoose() && share < 0.3f && !sameSpot && !sameLine) {
        // (not "inside it" either: the leaf is the part's size, so it would follow the whole far part)
        if (refused++ < 40) {
          RLOG("door follow %s: %s leaf %s not alike %s (boxes share %.2f, middles %.0f apart)", sRoomName.c_str(),
               RK(sDispos[lf.rec].record), RK(lf.name), name, share, dist);
        }
        continue;
      }
      if (alikeBox) {
        if (sameLine) {
          RLOG("door follow %s: %s leaf %s lined up with %s (boxes share %.2f, middles %.0f apart)", sRoomName.c_str(),
               RK(sDispos[lf.rec].record), RK(lf.name), name, share, dist);
        }
        cands.push_back({dist, k, name, true, see, share});
      } else if (see == 0 && inside && ll > 0.0f && ll <= pl * 1.5f &&
                 (insideOk(sDispos[lf.rec]) || treeOnCanopy(sDispos[lf.rec], name))) {
        cands.push_back({1.0e6f + pl, k, name, false, 0}); // (the smallest part holding it first)
      }
    }
  }
  // named follows: a placed record's bone (no Sync_ above it) that follows a GameCube part or group the scripts move
  // ({room, record, bone, part}): tik_11's walls, the wall part under each group (ie_l/ie_o/ie_r) Chet Rippo's
  // scripts swing open (F3)
  struct NamedFollow {
    const char* room;
    const char* record;
    const char* bone;
    const char* part;
    bool pivot = false; // turns about its own middle (the part's motion moved by the two middles' gap: the remake
                        // placed it apart from the GameCube's; a turn about the GameCube's axle would swing it round)
  };
  static const NamedFollow kNamedFollows[] = {
      {"tik_11", "#h08722be161136a58", "#h1b6d1ddbc3394916", "S_i01_honC_kabe_l"},
      {"tik_11", "#h08722be161136a58", "#h1b6d28dbc3395bc7", "S_i01_honC_kabe_s"},
      {"tik_11", "#h08722be161136a58", "#h1b6d17dbc3393ee4", "S_i01_honC_kabe_r"},
      // nok_01: the three houses' doors the scripts swing (S_*_open/close anims); the remake's door leaves stand 20
      // to 22 units from the GameCube's (boxes share 0.00-0.18), so the box rule refused them and both drew
      {"nok_01", "#h5bfcac42388c46a2", "Door", "S_son_doa1"},
      {"nok_01", "#h5bfcab42388c44ef", "Door", "S_taro_doa"},
      {"nok_01", "#h5bfcaa42388c433c", "Door", "S_ie_doa"},
      // nok_00: the inn's door (HouseParam yado_data's door S_yad_doa01, swung by S_yado_doa_open/close; nok_00.c
      // 646-654). The inn's door bone is named for the inn, not a Door<n> leaf, so nothing followed the kept door and
      // both drew (the remake's shut). Guess, unverified in a run: that bone's hinge on the GameCube's (no pivot,
      // as the nok_01 doors); S_yad_doa02 under it leaves with it (the door kids rule)
      {"nok_00", "#h940269ae3a1260f2", "#h253c271f9b318f49", "S_yad_doa01"},
      // mri_17: the searchable bushes (KusaAccess shakes them); the remake's two bushes stand 13-30 units over
      {"mri_17", "#h0902f1e928faf21c", "#ha8a387c39520cbca", "S_f1_ueki02"},
      {"mri_17", "#h0902f4e928faf735", "#ha8a387c39520cbca", "S_f1_ueki03"},
      // dou_03: the floodgate winch the scripts turn: the lever (S_reba) is the crank, the big gear its second gear (the
      // small gear S_zenmai1 already pairs with a leaf by box)
      {"dou_03", "#he21d720d1a99ace4", "#ha8a385c39520c864", "S_reba"},
      {"dou_03", "#he21d720d1a99ace4", "#ha8a386c39520ca17", "S_zenmai2"},
      // eki_02 (mapping #4, 2026-11-17): the paddle wheels anm_sikake_1 turns (sikake_1_: zanmai_1, zenmai_2,
      // zanmai_3, zenmai_4 x -440..-200, hub y 101..169) are the first gear record's four leaves (x -425..-178, 20 units east);
      // each Sync holds its paddles (y 56..214), 2.4x the hub, so the box rule refused them and the GameCube's
      // wheels drew. Turning about the GameCube's axle is right here (the axle runs along x), pivot all the same
      {"eki_02", "#hfebe58437b390020", "#ha8a387c39520cbca", "zanmai_1", true},
      {"eki_02", "#hfebe58437b390020", "#ha8a386c39520ca17", "zenmai_2", true},
      {"eki_02", "#hfebe58437b390020", "#ha8a385c39520c864", "zanmai_3", true},
      {"eki_02", "#hfebe58437b390020", "#ha8a384c39520c6b1", "zenmai_4", true},
      // eki_02's small gear train (rennzenn: gia6..gia10 x -19..126): the gear record's third to fifth gears pair
      // gia6..8 by box; its first two (x -57..-12) stand west of the train where the GameCube has gia9/gia10 east of
      // it. Every other gear turns the other way: the first like the third (gia6, gia8, gia10), the second like the
      // fourth (gia7, gia9)
      {"eki_02", "#hfebe5a437b390386", "#ha8a387c39520cbca", "gia10", true},
      {"eki_02", "#hfebe5a437b390386", "#ha8a386c39520ca17", "gia9", true},
      // eki_02's exit door (S/door, x -527..-477; evt_mapobj_rotate about y, eki_02.c 23-37): the remake's
      // the station door (no model before disposModel's fourth drop) stands at x -493..-436
      {"eki_02", "#ha40d5d8b3dfdf533", "#ha8a387c39520cbca", "door", true},
      // eki_02's turning disc (sikake_3/siake_3_: polySurface172_q00110 x 26..105 y 156..170) is a gear record's Gear
      // (x 32..109 y 155..169); its first leaf also holds the tall Shaft (y 131..513), so the box rule refused it. Likewise
      // a cylinder record's second leaf (Cylinder2/3 x 295..391 y 196..217 + Shaft) on sikake_5's polySurface150_q00121
      // (x 286..403 y 200..220; its sibling 151 pairs the first by box)
      {"eki_02", "#hfebe5d437b39089f", "#ha8a387c39520cbca", "polySurface172_q00110", true},
      {"eki_02", "#hf3978d3ecbcdc1ff", "#ha8a386c39520ca17", "polySurface150_q00121", true},
      // eki_00's lift (eki_00.c evt_elv_down/up): the ride animations anm_ere_1/anm_ere_2 move the cage group ERE_
      // (25 parts, x 135..320 y -10..320) and the shaft SOTO past it; the box rule paired the remake's
      // the elevator record only by its gate (a leaf on d_1), so its cage stood still while the GameCube's rode inside it.
      // "*": the record's root bones follow ERE_ (a group: its parts hide); the gate keeps its own leaf on d_1
      {"eki_00", "#h49128603bbdf509a", "*", "ERE_"},
      // the other rides (the lift rows' sweep, 11-23: "lift ..." log lines): records the box rule paired only by a
      // door or one plank, or not at all, so the car or step stood still while the GameCube's moved. aji_01's cabins
      // ere1_m/ere2_m (evt_mapobj_trans per floor; the box rule took only the elevator's doors and one panel); pik_04's
      // box hako that rises 1325 with Mario (the elevator took ere_nakami and a far panel); dou_11's floating barrels
      // S_taru_n01..n04 (bobbing, shown by the island switches: C_1/C_2 followed by one leaf, C_3/C_4 not at all,
      // drawn where placed beside them); tik_02's sliding islands ugo_yuka_1/2 (ukishima_move; C1/C2 claimed and
      // drawn where placed beside the GameCube's)
      {"aji_01", "#h20a0a3eec0ae37c5", "*", "ere1_m"},
      {"aji_01", "#h20a0a0eec0ae32ac", "*", "ere2_m"},
      {"pik_04", "#h49128503bbdf4ee7", "*", "hako"},
      {"dou_11", "#hdc26a970022e0891", "*", "S_taru_n01"},
      {"dou_11", "#hdc26a670022e0378", "*", "S_taru_n02"},
      {"dou_11", "#hdc26a770022e052b", "*", "S_taru_n03"},
      {"dou_11", "#hdc26ac70022e0daa", "*", "S_taru_n04"},
      {"tik_02", "#h175c4bd4f4de5d8d", "*", "ugo_yuka_1"},
      {"tik_02", "#h175c48d4f4de5874", "*", "ugo_yuka_2"},
  };
  static const bool pivotOff = envOff("TTYD_REMAKE_FOLLOWPIVOT");
  for (const NamedFollow& nf : kNamedFollows) {
    if (sRoomName != nf.room) {
      continue;
    }
    for (size_t i = 0; i < sDispos.size(); i++) {
      if (!rtNameEq(nf.record, sDispos[i].record.c_str())) {
        continue;
      }
      Model* m = modelFor(sDispos[i].model, tex.c_str(), true);
      for (size_t b = 0; m != nullptr && b < m->bones.size(); b++) {
        if (std::strcmp(nf.bone, "*") == 0 ? m->bones[b].parent < 0 : rtNameEq(nf.bone, m->bones[b].name.c_str())) {
          Leaf nl{i, int(b), m->bones[b].name, {}, {}};
          for (const Leaf& o : leaves) { // (the box rule's own leaf for this bone: its box, for the pivot)
            if (o.rec == i && o.sync == int(b)) {
              nl = o;
            }
          }
          leaves.push_back(nl);
          Cand c{-1.0f, leaves.size() - 1, nf.part, true, 0}; // (first: named, not guessed)
          c.pivot = nf.pivot && !pivotOff;
          c.whole = std::strcmp(nf.bone, "*") == 0;
          cands.push_back(c);
        }
      }
    }
  }
  // door links (the link table, sLinkDoors): the remake door each of the room's entrances names (+0x38, its data_Mobj
  // record) follows exactly the GameCube parts that entrance's own close and open animations move (its BeroEntry's
  // enter/exit anime: a map animation's joints, or the map objects its door scripts name; portRemake3dBeroDoorParts),
  // not the box guess: each leaf on the nearest such part, one to one nearest first, a leaf left over on its nearest
  // part as well, and a part left over hidden with the rest (the remake's door stands for the whole GameCube door).
  // Waits (returns false) while the room's entrance table isn't in. $TTYD_REMAKE_DOORLINKS=0: the box guess alone
  static const bool linksOff = envOff("TTYD_REMAKE_DOORLINKS");
  std::vector<std::string> linkParts; // (every part a link names: hidden after the pairing when no leaf took it)
  for (size_t li = 0; !linksOff && li < sLinkDoors.size(); li++) {
    const std::string& bero = sLinkDoors[li].first;
    const std::string& record = sLinkDoors[li].second;
    std::vector<size_t> mine; // the record's leaves
    for (size_t k = 0; k < leaves.size(); k++) {
      if (sDispos[leaves[k].rec].record == record) {
        mine.push_back(k);
      }
    }
    if (mine.empty()) {
      continue; // (not placed here, claimed, or no leaves: nothing follows)
    }
    const char* got[32];
    const int n = portRemake3dBeroDoorParts(bero.c_str(), got, 32);
    if (n == -1) {
      if (sDoorTries < 120) {
        return false; // (the room's entrance table isn't in yet)
      }
      break;
    }
    struct LinkPart {
      std::string name;
      float lo[3], hi[3];
      int see;
    };
    std::vector<LinkPart> parts;
    std::string names;
    for (int g = 0; g < n; g++) {
      auto add = [&](const char* nm) {
        LinkPart p{nm, {}, {}, 0};
        Mtx w, rest;
        if (quietPartRest(nm, w, rest, p.lo, p.hi, &p.see) < 0 || (p.see != 0 && !seeDoors)) {
          return;
        }
        for (const LinkPart& o : parts) {
          if (o.name == p.name) {
            return;
          }
        }
        parts.push_back(p);
        names += (names.empty() ? "" : " ") + p.name;
      };
      Mtx w, rest;
      float lo[3], hi[3];
      int see = 0;
      if (quietPartRest(got[g], w, rest, lo, hi, &see) >= 0) {
        add(got[g]);
        continue;
      }
      for (int k = 0;; k++) { // (a group the door's animation moves: its drawing parts)
        const char* part = nullptr;
        if (portRemake3dMapGroupRest(got[g], k, &part, w, rest) < 0 || part == nullptr) {
          break;
        }
        add(part);
      }
    }
    RLOG("door link %s: %s -> %s, GameCube door parts: %s (%d named)", sRoomName.c_str(), bero.c_str(),
         record.c_str(), names.empty() ? "none" : names.c_str(), n);
    if (parts.empty()) {
      continue; // (no such door entrance here, or its parts aren't kept: the box guess stays)
    }
    for (size_t k : mine) {
      const Leaf& lf = leaves[k];
      float best = -1.0f;
      size_t bp = 0;
      for (size_t p = 0; p < parts.size(); p++) {
        float d2 = 0;
        for (int c = 0; c < 3; c++) {
          const float dc = 0.5f * (lf.lo[c] + lf.hi[c]) - 0.5f * (parts[p].lo[c] + parts[p].hi[c]);
          d2 += dc * dc;
        }
        const float d = std::sqrt(d2);
        // (named follows at -1 first; then every link pair nearest first in -1..-0.5, the fallbacks in -0.5..0,
        // the box guess from 0)
        cands.push_back({-1.0f + 0.5f * d / (d + 1000.0f), k, parts[p].name, true, parts[p].see});
        if (best < 0.0f || d < best) {
          best = d;
          bp = p;
        }
      }
      cands.push_back({-0.5f + 0.5f * best / (best + 1000.0f), k, parts[bp].name, false, parts[bp].see});
    }
    for (const LinkPart& p : parts) {
      linkParts.push_back(p.name);
    }
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.dist < b.dist; });
  std::vector<bool> leafUsed(leaves.size(), false);
  std::set<std::string> groupHidden; // (the drawing parts under a named follow's group)
  for (const Cand& c : cands) {
    if (leafUsed[c.leaf] || (c.alike && sDoorHide.count(c.part) != 0)) {
      continue;
    }
    leafUsed[c.leaf] = true;
    const Leaf& lf = leaves[c.leaf];
    for (size_t k = 0; k < leaves.size(); k++) { // (a named leaf's twin from the box rule pairs nothing else)
      if (leaves[k].rec == lf.rec && leaves[k].sync == lf.sync) {
        leafUsed[k] = true;
      }
    }
    {
      // a named follow on a GameCube group with no drawing part of its own (eki_00's lift cage ERE_, the joint its
      // ride animations move): the bone follows the group's motion as a group follow does, and every drawing part
      // under it hides (the remake's piece stands for it)
      Mtx gw, grest, pw, pr;
      float plo[3], phi[3];
      int psee = 0;
      const char* gpart = nullptr;
      if ((c.whole || quietPartRest(c.part.c_str(), pw, pr, plo, phi, &psee) < 0) &&
          portRemake3dMapGroupRest(c.part.c_str(), -1, &gpart, gw, grest) >= 0) {
        sDoorLeaves.push_back({lf.rec, lf.sync, c.part, 0, true});
        int parts = 0, hidden = 0;
        float lo[3] = {}, hi[3] = {};
        for (int k = 0;; k++) {
          portRemake3dMapGroupRest(c.part.c_str(), k, &gpart, gw, grest);
          if (gpart == nullptr) {
            break;
          }
          groupHidden.insert(gpart); // (after the pairing: a part under it may still take a leaf, its doors)
          portRemake3dRestAny = 1;
          if (portRemake3dMapPartRest(gpart, pw, pr, plo, phi, &psee) >= 0) {
            for (int a = 0; a < 3; a++) {
              lo[a] = parts == 0 ? plo[a] : std::fmin(lo[a], plo[a]);
              hi[a] = parts == 0 ? phi[a] : std::fmax(hi[a], phi[a]);
            }
            parts++;
          }
          portRemake3dRestAny = 0;
          hidden++;
        }
        RLOG("door follow %s: %s leaf %s follows group %s (named; its %d parts hidden, at rest %.0f %.0f %.0f .. %.0f "
             "%.0f %.0f)",
             sRoomName.c_str(), RK(sDispos[lf.rec].record), RK(lf.name), c.part.c_str(), hidden, lo[0], lo[1],
             lo[2], hi[0], hi[1], hi[2]);
        continue;
      }
    }
    sDoorLeaves.push_back({lf.rec, lf.sync, c.part, c.see});
    sDoorHide.insert(c.part);
    // how far the part stands from its rest now (0 with the door shut; the scripts move the part or a group above)
    Mtx w, rest;
    float lo[3], hi[3];
    int see = 0;
    float off = 0;
    if (quietPartRest(c.part.c_str(), w, rest, lo, hi, &see) >= 0) {
      for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 4; k++) {
          off = std::fmax(off, std::fabs(w[r][k] - rest[r][k]));
        }
      }
      const bool boxed = lf.hi[0] > lf.lo[0] || lf.hi[1] > lf.lo[1] || lf.hi[2] > lf.lo[2];
      for (int k = 0; c.pivot && boxed && k < 3; k++) {
        sDoorLeaves.back().shift[k] = 0.5f * (lf.lo[k] + lf.hi[k]) - 0.5f * (lo[k] + hi[k]);
      }
    }
    const float* sh = sDoorLeaves.back().shift;
    RLOG("door follow %s: %s leaf %s follows %s (%s, %.2f off rest now%s%d; boxes share %.2f; pivot moved %.0f %.0f "
         "%.0f)",
         sRoomName.c_str(), RK(sDispos[lf.rec].record), RK(lf.name), c.part.c_str(),
         c.alike ? "alike" : "inside it", off, c.see != 0 ? ", see-through a" : "", c.see, c.share, sh[0], sh[1], sh[2]);
    bridgePart(c.part, "rec:" + sDispos[lf.rec].record, PORT_RB_EXACT); // (a door leaf on its part)
  }
  sDoorHide.insert(groupHidden.begin(), groupHidden.end());
  for (const std::string& p : linkParts) { // (a door link's part no leaf took: the remake's door stands for it)
    if (sDoorHide.insert(p).second) {
      RLOG("door link %s: %s hidden with its door (no leaf left for it)", sRoomName.c_str(), p.c_str());
    }
  }
  // group follows (kGroupFollows): the record's root bones follow the group; every drawing part under it hides
  std::map<std::string, size_t> groupPartOf; // each followed group's parts -> the record that stands for the group
  for (size_t i = 0; i < sDispos.size(); i++) {
    const char* group = groupFollowOf(sRoomName, sDispos[i].record);
    Model* m = group != nullptr ? modelFor(sDispos[i].model, tex.c_str(), true) : nullptr;
    if (m == nullptr) {
      continue;
    }
    Mtx w, rest;
    const char* part = nullptr;
    const int shown = portRemake3dMapGroupRest(group, -1, &part, w, rest);
    if (shown < 0) {
      RLOG("door follow %s: %s group %s missing (the record draws where it is placed)", sRoomName.c_str(),
           RK(sDispos[i].record), group);
      continue;
    }
    for (size_t b = 0; b < m->bones.size(); b++) {
      if (m->bones[b].parent < 0) {
        sDoorLeaves.push_back({i, int(b), group, 0, true});
      }
    }
    int parts = 0;
    float lo[3] = {}, hi[3] = {};
    for (int k = 0;; k++) {
      portRemake3dMapGroupRest(group, k, &part, w, rest);
      if (part == nullptr) {
        break;
      }
      sDoorHide.insert(part);
      groupPartOf.emplace(part, i);
      Mtx pw, pr;
      float plo[3], phi[3];
      int see = 0;
      if (quietPartRest(part, pw, pr, plo, phi, &see) >= 0) {
        for (int c = 0; c < 3; c++) {
          lo[c] = parts == 0 ? plo[c] : std::fmin(lo[c], plo[c]);
          hi[c] = parts == 0 ? phi[c] : std::fmax(hi[c], phi[c]);
        }
        parts++;
      }
    }
    // the record's box at rest beside its group's, to confirm the pair in a run's log
    const Dispos& d = sDispos[i];
    const float one[3] = {1.0f, 1.0f, 1.0f};
    const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                          d.rot[2] * 3.14159265f / 180.0f};
    Mtx local, place;
    eulerMtx(one, rad, d.pos, local);
    PSMTXConcat(room0, local, place);
    float rlo[3], rhi[3];
    worldBox(place, m->bbMin, m->bbMax, rlo, rhi);
    RLOG("door follow %s: %s group %s (%s now; record %.0f %.0f %.0f .. %.0f %.0f %.0f, group's %d parts %.0f %.0f "
         "%.0f .. %.0f %.0f %.0f)",
         sRoomName.c_str(), RK(d.record), group, shown ? "shown" : "hidden", rlo[0], rlo[1], rlo[2], rhi[0],
         rhi[1], rhi[2], parts, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
  }
  // reveal follows (kRevealAnims): a placed record alike a joint one of the room's once-played map animations moves
  // follows that joint, as a group follow; nearest pairs first, one record per joint and one joint per record
  static const bool revealOff = envOff("TTYD_REMAKE_REVEALFOLLOW");
  struct RevealCand {
    float dist;
    size_t rec;
    int sync; // a leaf (a Sync bone) of the record that follows alone, or -1: the whole record (its root bones)
    std::string joint;
    float share;
  };
  std::vector<RevealCand> reveal;
  for (const RevealAnim& ra : kRevealAnims) {
    if (revealOff || sRoomName != ra.room) {
      continue;
    }
    const char* joints[64];
    const int nj = portRemake3dMapAnimJoints(ra.anim, joints, 64);
    for (int g = 0; g < nj; g++) {
      // the joint's drawing parts' box at rest, kept or not
      float lo[3] = {}, hi[3] = {};
      int parts = 0;
      for (int k = 0;; k++) {
        const char* part = nullptr;
        Mtx w, rest;
        portRemake3dMapGroupRest(joints[g], k, &part, w, rest);
        if (part == nullptr) {
          break;
        }
        Mtx pw, pr;
        float plo[3], phi[3];
        int see = 0;
        portRemake3dRestAny = 1;
        const int r = portRemake3dMapPartRest(part, pw, pr, plo, phi, &see);
        portRemake3dRestAny = 0;
        if (r < 0) {
          continue;
        }
        for (int c = 0; c < 3; c++) {
          lo[c] = parts == 0 ? plo[c] : std::fmin(lo[c], plo[c]);
          hi[c] = parts == 0 ? phi[c] : std::fmax(hi[c], phi[c]);
        }
        parts++;
      }
      const float pl = std::fmax(hi[0] - lo[0], std::fmax(hi[1] - lo[1], hi[2] - lo[2]));
      // (every joint looked at, paired or not: a pair the box rule misses is named from this line)
      RLOG("reveal joint %s: %s moves %s (%d parts %.0f %.0f %.0f .. %.0f %.0f %.0f)", sRoomName.c_str(), ra.anim,
           joints[g], parts, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
      if (parts == 0 || pl < 1.0f || pl > 400.0f) {
        continue;
      }
      // (a candidate's box against the joint's: alike, then its pair)
      auto consider = [&](size_t i, int sync, const float* rlo, const float* rhi) {
        const float ll = std::fmax(rhi[0] - rlo[0], std::fmax(rhi[1] - rlo[1], rhi[2] - rlo[2]));
        float d2 = 0.0f;
        for (int c = 0; c < 3; c++) {
          const float dc = (lo[c] + hi[c] - rlo[c] - rhi[c]) * 0.5f;
          d2 += dc * dc;
        }
        const float dist = std::sqrt(d2);
        if (ll <= 0.0f || dist >= 0.35f * std::fmax(pl, ll) || pl >= 2.0f * ll || ll >= 2.0f * pl) {
          return;
        }
        const float share = boxShare(rlo, rhi, lo, hi);
        if (share >= 0.25f) {
          reveal.push_back({dist, i, sync, joints[g], share});
        }
      };
      auto freeRec = [&](size_t i) {
        const Dispos& d = sDispos[i];
        if (groupFollowOf(sRoomName, d.record) != nullptr || hingeFollowRecord(sRoomName, d.record)) {
          return false;
        }
        for (const DoorLeaf& l : sDoorLeaves) {
          if (l.rec == i) {
            return false; // (a record something else already moves)
          }
        }
        return true;
      };
      // whole records (a bush half, a statue on its stand)
      for (size_t i = 0; i < sDispos.size(); i++) {
        const Dispos& d = sDispos[i];
        Model* m = modelFor(d.model, tex.c_str(), true);
        if (m == nullptr || !freeRec(i)) {
          continue;
        }
        const float one[3] = {1.0f, 1.0f, 1.0f};
        const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                              d.rot[2] * 3.14159265f / 180.0f};
        Mtx local, place;
        eulerMtx(one, rad, d.pos, local);
        PSMTXConcat(room0, local, place);
        float rlo[3], rhi[3];
        worldBox(place, m->bbMin, m->bbMax, rlo, rhi);
        consider(i, -1, rlo, rhi);
      }
      // a record's leaves (a gate's grid in its frame: hei_03's gate leaf on anm_mon's joint)
      for (const Leaf& lf : leaves) {
        if (freeRec(lf.rec)) {
          consider(lf.rec, lf.sync, lf.lo, lf.hi);
        }
      }
    }
  }
  // a leaf that pairs where its whole record pairs too moves the record (hei_01's BushA4L: its first leaf nearer than
  // the record, whose other leaf then stood still)
  for (RevealCand& c : reveal) {
    for (const RevealCand& o : reveal) {
      if (c.sync >= 0 && o.sync < 0 && o.rec == c.rec && o.joint == c.joint) {
        c.sync = -1;
      }
    }
  }
  std::sort(reveal.begin(), reveal.end(), [](const RevealCand& a, const RevealCand& b) { return a.dist < b.dist; });
  std::set<std::pair<size_t, int>> revealTaken; // (record, leaf): -1 the whole record
  std::set<std::string> revealJoints;
  for (const RevealCand& c : reveal) {
    // one joint per candidate; a record whole or leaf by leaf, never both
    if (revealJoints.count(c.joint) != 0 || revealTaken.count({c.rec, c.sync}) != 0 ||
        revealTaken.count({c.rec, -1}) != 0 ||
        (c.sync < 0 && std::any_of(revealTaken.begin(), revealTaken.end(),
                                   [&](const std::pair<size_t, int>& t) { return t.first == c.rec; }))) {
      continue;
    }
    revealTaken.insert({c.rec, c.sync});
    revealJoints.insert(c.joint);
    Model* m = modelFor(sDispos[c.rec].model, tex.c_str(), true);
    if (c.sync >= 0) {
      sDoorLeaves.push_back({c.rec, c.sync, c.joint, 0, true});
    }
    for (size_t b = 0; c.sync < 0 && b < m->bones.size(); b++) {
      if (m->bones[b].parent < 0) {
        sDoorLeaves.push_back({c.rec, int(b), c.joint, 0, true});
      }
    }
    for (int k = 0;; k++) {
      const char* part = nullptr;
      Mtx w, rest;
      portRemake3dMapGroupRest(c.joint.c_str(), k, &part, w, rest);
      if (part == nullptr) {
        break;
      }
      sDoorHide.insert(part);
    }
    RLOG("door follow %s: %s%s%s reveal %s (middles %.0f apart, boxes share %.2f)", sRoomName.c_str(),
         RK(sDispos[c.rec].record), c.sync >= 0 ? " leaf " : "",
         c.sync >= 0 ? RK(m->bones[size_t(c.sync)].name) : "", c.joint.c_str(), c.dist, c.share);
  }
  // hinge follows (kHingeFollows): each leaf turns about its own hinge by its GameCube leaf's lift; the GameCube
  // leaf's drawing parts hide
  for (const HingeFollow& h : kHingeFollows) {
    if (sRoomName != h.room || !hingeFollowRecord(sRoomName, h.record)) {
      continue;
    }
    for (size_t i = 0; i < sDispos.size(); i++) {
      const Dispos& d = sDispos[i];
      Model* m = rtNameEq(h.record, d.record.c_str()) ? modelFor(d.model, tex.c_str(), true) : nullptr;
      int sb = -1;
      for (size_t b = 0; m != nullptr && b < m->bones.size(); b++) {
        sb = rtNameEq(h.bone, m->bones[b].name.c_str()) ? int(b) : sb;
      }
      if (sb < 0) {
        continue;
      }
      Mtx gw, grest;
      const char* part = nullptr;
      if (portRemake3dMapGroupRest(h.group, -1, &part, gw, grest) < 0) {
        RLOG("hinge follow %s: %s group %s missing (the record draws where placed)", sRoomName.c_str(),
             d.record.c_str(), h.group);
        continue;
      }
      // the leaf's box (GameCube world) at rest: its hinge is the outer end's lowest point
      Pose pose;
      std::vector<std::array<float, 12>> world;
      poseEval(*m, nullptr, 0, pose, world);
      const float one[3] = {1.0f, 1.0f, 1.0f};
      const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                            d.rot[2] * 3.14159265f / 180.0f};
      Mtx local, place;
      eulerMtx(one, rad, d.pos, local);
      PSMTXConcat(room0, local, place);
      float lo[3] = {}, hi[3] = {};
      bool any = false;
      for (const Shape& sh : m->shapes) {
        bool in = false;
        for (int up = sh.bone; up >= 0 && !in; up = m->bones[size_t(up)].parent) {
          in = up == sb;
        }
        if (sh.skin >= 2 || size_t(sh.bone) >= m->bones.size() || !in) {
          continue;
        }
        Mtx w, pw;
        std::memcpy(w, world[size_t(sh.bone)].data(), sizeof(Mtx));
        PSMTXConcat(place, w, pw);
        float a[3], b[3];
        worldBox(pw, sh.lo, sh.hi, a, b);
        for (int k = 0; k < 3; k++) {
          lo[k] = any ? std::fmin(lo[k], a[k]) : a[k];
          hi[k] = any ? std::fmax(hi[k], b[k]) : b[k];
        }
        any = true;
      }
      if (!any) {
        continue;
      }
      DoorLeaf l{i, sb, h.group, 0, true};
      l.hinge = true;
      l.side = h.side;
      l.hingeAt[0] = h.side > 0.0f ? lo[0] : hi[0];
      l.hingeAt[1] = lo[1];
      l.hingeAt[2] = 0.5f * (lo[2] + hi[2]);
      l.restTurn = std::atan2(grest[1][0], grest[0][0]);
      Mtx dw, drest;
      float dlo[3], dhi[3];
      int see = 0;
      if (quietPartRest(h.deck, dw, drest, dlo, dhi, &see) >= 0) {
        l.restLift = std::atan2(dhi[1] - dlo[1], std::fmax(dhi[0] - dlo[0], 1.0f));
      }
      if (const char* e = envGet("TTYD_REMAKE_HINGELIFT"); e != nullptr && e[0] != '\0') {
        l.restLift = float(std::atof(e)) * 3.14159265f / 180.0f;
      }
      sDoorLeaves.push_back(l);
      int parts = 0;
      for (int k = 0;; k++) {
        portRemake3dMapGroupRest(h.group, k, &part, gw, grest);
        if (part == nullptr) {
          break;
        }
        sDoorHide.insert(part);
        parts++;
      }
      RLOG("hinge follow %s: %s %s turns about %.0f %.0f %.0f (box %.0f %.0f %.0f .. %.0f %.0f %.0f) by %s's lift "
           "(%.1f degrees at rest), %d GameCube parts left out",
           sRoomName.c_str(), d.record.c_str(), h.bone, l.hingeAt[0], l.hingeAt[1], l.hingeAt[2], lo[0], lo[1], lo[2],
           hi[0], hi[1], hi[2], h.group, l.restLift * 180.0f / 3.14159265f, parts);
    }
  }
  sweepPair(room0, tex.c_str());
  // a record its room script hides at init (stateHidden) whose leaves follow only parts of a group another record
  // already stands for (kGroupFollows) is that record's twin, not led by the GameCube: gor_04's train back record (the
  // train facing the other way, at the same place as the engine) paired 83 leaves with the "train" group's parts,
  // which made it gcLed, so both trains drew on top of each other: an iPhone report (the station's
  // train flickering as the camera moved, a red car beside the cream one, black slabs over the windows and the
  // engine's black body across the sky; flicker_gor_04_*). Its leaves are dropped and it stays hidden, and so do the
  // records hung on it (+0x90: its door, whose twin on the engine follows the group).
  // $TTYD_REMAKE_GROUPTWIN=0: as before
  static const bool groupTwinOff = envOff("TTYD_REMAKE_GROUPTWIN");
  if (!groupTwinOff && !groupPartOf.empty()) {
    std::vector<int> led(sDispos.size(), 0); // 1: every leaf on a followed group's part (of another record); 2: other
    for (const DoorLeaf& l : sDoorLeaves) {
      if (l.rec >= sDispos.size() || l.group || l.hinge) {
        continue;
      }
      const auto g = groupPartOf.find(l.part);
      const bool twin = g != groupPartOf.end() && g->second != l.rec;
      led[l.rec] = !twin ? 2 : led[l.rec] == 0 ? 1 : led[l.rec];
    }
    std::set<std::string> twins;
    for (size_t i = 0; i < sDispos.size(); i++) {
      if (led[i] == 1 && sDispos[i].stateHidden && groupFollowOf(sRoomName, sDispos[i].record) == nullptr) {
        twins.insert(sDispos[i].record);
      }
    }
    for (bool more = !twins.empty(); more;) { // (and what hangs on them, and on those)
      more = false;
      for (Dispos& d : sDispos) {
        if (!d.attach.empty() && twins.count(d.attach) != 0 && twins.insert(d.record).second) {
          more = true;
        }
      }
    }
    if (!twins.empty()) {
      size_t dropped = 0;
      for (size_t k = 0; k < sDoorLeaves.size();) {
        const DoorLeaf& l = sDoorLeaves[k];
        if (l.rec < sDispos.size() && !l.group && twins.count(sDispos[l.rec].record) != 0) {
          sDoorLeaves.erase(sDoorLeaves.begin() + std::ptrdiff_t(k));
          dropped++;
        } else {
          k++;
        }
      }
      for (Dispos& d : sDispos) {
        if (twins.count(d.record) != 0) {
          d.stateHidden = true;
          RLOG("door follow %s: %s is the hidden twin of a group follow (its leaves on the group's parts dropped): "
               "not drawn",
               sRoomName.c_str(), RK(d.record));
        }
      }
      RLOG("door follow %s: %zu twin leaves dropped", sRoomName.c_str(), dropped);
    }
  }
  for (const DoorLeaf& l : sDoorLeaves) {
    if (l.rec < sDispos.size()) {
      sDispos[l.rec].followed = true; // (a scripted record draws once it follows: disposDraw)
      sDispos[l.rec].gcLed = true;
    }
  }
  int stays = 0;
  for (size_t k = 0; k < leaves.size(); k++) {
    if (!leafUsed[k] && stays++ < 40) {
      RLOG("door follow %s: %s leaf %s stays (no kept part like it)", sRoomName.c_str(),
           RK(sDispos[leaves[k].rec].record), RK(leaves[k].name));
    }
  }
  // lifts (a placed elevator, step or gondola the GameCube's scripts ride): what each follows, or that it stands
  // still, for the lift rows' logs
  for (size_t i = 0; i < sDispos.size(); i++) {
    const std::string& mn = sDispos[i].model;
    if (mn.find("Elevator") == std::string::npos && mn.find("Mobj_Step") == std::string::npos &&
        mn.find(rtNameOf("#h6f54bb8b083f6669")) == std::string::npos) {
      continue;
    }
    std::string with;
    for (const DoorLeaf& l : sDoorLeaves) {
      if (l.rec == i && with.find(" " + l.part + ",") == std::string::npos) {
        with += " " + l.part + ",";
      }
    }
    float rlo[3] = {}, rhi[3] = {};
    if (Model* m = modelFor(mn, tex.c_str(), true); m != nullptr) {
      const Dispos& d = sDispos[i];
      const float one[3] = {1.0f, 1.0f, 1.0f};
      const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                            d.rot[2] * 3.14159265f / 180.0f};
      Mtx local, place;
      eulerMtx(one, rad, d.pos, local);
      PSMTXConcat(room0, local, place);
      worldBox(place, m->bbMin, m->bbMax, rlo, rhi);
    }
    RLOG("lift %s: %s (%.0f %.0f %.0f .. %.0f %.0f %.0f) follows%s", sRoomName.c_str(), RK(sDispos[i].record),
         rlo[0], rlo[1], rlo[2], rhi[0], rhi[1], rhi[2], with.empty() ? " nothing (it stands where placed)" : with.c_str());
  }
  return true;
}

// a placed door's leaves where their GameCube parts are now: each leaf's bones moved by the part's motion from its
// rest (world: now x rest^-1), taken into the model's space (room^-1 . motion . room0, here the record's own place
// and its place without a followed part's sway, which the GameCube part carries already); a leaf whose part a
// script hides hides
void doorApply(size_t rec, const Model& m, Pose& pose, std::vector<std::array<float, 12>>& world, Mtx room,
               Mtx room0) {
  const size_t nb = m.bones.size();
  // a leaf under another leaf of the same record takes its own part's motion alone, not both: the GameCube part it
  // follows hangs under the outer one's (tou_01's gondola door g_mon under gondora), so its world already holds the
  // outer motion. $TTYD_REMAKE_LEAFNEST=0: every leaf's motion stacks (as before)
  static const bool nestOff = envOff("TTYD_REMAKE_LEAFNEST");
  std::vector<bool> isSync(nb, false);
  for (const DoorLeaf& l : sDoorLeaves) {
    if (l.rec == rec && size_t(l.sync) < nb && !nestOff) {
      isSync[size_t(l.sync)] = true;
    }
  }
  for (const DoorLeaf& l : sDoorLeaves) {
    if (l.rec != rec || size_t(l.sync) >= nb) {
      continue;
    }
    // the part's motion from its rest, once a frame per part (a trap row carries dozens of needle leaves)
    struct Motion {
      unsigned frame;
      int shown;
      Mtx mo;
    };
    static std::unordered_map<std::string, Motion> motions;
    Motion& mt = motions[l.group ? "group:" + l.part : l.part];
    if (mt.frame != sStatFrame + 1) {
      Mtx w, rest, inv;
      float lo[3], hi[3];
      int see = 0;
      mt.frame = sStatFrame + 1;
      if (l.group) {
        const char* part = nullptr;
        mt.shown = portRemake3dMapGroupRest(l.part.c_str(), -1, &part, w, rest);
      } else {
        mt.shown = quietPartRest(l.part.c_str(), w, rest, lo, hi, &see);
      }
      if (mt.shown >= 0 && !PSMTXInverse(rest, inv)) {
        mt.shown = -1;
      }
      if (mt.shown >= 0) {
        PSMTXConcat(w, inv, mt.mo);
        // (the first time a group-followed joint moves from its rest, for a run's log: the reveal rows check it)
        static std::set<std::string> movedSaid;
        const float off = std::fabs(mt.mo[0][3]) + std::fabs(mt.mo[1][3]) + std::fabs(mt.mo[2][3]) +
                          std::fabs(mt.mo[0][0] - 1.0f) + std::fabs(mt.mo[1][1] - 1.0f) + std::fabs(mt.mo[2][2] - 1.0f);
        if (l.group && off > 0.5f && movedSaid.insert(sRoomName + "/" + l.part).second) {
          RLOG("door follow %s: %s moved (%s follows it)", sRoomName.c_str(), l.part.c_str(),
               RK(sDispos[rec].record));
        }
        // $TTYD_REMAKE_FOLLOWTRACE=1: a followed group's offset from its rest every 30 frames while it is off it
        static const bool trace = envOn("TTYD_REMAKE_FOLLOWTRACE");
        if (trace && l.group && off > 0.5f && sStatFrame % 30 == 0) {
          RLOG("follow trace %s: %s off rest by %.1f %.1f %.1f (frame %u)", sRoomName.c_str(), l.part.c_str(),
               mt.mo[0][3], mt.mo[1][3], mt.mo[2][3], sStatFrame);
        }
      }
    }
    const int shown = mt.shown;
    Mtx mo, roomInv, mm;
    if (shown < 0 || !PSMTXInverse(room, roomInv)) {
      continue;
    }
    PSMTXCopy(mt.mo, mo);
    if (l.hinge) {
      // the GameCube leaf's lift now (its rest lift and its group's turn since, raising +z for a -x hinge), the
      // remake's level leaf turned by it about its own hinge
      Mtx gw, grest;
      const char* gp = nullptr;
      portRemake3dMapGroupRest(l.part.c_str(), -1, &gp, gw, grest);
      const float turn = std::atan2(gw[1][0], gw[0][0]) - l.restTurn;
      const float lift = l.restLift + l.side * turn;
      // less what the record's own resting clip already turns the leaf by (its C1 rests raised, C2 level: the remake's
      // state rows), read off the posed leaf (its bind pose is level; the record is placed unturned)
      const std::array<float, 12>& sw = world[size_t(l.sync)];
      const float clip = std::atan2(sw[4], sw[0]);
      Mtx a, r, b;
      PSMTXTrans(a, l.hingeAt[0], l.hingeAt[1], l.hingeAt[2]);
      PSMTXRotRad(r, 'z', l.side * lift - clip);
      PSMTXTrans(b, -l.hingeAt[0], -l.hingeAt[1], -l.hingeAt[2]);
      PSMTXConcat(r, b, mo);
      PSMTXConcat(a, mo, mo);
    } else if (l.shift[0] != 0.0f || l.shift[1] != 0.0f || l.shift[2] != 0.0f) {
      // (turned about the leaf's own middle: shift . motion . shift^-1)
      Mtx a, b;
      PSMTXTrans(a, l.shift[0], l.shift[1], l.shift[2]);
      PSMTXTrans(b, -l.shift[0], -l.shift[1], -l.shift[2]);
      PSMTXConcat(mo, b, mo);
      PSMTXConcat(a, mo, mo);
    }
    PSMTXConcat(mo, room0, mm);
    PSMTXConcat(roomInv, mm, mm);
    for (size_t b = 0; b < nb; b++) {
      bool in = false, inner = false;
      for (int up = int(b); up >= 0 && !in && !inner; up = m.bones[size_t(up)].parent) {
        in = up == l.sync;
        inner = !in && isSync[size_t(up)];
      }
      if (!in) {
        continue;
      }
      if (shown == 0) {
        pose.vis[b] = false;
        continue;
      }
      // and a leaf whose part the GameCube draws shows, though the record's resting state hides it: hei_01's
      // the bridge record rests in C1, the bridge not yet built (its build clip shows it), so its handrails, deck and
      // stanchions were all hidden while their GameCube parts (hasi_*, pPlane2..6) drew the bridge built (r66_houses2b
      // H2_hei_01: no bridge in any variant). Bones hidden in the model itself stay hidden. $TTYD_REMAKE_LEAFSHOW=0 off
      static const bool leafShow = !(envGet("TTYD_REMAKE_LEAFSHOW") != nullptr &&
                                     envGet("TTYD_REMAKE_LEAFSHOW")[0] == '0');
      if (leafShow && !pose.vis[b] && m.bones[b].visible) {
        pose.vis[b] = true;
        static std::set<std::string> said;
        if (said.insert(sRoomName + "/" + m.file + "/" + m.bones[size_t(l.sync)].name).second) {
          RLOG("door follow %s: %s leaf %s shown (its part %s is drawn; the resting state hid it)", sRoomName.c_str(),
               RK(m.file), RK(m.bones[size_t(l.sync)].name), l.part.c_str());
        }
      }
      Mtx bw;
      std::memcpy(bw, world[b].data(), sizeof(Mtx));
      PSMTXConcat(mm, bw, bw);
      std::memcpy(world[b].data(), bw, sizeof(Mtx));
    }
  }
}

// a placed record follows GameCube parts (sDoorLeaves) and the game hides every one of them now (variantState: the
// event that opens the door); false for a record that follows none (the GameCube's state is then its rest)
bool doorGcHidden(size_t rec) {
  bool any = false;
  for (const DoorLeaf& l : sDoorLeaves) {
    if (l.rec != rec) {
      continue;
    }
    any = true;
    Mtx w, rest;
    float lo[3], hi[3];
    int see = 0;
    const char* part = nullptr;
    const int shown = l.group ? portRemake3dMapGroupRest(l.part.c_str(), -1, &part, w, rest)
                              : quietPartRest(l.part.c_str(), w, rest, lo, hi, &see);
    if (shown != 0) {
      return false;
    }
  }
  return any;
}

// A placed model's other-state bones, hidden at rest where it has no "C1" for restOverlays to rest in: {model's
// file name, bone}; the bone and what hangs from it. gon_10's backdrop (light, dark, fade and side clips)
// holds its night sheet on the same plane as its day sheet: both drew at rest
// and gon_10's sky was near-black where the GameCube's is blue (r3dscore_b3 gon_10 spawn). Its C1 is the Light state.
// $TTYD_REMAKE_RESTHIDE=0: drawn as before
void restHide(const Model& m, const std::string& model, Pose& pose) {
  static const bool off = envGet("TTYD_REMAKE_RESTHIDE") != nullptr && envGet("TTYD_REMAKE_RESTHIDE")[0] == '0';
  struct RestHide {
    const char* model;
    const char* bone;
  };
  static const RestHide kRestHide[] = {
      {"#h1d12805d91be80c8", "#h6f72e69ec7c5f453"},
  };
  if (off) {
    return;
  }
  const size_t slash = model.find_last_of('/');
  const std::string file = slash == std::string::npos ? model : model.substr(slash + 1);
  for (const RestHide& rh : kRestHide) {
    if (!rtNameEq(rh.model, file.c_str())) {
      continue;
    }
    const size_t nb = std::min(m.bones.size(), pose.vis.size());
    for (size_t b = 0; b < nb; b++) {
      for (int up = int(b); up >= 0; up = m.bones[size_t(up)].parent) {
        if (rtNameEq(rh.bone, m.bones[size_t(up)].name.c_str())) {
          pose.vis[b] = false;
          break;
        }
      }
    }
  }
}

// a placed thing's own idle loop (the remake's looping "C1": trees and flowers sway, water's wave bones flow), on
// the game's clock at the remake's 30 frames a second; $TTYD_REMAKE_NOIDLE=1 holds them at frame 0
// ($TTYD_REMAKE_NOIDLE=<name>: only the models whose file holds the name)
const Anim* idleAnim(Model& m, float& frame) {
  static const char* const offFor = [] {
    const char* e = envGet("TTYD_REMAKE_NOIDLE");
    return e != nullptr && e[0] != '\0' && e[0] != '0' && !(e[0] == '1' && e[1] == '\0') ? e : nullptr;
  }();
  static const bool off = envOn("TTYD_REMAKE_NOIDLE") && offFor == nullptr;
  frame = 0;
  const Anim* a = off || (offFor != nullptr && m.file.find(offFor) != std::string::npos) ? nullptr : animNamed(m, "C1");
  if (a == nullptr || !a->loop || a->frames <= 1.0f) {
    return nullptr;
  }
  if (envOn("TTYD_REMAKE_IDLELOG")) {
    static std::set<const Anim*> said;
    if (said.insert(a).second) {
      RLOG("idle %s: C1 %.0f frames, %zu bones, %zu patterns, %zu visibility curves", m.file.c_str(),
           double(a->frames), a->bones.size(), a->pats.size(), a->visCurves.size());
    }
  }
  frame = std::fmod(float(sStatFrame) * 0.5f, a->frames);
  return a;
}

// Scrolling backdrops (Bowser's side-scrolling stages: kpa_02..06's backdrop records). The room scripts name each
// with a scroll call (handle, animSpeed, isFollowX); its C1 (a leaf sliding across the layer's width) is a parallax
// track picked by the camera, not a clock: played as an idle loop the hills and clouds slid on their own every frame
// and wrapped (the kpa_04 / kpa_02 "flicker" gate fails). Here the frame is the camera's x in the remake room's units
// times animSpeed, wrapped into the clip (GUESS: absolute x, the eye's). The records and speeds are read
// from the player's own scripts (port/remake_script.h): the room's area module and its own. isFollowX (0 in every
// call) is not done. $TTYD_REMAKE_SCROLLBG=0: the idle loop (the old way)
const std::map<std::string, float>& scrollBgs(const std::string& room) {
  static std::string forRoom;
  static std::map<std::string, float> got;
  static std::string looked;            // the room whose modules were looked at
  static std::vector<std::string> todo; // its modules that name the call, still to be read
  if (room == forRoom) {
    return got;
  }
  if (room != looked) {
    looked = room;
    forRoom.clear(); // (got is this room's from here)
    got.clear();
    todo.clear();
    if (envOff("TTYD_REMAKE_SCROLLBG") || room.size() < 3 || root().empty()) {
      forRoom = room;
      return got;
    }
    const std::string area = room.substr(0, 3);
    for (const std::string& name : {area, room}) {
      const std::string rel = "script/wld/fld/map/" + area + "/" + name + ".bin";
      // (read into statements only when the module names the call: most rooms don't)
      std::vector<uint8_t> bytes;
      if (!rtex::readFile((fs::path(root()) / (rel + ".zst")).string(), bytes) &&
          !rtex::readFile((fs::path(root()) / rel).string(), bytes)) {
        continue;
      }
      const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
      if (text.find(rtNameOf("#hbd36d342e13ed4a8")) != std::string_view::npos) {
        todo.push_back(rel);
      }
    }
    if (todo.empty()) {
      forRoom = room;
      return got;
    }
  }
  // the script reader is the prep thread's (port/remake_script_prep.h): it was set up there on root()'s folder
  // (portRemakeScriptSetRoot), so this only reads, under the script lock. A setup of its own here reset the reader
  // under the prep thread's LoadAll (the las_09 / hei_00 crashes); the shared reader's folder is put back after.
  // Never waited for on a frame: while the rows are still being read or the reader is busy (a first launch's bridge
  // build reads 780 modules), the backdrops loop as drawn and a later frame reads them
  const int ready = portRemakeScriptWaitMs(0);
  if (ready < 0) {
    RLOG("scroll bg %s: the room scripts are not read: left as drawn", room.c_str());
    forRoom = room;
    return got;
  }
  if (ready == 0 || !portRemakeScriptTryLock()) {
    return got;
  }
  forRoom = room;
  for (const std::string& rel : todo) {
    RtScript* s = rtScriptLoad(rel.c_str());
    RLOG("scroll bg %s: %s names the scroll call (%s)", room.c_str(), rel.c_str(), s != nullptr ? "read" : "unreadable");
    for (int f = 0; s != nullptr && f < rtScriptFuncCount(s); f++) {
      const RtStmt* st = nullptr;
      const int n = rtScriptFuncStmts(s, f, &st);
      for (int k = 0; k < n; k++) {
        const char* act = st[k].action;
        const size_t al = act != nullptr ? std::strlen(act) : 0;
        if (al < 13 || !rtNameEq("#hbd36d342e13ed4a8", act + al - 13) || st[k].nArgs < 1) {
          continue;
        }
        // the handle: args[0] mobj::GetHandle("<record>"), or already the target ("mobj:<record>")
        std::string rec;
        int a = 0;
        const char* tg = st[k].target != nullptr ? st[k].target : "";
        if (std::strncmp(tg, "mobj:", 5) == 0) {
          rec = tg + 5;
        } else {
          const std::string h = st[k].args[0];
          const size_t q0 = h.find('"'), q1 = q0 == std::string::npos ? q0 : h.find('"', q0 + 1);
          if (q1 == std::string::npos) {
            RLOG("scroll bg %s: %s(%s ...) not read", room.c_str(), act, h.c_str());
            continue;
          }
          rec = h.substr(q0 + 1, q1 - q0 - 1);
          a = 1;
        }
        char* end = nullptr;
        const float speed = a < st[k].nArgs ? std::strtof(st[k].args[a], &end) : 0.0f;
        if (a >= st[k].nArgs || end == st[k].args[a]) {
          RLOG("scroll bg %s: %s %s: no speed", room.c_str(), act, rec.c_str());
          continue;
        }
        got[rec] = speed;
        RLOG("scroll bg %s: %s by the camera x %s%s", room.c_str(), rec.c_str(), st[k].args[a],
             st[k].nArgs > a + 1 && std::strcmp(st[k].args[a + 1], "0") != 0 ? " (follow x: not done)" : "");
      }
    }
    rtScriptFree(s);
  }
  rtRemakeSetRoot(nullptr); // (the shared reader's default folder again)
  portRemakeScriptUnlock();
  return got;
}

// The pattern a room's own script gives a placed record outright: chr::ChangeAnime(mobj::GetHandle("<record>"),
// "Ptn<n>", ...) with no condition, in any function of the room's module (not only what runs at load, which the
// states tables cover: hom_11's train-ride backdrop gets its sunset sky, its second pattern, in one of the room's
// events; hom_12 its day sky, the first). Read once per room from the player's own scripts, under the script lock, as scrollBgs
// does; a record given two different patterns outright is left to restOverlays' other rules.
// $TTYD_REMAKE_SCRIPTPTN=0: off
// One pass over a room's own module for what the drawer takes from it outright (scriptPtns, translucentMobjs): the
// module read into statements once per room (80-460 ms), under the script lock. $TTYD_REMAKE_SCRIPTPTN=0: no patterns;
// $TTYD_REMAKE_TRANSLUCENT=0: no see-through arches
// The see-through arches: a room script's see-through call (the record's handle, x0, x1, appear, disappear, 0)
// names them; we play the record's `disappear` clip while the player's x (the remake room's units) is within x0..x1
// and `appear` while it is outside, starting at the clip's end, then on each change from its start. The clips move
// only the materials' opacity (1 -> 0.5): the arch in front of the stairs goes see-through while Mario walks behind
// it. 7 records over 6 rooms (dou_06, dou_07, mri_10, tik_03 x2, tik_19, tik_21), each a forward/base cut-out card the remake
// lights in its forward pass after the light. $TTYD_REMAKE_TRANSLUCENT=0: off (always solid)
struct TranslucentMobj {
  float x0 = 0.0f, x1 = 0.0f;
  std::string appear, disappear;
};
struct RoomScript {
  std::string room;
  std::map<std::string, std::string> ptns;
  std::map<std::string, TranslucentMobj> translucent;
};
const RoomScript& roomScript(const std::string& room) {
  static RoomScript got;
  static std::string looked; // the room whose module was looked for (got.room: the room it was read for)
  if (room == got.room) {
    return got;
  }
  static const RoomScript kNone;
  const bool ptnOff = envOff("TTYD_REMAKE_SCRIPTPTN"), trOff = envOff("TTYD_REMAKE_TRANSLUCENT");
  const std::string rel = "script/wld/fld/map/" + (room.size() >= 3 ? room.substr(0, 3) : room) + "/" + room + ".bin";
  if (room != looked) {
    looked = room;
    bool has = !(ptnOff && trOff) && room.size() >= 3 && !root().empty();
    std::vector<uint8_t> bytes;
    has = has && (rtex::readFile((fs::path(root()) / (rel + ".zst")).string(), bytes) ||
                  rtex::readFile((fs::path(root()) / rel).string(), bytes)); // (else no module of its own)
    if (!has) {
      got = RoomScript{};
      got.room = room;
      return got;
    }
  }
  // never waited for on a frame (port/remake_script_prep.h): while the rows are still being read or the reader is
  // busy (a first launch's bridge build reads 780 modules), nothing for now and a later frame reads the module
  const int ready = portRemakeScriptWaitMs(0);
  if (ready < 0) {
    RLOG("script ptn %s: the room scripts are not read", room.c_str());
    got = RoomScript{};
    got.room = room;
    return got;
  }
  if (ready == 0 || !portRemakeScriptTryLock()) {
    return kNone;
  }
  got = RoomScript{};
  got.room = room;
  RtScript* s = rtScriptLoad(rel.c_str());
  std::set<std::string> torn;
  auto unquote = [](const char* a) {
    std::string t = a != nullptr ? a : "";
    return t.size() >= 2 && t.front() == '"' && t.back() == '"' ? t.substr(1, t.size() - 2) : std::string();
  };
  for (int f = 0; s != nullptr && f < rtScriptFuncCount(s); f++) {
    const RtStmt* st = nullptr;
    const int n = rtScriptFuncStmts(s, f, &st);
    for (int k = 0; k < n; k++) {
      if (st[k].action == nullptr) {
        continue;
      }
      const bool isPtn = !ptnOff && std::strcmp(st[k].action, "chr::ChangeAnime") == 0 && st[k].condition != nullptr &&
                         std::strcmp(st[k].condition, "always") == 0;
      const bool isTr = !trOff && rtNameEq("helper::player::#hfbb8bc2dfa672455", st[k].action);
      if (!isPtn && !isTr) {
        continue;
      }
      std::string rec;
      int a = 0;
      const char* tg = st[k].target != nullptr ? st[k].target : "";
      if (std::strncmp(tg, "mobj:", 5) == 0) {
        rec = tg + 5;
      } else if (st[k].nArgs >= 1) {
        static const std::string kHandle = "mobj::GetHandle(\"";
        const std::string h = st[k].args[0];
        const size_t q0 = h.find(kHandle);
        const size_t q1 = q0 == std::string::npos ? q0 : h.find('"', q0 + kHandle.size());
        if (q1 == std::string::npos) {
          continue;
        }
        rec = h.substr(q0 + kHandle.size(), q1 - q0 - kHandle.size());
        a = 1;
      }
      if (isTr) {
        if (rec.empty() || a + 4 > st[k].nArgs) {
          continue;
        }
        TranslucentMobj t;
        char* e0 = nullptr;
        char* e1 = nullptr;
        t.x0 = std::strtof(st[k].args[a], &e0);
        t.x1 = std::strtof(st[k].args[a + 1], &e1);
        t.appear = unquote(st[k].args[a + 2]);
        t.disappear = unquote(st[k].args[a + 3]);
        if (e0 != st[k].args[a] && e1 != st[k].args[a + 1] && !t.appear.empty() && !t.disappear.empty()) {
          got.translucent[rec] = t; // (else a range the script works out at run time: not read)
        }
        continue;
      }
      if (a >= st[k].nArgs) {
        continue;
      }
      std::string clip = st[k].args[a];
      // "\"Ptn<n>\""
      if (clip.size() < 6 || clip.front() != '"' || clip.back() != '"' || clip.compare(1, 3, "Ptn") != 0 ||
          clip.find_first_not_of("0123456789", 4) != clip.size() - 1) {
        continue;
      }
      clip = clip.substr(1, clip.size() - 2);
      auto [it, made] = got.ptns.try_emplace(rec, clip);
      if (!made && it->second != clip) {
        torn.insert(rec);
      }
    }
  }
  rtScriptFree(s);
  rtRemakeSetRoot(nullptr); // (the shared reader's default folder again)
  portRemakeScriptUnlock();
  for (const std::string& r : torn) {
    got.ptns.erase(r);
  }
  for (const auto& [r, c] : got.ptns) {
    RLOG("script ptn %s: %s %s (the room script, outright)", room.c_str(), r.c_str(), c.c_str());
  }
  for (const auto& [r, t] : got.translucent) {
    RLOG("translucent %s %s: %s while the player's x is in %.2f..%.2f, else %s", room.c_str(), RK(r),
         t.disappear.c_str(), t.x0, t.x1, t.appear.c_str());
  }
  return got;
}
const std::map<std::string, std::string>& scriptPtns(const std::string& room) { return roomScript(room).ptns; }
const std::map<std::string, TranslucentMobj>& translucentMobjs(const std::string& room) {
  return roomScript(room).translucent;
}

// this frame's see-through of such a record (1: solid): its clip by where Mario stands, played from when he crossed
// (at 30 a second, the idle clock's rate), held at its end
float translucentAlpha(const std::string& record, const Model& m) {
  const auto& all = translucentMobjs(sRoomName);
  const auto it = all.find(record);
  if (it == all.end() || !sMarioOk || !sToRemakeOk || !m.matAnim) {
    return 1.0f;
  }
  const Vec gc = {sMarioAt[0], sMarioAt[1], sMarioAt[2]};
  Vec r;
  PSMTXMultVec(sToRemake, &gc, &r);
  const bool within = r.x >= it->second.x0 && r.x <= it->second.x1;
  static std::string forRoom;
  static std::map<std::string, std::pair<bool, unsigned>> state; // record: within, since (frame)
  if (forRoom != sRoomName) {
    forRoom = sRoomName;
    state.clear();
  }
  auto [st, made] = state.try_emplace(record, within, sStatFrame - 100000u); // (first seen: at the clip's end)
  if (!made && st->second.first != within) {
    st->second = {within, sStatFrame};
  }
  const float t = float(sStatFrame - st->second.second) * 0.5f;
  float frames = 0.0f;
  const float a = rmat::opacityAt(m.matAnim.get(), (within ? it->second.disappear : it->second.appear).c_str(), t,
                                  &frames);
  if (made || t == 0.0f || (t <= frames && t + 0.5f > frames)) {
    RLOG("translucent %s %s: Mario at x %.2f (remake), %s at %.1f of %.0f frames: opacity %.2f", sRoomName.c_str(),
         RK(record), r.x, within ? it->second.disappear.c_str() : it->second.appear.c_str(), t, frames, a);
  }
  return a;
}

// A placed record whose model variant names one of the model's moves out of its rest C1 (a C1 to C4 move, or a C1
// to C2 one) rests in the state that move ends in (C4, C2), its pose and pieces (sweep S/m14/statevariant.txt, every
// placed variant: 12 records, all doors: pik_02/03's shrine doors, eki_00's station entrance, jin_00/01/03/04/11's
// temple doors, tou_02's coliseum door and tou_03's arena doors); they drew closed, in C1. A state word alone in a
// variant is not read: it names no move. $TTYD_REMAKE_VARSTATE=0: C1 (the old way)
// The game's state wins: every one of the 12 is claimed (or "~" claimed, jin_04) by a GameCube door
// the scripts move or hide (pik door_1, eki s_door_a/b, jin door00..07/door10, tou door_*/aka_/ao_door), and the
// record follows it (doorApply: the part's motion on the remake's pose). So the end state is used only once the
// game has hidden every part the record follows (the event that opened it); while the GameCube door shows, the
// record rests in C1 and moves with it; a record that follows no part (its GameCube door static, not kept) stays C1.
// (disposDraw: doorGcHidden)
const Anim* variantState(Model& m, const std::string& variant, const std::string& record) {
  static const bool off = envGet("TTYD_REMAKE_VARSTATE") != nullptr && envGet("TTYD_REMAKE_VARSTATE")[0] == '0';
  if (off || variant.empty() || m.anims.empty()) {
    return nullptr;
  }
  auto lower = [](std::string s) {
    for (char& ch : s) {
      ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    }
    return s;
  };
  const std::string v = lower(variant) + "_";
  for (const Anim& a : m.anims) {
    // "C1_<Word>_C<n>"
    const std::string n = lower(a.name);
    const size_t last = n.rfind("_c");
    if (n.rfind("c1_", 0) != 0 || last == std::string::npos || last <= 3 ||
        n.find_first_not_of("0123456789", last + 2) != std::string::npos || last + 2 >= n.size()) {
      continue;
    }
    const std::string word = n.substr(3, last - 3);
    if (word.size() < 3 || v.find("_" + word + "_") == std::string::npos) {
      continue;
    }
    const Anim* to = animNamed(m, ("C" + a.name.substr(last + 2)).c_str());
    if (to == nullptr) {
      continue;
    }
    static std::set<std::string> logged;
    if (logged.insert(sRoomName + "/" + record).second) {
      RLOG("restvis %s %s %s: %s (variant %s: %s)", sRoomName.c_str(), RK(m.file), RK(record),
           to->name.c_str(), variant.c_str(), a.name.c_str());
    }
    return to;
  }
  return nullptr;
}

// A placed thing's resting visibility (poseEval's overlays; fills out[2], returns how many). At rest every bone
// shows, so a model made of mutually exclusive groups drew them all at once (the LANG class; sweep o18/ptnsweep.py,
// 142 models):
//  - its "C1" resting state when that is a still state, not idleAnim's loop (switches, blocks, monitors, bushes'
//    hit pieces: its other states' pieces hide);
//  - one of its "Ptn<n>" patterns. An interior lamp's light decals are cut for three rooms
//    (its visibility pieces: gor_02's house, gor_02's HouseBOMB2, tik_13): all three showed at once
//    (tik_13's lamp ghost). The pattern whose own pieces name the record's house ("<room>_<house>") or the room wins;
//    else the record's number ("<name>_3" -> Ptn3; a GUESS: the mobiles' four colours each a pattern); else the
//    first.
// $TTYD_REMAKE_RESTVIS=0: every bone at rest (the old way)
// A placed RUN is held in its bind pose: no C1 state, its looping C1 (idle, set to nullptr here) stopped, its Ptn
// pattern kept. A run = a looping C1 that hides pieces and has a C1 to C2 stop transition (a vehicle's move/stop
// pair, not an idle sway or a bush's hit pieces). Sweep of every mobj in the dump (S/mat13/stopsweep.py): only
// the train (pik_00's, hom_00's; gor_04's is scripted, hom_11/hom_12 have no remake room).
// Its C1 hides 102 bones: the cream end car (its body, starred roof and blue parts) and the far engine. So the
// near engine's cab stood where the GameCube's train has a cream car with a navy, gold-starred
// roof in front of the engine: a flat black car (r60_houses H_pik_00, r64_mat3 P1). The bind pose draws the cream car
// in front of the cab and the engine's front beyond, as the GameCube does (offline S/mat13/p_states.jpg,
// h0w_states.jpg). The run's motion is only its wheels and rods turning (Sync_ bones; no material or texture
// animation); a parked train keeps them still, and the Sync_ leaves still follow the GameCube's train parts when
// those move (door follow). $TTYD_REMAKE_TRAINREST=0: C1 as before.
int restOverlaysBase(Model& m, const Anim*& idle, const std::string& record, const std::string& group,
                     const Anim* out[2], const std::string& variant, const std::string& initState) {
  static const bool off = envGet("TTYD_REMAKE_RESTVIS") != nullptr && envGet("TTYD_REMAKE_RESTVIS")[0] == '0';
  int n = 0;
  if (off) {
    return 0;
  }
  // a record the remake's own room script sets to another still state where the GameCube shows that state
  // (the GameCube's part has one look; the remake's model rests in C1): {room, record, state}
  struct RecState {
    const char* room;
    const char* record;
    const char* state;
  };
  static const RecState kRecState[] = {
      // the west door's lamp: green on the GameCube (never scripted there); the remake's C1 is red (its light colour .01, the
      // locked look), C2 green. The remake's mri_01 script names this record (near its boss-fight event; not decoded),
      // so green outside the fight is the GameCube's word (r60_r3ddoor3)
      {"mri_01", "#ha96d87289174ae2b", "C2"},
      // gor_00's bucket with water (disposModel's alias to the plain bucket): C1 hides Water (its only bone-vis anim),
      // C2 shows it (GUESS: C2's skeleton keys unseen); the GameCube's S_baket02/03 are the water surface
      {"gor_00", "#h1695c36d05a3c9a7", "C2"},
      {"gor_00", "#h9180c5bdb74228ee", "C2"},
  };
  static const bool trainRest = !(envGet("TTYD_REMAKE_TRAINREST") != nullptr &&
                                  envGet("TTYD_REMAKE_TRAINREST")[0] == '0');
  const Anim* state = nullptr;
  for (const RecState& rs : kRecState) {
    if (sRoomName == rs.room && rtNameEq(rs.record, record.c_str())) {
      state = animNamed(m, rs.state);
    }
  }
  // ... and one the remake's init picks by a test its tables can't resolve (states.csv "phi(C1 | C2)") where the
  // GameCube picks a part to show by the same test: the record rests in `state` while that part is up (neither
  // MAPOBJ_FLAG_HIDE nor DISABLE), else as above. {room, record, part, state}. $TTYD_REMAKE_PARTSTATE=0: off
  struct PartState {
    const char* room;
    const char* record;
    const char* part;
    const char* state;
  };
  static const PartState kPartStates[] = {
      // tou_07, the champion's room: the portrait over the bed. tou_07_init_evt shows e_1 (Rawk Hawk's) while
      // Mario is not the champion and e_2 once he is (evt_tou_get_ranking 0, tou_07.c 790-798); the remake's
      // the remake's painting record shows the same pick (C1 Rawk Hawk, the rest pose). The port
      // drew C1 for good (toggle audit STATIC; framed stills, 060-remakereveal2)
      {"tou_07", "#h6313ed96635c7ca5", "e_2", "C2"},
  };
  static const bool partStateOff = envOff("TTYD_REMAKE_PARTSTATE");
  for (const PartState& ps : kPartStates) {
    if (partStateOff || sRoomName != ps.room || !rtNameEq(ps.record, record.c_str())) {
      continue;
    }
    const void* obj = mapGetMapObj(ps.part);
    if (obj != nullptr && (*static_cast<const uint32_t*>(obj) & (0x1u | 0x4000u)) == 0) {
      if (const Anim* a = animNamed(m, ps.state); a != nullptr) {
        state = a;
      }
    }
  }
  // the record's initial state in the remake's own table (+0x108, "C2"; 8 records: gor_04's trains C2, dokan C3,
  // airship C4, herb garden C1; tou_03/tou_08's gold fake stars C5; the game-over backdrop C2). Dispos.initState;
  // $TTYD_REMAKE_TABLES=0 ignores it
  if (state == nullptr && !initState.empty()) {
    state = animNamed(m, initState.c_str());
  }
  // a numbered variant (disposModel: "<name>2" is "<name>"): the model's look of that number, its C<n>
  // (the puddle's C1..C3 show one puddle each) or Ptn<n> (the condenser's patterns); the whole model drew otherwise
  if (state == nullptr && !variant.empty() && variant.size() <= 2 &&
      variant.find_first_not_of("0123456789") == std::string::npos && !envOff("TTYD_REMAKE_MODELNUM")) {
    state = animNamed(m, ("C" + variant).c_str());
    if (state == nullptr) {
      state = animNamed(m, ("Ptn" + variant).c_str());
    }
  }
  // a record whose state shows what a GameCube part shows, while the scripts show that part (no longer kept: the
  // record stands for it): {room, record, part, state}
  struct RecPartState {
    const char* room;
    const char* record;
    const char* part;
    const char* state;
  };
  static const RecPartState kRecPartState[] = {
      // the middle stone's glowing letters (s_moji, faded in by the stone scene, hidden at rest): the remake's
      // the third stone shows its Alphabet in C3 (C1/C2 hide it)
      {"hei_00", "#h16b01d137a86b2db", "s_moji", "C3"},
      // aji_01 (GUESS on the colours: C1 locked/normal, C2 after its unlock or change clip): the consoles unlocked
      // while the key-slot lamp shows green (_mid), the alarm lamps changed while the red group (_r) shows
      {"aji_01", "#h4c5065a8c6e182a6", "S_ekagi1_mid", "C2"},
      {"aji_01", "#h4c5064a8c6e180f3", "S_ekagi2_mid", "C2"},
      {"aji_01", "#h4c5063a8c6e17f40", "S_ekagi3_mid", "C2"},
      {"aji_01", "#hb43f59c8f76468ae", "S_ekagi4_mid", "C2"},
      {"aji_01", "#hb43f58c8f76466fb", "S_ekagi5_mid", "C2"},
      {"aji_01", "#hb43f57c8f7646548", "S_ekagi6_mid", "C2"},
      {"aji_01", "#h18d775ffa8d4ee57", "S_kagi1_mid", "C2"},
      {"aji_01", "#he7faf9b5bcdca9d6", "S_lights1_r", "C2"},
      {"aji_01", "#h951fb51caa83357a", "S_lights2_r", "C2"},
      {"aji_01", "#h951fb61caa83372d", "S_lights3_r", "C2"},
      {"aji_01", "#h951fa71caa831db0", "S_lights4_r", "C2"},
      {"aji_01", "#h951faa1caa8322c9", "S_lights5_r", "C2"},
  };
  if (const auto lit = sTileLit.find(record); state == nullptr && lit != sTileLit.end()) {
    const void* obj = mapGetMapObj(lit->second.c_str());
    if (obj != nullptr && (*static_cast<const uint32_t*>(obj) & 0x1u) == 0) { // (the lit panel shown)
      state = animNamed(m, "C2");
    }
  }
  for (const RecPartState& rp : kRecPartState) {
    if (state == nullptr && sRoomName == rp.room && rtNameEq(rp.record, record.c_str())) {
      const void* obj = mapGetMapObj(rp.part);
      if (obj != nullptr && (*static_cast<const uint32_t*>(obj) & 0x1u) == 0) { // (MAPOBJ_FLAG_HIDE clear)
        state = animNamed(m, rp.state);
      }
    }
  }
  bool bind = false;
  if (state == nullptr && trainRest) {
    const Anim* c1 = animNamed(m, "C1");
    bind = c1 != nullptr && c1->loop && c1->frames > 1.0f && animNamed(m, "#h1240ed5fe4946f02") != nullptr &&
           std::any_of(c1->visBase.begin(), c1->visBase.end(), [](const auto& vb) { return vb.first >= 0 && !vb.second; });
  }
  // a group-followed record's run moving now (gor_04's train pulling in or out: its GameCube group's world changed
  // in the last frames)
  const auto groupMoving = [&]() {
    bool moving = false;
    if (const char* group = groupFollowOf(sRoomName, record); group != nullptr) {
      struct Track {
        unsigned frame = 0;
        float at[3] = {};
        unsigned movedAt = 0;
      };
      static std::unordered_map<std::string, Track> tracks;
      Track& t = tracks[sRoomName + "/" + record];
      if (t.frame != sStatFrame) {
        Mtx w, rest;
        const char* part = nullptr;
        if (portRemake3dMapGroupRest(group, -1, &part, w, rest) >= 0) {
          const float d = std::fabs(w[0][3] - t.at[0]) + std::fabs(w[1][3] - t.at[1]) + std::fabs(w[2][3] - t.at[2]);
          if (t.frame != 0 && t.frame + 2 >= sStatFrame && d > 0.01f) {
            t.movedAt = sStatFrame;
          }
          t.at[0] = w[0][3], t.at[1] = w[1][3], t.at[2] = w[2][3];
        }
        t.frame = sStatFrame;
      }
      moving = t.movedAt != 0 && t.movedAt + 4 >= sStatFrame; // (a few frames' grace over a script's pauses)
    }
    return moving;
  };
  if (bind) {
    const Anim* c1 = animNamed(m, "C1");
    // while a group-followed run moves, C1 keeps turning its wheels and rods, its hiding undone by an overlay
    // showing every bone C1 hides (the bind pose's look); standing still, the bind pose
    const bool moving = idle == c1 && groupMoving();
    if (moving) {
      static std::unordered_map<const Anim*, Anim> showAll;
      auto [it, made] = showAll.try_emplace(c1);
      if (made) {
        for (const auto& vb : c1->visBase) {
          it->second.visBase.emplace_back(vb.first, true);
        }
      }
      out[n++] = &it->second;
    } else if (idle != nullptr && idle == c1) {
      idle = nullptr; // (a script-played animation, sRecPlay, still plays)
    }
    static std::set<std::string> said;
    if (said.insert(sRoomName + "/" + record).second) {
      RLOG("restvis %s %s %s: held in its bind pose (no C1%s)", sRoomName.c_str(), RK(m.file), RK(record),
           groupFollowOf(sRoomName, record) != nullptr ? "; its wheels turn while its GameCube group moves" : "");
    }
  } else if (state != nullptr) {
    // a still state the model goes into from C1 (a C1_..._<state> move: gor_04's trains in C2 after their stop clip, the
    // remake table's initial state, came by "s_bero"): C1 is another state, not a loop to lay under it. Played as the
    // idle under C2, the standing train ran its wheels and rods with its shadow decal, and the bake shade under the
    // platform came and went in hard-edged blocks (the notice board, the pillar, the bench dark 13 frames in every
    // 40: the station flicker). While its GameCube group moves (pulling in or out) C1 still turns them, as for the
    // bind pose above; a script-played animation (sRecPlay) is left alone. Models with no such move (the airship's
    // C7, numbered variants) keep their idle. $TTYD_REMAKE_STATEIDLE=1: C1 always under it (the old way)
    static const bool keepIdle = envOn("TTYD_REMAKE_STATEIDLE");
    const Anim* c1 = animNamed(m, "C1");
    bool exclusive = false;
    if (!keepIdle && idle != nullptr && idle == c1 && state != c1 && state->name.size() >= 2 &&
        state->name[0] == 'C' && state->name.find('_') == std::string::npos &&
        sRecPlay.find(record) == sRecPlay.end()) {
      const std::string tail = "_" + state->name;
      for (const auto& [name, index] : m.animByName) {
        (void)index;
        exclusive = exclusive || (name.rfind("C1_", 0) == 0 && name.size() > tail.size() &&
                                  name.compare(name.size() - tail.size(), tail.size(), tail) == 0);
      }
    }
    if (exclusive && !groupMoving()) {
      static std::set<std::string> said;
      if (said.insert(sRoomName + "/" + record).second) {
        RLOG("restvis %s %s %s: in %s, no C1 idle under it", sRoomName.c_str(), RK(m.file), RK(record),
             state->name.c_str());
      }
      idle = nullptr;
    }
    out[n++] = state;
  } else if (idle == nullptr) {
    const Anim* c1 = animNamed(m, "C1");
    if (c1 != nullptr && (!c1->visBase.empty() || !c1->visCurves.empty())) {
      out[n++] = c1;
    }
  }
  std::vector<const Anim*> ptn;
  for (int k = 1; k <= 32; k++) {
    const Anim* a = animNamed(m, ("Ptn" + std::to_string(k)).c_str());
    if (a == nullptr) {
      if (k > 1 && ptn.empty()) {
        break;
      }
      continue;
    }
    ptn.push_back(a);
  }
  if (ptn.empty()) {
    return n;
  }
  auto lower = [](std::string s) {
    for (char& ch : s) {
      ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    }
    return s;
  };
  // the bones some pattern hides; a pattern's own pieces are those it leaves showing
  std::set<int> hiddenAny;
  for (const Anim* a : ptn) {
    for (const auto& vb : a->visBase) {
      if (vb.first >= 0 && !vb.second) {
        hiddenAny.insert(vb.first);
      }
    }
  }
  const std::string where = lower(group + "_" + sRoomName);
  const Anim* pick = nullptr;
  int best = 0;
  for (const Anim* a : ptn) {
    std::set<int> hides;
    for (const auto& vb : a->visBase) {
      if (vb.first >= 0 && !vb.second) {
        hides.insert(vb.first);
      }
    }
    int score = 0;
    for (int b : hiddenAny) {
      if (hides.count(b) != 0 || size_t(b) >= m.bones.size()) {
        continue;
      }
      std::string t = lower(m.bones[size_t(b)].name);
      if (t.rfind("decal", 0) == 0) {
        t = t.substr(5);
      }
      if (t.size() > 4 && t.compare(t.size() - 4, 4, "_ctl") == 0) {
        t.resize(t.size() - 4);
      }
      while (!t.empty() && t.back() >= '0' && t.back() <= '9') {
        t.pop_back();
      }
      if (t.size() >= 4 && t.find("visibility") == std::string::npos && where.find(t) != std::string::npos) {
        score++;
      }
    }
    if (score > best) {
      best = score;
      pick = a;
    }
  }
  const char* how = "place";
  // the record's model variant first ("_NoCoating" of gor_04's train): the pattern that leaves showing
  // the most pieces some pattern hides whose names hold one of the variant's words (4 letters or more; pattern 2 shows
  // the uncoated pieces, pattern 1 hides them), when exactly one pattern leads. Sweep over every placed record
  // with a variant on a model with patterns (S/mat13/ptnvariant.py -> ptnvariant.txt, 46 records): changes gor_04's
  // train (pattern 1 -> pattern 2), muj_12's TreasureA1B/A2B (_Ptn2), gra_00/gra_01's trees _decalOFF (pattern 2, decals off) and
  // usu_00's _decalON (pattern 1). Not by name: tou_08..11's gold bags _Pink/_Blue/_Violet (patterns 2-4 differ only in their
  // texture pattern, GBA.02 pink, .03 blue, .04 dark: kVariantPtn below); pik_02/03's shrine doors
  // (patterns hide nothing: left as before). $TTYD_REMAKE_PTNVARIANT=0: as before (place, number, first)
  static const bool varOff = envGet("TTYD_REMAKE_PTNVARIANT") != nullptr &&
                             envGet("TTYD_REMAKE_PTNVARIANT")[0] == '0';
  if (!varOff && !variant.empty()) {
    std::vector<std::string> words;
    std::string w;
    for (char ch : lower(variant) + "_") {
      if (ch == '_') {
        if (w.size() >= 4) {
          words.push_back(w);
        }
        w.clear();
      } else {
        w += ch;
      }
    }
    // each word as a term on the bone names: itself when some hidden piece's name holds it, else "<stem>on" /
    // "<stem>off" (a tree's _decalON / _decalOFF: pattern 1 shows its Decal_* pieces, pattern 2 hides them) as the stem
    // shown / hidden; a word naming a pattern ("_Ptn2" of muj_12's treasure) picks it outright
    const Anim* vpick = nullptr;
    struct Term {
      std::string text;
      bool shown;
    };
    std::vector<Term> terms;
    // the variants no piece name ties to a pattern, by rule: the gold bag's colours (tou_08..11: its
    // patterns 2-4 show the same pieces and differ only in their texture pattern, GBA.02 pink, .03 blue, .04 dark violet;
    // pattern 1 is the gold bag, _Gold's by name already)
    static const struct {
      const char* model;
      const char* word;
      const char* ptn;
    } kVariantPtn[] = {
        {"mobj_gbag", "pink", "#h9e00831a2c45419d"},
        {"mobj_gbag", "blue", "Ptn3"},
        {"mobj_gbag", "violet", "#h9e007d1a2c45376b"},
    };
    const std::string file = lower(m.file);
    for (const std::string& word : words) {
      for (const auto& vp : kVariantPtn) {
        if (word == vp.word && file.rfind(std::string(vp.model) + ".", 0) == 0) { // ("mobj_gbag.bfres.zst")
          if (const Anim* a = animNamed(m, vp.ptn); a != nullptr) {
            vpick = a;
          }
        }
      }
      if (vpick != nullptr) {
        break;
      }
      if (word.rfind("ptn", 0) == 0 && word.find_first_not_of("0123456789", 3) == std::string::npos) {
        if (const Anim* a = animNamed(m, ("Ptn" + word.substr(3)).c_str()); a != nullptr) {
          vpick = a;
        }
        continue;
      }
      bool named = false;
      for (int b : hiddenAny) {
        named = named || (size_t(b) < m.bones.size() && lower(m.bones[size_t(b)].name).find(word) != std::string::npos);
      }
      if (named) {
        terms.push_back({word, true});
      } else if (word.size() >= 7 && word.compare(word.size() - 3, 3, "off") == 0) {
        terms.push_back({word.substr(0, word.size() - 3), false});
      } else if (word.size() >= 6 && word.compare(word.size() - 2, 2, "on") == 0) {
        terms.push_back({word.substr(0, word.size() - 2), true});
      }
    }
    int vbest = 0, ties = 0;
    for (const Anim* a : vpick != nullptr || terms.empty() ? std::vector<const Anim*>() : ptn) {
      std::set<int> hides;
      for (const auto& vb : a->visBase) {
        if (vb.first >= 0 && !vb.second) {
          hides.insert(vb.first);
        }
      }
      int score = 0;
      for (int b : hiddenAny) {
        if (size_t(b) >= m.bones.size()) {
          continue;
        }
        const std::string t = lower(m.bones[size_t(b)].name);
        for (const Term& term : terms) {
          if (t.find(term.text) != std::string::npos && (hides.count(b) == 0) == term.shown) {
            score++;
            break;
          }
        }
      }
      if (score > vbest) {
        vbest = score, vpick = a, ties = 0;
      } else if (score == vbest && score > 0) {
        ties++;
      }
    }
    if (vpick != nullptr && ties == 0) {
      pick = vpick;
      how = "variant";
    }
  }
  // the room script's own pattern for this record, given outright, wins over the guesses above (scriptPtns:
  // hom_11's sunset sky)
  if (const auto& sp = scriptPtns(sRoomName); !sp.empty()) {
    if (const auto it = sp.find(record); it != sp.end()) {
      if (const Anim* a = animNamed(m, it->second.c_str()); a != nullptr) {
        pick = a;
        how = "script";
      }
    }
  }
  // the Excess Express's outside (rsh's Mobj_BgTrain*): its one sky material shows its sky picture .01/.02/.03 by
  // its patterns 1, 2 and 3, the noon, evening and night skies, as its mountains have their _evening copies; the first
  // pattern drew the blue noon sky with birds over rsh_00_b/rsh_07_b's sunset windows. The pattern follows the light
  // state the game asks for (night's sky stays hidden: Material::nightOff). $TTYD_REMAKE_TRAINSKY=0: pattern 1
  if (pick == nullptr && sRoomName.rfind("rsh_", 0) == 0 && record.rfind("Mobj_BgTrain", 0) == 0 &&
      (sMatState == "evening" || sMatState == "night") && !envOff("TTYD_REMAKE_TRAINSKY")) {
    if (const Anim* a = animNamed(m, sMatState == "evening" ? "#h9e00831a2c45419d" : "Ptn3"); a != nullptr) {
      pick = a;
      how = "light state";
    }
  }
  if (pick == nullptr) {
    how = "number";
    const size_t u = record.rfind('_');
    if (u != std::string::npos && u + 1 < record.size() &&
        record.find_first_not_of("0123456789", u + 1) == std::string::npos) {
      pick = animNamed(m, ("Ptn" + record.substr(u + 1)).c_str());
    }
  }
  if (pick == nullptr) {
    how = "first";
    pick = animNamed(m, "#h9e00801a2c453c84") != nullptr ? animNamed(m, "#h9e00801a2c453c84") : ptn[0];
  }
  static std::set<std::string> logged;
  if (logged.insert(sRoomName + "/" + m.file + "/" + record).second) {
    RLOG("restvis %s %s %s: %s (%s%s%s)", sRoomName.c_str(), RK(m.file), RK(record), pick->name.c_str(), how,
         variant.empty() ? "" : ", variant ", variant.c_str());
  }
  out[n++] = pick;
  return n;
}

// restOverlaysBase, then the clips the room script rests the record's higher layers in, each as one more overlay
// (out holds 2 + kMaxLayerStates)
constexpr int kMaxLayerStates = 16;
int restOverlays(Model& m, const Anim*& idle, const std::string& record, const std::string& group, const Anim* out[],
                 const std::string& variant = std::string(), const std::string& initState = std::string(),
                 const std::vector<std::string>* layerStates = nullptr) {
  int n = restOverlaysBase(m, idle, record, group, out, variant, initState);
  if (layerStates != nullptr) {
    for (const std::string& c : *layerStates) {
      const Anim* a = animNamed(m, c.c_str());
      if (a != nullptr && n < 2 + kMaxLayerStates) {
        out[n++] = a;
      }
    }
  }
  return n;
}

// a placed door's see-through leaves (DoorLeaf::see): per bone, the alpha its leaf draws at (255: as itself); false
// when none of its leaves follows a see-through part
bool doorFade(size_t rec, const Model& m, std::vector<uint8_t>& fade) {
  fade.clear();
  const size_t nb = m.bones.size();
  for (const DoorLeaf& l : sDoorLeaves) {
    if (l.rec != rec || l.see == 0 || size_t(l.sync) >= nb) {
      continue;
    }
    if (fade.empty()) {
      fade.assign(nb, 0xFF);
    }
    for (size_t b = 0; b < nb; b++) {
      for (int up = int(b); up >= 0; up = m.bones[size_t(up)].parent) {
        if (up == l.sync) {
          fade[b] = uint8_t(std::min<int>(fade[b], std::clamp(l.see, 1, 255)));
          break;
        }
      }
    }
  }
  return !fade.empty();
}
// the see-through leaves' pass, drawn after the room's other objects (doorFade's doors, this frame)
struct FadeDraw {
  Model* m;
  Pose pose;
  std::vector<std::array<float, 12>> world;
  Mtx place;
  DrawOpts o;
  std::vector<uint8_t> fade;
};
std::vector<FadeDraw> sFadeDraws;
// the room's own see-through bones (sBoneFade), put off to the late pass as the door leaves are (roomDraw)
bool sRoomFadeLate = false;
DrawOpts sRoomFadeOpts;
Mtx sRoomFadePlace;

void disposDraw(Mtx room, Mtx room0, Mtx view) {
  if (sDoorState == 1 && doorPair(room0)) {
    sDoorState = 2;
  }
  if (!sPlacedGate.empty()) {
    const auto it = sPartSeen.find(sPlacedGate);
    if (it == sPartSeen.end() || it->second + 1 < sStatFrame) {
      return; // the part that stands for the outside is hidden (a house's inside shows)
    }
  }
  const std::string area = sRoomName.substr(0, sRoomName.find('_'));
  const std::string tex = "graphics/textures/common/" + area + ";graphics/textures/gobj;graphics/textures/common/default";
  if (!sWaterLogged && !sWaterLog.empty()) {
    sWaterLogged = true;
    for (const Dispos& d : sWaterLog) {
      Model* m = modelFor(d.model, tex.c_str(), true);
      if (m == nullptr) {
        continue;
      }
      const float one[3] = {1.0f, 1.0f, 1.0f};
      const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                            d.rot[2] * 3.14159265f / 180.0f};
      Mtx local, place;
      eulerMtx(one, rad, d.pos, local);
      PSMTXConcat(room, local, place);
      float lo[3], hi[3];
      worldBox(place, m->bbMin, m->bbMax, lo, hi);
      RLOG("waterbox remake %s %s %.1f %.1f %.1f %.1f %.1f %.1f", sRoomName.c_str(), d.model.c_str(), lo[0], lo[1],
           lo[2], hi[0], hi[1], hi[2]);
    }
  }
  // the eye in world space (the view's rotation is orthonormal: eye = -R^T t); TTYD_REMAKE_EYECLEAR=0 turns it off
  static const bool eyeClear = !(envGet("TTYD_REMAKE_EYECLEAR") != nullptr &&
                                 envGet("TTYD_REMAKE_EYECLEAR")[0] == '0');
  const float eye[3] = {-(view[0][0] * view[0][3] + view[1][0] * view[1][3] + view[2][0] * view[2][3]),
                        -(view[0][1] * view[0][3] + view[1][1] * view[1][3] + view[2][1] * view[2][3]),
                        -(view[0][2] * view[0][3] + view[1][2] * view[1][3] + view[2][2] * view[2][3])};
  // the eye in the remake room's own units, for the scrolling backdrops (scrollBgs)
  const std::map<std::string, float>& scrolls = scrollBgs(sRoomName);
  Vec eyeRoom = {0.0f, 0.0f, 0.0f};
  if (!scrolls.empty()) {
    Mtx inv;
    const Vec e = {eye[0], eye[1], eye[2]};
    if (PSMTXInverse(room, inv)) {
      PSMTXMultVec(inv, &e, &eyeRoom);
    }
  }
  for (size_t di = 0; di < sDispos.size(); di++) {
    const Dispos& d = sDispos[di];
    if ((d.scripted || d.swept) && (sDoorState != 2 || !d.followed)) {
      continue; // (the sweep: a scripted record shows only following a kept GameCube part; a claimed one once paired)
    }
    if (d.stateHidden && !d.gcLed && groupFollowOf(sRoomName, d.record) == nullptr) {
      continue; // (its room script's init hides it and no GameCube part leads it: recStateFor)
    }
    // a record standing in a wall that gives way to the camera (kCamSide) hides with it: las_10's door arches and
    // their lamps (Mobj_ArchG_n, Mobj_LightPalaceTowerA_n) sit at each event wall's middle, and drew solid where the
    // GameCube hides the near walls and shows only S_door4/5 see-through, as the door records' leaves do (doorFade).
    // The doors themselves stay (their leaves fade). $TTYD_REMAKE_CAMSIDE_RECS=0: drawn always (the old way)
    static const bool camSideRecsOff = envOff("TTYD_REMAKE_CAMSIDE_RECS");
    if (!sCamSide.empty() && sRoomModel && !camSideRecsOff) {
      bool door = false;
      for (const DoorLeaf& l : sDoorLeaves) {
        door = door || l.rec == di;
      }
      bool hid = false;
      for (const CamSideBone& g : sCamSide) {
        const float dx = d.pos[0] - g.mid[0], dz = d.pos[2] - g.mid[2];
        hid = hid ||
              (size_t(g.bone) < sRoomPose.vis.size() && !sRoomPose.vis[size_t(g.bone)] && dx * dx + dz * dz < 16.0f);
      }
      if (hid && !door) {
        static std::set<std::string> said;
        if (said.insert(sRoomName + "/" + d.record).second) {
          RLOG("camside %s %s: hidden with its wall", sRoomName.c_str(), d.record.c_str());
        }
        continue;
      }
    }
    Model* m = modelFor(d.model, tex.c_str(), true);
    if (m == nullptr) {
      continue;
    }
    static Pose pose;
    static std::vector<std::array<float, 12>> world;
    float fr = 0;
    const Anim* idle = idleAnim(*m, fr);
    if (const auto sb = scrolls.find(d.record); sb != scrolls.end()) {
      if (const Anim* c1 = animNamed(*m, "C1"); c1 != nullptr && c1->frames > 0.0f) {
        fr = std::fmod(eyeRoom.x * sb->second, c1->frames);
        fr = fr < 0.0f ? fr + c1->frames : fr;
        idle = c1;
      }
    }
    if (const auto pl = sRecPlay.find(d.record); pl != sRecPlay.end()) {
      // played by the port's code for the room (portRemake3dRecordPlay), at the idle loop's rate (30 a second)
      if (const Anim* a = animNamed(*m, pl->second.anim.c_str()); a != nullptr && a->frames > 0.0f) {
        const float t = float(sStatFrame - pl->second.start) * 0.5f;
        fr = pl->second.loop && a->frames > 1.0f ? std::fmod(t, a->frames) : std::min(t, a->frames - 1.0f);
        idle = a;
      }
    }
    bool gcOpened = false; // (variantState's end state: the game opened the door, its GameCube parts are hidden)
    if (sRecPlay.find(d.record) == sRecPlay.end()) {
      if (const Anim* vs = variantState(*m, d.variant, d.record); vs != nullptr && sDoorState == 2 &&
                                                                   doorGcHidden(di)) {
        idle = vs, fr = 0, gcOpened = true; // (a still state: its pose, its pieces)
      }
    }
    // the house Mario is inside (houseInside): its front unfolds (its unfold clip from when he
    // went in, then held at its end: the lower wall and the door laid flat), and folds back when he comes out
    // (its fold clip). Its C2 has no keys, so the unfolded pose is only that move's end. Every house in kHouseStates
    // has the pair but muj_01's (C1/C2 alone). $TTYD_REMAKE_HOUSEUNFOLD=0: no pose (the old way)
    const char* inSt = houseClaimOld() ? nullptr : houseInside();
    const bool inHouse = inSt != nullptr && houseRecord(d.record) && d.record.size() > std::strlen(inSt) + 1 &&
                         d.record.compare(d.record.size() - std::strlen(inSt) - 1, std::string::npos,
                                          "_" + std::string(inSt)) == 0;
    // (inside a house, the remake draws only it and its group's records: noUnfoldInside above)
    if (noUnfoldInside() && !inHouse && d.group != sNoUnfoldHouse && d.record != "Mobj_" + sNoUnfoldHouse) {
      continue;
    }
    // a house's own records (its group, the table's +0x40: gor_03 MOT's beds and chairs) while Mario is out of it:
    // hidden (every record of the house's id, the house itself aside), shown when the door
    // opens, hidden again once the house has folded. They drew in the town, through the house's walls.
    // Not in muj_01 or for tou_01's juice shop. $TTYD_REMAKE_HOUSEINSIDE=0: drawn always
    static const bool insideOff = envOff("TTYD_REMAKE_HOUSEINSIDE");
    static std::string shownRoom;
    static std::unordered_map<std::string, unsigned> houseShown; // house id: the last frame its inside showed
    if (shownRoom != sRoomName) {
      shownRoom = sRoomName;
      houseShown.clear();
    }
    const bool insideRule = !insideOff && !houseClaimOld() && houseUnfoldMode() != 0 && sRoomName != "muj_01";
    if (insideRule && !d.group.empty() && !rtNameEq("#hea1f25ff4bf99338", d.group.c_str()) && d.record != "Mobj_" + d.group &&
        houseRecord("Mobj_" + d.group)) {
      // (a house not drawn here at all leaves its records as they were)
      if (const auto hs = houseShown.find(d.group); hs != houseShown.end() && hs->second + 1 < sStatFrame) {
        continue;
      }
    }
    bool unfoldDone = false, folding = false; // (this house: its unfold played out; folding back up)
    if (houseUnfoldMode() != 0 && !houseClaimOld() && houseRecord(d.record)) {
      static std::string foldRoom;
      static std::unordered_map<std::string, std::pair<bool, unsigned>> fold; // record: inside, since (frame)
      if (foldRoom != sRoomName) {
        foldRoom = sRoomName;
        fold.clear();
      }
      auto [it, made] = fold.try_emplace(d.record, inHouse, sStatFrame - 100000u); // (first seen: already there)
      if (!made && it->second.first != inHouse) {
        it->second = {inHouse, sStatFrame};
      }
      const Anim* move = animNamed(*m, inHouse ? "#h952db32bd102b76e" : "#had9bf644e36e4337");
      const float t = float(sStatFrame - it->second.second) * 0.5f;
      unfoldDone = inHouse && (move == nullptr || move->frames <= 0.0f || t >= move->frames);
      folding = !inHouse && move != nullptr && !made && t < move->frames;
      if (move != nullptr && move->frames > 0.0f && (inHouse || (!made && t < move->frames))) {
        idle = move, fr = std::min(t, move->frames), gcOpened = false;
        static std::set<std::string> said;
        if (inHouse && said.insert(sRoomName + "/" + d.record).second) {
          RLOG("house unfold %s %s: %s (%.0f frames)", sRoomName.c_str(), d.record.c_str(), move->name.c_str(),
               move->frames);
        }
      }
    }
    const Anim* rest[2 + kMaxLayerStates] = {};
    const int nRest = restOverlays(*m, idle, d.record, d.group, rest, d.variant, d.initState, &d.layerStates);
    poseEval(*m, idle, fr, pose, world, rest, nRest);
    restHide(*m, d.model, pose);
    // the house's inside: its hide-inside / show-inside clip in its own slot over the house's state, hidden from the
    // start and after the close, shown when the door opens, through the unfold and until the house has folded back up. Every house
    // of gor_01, gor_03, nok_00, nok_01 and usu_00 has the pair; the port drew every house's "Inside" at all times.
    // Held at the clip's end. Its records follow (houseShown, above)
    if (insideRule && houseRecord(d.record) && !rtNameEq("#h674e960a42feb1b7", d.record.c_str())) {
      const std::string id = d.record.substr(5);
      const char* nearSt = inHouse ? nullptr : houseNear();
      const bool nearIt = nearSt != nullptr && d.record.size() > std::strlen(nearSt) + 1 &&
                          d.record.compare(d.record.size() - std::strlen(nearSt) - 1, std::string::npos,
                                           "_" + std::string(nearSt)) == 0;
      const bool shown = inHouse || folding || nearIt;
      unsigned& seen = houseShown.try_emplace(id, 0u).first->second;
      if (shown) {
        seen = sStatFrame;
      }
      if (const Anim* vis = animNamed(*m, shown ? "#h414e0d6ac95b1988" : "#hafc8bcf4cc5ff0a5"); vis != nullptr) {
        for (const auto& vb : vis->visBase) {
          if (vb.first >= 0 && size_t(vb.first) < pose.vis.size()) {
            pose.vis[size_t(vb.first)] = vb.second;
          }
        }
        for (const auto& vc : vis->visCurves) {
          if (vc.first >= 0 && size_t(vc.first) < pose.vis.size()) {
            pose.vis[size_t(vc.first)] = vc.second.eval(vis->frames) > 0.5f;
          }
        }
        static std::set<std::string> said;
        if (said.insert(sRoomName + "/" + d.record + "/" + vis->name).second) {
          RLOG("house %s %s: %s (%zu bones)", sRoomName.c_str(), RK(d.record), vis->name.c_str(),
               vis->visBase.size() + vis->visCurves.size());
        }
      }
    }
    // inside an unfolding house, once the unfold has played out: the house and its records alone (houseOnlyAll)
    if (inHouse && unfoldDone && houseOnlyAll() && houseUnfoldMode() != 0 &&
        animNamed(*m, "#h952db32bd102b76e") != nullptr) {
      if (sNoUnfoldIn == 0 || sNoUnfoldIn + 1 < sStatFrame) {
        RLOG("house %s %s: unfolded, the room and the other objects left out", sRoomName.c_str(), RK(d.record));
      }
      sNoUnfoldIn = sStatFrame;
      sNoUnfoldHouse = d.record.substr(5);
    }
    // a house that opens without unfolding (muj_01's shop and hotel): inside it, only its "Remain" group is drawn
    // (the rest left out); its "Outside" drew as a dark silhouette over the
    // shop's counter. The bones on the way down to Remain stay, for the subtree
    if (inHouse && houseUnfoldMode() != 0 && animNamed(*m, "#h952db32bd102b76e") == nullptr) {
      const int remain = boneIndex(*m, "Remain");
      if (remain >= 0) {
        if (sNoUnfoldIn == 0 || sNoUnfoldIn + 1 < sStatFrame) {
          RLOG("house %s %s: opened without unfolding, only Remain drawn; the room and other objects left out",
               sRoomName.c_str(), RK(d.record));
        }
        sNoUnfoldIn = sStatFrame;
        sNoUnfoldHouse = d.record.rfind("Mobj_", 0) == 0 ? d.record.substr(5) : d.record;
        for (size_t b = 0; b < m->bones.size() && b < pose.vis.size(); b++) {
          if (!boneUnder(*m, int(b), remain) && !boneUnder(*m, remain, int(b))) {
            pose.vis[b] = false;
          }
        }
      }
    }
    const float one[3] = {1.0f, 1.0f, 1.0f};
    const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                          d.rot[2] * 3.14159265f / 180.0f};
    Mtx local, place;
    eulerMtx(one, rad, d.pos, local);
    PSMTXConcat(room, local, place);
    // the remake's attachment (its table's +0x90/+0x98, remake_tables mobj.csv): a record at pos 0 hung on another
    // placed record's locator bone sits there (gor_00/muj_00's ship door on the ship, dou_11's lamps on
    // a ship step, pik_00's *_unfold flowers on their houses, aji_03's warning light on the crane): they drew at
    // the room's origin. The parent's place and bone as drawn last (sAttachAt). $TTYD_REMAKE_TABLES=0: as before
    static const bool tablesOff = envOff("TTYD_REMAKE_TABLES");
    if (!tablesOff && !d.attach.empty() && d.pos[0] == 0.0f && d.pos[1] == 0.0f && d.pos[2] == 0.0f) {
      if (const auto pa = sAttachAt.find(d.attach + "@" + d.attachLoc); pa != sAttachAt.end()) {
        Mtx at;
        std::memcpy(at, pa->second.data(), sizeof(Mtx));
        PSMTXConcat(at, local, place);
      } else if (const int rb = sRoomModel ? boneIndex(*sRoomModel, d.attach.c_str()) : -1;
                 rb >= 0 && size_t(rb) < sRoomWorld.size()) {
        // (a bone of the room itself: gor_01's Mobj_StarStoneLight_* on stone1..7)
        Mtx bw, at;
        std::memcpy(bw, sRoomWorld[size_t(rb)].data(), sizeof(Mtx));
        PSMTXConcat(room, bw, at);
        PSMTXConcat(at, local, place);
      } else {
        sAttachWant.insert(d.attach + "@" + d.attachLoc);
        continue; // (its parent not drawn yet: next frame; never drawn, never shown)
      }
    }
    if (!sRecPlace.empty()) {
      if (const auto rp = sRecPlace.find(d.record); rp != sRecPlace.end()) {
        std::memcpy(rp->second.place.data(), place, sizeof(Mtx));
        rp->second.frame = sStatFrame;
        rp->second.drawn = true;
      }
    }
    if (eyeClear) {
      // a placed object the GameCube camera stands in (or all but touches) is left out: the remake's camera never
      // goes there, the GameCube's does (aaa_00's front bushes; bom_01's cannon before its claim)
      float lo[3], hi[3];
      worldBox(place, m->bbMin, m->bbMax, lo, hi);
      bool in = true;
      float least = 1e30f;
      for (int k = 0; k < 3; k++) {
        in = in && eye[k] > lo[k] - 40.0f && eye[k] < hi[k] + 40.0f;
        least = std::min(least, hi[k] - lo[k]);
      }
      // but never what is made to hold the camera: skies, snowfall and other volumes round the stage (r60_r3deye:
      // bom_01's snowy sky was left out), i.e. a "Sky" record or a box 1000 units or more on every side
      // ... and the backdrops ("Mobj_Bg*": mri_20's aquarium backdrop is the room's whole water-and-light wall behind
      // the trees, around the camera; left out, its translucent water sheet drew over nothing, pure green
      // through its blue: the sweep's "green trunks"; mri_01/02/03/05/08/11 lost theirs the same way) and the seas
      // ("Mobj_Sea*": a plane the camera skims over, gor_00's SeaTownA4, gor_12's SeaTownA3Ptn2, muj_20's
      // SeaTropicalA4, which the sweep's rows left out)
      if (in && (least >= 1000.0f || d.record.find("Sky") != std::string::npos ||
                 d.record.rfind("Mobj_Bg", 0) == 0 || d.record.rfind("Mobj_Sea", 0) == 0)) {
        in = false;
      }
      if (in) {
        static std::set<std::string> logged;
        if (logged.insert(sRoomName + "/" + d.record).second) {
          RLOG("eyeclear %s %s: the camera stands in it, left out", sRoomName.c_str(), d.record.c_str());
        }
        continue;
      }
    }
    if (sDoorState == 2 && !gcOpened && !(inHouse && houseUnfoldMode() != 0)) { // (inside: the unfold lays the door flat)
      Mtx place0;
      PSMTXConcat(room0, local, place0);
      doorApply(di, *m, pose, world, place, place0);
      sDoorDrawn = sStatFrame;
    }
    DrawOpts o;
    o.lit = !envOn("TTYD_REMAKE_UNLIT");
    o.cull = true;
    o.object = true;
    o.post = sRoomTint;
    sDrawVariant = d.variant;
    sDrawRecord = d.record;
    static std::vector<uint8_t> fade;
    bool faded = sDoorState == 2 && doorFade(di, *m, fade);
    if (!faded) {
      fade.clear();
      // (a see-through arch while its clip has it under 1: translucentAlpha, DrawOpts::seeAlpha, taken in the post
      // stage's alpha)
      if (const float ta = translucentAlpha(d.record, *m); ta < 0.99f) {
        o.seeAlpha = uint8_t(std::clamp(ta, 0.0f, 1.0f) * 255.0f + 0.5f);
        o.post.a = u8((unsigned(o.post.a) * o.seeAlpha + 127u) / 255u);
      }
    }
    // a door whose leaves are layers, one shown at a time by its clips' bone visibility: las_10's tower doors
    // hold a first leaf Gold/Plate (the forward, see-through look: its disappear clip shows it alone),
    // a third leaf of deferred Gold/Plate (the solid look: its appear clip) and their Unavailable twins (2, 4). With no clip
    // resting the record all four drew over each other, and faded at 153 the stack read as a dark solid door. The
    // GameCube part see-through: the see-through layer; else the solid one. Locked (every tower door while seq <= STG8_04,
    // GameCube step 388): the Unavailable pair of clips, the barred plate. The only remake model with these layers (every
    // mobj file searched). $TTYD_REMAKE_DOORLAYERS=0: all (old way)
    static const bool doorLayersOff = envOff("TTYD_REMAKE_DOORLAYERS");
    if (!doorLayersOff && d.model.find(rtNameOf("#h4e3c9d9cb61e7efb")) != std::string::npos) {
      const bool locked = swStoryPeek() <= 388;
      const char* layName = locked ? (faded ? "#h31c2bbba1500d67b" : "#h1c9ec6252859eb3f")
                                   : (faded ? "#hed8526c5161fedab" : "#h5a0de628554ddb2f");
      if (const Anim* lay = animNamed(*m, layName); lay != nullptr) {
        for (const auto& vb : lay->visBase) {
          if (size_t(vb.first) < pose.vis.size()) {
            pose.vis[size_t(vb.first)] = vb.second;
          }
        }
      }
    }
    // the house Mario is inside (the GameCube's town is blended black): its front ("Outside") left out, its inside
    // drawn at its own light, not the town's black
    // Left out too (r67 pilot nok_01 d1/d2: the whole front drew over the room): the front itself, "Unfold" (its
    // walls, windows), which the remake folds away. houseUnfoldMode 1: what of it stands high and lies flat after
    // the unfold (nok_01's second house's top wall, swung back over the room at the roof's height: a lid between the camera
    // and the room); the lower wall laid on the ground in front stays. Mode 2 ("hide"): all of it, as the GameCube
    // hides its front. Mode 0: neither (the old way). Another spelling (gor_02 HouseSNL) counts as "Outside".
    bool inside = false;
    if (!inHouse && houseRecord(d.record)) {
      // (the house he's going into or out of: its front at its own light while the GameCube's wall fades)
      if (const char* nearSt = houseNear(); nearSt != nullptr && d.record.size() > std::strlen(nearSt) + 1 &&
                                            d.record.compare(d.record.size() - std::strlen(nearSt) - 1,
                                                             std::string::npos, "_" + std::string(nearSt)) == 0) {
        o.post = GXColor{0xFF, 0xFF, 0xFF, sRoomTint.a};
      }
    }
    // the records of the house Mario is inside (its group, drawn with it: noUnfoldInside) take its light too: at the
    // town's black blend gor_03's Pianta Parlor drew its slot machines, palm, Pianta doll and Game Boy as black
    // silhouettes (albedo x 0). $TTYD_REMAKE_HOUSEGROUPLIT=0: the town's blend over them (the old look)
    static const bool groupLit = !envOff("TTYD_REMAKE_HOUSEGROUPLIT");
    if (groupLit && !inHouse && inSt != nullptr && d.group.size() > std::strlen(inSt) + 1 &&
        d.group.compare(d.group.size() - std::strlen(inSt) - 1, std::string::npos, "_" + std::string(inSt)) == 0) {
      o.post = GXColor{0xFF, 0xFF, 0xFF, 0xFF};
      static std::set<std::string> said;
      if (said.insert(sRoomName + "/" + d.record).second) {
        RLOG("house group lit %s %s (inside %s)", sRoomName.c_str(), RK(d.record), RK(d.group));
      }
    }
    if (inHouse) {
      inside = true;
      o.post = GXColor{0xFF, 0xFF, 0xFF, 0xFF};
      const size_t nb = m->bones.size();
      const int mode = houseUnfoldMode();
      auto lowerName = [](std::string s) {
        for (char& ch : s) {
          ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
        }
        return s;
      };
      std::vector<int> gone; // the subtrees left out
      int unfold = -1;
      for (size_t b = 0; b < nb; b++) {
        const std::string n = lowerName(m->bones[b].name);
        if (n == "outside") {
          gone.push_back(int(b));
        } else if (n == "unfold" && unfold < 0) {
          unfold = int(b);
        }
      }
      if (unfold >= 0 && mode == 2) {
        gone.push_back(unfold);
      } else if (unfold >= 0 && mode == 1 && world.size() >= nb) {
        const float h0 = m->bbMin[1], h = m->bbMax[1] - m->bbMin[1];
        for (size_t b = 0; b < nb; b++) {
          if (m->bones[b].parent != unfold) {
            continue;
          }
          const auto& w = world[b];
          const float len = std::sqrt(w[1] * w[1] + w[5] * w[5] + w[9] * w[9]);
          const bool flat = len > 1e-4f && std::fabs(w[5] / len) < 0.5f;
          // (pik_04 d1, render #13c: the first house's front walls stand upright after the unfold, a slab between the camera
          // and the room; the remake hides the whole front for the inside, as the GameCube does, so an upright
          // its front wall bones go too. $TTYD_REMAKE_HOUSEFRONTWALL=0: as before)
          static const bool frontWall = !envOff("TTYD_REMAKE_HOUSEFRONTWALL");
          const bool uprightFront = frontWall && !flat && rtNamePrefixIs(m->bones[b].name.c_str(), "#p958012ede63f1d0c", 9);
          if ((flat && w[7] > h0 + 0.4f * h) || uprightFront) {
            gone.push_back(int(b));
            static std::set<std::string> said;
            if (said.insert(sRoomName + "/" + d.record + "/" + m->bones[b].name).second) {
              RLOG("house unfold %s %s: %s lies over the room (at %.1f of %.1f..%.1f), left out", sRoomName.c_str(),
                   d.record.c_str(), m->bones[b].name.c_str(), w[7], h0, h0 + h);
            }
          }
        }
      }
      if (!gone.empty()) {
        if (fade.empty()) {
          fade.assign(nb, 0xFF);
        }
        for (size_t b = 0; b < nb; b++) {
          for (int up = int(b); up >= 0; up = m->bones[size_t(up)].parent) {
            if (std::find(gone.begin(), gone.end(), up) != gone.end()) {
              fade[b] = 0;
              break;
            }
          }
        }
      }
    }
    if (inside && !faded && !fade.empty()) {
      o.fade = &fade; // (pass 0 alone: the front's bones left out, no see-through pass)
      o.fadePass = 0;
      drawModel(*m, pose, world, place, o, view);
    } else if (faded) {
      // a door on a see-through kept part: its other bones now, its see-through leaves after the room's objects
      o.fade = &fade;
      o.fadePass = 0;
      drawModel(*m, pose, world, place, o, view);
      FadeDraw fd{m, pose, world, {}, o, fade};
      PSMTXCopy(place, fd.place);
      sFadeDraws.push_back(std::move(fd));
    } else {
      drawModel(*m, pose, world, place, o, view);
    }
    if (taudit::on()) {
      std::string vis;
      for (bool b : pose.vis) {
        vis += b ? '1' : '0';
      }
      for (int t : pose.texOverride) {
        vis += "," + std::to_string(t);
      }
      for (int t : pose.bakeOverride) {
        vis += "," + std::to_string(t);
      }
      vis += pose.anim != nullptr ? "@" + pose.anim->name : std::string("@-");
      taudit::drawNow.insert("rec:" + d.record + ":" + vis);
    }
    sDrawVariant.clear();
    sDrawRecord.clear();
    // (a parent other records hang on: its locator bones' world as drawn, for attachPlace next time round)
    if (!sAttachWant.empty()) {
      for (size_t b = 0; b < m->bones.size() && b < world.size(); b++) {
        const std::string key = d.record + "@" + m->bones[b].name;
        if (sAttachWant.count(key) != 0) {
          Mtx bw, at;
          std::memcpy(bw, world[b].data(), sizeof(Mtx));
          PSMTXConcat(place, bw, at);
          std::memcpy(sAttachAt[key].data(), at, sizeof(Mtx));
          if (!sFxPending.empty()) {
            fxAttachPlace(key, at);
          }
        }
      }
      if (sAttachWant.count(d.record + "@") != 0) {
        std::memcpy(sAttachAt[d.record + "@"].data(), place, sizeof(Mtx));
        if (!sFxPending.empty()) {
          fxAttachPlace(d.record + "@", place);
        }
      }
    }
  }
}

// the see-through door leaves disposDraw put off: blended at their parts' alpha, depth tested, not written
void fadeDrawsFlush(Mtx view) {
  for (FadeDraw& fd : sFadeDraws) {
    fd.o.fade = &fd.fade;
    fd.o.fadePass = 1;
    fd.o.post.a = 0xFE; // (forces the post stage, which carries the alpha)
    drawModel(*fd.m, fd.pose, fd.world, fd.place, fd.o, view);
  }
  sFadeDraws.clear();
}

// ------------------------------------------------------------------- dispos grass (shared item 6) ---
// The remake fills its grass at run time: a room holds boxes ("GrassDispos_<kind>", the grass box material, no
// textures) and its tuft table lists the tuft models (gobj/.../Gobj_<kind>); where the remake puts each tuft isn't in
// the files. So the boxes are filled here: a jittered grid over each box, each tuft dropped onto the room's own
// floor below it and kept only where that floor is ground (a material named *Grass*, *Weed*, *Ground*, *Lawn*,
// *Moss*, *Leaf* or *Soil*), a fixed seed per room, a random turn. $TTYD_REMAKE_GRASS="spacing cap" (default "4 500"; "0" off).
struct Tuft {
  int kind = 0; // into sTuftModels
  float pos[3]{};
  float yaw = 0, scale = 1;
};
std::vector<Tuft> sTufts;
std::vector<std::pair<std::string, std::string>> sTuftModels; // model path, texture sets (modelFor each frame:
                                                             // a model is freed when no room asks for it)

void grassLoad(const std::string& room) {
  sTufts.clear();
  sTuftModels.clear();
  if (!sRoomModel) {
    return;
  }
  // on by default since r60_r3dcaps3 G1 (green once the (179,0,0) mask colour was dropped); "0" turns it off
  float spacing = 4.0f, cap = 500.0f;
  if (const char* e = envGet("TTYD_REMAKE_GRASS"); e != nullptr) {
    std::sscanf(e, "%f %f", &spacing, &cap);
  }
  if (!(spacing > 0.5f) || cap < 1.0f) {
    return;
  }
  Model& rm = *sRoomModel;
  auto xf = [&](int bone, const float* p, float* out) {
    if (bone < 0 || size_t(bone) >= sRoomWorld.size()) {
      std::memcpy(out, p, 3 * sizeof(float));
      return;
    }
    const auto& w = sRoomWorld[size_t(bone)];
    for (int i = 0; i < 3; i++) {
      out[i] = w[size_t(i * 4)] * p[0] + w[size_t(i * 4 + 1)] * p[1] + w[size_t(i * 4 + 2)] * p[2] + w[size_t(i * 4 + 3)];
    }
  };
  // the floors: every upward-facing triangle of the room (in its units), bucketed on a grid over x/z
  struct Tri {
    float a[3], b[3], c[3];
    bool grass;
  };
  std::vector<Tri> tris;
  for (const Shape& s : rm.shapes) {
    const Material& mt = rm.mats[size_t(s.mat)];
    if (mt.sky || rtNameEq("#h14d1815f3662d05b", mt.name.c_str()) || s.pos.empty() || s.skin >= 2) {
      continue;
    }
    bool grass = false; // ground a tuft may stand on (not roads, water, stone or wood)
    for (const char* k : {"Grass", "Weed", "Ground", "Lawn", "#h37a6f6aec56f1653", "Leaf", "#h8ad0f424f236fa22"}) {
      grass = grass || mt.name.find(rtNameOf(k)) != std::string::npos;
    }
    for (size_t i = 0; i + 2 < s.idx.size(); i += 3) {
      Tri t;
      xf(s.bone, &s.pos[size_t(s.idx[i]) * 3], t.a);
      xf(s.bone, &s.pos[size_t(s.idx[i + 1]) * 3], t.b);
      xf(s.bone, &s.pos[size_t(s.idx[i + 2]) * 3], t.c);
      const float ux = t.b[0] - t.a[0], uy = t.b[1] - t.a[1], uz = t.b[2] - t.a[2];
      const float vx = t.c[0] - t.a[0], vy = t.c[1] - t.a[1], vz = t.c[2] - t.a[2];
      const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
      const float n = std::sqrt(nx * nx + ny * ny + nz * nz);
      if (n <= 1e-6f || std::fabs(ny) / n < 0.6f) {
        continue; // walls and slivers (either winding: up or down facing both count as a floor's plane)
      }
      t.grass = grass;
      tris.push_back(t);
    }
  }
  const float cell = 4.0f;
  std::unordered_map<int64_t, std::vector<uint32_t>> grid;
  auto key = [&](int gx, int gz) { return (int64_t(gx) << 32) ^ int64_t(uint32_t(gz)); };
  for (uint32_t i = 0; i < tris.size(); i++) {
    const Tri& t = tris[i];
    const int x0 = int(std::floor(std::min({t.a[0], t.b[0], t.c[0]}) / cell));
    const int x1 = int(std::floor(std::max({t.a[0], t.b[0], t.c[0]}) / cell));
    const int z0 = int(std::floor(std::min({t.a[2], t.b[2], t.c[2]}) / cell));
    const int z1 = int(std::floor(std::max({t.a[2], t.b[2], t.c[2]}) / cell));
    if ((x1 - x0) * (z1 - z0) > 4096) {
      continue; // a huge floor (a backdrop plane): not where grass stands
    }
    for (int gx = x0; gx <= x1; gx++) {
      for (int gz = z0; gz <= z1; gz++) {
        grid[key(gx, gz)].push_back(i);
      }
    }
  }
  // the highest floor at (x, z) between lo and hi; its grass flag
  auto floorAt = [&](float x, float z, float lo, float hi, float& y, bool& grass) {
    const auto it = grid.find(key(int(std::floor(x / cell)), int(std::floor(z / cell))));
    if (it == grid.end()) {
      return false;
    }
    bool found = false;
    for (uint32_t i : it->second) {
      const Tri& t = tris[i];
      const float d = (t.b[2] - t.c[2]) * (t.a[0] - t.c[0]) + (t.c[0] - t.b[0]) * (t.a[2] - t.c[2]);
      if (std::fabs(d) < 1e-9f) {
        continue;
      }
      const float l1 = ((t.b[2] - t.c[2]) * (x - t.c[0]) + (t.c[0] - t.b[0]) * (z - t.c[2])) / d;
      const float l2 = ((t.c[2] - t.a[2]) * (x - t.c[0]) + (t.a[0] - t.c[0]) * (z - t.c[2])) / d;
      const float l3 = 1.0f - l1 - l2;
      if (l1 < 0 || l2 < 0 || l3 < 0) {
        continue;
      }
      const float h = l1 * t.a[1] + l2 * t.b[1] + l3 * t.c[1];
      if (h < lo || h > hi || (found && h <= y)) {
        continue;
      }
      y = h;
      grass = t.grass;
      found = true;
    }
    return found;
  };
  const std::string& rt = root();
  const std::string area = room.substr(0, room.find('_'));
  uint32_t seed = rset::crc(room.c_str()) | 1u;
  auto rnd = [&]() {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return float(seed & 0xFFFFFF) / float(0x1000000);
  };
  int boxes = 0;
  for (const Shape& s : rm.shapes) {
    if (!rtNameEq("#h14d1815f3662d05b", rm.mats[size_t(s.mat)].name.c_str()) || s.name.rfind("GrassDispos_", 0) != 0) {
      continue;
    }
    std::string kind = s.name.substr(12);
    kind = kind.substr(0, kind.find("__"));
    std::string path;
    // (a box's kind may carry a suffix the model's name hasn't: "GrassF1_1", "<kind>_HL")
    for (std::string k = kind; path.empty() && !k.empty();) {
      for (const std::string dir : {"gobj/" + area + "/", std::string("gobj/Common/"), std::string("gobj/common/")}) {
        std::error_code ec;
        if (path.empty() && fs::exists(fs::path(rt) / (dir + "Gobj_" + k + ".bfres.zst"), ec)) {
          path = dir + "Gobj_" + k;
          kind = k;
        }
      }
      const size_t u = k.rfind('_');
      k = u == std::string::npos ? std::string() : k.substr(0, u);
    }
    if (path.empty()) {
      RLOG("grass: no model for %s", kind.c_str());
      continue;
    }
    // the flowered tufts (A4-A7: petal rings in the key colour) stand only where the GameCube room has its
    // flowers (decoDraw), in an area that has them (the rule: GameCube flowers -> the remake's flowers)
    const bool flowered = rtNameEq("#h83c96b4fe40b8d40", kind.c_str()) || rtNameEq("#h83c96c4fe40b8ef3", kind.c_str()) ||
                          rtNameEq("#h83c96d4fe40b90a6", kind.c_str()) || rtNameEq("#h83c96e4fe40b9259", kind.c_str());
    bool areaFlowers = false;
    for (const DecoKind& k : kDecoKinds) {
      areaFlowers = areaFlowers || area == k.area;
    }
    // ...and the remake fills its own A4-A7 boxes too (hei_00: white and pink flowers among the tufts around the
    // pipe, where the GameCube has none; audit #7, 2026-11-17), so the box fill keeps them, their petals painted the
    // room's GameCube flower colours in turn (a GUESS: the colour isn't in the files).
    // $TTYD_REMAKE_BOXFLOWERS=0: the old rule (flowered tufts only at the GameCube's flowers)
    static const bool boxFlowersOff = [] {
      const char* e = envGet("TTYD_REMAKE_BOXFLOWERS");
      return e != nullptr && e[0] == '0';
    }();
    if (flowered && areaFlowers && boxFlowersOff) {
      continue;
    }
    const std::string texDir = path.substr(0, path.rfind('/') + 1);
    const std::string tex = path + ";" + texDir + "Gobj_" + kind + ";graphics/textures/common/" + area +
                            ";graphics/textures/common/default";
    // the key square painted the atlas's palest green (its top row beside the square; a GUESS: the
    // colour for plain grass isn't in the files), the keyed layer under its green twin; a flowered tuft's key painted
    // a flower colour, its petals drawn last (over the green), one model per colour
    std::vector<std::string> paths;
    if (flowered && areaFlowers) {
      std::vector<uint32_t> cols;
      for (const FlowerColour& f : flowersOf(room).rows) {
        const uint32_t c = uint32_t(f.r) << 16 | uint32_t(f.g) << 8 | f.b;
        if (std::find(cols.begin(), cols.end(), c) == cols.end()) {
          cols.push_back(c);
        }
      }
      if (cols.empty()) {
        cols = {0xFFFFFFu, 0xFFC0EAu}; // (a room with no GameCube flowers: white and pink, as hei_00's remake shows)
      }
      for (uint32_t c : cols) {
        char k[16];
        std::snprintf(k, sizeof(k), "#%06XF", unsigned(c));
        paths.push_back(path + k);
      }
    } else {
      paths.push_back(kind.rfind("Grass", 0) == 0 ? path + "#CBFDC0" : path);
    }
    Model* m = modelFor(paths[0], tex.c_str(), true);
    if (m == nullptr) {
      continue;
    }
    boxes++;
    const int firstKind = int(sTuftModels.size());
    for (const std::string& p : paths) {
      sTuftModels.emplace_back(p, tex);
    }
    // the box in the room's units (its corners through its bone)
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (int c = 0; c < 8; c++) {
      const float p[3] = {(c & 1) ? s.hi[0] : s.lo[0], (c & 2) ? s.hi[1] : s.lo[1], (c & 4) ? s.hi[2] : s.lo[2]};
      float w[3];
      xf(s.bone, p, w);
      for (int k = 0; k < 3; k++) {
        lo[k] = std::min(lo[k], w[k]);
        hi[k] = std::max(hi[k], w[k]);
      }
    }
    // the tall kinds (A3-A7, wheat: 2.3 units, Mario's height) as sparse accents among the short ones, and
    // smaller: every kind's box covers the same meadow, so an even fill drew a field of tall clumps (a guess until
    // the remake's own placement is found)
    const bool tall = m->bbMax[1] - m->bbMin[1] > 1.5f;
    const float sp = tall ? spacing * 2.0f : spacing;
    for (float x = lo[0] + sp * 0.5f; x < hi[0]; x += sp) {
      for (float z = lo[2] + sp * 0.5f; z < hi[2]; z += sp) {
        Tuft t;
        t.kind = firstKind + int(rnd() * float(paths.size())) % int(paths.size());
        t.pos[0] = x + (rnd() - 0.5f) * sp;
        t.pos[2] = z + (rnd() - 0.5f) * sp;
        bool grass = false;
        if (!floorAt(t.pos[0], t.pos[2], lo[1] - 1.0f, hi[1] + 1.0f, t.pos[1], grass) || !grass) {
          continue;
        }
        t.yaw = rnd() * 6.2831853f;
        t.scale = tall ? 0.5f + rnd() * 0.3f : 0.8f + rnd() * 0.4f;
        sTufts.push_back(t);
      }
    }
  }
  // more than the cap: an even thinning (the same every visit)
  if (float(sTufts.size()) > cap) {
    std::vector<Tuft> kept;
    const float step = float(sTufts.size()) / cap;
    for (float f = 0; size_t(f) < sTufts.size() && float(kept.size()) < cap; f += step) {
      kept.push_back(sTufts[size_t(f)]);
    }
    sTufts.swap(kept);
  }
  if (boxes > 0) {
    RLOG("grass: %s, %d boxes, %zu tufts", room.c_str(), boxes, sTufts.size());
  }
}

void grassDraw(Mtx room, Mtx view) {
  if (sTufts.empty()) {
    return;
  }
  // one pose a model a frame (their idle sway together)
  static std::vector<std::pair<Pose, std::vector<std::array<float, 12>>>> poses;
  std::vector<Model*> models(sTuftModels.size());
  poses.resize(sTuftModels.size());
  for (size_t k = 0; k < sTuftModels.size(); k++) {
    models[k] = modelFor(sTuftModels[k].first, sTuftModels[k].second.c_str(), true);
    if (models[k] != nullptr) {
      float fr = 0;
      const Anim* idle = idleAnim(*models[k], fr);
      poseEval(*models[k], idle, fr, poses[k].first, poses[k].second);
    }
  }
  DrawOpts o;
  o.lit = !envOn("TTYD_REMAKE_UNLIT");
  o.cull = true;
  o.object = true;
  o.noCast = true;
  o.post = sRoomTint;
  for (const Tuft& t : sTufts) {
    Model* m = models[size_t(t.kind)];
    if (m == nullptr) {
      continue;
    }
    const float s3[3] = {t.scale, t.scale, t.scale}, r3[3] = {0, t.yaw, 0};
    Mtx local, place;
    eulerMtx(s3, r3, t.pos, local);
    PSMTXConcat(room, local, place);
    drawModel(*m, poses[size_t(t.kind)].first, poses[size_t(t.kind)].second, place, o, view);
  }
}

float roomScale() {
  float s = sRoom->scale;
  if (const char* e = envGet("TTYD_REMAKE_MAP_FIT"); e != nullptr) {
    std::sscanf(e, "%f", &s);
  }
  return s;
}

// the remake set's fog (FogOn), laid over the fog the caller set (remake_3d_pc.c remakeGcFog): its start and end in
// the remake's units, times the room's scale; the camera's near and far from the projection. The room and every
// remake model drawn over it take it alike (lighting #9: the models drew with whatever fog the last GameCube draw had
// left set, since the GameCube sets it per model in the draw the remake replaces). An added fog (/expfog/blend 0:
// gor_10/12, dou_05/10, gon_10, muj_04) can't be GX's (a blend toward its colour: gor_12's (.02 0 .008) blacked
// the town and the sky), so it is left as a room with no fog here. $TTYD_REMAKE_FOGREAL=0:
// every fog laid over, as before
bool fogReal() {
  static const bool on = !envOff("TTYD_REMAKE_FOGREAL");
  return on;
}
// The remake measures its fog from its own eye. Where the frame is narrower than 16:9 the remake road's eye is moved
// back to show the remake's width (remake_cam_follow_pc.c): the fog is measured from the remake's eye still,
// or the room sinks into it by the move (jon_06's black fog, 45..75 remake units, took the whole of Bonetail's floor
// at 4:3). In the view (GameCube units): the remake's eye, or 0 (the view's own). $TTYD_REMAKE_FOGEYE=0: from the
// view's eye, as before
bool fogEyeView(const float* view, float out[3]) {
  out[0] = out[1] = out[2] = 0.0f;
  static const bool off = envOff("TTYD_REMAKE_FOGEYE");
  float e[3];
  if (off || view == nullptr || !portRemakeRoadFogEye(e)) {
    return false;
  }
  Mtx v;
  std::memcpy(v, view, sizeof(Mtx));
  Vec w = {e[0], e[1], e[2]}, ve;
  PSMTXMultVec(v, &w, &ve);
  out[0] = ve.x, out[1] = ve.y, out[2] = ve.z;
  return true;
}
float sFogEyeAhead = 0.0f; // GX's fog: how far the remake's eye stands ahead of the view's (GameCube units), or 0
void lookFog() {
  if (!sLook.fog || sRoom == nullptr || envOn("TTYD_REMAKE_NOFOG") || (!sLook.fogLaid && fogReal())) {
    return;
  }
  float pr[7] = {};
  GXGetProjectionv(pr);
  const float a = pr[5], b = pr[6]; // -n/(f-n), -fn/(f-n)
  if (pr[0] == 0.0f && a != 0.0f && a != -1.0f) {
    const float far = b / a, near = a * far / (a - 1.0f);
    const float k = roomScale();
    auto ch = [](float x) { return uint8_t(std::clamp(int(x * 255.0f + 0.5f), 0, 255)); };
    // (GX's fog runs on the view's depth: the remake's eye's lead along the view added to both ends)
    GXSetFog(GX_FOG_PERSP_LIN, sLook.fogNear * k + sFogEyeAhead, sLook.fogFar * k + sFogEyeAhead, near, far,
             GXColor{ch(sLook.fogRgb[0]), ch(sLook.fogRgb[1]), ch(sLook.fogRgb[2]), 0xFF});
  }
}

bool partNoBlend(const char* part); // (below: a GameCube part the map's blend leaves alone, a house's inside)

void swapsDraw(Mtx view) {
  for (const Placed& pl : sPlaced) {
    if (pl.frame + 1 < sStatFrame) {
      continue; // not drawn by the game lately (hidden by a script)
    }
    const Swap& sw = *pl.swap;
    // a row with no sets of its own takes the shared ones every placed object takes (the area's "Cmn_<area>_*",
    // the gobj set, common/default's edge texture and Cmn_R*G*_DM): with none, a shape whose texture lives there
    // was skipped (hei_00's sun and moon stone faces; aji's curtain partition), and every swap row (88) had none. Keyed by area ("path@area"), as the sets differ.
    // $TTYD_REMAKE_SWAPSETS=0: no sets, as before
    static const bool setsOff = envOff("TTYD_REMAKE_SWAPSETS");
    Model* m = nullptr;
    if ((sw.tex == nullptr || sw.tex[0] == '\0') && !setsOff) {
      const std::string area = sRoomName.substr(0, sRoomName.find('_'));
      const std::string sets =
          "graphics/textures/common/" + area + ";graphics/textures/gobj;graphics/textures/common/default";
      m = modelFor(std::string(sw.model) + "@" + area, sets.c_str(), true);
    } else {
      m = modelFor(sw.model, sw.tex, true);
    }
    if (m == nullptr) {
      continue;
    }
    static Pose pose;
    static std::vector<std::array<float, 12>> world;
    float fr = 0;
    const Anim* idle = idleAnim(*m, fr);
    const Anim* rest[2] = {nullptr, nullptr};
    const int nRest = restOverlays(*m, idle, sw.part != nullptr ? sw.part : "", std::string(), rest);
    poseEval(*m, idle, fr, pose, world, rest, nRest);
    Mtx place, t;
    std::memcpy(place, pl.at.data(), sizeof(Mtx));
    PSMTXRotRad(t, 'y', sw.rotY * 3.14159265f / 180.0f);
    PSMTXConcat(place, t, place);
    const float k = roomScale() * (sw.scale > 0.0f ? sw.scale : 1.0f);
    PSMTXScale(t, k, k, k);
    PSMTXConcat(place, t, place);
    DrawOpts o;
    o.lit = !envOn("TTYD_REMAKE_UNLIT"); // (unlit too, for the diagnosis rows: placed objects were always lit)
    o.cull = true;
    o.object = true;
    o.post = sRoomTint; // (the room's scripted darkness over its placed objects too, as over the room)
    if (partNoBlend(sw.part)) {
      o.post = GXColor{0xFF, 0xFF, 0xFF, sRoomTint.a}; // (a house's inside part: the town's blend leaves it lit)
    }
    if (taudit::on() && sw.part != nullptr) {
      taudit::drawNow.insert(std::string("swap:") + sw.part);
    }
    drawModel(*m, pose, world, place, o, view);
  }
}

void decoDraw(Mtx view) {
  static const bool off = [] {
    const char* e = envGet("TTYD_REMAKE_FLOWERS");
    return e != nullptr && e[0] == '0';
  }();
  if (off || sDecos.empty()) {
    return;
  }
  for (const auto& [part, d] : sDecos) {
    if (d.frame + 1 < sStatFrame) {
      continue; // (not drawn by the game lately)
    }
    const uint32_t h = rset::crc(part.c_str());
    // its colour: the GameCube flower's (its row read from the disc: flowersOf)
    const uint8_t rgb[3] = {d.colour->r, d.colour->g, d.colour->b};
    const char* base = d.kind->models[(h >> 4) % 4];
    char path[160];
    std::snprintf(path, sizeof(path), "%s#%02X%02X%02XF", base, rgb[0], rgb[1], rgb[2]);
    const std::string area = sRoomName.substr(0, sRoomName.find('_'));
    const std::string tex = std::string(base) + ";graphics/textures/common/" + area + ";graphics/textures/common/default";
    Model* m = modelFor(path, tex.c_str(), true);
    if (m == nullptr) {
      continue;
    }
    static Pose pose;
    static std::vector<std::array<float, 12>> world;
    float fr = 0;
    const Anim* idle = idleAnim(*m, fr);
    poseEval(*m, idle, fr, pose, world);
    // the tuft's foot: its bounds' bottom middle
    const Vec mc = {(m->bbMin[0] + m->bbMax[0]) * 0.5f, m->bbMin[1], (m->bbMin[2] + m->bbMax[2]) * 0.5f};
    Mtx place, t;
    PSMTXTrans(place, d.pos[0], d.pos[1], d.pos[2]);
    PSMTXRotRad(t, 'y', float(h >> 8 & 0xFFFF) / 65535.0f * 6.2831853f);
    PSMTXConcat(place, t, place);
    const float k = roomScale() * d.kind->scale;
    PSMTXScale(t, k, k, k);
    PSMTXConcat(place, t, place);
    PSMTXTrans(t, -mc.x, -mc.y, -mc.z);
    PSMTXConcat(place, t, place);
    DrawOpts o;
    o.lit = !envOn("TTYD_REMAKE_UNLIT");
    o.cull = true;
    o.object = true;
    o.post = sRoomTint;
    drawModel(*m, pose, world, place, o, view);
  }
}

// $TTYD_REMAKE_LATEFADE=0: the see-through door leaves draw inside the room's own pass (before the characters, who
// then drew over them at full strength: r60_seedoor jin_04), not in the late translucent pass
bool lateFadeOff() {
  static const bool off = [] {
    const char* e = envGet("TTYD_REMAKE_LATEFADE");
    return e != nullptr && e[0] == '0';
  }();
  return off;
}

// the remake's fog over the room's own (the late see-through pass): lookFog's
void roomFog() { lookFog(); }

// ------------------------------------------------------------ a house's inside, lit while the town is black ---
// evt_door's house_in fades the GameCube map's blend colour to black (alpha 0) and flags the house's inside groups
// MAPOBJ_FLAG_NO_BLEND and NO_BLEND2 (mapdrv.h 0x800/0x1000), which the blend then leaves alone: the town goes, the
// inside stays lit. The remake's room bones that follow such a part (aaa_00's Remain follows S_naka: Mario's house is
// in the room's own model, not a house record) and the remake models swapped for one draw without the blend too; with
// it, Mario's house drew all black inside. $TTYD_REMAKE_NOBLENDPARTS=0 tints them as before.
bool partNoBlend(const char* part) {
  static const bool off = [] {
    const char* e = envGet("TTYD_REMAKE_NOBLENDPARTS");
    return e != nullptr && e[0] == '0';
  }();
  if (off || part == nullptr || part[0] == '\0') {
    return false;
  }
  const void* obj = mapGetMapObj(part);
  return obj != nullptr && (*static_cast<const uint32_t*>(obj) & 0x800u) != 0;
}

// the blend over a part the GameCube flags NO_BLEND: none (its alpha kept for the see-through passes)
GXColor noBlendPost(GXColor post) { return GXColor{0xFF, 0xFF, 0xFF, post.a}; }

bool tintIsWhite() { return sRoomTint.r == 0xFF && sRoomTint.g == 0xFF && sRoomTint.b == 0xFF; }

std::vector<uint8_t> sNoBlendBone; // per room bone: 1 when it or a bone above it follows a NO_BLEND part; empty: none

// this frame's sNoBlendBone (after hideApply): only while the map is tinted
void noBlendBones() {
  sNoBlendBone.clear();
  if (tintIsWhite() || sHideLinks.empty()) {
    return;
  }
  const size_t nb = sRoomModel->bones.size();
  std::vector<uint8_t> mark;
  for (const auto& [part, b] : sHideLinks) {
    if (part.empty() || part[0] == '!' || size_t(b) >= nb || !partNoBlend(part.c_str())) {
      continue;
    }
    if (mark.empty()) {
      mark.assign(nb, 0);
    }
    mark[size_t(b)] = 1;
  }
  if (mark.empty()) {
    return;
  }
  for (size_t i = 0; i < nb; i++) {
    for (int up = sRoomModel->bones[i].parent; up >= 0 && !mark[i]; up = sRoomModel->bones[size_t(up)].parent) {
      mark[i] = mark[size_t(up)];
    }
  }
  static std::string logged;
  if (logged != sRoomName) {
    logged = sRoomName;
    RLOG("noblend %s: %zu bones follow NO_BLEND parts (drawn without the map's blend)", sRoomName.c_str(),
         size_t(std::count(mark.begin(), mark.end(), uint8_t(1))));
  }
  sNoBlendBone.swap(mark);
}

// the room's model with o: the bones that follow NO_BLEND parts in a second draw without the map's blend
void roomModelDraw(Mtx place, const DrawOpts& o, Mtx view) {
  if (sNoBlendBone.size() != sRoomPose.vis.size()) {
    drawModel(*sRoomModel, sRoomPose, sRoomWorld, place, o, view);
    return;
  }
  const std::vector<bool> vis = sRoomPose.vis;
  for (size_t i = 0; i < vis.size(); i++) {
    sRoomPose.vis[i] = vis[i] && !sNoBlendBone[i];
  }
  drawModel(*sRoomModel, sRoomPose, sRoomWorld, place, o, view);
  for (size_t i = 0; i < vis.size(); i++) {
    sRoomPose.vis[i] = vis[i] && sNoBlendBone[i];
  }
  DrawOpts lit = o;
  lit.post = noBlendPost(o.post);
  drawModel(*sRoomModel, sRoomPose, sRoomWorld, place, lit, view);
  sRoomPose.vis = vis;
}

// the room's baked maps for its light state: the remake's room material animations "C<n>_<state>" (rsh_00..07:
// a clip per light state; tou_03's standard one) swap each material's baked map (_m0) to that state's
// bake; never played, the evening and night trains drew noon's bake. The state is the one the game asks for
// (sMatState; none: "noon", else "standard"). Rooms whose states are bare "C1"/"C2" (aaa_00's lamp, aji's alarm) keep
// the material's own map. $TTYD_REMAKE_STATEBAKE=0: the material's own map always (the old way)
void roomBakeState() {
  static const bool off = envOff("TTYD_REMAKE_STATEBAKE");
  const Model& m = *sRoomModel;
  sRoomPose.bakeOverride.assign(m.mats.size(), -1);
  sRoomPose.bakeFrom.assign(m.mats.size(), nullptr);
  if (off) {
    return;
  }
  const Anim* a = nullptr;
  // (the room script's own clip for the room first: nodeStatesApply's sRoomClip; its albedo patterns too)
  for (const Anim& an : m.anims) {
    a = a == nullptr && !sRoomClip.empty() && an.name == sRoomClip ? &an : a;
  }
  if (a != nullptr) {
    sRoomPose.texOverride.assign(m.mats.size(), -1);
    sRoomPose.texFrom.assign(m.mats.size(), nullptr);
    for (const TexPat& tp : a->pats) {
      if (tp.slot == 0 && tp.mat >= 0 && size_t(tp.mat) < m.mats.size()) {
        sRoomPose.texOverride[size_t(tp.mat)] = tp.hasCurve ? int(tp.curve.eval(0.0f)) : tp.constIdx;
        sRoomPose.texFrom[size_t(tp.mat)] = a;
      }
    }
  }
  for (const std::string& st : {sMatState.empty() ? std::string("noon") : sMatState, std::string("standard")}) {
    for (const Anim& an : m.anims) {
      const size_t u = an.name.find('_');
      if (a == nullptr && !an.pats.empty() && an.name[0] == 'C' && u != std::string::npos &&
          an.name.compare(u + 1, std::string::npos, st) == 0) {
        a = &an;
      }
    }
  }
  if (a == nullptr) {
    return;
  }
  for (const TexPat& tp : a->pats) {
    if (tp.slot == 1 && tp.mat >= 0 && size_t(tp.mat) < m.mats.size()) {
      sRoomPose.bakeOverride[size_t(tp.mat)] = tp.hasCurve ? int(tp.curve.eval(0.0f)) : tp.constIdx;
      sRoomPose.bakeFrom[size_t(tp.mat)] = a;
    }
  }
}

void roomDraw(Mtx view) {
  if (!sRoomModel || sRoom == nullptr) {
    return;
  }
  sFadeDraws.clear(); // (a late pass that didn't run last frame)
  sRoomFadeLate = false;
  const auto t0 = std::chrono::steady_clock::now();
  Mtx place, t;
  float s = sRoom->scale;
  if (const char* e = envGet("TTYD_REMAKE_MAP_FIT"); e != nullptr) { // tests: "scale tx ty tz roty"
    float a[5] = {s, sRoom->tx, sRoom->ty, sRoom->tz, sRoom->rotY};
    std::sscanf(e, "%f %f %f %f %f", &a[0], &a[1], &a[2], &a[3], &a[4]);
    PSMTXTrans(place, a[1], a[2], a[3]);
    PSMTXRotRad(t, 'y', a[4] * 3.14159265f / 180.0f);
    PSMTXConcat(place, t, place);
    PSMTXScale(t, a[0], a[0], a[0]);
    PSMTXConcat(place, t, place);
  } else {
    PSMTXTrans(place, sRoom->tx, sRoom->ty, sRoom->tz);
    PSMTXRotRad(t, 'y', sRoom->rotY * 3.14159265f / 180.0f);
    PSMTXConcat(place, t, place);
    PSMTXScale(t, s, s, s);
    PSMTXConcat(place, t, place);
  }
  DrawOpts o;
  o.lit = !envOn("TTYD_REMAKE_UNLIT");
  o.cull = true;
  hideApply(view, place);
  noBlendBones();
  roomBakeState();
  Mtx place0; // (without a followed part's sway: the placed doors' follow takes their GameCube parts' as they are)
  PSMTXCopy(place, place0);
  PSMTXCopy(place0, sClaimRoom0); // (the claimed records' boxes: portRemake3dRoomSwap)
  sClaimRoom0Ok = true;
  if (sRootBaseOk) {
    // the followed GameCube part's motion since it was first seen, over the room
    Mtx inv, d;
    if (PSMTXInverse(sRootBase, inv)) {
      PSMTXConcat(sRootNow, inv, d);
      PSMTXConcat(d, place, place);
    }
  }
  sweepMove(place, place0); // (the sweep's room pieces follow their GameCube parts)
  o.post = sRoomTint;
  // (the fog from the remake's own eye: its lead along the view, GameCube units, added to both of GX's fog ends.
  // Nothing set it after the forward path took over the room's light, and jon_06's black fog took Mario at 4:3)
  {
    float eye[3];
    sFogEyeAhead = fogEyeView(&view[0][0], eye) ? std::max(-eye[2], 0.0f) : 0.0f;
  }
  lookFog(); // (the caller set the map's and turns it off after)
  sToRemakeOk = PSMTXInverse(place, sToRemake) != 0;
  // (the lamp scene from when it was loaded, at the remake's 30 frames a second: one-shots play on entering)
  rlamp::place(place, roomScale(), float(sStatFrame - sLightFrame0) * 0.5f);
  const bool fades = !sBoneFade.empty();
  if (fades) {
    o.fade = &sBoneFade;
    o.fadePass = 0;
  }
  // the see-through regions the GameCube reported last frame (its see-through pass draws after this room), taken
  // once a frame (portRemake3dFrame): split screen's two views, stereo's two eyes and the in-between frames all
  // draw by the same set
  sRegionNow = sRegionAll;
  // only the ones between the eye and this view's player (the segment from the eye to his middle, the box padded
  // 40): a wall behind him stays as it is (aji_00's and aji_15's back walls dimmed the remake's white pillar
  // lights); no player, none. Split screen's second view: the players it follows (sViewAt), not Mario
  {
    const float ex = -(view[0][0] * view[0][3] + view[1][0] * view[1][3] + view[2][0] * view[2][3]);
    const float ey = -(view[0][1] * view[0][3] + view[1][1] * view[1][3] + view[2][1] * view[2][3]);
    const float ez = -(view[0][2] * view[0][3] + view[1][2] * view[1][3] + view[2][2] * view[2][3]);
    const float a[3] = {ex, ey, ez};
    const float* at = sViewOk ? sViewAt : sMarioAt;
    const float b[3] = {at[0], at[1] + 20.0f, at[2]};
    auto crosses = [&](const RegionBox& r) {
      float t0 = 0.0f, t1 = 1.0f;
      for (int k = 0; k < 3; k++) {
        const float lo = r.lo[k] - 40.0f, hi = r.hi[k] + 40.0f, dk = b[k] - a[k];
        if (std::fabs(dk) < 1e-6f) {
          if (a[k] < lo || a[k] > hi) {
            return false;
          }
          continue;
        }
        float u0 = (lo - a[k]) / dk, u1 = (hi - a[k]) / dk;
        if (u0 > u1) {
          std::swap(u0, u1);
        }
        t0 = std::max(t0, u0);
        t1 = std::min(t1, u1);
        if (t0 > t1) {
          return false;
        }
      }
      return true;
    };
    std::vector<RegionBox> between;
    for (const RegionBox& r : sRegionNow) {
      if ((sViewOk || sMarioOk) && crosses(r)) {
        between.push_back(r);
      }
    }
    sRegionNow.swap(between);
  }
  static const bool regionOff = [] {
    const char* e = envGet("TTYD_REMAKE_REGIONFADE");
    return e != nullptr && e[0] == '0';
  }();
  o.region = !regionOff && !sRegionNow.empty();
  o.regionPass = 0;
  roomModelDraw(place, o, view);
  disposDraw(place, place0, view);
  grassDraw(place, view);
  swapsDraw(view);
  decoDraw(view);
  if (lateFadeOff()) {
    fadeDrawsFlush(view);
  } // (else portRemake3dRoomLate draws them, in the translucent band after the characters, as mapdrv.c puts the
    // GameCube's see-through parts: render mode 2)
  if (fades) {
    // the see-through bones last, over everything the room holds
    o.fadePass = 1;
    o.post.a = 0xFE; // (forces the post stage, which carries the alpha)
    o.region = false;
    if (lateFadeOff()) {
      roomModelDraw(place, o, view);
    } else {
      // in the late translucent pass with the door leaves (portRemake3dRoomLate), after the characters: drawn here,
      // Mario and the NPCs behind a faded wall drew over it at full strength (the same class as the door leaves)
      sRoomFadeLate = true;
      sRoomFadeOpts = o;
      PSMTXCopy(place, sRoomFadePlace);
    }
  }
  if (!regionOff && !sRegionNow.empty()) {
    // then the regions: the opaque shapes they cross, only there, blended at their alpha
    o.fade = nullptr;
    o.fadePass = 0;
    o.region = true;
    o.regionPass = 1;
    roomModelDraw(place, o, view);
  }
  sMapAcc += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
}

// Debug queries on the remake room's drawn mesh in GameCube units ($TTYD_REMAKE_FEETLOG, remake_3d_pc.c): every
// triangle of the room's last drawn placement (skinned shapes, the sky and noDraw materials left out), walked each
// call. f(a, b, c, material, opaque) sees each triangle in GameCube world space.
template <class F> int roomTris(F&& f) {
  if (!sRoomModel || sRoom == nullptr || !sToRemakeOk) {
    return 0;
  }
  Mtx place;
  if (!PSMTXInverse(sToRemake, place)) {
    return 0;
  }
  const Model& m = *sRoomModel;
  for (const Shape& s : m.shapes) {
    if (s.idx.empty() || !s.bi.empty() || size_t(s.bone) >= sRoomWorld.size() ||
        (size_t(s.bone) < sRoomPose.vis.size() && !sRoomPose.vis[size_t(s.bone)]) ||
        m.mats[size_t(s.mat)].noDraw || m.mats[size_t(s.mat)].sky || m.mats[size_t(s.mat)].cover) {
      continue;
    }
    Mtx w, pw;
    std::memcpy(w, sRoomWorld[size_t(s.bone)].data(), sizeof(Mtx));
    PSMTXConcat(place, w, pw);
    auto at = [&](uint32_t i, float* o) {
      const float* q = &s.pos[size_t(i) * 3];
      for (int r = 0; r < 3; r++) {
        o[r] = pw[r][0] * q[0] + pw[r][1] * q[1] + pw[r][2] * q[2] + pw[r][3];
      }
    };
    const char* name = m.mats[size_t(s.mat)].name.c_str();
    const bool opaque = m.mats[size_t(s.mat)].blend == kOpaque;
    for (size_t t = 0; t + 2 < s.idx.size(); t += 3) {
      float a[3], b[3], c[3];
      at(s.idx[t], a);
      at(s.idx[t + 1], b);
      at(s.idx[t + 2], c);
      f(a, b, c, name, opaque);
    }
  }
  return 1;
}

// the remake surface straight above or below (x, z) nearest height y, within `range` (1: found). Decal-material
// shapes are skipped: they are projected-decal volumes, not drawn surfaces (dou_02's blue decal read as a floor
// 6.7 over the GameCube's, run m11_q1)
int floorNear(float x, float y, float z, float range, float* floorY, const char** mat) {
  float best = range;
  const char* bestMat = nullptr;
  roomTris([&](const float* a, const float* b, const float* c, const char* name, bool) {
    if (rtNamePrefixIs(name, "#p1ce7ead5cc60216a", 8)) {
      return;
    }
    // (x, z) inside the triangle's xz shadow: barycentric weights
    const float d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
    if (std::fabs(d) < 1e-6f) {
      return; // edge-on (a wall)
    }
    const float l1 = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d;
    const float l2 = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d;
    const float l3 = 1.0f - l1 - l2;
    if (l1 < 0 || l2 < 0 || l3 < 0) {
      return;
    }
    const float h = l1 * a[1] + l2 * b[1] + l3 * c[1];
    if (std::fabs(h - y) < std::fabs(best)) {
      best = h - y;
      bestMat = name;
    }
  });
  if (bestMat == nullptr) {
    return 0;
  }
  *floorY = y + best;
  *mat = bestMat;
  return 1;
}

// the first remake surface on the segment p -> q (Moller-Trumbore; both faces): 1 and its fraction t along the
// segment and material when one is hit
int segmentHit(const float* p, const float* q, float* tHit, const char** mat) {
  const float dir[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
  float best = 1.0f;
  const char* bestMat = nullptr;
  roomTris([&](const float* a, const float* b, const float* c, const char* name, bool opaque) {
    const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    // only what hides him: opaque surfaces that aren't floors (a floor the line grazes near his feet isn't a wall
    // in front; translucent light shafts and glass are seen through)
    const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!opaque || nl <= 0.0f || std::fabs(n[1]) > 0.7f * nl) {
      return;
    }
    const float h[3] = {dir[1] * e2[2] - dir[2] * e2[1], dir[2] * e2[0] - dir[0] * e2[2],
                        dir[0] * e2[1] - dir[1] * e2[0]};
    const float det = e1[0] * h[0] + e1[1] * h[1] + e1[2] * h[2];
    if (std::fabs(det) < 1e-8f) {
      return;
    }
    const float inv = 1.0f / det;
    const float sv[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const float u = inv * (sv[0] * h[0] + sv[1] * h[1] + sv[2] * h[2]);
    if (u < 0.0f || u > 1.0f) {
      return;
    }
    const float qv[3] = {sv[1] * e1[2] - sv[2] * e1[1], sv[2] * e1[0] - sv[0] * e1[2], sv[0] * e1[1] - sv[1] * e1[0]};
    const float v = inv * (dir[0] * qv[0] + dir[1] * qv[1] + dir[2] * qv[2]);
    if (v < 0.0f || u + v > 1.0f) {
      return;
    }
    const float t = inv * (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]);
    if (t > 0.0f && t < best) {
      best = t;
      bestMat = name;
    }
  });
  if (bestMat == nullptr) {
    return 0;
  }
  *tHit = best;
  *mat = bestMat;
  return 1;
}

// ------------------------------------------------------------------- the room's light state (game state) ---
// The remake keeps other lights for some rooms: a set in render_params, probes (map/field/<room>_<state>.probe.*)
// and a lamp scene "..._<state>". Which one the game is in, from the GameCube's scripts (guesses, recorded):
// - rsh_* (Excess Express): the GameCube map's variant: _a day ("noon"; "moamoa" while the Smorgs are on the train,
//   STORY_STG6_47_00..STG6_48, rsh_05_a/rsh_06_a), _b evening (the story's steps 289-294 play on rsh_04_b and
//   rsh_00_b, between day and night), _c night. A state the room lacks falls back to "noon", then the plain room.
// - aji_* (X-Naut Fortress): "red" at STORY_STG7_25_THE_LAST_MAIL, when every fortress map's evt_emergency
//   (aji_17.c) turns the map's blend red; before and after it the blend stays white.
// - las_19/21/23/25 (Palace of Shadow, the riddle-tower passages): "after" from STORY_STG8_06_MOVING_PLANETS, when
//   their scripts show the moved lower floor (only these four have an "after" set: it isn't the Shadow Queen).
// - gor_00 (Rogueport harbour): "ED" at STORY_STG8_END_AFTER_THE_BATTLE (the epilogue on the dock, where the GameCube
//   blends the map (216, 208, 255)); "afterSTG4" from STORY_STG4_END_OFF_TO_THE_KEYS on (the name: after
//   stage 4; a guess on stills unseen). gor_00.c: Flavio's ship S_fune_c lies at the pier 172..229, and from
//   STORY_STG5_58_FAIR_WINDS Cortez's ship S_fune_b docks for good (gor_muj_ship_init, but for the epilogue and the
//   credits); its probe box reaches 40 units further east, over the pier; its set equals gor_00's.
// - aji_17 (TEC's room): "dark" while the GameCube's blend is a grey of 110 or less (its Peach scenes fade the map
//   255 -> 96); the darkness itself stays the GameCube's blend (the probes are normalised per file, so the dark set
//   alone would draw at full brightness). aji_04: "quiz" while the quiz set (GameCube group S_kuizu) is drawn.
// - houses (gor_01's Hotel, Shop, badge shop ... aaa_00's: kHouseStates): while the GameCube's map blend is
//   black (evt_door's house_in fades the town out), the house whose own probe box holds Mario. Probes only (none of
//   them has a set), so mostly the characters' light inside changes. Not handled: gor_04's back set (its probes equal
//   gor_04's), mri_09's lighting set (no trigger found), rsh_03's night close set.
// - tou_03: the Grubba finale's set at STORY_STG3_31_GRUBBAS_PLANS.
// $TTYD_REMAKE_LIGHTSTATE=<state> forces one ("-": none).
std::string sLightSet;   // the set the room's light reads (its remake name or <remake>_<state>)
std::string sLightState; // its state ("" none)
std::string sMatState;   // the state the game asks for, before a missing set falls back (stateHidden())
const Room* sLightRoom = nullptr;
int sLightStory = -1;
int sLightSig = -1; // the other signals the state reads (the blend's kind, the house, a watched part), as one number
// (roomLight's hold: the signal last seen and since when; its log lines this room; the state changes of the last 10 s)
int sSigPending = -1;
unsigned sSigSince = 0;
int sSigLines = 0;
std::vector<unsigned> sStateFlips;

// rooms with house interiors: the remake's probe sets "<room>_<house>" (render_params' names, light3/names.txt)
const char* const kHouseStates[][2] = {
    {"aaa_00", "#hd03f56ed3ff77969"},
    {"bom_01", "#hd2097f950b133d8e"},
    {"bom_02", "#h026ad6e1b9e28fbd HouseBOMWH Shop"},
    {"gor_01", "#h026ad6e1b9e28fbd #h16d85ad456dbf729 #he264b28c613028f0 Shop #hf4c5607057381aac"},
    {"gor_02", "CenterB CenterF #hd2097f950b133d8e HouseBOMB HouseBOMB2 HouseDAL HouseKURF HouseSNL"},
    {"gor_03", "Game #hd2097f950b133d8e #hd2097e950b133bdb MOT MOT_1 Shop"},
    {"muj_01", "#h026ad6e1b9e28fbd Shop"},
    {"nok_00", "#h026ad6e1b9e28fbd House Shop"},
    {"nok_01", "#hd2097f950b133d8e #hd2097e950b133bdb HouseC"},
    {"pik_00", "#hd2097f950b133d8e #hd2097e950b133bdb HouseB_back"},
    {"pik_04", "#h026ad6e1b9e28fbd #hd2097f950b133d8e"},
    {"tik_00", "#hd2097f950b133d8e #hd2097e950b133bdb #h0b184fd716c69c12 Shop"},
    {"tou_01", "Shop ShopJuice"},
    {"usu_00", "#h026ad6e1b9e28fbd #hd2097f950b133d8e #hd2097e950b133bdb"},
    {"usu_01", "#hd2097f950b133d8e #hd2097e950b133bdb Shop Shop2"},
};
// the houses from the remake's own tables (mapping #7: the tables replace hand data): every distinct house id
// (+0x40, "<room>_<house>") of the room's data_Mobj records that has a probe file (<id>.probe.header.zst), plus the
// probe-only light sets no record carries (aaa_00 Unfold, gor_03 MOT_1, pik_00 HouseB_back). Keyed by the id's own
// room, not the record's: the inn photographer NPC carries nok_00's inn id in four rooms (NPCs aren't read here anyway).
// tik_11's HouseLVL (21 records) has no probe file: no light set, so no house, as before. Matches kHouseStates for all
// 15 rooms (GAME_DATA.md "Against the port's hand data"). $TTYD_REMAKE_TABLES=0: kHouseStates
const std::vector<std::string>& houseStates(const std::string& room) {
  static std::map<std::string, std::vector<std::string>> cache;
  if (const auto it = cache.find(room); it != cache.end()) {
    return it->second;
  }
  std::vector<std::string>& out = cache[room];
  static const bool tablesOff = envOff("TTYD_REMAKE_TABLES");
  if (tablesOff) {
    for (const auto& h : kHouseStates) {
      if (room == h[0]) {
        std::istringstream names(rtNameOf(h[1]));
        std::string s;
        while (names >> s) {
          out.push_back(s);
        }
      }
    }
    return out;
  }
  static const char* const kProbeOnly[][2] = {{"aaa_00", "#hd03f56ed3ff77969"}, {"gor_03", "MOT_1"}, {"pik_00", "HouseB_back"}};
  std::set<std::string> ids;
  std::vector<uint8_t> raw;
  std::map<std::string, ElfSym> syms;
  if (rtex::readFile((fs::path(root()) / "data" / "map" / room / "data_Mobj.elf.zst").string(), raw) &&
      elfSyms(raw, syms)) {
    const auto tab = syms.find(rtNameOf("#hbe96215f418922db"));
    const auto num = syms.find(rtNameOf("#h84fdc904ae58eaa6"));
    if (tab != syms.end() && num != syms.end()) {
      const uint32_t n = Rd{raw.data(), raw.size()}.u32(num->second.off);
      const uint64_t stride = n != 0 && tab->second.size % n == 0 ? tab->second.size / n : 0;
      for (uint32_t i = 0; stride != 0 && i < n; i++) {
        const auto g = tab->second.strs.find(uint64_t(i) * stride + 0x40);
        if (g != tab->second.strs.end() && g->second.size() > room.size() + 1 && g->second.rfind(room + "_", 0) == 0) {
          ids.insert(g->second.substr(room.size() + 1));
        }
      }
    }
  }
  for (const auto& p : kProbeOnly) {
    if (room == p[0]) {
      ids.insert(rtNameOf(p[1]));
    }
  }
  std::string list;
  for (const std::string& s : ids) {
    std::error_code ec;
    if (fs::exists(fs::path(root()) / "map" / "field" / (room + "_" + s + ".probe.header.zst"), ec)) {
      out.push_back(s);
      list += " " + s;
    }
  }
  if (!out.empty()) {
    RLOG("houses %s (tables):%s", room.c_str(), list.c_str());
  }
  return out;
}

struct HouseBox {
  std::string state;
  float lo[3], hi[3]; // its probe box, in the remake room's units
};
std::vector<HouseBox> sHouses;
int sHouseLast = 0; // (houseAt's last pick, 1-based: its hysteresis)
float sMarioAt[3] = {};
bool sMarioOk = false;
std::string sWatchPart; // a GameCube part whose drawing sets a state (aji_04's S_kuizu)
unsigned sWatchSeen = 0;

void housesLoad(const std::string& room) {
  sHouses.clear();
  sHouseLast = 0;
  {
    for (const std::string& s : houseStates(room)) {
      std::vector<uint8_t> raw;
      const fs::path p = fs::path(root()) / "map" / "field" / (room + "_" + s + ".probe.header.zst");
      if (!rtex::readFile(p.string(), raw) || raw.size() < 48) {
        continue;
      }
      const Rd r{raw.data(), raw.size()};
      HouseBox b;
      b.state = s;
      for (int k = 0; k < 3; k++) {
        const float n = float(r.u32(12 + 4 * k)), o = r.f32(24 + 4 * k), st = r.f32(36 + 4 * k);
        b.lo[k] = o;
        b.hi[k] = o + st * std::max(n - 1.0f, 0.0f);
      }
      sHouses.push_back(b);
    }
  }
  if (!sHouses.empty()) {
    RLOG("light %s: %zu house interiors", room.c_str(), sHouses.size());
  }
}

// the map blend's kind: 0 none or a tint, 1 black (inside a house), 2 a dim grey (110 or less: aji_17's Peach scenes)
int tintKind() {
  const GXColor t = sRoomTint;
  const int mx = std::max({int(t.r), int(t.g), int(t.b)});
  if (mx < 48) {
    return 1;
  }
  return t.r == t.g && t.g == t.b && mx <= 110 ? 2 : 0;
}

// inside a house: the one whose probe box holds Mario (the smallest: gor_01's badge shop sits over its Shop), 1-based;
// 0 none
int houseAt() {
  if (sHouses.empty() || !sMarioOk || !sToRemakeOk || tintKind() != 1) {
    return 0;
  }
  Vec in{sMarioAt[0], sMarioAt[1] + 10.0f, sMarioAt[2]}, p; // (at his middle, not his feet)
  PSMTXMultVec(sToRemake, &in, &p);
  const float q[3] = {p.x, p.y, p.z};
  auto inside = [&](const HouseBox& b, float margin) {
    for (int k = 0; k < 3; k++) {
      if (q[k] < b.lo[k] - margin || q[k] > b.hi[k] + margin) {
        return false;
      }
    }
    return true;
  };
  // of the boxes that hold him, the one whose floor lies nearest under his feet: gor_01's badge shop (the badge shop
  // upstairs, y 12.6..36.4) overlaps its Shop below (0.5..17.0), and the smaller box (the old pick) was the Shop, so
  // the badge shop drew in the town's black (pilot gor_01 d3). Then the smaller. $TTYD_REMAKE_HOUSEFLOOR=0: the
  // smaller alone (the old pick)
  static const bool byFloor = [] {
    const char* e = envGet("TTYD_REMAKE_HOUSEFLOOR");
    return e == nullptr || e[0] != '0';
  }();
  Vec feetIn{sMarioAt[0], sMarioAt[1], sMarioAt[2]}, feet;
  PSMTXMultVec(sToRemake, &feetIn, &feet);
  int best = 0;
  float bestV = 0, bestFloor = 0;
  for (size_t i = 0; i < sHouses.size(); i++) {
    const HouseBox& b = sHouses[i];
    float v = 1;
    for (int k = 0; k < 3; k++) {
      v *= b.hi[k] - b.lo[k];
    }
    if (!inside(b, 1.0f)) {
      continue;
    }
    const float floor = b.lo[1] <= feet.y + 1.0f ? b.lo[1] : -1e30f; // (a box whose floor is over his feet: last)
    bool better = best == 0;
    if (!better && byFloor && std::fabs(floor - bestFloor) > 0.5f) {
      better = floor > bestFloor;
    } else if (!better) {
      better = v < bestV;
    }
    if (better) {
      best = int(i) + 1;
      bestV = v;
      bestFloor = floor;
    }
  }
  // hysteresis (the flicker sweep): the house he was last in holds while he's within 3 of its box, so standing at a
  // box's edge (or bobbing over it on gor_01's upper bridge) doesn't flip the room's light. $TTYD_REMAKE_STATEHOLD=0 off
  static const bool hold = [] {
    const char* e = envGet("TTYD_REMAKE_STATEHOLD");
    return e == nullptr || e[0] != '0';
  }();
  // (not over a floor rule pick: the Shop's box reaches the badge shop above it)
  if (hold && sHouseLast > 0 && size_t(sHouseLast) <= sHouses.size() && best != sHouseLast &&
      inside(sHouses[size_t(sHouseLast) - 1], 3.0f) &&
      (!byFloor || best == 0 || sHouses[size_t(sHouseLast) - 1].lo[1] >= bestFloor - 0.5f)) {
    best = sHouseLast;
  }
  sHouseLast = best;
  return best;
}

bool houseRecord(const std::string& record) {
  // "Mobj_<room>_<state>": the room is the id's first two words ("gor_01")
  if (record.size() < 12 || record.rfind("Mobj_", 0) != 0 || record[8] != '_' || record[11] != '_') {
    return false;
  }
  const std::string room = record.substr(5, 6), s = record.substr(12);
  for (const std::string& h : houseStates(room)) {
    if (h == s) {
      return true;
    }
  }
  return false;
}

const char* houseInside() {
  const int h = houseAt();
  return h > 0 && size_t(h) <= sHouses.size() ? sHouses[size_t(h) - 1].state.c_str() : nullptr;
}

// the house Mario is going into or coming out of: the GameCube's town is blended black (its door opened) but he
// isn't inside a probe box yet (or no longer): the box nearest him, within 6 of its edges; nullptr none. The
// GameCube draws that house's front NO_BLEND (lit) while its wall fades away, so the remake's front draws at its own
// light, not the town's black (audit #7 gor_01 upper floor: the front drew black ~1.5 s, windows alone lit).
// $TTYD_REMAKE_HOUSENEAR=0: off (the old way)
const char* houseNear() {
  static const bool off = [] {
    const char* e = envGet("TTYD_REMAKE_HOUSENEAR");
    return e != nullptr && e[0] == '0';
  }();
  if (off || sHouses.empty() || !sMarioOk || !sToRemakeOk || tintKind() != 1 || houseAt() != 0) {
    return nullptr;
  }
  Vec in{sMarioAt[0], sMarioAt[1] + 10.0f, sMarioAt[2]}, p;
  PSMTXMultVec(sToRemake, &in, &p);
  const float q[3] = {p.x, p.y, p.z};
  const char* best = nullptr;
  float bestD = 6.0f;
  for (const HouseBox& b : sHouses) {
    float d2 = 0;
    for (int k = 0; k < 3; k++) {
      const float o = std::max({b.lo[k] - q[k], 0.0f, q[k] - b.hi[k]});
      d2 += o * o;
    }
    const float d = std::sqrt(d2);
    if (d < bestD) {
      bestD = d;
      best = b.state.c_str();
    }
  }
  return best;
}

std::string lightState(const Room& r, int story, int sig) {
  if (const char* e = envGet("TTYD_REMAKE_LIGHTSTATE"); e != nullptr && e[0] != '\0') {
    return std::strcmp(e, "-") == 0 ? std::string() : std::string(e);
  }
  const std::string room = r.remake, map = r.map;
  const int tint = sig / 1000, house = (sig / 10) % 100, watched = sig % 10;
  if (house > 0 && size_t(house) <= sHouses.size()) {
    return sHouses[size_t(house) - 1].state;
  }
  if (room == "gor_00") {
    if (story == kStoryAfterTheBattle) {
      return "ED";
    }
    return story >= kStoryOffToTheKeys ? "afterSTG4" : "";
  }
  if (room.rfind("rsh_", 0) == 0) {
    const char v = map.size() >= 8 && map[6] == '_' ? map[7] : 'a';
    if (v == 'c') {
      return "night";
    }
    if (v == 'b') {
      return "evening";
    }
    return story >= kStoryBaggageCarSmorgs && story <= kStorySmorgMiasma ? "moamoa" : "noon";
  }
  if (room.rfind("aji_", 0) == 0) {
    if (story == kStoryTheLastMail) {
      return "red";
    }
    if (room == "aji_17" && tint == 2) {
      return "dark";
    }
    return room == "aji_04" && watched != 0 ? "quiz" : "";
  }
  if (room == "tou_03" && story == kStoryGrubbasPlans) {
    // the Grubba finale's set at STG3_31 (its sub params C1..C4 are that set's: remake_3d_api/sublight.inc)
    return rtNameOf("#h7dea39feebef3ce6");
  }
  if (room == "las_19" || room == "las_21" || room == "las_23" || room == "las_25") {
    return story >= kStoryMovingPlanets ? "after" : "";
  }
  return "";
}

// the room's lamps just (re)loaded: those under the room's Lct_ bones and those of its placed objects take their places
// (after every lampsLoad: a battle's set clears the lamps, and its end loads them again)
void lampsAttach() {
  if (!sRoomModel) {
    return;
  }
  rlamp::bindBones([](const std::string& name, float out[12]) {
    const std::vector<Bone>& bones = sRoomModel->bones;
    for (size_t i = 0; i < bones.size() && i < sRoomWorld.size(); i++) {
      if (bones[i].name == name) {
        std::memcpy(out, sRoomWorld[i].data(), sizeof(float) * 12);
        return true;
      }
    }
    return false;
  });
  rlamp::bindHosts(sHosts);
}

// the room's set, probes and lamps for its light state; force: the room's model was just loaded. Cheap when nothing
// changed (it runs every room draw: the alarm starts while Mario stands in aji_18).
void roomLight(bool force) {
  if (sRoom == nullptr || !sRoomModel) {
    return;
  }
  const int story = swStoryPeek();
  if (force || sLightRoom != sRoom) {
    housesLoad(sRoom->remake);
    sWatchPart = std::strcmp(sRoom->remake, "aji_04") == 0 ? "S_kuizu" : "";
    sWatchSeen = 0;
  }
  const bool watched = !sWatchPart.empty() && sWatchSeen != 0 && sWatchSeen + 30 >= sStatFrame;
  const int sig = tintKind() * 1000 + houseAt() * 10 + (watched ? 1 : 0);
  if (!force && sLightRoom == sRoom && sLightStory == story && sLightSig == sig) {
    sSigPending = sig;
    return;
  }
  // the flicker sweep: in the same room and story, a new signal (the map's darkness, the house he's in, the watched
  // part) must hold 12 frames before the room's light follows it, so one that flips back and forth doesn't flip the
  // set, probes and lamps with it. Each change is logged with its parts (the first 40 a room). $TTYD_REMAKE_STATEHOLD=0
  static const bool hold = [] {
    const char* e = envGet("TTYD_REMAKE_STATEHOLD");
    return e == nullptr || e[0] != '0';
  }();
  if (!force && sLightRoom == sRoom && sLightStory == story) {
    if (sig != sSigPending) {
      sSigPending = sig;
      sSigSince = sStatFrame;
      if (sSigLines < 40) {
        sSigLines++;
        RLOG("light %s: signal tint %d (%d %d %d) house %d watched %d (frame %u)", sRoom->remake, sig / 1000,
             sRoomTint.r, sRoomTint.g, sRoomTint.b, (sig / 10) % 100, sig % 10, sStatFrame);
      }
    }
    if (hold && sStatFrame - sSigSince < 12) {
      return;
    }
  } else {
    sSigPending = sig;
    sSigSince = sStatFrame;
    sSigLines = 0;
  }
  const bool sameRoom = sLightRoom == sRoom;
  sLightRoom = sRoom;
  sLightStory = story;
  sLightSig = sig;
  const std::string room = sRoom->remake;
  std::string st = lightState(*sRoom, story, sig);
  sMatState = st;
  // a state the remake lacks: rsh's "evening" or "moamoa" falls back to its "noon", others to the plain room
  auto has = [&](const std::string& s) {
    if (s.empty()) {
      return false;
    }
    const std::string n = room + "_" + s;
    std::error_code ec;
    return rset::has(root(), n) || fs::exists(fs::path(root()) / "map" / "field" / (n + ".probe.header.zst"), ec);
  };
  // the engine cab rsh_07 has no evening set (its noon and night only), so rsh_07_b's car drew at noon light under
  // the evening's windows and sky: it takes its one neighbour's (rsh_04, the front car it opens into): that car's
  // evening set where render_params has one, and its own noon probes tinted as that car's evening probes are to its
  // noon ones.
  // $TTYD_REMAKE_NEARSET=0: noon, as before
  static const char* const kNearSet[][2] = {{"rsh_07", "rsh_04"}};
  std::string near;
  if (!st.empty() && !has(st) && !envOff("TTYD_REMAKE_NEARSET")) {
    for (const auto& p : kNearSet) {
      std::error_code ec;
      if (room == p[0] && has("noon") &&
          fs::exists(fs::path(root()) / "map" / "field" / (std::string(p[1]) + "_" + st + ".probe.header.zst"), ec) &&
          fs::exists(fs::path(root()) / "map" / "field" / (std::string(p[1]) + rtNameOf("#h9cb7a873b4467a68.probe.header.zst")), ec)) {
        near = p[1];
      }
    }
  }
  if (!st.empty() && !has(st) && near.empty()) {
    st = room.rfind("rsh_", 0) == 0 && has("noon") ? "noon" : "";
  }
  if (!force && st == sLightState) {
    return;
  }
  // the gate: more than 2 state changes in 10 s without the room changing ("light <room>: state flicker")
  if (!force && sameRoom) {
    sStateFlips.push_back(sStatFrame);
    while (!sStateFlips.empty() && sStatFrame - sStateFlips.front() > 600) {
      sStateFlips.erase(sStateFlips.begin());
    }
    if (sStateFlips.size() > 2) {
      RLOG("light %s: state flicker: %zu state changes in 10 s (now %s)", room.c_str(), sStateFlips.size(),
           st.empty() ? "-" : st.c_str());
    }
  } else {
    sStateFlips.clear();
  }
  sLightState = st;
  sLightFrame0 = sStatFrame;
  const std::string named = st.empty() ? room : room + "_" + st;
  if (!near.empty()) {
    // (the neighbour's evening over noon, per channel, from the probes' means: rsh_04's warm, dimmer evening)
    giLoad(near + rtNameOf("#h9cb7a873b4467a68"));
    const float m0[3] = {sGi.mean[0], sGi.mean[1], sGi.mean[2]};
    giLoad(near + "_" + st);
    const float m1[3] = {sGi.mean[0], sGi.mean[1], sGi.mean[2]};
    giLoad(room + rtNameOf("#h9cb7a873b4467a68"));
    float f[3];
    for (int k = 0; k < 3; k++) {
      f[k] = m0[k] > 1e-4f ? std::clamp(m1[k] / m0[k], 0.0f, 4.0f) : 1.0f;
    }
    for (std::vector<float>* v : {&sGi.rgb}) {
      for (size_t i = 0; i < v->size(); i++) {
        (*v)[i] *= f[i % 3];
      }
    }
    for (int k = 0; k < 3; k++) {
      sGi.mean[k] *= f[k];
    }
    sGiGen++;
    RLOG("light %s: no %s set; %s_%s's, its own noon probes x %.2f %.2f %.2f", room.c_str(), st.c_str(),
         near.c_str(), st.c_str(), f[0], f[1], f[2]);
  } else {
    giLoad(named);
  }
  if (sGi.rgb.empty() && named != room) {
    giLoad(room);
  }
  sLightSet = !near.empty() && rset::has(root(), near + "_" + st) ? near + "_" + st
              : !st.empty() && rset::has(root(), named)           ? named
                                                                         : room;
  lookLoad(sLightSet, sRoom->rotY, room, st);
  roomLightFit(sRoom->rotY);
  lampsAttach();
  RLOG("light %s: state %s, set %s", room.c_str(), st.empty() ? "-" : st.c_str(), sLightSet.c_str());
}

// a battle's light: the stage's own set in its theatre, bti_0N_<remake stage> (render_params names all 276 that
// way, e.g. bti_01_hei_stg2_1; N by Mario's rank), else the theatre's bti_0N; no lamps; after it, the room's set
// and lamps again. rArea/rStage: the remake's stage ("hei", "stg<n>_<n>") once remake_3d_stages.inc has matched it
// the battle stage ("<area>_stg<n>") whose init event's light switches remake_3d_api/sublight.inc plays, from the frame
// its set was loaded ("" none: the field, or a stage not matched yet)
std::string sSubStage;
unsigned sSubStage0 = 0;
bool sSubStageNew = false;

void stageLook(bool battle, int rank, const char* rArea = nullptr, const char* rStage = nullptr) {
  if (!mapsChosen() || root().empty()) { // (chosen: loaded while the live toggle holds the GameCube look)
    return;
  }
  if (battle && rArea != nullptr && rStage != nullptr) {
    const std::string st = std::string(rArea) + "_" + rStage;
    if (st != sSubStage) {
      sSubStage = st;
      sSubStage0 = sStatFrame;
      sSubStageNew = true;
    }
  } else if (!battle) {
    sSubStage.clear();
  }
  if (battle) {
    char name[64];
    std::snprintf(name, sizeof(name), "bti_%02d_%s_%s", std::clamp(rank, 0, 3) + 1, rArea != nullptr ? rArea : "",
                  rStage != nullptr ? rStage : "");
    if (rStage == nullptr || !rset::has(root(), name)) {
      std::snprintf(name, sizeof(name), "bti_%02d", std::clamp(rank, 0, 3) + 1);
    }
    if (sLook.name != name) {
      lookLoad(name, 0.0f);
      // (the theatre's set kept aside for the hall: read, then the stage's put back as it was)
      sTheatreLook = rset::Set();
      char theatreSet[16];
      std::snprintf(theatreSet, sizeof(theatreSet), "bti_%02d", std::clamp(rank, 0, 3) + 1);
      if (sLook.name != theatreSet && !envOff("TTYD_REMAKE_THEATRESET")) {
        const rset::Set stage = sLook;
        if (rset::read(root(), theatreSet)) {
          sTheatreLook = rset::now();
        }
        rset::put(stage);
      }
      // the stage's own probes (map/battle/<set>.probe.*: bti_01_hei_stg0 has them, baked with the stage's lights),
      // else the theatre's (bti_0N): the battle's indirect light, as a room's. Before, the field room's stayed
      // (hei_00's grid, nowhere near the stage), so with the stage set's sun behind the stage (55/180) and no
      // ambient, every face turned to the camera (the front grass, the bulbs, the audience, the fence) drew black
      giLoad(name, "battle");
      sStageGiBorrowed = false;
      if (sGi.rgb.empty()) {
        char theatre[16];
        std::snprintf(theatre, sizeof(theatre), "bti_%02d", std::clamp(rank, 0, 3) + 1);
        giLoad(theatre, "battle");
        sStageGiBorrowed = std::strcmp(theatre, name) != 0;
      }
      sStageGi = !sGi.rgb.empty();
      // the sun to the side the stage's bake puts it (BAKESUN, as a room's: roomLightFit). hei's stages read their
      // pair (55/180) with the sun behind the stage, so the faces turned to the camera (the front grass, the fence,
      // the bulbs, the audience) drew black with the set's ambient 0; turned, the stage lights as the remake's does
      roomLightFit(0.0f);
      if (!sSunTurned && !sLightEnv && sLook.ok && sLook.sunSet && light().dir[2] < 0.0f &&
          !envOn("TTYD_REMAKE_SUNFLIP") && !envOff("TTYD_REMAKE_STAGESUN")) {
        // (the theatre's probes can't tell: their bake scores 0 both ways. A stage is seen from the audience (+z):
        // a sun the pair puts behind the backdrop lights nothing the camera sees, so it is turned to the house's
        // side, as the remake's stages show lit fronts. $TTYD_REMAKE_STAGESUN=0: the pair as read)
        const float pt = sLook.sunUp * 3.14159265f / 180.0f, y = (sLook.sunTurn + 180.0f) * 3.14159265f / 180.0f;
        sLight.dir[0] = std::cos(pt) * std::sin(y);
        sLight.dir[1] = std::sin(pt);
        sLight.dir[2] = std::cos(pt) * std::cos(y);
        lightNormalize(sLight);
        sSunTurned = true;
        RLOG("stage sun %s: %.0f/%.0f turned to the audience's side", sLook.name.c_str(), sLook.sunUp, sLook.sunTurn);
      }
    }
  } else if (sRoom != nullptr && sRoomModel && sLook.name != sLightSet) {
    if (sStageGi) {
      // (the field room's probes back)
      sStageGi = false;
      sStageGiBorrowed = false;
      giLoad(sLightSet);
      if (sGi.rgb.empty() && sLightSet != sRoom->remake) {
        giLoad(sRoom->remake);
      }
    }
    lookLoad(sLightSet, sRoom->rotY, sRoom->remake, sLightState);
    roomLightFit(sRoom->rotY);
    lampsAttach(); // (the lamps loaded again: their bones and objects again too)
  }
}

// the room scripts' prep thread (port/remake_script_prep.h; its states hook: port/remake_states.h), started from
// the first frame remake rooms are chosen (the title, the file select), on the models' folder. 1 once started
bool statesStarted = false;
bool statesStart() {
  if (!statesStarted && mapsChosen()) {
    portRemakeScriptSetRoot(root().c_str());
    portRemakeStatesGet(); // (adds its hook before the first load)
    statesStarted = portRemakeScriptPrepStart() != 0;
  }
  return statesStarted;
}
// a remake room loads: when the tables are still being made (the first boot; Continue or a warp straight in), wait
// for them, up to 10 s, so the first room's states are the remake's and not the old path's
void statesWaitForRoom() {
  if (!statesStart()) {
    static bool said = false;
    if (!said) {
      said = true;
      RLOG("states: the room scripts' thread could not start (remake rooms %s, folder \"%s\")",
           mapsChosen() ? "chosen" : "not chosen", root().c_str());
    }
    return;
  }
  if (portRemakeScriptReady() != 0) {
    return;
  }
  // (a first launch: 4-11 s. Not one frozen frame: past 150 ms, the "Preparing graphics" stage is presented frame by
  // frame while it waits, so the window keeps drawing and answering, and any button goes on at once, as there)
  PortPreparingWaitStats st{};
  const int got = portPreparingGraphicsWait([](int ms) { return portRemakeScriptWaitMs(ms); }, 10000, 150, &st);
  RLOG("states: waited %d ms for the room scripts (%s); Preparing graphics shown %d frames, the first in %d ms, "
       "then at most %d ms apart",
       st.waitedMs,
       got == 1   ? "ready"
       : got == 2 ? "skipped by the player: the old path for this room"
       : got < 0  ? "the files can't be read"
                  : "not ready: the old path for this room",
       st.frames, st.firstMs, st.longestGapMs);
}

// ------------------------------------------------------------- the room light (port/include/port/room_light.h) ---
// Our own light over a remake room (port/settings/features/room_light.cpp draws it): a sun shadow map from the
// frame's own remake draws (the room, its objects, the characters), then a pass that takes the sun away where the
// map is blocked. Inputs are the room's light as room_set.cpp read it from the player's files (the sun's
// direction and colour, the ambient, the shadow's darkness, whether the set has a sun shadow at all); every other
// number here is ours, tuned by eye. Lighting Full and Lighter draw it (Lighter at the Light tier's costs);
// Lighting Off, the GameCube look and the remake look off never reach it.
struct CastItem {
  Model* m = nullptr;
  Pose p;
  std::vector<std::array<float, 12>> world;
  Mtx place;
  DrawOpts o;
};
std::vector<CastItem> sCast;      // this frame's draws that cast (castRecord)
unsigned sCastFrame = ~0u;        // sStatFrame they were kept in
bool sCastWanted = false;         // the pass ran last frame: keep the draws
int sCastKinds = 0;               // 2 every draw, 1 the characters' only (Shadows: characters)
unsigned sRoomDrawFrame = ~0u;    // sStatFrame a remake room or stage was last drawn in
const Model* sCastRoom = nullptr; // the room model of the draws (its baked shadow already has its own shade)
extern "C" int portRemakePlayerPos(float out[3]); // (remake_3d_stage_pc.c: the contact shadows' level)

unsigned sCastCalls = 0, sCastKept = 0; // (the log's: draws offered and kept this room)
unsigned sCastWhy[4] = {};               // (and left out: not wanted, a special pass, unlit, by Shadows)
void castRecord(Model& m, const Pose& p, const std::vector<std::array<float, 12>>& world, Mtx place,
                const DrawOpts& o) {
  sCastCalls++;
  if (!sCastWanted) {
    sCastWhy[0]++;
    return;
  }
  if (o.capture || o.fadePass != 0 || o.regionPass == 1 || o.blendPass == 2 || o.noCast) {
    sCastWhy[1]++;
    return;
  }
  if (!o.lit && !o.paper) {
    sCastWhy[2]++;
    return;
  }
  if (sCastKinds < 2 && !o.paper && !o.character) {
    sCastWhy[3]++;
    return;
  }
  if (sCastFrame != sStatFrame) {
    sCast.clear();
    sCastFrame = sStatFrame;
  }
  if (sCast.size() >= 768) {
    return;
  }
  sCastKept++;
  sCast.emplace_back();
  CastItem& c = sCast.back();
  c.m = &m;
  c.p = p;
  c.world = world;
  PSMTXCopy(place, c.place);
  c.o = o;
}

// the room's surfaces with a baked sun shadow cast too (the bake alone left the buildings' shadows faint next to the
// characters' live ones); $TTYD_RMLIGHT_BAKECAST=0 leaves them to their bake
bool castShape(const Model& m, const Material& mt) {
  static const bool bakeCast = !envOff("TTYD_RMLIGHT_BAKECAST");
  return bakeCast || &m != sCastRoom || !(mt.cls.bakeShadow && mt.bakeTex >= 0);
}

bool sMarking = false; // (lightMark: alpha writes turned on for a mark)

void lightMark(const Material& mt, const DrawOpts& o, float emission) {
  static const bool noMark = envOn("TTYD_RMLIGHT_NOMARK");
  int code = 0;
  if (sCastWanted && !noMark && !o.capture && o.fadePass == 0 && o.regionPass != 1 && mt.blend == kOpaque) {
    if (emission > 0.25f && !o.paper) {
      // glowing (its emission from the player's material files): the pass's glow gathers around it
      code = portRoomLightGlowAlpha();
    } else if (o.paper) {
      // a paper part with no paper edge of its own (the player's files draw that edge where the material has one)
      code = mt.cls.edge ? 0 : portRoomLightPaperAlpha();
    } else if (o.lit && mt.rough >= 0.0f && mt.cls.kind == rmc::Kind::Surface) {
      // smoother surfaces a sharper highlight (the steps ours)
      const float r = mt.rough;
      const int level = r < 0.3f ? 4 : r < 0.45f ? 3 : r < 0.6f ? 2 : r < 0.75f ? 1 : 0;
      code = level > 0 ? portRoomLightGlossAlpha(level) : 0;
    }
  }
  // (the 3D cameras draw with alpha writes off, dispdrv.c: a marked shape turns them on, the next unmarked one puts
  // them back as its camera has them)
  if (code > 0) {
    GXSetAlphaUpdate(GX_TRUE);
    GXSetDstAlpha(GX_ENABLE, u8(code));
    sMarking = true;
  } else if (sMarking) {
    lightMarkEnd();
  }
}

void lightMarkEnd() {
  if (sMarking) {
    GXSetDstAlpha(GX_DISABLE, 0);
    const int cam = camGetCurNo();
    GXSetAlphaUpdate(cam == 4 || cam == 5 || cam == 7 ? GX_FALSE : GX_TRUE);
    sMarking = false;
  }
}

// $TTYD_RMLIGHT=0: the pass off (tests and A/B)
bool lightPassAllowed() {
  static const bool off = envOff("TTYD_RMLIGHT");
  return !off;
}

void mul44(const float* a, const float* b, float* out) {
  float r[16];
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    }
  }
  std::memcpy(out, r, sizeof(r));
}

void to44(const Mtx m, float* out) {
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 4; j++) {
      out[i * 4 + j] = m[i][j];
    }
  }
  out[12] = out[13] = out[14] = 0.0f;
  out[15] = 1.0f;
}

// the pass for this frame, with the 3D camera's view (its projection and viewport current); 1 when drawn
// the light's headroom for the next frame's draws (rset::setHeadroom): on while the pass composes the frame (it gives
// the lit pixels their light back), else 1; the set's channel light made again when it changes.
// $TTYD_RL_HEADROOM: its size (ours, by eye on the 44-row set: 1.5; 2 blew las_10 and tou_02 out; 1 off)
void headroomNext(bool composed) {
  static const float h = [] {
    const char* e = std::getenv("TTYD_RL_HEADROOM");
    return e != nullptr && e[0] != '\0' ? std::clamp(std::strtof(e, nullptr), 1.0f, 4.0f) : 1.5f;
  }();
  const float want = composed ? h : 1.0f;
  if (want != rset::headroom()) {
    rset::setHeadroom(want);
    rset::channel(sLight.noProbe, sLight.sunHdr, sLight.ambC, sLight.diffC);
  }
}

int lightPass(Mtx camView) {
  // (the casters are kept while the pass is on at all: a second call in a frame, or an in-between frame's replay,
  // with no remake room drawn since, mustn't turn the next frame's keeping off)
  // (a battle's stage is left as it was: the set's sun and its shadow belong to the room around it, and from the
  // stage's own camera its whole floor fell in that shade)
  sCastWanted = lightPassAllowed() && !sInBattleStage && rperf::roomLight() <= 1 && portRoomLightAvailable();
  if (!sCastWanted || sRoomDrawFrame != sStatFrame || !portRoomLightSceneBegin()) {
    headroomNext(false);
    return 0;
  }
  sCastKinds = rperf::roomShadows();
  sCastRoom = sRoomModel ? sRoomModel.get() : nullptr;
  PortRemakeTierPlan plan;
  portRemakeTierPlan(rperf::roomTier(), rperf::phoneRows() ? 1 : 0, &plan);
  const Light& l = light();
  // the map from the set's own shadow sun where it has one (gor_01's 65/350), else the lit sun
  const float L[3] = {sShadowDirSet ? sShadowDir[0] : l.dir[0], sShadowDirSet ? sShadowDir[1] : l.dir[1],
                      sShadowDirSet ? sShadowDir[2] : l.dir[2]};
  const bool setShadow = !sLook.ok || sLook.shadow;
  const bool wantShadow = sCastKinds > 0 && setShadow && L[1] > 0.08f && !envOn("TTYD_RMLIGHT_NOSHADOW");

  float vp[6], pr[7];
  GXGetViewportv(vp);
  GXGetProjectionv(pr);
  u32 sc[4];
  GXGetScissor(&sc[0], &sc[1], &sc[2], &sc[3]);

  PortRoomLight in{};
  {
    // the sun's share of a sunlit surface's colour: the room's surfaces carry their light baked (and the draws' GX
    // light is mostly ambient), so the share the shadow takes is ours (0.7, by eye), held by the set's sun colour
    // (the brighter its sun, the more a shadow takes; a dim or missing sun, an indoor room's, still 0.42 of it, so
    // its key light shapes the steps and blocks)
    float sunL = 1.0f;
    if (sLook.ok) {
      sunL = std::clamp(0.3f * sLook.sunRgb[0] + 0.59f * sLook.sunRgb[1] + 0.11f * sLook.sunRgb[2], 0.0f,
                        1.0f);
    }
    const float share = 0.7f * (0.6f + 0.4f * sunL);
    // the light the pass gives back: a surface turned to the sun is lifted and one turned away lowered, about its
    // drawn colour on the whole (ambient 1 - 0.5 share, the sun 1.3 share x N.L, warmed by the set's sun colour
    // with its brightest channel 1), and the shadow takes the sun's part away. Ours, by eye against the stills
    float tint[3] = {1.0f, 1.0f, 1.0f};
    if (sLook.ok) {
      const float mx = std::max({sLook.sunRgb[0], sLook.sunRgb[1], sLook.sunRgb[2], 1e-3f});
      for (int k = 0; k < 3; k++) {
        tint[k] = 0.75f + 0.25f * std::clamp(sLook.sunRgb[k] / mx, 0.0f, 1.0f);
      }
    }
    for (int k = 0; k < 3; k++) {
      in.amb[k] = 1.0f - 0.5f * share;
      in.sun[k] = 1.3f * share * tint[k];
    }
  }
  {
    // indoors (a set whose sun is dim or none: its light the lamps' and windows'), our own key
    // instead: from high and behind, toward the back wall where a room's windows mostly are, so the tops and
    // front edges of steps and blocks catch it and their sides fall off (ours: 60 degrees up, straight back from
    // the camera's heading). Outdoors the set's sun as it is
    float Lk[3] = {L[0], L[1], L[2]};
    if (sLook.ok) {
      const float lum =
          0.3f * sLook.sunRgb[0] + 0.59f * sLook.sunRgb[1] + 0.11f * sLook.sunRgb[2];
      const float bx = camView[2][0], bz = camView[2][2], bn = std::sqrt(bx * bx + bz * bz);
      if (lum < 0.25f && bn > 1e-3f && !envOn("TTYD_RMLIGHT_NOKEY")) {
        Lk[0] = -0.5f * bx / bn;
        Lk[1] = 0.866f;
        Lk[2] = -0.5f * bz / bn;
      }
    }
    Vec lw = {Lk[0], Lk[1], Lk[2]}, lvec;
    PSMTXMultVecSR(camView, &lw, &lvec);
    VECNormalize(&lvec, &lvec);
    in.sunView[0] = lvec.x;
    in.sunView[1] = lvec.y;
    in.sunView[2] = lvec.z;
    // the hemisphere ambient's up, and its strength (ours, by eye: tops a fifth brighter, sides a seventh darker)
    Vec uw = {0.0f, 1.0f, 0.0f}, uvec;
    PSMTXMultVecSR(camView, &uw, &uvec);
    VECNormalize(&uvec, &uvec);
    in.upView[0] = uvec.x;
    in.upView[1] = uvec.y;
    in.upView[2] = uvec.z;
    in.hemi = 0.35f;
  }
  in.darkness = sLook.ok ? std::clamp(sLook.shadowDark, 0.0f, 1.0f) : 0.8f;
  {
    static const float darkGain = [] { // ($TTYD_RL_DARK: tuning, the shadow's depth times this)
      const char* e = envGet("TTYD_RL_DARK");
      return e != nullptr && e[0] != 0 ? std::strtof(e, nullptr) : 1.0f;
    }();
    in.darkness *= darkGain;
  }
  // the highlight (Full only: the Lighter tier leaves it out) in the sun's colour, and the paper edge: pale warm
  // paper, about 1.5 pixels at 720 lines (ours, by eye)
  const bool full = rperf::roomLight() == 0;
  in.spec = full && !envOn("TTYD_RMLIGHT_NOSPEC") ? 0.6f : 0.0f;
  for (int k = 0; k < 3; k++) {
    in.specColour[k] = sLook.ok ? std::clamp(sLook.sunRgb[k], 0.0f, 1.0f) : 1.0f;
  }
  in.rim = envOn("TTYD_RMLIGHT_NORIM") ? 0.0f : 0.55f;
  in.glow = full && !envOn("TTYD_RMLIGHT_NOGLOW") ? 0.7f : 0.0f;
  in.glowRadius = std::max(3.0f, vp[3] / 80.0f);
  in.rimWidth = std::max(1.0f, vp[3] / 480.0f);
  in.rimColour[0] = 0.97f, in.rimColour[1] = 0.95f, in.rimColour[2] = 0.89f;
  in.taps = plan.sunTaps;
  in.softness = rperf::roomTier() == 0 ? 1.6f : 1.2f;

  static unsigned logged = ~0u;
  if (wantShadow && pr[0] == 0.0f && pr[5] != 0.0f && pr[5] != -1.0f) {
    // the slice of the view the map covers: from the eye to `reach` (GameCube units), as a sphere (a map of a
    // steady size: no shimmer as the camera turns), its middle snapped to the map's texels (none as it moves)
    const float far = pr[6] / pr[5], near = pr[5] * far / (pr[5] - 1.0f);
    float reach = 1800.0f; // (ours: about three screens of Rogueport's plaza)
    if (const char* e = envGet("TTYD_RMLIGHT_REACH"); e != nullptr) {
      reach = float(std::atof(e));
    }
    reach = std::min(reach, std::fabs(far));
    const float dn = std::max(std::fabs(near), 1.0f);
    float ws = std::fabs(portWidescreenScaleX());
    ws = ws > 0.0f && ws < 1.0f ? ws : 1.0f;
    Mtx inv;
    if (PSMTXInverse(camView, inv)) {
      Vec corner[8];
      float c[3] = {0, 0, 0};
      for (int i = 0; i < 8; i++) {
        const float d = (i & 4) ? reach : dn;
        Vec v = {d * (((i & 1) ? 1.0f : -1.0f) + pr[2]) / (pr[1] * ws), d * (((i & 2) ? 1.0f : -1.0f) + pr[4]) / pr[3],
                 -d};
        PSMTXMultVec(inv, &v, &corner[i]);
        c[0] += corner[i].x / 8;
        c[1] += corner[i].y / 8;
        c[2] += corner[i].z / 8;
      }
      float R = 0.0f;
      for (const Vec& v : corner) {
        R = std::max(R, std::sqrt((v.x - c[0]) * (v.x - c[0]) + (v.y - c[1]) * (v.y - c[1]) +
                                  (v.z - c[2]) * (v.z - c[2])));
      }
      R = std::ceil(R / 32.0f) * 32.0f;
      // the map is the 3D view's own rectangle of the depth buffer (all of it at Full, its top-left quarter at
      // Lighter, the phones' tier), so its texels are the view's: about its height in the render's pixels
      const float mapScale = rperf::roomLight() == 0 ? 1.0f : 0.5f;
      u32 rw = 0, rh = 0;
      AuroraGetRenderSize(&rw, &rh);
      const int size = std::max(64, int(std::min(vp[2], vp[3]) * mapScale * (rh > 0 ? float(rh) / 480.0f : 1.0f)));
      in.mapScale = mapScale;
      // the light's axes: z toward the sun, x and y across
      float up[3] = {0, 1, 0};
      if (std::fabs(L[1]) > 0.99f) {
        up[0] = 1, up[1] = 0;
      }
      float x[3] = {up[1] * L[2] - up[2] * L[1], up[2] * L[0] - up[0] * L[2], up[0] * L[1] - up[1] * L[0]};
      const float xn = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
      for (float& v : x) {
        v /= xn;
      }
      const float y[3] = {L[1] * x[2] - L[2] * x[1], L[2] * x[0] - L[0] * x[2], L[0] * x[1] - L[1] * x[0]};
      Mtx lv = {{x[0], x[1], x[2], 0}, {y[0], y[1], y[2], 0}, {L[0], L[1], L[2], 0}};
      const float texel = 2.0f * R / float(size);
      float cx = x[0] * c[0] + x[1] * c[1] + x[2] * c[2];
      float cy = y[0] * c[0] + y[1] * c[1] + y[2] * c[2];
      const float cz = L[0] * c[0] + L[1] * c[1] + L[2] * c[2];
      cx = std::floor(cx / texel) * texel;
      cy = std::floor(cy / texel) * texel;
      const float toward = std::max(R, 2000.0f); // (casters up toward the sun, off the view: a roof, a tree)
      const float zn = -(cz + R + toward), zf = -(cz - R); // (GX's ortho: near and far as distances down -z)
      Mtx44 op;
      C_MTXOrtho(op, cy + R, cy - R, cx - R, cx + R, zn, zf);
      if (portRoomLightShadowBegin()) {
        GXSetViewport(vp[0], vp[1], vp[2] * mapScale, vp[3] * mapScale, 0.0f, 1.0f);
        GXSetScissor(sc[0], sc[1], sc[2], sc[3]);
        GXSetProjection(op, GX_ORTHOGRAPHIC);
        GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, GXColor{0, 0, 0, 0});
        GXSetColorUpdate(GX_FALSE);
        GXSetAlphaUpdate(GX_FALSE);
        GXSetDstAlpha(GX_DISABLE, 0);
        {
          // the map's depth cleared to its far plane: a square over it, written whatever was there
          Mtx id;
          PSMTXIdentity(id);
          GXLoadPosMtxImm(id, GX_PNMTX0);
          GXSetCurrentMtx(GX_PNMTX0);
          GXClearVtxDesc();
          GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
          GXSetVtxAttrFmt(GX_VTXFMT7, GX_VA_POS, GX_POS_XYZ, GX_F32, 0); // (the remake draws' format: as setDesc)
          GXSetNumChans(0);
          GXSetNumTexGens(0);
          GXSetNumIndStages(0);
          GXSetNumTevStages(1);
          GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
          GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO);
          GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
          GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
          GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
          GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
          GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
          GXSetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
          GXSetCullMode(GX_CULL_NONE);
          const float z = -zf + 0.0005f * (zf - zn); // (just inside the far plane)
          const float m = 1.05f * R;
          GXBegin(GX_QUADS, GX_VTXFMT7, 4);
          GXPosition3f32(cx - m, cy - m, z);
          GXPosition3f32(cx + m, cy - m, z);
          GXPosition3f32(cx + m, cy + m, z);
          GXPosition3f32(cx - m, cy + m, z);
          GXEnd();
        }
        // a paper cut-out faces the camera, so from a high sun its shadow was a line. For the map each one is turned
        // about its feet to face its own light Lp (the camera's back axis, level, onto Lp's, also level: Rodrigues'
        // rotation about y), and
        // sheared over its feet's height by L / L.y - Lp / Lp.y, so drawn along the sun L its shadow lands where Lp
        // casts it (a planar-projection shear). Lp: the set's paper light, turned about y to within its threshold of
        // the camera's axis where the set asks; else the sun. Drawn only into the map
        float Lp[3] = {L[0], L[1], L[2]};
        if (sPaperDirSet && sPaperDir[1] > 0.2f) {
          std::memcpy(Lp, sPaperDir, sizeof(Lp));
          if (sLook.ok && sLook.paperFace) {
            const float cam = std::atan2(camView[2][0], camView[2][2]);
            const float hl = std::sqrt(Lp[0] * Lp[0] + Lp[2] * Lp[2]);
            float az = std::atan2(Lp[0], Lp[2]);
            float d = std::remainder(az - cam, 6.2831853f);
            const float lim = std::clamp(sLook.paperLimit, 0.0f, 180.0f) * 3.14159265f / 180.0f;
            d = std::clamp(d, -lim, lim);
            az = cam + d;
            Lp[0] = hl * std::sin(az);
            Lp[2] = hl * std::cos(az);
          }
        }
        const float shear[2] = {L[0] / L[1] - Lp[0] / Lp[1], L[2] / L[1] - Lp[2] / Lp[1]};
        Mtx paperTurn;
        bool paperTurned = false;
        {
          float a[3] = {camView[2][0], 0.0f, camView[2][2]};
          const float an = std::sqrt(a[0] * a[0] + a[2] * a[2]);
          if (an > 1e-3f) {
            a[0] /= an, a[2] /= an;
            // (onto Lp's level heading: the card stays upright, turned about y. Turned onto Lp itself it was tipped
            // back toward lying flat, and its shade fell far behind it)
            const float lh = std::sqrt(Lp[0] * Lp[0] + Lp[2] * Lp[2]);
            const float b[3] = {lh > 1e-3f ? Lp[0] / lh : a[0], 0.0f, lh > 1e-3f ? Lp[2] / lh : a[2]};
            const float v[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
            const float c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            const float s2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
            if (s2 > 1e-6f && c > -0.99f) {
              const float k = (1.0f - c) / s2;
              const float vx[3][3] = {{0, -v[2], v[1]}, {v[2], 0, -v[0]}, {-v[1], v[0], 0}};
              for (int i = 0; i < 3; i++) {
                for (int j = 0; j < 3; j++) {
                  float sq = 0.0f;
                  for (int m = 0; m < 3; m++) {
                    sq += vx[i][m] * vx[m][j];
                  }
                  paperTurn[i][j] = (i == j ? 1.0f : 0.0f) + vx[i][j] + sq * k;
                }
                paperTurn[i][3] = 0.0f;
              }
              paperTurned = true;
            }
          }
        }
        size_t n = 0, blobs = 0;
        if (sCastFrame == sStatFrame) {
          for (CastItem& it : sCast) {
            if (it.o.character && it.o.paper) {
              // (a paper character casts its contact shadow instead, the pass's own oval under its feet: its card
              // turned to the light threw streaks beside it)
              continue;
            }
            DrawOpts o = it.o;
            o.caster = true;
            o.cull = !o.paper;
            o.lit = false;
            o.fade = nullptr;
            o.region = false;
            o.blendPass = 0;
            Mtx place;
            PSMTXCopy(it.place, place);
            if (o.paper && paperTurned) {
              // (about the model's origin, its feet: Shear T(p) R T(-p) place)
              const float px = place[0][3], py = place[1][3], pz = place[2][3];
              Mtx t0, t1, m0, sh = {{1, shear[0], 0, -shear[0] * py}, {0, 1, 0, 0}, {0, shear[1], 1, -shear[1] * py}};
              PSMTXTrans(t0, -px, -py, -pz);
              PSMTXTrans(t1, px, py, pz);
              PSMTXConcat(t0, place, m0);
              PSMTXConcat(paperTurn, m0, m0);
              PSMTXConcat(t1, m0, m0);
              PSMTXConcat(sh, m0, place);
            }
            drawModel(*it.m, it.p, it.world, place, o, lv);
            n++;
          }
        }
        GXSetColorUpdate(GX_TRUE);
        GXSetAlphaUpdate(GX_TRUE);
        const bool drew = portRoomLightShadowEnd() != 0;
        // view space to the map: its ortho x the light's axes x the camera's inverse, then the depth as the
        // draws' depth buffer holds it (Aurora's: z + w, or -z reversed)
        float o4[16] = {}, l4[16], i4[16], s4[16];
        for (int i = 0; i < 4; i++) {
          for (int j = 0; j < 4; j++) {
            o4[i * 4 + j] = op[i][j];
          }
        }
        to44(lv, l4);
        to44(inv, i4);
        mul44(o4, l4, s4);
        mul44(s4, i4, s4);
        for (int j = 0; j < 4; j++) {
          s4[8 + j] = portRoomLightReversedZ() ? -s4[8 + j] : s4[8 + j] + s4[12 + j];
        }
        std::memcpy(in.toShadow, s4, sizeof(s4));
        in.texel = texel;
        in.depthBias = 1.5f * texel / (zf - zn);
        // the paper characters' contact shadows: an oval of shade on the ground under each one's feet, half its
        // width across (the textbook blob shadow, worked out in the pass from its place: no map texels, so no
        // streaks), the nearest PORT_ROOM_BLOBS on the player's level (within 40 up or down: characters on a
        // house's upper floor shaded the street through floors that don't cast)
        if (sCastFrame == sStatFrame) {
          float player[3] = {};
          const bool hasPlayer = portRemakePlayerPos(player) != 0;
          struct B {
            float v[3], r, d;
          };
          std::vector<B> list;
          for (const CastItem& it : sCast) {
            if (!it.o.character || !it.o.paper) {
              continue;
            }
            const Model& m = *it.m;
            const float sx = std::sqrt(it.place[0][0] * it.place[0][0] + it.place[1][0] * it.place[1][0] +
                                       it.place[2][0] * it.place[2][0]);
            const float w = (m.bbMax[0] - m.bbMin[0]) * sx;
            const Vec f = {it.place[0][3], it.place[1][3], it.place[2][3]};
            if (!(w > 1.0f) || (hasPlayer && std::fabs(f.y - player[1]) > 40.0f)) {
              continue;
            }
            Vec fv;
            PSMTXMultVec(camView, &f, &fv);
            if (fv.z > 0.0f) {
              continue; // (behind the eye)
            }
            list.push_back(B{{fv.x, fv.y, fv.z}, 0.5f * w, -fv.z});
          }
          std::sort(list.begin(), list.end(), [](const B& a, const B& b) { return a.d < b.d; });
          in.blobs = int(std::min(list.size(), size_t(full ? PORT_ROOM_BLOBS : PORT_ROOM_BLOBS / 2)));
          for (int k = 0; k < in.blobs; k++) {
            std::memcpy(in.blob[k], list[size_t(k)].v, sizeof(float) * 3);
            in.blob[k][3] = list[size_t(k)].r;
          }
          blobs = size_t(in.blobs);
          in.blobDark = 0.6f; // (ours, by eye: about the old stills' near-black under the feet)
        }
        in.shadow = drew ? 1 : 0;
        // (logged once a room, once casters were kept: the first frame has none yet)
        if (logged != sLightFrame0 && (n > 0 || sStatFrame - sLightFrame0 > 60)) {
          logged = sLightFrame0;
          RLOG("room light %s: draws %u offered, %u kept (out: %u not wanted, %u passes, %u unlit, %u by Shadows), "
               "frames %u/%u", sRoomName.c_str(), sCastCalls, sCastKept, sCastWhy[0], sCastWhy[1], sCastWhy[2],
               sCastWhy[3], sCastFrame, sStatFrame);
          RLOG("room light %s: shadow map %d (%s), reach %.0f, sphere %.0f, %zu casters (%s), darkness %.2f, taps %d, "
               "sun (%.2f %.2f %.2f), amb (%.2f %.2f %.2f) sun (%.2f %.2f %.2f), paper (%.2f %.2f %.2f), "
               "contact shadows %zu",
               sRoomName.c_str(), size, drew ? "drawn" : "not drawn", reach, R, n,
               sCastKinds >= 2 ? "all" : "characters", in.darkness, in.taps, L[0], L[1], L[2], in.amb[0], in.amb[1],
               in.amb[2], in.sun[0], in.sun[1], in.sun[2], Lp[0], Lp[1], Lp[2], blobs);
        }
      }
    }
  } else if (logged != sLightFrame0) {
    logged = sLightFrame0;
    RLOG("room light %s: no shadow (shadows %d, set %d, sun up %.2f)", sRoomName.c_str(), sCastKinds,
         setShadow ? 1 : 0, L[1]);
  }
  GXSetViewport(vp[0], vp[1], vp[2], vp[3], vp[4], vp[5]);
  GXSetScissor(sc[0], sc[1], sc[2], sc[3]);
  GXSetProjectionv(pr);
  in.gain = rset::headroom(); // (this frame's draws took it)
  const int composed = portRoomLightCompose(&in);
  headroomNext(composed != 0);
  return composed;
}

} // namespace

#include "remake_3d_stage.inc" // battle stages: in a battle, the room's entry points below hand over to these

extern "C" {

int portRemake3dRoomSet(const char* map) {
  const auto roomT0 = std::chrono::steady_clock::now();
  {
    // the room scripts' state tables before the room's records are placed: read on the prep thread, they came a
    // frame early or late, so one visit to rsh_04_c had its tables (and its records' story states) and the next the
    // old path, and the car drew brown or blue by the race. A room load waits for them (up to 4 s, on the first
    // boot's read only; at once when they're made or the files can't be read)
    static bool done = false;
    if (!done && !root().empty() && !envOff("TTYD_REMAKE_STATES")) {
      const auto until = roomT0 + std::chrono::milliseconds(4000);
      while (portRemakeStatesGet() == nullptr) {
        const int ready = portRemakeScriptReady();
        const auto now = std::chrono::steady_clock::now();
        if (ready < 0 || now >= until) {
          break;
        }
        if (ready == 0) {
          portRemakeScriptWaitMs(int(std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count()));
        } else {
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      }
      done = portRemakeStatesGet() != nullptr;
      RLOG("states: %s at the room load (%.0f ms)", done ? "ready" : "not ready",
           std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - roomT0).count());
    }
  }
  if (rperf::tierRefresh()) {
    // another quality: every model again at its size (from this room on)
    AuroraGXSync();
    feetForget();
    sModels.clear();
    bendForget();
    sRoomModel.reset();
    sRoomName.clear();
  }
  sRoom = nullptr;
  sToRemakeOk = false; // (set again by the next room draw)
  sRegionNow.clear(); // (the last room's see-through parts)
  sRegionAll.clear();
  sRegionNext.clear();
  sRegionSeen.clear(); // (their alphas and verdicts: logged again on coming back)
  sPlaced.clear();
  sDecos.clear();
  sLeafName.clear();
  sRecPlay.clear(); // (the last room's played records)
  sRecPlace.clear();
  modelsRoomChanged();
  // the player's remake files of another release (or incomplete: port/remake_elf.h): no remake rooms, said once
  const bool unsupported = map != nullptr && mapsChosen() && rtRemakeVersion() == RT_REMAKE_UNSUPPORTED;
  if (unsupported) {
    static bool said = false;
    if (!said) {
      said = true;
      RLOG("remake rooms off: %s", rtRemakeVersionMessage());
    }
  }
  if (map == nullptr || !mapsChosen() || unsupported) { // (chosen: loaded while the live toggle holds the GameCube look)
    bendForget();
    sRoomModel.reset();
    sRoomName.clear();
    roomFxClear();
    return 0;
  }
  for (const Room& r : kRemakeRooms) {
    if (std::strcmp(r.map, map) == 0) {
      sRoom = &r;
    }
  }
  if (sRoom == nullptr) {
    bendForget();
    sRoomModel.reset();
    sRoomName.clear();
    roomFxClear();
    return 0;
  }
  statesWaitForRoom(); // (the records' and bones' states below come from the room scripts' tables)
  if (sRoomName != sRoom->remake) {
    sRoomName = sRoom->remake;
    const std::string& rt = root();
    if (rt.empty()) {
      sRoom = nullptr;
      return 0;
    }
    const fs::path field = fs::path(rt) / "map" / "field";
    // the room's textures: its own (in the model), its area's shared set ("Cmn_hei_*"), the shared stand-ins
    const std::string room = sRoom->remake, area = room.substr(0, room.find('_'));
    const fs::path tex = fs::path(rt) / "graphics" / "textures";
    // the last room's mesh and its textures go before this one loads (never both at once: memory_record, an
    // iPhone killed at gor_01 -> gor_02); GX catches up first, as the game's own teardown does
    if (sRoomModel) {
      AuroraGXSync();
      bendForget();
      sRoomModel.reset();
    }
    // too little memory left (phones: what the system still gives this app): the remake look is all or nothing,
    // so the room stays the remake's, its textures from here on at the smallest size
    // (rperf::memoryTight, 128) rather than a kill. $TTYD_REMAKE_MEMGC=1: the GameCube room this time, as before
    if (rperf::memoryShort()) {
      static const bool memGc = envOn("TTYD_REMAKE_MEMGC");
      if (memGc) {
        RLOG("%s: too little memory left for the remake room (%llu MB); the GameCube room is drawn", room.c_str(),
             (unsigned long long)(rperf::memoryLeft() >> 20));
        sRoomName.clear();
        sRoom = nullptr;
        return 0;
      }
      rperf::setMemoryTight();
      RLOG("%s: little memory left (%llu MB): the remake room's textures at %d from here on", room.c_str(),
           (unsigned long long)(rperf::memoryLeft() >> 20), rperf::texCap());
    }
    sRoomModel = loadModel(field / (room + ".bfres.zst"),
                           {tex / "common" / (area + ".bntx.zst"), tex / "dispos" / (room + ".bntx.zst"),
                            tex / "common" / "default.bntx.zst"},
                           true);
    if (sRoomModel) {
      prewarm(*sRoomModel);
      poseEval(*sRoomModel, nullptr, 0, sRoomPose, sRoomWorld);
      sSweepBase.clear(); // (the last mesh's: nothing to put back)
      disposLoad(room);
      sDisposRoom = room + "/" + sRoom->map;
      grassLoad(room);
      roomLight(true);
    }
  }
  if (sRoomModel) {
    // the placed objects: the GameCube room's own table when the remake has one for it and it isn't the mesh's (the
    // remake's MapId draws las_06 with las_02's mesh and las_06's own doors), else the mesh's (rsh_00_a -> rsh_00).
    // Loaded again when the GameCube room changes, as its claims leave different records out.
    std::string disp = sRoom->remake;
    if (const std::string m = std::string(sRoom->map).substr(0, 6);
        m != disp && fs::exists(fs::path(root()) / "data" / "map" / m / "data_Mobj.elf.zst")) {
      disp = m;
    }
    if (disp + "/" + sRoom->map != sDisposRoom) {
      disposLoad(disp);
      sDisposRoom = disp + "/" + sRoom->map;
      lampsAttach(); // (the object-local lamps ride on the new records)
    }
    roomLight(false); // (another GameCube room on the same remake room: rsh_00_a -> rsh_00_c)
    hideSetup();
  }
  if (!sRoomModel) {
    sRoom = nullptr;
    roomFxClear();
  }
  rperf::setRoom(sRoomName.c_str());
  rperf::roomTime(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - roomT0).count(),
                  map);
  return sRoom != nullptr ? 1 : 0;
}

int portRemake3dRoomSkip(const char* name) {
  if (sInBattleStage) {
    return stageSkip(name);
  }
  if (sRoom == nullptr || !sRoomModel) {
    return 0;
  }
  if (sSkipQuiet && sSweepAskAll) {
    return 0; // (the sweep asks a part's box whether kept or not: sweepPair)
  }
  if ((!sHideLinks.empty() || !sPlacedGate.empty()) && !sSkipQuiet) {
    sPartSeen[name] = sStatFrame; // drawn by the game this frame (the remake's bones that follow it show)
  }
  if (const char* e = envGet("TTYD_REMAKE_MAP_BOTH"); e != nullptr && e[0] == '1') {
    return 0; // tests: both drawn, to line them up
  }
  // tests: $TTYD_REMAKE_KEEPDROP="Part,Group2" leaves these out (a group takes its parts), though kept (an A/B for
  // which kept GameCube part sits under a spoiled spot)
  static const std::string keepDrop = [] {
    const char* e = envGet("TTYD_REMAKE_KEEPDROP");
    return e != nullptr ? "," + std::string(e) + "," : std::string();
  }();
  if (!keepDrop.empty() && keepDrop.find("," + std::string(name) + ",") != std::string::npos) {
    return 1;
  }
  // tests: $TTYD_REMAKE_KEEPMORE="Part,Part2" keeps these as the GameCube's too (an A/B for a dropped keep row)
  static const std::string keepMore = [] {
    const char* e = envGet("TTYD_REMAKE_KEEPMORE");
    return e != nullptr ? "," + std::string(e) + "," : std::string();
  }();
  if (!keepMore.empty() && keepMore.find("," + std::string(name) + ",") != std::string::npos) {
    return 0;
  }
  for (const char* const* k = sRoom->keep; k != nullptr && *k != nullptr; k++) {
    if (std::strcmp(*k, name) == 0) {
      return rmat::keepGc(sRoomName.c_str(), name) ? 0 : 1; // (or the remake's water stands for it)
    }
  }
  if (sClaimKept.count(name) != 0) {
    return 0; // inside a claimed record (sClaimed): the GameCube's draws it
  }
  return 1;
}

void portRemake3dGcDrawn(const char* name, const char* kept) {
  if (name == nullptr) {
    return;
  }
  if (taudit::on()) {
    taudit::gcNow.insert(name);
  }
  const std::string by = kept != nullptr ? kept : name;
  if (sInBattleStage) {
    if (!sTheatre) {
      gcDrawLog("room", "-", "no remake stage for this battle");
      return;
    }
    bool listed = false;
    for (const char* const* k = kStageKeep; *k != nullptr && !listed; k++) {
      listed = std::strcmp(*k, by.c_str()) == 0;
    }
    gcDrawLog("stage", name, listed ? "stage keep list" : "no stage piece takes it");
    return;
  }
  if (sRoom == nullptr || !sRoomModel) {
    gcDrawLog("room", "-", sRoom == nullptr ? "no remake room" : "remake room model missing");
    return;
  }
  if (envOn("TTYD_REMAKE_MAP_BOTH") || envGet("TTYD_REMAKE_KEEPMORE") != nullptr) {
    gcDrawLog("part", name, "test switch (MAP_BOTH/KEEPMORE)");
    return;
  }
  for (const char* const* k = sRoom->keep; k != nullptr && *k != nullptr; k++) {
    if (by == *k) {
      gcDrawLog("part", name,
                std::string(rmat::isGcWater(*k) ? "keep list, GameCube water" : "keep list") +
                    (by != name ? " (via " + by + ")" : std::string()));
      return;
    }
  }
  if (sClaimKept.count(by) != 0) {
    gcDrawLog("part", name, "claimed record or house door" + (by != name ? " (via " + by + ")" : std::string()));
    return;
  }
  gcDrawLog("part", name, "unexplained" + (by != name ? " (via " + by + ")" : std::string()));
}

int portRemake3dSeeUnmark(const char* name, int alpha) {
  (void)name;
  (void)alpha;
  return 0; // (no pass over the frame reads marks in its alpha)
}

void portRemake3dRoomFade(const char* name, const char* path, float (*world)[4], const float* bbMin, const float* bbMax,
                          int alpha, int scripted) {
  if (sInBattleStage || sRoom == nullptr || !sRoomModel || name == nullptr || world == nullptr || bbMin == nullptr ||
      bbMax == nullptr) {
    return;
  }
  if (taudit::on()) {
    taudit::drawNow.insert("fade:" + std::string(name) + ":" + std::to_string(alpha));
  }
  RegionSeen& seen = sRegionSeen[name];
  seen.lo = std::min(seen.lo, alpha);
  seen.hi = std::max(seen.hi, alpha);
  // (glows, shadows, dust and clouds are see-through by nature, not walls: cover.py's list)
  const char* why = nullptr;
  std::string low = name;
  for (char& c : low) {
    c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  }
  for (const char* skip : {"kage", "hokori", "shadow", "kumo", "hikari", "light"}) {
    if (low.find(skip) != std::string::npos) {
      why = "glow/shadow/dust/cloud by name";
      break;
    }
  }
  RegionBox r;
  worldBox(world, bbMin, bbMax, r.lo, r.hi);
  r.alpha = float(std::clamp(alpha, 0, 255)) / 255.0f;
  // flat parts (aji_00 S_hosi is one z) padded to 15 deep about their middle
  float d[3];
  int thin = 0;
  for (int k = 0; k < 3; k++) {
    if (r.hi[k] - r.lo[k] < 15.0f) {
      const float c = (r.lo[k] + r.hi[k]) * 0.5f;
      r.lo[k] = c - 7.5f;
      r.hi[k] = c + 7.5f;
    }
    d[k] = r.hi[k] - r.lo[k];
    thin = d[k] < d[thin] ? k : thin;
  }
  // only slabs: a wall, a door, a pane (thin <= 40, each other side <= 600); not see-through enough, or gone: none
  // and upright ones: a slab thin in y is a floor or a ceiling, which the GameCube never fades to see through
  // (aaa_00's ground-wide pCube242: its grass went flat teal)
  const bool slab = d[thin] <= 40.0f && d[(thin + 1) % 3] <= 600.0f && d[(thin + 2) % 3] <= 600.0f && thin != 1;
  // then a wall or door (judged), or a part whose alpha is driven at run time; never constant-alpha scenery
  const char* wall = regionWall(sRoomName, path);
  char driven[48] = "";
  if (seen.hi > seen.lo) {
    std::snprintf(driven, sizeof(driven), "alpha changes at run time"); // (the range: its "a" over the log lines)
  } else if (scripted) {
    std::snprintf(driven, sizeof(driven), "script colour alpha");
  }
  std::string reason;
  if (why == nullptr && !slab) {
    why = thin == 1 && d[thin] <= 40.0f ? "floor/ceiling (thin in y)" : "not a slab (thin > 40 or a side > 600)";
  }
  if (why == nullptr && (alpha <= 0 || alpha >= 230)) {
    why = alpha <= 0 ? "gone (a0)" : "near opaque (a >= 230)";
  }
  if (why == nullptr && wall == nullptr && driven[0] == '\0') {
    why = "constant-alpha scenery (not a judged wall/door, alpha not driven)";
  }
  if (why == nullptr) {
    reason = wall != nullptr ? std::string("judged wall/door group ") + wall : std::string(driven);
    if (wall != nullptr && driven[0] != '\0') {
      reason += std::string(", ") + driven;
    }
  } else {
    reason = why;
  }
  const bool keep = why == nullptr;
  if (seen.verdict != int(keep) || seen.why != reason) {
    // (once per part, and again when its verdict or reason changes: a wall a script starts to fade)
    seen.verdict = int(keep);
    seen.why = reason;
    RLOG("region %s %s %s a%d box %.0f %.0f %.0f .. %.0f %.0f %.0f: %s [%s]", keep ? "kept" : "dropped",
         sRoomName.c_str(), name, alpha, r.lo[0], r.lo[1], r.lo[2], r.hi[0], r.hi[1], r.hi[2], reason.c_str(),
         path != nullptr ? path : "");
  }
  // (once each: split screen's second view, stereo's second eye and an in-between frame draw the part again)
  const bool again = std::any_of(sRegionNext.begin(), sRegionNext.end(), [&r](const RegionBox& o) {
    return std::memcmp(o.lo, r.lo, sizeof(r.lo)) == 0 && std::memcmp(o.hi, r.hi, sizeof(r.hi)) == 0;
  });
  if (keep && !again && sRegionNext.size() < 64) {
    sRegionNext.push_back(r);
  }
}

// Flip to 3D (pixl_flip3d_pc.c): a box of the room between the flipped eye and Mario, faded this frame (no verdict:
// it is the camera's fade, not a wall's; drawn by the same region passes)
void portRemake3dFlipRegion(const float* lo, const float* hi, int alpha) {
  if (sInBattleStage || sRoom == nullptr || !sRoomModel || lo == nullptr || hi == nullptr || sRegionNext.size() >= 64) {
    return;
  }
  RegionBox r;
  for (int k = 0; k < 3; k++) {
    r.lo[k] = lo[k];
    r.hi[k] = hi[k];
  }
  r.alpha = float(std::clamp(alpha, 0, 255)) / 255.0f;
  sRegionNext.push_back(r);
}

// a placed record's world box at rest, with its shapes' boxes (claim keep, houses)
void recordBox(const Dispos& d, Model& m, Mtx room0, ClaimBox& cb) {
  const float one[3] = {1.0f, 1.0f, 1.0f};
  const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                        d.rot[2] * 3.14159265f / 180.0f};
  Mtx local, place;
  eulerMtx(one, rad, d.pos, local);
  PSMTXConcat(room0, local, place);
  cb.shapes.clear();
  worldBox(place, m.bbMin, m.bbMax, cb.lo, cb.hi);
  Pose pose;
  std::vector<std::array<float, 12>> rest;
  poseEval(m, nullptr, 0, pose, rest);
  for (const Shape& s : m.shapes) {
    if (s.skin >= 2 || size_t(s.bone) >= rest.size()) {
      continue; // (smooth-skinned: its bounds are not in one bone's space)
    }
    Mtx w, pw;
    std::memcpy(w, rest[size_t(s.bone)].data(), sizeof(Mtx));
    PSMTXConcat(place, w, pw);
    float slo[3], shi[3];
    worldBox(pw, s.lo, s.hi, slo, shi);
    cb.shapes.push_back({slo[0], slo[1], slo[2], shi[0], shi[1], shi[2]});
  }
}

// how much of a part's box (0..1; each side at least 2 units: walls and planes are thin) the record's shapes, each
// grown by 3 units, cover (overlaps counted twice: an upper bound, stopped at `enough`)
double shapeCover(const ClaimBox& cb, const float* lo, const float* hi, double enough) {
  double vol = 1.0, covered = 0.0;
  float plo[3], phi[3];
  for (int k = 0; k < 3; k++) {
    const float mid = 0.5f * (lo[k] + hi[k]), half = std::fmax(1.0f, 0.5f * (hi[k] - lo[k]));
    plo[k] = mid - half;
    phi[k] = mid + half;
    vol *= double(phi[k] - plo[k]);
  }
  for (const auto& sb : cb.shapes) {
    double v = 1.0;
    for (int k = 0; k < 3 && v > 0.0; k++) {
      const float a = std::fmax(plo[k], sb[size_t(k)] - 3.0f), b = std::fmin(phi[k], sb[size_t(k) + 3] + 3.0f);
      v *= b > a ? double(b - a) : 0.0;
    }
    covered += v;
    if (covered >= enough * vol) {
      break;
    }
  }
  return covered / vol;
}

// a drawn house's triangles at rest, in world units, binned in x/z cells (houseShare)
void houseTris(const Dispos& d, const Model& m, Mtx room0, ClaimBox& cb) {
  const float one[3] = {1.0f, 1.0f, 1.0f};
  const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                        d.rot[2] * 3.14159265f / 180.0f};
  Mtx local, place;
  eulerMtx(one, rad, d.pos, local);
  PSMTXConcat(room0, local, place);
  Pose pose;
  std::vector<std::array<float, 12>> rest;
  poseEval(m, nullptr, 0, pose, rest);
  cb.tris.clear();
  for (const Shape& s : m.shapes) {
    if (s.skin >= 2 || size_t(s.bone) >= rest.size() || s.pos.empty()) {
      continue;
    }
    Mtx w, pw;
    std::memcpy(w, rest[size_t(s.bone)].data(), sizeof(Mtx));
    PSMTXConcat(place, w, pw);
    const size_t nv = s.pos.size() / 3;
    for (size_t i = 0; i + 2 < s.idx.size(); i += 3) {
      std::array<float, 9> t;
      bool ok = true;
      for (int c = 0; c < 3 && ok; c++) {
        const uint32_t v = s.idx[i + size_t(c)];
        ok = v < nv;
        if (ok) {
          const float* p = &s.pos[size_t(v) * 3];
          for (int r = 0; r < 3; r++) {
            t[size_t(c * 3 + r)] = pw[r][0] * p[0] + pw[r][1] * p[1] + pw[r][2] * p[2] + pw[r][3];
          }
        }
      }
      if (ok) {
        cb.tris.push_back(t);
      }
    }
  }
  cb.nx = std::max(1, int(std::ceil((cb.hi[0] - cb.lo[0] + 2.0f) / cb.cell)));
  cb.nz = std::max(1, int(std::ceil((cb.hi[2] - cb.lo[2] + 2.0f) / cb.cell)));
  cb.cells.assign(size_t(cb.nx) * size_t(cb.nz), {});
  for (uint32_t i = 0; i < uint32_t(cb.tris.size()); i++) {
    const auto& t = cb.tris[i];
    const float x0 = std::fmin(t[0], std::fmin(t[3], t[6])), x1 = std::fmax(t[0], std::fmax(t[3], t[6]));
    const float z0 = std::fmin(t[2], std::fmin(t[5], t[8])), z1 = std::fmax(t[2], std::fmax(t[5], t[8]));
    const int i0 = std::clamp(int((x0 - cb.lo[0] + 1.0f) / cb.cell), 0, cb.nx - 1);
    const int i1 = std::clamp(int((x1 - cb.lo[0] + 1.0f) / cb.cell), 0, cb.nx - 1);
    const int k0 = std::clamp(int((z0 - cb.lo[2] + 1.0f) / cb.cell), 0, cb.nz - 1);
    const int k1 = std::clamp(int((z1 - cb.lo[2] + 1.0f) / cb.cell), 0, cb.nz - 1);
    for (int k = k0; k <= k1; k++) {
      for (int j = i0; j <= i1; j++) {
        cb.cells[size_t(k) * size_t(cb.nx) + size_t(j)].push_back(i);
      }
    }
  }
}

// squared distance from p to triangle t (Ericson's closest point)
float triDist2(const std::array<float, 9>& t, const float* p) {
  const float* a = &t[0];
  const float* b = &t[3];
  const float* c = &t[6];
  float ab[3], ac[3], ap[3], q[3];
  for (int k = 0; k < 3; k++) {
    ab[k] = b[k] - a[k];
    ac[k] = c[k] - a[k];
    ap[k] = p[k] - a[k];
  }
  auto dot = [](const float* u, const float* v) { return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]; };
  auto at = [&](const float* o, float s, const float* u, float r, const float* v) {
    for (int k = 0; k < 3; k++) {
      q[k] = o[k] + s * u[k] + r * v[k];
    }
  };
  const float d1 = dot(ab, ap), d2 = dot(ac, ap);
  if (d1 <= 0 && d2 <= 0) {
    at(a, 0, ab, 0, ac);
  } else {
    float bp[3], cp[3];
    for (int k = 0; k < 3; k++) {
      bp[k] = p[k] - b[k];
      cp[k] = p[k] - c[k];
    }
    const float d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
    const float vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
    if (d3 >= 0 && d4 <= d3) {
      at(b, 0, ab, 0, ac);
    } else if (d6 >= 0 && d5 <= d6) {
      at(c, 0, ab, 0, ac);
    } else if (vc <= 0 && d1 >= 0 && d3 <= 0) {
      at(a, d1 / (d1 - d3), ab, 0, ac);
    } else if (vb <= 0 && d2 >= 0 && d6 <= 0) {
      at(a, 0, ab, d2 / (d2 - d6), ac);
    } else if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
      const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
      float bc[3];
      for (int k = 0; k < 3; k++) {
        bc[k] = c[k] - b[k];
      }
      at(b, w, bc, 0, ac);
    } else {
      const float den = 1.0f / (va + vb + vc);
      at(a, vb * den, ab, vc * den, ac);
    }
  }
  return (q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]);
}

// does the ray from p along axis `ax` (0 x, 1 y, 2 z), sign `sg`, cross triangle t
bool triRay(const std::array<float, 9>& t, const float* p, int ax, float sg) {
  float dir[3] = {0, 0, 0};
  dir[ax] = sg;
  float e1[3], e2[3], s[3];
  for (int k = 0; k < 3; k++) {
    e1[k] = t[size_t(3 + k)] - t[size_t(k)];
    e2[k] = t[size_t(6 + k)] - t[size_t(k)];
    s[k] = p[k] - t[size_t(k)];
  }
  const float h[3] = {dir[1] * e2[2] - dir[2] * e2[1], dir[2] * e2[0] - dir[0] * e2[2],
                      dir[0] * e2[1] - dir[1] * e2[0]};
  const float a = e1[0] * h[0] + e1[1] * h[1] + e1[2] * h[2];
  if (std::fabs(a) < 1e-8f) {
    return false;
  }
  const float f = 1.0f / a;
  const float u = f * (s[0] * h[0] + s[1] * h[1] + s[2] * h[2]);
  if (u < 0.0f || u > 1.0f) {
    return false;
  }
  const float qv[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
  const float v = f * (dir[0] * qv[0] + dir[1] * qv[1] + dir[2] * qv[2]);
  if (v < 0.0f || u + v > 1.0f) {
    return false;
  }
  return f * (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) > 0.0f;
}

// how many of 9 points through a GameCube part's box (its middle, and the 8 at a quarter in from its corners) are
// the house's: within 6 units of its triangles (a wall, frame or roof the remake's draws in its place), or shut in by
// it (a ray up and three of the four level rays cross it: inside or under its walls). A planter, a flower bed or a
// hanging basket outside the walls is neither.
int houseShare(const ClaimBox& cb, const float* lo, const float* hi) {
  if (cb.cells.empty()) {
    return 9;
  }
  const float near2 = 6.0f * 6.0f;
  auto cellOf = [&](float v, int ax, int n) { return std::clamp(int((v - cb.lo[ax] + 1.0f) / cb.cell), 0, n - 1); };
  int got = 0;
  for (int s = 0; s < 9; s++) {
    float p[3];
    for (int k = 0; k < 3; k++) {
      const float f = s == 0 ? 0.5f : (((s - 1) >> k) & 1) ? 0.75f : 0.25f;
      p[k] = lo[k] + f * (hi[k] - lo[k]);
    }
    if (p[0] < cb.lo[0] - 6.0f || p[0] > cb.hi[0] + 6.0f || p[2] < cb.lo[2] - 6.0f || p[2] > cb.hi[2] + 6.0f) {
      continue;
    }
    const int ci = cellOf(p[0], 0, cb.nx), ck = cellOf(p[2], 2, cb.nz);
    bool mine = false;
    for (int k = std::max(0, ck - 1); k <= std::min(cb.nz - 1, ck + 1) && !mine; k++) {
      for (int j = std::max(0, ci - 1); j <= std::min(cb.nx - 1, ci + 1) && !mine; j++) {
        for (uint32_t t : cb.cells[size_t(k) * size_t(cb.nx) + size_t(j)]) {
          if (triDist2(cb.tris[t], p) <= near2) {
            mine = true;
            break;
          }
        }
      }
    }
    if (!mine) {
      auto hitIn = [&](int j, int k, int ax, float sg) {
        for (uint32_t t : cb.cells[size_t(k) * size_t(cb.nx) + size_t(j)]) {
          if (triRay(cb.tris[t], p, ax, sg)) {
            return true;
          }
        }
        return false;
      };
      if (hitIn(ci, ck, 1, 1.0f)) {
        int level = 0;
        for (int dir = 0; dir < 4; dir++) {
          const int ax = dir < 2 ? 0 : 2;
          const int st = (dir & 1) ? -1 : 1;
          bool hit = false;
          if (ax == 0) {
            for (int j = ci; j >= 0 && j < cb.nx && !hit; j += st) {
              hit = hitIn(j, ck, 0, float(st));
            }
          } else {
            for (int k = ck; k >= 0 && k < cb.nz && !hit; k += st) {
              hit = hitIn(ci, k, 2, float(st));
            }
          }
          level += hit ? 1 : 0;
        }
        mine = level >= 3;
      }
    }
    got += mine ? 1 : 0;
  }
  return got;
}

int portRemake3dRoomSwap(const char* name, float (*world)[4], const float* bbMin, const float* bbMax) {
  static const bool waterLog = envOn("TTYD_REMAKE_WATERLOG");
  if (waterLog && name != nullptr && bbMin != nullptr && bbMax != nullptr && rmat::isGcWater(name)) {
    static std::set<std::string> logged;
    if (logged.insert(sRoomName + "/" + name).second) {
      float lo[3], hi[3];
      worldBox(world, bbMin, bbMax, lo, hi);
      RLOG("waterbox gc %s %s %.1f %.1f %.1f %.1f %.1f %.1f", sRoomName.c_str(), name, lo[0], lo[1], lo[2], hi[0],
           hi[1], hi[2]);
    }
  }
  if (name != nullptr && !sWatchPart.empty() && sWatchPart == name) {
    sWatchSeen = sStatFrame; // (every drawn part and the groups above it pass here: aji_04's quiz set)
  }
  if (sRoom != nullptr && name != nullptr && !sRootFollow.empty() && sRootFollow == name) {
    PSMTXCopy(world, sRootNow);
    if (!sRootBaseOk) {
      PSMTXCopy(world, sRootBase);
      sRootBaseOk = true;
    }
  }
  if (bbMin == nullptr || bbMax == nullptr) {
    return 0; // (a group above a drawn part: followed only)
  }
  static const bool claimKeepOff = [] {
    const char* e = envGet("TTYD_REMAKE_CLAIMKEEP");
    return e != nullptr && e[0] == '0';
  }();
  if (!claimKeepOff && !sClaimed.empty() && name != nullptr && sRoom != nullptr && !sInBattleStage) {
    static unsigned tried = ~0u;
    if (!sClaimBoxesOk && sClaimRoom0Ok && tried != sStatFrame) {
      tried = sStatFrame;
      const std::string area = sRoomName.substr(0, sRoomName.find('_'));
      const std::string tex =
          "graphics/textures/common/" + area + ";graphics/textures/gobj;graphics/textures/common/default";
      std::vector<ClaimBox> boxes;
      bool all = true;
      for (const Dispos& c : sClaimed) {
        Model* m = modelFor(c.model, tex.c_str(), true);
        if (m == nullptr) {
          all = false;
          break;
        }
        ClaimBox cb;
        recordBox(c, *m, sClaimRoom0, cb);
        boxes.push_back(cb);
        RLOG("claim box %s %s %.0f %.0f %.0f .. %.0f %.0f %.0f", sRoomName.c_str(), c.record.c_str(), cb.lo[0],
             cb.lo[1], cb.lo[2], cb.hi[0], cb.hi[1], cb.hi[2]);
      }
      if (all) {
        sClaimBoxes.swap(boxes);
        sClaimBoxesOk = true;
      }
    }
    if (sClaimBoxesOk && sClaimKept.count(name) == 0 && sClaimNot.count(name) == 0) {
      float lo[3], hi[3];
      worldBox(world, bbMin, bbMax, lo, hi);
      static const bool shapeOff = [] {
        const char* e = envGet("TTYD_REMAKE_CLAIMSHAPE");
        return e != nullptr && e[0] == '0';
      }();
      for (const ClaimBox& cb : sClaimBoxes) {
        bool in = true;
        for (int k = 0; k < 3 && in; k++) {
          const float pad = 5.0f + 0.05f * (cb.hi[k] - cb.lo[k]);
          in = lo[k] >= cb.lo[k] - pad && hi[k] <= cb.hi[k] + pad;
        }
        if (in && !shapeOff && !cb.shapes.empty()) {
          // most of the part inside the record's shapes: a house's walls, frames and roofs are; a barrel standing in
          // the street is not
          const double cover = shapeCover(cb, lo, hi, 0.5);
          if (cover < 0.5) {
            in = false;
            static std::set<std::string> told;
            if (told.insert(sRoomName + "/" + name).second) {
              RLOG("claim skip %s %s (in a claimed record's box, not its shapes: %.0f%%)", sRoomName.c_str(), name,
                   100.0 * cover);
            }
          }
        }
        if (in) {
          sClaimKept.insert(name);
          RLOG("claim keep %s %s (inside a claimed record)", sRoomName.c_str(), name);
          break;
        }
      }
      if (sClaimKept.count(name) == 0) {
        sClaimNot.insert(name);
      }
    }
  }
  // the remake's drawn houses (houseRecord): a GameCube part their shapes cover is left out (the GameCube's house
  // drew over or through the remake's), but for the GameCube's doors inside a house's box, kept so the scripts'
  // swings show: door follow pairs the house's "Door" leaves with them and leaves the parts out (doorApply)
  if (!houseClaimOld() && name != nullptr && sRoom != nullptr && !sInBattleStage && sClaimRoom0Ok &&
      sClaimKept.count(name) == 0) {
    if (sHouseCovered.count(name) != 0) {
      return 1;
    }
    // $TTYD_REMAKE_HOUSETRI=0: the shape boxes alone (props outside the walls left out too)
    static const bool houseBoxOnly = [] {
      const char* e = envGet("TTYD_REMAKE_HOUSETRI");
      return e != nullptr && e[0] == '0';
    }();
    if (sHouseDoorNot.count(name) == 0) {
      if (!sHouseBoxesOk) {
        const std::string area = sRoomName.substr(0, sRoomName.find('_'));
        const std::string tex =
            "graphics/textures/common/" + area + ";graphics/textures/gobj;graphics/textures/common/default";
        std::vector<ClaimBox> boxes;
        bool all = true;
        for (const Dispos& d : sDispos) {
          if (!houseRecord(d.record)) {
            continue;
          }
          Model* m = modelFor(d.model, tex.c_str(), true);
          if (m == nullptr) {
            all = false;
            break;
          }
          boxes.emplace_back();
          recordBox(d, *m, sClaimRoom0, boxes.back());
          if (!houseBoxOnly) {
            houseTris(d, *m, sClaimRoom0, boxes.back());
          }
        }
        if (all) {
          sHouseBoxes.swap(boxes);
          sHouseBoxesOk = true;
        }
      }
      if (sHouseBoxesOk) {
        std::string low = name;
        for (char& ch : low) {
          ch = char(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
        }
        const bool doorish = low.find("doa") != std::string::npos || low.find("door") != std::string::npos ||
                             low.find("tobira") != std::string::npos;
        float lo[3], hi[3];
        worldBox(world, bbMin, bbMax, lo, hi);
        int verdict = 0; // 1 a house's door (kept), 2 covered by a house (left out)
        for (const ClaimBox& cb : sHouseBoxes) {
          bool in = true;
          for (int k = 0; k < 3 && in; k++) {
            in = lo[k] >= cb.lo[k] - 10.0f && hi[k] <= cb.hi[k] + 10.0f;
          }
          if (in && doorish) {
            verdict = 1;
            break;
          }
          if (!doorish && shapeCover(cb, lo, hi, 0.5) >= 0.5) {
            // and most of it on the house's walls or shut in by them, not just inside its shapes' boxes
            const int share = houseBoxOnly ? 9 : houseShare(cb, lo, hi);
            if (share >= 5) {
              verdict = 2;
              break;
            }
            static std::set<std::string> told;
            if (told.insert(sRoomName + "/" + name).second) {
              RLOG("house outside %s %s (%d of 9 points on or in the house: kept)", sRoomName.c_str(), name, share);
            }
          }
        }
        if (verdict == 1) {
          sClaimKept.insert(name);
          RLOG("house door keep %s %s (its house's door follows it)", sRoomName.c_str(), name);
        } else if (verdict == 2) {
          sHouseCovered.insert(name);
          RLOG("house covers %s %s (the remake's house draws it)", sRoomName.c_str(), name);
          return 1;
        } else {
          sHouseDoorNot.insert(name);
        }
      }
    }
  }
  if (sDoorState == 2 && sDoorDrawn == sStatFrame && !sInBattleStage && sRoom != nullptr && name != nullptr &&
      sDoorHide.count(name) != 0) {
    return 1; // a door the remake's placed door stands for, its leaves following this part (doorApply)
  }
  if (name != nullptr) {
    Vec c = {(bbMin[0] + bbMax[0]) * 0.5f, bbMin[1], (bbMin[2] + bbMax[2]) * 0.5f}, wc;
    PSMTXMultVec(world, &c, &wc);
    sLeafName = name;
    sLeafPos[0] = wc.x;
    sLeafPos[1] = wc.y;
    sLeafPos[2] = wc.z;
    // a flower: a part with a row in its room's read flowers (flowersOf), in an area with flowered tufts
    static std::string kindRoom;
    static const DecoKind* roomKind = nullptr;
    if (kindRoom != sRoomName) {
      kindRoom = sRoomName;
      roomKind = nullptr;
      for (const DecoKind& k : kDecoKinds) {
        if (sRoomName.compare(0, std::strlen(k.area), k.area) == 0) {
          roomKind = &k;
        }
      }
    }
    if (sRoom != nullptr && roomKind != nullptr) {
      if (const FlowerColour* f = flowerRow(sRoomName, name); f != nullptr) {
        Deco& d = sDecos[sLeafName];
        d.kind = roomKind;
        d.colour = f;
        std::memcpy(d.pos, sLeafPos, sizeof(sLeafPos));
        d.frame = sStatFrame;
      }
    }
  }
  if (sDoorState == 2 && !sSweepHide.empty() && !sInBattleStage && sRoom != nullptr && sRoomModel && name != nullptr &&
      sSweepHide.count(name) != 0 && !envOn("TTYD_REMAKE_MAP_BOTH")) {
    if (const auto it = sSweepSee.find(name); it != sSweepSee.end()) {
      portRemake3dRoomFade(name, name, world, bbMin, bbMax, it->second, 0); // (its name as the path: a judged door keeps its fade)
    }
    return 1; // the sweep: a remake room piece follows this part, or the room's mesh covers it (sweepPair)
  }
  if (sInBattleStage || sRoom == nullptr || !sRoomModel || sRoom->swaps == nullptr || name == nullptr) {
    return 0;
  }
  if (const char* e = envGet("TTYD_REMAKE_MAP_BOTH"); e != nullptr && e[0] == '1') {
    return 0;
  }
  for (const Swap* sw = sRoom->swaps; sw->part != nullptr; sw++) {
    if (std::strcmp(sw->part, name) != 0) {
      continue;
    }
    if (sw->model == nullptr || sw->model[0] == '\0') {
      return 1; // left out: another swap's model stands for it
    }
    // its place: the GameCube object's matrix, at its bounds' bottom middle, raised by dy (and moved by dx, dz)
    Mtx w, t;
    PSMTXTrans(t, (bbMin[0] + bbMax[0]) * 0.5f + sw->dx, bbMin[1] + sw->dy, (bbMin[2] + bbMax[2]) * 0.5f + sw->dz);
    PSMTXConcat(world, t, w);
    for (Placed& pl : sPlaced) {
      if (pl.swap == sw) {
        std::memcpy(pl.at.data(), w, sizeof(Mtx));
        pl.frame = sStatFrame;
        return 1;
      }
    }
    Placed pl{sw, {}, sStatFrame};
    std::memcpy(pl.at.data(), w, sizeof(Mtx));
    sPlaced.push_back(pl);
    return 1;
  }
  return 0;
}

int portRemake3dFrame(void) {
  // the statistics roll over here, once a frame
  sModelUs = sModelAcc;
  sMapUs = sMapAcc;
  sModelAcc = sMapAcc = 0;
  rperf::frame(sModelUs, sMapUs); // ($TTYD_REMAKE_PERF=1: the second's line and the spikes)
  if (sBntxKeepFrames > 0 && --sBntxKeepFrames == 0) {
    sBntxKeep.clear(); // (the new room's objects hold what they read)
  }
  sStatDrawn = sShapesDrawn;
  sStatCulled = sShapesCulled;
  if (static const bool dlLog = envOn("TTYD_REMAKE_DLLOG"); dlLog && sStatFrame % 300 == 0) {
    RLOG("display lists %s frame %u: %.0f KB drawn", sRoomName.c_str(), sStatFrame, double(sDlBytes[0]) / 1024.0);
  }
  sDlBytes[0] = sDlBytes[1] = 0;
  sShapesDrawn = sShapesCulled = 0;
  portRemake3dSubParamsTick(); // (the sub render params' blend and the battle stage's timed switches)
  // the names arriving late (a first launch after linking or after an update made them again on the bridge's
  // thread while the game drew): every miss looked up by a key no name answered yet is forgotten once, so the rows
  // drawn as the GameCube's (Goombella, NPCs, enemies) and the animations picked without their names (Mario's
  // hammer swings) are looked up again. One flag read a frame; $TTYD_REMAKE_NAMES_RETRY=0: as before
  static bool namesSeen = false;
  if (!namesSeen && rtNamesReady() != 0) {
    namesSeen = true;
    static const bool retryOff = envOff("TTYD_REMAKE_NAMES_RETRY");
    if (!retryOff) {
      size_t picks = 0;
      for (auto& [path, m] : sModels) {
        picks += m->animPick.size();
        m->animPick.clear();
      }
      if (!sModelMissing.empty() || !sRowCovered.empty() || picks > 0) {
        RLOG("names ready: the models and animations missed before them are tried again (%zu models missed, %zu "
             "rows' cover, %zu animation picks)",
             sModelMissing.size(), sRowCovered.size(), picks);
      }
      sModelMissing.clear();
      sRowCovered.clear();
      rfx3d::fxModelsForgetMissing();
    }
  }
  if (++sStatFrame % 600 == 0 && (sModelUs > 0 || sMapUs > 0)) {
    RLOG("frame cost: model %.0f us, room %.0f us; shapes %u drawn, %u culled", sModelUs, sMapUs, sStatDrawn,
         sStatCulled);
  }
  // the see-through regions the GameCube reported over the last frame's draws, for every draw of this one
  sRegionAll.swap(sRegionNext);
  sRegionNext.clear();
  // the room scripts' states (port/remake_states.h): their prep thread starts as soon as remake rooms are chosen and
  // the player's remake files are the supported release (checked every 30 frames until then)
  if (!statesStarted && sStatFrame % 30 == 1) {
    statesStart();
  }
  if (!mapsOn()) {
    return 0; // (the live toggle's GameCube look: the room or stage stays loaded, undrawn)
  }
  if (sInBattleStage) {
    return sTheatre ? 1 : 0;
  }
  return sRoom != nullptr && sRoomModel ? 1 : 0;
}

int portRemake3dRoomActive(void) { return mapsOn() && ((sRoom != nullptr && sRoomModel) || sInBattleStage) ? 1 : 0; }

// the remake cameras: the extracted remake folder the rooms are read from ("" none)
const char* portRemake3dRootDir(void) { return root().c_str(); }

// the remake cameras (port/remake_roadcam.h): the field room drawn as the remake's now, its row's names and placement
int portRemake3dRoomPlace(const char** map, const char** remake, float place[5]) {
  if (!mapsOn() || sRoom == nullptr || !sRoomModel || sInBattleStage) {
    return 0;
  }
  *map = sRoom->map;
  *remake = sRoom->remake;
  place[0] = sRoom->scale;
  place[1] = sRoom->tx;
  place[2] = sRoom->ty;
  place[3] = sRoom->tz;
  place[4] = sRoom->rotY;
  return 1;
}

// the remake cameras: the house Mario is inside (its light state; houseInside), or NULL
const char* portRemake3dHouseInside(void) { return mapsOn() && sRoom != nullptr && !sInBattleStage ? houseInside() : nullptr; }

// the hybrid collision (port/src/common/remake_collision_pc.c, owned there): the room just set's GameCube map, its
// place as roomDraw places it ($TTYD_REMAKE_MAP_FIT included) and the remake's collision file read whole (malloc'd,
// the caller frees it). Bit 1 of the result: the row hides bones (some remake geometry is not drawn). 0: no room
int portRemake3dRoomCollision(const char** gcMap, float fit[5], unsigned char** data, size_t* size) {
  if (sRoom == nullptr || !sRoomModel || sInBattleStage || root().empty()) {
    return 0;
  }
  float a[5] = {sRoom->scale, sRoom->tx, sRoom->ty, sRoom->tz, sRoom->rotY};
  if (const char* e = envGet("TTYD_REMAKE_MAP_FIT"); e != nullptr) {
    std::sscanf(e, "%f %f %f %f %f", &a[0], &a[1], &a[2], &a[3], &a[4]);
  }
  std::vector<uint8_t> d;
  if (!rtex::readFile((fs::path(root()) / "map" / "field" / (std::string(sRoom->remake) + ".csb.zst")).string(), d) ||
      d.empty()) {
    return 0;
  }
  *data = static_cast<unsigned char*>(std::malloc(d.size()));
  if (*data == nullptr) {
    return 0;
  }
  std::memcpy(*data, d.data(), d.size());
  *size = d.size();
  *gcMap = sRoom->map;
  std::memcpy(fit, a, sizeof(a));
  return 1 | (sRoom->hide != nullptr && sRoom->hide[0] != nullptr ? 2 : 0);
}

// the hybrid collision's placed objects (remake_collision_pc.c): record index of the room's table (sDispos, as
// disposDraw draws it), its own collision file (<model>.csb, read whole, malloc'd) and its place in the GameCube
// room (the room's place x the record's eulerMtx, as disposDraw). Only records drawn as they stand: not scripted or
// swept ones (they follow GameCube parts the game moves), not houses or what belongs to one (their fronts unfold
// and their doors follow the GameCube's), not records the port's code moves. -1: past the end; 0: none for this one
int portRemake3dPlacedCollision(int index, float mtx[3][4], unsigned char** data, size_t* size, const char** record,
                                unsigned long long* movingSync) {
  if (sRoom == nullptr || !sRoomModel || sInBattleStage || root().empty() || index < 0 ||
      size_t(index) >= sDispos.size()) {
    return -1;
  }
  const Dispos& d = sDispos[size_t(index)];
  if (d.scripted || d.swept || !d.group.empty() || houseRecord(d.record) || sRecPlay.count(d.record) != 0 ||
      sRecPlace.count(d.record) != 0) {
    return 0;
  }
  // what moves is left out (the GameCube's own collision stays there): state moves (aji_10's sliding door's open clip; a
  // hologram's hide clip) change its shape when the remake's scripts (which we do not run) say so, and
  // a looping rest move ("C1" with bone keys: gears, fans, swaying parts; idleAnim draws it) takes it away from its
  // rest-pose collision. Per bone, as the remake binds them: a sub-scene "Sync_<N>_..." follows the skeleton's bone
  // named "Sync_<N>..." (its collision sync), every other sub-scene stands with the object. So only the
  // Sync sub-scenes whose bone (or a bone above it) those moves take off its rest pose go (bit N of *movingSync;
  // bit 63: N >= 63 too); a model whose moves keep a bone where it rests keeps that bone's collision (a lamp with a
  // swinging shade, a machine with one turning gear). Read from the model disposDraw draws (the same cache entry),
  // once a model.
  struct Moving {
    bool all = false;
    uint64_t sync = 0;
  };
  static std::unordered_map<std::string, Moving> moving;
  auto st = moving.find(d.model);
  if (st == moving.end()) {
    Moving mv;
    const std::string area = sRoomName.substr(0, sRoomName.find('_'));
    const std::string tex = "graphics/textures/common/" + area + ";graphics/textures/gobj;graphics/textures/common/default";
    if (Model* m = modelFor(d.model, tex.c_str(), true); m != nullptr) {
      std::vector<char> off(m->bones.size(), 0);
      for (const Anim& a : m->anims) {
        const std::string& n = a.name;
        // C<digits>_<anything>_C<digits>
        size_t k = 1;
        bool state = n.size() > 5 && n[0] == 'C' && n[1] >= '0' && n[1] <= '9';
        while (state && k < n.size() && n[k] >= '0' && n[k] <= '9') {
          k++;
        }
        state = state && k < n.size() && n[k] == '_';
        if (state) {
          size_t e = n.size();
          while (e > k && n[e - 1] >= '0' && n[e - 1] <= '9') {
            e--;
          }
          state = e < n.size() && e >= k + 3 && n[e - 1] == 'C' && n[e - 2] == '_';
        }
        const bool idle = n == "C1" && a.loop && a.frames > 1.0f;
        if (!state && !idle) {
          continue;
        }
        // a bone the move takes off its rest pose: its base, or a curve's value at any frame, away from the rest
        // (scale and the rotation's parts by 1/1000, places by 1/100 of a unit)
        const int frames = a.frames > 1.0f ? std::min(int(a.frames), 1024) : 1;
        for (const BoneAnim& ba : a.bones) {
          if (ba.bone < 0 || size_t(ba.bone) >= m->bones.size() || off[size_t(ba.bone)]) {
            continue;
          }
          const Bone& rb = m->bones[size_t(ba.bone)];
          const float rest[10] = {rb.s[0], rb.s[1], rb.s[2], rb.r[0], rb.r[1], rb.r[2], rb.r[3], rb.t[0], rb.t[1], rb.t[2]};
          auto away = [&](int c, float v) { return std::fabs(v - rest[c]) > (c >= 7 ? 0.01f : 0.001f); };
          bool moved = false;
          for (int c = 0; c < 10 && !moved; c++) {
            moved = away(c, ba.base[c]);
          }
          for (const Curve& c : ba.curves) {
            int comp = -1;
            switch (c.target) {
            case 0x04: comp = 0; break;
            case 0x08: comp = 1; break;
            case 0x0C: comp = 2; break;
            case 0x10: comp = 7; break;
            case 0x14: comp = 8; break;
            case 0x18: comp = 9; break;
            case 0x20: comp = 3; break;
            case 0x24: comp = 4; break;
            case 0x28: comp = 5; break;
            case 0x2C: comp = 6; break;
            default: break;
            }
            if (comp < 0) {
              moved = moved || !c.frames.empty(); // (a part we do not read: taken as moving)
            }
            for (int f = 0; f < frames && !moved && comp >= 0; f++) {
              moved = away(comp, c.eval(float(f)));
            }
          }
          off[size_t(ba.bone)] = moved ? 1 : 0;
        }
        // a bone the move shows or hides (a hologram's): gone in one state, so not a wall to keep
        for (const auto& vb : a.visBase) {
          if (vb.first >= 0 && size_t(vb.first) < off.size() && vb.second != m->bones[size_t(vb.first)].visible) {
            off[size_t(vb.first)] = 1;
          }
        }
        for (const auto& vc : a.visCurves) {
          if (vc.first >= 0 && size_t(vc.first) < off.size() && !vc.second.frames.empty()) {
            off[size_t(vc.first)] = 1;
          }
        }
      }
      // under a bone that moves, every bone moves with it
      for (bool grew = true; grew;) {
        grew = false;
        for (size_t i = 0; i < m->bones.size(); i++) {
          const int p = m->bones[i].parent;
          if (!off[i] && p >= 0 && size_t(p) < off.size() && off[size_t(p)]) {
            off[i] = 1;
            grew = true;
          }
        }
      }
      for (size_t i = 0; i < m->bones.size(); i++) {
        const std::string& bn = m->bones[i].name;
        unsigned num = 0;
        if (off[i] && bn.compare(0, 5, "Sync_") == 0 && std::sscanf(bn.c_str() + 5, "%u", &num) == 1) {
          mv.sync |= uint64_t(1) << (num < 63 ? num : 63);
        }
      }
    } else {
      mv.all = true; // (no model: nothing drawn to stand on)
    }
    st = moving.emplace(d.model, mv).first;
  }
  if (st->second.all) {
    return 0;
  }
  *movingSync = st->second.sync;
  std::vector<uint8_t> f;
  if (!rtex::readFile((fs::path(root()) / (d.model + ".csb.zst")).string(), f) || f.empty()) {
    return 0;
  }
  float a[5] = {sRoom->scale, sRoom->tx, sRoom->ty, sRoom->tz, sRoom->rotY};
  if (const char* e = envGet("TTYD_REMAKE_MAP_FIT"); e != nullptr) {
    std::sscanf(e, "%f %f %f %f %f", &a[0], &a[1], &a[2], &a[3], &a[4]);
  }
  Mtx place, t, local;
  PSMTXTrans(place, a[1], a[2], a[3]);
  PSMTXRotRad(t, 'y', a[4] * 3.14159265f / 180.0f);
  PSMTXConcat(place, t, place);
  PSMTXScale(t, a[0], a[0], a[0]);
  PSMTXConcat(place, t, place);
  const float one[3] = {1.0f, 1.0f, 1.0f};
  const float rad[3] = {d.rot[0] * 3.14159265f / 180.0f, d.rot[1] * 3.14159265f / 180.0f,
                        d.rot[2] * 3.14159265f / 180.0f};
  eulerMtx(one, rad, d.pos, local);
  PSMTXConcat(place, local, place);
  *data = static_cast<unsigned char*>(std::malloc(f.size()));
  if (*data == nullptr) {
    return 0;
  }
  std::memcpy(*data, f.data(), f.size());
  *size = f.size();
  std::memcpy(mtx, place, sizeof(Mtx));
  *record = d.record.c_str();
  return 1;
}

int portRemake3dRecordPlay(const char* record, const char* anim, int loop) {
  if (record == nullptr) {
    return 0;
  }
  record = rtNameOf(record);
  anim = rtNameOf(anim);
  if (anim == nullptr || anim[0] == '\0') {
    sRecPlay.erase(record);
  } else {
    sRecPlay[record] = RecPlay{anim, sStatFrame, loop != 0};
  }
  bool placed = false;
  for (const Dispos& d : sDispos) {
    placed = placed || d.record == record;
  }
  RLOG("record %s: %s%s%s", RK(record), anim != nullptr && anim[0] != '\0' ? anim : "at rest", loop != 0 ? " (loop)" : "",
       placed ? "" : " (not placed in this room)");
  return placed ? 1 : 0;
}

// the sweep's "bg": the GameCube's backdrop (bgdrv) left out where the remake room draws a sky of its own
int portRemake3dBgSkip(void) {
  return mapsOn() && !sInBattleStage && sRoom != nullptr && sRoomModel && sSweepSky && keepSweep("bg") ? 1 : 0;
}

int portRemake3dRecordPlace(const char* record, float (*world)[4]) {
  if (record == nullptr || sInBattleStage) {
    return 0;
  }
  record = rtNameOf(record);
  RecPlace& rp = sRecPlace[record]; // (asked once: from now on disposDraw keeps it)
  // drawn this frame or the last (the caller may draw before or after the room in a frame)
  if (!rp.drawn || rp.frame + 1 < sStatFrame) {
    return 0;
  }
  std::memcpy(world, rp.place.data(), sizeof(Mtx));
  return 1;
}

int portRemake3dFloorNear(float x, float y, float z, float range, float* floorY, const char** mat) {
  return sInBattleStage ? 0 : floorNear(x, y, z, range, floorY, mat);
}

int portRemake3dSegmentHit(const float* from, const float* to, float* t, const char** mat) {
  return sInBattleStage ? 0 : segmentHit(from, to, t, mat);
}

// the room set's post values for bloom_aurora.c: the bloom threshold as the shown frame has it and its strength
// (0..1; 0 when the threshold shows as white: only emissive things would bloom), and a neutral grade (1 = none);
// 0 when no remake room with a set is drawn
int portRemake3dLook(float* bloomT, float* bloomI, float* grade) {
  if (!portRemake3dRoomActive() || !sLook.ok || envOn("TTYD_REMAKE_NOLOOK")) {
    return 0;
  }
  *bloomT = rset::bloomShown();
  *bloomI = sLook.bloom && *bloomT < 0.99f ? sLook.bloomGain : 0.0f;
  grade[0] = grade[1] = grade[2] = 1.0f;
  return 1;
}

int portRemake3dHasSet(void) { return portRemake3dRoomActive() && sLook.ok ? 1 : 0; }

// the room set's vignette for bloom_aurora.c: 1 shown, with (where it starts, how soft, the height's share against
// the width: 1 round, else the screen's shape); 0 none
int portRemake3dVignette(float* params) {
  if (!portRemake3dRoomActive() || !sLook.ok || !sLook.vignette || envOn("TTYD_REMAKE_NOLOOK")) {
    return 0;
  }
  params[0] = sLook.vigSize;
  params[1] = std::max(sLook.vigSoft, 0.05f);
  params[2] = sLook.vigRound ? 1.0f : 0.5625f;
  return 1;
}

void portRemake3dRoomTint(const unsigned char* rgba) {
  const GXColor t{rgba[0], rgba[1], rgba[2], rgba[3]};
  if (envOn("TTYD_RL_TINTLOG") && (t.r != sRoomTint.r || t.g != sRoomTint.g || t.b != sRoomTint.b)) {
    RLOG("room tint %u %u %u %u (frame %u)", t.r, t.g, t.b, t.a, sStatFrame);
  }
  sRoomTint = t;
}

void portRemake3dRoomDraw(float (*view)[4]) {
  sRoomDrawFrame = sStatFrame; // (the room light: a remake room or stage drawn this frame)
  if (sInBattleStage) {
    stageDraw(view);
    return;
  }
  // the room's light again once its sub-params slot can be read (lookLoad couldn't yet: a first launch's bridge
  // table still building), as a set change loads it (stageLook)
  if (sSubSlotPending && sRoom != nullptr && sRoomModel) {
    portRemakeSubSlot(sRoom->remake);
    if (!portRemakeSubSlotPending()) {
      RLOG("light %s: its sub params readable now: loaded again", sRoom->remake);
      lookLoad(sLightSet, sRoom->rotY, sRoom->remake, sLightState);
      roomLightFit(sRoom->rotY);
      lampsAttach();
    }
  }
  roomLight(false);
  // $TTYD_REMAKE_STATEBLEND=0 (for an A/B capture): a story state's set (aji red, gor_00 ED) draws without the
  // GameCube's scripted blend, which may tint it twice. Off by default: the probes are normalised per file and
  // their colour mostly toned away, so the blend carries most of the state's look.
  static const bool noBlend = [] {
    const char* e = envGet("TTYD_REMAKE_STATEBLEND");
    return e != nullptr && e[0] == '0';
  }();
  if (noBlend && (sLightState == "red" || sLightState == "ED")) {
    sRoomTint = GXColor{0xFF, 0xFF, 0xFF, sRoomTint.a};
  }
  roomDraw(view);
}

void portRemake3dRoomLate(float (*view)[4]) {
  if (sInBattleStage || (sFadeDraws.empty() && !sRoomFadeLate)) {
    return;
  }
  roomLight(false);
  roomFog(); // (as in the room's own pass)
  if (sRoomFadeLate && sRoomModel && sRoom != nullptr) {
    // the room's see-through bones (roomDraw put them off): depth tested against the room and the characters
    sRoomFadeOpts.fade = &sBoneFade;
    roomModelDraw(sRoomFadePlace, sRoomFadeOpts, view);
  }
  sRoomFadeLate = false;
  fadeDrawsFlush(view);
}

void portRemake3dMarioAt(const float* pos) {
  sMarioOk = pos != nullptr;
  if (pos != nullptr) {
    std::memcpy(sMarioAt, pos, sizeof(sMarioAt));
  }
}

void portRemake3dViewAt(const float* pos) {
  sViewOk = pos != nullptr;
  if (pos != nullptr) {
    std::memcpy(sViewAt, pos, sizeof(sViewAt));
  }
}

// New C entry points go in a file of their own in port/settings/hd/remake_3d_api/ (one per feature, never here),
// all pulled in by this generated list (CMakeLists.txt ttyd_fragment_list), so branches never touch the same lines
#include "remake_3d_api.inc"

} // extern "C"

// ------------------------------------------------------------------------- for the effects (remake_fx.cpp) ---

namespace rfx3d {

const std::vector<RoomFx>& roomFx() {
  return sRoomFx;
}

// a house's inside effect (the effect table's +0x48 a house id: 29 records in 10 rooms) shows while Mario is
// in that house or at its door (houseInside/houseNear, the house states keyed by the id's suffix as houseRecord does:
// the table's copied rows carry another room's prefix); a layer group (las_29's two) or none: always.
// $TTYD_REMAKE_FXHOUSE=0: always (the old way)
// While the map is blended black (the GameCube's town faded out round the house Mario is in, a title card: kpa_03's
// "Ready to roll") the room's other effects leave too: the GameCube's own sit in that black, but the remake's drew at
// full light over it (muj_01's light shaft over the Shop's black town). $TTYD_REMAKE_FXBLACK=0: they stay
bool roomFxShown(size_t i) {
  static const bool off = envOff("TTYD_REMAKE_FXHOUSE");
  static const bool blackOff = envOff("TTYD_REMAKE_FXBLACK");
  if (i >= sRoomFx.size()) {
    return true;
  }
  const bool black = !blackOff && tintKind() == 1;
  const std::string& g = sRoomFx[i].group;
  std::string state;
  bool house = false;
  if (g.size() >= 8 && g[6] == '_') {
    state = g.substr(7);
    for (const std::string& h : houseStates(g.substr(0, 6))) {
      house = house || h == state;
    }
  }
  if (!house || off) {
    return !black;
  }
  const char* in = houseClaimOld() ? nullptr : houseInside();
  const char* near = houseNear();
  return (in != nullptr && state == in) || (near != nullptr && state == near);
}

unsigned roomFxGen() {
  return sRoomFxGen;
}

bool mesh(const uint8_t* bfres, size_t size, int index, Mesh& out) {
  Model m;
  if (!parseBfresAt(m, bfres, size, index)) {
    return false;
  }
  Pose p;
  std::vector<std::array<float, 12>> world;
  poseEval(m, nullptr, 0, p, world);
  out = Mesh();
  bool anyClr = false;
  for (const Shape& s : m.shapes) {
    anyClr = anyClr || !s.clr.empty();
  }
  for (const Shape& s : m.shapes) {
    if (s.idx.empty() || size_t(s.bone) >= world.size()) {
      continue;
    }
    Mtx w;
    if (s.bi.empty()) {
      std::memcpy(w, world[size_t(s.bone)].data(), sizeof(Mtx));
    } else {
      PSMTXIdentity(w);
    }
    const uint32_t base = uint32_t(out.pos.size() / 3);
    const size_t n = s.pos.size() / 3;
    for (size_t v = 0; v < n; v++) {
      Vec a = {s.pos[v * 3], s.pos[v * 3 + 1], s.pos[v * 3 + 2]}, b;
      PSMTXMultVec(w, &a, &b);
      out.pos.insert(out.pos.end(), {b.x, b.y, b.z});
      out.uv.insert(out.uv.end(), {s.uv[v * 2], s.uv[v * 2 + 1]});
      if (!s.nrm.empty()) {
        Vec na = {s.nrm[v * 3], s.nrm[v * 3 + 1], s.nrm[v * 3 + 2]}, nb;
        PSMTXMultVecSR(w, &na, &nb);
        out.nrm.insert(out.nrm.end(), {nb.x, nb.y, nb.z});
      } else {
        out.nrm.insert(out.nrm.end(), {0.0f, 0.0f, 1.0f});
      }
      if (anyClr) {
        if (!s.clr.empty()) {
          out.clr.insert(out.clr.end(), &s.clr[v * 4], &s.clr[v * 4] + 4);
        } else {
          out.clr.insert(out.clr.end(), {0xFF, 0xFF, 0xFF, 0xFF});
        }
      }
    }
    for (uint32_t i : s.idx) {
      out.idx.push_back(base + i);
    }
  }
  return !out.idx.empty();
}

namespace {
std::map<std::string, std::unique_ptr<Model>> sFxModels; // "path#name"; null: missing
}

void* fxModel(const char* path, const char* name) {
  const std::string key = std::string(path) + "#" + name;
  auto it = sFxModels.find(key);
  if (it != sFxModels.end()) {
    return it->second.get();
  }
  std::unique_ptr<Model> found;
  const std::string& rt = root();
  if (!rt.empty()) {
    const fs::path file = fs::path(rt) / (std::string(path) + ".bfres.zst");
    // the model's index by its name (the models' array, 0x78 apart)
    std::vector<uint8_t> raw;
    int index = -1;
    if (rtex::readFile(file.string(), raw)) {
      Rd r{raw.data(), raw.size()};
      for (int i = 0; i < int(r.u16(0xDC)); i++) {
        if (r.str(r.u64(r.u64(0x28) + uint64_t(i) * 0x78 + 8)) == name) {
          index = i;
          break;
        }
      }
    }
    if (index >= 0) {
      found = loadModel(file, {}, false, index);
    }
    if (!found) {
      RLOG("%s: no model %s", file.string().c_str(), name);
    }
  }
  Model* m = found.get();
  sFxModels[key] = std::move(found);
  return m;
}

void fxModelsForgetMissing() {
  for (auto it = sFxModels.begin(); it != sFxModels.end();) {
    it = it->second == nullptr ? sFxModels.erase(it) : std::next(it);
  }
}

bool fxModelYRange(void* model, float* lo, float* hi) {
  const Model* m = static_cast<const Model*>(model);
  if (m == nullptr || !(m->bbMax[1] > m->bbMin[1])) {
    return false;
  }
  *lo = m->bbMin[1];
  *hi = m->bbMax[1];
  return true;
}

float fxAnimFrames(void* model, const char* anim) {
  Model* m = static_cast<Model*>(model);
  if (m == nullptr) {
    return -1.0f;
  }
  auto it = m->animByName.find(rtNameOf(anim));
  return it == m->animByName.end() ? -1.0f : m->anims[size_t(it->second)].frames;
}

bool fxAnimLoops(void* model, const char* anim) {
  Model* m = static_cast<Model*>(model);
  if (m == nullptr) {
    return false;
  }
  auto it = m->animByName.find(rtNameOf(anim));
  return it != m->animByName.end() && m->anims[size_t(it->second)].loop;
}

void fxModelDraw(void* model, const char* const* anims, const float* frames, int n, float (*place)[4],
                 float (*view)[4], const unsigned char* rgba, const char* variant) {
  Model* m = static_cast<Model*>(model);
  if (m == nullptr || n < 1) {
    return;
  }
  auto animOf = [&](const char* nm) -> const Anim* {
    auto it = m->animByName.find(rtNameOf(nm));
    return it == m->animByName.end() ? nullptr : &m->anims[size_t(it->second)];
  };
  Pose p;
  std::vector<std::array<float, 12>> world;
  poseEval(*m, animOf(anims[0]), frames[0], p, world);
  // the overlays' visibility (the digits: one per place), then a hidden bone hides what hangs from it again
  for (int k = 1; k < n; k++) {
    const Anim* a = animOf(anims[k]);
    if (a == nullptr) {
      continue;
    }
    for (const auto& vb : a->visBase) {
      if (vb.first >= 0) {
        p.vis[size_t(vb.first)] = vb.second;
      }
    }
    for (const auto& vc : a->visCurves) {
      if (vc.first >= 0) {
        p.vis[size_t(vc.first)] = vc.second.eval(frames[k]) > 0.5f;
      }
    }
  }
  for (size_t i = 0; i < m->bones.size(); i++) {
    const int par = m->bones[i].parent;
    if (par >= 0 && size_t(par) < i && !p.vis[size_t(par)]) {
      p.vis[i] = false;
    }
  }
  DrawOpts o;
  if (rgba != nullptr) {
    o.tint = GXColor{rgba[0], rgba[1], rgba[2], rgba[3]};
  }
  if (variant != nullptr) {
    sDrawVariant = rtNameOf(variant); // (Main_Albedo_ textures pick the variant's colour, as disposDraw's placements do)
  }
  drawModel(*m, p, world, place, o, view);
  if (variant != nullptr) {
    sDrawVariant.clear();
  }
}

// a character's model by its path under the folder ("character/pera/MAR") with its own texture set, as a placed
// character's (rowModel); null: missing. Fetch it each use: the models a room no longer uses can be let go
void* charModel(const char* path) {
  const std::string sets = std::string(rtNameOf(path)) + ".M;graphics/textures/common/default";
  return modelFor(path, sets.c_str(), false);
}

// the character on `place` seen by `view`, posed by its clip `anim` at `frame` (paper parts, as a placed character
// draws; its own ground-shadow decal left out)
void charDraw(void* model, const char* anim, float frame, float (*place)[4], float (*view)[4],
              const char* shadowPrefix, const unsigned char* shadow) {
  Model* m = static_cast<Model*>(model);
  if (m == nullptr) {
    return;
  }
  auto it = anim != nullptr ? m->animByName.find(rtNameOf(anim)) : m->animByName.end();
  const Anim* a = it == m->animByName.end() ? nullptr : &m->anims[size_t(it->second)];
  Pose p;
  std::vector<std::array<float, 12>> world;
  poseEval(*m, a, frame, p, world);
  for (size_t i = 0; i < m->bones.size(); i++) {
    const int par = m->bones[i].parent;
    if (par >= 0 && size_t(par) < i && !p.vis[size_t(par)]) {
      p.vis[i] = false;
    }
  }
  DrawOpts o;
  o.paper = true;
  o.character = true;
  if (shadowPrefix != nullptr) {
    // its drop shadow first, tinted (or left out), then the character over it
    o.matPrefix = rtNameOf(shadowPrefix);
    if (shadow != nullptr) {
      o.matPass = 2;
      o.tint = GXColor{shadow[0], shadow[1], shadow[2], shadow[3]};
      drawModel(*m, p, world, place, o, view);
      o.tint = GXColor{0xFF, 0xFF, 0xFF, 0xFF};
    }
    o.matPass = 1;
  }
  drawModel(*m, p, world, place, o, view);
}

} // namespace rfx3d
