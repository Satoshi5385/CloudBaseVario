#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app/switch_check_service.h"
#include "domain/switch_check.h"

static int64_t clock_us;
static uint32_t generation;
static bool connected;
static bool select_ok;
static uint8_t selected_profile;
static system_snapshot_t snapshot;
static system_policy_state_t policy;
static system_policy_input_t input;

int64_t esp_timer_get_time(void) { return clock_us; }
uint32_t usb_device_cdc_generation(void) { return generation; }
bool usb_device_cdc_connected(void) { return connected; }
bool app_resources_select_config(uint8_t number) {
    if (select_ok) { selected_profile = number; }
    return select_ok;
}
void vTaskDelay(uint32_t ticks) {
    clock_us += (int64_t) ticks * 1000;
    snapshot.timestamp_us = clock_us;
    app_switch_check_step(&snapshot, &policy, &input, false);
}

static void begin(void) {
    memset(&snapshot, 0, sizeof(snapshot));
    memset(&input, 0, sizeof(input));
    memset(&policy, 0, sizeof(policy));
    snapshot.timestamp_us = clock_us = 1000000;
    snapshot.volume_override_active = true;
    snapshot.volume_level = AUDIO_VOLUME_SMALL;
    snapshot.sink_override_active = true;
    snapshot.sink_enabled_override = true;
    snapshot.parameter_number = selected_profile = 3;
    generation = 1;
    connected = select_ok = true;
    app_switch_check_init();
    char reply[512] = {0};
    app_switch_check_command("BEGIN", reply, sizeof(reply));
    assert(strstr(reply, "active=1") != NULL);
    assert(strstr(reply, "\r\nOK\r\n") != NULL);
    snapshot.volume_level = AUDIO_VOLUME_LARGE;
    snapshot.sink_enabled_override = false;
    snapshot.parameter_number = selected_profile = 5;
    snapshot.switch_preferences_dirty = true;
}

static void assert_restored(void) {
    assert(snapshot.volume_level == AUDIO_VOLUME_SMALL);
    assert(snapshot.sink_enabled_override);
    assert(snapshot.parameter_number == 3);
    assert(!snapshot.switch_preferences_dirty);
    assert(selected_profile == 3);
    char reply[512] = {0};
    app_switch_check_command("STATUS", reply, sizeof(reply));
    assert(strstr(reply, "active=0 restored=1") != NULL);
}

int main(void) {
    char reply[512] = {0};
    begin();
    app_switch_check_command("END", reply, sizeof(reply));
    assert_restored();
    /* Idempotent END must not overwrite the baseline. */
    app_switch_check_command("END", reply, sizeof(reply));
    assert_restored();

    begin();
    connected = false;
    input.sw1_pressed = input.sw3_pressed = true;
    policy.sw1_short_press_pending = policy.sw3_short_press_pending = true;
    app_switch_check_step(&snapshot, &policy, &input, false);
    assert_restored();
    assert(!policy.sw1_short_press_pending && !policy.sw3_short_press_pending);

    begin();
    generation++;
    app_switch_check_step(&snapshot, &policy, &input, false);
    assert_restored();

    begin();
    clock_us += SWITCH_CHECK_LEASE_US;
    /* A late STATUS cannot revive an expired session. */
    app_switch_check_command("STATUS", reply, sizeof(reply));
    app_switch_check_step(&snapshot, &policy, &input, false);
    assert_restored();

    begin();
    clock_us += SWITCH_CHECK_LEASE_US - 1000;
    app_switch_check_command("STATUS", reply, sizeof(reply));
    clock_us += 2000;
    app_switch_check_step(&snapshot, &policy, &input, false);
    app_switch_check_command("STATUS", reply, sizeof(reply));
    assert(strstr(reply, "active=1") != NULL);
    app_switch_check_step(&snapshot, &policy, &input, true);
    assert_restored();

    begin();
    select_ok = false;
    app_switch_check_command("END", reply, sizeof(reply));
    assert(strstr(reply, "ERR SWITCH") != NULL);
    /* Persistable fields are restored before shutdown even if profile selection fails. */
    assert(snapshot.volume_level == AUDIO_VOLUME_SMALL && !snapshot.switch_preferences_dirty);
    select_ok = true;
    app_switch_check_step(&snapshot, &policy, &input, true);
    assert_restored();
    puts("switch inspection service lifecycle tests passed");
    return 0;
}
