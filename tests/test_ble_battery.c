#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "domain/ble_battery.h"

int main(void) {
    const uint8_t discharging[] = {0x00, 0x41, 0x00};
    const uint8_t charging[] = {0x00, 0x23, 0x00};
    uint8_t status[BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE] = BLE_BATTERY_DISCHARGING_STATUS;
    system_snapshot_t snapshot = {.battery_display_voltage_v = 4.2f};
    uint8_t level = 50U;

    assert(sizeof(status) == sizeof(discharging));
    assert(memcmp(status, discharging, sizeof(status)) == 0);
    ble_vario_format_battery_level_status(true, status);
    assert(memcmp(status, charging, sizeof(status)) == 0);
    ble_vario_format_battery_level_status(false, status);
    assert(memcmp(status, discharging, sizeof(status)) == 0);

    assert(!ble_battery_display_level(&snapshot, &level));
    assert(level == 50U);
    snapshot.battery_display_valid = true;
    const float invalid[] = {NAN, INFINITY, -1.0f};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        snapshot.battery_display_voltage_v = invalid[i];
        assert(!ble_battery_display_level(&snapshot, &level));
        assert(level == 50U);
    }
    snapshot.battery_display_voltage_v = 3.55f;
    assert(ble_battery_display_level(&snapshot, &level));
    assert(level == 33U);
    puts("BLE battery tests passed");
    return 0;
}
