/* Host byte pump -- the module side of the AT link.
 *
 * On this board the AT channel is UART0 on GPIO43/44, brought out through the
 * CH343P bridge to the "USB1" Type-C connector.  The native USB port carries
 * the console instead (see sdkconfig.defaults), so nothing else touches UART0.
 *
 * Hardware flow control is deliberately absent: the CH343P's CTS/RTS pins are
 * not wired to the ESP32 on this coreboard (only DTR/RTS are, and they drive
 * the auto-reset transistors).  Claiming RTS/CTS support would be a lie the
 * first time a full UART buffer needs back-pressure, so AT+UART refuses it.
 *
 * The same interface is what an SPI slave port would implement later: feed
 * bytes to at_core_feed(), take bytes from the TX callback.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define HOST_UART_NUM     0
#define HOST_UART_TX_GPIO 43   /* U0TXD -> CH343P RXD */
#define HOST_UART_RX_GPIO 44   /* U0RXD <- CH343P TXD */

typedef struct {
    uint32_t baud;
    uint8_t data_bits;   /* 5..8  */
    uint8_t parity;      /* 0 none, 1 odd, 2 even */
    uint8_t stop_bits;   /* 1..2  */
} host_uart_cfg_t;

/* Installs the driver, flushes whatever the ROM bootloader printed, and starts
 * the RX task that feeds the AT engine. */
esp_err_t host_uart_init(const host_uart_cfg_t *cfg);

/* Changes the line settings on a live port.  Order matters: the TX queue is
 * drained first, otherwise the tail of a reply goes out at the old baud rate
 * and the host sees one line of garbage right where it expects OK. */
esp_err_t host_uart_apply(const host_uart_cfg_t *cfg);

void host_uart_get_cfg(host_uart_cfg_t *out);

/* AT output sink (bound to at_core).  Blocks only when the driver's ring is
 * full, which is the intended back-pressure. */
void host_uart_write(const void *data, size_t len);

/* Blocks until the TX ring is empty (or 1 s).  Used before a reset or a baud
 * change so the last reply is actually on the wire. */
void host_uart_flush(void);
