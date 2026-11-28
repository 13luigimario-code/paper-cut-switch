// Remake theatre extras and audience: the C++ half (port/settings/hd/remake_3d_theatre.inc, read by remake_3d_stage.inc in
// remake_3d.cpp) and the game's C callers (eff_fall.c, battle_audience.c, battle_seq_end.c); no game types cross.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* how portRemake3dTheatreDraw draws a model */
enum {
    REMAKE_THEATRE_PAPER = 1,  /* a character: unlit paper, soft edges blended (the audience) */
    REMAKE_THEATRE_LIT = 2,    /* an object: the stage's light on it (props, plates) */
    REMAKE_THEATRE_MIRROR = 4, /* mirrored left to right (a GameCube sprite drawn flipped) */
    REMAKE_THEATRE_HOLD = 8,   /* a clip that doesn't loop holds its last frame (else it wraps) */
};

/* the theatre extras are on: Remake models chosen and not held off by the live toggle, and a remake folder */
int portRemake3dTheatreOn(void);
/* the remake model under the folder ("mobj/battle/Mobj_StgDeviceBucketA_btl", "character/pera/<code>",
 * without ".bfres.zst") at matrix (its place in the world, GameCube units) times scale, posed by its animation
 * anim at frame (game frames since the pose began; nullptr or a name it hasn't: its C1, else its front wait, else
 * its first), in view (the camera's), tinted (rgba, nullptr white). 1 drawn (skip the GameCube's draw), 0 not
 * (theatre extras off, no such model: the GameCube's draws). view nullptr: only says whether it would draw. */
int portRemake3dTheatreDraw(const char* model, const char* anim, float frame, float (*matrix)[4], float (*view)[4],
                            float scale, const unsigned char* tint, int flags);
/* the model's height at rest, remake units (0: no such model) */
float portRemake3dTheatreHeight(const char* model);
/* the model has an animation by that name */
int portRemake3dTheatreHasAnim(const char* model, const char* anim);

/* the battle stage's theatre pieces (remake_3d_stage.inc): the piece standing for GameCube stage object gc
 * ("nozzle_l") plays the remake clip `clip` at `frame` (game frames into it; the caller sets it each frame); clip
 * NULL: back to its rest (C1) */
void portRemake3dStagePieceClip(const char* gc, const char* clip, float frame);
/* once a game frame in a battle (BattleStageMain): the clips the stage started itself (seat pop-ups) age */
void portRemake3dStageStep(void);
/* an audience member came in at x, z (its GameCube place): the remake seat nearest it pops up (its pop-up clip) */
void portRemake3dStageSeatPop(float x, float z);

#ifdef __cplusplus
}
#endif
