#pragma once

#include <stddef.h>

#include "domain/app_types.h"
#include "domain/system_policy.h"

/** Initialize the static inspection mutex before application tasks start. */
void app_switch_check_init(void);

/** Handle one BEGIN/STATUS/END command; replies include their own OK/ERR terminator. */
void app_switch_check_command(const char *verb, char *reply, size_t capacity);

/** Run on system_task after button actions and before publishing or shutdown. */
void app_switch_check_step(system_snapshot_t *snapshot, system_policy_state_t *policy,
                           const system_policy_input_t *input, bool shutdown);
