/* High refresh rates: frames drawn between the game's 60 Hz frames
 * (docs/FRAME_INTERPOLATION.md, steps 1 and 2). $TTYD_FRAMERATE: 120, 144,
 * 240 or "display" (the monitor's rate); unset or 60: off.
 *
 * The game draws (marioStDisp -> camDraw) and then runs its logic, so at the
 * retrace (vi_aurora.c) the port holds the state it just showed (n, kept in
 * a snapshot) and the next one (n+1, live). An in-between frame draws the
 * live scene with, blended between the two:
 * - the render clocks: animation poses are computed from them, not stepped
 *   (animPoseMain), so models are posed at the in-between moment;
 * - every camera's view and projection matrices (and eye/target, which the
 *   billboarded NPCs face);
 * - the positions of Mario, the partners and the NPCs;
 * then puts everything back. Anything that jumped (a camera cut, a teleport,
 * a map change) is drawn as it is now. It repeats camDraw without its
 * letterbox step (which advances the cutscene bars) and without dispReInit
 * (the next real frame draws the same list); the bars, which that step
 * queues, it queues itself, between the two frames' (camdrv.c:
 * portCamLetterBoxInBetween). The logic never runs for these
 * frames, and the next real frame recomputes every pose from the real clocks:
 * runs, sweeps and audio are the same with the setting on. */
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <SDL3/SDL.h>
#include <aurora/aurora.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "driver/camdrv.h"
#include "driver/dispdrv.h"
#include "driver/npcdrv.h"
#include "driver/seqdrv.h"
#include "mario/mario.h"
#include "mario/mario_party.h"
#include "mario/mariost.h"
#include "memory.h"
#include "party.h"
#include "sdk/DEMOInit.h"
#include "system.h"
#include "port/aurora_pc.h"
#include "port/platform.h"
#include "port/view.h"
#include "port/widescreen.h"
#include "port/stereo.h"
#include "port/interp_replay.h"
#include "port/split_screen.h"
#include "port/ui_kit.h" /* portUiShadePass */

#undef bool

void portCamEvalNearFar(CameraEntry* camera); /* camdrv.c (camEvalNearFar is static) */
void portCamLetterBoxInBetween(f32 t);       /* camdrv.c: the cutscene bars, t between two frames' */
void portCamLetterBoxInBetweenDone(void);
extern s32 entry_n;           /* dispdrv.c: the draw list */
extern DispEntry** pSortWork;
extern DispCallback portExtMakeTexture; /* extdrv.c: its static extMakeTexture */

#define CAM_JUMP 250.0f   /* a camera moving more in one frame cut */
#define BODY_JUMP 150.0f  /* an actor moving more in one frame teleported */
#define MAX_NPCS 128

void portInterpAuditBegin(void); /* interp_audit.c: $TTYD_INTERP_AUDIT */
void portInterpAuditEnd(void);
void portInterpAuditSettle(void); /* (what is still changed once all is put back: the net check) */
void animPoseInterpBegin(void); /* animdrv.c */
void animPoseInterpEnd(void);
void portInterpRegionsSnapshot(void); /* interp_regions_aurora.c: effects, items, map objects, units, HUD */
void portInterpRegionsBlend(f32 t);
void portInterpRegionsRestore(void);
void portInterpRegionsForget(void);
void portBloomApply(void); /* bloom_aurora.c */
void portRtLightingApply(void); /* rt_lighting_aurora.c */
void portRemasterApply(void);   /* remaster_aurora.c */

typedef struct {
    BOOL valid;
    char map[sizeof(gp->currentMapName)];
    BOOL inBattle;
    OSTime clocks[6];
    struct {
        Mtx view;
        Mtx44 projection;
        Vec pos, at;
        f32 fovY;
    } cam[CAMERA_MAX];
    Vec mario;
    PartyEntry* party[2];
    Vec partyPos[2];
    NpcEntry* npcs;
    s32 npcCount;
    BOOL npcLive[MAX_NPCS];
    Vec npcPos[MAX_NPCS];
} Snapshot;

static Snapshot sPrev;
static BOOL sSceneDrawn;
static BOOL sInBetween;
static BOOL sStepsKept; /* stereo's first eye of a game frame: counters step, and are put back (portInterpStepsHere) */
static DispEntry* sSorted[1024]; /* dispdrv.c's DISP_MAX_ENTRIES */

static int sRate = 60;       /* frames a second shown; 60 or less: off */
static int sFieldFrames = 1; /* the replay path's, this game frame's: the one shown and the in-between ones */
static int sReplayPhase;
static int sFieldPhase;      /* where the next game frame starts on the display's frames (0: on one; see below) */
static int sBetween;         /* this game frame's in-between frames, and where each falls in it (0..1) */
static f32 sBetweenT[8];
static BOOL sBetweenDrew, sBetweenOk; /* one drawn this game frame; the last game frame with any drew one */

/* The setting (settings_aurora.c: framerate= in settings.txt, or
 * $TTYD_FRAMERATE): 60 (off), 120, 144, 165, 240, ... or "display", the
 * rate of the display the window is on; at most 8 frames a game frame.
 * Shown at that rate: one that isn't a multiple of the game's (144 Hz: 2.4
 * a game frame) gets 2 or 3 in turn (portInterpFieldBegin). Until 0.6.0 it
 * was the nearest multiple of 60, so 144 and 165 Hz screens got 120.
 * "display" is read again when the display's mode changes or the window moves to another (portInterpDisplayChanged:
 * the Steam Deck's refresh rate, 45 to 90 Hz, set while playing). $TTYD_TEST_DISPLAY_HZ (tests): the display's
 * rate read as that. */
static BOOL sDisplayRate; /* the setting is "display" */

void portInterpSetRate(const char* v) {
    int rate = 60;
    sDisplayRate = v != NULL && strcmp(v, "display") == 0;
    if (sDisplayRate) {
        SDL_Window* w = aurora_get_window();
        const SDL_DisplayID d = w != NULL ? SDL_GetDisplayForWindow(w) : 0;
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(d != 0 ? d : SDL_GetPrimaryDisplay());
        const char* test = getenv("TTYD_TEST_DISPLAY_HZ");
        rate = mode != NULL && mode->refresh_rate > 0 ? (int)(mode->refresh_rate + 0.5f) : 60;
        if (test != NULL && atoi(test) > 0) {
            rate = atoi(test);
        }
    } else if (v != NULL) {
        rate = atoi(v);
    }
    /* a display's 119.88 / 239.76 (and 121): the multiple of 60 */
    if (rate > 60 && (rate + 2) % 60 <= 4) {
        rate = (rate + 2) / 60 * 60;
    }
    rate = rate < 60 ? 60 : rate > 480 ? 480 : rate;
    if (rate != sRate) {
        if (rate > 60 && rate % 60 == 0) {
            printf("[interp] %d frames per game frame (%d Hz)\n", rate / 60, rate);
        } else if (rate > 60) {
            printf("[interp] %.2f frames per game frame (%d Hz)\n", (double)rate / 60.0, rate);
        }
        sFieldPhase = sReplayPhase = 0;
    }
    sRate = rate;
}

void portInterpDisplayChanged(void) {
    if (sDisplayRate) {
        portInterpSetRate("display");
    }
}

int portInterpActive(void) {
    return sRate > 60 && sRate > portFieldRate();
}

int portInterpRate(void) {
    return portInterpActive() ? sRate : portFieldRate();
}

/* Each game frame's retrace (vi_aurora.c): the frames shown in it. A rate that isn't a multiple of the game's
 * (90 Hz: 1.5 a game frame, 144 Hz: 2.4) shows its frames evenly, each 1/rate after the one before, and each
 * in-between frame shows the moment it is shown at: t is its place in the game frame, not k / frames. In units of
 * 1 / (field x rate) seconds a game frame is sRate long and a frame shown field long; sFieldPhase is how far the
 * game frame starts past the display's last frame (0: its own frame is one of them). Until 0.6.0 (GitHub #117)
 * each game frame's 1 or 2 frames (90 Hz) were spread over it alone, so a 90 Hz screen got frames 16.7, 8.3 and
 * 8.3 ms apart, and with vsync each waited for the screen's next refresh: 90 a second that jittered. A game frame
 * that starts between two of the display's (portInterpOffGrid) runs undrawn (battery_aurora.c), its place on
 * screen taken by the in-between frames around it. 120 and 240 Hz: every game frame on one, as before. */
void portInterpFieldBegin(int drawn) {
    const int field = portFieldRate();
    int at, onGrid;
    if (sBetween > 0) {
        sBetweenOk = sBetweenDrew; /* (none drawn: a map change, a list drawn once, behind; the next drawn whole) */
    }
    sBetweenDrew = FALSE;
    sBetween = 0;
    if (!portInterpActive()) {
        sFieldFrames = 1;
        sFieldPhase = sReplayPhase = 0;
        return;
    }
    /* the replay path's (interp_replay_aurora.c: it replays the game's own draw, so every game frame is drawn
     * and shown): the rate's share of a game frame, what is left carried to the next (144 Hz: 2, 2, 3, ...) */
    sReplayPhase += sRate;
    sFieldFrames = sReplayPhase / field;
    sReplayPhase -= sFieldFrames * field;
    sFieldFrames = sFieldFrames < 1 ? 1 : sFieldFrames > 8 ? 8 : sFieldFrames;
    sFieldPhase %= field;
    onGrid = sFieldPhase == 0;
    if (drawn && !onGrid) {
        /* drawn all the same (online, a replay, frame advance, $TTYD_FAST, a pass made once): its own frame
         * isn't on the display's pace, so as before, the game frame's share spread over it */
        for (at = 1; at < sFieldFrames; at++) {
            sBetweenT[sBetween++] = (f32)at / (f32)sFieldFrames;
        }
    } else {
        for (at = onGrid ? field : field - sFieldPhase; at < sRate && sBetween < 8; at += field) {
            sBetweenT[sBetween++] = (f32)at / (f32)sRate;
        }
    }
    sFieldPhase = (sFieldPhase + sRate) % field;
}

int portInterpFrames(void) {
    return portInterpActive() ? sFieldFrames : 1;
}

int portInterpBetween(void) {
    return portInterpActive() ? sBetween : 0;
}

float portInterpBetweenT(int k) {
    return k >= 1 && k <= sBetween ? sBetweenT[k - 1] : 1.f;
}

int portInterpOffGrid(void) {
    return portInterpActive() && !portInterpReplayOn() && sBetweenOk && sFieldPhase % portFieldRate() != 0;
}

void portInterpSceneDrawn(void) {
    sSceneDrawn = TRUE;
}

BOOL portInterpInBetween(void) {
    return sInBetween;
}

BOOL portInterpStepsHere(void) {
    return !sInBetween || sStepsKept;
}

/* (address, size, bytes)... kept by portInterpKeep during an in-between draw */
static u8* sKept;
static size_t sKeptUsed, sKeptCap;

void portInterpKeep(void* p, unsigned int n) {
    size_t need;
    if (!sInBetween || p == NULL || n == 0) {
        return;
    }
    need = sizeof(void*) + sizeof(unsigned int) + n;
    if (sKeptUsed + need > sKeptCap) {
        sKeptCap = (sKeptUsed + need) * 2;
        sKept = realloc(sKept, sKeptCap);
        if (sKept == NULL) { /* (what the in-between draw changes couldn't be put back) */
            fprintf(stdout, "[interp] out of memory\n");
            abort();
        }
    }
    memcpy(sKept + sKeptUsed, &p, sizeof(void*));
    memcpy(sKept + sKeptUsed + sizeof(void*), &n, sizeof(unsigned int));
    memcpy(sKept + sKeptUsed + sizeof(void*) + sizeof(unsigned int), p, n);
    sKeptUsed += need;
}

/* Timed play drawn as the game frame shown (portInterpHold, port/include/port/platform.h). An in-between frame
 * draws the game frame computed next with the positions and cameras blended back toward the one shown; what isn't
 * blended (an action command's gauge and arrow, a Star Special's cursor, the slot reels) was drawn as that next
 * frame, up to a frame early, so the cue a player times a press by came early and moved in uneven steps by the
 * frame rate. A region held is copied as the game's own draw found it (the frame shown) and drawn so in every
 * in-between frame: it moves on the game's frames only, as at 60 Hz. Applied by the draw that holds it, so a
 * region the logic has since freed (its draw no longer queued) is never written. */
#define HOLD_MAX 16
static struct {
    void* p;
    unsigned int n;
    unsigned int gen;  /* the game frame it was copied in (sHoldGen) */
    unsigned int pass; /* the in-between pass it was last put in (sHoldPass) */
    u8* bytes;
    unsigned int cap;
} sHolds[HOLD_MAX];
static unsigned int sHoldGen = 1;  /* steps at each game frame's end (portInterpFrameDone) */
static unsigned int sHoldPass = 1; /* steps at each in-between draw's start (and stereo's second eye) */
static BOOL sHoldApplying;         /* an in-between frame's draw (portInterpDraw), not the game's own */

void portInterpHold(void* p, unsigned int n) {
    int i, slot = -1;
    if (p == NULL || n == 0 || !portInterpActive()) {
        return;
    }
    for (i = 0; i < HOLD_MAX; i++) {
        if (sHolds[i].p == p) {
            slot = i;
            break;
        }
    }
    if (sHoldApplying) {
        /* an in-between frame: the region as the frame shown had it, once a pass (put back by restoreKept) */
        if (slot < 0 || sHolds[slot].gen != sHoldGen || sHolds[slot].n != n || sHolds[slot].pass == sHoldPass) {
            return; /* (not drawn by the frame shown, or already in) */
        }
        sHolds[slot].pass = sHoldPass;
        portInterpKeep(p, n);
        memcpy(p, sHolds[slot].bytes, n);
        return;
    }
    /* the game's own draw (or stereo's first eye, split screen's second view: the same moment): its first look */
    if (slot >= 0 && sHolds[slot].gen == sHoldGen && sHolds[slot].n == n) {
        return;
    }
    if (slot < 0) {
        for (i = 0; i < HOLD_MAX && slot < 0; i++) {
            if (sHolds[i].p == NULL || sHolds[i].gen != sHoldGen) {
                slot = i; /* free, or not drawn this frame */
            }
        }
        if (slot < 0) {
            return; /* (more than HOLD_MAX this frame: drawn live) */
        }
    }
    if (sHolds[slot].cap < n) {
        u8* b = realloc(sHolds[slot].bytes, n);
        if (b == NULL) {
            sHolds[slot].p = NULL;
            return;
        }
        sHolds[slot].bytes = b;
        sHolds[slot].cap = n;
    }
    sHolds[slot].p = p;
    sHolds[slot].n = n;
    sHolds[slot].gen = sHoldGen;
    sHolds[slot].pass = 0;
    memcpy(sHolds[slot].bytes, p, n);
}

/* In an in-between frame: the bytes portInterpHold holds for p (the frame shown's), else NULL; for a caller that
 * holds only while they are still the same thing (another action command set up since: drawn live). */
const void* portInterpHeld(const void* p) {
    int i;
    if (!sHoldApplying || p == NULL) {
        return NULL;
    }
    for (i = 0; i < HOLD_MAX; i++) {
        if (sHolds[i].p == p && sHolds[i].gen == sHoldGen) {
            return sHolds[i].bytes;
        }
    }
    return NULL;
}

/* smartAlloc's frame-temporary blocks during an in-between draw (memory.c):
 * a scratch arena, reset for each in-between frame. */
#define SCRATCH_BYTES (16 << 20)
#define SCRATCH_BLOCKS 512
static u8* sScratch;
static size_t sScratchUsed;
static smartEntry sScratchBlocks[SCRATCH_BLOCKS];
static int sScratchCount;

BOOL portInterpScratchOwns(const void* entry) {
    return (const u8*)entry >= (const u8*)&sScratchBlocks[0] && (const u8*)entry < (const u8*)&sScratchBlocks[SCRATCH_BLOCKS];
}

void* portInterpScratchAlloc(u32 size) {
    smartEntry* e;
    size_t n = ((size_t)size + 31) & ~(size_t)31;
    if (sScratch == NULL) {
        sScratch = malloc(SCRATCH_BYTES + 32);
    }
    if (sScratch == NULL || sScratchCount == SCRATCH_BLOCKS || sScratchUsed + n > SCRATCH_BYTES) {
        return NULL; /* the real heap, then */
    }
    e = &sScratchBlocks[sScratchCount++];
    memset(e, 0, sizeof(*e));
    e->address = (u8*)(((uintptr_t)sScratch + 31) & ~(uintptr_t)31) + sScratchUsed;
    e->size = size;
    e->type = 3;
    sScratchUsed += n;
    return e;
}

/* Puts back what was kept, the latest first: a place kept twice ends as it
 * was before the first. */
static void restoreKept(void) {
    while (sKeptUsed > 0) {
        size_t at = 0, last = 0;
        void* p;
        unsigned int n;
        while (at < sKeptUsed) { /* find the last record */
            last = at;
            memcpy(&n, sKept + at + sizeof(void*), sizeof(unsigned int));
            at += sizeof(void*) + sizeof(unsigned int) + n;
        }
        memcpy(&p, sKept + last, sizeof(void*));
        memcpy(&n, sKept + last + sizeof(void*), sizeof(unsigned int));
        memcpy(p, sKept + last + sizeof(void*) + sizeof(unsigned int), n);
        sKeptUsed = last;
    }
}

static OSTime* renderClock(int i) {
    switch (i) {
    case 0: return &gp->renderTime;
    case 1: return &gp->renderFieldTime;
    case 2: return &gp->systemLv0Time;
    case 3: return &gp->systemLv1Time;
    case 4: return &gp->systemLv2Time;
    default: return &gp->systemLv3Time;
    }
}

static PartyEntry* partyMember(int slot) {
    s32 id = slot == 0 ? marioGetPartyId() : marioGetExtraPartyId();
    return id >= 0 ? partyGetPtr(id) : NULL;
}

static void snapshot(void) {
    NpcWork* npcs = npcGetWorkPtr();
    int i;
    sPrev.valid = TRUE;
    memcpy(sPrev.map, gp->currentMapName, sizeof(sPrev.map));
    sPrev.inBattle = gp->inBattle;
    for (i = 0; i < 6; i++) {
        sPrev.clocks[i] = *renderClock(i);
    }
    for (i = 0; i < CAMERA_MAX; i++) {
        CameraEntry* c = camGetPtr((CameraId)i);
        MTXCopy(c->view, sPrev.cam[i].view);
        memcpy(sPrev.cam[i].projection, c->projection, sizeof(Mtx44));
        sPrev.cam[i].pos = c->cameraPos;
        sPrev.cam[i].at = c->cameraAt;
        sPrev.cam[i].fovY = c->fovY;
    }
    sPrev.mario = marioGetPtr()->position;
    for (i = 0; i < 2; i++) {
        sPrev.party[i] = partyMember(i);
        if (sPrev.party[i] != NULL) {
            sPrev.partyPos[i] = sPrev.party[i]->position;
        }
    }
    sPrev.npcs = npcs->entries;
    sPrev.npcCount = npcs->total < MAX_NPCS ? npcs->total : MAX_NPCS;
    for (i = 0; i < sPrev.npcCount; i++) {
        sPrev.npcLive[i] = (npcs->entries[i].flags & 1) != 0;
        sPrev.npcPos[i] = npcs->entries[i].position;
    }
    portInterpRegionsSnapshot();
}

static f32 lerpf(f32 a, f32 b, f32 t) {
    return a + (b - a) * t;
}

static f32 dist(const Vec* a, const Vec* b) {
    f32 x = a->x - b->x, y = a->y - b->y, z = a->z - b->z;
    return x * x + y * y + z * z;
}

/* b moved to its blend with a, unless it jumped. */
static void lerpPos(Vec* b, const Vec* a, f32 t, f32 jump) {
    if (dist(a, b) < jump * jump) {
        b->x = lerpf(a->x, b->x, t);
        b->y = lerpf(a->y, b->y, t);
        b->z = lerpf(a->z, b->z, t);
    }
}

/* $TTYD_NAN_CHECK (gx_compat_aurora.c): the blended state checked for NaN and
 * infinity before an in-between frame draws with it ("[nan] interp ..."). */
static void checkFloats(const char* what, int index, const f32* f, int n, f32 t) {
    int i;
    for (i = 0; i < n; i++) {
        if (f[i] - f[i] != 0.0f) {
            printf("[nan] interp %s %d [%d] = %g at t %.3f\n", what, index, i, f[i], t);
            fflush(stdout);
            return;
        }
    }
}

static void checkBlend(f32 t) {
    NpcWork* npcs = npcGetWorkPtr();
    int i;
    for (i = 0; i < CAMERA_MAX; i++) {
        CameraEntry* c = camGetPtr((CameraId)i);
        checkFloats("camera view", i, &c->view[0][0], 12, t);
        checkFloats("camera projection", i, &c->projection[0][0], 16, t);
        checkFloats("camera eye", i, &c->cameraPos.x, 3, t);
        checkFloats("camera target", i, &c->cameraAt.x, 3, t);
        checkFloats("camera fov", i, &c->fovY, 1, t);
    }
    checkFloats("mario", 0, &marioGetPtr()->position.x, 3, t);
    for (i = 0; i < 2; i++) {
        PartyEntry* p = partyMember(i);
        if (p != NULL) {
            checkFloats("partner", i, &p->position.x, 3, t);
        }
    }
    for (i = 0; i < sPrev.npcCount; i++) {
        if (npcs->entries[i].flags & 1) {
            checkFloats("npc", i, &npcs->entries[i].position.x, 3, t);
        }
    }
}

/* The live scene, drawn as camDraw does, minus the letterbox step and the
 * draw list's reset, between DEMOBeforeRender's and DEMODoneRender's state;
 * t of the way from the frame shown to the next. */
static void drawScene(f32 t) {
    GXRenderModeObj* rmode = DEMOGetRenderModeObj();
    s32 count = entry_n;
    int id, eye, eyes;
    memcpy(sSorted, pSortWork, count * sizeof(DispEntry*));
    sInBetween = TRUE;
    GXSetViewport(0.0f, 0.0f, (f32)rmode->fbWidth, (f32)rmode->efbHeight, 0.0f, 1.0f);
    GXInvalidateVtxCache();
    /* (not GXInvalidateTexAll, as DEMOBeforeRender: no texture memory changed since the frame drawn, and Aurora
     * makes it drop every object's texture (0027), so each in-between frame would hash all it draws again; the
     * draws that do change texture memory say so themselves again, shadowBegin's and extLoadTexture's) */
    /* the cutscene bars: camDraw queues them itself (its letterbox step), so
     * the list the logic left doesn't have them */
    portCamLetterBoxInBetween(t);
    dispSort();
    portViewBegin(); /* as camDraw */
    portSplitScreenFrameBegin(); /* as camDraw (split_aurora.c) */
    eyes = portStereoEyes(); /* Graphics > Stereoscopic 3D: the cameras once an eye (stereo_aurora.c) */
    for (eye = 0; eye < eyes; eye++) {
    portStereoEyeBegin(eye, eyes);
    for (id = 0; id < CAMERA_MAX; id++) {
        CameraEntry* camera = camGetPtr((CameraId)id);
        if (id == CAMERA_2D) {
            portSplitScreenSecondView(); /* as camDraw: split screen's second view */
            portScenePasses(); /* as camDraw (dispdrv.h) */
            portDispDrawAfterPost(); /* as camDraw */
            portSplitScreenDivider(); /* as camDraw */
        }
        if (camera->flags & 1 ||(id == CAMERA_2D && portPhotoHideHud())) { /* (photo mode: no HUD) */
            continue;
        }
        camSetCurNo((CameraId)id);
        GXSetViewport(camera->viewport[0], camera->viewport[1], camera->viewport[2], camera->viewport[3],
                      camera->viewport[4], camera->viewport[5]);
        GXSetScissor(camera->scissor[0], camera->scissor[1], camera->scissor[2], camera->scissor[3]);
        if (camera->flags & 0x40 && camera->projType == GX_PERSPECTIVE) {
            portCamEvalNearFar(camera);
            MTXPerspective(camera->projection, camera->fovY, camera->aspect, camera->near, camera->far);
        }
        portWidescreenCamera((CameraId)id); /* as camDraw */
        portStereoCamera(id);
        portSplitScreenCamera(id);
        GXSetProjection(camera->projection, camera->projType);
        dispDraw((CameraId)id);
        sysDummyDraw(camera->view);
    }
    portUiShadePass(); /* as camDraw: Skip any scene's shade, the ring over it */
    portStereoEyeEnd(eye, eyes);
    }
    portSplitScreenFrameEnd();
    portViewEnd();
    portWidescreenCameraDone();
    portCamLetterBoxInBetweenDone();
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetColorUpdate(GX_TRUE);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GXSetAlphaUpdate(GX_TRUE);
    sInBetween = FALSE;
    /* the list as the game left it: its own frame sorts it (qqsort is not
     * stable) and draws it, as without these frames */
    entry_n = count;
    memcpy(pSortWork, sSorted, count * sizeof(DispEntry*));
}

/* What every frame drawn outside the game's own keeps as it was: the random numbers, the frame-temporary
 * heap (a scratch arena), the poses, what draw code kept (portInterpKeep). */
static u32 sPureSeed;

static void pureBegin(void) {
    sPureSeed = portRandState(); /* text shakes its glyphs with irand while drawing */
    sScratchUsed = 0;
    sScratchCount = 0;
    sHoldPass++; /* (held regions put in again: stereo's second eye after a rewind) */
    animPoseInterpBegin();
    portInterpAuditBegin();
}

static void pureEnd(void) {
    portInterpAuditEnd();
    animPoseInterpEnd(); /* the poses as the game left them */
    portRandSetState(sPureSeed);
    restoreKept(); /* what draw code kept (portInterpKeep) */
    portInterpAuditSettle(); /* what is still changed (before the blend is undone: the state the draw found) */
}

/* Stereoscopic 3D (stereo_aurora.c): the game's frame drawn once more first, for the other eye, as an in-between
 * frame is (nothing it changes stays changed), but with the per-draw counters stepped as the game's own draw is
 * about to step them (and put back after), so both eyes show the same moment. The lockstep clock too: it moves a
 * little with every read (os_time_aurora.c), and draw code reads it (the in-between frames' own is put back in
 * vi_aurora.c). */
static s64 sPureClock;

void portInterpPureBegin(void) {
    sInBetween = TRUE;
    sStepsKept = TRUE;
    sPureClock = portFastClockGet();
    pureBegin();
}

void portInterpPureEnd(void) {
    pureEnd();
    portFastClockSet(sPureClock);
    sStepsKept = FALSE;
    sInBetween = FALSE;
}

/* Split screen's second view (split_aurora.c): the game's frame drawn once more after its own draw, as an
 * in-between frame is (nothing it changes stays changed, the per-draw counters not stepped again: both views
 * show the same moment); ended by portInterpPureEnd. */
void portInterpPureBeginAfter(void) {
    sInBetween = TRUE;
    sStepsKept = FALSE;
    sPureClock = portFastClockGet();
    pureBegin();
}

/* Between the two eyes of an in-between frame: what the first changed put back, for the second. */
void portInterpPureRewind(void) {
    pureEnd();
    pureBegin();
}

/* Other draws that make textures once (portInterpOneShotDraw: the Punies' puniMakeTexture, from a REL) */
static void* sOneShot[4];

void portInterpOneShotDraw(void* callback) {
    int i;
    for (i = 0; i < 4 && sOneShot[i] != NULL && sOneShot[i] != callback; i++) {
    }
    if (i < 4) {
        sOneShot[i] = callback;
    }
}

static BOOL oneShot(DispCallback cb) {
    int i;
    for (i = 0; i < 4 && sOneShot[i] != NULL; i++) {
        if ((void*)cb == sOneShot[i]) {
            return TRUE;
        }
    }
    return FALSE;
}

/* The draw list can be drawn more than once (extdrv's and the Punies' textures are made by the first draw that has
 * them: a second made them again, allocating twice). */
int portInterpListRedrawable(void) {
    s32 i;
    for (i = 0; i < entry_n; i++) {
        if (pSortWork[i]->callback == portExtMakeTexture || oneShot(pSortWork[i]->callback)) {
            return FALSE;
        }
    }
    return TRUE;
}

int portInterpReady(void) {
    /* the game drew its scene this frame, on the map and side it drew last */
    if (!sSceneDrawn || !sPrev.valid || gp == NULL || gp->inBattle != sPrev.inBattle ||
        memcmp(gp->currentMapName, sPrev.map, sizeof(sPrev.map)) != 0) {
        return FALSE;
    }
    /* extdrv's textures are made (smartAlloc'd) by the next draw, once, and
     * the draws after it use them: that frame is the game's own */
    return portInterpListRedrawable();
}

int portInterpDraw(float t) {
    static CameraEntry sCams[CAMERA_MAX];
    static Vec sNpcPos[MAX_NPCS];
    NpcWork* npcs;
    OSTime clocks[6];
    Vec mario, partyPos[2];
    CameraId curCam;
    int i;
    if (!portInterpReady()) {
        return FALSE; /* nothing drawn this frame, or a map or battle change */
    }
    npcs = npcGetWorkPtr();
    if (npcs->entries != sPrev.npcs || npcs->total < sPrev.npcCount) {
        sPrev.npcCount = 0; /* the NPCs were set up again */
    }
    curCam = camGetCurNo();
    /* keep the live state */
    for (i = 0; i < 6; i++) {
        clocks[i] = *renderClock(i);
    }
    for (i = 0; i < CAMERA_MAX; i++) {
        sCams[i] = *camGetPtr((CameraId)i);
    }
    mario = marioGetPtr()->position;
    for (i = 0; i < 2; i++) {
        PartyEntry* p = partyMember(i);
        partyPos[i] = p != NULL ? p->position : (Vec){0.0f, 0.0f, 0.0f};
    }
    for (i = 0; i < sPrev.npcCount; i++) {
        sNpcPos[i] = npcs->entries[i].position;
    }

    /* blend toward the previous frame */
    for (i = 0; i < 6; i++) {
        *renderClock(i) = sPrev.clocks[i] + (OSTime)((f64)(clocks[i] - sPrev.clocks[i]) * t);
    }
    for (i = 0; i < CAMERA_MAX; i++) {
        CameraEntry* c = camGetPtr((CameraId)i);
        int r, k;
        if (dist(&sPrev.cam[i].pos, &c->cameraPos) >= CAM_JUMP * CAM_JUMP) {
            continue; /* a cut */
        }
        for (r = 0; r < 3; r++) {
            for (k = 0; k < 4; k++) {
                c->view[r][k] = lerpf(sPrev.cam[i].view[r][k], c->view[r][k], t);
            }
        }
        for (r = 0; r < 4; r++) {
            for (k = 0; k < 4; k++) {
                c->projection[r][k] = lerpf(sPrev.cam[i].projection[r][k], c->projection[r][k], t);
            }
        }
        lerpPos(&c->cameraPos, &sPrev.cam[i].pos, t, CAM_JUMP);
        lerpPos(&c->cameraAt, &sPrev.cam[i].at, t, CAM_JUMP);
        c->fovY = lerpf(sPrev.cam[i].fovY, c->fovY, t);
    }
    lerpPos(&marioGetPtr()->position, &sPrev.mario, t, BODY_JUMP);
    for (i = 0; i < 2; i++) {
        PartyEntry* p = partyMember(i);
        if (p != NULL && p == sPrev.party[i]) {
            lerpPos(&p->position, &sPrev.partyPos[i], t, BODY_JUMP);
        }
    }
    for (i = 0; i < sPrev.npcCount; i++) {
        if ((npcs->entries[i].flags & 1) && sPrev.npcLive[i]) {
            lerpPos(&npcs->entries[i].position, &sPrev.npcPos[i], t, BODY_JUMP);
        }
    }

    portInterpRegionsBlend(t); /* step 3: effects, items, map objects, battle units, HUD slides and fades */
    if (portNanCheckOn) {
        checkBlend(t);
    }

    pureBegin();
    sHoldApplying = TRUE; /* (timed play as the frame shown: portInterpHold) */
    sBetweenDrew = TRUE;
    drawScene(t);
    sHoldApplying = FALSE;
    pureEnd();
    portInterpRegionsRestore();

    /* and back */
    for (i = 0; i < 6; i++) {
        *renderClock(i) = clocks[i];
    }
    for (i = 0; i < CAMERA_MAX; i++) {
        *camGetPtr((CameraId)i) = sCams[i];
    }
    camSetCurNo(curCam);
    marioGetPtr()->position = mario;
    for (i = 0; i < 2; i++) {
        PartyEntry* p = partyMember(i);
        if (p != NULL) {
            p->position = partyPos[i];
        }
    }
    for (i = 0; i < sPrev.npcCount; i++) {
        npcs->entries[i].position = sNpcPos[i];
    }
    return TRUE;
}

/* Frame advance (vi_aurora.c): the frame just computed drawn again, as it is,
 * while the game is held. FALSE when there is no scene to draw (a map change). */
int portInterpRedraw(void) {
    const BOOL drawn = sSceneDrawn;
    int ok;
    if (gp == NULL || (!drawn && !sPrev.valid) || seqGetSeq() == SEQ_MAP_CHANGE) {
        return FALSE;
    }
    snapshot(); /* from this frame to itself */
    sSceneDrawn = TRUE;
    ok = portInterpDraw(1.f);
    sSceneDrawn = drawn;
    return ok;
}

/* Save states: the scene changed under it, nothing to blend from. */
void portInterpInvalidate(void) {
    portInterpReplayForget(); /* (the replay path's recordings too: interp_replay_aurora.c) */
    sPrev.valid = FALSE;
    sSceneDrawn = FALSE;
    sHoldGen++;
    portInterpRegionsForget();
}

void portInterpFrameDone(void) {
    sHoldGen++; /* (the regions held were the frame shown's: the next game frame's draw copies them anew) */
    if (sSceneDrawn) { /* the game is running (its cameras exist) */
        snapshot();
    } else {
        sPrev.valid = FALSE;
    }
    sSceneDrawn = FALSE;
}
