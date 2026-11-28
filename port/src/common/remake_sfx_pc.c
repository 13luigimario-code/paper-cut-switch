/* Remake sound effects (port/include/port/remake_sfx.h): the Switch remake's waves from the player's own sound
 * archive in place of the game's sound effects, slot by slot, as pm64_sfx_pc.c does for Paper Mario 64's. */
#include "port/remake_sfx.h"
#include "port/remake_names.h"

#include "port/audio_mix.h"
#include "port/labs.h"
#include "port/menu_tap.h"
#include "port/nx_audio.h"
#include "port/nx_sound_archive.h"
#include "port/practice.h"
#include "port/remake_music.h"
#include "port/remake_elf.h"
#include "port/remake_reverb.h"
#include "port/remake_toggle.h"
#include "port/settings.h"
#include "port/sound_shuffle.h"
#include "port/ui_kit.h"

#include "cam_road.h"
#include "driver/camdrv.h"
#include "driver/animdrv.h"
#include "driver/npcdrv.h"
#include "driver/seqdrv.h"
#include "driver/swdrv.h"
#include "evt/evt_story.h"
#include "mario/mario_pouch.h"
#include "mario/mariost.h"
#include "pmario_sound.h"

#include "remake_sound_tables.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 40        /* pmario_sound.c's effect slots */
#define VOICES 48
#define RATE 32000       /* the mixer's */
#define LIST 0x2000      /* pmario_sound.c's sound list indices */
#define CACHE_BYTES (48u << 20)
#define MAX_FRAMES (48000u * 60u) /* (a wave longer than a minute isn't a sound effect) */
#define FADE_FRAMES 320  /* 10 ms out on a stop */
#define LEVEL 0.9f       /* the remake's waves brought to the game's effects' loudness */
#define SAME_WAVE 4      /* voices of one wave at once: a fifth fades the oldest out (our own cap) */

const char* portRemakeSfxPair(const char* gcName, char* buf, unsigned bufSize) {
    size_t i;
    if (gcName == NULL || gcName[0] == '\0') {
        return NULL;
    }
    for (i = 0; i < (size_t)kPortRemakeSfxPairCount; i++) {
        if (strcmp(kPortRemakeSfxPairs[i].gc, gcName) == 0) {
            return rtNameOf(kPortRemakeSfxPairs[i].remake); /* (a key: port/remake_names.h) */
        }
    }
    /* the remake kept the game's own name for some (the voices): "SFX_X" is its "SE_X" */
    if (strncmp(gcName, "SFX_", 4) == 0 && buf != NULL && bufSize > 0) {
        snprintf(buf, bufSize, "SE_%s", gcName + 4);
        return buf;
    }
    return NULL;
}

/* ---- Text blips by who talks ---- */

#define BLIP_NAME "SFX_MESSAGE1_1" /* msgdrv.c's talking blip */
static char sSpeakerBlip[48];       /* the remake's blip for who talks now, "" the game's */
static char sLastBlip[48];          /* the last one looked up in the archive, and its sound */
static int sLastBlipPick = -1;

void portRemakeSfxSpeaker(const char* npcName) {
    const char* model = NULL;
    NpcEntry* npc;
    int i;
    sSpeakerBlip[0] = '\0';
    if (npcName == NULL || npcName[0] == '\0') {
        return;
    }
    npc = npcNameToPtr_NoAssert(npcName);
    if (npc == NULL) {
        return;
    }
    if (npc->poseId >= 0) {
        model = animPoseGetGroupName(npc->poseId, 0);
    }
    if ((model == NULL || model[0] == '\0') && npc->tribe != NULL) {
        model = npc->tribe->modelName;
    }
    if (model == NULL) {
        return;
    }
    for (i = 0; i < kPortRemakeSfxBlipCount; i++) {
        if (strncmp(model, kPortRemakeSfxBlips[i].gc, strlen(kPortRemakeSfxBlips[i].gc)) == 0) {
            snprintf(sSpeakerBlip, sizeof(sSpeakerBlip), "%s", rtNameOf(kPortRemakeSfxBlips[i].remake));
            return;
        }
    }
}

/* ---- The archive and its waves (game thread) ---- */

typedef struct Wave {
    int sound;        /* the archive's index, -1 free */
    short* pcm;       /* interleaved stereo */
    unsigned frames;
    unsigned loopStart, loopEnd; /* loopEnd 0: none */
    int rate;
    float gain;       /* the archive's volume (127 unity) */
    float pitch;
    unsigned duck;    /* the remake's kinds of music duck it fires while it plays (port/include/port/remake_music.h) */
    float send[2];    /* how much of it goes to the room's effect, buses A and B (port/include/port/remake_reverb.h) */
    int users;        /* voices playing it (the mixer's; under the lock) */
    unsigned lastUse;
} Wave;

static char sLock;
#define LOCK() while (__atomic_test_and_set(&sLock, __ATOMIC_ACQUIRE))
#define UNLOCK() __atomic_clear(&sLock, __ATOMIC_RELEASE)

static NxSar* sSar;
static int sSarTried;  /* 1 opened or failed; the folder's generation it was for */
static char sSarFolder[1024];
static Wave sWaves[256];
static size_t sCacheBytes;
static unsigned sClock;
/* per sound list index: the remake's sound (>= 0), -1 none, -2 not looked up yet; and its log done */
static int sPick[LIST];
static unsigned char sLogged[LIST];
static int sPickReady;
/* Footsteps on the floor: the remake picks a step by the floor's material. Mario's steps (the game picks one per
 * floor; the table pairs them to SE_SNK_FS_<material>_n) say what the floor is, and the small and mid-size feet of
 * everyone else (SE_CMN_Small_FS_/SE_CMN_Mid_FS_<material>n in the table) take that floor's sound when the remake
 * has it. Per sound list index: 1 Mario's step, 2 a foot that follows the floor, and the table's name for it. */
static signed char sStep[LIST];
/* The check against the game's own sound (salPcTagPeakTake: its voices run silently under the remake's): a remake
   sound that came out more than PARITY_DB quieter than the game's, or silent, where the game's is heard, is logged
   and from then on that sound plays the game's. Per sound list index: 1 fell back. */
#define PARITY_DB 10.0f
#define PARITY_HEARD 33 /* (an RMS of -60 dBFS: the game's is heard) */
#define PARITY_MS 250 /* (the window both are measured over, from first heard: hw_pcmixer.h SAL_PC_TAG_MS) */
static unsigned sMixFrame; /* (the mixer's frames) */
static unsigned char sQuiet[LIST];
/* Each remake sound brought to the game's loudness for that sound: the gain learned the first time both play
   (their RMS over PARITY_MS; 0 not learned yet), kept in the user folder's LEVELS_FILE (made on this device). */
#define MATCH_MIN 0.25f /* (-12 dB) */
#define MATCH_MAX 4.0f  /* (+12 dB) */
#define MATCH_PEAK 29000.f /* (no boost past about -1 dBFS) */
#define LEVELS_FILE "remake_sfx_levels.txt"
static float sMatch[LIST];
static int sQuietRead;
#define QUIET_FILE "remake_sfx_quiet.txt" /* (the user folder's: the sounds that fell back, one name a line, made on
                                             this device by the check, so they play right from the start next time) */

static void quietPath(char* out, size_t size) {
    snprintf(out, size, "%s/%s", portPracticeUserDir(), QUIET_FILE);
}

/* the sounds that fell back before, by name */
static void quietRead(void) {
    char path[1200], line[128];
    FILE* f;
    int i, n = portPsndSfxCount();
    sQuietRead = 1;
    snprintf(path, sizeof(path), "%s/%s", portPracticeUserDir(), LEVELS_FILE);
    f = fopen(path, "r");
    if (f != NULL) { /* "NAME dB" */
        while (fgets(line, sizeof(line), f) != NULL) {
            char nm[96];
            float db;
            if (sscanf(line, "%95s %f", nm, &db) != 2) {
                continue;
            }
            for (i = 0; i < n && i < LIST; i++) {
                const char* sn = portPsndSfxName(i);
                if (sn != NULL && strcmp(sn, nm) == 0) {
                    const float m = powf(10.f, db / 20.f);
                    sMatch[i] = m < MATCH_MIN ? MATCH_MIN : m > MATCH_MAX ? MATCH_MAX : m;
                }
            }
        }
        fclose(f);
    }
    quietPath(path, sizeof(path));
    f = fopen(path, "r");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        for (i = 0; i < n && i < LIST && line[0] != '\0'; i++) {
            const char* nm = portPsndSfxName(i);
            if (nm != NULL && strcmp(nm, line) == 0) {
                sQuiet[i] = 1;
            }
        }
    }
    fclose(f);
}

static void levelAdd(const char* name, float db) {
    char path[1200];
    FILE* f;
    snprintf(path, sizeof(path), "%s/%s", portPracticeUserDir(), LEVELS_FILE);
    f = fopen(path, "a");
    if (f != NULL) {
        fprintf(f, "%s %.2f\n", name, db);
        fclose(f);
    }
}

static void quietAdd(const char* name) {
    char path[1200];
    FILE* f;
    quietPath(path, sizeof(path));
    f = fopen(path, "a");
    if (f != NULL) {
        fprintf(f, "%s\n", name);
        fclose(f);
    }
}
static const char* sStepName[LIST];
static char sFloor[32]; /* the material of Mario's last step, "" none yet */
static int* sOn;
static int* sVol[3];
static int* sMute[3];
static int sLogAll = -1;

static FILE* openRel(const char* rel, void* user) {
    char path[1200];
    (void)user;
    return portRemakeFolderFile(rel, path, sizeof(path)) ? portRemakeOpenRead(path) : NULL;
}

static void declare(void) {
    if (sOn == NULL) {
        sOn = portSettingsDeclare("remake_sfx_on", 1, 0, 1);
        sVol[PORT_MIX_SFX] = portSettingsDeclare("sfx_volume", 100, 0, 100);
        sVol[PORT_MIX_AMBIENCE] = portSettingsDeclare("ambience_volume", 100, 0, 100);
        sMute[PORT_MIX_SFX] = portSettingsDeclare("sfx_mute", 0, 0, 1);
        sMute[PORT_MIX_AMBIENCE] = portSettingsDeclare("ambience_mute", 0, 0, 1);
    }
}

static int armedOn(const Wave* w);
static void disarmAll(void);
static int logAll(void);

static void dropAll(void) {
    int i;
    LOCK();
    disarmAll();
    for (i = 0; i < (int)(sizeof(sWaves) / sizeof(sWaves[0])); i++) {
        if (sWaves[i].pcm != NULL && sWaves[i].users == 0) {
            free(sWaves[i].pcm);
            sWaves[i].pcm = NULL;
            sWaves[i].sound = -1;
        }
    }
    sCacheBytes = 0;
    UNLOCK();
    for (i = 0; i < LIST; i++) {
        sPick[i] = -2;
    }
    memset(sLogged, 0, sizeof(sLogged));
    memset(sStep, 0, sizeof(sStep));
    memset(sQuiet, 0, sizeof(sQuiet));
    memset(sMatch, 0, sizeof(sMatch));
    sQuietRead = 0;
    sFloor[0] = '\0';
    sLastBlip[0] = '\0';
    sLastBlipPick = -1;
    sPickReady = 1;
}

/* ---- Telling the player why the remake's sounds don't all play (once per run each; on frames no menu covers) ---- */

enum { TELL_NONE, TELL_MISMATCH, TELL_MISSING, TELL_COUNT };
#define TELL_FRAMES 360 /* 6 s */
static int sTellWhat, sTellFrames;
static unsigned char sTold[TELL_COUNT];

static void tell(int what) {
    if (!sTold[what]) {
        sTold[what] = 1;
        sTellWhat = what;
        sTellFrames = TELL_FRAMES;
    }
}

static void tellFrame(void) {
    static const char* const kTell[TELL_COUNT][2] = {
        {"", ""},
        {"The remake's sound files don't match, so the game's sounds play.", "Extract the remake again."},
        {"Some of the remake's sound files are missing.", "Extract the remake again."},
    };
    if (sTellFrames <= 0 || sTellWhat <= TELL_NONE || sTellWhat >= TELL_COUNT || portMenuOpen() ||
        (seqGetSeq() != SEQ_GAME && seqGetSeq() != SEQ_BATTLE)) {
        return; /* (in play, not over a menu: the archive is opened at the first sound, the logos', so it waits) */
    }
    sTellFrames--;
    portUiPostNotice("remake_sfx_why", PORT_UI_AT_TOP, PORT_UI_ENGLISH | PORT_UI_SOUND, kTell[sTellWhat][0]);
    portUiPostNotice("remake_sfx_why2", PORT_UI_AT_TOP, PORT_UI_ENGLISH, kTell[sTellWhat][1]);
}

/* the archive of the folder linked now (opened again when another folder is picked) */
static NxSar* archive(void) {
    const char* folder = portRemakeMusicFolder();
    char why[160];
    if (sSarTried && strcmp(folder, sSarFolder) == 0) {
        return sSar;
    }
    portNxSarClose(sSar);
    sSar = NULL;
    snprintf(sSarFolder, sizeof(sSarFolder), "%s", folder);
    sSarTried = 1;
    dropAll();
    if (folder[0] == '\0') {
        return NULL;
    }
    if (rtRemakeVersion() == RT_REMAKE_UNSUPPORTED) {
        printf("[remake sfx] no sound archive: %s (the game's sounds play)\n", rtRemakeVersionMessage());
        fflush(stdout);
        return NULL;
    }
    sSar = portNxSarOpen(openRel, NULL, why, sizeof(why));
    if (sSar == NULL) {
        printf("[remake sfx] no sound archive: %s (the game's sounds play)\n", why);
    } else {
        int groups, missing, bad;
        printf("[remake sfx] sound archive: %d sounds\n", portNxSarCount(sSar));
        /* the archive and its group files agreeing: a folder mixing two dumps' files, or a group file cut short,
           would play noise where the remake's waves are; the game's own sounds play instead, and it's said */
        if (!portNxSarCheck(sSar, &groups, &missing, &bad, why, sizeof(why))) {
            printf("[remake sfx] the sound archive and its wave files don't agree: %s; the game's sounds play "
                   "(said on screen)\n",
                   why);
            portNxSarClose(sSar);
            sSar = NULL;
            tell(TELL_MISMATCH);
        } else {
            /* (a whole dump lacks two the archive names: said only when half are gone,
               a copy that left the folder out or whose names' case changed on a case-sensitive disk) */
            const int many = missing * 2 >= groups && missing > 0;
            printf("[remake sfx] sound archive check: %d group files, %d missing%s\n", groups, missing,
                   missing == 0 ? "" : many ? " (their sounds stay the game's; said on screen)"
                                            : " (their sounds stay the game's)");
            if (many) {
                tell(TELL_MISSING);
            }
        }
    }
    fflush(stdout);
    return sSar;
}

/* the archive's sound for a remake sound name: the name itself, else the sound its voice plays under another name
   (remake_sound_tables.h rsVoiceSound, followed through voices that name voices); -1 none. *via (may be NULL) gets
   the archive's name when it came through a voice, else NULL */
static int findSound(const char* name, const char** via) {
    int pick = portNxSarFind(sSar, name), hops;
    if (via != NULL) {
        *via = NULL;
    }
    for (hops = 0; pick < 0 && name != NULL && hops < 8 && rvDataLoad(); hops++) {
        if ((name = rsVoiceSound(name)) != NULL && (pick = portNxSarFind(sSar, name)) >= 0 && via != NULL) {
            *via = name;
        }
    }
    return pick;
}

static int chosen(void) {
    const char* e = getenv("TTYD_REMAKE_SFX");
    declare();
    if (e != NULL && e[0] != '\0') {
        return e[0] == '1';
    }
    return *sOn != 0 && portLabOn("remake_music");
}

int portRemakeSfxActive(void) {
    if (!sPickReady) {
        dropAll();
    }
    return chosen() && !portRemakeLookHeld() && archive() != NULL;
}

/* a wave's source: the archive's BFWAV, or a recorded stream's file */
static unsigned readSource(NxAudio* a, void* stream, short* pcm, unsigned frames) {
    unsigned got = 0;
    if (a != NULL) {
        return (unsigned)portNxAudioRead(a, pcm, (int)frames);
    }
    while (got < frames) {
        int n = portRemakeMusicStreamRead(stream, pcm + (size_t)got * 2u, (int)(frames - got));
        if (n <= 0) {
            break;
        }
        got += (unsigned)n;
    }
    return got;
}

static void closeSource(NxAudio* a, void* stream) {
    if (a != NULL) {
        portNxAudioClose(a);
    }
    if (stream != NULL) {
        portRemakeMusicStreamClose(stream);
    }
}

/* a cached wave of the archive's sound (decoded whole, stereo, at its own rate); NULL with why */
static Wave* waveFor(int sound, char* why, size_t whySize) {
    int i, free_ = -1, oldest = -1;
    size_t size = 0;
    unsigned char* data;
    NxSarSound info;
    NxAudioInfo ai;
    NxAudio* a;
    void* stream = NULL;
    Wave* w;
    for (i = 0; i < (int)(sizeof(sWaves) / sizeof(sWaves[0])); i++) {
        if (sWaves[i].pcm != NULL && sWaves[i].sound == sound) {
            sWaves[i].lastUse = ++sClock;
            return &sWaves[i];
        }
    }
    data = portNxSarLoadWave(sSar, sound, &size, &info, why, whySize);
    if (data == NULL) {
        /* a recorded stream (the cutscenes'): its own file, read by the remake music's reader */
        char rel[200], path[1200];
        PortRemakeStreamInfo si;
        void* st;
        if (!portNxSarSound(sSar, sound, &info) || info.kind != NX_SAR_STREAM) {
            return NULL;
        }
        snprintf(rel, sizeof(rel), "sound/stream/%s_opus_f.opus", portNxSarName(sSar, sound));
        if (!portRemakeFolderFile(rel, path, sizeof(path))) {
            snprintf(why, whySize, "%s isn't in the folder", rel);
            return NULL;
        }
        st = portRemakeMusicStreamOpen(path, &si, why, whySize);
        if (st == NULL) {
            return NULL;
        }
        if (si.length == 0 || si.length > MAX_FRAMES) {
            portRemakeMusicStreamClose(st);
            snprintf(why, whySize, "its stream is %u frames long", si.length);
            return NULL;
        }
        info.pitch = 1.0f;
        ai.length = si.length;
        ai.rate = si.rate;
        ai.hasLoop = si.loopEnd != 0;
        ai.loopStart = si.loopStart;
        ai.loopEnd = si.loopEnd;
        a = NULL;
        stream = st;
    } else {
        a = portNxAudioOpenMem(data, size, &ai, why, whySize); /* (data is its own from here) */
        if (a == NULL) {
            return NULL;
        }
        if (ai.length == 0 || ai.length > MAX_FRAMES) {
            portNxAudioClose(a);
            snprintf(why, whySize, "its wave is %u frames long", ai.length);
            return NULL;
        }
    }
    LOCK();
    /* a free place, or the least used one nobody plays (and room in the cache) */
    for (i = 0; i < (int)(sizeof(sWaves) / sizeof(sWaves[0])); i++) {
        if (sWaves[i].pcm == NULL) {
            if (free_ < 0) {
                free_ = i;
            }
        } else if (sWaves[i].users == 0 && !armedOn(&sWaves[i]) &&
                   (oldest < 0 || sWaves[i].lastUse < sWaves[oldest].lastUse)) {
            oldest = i;
        }
    }
    while ((free_ < 0 || sCacheBytes + ai.length * 4u > CACHE_BYTES) && oldest >= 0) {
        sCacheBytes -= sWaves[oldest].frames * 4u;
        free(sWaves[oldest].pcm);
        sWaves[oldest].pcm = NULL;
        sWaves[oldest].sound = -1;
        if (free_ < 0) {
            free_ = oldest;
        }
        oldest = -1;
        for (i = 0; i < (int)(sizeof(sWaves) / sizeof(sWaves[0])); i++) {
            if (sWaves[i].pcm != NULL && sWaves[i].users == 0 && !armedOn(&sWaves[i]) &&
                (oldest < 0 || sWaves[i].lastUse < sWaves[oldest].lastUse)) {
                oldest = i;
            }
        }
    }
    UNLOCK();
    if (free_ < 0) {
        closeSource(a, stream);
        snprintf(why, whySize, "every cached wave is playing");
        return NULL;
    }
    w = &sWaves[free_];
    {
        short* pcm = malloc((size_t)ai.length * 4u);
        if (pcm == NULL) {
            closeSource(a, stream);
            snprintf(why, whySize, "out of memory");
            return NULL;
        }
        const unsigned duck = portRemakeDuckKindsFor(portNxSarName(sSar, sound));
        const float sendA = portRemakeReverbSend(portNxSarName(sSar, sound), 0);
        const float sendB = portRemakeReverbSend(portNxSarName(sSar, sound), 1);
        ai.length = readSource(a, stream, pcm, ai.length);
        closeSource(a, stream);
        {
            /* at the mixer's rate once, as it's cached (port/audio_mix.h): the voices then step through it a frame
               at a time, with nothing folded back */
            const unsigned le = ai.hasLoop ? (ai.loopEnd < ai.length ? ai.loopEnd : ai.length) : 0;
            const unsigned ls = ai.hasLoop && ai.loopStart < le ? ai.loopStart : 0;
            unsigned m, ls2, le2;
            float lin;
            short* at = portResampleWave(pcm, ai.length, ls, le, (double)ai.rate * info.pitch / RATE, &m, &ls2, &le2,
                                         logAll() ? &lin : NULL);
            if (at != NULL) {
                if (logAll()) {
                    printf("[remake sfx] %s: %d Hz x %.3f to %d (a straight line: %.1f dB off)\n",
                           portNxSarName(sSar, sound), ai.rate, info.pitch, RATE, lin);
                    fflush(stdout);
                }
                free(pcm);
                pcm = at;
                ai.length = m;
                ai.hasLoop = le != 0;
                ai.loopStart = ls2;
                ai.loopEnd = le2;
                ai.rate = RATE;
                info.pitch = 1.0f;
            }
        }
        LOCK();
        w->duck = duck;
        w->send[0] = sendA;
        w->send[1] = sendB;
        w->pcm = pcm;
        w->sound = sound;
        w->frames = ai.length;
        w->loopStart = ai.hasLoop ? ai.loopStart : 0;
        w->loopEnd = ai.hasLoop ? (ai.loopEnd < ai.length ? ai.loopEnd : ai.length) : 0;
        w->rate = ai.rate;
        w->gain = (float)info.volume / 127.0f;
        w->pitch = info.pitch;
        w->users = 0;
        w->lastUse = ++sClock;
        sCacheBytes += (size_t)ai.length * 4u;
        UNLOCK();
    }
    return w;
}

/* ---- Slots and voices ---- */

typedef struct Slot {
    unsigned serial;
    Wave* wave;  /* armed: the remake's wave for its sound */
    int silent;  /* armed with nothing: a later part of a scene the remake plays as one sound (kSceneSounds) */
    int keep;    /* a scene's one sound: the game stopping its own part doesn't cut it (kSceneSounds) */
    int cat;     /* PORT_MIX_SFX or PORT_MIX_AMBIENCE */
    int started;
    int vol, pan;
    int live;    /* seen this frame (2), then 1 */
    int index;   /* its sound's list index, -1 none (for the check against the game's) */
    float peak;  /* the loudest its remake voices have been (the mixer's, before the sliders) */
    double energy; /* their sum of squares over the first PARITY_MS after first heard (as the game's) */
    int heardAt;   /* the mixer's frame it was first heard, -1 not yet */
    float match;   /* the gain that brings its remake sound to the game's loudness (1: as it is) */
    int learned;   /* match is its sound's learned one (else it follows the game's as both play) */
} Slot;

typedef struct Voice {
    Wave* wave;  /* NULL free */
    int owner;   /* its slot, -1 let finish */
    unsigned serial;
    double pos;  /* frames into the wave */
    double step;
    int vol, pan, cat;
    int fade;    /* frames left of a stop's fade, 0 none */
    unsigned born; /* (its start, for the oldest of one wave) */
    float match;   /* its slot's match, kept once the slot lets it finish */
} Voice;

static Slot sSlot[SLOTS];
static Voice sVoice[VOICES];
static unsigned sBorn;

/* (under the lock) a slot armed with w: it isn't let go from the cache */
static int armedOn(const Wave* w) {
    int i;
    for (i = 0; i < SLOTS; i++) {
        if (sSlot[i].wave == w) {
            return 1;
        }
    }
    return 0;
}

/* (under the lock) every slot let go: the folder changed */
static void disarmAll(void) {
    int i;
    for (i = 0; i < SLOTS; i++) {
        sSlot[i].wave = NULL;
        sSlot[i].silent = 0;
        sSlot[i].keep = 0;
    }
}

/* ---- Scenes the remake plays as one sound ----
   Where the game plays a scene as several short sounds one after another and the remake plays one sound over the
   whole scene, the scene's first call plays the remake's sound and its later parts play nothing (pairing each part
   would lay the scene's sound over itself once per call). A row: the room ("" any), the game's sound, the remake's
   ("-": nothing), and for a sound the game repeats under one name, how many frames after its previous call a call
   still belongs to the same scene (silent; 0: every call of it is the scene's start), and whether the remake's sound
   plays out when the game stops its own part early (keep: the game's part is a loop it stops partway through the
   scene). Our own matches of the game's scripts to scenes: Merlon's spell (tik_12: 7 parts), Merlee's (npcdrv's
   field and battle spell: 5 parts), the paper boat's fold (mot_ship: 4 calls 12 frames apart), the quiz statues'
   paper folds (hei_07 and aji_04: offscreen_to_quiz's 16 PUZZLE1 ticks, at most 666 ms apart, are the quiz's
   start; offscreen_to_normal's MOVE1 + PUZZLE2 steps, at most 666 ms apart, its end), a house front's flaps
   (evt_door's shop shutters and every house's evtWall panels: HOUSE_DOWN1 always plays beside house_open_se's
   HOUSE_OPEN1, whose pair is the whole fold), the Thousand-Year Door's monument crumbling (hei_00 evt_snd: 20
   cracks, at most 233 ms apart), the iron shutter (dou_05: the game's SLIDE_DOOR1_UP loop, stopped after 2 s, then
   its DOWN thud) and Bowser's dive into the sea (muj_20 muj_20_koopa_evt: the game's KUPPA_AIRSHIP_FALL1, stopped
   at the water, then DOWN_SEA1). The remake's sounds are keys (port/remake_names.h). */
static const struct {
    const char* room;
    const char* gc;
    const char* remake;
    int repeatFrames;
    int keep;
} kSceneSounds[] = {
    {"tik_12", "SFX_EVT_INCANT_CUBE1", "#hb083ca7ab7794a98", 0},
    {"tik_12", "SFX_EVT_INCANT_CUBE2", "-", 0},
    {"tik_12", "SFX_EVT_INCANT_CUBE3", "-", 0},
    {"tik_12", "SFX_EVT_INCANT_CUBE4", "-", 0},
    {"tik_12", "SFX_EVT_INCANT_CUBE4_2", "-", 0},
    {"tik_12", "SFX_EVT_INCANT_CUBE5", "-", 0},
    {"tik_12", "SFX_EVT_INCANT_CUBE7", "-", 0},
    {"", "SFX_EVT_FLD_INCANT_CUBE1", "#hde85e2abf46696e7", 0},
    {"", "SFX_EVT_FLD_INCANT_CUBE2", "-", 0},
    {"", "SFX_EVT_FLD_INCANT_CUBE3", "-", 0},
    {"", "SFX_EVT_FLD_INCANT_CUBE4", "-", 0},
    {"", "SFX_EVT_FLD_INCANT_CUBE5", "-", 0},
    {"", "SFX_EVT_BTL_INCANT_CUBE1", "#hde85e2abf46696e7", 0},
    {"", "SFX_EVT_BTL_INCANT_CUBE2", "-", 0},
    {"", "SFX_EVT_BTL_INCANT_CUBE3", "-", 0},
    {"", "SFX_EVT_BTL_INCANT_CUBE4", "-", 0},
    {"", "SFX_EVT_BTL_INCANT_CUBE5", "-", 0},
    {"", "SFX_MARIO_SHIP1_1", "#ha2bbeda75c0bf3d6", 30},
    {"hei_07", "SFX_OFF1_PUZZLE1", "#hd5f3f6925d5786ac", 60},
    {"aji_04", "SFX_OFF1_PUZZLE1", "#h89faaa203c9678d6", 60},
    {"hei_07", "SFX_OFF1_PUZZLE_MOVE1", "#had69a2d6242e12f5", 60},
    {"aji_04", "SFX_OFF1_PUZZLE_MOVE1", "#he545ecb8df45d353", 60},
    {"hei_07", "SFX_OFF1_PUZZLE2", "-", 0},
    {"aji_04", "SFX_OFF1_PUZZLE2", "-", 0},
    {"", "SFX_HOUSE_DOWN1", "-", 0},
    {"hei_00", "SFX_OFF1_ROCK_BREAK1", "#h2ef7d39b2163d371", 30},
    {"dou_05", "SFX_SLIDE_DOOR1_UP", "#hca9028df6e1f82ae", 0, 1},
    {"dou_05", "SFX_SLIDE_DOOR1_DOWN", "-", 0},
    {"muj_20", "SFX_KUPPA_AIRSHIP_FALL1", "#h64f58e5e286a0efc", 0, 1},
    {"muj_20", "SFX_KUPPA_AIRSHIP_DOWN_SEA1", "-", 0},
};
#define SCENE_ROWS (sizeof(kSceneSounds) / sizeof(kSceneSounds[0]))
static unsigned sFrameNo;              /* (game frames, for the repeats) */
static unsigned sSceneLast[SCENE_ROWS]; /* (each row's last call, frame + 1; 0 none) */

/* the scene's answer for the game's sound name in this room: NULL none, "-" nothing, else the remake's sound (*keep:
   it plays out when the game stops its part) */
static const char* sceneSound(const char* name, int* keep) {
    const char* room = gp != NULL ? gp->currentMapName : "";
    size_t i;
    *keep = 0;
    for (i = 0; i < SCENE_ROWS; i++) {
        if (strcmp(kSceneSounds[i].gc, name) != 0 ||
            (kSceneSounds[i].room[0] != '\0' && strcmp(kSceneSounds[i].room, room) != 0)) {
            continue;
        }
        if (kSceneSounds[i].repeatFrames > 0) {
            const unsigned last = sSceneLast[i];
            sSceneLast[i] = sFrameNo + 1;
            if (last != 0 && sFrameNo + 1 - last <= (unsigned)kSceneSounds[i].repeatFrames) {
                return "-"; /* (the same scene, a later part) */
            }
        }
        *keep = kSceneSounds[i].keep;
        return strcmp(kSceneSounds[i].remake, "-") == 0 ? "-" : rtNameOf(kSceneSounds[i].remake);
    }
    return NULL;
}

/* a remake sound's name as the log gives it: its key (port/remake_names.h; rows match the keys) */
static const char* logKey(const char* name, char out[20]) {
    return name == NULL || rtNameHasKey(name) ? name : rtNameKey(name, out);
}

static int logAll(void) {
    if (sLogAll < 0) {
        const char* e = getenv("TTYD_REMAKE_SFX_LOG");
        sLogAll = e != NULL && e[0] == '1';
    }
    return sLogAll;
}

static void parityCheck(int slot, int index, float peak);

void portRemakeSfxArm(int slot, unsigned serial, const char* name, int index) {
    Wave* w = NULL;
    char why[160];
    if (slot < 0 || slot >= SLOTS) {
        return;
    }
    if (sSlot[slot].wave != NULL && sSlot[slot].started) {
        parityCheck(slot, sSlot[slot].index, sSlot[slot].peak); /* (the sound it had, cut short) */
    }
    salPcTagPeakTake(slot + 1); /* (the game's sound on it starts its measure afresh) */
    salPcTagRmsTake(slot + 1);
    LOCK();
    sSlot[slot].index = index >= 0 && index < LIST ? index : -1;
    sSlot[slot].peak = 0.f;
    sSlot[slot].energy = 0.0;
    sSlot[slot].heardAt = -1;
    sSlot[slot].match = index >= 0 && index < LIST && sMatch[index] > 0.f ? sMatch[index] : 1.f;
    sSlot[slot].learned = index >= 0 && index < LIST && sMatch[index] > 0.f;
    sSlot[slot].serial = serial;
    sSlot[slot].wave = NULL;
    sSlot[slot].silent = 0;
    sSlot[slot].keep = 0;
    sSlot[slot].started = 0;
    UNLOCK();
    if (name == NULL || name[0] == '\0' || index < 0 || index >= LIST || !portRemakeSfxActive()) {
        return;
    }
    why[0] = '\0';
    if (!sQuietRead) {
        quietRead();
    }
    if (sQuiet[index]) { /* (the remake's came out too quiet: the game's) */
        if (logAll()) {
            printf("[remake sfx] %s: the game's (the remake's was too quiet, slot %d)\n", name, slot);
            fflush(stdout);
        }
        return;
    }
    {
        /* a scene the remake plays as one sound: its start plays that, its later parts nothing */
        int keep;
        const char* scene = sceneSound(name, &keep);
        if (scene != NULL && strcmp(scene, "-") == 0) {
            LOCK();
            if (sSlot[slot].serial == serial) {
                sSlot[slot].silent = 1;
            }
            UNLOCK();
            if (logAll()) {
                printf("[remake sfx] %s -> nothing (a later part of the remake's one scene sound, slot %d)\n", name,
                       slot);
                fflush(stdout);
            }
            return;
        }
        if (scene != NULL) {
            const char* via;
            const int pick = findSound(scene, &via);
            if (pick >= 0 && (w = waveFor(pick, why, sizeof(why))) != NULL) {
                char k1[20], k2[20];
                printf("[remake sfx] %s -> %s%s%s (the scene's one sound%s, slot %d)\n", name, logKey(scene, k1),
                       via != NULL ? " = " : "", via != NULL ? logKey(via, k2) : "", keep ? ", plays out" : "", slot);
                fflush(stdout);
                LOCK();
                if (sSlot[slot].serial == serial) {
                    sSlot[slot].wave = w;
                    sSlot[slot].keep = keep;
                    sSlot[slot].cat = PORT_MIX_SFX;
                }
                UNLOCK();
                return;
            }
        }
    }
    if (sSpeakerBlip[0] != '\0' && strcmp(name, BLIP_NAME) == 0) {
        /* who talks has a blip of their own: that, else the table's */
        if (strcmp(sLastBlip, sSpeakerBlip) != 0) {
            snprintf(sLastBlip, sizeof(sLastBlip), "%s", sSpeakerBlip);
            sLastBlipPick = findSound(sLastBlip, NULL);
        }
        if (sLastBlipPick >= 0 && (w = waveFor(sLastBlipPick, why, sizeof(why))) != NULL) {
            if (logAll()) {
                char k[20];
                printf("[remake sfx] %s -> %s (the speaker's, slot %d)\n", name, logKey(sLastBlip, k), slot);
                fflush(stdout);
            }
            LOCK();
            if (sSlot[slot].serial == serial) {
                sSlot[slot].wave = w;
                sSlot[slot].cat = PORT_MIX_SFX;
            }
            UNLOCK();
            return;
        }
    }
    if (sPick[index] == -2) {
        char buf[96];
        const char* pair = portRemakeSfxPair(name, buf, sizeof(buf));
        const char* via = NULL;
        sPick[index] = pair != NULL ? findSound(pair, &via) : -1;
        if (via != NULL && !sLogged[index]) {
            char k1[20], k2[20];
            sLogged[index] = 1;
            printf("[remake sfx] %s -> %s, the remake's voice for %s\n", name, logKey(via, k1), logKey(pair, k2));
            fflush(stdout);
        }
        sStep[index] = 0;
        if (pair != NULL && pair != buf) { /* (the table's names last; buf is this call's) */
            if (strncmp(pair, "SE_SNK_FS_", 10) == 0) {
                sStep[index] = 1;
            } else if (strncmp(pair, "SE_CMN_Small_FS_", 16) == 0 || strncmp(pair, "SE_CMN_Mid_FS_", 14) == 0) {
                sStep[index] = 2;
            }
            sStepName[index] = pair;
        }
        if (sPick[index] < 0 && !sLogged[index]) {
            sLogged[index] = 1;
            printf("[remake sfx] %s: the game's (no remake counterpart)\n", name);
            fflush(stdout);
        }
    }
    if (sPick[index] >= 0 && sStep[index] == 1) {
        /* Mario's step: its material is the floor (the part of the name between its prefix and its number) */
        const char* mat = sStepName[index] + 10;
        const char* end = strrchr(mat, '_');
        size_t n = end != NULL && end > mat ? (size_t)(end - mat) : strlen(mat);
        snprintf(sFloor, sizeof(sFloor), "%.*s", (int)n, mat);
    }
    if (sPick[index] >= 0 && sStep[index] == 2 && sFloor[0] != '\0') {
        /* a foot on that floor: its name with the floor's material in place of its own, if the remake has it */
        const char* t = sStepName[index];
        const char* mat = strstr(t, "_FS_");
        size_t len = strlen(t);
        if (mat != NULL && len > 0 && t[len - 1] >= '0' && t[len - 1] <= '9') {
            char step[96];
            int pick;
            snprintf(step, sizeof(step), "%.*s%s%c", (int)(mat + 4 - t), t, sFloor, t[len - 1]);
            pick = findSound(step, NULL);
            if (pick >= 0 && (w = waveFor(pick, why, sizeof(why))) != NULL) {
                if (logAll()) {
                    char k[20];
                    printf("[remake sfx] %s -> %s (the floor's, slot %d)\n", name, logKey(step, k), slot);
                    fflush(stdout);
                }
                LOCK();
                if (sSlot[slot].serial == serial) {
                    sSlot[slot].wave = w;
                    sSlot[slot].cat = PORT_MIX_SFX;
                }
                UNLOCK();
                return;
            }
        }
    }
    if (sPick[index] >= 0) {
        w = waveFor(sPick[index], why, sizeof(why));
        if (w == NULL) {
            char k[20];
            printf("[remake sfx] %s: the game's (%s can't be read: %s)\n", name,
                   logKey(portNxSarName(sSar, sPick[index]), k), why);
            fflush(stdout);
            sPick[index] = -1;
            sLogged[index] = 1;
            return;
        }
        if (!sLogged[index] || logAll()) {
            char k[20];
            sLogged[index] = 1;
            printf("[remake sfx] %s -> %s%s (slot %d)\n", name, logKey(portNxSarName(sSar, sPick[index]), k),
                   w->loopEnd != 0 ? ", looping" : "", slot);
            fflush(stdout);
        }
        LOCK();
        if (sSlot[slot].serial == serial) {
            sSlot[slot].wave = w;
            sSlot[slot].cat = PORT_MIX_SFX;
        }
        UNLOCK();
    } else if (logAll()) {
        printf("[remake sfx] %s: the game's (slot %d)\n", name, slot);
        fflush(stdout);
    }
}

/* a slot's remake sound ended (or was cut): its loudest against the game's own on the same slot */
/* the gain that brings remake rms (its own level, peak its loudest) to the game's, within the limits */
static float matchFor(double game, double rms, float peak) {
    float m = rms > 0.5 ? (float)(game / rms) : MATCH_MAX;
    m = m < MATCH_MIN ? MATCH_MIN : m > MATCH_MAX ? MATCH_MAX : m;
    if (m > 1.f && peak * m > MATCH_PEAK) {
        m = peak > 0.f && MATCH_PEAK / peak > 1.f ? MATCH_PEAK / peak : 1.f;
    }
    return m;
}

static void parityCheck(int slot, int index, float peak) {
    const int game = salPcTagRmsTake(slot + 1);
    const double rms = sqrt(sSlot[slot].energy / (PARITY_MS * RATE / 1000.0));
    const char* name = index >= 0 ? portPsndSfxName(index) : NULL;
    float m, gdb, rdb, mdb;
    salPcTagPeakTake(slot + 1);
    if (index < 0 || name == NULL) {
        return;
    }
    gdb = 20.f * log10f((float)(game > 0 ? game : 1) / 32768.f);
    rdb = 20.f * log10f((float)(rms > 1.0 ? rms : 1.0) / 32768.f);
    m = sSlot[slot].learned ? sSlot[slot].match : game >= PARITY_HEARD ? matchFor(game, rms, peak) : 1.f;
    mdb = 20.f * log10f(m);
    if (game >= PARITY_HEARD && rdb + mdb < gdb - PARITY_DB) {
        /* (the remake's silent, or too quiet to bring up: the game's own from now on) */
        printf("[sfx parity] %s: QUIETER, the remake's %.1f dB RMS (%+.1f dB at most) against the game's %.1f dB "
               "(slot %d); the game's plays from now on\n",
               name, rdb, mdb, gdb, slot);
        fflush(stdout);
        sQuiet[index] = 1;
        quietAdd(name);
        return;
    }
    if (!sSlot[slot].learned && game >= PARITY_HEARD && rms > 0.5) {
        sMatch[index] = m;
        levelAdd(name, mdb);
    }
    if (logAll()) {
        printf("[sfx parity] %s: the remake's %.1f dB RMS %+.1f dB, the game's %.1f dB (slot %d)\n", name, rdb, mdb,
               gdb, slot);
        fflush(stdout);
    }
}

int portRemakeSfxCategory(int slot, unsigned serial, int cat) {
    int armed;
    if (slot < 0 || slot >= SLOTS) {
        return cat;
    }
    LOCK();
    armed = sSlot[slot].serial == serial && (sSlot[slot].wave != NULL || sSlot[slot].silent);
    if (armed && cat == PORT_MIX_SILENT) {
        sSlot[slot].wave = NULL; /* (Paper Mario 64's sound took the slot) */
        sSlot[slot].silent = 0;
        armed = 0;
    } else if (armed) {
        sSlot[slot].cat = cat == PORT_MIX_AMBIENCE ? PORT_MIX_AMBIENCE : PORT_MIX_SFX;
    }
    UNLOCK();
    return armed ? PORT_MIX_SILENT : cat;
}

/* a voice for slot's wave (under the lock) */
static void startVoice(int slot) {
    Slot* s = &sSlot[slot];
    int i, pick = -1, same = 0, oldest = -1;
    /* one wave started over and over (a crowd member's sound for each of a hundred members): no more than SAME_WAVE
       of it at once, so a long wave doesn't pile up on itself into a roar */
    for (i = 0; i < VOICES; i++) {
        if (sVoice[i].wave == s->wave && sVoice[i].fade == 0) {
            same++;
            if (oldest < 0 || sVoice[i].born < sVoice[oldest].born) {
                oldest = i;
            }
        }
    }
    if (same >= SAME_WAVE && oldest >= 0) {
        sVoice[oldest].owner = -1;
        sVoice[oldest].fade = FADE_FRAMES;
    }
    for (i = 0; i < VOICES; i++) {
        if (sVoice[i].wave == NULL) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        for (i = 0; i < VOICES; i++) { /* (all busy: the oldest one let finish) */
            if (sVoice[i].owner < 0) {
                sVoice[i].wave->users--;
                pick = i;
                break;
            }
        }
    }
    if (pick < 0) {
        return;
    }
    sVoice[pick].wave = s->wave;
    sVoice[pick].owner = slot;
    sVoice[pick].serial = s->serial;
    sVoice[pick].pos = 0.0;
    sVoice[pick].step = (double)s->wave->rate * s->wave->pitch / RATE;
    sVoice[pick].vol = s->vol;
    sVoice[pick].pan = s->pan;
    sVoice[pick].cat = s->cat;
    sVoice[pick].fade = 0;
    sVoice[pick].born = ++sBorn;
    sVoice[pick].match = s->match;
    s->wave->users++;
}

void portRemakeSfxSlot(int slot, unsigned serial, int volume, int pan) {
    int i;
    if (slot < 0 || slot >= SLOTS) {
        return;
    }
    LOCK();
    if (sSlot[slot].serial == serial && sSlot[slot].wave != NULL) {
        Slot* s = &sSlot[slot];
        s->vol = volume < 0 ? 0 : volume > 127 ? 127 : volume;
        s->pan = pan < 0 ? 0 : pan > 127 ? 127 : pan;
        s->live = 2;
        if (!s->started) {
            s->started = 1;
            startVoice(slot);
        }
        for (i = 0; i < VOICES; i++) {
            if (sVoice[i].wave != NULL && sVoice[i].owner == slot && sVoice[i].serial == serial) {
                sVoice[i].vol = s->vol;
                sVoice[i].pan = s->pan;
                sVoice[i].match = s->match;
            }
        }
    }
    UNLOCK();
}

/* the voices of slot: stopped (a short fade), or let finish (a looping one stopped) */
static void releaseSlot(int slot, int stop) {
    int i;
    for (i = 0; i < VOICES; i++) {
        Voice* v = &sVoice[i];
        if (v->wave == NULL || v->owner != slot || v->serial != sSlot[slot].serial) {
            continue;
        }
        v->owner = -1;
        if (stop || v->wave->loopEnd != 0) {
            v->fade = FADE_FRAMES;
        }
    }
}

void portRemakeSfxOff(int slot) {
    if (slot < 0 || slot >= SLOTS) {
        return;
    }
    if (sSlot[slot].wave != NULL && sSlot[slot].started) {
        parityCheck(slot, sSlot[slot].index, sSlot[slot].peak);
    }
    LOCK();
    releaseSlot(slot, !sSlot[slot].keep); /* (a scene's one sound plays out; a loop still fades) */
    sSlot[slot].wave = NULL;
    sSlot[slot].silent = 0;
    sSlot[slot].keep = 0;
    sSlot[slot].live = 0;
    UNLOCK();
}

/* Tests: $TTYD_REMAKE_SFX_COVERAGE=1 logs once how many of the game's sounds have the remake's ("1+": and names
 * each one that has none);
 * $TTYD_REMAKE_SFX_PLAY="SFX_A,SFX_B" plays each once, 90 frames apart (sounds no scene of a short run reaches);
 * "+N" in the list puts the next one N frames on instead (first in the list: the first one N frames later) */
static void testHooks(void) {
    static int covered, playAt = 120;
    static const char* playNext;
    const char* e;
    if (!covered && (e = getenv("TTYD_REMAKE_SFX_COVERAGE")) != NULL && e[0] == '1' && portRemakeSfxActive()) {
        int i, n = portPsndSfxCount(), all = 0, table = 0, own = 0, voice = 0;
        covered = 1;
        for (i = 0; i < n; i++) {
            const char* gc = portPsndSfxName(i);
            char buf[96];
            const char *pair, *via;
            if (gc == NULL || gc[0] == '\0') {
                continue;
            }
            all++;
            pair = portRemakeSfxPair(gc, buf, sizeof(buf));
            if (pair != NULL && findSound(pair, &via) >= 0) {
                if (via != NULL) {
                    voice++;
                } else if (pair == buf) {
                    own++;
                } else {
                    table++;
                }
            } else if (e[1] == '+') { /* ("1+": each one that has none, named) */
                char k[20];
                printf("[remake sfx] none for %s%s%s\n", gc, pair != NULL ? ": " : "",
                       pair != NULL ? (pair == buf ? "its own name isn't in the archive" : logKey(pair, k)) : "");
            }
        }
        printf("[remake sfx] coverage: %d of %d sounds play the remake's (%d by the table, %d by its own name, %d "
               "through a remake voice name)\n",
               table + own + voice, all, table, own, voice);
        fflush(stdout);
    }
    if (playNext == NULL) {
        playNext = getenv("TTYD_REMAKE_SFX_PLAY");
        if (playNext == NULL) {
            playNext = "";
        }
    }
    if (playNext[0] != '\0' && --playAt <= 0) {
        char one[96];
        size_t n = strcspn(playNext, ",");
        snprintf(one, sizeof(one), "%.*s", (int)(n < sizeof(one) ? n : sizeof(one) - 1), playNext);
        playNext += n + (playNext[n] == ',');
        playAt = 90;
        if (one[0] == '+') { /* (a leading "+N": wait N frames more first, e.g. for the room to load) */
            playAt = atoi(one + 1) > 0 ? atoi(one + 1) : 1;
            return;
        }
        printf("[remake sfx] test plays %s\n", one);
        fflush(stdout);
        psndSFXOn(one);
        if (playNext[0] == '+') { /* ("+N": the next one N frames on, not 90) */
            playAt = atoi(playNext + 1) > 0 ? atoi(playNext + 1) : 1;
            n = strcspn(playNext, ",");
            playNext += n + (playNext[n] == ',');
        }
    }
}

void portRemakeSfxFrame(void) {
    int i, ended[SLOTS], endedIndex[SLOTS], endedCount = 0;
    float endedPeak[SLOTS];
    unsigned duck = 0;
    sFrameNo++;
    testHooks();
    tellFrame();
    LOCK();
    for (i = 0; i < VOICES; i++) { /* (the remake's music ducks under these while they play) */
        if (sVoice[i].wave != NULL && sVoice[i].fade == 0) {
            duck |= sVoice[i].wave->duck;
        }
    }
    for (i = 0; i < SLOTS; i++) {
        Slot* s = &sSlot[i];
        if (s->wave == NULL || !s->started) {
            continue;
        }
        if (s->live > 0) {
            s->live--;
        }
        if (s->live == 0) { /* the game's sound ended: a one-shot plays out, a loop stops */
            ended[endedCount] = i;
            endedIndex[endedCount] = s->index;
            endedPeak[endedCount++] = s->peak;
            releaseSlot(i, 0);
            s->wave = NULL;
        }
    }
    /* a sound not learned yet follows the game's loudness as both play (the first time it's heard) */
    for (i = 0; i < SLOTS; i++) {
        Slot* s = &sSlot[i];
        if (s->wave != NULL && s->started && !s->learned && s->heardAt >= 0) {
            const int game = salPcTagRmsPeek(i + 1);
            const unsigned window = PARITY_MS * RATE / 1000, el = sMixFrame - (unsigned)s->heardAt + 1;
            const double rms = sqrt(s->energy / (double)(el < window ? el : window));
            if (game >= PARITY_HEARD && el >= RATE / 50) { /* (20 ms of both) */
                s->match = matchFor(game, rms, s->peak);
            }
        }
    }
    UNLOCK();
    for (i = 0; i < endedCount; i++) {
        parityCheck(ended[i], endedIndex[i], endedPeak[i]);
    }
    portRemakeMusicDuck(duck);
    /* the room's effect: the field's, or in a fight the remake's battle preset for Mario's rank */
    if (portRemakeSfxActive() && seqGetSeq() == SEQ_BATTLE) {
        portRemakeReverbBattle(pouchGetPtr()->rank);
    } else {
        portRemakeReverbRoom(!portRemakeSfxActive() || gp == NULL ? NULL : gp->currentMapName);
    }
    /* Rogueport's town stems follow the room and its house doors (they only matter while its music plays) */
    if (seqGetSeq() == SEQ_GAME) {
        /* (the curve the camera is on, or blending to). Only on the
         * field with the room's road loaded: the road work keeps its curve pointers past camUnLoadRoad and through a
         * fight, into map data since freed (the chapter 8 rematch: a read of freed memory) */
        const CamRoadWork* road = (camGetPtr(CAMERA_3D)->flags & CAM_FLAG_ROAD_LOADED) ? camRoadGetWorkPtr() : NULL;
        const CamRoadCurve* curve = road == NULL ? NULL : road->next.on ? road->next.cam : road->cur.cam;
        portRemakeMusicTownFrame(gp != NULL ? gp->currentMapName : NULL,
                                 (psndGetFlag() & PSND_FLAG_MUTE_DOOR_SFX) != 0,
                                 swStoryPeek() >= STORY_STG5_58_FAIR_WINDS, curve != NULL ? curve->name : NULL);
    }
}

/* ---- The mix (audio thread) ---- */

/* The remake's aux bus 0: what its voices send to the room's effect (each its wave's send, after its volume), run
   through the effect and mixed back in wet (port/include/port/remake_reverb.h) */
#define AUX_FRAMES 1024
static float sAux[AUX_FRAMES * 2], sAuxB[AUX_FRAMES * 2]; /* (buses A and B) */

static void addAux(short* out, unsigned frames) {
    unsigned n;
    for (n = 0; n < frames * 2; n++) {
        const float y = out[n] + sAux[n];
        out[n] = (short)(y > 32767.0f ? 32767 : y < -32768.0f ? -32768 : (int)y);
    }
}

/* the loudest sample of w the voice is about to play this chunk (a sketch: from its place on, as many frames as
   it steps through) */
static float waveChunkPeak(const Voice* v, const Wave* w, unsigned frames) {
    unsigned p = (unsigned)v->pos, n = (unsigned)(frames * v->step) + 2u, k;
    int m = 0;
    for (k = 0; k < n; k++, p++) {
        if (w->loopEnd != 0 && p >= w->loopEnd) {
            p = w->loopStart;
        }
        if (p >= w->frames) {
            break;
        }
        {
            const int a = w->pcm[p * 2] < 0 ? -w->pcm[p * 2] : w->pcm[p * 2];
            const int b = w->pcm[p * 2 + 1] < 0 ? -w->pcm[p * 2 + 1] : w->pcm[p * 2 + 1];
            m = a > m ? a : m;
            m = b > m ? b : m;
        }
    }
    return (float)m;
}

/* the sum of squares (the louder side) of what the voice plays this chunk, counted from when its slot was first
   heard for PARITY_MS (the game's is measured the same way) */
static double waveChunkEnergy(const Voice* v, const Wave* w, unsigned frames, Slot* o) {
    unsigned p = (unsigned)v->pos, k;
    const unsigned window = PARITY_MS * RATE / 1000;
    double e = 0.0;
    for (k = 0; k < frames; k++, p++) {
        double a, b, m;
        if (w->loopEnd != 0 && p >= w->loopEnd) {
            p = w->loopStart;
        }
        if (p >= w->frames) {
            break;
        }
        a = w->pcm[p * 2];
        b = w->pcm[p * 2 + 1];
        m = a * a > b * b ? a * a : b * b;
        if (o->heardAt < 0 && m >= 4.0 / ((double)LEVEL * LEVEL)) {
            o->heardAt = (int)(sMixFrame + k);
        }
        if (o->heardAt >= 0 && sMixFrame + k - (unsigned)o->heardAt < window) {
            e += m;
        }
    }
    return e;
}

static void mixChunk(short* out, unsigned frames) {
    float gain[3];
    int i, any = 0;
    unsigned n;
    gain[PORT_MIX_MUSIC] = 0.0f;
    gain[PORT_MIX_SFX] = LEVEL * portVolumeGain(*sMute[PORT_MIX_SFX] ? 0 : *sVol[PORT_MIX_SFX]);
    gain[PORT_MIX_AMBIENCE] = LEVEL * portVolumeGain(*sMute[PORT_MIX_AMBIENCE] ? 0 : *sVol[PORT_MIX_AMBIENCE]);
    memset(sAux, 0, sizeof(float) * 2u * frames);
    memset(sAuxB, 0, sizeof(float) * 2u * frames);
    LOCK();
    for (i = 0; i < VOICES; i++) {
        any |= sVoice[i].wave != NULL;
    }
    if (!any) {
        UNLOCK();
        if (portRemakeReverbProcess(sAux, sAuxB, frames, RATE)) {
            addAux(out, frames); /* (the room still ringing) */
        }
        return;
    }
    for (i = 0; i < VOICES; i++) {
        Voice* v = &sVoice[i];
        const Wave* w = v->wave;
        float g, gl, gr;
        if (w == NULL) {
            continue;
        }
        g = gain[v->cat == PORT_MIX_AMBIENCE ? PORT_MIX_AMBIENCE : PORT_MIX_SFX] * w->gain * (float)v->vol / 127.0f *
            v->match;
        {
            /* (its slot's loudest, as the game's is measured: before the sliders, the louder side) */
            const float raw = LEVEL * w->gain * (float)v->vol / 127.0f, pk = waveChunkPeak(v, w, frames);
            if (v->owner >= 0 && sSlot[v->owner].serial == v->serial) {
                Slot* o = &sSlot[v->owner];
                if (raw * pk > o->peak) {
                    o->peak = raw * pk;
                }
                o->energy += raw * raw * waveChunkEnergy(v, w, frames, o);
            }
        }
        /* pan 0..127, 64 centre: the game's own law (full on the near side, the far side falling) */
        gl = g * (v->pan <= 64 ? 1.0f : (float)(127 - v->pan) / 63.0f);
        gr = g * (v->pan >= 64 ? 1.0f : (float)v->pan / 64.0f);
        for (n = 0; n < frames; n++) {
            unsigned p = (unsigned)v->pos;
            const float t = (float)(v->pos - p);
            unsigned q = p + 1;
            float l, r, f = 1.0f;
            if (w->loopEnd != 0 && q >= w->loopEnd) {
                q = w->loopStart;
            }
            if (p >= w->frames) {
                v->wave = NULL;
                break;
            }
            if (q >= w->frames) {
                q = p;
            }
            l = w->pcm[p * 2] + (w->pcm[q * 2] - w->pcm[p * 2]) * t;
            r = w->pcm[p * 2 + 1] + (w->pcm[q * 2 + 1] - w->pcm[p * 2 + 1]) * t;
            if (v->fade > 0) {
                f = (float)v->fade / FADE_FRAMES;
                if (--v->fade == 0) {
                    v->wave = NULL;
                }
            }
            {
                const float yl = out[n * 2] + l * gl * f, yr = out[n * 2 + 1] + r * gr * f;
                out[n * 2] = (short)(yl > 32767.0f ? 32767 : yl < -32768.0f ? -32768 : (int)yl);
                out[n * 2 + 1] = (short)(yr > 32767.0f ? 32767 : yr < -32768.0f ? -32768 : (int)yr);
                sAux[n * 2] += l * gl * f * w->send[0];
                sAux[n * 2 + 1] += r * gr * f * w->send[0];
                sAuxB[n * 2] += l * gl * f * w->send[1];
                sAuxB[n * 2 + 1] += r * gr * f * w->send[1];
            }
            if (v->wave == NULL) {
                break;
            }
            v->pos += v->step;
            if (w->loopEnd != 0 && v->pos >= w->loopEnd) {
                v->pos -= (double)(w->loopEnd - w->loopStart);
            }
        }
        if (v->wave == NULL) {
            ((Wave*)w)->users--;
        }
    }
    UNLOCK();
    if (portRemakeReverbProcess(sAux, sAuxB, frames, RATE)) {
        addAux(out, frames);
    }
}

void portRemakeSfxMix(short* out, unsigned frames) {
    if (sOn == NULL) {
        return; /* (nothing armed before the settings are declared) */
    }
    while (frames > 0) {
        const unsigned n = frames < AUX_FRAMES ? frames : AUX_FRAMES;
        mixChunk(out, n);
        sMixFrame += n;
        out += n * 2;
        frames -= n;
    }
}
