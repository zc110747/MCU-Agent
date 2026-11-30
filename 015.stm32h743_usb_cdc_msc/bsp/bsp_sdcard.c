/**
 ******************************************************************************
 * @file    bsp_sdcard.c
 * @brief   SDMMC1 block device: pin mux, card identification, sector I/O.
 ******************************************************************************
 */

#include "bsp_sdcard.h"

#include "bsp.h"
#include "bsp_log.h"

#include "stm32h7xx_hal.h"

/* 100 MHz kernel clock (PLL1Q) / (2 * ClockDiv). Divider 1 asks for 50 MHz;
 * HAL clamps it to 25 MHz for default-speed cards and keeps 50 MHz only for
 * high-speed ones, so one value covers every card. */
#define SD_CLOCK_DIV            1U

#define SD_INIT_TIMEOUT_MS      1000U
#define SD_BASE_TIMEOUT_MS      500U
#define SD_PER_SECTOR_MS        20U
#define SD_MAX_TIMEOUT_MS       10000U

SD_HandleTypeDef hsd1;

static bsp_sdcard_info_t s_info;
static uint8_t           s_ready;

/* ------------------------------------------------------------------------ */
/**
 * @brief  MSP hook called by HAL_SD_Init(): pins, kernel clock, peripheral clock
 * @note   Deliberately no DMA request and no NVIC line - this driver is polling.
 */
void HAL_SD_MspInit(SD_HandleTypeDef *hsd)
{
    GPIO_InitTypeDef         g    = {0};
    RCC_PeriphCLKInitTypeDef pclk = {0};

    if (hsd->Instance != SDMMC1)
    {
        return;
    }

    pclk.PeriphClockSelection = RCC_PERIPHCLK_SDMMC;
    pclk.SdmmcClockSelection  = RCC_SDMMCCLKSOURCE_PLL;   /* PLL1Q = 100 MHz */
    if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK)
    {
        Error_Handler();
    }

    __HAL_RCC_SDMMC1_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();

    /* PC8..PC12 = D0..D3 + CK, PD2 = CMD, all AF12. The board already has
     * 10 kOhm pull-ups on every line, so no internal pull is needed. */
    g.Pin       = GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12;
    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF12_SDIO1;
    HAL_GPIO_Init(GPIOC, &g);

    g.Pin = GPIO_PIN_2;
    HAL_GPIO_Init(GPIOD, &g);
}

/* ------------------------------------------------------------------------ */
static uint32_t sd_timeout_ms(uint32_t count)
{
    uint32_t t = SD_BASE_TIMEOUT_MS + (count * SD_PER_SECTOR_MS);

    return (t > SD_MAX_TIMEOUT_MS) ? SD_MAX_TIMEOUT_MS : t;
}

/**
 * @brief  Wait until the card accepts a new data command
 */
static int sd_wait_transfer(uint32_t timeout_ms)
{
    uint32_t t0 = HAL_GetTick();

    while (HAL_SD_GetCardState(&hsd1) != HAL_SD_CARD_TRANSFER)
    {
        if ((HAL_GetTick() - t0) > timeout_ms)
        {
            return -1;
        }
    }
    return 0;
}

/**
 * @brief  Re-identify the card after a transfer error
 * @note   A CRC error or a card that was pulled out leaves the DPSM wedged;
 *         a full re-init is the only portable way back. Counted in the stats.
 */
static void sd_recover(void)
{
    s_ready = 0U;
    (void)HAL_SD_DeInit(&hsd1);

    s_info.recover_count++;

    if (HAL_SD_Init(&hsd1) == HAL_OK)
    {
        s_ready = 1U;
    }
}

/* ------------------------------------------------------------------------ */
int bsp_sdcard_init(void)
{
    HAL_SD_CardInfoTypeDef card = {0};
    uint32_t               t0;

    s_ready = 0U;

    hsd1.Instance                 = SDMMC1;
    hsd1.Init.ClockEdge           = SDMMC_CLOCK_EDGE_RISING;
    hsd1.Init.ClockPowerSave      = SDMMC_CLOCK_POWER_SAVE_DISABLE;
    hsd1.Init.BusWide             = SDMMC_BUS_WIDE_4B;
    hsd1.Init.HardwareFlowControl = SDMMC_HARDWARE_FLOW_CONTROL_DISABLE;
    hsd1.Init.ClockDiv            = SD_CLOCK_DIV;

    t0 = HAL_GetTick();
    if (HAL_SD_Init(&hsd1) != HAL_OK)
    {
        return -1;
    }
    s_info.init_ms = HAL_GetTick() - t0;

    if (HAL_SD_GetCardInfo(&hsd1, &card) != HAL_OK)
    {
        return -1;
    }

    s_info.card_type    = (uint32_t)card.CardType;
    s_info.card_version = (uint32_t)card.CardVersion;
    s_info.speed_class  = (uint32_t)card.Class;
    s_info.block_count  = card.LogBlockNbr;
    s_info.block_size   = card.LogBlockSize;
    s_info.capacity_mb  = (uint32_t)(((uint64_t)card.LogBlockNbr * card.LogBlockSize) >> 20);

    if ((s_info.block_count == 0U) || (s_info.block_size != BSP_SDCARD_SECTOR_SIZE))
    {
        return -1;
    }

    s_ready = 1U;
    return 0;
}

int bsp_sdcard_is_ready(void)
{
    return (s_ready != 0U) ? 1 : 0;
}

uint32_t bsp_sdcard_sector_count(void)
{
    return s_ready ? s_info.block_count : 0U;
}

int bsp_sdcard_read(uint32_t lba, uint8_t *buf, uint32_t count)
{
    uint32_t timeout;

    if ((s_ready == 0U) || (buf == NULL) || (count == 0U))
    {
        return -1;
    }
    if ((lba + count) > s_info.block_count)
    {
        return -1;
    }

    timeout = sd_timeout_ms(count);

    if ((sd_wait_transfer(timeout) != 0) ||
        (HAL_SD_ReadBlocks(&hsd1, buf, lba, count, timeout) != HAL_OK) ||
        (sd_wait_transfer(timeout) != 0))
    {
        s_info.error_count++;
        PRINT_LOG(LOG_ERROR, "[SD  ] read fail lba=%lu n=%lu err=0x%08lX\r\n",
                  (unsigned long)lba, (unsigned long)count,
                  (unsigned long)hsd1.ErrorCode);
        sd_recover();
        return -1;
    }

    s_info.read_ops++;
    return 0;
}

int bsp_sdcard_write(uint32_t lba, const uint8_t *buf, uint32_t count)
{
    uint32_t timeout;

    if ((s_ready == 0U) || (buf == NULL) || (count == 0U))
    {
        return -1;
    }
    if ((lba + count) > s_info.block_count)
    {
        return -1;
    }

    timeout = sd_timeout_ms(count);

    if ((sd_wait_transfer(timeout) != 0) ||
        (HAL_SD_WriteBlocks(&hsd1, (uint8_t *)buf, lba, count, timeout) != HAL_OK) ||
        (sd_wait_transfer(timeout) != 0))
    {
        s_info.error_count++;
        PRINT_LOG(LOG_ERROR, "[SD  ] write fail lba=%lu n=%lu err=0x%08lX\r\n",
                  (unsigned long)lba, (unsigned long)count,
                  (unsigned long)hsd1.ErrorCode);
        sd_recover();
        return -1;
    }

    s_info.write_ops++;
    return 0;
}

const bsp_sdcard_info_t *bsp_sdcard_info(void)
{
    return &s_info;
}

const char *bsp_sdcard_type_str(void)
{
    switch (hsd1.SdCard.CardType)
    {
        case CARD_SDSC:
            return "SDSC";
        case CARD_SDHC_SDXC:
            return "SDHC/SDXC";
        default:
            return "unknown";
    }
}
