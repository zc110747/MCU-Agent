/**
 ******************************************************************************
 * @file    app_main.c
 * @brief   Boot sequence and main loop.
 *
 * Order is part of the requirement:
 *   1) identify the SD card and learn its capacity;
 *   2) mount the FatFs volume, format it when the card carries no filesystem;
 *   3) self test: write 8 KB, read it back, compare, delete;
 *   4) unmount (the USB host becomes the only owner of the volume);
 *   5) start the composite device MSC + CDC.
 *
 * USB has to come last: if it were started before the filesystem is ready the
 * host would probe a medium that is still being formatted, give up and cache
 * the failure - the drive letter then only appears after a manual rescans.
 ******************************************************************************
 */

#include "app_main.h"

#include <stdio.h>
#include <string.h>

#include "ff.h"

#include "app_storage.h"
#include "app_vcom.h"
#include "bsp.h"
#include "bsp_led.h"
#include "bsp_log.h"
#include "bsp_sdcard.h"
#include "usb_device.h"

/* ------------------------------------------------------------------------ */
/* Private data                                                             */
/* ------------------------------------------------------------------------ */
static FATFS s_fs;

/* f_mkfs() work area: at least one sector, 8 sectors keeps the number of
 * read/write round trips low while formatting large cards. */
static uint8_t s_mkfs_work[FF_MAX_SS * 8U];

#define APP_SELFTEST_FILE   "0:STM32SD.TXT"
#define APP_SELFTEST_CHUNK  1024U
#define APP_SELFTEST_ROUND  8U              /* 8 x 1 KB = 8 KB */

static uint8_t s_st_wr[APP_SELFTEST_CHUNK];
static uint8_t s_st_rd[APP_SELFTEST_CHUNK];

static const char *s_drive = "0:";

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */
static const char *app_fres_str(FRESULT res)
{
    switch (res)
    {
        case FR_OK:                  return "OK";
        case FR_DISK_ERR:            return "DISK_ERR";
        case FR_INT_ERR:             return "INT_ERR";
        case FR_NOT_READY:           return "NOT_READY";
        case FR_NO_FILE:             return "NO_FILE";
        case FR_NO_PATH:             return "NO_PATH";
        case FR_INVALID_NAME:        return "INVALID_NAME";
        case FR_DENIED:              return "DENIED";
        case FR_EXIST:               return "EXIST";
        case FR_INVALID_OBJECT:      return "INVALID_OBJECT";
        case FR_WRITE_PROTECTED:     return "WRITE_PROTECTED";
        case FR_INVALID_DRIVE:       return "INVALID_DRIVE";
        case FR_NOT_ENABLED:         return "NOT_ENABLED";
        case FR_NO_FILESYSTEM:       return "NO_FILESYSTEM";
        case FR_MKFS_ABORTED:        return "MKFS_ABORTED";
        case FR_TIMEOUT:             return "TIMEOUT";
        case FR_LOCKED:              return "LOCKED";
        case FR_NOT_ENOUGH_CORE:     return "NOT_ENOUGH_CORE";
        case FR_TOO_MANY_OPEN_FILES: return "TOO_MANY_OPEN_FILES";
        case FR_INVALID_PARAMETER:   return "INVALID_PARAMETER";
        default:                     return "UNKNOWN";
    }
}

/**
 * @brief  Format the volume, FAT32 preferred, FAT auto as fallback
 * @note   FAT32 keeps the volume readable on every host (some cameras and
 *         older players reject exFAT, and FAT16 caps out far too early).
 *         Cards below roughly 260 MB cannot host FAT32 at all, hence the
 *         fallback instead of a hard failure.
 */
static FRESULT app_format(void)
{
    MKFS_PARM opt;
    FRESULT   res;

    memset(&opt, 0, sizeof(opt));
    opt.fmt    = FM_FAT32;
    opt.n_fat  = 2U;
    opt.align  = 0U;        /* 0 = use the device's GET_BLOCK_SIZE hint */
    opt.n_root = 0U;
    opt.au_size = 0U;       /* 0 = let FatFs pick a legal cluster size */

    res = f_mkfs(s_drive, &opt, s_mkfs_work, sizeof(s_mkfs_work));
    PRINT_LOG(LOG_INFO, "[FAT ] f_mkfs(FAT32) -> %s\r\n", app_fres_str(res));

    if (res != FR_OK)
    {
        opt.fmt = FM_ANY;
        res = f_mkfs(s_drive, &opt, s_mkfs_work, sizeof(s_mkfs_work));
        PRINT_LOG(LOG_INFO, "[FAT ] f_mkfs(auto)  -> %s\r\n", app_fres_str(res));
    }
    return res;
}

/**
 * @brief  Write 8 KB, read it back, compare, delete
 * @retval 0 on success, negative on the failing step
 */
static int app_selftest(void)
{
    FIL     file;
    UINT    bw = 0U;
    UINT    br = 0U;
    FRESULT res;
    uint32_t round;
    uint32_t i;

    res = f_open(&file, APP_SELFTEST_FILE, FA_CREATE_ALWAYS | FA_WRITE);
    if (res != FR_OK)
    {
        PRINT_LOG(LOG_INFO, "[TEST] f_open(w) = %s\r\n", app_fres_str(res));
        return -1;
    }

    for (round = 0U; round < APP_SELFTEST_ROUND; round++)
    {
        for (i = 0U; i < APP_SELFTEST_CHUNK; i++)
        {
            s_st_wr[i] = (uint8_t)((round * 31U) + (i * 7U) + 0x5AU);
        }
        res = f_write(&file, s_st_wr, APP_SELFTEST_CHUNK, &bw);
        if ((res != FR_OK) || (bw != APP_SELFTEST_CHUNK))
        {
            PRINT_LOG(LOG_INFO, "[TEST] f_write = %s (%u/%u)\r\n",
                      app_fres_str(res), (unsigned int)bw, (unsigned int)APP_SELFTEST_CHUNK);
            (void)f_close(&file);
            return -2;
        }
    }

    if (f_close(&file) != FR_OK)
    {
        PRINT_LOG(LOG_ERROR, "[TEST] f_close(w) failed\r\n");
        return -3;
    }

    res = f_open(&file, APP_SELFTEST_FILE, FA_READ);
    if (res != FR_OK)
    {
        PRINT_LOG(LOG_INFO, "[TEST] f_open(r) = %s\r\n", app_fres_str(res));
        return -4;
    }

    for (round = 0U; round < APP_SELFTEST_ROUND; round++)
    {
        memset(s_st_rd, 0, sizeof(s_st_rd));

        res = f_read(&file, s_st_rd, APP_SELFTEST_CHUNK, &br);
        if ((res != FR_OK) || (br != APP_SELFTEST_CHUNK))
        {
            PRINT_LOG(LOG_INFO, "[TEST] f_read = %s (%u/%u)\r\n",
                      app_fres_str(res), (unsigned int)br, (unsigned int)APP_SELFTEST_CHUNK);
            (void)f_close(&file);
            return -5;
        }

        for (i = 0U; i < APP_SELFTEST_CHUNK; i++)
        {
            uint8_t expect = (uint8_t)((round * 31U) + (i * 7U) + 0x5AU);

            if (s_st_rd[i] != expect)
            {
                PRINT_LOG(LOG_ERROR, "[TEST] verify fail @ round %lu offset %lu: 0x%02X != 0x%02X\r\n",
                          (unsigned long)round, (unsigned long)i,
                          (unsigned int)s_st_rd[i], (unsigned int)expect);
                (void)f_close(&file);
                return -6;
            }
        }
    }

    (void)f_close(&file);

    if (f_unlink(APP_SELFTEST_FILE) != FR_OK)
    {
        PRINT_LOG(LOG_ERROR, "[TEST] f_unlink failed\r\n");
        return -7;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Boot                                                                     */
/* ------------------------------------------------------------------------ */
int app_init(void)
{
    const storage_info_t *info;
    const bsp_sdcard_info_t *card;
    FRESULT res;
    uint32_t t0;
    uint32_t elapsed;
    DWORD    nfree = 0U;
    FATFS   *pfs   = NULL;
    int      rc;

    (void)PRINT_LOG(LOG_INFO, "\r\n==============================================\r\n");
    (void)PRINT_LOG(LOG_INFO, " GMac NestHub :: SD Virtual Disk (MSC + FatFs)\r\n");
    (void)PRINT_LOG(LOG_INFO, " SDMMC1 4-bit / USB FS composite (MSC+CDC)\r\n");
    (void)PRINT_LOG(LOG_INFO, " SYSCLK %lu MHz  HCLK %lu MHz\r\n",
                    (unsigned long)(bsp_sysclk_hz() / 1000000U),
                    (unsigned long)(bsp_hclk_hz() / 1000000U));
    (void)PRINT_LOG(LOG_INFO, "==============================================\r\n");

    /* ---------- 1. SD card ---------- */
    bsp_led_poll();
    t0 = HAL_GetTick();
    rc = storage_init();
    elapsed = HAL_GetTick() - t0;

    if (rc != 0)
    {
        (void)PRINT_LOG(LOG_ERROR, "[SD  ] init FAILED (no card / no answer)\r\n");
        (void)PRINT_LOG(LOG_ERROR, "[BOOT] 存储不可用，USB 不启动\r\n");
        return -1;
    }

    info = storage_info();
    card = bsp_sdcard_info();
    (void)PRINT_LOG(LOG_INFO, "[SD  ] type=%s  csd=%lu\r\n",
                    bsp_sdcard_type_str(),
                    (unsigned long)card->card_version);
    (void)PRINT_LOG(LOG_INFO, "[SD  ] sectors=%lu  (%lu MiB)  init=%lu ms\r\n",
                    (unsigned long)info->sector_count,
                    (unsigned long)info->capacity_mb,
                    (unsigned long)card->init_ms);
    (void)PRINT_LOG(LOG_INFO, "[BOOT] sd ready in %lu ms\r\n", (unsigned long)elapsed);

    /* ---------- 2. Mount, format when needed ---------- */
    bsp_led_poll();
    t0  = HAL_GetTick();
    res = f_mount(&s_fs, s_drive, 1);
    (void)PRINT_LOG(LOG_INFO, "[FAT ] mount %s -> %s\r\n", s_drive, app_fres_str(res));

    if (res == FR_NO_FILESYSTEM)
    {
        (void)PRINT_LOG(LOG_WARN, "[FAT ] 卡内无 FatFs 文件系统，开始格式化 ...\r\n");
        res = app_format();
        if (res != FR_OK)
        {
            (void)PRINT_LOG(LOG_ERROR, "[BOOT] 格式化失败，USB 不启动\r\n");
            return -2;
        }
        res = f_mount(&s_fs, s_drive, 1);
        (void)PRINT_LOG(LOG_INFO, "[FAT ] remount %s -> %s\r\n", s_drive, app_fres_str(res));
    }
    elapsed = HAL_GetTick() - t0;

    if (res != FR_OK)
    {
        (void)PRINT_LOG(LOG_ERROR, "[BOOT] 挂载失败（%s），USB 不启动\r\n", app_fres_str(res));
        return -3;
    }

    if (f_getfree(s_drive, &nfree, &pfs) == FR_OK)
    {
        uint32_t clus_kb = (uint32_t)pfs->csize / 2U;   /* csize counts 512 B */
        uint32_t free_mb = (uint32_t)(((uint64_t)nfree * pfs->csize * 512U) >> 20);

        (void)PRINT_LOG(LOG_INFO, "[FAT ] FAT%u  cluster=%lu KB  free=%lu MiB  (%lu ms)\r\n",
                        (unsigned int)pfs->fs_type,
                        (unsigned long)clus_kb,
                        (unsigned long)free_mb,
                        (unsigned long)elapsed);
    }

    /* ---------- 3. Self test ---------- */
    bsp_led_poll();
    t0 = HAL_GetTick();
    rc = app_selftest();
    elapsed = HAL_GetTick() - t0;

    if (rc != 0)
    {
        (void)PRINT_LOG(LOG_ERROR, "[TEST] write/read 8KB verify -> FAIL rc=%d\r\n", rc);
        (void)PRINT_LOG(LOG_ERROR, "[BOOT] 自检失败，USB 不启动\r\n");
        return -4;
    }
    (void)PRINT_LOG(LOG_INFO, "[TEST] write/read 8KB verify -> PASS (%lu ms)\r\n",
                    (unsigned long)elapsed);

    /* ---------- 4. Hand the volume over to USB ---------- */
    (void)f_mount(NULL, s_drive, 0);
    (void)PRINT_LOG(LOG_INFO, "[FAT ] unmounted (卷交由 USB 主机独占)\r\n");

    (void)PRINT_LOG(LOG_INFO, "[USB ] starting composite device (MSC + CDC) ...\r\n");
    MX_USB_DEVICE_Init();

    /* Same cable carries a virtual COM port; the application currently echoes
     * whatever the host sends (see app_vcom.c). */
    vcom_init();

    (void)PRINT_LOG(LOG_INFO, "[USB ] ready: %lu MiB 可移动磁盘 + 虚拟串口\r\n",
                    (unsigned long)(((uint64_t)storage_sector_count() * STORAGE_SECTOR_SIZE) >> 20));
    return 0;
}

void app_poll(void)
{
    storage_poll();     /* nothing deferred for SD, keeps the loop symmetrical */
    vcom_poll();        /* virtual COM echo */
    bsp_led_poll();     /* run heartbeat: 500 ms toggle, main loop driven */
}
