#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "domain/battery_level.h"

static void test_battery_level_conversion(void) {
    assert(battery_level_percent_from_voltage(2.9f) == 0U);
    assert(battery_level_percent_from_voltage(3.1f) == 0U);
    assert(battery_level_percent_from_voltage(3.2f) == 3U);
    assert(battery_level_percent_from_voltage(3.35f) == 10U);
    assert(battery_level_percent_from_voltage(3.5f) == 27U);
    assert(battery_level_percent_from_voltage(3.6f) == 39U);
    assert(battery_level_percent_from_voltage(3.7f) == 50U);
    assert(battery_level_percent_from_voltage(3.8f) == 62U);
    assert(battery_level_percent_from_voltage(3.9f) == 75U);
    assert(battery_level_percent_from_voltage(4.0f) == 88U);
    assert(battery_level_percent_from_voltage(4.1f) == 100U);
    assert(battery_level_percent_from_voltage(4.2f) == 100U);
    assert(battery_level_percent_from_voltage(4.3f) == 100U);
    assert(battery_level_percent_from_voltage(NAN) == 0U);
}

static void test_battery_power_policy(void) {
    assert(battery_power_startup_blocked(false, true, 3.1999f));
    assert(battery_power_startup_blocked(false, true, 3.2f));
    assert(!battery_power_startup_blocked(false, true, 3.2001f));
    assert(!battery_power_startup_blocked(true, true, 3.0f));
    assert(!battery_power_startup_blocked(false, false, 3.0f));
    assert(!battery_power_startup_blocked(false, true, NAN));

    assert(battery_power_shutdown_required(false, true, 3.0999f));
    assert(battery_power_shutdown_required(false, true, 3.1f));
    assert(!battery_power_shutdown_required(false, true, 3.1001f));
    assert(!battery_power_shutdown_required(true, true, 3.0f));
    assert(!battery_power_shutdown_required(false, false, 3.0f));
    assert(!battery_power_shutdown_required(false, true, NAN));
}

static void test_battery_display_window(void) {
    battery_display_state_t state = {0};
    float displayed_voltage_v = 0.0f;

    assert(!battery_display_update(
        &state, false, 0.0f, INT64_C(0), &displayed_voltage_v));
    assert(battery_display_update(
        &state, true, 3.9f, INT64_C(0), &displayed_voltage_v));
    assert(fabsf(displayed_voltage_v - 3.9f) < 0.0001f);

    assert(battery_display_update(
        &state, true, 3.7f, INT64_C(10000000), &displayed_voltage_v));
    assert(fabsf(displayed_voltage_v - 3.9f) < 0.0001f);
    assert(battery_display_update(
        &state, false, NAN, INT64_C(20000000), &displayed_voltage_v));
    assert(fabsf(displayed_voltage_v - 3.9f) < 0.0001f);

    assert(battery_display_update(
        &state, true, 3.8f, BATTERY_DISPLAY_UPDATE_INTERVAL_US,
        &displayed_voltage_v));
    assert(fabsf(displayed_voltage_v - 3.7f) < 0.0001f);
    assert(battery_display_update(
        &state, false, NAN,
        BATTERY_DISPLAY_UPDATE_INTERVAL_US * INT64_C(2),
        &displayed_voltage_v));
    assert(fabsf(displayed_voltage_v - 3.8f) < 0.0001f);
}

int main(void) {
    test_battery_level_conversion();
    test_battery_power_policy();
    test_battery_display_window();
    puts("battery_level tests passed");
    return 0;
}
