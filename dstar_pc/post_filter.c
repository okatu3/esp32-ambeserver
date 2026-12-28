#include "post_filter.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Must stay the same as tools/post_filter/net.py. */
#define N 256                             /* window, 32 ms */
#define HOP 64
#define BINS (N / 2 + 1)
#define CH 256
#define HALF (CH / 2)
#define BLOCKS 6
#define PAST 33                           /* frames kept: 2 * the largest dilation + 1 */
#define RANGE 0.75f                       /* the network's own range, +-15 dB as log10 */
#define STRENGTH 0.6f                     /* how much of it is used */

static const int DIL[BLOCKS] = { 1, 2, 4, 8, 16, 1 };

typedef struct {
    float in[BINS][CH], in_b[CH];
    struct {
        float a[3 * HALF][CH], a_b[CH];
        float c[CH][HALF], c_b[HALF];
        float s[CH];
    } r[BLOCKS];
    float out[CH][BINS], out_b[BINS];
} net_t;

static net_t *s_net;
static float s_win[N], s_scale;
static float s_cos[N / 2], s_sin[N / 2];
static volatile bool s_on;                /* what the user wants */
static bool s_running;                    /* this call goes through the filter (and so is PF_DELAY later) */
static float s_strength;                  /* follows s_on, so that switching does not click */

static float s_past[BLOCKS][PAST][HALF];
static unsigned s_t;
static float s_in[N];                     /* the last N input samples */
static float s_ola[N];
static int s_fill;                        /* samples since the last hop */
static int16_t s_fifo[PF_DELAY + 2 * 160];
static int s_fifo_n;

/* A matrix is stored as one float scale per column and int8 values, row by row. */
static const uint8_t *get_matrix(const uint8_t *p, float *m, int rows, int cols)
{
    const uint8_t *q = p + (size_t)cols * 4;
    for (int c = 0; c < cols; ++c) {
        float s;
        memcpy(&s, p + (size_t)c * 4, 4);
        for (int r = 0; r < rows; ++r) {
            m[r * cols + c] = s * (float)(int8_t)q[r * cols + c];
        }
    }
    return q + (size_t)rows * (size_t)cols;
}

static const uint8_t *get_floats(const uint8_t *p, float *v, int n)
{
    memcpy(v, p, (size_t)n * 4);
    return p + (size_t)n * 4;
}

bool pf_load(const void *data, size_t size)
{
    const size_t mat_in = CH * 4 + BINS * CH, mat_a = CH * 4 + 3 * HALF * CH, mat_c = HALF * 4 + CH * HALF;
    const size_t mat_out = BINS * 4 + CH * BINS;
    const size_t want = 4 + mat_in + CH * 4 + BLOCKS * (mat_a + CH * 4 + mat_c + HALF * 4 + CH * 4) + mat_out + BINS * 4;
    const uint8_t *p = data;
    if (!p || size < want || memcmp(p, "DPF1", 4) != 0) {
        return false;
    }
    net_t *n = malloc(sizeof(*n));
    if (!n) {
        return false;
    }
    p = get_matrix(p + 4, &n->in[0][0], BINS, CH);
    p = get_floats(p, n->in_b, CH);
    for (int i = 0; i < BLOCKS; ++i) {
        p = get_matrix(p, &n->r[i].a[0][0], 3 * HALF, CH);
        p = get_floats(p, n->r[i].a_b, CH);
        p = get_matrix(p, &n->r[i].c[0][0], CH, HALF);
        p = get_floats(p, n->r[i].c_b, HALF);
        p = get_floats(p, n->r[i].s, CH);
    }
    p = get_matrix(p, &n->out[0][0], CH, BINS);
    get_floats(p, n->out_b, BINS);

    float sum = 0;
    for (int i = 0; i < N; ++i) {
        s_win[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * i / N));
        sum += s_win[i] * s_win[i];
    }
    s_scale = HOP / sum;
    for (int i = 0; i < N / 2; ++i) {
        s_cos[i] = (float)cos(2 * M_PI * i / N);
        s_sin[i] = (float)sin(2 * M_PI * i / N);
    }
    free(s_net);
    s_net = n;
    return true;
}

bool pf_available(void)
{
    return s_net != NULL;
}

void pf_enable(bool on)
{
    s_on = on;
}

bool pf_enabled(void)
{
    return s_on && s_net;
}

static void start(void)
{
    memset(s_past, 0, sizeof(s_past));
    memset(s_in, 0, sizeof(s_in));
    memset(s_ola, 0, sizeof(s_ola));
    memset(s_fifo, 0, sizeof(s_fifo));
    s_t = 0;
    s_fill = 0;
    s_fifo_n = PF_DELAY - (N - HOP);      /* the rest of the delay is the overlap-add's */
}

void pf_reset(void)
{
    s_running = pf_enabled();
    s_strength = s_running ? STRENGTH : 0;
    start();
}

/* In-place radix-2 FFT of N points; dir = -1 forward, +1 inverse (not scaled). */
static void fft(float *re, float *im, float dir)
{
    for (int i = 1, j = 0; i < N; ++i) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= N; len <<= 1) {
        int half = len / 2, step = N / len;
        for (int i = 0; i < N; i += len) {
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

/* y += x * m, m: rows x cols */
static void mul_add(float *restrict y, const float *restrict x, const float *restrict m, int rows, int cols)
{
    for (int r = 0; r < rows; ++r) {
        const float v = x[r];
        const float *restrict w = m + (size_t)r * (size_t)cols;
        for (int c = 0; c < cols; ++c) {
            y[c] += v * w[c];
        }
    }
}

static float gelu(float x)
{
    return 0.5f * x * (1.0f + tanhf(0.7978845608f * (x + 0.044715f * x * x * x)));
}

/* log10 of the gain of each band, -RANGE..RANGE */
static void network(const float *feat, float *gain)
{
    float h[CH], z[CH], y[CH];
    memcpy(h, s_net->in_b, sizeof(h));
    mul_add(h, feat, &s_net->in[0][0], BINS, CH);
    for (int c = 0; c < CH; ++c) {
        h[c] = gelu(h[c]);
    }
    for (int i = 0; i < BLOCKS; ++i) {
        float e = 0;
        for (int c = 0; c < CH; ++c) {
            e += h[c] * h[c];
        }
        e = 1.0f / sqrtf(e / CH + 1e-3f);
        for (int c = 0; c < CH; ++c) {
            z[c] = h[c] * e * s_net->r[i].s[c];
        }
        float *now = s_past[i][s_t % PAST];
        memcpy(now, s_net->r[i].c_b, HALF * sizeof(float));
        mul_add(now, z, &s_net->r[i].c[0][0], CH, HALF);
        memcpy(y, s_net->r[i].a_b, sizeof(y));
        for (int k = 0; k < 3; ++k) {
            mul_add(y, s_past[i][(s_t + PAST - (unsigned)(k * DIL[i])) % PAST], s_net->r[i].a[k * HALF], HALF, CH);
        }
        for (int c = 0; c < CH; ++c) {
            h[c] += gelu(y[c]);
        }
    }
    memcpy(gain, s_net->out_b, BINS * sizeof(float));
    mul_add(gain, h, &s_net->out[0][0], CH, BINS);
    for (int b = 0; b < BINS; ++b) {
        gain[b] = RANGE * tanhf(gain[b]);
    }
    s_t = (s_t + 1) % (PAST * 1024u);
}

/* One hop: the window s_in -> s_ola, whose first HOP samples are then finished. */
static void hop(void)
{
    float re[N], im[N] = { 0 }, feat[BINS], g[BINS];
    for (int i = 0; i < N; ++i) {
        re[i] = s_in[i] * s_win[i];
    }
    fft(re, im, -1);
    for (int b = 0; b < BINS; ++b) {
        feat[b] = log10f(sqrtf(re[b] * re[b] + im[b] * im[b]) + 1.0f) - 2.0f;
    }
    network(feat, g);
    for (int b = 0; b < BINS; ++b) {
        float k = powf(10.0f, g[b] * s_strength);
        re[b] *= k;
        im[b] *= k;
        if (b > 0 && b < N / 2) {
            re[N - b] = re[b];
            im[N - b] = -im[b];
        }
    }
    fft(re, im, 1);
    for (int i = 0; i < N; ++i) {
        s_ola[i] += re[i] / N * s_win[i] * s_scale;
    }
    for (int i = 0; i < HOP; ++i) {
        float v = floorf(s_ola[i] + 0.5f);
        s_fifo[s_fifo_n++] = (int16_t)(v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v));
    }
    memmove(s_ola, s_ola + HOP, (N - HOP) * sizeof(float));
    memset(s_ola + N - HOP, 0, HOP * sizeof(float));
}

void pf_process(int16_t pcm[160])
{
    bool on = pf_enabled();
    if (!s_running) {
        if (!on) {
            return;
        }
        start();                          /* switched on during the call */
        s_running = true;
    }
    s_strength += 0.35f * ((on ? STRENGTH : 0.0f) - s_strength);
    for (int i = 0; i < 160; ++i) {
        s_in[N - HOP + s_fill] = pcm[i];
        if (++s_fill == HOP) {
            s_fill = 0;
            hop();
            memmove(s_in, s_in + HOP, (N - HOP) * sizeof(float));
        }
    }
    memcpy(pcm, s_fifo, 160 * sizeof(int16_t));
    s_fifo_n -= 160;
    memmove(s_fifo, s_fifo + 160, (size_t)s_fifo_n * sizeof(int16_t));
}
