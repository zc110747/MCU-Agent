/**
 ******************************************************************************
 * @file    bsp_log.c
 * @brief   Non-blocking, level-filtered console for 014.stm32h743_mouse.
 *
 *   Self-contained USART1 (PA9/PA10, 115200-8N1): this project has no CubeMX
 *   huart handle, and UART4 is owned by bsp_uart.c (mouse command port, DMA +
 *   IDLE framing), so the debug console gets its own UART and its own pins.
 *
 *   printf_log() / PRINT_LOG() format into a stack-local buffer and push the
 *   bytes into a TX ring buffer; the USART1 TXE interrupt drains it one byte at
 *   a time.  The main loop (tud_task / camera / command port) never blocks on
 *   a log line.
 *
 *   Design notes:
 *   - Only UART_IT_TXE is ever enabled; RX and error interrupts stay off, so
 *     USART1 can never steal UART4's frames.
 *   - Ring-buffer indices move inside a PRIMASK critical section: clearing
 *     UART_IT_TXE alone is not enough, an already-pending IRQ still enters the
 *     ISR and would race the read-modify-write on r/n.
 *   - A line is appended all-or-nothing, so a truncated line can never be
 *     glued onto the head of the next one.
 ******************************************************************************
 */
#include "bsp_log.h"
#include "stm32h7xx_hal.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

/* Per-call format buffer. */
#define LOG_BUF_SIZE 256

/* ---------------------------------------------------------------------------
 * TX ring buffer (interrupt-driven, non-blocking)
 * ------------------------------------------------------------------------- */
#define UART_TX_BUF_SIZE 4096U

typedef struct
{
    UART_HandleTypeDef huart;
    uint8_t            buf[UART_TX_BUF_SIZE];
    volatile uint16_t  w;       /* next write slot (uart_write) */
    volatile uint16_t  r;       /* next read  slot (ISR)        */
    volatile uint16_t  n;       /* bytes pending in the ring    */
    volatile uint8_t   active;  /* 1 = a transmission is running */
    uint8_t            nvic_on; /* USART1 NVIC enabled?          */
} log_tx_ring_t;

static log_tx_ring_t g_log = {0};

/* Enable the USART1 global interrupt once (idempotent). */
static void uart_tx_enable_irq(void)
{
    if (!g_log.nvic_on)
    {
        HAL_NVIC_SetPriority(USART1_IRQn, 6, 0);
        HAL_NVIC_EnableIRQ(USART1_IRQn);
        g_log.nvic_on = 1U;
    }
}

/* Push bytes into the ring buffer. Called from thread mode only. */
static int uart_write(const uint8_t *data, int len)
{
    if ((data == NULL) || (len <= 0))
    {
        return 0;
    }

    uart_tx_enable_irq();

    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    __HAL_UART_DISABLE_IT(&g_log.huart, UART_IT_TXE);

    int written = 0;

    /* All-or-nothing append: a line that does not fit entirely is dropped
     * whole, so a partially written line can never be glued to the next one. */
    if ((uint32_t)len <= (UART_TX_BUF_SIZE - (uint32_t)g_log.n))
    {
        while (written < len)
        {
            g_log.buf[g_log.w] = data[written++];
            g_log.w            = (g_log.w + 1U) % UART_TX_BUF_SIZE;
            g_log.n++;
        }

        /* If the transmitter is idle, prime the first byte. active == 0
         * guarantees TDR is empty; the ISR drains the rest. */
        if (!g_log.active && (g_log.n > 0U))
        {
            g_log.active        = 1U;
            g_log.huart.Instance->TDR = g_log.buf[g_log.r];
            g_log.r             = (g_log.r + 1U) % UART_TX_BUF_SIZE;
            g_log.n--;
        }
    }

    __HAL_UART_ENABLE_IT(&g_log.huart, UART_IT_TXE);

    if (primask == 0U)
    {
        __enable_irq();
    }

    return written;
}

/* Drain one byte per TXE event. Called from USART1_IRQHandler(). */
void log_uart_tx_irq(void)
{
    if (__HAL_UART_GET_FLAG(&g_log.huart, UART_FLAG_TXE) &&
        __HAL_UART_GET_IT_SOURCE(&g_log.huart, UART_IT_TXE))
    {
        if (g_log.n > 0U)
        {
            g_log.huart.Instance->TDR = g_log.buf[g_log.r];
            g_log.r            = (g_log.r + 1U) % UART_TX_BUF_SIZE;
            g_log.n--;
        }
        else
        {
            /* Nothing left to send: stop the TX interrupt. */
            __HAL_UART_DISABLE_IT(&g_log.huart, UART_IT_TXE);
            g_log.active = 0U;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Level filter.  g_log_level is the minimum severity that reaches the ring.
 * ------------------------------------------------------------------------- */
static volatile LOG_LEVEL g_log_level = LOG_INFO;

void log_set_level(LOG_LEVEL level)
{
    /* LOG_TRACE == 0 is the floor; the enum is unsigned, so only the ceiling
     * needs checking. */
    if (level < LOG_LEVEL_MAX)
    {
        g_log_level = level;
    }
}

LOG_LEVEL log_get_level(void)
{
    return g_log_level;
}

/* Format into the stack buffer and queue the bytes (no level filtering). */
static void log_vpush(const char *fmt, va_list ap)
{
    char buf[LOG_BUF_SIZE];
    int  n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < 0)
    {
        return;
    }
    if (n > (int)sizeof(buf) - 1)
    {
        n = (int)sizeof(buf) - 1;
    }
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

/* ---------------------------------------------------------------------------
 * Self-contained USART1 (PA9/PA10, 115200 8N1).
 * ------------------------------------------------------------------------- */
void bsp_log_init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    g.Pin       = GPIO_PIN_9 | GPIO_PIN_10;   /* TX=PA9, RX=PA10 */
    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &g);

    g_log.huart.Instance          = USART1;
    g_log.huart.Init.BaudRate     = 115200;
    g_log.huart.Init.WordLength   = UART_WORDLENGTH_8B;
    g_log.huart.Init.StopBits     = UART_STOPBITS_1;
    g_log.huart.Init.Parity       = UART_PARITY_NONE;
    g_log.huart.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    g_log.huart.Init.Mode         = UART_MODE_TX_RX;
    g_log.huart.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&g_log.huart) != HAL_OK)
    {
        return;   /* logging is best-effort; never trap the boot */
    }

    uart_tx_enable_irq();   /* TXE stays masked until the first write */
}
