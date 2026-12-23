#pragma once

#include "domain/app_config.h"
#include "domain/app_types.h"
#include "domain/auto_power_off.h"
#include "domain/flight_state.h"

typedef struct {
    flight_state_detector_t flight;
    auto_power_off_state_t timer;
    uint32_t revision;
    bool revision_valid;
} motion_policy_t;

/** Clear flight evidence and the stationary shutdown timer together. */
void motion_policy_reset(motion_policy_t *state);

/**
 * Refresh motion diagnostics and report a newly expired shutdown interval.
 * The snapshot supplies the current time and external power status.
 * Pass NULL for unavailable config or sensor data. A missing or changed
 * configuration invalidates accumulated evidence before the next sample.
 */
bool motion_policy_update(motion_policy_t *state, system_snapshot_t *snapshot,
                          const app_config_t *config, uint32_t revision,
                          const vario_result_t *vario, const gps_snapshot_t *gps,
                          bool storage_active);
