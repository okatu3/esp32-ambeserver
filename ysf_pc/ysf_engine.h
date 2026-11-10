#pragma once
/* The YSF (C4FM) station: one thread links to a YSF reflector (YSFP polls every 5 s), plays received DN and VW calls
 * (AMBE+2 2450 decoded here, adaptive jitter buffer of vradio/audio_win.c) and, while PTT is on, encodes the
 * microphone with the firmware's encoder chain in 2450 mode (noise gate, noise reduction, equaliser, limiter)
 * and sends V/D mode 2 frames (header, 5 x 20 ms per frame, terminator). Half duplex: received streams are
 * ignored while transmitting. Used by the window (ysf_gui.c) and the command line (ysf_cli.c). */
#include <stdbool.h>
#include <stdint.h>

#define YE_HEARD_N 20

typedef struct {
    char host[128];
    uint16_t port;                 /* 0 = 42000 */
    char callsign[11];             /* e.g. "JG4VMJ" */
    char radio_id[6];              /* 5 characters shown as the radio ID, "" = "*****" */
    unsigned dgid;                 /* DG-ID of our transmissions, 0 = everyone */
    int mic_device, spk_device;    /* -1 = Windows' default */
    unsigned jitter_ms;            /* playout target, e.g. 300 */
    float tx_gain_db, rx_gain_db;
    unsigned tot_s;                /* transmit time-out, e.g. 180 */
    char wav_dir[260];             /* "" = do not save received calls */
    char tx_wav[260];              /* tests: transmit this WAV (8 kHz mono 16 bit) instead of the microphone */
    int tx_wav_noise_ms;           /* tests: its first ms stand for the room noise before PTT (gate seed) */
    bool no_speaker;               /* tests */
    char tune[256];                /* encoder tuning "id=value,..." (DV3000 private F2, main/dv3000_protocol.c) */
} ye_cfg_t;

typedef enum { YL_OFF, YL_CONNECTING, YL_UP } ye_link_t;

typedef struct {
    char time[9], call[11], gateway[11];
    float seconds;
    char mode[4];                  /* "DN", "VW", "VD1", "DAT" */
} ye_heard_t;

typedef struct {
    ye_link_t link;
    bool tx, rx;
    float tx_seconds;
    char rx_call[11], rx_gateway[11], rx_mode[4];
    unsigned rx_dgid;
    float mic_dbfs, rx_dbfs;       /* level of the last 20 ms, -99 = silence */
    unsigned rx_ber_pct;           /* corrected VCH triplets of the call so far, % */
    ye_heard_t heard[YE_HEARD_N];  /* newest first */
    int heard_n;
    uint32_t tx_frames_total, rx_calls_total;
} ye_status_t;

typedef void (*ye_log_fn)(const char *line);

void ye_default_cfg(ye_cfg_t *c);
bool ye_start(const ye_cfg_t *c, ye_log_fn log);   /* false if audio/codec/socket failed */
void ye_stop(void);                                 /* ends a transmission, unlinks, waits */
bool ye_running(void);
void ye_set_ptt(bool on);
void ye_get_status(ye_status_t *s);
