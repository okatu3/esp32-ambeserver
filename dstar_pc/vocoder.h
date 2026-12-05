#pragma once
/* Software AMBE for D-STAR: the firmware's main/ambe_codec.c on an unmodified mbelib-neo, behind VERSION 1's
 * audio processing with fixed values (main/audio_pre.c: high-pass, noise gate, noise reduction with automatic
 * equaliser, tone, speech AGC with limiter; a remote encoder does its own). One thread only. Half duplex: the codec state is shared, so do not decode while
 * a transmission is being encoded. */
#include <stdbool.h>
#include <stdint.h>

bool vocoder_init(void);
/* Which software codec runs here, for listening tests: 0 = mbelib-neo (main/ambe_codec.c, the default), 1 =
 * dmr-vocoder (va3bpf/dmr-vocoder's fixed-point C, D-STAR mode; only in a build made with DMR_VOCODER_DIR, see
 * README). The encoder choice is for "built in" only: a remote DV3000 encodes itself. Set before a transmission
 * or a call; false = dmr-vocoder asked for but not built in (mbelib-neo is used). */
enum { VOCODER_MBELIB_NEO = 0, VOCODER_DMR_VOCODER = 1 };
bool vocoder_set_engines(int encoder, int decoder);
bool vocoder_have_dmr_vocoder(void);
const char *vocoder_engine_name(int engine);
/* Where encoding runs: "" = here (built in), "192.168.0.100" / "udp:HOST[:PORT]" = a DV3000 over UDP (the ESP32
 * AMBE server, pc_server; port 2460), "COM5" = a DV3000 over USB (the ESP32-S3 in USB mode). The reset then goes
 * there too, and the AMBE of a frame comes back vocoder_latency_frames() frames later. Decoding always runs here. false = no answer (logged). */
bool vocoder_connect(const char *server, void (*log)(const char *line));
void vocoder_disconnect(void);
int vocoder_latency_frames(void);
unsigned vocoder_lost(void);          /* remote answers given up on since the transmission started */
/* Before a transmission: resets the encoder (like DV3000 PKT_RESET). */
void vocoder_tx_start(void);
/* Right after vocoder_tx_start: the microphone just before PTT (whole frames), so the noise gate starts at the
 * room's noise level (audio_pre_seed_noise). Nothing with a remote encoder. */
void vocoder_seed_noise(const int16_t *pcm, int frames);
/* 160 samples (20 ms, 8 kHz) -> 9 bytes D-STAR AMBE. */
void vocoder_encode(const int16_t pcm[160], uint8_t ambe[9]);
/* Before a received call: fresh decoder history. */
void vocoder_rx_start(void);
/* 9 bytes -> 160 samples; false when the frame could not be decoded (pcm is then silence). */
bool vocoder_decode(const uint8_t ambe[9], int16_t pcm[160]);
