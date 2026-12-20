#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    bool checked;
    bool inserted;
    bool mounted_at_boot;
    int32_t detect_level;
    int32_t fat_result;
    esp_err_t init_error;
    const char *stage;
} sd_card_boot_diagnostics_t;

/**
 * @brief Copy the retained boot result after serialized SD startup completes.
 * Shutdown does not overwrite this snapshot. NULL is allowed and ignored.
 */
void sd_card_storage_get_boot_diagnostics(sd_card_boot_diagnostics_t *diagnostics);

/**
 * @brief Check the boot-time card detect input and mount FAT at /sdcard.
 * Call once during serialized startup, before normal workers start. A mounted
 * card remains mounted. Returns ESP_ERR_NOT_FOUND for an absent card.
 */
esp_err_t sd_card_storage_init(void);

/**
 * @brief Unmount the card and release its SD device and SPI bus before power off.
 * No files may be open and initialization must have finished. Safe to repeat or
 * call without initialization. Returns the first cleanup error; retry is allowed.
 */
esp_err_t sd_card_storage_deinit(void);
