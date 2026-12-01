/**
 ******************************************************************************
 * @file    bsp_log.c
 * @brief   Non-blocking, level-filtered console for 011.stm32h743_freertos_emwin.
 *
 *   printf_log() / PRINT_LOG() format into a stack-local buffer and push the
 *   bytes into a TX ring buffer; the USART1 TXE interrupt drains it one byte
 *   at a time, so no caller ever blocks on the UART.  The project name says
 *   "freertos" for historical reasons - this image is a bare-metal 1 Hz
 *   refresh loop - but the non-blocking path still matters: a blocking
 *   HAL_UART_Transmit() would stall the panel refresh for the whole line time
 *   at 115200 baud (~87 us per byte).
 *
 *   Design notes:
 *   - USART1 itself is configured by MX_USART1_UART_Init() (PA9/PA10,
 *     115200-8-N-1) in Core/Src/main.c; this file only touches the TX path and
 *     never re-initialises the peripheral.
 *   - Only UART_IT_TXE is ever enabled; RX and error interrupts stay off.
 *   - The ring-buffer indices are updated inside a PRIMASK critical section.
 *     Clearing UART_IT_TXE alone is not enough: an interrupt that is already
 *     pending still enters the ISR and would race the read-modify-write on r/n.
 *   - A line is appended all-or-nothing.  Writing a prefix and dropping the
 *     rest glues the tail of one line onto the head of the next, which reads
 *     as data corruption instead of a missing log line.
 *   - print_log() applies the level filter (TRACE < DEBUG < INFO < WARN <
 *     ERROR < FATAL); the system level lives in g_log_level and defaults to
 *     LOG_INFO.  printf_log() bypasses the filter entirely.
 ******************************************************************************
 */
#include "bsp_log.h"
#include "main.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

/* Per-call format buffer. 256 bytes covers the longest line this project
 * emits; longer lines are truncated by vsnprintf (it returns the would-be
 * length). */
#define LOG_BUF_SIZE 256

/* ---------------------------------------------------------------------------
 * TX ring buffer (interrupt-driven, non-blocking)
 * ------------------------------------------------------------------------- */
#define UART_TX_BUF_SIZE 4096U

typedef struct
{
    uint8_t           buf[UART_TX_BUF_SIZE];
    volatile uint16_t w;       /* next write slot (uart_write) */
    volatile uint16_t r;       /* next read  slot (ISR)        */
    volatile uint16_t n;       /* bytes pending in the ring    */
    volatile uint8_t  active;  /* 1 = a transmission is running */
    uint8_t           nvic_on; /* USART1 NVIC enabled?          */
} log_tx_ring_t;

static log_tx_ring_t g_log_tx = {0};

/* Enable the USART1 global interrupt once (idempotent). */
static void uart_tx_enable_irq(void)
{
    if (!g_log_tx.nvic_on)
    {
        HAL_NVIC_SetPriority(USART1_IRQn, 6, 0);
        HAL_NVIC_EnableIRQ(USART1_IRQn);
        g_log_tx.nvic_on = 1U;
    }
}

/* Push bytes into the ring buffer. Called from task context only. */
static int uart_write(const uint8_t *data, int len)
{
    if ((data == NULL) || (len <= 0))
    {
        return 0;
    }

    uart_tx_enable_irq();

    /* CRITICAL SECTION: mask interrupts (not just the TXE enable bit) so a
     * TXE interrupt that is already pending cannot preempt us halfway through
     * the index update. */
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    __HAL_UART_DISABLE_IT(&huart1, UART_IT_TXE);

    int written = 0;

    /* All-or-nothing append: a line that does not fit entirely is dropped
     * whole, so a partially written line can never be glued to the next one. */
    if ((uint32_t)len <= (UART_TX_BUF_SIZE - (uint32_t)g_log_tx.n))
    {
        while (written < len)
        {
            g_log_tx.buf[g_log_tx.w] = data[written++];
            g_log_tx.w              = (g_log_tx.w + 1U) % UART_TX_BUF_SIZE;
            g_log_tx.n++;
        }

        /* If the transmitter is idle, prime the first byte. g_log_tx.active == 0
         * guarantees TDR is empty, so writing it is safe. The ISR then drains
         * the rest. */
        if (!g_log_tx.active && (g_log_tx.n > 0U))
        {
            g_log_tx.active       = 1U;
            huart1.Instance->TDR = g_log_tx.buf[g_log_tx.r];
            g_log_tx.r            = (g_log_tx.r + 1U) % UART_TX_BUF_SIZE;
            g_log_tx.n--;
        }
    }

    /* Re-open the serial TX interrupt; it fires once TDR is empty. */
    __HAL_UART_ENABLE_IT(&huart1, UART_IT_TXE);

    if (primask == 0U)
    {
        __enable_irq();
    }

    return written;
}

/* Drain one byte per TXE event. Called from USART1_IRQHandler(). */
void log_uart_tx_irq(void)
{
    if (__HAL_UART_GET_FLAG(&huart1, UART_FLAG_TXE) &&
        __HAL_UART_GET_IT_SOURCE(&huart1, UART_IT_TXE))
    {
        if (g_log_tx.n > 0U)
        {
            huart1.Instance->TDR = g_log_tx.buf[g_log_tx.r];
            g_log_tx.r            = (g_log_tx.r + 1U) % UART_TX_BUF_SIZE;
            g_log_tx.n--;
        }
        else
        {
            /* Nothing left to send: stop the TX interrupt. */
            __HAL_UART_DISABLE_IT(&huart1, UART_IT_TXE);
            g_log_tx.active = 0U;
        }
    }
}

/* Enable the USART1 interrupt. Call once after MX_USART1_UART_Init(). */
void log_uart_init(void)
{
    uart_tx_enable_irq();
}

/* ---------------------------------------------------------------------------
 * 等级过滤
 *  系统等级默认 LOG_INFO：DEBUG/TRACE 默认不输出，log_set_level() 可下探。
 *  printf_log() 不过滤，用于必须输出的场合。
 * ------------------------------------------------------------------------- */
static volatile LOG_LEVEL g_log_level = LOG_INFO;

void log_set_level(LOG_LEVEL level)
{
    /* LOG_TRACE == 0 是下界；枚举是无符号的，只需检查上界 */
    if (level < LOG_LEVEL_MAX)
    {
        g_log_level = level;
    }
}

LOG_LEVEL log_get_level(void)
{
    return g_log_level;
}

/* 格式化并推入环形缓冲（不做等级过滤） */
static void log_vpush(const char *fmt, va_list ap)
{
    char buf[LOG_BUF_SIZE];
    int  n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < 0)
        return;
    if (n > (int)sizeof(buf) - 1)
        n = (int)sizeof(buf) - 1;
    uart_write((const uint8_t *)buf, n);
}

void vprintf_log(const char *fmt, va_list ap)
{
#if PRINT_LOG_ENABLE == 0
    (void)fmt;
    (void)ap;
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
    (void)level;
    (void)fmt;
    (void)ap;
    return;
#else
    if ((int)level < (int)g_log_level)
    {
        return;
    }
    log_vpush(fmt, ap);
#endif
}

void print_log(LOG_LEVEL level, const char *fmt, ...)
{
#if PRINT_LOG_ENABLE == 0
    (void)level;
    (void)fmt;
    return;
#else
    va_list ap;
    va_start(ap, fmt);
    vprint_log(level, fmt, ap);
    va_end(ap);
#endif
}
