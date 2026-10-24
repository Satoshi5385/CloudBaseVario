#pragma once

#include "domain/app_types.h"

#define SWITCH_CHECK_LEASE_US INT64_C(5000000)

typedef struct {
    system_snapshot_t saved;
    int64_t last_contact_us;
    uint32_t generation;
    bool active;
    bool restored;
} switch_check_t;

/** Save the pre-inspection settings once; all switches must be released. */
bool switch_check_begin(switch_check_t *state, const system_snapshot_t *snapshot,
                        int64_t now_us, uint32_t generation);

/** Decide whether disconnect, lease expiry, END, or shutdown requires cleanup. */
bool switch_check_restore_due(const switch_check_t *state, int64_t now_us,
                              uint32_t generation, bool connected, bool ending);

/** Restore only switch-controlled settings, leaving telemetry untouched. */
void switch_check_restore_fields(const switch_check_t *state, system_snapshot_t *snapshot);
