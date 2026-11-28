/* Star Haven: the Paper Mario 64 partners' own room (the Lab "pm64_integration"; port/include/port/pm64_media.h).
 *
 * A map of the host's own, "tik_hv", on the Thousand-Year Door room's files (tik_05: its floor, the pedestal and
 * the stars' sockets) with a script of its own (portModsAddHostMap, as the trophy room on the same files), so
 * nothing of tik_05's story runs. Entered from Rogueport's plaza: a signboard in the Star Haven corner (gor_01) where
 * the boss board stood; both of the room's side ways lead back to the plaza. In it the partners Mario has met wait
 * as NPCs on their own TTYD models (pm64_models_pc.c), each of whom comes along when talked to (the partner wheel's
 * pick at the field's next free frame); Rowf and the boss list's board stand there too (pm64_badges_aurora.c,
 * pm64_board_aurora.c ask portPm64HavenMap). The first visit has an arrival scene in the game's message window
 * (GSW PM64_HAVEN b0). With the Lab off, nothing here: the corner as before. Not in replays. */
#include "port/companion.h"
#include "port/hook_list.h"
#include "port/labs.h"
#include "port/mod_host.h"
#include "port/mods.h"
#include "port/pm64.h"
#include "port/pm64_media.h"
#include "port/postgame_extra.h"
#include "port/replay.h"
#include "port/save_words.h"
#include "port/tr.h"
#include "driver/animdrv.h"
#include "driver/hitdrv.h"
#include "driver/mobjdrv.h"
#include "driver/npcdrv.h"
#include "driver/seqdrv.h"
#include "driver/swdrv.h"
#include "evt/evt_bero.h"
#include "evt/evt_cam.h"
#include "evt/evt_cmd.h"
#include "evt/evt_map.h"
#include "evt/evt_mario.h"
#include "evt/evt_mobj.h"
#include "evt/evt_msg.h"
#include "evt/evt_npc.h"
#include "evt/evt_party.h"
#include "evt/evt_snd.h"
#include "evt/evt_story.h"
#include "manager/evtmgr.h"
#include "manager/evtmgr_cmd.h"
#include "mario/mario.h"
#include "mario/mario_party.h"
#include "mario/mariost.h"
#include "pmario_sound.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PORT_HOOK(index, name) static const int kSlot_##name = index;
PORT_HOOK_LIST
#undef PORT_HOOK

#define HAVEN_MAP "tik_hv"
#define SIGN "pc_hv_sign"

/* --- texts (Paper Cut's own words): UTF-8, the JP release's Shift-JIS as written for its font --- */

static int jp(void) {
    return PORT_GAME_ID[3] == 'J';
}

static const char* tx(const char* english) {
    return jp() ? portTrGameNoPlayAs(english) : portTrNoPlayAs(english);
}

static void setLaidOut(const char* tag, const char* text) {
    portModsSetMessage(tag, jp() ? text : portGameLayout(text, 30, 3));
}

static void setHeaded(const char* tag, const char* text) {
    const char* nl = strchr(text, '\n');
    char out[512];
    if (jp() || nl == NULL) {
        setLaidOut(tag, text);
        return;
    }
    snprintf(out, sizeof(out), "%.*s\n%s", (int)(nl - text), text, portGameLayout(nl + 1, 30, 2));
    portModsSetMessage(tag, out);
}

static void setRows(const char* tag, const char* a, const char* b) {
    char text[300];
    snprintf(text, sizeof(text), "<select 0 1 %d 89>\n%s\n%s", 300, a, b);
    portModsSetMessage(tag, text);
}

static void setTexts(void) {
    setHeaded("pc_hv_sign_ask", tx("STAR HAVEN\nA quiet room where your old friends wait. Go there now?<o>"));
    setRows("pc_hv_sign_rows", tx("Go there"), tx("Not now"));
    setLaidOut("pc_hv_arrive_0",
               tx("Starlight falls softly on an old stone floor, far beneath the plaza.<k>"));
    setLaidOut("pc_hv_arrive_1",
               tx("Mario! You found us! This is our Star Haven, where we wait for you.<k>"));
    setLaidOut("pc_hv_arrive_2", tx("Talk to any of us and we'll come along. Rowf and the old fights' board are "
                                    "here too!<k>"));
    setLaidOut("pc_hv_talk", tx("Ready when you are, Mario! Shall I come along?<o>"));
    setRows("pc_hv_talk_rows", tx("Come along"), tx("Not now"));
    setLaidOut("pc_hv_go", tx("Off we go!<k>"));
    setLaidOut("pc_hv_here", tx("I'm right here with you, Mario!<k>"));
}

/* --- where things stand --- */

int portPm64HavenOn(void) {
    return portLabOn("pm64_integration") && portPm64Linked() != PM64_NONE && !portReplayActive() &&
           swByteGet(0) >= STORY_STG1_00_PETAL_MEADOWS;
}

const char* portPm64HavenMap(void) {
    return portPm64HavenOn() ? HAVEN_MAP : "gor_01";
}

int portPm64HavenHere(void) {
    return gp != NULL && seqGetSeq() == SEQ_GAME && strcmp(gp->currentMapName, HAVEN_MAP) == 0;
}

/* The room's layout (tik_05's own places, rels/tik/src/tik_05.c). Mario comes in by the east way, as on his first
 * visit in the prologue (from (620, 81, 40) down to about (490, 30)); the west way left him in its corridor behind
 * the gate, the room off camera. The pedestal stands at (0, -250) with the Crystal Stars' sockets in
 * a ring of about 140 round it. The partners wait on a half ring of 205 round the pedestal, outside the stars',
 * opening towards the camera (+z), west to east in the partners' order, each facing the pedestal's middle; the
 * trophy room's cut-outs stand on the same ring (its Blooper at (-205, -110)). The ring's front ends at z -63, short
 * of the raised front block (Mario at (0, 0, 30) put the camera behind it). Rowf and the board stand further out
 * on either side, where the trophy room's Gold Fuzzy and Bonetail stand: Rowf on the east, the first one Mario meets
 * walking in. The arrival scene shows the whole ring from tik_05's own star-ceremony camera. */
#define ARRIVE_BERO "e_bero"
static const float kAt[PM64_PARTNER_COUNT][2] = {
    {0, 0}, {-205, -250}, {-190, -173}, {-147, -108}, {-83, -63}, {83, -63}, {147, -108}, {190, -173}, {205, -250},
};

static float floorAt(float x, float z) {
    f32 hx, hy, hz, d = 1000.0f, nx, ny, nz;
    if (hitCheckFilter(NULL, &hx, &hy, &hz, &d, &nx, &ny, &nz, x, 400.0f, z, 0.0f, -1.0f, 0.0f) != NULL) {
        return hy;
    }
    return 0.0f;
}

void portPm64HavenRowfAt(float* x, float* y, float* z, float* ry) {
    *x = 330.0f;
    *z = -150.0f;
    *y = floorAt(*x, *z);
    *ry = 270.0f;
}

void portPm64HavenBoardAt(float* x, float* y, float* z) {
    *x = -330.0f;
    *z = -150.0f;
    *y = floorAt(*x, *z);
}

/* --- the room's script --- */

static char sNames[PM64_PARTNER_COUNT][16];
static NpcSetupInfo sSetup[PM64_PARTNER_COUNT];
static int sSpawnNext, sFirst;

USER_FUNC(evt_hv_talk_done);
USER_FUNC(evt_hv_partner_out);

/* LW(0) the partner talked to */
static EVT_BEGIN(hv_talk_common)
    CALL(evt_hv_partner_out, LW(0), LW(1))
    IF_INT_EQUAL(LW(1), 1)
        CALL(evt_msg_print, 0, STRING("pc_hv_here"), 0, LW(2))
        RETURN
    END_IF
    CALL(evt_msg_print, 0, STRING("pc_hv_talk"), 0, LW(2))
    CALL(evt_msg_select, 0, STRING("pc_hv_talk_rows"))
    CALL(evt_msg_continue)
    IF_INT_EQUAL(LW(0), 0)
        CALL(evt_msg_print, 0, STRING("pc_hv_go"), 0, LW(2))
        CALL(evt_hv_talk_done, LW(3))
    END_IF
    RETURN
EVT_END()

#define TALK(n)                                    \
    static EVT_BEGIN(hv_talk_##n)                  \
        SET_VALUE(LW(3), n)                        \
        SET_VALUE(LW(0), n)                        \
        CALL_CHILD(hv_talk_common)              \
        RETURN                                     \
    EVT_END()
TALK(1)
TALK(2)
TALK(3)
TALK(4)
TALK(5)
TALK(6)
TALK(7)
TALK(8)
#undef TALK
static EvtWord* const kTalks[PM64_PARTNER_COUNT] = {NULL,       hv_talk_1, hv_talk_2, hv_talk_3, hv_talk_4,
                                                    hv_talk_5, hv_talk_6, hv_talk_7, hv_talk_8};

/* in: the partner; out: 1 he is out with Mario now, and his NPC's name (the speaker) */
USER_FUNC(evt_hv_partner_out) {
    EvtWord* args = event->args;
    const int p = evtGetValue(event, args[0]);
    const int host = p > 0 && p < PM64_PARTNER_COUNT ? portPm64PartnerHost(p) : 0;
    (void)isFirstCall;
    evtSetValue(event, args[1], host > 0 && marioGetParty() == host && portPm64PartnerOn(host) == p);
    if (p > 0 && p < PM64_PARTNER_COUNT) {
        evtSetValue(event, LW(2), (EvtWord)sNames[p]);
    }
    return EVT_RETURN_DONE;
}

/* p is out with Mario now (following him, as the partner) */
static int partnerOut(int p) {
    const int host = p > 0 && p < PM64_PARTNER_COUNT ? portPm64PartnerHost(p) : 0;
    return host > 0 && marioGetParty() == host && portPm64PartnerOn(host) == p;
}

/* each frame: the partner out with Mario doesn't also wait on the ring (two Goombarios, the waiting one in his
 * neighbour's place); the one he leaves for another is back in his place. Hidden and passed through, not removed:
 * the room's talks and the setup keep their NPCs. */
USER_FUNC(evt_hv_sync_out) {
    static int sLogged[PM64_PARTNER_COUNT];
    int p;
    (void)event;
    (void)isFirstCall;
    for (p = 1; p < PM64_PARTNER_COUNT; p++) {
        NpcEntry* npc = sNames[p][0] != '\0' ? npcNameToPtr_NoAssert(sNames[p]) : NULL;
        const int out = partnerOut(p);
        if (npc == NULL) {
            continue;
        }
        if (out) {
            npc->flags |= NPC_FLAG_HIDDEN | NPC_FLAG_INTANGIBLE;
        } else {
            npc->flags &= ~(NPC_FLAG_HIDDEN | NPC_FLAG_INTANGIBLE);
        }
        if (sLogged[p] != out + 1) {
            sLogged[p] = out + 1;
            printf("[pm64] haven: %s %s\n", sNames[p], out ? "out with Mario: not on the ring" : "on the ring");
            fflush(stdout);
        }
    }
    return EVT_RETURN_DONE;
}

/* in: the partner who said yes: put on his host at the field's next free frame (the quick swap's own pick) */
USER_FUNC(evt_hv_talk_done) {
    const int p = evtGetValue(event, event->args[0]);
    (void)isFirstCall;
    printf("[pm64] haven: %s comes along\n", p > 0 && p < PM64_PARTNER_COUNT ? sNames[p] : "?");
    fflush(stdout);
    if (p > 0 && p < PM64_PARTNER_COUNT) {
        portQuickSwapPickWheel(PM64_WHEEL_BASE + p); /* (at the field's next free frame: portQuickSwapPoll) */
    }
    return EVT_RETURN_DONE;
}

/* out: the next partner to stand here (LW(0) 0: none), his NPC name, model, place */
USER_FUNC(evt_hv_next) {
    EvtWord* args = event->args;
    (void)isFirstCall;
    while (++sSpawnNext < PM64_PARTNER_COUNT) {
        const int p = sSpawnNext;
        const char* model = portPm64PartnerModelMade(p);
        if (model == NULL || !portPm64PartnerMet(p)) {
            continue;
        }
        snprintf(sNames[p], sizeof(sNames[p]), "pc_hv_%d", p);
        evtSetValue(event, args[0], (EvtWord)sNames[p]);
        evtSetValue(event, args[1], (EvtWord)model);
        evtSetFloat(event, args[2], kAt[p][0]);
        evtSetFloat(event, args[3], floorAt(kAt[p][0], kAt[p][1]));
        evtSetFloat(event, args[4], kAt[p][1]);
        if (sFirst == 0) {
            sFirst = p;
        }
        return EVT_RETURN_DONE;
    }
    evtSetValue(event, args[0], 0);
    return EVT_RETURN_DONE;
}

/* the setup of the partners who stand here (their talks) */
USER_FUNC(evt_hv_setup) {
    int p, n = 0;
    (void)isFirstCall;
    memset(sSetup, 0, sizeof(sSetup));
    for (p = 1; p < PM64_PARTNER_COUNT; p++) {
        if (sNames[p][0] != '\0' && npcNameToPtr_NoAssert(sNames[p]) != NULL) {
            sSetup[n].name = sNames[p];
            /* (no NPC_FLAG_MOVE_ANIM: it plays the tribe's own stand, the Toads' KNP_S_1, which the partners'
               models don't have; they stand still anyway) */
            sSetup[n].flags = NPC_FLAG_SHADOW_NO_COLLISION | NPC_FLAG_TALK_ANIM;
            sSetup[n].talkEvent = kTalks[p];
            n++;
        }
    }
    evtSetValue(event, event->args[0], (EvtWord)sSetup);
    printf("[pm64] haven: %d partners waiting\n", n);
    fflush(stdout);
    return EVT_RETURN_DONE;
}

/* after evt_npc_setup (which puts the tribe's animations back): the partners' own stand and talk, S_1 and T_1 (the
 * Toad tribe's are KNP_S_1 and KNP_T_1: "pose name not found" and the model's first animation, in the talk too),
 * and each faces the pedestal's middle (ry 90 on the west, 270 on the east, as Rowf's 270 on the east) */
USER_FUNC(evt_hv_poses) {
    int p;
    (void)event;
    (void)isFirstCall;
    for (p = 1; p < PM64_PARTNER_COUNT; p++) {
        NpcEntry* npc = sNames[p][0] != '\0' ? npcNameToPtr_NoAssert(sNames[p]) : NULL;
        if (npc == NULL) {
            continue;
        }
        strcpy(npc->stayAnim, "S_1");
        strcpy(npc->talkAnim, "T_1");
        strcpy(npc->currentAnim, "S_1");
        animPoseSetAnim(npc->poseId, npc->currentAnim, TRUE);
        npc->direction = kAt[p][0] < 0.0f ? 90.0f : 270.0f;
    }
    return EVT_RETURN_DONE;
}

/* evt_npc_set_tribe (NPC args[0], tribe args[1]) with a copy of the tribe whose stand, talk and first pose are the
 * partners' own S_1 and T_1: the Toad tribe's KNP_S_1, set by evt_npc_set_tribe and again by evt_npc_setup, isn't on
 * a partner's model ("pose name not found", its first animation for a frame). Size and sounds stay the tribe's. */
USER_FUNC(evt_hv_set_tribe) {
    static NpcTribeInfo sTribe;
    EvtWord* args = event->args;
    NpcEntry* npc = npcNameToPtr_NoAssert((const char*)evtGetValue(event, args[0]));
    NpcTribeInfo* tribe = npcGetTribe((const char*)evtGetValue(event, args[1]));
    (void)isFirstCall;
    if (npc == NULL || tribe == NULL) {
        return EVT_RETURN_DONE;
    }
    sTribe = *tribe;
    sTribe.initialAnim = "S_1";
    sTribe.stayAnim = "S_1";
    sTribe.talkAnim = "T_1";
    npc->tribe = &sTribe;
    npc->width = sTribe.width;
    npc->height = sTribe.height;
    strcpy(npc->stayAnim, sTribe.stayAnim);
    strcpy(npc->talkAnim, sTribe.talkAnim);
    strcpy(npc->currentAnim, sTribe.initialAnim);
    animPoseSetAnim(npc->poseId, npc->currentAnim, TRUE);
    npc->footstepSfxA = sTribe.footstepSfxA;
    npc->footstepSfxB = sTribe.footstepSfxB;
    npc->jumpSfx = sTribe.jumpSfx;
    npc->landSfx = sTribe.landSfx;
    npc->footstepStride = sTribe.footstepStride;
    npc->footstepToggle = TRUE;
    npc->footstepAccum = 0.0f;
    return EVT_RETURN_DONE;
}

/* waits for Mario's walk-in to end: his controls back from it (evt_bero_info_run_road's key_onoff(1)), or
 * BeroEXEC's bit 1 (set last by evt_bero_mario_enter: on the east way in it never came, 0x10000 left set, and the
 * scene waited for good), at most 10 s; logs which */
USER_FUNC(evt_hv_walkin_wait) {
    static int sFrames;
    const s32 exec = bero_get_BeroEXEC();
    const BOOL keys = marioChkKey();
    (void)event;
    if (isFirstCall) {
        sFrames = 0;
    }
    if (!(exec & 1) && !keys && ++sFrames < 600) {
        return EVT_RETURN_BLOCK;
    }
    printf("[pm64] haven: walk-in %s (BeroEXEC 0x%x, %d frames)\n",
           (exec & 1) || keys ? "over" : "not over after 10 s, going on", (unsigned)exec, sFrames);
    fflush(stdout);
    return EVT_RETURN_DONE;
}

/* out: 1 the arrival scene is due (first visit, someone to say it), and the first partner's NPC name */
USER_FUNC(evt_hv_arrival) {
    EvtWord* args = event->args;
    const int due = !(swByteGet(PORT_GSW_PM64_HAVEN_FIRST) & 1);
    (void)isFirstCall;
    setTexts();
    evtSetValue(event, args[0], due);
    evtSetValue(event, args[1], sFirst > 0 ? (EvtWord)sNames[sFirst] : 0);
    if (due) {
        swByteSet(PORT_GSW_PM64_HAVEN_FIRST, swByteGet(PORT_GSW_PM64_HAVEN_FIRST) | 1);
        printf("[pm64] haven: the arrival scene\n");
        fflush(stdout);
    } else {
        printf("[pm64] haven: no arrival scene (seen before on this file)\n");
        fflush(stdout);
    }
    return EVT_RETURN_DONE;
}

/* tests (TTYD_PM64_LOG or not): the arrival scene's last message closed and Mario has the controls again */
USER_FUNC(evt_hv_arrival_over) {
    const char* test = getenv("TTYD_PM64_HAVEN_TEST");
    (void)event;
    (void)isFirstCall;
    printf("[pm64] haven: the arrival scene is over\n");
    if (test != NULL && atoi(test) == 2 && sFirst > 0) {
        /* tests (pm64int_haven_talk): Mario set down beside the first partner, on the ring's inner side (the
           partner faces him), so one step towards him and A talks */
        NpcEntry* npc = npcNameToPtr_NoAssert(sNames[sFirst]);
        MarioWork* mp = marioGetPtr();
        if (npc != NULL && mp != NULL) {
            const float x = npc->position.x + (npc->position.x < 0.0f ? 40.0f : -40.0f);
            mp->position.x = x;
            mp->position.z = npc->position.z;
            mp->position.y = floorAt(x, npc->position.z);
            printf("[pm64] haven test: Mario beside %s (%.0f, %.0f)\n", sNames[sFirst], x, npc->position.z);
        }
    }
    fflush(stdout);
    return EVT_RETURN_DONE;
}

static BeroEntry sBeros[] = {
    {"w_bero", 0, 0, BERO_DIR_AUTO, BERO_POS_AUTO, 0, 0, -1, NULL, -1, NULL, "gor_01", "e_bero", 1, 1, 0, 0},
    {"e_bero", 0, 0, BERO_DIR_AUTO, BERO_POS_AUTO, 0, 0, -1, NULL, -1, NULL, "gor_01", "e_bero", 1, 1, 0, 0},
    {0},
};

/* The arrival scene. Each message takes two presses of A: the first only finishes the typing (msgdrv.c's
 * msgCheckSkip), the second closes it; a scene that got one press a message kept its last window open, and Mario
 * stood still in the way in. The scene waits for Mario's walk-in to end first (evt_hv_walkin_wait), so the
 * walk-in's own key_onoff(1) can't hand Mario the controls under an open message. */
static EVT_BEGIN(hv_arrive_evt)
    WAIT_FRAMES(40)
    CALL(evt_hv_walkin_wait)
    CALL(evt_hv_arrival, LW(0), LW(1))
    IF_INT_EQUAL(LW(0), 1)
        CALL(evt_mario_key_onoff, 0)
        CALL(evt_mario_normalize)
        /* tik_05's own star-ceremony view (mahojin_event): high over the room's front, on the pedestal ring */
        CALL(evt_cam3d_evt_set, 0, 634, 421, 0, 58, -270, 1000, 11)
        WAIT_MS(1000)
        CALL(evt_msg_print, 0, STRING("pc_hv_arrive_0"), 0, 0)
        IF_INT_NOT_EQUAL(LW(1), 0)
            CALL(evt_msg_print, 0, STRING("pc_hv_arrive_1"), 0, LW(1))
            CALL(evt_msg_print, 0, STRING("pc_hv_arrive_2"), 0, LW(1))
        END_IF
        CALL(evt_cam3d_evt_off, 500, 11)
        WAIT_MS(500)
        CALL(evt_mario_key_onoff, 1)
        CALL(evt_hv_arrival_over)
    END_IF
    RETURN
EVT_END()

static EVT_BEGIN(hv_sync_out_evt)
    LOOP(0)
        CALL(evt_hv_sync_out)
        WAIT_FRAMES(1)
    END_LOOP
    RETURN
EVT_END()

static EVT_BEGIN(hv_map_init)
    SET_VALUE(LW(0), PTR(sBeros))
    CALL(evt_bero_get_info)
    CALL_CHILD(evt_bero_info_run)
    CALL(evt_snd_bgmon_f, PSND_FADE_IN | PSND_FADE_OUT, STRING("BGM_STG0_TIK2"), 3000)
    CALL(evt_snd_envon, PSND_FADE_RESTART | PSND_FADE_IN, STRING("ENV_STG0_TIK1"))
    CALL(evt_snd_set_rev_mode, 2)
    CALL(evt_mapobj_trans, 1, STRING("hosi_1"), 0, -5, 0)
    LOOP(0)
        CALL(evt_hv_next, LW(0), LW(1), LW(2), LW(3), LW(4))
        IF_INT_EQUAL(LW(0), 0)
            BREAK_LOOP
        END_IF
        CALL(evt_npc_entry, LW(0), LW(1))
        /* (a townsperson's tribe, as Rowf's: キノピオ, without its KNP_ animations: the models' own S_1 and T_1) */
        CALL(evt_hv_set_tribe, LW(0), STRING("\x83\x4C\x83\x6D\x83\x73\x83\x49"))
        CALL(evt_npc_set_position, LW(0), LW(2), LW(3), LW(4))
        CALL(evt_npc_set_anim, LW(0), STRING("S_1"))
    END_LOOP
    CALL(evt_hv_setup, LW(0))
    CALL(evt_npc_setup, LW(0))
    CALL(evt_hv_poses)
    SPAWN_EVENT(hv_sync_out_evt)
    SPAWN_EVENT(hv_arrive_evt)
    RETURN
EVT_END()

/* --- the plaza's way in: a signboard where the board stood --- */

USER_FUNC(evt_hv_sign_texts) {
    (void)event;
    (void)isFirstCall;
    setTexts();
    return EVT_RETURN_DONE;
}

USER_FUNC(evt_hv_go) {
    (void)event;
    (void)isFirstCall;
    printf("[pm64] haven: going down from the plaza\n");
    fflush(stdout);
    marioStSystemLevel(0); /* (a port warp: no raised system level carried into the next room) */
    seqSetSeq(SEQ_MAP_CHANGE, HAVEN_MAP, ARRIVE_BERO);
    return EVT_RETURN_DONE;
}

static EVT_BEGIN(sign_read)
    CALL(evt_npc_stop_for_event)
    CALL(evt_mario_key_onoff, 0)
    CALL(evt_mario_normalize)
    CALL(evt_hv_sign_texts)
    CALL(evt_msg_print, 0, STRING("pc_hv_sign_ask"), 0, 0)
    CALL(evt_msg_select, 0, STRING("pc_hv_sign_rows"))
    CALL(evt_msg_continue)
    IF_INT_EQUAL(LW(0), 0)
        CALL(evt_hv_go)
        RETURN
    END_IF
    CALL(evt_mario_key_onoff, 1)
    CALL(evt_npc_start_for_event)
    RETURN
EVT_END()

static EVT_BEGIN(sign_spawn)
    CALL(evt_mobj_signboard, STRING(SIGN), 270, 0, 405, PTR(sign_read), 0)
    RETURN
EVT_END()

static int sSignAsked;

static void frameHook(void) {
    static int sTestAsked;
    if (gp == NULL) {
        return;
    }
    if (!sTestAsked && seqGetSeq() == SEQ_GAME && !seqCheckSeq() && getenv("TTYD_PM64_HAVEN_TEST") != NULL &&
        portPm64HavenOn() && marioStGetSystemLevel() == 0) {
        /* tests: straight down to the room once a game runs */
        sTestAsked = 1;
        marioStSystemLevel(0); /* (a port warp: no raised system level carried into the next room) */
        seqSetSeq(SEQ_MAP_CHANGE, HAVEN_MAP, ARRIVE_BERO);
        return;
    }
    if (seqGetSeq() != SEQ_GAME || gp->inBattle || strcmp(gp->currentMapName, "gor_01") != 0) {
        if (seqGetSeq() != SEQ_GAME || strcmp(gp->currentMapName, "gor_01") != 0) {
            sSignAsked = 0;
        }
        return;
    }
    if (sSignAsked || seqCheckSeq() || !portPm64HavenOn() || mobjNameToPtrNoAssert(SIGN) != NULL) {
        return;
    }
    evtEntry(sign_spawn, 10, 0);
    sSignAsked = 1;
}

/* (each map load starts the partners' list again) */
static void mapStart(void) {
    sSpawnNext = 0;
    sFirst = 0;
    memset(sNames, 0, sizeof(sNames));
}

static EVT_BEGIN(hv_map_init_wrap)
    CALL(evt_hv_sign_texts)
    CALL_CHILD(hv_map_init)
    RETURN
EVT_END()

USER_FUNC(evt_hv_map_start) {
    (void)event;
    (void)isFirstCall;
    mapStart();
    return EVT_RETURN_DONE;
}

static EVT_BEGIN(hv_init)
    CALL(evt_hv_map_start)
    CALL_CHILD(hv_map_init_wrap)
    RETURN
EVT_END()

void portPm64HavenInit(void) {
    portModsAddHostMap(HAVEN_MAP, hv_init, "tik_05");
    portModHostAddHook(1, kSlot_marioStMain, (void*)frameHook);
}
