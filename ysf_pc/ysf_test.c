/* ysf_test: checks of the YSF frame layer (ysf.c) and of the AMBE+2 2450 codec path. Exit code 0 = all passed.
 *  - Golay(24,12) codewords equal MMDVM's ENCODING_TABLE_24128 (first entries), every 1..3-bit error corrected
 *  - VW: IMBE frames built with mbelib's Golay and Hamming unpack and decode bit-exactly; MMDVM_CM's silence frame is quiet
 *  - FICH, DCH, header CSD and VCH: encode -> bit errors -> decode
 *  - the YSF silence VCH of MMDVM_CM decodes to the AMBE+2 silence frame (b0 = 124) */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ysf.h"
#include "ambe_codec.h"
#include <mbelib-neo/mbelib.h>

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); s_fail++; } } while (0)

static void flip(uint8_t *p, unsigned bit)
{
    p[bit >> 3] ^= (uint8_t)(0x80u >> (bit & 7));
}

/* ---- VW test frames: the transmit side of ysf_vw_unpack, built on mbelib's own Golay and Hamming */
extern void mbe_golay2312_encode(const char in12[12], char out23[23]);
extern int mbe_hamming1511(const char *in, char *out);

/* MMDVM_CM's (YSF2P25) unpacked IMBE silence frame, 88 bits */
static const uint8_t IMBE_SILENCE[11] = { 0x04, 0x0C, 0xFD, 0x7B, 0xFB, 0x7D, 0xF2, 0x7B, 0x3D, 0x9E, 0x44 };

static void vw_build(const char d[88], uint8_t block[18])
{
    uint8_t b[144];
    int n = 0;
    unsigned c0 = 0;
    for (int c = 0; c < 4; ++c) {
        char w[23];
        mbe_golay2312_encode(d + 12 * c, w);
        for (int k = 0; k < 23; ++k) {
            b[n++] = (uint8_t)w[22 - k];
        }
    }
    for (int i = 0; i < 12; ++i) {
        c0 = (c0 << 1) | (unsigned)d[i];
    }
    for (int c = 0; c < 3; ++c) {
        char w[15], out[15];
        for (int k = 0; k < 11; ++k) {
            w[14 - k] = d[48 + 11 * c + k];
        }
        for (int par = 0; par < 16; ++par) {        /* the parity that mbelib finds error-free */
            for (int k = 0; k < 4; ++k) {
                w[k] = (char)((par >> k) & 1);
            }
            if (mbe_hamming1511(w, out) == 0) {
                break;
            }
        }
        for (int k = 0; k < 15; ++k) {
            b[n++] = (uint8_t)w[14 - k];
        }
    }
    for (int k = 0; k < 7; ++k) {
        b[n++] = (uint8_t)d[81 + k];
    }
    unsigned p = 16u * c0;
    for (int i = 0; i < 114; ++i) {
        p = (173u * p + 13849u) % 65536u;
        b[23 + i] ^= (uint8_t)(p >= 32768u);
    }
    memset(block, 0, 18);
    for (unsigned i = 0; i < 144; ++i) {
        unsigned at = ysf_vw_interleave(i);
        if (b[i]) {
            block[at >> 3] |= (uint8_t)(0x80u >> (at & 7));
        }
    }
}

static void bytes_to_bits(const uint8_t *in, int n, char *out)
{
    for (int i = 0; i < n; ++i) {
        out[i] = (char)((in[i >> 3] >> (7 - (i & 7))) & 1);
    }
}

/* A VW packet (header, communication or terminator by fi) whose voice blocks are all `block`. */
static void vw_packet(const ysf_tx_cfg_t *c, uint8_t fi, uint8_t fn, uint8_t ft, unsigned no, const uint8_t block[18],
                      uint8_t pk[YSF_PKT_LEN])
{
    if (fi == YSF_FI_HEADER) {
        ysf_tx_header(c, pk);
    } else if (fi == YSF_FI_TERMINATOR) {
        ysf_tx_terminator(c, no, pk);
    } else {
        ysf_ambe_t a[5];
        memset(a, 0, sizeof(a));
        ysf_tx_voice(c, no, a, pk);
        for (int i = 0; i < 5; ++i) {
            memcpy(pk + 35 + 30 + 18 * i, block, 18);
        }
    }
    ysf_fich_t f;
    memset(&f, 0, sizeof(f));
    f.fi = fi;
    f.cs = 2;
    f.fn = fn;
    f.ft = ft;
    f.dt = YSF_DT_VOICE_FR;
    ysf_fich_encode(&f, pk + 35);
}

int main(void)
{
    srand(12345);

    /* Golay(24,12) */
    static const uint32_t T24128[10] = { 0x000000, 0x0018EB, 0x00293E, 0x0031D5, 0x004A97,
                                         0x00527C, 0x0063A9, 0x007B42, 0x008DC6, 0x00952D };
    for (uint32_t d = 0; d < 10; ++d) {
        CHECK(ysf_golay24_encode(d) == T24128[d], "golay24(%u) = %06X, MMDVM %06X", d, ysf_golay24_encode(d), T24128[d]);
    }
    for (int t = 0; t < 3000; ++t) {
        uint32_t d = (uint32_t)rand() & 0xFFF, c = ysf_golay24_encode(d), out;
        int ne = t % 4;
        for (int e = 0; e < ne; ++e) {
            c ^= 1u << (1 + rand() % 23);            /* errors in the (23,12) part */
        }
        bool ok = ysf_golay24_decode(c, &out);
        CHECK(ok && out == d, "golay24 decode with %d errors (bits may coincide)", ne);
        if (s_fail > 20) break;
    }

    /* FICH */
    for (int t = 0; t < 400; ++t) {
        ysf_fich_t f, g;
        memset(&f, 0, sizeof(f));
        f.fi = rand() & 3; f.cs = rand() & 3; f.cm = rand() & 3; f.bn = rand() & 3; f.bt = rand() & 3;
        f.fn = rand() & 7; f.ft = rand() & 7; f.mr = rand() & 7; f.dt = rand() & 3; f.sq = rand() & 0x7F;
        f.voip = rand() & 1; f.dev = rand() & 1; f.sql = rand() & 1;
        uint8_t fr[YSF_FRAME_LEN];
        memset(fr, 0xA5, sizeof(fr));
        ysf_fich_encode(&f, fr);
        bool outside = false;
        for (int i = 0; i < YSF_FRAME_LEN; ++i) {
            outside |= (i < 5 || i >= 30) && fr[i] != 0xA5;
        }
        CHECK(!outside, "FICH encode wrote outside bytes 5..29");
        for (int e = 0; e < t % 5; ++e) {
            flip(fr + 5, (unsigned)(rand() % 200));
        }
        bool ok = ysf_fich_decode(fr, &g);
        CHECK(ok && g.fi == f.fi && g.cs == f.cs && g.cm == f.cm && g.bn == f.bn && g.bt == f.bt && g.fn == f.fn &&
                  g.ft == f.ft && g.mr == f.mr && g.dt == f.dt && g.sq == f.sq && g.voip == f.voip &&
                  g.dev == f.dev && g.sql == f.sql,
              "FICH round trip with %d bit errors", t % 5);
    }

    /* Communication frames: DCH-carried FICH, VCH with one bad copy per triplet, network header */
    ysf_tx_cfg_t c;
    memset(&c, 0, sizeof(c));
    strcpy(c.gateway, "JG4VMJ");
    strcpy(c.source, "JG4VMJ");
    strcpy(c.dest, "ALL");
    c.dgid = 0;
    for (unsigned fno = 0; fno < 20; ++fno) {
        ysf_ambe_t a[5];
        for (int i = 0; i < 5; ++i) {
            for (int j = 0; j < 7; ++j) {
                a[i].b[j] = (uint8_t)rand();
            }
            a[i].b[6] &= 0x80;
        }
        uint8_t pk[YSF_PKT_LEN];
        ysf_tx_voice(&c, fno, a, pk);
        ysf_pkt_t k = ysf_parse(pk, sizeof(pk));
        CHECK(k.kind == YP_DATA && k.fich_ok && k.fich.fi == YSF_FI_COMM && k.fich.dt == YSF_DT_VD2 &&
                  k.fich.fn == fno % 7 && k.fich.ft == 6 && k.n_ambe == 5 && k.vch_errors == 0,
              "comm frame %u", fno);
        CHECK(!strcmp(k.source, "JG4VMJ") && !strcmp(k.dest, "ALL") && k.counter == ((fno + 1) & 0x7F) && !k.end,
              "network header %u", fno);
        for (int i = 0; i < 5; ++i) {
            CHECK(memcmp(k.ambe[i].b, a[i].b, 7) == 0, "AMBE %u/%d clean", fno, i);
        }
        /* one wrong copy in every triplet of every VCH: the vote must restore all 49 bits */
        uint8_t bad[YSF_PKT_LEN];
        memcpy(bad, pk, sizeof(bad));
        for (int i = 0; i < 5; ++i) {
            uint8_t *vch = bad + 35 + 30 + 18 * i + 5;
            for (unsigned tr = 0; tr < 27; ++tr) {
                unsigned bit = 3 * tr + (unsigned)(rand() % 3);   /* position before interleaving */
                flip(vch, (bit % 26u) * 4u + bit / 26u);
            }
        }
        k = ysf_parse(bad, sizeof(bad));
        CHECK(k.vch_errors == 135, "corrected triplets %u (135 expected)", k.vch_errors);
        for (int i = 0; i < 5; ++i) {
            CHECK(memcmp(k.ambe[i].b, a[i].b, 7) == 0, "AMBE %u/%d after the vote", fno, i);
        }
    }

    /* Header / terminator: CSD1 survives bit errors */
    {
        uint8_t pk[YSF_PKT_LEN];
        ysf_tx_header(&c, pk);
        for (int e = 0; e < 6; ++e) {
            flip(pk + 35 + 30, (unsigned)(rand() % 720));
        }
        ysf_pkt_t k = ysf_parse(pk, sizeof(pk));
        CHECK(k.fich_ok && k.fich.fi == YSF_FI_HEADER && k.csd_ok && !strcmp(k.csd_source, "JG4VMJ") &&
                  !strcmp(k.csd_dest, "**********") && k.counter == 0,
              "header");
        ysf_tx_terminator(&c, 41, pk);
        k = ysf_parse(pk, sizeof(pk));
        CHECK(k.fich_ok && k.fich.fi == YSF_FI_TERMINATOR && k.csd_ok && k.end && k.counter == 42, "terminator");
    }

    /* Poll */
    {
        uint8_t p[YSF_POLL_LEN];
        ysf_poll("JG4VMJ", p);
        CHECK(!memcmp(p, "YSFPJG4VMJ    ", 14), "poll");
        ysf_pkt_t k = ysf_parse(p, sizeof(p));
        CHECK(k.kind == YP_POLL && !strcmp(k.gateway, "JG4VMJ"), "poll parse");
    }

    /* MMDVM_CM's YSF silence VCH -> the AMBE+2 silence frame, and our own silence frame -> the same bits */
    {
        static const uint8_t YSF_SILENCE[13] = { 0x7B, 0xB2, 0x8E, 0x43, 0x36, 0xE4, 0xA2,
                                                 0x39, 0x78, 0x49, 0x33, 0x68, 0x33 };
        ysf_ambe_t a;
        unsigned err = ysf_vch_unpack(YSF_SILENCE, &a);
        CHECK(err == 0 && memcmp(a.b, ambe_codec_silence(), 7) == 0, "YSF silence VCH = ambe_codec_silence()");
        uint8_t vch[13];
        ysf_vch_pack(&a, vch);
        CHECK(memcmp(vch, YSF_SILENCE, 13) == 0, "packing the silence frame gives MMDVM_CM's VCH");
        char d[49];
        for (int i = 0; i < 49; ++i) {
            d[i] = (char)((a.b[i >> 3] >> (7 - (i & 7))) & 1);
        }
        CHECK(mbe_classifyAmbe2450Frame(d) == MBE_AMBE2450_FRAME_SILENCE, "silence classified");
    }

    /* VW (IMBE 7200x4400): the interleaver is a permutation; FEC, scrambling and plane layout agree with mbelib */
    {
        bool seen[144] = { false };
        for (unsigned i = 0; i < 144; ++i) {
            seen[ysf_vw_interleave(i)] = true;
        }
        for (unsigned i = 0; i < 144; ++i) {
            CHECK(seen[i], "VW interleaver misses bit %u", i);
        }
        for (int t = 0; t < 300; ++t) {
            char d[88], out[88];
            for (int i = 0; i < 88; ++i) {
                d[i] = (char)(rand() & 1);
            }
            uint8_t block[18];
            vw_build(d, block);
            ysf_imbe_t f;
            ysf_vw_unpack(block, &f);
            mbe_process_result r;
            memset(&r, 0, sizeof(r));
            int rc = mbe_decodeImbe7200x4400Frame((const char (*)[23])f.fr, out, &r);
            CHECK(rc >= 0 && r.total_errors == 0 && memcmp(d, out, 88) == 0, "VW clean frame %d (rc %d, errors %d)", t, rc,
                  r.total_errors);
            /* one error in a Golay section after c0 and one in a Hamming section: corrected */
            f.fr[1][rand() % 23] ^= 1;
            f.fr[4][rand() % 15] ^= 1;
            memset(&r, 0, sizeof(r));
            mbe_decodeImbe7200x4400Frame((const char (*)[23])f.fr, out, &r);
            CHECK(memcmp(d, out, 88) == 0, "VW frame %d after 2 bit errors", t);
        }

        /* Packets: 5 voice blocks normally, the blocks at 54 and 72 in the odd first frame */
        char d[88];
        bytes_to_bits(IMBE_SILENCE, 88, d);
        uint8_t block[18], pk[YSF_PKT_LEN];
        vw_build(d, block);
        vw_packet(&c, YSF_FI_COMM, 3, 7, 5, block, pk);
        ysf_pkt_t k = ysf_parse(pk, sizeof(pk));
        CHECK(k.fich_ok && k.fich.dt == YSF_DT_VOICE_FR && k.n_imbe == 5 && k.n_ambe == 0, "VW frame: %d blocks", k.n_imbe);
        vw_packet(&c, YSF_FI_COMM, 0, 1, 0, block, pk);
        memset(pk + 35 + 30, 0, 54);                 /* the data part must not be taken for voice */
        k = ysf_parse(pk, sizeof(pk));
        CHECK(k.n_imbe == 2, "odd first VW frame: %d blocks", k.n_imbe);

        /* The silence frame through the whole decoder: quiet, no errors */
        ambe_codec_init();
        ambe_codec_reset();
        double e = 0;
        int errs = 0, total = 0;
        for (int i = 0; i < 25; ++i) {
            int16_t pcm[160];
            CHECK(ambe_decode_imbe(k.imbe[0].fr, pcm, &errs), "IMBE decode");
            total += errs;
            if (i >= 5) {
                for (int s = 0; s < 160; ++s) {
                    e += (double)pcm[s] * pcm[s];
                }
            }
        }
        double rms = sqrt(e / (20.0 * 160.0));
        printf("IMBE silence: rms %.1f of 32768, %d corrected bits\n", rms, total);
        CHECK(total == 0 && rms < 330.0, "IMBE silence too loud (rms %.1f) or errors (%d)", rms, total);
    }

    printf("%s (%d failed)\n", s_fail ? "FAILED" : "all checks passed", s_fail);
    return s_fail ? 1 : 0;
}
