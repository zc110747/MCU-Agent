/*-----------------------------------------------------------------------*/
/* Low level disk I/O module for the SD card (FatFs R0.16)               */
/*-----------------------------------------------------------------------*/
/* Physical drive mapping:
 *   0 = TF card on SDMMC1, exposed through app_storage's 512-byte sectors
 *
 * FatFs asks for up to one cluster (8 sectors with a 4 KB cluster) per call;
 * the SD driver handles that in a single multi-block transfer.
 */
/*-----------------------------------------------------------------------*/

#include "ff.h"
#include "diskio.h"

#include <stddef.h>

#include "app_storage.h"

#define DEV_SD  0

/*-----------------------------------------------------------------------*/
/* Get Drive Status                                                      */
/*-----------------------------------------------------------------------*/
DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv != DEV_SD)
    {
        return STA_NOINIT;
    }
    return storage_is_ready() ? 0 : STA_NOINIT;
}

/*-----------------------------------------------------------------------*/
/* Initialise a Drive                                                    */
/*-----------------------------------------------------------------------*/
DSTATUS disk_initialize(BYTE pdrv)
{
    if (pdrv != DEV_SD)
    {
        return STA_NOINIT;
    }
    /* The card is identified once in storage_init(); re-probing it here would
     * reset a card that the USB host may already be using. */
    return storage_is_ready() ? 0 : STA_NOINIT;
}

/*-----------------------------------------------------------------------*/
/* Read Sector(s)                                                        */
/*-----------------------------------------------------------------------*/
DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if ((pdrv != DEV_SD) || (buff == NULL) || (count == 0U))
    {
        return RES_PARERR;
    }
    return (storage_read((uint32_t)sector, buff, (uint32_t)count) == 0) ? RES_OK : RES_ERROR;
}

/*-----------------------------------------------------------------------*/
/* Write Sector(s)                                                       */
/*-----------------------------------------------------------------------*/
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if ((pdrv != DEV_SD) || (buff == NULL) || (count == 0U))
    {
        return RES_PARERR;
    }
    return (storage_write((uint32_t)sector, buff, (uint32_t)count) == 0) ? RES_OK : RES_ERROR;
}

/*-----------------------------------------------------------------------*/
/* Miscellaneous Functions                                               */
/*-----------------------------------------------------------------------*/
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv != DEV_SD)
    {
        return RES_PARERR;
    }

    switch (cmd)
    {
        case CTRL_SYNC:
            return (storage_flush() == 0) ? RES_OK : RES_ERROR;

        case GET_SECTOR_COUNT:
            *(LBA_t *)buff = (LBA_t)storage_sector_count();
            return RES_OK;

        case GET_SECTOR_SIZE:
            *(WORD *)buff = (WORD)STORAGE_SECTOR_SIZE;
            return RES_OK;

        case GET_BLOCK_SIZE:
            /* Erase unit reported to f_mkfs for data-area alignment. SD cards
             * do their own erase management; 1 MB is a safe, device independent
             * value that keeps the FAT aligned to any card's AU size. */
            *(DWORD *)buff = 2048U;
            return RES_OK;

        case CTRL_TRIM:
            /* TRIM would have to be mapped onto CMD38/ERASE on the card; the
             * card controller handles reclaim on its own, so accept and ignore. */
            return RES_OK;

        default:
            return RES_PARERR;
    }
}

/*-----------------------------------------------------------------------*/
/* Timestamp                                                             */
/*-----------------------------------------------------------------------*/
/**
 * @brief  FatFs timestamp callback (required because FF_FS_NORTC == 0)
 * @note   There is no running RTC data source in this firmware, so a fixed
 *         legal timestamp is returned. It only affects the time attributes of
 *         newly created files, never filesystem correctness.
 */
DWORD get_fattime(void)
{
    /* bit31..25 year-1980 | bit24..21 month | bit20..16 day |
     * bit15..11 hour | bit10..5 minute | bit4..0 second/2
     * 2026-01-01 00:00:00 -> 0x5C000000 */
    return (DWORD)0x5C000000UL;
}
