#pragma once
/* Receive voice post-filter ("受信の音質改善"): evens out what AMBE did to the voice, after the decoder. The decoded
 * sound is kept (its phase, its waveform); a small causal network only sets how much each of 129 frequency bands
 * (31 Hz apart, 0-4 kHz) is raised or lowered, every 8 ms, by at most 9 dB. Nothing is synthesised.
 * Weights: post_filter.bin (resource "POSTFILTER"), trained by tools/post_filter/. One thread only, except
 * pf_enable. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PF_DELAY 224                      /* samples (28 ms) the filtered sound is later than the decoder's */

bool pf_load(const void *data, size_t size);   /* the weights (copied); false = not a file for this version */
bool pf_available(void);
void pf_enable(bool on);                       /* any thread, any time; heard from the next 20 ms */
bool pf_enabled(void);
/* Before a call. Off then: pf_process leaves the samples exactly as they are until it is switched on. */
void pf_reset(void);
void pf_process(int16_t pcm[160]);             /* one 20 ms frame at 8 kHz, in place */
