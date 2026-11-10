#pragma once
/* The D-STAR station: one thread links to a reflector (DExtra/DCS) or acts as the radio for RS-MS3W (JARL
 * network, terminal mode, over a com0com pair), plays received calls (software AMBE, adaptive jitter buffer)
 * and, while PTT is on, encodes the microphone and transmits. Half duplex: received streams are ignored while
 * transmitting. Used by the GUI and by the headless test mode. */
#include <stdbool.h>
#include <stdint.h>
#include "refl.h"

#define LASTHEARD_N 20

/* MODE_LOCAL: no network at all - with a radio on radio_port, our transmissions go to the radio only
 * (software encoder heard through the radio's own AMBE chip) and the radio's transmissions are recorded. */
typedef enum { MODE_REFLECTOR, MODE_RSMS3W, MODE_LOCAL } engine_mode_t;

typedef struct {
    engine_mode_t mode;
    char com_port[16];             /* MODE_RSMS3W: our end of the com0com pair (RS-MS3W uses the other), e.g. COM21 */
    char host[128];
    uint16_t port;                 /* 0 = protocol default */
    refl_cfg_t refl;
    char ur[9], suffix[5], message[21];
    int mic_device, spk_device;    /* -1 = Windows' default */
    unsigned jitter_ms;            /* playout target, e.g. 300 */
    float tx_gain_db, rx_gain_db;
    unsigned tot_s;                /* transmit time-out, e.g. 180 */
    char wav_dir[260];             /* "" = do not save received calls */
    char tx_wav[260];              /* tests: transmit this WAV (8 kHz mono 16 bit) instead of the microphone */
    int tx_wav_noise_ms;           /* tests: its first ms stand for the room noise heard before PTT (gate seed) */
    bool no_speaker;               /* tests */
    /* A real radio (ID-31 etc. in terminal mode) on its own COM port, dstar_pc acting as its PC (like RS-MS3W):
     * reference AMBE chip for listening and a source of genuine AMBE. "" = none. */
    char radio_port[16];           /* e.g. COM15 */
    bool radio_play_rx;            /* calls heard from the network are also played by the radio */
    bool radio_monitor_tx;         /* our own (software-encoded) transmissions are also sent to the radio */
    bool radio_to_net;             /* the radio's own transmissions (its PTT) go out on the reflector */
    char vocoder[80];              /* where encoding runs: "" = built in, "192.168.0.100[:2460]" = ESP32 over UDP */
    char tune[256];                /* encoder tuning, "id=value,..." as the DV3000 private F2 command (main/dv3000_protocol.c) */
    /* Telegram: each received call (and, if asked, our own transmissions) is sent as a WAV to a chat.
     * "" token = off. tg_to_me_only: only calls whose UR is our callsign (any module). */
    char tg_token[128], tg_chat[64];
    bool tg_to_me_only, tg_own_tx;
    unsigned tg_min_ms;            /* shorter calls are not sent (a key-up, a kerchunk), e.g. 1000 */
    /* Telegram -> D-STAR: voice messages / WAV from tg_chat only are transmitted (tg_remote.c). */
    bool tg_remote;
    bool tg_no_send;               /* only receive from Telegram: do not upload calls (the token is for tg_remote) */
    bool tg_no_confirm;            /* false: a [送信] [やめる] question on the phone before each one */
} engine_cfg_t;

typedef enum { LINK_OFF, LINK_CONNECTING, LINK_UP, LINK_REFUSED } link_state_t;
typedef enum { RADIO_NONE, RADIO_WAITING, RADIO_UP, RADIO_TX } radio_state_t;

typedef struct {
    char time[9], call[14], ur[9], rpt1[9];
    float seconds;
} heard_t;

typedef struct {
    link_state_t link;
    bool tx, rx;
    float tx_seconds;
    char rx_call[14], rx_ur[9], rx_rpt1[9], rx_msg[21];
    float mic_dbfs, rx_dbfs;       /* level of the last 20 ms, -99 = silence */
    heard_t heard[LASTHEARD_N];    /* newest first */
    int heard_n;
    uint32_t tx_frames_total, rx_calls_total;
    radio_state_t radio;
    char radio_call[14];           /* who is on the radio's PTT */
    float radio_seconds;
} engine_status_t;

typedef void (*engine_log_fn)(const char *line);

void engine_default_cfg(engine_cfg_t *c);
bool engine_start(const engine_cfg_t *c, engine_log_fn log);   /* connects; false if the audio/codec/socket failed */
void engine_stop(void);                                         /* ends a transmission, unlinks, waits */
bool engine_running(void);
void engine_set_ptt(bool on);
void engine_set_ur(const char *ur);                             /* UR for the next transmission (running only) */
void engine_set_tune(const char *spec);                         /* applies "id=value,..." between frames (running only) */
void engine_get_status(engine_status_t *s);

/* A transmission from a file (Telegram): waits until nothing is heard or sent for a moment, then sends the
 * PCM (8 kHz mono, taken over) as a normal transmission (UR, message, TOT as for PTT). One at a time. */
typedef enum { REM_NONE, REM_WAITING, REM_SENDING, REM_DONE, REM_FAILED } remote_state_t;
bool engine_remote_tx(int16_t *pcm, uint32_t samples, unsigned id);   /* false: not running or one pending */
remote_state_t engine_remote_state(unsigned *id, float *seconds, char *why, size_t why_n);
void engine_remote_cancel(void);
void engine_target(char *out, size_t n);      /* "XLX080 B, UR CQCQCQ" / "RS-MS3W (JARL), UR /JP4YEFA" */
