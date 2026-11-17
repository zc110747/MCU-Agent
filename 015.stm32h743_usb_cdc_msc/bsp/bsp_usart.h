/**
 ******************************************************************************
 * @file    bsp_usart.h
 * @brief   Debug console on USART1 (PA9 = TX, PA10 = RX, 115200 8N1).
 *
 * The core board exposes exactly one UART on its SWD/UART header, so it is
 * both the log channel and the "IPC" channel - there is no second port to
 * keep the logs off (the NAND variant had UART4 for logs and USART1 for IPC;
 * this board only has USART1). Transmission goes through the non-blocking
 * ring buffer in bsp_log.c, reception is polled.
 ******************************************************************************
 */

#ifndef __BSP_USART_H__
#define __BSP_USART_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"

/**
 * @brief  Bring up USART1 at 115200 8N1 and bind it to the log ring buffer.
 * @note   Called by bsp_init(); re-calling it re-initialises the peripheral.
 */
void bsp_usart_init(void);

/**
 * @brief  UART handle used by the console (for fault dumps and diagnostics)
 */
UART_HandleTypeDef *bsp_usart_handle(void);

/**
 * @brief  Non-blocking read of one byte
 * @retval >= 0 received byte, -1 when nothing is pending
 */
int bsp_usart_read_byte(void);

/**
 * @brief  Raw blocking write, reserved for the fault reporter
 * @note   Bypasses the ring buffer on purpose: after a HardFault the ISR that
 *         drains the ring may never run again.
 */
void bsp_usart_write_polled(const char *s);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_USART_H__ */
