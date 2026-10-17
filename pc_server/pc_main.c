/* PC (Windows) version of the DV3000 / AMBE-3000R compatible server: the same codec and protocol code as the
 * ESP32 firmware (main/ambe_codec.c, main/dv3000_protocol.c, main/noise_reduce.c), served over UDP like
 * AMBEserver, so BlueDV's "AMBE server" works with no vocoder hardware at all.
 *
 *   ambe_pc_server [-p port] [-b bind-address]      defaults: port 2460, 127.0.0.1 (this PC only)
 *   -b 0.0.0.0 also accepts other PCs on the LAN (Windows Firewall will ask). */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ambe_codec.h"
#include "dv3000_protocol.h"
#include "esp_timer.h"

#ifndef SIO_UDP_CONNRESET                    /* not in MinGW's headers */
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#define STATS_INTERVAL_MS 10000

static SOCKET s_udp = INVALID_SOCKET;
static struct sockaddr_in s_peer;
static LARGE_INTEGER s_qpc_freq, s_qpc_start;

int64_t esp_timer_get_time(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (int64_t)((now.QuadPart - s_qpc_start.QuadPart) * 1000000 / s_qpc_freq.QuadPart);
}

/* Protocol layer -> network: every reply goes back to the sender of the datagram being processed. */
static bool udp_tx(const uint8_t *data, size_t len)
{
    return sendto(s_udp, (const char *)data, (int)len, 0, (struct sockaddr *)&s_peer, sizeof(s_peer)) == (int)len;
}

static void usage(void)
{
    fprintf(stderr, "usage: ambe_pc_server [-p port] [-b bind-address]\n"
                    "  -p  UDP port (default 2460)\n"
                    "  -b  address to listen on (default 127.0.0.1; 0.0.0.0 = all interfaces)\n");
}

int main(int argc, char **argv)
{
    unsigned port = 2460;
    const char *bind_addr = "127.0.0.1";
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            bind_addr = argv[++i];
        } else {
            usage();
            return 2;
        }
    }
    if (port == 0 || port > 65535) {
        usage();
        return 2;
    }

    QueryPerformanceFrequency(&s_qpc_freq);
    QueryPerformanceCounter(&s_qpc_start);

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }
    if (!ambe_codec_init()) {
        return 1;
    }
    dv3000_protocol_init(udp_tx);

    s_udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    if (s_udp == INVALID_SOCKET || inet_pton(AF_INET, bind_addr, &a.sin_addr) != 1 ||
        bind(s_udp, (struct sockaddr *)&a, sizeof(a)) != 0) {
        fprintf(stderr, "cannot listen on UDP %s:%u (error %d; port in use?)\n", bind_addr, port, WSAGetLastError());
        return 1;
    }
    /* Windows reports an ICMP "port unreachable" for an earlier reply as WSAECONNRESET on the next recvfrom
     * (e.g. BlueDV restarted on a new port); turn that off so the server never sees a fake error. */
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(s_udp, SIO_UDP_CONNRESET, &off, sizeof(off), NULL, 0, &ret, NULL, NULL);
    DWORD tmo = 1000;
    setsockopt(s_udp, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo));

    fprintf(stderr, "[I] DV3000 compatible server listening on UDP %s:%u (Ctrl+C to stop)\n", bind_addr, port);

    uint8_t buf[2048];
    int64_t next_stats = esp_timer_get_time() + STATS_INTERVAL_MS * 1000LL;
    for (;;) {
        struct sockaddr_in pa;
        int pl = sizeof(pa);
        int n = recvfrom(s_udp, (char *)buf, sizeof(buf), 0, (struct sockaddr *)&pa, &pl);
        if (n > 0) {
            if (pa.sin_addr.s_addr != s_peer.sin_addr.s_addr || pa.sin_port != s_peer.sin_port) {
                char ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &pa.sin_addr, ip, sizeof(ip));
                fprintf(stderr, "[I] UDP client: %s:%u\n", ip, (unsigned)ntohs(pa.sin_port));
            }
            s_peer = pa;
            dv3000_protocol_reset_stream();          /* a datagram is a whole packet: start clean */
            dv3000_protocol_feed(buf, (size_t)n);
        } else if (n == SOCKET_ERROR && WSAGetLastError() != WSAETIMEDOUT) {
            fprintf(stderr, "[E] recvfrom error %d\n", WSAGetLastError());
            Sleep(100);
        }

        if (esp_timer_get_time() >= next_stats) {
            next_stats += STATS_INTERVAL_MS * 1000LL;
            uint32_t frames, avg, max, nr, enc;
            dv3000_get_proc_stats(&frames, &avg, &max, &nr, &enc);
            if (frames) {
                fprintf(stderr, "[I] encoded %u frames: avg %u us (NR %u, encoder %u), max %u us\n",
                        (unsigned)frames, (unsigned)avg, (unsigned)nr, (unsigned)enc, (unsigned)max);
            }
        }
    }
}
