#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ff.h"
#include "platform/usb_device_service.h"

#define GENERATED_FILE_PATH_CAPACITY 32U

typedef struct {
    usb_crash_dump_state_t state;
    uint32_t size_bytes;
    esp_err_t check_error;
    esp_err_t copy_error;
    esp_err_t report_error;
} usb_crash_export_t;

/** Notify an optional storage progress callback during long FAT operations. */
static inline void report_storage_progress(usb_storage_progress_cb_t progress_cb,
                                           void *progress_arg) {
    if (progress_cb != NULL) {
        progress_cb(progress_arg);
    }
}

/* The service serializes these operations before exposing the volume to the host. */
/** Generate INFO.TXT for the selected board. */
esp_err_t usb_files_write_info(const char *base_path, BYTE pdrv,
                               usb_storage_progress_cb_t progress_cb, void *progress_arg);
/** Generate recovery INFO.TXT even if the stored identity cannot be read. */
esp_err_t usb_files_write_recovery_info(const char *base_path, BYTE pdrv,
                                        usb_storage_progress_cb_t progress_cb, void *progress_arg);
/** Write the embedded settings editor to the normal volume. */
esp_err_t usb_files_write_editor(const char *base_path, BYTE pdrv,
                                 usb_storage_progress_cb_t progress_cb, void *progress_arg);
/** Export the retained dump and report. The caller publishes diagnostics under its lock. */
usb_crash_export_t usb_files_export_crash(const char *base_path, BYTE pdrv,
                                          usb_storage_progress_cb_t progress_cb, void *progress_arg);
