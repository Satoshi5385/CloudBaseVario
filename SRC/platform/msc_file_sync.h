#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/** Copy one named file byte-for-byte between mounted FAT volumes. A missing
 * source removes the destination. The destination is replaced only after its
 * temporary copy has been synced and compared with the source. */
esp_err_t msc_file_sync(const char *source_dir, const char *destination_dir,
                        const char *name, size_t max_bytes, bool *changed);
