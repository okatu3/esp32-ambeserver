/* DV3000 (AMBE-3000R) packet protocol for D-STAR: audio packets are encoded, AMBE packets decoded, by an
 * mbelib-neo 2.6.8 (ambe_codec.c). In front of the encoder: the gain the host sets with PKT_GAIN, then VERSION
 * 1's audio processing (audio_pre.c). VERSION DX: every value of both is tunable with the private command F2. */
#include "dv3000_protocol.h"

#include <math.h>
#include <string.h>
#include "ambe_codec.h"
#include "audio_pre.h"
#include "dv3000_log.h"

#define START_BYTE        0x61
#define TYPE_CONTROL      0x00
#define TYPE_AMBE         0x01
#define TYPE_AUDIO        0x02

#define CTRL_RATET        0x09
#define CTRL_RATEP        0x0A
#define CTRL_GAIN         0x4B   /* PKT_GAIN: int8 input gain, int8 output gain, in dB (BlueDV sends 4B 05 05) */
#define CTRL_PRODID       0x30
#define CTRL_VERSTRING    0x31
#define CTRL_RESET        0x33   /* PKT_RESET        */
#define CTRL_RESETSOFTCFG 0x34   /* PKT_RESETSOFTCFG (what AMBETools sends with -r) */
#define CTRL_GETCFG       0x36   /* PKT_GETCFG (BlueDV sends it every 5 s as a keepalive) */
#define CTRL_READCFG      0x37   /* PKT_READCFG (BlueDV sends it once after a transmission) */
#define CTRL_READY        0x39
#define CTRL_DBG_PARAM    0xF2   /* private: F2 <id> <int16 value, big endian> sets one tuning value, answer F2 00 */

/* Pauses (the gate closed), F2 ids 11 and 32: 0 / 0 = the zeros are encoded as they are (VERSION 2); 32 = 1 the
 * pause frame of a real AMBE-3000 (b0 120, soft noise); 11 = 1 the standard D-STAR silence frame. */
static bool s_pause_chip;
static bool s_pause_silence;

#define DSTAR_BLOCK       9
#define AUDIO_SAMPLES     160
#define AUDIO_BYTES       320
#define MAX_PACKET        400
#define LENGTH_MASK       0x0F

/* RATEP payload (after the command byte) that selects D-STAR 2400+1200 FEC. */
static const uint8_t DSTAR_FEC_RATEP[12] = {
    0x01, 0x30, 0x07, 0x63, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48
};

/* Standard D-STAR "null" AMBE frame; returned if encoding fails so the host never stalls. */
static const uint8_t DSTAR_SILENCE[DSTAR_BLOCK] = {
    0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8
};

static dv3000_tx_fn s_tx;
static float s_in_gain = 1.0f, s_out_gain = 1.0f;   /* linear, set by PKT_GAIN */

static float db_to_lin(int8_t db)
{
    if (db < -90) db = -90;
    if (db > 90) db = 90;
    return powf(10.0f, (float)db / 20.0f);
}

static int16_t scale_sample(int16_t v, float g)
{
    float f = (float)v * g;
    if (f > 32767.0f) return 32767;
    if (f < -32768.0f) return -32768;
    return (int16_t)f;
}
static uint8_t s_packet[MAX_PACKET];
static size_t  s_packet_len;
static uint8_t s_txbuf[MAX_PACKET];

static void tx(size_t len)
{
    if (s_tx && !s_tx(s_txbuf, len)) {
        DV_LOGE("TX failed (%u bytes dropped)", (unsigned)len);
    }
}

static void send_control(uint8_t command, const uint8_t *payload, size_t payload_len)
{
    size_t n = 1 + payload_len;
    if (n > 255) {
        return;
    }
    s_txbuf[0] = START_BYTE;
    s_txbuf[1] = (uint8_t)(n >> 8);
    s_txbuf[2] = (uint8_t)(n & 0xff);
    s_txbuf[3] = TYPE_CONTROL;
    s_txbuf[4] = command;
    if (payload_len) {
        memcpy(&s_txbuf[5], payload, payload_len);
    }
    tx(4 + n);
}

static void send_audio(const int16_t pcm[AUDIO_SAMPLES])
{
    s_txbuf[0] = START_BYTE;
    s_txbuf[1] = 0x01;
    s_txbuf[2] = 0x42;               /* 322 = 2 + 320 */
    s_txbuf[3] = TYPE_AUDIO;
    s_txbuf[4] = 0x00;
    s_txbuf[5] = 0xA0;               /* 160 samples */
    for (int i = 0; i < AUDIO_SAMPLES; ++i) {
        uint16_t v = (uint16_t)pcm[i];
        s_txbuf[6 + i * 2] = (uint8_t)(v >> 8);
        s_txbuf[7 + i * 2] = (uint8_t)(v & 0xff);
    }
    tx(6 + AUDIO_BYTES);
}

static void send_ambe(const uint8_t ambe[DSTAR_BLOCK])
{
    s_txbuf[0] = START_BYTE;
    s_txbuf[1] = 0x00;
    s_txbuf[2] = 0x0B;               /* 2 + 9 */
    s_txbuf[3] = TYPE_AMBE;
    s_txbuf[4] = 0x01;
    s_txbuf[5] = 0x48;               /* 72 bits */
    memcpy(&s_txbuf[6], ambe, DSTAR_BLOCK);
    tx(6 + DSTAR_BLOCK);
}

static void handle_control(const uint8_t *p, size_t n)
{
    if (n < 1) {
        return;
    }

    switch (p[0]) {
    case CTRL_PRODID: {
        static const uint8_t id[] = "AMBE3000R";           /* incl. NUL, like the chip */
        send_control(CTRL_PRODID, id, sizeof(id));
        break;
    }
    case CTRL_VERSTRING: {
        static const uint8_t ver[] = "ESP32 AMBE3000 compatible 2.0";
        send_control(CTRL_VERSTRING, ver, sizeof(ver));
        break;
    }
    case CTRL_GAIN:
        if (n == 3) {
            s_in_gain = db_to_lin((int8_t)p[1]);
            s_out_gain = db_to_lin((int8_t)p[2]);
            static const uint8_t ok = 0x00;
            send_control(CTRL_GAIN, &ok, 1);
            DV_LOGI("gain: input %d dB, output %d dB", (int8_t)p[1], (int8_t)p[2]);
        }
        break;

    case CTRL_DBG_PARAM:
        /* ids: audio_pre.h (audio processing), ambe_codec.h (encoder), 11 and 32 here; the values stay until
         * changed (a reset keeps them), unknown ids are ignored */
        if (n == 4) {
            int v = (int16_t)(((uint16_t)p[2] << 8) | p[3]);
            if (p[1] == 11) {
                s_pause_silence = v != 0;
            } else if (p[1] == 32) {
                s_pause_chip = v != 0;
            } else if (!audio_pre_set(p[1], v) && !ambe_codec_tune(p[1], v)) {
                DV_LOGW("F2: unknown id %u", (unsigned)p[1]);
            }
            static const uint8_t ok = 0x00;
            send_control(CTRL_DBG_PARAM, &ok, 1);
        }
        break;

    case CTRL_RESET:
    case CTRL_RESETSOFTCFG:
        s_in_gain = s_out_gain = 1.0f;
        audio_pre_reset();
        ambe_codec_reset();
        send_control(CTRL_READY, NULL, 0);
        break;

    case CTRL_RATEP:
        /* Real chip answers 61 00 02 00 0A 00 (status 0 = OK). */
        if (n - 1 == sizeof(DSTAR_FEC_RATEP) &&
            memcmp(p + 1, DSTAR_FEC_RATEP, sizeof(DSTAR_FEC_RATEP)) == 0) {
            static const uint8_t ok = 0x00;
            send_control(CTRL_RATEP, &ok, 1);
        } else {
            /* Unsupported mode (DMR/P25/NXDN...): stay silent instead of lying. */
            DV_LOGW("RATEP for unsupported mode ignored");
        }
        break;

    case CTRL_GETCFG:
    case CTRL_READCFG: {
        /* Answer 61 00 04 00 <36|37> cfg0 cfg1 cfg2; the real chip returns its power-up config,
           whose values for a DV3000 are not known, so report zeros. */
        static const uint8_t cfg[3] = { 0x00, 0x00, 0x00 };
        send_control(p[0], cfg, sizeof(cfg));
        break;
    }

    case CTRL_RATET:
        DV_LOGW("RATET (no-FEC / DMR / ...) not supported; use AMBETools -f 1");
        break;

    default:
        DV_LOGW("Unknown control 0x%02X", p[0]);
        break;
    }
}

/* Encoding time (PCM -> AMBE), shown by the console 'status' command. */
#ifdef ESP_PLATFORM
#include "esp_timer.h"
#define NOW_US() esp_timer_get_time()
#else
#define NOW_US() 0
#endif
static struct { int64_t sum; int32_t max; uint32_t n; } s_pt;

void dv3000_get_proc_stats(uint32_t *frames, uint32_t *avg_us, uint32_t *max_us)
{
    *frames = s_pt.n;
    *avg_us = (uint32_t)(s_pt.sum / (s_pt.n ? s_pt.n : 1));
    *max_us = (uint32_t)s_pt.max;
    memset(&s_pt, 0, sizeof(s_pt));
}

static void handle_audio(const uint8_t *p, size_t n)
{
    if (n != 2 + AUDIO_BYTES || p[0] != 0x00 || p[1] != 0xA0) {
        DV_LOGW("Bad AUDIO packet length=%u", (unsigned)n);
        return;
    }
    int64_t t0 = NOW_US();

    int16_t pcm[AUDIO_SAMPLES];
    for (int i = 0; i < AUDIO_SAMPLES; ++i) {
        pcm[i] = scale_sample((int16_t)(((uint16_t)p[2 + i * 2] << 8) | p[3 + i * 2]), s_in_gain);
    }
    bool open = audio_pre_process(pcm);     /* a pause comes out as zeros */

    uint8_t ambe[DSTAR_BLOCK];
    bool ok;
    if (!open && s_pause_silence) {
        ok = ambe_encode_dstar(pcm, ambe);  /* (the encoder follows the gap) */
        memcpy(ambe, ambe_codec_is_2450() ? ambe_codec_silence() : DSTAR_SILENCE, DSTAR_BLOCK);
    } else if (!open && s_pause_chip && !ambe_codec_is_2450()) {
        ok = ambe_encode_pause(pcm, ambe);
    } else {
        ok = ambe_encode_dstar(pcm, ambe);
    }
    if (!ok) {
        memcpy(ambe, ambe_codec_is_2450() ? ambe_codec_silence() : DSTAR_SILENCE, DSTAR_BLOCK);   /* always answer */
    }
    int32_t us = (int32_t)(NOW_US() - t0);
    s_pt.sum += us;
    if (us > s_pt.max) {
        s_pt.max = us;
    }
    s_pt.n++;
    send_ambe(ambe);
}

static void handle_ambe(const uint8_t *p, size_t n)
{
    if (n != 2 + DSTAR_BLOCK || p[0] != 0x01 || p[1] != 0x48) {
        DV_LOGW("Bad AMBE packet length=%u", (unsigned)n);
        return;
    }

    int16_t pcm[AUDIO_SAMPLES];
    if (!ambe_decode_dstar(p + 2, pcm)) {
        memset(pcm, 0, sizeof(pcm));                /* always answer */
    }
    if (s_out_gain != 1.0f) {
        for (int i = 0; i < AUDIO_SAMPLES; ++i) {
            pcm[i] = scale_sample(pcm[i], s_out_gain);
        }
    }
    send_audio(pcm);
}

static void process_packet(const uint8_t *packet, size_t total_len)
{
    const size_t payload_len = total_len - 4;
    const uint8_t *payload = packet + 4;

    switch (packet[3]) {
    case TYPE_CONTROL: handle_control(payload, payload_len); break;
    case TYPE_AUDIO:   handle_audio(payload, payload_len);   break;
    case TYPE_AMBE:    handle_ambe(payload, payload_len);    break;
    default:           DV_LOGW("Unknown packet type 0x%02X", packet[3]); break;
    }
}

void dv3000_protocol_init(dv3000_tx_fn tx_fn)
{
    s_tx = tx_fn;
    s_packet_len = 0;
    audio_pre_init();
}

float dv3000_protocol_noise_floor(const int16_t *pcm, size_t frames)
{
    return audio_pre_noise_floor(pcm, frames);
}

void dv3000_protocol_seed_noise(const int16_t *pcm, size_t frames)
{
    audio_pre_seed_noise(pcm, frames);
}

void dv3000_protocol_reset_stream(void)
{
    s_packet_len = 0;
}

void dv3000_protocol_feed(const uint8_t *data, size_t len)
{
    while (len > 0) {
        size_t room = sizeof(s_packet) - s_packet_len;
        size_t take = len < room ? len : room;

        memcpy(&s_packet[s_packet_len], data, take);
        s_packet_len += take;
        data += take;
        len  -= take;

        /* Drain EVERY complete packet in the buffer, even when no input is pending:
         * several packets can arrive in a single USB/UART chunk. */
        for (;;) {
            size_t skip = 0;
            while (skip < s_packet_len && s_packet[skip] != START_BYTE) {
                ++skip;
            }
            if (skip) {
                memmove(s_packet, s_packet + skip, s_packet_len - skip);
                s_packet_len -= skip;
            }

            if (s_packet_len < 3) {
                break;
            }

            /* Once the type byte is here, reject impossible headers (a stray 0x61 in line noise
             * must not swallow the following packets). */
            if (s_packet_len >= 4 && s_packet[3] > TYPE_AUDIO) {
                memmove(s_packet, s_packet + 1, s_packet_len - 1);
                s_packet_len -= 1;
                continue;
            }

            size_t total = 4 + ((((size_t)s_packet[1] & LENGTH_MASK) << 8) | s_packet[2]);

            if (total > sizeof(s_packet)) {
                DV_LOGE("Invalid packet length %u", (unsigned)total);
                memmove(s_packet, s_packet + 1, s_packet_len - 1);   /* resync */
                s_packet_len -= 1;
                continue;
            }
            if (s_packet_len < total) {
                break;
            }

            process_packet(s_packet, total);

            memmove(s_packet, s_packet + total, s_packet_len - total);
            s_packet_len -= total;
        }
    }
}
