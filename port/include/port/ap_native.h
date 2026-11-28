/* Archipelago without the TTYD AP mod (docs/ARCHIPELAGO.md): the game's side
 * of the built-in client, in C so the game's own code can call it (headless
 * too). The client (port/archipelago/ap_native.cpp, Aurora) turns it on for a
 * session and gives the items the server sends through portApNativeGive; the
 * game's pouchGetItem asks portApGetItem first, for the item ids the TTYD
 * apworld gives a meaning of its own (partners, progressive boots and hammers,
 * another world's item) and to tell the client what was just picked up. */
#ifndef PORT_AP_NATIVE_H
#define PORT_AP_NATIVE_H

#ifdef __cplusplus
extern "C" {
#endif

/* the apworld's item ids that aren't the game's own items (its items.json "rom_id") */
enum {
    PORT_AP_ROM_TEN_COINS = 0x53,   /* 10 coins */
    PORT_AP_ROM_REMOTE = 0x71,      /* an item of another world (or a remote one): nothing in the pouch */
    PORT_AP_ROM_BRIEFCASE = 0x150,  /* the Briefcase, as the apworld numbers it */
};

/* The AP item's icon: a port icon id (past the game's; icondrv.c draws it in a coin's frame, its
 * picture art/recipes/archipelago.recipe's through portIconTexOverride). While a session is on,
 * the remote item (0x71) takes it; the Start menu's Archipelago page shows it. */
#define PORT_ICON_AP 0x7C00

/* on for a session that gives items itself (no TTYD AP mod) */
void portApNativeSet(int on);
int portApNativeOn(void);
/* called with every item the game gives while on (not the client's own gives), and the location
 * it came from when the game's own source for it is known (-1: not known): the field item it was
 * (by its saved flag, or the script word that made it), or the script word the event giving it
 * read (a shop's shelf, an NPC's gift). The client finds the location by that, never by the
 * item's kind alone (two of one item in an area are two places). */
void portApNativeSetPickup(void (*pickup)(int item, long long location));

/* --- where an item comes from (the pickup's location above) ---
 * The client hands over the area's places as the addresses of their words in the game's data (an
 * item's script word, a shop shelf's item), sorted, each with its location, and a lookup of a
 * place's saved flag (GSWF) in this area; NULL / 0 none. Kept until set again. */
void portApNativeWatch(const unsigned long long* addresses, const long long* locations, int count,
                       long long (*byFlag)(int gswf));
/* evtmgr.c: an event's commands run between Begin and End (the one whose commands give items) */
struct EventEntry;
void portApEvtBegin(struct EventEntry* entry);
void portApEvtEnd(void);
/* evtmgr_cmd.c, each command as it starts (its arguments): a place's word among them marks the
 * event (and its children) as giving that place's item */
void portApEvtCommand(struct EventEntry* entry, const void* args, int count);
/* evt_shop.c: the shelf Mario picked, by its item word (the event buying it gives that place's) */
void portApEvtTaint(struct EventEntry* entry, const void* word);
/* itemdrv.c: a field item made (its place: its saved flag, or the word of the command making it);
 * picked up (around its pouchGetItem: begin with the entry, end with NULL) */
struct ItemEntry;
void portApItemMade(struct ItemEntry* entry);
void portApItemPickup(struct ItemEntry* entry);
/* the place a field item or a shop shelf's word stands for (-1: none known) */
long long portApItemPlace(const struct ItemEntry* entry);
long long portApWordPlace(const void* word);

/* --- places the game gives anew (GitHub #106) ---
 * Some places give their item on every visit or every time asked: a bush's Turtley Leaf (a local
 * flag, cleared at each visit), the Horsetail, a tree's Golden Leaf, the coconuts, the Zigzag
 * Room's hidden coin, a stall's Hot Dog. The TTYD AP mod makes each one a single find by its own
 * flag (its location's GSWF in PORT_GSWF_AP_LOCATIONS: kusa_4[20] = GSWF(6101)); without the mod a
 * seed's item there came back every visit, and a Progressive Hammer there gave the next hammer.
 * The writers of an area's words (ttyd_ap.cpp's place, open_world.cpp's portOpenAreaLinked) list
 * each word they put another item in for such a place: its flag (a GSWF index) and the item the
 * word held before. Kept until an area of another name is linked. */
void portApOnceAdd(const char* area, const void* word, int gswf, int item, int before);
/* evt_item.c's evt_item_entry (word: its item argument; handed: made only to be handed over, as
 * an NPC's gift or a stall's sale), evt_mobj.c's evt_mobj_brick and evt_pouch.c's
 * evt_pouch_add_item (handed 1): the item to give for this word. Not yet found: the item, and
 * *collectFlag becomes the place's GSWF (so taking it marks the place); found: the word's own item
 * before the seed's when handed (nothing is sold for nothing), else 0 (the field item isn't made
 * again, as the mod's flag does). Any other word: the item as it is. */
int portApOnceItem(const void* word, int item, int handed, int* collectFlag);
/* evt_shop.c: a shop shelf's item word holding an Archipelago seed's one-off item (progression, another
 * world's, or as the slot's shop_purchase_limit says; listed by ttyd_ap.cpp's place) whose place is found:
 * 1, the shelf sold out, as the mod has it (a shop sells its stock again and again otherwise) */
int portApOnceSoldOut(const void* word, int item);

/* Another world's item (PORT_AP_ROM_REMOTE) as the game shows it: its name with whose it is
 * ("Luigi's Hammer") and a line for the help box, in the game's encoding, for a field item or a
 * shop shelf's word; NULL: not one the client knows (the game's own text) */
const char* portApItemRemoteName(const struct ItemEntry* entry);
const char* portApItemRemoteHelp(const struct ItemEntry* entry);
const char* portApWordRemoteName(const void* word);
const char* portApWordRemoteHelp(const void* word);
/* the client's text for a place (C++): name (help 0) or help line (1), game-encoded, or NULL */
void portApNativeSetRemoteText(const char* (*text)(long long location, int help));
/* luigi_faces_aurora.c: this icon is the AP item (PORT_ICON_AP) */
int portApNativeRemoteIcon(unsigned int iconId);

/* mario_pouch.c's pouchGetItem, first: 1 when the item was handled here (nothing more to do) */
int portApGetItem(int item);

/* the client's gives: an item by the apworld's id (rom_id); 1 when it's in the pouch, 0 when there
 * was no room (try again later) */
int portApNativeGive(int item);
/* a file is being played and an item can be given now (the field, not a battle or a map change) */
int portApNativeCanGive(void);
/* the Crystal Stars Mario has (0..7) */
int portApNativeStars(void);
/* the story's progress (GSW 0) */
int portApNativeStory(void);
/* a Game Over is up (the sequence's) */
int portApNativeGameOver(void);
/* a DeathLink in: the game's own Game Over (Mario's HP to 0, and the field's check starts it); 0
 * when it can't be now (a battle, a map change, Peach or Bowser in an intermission: try again) */
int portApNativeKill(void);

/* --- the seed's game rules, played without the mod (docs/ARCHIPELAGO.md, "Game options") --- */
/* the slot's options: Peach's and Bowser's intermissions skipped (qol_pc.c's interlude skip, every
 * time), the palace skip */
void portApNativeRules(int skipInterludes, int palaceSkip);
int portApNativeSkipInterludes(void);
/* seqdrv.c seqSetSeq, a map change: the palace skip's (tik_05's door to las_28, Grodus's way in) */
void portApNativeMapChange(const char** map, const char** bero);
/* the recipes cooked (the Journal's recipe log, its "cooked" flags): the recipes goal */
int portApNativeRecipesCooked(void);
/* open Westside: Zess T. no longer blocks the west gate (set on the file in play) */
void portApNativeOpenWestside(void);
/* the starting stats, once a file (GSW AP_DIRTY's PORT_AP_DIRTY_STARTED), and only on a file still
 * at level 1; -1 (0 for hp and level) leaves one as it is. 1 when they were given now */
#define PORT_AP_DIRTY_STARTED 0x40
int portApNativeStartFile(int hp, int fp, int bp, int level, int coins);

/* --- chapters in any order (docs/ARCHIPELAGO.md; port/include/port/open_world.h, portOpenApFile) --- */
/* The client says whether a new file is to be its open world: arm(seed text, its size, the Thousand-Year
 * Door's stars) returns 1 and fills them while it plays a server's seed without the TTYD AP mod. */
void portApNativeSetOpenArm(int (*arm)(char* seed, int seedMax, int* doorStars));
/* open_world_pc.c's new file: 1 with the seed text and the door's stars when the client armed one */
int portApNativeOpenArm(char* seed, int seedMax, int* doorStars);

#ifdef __cplusplus
}
#endif

#endif
