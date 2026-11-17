/**
 ******************************************************************************
 * @file    bsp_led.c
 * @brief   Run LED heartbeat implementation (PG7, active low).
 *
 * Schematic: 3V3 -> R4 1K -> LED1 (blue) -> PG7, so a low level lights it.
 ******************************************************************************
 */

#include "bsp_led.h"

#include "stm32h7xx_hal.h"

#define BSP_LED_PORT        GPIOG
#define BSP_LED_PIN         GPIO_PIN_7
#define BSP_LED_ACTIVE_LOW  1
#define BSP_LED_BLINK_MS    500U

static uint32_t s_last_tick;

static void led_write(uint8_t on)
{
#if (BSP_LED_ACTIVE_LOW != 0)
    HAL_GPIO_WritePin(BSP_LED_PORT, BSP_LED_PIN,
                      (on != 0U) ? GPIO_PIN_RESET : GPIO_PIN_SET);
#else
    HAL_GPIO_WritePin(BSP_LED_PORT, BSP_LED_PIN,
                      (on != 0U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
#endif
}

void bsp_led_init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOG_CLK_ENABLE();

    /* Set the idle level before switching to output to avoid a visible glitch */
    led_write(0U);

    g.Pin   = BSP_LED_PIN;
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(BSP_LED_PORT, &g);

    s_last_tick = HAL_GetTick();
}

void bsp_led_poll(void)
{
    uint32_t now = HAL_GetTick();

    if ((uint32_t)(now - s_last_tick) < BSP_LED_BLINK_MS)
    {
        return;
    }
    s_last_tick = now;
    HAL_GPIO_TogglePin(BSP_LED_PORT, BSP_LED_PIN);
}
