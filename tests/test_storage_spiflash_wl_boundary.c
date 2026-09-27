#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_INVALID_ARG 2
#define ESP_ERR_INVALID_SIZE 3
#define ESP_ERR_INVALID_STATE 4
#define WL_INVALID_HANDLE (-1)
#define STORAGE_MEDIUM_TYPE_SPIFLASH 1
#define ESP_RETURN_ON_FALSE(condition, error, ...) \
    do { (void)TAG; if (!(condition)) return (error); } while (0)
#define ESP_RETURN_ON_ERROR(expression, ...) \
    do { int result = (expression); if (result != ESP_OK) return result; } while (0)

typedef int esp_err_t;
typedef int wl_handle_t;
typedef unsigned char BYTE;
typedef struct { uint32_t total_sectors, sector_size; } storage_info_t;
typedef struct {
    int type;
    esp_err_t (*mount)(BYTE);
    esp_err_t (*unmount)(void);
    esp_err_t (*read)(uint32_t, uint32_t, size_t, void *);
    esp_err_t (*write)(uint32_t, uint32_t, size_t, const void *);
    esp_err_t (*get_info)(storage_info_t *);
    void (*close)(void);
} storage_medium_t;

static uint8_t medium_bytes[16384];
static unsigned read_calls;
static unsigned write_calls;
static unsigned erase_calls;
static unsigned fail_read_at;
static unsigned fail_write_at;
static size_t erase_address;
static size_t erase_size;

static esp_err_t ff_diskio_register_wl_partition(BYTE drive, int handle)
{
    (void)drive;
    (void)handle;
    return ESP_OK;
}
static BYTE ff_diskio_get_pdrv_wl(int handle)
{
    (void)handle;
    return 0;
}
static void ff_diskio_clear_pdrv_wl(int handle) { (void)handle; }
static void f_mount(int fs, const char *drive, int force)
{
    (void)fs;
    (void)drive;
    (void)force;
}
static void ff_diskio_unregister(BYTE drive) { (void)drive; }
static size_t wl_sector_size(int handle) { (void)handle; return 512U; }
static size_t wl_size(int handle) { (void)handle; return sizeof(medium_bytes); }

static esp_err_t wl_erase_range(int handle, size_t address, size_t size)
{
    (void)handle;
    assert(address <= sizeof(medium_bytes));
    assert(size <= sizeof(medium_bytes) - address);
    erase_calls++;
    erase_address = address;
    erase_size = size;
    memset(medium_bytes + address, 0xff, size);
    return ESP_OK;
}

/* Model the pinned WL page remap error only when one call crosses a page. */
static esp_err_t wl_read(int handle, size_t address, void *dest, size_t size)
{
    (void)handle;
    assert(address <= sizeof(medium_bytes));
    assert(size <= sizeof(medium_bytes) - address);
    read_calls++;
    if (read_calls == fail_read_at) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t prefix = 4096U - address % 4096U;
    if (size > prefix) {
        memcpy(dest, medium_bytes + address, prefix);
        memcpy((uint8_t *)dest + prefix,
               medium_bytes + address - 4096U + prefix, size - prefix);
    } else {
        memcpy(dest, medium_bytes + address, size);
    }
    return ESP_OK;
}

static esp_err_t wl_write(int handle, size_t address, const void *src,
                          size_t size)
{
    (void)handle;
    assert(address <= sizeof(medium_bytes));
    assert(size <= sizeof(medium_bytes) - address);
    write_calls++;
    if (write_calls == fail_write_at) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t prefix = 4096U - address % 4096U;
    if (size > prefix) {
        memcpy(medium_bytes + address, src, prefix);
        memcpy(medium_bytes + address - 4096U + prefix,
               (const uint8_t *)src + prefix, size - prefix);
    } else {
        memcpy(medium_bytes + address, src, size);
    }
    return ESP_OK;
}

#include "production_flash.inc"

int main(void)
{
    const storage_medium_t *medium = NULL;
    uint8_t readback[4096];
    uint8_t payload[4096];

    assert(storage_spiflash_open_medium(1, &medium) == ESP_OK);
    assert(medium != NULL);
    for (size_t i = 0; i < sizeof(medium_bytes); i++) {
        medium_bytes[i] = (uint8_t)(i * 37U + i / 512U);
    }
    /* LBA 6 begins 3 KiB into a 4 KiB WL page. */
    assert(medium->read(6U, 0U, sizeof(readback), readback) == ESP_OK);
    assert(memcmp(readback, medium_bytes + 3072U, sizeof(readback)) == 0);
    assert(read_calls == 8U);

    /* A non-sector-aligned offset must stop at the next 512-byte boundary. */
    assert(medium->read(6U, 128U, 1500U, readback) == ESP_OK);
    assert(memcmp(readback, medium_bytes + 3200U, 1500U) == 0);
    assert(read_calls == 12U);

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)(i * 19U + 7U);
    }
    assert(medium->write(6U, 0U, sizeof(payload), payload) == ESP_OK);
    assert(erase_calls == 1U && erase_address == 3072U &&
           erase_size == sizeof(payload));
    assert(memcmp(medium_bytes + 3072U, payload, sizeof(payload)) == 0);
    assert(write_calls == 8U);

    assert(medium->write(6U, 128U, 1500U, payload) == ESP_OK);
    assert(erase_calls == 2U && erase_address == 3200U &&
           erase_size == 1500U);
    assert(memcmp(medium_bytes + 3200U, payload, 1500U) == 0);
    assert(write_calls == 12U);

    fail_read_at = read_calls + 3U;
    assert(medium->read(6U, 0U, sizeof(readback), readback) ==
           ESP_ERR_INVALID_STATE);
    assert(read_calls == fail_read_at);

    fail_write_at = write_calls + 3U;
    assert(medium->write(6U, 0U, sizeof(payload), payload) ==
           ESP_ERR_INVALID_STATE);
    assert(write_calls == fail_write_at);
    assert(erase_calls == 3U && erase_address == 3072U &&
           erase_size == sizeof(payload));
    return 0;
}
