/* The Start menu's presets page (port/include/port/presets.h): the Presets row (Settings, Gameplay) opens
 * it over the tab. Every preset a tile in a grid of three across, in its group's order (Classic, Helpful,
 * Challenge, Special), each with its item's icon, its name and its tagline; the one the settings match
 * now framed in gold, and the title line saying which (or Custom, how many differ from the nearest). The
 * help box has the tile's one sentence. The stick or the D-pad move, A twice puts the preset in place (the
 * first says what the second does), B goes back. A tap or a click on a tile is its A. */
#define PORT_SECTION_MENU
#include "port/companion_section.h"
#include "port/button_markup.h"
#include "port/text_fit.h"
#include "port/text_scale.h"
#include "port/menu_tap.h"
#include "port/pause_forms.h"
#include "port/pause_settings.h"
#include "port/presets.h"
#include "port/tr.h"
#include "port/ui_kit.h"
#include "data/item_data.h"
#include "mario/mario_pouch.h"
#include "driver/camdrv.h"
#include "driver/icondrv.h"
#include "icon_ids.h"
#include "manager/fontmgr.h"
#include "pmario_sound.h"
#include "win/win_main.h"
#include <demo/DEMOPad.h>
#include <dolphin/gx.h>
#include <dolphin/pad.h>
#include <stdio.h>
#include <string.h>

#define PANEL_X (-270.0f)
#define PANEL_TOP 144.0f
#define PANEL_W 540.0f
#define PANEL_H 270.0f
/* (Large text and a phone's floor, port/include/port/text_scale.h: past a little growth the tiles go two across,
   wider, and taller with their letters; the rows that don't fit the panel scroll with the cursor. At 100 % three
   across, five rows, none scrolled: the page as it was) */
#define GROW portUiPageGrow()
#define WIDE_TILES (GROW > 1.12f)
#define COLS (WIDE_TILES ? 2 : 3)
#define CELL_W (WIDE_TILES ? 259.5f : 173.0f)
#define CELL_H (47.0f * GROW) /* (five rows of tiles in the panel; a caption's two lines under the name) */
#define GRID_X (PANEL_X + 10.5f)
#define GRID_TOP (PANEL_TOP - 34.0f)
#define ROWS_SHOWN ((int)((PANEL_H - 40.0f) / CELL_H + 0.001f))
#define ICON_W (20.0f * GROW) /* the tile's icon's room: the name and caption right of it */

static const GXColor kBlack = {0x00, 0x00, 0x00, 0xFF};
static const GXColor kGrey = {0x60, 0x60, 0x60, 0xFF};
static const GXColor kHeading = {0x5A, 0x46, 0x9C, 0xFF};

static int sAt;        /* the tile the cursor is on */
static int sArmed = -1; /* the tile A was pressed on once (the next A puts it in place) */
static const char* sSaid; /* an answer for the help box (English), until the cursor moves */
static char sHelp[512];

int portPresetItemIcon(int item) {
    return item > 0 && item < ITEM_MAX ? (int)itemDataTable[item].icon_id : ICON_19E; /* (none: Mario's head) */
}

static int tileCount(void) {
    int n = 0;
    while (portPresetShown(n) >= 0) {
        n++;
    }
    return n;
}

static int sTopRow; /* the first row of tiles in view (Large text: more rows than the panel holds) */

static void tileAt(int k, f32* x, f32* top) {
    *x = GRID_X + (k % COLS) * CELL_W;
    *top = GRID_TOP - (k / COLS - sTopRow) * CELL_H;
}

static int tileShown(int k) {
    return k / COLS >= sTopRow && k / COLS < sTopRow + ROWS_SHOWN;
}

/* the view moved to the cursor's row, and no further down than the last row needs */
static void rowInView(int n) {
    const int rows = (n + COLS - 1) / COLS, row = sAt / COLS;
    if (row < sTopRow) {
        sTopRow = row;
    } else if (row >= sTopRow + ROWS_SHOWN) {
        sTopRow = row - ROWS_SHOWN + 1;
    }
    if (sTopRow > rows - ROWS_SHOWN) {
        sTopRow = rows - ROWS_SHOWN;
    }
    if (sTopRow < 0) {
        sTopRow = 0;
    }
}

/* text at (x, y) no wider than w: scaled down from s to fit */
#define SUB_SCALE 0.5f /* a tile's caption (0.54: its second line sat on the tile's bottom edge) */

static void text(f32 x, f32 y, f32 w, f32 s, GXColor c, const char* t, int right) {
    const f32 textWas = portButtonsGameTextScale(s); /* (a {A} in it: centred on the letters at s, button_markup.h) */
    const f32 full = (f32)FontGetMessageWidth(t);
    const f32 k = full > 0.0f && full * s > w ? w / full : s;
    portTextFit("presets-page", t, full * s, w, 1);
    winFontInit();
    winFontSet((Vec){right ? x - full * k : x, y, 0.0f}, (Vec){k, portTextFitHeight(k, s), portTextFitHeight(k, s)}, c, "%s", t);
    portButtonsGameTextScale(textWas);
}

/* the mouse and touch: the tile under the pointer selected; a click on the selected one is its A */
static int pointer(void) {
    f32 gx, gy;
    const int kind = portMenuPoint(&gx, &gy);
    const int n = tileCount();
    int k;
    if (kind == 0) {
        return 0;
    }
    for (k = 0; k < n; k++) {
        f32 x, top;
        if (!tileShown(k)) {
            continue;
        }
        tileAt(k, &x, &top);
        if (gx >= x && gx < x + CELL_W - 4.0f && gy <= top && gy > top - CELL_H + 4.0f) {
            if (k == sAt) {
                return kind == 1;
            }
            sAt = k;
            psndSFXOn((const char*)0x20005);
            return 0;
        }
    }
    return 0;
}

static void pageOpen(int arg) {
    int now, nearest = 0, k;
    (void)arg;
    now = portPresetNow(&nearest, NULL);
    sAt = 0;
    for (k = 0; portPresetShown(k) >= 0; k++) {
        if (portPresetShown(k) == (now >= 0 ? now : nearest)) {
            sAt = k; /* (on the one in place, or the nearest) */
        }
    }
    sArmed = -1;
    sSaid = NULL;
    sTopRow = 0;
    rowInView(tileCount());
}

static int pageMain(WindowWork* wp) {
    const int n = tileCount();
    const int was = sAt;
    const int click = pointer();
    if (wp->buttonTrg & PAD_BUTTON_B) {
        psndSFXOn((const char*)0x20013);
        return -1;
    }
    if (n <= 0) {
        return 0; /* (no presets to show: nothing to move between) */
    }
    if (sAt >= n) {
        sAt = n - 1;
    }
    if (click || (wp->buttonTrg & PAD_BUTTON_A)) {
        const int p = portPresetShown(sAt);
        if (!portPresetAvailable(p)) {
            psndSFXOn((const char*)0x20013);
            sSaid = portPresetUse(p); /* (why not) */
        } else if (sArmed != sAt) {
            psndSFXOn((const char*)0x20012);
            sArmed = sAt;
            sSaid = NULL;
        } else {
            psndSFXOn((const char*)0x20012);
            sSaid = portPresetUse(p);
            if (sSaid == NULL) {
                sSaid = "Done: this preset is in place.";
            }
            sArmed = -1;
        }
    } else if (wp->dirRep & DEMO_STICK_LEFT) {
        sAt = (sAt + n - 1) % n;
    } else if (wp->dirRep & DEMO_STICK_RIGHT) {
        sAt = (sAt + 1) % n;
    } else if (wp->dirRep & (DEMO_STICK_UP | DEMO_STICK_DOWN)) {
        const int rows = (n + COLS - 1) / COLS;
        int r = sAt / COLS;
        const int c = sAt % COLS;
        do {
            r = (r + ((wp->dirRep & DEMO_STICK_UP) ? rows - 1 : 1)) % rows;
        } while (r * COLS + c >= n);
        sAt = r * COLS + c;
    }
    if (sAt != was) {
        psndSFXOn((const char*)0x20005);
        sArmed = -1;
        sSaid = NULL;
    }
    rowInView(n);
    {
        f32 x, top;
        tileAt(sAt, &x, &top);
        wp->helpTgtX = x - 4.0f;
        wp->helpTgtY = top - CELL_H / 2.0f + 10.0f;
    }
    return 0;
}

static const char* pageHelp(void) {
    char both[512];
    const int p = portPresetShown(sAt);
    if (sSaid != NULL) {
        portPauseWrap(portTrGame(sSaid), sHelp, sizeof(sHelp));
        return sHelp;
    }
    snprintf(both, sizeof(both), "%s %s", portTrGame(portPresetAbout(p)),
             portTrGame(sArmed == sAt ? "{A} again: put it in place." : "{A}: use this preset. {B}: back."));
    portPauseWrap(both, sHelp, sizeof(sHelp));
    return sHelp;
}

static void pageDisp(WindowWork* wp, float x, float y) {
    const int n = tileCount();
    int nearest = 0, differ = 0, k;
    const int now = portPresetNow(&nearest, &differ);
    char line[128];
    f32 subX = SUB_SCALE * GROW, subY;
    static const GXColor kSub = {0x48, 0x40, 0x38, 0xFF}; /* a caption: dark, not the grey of what can't be chosen */
    winKirinukiGX(wp, 0, x + PANEL_X, y + PANEL_TOP, PANEL_W, PANEL_H);
    text(x + PANEL_X + 20.0f, y + PANEL_TOP - 10.0f, 200.0f, portUiGameScale(0.75f, 0.95f), kHeading, portTrGame("Presets"), 0); /* (Large text: text_scale.h) */
    if (now >= 0) {
        snprintf(line, sizeof(line), portTrGame("Now: %s"), portTrGame(portPresetName(now)));
    } else if (differ == 1) {
        snprintf(line, sizeof(line), portTrGame("Custom: 1 differs from %s"), portTrGame(portPresetName(nearest)));
    } else {
        snprintf(line, sizeof(line), portTrGame("Custom: %d differ from %s"), differ,
                 portTrGame(portPresetName(nearest)));
    }
    text(x + PANEL_X + PANEL_W - 20.0f, y + PANEL_TOP - 13.0f, 300.0f, portUiGameScale(0.62f, 0.8f), kHeading, line, 1);
    /* the tiles' captions: one scale for all of them, on two lines at most (each fitted alone on one, they
       stood in three sizes down to 5 pixels): smaller to the kit's smallest text (PORT_UI_TEXT_MIN) for the
       longest one to fit its two lines, then narrowed across, never smaller */
    subY = SUB_SCALE * GROW;
    for (;;) {
        f32 widest = 0.0f;
        for (k = 0; k < n; k++) {
            char lines[2][PORT_PAUSE_WRAP_LINE];
            const int m = portPauseWrapLines(portTrGame(portPresetTagline(portPresetShown(k))), CELL_W - 40.0f - ICON_W, subY,
                                             lines, 2);
            int i;
            for (i = 0; i < m; i++) {
                const f32 w = (f32)FontGetMessageWidth(lines[i]) * subY;
                widest = w > widest ? w : widest;
            }
        }
        if (widest <= CELL_W - 40.0f - ICON_W || subY <= PORT_UI_TEXT_MIN) {
            subX = widest > CELL_W - 40.0f - ICON_W ? subY * (CELL_W - 40.0f - ICON_W) / widest : subY;
            break;
        }
        subY -= 0.02f;
        subY = subY < PORT_UI_TEXT_MIN ? PORT_UI_TEXT_MIN : subY;
    }
    for (k = 0; k < n; k++) {
        const int p = portPresetShown(k);
        const int here = k == sAt, on = p == now, can = portPresetAvailable(p);
        f32 tx, top;
        if (!tileShown(k)) {
            continue; /* (scrolled out: Large text) */
        }
        tileAt(k, &tx, &top);
        tx += x;
        top += y;
        if (on) { /* in place: a gold frame */
            portUiFlat(tx + 1.0f, top + 1.0f, CELL_W - 6.0f, CELL_H - 2.0f, 0xD8A020FFu, 9.0f);
        }
        /* the kit's tile (port/ui_kit.h: one palette with the other pages'); asked once (A again puts it in
           place): a warmer orange */
        if (here && sArmed == sAt) {
            portUiWindow(tx + 3.0f, top - 1.0f, CELL_W - 10.0f, CELL_H - 6.0f, 0xF8B070FFu, 1.0f, 0.0f);
        } else {
            portUiKey(tx + 3.0f, top - 1.0f, CELL_W - 10.0f, CELL_H - 6.0f, here, 0xFF);
        }
        iconDispGxAlpha(&(Vec){tx + 2.0f + ICON_W, top - CELL_H / 2.0f - 13.0f * GROW, 0.0f}, ICON_DISP_2D,
                        (u16)portPresetItemIcon(portPresetItem(p)), can ? 0xFF : 0x70, 0.8f * GROW);
        text(tx + 22.0f + ICON_W, top - 2.0f, CELL_W - 40.0f - ICON_W, 0.62f * GROW, can ? kBlack : kGrey, portTrGame(portPresetName(p)), 0);
        {
            char lines[2][PORT_PAUSE_WRAP_LINE];
            const int m = portPauseWrapLines(portTrGame(portPresetTagline(p)), (CELL_W - 40.0f - ICON_W) * subY / subX, subY,
                                             lines, 2);
            int i;
            for (i = 0; i < m; i++) { /* (both lines inside: the second clear of the tile's bottom edge and frame) */
                winFontInit();
                winFontSet((Vec){tx + 22.0f + ICON_W, top - 2.0f - 14.0f * GROW - (f32)i * 20.0f * subY, 0.0f}, (Vec){subX, subY, subY},
                           can ? kSub : kGrey, "%s", lines[i]);
            }
        }
    }
}

static const PortPausePage kPresetsPage = {pageOpen, pageMain, pageDisp, pageHelp};

void portPresetsPageOpen(void) {
    portPauseOpenPage(&kPresetsPage, 0);
}
