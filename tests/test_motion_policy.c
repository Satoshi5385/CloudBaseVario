#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "domain/motion_policy.h"

#define SECOND_US INT64_C(1000000)

static const app_config_t config = {
    .auto_power_off_minutes = 1U,
    .flight_gps_speed_threshold_kmh = 10.0f,
    .stationary_confirm_seconds = 10U,
    .gps_send_interval_ms = 1000U,
};

static bool step(motion_policy_t *state, system_snapshot_t *snapshot,
                 int64_t now_us, uint32_t revision, bool storage) {
    vario_result_t vario = {.timestamp_us = now_us, .estimate_valid = true};
    snapshot->timestamp_us = now_us;
    return motion_policy_update(state, snapshot, &config, revision, &vario, NULL, storage);
}

static void test_stationary_and_blocked_time(void) {
    for (int source = 0; source < 2; source++) {
        motion_policy_t state = {0};
        system_snapshot_t snapshot = {0};

        assert(!step(&state, &snapshot, SECOND_US, 1, false));
        assert(snapshot.motion_state == FLIGHT_STATE_UNKNOWN);
        assert(!step(&state, &snapshot, 11 * SECOND_US, 1, false));
        assert(snapshot.motion_state == FLIGHT_STATE_STATIONARY);
        assert(!step(&state, &snapshot, 71 * SECOND_US - 1, 1, false));
        assert(snapshot.auto_power_off_elapsed_s == 59U);

        snapshot.external_power_present = source == 0;
        assert(!step(&state, &snapshot, 71 * SECOND_US, 1, source == 1));
        assert(snapshot.auto_power_off_elapsed_s == 0U);
        snapshot.external_power_present = false;
        assert(!step(&state, &snapshot, 80 * SECOND_US, 1, false));
        assert(!step(&state, &snapshot, 140 * SECOND_US - 1, 1, false));
        assert(step(&state, &snapshot, 140 * SECOND_US, 1, false));
        assert(!step(&state, &snapshot, 141 * SECOND_US, 1, false));
    }
}

static void test_revision_change_and_lost_inputs_cancel_countdown(void) {
    motion_policy_t state = {0};
    system_snapshot_t snapshot = {0};

    assert(!step(&state, &snapshot, SECOND_US, 1, false));
    assert(!step(&state, &snapshot, 11 * SECOND_US, 1, false));
    assert(!step(&state, &snapshot, 71 * SECOND_US, 2, false));
    assert(snapshot.motion_state == FLIGHT_STATE_UNKNOWN);
    assert(!step(&state, &snapshot, 81 * SECOND_US, 2, false));
    assert(snapshot.motion_state == FLIGHT_STATE_STATIONARY);
    snapshot.timestamp_us = 141 * SECOND_US;
    assert(!motion_policy_update(&state, &snapshot, &config, 2, NULL, NULL, false));
    assert(!snapshot.motion_vario_used && snapshot.motion_state == FLIGHT_STATE_UNKNOWN);
    assert(!step(&state, &snapshot, 142 * SECOND_US, 2, false));
    assert(!step(&state, &snapshot, 152 * SECOND_US, 2, false));
    assert(snapshot.motion_state == FLIGHT_STATE_STATIONARY);
    assert(!motion_policy_update(&state, &snapshot, NULL, 2, NULL, NULL, false));
    assert(snapshot.motion_state == FLIGHT_STATE_UNKNOWN);
    assert(snapshot.auto_power_off_elapsed_s == 0U);
    assert(!step(&state, &snapshot, 212 * SECOND_US, 2, false));
    assert(snapshot.motion_state == FLIGHT_STATE_UNKNOWN);
}

static void test_gps_freshness_and_evidence(void) {
    motion_policy_t state = {0};
    system_snapshot_t snapshot = {.timestamp_us = 4 * SECOND_US};
    gps_snapshot_t gps = {
        .installed = true, .communicating = true, .fix_valid = true,
        .speed_valid = true, .speed_kmh = 10.0, .last_receive_us = SECOND_US,
    };
    app_config_t settings = config;

    settings.gps_send_interval_ms = 200U;
    assert(!motion_policy_update(&state, &snapshot, &settings, 1, NULL, &gps, false));
    assert(snapshot.motion_gps_used && snapshot.motion_gps_high_speed_pending);
    snapshot.timestamp_us++;
    assert(!motion_policy_update(&state, &snapshot, &settings, 1, NULL, &gps, false));
    assert(!snapshot.motion_gps_used && !snapshot.motion_gps_high_speed_pending);
    settings.gps_send_interval_ms = 2000U;
    snapshot.timestamp_us = 7 * SECOND_US;
    assert(!motion_policy_update(&state, &snapshot, &settings, 2, NULL, &gps, false));
    assert(snapshot.motion_gps_used && snapshot.motion_gps_high_speed_pending);
    gps.sequence++;
    snapshot.timestamp_us++;
    gps.last_receive_us = snapshot.timestamp_us;
    assert(!motion_policy_update(&state, &snapshot, &settings, 2, NULL, &gps, false));
    assert(snapshot.motion_state == FLIGHT_STATE_FLYING);
    assert(snapshot.motion_evidence == FLIGHT_EVIDENCE_GPS_SPEED);
    gps.last_receive_us = snapshot.timestamp_us + 1;
    assert(!motion_policy_update(&state, &snapshot, &settings, 2, NULL, &gps, false));
    assert(!snapshot.motion_gps_used);
    gps.last_receive_us = snapshot.timestamp_us;
    gps.speed_kmh = NAN;
    assert(!motion_policy_update(&state, &snapshot, &settings, 2, NULL, &gps, false));
    assert(!snapshot.motion_gps_used);
}

int main(void) {
    test_stationary_and_blocked_time();
    test_revision_change_and_lost_inputs_cancel_countdown();
    test_gps_freshness_and_evidence();
    puts("motion policy tests passed");
    return 0;
}
