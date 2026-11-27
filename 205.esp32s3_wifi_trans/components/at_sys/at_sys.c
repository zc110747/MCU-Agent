#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"

#include "at_core.h"
#include "at_sys.h"
#include "cfg_store.h"
#include "host_port.h"

static const char *TAG = "at_sys";

#define REBOOT_DELAY_MS 80

/* The OK must be on the wire before the chip goes down, otherwise the host
 * retries a command that actually succeeded. */
static void reboot_after_reply(void)
{
    host_uart_flush();
    vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
    esp_restart();
}

static at_rc_t cmd_rst(const at_args_t *a)
{
    (void)a;
    at_resp_ok();
    ESP_LOGW(TAG, "AT+RST");
    reboot_after_reply();
    return AT_RC_SILENT;
}

static at_rc_t cmd_restore(const at_args_t *a)
{
    (void)a;
    at_resp_ok();
    ESP_LOGW(TAG, "AT+RESTORE: erasing NVS");
    cfg_factory_reset();
    reboot_after_reply();
    return AT_RC_SILENT;
}

static at_rc_t cmd_gmr(const at_args_t *a)
{
    (void)a;
    at_resp_line("AT version:%s", "0.1.0");
    at_resp_line("SDK version:%s", esp_get_idf_version());
    at_resp_line("compile time:%s %s", __DATE__, __TIME__);
    at_resp_line("board:ESP32-S3 dual-usb serial-to-wifi module");
    return AT_RC_OK;
}

static at_rc_t cmd_sysram(const at_args_t *a)
{
    /* Accept both AT+SYSRAM and AT+SYSRAM? -- ESP-AT uses the query form, and a
     * host that copies a script from an ESP-AT tutorial should not get ERROR. */
    if (a->fmt != AT_FMT_EXEC && a->fmt != AT_FMT_QUERY) {
        return AT_RC_ERROR;
    }
    /* Internal SRAM only: esp_get_free_heap_size() adds the 8 MB PSRAM, which
     * turns a meaningful number into an impressive one.  What matters to the
     * host is how much of the pool the UART/WiFi rings come from is left. */
    at_resp_line("+SYSRAM: internal=%u, internal_min=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return AT_RC_OK;
}

/* AT+UART_CUR applies immediately, AT+UART_DEF also persists it. */
static at_rc_t uart_common(const at_args_t *a, const char *name, bool persist)
{
    host_uart_cfg_t cur;
    host_uart_get_cfg(&cur);

    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("%s:%u,%u,%u,%u,0", name, (unsigned)cur.baud,
                     (unsigned)cur.data_bits, (unsigned)cur.stop_bits, (unsigned)cur.parity);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("%s=<baud>,<databits>,<stopbits>,<parity>[,<flow control>]", name);
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET || a->argc < 1 || a->argc > 5) {
        return AT_RC_ERROR;
    }

    uint32_t baud, bits = 8, stop = 1, parity = 0, flow = 0;
    if (!at_arg_u32(a, 0, &baud)) {
        return AT_RC_ERROR;
    }
    if (a->argc >= 2 && !at_arg_u32(a, 1, &bits)) {
        return AT_RC_ERROR;
    }
    if (a->argc >= 3 && !at_arg_u32(a, 2, &stop)) {
        return AT_RC_ERROR;
    }
    if (a->argc >= 4 && !at_arg_u32(a, 3, &parity)) {
        return AT_RC_ERROR;
    }
    if (a->argc >= 5 && !at_arg_u32(a, 4, &flow)) {
        return AT_RC_ERROR;
    }

    if (baud < 1200 || baud > 5000000 || bits < 5 || bits > 8 || stop < 1 || stop > 2 ||
        parity > 2) {
        return AT_RC_ERROR;
    }
    if (flow != 0) {
        /* This coreboard only routes DTR/RTS from the CH343P (they drive the
         * auto-reset transistors); CTS/RTS are not connected to the ESP32, so a
         * non-zero flow-control request could never be honoured. */
        ESP_LOGW(TAG, "hardware flow control is not wired on this board");
        return AT_RC_ERROR;
    }

    host_uart_cfg_t next = {
        .baud = baud,
        .data_bits = (uint8_t)bits,
        .parity = (uint8_t)parity,
        .stop_bits = (uint8_t)stop,
    };
    if (host_uart_apply(&next) != ESP_OK) {
        return AT_RC_ERROR;
    }

    cfg_t *c = cfg_get();
    c->baud = next.baud;
    c->data_bits = next.data_bits;
    c->parity = next.parity;
    c->stop_bits = next.stop_bits;
    if (persist) {
        cfg_save();
    }
    /* The reply below is transmitted at the NEW line rate: the host is expected
     * to switch its terminal as soon as it sends this command. */
    return AT_RC_OK;
}

static at_rc_t cmd_uart_cur(const at_args_t *a)
{
    return uart_common(a, "+UART_CUR", false);
}

static at_rc_t cmd_uart_def(const at_args_t *a)
{
    return uart_common(a, "+UART_DEF", true);
}

static const at_cmd_t s_cmds[] = {
    { "+RST",     cmd_rst,      "reboot" },
    { "+RESTORE", cmd_restore,  "erase config and reboot" },
    { "+GMR",     cmd_gmr,      "version information" },
    { "+SYSRAM",  cmd_sysram,   "free heap" },
    { "+UART_CUR", cmd_uart_cur, "host line settings (runtime)" },
    { "+UART_DEF", cmd_uart_def, "host line settings (persistent)" },
};

void at_sys_register(void)
{
    at_core_register(s_cmds, sizeof(s_cmds) / sizeof(s_cmds[0]));
}
