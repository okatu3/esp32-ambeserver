#pragma once
/* The mbe-rs D-STAR decoder and encoder (Rust, MIT; okatu3/mbe-rs, a fork of https://github.com/enactive-systems/mbe-rs
 * with the D-STAR encoder) behind a C ABI: dstar_pc/mbe_rs/, built by Cargo and linked in when DSTAR_PC_HAVE_MBE_RS is
 * defined (dstar_pc/CMakeLists.txt). */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mbers_dstar mbers_dstar;

mbers_dstar *mbers_dstar_new(void);
void mbers_dstar_free(mbers_dstar *d);
/* A new call: the decoder's history begins afresh. */
void mbers_dstar_reset(mbers_dstar *d);
/* 9 bytes D-STAR AMBE (with FEC) -> 160 samples, 8 kHz. 1 = used as received, 0 = repeated or muted (too many bit
 * errors; pcm is still what to play), -1 = null argument. */
int32_t mbers_dstar_decode(mbers_dstar *d, const uint8_t in9[9], int16_t pcm[160]);

/* The encoder: a separate handle (it may live beside a decoder). */
typedef struct mbers_dstar_enc mbers_dstar_enc;

mbers_dstar_enc *mbers_dstar_enc_new(void);
void mbers_dstar_enc_free(mbers_dstar_enc *e);
/* A new transmission: analysis, pitch tracking and prediction begin afresh. */
void mbers_dstar_enc_reset(mbers_dstar_enc *e);
/* Frames between a frame's samples and its AMBE (the analysis looks ahead): 3. */
int32_t mbers_dstar_enc_latency(void);
/* 160 samples, 8 kHz -> 9 bytes D-STAR AMBE (with FEC) of the frame mbers_dstar_enc_latency() calls earlier.
 * 1 = done, -1 = null argument. */
int32_t mbers_dstar_enc_encode(mbers_dstar_enc *e, const int16_t pcm[160], uint8_t out9[9]);

#ifdef __cplusplus
}
#endif
