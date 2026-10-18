#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Transmit callback: must send all `len` bytes (blocking) and return true on success. */
typedef bool (*dv3000_tx_fn)(const uint8_t *data, size_t len);

void dv3000_protocol_init(dv3000_tx_fn tx);

/* Drops any partially received packet. Call when a stream (re)starts, e.g. a new TCP client connects,
 * so half a packet of the previous session can never corrupt the next one. */
void dv3000_protocol_reset_stream(void);

/* PCM->AMBE processing time since the last call (then reset): frames, average/max total, average NR and
 * average encoder time, in microseconds. */
void dv3000_get_proc_stats(uint32_t *frames, uint32_t *avg_us, uint32_t *max_us, uint32_t *nr_us, uint32_t *enc_us);

/* Optional, right after a reset (PKT_RESET): the background noise heard just before the transmission (whole
 * 160-sample frames, e.g. the last second of an open microphone). The noise gate then starts from that level
 * instead of learning it at +4 dB/s, which let steady noise (mains hum) through for seconds after PTT. */
void dv3000_protocol_seed_noise(const int16_t *pcm, size_t frames);
/* The level dv3000_protocol_seed_noise would start from (frame RMS after the high-pass, median); 0 if none.
 * A host feeding a remote DV3000 sends it as F2 id 25 right after PKT_RESET. */
float dv3000_protocol_noise_floor(const int16_t *pcm, size_t frames);

/* Feed raw bytes from the host in chunks of any size (1..N bytes, several packets at once). */
void dv3000_protocol_feed(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
