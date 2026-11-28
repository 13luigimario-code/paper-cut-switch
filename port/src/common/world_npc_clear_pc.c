/* In-world mode NPCs never in the story's way (port/include/port/world_npc_clear.h): the spot check every placed
 * person of ours passes, and the audit of each one standing in a story room (its talk reach against the ways out,
 * the A spots and the game's people), mended at once when it fails. */
#include "port/world_npc_clear.h"
#include "port/mods.h"
#include "driver/casedrv.h"
#include "driver/hitdrv.h"
#include "driver/itemdrv.h"
#include "driver/mobjdrv.h"
#include "driver/npcdrv.h"
#include "driver/seqdrv.h"
#include "evt/evt_bero.h"
#include "mario/mario.h"
#include "mario/mariost.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int portCaseCount(void); /* driver/casedrv.c: the case table's slots, for caseIdToPtr */
MapObjectWork* portMobjGetWork(void);
ItemWork* portItemGetWork(void);

int portWorldNpcIsOurs(const char* name) {
    return name != NULL && (strncmp(name, "pc_", 3) == 0 || strncmp(name, "pb_", 3) == 0 || strncmp(name, "pg_", 3) == 0);
}

/* --- the spot check (world_entrances_aurora.c's, playtest1 11-23: two signs stood on gor_01's walk) ---------- */

/* how near a person of ours may stand to each kind of thing (ground distance; things more than 80 above or below
 * don't count) */
#define CLEAR_EXIT 130.0f  /* a way out of the room: the BeroEntry's hit object (roads, doors, pipes) */
#define CLEAR_CASE 90.0f   /* what A or a step works on: house doors, counters, boards, pipes (the case events') */
#define CLEAR_PERSON 70.0f /* anyone standing: the room's people (where they stand now: their spawn spots) */
#define CLEAR_MOBJ 70.0f   /* blocks, save blocks, boxes, springs, signs of the game's */
#define CLEAR_ITEM 50.0f   /* an item lying there */

static int nearer(float d, float limit, float* best) {
    if (d < limit && d < *best) {
        *best = d;
        return 1;
    }
    return 0;
}

/* a case condition that A or a step works on */
static int caseIsSpot(const CaseEntry* c) {
    const int cond = c != NULL ? (c->conditionId & 0xFF) : -1;
    return cond == CASE_COND_FRONT_A || cond == CASE_COND_FRONT || cond == CASE_COND_STAND_ON_A ||
           cond == CASE_COND_PUSH_A || cond == CASE_COND_STAND_ON_STICK_DOWN || cond == CASE_COND_STAND_ON_STICK_UP;
}

int portWorldSpotBlocks(float x, float y, float z, const char* self, char* what, size_t size, float* dist) {
    BeroEntry** bero = bero_get_ptr();
    MapObjectWork* mw = portMobjGetWork();
    ItemWork* iw = portItemGetWork();
    float best = 9999.0f;
    int i, hit = 0;
    Vec p;
    what[0] = '\0';
    for (i = 0; bero != NULL && i < 16 && bero[i] != NULL && bero[i]->hitName != NULL; i++) {
        if (hitNameToPtr(bero[i]->hitName) == NULL) {
            continue;
        }
        hitObjGetPos(bero[i]->hitName, &p);
        if (fabsf(p.y - y) < 80.0f && nearer(hypotf(p.x - x, p.z - z), CLEAR_EXIT, &best)) {
            snprintf(what, size, "the way out %s", bero[i]->hitName);
            hit = 1;
        }
    }
    for (i = 0; i < portCaseCount(); i++) {
        const CaseEntry* c = caseIdToPtr(i);
        if (c == NULL || c->hitObjName[0] == '\0' || strncmp(c->hitObjName, "pc_we_", 6) == 0 || !caseIsSpot(c) ||
            hitNameToPtr(c->hitObjName) == NULL) {
            continue;
        }
        hitObjGetPos(c->hitObjName, &p);
        if (fabsf(p.y - y) < 80.0f && nearer(hypotf(p.x - x, p.z - z), CLEAR_CASE, &best)) {
            snprintf(what, size, "the door or counter %s", c->hitObjName);
            hit = 1;
        }
    }
    {
        NpcWork* w = npcGetWorkPtr();
        for (i = 0; w != NULL && i < w->total; i++) {
            const NpcEntry* n = &w->entries[i];
            if (!(n->flags & 1) || (self != NULL && strcmp(n->description, self) == 0) ||
                strncmp(n->description, "pc_we_", 6) == 0 || fabsf(n->position.y - y) > 80.0f) {
                continue;
            }
            if (nearer(hypotf(n->position.x - x, n->position.z - z), CLEAR_PERSON, &best)) {
                snprintf(what, size, "the person %s", n->description);
                hit = 1;
            }
        }
    }
    for (i = 0; mw != NULL && i < mw->count; i++) {
        const MapObjectEntry* m = &mw->entries[i];
        if (!(m->flags & MOBJ_FLAG_USED) || strncmp(m->name, "pc_we_", 6) == 0 || fabsf(m->position.y - y) > 80.0f) {
            continue;
        }
        if (nearer(hypotf(m->position.x - x, m->position.z - z), CLEAR_MOBJ, &best)) {
            snprintf(what, size, "the block %s", m->name);
            hit = 1;
        }
    }
    for (i = 0; iw != NULL && i < iw->count; i++) {
        const ItemEntry* it = &iw->entries[i];
        if (!(it->flags & ITEM_FLAG_USED) || fabsf(it->position.y - y) > 80.0f) {
            continue;
        }
        if (nearer(hypotf(it->position.x - x, it->position.z - z), CLEAR_ITEM, &best)) {
            snprintf(what, size, "the item %s", it->name);
            hit = 1;
        }
    }
    *dist = best;
    return hit;
}

/* --- the audit: talk reach against the story's things ------------------------------------------------------ */

/* a hit object's box on the ground (its triangles'; else its centre); 0 not in the map */
static int hitBox(const char* name, Vec* lo, Vec* hi) {
    HitEntry* h = name != NULL && name[0] ? hitNameToPtr(name) : NULL;
    int k, n;
    if (h == NULL) {
        return 0;
    }
    *lo = (Vec){1e9f, 1e9f, 1e9f};
    *hi = (Vec){-1e9f, -1e9f, -1e9f};
    for (k = 0; k < h->vectorCount && h->vectors != NULL; k++) {
        const Vec* v[3] = {&h->vectors[k].v0, &h->vectors[k].v1, &h->vectors[k].v2};
        for (n = 0; n < 3; n++) {
            lo->x = fminf(lo->x, v[n]->x), hi->x = fmaxf(hi->x, v[n]->x);
            lo->y = fminf(lo->y, v[n]->y), hi->y = fmaxf(hi->y, v[n]->y);
            lo->z = fminf(lo->z, v[n]->z), hi->z = fmaxf(hi->z, v[n]->z);
        }
    }
    if (lo->x > hi->x) {
        Vec c;
        hitObjGetPos(name, &c);
        *lo = *hi = c;
    }
    return 1;
}

/* the ground distance from (x, z) to the box (0 inside); 1e9 when the box doesn't stand on y's floor (its foot, where
 * Mario stands to use it, more than 40 above or below: a tall ground-floor thing reaching an upper floor's height
 * isn't on that floor) */
static float boxDist(float x, float y, float z, const Vec* lo, const Vec* hi) {
    const float dx = x < lo->x ? lo->x - x : (x > hi->x ? x - hi->x : 0.0f);
    const float dz = z < lo->z ? lo->z - z : (z > hi->z ? z - hi->z : 0.0f);
    (void)hi;
    if (fabsf(y - lo->y) > 40.0f) {
        return 1e9f;
    }
    return sqrtf(dx * dx + dz * dz);
}

/* npcdrv.c's talk reach of n: Mario's centre within it of n's can talk */
static float reachOf(const MarioWork* m, const NpcEntry* n, float width) {
    (void)n;
    return 0.5f * (m->wPlayerCollisionBox.x + width) + 10.0f;
}

/* the story's thing whose A an NPC of ours at n with this width could take, or 0: clear. *gap: how much room is
 * left (negative: the overlap) */
static int overlaps(const MarioWork* m, const NpcEntry* n, float width, char* what, size_t size, float* gap) {
    BeroEntry** bero = bero_get_ptr();
    NpcWork* w = npcGetWorkPtr();
    const float r = reachOf(m, n, width), half = 0.5f * m->wPlayerCollisionBox.x;
    const float x = n->position.x, y = n->position.y, z = n->position.z;
    float best = 1e9f;
    int i, hit = 0;
    Vec lo, hi;
    what[0] = '\0';
    /* a way out: Mario in (or at the edge of) its hit object can talk to the NPC */
    for (i = 0; bero != NULL && i < 16 && bero[i] != NULL && bero[i]->hitName != NULL; i++) {
        float d;
        if (!hitBox(bero[i]->hitName, &lo, &hi) || (d = boxDist(x, y, z, &lo, &hi)) >= 1e8f) {
            continue;
        }
        d -= r + half;
        if (d < best) {
            best = d;
            if (d < 0.0f) {
                snprintf(what, size, "the way out %s", bero[i]->hitName);
                hit = 1;
            }
        }
    }
    /* a door, a counter, a planter...: what A in front works on, Mario before it in the NPC's reach */
    for (i = 0; i < portCaseCount(); i++) {
        const CaseEntry* c = caseIdToPtr(i);
        float d;
        if (c == NULL || c->hitObjName[0] == '\0' || portWorldNpcIsOurs(c->hitObjName) || !caseIsSpot(c) ||
            !hitBox(c->hitObjName, &lo, &hi) || (d = boxDist(x, y, z, &lo, &hi)) >= 1e8f) {
            continue;
        }
        d -= r + half;
        if (d < best) {
            best = d;
            if (d < 0.0f) {
                snprintf(what, size, "the A spot %s", c->hitObjName);
                hit = 1;
            }
        }
    }
    /* the game's people who can be talked to: where both reaches meet, A could go to ours */
    for (i = 0; w != NULL && i < w->total; i++) {
        const NpcEntry* o = &w->entries[i];
        float d;
        if (o == n || !(o->flags & NPC_FLAG_ACTIVE) || (o->flags & NPC_FLAG_ENEMY) || o->talkEvt == NULL ||
            portWorldNpcIsOurs(o->description) || o->position.y < -500.0f || fabsf(o->position.y - y) > 80.0f) {
            continue;
        }
        d = hypotf(o->position.x - x, o->position.z - z) - (r + reachOf(m, o, o->width));
        if (d < best) {
            best = d;
            if (d < 0.0f) {
                snprintf(what, size, "the person %s", o->description);
                hit = 1;
            }
        }
    }
    *gap = best;
    return hit;
}

/* a story room: not a mode's own map on another room's files (the trophy room, the career's locker rooms...) */
static int storyRoom(const char* map) {
#ifdef PORT_MODS
    const char* files = portModsMapFiles(map);
    if (files != NULL && strcmp(files, map) != 0) {
        return 0;
    }
#endif
    (void)map;
    return 1;
}

#define AUDIT_MAX 24

void portWorldNpcAuditFrame(void) {
    static int sOn = -1;
    static char sMap[16];
    static char sDone[AUDIT_MAX][32]; /* this visit's NPCs audited */
    static int sDoneCount, sFree;
    MarioWork* m;
    NpcWork* w;
    int i, k;
    if (sOn < 0) {
        const char* e = getenv("TTYD_WORLDNPC_AUDIT");
        sOn = e == NULL || atoi(e) != 0;
    }
    if (!sOn || gp == NULL || seqGetSeq() != SEQ_GAME || gp->inBattle) {
        return;
    }
    if (strncmp(sMap, gp->currentMapName, sizeof(sMap)) != 0) {
        snprintf(sMap, sizeof(sMap), "%s", gp->currentMapName);
        sDoneCount = 0;
        sFree = 0;
    }
    if (seqCheckSeq() || marioStGetSystemLevel() != 0 || !marioChkCtrl()) {
        sFree = 0;
        return;
    }
    /* (Mario free half a second: the room's scenes over, our people set) */
    if (++sFree < 30 || !storyRoom(sMap) || (m = marioGetPtr()) == NULL || (w = npcGetWorkPtr()) == NULL) {
        return;
    }
    for (i = 0; i < w->total && sDoneCount < AUDIT_MAX; i++) {
        NpcEntry* n = &w->entries[i];
        char what[96];
        float gap, width;
        int seen = 0;
        if (!(n->flags & NPC_FLAG_ACTIVE) || (n->flags & NPC_FLAG_ENEMY) || n->talkEvt == NULL ||
            !portWorldNpcIsOurs(n->description) || n->position.y < -500.0f) {
            continue; /* (the hidden stand-ins under the floor, the foes: no talk to take) */
        }
        for (k = 0; k < sDoneCount && !seen; k++) {
            seen = strcmp(sDone[k], n->description) == 0;
        }
        if (seen) {
            continue;
        }
        snprintf(sDone[sDoneCount++], sizeof(sDone[0]), "%s", n->description);
        if (!overlaps(m, n, n->width, what, sizeof(what), &gap)) {
            printf("[worldnpc] %s in %s at %.0f %.0f %.0f: clear (talk reach %.0f, %.0f to spare)\n", n->description,
                   sMap, n->position.x, n->position.y, n->position.z, reachOf(m, n, n->width),
                   gap > 9999.0f ? 9999.0f : gap);
            continue;
        }
        printf("[worldnpc] OVERLAP %s in %s at %.0f %.0f %.0f: its talk reach %.0f meets %s (%.0f over)\n",
               n->description, sMap, n->position.x, n->position.y, n->position.z, reachOf(m, n, n->width), what,
               -gap);
        /* mended at once: the story's thing wins. Its reach shrunk (its width, as npcdrv.c reads it), else its talk
           taken away in this room */
        for (width = n->width - 5.0f; width >= 0.0f; width -= 5.0f) {
            if (!overlaps(m, n, width, what, sizeof(what), &gap)) {
                break;
            }
        }
        if (width >= 0.0f) {
            printf("[worldnpc] %s: its width %.0f -> %.0f (talk reach %.0f)\n", n->description, n->width, width,
                   reachOf(m, n, width));
            n->width = width;
        } else {
            printf("[worldnpc] %s: no reach clears it, not talkable in %s this visit\n", n->description, sMap);
            n->talkEvt = NULL;
        }
    }
    fflush(stdout);
}
