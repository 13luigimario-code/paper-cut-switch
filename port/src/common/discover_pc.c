/* Finding features (port/include/port/discover.h): the registry, its own state file, and the ready notice. */
#include "port/discover.h"
#include "driver/seqdrv.h"
#include "mario/mario.h"
#include "mario/mario_pouch.h"
#include "port/menu_buttons.h"
#include "mario/mariost.h"
#include "driver/swdrv.h"
#include "evt/evt_story.h"
#include "evt/evt_lottery.h"
#include "port/players.h"
#include "port/brothers.h"
#include "port/fast_travel.h"
#include "port/labs.h"
#include "port/gameplus.h"
#include "port/pm64.h"
#include "port/practice.h"
#include "port/remake_toggle.h"
#include "port/replay.h"
#include "port/settings.h"
#include "port/spm.h"
#include "port/statesync.h"
#include "port/tr.h"
#include "port/ui_kit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NOTICE_FRAMES 360 /* six seconds up, the window's own close after */
#define QUIET_FRAMES 90   /* the quiet moment held this long first: a scene's last line or a door's fade passed */
#define POLL_FRAMES 60

/* The features. Each line is English (a portTr key) and says what it is and where, in plain words. Show me goes to
   the Start menu's Settings page tab, the cursor on the row label (pause_settings_aurora.c's portPauseSettingsGoTo).
   Ready: polled (pollReady) or said by the feature (portDiscoverReady). */
static const PortDiscoverInfo kInfo[] = {
    {"your_games", "Link your own Paper Mario 64, Super Paper Mario or the remake for more: Settings, Games and mods, Your games.",
     "Games and mods", "Link your games", NULL},
    {"pm64_linked", "Your Paper Mario 64 is linked: its partners, bosses and music are in Settings, Games and mods, Paper Mario 64.",
     "Games and mods", "Everything Paper Mario 64", "Needs your own Paper Mario 64 linked: Settings, Games and mods, Your games."},
    {"spm_linked", "Your Super Paper Mario is linked: its music and Pixls are in Settings, Games and mods, Your games.",
     "Games and mods", "Link Super Paper Mario", "Needs your own Super Paper Mario linked: Settings, Games and mods, Your games."},
    /* (the Pixls' own notice and page are spm_pixl_party_pc.c's: it says it with portDiscoverReady("pixls")) */
    {"pixls", "Pixls of your Super Paper Mario can join you: Settings, Games and mods, Your games, Pixls.",
     "Games and mods", "Pixls", "Needs your own Super Paper Mario linked: Settings, Games and mods, Your games."},
    /* (said by pixl_flip3d_pc.c once Tippi is out with Mario) */
    {"flip_3d", "With Tippi out, hold {X} to flip the view to 3D, as in Super Paper Mario.",
     "Games and mods", "Flip to 3D", "Needs Tippi out with Mario: the Pixls on, Tippi in Goombella's place."},
    /* (the remake look in three: its characters and menus on once linked, its rooms Experimental; the rooms stashed
       in 0.6.0, labs.h PORT_REMAKE_ROOMS: no word of them) */
#if PORT_REMAKE_ROOMS
    {"remake_look", "Your remake's files are linked: its characters and menus are on, and its rooms can join them. Settings, Graphics.",
#else
    {"remake_look", "Your remake's files are linked: its characters and menus are on. Settings, Graphics.",
#endif
     "Graphics", "Remake characters",
     "Needs the files of your own remake linked: Settings, Games and mods, Your games."},
#if PORT_REMAKE_ROOMS
    /* (Auto stepped down after measuring the first remake room: remake_look.cpp; said by it, once) */
    {"remake_auto_rooms", "Remake rooms set to lighter, to keep this device smooth: Settings, Graphics.", "Graphics",
     "Remake rooms", "Needs Remake rooms on Auto."},
    {"remake_auto_rooms_off", "Remake rooms set to their base light, to keep this device smooth: Settings, Graphics.",
     "Graphics", "Remake rooms", "Needs Remake rooms on Auto."},
#endif
    {"remake_auto_chars", "Remake characters set to lighter, to keep this device smooth: Settings, Graphics.",
     "Graphics", "Remake characters", "Needs Remake characters on Auto."},
    {"play_as", "Play as Luigi, Peach or Bowser: Settings, Adventure, Style and hero, Play as.", "Adventure", "Play as",
     NULL, "playable_luigi"},
    {"brothers", "Brothers mode: Luigi comes along on the adventure, for one player or two. Settings, Multiplayer.",
     "Multiplayer", "Brothers mode", NULL, "brothers_mode"},
    {"item_wheel", "Hold {Z} in the field (or {R}) for the item wheel: point at an item and let go.", "Controls",
     "Item wheel", NULL},
    /* (off by default, no ROM needed since 0.6.0: on counts as used) */
    {"spin_dash", "Spin Dash: a tap of {L} and Mario dashes forward spinning. Settings, Adventure.", "Adventure",
     "Spin Dash", NULL, "pm64_spin"},
    /* (no key: Sprint is on by default; used once it is held, gameplus2_pc.c) */
    {"sprint", "Hold {BOOST} to sprint: Mario runs faster. Settings, Helpers, Travel and maps.", "Helpers", "Sprint", NULL},
    {"partner_wheel", "Hold {SWAP} for the partner wheel: point at a partner and let go.",
     "Controls", "Partner wheel", "Needs two partners."},
    {"photo_mode", "{PHOTO}: Photo mode, the game held still, the camera all the way round, a picture taken. Settings, Tools, Editors.",
     "Tools", "Photo mode", NULL},
    {"fast_travel", "Fast travel: go to a place you've been from the Journal's map. Settings, Helpers, Travel and maps.",
     "Helpers", "Fast travel", "Needs a few places visited."},
    {"special_places", "More rooms can join the Journal map's Special places: Settings, Helpers, Travel and maps.", "Helpers",
     "More Special places", NULL, "special_more"},
    /* (off by default, each its own switch: Show me lands on the switch, kLabs' name for it) */
    {"scrapbook", "The Scrapbook keeps a picture of each of the story's big moments: Settings, Journal, Progress.",
     "Journal", "Scrapbook", NULL, "lab_scrapbook"},
    {"inn_chats", "Partners can chat about the chapter while Mario sleeps at an inn: Settings, Extras, Just for fun.",
     "Extras", "Partner chats at inns", NULL, "lab_inn_chats"},
    {"legend_rank", "Legend rank: a fourth partner rank after Ultra, a new move for each partner. Settings, Helpers, Partners and badges.",
     "Helpers", "Legend rank", NULL, "rules_legend_rank"},
    {"badge_builder", "Combine two badges into one that does both: Settings, Extras, New badges and dishes.",
     "Extras", "Fuse badges", NULL, "badge_builder"},
    {"badge_draft", "Badge draft: each chapter's title card offers three badges to pick one from. Settings, Adventure, Twists.",
     "Adventure", "Badge draft", NULL, "remix_badge_draft"},
    {"remix", "Remix: new enemy groups, traits and bosses with new phases in the story. Settings, Adventure, Twists.",
     "Modes", "Modes shown/Remix", NULL, "lab_remix_v2"},
    /* (story points: after chapter 3, after the credits) */
    {"after_story", "Small changes after the story: the Moon cannon, Rawk Hawk in the locker room, dusk rides on the Excess Express. Settings, Extras, After the story.",
     "Extras", "After-the-story touches", "Needs chapter 3 cleared.", "pg_rawk_hawk"},
    {"directors_cut", "The Director's Cut: new rooms and changes after the credits. Settings, Adventure, Twists.",
     "Adventure", "Director's Cut", "Needs the story cleared.", "directors_cut"},
    {"chapters2", "Chapter select: each chapter's stamp, best time and a fair kit. Settings, Modes, Story.",
     "Modes", "Chapter select", "Needs the story cleared.", NULL},
    {"exhibition_medals", "Champions' medals: three medals a team in the exhibition matches, and a gauntlet. Settings, Modes, Battles.",
     "Modes", "Champions' medals", "Needs the story cleared.", "lab_exhibition_medals"},
    /* (playing with others) */
    {"split_screen", "With players apart in co-op, the screen can split in two: Settings, Multiplayer, Co-op.",
     "Multiplayer", "Split screen", "Needs a second player.", "split_screen"},
    {"echoes", "Paper echoes: faint shapes of other players passing through your room. Settings, Multiplayer.",
     "Multiplayer", "Paper echoes", NULL, "paper_echoes"},
    {"online_rooms", "A room can go on without its host, be passed to a guest, or let each play their own game: Settings, Multiplayer.",
     "Multiplayer", "Pass the room", "Needs an online room played.", "lab_handoff"},
    /* (other ways to play) */
    {"randomizer", "A shuffled adventure on a new file: items and badges in new places. Settings, Adventure, Randomizer.",
     "Adventure", "Built-in randomizer", NULL},
    {"archipelago", "Archipelago: one adventure shared with other games and players, no mod needed. Settings, Adventure, Randomizer.",
     "Adventure", "Archipelago", NULL},
    /* (the ambers: there in Settings, but nothing in the game says so) */
    {"accessibility", "Help with action commands, text size, reading aloud and more: Settings, Accessibility.",
     "Accessibility", "Action commands: attacks", NULL},
    {"mods", "Mods and texture packs from the mods folder: Settings, Games and mods, Mods.", "Games and mods", "Texture packs", NULL},
    {"bros_attacks", "Bros. Attacks: Mario and Luigi's combo moves, from the Bros. entry in battle. Settings, Multiplayer.",
     "Multiplayer", "Bros. Attacks", "Needs Brothers mode on."},
    {"curtain_call", "The cast can take a bow after the credits, your adventure summed up: Settings, Modes, Story.",
     "Modes", "Modes shown/Curtain call", "Needs chapter 8 reached.", "lab_curtain_call"},
    /* (a ticket held: the prizes take real days; the editor sets the next draw, no clock change: Discord 11-26) */
    {"lottery", "No need to change your clock for the Happy Lottery: Settings, Tools, Edit the file, Lottery editor.",
     "Tools", "Lottery editor", "Needs a lottery ticket."},
    /* (Tools > Edit the file's Items: a tester found it only by search, Discord #testers 11-26; used once one is given,
       practice_tools_pc.c) */
    {"item_editor", "Give Mario any item, badge or key item (counts as practice): Settings, Tools, Edit the file, Items.",
     "Tools", "Items", NULL},
};
#define COUNT ((int)(sizeof(kInfo) / sizeof(kInfo[0])))

enum { READY = 1, TOLD = 2, LOOKED = 4, USED = 8 };
static unsigned char sState[COUNT];
static int sLoaded;
static int sShown = -1; /* -1 none; else how many the notice up tells */
static char sText[320];
static int sAge, sQuiet, sPollAt, sFrame, sNotices;
static const char* sWhy; /* why the ready ones wait (the log, once each change) */

int portDiscoverCount(void) {
    return COUNT;
}

const PortDiscoverInfo* portDiscoverAt(int i) {
    return i >= 0 && i < COUNT ? &kInfo[i] : NULL;
}

int portDiscoverFind(const char* id) {
    int i;
    for (i = 0; id != NULL && i < COUNT; i++) {
        if (strcmp(kInfo[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

static void path(char* out, size_t size) {
    const char* dir = portPracticeUserDir();
    snprintf(out, size, "%s/discover.txt", dir != NULL && dir[0] != '\0' ? dir : ".");
}

/* discover.txt: a line per feature with any mark, "<id> <marks>" (READY 1, TOLD 2, LOOKED 4, USED 8) */
static void load(void) {
    char p[512], line[128], id[64];
    unsigned marks;
    FILE* f;
    if (sLoaded) {
        return;
    }
    sLoaded = 1;
    path(p, sizeof(p));
    f = fopen(p, "r");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        if (sscanf(line, "%63s %u", id, &marks) == 2) {
            const int i = portDiscoverFind(id);
            if (i >= 0) {
                sState[i] = (unsigned char)(marks & 15u);
            }
        }
    }
    fclose(f);
}

static void save(void) {
    char p[512];
    FILE* f;
    int i;
    path(p, sizeof(p));
    f = fopen(p, "w");
    if (f == NULL) {
        return;
    }
    fprintf(f, "# Paper Cut: features found (Things to try, the ready notices). Delete to start again.\n");
    for (i = 0; i < COUNT; i++) {
        if (sState[i] != 0) {
            fprintf(f, "%s %u\n", kInfo[i].id, (unsigned)sState[i]);
        }
    }
    fclose(f);
}

static void mark(const char* id, unsigned what, const char* said) {
    const int i = portDiscoverFind(id);
    load();
    if (i < 0) {
        printf("[discover] %s %s: not listed\n", said, id != NULL ? id : "(null)");
        fflush(stdout);
        return;
    }
    if (sState[i] & what) {
        static unsigned char sSaid[COUNT]; /* (said once a session: the poll asks every second) */
        if (what == READY && (sState[i] & TOLD) && !sSaid[i]) {
            sSaid[i] = 1;
            printf("[discover] ready %s: told already\n", id);
            fflush(stdout);
        }
        return;
    }
    sState[i] |= (unsigned char)what;
    save();
    printf("[discover] %s %s\n", said, id);
    fflush(stdout);
}

void portDiscoverReady(const char* id) {
    mark(id, READY, "ready");
}

void portDiscoverUsed(const char* id) {
    mark(id, USED, "used");
}

void portDiscoverLooked(const char* id) {
    mark(id, LOOKED, "looked at");
}

int portDiscoverIsReady(int i) {
    load();
    return i >= 0 && i < COUNT && (sState[i] & READY) != 0;
}

int portDiscoverIsUsed(int i) {
    load();
    return i >= 0 && i < COUNT && (sState[i] & USED) != 0;
}

int portDiscoverIsLooked(int i) {
    load();
    return i >= 0 && i < COUNT && (sState[i] & LOOKED) != 0;
}

int portDiscoverNewCount(void) {
    int i, n = 0;
    load();
    for (i = 0; i < COUNT; i++) {
        n += (sState[i] & (READY | LOOKED | USED)) == READY;
    }
    return n;
}

void portDiscoverReset(void) {
    int i;
    load();
    for (i = 0; i < COUNT; i++) {
        sState[i] &= READY;
    }
    save();
    printf("[discover] shown again from now\n");
    fflush(stdout);
}

int portDiscoverShowing(void) {
    return sShown >= 0;
}

/* the notices may show: the setting on, not online or in a replay, and the tests' rule */
static int allowed(void) {
    static int sRule = -1; /* 1 tests that warp to a map: none, unless $TTYD_DISCOVER=1 */
    static int* sOn;
    if (sRule < 0) {
        const char* force = getenv("TTYD_DISCOVER");
        /* (as What's new: tests, $TTYD_FAST or $TTYD_MAP, see none unless they ask; every test run has TTYD_FAST,
           and another feature's row reaching Rogueport would see the polled ones' notice over its pictures) */
        sRule = force != NULL ? atoi(force) == 0 : getenv("TTYD_MAP") != NULL || getenv("TTYD_FAST") != NULL;
        sOn = portSettingsDeclare("discover_notices", 1, 0, 1);
    }
    return !sRule && (sOn == NULL || *sOn) && !portStateSyncOn() && !portReplayActive();
}

/* why now is no quiet moment (NULL: it is one) */
static const char* busy(void) {
    if (seqGetSeq() != SEQ_GAME || gp == NULL) {
        return "not in the game";
    }
    if (gp->inBattle) {
        return "a battle";
    }
    /* (the system level is a menu's or a scene's; a talk's message window holds Mario by the menu layer and the
       Start menu's own refusal, marioCheckMenuDisable) */
    if (marioStGetSystemLevel() != 0 || portMenuLayerOn(0) || marioCheckMenuDisable()) {
        return "a scene, a message or a menu";
    }
    if (portDiscoverOthersUp()) {
        return "another notice";
    }
    return NULL;
}

/* features whose own check says they're ready (both backends' own: a game linked...) */
static void pollReady(void) {
    /* (the ones every game has: once Mario has reached Rogueport, past the prologue's first scenes) */
    if (seqGetSeq() == SEQ_GAME && gp != NULL && strncmp(gp->currentMapName, "gor_", 4) == 0) {
        portDiscoverReady("your_games");
        portDiscoverReady("play_as");
        portDiscoverReady("brothers");
        portDiscoverReady("item_wheel");
        portDiscoverReady("spin_dash");
        portDiscoverReady("photo_mode");
        portDiscoverReady("item_editor");
        portDiscoverReady("special_places");
        portDiscoverReady("scrapbook");
        portDiscoverReady("inn_chats");
        portDiscoverReady("legend_rank");
        portDiscoverReady("badge_builder");
        portDiscoverReady("badge_draft");
        portDiscoverReady("remix");
        portDiscoverReady("echoes");
        portDiscoverReady("randomizer");
        portDiscoverReady("archipelago");
        portDiscoverReady("accessibility");
        portDiscoverReady("mods");
    }
    if (seqGetSeq() == SEQ_GAME && gp != NULL) {
        const s32 story = swStoryPeek();
        if (story >= STORY_STG3_END_TO_STAGE_4) {
            portDiscoverReady("after_story");
        }
        if (story >= STORY_STG8_END_AFTER_THE_BATTLE) {
            portDiscoverReady("directors_cut");
            portDiscoverReady("chapters2");
            portDiscoverReady("exhibition_medals");
        }
        if (story >= STORY_STG8_00_START) {
            portDiscoverReady("curtain_call");
        }
        if (portBrothersOn()) {
            portDiscoverReady("bros_attacks");
        }
        if (portGameplus("walk_boost")) {
            portDiscoverReady("sprint"); /* (from the first field: Mario walks from the start) */
        }
        if (portCoopPlayers() >= 2) {
            portDiscoverReady("split_screen");
        }
        if (portStateSyncOn()) {
            portDiscoverReady("online_rooms");
        }
        if (gp->lotteryInfo.flags & LOTTERY_FLAG_TICKET) { /* (a ticket bought from Lucky) */
            portDiscoverReady("lottery");
        }
    }
    if (portPm64Linked()) {
        portDiscoverReady("pm64_linked");
    }
    if (portSpmLinked()) {
        portDiscoverReady("spm_linked");
    }
    if (portRemakeLookAvailable()) {
        portDiscoverReady("remake_look");
    }
    if (portTravelOn()) {
        portDiscoverReady("fast_travel");
    }
    if (seqGetSeq() == SEQ_GAME && pouchGetPtr() != NULL) { /* (two partners: the partner wheel has a choice) */
        const PouchData* pouch = pouchGetPtr();
        int k, joined = 0;
        for (k = 1; k < 8; k++) {
            joined += (pouch->partyData[k].flags & POUCH_PARTY_FLAG_JOINED) != 0;
        }
        if (joined >= 2) {
            portDiscoverReady("partner_wheel");
        }
    }
    { /* (one turned on from its own row: used, out of Things to try) */
        int i;
        for (i = 0; i < COUNT; i++) {
            const int* v = kInfo[i].key != NULL ? portSettingsFind(kInfo[i].key) : NULL;
            if (v != NULL && *v != 0 && !(sState[i] & USED)) {
                portDiscoverUsed(kInfo[i].id);
            }
        }
    }
    portDiscoverPoll();
}

/* tests: $TTYD_DISCOVER_READY="id,id@frames,..." each ready at its frame of the field (1 by default); and
   $TTYD_DISCOVER_POLL=0 keeps the registry's own checks out (only the listed ones ready) */
static void testReady(void) {
    static const char* sList;
    static int sRead;
    char id[64];
    const char* p;
    if (!sRead) {
        sRead = 1;
        sList = getenv("TTYD_DISCOVER_READY");
    }
    for (p = sList; p != NULL && *p != '\0';) {
        const char* end = strchr(p, ',');
        const size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
        const char* at;
        int when = 1;
        snprintf(id, sizeof(id), "%.*s", (int)(n < sizeof(id) ? n : sizeof(id) - 1), p);
        at = strchr(id, '@');
        if (at != NULL) {
            when = atoi(at + 1);
            id[at - id] = '\0';
        }
        if (sFrame == when) {
            portDiscoverReady(id);
        }
        p = end != NULL ? end + 1 : p + n;
    }
}

void portDiscoverFrame(void) {
    static int sPollOn = -1;
    const char* why;
    int i, waiting = 0, first = -1;
    load();
    if (seqGetSeq() == SEQ_GAME && gp != NULL && !gp->inBattle) {
        sFrame++;
        testReady();
    }
    if (sPollOn < 0) {
        const char* e = getenv("TTYD_DISCOVER_POLL");
        sPollOn = e == NULL || atoi(e) != 0;
    }
    if (sPollOn && --sPollAt <= 0) {
        sPollAt = POLL_FRAMES;
        pollReady();
    }
    if (sShown >= 0) {
        if (++sAge >= NOTICE_FRAMES || busy() != NULL || !allowed()) {
            printf("[discover] notice gone after %d frames%s\n", sAge, sAge >= NOTICE_FRAMES ? "" : " (its moment over)");
            fflush(stdout);
            sShown = -1;
        } else {
            /* at the top, by the screen and its safe area alone (PORT_UI_FIXED, the rule: never moved or
               rewrapped for touch controls); one window, its text made already in the menu language */
            portUiPostNotice("discover", PORT_UI_AT_TOP, PORT_UI_FIXED | (sAge == 1 ? PORT_UI_SOUND : 0), sText);
        }
        return;
    }
    for (i = 0; i < COUNT; i++) {
        if ((sState[i] & (READY | TOLD | USED)) == READY) {
            if (first < 0) {
                first = i;
            }
            waiting++;
        }
    }
    if (waiting == 0 || !allowed()) {
        sQuiet = 0;
        return;
    }
    why = busy();
    if (why != NULL) {
        if (why != sWhy) {
            printf("[discover] %d waiting: %s\n", waiting, why);
            fflush(stdout);
        }
        sWhy = why;
        sQuiet = 0;
        return;
    }
    sWhy = NULL;
    if (++sQuiet < QUIET_FRAMES) {
        return;
    }
    /* one window for all that wait: one says its own line, several say how many and where they are */
    if (waiting == 1) {
        snprintf(sText, sizeof(sText), "%s", portTrGame(kInfo[first].line));
    } else {
        snprintf(sText, sizeof(sText), portTrGame("%d new things to try: Settings, General, Things to try."), waiting);
    }
    for (i = 0; i < COUNT; i++) {
        if ((sState[i] & (READY | TOLD | USED)) == READY) {
            sState[i] |= TOLD;
            printf("[discover] told %s\n", kInfo[i].id);
        }
    }
    save(); /* (once: a crash or a closed window doesn't bring it back) */
    sNotices++;
    printf("[discover] notice #%d (%d): %s\n", sNotices, waiting,
           waiting == 1 ? kInfo[first].line : "%d new things to try: Settings, General, Things to try.");
    fflush(stdout);
    sShown = waiting;
    sAge = 0;
    sQuiet = 0;
}
