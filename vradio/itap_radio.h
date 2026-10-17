#pragma once
/* Radio side of the Icom Terminal / Access Point (ITAP) serial link, as RS-MS3W expects from an ID-31PLUS,
 * ID-51PLUS2... (see DESIGN.md section 1). Portable: bytes in through itap_feed(), bytes out through the
 * write callback. Not thread safe: call everything from one thread (or under one lock). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dstar.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ITAP_MAX_FRAME 64

typedef struct {
    /* Writes bytes towards the PC (blocking is fine; called from inside itap_feed/itap_send_*). */
    void (*write)(void *ctx, const uint8_t *data, size_t len);
    /* PC -> radio traffic: the start of a call to be heard, its voice frames (end = last frame). */
    void (*on_header)(void *ctx, const dstar_header_t *h);
    void (*on_voice)(void *ctx, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq, bool end);
    /* Anything the radio does not understand (e.g. CI-V "FE FE ... FD"), for the log. Optional. */
    void (*on_unknown)(void *ctx, const uint8_t *data, size_t len);
    void *ctx;
} itap_callbacks_t;

typedef struct {
    uint32_t polls, pings, headers_in, voice_in, acks_in, unknown, resyncs;
    uint32_t headers_out, voice_out;
} itap_stats_t;

typedef struct {
    itap_callbacks_t cb;
    uint8_t buf[ITAP_MAX_FRAME];
    size_t len;
    bool civ;                      /* collecting a CI-V frame (FE FE ... FD) */
    uint8_t ff_run;                /* consecutive poll bytes (0xFF) outside a frame */
    bool after_frame;              /* the next 0xFF is the terminator of the frame just read */
    bool rx_busy;                  /* a call from the PC is in progress (pong status 01) */
    uint8_t tx_counter;            /* ordinal of our next voice frame, reset by each header */
    itap_stats_t st;
} itap_radio_t;

void itap_init(itap_radio_t *r, const itap_callbacks_t *cb);

/* Bytes from the PC, in chunks of any size. */
void itap_feed(itap_radio_t *r, const uint8_t *data, size_t len);

/* Our transmission (PTT): one header, then one voice frame every 20 ms (built with dstar_tx_frame),
 * then itap_send_end(). */
void itap_send_header(itap_radio_t *r, const dstar_header_t *h);
void itap_send_voice(itap_radio_t *r, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq);
void itap_send_end(itap_radio_t *r, unsigned seq);

#ifdef __cplusplus
}
#endif
