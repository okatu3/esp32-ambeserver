#pragma once
/* Audio files sent from a phone, made ready for the encoder: Telegram voice messages (Ogg Opus) and WAV
 * (8/16/24/32-bit PCM or 32-bit float, any rate, any channels) -> 8 kHz mono 16 bit, at a steady speech level. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Returns malloc'd 8 kHz mono PCM (caller frees) and its length, or NULL with a reason in err. */
int16_t *audio_file_decode(const uint8_t *data, size_t len, uint32_t *samples, char *err, size_t errn);
/* Brings speech to about -20 dBFS (gain between -10 and +20 dB, peaks kept under full scale). Returns the gain. */
float audio_normalize(int16_t *pcm, uint32_t n);
