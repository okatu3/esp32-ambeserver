#include "vocoder.h"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ambe_codec.h"
#include "dv3000_protocol.h"
#include "esp_timer.h"
#include "serial_win.h"

extern int mbe_ambe2400_chip_model;   /* mbelib-neo ambe3600x2400.c: F2 id 26 */

/* main/dv3000_protocol.c times its processing with the ESP-IDF timer (microseconds). */
int64_t esp_timer_get_time(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) {
        QueryPerformanceFrequency(&f);
    }
    QueryPerformanceCounter(&t);
    return (int64_t)(t.QuadPart * 1000000 / f.QuadPart);
}

/* The DV3000 protocol layer answers through this callback; for an AUDIO packet the answer is the AMBE packet
 * 61 00 0B 01 01 48 <9 bytes>. */
static uint8_t s_reply[400];
static size_t s_reply_len;

static bool capture(const uint8_t *data, size_t len)
{
    if (len <= sizeof(s_reply)) {
        memcpy(s_reply, data, len);
        s_reply_len = len;
    }
    return true;
}

bool vocoder_init(void)
{
    if (!ambe_codec_init()) {
        return false;
    }
    dv3000_protocol_init(capture);
    return true;
}

/* ---------------------------------------------------------------- remote encoder (ESP32 / pc_server over UDP) */
/* The same DV3000 packets over UDP 2460, or over a COM port (the ESP32-S3 in USB mode, DTR and RTS kept off:
 * RTS alone on restarts the S3, docs/PROTOCOL.md). The encoder runs there; decoding stays here (same mbelib code).
 * Up to UDP_DEPTH audio packets are in flight, so a round trip of up to ~40 ms does not slow the 20 ms frame
 * rate. The AMBE of frame n is always returned with frame n + UDP_DEPTH (vocoder_latency_frames), however fast
 * the answers come: a delay that changed during a transmission would drop or insert frames. DV3000 answers carry
 * no number, so an answer given up on (UDP_WAIT_MS) is sent as silence and the next one to arrive is taken as
 * that late answer and dropped. */
#define UDP_DEPTH 2
#define UDP_WAIT_MS 80
static SOCKET s_udp = INVALID_SOCKET;
static serial_port_t *s_ser;             /* or the COM port */
static uint8_t s_sbuf[2048];             /* COM: bytes not yet split into packets */
static size_t s_sn;
static struct sockaddr_in s_srv;
static uint8_t s_q[8][9];                /* AMBE answers not yet handed out, oldest first */
static int s_qn, s_skip;
static unsigned s_sent, s_given;
static unsigned s_lost;
static uint8_t s_ctl_cmd;                /* last control answer: command byte */
static void (*s_vlog)(const char *line);
static const uint8_t SILENCE[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };

static void vlogf(const char *fmt, const char *a)
{
    char line[200];
    snprintf(line, sizeof(line), fmt, a);
    if (s_vlog) {
        s_vlog(line);
    }
}

static bool remote(void)
{
    return s_udp != INVALID_SOCKET || s_ser;
}

static void udp_tx(const uint8_t *pkt, int len)
{
    if (s_ser) {
        serial_write(s_ser, pkt, (size_t)len);
    } else {
        sendto(s_udp, (const char *)pkt, len, 0, (const struct sockaddr *)&s_srv, sizeof(s_srv));
    }
}

/* COM: the next whole packet in s_sbuf (61 <len hi> <len lo> <type> <len bytes>), skipping anything else (a boot
 * message after a reset); 0 if none yet. */
static int split_packet(uint8_t *b, int max)
{
    for (;;) {
        size_t i = 0;
        while (i < s_sn && s_sbuf[i] != 0x61) {
            ++i;
        }
        memmove(s_sbuf, s_sbuf + i, s_sn - i);
        s_sn -= i;
        if (s_sn < 4) {
            return 0;
        }
        size_t len = ((size_t)s_sbuf[1] << 8 | s_sbuf[2]) + 4;
        if (len > 400 || (int)len > max || s_sbuf[3] > 0x02) {
            memmove(s_sbuf, s_sbuf + 1, --s_sn);       /* not a packet start */
            continue;
        }
        if (s_sn < len) {
            return 0;
        }
        memcpy(b, s_sbuf, len);
        memmove(s_sbuf, s_sbuf + len, s_sn - len);
        s_sn -= len;
        return (int)len;
    }
}

/* One packet from the encoder, waiting up to wait_ms; 0 if none. */
static int next_packet(uint8_t *b, int max, int wait_ms)
{
    if (s_ser) {
        DWORD t0 = GetTickCount();
        for (;;) {
            int n = split_packet(b, max);
            if (n > 0) {
                return n;
            }
            int left = wait_ms - (int)(GetTickCount() - t0);
            if (s_sn == sizeof(s_sbuf)) {
                s_sn = 0;                                /* garbage only */
            }
            int got = serial_read(s_ser, s_sbuf + s_sn, sizeof(s_sbuf) - s_sn, left > 0 ? (unsigned)left : 0);
            if (got <= 0) {
                return 0;
            }
            s_sn += (size_t)got;
        }
    }
    for (;;) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s_udp, &rd);
        struct timeval tv = { 0, wait_ms * 1000 };
        if (select(0, &rd, NULL, NULL, &tv) <= 0) {
            return 0;
        }
        struct sockaddr_in from;
        int fl = sizeof(from);
        int n = recvfrom(s_udp, (char *)b, max, 0, (struct sockaddr *)&from, &fl);
        if (n >= 4 && b[0] == 0x61 && from.sin_addr.s_addr == s_srv.sin_addr.s_addr) {
            return n;
        }
    }
}

/* Takes in what has arrived, waiting up to wait_ms for the first packet; true if something came. */
static bool udp_rx(int wait_ms)
{
    bool got = false;
    for (;;) {
        uint8_t b[600];
        int n = next_packet(b, sizeof(b), got ? 0 : wait_ms);
        if (n <= 0) {
            return got;
        }
        got = true;
        if (b[3] == 0x01 && n == 15) {           /* AMBE 61 00 0B 01 01 48 <9> */
            if (s_skip > 0) {
                s_skip--;                        /* the late answer of a frame already sent as silence */
                continue;
            }
            if (s_qn == 8) {
                memmove(s_q[0], s_q[1], 7 * 9);
                s_qn = 7;
            }
            memcpy(s_q[s_qn++], b + 6, 9);
        } else if (b[3] == 0x00 && n >= 5) {
            s_ctl_cmd = b[4];
        }
    }
}

/* Sends a control packet and waits for the answer with the given command byte (two tries). */
static bool udp_control(const uint8_t *pkt, int len, uint8_t answer)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        s_ctl_cmd = 0;
        udp_tx(pkt, len);
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 300) {
            udp_rx(50);
            if (s_ctl_cmd == answer) {
                return true;
            }
        }
    }
    return false;
}

bool vocoder_connect(const char *server, void (*log)(const char *line))
{
    vocoder_disconnect();
    s_vlog = log;
    if (!server || !server[0]) {
        return true;                             /* built in */
    }
    char host[64];
    snprintf(host, sizeof(host), "%s", server);
    static const uint8_t prodid[] = { 0x61, 0x00, 0x01, 0x00, 0x30 };
    if (!_strnicmp(host, "COM", 3)) {           /* DV3000 over USB (the ESP32-S3 in USB mode) */
        s_ser = serial_open_baud(host, 460800);
        if (!s_ser) {
            vlogf("[E] encoder: cannot open %s (in use, or not there?)", host);
            return false;
        }
        s_sn = 0;
        if (!udp_control(prodid, sizeof(prodid), 0x30)) {
            vlogf("[E] encoder: no DV3000 answer on %s - is the S3 in USB mode (GPIO4 to GND at boot)?", host);
            vocoder_disconnect();
            return false;
        }
        vlogf("encoder: %s answers (DV3000 over USB); it encodes, this PC decodes", host);
        return true;
    }
    if (!strncmp(host, "udp:", 4)) {
        memmove(host, host + 4, strlen(host + 4) + 1);
    }
    int port = 2460;
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = 0;
        port = atoi(colon + 1);
    }
    memset(&s_srv, 0, sizeof(s_srv));
    s_srv.sin_family = AF_INET;
    s_srv.sin_port = htons((u_short)port);
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    if (getaddrinfo(host, NULL, &hints, &ai) != 0 || !ai) {
        vlogf("[E] encoder: cannot resolve \"%s\"", host);
        return false;
    }
    s_srv.sin_addr = ((struct sockaddr_in *)ai->ai_addr)->sin_addr;
    freeaddrinfo(ai);
    s_udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_udp == INVALID_SOCKET) {
        return false;
    }
    BOOL off = FALSE;
    DWORD ret;
    WSAIoctl(s_udp, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), NULL, 0, &ret, NULL, NULL);   /* SIO_UDP_CONNRESET */
    if (!udp_control(prodid, sizeof(prodid), 0x30)) {
        vlogf("[E] encoder: no answer from %s (UDP 2460) - is the ESP32 on and reachable?", server);
        vocoder_disconnect();
        return false;
    }
    vlogf("encoder: %s answers (DV3000 over UDP); it encodes, this PC decodes", server);
    return true;
}

void vocoder_disconnect(void)
{
    if (s_udp != INVALID_SOCKET) {
        closesocket(s_udp);
        s_udp = INVALID_SOCKET;
    }
    if (s_ser) {
        serial_close(s_ser);
        s_ser = NULL;
    }
    s_qn = s_skip = 0;
    s_sent = s_given = 0;
}

int vocoder_latency_frames(void)
{
    return remote() ? UDP_DEPTH : 0;
}

void vocoder_tune(const char *spec, void (*log)(const char *line))
{
    char line[160];
    const char *p = spec;
    while (p && *p) {
        while (*p == ' ' || *p == ',' || *p == ';') {
            ++p;
        }
        if (!*p) {
            break;
        }
        int id = 0, value = 0, used = 0;
        if (sscanf(p, "%d = %d%n", &id, &value, &used) == 2 && id > 0 && id < 256) {
            uint8_t pkt[8] = { 0x61, 0x00, 0x04, 0x00, 0xF2, (uint8_t)id, (uint8_t)((uint16_t)value >> 8),
                               (uint8_t)value };
            if (id == 26) {
                mbe_ambe2400_chip_model = value != 0;   /* the decoder here follows the encoder's pitch model */
            }
            if (remote()) {
                if (!udp_control(pkt, sizeof(pkt), 0xF2) && log) {
                    snprintf(line, sizeof(line), "[W] tuning: no answer to F2 id %d from the encoder", id);
                    log(line);
                }
            } else {
                dv3000_protocol_reset_stream();
                dv3000_protocol_feed(pkt, sizeof(pkt));
            }
            if (log) {
                snprintf(line, sizeof(line), "tuning: F2 id %d = %d", id, value);
                log(line);
            }
            p += used;
        } else {
            if (log) {
                snprintf(line, sizeof(line), "[W] tuning: cannot read \"%.40s\" (expected id=value,...)", p);
                log(line);
            }
            break;
        }
    }
}

void vocoder_seed_noise(const int16_t *pcm, int frames)
{
    if (frames <= 0) {
        return;
    }
    if (remote()) {               /* F2 id 25 (firmware without it just ignores it) */
        int floor = (int)(dv3000_protocol_noise_floor(pcm, (size_t)frames) + 0.5f);
        if (floor > 0) {
            uint8_t pkt[8] = { 0x61, 0x00, 0x04, 0x00, 0xF2, 25, (uint8_t)(floor >> 8), (uint8_t)floor };
            udp_control(pkt, sizeof(pkt), 0xF2);
        }
        return;
    }
    dv3000_protocol_seed_noise(pcm, (size_t)frames);
}

void vocoder_tx_start(void)
{
    static const uint8_t reset[] = { 0x61, 0x00, 0x01, 0x00, 0x33 };
    if (remote()) {
        if (!udp_control(reset, sizeof(reset), 0x39)) {
            vlogf("[W] encoder: no READY after reset from %s", "the remote encoder");
        }
        s_qn = s_skip = 0;                       /* answers of the previous transmission are not ours */
        s_sent = s_given = 0;
        s_lost = 0;
        return;
    }
    dv3000_protocol_reset_stream();
    dv3000_protocol_feed(reset, sizeof(reset));
}

void vocoder_encode(const int16_t pcm[160], uint8_t ambe[9])
{
    uint8_t pkt[6 + 320] = { 0x61, 0x01, 0x42, 0x02, 0x00, 0xA0 };
    for (int i = 0; i < 160; ++i) {
        pkt[6 + 2 * i] = (uint8_t)((uint16_t)pcm[i] >> 8);
        pkt[7 + 2 * i] = (uint8_t)pcm[i];
    }
    if (remote()) {
        udp_tx(pkt, sizeof(pkt));
        s_sent++;
        udp_rx(0);
        if (s_sent <= UDP_DEPTH) {
            memcpy(ambe, SILENCE, 9);            /* the first UDP_DEPTH frames: nothing due yet */
            return;
        }
        DWORD t0 = GetTickCount();               /* the answer to frame s_given is due now */
        while (s_qn == 0 && GetTickCount() - t0 < UDP_WAIT_MS) {
            udp_rx(10);
        }
        s_given++;
        if (s_qn == 0) {
            memcpy(ambe, SILENCE, 9);            /* given up on: silence, and drop it if it still comes */
            s_lost++;
            s_skip++;
            return;
        }
        memcpy(ambe, s_q[0], 9);
        memmove(s_q[0], s_q[1], (size_t)(s_qn - 1) * 9);
        s_qn--;
        return;
    }
    s_reply_len = 0;
    dv3000_protocol_feed(pkt, sizeof(pkt));
    if (s_reply_len == 15 && s_reply[3] == 0x01) {
        memcpy(ambe, s_reply + 6, 9);
    } else {
        static const uint8_t silence[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };
        memcpy(ambe, ambe_codec_is_2450() ? ambe_codec_silence() : silence, 9);
    }
}

unsigned vocoder_lost(void)
{
    return s_lost;
}

void vocoder_rx_start(void)
{
    ambe_codec_reset();
}

bool vocoder_decode(const uint8_t ambe[9], int16_t pcm[160])
{
    if (!ambe_decode_dstar(ambe, pcm)) {
        memset(pcm, 0, 160 * sizeof(int16_t));
        return false;
    }
    return true;
}
