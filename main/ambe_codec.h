#pragma once
/* Software AMBE on mbelib-neo 2.6.8 with the VERSION DX encoder settings. One encoder and one decoder, used from
 * one thread. */
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool ambe_codec_init(void);
/* A new transmission: encoder analysis and prediction and the decoder's history begin afresh. */
void ambe_codec_reset(void);
/* 160 samples (20 ms, 8 kHz) -> 9 bytes D-STAR AMBE (3600x2400 with FEC). */
bool ambe_encode_dstar(const int16_t pcm[160], uint8_t out9[9]);
bool ambe_decode_dstar(const uint8_t in9[9], int16_t pcm[160]);
/* A pause (the gate is closed): the frame is analysed as usual, but the pause frame of a real AMBE-3000 is sent
 * (b0 120, unvoiced, soft) and the prediction history follows it. D-STAR (2400) only. */
bool ambe_encode_pause(const int16_t pcm[160], uint8_t out9[9]);
/* VERSION DX encoder settings, as F2 <id> <value>; true if the id is one of these (defaults = 2.6.8 unchanged):
 *   31 pitch codes 120-123: 0 send, 1 at most 119, 2 an octave up
 *   40 voicing threshold x value / 100 (above 100 more voiced)
 *   41 1 kHz bands that may be voiced, from the bottom (4 = all)
 *   42 spectral smoothing over time, / 100 (0 = none) */
bool ambe_codec_tune(int id, int value);

/* Encoder rate: false = AMBE 2400 for D-STAR (default), true = AMBE+2 2450 (DMR, YSF DN mode; ysf_pc). In 2450
 * mode ambe_encode_dstar() returns the 49 parameter bits MSB first in out9[0..6] (out9[6] bit 7 = the last bit,
 * the rest and out9[7..8] zero), the layout ambe_decode_2450() takes. Resets the codec. false = out of memory. */
bool ambe_codec_set_2450(bool on);
bool ambe_codec_is_2450(void);
/* The 2450 silence frame in that layout (9 bytes). */
const uint8_t *ambe_codec_silence(void);
/* 49 parameter bits (MSB first, 7 bytes) -> 160 samples. */
bool ambe_decode_2450(const uint8_t in7[7], int16_t pcm[160]);
/* IMBE 7200x4400 (YSF VW, P25): the 8 scrambled bit planes -> 160 samples. errors (may be NULL) = corrected bits. */
bool ambe_decode_imbe(const char imbe_fr[8][23], int16_t pcm[160], int *errors);

#ifdef __cplusplus
}
#endif
