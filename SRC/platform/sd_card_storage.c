#include "platform/sd_card_storage.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "sdmmc_cmd.h"
#include "platform/board.h"

#define SD_CARD_SPI_HOST SPI2_HOST
#define SD_CARD_MAX_TRANSFER_BYTES UINT32_C(4096)
#define SD_CARD_MAX_OPEN_FILES 1U
#define SD_CARD_MOUNT_PATH "/sdcard"

_Static_assert(FF_VOLUMES >= 3, "SD, configuration and PSRAM require three FAT volumes");
_Static_assert(FF_VOLUMES <= 10, "FAT drive path requires a single decimal digit");

static const char *TAG = "sd_card";
/* Startup owns initialization; shutdown takes ownership only
 * after startup completes. No runtime SD clients or hot-plug handling exist yet. */
static sdmmc_card_t sd_card;
static sdspi_dev_handle_t sd_device;
static bool sd_bus_initialized;
static bool sd_device_initialized;
static bool sd_cs_restore_needed;
static bool sd_vfs_registered;
static bool sd_fat_attached;
static bool sd_mounted;
static BYTE sd_drive = FF_DRV_NOT_USED;
static char sd_drive_path[] = "0:";
/* Written only during serialized boot, before the console and normal workers
 * start. Keep boot evidence intact when shutdown later releases the card. */
static sd_card_boot_diagnostics_t sd_boot_diagnostics = {
    .detect_level = -1,
    .init_error = ESP_ERR_INVALID_STATE,
    .stage = "not_started",
};

void sd_card_storage_get_boot_diagnostics(sd_card_boot_diagnostics_t *diagnostics) {
    if (diagnostics != NULL) {
        *diagnostics = sd_boot_diagnostics;
    }
}

esp_err_t sd_card_storage_deinit(void) {
    esp_err_t ret = ESP_OK;

    if (sd_fat_attached) {
        FRESULT result = f_mount(NULL, sd_drive_path, 0U);

        if (result != FR_OK) {
            ESP_LOGW(TAG, "unmount failed: fat_result=%d", (int) result);
            return ESP_FAIL;
        }
        sd_fat_attached = false;
        sd_mounted = false;
    }
    if (sd_vfs_registered) {
        ret = esp_vfs_fat_unregister_path(SD_CARD_MOUNT_PATH);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "VFS unregister failed: %s", esp_err_to_name(ret));
            return ret;
        }
        sd_vfs_registered = false;
    }
    if (sd_drive != FF_DRV_NOT_USED) {
        ff_diskio_unregister(sd_drive);
        sd_drive = FF_DRV_NOT_USED;
    }
    if (sd_device_initialized) {
        ret = sdspi_host_remove_device(sd_device);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SD device release failed: %s", esp_err_to_name(ret));
            return ret;
        }
        sd_device_initialized = false;
    }
    if (sd_cs_restore_needed) {
        ret = gpio_set_level(PIN_SD_CS, 1U);
        if (ret == ESP_OK) {
            ret = gpio_set_direction(PIN_SD_CS, GPIO_MODE_OUTPUT);
        }
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "CS deselection failed: %s", esp_err_to_name(ret));
            return ret;
        }
        sd_cs_restore_needed = false;
    }
    if (sd_bus_initialized) {
        ret = spi_bus_free(SD_CARD_SPI_HOST);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SPI bus release failed: %s", esp_err_to_name(ret));
            return ret;
        }
        sd_bus_initialized = false;
    }
    return ret;
}

esp_err_t sd_card_storage_init(void) {
    gpio_config_t detect_config = {
        .pin_bit_mask = UINT64_C(1) << PIN_SD_DET,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    spi_bus_config_t bus_config = {
        .mosi_io_num = PIN_SD_MOSI,
        .miso_io_num = PIN_SD_MISO,
        .sclk_io_num = PIN_SD_CLK,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = SD_CARD_MAX_TRANSFER_BYTES,
    };
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    sdspi_device_config_t device_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    esp_vfs_fat_conf_t vfs_config = {
        .base_path = SD_CARD_MOUNT_PATH,
        .fat_drive = sd_drive_path,
        .max_files = SD_CARD_MAX_OPEN_FILES,
    };
    FATFS *filesystem = NULL;
    FRESULT fat_result = FR_OK;
    const char *stage = "detect GPIO";
    esp_err_t ret = ESP_OK;

    if (sd_mounted) {
        return ESP_OK;
    }
    if (sd_bus_initialized || sd_cs_restore_needed ||
        sd_vfs_registered || sd_drive != FF_DRV_NOT_USED) {
        return ESP_ERR_INVALID_STATE;
    }
    sd_boot_diagnostics = (sd_card_boot_diagnostics_t) {
        .checked = true,
        .detect_level = -1,
        .init_error = ESP_ERR_INVALID_STATE,
        .stage = stage,
    };
    ret = gpio_config(&detect_config);
    if (ret != ESP_OK) {
        goto fail;
    }
    sd_boot_diagnostics.detect_level = gpio_get_level(PIN_SD_DET);
    if (sd_boot_diagnostics.detect_level != 0) {
        sd_boot_diagnostics.init_error = ESP_ERR_NOT_FOUND;
        ESP_LOGI(TAG, "card absent; SD initialization skipped");
        return ESP_ERR_NOT_FOUND;
    }
    sd_boot_diagnostics.inserted = true;
    ESP_LOGI(TAG, "card detected");
    stage = "SPI bus initialization";
    ret = spi_bus_initialize(SD_CARD_SPI_HOST, &bus_config, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        goto fail;
    }
    sd_bus_initialized = true;
    stage = "SD host initialization";
    ret = sdspi_host_init();
    if (ret != ESP_OK) {
        goto fail;
    }
    device_config.host_id = SD_CARD_SPI_HOST;
    device_config.gpio_cs = PIN_SD_CS;
    /* Detect once explicitly above. Leaving gpio_cd unset also preserves the
     * board's external pull-up instead of enabling the SDK's internal pull-up. */
    stage = "SD device initialization";
    sd_cs_restore_needed = true;
    ret = sdspi_host_init_device(&device_config, &sd_device);
    if (ret != ESP_OK) {
        goto fail;
    }
    sd_device_initialized = true;
    host.slot = sd_device;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    stage = "card initialization";
    ret = sdmmc_card_init(&host, &sd_card);
    if (ret != ESP_OK) {
        goto fail;
    }
    stage = "FAT drive allocation";
    ret = ff_diskio_get_drive(&sd_drive);
    if (ret != ESP_OK) {
        goto fail;
    }
    sd_drive_path[0] = (char) ('0' + sd_drive);
    ff_diskio_register_sdmmc(sd_drive, &sd_card);
    ff_sdmmc_set_disk_status_check(sd_drive, false);
    /* Mount in explicit stages so every failure releases the actual SD device
     * handle, rather than the SPI host index. SDK allocations are bounded by one
     * volume and SD_CARD_MAX_OPEN_FILES, and are freed by deinit. Never format. */
    stage = "FAT VFS registration";
    ret = esp_vfs_fat_register(&vfs_config, &filesystem);
    if (ret != ESP_OK) {
        goto fail;
    }
    sd_vfs_registered = true;
    sd_fat_attached = true;
    stage = "FAT mount";
    fat_result = f_mount(filesystem, sd_drive_path, 1U);
    sd_boot_diagnostics.fat_result = (int32_t) fat_result;
    if (fat_result != FR_OK) {
        ESP_LOGW(TAG, "FAT mount rejected: fat_result=%d (no formatting)",
                 (int) fat_result);
        ret = ESP_FAIL;
        goto fail;
    }
    sd_mounted = true;
    sd_boot_diagnostics.mounted_at_boot = true;
    sd_boot_diagnostics.init_error = ESP_OK;
    sd_boot_diagnostics.stage = "ready";
    ESP_LOGI(TAG, "mounted at " SD_CARD_MOUNT_PATH);
    return ESP_OK;

fail:
    sd_boot_diagnostics.init_error = ret;
    sd_boot_diagnostics.stage = stage;
    ESP_LOGW(TAG, "%s failed: %s; normal startup continues", stage, esp_err_to_name(ret));
    (void) sd_card_storage_deinit();
    return ret;
}

