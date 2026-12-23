#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_NOT_FOUND 2
#define ESP_ERR_INVALID_STATE 3
#define ESP_ERR_INVALID_CRC 4
#define ESP_ERR_INVALID_ARG 5
#define UPDATE_PATH_BUFFER_SIZE 64U
#define UPDATE_INPUT_NAME "UPDATE.BIN"
#define UPDATE_PENDING_NAME "UPDATE.PND"
#define UPDATE_STORAGE_TIMEOUT_MS 1000U
#define UPDATE_CONFIRMATION_DELAY_MS 10000U
#define WATCHDOG_ACTOR_STARTUP 0
#define TAG "test"
#define pdMS_TO_TICKS(value) (value)
#define ESP_LOGE(...) ((void) 0)
#define ESP_LOGI(...) ((void) 0)
#define portENTER_CRITICAL(lock) ((void) (lock))
#define portEXIT_CRITICAL(lock) ((void) (lock))

typedef int esp_err_t;
typedef struct {
    char version[32];
    uint8_t app_elf_sha256[32];
} esp_app_desc_t;
typedef struct {
    uint32_t address;
    size_t size;
    char label[16];
} esp_partition_t;
typedef struct {
    char version[32];
} firmware_pending_record_t;
typedef struct {
    esp_app_desc_t descriptor;
    int auth_failure;
} update_image_info_t;
typedef struct {
    char version[33];
    char git_hash[8];
} firmware_metadata_t;
typedef enum {
    FIRMWARE_UPDATE_IDLE,
    FIRMWARE_UPDATE_VALIDATING,
    FIRMWARE_UPDATE_PENDING_CONFIRMATION,
    FIRMWARE_UPDATE_CONFIRMED,
    FIRMWARE_UPDATE_REJECTED,
    FIRMWARE_UPDATE_ROLLED_BACK,
    FIRMWARE_UPDATE_STORAGE_BUSY,
} firmware_update_state_t;
typedef enum {
    FIRMWARE_UPDATE_SOURCE_NONE,
    FIRMWARE_UPDATE_SOURCE_FLASH,
    FIRMWARE_UPDATE_SOURCE_PSRAM,
} firmware_update_source_t;
typedef struct {
    firmware_update_state_t state;
    firmware_update_source_t source;
    esp_err_t last_error;
    bool required_workers_started;
    bool confirmation_required;
    bool transfer_digest_verified;
    bool external_power_present;
    bool battery_valid;
    bool update_power_allowed;
    float battery_voltage_v;
    uint32_t bytes_written;
} firmware_update_diagnostics_t;
typedef struct {
    const char *input_mount_path;
    const char *state_mount_path;
    firmware_update_source_t source;
} update_source_context_t;

static const update_source_context_t flash_source_context = {
    "/config", "/config", FIRMWARE_UPDATE_SOURCE_FLASH
};
static const update_source_context_t psram_source_context = {
    "/update", "/config", FIRMWARE_UPDATE_SOURCE_PSRAM
};
static const update_source_context_t normal_psram_source_context = {
    "/msc", "/config", FIRMWARE_UPDATE_SOURCE_PSRAM
};
static const update_source_context_t *active_source = &flash_source_context;
static firmware_update_diagnostics_t update_diagnostics;
static int update_lock;
static esp_app_desc_t running_desc;
static esp_app_desc_t invalid_desc;
static esp_partition_t running_partition;
static esp_partition_t invalid_partition;
static bool have_invalid_partition;
static bool running_match;
static bool invalid_match;
static bool pending_verify;
static bool pending_marker;
static bool flash_update_bin;
static bool flash_update_bad;
static bool psram_input;
static bool config_ready;
static bool input_is_directory;
static int stat_failure;
static unsigned io_depth;
static bool psram_bad;
static bool vbus_present;
static bool validation_loses_vbus;
static bool authentication_vbus_lost;
static bool project_mismatch;
static bool apply_sets_pending;
static bool fail_status;
static bool fail_remove;
static int begin_io_result;
static int marker_kind;
static int legacy_inspect_result;
static int input_inspect_result;
static int apply_result;
static bool legacy_matches_running;
static unsigned input_lookups;
static unsigned status_writes;
static unsigned marker_removals;
static unsigned ota_confirmations;
static unsigned ota_rollbacks;
static unsigned ota_writes;
static char last_status[384];

enum { MARKER_NONE, MARKER_RECORD, MARKER_INVALID_RECORD, MARKER_LEGACY };

static void set_state(firmware_update_state_t state, esp_err_t error) {
    update_diagnostics.state = state;
    update_diagnostics.last_error = error;
}
static bool state_file_exists(const char *name) {
    assert(strcmp(name, UPDATE_PENDING_NAME) == 0);
    return pending_marker;
}
static esp_err_t remove_state_if_present(const char *name) {
    assert(strcmp(name, UPDATE_PENDING_NAME) == 0);
    marker_removals++;
    if (fail_remove) return ESP_FAIL;
    pending_marker = false;
    return ESP_OK;
}
static esp_err_t write_status(const char *format, ...) {
    va_list args;
    status_writes++;
    if (fail_status) return ESP_FAIL;
    va_start(args, format);
    (void) vsnprintf(last_status, sizeof(last_status), format, args);
    va_end(args);
    return ESP_OK;
}
static esp_err_t read_pending_record(firmware_pending_record_t *record,
                                     bool *is_record) {
    *is_record = marker_kind == MARKER_RECORD ||
                 marker_kind == MARKER_INVALID_RECORD;
    (void) snprintf(record->version, sizeof(record->version), "2.0.0");
    if (!pending_marker) return ESP_ERR_NOT_FOUND;
    return marker_kind == MARKER_INVALID_RECORD ? ESP_ERR_INVALID_CRC : ESP_OK;
}
static const esp_partition_t *esp_ota_get_running_partition(void) {
    return &running_partition;
}
static const esp_partition_t *esp_ota_get_last_invalid_partition(void) {
    return have_invalid_partition ? &invalid_partition : NULL;
}
static esp_err_t esp_ota_get_partition_description(
    const esp_partition_t *partition, esp_app_desc_t *description) {
    assert(partition == &invalid_partition);
    *description = invalid_desc;
    return ESP_OK;
}
static bool pending_record_matches_partition(
    const firmware_pending_record_t *record,
    const esp_partition_t *partition,
    const esp_app_desc_t *description) {
    (void) record;
    (void) description;
    return partition == &running_partition ? running_match : invalid_match;
}
static esp_err_t inspect_image_at(const char *mount_path, const char *name,
                                  update_image_info_t *info,
                                  bool *project_mismatch) {
    assert(strcmp(mount_path, "/config") == 0);
    assert(strcmp(name, UPDATE_PENDING_NAME) == 0);
    assert(project_mismatch == NULL);
    if (legacy_inspect_result == ESP_OK) {
        info->descriptor = running_desc;
        if (!legacy_matches_running) info->descriptor.app_elf_sha256[0] ^= 1U;
    }
    return legacy_inspect_result;
}
static esp_err_t firmware_metadata_parse(const char *version, size_t length,
                                         firmware_metadata_t *metadata) {
    (void) version;
    (void) length;
    (void) snprintf(metadata->version, sizeof(metadata->version), "2.0.0");
    (void) snprintf(metadata->git_hash, sizeof(metadata->git_hash), "1234567");
    return ESP_OK;
}
static const char *esp_err_to_name(esp_err_t error) {
    (void) error;
    return "ERROR";
}
static void record_descriptor_info(const esp_app_desc_t *description) {
    (void) description;
}
static const esp_app_desc_t *esp_app_get_description(void) {
    return &running_desc;
}
static bool firmware_update_running_image_pending_verify(void) {
    return pending_verify;
}
static bool usb_device_vbus_present(void) { return vbus_present; }
static bool usb_device_recovery_storage_ready(void) { return config_ready; }
struct stat { unsigned st_mode; };
#define S_ISREG(mode) ((mode) == 1U)
static void firmware_file_path(const char *mount_path, const char *name,
                         char *path, size_t capacity) {
    (void) snprintf(path, capacity, "%s/%s", mount_path, name);
}
static int stat(const char *path, struct stat *info) {
    assert(strcmp(path, "/update/UPDATE.BIN") == 0);
    assert(io_depth == 1U);
    if (stat_failure || !psram_input) {
        errno = stat_failure ? stat_failure : ENOENT;
        return -1;
    }
    info->st_mode = input_is_directory ? 2U : 1U;
    return 0;
}
static bool input_file_exists(const char *name) {
    assert(strcmp(name, UPDATE_INPUT_NAME) == 0);
    assert(active_source == &psram_source_context);
    input_lookups++;
    return psram_input;
}
static esp_err_t inspect_input_image(const char *name,
                                     update_image_info_t *info,
                                     bool *mismatch) {
    assert(strcmp(name, UPDATE_INPUT_NAME) == 0);
    assert(active_source == &psram_source_context);
    *mismatch = project_mismatch;
    info->auth_failure = 0;
    info->descriptor = running_desc;
    if (validation_loses_vbus) authentication_vbus_lost = true;
    return input_inspect_result;
}
static void record_image_info(const update_image_info_t *info) {
    (void) info;
}
static esp_err_t apply_update(const update_image_info_t *info) {
    (void) info;
    assert(active_source == &psram_source_context);
    ota_writes++;
    if (apply_sets_pending) {
        set_state(FIRMWARE_UPDATE_PENDING_CONFIRMATION, ESP_FAIL);
    }
    return apply_result;
}
static esp_err_t reject_project_mismatch(const update_image_info_t *info) {
    (void) info;
    assert(active_source == &psram_source_context);
    psram_input = false;
    psram_bad = true;
    set_state(FIRMWARE_UPDATE_REJECTED, ESP_FAIL);
    (void) write_status("state=REJECTED\r\n");
    return ESP_FAIL;
}
static esp_err_t reject_authentication(esp_err_t error, int failure) {
    (void) failure;
    assert(active_source == &psram_source_context);
    set_state(FIRMWARE_UPDATE_REJECTED, error);
    (void) write_status("state=REJECTED\r\n");
    return error;
}
static esp_err_t reject_input(esp_err_t error, const char *reason,
                              const update_image_info_t *info) {
    (void) reason;
    (void) info;
    assert(active_source == &psram_source_context);
    psram_input = false;
    psram_bad = true;
    set_state(FIRMWARE_UPDATE_REJECTED, error);
    (void) write_status("state=REJECTED\r\n");
    return error;
}
static esp_err_t usb_device_storage_begin_app_io(uint32_t timeout) {
    (void) timeout;
    if (begin_io_result == ESP_OK) {
        assert(io_depth == 0U);
        io_depth++;
    }
    return begin_io_result;
}
static void usb_device_storage_end_app_io(void) {
    assert(io_depth == 1U);
    io_depth--;
}
static esp_err_t watchdog_service_feed(int actor) {
    (void) actor;
    return ESP_OK;
}
static void vTaskDelay(uint32_t ticks) { (void) ticks; }
static void vTaskDelete(void *task) { (void) task; }
static esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) {
    ota_confirmations++;
    return ESP_OK;
}
static esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void) {
    ota_rollbacks++;
    return ESP_OK;
}

#include "production_update.inc"

static void reset_case(int kind) {
    memset(&update_diagnostics, 0, sizeof(update_diagnostics));
    memset(&running_desc, 0, sizeof(running_desc));
    memset(&invalid_desc, 0, sizeof(invalid_desc));
    memset(last_status, 0, sizeof(last_status));
    running_desc.app_elf_sha256[0] = 0x21U;
    invalid_desc.app_elf_sha256[0] = 0x42U;
    active_source = &flash_source_context;
    marker_kind = kind;
    pending_marker = kind != MARKER_NONE;
    flash_update_bin = true;
    flash_update_bad = true;
    psram_input = false;
    config_ready = true;
    input_is_directory = false;
    stat_failure = 0;
    io_depth = 0U;
    psram_bad = false;
    vbus_present = true;
    validation_loses_vbus = false;
    authentication_vbus_lost = false;
    project_mismatch = false;
    apply_sets_pending = false;
    have_invalid_partition = true;
    running_match = true;
    invalid_match = false;
    pending_verify = false;
    fail_status = false;
    fail_remove = false;
    begin_io_result = ESP_OK;
    legacy_inspect_result = ESP_OK;
    input_inspect_result = ESP_OK;
    apply_result = ESP_OK;
    legacy_matches_running = true;
    input_lookups = status_writes = marker_removals = 0U;
    ota_confirmations = ota_rollbacks = ota_writes = 0U;
}

int main(void) {
    /* Empty safe eject exits even with unavailable config or pending verify.
     * It never applies an image or consumes pending update state. */
    for (unsigned combination = 0U; combination < 4U; combination++) {
        reset_case(MARKER_RECORD);
        config_ready = (combination & 1U) != 0U;
        pending_verify = (combination & 2U) != 0U;
        assert(firmware_update_process_recovery(true) == ESP_ERR_NOT_FOUND);
        assert(io_depth == 0U && ota_writes == 0U);
        assert(pending_marker && marker_removals == 0U);
        assert(flash_update_bin && flash_update_bad);
    }
    reset_case(MARKER_NONE);
    psram_input = true;
    stat_failure = EIO;
    assert(firmware_update_process_recovery(true) == ESP_FAIL);
    assert(io_depth == 0U && ota_writes == 0U);
    reset_case(MARKER_NONE);
    psram_input = true;
    input_is_directory = true;
    assert(firmware_update_process_recovery(true) == ESP_ERR_INVALID_ARG);
    assert(io_depth == 0U && ota_writes == 0U);
    reset_case(MARKER_NONE);
    psram_input = true;
    config_ready = false;
    assert(firmware_update_process_recovery(true) == ESP_ERR_INVALID_STATE);
    assert(io_depth == 0U && ota_writes == 0U);
    reset_case(MARKER_NONE);
    begin_io_result = ESP_FAIL;
    assert(firmware_update_process_recovery(true) == ESP_FAIL);
    assert(io_depth == 0U && ota_writes == 0U);

    reset_case(MARKER_NONE);
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.source == FIRMWARE_UPDATE_SOURCE_NONE);
    assert(input_lookups == 0U && ota_writes == 0U);
    assert(flash_update_bin && flash_update_bad && status_writes == 0U);
    assert(process_update(&flash_source_context, true, false, 0.0f, false) ==
           ESP_ERR_INVALID_ARG);
    assert(input_lookups == 0U && ota_writes == 0U);

    reset_case(MARKER_RECORD);
    begin_io_result = ESP_FAIL;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_FAIL);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_STORAGE_BUSY);
    assert(pending_marker && marker_removals == 0U);

    reset_case(MARKER_NONE);
    psram_input = true;
    assert(firmware_update_process_recovery(true) == ESP_OK);
    assert(update_diagnostics.source == FIRMWARE_UPDATE_SOURCE_PSRAM);
    assert(input_lookups == 1U && ota_writes == 1U);
    assert(flash_update_bin && flash_update_bad);

    reset_case(MARKER_NONE);
    psram_input = true;
    input_inspect_result = ESP_ERR_INVALID_CRC;
    assert(firmware_update_process_recovery(true) == ESP_ERR_INVALID_CRC);
    assert(ota_writes == 0U && psram_input && !psram_bad);
    assert(flash_update_bin && flash_update_bad);

    reset_case(MARKER_NONE);
    psram_input = true;
    project_mismatch = true;
    input_inspect_result = ESP_FAIL;
    assert(firmware_update_process_recovery(true) == ESP_FAIL);
    assert(ota_writes == 0U && !psram_input && psram_bad);
    assert(flash_update_bin && flash_update_bad);

    reset_case(MARKER_NONE);
    psram_input = true;
    apply_result = ESP_FAIL;
    assert(firmware_update_process_recovery(true) == ESP_FAIL);
    assert(ota_writes == 1U && !psram_input && psram_bad);
    assert(flash_update_bin && flash_update_bad);

    reset_case(MARKER_RECORD);
    psram_input = true;
    apply_result = ESP_FAIL;
    apply_sets_pending = true;
    assert(firmware_update_process_recovery(true) == ESP_FAIL);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION);
    assert(psram_input && !psram_bad);
    assert(flash_update_bin && flash_update_bad);

    reset_case(MARKER_NONE);
    psram_input = true;
    validation_loses_vbus = true;
    assert(firmware_update_process_recovery(true) == ESP_ERR_INVALID_STATE);
    assert(ota_writes == 0U && flash_update_bin && flash_update_bad);

    reset_case(MARKER_NONE);
    psram_input = true;
    vbus_present = false;
    assert(firmware_update_process_recovery(true) == ESP_ERR_INVALID_STATE);
    assert(input_lookups == 0U && ota_writes == 0U);

    reset_case(MARKER_RECORD);
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_CONFIRMED);
    assert(update_diagnostics.source == FIRMWARE_UPDATE_SOURCE_PSRAM);
    assert(!pending_marker && marker_removals == 1U);
    assert(flash_update_bin && flash_update_bad);

    reset_case(MARKER_RECORD);
    running_match = false;
    invalid_match = true;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_ROLLED_BACK);
    assert(!pending_marker && strstr(last_status, "ROLLED_BACK") != NULL);

    reset_case(MARKER_INVALID_RECORD);
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_REJECTED);
    assert(!pending_marker && strstr(last_status, "pending record invalid"));

    reset_case(MARKER_LEGACY);
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_CONFIRMED);
    assert(update_diagnostics.source == FIRMWARE_UPDATE_SOURCE_FLASH);
    assert(!pending_marker);

    reset_case(MARKER_LEGACY);
    legacy_matches_running = false;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_ROLLED_BACK);
    assert(!pending_marker);

    reset_case(MARKER_RECORD);
    fail_status = true;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_FAIL);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION);
    assert(pending_marker && marker_removals == 0U);
    fail_status = false;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_CONFIRMED);
    assert(!pending_marker);

    reset_case(MARKER_RECORD);
    fail_remove = true;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_FAIL);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION);
    assert(pending_marker && marker_removals == 1U);
    fail_remove = false;
    assert(firmware_update_process_boot(true, false, 0.0f) == ESP_OK);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_CONFIRMED);
    assert(!pending_marker);

    reset_case(MARKER_RECORD);
    assert(discard_uncommitted_pending(ESP_ERR_INVALID_STATE) ==
           ESP_ERR_INVALID_STATE);
    assert(!pending_marker);
    reset_case(MARKER_RECORD);
    fail_remove = true;
    assert(discard_uncommitted_pending(ESP_ERR_INVALID_STATE) == ESP_FAIL);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION);
    assert(pending_marker);

    reset_case(MARKER_RECORD);
    pending_verify = true;
    update_diagnostics.required_workers_started = true;
    confirmation_task(NULL);
    assert(ota_confirmations == 1U && ota_rollbacks == 0U);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_CONFIRMED);
    assert(!pending_marker);

    reset_case(MARKER_INVALID_RECORD);
    pending_verify = true;
    update_diagnostics.required_workers_started = true;
    confirmation_task(NULL);
    assert(ota_confirmations == 0U && ota_rollbacks == 1U);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION);
    assert(pending_marker);

    reset_case(MARKER_NONE);
    pending_verify = true;
    update_diagnostics.required_workers_started = true;
    confirmation_task(NULL);
    assert(ota_confirmations == 0U && ota_rollbacks == 1U);

    reset_case(MARKER_LEGACY);
    pending_verify = true;
    legacy_matches_running = false;
    update_diagnostics.required_workers_started = true;
    confirmation_task(NULL);
    assert(ota_confirmations == 0U && ota_rollbacks == 1U);
    assert(pending_marker);

    reset_case(MARKER_RECORD);
    pending_verify = true;
    update_diagnostics.required_workers_started = true;
    fail_status = true;
    confirmation_task(NULL);
    assert(ota_confirmations == 1U);
    assert(update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION);
    assert(pending_marker);
    return 0;
}
