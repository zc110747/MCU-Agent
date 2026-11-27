#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "cfg_store.h"

static const char *TAG = "cfg_store";

#define CFG_MAGIC   0x41544346u   /* "ATCF" */
#define CFG_VERSION 1
#define CFG_NVS_NS  "atcfg"
#define CFG_NVS_KEY "cfg"

static cfg_t s_cfg;

void cfg_set_defaults(cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic = CFG_MAGIC;
    c->version = CFG_VERSION;
    c->size = sizeof(cfg_t);

    c->baud = 115200;
    c->data_bits = 8;
    c->parity = 0;
    c->stop_bits = 1;
    c->echo = 1;

    c->cwmode = 1;       /* STA, same default as ESP-AT */
    c->autoconn = 1;
    c->mux = 0;
    c->ap_ch = 6;
    c->ap_ecn = 3;       /* WPA2_PSK */
    c->ap_hidden = 0;

    /* A fixed AP name would collide when two of these run on one bench, so the
     * last two MAC bytes make it unique without user input. */
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(c->ap_ssid, sizeof(c->ap_ssid), "ESP-AT-%02X%02X", mac[4], mac[5]);
    snprintf(c->ap_pass, sizeof(c->ap_pass), "12345678");
}

static bool cfg_valid(const cfg_t *c)
{
    return c->magic == CFG_MAGIC && c->version == CFG_VERSION &&
           c->size == sizeof(cfg_t) && c->baud >= 1200 && c->baud <= 10000000 &&
           c->data_bits >= 5 && c->data_bits <= 8 && c->parity <= 2 &&
           (c->stop_bits == 1 || c->stop_bits == 2) &&
           c->ssid[CFG_SSID_MAX - 1] == '\0' && c->pass[CFG_PASS_MAX - 1] == '\0' &&
           c->ap_ssid[CFG_SSID_MAX - 1] == '\0' && c->ap_pass[CFG_PASS_MAX - 1] == '\0';
}

static esp_err_t cfg_load(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CFG_NVS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err;
    }
    size_t len = sizeof(s_cfg);
    err = nvs_get_blob(h, CFG_NVS_KEY, &s_cfg, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        return err;
    }
    if (len != sizeof(cfg_t) || !cfg_valid(&s_cfg)) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t cfg_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CFG_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(err));
        return err;
    }
    s_cfg.size = sizeof(cfg_t);
    err = nvs_set_blob(h, CFG_NVS_KEY, &s_cfg, sizeof(s_cfg));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save: %s", esp_err_to_name(err));
    }
    return err;
}

cfg_t *cfg_get(void)
{
    return &s_cfg;
}

esp_err_t cfg_factory_reset(void)
{
    esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flash erase: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        return err;
    }
    cfg_set_defaults(&s_cfg);
    ESP_LOGW(TAG, "factory defaults restored");
    return cfg_save();
}

esp_err_t cfg_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs a rewrite: %s", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    if (cfg_load() == ESP_OK) {
        ESP_LOGI(TAG, "config loaded (mode=%u ssid='%s')", (unsigned)s_cfg.cwmode, s_cfg.ssid);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "no valid config, writing defaults");
    cfg_set_defaults(&s_cfg);
    return cfg_save();
}
