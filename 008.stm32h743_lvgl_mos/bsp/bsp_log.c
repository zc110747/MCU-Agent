/**
  ******************************************************************************
  * @file    bsp_log.c
  * @brief   Crash-safe formatted logging for the bare-metal STM32H743 build.
  *
  *   printf_log() is a drop-in replacement for printf() that formats into a
  *   stack-local buffer, then pushes the bytes into a TX ring buffer. A
  *   transmit (TXE) interrupt drains the ring buffer byte-by-byte, so the
  *   caller never blocks on the UART.
  *
  *   Design notes:
  *   - The formatting buffer (LOG_BUF_SIZE) from the previous version is kept.
  *   - uart_write() updates the shared ring-buffer indices inside a critical
  *     section where the UART TX interrupt is DISABLED, so the ISR cannot
  *     race on those indices. This is the "close the serial interrupt during
  *     the write" requirement.
  *   - Only UART_IT_TXE is ever enabled; RX and error interrupts stay off.
  ******************************************************************************
  */
#include "bsp_log.h"
#include "main.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

/* Per-call format buffer. 1024 bytes covers all current log lines; longer
 * lines are truncated by vsnprintf (it returns the would-be length). */
#define LOG_BUF_SIZE 1024

/* ---------------------------------------------------------------------------
 * TX ring buffer (interrupt-driven, non-blocking)
 * ------------------------------------------------------------------------- */
#define UART_TX_BUF_SIZE 2048U

static uint8_t  uart_tx_buf[UART_TX_BUF_SIZE];
static volatile uint16_t uart_tx_w = 0U;   /* next write slot (uart_write) */
static volatile uint16_t uart_tx_r = 0U;   /* next read  slot (ISR)        */
static volatile uint16_t uart_tx_n = 0U;   /* bytes pending in the ring    */
static volatile uint8_t  uart_tx_active = 0U; /* 1 = a transmission is running */
static uint8_t  uart_tx_nvic_on = 0U;      /* USART1 NVIC enabled?         */

/* Enable the USART1 global interrupt once (idempotent). */
static void uart_tx_enable_irq(void)
{
    if (!uart_tx_nvic_on)
    {
        HAL_NVIC_SetPriority(USART1_IRQn, 5, 0);
        HAL_NVIC_EnableIRQ(USART1_IRQn);
        uart_tx_nvic_on = 1U;
    }
}

/* Push bytes into the ring buffer. Called from thread mode only.
 * The UART TX interrupt is disabled while we touch the shared indices. */
static int uart_write(const uint8_t *data, int len)
{
    if ((data == NULL) || (len <= 0))
    {
        return 0;
    }

    uart_tx_enable_irq();

    /* CRITICAL SECTION: close the serial TX interrupt so the ISR cannot
     * modify uart_tx_r / uart_tx_n while we are appending. */
    __HAL_UART_DISABLE_IT(&huart1, UART_IT_TXE);

    int written = 0;
    while ((written < len) && (uart_tx_n < UART_TX_BUF_SIZE))
    {
        uart_tx_buf[uart_tx_w] = data[written++];
        uart_tx_w = (uart_tx_w + 1U) % UART_TX_BUF_SIZE;
        uart_tx_n++;
    }

    /* If the transmitter is idle, prime the first byte. uart_tx_active == 0
     * guarantees TDR is empty, so writing it is safe. The ISR then drains
     * the rest. */
    if (!uart_tx_active && (uart_tx_n > 0U))
    {
        uart_tx_active = 1U;
        huart1.Instance->TDR = uart_tx_buf[uart_tx_r];
        uart_tx_r = (uart_tx_r + 1U) % UART_TX_BUF_SIZE;
        uart_tx_n--;
    }

    /* Re-open the serial TX interrupt; it fires once TDR is empty. */
    __HAL_UART_ENABLE_IT(&huart1, UART_IT_TXE);

    return written;
}

/* Drain one byte per TXE event. Called from USART1_IRQHandler(). */
void log_uart_tx_irq(void)
{
    if (__HAL_UART_GET_FLAG(&huart1, UART_FLAG_TXE) &&
        __HAL_UART_GET_IT_SOURCE(&huart1, UART_IT_TXE))
    {
        if (uart_tx_n > 0U)
        {
            huart1.Instance->TDR = uart_tx_buf[uart_tx_r];
            uart_tx_r = (uart_tx_r + 1U) % UART_TX_BUF_SIZE;
            uart_tx_n--;
        }
        else
        {
            /* Nothing left to send: stop the TX interrupt. */
            __HAL_UART_DISABLE_IT(&huart1, UART_IT_TXE);
            uart_tx_active = 0U;
        }
    }
}

/* Enable the USART1 interrupt. Call once after MX_USART1_UART_Init(). */
void log_uart_init(void)
{
    uart_tx_enable_irq();
}

/* 等级过滤：系统等级默认 LOG_INFO，低于它的调用直接丢弃 */
static volatile LOG_LEVEL g_log_level = LOG_INFO;

void log_set_level(LOG_LEVEL level)
{
    /* LOG_TRACE == 0 是下界；枚举是无符号的，只需检查上界 */
    if (level < LOG_LEVEL_MAX) {
        g_log_level = level;
    }
}

LOG_LEVEL log_get_level(void)
{
    return g_log_level;
}

/* 格式化并推入环形缓冲（不做等级过滤）
 * buf 保持 static：本工程的 1 KB 格式化缓冲不占调用者栈。 */
static void log_vpush(const char *fmt, va_list ap)
{
    static char buf[LOG_BUF_SIZE];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < 0) return;
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    uart_write((const uint8_t *)buf, n);
}

void vprintf_log(const char *fmt, va_list ap)
{
#if PRINT_LOG_ENABLE == 0
    (void)fmt; (void)ap;
    return;
#else
    log_vpush(fmt, ap);
#endif
}

void printf_log(const char *fmt, ...)
{
#if PRINT_LOG_ENABLE == 0
    (void)fmt;
    return;
#else
    va_list ap;
    va_start(ap, fmt);
    log_vpush(fmt, ap);
    va_end(ap);
#endif
}

void vprint_log(LOG_LEVEL level, const char *fmt, va_list ap)
{
#if PRINT_LOG_ENABLE == 0
    (void)level; (void)fmt; (void)ap;
    return;
#else
    if ((int)level < (int)g_log_level) {
        return;
    }
    log_vpush(fmt, ap);
#endif
}

void print_log(LOG_LEVEL level, const char *fmt, ...)
{
#if PRINT_LOG_ENABLE == 0
    (void)level; (void)fmt;
    return;
#else
    va_list ap;
    va_start(ap, fmt);
    vprint_log(level, fmt, ap);
    va_end(ap);
#endif
}

void bsp_uart_write(const uint8_t *data, int len)
{
    uart_write(data, len);
}