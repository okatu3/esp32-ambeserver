/* vradio: the virtual radio on a COM port for RS-MS3W (DESIGN.md section 3).
 * Receive only: it answers the link (polls, pings, ACKs) so RS-MS3W sees a connected radio, shows the calls
 * RS-MS3W delivers, decodes their AMBE with the same software codec as pc_server (stage 3) and plays them.
 * It never transmits (no PTT) until the licence question in DESIGN.md section 4 is settled.
 *
 *   vradio [-p COM21] [-v] [-g dB] [-j ms] [-d device | -n] [-w dir] [-t s] [-l]
 *     -v  also log every poll/ping        -g  output gain in dB (default 0)
 *     -j  jitter buffer before playing (default 300 ms)
 *     -d  speaker number from -l (default: Windows' default output)    -n  no speaker
 *     -w  save every call as a WAV file in this folder                -l  list speakers and exit
 *     -t  stop after this many seconds (tests)
 * RS-MS3W is set to the other end of the com0com pair (COM20). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <math.h>
#include <mmsystem.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ambe_codec.h"
#include "audio_win.h"
#include "dstar.h"
#include "itap_radio.h"
#include "serial_win.h"
#include "wav.h"

#define LINK_LOST_MS 5000      /* RS-MS3W pings about every 1.1 s, but not while the radio sends */
#define CALL_END_MS  500       /* a call without an end frame is over after this silence */

static serial_port_t *s_port;
static itap_radio_t s_radio;
static volatile sig_atomic_t s_stop;
static bool s_verbose;
static double s_run_ms;                         /* -t: stop after this long (0 = until Ctrl+C) */
static LARGE_INTEGER s_freq, s_t0;

/* link state */
enum { LINK_WAITING, LINK_POLLED, LINK_CONNECTED } s_link = LINK_WAITING;
static double s_last_rx_ms;

/* the call being heard */
static bool s_in_call;
static dstar_rx_t s_sd;
static unsigned s_frames;
static double s_call_start_ms, s_last_voice_ms;
/* arrival timing of the call's frames: lateness against an ideal 20 ms clock started by the first frame */
static double s_first_frame_ms, s_last_frame_ms, s_late_min, s_late_max, s_late_last, s_gap_max;
static unsigned s_gaps_60;
static audio_stats_t s_at_start;                /* audio counters when the call's first frame came */

/* audio */
static audio_out_t *s_audio;
static float s_gain = 1.0f;
static const char *s_wav_dir;
static wav_t s_wav;
static uint32_t s_decode_errors;

static double now_ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - s_t0.QuadPart) * 1000.0 / (double)s_freq.QuadPart;
}

static void logf_(const char *fmt, ...)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(stderr, "%02u:%02u:%02u.%03u  ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static void port_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    if (!serial_write(s_port, d, n)) {
        logf_("[E] write to the COM port failed");
    }
}

static void on_header(void *ctx, const dstar_header_t *h)
{
    (void)ctx;
    char ur[9], r1[9], r2[9], my[9], sfx[5];
    dstar_get_field(ur, h->ur, 8);
    dstar_get_field(r1, h->rpt1, 8);
    dstar_get_field(r2, h->rpt2, 8);
    dstar_get_field(my, h->my, 8);
    dstar_get_field(sfx, h->suffix, 4);
    /* flag1 bits 2..0 (D-STAR): 0 normal, 1 relay unavailable, 2 no response, 3 ACK, 4 resend, 6 auto reply */
    static const char *const status[8] = { "", " [relay unavailable]", " [no response]", " [ACK]", " [resend]",
                                           " [?]", " [auto reply]", " [repeater control]" };
    logf_("RX  %s%s%s  UR=%s  RPT1=%s  RPT2=%s  flags %02X %02X %02X%s", my, sfx[0] ? "/" : "", sfx, ur, r1, r2,
          h->flag[0], h->flag[1], h->flag[2], status[h->flag[0] & 7]);
    dstar_rx_init(&s_sd);
    s_frames = 0;
    s_in_call = true;
    s_call_start_ms = s_last_voice_ms = now_ms();
    ambe_codec_reset();                         /* each call starts with a fresh decoder history */
    if (s_wav_dir) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char path[MAX_PATH];
        for (char *c = my; *c; ++c) {
            if (*c == '/' || *c == '\\' || *c == ' ') {
                *c = '_';
            }
        }
        snprintf(path, sizeof(path), "%s\\%04u%02u%02u_%02u%02u%02u_%s.wav", s_wav_dir, st.wYear, st.wMonth,
                 st.wDay, st.wHour, st.wMinute, st.wSecond, my[0] ? my : "unknown");
        if (wav_open(&s_wav, path) != 0) {
            logf_("[W] cannot write %s", path);
        }
    }
}

static void end_call(const char *why)
{
    char msg[DSTAR_MSG_LEN + 1];
    dstar_rx_message(&s_sd, msg);
    logf_("RX  end (%s): %u frames, %.1f s%s%s%s", why, s_frames, s_frames * 0.02, msg[0] ? ", message \"" : "",
          msg, msg[0] ? "\"" : "");
    s_in_call = false;
    if (s_frames > 1) {
        /* spread = how far the frames drifted from an even 20 ms pace; final = where the last frame ended up:
         * final close to spread means a slow sender (drift), final close to 0 means only jitter */
        logf_("    arrival: average %.2f ms per frame, longest gap %.0f ms, %u gaps over 60 ms, spread %.0f ms, "
              "final %+.0f ms", (s_last_frame_ms - s_first_frame_ms) / (s_frames - 1), s_gap_max, s_gaps_60,
              s_late_max - s_late_min, s_late_last);
    }
    if (s_audio) {
        audio_end_of_call(s_audio);
        const audio_stats_t *as = audio_stats(s_audio);
        logf_("    audio: %u ms still to play, underruns %u, pauses stretched %u / shortened %u (frames), dropped %u, "
              "decode errors %u", audio_queued_ms(s_audio), (unsigned)(as->underruns - s_at_start.underruns),
              (unsigned)(as->stretched - s_at_start.stretched), (unsigned)(as->skipped - s_at_start.skipped),
              (unsigned)as->dropped, (unsigned)s_decode_errors);
    }
    wav_close(&s_wav);
}

static void on_voice(void *ctx, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq, bool end)
{
    (void)ctx;
    (void)seq;
    if (!s_in_call) {
        return;
    }
    double t = now_ms();
    if (end) {
        s_last_voice_ms = t;
        end_call("end frame");
        return;
    }
    if (s_frames == 0) {
        s_first_frame_ms = t;
        s_late_min = s_late_max = s_late_last = s_gap_max = 0.0;
        s_gaps_60 = 0;
        if (s_audio) {
            s_at_start = *audio_stats(s_audio);
        }
    } else {
        double gap = t - s_last_voice_ms;
        double late = t - (s_first_frame_ms + 20.0 * s_frames);
        s_late_last = late;
        s_gap_max = gap > s_gap_max ? gap : s_gap_max;
        s_gaps_60 += gap > 60.0;
        s_late_min = late < s_late_min ? late : s_late_min;
        s_late_max = late > s_late_max ? late : s_late_max;
    }
    s_last_voice_ms = s_last_frame_ms = t;
    s_frames++;
    dstar_rx_frame(&s_sd, frame);

    int16_t pcm[AUDIO_FRAME];
    if (!ambe_decode_dstar(frame, pcm)) {       /* the first 9 bytes are the AMBE */
        memset(pcm, 0, sizeof(pcm));
        s_decode_errors++;
    }
    if (s_gain != 1.0f) {
        for (int i = 0; i < AUDIO_FRAME; ++i) {
            float v = (float)pcm[i] * s_gain;
            pcm[i] = (int16_t)(v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v));
        }
    }
    if (s_audio) {
        audio_push(s_audio, pcm);
    }
    wav_write(&s_wav, pcm, AUDIO_FRAME);
}

static void on_unknown(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    char hex[3 * 48 + 1] = "";
    for (size_t i = 0; i < n && i < 48; ++i) {
        snprintf(hex + 3 * i, 4, " %02X", d[i]);
    }
    logf_("[W] not understood from RS-MS3W (%u bytes):%s", (unsigned)n, hex);
}

static void on_signal(int sig)
{
    (void)sig;
    s_stop = 1;
}

int main(int argc, char **argv)
{
    const char *port = "COM21";
    int device = -1;
    unsigned prebuffer_ms = 300;          /* 100 ms gave 22 underruns on a Peanut call via XRF080 */
    bool speaker = true;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = argv[++i];
        } else if (strcmp(argv[i], "-v") == 0) {
            s_verbose = true;
        } else if (strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
            s_gain = powf(10.0f, (float)atof(argv[++i]) / 20.0f);
        } else if (strcmp(argv[i], "-j") == 0 && i + 1 < argc) {
            prebuffer_ms = (unsigned)atoi(argv[++i]);
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            device = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-n") == 0) {
            speaker = false;
        } else if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) {
            s_wav_dir = argv[++i];
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            s_run_ms = atof(argv[++i]) * 1000.0;     /* for tests: stop by itself (and print the totals) */
        } else if (strcmp(argv[i], "-l") == 0) {
            audio_list_devices();
            return 0;
        } else {
            fprintf(stderr, "usage: vradio [-p COM21] [-v] [-g dB] [-j ms] [-d device | -n] [-w dir] [-t s] [-l]\n");
            return 2;
        }
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    QueryPerformanceFrequency(&s_freq);
    QueryPerformanceCounter(&s_t0);
    timeBeginPeriod(1);
    signal(SIGINT, on_signal);

    if (!ambe_codec_init()) {
        return 1;
    }
    if (speaker) {
        s_audio = audio_open(device, prebuffer_ms);
        if (!s_audio) {
            return 1;
        }
    }
    s_port = serial_open(port);
    if (!s_port) {
        return 1;
    }
    itap_callbacks_t cb = { port_write, on_header, on_voice, on_unknown, NULL };
    itap_init(&s_radio, &cb);
    logf_("vradio on %s (receive only). Set RS-MS3W to the other port of the pair. Ctrl+C to stop.", port);
    logf_("speaker %s, jitter buffer %u ms, gain %.1f dB%s%s", s_audio ? "on" : "off", prebuffer_ms,
          20.0f * log10f(s_gain), s_wav_dir ? ", saving calls to " : "", s_wav_dir ? s_wav_dir : "");

    uint32_t polls = 0, pings = 0;
    while (!s_stop) {
        uint8_t buf[512];
        int n = serial_read(s_port, buf, sizeof(buf), 5);
        double t = now_ms();
        if (n < 0) {
            logf_("[E] read from the COM port failed");
            Sleep(100);
            continue;
        }
        if (n > 0) {
            itap_feed(&s_radio, buf, (size_t)n);
            s_last_rx_ms = t;
        }
        const itap_stats_t *st = &s_radio.st;
        if (st->polls != polls) {
            if (s_link == LINK_WAITING) {
                logf_("RS-MS3W is polling; answering");
                s_link = LINK_POLLED;
            } else if (s_verbose) {
                logf_("poll %u", (unsigned)st->polls);
            }
            polls = st->polls;
        }
        if (st->pings != pings) {
            if (s_link != LINK_CONNECTED) {
                logf_("CONNECTED: RS-MS3W pings, the radio answers (after %u polls)", (unsigned)st->polls);
                s_link = LINK_CONNECTED;
            } else if (s_verbose) {
                logf_("ping %u", (unsigned)st->pings);
            }
            pings = st->pings;
        }
        if (s_link != LINK_WAITING && t - s_last_rx_ms > LINK_LOST_MS && !s_in_call) {
            logf_("link lost: nothing from RS-MS3W for %d s (closed or stopped?)", LINK_LOST_MS / 1000);
            s_link = LINK_WAITING;
        }
        if (s_in_call && t - s_last_voice_ms > CALL_END_MS) {
            end_call("no end frame");
        }
        if (s_audio) {
            audio_pump(s_audio);
        }
        if (s_run_ms > 0 && t > s_run_ms) {
            break;
        }
    }
    const itap_stats_t *st = &s_radio.st;
    logf_("stopped. polls %u, pings %u, calls %u (%u frames), not understood %u", (unsigned)st->polls,
          (unsigned)st->pings, (unsigned)st->headers_in, (unsigned)st->voice_in, (unsigned)st->unknown);
    if (s_audio) {
        const audio_stats_t *as = audio_stats(s_audio);
        logf_("audio: %u frames played, %u underruns, deepest buffer %u ms, decode errors %u",
              (unsigned)as->frames_played, (unsigned)as->underruns, (unsigned)as->max_queue_ms,
              (unsigned)s_decode_errors);
        audio_close(s_audio);
    }
    wav_close(&s_wav);
    serial_close(s_port);
    timeEndPeriod(1);
    return 0;
}
