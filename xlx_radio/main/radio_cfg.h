#pragma once
/* Settings of the radio, kept in NVS (namespace "xlxradio"). */
#include <stdbool.h>
#include <stdint.h>
#include "app_config.h"     /* Wi-Fi part (main/app_config.h), validated by main/cfg_parse.c */
#include "refl.h"

#define RCFG_HOST_MAX 63

typedef struct {
    app_config_t net;                 /* SSID, password, DHCP or static IP, hostname */
    char callsign[9];                 /* our callsign for the link packets, e.g. "JA1ABC" ("" = not set) */
    char mymod;                       /* our module letter in the link packets (default 'D') */
    char reflector[9];                /* e.g. "XLX080" */
    char module;                      /* reflector module, e.g. 'B' */
    char host[RCFG_HOST_MAX + 1];     /* IP address or DNS name */
    uint8_t proto;                    /* refl_proto_t: REFL_DEXTRA or REFL_DCS */
    uint16_t port;                    /* 0 = protocol default (30001 / 30051) */
    uint8_t volume;                   /* 0 (mute) .. 20; 14 = 0 dB */
} radio_cfg_t;

#define VOLUME_MAX   20
#define VOLUME_UNITY 14

void radio_cfg_defaults(radio_cfg_t *c);
bool radio_cfg_init(void);                       /* NVS flash init */
bool radio_cfg_load(radio_cfg_t *c);             /* false = nothing valid stored (c holds the defaults) */
bool radio_cfg_save(const radio_cfg_t *c);
bool radio_cfg_erase(void);

/* Validation helpers for the console. */
bool radio_cfg_valid_callsign(const char *s);    /* 3..8 chars, letters and digits, at least one digit */
bool radio_cfg_valid_reflector(const char *s);   /* XLXnnn, XRFnnn, DCSnnn, REFnnn or any 3..8 letters/digits */
uint16_t radio_cfg_port(const radio_cfg_t *c);   /* the UDP port actually used */

/* Copy of the settings the link task uses (filled from the current settings). */
void radio_cfg_to_refl(const radio_cfg_t *c, refl_cfg_t *r);
