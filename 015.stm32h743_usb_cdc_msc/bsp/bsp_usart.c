/**
 ******************************************************************************
 * @file    bsp_usart.c
 * @brief   USART1 debug console: peripheral init, printf redirection, polled
 *          output for fault dumps.
 ******************************************************************************
 */

#include "bsp_usart.h"

#include "bsp_log.h"

#define BSP_USART_BAUDRATE      115200U
#define BSP_USART_TX_TIMEOUT_MS 5U

/* One instance, owned here - the log ring, the fault dump and the polled
 * reader all share it. */
UART_HandleTypeDef huart1;

void bsp_usart_init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();

    g.Pin       = GPIO_PIN_9 | GPIO_PIN_10;
    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &g);

    huart1.Instance                    = USART1;
    huart1.Init.BaudRate               = BSP_USART_BAUDRATE;
    huart1.Init.WordLength             = UART_WORDLENGTH_8B;
    huart1.Init.StopBits               = UART_STOPBITS_1;
    huart1.Init.Parity                 = UART_PARITY_NONE;
    huart1.Init.Mode                   = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl              = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling           = UART_OVERSAMPLING_16;
    huart1.Init.OneBitSampling         = UART_ONE_BIT_SAMPLE_DISABLE;
    huart1.Init.ClockPrescaler         = UART_PRESCALER_DIV1;
    huart1.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
    if (HAL_UART_Init(&huart1) != HAL_OK)
    {
        /* Nothing to log to yet - spin so the debugger can catch it */
        __disable_irq();
        while (1)
        {
        }
    }

    /* Bind the ring buffer and enable the TXE interrupt that drains it. */
    bsp_log_init(&huart1);
}

UART_HandleTypeDef *bsp_usart_handle(void)
{
    return &huart1;
}

int bsp_usart_read_byte(void)
{
    uint8_t ch;

    if (HAL_UART_Receive(&huart1, &ch, 1U, 0U) == HAL_OK)
    {
        return (int)ch;
    }
    return -1;
}

void bsp_usart_write_polled(const char *s)
{
    if (s == NULL)
    {
        return;
    }

    while (*s != '\0')
    {
        /* Wait for TXE, then push the byte straight into the data register.
         * No HAL call, no interrupt, no ring buffer - safe in a fault handler. */
        uint32_t guard = 200000U;

        while ((__HAL_UART_GET_FLAG(&huart1, UART_FLAG_TXE) == 0U) && (guard > 0U))
        {
            guard--;
        }
        huart1.Instance->TDR = (uint8_t)(*s);
        s++;
    }
}

/**
 * @brief  newlib character output, so printf() lands on the console
 * @note   syscalls.c declares __io_putchar() weak; this is the strong override.
 */
int __io_putchar(int ch)
{
    char c = (char)ch;

    bsp_log_write(&c, 1);
    return ch;
}
