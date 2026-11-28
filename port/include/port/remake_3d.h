#ifndef PORT_REMAKE_3D_H
#define PORT_REMAKE_3D_H

/* Remake models and Remake maps (both Experimental): the Switch remake's 3D
 * models read at run time from the folder the player extracted from their own copy (no keys, no packed files,
 * nothing written or shared), drawn in place of the GameCube ones. The reader: port/settings/hd/remake_3d.cpp
 * (BFRES models, skeletons, skeletal, texture-pattern and visibility animations; the textures through remake_tex).
 *
 * Remake models: a character pose whose model file has a remake counterpart (Mario: a_mario, b_mario, e_mario,
 * a_mario_r) is drawn as the remake's model, the GameCube animation playing turned into the remake's by a table
 * of names (remake_3d_anims.inc; a name it lacks: the kind's stand). The GameCube pose still runs underneath, so
 * scripts, hit boxes and timing are the game's.
 * Remake maps: in a room the table knows (remake_3d_rooms.inc), the GameCube room's visible parts are skipped and
 * the remake room's mesh is drawn instead, placed by the table's transform; its collision, scripts and the parts
 * the scripts move or hide stay the GameCube's (drawn as they are).
 *
 * Tests: $TTYD_REMAKE_ROOT names the extracted folder (else the remake music's folder or a parent of it with
 * character/pera inside); $TTYD_REMAKE_MODELS=1 / $TTYD_REMAKE_MAPS=1 force each on without the setting. */

#ifdef __cplusplus
extern "C" {
#endif

int portRemakeModelsOn(void);
int portRemakeMapsOn(void);
/* the live remake toggle (port/include/port/remake_toggle.h): ...On above is the player's choice not held off by
 * it (what draws); MapsChosen the choice alone (what loads: the remake room and stage stay loaded while held);
 * LookParts the parts chosen with a remake folder linked (bit 1 models, 2 maps), 0 without one */
int portRemakeMapsChosen(void);
int portRemakeLookParts(void);

/* animdrv.c's animPoseDrawMtx: pose poseId drawn as the remake's model here (1: skip the GameCube draw) */
int portRemakeModelDraw(int poseId, float (*matrix)[4], int xluMode, float rotY, float scale);
/* animdrv.c's animPaperPoseDispSub: pose poseId drawn offscreen as the remake's model into its paper form's texture
 * (the plane, boat, tube... wear the remake's Mario); 1: skip the GameCube draw. The capture's box, size and timing
 * stay the game's */
int portRemakePaperCapture(int poseId, float (*matrix)[4], float scale);

/* icondrv.c's iconDisp: a world icon iconId at pos, scaled, its quad frameH tall before the scale (iconGX's: 0.6 of
 * the frame, the coin 0.8 and the Star Piece 0.9 of that), tex its frame's texture now (a PortTexInfo,
 * port/cosmetics.h) and texObj the GXTexObj its draw would load. An item's picture (any item's icon_id) draws as the
 * remake's model for that item, the size of the picture's drawn part, turned yawDeg (remake_items_pc.c; 1: skip the
 * GameCube picture); anything else, or no remake model, 0 */
struct PortTexInfo;
int portRemakeItemDraw(unsigned iconId, const float* pos, float scale, float frameH, const struct PortTexInfo* tex,
                       const void* texObj, float yawDeg, unsigned char alpha, float (*view)[4]);

/* mapdrv.c's mapDisp: the room's GameCube object `name` is not drawn (the remake mesh stands for it) */
int portRemakeMapSkip(const char* name);
/* mapdrv.c's _mapDispMapObj: the GameCube part `name` is drawn with the remake look on (`kept`: the joint that kept
   it); logged once a room with its reason ("gcdraw", remake_gates.py's GameCube inventory) */
void portRemakeMapGcDrawn(const char* name, const char* kept);
/* mapdrv.c's _mapDispMapObj: a kept GameCube part drawn blended at `alpha` (0..255, its lowest vertex alpha x its
   colour's) over the remake room. 1: its draw writes the frame's alpha as "no mark" (GXSetDstAlpha 255; the caller
   ends it with portRemakeMapSeeUnmarkEnd), so the deferred light doesn't light its already lit colour again */
int portRemakeMapSeeUnmark(const char* name, int alpha);
void portRemakeMapSeeUnmarkEnd(int cam);
/* mapdrv.c's _mapDispMapObj: the object drawn as the remake's own object model instead (1: skip the GameCube's) */
int portRemakeMapSwap(const char* name, float (*world)[4], const float* bbMin, const float* bbMax);
/* mapdrv.c's _mapDispMapObj: a see-through object the remake room stands for, drawn this frame at alpha (0..255);
   path = its groups from the top, "/"-joined (the judged walls are named by their group); scripted = a script's
   colour alpha (mapObjSetColor, under 255) makes it see-through, where its own vertices would not */
void portRemakeMapFade(const char* name, const char* path, float (*world)[4], const float* bbMin, const float* bbMax,
                       int alpha, int scripted);
/* bgdrv.c's bgDisp: the GameCube's backdrop isn't drawn (1: the remake room has a sky of its own) */
int portRemakeBgSkip(void);
/* Flip to 3D (pixl_flip3d_pc.c), the remake room: the first of its opaque walls on the segment from -> to (1, its
   fraction t along it), and a box of the room faded to alpha (0..255) this frame, as a see-through region */
int portRemakeSegmentHit(const float* from, const float* to, float* t, const char** mat);
void portRemakeFlipRegion(const float* lo, const float* hi, int alpha);
/* the animation audit's mask ($TTYD_ANIM_MASK=1, tests only): no room, battle stage or backdrop is drawn (GameCube
   or remake), so a still holds the characters alone on the clear colour (tools/port/remake_anim_gates.py) */
int portAnimMaskOn(void);
/* mapdrv.c's mapDisp, once a frame after the room's objects: the remake room queued for drawing */
void portRemakeMapDisp(void);
/* the room changed (mapLoad): the remake room for `map` (NULL or none: off) */
void portRemakeMapLoad(const char* map);
/* the field map freed (mapUnLoad): the remake room not drawn until the next mapLoad (the title has no map) */
void portRemakeMapUnLoad(void);
/* a point of the GameCube room `gcMap` in its remake room's units (the inverse of the room's fit), drawn or not;
   *remakeName (may be NULL) gets the remake file ("las_02" for las_06). 0: the room has no remake row */
int portRemakeRoomFromGc(const char* gcMap, const float gc[3], float remake[3], const char** remakeName);
/* the hybrid collision's bone -> region map: the current remake room model's shape `index`, its box in the room
   model's units (the .csb's, before the row's fit) and its bone's name; 0 not drawn (hidden by the row, the room's
   load-time hides, the model's rest, or a cast-only/never-drawn material), 1 drawn, 2 shown and hidden
   as the game plays (story gates, GameCube part links, camera-side walls); -1 past the last shape or no room.
   Aurora only (headless: -1) */
int portRemake3dRoomShapeBox(int index, float lo[3], float hi[3], const char** bone);

/* frame-time statistics for the write-up: microseconds spent drawing the remake model / room last frame */
void portRemake3dStats(double* modelUs, double* mapUs);

#ifdef __cplusplus
}
#endif

#endif
