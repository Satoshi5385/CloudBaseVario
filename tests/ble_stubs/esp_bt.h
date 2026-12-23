#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef enum {
    ESP_PWR_LVL_INVALID, ESP_PWR_LVL_N24, ESP_PWR_LVL_N12, ESP_PWR_LVL_N0, ESP_PWR_LVL_P9
} esp_power_level_t;

enum { ESP_BLE_PWR_TYPE_DEFAULT, ESP_BLE_PWR_TYPE_ADV, ESP_BLE_ENHANCED_PWR_TYPE_CONN };
esp_err_t esp_ble_tx_power_set(int type, esp_power_level_t level);
esp_err_t esp_ble_tx_power_set_enhanced(int type, uint16_t handle, esp_power_level_t level);
