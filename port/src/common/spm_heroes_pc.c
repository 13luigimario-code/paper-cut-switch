/* Super Paper Mario's heroes in Play as (port/include/port/spm.h, a Lab "spm_heroes"): Mario, Luigi, Peach,
 * Bowser and Mr. L as the player's own linked disc has them, each a character pack made in memory
 * (port/include/port/char_pack.h portCharPackAddSource, docs/CHARACTER_PACKS.md) over the built-in pick it
 * plays as. The pack's files are served from here: a character.txt written below, and the model and its
 * texture read from the disc where they are (a/p_mario, a/p_mario-, ...). char_pack_pc.c checks them as it
 * checks any pack's, serves them to the game under names of its own and makes the pick; nothing is written
 * anywhere and nothing of the disc's is kept past the run.
 *
 * The parity rule (docs/PLAY_AS.md: every animation of Mario's has one of the pick's): SPM's sets are smaller
 * than TTYD's Mario's (no hammer variants, paper modes, spin, ...), so each of Mario's 196 animations gets one
 * of the hero's as a stand-in, in this order:
 *   1. the alias table below (Mario's name -> SPM names, ours: by what the moves are);
 *   2. the same name (SPM keeps TTYD's letters: S_1 stand, W_1 walk, R_1 run, J_1A/B/C jump, D_ hurt, T_ talk),
 *      then without its last letter (H_1A -> H_1), then with A or B (H_1 -> H_1A);
 *   3. the plain move of its kind (luigi_pc.c plainMove's kinds), resolved to one the model has.
 * Mario's back-facing animations (M_W_1R) take the hero's own "R" twin where it has one (SPM's Luigi and Mr. L
 * do), else the front one. The plain moves are written too, so the runtime fallback (luigi_pc.c haveAnim) has
 * the hero's own move for anything the table missed: the hero never turns back into the base mid-scene.
 * tools/port/anim_parity.py spm checks the table and, on a real disc's folder, every hero's stand-ins. */
#include "port/spm.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/char_pack.h"
#include "port/labs.h"
#include "port/mods.h"

#define LOG(...) (printf("[spm] " __VA_ARGS__), putchar('\n'), fflush(stdout))
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define MODEL_MAX (16u << 20)
#define TEXT_MAX (48 * 1024)

/* Mario's animations (field and battle; names only), as char_pack_pc.c counts them */
static const struct {
    const char* name;
    int battle;
} kMarioAnims[] = {
#include "play_as_mario_anims.inc"
};

typedef struct Hero {
    const char* label;   /* the pack's "folder": what the choice lists */
    const char* id;      /* the pack's id (character_pack.txt keeps it) */
    const char* name;    /* in the text, English (and de fr es it) */
    const char* nameJa;  /* in Japanese, UTF-8 kana (ASCII allowed) */
    const char* base;    /* the built-in it plays as */
    const char* pronouns;
    const char* files[2]; /* the disc's model, first found */
} Hero;

static const Hero kHeroes[PORT_SPM_HEROES] = {
    {"Mario (Super Paper Mario)", "spm.mario", "Mario", "\xE3\x83\x9E\xE3\x83\xAA\xE3\x82\xAA", "mario", "he",
     {"p_mario", "p_wii_mario"}},
    {"Luigi (Super Paper Mario)", "spm.luigi", "Luigi", "\xE3\x83\xAB\xE3\x82\xA4\xE3\x83\xBC\xE3\x82\xB8",
     "luigi", "he", {"p_luigi", "p_wii_luigi"}},
    {"Peach (Super Paper Mario)", "spm.peach", "Peach", "\xE3\x83\x94\xE3\x83\xBC\xE3\x83\x81", "peach", "she",
     {"p_peach", "p_wii_peach"}},
    {"Bowser (Super Paper Mario)", "spm.bowser", "Bowser", "\xE3\x82\xAF\xE3\x83\x83\xE3\x83\x91", "bowser", "he",
     {"p_kuppa", "p_wii_kuppa"}},
    {"Mr. L (Super Paper Mario)", "spm.mr_l", "Mr. L", "\xE3\x83\x9F\xE3\x82\xB9\xE3\x82\xBF\xE3\x83\xBC" "L",
     "luigi", "he", {"e_dark_luigi", NULL}},
};

/* 1. the alias table: Mario's (without M_ and a back R) -> SPM's, first the hero has; "" ends a list */
static const struct {
    const char* mario;
    const char* spm[4];
} kAlias[] = {
    /* standing, idling: TTYD's extra stands are a still Mario */
    {"Z_9", {"Z_1", "S_1"}},
    {"S_3", {"S_3", "S_1"}},
    {"S_4", {"S_1"}},
    {"S_5", {"S_5", "S_1"}},
    /* walking and running variants */
    {"W_4A", {"W_1"}},
    {"W_4B", {"W_1"}},
    {"W_4C", {"W_1"}},
    {"W_5", {"W_1"}},
    {"W_6", {"W_1"}},
    {"W_7", {"W_1"}},
    /* jumps: up, in the air, landing (battle's J_1D lands) */
    {"J_1A", {"J_1A", "J_1B"}},
    {"J_1D", {"J_1C"}},
    {"J_5A", {"J_1A", "J_1B"}},
    {"J_5B", {"J_1C"}},
    /* falling */
    {"Y_1", {"J_1C", "J_1B"}},
    {"Y_2", {"J_1C", "J_1B"}},
    {"Y_3", {"J_1C", "J_1B"}},
    /* hurt: TTYD's numbered ones by the first the hero has */
    {"D_7B", {"D_7", "D_1", "D_1A"}},
    {"D_8", {"D_8", "D_1", "D_1A"}},
    {"U_3", {"D_2", "D_1", "D_1A"}},
    /* the hammer (SPM's H_1A-D swing) */
    {"H_1", {"H_1A", "H_1B"}},
    {"H_2", {"H_1B", "H_1A"}},
    {"H_3", {"H_1C", "H_1B"}},
    {"H_4", {"H_1D", "H_1C"}},
    {"H_5", {"H_1B"}},
    {"H_12", {"H_1B"}},
};

/* the plain moves (char_pack.h's kinds), first the hero has */
static const char* const kPlainKinds[9] = {"idle", "stand", "walk", "run", "talk", "up", "down", "hurt", "attack"};
static const char* const kPlain[9][4] = {
    {"Z_1", "S_1"},
    {"S_1"},
    {"W_1"},
    {"R_1", "W_1"},
    {"T_1", "S_1"},
    {"J_1A", "J_1B", "S_1"},
    {"J_1C", "J_1B", "S_1"},
    {"D_1", "D_1A", "S_1"},
    {"H_1B", "H_1A", "A_1_a", "S_1"},
};

/* the kind of one of Mario's (luigi_pc.c plainMove's tests, in its order) */
static int kindOf(const char* m) {
    if (!strcmp(m, "M_Z_1") || !strcmp(m, "M_Z_1R")) {
        return 0;
    }
    if (!strncmp(m, "M_W_", 4)) {
        return 2;
    }
    if (!strncmp(m, "M_R_", 4)) {
        return 3;
    }
    if (!strncmp(m, "M_J_1A", 6) || !strncmp(m, "M_J_5A", 6) || !strncmp(m, "M_A_3A", 6)) {
        return 5;
    }
    if (!strncmp(m, "M_J_", 4) || !strncmp(m, "M_A_", 4) || !strncmp(m, "M_Y_", 4)) {
        return 6;
    }
    if (!strncmp(m, "M_D_", 4) || !strncmp(m, "M_U_3", 5) || !strncmp(m, "M_Z_", 4)) {
        return 7;
    }
    if (!strncmp(m, "M_I_2", 5) || !strncmp(m, "M_I_3", 5) || !strncmp(m, "M_N_B", 5)) {
        return 4;
    }
    if (!strncmp(m, "M_H_", 4)) {
        return 8;
    }
    return 1;
}

static int isBack(const char* m) {
    const size_t n = strlen(m);
    return n > 4 && m[n - 1] == 'R' && m[n - 2] != '_';
}

static uint32_t be32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---- One hero's model: its animations' names ---- */

typedef struct Anims {
    const uint8_t* m;
    uint32_t size, count, at;
    char prefix[24]; /* "mario_", "d_luigi_", "" (SPM's Peach and Bowser) */
} Anims;

static int animsRead(Anims* a, const uint8_t* m, size_t size) {
    uint32_t i;
    memset(a, 0, sizeof(*a));
    if (size < 0x1B0) {
        return 0;
    }
    a->m = m;
    a->size = (uint32_t)size;
    a->count = be32(m + 0x148);
    a->at = be32(m + 0x1AC);
    if (a->at > a->size || a->count > (a->size - a->at) / 0x40) {
        return 0;
    }
    /* the prefix: the stand's name without "S_1" */
    for (i = 0; i < a->count; i++) {
        const char* n = (const char*)m + a->at + 0x40 * i;
        const size_t len = strnlen(n, 0x3C);
        if (len >= 3 && len - 3 < sizeof(a->prefix) && !strncmp(n + len - 3, "S_1", 3) &&
            (len == 3 || n[len - 4] == '_')) {
            snprintf(a->prefix, sizeof(a->prefix), "%.*s", (int)(len - 3), n);
            return 1;
        }
    }
    return 0; /* (no stand: not a hero's model) */
}

/* the hero's animation <prefix><suffix>, into out; 1 if it has it */
static int has(const Anims* a, const char* suffix, char* out, size_t outSize) {
    char want[64];
    uint32_t i;
    snprintf(want, sizeof(want), "%s%s", a->prefix, suffix);
    for (i = 0; i < a->count; i++) {
        if (!strncmp((const char*)a->m + a->at + 0x40 * i, want, 0x3C)) {
            snprintf(out, outSize, "%s", want);
            return 1;
        }
    }
    return 0;
}

/* a suffix, or (back) its R twin first */
static int hasMaybeBack(const Anims* a, const char* suffix, int back, char* out, size_t outSize) {
    char r[48];
    if (back) {
        snprintf(r, sizeof(r), "%sR", suffix);
        if (has(a, r, out, outSize)) {
            return 1;
        }
    }
    return has(a, suffix, out, outSize);
}

static int plainOf(const Anims* a, int kind, int back, char* out, size_t outSize) {
    int k;
    for (k = 0; k < 4 && kPlain[kind][k] != NULL; k++) {
        if (hasMaybeBack(a, kPlain[kind][k], back, out, outSize)) {
            return 1;
        }
    }
    return 0;
}

/* Mario's animation mario -> the hero's (steps 1-3 above); 0 only for a model with no stand at all */
static int standInFor(const Anims* a, const char* mario, char* out, size_t outSize) {
    char core[48], cut[48];
    const int back = isBack(mario);
    int i, k;
    size_t n;
    snprintf(core, sizeof(core), "%s", mario + 2); /* (without "M_") */
    if (back) {
        core[strlen(core) - 1] = '\0';
    }
    for (i = 0; i < COUNT(kAlias); i++) {
        if (!strcmp(kAlias[i].mario, core)) {
            for (k = 0; k < 4 && kAlias[i].spm[k] != NULL; k++) {
                if (hasMaybeBack(a, kAlias[i].spm[k], back, out, outSize)) {
                    return 1;
                }
            }
        }
    }
    if (hasMaybeBack(a, core, back, out, outSize)) {
        return 1;
    }
    n = strlen(core);
    if (n > 3 && core[n - 1] >= 'A' && core[n - 1] <= 'Z' && core[n - 2] != '_') {
        snprintf(cut, sizeof(cut), "%.*s", (int)(n - 1), core);
        if (hasMaybeBack(a, cut, back, out, outSize)) {
            return 1;
        }
    }
    if (core[n - 1] >= '0' && core[n - 1] <= '9') {
        snprintf(cut, sizeof(cut), "%sA", core);
        if (hasMaybeBack(a, cut, back, out, outSize)) {
            return 1;
        }
        snprintf(cut, sizeof(cut), "%sB", core);
        if (hasMaybeBack(a, cut, back, out, outSize)) {
            return 1;
        }
    }
    return plainOf(a, kindOf(mario), back, out, outSize) || plainOf(a, 1, 0, out, outSize);
}

/* ---- The packs ---- */

typedef struct Made {
    int ok;             /* made: pack is its char_pack.h index */
    int pack;
    const char* file;   /* the disc's model it was made from */
    char text[TEXT_MAX]; /* its character.txt */
    size_t textSize;
} Made;

static Made sMade[PORT_SPM_HEROES];
static int sTried[PORT_SPM_HEROES]; /* (once per link: a refused one isn't tried every frame) */
static char sTriedFor[PORT_SPM_HEROES][1024];
static int sAllowed; /* portCharPacksInit has run (packs are added after the folder's) */

static void* dupBytes(const void* p, size_t n) {
    void* d = malloc(n + 1);
    if (d != NULL) {
        memcpy(d, p, n);
        ((char*)d)[n] = 0;
    }
    return d;
}

/* a model's animation from to to (in place; the anim table at 0x1AC, 0x40 each, its count at 0x148), if it has
   from and not to */
static void renameAnim(unsigned char* m, size_t size, const char* from, const char* to) {
    const uint32_t count = ((uint32_t)m[0x148] << 24) | ((uint32_t)m[0x149] << 16) | ((uint32_t)m[0x14A] << 8) |
                           m[0x14B];
    const uint32_t at = ((uint32_t)m[0x1AC] << 24) | ((uint32_t)m[0x1AD] << 16) | ((uint32_t)m[0x1AE] << 8) |
                        m[0x1AF];
    uint32_t i;
    char* hit = NULL;
    if (size < 0x1B0 || at >= size || (size - at) / 0x40 < count) {
        return;
    }
    for (i = 0; i < count; i++) {
        char* name = (char*)m + at + i * 0x40;
        if (strncmp(name, to, 60) == 0) {
            return;
        }
        if (strncmp(name, from, 60) == 0) {
            hit = name;
        }
    }
    if (hit != NULL) {
        memset(hit, 0, 60);
        memcpy(hit, to, strlen(to) < 59 ? strlen(to) : 59);
    }
}

/* the pack's files: its character.txt, its model as "a/spmh<k>", the rest of a/ from the disc */
static void* serve(void* user, const char* rel, size_t max, size_t* size) {
    const int k = (int)(intptr_t)user;
    char alias[16], path[96];
    *size = 0;
    if (k < 0 || k >= PORT_SPM_HEROES || sMade[k].file == NULL) {
        return NULL;
    }
    if (!strcmp(rel, "character.txt")) {
        *size = sMade[k].textSize;
        return dupBytes(sMade[k].text, sMade[k].textSize);
    }
    snprintf(alias, sizeof(alias), "a/spmh%d", k);
    if (!strcmp(rel, alias)) {
        void* m;
        snprintf(path, sizeof(path), "a/%s", sMade[k].file);
        m = portSpmLoad(path, max, size);
        portSpmModelHideGear((unsigned char*)m, m != NULL ? *size : 0); /* (no space helmet and sprout) */
        if (m != NULL && !strcmp(kHeroes[k].base, "bowser")) {
            /* his Fire Breath: our Bowser's (fire_breath_pc.c) plays his disc's KPA_A_1A-D (inhale, lunge,
               breath, close); SPM's Bowser has the same four as A_1_a-d */
            static const char* const kBreath[4][2] = {
                {"A_1_a", "KPA_A_1A"}, {"A_1_b", "KPA_A_1B"}, {"A_1_c", "KPA_A_1C"}, {"A_1_d", "KPA_A_1D"}};
            int b;
            for (b = 0; b < 4; b++) {
                renameAnim((unsigned char*)m, *size, kBreath[b][0], kBreath[b][1]);
            }
        }
        return m;
    }
    if (!strncmp(rel, "a/", 2) && strchr(rel + 2, '/') == NULL) {
        return portSpmLoad(rel, max, size); /* (its texture, by the name in the model) */
    }
    return NULL;
}

static void put(Made* m, const char* fmt, const char* a, const char* b) {
    const int n = snprintf(m->text + m->textSize, sizeof(m->text) - m->textSize, fmt, a, b);
    if (n > 0 && m->textSize + (size_t)n < sizeof(m->text)) {
        m->textSize += (size_t)n;
    }
}

/* hero k's character.txt from its model's animations; 0 if the disc has no model of it with a stand */
static int writeManifest(int k, Made* out) {
    const Hero* h = &kHeroes[k];
    uint8_t* m = NULL;
    size_t size = 0;
    Anims a;
    char to[64], line[16];
    int f, i, kind, own = 0;
    for (f = 0; f < 2 && h->files[f] != NULL; f++) {
        char path[96];
        snprintf(path, sizeof(path), "a/%s", h->files[f]);
        if ((m = (uint8_t*)portSpmLoad(path, MODEL_MAX, &size)) != NULL && animsRead(&a, m, size)) {
            break;
        }
        free(m);
        m = NULL;
    }
    if (m == NULL) {
        return 0;
    }
    out->file = h->files[f];
    out->textSize = 0;
    snprintf(line, sizeof(line), "spmh%d", k);
    put(out, "# made by Paper Cut from the linked Super Paper Mario's %s%s\nformat=1\n", out->file, "");
    put(out, "id=%s\nname=%s\n", h->id, h->name);
    put(out, "name.ja=%s\nbase=%s\n", h->nameJa, h->base);
    put(out, "pronouns=%s\nmodel=%s\n", h->pronouns, line);
    put(out, "author=%s%s\n", "Super Paper Mario (your own disc)", "");
    if (!strcmp(h->base, "bowser")) {
        /* his mouth: SPM's Bowser is drawn taller than ours (no 0.7), his Fire Breath from where it opens */
        put(out, "breath_up=%s%s\n", "38", "");
    }
    for (kind = 0; kind < 9; kind++) {
        if (plainOf(&a, kind, 0, to, sizeof(to))) {
            put(out, "plain.%s=%s\n", kPlainKinds[kind], to);
        }
        if (plainOf(&a, kind, 1, to, sizeof(to))) {
            put(out, "plain_back.%s=%s\n", kPlainKinds[kind], to);
        }
    }
    for (i = 0; i < COUNT(kMarioAnims); i++) {
        int j, dup = 0;
        for (j = 0; j < i; j++) {
            dup |= !strcmp(kMarioAnims[j].name, kMarioAnims[i].name);
        }
        if (dup) {
            continue; /* (a name in both field and battle: one stand-in) */
        }
        if (standInFor(&a, kMarioAnims[i].name, to, sizeof(to))) {
            put(out, "standin.%s=%s\n", kMarioAnims[i].name, to);
            own++;
        }
    }
    free(m);
    LOG("hero %s: a/%s, %d of Mario's animations given one of its own", h->name, out->file, own);
    return 1;
}

int portSpmHeroesAdd(int atStart) {
    int k, made = 0, added = 0;
    if (atStart) {
        sAllowed = 1;
    }
    if (!sAllowed || !portLabOn("spm_heroes") || !portSpmLinked()) {
        for (k = 0; k < PORT_SPM_HEROES; k++) {
            made += sMade[k].ok;
        }
        return made;
    }
    for (k = 0; k < PORT_SPM_HEROES; k++) {
        if (sMade[k].ok) {
            made++;
            continue;
        }
        if (sTried[k] && !strcmp(sTriedFor[k], portSpmSource())) {
            continue;
        }
        sTried[k] = 1;
        snprintf(sTriedFor[k], sizeof(sTriedFor[k]), "%s", portSpmSource());
        sMade[k].pack = -1;
        if (!writeManifest(k, &sMade[k])) {
            LOG("hero %s: the linked disc has no %s with a stand; not made", kHeroes[k].name, kHeroes[k].files[0]);
            sMade[k].file = NULL;
            continue;
        }
        sMade[k].pack = portCharPackAddSource(kHeroes[k].label, serve, (void*)(intptr_t)k);
        if (sMade[k].pack >= 0) {
            sMade[k].ok = 1;
            made++;
            added++;
        } else {
            LOG("hero %s: not made (the log's [charpack] line says why)", kHeroes[k].name);
        }
    }
#ifdef TTYD_BACKEND_AURORA
    if (added > 0 && !atStart) {
        portModsReload(); /* (Aurora's overlay takes the new host files at a reload) */
    }
#endif
    return made;
}

int portSpmHeroPack(int k) {
    return k >= 0 && k < PORT_SPM_HEROES && sMade[k].ok ? sMade[k].pack : -1;
}
