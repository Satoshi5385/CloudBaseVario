#include "app/worker_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "app/app_resources.h"
#include "app/app_tasks.h"
#include "domain/shutdown_policy.h"
#include "domain/system_policy.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "platform/app_power.h"
#include "platform/ble_vario.h"
#include "platform/board.h"
#include "platform/safe_stop_wake.h"
#include "platform/sd_card_storage.h"
#include "platform/system_io.h"
#include "platform/usb_device_service.h"

#define POWER_OFF_HOLD_MS SYSTEM_POLICY_POWER_OFF_HOLD_MS
#define SHUTDOWN_DEADLINE_MS SYSTEM_POLICY_SHUTDOWN_DEADLINE_MS
#define SAFE_STOP_QUALIFICATION_PERIOD_MS UINT32_C(10)
#define SAFE_STOP_WATCHDOG_PERIOD_MS UINT32_C(1000)
#define SHUTDOWN_WAIT_SLICE_MS UINT32_C(250)

static const char *TAG = "app_tasks";

typedef system_policy_button_t button_debounce_t;

static bool debounce_button(button_debounce_t *state, bool pressed) {
    return system_policy_debounce(state, pressed);
}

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

static void safe_stop_interaction_begin(bool safe_sleep_enabled) {
    if (safe_sleep_enabled) {
        esp_err_t ret = app_power_safe_stop_interaction_begin();

        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SAFE_STOP interaction sleep lock failed: %s",
                     esp_err_to_name(ret));
        }
    }
}

static void safe_stop_interaction_end(bool safe_sleep_enabled) {
    if (safe_sleep_enabled) {
        esp_err_t ret = app_power_safe_stop_interaction_end();

        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SAFE_STOP interaction sleep unlock failed: %s",
                     esp_err_to_name(ret));
        }
    }
}

static bool safe_stop_confirm_level(bool target_pressed,
                                    watchdog_actor_t watchdog_actor) {
    button_debounce_t sw1 = {0};

    sw1.candidate_pressed = target_pressed;
    sw1.stable_pressed = !target_pressed;
    for (;;) {
        bool pressed = debounce_button(&sw1, board_is_sw1_pressed());

        if (sw1.stable_valid) {
            return pressed == target_pressed;
        }
        vTaskDelay(pdMS_TO_TICKS(SAFE_STOP_QUALIFICATION_PERIOD_MS));
        (void) watchdog_service_feed(watchdog_actor);
    }
}

static void safe_stop_restart_power_on(void) {
    esp_err_t ret = board_set_power_hold(true);

    if (ret == ESP_OK) {
        ret = watchdog_service_request_safe_stop_resume();
        if (ret != ESP_OK) {
            (void) board_set_power_hold(false);
        }
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SAFE_STOP power-on restart rejected: %s",
                 esp_err_to_name(ret));
        board_set_safe_indicators();
        return;
    }
    esp_restart();
}

static void safe_stop_qualify_power_on(bool safe_sleep_enabled,
                                       watchdog_actor_t watchdog_actor) {
    button_debounce_t sw1 = {
        .candidate_pressed = true,
        .stable_pressed = false,
    };
    uint32_t hold_time_ms = 0U;

    safe_stop_interaction_begin(safe_sleep_enabled);
    for (;;) {
        bool pressed = debounce_button(&sw1, board_is_sw1_pressed());

        if (sw1.stable_valid && !pressed) {
            board_set_safe_indicators();
            safe_stop_interaction_end(safe_sleep_enabled);
            return;
        }
        if (sw1.stable_valid && pressed) {
            hold_time_ms = system_policy_increment_ms(hold_time_ms);
            board_set_status_leds_brightness(
                system_policy_power_on_brightness(
                    hold_time_ms, POWER_ON_HOLD_MS),
                false);
            if (hold_time_ms >= POWER_ON_HOLD_MS) {
                safe_stop_restart_power_on();
                safe_stop_interaction_end(safe_sleep_enabled);
                return;
            }
        } else {
            board_set_safe_indicators();
        }
        vTaskDelay(pdMS_TO_TICKS(SAFE_STOP_QUALIFICATION_PERIOD_MS));
        (void) watchdog_service_feed(watchdog_actor);
    }
}

static void run_safe_stop_polling_fallback(bool safe_sleep_enabled,
                                           watchdog_actor_t watchdog_actor) {
    button_debounce_t sw1 = {0};
    uint32_t hold_time_ms = 0U;
    bool was_released = false;
    bool interaction_active = false;

    sw1.candidate_pressed = board_is_sw1_pressed();
    sw1.stable_pressed = sw1.candidate_pressed;

    for (;;) {
        bool pressed = debounce_button(&sw1, board_is_sw1_pressed());
        bool power_on_hold_active = false;

        if (sw1.stable_valid && !pressed) {
            was_released = true;
            hold_time_ms = 0U;
        } else if (sw1.stable_valid && was_released) {
            if (!interaction_active) {
                safe_stop_interaction_begin(safe_sleep_enabled);
                interaction_active = true;
            }
            hold_time_ms = system_policy_increment_ms(hold_time_ms);
            power_on_hold_active = true;
        }
        if (!power_on_hold_active && interaction_active) {
            safe_stop_interaction_end(safe_sleep_enabled);
            interaction_active = false;
        }
        if (power_on_hold_active) {
            board_set_status_leds_brightness(
                system_policy_power_on_brightness(
                    hold_time_ms, POWER_ON_HOLD_MS),
                false);
        } else {
            board_set_safe_indicators();
        }
        if (power_on_hold_active && hold_time_ms >= POWER_ON_HOLD_MS) {
            safe_stop_restart_power_on();
            hold_time_ms = 0U;
            was_released = false;
        }

        vTaskDelay(pdMS_TO_TICKS(SAFE_STOP_QUALIFICATION_PERIOD_MS));
        (void) watchdog_service_feed(watchdog_actor);
    }
}

static void run_safe_stop_loop(bool safe_sleep_enabled,
                               watchdog_actor_t watchdog_actor) {
    esp_err_t wake_ret;

    watchdog_service_mark_stage(WATCHDOG_STAGE_SAFE_STOP);
    (void) watchdog_service_feed(watchdog_actor);
    wake_ret = safe_stop_wake_init(xTaskGetCurrentTaskHandle());
    if (wake_ret != ESP_OK) {
        ESP_LOGW(TAG, "SAFE_STOP GPIO wake unavailable: %s",
                 esp_err_to_name(wake_ret));
        run_safe_stop_polling_fallback(safe_sleep_enabled, watchdog_actor);
    }

    for (;;) {
        bool release_confirmed;

        if (board_is_sw1_pressed()) {
            wake_ret = safe_stop_wake_arm(false);
            if (wake_ret != ESP_OK) {
                break;
            }
            while (board_is_sw1_pressed()) {
                (void) ulTaskNotifyTake(
                    pdTRUE,
                    pdMS_TO_TICKS(SAFE_STOP_WATCHDOG_PERIOD_MS));
                (void) watchdog_service_feed(watchdog_actor);
            }
            safe_stop_wake_disarm();
        }

        safe_stop_interaction_begin(safe_sleep_enabled);
        release_confirmed = safe_stop_confirm_level(
            false, watchdog_actor);
        safe_stop_interaction_end(safe_sleep_enabled);
        if (!release_confirmed) {
            continue;
        }

        wake_ret = safe_stop_wake_arm(true);
        if (wake_ret != ESP_OK) {
            break;
        }
        while (!board_is_sw1_pressed()) {
            (void) ulTaskNotifyTake(
                pdTRUE,
                pdMS_TO_TICKS(SAFE_STOP_WATCHDOG_PERIOD_MS));
            (void) watchdog_service_feed(watchdog_actor);
        }
        safe_stop_wake_disarm();
        safe_stop_qualify_power_on(safe_sleep_enabled, watchdog_actor);
    }

    safe_stop_wake_deinit();
    ESP_LOGW(TAG, "SAFE_STOP GPIO wake failed; using 10 ms polling");
    run_safe_stop_polling_fallback(safe_sleep_enabled, watchdog_actor);
}

void app_workers_run_safe_stop(void) {
    esp_err_t usb_ret;
    esp_err_t sd_ret;
    esp_err_t power_ret;
    bool safe_sleep_enabled = false;

    board_set_safe_indicators();
    usb_ret = usb_device_stop();
    sd_ret = sd_card_storage_deinit();
    (void) board_set_power_hold(false);
    if (usb_ret == ESP_OK && sd_ret == ESP_OK) {
        power_ret = app_power_prepare_safe_stop();
        if (power_ret == ESP_OK) {
            safe_sleep_enabled = true;
        } else {
            ESP_LOGW(TAG, "early SAFE_STOP light sleep unavailable: %s",
                     esp_err_to_name(power_ret));
        }
    } else {
        ESP_LOGW(TAG, "early SAFE_STOP storage shutdown incomplete: usb=%s sd=%s",
                 esp_err_to_name(usb_ret), esp_err_to_name(sd_ret));
    }
    run_safe_stop_loop(safe_sleep_enabled, WATCHDOG_ACTOR_STARTUP);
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
    run_safe_stop_loop(safe_sleep_enabled, WATCHDOG_ACTOR_SYSTEM);
}

void app_workers_run_fatal_fallback(void) {
    button_debounce_t sw1 = {0};
    uint32_t hold_time_ms = 0U;
    uint32_t led_elapsed_ms = 0U;
    bool was_released = false;

    sw1.candidate_pressed = board_is_sw1_pressed();
    sw1.stable_pressed = sw1.candidate_pressed;
    watchdog_service_mark_stage(WATCHDOG_STAGE_FATAL);
    vTaskDelay(pdMS_TO_TICKS(SYSTEM_SAMPLE_PERIOD_MS));
    (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);

    for (;;) {
        bool pressed = debounce_button(&sw1, board_is_sw1_pressed());

        if (sw1.stable_valid && !pressed) {
            was_released = true;
            hold_time_ms = 0U;
        } else if (sw1.stable_valid && was_released) {
            hold_time_ms += SYSTEM_SAMPLE_PERIOD_MS;
        } else {
            /* Ignore the switch that was already held during startup. */
        }

        set_lifecycle_leds(led_elapsed_ms, 0U, false, false, 0.0f);
        led_elapsed_ms += SYSTEM_SAMPLE_PERIOD_MS;

        if (was_released && hold_time_ms >= POWER_OFF_HOLD_MS) {
            app_workers_run_safe_stop();
        }

        vTaskDelay(pdMS_TO_TICKS(SYSTEM_SAMPLE_PERIOD_MS));
        (void) watchdog_service_feed(WATCHDOG_ACTOR_STARTUP);
    }
}
