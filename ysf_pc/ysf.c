#include "ysf.h"

#include <string.h>

/* Bits are numbered MSB first within each byte, as everywhere in MMDVMHost. */
static inline int rd(const uint8_t *p, unsigned i)
{
    return (p[i >> 3] >> (7 - (i & 7))) & 1;
}

static inline void wr(uint8_t *p, unsigned i, int b)
{
    uint8_t m = (uint8_t)(0x80u >> (i & 7));
    p[i >> 3] = b ? (uint8_t)(p[i >> 3] | m) : (uint8_t)(p[i >> 3] & ~m);
}

static const uint8_t SYNC[5] = { 0xD4, 0x71, 0xC9, 0x63, 0x4D };
static const uint8_t WHITEN[20] = { 0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
                                    0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8 };

/* ------------------------------------------------------------------ CRC-CCITT (MMDVM's CCITT162) */
/* Polynomial 0x1021, initial 0, MSB first, inverted, stored big endian in the last two bytes. */
static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        c ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; ++b) {
            c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
        }
    }
    return (uint16_t)~c;
}

static void crc_add(uint8_t *p, size_t len)
{
    uint16_t c = crc16(p, len - 2);
    p[len - 2] = (uint8_t)(c >> 8);
    p[len - 1] = (uint8_t)c;
}

static bool crc_ok(const uint8_t *p, size_t len)
{
    uint16_t c = crc16(p, len - 2);
    return p[len - 2] == (uint8_t)(c >> 8) && p[len - 1] == (uint8_t)c;
}

/* ------------------------------------------------------------------ Golay (24,12): (23,12) + even parity */
#define GOLAY_POLY 0xC75u                    /* x^11 + x^10 + x^6 + x^5 + x^4 + x^2 + 1 */

static uint32_t golay23_rem(uint32_t v)      /* v: 23 bits, data in the top 12 */
{
    for (int i = 22; i >= 11; --i) {
        if (v & (1u << i)) {
            v ^= GOLAY_POLY << (i - 11);
        }
    }
    return v & 0x7FFu;
}

static int popcount(uint32_t v)
{
    int n = 0;
    while (v) {
        v &= v - 1;
        ++n;
    }
    return n;
}

uint32_t ysf_golay24_encode(uint32_t data12)
{
    uint32_t c23 = ((data12 & 0xFFFu) << 11) | golay23_rem((data12 & 0xFFFu) << 11);
    return (c23 << 1) | (uint32_t)(popcount(c23) & 1);
}

static uint32_t s_syn_err[2048];             /* syndrome -> error pattern (the (23,12) code is perfect) */
static bool s_syn_ready;

static void syn_init(void)
{
    if (s_syn_ready) {
        return;
    }
    for (int a = 0; a < 23; ++a) {
        uint32_t e = 1u << a;
        s_syn_err[golay23_rem(e)] = e;
        for (int b = a + 1; b < 23; ++b) {
            uint32_t e2 = e | (1u << b);
            s_syn_err[golay23_rem(e2)] = e2;
            for (int c = b + 1; c < 23; ++c) {
                uint32_t e3 = e2 | (1u << c);
                s_syn_err[golay23_rem(e3)] = e3;
            }
        }
    }
    s_syn_err[0] = 0;
    s_syn_ready = true;
}

bool ysf_golay24_decode(uint32_t code24, uint32_t *data12)
{
    syn_init();
    uint32_t c23 = (code24 >> 1) & 0x7FFFFFu;
    uint32_t syn = golay23_rem(c23);
    uint32_t err = s_syn_err[syn];
    c23 ^= err;
    *data12 = c23 >> 11;
    /* as MMDVMHost: valid when fewer than 3 bits were corrected, or the overall parity agrees */
    uint32_t fixed = (c23 << 1) | (code24 & 1u);
    return popcount(err) < 3 || !(popcount(fixed) & 1);
}

/* ------------------------------------------------------------------ rate 1/2, K = 5 convolutional code */
/* g1 = 1 + D^3 + D^4, g2 = 1 + D + D^2 + D^4; 4 zero tail bits end in state 0. */
static void conv_encode(const uint8_t *in, unsigned nbits, uint8_t *out)
{
    unsigned s = 0;                              /* bit0 = d1 (newest) .. bit3 = d4 */
    for (unsigned i = 0; i < nbits; ++i) {
        int d = rd(in, i);
        int g1 = d ^ ((s >> 2) & 1) ^ ((s >> 3) & 1);
        int g2 = d ^ (s & 1) ^ ((s >> 1) & 1) ^ ((s >> 3) & 1);
        wr(out, 2 * i, g1);
        wr(out, 2 * i + 1, g2);
        s = ((s << 1) | (unsigned)d) & 0xF;
    }
}

#define CONV_MAX_STEPS 180

/* Hard-decision Viterbi over `steps` dibits (data bits + 4 tail); writes steps - 4 data bits. */
static void conv_decode(const uint8_t *dibits, unsigned steps, uint8_t *out)
{
    static uint8_t prev[CONV_MAX_STEPS][16];     /* predecessor state; the input bit is the new state's bit 0 */
    unsigned m[16], nm[16];
    for (int s = 0; s < 16; ++s) {
        m[s] = s ? 1000u : 0u;
    }
    for (unsigned t = 0; t < steps; ++t) {
        int r1 = dibits[2 * t], r2 = dibits[2 * t + 1];
        for (int s = 0; s < 16; ++s) {
            nm[s] = ~0u;
        }
        for (unsigned s = 0; s < 16; ++s) {
            for (int d = 0; d < 2; ++d) {
                int g1 = d ^ ((s >> 2) & 1) ^ ((s >> 3) & 1);
                int g2 = d ^ (s & 1) ^ ((s >> 1) & 1) ^ ((s >> 3) & 1);
                unsigned ns = ((s << 1) | (unsigned)d) & 0xF;
                unsigned cost = m[s] + (unsigned)((g1 != r1) + (g2 != r2));
                if (cost < nm[ns]) {
                    nm[ns] = cost;
                    prev[t][ns] = (uint8_t)s;
                }
            }
        }
        memcpy(m, nm, sizeof(m));
    }
    unsigned s = 0;
    unsigned ndata = steps - 4;
    for (unsigned t = steps; t-- > 0;) {
        if (t < ndata) {
            wr(out, t, (int)(s & 1));
        }
        s = prev[t][s];
    }
}

/* Interleaver of the FICH and of the DCH: dibit i goes to bit (i % rows) * 40 + (i / rows) * 2. */
static unsigned il_dibit(unsigned i, unsigned rows)
{
    return (i % rows) * 40u + (i / rows) * 2u;
}

/* data (nbytes, last two = CRC slot) -> whitening (first `whiten` bytes), CRC, convolution, interleave. */
static void fec_encode(const uint8_t *data, unsigned nbytes, unsigned whiten, unsigned rows, uint8_t *out)
{
    uint8_t buf[24] = { 0 };
    memcpy(buf, data, nbytes - 2);
    for (unsigned i = 0; i < whiten; ++i) {
        buf[i] ^= WHITEN[i];
    }
    crc_add(buf, nbytes);
    unsigned steps = nbytes * 8 + 4;             /* data + CRC + 4 tail bits (buf[nbytes] is zero) */
    uint8_t conv[48] = { 0 };
    conv_encode(buf, steps, conv);
    for (unsigned i = 0; i < steps; ++i) {
        unsigned n = il_dibit(i, rows);
        wr(out, n, rd(conv, 2 * i));
        wr(out, n + 1, rd(conv, 2 * i + 1));
    }
}

static bool fec_decode(const uint8_t *in, unsigned nbytes, unsigned whiten, unsigned rows, uint8_t *data)
{
    unsigned steps = nbytes * 8 + 4;
    uint8_t dib[2 * CONV_MAX_STEPS];
    for (unsigned i = 0; i < steps; ++i) {
        unsigned n = il_dibit(i, rows);
        dib[2 * i] = (uint8_t)rd(in, n);
        dib[2 * i + 1] = (uint8_t)rd(in, n + 1);
    }
    uint8_t buf[24] = { 0 };
    conv_decode(dib, steps, buf);
    if (!crc_ok(buf, nbytes)) {
        return false;
    }
    for (unsigned i = 0; i < whiten; ++i) {
        buf[i] ^= WHITEN[i];
    }
    memcpy(data, buf, nbytes - 2);
    return true;
}

/* ------------------------------------------------------------------ FICH */
bool ysf_fich_decode(const uint8_t frame[YSF_FRAME_LEN], ysf_fich_t *f)
{
    const uint8_t *in = frame + 5;
    uint8_t dib[200];
    for (unsigned i = 0; i < 100; ++i) {
        unsigned n = il_dibit(i, 5);             /* FICH: 100 dibits, 5 rows of 40 bits */
        dib[2 * i] = (uint8_t)rd(in, n);
        dib[2 * i + 1] = (uint8_t)rd(in, n + 1);
    }
    uint8_t g[13] = { 0 };
    conv_decode(dib, 100, g);                    /* 96 bits: four Golay(24,12) words */
    uint32_t b[4];
    for (int k = 0; k < 4; ++k) {
        uint32_t c = ((uint32_t)g[3 * k] << 16) | ((uint32_t)g[3 * k + 1] << 8) | g[3 * k + 2];
        if (!ysf_golay24_decode(c, &b[k])) {
            return false;
        }
    }
    uint8_t x[6];
    x[0] = (uint8_t)(b[0] >> 4);
    x[1] = (uint8_t)(((b[0] << 4) & 0xF0) | ((b[1] >> 8) & 0x0F));
    x[2] = (uint8_t)b[1];
    x[3] = (uint8_t)(b[2] >> 4);
    x[4] = (uint8_t)(((b[2] << 4) & 0xF0) | ((b[3] >> 8) & 0x0F));
    x[5] = (uint8_t)b[3];
    if (!crc_ok(x, 6)) {
        return false;
    }
    f->fi = (x[0] >> 6) & 3;
    f->cs = (x[0] >> 4) & 3;
    f->cm = (x[0] >> 2) & 3;
    f->bn = x[0] & 3;
    f->bt = (x[1] >> 6) & 3;
    f->fn = (x[1] >> 3) & 7;
    f->ft = x[1] & 7;
    f->dev = (x[2] & 0x40) != 0;
    f->mr = (x[2] >> 3) & 7;
    f->voip = (x[2] & 0x04) != 0;
    f->dt = x[2] & 3;
    f->sql = (x[3] & 0x80) != 0;
    f->sq = x[3] & 0x7F;
    return true;
}

void ysf_fich_encode(const ysf_fich_t *f, uint8_t frame[YSF_FRAME_LEN])
{
    uint8_t x[6];
    x[0] = (uint8_t)((f->fi & 3) << 6 | (f->cs & 3) << 4 | (f->cm & 3) << 2 | (f->bn & 3));
    x[1] = (uint8_t)((f->bt & 3) << 6 | (f->fn & 7) << 3 | (f->ft & 7));
    x[2] = (uint8_t)((f->dev ? 0x40 : 0) | (f->mr & 7) << 3 | (f->voip ? 0x04 : 0) | (f->dt & 3));
    x[3] = (uint8_t)((f->sql ? 0x80 : 0) | (f->sq & 0x7F));
    crc_add(x, 6);
    uint32_t b[4];
    b[0] = ((uint32_t)x[0] << 4) | (x[1] >> 4);
    b[1] = ((uint32_t)(x[1] & 0x0F) << 8) | x[2];
    b[2] = ((uint32_t)x[3] << 4) | (x[4] >> 4);
    b[3] = ((uint32_t)(x[4] & 0x0F) << 8) | x[5];
    uint8_t g[13] = { 0 };
    for (int k = 0; k < 4; ++k) {
        uint32_t c = ysf_golay24_encode(b[k]);
        g[3 * k] = (uint8_t)(c >> 16);
        g[3 * k + 1] = (uint8_t)(c >> 8);
        g[3 * k + 2] = (uint8_t)c;
    }
    uint8_t conv[25];
    conv_encode(g, 100, conv);
    uint8_t *out = frame + 5;
    for (unsigned i = 0; i < 100; ++i) {
        unsigned n = il_dibit(i, 5);
        wr(out, n, rd(conv, 2 * i));
        wr(out, n + 1, rd(conv, 2 * i + 1));
    }
}

/* ------------------------------------------------------------------ VCH (V/D mode 2) */
static unsigned il_vch(unsigned i)               /* bit interleaver 26 x 4 */
{
    return (i % 26u) * 4u + i / 26u;
}

void ysf_vch_pack(const ysf_ambe_t *a, uint8_t vch[13])
{
    uint8_t v[13] = { 0 };
    for (unsigned i = 0; i < 27; ++i) {
        int b = rd(a->b, i);
        wr(v, 3 * i, b);
        wr(v, 3 * i + 1, b);
        wr(v, 3 * i + 2, b);
    }
    for (unsigned i = 0; i < 22; ++i) {
        wr(v, 81 + i, rd(a->b, 27 + i));
    }
    /* bit 103: padding, 0 */
    for (int i = 0; i < 13; ++i) {
        v[i] ^= WHITEN[i];
    }
    memset(vch, 0, 13);
    for (unsigned i = 0; i < 104; ++i) {
        wr(vch, il_vch(i), rd(v, i));
    }
}

unsigned ysf_vch_unpack(const uint8_t vch[13], ysf_ambe_t *a)
{
    uint8_t v[13] = { 0 };
    for (unsigned i = 0; i < 104; ++i) {
        wr(v, i, rd(vch, il_vch(i)));
    }
    for (int i = 0; i < 13; ++i) {
        v[i] ^= WHITEN[i];
    }
    memset(a->b, 0, sizeof(a->b));
    unsigned errs = 0;
    for (unsigned i = 0; i < 27; ++i) {
        int s = rd(v, 3 * i) + rd(v, 3 * i + 1) + rd(v, 3 * i + 2);
        if (s == 1 || s == 2) {
            ++errs;
        }
        wr(a->b, i, s >= 2);
    }
    for (unsigned i = 0; i < 22; ++i) {
        wr(a->b, 27 + i, rd(v, 81 + i));
    }
    return errs;
}

/* ------------------------------------------------------------------ VCH (voice full rate, "VW") */
/* 144 bits of IMBE 7200x4400 per 18-byte block, the same FEC and scrambling as P25 (MMDVMHost AMBEFEC.cpp):
 * c0..c3 Golay(23,12), c4..c6 Hamming(15,11), c7 7 bits; c1..c6 scrambled by a sequence seeded from c0. */
static const uint8_t VW_INTERLEAVE[144] = {
    0,  7,  12, 19, 24, 31, 36, 43, 48, 55, 60, 67, 72, 79, 84, 91,  96,  103, 108, 115, 120, 127, 132, 139,
    1,  6,  13, 18, 25, 30, 37, 42, 49, 54, 61, 66, 73, 78, 85, 90,  97,  102, 109, 114, 121, 126, 133, 138,
    2,  9,  14, 21, 26, 33, 38, 45, 50, 57, 62, 69, 74, 81, 86, 93,  98,  105, 110, 117, 122, 129, 134, 141,
    3,  8,  15, 20, 27, 32, 39, 44, 51, 56, 63, 68, 75, 80, 87, 92,  99,  104, 111, 116, 123, 128, 135, 140,
    4,  11, 16, 23, 28, 35, 40, 47, 52, 59, 64, 71, 76, 83, 88, 95,  100, 107, 112, 119, 124, 131, 136, 143,
    5,  10, 17, 22, 29, 34, 41, 46, 53, 58, 65, 70, 77, 82, 89, 94,  101, 106, 113, 118, 125, 130, 137, 142
};

unsigned ysf_vw_interleave(unsigned i)
{
    return i < 144 ? VW_INTERLEAVE[i] : 0;
}

void ysf_vw_unpack(const uint8_t block[18], ysf_imbe_t *f)
{
    uint8_t b[144];
    for (unsigned i = 0; i < 144; ++i) {
        b[i] = (uint8_t)rd(block, VW_INTERLEAVE[i]);
    }
    memset(f->fr, 0, sizeof(f->fr));
    for (int c = 0; c < 4; ++c) {
        for (int k = 0; k < 23; ++k) {
            f->fr[c][22 - k] = (char)b[23 * c + k];
        }
    }
    for (int c = 0; c < 3; ++c) {
        for (int k = 0; k < 15; ++k) {
            f->fr[4 + c][14 - k] = (char)b[92 + 15 * c + k];
        }
    }
    for (int k = 0; k < 7; ++k) {
        f->fr[7][6 - k] = (char)b[137 + k];
    }
}

/* ------------------------------------------------------------------ packets */
static void put_call(uint8_t *dst, const char *s)
{
    memset(dst, ' ', YSF_CALL_LEN);
    for (int i = 0; i < YSF_CALL_LEN && s && s[i]; ++i) {
        dst[i] = (uint8_t)s[i];
    }
}

static void get_call(char *dst, const uint8_t *src)
{
    int n = YSF_CALL_LEN;
    memcpy(dst, src, YSF_CALL_LEN);
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == 0)) {
        --n;
    }
    dst[n] = 0;
    for (int i = 0; i < n; ++i) {
        if ((unsigned char)dst[i] < 0x20 || (unsigned char)dst[i] > 0x7E) {
            dst[i] = '?';
        }
    }
}

size_t ysf_poll(const char *callsign, uint8_t out[YSF_POLL_LEN])
{
    memcpy(out, "YSFP", 4);
    put_call(out + 4, callsign);
    return YSF_POLL_LEN;
}

size_t ysf_unlink(const char *callsign, uint8_t out[YSF_POLL_LEN])
{
    memcpy(out, "YSFU", 4);
    put_call(out + 4, callsign);
    return YSF_POLL_LEN;
}

static void net_header(const ysf_tx_cfg_t *c, uint8_t out[YSF_PKT_LEN], uint8_t counter_byte)
{
    memset(out, 0, YSF_PKT_LEN);
    memcpy(out, "YSFD", 4);
    put_call(out + 4, c->gateway);
    put_call(out + 14, c->source);
    put_call(out + 24, c->dest[0] ? c->dest : "ALL");
    out[34] = counter_byte;
    memcpy(out + 35, SYNC, 5);
}

/* FICH of our DN transmission: as MMDVM_CM DMR2YSF and a radio in DN: CS 2, CM 0 (group CQ), FT 6
 * (communication frames FN 0..6), MR 0, DT 2 (V/D mode 2). */
static void our_fich(const ysf_tx_cfg_t *c, uint8_t fi, uint8_t fn, uint8_t *frame)
{
    ysf_fich_t f;
    memset(&f, 0, sizeof(f));
    f.fi = fi;
    f.cs = 2;
    f.fn = fn;
    f.ft = 6;
    f.dt = YSF_DT_VD2;
    f.sq = (uint8_t)(c->dgid % 100);
    ysf_fich_encode(&f, frame);
}

static void radio_id(const ysf_tx_cfg_t *c, char pad, uint8_t out[10])
{
    memset(out, pad, 5);
    for (int i = 0; i < 5; ++i) {
        out[5 + i] = (uint8_t)(c->radio_id[0] ? (c->radio_id[i] ? c->radio_id[i] : ' ') : '*');
    }
}

/* Header and terminator: CSD1 (destination, source) and CSD2 (downlink, uplink) in the full-rate data layout,
 * 9 + 9 bytes of each 18-byte block. */
static void csd_frame(const ysf_tx_cfg_t *c, uint8_t fi, uint8_t *frame)
{
    our_fich(c, fi, 0, frame);
    uint8_t csd1[22], csd2[22];
    radio_id(c, '*', csd1);                     /* destination: the radio ID, as Yaesu radios send it */
    put_call(csd1 + 10, c->source);
    memset(csd2, ' ', 20);
    uint8_t a[45] = { 0 }, b[45] = { 0 };
    fec_encode(csd1, 22, 20, 9, a);
    fec_encode(csd2, 22, 20, 9, b);
    uint8_t *pl = frame + 30;
    for (int i = 0; i < 5; ++i) {
        memcpy(pl + 18 * i, a + 9 * i, 9);
        memcpy(pl + 18 * i + 9, b + 9 * i, 9);
    }
}

void ysf_tx_header(const ysf_tx_cfg_t *c, uint8_t out[YSF_PKT_LEN])
{
    net_header(c, out, 0);
    csd_frame(c, YSF_FI_HEADER, out + 35);
}

void ysf_tx_terminator(const ysf_tx_cfg_t *c, unsigned frame_no, uint8_t out[YSF_PKT_LEN])
{
    net_header(c, out, (uint8_t)((((frame_no + 1) & 0x7F) << 1) | 1));
    csd_frame(c, YSF_FI_TERMINATOR, out + 35);
}

void ysf_tx_voice(const ysf_tx_cfg_t *c, unsigned frame_no, const ysf_ambe_t ambe[YSF_VCH_PER_FRAME],
                  uint8_t out[YSF_PKT_LEN])
{
    uint8_t fn = (uint8_t)(frame_no % 7);
    net_header(c, out, (uint8_t)(((frame_no + 1) & 0x7F) << 1));
    uint8_t *frame = out + 35;
    our_fich(c, YSF_FI_COMM, fn, frame);
    /* DCH, 10 bytes by FN: destination, source, downlink, uplink, remarks 1/2, remarks 3/4 (radio ID), DT1 */
    uint8_t d[12];
    memset(d, ' ', 10);
    switch (fn) {
    case 0:
        radio_id(c, '*', d);
        break;
    case 1:
        put_call(d, c->source);
        break;
    case 5:
        radio_id(c, ' ', d);
        break;
    case 6: {
        static const uint8_t DT1[10] = { 1, 34, 97, 95, 43, 3, 17, 0, 0, 0 };   /* MMDVM_CM's default */
        memcpy(d, DT1, 10);
        break;
    }
    default:
        break;
    }
    uint8_t dch[25] = { 0 };
    fec_encode(d, 12, 10, 5, dch);
    uint8_t *pl = frame + 30;
    for (int i = 0; i < 5; ++i) {
        memcpy(pl + 18 * i, dch + 5 * i, 5);
        ysf_vch_pack(&ambe[i], pl + 18 * i + 5);
    }
}

ysf_pkt_t ysf_parse(const uint8_t *p, size_t n)
{
    ysf_pkt_t k;
    memset(&k, 0, sizeof(k));
    if (n >= 4 && memcmp(p, "YSFP", 4) == 0) {
        k.kind = YP_POLL;
        if (n >= 14) {
            get_call(k.gateway, p + 4);
        }
        return k;
    }
    if (n < YSF_PKT_LEN || memcmp(p, "YSFD", 4) != 0) {
        return k;
    }
    k.kind = YP_DATA;
    get_call(k.gateway, p + 4);
    get_call(k.source, p + 14);
    get_call(k.dest, p + 24);
    k.counter = (uint8_t)(p[34] >> 1);
    k.end = (p[34] & 1) != 0;
    const uint8_t *frame = p + 35;
    k.fich_ok = ysf_fich_decode(frame, &k.fich);
    if (!k.fich_ok) {
        return k;
    }
    const uint8_t *pl = frame + 30;
    if (k.fich.fi == YSF_FI_COMM && k.fich.dt == YSF_DT_VD2) {
        k.n_ambe = YSF_VCH_PER_FRAME;
        for (int i = 0; i < YSF_VCH_PER_FRAME; ++i) {
            k.vch_errors += ysf_vch_unpack(pl + 18 * i + 5, &k.ambe[i]);
        }
    } else if (k.fich.fi == YSF_FI_COMM && k.fich.dt == YSF_DT_VOICE_FR) {
        /* The first frame after the header (FN 0, FT 1) holds data in its first 54 bytes and 2 voice blocks. */
        bool odd = k.fich.fn == 0 && k.fich.ft == 1;
        k.n_imbe = odd ? 2 : YSF_VCH_PER_FRAME;
        for (int i = 0; i < k.n_imbe; ++i) {
            ysf_vw_unpack(pl + (odd ? 54 + 18 * i : 18 * i), &k.imbe[i]);
        }
    } else if (k.fich.fi == YSF_FI_HEADER || k.fich.fi == YSF_FI_TERMINATOR) {
        uint8_t a[45], csd1[20];
        for (int i = 0; i < 5; ++i) {
            memcpy(a + 9 * i, pl + 18 * i, 9);
        }
        if (fec_decode(a, 22, 20, 9, csd1)) {
            k.csd_ok = true;
            get_call(k.csd_dest, csd1);
            get_call(k.csd_source, csd1 + 10);
        }
    }
    return k;
}
