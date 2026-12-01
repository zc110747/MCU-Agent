#ifndef __BSP_LOG_H
#define __BSP_LOG_H

/**
 * @file    bsp_log.h
 * @brief   Non-blocking, level-filtered console on the debug UART (USART1).
 *
 *   011.stm32h743_freertos_emwin: USART1 (PA9/PA10, 115200-8-N-1) is brought up
 *   by MX_USART1_UART_Init() in Core/Src/main.c, so this module only owns the
 *   TX path: it formats into a stack buffer, pushes the bytes into a ring
 *   buffer and lets the USART1 TXE interrupt drain it.  A logging call never
 *   blocks, which matters here because the callers run inside FreeRTOS tasks
 *   and a blocking HAL_UART_Transmit() would stall the scheduler for the whole
 *   line time.
 *
 *   printf()/printf_log() stay available for output that must not be filtered
 *   (boot banners, fault reports).  PRINT_LOG(level, ...) is the normal entry
 *   point.
 */

#include <stdarg.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ===========================================================================
 *  Global logging switch.
 *  - Set PRINT_LOG_ENABLE to 0 to compile out ALL application logging.
 *    Every PRINT_LOG(...) call becomes a no-op, and printf_log() returns
 *    immediately, so there is zero runtime cost and no UART traffic.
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
 * @brief  Level-filtered formatted log.  Task context only, never blocks.
 * @param  level  message severity; dropped when < log_get_level()
 */
void print_log(LOG_LEVEL level, const char *fmt, ...);

/* Same, with an explicit va_list (for wrappers). */
void vprint_log(LOG_LEVEL level, const char *fmt, va_list ap);

/**
 * @brief  Unconditional formatted log (NO level filtering).
 *
 * @note   Do NOT call from an ISR.  The ring buffer is drained by
 *         log_uart_tx_irq() on the USART1 interrupt.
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
 *         after MX_USART1_UART_Init(); uart_write() also enables it lazily as
 *         a safety net.
 */
void log_uart_init(void);

/**
 * @brief  The recommended logging macro for application code.
 *         - When PRINT_LOG_ENABLE == 1 it expands to print_log(level, ...).
 *         - When PRINT_LOG_ENABLE == 0 it expands to nothing (compiled out).
 *
 * @note   Use it as a statement (PRINT_LOG(...) already ends with ';'), and do
 *         not put it in an unbraced if/else body.
 * @note   The format string must carry its own "\r\n"; the macro appends
 *         nothing.
 */
#if PRINT_LOG_ENABLE
#define PRINT_LOG(level, fmt, ...) print_log((LOG_LEVEL)level, fmt, ##__VA_ARGS__);
#else
#define PRINT_LOG(level, fmt, ...) ((void)0);
#endif

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LOG_H */
