/**
 ******************************************************************************
 * @file    main.c
 * @brief   Entry point: board bring-up, then the application.
 *
 * Everything hardware specific lives in bsp/ (clock tree, pins, console, SD,
 * USB PCD glue); everything that describes behaviour lives in app/. main()
 * deliberately contains no peripheral code so that the boot order stays
 * readable in app/app_main.c.
 ******************************************************************************
 */

#include "stm32h7xx_hal.h"

#include "app_main.h"
#include "bsp.h"

int main(void)
{
    bsp_init();

    /* Failure is reported on the console and visible through the LED; the loop
     * still runs so that the device stays attached for post-mortem debugging. */
    (void)app_init();

    while (1)
    {
        app_poll();
    }
}

/**
 * @brief  Fatal HAL error trap
 * @note   Reached when a peripheral the boot sequence cannot live without
 *         fails to initialise. The LED keeps blinking because HAL_GetTick()
 *         still advances, so a frozen LED here means the core is gone.
 */
void Error_Handler(void)
{
    __disable_irq();
    while (1)
    {
    }
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
    (void)file;
    (void)line;

    __disable_irq();
    while (1)
    {
    }
}
#endif /* USE_FULL_ASSERT */
