// Remake maps, the room's lamps (our own): the point and spot lights of a room's lamp file in the player's own files
// (one or more scenes, read with a BFRES reader of our own from the public format), played at the game's frame
// clock, placed in the GameCube's world, the strongest few loaded into GX's lights with a stable choice, and soft
// per-pixel pools for the room's surfaces (remake_3d.cpp poolStages). Aurora only.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <dolphin/gx.h>
#include <dolphin/mtx.h>

namespace rlamp {

// a room's placed object (a data_Mobj record: its name, its place in the remake room, its turn about up), for the
// lamps that belong to placed objects
struct Host {
  std::string record;
  float pos[3];
  float rotY;
};

// the room's lamps: <root>/map/field/<room> + the lamp file's suffix; "" none. The scene: the one named for the
// room's light state ("..._<state>"), else the first whose name doesn't say off. $TTYD_REMAKE_LAMPSCENE=<name or
// index> picks one for tests; $TTYD_REMAKE_LAMPSOFF=1: none
void load(const std::string& root, const std::string& room, const std::string& state = std::string());
// before the room draws: the scene's curves at `frame` (30 a second), then the lamps into the GameCube's world by the
// room's place (remake room -> world) and scale k
void place(const Mtx place, float k, float frame);
// lamps hung on bones of the room's model (a bone named the lamp's prefix + its name): bone(name, out) gives the
// bone's matrix in the room model (3x4, row-major), false none. Returns how many were bound
int bindBones(const std::function<bool(const std::string&, float[12])>& bone);
// lamps of placed objects ("<object><the prefix><light>"): each takes its place across from the nearest record of
// its object. Returns how many were bound
int bindHosts(const std::vector<Host>& hosts);
// a lit draw's setup: the chosen lamps into GX_LIGHT1.., in view space; returns their mask (0: none)
uint32_t toGx(const Mtx view);
// the mask toGx last loaded
uint32_t mask();
// held(): the stable choice is on ($TTYD_REMAKE_LAMPHOLD=0 off); any(): the room has lamps (or the battle's
// level-up spot is up), so a lit draw's channel takes spot attenuation all room long and its pipeline holds
bool held();
bool any();
// the lamps whose reach touches a world box, strongest at the box first, at most max: place, reach (where its light
// is down to a tenth), colour x brightness, and a score (that brightness at the box)
struct Pool {
  float p[3], end, rgb[3], score;
};
int pools(const float lo[3], const float hi[3], Pool* out, int max);

} // namespace rlamp
