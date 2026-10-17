#pragma once
/* PC side of the Icom Terminal / Access Point (ITAP) serial link: dstar_pc talks to a real radio (ID-31 etc.
 * in terminal mode) the way RS-MS3W 1.1.5 does it (recorded 2026-10-17, vradio/DESIGN.md 1.3-1.6):
 *   - polls FF FF FF about every 109 ms until the radio has answered 10 of them, then pings every ~1.1 s
 *     (not while the radio transmits or a call is being delivered); 5 s without a byte = link lost, poll again;
 *   - delivers a call to the radio (it decodes the AMBE with its own chip and plays it): header 29 20 ...,
 *     then one voice frame 10 22 <counter> <seq> ... at a time, each after the radio's ACK (it takes ~16 ms);
 *   - receives the radio's own transmissions (header 2C 10 ..., voice 10 12 ...), never acknowledged (as RS-MS3W).
 * Portable: bytes in through itap_host_feed(), out through the write callback; itap_host_poll() runs the timers.
 * One thread. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dstar.h"

typedef struct {
    void (*write)(void *ctx, const uint8_t *data, size_t len);
    /* the radio transmits (its PTT): header, then frames until end */
    void (*on_header)(void *ctx, const dstar_header_t *h);
    void (*on_voice)(void *ctx, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq, bool end);
    void (*on_link)(void *ctx, bool up);          /* optional: link to the radio came up / was lost */
    void *ctx;
} itap_host_cb_t;

#define ITAP_HOST_QUEUE 1024                       /* frames waiting to be delivered (20 s) */

typedef struct {
    uint32_t polls, echoes, pings, pongs, headers_out, voice_out, acks, ack_timeouts, dropped;
    uint32_t headers_in, voice_in;
} itap_host_stats_t;

typedef struct {
    itap_host_cb_t cb;
    uint8_t buf[64];
    size_t len;
    uint8_t ff_run;
    bool after_frame;
    bool up;                  /* the radio answered polls and a ping */
    bool radio_tx;            /* the radio is transmitting */
    unsigned echoes;
    double t_poll, t_ping, t_rx;
    /* delivery to the radio */
    uint8_t q[ITAP_HOST_QUEUE][48];     /* frames as sent, without the 0xFF terminator */
    uint8_t q_len[ITAP_HOST_QUEUE];
    unsigned q_head, q_count;
    bool waiting;             /* the head frame was sent, its ACK not yet received */
    double t_sent;
    unsigned tries;
    uint8_t counter;          /* ordinal of the next voice frame, reset by each header */
    itap_host_stats_t st;
} itap_host_t;

void itap_host_init(itap_host_t *h, const itap_host_cb_t *cb);
void itap_host_feed(itap_host_t *h, const uint8_t *data, size_t len, double now_ms);
void itap_host_poll(itap_host_t *h, double now_ms);
bool itap_host_up(const itap_host_t *h);

/* Deliver a call to the radio (queued; sent one frame per ACK). */
void itap_host_send_header(itap_host_t *h, const dstar_header_t *hdr);
void itap_host_send_voice(itap_host_t *h, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq);
void itap_host_send_end(itap_host_t *h, unsigned seq);
