#pragma once
/* Minimal WAV writer: 8 kHz, 16 bit, mono (one file per received call). */
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE *f;
    uint32_t samples;
} wav_t;

int wav_open(wav_t *w, const char *path);           /* 0 = ok */
void wav_write(wav_t *w, const int16_t *pcm, uint32_t n);
void wav_close(wav_t *w);                           /* fills in the sizes */
