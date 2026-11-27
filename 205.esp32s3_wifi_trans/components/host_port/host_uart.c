#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"

#include "at_core.h"
#include "host_port.h"

static const char *TAG = "host_port";

#define RX_TASK_STACK 4096
#define RX_TASK_PRIO  12      /* above the AT/URC tasks: never let the FIFO overrun */
#define RX_CHUNK      1024
#define RX_POLL_MS    20      /* also the granularity of the "+++" trailing guard */
#define TX_RING       8192
#define RX_RING       4096

static host_uart_cfg_t s_cfg = {
    .baud = 115200,
    .data_bits = 8,
    .parity = 0,
    .stop_bits = 1,
};

static uart_word_length_t map_databits(uint8_t bits)
{
    switch (bits) {
    case 5: return UART_DATA_5_BITS;
    case 6: return UART_DATA_6_BITS;
    case 7: return UART_DATA_7_BITS;
    default: return UART_DATA_8_BITS;
    }
}

static uart_parity_t map_parity(uint8_t p)
{
    switch (p) {
    case 1: return UART_PARITY_ODD;
    case 2: return UART_PARITY_EVEN;
    default: return UART_PARITY_DISABLE;
    }
}

static uart_stop_bits_t map_stopbits(uint8_t s)
{
    return (s == 2) ? UART_STOP_BITS_2 : UART_STOP_BITS_1;
}

static void apply_line_config(const host_uart_cfg_t *cfg)
{
    uart_config_t c = {
        .baud_rate = (int)cfg->baud,
        .data_bits = map_databits(cfg->data_bits),
        .parity = map_parity(cfg->parity),
        .stop_bits = map_stopbits(cfg->stop_bits),
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(HOST_UART_NUM, &c));
}

static void rx_task(void *arg)
{
    (void)arg;
    static uint8_t buf[RX_CHUNK];

    for (;;) {
        int n = uart_read_bytes(HOST_UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(RX_POLL_MS));
        /* A zero-length read is not a no-op: it is the idle tick that lets the
         * engine expire the "+++" guard and an abandoned CIPSEND. */
        at_core_feed(buf, (n > 0) ? (size_t)n : 0);
    }
}

esp_err_t host_uart_init(const host_uart_cfg_t *cfg)
{
    s_cfg = *cfg;

    apply_line_config(&s_cfg);
    ESP_RETURN_ON_ERROR(uart_set_pin(HOST_UART_NUM, HOST_UART_TX_GPIO, HOST_UART_RX_GPIO,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE),
                        TAG, "set_pin failed");
    ESP_RETURN_ON_ERROR(uart_driver_install(HOST_UART_NUM, RX_RING, TX_RING, 0, NULL, 0),
                        TAG, "driver_install failed");

    /* The ROM bootloader already printed its banner on UART0 before this ran;
     * those bytes are not AT traffic and would otherwise appear as a bogus
     * command the moment the parser starts. */
    uart_flush_input(HOST_UART_NUM);

    BaseType_t ok = xTaskCreate(rx_task, "host_rx", RX_TASK_STACK, NULL, RX_TASK_PRIO, NULL);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "rx task");

    ESP_LOGI(TAG, "UART%d up: TX=%d RX=%d %u%u%u%u (no hw flow control on this board)",
             HOST_UART_NUM, HOST_UART_TX_GPIO, HOST_UART_RX_GPIO,
             (unsigned)s_cfg.baud, (unsigned)s_cfg.data_bits,
             (unsigned)s_cfg.parity, (unsigned)s_cfg.stop_bits);
    return ESP_OK;
}

esp_err_t host_uart_apply(const host_uart_cfg_t *cfg)
{
    if (!cfg->baud || cfg->data_bits < 5 || cfg->data_bits > 8 ||
        cfg->parity > 2 || (cfg->stop_bits != 1 && cfg->stop_bits != 2)) {
        return ESP_ERR_INVALID_ARG;
    }
    uart_wait_tx_done(HOST_UART_NUM, pdMS_TO_TICKS(1000));
    s_cfg = *cfg;
    apply_line_config(&s_cfg);
    ESP_LOGI(TAG, "line changed: %u %u%c%u", (unsigned)s_cfg.baud, (unsigned)s_cfg.data_bits,
             s_cfg.parity == 1 ? 'O' : (s_cfg.parity == 2 ? 'E' : 'N'),
             (unsigned)s_cfg.stop_bits);
    return ESP_OK;
}

void host_uart_get_cfg(host_uart_cfg_t *out)
{
    if (out) {
        *out = s_cfg;
    }
}

void host_uart_write(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len) {
        int n = uart_write_bytes(HOST_UART_NUM, p, len);
        if (n <= 0) {
            return;
        }
        p += n;
        len -= (size_t)n;
    }
}

void host_uart_flush(void)
{
    uart_wait_tx_done(HOST_UART_NUM, pdMS_TO_TICKS(1000));
}
