#include "console.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_parse.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "player.h"
#include "sdkconfig.h"
#include "status.h"
#include "wifi_net.h"

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#else
#include "driver/uart.h"
#define CON_UART ((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM)
#endif

/* ---------------------------------------------------------------- port */
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
static void io_raw(const char *s, size_t n)
{
    usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(50));
}

static bool io_getc(uint8_t *ch)
{
    return usb_serial_jtag_read_bytes(ch, 1, portMAX_DELAY) == 1;
}

static bool io_init(void)
{
    usb_serial_jtag_driver_config_t c = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    c.rx_buffer_size = 512;
    c.tx_buffer_size = 1024;
    return usb_serial_jtag_driver_install(&c) == ESP_OK;
}
#else
static void io_raw(const char *s, size_t n)
{
    uart_write_bytes(CON_UART, s, n);
}

static bool io_getc(uint8_t *ch)
{
    return uart_read_bytes(CON_UART, ch, 1, portMAX_DELAY) == 1;
}

static bool io_init(void)
{
    return uart_driver_install(CON_UART, 512, 1024, 0, NULL, 0) == ESP_OK;
}
#endif

static void out(const char *s)
{
    char tmp[128];
    size_t k = 0;
    for (; *s; ++s) {
        if (k > sizeof(tmp) - 3) {
            io_raw(tmp, k);
            k = 0;
        }
        if (*s == '\n') {
            tmp[k++] = '\r';
        }
        tmp[k++] = *s;
    }
    if (k) {
        io_raw(tmp, k);
    }
}

static void outf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void outf(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    out(b);
}

static int readline(const char *prompt, char *buf, size_t n)
{
    size_t len = 0;
    int esc = 0;
    bool last_cr = false;
    out(prompt);
    for (;;) {
        uint8_t ch;
        if (!io_getc(&ch)) {
            continue;
        }
        if (esc == 1) {
            esc = (ch == '[' || ch == 'O') ? 2 : 0;
            continue;
        }
        if (esc == 2) {
            if (ch >= 0x40 && ch <= 0x7E) {
                esc = 0;
            }
            continue;
        }
        if (ch == 0x1B) {
            esc = 1;
            continue;
        }
        if (ch == '\n' && last_cr) {
            last_cr = false;
            continue;
        }
        last_cr = (ch == '\r');
        if (ch == '\r' || ch == '\n') {
            out("\n");
            buf[len] = '\0';
            return (int)len;
        }
        if (ch == 0x03) {
            out("^C\n");
            buf[0] = '\0';
            return 0;
        }
        if (ch == 0x08 || ch == 0x7F) {
            if (len) {
                len--;
                io_raw("\b \b", 3);
            }
            continue;
        }
        if (ch >= 0x20 && ch < 0x7F && len < n - 1) {
            buf[len++] = (char)ch;
            io_raw((const char *)&ch, 1);
        }
    }
}

/* ---------------------------------------------------------------- commands */
static void upcase(char *s)
{
    for (; *s; ++s) {
        *s = (char)toupper((unsigned char)*s);
    }
}

static void show(void)
{
    radio_cfg_t c;
    cfg_get(&c);
    char ip[16], mask[16], gw[16], dns[16];
    outf("Wi-Fi     : SSID \"%s\"  password %s\n", c.net.ssid, c.net.pass[0] ? "(set)" : "(none)");
    if (c.net.dhcp) {
        out("IP        : DHCP\n");
    } else {
        cfg_ipv4_str(c.net.ip, ip);
        cfg_ipv4_str(c.net.mask, mask);
        cfg_ipv4_str(c.net.gw, gw);
        cfg_ipv4_str(c.net.dns, dns);
        outf("IP        : static %s  mask %s  gw %s  dns %s\n", ip, mask, gw, dns);
    }
    outf("Callsign  : %s  (our module %c)\n", c.callsign[0] ? c.callsign : "(not set: call <CALLSIGN>)", c.mymod);
    outf("Reflector : %s %c  host %s  %s port %u\n", c.reflector, c.module, c.host,
         c.proto == REFL_DCS ? "DCS" : "DExtra", (unsigned)radio_cfg_port(&c));
    outf("Volume    : %d / %d%s\n", c.volume, VOLUME_MAX, status_muted() ? "  (muted)" : "");
}

static void status(void)
{
    radio_status_t st;
    status_get(&st);
    wifi_net_print_status(out);
    radio_cfg_t c;
    cfg_get(&c);
    if (st.addr[0]) {
        outf("Link      : %s  %s %c  %s -> %s:%u\n", link_state_name(st.link), c.reflector, c.module, c.host, st.addr,
             (unsigned)st.port);
    } else {
        outf("Link      : %s  %s %c  %s (not resolved yet)\n", link_state_name(st.link), c.reflector, c.module, c.host);
    }
    if (st.rx_active) {
        outf("Receiving : %s/%s  UR %s  RPT1 %s  \"%s\"\n", st.rx_my, st.rx_suffix, st.rx_ur, st.rx_rpt1, st.rx_msg);
    }
    if (st.last_my[0]) {
        outf("Last heard: %s\n", st.last_my);
    }
    outf("Calls %u   lost frames %u   buffer underruns %u   free heap %u\n", (unsigned)st.calls,
         (unsigned)st.lost_frames, (unsigned)st.underruns, (unsigned)esp_get_free_heap_size());
}

static void help(void)
{
    out("Commands (settings are saved at once):\n"
        "  show                          settings\n"
        "  status                        Wi-Fi, link, what is being received\n"
        "  wifi <SSID> [password]        Wi-Fi network (use \"quotes\" for spaces); reboot to apply\n"
        "  ip dhcp                       get the address by DHCP (default); reboot to apply\n"
        "  ip <addr> <mask> <gw> [dns]   static address; reboot to apply\n"
        "  scan                          list Wi-Fi networks\n"
        "  call <CALLSIGN>               your callsign for the link (required)\n"
        "  refl <NAME> <MODULE> [HOST] [dextra|dcs] [port]\n"
        "                                reflector; HOST = IP address or DNS name, e.g.\n"
        "                                  refl XLX080 B 121.81.85.6\n"
        "                                  refl XLX123 C xlx123.example.org dcs\n"
        "                                (HOST may be left out only when NAME stays the same)\n"
        "  host <HOST>                   change only the address (IP or DNS name)\n"
        "  module <A..Z>                 change only the module\n"
        "  proto <dextra|dcs>            link protocol (DExtra UDP 30001, DCS UDP 30051)\n"
        "  relink                        unlink and link again\n"
        "  vol <0..20>                   volume (14 = 0 dB)\n"
        "  mute | unmute\n"
        "  beep                          1 kHz test tone for 1 s (check the speaker wiring)\n"
        "  reboot\n"
        "  factory                       erase all settings and reboot\n");
}

static void execute(char *line)
{
    char *argv[8];
    int argc = cfg_tokenize(line, argv, 8);
    if (argc <= 0) {
        if (argc < 0) {
            out("ERR: bad quotes or too many words\n");
        }
        return;
    }
    char *cmd = argv[0];
    for (char *p = cmd; *p; ++p) {
        *p = (char)tolower((unsigned char)*p);
    }
    radio_cfg_t c;
    cfg_get(&c);

    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        help();
    } else if (!strcmp(cmd, "show")) {
        show();
    } else if (!strcmp(cmd, "status")) {
        status();
    } else if (!strcmp(cmd, "scan")) {
        wifi_net_scan_print(out);
    } else if (!strcmp(cmd, "wifi") && (argc == 2 || argc == 3)) {
        const char *pass = argc == 3 ? argv[2] : "";
        if (!cfg_valid_ssid(argv[1]) || !cfg_valid_pass(pass)) {
            out("ERR: SSID 1..32 bytes, password empty (open network) or 8..64 characters\n");
            return;
        }
        snprintf(c.net.ssid, sizeof(c.net.ssid), "%s", argv[1]);
        snprintf(c.net.pass, sizeof(c.net.pass), "%s", pass);
        cfg_set(&c, true) ? out("saved. Type 'reboot' to connect.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "ip") && argc == 2 && !strcmp(argv[1], "dhcp")) {
        c.net.dhcp = true;
        cfg_set(&c, true) ? out("saved. Type 'reboot' to apply.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "ip") && (argc == 4 || argc == 5)) {
        uint32_t ip, mask, gw, dns = 0;
        if (!cfg_parse_ipv4(argv[1], &ip) || !cfg_parse_netmask(argv[2], &mask) || !cfg_parse_ipv4(argv[3], &gw) ||
            (argc == 5 && !cfg_parse_ipv4(argv[4], &dns))) {
            out("ERR: e.g.  ip 192.168.1.60 255.255.255.0 192.168.1.1 [192.168.1.1]\n");
            return;
        }
        const char *why = cfg_check_static(ip, mask, gw);
        if (why) {
            outf("ERR: %s\n", why);
            return;
        }
        c.net.dhcp = false;
        c.net.ip = ip;
        c.net.mask = mask;
        c.net.gw = gw;
        c.net.dns = argc == 5 ? dns : gw;
        cfg_set(&c, true) ? out("saved. Type 'reboot' to apply.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "call") && argc == 2) {
        upcase(argv[1]);
        if (!radio_cfg_valid_callsign(argv[1])) {
            out("ERR: callsign 3..8 letters and digits, e.g.  call JA1ABC\n");
            return;
        }
        snprintf(c.callsign, sizeof(c.callsign), "%s", argv[1]);
        cfg_set(&c, true) ? outf("saved: %s. Linking.\n", c.callsign) : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "refl") && argc >= 3 && argc <= 6) {
        upcase(argv[1]);
        upcase(argv[2]);
        if (!radio_cfg_valid_reflector(argv[1]) || strlen(argv[2]) != 1 || !isalpha((unsigned char)argv[2][0])) {
            out("ERR: e.g.  refl XLX080 B 121.81.85.6 dextra\n");
            return;
        }
        if (argc < 4 && strcmp(c.reflector, argv[1]) != 0) {
            outf("ERR: give the address of %s too (IP or DNS name), e.g.  refl %s %c xlx.example.org\n", argv[1], argv[1],
                 argv[2][0]);
            return;
        }
        snprintf(c.reflector, sizeof(c.reflector), "%s", argv[1]);
        c.module = argv[2][0];
        if (argc >= 4) {
            if (strlen(argv[3]) > RCFG_HOST_MAX) {
                out("ERR: host name too long\n");
                return;
            }
            for (const char *h = argv[3]; *h; ++h) {
                if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-') {
                    out("ERR: host is an IPv4 address or a DNS name (letters, digits, '.', '-')\n");
                    return;
                }
            }
            snprintf(c.host, sizeof(c.host), "%s", argv[3]);
        }
        if (argc >= 5) {
            if (!strcasecmp(argv[4], "dextra")) {
                c.proto = REFL_DEXTRA;
            } else if (!strcasecmp(argv[4], "dcs")) {
                c.proto = REFL_DCS;
            } else {
                out("ERR: protocol is dextra or dcs\n");
                return;
            }
            c.port = 0;
        }
        if (argc == 6) {
            uint16_t port;
            if (!cfg_parse_port(argv[5], &port)) {
                out("ERR: port 1..65535\n");
                return;
            }
            c.port = port;
        }
        cfg_set(&c, true) ? out("saved. Linking.\n") : out("ERR: save failed\n");
        show();
    } else if (!strcmp(cmd, "host") && argc == 2) {
        if (strlen(argv[1]) > RCFG_HOST_MAX) {
            out("ERR: host name too long\n");
            return;
        }
        for (const char *h = argv[1]; *h; ++h) {
            if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-') {
                out("ERR: host is an IPv4 address or a DNS name (letters, digits, '.', '-')\n");
                return;
            }
        }
        snprintf(c.host, sizeof(c.host), "%s", argv[1]);
        cfg_set(&c, true) ? outf("saved: host %s. Linking.\n", c.host) : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "module") && argc == 2 && strlen(argv[1]) == 1 && isalpha((unsigned char)argv[1][0])) {
        c.module = (char)toupper((unsigned char)argv[1][0]);
        cfg_set(&c, true) ? outf("saved: module %c. Linking.\n", c.module) : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "proto") && argc == 2 && (!strcasecmp(argv[1], "dextra") || !strcasecmp(argv[1], "dcs"))) {
        c.proto = !strcasecmp(argv[1], "dcs") ? REFL_DCS : REFL_DEXTRA;
        c.port = 0;
        cfg_set(&c, true) ? out("saved. Linking.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "relink")) {
        cfg_request_relink();
        out("linking again\n");
    } else if (!strcmp(cmd, "vol") && argc == 2) {
        int v = atoi(argv[1]);
        if (v < 0 || v > VOLUME_MAX) {
            out("ERR: volume 0..20\n");
            return;
        }
        status_set_muted(false);
        cfg_set_volume(v, true);
        outf("volume %d\n", v);
    } else if (!strcmp(cmd, "mute")) {
        status_set_muted(true);
    } else if (!strcmp(cmd, "unmute")) {
        status_set_muted(false);
    } else if (!strcmp(cmd, "beep")) {
        player_push_beep();
    } else if (!strcmp(cmd, "reboot")) {
        out("rebooting\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else if (!strcmp(cmd, "factory")) {
        radio_cfg_erase();
        out("settings erased, rebooting\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else {
        out("? type 'help'\n");
    }
}

static void console_task(void *arg)
{
    (void)arg;
    static char line[160];
    vTaskDelay(pdMS_TO_TICKS(500));
    out("\n=== XLX radio (D-STAR reflector receiver) ===  type 'help'\n");
    radio_cfg_t c;
    cfg_get(&c);
    if (!c.net.ssid[0]) {
        out("Wi-Fi is not set:  wifi <SSID> <password>  then  reboot\n");
    }
    if (!c.callsign[0]) {
        out("Callsign is not set:  call <CALLSIGN>\n");
    }
    for (;;) {
        if (readline("xlx> ", line, sizeof(line)) > 0) {
            execute(line);
        }
    }
}

bool console_start(void)
{
    if (!io_init()) {
        ESP_LOGE("console", "console port driver setup failed");
        return false;
    }
    return xTaskCreatePinnedToCore(console_task, "console", 6144, NULL, 3, NULL, 0) == pdPASS;
}
