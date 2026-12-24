#include "domain/shutdown_policy.h"

#include <stddef.h>

uint32_t system_policy_shutdown_remaining_ms(int64_t deadline_us,
                                             int64_t now_us) {
    if (deadline_us <= now_us) {
        return 0U;
    }
    uint64_t remaining_us = (uint64_t) deadline_us - (uint64_t) now_us;
    if (remaining_us / INT64_C(1000) >= UINT32_MAX) {
        return UINT32_MAX;
    }
    remaining_us = (remaining_us + INT64_C(999)) / INT64_C(1000);
    return (uint32_t) remaining_us;
}

bool system_policy_can_start_shutdown_sound(bool workers_quiesced,
                                            uint32_t remaining_ms,
                                            uint32_t sound_duration_ms) {
    return workers_quiesced && remaining_ms > sound_duration_ms;
}

system_shutdown_action_t system_policy_shutdown_step(system_shutdown_state_t *state,
                                                    bool storage_active, bool requested) {
    if (state == NULL || state->started || (!requested && !state->pending)) {
        return SYSTEM_SHUTDOWN_IDLE;
    }
    if (!storage_active) {
        state->pending = false;
        state->started = true;
        return SYSTEM_SHUTDOWN_START;
    }
    if (state->pending) {
        return SYSTEM_SHUTDOWN_WAIT;
    }
    state->pending = true;
    return SYSTEM_SHUTDOWN_DEFER;
}

bool shutdown_policy_can_sleep(bool cleanup_complete, bool sleep_blocked,
                               bool hold_released, int64_t deadline_us, int64_t now_us) {
    return cleanup_complete && !sleep_blocked && hold_released && now_us < deadline_us;
}
