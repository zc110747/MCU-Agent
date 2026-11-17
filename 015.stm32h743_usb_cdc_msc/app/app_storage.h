/**
 ******************************************************************************
 * @file    app_storage.h
 * @brief   512-byte sector layer handed to FatFs and to USB MSC.
 *
 * The NAND variant of this project needed a full FTL here (bad blocks, logical
 * block mapping, copy-on-write relocation, write cache) because NAND cannot be
 * rewritten in place. An SD card already presents a 512-byte random-access
 * medium with its own controller handling wear levelling and bad blocks, so
 * this layer is reduced to a thin, policy-free wrapper:
 *
 *   - it owns the "is the medium usable" state that MSC and FatFs ask about,
 *   - it keeps the counters the boot log prints,
 *   - writes complete on the card before storage_write() returns, which is why
 *     storage_flush() has nothing to flush (kept for the MSC SYNCHRONIZE CACHE
 *     path and for API symmetry with the NAND build).
 ******************************************************************************
 */

#ifndef __APP_STORAGE_H__
#define __APP_STORAGE_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/** Logical sector size (USB MSC / FatFs both use 512 B). */
#define STORAGE_SECTOR_SIZE 512U

typedef struct
{
    uint32_t sector_count;     /* total 512 B sectors                 */
    uint32_t capacity_mb;
    uint32_t init_ms;          /* card identification time            */
    uint32_t read_sectors;
    uint32_t write_sectors;
    uint32_t error_count;      /* failed transfers                    */
    uint32_t recover_count;    /* card re-initialisations             */
    uint32_t flush_count;      /* MSC SYNCHRONIZE CACHE requests      */
} storage_info_t;

/**
 * @brief  Bring up the SD card
 * @retval 0 on success, -1 when no card answers
 */
int storage_init(void);

/** @brief Total number of 512-byte sectors (0 when unavailable). */
uint32_t storage_sector_count(void);

/** @brief Read sectors; 0 on success. */
int storage_read(uint32_t lba, uint8_t *buf, uint32_t count);

/** @brief Write sectors, completes on the medium; 0 on success. */
int storage_write(uint32_t lba, const uint8_t *buf, uint32_t count);

/** @brief Commit any pending data (no-op for SD, see file header). */
int storage_flush(void);

/** @brief Background maintenance hook, called from the main loop. */
void storage_poll(void);

/** @brief 1 when the medium is ready for I/O. */
int storage_is_ready(void);

/** @brief Last error code (-1 = not initialised, -2 = transfer failure). */
int storage_last_error(void);

/** @brief Runtime counters for the boot log. */
const storage_info_t *storage_info(void);

#ifdef __cplusplus
}
#endif

#endif /* __APP_STORAGE_H__ */
