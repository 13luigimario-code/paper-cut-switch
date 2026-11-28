/* Room lighting pass (port/settings/features/room_light.cpp): our own screen-space light over a 3D room, used by the
 * remake rooms (remake_3d_api/room_light.inc feeds it the room's sun, colours and shadow casters). Written from
 * general, public methods only:
 *  - a sun shadow map (one orthographic depth map from the light, Williams 1978), compared with percentage-closer
 *    filtering over a rotated Poisson disc (Reeves et al. 1987; "Real-Time Rendering", 4th ed., ch. 7), with a
 *    normal-offset and a constant bias against acne;
 *  - the light given back over the drawn colour, Lambert's: colour x (A + S N.L v) per channel, A and S chosen so a
 *    surface's average stays as drawn, v the sun's visibility (1 - darkness x the share the map blocks);
 *  - a sun highlight (Blinn-Phong, normalised: (n + 8) / (8 pi) (N.H)^n, "Real-Time Rendering" ch. 9) on surfaces
 *    whose draws mark a gloss level, with Schlick's Fresnel;
 *  - a thin pale edge around paper cut-outs, found as the border of the pixels their draws marked (an edge-detect
 *    over a mask, as any outline post effect: "Real-Time Rendering" ch. 15);
 *  - a glow around emissive surfaces: a Gaussian-weighted gather of the marked pixels' colour around each pixel (a
 *    one-pass bloom over an emissive mask; "Real-Time Rendering" ch. 12, LearnOpenGL "Bloom").
 * Aurora only: the pass is a custom draw (aurora/gfx.hpp) over snapshots of the scene's colour, depth and normals.
 * Every constant here is ours, tuned by eye. */
#ifndef PORT_ROOM_LIGHT_H
#define PORT_ROOM_LIGHT_H

#ifdef __cplusplus
extern "C" {
#endif

/* the contact shadows (ovals under the paper characters' feet) one frame can hold */
#define PORT_ROOM_BLOBS 16

typedef struct PortRoomLight {
    /* view space (the camera's, as the draws use it) to the shadow map: rows of a row-major 4x4 giving x, y in
     * -1..1 (y up) and the depth the map's draws wrote (z, already in the depth buffer's own convention) */
    float toShadow[16];
    int shadow;        /* a shadow map was drawn this frame (portRoomLightShadowEnd returned 1) */
    int taps;          /* the filter's taps a pixel (4, 8, 12 or 16) */
    float texel;       /* one shadow texel in view-space units (the normal offset's step) */
    float depthBias;   /* in the map's depth units */
    float softness;    /* the filter's radius in texels */
    float darkness;    /* 0..1: how much of the sun a shadow takes */
    float sunView[3];  /* toward the sun, in view space (unit) */
    float amb[3];      /* A: the light kept whatever the sun (a channel) */
    float sun[3];      /* S: the sun's part, times N.L and its visibility (a channel) */
    float spec;        /* the highlight's strength (0: none) */
    float specColour[3];
    float rim;         /* the paper edge's strength (0: none) */
    float rimWidth;    /* its width in target pixels */
    float rimColour[3];
    float mapScale;    /* the map's share of the 3D view's rectangle, from its top-left (1 all of it) */
    float glow;        /* the glow around emissive parts' strength (0: none) */
    float glowRadius;  /* its reach in target pixels */
    float upView[3];    /* the world's up in view space (unit) */
    float hemi;         /* the hemisphere ambient's strength (0: flat ambient) */
    int blobs;          /* contact shadows this frame (0..PORT_ROOM_BLOBS) */
    float blob[PORT_ROOM_BLOBS][4]; /* each: the feet in view space, the oval's radius */
    float blobDark;     /* how much of the light one takes at its middle (ambient and sun alike) */
    float gain;         /* the light's headroom given back to the lit (not paper) pixels: x this (<= 1: none) */
} PortRoomLight;

/* the scene drawn so far kept (colour, depth, normals) for this frame's pass: call first; 0 when it can't */
int portRoomLightSceneBegin(void);
/* the shadow map: drawn into the scene's own depth buffer after this (the casters with GX, colour writes off, an
 * orthographic projection, the depth cleared to far first, in the 3D view's rectangle or its top-left part); the
 * pass puts the scene's depth back. 0 when it can't */
int portRoomLightShadowBegin(void);
/* closes it, keeping its depth for this frame's pass; 1 when a map was kept */
int portRoomLightShadowEnd(void);
/* the pass over the scene kept by portRoomLightSceneBegin (the 3D camera's projection and viewport current); 0
 * when not drawn */
int portRoomLightCompose(const PortRoomLight* in);
/* the scene's depth convention, as the pass reads it: 1 reversed (near 1) */
int portRoomLightReversedZ(void);
/* the pass can draw on this device (custom draws, depth snapshots, its pipeline not refused) */
int portRoomLightAvailable(void);

/* the gloss levels a draw can mark (GXSetDstAlpha with these small values, near the 3D cameras' cleared alpha of 0
 * that some of their blends read; 0 none). The pass reads the scene's alpha and writes 0 back where it found a mark */
#define PORT_ROOM_GLOSS_LEVELS 4
unsigned char portRoomLightGlossAlpha(int level); /* level 1..4 */
/* the mark of a paper part that has no paper edge of its own: the pass draws a thin pale edge around its shape */
unsigned char portRoomLightPaperAlpha(void);
/* the mark of a glowing (emissive) surface: the pass gathers a soft glow around it */
unsigned char portRoomLightGlowAlpha(void);

#ifdef __cplusplus
}
#endif

#endif
