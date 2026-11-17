/**
 ******************************************************************************
 * @file    bsp_log.h
 * @brief   Non-blocking console: PRINT_LOG() formats into a TX ring buffer
 *          that the USART1 TXE interrupt drains in the background.
 *
 * At 115200 a 60-byte line costs 5 ms of blocking HAL_UART_Transmit(); the
 * boot sequence prints dozens of lines, so every message would add up to a
 * visible delay. Here the caller only pays the vsnprintf() cost.
 ******************************************************************************
 */

#ifndef __BSP_LOG_H__
#define __BSP_LOG_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdarg.h>

#include "stm32h7xx_hal.h"

/* Compile the whole logging path out when set to 0 (no UART traffic, no cost) */
#ifndef PRINT_LOG_ENABLE
#define PRINT_LOG_ENABLE 1
#endif

/**
 * @brief  Bind the UART that carries the console and enable its TXE interrupt
 * @param  huart  initialised UART instance (USART1 here)
 */
void bsp_log_init(UART_HandleTypeDef *huart);

/**
 * @brief  Queue raw bytes (non-blocking)
 */
void bsp_log_write(const char *data, int len);

/**
 * @brief  Format and queue a log line (non-blocking, main context only)
 */
void printf_log(const char *fmt, ...);

/**
 * @brief  TXE drain hook - must be called from the console UART IRQ handler
 */
void log_uart_tx_irq(void);

#if PRINT_LOG_ENABLE
#define PRINT_LOG(...) printf_log(__VA_ARGS__)
#else
#define PRINT_LOG(...) ((void)0)
#endif

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LOG_H__ */
