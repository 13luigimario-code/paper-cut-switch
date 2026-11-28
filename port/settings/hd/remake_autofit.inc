/* Remake maps: the AUTOMATIC floor fit. Every room, no rows. ON with the remake look ($TTYD_REMAKE_AUTOFIT=0: off) as
 * FEET ONLY: the drawn room never changes; every character is drawn on the drawn deck under its feet when that deck is
 * within kFeetClamp of the GameCube floor it stands on (stairs, carpets, steps, ramps), and on placed objects' tops
 * (remake_objfeet.inc). The floor census (tools/port/floor_census.py): worst 15
 * rooms 5 better (aji_19 69% -> 3% of the area off, las_06 96% -> 51%), 35 clean rooms unchanged.
 * $TTYD_REMAKE_AUTOFIT_BEND=1 (prototype, NOT for players: it tore walls and fences, census stills r2) bends instead:
 * the drawn room's walkable faces are sampled on a 4-unit grid (one deck per storey a cell holds), each deck
 * against the GameCube's floor under it (searchUnder2 from 25 over the deck), and the room's vertices move by a smooth
 * displacement field made of those differences, so a floor lands on the GameCube's and the walls, rails, risers and
 * undersides standing on it or hanging under it move with it (a vertex between two decks takes the share of each by its
 * height). Run after the hand rows (kBoneMove, kFloorFit, kFloorBend), so it fits what they leave.
 * STAIRS: where the GameCube's floor slopes and the drawn deck is flat (remake treads on a GameCube ramp) or the other
 * way round, the deck is left as drawn (a ramp's bend would flatten the treads) and is noted in the FEET table:
 * characters there are drawn at the visible tread within kFeetClamp (portRemake3dFeetOffset, portRemake3dCharDraw).
 * Drawn only: no collision, script, position or timing changes. The production form computes the same field at
 * Prepare time from the disc's hit tree (tools/port/floor_census.py reads it) and stores it as a per-room table. */
namespace autofit {

constexpr float kCell = 4.0f, kReach = 25.0f, kMin = 0.75f, kFeetClamp = 16.0f;

struct Deck {
  float y = 0.0f;    // drawn height (GameCube units)
  float ny = 1.0f;   // its face's normal y
  float d = 0.0f;    // GameCube floor - drawn (0: none, or left as drawn)
  float h = 0.0f;    // the GameCube floor (stairs: for the feet table)
  bool gc = false;   // a GameCube floor within kReach
  bool stair = false;
};
std::unordered_map<int64_t, std::vector<Deck>> sDecks;
std::unordered_map<int64_t, std::vector<std::pair<float, float>>> sFeet; // cell -> (GameCube floor, visible tread)
bool sArmed = false;
int sTries = 0;
const void* sFeetRoom = nullptr;

inline int64_t key(int cx, int cz) {
  return (int64_t(cx) << 32) ^ int64_t(uint32_t(cz));
}

bool on() {
  static const bool v = !envOff("TTYD_REMAKE_AUTOFIT"); // (on with the remake look; =0 off)
  return v;
}

void arm() {
  sDecks.clear();
  sFeet.clear();
  sFeetRoom = nullptr;
  sArmed = on() && !envOn("TTYD_REMAKE_NOMOVE") && sRoomModel && sRoom != nullptr;
  sTries = 0;
}

bool skipMat(const Material& mt) {
  return mt.noDraw || mt.sky || mt.cover || rtNamePrefixIs(mt.name.c_str(), "#p1ce7ead5cc60216a", 8); // (the decal materials)
}

void tick() {
  if (!sArmed || !sRoomModel || sRoom == nullptr || !sFloorBendRows.empty()) {
    return; // (the hand rows first)
  }
  if (++sTries > 600) {
    RLOG("%s: autofit gave up (no GameCube floor)", sRoom->map);
    sArmed = false;
    return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  Model& m = *sRoomModel;
  const float k = sRoom->scale != 0.0f ? sRoom->scale : 1.0f;
  const float ry = sRoom->rotY * 3.14159265f / 180.0f, c = std::cos(ry), sn = std::sin(ry);
  auto world = [&](const std::array<float, 12>& w, const float* p, float out[3]) {
    const float mx = w[0] * p[0] + w[1] * p[1] + w[2] * p[2] + w[3];
    const float my = w[4] * p[0] + w[5] * p[1] + w[6] * p[2] + w[7];
    const float mz = w[8] * p[0] + w[9] * p[1] + w[10] * p[2] + w[11];
    out[0] = sRoom->tx + k * (c * mx + sn * mz);
    out[1] = sRoom->ty + k * my;
    out[2] = sRoom->tz + k * (-sn * mx + c * mz);
  };
  const std::vector<bool>& vis = sRoomVisBase.size() == sRoomWorld.size() ? sRoomVisBase : sRoomPose.vis;
  auto shown = [&](const Shape& s) {
    return !(s.bone >= 0 && size_t(s.bone) < vis.size() && !vis[size_t(s.bone)]);
  };
  // 1. the decks: walkable drawn faces, one height per storey in each cell
  std::unordered_map<int64_t, std::vector<Deck>> decks;
  size_t nCells = 0;
  for (const Shape& s : m.shapes) {
    if (s.skin >= 2 || s.idx.empty() || s.bone < 0 || size_t(s.bone) >= sRoomWorld.size() || !shown(s) ||
        size_t(s.mat) >= m.mats.size()) {
      continue;
    }
    const Material& mt = m.mats[size_t(s.mat)];
    if (skipMat(mt) || mt.blend != kOpaque || mt.name.find("Water") != std::string::npos) {
      continue;
    }
    const auto& w = sRoomWorld[size_t(s.bone)];
    const size_t nv = s.pos.size() / 3;
    for (size_t t = 0; t + 2 < s.idx.size(); t += 3) {
      float p[3][3];
      bool ok = true;
      for (int i = 0; i < 3 && ok; i++) {
        const uint32_t v = s.idx[t + size_t(i)];
        ok = v < nv;
        if (ok) {
          world(w, &s.pos[size_t(v) * 3], p[i]);
        }
      }
      if (!ok) {
        continue;
      }
      const float e0[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
      const float e1[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
      const float n[3] = {e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0]};
      const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (len < 1e-6f || std::fabs(n[1] / len) < 0.7f) {
        continue;
      }
      const float ny = std::fabs(n[1] / len);
      const float x0 = std::fmin(p[0][0], std::fmin(p[1][0], p[2][0])), x1 = std::fmax(p[0][0], std::fmax(p[1][0], p[2][0]));
      const float z0 = std::fmin(p[0][2], std::fmin(p[1][2], p[2][2])), z1 = std::fmax(p[0][2], std::fmax(p[1][2], p[2][2]));
      const float dd = (p[1][2] - p[2][2]) * (p[0][0] - p[2][0]) + (p[2][0] - p[1][0]) * (p[0][2] - p[2][2]);
      if (std::fabs(dd) < 1e-6f) {
        continue;
      }
      for (int cx = int(std::floor(x0 / kCell)); cx <= int(std::floor(x1 / kCell)); cx++) {
        for (int cz = int(std::floor(z0 / kCell)); cz <= int(std::floor(z1 / kCell)); cz++) {
          const float x = (float(cx) + 0.5f) * kCell, z = (float(cz) + 0.5f) * kCell;
          const float l1 = ((p[1][2] - p[2][2]) * (x - p[2][0]) + (p[2][0] - p[1][0]) * (z - p[2][2])) / dd;
          const float l2 = ((p[2][2] - p[0][2]) * (x - p[2][0]) + (p[0][0] - p[2][0]) * (z - p[2][2])) / dd;
          const float l3 = 1.0f - l1 - l2;
          if (l1 < -0.01f || l2 < -0.01f || l3 < -0.01f) {
            continue;
          }
          const float y = l1 * p[0][1] + l2 * p[1][1] + l3 * p[2][1];
          auto& v = decks[key(cx, cz)];
          bool merged = false;
          for (Deck& e : v) {
            if (std::fabs(e.y - y) < 3.0f) {
              if (y > e.y) {
                e.y = y, e.ny = ny; // (the top one of a thin pair: what is seen)
              }
              merged = true;
              break;
            }
          }
          if (!merged && v.size() < 8) {
            Deck e;
            e.y = y, e.ny = ny;
            v.push_back(e);
            nCells++;
          }
        }
      }
    }
  }
  // 2. each deck against the GameCube's floor under it
  int nGc = 0, nStair = 0, nOff = 0;
  for (auto& [kk, v] : decks) {
    const int cx = int(kk >> 32), cz = int(int32_t(uint32_t(kk & 0xFFFFFFFF)));
    const float x = (float(cx) + 0.5f) * kCell, z = (float(cz) + 0.5f) * kCell;
    for (Deck& e : v) {
      float h = 0.0f;
      if (searchUnder2(&h, x, e.y + kReach, z) == nullptr || e.y - h > kReach) {
        continue;
      }
      e.gc = true, e.h = h;
      nGc++;
      const float d = h - e.y;
      if (std::fabs(d) < kMin) {
        continue;
      }
      static const bool bendOn = envOn("TTYD_REMAKE_AUTOFIT_BEND");
      if (!bendOn) {
        e.d = d; // (no bend: every deck off the GameCube floor goes to the feet table; the slope test is not needed)
        nOff++;
        continue;
      }
      // the GameCube floor's slope here (two more rays) against the drawn face's
      // (over 8 units both ways: a GameCube ramp, not the lip of a step or a crate's edge)
      float hx0 = h, hx1 = h, hz0 = h, hz1 = h;
      const bool okx = searchUnder2(&hx0, x - 4.0f, e.y + kReach, z) != nullptr &&
                       searchUnder2(&hx1, x + 4.0f, e.y + kReach, z) != nullptr && std::fabs(hx1 - hx0) < 6.0f &&
                       std::fabs(hx0 - h) < 4.0f && std::fabs(hx1 - h) < 4.0f;
      const bool okz = searchUnder2(&hz0, x, e.y + kReach, z - 4.0f) != nullptr &&
                       searchUnder2(&hz1, x, e.y + kReach, z + 4.0f) != nullptr && std::fabs(hz1 - hz0) < 6.0f &&
                       std::fabs(hz0 - h) < 4.0f && std::fabs(hz1 - h) < 4.0f;
      const float gs = std::fmax(okx ? std::fabs(hx1 - hx0) : 0.0f, okz ? std::fabs(hz1 - hz0) : 0.0f) / 8.0f;
      const bool drawnFlat = e.ny > 0.985f;
      if ((gs > 0.12f && drawnFlat) || (gs < 0.02f && !drawnFlat)) {
        e.stair = true; // (remake treads on a GameCube ramp, or a remake ramp on GameCube steps: left as drawn)
        nStair++;
        continue;
      }
      e.d = d;
      nOff++;
    }
  }
  if (nGc == 0) {
    return; // (the GameCube's collision not in yet: again next frame)
  }
  // 3. smoothed over the 3x3 cells at the same storey (stairs and decks with no GameCube floor count as 0)
  std::unordered_map<int64_t, std::vector<float>> smooth;
  for (auto& [kk, v] : decks) {
    const int cx = int(kk >> 32), cz = int(int32_t(uint32_t(kk & 0xFFFFFFFF)));
    auto& out = smooth[kk];
    out.resize(v.size());
    for (size_t i = 0; i < v.size(); i++) {
      float sum = 0.0f;
      int n = 0;
      for (int a = -1; a <= 1; a++) {
        for (int b = -1; b <= 1; b++) {
          const auto it = decks.find(key(cx + a, cz + b));
          if (it == decks.end()) {
            continue;
          }
          for (const Deck& o : it->second) {
            if (std::fabs(o.y - v[i].y) < 6.0f) {
              sum += o.d, n++;
              break;
            }
          }
        }
      }
      out[i] = n > 0 ? sum / float(n) : 0.0f;
      if (std::fabs(out[i]) < kMin * 0.5f) {
        out[i] = 0.0f;
      }
    }
  }
  // 4. every vertex of the room by the field: per nearby cell, the deck it stands on (or between two decks, by its
  // height), weighted by distance; vertices far from every deck stay
  auto field = [&](const float g[3], float& d) {
    const int cx = int(std::floor(g[0] / kCell)), cz = int(std::floor(g[2] / kCell));
    float sw = 0.0f, sd = 0.0f;
    // first the decks at the vertex's own height (within 3): a vertex of a floor follows its own floor only, never a
    // raised platform's or a pit's beside it (gor_01's ground rose 4-10 beside the crates, run t_after)
    for (int a = -2; a <= 2; a++) {
      for (int b = -2; b <= 2; b++) {
        const auto it = decks.find(key(cx + a, cz + b));
        if (it == decks.end()) {
          continue;
        }
        const auto& v = it->second;
        const auto& sv = smooth[it->first];
        for (size_t i = 0; i < v.size(); i++) {
          if (std::fabs(v[i].y - g[1]) <= 3.0f) {
            const float px = (float(cx + a) + 0.5f) * kCell - g[0], pz = (float(cz + b) + 0.5f) * kCell - g[2];
            const float wgt = std::exp(-(px * px + pz * pz) / 36.0f);
            sw += wgt, sd += wgt * sv[i];
            break;
          }
        }
      }
    }
    if (sw > 0.05f) {
      d = sd / std::fmax(sw, 0.5f);
      return std::fabs(d) >= 0.25f;
    }
    sw = 0.0f, sd = 0.0f;
    // else a wall, rail, riser or underside: between the decks of its own cell and the next ones, by its height
    for (int a = -2; a <= 2; a++) {
      for (int b = -2; b <= 2; b++) {
        const auto it = decks.find(key(cx + a, cz + b));
        if (it == decks.end()) {
          continue;
        }
        const auto& v = it->second;
        const auto& sv = smooth[it->first];
        int lo = -1, hi = -1;
        for (size_t i = 0; i < v.size(); i++) {
          if (v[i].y <= g[1] + 3.0f) {
            lo = lo < 0 || v[i].y > v[size_t(lo)].y ? int(i) : lo;
          } else {
            hi = hi < 0 || v[i].y < v[size_t(hi)].y ? int(i) : hi;
          }
        }
        float val;
        if (lo >= 0 && g[1] - v[size_t(lo)].y <= 3.0f) {
          val = sv[size_t(lo)];
        } else if (lo >= 0 && hi >= 0 && v[size_t(hi)].y - v[size_t(lo)].y < 80.0f) {
          const float t = (g[1] - v[size_t(lo)].y) / (v[size_t(hi)].y - v[size_t(lo)].y);
          val = sv[size_t(lo)] * (1.0f - t) + sv[size_t(hi)] * t;
        } else if (lo >= 0 && g[1] - v[size_t(lo)].y < 150.0f) {
          val = sv[size_t(lo)];
        } else if (hi >= 0 && v[size_t(hi)].y - g[1] < 40.0f) {
          val = sv[size_t(hi)];
        } else {
          continue;
        }
        const float px = (float(cx + a) + 0.5f) * kCell - g[0], pz = (float(cz + b) + 0.5f) * kCell - g[2];
        const float wgt = std::exp(-(px * px + pz * pz) / 36.0f);
        sw += wgt, sd += wgt * val;
      }
    }
    if (sw <= 1e-4f) {
      return false;
    }
    d = sd / std::fmax(sw, 0.5f); // (fades to 0 where only a cell's edge reaches)
    return std::fabs(d) >= 0.25f;
  };
  int bentShapes = 0, bentVerts = 0;
  float most = 0.0f;
  // $TTYD_REMAKE_AUTOFIT_BEND=0: no vertex moves at all (the bend tore walls and opened seams: census stills r2);
  // instead every character is drawn on the drawn deck under it, within the clamp (the FEET table, below)
  static const bool bend = envOn("TTYD_REMAKE_AUTOFIT_BEND"); // (off: =1 bends, the census prototype)
  for (Shape& s : m.shapes) {
    if (!bend) {
      break;
    }
    if (s.skin >= 2 || s.pos.empty() || s.bone < 0 || size_t(s.bone) >= sRoomWorld.size() || !shown(s) ||
        size_t(s.mat) >= m.mats.size() || m.mats[size_t(s.mat)].sky) {
      continue;
    }
    const auto& w = sRoomWorld[size_t(s.bone)];
    const float a00 = w[0], a01 = w[1], a02 = w[2], a10 = w[4], a11 = w[5], a12 = w[6], a20 = w[8], a21 = w[9],
                a22 = w[10];
    const float det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    if (std::fabs(det) < 1e-12f) {
      continue;
    }
    const float up[3] = {(a02 * a21 - a01 * a22) / det, (a00 * a22 - a02 * a20) / det, (a01 * a20 - a00 * a21) / det};
    const bool already = std::any_of(sBent.begin(), sBent.end(), [&](const BentShape& b) { return b.s == &s; });
    BentShape saved{&s, s.pos, {s.lo[0], s.lo[1], s.lo[2]}, {s.hi[0], s.hi[1], s.hi[2]}, {}};
    int nv = 0;
    for (size_t v = 0; v + 2 < s.pos.size(); v += 3) {
      float g[3], d = 0.0f;
      world(w, &saved.pos[v], g);
      if (!field(g, d)) {
        continue;
      }
      for (int i = 0; i < 3; i++) {
        s.pos[v + size_t(i)] += up[i] * d / k;
      }
      most = std::fmax(most, std::fabs(d));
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
    if (!already) {
      sBent.push_back(std::move(saved));
    }
    bentShapes++;
    bentVerts += nv;
  }
  // 5. the feet table: the stair decks' GameCube floor and visible tread
  // (only treads within the clamp of the ramp, and only where no other drawn deck of the cell already lies on the
  // GameCube floor: there the feet are on a drawn floor as they are; win_00's ground took a curb's -14, run c_after)
  for (const auto& [kk, v] : decks) {
    for (const Deck& e : v) {
      const float moved = bend ? smooth[kk][size_t(&e - v.data())] : 0.0f;
      if (e.gc && !e.stair && std::fabs(e.y + moved - e.h) < 1.5f) {
        sFeet[kk].emplace_back(e.h, e.h); // (a drawn floor on the GameCube's here: feet as they are, the nearest wins)
        continue;
      }
      if (!(e.stair || (!bend && e.gc)) || std::fabs(e.y - e.h) > kFeetClamp) {
        continue;
      }
      bool onFloor = false;
      for (const Deck& o : v) {
        onFloor = onFloor || (&o != &e && std::fabs(o.y - e.h) < 1.5f);
      }
      if (!onFloor) {
        sFeet[kk].emplace_back(e.h, e.y);
      }
    }
  }
  sFeetRoom = sRoom;
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  RLOG("%s: autofit: %zu deck cells, %d over a GameCube floor, %d off (bent), %d stairs (feet), %d shapes / %d "
       "vertices moved, up to %.1f, %.0f ms",
       sRoom->map, nCells, nGc, nOff, nStair, bentShapes, bentVerts, most, ms);
  sArmed = false;
}

/* the height a character standing at (x, y, z) (GameCube units: its feet, on the GameCube's floor) is drawn up or
 * down to stand on the visible tread: 0 off stairs, outside the remake look, in battle, or with the fit off */
float stairOffset(float x, float y, float z) {
  if (!on() || envOff("TTYD_REMAKE_AUTOFIT_FEET") || sInBattleStage || sFeetRoom != sRoom || sFeet.empty()) {
    return 0.0f;
  }
  const int cx = int(std::floor(x / kCell)), cz = int(std::floor(z / kCell));
  float best = 1e9f, off = 0.0f;
  for (int r = 0; r <= 1; r++) {
    for (int a = -r; a <= r; a++) {
      for (int b = -r; b <= r; b++) {
        if (std::max(std::abs(a), std::abs(b)) != r) {
          continue;
        }
        const auto it = sFeet.find(key(cx + a, cz + b));
        if (it == sFeet.end()) {
          continue;
        }
        for (const auto& [h, vy] : it->second) {
          const float dist = std::fabs(h - y) + float(r) * 2.0f;
          if (std::fabs(h - y) < 30.0f && dist < best && std::fabs(vy - h) <= kFeetClamp) {
            best = dist;
            // (full on the floor; fading out over a jump's first 30 units, so a jump does not pop)
            const float fade = std::fmin(1.0f, std::fmax(0.0f, (30.0f - std::fabs(h - y)) / 27.0f));
            off = fade * std::fmax(-kFeetClamp, std::fmin(kFeetClamp, vy - h));
          }
        }
      }
    }
    if (best < 1e9f) {
      break;
    }
  }
  return off;
}

} // namespace autofit

#include "remake_objfeet.inc" // the feet on placed objects (objfeet::query; $TTYD_REMAKE_AUTOFIT_OBJFEET=0 off)

/* the height a character standing at (x, y, z) (GameCube units: its feet, on the GameCube's floor) is drawn up or
 * down to stand on what is seen: a placed object's visible top (remake_objfeet.inc), else the visible stair tread
 * (autofit::stairOffset); 0 elsewhere, outside the remake look, in battle, or with the fit off. Not eased (the feet
 * probe's "feetoff"); portRemake3dCharDraw draws with objfeetDrawn, the same eased per character */
extern "C" float portRemake3dFeetOffset(float x, float y, float z) {
  float off = 0.0f;
  if (objfeet::query(x, y, z, off)) {
    return off;
  }
  return autofit::stairOffset(x, y, z);
}

/* 1 while the character draws that follow are in the world's camera (remake_3d_pc.c), 0 after: only those take the
 * feet offset */
extern "C" void portRemake3dFeetWorld(int on) {
  sFeetWorld = on;
}
