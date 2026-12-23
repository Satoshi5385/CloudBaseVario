#include "domain/ble_battery.h"

#include <math.h>
#include <stddef.h>

#include "domain/battery_level.h"

#define BATTERY_POWER_STATE_PRESENT UINT16_C(0x0001)
#define BATTERY_POWER_STATE_WIRED_EXTERNAL UINT16_C(0x0002)
#define BATTERY_POWER_STATE_CHARGING UINT16_C(0x0020)
#define BATTERY_POWER_STATE_DISCHARGING_ACTIVE UINT16_C(0x0040)

_Static_assert((BATTERY_POWER_STATE_PRESENT |
                BATTERY_POWER_STATE_WIRED_EXTERNAL |
                BATTERY_POWER_STATE_CHARGING) == UINT16_C(0x0023),
               "Unexpected charging power-state encoding");
_Static_assert((BATTERY_POWER_STATE_PRESENT |
                BATTERY_POWER_STATE_DISCHARGING_ACTIVE) == UINT16_C(0x0041),
               "Unexpected discharging power-state encoding");

uint8_t ble_vario_battery_level_from_voltage(float battery_voltage_v) {
    return battery_level_percent_from_voltage(battery_voltage_v);
}

void ble_vario_format_battery_level_status(
    bool external_power_present,
    uint8_t status[BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE]) {
    uint16_t power_state = BATTERY_POWER_STATE_PRESENT;

    if (status == NULL) {
        return;
    }
    if (external_power_present) {
        power_state |= BATTERY_POWER_STATE_WIRED_EXTERNAL |
                       BATTERY_POWER_STATE_CHARGING;
    } else {
        power_state |= BATTERY_POWER_STATE_DISCHARGING_ACTIVE;
    }

    status[0] = 0U;
    status[1] = (uint8_t) (power_state & UINT16_C(0x00FF));
    status[2] = (uint8_t) (power_state >> 8U);
}

bool ble_battery_display_level(const system_snapshot_t *system, uint8_t *level) {
    if (system == NULL || level == NULL || !system->battery_display_valid ||
        !isfinite(system->battery_display_voltage_v) || system->battery_display_voltage_v < 0.0f) {
        return false;
    }
    *level = ble_vario_battery_level_from_voltage(system->battery_display_voltage_v);
    return true;
}
