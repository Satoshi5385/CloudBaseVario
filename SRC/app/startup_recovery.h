#pragma once

#include "platform/usb_device_service.h"

/** Serve recovery MSC until a clean empty eject permits normal startup. */
void startup_recovery_run(usb_storage_progress_cb_t progress_cb);
