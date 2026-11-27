/* On-board indications: the WS2812 on GPIO48 and the BOOT key on GPIO0.
 *
 * The LED is not decoration: this module has no display and, in the common
 * case, no console attached either, so the colour is the only way to tell
 * "associated but no DHCP" from "link up and passing traffic" without plugging
 * a terminal into the AT port and asking.
 *
 * Colours (all dimmed; a 5050 LED at full white is unpleasant at desk range):
 *   red slow blink     no WiFi
 *   blue fast blink    station associating
 *   green solid        station has an IP
 *   magenta slow blink soft-AP only
 *   cyan solid         at least one socket open
 *   white solid        transparent transmission
 */
#pragma once

#include "esp_err.h"

esp_err_t board_init(void);
