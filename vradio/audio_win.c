#include "audio_win.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NBUF       16                       /* frames handed to the sound card at once (320 ms) */
#define FIFO_LEN   3000                     /* frames waiting in the jitter buffer (60 s: a call arriving faster than real time is never cut) */

struct audio_out {
    HWAVEOUT wo;
    WAVEHDR hdr[NBUF];
    int16_t buf[NBUF][AUDIO_FRAME];
    bool busy[NBUF];                        /* handed to the sound card, not yet done */
    int16_t fifo[FIFO_LEN][AUDIO_FRAME];
    unsigned head, count;                   /* fifo read position and fill */
    unsigned prebuffer;                     /* frames */
    bool playing, flushing;
    audio_stats_t st;
};

static unsigned card_queue(const audio_out_t *a)
{
    unsigned n = 0;
    for (int i = 0; i < NBUF; ++i) {
        n += a->busy[i];
    }
    return n;
}

void audio_list_devices(void)
{
    UINT n = waveOutGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        WAVEOUTCAPSA caps;
        if (waveOutGetDevCapsA(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            fprintf(stderr, "  %u: %s\n", i, caps.szPname);
        }
    }
}

audio_out_t *audio_open(int device, unsigned prebuffer_ms)
{
    audio_out_t *a = calloc(1, sizeof(*a));
    WAVEFORMATEX fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = 8000;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = 16000;
    MMRESULT r = waveOutOpen(&a->wo, device < 0 ? WAVE_MAPPER : (UINT)device, &fmt, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) {
        char msg[128] = "";
        waveOutGetErrorTextA(r, msg, sizeof(msg));
        fprintf(stderr, "[E] cannot open the speaker (device %d): %s\n", device, msg);
        free(a);
        return NULL;
    }
    for (int i = 0; i < NBUF; ++i) {
        a->hdr[i].lpData = (LPSTR)a->buf[i];
        a->hdr[i].dwBufferLength = sizeof(a->buf[i]);
        waveOutPrepareHeader(a->wo, &a->hdr[i], sizeof(WAVEHDR));
    }
    a->prebuffer = (prebuffer_ms + 19) / 20;
    if (a->prebuffer < 1) {
        a->prebuffer = 1;
    }
    return a;
}

void audio_close(audio_out_t *a)
{
    if (!a) {
        return;
    }
    waveOutReset(a->wo);
    for (int i = 0; i < NBUF; ++i) {
        waveOutUnprepareHeader(a->wo, &a->hdr[i], sizeof(WAVEHDR));
    }
    waveOutClose(a->wo);
    free(a);
}

void audio_push(audio_out_t *a, const int16_t pcm[AUDIO_FRAME])
{
    if (a->count == FIFO_LEN) {
        a->st.dropped++;
        return;
    }
    memcpy(a->fifo[(a->head + a->count) % FIFO_LEN], pcm, sizeof(a->fifo[0]));
    a->count++;
    a->flushing = false;
    unsigned q = audio_queued_ms(a);
    if (q > a->st.max_queue_ms) {
        a->st.max_queue_ms = q;
    }
}

void audio_end_of_call(audio_out_t *a)
{
    a->flushing = true;
}

void audio_pump(audio_out_t *a)
{
    for (int i = 0; i < NBUF; ++i) {
        if (a->busy[i] && (a->hdr[i].dwFlags & WHDR_DONE)) {
            a->busy[i] = false;
            a->st.frames_played++;
        }
    }
    unsigned on_card = card_queue(a);
    if (!a->playing) {
        if (a->count == 0 || (a->count < a->prebuffer && !a->flushing)) {
            return;                         /* still filling the jitter buffer */
        }
        a->playing = true;
    } else if (on_card == 0 && a->count == 0) {
        if (!a->flushing) {
            a->st.underruns++;              /* ran dry mid-call: refill the prebuffer before going on */
        }
        a->playing = false;
        return;
    }
    for (int i = 0; i < NBUF && a->count > 0; ++i) {
        if (a->busy[i]) {
            continue;
        }
        memcpy(a->buf[i], a->fifo[a->head], sizeof(a->buf[i]));
        a->head = (a->head + 1) % FIFO_LEN;
        a->count--;
        a->hdr[i].dwFlags &= ~WHDR_DONE;
        if (waveOutWrite(a->wo, &a->hdr[i], sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
            a->busy[i] = true;
        }
    }
}

unsigned audio_queued_ms(const audio_out_t *a)
{
    return (a->count + card_queue(a)) * 20;
}

const audio_stats_t *audio_stats(const audio_out_t *a)
{
    return &a->st;
}
