#include "itap_host.h"

#include <string.h>

#define POLL_MS       109.0     /* RS-MS3W 1.1.5: 104..112 ms */
#define PING_MS       1100.0    /* RS-MS3W 1.1.5: about 1.09 s */
#define LOST_MS       5000.0
#define ACK_MS        100.0     /* the ID-31 answers in 15..21 ms */
#define MAX_TRIES     3

static void send_raw(itap_host_t *h, const uint8_t *f, size_t n)
{
    uint8_t out[64];
    memcpy(out, f, n);
    out[n] = 0xFF;                                   /* terminator, as RS-MS3W writes it */
    h->cb.write(h->cb.ctx, out, n + 1);
}

static void push(itap_host_t *h, const uint8_t *f, size_t n)
{
    if (h->q_count == ITAP_HOST_QUEUE) {
        h->st.dropped++;
        return;
    }
    unsigned i = (h->q_head + h->q_count) % ITAP_HOST_QUEUE;
    memcpy(h->q[i], f, n);
    h->q_len[i] = (uint8_t)n;
    h->q_count++;
}

static void pop(itap_host_t *h)
{
    h->q_head = (h->q_head + 1) % ITAP_HOST_QUEUE;
    h->q_count--;
    h->waiting = false;
}

static void set_up(itap_host_t *h, bool up)
{
    if (h->up == up) {
        return;
    }
    h->up = up;
    if (!up) {
        h->echoes = 0;
        h->waiting = false;
        h->q_count = 0;
        h->radio_tx = false;
    }
    if (h->cb.on_link) {
        h->cb.on_link(h->cb.ctx, up);
    }
}

void itap_host_init(itap_host_t *h, const itap_host_cb_t *cb)
{
    memset(h, 0, sizeof(*h));
    h->cb = *cb;
    h->t_poll = h->t_ping = -1e9;
}

bool itap_host_up(const itap_host_t *h)
{
    return h->up;
}

static void dispatch(itap_host_t *h, const uint8_t *f, size_t n)
{
    uint8_t type = f[1];
    if (n == 3 && type == 0x03) {                    /* pong (status 00 / 01) */
        h->st.pongs++;
        if (h->echoes >= 10) {
            set_up(h, true);
        }
    } else if (n == 3 && type == 0x21) {             /* ACK of our header */
        if (h->waiting && h->q[h->q_head][1] == 0x20) {
            h->st.acks++;
            pop(h);
        }
    } else if (n == 4 && type == 0x23) {             /* ACK of our voice frame, echoes its counter */
        if (h->waiting && h->q[h->q_head][1] == 0x22 && h->q[h->q_head][2] == f[2]) {
            h->st.acks++;
            pop(h);
        }
    } else if (n == 0x2C && type == 0x10) {          /* the radio transmits: its header (+ CRC, 00) */
        dstar_header_t hd;
        dstar_header_unpack(f + 2, &hd);
        h->radio_tx = true;
        h->st.headers_in++;
        if (h->cb.on_header) {
            h->cb.on_header(h->cb.ctx, &hd);
        }
    } else if (n == 0x10 && type == 0x12) {          /* the radio's voice frame */
        bool end = (f[3] & 0x40) != 0;
        h->st.voice_in++;
        if (end) {
            h->radio_tx = false;
        }
        if (h->cb.on_voice) {
            h->cb.on_voice(h->cb.ctx, f + 4, f[3] & 0x1F, end);
        }
    }
}

void itap_host_feed(itap_host_t *h, const uint8_t *data, size_t n, double now)
{
    if (n) {
        h->t_rx = now;
    }
    for (size_t i = 0; i < n; ++i) {
        uint8_t b = data[i];
        if (h->len == 0) {
            if (b == 0xFF) {
                /* the radio answers each poll with FF FF FF; the FF after one of its frames is a terminator */
                if (h->after_frame) {
                    h->after_frame = false;
                } else if (++h->ff_run == 3) {
                    h->ff_run = 0;
                    h->echoes++;
                    h->st.echoes++;
                }
                continue;
            }
            h->ff_run = 0;
            h->after_frame = false;
            if (b != 3 && b != 4 && b != 0x10 && b != 0x2C) {
                continue;                            /* not a frame start: resynchronise */
            }
        }
        h->buf[h->len++] = b;
        if (h->len == h->buf[0]) {
            dispatch(h, h->buf, h->len);
            h->len = 0;
            h->after_frame = true;
        }
    }
}

void itap_host_poll(itap_host_t *h, double now)
{
    if (h->up && !h->radio_tx && now - h->t_rx > LOST_MS) {
        set_up(h, false);
    }
    if (!h->up) {
        if (h->echoes >= 10) {
            if (now - h->t_ping > 500.0) {           /* answered 10 polls: ping, the pong brings the link up */
                static const uint8_t ping[2] = { 0x02, 0x02 };
                send_raw(h, ping, 2);
                h->t_ping = now;
                h->st.pings++;
            }
        } else if (now - h->t_poll > POLL_MS) {
            static const uint8_t poll[2] = { 0xFF, 0xFF };
            send_raw(h, poll, 2);
            h->t_poll = now;
            h->st.polls++;
        }
        return;
    }
    if (h->waiting && now - h->t_sent > ACK_MS) {
        if (h->tries < MAX_TRIES) {
            send_raw(h, h->q[h->q_head], h->q_len[h->q_head]);
            h->t_sent = now;
            h->tries++;
        } else {
            h->st.ack_timeouts++;
            pop(h);
        }
    }
    if (!h->waiting && h->q_count > 0 && !h->radio_tx) {
        send_raw(h, h->q[h->q_head], h->q_len[h->q_head]);
        h->waiting = true;
        h->t_sent = now;
        h->tries = 1;
        if (h->q[h->q_head][1] == 0x20) {
            h->st.headers_out++;
        } else {
            h->st.voice_out++;
        }
    }
    if (!h->waiting && h->q_count == 0 && !h->radio_tx && now - h->t_ping > PING_MS) {
        static const uint8_t ping[2] = { 0x02, 0x02 };
        send_raw(h, ping, 2);
        h->t_ping = now;
        h->st.pings++;
    }
}

void itap_host_send_header(itap_host_t *h, const dstar_header_t *hdr)
{
    uint8_t f[2 + DSTAR_HEADER_LEN];
    f[0] = (uint8_t)sizeof(f);                       /* 0x29 */
    f[1] = 0x20;
    dstar_header_pack(hdr, f + 2);
    h->counter = 0;
    push(h, f, sizeof(f));
}

void itap_host_send_voice(itap_host_t *h, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq)
{
    uint8_t f[4 + DSTAR_FRAME_LEN] = { 0x10, 0x22, h->counter++, (uint8_t)(seq % DSTAR_SUPERFRAME) };
    memcpy(f + 4, frame, DSTAR_FRAME_LEN);
    push(h, f, sizeof(f));
}

void itap_host_send_end(itap_host_t *h, unsigned seq)
{
    /* last-frame payload as RS-MS3W sends it to the radio (recorded): 55 C8 7A 55 55 ... */
    uint8_t f[4 + DSTAR_FRAME_LEN] = { 0x10, 0x22, h->counter++, (uint8_t)((seq % DSTAR_SUPERFRAME) | 0x40),
                                       0x55, 0xC8, 0x7A, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };
    push(h, f, sizeof(f));
}
