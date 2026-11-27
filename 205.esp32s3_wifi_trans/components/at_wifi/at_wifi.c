/* WiFi AT commands.
 *
 * Two rules shape this file
 * -------------------------
 * 1. The command task is the *only* caller of esp_wifi_connect() during
 *    AT+CWJAP, and during that window the event handler stays silent and does
 *    not schedule a retry.  Without s_connecting, the autoconnect retry timer
 *    fires two seconds into a 15-second CWJAP and issues a second connect, and
 *    the host sees "FAIL" for an attempt that was still running.
 *
 * 2. Events are turned into URCs, except while a command is executing: there
 *    the command prints the same lines itself, in the right order, before OK.
 *    That is what makes AT+CWJAP answer exactly like an ESP AT module
 *    ("WIFI CONNECTED / WIFI GOT IP / OK") instead of emitting the URCs after
 *    the terminator.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include "lwip/inet.h"
#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "ping/ping_sock.h"

#include "at_core.h"
#include "at_wifi.h"
#include "cfg_store.h"

static const char *TAG = "at_wifi";

#define BIT_GOT_IP   (1u << 0)
#define BIT_FAIL     (1u << 1)

#define CWJAP_TIMEOUT_MS 15000
#define SCAN_MAX_AP      20
#define RETRY_DELAY_US   (2000 * 1000)
#define RETRY_DELAY_MAX_US (60000 * 1000)
#define STA_LIST_MAX     8

static EventGroupHandle_t s_eg;
static esp_netif_t *s_netif_sta;
static esp_netif_t *s_netif_ap;
static esp_timer_handle_t s_retry_timer;
/* Grows on every failed attempt and resets on GOT_IP.  A flat 2 s retry against
 * an AP that is simply gone turns into a 30-packets-a-minute beacon hunt that
 * never stops; measured on hardware, a self-connect attempt (reason 201,
 * AP not found) retried forever at that rate. */
static uint32_t s_retry_us = RETRY_DELAY_US;

static volatile wifi_at_state_t s_state = WIFI_AT_OFF;
static volatile bool s_event_quiet;     /* a command is printing the same lines */
static volatile bool s_connecting;      /* a connect attempt is owned by CWJAP */
static volatile bool s_user_disconnect; /* CWQAP: stop reconnecting */
static bool s_boot = true;              /* suppress autoconnect until "ready" */

static wifi_ap_record_t s_scan[SCAN_MAX_AP];

/* --------------------------------------------------------------- helpers */

static uint8_t ecn_from_auth(wifi_auth_mode_t a)
{
    switch (a) {
    case WIFI_AUTH_OPEN:            return 0;
    case WIFI_AUTH_WEP:             return 1;
    case WIFI_AUTH_WPA_PSK:         return 2;
    case WIFI_AUTH_WPA2_PSK:        return 3;
    case WIFI_AUTH_WPA_WPA2_PSK:    return 4;
    case WIFI_AUTH_WPA2_ENTERPRISE: return 5;
    case WIFI_AUTH_WPA3_PSK:        return 6;
    case WIFI_AUTH_WPA2_WPA3_PSK:   return 7;
    default:                        return 9;
    }
}

static wifi_auth_mode_t auth_from_ecn(uint8_t ecn)
{
    switch (ecn) {
    case 1: return WIFI_AUTH_WEP;
    case 2: return WIFI_AUTH_WPA_PSK;
    case 3: return WIFI_AUTH_WPA2_PSK;
    case 4: return WIFI_AUTH_WPA_WPA2_PSK;
    case 5: return WIFI_AUTH_WPA2_ENTERPRISE;
    case 6: return WIFI_AUTH_WPA3_PSK;
    case 7: return WIFI_AUTH_WPA2_WPA3_PSK;
    default: return WIFI_AUTH_OPEN;
    }
}

static esp_err_t netif_ip_string(esp_netif_t *netif, char *out, size_t len)
{
    if (!netif || !out || !len) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(netif, &ip) != ESP_OK || ip.ip.addr == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    snprintf(out, len, IPSTR, IP2STR(&ip.ip));
    return ESP_OK;
}

static void mac_string(const uint8_t *mac, char *out, size_t len)
{
    snprintf(out, len, MACSTR, MAC2STR(mac));
}

/* ---------------------------------------------------------- configuration */

static void copy_bounded(uint8_t *dst, size_t dst_len, const char *src)
{
    size_t n = strlen(src);
    if (n > dst_len) {
        n = dst_len;
    }
    memcpy(dst, src, n);
    /* The SSID field is a fixed 32 bytes with the length carried separately, so
     * a 32-character SSID legitimately has no terminator; the password field is
     * likewise a fixed-size key that may fill all 64 bytes. */
    if (n < dst_len) {
        dst[n] = '\0';
    }
}

static void apply_ap_config(void)
{
    cfg_t *c = cfg_get();
    wifi_config_t wc = { 0 };

    copy_bounded(wc.ap.ssid, sizeof(wc.ap.ssid), c->ap_ssid);
    wc.ap.ssid_len = (uint8_t)strlen(c->ap_ssid);
    copy_bounded(wc.ap.password, sizeof(wc.ap.password), c->ap_pass);
    wc.ap.channel = c->ap_ch ? c->ap_ch : 6;
    wc.ap.max_connection = 4;
    wc.ap.ssid_hidden = c->ap_hidden;
    wc.ap.authmode = auth_from_ecn(c->ap_ecn);
    if (wc.ap.authmode == WIFI_AUTH_OPEN) {
        wc.ap.password[0] = '\0';
    }
    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set AP config: %s", esp_err_to_name(err));
    }
}

static esp_err_t apply_sta_config(void)
{
    cfg_t *c = cfg_get();
    if (c->ssid[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    wifi_config_t wc = { 0 };
    copy_bounded(wc.sta.ssid, sizeof(wc.sta.ssid), c->ssid);
    copy_bounded(wc.sta.password, sizeof(wc.sta.password), c->pass);
    /* No authmode floor: the module must be able to join an open AP, and the
     * driver already refuses a mismatched password with a disconnect reason. */
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    return esp_wifi_set_config(WIFI_IF_STA, &wc);
}

static void retry_cb(void *arg)
{
    (void)arg;
    cfg_t *c = cfg_get();

    if (!c->autoconn || s_user_disconnect || s_connecting || c->ssid[0] == '\0') {
        return;
    }
    if (c->cwmode == 2) {
        return;   /* AP only: nothing to reconnect */
    }
    ESP_LOGI(TAG, "autoconn: retrying '%s'", c->ssid);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(err));
    }
}

static void schedule_retry(void)
{
    cfg_t *c = cfg_get();

    if (!c->autoconn || s_user_disconnect || s_connecting || c->ssid[0] == '\0' ||
        c->cwmode == 2) {
        return;
    }
    /* esp_timer_start_once() on an already-armed timer returns INVALID_STATE
     * and leaves the old deadline in place, so a second failure inside one
     * window would spend a retry slot without buying an attempt. */
    esp_timer_stop(s_retry_timer);
    esp_timer_start_once(s_retry_timer, s_retry_us);
    ESP_LOGI(TAG, "retry in %u ms", (unsigned)(s_retry_us / 1000));
    s_retry_us = (s_retry_us >= RETRY_DELAY_MAX_US / 2) ? RETRY_DELAY_MAX_US
                                                        : s_retry_us * 2;
}

/* ---------------------------------------------------------------- events */

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            if (cfg_get()->autoconn && cfg_get()->ssid[0] && !s_user_disconnect) {
                apply_sta_config();
                esp_wifi_connect();
            }
            break;

        case WIFI_EVENT_STA_CONNECTED:
            s_state = WIFI_AT_STA_CONNECTING;
            if (!s_event_quiet) {
                at_urc("WIFI CONNECTED");
            }
            ESP_LOGI(TAG, "associated, waiting for DHCP");
            break;

        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
            s_state = WIFI_AT_OFF;
            if (!s_event_quiet) {
                at_urc("WIFI DISCONNECT");
            }
            ESP_LOGW(TAG, "disconnected, reason %d", d ? (int)d->reason : -1);
            if (s_connecting) {
                xEventGroupSetBits(s_eg, BIT_FAIL);
            } else {
                schedule_retry();
            }
            break;
        }

        case WIFI_EVENT_AP_STACONNECTED: {
            wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)data;
            char mac[20];
            mac_string(e->mac, mac, sizeof(mac));
            at_urc("+STA_CONNECTED:\"%s\"", mac);
            ESP_LOGI(TAG, "station %s joined the soft-AP", mac);
            break;
        }

        case WIFI_EVENT_AP_STADISCONNECTED: {
            wifi_event_ap_stadisconnected_t *e = (wifi_event_ap_stadisconnected_t *)data;
            char mac[20];
            mac_string(e->mac, mac, sizeof(mac));
            at_urc("+STA_DISCONNECTED:\"%s\",\"%d\"", mac, (int)e->reason);
            ESP_LOGI(TAG, "station %s left the soft-AP", mac);
            break;
        }

        default:
            break;
        }
        return;
    }

    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        s_state = WIFI_AT_STA_CONNECTED;
        s_retry_us = RETRY_DELAY_US;      /* link is healthy: back off from scratch */
        xEventGroupSetBits(s_eg, BIT_GOT_IP);
        xEventGroupClearBits(s_eg, BIT_FAIL);
        if (!s_event_quiet) {
            at_urc("WIFI GOT IP");
        }
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

/* ------------------------------------------------------------------- init */

static esp_err_t apply_mode(uint8_t mode)
{
    wifi_mode_t m = WIFI_MODE_STA;
    if (mode == 2) {
        m = WIFI_MODE_AP;
    } else if (mode == 3) {
        m = WIFI_MODE_APSTA;
    }

    esp_err_t err = esp_wifi_set_mode(m);
    if (err != ESP_OK) {
        return err;
    }
    if (mode != 1) {
        apply_ap_config();
        s_state = WIFI_AT_AP_ONLY;
    }
    if (mode != 2) {
        cfg_t *c = cfg_get();
        if (c->ssid[0] && c->autoconn && !s_user_disconnect) {
            apply_sta_config();
            if (!s_boot) {
                esp_wifi_connect();
            }
        } else {
            s_state = WIFI_AT_OFF;
        }
    }
    return ESP_OK;
}

void at_wifi_boot_done(void)
{
    s_boot = false;

    cfg_t *c = cfg_get();
    if (!c->autoconn || s_user_disconnect || c->ssid[0] == '\0' || c->cwmode == 2) {
        return;
    }
    apply_sta_config();
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "boot connect: %s", esp_err_to_name(err));
    }
}

esp_err_t at_wifi_init(void)
{
    cfg_t *c = cfg_get();

    s_eg = xEventGroupCreate();
    if (!s_eg) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif_sta = esp_netif_create_default_wifi_sta();
    s_netif_ap = esp_netif_create_default_wifi_ap();
    if (!s_netif_sta || !s_netif_ap) {
        return ESP_FAIL;
    }

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));

    /* Credentials live in cfg_store, never in the driver's own NVS. */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                       wifi_event, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                                       wifi_event, NULL, NULL));

    const esp_timer_create_args_t targs = {
        .callback = retry_cb,
        .name = "wifi_retry",
    };
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    /* Modem sleep adds 100 ms+ of latency to every burst, which is exactly the
     * wrong trade for a module whose job is bridging a serial link: the host
     * sees it as a slow network, not as a power saving. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    esp_err_t err = apply_mode(c->cwmode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "apply mode %u: %s", (unsigned)c->cwmode, esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "wifi up: mode=%u ps=none", (unsigned)c->cwmode);
    return ESP_OK;
}

/* --------------------------------------------------------------- queries */

wifi_at_state_t at_wifi_state(void)
{
    return s_state;
}

bool at_wifi_sta_has_ip(void)
{
    char ip[16];
    return netif_ip_string(s_netif_sta, ip, sizeof(ip)) == ESP_OK;
}

esp_err_t at_wifi_sta_ip(char *out, size_t len)
{
    return netif_ip_string(s_netif_sta, out, len);
}

esp_err_t at_wifi_ap_ip(char *out, size_t len)
{
    return netif_ip_string(s_netif_ap, out, len);
}

static esp_err_t netif_mac(esp_netif_t *netif, char *out, size_t len)
{
    if (!netif || !out || !len) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t mac[6];
    esp_err_t err = esp_netif_get_mac(netif, mac);
    if (err != ESP_OK) {
        return err;
    }
    mac_string(mac, out, len);
    return ESP_OK;
}

esp_err_t at_wifi_sta_mac(char *out, size_t len)
{
    return netif_mac(s_netif_sta, out, len);
}

esp_err_t at_wifi_ap_mac(char *out, size_t len)
{
    return netif_mac(s_netif_ap, out, len);
}

esp_err_t at_wifi_ap_info(char *ssid, size_t ssid_len, char *bssid, size_t bssid_len,
                          int8_t *rssi, uint8_t *channel)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ssid && ssid_len) {
        snprintf(ssid, ssid_len, "%s", (const char *)ap.ssid);
    }
    if (bssid && bssid_len) {
        mac_string(ap.bssid, bssid, bssid_len);
    }
    if (rssi) {
        *rssi = ap.rssi;
    }
    if (channel) {
        *channel = ap.primary;
    }
    return ESP_OK;
}

/* -------------------------------------------------------------- commands */

static at_rc_t cmd_cwmode(const at_args_t *a)
{
    cfg_t *c = cfg_get();

    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CWMODE:%u", (unsigned)c->cwmode);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CWMODE=<1|2|3>");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET) {
        return AT_RC_ERROR;
    }
    uint32_t mode;
    if (!at_arg_u32(a, 0, &mode) || mode < 1 || mode > 3 || a->argc != 1) {
        return AT_RC_ERROR;
    }
    if (mode == c->cwmode) {
        return AT_RC_OK;
    }
    /* A mode switch tears down whichever link no longer exists; the host is
     * told the new mode only after the radio accepted it. */
    if (apply_mode((uint8_t)mode) != ESP_OK) {
        return AT_RC_ERROR;
    }
    c->cwmode = (uint8_t)mode;
    cfg_save();
    return AT_RC_OK;
}

static at_rc_t cmd_cwjap(const at_args_t *a)
{
    cfg_t *c = cfg_get();

    if (a->fmt == AT_FMT_QUERY) {
        char ssid[33] = { 0 }, bssid[20] = { 0 };
        int8_t rssi = 0;
        uint8_t ch = 0;
        if (at_wifi_ap_info(ssid, sizeof(ssid), bssid, sizeof(bssid), &rssi, &ch) != ESP_OK) {
            return AT_RC_ERROR;
        }
        at_resp_line("+CWJAP:\"%s\",\"%s\",%u,%d", ssid, bssid, (unsigned)ch, (int)rssi);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CWJAP=<ssid>,<pwd>");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET || a->argc < 1 || a->argc > 2) {
        return AT_RC_ERROR;
    }

    char ssid[CFG_SSID_MAX] = { 0 };
    char pass[CFG_PASS_MAX] = { 0 };
    if (!at_arg_str(a, 0, ssid, sizeof(ssid))) {
        return AT_RC_ERROR;
    }
    if (a->argc == 2 && !at_arg_str(a, 1, pass, sizeof(pass))) {
        return AT_RC_ERROR;
    }
    if (ssid[0] == '\0' || strlen(ssid) > 32 || strlen(pass) > 64) {
        return AT_RC_ERROR;
    }

    snprintf(c->ssid, sizeof(c->ssid), "%s", ssid);
    snprintf(c->pass, sizeof(c->pass), "%s", pass);
    cfg_save();

    s_user_disconnect = false;
    xEventGroupClearBits(s_eg, BIT_GOT_IP | BIT_FAIL);

    if (apply_sta_config() != ESP_OK) {
        return AT_RC_ERROR;
    }
    esp_wifi_disconnect();     /* drop a stale association before re-joining */
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "connect: %s", esp_err_to_name(err));
        at_resp_line("FAIL");
        return AT_RC_ERROR;
    }

    /* The command owns this attempt: no URCs, no retry timer. */
    s_event_quiet = true;
    s_connecting = true;
    EventBits_t bits = xEventGroupWaitBits(s_eg, BIT_GOT_IP | BIT_FAIL, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(CWJAP_TIMEOUT_MS));
    s_connecting = false;
    s_event_quiet = false;

    if (bits & BIT_GOT_IP) {
        at_resp_line("WIFI CONNECTED");
        at_resp_line("WIFI GOT IP");
        return AT_RC_OK;
    }
    s_state = WIFI_AT_OFF;
    at_resp_line("FAIL");
    return AT_RC_ERROR;
}

static at_rc_t cmd_cwqap(const at_args_t *a)
{
    if (a->fmt != AT_FMT_EXEC) {
        return AT_RC_ERROR;
    }
    s_user_disconnect = true;
    esp_timer_stop(s_retry_timer);
    esp_wifi_disconnect();
    s_state = WIFI_AT_OFF;
    return AT_RC_OK;
}

static at_rc_t cmd_cwlap(const at_args_t *a)
{
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CWLAP");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_EXEC) {
        return AT_RC_ERROR;
    }

    cfg_t *c = cfg_get();
    if (c->cwmode == 2) {
        /* Scanning is a station function; in AP-only mode there is no station
         * interface to scan with. */
        return AT_RC_ERROR;
    }

    /* A scan while associated makes the driver leave the AP.  That is allowed
     * (the host asked for it) but the host is told, and autoconn brings the
     * link back afterwards. */
    bool was_connected = at_wifi_sta_has_ip();
    if (was_connected) {
        ESP_LOGW(TAG, "scan while connected: the station will drop and rejoin");
    }

    uint16_t num = SCAN_MAX_AP;
    esp_err_t err = esp_wifi_scan_start(NULL, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scan_start: %s", esp_err_to_name(err));
        return AT_RC_ERROR;
    }
    err = esp_wifi_scan_get_ap_records(&num, s_scan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scan_get_ap_records: %s", esp_err_to_name(err));
        return AT_RC_ERROR;
    }

    for (uint16_t i = 0; i < num; i++) {
        char bssid[20];
        mac_string(s_scan[i].bssid, bssid, sizeof(bssid));
        at_resp_line("+CWLAP:(%u,\"%s\",%d,\"%s\",%u)",
                     (unsigned)ecn_from_auth(s_scan[i].authmode),
                     (const char *)s_scan[i].ssid, (int)s_scan[i].rssi,
                     bssid, (unsigned)s_scan[i].primary);
    }

    if (was_connected && c->autoconn && !s_user_disconnect) {
        schedule_retry();
    }
    return AT_RC_OK;
}

static at_rc_t cmd_cwsap(const at_args_t *a)
{
    cfg_t *c = cfg_get();

    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CWSAP:\"%s\",\"%s\",%u,%u,%u", c->ap_ssid,
                     c->ap_ecn == 0 ? "" : c->ap_pass, (unsigned)c->ap_ch,
                     (unsigned)c->ap_ecn, (unsigned)4);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CWSAP=<ssid>,<pwd>,<chl>,<ecn>[,<max conn>][,<ssid hidden>]");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET || a->argc < 4 || a->argc > 6) {
        return AT_RC_ERROR;
    }
    if (c->cwmode == 1) {
        /* ESP AT requires CWMODE=2/3 here; silently switching the mode would
         * drop the station the host may already be using. */
        return AT_RC_ERROR;
    }

    char ssid[CFG_SSID_MAX] = { 0 };
    char pass[CFG_PASS_MAX] = { 0 };
    uint32_t ch, ecn, hidden = 0;

    if (!at_arg_str(a, 0, ssid, sizeof(ssid)) || ssid[0] == '\0' || strlen(ssid) > 32) {
        return AT_RC_ERROR;
    }
    if (!at_arg_str(a, 1, pass, sizeof(pass)) || strlen(pass) > 64) {
        return AT_RC_ERROR;
    }
    if (!at_arg_u32(a, 2, &ch) || ch < 1 || ch > 13) {
        return AT_RC_ERROR;
    }
    if (!at_arg_u32(a, 3, &ecn) || ecn > 7) {
        return AT_RC_ERROR;
    }
    if (a->argc >= 6 && !at_arg_u32(a, 5, &hidden)) {
        return AT_RC_ERROR;
    }
    if (ecn != 0 && strlen(pass) < 8) {
        /* WPA2 rejects a short key at esp_wifi_set_config with a log line and
         * an error the host never sees; refuse it here instead. */
        return AT_RC_ERROR;
    }

    snprintf(c->ap_ssid, sizeof(c->ap_ssid), "%s", ssid);
    snprintf(c->ap_pass, sizeof(c->ap_pass), "%s", pass);
    c->ap_ch = (uint8_t)ch;
    c->ap_ecn = (uint8_t)ecn;
    c->ap_hidden = hidden ? 1 : 0;
    cfg_save();

    apply_ap_config();
    return AT_RC_OK;
}

static at_rc_t cmd_cwlif(const at_args_t *a)
{
    if (a->fmt != AT_FMT_EXEC) {
        return AT_RC_ERROR;
    }
    if (cfg_get()->cwmode == 1) {
        return AT_RC_ERROR;
    }

    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK) {
        return AT_RC_ERROR;
    }

    for (int i = 0; i < list.num; i++) {
        char mac[20];
        char ip[16] = "0.0.0.0";
        esp_netif_pair_mac_ip_t pair;

        memcpy(pair.mac, list.sta[i].mac, sizeof(pair.mac));
        /* The MAC -> IP mapping lives in the DHCP server, not in the station
         * list: asking the lease table is the only way to print the address the
         * host actually cares about. */
        if (esp_netif_dhcps_get_clients_by_mac(s_netif_ap, 1, &pair) == ESP_OK) {
            snprintf(ip, sizeof(ip), IPSTR, IP2STR(&pair.ip));
        }
        mac_string(list.sta[i].mac, mac, sizeof(mac));
        at_resp_line("+CWLIF:%s,%s", mac, ip);
    }
    return AT_RC_OK;
}

static at_rc_t cmd_cwautoconn(const at_args_t *a)
{
    cfg_t *c = cfg_get();

    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CWAUTOCONN:%u", (unsigned)c->autoconn);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CWAUTOCONN=<0|1>");
        return AT_RC_OK;
    }
    uint32_t v;
    if (a->fmt != AT_FMT_SET || !at_arg_u32(a, 0, &v) || v > 1 || a->argc != 1) {
        return AT_RC_ERROR;
    }
    c->autoconn = (uint8_t)v;
    cfg_save();
    if (!v) {
        esp_timer_stop(s_retry_timer);
    }
    return AT_RC_OK;
}

static at_rc_t cmd_stamac(const at_args_t *a)
{
    if (a->fmt != AT_FMT_QUERY) {
        return AT_RC_ERROR;
    }
    char mac[20];
    if (at_wifi_sta_mac(mac, sizeof(mac)) != ESP_OK) {
        return AT_RC_ERROR;
    }
    at_resp_line("+CIPSTAMAC:\"%s\"", mac);
    return AT_RC_OK;
}

static at_rc_t cmd_apmac(const at_args_t *a)
{
    if (a->fmt != AT_FMT_QUERY) {
        return AT_RC_ERROR;
    }
    char mac[20];
    if (at_wifi_ap_mac(mac, sizeof(mac)) != ESP_OK) {
        return AT_RC_ERROR;
    }
    at_resp_line("+CIPAPMAC:\"%s\"", mac);
    return AT_RC_OK;
}

static void print_ip_info(esp_netif_t *netif, const char *tag)
{
    esp_netif_ip_info_t ip;
    if (!netif || esp_netif_get_ip_info(netif, &ip) != ESP_OK) {
        at_resp_line("%s:ip:\"0.0.0.0\"", tag);
        return;
    }
    at_resp_line("%s:ip:\"" IPSTR "\",gateway:\"" IPSTR "\",netmask:\"" IPSTR "\"",
                 tag, IP2STR(&ip.ip), IP2STR(&ip.gw), IP2STR(&ip.netmask));
}

static at_rc_t cmd_cipsta(const at_args_t *a)
{
    if (a->fmt == AT_FMT_QUERY) {
        print_ip_info(s_netif_sta, "+CIPSTA");
        return AT_RC_OK;
    }
    /* Static IP is deliberately not implemented: it needs a dhcps/dhcpc
     * stop/start dance that can strand the interface mid-command.  Reported as
     * unsupported rather than half-working. */
    return AT_RC_ERROR;
}

static at_rc_t cmd_cipap(const at_args_t *a)
{
    if (a->fmt == AT_FMT_QUERY) {
        print_ip_info(s_netif_ap, "+CIPAP");
        return AT_RC_OK;
    }
    return AT_RC_ERROR;
}

/* ------------------------------------------------------------------ ping */

typedef struct {
    SemaphoreHandle_t done;
    uint32_t replies;
    uint32_t requests;
    uint32_t total_ms;
} ping_ctx_t;

static void ping_success(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t *ctx = (ping_ctx_t *)args;
    uint32_t t = 0;
    esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &t, sizeof(t));
    ctx->replies++;
    ctx->total_ms += t;
}

static void ping_end(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t *ctx = (ping_ctx_t *)args;
    esp_ping_get_profile(hdl, ESP_PING_PROF_REQUEST, &ctx->requests, sizeof(ctx->requests));
    xSemaphoreGive(ctx->done);
}

static at_rc_t cmd_ping(const at_args_t *a)
{
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+PING=<host>[,<count>]");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET || a->argc < 1 || a->argc > 2) {
        return AT_RC_ERROR;
    }

    char host[128];
    uint32_t count = 4;
    if (!at_arg_str(a, 0, host, sizeof(host)) || host[0] == '\0') {
        return AT_RC_ERROR;
    }
    if (a->argc == 2 && (!at_arg_u32(a, 1, &count) || count < 1 || count > 20)) {
        return AT_RC_ERROR;
    }

    ip_addr_t target;
    memset(&target, 0, sizeof(target));
    if (!ipaddr_aton(host, &target)) {
        struct addrinfo hints = {
            .ai_family = AF_INET,
            .ai_socktype = SOCK_STREAM,
        };
        struct addrinfo *res = NULL;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
            at_resp_line("+PING:DNS FAIL");
            return AT_RC_ERROR;
        }
        /* Round-trip through the numeric form: ip_addr_t's layout depends on
         * whether IPv6 is compiled in, so building it field by field would only
         * compile for one of the two configurations. */
        char num[INET_ADDRSTRLEN];
        inet_ntoa_r(((struct sockaddr_in *)res->ai_addr)->sin_addr, num, sizeof(num));
        freeaddrinfo(res);
        if (!ipaddr_aton(num, &target)) {
            at_resp_line("+PING:DNS FAIL");
            return AT_RC_ERROR;
        }
    }

    ping_ctx_t ctx = {
        .done = xSemaphoreCreateBinary(),
        .replies = 0,
        .requests = 0,
        .total_ms = 0,
    };
    if (!ctx.done) {
        return AT_RC_ERROR;
    }

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.count = count;
    cfg.timeout_ms = 2000;
    cfg.interval_ms = 500;
    cfg.target_addr = target;

    const esp_ping_callbacks_t cbs = {
        .cb_args = &ctx,
        .on_ping_success = ping_success,
        .on_ping_timeout = NULL,
        .on_ping_end = ping_end,
    };

    esp_ping_handle_t hdl = NULL;
    at_rc_t rc = AT_RC_ERROR;

    if (esp_ping_new_session(&cfg, &cbs, &hdl) == ESP_OK && esp_ping_start(hdl) == ESP_OK) {
        if (xSemaphoreTake(ctx.done, pdMS_TO_TICKS(count * (cfg.interval_ms + cfg.timeout_ms) + 2000)) == pdTRUE) {
            uint32_t avg = ctx.replies ? ctx.total_ms / ctx.replies : 0;
            at_resp_line("+PING:%u/%u,avg=%ums", (unsigned)ctx.replies,
                         (unsigned)ctx.requests, (unsigned)avg);
            rc = (ctx.replies > 0) ? AT_RC_OK : AT_RC_ERROR;
        }
    }
    if (hdl) {
        esp_ping_delete_session(hdl);
    }
    vSemaphoreDelete(ctx.done);
    return rc;
}

/* -------------------------------------------------------------- registry */

static const at_cmd_t s_cmds[] = {
    { "+CWMODE",      cmd_cwmode,      "WiFi mode 1=STA 2=AP 3=STA+AP" },
    { "+CWJAP",       cmd_cwjap,       "join an AP" },
    { "+CWQAP",       cmd_cwqap,       "leave the AP" },
    { "+CWLAP",       cmd_cwlap,       "scan for APs" },
    { "+CWSAP",       cmd_cwsap,       "soft-AP settings" },
    { "+CWLIF",       cmd_cwlif,       "soft-AP client list" },
    { "+CWAUTOCONN",  cmd_cwautoconn,  "reconnect on link loss" },
    { "+CIPSTAMAC",   cmd_stamac,      "station MAC" },
    { "+CIPAPMAC",    cmd_apmac,       "soft-AP MAC" },
    { "+CIPSTA",      cmd_cipsta,      "station IP (query only)" },
    { "+CIPAP",       cmd_cipap,       "soft-AP IP (query only)" },
    { "+PING",        cmd_ping,        "ICMP echo to a host" },
};

void at_wifi_register(void)
{
    at_core_register(s_cmds, sizeof(s_cmds) / sizeof(s_cmds[0]));
}
