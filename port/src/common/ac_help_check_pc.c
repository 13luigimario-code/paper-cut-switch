/* The action-command help line against the command that runs (btlevtcmd_StartAC calls portAcHelpCheck):
 * a move's help text names one kind of input (press A in time, hold A, the stick left, mash A, the buttons in
 * order, ...) and the command its script set up must be that kind. A playtest found Pixl moves whose text named
 * one command while another ran; tools/port/ac_help_lint.py checks the sources, this checks what a battle shows.
 *
 * Logged (always: it is a bug, and the move sweep rows log_must_not it):
 *   [achelp] MISMATCH <weapon>: help '<tag>' (<kind>) over command <id> (<kind>)
 *   (with the move's own help named when the one shown is another move's: a help left over)
 * With TTYD_AC_LOG every checked start is logged too ([achelp] ok ...). */
#include "battle/battle.h"
#include "battle/battle_ac.h"
#include "battle/battle_database_common.h"
#include "battle/battle_seq_command.h"
#include "battle/battle_unit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int gPortAcSetupId = -1; /* the command btlevtcmd_SetupAC set up last (ac_table.c's id) */

/* the kind of input command id asks for, from its parameters (the AcSetParamAll and AcSetFlag before it) */
static const char* acKind(const BattleWork* wp, int id) {
    const s32 p0 = wp->actionCommands.params[0];
    switch (id) {
        case 1:
        case 11:
            return "timing_a";
        case 3:
            return "left_lights";
        case 19:
            return "left_gauge";
        case 10:
            return "buttons";
        case 7:
        case 8:
            return "aim";
        case 18:
            return wp->actionCommands.params[4] == 0 ? "signal_a" : "signal";
        case 15:
            return p0 == 0 ? "press_lr" : p0 == 1 ? "press_a" : p0 == 2 ? "hold_a" : p0 == 3 ? "hold_r" : "power_gauge";
        case 5:
        case 6:
            if (p0 == 0 || p0 == 1) {
                return (wp->actionCommands.acFlags & 0x20) ? "fill_a" : "mash_a";
            }
            switch (p0) {
                case 2: return "mash_b";
                case 4: return "mash_y";
                case 5: return "mash_r";
                case 7: return "release_left";
                case 11: return "mash_ab";
                case 14: return "mash_leftright";
                case 15: return "mash_lr";
                default: return "repeatedly";
            }
        case 12: return "ac12";
        case 14: return "ac14";
        case 17: return "ac17";
        case 20: return "ac20";
        case 21: return "ac21";
        default: return "other";
    }
}

/* the kinds each help text is about ("a|b": either); NULL: a text this check doesn't know (not checked) */
static const char* const kHelp[][2] = {
    /* the SPM Pixls' (pixl_battle_pc.c kAcHelp) */
    {"pixl_ac_press", "timing_a"},
    {"pixl_ac_signal_a", "signal_a|timing_a"},
    {"pixl_ac_hold_a", "hold_a"},
    {"pixl_ac_hold_r", "hold_r"},
    {"pixl_ac_left_gauge", "left_gauge"},
    {"pixl_ac_left_lights", "left_lights"},
    {"pixl_ac_mash_a", "mash_a"},
    {"pixl_ac_buttons", "buttons"},
    {"pixl_ac_signal", "signal"},
    {"pixl_ac_aim", "aim"},
    {"pixl_ac_fill", "fill_a"},
    /* the game's, as its own moves with them run (the PM64 partners borrow them) */
    {"msg_ac_zutsuki", "timing_a"},
    {"msg_ac_jump", "timing_a"},
    {"msg_ac_k_jump", "timing_a"},
    {"msg_ac_j_jump", "timing_a"},
    {"msg_ac_meromero_kiss", "timing_a"},
    {"msg_ac_fire_naguri", "timing_a"},
    {"msg_ac_hammer", "left_gauge|left_lights"},
    {"msg_ac_koura_shubibin", "left_gauge"},
    {"msg_ac_kaiten_hammer", "left_lights"},
    {"msg_ac_ultra_hammer", "left_lights"},
    {"msg_ac_ultra_jishin_hammer", "left_lights"},
    {"msg_ac_hammer_nageru", "left_lights"},
    {"msg_ac_bakuhatsu", "hold_a"},
    {"msg_ac_super_bakuhatsu", "mash_a"},
    {"msg_ac_mahou_no_kona", "buttons"},
    {"msg_ac_kagegakure", "buttons"},
    {"msg_ac_tatsumaki_jump", "buttons|timing_a"},
    {"msg_ac_kagenuke", "signal"},
    {"msg_ac_kumogakure", "signal"},
    {"msg_ac_bom_counter", "signal_a|timing_a"}, /* (the A lit as the light: Water Block) */
    {"msg_ac_body_press", "aim"},
    {"msg_ac_jigen_bakudan", "aim"},
    {"msg_ac_chuchurina_kiss", "mash_ab"},
    {"msg_ac_binta", "mash_leftright"},
    {"msg_ac_tsuranuki_koura", "release_left"},
    {"msg_ac_madowaseru", "fill_a"},
    {"msg_ac_heart_catch", "press_a"},
    {"msg_ac_hip_drop", "mash_r"},
    {"msg_ac_nomikomi", "hold_r"},
    {"msg_ac_taigun_yoshi", "mash_lr"},
    {"msg_ac_wonder_egg", "ac20"},
    {"msg_ac_breath", "ac14"},
    {"msg_ac_sexy_kiss", "ac17"},
    {"msg_ac_monoshiri", "ac21"},
    {"msg_ac_koura_no_mamori", "ac12"},
};

static const char* helpKinds(const char* tag) {
    size_t i;
    for (i = 0; tag != NULL && i < sizeof(kHelp) / sizeof(kHelp[0]); i++) {
        if (strcmp(kHelp[i][0], tag) == 0) {
            return kHelp[i][1];
        }
    }
    return NULL;
}

static int kindIn(const char* kind, const char* kinds) {
    const size_t n = strlen(kind);
    const char* p = kinds;
    while (p != NULL && *p != '\0') {
        const char* bar = strchr(p, '|');
        const size_t len = bar != NULL ? (size_t)(bar - p) : strlen(p);
        if (len == n && strncmp(p, kind, n) == 0) {
            return 1;
        }
        p = bar != NULL ? bar + 1 : NULL;
    }
    return 0;
}

/* (each problem once per weapon and command: a sweep runs a move many times) */
static int seenOnce(const void* weapon, int id) {
    static struct {
        const void* w;
        int id;
    } sSeen[64];
    static int sCount;
    int i;
    for (i = 0; i < sCount; i++) {
        if (sSeen[i].w == weapon && sSeen[i].id == id) {
            return 1;
        }
    }
    if (sCount < 64) {
        sSeen[sCount].w = weapon;
        sSeen[sCount].id = id;
        sCount++;
    }
    return 0;
}

void portAcHelpCheck(BattleWork* wp);
void portAcHelpCheck(BattleWork* wp) {
    static int sLog = -1;
    const BattleWeapon* w;
    const char* shown;
    const char* kinds;
    const char* kind;
    const char* name;
    if (sLog < 0) {
        sLog = getenv("TTYD_AC_LOG") != NULL;
    }
    if (wp == NULL || gPortAcSetupId < 0) {
        return;
    }
    w = BattleGetSelectWeapon(wp);
    shown = wp->acHelpMsg;
    kind = acKind(wp, gPortAcSetupId);
    name = w != NULL && w->name != NULL ? w->name : "?";
    kinds = helpKinds(shown);
    if (kinds == NULL) {
        return; /* (a text this doesn't know: running away's, an item's, ...) */
    }
    if (!kindIn(kind, kinds)) {
        if (!seenOnce(w, gPortAcSetupId)) {
            /* (the selected move's own text, when it isn't the one shown: a help left from another move) */
            printf("[achelp] MISMATCH %s: help '%s' (%s) over command %d (%s)%s%s%s\n", name, shown, kinds,
                   gPortAcSetupId, kind, w != NULL && w->acHelpMsg != NULL && strcmp(w->acHelpMsg, shown) != 0
                                             ? "; the move's own help is '" : "",
                   w != NULL && w->acHelpMsg != NULL && strcmp(w->acHelpMsg, shown) != 0 ? w->acHelpMsg : "",
                   w != NULL && w->acHelpMsg != NULL && strcmp(w->acHelpMsg, shown) != 0 ? "'" : "");
            fflush(stdout);
        }
    } else if (sLog) {
        printf("[achelp] ok %s: help '%s' over command %d (%s)\n", name, shown, gPortAcSetupId, kind);
        fflush(stdout);
    }
}
