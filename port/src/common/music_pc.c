/* Music shuffle and the player's own music (port/include/port/music.h).
 *
 * What the game plays is never changed: psbgm keeps the track asked for and
 * its stream still runs. The shuffle only swaps the disc stream heard for
 * another of the same kind, and a file from the music folder plays here, on
 * top of the mixer's output, while the stream it stands for is silenced
 * (PORT_MIX_SILENT) and goes on as before: it starts, pauses, fades and ends
 * when the game's would, so nothing the game can see differs. The shuffle's
 * random numbers are its own (never ttyd_rand).
 *
 * Files are read and decoded on the audio thread, a block at a time, and
 * resampled to the mixer's 32 kHz, or, with a 48 kHz output, a file above
 * 32 kHz (the remake's soundtrack) mixed at 48 kHz straight into the
 * device's frames past the mixer (hw_pc.c salPcMix48Hook, mixFiles below):
 * nothing above 16 kHz is lost. WAV is read here; OGG Vorbis, MP3 and
 * FLAC need stb_vorbis.c, dr_mp3.h and dr_flac.h in libs/audio_decoders
 * (public domain / MIT-0; each is used when it is there). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "driver/npcdrv.h"
#include "driver/swdrv.h"
#include "evt/evt_story.h"
#include "mario/mariost.h"
#include "pmario_sound.h"
#include "port/audio_mix.h"
#include "port/gameplus.h"
#include "port/music.h"
#include "port/nx_opus.h"
#include "port/pm64_music.h"
#include "port/postgame_extra.h"
#include "port/platform.h"
#include "port/practice.h"
#include "port/labs.h"
#include "port/pm64.h"
#include "port/remake_toggle.h"
#include "driver/seqdrv.h"
#include "port/remake_music.h"
#include "port/spm.h"
#include "port/brstm.h"
#include "port/file_pc.h"
#include "port/remake_tracks.h"
#include "port/settings.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <wchar.h>
#endif
#ifdef _WIN32
static SRWLOCK sLock = SRWLOCK_INIT;
#define LOCK() AcquireSRWLockExclusive(&sLock)
#define UNLOCK() ReleaseSRWLockExclusive(&sLock)
#else
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&sLock)
#define UNLOCK() pthread_mutex_unlock(&sLock)
#endif

#if defined(__has_include)
#if __has_include("../../../libs/audio_decoders/stb_vorbis.c")
#define MUSIC_OGG 1
#endif
#if __has_include("../../../libs/audio_decoders/dr_mp3.h")
#define MUSIC_MP3 1
#endif
#if __has_include("../../../libs/audio_decoders/dr_flac.h")
#define MUSIC_FLAC 1
#endif
#endif

#ifdef MUSIC_OGG
#include "../../../libs/audio_decoders/stb_vorbis.c"
#endif
#ifdef MUSIC_MP3
#define DR_MP3_IMPLEMENTATION
#include "../../../libs/audio_decoders/dr_mp3.h"
#endif
#ifdef MUSIC_FLAC
#define DR_FLAC_IMPLEMENTATION
#include "../../../libs/audio_decoders/dr_flac.h"
#endif

#define OUT_RATE 32000
#define CHANNELS 3     /* the game's stream channels (sound.c) */
#define BLOCK 1024     /* frames decoded at a time */
#define MAX_FILES 512

/* ---- Settings ---- */

static int* sShuffle;
static int* sCustom;
static int* sShuffleCustom;
/* the mixer's (audio thread): declared here, on the game thread, before anything is bound */
static int* volatile sMusicVolume;
static int* volatile sMusicMute;

static void declare(void) {
    if (sShuffle == NULL) {
        sShuffle = portSettingsDeclare("music_shuffle", 0, 0, 1);
        sCustom = portSettingsDeclare("custom_music", 1, 0, 1);
        sShuffleCustom = portSettingsDeclare("music_shuffle_custom", 0, 0, 1);
        sMusicMute = portSettingsDeclare("music_mute", 0, 0, 1);
        sMusicVolume = portSettingsDeclare("music_volume", 100, 0, 100);
    }
}

static void mix48(short* out, unsigned frames, int channels);

/* ---- Files ---- */

static FILE* openFile(const char* path) {
#ifdef _WIN32
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) <= 0) {
        return NULL;
    }
    return _wfopen(w, L"rb");
#else
    return fopen(path, "rb");
#endif
}

static int extOf(const char* name) {
    static const char* const kExt[] = {".wav", ".ogg", ".mp3", ".flac"};
    const char* dot = strrchr(name, '.');
    int i;
    if (dot == NULL) {
        return -1;
    }
    for (i = 0; i < 4; i++) {
#ifdef _WIN32
        if (_stricmp(dot, kExt[i]) == 0) {
#else
        if (strcasecmp(dot, kExt[i]) == 0) {
#endif
            return i;
        }
    }
    return -1;
}

/* ---- Decoders: interleaved stereo s16 out, mono doubled, past two channels dropped ---- */

typedef struct Decoder {
    void* d;
    int (*read)(void* d, short* out, int frames); /* frames read, 0 at the end */
    int (*seek)(void* d, unsigned frame);
    void (*close)(void* d);
    int rate;
    unsigned length;    /* frames, 0 unknown */
    unsigned loopStart; /* frames */
    unsigned loopEnd;   /* frames, 0: the end */
    unsigned loopLength; /* a LOOPLENGTH tag's, made an end by loopDone */
    int once;            /* the file's own word that it plays once (the remake's sound archive: a jingle, an intro) */
} Decoder;

/* LOOPSTART=n, LOOPLENGTH=n or LOOPEND=n (in frames), as RPG Maker's and
 * many game rips' Vorbis comments have them */
static void loopTag(Decoder* dec, const char* tag, int len) {
    char key[16], val[24];
    int i, eq = -1;
    unsigned v;
    for (i = 0; i < len; i++) {
        if (tag[i] == '=') {
            eq = i;
            break;
        }
    }
    if (eq <= 0 || eq >= (int)sizeof(key) || len - eq - 1 >= (int)sizeof(val)) {
        return;
    }
    for (i = 0; i < eq; i++) {
        key[i] = (char)(tag[i] >= 'a' && tag[i] <= 'z' ? tag[i] - 32 : tag[i]);
    }
    key[eq] = '\0';
    memcpy(val, tag + eq + 1, (size_t)(len - eq - 1));
    val[len - eq - 1] = '\0';
    v = (unsigned)strtoul(val, NULL, 10);
    if (strcmp(key, "LOOPSTART") == 0) {
        dec->loopStart = v;
    } else if (strcmp(key, "LOOPLENGTH") == 0) {
        dec->loopLength = v;
    } else if (strcmp(key, "LOOPEND") == 0) {
        dec->loopEnd = v;
    }
}

static void loopDone(Decoder* dec) {
    if (dec->loopLength != 0) {
        dec->loopEnd = dec->loopStart + dec->loopLength;
    }
    if (dec->length != 0 && (dec->loopEnd > dec->length || dec->loopStart >= dec->length)) {
        dec->loopStart = 0;
        dec->loopEnd = 0;
    }
    if (dec->loopEnd != 0 && dec->loopEnd <= dec->loopStart) {
        dec->loopStart = 0;
        dec->loopEnd = 0;
    }
}

/* WAV: PCM 8/16/24/32-bit or 32-bit float, its sampler chunk's first loop */
typedef struct Wav {
    FILE* f;
    long data;      /* offset of the samples */
    unsigned bytes; /* their size */
    int channels, bits, isFloat, frameBytes;
    unsigned pos;
    unsigned char buf[BLOCK * 32];
} Wav;

static unsigned le32(const unsigned char* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
}

static int wavRead(void* d, short* out, int frames) {
    Wav* w = d;
    unsigned left = w->bytes / w->frameBytes - w->pos;
    int n, i, c;
    if ((unsigned)frames > left) {
        frames = (int)left;
    }
    if (frames > (int)(sizeof(w->buf) / w->frameBytes)) {
        frames = (int)(sizeof(w->buf) / w->frameBytes);
    }
    n = (int)fread(w->buf, (size_t)w->frameBytes, (size_t)frames, w->f);
    for (i = 0; i < n; i++) {
        const unsigned char* p = w->buf + i * w->frameBytes;
        int s[2];
        for (c = 0; c < 2; c++) {
            const unsigned char* q = p + (c < w->channels ? c : 0) * (w->bits / 8);
            if (w->isFloat) {
                union {
                    unsigned u;
                    float f;
                } u;
                float v;
                u.u = le32(q);
                v = u.f * 32767.f;
                s[c] = v > 32767.f ? 32767 : v < -32768.f ? -32768 : (int)v;
            } else if (w->bits == 8) {
                s[c] = (q[0] - 128) << 8;
            } else if (w->bits == 16) {
                s[c] = (short)(q[0] | (q[1] << 8));
            } else if (w->bits == 24) {
                s[c] = (short)(q[1] | (q[2] << 8));
            } else {
                s[c] = (short)(q[2] | (q[3] << 8));
            }
        }
        out[i * 2] = (short)s[0];
        out[i * 2 + 1] = (short)s[1];
    }
    w->pos += (unsigned)n;
    return n;
}

static int wavSeek(void* d, unsigned frame) {
    Wav* w = d;
    if (frame > w->bytes / w->frameBytes) {
        frame = w->bytes / w->frameBytes;
    }
    w->pos = frame;
    return fseek(w->f, w->data + (long)frame * w->frameBytes, SEEK_SET) == 0;
}

static void wavClose(void* d) {
    fclose(((Wav*)d)->f);
    free(d);
}

static int wavOpen(const char* path, Decoder* dec) {
    unsigned char h[12], ch[8], fmt[40], smpl[60];
    Wav* w;
    FILE* f = openFile(path);
    int haveFmt = 0, format = 0;
    if (f == NULL) {
        return 0;
    }
    w = calloc(1, sizeof(Wav));
    if (w == NULL || fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
        free(w);
        fclose(f);
        return 0;
    }
    w->f = f;
    while (fread(ch, 1, 8, f) == 8) {
        const unsigned size = le32(ch + 4);
        const long next = ftell(f) + (long)size + (size & 1);
        if (memcmp(ch, "fmt ", 4) == 0 && size >= 16) {
            memset(fmt, 0, sizeof(fmt));
            if (fread(fmt, 1, size < sizeof(fmt) ? size : sizeof(fmt), f) < 16) {
                break;
            }
            format = fmt[0] | (fmt[1] << 8);
            if (format == 0xFFFE && size >= 40) {
                format = fmt[24] | (fmt[25] << 8); /* WAVE_FORMAT_EXTENSIBLE: its sub-format */
            }
            w->channels = fmt[2] | (fmt[3] << 8);
            dec->rate = (int)le32(fmt + 4);
            w->bits = fmt[14] | (fmt[15] << 8);
            haveFmt = 1;
        } else if (memcmp(ch, "smpl", 4) == 0 && size >= 60) {
            if (fread(smpl, 1, 60, f) == 60 && le32(smpl + 28) > 0) {
                dec->loopStart = le32(smpl + 44);
                dec->loopEnd = le32(smpl + 48) + 1; /* its last frame is in the loop */
            }
        } else if (memcmp(ch, "data", 4) == 0) {
            w->data = ftell(f);
            w->bytes = size;
        }
        if (fseek(f, next, SEEK_SET) != 0) {
            break;
        }
    }
    w->isFloat = format == 3;
    if (!haveFmt || w->data == 0 || w->channels < 1 || dec->rate < 4000 || dec->rate > 192000 ||
        !(format == 1 || (format == 3 && w->bits == 32)) ||
        !(w->bits == 8 || w->bits == 16 || w->bits == 24 || w->bits == 32)) {
        wavClose(w);
        return 0;
    }
    w->frameBytes = w->channels * w->bits / 8;
    dec->length = w->bytes / w->frameBytes;
    dec->d = w;
    dec->read = wavRead;
    dec->seek = wavSeek;
    dec->close = wavClose;
    wavSeek(w, 0);
    return 1;
}

#ifdef MUSIC_OGG
typedef struct Ogg {
    stb_vorbis* v;
    int channels;
    short buf[BLOCK * 8];
} Ogg;

static int oggRead(void* d, short* out, int frames) {
    Ogg* o = d;
    int n, i;
    if (o->channels <= 2) {
        n = stb_vorbis_get_samples_short_interleaved(o->v, 2, out, frames * 2);
        return n;
    }
    /* stb_vorbis allows up to 16 channels; buf holds BLOCK * 8 shorts, so a 9-16 channel file
       decodes fewer frames per call instead of writing past it. */
    if (frames > BLOCK * 8 / o->channels) {
        frames = BLOCK * 8 / o->channels;
    }
    n = stb_vorbis_get_samples_short_interleaved(o->v, o->channels, o->buf, frames * o->channels);
    for (i = 0; i < n; i++) {
        out[i * 2] = o->buf[i * o->channels];
        out[i * 2 + 1] = o->buf[i * o->channels + 1];
    }
    return n;
}

static int oggSeek(void* d, unsigned frame) {
    return stb_vorbis_seek(((Ogg*)d)->v, frame);
}

static void oggClose(void* d) {
    stb_vorbis_close(((Ogg*)d)->v);
    free(d);
}

static int oggOpen(const char* path, Decoder* dec) {
    FILE* f = openFile(path);
    int err = 0, i;
    stb_vorbis_info info;
    stb_vorbis_comment com;
    Ogg* o;
    if (f == NULL) {
        return 0;
    }
    o = calloc(1, sizeof(Ogg));
    if (o == NULL || (o->v = stb_vorbis_open_file(f, 1, &err, NULL)) == NULL) {
        if (o == NULL) {
            fclose(f);
        }
        free(o);
        return 0;
    }
    info = stb_vorbis_get_info(o->v);
    o->channels = info.channels;
    dec->rate = (int)info.sample_rate;
    dec->length = stb_vorbis_stream_length_in_samples(o->v);
    com = stb_vorbis_get_comment(o->v);
    for (i = 0; i < com.comment_list_length; i++) {
        loopTag(dec, com.comment_list[i], (int)strlen(com.comment_list[i]));
    }
    dec->d = o;
    dec->read = oggRead;
    dec->seek = oggSeek;
    dec->close = oggClose;
    return 1;
}
#endif

#ifdef MUSIC_MP3
static int mp3Read(void* d, short* out, int frames) {
    drmp3* m = d;
    if (m->channels == 1) {
        int n = (int)drmp3_read_pcm_frames_s16(m, (drmp3_uint64)frames, out), i;
        for (i = n - 1; i >= 0; i--) {
            out[i * 2 + 1] = out[i * 2] = out[i];
        }
        return n;
    }
    return (int)drmp3_read_pcm_frames_s16(m, (drmp3_uint64)frames, out); /* MP3 has at most two */
}

static int mp3Seek(void* d, unsigned frame) {
    return drmp3_seek_to_pcm_frame((drmp3*)d, frame);
}

static void mp3Close(void* d) {
    drmp3_uninit((drmp3*)d);
    free(d);
}

static int mp3Open(const char* path, Decoder* dec) {
    drmp3* m = calloc(1, sizeof(drmp3));
    int ok;
#ifdef _WIN32
    wchar_t w[1024];
    ok = m != NULL && MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) > 0 && drmp3_init_file_w(m, w, NULL);
#else
    ok = m != NULL && drmp3_init_file(m, path, NULL);
#endif
    if (!ok) {
        free(m);
        return 0;
    }
    dec->rate = (int)m->sampleRate;
    dec->length = 0;
    dec->d = m;
    dec->read = mp3Read;
    dec->seek = mp3Seek;
    dec->close = mp3Close;
    return 1;
}
#endif

#ifdef MUSIC_FLAC
typedef struct Flac {
    drflac* f;
    short buf[BLOCK * 8];
} Flac;

static void flacMeta(void* user, drflac_metadata* meta) {
    if (meta->type == DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT) {
        drflac_vorbis_comment_iterator it;
        drflac_uint32 len;
        const char* c;
        drflac_init_vorbis_comment_iterator(&it, meta->data.vorbis_comment.commentCount,
                                            meta->data.vorbis_comment.pComments);
        while ((c = drflac_next_vorbis_comment(&it, &len)) != NULL) {
            loopTag((Decoder*)user, c, (int)len);
        }
    }
}

static int flacRead(void* d, short* out, int frames) {
    Flac* fl = d;
    const int ch = fl->f->channels;
    int n, i;
    if (ch == 2) {
        return (int)drflac_read_pcm_frames_s16(fl->f, (drflac_uint64)frames, out);
    }
    if (frames > BLOCK) {
        frames = BLOCK;
    }
    n = (int)drflac_read_pcm_frames_s16(fl->f, (drflac_uint64)frames, fl->buf);
    for (i = 0; i < n; i++) {
        out[i * 2] = fl->buf[i * ch];
        out[i * 2 + 1] = fl->buf[i * ch + (ch > 1 ? 1 : 0)];
    }
    return n;
}

static int flacSeek(void* d, unsigned frame) {
    return drflac_seek_to_pcm_frame(((Flac*)d)->f, frame);
}

static void flacClose(void* d) {
    drflac_close(((Flac*)d)->f);
    free(d);
}

static int flacOpen(const char* path, Decoder* dec) {
    Flac* fl = calloc(1, sizeof(Flac));
    if (fl == NULL) {
        return 0;
    }
#ifdef _WIN32
    {
        wchar_t w[1024];
        if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) > 0) {
            fl->f = drflac_open_file_with_metadata_w(w, flacMeta, dec, NULL);
        }
    }
#else
    fl->f = drflac_open_file_with_metadata(path, flacMeta, dec, NULL);
#endif
    if (fl->f == NULL) {
        free(fl);
        return 0;
    }
    dec->rate = (int)fl->f->sampleRate;
    dec->length = (unsigned)fl->f->totalPCMFrameCount;
    dec->d = fl;
    dec->read = flacRead;
    dec->seek = flacSeek;
    dec->close = flacClose;
    return 1;
}
#endif

/* The Switch remake's music (port/include/port/remake_music.h): Switch Opus, BFSTM, BWAV or a BARS sound; its own
 * loop, else remake_tracks.txt's or a .txtp's */
static int nxOpen(const char* path, Decoder* dec) {
    PortRemakeStreamInfo info;
    char why[96];
    void* s = portRemakeMusicStreamOpen(path, &info, why, sizeof(why));
    if (s == NULL) {
        printf("[remake] %s can't be played: %s\n", path, why);
        fflush(stdout);
        return 0;
    }
    dec->rate = info.rate;
    dec->length = info.length;
    if (info.loopEnd > info.loopStart) {
        dec->loopStart = info.loopStart;
        dec->loopEnd = info.loopEnd;
    }
    dec->once = info.once;
    dec->d = s;
    dec->read = portRemakeMusicStreamRead;
    dec->seek = portRemakeMusicStreamSeek;
    dec->close = portRemakeMusicStreamClose;
    return 1;
}

/* Super Paper Mario's music (port/include/port/spm.h): a BRSTM stream of the player's linked disc, read where it
   is (port/include/port/brstm.h), at its own loop */
static size_t spmReadAt(void* user, uint64_t off, void* buf, size_t n) {
    return portSpmReadAt((const char*)user, (unsigned long long)off, buf, n);
}

typedef struct SpmStream {
    Brstm* b;
    char path[260];
} SpmStream;

static int spmRead(void* d, short* out, int frames) {
    return brstmRead(((SpmStream*)d)->b, out, frames);
}

static int spmSeek(void* d, unsigned frame) {
    return brstmSeek(((SpmStream*)d)->b, frame);
}

static void spmClose(void* d) {
    brstmClose(((SpmStream*)d)->b);
    free(d);
}

static int spmOpen(const char* path, Decoder* dec) {
    BrstmInfo info;
    char why[96];
    SpmStream* s = calloc(1, sizeof(SpmStream));
    if (s == NULL) {
        return 0;
    }
    snprintf(s->path, sizeof(s->path), "%s", path);
    s->b = brstmOpen(spmReadAt, s->path, &info, why, sizeof(why));
    if (s->b == NULL) {
        printf("[spm] %s can't be played: %s\n", path, why);
        fflush(stdout);
        free(s);
        return 0;
    }
    /* Super Paper Mario's streams marked 44100 Hz hold their music at twice its speed: its BGM player
       (spsndBGMMain) sets such a stream's pitch to 0.5 as it starts, so they play at 22050 Hz (its other rates
       play as marked). At the header's rate they ran twice as fast and an octave high. */
    dec->rate = info.rate == 44100 ? 22050 : info.rate;
    dec->length = info.length;
    if (info.loops) {
        dec->loopStart = info.loopStart;
        dec->loopEnd = info.length;
    }
    dec->d = s;
    dec->read = spmRead;
    dec->seek = spmSeek;
    dec->close = spmClose;
    return 1;
}

int portMusicFormats(void) {
    int f = 0;
#ifdef MUSIC_OGG
    f |= 1;
#endif
#ifdef MUSIC_MP3
    f |= 2;
#endif
#ifdef MUSIC_FLAC
    f |= 4;
#endif
    return f;
}

static int decoderOpen(const char* path, Decoder* dec) {
    int ok = 0;
    memset(dec, 0, sizeof(*dec));
    switch (portSpmIsMusicPath(path) ? 5 : portRemakeMusicIsFile(path) ? 4 : extOf(path)) {
    case 5:
        ok = spmOpen(path, dec);
        break;
    case 4:
        ok = nxOpen(path, dec);
        break;
    case 0:
        ok = wavOpen(path, dec);
        break;
#ifdef MUSIC_OGG
    case 1:
        ok = oggOpen(path, dec);
        break;
#endif
#ifdef MUSIC_MP3
    case 2:
        ok = mp3Open(path, dec);
        break;
#endif
#ifdef MUSIC_FLAC
    case 3:
        ok = flacOpen(path, dec);
        break;
#endif
    default:
        break;
    }
    if (ok && (dec->rate < 4000 || dec->rate > 192000)) {
        dec->close(dec->d);
        ok = 0;
    }
    if (ok) {
        loopDone(dec);
    }
    return ok;
}

/* ---- A file playing: decoded a block at a time, looped, resampled to 32 kHz ---- */

typedef struct Source {
    Decoder dec;
    /* the Switch remake's battle music in parts (remake_music.h): its intro plays first (dec), then its music
       (after); and its Think layer (alt), the same music arranged for picking a move, swapped in at the same
       place across a block while a battle menu is up */
    Decoder after;
    Decoder alt;
    int hasAfter, hasAlt;
    int altOn;         /* dec is the Think layer now */
    int wantAlt;       /* the game thread's (portMusicSync), under the lock */
    unsigned fadeLeft; /* frames of the crossfade from alt (the layer just left) to dec still to come */
    unsigned fadeLen;  /* the crossfade's frames */
    short fadeBuf[BLOCK * 2];
    int loop;          /* 0: plays once (a jingle's file) */
    int kindLoop;      /* the game's track kind loops (not a jingle) */
    int fileOnce;      /* the file says it plays once (the remake's sound archive) */
    int ended;
    unsigned pos;      /* the decoder's frame */
    short buf[BLOCK * 2];
    int have, at;      /* frames in buf, the next one */
    short cur[2], next[2];
    double frac, step; /* between cur and next; input frames per output frame */
    PortResampler rs;  /* the file's frames to the mixer's rate (port/audio_mix.h), "next" pushed into it */
    int outRate;       /* the rate it is mixed at: the mixer's 32 kHz, or 48 kHz past it (portMusicMix48) */
    unsigned long long played; /* the file's frames taken so far, loops and all (the drift log) */
    char name[64];
    /* tests ($TTYD_MUSIC_LOG, $TTYD_REMAKE_MUSIC_DUMP: port/music.h): the loop seams so far, and for a dump the last
       2 s before the seam (a ring) and the 2 s after it */
    int seams;
    short* ring;
    unsigned ringSize, ringAt, ringHave;
    short* post;
    unsigned postHave;
    unsigned seamFrom, seamTo;
} Source;

/* the Think layer's timing (portMusicBattleMenuUp): the game thread sets them, the audio thread's swap reads the fade */
static float sThinkDelayMs[2] = {2000.f, 2000.f}; /* (Mario's menu, the partner's; plainly chosen until read) */
static volatile float sThinkFadeMs = 1000.f;

/* ---- Tests: the log and the seam dump ($TTYD_MUSIC_LOG, $TTYD_REMAKE_MUSIC_DUMP: port/music.h) ---- */

#define SEAM_DUMPS 2 /* seams written per file */

static int sLogOn = -1;
static unsigned sLogFrame; /* game frames (portMusicSync) */
static const char* sLogWho;

int portMusicLogOn(void) {
    if (sLogOn < 0) {
        const char* e = getenv("TTYD_MUSIC_LOG");
        const char* d = getenv("TTYD_REMAKE_MUSIC_DUMP");
        sLogOn = (e != NULL && e[0] == '1') || (d != NULL && d[0] != '\0');
    }
    return sLogOn;
}

void portMusicLogWho(const char* who) {
    sLogWho = who;
}

void portMusicLogVol(int chan, int from, int to) {
    printf("[music log] frame %u: stream %d volume %d -> %d by %s\n", sLogFrame, chan, from, to,
           sLogWho != NULL ? sLogWho : "the game (a start, a fade's end)");
    fflush(stdout);
    sLogWho = NULL;
}

static const char* dumpFolder(void) {
    const char* d = getenv("TTYD_REMAKE_MUSIC_DUMP");
    return d != NULL && d[0] != '\0' ? d : NULL;
}

static void put16(FILE* f, unsigned v) {
    fputc((int)(v & 0xFF), f);
    fputc((int)((v >> 8) & 0xFF), f);
}

static void put32(FILE* f, unsigned v) {
    put16(f, v & 0xFFFF);
    put16(f, v >> 16);
}

/* the seam's 2 s before and after, as a WAV at the file's own rate */
static void seamWrite(Source* s) {
    char path[700], name[64];
    const unsigned before = s->ringHave, frames = before + s->postHave;
    unsigned i;
    FILE* f;
    for (i = 0; s->name[i] != '\0' && i + 1 < sizeof(name); i++) {
        const char c = s->name[i];
        name[i] = (char)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ? c : '_');
    }
    name[i] = '\0';
    snprintf(path, sizeof(path), "%s/%s_seam%d_%u_%u.wav", dumpFolder(), name, s->seams, s->seamFrom, s->seamTo);
    portMkdir(dumpFolder()); /* (a test's {out}/music_dump isn't there before: r72_rmusic55b wrote nothing) */
    f = fopen(path, "wb");
    if (f == NULL) {
        printf("[music log] seam %d of %s: can't write %s\n", s->seams, s->name, path);
        fflush(stdout);
        return;
    }
    fwrite("RIFF", 1, 4, f);
    put32(f, 36 + frames * 4);
    fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16);
    put16(f, 1);
    put16(f, 2);
    put32(f, (unsigned)s->dec.rate);
    put32(f, (unsigned)s->dec.rate * 4);
    put16(f, 4);
    put16(f, 16);
    fwrite("data", 1, 4, f);
    put32(f, frames * 4);
    for (i = 0; i < before; i++) { /* (the ring from its oldest frame) */
        const unsigned k = (s->ringAt + s->ringSize - before + i) % s->ringSize;
        fwrite(s->ring + k * 2, sizeof(short), 2, f);
    }
    fwrite(s->post, sizeof(short), (size_t)s->postHave * 2, f);
    fclose(f);
    printf("[music log] seam %d of %s written: %s (%u frames before, %u after)\n", s->seams, s->name, path, before,
           s->postHave);
    fflush(stdout);
}

/* (audio thread) the block just decoded: kept for a dump */
static void seamKeep(Source* s, const short* pcm, int n) {
    int i;
    if (s->ring == NULL) {
        return;
    }
    for (i = 0; i < n; i++) {
        if (s->postHave < s->ringSize && s->seamTo != 0xFFFFFFFFu) {
            s->post[s->postHave * 2] = pcm[i * 2];
            s->post[s->postHave * 2 + 1] = pcm[i * 2 + 1];
            if (++s->postHave == s->ringSize) {
                seamWrite(s);
                s->seamTo = 0xFFFFFFFFu; /* (written: the ring fills again for the next) */
                s->postHave = 0;
                s->ringHave = 0;
            }
            continue;
        }
        s->ring[s->ringAt * 2] = pcm[i * 2];
        s->ring[s->ringAt * 2 + 1] = pcm[i * 2 + 1];
        s->ringAt = (s->ringAt + 1) % s->ringSize;
        if (s->ringHave < s->ringSize) {
            s->ringHave++;
        }
    }
}

/* (audio thread) a loop seam: from the frame the file stopped at to the one it goes on from */
static void seamAt(Source* s, unsigned from, unsigned to) {
    s->seams++;
    if (portMusicLogOn()) {
        printf("[music log] loop %d of %s: frame %u (its loop end %u, its length %u) back to %u\n", s->seams, s->name,
               from, s->dec.loopEnd, s->dec.length, to);
        fflush(stdout);
    }
    if (s->ring != NULL && s->seams <= SEAM_DUMPS && s->seamTo == 0xFFFFFFFFu) {
        s->seamFrom = from;
        s->seamTo = to;
        s->postHave = 0;
    }
}

static void seamOpen(Source* s) {
    if (dumpFolder() == NULL || s->dec.rate <= 0) {
        return;
    }
    s->ringSize = (unsigned)s->dec.rate * 2u;
    s->ring = malloc(sizeof(short) * 2u * s->ringSize);
    s->post = malloc(sizeof(short) * 2u * s->ringSize);
    if (s->ring == NULL || s->post == NULL) {
        free(s->ring);
        free(s->post);
        s->ring = s->post = NULL;
    }
    s->seamTo = 0xFFFFFFFFu;
}

/* the other layer (Think or the music), from the frame this one is at: the next block fades across */
static void sourceSwap(Source* s) {
    Decoder d;
    if (!s->alt.seek(s->alt.d, s->pos)) {
        return; /* (tried again at the next block) */
    }
    d = s->dec;
    s->dec = s->alt;
    s->alt = d;
    s->altOn = !s->altOn;
    /* the crossfade (portMusicBattleMenuUp): the layer left fades out as the new one fades in; turned back while
       one runs, it goes back from where the mix is */
    s->fadeLen = (unsigned)((double)sThinkFadeMs * (double)s->dec.rate / 1000.0);
    if (s->fadeLen < BLOCK) {
        s->fadeLen = BLOCK;
    }
    s->fadeLeft = s->fadeLeft > 0 && s->fadeLeft < s->fadeLen ? s->fadeLen - s->fadeLeft : s->fadeLen;
    if (portMusicLogOn()) {
        printf("[music log] %s: %s at its frame %u, a crossfade of %u frames\n", s->name,
               s->altOn ? "its Think layer comes in" : "back from its Think layer", s->pos, s->fadeLen);
        fflush(stdout);
    }
}

static int sourceFrameRaw(Source* s, short* out);

/* the next frame, into the rate conversion too */
static int sourceFrame(Source* s, short* out) {
    const int r = sourceFrameRaw(s, out);
    portResamplerPush(&s->rs, out);
    s->played++;
    return r;
}

/* The file's rate past the mixer (hw_pc.c, Output rate 48 kHz): a file above the mixer's 32 kHz is mixed straight
   into the 48 kHz frames when the quantum takes it (salPcAt48), so nothing above 16 kHz is lost; a 32 kHz one (Paper
   Mario 64's songs, the disc's) gains nothing there and stays in the mix */
static int sourceRateFor(const Source* s, int at48) {
    return at48 && (s->hasAfter ? s->after.rate : s->dec.rate) > OUT_RATE ? 48000 : OUT_RATE;
}

/* its rate conversion for rate (the output switched between 32 and 48 kHz: the Output rate setting, headphones, a
   video export), from where it is */
static void sourceRate(Source* s, int rate) {
    if (s->outRate != rate) {
        s->outRate = rate;
        s->step = (double)s->dec.rate / rate;
        portResamplerInit(&s->rs, s->step);
        portResamplerPush(&s->rs, s->cur);
        portResamplerPush(&s->rs, s->next);
    }
}

static int sourceFrameRaw(Source* s, short* out) {
    if (s->at >= s->have) {
        int want = BLOCK, n, tries;
        s->at = s->have = 0;
        if (s->hasAlt && !s->hasAfter && !s->ended && s->wantAlt != s->altOn) {
            sourceSwap(s);
        }
        for (tries = 0; tries < 2 && !s->ended; tries++) {
            want = BLOCK;
            if (s->loop && !s->hasAfter && s->dec.loopEnd != 0) {
                want = s->dec.loopEnd > s->pos ? (int)(s->dec.loopEnd - s->pos < BLOCK ? s->dec.loopEnd - s->pos : BLOCK)
                                               : 0;
            }
            n = want > 0 ? s->dec.read(s->dec.d, s->buf, want) : 0;
            if (n > 0) {
                if (s->fadeLeft > 0) {
                    /* the crossfade: the layer left (alt, in step with dec) out, the new one in */
                    const int m = s->alt.read(s->alt.d, s->fadeBuf, n);
                    const unsigned done = s->fadeLen - s->fadeLeft;
                    int i;
                    for (i = 0; i < n * 2; i++) {
                        const float t = (float)(done + (unsigned)(i / 2) + 1) / (float)s->fadeLen;
                        const float old = i < m * 2 ? (float)s->fadeBuf[i] : 0.f;
                        const float k = t < 1.f ? t : 1.f;
                        s->buf[i] = (short)(old * (1.f - k) + (float)s->buf[i] * k);
                    }
                    s->fadeLeft = (unsigned)n < s->fadeLeft ? s->fadeLeft - (unsigned)n : 0;
                }
                s->pos += (unsigned)n;
                s->have = n;
                seamKeep(s, s->buf, n);
                break;
            }
            if (s->hasAfter) {
                /* the intro's end: its music from the start */
                if (portMusicLogOn()) {
                    printf("[music log] %s: its intro ended at frame %u, its music from 0\n", s->name, s->pos);
                    fflush(stdout);
                }
                seamAt(s, s->pos, 0);
                s->dec.close(s->dec.d);
                s->dec = s->after;
                s->hasAfter = 0;
                s->pos = 0;
                tries = -1;
                continue;
            }
            if (s->fadeLeft > 0 && (!s->loop || !s->alt.seek(s->alt.d, s->dec.loopStart))) {
                s->fadeLeft = 0; /* (the layer left follows the loop back, or the crossfade ends here) */
            }
            if (!s->loop || !s->dec.seek(s->dec.d, s->dec.loopStart)) {
                if (portMusicLogOn()) {
                    printf("[music log] %s: ended at frame %u (%s)\n", s->name, s->pos,
                           s->loop ? "its seek failed" : "it plays once");
                    fflush(stdout);
                }
                s->ended = 1;
                break;
            }
            seamAt(s, s->pos, s->dec.loopStart);
            s->pos = s->dec.loopStart;
        }
        if (s->have == 0) {
            s->ended = 1;
            out[0] = out[1] = 0;
            return 0;
        }
    }
    out[0] = s->buf[s->at * 2];
    out[1] = s->buf[s->at * 2 + 1];
    s->at++;
    return 1;
}

/* path's file, its intro first when intro names one, its Think layer think when it names one (NULL: none; a part
   at another rate than the file's is left out). before: the intro plays whole and the music follows it (the title's);
   else the remake's intro is laid over the music's start (a fight's) */
static Source* sourceOpenParts(const char* path, const char* name, int loop, const char* intro, const char* think,
                               int before) {
    Source* s = calloc(1, sizeof(Source));
    Decoder part;
    if (s == NULL) {
        return NULL;
    }
    if (!decoderOpen(path, &s->dec)) {
        free(s);
        return NULL;
    }
    if (think != NULL && think[0] != '\0' && decoderOpen(think, &part)) {
        if (part.rate == s->dec.rate) {
            s->alt = part;
            s->hasAlt = 1;
        } else {
            part.close(part.d);
        }
    }
    if (intro != NULL && intro[0] != '\0' && !before && s->dec.read == portRemakeMusicStreamRead &&
        portRemakeMusicStreamOverlay(s->dec.d, intro)) {
        /* the remake's: its intro and its music start together (data_sound_BGM's SG_BGM_BTL_Normal_S1 groups
           both), the music's first 1.7 s silent under the intro's last notes; its Think layer too, for a menu
           up before the intro ends */
        if (s->hasAlt && s->alt.read == portRemakeMusicStreamRead) {
            portRemakeMusicStreamOverlay(s->alt.d, intro);
        }
        if (portMusicLogOn()) {
            printf("[music log] %s: its intro %s laid over its start\n", name, intro);
            fflush(stdout);
        }
    } else if (intro != NULL && intro[0] != '\0' && decoderOpen(intro, &part)) {
        if (part.rate == s->dec.rate) {
            s->after = s->dec;
            s->dec = part;
            s->hasAfter = 1;
        } else {
            part.close(part.d);
        }
    }
    /* a file that says it plays once (the remake's jingles and fanfares) ends, whatever kind the game's track is;
       unless the game's own stream loops (portMusicStreamGameLoops): then its scene goes on, and the whole file
       loops rather than leave a silence the game never had */
    s->kindLoop = loop;
    s->fileOnce = s->hasAfter ? s->after.once : s->dec.once;
    s->loop = loop && !s->fileOnce;
    loop = s->loop;
    s->outRate = sourceRateFor(s, salPcAt48()); /* (the output as it is now: switched later only if it changes) */
    s->step = (double)s->dec.rate / s->outRate;
    portResamplerInit(&s->rs, s->step);
    snprintf(s->name, sizeof(s->name), "%s", name);
    seamOpen(s);
    if (portMusicLogOn()) {
        const Decoder* m = s->hasAfter ? &s->after : &s->dec;
        printf("[music log] frame %u: open %s: %d Hz, %u frames, %s%s\n", sLogFrame, s->name, m->rate, m->length,
               !loop ? "plays once"
               : m->loopEnd != 0 ? "loops"
                                 : "loops whole",
               s->hasAfter ? ", after its intro" : "");
        if (loop && m->loopEnd != 0) {
            printf("[music log]   its loop: %u to %u\n", m->loopStart, m->loopEnd);
        }
        fflush(stdout);
    }
    sourceFrame(s, s->cur);
    sourceFrame(s, s->next);
    return s;
}

static Source* sourceOpen(const char* path, const char* name, int loop) {
    return sourceOpenParts(path, name, loop, NULL, NULL, 0);
}

/* The Paper Mario 64 soundtrack (port/include/port/pm64_music.h): its
 * sequence player as a decoder that never seeks (a song loops by itself;
 * a jingle's ends) */
static int pm64Read(void* d, short* out, int frames) {
    return portPm64SongRender((Pm64Song*)d, out, frames);
}

static int pm64Seek(void* d, unsigned frame) {
    (void)d;
    (void)frame;
    return 0;
}

static void pm64Close(void* d) {
    portPm64SongClose((Pm64Song*)d);
}

static Source* pm64SourceOpen(int song) {
    Source* s;
    Pm64Song* p = portPm64SongOpen(song);
    if (p == NULL || (s = calloc(1, sizeof(Source))) == NULL) {
        portPm64SongClose(p);
        return NULL;
    }
    s->dec.d = p;
    s->dec.read = pm64Read;
    s->dec.seek = pm64Seek;
    s->dec.close = pm64Close;
    s->dec.rate = OUT_RATE;
    s->loop = 1;
    s->step = 1.0;
    s->outRate = OUT_RATE;
    snprintf(s->name, sizeof(s->name), "Paper Mario 64: %s", portPm64SongName(song));
    {
        const char* log = getenv("TTYD_PM64_LOG"); /* (tests) */
        if (log != NULL && log[0] != '\0' && log[0] != '0') {
            printf("[pm64] music: %s\n", s->name);
            fflush(stdout);
        }
    }
    sourceFrame(s, s->cur);
    sourceFrame(s, s->next);
    return s;
}

static void sourceClose(Source* s) {
    if (s != NULL) {
        if (s->hasAfter) {
            s->after.close(s->after.d);
        }
        if (s->hasAlt) {
            s->alt.close(s->alt.d);
        }
        s->dec.close(s->dec.d);
        free(s->ring);
        free(s->post);
        free(s);
    }
}

/* ---- The stream channels' files (the game thread binds, the audio thread plays) ---- */

static struct {
    Source* src;
    float volume;  /* the stream's, 0-1; < 0 paused */
    float heard;   /* the volume last mixed (ramped to volume across a block) */
    int started;   /* the stream has said its volume since it started */
    int serial;    /* the binding's (gPortMusicBinding), 0 none: gPortMusicBound[chan] while they agree */
    unsigned playing; /* game frames it has played (not paused) since it was bound: the drift log's clock */
    Source* tail;     /* the file before, stopped while heard: faded out over the next block (mixFiles) */
    float tailGain;   /* its gain then; 0 once faded: the game thread closes it (portMusicSync) */
} sChan[CHANNELS];

static int sNext = -1;       /* portMusicNext's track */
static unsigned sChanSig[CHANNELS]; /* the soundtrack settings each stream started under (settingsSig) */
static unsigned settingsSig(void);
static char sNextFile[512];  /* or the shuffle's file for it */
static char sFolder[512];

/* Each binding's serial (never reused): gPortMusicBound[chan] says which one a channel has, and
   gPortMusicBinding[chan] (sound.c, in the state with it) what it is, to open again after a load */
static int sSerial;

/* The files into frames frames of out (ch channels a frame, the front pair first) at rate: at 48000 only those that
   take the 48 kHz path (sourceRateFor), at the mixer's 32 kHz the others. Each block ramps from the gain last heard
   to the stream's volume times the music volume, as the game's own stream voice does, so a fade, a duck or a pause is
   heard the same either way; a pause, or a stop while still heard, goes down to nothing over one block (5 ms) rather
   than cut (a click), and a resume comes up from nothing. Mono (the game's Sound option): both sides the middle. 5.1
   and 7.1: the low end into the LFE too, as hw_pc.c makes it of the front pair. */
static float sLfe48[CHANNELS];
static int sMix48Told;

/* one block of s into out, its gain ramped from to to (lfe: its LFE low pass, used when ch > 2) */
static void mixBlock(Source* s, short* out, unsigned frames, int ch, float from, float to, int mono, float* lfe) {
    const float step = (to - from) / (float)frames;
    unsigned i;
    for (i = 0; i < frames; i++) {
        const float g = from + step * (float)i;
        short f[2];
        float v[2];
        int k;
        portResamplerOut(&s->rs, s->frac, f); /* (between cur and next) */
        v[0] = (float)f[0] * g;
        v[1] = (float)f[1] * g;
        if (mono) {
            v[0] = v[1] = (v[0] + v[1]) * 0.5f;
        }
        for (k = 0; k < 2; k++) {
            int m = out[i * ch + k] + (int)v[k];
            out[i * ch + k] = (short)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
        }
        if (ch > 2) {
            /* (one-pole low pass at 120 Hz, as hw_pc.c's buildMulti: 1 - exp(-2 pi 120 / 48000)) */
            int m;
            *lfe += 0.0156f * ((v[0] + v[1]) * 0.5f - *lfe);
            m = out[i * ch + 3] + (int)*lfe;
            out[i * ch + 3] = (short)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
        }
        s->frac += s->step;
        while (s->frac >= 1.0) {
            s->frac -= 1.0;
            s->cur[0] = s->next[0];
            s->cur[1] = s->next[1];
            sourceFrame(s, s->next);
        }
    }
}

static void mixFiles(short* out, unsigned frames, int ch, int rate) {
    int* const volume = sMusicVolume;
    int* const mute = sMusicMute;
    const int at48 = rate != OUT_RATE;
    const int mono = salPcMono();
    float music;
    int c;
    if (volume == NULL || mute == NULL) {
        return; /* nothing bound yet (declare runs first) */
    }
    music = *mute ? 0.f : portVolumeGain(*volume);
    LOCK();
    for (c = 0; c < CHANNELS; c++) {
        Source* s = sChan[c].src;
        Source* t = sChan[c].tail;
        float to;
        if (t != NULL && sChan[c].tailGain > 0.f && sourceRateFor(t, salPcAt48()) == rate) {
            /* a file stopped while heard: out over one block (5 ms), not cut (the DSP's depop does as much for the
               game's own stream voice); closed by the game thread (portMusicSync) */
            sourceRate(t, rate);
            mixBlock(t, out, frames, ch, sChan[c].tailGain, 0.f, mono, &sLfe48[c]);
            sChan[c].tailGain = 0.f;
        }
        if (s == NULL || s->ended || !sChan[c].started) {
            continue; /* not begun: the file waits */
        }
        if (sourceRateFor(s, salPcAt48()) != rate) {
            continue; /* (the other path's) */
        }
        if (at48 && !sMix48Told) {
            sMix48Told = 1;
            printf("[audio] music at 48000 Hz past the 32 kHz mixer: %s (%d Hz)\n", s->name, s->dec.rate);
            fflush(stdout);
        }
        if (sChan[c].volume < 0.f) {
            /* paused: if still heard, one more block down to nothing first (a click otherwise), then the file
               waits; it comes back up from nothing over a block too */
            if (sChan[c].heard > 0.f) {
                sourceRate(s, rate);
                mixBlock(s, out, frames, ch, sChan[c].heard, 0.f, mono, &sLfe48[c]);
                sChan[c].heard = 0.f;
            }
            continue;
        }
        sourceRate(s, rate);
        to = sChan[c].volume * music;
        mixBlock(s, out, frames, ch, sChan[c].heard, to, mono, &sLfe48[c]);
        sChan[c].heard = to;
    }
    UNLOCK();
}

void portMusicMix(short* out, unsigned frames) {
    if (salPcMix48Hook == NULL) {
        salPcMix48Hook = mix48; /* (the audio thread, its first quantum: before any file is bound) */
    }
    mixFiles(out, frames, 2, OUT_RATE);
}

/* hw_pc.c's 48 kHz path (salPcMix48Hook): the files that take it, into the device's frames */
static void mix48(short* out, unsigned frames, int channels) {
    mixFiles(out, frames, channels, 48000);
}

static void bindAs(int chan, Source* s, int serial) {
    Source* old;
    Source* gone = NULL;
    float cut = 0.f;
    LOCK();
    old = sChan[chan].src;
    if (old != NULL && !old->ended && sChan[chan].started && sChan[chan].volume >= 0.f) {
        cut = sChan[chan].heard;
    }
    if (cut > 0.f) {
        /* stopped while heard (the game stops a jingle mid-fade): faded out over the next block, not cut */
        gone = sChan[chan].tail;
        sChan[chan].tail = old;
        sChan[chan].tailGain = cut;
    }
    sChan[chan].src = s;
    sChan[chan].volume = -1.f;
    sChan[chan].heard = 0.f;
    sChan[chan].started = 0;
    sChan[chan].playing = 0;
    sChan[chan].serial = s != NULL ? serial : 0;
    UNLOCK();
    gPortMusicBound[chan] = sChan[chan].serial;
    if (portMusicLogOn() && (old != NULL || s != NULL)) {
        printf("[music log] frame %u: stream %d %s%s%s%s\n", sLogFrame, chan, s != NULL ? "plays " : "stopped",
               s != NULL ? s->name : "", old != NULL ? (s != NULL ? " in place of " : ": ") : "",
               old != NULL ? old->name : "");
        if (cut > 0.f) {
            printf("[music log] stream %d (%s) stopped while heard, at gain %.2f: out over one block\n", chan,
                   old->name, (double)cut);
        }
        fflush(stdout);
    }
    sourceClose(gone);
    if (cut <= 0.f) {
        sourceClose(old);
    }
}

/* binds s (opened from path, or Paper Mario 64 song when song >= 0), remembered for a restore */
static void bind(int chan, Source* s, const char* path, int song, int loop) {
    int serial = 0;
    if (s != NULL) {
        PortMusicBinding* b = &gPortMusicBinding[chan];
        if (++sSerial <= 0) {
            sSerial = 1;
        }
        serial = sSerial;
        b->song = song;
        b->loop = loop;
        snprintf(b->path, sizeof(b->path), "%s", path != NULL ? path : "");
        snprintf(b->name, sizeof(b->name), "%s", s->name);
    }
    bindAs(chan, s, serial);
}

static unsigned sMenuAt; /* sLogFrame a battle menu was last up at (portMusicBattleMenuUp), 0 never */
static int sMenuPartner;

void portMusicBattleMenuUp(int partner) {
    sMenuAt = sLogFrame != 0 ? sLogFrame : 1;
    sMenuPartner = partner != 0;
}

void portMusicSync(void) {
    int c;
    sLogFrame++;
    for (c = 0; c < CHANNELS; c++) {
        /* a stopped file's fade-out done (mixFiles): closed here, off the audio thread */
        Source* t = NULL;
        if (sChan[c].tail != NULL) {
            LOCK();
            if (sChan[c].tailGain <= 0.f) {
                t = sChan[c].tail;
                sChan[c].tail = NULL;
            }
            UNLOCK();
            sourceClose(t);
        }
    }
    /* the drift log ($TTYD_MUSIC_LOG): each file's place against the game's frames it has played for, every 10 s of
       them; the music is made per 5 ms of the game's sound, so the two never part (a pause stops both) */
    for (c = 0; c < CHANNELS; c++) {
        Source* s = sChan[c].src;
        if (s == NULL || s->ended || !sChan[c].started || sChan[c].volume < 0.f) {
            continue;
        }
        sChan[c].playing++;
        if (sChan[c].playing % 600 == 0 && portMusicLogOn()) {
            unsigned long long played;
            int rate;
            double ms;
            LOCK();
            played = s->played;
            rate = s->dec.rate;
            UNLOCK();
            ms = (double)played * 1000.0 / rate - (double)sChan[c].playing * 1000.0 / portFieldRate();
            printf("[music log] frame %u: stream %d (%s) clock: %llu of its frames at %d Hz in %u game frames, "
                   "%+.1f ms against the game (%s)\n",
                   sLogFrame, c, s->name, played, rate, sChan[c].playing, ms,
                   s->outRate != OUT_RATE ? "48 kHz past the mixer" : "the 32 kHz mixer");
            fflush(stdout);
        }
    }
    {
        /* the remake's Think layers: once a battle menu (Mario's or the partner's ring, a list of it) has been up
           for the remake's while (portMusicBattleMenuUp); a menu gone for 20 frames is gone (not a ring's steps
           between lists) */
        static unsigned sMenuFrames;
        int menu = 0, alt = 0;
        const int up = sMenuAt != 0 && sLogFrame - sMenuAt <= 20;
        for (c = 0; c < CHANNELS; c++) {
            alt |= sChan[c].src != NULL && sChan[c].src->hasAlt;
        }
        sMenuFrames = up ? sMenuFrames + 1 : 0;
        if (alt && sMenuFrames == 1) {
            float d = sThinkDelayMs[sMenuPartner], f = sThinkFadeMs;
            const char* e = getenv("TTYD_MUSIC_THINK_MS");
            if (e != NULL && sscanf(e, "%f,%f", &d, &f) == 2) {
                sThinkDelayMs[0] = sThinkDelayMs[1] = d;
            } else if (portRemakeMusicThinkTimes(sMenuPartner, &d, &f)) {
                sThinkDelayMs[sMenuPartner] = d;
            }
            sThinkFadeMs = f;
            if (portMusicLogOn()) {
                printf("[music log] frame %u: a battle menu is up (%s): the Think layer after %.0f ms, a crossfade of "
                       "%.0f ms\n", sLogFrame, sMenuPartner ? "the partner's" : "Mario's", sThinkDelayMs[sMenuPartner],
                       (double)sThinkFadeMs);
                fflush(stdout);
            }
        }
        menu = up && (float)sMenuFrames * (1000.f / 60.f) >= sThinkDelayMs[sMenuPartner];
        LOCK();
        for (c = 0; c < CHANNELS; c++) {
            if (sChan[c].src != NULL && sChan[c].src->hasAlt) {
                sChan[c].src->wantAlt = menu;
            }
        }
        UNLOCK();
    }
    for (c = 0; c < CHANNELS; c++) {
        const int want = gPortMusicBound[c];
        Source* s = NULL;
        if (want == sChan[c].serial) {
            continue;
        }
        if (want > 0) {
            /* (the state's own binding, however old: restored with gPortMusicBound) */
            PortMusicBinding* b = &gPortMusicBinding[c];
            b->path[sizeof(b->path) - 1] = '\0';
            b->name[sizeof(b->name) - 1] = '\0';
            s = b->song >= 0 ? pm64SourceOpen(b->song)
                : b->path[0] != '\0' ? sourceOpen(b->path, b->name, b->loop) : NULL;
        }
        sChanSig[c] = settingsSig(); /* (a state's own music: kept as it was, not played again) */
        printf("[music] channel %d restored: %s\n", c, s != NULL ? s->name : "the game's stream");
        fflush(stdout);
        /* (a file no longer there: the channel stays quiet rather than playing what the state didn't have) */
        bindAs(c, s, want);
    }
}

void portMusicStreamStop(int chan) {
    if (chan >= 0 && chan < CHANNELS && (sChan[chan].src != NULL || gPortMusicBound[chan] != 0)) {
        bindAs(chan, NULL, 0);
    }
}

void portMusicStreamVolume(int chan, float volume) {
    if (chan >= 0 && chan < CHANNELS && sChan[chan].src != NULL) {
        static float sLogged[CHANNELS];
        const float was = sLogged[chan];
        if (portMusicLogOn() && ((volume < 0.f) != (was < 0.f) || volume - was > 0.04f || was - volume > 0.04f ||
                                 (volume == 0.f) != (was == 0.f))) {
            printf("[music log] frame %u: stream %d (%s) %s %.2f, at its frame %u\n", sLogFrame, chan,
                   sChan[chan].src->name, volume < 0.f ? "paused" : "volume", volume < 0.f ? was : volume,
                   sChan[chan].src->pos);
            fflush(stdout);
            sLogged[chan] = volume;
        }
        LOCK();
        if (!sChan[chan].started && volume >= 0.f) {
            sChan[chan].started = 1;
            sChan[chan].heard = volume; /* the stream's own fade-in is in volume */
        }
        sChan[chan].volume = volume;
        UNLOCK();
    }
}

void portMusicStreamGameLoops(int chan, int loops) {
    if (chan >= 0 && chan < CHANNELS && sChan[chan].src != NULL) {
        Source* s;
        int was;
        LOCK();
        s = sChan[chan].src;
        was = s->loop;
        if (s != NULL && s->fileOnce && s->kindLoop && !s->ended) {
            s->loop = loops != 0; /* (whole: a file that plays once has no loop of its own) */
        } else if (s != NULL && !s->fileOnce && !s->kindLoop && !s->ended && loops) {
            /* a track of a jingle's kind whose stream loops (the level-up's, BGM_BATTLE_WIN3: it waits for the
               pick) and a file with a loop of its own (the remake's level-up track): it loops there as the game's
               and the remake's do, rather than run off its end into silence (a playtest report: "the level up music
               from the remake stops abruptly") */
            s->loop = 1;
        }
        UNLOCK();
        if (portMusicLogOn() && s != NULL && s->loop != was) {
            printf("[music log] frame %u: stream %d (%s) %s: the game's stream %s\n", sLogFrame, chan, s->name,
                   !s->loop ? "plays once" : s->fileOnce ? "loops whole" : "loops at its own loop",
                   loops ? "loops" : "plays once");
            fflush(stdout);
        }
    }
}

int portMusicPlaceMs(const char* named, float* ms, int* intro) {
    int c, found = 0;
    if (named == NULL) {
        return 0;
    }
    LOCK();
    for (c = 0; c < CHANNELS && !found; c++) {
        const Source* s = sChan[c].src;
        if (s != NULL && !s->ended && sChan[c].started && strstr(s->name, named) != NULL && s->dec.rate > 0) {
            if (ms != NULL) {
                *ms = (float)((double)s->pos * 1000.0 / (double)s->dec.rate);
            }
            if (intro != NULL) {
                *intro = s->hasAfter;
            }
            found = 1;
        }
    }
    UNLOCK();
    return found;
}

const char* portMusicPlaying(void) {
    int c;
    for (c = 0; c < CHANNELS; c++) {
        if (sChan[c].src != NULL && !sChan[c].src->ended && sChan[c].started) {
            return sChan[c].src->name;
        }
    }
    return NULL;
}

/* ---- The tracks, by kind ---- */

enum { KIND_NONE, KIND_FIELD, KIND_BATTLE, KIND_JINGLE };

static int prefix(const char* s, const char* p) {
    return strncmp(s, p, strlen(p)) == 0;
}

static int kindOf(const char* name) {
    if (prefix(name, "BGM_STG") || prefix(name, "BGM_M_STG")) {
        return KIND_FIELD;
    }
    if (prefix(name, "BGM_ZAKO_BATTLE") || prefix(name, "BGM_KOBOSS_BATTLE") || prefix(name, "BGM_CHUBOSS_BATTLE") ||
        prefix(name, "BGM_BOSS_")) {
        return KIND_BATTLE;
    }
    if (prefix(name, "BGM_FF_") || prefix(name, "BGM_BATTLE_")) {
        return KIND_JINGLE;
    }
    return KIND_NONE;
}

/* ---- The music folder ---- */

typedef struct File {
    char path[512];
    char name[64]; /* without its extension */
    int track;     /* the track it is named after, or -1 */
    int kind;      /* KIND_FIELD or KIND_BATTLE for the shuffle, else KIND_NONE */
} File;

static File* sFiles;
static int sFileCount;
static int sRoomCount; /* (the shuffle's, below: its choices index sFiles) */
static int sScanned;

static int trackNamed(const char* name) {
    int i;
    for (i = 1; i < portBgmCount(); i++) {
        const char* n = portBgmName(i);
#ifdef _WIN32
        if (n[0] != '\0' && _stricmp(n, name) == 0) {
#else
        if (n[0] != '\0' && strcasecmp(n, name) == 0) {
#endif
            return i;
        }
    }
    return -1;
}

static void addFile(const char* dir, const char* file, int battleDir) {
    File* f;
    const char* dot = strrchr(file, '.');
    size_t len = dot != NULL ? (size_t)(dot - file) : strlen(file);
    if (extOf(file) < 0 || sFileCount >= MAX_FILES || len == 0 || len >= sizeof(f->name)) {
        return;
    }
    if (extOf(file) > 0 && !(portMusicFormats() & (1 << (extOf(file) - 1)))) {
        return; /* no decoder for it in this build */
    }
    f = &sFiles[sFileCount];
    snprintf(f->path, sizeof(f->path), "%s/%s", dir, file);
    memcpy(f->name, file, len);
    f->name[len] = '\0';
    f->track = battleDir ? -1 : trackNamed(f->name);
    if (f->track > 0) {
        const int k = kindOf(portBgmName(f->track));
        f->kind = k == KIND_FIELD || k == KIND_BATTLE ? k : KIND_NONE;
    } else if (!battleDir && portRemakeTrackTitled(f->name) != NULL) {
        /* named after one of the Switch remake's titles (remake_tracks.h): its track's kind, or none (the remake's
           own: kept out of the shuffle) */
        const PortRemakeTrack* r = portRemakeTrackTitled(f->name);
        const int k = r->bgm != NULL ? kindOf(r->bgm) : KIND_NONE;
        f->kind = k == KIND_FIELD || k == KIND_BATTLE ? k : KIND_NONE;
    } else {
        f->kind = battleDir ? KIND_BATTLE : KIND_FIELD;
    }
    sFileCount++;
}

static void scanDir(const char* dir, int battleDir) {
#ifdef _WIN32
    wchar_t w[600];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    char pattern[600];
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    if (MultiByteToWideChar(CP_UTF8, 0, pattern, -1, w, 600) <= 0) {
        return;
    }
    h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        char name[260];
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof(name), NULL, NULL) > 0) {
            addFile(dir, name, battleDir);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d == NULL) {
        return;
    }
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] != '.') {
            addFile(dir, e->d_name, battleDir);
        }
    }
    closedir(d);
#endif
}

static void makeDir(const char* path) {
#ifdef _WIN32
    wchar_t w[600];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 600) > 0) {
        CreateDirectoryW(w, NULL);
    }
#else
    mkdir(path, 0755);
#endif
}

/* music/tracks.txt: the names a file can take, by kind */
static void writeTrackList(void) {
    static const char* const kHeads[] = {"Other music (events and scenes)", "Field music (rooms and areas)",
                                         "Battle music", "Jingles and fanfares (play once)"};
    char path[600];
    FILE* f;
    int k, i;
    snprintf(path, sizeof(path), "%s/tracks.txt", sFolder);
    f = openFile(path);
    if (f != NULL) {
        fclose(f);
        return;
    }
#ifdef _WIN32
    {
        wchar_t w[600];
        f = MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 600) > 0 ? _wfopen(w, L"w") : NULL;
    }
#else
    f = fopen(path, "w");
#endif
    if (f == NULL) {
        return;
    }
    fprintf(f, "Paper Cut: your music in place of the game's (Settings > Audio > Soundtrack: Your music).\n"
               "Name a file after the track it replaces, as below: BGM_STG1_NOK1.ogg plays in Petalburg.\n"
               "WAV always; OGG, MP3 and FLAC where this build has their decoders.\n"
               "A file loops at its LOOPSTART and LOOPLENGTH (or LOOPEND) tags, in samples,\n"
               "or a WAV's sampler loop; otherwise the whole file loops. Jingles play once.\n"
               "Soundtrack \"Yours and the game's, shuffled\" also picks files with other names\n"
               "(as field music; in a folder named battle, as battle music).\n"
               "Names starting BGM_M_ are a place's music as heard walking between its rooms.\n");
    for (k = 1; k <= 4; k++) {
        const int kind = k % 4;
        fprintf(f, "\n%s:\n", kHeads[kind]);
        for (i = 1; i < portBgmCount(); i++) {
            const char* n = portBgmName(i);
            if (n[0] != '\0' && kindOf(n) == kind) {
                fprintf(f, "%s\n", n);
            }
        }
    }
    fclose(f);
}

int portMusicRescan(void) {
    char battle[600];
    if (sFolder[0] == '\0') {
        snprintf(sFolder, sizeof(sFolder), "%s/music", portPracticeUserDir());
    }
    if (sFiles == NULL) {
        sFiles = calloc(MAX_FILES, sizeof(File));
        if (sFiles == NULL) {
            return 0;
        }
    }
    sFileCount = 0;
    sRoomCount = 0; /* the room's shuffle choices index sFiles: picked again from the new list */
    makeDir(sFolder);
    writeTrackList();
    scanDir(sFolder, 0);
    snprintf(battle, sizeof(battle), "%s/battle", sFolder);
    scanDir(battle, 1);
    sScanned = 1;
    return sFileCount;
}

const char* portMusicFolder(void) {
    if (!sScanned) {
        portMusicRescan();
    }
    return sFolder;
}

static const File* fileFor(int track) {
    int i;
    for (i = 0; i < sFileCount; i++) {
        if (sFiles[i].track == track) {
            return &sFiles[i];
        }
    }
    return NULL;
}

/* a file named as the Switch remake names map entry e's track, or after its title (remake_tracks.h), or NULL */
static const File* fileForEntry(const PortRemakeTrack* e) {
    int i;
    if (e == NULL) {
        return NULL;
    }
    for (i = 0; i < sFileCount; i++) {
        if (portRemakeNameIs(e, sFiles[i].name)) {
            return &sFiles[i];
        }
    }
    return NULL;
}

/* the file for track in room map: one named after the remake's title for that area (its chapter's battle theme),
   else one named after the track, else after its remake title anywhere */
static const File* fileForIn(int track, const char* map) {
    const File* f = fileForEntry(portRemakeEntryFor(portBgmName(track), map, 1));
    if (f == NULL) {
        f = fileFor(track);
    }
    if (f == NULL) {
        f = fileForEntry(portRemakeEntryFor(portBgmName(track), map, 0));
    }
    return f;
}

/* ---- The shuffle ---- */

static unsigned long long sRand;

/* its own numbers (xorshift64*), never the game's */
static unsigned randBelow(unsigned n) {
    if (sRand == 0) {
        sRand = (unsigned long long)time(NULL) * 0x9E3779B97F4A7C15ull ^ (unsigned long long)clock() ^
                (unsigned long long)(size_t)&sRand;
        if (sRand == 0) {
            sRand = 1;
        }
    }
    sRand ^= sRand >> 12;
    sRand ^= sRand << 25;
    sRand ^= sRand >> 27;
    return (unsigned)(((sRand * 0x2545F4914F6CDD1Dull) >> 32) % n);
}

/* the disc's own tracks of a kind, without the BGM_M_ ones (the same songs) */
static int discPick(int kind, int notThis, int* count) {
    int i, n = 0, pick, at = 0;
    for (i = 1; i < portBgmCount(); i++) {
        const char* name = portBgmName(i);
        n += !prefix(name, "BGM_M_") && kindOf(name) == kind && i != notThis;
    }
    *count = n;
    if (n == 0) {
        return -1;
    }
    pick = (int)randBelow((unsigned)n);
    for (i = 1; i < portBgmCount(); i++) {
        const char* name = portBgmName(i);
        if (!prefix(name, "BGM_M_") && kindOf(name) == kind && i != notThis && at++ == pick) {
            return i;
        }
    }
    return -1;
}

/* The room's choices: what each of its tracks became (the disc's track, or a file). */
static struct {
    int asked;
    int disc;
    int file; /* index in sFiles, -1 none */
} sRoom[16];
static char sRoomMap[16];

int portMusicPick(int id, int ch) {
    const char* name;
    int kind, i, discCount = 0, fileCount = 0, disc, r;
    declare();
    sNext = -1;
    sNextFile[0] = '\0';
    if (!sScanned) {
        portMusicRescan();
    }
    if (strncmp(sRoomMap, gp->currentMapName, sizeof(sRoomMap)) != 0) {
        memcpy(sRoomMap, gp->currentMapName, sizeof(sRoomMap));
        sRoomMap[sizeof(sRoomMap) - 1] = '\0';
        sRoomCount = 0;
        if (*sCustom) {
            portMusicRescan(); /* files added while playing are found at the next room */
        }
    }
    if (!portJukeboxCalling() && id > 0) {
        /* the battle theme picked for this area (postgame_extra.h): before the shuffle, which leaves it be */
        int pinned = 0;
        const int themed = portPgBattleThemePinned(id, &pinned);
        if (pinned) {
            return themed;
        }
    }
    if (!*sShuffle || portJukeboxCalling() || id <= 0 || id >= portBgmCount()) {
        return id;
    }
    name = portBgmName(id);
    kind = kindOf(name);
    if (kind != KIND_FIELD && kind != KIND_BATTLE) {
        return id; /* events, scenes, jingles and fanfares are left alone */
    }
    for (i = 0; i < sRoomCount; i++) {
        if (sRoom[i].asked == id) {
            if (sRoom[i].file >= 0) {
                snprintf(sNextFile, sizeof(sNextFile), "%s", sFiles[sRoom[i].file].path);
            }
            return sRoom[i].disc;
        }
    }
    disc = discPick(kind, id, &discCount);
    if (*sShuffleCustom && *sCustom) {
        for (i = 0; i < sFileCount; i++) {
            fileCount += sFiles[i].kind == kind;
        }
    }
    r = discCount + fileCount > 0 ? (int)randBelow((unsigned)(discCount + fileCount)) : 0;
    if (sRoomCount == (int)(sizeof(sRoom) / sizeof(sRoom[0]))) {
        sRoomCount = 0;
    }
    sRoom[sRoomCount].asked = id;
    sRoom[sRoomCount].disc = disc > 0 ? disc : id;
    sRoom[sRoomCount].file = -1;
    if (r >= discCount && fileCount > 0) {
        int at = r - discCount;
        for (i = 0; i < sFileCount; i++) {
            if (sFiles[i].kind == kind && at-- == 0) {
                sRoom[sRoomCount].disc = id; /* the game's own stream runs under the file */
                sRoom[sRoomCount].file = i;
                snprintf(sNextFile, sizeof(sNextFile), "%s", sFiles[i].path);
                break;
            }
        }
    }
    printf("[music] shuffle: %s on channel %d in %s plays as %s\n", name, ch, sRoomMap,
           sRoom[sRoomCount].file >= 0 ? sFiles[sRoom[sRoomCount].file].name : portBgmName(sRoom[sRoomCount].disc));
    fflush(stdout);
    return sRoom[sRoomCount++].disc;
}

/* a BGM channel that plays: a track on it, not fading out or held silent (psndBGMOff's PSND_FADE_OUT, _HOLD) */
static int bgmAudible(int ch) {
    const PaperSoundBGM* b = &psbgm[ch];
    return b->listId != 0xFFFFFFFFu && b->fade.state != 2 && b->fade.state != 4;
}

/* a fight's own music (BGM_ZAKO_BATTLE1, a boss's): the remake's battle music has parts */
static int isFightMusic(const char* n) {
    return strncmp(n, "BGM_ZAKO_BATTLE", 15) == 0 || strncmp(n, "BGM_BOSS_", 9) == 0 ||
           strncmp(n, "BGM_CHUBOSS_", 12) == 0 || strncmp(n, "BGM_KOBOSS_", 11) == 0;
}

/* a part's file name, for the log */
static const char* partName(const char* path) {
    const char* slash = strrchr(path, '/');
    const char* sep = strrchr(path, '|');
    if (sep != NULL && (slash == NULL || sep > slash)) {
        slash = sep;
    }
    return slash != NULL ? slash + 1 : path;
}

/* the remake's battle music's parts beside its file at path (remake_music.h): its intro (Intro_Mario after a first
   strike by Mario or the partner, Intro_Enemy after the enemy's, else the plain one) and its Think layer; "" none */
static void remakeBattleParts(const char* path, char* intro, size_t introSize, char* think, size_t thinkSize) {
    const FieldBattleData* fb = gp != NULL ? fbatGetPointer() : NULL;
    const char* first = NULL;
    if (fb != NULL && !(fb->firstAttackFlags & 1)) {
        if (fb->hitKind & FBAT_HIT_ENEMY_FIRST) {
            first = "Intro_Enemy";
        } else if (fb->hitKind & (FBAT_HIT_JUMP | FBAT_HIT_SPIN_JUMP | FBAT_HIT_JUMP_UNUSED | FBAT_HIT_HAMMER |
                                  FBAT_HIT_SPIN_HAMMER | FBAT_HIT_ULTRA_SPIN_HAMMER | FBAT_HIT_SHELL | FBAT_HIT_BOMB)) {
            first = "Intro_Mario";
        }
    }
    if ((first == NULL || !portRemakeMusicPart(path, first, intro, introSize)) &&
        !portRemakeMusicPart(path, "Intro", intro, introSize)) {
        intro[0] = '\0';
    }
    if (!portRemakeMusicPart(path, "Think", think, thinkSize)) {
        think[0] = '\0';
    }
}

void portMusicBattleCheck(const char* bgmName, int battleFlags) {
    const char* const fallback = (battleFlags & NPC_BATTLE_NO_ESCAPE) ? "BGM_CHUBOSS_BATTLE1" : "BGM_ZAKO_BATTLE1";
    const s32 story = swByteGet(0);
    int ok;
    portPm64MusicBattleStarted();
    if (bgmAudible(1) || bgmAudible(0)) {
        printf("[music] battle music: %s\n",
               bgmAudible(1) ? portBgmName((int)psbgm[1].listId) : "the field's (kept)");
        fflush(stdout);
        return;
    }
    if (bgmName != NULL && !SFX_NAME_IS_ID(bgmName) && strcmp(bgmName, "BGM_BOSS_STG8_KOOPA") == 0 &&
        story >= STORY_STG3_00_WELCOME_TO_GLITZVILLE && story < STORY_STG4_00_WELCOME_TO_STAGE_4 &&
        psndBGMOn(PSND_CH(1), (char*)"BGM_EVT_KUPPA2")) {
        /* (the Glitz Pit's Bowser fight: the game refuses his battle theme in chapter 3 (psndBGMOn_f_d's 0x8C), the
           scene's BGM_EVT_KUPPA2 kept from the field. A game that never had the scene's (an online guest joining
           the host's fight: s51-040, a Goomba's theme in its place) plays that, as the others hear it) */
        printf("[music] battle music: BGM_EVT_KUPPA2 (the scene's, as the game keeps it for this fight)\n");
        fflush(stdout);
        return;
    }
    ok = psndBGMOn(PSND_CH(1), (char*)fallback);
    printf("[music] battle with no music (asked for %s): %s in its place%s\n",
           bgmName == NULL ? "none" : SFX_NAME_IS_ID(bgmName) ? "an id" : bgmName, fallback,
           ok ? "" : ", which didn't start either");
    fflush(stdout);
}

void portMusicNext(int id) {
    sNext = id;
}

int portMusicStreamStart(int chan, int cat) {
    char path[512];
    const char* track;
    const File* f;
    Source* s = NULL;
    int next = sNext, song = -1, loop = 1;
    declare();
    sNext = -1;
    snprintf(path, sizeof(path), "%s", sNextFile);
    sNextFile[0] = '\0';
    if (chan < 0 || chan >= CHANNELS) {
        return cat;
    }
    sChanSig[chan] = settingsSig();
    if (next > 0 && next < portBgmCount() && *sCustom) {
        track = portBgmName(next);
        if (path[0] == '\0' && (f = fileForIn(next, gp->currentMapName)) != NULL) {
            snprintf(path, sizeof(path), "%s", f->path);
        }
        if (path[0] != '\0') {
            const char* base = strrchr(path, '/');
            loop = kindOf(track) != KIND_JINGLE;
            s = sourceOpen(path, base != NULL ? base + 1 : path, loop);
            if (s != NULL) {
                printf("[music] %s: %s (%d Hz%s)\n", track, s->name, s->dec.rate,
                       s->dec.loopEnd != 0 ? ", its own loop" : "");
            } else {
                printf("[music] %s: %s can't be read\n", track, path);
            }
            fflush(stdout);
        }
    }
    if (s == NULL && next > 0 && next < portBgmCount()) {
        /* the Switch remake's soundtrack (remake_music.h): the player's extracted file for this track */
        char remake[512], name[80];
        if (portRemakeMusicFor(next, gp->currentMapName, remake, sizeof(remake), name, sizeof(name))) {
            char intro[512] = "", think[512] = "";
            loop = kindOf(portBgmName(next)) != KIND_JINGLE;
            int before = 0;
            if (isFightMusic(portBgmName(next))) {
                remakeBattleParts(remake, intro, sizeof(intro), think, sizeof(think));
            } else if (strcmp(portBgmName(next), "BGM_TITLE1") == 0) {
                /* the title's: the remake opens its title on the music's own intro (one for Japanese, one for the
                   other languages), then its music, one after the other */
                before = portRemakeMusicPart(remake, gp != NULL && gp->language == 0 ? "Intro_JP" : "Intro_NotJP",
                                             intro, sizeof(intro)) ||
                         portRemakeMusicPart(remake, "Intro", intro, sizeof(intro));
                if (!before) {
                    intro[0] = '\0';
                }
            }
            s = sourceOpenParts(remake, name, loop, intro, think, before);
            if (s != NULL) {
                snprintf(path, sizeof(path), "%s", remake);
                printf("[music] %s: %s (%u Hz%s)%s%s%s%s\n", portBgmName(next), s->name,
                       (unsigned)(s->hasAfter ? s->after.rate : s->dec.rate),
                       (s->hasAfter ? s->after.loopEnd : s->dec.loopEnd) != 0 ? ", its loop" : "",
                       s->hasAfter ? ", after its intro " : "", s->hasAfter ? partName(intro) : "",
                       s->hasAlt ? ", its Think layer while a battle menu is up: " : "",
                       s->hasAlt ? partName(think) : "");
            } else {
                printf("[music] %s: %s can't be played\n", portBgmName(next), name);
            }
            fflush(stdout);
        }
    }
    if (s == NULL && next > 0 && next < portBgmCount()) {
        /* Super Paper Mario's soundtrack (spm.h): a stream of the player's linked disc for this track */
        char spm[300], name[64];
        if (portSpmMusicFor(next, gp->currentMapName, spm, sizeof(spm), name, sizeof(name))) {
            loop = kindOf(portBgmName(next)) != KIND_JINGLE;
            s = sourceOpen(spm, name, loop);
            if (s != NULL) {
                snprintf(path, sizeof(path), "%s", spm);
                printf("[music] %s: Super Paper Mario: %s (%u Hz%s)\n", portBgmName(next), s->name,
                       (unsigned)s->dec.rate, s->dec.loopEnd != 0 ? ", its loop" : "");
            } else {
                printf("[music] %s: %s can't be played\n", portBgmName(next), name);
            }
            fflush(stdout);
        }
    }
    if (s == NULL && next > 0 && next < portBgmCount()) {
        song = portPm64MusicPick(portBgmName(next), gp->currentMapName);
        if (song >= 0 && (s = pm64SourceOpen(song)) != NULL) {
            printf("[music] %s: %s\n", portBgmName(next), s->name);
            fflush(stdout);
        }
    }
    bind(chan, s, path, s != NULL && song >= 0 ? song : -1, loop);
    return s != NULL ? PORT_MIX_SILENT : cat;
}

/* ---- A soundtrack setting changed: the music playing follows it at once ----
   Every setting that picks what a track plays as (the Soundtrack choice's keys, the area battle themes, the PM64
   boss songs), the links and Labs they need, the remake look's hold and the music folder's files, folded into one
   number. Each stream remembers the number it started under (portMusicStreamStart); a BGM channel still heard whose
   stream started under another one plays its track again (pmario_sound.c portPsndBgmRestart, as the jukebox plays
   its pick), so the new source is heard now rather than at the next room. Looked at ten times a second, once the
   number has held for a moment (a choice stepped through with the arrows plays the last one, not each). */
static unsigned sigMix(unsigned h, int v) {
    return (h ^ (unsigned)v) * 16777619u;
}

static unsigned settingsSig(void) {
    static const char* const kKeys[] = {"music_shuffle", "custom_music", "music_shuffle_custom", "pm64_music",
                                        "pm64_boss_music", "remake_music", "spm_music", "pg_battle_theme_0",
                                        "pg_battle_theme_1", "pg_battle_theme_2", "pg_battle_theme_3",
                                        "pg_battle_theme_4", "pg_battle_theme_5", "pg_battle_theme_6",
                                        "pg_battle_theme_7", "pg_battle_theme_8", "pg_battle_theme_9"};
    static const int* sKeys[sizeof(kKeys) / sizeof(kKeys[0])];
    static int sFound;
    unsigned h = 2166136261u;
    size_t i;
    if (!sFound) {
        sFound = 1;
        for (i = 0; i < sizeof(kKeys) / sizeof(kKeys[0]); i++) {
            sKeys[i] = portSettingsFind(kKeys[i]);
        }
    }
    for (i = 0; i < sizeof(kKeys) / sizeof(kKeys[0]); i++) {
        h = sigMix(h, sKeys[i] != NULL ? *sKeys[i] : -1);
    }
    h = sigMix(h, portLabOn("remake_music"));
    h = sigMix(h, portLabOn("spm_link"));
    h = sigMix(h, portRemakeLookHeld());
    h = sigMix(h, portRemakeMusicOn());
    {
        const char* f = portRemakeMusicFolder(); /* (another folder picked: its files) */
        for (; f != NULL && *f != '\0'; f++) {
            h = sigMix(h, (unsigned char)*f);
        }
    }
    h = sigMix(h, portSpmMusicOn());
    h = sigMix(h, portPm64Linked());
    h = sigMix(h, sCustom != NULL && *sCustom ? sFileCount : -1);
    return h != 0 ? h : 1;
}

void portMusicFollowSettings(void) {
    static unsigned sSeen;
    static int sSteady, sTick;
    unsigned sig;
    int idx;
    if (++sTick < 6) {
        return;
    }
    sTick = 0;
    declare();
    sig = settingsSig();
    if (sig != sSeen) {
        sSeen = sig;
        sSteady = 0;
        return;
    }
    if (sSteady < 2) {
        sSteady++;
        return;
    }
    if (gp == NULL || seqGetSeq() == SEQ_MAP_CHANGE || seqGetSeq() == SEQ_LOAD) {
        return; /* (a room's own music comes next anyway) */
    }
    for (idx = 0; idx < 2; idx++) {
        const PaperSoundBGM* b = &psbgm[idx];
        const char* name;
        int chan, ok;
        if (b->listId == 0xFFFFFFFFu || b->listId == 0 || (int)b->listId >= portBgmCount()) {
            continue;
        }
        chan = b->streamId;
        if (chan < 0 || chan >= CHANNELS || sChanSig[chan] == sig || !bgmAudible(idx)) {
            continue; /* (one fading out or held: when it comes back) */
        }
        name = portBgmName((int)b->listId);
        if (kindOf(name) == KIND_JINGLE) {
            sChanSig[chan] = sig; /* (a fanfare plays out as it began) */
            continue;
        }
        if (idx == 0 && portJukeboxPlaying() > 0) {
            portJukeboxPlay(portJukeboxPlaying()); /* (the jukebox's pick, as it plays one) */
            ok = 1;
        } else {
            ok = portPsndBgmRestart(idx);
        }
        printf("[music] soundtrack changed: %s on BGM channel %d %s\n", name, idx,
               ok ? "plays again from the new source" : "kept (it couldn't start again)");
        fflush(stdout);
        sChanSig[chan] = sig; /* (the old stream's: not tried again) */
    }
}
