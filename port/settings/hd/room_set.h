// Remake maps, the room's light set (our own reader and light): the sun, sky, fog, bloom, shadow and character
// values a room's set holds in the player's own settings files, the sub-params slots laid over a set, and the channel
// light every lit remake draw takes (our tone curve, Lambert on GX). Everything is read from the player's files on
// the device at run time; the set files' 32-bit keys are file-format identifiers, their roles described here in our
// own words. Aurora only (headless: remake_3d_headless.c stubs the C entry points).
#pragma once

#include <cstdint>
#include <string>

#include <dolphin/gx.h>

namespace rset {

// one set, as the light takes it. Angles in degrees in the remake room's axes; colours linear, HDR (may pass 1)
struct Set {
  bool ok = false;
  std::string name; // the set's name (a room, a room's state set, a battle theatre or stage)
  std::string slot; // the sub-params slot laid over it ("C1".."C12"; "" none)
  // the sun: how high and its turn about up (ours when the set has none: high and to one side), its colour
  bool sunSet = false;
  float sunUp = 55.0f, sunTurn = 30.0f;
  float sunRgb[3] = {1, 1, 1};
  // the sky: its tint times its strength (skyRgb), over the diffuse cube's mean (cubeRgb; cube: read), plus a
  // constant ambient (flat: the battle theatres' even light)
  float skyRgb[3] = {1, 1, 1};
  bool cube = false;
  float cubeRgb[3] = {0, 0, 0};
  float flat[3] = {0, 0, 0};
  float bounce = 1.0f; // the probes' (indirect light's) strength
  float shade = 0.0f;  // a lift of the probes' light some sets give (0 none; gor_01 and the battle stages 2)
  float k1384 = 0.5f;  // a value whose role we only guess (0.5 in most rooms, 2 in las_29): ours, ambient x (k / 0.5)^0.5
  float stops = 0.0f;  // the exposure offset, in stops
  // the sun shadow: on, its own sun (else the lit one's), how dark (0..1)
  bool shadow = true, shadowOwn = false;
  float shadowUp = 0.0f, shadowTurn = 0.0f, shadowDark = 1.0f;
  // the paper characters' shadow light: on, its own direction (else the sun's), turned toward the camera to within
  // paperLimit degrees (paperFace)
  bool paper = true, paperOwn = false, paperFace = false;
  float paperUp = 60.0f, paperTurn = 30.0f, paperLimit = 60.0f;
  // fog: shown, its near and far ends (remake units), colour x strength, laid over the scene (false: added to it)
  bool fog = false;
  float fogNear = 0.0f, fogFar = 0.0f, fogRgb[3] = {0, 0, 0};
  bool fogLaid = true;
  // bloom: shown, its threshold (the scene's HDR) and strength (0..1)
  bool bloom = false;
  float bloomCut = 1.0f, bloomGain = 0.0f;
  // the vignette: shown, where it starts (a share of the half diagonal), how soft, round (else the screen's shape)
  bool vignette = false;
  float vigSize = 1.0f, vigSoft = 0.5f;
  bool vigRound = false;
  // the characters' light (their own settings file, by the room): a set read; the shares of indirect and direct
  // light, how much light changes them at all (0..1), a floor of self-light, the wrap of their lit side, an add colour
  bool chars = false;
  float chIndirect = 1.0f, chDirect = 1.0f, chLit = 1.0f, chFloor = 0.0f, chWrap = 0.5f, chAdd[3] = {0, 0, 0};
};

// the probes' light gain of the set: its bounce, lifted by its shade (ours: x (1 + shade x the tuning share))
float probeGain(const Set& s);
float skyGain(const Set& s);

// the set the light is on now
const Set& now();
// set `name` from the player's settings (parsed once) into now(); false: none (now() unchanged)
bool read(const std::string& root, const std::string& name);
// whether the settings hold a set `name`
bool has(const std::string& root, const std::string& name);
void clear();
// now() replaced whole (a sub-params blend)
void put(const Set& s);
// the sub-params slot `slot` ("C1".."C12") of now()'s set laid over it: a value the slot has replaces the set's, one
// it lacks keeps the set's. false: no such slot (now() unchanged)
bool slot(const std::string& root, const std::string& slot);
// the first slot of now()'s set whose place is `place` ("" none)
std::string slotAt(const std::string& root, const std::string& place);

// CRC-32 (IEEE 802.3, reflected; the set files name their sets this way)
uint32_t crc(const char* s);

// ---- the channel light (ours) ----
// a light value of the scene (linear, HDR) as the channel shows it: the set's exposure offset, our tone curve (linear
// to a knee, then an exponential shoulder toward white), then the display gamma; 0..1
float shown(float hdr);
// the light's headroom (ours): with the room light pass composing the frame, the lit values go to GX at 1/h of
// their shown size (up to h, soft-shouldered) and the pass multiplies the lit pixels back by h, so a dark remake
// texture under a bright set's light reads past its own colour as the remake's HDR light does; 1: none
void setHeadroom(float h);
float headroom();
// the shown light as GX takes it (a channel's register or a vertex colour): shown(), or with headroom its HDR
// shown value over the headroom
float shownGx(float hdr);
// a lit draw's GX channel from the light it stands in: amb = shown(a), diff = shown(a + s) - shown(a), per channel,
// so N.L 0 shows a and N.L 1 shows a + s with GX's straight line between (Lambert through our tone)
void channel(const float a[3], const float s[3], GXColor& amb, GXColor& diff);
// the set's bloom threshold as the shown frame has it (bloom_aurora.c thresholds the shown frame); >= 1: only
// emissive things would reach it, so no bloom
float bloomShown();
// the environment colour a reflection that finds nothing takes: the set's sky (HDR); false without a set
bool skyColour(float out[3]);

} // namespace rset
