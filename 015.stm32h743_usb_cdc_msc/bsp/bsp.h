/**
 ******************************************************************************
 * @file    bsp.h
 * @brief   Board support - STM32H743ZIT6 (鹿小班 LXB743ZI-P1 core board).
 *
 * Provides the cache setup, the system clock tree, the pin muxing and the
 * debug console that the rest of the firmware assumes:
 *   - USART1 (PA9/PA10) : debug log, 115200 8N1
 *   - SDMMC1            : TF card slot, 4-bit
 *   - PG7               : run LED (low level = lit)
 * The USB pins (PA11/PA12) are muxed by the PCD MSP init in bsp/usbd_conf.c,
 * which is where ST's device library expects to find it.
 ******************************************************************************
 */

#ifndef __BSP_H__
#define __BSP_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/**
 * @brief  Cache, HAL, clock tree, console UART and run LED - in that order.
 * @note   Call once from main() before any application code.
 */
void bsp_init(void);

/**
 * @brief  Fatal initialisation error trap (defined in app/main.c)
 * @note   Declared here because the BSP modules call it from their init paths.
 */
void Error_Handler(void);

/** @brief System clock (CPU) frequency in Hz after bsp_init(). */
uint32_t bsp_sysclk_hz(void);

/** @brief AXI / HCLK frequency in Hz after bsp_init(). */
uint32_t bsp_hclk_hz(void);

/**
 * @brief  Non-blocking read of one byte from the debug UART.
 * @retval >= 0 received byte, -1 when nothing is pending
 */
int bsp_uart_getc(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_H__ */
