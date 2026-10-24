#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "domain/switch_check.h"
#include "domain/system_policy.h"

int main(void) {
    system_snapshot_t before = {
        .timestamp_us = 1000,
        .volume_override_active = true,
        .volume_level = AUDIO_VOLUME_MUTE,
        .sink_override_active = true,
        .sink_enabled_override = true,
        .parameter_number = 3,
        .switch_preferences_dirty = true,
    };
    switch_check_t check = {0};
    assert(switch_check_begin(&check, &before, 1000, 1));
    assert(!switch_check_begin(&check, &before, 2000, 1));
    assert(!switch_check_restore_due(&check, 1000 + SWITCH_CHECK_LEASE_US - 1, 1, true, false));
    assert(switch_check_restore_due(&check, 1000 + SWITCH_CHECK_LEASE_US, 1, true, false));
    assert(switch_check_restore_due(&check, 2000, 2, true, false));
    assert(switch_check_restore_due(&check, 2000, 1, false, false));
    assert(switch_check_restore_due(&check, 2000, 1, true, true));

    system_snapshot_t current = before;
    current.volume_level = AUDIO_VOLUME_LARGE;
    current.sink_enabled_override = false;
    current.parameter_number = 5;
    current.switch_preferences_dirty = false;
    current.timestamp_us = 2000;
    current.battery_voltage_v = 3.8f;
    switch_check_restore_fields(&check, &current);
    assert(current.volume_level == AUDIO_VOLUME_MUTE);
    assert(current.sink_enabled_override);
    assert(current.parameter_number == 3);
    assert(current.switch_preferences_dirty);
    assert(current.timestamp_us == 2000 && current.battery_voltage_v == 3.8f);

    /* Restore/reset while held: releasing must not apply a deferred short press. */
    system_policy_state_t policy = {0};
    system_policy_input_t input = {.sw1_pressed = true, .sw3_pressed = true};
    system_policy_init(&policy, &input);
    input.sw1_pressed = false;
    input.sw3_pressed = false;
    for (int i = 0; i < 10; i++) {
        system_policy_actions_t actions = {0};
        system_policy_step(&policy, &input, &actions);
        assert(!actions.advance_volume && !actions.select_next_profile && !actions.request_power_off);
    }
    memset(&check, 0, sizeof(check));
    before.sw2_pressed = true;
    assert(!switch_check_begin(&check, &before, 1000, 1));
    before.sw2_pressed = false;
    before.power_off_requested = true;
    assert(!switch_check_begin(&check, &before, 1000, 1));
    before.power_off_requested = false;
    before.timestamp_us = 0;
    assert(!switch_check_begin(&check, &before, 1000, 1));
    puts("switch inspection restoration tests passed");
    return 0;
}
