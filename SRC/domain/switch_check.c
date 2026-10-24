#include "domain/switch_check.h"

#include <stddef.h>

bool switch_check_begin(switch_check_t *state, const system_snapshot_t *snapshot,
                        int64_t now_us, uint32_t generation) {
    if (state == NULL || snapshot == NULL || state->active || now_us <= 0 ||
        snapshot->timestamp_us <= 0 || snapshot->sw1_pressed || snapshot->sw2_pressed ||
        snapshot->sw3_pressed || snapshot->power_off_requested) {
        return false;
    }
    state->saved = *snapshot;
    state->last_contact_us = now_us;
    state->generation = generation;
    state->active = true;
    state->restored = false;
    return true;
}

bool switch_check_restore_due(const switch_check_t *state, int64_t now_us,
                              uint32_t generation, bool connected, bool ending) {
    if (state == NULL || !state->active) {
        return false;
    }
    return ending || !connected || generation != state->generation ||
           now_us - state->last_contact_us >= SWITCH_CHECK_LEASE_US;
}

void switch_check_restore_fields(const switch_check_t *state, system_snapshot_t *snapshot) {
    if (state == NULL || snapshot == NULL) {
        return;
    }
    snapshot->volume_override_active = state->saved.volume_override_active;
    snapshot->volume_level = state->saved.volume_level;
    snapshot->sink_override_active = state->saved.sink_override_active;
    snapshot->sink_enabled_override = state->saved.sink_enabled_override;
    snapshot->parameter_number = state->saved.parameter_number;
    snapshot->switch_preferences_dirty = state->saved.switch_preferences_dirty;
}
