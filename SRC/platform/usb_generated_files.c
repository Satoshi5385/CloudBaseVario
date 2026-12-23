#include "platform/usb_generated_files.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_core_dump.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "domain/board_info.h"
#include "domain/firmware_metadata.h"
#include "platform/board.h"
#include "platform/board_identity_storage.h"
#include "platform/firmware_auth.h"
#include "platform/watchdog_service.h"

#define INFO_FILENAME "INFO.TXT"
#define CRASH_REPORT_FILENAME "CRASH.TXT"
#define CRASH_DUMP_FILENAME "COREDUMP.BIN"
#define SETTING_EDITOR_FILENAME "setting_editor.html"
#define GENERATED_FILE_IO_CHUNK_BYTES UINT32_C(4096)

static const char *TAG = "usb_device";
extern const uint8_t setting_editor_html_start[]
    asm("_binary_setting_editor_html_start");
extern const uint8_t setting_editor_html_end[]
    asm("_binary_setting_editor_html_end");

/* Only the serialized volume initialization path uses these buffers. */
static uint8_t generated_file_io_buffer[GENERATED_FILE_IO_CHUNK_BYTES];
static esp_core_dump_summary_t crash_summary;
static char crash_report[1024];

static esp_err_t generated_file_matches(
    const char *vfs_path, const uint8_t *contents, size_t content_length,
    usb_storage_progress_cb_t progress_cb, void *progress_arg,
    bool *matches) {
    FILE *file;
    size_t offset = 0U;
    esp_err_t result = ESP_OK;

    if (matches == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *matches = false;
    errno = 0;
    file = fopen(vfs_path, "rb");
    if (file == NULL) {
        if (errno == ENOENT) {
            return ESP_OK;
        }
        ESP_LOGE(TAG, "%s comparison open failed: errno=%d", vfs_path,
                 errno);
        return ESP_FAIL;
    }

    *matches = true;
    while (offset < content_length) {
        size_t remaining = content_length - offset;
        size_t chunk_size = remaining;
        size_t read_size;

        if (chunk_size > sizeof(generated_file_io_buffer)) {
            chunk_size = sizeof(generated_file_io_buffer);
        }
        read_size = fread(generated_file_io_buffer, 1U, chunk_size, file);
        report_storage_progress(progress_cb, progress_arg);
        if (read_size != chunk_size) {
            if (ferror(file)) {
                ESP_LOGE(TAG, "%s comparison read failed", vfs_path);
                result = ESP_FAIL;
            }
            *matches = false;
            break;
        }
        if (memcmp(generated_file_io_buffer, contents + offset,
                   chunk_size) != 0) {
            *matches = false;
            break;
        }
        offset += chunk_size;
    }
    if (result == ESP_OK && *matches) {
        int trailing_byte = fgetc(file);

        report_storage_progress(progress_cb, progress_arg);
        if (trailing_byte != EOF) {
            *matches = false;
        } else if (ferror(file)) {
            ESP_LOGE(TAG, "%s trailing-byte check failed", vfs_path);
            *matches = false;
            result = ESP_FAIL;
        }
    }
    if (fclose(file) != 0 && result == ESP_OK) {
        ESP_LOGE(TAG, "%s comparison close failed", vfs_path);
        result = ESP_FAIL;
    }
    report_storage_progress(progress_cb, progress_arg);
    return result;
}

static esp_err_t write_read_only_file(const char *base_path, BYTE pdrv,
                                      const char *filename,
                                      const uint8_t *contents,
                                      size_t content_length,
                                      usb_storage_progress_cb_t progress_cb,
                                      void *progress_arg) {
    char fat_path[GENERATED_FILE_PATH_CAPACITY] = {0};
    char vfs_path[GENERATED_FILE_PATH_CAPACITY] = {0};
    FRESULT attribute_result;
    FILE *file;
    int path_length;
    size_t offset = 0U;
    bool matches = false;
    esp_err_t ret;

    if (filename == NULL || filename[0] == '\0' || contents == NULL ||
        content_length == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (base_path == NULL || pdrv > 9U) {
        return ESP_ERR_INVALID_STATE;
    }
    path_length = snprintf(fat_path, sizeof(fat_path), "%u:/%s",
                           (unsigned int) pdrv, filename);
    if (path_length <= 0 || (size_t) path_length >= sizeof(fat_path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    path_length = snprintf(vfs_path, sizeof(vfs_path), "%s/%s",
                           base_path, filename);
    if (path_length <= 0 || (size_t) path_length >= sizeof(vfs_path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    ret = generated_file_matches(vfs_path, contents, content_length,
                                 progress_cb, progress_arg, &matches);
    if (ret != ESP_OK) {
        return ret;
    }
    if (matches) {
        report_storage_progress(progress_cb, progress_arg);
        attribute_result = f_chmod(fat_path, AM_RDO, AM_RDO);
        report_storage_progress(progress_cb, progress_arg);
        if (attribute_result != FR_OK) {
            ESP_LOGE(TAG, "%s read-only attribute set failed: %d", filename,
                     (int) attribute_result);
            return ESP_FAIL;
        }
        return ESP_OK;
    }

    report_storage_progress(progress_cb, progress_arg);
    attribute_result = f_chmod(fat_path, 0U, AM_RDO);
    report_storage_progress(progress_cb, progress_arg);
    if (attribute_result != FR_OK && attribute_result != FR_NO_FILE) {
        ESP_LOGE(TAG, "%s read-only attribute clear failed: %d", filename,
                 (int) attribute_result);
        return ESP_FAIL;
    }

    file = fopen(vfs_path, "wb");
    if (file == NULL) {
        ESP_LOGE(TAG, "%s create failed", filename);
        return ESP_FAIL;
    }
    while (offset < content_length) {
        size_t remaining = content_length - offset;
        size_t chunk_size = remaining;

        if (chunk_size > GENERATED_FILE_IO_CHUNK_BYTES) {
            chunk_size = GENERATED_FILE_IO_CHUNK_BYTES;
        }
        report_storage_progress(progress_cb, progress_arg);
        if (fwrite(contents + offset, 1U, chunk_size, file) != chunk_size) {
            ESP_LOGE(TAG, "%s write failed", filename);
            (void) fclose(file);
            return ESP_FAIL;
        }
        offset += chunk_size;
        report_storage_progress(progress_cb, progress_arg);
    }
    report_storage_progress(progress_cb, progress_arg);
    if (fflush(file) != 0) {
        ESP_LOGE(TAG, "%s flush failed", filename);
        (void) fclose(file);
        return ESP_FAIL;
    }
    report_storage_progress(progress_cb, progress_arg);
    if (fsync(fileno(file)) != 0) {
        ESP_LOGE(TAG, "%s sync failed", filename);
        (void) fclose(file);
        return ESP_FAIL;
    }
    report_storage_progress(progress_cb, progress_arg);
    if (fclose(file) != 0) {
        ESP_LOGE(TAG, "%s close failed", filename);
        return ESP_FAIL;
    }

    report_storage_progress(progress_cb, progress_arg);
    attribute_result = f_chmod(fat_path, AM_RDO, AM_RDO);
    report_storage_progress(progress_cb, progress_arg);
    if (attribute_result != FR_OK) {
        ESP_LOGE(TAG, "%s read-only attribute set failed: %d", filename,
                 (int) attribute_result);
        return ESP_FAIL;
    }
    return ESP_OK;
}

const char *usb_device_crash_dump_state_name(usb_crash_dump_state_t state) {
    switch (state) {
        case USB_CRASH_DUMP_NONE: return "NONE";
        case USB_CRASH_DUMP_VALID: return "VALID";
        case USB_CRASH_DUMP_CORRUPT: return "CORRUPT";
        case USB_CRASH_DUMP_READ_ERROR: return "READ_ERROR";
        case USB_CRASH_DUMP_COPY_ERROR: return "COPY_ERROR";
        case USB_CRASH_DUMP_NOT_CHECKED:
        default: return "NOT_CHECKED";
    }
}

static esp_err_t copy_crash_dump(const char *base_path, BYTE pdrv,
                                 size_t address, size_t size,
                                 usb_storage_progress_cb_t progress_cb,
                                 void *progress_arg) {
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    char vfs_path[GENERATED_FILE_PATH_CAPACITY];
    char fat_path[GENERATED_FILE_PATH_CAPACITY];
    FILE *file;
    esp_err_t result = ESP_OK;
    size_t offset = 0U;
    int length;

    if (partition == NULL || address != partition->address || size == 0U ||
        size > partition->size || pdrv > 9U) {
        return ESP_ERR_INVALID_SIZE;
    }
    length = snprintf(vfs_path, sizeof(vfs_path), "%s/%s", base_path,
                      CRASH_DUMP_FILENAME);
    if (length <= 0 || (size_t) length >= sizeof(vfs_path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    length = snprintf(fat_path, sizeof(fat_path), "%u:/%s",
                      (unsigned int) pdrv, CRASH_DUMP_FILENAME);
    if (length <= 0 || (size_t) length >= sizeof(fat_path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    file = fopen(vfs_path, "wb");
    if (file == NULL) {
        return ESP_FAIL;
    }
    while (offset < size) {
        size_t chunk = size - offset;

        if (chunk > sizeof(generated_file_io_buffer)) {
            chunk = sizeof(generated_file_io_buffer);
        }
        report_storage_progress(progress_cb, progress_arg);
        result = esp_partition_read(partition, offset,
                                    generated_file_io_buffer, chunk);
        if (result != ESP_OK ||
            fwrite(generated_file_io_buffer, 1U, chunk, file) != chunk) {
            if (result == ESP_OK) {
                result = ESP_FAIL;
            }
            break;
        }
        offset += chunk;
        report_storage_progress(progress_cb, progress_arg);
    }
    if (result == ESP_OK && (fflush(file) != 0 || fsync(fileno(file)) != 0)) {
        result = ESP_FAIL;
    }
    if (fclose(file) != 0) {
        result = ESP_FAIL;
    }
    if (result == ESP_OK && f_chmod(fat_path, AM_RDO, AM_RDO) != FR_OK) {
        result = ESP_FAIL;
    }
    if (result != ESP_OK) {
        (void) unlink(vfs_path);
    }
    report_storage_progress(progress_cb, progress_arg);
    return result;
}

usb_crash_export_t usb_files_export_crash(const char *base_path, BYTE pdrv,
                                          usb_storage_progress_cb_t progress_cb,
                                          void *progress_arg) {
    watchdog_diagnostics_t watchdog = {0};
    usb_crash_dump_state_t state;
    esp_err_t check_error = esp_core_dump_image_check();
    esp_err_t copy_error = ESP_ERR_NOT_FOUND;
    esp_err_t report_error = ESP_OK;
    esp_err_t reason_error = ESP_ERR_NOT_FOUND;
    esp_err_t summary_error = ESP_ERR_NOT_FOUND;
    size_t address = 0U;
    size_t size = 0U;
    char panic_reason[192] = "-";
    const char *task = "-";
    const char *elf_sha = "-";
    uint32_t pc = 0U;
    int length;

    watchdog_service_get_diagnostics(&watchdog);
    if (check_error == ESP_OK) {
        check_error = esp_core_dump_image_get(&address, &size);
        if (check_error == ESP_OK) {
            memset(&crash_summary, 0, sizeof(crash_summary));
            reason_error = esp_core_dump_get_panic_reason(
                panic_reason, sizeof(panic_reason));
            summary_error = esp_core_dump_get_summary(&crash_summary);
            if (summary_error == ESP_OK) {
                task = crash_summary.exc_task;
                pc = crash_summary.exc_pc;
                elf_sha = (const char *) crash_summary.app_elf_sha256;
            }
            copy_error = copy_crash_dump(base_path, pdrv, address, size,
                                         progress_cb, progress_arg);
            if (copy_error == ESP_OK) {
                state = USB_CRASH_DUMP_VALID;
            } else {
                state = USB_CRASH_DUMP_COPY_ERROR;
            }
        } else {
            state = USB_CRASH_DUMP_READ_ERROR;
        }
    } else if (check_error == ESP_ERR_NOT_FOUND) {
        state = USB_CRASH_DUMP_NONE;
    } else if (check_error == ESP_ERR_INVALID_CRC ||
               check_error == ESP_ERR_INVALID_SIZE) {
        state = USB_CRASH_DUMP_CORRUPT;
    } else {
        state = USB_CRASH_DUMP_READ_ERROR;
    }
    if (reason_error != ESP_OK) {
        panic_reason[0] = '-';
        panic_reason[1] = '\0';
    }
    length = snprintf(
        crash_report, sizeof(crash_report),
        "Core dump state: %s\r\n"
        "Core dump bytes: %u\r\n"
        "Core dump check: %s (%d)\r\n"
        "Core dump copy: %s (%d)\r\n"
        "Panic reason: %.180s\r\n"
        "Crashed task: %.15s\r\n"
        "Crashed PC: 0x%08" PRIx32 "\r\n"
        "Crash app ELF SHA256 prefix: %.*s\r\n"
        "Summary error: %s (%d)\r\n"
        "This boot reset: %s\r\n"
        "This boot previous stage: %s\r\n"
        "This boot suspected actor: %s\r\n"
        "This boot RTC record valid: %d\r\n"
        "This boot watchdog recoveries: %" PRIu32 "\r\n"
        "This boot reset information may not describe the retained core dump.\r\n",
        usb_device_crash_dump_state_name(state), (unsigned int) size,
        esp_err_to_name(check_error), (int) check_error,
        esp_err_to_name(copy_error), (int) copy_error,
        panic_reason, task, pc, CONFIG_APP_RETRIEVE_LEN_ELF_SHA, elf_sha,
        esp_err_to_name(summary_error), (int) summary_error,
        watchdog_reset_kind_name(watchdog.reset_kind),
        watchdog_stage_name(watchdog.previous_stage),
        watchdog_actor_name(watchdog.suspected_actor),
        watchdog.recovery_record_valid, watchdog.watchdog_reset_count);
    if (length <= 0 || (size_t) length >= sizeof(crash_report)) {
        report_error = ESP_ERR_INVALID_SIZE;
    } else {
        report_error = write_read_only_file(
            base_path, pdrv, CRASH_REPORT_FILENAME,
            (const uint8_t *) crash_report, (size_t) length,
            progress_cb, progress_arg);
    }
    if (report_error != ESP_OK) {
        char path[GENERATED_FILE_PATH_CAPACITY];

        length = snprintf(path, sizeof(path), "%s/%s", base_path,
                          CRASH_REPORT_FILENAME);
        if (length > 0 && (size_t) length < sizeof(path)) {
            (void) unlink(path);
        }
    }
    if (state == USB_CRASH_DUMP_READ_ERROR ||
        state == USB_CRASH_DUMP_CORRUPT ||
        state == USB_CRASH_DUMP_COPY_ERROR || report_error != ESP_OK) {
        ESP_LOGW(TAG, "crash export state=%s check=%s copy=%s report=%s",
                 usb_device_crash_dump_state_name(state),
                 esp_err_to_name(check_error), esp_err_to_name(copy_error),
                 esp_err_to_name(report_error));
    }
    return (usb_crash_export_t) {
        .state = state,
        .size_bytes = (uint32_t) size,
        .check_error = check_error,
        .copy_error = copy_error,
        .report_error = report_error,
    };
}

static void read_running_firmware(firmware_metadata_t *firmware,
                                  firmware_authentication_t *authentication,
                                  usb_storage_progress_cb_t progress_cb,
                                  void *progress_arg) {
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running_partition;

    if (app != NULL) {
        (void) firmware_metadata_parse(app->version, sizeof(app->version),
                                       firmware);
    } else {
        (void) firmware_metadata_parse(NULL, 0U, firmware);
    }
    running_partition = esp_ota_get_running_partition();
    if (running_partition == NULL ||
        firmware_authenticate_partition(running_partition,
                                        "CloudBaseVario-Aohazuku",
                                        authentication, progress_cb,
                                        progress_arg) != ESP_OK) {
        authentication->authenticity = FIRMWARE_AUTH_UNKNOWN;
    }
}

esp_err_t usb_files_write_info(const char *base_path, BYTE pdrv,
                               usb_storage_progress_cb_t progress_cb,
                               void *progress_arg) {
    const board_identity_t *identity = board_active_identity();
    const board_descriptor_t *descriptor = board_active_descriptor();
    firmware_metadata_t firmware = {0};
    firmware_authentication_t authentication = {0};
    char contents[BOARD_INFO_TEXT_CAPACITY] = {0};

    read_running_firmware(&firmware, &authentication, progress_cb, progress_arg);
    if (!board_info_format(identity, descriptor, &firmware, &authentication,
                           contents)) {
        return ESP_ERR_INVALID_STATE;
    }

    return write_read_only_file(base_path, pdrv, INFO_FILENAME,
                                (const uint8_t *) contents,
                                strlen(contents), progress_cb,
                                progress_arg);
}

esp_err_t usb_files_write_recovery_info(
    const char *base_path, BYTE pdrv, usb_storage_progress_cb_t progress_cb, void *progress_arg) {
    board_identity_t identity = {0};
    board_identity_storage_diagnostics_t diagnostics = {0};
    const board_identity_t *available_identity = NULL;
    const board_descriptor_t *descriptor = NULL;
    firmware_metadata_t firmware = {0};
    firmware_authentication_t authentication = {0};
    /* Storage seeding is serialized before host exposure. */
    static char board_text[BOARD_INFO_TEXT_CAPACITY];
    static char contents[BOARD_INFO_TEXT_CAPACITY + 192U];
    int length;

    report_storage_progress(progress_cb, progress_arg);
    if (board_identity_storage_load(&identity, &diagnostics) ==
        BOARD_IDENTITY_LOAD_VALID) {
        available_identity = &identity;
        descriptor = board_identity_descriptor(identity.board_id);
    }
    report_storage_progress(progress_cb, progress_arg);
    read_running_firmware(&firmware, &authentication, progress_cb, progress_arg);
    if (!board_info_format_recovery(available_identity, descriptor, &firmware,
                                    &authentication, board_text)) {
        return ESP_ERR_INVALID_STATE;
    }
    length = snprintf(
        contents, sizeof(contents),
        "CloudBaseVario recovery\r\nmedium=PSRAM\r\nvolatile=1\r\n"
        "version=%s\r\nhash=%s\r\n"
        "Board identity status: %s\r\n%s",
        firmware.version, firmware.git_hash,
        board_identity_load_result_name(diagnostics.result), board_text);
    if (length <= 0 || (size_t) length >= sizeof(contents)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return write_read_only_file(base_path, pdrv, INFO_FILENAME,
                                (const uint8_t *) contents, (size_t) length,
                                progress_cb, progress_arg);
}

esp_err_t usb_files_write_editor(
    const char *base_path, BYTE pdrv,
    usb_storage_progress_cb_t progress_cb,
    void *progress_arg) {
    size_t content_length;

    if (&setting_editor_html_end[0] <= &setting_editor_html_start[0]) {
        return ESP_ERR_INVALID_SIZE;
    }
    content_length = (size_t) (setting_editor_html_end -
                               setting_editor_html_start);
    return write_read_only_file(base_path, pdrv, SETTING_EDITOR_FILENAME,
                                setting_editor_html_start, content_length,
                                progress_cb, progress_arg);
}
