/**
  ******************************************************************************
  * @file    bsp_log.h
  * @brief   Crash-safe USART1 console: non-blocking PRINT_LOG (TX ring buffer
  *         + TXE interrupt drain), with a runtime log-level filter.
  *
  *   Ported from 004.stm32h743_sd_oled_img and adapted to this project:
  *   - huart1 is defined in Core/Src/main.c together with the other handles.
  *   - printf()'s _write() retarget lives here as well (the ITM/SWO stub that
  *     used to sit in Core/Src/syscalls.c was removed).
  ******************************************************************************
  */

#ifndef __BSP_LOG_H
#define __BSP_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdarg.h>
#include <stdint.h>
#include "main.h"

/* USART1 console handle (PA9 TX / PA10 RX), owned by Core/Src/main.c. */
extern UART_HandleTypeDef huart1;

/* ===========================================================================
 *  Global logging switch.
 *  - Set PRINT_LOG_ENABLE to 0 to compile out ALL application logging.
 *    Every PRINT_LOG(...) call becomes a no-op, so there is zero runtime cost
 *    and no UART traffic.
 *  - Set to 1 (default) to enable logging.
 *  - CMake: -DPRINT_LOG_ENABLE=OFF / -DPRINT_LOG_ENABLE=ON (option in
 *    CMakeLists.txt) flips this globally.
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

/** Set the system log level (default LOG_INFO); lower levels are dropped. */
void log_set_level(LOG_LEVEL level);

/** Get the current system log level. */
LOG_LEVEL log_get_level(void);

/** Level-filtered formatted log (main context only, never blocks). */
void print_log(LOG_LEVEL level, const char *fmt, ...);

/* Same, with an explicit va_list (for wrappers). */
void vprint_log(LOG_LEVEL level, const char *fmt, va_list ap);

/** Initialise USART1 (115200-8-N-1) and arm the TX interrupt. */
GlobalType_t bsp_log_init(void);

/** Raw write into the TX ring buffer (non-blocking). */
void bsp_log_write(const char *data, int len);

/**
 * @brief  Unconditional formatted log (NO level filtering).
 *         Formats into a stack buffer and pushes the result into a TX ring
 *         buffer; a USART1 transmit (TXE) interrupt drains the ring in the
 *         background, so the call never blocks on the UART.
 *
 * @note   Do NOT call from an ISR. Use log_uart_tx_irq() (ISR side) instead.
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
 * @brief  Enable the USART1 global interrupt (NVIC).  Called once by
 *         bsp_log_init(); idempotent, and lazily re-armed by uart_write().
 */
void log_uart_init(void);

/* ---------------------------------------------------------------------------
 *  Recommended logging macro for application code.
 *  - When PRINT_LOG_ENABLE == 1 it expands to print_log(level, ...).
 *  - When PRINT_LOG_ENABLE == 0 it expands to nothing (compiled out):
 *    no UART traffic and zero runtime cost.
 *
 *  Use it as a statement (it already ends with ';'), never in an unbraced
 *  if/else body.
 * ------------------------------------------------------------------------- */
#if PRINT_LOG_ENABLE
  #define PRINT_LOG(level, fmt, ...)  print_log((LOG_LEVEL)level, fmt, ##__VA_ARGS__);
#else
  #define PRINT_LOG(level, fmt, ...)  ((void)0);
#endif

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LOG_H */
