#include "domain/motion_policy.h"

#include <math.h>
#include <stddef.h>

#include "domain/gps_freshness.h"

void motion_policy_reset(motion_policy_t *state) {
    if (state == NULL) {
        return;
    }
    auto_power_off_reset(&state->timer);
    flight_state_reset(&state->flight);
    state->revision_valid = false;
}

static bool gps_speed_available(const gps_snapshot_t *gps, uint32_t interval_ms,
                                int64_t now_us) {
    return gps->installed && gps->communicating && gps->fix_valid &&
           gps->speed_valid && isfinite(gps->speed_kmh) && gps->speed_kmh >= 0.0 &&
           gps->last_receive_us > 0 && now_us >= gps->last_receive_us &&
           now_us - gps->last_receive_us <= gps_stale_timeout_us(interval_ms);
}

bool motion_policy_update(motion_policy_t *state, system_snapshot_t *snapshot,
                          const app_config_t *config, uint32_t revision,
                          const vario_result_t *vario, const gps_snapshot_t *gps,
                          bool storage_active) {
    flight_state_output_t output = {0};
    bool shutdown = false;

    if (state == NULL || snapshot == NULL) {
        return false;
    }
    if (config == NULL || (state->revision_valid && state->revision != revision)) {
        motion_policy_reset(state);
    }
    if (config != NULL) {
        flight_state_input_t input = {
            .now_us = snapshot->timestamp_us,
            .gps_speed_threshold_kmh = config->flight_gps_speed_threshold_kmh,
            .stationary_confirm_seconds = config->stationary_confirm_seconds,
        };

        state->revision = revision;
        state->revision_valid = true;
        if (vario != NULL) {
            input.vario_available = vario->estimate_valid;
            input.vario_timestamp_us = vario->timestamp_us;
            input.altitude_m = vario->altitude_m;
        }
        if (gps != NULL) {
            input.gps_available = gps_speed_available(
                gps, config->gps_send_interval_ms, snapshot->timestamp_us);
            input.gps_sequence = gps->sequence;
            input.gps_speed_kmh = (float) gps->speed_kmh;
        }
        flight_state_update(&state->flight, &input, &output);
        shutdown = auto_power_off_update(
            &state->timer, config->auto_power_off_minutes,
            snapshot->external_power_present || storage_active,
            output.state == FLIGHT_STATE_STATIONARY,
            output.stationary_since_us, snapshot->timestamp_us);
    }

    snapshot->motion_state = output.state;
    snapshot->motion_evidence = output.evidence;
    snapshot->motion_state_elapsed_s = output.state_elapsed_seconds;
    snapshot->stationary_elapsed_s = output.stationary_candidate_elapsed_seconds;
    snapshot->motion_gps_high_speed_elapsed_s = output.gps_high_speed_elapsed_seconds;
    snapshot->motion_gps_high_speed_updates = output.gps_high_speed_updates;
    snapshot->motion_gps_high_speed_pending = output.gps_high_speed_pending;
    snapshot->auto_power_off_elapsed_s =
        auto_power_off_elapsed_seconds(&state->timer, snapshot->timestamp_us);
    snapshot->motion_altitude_range_m = output.altitude_range_m;
    snapshot->motion_vario_used = output.vario_used;
    snapshot->motion_gps_used = output.gps_used;
    return shutdown;
}
