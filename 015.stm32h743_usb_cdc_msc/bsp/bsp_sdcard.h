/**
 ******************************************************************************
 * @file    bsp_sdcard.h
 * @brief   SDMMC1 block device for the TF slot of the 鹿小班 core board.
 *
 * Wiring (schematic LXB743ZI-P1, sheet "TF卡座"):
 *   CK  PC12   CMD PD2   D0 PC8   D1 PC9   D2 PC10   D3 PC11
 * 4-bit bus, 10 kOhm pull-ups on every line on the board, no card-detect pin.
 *
 * Transfer mode: the polling HAL API (HAL_SD_ReadBlocks / HAL_SD_WriteBlocks).
 * The CPU moves the data through the SDMMC FIFO, which means
 *   - the D-Cache needs no maintenance (no bus master writes memory),
 *   - buffers may live in DTCM, which the SDMMC IDMA could not reach,
 *   - no alignment constraints on the caller's buffer.
 * Measured throughput on this board is several MB/s, well above what a
 * full-speed USB MSC link can carry (~1 MB/s), so polling is not the limit.
 ******************************************************************************
 */

#ifndef __BSP_SDCARD_H__
#define __BSP_SDCARD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/** Logical sector size used by FatFs and USB MSC. */
#define BSP_SDCARD_SECTOR_SIZE 512U

typedef struct
{
    uint32_t card_type;        /* HAL_SD_CardTypeDef (SDSC / SDHC / MMC)      */
    uint32_t card_version;     /* 1.0 / 2.0 ...                              */
    uint32_t speed_class;      /* C0..C10                                    */
    uint32_t block_count;      /* logical 512 B blocks                       */
    uint32_t block_size;       /* always 512 on the logical interface        */
    uint32_t capacity_mb;
    uint32_t init_ms;
    uint32_t read_ops;
    uint32_t write_ops;
    uint32_t error_count;
    uint32_t recover_count;    /* card re-initialisations after an error     */
} bsp_sdcard_info_t;

/**
 * @brief  Configure SDMMC1 and identify the inserted card
 * @retval 0 on success, -1 when no usable card answers
 */
int bsp_sdcard_init(void);

/** @brief 1 when a card is initialised and idle. */
int bsp_sdcard_is_ready(void);

/** @brief Number of 512-byte logical sectors (0 when no card). */
uint32_t bsp_sdcard_sector_count(void);

/**
 * @brief  Read sectors
 * @param  lba    first logical block address
 * @param  buf    destination, any alignment
 * @param  count  number of 512-byte sectors
 * @retval 0 on success
 */
int bsp_sdcard_read(uint32_t lba, uint8_t *buf, uint32_t count);

/**
 * @brief  Write sectors (completes on the card before returning)
 * @retval 0 on success
 */
int bsp_sdcard_write(uint32_t lba, const uint8_t *buf, uint32_t count);

/** @brief Runtime counters and card identification, for logging. */
const bsp_sdcard_info_t *bsp_sdcard_info(void);

/** @brief Human readable card type: "SDSC" / "SDHC/SDXC" / "MMC". */
const char *bsp_sdcard_type_str(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_SDCARD_H__ */
