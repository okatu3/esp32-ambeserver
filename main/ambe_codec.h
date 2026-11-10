#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool ambe_codec_init(void);
void ambe_codec_reset(void);
bool ambe_encode_dstar(const int16_t pcm[160], uint8_t out9[9]);
bool ambe_decode_dstar(const uint8_t in9[9], int16_t pcm[160]);

/* Encoder rate: false = AMBE 2400 for D-STAR (default), true = AMBE+2 3600x2450 (DMR, YSF DN mode). In 2450
 * mode ambe_encode_dstar() returns the 49 parameter bits MSB first in out9[0..6] (out9[6] bit 7 = the last bit,
 * the rest and out9[7..8] zero), the layout ambe_decode_2450() takes. Resets the codec. */
void ambe_codec_set_2450(bool on);
bool ambe_codec_is_2450(void);
/* The 2450 silence frame in that layout (9 bytes). */
const uint8_t *ambe_codec_silence(void);
/* 49 parameter bits (MSB first, 7 bytes) -> 160 samples. */
bool ambe_decode_2450(const uint8_t in7[7], int16_t pcm[160]);
/* IMBE 7200x4400 (YSF VW, P25): the 8 scrambled bit planes -> 160 samples. errors (may be NULL) = corrected bits. */
bool ambe_decode_imbe(const char imbe_fr[8][23], int16_t pcm[160], int *errors);

/* Diagnostics: parameters of the last decoded frame. */
typedef struct {
    float w0;              /* fundamental, radians/sample */
    float gamma;           /* gain */
    int L;                 /* number of harmonics */
    int voiced;            /* number of voiced harmonics */
    float log2Ml[57];      /* log2 spectral amplitudes, 1..L */
} ambe_dec_info_t;
void ambe_codec_last_decode(ambe_dec_info_t *out);

#ifdef __cplusplus
}
#endif
