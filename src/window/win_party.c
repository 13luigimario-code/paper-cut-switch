// Pause menu: the partner window (choose a partner, partner stats and moves).
#ifdef TARGET_PC
/* the Start menu's statics in a block of their own, the second screen's menu's while it runs (port/companion_section.h) */
#define PORT_SECTION_MENU
#include "port/companion_section.h"
#endif
#include "port_hook.h"
#include "version.h"
#include "pc_call.h"
#include "win/win_main.h"
#include "win/win_party.h"
#include "battle/battle_database_common.h"
#include "driver/animdrv.h"
#include "mario/mario.h"
#include "mario/mario_party.h"
#include "mario/mario_pouch.h"
#include "pmario_sound.h"
#include "data/item_data.h"
#include "driver/msgdrv.h"
#include "manager/fontmgr.h"
#include "mario/mariost.h"
#include "sdk/texPalette.h"
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include "icon_ids.h"
#include "unit/party/unit_party_christine.h"
#include "unit/party/unit_party_nokotarou.h"
#include "unit/party/unit_party_clauda.h"
#include "unit/party/unit_party_yoshi.h"
#include "unit/party/unit_party_vivian.h"
#include "unit/party/unit_party_sanders.h"
#include "unit/party/unit_party_chuchurina.h"
#include "win/win_mario.h"
#include "win/win_root.h"
#include "libc_decls.h"
#include <dolphin/pad.h>
#include <demo/DEMOPad.h>
#ifdef PORT_MODS
#include "port/hooks/src_window_win_party.h"
#endif
#ifdef TARGET_PC
#include "port/menu_tap.h"
#include "port/pm64.h"
#include "port/spm.h"
#include "port/tr.h"
#include <stdio.h>
#include "port/legend_rank.h"
/* Play as a partner (Goombella, Yoshi, Vivian): Mario takes her partner slot, so her figure here is Mario's
 * (luigi_pc.c npcSwap: her menu model drawn as him), its stand-in released with it (port/include/port/luigi.h) */
#include "port/luigi.h"
#define animPoseDrawMtx portLuigiDrawMtx
#define animPoseRelease portLuigiRelease
/* Legend rank (port/include/port/legend_rank.h): the partner's Legend move as a fifth row, the rows a little
 * closer so the five fit the box (a Paper Mario 64 partner in its place has none) */
/* (a Pixl in its place: its own moves, port/spm.h) */
#define WAZA_AT(dt, i) ((i) >= 4 ? portLegendWeapon((dt)->partyId) : portSpmPixlMenuWeapon((dt)->partyId, (i), (dt)->waza[(i)]))
/* (20 for five: at 22 Bonk Parade sat on the box's bottom edge) */
#define WAZA_ROW_H(wp) ((wp)->party.wazaCount > 4 ? 20.0f : 26.0f)
#define WAZA_LEGEND(dt) \
    (portLegendRank((dt)->partyId) && portPm64PartnerOn((dt)->partyId) == 0 && portSpmPixlMenuName((dt)->partyId) == NULL)
#else
#define WAZA_AT(dt, i) ((dt)->waza[(i)])
#define WAZA_ROW_H(wp) 26.0f
#define WAZA_LEGEND(dt) 0
#endif

/**
 * The four battle moves the party menu lists for each partner, used by party_list below:
 * Goombella, Koops, Flurrie, Yoshi, Vivian, Bobbery and Ms. Mowz.
 */
BattleWeapon* chri_waza[4] = {
    &partyWeapon_ChristineNormalAttack,
    &partyWeapon_ChristineMonosiri,
    &partyWeapon_ChristineRenzokuAttack,
    &partyWeapon_ChristineKiss,
};
BattleWeapon* noko_waza[4] = {
    &partyWeapon_NokotarouKouraAttack,
    &partyWeapon_NokotarouSyubibinKoura,
    &partyWeapon_NokotarouKouraGuard,
    &partyWeapon_NokotarouTsuranukiKoura,
};
BattleWeapon* cloud_waza[4] = {
    &partyWeapon_ClaudaNormalAttack,
    &partyWeapon_ClaudaBreathAttack,
    &partyWeapon_ClaudaPredationAttack,
    &partyWeapon_ClaudaKumogakureAttack,
};
BattleWeapon* yoshi_waza[4] = {
    &partyWeapon_YoshiNormalAttack,
    &partyWeapon_YoshiNomikomi_Shot,
    &partyWeapon_YoshiEggAttack_Minimini,
    &partyWeapon_YoshiCallGuard,
};
BattleWeapon* vivi_waza[4] = {
    &partyWeapon_VivianNormalAttack,
    &partyWeapon_VivianShadowGuard,
    &partyWeapon_VivianMagicalPowder,
    &partyWeapon_VivianCharmKissAttack,
};
BattleWeapon* sand_waza[4] = {
    &partyWeapon_SandersNormalAttack,
    &partyWeapon_SandersTimeBombSet,
    &partyWeapon_SandersCounterSet,
    &partyWeapon_SandersSuperBombAttack,
};
BattleWeapon* chu_waza[4] = {
    &partyWeapon_ChuchurinaNormalAttackLeft,
    &partyWeapon_ChuchurinaItemSteal,
    &partyWeapon_ChuchurinaMadowaseAttack,
    &partyWeapon_ChuchurinaKiss,
};

/**
 * The seven partners in Party screen order (Goombella, Koops, Flurrie, Yoshi, Vivian, Bobbery, Ms. Mowz):
 * partner id, name icon and name, help text, menu model, its poses and move list.
 * The Party screen's setup and drawing read it; Yoshi's name icon is switched to match his colour.
 */
WindowPartyDt winPartyDt[7] = {
    {1, ICON_155, "name_party0", "msg_menu_party_kuri", "EFF_m_kuriko", "W_1", "d_mario", "R_2", chri_waza},
    {2, ICON_156, "name_party1", "msg_menu_party_noko", "EFF_m_noko", "W_1", "d_mario", "R_3", noko_waza},
    {5, ICON_15F, "name_party4", "msg_menu_party_cloud", "EFF_m_cloud", "W_1", "d_mario", "R_4", cloud_waza},
    {4, ICON_158, "name_party3", "msg_menu_party_yoshi", "EFF_m_yoshi", "W_1", "d_mario", "R_5", yoshi_waza},
    {6, ICON_160, "name_party5", "msg_menu_party_vivi", "c_vivian", "PTR_S_1", "d_mario", "R_12", vivi_waza},
    {3, ICON_157, "name_party2", "msg_menu_party_bom", "EFF_m_bomb", "W_1", "d_mario", "R_13", sand_waza},
    {7, ICON_161, "name_party6", "msg_menu_party_chu", "EFF_m_chu", "W_1", "d_mario", "R_14", chu_waza},
};

#ifdef TARGET_PC
/* The partner lookups below looped to 8 over these 7 entries. When the cursor's partner isn't in the table (no
   partner listed, count 0) the console read winPartyDt[7].partyId: the next .data object, a switch jump table
   (0x801667F0 on US; code addresses on JP and EU too), never a partner id, so nothing matched and dtIdx kept its
   value. Stopping at 7 does the same without reading past the table. */
#define WIN_PARTY_DT_SCAN 7
#else
#define WIN_PARTY_DT_SCAN 8
#endif

/**
 * Sets up the Party window when the pause menu opens:
 * loads a model for every partner who has joined and is not away (Yoshi in his color;
 * 8-bit models in Mario's 8-bit form), puts the cursor on the current partner,
 * counts their moves (rank + 2) and picks Yoshi's icon for his color.
 */
void PORT_HOOKABLE(winPartyInit)(WindowWork* wp) {
    PouchData* pouch;
    s32 i;
    s32 j;
    const char* poseName;
    const char* animName;

    pouch = pouchGetPtr();
    wp->party.count = 0;
    for (i = 0; i < 7; i++) {
        for (j = 0; j < 8; j++) {
            if (j == winPartyDt[i].partyId && (pouch->partyData[j].flags & POUCH_PARTY_FLAG_JOINED) &&
                !(pouch->partyData[j].flags & POUCH_PARTY_FLAG_AWAY)) {
                if (wp->flags & WIN_FLAG_8BIT_MARIO) {
                    poseName = winPartyDt[i].poseName2;
                    switch (pouchGetPartyColor(4)) {
                        case 0:
                            animName = "R_5";
                            break;
                        case 1:
                            animName = "R_6";
                            break;
                        case 2:
                            animName = "R_7";
                            break;
                        case 3:
                            animName = "R_8";
                            break;
                        case 4:
                            animName = "R_9";
                            break;
                        case 5:
                            animName = "R_10";
                            break;
                        case 6:
                        default:
                            animName = "R_11";
                            break;
                    }
                } else if (j == 4) {
                    switch (pouchGetPartyColor(4)) {
                        case 0:
                            poseName = "EFF_m_yoshi";
                            break;
                        case 1:
                            poseName = "EFF_m_yoshi2";
                            break;
                        case 2:
                            poseName = "EFF_m_yoshi3";
                            break;
                        case 3:
                            poseName = "EFF_m_yoshi4";
                            break;
                        case 4:
                            poseName = "EFF_m_yoshi5";
                            break;
                        case 5:
                            poseName = "EFF_m_yoshi6";
                            break;
                        case 6:
                        default:
                            poseName = "EFF_m_yoshi7";
                            break;
                    }
                    animName = "W_1";
                } else {
                    poseName = winPartyDt[i].poseName;
                    animName = winPartyDt[i].animName;
                }
                wp->party.poseIds[wp->party.count] = animPoseEntry(poseName, 0);
                animPoseSetAnim(wp->party.poseIds[wp->party.count], animName, 1);
                animPoseSetMaterialFlagOn(wp->party.poseIds[wp->party.count], ANIM_MATERIAL_FLAG_NO_BLEND | ANIM_MATERIAL_FLAG_NO_BLEND2);
                wp->party.partyIds[wp->party.count] = j;
#ifdef TARGET_PC
                portSpmPixlMenuOpen(wp->party.poseIds[wp->party.count], j); /* (a Pixl in its place: port/spm.h) */
#endif
                wp->party.count++;
            }
        }
    }

    wp->party.cursor = 0;
    for (i = 0; i < wp->party.count; i++) {
        s32 party;
        party = !marioBgmodeChk() ? marioGetParty() : marioGetPtr()->prevPartyMemberId[0];
        if (party == wp->party.partyIds[i]) {
            wp->party.cursor = i;
            break;
        }
    }

    for (i = 0; i < WIN_PARTY_DT_SCAN; i++) {
        if (wp->party.partyIds[wp->party.cursor] == winPartyDt[i].partyId) {
            wp->party.dtIdx = i;
            break;
        }
    }

    wp->party.openCursor = wp->party.cursor;
    wp->party.angle = wp->party.angleTarget = 360.0f / wp->party.count * wp->party.cursor;
    wp->party.mode = 0;
    wp->party.wazaCount = pouchGetPartyAttackLv(winPartyDt[wp->party.dtIdx].partyId) + 2 + WAZA_LEGEND(&winPartyDt[wp->party.dtIdx]);
    switch (pouchGetPartyColor(4)) {
        case 0:
            winPartyDt[3].nameMsgId = ICON_158;
            break;
        case 1:
            winPartyDt[3].nameMsgId = ICON_159;
            break;
        case 2:
            winPartyDt[3].nameMsgId = ICON_15A;
            break;
        case 3:
            winPartyDt[3].nameMsgId = ICON_15B;
            break;
        case 4:
            winPartyDt[3].nameMsgId = ICON_15C;
            break;
        case 5:
            winPartyDt[3].nameMsgId = ICON_15D;
            break;
        case 6:
        default:
            winPartyDt[3].nameMsgId = ICON_15E;
            break;
    }
}

#ifdef TARGET_PC
/** The selected partner's help text: its own, or a Paper Mario 64 partner's out in its place (port/pm64.h). */
static const char* winPartyHelpMsg(WindowWork* wp) {
    const char* pm64 = portPm64PartyHelp(winPartyDt[wp->party.dtIdx].partyId);
    const char* pixl = pm64 == NULL ? portSpmPixlPartyHelp(winPartyDt[wp->party.dtIdx].partyId) : NULL;
    return pm64 != NULL ? pm64 : pixl != NULL ? pixl : winPartyDt[wp->party.dtIdx].msg; /* (or a Pixl's: port/spm.h) */
}
#else
#define winPartyHelpMsg(wp) (winPartyDt[(wp)->party.dtIdx].msg)
#endif

#ifdef TTYD_BACKEND_AURORA
/* Remake menus and windows: the Party page in the remake's layout (below, winPartyDispRemake) */
static int winPartyRemakeWaza(f32* y, f32* step, f32* x, f32* width);
static int winPartyRemakeHand(f32* x, f32* y);
/* the page's two keys of Paper Cut's, "Partner sets..." and "Looks..." (below, with winPartyS3Key) */
static void winPartyS3Reset(void);
#endif
/**
 * Run from win_root.c each time the Party window comes to the front:
 * snaps the partner carousel to the cursor and shows the partner's help text.
 */
void PORT_HOOKABLE(winPartyInit2)(WindowWork* wp) {
    wp->party.angle = wp->party.angleTarget = 360.0f / wp->party.count * wp->party.cursor;
    wp->party.mode = 0;
    wp->helpTgtX = -200.0f;
    wp->helpTgtY = 20.0f;
#ifdef TTYD_BACKEND_AURORA
    winPartyRemakeHand(&wp->helpTgtX, &wp->helpTgtY);
    winPartyS3Reset();
#endif
    winMsgEntry(wp, 0, winPartyHelpMsg(wp), 0);
}

/** Frees the partner models loaded by winPartyInit. */
void PORT_HOOKABLE(winPartyExit)(WindowWork* wp) {
    s32 i;

    for (i = 0; i < wp->party.count; i++) {
        if (wp->party.poseIds[i] != -1) {
#ifdef TARGET_PC
            portSpmPixlMenuClose(wp->party.poseIds[i]);
#endif
            animPoseRelease(wp->party.poseIds[i]);
        }
    }
}

#ifdef TARGET_PC
#include "port/companion_menu.h"
#include "port/ui_kit.h" /* portUiTouchOn: the touch row's words */
#include <math.h>
#include <stdlib.h>

/* The looks row ("How do I get Pixl partners? Why is it so hard to figure out?"): under Swap
 * Partners, every look the chosen partner's place has (portPartnerLooks: the partner itself, the Paper Mario 64
 * partners met on it, its Pixls), each by name, the one worn in red; with a Pixl in it, "Pixls:" before them. Y
 * puts on the next, as before; a click or tap on a name puts that one on, on the row's label the next
 * (winPartyMouse). Each name's box is kept from the drawing for the mouse's next frame. */
/* Its text never shrinks: what doesn't fit is paged, an arrow at the row's end
 * to the next page (round to the first), and every tap target (a name, the arrow; the label is words only) is a slot
 * at least the screen's 9 mm wide (PORT_UI_TOUCH_MM, measured through portUiHitRect), so a phone gets fewer names a
 * page, never smaller ones. The page follows the look worn (Y, a tap) until the arrow turns it. */
#define WIN_PARTY_LOOKS 12
enum { LOOK_ITEM_NAME, LOOK_ITEM_LABEL, LOOK_ITEM_NEXT };
static s32 sLooksRowCount; /* items on the row as drawn last (0: no row) */
static s32 sLooksRowKind[WIN_PARTY_LOOKS + 2], sLooksRowLook[WIN_PARTY_LOOKS + 2], sLooksRowAt[WIN_PARTY_LOOKS + 2];
static f32 sLooksRowX0[WIN_PARTY_LOOKS + 2], sLooksRowX1[WIN_PARTY_LOOKS + 2];
static f32 sLooksRowMid, sLooksRowHalf; /* the row's middle (y) and its targets' half height */
static s32 sLooksPageHost, sLooksPageWorn, sLooksPage, sLooksPages;

/* 9 mm of the screen in the game's 2D units (0 before a window) */
static f32 winPartyTapUnits(void) {
    float big[4], small[4];
    f32 perUnit, u;
    if (!portUiHitRect(0.0f, 0.0f, 200.0f, 200.0f, big) || !portUiHitRect(0.0f, 0.0f, 1.0f, 1.0f, small) ||
        big[2] <= big[0]) {
        return 0.0f;
    }
    perUnit = (big[2] - big[0]) / 200.0f;
    u = (small[2] - small[0]) / perUnit;
    u = u > 120.0f ? 120.0f : u;
    {
        static s32 sSaid = -1;
        if (sSaid != (s32)u) {
            sSaid = (s32)u;
            /* (not "[pixl]": the row is there for the Paper Mario 64 partners too, with the Pixls off) */
            printf("[party] the looks row's tap targets at least %d units (9 mm)\n", (int)u);
            fflush(stdout);
        }
    }
    return u;
}

/* The row, its text at scale s from its left edge left (room wide), its letters' top at top */
static void winPartyLooksRow(WindowWork* wp, f32 left, f32 top, f32 room, f32 s, GXColor black, GXColor kWorn) {
    const s32 id = wp->party.partyIds[wp->party.cursor];
    const int now = portPartnerLookNow(id), touch = portUiTouchOn();
    int looks[PORT_LOOKS_MAX], n = portPartnerLooks(id, looks, PORT_LOOKS_MAX), k, pixls = 0, worn = 0;
    s32 first[WIN_PARTY_LOOKS + 1], pages = 0, p, items = 0;
    const char* head;
    const f32 gap = 12.0f * s, tap = winPartyTapUnits(), arrow = tap > 22.0f ? tap : 22.0f;
    f32 slot[WIN_PARTY_LOOKS], headW, at, used;
    sLooksRowCount = 0;
    if (n > WIN_PARTY_LOOKS) {
        n = WIN_PARTY_LOOKS;
    }
    for (k = 0; k < n; k++) {
        pixls |= looks[k] > PORT_LOOK_PIXL;
        worn = looks[k] == now ? k : worn;
    }
    /* the row's label: the button (none by touch: the names are what's tapped) and, with Pixls, the set's name */
    head = touch ? (pixls ? portTrGame("Pixls:") : "") : (pixls ? portTrGame("{Y} Pixls:") : "{Y}");
    winFontInit();
    headW = head[0] != '\0' ? FontGetMessageWidth(head) * s + gap : 0.0f; /* (words only: Y is the button) */
    for (k = 0; k < n; k++) {
        slot[k] = FontGetMessageWidth(portPartnerLookName(id, looks[k])) * s + gap;
        slot[k] = slot[k] < tap ? tap : slot[k];
    }
    /* the pages: as many whole names as fit, with the arrow's slot when there is more than one page */
    used = 0.0f;
    for (k = 0; k < n; k++) {
        used += slot[k];
    }
    first[pages++] = 0;
    if (headW + used > room) {
        used = 0.0f;
        for (k = 0; k < n; k++) {
            if (used > 0.0f && headW + used + slot[k] + arrow > room) {
                first[pages++] = k;
                used = 0.0f;
            }
            used += slot[k];
        }
    }
    first[pages] = n;
    /* the page: the worn look's, until the arrow turns it (a new partner or another look worn: the worn's again) */
    if (sLooksPageHost != id || sLooksPageWorn != now || sLooksPage >= pages || sLooksPages != pages) {
        sLooksPageHost = id;
        sLooksPageWorn = now;
        sLooksPages = pages;
        for (p = 0; p < pages; p++) {
            if (worn >= first[p] && worn < first[p + 1]) {
                sLooksPage = p;
            }
        }
    }
    p = sLooksPage;
    used = headW + (pages > 1 ? arrow : 0.0f);
    for (k = first[p]; k < first[p + 1]; k++) {
        used += slot[k];
    }
    at = left + (room - used) * 0.5f; /* (centred in its room) */
    sLooksRowMid = top - 24.0f * s * 0.5f;
    sLooksRowHalf = (tap > 26.0f ? tap : 26.0f) * 0.5f;
    if (head[0] != '\0') {
        winFontSet((Vec){at, top, 0.0f}, (Vec){s, s, s}, black, "%s", head);
        at += headW;
    }
    for (k = first[p]; k < first[p + 1]; k++) {
        const char* name = portPartnerLookName(id, looks[k]);
        const f32 w = FontGetMessageWidth(name) * s;
        winFontSet((Vec){at + (slot[k] - w) * 0.5f, top, 0.0f}, (Vec){s, s, s}, looks[k] == now ? kWorn : black, "%s",
                   name);
        sLooksRowKind[items] = LOOK_ITEM_NAME;
        sLooksRowLook[items] = looks[k];
        sLooksRowAt[items] = k;
        sLooksRowX0[items] = at;
        sLooksRowX1[items] = at + slot[k];
        items++;
        at += slot[k];
    }
    if (pages > 1) {
        /* the menu's own pink arrow (the wheel's), pointing on */
        winTexInit(*wp->res->data);
        winTexSet(0xC0, (Vec){at + arrow * 0.5f, sLooksRowMid, 0.0f}, (Vec){0.5f, 0.5f, 0.5f},
                  (GXColor){0xFF, 0xFF, 0xFF, 0xFF});
        sLooksRowKind[items] = LOOK_ITEM_NEXT;
        sLooksRowX0[items] = at;
        sLooksRowX1[items] = at + arrow;
        items++;
    }
    sLooksRowCount = items;
}

/* k: look k (from 0, its place in the whole row, on the page shown), -1 the label, -2 the next page's arrow */
int portPartyLookAt(int k, float* gx, float* gy) {
    s32 i;
    for (i = 0; i < sLooksRowCount; i++) {
        if ((k >= 0 && sLooksRowKind[i] == LOOK_ITEM_NAME && sLooksRowAt[i] == k) ||
            (k == -1 && sLooksRowKind[i] == LOOK_ITEM_LABEL) || (k == -2 && sLooksRowKind[i] == LOOK_ITEM_NEXT)) {
            *gx = (sLooksRowX0[i] + sLooksRowX1[i]) * 0.5f;
            *gy = sLooksRowMid;
            return 1;
        }
    }
    return 0; /* (no row up, or not on the page shown) */
}

/* a click or tap on the looks row: the look under it put on, the arrow's next page, the label's next look (Y);
   1 if it was on the row */
static int winPartyLooksTap(WindowWork* wp, f32 gx, f32 gy) {
    const s32 id = wp->party.partyIds[wp->party.cursor];
    s32 k;
    if (sLooksRowCount <= 0 || gy > sLooksRowMid + sLooksRowHalf || gy < sLooksRowMid - sLooksRowHalf) {
        return 0;
    }
    for (k = 0; k < sLooksRowCount; k++) {
        if (gx < sLooksRowX0[k] || gx >= sLooksRowX1[k]) {
            continue;
        }
        if (sLooksRowKind[k] == LOOK_ITEM_LABEL) {
            wp->buttonTrg |= PAD_BUTTON_Y; /* (the label: the next, as Y) */
        } else if (sLooksRowKind[k] == LOOK_ITEM_NEXT) {
            sLooksPage = (sLooksPage + 1) % (sLooksPages > 0 ? sLooksPages : 1);
            printf("[pixl] Party tab: the looks row's page %d of %d\n", (int)sLooksPage + 1, (int)sLooksPages);
            fflush(stdout);
            psndSFXOn((const char*)0x209D6);
        } else if (sLooksRowLook[k] != portPartnerLookNow(id)) {
            portPartnerLookWear(id, sLooksRowLook[k]);
            portSpmPixlMenuOpen(wp->party.poseIds[wp->party.cursor], id);
            sLooksPageWorn = portPartnerLookNow(id); /* (the page stays where the tap was) */
            printf("[pixl] Party tab: %s in %d's place (the looks row)\n", portPartnerLookName(id, sLooksRowLook[k]),
                   (int)id);
            fflush(stdout);
            psndSFXOn((const char*)0x209D6);
        }
        return 1;
    }
    return 0;
}
/**
 * The mouse and touch on the partners' wheel (winPartyDisp's ring: 80 about (x - 140, y + 20), the cursor's
 * partner in front): a click on a partner turns the wheel to it (where the wheel is going: a click while it
 * turns), a click on the one in front is A. (Not the second screen's tap carried into the page: the wheel
 * turns under it.)
 */
static void winPartyMouse(WindowWork* wp) {
    f32 gx;
    f32 gy;
    f32 cx;
    f32 cy;
    f32 best = 1.0e9f;
    s32 i;
    s32 pick = -1;
    const int kind = portMenuPoint(&gx, &gy);
    /* a finger's tap on the wheel carried in from the tabs (win_root.c's winRootMouse): its first frame only (the
       wheel then turns under it), and only a turn to its partner, never A (a second tap chooses, as on any page) */
    static int sTookCarry;
    const int carried = kind == 2 && portMenuCarryingTap();

    if (!carried) {
        sTookCarry = 0;
    } else if (sTookCarry) {
        return;
    } else {
        sTookCarry = 1;
    }
    if ((kind != 1 && !carried) || wp->menu[0].id != 1 || wp->party.count <= 0) {
        return;
    }
    if (kind == 1 && !carried && winPartyLooksTap(wp, gx, gy)) {
        return; /* (the looks row under Swap Partners: a look's name, or its label for the next) */
    }
    cx = wp->menu[0].x - 140.0f;
    cy = wp->menu[0].y + 20.0f;
    if (gx < cx - 130.0f || gx > cx + 130.0f || gy < cy - 60.0f || gy > cy + 100.0f) {
        return;
    }
    for (i = 0; i < wp->party.count; i++) {
        const f32 a = 0.017453292f * ((360.0f / wp->party.count) * (i - wp->party.cursor));
        const f32 front = (f32)cos(a);
        const f32 d = (f32)fabs(gx - (cx + 80.0f * (f32)sin(a))) - 12.0f * front; /* (the nearer one first) */
        if (front > -0.6f && d < best) {
            best = d;
            pick = i;
        }
    }
    if (pick < 0) {
        return;
    }
    if (pick == wp->party.cursor) {
        if (!carried) {
            wp->buttonTrg |= PAD_BUTTON_A;
        }
        return;
    }
    wp->party.cursor = pick;
    wp->party.angleTarget = 360.0f / wp->party.count * pick;
    while (wp->party.angle - wp->party.angleTarget > 180.0f) { /* (the short way round) */
        wp->party.angle -= 360.0f;
    }
    while (wp->party.angleTarget - wp->party.angle > 180.0f) {
        wp->party.angle += 360.0f;
    }
    psndSFXOn((const char*)0x209D6);
    for (i = 0; i < WIN_PARTY_DT_SCAN; i++) {
        if (wp->party.partyIds[pick] == winPartyDt[i].partyId) {
            wp->party.dtIdx = i;
            break;
        }
    }
    if (getenv("TTYD_INPUT") != NULL) { /* scripted runs (tests) */
        printf("[menu] the partners' wheel turned to %d (partner %d)\n", (int)pick, (int)wp->party.partyIds[pick]);
        fflush(stdout);
    }
}
#endif

#ifdef TTYD_BACKEND_AURORA
/* --- Paper Cut's two keys on the Party page (port/include/port/gametabs3.h; the plan's "meet it there"):
 * "Partner sets..." (A, a click or a tap opens a list of two switches: Paper Mario 64 partners and Pixls, each the
 * Settings row of that name, grey with why while its game isn't linked) and "Looks..." (the Wardrobe at the chosen
 * partner's rows). Y still puts the next look on. Nothing of the page's own moves for them.
 *
 * The game's page: side by side in the strip over the partners' wheel, from the page's left edge to the HP box
 * (which starts at x - 10); the wheel's far partners' heads and its click box end under y + 120. The remake's page:
 * side by side in the strip between the stage and the name bar, from the name's left (the moves' window starts
 * right of the name bar). The two switches themselves are in the list: side by side as keys they did not fit the
 * remake's strip at a readable size.
 *
 * The hand: up from the wheel onto them (the page had no use for up or down), left and right between them, down
 * back to the wheel; B, Start, X and Y do there what they do on the wheel. */
#include "port/gametabs3.h"
#include "port/menu3.h"
#include "port/remake_icons.h"
/* the game's page (the page's own units, from its middle) */
#define WIN_PARTY_S3_X (-268.0f)        /* the first key's left */
#define WIN_PARTY_S3_TOP 156.0f         /* the keys' top (the wheel's far partners stand under y + 120) */
#define WIN_PARTY_S3_GAP 6.0f           /* between the two */
#define WIN_PARTY_S3_W 250.0f           /* both and the gap at most: to the HP box's left edge */
#define WIN_PARTY_S3_SETS_LEAST 110.0f  /* "Partner sets..." */
#define WIN_PARTY_S3_LOOKS_LEAST 84.0f  /* "Looks..." */
#define WIN_PARTY_S3_LOOKS_MOST 104.0f
/* the remake's page */
#define WIN_PARTY_S3_RM_RISE 9.0f /* the keys' foot: this far over the name's box's top (Txt_Name), 2D units */
#define WIN_PARTY_S3_RM_H 19.0f   /* their height */
#define WIN_PARTY_S3_RM_W 226.0f  /* both and the gap at most: the name bar's width */

static s32 sPartyS3Sel = -1; /* the key the hand is on: 0 Partner sets..., 1 Looks...; -1 the wheel */

static void winPartyS3Reset(void) {
    sPartyS3Sel = -1;
    portTab3ListOpen(PORT_TAB3_LIST_NONE);
}

/* key k's box (the page unslid: left, top, width, height) and its words */
static void winPartyS3Key(s32 k, f32* x, f32* top, f32* kw, f32* kh, const char** t) {
    const char* sets = portTrGame("Partner sets...");
    const char* looks = portTrGame("Looks...");
    f32 x0, y0, x1, y1, w0, w1, left = WIN_PARTY_S3_X, most = WIN_PARTY_S3_W;
    *top = WIN_PARTY_S3_TOP;
    *kh = PORT_TAB3_KEY_H;
    if (portRemakePartyPageOn() && portRemakeMenuBox(1, "Txt_Name", 0.0f, &x0, &y0, &x1, &y1)) {
        left = x0 < x1 ? x0 : x1;
        most = WIN_PARTY_S3_RM_W;
        *kh = WIN_PARTY_S3_RM_H;
        *top = (y0 > y1 ? y0 : y1) + WIN_PARTY_S3_RM_RISE + WIN_PARTY_S3_RM_H;
    }
    w1 = portTab3KeyWidth(looks, WIN_PARTY_S3_LOOKS_LEAST, WIN_PARTY_S3_LOOKS_MOST);
    w0 = portTab3KeyWidth(sets, WIN_PARTY_S3_SETS_LEAST, most - WIN_PARTY_S3_GAP - w1);
    *x = k == 0 ? left : left + w0 + WIN_PARTY_S3_GAP;
    *kw = k == 0 ? w0 : w1;
    *t = k == 0 ? sets : looks;
}

static void winPartyS3Press(WindowWork* wp, s32 k) {
    /* (the Wardrobe's sections' names, by partner id: port/src/aurora/wardrobe_aurora.c) */
    static const char* const kPartner[8] = {NULL, "Goombella", "Koops", "Bobbery", "Yoshi", "Flurrie", "Vivian", "Ms. Mowz"};
    psndSFXOn((const char*)0x20012);
    if (k == 0) {
        portTab3ListOpen(PORT_TAB3_LIST_PARTNER_SETS);
        printf("[s3] party tab: partner sets list opened\n");
        fflush(stdout);
    } else {
        const s32 id = wp->party.partyIds[wp->party.cursor];
        const char* name = id >= 1 && id <= 7 ? kPartner[id] : NULL;
        printf("[s3] party tab: looks -> %s\n", name != NULL ? name : "the Wardrobe");
        fflush(stdout);
        portMenu3OpenWardrobe(name);
    }
}

/* each frame the wheel has the pad: 1 when the keys took the frame (the hand on one, the list up, a click or tap
 * on one); 0: the wheel's own */
static s32 winPartyS3Main(WindowWork* wp) {
    static const char kSetsNote[] = "The partners of your other games: Paper Mario 64 partners and Pixls. {A} opens "
                                    "their switches.";
    static const char kLooksNote[] = "Colours and looks for this partner, in the Wardrobe.";
    f32 x, top, kw, kh, gx, gy;
    const char* t;
    s32 k, i;

    if (portTab3ListMain(wp)) {
        if (portTab3ListChanged()) {
            /* (a set went on or off: each place's model again, the Pixl's or none, as Y's does) */
            for (i = 0; i < wp->party.count; i++) {
                if (wp->party.poseIds[i] != -1) {
                    portSpmPixlMenuOpen(wp->party.poseIds[i], wp->party.partyIds[i]);
                }
            }
        }
        return 1;
    }
    if (!portMenuCarryingTap()) { /* (never a tap carried in from the tabs: a second tap chooses, as on any page) */
        for (k = 0; k < 2; k++) {
            s32 point;
            winPartyS3Key(k, &x, &top, &kw, &kh, &t);
            point = portTab3KeyPoint(x, top, kw, kh);
            if (point == 2) {
                sPartyS3Sel = k;
                winPartyS3Press(wp, k);
                return 1;
            }
            if (point == 1 && sPartyS3Sel != k) {
                sPartyS3Sel = k;
                psndSFXOn((const char*)0x20005);
            }
        }
        if (sPartyS3Sel >= 0 && portMenuPoint(&gx, &gy) == 1) {
            sPartyS3Sel = -1; /* (a click elsewhere: the wheel's, the looks row's) */
            return 0;
        }
    }
    if (sPartyS3Sel < 0) {
        if (!(wp->dirRep & DEMO_STICK_UP)) {
            return 0;
        }
        sPartyS3Sel = 0;
        psndSFXOn((const char*)0x20005);
    } else if (wp->buttonTrg & (PAD_BUTTON_B | PAD_BUTTON_START | PAD_BUTTON_X | PAD_BUTTON_Y)) {
        sPartyS3Sel = -1;
        return 0;
    } else if (wp->buttonTrg & PAD_BUTTON_A) {
        winPartyS3Press(wp, sPartyS3Sel);
        return 1;
    } else if (wp->dirRep & DEMO_STICK_DOWN) {
        sPartyS3Sel = -1;
        psndSFXOn((const char*)0x20005);
        return 1;
    } else if ((wp->dirRep & DEMO_STICK_LEFT) && sPartyS3Sel == 1) {
        sPartyS3Sel = 0;
        psndSFXOn((const char*)0x20005);
    } else if ((wp->dirRep & DEMO_STICK_RIGHT) && sPartyS3Sel == 0) {
        sPartyS3Sel = 1;
        psndSFXOn((const char*)0x20005);
    }
    winPartyS3Key(sPartyS3Sel, &x, &top, &kw, &kh, &t);
    portTab3KeyHand(x, top, kh, &wp->helpTgtX, &wp->helpTgtY);
    winMsgEntry(wp, 0, portTab3Msg(NULL, sPartyS3Sel == 0 ? kSetsNote : kLooksNote), 0);
    return 1;
}

/* the keys, and the switches' list over the page while it is up (xo, yo: the page's slide) */
static void winPartyS3Disp(WindowWork* wp, f32 xo, f32 yo) {
    f32 x, top, kw, kh;
    const char* t;
    s32 k;
    for (k = 0; k < 2; k++) {
        winPartyS3Key(k, &x, &top, &kw, &kh, &t);
        portTab3KeyDraw(xo, yo, x, top, kw, kh, t, sPartyS3Sel == k && portTab3ListUp() == PORT_TAB3_LIST_NONE, 0,
                        k == 0 ? "party_sets" : "party_looks");
    }
    if (portTab3ListUp() == PORT_TAB3_LIST_PARTNER_SETS) {
        portTab3ListDisp(wp, xo, yo);
    }
}
#endif

/**
 * Party window input.
 * Left/Right turn the partner carousel; A asks to switch to the selected partner
 * and closes the menu (winMain then swaps partners);
 * X opens the move list, where Up/Down show each move's description.
 * Returns -1 on B or with no partners, -2 to close the menu, else 0.
 */
s32 PORT_HOOKABLE(winPartyMain)(WindowWork* wp) {
    s32 i;
    s32 prev;

    if (wp->party.count == 0) {
        return -1;
    }

    switch (wp->party.mode) {
        case 0:
#ifdef TTYD_BACKEND_AURORA
            /* Paper Cut's two keys (winPartyS3Main): the hand on one, its list open, or a click or tap on one;
               before the wheel's pointer and its A, which swaps and closes the menu */
            if (winPartyS3Main(wp)) {
                return 0;
            }
#endif
#ifdef TARGET_PC
            winPartyMouse(wp);
#endif
            if (wp->buttonTrg & PAD_BUTTON_A) {
                wp->party.switchRequested = 1;
                return -2;
            }
#ifdef TARGET_PC
            if (wp->buttonTrg & PAD_BUTTON_Y) {
                /* Paper Mario 64's partners (port/pm64.h) and Super Paper Mario's Pixls (port/spm.h): Y puts the
                   next look on this partner's place (the partner, each PM64 partner met on it, each of its Pixls;
                   the Partner wheel's path: the look kept in the game's words) */
                const s32 id = wp->party.partyIds[wp->party.cursor];
                const int next = portPartnerLookNext(id);
                if (next >= 0) {
                    portPartnerLookWear(id, next);
                    portSpmPixlMenuOpen(wp->party.poseIds[wp->party.cursor], id); /* (its model: the Pixl's, or none) */
                    if (next > PORT_LOOK_PIXL) {
                        printf("[pixl] Party tab: %s in %d's place\n", portSpmPixlName(next - PORT_LOOK_PIXL), (int)id);
                    } else {
                        printf("[pm64] Party tab: %s in %d's place\n",
                               next > 0 ? portPm64PartnerName(next) : "the partner", (int)id);
                    }
                    fflush(stdout);
                    psndSFXOn((const char*)0x209D6);
                }
            } else
#endif
            if (wp->buttonTrg & PAD_BUTTON_X) {
                wp->party.mode = 1;
                wp->party.wazaCursor = 0;
                psndSFXOn((const char*)0x20012);
            } else if (wp->buttonTrg & PAD_BUTTON_B) {
                psndSFXOn((const char*)0x20013);
                wp->party.switchRequested = 0;
                return -1;
            } else if (wp->buttonTrg & PAD_BUTTON_START) {
                wp->party.switchRequested = 0;
                return -2;
            } else if (wp->dirRep & DEMO_STICK_LEFT) {
                prev = wp->party.cursor;
                wp->party.cursor = prev - 1;
                while (wp->party.cursor < 0) {
                    wp->party.cursor += wp->party.count;
                }
                wp->party.angleTarget = 360.0f / wp->party.count * wp->party.cursor;
                while (wp->party.angle < wp->party.angleTarget) {
                    wp->party.angle += 360.0f;
                }
                if (prev != wp->party.cursor) {
                    psndSFXOn((const char*)0x209D6);
                }
                for (i = 0; i < WIN_PARTY_DT_SCAN; i++) {
                    if (wp->party.partyIds[wp->party.cursor] == winPartyDt[i].partyId) {
                        wp->party.dtIdx = i;
                        break;
                    }
                }
            } else if (wp->dirRep & DEMO_STICK_RIGHT) {
                prev = wp->party.cursor;
                wp->party.cursor = prev + 1;
                while (wp->party.cursor > wp->party.count - 1) {
                    wp->party.cursor -= wp->party.count;
                }
                wp->party.angleTarget = 360.0f / wp->party.count * wp->party.cursor;
                while (wp->party.angle > wp->party.angleTarget) {
                    wp->party.angle -= 360.0f;
                }
                if (prev != wp->party.cursor) {
                    psndSFXOn((const char*)0x209D6);
                }
                for (i = 0; i < WIN_PARTY_DT_SCAN; i++) {
                    if (wp->party.partyIds[wp->party.cursor] == winPartyDt[i].partyId) {
                        wp->party.dtIdx = i;
                        break;
                    }
                }
            }
            wp->helpTgtX = -200.0f;
            wp->helpTgtY = 20.0f;
#ifdef TTYD_BACKEND_AURORA
            winPartyRemakeHand(&wp->helpTgtX, &wp->helpTgtY);
#endif
            wp->party.wazaCount = pouchGetPartyAttackLv(winPartyDt[wp->party.dtIdx].partyId) + 2 + WAZA_LEGEND(&winPartyDt[wp->party.dtIdx]);
            winMsgEntry(wp, 0, winPartyHelpMsg(wp), 0);
            break;
        case 1:
#ifdef TARGET_PC
            /* the mouse (portWinMouse): the moves' rows */
#ifdef TTYD_BACKEND_AURORA
            {
                /* (the remake's page: its moves' rows) */
                f32 ry, rs, rx, rw;
                if (winPartyRemakeWaza(&ry, &rs, &rx, &rw)) {
                    portWinMouse(&wp->party.wazaCursor, 0, wp->party.wazaCount, rx, ry, 0.0f, rs, 1, rw, rs,
                                 (const char*)0x20005);
                } else {
                    portWinMouse(&wp->party.wazaCursor, 0, wp->party.wazaCount, -10.0f, 5.0f, 0.0f, WAZA_ROW_H(wp), 1,
                                 260.0f, WAZA_ROW_H(wp), (const char*)0x20005);
                }
            }
#else
            portWinMouse(&wp->party.wazaCursor, 0, wp->party.wazaCount, -10.0f, 5.0f, 0.0f, WAZA_ROW_H(wp), 1, 260.0f, WAZA_ROW_H(wp), (const char*)0x20005);
#endif
#endif
            if (wp->dirRep & DEMO_STICK_UP) {
                wp->party.wazaCursor--;
                if (wp->party.wazaCursor < 0) {
                    wp->party.wazaCursor = wp->party.wazaCount - 1;
                }
                psndSFXOn((const char*)0x20005);
            } else if (wp->dirRep & DEMO_STICK_DOWN) {
                wp->party.wazaCursor++;
                if (wp->party.wazaCursor >= wp->party.wazaCount) {
                    wp->party.wazaCursor = 0;
                }
                psndSFXOn((const char*)0x20005);
            } else if (wp->buttonTrg & PAD_BUTTON_B) {
                wp->party.mode = 0;
                psndSFXOn((const char*)0x20013);
            } else if (wp->buttonTrg & PAD_BUTTON_START) {
                wp->party.switchRequested = 0;
                return -2;
            }
            wp->helpTgtX = -10.0f;
#ifdef TARGET_PC
            wp->helpTgtY = -WAZA_ROW_H(wp) * wp->party.wazaCursor + 5.0f;
#ifdef TTYD_BACKEND_AURORA
            {
                f32 ry, rs, rx, rw;
                if (winPartyRemakeWaza(&ry, &rs, &rx, &rw)) {
                    wp->helpTgtX = rx;
                    wp->helpTgtY = ry - rs * (f32)wp->party.wazaCursor;
                }
            }
#endif
            winMsgEntry(wp, 0, WAZA_AT(&winPartyDt[wp->party.dtIdx], wp->party.wazaCursor)->description, 0);
#else
            wp->helpTgtY = -26.0f * wp->party.wazaCursor + 5.0f;
            winMsgEntry(wp, 0, winPartyDt[wp->party.dtIdx].waza[wp->party.wazaCursor]->description, 0);
#endif
            break;
    }
    return 0;
}

/** Every frame: eases the carousel angle a quarter of the way toward the selected partner. */
void PORT_HOOKABLE(winPartyMain2)(WindowWork* wp) {
    wp->party.angle += (wp->party.angleTarget - wp->party.angle) / 4.0f;
}

/**
 * White (icons, textures, edged text) and black (HP numbers and plain text) used
 * when drawing the Party screen.
 */
static const GXColor winPartyWhiteC = {0xFF, 0xFF, 0xFF, 0xFF};
static const GXColor winPartyBlackC = {0x00, 0x00, 0x00, 0xFF};
#ifdef TTYD_BACKEND_AURORA
#include "port/remake_icons.h"
/* Remake menus and windows: the Party page in the remake's own layout (ui/menu/MainMenu_Party, read at run time:
   port/src/aurora/remake_labels_aurora.c portRemakeMenuBox, page 1). The chosen partner stands on the sheet's
   stage under its spotlight (Chara), the arrows either side; the name on its bar, HP and rank in the panel below,
   the moves in the window right; the game's words in the game's font. */

/* the partner's size against the game's page */
#define WIN_PARTY_REMAKE_SCALE (1.8f * portRemakeMenuK())

/* the moves list's rows on the remake's page (unslid): the first row's middle, the step down, the rows' left and
   width; 0 none */
static int winPartyRemakeWaza(f32* y, f32* step, f32* x, f32* width) {
    f32 a0, a1, b0, b1, c0, c1, d0, d1;
    const f32 k = portRemakeMenuK();
    if (!portRemakePartyPageOn() || !portRemakeMenuBox(1, "Lct_Skill1", 0.0f, &a0, &b0, &a1, &b1) ||
        !portRemakeMenuBox(1, "Lct_Skill2", 0.0f, &c0, &d0, &c1, &d1)) {
        return 0;
    }
    *y = (b0 + b1) / 2.0f;
    *step = (b0 + b1) / 2.0f - (d0 + d1) / 2.0f;
    *x = a0 - 300.0f * k;
    *width = 600.0f * k;
    return 1;
}

/* the hand's place on the partner (the page unslid); 0 none */
static int winPartyRemakeHand(f32* x, f32* y) {
    f32 x0, y0, x1, y1;
    if (!portRemakePartyPageOn() || !portRemakeMenuBox(1, "Chara", 0.0f, &x0, &y0, &x1, &y1)) {
        return 0;
    }
    *x = x0 - 110.0f * portRemakeMenuK();
    *y = y0 + 60.0f * portRemakeMenuK();
    return 1;
}

static void winPartyDispRemake(WindowWork* wp, s32 idx) {
    const f32 px = wp->menu[idx].x, k = portRemakeMenuK(), ms = WIN_PARTY_REMAKE_SCALE;
    PouchPartyData* pd = &pouchGetPtr()->partyData[winPartyDt[wp->party.dtIdx].partyId];
    const GXColor white = {0xFF, 0xFF, 0xFF, 0xFF};
    f32 cx, cy, x0, y0, x1, y1, ry, rs, rx, rw;
    char buf[0x40], bone[24];
    const char* name = NULL;
    s32 i, j, pose, id;

    /* the stage's backdrop through the sheet's opening, the sheet, the spotlight */
    portRemakeMenuPic(1, 21, "BG_1", px);
    portRemakeMenuPic(1, 20, "Sheet_Party", px);
    portRemakeMenuPic(1, 22, "Spotlight", px);

    /* the chosen partner on the stage */
    cx = px;
    cy = 0.0f;
    if (portRemakeMenuBox(1, "Chara", px, &x0, &y0, &x1, &y1)) {
        cx = x0;
        cy = y0;
    }
    winKageGX(wp, (GXColor){0x00, 0x00, 0x00, 0x80}, cx, cy, 0.0f, 0.8f * ms);
    winZClear();
    i = wp->party.cursor;
    pose = i >= 0 && i < wp->party.count ? wp->party.poseIds[i] : -1;
    if (pose != -1) {
        AnimData* anim = animPoseGetAnimDataPtr(pose);
        const char* animName;
        Mtx m, s, r;
        PSMTXTrans(m, cx, cy, 0.0f);
        PSMTXScale(s, ms, ms, -ms);
        PSMTXRotRad(r, 'y', 3.1415927f);
        PSMTXConcat(m, s, m);
        PSMTXConcat(m, r, m);
        animPoseSetMaterialFlagOff(pose, ANIM_MATERIAL_FLAG_EVT_COLOR);
        for (j = 0; j < 7; j++) {
            if (wp->party.partyIds[i] == winPartyDt[j].partyId) {
                break;
            }
        }
        animName = winPartyDt[j].animName;
        if (wp->flags & WIN_FLAG_8BIT_MARIO) {
            static const char* const kYoshi8[7] = {"R_5", "R_6", "R_7", "R_8", "R_9", "R_10", "R_11"};
            const s32 col = pouchGetPartyColor(4);
            animName = winPartyDt[j].partyId == 4 ? kYoshi8[col >= 0 && col < 7 ? col : 6] : winPartyDt[j].animName2;
        }
        animPoseSetAnim(pose, animName, 0);
        animPoseSetLocalTime(pose, (f32)(gp->retraceCount % (s32)anim->loopInfo[2]));
        animPoseMain(pose);
        if (wp->party.partyIds[i] == 6) {
            Vec vp = {cx, cy, 0.0f};
            animPoseVivianMain(pose, &vp);
        }
        if (!portPm64PartyMenuDraw(pose, wp->party.partyIds[i], m, 1, 3.0f) && !portSpmPixlMenuDraw(pose, m, 1)) {
            portLuigiNpcUpdate(pose);
            animPoseDrawMtx(pose, m, 2, 0.0f, 5.0f);
        }
    }
    /* the arrows to the others */
    if (wp->party.count > 1) {
        if (portRemakeMenuBox(1, "Arrow_L", px, &x0, &y0, &x1, &y1)) {
            portRemakeMenuPicture(26, x1, y0, x0, y1); /* (mirrored) */
        }
        portRemakeMenuPic(1, 26, "Arrow_R", px);
    }
    /* the name on its bar */
    for (i = 0; i < 7; i++) {
        id = winPartyDt[i].partyId;
        if (wp->party.partyIds[wp->party.cursor] == id) {
            name = id != 4 ? msgSearch(winPartyDt[i].name) : pouchGetYoshiName();
            if (portPm64PartnerOn(id) != 0) {
                name = portPm64PartnerGameName(portPm64PartnerOn(id));
            } else if (portSpmPixlMenuName(id) != NULL) {
                name = portSpmPixlMenuName(id);
            }
        }
    }
    portRemakeMenuText(1, "Txt_Name", "Mt_Txt_Name", px, 0, 56.0f, 0, name);
    /* HP: the icon, the word, now / most */
    portRemakeMenuPic(1, 23, "Icon_HP", px);
    portRemakeMenuText(1, "Txt_HP", "Mt_Txt_HP", px, 0, 50.0f, 0, msgSearch("msg_menu_party_hp"));
    sprintf(buf, "%d", (int)pd->currentHP);
    portRemakeMenuText(1, "Txt_HP_Num1", "Mt_Txt_HP_Num1", px, 1, 50.0f, 1, buf);
    portRemakeMenuText(1, "Txt_HP_Num0", "Mt_Txt_HP_Num0", px, 0, 50.0f, 1, "/");
    sprintf(buf, "%d", (int)pd->maximumHP);
    portRemakeMenuText(1, "Txt_HP_Num2", "Mt_Txt_HP_Num1", px, -1, 50.0f, 1, buf);
    /* the rank: the word, a mark a rank up (a Legend rank's third past the second) */
    portRemakeMenuText(1, "Txt_Rank", "Mt_Txt_Rank", px, -1, 50.0f, 0, msgSearch("msg_menu_party_rank"));
    for (i = 0; i < wp->party.wazaCount - 2 && i < 3; i++) {
        f32 a0, b0, a1, b1;
        sprintf(bone, "Icon_Shine%d", (int)(i < 2 ? i + 1 : 2));
        if (portRemakeMenuBox(1, bone, px, &a0, &b0, &a1, &b1)) {
            const f32 step = i < 2 ? 0.0f : (a1 - a0) * 2.0f;
            portRemakeMenuPicture(24, a0 + step, b0, a1 + step, b1);
        }
    }
    /* the swap plate (two or more partners) */
    if (wp->party.count > 1) {
        portRemakeMenuPic(1, 25, "Base_PartyChange", px);
        portRemakeMenuText(1, "Txt_Perty_Change", "Mt_Txt_Perty_Change", px, -1, 30.0f, 0,
                           msgSearch("msg_menu_party_henkou"));
        if (portRemakeMenuBox(1, "Txt_Perty_Change", px, &x0, &y0, &x1, &y1)) {
            winIconInit();
            winIconSet(ICON_064, (Vec){x0 - 16.0f, (y0 + y1) / 2.0f, 0.0f}, (Vec){0.7f, 0.7f, 0.7f}, white);
        }
    }
    /* the looks row (as on the GameCube look's page, above): on a plate of the swap plate's own picture along the
       stage's foot, from the name bar's left edge to the swap plate (to its right edge with no swap), white letters
       and the worn one in yellow, as the remake writes on its red plates */
    if (portPartnerLookNext(wp->party.partyIds[wp->party.cursor]) >= 0 &&
        portRemakeMenuBox(1, "Base_PartyChange", px, &x0, &y0, &x1, &y1)) {
        f32 nx0, ny0, nx1, ny1;
        const f32 pl = x0 < x1 ? x0 : x1, pr = x0 < x1 ? x1 : x0, lo = y0 < y1 ? y0 : y1, hi = y0 < y1 ? y1 : y0;
        const f32 left = portRemakeMenuBox(1, "Txt_Name", px, &nx0, &ny0, &nx1, &ny1) ? (nx0 < nx1 ? nx0 : nx1) - 20.0f
                                                                                      : pl - 360.0f;
        const f32 right = wp->party.count > 1 ? pl - 12.0f : pr;
        if (right - left > 120.0f) {
            /* (mirrored: its slanted end at the row's left, out past the label: the picture's end is see-through) */
            portRemakeMenuPicture(25, right, y0, left - 50.0f, y1);
            winPartyLooksRow(wp, left + 16.0f, (lo + hi) * 0.5f + 24.0f * 0.7f * 0.5f, right - left - 24.0f, 0.7f,
                             (GXColor){0xFF, 0xFF, 0xFF, 0xFF}, (GXColor){0xFF, 0xE0, 0x30, 0xFF});
        }
    }
    /* the moves: the title, each row's name and FP cost */
    portRemakeMenuText(1, "Txt_Skill_Title", "Mt_Txt_Skill_Title", px, 0, 50.0f, 0, msgSearch("msg_menu_party_waza"));
    if (winPartyRemakeWaza(&ry, &rs, &rx, &rw)) {
        const f32 sy = 0.8f * 46.0f * k / 24.0f;
        for (i = 0; i < wp->party.wazaCount; i++) {
            const f32 y = ry - rs * (f32)i;
            sprintf(buf, "%d %s", (int)(u8)WAZA_AT(&winPartyDt[wp->party.dtIdx], i)->baseFpCost,
                    msgSearch("btl_cost_disp_FP"));
            winFontInit();
            {
                /* (narrowed to its room by its x scale: winFontSetWidth is the US build's and up only) */
                const char* nm = msgSearch(WAZA_AT(&winPartyDt[wp->party.dtIdx], i)->name);
                const f32 room = rw - 200.0f * k, full = (f32)FontGetMessageWidth(nm) * sy;
                const f32 sx = full > room && full > 0.0f ? sy * room / full : sy;
                winFontSet((Vec){px + rx + 30.0f * k, y + 12.0f * sy, 0.0f}, (Vec){sx, sy, sy},
                           (GXColor){0x46, 0x2D, 0x28, 0xFF}, "%s", nm);
            }
            winFontSet((Vec){px + rx + rw - 20.0f * k - (f32)FontGetMessageWidth(buf) * sy, y + 12.0f * sy, 0.0f},
                       (Vec){sy, sy, sy}, (GXColor){0x46, 0x2D, 0x28, 0xFF}, "%s", buf);
        }
    }
    /* Check Moves's key and word */
    portRemakeMenuText(1, "Txt_Key", "Mt_Txt_Key", px, 1, 30.0f, 0, msgSearch("msg_menu_party_waza_kakunin"));
}
#endif

/**
 * Draws the Party window (menu slot idx): the selected partner's HP
 * and rank (one Shine Sprite icon per rank-up), the partner carousel with shadows (others shrunk and grayed),
 * the partner's name, the switch and move-list hints, and the move list with FP costs.
 */
void PORT_HOOKABLE(winPartyDisp)(s32 camId, void* param, s32 idx) {
    WindowWork* wp = param;
    GXColor white2;
    GXColor black2;
    GXColor red[1];
    GXColor white;
    GXColor black;
    GXColor white0;
    GXColor black0;
    GXColor* kp;
    f32 scale;
#if VERSION <= VERSION_DEMO_JP
    f32 costX; // x of the FP cost column
#endif
    f32 tx;
    f32 bx;
    f32 fy;
    f32 by;
    f32 wy;
    f32 x;
    f32 y;
    f32 w1;
    f32 w2;
    f32 iy;
    s32 i;
    s32 pose;
    s32 j;
    AnimData* anim;
    const char* animName;
    s32 id;
    const char* name;
    PouchPartyData* pd;
    white0 = winPartyWhiteC;
    white = winPartyWhiteC;
    white2 = winPartyWhiteC;
    black0 = winPartyBlackC;
    black = winPartyBlackC;
    black2 = winPartyBlackC;
    x = wp->menu[idx].x;
    y = wp->menu[idx].y;
#ifdef TTYD_BACKEND_AURORA
    if (wp->party.count != 0 && portRemakePartyPageOn()) {
        sLooksRowCount = 0; /* (its own looks row, under its swap plate: winPartyDispRemake) */
        winPartyDispRemake(wp, idx);
        winPartyS3Disp(wp, x, 0.0f); /* (Paper Cut's two keys, and the Partner sets list over the page) */
        return;
    }
#endif
    winBgGX(wp, 1, x, y);
    if (wp->party.count == 0) {
        return;
    }

    pd = &pouchGetPtr()->partyData[winPartyDt[wp->party.dtIdx].partyId];
    fy = 20.0f;
    winKirinukiGX(wp, 0, x - 10.0f, fy + (116.0f + y), 240.0f, 76.0f);

    bx = 45.0f + (x - 10.0f);
    tx = bx - 2.0f;
    by = 110.0f + y;
    for (i = 0; i < 2; i++) {
        GXColor cols[2] = {{0xCB, 0x8C, 0xA2, 0xFE}, {0x9C, 0xC3, 0x81, 0xFE}};
        red[0] = (GXColor){0xA7, 0x3C, 0x3C, 0xFF};
        {
            const char* msgs[2] = {"msg_menu_party_hp", "msg_menu_party_rank"};
            const char* msgs2[2] = {"msg_menu_mario_ruby_hp", "msg_menu_mario_ruby_hp"};

            if (i == 0) {
                scale = 1.0f;
            } else {
                scale = 0.9f;
            }
            w1 = scale * FontGetMessageWidth(msgSearch(msgs[i]));
            w2 = 0.5f * FontGetMessageWidth(msgSearch(msgs2[i]));
            winTexInit(*wp->res->data);
            GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0);
            GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_A0, GX_CA_TEXA, GX_CA_ZERO);
            winTexSet(0xAF, (Vec){tx, (fy = by - ((f32)(i * 32))) - 4.0f, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, cols[i]);
            winFontInit();
            winFontSet((Vec){bx - (w1 / 2.0f), 12.0f + fy, 0.0f}, (Vec){scale, scale, scale}, black2, msgSearch(msgs[i]));
            if (i < 1) {
                winFontSet((Vec){bx - (w2 / 2.0f), 21.0f + fy, 0.0f}, (Vec){0.5f, 0.5f, 0.5f}, red[i], msgSearch(msgs2[i]));
            }
        }
    }

    winIconInit();
    bx = 60.0f + bx;
#if VERSION <= VERSION_DEMO_JP
    tx = 4.0f + by;
    winIconSet(ICON_19F, (Vec){bx, tx, 0.0f}, (Vec){0.82f, 0.82f, 0.82f}, white);
#else
    fy = 4.0f + by;
    winIconSet(ICON_19F, (Vec){bx, fy, 0.0f}, (Vec){0.82f, 0.82f, 0.82f}, white);
#endif
    for (i = 0; i < (wp->party.wazaCount - 2); i++) {
#ifdef TARGET_PC
        if (i >= 2) {
            /* the Legend rank's icon, the same in the Legend colour (port/include/port/legend_rank.h) */
            GXColor legend = white2;
            portLegendColor(&legend.r, &legend.g, &legend.b);
            winIconSet(itemDataTable[0x57].icon_id, (Vec){bx + ((f32)(i * 34)), iy = 4.0f + (by - 32.0f), 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, legend);
            continue;
        }
#endif
        winIconSet(itemDataTable[0x57].icon_id, (Vec){bx + ((f32)(i * 34)), iy = 4.0f + (by - 32.0f), 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, white2);
    }

    winTexInit(*wp->res->data);
#if VERSION <= VERSION_DEMO_JP
    winTexSet(0x10, (Vec){170.0f + (x - 10.0f), tx, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, white);
    winFontInit();
    winFontSetR((Vec){110.0f + (x - 10.0f), fy = 4.0f + (12.0f + by), 0.0f}, (Vec){0.9f, 0.9f, 0.9f}, black, "%s", winZenkakuStr(pd->currentHP));
    winFontSet((Vec){180.0f + (x - 10.0f), fy, 0.0f}, (Vec){0.9f, 0.9f, 0.9f}, black, "%s", winZenkakuStr(pd->maximumHP));
#else
    winTexSet(0x10, (Vec){8.0f + (170.0f + (x - 10.0f)), fy, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, white);
    winFontInit();
    winFontSetR((Vec){10.0f + (110.0f + (x - 10.0f)), fy = 4.0f + (12.0f + by), 0.0f}, (Vec){0.9f, 0.9f, 0.9f}, black, "%s", winZenkakuStr(pd->currentHP));
    winFontSet((Vec){8.0f + (180.0f + (x - 10.0f)), fy, 0.0f}, (Vec){0.9f, 0.9f, 0.9f}, black, "%s", winZenkakuStr(pd->maximumHP));
#endif
    winZClear();

    for (i = 0; i < wp->party.count; i++) {
        Vec v = {0.0f, 0.0f, 80.0f};
        Mtx rx;
        Mtx ry;
        PSMTXRotRad(rx, 'x', 0.5235988f);
        PSMTXRotRad(ry, 'y', 0.017453292f * (((360.0f / wp->party.count) * i) - wp->party.angle));
        PSMTXMultVec(ry, &v, &v);
        PSMTXMultVec(rx, &v, &v);
        kp = &(GXColor){0x00, 0x00, 0x00, 0x80};
        // FAKE: the colour goes by address with the floats first (the by-value call rebuilds the literal each pass and evaluates the scale first)
        PCCALL(((void (*)(WindowWork*, f32, f32, f32, f32, GXColor*))winKageGX)(wp, (x - 140.0f) + v.x, 20.0f + (y + v.y), v.z, (i == wp->party.cursor) ? ( 0.8f ) : ( 0.6f) , kp), winKageGX(wp, *(kp), (x - 140.0f) + v.x, 20.0f + (y + v.y), v.z, (i == wp->party.cursor) ? ( 0.8f ) : ( 0.6f)));
    }

    for (i = 0; i < wp->party.count; i++) {
        Vec v = {0.0f, 0.0f, 80.0f};
        Mtx m;
        Mtx s;
        Mtx rx;
        Vec vp;
        Mtx ry;
        pose = wp->party.poseIds[i];
        if (pose == (-1)) {
            continue;
        }
        anim = animPoseGetAnimDataPtr(pose);
        PSMTXRotRad(rx, 'x', 0.5235988f);
        PSMTXRotRad(ry, 'y', 0.017453292f * (((360.0f / wp->party.count) * i) - wp->party.angle));
        PSMTXMultVec(ry, &v, &v);
        PSMTXMultVec(rx, &v, &v);
        if (i == wp->party.cursor) {
            PSMTXTrans(m, (x - 140.0f) + v.x, 20.0f + (y + v.y), v.z);
            PSMTXScale(s, 1.0f, 1.0f, -1.0f);
            PSMTXRotRad(ry, 'y', 3.1415927f);
            PSMTXConcat(m, s, m);
            PSMTXConcat(m, ry, m);
            animPoseSetMaterialFlagOff(pose, ANIM_MATERIAL_FLAG_EVT_COLOR);
            for (j = 0; j < 7; j++) {
                if (wp->party.partyIds[i] == winPartyDt[j].partyId) {
                    break;
                }
            }
            if (wp->flags & WIN_FLAG_8BIT_MARIO) {
                animName = winPartyDt[j].animName2;
                if (winPartyDt[j].partyId == 4) {
                    switch (pouchGetPartyColor(4)) {
                        case 0:
                            animName = "R_5";
                            break;
                        case 1:
                            animName = "R_6";
                            break;
                        case 2:
                            animName = "R_7";
                            break;
                        case 3:
                            animName = "R_8";
                            break;
                        case 4:
                            animName = "R_9";
                            break;
                        case 5:
                            animName = "R_10";
                            break;
                        case 6:
                        default:
                            animName = "R_11";
                            break;
                    }
                }
            } else {
                animName = winPartyDt[j].animName;
            }
            animPoseSetAnim(pose, animName, 0);
            animPoseSetLocalTime(pose, (f32)(gp->retraceCount % (s32)anim->loopInfo[2]));
        } else {
            PSMTXTrans(m, (x - 140.0f) + v.x, 20.0f + (y + v.y), v.z);
            PSMTXScale(s, 0.8f, 0.8f, -0.8f);
            PSMTXRotRad(ry, 'y', 3.1415927f);
            PSMTXConcat(m, s, m);
            PSMTXConcat(m, ry, m);
            animPoseSetMaterialFlagOn(pose, ANIM_MATERIAL_FLAG_EVT_COLOR);
            animPoseSetMaterialEvtColor(pose, (GXColor){0x80, 0x80, 0x80, 0xFF});
            for (j = 0; j < 7; j++) {
                if (wp->party.partyIds[i] == winPartyDt[j].partyId) {
                    break;
                }
            }
            if (wp->flags & WIN_FLAG_8BIT_MARIO) {
                animName = winPartyDt[j].animName2;
                if (winPartyDt[j].partyId == 4) {
                    switch (pouchGetPartyColor(4)) {
                        case 0:
                            animName = "Z_5";
                            break;
                        case 1:
                            animName = "Z_6";
                            break;
                        case 2:
                            animName = "Z_7";
                            break;
                        case 3:
                            animName = "Z_8";
                            break;
                        case 4:
                            animName = "Z_9";
                            break;
                        case 5:
                            animName = "Z_10";
                            break;
                        case 6:
                        default:
                            animName = "Z_11";
                            break;
                    }
                }
            } else {
                animName = winPartyDt[j].animName;
            }
            animPoseSetAnim(pose, animName, 0);
            animPoseSetLocalTime(pose, 0.0f);
        }
        animPoseMain(pose);
        if (wp->party.partyIds[i] == 6) {
            vp = (Vec){(x - 140.0f) + v.x, 20.0f + (y + v.y), v.z};
            animPoseVivianMain(pose, &vp);
        }
#ifdef TARGET_PC
        /* a Paper Mario 64 partner in this partner's place: drawn as that partner, about the menu models' size (port/include/port/pm64.h) */
        if (portPm64PartyMenuDraw(pose, wp->party.partyIds[i], m, i == wp->party.cursor, 3.0f)) {
            continue;
        }
        /* a Super Paper Mario Pixl in this partner's place: drawn as that Pixl (port/include/port/spm.h) */
        if (portSpmPixlMenuDraw(pose, m, i == wp->party.cursor)) {
            continue;
        }
        portLuigiNpcUpdate(pose); /* (the pick's partner figure: Mario in her slot, his pose kept in step) */
#endif
        animPoseDrawMtx(pose, m, 2, 0.0f, 5.0f);
    }

    if (wp->party.count != 0) {
        winNameGX(wp, 0, x - 230.0f, (20.0f + (y - 50.0f)) - 10.0f, 200.0f, 32.0f);
        winFontInit();
        fy = (20.0f + ((y - 50.0f) - 4.0f)) - 10.0f;
        for (i = 0; i < 7; i++) {
            id = winPartyDt[i].partyId;
            if (wp->party.partyIds[wp->party.cursor] == id) {
                if (id != 4) {
                    name = msgSearch(winPartyDt[i].name);
                } else {
                    name = pouchGetYoshiName();
                }
#ifdef TARGET_PC
                if (portPm64PartnerOn(id) != 0) {
                    name = portPm64PartnerGameName(portPm64PartnerOn(id)); /* (a Paper Mario 64 partner in its place) */
                } else if (portSpmPixlMenuName(id) != NULL) {
                    name = portSpmPixlMenuName(id); /* (a Super Paper Mario Pixl in its place: port/spm.h) */
                }
#endif
                w2 = FontGetMessageWidth(name);
                winFontSetEdge((Vec){((200.0f - w2) / 2.0f) + (x - 230.0f), fy, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, white2, name);
            }
        }
    }

#ifdef TARGET_PC
    /* with the "{Y} <other>" line under it (below), the Swap Partners line and its A sit a little higher, so
       the two lines (and the Y button's taller glyph) have room between them above the panel's edge */
    const int pairNext = wp->party.count != 0 ? portPartnerLookNext(wp->party.partyIds[wp->party.cursor]) : -1;
    const f32 swapY = pairNext >= 0 ? 10.0f : 0.0f;
#define WIN_PARTY_SWAP_Y(fy) ((fy) + swapY)
#else
#define WIN_PARTY_SWAP_Y(fy) (fy)
#endif
    if (wp->party.count > 1) {
        winFontInit();
        w1 = 0.8f * FontGetMessageWidth(msgSearch("msg_menu_party_henkou"));
        fy = ((-230.0f - w1) / 2.0f) + x;
        winFontSet((Vec){fy, WIN_PARTY_SWAP_Y(y - 90.0f), 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, black, msgSearch("msg_menu_party_henkou"));
        winIconInit();
        winIconSet(ICON_064, (Vec){fy - 30.0f, WIN_PARTY_SWAP_Y(y - 100.0f), 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, white);
        winTexInit(*wp->res->data);
        winTexSet(0xC0, (Vec){(x - 150.0f) - 50.0f, y - 16.0f, 0.0f}, (Vec){-0.6f, 0.6f, 0.6f}, white);
        winTexSet(0xC0, (Vec){50.0f + (x - 150.0f), y - 16.0f, 0.0f}, (Vec){0.6f, 0.6f, 0.6f}, white);
    }
#ifdef TARGET_PC
    sLooksRowCount = 0;
    if (pairNext >= 0) {
        /* (centred under Swap Partners, as the old "{Y} name" line was; at "Check Moves"'s size, never smaller) */
        winPartyLooksRow(wp, x - 240.0f, y - 109.0f, 330.0f, 0.7f, black, /* (up to Check Moves's key) */
                         (GXColor){0xD0, 0x10, 0x10, 0xFF});
    }
#endif

    winFontInit();
    w1 = 0.7f * FontGetMessageWidth(msgSearch("msg_menu_party_waza_kakunin"));
    fy = x + (250.0f - w1);
    winFontSet((Vec){fy, y - 100.0f, 0.0f}, (Vec){0.7f, 0.7f, 0.7f}, black, msgSearch("msg_menu_party_waza_kakunin"));
    winIconInit();
    winIconSet(ICON_1F5, (Vec){fy - 20.0f, y - 110.0f, 0.0f}, (Vec){0.7f, 0.7f, 0.7f}, white);
#if VERSION <= VERSION_DEMO_JP
    winWazaGX(wp, 0, x - 5.0f, wy = 50.0f + y, 260.0f, 140.0f);
#else
    winWazaGX(wp, 0, x - 5.0f, wy = 50.0f + y, 260.0f, 144.0f);
#endif
    winFontInit();
    w1 = 0.8f * FontGetMessageWidth(msgSearch("msg_menu_party_waza"));
    fy = 45.0f + y;
    winFontSetEdge((Vec){((200.0f - w1) / 2.0f) + x, fy, 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, white, msgSearch("msg_menu_party_waza"));
    bx = 230.0f + x;
#if VERSION <= VERSION_DEMO_JP
    winFontSetEdge((Vec){costX = bx - 20.0f, fy, 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, white, VERSION_PICK("\x82\x65\x82\x6F", msgSearch("btl_cost_disp_FP")));
#else
    winFontSetEdge((Vec){bx - 20.0f, fy, 0.0f}, (Vec){0.8f, 0.8f, 0.8f}, white, VERSION_PICK("\x82\x65\x82\x6F", msgSearch("btl_cost_disp_FP")));
#endif
    for (i = 0; i < wp->party.wazaCount; i++) {
        char buf[0x40];
#if VERSION <= VERSION_DEMO_JP
        // The demo prints the FP cost with %d at a fixed column.
        winFontSetLabel((Vec){10.0f + x, iy = (wy - ((f32)(i * 26))) - 30.0f, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, winPartyDt[wp->party.dtIdx].waza[i]->name);
        sprintf(buf, "%d", (u8)winPartyDt[wp->party.dtIdx].waza[i]->baseFpCost);
        winFontSet((Vec){costX, iy, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, buf);
        winFontSet((Vec){(17.0f + bx) - 20.0f, iy, 0.0f}, (Vec){0.5f, 0.5f, 0.5f}, black2, VERSION_PICK("\x82\x65\x82\x6F", msgSearch("btl_cost_disp_FP")));
#else
#ifdef TARGET_PC
        /* (Legend rank: a fifth row, the rows closer: WAZA_AT, WAZA_ROW_H above. A long name squeezed to 165, not 175:
           at 175 it ran to the FP column's dotted divider, "Stachelsturm", "Embestida punzante", J2 11-20) */
#if VERSION >= VERSION_US
        winFontSetWidth((Vec){10.0f + x, fy = (wy - ((f32)i * WAZA_ROW_H(wp))) - 30.0f, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, 165.0f, msgSearch(WAZA_AT(&winPartyDt[wp->party.dtIdx], i)->name));
#else
        winFontSetLabel((Vec){10.0f + x, fy = (wy - ((f32)i * WAZA_ROW_H(wp))) - 30.0f, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, WAZA_AT(&winPartyDt[wp->party.dtIdx], i)->name);
#endif
        sprintf(buf, "%s", winZenkakuStr((u8)WAZA_AT(&winPartyDt[wp->party.dtIdx], i)->baseFpCost));
#else
#if VERSION >= VERSION_US
        winFontSetWidth((Vec){10.0f + x, fy = (wy - ((f32)(i * 26))) - 30.0f, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, 175.0f, msgSearch(winPartyDt[wp->party.dtIdx].waza[i]->name));
#else
        winFontSetLabel((Vec){10.0f + x, fy = (wy - ((f32)(i * 26))) - 30.0f, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, winPartyDt[wp->party.dtIdx].waza[i]->name);
#endif
        sprintf(buf, "%s", winZenkakuStr((u8)winPartyDt[wp->party.dtIdx].waza[i]->baseFpCost));
#endif
        winFontSet((Vec){(((238.0f + x) - 20.0f) - ((f32)(FontGetMessageWidth(buf) / 2))) - 2.0f, fy, 0.0f}, (Vec){1.0f, 1.0f, 1.0f}, black2, buf);
        winFontSet((Vec){2.0f + (2.0f + ((17.0f + bx) - 20.0f)), fy - 10.0f, 0.0f}, (Vec){0.5f, 0.5f, 0.5f}, black2, VERSION_PICK("\x82\x65\x82\x6F", msgSearch("btl_cost_disp_FP")));
#endif
    }
#ifdef TTYD_BACKEND_AURORA
    winPartyS3Disp(wp, x, y); /* (Paper Cut's two keys, and the Partner sets list over the page) */
#endif
}

#ifdef PORT_MODS
#include "port/hooks/src_window_win_party.inc"
#endif
