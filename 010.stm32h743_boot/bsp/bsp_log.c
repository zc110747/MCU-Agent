/**
  ******************************************************************************
  * @file    bsp/bsp_log.c
  * @brief   Crash-safe formatted logging for the bare-metal STM32H743 build.
  *
  *   printf_log() is a drop-in replacement for printf() that formats into a
  *   stack-local buffer, then pushes the bytes into a TX ring buffer. A
  *   transmit (TXE) interrupt drains the ring buffer byte-by-byte, so the
  *   caller never blocks on the UART.
  *
  *   Key invariants:
  *   - uart_write() updates the shared ring-buffer indices inside a critical
  *     section where the UART TX interrupt is DISABLED, so the ISR cannot
  *     race on those indices.
  *   - Only UART_IT_TXE is ever enabled; RX and error interrupts stay off.
  *   - USART1 is fully initialized here (no CubeMX main.h / huart1), so a
  *     file-scope huart1 is declared and configured by bsp_log_init(). This
  *     handle is the ONLY owner of USART1: do not add a second UART_HandleTypeDef
  *     for USART1 elsewhere, or the TXE ISR would drive a different shadow copy.
  *   - Every formatted byte is also appended to the RAM mirror in bsp/uart.c
  *     (g_uart_log) by vprintf_log(), so the boot log can be recovered over SWD
  *     even when the VCP capture is unavailable. The mirror is lossless for the
  *     first UART_LOG_BUF_SIZE bytes and then stops growing.
  ******************************************************************************
  */
#include "bsp_log.h"
#include "uart.h"          /* BSP_UART_LogMirror: keep the SWD-dumpable copy */
#include "stm32h7xx_hal.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

/* Per-call format buffer. 256 bytes covers all current log lines; longer
 * lines are truncated by vsnprintf (it returns the would-be length). */
#define LOG_BUF_SIZE 256

/* ---------------------------------------------------------------------------
 * TX ring buffer (interrupt-driven, non-blocking)
 * ------------------------------------------------------------------------- */
#define UART_TX_BUF_SIZE 1024U

static UART_HandleTypeDef huart1 = {0};                 /* USART1 logging handle     */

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
        uart_tx_w = (uint16_t)((uart_tx_w + 1U) % UART_TX_BUF_SIZE);
        uart_tx_n++;
    }

    /* If the transmitter is idle, prime the first byte. uart_tx_active == 0
     * guarantees TDR is empty, so writing it is safe. The ISR then drains
     * the rest. */
    if (!uart_tx_active && (uart_tx_n > 0U))
    {
        uart_tx_active = 1U;
        huart1.Instance->TDR = uart_tx_buf[uart_tx_r];
        uart_tx_r = (uint16_t)((uart_tx_r + 1U) % UART_TX_BUF_SIZE);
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
            uart_tx_r = (uint16_t)((uart_tx_r + 1U) % UART_TX_BUF_SIZE);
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

/* Enable the USART1 interrupt. Called at the end of bsp_log_init(). */
void log_uart_init(void)
{
    uart_tx_enable_irq();
}

/* ---------------------------------------------------------------------------
 * Level filter.  g_log_level is the minimum severity that reaches the UART
 * and the RAM mirror; everything below it is dropped before formatting.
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

/* Format, mirror into the RAM log and queue (no level filtering). */
static void log_vpush(const char *fmt, va_list ap)
{
    char buf[LOG_BUF_SIZE];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < 0) return;
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    BSP_UART_LogMirror(buf, (uint32_t)n);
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
    (void)level; (void)fmt;
    return;
#else
    va_list ap;
    va_start(ap, fmt);
    vprint_log(level, fmt, ap);
    va_end(ap);
#endif
}

/* ---------------------------------------------------------------------------
 * Self-contained USART1 (PA9/PA10, 115200 8N1) initialization.
 * No CubeMX main.h / huart1 dependency.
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
    
    huart1.Instance          = USART1;
    huart1.Init.BaudRate     = 115200;
    huart1.Init.WordLength   = UART_WORDLENGTH_8B;
    huart1.Init.StopBits     = UART_STOPBITS_1;
    huart1.Init.Parity       = UART_PARITY_NONE;
    huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    huart1.Init.Mode         = UART_MODE_TX_RX;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    huart1.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
    huart1.Init.ClockPrescaler = UART_PRESCALER_DIV1;
    
    if (HAL_UART_Init(&huart1) != HAL_OK)
    {
        return;   /* logging is best-effort; do not trap the boot */
    }

    uart_tx_enable_irq();   /* and keep the TXE interrupt off until first write */
}
