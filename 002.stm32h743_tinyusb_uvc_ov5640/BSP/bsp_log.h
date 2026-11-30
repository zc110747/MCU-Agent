/* ---------------------------------------------------------------------------
 * Debug logging over USART1 (PA9/PA10, 115200 8N1).
 *
 * Ported from project 001.stm32h743_tinyusb_cdc_msc, where USART1 is fully
 * initialised by bsp_log_init() (no CubeMX huart1 / HAL_UART_MspInit exists in
 * this project either, so the GPIO + UART bring-up lives here).
 *
 *   - A single global switch PRINT_LOG_ENABLE compiles out ALL logging when 0
 *     (every PRINT_LOG(...) becomes ((void)0), zero runtime cost, no UART).
 *   - print_log() filters on a log level: only messages whose level is >= the
 *     current system level are emitted.  The system level defaults to
 *     LOG_INFO and can be changed at run time with log_set_level().
 *   - printf_log() ignores the level filter (unconditional output) and is kept
 *     for callers that must always emit.
 *   - Formatting happens in a stack buffer; the bytes are pushed into a TX
 *     ring buffer that a USART1 TXE interrupt drains in the background, so the
 *     call never blocks on the UART.  No RTOS primitives are used.
 *
 * Pin budget note: the DVP bus uses PA4/PA6 (HSYNC/PIXCLK) and PG9/PG10/PG11
 * (VSYNC/D2/D3), so PA9/PA10 are free for the console.
 * -------------------------------------------------------------------------*/
#pragma once

#include <stdint.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ===========================================================================
 *  Global logging switch.
 *  - Set PRINT_LOG_ENABLE to 0 to compile out ALL application logging.
 *  - Set to 1 (default) to enable logging.
 * ========================================================================= */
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

/**
 * @brief  Set the system log level (default LOG_INFO).
 *         Messages below this level are dropped.  Values outside
 *         [LOG_TRACE, LOG_FATAL] are ignored.
 */
void log_set_level(LOG_LEVEL level);

/** @brief  Get the current system log level. */
LOG_LEVEL log_get_level(void);

/**
 * @brief  Level-filtered formatted log.  Main context only, never blocks.
 * @param  level  message severity; dropped when < log_get_level()
 */
void print_log(LOG_LEVEL level, const char *fmt, ...);

/* Same, with an explicit va_list (for wrappers). */
void vprint_log(LOG_LEVEL level, const char *fmt, va_list ap);

/**
 * @brief  Unconditional formatted log (NO level filtering).
 *         Formats into a stack buffer and pushes the result into a TX ring
 *         buffer; a USART1 transmit (TXE) interrupt drains the ring in the
 *         background, so the call never blocks on the UART.  No RTOS
 *         primitives are used.
 *
 * @note   Do NOT call from an ISR.  Use log_uart_tx_irq() (ISR side) instead.
 */
void printf_log(const char *fmt, ...);

/* Same, with an explicit va_list (for wrappers). */
void vprintf_log(const char *fmt, va_list ap);

/**
 * @brief  IRQ-side drain hook.  Call this from USART1_IRQHandler() so the
 *         pending bytes in the TX ring buffer are shifted out one by one.
 */
void log_uart_tx_irq(void);

/**
 * @brief  Enable the USART1 global interrupt (NVIC).  Must be called once
 *         after USART1 has been initialized by bsp_log_init().
 */
void log_uart_init(void);

/**
 * @brief  Initialize USART1 (PA9/PA10, 115200 8N1) for logging.
 *         Performs the GPIO + UART configuration and enables the NVIC.
 */
void bsp_log_init(void);

/**
 * @brief  The recommended logging macro for application code.
 *         - When PRINT_LOG_ENABLE == 1 it expands to print_log(level, ...).
 *         - When PRINT_LOG_ENABLE == 0 it expands to nothing (compiled out).
 *
 * @note   Use it as a statement (PRINT_LOG(...) already ends with ';'), and do
 *         not put it in an unbraced if/else body.
 */
#if PRINT_LOG_ENABLE
  #define PRINT_LOG(level, fmt, ...)   print_log((LOG_LEVEL)level, fmt, ##__VA_ARGS__);
#else
  #define PRINT_LOG(level, fmt, ...)   ((void)0);
#endif

#ifdef __cplusplus
}
#endif
