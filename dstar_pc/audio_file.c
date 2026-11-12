#include "audio_file.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <opus.h>

#define MAX_SECONDS 600   /* decoding limit; the caller decides what is too long to send */

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }

/* ------------------------------------------------------------------ Ogg Opus */
/* Ogg pages: "OggS", version, type, granule(8), serial(4), seq(4), crc(4), nseg, lacing[nseg], data.
 * A packet is the concatenation of segments until one shorter than 255 (it may continue on the next page). */
static int16_t *ogg_opus(const uint8_t *d, size_t len, uint32_t *samples, char *err, size_t errn)
{
    uint8_t *pkt = malloc(65536 * 4);
    size_t pkt_n = 0, pkt_cap = 65536 * 4;
    uint32_t cap = 8000 * 30, n = 0, skip = 0;
    int16_t *out = malloc((size_t)cap * sizeof(int16_t));
    OpusDecoder *dec = NULL;
    int npackets = 0, oerr = 0;
    bool bad = false;
    size_t pos = 0;
    uint32_t serial = 0;
    if (!pkt || !out) {
        snprintf(err, errn, "out of memory");
        bad = true;
    }
    while (!bad && pos + 27 <= len) {
        if (memcmp(d + pos, "OggS", 4)) {
            snprintf(err, errn, "not an Ogg file");
            bad = true;
            break;
        }
        uint32_t ser = rd32(d + pos + 14);
        int nseg = d[pos + 26];
        if (pos + 27 + (size_t)nseg > len) {
            break;
        }
        const uint8_t *lace = d + pos + 27;
        size_t body = pos + 27 + (size_t)nseg, total = 0;
        for (int i = 0; i < nseg; ++i) {
            total += lace[i];
        }
        if (body + total > len) {
            break;                                     /* a cut file: keep what came before */
        }
        if (npackets == 0) {
            serial = ser;
        }
        if (ser != serial) {                           /* another logical stream: ignore */
            pos = body + total;
            continue;
        }
        size_t off = body;
        for (int i = 0; i < nseg && !bad; ++i) {
            if (pkt_n + lace[i] > pkt_cap) {
                snprintf(err, errn, "packet too large");
                bad = true;
                break;
            }
            memcpy(pkt + pkt_n, d + off, lace[i]);
            pkt_n += lace[i];
            off += lace[i];
            if (lace[i] == 255) {
                continue;                              /* the packet goes on */
            }
            /* one whole packet */
            if (npackets == 0) {
                if (pkt_n < 19 || memcmp(pkt, "OpusHead", 8)) {
                    snprintf(err, errn, "not an Opus stream (only voice messages / Ogg Opus)");
                    bad = true;
                    break;
                }
                skip = rd16(pkt + 10) / 6;             /* pre-skip, 48 kHz samples -> 8 kHz */
                dec = opus_decoder_create(8000, 1, &oerr);
                if (!dec) {
                    snprintf(err, errn, "Opus decoder: %s", opus_strerror(oerr));
                    bad = true;
                    break;
                }
            } else if (npackets > 1 && pkt_n > 0) {    /* (packet 1 is OpusTags) */
                int16_t pcm[960];                      /* 120 ms at 8 kHz */
                int got = opus_decode(dec, pkt, (opus_int32)pkt_n, pcm, 960, 0);
                if (got < 0) {
                    got = opus_decode(dec, NULL, 0, pcm, 160, 0);   /* a damaged packet: conceal */
                }
                for (int k = 0; k < got; ++k) {
                    if (skip) {
                        skip--;
                        continue;
                    }
                    if (n == cap) {
                        if (cap >= 8000u * MAX_SECONDS) {
                            break;
                        }
                        int16_t *o2 = realloc(out, (size_t)cap * 2 * sizeof(int16_t));
                        if (!o2) {
                            break;
                        }
                        out = o2;
                        cap *= 2;
                    }
                    out[n++] = pcm[k];
                }
            }
            npackets++;
            pkt_n = 0;
        }
        pos = body + total;
    }
    if (dec) {
        opus_decoder_destroy(dec);
    }
    free(pkt);
    if (!bad && n == 0) {
        snprintf(err, errn, npackets ? "no audio in the file" : "not an Ogg file");
        bad = true;
    }
    if (bad) {
        free(out);
        return NULL;
    }
    *samples = n;
    return out;
}

/* ------------------------------------------------------------------ WAV */
/* Windowed-sinc low-pass to 3.6 kHz and resampling to 8 kHz (any input rate). */
static int16_t *resample(const float *in, size_t n, uint32_t rate, uint32_t *samples)
{
    uint32_t outn = (uint32_t)((double)n * 8000.0 / rate);
    int16_t *out = malloc((size_t)(outn ? outn : 1) * sizeof(int16_t));
    if (!out) {
        return NULL;
    }
    if (rate == 8000) {
        for (uint32_t i = 0; i < outn; ++i) {
            float v = in[i] * 32767.0f;
            out[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
        }
        *samples = outn;
        return out;
    }
    double fc = 3600.0 / rate;                       /* cut-off, cycles per input sample */
    double ratio = rate / 8000.0;
    int half = (int)ceil(16.0 * (ratio > 1 ? ratio : 1));
    for (uint32_t i = 0; i < outn; ++i) {
        double t = i * ratio, acc = 0, wsum = 0;
        long c = (long)floor(t);
        for (long k = c - half + 1; k <= c + half; ++k) {
            if (k < 0 || (size_t)k >= n) {
                continue;
            }
            double x = t - (double)k;
            double s = fabs(x) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x);
            double w = 0.5 + 0.5 * cos(M_PI * x / half);  /* Hann */
            acc += in[k] * s * w;
            wsum += s * w;
        }
        double v = (wsum != 0 ? acc / wsum : 0) * 32767.0;
        out[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
    }
    *samples = outn;
    return out;
}

static int16_t *wav(const uint8_t *d, size_t len, uint32_t *samples, char *err, size_t errn)
{
    if (len < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) {
        snprintf(err, errn, "not a WAV file");
        return NULL;
    }
    uint32_t fmt = 0, ch = 0, rate = 0, bits = 0;
    const uint8_t *data = NULL;
    size_t data_n = 0;
    for (size_t p = 12; p + 8 <= len;) {
        uint32_t sz = rd32(d + p + 4);
        const uint8_t *c = d + p + 8;
        size_t avail = len - (p + 8) < sz ? len - (p + 8) : sz;
        if (!memcmp(d + p, "fmt ", 4) && avail >= 16) {
            fmt = rd16(c);
            ch = rd16(c + 2);
            rate = rd32(c + 4);
            bits = rd16(c + 14);
            if (fmt == 0xFFFE && avail >= 26) {      /* WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes */
                fmt = rd16(c + 24);
            }
        } else if (!memcmp(d + p, "data", 4)) {
            data = c;
            data_n = avail;
            break;
        }
        p += 8 + (size_t)sz + (sz & 1);
    }
    bool pcm = fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    bool flt = fmt == 3 && bits == 32;
    if (!data || !ch || ch > 8 || rate < 4000 || rate > 192000 || (!pcm && !flt)) {
        snprintf(err, errn, "WAV format not supported (PCM 8/16/24/32 bit or float 32 bit)");
        return NULL;
    }
    size_t bps = bits / 8, frames = data_n / (bps * ch);
    if (frames > (size_t)rate * MAX_SECONDS) {
        frames = (size_t)rate * MAX_SECONDS;
    }
    float *mono = malloc((frames ? frames : 1) * sizeof(float));
    if (!mono) {
        snprintf(err, errn, "out of memory");
        return NULL;
    }
    for (size_t i = 0; i < frames; ++i) {
        float sum = 0;
        for (uint32_t c = 0; c < ch; ++c) {
            const uint8_t *s = data + (i * ch + c) * bps;
            float v;
            if (flt) {
                uint32_t u = rd32(s);
                memcpy(&v, &u, 4);
            } else if (bits == 8) {
                v = (s[0] - 128) / 128.0f;
            } else if (bits == 16) {
                v = (int16_t)rd16(s) / 32768.0f;
            } else if (bits == 24) {
                int32_t x = (int32_t)((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24) >> 8;
                v = x / 8388608.0f;
            } else {
                v = (int32_t)rd32(s) / 2147483648.0f;
            }
            sum += v;
        }
        mono[i] = sum / (float)ch;
    }
    int16_t *out = resample(mono, frames, rate, samples);
    free(mono);
    if (!out) {
        snprintf(err, errn, "out of memory");
    } else if (*samples == 0) {
        free(out);
        out = NULL;
        snprintf(err, errn, "no audio in the file");
    }
    return out;
}

int16_t *audio_file_decode(const uint8_t *data, size_t len, uint32_t *samples, char *err, size_t errn)
{
    err[0] = 0;
    *samples = 0;
    if (len >= 4 && !memcmp(data, "OggS", 4)) {
        return ogg_opus(data, len, samples, err, errn);
    }
    if (len >= 4 && !memcmp(data, "RIFF", 4)) {
        return wav(data, len, samples, err, errn);
    }
    snprintf(err, errn, "only voice messages (Ogg Opus) and WAV files can be sent");
    return NULL;
}

float audio_normalize(int16_t *pcm, uint32_t n)
{
    /* speech level = RMS of the 20 ms frames within 30 dB of the loudest frame */
    uint32_t frames = n / 160;
    if (!frames) {
        return 0;
    }
    double *e = malloc(frames * sizeof(double)), emax = 0;
    if (!e) {
        return 0;
    }
    for (uint32_t f = 0; f < frames; ++f) {
        double s = 0;
        for (int i = 0; i < 160; ++i) {
            double v = pcm[f * 160 + i];
            s += v * v;
        }
        e[f] = s / 160;
        if (e[f] > emax) {
            emax = e[f];
        }
    }
    double sum = 0;
    uint32_t cnt = 0;
    for (uint32_t f = 0; f < frames; ++f) {
        if (e[f] > emax * 1e-3) {
            sum += e[f];
            cnt++;
        }
    }
    free(e);
    if (!cnt || sum <= 0) {
        return 0;
    }
    double rms_db = 10 * log10(sum / cnt) - 20 * log10(32768.0);
    double g_db = -20.0 - rms_db;
    if (g_db > 20) g_db = 20;
    if (g_db < -10) g_db = -10;
    double g = pow(10, g_db / 20);
    for (uint32_t i = 0; i < n; ++i) {
        double v = pcm[i] * g;
        if (fabs(v) > 24000) {                       /* soft knee above about -2.7 dBFS */
            double s = v > 0 ? 1 : -1, a = fabs(v) - 24000;
            v = s * (24000 + 8000 * tanh(a / 8000));
        }
        pcm[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
    }
    return (float)g_db;
}
