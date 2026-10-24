#include "app/switch_check_service.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "app/app_resources.h"
#include "domain/switch_check.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "platform/usb_device_service.h"

#define SWITCH_CHECK_COMMAND_WAIT_MS UINT32_C(500)
#define SWITCH_CHECK_COMMAND_POLL_MS UINT32_C(10)

typedef enum {
    SWITCH_CHECK_REQUEST_NONE = 0,
    SWITCH_CHECK_REQUEST_BEGIN,
    SWITCH_CHECK_REQUEST_END,
} switch_check_request_t;

/* The console submits requests; only system_task changes live settings. */
static StaticSemaphore_t check_mutex_buffer;
static SemaphoreHandle_t check_mutex = NULL;
static switch_check_t check;
static system_snapshot_t current;
static switch_check_request_t request;
static bool request_failed;
static bool cleanup_pending;

void app_switch_check_init(void) {
    memset(&check, 0, sizeof(check));
    memset(&current, 0, sizeof(current));
    request = SWITCH_CHECK_REQUEST_NONE;
    request_failed = false;
    cleanup_pending = false;
    check_mutex = xSemaphoreCreateMutexStatic(&check_mutex_buffer);
}

void app_switch_check_step(system_snapshot_t *snapshot, system_policy_state_t *policy,
                           const system_policy_input_t *input, bool shutdown) {
    if (snapshot == NULL || policy == NULL || input == NULL || check_mutex == NULL ||
        xSemaphoreTake(check_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }
    int64_t now_us = esp_timer_get_time();
    uint32_t generation = usb_device_cdc_generation();
    bool connected = usb_device_cdc_connected();

    if (request == SWITCH_CHECK_REQUEST_BEGIN) {
        request_failed = shutdown || !connected || input->sw1_pressed ||
                         input->sw2_pressed || input->sw3_pressed ||
                         !switch_check_begin(&check, snapshot, now_us, generation);
        request = SWITCH_CHECK_REQUEST_NONE;
    }
    if (switch_check_restore_due(&check, now_us, generation, connected,
                                  shutdown || request == SWITCH_CHECK_REQUEST_END)) {
        cleanup_pending = true;
    }
    if (cleanup_pending) {
        /* Restore persisted fields even if selecting the profile must be retried.
         * No shutdown snapshot can contain inspection-modified NVS settings.
         */
        switch_check_restore_fields(&check, snapshot);
        system_policy_init(policy, input);
        if (app_resources_select_config(check.saved.parameter_number)) {
            cleanup_pending = false;
            check.active = false;
            check.restored = true;
        }
    }
    if (request == SWITCH_CHECK_REQUEST_END && !cleanup_pending) {
        request_failed = !check.restored;
        request = SWITCH_CHECK_REQUEST_NONE;
    }
    current = *snapshot;
    (void) xSemaphoreGive(check_mutex);
}

void app_switch_check_command(const char *verb, char *reply, size_t capacity) {
    if (verb == NULL || reply == NULL || capacity == 0U || check_mutex == NULL) {
        return;
    }
    bool wait = false;
    if (xSemaphoreTake(check_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (request != SWITCH_CHECK_REQUEST_NONE) {
        (void) snprintf(reply, capacity, "ERR SWITCH BUSY\r\n");
        (void) xSemaphoreGive(check_mutex);
        return;
    }
    if (strcasecmp(verb, "BEGIN") == 0) {
        if (check.active || cleanup_pending) {
            (void) snprintf(reply, capacity, "ERR SWITCH ACTIVE\r\n");
            (void) xSemaphoreGive(check_mutex);
            return;
        }
        request = SWITCH_CHECK_REQUEST_BEGIN;
        wait = true;
    } else if (strcasecmp(verb, "END") == 0) {
        request = SWITCH_CHECK_REQUEST_END;
        wait = true;
    } else if (strcasecmp(verb, "STATUS") == 0) {
        if (check.active && !cleanup_pending &&
            check.generation == usb_device_cdc_generation() &&
            !switch_check_restore_due(&check, esp_timer_get_time(), check.generation,
                                       usb_device_cdc_connected(), false)) {
            check.last_contact_us = esp_timer_get_time();
        }
    } else {
        (void) snprintf(reply, capacity, "ERR SWITCH COMMAND\r\n");
        (void) xSemaphoreGive(check_mutex);
        return;
    }
    (void) xSemaphoreGive(check_mutex);
    if (wait) {
        for (uint32_t elapsed_ms = 0U; elapsed_ms < SWITCH_CHECK_COMMAND_WAIT_MS;
             elapsed_ms += SWITCH_CHECK_COMMAND_POLL_MS) {
            vTaskDelay(pdMS_TO_TICKS(SWITCH_CHECK_COMMAND_POLL_MS));
            (void) xSemaphoreTake(check_mutex, portMAX_DELAY);
            bool done = request == SWITCH_CHECK_REQUEST_NONE;
            (void) xSemaphoreGive(check_mutex);
            if (done) {
                break;
            }
        }
    }
    (void) xSemaphoreTake(check_mutex, portMAX_DELAY);
    if (request != SWITCH_CHECK_REQUEST_NONE || (wait && request_failed)) {
        (void) snprintf(reply, capacity, "ERR SWITCH NOT_READY_OR_RESTORE_FAILED\r\n");
    } else {
        int64_t age_ms = -1;
        if (current.timestamp_us > 0) {
            age_ms = (esp_timer_get_time() - current.timestamp_us) / INT64_C(1000);
        }
        (void) snprintf(reply, capacity,
            "SWITCH active=%d restored=%d timestamp_us=%" PRId64 " age_ms=%" PRId64
            " sw1=%d sw2=%d sw3=%d volume=%d sink=%d parameter=%u dirty=%d"
            " volume_override=%d sink_override=%d power_off=%d\r\nOK\r\n",
            check.active, check.restored, current.timestamp_us, age_ms,
            current.sw1_pressed, current.sw2_pressed, current.sw3_pressed,
            (int) current.volume_level, current.sink_enabled_override,
            (unsigned int) current.parameter_number, current.switch_preferences_dirty,
            current.volume_override_active, current.sink_override_active,
            current.power_off_requested);
    }
    (void) xSemaphoreGive(check_mutex);
}
