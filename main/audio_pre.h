#pragma once
/* Audio in front of the AMBE encoder (VERSION DX): VERSION 1's processing chain, every value tunable with the DV3000
 * private command F2 (main/dv3000_protocol.c). The defaults are V2's fixed values (setting H, 2026-11-09):
 *   150 Hz high-pass -> noise gate decision -> noise reduction with automatic equaliser (noise_reduce.c, one
 *   frame of delay) -> tone (250 Hz shelf -6 dB, 1.7 kHz peak +6 dB, high shelf off) -> gate -> speech AGC to
 *   -16 dBFS with a peak limiter (or a fixed gain when the AGC is off).
 * One stream, one thread. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void audio_pre_init(void);
/* A new transmission. The AGC keeps the speech level it has learned (the same microphone and distance). */
void audio_pre_reset(void);
/* One frame (160 samples, 8 kHz) in place. false = the gate is closed (a pause): the frame is then all zeros. */
bool audio_pre_process(int16_t pcm[160]);
/* The noise level the gate would start from, measured over whole frames heard just before a transmission (frame
 * RMS after the high-pass, median); 0 if there is none. */
float audio_pre_noise_floor(const int16_t *pcm, size_t frames);
/* Right after audio_pre_reset: start the gate at this noise level (RMS) instead of learning it at +4 dB/s, which
 * let steady noise (mains hum) through for seconds after PTT. Ignored when too low. */
void audio_pre_set_floor(float rms);
void audio_pre_seed_noise(const int16_t *pcm, size_t frames);   /* both of the above */

/* One tuning value, as F2 <id> <value>: true if the id is one of these.
 *    4 high shelf above 1.5 kHz, dB (0 = off)      5 NR gain smoothed across bins (0/1)
 *    7 fixed gain when the AGC is off, dB           8 gate opens above floor x value / 10
 *   10 gate hang-over, frames                       20 automatic equaliser (0/1)
 *   21 its largest correction, dB                   22 its target, 0 own voice .. 100 other stations
 *   25 gate floor (RMS) for this transmission       27 speech AGC target, -dBFS (0 = AGC off)
 *   28 AGC's largest gain, dB                       29 low shelf at 250 Hz, dB    30 peak at 1.7 kHz, dB
 *   33 noise reduction (0/1)                        34 150 Hz high-pass (0/1)     35 noise gate (0/1) */
bool audio_pre_set(int id, int value);

#ifdef __cplusplus
}
#endif
