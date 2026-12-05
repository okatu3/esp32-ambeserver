#include "vocoder.h"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ambe_codec.h"
#include "audio_pre.h"
#include "serial_win.h"
#ifdef DSTAR_PC_HAVE_MBE_RS
#include "mbe_rs.h"
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
#include "ambe.h"                                /* va3bpf/dmr-vocoder c/ambe (fixed point) */
static ambe_encoder s_dv_enc;
static ambe_decoder s_dv_dec;
#endif

static bool connected(void);
static bool remote_decode(const uint8_t ambe[9], int16_t pcm[160]);
static void remote_dec_reset(void);

/* ---------------------------------------------------------------- decoder choice */
static vocoder_decoder_t s_decoder = VOCODER_DEC_MBELIB;
#ifdef DSTAR_PC_HAVE_MBE_RS
static mbers_dstar *s_mbers;             /* made on first use */
#endif

/* ---------------------------------------------------------------- built-in encoder choice */
static vocoder_encoder_t s_encoder = VOCODER_ENC_MBELIB;
#ifdef DSTAR_PC_HAVE_MBE_RS
static mbers_dstar_enc *s_mbers_enc;     /* made on first use */
#endif

bool vocoder_encoder_available(vocoder_encoder_t e)
{
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (e == VOCODER_ENC_MBERS) {
        return true;
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    if (e == VOCODER_ENC_DMRVOC) {
        return true;
    }
#endif
    if (e == VOCODER_ENC_REMOTE) {
        return connected();
    }
    return e == VOCODER_ENC_MBELIB;
}

const char *vocoder_encoder_name(vocoder_encoder_t e)
{
    return e == VOCODER_ENC_MBERS ? "mbe-rs" : (e == VOCODER_ENC_DMRVOC ? "dmr-vocoder" :
                                                 (e == VOCODER_ENC_REMOTE ? "DV3000 (ESP32)" : "mbelib-neo"));
}

bool vocoder_set_encoder(vocoder_encoder_t e)
{
    if (!vocoder_encoder_available(e)) {
        s_encoder = VOCODER_ENC_MBELIB;
        return false;
    }
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (e == VOCODER_ENC_MBERS && !s_mbers_enc) {
        s_mbers_enc = mbers_dstar_enc_new();
    }
    if (s_mbers_enc) {
        mbers_dstar_enc_reset(s_mbers_enc);
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    ambe_enc_init_dstar(&s_dv_enc);
#endif
    s_encoder = e;
    return true;
}

vocoder_encoder_t vocoder_encoder(void)
{
    return s_encoder;
}

static bool mbers_encoding(void)
{
#ifdef DSTAR_PC_HAVE_MBE_RS
    return s_encoder == VOCODER_ENC_MBERS && s_mbers_enc;
#else
    return false;
#endif
}

bool vocoder_init(void)
{
    audio_pre_init();
    return ambe_codec_init();
}

bool vocoder_decoder_available(vocoder_decoder_t d)
{
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (d == VOCODER_DEC_MBERS) {
        return true;
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    if (d == VOCODER_DEC_DMRVOC) {
        return true;
    }
#endif
    if (d == VOCODER_DEC_REMOTE) {
        return connected();
    }
    return d == VOCODER_DEC_MBELIB;
}

const char *vocoder_decoder_name(vocoder_decoder_t d)
{
    return d == VOCODER_DEC_MBERS ? "mbe-rs" : (d == VOCODER_DEC_DMRVOC ? "dmr-vocoder" :
                                                 (d == VOCODER_DEC_REMOTE ? "DV3000 (ESP32)" : "mbelib-neo"));
}

bool vocoder_set_decoder(vocoder_decoder_t d)
{
    if (!vocoder_decoder_available(d)) {
        s_decoder = VOCODER_DEC_MBELIB;
        return false;
    }
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (d == VOCODER_DEC_MBERS && !s_mbers) {
        s_mbers = mbers_dstar_new();
    }
    if (s_mbers) {
        mbers_dstar_reset(s_mbers);
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    ambe_dec_init(&s_dv_dec);
#endif
    s_decoder = d;
    return true;
}

vocoder_decoder_t vocoder_decoder(void)
{
    return s_decoder;
}

/* ---------------------------------------------------------------- remote encoder (ESP32 / pc_server over UDP) */
/* The same DV3000 packets over UDP 2460, or over a COM port (the ESP32-S3 in USB mode, DTR and RTS kept off:
 * RTS alone on restarts the S3, docs/PROTOCOL.md). The encoder runs there; decoding stays here.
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

static bool connected(void)
{
    return s_udp != INVALID_SOCKET || s_ser;
}

/* encoding runs on the DV3000 */
static bool remote(void)
{
    return connected() && s_encoder == VOCODER_ENC_REMOTE;
}

/* Decoded speech from the DV3000: 61 01 42 02 00 A0 <160 samples, big endian> */
static int16_t s_pcm_ans[160];
static bool s_pcm_have;
static int s_pcm_skip;                   /* late answers of frames already played as silence */
#define DEC_WAIT_MS 60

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
        } else if (b[3] == 0x02 && n == 6 + 320 && b[4] == 0x00 && b[5] == 0xA0) {
            if (s_pcm_skip > 0) {
                s_pcm_skip--;
                continue;
            }
            for (int i = 0; i < 160; ++i) {
                s_pcm_ans[i] = (int16_t)((uint16_t)b[6 + 2 * i] << 8 | b[7 + 2 * i]);
            }
            s_pcm_have = true;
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
            vlogf("[E] DV3000: cannot open %s (in use, or not there?)", host);
            return false;
        }
        s_sn = 0;
        if (!udp_control(prodid, sizeof(prodid), 0x30)) {
            vlogf("[E] DV3000: no answer on %s - is the S3 in USB mode (GPIO4 to GND at boot)?", host);
            vocoder_disconnect();
            return false;
        }
        vlogf("DV3000: %s answers (over USB)", host);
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
        vlogf("[E] DV3000: cannot resolve \"%s\"", host);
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
        vlogf("[E] DV3000: no answer from %s (UDP 2460) - is the ESP32 on and reachable?", server);
        vocoder_disconnect();
        return false;
    }
    vlogf("DV3000: %s answers (over UDP)", server);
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
    s_pcm_have = false;
    s_pcm_skip = 0;
    if (s_encoder == VOCODER_ENC_REMOTE) {
        s_encoder = VOCODER_ENC_MBELIB;
    }
    if (s_decoder == VOCODER_DEC_REMOTE) {
        s_decoder = VOCODER_DEC_MBELIB;
    }
}

/* Resets the DV3000 before a received call (PKT_RESET: its encoder too, idle while receiving). */
static void remote_dec_reset(void)
{
    static const uint8_t reset[] = { 0x61, 0x00, 0x01, 0x00, 0x33 };
    if (!udp_control(reset, sizeof(reset), 0x39)) {
        vlogf("[W] decoder: no READY after reset from %s", "the DV3000");
    }
    s_pcm_have = false;
    s_pcm_skip = 0;
}

/* One frame through the DV3000's decoder: send, wait for the speech (DEC_WAIT_MS). */
static bool remote_decode(const uint8_t ambe[9], int16_t pcm[160])
{
    uint8_t pkt[6 + 9] = { 0x61, 0x00, 0x0B, 0x01, 0x01, 0x48 };
    memcpy(pkt + 6, ambe, 9);
    s_pcm_have = false;
    udp_tx(pkt, sizeof(pkt));
    DWORD t0 = GetTickCount();
    while (!s_pcm_have && GetTickCount() - t0 < DEC_WAIT_MS) {
        udp_rx(10);
    }
    if (!s_pcm_have) {
        memset(pcm, 0, 160 * sizeof(int16_t));
        s_pcm_skip++;                            /* its answer, if it still comes, is not the next frame's */
        return false;
    }
    memcpy(pcm, s_pcm_ans, sizeof(s_pcm_ans));
    s_pcm_have = false;
    return true;
}

int vocoder_latency_frames(void)
{
    if (remote()) {
        return UDP_DEPTH;
    }
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (mbers_encoding()) {
        /* Relative to the built-in mbelib-neo chain, whose own delay is in the callers' constants (TX_AB_DELAY):
         * mbe-rs looks ahead 3 frames, and its output lags mbelib-neo's by 2 frames (310-320 samples, measured
         * 2026-11-30 on TTS speech through both encoders and the same decoder). */
        return mbers_dstar_enc_latency() - 1;
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    if (s_encoder == VOCODER_ENC_DMRVOC) {
        /* its look-ahead (AMBE_ENC_DELAY) + about one frame more analysis delay than mbelib-neo (measured by
         * cross-correlation on speech, 2026-12-05) */
        return 2;
    }
#endif
    return 0;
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
    audio_pre_reset();
    ambe_codec_reset();
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (s_mbers_enc) {
        mbers_dstar_enc_reset(s_mbers_enc);
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    ambe_enc_init_dstar(&s_dv_enc);
#endif
}

void vocoder_seed_noise(const int16_t *pcm, int frames)
{
    if (frames > 0 && !remote()) {
        audio_pre_seed_noise(pcm, (size_t)frames);
    }
}

void vocoder_encode(const int16_t pcm[160], uint8_t ambe[9])
{
    if (remote()) {
        uint8_t pkt[6 + 320] = { 0x61, 0x01, 0x42, 0x02, 0x00, 0xA0 };
        for (int i = 0; i < 160; ++i) {
            pkt[6 + 2 * i] = (uint8_t)((uint16_t)pcm[i] >> 8);
            pkt[7 + 2 * i] = (uint8_t)pcm[i];
        }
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
    int16_t work[160];
    memcpy(work, pcm, sizeof(work));
    audio_pre_process(work);
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (mbers_encoding()) {
        if (mbers_dstar_enc_encode(s_mbers_enc, work, ambe) < 0) {
            memcpy(ambe, SILENCE, 9);
        }
        return;
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    if (s_encoder == VOCODER_ENC_DMRVOC) {
        if (!ambe_enc_frame(&s_dv_enc, work, ambe)) {
            memcpy(ambe, SILENCE, 9);            /* its look-ahead: nothing out yet */
        }
        return;
    }
#endif
    if (!ambe_encode_dstar(work, ambe)) {
        memcpy(ambe, ambe_codec_is_2450() ? ambe_codec_silence() : SILENCE, 9);
    }
}

unsigned vocoder_lost(void)
{
    return s_lost;
}

void vocoder_rx_start(void)
{
    if (s_decoder == VOCODER_DEC_REMOTE && connected()) {
        remote_dec_reset();
        return;
    }
    ambe_codec_reset();
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (s_mbers) {
        mbers_dstar_reset(s_mbers);
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    ambe_dec_init(&s_dv_dec);
#endif
}

bool vocoder_decode(const uint8_t ambe[9], int16_t pcm[160])
{
    if (s_decoder == VOCODER_DEC_REMOTE && connected()) {
        return remote_decode(ambe, pcm);
    }
#ifdef DSTAR_PC_HAVE_MBE_RS
    if (s_decoder == VOCODER_DEC_MBERS && s_mbers) {
        return mbers_dstar_decode(s_mbers, ambe, pcm) > 0;   /* a repeated / muted frame is still played */
    }
#endif
#ifdef DSTAR_PC_HAVE_DMRVOC
    if (s_decoder == VOCODER_DEC_DMRVOC) {
        int kind = ambe_dec_frame_dstar(&s_dv_dec, ambe, pcm);   /* 'V' 'R' 'E' 'T' 'M' */
        return kind == 'V' || kind == 'R' || kind == 'T';
    }
#endif
    if (!ambe_decode_dstar(ambe, pcm)) {
        memset(pcm, 0, 160 * sizeof(int16_t));
        return false;
    }
    return true;
}
