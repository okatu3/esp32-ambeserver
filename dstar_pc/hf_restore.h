#pragma once
/* "高域の復元": gives a received call the 3.4-7.6 kHz that AMBE cannot carry. Takes the decoder's 8 kHz sound (after
 * post_filter.c) and gives 16 kHz. The new band is made here, not received: its fine structure from the decoded voice
 * itself (rectified, plus noise that follows its envelope), its loudness in four bands guessed every 8 ms by a very
 * small network (hf_restore_net.h, trained by tools/hf_restore/). Below 3.4 kHz the voice is left alone, except for a
 * mild fixed equalizer (up to +3 dB) that the caller asks for when the post-filter is off.
 * Off = the same sound at 16 kHz. One thread only, except hr_enable. */
#include <stdbool.h>
#include <stdint.h>

#define HR_IN  160                        /* one 20 ms frame at 8 kHz ... */
#define HR_OUT 320                        /* ... and at 16 kHz */
#define HR_DELAY 448                      /* samples at 16 kHz (28 ms) the output is later than the input, on or off */

void hr_enable(bool on);                  /* any thread, any time; heard from the next 20 ms */
bool hr_enabled(void);
void hr_reset(void);                      /* before a call */
void hr_process(const int16_t in[HR_IN], int16_t out[HR_OUT], bool equalize);
