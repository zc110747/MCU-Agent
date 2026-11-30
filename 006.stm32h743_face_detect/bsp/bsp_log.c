/**
  ******************************************************************************
  * @file    bsp_log.c
  * @brief   USART1 console (PA9/PA10, 115200-8-N-1) + non-blocking PRINT_LOG.
  *
  *   printf_log() is a drop-in replacement for printf() that formats into a
  *   stack-local buffer, then pushes the bytes into a TX ring buffer. A
  *   transmit (TXE) interrupt drains the ring buffer byte-by-byte, so the
  *   caller never blocks on the UART.
  *
  *   Design notes:
  *   - The formatting buffer (LOG_BUF_SIZE) covers all current log lines;
  *     longer lines are truncated by vsnprintf (it returns the would-be len).
  *   - uart_write() updates the shared ring-buffer indices inside a critical
  *     section where the UART TX interrupt is DISABLED, so the ISR cannot
  *     race on those indices. This is the "close the serial interrupt during
  *     the write" requirement.
  *   - Only UART_IT_TXE is ever enabled; RX and error interrupts stay off.
  *   - D-Cache: the ring buffer is touched by the CPU only (thread mode writes,
  *     ISR reads) - no DMA is involved - so it needs no MPU carve-out and is
  *     safe with D-Cache enabled (clean self-modifying-free single-core data).
  ******************************************************************************
  */

#include "bsp_log.h"

#include <stdio.h>
#include <string.h>
#include <stdarg.h>

/* Per-call format buffer. 256 bytes covers all current log lines. */
#define LOG_BUF_SIZE 256

/* ---------------------------------------------------------------------------
 * TX ring buffer (interrupt-driven, non-blocking)
 * ------------------------------------------------------------------------- */
#define UART_TX_BUF_SIZE 1024U

static uint8_t  uart_tx_buf[UART_TX_BUF_SIZE];
static volatile uint16_t uart_tx_w = 0U;   /* next write slot (uart_write) */
static volatile uint16_t uart_tx_r = 0U;   /* next read  slot (ISR)        */
static volatile uint16_t uart_tx_n = 0U;   /* bytes pending in the ring    */
static volatile uint8_t  uart_tx_active = 0U; /* 1 = a transmission is running */
static uint8_t  uart_tx_nvic_on = 0U;      /* USART1 NVIC enabled?         */

/* Enable the USART1 global interrupt once (idempotent). */
void log_uart_init(void)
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

    log_uart_init();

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

/* ---- newlib retarget: any stray printf() also goes out non-blocking -------
 * NOTE: with newlib-nano + nosys.specs this is the only _write() in the image.
 * The previous ITM/SWO stub in Core/Src/syscalls.c was removed on purpose so
 * that printf() and PRINT_LOG() share one USART1 console.
 * Guarded to GCC/newlib: ARM Compiler (MDK-ARM) retargets printf through
 * _sys_write() instead, and does not link Core/Src/syscalls.c at all. */
#if defined(__GNUC__) && !defined(__ARMCC_VERSION)
int _write(int file, char *ptr, int len)
{
    (void)file;
    uart_write((const uint8_t *)ptr, len);
    return len;
}
#endif

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

GlobalType_t bsp_log_init(void)
{
    huart1.Instance                    = USART1;
    huart1.Init.BaudRate               = 115200;
    huart1.Init.WordLength             = UART_WORDLENGTH_8B;
    huart1.Init.StopBits               = UART_STOPBITS_1;
    huart1.Init.Parity                 = UART_PARITY_NONE;
    huart1.Init.Mode                   = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl              = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling           = UART_OVERSAMPLING_16;
    huart1.Init.OneBitSampling         = UART_ONE_BIT_SAMPLE_DISABLE;
    huart1.Init.ClockPrescaler         = UART_PRESCALER_DIV1;
    huart1.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;

    if (HAL_UART_Init(&huart1) != HAL_OK) {
        return RT_FAIL;
    }
    if (HAL_UARTEx_SetTxFifoThreshold(&huart1, UART_TXFIFO_THRESHOLD_1_8) != HAL_OK) {
        return RT_FAIL;
    }
    if (HAL_UARTEx_SetRxFifoThreshold(&huart1, UART_RXFIFO_THRESHOLD_1_8) != HAL_OK) {
        return RT_FAIL;
    }
    if (HAL_UARTEx_DisableFifoMode(&huart1) != HAL_OK) {
        return RT_FAIL;
    }

    /* printf() must not wait for a full line buffer. */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Arm the USART1 TX interrupt that drains the ring buffer. */
    log_uart_init();

    return RT_OK;
}

void bsp_log_write(const char *data, int len)
{
    if (data == NULL || len <= 0) {
        return;
    }
    /* Route through the non-blocking ring buffer instead of blocking on the UART. */
    uart_write((const uint8_t *)data, len);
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

/* 格式化并推入环形缓冲（不做等级过滤） */
static void log_vpush(const char *fmt, va_list ap)
{
    char buf[LOG_BUF_SIZE];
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
