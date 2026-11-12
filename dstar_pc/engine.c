#include "engine.h"
#include "version.h"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "dstar.h"
#include "itap_host.h"
#include "itap_radio.h"
#include "mic_win.h"
#include "serial_win.h"
#include "telegram.h"
#include "tg_remote.h"
#include "vocoder.h"
#include "wav.h"

#define CONNECT_RETRY_MS  5000
#define KEEPALIVE_MS      3000
#define LINK_TIMEOUT_MS   30000
#define ITAP_LOST_MS      5000      /* RS-MS3W pings about every 1.1 s (not while the radio sends) */
#define STREAM_TIMEOUT_MS 1000

static engine_cfg_t s_cfg;
static engine_log_fn s_log;
static HANDLE s_thread;
static volatile LONG s_stop, s_ptt, s_running;
static CRITICAL_SECTION s_cs;
static char s_ur_new[9];           /* UR changed in the window, taken at the next transmission (under s_cs) */
static char s_tune_new[512];       /* tuning confirmed in the window, applied by the thread (under s_cs) */
static engine_status_t s_st;
static LARGE_INTEGER s_freq;

/* ---- a transmission handed in from Telegram (under s_cs; pcm/pos are read by the thread while sending) */
#define REM_WAIT_MAX_MS  180000   /* give up when the channel is never free for 3 min */
#define REM_QUIET_MS     1500     /* the channel must be quiet this long before we start */
static struct {
    remote_state_t state;
    unsigned id;
    int16_t *pcm;
    uint32_t n, pos;
    double queued;
    float seconds;
    char why[120];
    bool cancel;
} s_rem;
static double s_last_busy;        /* last time something was heard or sent */

static double now_ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)s_freq.QuadPart;
}

static void logf_(const char *fmt, ...)
{
    char line[512];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int n = snprintf(line, sizeof(line), "%02u:%02u:%02u  ", st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
    va_end(ap);
    if (s_log) {
        s_log(line);
    }
}

static float level_dbfs(const int16_t *pcm, int n)
{
    double e = 0;
    for (int i = 0; i < n; ++i) {
        e += (double)pcm[i] * pcm[i];
    }
    double rms = sqrt(e / n);
    return rms < 1.0 ? -99.0f : (float)(20.0 * log10(rms / 32768.0));
}

static void apply_gain(int16_t *pcm, int n, float db)
{
    if (db == 0.0f) {
        return;
    }
    float g = powf(10.0f, db / 20.0f);
    for (int i = 0; i < n; ++i) {
        float v = pcm[i] * g;
        pcm[i] = (int16_t)(v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v));
    }
}

void engine_default_cfg(engine_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->mode = MODE_REFLECTOR;
    strcpy(c->com_port, "COM21");
    c->refl.proto = REFL_DEXTRA;
    c->refl.mymod = 'D';
    c->refl.module = 'A';
    strcpy(c->ur, "CQCQCQ");
    c->mic_device = c->spk_device = -1;
    c->jitter_ms = 300;
    c->tot_s = 180;
    c->radio_play_rx = true;
    c->radio_to_net = true;
    c->tg_min_ms = 1000;
}

static void set_link(link_state_t l)
{
    EnterCriticalSection(&s_cs);
    s_st.link = l;
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- test transmission from a WAV file */
static int16_t *s_wav_pcm;
static size_t s_wav_n, s_wav_pos;
#define PRE_FRAMES 50                      /* microphone kept from before PTT: 1 s */
static int16_t s_pre[PRE_FRAMES * 160];    /* ring of the latest idle frames, for the noise gate's start */
static int s_pre_n, s_pre_at;

/* tests: a .ambe file (9-byte frames, e.g. a radio's own transmission saved with --wav) is sent as it is, so a
 * real chip's coding can be heard through the same path as ours */
static uint8_t *s_file_ambe;
static size_t s_file_ambe_n, s_file_ambe_pos;

static bool load_wav(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    size_t pl = strlen(path);
    if (pl > 5 && _stricmp(path + pl - 5, ".ambe") == 0) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        s_file_ambe_n = sz > 0 ? (size_t)sz / 9 : 0;
        s_file_ambe = malloc(s_file_ambe_n * 9 + 1);
        s_file_ambe_n = fread(s_file_ambe, 9, s_file_ambe_n, f);
        fclose(f);
        s_file_ambe_pos = 0;
        s_wav_n = s_file_ambe_n * 160;           /* silent PCM keeps the real-time pacing of a WAV */
        s_wav_pcm = calloc(s_wav_n + 1, 2);
        return s_file_ambe_n > 0;
    }
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fclose(f);
        return false;
    }
    for (;;) {                                   /* walk the chunks to "data" */
        uint8_t ch[8];
        if (fread(ch, 1, 8, f) != 8) {
            fclose(f);
            return false;
        }
        uint32_t len = ch[4] | (ch[5] << 8) | (ch[6] << 16) | ((uint32_t)ch[7] << 24);
        if (memcmp(ch, "data", 4) == 0) {
            s_wav_n = len / 2;
            s_wav_pcm = malloc(s_wav_n * 2);
            s_wav_n = fread(s_wav_pcm, 2, s_wav_n, f);
            fclose(f);
            return true;
        }
        fseek(f, (long)(len + (len & 1)), SEEK_CUR);
    }
}

/* ---------------------------------------------------------------- transports */
static SOCKET s_sock = INVALID_SOCKET;   /* MODE_REFLECTOR */
static struct sockaddr_in s_to;
static serial_port_t *s_port;            /* MODE_RSMS3W */
static itap_radio_t s_radio;
static serial_port_t *s_rport;           /* a real radio on cfg.radio_port: we are its PC */
static itap_host_t s_rhost;

static bool radio_free(void)              /* the radio can take a call from us now */
{
    return s_rport && itap_host_up(&s_rhost) && !s_rhost.radio_tx;
}

static void udp_send(const uint8_t *p, size_t n)
{
    if (n) {
        sendto(s_sock, (const char *)p, (int)n, 0, (struct sockaddr *)&s_to, sizeof(s_to));
    }
}

static void itap_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    serial_write(s_port, d, n);
}

static void itap_write_radio(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    serial_write(s_rport, d, n);
}

/* ---------------------------------------------------------------- receiving a call */
static audio_out_t *s_spk;
static struct {
    bool active;
    uint16_t sid;
    double first, last, gap_max;
    unsigned frames;
    dstar_rx_t sd;
    wav_t wav;
    audio_stats_t at_start;
    char call[14], ur[9], rpt1[9];
    bool to_radio;                        /* this call is being played by the real radio too */
    unsigned radio_seq;
    int16_t *tg_pcm;                      /* Telegram: the call as played (NULL = not kept) */
    uint32_t tg_n, tg_cap;
    SYSTEMTIME tg_when;
} R;

/* ---------------------------------------------------------------- Telegram */
#define TG_MAX_SAMPLES (8000u * 600u)    /* 10 min per call at most */

static bool tg_on(void) { return s_cfg.tg_token[0] && s_cfg.tg_chat[0] && !s_cfg.tg_no_send; }

static void tg_keep(int16_t **buf, uint32_t *n, uint32_t *cap, const int16_t *pcm)
{
    if (!*buf || *n + 160 > TG_MAX_SAMPLES) {
        return;
    }
    if (*n + 160 > *cap) {
        uint32_t c = *cap * 2 > TG_MAX_SAMPLES ? TG_MAX_SAMPLES : *cap * 2;
        int16_t *p = realloc(*buf, (size_t)c * sizeof(int16_t));
        if (!p) {
            return;
        }
        *buf = p;
        *cap = c;
    }
    memcpy(*buf + *n, pcm, 160 * sizeof(int16_t));
    *n += 160;
}

/* "JO4NIK", "JO4NIK B", "JO4NIK  B" -> "JO4NIK": the callsign without the module (at position 8) */
static void base_call(char *out, const char *in)
{
    size_t n = 0;
    while (in[n] && in[n] != ' ' && n < 7) {
        out[n] = in[n];
        n++;
    }
    out[n] = 0;
}

static bool to_me(const char *ur)
{
    char a[9], b[9];
    base_call(a, ur);
    base_call(b, s_cfg.refl.mycall);
    return a[0] && _stricmp(a, b) == 0;
}

static void tg_where(char *out, size_t n, const char *rpt1)
{
    if (s_cfg.mode == MODE_REFLECTOR) {
        snprintf(out, n, "%s %c", s_cfg.refl.reflector, s_cfg.refl.module);
    } else if (s_cfg.mode == MODE_RSMS3W) {
        snprintf(out, n, "JARL (RS-MS3W)%s%s", rpt1 && rpt1[0] ? ", RPT1 " : "", rpt1 ? rpt1 : "");
    } else {
        snprintf(out, n, "local");
    }
}

/* Hands the kept PCM over (it is freed by the sender). */
static void tg_send_call(int16_t **buf, uint32_t n, const SYSTEMTIME *st, const char *from, const char *ur,
                         const char *rpt1, const char *msg)
{
    char where[64], caption[400], file[80], who[16];
    snprintf(who, sizeof(who), "%s", from[0] ? from : "unknown");
    for (char *c = who; *c; ++c) {
        if (!((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z'))) {
            *c = '_';
        }
    }
    tg_where(where, sizeof(where), rpt1);
    char m[21];
    snprintf(m, sizeof(m), "%s", msg ? msg : "");
    for (char *c = m; *c; ++c) {                  /* the slow-data message: printable ASCII only (UTF-8 caption) */
        if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e) {
            *c = ' ';
        }
    }
    snprintf(caption, sizeof(caption), "%s \xe2\x86\x92 %s\n%s\n%04u-%02u-%02u %02u:%02u:%02u  %.1f s%s%s%s", from, ur,
             where, st->wYear, st->wMonth % 13u, st->wDay % 32u, st->wHour % 24u, st->wMinute % 60u,
             st->wSecond % 60u, n / 8000.0, m[0] ? "\n\"" : "", m, m[0] ? "\"" : "");
    snprintf(file, sizeof(file), "%04u%02u%02u_%02u%02u%02u_%s.wav", st->wYear, st->wMonth % 13u, st->wDay % 32u,
             st->wHour % 24u, st->wMinute % 60u, st->wSecond % 60u, who);
    tg_send_wav(s_cfg.tg_token, s_cfg.tg_chat, *buf, n, caption, file, s_log);
    *buf = NULL;
}

static void rx_finish(const char *why)
{
    if (!R.active) {
        return;
    }
    R.active = false;
    if (R.to_radio) {
        itap_host_send_end(&s_rhost, R.radio_seq + 1);
        R.to_radio = false;
    }
    char msg[21];
    dstar_rx_message(&R.sd, msg);
    wav_close(&R.wav);
    if (R.tg_pcm) {
        if (R.tg_n >= s_cfg.tg_min_ms * 8u && R.tg_n > 0) {
            tg_send_call(&R.tg_pcm, R.tg_n, &R.tg_when, R.call, R.ur, R.rpt1, msg);
        } else {
            logf_("    Telegram: not sent (shorter than %.1f s)", s_cfg.tg_min_ms / 1000.0);
        }
        free(R.tg_pcm);
        R.tg_pcm = NULL;
    }
    unsigned under = 0, stretched = 0;
    if (s_spk) {
        audio_end_of_call(s_spk);
        under = audio_stats(s_spk)->underruns - R.at_start.underruns;
        stretched = audio_stats(s_spk)->stretched - R.at_start.stretched;
    }
    logf_("    end%s: %.1f s%s%s%s, arrival %.1f ms/frame, longest gap %.0f ms, underruns %u, pauses stretched %u",
          why, R.frames * 0.02, msg[0] ? ", \"" : "", msg, msg[0] ? "\"" : "",
          R.frames > 1 ? (R.last - R.first) / R.frames : 0.0, R.gap_max, under, stretched);
    EnterCriticalSection(&s_cs);
    s_st.rx = false;
    s_st.rx_dbfs = -99;
    memmove(&s_st.heard[1], &s_st.heard[0], sizeof(heard_t) * (LASTHEARD_N - 1));
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(s_st.heard[0].time, sizeof(s_st.heard[0].time), "%02u:%02u:%02u", st.wHour % 24u, st.wMinute % 60u,
             st.wSecond % 60u);
    snprintf(s_st.heard[0].call, sizeof(s_st.heard[0].call), "%s", R.call);
    snprintf(s_st.heard[0].ur, sizeof(s_st.heard[0].ur), "%s", R.ur);
    snprintf(s_st.heard[0].rpt1, sizeof(s_st.heard[0].rpt1), "%s", R.rpt1);
    s_st.heard[0].seconds = R.frames * 0.02f;
    if (s_st.heard_n < LASTHEARD_N) {
        s_st.heard_n++;
    }
    LeaveCriticalSection(&s_cs);
}

static void rx_start(const dstar_header_t *h, uint16_t sid, double t)
{
    rx_finish(" (a new call came)");
    char my[9], sfx[5];
    dstar_get_field(my, h->my, 8);
    dstar_get_field(sfx, h->suffix, 4);
    dstar_get_field(R.ur, h->ur, 8);
    dstar_get_field(R.rpt1, h->rpt1, 8);
    snprintf(R.call, sizeof(R.call), "%s%s%s", my, sfx[0] ? "/" : "", sfx);
    R.active = true;
    R.sid = sid;
    R.frames = 0;
    R.first = R.last = t;
    R.gap_max = 0;
    R.to_radio = s_cfg.radio_play_rx && radio_free();
    if (R.to_radio) {
        itap_host_send_header(&s_rhost, h);
    }
    dstar_rx_init(&R.sd);
    vocoder_rx_start();
    if (s_spk) {
        R.at_start = *audio_stats(s_spk);
    }
    free(R.tg_pcm);
    R.tg_pcm = NULL;
    R.tg_n = 0;
    if (tg_on() && (!s_cfg.tg_to_me_only || to_me(R.ur))) {
        R.tg_cap = 8000u * 30u;
        R.tg_pcm = malloc((size_t)R.tg_cap * sizeof(int16_t));
        GetLocalTime(&R.tg_when);
    }
    if (s_cfg.wav_dir[0]) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char path[400];
        for (char *c = my; *c; ++c) {
            if (*c == '/' || *c == '\\' || *c == ' ') {
                *c = '_';
            }
        }
        snprintf(path, sizeof(path), "%s\\%04u%02u%02u_%02u%02u%02u_%s.wav", s_cfg.wav_dir, st.wYear, st.wMonth % 13u,
                 st.wDay % 32u, st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u, my[0] ? my : "unknown");
        wav_open(&R.wav, path);
    }
    /* flag1 bits 2..0 (D-STAR): 1 relay unavailable, 2 no response, 3 ACK, 4 resend, 6 auto reply */
    static const char *const status[8] = { "", "  [relay unavailable]", "  [no response]", "  [ACK]", "  [resend]",
                                           "", "  [auto reply]", "  [repeater control]" };
    EnterCriticalSection(&s_cs);
    s_st.rx = true;
    snprintf(s_st.rx_call, sizeof(s_st.rx_call), "%s", R.call);
    snprintf(s_st.rx_ur, sizeof(s_st.rx_ur), "%s", R.ur);
    snprintf(s_st.rx_rpt1, sizeof(s_st.rx_rpt1), "%s", R.rpt1);
    s_st.rx_msg[0] = 0;
    s_st.rx_calls_total++;
    LeaveCriticalSection(&s_cs);
    logf_("RX  %s  UR=%s  RPT1=%s%s", R.call, R.ur, R.rpt1, status[h->flag[0] & 7]);
}

static void rx_voice(const uint8_t frame[DSTAR_FRAME_LEN], double t)
{
    if (R.frames > 0 && t - R.last > R.gap_max) {
        R.gap_max = t - R.last;
    }
    R.last = t;
    if (R.to_radio) {
        R.radio_seq = R.frames % DSTAR_SUPERFRAME;
        itap_host_send_voice(&s_rhost, frame, R.radio_seq);
    }
    int16_t pcm[160];
    vocoder_decode(frame, pcm);
    apply_gain(pcm, 160, s_cfg.rx_gain_db);
    if (s_spk) {
        audio_push(s_spk, pcm);
    }
    wav_write(&R.wav, pcm, 160);
    tg_keep(&R.tg_pcm, &R.tg_n, &R.tg_cap, pcm);
    s_last_busy = t;
    dstar_rx_frame(&R.sd, frame);
    R.frames++;
    float lv = level_dbfs(pcm, 160);
    char msg[21];
    dstar_rx_message(&R.sd, msg);
    EnterCriticalSection(&s_cs);
    s_st.rx_dbfs = lv;
    snprintf(s_st.rx_msg, sizeof(s_st.rx_msg), "%s", msg);
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- transmitting */
static struct {
    bool active;
    uint16_t sid;
    dstar_header_t h;
    dstar_tx_t sd;
    unsigned seq;
    uint32_t count;
    double start, next;
    bool to_radio;
    wav_t mic;                            /* the microphone as it went into the encoder: replay it with --tx-wav */
    SYSTEMTIME when;
    bool remote;                          /* the source is s_rem (Telegram), not the microphone */
    char base[400];                       /* recordings: "<dir>\<time>_tx" (empty = not saving) */
} T;
/* Kept during a transmission for <time>_tx_ab.wav: stereo, left = what was sent, decoded; right = the input */
#define TX_KEEP_FRAMES 15000              /* 5 min */
static uint8_t s_tx_ambe[TX_KEEP_FRAMES][9];
static int16_t s_tx_pcm[TX_KEEP_FRAMES][160];
static void tx_save_ab(void);

static void tx_start(double t)
{
    if (R.active) {                               /* we take over: stop playing the call being heard */
        rx_finish(" (cut by our transmission)");
    }
    EnterCriticalSection(&s_cs);
    if (s_ur_new[0]) {                            /* the destination was changed while connected */
        memcpy(s_cfg.ur, s_ur_new, sizeof(s_cfg.ur));
        s_ur_new[0] = 0;
    }
    LeaveCriticalSection(&s_cs);
    T.active = true;
    T.sid = (uint16_t)(rand() ^ (rand() << 8));
    T.seq = 0;
    T.count = 0;
    T.start = T.next = t;
    if (s_cfg.mode == MODE_RSMS3W) {
        /* terminal mode, as the ID-31 sends it: RPT1/RPT2 = DIRECT, destination in UR (e.g. /JP4YEFA) */
        memset(T.h.flag, 0, 3);
        dstar_set_field(T.h.rpt1, 8, "DIRECT");
        dstar_set_field(T.h.rpt2, 8, "DIRECT");
        dstar_set_field(T.h.ur, 8, s_cfg.ur[0] ? s_cfg.ur : "CQCQCQ");
        dstar_set_field(T.h.my, 8, s_cfg.refl.mycall);
        dstar_set_field(T.h.suffix, 4, s_cfg.suffix);
        itap_send_header(&s_radio, &T.h);
    } else if (s_cfg.mode == MODE_REFLECTOR) {
        refl_make_header(&s_cfg.refl, s_cfg.ur, s_cfg.suffix, &T.h);
        uint8_t pkt[REFL_MAX_PKT];
        size_t n = refl_tx_header(&s_cfg.refl, T.sid, &T.h, pkt);
        udp_send(pkt, n);                         /* header twice: losing it would lose the whole call */
        udp_send(pkt, n);
    } else {                                      /* MODE_LOCAL: a header the radio shows */
        memset(T.h.flag, 0, 3);
        dstar_set_field(T.h.rpt1, 8, "DIRECT");
        dstar_set_field(T.h.rpt2, 8, "DIRECT");
        dstar_set_field(T.h.ur, 8, s_cfg.ur[0] ? s_cfg.ur : "CQCQCQ");
        dstar_set_field(T.h.my, 8, s_cfg.refl.mycall);
        dstar_set_field(T.h.suffix, 4, s_cfg.suffix[0] ? s_cfg.suffix : "SOFT");
    }
    T.to_radio = radio_free() && (s_cfg.mode == MODE_LOCAL || s_cfg.radio_monitor_tx);
    if (T.to_radio) {
        itap_host_send_header(&s_rhost, &T.h);
    }
    dstar_tx_init(&T.sd, s_cfg.message);
    GetLocalTime(&T.when);
    T.base[0] = 0;
    if (s_cfg.wav_dir[0]) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        snprintf(T.base, sizeof(T.base), "%s\\%04u%02u%02u_%02u%02u%02u_tx", s_cfg.wav_dir, st.wYear, st.wMonth % 13u,
                 st.wDay % 32u, st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u);
        if (!s_cfg.tx_wav[0]) {                  /* (a test WAV is its own input recording) */
            char path[420];
            snprintf(path, sizeof(path), "%s_mic.wav", T.base);
            wav_open(&T.mic, path);
        }
    }
    vocoder_tx_start();
    if (T.remote) {                              /* a phone recording: its quietest 10 frames stand for the room */
        static int16_t pre[10 * 160];
        uint32_t frames = s_rem.n / 160, pick[10];
        float lv[10];
        int k = 0;
        for (uint32_t f = 0; f < frames; ++f) {
            float l = level_dbfs(s_rem.pcm + f * 160, 160);
            int at = -1;
            if (k < 10) {
                at = k++;
            } else {
                int worst = 0;
                for (int i = 1; i < 10; ++i) {
                    worst = lv[i] > lv[worst] ? i : worst;
                }
                at = l < lv[worst] ? worst : -1;
            }
            if (at >= 0) {
                lv[at] = l;
                pick[at] = f;
            }
        }
        for (int i = 0; i < k; ++i) {
            memcpy(pre + i * 160, s_rem.pcm + pick[i] * 160, 160 * sizeof(int16_t));
        }
        if (k) {
            vocoder_seed_noise(pre, k);
        }
    } else if (s_wav_pcm) {                      /* test source: its first part plays the room before PTT */
        size_t n = (size_t)(s_cfg.tx_wav_noise_ms / 20) * 160;
        vocoder_seed_noise(s_wav_pcm, (int)((n < s_wav_n ? n : s_wav_n) / 160));
    } else if (s_pre_n > 0) {                    /* the microphone's last second, oldest first */
        static int16_t pre[PRE_FRAMES * 160];
        for (int i = 0; i < s_pre_n; ++i) {
            int f = (s_pre_at - s_pre_n + i + PRE_FRAMES) % PRE_FRAMES;
            memcpy(pre + i * 160, s_pre + f * 160, 160 * sizeof(int16_t));
        }
        vocoder_seed_noise(pre, s_pre_n);
    }
    s_pre_n = 0;
    EnterCriticalSection(&s_cs);
    s_st.tx = true;
    s_st.tx_seconds = 0;
    LeaveCriticalSection(&s_cs);
    logf_("TX  %s%s%s  UR=%.8s  RPT1=%.8s  RPT2=%.8s", s_cfg.refl.mycall, s_cfg.suffix[0] ? "/" : "", s_cfg.suffix,
          T.h.ur, T.h.rpt1, T.h.rpt2);
}

static void tx_voice(const int16_t pcm[160], double t)
{
    uint8_t ambe[9], frame[DSTAR_FRAME_LEN];
    wav_write(&T.mic, pcm, 160);
    vocoder_encode(pcm, ambe);
    if (s_file_ambe) {                            /* --tx-wav x.ambe: send the file's frames instead */
        static const uint8_t sil[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };
        memcpy(ambe, s_file_ambe_pos < s_file_ambe_n ? s_file_ambe + s_file_ambe_pos * 9 : sil, 9);
        s_file_ambe_pos++;
    }
    if (T.count < TX_KEEP_FRAMES) {
        memcpy(s_tx_ambe[T.count], ambe, 9);
        memcpy(s_tx_pcm[T.count], pcm, sizeof(s_tx_pcm[0]));
    }
    T.seq = dstar_tx_frame(&T.sd, ambe, frame);
    if (s_cfg.mode == MODE_RSMS3W) {
        itap_send_voice(&s_radio, frame, T.seq);
    } else if (s_cfg.mode == MODE_REFLECTOR) {
        uint8_t pkt[REFL_MAX_PKT];
        udp_send(pkt, refl_tx_voice(&s_cfg.refl, T.sid, &T.h, T.seq, false, frame, T.count, s_cfg.message, pkt));
    }
    if (T.to_radio) {
        itap_host_send_voice(&s_rhost, frame, T.seq);
    }
    T.count++;
    float secs = (float)((t - T.start) / 1000.0);
    EnterCriticalSection(&s_cs);
    s_st.tx_seconds = secs;
    s_st.tx_frames_total++;
    LeaveCriticalSection(&s_cs);
    if (s_cfg.tot_s && secs > (float)s_cfg.tot_s) {
        logf_("[W] transmit time-out (%u s): PTT released", s_cfg.tot_s);
        InterlockedExchange(&s_ptt, 0);
    }
}

static void tx_finish(double t)
{
    if (!T.active) {
        return;
    }
    if (s_cfg.mode == MODE_RSMS3W) {
        itap_send_end(&s_radio, T.sd.seq);       /* position after the last frame */
    } else if (s_cfg.mode == MODE_REFLECTOR) {
        uint8_t pkt[REFL_MAX_PKT];
        udp_send(pkt, refl_tx_voice(&s_cfg.refl, T.sid, &T.h, T.seq + 1, true, NULL, T.count, s_cfg.message, pkt));
    }
    if (T.to_radio) {
        itap_host_send_end(&s_rhost, T.seq + 1);
        T.to_radio = false;
    }
    T.active = false;
    wav_close(&T.mic);
    logf_("    end of transmission: %.1f s, %u frames", (t - T.start) / 1000.0, (unsigned)T.count);
    if (vocoder_lost()) {
        logf_("[W] %u frames came back from the encoder too late or not at all (sent as silence)", vocoder_lost());
    }
    tx_save_ab();
    uint32_t kept = T.count < TX_KEEP_FRAMES ? T.count : TX_KEEP_FRAMES;
    if (tg_on() && s_cfg.tg_own_tx && !T.remote && kept * 20u >= s_cfg.tg_min_ms && kept) {
        int16_t *pcm = malloc((size_t)kept * 160 * sizeof(int16_t));   /* the microphone as it was encoded */
        if (pcm) {
            memcpy(pcm, s_tx_pcm, (size_t)kept * 160 * sizeof(int16_t));
            char from[14], ur[9];
            snprintf(from, sizeof(from), "%s%s%s", s_cfg.refl.mycall, s_cfg.suffix[0] ? "/" : "", s_cfg.suffix);
            dstar_get_field(ur, T.h.ur, 8);
            tg_send_call(&pcm, kept * 160, &T.when, from, ur, NULL, s_cfg.message);
        }
    }
    EnterCriticalSection(&s_cs);
    s_st.tx = false;
    if (T.remote) {
        s_rem.seconds = T.count * 0.02f;
        if (s_rem.pos + 160 > s_rem.n) {
            s_rem.state = REM_DONE;
        } else {
            s_rem.state = REM_FAILED;
            snprintf(s_rem.why, sizeof(s_rem.why), s_stop ? "disconnected" : "stopped after %.1f s", s_rem.seconds);
        }
        free(s_rem.pcm);
        s_rem.pcm = NULL;
        T.remote = false;
    }
    LeaveCriticalSection(&s_cs);
    s_last_busy = t;
}

/* ---------------------------------------------------------------- a real radio on radio_port (we are its PC) */
static struct {
    bool active, to_net, decode;
    uint16_t sid;
    dstar_header_t h;                     /* as sent to the network */
    unsigned frames, seq;
    uint32_t count;
    double start;
    FILE *ambe;
    wav_t wav;
    wav_t mic;                            /* the PC's microphone over the same time (+1 s before the header), so
                                           * the same speech can be put through our encoder and compared with the
                                           * radio's chip frame by frame */
    char call[14];
} RT;
static link_state_t s_link;              /* the network side, for the radio callbacks */

/* After a transmission: <time>_tx_ab.wav, stereo, left = what was sent, decoded (mbelib, as a receiving PC would
 * hear it), right = the input; the decoded side is moved earlier by the chain's delay so both play in step.
 * The codec is shared, so only when no other call is being decoded. */
#define TX_AB_DELAY 240                   /* samples the decoded audio lags the input: 30 ms, measured on bursts (+-1 frame) */
static void tx_save_ab(void)
{
    if (!T.base[0] || !T.count || R.active || (RT.active && RT.decode)) {
        return;
    }
    uint32_t n = T.count < TX_KEEP_FRAMES ? T.count : TX_KEEP_FRAMES, total = n * 160;
    int16_t *out = malloc((size_t)total * sizeof(int16_t)), *lr = malloc((size_t)total * 2 * sizeof(int16_t));
    char path[420];
    wav_t w = { 0 };
    snprintf(path, sizeof(path), "%s_ab.wav", T.base);
    if (out && lr && wav_open_stereo(&w, path) == 0) {
        vocoder_rx_start();
        for (uint32_t i = 0; i < n; ++i) {
            vocoder_decode(s_tx_ambe[i], out + i * 160);
        }
        const int16_t *in = &s_tx_pcm[0][0];
        uint32_t delay = TX_AB_DELAY + (uint32_t)vocoder_latency_frames() * 160;   /* + frames in flight (UDP) */
        for (uint32_t i = 0; i < total; ++i) {
            lr[2 * i] = i + delay < total ? out[i + delay] : 0;
            lr[2 * i + 1] = in[i];
        }
        wav_write(&w, lr, total * 2);
        wav_close(&w);
        logf_("    saved %s_ab.wav (left: sent, decoded / right: input)", T.base);
    }
    free(out);
    free(lr);
}

static void radio_link(void *ctx, bool up)
{
    (void)ctx;
    logf_(up ? "radio on %s connected (it answered polls and a ping)" : "[W] radio on %s: no answer for 5 s",
          s_cfg.radio_port);
}

static void radio_header(void *ctx, const dstar_header_t *h)
{
    (void)ctx;
    char my[9], sfx[5], ur[9];
    dstar_get_field(my, h->my, 8);
    dstar_get_field(sfx, h->suffix, 4);
    dstar_get_field(ur, h->ur, 8);
    memset(&RT, 0, sizeof(RT));
    RT.active = true;
    RT.start = now_ms();
    snprintf(RT.call, sizeof(RT.call), "%s%s%s", my, sfx[0] ? "/" : "", sfx);
    RT.to_net = s_cfg.radio_to_net && s_cfg.mode == MODE_REFLECTOR && s_link == LINK_UP && !T.active;
    if (RT.to_net) {
        RT.sid = (uint16_t)(rand() ^ (rand() << 8));
        refl_make_header(&s_cfg.refl, ur, sfx, &RT.h);
        memcpy(RT.h.my, h->my, 8);
        uint8_t pkt[REFL_MAX_PKT];
        size_t n = refl_tx_header(&s_cfg.refl, RT.sid, &RT.h, pkt);
        udp_send(pkt, n);
        udp_send(pkt, n);
    }
    RT.decode = !R.active && !T.active;   /* the decoder is shared: only when nothing else is decoded */
    if (s_cfg.wav_dir[0]) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char base[400];
        snprintf(base, sizeof(base), "%s\\%04u%02u%02u_%02u%02u%02u_radio_%s", s_cfg.wav_dir, st.wYear, st.wMonth % 13u,
                 st.wDay % 32u, st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u, my[0] ? my : "unknown");
        char path[420];
        snprintf(path, sizeof(path), "%s.ambe", base);
        RT.ambe = fopen(path, "wb");
        if (s_pre_n > 0) {                        /* the microphone is open (not a --tx-wav test) */
            snprintf(path, sizeof(path), "%s_pcmic.wav", base);
            if (wav_open(&RT.mic, path) == 0) {
                for (int i = 0; i < s_pre_n; ++i) {   /* its last second, oldest first */
                    wav_write(&RT.mic, s_pre + ((s_pre_at - s_pre_n + i + PRE_FRAMES) % PRE_FRAMES) * 160, 160);
                }
            }
        }
        if (RT.decode) {
            snprintf(path, sizeof(path), "%s.wav", base);
            wav_open(&RT.wav, path);
            vocoder_rx_start();
        }
    }
    EnterCriticalSection(&s_cs);
    s_st.radio = RADIO_TX;
    snprintf(s_st.radio_call, sizeof(s_st.radio_call), "%s", RT.call);
    s_st.radio_seconds = 0;
    LeaveCriticalSection(&s_cs);
    logf_("RADIO TX  %s  UR=%s%s", RT.call, ur, RT.to_net ? "  -> reflector" : "");
}

static void radio_voice(void *ctx, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq, bool end)
{
    (void)ctx;
    if (!RT.active) {
        return;
    }
    if (RT.to_net) {
        uint8_t pkt[REFL_MAX_PKT];
        udp_send(pkt, refl_tx_voice(&s_cfg.refl, RT.sid, &RT.h, end ? RT.seq + 1 : seq, end, frame, RT.count++,
                                    s_cfg.message, pkt));
    }
    if (end) {
        RT.active = false;
        if (RT.ambe) {
            fclose(RT.ambe);
        }
        wav_close(&RT.wav);
        if (RT.mic.f) {
            wav_close(&RT.mic);
        }
        if (RT.decode && s_spk) {
            audio_end_of_call(s_spk);       /* play out what is buffered, like the end of a received call */
        }
        logf_("    end of the radio's transmission: %.1f s, %u frames (genuine AMBE%s)", RT.frames * 0.02, RT.frames,
              s_cfg.wav_dir[0] ? ", saved" : "");
        EnterCriticalSection(&s_cs);
        s_st.radio = RADIO_UP;
        LeaveCriticalSection(&s_cs);
        return;
    }
    RT.seq = seq;
    RT.frames++;
    if (RT.ambe) {
        fwrite(frame, 1, 9, RT.ambe);
    }
    if (RT.decode) {
        /* Played as well as saved: the radio's AMBE comes from a real DVSI chip, so this is how our decoder's
         * quality is judged on genuine frames. */
        int16_t pcm[160];
        vocoder_decode(frame, pcm);
        if (RT.wav.f) {
            wav_write(&RT.wav, pcm, 160);
        }
        if (s_spk) {
            apply_gain(pcm, 160, s_cfg.rx_gain_db);
            audio_push(s_spk, pcm);
        }
    }
    EnterCriticalSection(&s_cs);
    s_st.radio_seconds = RT.frames * 0.02f;
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- RS-MS3W (ITAP) callbacks */
static void itap_on_header(void *ctx, const dstar_header_t *h)
{
    (void)ctx;
    if (!T.active) {
        rx_start(h, 0, now_ms());
    }
}

static void itap_on_voice(void *ctx, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq, bool end)
{
    (void)ctx;
    (void)seq;
    if (T.active || !R.active) {
        return;
    }
    if (end) {
        R.last = now_ms();
        rx_finish("");
    } else {
        rx_voice(frame, now_ms());
    }
}

static void itap_on_unknown(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    logf_("[W] not understood from RS-MS3W (%u bytes, first %02X)", (unsigned)n, n ? d[0] : 0);
}

/* ---------------------------------------------------------------- link set-up */
static bool open_reflector(void)
{
    const refl_cfg_t *rc = &s_cfg.refl;
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long nb = 1;
    ioctlsocket(s_sock, FIONBIO, &nb);
    memset(&s_to, 0, sizeof(s_to));
    s_to.sin_family = AF_INET;
    s_to.sin_port = htons(s_cfg.port ? s_cfg.port : refl_default_port(rc->proto));
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(s_cfg.host, NULL, &hints, &ai) != 0 || !ai) {
        logf_("[E] cannot find the reflector's address \"%s\"", s_cfg.host);
        return false;
    }
    s_to.sin_addr = ((struct sockaddr_in *)ai->ai_addr)->sin_addr;
    freeaddrinfo(ai);
    char ip[32];
    inet_ntop(AF_INET, &s_to.sin_addr, ip, sizeof(ip));
    logf_("%s %s %c at %s:%u as %s %c", rc->proto == REFL_DCS ? "DCS" : "DExtra", rc->reflector, rc->module, ip,
          (unsigned)ntohs(s_to.sin_port), rc->mycall, rc->mymod);
    return true;
}

static bool open_rsms3w(void)
{
    s_port = serial_open(s_cfg.com_port);
    if (!s_port) {
        logf_("[E] cannot open %s (is the com0com pair installed, and RS-MS3W on the other port?)", s_cfg.com_port);
        return false;
    }
    itap_callbacks_t cb = { itap_write, itap_on_header, itap_on_voice, itap_on_unknown, NULL };
    itap_init(&s_radio, &cb);
    logf_("radio for RS-MS3W on %s (terminal mode). Set RS-MS3W to the other port of the pair and press Start.",
          s_cfg.com_port);
    return true;
}

/* ---------------------------------------------------------------- the station */
static DWORD WINAPI run(LPVOID arg)
{
    (void)arg;
    timeBeginPeriod(1);
    logf_("dstar_pc %s (built %s %s)", DSTAR_PC_VERSION, __DATE__, __TIME__);
    memset(&R, 0, sizeof(R));
    memset(&T, 0, sizeof(T));
    memset(&RT, 0, sizeof(RT));
    s_link = LINK_OFF;
    s_last_busy = now_ms();
    EnterCriticalSection(&s_cs);
    s_tune_new[0] = 0;                           /* s_cfg.tune already holds the confirmed values */
    s_ur_new[0] = 0;                             /* (and s_cfg.ur the destination) */
    LeaveCriticalSection(&s_cs);
    bool coder_ok = vocoder_connect(s_cfg.vocoder, s_log);   /* (logs the error itself) */
    vocoder_tune(s_cfg.tune, s_log);
    bool ok = coder_ok &&
              (s_cfg.mode == MODE_RSMS3W ? open_rsms3w() : (s_cfg.mode == MODE_REFLECTOR ? open_reflector() : true));
    if (ok && s_cfg.radio_port[0]) {
        s_rport = serial_open(s_cfg.radio_port);
        if (!s_rport) {
            logf_("[E] cannot open the radio's port %s (in use by RS-MS3W?)", s_cfg.radio_port);
            ok = false;
        } else {
            itap_host_cb_t hcb = { itap_write_radio, radio_header, radio_voice, radio_link, NULL };
            itap_host_init(&s_rhost, &hcb);
            logf_("radio on %s: waiting for it (terminal mode, RS-MS3W closed)", s_cfg.radio_port);
            EnterCriticalSection(&s_cs);
            s_st.radio = RADIO_WAITING;
            LeaveCriticalSection(&s_cs);
        }
    }
    if (ok && s_cfg.mode == MODE_LOCAL && !s_rport) {
        logf_("[W] local mode without a radio: nothing to send to");
    }
    if (!ok) {
        set_link(LINK_OFF);
        InterlockedExchange(&s_running, 0);
        timeEndPeriod(1);
        return 0;
    }
    s_spk = s_cfg.no_speaker ? NULL : audio_open(s_cfg.spk_device, s_cfg.jitter_ms);
    mic_in_t *mic = s_cfg.tx_wav[0] ? NULL : mic_open(s_cfg.mic_device);
    if (s_cfg.tx_wav[0] && !load_wav(s_cfg.tx_wav)) {
        logf_("[E] cannot read %s", s_cfg.tx_wav);
    }
    if (!s_cfg.no_speaker && !s_spk) {
        logf_("[W] no speaker: received calls are not played");
    }
    if (!s_cfg.tx_wav[0] && !mic) {
        logf_("[W] no microphone: transmitting is not possible");
    }

    const refl_cfg_t *rc = &s_cfg.refl;
    uint8_t pkt[REFL_MAX_PKT];
    double t_try = -1e9, t_ka = 0, t_rx = now_ms();
    link_state_t link = LINK_CONNECTING;
    set_link(link);
    uint32_t pings = 0;

    while (!s_stop) {
        double t = now_ms();

        if (s_cfg.mode == MODE_REFLECTOR) {
            /* ---- reflector link */
            if (link != LINK_UP && link != LINK_REFUSED && t - t_try > CONNECT_RETRY_MS) {
                udp_send(pkt, refl_connect(rc, pkt));
                t_try = t;
                logf_("connecting ...");
            }
            if (link == LINK_UP && t - t_ka > KEEPALIVE_MS) {
                udp_send(pkt, refl_keepalive(rc, pkt));
                t_ka = t;
            }
            if (link == LINK_UP && t - t_rx > LINK_TIMEOUT_MS) {
                logf_("[W] nothing from the reflector for 30 s: connecting again");
                link = LINK_CONNECTING;
                set_link(link);
            }
            for (;;) {
                struct sockaddr_in from;
                int fl = sizeof(from);
                int n = recvfrom(s_sock, (char *)pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &fl);
                if (n <= 0) {
                    break;
                }
                if (from.sin_addr.s_addr != s_to.sin_addr.s_addr) {
                    continue;
                }
                t_rx = t;
                refl_pkt_t r = refl_parse(rc, pkt, (size_t)n);
                if (r.kind == RP_ACK && link != LINK_UP) {
                    link = LINK_UP;
                    set_link(link);
                    t_ka = 0;
                    logf_("linked to %s %c", rc->reflector, rc->module);
                } else if (r.kind == RP_NAK) {
                    logf_("[E] the reflector refused the link (NAK): callsign not allowed or wrong module");
                    link = LINK_REFUSED;
                    set_link(link);
                } else if (link == LINK_UP && !T.active && (r.kind == RP_HEADER || r.kind == RP_VOICE)) {
                    if (r.has_header && (!R.active || r.sid != R.sid)) {
                        dstar_header_t h;
                        dstar_header_unpack(r.header, &h);
                        rx_start(&h, r.sid, t);
                    }
                    if (r.kind == RP_VOICE && R.active && r.sid == R.sid) {
                        if (r.end) {
                            R.last = t;
                            rx_finish("");
                        } else {
                            rx_voice(r.frame, t);
                        }
                    }
                }
            }
        } else if (s_cfg.mode == MODE_RSMS3W) {
            /* ---- RS-MS3W: be the radio on the COM port */
            uint8_t buf[512];
            int n = serial_read(s_port, buf, sizeof(buf), 1);
            if (n > 0) {
                itap_feed(&s_radio, buf, (size_t)n);
                t_rx = t;
            }
            if (s_radio.st.pings != pings) {
                pings = s_radio.st.pings;
                if (link != LINK_UP) {
                    link = LINK_UP;
                    set_link(link);
                    logf_("RS-MS3W connected (pings answered)");
                }
            }
            if (T.active) {
                t_rx = t;                      /* RS-MS3W stops pinging while the radio transmits: not a lost link */
            }
            if (link == LINK_UP && !T.active && !R.active && t - t_rx > ITAP_LOST_MS) {
                link = LINK_CONNECTING;
                set_link(link);
                logf_("[W] nothing from RS-MS3W for 5 s (stopped or closed?)");
            }
        }
        if (s_rport) {
            uint8_t rb[512];
            int rn = serial_read(s_rport, rb, sizeof(rb), 0);
            if (rn > 0) {
                itap_host_feed(&s_rhost, rb, (size_t)rn, t);
            }
            itap_host_poll(&s_rhost, t);
            radio_state_t rs = !itap_host_up(&s_rhost) ? RADIO_WAITING : (s_rhost.radio_tx ? RADIO_TX : RADIO_UP);
            EnterCriticalSection(&s_cs);
            s_st.radio = rs;
            LeaveCriticalSection(&s_cs);
            if (RT.active && !s_rhost.radio_tx && !itap_host_up(&s_rhost)) {
                radio_voice(NULL, NULL, 0, true);   /* link lost mid-transmission */
            }
        }
        if (s_cfg.mode == MODE_LOCAL) {
            link_state_t l = s_rport && itap_host_up(&s_rhost) ? LINK_UP : LINK_CONNECTING;
            if (l != link) {
                link = l;
                set_link(link);
            }
        }
        s_link = link;
        if (R.active && t - R.last > STREAM_TIMEOUT_MS) {
            rx_finish(" (no end frame)");
        }

        /* ---- tuning confirmed while running (the vocoder belongs to this thread) */
        if (s_tune_new[0]) {
            char spec[sizeof(s_tune_new)];
            EnterCriticalSection(&s_cs);
            memcpy(spec, s_tune_new, sizeof(spec));
            s_tune_new[0] = 0;
            LeaveCriticalSection(&s_cs);
            vocoder_tune(spec, NULL);           /* the window logs what was confirmed */
        }

        /* ---- a transmission from Telegram: when the channel has been quiet for a moment */
        if (R.active || RT.active) {
            s_last_busy = t;
        }
        if (!T.active && s_rem.state == REM_WAITING) {
            EnterCriticalSection(&s_cs);
            bool cancel = s_rem.cancel;
            bool late = t - s_rem.queued > REM_WAIT_MAX_MS;
            if (cancel || late) {
                s_rem.state = REM_FAILED;
                snprintf(s_rem.why, sizeof(s_rem.why), "%s", cancel ? "cancelled" :
                         (link != LINK_UP ? "not connected for 3 min" : "the channel was busy for 3 min"));
                free(s_rem.pcm);
                s_rem.pcm = NULL;
            }
            LeaveCriticalSection(&s_cs);
            if (!cancel && !late && link == LINK_UP && !s_ptt && t - s_last_busy > REM_QUIET_MS) {
                EnterCriticalSection(&s_cs);
                s_rem.state = REM_SENDING;
                s_rem.pos = 0;
                LeaveCriticalSection(&s_cs);
                logf_("Telegram: transmitting a %.1f s recording", s_rem.n / 8000.0);
                T.remote = true;
                tx_start(t);
            }
        }

        /* ---- transmit */
        bool want = s_ptt && link == LINK_UP;
        if (T.active && T.remote) {
            want = link == LINK_UP && !s_rem.cancel;
        }
        if (want && !T.active) {
            if (!mic && !s_wav_pcm) {
                InterlockedExchange(&s_ptt, 0);
                want = false;
            } else {
                tx_start(t);
                if (mic) {
                    mic_flush(mic);
                }
                s_wav_pos = 0;
            }
        }
        int16_t pcm[160];
        bool have = false;
        if (T.active && T.remote) {
            if (mic) {
                int16_t drop[160];
                mic_read(mic, drop);                   /* (keep the microphone drained) */
            }
            if (t >= T.next) {                         /* real time from the recording */
                if (s_rem.pos + 160 <= s_rem.n) {
                    memcpy(pcm, s_rem.pcm + s_rem.pos, sizeof(pcm));
                    s_rem.pos += 160;
                    have = true;
                } else {
                    want = false;                      /* the recording is over */
                }
                T.next += 20.0;
            }
        } else if (mic) {
            have = mic_read(mic, pcm);
        } else if (T.active && s_wav_pcm && t >= T.next) {   /* test source: real time from the WAV */
            if (s_wav_pos + 160 <= s_wav_n) {
                memcpy(pcm, s_wav_pcm + s_wav_pos, sizeof(pcm));
                s_wav_pos += 160;
                have = true;
            } else {
                InterlockedExchange(&s_ptt, 0);    /* WAV finished: release PTT */
                want = false;
            }
            T.next += 20.0;
        }
        if (have) {
            if (!T.remote) {
                apply_gain(pcm, 160, s_cfg.tx_gain_db);   /* (a recording is already at speech level) */
            }
            float lv = level_dbfs(pcm, 160);
            EnterCriticalSection(&s_cs);
            s_st.mic_dbfs = lv;
            LeaveCriticalSection(&s_cs);
        }
        if (T.active && have && want && (s_ptt || T.remote)) {
            tx_voice(pcm, t);
        } else if (have && !T.active) {
            if (RT.active && RT.mic.f) {
                wav_write(&RT.mic, pcm, 160);
            }
            memcpy(s_pre + s_pre_at * 160, pcm, sizeof(pcm));
            s_pre_at = (s_pre_at + 1) % PRE_FRAMES;
            s_pre_n += s_pre_n < PRE_FRAMES;
        }
        if (T.active && (!want || (!s_ptt && !T.remote) || s_stop)) {
            tx_finish(t);
        }

        if (s_spk) {
            audio_pump(s_spk);
        }
        if (s_cfg.mode != MODE_RSMS3W) {
            Sleep(1);                          /* (in MODE_RSMS3W the COM port read already waits up to 1 ms) */
        }
    }

    tx_finish(now_ms());
    rx_finish("");
    EnterCriticalSection(&s_cs);
    if (s_rem.state == REM_WAITING || s_rem.state == REM_SENDING) {
        s_rem.state = REM_FAILED;
        snprintf(s_rem.why, sizeof(s_rem.why), "disconnected");
        free(s_rem.pcm);
        s_rem.pcm = NULL;
    }
    LeaveCriticalSection(&s_cs);
    if (s_cfg.mode == MODE_REFLECTOR) {
        if (link == LINK_UP) {
            udp_send(pkt, refl_disconnect(rc, pkt));
            logf_("unlinked");
        }
        closesocket(s_sock);
        s_sock = INVALID_SOCKET;
    } else if (s_cfg.mode == MODE_RSMS3W) {
        serial_close(s_port);
        s_port = NULL;
        logf_("radio for RS-MS3W closed");
    }
    if (s_rport) {
        if (RT.active) {
            radio_voice(NULL, NULL, 0, true);
        }
        Sleep(200);                            /* let the last frames reach the radio */
        serial_close(s_rport);
        s_rport = NULL;
        EnterCriticalSection(&s_cs);
        s_st.radio = RADIO_NONE;
        LeaveCriticalSection(&s_cs);
    }
    if (s_spk) {
        Sleep(audio_queued_ms(s_spk) > 2000 ? 2000 : audio_queued_ms(s_spk));
        audio_close(s_spk);
        s_spk = NULL;
    }
    mic_close(mic);
    free(s_wav_pcm);
    s_wav_pcm = NULL;
    free(s_file_ambe);
    s_file_ambe = NULL;
    s_file_ambe_n = 0;
    vocoder_disconnect();
    set_link(LINK_OFF);
    timeEndPeriod(1);
    InterlockedExchange(&s_running, 0);
    return 0;
}

static bool init_once(void)
{
    static bool done, ok;
    if (!done) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        InitializeCriticalSection(&s_cs);
        QueryPerformanceFrequency(&s_freq);
        srand((unsigned)GetTickCount());
        s_st.mic_dbfs = s_st.rx_dbfs = -99;
        ok = vocoder_init();
        done = true;
    }
    return ok;
}

bool engine_start(const engine_cfg_t *c, engine_log_fn log)
{
    if (!init_once() || s_running) {
        return false;
    }
    s_cfg = *c;
    s_log = log;
    memset(&s_st, 0, sizeof(s_st));
    s_st.mic_dbfs = s_st.rx_dbfs = -99;
    InterlockedExchange(&s_stop, 0);
    InterlockedExchange(&s_ptt, 0);
    InterlockedExchange(&s_running, 1);
    EnterCriticalSection(&s_cs);
    free(s_rem.pcm);
    memset(&s_rem, 0, sizeof(s_rem));
    LeaveCriticalSection(&s_cs);
    s_thread = CreateThread(NULL, 0, run, NULL, 0, NULL);
    if (s_thread) {
        SetThreadPriority(s_thread, THREAD_PRIORITY_TIME_CRITICAL);
        if (c->tg_remote && c->tg_token[0] && c->tg_chat[0]) {
            tg_remote_start(c->tg_token, c->tg_chat, !c->tg_no_confirm, log);
        }
    }
    return s_thread != NULL;
}

void engine_stop(void)
{
    if (!s_thread) {
        return;
    }
    tg_remote_stop();
    InterlockedExchange(&s_ptt, 0);
    InterlockedExchange(&s_stop, 1);
    WaitForSingleObject(s_thread, 5000);
    CloseHandle(s_thread);
    s_thread = NULL;
}

bool engine_running(void)
{
    return s_running != 0;
}

void engine_set_ptt(bool on)
{
    InterlockedExchange(&s_ptt, on ? 1 : 0);
}

void engine_set_ur(const char *ur)
{
    init_once();
    EnterCriticalSection(&s_cs);
    snprintf(s_ur_new, sizeof(s_ur_new), "%-8.8s", ur && ur[0] ? ur : "CQCQCQ");
    LeaveCriticalSection(&s_cs);
}

void engine_set_tune(const char *spec)
{
    init_once();
    EnterCriticalSection(&s_cs);
    snprintf(s_tune_new, sizeof(s_tune_new), "%s", spec);
    LeaveCriticalSection(&s_cs);
}

void engine_get_status(engine_status_t *s)
{
    init_once();
    EnterCriticalSection(&s_cs);
    *s = s_st;
    LeaveCriticalSection(&s_cs);
}

bool engine_remote_tx(int16_t *pcm, uint32_t samples, unsigned id)
{
    bool ok = false;
    if (s_running && samples >= 160) {
        EnterCriticalSection(&s_cs);
        if (s_rem.state != REM_WAITING && s_rem.state != REM_SENDING) {
            s_rem.pcm = pcm;
            s_rem.n = samples;
            s_rem.pos = 0;
            s_rem.id = id;
            s_rem.state = REM_WAITING;
            s_rem.queued = now_ms();
            s_rem.seconds = 0;
            s_rem.why[0] = 0;
            s_rem.cancel = false;
            ok = true;
        }
        LeaveCriticalSection(&s_cs);
    }
    if (!ok) {
        free(pcm);
    }
    return ok;
}

remote_state_t engine_remote_state(unsigned *id, float *seconds, char *why, size_t why_n)
{
    if (!s_freq.QuadPart) {
        return REM_NONE;
    }
    EnterCriticalSection(&s_cs);
    remote_state_t st = s_rem.state;
    if (id) {
        *id = s_rem.id;
    }
    if (seconds) {
        *seconds = st == REM_SENDING ? s_rem.pos / 8000.0f : (st == REM_WAITING ? s_rem.n / 8000.0f : s_rem.seconds);
    }
    if (why && why_n) {
        snprintf(why, why_n, "%s", s_rem.why);
    }
    LeaveCriticalSection(&s_cs);
    return st;
}

void engine_remote_cancel(void)
{
    if (!s_freq.QuadPart) {
        return;
    }
    EnterCriticalSection(&s_cs);
    s_rem.cancel = true;
    LeaveCriticalSection(&s_cs);
}

void engine_target(char *out, size_t n)
{
    char ur[9];
    if (!s_freq.QuadPart) {
        snprintf(out, n, "?");
        return;
    }
    EnterCriticalSection(&s_cs);
    snprintf(ur, sizeof(ur), "%s", s_ur_new[0] ? s_ur_new : (s_cfg.ur[0] ? s_cfg.ur : "CQCQCQ"));
    LeaveCriticalSection(&s_cs);
    if (s_cfg.mode == MODE_REFLECTOR) {
        snprintf(out, n, "%s %c, UR %s", s_cfg.refl.reflector, s_cfg.refl.module, ur);
    } else if (s_cfg.mode == MODE_RSMS3W) {
        snprintf(out, n, "RS-MS3W (JARL), UR %s", ur);
    } else {
        snprintf(out, n, "local (radio only), UR %s", ur);
    }
}
