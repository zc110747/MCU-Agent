/* System commands: reset, version, factory restore, host line settings.
 *
 * These are the commands whose only job is to talk to the board itself, so they
 * live apart from the radio (at_wifi) and the sockets (at_net).
 */
#pragma once

void at_sys_register(void);
