#include "app/startup_recovery.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"
#include "app/app_tasks.h"
#include "domain/system_policy.h"
#include "platform/board.h"
#include "platform/firmware_update.h"
#include "platform/system_io.h"
#include "platform/watchdog_service.h"

#define RECOVERY_STORAGE_RELEASE_WAIT_MS UINT32_C(100)
#define RECOVERY_COMMAND_CAPACITY 32U
#define RECOVERY_RX_CAPACITY 64U
#define RECOVERY_DIAGNOSTIC_CAPACITY 768U

static const char *TAG = "startup";

static void recovery_write_diagnostics(void) {
    usb_device_diagnostics_t usb = {0};
    firmware_update_diagnostics_t update = {0};
    watchdog_diagnostics_t watchdog = {0};
    char text[RECOVERY_DIAGNOSTIC_CAPACITY];
    int length;

    usb_device_get_diagnostics(&usb);
    firmware_update_get_diagnostics(&update);
    watchdog_service_get_diagnostics(&watchdog);
    length = snprintf(
        text, sizeof(text),
        "RECOVERY medium=%s config_ready=%d config_error=%s"
        " disk_bytes=%" PRIu32 " psram_free_before=%" PRIu32
        " psram_largest_before=%" PRIu32
        " psram_free_after=%" PRIu32
        " psram_largest_after=%" PRIu32 " allocation_error=%s"
        " reads=%" PRIu32 " read_bytes=%" PRIu64
        " read_errors=%" PRIu32 " writes=%" PRIu32
        " written_bytes=%" PRIu64 " write_errors=%" PRIu32 "\r\n"
        "UPDATE state=%s error=%s source=%s size=%" PRIu32
        " written=%" PRIu32 " digest_verified=%d target=%s"
        " version=%s hash=%s fingerprint=%s\r\n",
        usb_device_recovery_medium_name(usb.recovery_medium),
        usb.recovery_config_ready,
        esp_err_to_name(usb.recovery_config_error),
        usb.recovery_disk_size_bytes, usb.psram_free_before_bytes,
        usb.psram_largest_before_bytes, usb.psram_free_after_bytes,
        usb.psram_largest_after_bytes,
        esp_err_to_name(usb.psram_allocation_error),
        usb.psram_read_count, usb.psram_read_bytes,
        usb.psram_read_error_count, usb.psram_write_count,
        usb.psram_written_bytes, usb.psram_write_error_count,
        firmware_update_state_name(update.state),
        esp_err_to_name(update.last_error),
        firmware_update_source_name(update.source),
        update.image_size_bytes, update.bytes_written,
        update.transfer_digest_verified, update.target_partition,
        update.image_version, update.image_hash,
        update.image_fingerprint);
    if (length > 0 && (size_t) length < sizeof(text)) {
        (void) usb_device_write(text);
    }
    length = snprintf(
        text, sizeof(text),
        "WATCHDOG reset=%s action=%s previous_stage=%s suspected=%s"
        " record_valid=%d recoveries=%" PRIu32 "\r\n",
        watchdog_reset_kind_name(watchdog.reset_kind),
        watchdog_boot_action_name(watchdog.boot_action),
        watchdog_stage_name(watchdog.previous_stage),
        watchdog_actor_name(watchdog.suspected_actor),
        watchdog.recovery_record_valid, watchdog.watchdog_reset_count);
    if (length > 0 && (size_t) length < sizeof(text)) {
        (void) usb_device_write(text);
    }
    length = snprintf(
        text, sizeof(text),
        "CRASH state=%s bytes=%" PRIu32 " check=%s(%d) copy=%s(%d)"
        " report=%s(%d)\r\n",
        usb_device_crash_dump_state_name(usb.crash_dump_state),
        usb.crash_dump_size_bytes,
        esp_err_to_name(usb.crash_check_error), (int) usb.crash_check_error,
        esp_err_to_name(usb.crash_copy_error), (int) usb.crash_copy_error,
        esp_err_to_name(usb.crash_report_error), (int) usb.crash_report_error);
    if (length > 0 && (size_t) length < sizeof(text)) {
        (void) usb_device_write(text);
    }
}

static void recovery_service_cdc(void) {
    static char command[RECOVERY_COMMAND_CAPACITY];
    static size_t command_length;
    uint8_t input[RECOVERY_RX_CAPACITY];
    size_t input_length;

    while (usb_device_read(input, sizeof(input), &input_length)) {
        for (size_t index = 0U; index < input_length; index++) {
            uint8_t value = input[index];

            if (value == '\r' || value == '\n') {
                command[command_length] = '\0';
                if (strcmp(command, "DIAG STATUS") == 0) {
                    recovery_write_diagnostics();
                } else if (strcmp(command, "FLASH BOOT") == 0) {
                    /* Keep the external power latch asserted while ROM owns
                     * the chip and no application can drive GPIO47. */
                    if (gpio_hold_en(PIN_PWR_HOLD) != ESP_OK) {
                        (void) usb_device_write("ERR FLASH BOOT power hold\r\n");
                        command_length = 0U;
                        continue;
                    }
                    REG_WRITE(RTC_CNTL_OPTION1_REG,
                              RTC_CNTL_FORCE_DOWNLOAD_BOOT);
                    /* Reset the USB peripheral with the digital domain;
                     * a CPU-only reset can leave TinyUSB owning the PHY. */
                    esp_rom_software_reset_system();
                    esp_restart();
                }
                command_length = 0U;
            } else if (value >= UINT8_C(0x20) &&
                       value <= UINT8_C(0x7e)) {
                if (command_length + 1U < sizeof(command)) {
                    command[command_length] = (char) value;
                    command_length += 1U;
                } else {
                    command_length = 0U;
                }
            }
        }
    }
}

static esp_err_t recovery_release_storage(void) {
    esp_err_t stop_result;
    do {
        stop_result = usb_device_stop();
        if (stop_result != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(RECOVERY_STORAGE_RELEASE_WAIT_MS));
            (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);
        }
    } while (stop_result == ESP_ERR_INVALID_STATE ||
             stop_result == ESP_ERR_NOT_FINISHED);
    if (stop_result != ESP_OK) {
        return stop_result;
    }
    return usb_device_recovery_storage_deinit();
}

static void recovery_stop(esp_err_t error, const char *message) {
    esp_err_t release_result;

    if (message != NULL) {
        ESP_LOGE(TAG, "%s: %s", message, esp_err_to_name(error));
    }
    release_result = recovery_release_storage();
    if (release_result != ESP_OK) {
        ESP_LOGE(TAG, "recovery storage release failed: %s",
                 esp_err_to_name(release_result));
    }
    if (error == ESP_OK) {
        app_tasks_run_safe_stop();
    }
    board_set_status_leds(false, true);
    (void) board_set_power_hold(false);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(RECOVERY_STORAGE_RELEASE_WAIT_MS));
        (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);
    }
}

void startup_recovery_run(usb_storage_progress_cb_t progress_cb) {
    usb_device_diagnostics_t diagnostics = {0};
    firmware_update_diagnostics_t update_diagnostics = {0};
    esp_err_t ret;
    system_policy_state_t power_policy = {0};
    system_policy_input_t power_input = {
        .sw1_pressed = board_is_sw1_pressed(),
    };
    system_policy_actions_t power_actions = {0};

    system_policy_init(&power_policy, &power_input);
    watchdog_service_mark_stage(WATCHDOG_STAGE_INITIALIZING);
    board_set_status_leds(false, true);
    if (!system_io_external_power_present()) {
        recovery_stop(ESP_ERR_INVALID_STATE,
                      "MSC recovery requires USB VBUS");
    }

    ret = usb_device_recovery_storage_init(
        progress_cb, NULL);
    (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);
    if (ret != ESP_OK) {
        recovery_stop(ret, "recovery PSRAM MSC initialization failed");
    }

    ret = usb_device_start_recovery();
    if (ret != ESP_OK) {
        recovery_stop(ret, "recovery USB initialization failed");
    }
    ESP_LOGW(TAG,
             "MSC recovery active; copy signed UPDATE.BIN and safely eject");

    for (;;) {
        uint32_t release_count;

        if (!system_io_external_power_present()) {
            recovery_stop(ESP_ERR_INVALID_STATE,
                          "USB VBUS lost during recovery");
        }
        board_set_status_leds(false, true);
        usb_device_get_diagnostics(&diagnostics);
        release_count = diagnostics.host_release_count;
        ret = usb_device_enable_msc();
        if (ret != ESP_OK) {
            recovery_stop(ret, "recovery MSC exposure failed");
        }

        do {
            ret = usb_device_wait_for_host_release(
                release_count, SYSTEM_POLICY_SAMPLE_PERIOD_MS);
            power_input.sw1_pressed = board_is_sw1_pressed();
            system_policy_step(&power_policy, &power_input, &power_actions);
            if (power_actions.request_power_off) {
                ESP_LOGI(TAG, "recovery SW1 long press: power off");
                recovery_stop(ESP_OK, NULL);
            }
            recovery_service_cdc();
            (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);
            if (!system_io_external_power_present()) {
                recovery_stop(ESP_ERR_INVALID_STATE,
                              "USB VBUS lost during recovery wait");
            }
        } while (ret == ESP_ERR_TIMEOUT);
        if (ret != ESP_OK) {
            recovery_stop(ret, "recovery MSC ownership failed");
        }

        ret = firmware_update_process_recovery(true);
        if (ret == ESP_ERR_NOT_FOUND) {
            ESP_LOGI(TAG, "safe eject without UPDATE.BIN: normal startup");
            ret = recovery_release_storage();
            if (ret != ESP_OK) {
                recovery_stop(ret, "recovery exit cleanup failed");
            }
            return;
        }
        (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);
        if (!system_io_external_power_present()) {
            recovery_stop(ESP_ERR_INVALID_STATE,
                          "USB VBUS lost during recovery update");
        }
        firmware_update_get_diagnostics(&update_diagnostics);
        if ((update_diagnostics.state == FIRMWARE_UPDATE_PENDING_CONFIRMATION &&
             update_diagnostics.last_error != ESP_OK) ||
            update_diagnostics.state == FIRMWARE_UPDATE_STORAGE_BUSY) {
            recovery_stop(update_diagnostics.last_error,
                          "recovery pending-state cleanup failed");
        }
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "recovery update rejected: %s",
                     esp_err_to_name(ret));
        }
    }
}
