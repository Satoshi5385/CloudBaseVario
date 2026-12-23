#include "platform/ble_pairing_storage.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "nvs.h"

#define PAIRING_NAMESPACE "ble_pairing"
#define PAIRING_OWNER_KEY "owner"
#define PAIRING_RESET_KEY "reset_peer"
#define PAIRING_NAME_KEY "peer_name"

/* Snapshot shared by the NimBLE host and USB storage tasks. */
static portMUX_TYPE pairing_lock = portMUX_INITIALIZER_UNLOCKED;
static ble_pairing_peer_t bonded_peer;
static pairing_name_t public_name;
static bool reset_pending;

/* NVS name and data arguments are non-null at internal call sites. */
static esp_err_t read_value(const char *key, void *value, size_t size) {
    nvs_handle_t handle = 0;
    if (value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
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

ble_pairing_peer_t pairing_copy_peer(void) {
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

/* Validate a bounded name before it becomes a USB-visible JSON string. */
bool pairing_valid_name(const char *name, size_t length) {
    const unsigned char *bytes = (const unsigned char *) name;
    size_t offset = 0U;
    if (name == NULL || length == 0U || length > DEVICE_NAME_MAX_BYTES) {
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

esp_err_t pairing_read_reset(ble_addr_t *address) {
    return read_value(PAIRING_RESET_KEY, address, sizeof(*address));
}

esp_err_t pairing_clear_records(void) {
    esp_err_t result = update_value(PAIRING_NAME_KEY, NULL, 0U);
    if (result == ESP_OK) {
        result = update_value(PAIRING_OWNER_KEY, NULL, 0U);
    }
    if (result == ESP_OK) {
        result = update_value(PAIRING_RESET_KEY, NULL, 0U);
    }
    return result;
}

esp_err_t pairing_read_owner(ble_addr_t *address) {
    return read_value(PAIRING_OWNER_KEY, address, sizeof(*address));
}

esp_err_t pairing_save_owner(const ble_addr_t *address) {
    if (address == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return update_value(PAIRING_OWNER_KEY, address, sizeof(*address));
}

void pairing_publish_peer(ble_addr_t address) {
    pairing_name_t empty = {0};
    publish_peer(address, empty);
}

void pairing_restore_peer(ble_addr_t identity) {
    pairing_name_t saved_name = {0};
    if (read_value(PAIRING_NAME_KEY, &saved_name, sizeof(saved_name)) != ESP_OK ||
        ble_addr_cmp(&identity, &saved_name.address) != 0 ||
        saved_name.name[DEVICE_NAME_MAX_BYTES] != '\0' ||
        !pairing_valid_name(saved_name.name, strlen(saved_name.name))) {
        memset(&saved_name, 0, sizeof(saved_name));
    }
    publish_peer(identity, saved_name);
}

esp_err_t pairing_save_name(const pairing_name_t *name) {
    if (name == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t result = update_value(PAIRING_NAME_KEY, name, sizeof(*name));
    portENTER_CRITICAL(&pairing_lock);
    public_name = *name;
    portEXIT_CRITICAL(&pairing_lock);
    return result;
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
    ble_pairing_peer_t peer = pairing_copy_peer();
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
