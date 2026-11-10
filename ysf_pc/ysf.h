#pragma once
/* Yaesu System Fusion (C4FM) network frames as YSF reflectors (YSFReflector, pYSFReflector) and YSFGateway
 * exchange them on UDP (port 42000 by default), formats as in G4KLX's MMDVMHost / YSFClients and MMDVM_CM:
 *   "YSFP" + 10-byte callsign            poll (every 5 s), the reflector answers with its own YSFP
 *   "YSFU" + 10-byte callsign            unlink
 *   "YSFD" + gateway(10) + source(10) + destination(10) + counter byte + 120-byte air frame   (155 bytes)
 * The air frame: sync (5) + FICH (25) + 5 x { DCH 5 bytes, VCH 13 bytes } in V/D mode 2 ("DN"): each VCH carries
 * one 20 ms AMBE+2 3600x2450 frame (49 bits: the first 27 sent three times, then 22, whitened, interleaved).
 * Pure functions, no sockets. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YSF_PORT          42000
#define YSF_CALL_LEN      10
#define YSF_PKT_LEN       155        /* YSFD */
#define YSF_POLL_LEN      14
#define YSF_FRAME_LEN     120        /* the air frame inside YSFD */
#define YSF_VCH_PER_FRAME 5          /* 5 x 20 ms = one frame every 100 ms */

/* FICH fields */
#define YSF_FI_HEADER     0
#define YSF_FI_COMM       1
#define YSF_FI_TERMINATOR 2
#define YSF_DT_VD1        0          /* V/D mode 1 (half-rate voice + full data) */
#define YSF_DT_DATA_FR    1          /* data full rate (WIRES-X commands, pictures) */
#define YSF_DT_VD2        2          /* V/D mode 2: "DN", AMBE+2 2450 */
#define YSF_DT_VOICE_FR   3          /* voice full rate: "VW", IMBE-like 4400 */

typedef struct {
    uint8_t fi, cs, cm, bn, bt, fn, ft, mr, dt, sq;
    bool voip, dev, sql;
} ysf_fich_t;

/* One AMBE+2 2450 frame: its 49 parameter bits, MSB first (7 bytes, the last 7 bits of byte 6 zero) - the
 * layout of ambe_decode_2450() / ambe_encode_dstar() in 2450 mode. */
typedef struct { uint8_t b[7]; } ysf_ambe_t;

/* One IMBE 7200x4400 frame of the full-rate voice mode ("VW"), de-interleaved but still scrambled and FEC coded:
 * the bit planes c0..c7 that mbe_processImbe7200x4400Frame() / ambe_decode_imbe() take. */
typedef struct { char fr[8][23]; } ysf_imbe_t;

/* ------------------------------------------------------------------ link */
size_t ysf_poll(const char *callsign, uint8_t out[YSF_POLL_LEN]);
size_t ysf_unlink(const char *callsign, uint8_t out[YSF_POLL_LEN]);

/* ------------------------------------------------------------------ transmitting */
typedef struct {
    char gateway[YSF_CALL_LEN + 1];  /* network header: who sends (our callsign) */
    char source[YSF_CALL_LEN + 1];   /* caller shown on the radios, e.g. "JG4VMJ" */
    char dest[YSF_CALL_LEN + 1];     /* "ALL" for a CQ */
    char radio_id[6];                /* 5 characters, "" = "*****" */
    uint8_t dgid;                    /* digital group ID 0..99 (0 = everyone) */
} ysf_tx_cfg_t;

/* The header that opens a transmission, a communication frame with 5 AMBE frames (frame_no counts from 0 after
 * the header: it gives the FN cycle and the network counter), and the terminator. Each writes 155 bytes. */
void ysf_tx_header(const ysf_tx_cfg_t *c, uint8_t out[YSF_PKT_LEN]);
void ysf_tx_voice(const ysf_tx_cfg_t *c, unsigned frame_no, const ysf_ambe_t ambe[YSF_VCH_PER_FRAME],
                  uint8_t out[YSF_PKT_LEN]);
void ysf_tx_terminator(const ysf_tx_cfg_t *c, unsigned frame_no, uint8_t out[YSF_PKT_LEN]);

/* ------------------------------------------------------------------ receiving */
typedef enum { YP_NONE, YP_POLL, YP_DATA } ysf_kind_t;

typedef struct {
    ysf_kind_t kind;
    char gateway[YSF_CALL_LEN + 1], source[YSF_CALL_LEN + 1], dest[YSF_CALL_LEN + 1];  /* trimmed */
    uint8_t counter;                 /* network frame counter (7 bits) */
    bool end;                        /* the network header's end-of-transmission flag */
    bool fich_ok;
    ysf_fich_t fich;
    /* V/D mode 2 communication frame: */
    int n_ambe;                      /* 5, or 0 when this frame carries no DN voice */
    ysf_ambe_t ambe[YSF_VCH_PER_FRAME];
    unsigned vch_errors;             /* corrected triplets in the 5 VCH (0..135) */
    /* Voice full-rate communication frame: 5 IMBE frames, 2 in the odd first frame (FN 0 of FT 1) */
    int n_imbe;                      /* 5, 2, or 0 when this frame carries no VW voice */
    ysf_imbe_t imbe[YSF_VCH_PER_FRAME];
    /* Header / terminator: CSD1 when its CRC checked */
    bool csd_ok;
    char csd_dest[YSF_CALL_LEN + 1], csd_source[YSF_CALL_LEN + 1];
} ysf_pkt_t;

ysf_pkt_t ysf_parse(const uint8_t *p, size_t n);

/* ------------------------------------------------------------------ building blocks (exported for the tests) */
bool ysf_fich_decode(const uint8_t frame[YSF_FRAME_LEN], ysf_fich_t *f);
void ysf_fich_encode(const ysf_fich_t *f, uint8_t frame[YSF_FRAME_LEN]);
/* 49 AMBE bits <-> one 13-byte VCH (whitened, interleaved); unpack returns the corrected triplets. */
void ysf_vch_pack(const ysf_ambe_t *a, uint8_t vch[13]);
unsigned ysf_vch_unpack(const uint8_t vch[13], ysf_ambe_t *a);
/* 18 bytes of a VW voice block -> the IMBE bit planes. ysf_vw_interleave(i) = position of transmitted bit i. */
void ysf_vw_unpack(const uint8_t block[18], ysf_imbe_t *f);
unsigned ysf_vw_interleave(unsigned i);
uint32_t ysf_golay24_encode(uint32_t data12);
bool ysf_golay24_decode(uint32_t code24, uint32_t *data12);
