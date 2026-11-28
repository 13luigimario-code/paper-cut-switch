/* Archipelago without the TTYD AP mod: the game's side (port/include/port/ap_native.h,
 * docs/ARCHIPELAGO.md). Written from the decomp and the TTYD apworld's public item table
 * (its ids and rom_ids are facts it publishes, MIT); nothing here comes from the TTYD AP mod. */
#include "port/ap_native.h"
#include "driver/seqdrv.h"
#include "driver/swdrv.h"
#include "mario/mario.h"
#include "mario/mario_party.h"
#include "mario/mario_pouch.h"
#include "data/item_data.h"
#include "driver/itemdrv.h"
#include "manager/evtmgr.h"
#include "mario/mariost.h"
#include "evt/evt_story.h"
#include "evt/evt_cmd.h"
#include "win/win_main.h"
#include "port/save_words.h"
#include "port/open_world.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int sOn;
static int sInside; /* in our own pouchGetItem call: the game's path, no second look */
static void (*sPickup)(int item, long long location);

void portApNativeSet(int on) {
    /* the remote item (the game's unused 0x71) drawn as an AP item while on: a field item, a shop
       shelf (its own icon put back after; the open world names it a partner's in its own files) */
    static u16 sRemoteIcon;
    static int sSwapped;
    ItemData* remote = &itemDataTable[PORT_AP_ROM_REMOTE];
    if (on && !sSwapped) {
        sRemoteIcon = remote->icon_id;
        remote->icon_id = PORT_ICON_AP;
        sSwapped = 1;
    } else if (!on && sSwapped) {
        if (remote->icon_id == PORT_ICON_AP) {
            remote->icon_id = sRemoteIcon;
        }
        sSwapped = 0;
    }
    sOn = on != 0;
}

int portApNativeOn(void) {
    return sOn;
}

void portApNativeSetPickup(void (*pickup)(int item, long long location)) {
    sPickup = pickup;
}

/* --- where an item comes from --- */

/* the area's places: their words' addresses (sorted) and locations */
static const unsigned long long* sWatchAddr;
static const long long* sWatchLoc;
static int sWatchCount;
static long long (*sByFlag)(int gswf);

void portApNativeWatch(const unsigned long long* addresses, const long long* locations, int count,
                       long long (*byFlag)(int gswf)) {
    sWatchAddr = addresses;
    sWatchLoc = locations;
    sWatchCount = addresses != NULL && locations != NULL ? count : 0;
    sByFlag = byFlag;
}

/* the first place whose word is in [from, to) (-1: none) */
static long long placeIn(uintptr_t from, uintptr_t to) {
    int lo = 0, hi = sWatchCount;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (sWatchAddr[mid] < (unsigned long long)from) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < sWatchCount && sWatchAddr[lo] < (unsigned long long)to ? sWatchLoc[lo] : -1;
}

long long portApWordPlace(const void* word) {
    return word != NULL ? placeIn((uintptr_t)word, (uintptr_t)word + 1) : -1;
}

/* Events marked as giving a place's item: by the event (and its id, as entries are reused), the
 * place, and the command after the one whose arguments held its word (NULL: a shop's pick) */
#define TAINTS 32
typedef struct Taint {
    const EventEntry* entry;
    s32 id;
    long long place;
    const void* after;
} Taint;
static Taint sTaints[TAINTS];
static int sTaintNext;
static EventEntry* sRunning; /* the event whose commands run now (evtmgr.c), or NULL */

static Taint* taintOf(const EventEntry* entry) {
    int i;
    for (i = 0; entry != NULL && i < TAINTS; i++) {
        if (sTaints[i].entry == entry && sTaints[i].id == entry->eventId) {
            return &sTaints[i];
        }
    }
    return NULL;
}

static void taint(EventEntry* entry, long long place, const void* after) {
    Taint* t = taintOf(entry);
    if (t == NULL) {
        t = &sTaints[sTaintNext];
        sTaintNext = (sTaintNext + 1) % TAINTS;
    }
    t->entry = entry;
    t->id = entry->eventId;
    t->place = place;
    t->after = after;
}

void portApEvtBegin(struct EventEntry* entry) {
    sRunning = entry;
}

void portApEvtEnd(void) {
    sRunning = NULL;
}

void portApEvtCommand(struct EventEntry* entry, const void* args, int count) {
    long long place;
    if (!sOn || sWatchCount == 0 || entry == NULL || args == NULL || count <= 0) {
        return;
    }
    place = placeIn((uintptr_t)args, (uintptr_t)((const EvtWord*)args + count));
    if (place >= 0) {
        taint(entry, place, entry->nextCommand);
    }
}

void portApEvtTaint(struct EventEntry* entry, const void* word) {
    const long long place = portApWordPlace(word);
    if (sOn && entry != NULL && place >= 0) {
        taint(entry, place, NULL);
    }
}

/* the place the running event (or one waiting on it, up the chain) gives; now: only one the
 * running event's current command read */
static long long runningPlace(int now) {
    const EventEntry* e = sRunning;
    int depth;
    for (depth = 0; e != NULL && depth < 8; depth++, e = e->waitingEvent) {
        const Taint* t = taintOf(e);
        if (t != NULL) {
            if (now && (depth > 0 || t->after != e->nextCommand)) {
                return -1;
            }
            return t->place;
        }
    }
    return -1;
}

/* field items and their places */
#define MADE 64
typedef struct Made {
    const ItemEntry* entry;
    s32 itemId;
    long long place;
} Made;
static Made sMade[MADE];
static int sMadeNext;
static const ItemEntry* sPickingUp;

static Made* madeOf(const ItemEntry* entry) {
    int i;
    for (i = 0; entry != NULL && i < MADE; i++) {
        if (sMade[i].entry == entry) {
            return sMade[i].itemId == entry->itemId && (entry->flags & ITEM_FLAG_USED) ? &sMade[i] : NULL;
        }
    }
    return NULL;
}

void portApItemMade(struct ItemEntry* entry) {
    long long place = -1;
    Made* m = NULL;
    int i;
    if (!sOn || entry == NULL) {
        return;
    }
    /* its saved flag first (a place's own), then the script word of the command making it, then the
       word its event read before (an item put in a variable first) */
    if ((entry->flags & ITEM_FLAG_COLLECT_GSWF) && entry->collectFlag >= 0 && sByFlag != NULL) {
        place = sByFlag(entry->collectFlag);
    }
    if (place < 0) {
        place = runningPlace(1);
    }
    if (place < 0) {
        place = runningPlace(0);
    }
    for (i = 0; i < MADE && m == NULL; i++) {
        if (sMade[i].entry == entry) {
            m = &sMade[i];
        }
    }
    if (m == NULL) {
        m = &sMade[sMadeNext];
        sMadeNext = (sMadeNext + 1) % MADE;
    }
    m->entry = entry;
    m->itemId = entry->itemId;
    m->place = place;
}

void portApItemPickup(struct ItemEntry* entry) {
    sPickingUp = entry;
}

long long portApItemPlace(const struct ItemEntry* entry) {
    const Made* m = madeOf(entry);
    return m != NULL ? m->place : -1;
}

/* the place of the item being given now: the field item picked up, or the running event's */
static long long placeNow(void) {
    if (sPickingUp != NULL) {
        return portApItemPlace(sPickingUp);
    }
    return runningPlace(0);
}

/* --- places the game gives anew (GitHub #106; port/include/port/ap_native.h) --- */
#define ONCE 64
typedef struct Once {
    const void* word;
    int gswf;
    int item;
    int before;
} Once;
static Once sOnce[ONCE];
static int sOnceCount;
static char sOnceArea[16];

void portApOnceAdd(const char* area, const void* word, int gswf, int item, int before) {
    int i;
    if (area == NULL || word == NULL) {
        return;
    }
    if (strncmp(sOnceArea, area, sizeof(sOnceArea)) != 0) {
        /* (another area's words: in a module build its memory may be this one's now) */
        sOnceCount = 0;
        snprintf(sOnceArea, sizeof(sOnceArea), "%s", area);
    }
    for (i = 0; i < sOnceCount && sOnce[i].word != word; i++) {
    }
    if (i < sOnceCount) {
        /* a second writer over the first (Aurora: ttyd_ap.cpp's place, then the open world's): the word's
           own item is still the first one's before; back to it, the place is the game's own again */
        if (item == sOnce[i].before) {
            sOnce[i] = sOnce[--sOnceCount];
            return;
        }
        sOnce[i].gswf = gswf;
        sOnce[i].item = item;
        return;
    }
    if (sOnceCount == ONCE) {
        return;
    }
    sOnceCount++;
    sOnce[i].word = word;
    sOnce[i].gswf = gswf;
    sOnce[i].item = item;
    sOnce[i].before = before;
}

int portApOnceItem(const void* word, int item, int handed, int* collectFlag) {
    int i;
    for (i = 0; i < sOnceCount; i++) {
        const Once* o = &sOnce[i];
        if (o->word != word || o->item != item) {
            continue;
        }
        if (swGet(o->gswf)) {
            printf("[ap] once: GSWF %d's place already found: %s\n", o->gswf, handed ? "the game's own item" : "not made");
            fflush(stdout);
            return handed ? o->before : 0;
        }
        if (collectFlag != NULL) {
            *collectFlag = GSWF(o->gswf);
        }
        return item;
    }
    return item;
}

int portApOnceSoldOut(const void* word, int item) {
    int i;
    for (i = 0; i < sOnceCount; i++) {
        if (sOnce[i].word == word && sOnce[i].item == item) {
            return swGet(sOnce[i].gswf) ? 1 : 0;
        }
    }
    return 0;
}

/* --- another world's item, as shown --- */
static const char* (*sRemoteText)(long long location, int help);

void portApNativeSetRemoteText(const char* (*text)(long long location, int help)) {
    sRemoteText = text;
}

static const char* remoteText(long long place, int help) {
    return sOn && place >= 0 && sRemoteText != NULL ? sRemoteText(place, help) : NULL;
}

const char* portApItemRemoteName(const struct ItemEntry* entry) {
    return entry != NULL && entry->itemId == PORT_AP_ROM_REMOTE ? remoteText(portApItemPlace(entry), 0) : NULL;
}

const char* portApItemRemoteHelp(const struct ItemEntry* entry) {
    return entry != NULL && entry->itemId == PORT_AP_ROM_REMOTE ? remoteText(portApItemPlace(entry), 1) : NULL;
}

const char* portApWordRemoteName(const void* word) {
    return word != NULL && *(const s32*)word == PORT_AP_ROM_REMOTE ? remoteText(portApWordPlace(word), 0) : NULL;
}

const char* portApWordRemoteHelp(const void* word) {
    return word != NULL && *(const s32*)word == PORT_AP_ROM_REMOTE ? remoteText(portApWordPlace(word), 1) : NULL;
}

int portApNativeRemoteIcon(unsigned int iconId) {
    return iconId == PORT_ICON_AP;
}

static int inFile(void) {
    const int seq = seqGetSeq();
    return seq == SEQ_GAME || seq == SEQ_BATTLE;
}

/* the apworld's partner items (rom_id) to the partners */
static PartyId partnerOf(int item) {
    switch (item) {
    case 0x37: return PARTNER_GOOMBELLA;
    case 0x38: return PARTNER_KOOPS;
    case 0x39: return PARTNER_FLURRIE;
    case 0x3A: return PARTNER_YOSHI;
    case 0x3B: return PARTNER_VIVIAN;
    case 0x6F: return PARTNER_BOBBERY;
    case 0x70: return PARTNER_MSMOWZ;
    }
    return PARTNER_NONE;
}

static int bitCount(unsigned v) {
    int n = 0;
    for (; v != 0; v &= v - 1) {
        n++;
    }
    return n;
}

static int give(int item) {
    int ok;
    sInside = 1;
    ok = pouchGetItem((ItemType)item) ? 1 : 0;
    sInside = 0;
    return ok;
}

/* the ids the apworld gives a meaning of its own; 1 when handled (ok says whether it went in) */
static int special(int item, int* ok) {
    PouchData* pouch = pouchGetPtr();
    const PartyId partner = partnerOf(item);
    *ok = 1;
    if (partner != PARTNER_NONE) {
        partyJoin(partner);
        return 1;
    }
    if (item == PORT_AP_ROM_TEN_COINS) {
        pouchAddCoin(10);
        return 1;
    }
    if (item == PORT_AP_ROM_REMOTE) {
        return 1; /* another world's: the client sent the check (sPickup) */
    }
    if (item == PORT_AP_ROM_BRIEFCASE) {
        *ok = give(ITEM_BRIEFCASE);
        return 1;
    }
    /* progressive: boots and hammer once Mario has the first ones (a new file's own give is the plain one) */
    if (item == ITEM_BOOTS && pouch->jumpLevel >= 1) {
        *ok = give(pouch->jumpLevel >= 2 ? ITEM_ULTRA_BOOTS : ITEM_SUPER_BOOTS);
        return 1;
    }
    if (item == ITEM_HAMMER && pouch->hammerLevel >= 1) {
        *ok = give(pouch->hammerLevel >= 2 ? ITEM_ULTRA_HAMMER : ITEM_SUPER_HAMMER);
        return 1;
    }
    /* a Crystal Star by itself (not its chapter's scene): its Star Power and a bar of Star Power with it */
    if (item >= ITEM_DIAMOND_STAR && item <= ITEM_CRYSTAL_STAR) {
        const u16 bit = (u16)(1u << (item - ITEM_DIAMOND_STAR + 1));
        if (!pouchCheckItem((u32)item)) {
            *ok = give(item);
        }
        if (!(pouch->starPowersObtained & bit)) {
            pouch->starPowersObtained |= bit;
            pouch->maximumSP = (s16)(100 * bitCount(pouch->starPowersObtained));
            pouch->currentSP = pouch->maximumSP;
        }
        return 1;
    }
    return 0;
}

int portApGetItem(int item) {
    int ok;
    if (!sOn || sInside || !inFile()) {
        return 0;
    }
    if (sPickup != NULL) {
        sPickup(item, placeNow());
    }
    return special(item, &ok);
}

int portApNativeGive(int item) {
    int ok;
    if (special(item, &ok)) {
        return ok;
    }
    return give(item);
}

/* Mario himself in the field with control: not a battle, a map change on its way, or Peach or
 * Bowser in an intermission (their scenes run on Mario's pouch and story) */
static int marioFree(void) {
    const MarioWork* m = marioGetPtr();
    return seqGetSeq() == SEQ_GAME && !seqCheckSeq() && !gp->inBattle && m != NULL && m->characterId == 0 &&
           marioChkCtrl();
}

int portApNativeCanGive(void) {
    return marioFree();
}

int portApNativeStars(void) {
    int n = 0, i;
    for (i = ITEM_DIAMOND_STAR; i <= ITEM_CRYSTAL_STAR; i++) {
        n += pouchCheckItem((u32)i) ? 1 : 0;
    }
    return n;
}

int portApNativeStory(void) {
    /* an open-world file (chapters in any order): the palace's own story, wherever Mario is (Rogueport
       keeps its own: open_world_pc.c) */
    if (portOpenOn()) {
        return portOpenChapterStory(8);
    }
    return swByteGet(0);
}

/* --- chapters in any order --- */
static int (*sOpenArm)(char* seed, int seedMax, int* doorStars);

void portApNativeSetOpenArm(int (*arm)(char* seed, int seedMax, int* doorStars)) {
    sOpenArm = arm;
}

int portApNativeOpenArm(char* seed, int seedMax, int* doorStars) {
    return sOpenArm != NULL ? sOpenArm(seed, seedMax, doorStars) : 0;
}

int portApNativeGameOver(void) {
    return seqGetSeq() == SEQ_GAME_OVER;
}

/* A DeathLink in goes through the game's own Game Over in the field: Mario's HP to 0, and
 * mario.c's marioMainEnd (its "HP 0: Game Over" check, the one a field hazard's last hit reaches)
 * starts the sequence on his next frame, with its fade, its music, and the Retry features that
 * watch it. Not straight into SEQ_GAME_OVER from here: that skipped the field's own end of frame. */
int portApNativeKill(void) {
    PouchData* pouch = pouchGetPtr();
    if (!marioFree() || pouch == NULL) {
        return 0;
    }
    pouch->currentHP = 0;
    return 1;
}

/* --- the seed's game rules (docs/ARCHIPELAGO.md, "Game options") --- */
static int sSkipInterludes, sPalaceSkip;

void portApNativeRules(int skipInterludes, int palaceSkip) {
    sSkipInterludes = skipInterludes != 0;
    sPalaceSkip = palaceSkip != 0;
}

int portApNativeSkipInterludes(void) {
    return sOn && sSkipInterludes;
}

void portApNativeMapChange(const char** map, const char** bero) {
    /* Palace skip: the Thousand-Year Door opens onto the throne room's antechamber (las_28, where
       Peach's scene and then Grodus wait from STORY_STG8_14_LOCK), not the palace's first hall. The
       first time through the door the way is chapter 8's title card (sys_01's evt_start, "stg_8"),
       after that tik_05's own door: both lead to las_00 (in an open-world file the card's room reads
       chapter 8's story, open_world_pc.c) */
    if (!sOn || !sPalaceSkip || map == NULL || *map == NULL || strcmp(*map, "las_00") != 0 ||
        (strncmp(gp->currentMapName, "tik_", 4) != 0 && strncmp(gp->currentMapName, "sys_", 4) != 0) ||
        swByteGet(GSW_STORY_PROGRESS) >= STORY_STG8_14_LOCK) {
        return;
    }
    swByteSet(GSW_STORY_PROGRESS, STORY_STG8_14_LOCK);
    *map = "las_28";
    *bero = "w_bero";
    printf("[ap] palace skip: las_00 -> las_28\n");
    fflush(stdout);
}

int portApNativeRecipesCooked(void) {
    int i, n = 0;
    for (i = WIN_RECIPE_MIN; i < ITEM_MAX; i++) {
        if (itemDataTable[i].type_sort_order != -1 && swGet(WIN_RECIPE_COOKED_SW(i - WIN_RECIPE_MIN))) {
            n++;
        }
    }
    return n;
}

void portApNativeOpenWestside(void) {
    /* Zess T. stands aside as she does once her lens is delivered (gor_01.c's nancy_init) */
    if (sOn && !swGet(GSWF_GOR01_LENS_DELIVERED)) {
        swSet(GSWF_GOR01_LENS_DELIVERED);
        printf("[ap] open Westside: Zess T. stands aside\n");
        fflush(stdout);
    }
}

int portApNativeStartFile(int hp, int fp, int bp, int level, int coins) {
    PouchData* pouch = pouchGetPtr();
    u8* dirty;
    if (!sOn || pouch == NULL) {
        return 0;
    }
    dirty = &gp->gsw[PORT_GSW_AP_DIRTY_FIRST];
    if (*dirty & PORT_AP_DIRTY_STARTED) {
        return 0;
    }
    *dirty |= PORT_AP_DIRTY_STARTED; /* once a file, whatever it was */
    if (pouch->level != 1) {
        return 0; /* (a file played before the session: as it is) */
    }
    if (hp > 0) {
        pouch->baseMaxHP = (s16)hp;
        pouch->maximumHP = (s16)hp;
        pouch->currentHP = (s16)hp;
    }
    if (fp >= 0) {
        pouch->baseMaxFP = (s16)fp;
        pouch->maximumFP = (s16)fp;
        pouch->currentFP = (s16)fp;
    }
    if (bp >= 0) {
        pouch->availableBP = (s16)(pouch->availableBP + (bp - pouch->maximumBP));
        pouch->maximumBP = (s16)bp;
        if (pouch->availableBP < 0) {
            pouch->availableBP = 0;
        }
    }
    if (level >= 1) {
        pouch->level = (s16)level;
    }
    if (coins >= 0) {
        pouch->coins = (s16)(coins > 999 ? 999 : coins);
    }
    printf("[ap] starting stats: HP %d FP %d BP %d level %d coins %d\n", pouch->maximumHP, pouch->maximumFP,
           pouch->maximumBP, pouch->level, pouch->coins);
    fflush(stdout);
    return 1;
}
