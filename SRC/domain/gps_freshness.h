#pragma once

#include <stdint.h>

/** Allow three configured reporting intervals, with a three-second minimum. */
static inline int64_t gps_stale_timeout_us(uint32_t interval_ms) {
    int64_t timeout_us = (int64_t) interval_ms * INT64_C(3000);

    if (timeout_us < INT64_C(3000000)) {
        return INT64_C(3000000);
    }
    return timeout_us;
}
