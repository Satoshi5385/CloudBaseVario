#include "app/worker_internal.h"

#include "app/app_resources.h"
#include "app/app_tasks.h"
#include "domain/shutdown_policy.h"
#include "esp_log.h"
#include "esp_timer.h"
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
    bool all_workers_stopped = false;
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

    ble_vario_begin_shutdown();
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
    }
    if (event_group != NULL) {
        EventBits_t bits = xEventGroupGetBits(event_group);

        all_workers_stopped = (bits & wait_mask) == wait_mask;
    } else {
        all_workers_stopped = wait_mask == 0U;
    }
    if (event_group != NULL &&
        (xEventGroupGetBits(event_group) & APP_EVENT_SAFE_SLEEP_BLOCKED) != 0U) {
        all_workers_stopped = false;
    }
    if (all_workers_stopped) {
        esp_err_t usb_ret = usb_device_stop();

        if (usb_ret != ESP_OK) {
            ESP_LOGW(TAG, "safe-stop TinyUSB shutdown failed: %s",
                     esp_err_to_name(usb_ret));
            all_workers_stopped = false;
        }
    }
    if (event_group != NULL) {
        (void) xEventGroupSetBits(event_group, APP_EVENT_SYSTEM_ACK);
    }
    board_set_safe_indicators();
    if (sd_card_storage_deinit() != ESP_OK) {
        all_workers_stopped = false;
    }
    (void) board_set_power_hold(false);
    if (all_workers_stopped) {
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
