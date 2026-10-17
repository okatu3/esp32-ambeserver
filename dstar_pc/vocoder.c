#include "vocoder.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "ambe_codec.h"
#include "dv3000_protocol.h"
#include "esp_timer.h"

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
            dv3000_protocol_reset_stream();
            dv3000_protocol_feed(pkt, sizeof(pkt));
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

void vocoder_tx_start(void)
{
    static const uint8_t reset[] = { 0x61, 0x00, 0x01, 0x00, 0x33 };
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
    s_reply_len = 0;
    dv3000_protocol_feed(pkt, sizeof(pkt));
    if (s_reply_len == 15 && s_reply[3] == 0x01) {
        memcpy(ambe, s_reply + 6, 9);
    } else {
        static const uint8_t silence[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };
        memcpy(ambe, silence, 9);
    }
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
