#pragma once

#include <stddef.h>
#include "platform/ble_pairing.h"

#define DEVICE_NAME_MAX_BYTES 248U

typedef struct {
    ble_addr_t address;
    char name[DEVICE_NAME_MAX_BYTES + 1U];
} pairing_name_t;

/** Read the peer whose bond should be removed on startup. */
esp_err_t pairing_read_reset(ble_addr_t *address);

/** Clear the reset request last, after the host has removed the bond. */
esp_err_t pairing_clear_records(void);

/** Read the identity of the owner saved in NVS. */
esp_err_t pairing_read_owner(ble_addr_t *address);

/** Persist the owner of the completed bond. */
esp_err_t pairing_save_owner(const ble_addr_t *address);

/** Return the current bond under the shared snapshot lock. */
ble_pairing_peer_t pairing_copy_peer(void);

/** Publish an owner without a device name. */
void pairing_publish_peer(ble_addr_t address);

/** Publish an owner with its saved name if valid and for the same peer. */
void pairing_restore_peer(ble_addr_t address);

/** Check a bounded UTF-8 device name before publication. */
bool pairing_valid_name(const char *name, size_t length);

/** Persist a validated name and publish it even if NVS is unavailable. */
esp_err_t pairing_save_name(const pairing_name_t *name);
