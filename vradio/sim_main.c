/* Stage-0 test program for the virtual radio: the ITAP link runs over TCP instead of a COM port, so a test
 * tool playing the PC side (tools/vradio_test/itap_host.py) can drive it without com0com or RS-MS3W.
 * "Parrot": every call it hears is sent back (same AMBE frames, our own header and slow data) after it ends.
 *
 *   itap_sim [-p port] [-m MYCALL] [-s SUFFIX]       defaults: 127.0.0.1:20001, JA0VRD, VRAD */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dstar.h"
#include "itap_radio.h"

#define MAX_FRAMES      3000          /* 60 s */
#define END_TIMEOUT_MS  500           /* call ends without an end frame after this silence */
#define REPLY_DELAY_MS  300

static SOCKET s_client = INVALID_SOCKET;
static LARGE_INTEGER s_qpc_freq;

/* Milliseconds on the performance counter: GetTickCount64 steps in 15.6 ms, which sent the 20 ms frames in
 * bursts (gaps from 0 to 46 ms). */
static double now_ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)s_qpc_freq.QuadPart;
}
static itap_radio_t s_radio;
static const char *s_mycall = "JA0VRD", *s_suffix = "VRAD";

/* The call being heard */
static dstar_header_t s_rx_hdr;
static dstar_rx_t s_rx_sd;
static uint8_t s_ambe[MAX_FRAMES][DSTAR_AMBE_LEN];
static int s_frames;
static bool s_in_call;
static double s_last_rx_ms;

/* The reply being sent */
static bool s_replying;
static int s_reply_pos;
static double s_next_tx_ms;
static dstar_tx_t s_tx;

static void sock_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    while (n > 0 && s_client != INVALID_SOCKET) {
        int k = send(s_client, (const char *)d, (int)n, 0);
        if (k <= 0) {
            return;
        }
        d += k;
        n -= (size_t)k;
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
    fprintf(stderr, "[I] RX header: MY=%s/%s UR=%s RPT1=%s RPT2=%s flags=%02X %02X %02X\n",
            my, sfx, ur, r1, r2, h->flag[0], h->flag[1], h->flag[2]);
    s_rx_hdr = *h;
    dstar_rx_init(&s_rx_sd);
    s_frames = 0;
    s_in_call = true;
    s_last_rx_ms = now_ms();
}

static void end_call(const char *why)
{
    char msg[DSTAR_MSG_LEN + 1];
    dstar_rx_message(&s_rx_sd, msg);
    fprintf(stderr, "[I] RX end (%s): %d frames, message \"%s\"\n", why, s_frames, msg);
    s_in_call = false;
    if (s_frames > 0) {
        char reply_msg[DSTAR_MSG_LEN + 6];           /* "ECHO " + message; dstar_tx_init keeps 20 characters */
        snprintf(reply_msg, sizeof(reply_msg), "ECHO %s", msg);
        dstar_tx_init(&s_tx, reply_msg);
        s_replying = true;
        s_reply_pos = -1;                            /* -1 = header still to send */
        s_next_tx_ms = now_ms() + REPLY_DELAY_MS;
    }
}

static void on_voice(void *ctx, const uint8_t frame[DSTAR_FRAME_LEN], unsigned seq, bool end)
{
    (void)ctx;
    (void)seq;
    if (!s_in_call) {
        return;                                      /* voice without a header: nothing to answer to */
    }
    s_last_rx_ms = now_ms();
    if (end) {
        end_call("end frame");
        return;
    }
    dstar_rx_frame(&s_rx_sd, frame);
    if (s_frames < MAX_FRAMES) {
        memcpy(s_ambe[s_frames++], frame, DSTAR_AMBE_LEN);
    }
}

static void on_unknown(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    fprintf(stderr, "[W] unknown from PC (%u bytes):", (unsigned)n);
    for (size_t i = 0; i < n && i < 48; ++i) {
        fprintf(stderr, " %02X", d[i]);
    }
    fputc('\n', stderr);
}

static void reply_step(void)
{
    double now = now_ms();
    while (s_replying && now >= s_next_tx_ms) {
        if (s_reply_pos < 0) {
            dstar_header_t h;
            memset(h.flag, 0, 3);
            dstar_set_field(h.rpt1, 8, "DIRECT");
            dstar_set_field(h.rpt2, 8, "DIRECT");
            memcpy(h.ur, s_rx_hdr.my, 8);            /* answer the caller */
            dstar_set_field(h.my, 8, s_mycall);
            dstar_set_field(h.suffix, 4, s_suffix);
            itap_send_header(&s_radio, &h);
            s_reply_pos = 0;
        } else if (s_reply_pos < s_frames) {
            uint8_t f[DSTAR_FRAME_LEN];
            unsigned seq = dstar_tx_frame(&s_tx, s_ambe[s_reply_pos++], f);
            itap_send_voice(&s_radio, f, seq);
        } else {
            itap_send_end(&s_radio, s_tx.seq);
            fprintf(stderr, "[I] TX reply done: %d frames\n", s_frames);
            s_replying = false;
        }
        s_next_tx_ms += 20;                          /* real time: one frame per 20 ms */
    }
}

int main(int argc, char **argv)
{
    unsigned port = 20001;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            s_mycall = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            s_suffix = argv[++i];
        } else {
            fprintf(stderr, "usage: itap_sim [-p port] [-m MYCALL] [-s SUFFIX]\n");
            return 2;
        }
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    QueryPerformanceFrequency(&s_qpc_freq);
    timeBeginPeriod(1);                              /* 1 ms scheduler tick for the select() timeout */

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 1) != 0) {
        fprintf(stderr, "cannot listen on TCP 127.0.0.1:%u (error %d)\n", port, WSAGetLastError());
        return 1;
    }
    fprintf(stderr, "[I] ITAP radio simulator on TCP 127.0.0.1:%u, MY=%s/%s\n", port, s_mycall, s_suffix);

    itap_callbacks_t cb = { sock_write, on_header, on_voice, on_unknown, NULL };

    for (;;) {
        s_client = accept(ls, NULL, NULL);
        if (s_client == INVALID_SOCKET) {
            continue;
        }
        BOOL one = TRUE;
        setsockopt(s_client, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
        itap_init(&s_radio, &cb);
        s_in_call = s_replying = false;
        fprintf(stderr, "[I] PC connected\n");

        for (;;) {
            fd_set rf;
            FD_ZERO(&rf);
            FD_SET(s_client, &rf);
            struct timeval tv = { 0, 1000 };
            int r = select(0, &rf, NULL, NULL, &tv);
            if (r > 0) {
                uint8_t buf[512];
                int n = recv(s_client, (char *)buf, sizeof(buf), 0);
                if (n <= 0) {
                    break;
                }
                itap_feed(&s_radio, buf, (size_t)n);
            }
            if (s_in_call && now_ms() - s_last_rx_ms > END_TIMEOUT_MS) {
                end_call("timeout");
            }
            reply_step();
        }
        const itap_stats_t *st = &s_radio.st;
        fprintf(stderr, "[I] PC disconnected. polls %u, pings %u, in: headers %u voice %u acks %u, out: headers %u voice %u, "
                        "unknown %u, resyncs %u\n", st->polls, st->pings, st->headers_in, st->voice_in, st->acks_in,
                st->headers_out, st->voice_out, st->unknown, st->resyncs);
        closesocket(s_client);
        s_client = INVALID_SOCKET;
    }
}
