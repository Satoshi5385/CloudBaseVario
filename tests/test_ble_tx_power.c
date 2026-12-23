#include <assert.h>
#include <stdio.h>

#include "esp_bt.h"
#include "host/ble_hs.h"
#include "platform/ble_tx_power.h"

static esp_power_level_t expected;
static esp_err_t errors[3];
static size_t calls;

esp_err_t esp_ble_tx_power_set(int type, esp_power_level_t level) {
    assert(type == ESP_BLE_PWR_TYPE_DEFAULT || type == ESP_BLE_PWR_TYPE_ADV);
    assert((size_t) type == calls);
    assert(level == expected);
    calls++;
    return errors[type];
}

esp_err_t esp_ble_tx_power_set_enhanced(int type, uint16_t handle, esp_power_level_t level) {
    assert(type == ESP_BLE_ENHANCED_PWR_TYPE_CONN);
    assert(handle == 42U && level == expected);
    calls++;
    return errors[type];
}

int main(void) {
    const struct {
        app_bluetooth_tx_power_t preset;
        esp_power_level_t controller;
    } cases[] = {
        {APP_BLUETOOTH_TX_POWER_MIN, ESP_PWR_LVL_N24},
        {APP_BLUETOOTH_TX_POWER_LOW, ESP_PWR_LVL_N12},
        {APP_BLUETOOTH_TX_POWER_NORMAL, ESP_PWR_LVL_N0},
        {APP_BLUETOOTH_TX_POWER_HIGH, ESP_PWR_LVL_P9},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        calls = 0;
        expected = cases[i].controller;
        assert(ble_tx_power_valid(cases[i].preset));
        assert(ble_apply_base_tx_power(cases[i].preset) == ESP_OK);
        assert(ble_apply_connection_tx_power(42, cases[i].preset) == ESP_OK);
        assert(calls == 3);
    }
    calls = 0;
    assert(!ble_tx_power_valid((app_bluetooth_tx_power_t) 99));
    assert(ble_apply_base_tx_power((app_bluetooth_tx_power_t) 99) == ESP_ERR_INVALID_ARG);
    assert(ble_apply_connection_tx_power(BLE_HS_CONN_HANDLE_NONE,
                                         APP_BLUETOOTH_TX_POWER_MIN) == ESP_ERR_INVALID_ARG);
    assert(calls == 0);
    expected = ESP_PWR_LVL_N12;
    errors[ESP_BLE_PWR_TYPE_DEFAULT] = ESP_FAIL;
    errors[ESP_BLE_PWR_TYPE_ADV] = ESP_ERR_INVALID_ARG;
    assert(ble_apply_base_tx_power(APP_BLUETOOTH_TX_POWER_LOW) == ESP_FAIL);
    assert(calls == 2);
    calls = 0;
    errors[ESP_BLE_PWR_TYPE_DEFAULT] = ESP_OK;
    assert(ble_apply_base_tx_power(APP_BLUETOOTH_TX_POWER_LOW) == ESP_ERR_INVALID_ARG);
    assert(calls == 2);
    puts("BLE TX power tests passed");
    return 0;
}
