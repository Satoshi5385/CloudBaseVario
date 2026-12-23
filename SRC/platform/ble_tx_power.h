#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "domain/app_config.h"

/** Check whether a preset maps to a supported controller level. */
bool ble_tx_power_valid(app_bluetooth_tx_power_t tx_power);
/** Set default and advertising power, returning the first controller error. */
esp_err_t ble_apply_base_tx_power(app_bluetooth_tx_power_t tx_power);
/** Set the power for one connection with a valid NimBLE handle. */
esp_err_t ble_apply_connection_tx_power(uint16_t handle, app_bluetooth_tx_power_t tx_power);
