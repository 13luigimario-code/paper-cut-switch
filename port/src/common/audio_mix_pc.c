/* The music, sound effect and ambience volumes (port/include/port/audio_mix.h;
 * their sliders: port/settings/features/volume.cpp). The master volume is
 * the device's gain (settings_aurora.c); these scale each voice before the
 * mix, read before every 5 ms quantum so a slider is heard as it moves. Each
 * has a mute of its own, and all are on the same audio taper as the master
 * (portVolumeGain). */
#include "port/audio_mix.h"
#include "port/settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

float portVolumeGain(int percent) {
    const float v = (percent < 0 ? 0 : percent > 100 ? 100 : percent) / 100.0f;
    return v * v;
}

void portAudioMixUpdate(void) {
    static int* sVolumes[3];
    static int* sMutes[3];
    static int sLast[3] = {-1, -1, -1};
    int i;
    if (sVolumes[0] == NULL) {
        sVolumes[PORT_MIX_MUSIC] = portSettingsDeclare("music_volume", 100, 0, 100);
        sVolumes[PORT_MIX_SFX] = portSettingsDeclare("sfx_volume", 100, 0, 100);
        sVolumes[PORT_MIX_AMBIENCE] = portSettingsDeclare("ambience_volume", 100, 0, 100);
        sMutes[PORT_MIX_MUSIC] = portSettingsDeclare("music_mute", 0, 0, 1);
        sMutes[PORT_MIX_SFX] = portSettingsDeclare("sfx_mute", 0, 0, 1);
        sMutes[PORT_MIX_AMBIENCE] = portSettingsDeclare("ambience_mute", 0, 0, 1);
    }
    for (i = 0; i < 3; i++) {
        /* a muted category reads as 0; its slider keeps its place for unmuting */
        const int now = *sMutes[i] ? 0 : *sVolumes[i];
        if (now != sLast[i]) {
            sLast[i] = now;
            salPcSetCategoryGain(i, portVolumeGain(now));
        }
    }
}

/* ---- Rate conversion to the mixer's 32 kHz (port/audio_mix.h) ---- */

#define RS_PHASES 256 /* (the kernel's table: steps between two source frames, read with a straight line between) */
#define RS_DESIGNS 8

typedef struct RsDesign {
    double speed;
    int half;
    float* table; /* (RS_PHASES + 1) rows of 2 * half weights */
} RsDesign;

static RsDesign sDesigns[RS_DESIGNS];
static int sDesignCount;
static char sDesignLock;

/* (tests: $TTYD_AUDIO_LINEAR=1 steps through every source with a straight line between frames, as before, for an
   A/B) */
static int rsLinear(void) {
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("TTYD_AUDIO_LINEAR");
        on = e != NULL && e[0] == '1';
    }
    return on;
}

static double rsBesselI0(double x) {
    double sum = 1.0, term = 1.0;
    int k;
    for (k = 1; k < 30; k++) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

/* The kernel for speed: a Kaiser-windowed sinc (beta 9.5) cut a little under the lower of the two rates' Nyquist.
   Going down from 48 kHz (126 taps): flat to 14.5 kHz (-0.1 dB), and what would fold back is 95 dB down. The
   Blackman kernel of half the length before it was already 1.4 dB down at 14 kHz and 5 at 14.5 (liarsden, 11-23:
   "the music is muffled"). Row p, weight j: window frame j (0..2 half - 1) for an output p / RS_PHASES of the way
   from frame half - 1 to frame half; each row sums to 1. */
static const RsDesign* rsDesign(double speed) {
    const double pi = 3.14159265358979323846;
    const double down = speed > 1.0 ? speed : 1.0;
    const double fc = 0.5 / down * 0.955; /* (cycles a source frame) */
    const double beta = 9.5;
    RsDesign* d = NULL;
    int i, p, j, half, n;
    while (__atomic_test_and_set(&sDesignLock, __ATOMIC_ACQUIRE)) {
    }
    for (i = 0; i < sDesignCount; i++) {
        if (sDesigns[i].speed == speed) {
            d = &sDesigns[i];
            break;
        }
    }
    if (d == NULL && sDesignCount < RS_DESIGNS) {
        half = (int)ceil(42.0 * down);
        half = half < 24 ? 24 : half > PORT_RS_HALF ? PORT_RS_HALF : half;
        n = 2 * half;
        d = &sDesigns[sDesignCount];
        d->table = malloc(sizeof(float) * (size_t)(RS_PHASES + 1) * (size_t)n);
        if (d->table == NULL) {
            d = NULL;
        } else {
            d->speed = speed;
            d->half = half;
            for (p = 0; p <= RS_PHASES; p++) {
                float* row = d->table + (size_t)p * (size_t)n;
                double sum = 0.0;
                for (j = 0; j < n; j++) {
                    const double t = (double)(j - (half - 1)) - (double)p / RS_PHASES; /* (frames from the output) */
                    const double x = 2.0 * fc * t;
                    const double s = fabs(x) < 1e-9 ? 1.0 : sin(pi * x) / (pi * x);
                    const double u = t / half;
                    const double w = fabs(u) >= 1.0 ? 0.0 : rsBesselI0(beta * sqrt(1.0 - u * u)) / rsBesselI0(beta);
                    row[j] = (float)(s * w);
                    sum += row[j];
                }
                for (j = 0; j < n; j++) {
                    row[j] = (float)(row[j] / sum);
                }
            }
            sDesignCount++;
            {
                /* (logged once: where the kernel as built is 1 dB down, in the source's Hz, and how far down what
                   would fold back below that is) */
                double flat = 0.0, fold = -400.0, hz;
                const double srcRate = 32000.0 * speed;
                for (hz = 100.0; hz < srcRate / 2.0; hz += 50.0) {
                    double re = 0.0, im = 0.0, db;
                    for (j = 0; j < n; j++) {
                        const double ph = 2.0 * pi * hz / srcRate * (double)(j - (half - 1));
                        re += d->table[j] * cos(ph);
                        im -= d->table[j] * sin(ph);
                    }
                    db = 10.0 * log10(re * re + im * im + 1e-30);
                    if (flat == 0.0 && db < -1.0) {
                        flat = hz - 50.0;
                    }
                    if (flat > 0.0 && hz >= 32000.0 - flat && db > fold) {
                        fold = db; /* (at 32 kHz it lands below the flat edge) */
                    }
                }
                printf("[audio] rate conversion x%.3f: %d taps, flat to %.1f kHz (-1 dB)", speed, n,
                       (flat > 0.0 ? flat : srcRate / 2.0) / 1000.0);
                if (fold > -400.0) {
                    printf(", folding %.0f dB down", -fold);
                }
                printf("\n");
                fflush(stdout);
            }
        }
    }
    __atomic_clear(&sDesignLock, __ATOMIC_RELEASE);
    return d;
}

/* one channel's output from window x (2 half frames, oldest first) at frac */
static float rsDot(const RsDesign* d, const float* x, double frac) {
    const int n = 2 * d->half;
    const double ph = frac * RS_PHASES;
    int p = (int)ph, j;
    float t, y = 0.f;
    const float *r0, *r1;
    if (p >= RS_PHASES) {
        p = RS_PHASES - 1;
    }
    t = (float)(ph - p);
    r0 = d->table + (size_t)p * (size_t)n;
    r1 = r0 + n;
    for (j = 0; j < n; j++) {
        y += x[j] * (r0[j] + (r1[j] - r0[j]) * t);
    }
    return y;
}

static short rsClip(float y) {
    return (short)(y > 32767.f ? 32767 : y < -32768.f ? -32768 : (int)lrintf(y));
}

void portResamplerInit(PortResampler* r, double speed) {
    memset(r, 0, sizeof(*r));
    r->design = (speed > 0.999 && speed < 1.001) || rsLinear() ? NULL : rsDesign(speed);
}

void portResamplerPush(PortResampler* r, const short* frame) {
    const RsDesign* d = (const RsDesign*)r->design;
    int c, n;
    r->prev[0] = r->cur[0];
    r->prev[1] = r->cur[1];
    r->cur[0] = frame[0];
    r->cur[1] = frame[1];
    if (d == NULL) {
        return;
    }
    n = 2 * d->half;
    /* (each frame twice in the ring, n apart: the window is always one straight run) */
    for (c = 0; c < 2; c++) {
        r->ring[c][r->at] = r->ring[c][r->at + n] = (float)frame[c];
    }
    r->at = r->at + 1 == n ? 0 : r->at + 1;
}

void portResamplerOut(const PortResampler* r, double frac, short* out) {
    const RsDesign* d = (const RsDesign*)r->design;
    int c;
    if (d == NULL) { /* (the same rate, or the straight line asked for) */
        for (c = 0; c < 2; c++) {
            out[c] = rsClip((float)r->prev[c] + (float)(r->cur[c] - r->prev[c]) * (float)frac);
        }
        return;
    }
    for (c = 0; c < 2; c++) {
        out[c] = rsClip(rsDot(d, &r->ring[c][r->at], frac));
    }
}

/* a wave's frame idx of channel c: its loop followed past loopEnd, silence outside it */
static float rsAt(const short* pcm, unsigned frames, unsigned ls, unsigned le, long idx, int c) {
    if (idx < 0) {
        return 0.f;
    }
    if (le != 0 && (unsigned long)idx >= le) {
        idx = (long)ls + (long)(((unsigned long)idx - le) % (le - ls));
    } else if ((unsigned long)idx >= frames) {
        return 0.f;
    }
    return (float)pcm[(size_t)idx * 2u + (size_t)c];
}

short* portResampleWave(const short* pcm, unsigned frames, unsigned loopStart, unsigned loopEnd, double speed,
                        unsigned* outFrames, unsigned* outLoopStart, unsigned* outLoopEnd, float* linearDb) {
    const RsDesign* d;
    unsigned m, ls2 = 0, le2 = 0, n;
    double loopStep = speed, introStep = speed, diff = 0.0, total = 0.0;
    float win[2 * PORT_RS_HALF];
    short* out;
    int c, j;
    if (linearDb != NULL) {
        *linearDb = 0.f;
    }
    if (frames == 0 || (speed > 0.999 && speed < 1.001) || rsLinear() || (d = rsDesign(speed)) == NULL) {
        return NULL;
    }
    if (loopEnd != 0 && loopStart < loopEnd && loopEnd <= frames) {
        /* the loop a whole number of frames at the new rate, stepped evenly through: its seam stays seamless */
        ls2 = (unsigned)(loopStart / speed + 0.5);
        le2 = ls2 + (unsigned)((loopEnd - loopStart) / speed + 0.5);
        if (le2 == ls2) {
            le2 = ls2 + 1;
        }
        introStep = ls2 > 0 ? (double)loopStart / ls2 : speed;
        loopStep = (double)(loopEnd - loopStart) / (le2 - ls2);
        m = le2;
    } else {
        loopStart = loopEnd = 0;
        m = (unsigned)(frames / speed);
        if (m == 0) {
            m = 1;
        }
    }
    out = malloc((size_t)m * 4u);
    if (out == NULL) {
        return NULL;
    }
    for (n = 0; n < m; n++) {
        const double x = le2 != 0 && n >= ls2 ? loopStart + (n - ls2) * loopStep : n * introStep;
        const long base = (long)floor(x);
        const double frac = x - (double)base;
        const int inside = base - (d->half - 1) >= 0 && base + d->half < (long)(loopEnd != 0 ? loopEnd : frames);
        for (c = 0; c < 2; c++) {
            float y;
            if (inside) {
                const short* s = pcm + ((size_t)(base - (d->half - 1)) * 2u + (size_t)c);
                for (j = 0; j < 2 * d->half; j++) {
                    win[j] = (float)s[(size_t)j * 2u];
                }
            } else {
                for (j = 0; j < 2 * d->half; j++) {
                    win[j] = rsAt(pcm, frames, loopStart, loopEnd, base - (d->half - 1) + j, c);
                }
            }
            y = rsDot(d, win, frac);
            out[(size_t)n * 2u + (size_t)c] = rsClip(y);
            if (linearDb != NULL) { /* (against what a straight line between the two frames gives) */
                const float a = win[d->half - 1], b = win[d->half];
                const float l = a + (b - a) * (float)frac;
                diff += (double)(l - y) * (l - y);
                total += (double)y * y;
            }
        }
    }
    if (linearDb != NULL && total > 0.0) {
        *linearDb = diff > 0.0 ? (float)(10.0 * log10(diff / total)) : -120.f;
    }
    *outFrames = m;
    *outLoopStart = ls2;
    *outLoopEnd = le2;
    return out;
}
