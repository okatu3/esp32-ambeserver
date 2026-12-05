#pragma once
/* Software AMBE for D-STAR: the firmware's main/ambe_codec.c on an unmodified mbelib-neo, behind VERSION 1's
 * audio processing with fixed values (main/audio_pre.c: high-pass, noise gate, noise reduction with automatic
 * equaliser, tone, speech AGC with limiter; a remote encoder does its own). One thread only. Half duplex: the codec state is shared, so do not decode while
 * a transmission is being encoded. */
#include <stdbool.h>
#include <stdint.h>

bool vocoder_init(void);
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
/* Which decoder turns received AMBE into sound (all decoding: the network, the radio's PTT, the WAV files).
 * Encoding is chosen apart (vocoder_set_encoder). VOCODER_DEC_MBERS is there only when dstar_pc was built with
 * Rust (DSTAR_PC_HAVE_MBE_RS); otherwise vocoder_set_decoder() falls back to mbelib-neo and returns false.
 * Set it between calls (it resets the decoder). */
/* VOCODER_DEC_DMRVOC: va3bpf/dmr-vocoder's fixed-point C, only in a build with DMR_VOCODER_DIR (DSTAR_PC_HAVE_DMRVOC;
 * for one's own listening tests, README). */
/* VOCODER_DEC_REMOTE: the DV3000 given to vocoder_connect (the ESP32 AMBE server) decodes: each frame is sent and
 * its 160 samples awaited (up to 60 ms; silence when late). Needs a connection, else falls back to mbelib-neo. */
typedef enum { VOCODER_DEC_MBELIB = 0, VOCODER_DEC_MBERS = 1, VOCODER_DEC_DMRVOC = 2, VOCODER_DEC_REMOTE = 3 } vocoder_decoder_t;
bool vocoder_decoder_available(vocoder_decoder_t d);
bool vocoder_set_decoder(vocoder_decoder_t d);
vocoder_decoder_t vocoder_decoder(void);
const char *vocoder_decoder_name(vocoder_decoder_t d);
/* Which built-in encoder turns the microphone into AMBE when encoding runs here (vocoder_connect with ""): mbelib-neo
 * or mbe-rs (it looks ahead 3 frames; vocoder_latency_frames() then gives 2, its lag behind mbelib-neo). Both go through the same audio processing
 * (audio_pre). A remote encoder (ESP32) is not affected. VOCODER_ENC_MBERS needs a build with Rust, as the decoder;
 * otherwise vocoder_set_encoder() falls back to mbelib-neo and returns false. Set it between transmissions. */
/* VOCODER_ENC_DMRVOC: dmr-vocoder (one frame of look-ahead), as VOCODER_DEC_DMRVOC. */
/* VOCODER_ENC_REMOTE: the DV3000 given to vocoder_connect encodes (needs a connection). A connection alone (for
 * remote decoding) leaves encoding here unless VOCODER_ENC_REMOTE is set. */
typedef enum { VOCODER_ENC_MBELIB = 0, VOCODER_ENC_MBERS = 1, VOCODER_ENC_DMRVOC = 2, VOCODER_ENC_REMOTE = 3 } vocoder_encoder_t;
bool vocoder_encoder_available(vocoder_encoder_t e);
bool vocoder_set_encoder(vocoder_encoder_t e);
vocoder_encoder_t vocoder_encoder(void);
const char *vocoder_encoder_name(vocoder_encoder_t e);
/* Before a received call: fresh decoder history. */
void vocoder_rx_start(void);
/* 9 bytes -> 160 samples; false when the frame could not be decoded (mbelib-neo: pcm is then silence; mbe-rs:
 * pcm is its repeat or mute of the last good frame). */
bool vocoder_decode(const uint8_t ambe[9], int16_t pcm[160]);
