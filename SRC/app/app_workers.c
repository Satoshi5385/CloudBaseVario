#include "app/worker_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "app/app_resources.h"
#include "domain/system_policy.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "platform/ble_vario.h"
#include "platform/board.h"

static const char *TAG = "app_tasks";

bool app_stop_requested(void) {
    EventGroupHandle_t event_group = app_resources_event_group();
    EventBits_t bits = 0U;

    if (event_group == NULL) {
        return false;
    }
    bits = xEventGroupGetBits(event_group);
    return (bits & APP_EVENT_STOP_REQUEST) != 0U;
}

bool app_fatal_state(void) {
    EventGroupHandle_t event_group = app_resources_event_group();
    EventBits_t bits = 0U;

    if (event_group == NULL) {
        return true;
    }
    bits = xEventGroupGetBits(event_group);
    return (bits & APP_EVENT_FATAL_STATE) != 0U;
}

static EventBits_t app_event_bits(void) {
    EventGroupHandle_t event_group = app_resources_event_group();

    if (event_group == NULL) {
        return 0U;
    }
    return xEventGroupGetBits(event_group);
}

void post_runtime_diagnostic(diagnostic_event_type_t type,
                             esp_err_t detail) {
    diagnostic_event_t event = {
        .type = type,
        .timestamp_us = esp_timer_get_time(),
        .detail = (int32_t) detail,
    };

    (void) app_resources_post_diagnostic(&event);
}

bool register_critical_watchdog(watchdog_actor_t actor,
                                const char *task_name) {
    EventGroupHandle_t event_group = app_resources_event_group();
    esp_err_t result = watchdog_service_register_current(actor);

    if (result == ESP_OK) {
        return true;
    }
    ESP_LOGE(TAG, "%s watchdog registration failed: %s", task_name,
             esp_err_to_name(result));
    post_runtime_diagnostic(DIAGNOSTIC_EVENT_TASK_FAILURE, result);
    if (event_group != NULL) {
        (void) xEventGroupSetBits(event_group, APP_EVENT_FATAL_STATE);
    }
    watchdog_service_mark_stage(WATCHDOG_STAGE_FATAL);
    return false;
}

void feed_critical_watchdog(watchdog_actor_t actor,
                            bool watchdog_registered) {
    if (watchdog_registered) {
        (void) watchdog_service_feed(actor);
    }
}

void unregister_critical_watchdog(watchdog_actor_t actor,
                                  bool *watchdog_registered) {
    if (watchdog_registered != NULL && *watchdog_registered) {
        (void) watchdog_service_unregister_current(actor);
        *watchdog_registered = false;
    }
}

void acknowledge_and_delete(EventBits_t acknowledgement_bit) {
    EventGroupHandle_t event_group = app_resources_event_group();

    if (event_group != NULL) {
        (void) xEventGroupSetBits(event_group, acknowledgement_bit);
    }
    vTaskDelete(NULL);
}

void add_saturating_u32(uint32_t *counter, uint32_t increment) {
    if (counter == NULL) {
        return;
    }
    if (UINT32_MAX - *counter < increment) {
        *counter = UINT32_MAX;
    } else {
        *counter += increment;
    }
}

void set_lifecycle_leds(uint32_t elapsed_ms, uint32_t sw1_hold_ms,
                        bool external_power_present,
                        bool battery_valid, float battery_voltage_v) {
    const board_identity_t *identity = board_active_identity();
    EventBits_t bits = app_event_bits();
    vario_result_t result = {0};
    system_led_policy_input_t input = {
        .elapsed_ms = elapsed_ms,
        .sw1_hold_ms = sw1_hold_ms,
        .battery_voltage_v = battery_voltage_v,
        .fatal = (bits & APP_EVENT_FATAL_STATE) != 0U,
        .fatal_bmp581 = (bits & APP_EVENT_FATAL_BMP581) != 0U,
        .bmp581_startup_complete =
            (bits & APP_EVENT_BMP581_STARTUP_COMPLETE) != 0U,
        .bmp581_recovering =
            (bits & APP_EVENT_BMP581_RECOVERING) != 0U,
        .imu_calibrating =
            (bits & APP_EVENT_IMU_CALIBRATING) != 0U,
        .imu_degraded = (bits & APP_EVENT_IMU_DEGRADED) != 0U,
        .storage_mode_active =
            (bits & APP_EVENT_STORAGE_MODE_REQUEST) != 0U,
        .external_power_present = external_power_present,
        .battery_valid = battery_valid,
        .ble_notify_active = ble_vario_notify_active(),
        .gps_installed = identity != NULL && identity->gps_installed == 1U,
        .gps_fix_valid = app_resources_gps_fix_valid(),
    };
    system_led_policy_output_t output = {0};

    input.vario_available = app_resources_copy_vario(&result);
    input.pressure_valid = result.pressure_valid;
    input.climb_rate_valid = result.climb_rate_valid;
    input.estimator_warming_up = result.estimator_warming_up;
    system_policy_select_leds(&input, &output);
    board_set_status_leds_brightness(
        output.green_brightness_percent, output.yellow_on);
}

static audio_volume_level_t config_volume_level(
    const app_config_t *config) {
    if (config == NULL || !config->audio_enabled) {
        return AUDIO_VOLUME_MUTE;
    }
    switch (config->audio_amp_mode) {
    case 2U:
        return AUDIO_VOLUME_MEDIUM;
    case 3U:
        return AUDIO_VOLUME_LARGE;
    case 1U:
    default:
        return AUDIO_VOLUME_SMALL;
    }
}

audio_volume_level_t selected_volume_level(
    const system_snapshot_t *system) {
    app_config_t config = {0};

    if (system != NULL && system->volume_override_active) {
        switch (system->volume_level) {
        case AUDIO_VOLUME_SMALL:
        case AUDIO_VOLUME_MEDIUM:
        case AUDIO_VOLUME_LARGE:
        case AUDIO_VOLUME_MUTE:
            return system->volume_level;
        default:
            return AUDIO_VOLUME_MUTE;
        }
    }
    if (!app_resources_copy_config(&config)) {
        app_config_set_defaults(&config);
    }
    return config_volume_level(&config);
}
