/**
 ******************************************************************************
 * @file    app_main.h
 * @brief   Application entry points called from main().
 ******************************************************************************
 */

#ifndef __APP_MAIN_H__
#define __APP_MAIN_H__

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Storage -> filesystem -> self test -> USB, in that order.
 * @retval 0 when the USB device was started, negative on the failing stage
 * @note   Returned to main() only so a debugger can see where boot stopped;
 *         the device deliberately keeps running the main loop either way.
 */
int app_init(void);

/**
 * @brief  Main loop body: storage upkeep, VCOM echo, LED heartbeat.
 */
void app_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* __APP_MAIN_H__ */
