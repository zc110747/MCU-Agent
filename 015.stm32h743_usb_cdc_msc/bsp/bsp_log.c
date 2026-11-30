/**
 ******************************************************************************
 * @file    bsp_log.c
 * @brief   Non-blocking console implementation: TX ring buffer + TXE ISR.
 *
 * Rules that keep this safe:
 *   - only the TXE interrupt is enabled; RX stays polled
 *   - the ring indices are touched with TXE disabled, so the ISR can never
 *     observe a half-updated producer index
 *   - a full ring drops the tail of the message instead of blocking
 ******************************************************************************
 */

#include "bsp_log.h"

#include <stdio.h>
#include <string.h>

#define LOG_BUF_SIZE      256U     /* one formatted line */
#define UART_TX_BUF_SIZE  1024U    /* ring length */

typedef struct
{
    uint8_t           buf[UART_TX_BUF_SIZE];
    volatile uint16_t w;        /* producer (thread)   */
    volatile uint16_t r;        /* consumer (ISR)      */
    volatile uint16_t n;        /* bytes pending       */
    volatile uint8_t  active;   /* transmitter busy    */
    uint8_t           nvic_on;  /* NVIC already enabled */
} log_ring_t;

static log_ring_t        g_ring;
static UART_HandleTypeDef *g_uart;

static void log_irq_enable_once(void)
{
    if ((g_uart == NULL) || (g_ring.nvic_on != 0U))
    {
        return;
    }
    HAL_NVIC_SetPriority(USART1_IRQn, 5U, 0U);
    HAL_NVIC_EnableIRQ(USART1_IRQn);
    g_ring.nvic_on = 1U;
}

static int ring_push(const uint8_t *data, int len)
{
    int written = 0;

    if ((g_uart == NULL) || (data == NULL) || (len <= 0))
    {
        return 0;
    }

    log_irq_enable_once();

    __HAL_UART_DISABLE_IT(g_uart, UART_IT_TXE);

    while ((written < len) && (g_ring.n < UART_TX_BUF_SIZE))
    {
        g_ring.buf[g_ring.w] = data[written];
        written++;
        g_ring.w = (uint16_t)((g_ring.w + 1U) % UART_TX_BUF_SIZE);
        g_ring.n++;
    }

    /* Kick the transmitter if it is idle, the ISR takes over from here */
    if ((g_ring.active == 0U) && (g_ring.n > 0U))
    {
        g_ring.active         = 1U;
        g_uart->Instance->TDR = g_ring.buf[g_ring.r];
        g_ring.r              = (uint16_t)((g_ring.r + 1U) % UART_TX_BUF_SIZE);
        g_ring.n--;
    }

    __HAL_UART_ENABLE_IT(g_uart, UART_IT_TXE);

    return written;
}

void bsp_log_init(UART_HandleTypeDef *huart)
{
    g_uart = huart;

    g_ring.w       = 0U;
    g_ring.r       = 0U;
    g_ring.n       = 0U;
    g_ring.active  = 0U;
    g_ring.nvic_on = 0U;

    /* Interrupt only does the draining; the peripheral was configured by
     * bsp_usart_init() (115200 8N1, FIFO left at its reset state). */
    log_irq_enable_once();
}

void log_uart_tx_irq(void)
{
    if (g_uart == NULL)
    {
        return;
    }

    if ((__HAL_UART_GET_FLAG(g_uart, UART_FLAG_TXE) == 0U) ||
        (__HAL_UART_GET_IT_SOURCE(g_uart, UART_IT_TXE) == 0U))
    {
        return;
    }

    if (g_ring.n > 0U)
    {
        g_uart->Instance->TDR = g_ring.buf[g_ring.r];
        g_ring.r              = (uint16_t)((g_ring.r + 1U) % UART_TX_BUF_SIZE);
        g_ring.n--;
    }
    else
    {
        /* Nothing left: turn the interrupt off so it cannot fire forever */
        __HAL_UART_DISABLE_IT(g_uart, UART_IT_TXE);
        g_ring.active = 0U;
    }
}

void bsp_log_write(const char *data, int len)
{
    (void)ring_push((const uint8_t *)data, len);
}

/* ---------------------------------------------------------------------------
 * Level filter.  g_log_level is the minimum severity that reaches the ring;
 * everything below it is dropped before formatting.
 * ------------------------------------------------------------------------- */
static volatile LOG_LEVEL g_log_level = LOG_INFO;

void log_set_level(LOG_LEVEL level)
{
    /* LOG_TRACE == 0 is the floor; the enum is unsigned, so only the ceiling
     * needs checking (a negative cast lands above LOG_LEVEL_MAX). */
    if (level < LOG_LEVEL_MAX)
    {
        g_log_level = level;
    }
}

LOG_LEVEL log_get_level(void)
{
    return g_log_level;
}

void printf_log(const char *fmt, ...)
{
#if (PRINT_LOG_ENABLE == 0)
    (void)fmt;
#else
    char    buf[LOG_BUF_SIZE];
    va_list ap;
    int     n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n <= 0)
    {
        return;
    }
    if (n > (int)sizeof(buf) - 1)
    {
        n = (int)sizeof(buf) - 1;
    }
    (void)ring_push((const uint8_t *)buf, n);
#endif
}

void vprint_log(LOG_LEVEL level, const char *fmt, va_list ap)
{
#if (PRINT_LOG_ENABLE == 0)
    (void)level;
    (void)fmt;
    (void)ap;
#else
    if ((int)level < (int)g_log_level)
    {
        return;
    }

    char buf[LOG_BUF_SIZE];
    int  n = vsnprintf(buf, sizeof(buf), fmt, ap);

    if (n <= 0)
    {
        return;
    }
    if (n > (int)sizeof(buf) - 1)
    {
        n = (int)sizeof(buf) - 1;
    }
    (void)ring_push((const uint8_t *)buf, n);
#endif
}

void print_log(LOG_LEVEL level, const char *fmt, ...)
{
#if (PRINT_LOG_ENABLE == 0)
    (void)level;
    (void)fmt;
#else
    va_list ap;

    va_start(ap, fmt);
    vprint_log(level, fmt, ap);
    va_end(ap);
#endif
}

/**
 * @brief  newlib's character output, so a stray printf() also goes to USART1
 * @note   syscalls.c declares this weak; the strong definition here keeps the
 *         whole console on one non-blocking path.
 */
int _write(int file, char *ptr, int len)
{
    (void)file;
    (void)ring_push((const uint8_t *)ptr, len);
    return len;
}
