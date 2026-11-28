/* Pixls v2's framework (port/include/port/pixl.h, the spec): who is out,
 * the field ability's lifecycle on the partner button, the animation overrides and procedural motion the stand-in
 * draw (spm_pixl_party_pc.c, luigi_pc.c) takes, Mario's Pixl states, messages, input and logs. Gates and effects:
 * pixl_gates_pc.c; battle: pixl_battle_pc.c; sound: pixl_sound_pc.c; the game's hooks: port/src/aurora/pixl_aurora.c. */
#include "port/pixl.h"
#include "port/spm.h"
#include "port/replay.h"
#include "port/ping.h"
#include "port/tr.h"
#include "port/flip3d.h"
#ifdef PORT_MODS
#include "port/mod_host.h"
#endif

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "battle/battle.h"
#include "battle/battle_unit.h"
#include "mario/mario.h"
#include "mario/mario_party.h"
#include "mario/mariost.h"
#include "party.h"
#include "party/party_move.h"
#include "system.h"

/* ---------------------------------------------------------------- who */

static int hostOutField(void) {
    PartyEntry* party;
    if (gp == NULL || gp->inBattle || marioGetPtr() == NULL) {
        return 0;
    }
    party = partyGetPtr(marioGetPartyId());
    return party != NULL ? party->currentMemberId : 0;
}

int pixlOut(void) {
    const int host = hostOutField();
    return host >= 1 && host <= 7 ? portSpmPixlOnHost(host) : 0;
}

static int hostInBattle(void) {
    BattleWork* wp = _battleWorkPointer;
    BattleUnit* unit;
    if (gp == NULL || !gp->inBattle || wp == NULL || (unit = BattleGetPartyPtr(wp)) == NULL) {
        return 0;
    }
    return BattleTransPartyId((BattleUnitType)unit->currentKind);
}

int pixlInBattle(void) {
    const int host = hostInBattle();
    return host >= 1 && host <= 7 ? portSpmPixlOnHost(host) : 0;
}

int pixlRank(int which) {
    const int host = which > 0 && which < PIXL_COUNT ? portSpmPixlHost(which) : 0;
    int r = host > 0 ? partyGetTechLv((PartyId)host) : 0;
    return r < 0 ? 0 : r > 2 ? 2 : r;
}

void pixlLog(int which, const char* fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    printf("[pixl] %s: %s\n", which > 0 ? portSpmPixlName(which) : "-", line);
    fflush(stdout);
}

/* ---------------------------------------------------------------- the look: overrides and procedural motion */

typedef struct {
    char anim[16];  /* the override ("" none) */
    int loop;
    int ended;      /* a once-played override reached its end (spm_pixl_party_pc.c tells: pixlAnimEnded) */
    int fx;         /* PIXL_FX_* preset */
    int fxT;        /* its frames */
    float raw[9];   /* rx ry rz sx sy sz ox oy oz on top (scales as 0 = 1) */
} Look;

static Look sLook[2][8]; /* [battle][host] */

static Look* look(int host, int battle) {
    return host >= 1 && host <= 7 ? &sLook[battle ? 1 : 0][host] : NULL;
}

static void lookAnim(Look* l, const char* anim, int loop) {
    if (l == NULL) {
        return;
    }
    snprintf(l->anim, sizeof(l->anim), "%s", anim != NULL ? anim : "");
    l->loop = loop;
    l->ended = 0;
}

static void lookFx(Look* l, int fx) {
    if (l != NULL) {
        l->fx = fx > 0 && fx < PIXL_FX_COUNT ? fx : 0;
        l->fxT = 0;
    }
}

static void lookRaw(Look* l, const float v[9]) {
    if (l != NULL) {
        memcpy(l->raw, v, sizeof(l->raw));
    }
}

void pixlFieldAnim(PixlField* f, const char* anim, int loop) {
    lookAnim(look(f != NULL ? f->host : hostOutField(), 0), anim, loop);
}

int pixlFieldAnimDone(PixlField* f) {
    const Look* l = look(f != NULL ? f->host : hostOutField(), 0);
    return l == NULL || l->anim[0] == '\0' || l->ended;
}

void pixlFieldFx(PixlField* f, int fx) {
    lookFx(look(f != NULL ? f->host : hostOutField(), 0), fx);
}

void pixlFieldFxSet(PixlField* f, float rx, float ry, float rz, float sx, float sy, float sz, float ox, float oy,
                    float oz) {
    const float v[9] = {rx, ry, rz, sx, sy, sz, ox, oy, oz};
    lookRaw(look(f != NULL ? f->host : hostOutField(), 0), v);
}

/* (pixl_battle_pc.c's user functions) */
void pixlLookAnim(int host, int battle, const char* anim, int loop) {
    lookAnim(look(host, battle), anim, loop);
}
int pixlLookEnded(int host, int battle) {
    const Look* l = look(host, battle);
    return l == NULL || l->anim[0] == '\0' || l->ended;
}
void pixlLookFx(int host, int battle, int fx) {
    lookFx(look(host, battle), fx);
}
void pixlLookRaw(int host, int battle, const float v[9]) {
    lookRaw(look(host, battle), v);
}
/* the look back to plain: no override, no preset, no transform on top. A battle move's end (pixlBtlAnim with no
   anim, every Pixl's end) and a move cut short: a pose a move set on top (Thoreau's air grab rolls him 90 degrees)
   never outlives the move ("after one of the attacks thoreau disappeared": he stayed rolled on his
   side, low behind the stage's bush) */
void pixlLookReset(int host, int battle) {
    Look* l = look(host, battle);
    if (l != NULL) {
        memset(l, 0, sizeof(*l));
    }
}

/* the look in words, for a log line (pixlBtlAfterMove's "a look still on top") */
void pixlLookDescribe(int host, int battle, char* out, size_t size) {
    const Look* l = look(host, battle);
    if (l == NULL) {
        snprintf(out, size, "none");
        return;
    }
    snprintf(out, size, "anim '%s', fx %d at %d, raw r %.0f %.0f %.0f s %.2f %.2f %.2f o %.1f %.1f %.1f", l->anim,
             l->fx, l->fxT, l->raw[0], l->raw[1], l->raw[2], l->raw[3], l->raw[4], l->raw[5], l->raw[6], l->raw[7],
             l->raw[8]);
}

static int letterKind(const char* want) {
    /* the kind letter as spm_pixl_party_pc.c finds it (kindOf): the first capital followed by "_<digit>" or a digit
       right after a "_" */
    const char* p;
    for (p = want; *p != '\0'; p++) {
        if (p[0] >= 'A' && p[0] <= 'Z' && (p == want || p[-1] == '_') &&
            ((p[1] == '_' && p[2] >= '0' && p[2] <= '9') || (p[1] >= '0' && p[1] <= '9'))) {
            return p[0];
        }
    }
    return 0;
}

int pixlAnimFor(int host, int battle, const char* want, const char** anim, int* fx, int* override) {
    const Look* l = look(host, battle);
    *anim = NULL;
    *fx = 0;
    *override = 0;
    if (l != NULL && l->anim[0] != '\0') {
        *anim = l->anim;
        *override = l->loop ? 1 : 2;
        return 1;
    }
    return pixlAnimOf(host >= 1 && host <= 7 ? portSpmPixlOnHost(host) : 0, want, anim, fx);
}

int pixlAnimOf(int which, const char* want, const char** anim, int* fx) {
    const PixlDef* d = pixlDef(which);
    int i, k;
    *anim = NULL;
    *fx = 0;
    if (d == NULL || d->anims == NULL || want == NULL) {
        return 0;
    }
    for (i = 0; i < d->animCount; i++) { /* a whole name first */
        if (d->anims[i].want != NULL && d->anims[i].want[1] != '\0' && !strcmp(d->anims[i].want, want)) {
            *anim = d->anims[i].anim;
            *fx = d->anims[i].fx;
            return 1;
        }
    }
    k = letterKind(want);
    for (i = 0; k != 0 && i < d->animCount; i++) {
        if (d->anims[i].want != NULL && d->anims[i].want[0] == k && d->anims[i].want[1] == '\0') {
            *anim = d->anims[i].anim;
            *fx = d->anims[i].fx;
            return 1;
        }
    }
    return 0;
}

/* the stand-in's once-played override reached its end (spm_pixl_party_pc.c) */
void pixlAnimEnded(int host, int battle) {
    Look* l = look(host, battle);
    if (l != NULL && l->anim[0] != '\0' && !l->loop) {
        l->ended = 1;
    }
}

/* a preset at frame t: rx ry rz (degrees) sx sy sz ox oy oz; returns 0 when a one-shot preset is over */
static int preset(int fx, int t, float v[9]) {
    const float pi = 3.14159265f;
    float k;
    v[0] = v[1] = v[2] = v[6] = v[7] = v[8] = 0.0f;
    v[3] = v[4] = v[5] = 1.0f;
    switch (fx) {
        case PIXL_FX_BOB:
            v[7] = 3.0f * sinf((float)t * 2.0f * pi / 90.0f);
            return 1;
        case PIXL_FX_FLINCH:
            if (t >= 20) {
                return 0;
            }
            k = 1.0f - (float)t / 20.0f;
            v[3] = 1.0f + 0.25f * k;
            v[4] = 1.0f - 0.25f * k;
            v[6] = 4.0f * k * sinf((float)t * pi * 0.9f);
            v[2] = -12.0f * k;
            return 1;
        case PIXL_FX_SPIN:
            v[1] = 360.0f * (float)(t % 20) / 20.0f;
            return 1;
        case PIXL_FX_SPIN_FAST:
            v[1] = 360.0f * (float)(t % 8) / 8.0f;
            return 1;
        case PIXL_FX_SQUASH:
            if (t >= 12) {
                return 0;
            }
            k = sinf((float)t / 12.0f * pi);
            v[4] = t < 6 ? 1.0f - 0.35f * k : 1.0f + 0.15f * k;
            v[3] = v[5] = t < 6 ? 1.0f + 0.25f * k : 1.0f - 0.08f * k;
            return 1;
        case PIXL_FX_STRETCH:
            if (t >= 8) {
                return 0;
            }
            k = sinf((float)t / 8.0f * pi);
            v[4] = 1.0f + 0.3f * k;
            v[3] = v[5] = 1.0f - 0.15f * k;
            return 1;
        case PIXL_FX_WOBBLE:
            v[2] = 15.0f * sinf((float)t * 2.0f * pi / 30.0f);
            v[0] = 8.0f * sinf((float)t * 2.0f * pi / 45.0f);
            return 1;
        case PIXL_FX_SWAY:
            v[2] = 8.0f * sinf((float)t * 2.0f * pi / 120.0f);
            v[7] = -4.0f - 2.0f * sinf((float)t * 2.0f * pi / 120.0f);
            return 1;
        case PIXL_FX_KO:
            k = t >= 30 ? 1.0f : (float)t / 30.0f;
            v[2] = 80.0f * k;
            v[7] = -10.0f * k;
            return 1;
        case PIXL_FX_SHAKE:
            v[6] = 1.5f * sinf((float)t * pi * 0.8f);
            v[8] = 1.0f * cosf((float)t * pi * 0.6f);
            return 1;
        case PIXL_FX_TILT_FWD:
            v[2] = -20.0f;
            return 1;
        case PIXL_FX_FLASH: /* (a pop: the game's own flash is the material's; this is the shape's) */
            if (t >= 10) {
                return 0;
            }
            v[3] = v[4] = v[5] = 1.0f + 0.12f * sinf((float)t / 10.0f * pi);
            return 1;
        default:
            return 0;
    }
}

/* the transform on top of the Pixl's model for host's place: mtx (3x4, row-major as Mtx); 0 if none */
int pixlLookMtx(int host, int battle, int mapFx, float mtx[3][4]) {
    const Look* l = look(host, battle);
    float v[9], p[9];
    int i, fx;
    if (l == NULL) {
        return 0;
    }
    for (i = 0; i < 9; i++) {
        v[i] = l->raw[i];
    }
    for (i = 3; i < 6; i++) {
        if (v[i] == 0.0f) {
            v[i] = 1.0f;
        }
    }
    fx = l->fx != 0 ? l->fx : mapFx;
    if (fx != 0 && preset(fx, l->fxT, p)) {
        for (i = 0; i < 3; i++) {
            v[i] += p[i];
            v[3 + i] *= p[3 + i];
            v[6 + i] += p[6 + i];
        }
    }
    if (v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f && v[3] == 1.0f && v[4] == 1.0f && v[5] == 1.0f &&
        v[6] == 0.0f && v[7] == 0.0f && v[8] == 0.0f) {
        return 0;
    }
    {
        const float d = 3.14159265f / 180.0f;
        const float cx = cosf(v[0] * d), sx = sinf(v[0] * d), cy = cosf(v[1] * d), sy = sinf(v[1] * d),
                    cz = cosf(v[2] * d), sz = sinf(v[2] * d);
        /* R = Rz * Ry * Rx, then scaled per axis (columns), then the offset */
        const float r[3][3] = {{cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx},
                               {sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx},
                               {-sy, cy * sx, cy * cx}};
        int a, b;
        for (a = 0; a < 3; a++) {
            for (b = 0; b < 3; b++) {
                mtx[a][b] = r[a][b] * v[3 + b];
            }
            mtx[a][3] = v[6 + a];
        }
    }
    return 1;
}

static void lookStep(void) {
    int b, h;
    for (b = 0; b < 2; b++) {
        for (h = 1; h <= 7; h++) {
            Look* l = &sLook[b][h];
            float p[9];
            if (l->fx != 0) {
                l->fxT++;
                if (!preset(l->fx, l->fxT, p)) {
                    l->fx = 0; /* (a one-shot preset over) */
                }
            }
        }
    }
}

static void lookClear(int battle) {
    memset(sLook[battle ? 1 : 0], 0, sizeof(sLook[0]));
}

/* ---------------------------------------------------------------- Mario's states */

static unsigned sState;

unsigned pixlState(void) {
    return sState;
}

void pixlStateSet(unsigned bits, int on) {
    sState = on ? (sState | bits) : (sState & ~bits);
}

/* ---------------------------------------------------------------- the field ability */

static PixlField sField;
static int sActive; /* the ability running (fieldFrame each frame) */
static int sStarted; /* fieldStart said yes at the partner button (partyDoWork), the use not begun yet */

int pixlFieldRunning(void) {
    return sActive || sStarted ? sField.which : 0;
}

static void endUse(PartyEntry* party) {
    if (party != NULL) {
        partyChgRunMode(party, 2);
        partyChgMoveMode(party, 0);
        partyChgMot(party, 0);
        partyChgPoseId(party, 1);
        party->flags &= ~(PARTY_FLAG_IS_BEING_USED | PARTY_FLAG_DISABLE_FLOORS | PARTY_FLAG_FORCE_FALL);
    }
}

static void stop(const char* why) {
    const PixlDef* d = pixlDef(sField.which);
    /* (also when cut between its fieldStart and its first frame: a start's marioKeyOff, Fleep's, Cudge's, Thudley's,
       is counted and only its fieldEnd gives it back) */
    if ((sActive || sStarted) && d != NULL && d->fieldEnd != NULL) {
        d->fieldEnd(&sField);
    }
    pixlSfxStopLoops(); /* (an SPM loop the Pixl left playing: never past its ability) */
    if (sActive || sStarted) {
        pixlLog(sField.which, "field ability ends (%s)", why);
    }
    if (d != NULL) {
        pixlStateSet(d->stateWhileUsing, 0);
    }
    lookAnim(look(sField.host, 0), NULL, 0);
    lookFx(look(sField.host, 0), 0);
    {
        static const float kZero[9] = {0};
        lookRaw(look(sField.host, 0), kZero);
    }
    sActive = 0;
    sStarted = 0;
}

/* marioUseParty's / marioUsePartyMain's pre-hooks (log only): why the game itself let a partner-button press go before
   it reached partyDoWork (pixlFieldButton), once per press while a Pixl is out (Piccolo's first X did nothing and
   nothing was logged). "main" 1: the 5-frame wait after the press was cancelled (the keys went off). */
void pixlFieldButtonWhy(int main) {
    MarioWork* m = marioGetPtr();
    const int host = hostOutField();
    const int which = host >= 1 && host <= 7 ? portSpmPixlOnHost(host) : 0;
    PartyEntry* party;
    const char* why = NULL;
    if (which == 0 || m == NULL) {
        return;
    }
    if (main) {
        if ((m->trigFlags & MARIO_TRIG_FLAG_USE_PARTNER) && marioKeyOffChk()) {
            pixlLog(which, "button: the wait after the press cancelled (Mario's keys off)");
        }
        return;
    }
    if (!(m->buttonTrg & PAD_BUTTON_X) || (m->trigFlags & MARIO_TRIG_FLAG_USE_PARTNER)) {
        return;
    }
    party = partyGetPtr(marioGetPartyId());
    if (N_marioChkUseParty()) {
        why = "N_marioChkUseParty";
    } else if (party != NULL && party->runMode == 3) {
        why = "the partner is in use (run mode 3)";
    } else if (m->currPartySlotId[0] < 0) {
        why = "no partner out";
    } else if (N_fbatPreventMarioEventChk()) {
        why = "a field battle is starting";
    } else if ((m->flags & (MARIO_FLAG_IS_JUMPING | MARIO_FLAG_IS_FALLING)) || m->airTimer != 0) {
        why = "Mario is in the air";
    } else if (m->currMotionId != MARIO_MOTION_STAY && m->currMotionId != MARIO_MOTION_WALK &&
               m->currMotionId != MARIO_MOTION_DASH) {
        pixlLog(which, "button: the game let it go (Mario's motion %d)", (int)m->currMotionId);
        return;
    } else if ((m->dispFlags & MARIO_DISP_FLAG_SLIT) || (party != NULL && party->slitOn == 1)) {
        why = "a slit";
    } else if (party != NULL && (party->flags & PARTY_FLAG_IS_BEING_USED)) {
        why = "the host's in-use flag";
    }
    if (why != NULL) {
        pixlLog(which, "button: the game let it go (%s)", why);
    }
}

/* the partner button (partyDoWork's pre-hook): 1 handled with *ok its answer (0: the buzzer) */
int pixlFieldButton(int* ok) {
    const int host = hostOutField();
    const int which = host >= 1 && host <= 7 ? portSpmPixlOnHost(host) : 0;
    const PixlDef* d = pixlDef(which);
    PartyEntry* party;
    if (which == 0 || portReplayActive()) {
        return 0;
    }
    if (d == NULL || d->fieldMode == PIXL_FIELD_NONE) {
        *ok = 0;
        pixlLog(which, "no field ability yet (the buzzer)");
        return 1;
    }
    if (d->fieldMode == PIXL_FIELD_RIDE) {
        return 0; /* (Yoshi's own ride logic; the Pixl's frame on top: pixlFrame) */
    }
    party = partyGetPtr(marioGetPartyId());
    if (party == NULL || (party->runMode != 0 && party->runMode != 1 && party->runMode != 2) || sActive) {
        pixlLog(which, "button: the game's own answer (run mode %d%s)", party != NULL ? (int)party->runMode : -1,
                sActive ? ", already on" : "");
        return 0; /* (the game's own answer) */
    }
    memset(&sField, 0, sizeof(sField));
    sField.which = which;
    sField.host = host;
    sField.party = party;
    sField.mario = marioGetPtr();
    if (d->fieldStart != NULL && !d->fieldStart(&sField)) {
        *ok = 0;
        pixlLog(which, "field ability refused");
        return 1;
    }
    sStarted = 1;
    pixlLog(which, "field ability starts");
    return 0; /* (the game puts the partner in its use mode: the use hook below runs the Pixl's) */
}

int pixlFieldUse(struct PartyEntry* party, int host) {
    const int which = host >= 1 && host <= 7 && gp != NULL && !gp->inBattle ? portSpmPixlOnHost(host) : 0;
    const PixlDef* d = pixlDef(which);
    if (which == 0 || party == NULL || portReplayActive()) {
        return 0;
    }
    if (d != NULL && d->fieldMode == PIXL_FIELD_RIDE) {
        return 0;
    }
    if (party->runMode != 3) {
        /* (goodbye's call to finish the ability, partyGoodbyeMain: the Pixl's is cut) */
        if (sActive || sStarted) {
            stop("goodbye");
        }
        return 1;
    }
    if (party->trigFlags & PARTY_TRIG_FLAG_CHG_RUN_MODE) {
        party->trigFlags &= ~PARTY_TRIG_FLAG_CHG_RUN_MODE;
        if (!sStarted || d == NULL || d->fieldMode != PIXL_FIELD_OWN) {
            endUse(party);
            stop("not started");
            return 1;
        }
        sStarted = 0;
        sActive = 1;
        sField.party = party;
        sField.frame = 0;
        pixlStateSet(d->stateWhileUsing, 1);
    }
    if (!sActive || d == NULL || d->fieldFrame == NULL) {
        endUse(party);
        stop("no frame");
        return 1;
    }
    sField.mario = marioGetPtr();
    if (d->fieldFrame(&sField) == PIXL_DONE) {
        stop("done");
        endUse(party);
        return 1;
    }
    sField.frame++;
    /* party.c marks the host used every run-mode-3 frame, and marioChkKey holds Mario still while Flurrie, Vivian or
       Ms. Mowz is used: a Pixl's ability walks with Mario (one that wants him still calls marioKeyOff itself); run
       mode 3 still refuses a second use */
    party->flags &= ~PARTY_FLAG_IS_BEING_USED;
    return 1;
}

/* Yoshi's ride with a PIXL_FIELD_RIDE Pixl in his place (yoshi_use's post-hook): its frame on top, every frame */
/* a riding Pixl (Carrie, Dashell): fieldStart once Mario is on (Yoshi's ride motion), fieldFrame each frame of the
   ride, fieldEnd when it returns PIXL_DONE or the ride stops being run (pixlRideCut from pixlFrame) */
static int sRideOn, sRideWhich;
static unsigned sRideLast, sFrameNo;

static void rideEnd(const char* why) {
    const PixlDef* d = pixlDef(sRideWhich);
    if (sRideOn && d != NULL && d->fieldEnd != NULL) {
        d->fieldEnd(&sField);
    }
    pixlSfxStopLoops();
    if (sRideOn) {
        pixlLog(sRideWhich, "field ability ends (%s)", why);
    }
    sRideOn = 0;
}

void pixlRideFrame(struct PartyEntry* party) {
    const int which = party != NULL && gp != NULL && !gp->inBattle ? portSpmPixlOnHost(party->currentMemberId) : 0;
    const PixlDef* d = pixlDef(which);
    MarioWork* mario = marioGetPtr();
    if (d == NULL || d->fieldMode != PIXL_FIELD_RIDE || d->fieldFrame == NULL || portReplayActive() || mario == NULL) {
        return;
    }
    if (sRideOn && sRideWhich != which) {
        rideEnd("another Pixl");
    }
    sRideLast = sFrameNo;
    if (!sRideOn) {
        if (mario->currMotionId != MARIO_MOTION_YOSHI) {
            return; /* (not on yet: Yoshi's mount is still running) */
        }
        memset(&sField, 0, sizeof(sField));
        sField.which = which;
        sField.host = party->currentMemberId;
        sField.party = party;
        sField.mario = mario;
        if (d->fieldStart != NULL && !d->fieldStart(&sField)) {
            return;
        }
        sRideOn = 1;
        sRideWhich = which;
        pixlStateSet(d->stateWhileUsing, 1);
        pixlLog(which, "field ability starts (ride)");
    }
    sField.party = party;
    sField.mario = mario;
    if (d->fieldFrame(&sField) == PIXL_DONE) {
        rideEnd("done");
        return;
    }
    sField.frame++;
}

/* ---------------------------------------------------------------- messages, input */

void pixlMsg(const char* tag, const char* english) {
#ifdef PORT_MODS
    if (tag != NULL && english != NULL) {
        portModsSetMessage(tag, portTrGame(english));
    }
#else
    (void)tag;
    (void)english;
#endif
}

unsigned pixlPadHeld(void) {
    return keyGetButton(0);
}

int pixlPing(float xyz[3]) {
    return xyz != NULL && portPingNewest(0, xyz);
}

unsigned pixlPadPressed(void) {
    return keyGetButtonTrg(0);
}

/* ---------------------------------------------------------------- each frame */

void pixlGatesFrame(void);  /* pixl_gates_pc.c */
void pixlMarioFrame(void);  /* pixl_mario_pc.c */
void pixlEmitFrame(void);
void pixlBattleFrame(void); /* pixl_battle_pc.c */
void pixlBattleInit(void);
void pixlSoundInit(void);   /* pixl_sound_pc.c */

void pixlInit(void) {
    static int sDone;
    int i;
    if (sDone) {
        return;
    }
    sDone = 1;
    for (i = 1; i < PIXL_COUNT; i++) {
        const PixlDef* d = pixlDef(i);
        if (d != NULL && d->init != NULL) {
            d->init();
        }
    }
    pixlBattleInit();
    pixlSoundInit();
}

void pixlFrame(void) {
    static int sWasBattle;
    const int battle = gp != NULL && gp->inBattle;
    const int which = pixlOut();
    const PixlDef* d = pixlDef(which);
    pixlInit();
    if (battle != sWasBattle) {
        lookClear(!battle); /* (the place left: its overrides go) */
        sWasBattle = battle;
    }
    if (sActive || sStarted) {
        const PartyEntry* party = partyGetPtr(marioGetPartyId());
        if (battle || which != sField.which || party == NULL || (sActive && party->runMode != 3)) {
            stop(battle ? "a battle" : "cut");
        }
    }
    if (which == 0 && !battle) {
        sState = 0;
    }
    if (!battle && d != NULL) {
        PixlField pf;
        PartyEntry* party = partyGetPtr(marioGetPartyId());
        if (d->fieldPassive != NULL && party != NULL) {
            memset(&pf, 0, sizeof(pf));
            pf.which = which;
            pf.host = party->currentMemberId;
            pf.party = party;
            pf.mario = marioGetPtr();
            /* (a running count for the passives' "every N frames": Tippi's and Tiptron's mark sparks, Barry's
               arrows. A 0 every frame made them fire every frame: a spark ring a frame, the effect pool's 512
               entries full in seconds, 11-21) */
            pf.frame = (int)sFrameNo;
            d->fieldPassive(&pf);
        }
    }
    sFrameNo++;
    if (sRideOn && (battle || sFrameNo - sRideLast > 2)) {
        rideEnd(battle ? "a battle" : "the ride stopped");
    }
    lookStep();
    pixlMarioFrame();
    pixlEmitFrame();
    pixlGatesFrame();
    pixlBattleFrame();
    portFlip3dFrame(); /* (Tippi's Flip to 3D: its turn, its flip back by itself, its button) */
}
