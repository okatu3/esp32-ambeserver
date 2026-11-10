/* ysf_cli: the ysf_pc station without a window, for tests and scripts.
 *
 *   ysf_cli HOST CALLSIGN [options]                   (a YSF reflector, UDP 42000)
 *     --port N           UDP port                       --dgid N      DG-ID of our transmissions (0)
 *     --id XXXXX         radio ID (5 characters)        --time S      stop after S seconds (default: Ctrl+C)
 *     --tx-wav FILE      transmit this WAV (8 kHz mono 16 bit) once, starting --tx-at S seconds after linking
 *     --tx-noise S       its first S seconds stand for the room noise before PTT (seeds the noise gate)
 *     --wav DIR          save received calls            -n            no speaker
 *     --mic N / --spk N  devices (see -l)               --jitter MS   --tx-gain dB   --rx-gain dB
 *     --tune "7=6,20=1"  encoder tuning (DV3000 F2 ids, docs/PROTOCOL.md)
 *   ysf_cli -l           list microphones and speakers
 * A transmission is started here only by --tx-wav: this program has no PTT key. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "mic_win.h"
#include "ysf_engine.h"

static volatile sig_atomic_t s_stop;

static void on_signal(int sig)
{
    (void)sig;
    s_stop = 1;
}

static void log_line(const char *line)
{
    fprintf(stderr, "%s\n", line);
}

int main(int argc, char **argv)
{
    ye_cfg_t c;
    ye_default_cfg(&c);
    double run_s = 0, tx_at = 3;
    if (argc > 1 && strcmp(argv[1], "-l") == 0) {
        fprintf(stderr, "microphones:\n");
        mic_list_devices();
        fprintf(stderr, "speakers:\n");
        audio_list_devices();
        return 0;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: ysf_cli HOST CALLSIGN [--port N] [--dgid N] [--id XXXXX] [--time S] [--tx-wav F]\n"
                        "       [--tx-at S] [--tx-noise S] [--wav DIR] [-n] [--mic N] [--spk N] [--jitter MS]\n"
                        "       [--tx-gain dB] [--rx-gain dB] [--tune \"7=6,20=1\"]\n"
                        "   or: ysf_cli -l\n");
        return 2;
    }
    snprintf(c.host, sizeof(c.host), "%s", argv[1]);
    snprintf(c.callsign, sizeof(c.callsign), "%s", argv[2]);
    for (char *p = c.callsign; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') {
            *p = (char)(*p - 32);
        }
    }
    for (int i = 3; i < argc; ++i) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--port")) { c.port = (uint16_t)atoi(v); ++i; }
        else if (!strcmp(a, "--dgid")) { c.dgid = (unsigned)atoi(v); ++i; }
        else if (!strcmp(a, "--id")) { snprintf(c.radio_id, sizeof(c.radio_id), "%s", v); ++i; }
        else if (!strcmp(a, "--time")) { run_s = atof(v); ++i; }
        else if (!strcmp(a, "--tx-wav")) { snprintf(c.tx_wav, sizeof(c.tx_wav), "%s", v); ++i; }
        else if (!strcmp(a, "--tx-at")) { tx_at = atof(v); ++i; }
        else if (!strcmp(a, "--tx-noise")) { c.tx_wav_noise_ms = (int)(atof(v) * 1000); ++i; }
        else if (!strcmp(a, "--wav")) { snprintf(c.wav_dir, sizeof(c.wav_dir), "%s", v); ++i; }
        else if (!strcmp(a, "-n")) { c.no_speaker = true; }
        else if (!strcmp(a, "--mic")) { c.mic_device = atoi(v); ++i; }
        else if (!strcmp(a, "--spk")) { c.spk_device = atoi(v); ++i; }
        else if (!strcmp(a, "--jitter")) { c.jitter_ms = (unsigned)atoi(v); ++i; }
        else if (!strcmp(a, "--tx-gain")) { c.tx_gain_db = (float)atof(v); ++i; }
        else if (!strcmp(a, "--rx-gain")) { c.rx_gain_db = (float)atof(v); ++i; }
        else if (!strcmp(a, "--tune")) { snprintf(c.tune, sizeof(c.tune), "%s", v); ++i; }
        else { fprintf(stderr, "unknown option %s\n", a); return 2; }
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGINT, on_signal);
    if (!ye_start(&c, log_line)) {
        fprintf(stderr, "cannot start\n");
        return 1;
    }
    DWORD t0 = GetTickCount(), linked_at = 0;
    bool tx_done = false;
    while (!s_stop && ye_running()) {
        Sleep(50);
        ye_status_t st;
        ye_get_status(&st);
        if (st.link == YL_UP && !linked_at) {
            linked_at = GetTickCount();
        }
        if (c.tx_wav[0] && linked_at && !tx_done && GetTickCount() - linked_at > tx_at * 1000) {
            ye_set_ptt(true);                  /* released by the engine when the WAV ends */
            tx_done = true;
        }
        if (run_s > 0 && GetTickCount() - t0 > run_s * 1000) {
            break;
        }
    }
    ye_stop();
    ye_status_t st;
    ye_get_status(&st);
    fprintf(stderr, "totals: %u voice frames transmitted, %u calls received\n", (unsigned)st.tx_frames_total,
            (unsigned)st.rx_calls_total);
    return 0;
}
