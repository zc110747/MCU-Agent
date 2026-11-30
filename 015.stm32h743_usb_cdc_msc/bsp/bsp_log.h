/**
 ******************************************************************************
 * @file    bsp_log.h
 * @brief   Non-blocking console: PRINT_LOG() formats into a TX ring buffer
 *          that the USART1 TXE interrupt drains in the background.
 *
 * At 115200 a 60-byte line costs 5 ms of blocking HAL_UART_Transmit(); the
 * boot sequence prints dozens of lines, so every message would add up to a
 * visible delay. Here the caller only pays the vsnprintf() cost.
 *
 * Log levels: print_log() drops anything below the system level, which
 * defaults to LOG_INFO and can be changed at run time with log_set_level().
 * printf_log() ignores the filter and always emits.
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

/* ===========================================================================
 *  Log levels, ascending severity.
 *  A message is printed only when its level is >= the system level.
 * ========================================================================= */
typedef enum
{
    LOG_TRACE = 0,
    LOG_DEBUG,
    LOG_INFO,
    LOG_WARN,
    LOG_ERROR,
    LOG_FATAL,
    LOG_LEVEL_MAX,
} LOG_LEVEL;

/** Set the system log level (default LOG_INFO); lower levels are dropped. */
void log_set_level(LOG_LEVEL level);

/** Get the current system log level. */
LOG_LEVEL log_get_level(void);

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
 * @brief  Level-filtered formatted log (non-blocking, main context only)
 * @param  level  message severity; dropped when < log_get_level()
 */
void print_log(LOG_LEVEL level, const char *fmt, ...);

/** Same, with an explicit va_list (for wrappers). */
void vprint_log(LOG_LEVEL level, const char *fmt, va_list ap);

/**
 * @brief  Unconditional formatted log (NO level filtering)
 */
void printf_log(const char *fmt, ...);

/**
 * @brief  TXE drain hook - must be called from the console UART IRQ handler
 */
void log_uart_tx_irq(void);

/**
 * @note  Use PRINT_LOG as a statement (it already ends with ';'), never in an
 *        unbraced if/else body.
 */
#if PRINT_LOG_ENABLE
#define PRINT_LOG(level, fmt, ...) print_log((LOG_LEVEL)level, fmt, ##__VA_ARGS__);
#else
#define PRINT_LOG(level, fmt, ...) ((void)0);
#endif

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LOG_H__ */
