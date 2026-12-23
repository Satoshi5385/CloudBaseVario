#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "nvs.h"
#include "platform/ble_pairing_storage.h"

/* Each production write opens a handle, updates one key and commits it. */
typedef struct {
    unsigned char bytes[sizeof(pairing_name_t)];
    size_t length;
} blob_t;

static blob_t owner, reset, device, staged;
static blob_t *target;
static int open_handle;
static blob_t *fail_commit_for;
static unsigned reset_writes;

static blob_t *lookup(const char *key) {
    if (strcmp(key, "owner") == 0) return &owner;
    if (strcmp(key, "peer_name") == 0) return &device;
    assert(strcmp(key, "reset_peer") == 0);
    return &reset;
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) {
    assert(strcmp(name, "ble_pairing") == 0 && !open_handle);
    open_handle = *handle = mode + 1;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *data, size_t *length) {
    assert(open_handle == handle && handle == NVS_READONLY + 1);
    blob_t *value = lookup(key);
    if (!value->length) return ESP_ERR_NVS_NOT_FOUND;
    assert(value->length <= *length);
    memcpy(data, value->bytes, value->length);
    *length = value->length;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t length) {
    assert(open_handle == handle && handle == NVS_READWRITE + 1);
    assert(length <= sizeof(staged.bytes));
    target = lookup(key);
    if (target == &reset) ++reset_writes;
    memcpy(staged.bytes, data, length);
    staged.length = length;
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key) {
    assert(open_handle == handle && handle == NVS_READWRITE + 1);
    target = lookup(key);
    staged.length = 0;
    return target->length ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_commit(nvs_handle_t handle) {
    assert(open_handle == handle && target);
    if (target == fail_commit_for) return ESP_FAIL;
    *target = staged;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle) {
    assert(open_handle == handle);
    open_handle = 0;
    target = NULL;
}

static void check_export(const char *path, const char *type, const char *name) {
    char buffer[1024] = {0};
    FILE *file = fopen(path, "rb");
    assert(file && fread(buffer, 1, sizeof(buffer), file) < sizeof(buffer));
    assert(feof(file) && fclose(file) == 0);
    cJSON *json = cJSON_ParseWithOpts(buffer, NULL, 1);
    assert(cJSON_IsObject(json) && cJSON_GetArraySize(json) == (name ? 3 : 2));
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(json, "peer_identity_mac")->valuestring,
                  "01:02:03:04:05:06") == 0);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(json, "address_type")->valuestring, type) == 0);
    cJSON *item = cJSON_GetObjectItemCaseSensitive(json, "device_name");
    if (name) {
        assert(cJSON_IsString(item) && strcmp(item->valuestring, name) == 0);
    } else {
        assert(item == NULL);
    }
    cJSON_Delete(json);
}

static void test_device_name(void) {
    char full[DEVICE_NAME_MAX_BYTES + 1];
    memset(full, 'a', sizeof(full));
    assert(pairing_valid_name(full, DEVICE_NAME_MAX_BYTES));
    assert(!pairing_valid_name(full, sizeof(full)));
    assert(pairing_valid_name("電話", 6));
    assert(!pairing_valid_name("電話", 5));
    assert(!pairing_valid_name("", 0));
    assert(!pairing_valid_name("a\nb", 3));
    assert(!pairing_valid_name("\xED\xA0\x80", 3));
    assert(!pairing_valid_name("\xF4\x90\x80\x80", 4));
    assert(!pairing_valid_name("\xC0\x80", 2));
}

int main(void) {
    char dir[] = "/tmp/cbv-pair-XXXXXX";
    char path[128];
    const ble_addr_t peer = {BLE_ADDR_RANDOM, {6, 5, 4, 3, 2, 1}};
    ble_addr_t other = peer, saved;
    other.type = BLE_ADDR_PUBLIC;
    const pairing_name_t name = {peer, "A \"phone\" \\ 電話"};
    ble_pairing_peer_t exported, previous;
    test_device_name();
    assert(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/%s", dir, BLE_PAIRING_FILENAME);
    assert(ble_pairing_export_file(path, &exported) == ESP_OK && !exported.present);
    assert(access(path, F_OK) != 0);
    assert(pairing_save_owner(&peer) == ESP_OK);
    assert(pairing_read_owner(&saved) == ESP_OK && !ble_addr_cmp(&saved, &peer));
    pairing_publish_peer(peer);
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_OK && !reset_writes);
    assert(pairing_save_name(&name) == ESP_OK);
    pairing_restore_peer(peer);
    assert(ble_pairing_export_file(path, &previous) == ESP_OK && previous.present);
    check_export(path, "random", name.name);
    assert(ble_pairing_commit_deletion(path, &previous) == ESP_OK && !reset_writes);
    assert(unlink(path) == 0);

    /* The same MAC with a different address type is a different identity. */
    pairing_restore_peer(other);
    assert(ble_pairing_commit_deletion(path, &previous) == ESP_OK && !reset_writes);
    assert(ble_pairing_export_file(path, &exported) == ESP_OK);
    check_export(path, "public", NULL);
    device.length--;
    pairing_restore_peer(peer);
    assert(ble_pairing_export_file(path, &exported) == ESP_OK && exported.present);
    check_export(path, "random", NULL);
    assert(unlink(path) == 0);

    fail_commit_for = &reset;
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_FAIL && reset_writes == 1);
    assert(pairing_read_reset(&saved) == ESP_ERR_NVS_NOT_FOUND);
    assert(ble_pairing_export_file(path, &exported) == ESP_OK && exported.present);
    assert(unlink(path) == 0);
    fail_commit_for = NULL;
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_OK && reset_writes == 2);
    assert(pairing_read_reset(&saved) == ESP_OK && !ble_addr_cmp(&saved, &peer));
    assert(ble_pairing_export_file(path, &exported) == ESP_OK && !exported.present);
    assert(access(path, F_OK) != 0);
    fail_commit_for = &owner;
    assert(pairing_clear_records() == ESP_FAIL);
    assert(!device.length && owner.length && reset.length);
    assert(pairing_read_reset(&saved) == ESP_OK);
    fail_commit_for = NULL;
    assert(pairing_clear_records() == ESP_OK && pairing_clear_records() == ESP_OK);
    assert(!device.length && !owner.length && !reset.length && !open_handle);
    assert(rmdir(dir) == 0);
    puts("BLE pairing storage tests passed");
    return 0;
}
