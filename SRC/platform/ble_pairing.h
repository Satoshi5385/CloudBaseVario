#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "host/ble_gap.h"

#define BLE_PAIRING_FILENAME "ble_pairing.json"

typedef struct {
    ble_addr_t address;
    bool present;
} ble_pairing_peer_t;

typedef enum {
    BLE_PAIRING_LINK_OPEN,
    BLE_PAIRING_LINK_PENDING,
    BLE_PAIRING_LINK_REJECTED,
} ble_pairing_link_t;

/** Initialize the NimBLE bond store and apply a saved USB reset before host startup. */
esp_err_t ble_pairing_init(void);

/** Configure connection filtering from the current bond on the NimBLE host task. */
int ble_pairing_prepare_advertising(struct ble_gap_adv_params *parameters);

/** Decide whether a new link may use application services immediately. */
ble_pairing_link_t ble_pairing_check_connection(uint16_t handle);

/** Process SMP completion or link encryption restoration on the host task. */
ble_pairing_link_t ble_pairing_encryption_changed(uint16_t handle, int status);

/** Write the public status for the next MSC session and capture its exported peer. */
esp_err_t ble_pairing_export_file(const char *path, ble_pairing_peer_t *exported);

/** Record a reboot-time reset if the host deleted the file it was shown. */
esp_err_t ble_pairing_commit_deletion(const char *path,
                                      const ble_pairing_peer_t *exported);
