#pragma once

#include <stdbool.h>

#include "domain/board_identity.h"
#include "domain/firmware_metadata.h"
#include "domain/firmware_authentication.h"

#define BOARD_INFO_TEXT_CAPACITY 320U

/**
 * @brief Format the canonical user-visible board-information text file.
 *
 * The caller must provide a valid identity, its matching descriptor, and
 * parsed firmware metadata. The resulting ASCII text uses CRLF line endings
 * for host-friendly display on the USB FAT volume.
 */
bool board_info_format(const board_identity_t *identity,
                       const board_descriptor_t *descriptor,
                       const firmware_metadata_t *firmware,
                       const firmware_authentication_t *authentication,
                       char output[BOARD_INFO_TEXT_CAPACITY]);

/**
 * @brief Format recovery information, allowing unavailable board identity.
 * Pass NULL for both identity and descriptor to report UNKNOWN board fields.
 * Firmware fields remain available independently of manufacturing identity.
 */
bool board_info_format_recovery(
    const board_identity_t *identity, const board_descriptor_t *descriptor,
    const firmware_metadata_t *firmware,
    const firmware_authentication_t *authentication,
    char output[BOARD_INFO_TEXT_CAPACITY]);
