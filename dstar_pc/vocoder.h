#pragma once
/* Software AMBE for D-STAR, exactly the firmware's / pc_server's: encoding goes through main/dv3000_protocol.c
 * in-process (high-pass, noise gate, noise reduction, pitch before NR, automatic equaliser, +6 dB with limiter,
 * then the tuned mbelib-neo encoder), decoding through main/ambe_codec.c. One thread only. Half duplex: the
 * codec state is shared, so do not decode while a transmission is being encoded. */
#include <stdbool.h>
#include <stdint.h>

bool vocoder_init(void);
/* Encoder tuning as the DV3000 private command F2 <id> <int16> (main/dv3000_protocol.c, docs/PROTOCOL.md):
 * "7=6,19=1,20=1" = pre-gain +6 dB, pitch before NR on, automatic equaliser on. Values stay until changed.
 * log (may be NULL) gets one line per value set and a warning for anything not understood. */
void vocoder_tune(const char *spec, void (*log)(const char *line));
/* Before a transmission: resets the encoder chain (like DV3000 PKT_RESET). */
void vocoder_tx_start(void);
/* 160 samples (20 ms, 8 kHz) -> 9 bytes D-STAR AMBE. */
void vocoder_encode(const int16_t pcm[160], uint8_t ambe[9]);
/* Before a received call: fresh decoder history. */
void vocoder_rx_start(void);
/* 9 bytes -> 160 samples; false when the frame could not be decoded (pcm is then silence). */
bool vocoder_decode(const uint8_t ambe[9], int16_t pcm[160]);
