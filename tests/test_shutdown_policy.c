#include <assert.h>
#include <stdio.h>

#include "domain/battery_level.h"
#include "domain/shutdown_policy.h"

static void test_shutdown_deadline_policy(void) {
    assert(system_policy_shutdown_remaining_ms(
               INT64_C(2000001), INT64_C(1000000)) == 1001U);
    assert(system_policy_shutdown_remaining_ms(
               INT64_C(1000000), INT64_C(1000000)) == 0U);
    assert(system_policy_shutdown_remaining_ms(15000000, 14999999) == 1U);
    assert(system_policy_shutdown_remaining_ms(15000000, 15000001) == 0U);
    assert(system_policy_shutdown_remaining_ms(INT64_MAX, 0) == UINT32_MAX);
    assert(!system_policy_can_start_shutdown_sound(true, 380U, 380U));
    assert(system_policy_can_start_shutdown_sound(true, 381U, 380U));
    assert(!system_policy_can_start_shutdown_sound(false, 1000U, 380U));
    assert(system_policy_shutdown_remaining_ms(INT64_MAX, INT64_MIN) == UINT32_MAX);
}

static void test_deferred_shutdown(void) {
    system_shutdown_state_t state = {0};

    assert(system_policy_shutdown_step(&state, true, false) == SYSTEM_SHUTDOWN_IDLE);
    assert(system_policy_shutdown_step(&state, true, true) == SYSTEM_SHUTDOWN_DEFER);
    assert(system_policy_shutdown_step(&state, true, true) == SYSTEM_SHUTDOWN_WAIT);
    assert(system_policy_shutdown_step(&state, true, false) == SYSTEM_SHUTDOWN_WAIT);
    assert(system_policy_shutdown_step(&state, false, false) == SYSTEM_SHUTDOWN_START);
    assert(system_policy_shutdown_step(&state, false, false) == SYSTEM_SHUTDOWN_IDLE);
    assert(system_policy_shutdown_step(&state, false, true) == SYSTEM_SHUTDOWN_IDLE);
    assert(system_policy_shutdown_step(&state, true, true) == SYSTEM_SHUTDOWN_IDLE);
}

static void test_low_voltage_latch(void) {
    system_shutdown_state_t state = {0};
    assert(system_policy_shutdown_step(&state, true,
        battery_power_shutdown_required(false, true, 3.1f)) == SYSTEM_SHUTDOWN_DEFER);
    assert(system_policy_shutdown_step(&state, true,
        battery_power_shutdown_required(true, true, 3.9f)) == SYSTEM_SHUTDOWN_WAIT);
    assert(system_policy_shutdown_step(&state, false, false) == SYSTEM_SHUTDOWN_START);
    assert(system_policy_shutdown_step(&state, false, true) == SYSTEM_SHUTDOWN_IDLE);
}

int main(void) {
    assert(shutdown_policy_can_sleep(true, false, true, 1000, 999));
    assert(!shutdown_policy_can_sleep(true, false, true, 1000, 1000));
    assert(!shutdown_policy_can_sleep(false, false, true, 1000, 999));
    assert(!shutdown_policy_can_sleep(true, true, true, 1000, 999));
    assert(!shutdown_policy_can_sleep(true, false, false, 1000, 999));
    test_shutdown_deadline_policy();
    test_deferred_shutdown();
    test_low_voltage_latch();
    puts("shutdown policy tests passed");
    return 0;
}
