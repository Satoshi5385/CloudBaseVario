#include "domain/board_info.h"

#include <inttypes.h>
#include <stdio.h>

static bool format_info(const board_identity_t *identity,
                         const board_descriptor_t *descriptor,
                         const firmware_metadata_t *firmware,
                         const firmware_authentication_t *authentication,
                         char output[BOARD_INFO_TEXT_CAPACITY]) {
    int written;
    const char *key_id;
    const char *image_sha256;
    const char *gps_installed = "UNKNOWN";
    const char *board_name = "UNKNOWN";
    const char *serial = "UNKNOWN";
    char board_id[16] = "UNKNOWN";

    if (firmware == NULL || authentication == NULL || output == NULL) {
        return false;
    }
    if (identity != NULL) {
        if (!board_identity_validate(identity) || descriptor == NULL ||
            board_identity_descriptor(identity->board_id) != descriptor) {
            return false;
        }
        board_name = descriptor->model;
        serial = identity->serial;
        gps_installed = "no";
        if (identity->gps_installed == 1U) {
            gps_installed = "yes";
        }
        (void) snprintf(board_id, sizeof(board_id), "0x%04" PRIx16,
                        identity->board_id);
    } else if (descriptor != NULL) {
        return false;
    }
    key_id = authentication->key_id;
    image_sha256 = authentication->payload_sha256;
    if (key_id[0] == '\0') {
        key_id = "-";
    }
    if (image_sha256[0] == '\0') {
        image_sha256 = "-";
    }
    written = snprintf(
        output, BOARD_INFO_TEXT_CAPACITY,
        "Board name: %s\r\n"
        "Board ID: %s\r\n"
        "Serial number: %s\r\n"
        "GPS installed: %s\r\n"
        "Firmware version: %s\r\n"
        "Firmware git hash: %s\r\n"
        "Firmware authenticity: %s\r\n"
        "Authenticity key ID: %s\r\n"
        "Firmware image SHA-256: %s\r\n",
        board_name, board_id, serial,
        gps_installed,
        firmware->version, firmware->git_hash,
        firmware_authenticity_name(authentication->authenticity),
        key_id, image_sha256);
    return written > 0 && (size_t) written < BOARD_INFO_TEXT_CAPACITY;
}

bool board_info_format(const board_identity_t *identity,
                       const board_descriptor_t *descriptor,
                       const firmware_metadata_t *firmware,
                       const firmware_authentication_t *authentication,
                       char output[BOARD_INFO_TEXT_CAPACITY]) {
    return identity != NULL &&
           format_info(identity, descriptor, firmware, authentication, output);
}

bool board_info_format_recovery(
    const board_identity_t *identity, const board_descriptor_t *descriptor,
    const firmware_metadata_t *firmware,
    const firmware_authentication_t *authentication,
    char output[BOARD_INFO_TEXT_CAPACITY]) {
    return format_info(identity, descriptor, firmware, authentication, output);
}
