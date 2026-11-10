#include "ysf_engine.h"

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

#include "ambe_codec.h"
#include "audio_win.h"
#include "mic_win.h"
#include "vocoder.h"
#include "wav.h"
#include "ysf.h"

#define POLL_MS           5000
#define LINK_TIMEOUT_MS   30000
#define STREAM_TIMEOUT_MS 1500      /* one YSF frame per 100 ms; a call is over after this much silence */

static ye_cfg_t s_cfg;
static ye_log_fn s_log;
static HANDLE s_thread;
static volatile LONG s_stop, s_ptt, s_running;
static CRITICAL_SECTION s_cs;
static ye_status_t s_st;
static LARGE_INTEGER s_freq;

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

void ye_default_cfg(ye_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->port = YSF_PORT;
    c->mic_device = c->spk_device = -1;
    c->jitter_ms = 300;
    c->tot_s = 180;
}

static void set_link(ye_link_t l)
{
    EnterCriticalSection(&s_cs);
    s_st.link = l;
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- test transmission from a WAV file */
static int16_t *s_wav_pcm;
static size_t s_wav_n, s_wav_pos;
#define PRE_FRAMES 50                      /* microphone kept from before PTT: 1 s (noise gate start) */
static int16_t s_pre[PRE_FRAMES * 160];
static int s_pre_n, s_pre_at;

static bool load_wav(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fclose(f);
        return false;
    }
    for (;;) {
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

/* ---------------------------------------------------------------- network */
static SOCKET s_sock = INVALID_SOCKET;
static struct sockaddr_in s_to;

static void udp_send(const uint8_t *p, size_t n)
{
    sendto(s_sock, (const char *)p, (int)n, 0, (struct sockaddr *)&s_to, sizeof(s_to));
}

static bool open_socket(void)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    char port[8];
    snprintf(port, sizeof(port), "%u", s_cfg.port ? s_cfg.port : YSF_PORT);
    if (getaddrinfo(s_cfg.host, port, &hints, &res) != 0 || !res) {
        logf_("[E] cannot resolve %s", s_cfg.host);
        return false;
    }
    memcpy(&s_to, res->ai_addr, sizeof(s_to));
    freeaddrinfo(res);
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock == INVALID_SOCKET) {
        logf_("[E] no UDP socket");
        return false;
    }
    u_long nb = 1;
    ioctlsocket(s_sock, FIONBIO, &nb);
    char ip[32];
    inet_ntop(AF_INET, &s_to.sin_addr, ip, sizeof(ip));
    logf_("reflector %s = %s:%u, callsign %s", s_cfg.host, ip, ntohs(s_to.sin_port), s_cfg.callsign);
    return true;
}

/* ---------------------------------------------------------------- receiving a call */
static audio_out_t *s_spk;
static struct {
    bool active;
    char call[11], gateway[11], net_src[11], mode[4];
    double first, last;
    unsigned frames;                      /* 20 ms voice frames played */
    unsigned err, err_of;                 /* corrected: DN triplets of 27 per VCH, VW bits of 144 per frame */
    unsigned other;                       /* communication frames we cannot play (VW, V/D mode 1) */
    wav_t wav;
    audio_stats_t at_start;
} R;

static const char *dt_name(uint8_t dt)
{
    static const char *const n[4] = { "VD1", "DAT", "DN", "VW" };
    return n[dt & 3];
}

static void rx_finish(const char *why)
{
    if (!R.active) {
        return;
    }
    R.active = false;
    wav_close(&R.wav);
    unsigned under = 0;
    if (s_spk) {
        audio_end_of_call(s_spk);
        under = audio_stats(s_spk)->underruns - R.at_start.underruns;
    }
    float secs = R.frames ? R.frames * 0.02f : R.other * 0.1f;
    logf_("    end%s: %.1f s %s, VCH errors %.1f %%, underruns %u%s", why, secs, R.mode,
          R.err_of ? 100.0 * R.err / R.err_of : 0.0, under,
          R.other ? "  [this mode is not decoded: only DN and VW are played]" : "");
    EnterCriticalSection(&s_cs);
    s_st.rx = false;
    s_st.rx_dbfs = -99;
    memmove(&s_st.heard[1], &s_st.heard[0], sizeof(ye_heard_t) * (YE_HEARD_N - 1));
    SYSTEMTIME st;
    GetLocalTime(&st);
    ye_heard_t *h = &s_st.heard[0];
    snprintf(h->time, sizeof(h->time), "%02u:%02u:%02u", st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u);
    snprintf(h->call, sizeof(h->call), "%s", R.call);
    snprintf(h->gateway, sizeof(h->gateway), "%s", R.gateway);
    snprintf(h->mode, sizeof(h->mode), "%s", R.mode);
    h->seconds = secs;
    if (s_st.heard_n < YE_HEARD_N) {
        s_st.heard_n++;
    }
    LeaveCriticalSection(&s_cs);
}

static void rx_start(const ysf_pkt_t *k, double t)
{
    snprintf(R.call, sizeof(R.call), "%s", k->csd_ok && k->csd_source[0] ? k->csd_source : k->source);
    snprintf(R.gateway, sizeof(R.gateway), "%s", k->gateway);
    snprintf(R.net_src, sizeof(R.net_src), "%s", k->source);
    snprintf(R.mode, sizeof(R.mode), "%s", k->fich_ok ? dt_name(k->fich.dt) : "?");
    R.active = true;
    R.first = R.last = t;
    R.frames = R.err = R.err_of = R.other = 0;
    vocoder_rx_start();
    if (s_spk) {
        R.at_start = *audio_stats(s_spk);
    }
    if (s_cfg.wav_dir[0]) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char name[11], path[400];
        snprintf(name, sizeof(name), "%s", R.call[0] ? R.call : "unknown");
        for (char *c = name; *c; ++c) {
            if (*c == '/' || *c == '\\' || *c == ' ' || *c == '*' || *c == '?') {
                *c = '_';
            }
        }
        snprintf(path, sizeof(path), "%s\\%04u%02u%02u_%02u%02u%02u_%s.wav", s_cfg.wav_dir, st.wYear, st.wMonth % 13u,
                 st.wDay % 32u, st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u, name);
        wav_open(&R.wav, path);
    }
    EnterCriticalSection(&s_cs);
    s_st.rx = true;
    snprintf(s_st.rx_call, sizeof(s_st.rx_call), "%s", R.call);
    snprintf(s_st.rx_gateway, sizeof(s_st.rx_gateway), "%s", R.gateway);
    snprintf(s_st.rx_mode, sizeof(s_st.rx_mode), "%s", R.mode);
    s_st.rx_dgid = k->fich_ok ? k->fich.sq : 0;
    s_st.rx_ber_pct = 0;
    s_st.rx_calls_total++;
    LeaveCriticalSection(&s_cs);
    logf_("RX  %s  via %s  %s  DG-ID %u", R.call, R.gateway, R.mode, k->fich_ok ? k->fich.sq : 0);
}

static void rx_packet(const ysf_pkt_t *k, double t)
{
    if (!k->fich_ok) {
        return;
    }
    if (k->fich.dt == YSF_DT_DATA_FR) {
        return;                                   /* WIRES-X commands, pictures: not a voice call */
    }
    bool same = R.active && strcmp(R.gateway, k->gateway) == 0 && strcmp(R.net_src, k->source) == 0;
    if (R.active && !same) {
        if (t - R.last < STREAM_TIMEOUT_MS) {
            return;                               /* someone else while a call is playing */
        }
        rx_finish(" (lost)");
    }
    if (k->fich.fi == YSF_FI_TERMINATOR || k->end) {
        rx_finish("");
        return;
    }
    if (!R.active) {
        rx_start(k, t);
    }
    R.last = t;
    if (k->fich.fi != YSF_FI_COMM) {
        if (k->csd_ok && k->csd_source[0]) {     /* the header names the caller better than the gateway field */
            snprintf(R.call, sizeof(R.call), "%s", k->csd_source);
        }
        return;
    }
    if (k->n_ambe == 0 && k->n_imbe == 0) {
        R.other++;
        snprintf(R.mode, sizeof(R.mode), "%s", dt_name(k->fich.dt));
        return;
    }
    if (k->n_ambe) {
        R.err_of += 27u * YSF_VCH_PER_FRAME;
        R.err += k->vch_errors;
    }
    int16_t pcm[160];
    float lv = -99;
    int n = k->n_ambe ? k->n_ambe : k->n_imbe;
    for (int i = 0; i < n; ++i) {
        int errs = 0;
        bool ok = k->n_ambe ? ambe_decode_2450(k->ambe[i].b, pcm) : ambe_decode_imbe(k->imbe[i].fr, pcm, &errs);
        if (!ok) {
            memset(pcm, 0, sizeof(pcm));
        }
        if (k->n_imbe) {
            R.err_of += 144u;
            R.err += (unsigned)errs;
        }
        apply_gain(pcm, 160, s_cfg.rx_gain_db);
        if (s_spk) {
            audio_push(s_spk, pcm);
        }
        wav_write(&R.wav, pcm, 160);
        float l = level_dbfs(pcm, 160);
        lv = l > lv ? l : lv;
        R.frames++;
    }
    EnterCriticalSection(&s_cs);
    s_st.rx_dbfs = lv;
    s_st.rx_ber_pct = R.err_of ? 100u * R.err / R.err_of : 0;
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- transmitting */
static struct {
    bool active;
    ysf_tx_cfg_t c;
    ysf_ambe_t ambe[YSF_VCH_PER_FRAME];
    int n;                                /* AMBE frames collected for the next YSF frame */
    unsigned frame_no, voice_frames;
    double start, next;
    wav_t mic;
} T;

static void tx_start(double t)
{
    if (R.active) {
        rx_finish(" (cut by our transmission)");
    }
    memset(&T.c, 0, sizeof(T.c));
    snprintf(T.c.gateway, sizeof(T.c.gateway), "%s", s_cfg.callsign);
    snprintf(T.c.source, sizeof(T.c.source), "%s", s_cfg.callsign);
    snprintf(T.c.dest, sizeof(T.c.dest), "ALL");
    snprintf(T.c.radio_id, sizeof(T.c.radio_id), "%s", s_cfg.radio_id);
    T.c.dgid = (uint8_t)(s_cfg.dgid % 100);
    T.active = true;
    T.n = 0;
    T.frame_no = T.voice_frames = 0;
    T.start = T.next = t;
    if (s_cfg.wav_dir[0] && !s_cfg.tx_wav[0]) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char path[420];
        snprintf(path, sizeof(path), "%s\\%04u%02u%02u_%02u%02u%02u_tx_mic.wav", s_cfg.wav_dir, st.wYear,
                 st.wMonth % 13u, st.wDay % 32u, st.wHour % 24u, st.wMinute % 60u, st.wSecond % 60u);
        wav_open(&T.mic, path);
    }
    vocoder_tx_start();
    if (s_wav_pcm) {
        size_t n = (size_t)(s_cfg.tx_wav_noise_ms / 20) * 160;
        vocoder_seed_noise(s_wav_pcm, (int)((n < s_wav_n ? n : s_wav_n) / 160));
    } else if (s_pre_n > 0) {
        static int16_t pre[PRE_FRAMES * 160];
        for (int i = 0; i < s_pre_n; ++i) {
            int f = (s_pre_at - s_pre_n + i + PRE_FRAMES) % PRE_FRAMES;
            memcpy(pre + i * 160, s_pre + f * 160, 160 * sizeof(int16_t));
        }
        vocoder_seed_noise(pre, s_pre_n);
    }
    s_pre_n = 0;
    uint8_t pkt[YSF_PKT_LEN];
    ysf_tx_header(&T.c, pkt);
    udp_send(pkt, sizeof(pkt));
    EnterCriticalSection(&s_cs);
    s_st.tx = true;
    s_st.tx_seconds = 0;
    LeaveCriticalSection(&s_cs);
    logf_("TX  %s  DN  DG-ID %u", s_cfg.callsign, T.c.dgid);
}

static void tx_flush_frame(void)
{
    uint8_t pkt[YSF_PKT_LEN];
    ysf_tx_voice(&T.c, T.frame_no++, T.ambe, pkt);
    udp_send(pkt, sizeof(pkt));
    T.n = 0;
}

static void tx_voice(const int16_t pcm[160], double t)
{
    uint8_t a[9];
    wav_write(&T.mic, pcm, 160);
    vocoder_encode(pcm, a);
    memcpy(T.ambe[T.n].b, a, 7);
    if (++T.n == YSF_VCH_PER_FRAME) {
        tx_flush_frame();
    }
    T.voice_frames++;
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
    if (T.n > 0) {                                /* complete the last frame with silence */
        while (T.n < YSF_VCH_PER_FRAME) {
            memcpy(T.ambe[T.n++].b, ambe_codec_silence(), 7);
        }
        tx_flush_frame();
    }
    uint8_t pkt[YSF_PKT_LEN];
    ysf_tx_terminator(&T.c, T.frame_no, pkt);
    udp_send(pkt, sizeof(pkt));
    T.active = false;
    wav_close(&T.mic);
    logf_("    end of transmission: %.1f s, %u YSF frames", (t - T.start) / 1000.0, T.frame_no);
    EnterCriticalSection(&s_cs);
    s_st.tx = false;
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- the thread */
static DWORD WINAPI run(LPVOID arg)
{
    (void)arg;
    timeBeginPeriod(1);
    memset(&R, 0, sizeof(R));
    memset(&T, 0, sizeof(T));
    s_pre_n = s_pre_at = 0;
    bool ok = vocoder_connect("", s_log);        /* the encoder runs here (the ESP32 servers speak 2400 only) */
    ambe_codec_set_2450(true);
    vocoder_tune(s_cfg.tune, s_log);
    ok = ok && open_socket();
    if (!ok) {
        set_link(YL_OFF);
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

    uint8_t pkt[256];
    double t_poll = -1e9, t_rx = now_ms();
    ye_link_t link = YL_CONNECTING;
    set_link(link);
    unsigned undecoded_fich = 0;

    while (!s_stop) {
        double t = now_ms();
        if (t - t_poll > POLL_MS) {
            udp_send(pkt, ysf_poll(s_cfg.callsign, pkt));
            if (link != YL_UP) {
                static unsigned unanswered;
                unanswered = (t_poll < 0) ? 0 : unanswered + 1;
                logf_("connecting ...");
                if (unanswered == 3) {
                    logf_("[W] no answer from the reflector for 15 s: it may be down or blocking us "
                          "(check the host and port, or pick another reflector)");
                }
            }
            t_poll = t;
        }
        if (link == YL_UP && t - t_rx > LINK_TIMEOUT_MS) {
            logf_("[W] nothing from the reflector for 30 s: connecting again");
            link = YL_CONNECTING;
            set_link(link);
        }
        for (;;) {
            struct sockaddr_in from;
            int fl = sizeof(from);
            int n = recvfrom(s_sock, (char *)pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &fl);
            if (n <= 0) {
                break;
            }
            if (from.sin_addr.s_addr != s_to.sin_addr.s_addr || from.sin_port != s_to.sin_port) {
                continue;
            }
            t_rx = t;
            ysf_pkt_t k = ysf_parse(pkt, (size_t)n);
            if (k.kind == YP_POLL && link != YL_UP) {
                link = YL_UP;
                set_link(link);
                logf_("linked to %s", s_cfg.host);
            } else if (k.kind == YP_DATA) {
                if (!k.fich_ok && ++undecoded_fich == 1) {
                    logf_("[W] a frame whose FICH did not decode (more are not reported)");
                }
                if (!T.active) {
                    rx_packet(&k, t);
                }
            }
        }
        if (R.active && t - R.last > STREAM_TIMEOUT_MS) {
            rx_finish(" (no terminator)");
        }

        /* ---- PTT and transmitting */
        bool want = s_ptt != 0;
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
        if (mic) {
            have = mic_read(mic, pcm);
        } else if (T.active && s_wav_pcm && t >= T.next) {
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
            apply_gain(pcm, 160, s_cfg.tx_gain_db);
            float lv = level_dbfs(pcm, 160);
            EnterCriticalSection(&s_cs);
            s_st.mic_dbfs = lv;
            LeaveCriticalSection(&s_cs);
        }
        if (T.active && have && want && s_ptt) {
            tx_voice(pcm, t);
        } else if (have && !T.active) {
            memcpy(s_pre + s_pre_at * 160, pcm, sizeof(pcm));
            s_pre_at = (s_pre_at + 1) % PRE_FRAMES;
            s_pre_n += s_pre_n < PRE_FRAMES;
        }
        if (T.active && (!want || !s_ptt || s_stop)) {
            tx_finish(t);
        }
        if (s_spk) {
            audio_pump(s_spk);
        }
        Sleep(1);
    }

    tx_finish(now_ms());
    rx_finish("");
    udp_send(pkt, ysf_unlink(s_cfg.callsign, pkt));
    udp_send(pkt, ysf_unlink(s_cfg.callsign, pkt));
    logf_("unlinked");
    closesocket(s_sock);
    s_sock = INVALID_SOCKET;
    if (s_spk) {
        Sleep(audio_queued_ms(s_spk) > 2000 ? 2000 : audio_queued_ms(s_spk));
        audio_close(s_spk);
        s_spk = NULL;
    }
    mic_close(mic);
    free(s_wav_pcm);
    s_wav_pcm = NULL;
    set_link(YL_OFF);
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
        ok = vocoder_init();
        done = true;
    }
    return ok;
}

bool ye_start(const ye_cfg_t *c, ye_log_fn log)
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
    s_thread = CreateThread(NULL, 0, run, NULL, 0, NULL);
    if (s_thread) {
        SetThreadPriority(s_thread, THREAD_PRIORITY_TIME_CRITICAL);
    }
    return s_thread != NULL;
}

void ye_stop(void)
{
    if (!s_thread) {
        return;
    }
    InterlockedExchange(&s_ptt, 0);
    InterlockedExchange(&s_stop, 1);
    WaitForSingleObject(s_thread, 5000);
    CloseHandle(s_thread);
    s_thread = NULL;
}

bool ye_running(void)
{
    return s_running != 0;
}

void ye_set_ptt(bool on)
{
    InterlockedExchange(&s_ptt, on ? 1 : 0);
}

void ye_get_status(ye_status_t *s)
{
    init_once();
    EnterCriticalSection(&s_cs);
    *s = s_st;
    LeaveCriticalSection(&s_cs);
}
