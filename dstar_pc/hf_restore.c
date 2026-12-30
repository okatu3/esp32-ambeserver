#include "hf_restore.h"

#include <math.h>
#include <string.h>

#include "hf_restore_net.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Must stay the same as tools/hf_restore/features.py. */
#define N8 256                            /* window, 32 ms at 8 kHz */
#define HOP8 64
#define N16 512                           /* the same window at 16 kHz */
#define HOP16 128
#define BINS8 (N8 / 2 + 1)
#define DF 31.25f                         /* Hz per bin, at both rates */
#define LOW 10                            /* bands 300-3400 Hz, evenly spaced in log frequency */
#define HIGH 4
#define FEAT (LOW + 1)                    /* + the energy of 1-3.4 kHz, which the new band's loudness refers to */
#define PAST 9                            /* frames kept: the oldest one the network looks at + 1 */

static const int BACK[HR_CTX] = { 8, 4, 2, 0 };
static const float HIGH_EDGE[HIGH + 1] = { 3400, 4200, 5200, 6300, 7600 };
static const float NOISE_PART[HIGH] = { 0.4f, 0.6f, 0.85f, 1.0f };
/* dB at the centre of each LOW band: what the decoded voice lacks on average (mbelib-neo and mbe-rs) */
static const float EQ[LOW] = { 0.3f, 0.5f, 0.5f, 1.0f, 2.1f, 2.5f, 2.3f, 2.7f, 2.7f, 2.9f };

static bool s_ready;
static float s_cos[N16 / 2], s_sin[N16 / 2], s_win8[N8], s_win16[N16], s_env[41];
static float s_low[LOW][BINS8], s_ref[BINS8], s_high[HIGH][N16 / 2 + 1], s_eq[BINS8], s_fade[BINS8];

static volatile bool s_on;
static float s_strength;                  /* follows s_on, so that switching does not click */
static float s_eq_strength;
static float s_in[N8], s_ola[N16], s_noise[N16];
static int s_fill;
static int16_t s_fifo[HR_DELAY + 2 * HR_OUT];
static int s_fifo_n;
static float s_past[PAST][FEAT];
static unsigned s_t;
static float s_level;                     /* loudness of this talker so far, dB */
static int s_level_n;
static uint32_t s_seed;

static float overlap(float f, float a, float b)   /* share of the bin at f that lies in a..b */
{
    float hi = fminf(f + DF / 2, b), lo = fmaxf(f - DF / 2, a);
    return hi > lo ? (hi - lo) / DF : 0.0f;
}

static void init(void)
{
    for (int i = 0; i < N16 / 2; ++i) {
        s_cos[i] = (float)cos(2 * M_PI * i / N16);
        s_sin[i] = (float)sin(2 * M_PI * i / N16);
    }
    for (int i = 0; i < N8; ++i) {
        s_win8[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * i / N8));
    }
    for (int i = 0; i < N16; ++i) {
        s_win16[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * i / N16));
    }
    for (int i = 0; i < 41; ++i) {
        s_env[i] = (float)((0.5 - 0.5 * cos(2 * M_PI * i / 40)) / 20);
    }
    float edge[LOW + 1], centre[LOW];
    for (int i = 0; i <= LOW; ++i) {
        edge[i] = 300.0f * powf(3400.0f / 300.0f, (float)i / LOW);
    }
    for (int i = 0; i < LOW; ++i) {
        centre[i] = logf(edge[i] * edge[i + 1]) / 2;
    }
    for (int b = 0; b < BINS8; ++b) {
        float f = b * DF, x = logf(f > 1 ? f : 1);
        for (int i = 0; i < LOW; ++i) {
            s_low[i][b] = overlap(f, edge[i], edge[i + 1]);
        }
        s_ref[b] = overlap(f, 1000, 3400);
        s_fade[b] = fminf(1.0f, fmaxf(0.0f, (3600 - f) / 200));
        int i = 0;
        while (i < LOW - 2 && x > centre[i + 1]) {
            ++i;
        }
        float u = fminf(1.0f, fmaxf(0.0f, (x - centre[i]) / (centre[i + 1] - centre[i])));
        s_eq[b] = EQ[i] + u * (EQ[i + 1] - EQ[i]);
    }
    for (int b = 0; b <= N16 / 2; ++b) {
        for (int i = 0; i < HIGH; ++i) {
            s_high[i][b] = overlap(b * DF, HIGH_EDGE[i], HIGH_EDGE[i + 1]);
        }
    }
    s_ready = true;
}

void hr_enable(bool on)
{
    s_on = on;
}

bool hr_enabled(void)
{
    return s_on;
}

static float noise(void)                  /* -1..1 */
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (float)(int32_t)s_seed / 2147483648.0f;
}

void hr_reset(void)
{
    if (!s_ready) {
        init();
    }
    s_strength = s_on ? 1.0f : 0.0f;
    s_eq_strength = -1.0f;                /* taken from the first hr_process */
    memset(s_in, 0, sizeof(s_in));
    memset(s_ola, 0, sizeof(s_ola));
    memset(s_fifo, 0, sizeof(s_fifo));
    s_fill = 0;
    s_fifo_n = HR_DELAY - (N16 - HOP16);  /* the rest of the delay is the overlap-add's */
    for (int i = 0; i < PAST; ++i) {
        for (int k = 0; k < FEAT; ++k) {
            s_past[i][k] = -90.0f;
        }
    }
    s_t = 0;
    s_level = -10.0f;
    s_level_n = 0;
    s_seed = 1;
    for (int i = 0; i < N16; ++i) {
        s_noise[i] = noise();
    }
}

/* In-place radix-2 FFT of n = 256 or 512 points; dir = -1 forward, +1 inverse (not scaled). */
static void fft(float *re, float *im, int n, float dir)
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len / 2, step = N16 / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; ++k) {
                float wr = s_cos[k * step], wi = dir * s_sin[k * step];
                float *ar = &re[i + k], *ai = &im[i + k], *br = ar + half, *bi = ai + half;
                float tr = *br * wr - *bi * wi, ti = *br * wi + *bi * wr;
                *br = *ar - tr;
                *bi = *ai - ti;
                *ar += tr;
                *ai += ti;
            }
        }
    }
}

static float db(float e)
{
    return 10.0f * log10f(e + 1e-9f);
}

/* Loudness of the four high bands, dB relative to the decoded 1-3.4 kHz. */
static void network(float out[HIGH])
{
    float x[HR_CTX * FEAT], a[HR_H1], b[HR_H2];
    for (int c = 0; c < HR_CTX; ++c) {
        const float *p = s_past[(s_t + PAST - (unsigned)BACK[c]) % PAST];
        for (int k = 0; k < FEAT; ++k) {
            x[c * FEAT + k] = fminf(30.0f, fmaxf(-60.0f, p[k] - p[LOW])) / 20.0f;
        }
        x[c * FEAT + LOW] = fminf(30.0f, fmaxf(-60.0f, p[LOW] - s_level)) / 20.0f;
    }
    for (int j = 0; j < HR_H1; ++j) {
        float v = HR_B1[j];
        for (int i = 0; i < HR_CTX * FEAT; ++i) {
            v += x[i] * HR_W1[j][i];
        }
        a[j] = tanhf(v);
    }
    for (int j = 0; j < HR_H2; ++j) {
        float v = HR_B2[j];
        for (int i = 0; i < HR_H1; ++i) {
            v += a[i] * HR_W2[j][i];
        }
        b[j] = tanhf(v);
    }
    for (int j = 0; j < HIGH; ++j) {
        float v = HR_B3[j];
        for (int i = 0; i < HR_H2; ++i) {
            v += b[i] * HR_W3[j][i];
        }
        out[j] = fminf(16.0f, fmaxf(-40.0f, 10.0f * v));
    }
}

static void hop(void)
{
    float r8[N8], i8[N8] = { 0 }, pw[BINS8];
    for (int i = 0; i < N8; ++i) {
        r8[i] = s_in[i] * s_win8[i];
    }
    fft(r8, i8, N8, -1);

    /* what the network sees */
    float *f = s_past[s_t % PAST], total = 0, ref = 0;
    for (int b = 0; b < BINS8; ++b) {
        pw[b] = r8[b] * r8[b] + i8[b] * i8[b];
        ref += pw[b] * s_ref[b];
    }
    for (int k = 0; k < LOW; ++k) {
        float e = 0;
        for (int b = 0; b < BINS8; ++b) {
            e += pw[b] * s_low[k][b];
        }
        total += e;
        f[k] = db(e);
    }
    f[LOW] = db(ref);
    total = db(total);
    if (total > -25.0f && total > s_level - 25.0f) {
        if (s_level_n < 250) {
            s_level_n++;
        }
        s_level += (total - s_level) / (float)s_level_n;
    }

    /* the output's spectrum up to 4 kHz: the decoded voice */
    float re[N16] = { 0 }, im[N16] = { 0 };
    for (int b = 0; b < N8 / 2; ++b) {
        float g = 2.0f * (1.0f + s_strength * (s_fade[b] * powf(10.0f, s_eq[b] * s_eq_strength / 20) - 1.0f));
        re[b] = r8[b] * g;
        im[b] = i8[b] * g;
    }

    if (s_strength > 1e-3f && ref > 1e-7f) {
        float ratio[HIGH];
        network(ratio);
        /* back to time at 16 kHz: the voice (real part) and its 1-3.4 kHz (imaginary part) */
        float xr[N16] = { 0 }, xi[N16] = { 0 };
        for (int b = 1; b < N8 / 2; ++b) {
            float a = r8[b], c = i8[b], m = s_ref[b];
            xr[b] = a - m * c;
            xi[b] = c + m * a;
            xr[N16 - b] = a + m * c;
            xi[N16 - b] = m * a - c;
        }
        fft(xr, xi, N16, 1);
        float er[N16], ei[N16];
        for (int i = 0; i < N16; ++i) {
            float e = 0;
            for (int k = 0; k < 41; ++k) {
                int j = i + k - 20;
                if (j >= 0 && j < N16) {
                    e += s_env[k] * fabsf(xi[j]);
                }
            }
            er[i] = fabsf(xr[i]);
            ei[i] = e * s_noise[i];
        }
        fft(er, ei, N16, -1);
        for (int k = 0; k < HIGH; ++k) {
            float hr[N16 / 2 + 1], hi[N16 / 2 + 1], sum = 0;
            float pe = 0, pn = 0;
            int lo = (int)(HIGH_EDGE[k] / DF), hi_b = (int)(HIGH_EDGE[k + 1] / DF) + 1;
            for (int b = lo; b <= hi_b; ++b) {        /* two real signals out of one complex FFT */
                float ar = er[b] + er[N16 - b], ai = ei[b] - ei[N16 - b];
                float br = ei[b] + ei[N16 - b], bi = er[N16 - b] - er[b];
                pe += (ar * ar + ai * ai) * s_high[k][b];
                pn += (br * br + bi * bi) * s_high[k][b];
            }
            float ge = sqrtf((1 - NOISE_PART[k]) / (pe + 1e-9f)), gn = sqrtf(NOISE_PART[k] / (pn + 1e-9f));
            for (int b = lo; b <= hi_b; ++b) {
                float ar = er[b] + er[N16 - b], ai = ei[b] - ei[N16 - b];
                float br = ei[b] + ei[N16 - b], bi = er[N16 - b] - er[b], w = sqrtf(s_high[k][b]);
                hr[b] = w * (ge * ar + gn * br);
                hi[b] = w * (ge * ai + gn * bi);
                sum += hr[b] * hr[b] + hi[b] * hi[b];
            }
            float g = s_strength * 2.0f * sqrtf(ref * powf(10.0f, ratio[k] / 10) / (sum + 1e-9f));
            for (int b = lo; b <= hi_b; ++b) {
                re[b] += g * hr[b];
                im[b] += g * hi[b];
            }
        }
    }
    s_t = (s_t + 1) % (PAST * 1024u);
    memmove(s_noise, s_noise + HOP16, (N16 - HOP16) * sizeof(float));
    for (int i = N16 - HOP16; i < N16; ++i) {
        s_noise[i] = noise();
    }

    im[0] = 0;
    for (int b = 1; b < N16 / 2; ++b) {
        re[N16 - b] = re[b];
        im[N16 - b] = -im[b];
    }
    fft(re, im, N16, 1);
    const float scale = 32768.0f / N16 * HOP16 / (0.375f * N16);
    for (int i = 0; i < N16; ++i) {
        s_ola[i] += re[i] * s_win16[i] * scale;
    }
    for (int i = 0; i < HOP16; ++i) {
        float v = floorf(s_ola[i] + 0.5f);
        s_fifo[s_fifo_n++] = (int16_t)(v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v));
    }
    memmove(s_ola, s_ola + HOP16, (N16 - HOP16) * sizeof(float));
    memset(s_ola + N16 - HOP16, 0, HOP16 * sizeof(float));
}

void hr_process(const int16_t in[HR_IN], int16_t out[HR_OUT], bool equalize)
{
    if (!s_ready) {
        hr_reset();
    }
    s_strength += 0.35f * ((s_on ? 1.0f : 0.0f) - s_strength);
    if (s_eq_strength < 0) {
        s_eq_strength = equalize ? 1.0f : 0.0f;
    }
    s_eq_strength += 0.35f * ((equalize ? 1.0f : 0.0f) - s_eq_strength);
    for (int i = 0; i < HR_IN; ++i) {
        s_in[N8 - HOP8 + s_fill] = in[i] / 32768.0f;
        if (++s_fill == HOP8) {
            s_fill = 0;
            hop();
            memmove(s_in, s_in + HOP8, (N8 - HOP8) * sizeof(float));
        }
    }
    memcpy(out, s_fifo, HR_OUT * sizeof(int16_t));
    s_fifo_n -= HR_OUT;
    memmove(s_fifo, s_fifo + HR_OUT, (size_t)s_fifo_n * sizeof(int16_t));
}
