#pragma once
/* Each partner's own HP (0.6.0): a partner's place (its TTYD partner, the Paper Mario 64 partners
 * on it and its Super Paper Mario Pixls: its "looks", port/spm.h) holds one PouchPartyData, so until now every look
 * in a place shared one HP. Now each look keeps its own: the pouch holds the HP of the look worn, and the others'
 * wait in the save (GSWs LOOK_HP*, port/include/port/save_words.h). Changing the look puts the pouch's HP away under
 * the look that had it and brings the new one's in, so everything that reads the pouch (the HUD, the Party tab, the
 * battle's units, items, Danger and Peril) is that look's own. Max HP is the place's (its rank, Legend rank and
 * HP Plus P are the place's): a look put away at one max and brought back at another gains the difference (a
 * rank-up, a badge) or is held under it.
 *
 * "Shared partner HP" (shared_partner_hp, off by default) keeps the old way, done properly: the looks in a place
 * share one HP, and every display shows it.
 *
 * Old saves: the first time a joined place is seen, each of its looks starts at the place's HP and max then. */
#ifdef __cplusplus
extern "C" {
#endif

struct BattleWork;

/* 1: the looks in a place share one HP (the setting) */
int portLookHpShared(void);
/* the pouch's HP put away / brought in for every place whose look changed (the field: every frame and on each
 * change; in battle only with force, BattleChangeParty's, after the old unit's HP went to the pouch) */
void portLookHpSync(int force);
/* a look's own HP while it isn't the one in the pouch (look: 0 the partner, 1..8 a PM64 partner, PORT_LOOK_PIXL + i
 * a Pixl): 1 with *hp and *maxHp; 0 when the pouch's is the one to show (the look worn, the setting on, not kept) */
int portLookHpOf(int host, int look, int* hp, int* maxHp);
/* every put-away look of host (0: every place) to full: inns, Heart Blocks, Merlon's rank-ups, level-ups */
void portLookHpHeal(int host);
/* every put-away look's HP + hp (to its max): "Items heal every partner" */
void portLookHpAddAll(int hp);
/* every put-away look at 0 HP to 1: "Partners never at 0 HP" */
void portLookHpRevive(void);
/* the battle: its start (each look's status kept apart while swapped out: none yet) and a Change Partner row that
 * changed host's look (lookBefore: portPartnerLookNow before it; kind the partner unit's kind) */
void portLookHpBattleInit(void);
void portLookHpBattleChange(struct BattleWork* wp, int host, int lookBefore, int kind);

#ifdef __cplusplus
}
#endif
