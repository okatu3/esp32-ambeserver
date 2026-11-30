#pragma once
/* The mbe-rs D-STAR decoder (Rust, MIT, https://github.com/enactive-systems/mbe-rs) behind a C ABI: dstar_pc/mbe_rs/,
 * built by Cargo and linked in when DSTAR_PC_HAVE_MBE_RS is defined (dstar_pc/CMakeLists.txt). Decoder only. */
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

#ifdef __cplusplus
}
#endif
