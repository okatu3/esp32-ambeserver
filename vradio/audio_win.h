#pragma once
/* Speaker output for received calls (Win32 waveOut, 8 or 16 kHz, 16 bit, mono) with a jitter buffer: RS-MS3W delivers
 * voice faster than real time (one frame per ACK, about 16.6 ms apart) and the network adds gaps, so playback
 * starts only when `prebuffer_ms` of audio is queued, then runs at the sound card's own 20 ms pace.
 * Adaptive playout: a call can also arrive slower than real time on average (a Peanut call via XRF080 needed
 * 17.0 s for 15.2 s of voice), which no fixed buffer survives. So when the buffer runs low, a quiet frame (pause
 * between words) is played again (up to 4 times when the buffer is very low); when it grows far beyond the target, quiet frames are left out. Speech
 * frames are never repeated or dropped.
 * Single-threaded: call audio_pump() often (every few ms) from the same loop that pushes frames. */
#include <stdbool.h>
#include <stdint.h>

#define AUDIO_FRAME 160                     /* samples per 20 ms frame at 8 kHz */
#define AUDIO_FRAME_MAX 320                 /* ... at 16 kHz */

typedef struct audio_out audio_out_t;

typedef struct {
    uint32_t frames_played, underruns;      /* underrun: the queue ran dry in the middle of a call */
    uint32_t max_queue_ms;                  /* deepest the buffer got */
    uint32_t dropped;                       /* frames thrown away because the buffer was full */
    uint32_t stretched, skipped;            /* extra plays of quiet frames / quiet frames left out, to follow the sender's pace */
} audio_stats_t;

/* device: -1 = Windows' default output. Returns NULL (and prints why) on failure. */
audio_out_t *audio_open(int device, unsigned prebuffer_ms);
/* The same for 8000 or 16000 samples per second: audio_push then takes rate / 50 samples. */
audio_out_t *audio_open_rate(int device, unsigned prebuffer_ms, unsigned rate);
void audio_close(audio_out_t *a);

/* Queues one 20 ms frame (dropped, with a count, when more than 60 s are already waiting). */
void audio_push(audio_out_t *a, const int16_t *pcm);
/* The call ended: play what is queued even if it is less than the prebuffer. */
void audio_end_of_call(audio_out_t *a);
/* Recycles finished buffers and hands queued frames to the sound card. */
void audio_pump(audio_out_t *a);

/* Milliseconds of audio queued or playing. */
unsigned audio_queued_ms(const audio_out_t *a);
const audio_stats_t *audio_stats(const audio_out_t *a);
/* Prints the output devices (index and name) to stderr. */
void audio_list_devices(void);
