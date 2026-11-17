/**
 ******************************************************************************
 * @file    app_storage.c
 * @brief   Sector layer over bsp_sdcard (see app_storage.h for the rationale).
 ******************************************************************************
 */

#include "app_storage.h"

#include "bsp_sdcard.h"

static storage_info_t s_info;
static int            s_last_error;

int storage_init(void)
{
    const bsp_sdcard_info_t *card;

    s_last_error = 0;

    if (bsp_sdcard_init() != 0)
    {
        s_last_error = -1;
        return -1;
    }

    card = bsp_sdcard_info();

    s_info.sector_count = card->block_count;
    s_info.capacity_mb  = card->capacity_mb;
    s_info.init_ms      = card->init_ms;

    return 0;
}

uint32_t storage_sector_count(void)
{
    return storage_is_ready() ? s_info.sector_count : 0U;
}

int storage_read(uint32_t lba, uint8_t *buf, uint32_t count)
{
    if (bsp_sdcard_read(lba, buf, count) != 0)
    {
        s_last_error = -2;
        return -1;
    }
    s_info.read_sectors += count;
    return 0;
}

int storage_write(uint32_t lba, const uint8_t *buf, uint32_t count)
{
    if (bsp_sdcard_write(lba, buf, count) != 0)
    {
        s_last_error = -2;
        return -1;
    }
    s_info.write_sectors += count;
    return 0;
}

int storage_flush(void)
{
    /* Every write already completed on the card (HAL_SD_WriteBlocks returns
     * after the CRC status token and the programming phase). Nothing is
     * buffered, so this only records that the host asked. */
    s_info.flush_count++;
    return storage_is_ready() ? 0 : -1;
}

void storage_poll(void)
{
    /* Nothing deferred: kept so the main loop of the NAND build maps 1:1. */
}

int storage_is_ready(void)
{
    return bsp_sdcard_is_ready();
}

int storage_last_error(void)
{
    return s_last_error;
}

const storage_info_t *storage_info(void)
{
    const bsp_sdcard_info_t *card = bsp_sdcard_info();

    s_info.error_count   = card->error_count;
    s_info.recover_count = card->recover_count;
    return &s_info;
}
