#include "platform/ble_pairing.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "mbedtls/platform_util.h"
#include "nimble/hci_common.h"
#include "nimble/nimble_port.h"
#include "nvs.h"
#include "os/os_mbuf.h"

#define PAIRING_NAMESPACE "ble_pairing"
#define PAIRING_OWNER_KEY "owner"
#define PAIRING_RESET_KEY "reset_peer"
#define PAIRING_NAME_KEY "peer_name"
#define DEVICE_NAME_UUID UINT16_C(0x2A00)
#define DEVICE_NAME_MAX_BYTES 248U
#define GATT_LAST_HANDLE UINT16_MAX

typedef struct {
    ble_addr_t address;
    char name[DEVICE_NAME_MAX_BYTES + 1U];
} pairing_name_t;

static const char *TAG = "ble_pairing";
static const ble_uuid16_t device_name_uuid = BLE_UUID16_INIT(DEVICE_NAME_UUID);

#if !CONFIG_BT_NIMBLE_SECURITY_ENABLE || !CONFIG_BT_NIMBLE_NVS_PERSIST || \
    !CONFIG_BT_NIMBLE_GATT_CLIENT || !CONFIG_BT_NIMBLE_HS_PVCY || \
    CONFIG_BT_NIMBLE_MAX_BONDS < 2 || CONFIG_BT_NIMBLE_HANDLE_REPEAT_PAIRING_DELETION
#error "BLE pairing requires the NimBLE settings in sdkconfig.defaults"
#endif

/* Snapshot shared by the NimBLE host and USB storage tasks. */
static portMUX_TYPE pairing_lock = portMUX_INITIALIZER_UNLOCKED;
static ble_pairing_peer_t bonded_peer;
static pairing_name_t public_name;
static bool reset_pending;

/* Security Manager, controller filtering, and name discovery run on the host. */
static ble_store_write_fn *write_store;
static bool bond_write_failed;
static struct ble_npl_event name_read_event;
static uint16_t name_connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t name_attribute;
static pairing_name_t incoming_name;
static size_t name_bytes;

/* ESP-IDF's NimBLE example initializes this SDK-provided persistent store. */
void ble_store_config_init(void);

/* NVS name and data arguments are non-null at internal call sites. */
static esp_err_t read_value(const char *key, void *value, size_t size) {
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(PAIRING_NAMESPACE, NVS_READONLY, &handle);
    if (result == ESP_OK) {
        size_t stored_size = size;
        result = nvs_get_blob(handle, key, value, &stored_size);
        nvs_close(handle);
        if (result == ESP_OK && stored_size != size) {
            result = ESP_ERR_INVALID_SIZE;
        }
    }
    return result;
}

/* A null value deletes the key; all key arguments are non-null. */
static esp_err_t update_value(const char *key, const void *value, size_t size) {
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(PAIRING_NAMESPACE, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        if (value == NULL) {
            result = nvs_erase_key(handle, key);
            if (result == ESP_ERR_NVS_NOT_FOUND) {
                result = ESP_OK;
            }
        } else {
            result = nvs_set_blob(handle, key, value, size);
        }
        if (result == ESP_OK) {
            result = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return result;
}

static ble_pairing_peer_t copy_peer(void) {
    ble_pairing_peer_t peer;
    portENTER_CRITICAL(&pairing_lock);
    peer = bonded_peer;
    portEXIT_CRITICAL(&pairing_lock);
    return peer;
}

static void publish_peer(ble_addr_t address, pairing_name_t name) {
    portENTER_CRITICAL(&pairing_lock);
    bonded_peer.address = address;
    bonded_peer.present = true;
    public_name = name;
    portEXIT_CRITICAL(&pairing_lock);
}

static int reject_store_overflow(struct ble_store_status_event *event,
                                 void *context) {
    (void) event;
    (void) context;
    return BLE_HS_ESTORE_CAP;
}

/* NimBLE supplies a non-null store value. */
static int write_bond_store(int object_type, const union ble_store_value *value) {
    bool security = object_type == BLE_STORE_OBJ_TYPE_OUR_SEC ||
                    object_type == BLE_STORE_OBJ_TYPE_PEER_SEC;
    /* The application admits one peer regardless of the SDK's store capacity. */
    if (security && (copy_peer().present || bond_write_failed)) {
        return BLE_HS_ESTORE_CAP;
    }
    int result = write_store(object_type, value);
    if (security && result != 0) {
        bond_write_failed = true;
        ESP_LOGE(TAG, "bond store write failed: %d", result);
    }
    return result;
}

static esp_err_t apply_saved_reset(void) {
    ble_addr_t reset_peer = {0};
    esp_err_t result = read_value(PAIRING_RESET_KEY, &reset_peer, sizeof(reset_peer));
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }
    if (reset_peer.type != BLE_ADDR_PUBLIC && reset_peer.type != BLE_ADDR_RANDOM) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    int rc = ble_store_util_delete_peer(&reset_peer);
    if (rc != 0) {
        ESP_LOGE(TAG, "bond removal failed: %d", rc);
        return ESP_FAIL;
    }
    result = update_value(PAIRING_NAME_KEY, NULL, 0U);
    if (result == ESP_OK) {
        result = update_value(PAIRING_OWNER_KEY, NULL, 0U);
    }
    if (result == ESP_OK) {
        result = update_value(PAIRING_RESET_KEY, NULL, 0U);
    }
    return result;
}

/* Validate a bounded name before it becomes a USB-visible JSON string. */
static bool valid_name(const char *name, size_t length) {
    const unsigned char *bytes = (const unsigned char *) name;
    size_t offset = 0U;
    if (length == 0U) {
        return false;
    }
    while (offset < length) {
        uint8_t first = bytes[offset];
        size_t count = 1U;
        uint8_t second_min = UINT8_C(0x80);
        uint8_t second_max = UINT8_C(0xBF);
        if (first < UINT8_C(0x20)) {
            return false;
        }
        if (first < UINT8_C(0x80)) {
            offset++;
            continue;
        }
        if (first >= UINT8_C(0xC2) && first <= UINT8_C(0xDF)) {
            count = 2U;
        } else if (first >= UINT8_C(0xE0) && first <= UINT8_C(0xEF)) {
            count = 3U;
            if (first == UINT8_C(0xE0)) {
                second_min = UINT8_C(0xA0);
            } else if (first == UINT8_C(0xED)) {
                second_max = UINT8_C(0x9F);
            }
        } else if (first >= UINT8_C(0xF0) && first <= UINT8_C(0xF4)) {
            count = 4U;
            if (first == UINT8_C(0xF0)) {
                second_min = UINT8_C(0x90);
            } else if (first == UINT8_C(0xF4)) {
                second_max = UINT8_C(0x8F);
            }
        } else {
            return false;
        }
        if (length - offset < count || bytes[offset + 1U] < second_min ||
            bytes[offset + 1U] > second_max) {
            return false;
        }
        for (size_t index = 2U; index < count; index++) {
            if ((bytes[offset + index] & UINT8_C(0xC0)) != UINT8_C(0x80)) {
                return false;
            }
        }
        offset += count;
    }
    return true;
}

static int name_value_read(uint16_t handle, const struct ble_gatt_error *error,
                           struct ble_gatt_attr *attr, void *context) {
    (void) context;
    if (handle != name_connection || error == NULL) {
        return BLE_HS_EAPP;
    }
    if (error->status == BLE_HS_EDONE) {
        name_connection = BLE_HS_CONN_HANDLE_NONE;
        if (valid_name(incoming_name.name, name_bytes)) {
            incoming_name.name[name_bytes] = '\0';
            esp_err_t result = update_value(PAIRING_NAME_KEY, &incoming_name,
                                            sizeof(incoming_name));
            if (result != ESP_OK) {
                ESP_LOGW(TAG, "could not save device name: %s", esp_err_to_name(result));
            }
            portENTER_CRITICAL(&pairing_lock);
            public_name = incoming_name;
            portEXIT_CRITICAL(&pairing_lock);
        }
        return 0;
    }
    if (error->status != 0 || attr == NULL || attr->om == NULL ||
        attr->offset != name_bytes) {
        name_connection = BLE_HS_CONN_HANDLE_NONE;
        return BLE_HS_EAPP;
    }
    uint16_t length = OS_MBUF_PKTLEN(attr->om);
    if (length > DEVICE_NAME_MAX_BYTES - name_bytes ||
        os_mbuf_copydata(attr->om, 0, length, &incoming_name.name[name_bytes]) != 0) {
        name_connection = BLE_HS_CONN_HANDLE_NONE;
        return BLE_HS_EAPP;
    }
    name_bytes += length;
    return 0;
}

static void read_full_name(struct ble_npl_event *event) {
    (void) event;
    struct ble_gap_conn_desc description = {0};
    if (ble_gap_conn_find(name_connection, &description) != 0 ||
        !description.sec_state.encrypted ||
        ble_gattc_read_long(name_connection, name_attribute, 0U,
                            name_value_read, NULL) != 0) {
        name_connection = BLE_HS_CONN_HANDLE_NONE;
    }
}

static int name_handle_read(uint16_t handle, const struct ble_gatt_error *error,
                            struct ble_gatt_attr *attr, void *context) {
    (void) context;
    if (handle != name_connection) {
        return BLE_HS_EAPP;
    }
    if (error == NULL || error->status != 0 || attr == NULL) {
        name_connection = BLE_HS_CONN_HANDLE_NONE;
        return BLE_HS_EAPP;
    }
    name_attribute = attr->handle;
    /* Start the long read after the single GATT procedure slot is released. */
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &name_read_event);
    return BLE_HS_EDONE;
}

static void request_name(uint16_t handle, ble_addr_t identity) {
    name_connection = handle;
    memset(&incoming_name, 0, sizeof(incoming_name));
    incoming_name.address = identity;
    name_bytes = 0U;
    if (ble_gattc_read_by_uuid(handle, 1U, GATT_LAST_HANDLE, &device_name_uuid.u,
                               name_handle_read, NULL) != 0) {
        name_connection = BLE_HS_CONN_HANDLE_NONE;
    }
}

static bool has_bond_key(ble_addr_t identity) {
    struct ble_store_key_sec key = {.peer_addr = identity};
    struct ble_store_value_sec security = {0};
    int result = ble_store_read_our_sec(&key, &security);
    bool has_key = result == 0 && security.ltk_present;
    mbedtls_platform_zeroize(&security, sizeof(security));
    return has_key;
}

esp_err_t ble_pairing_init(void) {
    ble_addr_t identity = {0};
    ble_addr_t owner = {0};
    int count = 0;
    bond_write_failed = false;
    name_connection = BLE_HS_CONN_HANDLE_NONE;
    ble_npl_event_init(&name_read_event, read_full_name, NULL);
    ble_store_config_init();
    esp_err_t result = apply_saved_reset();
    if (result != ESP_OK) {
        return result;
    }
    if (ble_store_util_bonded_peers(&identity, &count, 1) != 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    result = read_value(PAIRING_OWNER_KEY, &owner, sizeof(owner));
    if (result == ESP_OK) {
        if (owner.type != BLE_ADDR_PUBLIC && owner.type != BLE_ADDR_RANDOM) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (count != 1 || ble_addr_cmp(&identity, &owner) != 0 || !has_bond_key(owner)) {
            /* A missing bond must not reopen enrollment. USB can still clear it. */
            pairing_name_t empty = {0};
            publish_peer(owner, empty);
            return ESP_ERR_INVALID_RESPONSE;
        }
    } else if (result != ESP_ERR_NVS_NOT_FOUND) {
        return result;
    } else if (count == 1) {
        /* Recover a completed NimBLE bond after power loss before saving the owner. */
        if (!has_bond_key(identity)) {
            pairing_name_t empty = {0};
            publish_peer(identity, empty);
            return ESP_ERR_INVALID_RESPONSE;
        }
        result = update_value(PAIRING_OWNER_KEY, &identity, sizeof(identity));
        if (result != ESP_OK) {
            return result;
        }
    }
    if (count == 1) {
        pairing_name_t saved_name = {0};
        if (read_value(PAIRING_NAME_KEY, &saved_name, sizeof(saved_name)) != ESP_OK ||
            ble_addr_cmp(&identity, &saved_name.address) != 0 ||
            saved_name.name[DEVICE_NAME_MAX_BYTES] != '\0' ||
            !valid_name(saved_name.name, strlen(saved_name.name))) {
            memset(&saved_name, 0, sizeof(saved_name));
        }
        publish_peer(identity, saved_name);
    }
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_sc = 1U;
    ble_hs_cfg.sm_bonding = count == 0;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = reject_store_overflow;
    write_store = ble_hs_cfg.store_write_cb;
    ble_hs_cfg.store_write_cb = write_bond_store;
    return ESP_OK;
}

int ble_pairing_prepare_advertising(struct ble_gap_adv_params *parameters) {
    if (parameters == NULL) {
        return BLE_HS_EINVAL;
    }
    if (bond_write_failed) {
        return BLE_HS_ESTORE_CAP;
    }
    ble_pairing_peer_t peer = copy_peer();
    if (!peer.present) {
        return 0;
    }
    int result = ble_gap_wl_set(&peer.address, 1U);
    if (result == 0) {
        parameters->filter_policy = BLE_HCI_ADV_FILT_CONN;
    }
    return result;
}

ble_pairing_link_t ble_pairing_check_connection(uint16_t handle) {
    ble_pairing_peer_t peer = copy_peer();
    struct ble_gap_conn_desc description = {0};
    if (bond_write_failed) {
        return BLE_PAIRING_LINK_REJECTED;
    }
    if (!peer.present) {
        return BLE_PAIRING_LINK_OPEN;
    }
    if (ble_gap_conn_find(handle, &description) != 0 ||
        ble_addr_cmp(&description.peer_id_addr, &peer.address) != 0) {
        return BLE_PAIRING_LINK_REJECTED;
    }
    return BLE_PAIRING_LINK_PENDING;
}

ble_pairing_link_t ble_pairing_encryption_changed(uint16_t handle, int status) {
    ble_pairing_peer_t peer = copy_peer();
    struct ble_gap_conn_desc description = {0};
    if (bond_write_failed || ble_gap_conn_find(handle, &description) != 0) {
        return BLE_PAIRING_LINK_REJECTED;
    }
    bool bonded = status == 0 && description.sec_state.encrypted &&
                  description.sec_state.bonded;
    if (peer.present) {
        if (bonded && ble_addr_cmp(&description.peer_id_addr, &peer.address) == 0) {
            return BLE_PAIRING_LINK_OPEN;
        }
        return BLE_PAIRING_LINK_REJECTED;
    }
    if (bonded) {
        ble_addr_t identity = {0};
        int count = 0;
        if (ble_store_util_bonded_peers(&identity, &count, 1) != 0 ||
            count != 1 || ble_addr_cmp(&identity, &description.peer_id_addr) != 0 ||
            !has_bond_key(identity)) {
            bond_write_failed = true;
            ESP_LOGE(TAG, "bond completion could not be verified");
            return BLE_PAIRING_LINK_REJECTED;
        }
        pairing_name_t empty = {0};
        publish_peer(identity, empty);
        ble_hs_cfg.sm_bonding = 0U;
        esp_err_t result = update_value(PAIRING_OWNER_KEY, &identity, sizeof(identity));
        if (result != ESP_OK) {
            bond_write_failed = true;
            ESP_LOGE(TAG, "could not save bond owner: %s", esp_err_to_name(result));
            return BLE_PAIRING_LINK_REJECTED;
        }
        request_name(handle, identity);
    }
    return BLE_PAIRING_LINK_OPEN;
}

/* The caller supplies a valid file and a validated, NUL-terminated UTF-8 name. */
static bool write_name(FILE *file, const char *name) {
    if (fputs(",\n  \"device_name\": \"", file) == EOF) {
        return false;
    }
    for (const char *byte = name; *byte != '\0'; byte++) {
        if ((*byte == '"' || *byte == '\\') && fputc('\\', file) == EOF) {
            return false;
        }
        if (fputc((unsigned char) *byte, file) == EOF) {
            return false;
        }
    }
    return fputc('"', file) != EOF;
}

esp_err_t ble_pairing_export_file(const char *path, ble_pairing_peer_t *exported) {
    if (path == NULL || exported == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(exported, 0, sizeof(*exported));
    portENTER_CRITICAL(&pairing_lock);
    ble_pairing_peer_t peer = bonded_peer;
    pairing_name_t name = public_name;
    bool pending = reset_pending;
    portEXIT_CRITICAL(&pairing_lock);
    if (!peer.present || pending) {
        if (unlink(path) == 0 || errno == ENOENT) {
            return ESP_OK;
        }
        return ESP_FAIL;
    }
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return ESP_FAIL;
    }
    const char *type = "public";
    if (peer.address.type == BLE_ADDR_RANDOM) {
        type = "random";
    }
    const uint8_t *mac = peer.address.val;
    bool ok = fprintf(file, "{\n  \"peer_identity_mac\": \"%02X:%02X:%02X:%02X:%02X:%02X\","
                            "\n  \"address_type\": \"%s\"",
                      (unsigned int) mac[5], (unsigned int) mac[4], (unsigned int) mac[3],
                      (unsigned int) mac[2], (unsigned int) mac[1], (unsigned int) mac[0],
                      type) >= 0;
    if (ok && name.name[0] != '\0') {
        ok = write_name(file, name.name);
    }
    if (ok) {
        ok = fputs("\n}\n", file) != EOF && fflush(file) == 0;
    }
    int close_result = fclose(file);
    if (!ok || close_result != 0) {
        (void) unlink(path);
        return ESP_FAIL;
    }
    *exported = peer;
    return ESP_OK;
}

esp_err_t ble_pairing_commit_deletion(const char *path,
                                      const ble_pairing_peer_t *exported) {
    struct stat status = {0};
    if (path == NULL || exported == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!exported->present || stat(path, &status) == 0) {
        return ESP_OK;
    }
    if (errno != ENOENT) {
        return ESP_FAIL;
    }
    ble_pairing_peer_t peer = copy_peer();
    if (!peer.present || ble_addr_cmp(&peer.address, &exported->address) != 0) {
        return ESP_OK;
    }
    esp_err_t result = update_value(PAIRING_RESET_KEY, &peer.address,
                                    sizeof(peer.address));
    if (result == ESP_OK) {
        portENTER_CRITICAL(&pairing_lock);
        reset_pending = true;
        portEXIT_CRITICAL(&pairing_lock);
    }
    return result;
}
