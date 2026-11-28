/* Super Paper Mario's models through the game's own animation driver (port/include/port/spm.h): SPM's /a/ AnimPose
 * files are TTYD's format, header and animation blocks alike (spm-decomp's spm-headers animdrv.h against our
 * include/driver/animdrv.h: the same 0x1B0 header, the same 0x5C AnimData). So one is read from the player's linked
 * disc, LZ77 undone if it was packed, checked (port/include/port/anim_check.h) and handed to the game as a file of
 * its own under a name of ours ("spm_<name>", and its texture "spm_<texture>-"), which animPoseEntry then loads
 * like any of the disc's. Nothing is written anywhere: the files live in memory for this run.
 *
 * Tests: $TTYD_SPM_MODEL=<a model's file name> (or "first": the first of /a/ that passes) puts that model beside
 * Mario in the field, playing its first animation ("[spm] model ...: drawn beside Mario"). */
#include "port/spm.h"
#include "port/pixl.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/animdrv.h"
#include "driver/dispdrv.h"
#include "mario/mario.h"
#include "mario/mariost.h"
#include "port/anim_check.h"
#include "port/costume.h"
#include "port/mods.h"
#include "system.h"
#include <dolphin/mtx.h>

#define MODEL_MAX (8u << 20)
#define INSTALLED_MAX 96 /* (13 Pixls and ~19 gate and effect models already filled 32: past it, each use read the
                            model from the disc and handed it over again) */

static char sInstalled[INSTALLED_MAX][64]; /* the SPM files handed to the game this run */
static int sInstalledCount;

static uint32_t be32(const unsigned char* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* a model file's first animation's name (the anim table at 0x1AC, its count at 0x148), "" none */
static void firstAnim(const unsigned char* m, size_t size, char* out, size_t outSize) {
    const uint32_t count = be32(m + 0x148), at = be32(m + 0x1AC);
    out[0] = '\0';
    if (count > 0 && at + 0x40 <= size) {
        snprintf(out, outSize, "%.59s", (const char*)m + at);
    }
}

/* Gear Super Paper Mario shows and hides from its own code, never from an animation: in its models it's visible
 * by default, so drawn as it is every hero would wear Chapter 4's space helmet and the sprout on top of it. The
 * group table (0x1A8, 0x58 each: name, brother, child, shape, visibility index) and the default visibility
 * (0x1A0, a byte each) are offsets in the file as it's stored. */
#define GEAR_DEPTH 16
static const char* const kGear[] = {"Sp_boushi|all", "Kinome|all"};
/* And the other way: a part Super Paper Mario's code shows that the file hides by default. Boomer's body colour
 * (FRY_bakudan's body_col_01..03, all hidden in the file: drawn as stored he is a ring with wings, his fuse and his
 * eyes, no bomb; owner's clips 2026-11-17): the first, his blue */
static const char* const kShown[] = {"body_col_01"};

/* group g and everything under it (its child, the child's brothers, theirs ...) hidden */
static int hideSubtree(unsigned char* m, size_t size, uint32_t groups, uint32_t vis, int32_t count, int32_t g,
                       int depth) {
    const unsigned char* e;
    int32_t c, v;
    int n = 0, steps;
    if (g < 0 || g >= count || depth > GEAR_DEPTH) {
        return 0;
    }
    e = m + groups + (size_t)g * 0x58;
    v = (int32_t)be32(e + 0x4C);
    if (v >= 0 && vis + (uint32_t)v < size) {
        m[vis + (uint32_t)v] = 0;
        n++;
    }
    /* its children: the child, then that one's brothers (bounded: a bad chain can't loop forever) */
    for (c = (int32_t)be32(e + 0x44), steps = 0; c >= 0 && c < count && steps < count; steps++) {
        n += hideSubtree(m, size, groups, vis, count, c, depth + 1);
        c = (int32_t)be32(m + groups + (size_t)c * 0x58 + 0x40);
    }
    return n;
}

int portSpmModelHideGear(unsigned char* m, size_t size) {
    uint32_t groups, vis;
    int32_t count, g;
    size_t k;
    int n = 0;
    if (m == NULL || size < 0x1B0) {
        return 0;
    }
    count = (int32_t)be32(m + 0x144);
    vis = be32(m + 0x1A0);
    groups = be32(m + 0x1A8);
    if (count <= 0 || groups >= size || (size - groups) / 0x58 < (size_t)count || vis >= size) {
        return 0;
    }
    for (g = 0; g < count; g++) {
        const char* name = (const char*)m + groups + (size_t)g * 0x58;
        for (k = 0; k < sizeof(kGear) / sizeof(kGear[0]); k++) {
            if (strncmp(name, kGear[k], 64) == 0) {
                n += hideSubtree(m, size, groups, vis, count, g, 0);
            }
        }
        for (k = 0; k < sizeof(kShown) / sizeof(kShown[0]); k++) {
            const int32_t v = (int32_t)be32(m + groups + (size_t)g * 0x58 + 0x4C);
            if (strncmp(name, kShown[k], 64) == 0 && v >= 0 && vis + (uint32_t)v < size) {
                m[vis + (uint32_t)v] = 1;
                n++;
            }
        }
    }
    return n;
}

int portSpmModelInstall(const char* spmName,char* as, size_t asSize, char* why, size_t whySize) {
    char path[128], tex[80], ourTex[80], anim[64];
    unsigned char* m;
    unsigned char* t = NULL;
    size_t mSize = 0, tSize = 0;
    int i;
    snprintf(as, asSize, "spm_%s", spmName);
    for (i = 0; i < sInstalledCount; i++) {
        if (strcmp(sInstalled[i], spmName) == 0) {
            return 1; /* (handed over already this run) */
        }
    }
    if (!portSpmLinked()) {
        snprintf(why, whySize, "not linked");
        return 0;
    }
    snprintf(path, sizeof(path), "a/%s", spmName);
    m = (unsigned char*)portSpmLoad(path, MODEL_MAX, &mSize);
    if (m == NULL) {
        snprintf(why, whySize, "no %s", path);
        return 0;
    }
    /* (the first word isn't a fixed header size: TTYD's own models have other values there, so the check below,
       every table inside the file, is what says it's one) */
    if (mSize < 0x1B0) {
        snprintf(why, whySize, "%s is too short for an AnimPose file (%u bytes)", path, (unsigned)mSize);
        free(m);
        return 0;
    }
    if (!portAnimCheckModel(m, (uint32_t)mSize, NULL, NULL, why, whySize)) {
        free(m);
        return 0;
    }
    /* its texture: "a/<texture>-" as TTYD names them (else the name alone) */
    snprintf(tex, sizeof(tex), "%.63s", (const char*)m + 0x44);
    snprintf(path, sizeof(path), "a/%s-", tex);
    t = (unsigned char*)portSpmLoad(path, MODEL_MAX, &tSize);
    if (t == NULL) {
        snprintf(path, sizeof(path), "a/%s", tex);
        t = (unsigned char*)portSpmLoad(path, MODEL_MAX, &tSize);
    }
    if (t == NULL) {
        snprintf(why, whySize, "its texture %s isn't there", tex);
        free(m);
        return 0;
    }
    /* ours: the model's own name (0x4) made the name it's served as, as every TTYD file's is: animPoseEntry finds
       a loaded file by that name, and a pose's file name is how we know it's ours (else every frame loads it
       anew and fills the pool), and the texture's name in the model made spm_<texture> (both fields 64 bytes) */
    portSpmModelHideGear(m, mSize);
    memset(m + 0x4, 0, 64);
    memcpy(m + 0x4, as, strlen(as) < 63 ? strlen(as) : 63);
    snprintf(ourTex, sizeof(ourTex), "spm_%.58s", tex);
    memset(m + 0x44, 0, 64);
    memcpy(m + 0x44, ourTex, strlen(ourTex));
    snprintf(path, sizeof(path), "/a/%s", as);
    portModsSetHostFile(path, m, mSize);
    snprintf(path, sizeof(path), "/a/%s-", ourTex);
    portModsSetHostFile(path, t, tSize);
#ifdef TTYD_BACKEND_AURORA
    /* (Aurora's overlay takes the host files again: those alone. A whole portModsReload here rescanned the mods and
       texture packs and flushed every texture, once per model: seven in a room's first frames with the Pixl party,
       one more for each new gate model; a phone took most of a minute) */
    portModsHostFilesApply();
#endif
    firstAnim(m, mSize, anim, sizeof(anim));
    printf("[spm] model a/%s: %u animations (first %s), texture %s (%u bytes): given to the game as a/%s\n", spmName,
           be32(m + 0x148), anim[0] != '\0' ? anim : "none", tex, (unsigned)tSize, as);
    fflush(stdout);
    if (sInstalledCount < INSTALLED_MAX) {
        snprintf(sInstalled[sInstalledCount++], sizeof(sInstalled[0]), "%s", spmName);
    }
    free(m);
    free(t);
    return 1;
}

/* ---- The test model beside Mario ---- */

static struct {
    int tried;
    int ok;
    char as[80];
    char anim[64];
    int pose; /* + 1, 0 none */
    unsigned shown;
} sTest;

static int poseOurs(void) {
    AnimationPose* p;
    if (sTest.pose == 0) {
        return 0;
    }
    p = animPoseGetAnimPosePtr(sTest.pose - 1);
    return p != NULL && (p->flags & ANIM_POSE_FLAG_USED) &&
           strcmp(animPoseGetAnimBaseDataPtr(sTest.pose - 1)->fileName, sTest.as) == 0;
}

static void testDisp(CameraId camId, void* param) {
    MarioWork* mario = marioGetPtr();
    Mtx m, t;
    int xlu;
    (void)camId;
    (void)param;
    if (!poseOurs() || mario == NULL) {
        return;
    }
    PSMTXScale(m, 1.0f, 1.0f, 1.0f);
    PSMTXTrans(t, mario->position.x + 40.0f, mario->position.y, mario->position.z + 10.0f);
    PSMTXConcat(t, m, m);
    for (xlu = 1; xlu <= 3; xlu++) { /* (as the game draws a field model, npcdrv.c: three passes, scale 2) */
        animPoseDrawMtx(sTest.pose - 1, m, xlu, 0.0f, 2.0f);
    }
}

/* the test's model: named, or the first of /a/ that installs */
static void testInstall(const char* want) {
    char why[200];
    int i, n;
    sTest.tried = 1;
    if (strcmp(want, "first") != 0) {
        sTest.ok = portSpmModelInstall(want, sTest.as, sizeof(sTest.as), why, sizeof(why));
        if (!sTest.ok) {
            printf("[spm] model a/%s: not given to the game: %s\n", want, why);
        }
    } else {
        n = portSpmFileCount();
        for (i = 0; i < n && !sTest.ok; i++) {
            const char* p = portSpmFilePath(i);
            if (strncmp(p, "/a/", 3) == 0 && strchr(p + 3, '/') == NULL && p[strlen(p) - 1] != '-') {
                sTest.ok = portSpmModelInstall(p + 3, sTest.as, sizeof(sTest.as), why, sizeof(why));
            }
        }
        if (!sTest.ok) {
            printf("[spm] model: none of /a/ could be given to the game\n");
        }
    }
    fflush(stdout);
}

void portSpmModelsFrame(void) {
    static const char* sWant;
    MarioWork* mario;
    Vec v;
    portSpmPixlsFrame();     /* (the Pixl following Mario, a Lab: spm_pixls_pc.c) */
    pixlFrame();              /* (Pixls v2: port/include/port/pixl.h) */
    portSpmPixlPartyFrame(); /* (the Pixl in a partner's place in battle, a Lab: spm_pixl_party_pc.c) */
    if (sWant == NULL) {
        sWant = getenv("TTYD_SPM_MODEL");
        if (sWant == NULL) {
            sWant = "";
        }
    }
    /* (not before a map is up, as the Pixl follower: the first map's loading would leave it at the title's origin) */
    if (sWant[0] == '\0' || gp == NULL || gp->inBattle || gp->currentMapName[0] == '\0' ||
        (mario = marioGetPtr()) == NULL || !portSpmLinked()) {
        return;
    }
    if (!sTest.tried) {
        testInstall(sWant);
    }
    if (!sTest.ok) {
        return;
    }
    if (!poseOurs()) {
        int id;
        if (!portCosmeticPoolRoom()) {
            return;
        }
        id = animPoseEntry(sTest.as, 2);
        if (id < 0) {
            return;
        }
        sTest.pose = id + 1;
        {
            AnimationPoseData* d = animPoseGetAnimBaseDataPtr(id);
            sTest.anim[0] = '\0';
            if (d != NULL && d->animCount > 0) {
                snprintf(sTest.anim, sizeof(sTest.anim), "%s", d->anims[0].name);
                animPoseSetAnim(id, sTest.anim, 1);
            }
            printf("[spm] model %s: drawn beside Mario in %s (anim %s, %d animations)\n", sTest.as,
                   gp->currentMapName, sTest.anim[0] != '\0' ? sTest.anim : "none", d != NULL ? (int)d->animCount : 0);
            fflush(stdout);
        }
    }
    if (sTest.shown != gp->retraceCount) {
        animPoseMain(sTest.pose - 1);
        sTest.shown = gp->retraceCount;
    }
    v = mario->position;
    v.x += 40.0f;
    dispEntry(CAMERA_3D, dispCalcZ(&v), 1, testDisp, NULL);
}
