#include "app/worker_internal.h"

#include "app/app_resources.h"
#include "app/app_tasks.h"
#include "domain/shutdown_policy.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "platform/app_power.h"
#include "platform/ble_vario.h"
#include "platform/board.h"
#include "platform/sd_card_storage.h"
#include "platform/usb_device_service.h"

#define SHUTDOWN_DEADLINE_MS SYSTEM_POLICY_SHUTDOWN_DEADLINE_MS
#define SHUTDOWN_WAIT_SLICE_MS UINT32_C(250)

static const char *TAG = "shutdown";

static uint32_t shutdown_remaining_ms(int64_t deadline_us) {
    return system_policy_shutdown_remaining_ms(
        deadline_us, esp_timer_get_time());
}

static bool wait_for_shutdown_bits(EventGroupHandle_t event_group,
                                   EventBits_t wait_mask,
                                   int64_t deadline_us) {
    if (wait_mask == 0U) {
        return true;
    }
    if (event_group == NULL) {
        return false;
    }
    for (;;) {
        uint32_t remaining_ms = shutdown_remaining_ms(deadline_us);
        uint32_t wait_ms = remaining_ms;
        EventBits_t bits;

        if (wait_ms > SHUTDOWN_WAIT_SLICE_MS) {
            wait_ms = SHUTDOWN_WAIT_SLICE_MS;
        }
        if (remaining_ms == 0U) {
            return false;
        }
        bits = xEventGroupWaitBits(event_group, wait_mask, pdFALSE, pdTRUE,
                                   pdMS_TO_TICKS(wait_ms));
        feed_critical_watchdog(WATCHDOG_ACTOR_SYSTEM, true);
        if ((bits & wait_mask) == wait_mask) {
            return true;
        }
    }
}

/* One shutdown per boot. These objects outlive a stalled SDK call and cannot
 * notify the GPIO wake loop or touch power hold after the deadline. */
#define CLEANUP_STACK_BYTES 8192U
static StaticTask_t cleanup_task;
static StackType_t cleanup_stack[CLEANUP_STACK_BYTES / sizeof(StackType_t)];
static StaticSemaphore_t completion_storage;
static SemaphoreHandle_t completion;
static int64_t cleanup_deadline_us;
static bool cleanup_ok;

static void shutdown_cleanup(void *arg) {
    (void) arg;
    bool ok = shutdown_remaining_ms(cleanup_deadline_us) != 0U &&
              usb_device_stop_before(cleanup_deadline_us) == ESP_OK;
    if (shutdown_remaining_ms(cleanup_deadline_us) == 0U ||
        sd_card_storage_deinit() != ESP_OK) {
        ok = false;
    }
    cleanup_ok = ok;
    (void) xSemaphoreGive(completion);
    vTaskDelete(NULL);
}

static bool finish_storage(int64_t deadline_us) {
    cleanup_deadline_us = deadline_us;
    completion = xSemaphoreCreateBinaryStatic(&completion_storage);
    if (completion == NULL ||
        xTaskCreateStaticPinnedToCore(shutdown_cleanup, "shutdown_io",
                                      CLEANUP_STACK_BYTES, NULL, tskIDLE_PRIORITY + 1U,
                                      cleanup_stack, &cleanup_task, 0) == NULL) {
        return false;
    }
    for (;;) {
        uint32_t wait_ms = shutdown_remaining_ms(deadline_us);
        if (wait_ms == 0U) {
            return false;
        }
        if (wait_ms > SHUTDOWN_WAIT_SLICE_MS) {
            wait_ms = SHUTDOWN_WAIT_SLICE_MS;
        }
        if (xSemaphoreTake(completion, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
            return cleanup_ok && shutdown_remaining_ms(deadline_us) != 0U;
        }
        feed_critical_watchdog(WATCHDOG_ACTOR_SYSTEM, true);
    }
}

void request_power_off(system_snapshot_t *snapshot) {
    EventGroupHandle_t event_group = app_resources_event_group();
    EventBits_t wait_mask =
        app_tasks_active_ack_mask() & ~APP_EVENT_SYSTEM_ACK;
    int64_t shutdown_started_us = esp_timer_get_time();
    int64_t shutdown_deadline_us =
        shutdown_started_us +
        (int64_t) SHUTDOWN_DEADLINE_MS * INT64_C(1000);
    EventBits_t non_audio_wait_mask =
        wait_mask & ~APP_EVENT_AUDIO_ACK;
    EventBits_t quiesce_wait_mask =
        non_audio_wait_mask | APP_EVENT_AUDIO_QUIESCED;
    bool workers_quiesced = false;
    bool shutdown_sound_done = false;
    bool cleanup_complete = false;
    bool sleep_blocked = true;
    bool safe_sleep_enabled = false;

    watchdog_service_mark_stage(WATCHDOG_STAGE_SHUTTING_DOWN);
    feed_critical_watchdog(WATCHDOG_ACTOR_SYSTEM, true);
    if (snapshot != NULL) {
        snapshot->power_off_requested = true;
        snapshot->timestamp_us = shutdown_started_us;
        (void) app_resources_publish_system(snapshot);
    }

    board_set_status_leds(false, false);
    if (event_group != NULL) {
        (void) xEventGroupClearBits(
            event_group,
            APP_EVENT_AUDIO_QUIESCED | APP_EVENT_SHUTDOWN_SOUND_REQUEST |
                APP_EVENT_SHUTDOWN_SOUND_DONE |
                APP_EVENT_SHUTDOWN_SOUND_ABORT);
        (void) xEventGroupSetBits(event_group, APP_EVENT_STOP_REQUEST);
    }

    // The BLE worker owns all potentially blocking GAP and host stop calls.
    ble_vario_gate_tx();
    workers_quiesced = wait_for_shutdown_bits(
        event_group, quiesce_wait_mask, shutdown_deadline_us);
    if (system_policy_can_start_shutdown_sound(
            workers_quiesced,
            shutdown_remaining_ms(shutdown_deadline_us),
            SHUTDOWN_SOUND_TOTAL_MS)) {
        (void) xEventGroupSetBits(event_group,
                                  APP_EVENT_SHUTDOWN_SOUND_REQUEST);
        shutdown_sound_done = wait_for_shutdown_bits(
            event_group,
            APP_EVENT_SHUTDOWN_SOUND_DONE | APP_EVENT_AUDIO_ACK,
            shutdown_deadline_us);
    }
    if (!shutdown_sound_done && event_group != NULL) {
        (void) xEventGroupSetBits(event_group,
                                  APP_EVENT_SHUTDOWN_SOUND_ABORT);
        (void) wait_for_shutdown_bits(event_group, wait_mask, shutdown_deadline_us);
    }
    board_set_safe_indicators();
    if (event_group != NULL && shutdown_remaining_ms(shutdown_deadline_us) != 0U) {
        EventBits_t bits = xEventGroupGetBits(event_group);
        sleep_blocked = (bits & APP_EVENT_SAFE_SLEEP_BLOCKED) != 0U;
        if ((bits & wait_mask) == wait_mask) {
            cleanup_complete = finish_storage(shutdown_deadline_us);
        }
    }
    esp_err_t hold_result = board_set_power_hold(false);
    if (event_group != NULL) {
        (void) xEventGroupSetBits(event_group, APP_EVENT_SYSTEM_ACK);
    }
    if (shutdown_policy_can_sleep(cleanup_complete, sleep_blocked, hold_result == ESP_OK,
                                  shutdown_deadline_us, esp_timer_get_time())) {
        esp_err_t power_ret = app_power_prepare_safe_stop();

        if (power_ret != ESP_OK) {
            ESP_LOGW(TAG, "safe-stop light sleep unavailable: %s", esp_err_to_name(power_ret));
        } else {
            safe_sleep_enabled = true;
        }
    } else {
        ESP_LOGW(TAG, "safe-stop light sleep blocked because shutdown is incomplete");
    }
    enter_runtime_safe_stop(safe_sleep_enabled);
}
