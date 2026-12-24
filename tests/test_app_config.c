#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "domain/app_config.h"

static bool has_parameter(const char *name) {
    for (size_t index = 0U; index < app_config_parameter_count(); index++) {
        app_parameter_info_t info = {0};

        if (app_config_parameter_info(index, &info) &&
            strcmp(info.name, name) == 0) {
            return true;
        }
    }
    return false;
}

static void test_parameter_contract(void) {
    app_config_t config = {0};
    size_t shared_count = 0U;
    size_t profile_count = 0U;

    app_config_set_defaults(&config);
    assert(app_config_parameter_count() == 33U);
    assert(config.auto_power_off_minutes == 60U);
    assert(fabsf(config.flight_gps_speed_threshold_kmh - 10.0f) < 0.001f);
    assert(config.stationary_confirm_seconds == 60U);
    assert(config.bluetooth_battery_mode ==
           APP_BLUETOOTH_BATTERY_MODE_PERCENT);
    assert(config.bluetooth_tx_power == APP_BLUETOOTH_TX_POWER_LOW);
    assert(config.bluetooth_notify_rate_hz == 10U);
    assert(config.gps_send_interval_ms == 1000U);
    assert(config.audio_climb_rate_average_s == 1.0f);
    assert(!config.audio_mute_when_stationary);
    assert(config.predictive_interval_ms == 1000U);
    assert(config.predictive_duration_ms == 150U);
    assert(config.predictive_min_mps == 0.01f);
    assert(has_parameter("audio_climb_rate_average_s"));
    assert(has_parameter("audio_mute_when_stationary"));
    assert(has_parameter("predictive_interval_ms"));
    assert(has_parameter("predictive_duration_ms"));
    assert(has_parameter("bluetooth_battery_mode"));
    assert(has_parameter("bluetooth_tx_power"));
    assert(has_parameter("bluetooth_notify_rate_hz"));
    assert(has_parameter("gps_send_interval_ms"));
    assert(has_parameter("flight_gps_speed_threshold_kmh"));
    assert(has_parameter("stationary_confirm_seconds"));
    assert(!has_parameter("i2c_reinit_error_count"));
    assert(!has_parameter("imu_mahony_kp"));
    assert(!has_parameter("imu_mahony_ki"));
    assert(!has_parameter("lift_confirm_distance_m"));
    assert(!has_parameter("sink_confirm_distance_m"));
    assert(!has_parameter("predictive_freq_hz"));
    assert(!has_parameter("predictive_max_mps"));
    for (size_t index = 0U; index < app_config_parameter_count(); index++) {
        app_parameter_info_t info = {0};

        assert(app_config_parameter_info(index, &info));
        if (info.scope == APP_PARAMETER_SCOPE_SHARED) {
            shared_count++;
        } else if (info.scope == APP_PARAMETER_SCOPE_PROFILE) {
            profile_count++;
        }
    }
    assert(shared_count == 10U);
    assert(profile_count == 23U);
    assert(app_config_validate(&config));
    assert(app_config_set_text(&config,
                               "flight_gps_speed_threshold_kmh", "100"));
    assert(!app_config_set_text(&config,
                                "flight_gps_speed_threshold_kmh", "100.1"));
    assert(app_config_set_text(&config, "flight_gps_speed_threshold_kmh", "1"));
    assert(!app_config_set_text(&config, "flight_gps_speed_threshold_kmh", "0.9"));
    assert(app_config_set_text(&config, "stationary_confirm_seconds", "600"));
    assert(!app_config_set_text(&config, "stationary_confirm_seconds", "601"));
    assert(app_config_set_text(&config, "stationary_confirm_seconds", "10"));
    assert(!app_config_set_text(&config, "stationary_confirm_seconds", "9"));
    assert(app_config_set_text(&config, "bluetooth_battery_mode", "PERCENT"));
    assert(config.bluetooth_battery_mode ==
           APP_BLUETOOTH_BATTERY_MODE_PERCENT);
    assert(!app_config_set_text(&config, "bluetooth_battery_mode", "INVALID"));
    assert(app_config_set_text(&config, "bluetooth_tx_power", "MIN"));
    assert(config.bluetooth_tx_power == APP_BLUETOOTH_TX_POWER_MIN);
    assert(app_config_bluetooth_tx_power_dbm(config.bluetooth_tx_power) == -24);
    assert(app_config_set_text(&config, "bluetooth_tx_power", "LOW"));
    assert(app_config_bluetooth_tx_power_dbm(config.bluetooth_tx_power) == -12);
    assert(app_config_set_text(&config, "bluetooth_tx_power", "NORMAL"));
    assert(app_config_bluetooth_tx_power_dbm(config.bluetooth_tx_power) == 0);
    assert(app_config_set_text(&config, "bluetooth_tx_power", "HIGH"));
    assert(app_config_bluetooth_tx_power_dbm(config.bluetooth_tx_power) == 9);
    assert(strcmp(app_config_bluetooth_tx_power_name(
                      config.bluetooth_tx_power),
                  "HIGH") == 0);
    assert(!app_config_set_text(&config, "bluetooth_tx_power", "MAX"));
    assert(!app_config_set_text(&config, "bluetooth_tx_power", "20"));
    assert(app_config_reset(&config, 1U, "bluetooth_tx_power"));
    assert(config.bluetooth_tx_power == APP_BLUETOOTH_TX_POWER_LOW);
    assert(app_config_set_text(&config, "bluetooth_notify_rate_hz", "1"));
    assert(config.bluetooth_notify_rate_hz == 1U);
    assert(app_config_set_text(&config, "bluetooth_notify_rate_hz", "50"));
    assert(config.bluetooth_notify_rate_hz == 50U);
    assert(!app_config_set_text(&config, "bluetooth_notify_rate_hz", "0"));
    assert(!app_config_set_text(&config, "bluetooth_notify_rate_hz", "51"));
    assert(app_config_set_text(&config, "gps_send_interval_ms", "200"));
    assert(app_config_set_text(&config, "gps_send_interval_ms", "10000"));
    assert(!app_config_set_text(&config, "gps_send_interval_ms", "199"));
    assert(!app_config_set_text(&config, "gps_send_interval_ms", "10001"));
    assert(!app_config_set_text(&config, "gps_module_installed", "1"));
    assert(app_config_set_text(&config, "audio_mute_when_stationary", "true"));
    assert(config.audio_mute_when_stationary);
    assert(!app_config_set_text(&config, "audio_mute_when_stationary", "1"));
    assert(app_config_reset(&config, 1U, "audio_mute_when_stationary"));
    assert(!config.audio_mute_when_stationary);

    config.predictive_duration_ms = config.predictive_interval_ms + 1U;
    assert(!app_config_validate(&config));
    app_config_set_defaults(&config);
    config.predictive_min_mps = config.lift_start_mps + 0.01f;
    assert(!app_config_validate(&config));
}

static void test_parameter_profile_contract(void) {
    app_config_profiles_t profiles = {0};
    app_config_t candidate = {0};
    app_config_t selected = {0};
    app_config_t other = {0};
    size_t index = 0U;

    app_config_profiles_set_defaults(&profiles);
    assert(app_config_profiles_validate(&profiles));
    assert(profiles.count == 3U);
    assert(profiles.profiles[0].parameter_number == 1U);
    assert(profiles.profiles[0].config.lift_start_mps == 0.10f);
    assert(profiles.profiles[1].parameter_number == 2U);
    assert(profiles.profiles[1].config.lift_start_mps == 0.20f);
    assert(profiles.profiles[1].config.sink_start_mps == -2.00f);
    assert(profiles.profiles[2].parameter_number == 3U);
    assert(profiles.profiles[2].config.lift_start_mps == 0.30f);
    assert(profiles.profiles[2].config.sink_start_mps == -2.20f);
    candidate = profiles.profiles[1].config;
    candidate.lift_start_mps = 0.50f;
    assert(app_config_reset(&candidate, 2U, "lift_start_mps"));
    assert(candidate.lift_start_mps == 0.20f);
    profiles.count = 3U;
    profiles.profiles[0].parameter_number = 5U;
    profiles.profiles[1].parameter_number = 1U;
    profiles.profiles[2].parameter_number = 3U;
    app_config_set_defaults(&profiles.profiles[1].config);
    app_config_set_defaults(&profiles.profiles[2].config);
    assert(app_config_profiles_validate(&profiles));
    app_config_profiles_sort(&profiles);
    assert(app_config_profiles_find(&profiles, 3U, &index));
    assert(index == 1U);
    assert(app_config_profiles_next_index(&profiles, 2U) == 0U);

    assert(app_config_profiles_get_config(&profiles, index, &candidate));
    candidate.auto_power_off_minutes = 17U;
    candidate.sea_level_pressure_pa = 100123.0f;
    candidate.lift_freq_base_hz = 1200U;
    assert(app_config_profiles_set_config(&profiles, index, &candidate));
    assert(app_config_profiles_get_config(&profiles, index, &selected));
    assert(app_config_profiles_get_config(&profiles, 0U, &other));
    assert(selected.auto_power_off_minutes == 17U && other.auto_power_off_minutes == 17U);
    assert(selected.sea_level_pressure_pa == 100123.0f);
    assert(other.sea_level_pressure_pa == 100123.0f);
    assert(selected.lift_freq_base_hz == 1200U);
    assert(other.lift_freq_base_hz == 1047U);
}

static void test_invalid_text_preserves_runtime_values(void) {
    app_config_t config;
    const char *bad_pressure[] = {
        "", "NaN", "Inf", "-Inf", "1e400", "95000Pa", "79999", "110001"
    };
    const char *bad_minutes[] = {"-1", "1.5", "1441", "4294967296", "60min"};

    app_config_set_defaults(&config);
    assert(app_config_set_text(&config, "SEA_LEVEL_PRESSURE_PA", "80000"));
    assert(app_config_set_text(&config, "auto_power_off_minutes", "1440"));
    for (size_t i = 0; i < sizeof(bad_pressure) / sizeof(bad_pressure[0]); i++) {
        assert(!app_config_set_text(&config, "sea_level_pressure_pa", bad_pressure[i]));
        assert(config.sea_level_pressure_pa == 80000.0f);
    }
    for (size_t i = 0; i < sizeof(bad_minutes) / sizeof(bad_minutes[0]); i++) {
        assert(!app_config_set_text(&config, "auto_power_off_minutes", bad_minutes[i]));
        assert(config.auto_power_off_minutes == 1440U);
    }
    assert(app_config_set_text(&config, "sea_level_pressure_pa", "110000"));
    assert(config.sea_level_pressure_pa == 110000.0f);
    assert(app_config_set_text(&config, "auto_power_off_minutes", "0"));
    assert(config.auto_power_off_minutes == 0U);
}

static void test_threshold_update_is_atomic(void) {
    app_config_t config;

    app_config_set_defaults(&config);
    assert(app_config_set_text(&config, "lift_start_mps", "1"));
    assert(app_config_set_text(&config, "lift_end_mps", "1"));
    assert(!app_config_set_text(&config, "lift_start_mps", "0.5"));
    assert(config.lift_start_mps == 1.0f && config.lift_end_mps == 1.0f);
    assert(app_config_set_text(&config, "lift_end_mps", "0.5"));
    assert(app_config_set_text(&config, "lift_start_mps", "0.5"));
    assert(config.lift_start_mps == 0.5f && config.lift_end_mps == 0.5f);
}

static void test_rejected_profile_edit_leaves_both_scopes_unchanged(void) {
    app_config_profiles_t profiles;
    app_config_t original, edited, saved;

    app_config_profiles_set_defaults(&profiles);
    assert(app_config_profiles_get_config(&profiles, 0, &original));
    edited = original;
    edited.auto_power_off_minutes = 17U;
    edited.lift_end_mps = edited.lift_start_mps + 0.5f;
    assert(!app_config_profiles_set_config(&profiles, 0, &edited));
    assert(app_config_profiles_get_config(&profiles, 0, &saved));
    assert(saved.auto_power_off_minutes == original.auto_power_off_minutes);
    assert(saved.lift_end_mps == original.lift_end_mps);
}

static void test_console_lookup_and_number_parsing(void) {
    app_parameter_info_t info;
    size_t index = SIZE_MAX;
    float value = 0.0f;

    assert(!app_config_parameter_index("lift_start", &index));
    assert(index == SIZE_MAX);
    assert(app_config_parameter_index("Lift_Start_Mps", &index));
    assert(app_config_parameter_info(index, &info));
    assert(strcmp(info.name, "lift_start_mps") == 0);
    assert(app_config_parse_float("-1.25e1", &value));
    assert(value == -12.5f);
    assert(!app_config_parse_float("1.2m", &value));
    assert(!app_config_parse_float("nan", &value));
    assert(!app_config_parse_float("1e500", &value));
    assert(value == -12.5f);
}

int main(void) {
    test_console_lookup_and_number_parsing();
    test_parameter_contract();
    test_parameter_profile_contract();
    test_invalid_text_preserves_runtime_values();
    test_threshold_update_is_atomic();
    test_rejected_profile_edit_leaves_both_scopes_unchanged();
    puts("app_config tests passed");
    return 0;
}
