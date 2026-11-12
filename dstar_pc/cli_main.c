/* dstar_cli: the dstar_pc station without a window, for tests and scripts.
 *
 *   dstar_cli HOST REFLECTOR MODULE MYCALL [options]          (a reflector, DExtra or DCS)
 *   dstar_cli --rsms3w COM21 MYCALL [options]                 (the radio for RS-MS3W on a com0com pair: JARL network)
 *     --proto dcs        DCS instead of DExtra          --port N      UDP port
 *     --mymod D          our module letter              --ur CQCQCQ   --suffix XXXX   --msg "20 characters"
 *     --time S           stop after S seconds (default: until Ctrl+C)
 *     --tx-wav FILE      transmit this WAV (8 kHz mono 16 bit) once, starting --tx-at S seconds after linking
 *     --encoder HOST[:PORT]  encode on a DV3000 over UDP (the ESP32 AMBE server, pc_server; port 2460) instead
 *                        of here; tuning goes there too. Decoding stays here. COMx = a DV3000 over USB (S3).
 *     --tx-noise S       its first S seconds stand for the room noise heard before PTT (seeds the noise gate,
 *                        as the window does with the last second of the microphone); still sent
 *     --wav DIR          save received calls          -n            no speaker
 *     --mic N / --spk N  devices (see -l)              --jitter MS   --tx-gain dB   --rx-gain dB
 *     -l                 list microphones and speakers
 *   dstar_cli --local MYCALL --radio COM15 [options]         (no network: our transmissions go to the radio only)
 *     --radio COMx       a real radio (ID-31 ...) in terminal mode, dstar_pc acting as its PC (RS-MS3W closed)
 *     --radio-monitor    also send our own transmissions to the radio (hear the software encoder on its chip)
 *     --radio-no-play    do not play received calls on the radio
 *     --radio-no-net     do not pass the radio's own transmissions to the reflector
 *     --tune "7=6,20=1"  encoder tuning (DV3000 F2 ids, docs/PROTOCOL.md)
 *     --tg-token T --tg-chat ID   send each received call to Telegram as a WAV (or set DSTAR_TG_TOKEN / DSTAR_TG_CHAT)
 *     --tg-to-me         only calls whose UR is MYCALL    --tg-own-tx   our transmissions too
 *     --tg-min S         calls shorter than S seconds are not sent (default 1)
 *     --tg-remote        voice messages / WAV from that chat are transmitted (after [送信] on the phone)
 *     --tg-no-confirm    ... without asking            --tg-no-send  do not upload calls (only --tg-remote)
 * A transmission needs a microphone (or --tx-wav) and is started here only by --tx-wav: this program has no PTT key. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "engine.h"
#include "version.h"
#include "telegram.h"
#include "mic_win.h"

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
    engine_cfg_t c;
    engine_default_cfg(&c);
    double run_s = 0, tx_at = 3;
    if (argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)) {
        printf("dstar_cli %s (built %s %s)\n", DSTAR_PC_VERSION, __DATE__, __TIME__);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "-l") == 0) {
        fprintf(stderr, "microphones:\n");
        mic_list_devices();
        fprintf(stderr, "speakers:\n");
        audio_list_devices();
        return 0;
    }
    int first_opt;
    if (argc >= 3 && strcmp(argv[1], "--local") == 0) {
        c.mode = MODE_LOCAL;
        snprintf(c.refl.mycall, sizeof(c.refl.mycall), "%s", argv[2]);
        first_opt = 3;
    } else if (argc >= 4 && strcmp(argv[1], "--rsms3w") == 0) {
        /* dstar_cli --rsms3w COM21 MYCALL [options]: the radio for RS-MS3W (JARL network, terminal mode) */
        c.mode = MODE_RSMS3W;
        snprintf(c.com_port, sizeof(c.com_port), "%s", argv[2]);
        snprintf(c.refl.mycall, sizeof(c.refl.mycall), "%s", argv[3]);
        first_opt = 4;
    } else if (argc >= 5) {
        snprintf(c.host, sizeof(c.host), "%s", argv[1]);
        snprintf(c.refl.reflector, sizeof(c.refl.reflector), "%s", argv[2]);
        c.refl.module = argv[3][0];
        snprintf(c.refl.mycall, sizeof(c.refl.mycall), "%s", argv[4]);
        first_opt = 5;
    } else {
        fprintf(stderr, "usage: dstar_cli HOST REFLECTOR MODULE MYCALL [--proto dcs] [--port N] [--mymod D] [--ur U]\n"
                        "       [--suffix S] [--msg M] [--time S] [--tx-wav F] [--tx-at S] [--tx-noise S] [--wav DIR] [-n]\n"
                        "       [--mic N] [--spk N] [--jitter MS] [--tx-gain dB] [--rx-gain dB]\n"
                        "   or: dstar_cli --rsms3w COM21 MYCALL [--ur /JP4YEFA] [same options]\n"
                        "   or: dstar_cli --local MYCALL --radio COM15 [same options]\n"
                        "   radio: [--radio COMx] [--radio-monitor] [--radio-no-play] [--radio-no-net]  tuning: [--tune \"7=6,20=1\"] [--encoder 192.168.0.100]\n"
                        "   Telegram: [--tg-token T --tg-chat ID] [--tg-to-me] [--tg-own-tx] [--tg-min S] [--tg-remote] [--tg-no-confirm] [--tg-no-send]\n"
                        "   or: dstar_cli -l\n"
                        "   or: dstar_cli --version\n");
        return 2;
    }
    for (int i = first_opt; i < argc; ++i) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--proto")) { c.refl.proto = !strcmp(v, "dcs") ? REFL_DCS : REFL_DEXTRA; ++i; }
        else if (!strcmp(a, "--port")) { c.port = (uint16_t)atoi(v); ++i; }
        else if (!strcmp(a, "--mymod")) { c.refl.mymod = v[0]; ++i; }
        else if (!strcmp(a, "--ur")) { snprintf(c.ur, sizeof(c.ur), "%s", v); ++i; }
        else if (!strcmp(a, "--suffix")) { snprintf(c.suffix, sizeof(c.suffix), "%s", v); ++i; }
        else if (!strcmp(a, "--msg")) { snprintf(c.message, sizeof(c.message), "%s", v); ++i; }
        else if (!strcmp(a, "--time")) { run_s = atof(v); ++i; }
        else if (!strcmp(a, "--tx-wav")) { snprintf(c.tx_wav, sizeof(c.tx_wav), "%s", v); ++i; }
        else if (!strcmp(a, "--tx-at")) { tx_at = atof(v); ++i; }
        else if (!strcmp(a, "--encoder")) { snprintf(c.vocoder, sizeof(c.vocoder), "%s", v); ++i; }
        else if (!strcmp(a, "--tx-noise")) { c.tx_wav_noise_ms = (int)(atof(v) * 1000); ++i; }
        else if (!strcmp(a, "--wav")) { snprintf(c.wav_dir, sizeof(c.wav_dir), "%s", v); ++i; }
        else if (!strcmp(a, "-n")) { c.no_speaker = true; }
        else if (!strcmp(a, "--mic")) { c.mic_device = atoi(v); ++i; }
        else if (!strcmp(a, "--spk")) { c.spk_device = atoi(v); ++i; }
        else if (!strcmp(a, "--jitter")) { c.jitter_ms = (unsigned)atoi(v); ++i; }
        else if (!strcmp(a, "--tx-gain")) { c.tx_gain_db = (float)atof(v); ++i; }
        else if (!strcmp(a, "--rx-gain")) { c.rx_gain_db = (float)atof(v); ++i; }
        else if (!strcmp(a, "--radio")) { snprintf(c.radio_port, sizeof(c.radio_port), "%s", v); ++i; }
        else if (!strcmp(a, "--radio-monitor")) { c.radio_monitor_tx = true; }
        else if (!strcmp(a, "--radio-no-play")) { c.radio_play_rx = false; }
        else if (!strcmp(a, "--radio-no-net")) { c.radio_to_net = false; }
        else if (!strcmp(a, "--tune")) { snprintf(c.tune, sizeof(c.tune), "%s", v); ++i; }
        else if (!strcmp(a, "--tg-token")) { snprintf(c.tg_token, sizeof(c.tg_token), "%s", v); ++i; }
        else if (!strcmp(a, "--tg-chat")) { snprintf(c.tg_chat, sizeof(c.tg_chat), "%s", v); ++i; }
        else if (!strcmp(a, "--tg-to-me")) { c.tg_to_me_only = true; }
        else if (!strcmp(a, "--tg-own-tx")) { c.tg_own_tx = true; }
        else if (!strcmp(a, "--tg-min")) { c.tg_min_ms = (unsigned)(atof(v) * 1000); ++i; }
        else if (!strcmp(a, "--tg-remote")) { c.tg_remote = true; }
        else if (!strcmp(a, "--tg-no-confirm")) { c.tg_no_confirm = true; }
        else if (!strcmp(a, "--tg-no-send")) { c.tg_no_send = true; }
        else { fprintf(stderr, "unknown option %s\n", a); return 2; }
    }
    if (!c.tg_token[0] && getenv("DSTAR_TG_TOKEN")) {     /* (keeps the token off the command line) */
        snprintf(c.tg_token, sizeof(c.tg_token), "%s", getenv("DSTAR_TG_TOKEN"));
    }
    if (!c.tg_chat[0] && getenv("DSTAR_TG_CHAT")) {
        snprintf(c.tg_chat, sizeof(c.tg_chat), "%s", getenv("DSTAR_TG_CHAT"));
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGINT, on_signal);
    if (!engine_start(&c, log_line)) {
        fprintf(stderr, "cannot start\n");
        return 1;
    }
    DWORD t0 = GetTickCount(), linked_at = 0;
    bool tx_done = false;
    while (!s_stop && engine_running()) {
        Sleep(50);
        engine_status_t st;
        engine_get_status(&st);
        if (st.link == LINK_UP && !linked_at) {
            linked_at = GetTickCount();
        }
        if (c.tx_wav[0] && linked_at && !tx_done && GetTickCount() - linked_at > tx_at * 1000) {
            engine_set_ptt(true);              /* released by the engine when the WAV ends */
            tx_done = true;
        }
        if (run_s > 0 && GetTickCount() - t0 > run_s * 1000) {
            break;
        }
    }
    engine_stop();
    tg_flush(60000);                           /* uploads still on their way */
    engine_status_t st;
    engine_get_status(&st);
    fprintf(stderr, "totals: %u frames transmitted, %u calls received\n", (unsigned)st.tx_frames_total,
            (unsigned)st.rx_calls_total);
    return 0;
}
