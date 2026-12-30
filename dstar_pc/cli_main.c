/* dstar_cli: the dstar_pc station without a window, for tests and scripts.
 *
 *   dstar_cli HOST REFLECTOR MODULE MYCALL [options]          (a reflector, DExtra or DCS)
 *   dstar_cli --rsms3w COM21 MYCALL [options]                 (the radio for RS-MS3W on a com0com pair: JARL network)
 *     --proto dcs        DCS instead of DExtra          --port N      UDP port
 *     --mymod D          our module letter              --ur CQCQCQ   --suffix XXXX   --msg "20 characters"
 *     --time S           stop after S seconds (default: until Ctrl+C)
 *     --tx-wav FILE      transmit this WAV (8 kHz mono 16 bit) once, starting --tx-at S seconds after linking
 *     --encoder HOST[:PORT]  encode on a DV3000 over UDP (the ESP32 AMBE server, pc_server; port 2460) instead
 *                        of here. Decoding stays here. COMx = a DV3000 over USB (S3).
 *     --encoder mbe-rs   encode here with the mbe-rs encoder instead of mbelib-neo (only in a build with Rust; 3 frames
 *                        more delay). --encoder mbelib is the default built-in encoder.
 *     --encoder dmr-vocoder / --decoder dmr-vocoder   va3bpf/dmr-vocoder (only in a build with DMR_VOCODER_DIR)
 *     --dv3000 HOST|COMx  the ESP32 (DV3000) for --encoder esp32 / --decoder esp32 (--encoder HOST sets it too)
 *     --decoder NAME     the decoder for received AMBE: mbelib (default, mbelib-neo) or mbe-rs (only in a build
 *                        with Rust; otherwise mbelib-neo is used and a warning is logged). Encoding is unchanged.
 *     --tx-noise S       its first S seconds stand for the room noise heard before PTT (seeds the noise gate,
 *                        as the window does with the last second of the microphone); still sent
 *     --no-rx-filter     received voice exactly as decoded (without the post-filter, post_filter.h)
 *     --no-rx-hf         no restored high band (hf_restore.h)
 *     --wav DIR          save received calls          -n            no speaker
 *     --mic N / --spk N  devices (see -l)              --jitter MS   --tx-gain dB   --rx-gain dB
 *     -l                 list microphones and speakers
 *   dstar_cli --local MYCALL --radio COM15 [options]         (no network: our transmissions go to the radio only)
 *     --radio COMx       a real radio (ID-31 ...) in terminal mode, dstar_pc acting as its PC (RS-MS3W closed)
 *     --radio-monitor    also send our own transmissions to the radio (hear the software encoder on its chip)
 *     --radio-no-play    do not play received calls on the radio
 *     --radio-no-net     do not pass the radio's own transmissions to the reflector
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
                        "   radio: [--radio COMx] [--radio-monitor] [--radio-no-play] [--radio-no-net]  encoder: [--encoder 192.168.0.100 | mbe-rs | dmr-vocoder | esp32]\n"
                        "   decoder: [--decoder mbelib | mbe-rs | dmr-vocoder | esp32]  [--dv3000 192.168.0.100 | COM5]  [--no-rx-filter] [--no-rx-hf]\n"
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
        else if (!strcmp(a, "--encoder")) {
            if (!_stricmp(v, "mbe-rs") || !_stricmp(v, "mbers")) { c.encoder = 1; }
            else if (!_stricmp(v, "dmr-vocoder") || !_stricmp(v, "dv")) { c.encoder = 2; }
            else if (!_stricmp(v, "mbelib") || !_stricmp(v, "mbelib-neo")) { c.encoder = 0; }
            else if (!_stricmp(v, "esp32") || !_stricmp(v, "dv3000")) { c.encoder = 3; }      /* at --dv3000 */
            else { snprintf(c.vocoder, sizeof(c.vocoder), "%s", v); c.encoder = 3; }
            ++i;
        }
        else if (!strcmp(a, "--dv3000")) { snprintf(c.vocoder, sizeof(c.vocoder), "%s", v); ++i; }
        else if (!strcmp(a, "--decoder")) {
            if (!_stricmp(v, "mbe-rs") || !_stricmp(v, "mbers") || !strcmp(v, "1")) { c.decoder = 1; }
            else if (!_stricmp(v, "dmr-vocoder") || !_stricmp(v, "dv") || !strcmp(v, "2")) { c.decoder = 2; }
            else if (!_stricmp(v, "esp32") || !_stricmp(v, "dv3000") || !strcmp(v, "3")) { c.decoder = 3; }
            else if (!_stricmp(v, "mbelib") || !_stricmp(v, "mbelib-neo") || !strcmp(v, "0")) { c.decoder = 0; }
            else { fprintf(stderr, "--decoder: mbelib, mbe-rs, dmr-vocoder or esp32, not \"%s\"\n", v); return 2; }
            ++i;
        }
        else if (!strcmp(a, "--tx-noise")) { c.tx_wav_noise_ms = (int)(atof(v) * 1000); ++i; }
        else if (!strcmp(a, "--wav")) { snprintf(c.wav_dir, sizeof(c.wav_dir), "%s", v); ++i; }
        else if (!strcmp(a, "--no-rx-filter")) { c.rx_filter = false; }
        else if (!strcmp(a, "--no-rx-hf")) { c.rx_hf = false; }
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
        else { fprintf(stderr, "unknown option %s\n", a); return 2; }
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
    engine_status_t st;
    engine_get_status(&st);
    fprintf(stderr, "totals: %u frames transmitted, %u calls received\n", (unsigned)st.tx_frames_total,
            (unsigned)st.rx_calls_total);
    return 0;
}
