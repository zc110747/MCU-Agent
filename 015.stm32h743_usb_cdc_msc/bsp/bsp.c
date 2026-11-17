/**
 ******************************************************************************
 * @file    bsp.c
 * @brief   Board bring-up for the 鹿小班 LXB743ZI-P1 core board.
 *
 * Clock tree - 25 MHz passive crystal on OSC_IN/OSC_OUT, PLL1 only:
 *
 *   HSE 25 MHz --> /M=2 --> 12.5 MHz --> xN=64 --> 800 MHz VCO --+--> /P=2 --> SYSCLK 400 MHz
 *                                                               |           HCLK  = /2 = 200 MHz
 *                                                               |           APBx  = /2 = 100 MHz
 *                                                               +--> /Q=8 --> 100 MHz --> SDMMC1 kernel clock
 *
 *   USB 48 MHz <-- HSI48, trimmed by the CRS against the host's SOF packets.
 *   The board has no USB VBUS sense pin, so nothing is derived from VBUS.
 *
 * Peripheral pins owned here:
 *   PG7          run LED, active low (3V3 -> 1K -> LED -> PG7)
 *   PA9 / PA10   USART1 TX / RX, debug console at 115200 8N1
 * SDMMC1 pins and its kernel clock are owned by bsp_sdcard.c, the USB pins by
 * bsp/usbd_conf.c - both are hardware details of one peripheral each.
 ******************************************************************************
 */

#include "bsp.h"

#include "bsp_led.h"
#include "bsp_usart.h"

#include "stm32h7xx_hal.h"

/* AF numbers used below. Some HAL revisions only expose one of the SDIO1 /
 * SDMMC1 or OTG1 / OTG spellings, so they are pinned down locally. */
#ifndef GPIO_AF7_USART1
#define GPIO_AF7_USART1     ((uint8_t)0x07)
#endif
#ifndef GPIO_AF10_OTG_ANY
#define GPIO_AF10_OTG_ANY   ((uint8_t)0x0A)
#endif

static uint32_t s_sysclk_hz;
static uint32_t s_hclk_hz;

/* ------------------------------------------------------------------------ */
static void error_trap(void)
{
    __disable_irq();
    while (1)
    {
        /* attach the debugger and walk the call stack */
    }
}

/* ------------------------------------------------------------------------ */
static void system_clock_config(void)
{
    RCC_OscInitTypeDef       osc  = {0};
    RCC_ClkInitTypeDef       clk  = {0};
    RCC_PeriphCLKInitTypeDef pclk = {0};

    /* LDO supply, voltage scale 1: up to 400 MHz on this part. */
    if (HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY) != HAL_OK)
    {
        error_trap();
    }
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
    while (__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY) == 0U)
    {
    }

    /* HSI stays enabled: it is the current SYSCLK right after reset and HAL
     * refuses to disable the running source. HSI48 feeds the USB PHY. */
    osc.OscillatorType      = RCC_OSCILLATORTYPE_HSE | RCC_OSCILLATORTYPE_HSI48;
    osc.HSEState            = RCC_HSE_ON;              /* passive crystal */
    osc.HSI48State          = RCC_HSI48_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;

    osc.PLL.PLLState  = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    osc.PLL.PLLM      = 2;                     /* 25 MHz / 2  = 12.5 MHz  */
    osc.PLL.PLLN      = 64;                    /* 12.5 x 64   = 800 MHz   */
    osc.PLL.PLLP      = 2;                     /* 800 / 2     = 400 MHz   */
    osc.PLL.PLLQ      = 8;                     /* 800 / 8     = 100 MHz   */
    osc.PLL.PLLR      = 2;
    osc.PLL.PLLRGE    = RCC_PLL1VCIRANGE_3;    /* VCO input 8..16 MHz     */
    osc.PLL.PLLVCOSEL = RCC_PLL1VCOWIDE;       /* VCO 192..836 MHz        */
    osc.PLL.PLLFRACN  = 0;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
    {
        error_trap();
    }

    clk.ClockType      = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK   |
                         RCC_CLOCKTYPE_D1PCLK1 | RCC_CLOCKTYPE_PCLK1 |
                         RCC_CLOCKTYPE_PCLK2   | RCC_CLOCKTYPE_D3PCLK1;
    clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    clk.SYSCLKDivider  = RCC_SYSCLK_DIV1;      /* CPU 400 MHz */
    clk.AHBCLKDivider  = RCC_HCLK_DIV2;        /* AXI 200 MHz */
    clk.APB3CLKDivider = RCC_APB3_DIV2;        /* 100 MHz     */
    clk.APB1CLKDivider = RCC_APB1_DIV2;
    clk.APB2CLKDivider = RCC_APB2_DIV2;
    clk.APB4CLKDivider = RCC_APB4_DIV2;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK)
    {
        error_trap();
    }

    /* USB <- HSI48 (no crystal needed), SDMMC1 <- PLL1Q = 100 MHz. */
    pclk.PeriphClockSelection = RCC_PERIPHCLK_USB | RCC_PERIPHCLK_SDMMC;
    pclk.UsbClockSelection    = RCC_USBCLKSOURCE_HSI48;
    pclk.SdmmcClockSelection  = RCC_SDMMCCLKSOURCE_PLL;
    if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK)
    {
        error_trap();
    }

    s_sysclk_hz = HAL_RCC_GetSysClockFreq();
    s_hclk_hz   = HAL_RCC_GetHCLKFreq();
}

/* ------------------------------------------------------------------------ */
/**
 * @brief  Keep HSI48 within the 0.25 % full-speed USB budget without a crystal
 * @note   The CRS locks the 48 MHz oscillator onto the host's 1 kHz SOF.
 */
static void usb_crs_config(void)
{
    RCC_CRSInitTypeDef crs = {0};

    __HAL_RCC_CRS_CLK_ENABLE();

    crs.Prescaler             = RCC_CRS_SYNC_DIV1;
    crs.Source                = RCC_CRS_SYNC_SOURCE_USB2;   /* OTG_FS emits SOF */
    crs.Polarity              = RCC_CRS_SYNC_POLARITY_RISING;
    crs.ReloadValue           = __HAL_RCC_CRS_RELOADVALUE_CALCULATE(48000000U, 1000U);
    crs.ErrorLimitValue       = RCC_CRS_ERRORLIMIT_DEFAULT;
    crs.HSI48CalibrationValue = RCC_CRS_HSI48CALIBRATION_DEFAULT;

    (void)HAL_RCCEx_CRSConfig(&crs);
}

/* ------------------------------------------------------------------------ */
static void gpio_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    /* USART1 TX/RX on PA9/PA10 - the SWD/UART header of the core board. */
    {
        GPIO_InitTypeDef g = {0};

        g.Pin       = GPIO_PIN_9 | GPIO_PIN_10;
        g.Mode      = GPIO_MODE_AF_PP;
        g.Pull      = GPIO_NOPULL;
        g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
        g.Alternate = GPIO_AF7_USART1;
        HAL_GPIO_Init(GPIOA, &g);
    }

    /* USB D-/D+ are muxed later by HAL_PCD_MspInit(); the idle state of those
     * pins must not look like a connect, so nothing is driven here. */
}

/* ------------------------------------------------------------------------ */
void bsp_init(void)
{
    /* Caches first: nothing in this firmware is DMA'd, SDMMC1 moves data
     * through the FIFO from the CPU, and the OTG_FS core is used in slave
     * (FIFO) mode. That means no cache maintenance is needed anywhere, and
     * every buffer may live in DTCM. */
    SCB_EnableICache();
    SCB_EnableDCache();

    HAL_Init();
    system_clock_config();
    usb_crs_config();

    gpio_init();

    bsp_usart_init();       /* console up before the first log line */
    bsp_led_init();
}

uint32_t bsp_sysclk_hz(void)
{
    return s_sysclk_hz;
}

uint32_t bsp_hclk_hz(void)
{
    return s_hclk_hz;
}
