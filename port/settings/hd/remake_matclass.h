// Remake maps and models: one material system (remake_matclass.cpp). Every material the remake's rooms, objects and
// items use is sorted into a class by what its own file says (its shader program, shader options, render infos and
// sampler textures), and the class decides how the drawer shows it: blending, culling, alpha test, whether its
// vertex colours are a colour, whether it is a decal (and which kind), and its baked shadow map. This replaces the
// one-material-at-a-time fixes (names and numbers only: nothing of the player's files is kept here).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <dolphin/gx.h>

namespace rmc {

// what a material is, for the drawer
enum class Kind : uint8_t {
  Surface,     // drawn as a surface (the "base" and forward programs)
  DecalAdd,    // a light pool or glow laid on a surface: its colour added (decal/light, fake reflection)
  DecalMul,    // a shadow or occlusion laid on a surface: the surface times its picture (decal/shadow, occlusion)
  DecalMM,     // a baked shadow laid on a surface: the surface times its map's occlusion x shadow (decal/multimap)
  DecalAlbedo, // a picture laid on a surface (graffiti, stains): blended over, lit (decal/base, decal/detail)
  Fog,         // a fog volume's card (the extended base archive/meshfog): not drawn (the remake fades it by depth)
  Cover,       // the backdrop's clear colour (forward/clearcolor: the cover material): not drawn
  Hidden,      // never drawn: the grass boxes (basic/basic), stand-in decals with no picture
};
enum class Blend : uint8_t { Opaque, Trans, Add, Mul };

struct Class {
  Kind kind = Kind::Surface;
  Blend blend = Blend::Opaque;
  bool cullBack = false;
  bool alphaTest = false;   // shader option alpha test (at alphaRef)
  uint8_t alphaRef = 128;   // the material's alpha reference (0..1) in 0..255
  bool vtxColour = false;   // vertex colours are a colour to multiply (never in rooms: see the .cpp)
  int colourSlot = -1;      // the texture whose picture is drawn (_a0; _m0 for DecalMM; -1 none named)
  bool decay = false;       // a multimap decal whose _p0 is the decay ramp (its map is one flat colour): the
                            // ramp is its footprint, 1 at its middle to 0 at its rim (drawn as a weight on TEXMAP5)
  int patternSlot = -1;     // the star plane program: the picture (_p0) seen through the albedo's alpha (the stars), or -1
  int mulPatternSlot = -1;  // the pattern option surfaces: the paper pattern (_p0) on the fourth UVs (_u3): its black
                            // takes patternColour (by default only the blocks' "?" and the locks' keyholes;
                            // $TTYD_REMAKE_PATTERN=1 all, =0 none), or -1
  uint8_t patternColour[3] = {0, 0, 0}; // the material's pattern colour: the pattern's colour (the "?" block's cream)
  bool greenGrey = false;   // the tracing paper archive: _a0 is packed (R, B constant): drawn as its green, blended by alpha
  bool aurora = false;      // the aurora sheet program (mri's ground): _a0 is a rainbow ramp (RGB) and a pattern mask (alpha);
                            // drawn as the base (the albedo's flat right half, x the vertex colour) lit, plus the
                            // mask times the ramp
  bool auroraGlint = false; // ...its _p0 is a real glint mask (Cmn_*_GroundA_Mask), on TEXMAP4
  int bakeSlot = -1;        // the baked occlusion (red) x sun shadow (green) map on the second UVs (_m0), or -1
  bool bakeOcc = false;     // its red is read (the occlusion option)
  bool bakeShadow = false;  // its green is read (the bake shadow option; occlusion-only maps hold green 0)
  bool bakeWant = false;    // its options read an _m0 (real or the stand-in): a placed object's own baked map, in the
                            // room's graphics/textures/dispos/<room>.bntx, takes its place
  bool edge = false;        // the paper edge (the edge option, _e0 bound): faces whose third UVs (_u2) read white in
                            // the common edge texture (u >= 1/2) are the paper's cut edge, drawn in edgeColour
                            // ($TTYD_REMAKE_EDGE=1, or =mul: the albedo times it; a guess at the combine)
  uint8_t edgeColour[3] = {77, 77, 77}; // the material's edge_color (0.3 grey in most; end_00's curtain 0.2)
  bool unlit = false;       // drawn as painted (decals that add or multiply; emission skies)
  float opacity = 1.0f;     // the material's opacity x (decals: how strong)
  std::string program;      // "archive/program" (log)
  const char* why = "";     // the rule that decided (log)
};

// the material at FMAT `fmat` of a BFRES held in `data`; `character` for the characters' files (their vertex
// colours are kept)
Class read(const uint8_t* data, size_t size, uint64_t fmat, bool character);

// a decal's TEV setup over the drawer's stage 0 (texture x channel), for DecalAdd/DecalMul/DecalMM: sets the stage
// count itself (no post stage: the post colour is folded in for the added ones). Call after the drawer's and the
// material animations' setup for the shape; restore() puts back the drawer's (baseStages: 1, or 2 with its post).
// sunEighths: the sun's share of the light where it lies (0..8): a baked-shadow decal's shadow (green) darkens that
// share, its occlusion (red) the rest, as bakeStage splits a lit shape's bake ($TTYD_REMAKE_DECALSPLIT=0: R x G)
void decalStages(const Class& c, GXColor post, int sunEighths = 8);
void restore(int baseStages);

// the baked map (Class::bakeSlot) as TEV stages at `stage` on TEXCOORD3 / TEXMAP3 (the shape's second UVs, GX_VA_TEX1):
// the result times the light the map leaves: the sun's share (sunEighths of 8, the shape's sun over its ambient + sun)
// times the sun shadow (green), the rest times the occlusion (red), each only when its option reads it (`occ`,
// `shadow`). $TTYD_REMAKE_BAKESPLIT=0: the old occlusion x lerp(floor, 1, shadow) over all of it. Returns the stages
// used (0 when off: $TTYD_REMAKE_NOBAKE=1).
int bakeStage(int stage, bool occ, bool shadow, int sunEighths);
// the same split per colour channel: ks = the sun's share of each channel's light at full face (the shape's sun over
// its ambient + sun, shown), so a shadowed pixel keeps the ambient's hue, not a part of the sun's. Uses TEV REG0's
// constant (set here; the lamp pools later write REG0 over it). false: the old one-number split is wanted
// ($TTYD_REMAKE_BAKERGB=0), or the bake is off; then call bakeStage
bool bakeRgbOn();
int bakeStageRgb(int stage, bool occ, bool shadow, GXColor ks);
bool bakeOn();

bool edgeOn(); // $TTYD_REMAKE_EDGE set (1 or mul)

// the pattern seen through the albedo's alpha (Class::patternSlot) as a TEV stage at `stage` on TEXCOORD0 / TEXMAP4:
// lerp(pattern, the result, its alpha), alpha 1 after. Returns the stages used (1).
int patternStage(int stage);
// the paper pattern (Class::mulPatternSlot) as a TEV stage at `stage` on TEXCOORD5 / TEXMAP6 (the shape's _u3 in
// GX_VA_TEX2): lerp(KCOLOR2 x the lit channel, the result, the pattern), alpha kept; the drawer loads KCOLOR2 (the
// pattern's colour x its post colour). Uses REG2 (written before read). Sets TEXCOORD1..5 (1..3 left as the bake
// stage set them when `bake`); the drawer must then generate 6 texture coordinates. Returns the stages used (2).
int mulPatternStage(int stage, bool bake);
// the aurora sheet program: stage 0 the lit channel (the vertex colour's where bound) times the base, the albedo's flat right
// half (TEXCOORD5 held at u 0.75, v 0.5 by GX_TEXMTX4), then the mask (_a0's alpha, x the glint on TEXMAP4 when
// `glint`) times _a0's rainbow ramp (TEXCOORD4, GX_TEXMTX3) added; the drawer must then generate 6 texture
// coordinates. Returns the stages used after stage 0 (2, 3 with the glint).
int auroraStages(int stage, bool vertexColour, bool glint);
// the paper edge (Class::edge) as TEV stages at `stage`: the edge mask (the common edge texture's step, the drawer's on TEXMAP5)
// on TEXCOORD1 (the shape's _u2 in GX_VA_TEX3); PREV = lerp(PREV, edge, mask), edge = KCOLOR1 x the lit channel
// (the edge colour in place of the albedo) or, `mul`, PREV x KCOLOR1 (the albedo times it). The drawer loads KCOLOR1
// (x its post colour unless `mul`) and the mask, and generates at least 2 texture coordinates. Uses REG2 (written
// before read: the bake and emission stages after it write theirs again). Returns the stages used (2).
int edgeStages(int stage, bool mul);
bool edgeMul(); // ($TTYD_REMAKE_EDGE=mul)

} // namespace rmc
