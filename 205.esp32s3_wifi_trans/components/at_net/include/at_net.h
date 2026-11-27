/* TCP/UDP side of the AT module: link table, CIP* commands, transparent bridge.
 *
 * Link model
 * ----------
 * Two kinds of socket share one table:
 *   - client links, addressable by AT link id 0..4 (AT+CIPMUX=1)
 *   - sockets accepted by AT+CIPSERVER, all reported to the host as id 0
 *
 * The server case is why a link carries its own `id` instead of being indexed
 * by it: four accepted clients are four sockets but one AT link id, which is
 * exactly what ESP AT does (and what a host parsing +IPD expects).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define AT_CIP_MAX_LINK    5   /* ids 0..4 */
#define AT_CIP_MAX_CLIENT  4   /* CIPSERVER accepted sockets */
#define AT_CIP_SEND_MAX    8192

esp_err_t at_net_init(void);
void at_net_register(void);

/* Number of live sockets (client links + accepted server clients). */
int at_net_active_links(void);

/* Connected-peer description for a link id; false when the id is not in use. */
bool at_net_link_peer(uint8_t id, char *ip, size_t ip_len, uint16_t *port, bool *udp);
