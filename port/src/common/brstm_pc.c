/* BRSTM streams (port/include/port/brstm.h): parsed and decoded from the format's public description (WiiBrew,
 * "BRSTM file"). Paper Cut's own code. Big-endian throughout; DSP-ADPCM is the GameCube's and the Wii's. */
#include "port/brstm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BLOCK 0x40000u

typedef struct Chan {
    short coefs[16];
    short hist1, hist2;
    short init1, init2; /* the history before the first sample */
    short loop1, loop2; /* the history just before the loop's first sample */
    unsigned char* block;
} Chan;

struct Brstm {
    BrstmReadFn read;
    void* user;
    BrstmInfo info;
    int used; /* channels decoded: 1 or 2 */
    uint32_t dataAt, blocks, blockSize, blockSamples, lastSize, lastSamples, lastPadded;
    uint32_t adpcAt, adpcSize;
    Chan ch[2];
    uint32_t block;     /* the block loaded, or ~0 */
    uint32_t pos;       /* the next frame */
};

static uint32_t be32(const unsigned char* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t be16(const unsigned char* p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static int readAll(Brstm* b, uint64_t off, void* buf, size_t n) {
    return b->read(b->user, off, buf, n) == n;
}

void brstmDspFrame(const unsigned char* in, const short* coefs, short* hist1, short* hist2, short* out, int count) {
    const int scale = 1 << (in[0] & 0xF);
    const int ci = (in[0] >> 4) & 7;
    const int c1 = coefs[ci * 2], c2 = coefs[ci * 2 + 1];
    int i;
    for (i = 0; i < count && i < 14; i++) {
        int nib = (i & 1) ? in[1 + i / 2] & 0xF : in[1 + i / 2] >> 4;
        int v;
        if (nib >= 8) {
            nib -= 16;
        }
        v = ((nib * scale) << 11) + 1024 + c1 * *hist1 + c2 * *hist2;
        v >>= 11;
        v = v < -32768 ? -32768 : v > 32767 ? 32767 : v;
        *hist2 = *hist1;
        *hist1 = (short)v;
        out[i] = (short)v;
    }
}

Brstm* brstmOpen(BrstmReadFn read, void* user, BrstmInfo* info, char* why, size_t whySize) {
    unsigned char h[0x40], head[0x2000];
    Brstm* b;
    uint32_t headAt, headSize, s1, s3, i;
#define FAIL(msg)                                   \
    do {                                            \
        if (why != NULL && whySize > 0) {           \
            snprintf(why, whySize, "%s", msg);      \
        }                                           \
        free(b);                                    \
        return NULL;                                \
    } while (0)
    b = (Brstm*)calloc(1, sizeof(Brstm));
    if (b == NULL) {
        return NULL;
    }
    b->read = read;
    b->user = user;
    b->block = ~0u;
    if (!readAll(b, 0, h, sizeof(h))) {
        FAIL("too short");
    }
    if (memcmp(h, "RSTM", 4) != 0 || be16(h + 4) != 0xFEFF) {
        FAIL("not a BRSTM");
    }
    headAt = be32(h + 0x10);
    headSize = be32(h + 0x14);
    b->adpcAt = be32(h + 0x18);
    b->adpcSize = be32(h + 0x1C);
    if (headSize < 0x40 || headSize > sizeof(head) || !readAll(b, headAt, head, headSize) || memcmp(head, "HEAD", 4) != 0) {
        FAIL("no HEAD");
    }
    /* three references (marker, offset from HEAD+8): the stream, its tracks, its channels */
    s1 = 8 + be32(head + 8 + 4);
    s3 = 8 + be32(head + 8 + 20);
    if (s1 + 0x34 > headSize || s3 + 4 > headSize) {
        FAIL("HEAD too short");
    }
    {
        const unsigned char* s = head + s1;
        b->info.codec = s[0];
        b->info.loops = s[1];
        b->info.channels = s[2];
        b->info.rate = be16(s + 4);
        b->info.loopStart = be32(s + 8);
        b->info.length = be32(s + 12);
        b->dataAt = be32(s + 16);
        b->blocks = be32(s + 20);
        b->blockSize = be32(s + 24);
        b->blockSamples = be32(s + 28);
        b->lastSize = be32(s + 32);
        b->lastSamples = be32(s + 36);
        b->lastPadded = be32(s + 40);
    }
    if (b->info.codec > 2) {
        FAIL("an unknown codec");
    }
    if (b->info.channels < 1 || b->info.channels > 16 || b->blocks == 0 || b->blockSize == 0 ||
        b->blockSize > MAX_BLOCK || b->lastPadded > MAX_BLOCK || b->blockSamples == 0 || b->info.rate == 0) {
        FAIL("a stream with no data");
    }
    if (b->info.loopStart >= b->info.length) {
        b->info.loops = 0;
    }
    b->used = b->info.channels >= 2 ? 2 : 1;
    if (head[s3] < b->used) {
        FAIL("fewer channels than it says");
    }
    for (i = 0; i < (uint32_t)b->used; i++) {
        const uint32_t ref = 8 + be32(head + s3 + 4 + i * 8 + 4);
        uint32_t at;
        int k;
        b->ch[i].block = (unsigned char*)malloc(b->blockSize > b->lastPadded ? b->blockSize : b->lastPadded);
        if (b->ch[i].block == NULL) {
            free(b->ch[0].block);
            FAIL("out of memory");
        }
        if (b->info.codec != 2) {
            continue;
        }
        if (ref + 8 > headSize) {
            free(b->ch[0].block);
            free(b->ch[1].block);
            FAIL("a channel past HEAD");
        }
        at = 8 + be32(head + ref + 4);
        if (at + 0x2E > headSize) {
            free(b->ch[0].block);
            free(b->ch[1].block);
            FAIL("a channel past HEAD");
        }
        for (k = 0; k < 16; k++) {
            b->ch[i].coefs[k] = (short)be16(head + at + k * 2);
        }
        b->ch[i].hist1 = (short)be16(head + at + 0x24);
        b->ch[i].hist2 = (short)be16(head + at + 0x26);
        b->ch[i].init1 = b->ch[i].hist1;
        b->ch[i].init2 = b->ch[i].hist2;
        b->ch[i].loop1 = (short)be16(head + at + 0x2A);
        b->ch[i].loop2 = (short)be16(head + at + 0x2C);
    }
    if (info != NULL) {
        *info = b->info;
    }
    return b;
#undef FAIL
}

static int loadBlock(Brstm* b, uint32_t block) {
    const int last = block + 1 == b->blocks;
    const uint32_t size = last ? b->lastPadded : b->blockSize;
    const uint64_t base = (uint64_t)b->dataAt + (uint64_t)block * b->blockSize * (uint32_t)b->info.channels;
    int c;
    for (c = 0; c < b->used; c++) {
        if (!readAll(b, base + (uint64_t)c * size, b->ch[c].block, last ? (b->lastSize < size ? b->lastSize : size) : size)) {
            return 0;
        }
    }
    b->block = block;
    return 1;
}

/* the next frame of each channel used into out (one per channel) */
static int decodeOne(Brstm* b, short* out) {
    const uint32_t block = b->pos / b->blockSamples;
    const uint32_t s = b->pos % b->blockSamples;
    int c;
    if (b->pos >= b->info.length || block >= b->blocks) {
        return 0;
    }
    if (block != b->block && !loadBlock(b, block)) {
        return 0;
    }
    for (c = 0; c < b->used; c++) {
        Chan* ch = &b->ch[c];
        if (b->info.codec == 2) {
            unsigned char frame[8];
            memcpy(frame, ch->block + (s / 14) * 8, 8);
            /* one sample: its nibble moved to the frame's first place */
            {
                const int i = (int)(s % 14);
                const unsigned char byte = frame[1 + i / 2];
                frame[1] = (unsigned char)(((i & 1) ? byte & 0xF : byte >> 4) << 4);
            }
            brstmDspFrame(frame, ch->coefs, &ch->hist1, &ch->hist2, &out[c], 1);
        } else if (b->info.codec == 1) {
            out[c] = (short)be16(ch->block + s * 2);
        } else {
            out[c] = (short)((signed char)ch->block[s] * 256);
        }
    }
    b->pos++;
    return 1;
}

int brstmRead(Brstm* b, short* out, int frames) {
    int n = 0;
    short one[2];
    while (n < frames && decodeOne(b, one)) {
        out[n * 2] = one[0];
        out[n * 2 + 1] = b->used == 2 ? one[1] : one[0];
        n++;
    }
    return n;
}

int brstmSeek(Brstm* b, unsigned frame) {
    uint32_t block;
    short drop[2];
    int c;
    if (frame > b->info.length) {
        return 0;
    }
    if (b->info.codec != 2) {
        b->pos = frame;
        return 1;
    }
    if (b->info.loops && frame == b->info.loopStart) {
        for (c = 0; c < b->used; c++) {
            b->ch[c].hist1 = b->ch[c].loop1;
            b->ch[c].hist2 = b->ch[c].loop2;
        }
        b->pos = frame;
        return 1;
    }
    /* each block's starting history (ADPC: per block, per channel, two samples), else from the start */
    block = frame / b->blockSamples;
    if (block > 0 && b->adpcAt != 0 && 8 + ((uint64_t)block * b->info.channels + b->used) * 4 <= b->adpcSize) {
        unsigned char e[8];
        for (c = 0; c < b->used; c++) {
            if (!readAll(b, (uint64_t)b->adpcAt + 8 + ((uint64_t)block * b->info.channels + c) * 4, e, 4)) {
                return 0;
            }
            b->ch[c].hist1 = (short)be16(e);
            b->ch[c].hist2 = (short)be16(e + 2);
        }
        b->pos = block * b->blockSamples;
    } else {
        for (c = 0; c < b->used; c++) {
            b->ch[c].hist1 = b->ch[c].init1;
            b->ch[c].hist2 = b->ch[c].init2;
        }
        b->pos = 0;
    }
    while (b->pos < frame && decodeOne(b, drop)) {
    }
    return b->pos == frame;
}

void brstmClose(Brstm* b) {
    if (b != NULL) {
        free(b->ch[0].block);
        free(b->ch[1].block);
        free(b);
    }
}
