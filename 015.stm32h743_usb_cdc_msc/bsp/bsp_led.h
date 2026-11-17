/**
 ******************************************************************************
 * @file    bsp_led.h
 * @brief   Run LED (PG7, low level = lit) - main-loop heartbeat.
 *
 * The LED is toggled from the main loop and never from an interrupt: if the
 * loop ever wedges (SD busy wait, deadlock, endless retry) the LED freezes in
 * its current state, which is exactly the diagnostic signal we want. Driving
 * it from a timer would keep blinking through a hung system and hide the fault.
 ******************************************************************************
 */

#ifndef __BSP_LED_H__
#define __BSP_LED_H__

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Configure PG7 as a push-pull output, LED off.
 * @note   Idempotent; safe after the pin has already been set up.
 */
void bsp_led_init(void);

/**
 * @brief  Heartbeat tick - call from the main loop, never blocks.
 * @note   Toggles every 500 ms (500 ms on, 500 ms off).
 */
void bsp_led_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LED_H__ */
