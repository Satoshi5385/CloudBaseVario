#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "domain/vario_audio.h"

static app_config_t test_config(void) {
    app_config_t config = {0};

    app_config_set_defaults(&config);
    config.audio_enabled = true;
    config.sink_enabled = true;
    config.audio_climb_rate_average_s = 0.0f;
    config.lift_start_mps = 0.20f;
    config.lift_end_mps = 0.01f;
    config.sink_start_mps = -1.0f;
    config.sink_end_mps = -0.8f;
    config.audio_state_hold_ms = 0U;
    config.lift_freq_base_hz = 600U;
    config.lift_freq_rate_hz_per_mps = 100.0f;
    config.lift_freq_max_hz = 1800U;
    config.predictive_interval_ms = 500U;
    config.predictive_duration_ms = 50U;
    config.predictive_min_mps = 0.0f;
    return config;
}

static vario_audio_command_t step_at(vario_audio_state_t *state,
                                     const app_config_t *config,
                                     int64_t timestamp_us,
                                     float climb_rate_mps,
                                     bool valid,
                                     bool debug_input_active) {
    vario_result_t result = {0};
    vario_audio_command_t command = {0};

    result.timestamp_us = timestamp_us;
    result.climb_rate_mps = climb_rate_mps;
    result.climb_rate_valid = valid;
    result.debug_input_active = debug_input_active;
    vario_audio_step(state, config, &result, timestamp_us, false, &command);
    return command;
}

static vario_audio_command_t step_at_stationary(
    vario_audio_state_t *state, const app_config_t *config,
    int64_t timestamp_us, float climb_rate_mps, bool stationary) {
    vario_result_t result = {0};
    vario_audio_command_t command = {0};

    result.timestamp_us = timestamp_us;
    result.climb_rate_mps = climb_rate_mps;
    result.climb_rate_valid = true;
    vario_audio_step(state, config, &result, timestamp_us, stationary,
                     &command);
    return command;
}

static void test_average_bypass_and_partial_window(void) {
    app_config_t config = test_config();
    static vario_audio_state_t state;

    vario_audio_reset(&state);
    (void) step_at(&state, &config, INT64_C(1000000), 2.0f, true, false);
    assert(state.averaged_climb_rate_mps == 2.0f);
    assert(state.history_count == 0U);

    config.audio_climb_rate_average_s = 5.0f;
    vario_audio_reset(&state);
    (void) step_at(&state, &config, INT64_C(1000000), 0.0f, true, false);
    (void) step_at(&state, &config, INT64_C(2000000), 1.0f, true, false);
    (void) step_at(&state, &config, INT64_C(3000000), 2.0f, true, false);
    assert(fabsf(state.averaged_climb_rate_mps - 1.0f) < 0.0001f);
    assert(state.history_count == 3U);

    (void) step_at(&state, &config, INT64_C(3000000), 20.0f, true, false);
    assert(fabsf(state.averaged_climb_rate_mps - 1.0f) < 0.0001f);
    assert(state.history_count == 3U);
}

static void test_stationary_mute_is_optional_and_resets_audio_state(void) {
    app_config_t config = test_config();
    static vario_audio_state_t state;
    vario_audio_command_t command = {0};

    vario_audio_reset(&state);
    command = step_at_stationary(&state, &config, INT64_C(1000000),
                                 1.0f, true);
    assert(command.mode == VARIO_AUDIO_LIFT);
    assert(command.sounding);

    config.audio_mute_when_stationary = true;
    command = step_at_stationary(&state, &config, INT64_C(1010000),
                                 1.0f, true);
    assert(command.mode == VARIO_AUDIO_SILENT);
    assert(!command.sounding);
    assert(state.mode == VARIO_AUDIO_SILENT);
    assert(state.history_count == 0U);

    command = step_at_stationary(&state, &config, INT64_C(1020000),
                                 1.0f, false);
    assert(command.mode == VARIO_AUDIO_LIFT);
    assert(command.sounding);
}

static void test_average_window_expiry_and_resets(void) {
    app_config_t config = test_config();
    static vario_audio_state_t state;
    vario_audio_command_t command = {0};

    config.audio_climb_rate_average_s = 5.0f;
    vario_audio_reset(&state);
    (void) step_at(&state, &config, INT64_C(1000000), 0.0f, true, false);
    (void) step_at(&state, &config, INT64_C(6000000), 2.0f, true, false);
    assert(fabsf(state.averaged_climb_rate_mps - 1.0f) < 0.0001f);
    (void) step_at(&state, &config, INT64_C(6000001), 4.0f, true, false);
    assert(fabsf(state.averaged_climb_rate_mps - 3.0f) < 0.0001f);
    assert(state.history_count == 2U);

    command = step_at(&state, &config, INT64_C(7000000), NAN, false, false);
    assert(command.mode == VARIO_AUDIO_SILENT);
    assert(state.history_count == 0U);
    (void) step_at(&state, &config, INT64_C(8000000), 1.0f, true, false);
    (void) step_at(&state, &config, INT64_C(9000000), 3.0f, true, false);
    assert(fabsf(state.averaged_climb_rate_mps - 2.0f) < 0.0001f);
    (void) step_at(&state, &config, INT64_C(10000000), 4.0f, true, true);
    assert(fabsf(state.averaged_climb_rate_mps - 4.0f) < 0.0001f);
    assert(state.history_count == 1U);

    vario_audio_reset(&state);
    assert(state.history_count == 0U);
    assert(!state.averaged_climb_rate_valid);
}

static void test_predictive_lift_direct_transitions(void) {
    app_config_t config = test_config();
    static vario_audio_state_t state;
    vario_audio_command_t command = {0};

    config.predictive_buzzer_enabled = true;
    config.audio_state_hold_ms = 1000U;
    vario_audio_reset(&state);
    command = step_at(&state, &config, INT64_C(1000000), 0.10f, true, false);
    assert(command.mode == VARIO_AUDIO_PREDICTIVE);
    assert(command.sounding);
    assert(command.frequency_hz == 610U);

    command = step_at(&state, &config, INT64_C(1010000), 0.21f, true, false);
    assert(command.mode == VARIO_AUDIO_LIFT);
    assert(command.sounding);
    assert(command.frequency_hz == 621U);

    command = step_at(&state, &config, INT64_C(1020000), 0.0f, true, false);
    assert(command.mode == VARIO_AUDIO_PREDICTIVE);
    assert(command.sounding);
    assert(command.frequency_hz == 600U);

    vario_audio_reset(&state);
    command = step_at(&state, &config, INT64_C(2000000),
                      config.lift_start_mps, true, false);
    assert(command.mode == VARIO_AUDIO_PREDICTIVE);
}

static void test_predictive_fixed_timing(void) {
    app_config_t config = test_config();
    static vario_audio_state_t state;
    vario_audio_command_t command = {0};

    config.predictive_buzzer_enabled = true;
    vario_audio_reset(&state);
    command = step_at(&state, &config, INT64_C(1000000), 0.1f, true, false);
    assert(command.sounding);
    command = step_at(&state, &config, INT64_C(1049999), 0.1f, true, false);
    assert(command.sounding);
    command = step_at(&state, &config, INT64_C(1050000), 0.1f, true, false);
    assert(!command.sounding);
    command = step_at(&state, &config, INT64_C(1499999), 0.1f, true, false);
    assert(!command.sounding);
    command = step_at(&state, &config, INT64_C(1500000), 0.1f, true, false);
    assert(command.sounding);
    command = step_at(&state, &config, INT64_C(6500000), 0.1f, true, false);
    assert(command.sounding);
}

int main(void) {
    test_average_bypass_and_partial_window();
    test_stationary_mute_is_optional_and_resets_audio_state();
    test_average_window_expiry_and_resets();
    test_predictive_lift_direct_transitions();
    test_predictive_fixed_timing();
    puts("vario_audio tests passed");
    return 0;
}
