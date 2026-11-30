#ifndef __APP_LOG_H
#define __APP_LOG_H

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
 */
#if PRINT_LOG_ENABLE
#define PRINT_LOG(level, fmt, ...) print_log((LOG_LEVEL)level, fmt, ##__VA_ARGS__);
#else
#define PRINT_LOG(level, fmt, ...) ((void)0);
#endif

#ifdef __cplusplus
}
#endif

#endif /* __APP_LOG_H */
