/* Each partner's own HP: port/include/port/look_hp.h.
 *
 * The 28 looks, each an index: the TTYD partners 0..6 (party id - 1), the Paper Mario 64 partners 7..14 (pm64.h's
 * 1..8), the Pixls 15..27 (spm.h's 1..13). Per look, in the save: its HP + 1 while put away (0: never kept; GSW
 * LOOK_HP), its max HP then (LOOK_HP_MAX); per place, which look's HP the pouch holds + 1 (LOOK_HP_POUCH; 0: the
 * place not seen yet, so an old save's or a newly joined partner's looks all start at the place's HP). In the save,
 * so the file, online play (the GSWs ride along) and replays all agree. */
#include "port/look_hp.h"
#include "port/gameplus.h"
#include "port/pm64.h"
#include "port/replay.h"
#include "port/save_words.h"
#include "port/spm.h"
#include "port/statesync.h" /* an online guest: the host's words (portStateSyncHostWorld) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "battle/battle.h"
#include "battle/battle_unit.h"
#include "mario/mario_pouch.h"
#include "mario/mariost.h"

enum {
    LOOKS = 7 + 8 + PORT_SPM_PIXLS, /* 28 */
    LOOK_PM64 = 7,
    LOOK_PIXL = 15,
    GSW_CUR = PORT_GSW_LOOK_HP_FIRST,
    GSW_POUCH = PORT_GSW_LOOK_HP_POUCH_FIRST,
    GSW_MAX = PORT_GSW_LOOK_HP_MAX_FIRST,
};
_Static_assert(PORT_GSW_LOOK_HP_LAST - PORT_GSW_LOOK_HP_FIRST + 1 == LOOKS, "look_hp: one word a look");
_Static_assert(PORT_GSW_LOOK_HP_MAX_LAST - PORT_GSW_LOOK_HP_MAX_FIRST + 1 == LOOKS, "look_hp: one word a look");
_Static_assert(PORT_GSW_LOOK_HP_POUCH_LAST - PORT_GSW_LOOK_HP_POUCH_FIRST + 1 == 7, "look_hp: one word a place");
_Static_assert(PM64_PARTNER_COUNT == 9, "look_hp: 8 PM64 partners");

int portLookHpShared(void) {
    return portGameplus("shared_partner_hp") != 0;
}

/* a look (0, 1..8, PORT_LOOK_PIXL + i) of host as an index, -1 none */
static int lookIndex(int host, int look) {
    if (host < 1 || host > 7 || look < 0) {
        return -1;
    }
    if (look == 0) {
        return host - 1;
    }
    if (look < PM64_PARTNER_COUNT) {
        return portPm64PartnerHost(look) == host ? LOOK_PM64 + look - 1 : -1;
    }
    if (look > PORT_LOOK_PIXL && look - PORT_LOOK_PIXL <= PORT_SPM_PIXLS) {
        return portSpmPixlHost(look - PORT_LOOK_PIXL) == host ? LOOK_PIXL + look - PORT_LOOK_PIXL - 1 : -1;
    }
    return -1;
}

/* the place an index's look wears */
static int indexHost(int i) {
    if (i < LOOK_PM64) {
        return i + 1;
    }
    if (i < LOOK_PIXL) {
        return portPm64PartnerHost(i - LOOK_PM64 + 1);
    }
    return portSpmPixlHost(i - LOOK_PIXL + 1);
}

static const char* indexName(int i) {
    return portPartnerLookName(indexHost(i), i < LOOK_PM64    ? 0
                                             : i < LOOK_PIXL ? i - LOOK_PM64 + 1
                                                             : PORT_LOOK_PIXL + i - LOOK_PIXL + 1);
}

static int joined(const PouchPartyData* pd) {
    return (pd->flags & POUCH_PARTY_FLAG_JOINED) != 0;
}

/* a put-away look's HP now, by the place's max now (pd's): the difference a rank-up or an HP Plus P made since,
   gained (a fallen one stays at 0) or held under */
static int keptHp(int i, const PouchPartyData* pd) {
    const int cur = gp->gsw[GSW_CUR + i] - 1, was = gp->gsw[GSW_MAX + i], max = pd->maximumHP;
    int hp = cur;
    if (hp > 0 && max > was) {
        hp += max - was;
    }
    if (hp > max) {
        hp = max;
    }
    return hp < 0 ? 0 : hp;
}

static void putAway(int i, const PouchPartyData* pd) {
    const int hp = pd->currentHP < 0 ? 0 : pd->currentHP > 254 ? 254 : pd->currentHP;
    gp->gsw[GSW_CUR + i] = (u8)(hp + 1);
    gp->gsw[GSW_MAX + i] = (u8)(pd->maximumHP < 0 ? 0 : pd->maximumHP > 255 ? 255 : pd->maximumHP);
}

/* $TTYD_LOOK_HP_LOG (tests): in the field, each joined place's looks and their HP, a line whenever one changes:
   "[lookhp] place 1: Goombella 6/10, Goombario 10/10, Tippi 4/10 (worn), ..." */
static void logLooks(const PouchData* pouch) {
    static int sOn = -1;
    static char sLast[7][256];
    int host;
    if (sOn < 0) {
        const char* v = getenv("TTYD_LOOK_HP_LOG");
        sOn = v != NULL && v[0] != '\0' && v[0] != '0';
    }
    if (!sOn) {
        return;
    }
    for (host = 1; host <= 7; host++) {
        const PouchPartyData* pd = &pouch->partyData[host];
        int looks[PORT_LOOKS_MAX], n, k;
        size_t len = 0;
        char line[256];
        if (!joined(pd)) {
            continue;
        }
        n = portPartnerLooks(host, looks, PORT_LOOKS_MAX);
        line[0] = '\0';
        for (k = 0; k < n && len < sizeof(line) - 40; k++) {
            int hp, max;
            const int worn = !portLookHpOf(host, looks[k], &hp, &max);
            if (worn) {
                hp = pd->currentHP;
                max = pd->maximumHP;
            }
            len += (size_t)snprintf(line + len, sizeof(line) - len, "%s%s %d/%d%s", k ? ", " : "",
                                    portPartnerLookName(host, looks[k]), hp, max,
                                    looks[k] == portPartnerLookNow(host) ? " (worn)" : "");
        }
        if (strcmp(line, sLast[host - 1]) != 0) {
            snprintf(sLast[host - 1], sizeof(sLast[0]), "%s", line);
            printf("[lookhp] place %d%s: %s\n", host, portLookHpShared() ? " (shared)" : "", line);
            fflush(stdout);
        }
    }
}

void portLookHpSync(int force) {
    PouchData* pouch;
    int host;
    if (gp == NULL || (gp->inBattle && !force) || (pouch = pouchGetPtr()) == NULL) {
        return;
    }
    if (portStateSyncHostWorld() && !portStateSyncCoopHost()) {
        /* an online co-op guest (and after its session, the host's world still held): the looks' HP words are the
           host's, its progress brings them; never swapped here by this game's own looks (a Pixl worn is each game's
           own setting: after the session the guest's own swapped Barry back to Koops and the saves differed) */
        return;
    }
    for (host = 1; host <= 7; host++) {
        PouchPartyData* pd = &pouch->partyData[host];
        const int now = lookIndex(host, portPartnerLookNow(host));
        const int in = gp->gsw[GSW_POUCH + host - 1] - 1;
        int i;
        if (!joined(pd) || now < 0 || in == now) {
            continue;
        }
        if (in < 0 || in >= LOOKS || indexHost(in) != host) {
            /* (first seen: an old save, a newly joined partner) every look of the place at its HP now */
            for (i = 0; i < LOOKS; i++) {
                if (indexHost(i) == host) {
                    putAway(i, pd);
                }
            }
            gp->gsw[GSW_POUCH + host - 1] = (u8)(now + 1);
            printf("[lookhp] place %d: each look starts at %d/%d (%s in the pouch)\n", host, (int)pd->currentHP,
                   (int)pd->maximumHP, indexName(now));
            fflush(stdout);
            continue;
        }
        if (portLookHpShared()) {
            gp->gsw[GSW_POUCH + host - 1] = (u8)(now + 1); /* (one HP for the place: the pouch's stays) */
            continue;
        }
        if (in >= LOOK_PIXL && portReplayActive()) {
            continue; /* (a replay draws no Pixl, port/spm.h: the recording's Pixl stays the one in the pouch) */
        }
        putAway(in, pd);
        if (gp->gsw[GSW_CUR + now] != 0) {
            pd->currentHP = (s16)keptHp(now, pd);
        }
        gp->gsw[GSW_POUCH + host - 1] = (u8)(now + 1);
        printf("[lookhp] place %d: %s put away at %d/%d, %s in at %d/%d%s\n", host, indexName(in),
               gp->gsw[GSW_CUR + in] - 1, (int)gp->gsw[GSW_MAX + in], indexName(now), (int)pd->currentHP,
               (int)pd->maximumHP, force ? " (battle)" : "");
        fflush(stdout);
    }
    if (!force) {
        logLooks(pouch);
    }
}

int portLookHpOf(int host, int look, int* hp, int* maxHp) {
    const PouchData* pouch;
    const int i = lookIndex(host, look);
    if (i < 0 || gp == NULL || portLookHpShared() || (pouch = pouchGetPtr()) == NULL ||
        gp->gsw[GSW_POUCH + host - 1] == 0 || gp->gsw[GSW_POUCH + host - 1] - 1 == i ||
        gp->gsw[GSW_CUR + i] == 0) {
        return 0;
    }
    *hp = keptHp(i, &pouch->partyData[host]);
    *maxHp = pouch->partyData[host].maximumHP;
    return 1;
}

/* each put-away look of host (0 all) whose HP is kept, joined places only: fn on it */
static void eachKept(int host, void (*fn)(int i, const PouchPartyData* pd, int arg), int arg) {
    PouchData* pouch;
    int i;
    if (gp == NULL || (pouch = pouchGetPtr()) == NULL) {
        return;
    }
    for (i = 0; i < LOOKS; i++) {
        const int h = indexHost(i);
        if (h < 1 || h > 7 || (host != 0 && h != host) || !joined(&pouch->partyData[h]) ||
            gp->gsw[GSW_POUCH + h - 1] == 0 || gp->gsw[GSW_POUCH + h - 1] - 1 == i || gp->gsw[GSW_CUR + i] == 0) {
            continue;
        }
        fn(i, &pouch->partyData[h], arg);
    }
}

static void setKept(int i, const PouchPartyData* pd, int hp) {
    hp = hp < 0 ? 0 : hp > pd->maximumHP ? pd->maximumHP : hp > 254 ? 254 : hp;
    gp->gsw[GSW_CUR + i] = (u8)(hp + 1);
    gp->gsw[GSW_MAX + i] = (u8)(pd->maximumHP < 0 ? 0 : pd->maximumHP > 255 ? 255 : pd->maximumHP);
}

static void healOne(int i, const PouchPartyData* pd, int arg) {
    (void)arg;
    setKept(i, pd, pd->maximumHP);
}

static void addOne(int i, const PouchPartyData* pd, int hp) {
    setKept(i, pd, keptHp(i, pd) + hp);
}

static void reviveOne(int i, const PouchPartyData* pd, int arg) {
    (void)arg;
    if (keptHp(i, pd) <= 0) {
        setKept(i, pd, 1);
        printf("[lookhp] %s revived to 1 HP\n", indexName(i));
        fflush(stdout);
    }
}

void portLookHpHeal(int host) {
    eachKept(host, healOne, 0);
}

void portLookHpAddAll(int hp) {
    if (hp > 0) {
        eachKept(0, addOne, hp);
    }
}

void portLookHpRevive(void) {
    eachKept(0, reviveOne, 0);
}

/* --- battle: each look's status (size, statuses and their turns, a disabled command) kept apart, as the game keeps
   each partner's in BattleWork.partyInfo while swapped out */

static BattleWorkPartyInfo sInfo[LOOKS];
static unsigned char sInfoSet[LOOKS];

void portLookHpBattleInit(void) {
    memset(sInfoSet, 0, sizeof(sInfoSet));
}

void portLookHpBattleChange(BattleWork* wp, int host, int lookBefore, int kind) {
    const int before = lookIndex(host, lookBefore), after = lookIndex(host, portPartnerLookNow(host));
    BattleWorkPartyInfo* info;
    if (wp == NULL || before < 0 || after < 0 || before == after || kind < TYPE_PARTNER_MIN ||
        kind >= TYPE_PARTNER_MAX) {
        return;
    }
    info = &wp->partyInfo[kind - TYPE_PARTNER_MIN];
    sInfo[before] = *info;
    sInfoSet[before] = 1;
    if (sInfoSet[after]) {
        *info = sInfo[after];
    } else {
        memset(info, 0, sizeof(*info));
        info->sizeMultiplier = 1.0f;
    }
    portLookHpSync(1);
}
