// Remake maps: the part matcher's run-time rules (mapping writer C, 2026-11-18), the keep sweep's last step
// (#included by remake_3d.cpp before sweepPair, inside its anonymous namespace; sweepPair calls partMatch after its
// cover). tools/port/remake_part_match.py is the offline reference: the same rules over every room, a local report.
//
// Every keep-list part the sweep left drawn (no remake record, piece or mesh it could pair) gets one answer:
//   hand    a reviewed rule (port/src/common/remake_part_rules_al.inc, _mz.inc: RB_PART_RULE rows, GameCube keys and
//           our own matches): "@hidden" gone, "@room" folded, "@kept" keep, "rec:"/"bone:" the remake draws it
//   pair    a placed remake record drawn where it stands (not led by a GameCube part) shares 30% of the part's box
//           and is alike it (middles within half the size, sizes within 2x): the remake's record is that part
//   folded  the remake room's own triangles (shown at rest) stand over half of the part's footprint, in its height:
//           the remake baked it into the room
//   gone    nothing of the remake's there, and the game doesn't need it: the part is left out
//   keep    the game needs it: the scripts move it (remake_3d_partmoves.inc), a map animation moves it, it is hidden
//           at load (a script shows it later), or Mario stands on its GameCube collision: kept, and logged
// A part the game needs stays kept even when a record or the mesh stands there: nothing would show it move.
// Then the support check: a placed object (map object or field item) whose GameCube support part the sweep left out
// with nothing of the remake's under its base gets that part back (a chest floating in gor_01).
// $TTYD_REMAKE_PARTMATCH=0: all off; "-pair,-folded,-gone,-hand,-support": the named steps off.

#include "port/remake_partmatch.h"

bool partMatchOn(const char* step) {
  static const std::string e = [] {
    const char* v = std::getenv("TTYD_REMAKE_PARTMATCH");
    return v != nullptr ? std::string(v) : std::string();
  }();
  if (e == "0") {
    return false;
  }
  return step == nullptr || e.find("-" + std::string(step)) == std::string::npos;
}

// the reviewed rules ({GameCube room, part, value, why, conf}) and the parts the room scripts move
struct PartRule {
  const char* room;
  const char* part;
  const char* value;
  const char* why;
  int conf;
};
#define RB_PART_RULE(room, part, value, why, conf) {room, part, value, why, conf},
#define RB_ROOM_FIT(room, remake, fit) // (fits are room rows: remake_3d_rooms_<area>.inc)
const PartRule kPartRules[] = {
#if __has_include("../../src/common/remake_part_rules_al.inc")
#include "../../src/common/remake_part_rules_al.inc"
#endif
#if __has_include("../../src/common/remake_part_rules_mz.inc")
#include "../../src/common/remake_part_rules_mz.inc"
#endif
    {nullptr, nullptr, nullptr, nullptr, 0}};
#undef RB_PART_RULE
#undef RB_ROOM_FIT
struct PartMove {
  const char* room;
  const char* part;
};
#define RB_PART_MOVES(room, part) {room, part},
const PartMove kPartMoves[] = {
#include "../../src/common/remake_3d_partmoves.inc"
    {nullptr, nullptr}};
#undef RB_PART_MOVES

const PartRule* partRule(const char* room, const std::string& part) {
  for (const PartRule* r = kPartRules; r->room != nullptr; r++) {
    if (part == r->part && std::strcmp(room, r->room) == 0) {
      return r;
    }
  }
  return nullptr;
}

// the scripts move the part or a joint above it
bool partMoved(const char* room, const std::string& part) {
  for (int up = 0; up < 32; up++) {
    const char* n = up == 0 ? part.c_str() : portRemake3dMapPartUp(part.c_str(), up);
    if (n == nullptr) {
      return false;
    }
    for (const PartMove* m = kPartMoves; m->room != nullptr; m++) {
      if (std::strcmp(n, m->part) == 0 && std::strcmp(room, m->room) == 0) {
        return true;
      }
    }
  }
  return false;
}

// the GameCube parts (or groups) the room's scripts show or hide (remake_3d_parttoggles.inc, from the GameCube game's code)
#define RB_PART_TOGGLES(room, part) {room, part},
const PartMove kPartToggles[] = {
#if __has_include("../../src/common/remake_3d_parttoggles.inc")
#include "../../src/common/remake_3d_parttoggles.inc"
#endif
    {nullptr, nullptr}};
#undef RB_PART_TOGGLES

// the scripts show or hide the part or a joint above it
bool partToggled(const char* room, const std::string& part) {
  for (int up = 0; up < 32; up++) {
    const char* n = up == 0 ? part.c_str() : portRemake3dMapPartUp(part.c_str(), up);
    if (n == nullptr) {
      return false;
    }
    for (const PartMove* m = kPartToggles; m->room != nullptr; m++) {
      if (std::strcmp(n, m->part) == 0 && std::strcmp(room, m->room) == 0) {
        return true;
      }
    }
  }
  return false;
}

// the remake room's triangles (shown at rest, world, GameCube units) as heights per 10-unit x/z cell, sampled every
// 5 units: what stands over a part's footprint (folded) or under an object's base (support)
struct PartGrid {
  std::unordered_map<int64_t, std::vector<int16_t>> cells;
  static int64_t key(float x, float z) {
    return (int64_t(std::floor(x / 10.0f)) << 32) ^ int64_t(uint32_t(int32_t(std::floor(z / 10.0f))));
  }
  void add(float x, float y, float z) {
    std::vector<int16_t>& c = cells[key(x, z)];
    const int16_t v = int16_t(std::clamp(std::lround(y), -32000L, 32000L));
    if (std::find(c.begin(), c.end(), v) == c.end()) {
      c.push_back(v);
    }
  }
  // a height in [ylo, yhi] at x/z
  bool any(float x, float z, float ylo, float yhi) const {
    const auto it = cells.find(key(x, z));
    if (it == cells.end()) {
      return false;
    }
    for (int16_t v : it->second) {
      if (float(v) >= ylo && float(v) <= yhi) {
        return true;
      }
    }
    return false;
  }
};

void partGridBuild(PartGrid& g, Mtx room0) {
  if (!sRoomModel) {
    return;
  }
  const Model& m = *sRoomModel;
  auto shown = [&](int b) {
    for (int up = b; up >= 0; up = m.bones[size_t(up)].parent) {
      if (size_t(up) >= sRoomVisBase.size() || !sRoomVisBase[size_t(up)]) {
        return false;
      }
    }
    for (int h : sHideAlways) {
      if (boneUnder(m, b, h)) {
        return false;
      }
    }
    return true;
  };
  for (const Shape& s : m.shapes) {
    if (s.skin >= 2 || !s.bi.empty() || size_t(s.bone) >= sRoomWorld.size() || s.idx.empty() || !shown(s.bone)) {
      continue;
    }
    Mtx w, pw;
    std::memcpy(w, sRoomWorld[size_t(s.bone)].data(), sizeof(Mtx));
    PSMTXConcat(room0, w, pw);
    const size_t nv = s.pos.size() / 3;
    std::vector<float> q(nv * 3);
    for (size_t v = 0; v < nv; v++) {
      for (int a = 0; a < 3; a++) {
        q[v * 3 + size_t(a)] = pw[a][0] * s.pos[v * 3] + pw[a][1] * s.pos[v * 3 + 1] + pw[a][2] * s.pos[v * 3 + 2] +
                               pw[a][3];
      }
    }
    for (size_t t = 0; t + 2 < s.idx.size(); t += 3) {
      const float* A = &q[size_t(s.idx[t]) * 3];
      const float* B = &q[size_t(s.idx[t + 1]) * 3];
      const float* C = &q[size_t(s.idx[t + 2]) * 3];
      auto len = [](const float* p, const float* r) {
        return std::sqrt((p[0] - r[0]) * (p[0] - r[0]) + (p[1] - r[1]) * (p[1] - r[1]) + (p[2] - r[2]) * (p[2] - r[2]));
      };
      const int n = std::min(200, int(std::fmax(len(A, B), std::fmax(len(B, C), len(C, A))) / 5.0f) + 1);
      for (int i = 0; i <= n; i++) {
        for (int k = 0; k <= n - i; k++) {
          const float u = float(i) / float(n), v = float(k) / float(n), wgt = 1.0f - u - v;
          g.add(wgt * A[0] + u * B[0] + v * C[0], wgt * A[1] + u * B[1] + v * C[1], wgt * A[2] + u * B[2] + v * C[2]);
        }
      }
    }
  }
}

// the share of a box's x/z footprint (up to 8 x 8 points) where the room's triangles stand within its height
float partGridCover(const PartGrid& g, const float* lo, const float* hi) {
  const float l = std::fmax(hi[0] - lo[0], std::fmax(hi[1] - lo[1], hi[2] - lo[2]));
  const float pad = std::fmax(4.0f, 0.1f * l);
  const int nx = std::clamp(int((hi[0] - lo[0]) / 5.0f) + 1, 1, 8);
  const int nz = std::clamp(int((hi[2] - lo[2]) / 5.0f) + 1, 1, 8);
  int hit = 0;
  for (int i = 0; i < nx; i++) {
    for (int k = 0; k < nz; k++) {
      const float x = lo[0] + (float(i) + 0.5f) * (hi[0] - lo[0]) / float(nx);
      const float z = lo[2] + (float(k) + 0.5f) * (hi[2] - lo[2]) / float(nz);
      hit += g.any(x, z, lo[1] - pad, hi[1] + pad) ? 1 : 0;
    }
  }
  return float(hit) / float(nx * nz);
}

// a placed remake record drawn where it stands (no GameCube part leads it, not left out), with its box
struct PartRec {
  size_t i;
  ClaimBox cb;
};
std::vector<PartRec> partRecsDrawn(Mtx room0, const char* tex) {
  std::vector<PartRec> out;
  for (size_t i = 0; i < sDispos.size(); i++) {
    const Dispos& d = sDispos[i];
    if (d.gcLed || d.stateHidden || (d.scripted && !d.followed)) {
      continue;
    }
    Model* m = modelFor(d.model, tex, true);
    if (m == nullptr) {
      continue;
    }
    PartRec r{i, {}};
    recordBox(d, *m, room0, r.cb);
    out.push_back(std::move(r));
  }
  return out;
}

// the sweep's last step: kept (sweepPair's Kept: name, lo, hi, see, listed, by, shown) and taken as it left them
template <class K>
void partMatch(std::vector<K>& kept, std::vector<bool>& taken, Mtx room0, const char* tex, int& nCover) {
  if (!partMatchOn(nullptr) || sRoom == nullptr) {
    return;
  }
  const char* room = sRoom->map;
  PartGrid grid;
  bool gridOk = false;
  std::vector<PartRec> recs;
  bool recsOk = false;
  auto longest = [](const float* lo, const float* hi) {
    return std::fmax(hi[0] - lo[0], std::fmax(hi[1] - lo[1], hi[2] - lo[2]));
  };
  int nPair = 0, nFold = 0, nGone = 0, nKeep = 0, nHand = 0;
  auto drop = [&](size_t k) {
    taken[k] = true;
    sSweepHide.insert(kept[k].name);
    nCover++;
  };
  for (size_t k = 0; k < kept.size(); k++) {
    K& kp = kept[k];
    if (taken[k] || !kp.listed) {
      continue; // (a part kept inside a claimed record or a house: their own rules)
    }
    // the reviewed rules first (the part itself, else the keep-list group that keeps it)
    const PartRule* hr = partMatchOn("hand") ? partRule(room, kp.name) : nullptr;
    // (a group's rule reaches the parts under it only for a group below the map's top two levels: writer D folds
    // whole-map root groups, gor_01's S, to @room, which must not take every kept part of the room with them; those
    // parts go through the box rules below like any other)
    if (hr == nullptr && partMatchOn("hand") && kp.by != kp.name &&
        portRemake3dMapPartUp(kp.by.c_str(), 2) != nullptr) {
      hr = partRule(room, kp.by);
    }
    if (hr != nullptr) {
      const std::string v = hr->value;
      if (v == "@kept") {
        nKeep++;
        RLOG("partmatch %s: %s kept (hand: %s)", room, kp.name.c_str(), hr->why);
        continue;
      }
      if (v == "@hidden" || v == "@room" || !partMoved(room, kp.name)) {
        drop(k);
        nHand++;
        RLOG("partmatch %s: %s left out (hand %s: %s)", room, kp.name.c_str(), hr->value, hr->why);
        bridgePart(kp.name, rtNameOf(hr->value), hr->conf); // (the rule's record or bone is a key: its name)
        continue;
      }
      RLOG("partmatch %s: %s kept (hand %s, but the scripts move it)", room, kp.name.c_str(), hr->value);
    }
    // what the game needs it for
    std::string need;
    if (partMoved(room, kp.name)) {
      need = "the scripts move it";
    } else if (portRemakePartAnimated(kp.name.c_str())) {
      need = "a map animation moves it";
    } else if (kp.shown == 0) {
      need = "hidden at load (a script shows it later)";
    }
    // pair: a drawn record that is this part
    if (partMatchOn("pair")) {
      if (!recsOk) {
        recs = partRecsDrawn(room0, tex);
        recsOk = true;
      }
      const PartRec* best = nullptr;
      float bestShare = 0.0f;
      for (const PartRec& r : recs) {
        const float la = longest(r.cb.lo, r.cb.hi), lb = longest(kp.lo, kp.hi);
        if (la <= 0.0f || lb <= 0.0f || la > 2.0f * lb || lb > 2.0f * la) {
          continue;
        }
        float d2 = 0.0f;
        for (int c = 0; c < 3; c++) {
          const float dc = 0.5f * (r.cb.lo[c] + r.cb.hi[c]) - 0.5f * (kp.lo[c] + kp.hi[c]);
          d2 += dc * dc;
        }
        if (std::sqrt(d2) >= 0.5f * std::fmax(la, lb)) {
          continue;
        }
        const float sh = boxShare(r.cb.lo, r.cb.hi, kp.lo, kp.hi);
        if (sh >= 0.3f && sh > bestShare) {
          bestShare = sh;
          best = &r;
        }
      }
      if (best != nullptr && need.empty()) {
        drop(k);
        nPair++;
        const std::string& rec = sDispos[best->i].record;
        RLOG("partmatch %s: %s left out (pair: the remake's %s stands there, boxes %.0f%% shared)", room,
             kp.name.c_str(), rec.c_str(), 100.0f * bestShare);
        bridgePart(kp.name, "rec:" + rec, PORT_RB_POSITION);
        continue;
      }
      if (best != nullptr) {
        RLOG("partmatch %s: %s kept (%s; the remake's %s stands there)", room, kp.name.c_str(), need.c_str(),
             sDispos[best->i].record.c_str());
        nKeep++;
        continue;
      }
    }
    // folded: the room's triangles over its footprint
    if (partMatchOn("folded")) {
      if (!gridOk) {
        partGridBuild(grid, room0);
        gridOk = true;
      }
      const float cv = partGridCover(grid, kp.lo, kp.hi);
      if (cv >= 0.5f && need.empty()) {
        drop(k);
        if (kp.see != 0) {
          sSweepSee[kp.name] = kp.see;
        }
        nFold++;
        RLOG("partmatch %s: %s left out (folded: the remake room's triangles stand over %.0f%% of it)", room,
             kp.name.c_str(), 100.0f * cv);
        bridgePart(kp.name, "@room", PORT_RB_POSITION);
        continue;
      }
      if (cv >= 0.5f) {
        RLOG("partmatch %s: %s kept (%s; the remake room covers %.0f%% of it)", room, kp.name.c_str(), need.c_str(),
             100.0f * cv);
        nKeep++;
        continue;
      }
    }
    // gone, unless the game needs it
    if (need.empty()) {
      const int walk = portRemakePartWalkable(kp.name.c_str(), kp.lo, kp.hi);
      if (walk != 0) {
        need = walk == 2 ? "GameCube collision of its own" : "Mario stands on its GameCube collision";
      }
    }
    if (need.empty() && partMatchOn("gone")) {
      drop(k);
      nGone++;
      RLOG("partmatch %s: %s left out (gone: nothing of the remake's there)", room, kp.name.c_str());
      bridgePart(kp.name, "@hidden", PORT_RB_POSITION);
      continue;
    }
    nKeep++;
    RLOG("partmatch %s: %s kept (%s; nothing of the remake's there)", room, kp.name.c_str(),
         need.empty() ? "gone step off" : need.c_str());
  }
  RLOG("partmatch %s: %d hand, %d pair, %d folded, %d gone, %d kept", room, nHand, nPair, nFold, nGone, nKeep);

  // support: an object on a part the sweep left out, with nothing of the remake's under its base
  if (!partMatchOn("support")) {
    return;
  }
  if (!gridOk) {
    partGridBuild(grid, room0);
    gridOk = true;
  }
  if (!recsOk) {
    recs = partRecsDrawn(room0, tex);
    recsOk = true;
  }
  struct Box {
    std::string name;
    float lo[3], hi[3];
    int shown;
  };
  std::vector<Box> parts; // every drawing GameCube part (asked as the sweep's "all")
  sSweepAskAll = true;
  for (int i = 0;; i++) {
    const char* name = portRemake3dMapPartName(i);
    if (name == nullptr) {
      break;
    }
    Box b{name, {}, {}, 0};
    Mtx w, rest;
    int see = 0;
    b.shown = quietPartRest(name, w, rest, b.lo, b.hi, &see);
    if (b.shown >= 0) {
      parts.push_back(b);
    }
  }
  sSweepAskAll = false;
  int nObj = 0, nBack = 0, nFloat = 0;
  const char* oname = nullptr;
  float base[3];
  for (int i = 0; portRemakeSupportObject(i, &oname, base); i++) {
    nObj++;
    auto under = [&](const float* lo, const float* hi) {
      return base[0] >= lo[0] - 2.0f && base[0] <= hi[0] + 2.0f && base[2] >= lo[2] - 2.0f && base[2] <= hi[2] + 2.0f &&
             hi[1] >= base[1] - 6.0f && hi[1] <= base[1] + 2.0f;
    };
    // drawn under it: a GameCube part still drawn, the room's triangles, a drawn record's shapes
    bool held = grid.any(base[0], base[2], base[1] - 6.0f, base[1] + 2.0f);
    std::vector<const Box*> out; // the GameCube parts under it the sweep left out
    for (const Box& b : parts) {
      if (!under(b.lo, b.hi) || b.shown == 0) {
        continue;
      }
      if (sSweepHide.count(b.name) != 0 || sDoorHide.count(b.name) != 0) {
        out.push_back(&b);
      } else if (portRemake3dRoomSkip(b.name.c_str()) == 0) {
        held = true;
      }
    }
    for (size_t r = 0; !held && r < recs.size(); r++) {
      const ClaimBox& cb = recs[r].cb;
      if (cb.shapes.empty()) {
        held = under(cb.lo, cb.hi);
      }
      for (const auto& s : cb.shapes) {
        held = held || under(s.data(), s.data() + 3);
      }
    }
    if (held) {
      continue;
    }
    if (out.empty()) {
      nFloat++;
      RLOG("partmatch %s: support %s at %.0f %.0f %.0f: nothing under it (GameCube or remake)", room, oname, base[0],
           base[1], base[2]);
      continue;
    }
    for (const Box* b : out) {
      if (sSweepHide.erase(b->name) != 0) {
        nBack++;
        RLOG("partmatch %s: support %s stands on %s: drawn again (nothing of the remake's under it)", room, oname,
             b->name.c_str());
        bridgePart(b->name, "@kept", PORT_RB_NOEQUIV);
      } else {
        // (a remake leaf follows it, door follow: the leaf hides and shows with the part; left for mapping)
        RLOG("partmatch %s: support %s stands on %s, which a remake leaf follows (not drawn under it)", room, oname,
             b->name.c_str());
      }
    }
  }
  RLOG("partmatch %s: support: %d objects, %d parts drawn again, %d with nothing under them", room, nObj, nBack,
       nFloat);
}
