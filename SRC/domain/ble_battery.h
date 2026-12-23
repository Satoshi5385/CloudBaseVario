#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "domain/app_types.h"

#define BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE 3U
#define BLE_BATTERY_DISCHARGING_STATUS {0U, 0x41U, 0U}

/** Convert a valid battery voltage to a 0-100% level using the shared voltage curve. */
uint8_t ble_vario_battery_level_from_voltage(float battery_voltage_v);

/** Format the three-byte Battery Level Status value defined by GSS. */
void ble_vario_format_battery_level_status(
    bool external_power_present,
    uint8_t status[BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE]);

/** Return false without modifying the previous percentage for invalid samples. */
bool ble_battery_display_level(const system_snapshot_t *system, uint8_t *level);
