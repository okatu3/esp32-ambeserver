#include "itap_radio.h"

#include <string.h>

/* Frame types (DESIGN.md 1.3). PC -> radio */
#define T_PING        0x02
#define T_HDR_ACK_IN  0x11   /* PC acknowledges our header */
#define T_VOICE_ACK_IN 0x13  /* PC acknowledges our voice frame */
#define T_HDR_IN      0x20
#define T_VOICE_IN    0x22
/* radio -> PC */
#define T_PONG        0x03
#define T_HDR_OUT     0x10
#define T_VOICE_OUT   0x12
#define T_HDR_ACK     0x21
#define T_VOICE_ACK   0x23

#define END_FLAG      0x40
#define IDLE          0xFF   /* poll filler and frame terminator */
#define CIV_START     0xFE
#define CIV_END       0xFD

/* Length byte (counts itself, not the 0xFF terminator) that each PC -> radio type must carry. */
static size_t expected_len(uint8_t type)
{
    switch (type) {
    case T_PING:         return 2;
    case T_HDR_ACK_IN:   return 3;
    case T_VOICE_ACK_IN: return 4;
    case T_HDR_IN:       return 2 + DSTAR_HEADER_LEN;   /* 0x29 */
    case T_VOICE_IN:     return 4 + DSTAR_FRAME_LEN;    /* 0x10 */
    default:             return 0;
    }
}

static bool valid_len(uint8_t len)
{
    return len == 2 || len == 3 || len == 4 || len == 2 + DSTAR_HEADER_LEN || len == 4 + DSTAR_FRAME_LEN;
}

/* Sends one frame followed by the 0xFF terminator, like the PC side does. */
static void send_frame(itap_radio_t *r, const uint8_t *f, size_t len)
{
    uint8_t out[ITAP_MAX_FRAME + 1];
    memcpy(out, f, len);
    out[len] = IDLE;
    r->cb.write(r->cb.ctx, out, len + 1);
}

static void unknown(itap_radio_t *r, const uint8_t *d, size_t n)
{
    r->st.unknown++;
    if (r->cb.on_unknown) {
        r->cb.on_unknown(r->cb.ctx, d, n);
    }
}

static void dispatch(itap_radio_t *r, const uint8_t *f, size_t len)
{
    uint8_t type = f[1];
    if (expected_len(type) != len) {
        unknown(r, f, len);
        return;
    }
    switch (type) {
    case T_PING: {
        static const uint8_t pong[3] = { 3, T_PONG, 0x00 };   /* 3rd byte not known (DESIGN.md 1.6) */
        r->st.pings++;
        send_frame(r, pong, sizeof(pong));
        break;
    }
    case T_HDR_IN: {
        /* Acknowledge first: the PC holds its next frame until the ACK (QnetITAP gives up after 60 ms). */
        static const uint8_t ack[3] = { 3, T_HDR_ACK, 0x00 };
        send_frame(r, ack, sizeof(ack));
        r->st.headers_in++;
        dstar_header_t h;
        dstar_header_unpack(f + 2, &h);
        if (r->cb.on_header) {
            r->cb.on_header(r->cb.ctx, &h);
        }
        break;
    }
    case T_VOICE_IN: {
        const uint8_t ack[4] = { 4, T_VOICE_ACK, f[2], 0x00 };   /* echoes the PC's ordinal counter */
        send_frame(r, ack, sizeof(ack));
        r->st.voice_in++;
        bool end = (f[3] & END_FLAG) != 0;
        if (r->cb.on_voice) {
            r->cb.on_voice(r->cb.ctx, f + 4, (unsigned)(f[3] & ~END_FLAG), end);
        }
        break;
    }
    case T_HDR_ACK_IN:
    case T_VOICE_ACK_IN:
        r->st.acks_in++;
        break;
    default:
        unknown(r, f, len);
        break;
    }
}

void itap_init(itap_radio_t *r, const itap_callbacks_t *cb)
{
    memset(r, 0, sizeof(*r));
    r->cb = *cb;
}

void itap_feed(itap_radio_t *r, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        uint8_t b = data[i];
        if (r->civ) {
            /* CI-V (FE FE to from cmd ... FD): not part of ITAP; collected whole for the log. */
            if (r->len < sizeof(r->buf)) {
                r->buf[r->len++] = b;
            }
            if (b == CIV_END || r->len == sizeof(r->buf)) {
                unknown(r, r->buf, r->len);
                r->civ = false;
                r->len = 0;
            }
            continue;
        }
        if (r->len == 0) {
            if (b == IDLE) {
                continue;
            }
            if (b == CIV_START) {
                r->civ = true;
                r->buf[r->len++] = b;
                continue;
            }
            if (!valid_len(b)) {
                r->st.resyncs++;
                unknown(r, &b, 1);
                continue;
            }
        }
        r->buf[r->len++] = b;
        if (r->len == r->buf[0]) {
            dispatch(r, r->buf, r->len);
            r->len = 0;
        }
    }
}

void itap_send_header(itap_radio_t *r, const dstar_header_t *h)
{
    /* 0x2C bytes: length, type, header (39), CRC (2, low byte first), one byte whose meaning is not known
     * (DESIGN.md 1.4). */
    uint8_t f[2 + DSTAR_HEADER_LEN + 3];
    f[0] = (uint8_t)sizeof(f);
    f[1] = T_HDR_OUT;
    dstar_header_pack(h, f + 2);
    uint16_t crc = dstar_crc(f + 2, DSTAR_HEADER_LEN);
    f[2 + DSTAR_HEADER_LEN] = (uint8_t)(crc & 0xFF);
    f[3 + DSTAR_HEADER_LEN] = (uint8_t)(crc >> 8);
    f[4 + DSTAR_HEADER_LEN] = 0x00;
    r->tx_counter = 0;
    r->st.headers_out++;
    send_frame(r, f, sizeof(f));
}

static void send_voice(itap_radio_t *r, const uint8_t frame[DSTAR_FRAME_LEN], uint8_t seq)
{
    uint8_t f[4 + DSTAR_FRAME_LEN];
    f[0] = (uint8_t)sizeof(f);
    f[1] = T_VOICE_OUT;
    f[2] = r->tx_counter++;
    f[3] = seq;
    memcpy(f + 4, frame, DSTAR_FRAME_LEN);
    r->st.voice_out++;
    send_frame(r, f, sizeof(f));
}

void itap_send_voice(itap_radio_t *r, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq)
{
    send_voice(r, frame, (uint8_t)(seq % DSTAR_SUPERFRAME));
}

void itap_send_end(itap_radio_t *r, unsigned seq)
{
    send_voice(r, DSTAR_END_FRAME, (uint8_t)((seq % DSTAR_SUPERFRAME) | END_FLAG));
}
