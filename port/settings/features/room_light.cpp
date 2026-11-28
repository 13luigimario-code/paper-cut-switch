// Room lighting pass (port/include/port/room_light.h): a sun shadow map and a full-screen pass over the 3D scene
// that takes the sun away where the map says it is blocked and adds a sun highlight on glossy surfaces. Our own,
// from textbook methods (shadow mapping with percentage-closer filtering, Lambert's diffuse term, a normalised
// Blinn-Phong lobe with Schlick's Fresnel: "Real-Time Rendering", 4th ed., ch. 7 and 9; LearnOpenGL "Shadow
// Mapping"). The pass is a custom draw (aurora/gfx.hpp) as rt_lighting.cpp's: resolve_pass snapshots the colour,
// depth and normals, aurora_scene_view gives the projection the draws used. Draw-only: nothing the game reads
// changes. Every number below is ours, tuned by eye on the remake rooms.
#include <aurora/gfx.hpp>
#include <aurora/scene.h>
#include <webgpu/webgpu_cpp.h>

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "port/room_light.h"
#include "port/worker_pipelines.h"

namespace {

struct Uniforms {
  float invProj[16];  // rows: view (homogeneous) = invProj * (ndc, depth, 1)
  float toShadow[16]; // rows: shadow (x, y, depth, 1) = toShadow * view
  float viewport[4];  // left, top, width, height (target pixels)
  float target[4];    // width, height, depth range min, max
  float sunView[4];   // toward the sun (view space); w: shadow on (1/0)
  float amb[4];       // ambient (0..1); w: darkness
  float sun[4];       // sun diffuse (0..1); w: taps
  float shadowP[4];   // x: depth bias, y: normal offset (view units), z: softness (texels)
  float mapRect[4];   // the map's place in its snapshot: left, top, width, height (texels)
  float specP[4];     // rgb: highlight colour x strength; w: on (1/0)
  float misc[4];      // x: scene depth reversed (1/0); y: paper edge strength; z: its width (pixels)
  float rimC[4];      // the paper edge's colour; w: glow strength
  float glowP[4];     // x: glow radius (pixels); y: the headroom's gain (rset::headroom)
  float hemi[4];      // xyz: up (view space); w: the hemisphere ambient's strength
  float blobN[4];     // x: contact shadows; y: their darkness
  float blob[PORT_ROOM_BLOBS][4]; // each: the feet (view space), the oval's radius
};
static_assert(sizeof(Uniforms) % 16 == 0);

struct Payload {
  aurora::gfx::Range uniforms;
  WGPUTextureView color; // referenced (AddRef'd); released by the draw
  WGPUTextureView depth;
  WGPUTextureView normal; // may be null (no normal target yet: a flat light is used)
  WGPUTextureView shadow; // may be null (no map this frame)
};

constexpr const char* kShader = R"(
struct U {
  inv_proj: mat4x4f,
  to_shadow: mat4x4f,
  viewport: vec4f,
  tgt: vec4f,
  sun_view: vec4f,
  amb: vec4f,
  sun: vec4f,
  shadow_p: vec4f,
  map_rect: vec4f,
  spec_p: vec4f,
  misc: vec4f,
  rim_c: vec4f,
  glow_p: vec4f,
  hemi: vec4f,
  blob_n: vec4f,
  blob: array<vec4f, 16>,
};
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var color_tex: texture_2d<f32>;
@group(0) @binding(2) var depth_tex: texture_2d<f32>;
@group(0) @binding(3) var snap_n: texture_2d<f32>;
@group(0) @binding(4) var light_depth: texture_2d<f32>;

struct VsOut {
  @builtin(position) pos: vec4f,
};

// the colour, and the scene's depth written back (the sun's map was drawn into the scene's depth buffer)
struct FsOut {
  @location(0) color: vec4f,
  @builtin(frag_depth) depth: f32,
};

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> VsOut {
  let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
  var o: VsOut;
  o.pos = vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
  return o;
}

fn reversed() -> bool {
  return u.misc.x > 0.5;
}

fn far_depth(d: f32) -> bool {
  return select(d >= 0.99999, d <= 0.00001, reversed());
}

// (rows uploaded as vec4s: v * M is M (row-major) times v)
fn view_at(px: vec2f, d: f32) -> vec3f {
  let ndc = vec2f((px.x - u.viewport.x) / u.viewport.z * 2.0 - 1.0,
                  1.0 - (px.y - u.viewport.y) / u.viewport.w * 2.0);
  let z = (d - u.tgt.z) / max(u.tgt.w - u.tgt.z, 1e-6);
  let h = vec4f(ndc, z, 1.0) * u.inv_proj;
  return h.xyz / h.w;
}

// interleaved gradient noise (Jimenez 2014): a per-pixel turn of the filter's disc
fn ign(p: vec2f) -> f32 {
  return fract(52.9829189 * fract(dot(p, vec2f(0.06711056, 0.00583715))));
}

// a Poisson disc of 16 points in the unit circle (our own set, made by dart throwing)
const DISC = array<vec2f, 16>(
  vec2f(-0.613, 0.617), vec2f(0.170, -0.040), vec2f(-0.299, -0.792), vec2f(0.645, 0.493),
  vec2f(-0.651, -0.177), vec2f(0.421, -0.616), vec2f(-0.105, 0.388), vec2f(0.925, -0.039),
  vec2f(-0.931, 0.240), vec2f(0.196, 0.902), vec2f(-0.396, 0.098), vec2f(0.582, -0.188),
  vec2f(0.002, -0.410), vec2f(-0.211, 0.924), vec2f(0.844, -0.497), vec2f(-0.760, -0.588));

// how much of the sun reaches view-space point v (1 lit, 0 blocked)
fn sun_seen(v: vec3f, px: vec2f) -> f32 {
  let c = vec4f(v, 1.0) * u.to_shadow;
  let uv = vec2f(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
  if (uv.x <= 0.0 || uv.y <= 0.0 || uv.x >= 1.0 || uv.y >= 1.0) {
    return 1.0;
  }
  let rect = u.map_rect;
  let lo = vec2i(rect.xy);
  let hi = vec2i(rect.xy + rect.zw) - vec2i(1);
  let rev = reversed();
  let bias = u.shadow_p.x;
  let taps = i32(u.sun.w);
  let a = ign(px) * 6.2831853;
  let rot = mat2x2f(cos(a), sin(a), -sin(a), cos(a));
  var seen = 0.0;
  for (var i = 0; i < taps; i++) {
    let o = rot * DISC[i] * u.shadow_p.z;
    let q = clamp(vec2i(rect.xy + uv * rect.zw + o), lo, hi);
    let sd = textureLoad(light_depth, q, 0).r;
    // (the map's clear is the far plane: nothing drawn there blocks)
    let lit = select(c.z <= sd + bias, c.z >= sd - bias, rev);
    seen += select(0.0, 1.0, lit);
  }
  seen /= f32(taps);
  // fade out toward the map's edges (no hard line where it ends)
  let e = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
  return mix(1.0, seen, smoothstep(0.0, 0.06, e));
}

// the contact shadows' shade at view-space point v on ground facing up (0 none, 1 their middle): each an oval of
// its radius about the feet, across the ground (the blob shadow: a disc's footprint, eased out over its outer
// half), only near the feet's own height
fn contact_at(v: vec3f) -> f32 {
  var s = 0.0;
  let n = i32(u.blob_n.x);
  for (var i = 0; i < n; i++) {
    let b = u.blob[i];
    let d = v - b.xyz;
    let h = dot(d, u.hemi.xyz);
    let across = length(d - u.hemi.xyz * h);
    let f = (1.0 - smoothstep(0.45 * b.w, b.w, across)) * (1.0 - smoothstep(0.15 * b.w, 0.4 * b.w, abs(h)));
    s = max(s, f);
  }
  return s;
}

fn is_paper(a: f32) -> bool {
  return i32(round(a * 255.0)) == 40;
}

// the share of the paper mark's border at p: 8 neighbours at the edge's width, those not marked (the cut-out's
// outline from its own alpha shape, as its draw cut it)
fn paper_border(p: vec2i) -> f32 {
  let w = u.misc.z;
  let lim = vec2i(textureDimensions(color_tex)) - vec2i(1);
  var out = 0.0;
  for (var k = 0; k < 8; k++) {
    let a = f32(k) * 0.785398;
    let q = clamp(p + vec2i(round(vec2f(cos(a), sin(a)) * w)), vec2i(0), lim);
    out += select(1.0, 0.0, is_paper(textureLoad(color_tex, q, 0).a));
  }
  return out / 8.0;
}

fn is_glow(a: f32) -> bool {
  return i32(round(a * 255.0)) == 48;
}

// the glow at p: the marked (emissive) pixels' colour on two rings around it (and p itself), weighed by a Gaussian
// of their distance (sigma half the radius); the rings turned per pixel (ign) so no pattern shows
fn glow_at(p: vec2i, px: vec2f) -> vec3f {
  let r = u.glow_p.x;
  let lim = vec2i(textureDimensions(color_tex)) - vec2i(1);
  let a0 = ign(px + vec2f(17.0, 5.0)) * 6.2831853;
  var sum = vec3f(0.0);
  var wsum = 0.0;
  for (var k = 0; k < 12; k++) {
    let ring = select(0.4, 1.0, k >= 6);
    let a = a0 + f32(k % 6) * 1.0471976 + select(0.0, 0.5236, k >= 6);
    let q = clamp(p + vec2i(round(vec2f(cos(a), sin(a)) * r * ring)), vec2i(0), lim);
    let c = textureLoad(color_tex, q, 0);
    let w = exp(-2.0 * ring * ring);
    wsum += w;
    if (is_glow(c.a)) {
      // (only its bright part glows: over a threshold, as a bloom's bright pass; ours 0.55)
      sum += max(c.rgb - vec3f(0.55), vec3f(0.0)) * 2.2 * w;
    }
  }
  return sum / max(wsum, 1e-3);
}

fn gloss_level(a: f32) -> i32 {
  let b = i32(round(a * 255.0));
  if (b == 8) { return 1; }
  if (b == 16) { return 2; }
  if (b == 24) { return 3; }
  if (b == 32) { return 4; }
  return 0;
}

@fragment
fn fs_main(in: VsOut) -> FsOut {
  var o: FsOut;
  o.color = shade(in);
  o.depth = textureLoad(depth_tex, vec2i(in.pos.xy), 0).r;
  return o;
}

fn shade(in: VsOut) -> vec4f {
  let p = vec2i(in.pos.xy);
  let col = textureLoad(color_tex, p, 0);
  let level = gloss_level(col.a);
  let paper = is_paper(col.a);
  // (a mark put back to the 3D cameras' alpha, the clear's 0: their draws never write it, and some blend by it)
  let alpha = select(col.a, 0.0, level > 0 || paper || is_glow(col.a));
  var glow = vec3f(0.0);
  if (u.rim_c.w > 0.0) {
    glow = glow_at(p, in.pos.xy) * u.rim_c.w;
  }
  if (u.misc.w > 5.5) {
    // $TTYD_RMLIGHT_DEBUG=6: the marks (paper red, gloss green by level, glow blue), the scene dimmed elsewhere
    if (paper || level > 0 || is_glow(col.a)) {
      return vec4f(select(0.0, 1.0, paper), f32(level) / 4.0, select(0.0, 1.0, is_glow(col.a)), 1.0);
    }
    return vec4f(col.rgb * 0.25, 1.0);
  }
  let d = textureLoad(depth_tex, p, 0).r;
  var base = col.rgb;
  if (paper && u.misc.y > 0.0) {
    // the paper edge: pale where the mark ends, eased (smoothstep) so a single stray texel shows little
    let b = smoothstep(0.1, 0.6, paper_border(p));
    base = mix(base, u.rim_c.rgb, b * u.misc.y);
  }
  if (far_depth(d)) {
    return vec4f(base + glow, alpha);
  }
  let v = view_at(in.pos.xy, d);
  let n4 = textureLoad(snap_n, p, 0);
  let has_n = n4.a > 0.5;
  var n = normalize(n4.xyz * 2.0 - 1.0);
  let l = u.sun_view.xyz;
  let ndl_raw = select(0.6, dot(n, l), has_n);
  let ndl = max(ndl_raw, 0.0);
  var seen = 1.0;
  if (u.sun_view.w > 0.5 && ndl_raw > 0.0) {
    // normal offset (Holbein 2011): out along the normal by more where the light grazes
    let off = select(vec3f(0.0), n * u.shadow_p.y * (1.0 + 2.0 * (1.0 - ndl)), has_n);
    seen = sun_seen(v + off, in.pos.xy);
  }
  if (u.misc.w > 1.5) {
    // $TTYD_RMLIGHT_DEBUG=2: the point's place in the map (x red, y green) and its depth there (blue); 3: the
    // map's depth there (red) and the point's (green)
    let c = vec4f(v, 1.0) * u.to_shadow;
    let uv = vec2f(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
    if (u.misc.w > 2.5) {
      let q = vec2i(u.map_rect.xy + clamp(uv, vec2f(0.0), vec2f(1.0)) * (u.map_rect.zw - vec2f(1.0)));
      return vec4f(textureLoad(light_depth, q, 0).r, c.z, select(1.0, 0.0, u.sun_view.w > 0.5), 1.0);
    }
    return vec4f(uv, c.z, 1.0);
  }
  if (u.misc.w > 0.5) {
    // $TTYD_RMLIGHT_DEBUG=1: the sun seen (red), N.L (green), normals there (blue)
    return vec4f(seen, ndl, select(0.0, 1.0, has_n), 1.0);
  }
  // the light given back (ambient + the sun x N.L, its colour's share as the set's): the shadow takes the sun's part
  // away by its darkness
  // The ambient as a hemisphere (sky over ground: up-facing surfaces take more of it, sides and undersides less;
  // the textbook hemisphere light)
  let up = select(0.4, dot(n, u.hemi.xyz), has_n);
  let amb = u.amb.rgb * (1.0 + u.hemi.w * (up - 0.4));
  var kept = amb + u.sun.rgb * ndl * (1.0 - u.amb.w * (1.0 - seen));
  if (u.blob_n.x > 0.5 && !paper && has_n && up > 0.6) {
    // the characters' contact shadows, on ground facing up: they take the light there, ambient and sun alike
    kept *= 1.0 - u.blob_n.y * contact_at(v) * smoothstep(0.6, 0.85, up);
  }
  // the light's headroom: the lit draws went to GX at 1/gain of their light (the remake look's rset::headroom), so
  // their pixels take it back here; the paper characters keep their own (drawn x2 already)
  if (!paper) {
    kept *= max(u.glow_p.y, 1.0);
  }
  var rgb = base * kept;
  if (!paper && u.glow_p.y > 1.0) {
    // (with the headroom, past 0.75 a soft shoulder to 1 (slope 1 at the knee), as the remake's tone curve rolls its
    // highlights off: a pale floor under a bright set's light no longer clips flat white)
    let k = 0.75;
    let over = max(rgb - vec3f(k), vec3f(0.0));
    rgb = min(rgb, vec3f(k)) + (1.0 - k) * (vec3f(1.0) - exp(-over / (1.0 - k)));
  }
  if (u.spec_p.w > 0.5 && level > 0 && has_n && ndl_raw > 0.0) {
    // normalised Blinn-Phong with Schlick's Fresnel (F0 0.04, a dielectric)
    let e = normalize(-v);
    let h = normalize(l + e);
    let shin = array<f32, 4>(12.0, 32.0, 90.0, 260.0)[level - 1];
    let lobe = (shin + 8.0) / 25.1327412 * pow(max(dot(n, h), 0.0), shin);
    let f = 0.04 + 0.96 * pow(1.0 - max(dot(h, e), 0.0), 5.0);
    rgb += u.spec_p.rgb * lobe * f * ndl * seen;
  }
  return vec4f(rgb + glow, alpha);
}
)";

aurora::gfx::DrawTypeId sDrawType = aurora::gfx::InvalidDrawType;
bool sUnsupported = false;
std::mutex sPipelineMutex;
wgpu::BindGroupLayout sLayout;
wgpu::ShaderModule sModule;
wgpu::Texture sBlackTex, sWhiteTex; // stand-ins: no normals (alpha 0), no shadow map (depth "far" either way)
wgpu::TextureView sNoNormal, sNoShadow;
bool sReversed = false;

// the scene as drawn (colour, depth, normals), snapshot before the sun's map is drawn over its depth
aurora::gfx::ResolvedTargets sScene;
uint32_t sSceneFrame = ~0u;
// the sun's map drawn this frame into the scene's depth buffer (its depth snapshot), kept until the pass takes it
wgpu::TextureView sShadow;
uint32_t sShadowFrame = ~0u;
bool sShadowOpen = false;

bool invert4(const float* m, float* out) {
  // (cofactor expansion; m and out row-major)
  float inv[16];
  inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
           m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
  inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
           m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
  inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
           m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
  inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
            m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
  inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
           m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
  inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
           m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
  inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
           m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
  inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
            m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
  inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
           m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
  inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
           m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
  inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
            m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
  inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
            m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
  inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
           m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
  inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
           m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
  inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
            m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
  inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
            m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
  const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
  if (std::fabs(det) < 1e-20f) {
    return false;
  }
  for (int i = 0; i < 16; ++i) {
    out[i] = inv[i] / det;
  }
  return true;
}

wgpu::TextureView standIn(const wgpu::Device& dev, wgpu::Texture& tex, wgpu::TextureFormat fmt, const void* texel,
                          uint32_t bytes) {
  const wgpu::TextureDescriptor td{
      .label = "Room light stand-in",
      .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
      .size = {1, 1, 1},
      .format = fmt,
  };
  tex = dev.CreateTexture(&td);
  const wgpu::TexelCopyTextureInfo dst{.texture = tex};
  const wgpu::TexelCopyBufferLayout layout{.bytesPerRow = bytes, .rowsPerImage = 1};
  const wgpu::Extent3D size{1, 1, 1};
  dev.GetQueue().WriteTexture(&dst, texel, bytes, &layout, &size);
  return tex.CreateView();
}

// (main thread, port/worker_pipelines.h) the pipeline for the pass it draws in
wgpu::RenderPipeline pipelineBuild(const wgpu::Device& dev, const aurora::gfx::RenderTargetLayout& lay, int) {
  std::lock_guard lock{sPipelineMutex};
  if (!sLayout) {
    wgpu::BindGroupLayoutEntry entries[5] = {};
    entries[0] = {.binding = 0,
                  .visibility = wgpu::ShaderStage::Fragment,
                  .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(Uniforms)}};
    for (uint32_t b = 1; b < 5; b++) {
      entries[b] = {.binding = b,
                    .visibility = wgpu::ShaderStage::Fragment,
                    .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                                .viewDimension = wgpu::TextureViewDimension::e2D}};
    }
    const wgpu::BindGroupLayoutDescriptor layoutDesc{
        .label = "Room light bind group layout", .entryCount = 5, .entries = entries};
    sLayout = dev.CreateBindGroupLayout(&layoutDesc);
    wgpu::ShaderSourceWGSL source{};
    source.code = kShader;
    const wgpu::ShaderModuleDescriptor moduleDesc{.nextInChain = &source, .label = "Room light"};
    sModule = dev.CreateShaderModule(&moduleDesc);
    const uint32_t noNormal = 0; // (RGBA8: alpha 0, no normal there)
    sNoNormal = standIn(dev, sBlackTex, wgpu::TextureFormat::RGBA8Unorm, &noNormal, 4);
    const float farDepth = 0.5f; // (unused: the pass is told there is no map)
    sNoShadow = standIn(dev, sWhiteTex, wgpu::TextureFormat::R32Float, &farDepth, 4);
  }
  wgpu::ColorTargetState targets[aurora::gfx::MaxColorAttachments]{};
  const uint32_t count = std::max<uint32_t>(lay.colorAttachmentCount, 1);
  for (uint32_t i = 0; i < count && i < aurora::gfx::MaxColorAttachments; ++i) {
    targets[i].format = lay.colorAttachments[i].format;
    // the colour and its alpha (a mark put back); other attachments as they are
    targets[i].writeMask =
        i == aurora::gfx::SceneColorAttachmentIndex ? wgpu::ColorWriteMask::All : wgpu::ColorWriteMask::None;
  }
  const wgpu::FragmentState fragment{.module = sModule, .entryPoint = "fs_main", .targetCount = count,
                                     .targets = targets};
  const wgpu::PipelineLayoutDescriptor pipelineLayoutDesc{.bindGroupLayoutCount = 1, .bindGroupLayouts = &sLayout};
  const auto pipelineLayout = dev.CreatePipelineLayout(&pipelineLayoutDesc);
  wgpu::DepthStencilState depth{
      .format = lay.depthStencilFormat,
      .depthWriteEnabled = wgpu::OptionalBool::True, // (the scene's depth put back over the sun's map)
      .depthCompare = wgpu::CompareFunction::Always,
  };
  const wgpu::RenderPipelineDescriptor desc{
      .label = "Room light",
      .layout = pipelineLayout,
      .vertex = {.module = sModule, .entryPoint = "vs_main"},
      .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList},
      .depthStencil = lay.depthStencilFormat != wgpu::TextureFormat::Undefined ? &depth : nullptr,
      .multisample = {.count = std::max<uint32_t>(lay.sampleCount, 1), .mask = UINT32_MAX},
      .fragment = &fragment,
  };
  return dev.CreateRenderPipeline(&desc);
}
wpipe::Cache sPipelineCache{"room_light", pipelineBuild};

// (render worker) the pass: the snapshots and uniforms bound, a full-screen triangle
void draw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* data, size_t size,
          void*) {
  if (size != sizeof(Payload)) {
    return;
  }
  Payload payload;
  std::memcpy(&payload, data, sizeof(payload));
  const auto color = wgpu::TextureView::Acquire(payload.color);
  const auto depth = wgpu::TextureView::Acquire(payload.depth);
  const auto normal = payload.normal != nullptr ? wgpu::TextureView::Acquire(payload.normal) : wgpu::TextureView{};
  const auto shadow = payload.shadow != nullptr ? wgpu::TextureView::Acquire(payload.shadow) : wgpu::TextureView{};
  const auto pipeline = sPipelineCache.get(ctx);
  if (!pipeline || !color || !depth) {
    return;
  }
  wgpu::TextureView nv, sv;
  {
    std::lock_guard lock{sPipelineMutex};
    nv = normal ? normal : sNoNormal;
    sv = shadow ? shadow : sNoShadow;
  }
  const wgpu::BindGroupEntry entries[] = {
      {.binding = 0, .buffer = ctx.uniformBuffer, .offset = payload.uniforms.offset, .size = sizeof(Uniforms)},
      {.binding = 1, .textureView = color},
      {.binding = 2, .textureView = depth},
      {.binding = 3, .textureView = nv},
      {.binding = 4, .textureView = sv},
  };
  const wgpu::BindGroupDescriptor bindDesc{.layout = sLayout, .entryCount = 5, .entries = entries};
  const auto bindGroup = ctx.device.CreateBindGroup(&bindDesc);
  pass.SetPipeline(pipeline);
  pass.SetBindGroup(0, bindGroup, 0, nullptr);
  pass.Draw(3);
}

void unsupported(const char* why) {
  if (!sUnsupported) {
    SDL_Log("room_light: not supported here (%s): off for this run", why);
  }
  sUnsupported = true;
}

bool ensureDrawType() {
  if (sPipelineCache.refused()) {
    unsupported("the device refused its shader");
  }
  if (sUnsupported) {
    return false;
  }
  if (sDrawType == aurora::gfx::InvalidDrawType) {
    sDrawType = aurora::gfx::register_draw_type({.label = "Room light", .draw = draw});
    if (sDrawType == aurora::gfx::InvalidDrawType) {
      unsupported("no custom draws");
      return false;
    }
    sReversed = aurora::gfx::uses_reversed_z();
  }
  return true;
}

} // namespace

extern "C" int portRoomLightAvailable(void) {
  return ensureDrawType() ? 1 : 0;
}

extern "C" int portRoomLightReversedZ(void) {
  ensureDrawType();
  return sReversed ? 1 : 0;
}

extern "C" unsigned char portRoomLightGlossAlpha(int level) {
  static const unsigned char kAlpha[PORT_ROOM_GLOSS_LEVELS] = {8, 16, 24, 32};
  return level >= 1 && level <= PORT_ROOM_GLOSS_LEVELS ? kAlpha[level - 1] : 0;
}

extern "C" unsigned char portRoomLightPaperAlpha(void) {
  return 40;
}

extern "C" unsigned char portRoomLightGlowAlpha(void) {
  return 48;
}

extern "C" int portRoomLightSceneBegin(void) {
  if (!ensureDrawType() || aurora::gfx::is_offscreen()) {
    return 0;
  }
  sScene = {};
  if (!aurora::gfx::resolve_pass({.color = true, .depth = true, .normal = true}, sScene)) {
    return 0;
  }
  if (!sScene.depth || !sScene.color) {
    unsupported("no depth snapshots on this device");
    sScene = {};
    return 0;
  }
  sSceneFrame = aurora::gfx::current_frame();
  return 1;
}

extern "C" int portRoomLightShadowBegin(void) {
  // (the map is drawn into the scene's own depth buffer, its colour writes off: an offscreen pass's GX draws never
  // reached its snapshot here. The pass puts the scene's depth back)
  if (sShadowOpen || sSceneFrame != aurora::gfx::current_frame()) {
    return 0;
  }
  sShadowOpen = true;
  return 1;
}

extern "C" int portRoomLightShadowEnd(void) {
  if (!sShadowOpen) {
    return 0;
  }
  sShadowOpen = false;
  aurora::gfx::ResolvedTargets t;
  if (!aurora::gfx::resolve_pass({.color = false, .depth = true, .normal = false}, t) || !t.depth) {
    sShadow = nullptr;
    return 0;
  }
  sShadow = t.depth;
  sShadowFrame = aurora::gfx::current_frame();
  return 1;
}

extern "C" int portRoomLightCompose(const PortRoomLight* in) {
  if (in == nullptr || !ensureDrawType()) {
    return 0;
  }
  AuroraSceneView view;
  if (!aurora_scene_view(&view) || view.viewport[2] < 1.f || view.viewport[3] < 1.f) {
    return 0;
  }
  Uniforms u{};
  if (!invert4(view.proj, u.invProj)) {
    return 0;
  }
  if (sSceneFrame != aurora::gfx::current_frame() || !sScene.color || !sScene.depth) {
    return 0;
  }
  const aurora::gfx::ResolvedTargets& targets = sScene;
  const bool shadow = in->shadow && sShadow && sShadowFrame == aurora::gfx::current_frame();
  std::memcpy(u.toShadow, in->toShadow, sizeof(u.toShadow));
  std::memcpy(u.viewport, view.viewport, sizeof(u.viewport));
  u.target[0] = float(targets.width);
  u.target[1] = float(targets.height);
  u.target[2] = view.depthRange[0];
  u.target[3] = view.depthRange[1];
  u.sunView[0] = in->sunView[0];
  u.sunView[1] = in->sunView[1];
  u.sunView[2] = in->sunView[2];
  u.sunView[3] = shadow ? 1.f : 0.f;
  for (int k = 0; k < 3; k++) {
    u.amb[k] = in->amb[k];
    u.sun[k] = in->sun[k];
    u.specP[k] = in->specColour[k] * in->spec;
  }
  u.amb[3] = std::clamp(in->darkness, 0.f, 1.f);
  u.sun[3] = float(std::clamp(in->taps, 1, 16));
  u.shadowP[0] = in->depthBias;
  u.shadowP[1] = in->texel;
  u.shadowP[2] = in->softness;
  // the map: the view's own rectangle (its top-left part at a smaller scale), in the snapshot's texels
  const float ms = std::clamp(in->mapScale, 0.125f, 1.f);
  u.mapRect[0] = std::floor(view.viewport[0]);
  u.mapRect[1] = std::floor(view.viewport[1]);
  u.mapRect[2] = std::max(1.f, std::floor(view.viewport[2] * ms));
  u.mapRect[3] = std::max(1.f, std::floor(view.viewport[3] * ms));
  u.specP[3] = in->spec > 0.f ? 1.f : 0.f;
  u.misc[0] = view.reversedZ ? 1.f : 0.f;
  u.misc[1] = std::clamp(in->rim, 0.f, 1.f);
  u.misc[2] = std::clamp(in->rimWidth, 1.f, 6.f);
  static const int debug = [] {
    const char* e = std::getenv("TTYD_RMLIGHT_DEBUG");
    return e != nullptr ? std::atoi(e) : 0;
  }();
  u.misc[3] = float(debug);
  for (int k = 0; k < 3; k++) {
    u.rimC[k] = in->rimColour[k];
  }
  u.rimC[3] = std::clamp(in->glow, 0.f, 2.f);
  u.glowP[0] = std::clamp(in->glowRadius, 1.f, 32.f);
  u.glowP[1] = std::clamp(in->gain, 1.f, 4.f);
  u.hemi[0] = in->upView[0];
  u.hemi[1] = in->upView[1];
  u.hemi[2] = in->upView[2];
  u.hemi[3] = std::clamp(in->hemi, 0.f, 1.f);
  const int nb = std::clamp(in->blobs, 0, PORT_ROOM_BLOBS);
  u.blobN[0] = float(nb);
  u.blobN[1] = std::clamp(in->blobDark, 0.f, 1.f);
  std::memcpy(u.blob, in->blob, sizeof(float) * 4 * size_t(nb));
  Payload payload{};
  payload.uniforms = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof(u));
  if (payload.uniforms.size == 0) {
    aurora::gfx::take_push_full();
    return 0;
  }
  sSceneFrame = ~0u; // (taken)
  payload.color = targets.color.Get();
  payload.depth = targets.depth.Get();
  payload.normal = targets.normal ? targets.normal.Get() : nullptr;
  payload.shadow = shadow ? sShadow.Get() : nullptr;
  wgpuTextureViewAddRef(payload.color);
  wgpuTextureViewAddRef(payload.depth);
  if (payload.normal != nullptr) {
    wgpuTextureViewAddRef(payload.normal);
  }
  if (payload.shadow != nullptr) {
    wgpuTextureViewAddRef(payload.shadow);
  }
  if (!aurora::gfx::push_custom_draw(sDrawType, &payload, sizeof(payload))) {
    wgpuTextureViewRelease(payload.color);
    wgpuTextureViewRelease(payload.depth);
    if (payload.normal != nullptr) {
      wgpuTextureViewRelease(payload.normal);
    }
    if (payload.shadow != nullptr) {
      wgpuTextureViewRelease(payload.shadow);
    }
    return 0;
  }
  return 1;
}
