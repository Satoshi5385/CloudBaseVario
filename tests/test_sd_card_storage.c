#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_INVALID_STATE 0x103
#include "platform/sd_card_storage.h"
#define FF_VOLUMES 3
#define FF_DRV_NOT_USED 0xff
#define SPI2_HOST 2
#define SPI_DMA_CH_AUTO 3
#define GPIO_NUM_NC -1
#define GPIO_MODE_INPUT 1
#define GPIO_MODE_OUTPUT 2
#define GPIO_PULLUP_DISABLE 0
#define GPIO_PULLDOWN_DISABLE 0
#define GPIO_INTR_DISABLE 0
#define PIN_SD_CS 10
#define PIN_SD_MOSI 11
#define PIN_SD_CLK 12
#define PIN_SD_MISO 13
#define PIN_SD_DET 41
#define SDMMC_FREQ_DEFAULT 20000
typedef uint8_t BYTE;
typedef int sdspi_dev_handle_t;
typedef struct { int slot; uint32_t max_freq_khz; } sdmmc_host_t;
typedef struct { sdmmc_host_t host; } sdmmc_card_t;
typedef struct { int host_id, gpio_cs, gpio_cd; } sdspi_device_config_t;
typedef struct { int unused; } FATFS;
typedef enum { FR_OK, FR_NO_FILESYSTEM, FR_INT_ERR } FRESULT;
typedef struct {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;
typedef struct {
    int mosi_io_num, miso_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num;
    uint32_t max_transfer_sz;
} spi_bus_config_t;
typedef struct { const char *base_path, *fat_drive; size_t max_files; } esp_vfs_fat_conf_t;
#define SDSPI_HOST_DEFAULT() { .slot = SPI2_HOST, .max_freq_khz = SDMMC_FREQ_DEFAULT }
#define SDSPI_DEVICE_CONFIG_DEFAULT() { .host_id = SPI2_HOST, .gpio_cs = -1, .gpio_cd = -1 }

enum failure { NONE, DETECT, BUS, HOST, DEVICE, CARD, DRIVE, VFS, MOUNT,
               UNMOUNT, UNREGISTER, REMOVE, CS, FREE_BUS };
static enum failure failure;
static bool absent, bus_owned, device_owned, disk_owned, vfs_owned, fat_owned;
static bool cs_output;
static int bus_calls, release_calls, unmount_calls;
static FATFS filesystem;

static void fake_log(const char *tag, const char *format, ...) {
    (void)tag;
    (void)format;
}
#define ESP_LOGI(...) fake_log(__VA_ARGS__)
#define ESP_LOGW(...) fake_log(__VA_ARGS__)
static const char *esp_err_to_name(esp_err_t error) { (void)error; return "fake"; }

static esp_err_t gpio_config(const gpio_config_t *config) {
    assert(config->pin_bit_mask == (UINT64_C(1) << PIN_SD_DET));
    assert(config->mode == GPIO_MODE_INPUT && config->pull_up_en == 0);
    assert(config->pull_down_en == 0 && config->intr_type == GPIO_INTR_DISABLE);
    return failure == DETECT ? ESP_FAIL : ESP_OK;
}
static int gpio_get_level(int pin) { assert(pin == PIN_SD_DET); return absent; }
static esp_err_t gpio_set_level(int pin, int level) {
    assert(pin == PIN_SD_CS && level == 1);
    return failure == CS ? ESP_FAIL : ESP_OK;
}
static esp_err_t gpio_set_direction(int pin, int direction) {
    assert(pin == PIN_SD_CS && direction == GPIO_MODE_OUTPUT);
    cs_output = true;
    return ESP_OK;
}
static esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *config, int dma) {
    assert(host == SPI2_HOST && dma == SPI_DMA_CH_AUTO);
    assert(config->mosi_io_num == 11 && config->miso_io_num == 13);
    assert(config->sclk_io_num == 12 && config->quadwp_io_num == -1);
    assert(config->quadhd_io_num == -1 && config->max_transfer_sz == 4096);
    bus_calls++;
    if (failure == BUS) return ESP_ERR_INVALID_STATE;
    assert(!bus_owned);
    bus_owned = true;
    return ESP_OK;
}
static esp_err_t spi_bus_free(int host) {
    assert(host == SPI2_HOST && bus_owned && !device_owned && cs_output);
    if (failure == FREE_BUS) return ESP_FAIL;
    bus_owned = false;
    release_calls++;
    return ESP_OK;
}
static esp_err_t sdspi_host_init(void) { return failure == HOST ? ESP_FAIL : ESP_OK; }
static esp_err_t sdspi_host_init_device(const sdspi_device_config_t *config,
                                      sdspi_dev_handle_t *device) {
    assert(config->host_id == SPI2_HOST && config->gpio_cs == PIN_SD_CS);
    assert(config->gpio_cd == -1 && bus_owned && !device_owned);
    cs_output = false;
    if (failure == DEVICE) return ESP_FAIL;
    *device = 77; /* Deliberately different from the SPI host index. */
    device_owned = true;
    return ESP_OK;
}
static esp_err_t sdspi_host_remove_device(sdspi_dev_handle_t device) {
    assert(device == 77 && device_owned && !disk_owned && !vfs_owned);
    if (failure == REMOVE) return ESP_FAIL;
    device_owned = false;
    cs_output = false; /* IDF resets the CS pad to input when removing a device. */
    release_calls++;
    return ESP_OK;
}
static esp_err_t sdmmc_card_init(const sdmmc_host_t *host, sdmmc_card_t *card) {
    assert(device_owned && host->slot == 77 && host->max_freq_khz == 20000);
    card->host = *host;
    return failure == CARD ? ESP_FAIL : ESP_OK;
}
static esp_err_t ff_diskio_get_drive(BYTE *drive) {
    if (failure == DRIVE) return ESP_ERR_NOT_FOUND;
    *drive = 2; /* The existing Flash and PSRAM already own drives 0 and 1. */
    return ESP_OK;
}
static void ff_diskio_register_sdmmc(BYTE drive, sdmmc_card_t *card) {
    assert(drive == 2 && card->host.slot == 77 && !disk_owned);
    disk_owned = true;
}
static void ff_sdmmc_set_disk_status_check(BYTE drive, bool enabled) {
    assert(drive == 2 && !enabled);
}
static void ff_diskio_unregister(BYTE drive) {
    assert(drive == 2 && disk_owned && !vfs_owned && !fat_owned);
    disk_owned = false;
    release_calls++;
}
static esp_err_t esp_vfs_fat_register(const esp_vfs_fat_conf_t *config, FATFS **fs) {
    assert(strcmp(config->base_path, "/sdcard") == 0);
    assert(strcmp(config->fat_drive, "2:") == 0 && config->max_files == 1);
    assert(disk_owned && !vfs_owned);
    if (failure == VFS) return ESP_FAIL;
    vfs_owned = true;
    *fs = &filesystem;
    return ESP_OK;
}
static esp_err_t esp_vfs_fat_unregister_path(const char *path) {
    assert(strcmp(path, "/sdcard") == 0 && vfs_owned && !fat_owned);
    if (failure == UNREGISTER) return ESP_FAIL;
    vfs_owned = false;
    release_calls++;
    return ESP_OK;
}
static FRESULT f_mount(FATFS *fs, const char *drive, unsigned mount_now) {
    assert(strcmp(drive, "2:") == 0 && disk_owned && vfs_owned);
    if (fs != NULL) {
        assert(fs == &filesystem && mount_now == 1);
        fat_owned = true; /* FatFs attaches the work area even if mounting fails. */
        return failure == MOUNT ? FR_NO_FILESYSTEM : FR_OK;
    }
    assert(mount_now == 0 && fat_owned);
    unmount_calls++;
    if (failure == UNMOUNT) return FR_INT_ERR;
    fat_owned = false;
    return FR_OK;
}
#include "production_sd.inc"

typedef int BaseType_t;
typedef int UBaseType_t;
typedef void *TaskHandle_t;
#define STARTUP_SD_TASK_STACK_BYTES 4096
#define STARTUP_SD_TASK_PRIORITY 1
#define STARTUP_PREP_TASK_CORE 0
#define STARTUP_PREPARATION_WAIT_MS 250
#define pdPASS 1
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
static bool task_failure, notified;
static int watchdog_feeds, wait_count;
static void (*pending_task)(void *);
static void *pending_context;
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return (void *)&watchdog_feeds; }
static BaseType_t xTaskCreatePinnedToCore(void (*task)(void *), const char *name,
    unsigned stack, void *context, UBaseType_t priority, void *handle, BaseType_t core) {
    assert(strcmp(name, "startup_sd") == 0 && stack == 4096 && priority == 1);
    assert(handle == NULL && core == 0);
    if (task_failure) return 0;
    pending_task = task;
    pending_context = context;
    return pdPASS;
}
static void xTaskNotifyGive(TaskHandle_t waiter) {
    assert(waiter == xTaskGetCurrentTaskHandle());
    notified = true;
}
static unsigned ulTaskNotifyTake(int clear, unsigned wait_ms) {
    assert(clear == pdTRUE && wait_ms == 250);
    wait_count++;
    if (wait_count == 3) pending_task(pending_context);
    if (!notified) return 0;
    notified = false;
    return 1;
}
static void vTaskDelete(void *task) { assert(task == NULL); }
static void feed_startup_watchdog(void) { watchdog_feeds++; }
#include "production_startup_sd.inc"

static void reset(void) {
    failure = NONE;
    assert(sd_card_storage_deinit() == ESP_OK);
    assert(!bus_owned && !device_owned && !disk_owned && !vfs_owned && !fat_owned);
    absent = false;
    bus_calls = release_calls = unmount_calls = 0;
    task_failure = notified = false;
    watchdog_feeds = wait_count = 0;
}
static void test_absence_and_initialization_failures(void) {
    reset();
    sd_card_boot_diagnostics_t diagnostics = {0};
    sd_card_storage_get_boot_diagnostics(NULL);
    absent = true;
    assert(sd_card_storage_init() == ESP_ERR_NOT_FOUND && bus_calls == 0);
    sd_card_storage_get_boot_diagnostics(&diagnostics);
    assert(diagnostics.checked && !diagnostics.inserted);
    assert(diagnostics.detect_level == 1 && !diagnostics.mounted_at_boot);
    assert(diagnostics.init_error == ESP_ERR_NOT_FOUND);
    for (enum failure step = DETECT; step <= MOUNT; step++) {
        reset();
        failure = step;
        assert(sd_card_storage_init() != ESP_OK);
        sd_card_storage_get_boot_diagnostics(&diagnostics);
        assert(diagnostics.checked && diagnostics.init_error != ESP_OK);
        assert(!diagnostics.mounted_at_boot);
        if (step == CARD) assert(strcmp(diagnostics.stage, "card initialization") == 0);
        if (step == MOUNT) assert(diagnostics.fat_result == FR_NO_FILESYSTEM);
        assert(!bus_owned && !device_owned && !disk_owned && !vfs_owned && !fat_owned);
        failure = NONE;
        int releases = release_calls;
        assert(sd_card_storage_deinit() == ESP_OK && release_calls == releases);
        assert(sd_card_storage_init() == ESP_OK); /* Failure did not poison a later init. */
    }
}
static void test_mount_and_boot_diagnostics(void) {
    reset();
    sd_card_boot_diagnostics_t diagnostics = {0};
    assert(sd_card_storage_init() == ESP_OK);
    assert(sd_card_storage_init() == ESP_OK && bus_calls == 1);
    sd_card_storage_get_boot_diagnostics(&diagnostics);
    assert(diagnostics.checked && diagnostics.detect_level == 0 && diagnostics.inserted);
    assert(diagnostics.mounted_at_boot && diagnostics.init_error == ESP_OK);
    assert(diagnostics.fat_result == FR_OK && strcmp(diagnostics.stage, "ready") == 0);
    assert(fat_owned && bus_owned && unmount_calls == 0);
    assert(sd_card_storage_deinit() == ESP_OK && unmount_calls == 1 && cs_output);
    sd_card_storage_get_boot_diagnostics(&diagnostics);
    assert(diagnostics.mounted_at_boot && diagnostics.init_error == ESP_OK);
    int releases = release_calls;
    assert(sd_card_storage_deinit() == ESP_OK && release_calls == releases);
    assert(sd_card_storage_init() == ESP_OK && fat_owned);
}
static void test_cleanup_retries(void) {
    for (enum failure step = UNMOUNT; step <= FREE_BUS; step++) {
        reset();
        assert(sd_card_storage_init() == ESP_OK);
        failure = step;
        assert(sd_card_storage_deinit() != ESP_OK);
        failure = NONE;
        assert(sd_card_storage_deinit() == ESP_OK);
        assert(!bus_owned && !device_owned && !disk_owned && !vfs_owned && !fat_owned);
        assert(cs_output);
        int releases = release_calls;
        assert(sd_card_storage_deinit() == ESP_OK && release_calls == releases);
    }
}
static void test_startup_task_and_watchdog(void) {
    reset();
    task_failure = true;
    initialize_startup_sd_storage();
    assert(bus_calls == 0 && !bus_owned);
    reset();
    initialize_startup_sd_storage();
    assert(fat_owned && bus_owned);
    assert(watchdog_feeds == 3 && wait_count == 3);
    reset();
    absent = true;
    initialize_startup_sd_storage();
    assert(bus_calls == 0 && !fat_owned && watchdog_feeds == 3);
    reset();
    failure = MOUNT;
    initialize_startup_sd_storage();
    assert(!bus_owned && !fat_owned && watchdog_feeds == 3);
}
int main(void) {
    test_absence_and_initialization_failures();
    test_mount_and_boot_diagnostics();
    test_cleanup_retries();
    test_startup_task_and_watchdog();
    reset();
    puts("SD lifecycle and startup task tests passed");
    return 0;
}
