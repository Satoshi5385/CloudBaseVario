#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SYSTEM_POLICY_SHUTDOWN_DEADLINE_MS UINT32_C(15000)

/** Saturating time remaining before the hard shutdown deadline. */
uint32_t system_policy_shutdown_remaining_ms(int64_t deadline_us,
                                             int64_t now_us);

/** A shutdown sound starts only when workers quiesced with enough time left. */
bool system_policy_can_start_shutdown_sound(bool workers_quiesced,
                                            uint32_t remaining_ms,
                                            uint32_t sound_duration_ms);

typedef struct {
    bool pending;
    bool started;
} system_shutdown_state_t;

typedef enum {
    SYSTEM_SHUTDOWN_IDLE = 0,
    SYSTEM_SHUTDOWN_DEFER,
    SYSTEM_SHUTDOWN_WAIT,
    SYSTEM_SHUTDOWN_START,
} system_shutdown_action_t;

/** Latch until storage is idle and start shutdown at most once per boot. */
system_shutdown_action_t system_policy_shutdown_step(system_shutdown_state_t *state,
                                                    bool storage_active, bool requested);

/** Permit sleep only after a complete, timely stop and successful hold release. */
bool shutdown_policy_can_sleep(bool cleanup_complete, bool sleep_blocked,
                               bool hold_released, int64_t deadline_us, int64_t now_us);
