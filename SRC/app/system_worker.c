#include "app/worker_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "app/app_resources.h"
#include "app/audio_sim_service.h"
#include "app/switch_check_service.h"
#include "domain/auto_power_off.h"
#include "domain/battery_level.h"
#include "domain/system_policy.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "platform/ble_vario.h"
#include "platform/board.h"
#include "platform/system_io.h"

#define BATTERY_SAMPLE_PERIOD_MS UINT32_C(100)

static const char *TAG = "app_tasks";

static app_config_profiles_t system_profile_snapshot;
static auto_power_off_state_t system_auto_power_off_state;
static app_config_t system_auto_power_off_config;
static vario_result_t system_auto_power_off_vario;
static gps_snapshot_t system_flight_state_gps;
static flight_state_detector_t system_flight_state_detector;
static uint32_t system_auto_power_off_config_revision = 0U;
static bool system_auto_power_off_config_revision_valid = false;
static switch_preferences_t initial_switch_preferences = {
    .volume_level = AUDIO_VOLUME_SMALL,
    .sink_enabled = true,
    .parameter_number = 1U,
};
static bool initial_switch_preferences_dirty = false;

void app_workers_set_switch_preferences(
    const switch_preferences_t *preferences, bool dirty) {
    switch_preferences_set_defaults(&initial_switch_preferences);
    initial_switch_preferences_dirty = dirty;
    if (preferences != NULL &&
        preferences->volume_level >= AUDIO_VOLUME_SMALL &&
        preferences->volume_level <= AUDIO_VOLUME_MUTE &&
        preferences->parameter_number >= APP_CONFIG_PROFILE_MIN_NUMBER &&
        preferences->parameter_number <= APP_CONFIG_PROFILE_MAX_NUMBER) {
        initial_switch_preferences = *preferences;
    }
}

static audio_volume_level_t next_volume_level(
    audio_volume_level_t current) {
    switch (current) {
    case AUDIO_VOLUME_SMALL:
        return AUDIO_VOLUME_MEDIUM;
    case AUDIO_VOLUME_MEDIUM:
        return AUDIO_VOLUME_LARGE;
    case AUDIO_VOLUME_LARGE:
        return AUDIO_VOLUME_MUTE;
    case AUDIO_VOLUME_MUTE:
    default:
        return AUDIO_VOLUME_SMALL;
    }
}

static void request_button_sound(audio_notification_kind_t kind,
                                 audio_volume_level_t volume_level,
                                 uint8_t repeat_count) {
    QueueHandle_t queue = app_resources_button_sound_queue();
    audio_notification_request_t request = {
        .kind = kind,
        .volume_level = volume_level,
        .repeat_count = repeat_count,
    };

    if (repeat_count == 0U || repeat_count > APP_CONFIG_PROFILE_MAX_NUMBER) {
        return;
    }
    if (queue == NULL) {
        ESP_LOGW(TAG, "button sound request queue unavailable");
        return;
    }
    (void) xQueueOverwrite(queue, &request);
}

static void request_sink_status_sound(audio_volume_level_t volume_level,
                                      bool sink_enabled,
                                      uint32_t frequency_hz) {
    QueueHandle_t queue = app_resources_button_sound_queue();
    audio_notification_request_t request = {
        .kind = AUDIO_NOTIFICATION_SINK_DISABLED,
        .volume_level = volume_level,
        .frequency_hz = frequency_hz,
        .repeat_count = 2U,
    };

    if (sink_enabled) {
        request.kind = AUDIO_NOTIFICATION_SINK_ENABLED;
        request.repeat_count = 1U;
    }
    if (queue == NULL) {
        ESP_LOGW(TAG, "button sound request queue unavailable");
        return;
    }
    (void) xQueueOverwrite(queue, &request);
}

static void toggle_sink_override(system_snapshot_t *snapshot,
                                 bool configured_sink_enabled) {
    bool current;

    if (snapshot == NULL) {
        return;
    }
    current = snapshot->sink_enabled_override;
    if (!snapshot->sink_override_active) {
        current = configured_sink_enabled;
    }
    snapshot->sink_enabled_override = !current;
    snapshot->sink_override_active = true;
}

static void update_switch_preferences_dirty(
    system_snapshot_t *snapshot,
    const switch_preferences_t *baseline, bool force_dirty) {
    if (snapshot == NULL || baseline == NULL) {
        return;
    }
    snapshot->switch_preferences_dirty =
        force_dirty ||
        snapshot->volume_level != baseline->volume_level ||
        snapshot->sink_enabled_override != baseline->sink_enabled ||
        snapshot->parameter_number != baseline->parameter_number;
}

static bool select_next_parameter_set(system_snapshot_t *snapshot) {
    if (snapshot == NULL ||
        !app_resources_select_next_config(&snapshot->parameter_number,
                                          &snapshot->parameter_set_count)) {
        ESP_LOGW(TAG, "parameter set switch failed");
        return false;
    }
    request_button_sound(AUDIO_NOTIFICATION_BUTTON,
                         selected_volume_level(snapshot),
                         snapshot->parameter_number);
    return true;
}

static bool system_gps_speed_available(const gps_snapshot_t *gps,
                                       const app_config_t *config,
                                       int64_t now_us) {
    int64_t stale_timeout_us = 0;

    if (gps == NULL || config == NULL || !gps->installed ||
        !gps->communicating || !gps->fix_valid || !gps->speed_valid ||
        !isfinite(gps->speed_kmh) || gps->speed_kmh < 0.0 ||
        gps->last_receive_us <= 0 || now_us < gps->last_receive_us) {
        return false;
    }
    stale_timeout_us =
        (int64_t) config->gps_send_interval_ms * INT64_C(3000);
    if (stale_timeout_us < INT64_C(3000000)) {
        stale_timeout_us = INT64_C(3000000);
    }
    return now_us - gps->last_receive_us <= stale_timeout_us;
}

void app_system_worker_task(void *context) {
    EventGroupHandle_t event_group = app_resources_event_group();
    system_policy_state_t switch_policy = {0};
    system_policy_input_t switch_input = {0};
    system_policy_actions_t switch_actions = {0};
    system_snapshot_t snapshot = {0};
    battery_display_state_t battery_display = {0};
    switch_preferences_t persisted_preferences =
        initial_switch_preferences;
    bool force_preferences_save = initial_switch_preferences_dirty;
    uint32_t battery_elapsed_ms = BATTERY_SAMPLE_PERIOD_MS;
    uint32_t led_elapsed_ms = 0U;
    bool storage_power_off_pending = false;
    bool low_battery_power_off_pending = false;
    bool watchdog_registered = false;

    (void) context;
    ESP_LOGI(TAG, "system_task started on core %d", xPortGetCoreID());
    watchdog_registered = register_critical_watchdog(
        WATCHDOG_ACTOR_SYSTEM, "system_task");
    auto_power_off_reset(&system_auto_power_off_state);
    flight_state_reset(&system_flight_state_detector);

    switch_input.sw1_pressed = board_is_sw1_pressed();
    switch_input.sw2_pressed = system_io_sw2_pressed();
    switch_input.sw3_pressed = system_io_sw3_pressed();
    system_policy_init(&switch_policy, &switch_input);
    snapshot.volume_override_active = true;
    snapshot.volume_level = persisted_preferences.volume_level;
    snapshot.sink_override_active = true;
    snapshot.sink_enabled_override = persisted_preferences.sink_enabled;
    snapshot.parameter_number = persisted_preferences.parameter_number;
    if (app_resources_copy_config_profiles(&system_profile_snapshot)) {
        snapshot.parameter_set_count =
            (uint8_t) system_profile_snapshot.count;
    }
    snapshot.switch_preferences_dirty = initial_switch_preferences_dirty;
    vTaskDelay(pdMS_TO_TICKS(SYSTEM_SAMPLE_PERIOD_MS));

    for (;;) {
        EventBits_t event_bits = 0U;
        if (event_group != NULL) {
            event_bits = xEventGroupGetBits(event_group);
        }
        bool imu_accel_calibration_required =
            (event_bits & APP_EVENT_IMU_ACCEL_CALIBRATION_REQUIRED) != 0U;
        bool storage_mode_active =
            (event_bits & APP_EVENT_STORAGE_MODE_REQUEST) != 0U;
        bool auto_power_off_issued = false;
        bool auto_power_off_config_valid = false;
        bool vario_copied = false;
        bool gps_copied = false;
        uint32_t auto_power_off_minutes = 0U;
        uint32_t auto_power_off_config_revision = 0U;
        flight_state_input_t motion_input = {0};
        flight_state_output_t motion_output = {0};

        if ((event_bits & APP_EVENT_FATAL_STATE) != 0U) {
            watchdog_service_mark_stage(WATCHDOG_STAGE_FATAL);
        } else if ((event_bits & APP_EVENT_BMP581_STARTUP_COMPLETE) != 0U) {
            watchdog_service_update_active();
        }

        snapshot.timestamp_us = esp_timer_get_time();
        switch_input.sw1_pressed = board_is_sw1_pressed();
        switch_input.sw2_pressed = system_io_sw2_pressed();
        switch_input.sw3_pressed = system_io_sw3_pressed();
        switch_input.imu_calibration_required =
            imu_accel_calibration_required;
        system_policy_step(&switch_policy, &switch_input, &switch_actions);
        snapshot.sw1_pressed = switch_actions.sw1_pressed;
        snapshot.sw2_pressed = switch_actions.sw2_pressed;
        snapshot.sw3_pressed = switch_actions.sw3_pressed;
        snapshot.sw1_hold_ms = switch_actions.sw1_hold_ms;
        snapshot.sw3_hold_ms = switch_actions.sw3_hold_ms;
        snapshot.external_power_present = system_io_external_power_present();

        auto_power_off_config_valid = app_resources_copy_config_with_revision(
            &system_auto_power_off_config,
            &auto_power_off_config_revision);
        if (auto_power_off_config_valid) {
            if (system_auto_power_off_config_revision_valid &&
                auto_power_off_config_revision !=
                    system_auto_power_off_config_revision) {
                auto_power_off_reset(&system_auto_power_off_state);
                flight_state_reset(&system_flight_state_detector);
            }
            system_auto_power_off_config_revision =
                auto_power_off_config_revision;
            system_auto_power_off_config_revision_valid = true;
            auto_power_off_minutes =
                system_auto_power_off_config.auto_power_off_minutes;
        } else {
            system_auto_power_off_config_revision_valid = false;
        }
        vario_copied =
            app_resources_copy_vario(&system_auto_power_off_vario);
        gps_copied = app_resources_copy_gps(&system_flight_state_gps);
        if (!gps_copied) {
            memset(&system_flight_state_gps, 0,
                   sizeof(system_flight_state_gps));
        }
        if (!auto_power_off_config_valid) {
            auto_power_off_reset(&system_auto_power_off_state);
            flight_state_reset(&system_flight_state_detector);
        } else {
            motion_input.now_us = snapshot.timestamp_us;
            motion_input.gps_speed_threshold_kmh =
                system_auto_power_off_config
                    .flight_gps_speed_threshold_kmh;
            motion_input.stationary_confirm_seconds =
                system_auto_power_off_config.stationary_confirm_seconds;
            motion_input.vario_available =
                vario_copied && system_auto_power_off_vario.estimate_valid;
            motion_input.vario_timestamp_us =
                system_auto_power_off_vario.timestamp_us;
            motion_input.altitude_m =
                system_auto_power_off_vario.altitude_m;
            motion_input.gps_available = gps_copied &&
                system_gps_speed_available(
                    &system_flight_state_gps,
                    &system_auto_power_off_config,
                    snapshot.timestamp_us);
            motion_input.gps_sequence = system_flight_state_gps.sequence;
            motion_input.gps_speed_kmh =
                (float) system_flight_state_gps.speed_kmh;
            flight_state_update(&system_flight_state_detector,
                                &motion_input, &motion_output);
            auto_power_off_issued = auto_power_off_update(
                &system_auto_power_off_state, auto_power_off_minutes,
                snapshot.external_power_present || storage_mode_active,
                motion_output.state == FLIGHT_STATE_STATIONARY,
                motion_output.stationary_since_us,
                snapshot.timestamp_us);
        }
        snapshot.motion_state = motion_output.state;
        snapshot.motion_evidence = motion_output.evidence;
        snapshot.motion_state_elapsed_s =
            motion_output.state_elapsed_seconds;
        snapshot.stationary_elapsed_s =
            motion_output.stationary_candidate_elapsed_seconds;
        snapshot.motion_gps_high_speed_elapsed_s =
            motion_output.gps_high_speed_elapsed_seconds;
        snapshot.motion_gps_high_speed_updates =
            motion_output.gps_high_speed_updates;
        snapshot.motion_gps_high_speed_pending =
            motion_output.gps_high_speed_pending;
        snapshot.auto_power_off_elapsed_s =
            auto_power_off_elapsed_seconds(
                &system_auto_power_off_state, snapshot.timestamp_us);
        snapshot.motion_altitude_range_m =
            motion_output.altitude_range_m;
        snapshot.motion_vario_used = motion_output.vario_used;
        snapshot.motion_gps_used = motion_output.gps_used;

        if (switch_actions.advance_volume || switch_actions.toggle_sink ||
            switch_actions.select_next_profile || switch_actions.request_calibration_skip ||
            switch_actions.request_power_off) {
            app_audio_sim_end(AUDIO_SIM_END_SWITCH);
        }
        if (switch_actions.advance_volume) {
            audio_notification_kind_t kind = AUDIO_NOTIFICATION_BUTTON;

            snapshot.volume_level =
                next_volume_level(snapshot.volume_level);
            snapshot.volume_override_active = true;
            update_switch_preferences_dirty(
                &snapshot, &persisted_preferences,
                force_preferences_save);
            if (snapshot.volume_level == AUDIO_VOLUME_MUTE) {
                kind = AUDIO_NOTIFICATION_VOLUME_MUTED;
            }
            request_button_sound(kind, snapshot.volume_level, 1U);
        }
        if (switch_actions.toggle_sink) {
            app_config_t sink_config = {0};

            if (!app_resources_copy_config(&sink_config)) {
                app_config_set_defaults(&sink_config);
            }
            toggle_sink_override(&snapshot, sink_config.sink_enabled);
            update_switch_preferences_dirty(
                &snapshot, &persisted_preferences,
                force_preferences_save);
            request_sink_status_sound(selected_volume_level(&snapshot),
                                      snapshot.sink_enabled_override,
                                      sink_config.sink_freq_start_hz);
        }
        if (switch_actions.select_next_profile &&
            select_next_parameter_set(&snapshot)) {
            update_switch_preferences_dirty(
                &snapshot, &persisted_preferences,
                force_preferences_save);
        }
        if (switch_actions.request_calibration_skip) {
            if (event_group != NULL) {
                (void) xEventGroupSetBits(
                    event_group,
                    APP_EVENT_IMU_ACCEL_CALIBRATION_SKIP_REQUEST);
            }
            ESP_LOGW(TAG,
                     "SW3 long press requested initial IMU calibration skip");
        }

        battery_elapsed_ms += SYSTEM_SAMPLE_PERIOD_MS;
        if (battery_elapsed_ms >= BATTERY_SAMPLE_PERIOD_MS) {
            system_io_battery_diagnostics_t diagnostics = {0};

            snapshot.battery_valid = system_io_read_battery_voltage(&snapshot.battery_voltage_v);
            snapshot.battery_display_valid = battery_display_update(
                &battery_display, snapshot.battery_valid,
                snapshot.battery_voltage_v, snapshot.timestamp_us,
                &snapshot.battery_display_voltage_v);
            system_io_get_battery_diagnostics(&diagnostics);
            snapshot.battery_raw = diagnostics.last_raw;
            snapshot.battery_adc_mv =
                diagnostics.last_calibrated_mv;
            snapshot.battery_sample_count =
                diagnostics.valid_sample_count;
            snapshot.battery_error_count = diagnostics.error_count;
            snapshot.battery_saturation_count =
                diagnostics.saturation_count;
            battery_elapsed_ms = 0U;
            if (!low_battery_power_off_pending &&
                battery_power_shutdown_required(
                    snapshot.external_power_present, snapshot.battery_valid,
                    snapshot.battery_voltage_v)) {
                low_battery_power_off_pending = true;
                ESP_LOGW(TAG,
                         "low battery shutdown requested: voltage=%.2f V threshold=%.2f V",
                         (double) snapshot.battery_voltage_v,
                         (double) BATTERY_RUNTIME_SHUTDOWN_V);
            }
        }

        set_lifecycle_leds(
            led_elapsed_ms, switch_actions.sw1_hold_ms,
            snapshot.external_power_present, snapshot.battery_valid,
            snapshot.battery_voltage_v);
        if ((event_bits & APP_EVENT_BMP581_STARTUP_COMPLETE) != 0U) {
            led_elapsed_ms += SYSTEM_SAMPLE_PERIOD_MS;
        }

        app_switch_check_step(
            &snapshot, &switch_policy, &switch_input,
            switch_actions.request_power_off || auto_power_off_issued ||
                low_battery_power_off_pending || storage_power_off_pending ||
                (event_bits & (APP_EVENT_STOP_REQUEST | APP_EVENT_FATAL_STATE)) != 0U);
        (void) app_resources_publish_system(&snapshot);

        if (auto_power_off_issued) {
            ESP_LOGI(TAG,
                     "automatic power-off requested after %" PRIu32
                     " stationary minutes (motion_state=%s)",
                     auto_power_off_minutes,
                     flight_state_name(snapshot.motion_state));
        }
        if (storage_mode_active &&
            (switch_actions.request_power_off || auto_power_off_issued ||
             low_battery_power_off_pending)) {
            if (!storage_power_off_pending) {
                ESP_LOGI(TAG,
                         "power-off request deferred until MSC writes complete");
            }
            storage_power_off_pending = true;
        } else if (!storage_mode_active &&
                   (storage_power_off_pending ||
                    switch_actions.request_power_off ||
                    auto_power_off_issued ||
                    low_battery_power_off_pending)) {
            storage_power_off_pending = false;
            request_power_off(&snapshot);
        }

        feed_critical_watchdog(WATCHDOG_ACTOR_SYSTEM,
                               watchdog_registered);
        vTaskDelay(pdMS_TO_TICKS(SYSTEM_SAMPLE_PERIOD_MS));
    }
}
