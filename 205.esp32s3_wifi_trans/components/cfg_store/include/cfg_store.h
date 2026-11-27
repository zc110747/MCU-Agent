/* Persistent configuration for the AT module.
 *
 * Why the WiFi driver's own NVS is disabled (CONFIG_ESP_WIFI_NVS_ENABLED=n)
 * -----------------------------------------------------------------------
 * A single logical setting -- "the credentials this module connects with" --
 * with two owners is one owner too many: AT+RESTORE would erase the driver's
 * copy and leave ours still reporting an SSID that no longer connects, and
 * AT+CWJAP would update ours while the driver kept re-using a stale one on the
 * next boot.  So the driver runs in WIFI_STORAGE_RAM and this file is the only
 * thing that survives a reset.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define CFG_SSID_MAX 33
#define CFG_PASS_MAX 65

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;

    /* host interface */
    uint32_t baud;
    uint8_t  data_bits;
    uint8_t  parity;       /* 0 none, 1 odd, 2 even */
    uint8_t  stop_bits;
    uint8_t  echo;

    /* radio */
    uint8_t  cwmode;       /* 1 STA, 2 AP, 3 STA+AP */
    uint8_t  autoconn;
    uint8_t  mux;          /* AT+CIPMUX default */
    uint8_t  ap_ch;
    uint8_t  ap_ecn;
    uint8_t  ap_hidden;

    char ssid[CFG_SSID_MAX];
    char pass[CFG_PASS_MAX];
    char ap_ssid[CFG_SSID_MAX];
    char ap_pass[CFG_PASS_MAX];
} cfg_t;

/* Loads the blob, or writes defaults when it is missing/foreign. */
esp_err_t cfg_init(void);

/* Always valid after cfg_init(); mutate then call cfg_save(). */
cfg_t *cfg_get(void);

esp_err_t cfg_save(void);

/* Erases the whole NVS partition and restores defaults.  Does not restart --
 * the caller decides when to reboot. */
esp_err_t cfg_factory_reset(void);

void cfg_set_defaults(cfg_t *c);
