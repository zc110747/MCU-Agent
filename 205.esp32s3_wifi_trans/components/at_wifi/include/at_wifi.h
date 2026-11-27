/* WiFi side of the AT module: CWMODE / CWJAP / CWLAP / CWSAP / CWLIF / PING.
 *
 * at_net asks this module for the radio state (it implements AT+CIPSTATUS, and
 * that reply mixes "is the radio up" with "which links exist").  The dependency
 * therefore runs at_net -> at_wifi, never the other way round.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    WIFI_AT_OFF = 0,        /* radio up, station not connected */
    WIFI_AT_STA_CONNECTING, /* associated, waiting for DHCP */
    WIFI_AT_STA_CONNECTED,  /* has an IP */
    WIFI_AT_AP_ONLY,
} wifi_at_state_t;

/* netif + driver + event handlers + the configured CWMODE.
 * Autoconnect is NOT started here: call at_wifi_boot_done() once the "ready"
 * banner is on the wire. */
esp_err_t at_wifi_init(void);

/* Starts the stored association (if any).  Separate from init so the first
 * "WIFI CONNECTED" URC can never precede the boot banner. */
void at_wifi_boot_done(void);

void at_wifi_register(void);

wifi_at_state_t at_wifi_state(void);
bool at_wifi_sta_has_ip(void);

/* Dotted-quad strings; return ESP_ERR_INVALID_STATE when there is no address. */
esp_err_t at_wifi_sta_ip(char *out, size_t len);
esp_err_t at_wifi_ap_ip(char *out, size_t len);
esp_err_t at_wifi_sta_mac(char *out, size_t len);
esp_err_t at_wifi_ap_mac(char *out, size_t len);

/* RSSI/channel of the current association, for AT+CWJAP? */
esp_err_t at_wifi_ap_info(char *ssid, size_t ssid_len, char *bssid, size_t bssid_len,
                          int8_t *rssi, uint8_t *channel);
