#include "platform/ble_vario.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "domain/battery_level.h"
#include "esp_bt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/ble.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"
#include "platform/ble_pairing.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#if !CONFIG_BT_NIMBLE_ENABLED
#error "CloudBaseVario requires the ESP-IDF NimBLE Host"
#endif

#if !CONFIG_BT_CTRL_MODEM_SLEEP
#error "CloudBaseVario requires Bluetooth controller modem sleep"
#endif

#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE
#error "CloudBaseVario is BLE-only and does not use software coexistence"
#endif

#if CONFIG_BT_NIMBLE_BAS_SERVICE
#error "CloudBaseVario registers its own Battery Service 1.1"
#endif

#if CONFIG_BT_NIMBLE_MAX_CCCDS < 3
#error "CloudBaseVario requires CCCDs for NUS TX and Battery Service"
#endif

#define BLE_DEVICE_NAME "CloudBaseVario"
#define BLE_ADVERTISING_INTERVAL_MS UINT32_C(250)
#define BLE_CONNECTION_INTERVAL_MIN_MS UINT32_C(15)
#define BLE_CONNECTION_INTERVAL_MAX_MS UINT32_C(30)
#define BLE_CONNECTION_LATENCY UINT16_C(1)
#define BLE_SUPERVISION_TIMEOUT_MS UINT32_C(4000)
#define BLE_DEFAULT_ATT_MTU UINT16_C(23)
#define BLE_ATT_NOTIFICATION_OVERHEAD UINT16_C(3)
#define BLE_CONNECTION_INTERVAL_UNIT_US UINT32_C(1250)

#define BATTERY_SERVICE_UUID UINT16_C(0x180F)
#define BATTERY_LEVEL_UUID UINT16_C(0x2A19)
#define BATTERY_LEVEL_STATUS_UUID UINT16_C(0x2BED)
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

#define NUS_SERVICE_UUID_BYTES                                                                     \
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e
#define NUS_RX_UUID_BYTES                                                                          \
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e
#define NUS_TX_UUID_BYTES                                                                          \
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e

static const char *TAG = "ble_vario";
static const ble_uuid128_t nus_service_uuid = BLE_UUID128_INIT(NUS_SERVICE_UUID_BYTES);
static const ble_uuid128_t nus_rx_uuid = BLE_UUID128_INIT(NUS_RX_UUID_BYTES);
static const ble_uuid128_t nus_tx_uuid = BLE_UUID128_INIT(NUS_TX_UUID_BYTES);
static const ble_uuid16_t battery_service_uuid = BLE_UUID16_INIT(BATTERY_SERVICE_UUID);
static const ble_uuid16_t battery_level_uuid = BLE_UUID16_INIT(BATTERY_LEVEL_UUID);
static const ble_uuid16_t battery_level_status_uuid =
    BLE_UUID16_INIT(BATTERY_LEVEL_STATUS_UUID);

/* BLE connection state is shared between the NimBLE host and system tasks. */
static portMUX_TYPE ble_state_lock = portMUX_INITIALIZER_UNLOCKED;
static uint16_t physical_connection_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t connection_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t nus_tx_value_handle = 0U;
static uint16_t battery_level_value_handle = 0U;
static uint16_t battery_level_status_value_handle = 0U;
static uint8_t own_address_type = 0U;
static uint8_t battery_level_percent = 0U;
static uint8_t battery_level_status[BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE] = {
    0U,
    (uint8_t) BATTERY_POWER_STATE_DISCHARGING_ACTIVE |
        (uint8_t) BATTERY_POWER_STATE_PRESENT,
    0U,
};
static bool notification_subscribed = false;
static bool nimble_initialized = false;
static bool stop_requested = false;
static app_bluetooth_tx_power_t configured_tx_power =
    APP_BLUETOOTH_TX_POWER_LOW;
static ble_nus_tx_statistics_t nus_tx_statistics;
static uint32_t nus_link_generation = 1U;
static uint32_t connection_interval_us =
    BLE_CONNECTION_INTERVAL_MAX_MS * UINT32_C(1000);
static uint16_t negotiated_att_mtu = BLE_DEFAULT_ATT_MTU;
static int64_t last_notify_success_us = 0;
static TaskHandle_t tx_wakeup_task;
/* CCCD changes can precede the authorization of a reconnecting link. */
static bool gap_nus_subscribed;

static int ble_gap_event_handler(struct ble_gap_event *event, void *context);
static int ble_start_advertising(void);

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

static esp_err_t ble_apply_base_tx_power(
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

static esp_err_t ble_apply_connection_tx_power(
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

static void ble_notify_tx_worker(void) {
    portENTER_CRITICAL(&ble_state_lock);
    if (tx_wakeup_task != NULL) {
        xTaskNotifyGive(tx_wakeup_task);
    }
    portEXIT_CRITICAL(&ble_state_lock);
}

static void advance_link_generation(void) {
    if (nus_link_generation < UINT32_MAX) {
        nus_link_generation++;
    } else {
        nus_link_generation = 1U;
    }
}

static void ble_set_connection_state(uint16_t handle, bool subscribed) {
    portENTER_CRITICAL(&ble_state_lock);
    if (handle != connection_handle) {
        negotiated_att_mtu = BLE_DEFAULT_ATT_MTU;
        connection_interval_us =
            BLE_CONNECTION_INTERVAL_MAX_MS * UINT32_C(1000);
    }
    connection_handle = handle;
    notification_subscribed = subscribed;
    advance_link_generation();
    if (handle == BLE_HS_CONN_HANDLE_NONE || !subscribed) {
        last_notify_success_us = 0;
    }
    if (tx_wakeup_task != NULL) {
        xTaskNotifyGive(tx_wakeup_task);
    }
    portEXIT_CRITICAL(&ble_state_lock);
}

static bool ble_is_stopping(void) {
    bool stopping = false;

    portENTER_CRITICAL(&ble_state_lock);
    stopping = stop_requested;
    portEXIT_CRITICAL(&ble_state_lock);
    return stopping;
}

static bool ble_link_authorized(uint16_t handle, bool local_read) {
    bool authorized = false;
    portENTER_CRITICAL(&ble_state_lock);
    authorized = !stop_requested && connection_handle != BLE_HS_CONN_HANDLE_NONE &&
                 (handle == connection_handle ||
                  (local_read && handle == BLE_HS_CONN_HANDLE_NONE));
    portEXIT_CRITICAL(&ble_state_lock);
    return authorized;
}

static int nus_access_callback(uint16_t connection, uint16_t attribute,
                               struct ble_gatt_access_ctxt *context, void *callback_context) {
    (void) attribute;
    (void) callback_context;

    if (context == NULL) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (!ble_link_authorized(connection, false)) {
        return BLE_ATT_ERR_INSUFFICIENT_ENC;
    }
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        /* RX is accepted but intentionally not interpreted as a command. */
        return 0;
    }
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

static int battery_access_callback(
    uint16_t connection, uint16_t attribute,
    struct ble_gatt_access_ctxt *context, void *callback_context) {
    uint8_t value[BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE] = {0};
    uint16_t uuid = 0U;
    size_t value_size = 0U;

    (void) attribute;
    (void) callback_context;

    if (context == NULL || context->chr == NULL) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* NimBLE reads the value locally when formatting a Battery notification. */
    if (!ble_link_authorized(connection, true)) {
        return BLE_ATT_ERR_INSUFFICIENT_ENC;
    }
    if (context->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }

    uuid = ble_uuid_u16(context->chr->uuid);
    portENTER_CRITICAL(&ble_state_lock);
    if (uuid == BATTERY_LEVEL_UUID) {
        value[0] = battery_level_percent;
        value_size = 1U;
    } else if (uuid == BATTERY_LEVEL_STATUS_UUID) {
        memcpy(value, battery_level_status, sizeof(battery_level_status));
        value_size = sizeof(battery_level_status);
    }
    portEXIT_CRITICAL(&ble_state_lock);

    if (value_size == 0U) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (os_mbuf_append(context->om, value, (uint16_t) value_size) != 0) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

static const struct ble_gatt_chr_def nus_characteristics[] = {
    {
        .uuid = &nus_rx_uuid.u,
        .access_cb = nus_access_callback,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {
        .uuid = &nus_tx_uuid.u,
        .access_cb = nus_access_callback,
        .flags = BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &nus_tx_value_handle,
    },
    {0},
};

static const struct ble_gatt_svc_def nus_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &nus_service_uuid.u,
        .characteristics = nus_characteristics,
    },
    {0},
};

static const struct ble_gatt_chr_def battery_characteristics[] = {
    {
        .uuid = &battery_level_uuid.u,
        .access_cb = battery_access_callback,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &battery_level_value_handle,
    },
    {
        .uuid = &battery_level_status_uuid.u,
        .access_cb = battery_access_callback,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &battery_level_status_value_handle,
    },
    {0},
};

static const struct ble_gatt_svc_def battery_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &battery_service_uuid.u,
        .characteristics = battery_characteristics,
    },
    {0},
};

static int ble_start_advertising(void) {
    struct ble_hs_adv_fields advertising_fields = {0};
    struct ble_hs_adv_fields scan_response_fields = {0};
    struct ble_gap_adv_params advertising_parameters = {0};
    int rc = 0;

    if (ble_is_stopping()) {
        return BLE_HS_EBUSY;
    }

    advertising_fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    advertising_fields.tx_pwr_lvl_is_present = 1U;
    advertising_fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    advertising_fields.name = (uint8_t *) BLE_DEVICE_NAME;
    advertising_fields.name_len = (uint8_t) strlen(BLE_DEVICE_NAME);
    advertising_fields.name_is_complete = 1U;

    rc = ble_gap_adv_set_fields(&advertising_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to set advertising fields: %d", rc);
        return rc;
    }

    scan_response_fields.uuids128 = (ble_uuid128_t *) &nus_service_uuid;
    scan_response_fields.num_uuids128 = 1U;
    scan_response_fields.uuids128_is_complete = 1U;
    scan_response_fields.uuids16 = (ble_uuid16_t *) &battery_service_uuid;
    scan_response_fields.num_uuids16 = 1U;
    scan_response_fields.uuids16_is_complete = 1U;
    rc = ble_gap_adv_rsp_set_fields(&scan_response_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to set scan response: %d", rc);
        return rc;
    }

    advertising_parameters.conn_mode = BLE_GAP_CONN_MODE_UND;
    advertising_parameters.disc_mode = BLE_GAP_DISC_MODE_GEN;
    advertising_parameters.itvl_min = BLE_GAP_ADV_ITVL_MS(BLE_ADVERTISING_INTERVAL_MS);
    advertising_parameters.itvl_max = BLE_GAP_ADV_ITVL_MS(BLE_ADVERTISING_INTERVAL_MS);

    rc = ble_pairing_prepare_advertising(&advertising_parameters);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to configure BLE connection filter: %d", rc);
        return rc;
    }
    rc = ble_gap_adv_start(own_address_type, NULL, BLE_HS_FOREVER, &advertising_parameters,
                           ble_gap_event_handler, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to start advertising: %d", rc);
        return rc;
    }

    ESP_LOGI(TAG, "advertising as %s", BLE_DEVICE_NAME);
    return 0;
}

static void ble_request_connection_parameters(uint16_t handle) {
    struct ble_gap_upd_params parameters = {
        .itvl_min = BLE_GAP_CONN_ITVL_MS(BLE_CONNECTION_INTERVAL_MIN_MS),
        .itvl_max = BLE_GAP_CONN_ITVL_MS(BLE_CONNECTION_INTERVAL_MAX_MS),
        .latency = BLE_CONNECTION_LATENCY,
        .supervision_timeout = BLE_GAP_SUPERVISION_TIMEOUT_MS(BLE_SUPERVISION_TIMEOUT_MS),
        .min_ce_len = 0U,
        .max_ce_len = 0U,
    };
    int rc = ble_gap_update_params(handle, &parameters);

    if (rc != 0) {
        ESP_LOGW(TAG, "connection parameter request failed: %d", rc);
    }
}

static void ble_update_connection_parameters(uint16_t handle) {
    struct ble_gap_conn_desc description = {0};
    int rc = ble_gap_conn_find(handle, &description);

    if (rc == 0) {
        uint32_t interval_us =
            (uint32_t) description.conn_itvl *
            BLE_CONNECTION_INTERVAL_UNIT_US;

        portENTER_CRITICAL(&ble_state_lock);
        if (connection_handle == handle && interval_us > 0U) {
            connection_interval_us = interval_us;
            if (tx_wakeup_task != NULL) {
                xTaskNotifyGive(tx_wakeup_task);
            }
        }
        portEXIT_CRITICAL(&ble_state_lock);
        ESP_LOGI(TAG, "connection interval=%u latency=%u timeout=%u", description.conn_itvl,
                 description.conn_latency, description.supervision_timeout);
    }
}

static void ble_authorize_link(uint16_t handle) {
    uint16_t mtu = ble_att_mtu(handle);
    app_bluetooth_tx_power_t tx_power = APP_BLUETOOTH_TX_POWER_LOW;

    ble_set_connection_state(handle, false);
    portENTER_CRITICAL(&ble_state_lock);
    if (mtu >= BLE_DEFAULT_ATT_MTU) {
        negotiated_att_mtu = mtu;
    }
    tx_power = configured_tx_power;
    portEXIT_CRITICAL(&ble_state_lock);
    ble_update_connection_parameters(handle);
    if (gap_nus_subscribed) {
        ble_set_connection_state(handle, true);
    }
    (void) ble_vario_apply_tx_power(tx_power);
    ble_request_connection_parameters(handle);
    ESP_LOGI(TAG, "peer connected");
}

static void ble_reject_link(uint16_t handle) {
    ble_set_connection_state(BLE_HS_CONN_HANDLE_NONE, false);
    int rc = ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
    if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_ENOTCONN) {
        ESP_LOGW(TAG, "failed to terminate unauthorized link: %d", rc);
    }
}

static void ble_handle_connect(uint16_t handle) {
    gap_nus_subscribed = false;
    portENTER_CRITICAL(&ble_state_lock);
    physical_connection_handle = handle;
    portEXIT_CRITICAL(&ble_state_lock);

    if (ble_is_stopping()) {
        ble_reject_link(handle);
        return;
    }
    switch (ble_pairing_check_connection(handle)) {
    case BLE_PAIRING_LINK_OPEN:
        ble_authorize_link(handle);
        break;
    case BLE_PAIRING_LINK_PENDING: {
        /* Only a previously registered peer is asked to restore encryption. */
        int rc = ble_gap_security_initiate(handle);
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            ble_reject_link(handle);
        }
        break;
    }
    default:
        ble_reject_link(handle);
        break;
    }
}

static void ble_handle_disconnect(void) {
    portENTER_CRITICAL(&ble_state_lock);
    physical_connection_handle = BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&ble_state_lock);
    gap_nus_subscribed = false;
    ble_set_connection_state(BLE_HS_CONN_HANDLE_NONE, false);
}

static int ble_gap_event_handler(struct ble_gap_event *event, void *context) {
    (void) context;

    if (event == NULL) {
        return 0;
    }

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            ble_handle_connect(event->connect.conn_handle);
        } else if (!ble_is_stopping()) {
            (void) ble_start_advertising();
        } else {
            /* Shutdown intentionally suppresses re-advertising. */
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ble_handle_disconnect();
        ESP_LOGI(TAG, "peer disconnected: reason=%d", event->disconnect.reason);
        if (!ble_is_stopping()) {
            (void) ble_start_advertising();
        }
        break;

    case BLE_GAP_EVENT_ENC_CHANGE: {
        uint16_t handle = event->enc_change.conn_handle;
        if (ble_is_stopping() ||
            ble_pairing_encryption_changed(handle, event->enc_change.status) !=
                BLE_PAIRING_LINK_OPEN) {
            ble_reject_link(handle);
        } else if (!ble_link_authorized(handle, false)) {
            ble_authorize_link(handle);
        }
        break;
    }

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        return BLE_GAP_REPEAT_PAIRING_IGNORE;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == nus_tx_value_handle) {
            gap_nus_subscribed = event->subscribe.cur_notify != 0U;
            if (ble_link_authorized(event->subscribe.conn_handle, false)) {
                ble_set_connection_state(event->subscribe.conn_handle, gap_nus_subscribed);
                ESP_LOGI(TAG, "NUS notifications enabled=%d", gap_nus_subscribed);
            }
        } else if (event->subscribe.attr_handle ==
                   battery_level_value_handle) {
            ble_notify_tx_worker();
            ESP_LOGI(TAG, "Battery Level notifications enabled=%d",
                     event->subscribe.cur_notify != 0U);
        } else if (event->subscribe.attr_handle ==
                   battery_level_status_value_handle) {
            ble_notify_tx_worker();
            ESP_LOGI(TAG, "Battery Level Status notifications enabled=%d",
                     event->subscribe.cur_notify != 0U);
        }
        break;

    case BLE_GAP_EVENT_MTU:
        portENTER_CRITICAL(&ble_state_lock);
        if (connection_handle == event->mtu.conn_handle &&
            event->mtu.value >= BLE_DEFAULT_ATT_MTU) {
            negotiated_att_mtu = event->mtu.value;
            if (tx_wakeup_task != NULL) {
                xTaskNotifyGive(tx_wakeup_task);
            }
        }
        portEXIT_CRITICAL(&ble_state_lock);
        ESP_LOGI(TAG, "ATT MTU=%u", event->mtu.value);
        break;

    case BLE_GAP_EVENT_CONN_UPDATE:
        ble_update_connection_parameters(event->conn_update.conn_handle);
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (!ble_is_stopping()) {
            (void) ble_start_advertising();
        }
        break;

    default:
        /* Other GAP events do not change link authorization. */
        break;
    }

    return 0;
}

static void ble_host_reset(int reason) {
    ble_handle_disconnect();
    ESP_LOGE(TAG, "NimBLE host reset: reason=%d", reason);
}

static void ble_host_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);

    if (rc != 0) {
        ESP_LOGE(TAG, "failed to ensure BLE address: %d", rc);
        return;
    }

    rc = ble_hs_id_infer_auto(0, &own_address_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "failed to infer BLE address type: %d", rc);
        return;
    }

    (void) ble_start_advertising();
}

static void ble_host_task(void *context) {
    (void) context;
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t ble_vario_init(app_bluetooth_tx_power_t tx_power) {
    esp_err_t ret = ESP_OK;
    int rc = 0;

    if (nimble_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    ret = nimble_port_init();
    if (ret != ESP_OK) {
        return ret;
    }

    if (!ble_tx_power_level(tx_power, NULL)) {
        (void) nimble_port_deinit();
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&ble_state_lock);
    configured_tx_power = tx_power;
    portEXIT_CRITICAL(&ble_state_lock);
    (void) ble_apply_base_tx_power(tx_power);

    ble_hs_cfg.reset_cb = ble_host_reset;
    ble_hs_cfg.sync_cb = ble_host_sync;
    ret = ble_pairing_init();
    if (ret != ESP_OK) {
        (void) nimble_port_deinit();
        return ret;
    }

    ble_svc_gap_init();
    ble_svc_gatt_init();

    rc = ble_svc_gap_device_name_set(BLE_DEVICE_NAME);
    if (rc != 0) {
        (void) nimble_port_deinit();
        return ESP_FAIL;
    }

    rc = ble_gatts_count_cfg(nus_services);
    if (rc == 0) {
        rc = ble_gatts_count_cfg(battery_services);
    }
    if (rc == 0) {
        rc = ble_gatts_add_svcs(nus_services);
    }
    if (rc == 0) {
        rc = ble_gatts_add_svcs(battery_services);
    }
    if (rc != 0) {
        (void) nimble_port_deinit();
        return ESP_FAIL;
    }

    portENTER_CRITICAL(&ble_state_lock);
    stop_requested = false;
    nimble_initialized = true;
    physical_connection_handle = BLE_HS_CONN_HANDLE_NONE;
    connection_handle = BLE_HS_CONN_HANDLE_NONE;
    notification_subscribed = false;
    negotiated_att_mtu = BLE_DEFAULT_ATT_MTU;
    connection_interval_us =
        BLE_CONNECTION_INTERVAL_MAX_MS * UINT32_C(1000);
    memset(&nus_tx_statistics, 0, sizeof(nus_tx_statistics));
    last_notify_success_us = 0;
    advance_link_generation();
    portEXIT_CRITICAL(&ble_state_lock);

    nimble_port_freertos_init(ble_host_task);
    return ESP_OK;
}

esp_err_t ble_vario_apply_tx_power(app_bluetooth_tx_power_t tx_power) {
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    bool initialized = false;
    esp_err_t first_error = ESP_OK;
    esp_err_t ret = ESP_OK;

    if (!ble_tx_power_level(tx_power, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&ble_state_lock);
    configured_tx_power = tx_power;
    initialized = nimble_initialized;
    handle = connection_handle;
    portEXIT_CRITICAL(&ble_state_lock);
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    first_error = ble_apply_base_tx_power(tx_power);
    if (handle != BLE_HS_CONN_HANDLE_NONE) {
        ret = ble_apply_connection_tx_power(handle, tx_power);
        if (first_error == ESP_OK) {
            first_error = ret;
        }
    }
    return first_error;
}

void ble_vario_begin_shutdown(void) {
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    int rc = 0;

    portENTER_CRITICAL(&ble_state_lock);
    if (!nimble_initialized) {
        portEXIT_CRITICAL(&ble_state_lock);
        return;
    }
    stop_requested = true;
    handle = physical_connection_handle;
    notification_subscribed = false;
    advance_link_generation();
    last_notify_success_us = 0;
    if (tx_wakeup_task != NULL) {
        xTaskNotifyGive(tx_wakeup_task);
    }
    portEXIT_CRITICAL(&ble_state_lock);

    rc = ble_gap_adv_stop();
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "advertising stop failed: %d", rc);
    }

    if (handle != BLE_HS_CONN_HANDLE_NONE) {
        rc = ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            ESP_LOGW(TAG, "disconnect request failed: %d", rc);
        }
    }
}

void ble_vario_set_tx_wakeup_task(TaskHandle_t task) {
    portENTER_CRITICAL(&ble_state_lock);
    tx_wakeup_task = task;
    portEXIT_CRITICAL(&ble_state_lock);
}

esp_err_t ble_vario_stop(void) {
    bool initialized = false;
    int rc = 0;

    portENTER_CRITICAL(&ble_state_lock);
    initialized = nimble_initialized;
    portEXIT_CRITICAL(&ble_state_lock);
    if (!initialized) {
        return ESP_OK;
    }

    ble_vario_begin_shutdown();

    rc = nimble_port_stop();
    if (rc != 0) {
        ESP_LOGW(TAG, "NimBLE host stop failed: %d", rc);
        return ESP_FAIL;
    }

    if (nimble_port_deinit() != ESP_OK) {
        ESP_LOGW(TAG, "NimBLE port deinitialization failed");
        return ESP_FAIL;
    }

    ble_set_connection_state(BLE_HS_CONN_HANDLE_NONE, false);
    portENTER_CRITICAL(&ble_state_lock);
    nimble_initialized = false;
    portEXIT_CRITICAL(&ble_state_lock);
    return ESP_OK;
}

bool ble_vario_can_notify(void) {
    bool can_notify = false;

    portENTER_CRITICAL(&ble_state_lock);
    can_notify = nimble_initialized && !stop_requested && notification_subscribed &&
                 connection_handle != BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&ble_state_lock);
    return can_notify;
}

bool ble_vario_notify_active(void) {
    bool active = false;
    int64_t success_us = 0;
    int64_t now_us = esp_timer_get_time();

    portENTER_CRITICAL(&ble_state_lock);
    success_us = last_notify_success_us;
    active = nimble_initialized && !stop_requested &&
             notification_subscribed &&
             connection_handle != BLE_HS_CONN_HANDLE_NONE &&
             nus_tx_statistics.last_notify_error == 0 && success_us > 0;
    portEXIT_CRITICAL(&ble_state_lock);
    return active && now_us >= success_us &&
           now_us - success_us <= INT64_C(500000);
}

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

void ble_vario_update_battery(const system_snapshot_t *system) {
    uint8_t next_status[BLE_VARIO_BATTERY_LEVEL_STATUS_SIZE] = {0};
    uint8_t next_level = 0U;
    uint16_t level_handle = 0U;
    uint16_t status_handle = 0U;
    bool level_changed = false;
    bool level_valid = false;
    bool notify_level = false;
    bool status_changed = false;
    bool notify_status = false;

    if (system == NULL) {
        return;
    }
    ble_vario_format_battery_level_status(
        system->external_power_present, next_status);
    level_valid = system->battery_display_valid &&
                  isfinite(system->battery_display_voltage_v) &&
                  system->battery_display_voltage_v >= 0.0f;
    if (level_valid) {
        next_level =
            ble_vario_battery_level_from_voltage(
                system->battery_display_voltage_v);
    }

    portENTER_CRITICAL(&ble_state_lock);
    if (level_valid) {
        level_changed = battery_level_percent != next_level;
        battery_level_percent = next_level;
    }
    status_changed =
        memcmp(battery_level_status, next_status,
               sizeof(battery_level_status)) != 0;
    if (status_changed) {
        memcpy(battery_level_status, next_status,
               sizeof(battery_level_status));
    }
    notify_level = level_changed && nimble_initialized &&
                   !stop_requested &&
                   battery_level_value_handle != 0U;
    notify_status = status_changed && nimble_initialized &&
                    !stop_requested &&
                    battery_level_status_value_handle != 0U;
    level_handle = battery_level_value_handle;
    status_handle = battery_level_status_value_handle;
    portEXIT_CRITICAL(&ble_state_lock);

    if (notify_level) {
        ble_gatts_chr_updated(level_handle);
    }
    if (notify_status) {
        ble_gatts_chr_updated(status_handle);
    }
}

bool ble_vario_format_lk8ex1_fields(
    const vario_result_t *vario, const system_snapshot_t *system,
    app_bluetooth_battery_mode_t battery_mode,
    ble_vario_lk8ex1_fields_t *fields) {
    return lk8ex1_format_fields(vario, system, battery_mode, fields);
}

void ble_vario_get_nus_link(ble_vario_nus_link_t *link) {
    uint16_t mtu = BLE_DEFAULT_ATT_MTU;

    if (link == NULL) {
        return;
    }
    portENTER_CRITICAL(&ble_state_lock);
    link->generation = nus_link_generation;
    link->connection_interval_us = connection_interval_us;
    link->att_mtu = negotiated_att_mtu;
    link->connected = connection_handle != BLE_HS_CONN_HANDLE_NONE;
    link->subscribed = notification_subscribed;
    mtu = negotiated_att_mtu;
    portEXIT_CRITICAL(&ble_state_lock);
    link->payload_capacity = BLE_DEFAULT_ATT_MTU -
                             BLE_ATT_NOTIFICATION_OVERHEAD;
    if (mtu > BLE_ATT_NOTIFICATION_OVERHEAD) {
        link->payload_capacity = mtu - BLE_ATT_NOTIFICATION_OVERHEAD;
    }
}

esp_err_t ble_vario_notify_nus_fragment(uint32_t generation,
                                        const uint8_t *data, size_t length,
                                        int32_t *nimble_error) {
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    uint16_t payload_capacity = 0U;
    struct os_mbuf *packet = NULL;
    int rc = 0;

    if (nimble_error != NULL) {
        *nimble_error = 0;
    }
    if (data == NULL || length == 0U || length > UINT16_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&ble_state_lock);
    if (nimble_initialized && !stop_requested && notification_subscribed &&
        connection_handle != BLE_HS_CONN_HANDLE_NONE &&
        generation == nus_link_generation) {
        handle = connection_handle;
        payload_capacity = BLE_DEFAULT_ATT_MTU -
                           BLE_ATT_NOTIFICATION_OVERHEAD;
        if (negotiated_att_mtu > BLE_ATT_NOTIFICATION_OVERHEAD) {
            payload_capacity = negotiated_att_mtu -
                               BLE_ATT_NOTIFICATION_OVERHEAD;
        }
    }
    portEXIT_CRITICAL(&ble_state_lock);
    if (handle == BLE_HS_CONN_HANDLE_NONE) {
        if (nimble_error != NULL) {
            *nimble_error = BLE_HS_ENOTCONN;
        }
        return ESP_ERR_INVALID_STATE;
    }
    if (length > payload_capacity) {
        if (nimble_error != NULL) {
            *nimble_error = BLE_HS_EMSGSIZE;
        }
        return ESP_FAIL;
    }
    packet = ble_hs_mbuf_from_flat(data, (uint16_t) length);
    if (packet == NULL) {
        if (nimble_error != NULL) {
            *nimble_error = BLE_HS_ENOMEM;
        }
        return ESP_ERR_NO_MEM;
    }
    rc = ble_gatts_notify_custom(handle, nus_tx_value_handle, packet);
    if (nimble_error != NULL) {
        *nimble_error = rc;
    }
    if (rc == 0) {
        return ESP_OK;
    }
    if (rc == BLE_HS_ENOMEM || rc == BLE_HS_ENOMEM_EVT ||
        rc == BLE_HS_EBUSY || rc == BLE_HS_EAGAIN) {
        return ESP_ERR_NO_MEM;
    }
    if (rc == BLE_HS_ENOTCONN) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_FAIL;
}

esp_err_t ble_vario_reset_nus_connection(uint32_t generation) {
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    int rc = 0;

    portENTER_CRITICAL(&ble_state_lock);
    if (nimble_initialized && !stop_requested &&
        connection_handle != BLE_HS_CONN_HANDLE_NONE &&
        generation == nus_link_generation) {
        handle = connection_handle;
        notification_subscribed = false;
        last_notify_success_us = 0;
        advance_link_generation();
        if (tx_wakeup_task != NULL) {
            xTaskNotifyGive(tx_wakeup_task);
        }
    }
    portEXIT_CRITICAL(&ble_state_lock);
    if (handle == BLE_HS_CONN_HANDLE_NONE) {
        return ESP_ERR_INVALID_STATE;
    }
    rc = ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        return ESP_OK;
    }
    return ESP_FAIL;
}

void ble_vario_publish_nus_tx_diagnostics(
    const ble_nus_tx_statistics_t *statistics,
    int64_t success_us) {
    if (statistics == NULL) {
        return;
    }
    portENTER_CRITICAL(&ble_state_lock);
    nus_tx_statistics = *statistics;
    last_notify_success_us = success_us;
    portEXIT_CRITICAL(&ble_state_lock);
}

void ble_vario_get_diagnostics(ble_vario_diagnostics_t *diagnostics) {
    if (diagnostics == NULL) {
        return;
    }

    portENTER_CRITICAL(&ble_state_lock);
    diagnostics->sentence_count = nus_tx_statistics.sentence_count;
    diagnostics->dropped_sentence_count =
        nus_tx_statistics.dropped_sentence_count;
    diagnostics->gps_pair_count = nus_tx_statistics.gps_pair_count;
    diagnostics->gps_dropped_pair_count =
        nus_tx_statistics.gps_dropped_pair_count;
    diagnostics->fragment_attempt_count =
        nus_tx_statistics.fragment_attempt_count;
    diagnostics->fragment_accepted_count =
        nus_tx_statistics.fragment_accepted_count;
    diagnostics->fragment_error_count =
        nus_tx_statistics.fragment_error_count;
    diagnostics->lk8ex1_coalesced_count =
        nus_tx_statistics.lk8ex1_coalesced_count;
    diagnostics->gps_coalesced_count =
        nus_tx_statistics.gps_coalesced_count;
    diagnostics->partial_abort_count =
        nus_tx_statistics.partial_abort_count;
    diagnostics->stream_resync_count =
        nus_tx_statistics.stream_resync_count;
    diagnostics->link_generation = nus_link_generation;
    diagnostics->connection_interval_us = connection_interval_us;
    diagnostics->att_mtu = negotiated_att_mtu;
    diagnostics->last_notify_error =
        nus_tx_statistics.last_notify_error;
    diagnostics->last_notify_success_us = last_notify_success_us;
    diagnostics->connected =
        connection_handle != BLE_HS_CONN_HANDLE_NONE;
    diagnostics->subscribed = notification_subscribed;
    portEXIT_CRITICAL(&ble_state_lock);
}
