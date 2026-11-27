/* ESP32-S3 serial-to-WiFi module -- bring-up order matters and is spelled out
 * here rather than hidden inside the modules.
 *
 *  1. config        : NVS must be up before anything reads the line settings
 *  2. AT engine     : binds the UART sink and starts the command/URC tasks
 *  3. UART0         : the channel actually has to exist before a reply is due
 *  4. command sets  : registered before the radio can emit a URC
 *  5. radio + net   : events from here on are reported to the host
 *  6. board         : LED and BOOT key
 *  7. "ready"       : the only line a host may wait for on boot
 *
 * Autoconnect is deliberately started AFTER "ready" (at_wifi_boot_done), so a
 * host reading the boot banner never sees "WIFI CONNECTED" first and concludes
 * the module was already configured when it was not.
 */
#include "esp_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "at_core.h"
#include "at_net.h"
#include "at_sys.h"
#include "at_wifi.h"
#include "board.h"
#include "cfg_store.h"
#include "host_port.h"

static const char *TAG = "app";

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-S3 serial/spi-to-WiFi module, booting");

    ESP_ERROR_CHECK(cfg_init());
    cfg_t *c = cfg_get();

    at_core_bind_tx(host_uart_write);
    at_core_start();
    at_core_set_echo(c->echo != 0);

    host_uart_cfg_t line = {
        .baud = c->baud,
        .data_bits = c->data_bits,
        .parity = c->parity,
        .stop_bits = c->stop_bits,
    };
    ESP_ERROR_CHECK(host_uart_init(&line));

    at_wifi_register();
    at_net_register();
    at_sys_register();

    ESP_ERROR_CHECK(at_wifi_init());
    ESP_ERROR_CHECK(at_net_init());
    ESP_ERROR_CHECK(board_init());

    at_out_write("\r\nready\r\n", sizeof("\r\nready\r\n") - 1);
    ESP_LOGI(TAG, "ready: AT on UART0 GPIO%d/%d @%u, console on USB-Serial-JTAG",
             HOST_UART_TX_GPIO, HOST_UART_RX_GPIO, (unsigned)line.baud);

    at_wifi_boot_done();
}
