#include "platform/ble_tx_power.h"

#include <stddef.h>

#include "esp_bt.h"
#include "esp_log.h"
#include "host/ble_hs.h"

static const char *TAG = "ble_vario";

static bool ble_tx_power_level(app_bluetooth_tx_power_t tx_power,
                               esp_power_level_t *level) {
    switch (tx_power) {
    case APP_BLUETOOTH_TX_POWER_MIN:
        if (level != NULL) {
            *level = ESP_PWR_LVL_N24;
        }
        return true;
    case APP_BLUETOOTH_TX_POWER_LOW:
        if (level != NULL) {
            *level = ESP_PWR_LVL_N12;
        }
        return true;
    case APP_BLUETOOTH_TX_POWER_NORMAL:
        if (level != NULL) {
            *level = ESP_PWR_LVL_N0;
        }
        return true;
    case APP_BLUETOOTH_TX_POWER_HIGH:
        if (level != NULL) {
            *level = ESP_PWR_LVL_P9;
        }
        return true;
    default:
        return false;
    }
}

bool ble_tx_power_valid(app_bluetooth_tx_power_t tx_power) {
    return ble_tx_power_level(tx_power, NULL);
}

esp_err_t ble_apply_base_tx_power(
    app_bluetooth_tx_power_t tx_power) {
    esp_power_level_t level = ESP_PWR_LVL_INVALID;
    esp_err_t first_error = ESP_OK;
    esp_err_t ret = ESP_OK;
    int32_t dbm = app_config_bluetooth_tx_power_dbm(tx_power);

    if (!ble_tx_power_level(tx_power, &level)) {
        return ESP_ERR_INVALID_ARG;
    }
    ret = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, level);
    if (ret != ESP_OK) {
        first_error = ret;
        ESP_LOGW(TAG, "failed to set default BLE TX power to %ld dBm: %s",
                 (long) dbm, esp_err_to_name(ret));
    }
    ret = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, level);
    if (ret != ESP_OK) {
        if (first_error == ESP_OK) {
            first_error = ret;
        }
        ESP_LOGW(TAG,
                 "failed to set advertising BLE TX power to %ld dBm: %s",
                 (long) dbm, esp_err_to_name(ret));
    }
    return first_error;
}

esp_err_t ble_apply_connection_tx_power(
    uint16_t handle, app_bluetooth_tx_power_t tx_power) {
    esp_power_level_t level = ESP_PWR_LVL_INVALID;
    esp_err_t ret = ESP_OK;

    if (handle == BLE_HS_CONN_HANDLE_NONE ||
        !ble_tx_power_level(tx_power, &level)) {
        return ESP_ERR_INVALID_ARG;
    }
    ret = esp_ble_tx_power_set_enhanced(
        ESP_BLE_ENHANCED_PWR_TYPE_CONN, handle, level);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG,
                 "failed to set connection BLE TX power to %ld dBm: %s",
                 (long) app_config_bluetooth_tx_power_dbm(tx_power),
                 esp_err_to_name(ret));
    }
    return ret;
}
