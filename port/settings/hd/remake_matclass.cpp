// Remake maps and models: one material system (remake_matclass.h).
//
// What the census of the player's files found (12,625 materials in the rooms,
// battle stages, objects and items, every one read):
// - The shader program (FMAT +0x20: archive @0, program @8) sorts them: base/base 68% (the lit surfaces),
//   decal/* 20% (multimap, light, base, shadow, occlusion, detail, fake reflection, dark flame, kururin), forward/*
//   8% (glass, water, skies, clearcolor covers), then the extended base archive/its emission program, basic/basic (the grass boxes),
//   the extended base archive/meshfog (fog cards), base/its vertex colour program (Gobj grass), translucency, tracing paper, aurora sheets.
// - Decals have no render infos and are quads laid on a surface: light adds a colour (black where nothing), shadow and
//   occlusion multiply a white-backed picture, multimap writes the surface's baked map (red occlusion, green sun
//   shadow) through a picture in its _m0 slot, base and detail lay an albedo picture with alpha. A decal whose picture
//   is one flat colour (an 8x8 constant) takes its footprint from the remake's projection, which isn't drawn here:
//   those are left out (the drawer checks the texture; jin_04's flat blue, hei_07's green quad).
// - Vertex colours: a material uses them only when its shader assign binds "_c0". Where it does (base/base and its
//   kin), they are NOT the albedo's tint: the albedo already holds the colour (aaa_00's bottles are coloured in the
//   atlas, their vertex colours are other colours), and ground, cliffs and trunks carry black ones (hei_00 grass ground,
//   nok_00 Cliff, the tree object Trunk, the battle floor StgFloorA). With the edge option they are the paper edge's
//   colour (the edge drawn through the common edge texture on the third UV set; a guess). base/its vertex colour program (Gobj grass, carpets)
//   binds a one-channel weight (179,0,0: likely wind). forward/* never binds them though meshes carry some (black glass
//   corners). So rooms and objects never multiply them; characters keep theirs.
// - _m0 with the occlusion option / the bake shadow option (51% of materials have a real one, not the dummy bake map): a baked map
//   on the second UV set (_u1), red = occlusion, green = sun shadow, blue unused (the dummy bake map is (1,1,0): neutral).
// - Render infos: blend opaque / trans / transadd / its other trans mode / blend / addmul / mul; culling back / none.
//   Option alpha test with the parameter alpha reference.
#include "remake_matclass.h"
#include "port/remake_names.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <dolphin/mtx.h>

namespace rmc {
namespace {

struct Rd {
  const uint8_t* d;
  size_t n;
  bool ok(uint64_t o, size_t len) const { return o + len <= n && o + len >= o; }
  uint8_t u8(uint64_t o) const { return ok(o, 1) ? d[o] : 0; }
  uint16_t u16(uint64_t o) const { return ok(o, 2) ? uint16_t(d[o] | d[o + 1] << 8) : 0; }
  uint32_t u32(uint64_t o) const {
    return ok(o, 4) ? uint32_t(d[o]) | uint32_t(d[o + 1]) << 8 | uint32_t(d[o + 2]) << 16 | uint32_t(d[o + 3]) << 24 : 0;
  }
  uint64_t u64(uint64_t o) const { return uint64_t(u32(o)) | uint64_t(u32(o + 4)) << 32; }
  float f32(uint64_t o) const {
    const uint32_t v = u32(o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
  std::string str(uint64_t o) const {
    if (o == 0 || !ok(o, 2)) {
      return {};
    }
    const uint16_t len = u16(o);
    return ok(o + 2, len) ? std::string(reinterpret_cast<const char*>(d + o + 2), len) : std::string();
  }
  // a dictionary's keys in order (u32 magic, u32 count, (count + 1) 16-byte nodes, key at +8; node 0 the root)
  std::vector<std::string> dict(uint64_t o) const {
    std::vector<std::string> out;
    if (o == 0) {
      return out;
    }
    const uint32_t cnt = std::min<uint32_t>(u32(o + 4), 256);
    for (uint32_t i = 0; i < cnt; i++) {
      out.push_back(str(u64(o + 8 + 16 * uint64_t(i + 1) + 8)));
    }
    return out;
  }
};

bool envOn(const char* k) {
  const char* v = std::getenv(k);
  return v != nullptr && v[0] != '\0' && v[0] != '0';
}

bool has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }

} // namespace

Class read(const uint8_t* data, size_t size, uint64_t o, bool character) {
  const Rd r{data, size};
  Class c;
  const std::string name = r.str(r.u64(o + 8));
  // render infos (0x18 each: name, data, count u16 @0x10, type u8 @0x12: 0 int, 1 float, 2 string)
  std::string blend, culling;
  const uint64_t ri = r.u64(o + 0x10);
  const int nRi = r.u16(o + 0x9A);
  for (int k = 0; k < nRi && k < 64; k++) {
    const uint64_t e = ri + uint64_t(k) * 0x18;
    if (r.u8(e + 0x12) != 2 || r.u16(e + 0x10) < 1) {
      continue;
    }
    const std::string key = r.str(r.u64(e));
    if (key == "blend") {
      blend = r.str(r.u64(r.u64(e + 8)));
    } else if (key == "culling") {
      culling = r.str(r.u64(r.u64(e + 8)));
    }
  }
  // shader assign: archive, program, vertex attributes bound, options (string values)
  const uint64_t sa = r.u64(o + 0x20);
  const std::string archive = sa != 0 ? r.str(r.u64(sa)) : std::string();
  const std::string program = sa != 0 ? r.str(r.u64(sa + 8)) : std::string();
  c.program = archive + "/" + program;
  bool assignsC0 = false;
  auto opt = [&](const char* want) {
    if (sa == 0) {
      return std::string();
    }
    const auto keys = r.dict(r.u64(sa + 0x38));
    const uint64_t vals = r.u64(sa + 0x30);
    for (size_t i = 0; i < keys.size() && i < r.u16(sa + 0x46); i++) {
      if (rtNameEq(want, keys[i].c_str())) { // (want: a name, or a key: port/remake_names.h)
        return r.str(r.u64(vals + 8 * i));
      }
    }
    return std::string();
  };
  if (sa != 0) {
    for (const std::string& a : r.dict(r.u64(sa + 0x18))) {
      assignsC0 = assignsC0 || a == "_c0";
    }
  }
  // samplers (dict @0x48) and their textures (names @0x30), in the same order
  const auto samplers = r.dict(r.u64(o + 0x48));
  const int nTex = r.u8(o + 0x9D);
  std::vector<std::string> tex;
  for (int k = 0; k < nTex; k++) {
    tex.push_back(r.str(r.u64(r.u64(o + 0x30) + 8 * uint64_t(k))));
  }
  auto slot = [&](const char* s) {
    for (size_t i = 0; i < samplers.size() && i < tex.size(); i++) {
      if (samplers[i] == s) {
        return int(i);
      }
    }
    return -1;
  };
  // shader parameters (0x20 each: name @8, size @0x11, value offset u16 @0x12 into the values @0x60)
  float alphaRef = 0.5f;
  const uint64_t pa = r.u64(o + 0x50), pv = r.u64(o + 0x60);
  for (int k = 0; k < r.u16(o + 0x9E) && k < 256; k++) {
    const uint64_t e = pa + uint64_t(k) * 0x20;
    const std::string pn = r.str(r.u64(e + 8));
    if (rtNameEq("#hf0542e314070be61", pn.c_str())) {
      alphaRef = r.f32(pv + r.u16(e + 0x12));
    } else if (pn == "opacity") {
      c.opacity = std::clamp(r.f32(pv + r.u16(e + 0x12)), 0.0f, 1.0f);
    } else if (rtNameEq("#h5c250355f2b03fec", pn.c_str()) && r.u8(e + 0x11) >= 12) {
      for (int k = 0; k < 3; k++) {
        c.patternColour[k] = uint8_t(std::clamp(r.f32(pv + r.u16(e + 0x12) + 4 * uint64_t(k)), 0.0f, 1.0f) * 255.0f + 0.5f);
      }
    } else if (pn == "edge_color" && r.u8(e + 0x11) >= 12) {
      for (int k = 0; k < 3; k++) {
        c.edgeColour[k] = uint8_t(std::clamp(r.f32(pv + r.u16(e + 0x12) + 4 * uint64_t(k)), 0.0f, 1.0f) * 255.0f + 0.5f);
      }
    }
  }
  // the samplers the shader reads (the sampler assign's keys, @0x28): base/base and its emission program bind _e0, the
  // forward programs (glass, water) and the star plane program don't, though their options say the edge option
  bool assignsE0 = false;
  if (sa != 0) {
    for (const std::string& a : r.dict(r.u64(sa + 0x28))) {
      assignsE0 = assignsE0 || a == "_e0";
    }
  }

  c.cullBack = culling == "back";
  c.alphaTest = opt("#h67661c80f0a69838") == "1";
  c.alphaRef = uint8_t(std::clamp(alphaRef, 0.0f, 1.0f) * 255.0f + 0.5f);
  c.blend = blend == "trans" || rtNameEq("#hf5b8b1e1aeb390c7", blend.c_str()) || blend == "blend" ? Blend::Trans
            : blend == "transadd" || blend == "addmul"                 ? Blend::Add
            : blend == "mul"                                          ? Blend::Mul
                                                                      : Blend::Opaque;
  c.colourSlot = slot("_a0"); // (-1: none named so; the drawer keeps its own pick)
  // vertex colours: characters keep theirs; rooms and objects never multiply them (see the top)
  c.vtxColour = character && (assignsC0 || sa == 0);
  c.why = "surface";
  // forward/base without the sun shading option (193 opaque, the skies, backdrop mountains, clouds, lamps): the
  // remake draws texture x (1 + emission), no light. $TTYD_REMAKE_FWDLIT=1: lit
  static const bool fwdLit = [] {
    const char* e = std::getenv("TTYD_REMAKE_FWDLIT");
    return e != nullptr && e[0] == '1';
  }();
  if (!fwdLit && !character && archive == "forward" && program == "base" && opt("#hea2439f0fe8bcdf7") != "1") {
    c.unlit = true;
    c.why = "forward unlit";
  }

  // the baked map: _m0 when the options read it and it isn't the stand-in
  const int m0 = slot("_m0");
  // (each channel only when its option reads it: 204 occlusion-only maps (hei_00's StoneMonumentA/B) hold green 0, which
  // read as sun shadow halved them; $TTYD_REMAKE_BAKEBOTH=1 reads both channels whatever the options, the old way)
  static const bool both = [] {
    const char* e = std::getenv("TTYD_REMAKE_BAKEBOTH");
    return e != nullptr && e[0] == '1';
  }();
  c.bakeOcc = both || opt("#hcad8360e13e3a143") == "1";
  c.bakeShadow = both || opt("#h48a78f58381aabd9") == "1";
  if (m0 >= 0 && (c.bakeOcc || c.bakeShadow) && !has(tex[size_t(m0)], "Dummy")) {
    c.bakeSlot = m0;
  }
  c.bakeWant = m0 >= 0 && (c.bakeOcc || c.bakeShadow);
  // two bakes blended (the bake blend option: 255 materials, gor_00 20, tou_03 16, gon_11 11, end_00 9, the ships and the
  // houses' insides): _m0 is <name>_Bld1_MM, _l0 <name>_Bld2_MM, the second another lighting (end_00's curtain: red
  // 0..255 in Bld1, 171..255 in Bld2: lit). What weighs them isn't in the material (a scene value, a guess): _m0
  // alone is drawn; $TTYD_REMAKE_BAKEBLEND=2 draws _l0 alone, to see the other state
  static const bool blend2 = [] {
    const char* e = std::getenv("TTYD_REMAKE_BAKEBLEND");
    return e != nullptr && e[0] == '2';
  }();
  if (blend2 && c.bakeSlot >= 0 && opt("#h2ee597fe9d3040bc") == "1") {
    const int l0 = slot("_l0");
    if (l0 >= 0 && !has(tex[size_t(l0)], "Dummy")) {
      c.bakeSlot = l0;
    }
  }
  // las_10's star tiles: the albedo's alpha cuts the stars, and through them shows _p0 (a rainbow wave pattern)
  if (rtNameEq("#hcfae8bfd45cf2e55", program.c_str())) {
    const int p0 = slot("_p0");
    if (p0 >= 0 && !has(tex[size_t(p0)], "Dummy")) {
      c.patternSlot = p0;
      c.why = "pattern through alpha";
    }
  }
  // mri's and win's aurora sheets (36: the grounds, win's mountain aurora sheet hedge sheen): the albedo's left half is
  // the rainbow ramp (two strips), its right half one flat grey, the base colour (win ground 52, mri ground 21,
  // ground 38, mri_00 and mountain aurora sheet 0: transadd adds only the sheen), its alpha the leaf-vine pattern; _p0
  // (Cmn_*_GroundA_Mask, a streaked grey, mean 176) the glint over the sheen; the vertex colour, where bound, on
  // the base too
  if (rtNameEq("#h7d152f10d9a07bb5", archive.c_str()) && rtNameEq("#h7d152f10d9a07bb5", program.c_str())) {
    const int p0 = slot("_p0"), d0 = slot("_d0");
    c.aurora = true;
    c.auroraGlint = p0 >= 0 && !has(tex[size_t(p0)], "Dummy");
    c.patternSlot = c.auroraGlint ? p0 : d0; // (d0: bound, unused, so the drawer runs the stages)
    c.vtxColour = assignsC0;
    c.why = "aurora sheet";
  }
  // tracing-paper leaves (mri's big tree, win's tree): _a0 holds R 206 and B 255 throughout, the shading in green and
  // the leaf (translucent, alpha to ~0.6) in alpha: white paper, layered see-through
  if (rtNameEq("#h9840d489ae87943e", archive.c_str())) {
    c.greenGrey = true;
    c.blend = Blend::Trans;
    c.why = "tracing paper";
  }
  // the paper pattern (the pattern option: 1363 materials; the gradation ramp 467, a 1x512 ramp white to black;
  // the battle back face pattern 410; the crosshatches 117, nok_00's river crosshatch grey 189..255): _p0 on the fourth
  // UVs (_u3: nok_00 river's run -12..14, 25 repeats across the river where its _u0 picks one swatch of an 8x8
  // four-colour river texture, which drew as flat cyan; aji_00 wall's 0..0.95 a wall-high gradation; gor_01's Ground
  // copies _u0). Where the pattern is black the surface takes the material's pattern colour, the pattern's colour: the
  // "?" block's question-mark pattern (a black "?" on white, u 0..3 round the block) with pattern colour (0.95, 0.90, 0.58) is the cream
  // "?" of the remake's own render (a gallery picture), and the badge block's same "?" with (0.86, 0.53,
  // 0.56) its pink one; the frost pattern white, keyhole pattern black, the gradations and dirt maps near-black (pattern colour is 0.3
  // grey, unused, in 8120 materials without the option). So: lerp(pattern colour lit, result, pattern).
  // Drawn by default only for the marks printed on the common blocks and locks (question-mark pattern, keyhole pattern: las_19's "?"
  // block drew blank); the ramps and dirt (walls, floors, battle backs) wait for captures: $TTYD_REMAKE_PATTERN=1 draws
  // every one, =0 none
  static const int patternMode = [] {
    const char* e = std::getenv("TTYD_REMAKE_PATTERN");
    return e == nullptr || e[0] == 0 ? 1 : e[0] == '0' ? 0 : 2;
  }();
  if (patternMode != 0 && !character && archive != "decal" && c.patternSlot < 0 && !c.aurora &&
      opt("#hc97df45622d650a0") == "1") {
    const int p0 = slot("_p0");
    if (p0 >= 0 && !has(tex[size_t(p0)], "Dummy") &&
        (patternMode == 2 || rtNameEq("#h791ae3406b2707ae", tex[size_t(p0)].c_str()) ||
         rtNameEq("#hab87cf7c44cbb4bc", tex[size_t(p0)].c_str()))) {
      c.mulPatternSlot = p0;
    }
  }
  // the paper edge (the edge option: 6683 materials, 6531 of them base/base): the third UVs (_u2) put each vertex at
  // u ~0.2 or ~0.77 of the common edge texture (graphics/textures/common/default.bntx: 8x8, its left half 0, its right half 1).
  // The white ones are the paper's cut edge: on thin pieces (aaa_00's bed sheets, hei_00's ground sheet) their normals
  // lie across the sheet's thin axis (|n . thin| ~0.1), the black ones' along it (~0.8..1; scratch mat8/edgeuv.py).
  // Vertex colours are the same on both, so the edge's colour is the parameter edge_color. $TTYD_REMAKE_EDGE=1 draws
  // it (A/B, off until captures judge it)
  if (edgeOn() && !character && archive != "decal" && assignsE0 && opt("#h25f054ccbc96bbe4") == "1" &&
      slot("_e0") >= 0) {
    c.edge = true;
  }
  if (archive == "decal") {
    c.cullBack = false;
    c.bakeSlot = -1;
    c.bakeWant = false;
    const bool dummyA = c.colourSlot < 0 || has(tex[size_t(c.colourSlot)], "Dummy");
    if (program == "light" || rtNameEq("#hd38b81de52e26188", program.c_str())) {
      c.kind = Kind::DecalAdd;
      c.blend = Blend::Add;
      c.unlit = true;
      c.why = "decal adds light";
    } else if (program == "shadow" || program == "occlusion" || rtNameEq("#hde43b634628fde01", program.c_str())) {
      c.kind = Kind::DecalMul;
      c.blend = Blend::Mul;
      c.unlit = true;
      c.why = "decal darkens";
    } else if (program == "multimap" || rtNameEq("#h23eedb6d01b0cd55", program.c_str())) {
      c.kind = Kind::DecalMM;
      c.blend = Blend::Mul;
      c.unlit = true;
      c.colourSlot = m0 >= 0 ? m0 : c.colourSlot;
      c.why = "decal bakes shadow";
      // the flat ones (aji_03's a decal: R 129..140, G 255 throughout) come with the decay ramp in _p0, a 256x1
      // ramp from 1 down to 0: the soft footprint the flat map lacks; the shaped ones (the pipe object's mouths, aji_03's
      // fence shadow) come with the dummy pattern stand-in. Read here as a falloff from the decal's middle (radial
      // in its quad: GUESS at the ramp's coordinate; the shader isn't in the dump); $TTYD_REMAKE_DECAY=0 leaves it
      static const bool decayOff = [] {
        const char* e = std::getenv("TTYD_REMAKE_DECAY");
        return e != nullptr && e[0] == '0';
      }();
      const int p0 = slot("_p0");
      c.decay = !decayOff && p0 >= 0 && has(tex[size_t(p0)], "DecalDecay");
      if (m0 < 0 || has(tex[size_t(m0)], "Dummy")) {
        c.kind = Kind::Hidden;
        c.why = "decal map is a stand-in";
      }
    } else if (program == "base" || program == "detail") {
      c.kind = Kind::DecalAlbedo;
      c.blend = Blend::Trans;
      c.why = "decal picture";
    } else {
      c.kind = Kind::Hidden; // kururin and anything new: not drawn by us
      c.why = "decal of its own kind";
    }
    if (c.kind != Kind::DecalMM && dummyA && c.kind != Kind::Hidden) {
      c.kind = Kind::Hidden; // (normal-only details; their colour slot is the stand-in)
      c.why = "decal has no picture";
    }
  } else if (program == "meshfog") {
    c.kind = Kind::Fog;
    c.why = "fog card";
  } else if (program == "clearcolor") {
    c.kind = Kind::Cover;
    c.why = "backdrop cover";
  } else if (archive == "basic" && program == "basic") {
    c.kind = Kind::Hidden;
    c.why = "grass boxes";
  } else if (sa == 0 && nRi == 0 && !character) {
    c.kind = Kind::Hidden;
    c.why = "no shader";
  }
  (void)name;
  return c;
}

void decalStages(const Class& c, GXColor post, int sunEighths) {
  auto common = [](int st) {
    GXSetTevDirect(GXTevStageID(st));
    GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevAlphaOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevAlphaIn(GXTevStageID(st), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
    GXSetTevKAlphaSel(GXTevStageID(st), GX_TEV_KASEL_1);
  };
  // the opacity in eighths (the TEV's fixed konst fractions)
  static const GXTevKColorSel kFrac[9] = {GX_TEV_KCSEL_1_8, GX_TEV_KCSEL_1_8, GX_TEV_KCSEL_1_4, GX_TEV_KCSEL_3_8,
                                          GX_TEV_KCSEL_1_2, GX_TEV_KCSEL_5_8, GX_TEV_KCSEL_3_4, GX_TEV_KCSEL_7_8,
                                          GX_TEV_KCSEL_1};
  const GXTevKColorSel op = kFrac[std::clamp(int(c.opacity * 8.0f + 0.5f), 0, 8)];
  GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_RED, GX_CH_RED, GX_CH_ALPHA);
  GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_GREEN, GX_CH_GREEN, GX_CH_GREEN, GX_CH_ALPHA);
  GXSetNumTexGens(1);
  GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  if (c.kind == Kind::DecalMul) {
    // lerp(1, picture's red, opacity): a white-backed shadow (one-channel pictures hold it in red)
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
    GXSetTevKColorSel(GX_TEVSTAGE0, op);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ONE, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO);
    common(0);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP1);
    GXSetNumTevStages(1);
  } else if (c.kind == Kind::DecalMM) {
    // the map's occlusion (red) x shadow (green), then lerp(1, that, opacity)
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
    // ($TTYD_REMAKE_MMR=0 leaves the red out: if the remake's occlusion only dims the ambient, R x G overdarkens. A
    // guess either way)
    static const bool mmR = [] {
      const char* e = std::getenv("TTYD_REMAKE_MMR");
      return e == nullptr || e[0] != '0';
    }();
    // lighting #9: the shadow (green) darkens the sun's share of the light only and the occlusion (red) the rest,
    // shadow x Ks + occlusion x Ka, as bakeStage does a lit shape's bake. R x G took both to 0 where the sun's
    // shadow fell in the open: moo_01's long black wedge from the big rock, tou_06's black polygon under the stairs
    // (r60_r3dmap2), none of them in the remake. $TTYD_REMAKE_DECALSPLIT=0: R x G (the old way)
    static const bool split = [] {
      const char* e = std::getenv("TTYD_REMAKE_DECALSPLIT");
      return e == nullptr || e[0] != '0';
    }();
    if (split) {
      const int ks = std::clamp(sunEighths, 0, 8), ka = 8 - ks;
      // PREV = shadow x Ks
      GXSetTevKColorSel(GX_TEVSTAGE0, kFrac[ks]);
      GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, ks == 0 ? GX_CC_ZERO : GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO);
      common(0);
      GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP2);
      // PREV += occlusion x Ka (no occlusion read: Ka)
      GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
      GXSetTevKColorSel(GX_TEVSTAGE1, kFrac[ka]);
      if (ka == 0) {
        GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);
      } else {
        GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, mmR ? GX_CC_TEXC : GX_CC_ONE, GX_CC_KONST, GX_CC_CPREV);
      }
      common(1);
      GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP1);
    } else {
      GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, mmR ? GX_CC_TEXC : GX_CC_ONE);
      common(0);
      GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP1);
      GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
      GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_TEXC, GX_CC_ZERO);
      common(1);
      GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP2);
    }
    GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
    GXSetTevKColorSel(GX_TEVSTAGE2, op);
    GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ONE, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
    common(2);
    GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
    if (c.decay) {
      // lerp(1, that, footprint): the decay ramp as a weight from the quad's middle (the drawer binds it on TEXMAP5)
      GXSetTevOrder(GX_TEVSTAGE3, GX_TEXCOORD0, GX_TEXMAP5, GX_COLOR_NULL);
      GXSetTevColorIn(GX_TEVSTAGE3, GX_CC_ONE, GX_CC_CPREV, GX_CC_TEXC, GX_CC_ZERO);
      common(3);
      GXSetTevSwapMode(GX_TEVSTAGE3, GX_TEV_SWAP0, GX_TEV_SWAP1);
    }
    GXSetNumTevStages(c.decay ? 4 : 3);
  } else if (c.kind == Kind::DecalAdd) {
    // the picture x opacity x the room's post colour, added
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_TEXA, GX_CC_ZERO); // (its alpha weighs it)
    common(0);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
    GXSetTevKColorSel(GX_TEVSTAGE0, op); // (unused here)
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    const bool p = post.r != 0xFF || post.g != 0xFF || post.b != 0xFF;
    if (p) {
      GXSetTevKColor(GX_KCOLOR0, post);
      GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
      GXSetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K0);
      GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
      common(1);
      GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
      GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
    }
    GXSetNumTevStages(p ? 2 : 1);
  }
}

void restore(int baseStages) {
  GXSetNumTexGens(1);
  GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
  GXSetTevOp(GX_TEVSTAGE0, GX_MODULATE);
  GXSetTevDirect(GX_TEVSTAGE0);
  GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
  if (baseStages >= 2) {
    // the drawer's post stage (its colour still in K0)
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
  GXSetNumTevStages(u8(std::max(1, baseStages)));
}

int patternStage(int st) {
  // PREV = lerp(pattern, PREV, APREV) (the pattern as painted: the stars glow); alpha 1
  GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD0, GX_TEXMAP4, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(st), GX_CC_TEXC, GX_CC_CPREV, GX_CC_APREV, GX_CC_ZERO);
  GXSetTevAlphaIn(GXTevStageID(st), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
  GXSetTevKAlphaSel(GXTevStageID(st), GX_TEV_KASEL_1);
  GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevAlphaOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(st));
  GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP0);
  return 1;
}

int mulPatternStage(int st, bool bake) {
  // REG2 = the pattern's colour (KCOLOR2, the drawer's: pattern colour x the post colour) x the lit channel; then
  // PREV = lerp(REG2, PREV, pattern) (the pattern's RGB: black takes the colour; alpha kept)
  if (!bake) {
    GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetTexCoordGen(GX_TEXCOORD2, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetTexCoordGen(GX_TEXCOORD3, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  }
  GXSetTexCoordGen(GX_TEXCOORD4, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTexCoordGen(GX_TEXCOORD5, GX_TG_MTX2x4, GX_TG_TEX2, GX_IDENTITY);
  GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
  GXSetTevKColorSel(GXTevStageID(st), GX_TEV_KCSEL_K2);
  GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_RASC, GX_CC_KONST, GX_CC_ZERO);
  GXSetTevAlphaIn(GXTevStageID(st), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
  GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  GXSetTevAlphaOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(st));
  GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP0);
  const int s2 = st + 1;
  GXSetTevOrder(GXTevStageID(s2), GX_TEXCOORD5, GX_TEXMAP6, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(s2), GX_CC_C2, GX_CC_CPREV, GX_CC_TEXC, GX_CC_ZERO);
  GXSetTevAlphaIn(GXTevStageID(s2), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
  GXSetTevColorOp(GXTevStageID(s2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevAlphaOp(GXTevStageID(s2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(s2));
  GXSetTevSwapMode(GXTevStageID(s2), GX_TEV_SWAP0, GX_TEV_SWAP0);
  return 2;
}

bool edgeOn() {
  static const bool on = envOn("TTYD_REMAKE_EDGE");
  return on;
}

bool edgeMul() {
  static const bool mul = [] {
    const char* e = std::getenv("TTYD_REMAKE_EDGE");
    return e != nullptr && std::strcmp(e, "mul") == 0;
  }();
  return mul;
}

int edgeStages(int st, bool mul) {
  GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX3, GX_IDENTITY);
  // REG2 = KCOLOR1 x (the lit channel, or the result so far)
  GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, mul ? GX_COLOR_NULL : GX_COLOR0A0);
  GXSetTevKColorSel(GXTevStageID(st), GX_TEV_KCSEL_K1);
  GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, mul ? GX_CC_CPREV : GX_CC_RASC, GX_CC_KONST, GX_CC_ZERO);
  GXSetTevAlphaIn(GXTevStageID(st), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
  GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  GXSetTevAlphaOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(st));
  GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP0);
  // PREV = lerp(PREV, REG2, the mask)
  GXSetTevOrder(GXTevStageID(st + 1), GX_TEXCOORD1, GX_TEXMAP5, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_CPREV, GX_CC_C2, GX_CC_TEXC, GX_CC_ZERO);
  GXSetTevAlphaIn(GXTevStageID(st + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
  GXSetTevColorOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevAlphaOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(st + 1));
  GXSetTevSwapMode(GXTevStageID(st + 1), GX_TEV_SWAP0, GX_TEV_SWAP0);
  return 2;
}

int auroraStages(int st, bool vertexColour, bool glint) {
  // stage 0: the lit channel (the vertex colour's where bound) times the base, the albedo's right half: one flat
  // grey (win ground 52, mri 21/38, mri_00 and win's mountain aurora sheet 0), read at u 0.75 whatever the UVs (they
  // tile the whole picture). Drawn without it, the transadd hedge sheen (win_00..06 mountain aurora sheet) added a
  // quarter of the light over the hedges, and the grounds took the vertex colour (mri_03 yellow 0.67) or a quarter
  // of the light as their colour. $TTYD_REMAKE_AURORABASE=0: the old way (the channel alone, or a quarter of it)
  static const bool oldBase = [] {
    const char* e = std::getenv("TTYD_REMAKE_AURORABASE");
    return e != nullptr && e[0] == '0';
  }();
  if (oldBase) {
    if (vertexColour) {
      GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
    } else {
      GXSetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_1_4);
      GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_RASC, GX_CC_KONST, GX_CC_ZERO);
    }
  } else {
    Mtx base = {{0.0f, 0.0f, 0.0f, 0.75f}, {0.0f, 0.0f, 0.0f, 0.5f}, {0.0f, 0.0f, 1.0f, 0.0f}};
    GXLoadTexMtxImm(base, GX_TEXMTX4, GX_MTX2x4);
    GXSetTexCoordGen(GX_TEXCOORD5, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX4);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD5, GX_TEXMAP0, GX_COLOR0A0);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO);
  }
  GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
  GXSetTevKAlphaSel(GX_TEVSTAGE0, GX_TEV_KASEL_1);
  if (oldBase) {
    GXSetTexCoordGen(GX_TEXCOORD5, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY); // (generated, unused)
  }
  // REG2 = the pattern mask (_a0's alpha) x the sheen's strength. The remake's own render of mri_00 (a gallery
  // picture) shows dark leaves with a soft rainbow drifting slowly across the floor, not every leaf in
  // full colour (r60_matastc A4: far too strong): $TTYD_REMAKE_AURORA=<eighths> (default 3; 8 = the old full add),
  // $TTYD_REMAKE_AURORAF=<ramp cycles per unit along u + v> (default 0.25; the old 2)
  static const int eighths = [] {
    const char* e = std::getenv("TTYD_REMAKE_AURORA");
    return e != nullptr && e[0] != '\0' ? std::clamp(std::atoi(e), 0, 8) : 3;
  }();
  static const float freq = [] {
    const char* e = std::getenv("TTYD_REMAKE_AURORAF");
    return e != nullptr && e[0] != '\0' ? float(std::atof(e)) : 0.25f;
  }();
  static const GXTevKColorSel kFrac[9] = {GX_TEV_KCSEL_1_8, GX_TEV_KCSEL_1_8, GX_TEV_KCSEL_1_4, GX_TEV_KCSEL_3_8,
                                          GX_TEV_KCSEL_1_2, GX_TEV_KCSEL_5_8, GX_TEV_KCSEL_3_4, GX_TEV_KCSEL_7_8,
                                          GX_TEV_KCSEL_1};
  GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
  GXSetTevKColorSel(GXTevStageID(st), kFrac[eighths]);
  GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_TEXA, GX_CC_KONST, GX_CC_ZERO);
  GXSetTevAlphaIn(GXTevStageID(st), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
  GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  GXSetTevAlphaOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(st));
  GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP0);
  // the glint: REG2 x 2 x _p0 (Cmn_win/ground mask: vertical streaks of grey, 11..255, mean 176), on the first
  // UVs (TEXCOORD0: the ground's 1..17 across, the streaks tiled 16 times along the floor): the remake's gallery
  // (a gallery picture, win_00) shows the leaves glinting in sparkles and streaks, not one even sheen. x2 keeps the
  // mean strength near the old (2 x 0.69). A guess at the combine. $TTYD_REMAKE_AURORAGLINT=0: no glint
  static const bool glintOff = [] {
    const char* e = std::getenv("TTYD_REMAKE_AURORAGLINT");
    return e != nullptr && e[0] == '0';
  }();
  int n = 0;
  if (glint && !glintOff) {
    const GXTevStageID g = GXTevStageID(st + 1);
    GXSetTevOrder(g, GX_TEXCOORD0, GX_TEXMAP4, GX_COLOR_NULL);
    GXSetTevColorIn(g, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C2, GX_CC_ZERO);
    GXSetTevAlphaIn(g, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GXSetTevColorOp(g, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVREG2);
    GXSetTevAlphaOp(g, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GXSetTevDirect(g);
    GXSetTevSwapMode(g, GX_TEV_SWAP0, GX_TEV_SWAP0);
    n = 1;
  }
  st += n;
  // PREV += the rainbow ramp (_a0's RGB, its left strip) x REG2: indexed along the surface (TEXCOORD4: u fixed at the
  // strip, v running with u + v), where the remake indexes it by the view (a guess at its shimmer, still)
  Mtx ramp = {{0.0f, 0.0f, 0.0f, 0.125f}, {freq, freq, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}};
  GXLoadTexMtxImm(ramp, GX_TEXMTX3, GX_MTX2x4);
  GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTexCoordGen(GX_TEXCOORD2, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTexCoordGen(GX_TEXCOORD3, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTexCoordGen(GX_TEXCOORD4, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX3);
  GXSetTevOrder(GXTevStageID(st + 1), GX_TEXCOORD4, GX_TEXMAP0, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_ZERO, GX_CC_TEXC, GX_CC_C2, GX_CC_CPREV);
  GXSetTevAlphaIn(GXTevStageID(st + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
  GXSetTevColorOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevAlphaOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  GXSetTevDirect(GXTevStageID(st + 1));
  GXSetTevSwapMode(GXTevStageID(st + 1), GX_TEV_SWAP0, GX_TEV_SWAP0);
  return 2 + n;
}

bool bakeOn() {
  static const bool off = envOn("TTYD_REMAKE_NOBAKE");
  return !off;
}

bool bakeRgbOn() {
  static const bool v = [] {
    const char* e = std::getenv("TTYD_REMAKE_BAKERGB");
    return e == nullptr || e[0] != '0';
  }();
  return v && bakeOn();
}

int bakeStageRgb(int st, bool occ, bool shadow, GXColor ks) {
  if (!bakeOn()) {
    return 0;
  }
  // light' = ambient x occlusion + sun x shadow, per channel. bakeStage's one number (Ks from the luma) took the
  // sun's hue into the shade: dou_08's yellow-green low sun (0.7 0.8 0.3) over blue probes (0.10 0.25 1.51) left a
  // Ka share of the sun on every shadowed rock (olive, where the remake's grotto, gallery dou_09, is brown rock in
  // blue light); rsh_04's orange evening sun reddened its shaded walls the same way. With ks per channel the shade
  // keeps the ambient's colour exactly at full face (N.L 1), lit pixels are as before.
  // REG2 = shadow x ks + occlusion x (1 - ks) (ks: REG0's constant); PREV x REG2
  GXSetTevColor(GX_TEVREG0, GXColor{ks.r, ks.g, ks.b, 0xFF});
  GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_RED, GX_CH_RED, GX_CH_ALPHA);
  GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_GREEN, GX_CH_GREEN, GX_CH_GREEN, GX_CH_ALPHA);
  GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY); // (unused: TEXCOORD3 is ours)
  GXSetTexCoordGen(GX_TEXCOORD2, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTexCoordGen(GX_TEXCOORD3, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
  auto common = [](int s) {
    GXSetTevDirect(GXTevStageID(s));
    GXSetTevAlphaIn(GXTevStageID(s), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GXSetTevAlphaOp(GXTevStageID(s), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  };
  // REG2 = shadow x ks (no shadow read: ks)
  GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD3, GX_TEXMAP3, GX_COLOR_NULL);
  if (shadow) {
    GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
  } else {
    GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0);
  }
  GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  common(st);
  GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP2);
  // REG2 += occlusion x (1 - ks): lerp(occlusion, 0, ks) (no occlusion read: 1 - ks)
  GXSetTevOrder(GXTevStageID(st + 1), GX_TEXCOORD3, GX_TEXMAP3, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(st + 1), occ ? GX_CC_TEXC : GX_CC_ONE, GX_CC_ZERO, GX_CC_C0, GX_CC_C2);
  GXSetTevColorOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  common(st + 1);
  GXSetTevSwapMode(GXTevStageID(st + 1), GX_TEV_SWAP0, GX_TEV_SWAP1);
  // PREV x REG2
  GXSetTevOrder(GXTevStageID(st + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(st + 2), GX_CC_ZERO, GX_CC_CPREV, GX_CC_C2, GX_CC_ZERO);
  GXSetTevColorOp(GXTevStageID(st + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  common(st + 2);
  GXSetTevSwapMode(GXTevStageID(st + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
  return 3;
}

int bakeStage(int st, bool occ, bool shadow, int sunEighths) {
  if (!bakeOn()) {
    return 0;
  }
  // how dark the sun's baked shadow leaves a surface (the ambient still lights it): $TTYD_REMAKE_BAKE=<eighths>, 4
  static const int floorEighths = [] {
    const char* e = std::getenv("TTYD_REMAKE_BAKE");
    return e != nullptr && e[0] != '\0' ? std::clamp(std::atoi(e), 0, 8) : 4;
  }();
  static const GXTevKColorSel kFrac[9] = {GX_TEV_KCSEL_1_8, GX_TEV_KCSEL_1_8, GX_TEV_KCSEL_1_4, GX_TEV_KCSEL_3_8,
                                          GX_TEV_KCSEL_1_2, GX_TEV_KCSEL_5_8, GX_TEV_KCSEL_3_4, GX_TEV_KCSEL_7_8,
                                          GX_TEV_KCSEL_1};
  GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_RED, GX_CH_RED, GX_CH_ALPHA);
  GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_GREEN, GX_CH_GREEN, GX_CH_GREEN, GX_CH_ALPHA);
  GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY); // (unused: TEXCOORD3 is ours)
  GXSetTexCoordGen(GX_TEXCOORD2, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
  GXSetTexCoordGen(GX_TEXCOORD3, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
  auto common = [](int s) {
    GXSetTevDirect(GXTevStageID(s));
    GXSetTevAlphaIn(GXTevStageID(s), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GXSetTevAlphaOp(GXTevStageID(s), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  };
  // our split (the default; the textbook one, ambient occlusion on the indirect light only, the shadow on the
  // direct): the sun shadow (green) masks the sun's light, the occlusion (red) the ambient and the probes' bounce
  // light, so light' = ambient x occlusion + sun x shadow, here as a factor on the lit result:
  // REG2 = shadow x Ks + occlusion x Ka (Ks: the shape's sun share at full face, Ka = 1 - Ks, in eighths). The old
  // occlusion x lerp(1/2, 1, shadow) over all of it took aji_15 (an inside: almost no sun, green near 0 everywhere)
  // down a quarter (r60_light_AA: 64 against NOBAKE 83).
  static const bool split = [] {
    const char* e = std::getenv("TTYD_REMAKE_BAKESPLIT");
    return e == nullptr || e[0] != '0';
  }();
  if (split) {
    const int ks = std::clamp(sunEighths, 0, 8), ka = 8 - ks;
    // REG2 = shadow x Ks (no shadow read: Ks)
    GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD3, GX_TEXMAP3, GX_COLOR_NULL);
    GXSetTevKColorSel(GXTevStageID(st), kFrac[ks]);
    if (ks == 0) {
      GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO);
    } else if (shadow) {
      GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO);
    } else {
      GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_KONST);
    }
    GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
    common(st);
    GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP2);
    // REG2 += occlusion x Ka (no occlusion read: Ka)
    GXSetTevOrder(GXTevStageID(st + 1), GX_TEXCOORD3, GX_TEXMAP3, GX_COLOR_NULL);
    GXSetTevKColorSel(GXTevStageID(st + 1), kFrac[ka]);
    if (ka == 0) {
      GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C2);
    } else if (occ) {
      GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_C2);
    } else {
      GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_ZERO, GX_CC_KONST, GX_CC_ONE, GX_CC_C2);
    }
    GXSetTevColorOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
    common(st + 1);
    GXSetTevSwapMode(GXTevStageID(st + 1), GX_TEV_SWAP0, GX_TEV_SWAP1);
    // PREV x REG2
    GXSetTevOrder(GXTevStageID(st + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
    GXSetTevColorIn(GXTevStageID(st + 2), GX_CC_ZERO, GX_CC_CPREV, GX_CC_C2, GX_CC_ZERO);
    GXSetTevColorOp(GXTevStageID(st + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    common(st + 2);
    GXSetTevSwapMode(GXTevStageID(st + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
    return 3;
  }
  // REG2 = lerp(floor, 1, shadow) (REG2: emission writes its own before reading it)
  GXSetTevOrder(GXTevStageID(st), GX_TEXCOORD3, GX_TEXMAP3, GX_COLOR_NULL);
  GXSetTevKColorSel(GXTevStageID(st), kFrac[floorEighths]);
  if (shadow) {
    GXSetTevColorIn(GXTevStageID(st), GX_CC_KONST, GX_CC_ONE, GX_CC_TEXC, GX_CC_ZERO);
  } else {
    GXSetTevColorIn(GXTevStageID(st), GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ONE);
  }
  GXSetTevColorOp(GXTevStageID(st), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  common(st);
  GXSetTevSwapMode(GXTevStageID(st), GX_TEV_SWAP0, GX_TEV_SWAP2);
  // REG2 = occlusion x REG2
  GXSetTevOrder(GXTevStageID(st + 1), GX_TEXCOORD3, GX_TEXMAP3, GX_COLOR_NULL);
  if (occ) {
    GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_ZERO, GX_CC_TEXC, GX_CC_C2, GX_CC_ZERO);
  } else {
    GXSetTevColorIn(GXTevStageID(st + 1), GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C2);
  }
  GXSetTevColorOp(GXTevStageID(st + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
  common(st + 1);
  GXSetTevSwapMode(GXTevStageID(st + 1), GX_TEV_SWAP0, GX_TEV_SWAP1);
  // PREV x REG2
  GXSetTevOrder(GXTevStageID(st + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
  GXSetTevColorIn(GXTevStageID(st + 2), GX_CC_ZERO, GX_CC_CPREV, GX_CC_C2, GX_CC_ZERO);
  GXSetTevColorOp(GXTevStageID(st + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
  common(st + 2);
  GXSetTevSwapMode(GXTevStageID(st + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
  return 3;
}

} // namespace rmc
