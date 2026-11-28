/* The Pit of 1000's depth and rules (docs/PIT_OF_1000.md): how much stronger its enemies are past the Pit of 100
 * Trials' ceiling, the rule layer each hundredth floor adds, and the card that shows a new one.
 *
 * Every rule is one of the game's or Paper Cut's own, applied in memory for the run only (never the settings):
 *   - the challenge rules (port/src/common/challenge_pc.c) through portChallengeOverride: no items in battle,
 *     Superguards only, no guarding, harder attack commands;
 *   - the mode scaling (portDifficultyOverride, as the endless Glitz Pit's): double damage, double HP;
 *   - starting statuses at a battle's first act, as Master Quest's "start=" gives them (master_quest_aurora.c):
 *     enemies charged, hardened (defense up) or fast, Mario and his partner poisoned.
 * The card is drawn in the game's window and font, over the floor's room before its battle, and goes on with A (a
 * controller or the keyboard), a click or a tap; the floor's script waits for it with the field's controls off. */
#include "pit1000_internal.h"
#include "port/gameplus.h"
#include "port/text_scale.h"
#include "port/hook_list.h"
#include "port/menu_buttons.h"
#include "port/menu_tap.h"
#include "port/mod_host.h"
#include "port/platform.h"
#include "port/replay.h"
#include "port/tr.h"
#include "port/ui_kit.h"
#include "battle/battle.h"
#include "battle/battle_status_effect.h"
#include "battle/battle_unit.h"
#include "driver/camdrv.h"
#include "driver/dispdrv.h"
#include "driver/windowdrv.h"
#include "manager/fontmgr.h"
#include "system.h"

#include <dolphin/mtx.h>
#include <dolphin/pad.h>
#include <stdio.h>
#include <stdlib.h>

/* gameplus_pc.c: a mode's own enemy scaling, in memory only (0, 0: the player's difficulty) */
void portDifficultyOverride(int hpPercent, int attackPercent);

/* --- the rules, in the order they join (floor 100 the first, 1000 the tenth) --- */

enum {
    RULE_CHARGED,       /* every enemy starts charged */
    RULE_NO_ITEMS,      /* challenge_no_battle_items */
    RULE_POISON,        /* Mario and the partner start poisoned */
    RULE_DOUBLE_DAMAGE, /* the enemies' attack x2 */
    RULE_HARDENED,      /* every enemy starts with its defense up */
    RULE_SUPERGUARD,    /* challenge_guard 1 */
    RULE_COMMANDS,      /* challenge_commands 1 */
    RULE_DOUBLE_HP,     /* the enemies' HP x2 */
    RULE_NO_GUARD,      /* challenge_guard 2 */
    RULE_FAST,          /* every enemy starts fast */
};

static const struct {
    const char* name;
    const char* about;
} kRules[PIT1000_RULES] = {
    {"Charged enemies", "Every enemy starts each battle charged: its first attack hits 2 harder."},
    {"No battle items", "The Items command can't be chosen in a battle."},
    {"Poisoned field", "Mario and his partner start each battle poisoned: 1 damage a turn for 3 turns."},
    {"Double damage", "The enemies' attacks do twice the damage."},
    {"Hardened enemies", "Every enemy starts each battle with 1 more defense."},
    {"Superguard or nothing", "A Guard does nothing: only a Superguard stops a hit."},
    {"Tight attack commands", "Attack commands' timing as with two Unsimplifiers."},
    {"Double enemy HP", "Every enemy has twice its HP."},
    {"No guarding", "Neither a Guard nor a Superguard stops a hit."},
    {"Fast enemies", "Every enemy acts twice in its first turn."},
};

int portPit1000RulesAt(int floor) {
    const int n = floor / 100;
    return n < 0 ? 0 : n > PIT1000_RULES ? PIT1000_RULES : n;
}

const char* portPit1000RuleName(int i) {
    return i >= 0 && i < PIT1000_RULES ? kRules[i].name : "";
}

const char* portPit1000RuleAbout(int i) {
    return i >= 0 && i < PIT1000_RULES ? kRules[i].about : "";
}

/* --- the depth --- */

/* Floors 1-99 are the Pit's own (0, 0: the player's difficulty, as the Pit of 100 Trials). From floor 100 on, each
 * ten floors past it add a tenth to the enemies' HP and a twentieth to their attack (floor 1000: 10x and 5.5x), up to
 * the stat caps' ceilings as level sync's (Original 4x and 2.5x, Doubled 8x and 4x, Up to 999 none: a Mario that
 * keeps growing meets enemies that do). A set from an earlier chapter is raised to the depth too: 40% more HP and 30%
 * more attack for each chapter before the Pit's deepest sets (chapter 9), so a Goomba past floor 100 is no pushover.
 * The rules double either after that. */
void pit1000ScaleFor(int floor, int chapter, int* hpPercent, int* attackPercent) {
    const int rules = portPit1000RulesAt(floor);
    const int scale = portStatCapScale();
    const int c = chapter < 0 ? 0 : chapter > 9 ? 9 : chapter;
    const int d = (floor - 100) / 10;
    int hp, attack;
    if (floor < 100) {
        *hpPercent = *attackPercent = 0;
        return;
    }
    hp = 100 + 10 * d;
    attack = 100 + 5 * d;
    if (scale > 0) {
        hp = hp > 400 * scale ? 400 * scale : hp;
        attack = attack > 100 + 150 * scale ? 100 + 150 * scale : attack;
    }
    hp = hp * (100 + 40 * (9 - c)) / 100;
    attack = attack * (100 + 30 * (9 - c)) / 100;
    if (rules > RULE_DOUBLE_HP) {
        hp *= 2;
    }
    if (rules > RULE_DOUBLE_DAMAGE) {
        attack *= 2;
    }
    *hpPercent = hp;
    *attackPercent = attack;
}

void pit1000RulesApply(int floor, int chapter) {
    const int n = portPit1000RulesAt(floor);
    int hp = 0, attack = 0;
    pit1000ScaleFor(floor, chapter, &hp, &attack);
    portDifficultyOverride(hp, attack);
    portChallengeOverride("challenge_no_battle_items", n > RULE_NO_ITEMS ? 1 : -1);
    portChallengeOverride("challenge_guard", n > RULE_NO_GUARD ? 2 : n > RULE_SUPERGUARD ? 1 : -1);
    portChallengeOverride("challenge_commands", n > RULE_COMMANDS ? 1 : -1);
}

void pit1000RulesClear(void) {
    portDifficultyOverride(0, 0);
    portChallengeOverride("challenge_no_battle_items", -1);
    portChallengeOverride("challenge_guard", -1);
    portChallengeOverride("challenge_commands", -1);
}

/* --- the starting statuses --- */

static int sArmed; /* the floor's battle is starting: its statuses at its first act */

void pit1000RulesArm(void) {
    sArmed = portPit1000Active() && portPit1000RulesAt(portPit1000Floor()) > 0;
}

static int marioSide(const BattleUnit* unit) {
    return unit->alliance == 0 && (unit->currentKind == UNIT_MARIO ||
                                   (unit->currentKind >= TYPE_PARTNER_MIN && unit->currentKind < TYPE_PARTNER_MAX));
}

/* btlseqFirstAct(wp), before, once a fight: the rules' statuses */
static int firstActPre(BattleWork** wpp) {
    BattleWork* wp = *wpp;
    int n, i, enemies = 0, ours = 0;
    if (!sArmed || wp == NULL) {
        return 0;
    }
    sArmed = 0;
    if (!portPit1000Active()) {
        return 0;
    }
    n = portPit1000RulesAt(portPit1000Floor());
    for (i = 0; i < BATTLE_UNIT_MAX; i++) {
        BattleUnit* unit = wp->units[i];
        if (unit == NULL) {
            continue;
        }
        if (unit->alliance == 1) {
            if (n > RULE_CHARGED) {
                BtlUnit_SetStatus(unit, STATUS_CHARGE, 1, 2);
            }
            if (n > RULE_HARDENED) {
                BtlUnit_SetStatus(unit, STATUS_DEFENSE_UP, 9, 1);
            }
            if (n > RULE_FAST) {
                BtlUnit_SetStatus(unit, STATUS_FAST, 1, 0);
            }
            enemies++;
        } else if (marioSide(unit) && n > RULE_POISON) {
            BtlUnit_SetStatus(unit, STATUS_POISON, 3, 1);
            ours++;
        }
    }
    printf("[pit1000] floor %d: %d rules at the battle's start (%d enemies, %d of Mario's side)\n", portPit1000Floor(),
           n, enemies, ours);
    fflush(stdout);
    return 0;
}

#define PORT_HOOK(index, name) static const int kSlot_##name = index;
PORT_HOOK_LIST
#undef PORT_HOOK

void pit1000RulesInit(void) {
    portModHostAddHook(0, kSlot_btlseqFirstAct, (void*)firstActPre);
}

/* --- the card --- */

#define CARD_W 520.0f
#define CARD_Y0 170.0f
/* (Large text and a phone's floor, port/include/port/text_scale.h: every line and step of the card, and its height,
   grow by K, to 1.26, where ten rules' card still ends on the screen) */
#define K portUiGameScaleK(0.65f, 0.82f)

static int sUp, sFloor, sFrames;
static int sAutoClose = -2; /* tests: $TTYD_PIT1000_CARD frames before the card goes on by itself (-1 never) */
static float sCardH = 300.0f; /* as last drawn (the pointer's hit test) */
static PortUiOpen sCardUi;    /* the window opening and closing as the game's, its contents with it (port/ui_kit.h) */

static float fitScale(float width, float room, float want) {
    return width * want > room && width > 0.0f ? room / width : want;
}

int pit1000CardOpen(int floor) {
    const int n = portPit1000RulesAt(floor);
    if (floor % 100 != 0 || n < 1) {
        return 0;
    }
    sUp = 1;
    sFloor = floor;
    sFrames = 0;
    printf("[pit1000] floor %d: a new rule: %s (%d in play)\n", floor, kRules[n - 1].name, n);
    fflush(stdout);
    return 1;
}

int pit1000CardUp(void) {
    return sUp;
}

void pit1000CardClose(void) {
    sUp = 0;
}

static u8 sCardA = 0xFF; /* (the card's contents' alpha: they fade in and out with its window) */

static void drawLine(const char* text, float y, float scale, GXColor color) {
    const float s = fitScale((float)FontGetMessageWidth(text), CARD_W - 40.0f, scale);
    color.a = 0xFF; /* (the alpha once: FontDrawStart_alpha scales it) */
    FontDrawStart_alpha(sCardA);
    FontDrawColor(color);
    FontDrawScale(s);
    FontDrawString(-(float)FontGetMessageWidth(text) * s * 0.5f, y, text);
}

static void cardDisp(CameraId cam, void* param) {
    const int n = portPit1000RulesAt(sFloor);
    const int rows = (n + 1) / 2;
    const float x0 = -CARD_W / 2, y0 = CARD_Y0;
    const float h = (214.0f + 22.0f * (float)rows) * K;
    char line[96];
    float y;
    int i;
    /* the game's font takes random numbers per letter: the random state as it was (as the draft's) */
    const u32 seed = portRandState();
    (void)cam;
    (void)param;
    if (sUp) {
        sCardH = h;
    }
    sCardUi.sound = 1;
    /* (closed: the card fades out where it stood with its floor's rules on it) */
    sCardA = (u8)(255.0f * portUiDialogFade(&sCardUi, sUp, x0, y0, CARD_W, h, 0));
    if (sCardA == 0) {
        portRandSetState(seed);
        return;
    }
    snprintf(line, sizeof(line), portTrGame("Floor %d"), sFloor);
    drawLine(line, y0 - 12.0f * K, 1.0f * K, (GXColor){0x00, 0x00, 0x00, 0xFF});
    drawLine(portTrGame("A new rule joins the Pit:"), y0 - 46.0f * K, 0.75f * K, (GXColor){0x40, 0x40, 0x40, 0xFF});
    drawLine(portTrGame(kRules[n - 1].name), y0 - 72.0f * K, 0.9f * K, (GXColor){0xD0, 0x20, 0x20, 0xFF});
    drawLine(portTrGame(kRules[n - 1].about), y0 - 100.0f * K, 0.65f * K, (GXColor){0x30, 0x30, 0x30, 0xFF});
    snprintf(line, sizeof(line), portTrGame("Rules in play: %d of %d"), n, PIT1000_RULES);
    drawLine(line, y0 - 132.0f * K, 0.65f * K, (GXColor){0x40, 0x40, 0x40, 0xFF});
    y = y0 - 156.0f * K;
    for (i = 0; i < n; i++) {
        const char* name = portTrGame(kRules[i].name);
        const float colX = (i % 2 == 0 ? -CARD_W / 4 : CARD_W / 4);
        const float s = fitScale((float)FontGetMessageWidth(name), CARD_W / 2 - 24.0f, 0.6f * K);
        FontDrawStart_alpha(sCardA);
        FontDrawColor(i == n - 1 ? (GXColor){0xD0, 0x20, 0x20, 0xFF} : (GXColor){0x30, 0x30, 0x30, 0xFF});
        FontDrawScale(s);
        FontDrawString(colX - (float)FontGetMessageWidth(name) * s * 0.5f, y - 22.0f * K * (float)(i / 2), name);
    }
    drawLine(portTrGame("Go on"), y0 - h + 34.0f * K, 0.75f * K, (GXColor){0x20, 0x60, 0xC0, 0xFF});
    portRandSetState(seed);
}

void pit1000CardFrame(void) {
    u32 trg;
    float gx, gy;
    if (!sUp) {
        if (sCardUi.live || sCardUi.closing) {
            dispEntry(CAMERA_2D, 900.0f, 1, cardDisp, NULL); /* (closing: its rules fade out with it) */
        }
        return;
    }
    if (sAutoClose == -2) {
        const char* e = getenv("TTYD_PIT1000_CARD");
        sAutoClose = e != NULL && *e ? atoi(e) : -1;
    }
    sFrames++;
    if (sAutoClose >= 0 && sFrames >= sAutoClose) {
        sUp = 0;
        printf("[pit1000] floor %d: the card closed (test)\n", sFloor);
        fflush(stdout);
        dispEntry(CAMERA_2D, 900.0f, 1, cardDisp, NULL); /* (its close starts this frame: no gap for the kit) */
        return;
    }
    if (sFrames > 20) { /* (a press still held from before isn't taken) */
        trg = portMenuButtons(0, keyGetButtonTrg(0)); /* (the controller's own confirm: menu_buttons.h) */
        /* the mouse's click or a finger's tap on the card (none in a replay: a pointer isn't recorded) */
        if ((trg & (PAD_BUTTON_A | PAD_BUTTON_B)) ||
            (!portReplayActive() && portMenuPoint(&gx, &gy) == 1 && gy <= CARD_Y0 && gy >= CARD_Y0 - sCardH &&
             gx >= -CARD_W / 2 && gx <= CARD_W / 2)) {
            portUiSfx(PORT_UI_SFX_OK);
            sUp = 0;
            printf("[pit1000] floor %d: the card closed\n", sFloor);
            fflush(stdout);
            dispEntry(CAMERA_2D, 900.0f, 1, cardDisp, NULL); /* (its close starts this frame: no gap for the kit) */
            return;
        }
    }
    dispEntry(CAMERA_2D, 900.0f, 1, cardDisp, NULL);
}
