#pragma once
/* Software AMBE for D-STAR, exactly the firmware's / pc_server's (VERSION DX): encoding goes through
 * main/dv3000_protocol.c in-process (the audio processing of main/audio_pre.c, then mbelib-neo 2.6.8 with the DX
 * encoder settings), decoding through main/ambe_codec.c. Everything is tunable with the DV3000 private command F2
 * (vocoder_tune). One thread only. Half duplex: the codec state is shared, so do not decode while a transmission
 * is being encoded. */
#include <stdbool.h>
#include <stdint.h>

bool vocoder_init(void);
/* Where encoding runs: "" = here (built in), "192.168.0.100" / "udp:HOST[:PORT]" = a DV3000 over UDP (the ESP32
 * AMBE server, pc_server; port 2460), "COM5" = a DV3000 over USB (the ESP32-S3 in USB mode). Tuning, reset and the noise seed then go there too, and the AMBE of a frame
 * comes back vocoder_latency_frames() frames later. Decoding always runs here. false = no answer (logged). */
bool vocoder_connect(const char *server, void (*log)(const char *line));
void vocoder_disconnect(void);
int vocoder_latency_frames(void);
unsigned vocoder_lost(void);          /* remote answers given up on since the transmission started */
/* Encoder tuning as the DV3000 private command F2 <id> <int16> (main/dv3000_protocol.c, docs/PROTOCOL.md):
 * "7=6,19=1,20=1" = pre-gain +6 dB, pitch before NR on, automatic equaliser on. Values stay until changed.
 * log (may be NULL) gets one line per value set and a warning for anything not understood. */
void vocoder_tune(const char *spec, void (*log)(const char *line));
/* Before a transmission: resets the encoder chain (like DV3000 PKT_RESET). */
void vocoder_tx_start(void);
/* Right after vocoder_tx_start: the microphone just before PTT (whole frames), so the noise gate starts at the
 * room's noise level (dv3000_protocol_seed_noise). */
void vocoder_seed_noise(const int16_t *pcm, int frames);
/* 160 samples (20 ms, 8 kHz) -> 9 bytes D-STAR AMBE. */
void vocoder_encode(const int16_t pcm[160], uint8_t ambe[9]);
/* Before a received call: fresh decoder history. */
void vocoder_rx_start(void);
/* 9 bytes -> 160 samples; false when the frame could not be decoded (pcm is then silence). */
bool vocoder_decode(const uint8_t ambe[9], int16_t pcm[160]);
