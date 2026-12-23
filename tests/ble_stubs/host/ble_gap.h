#pragma once
#include <stdint.h>
#include <string.h>

#define BLE_ADDR_PUBLIC 0U
#define BLE_ADDR_RANDOM 1U
struct ble_gap_adv_params;
typedef struct {
    uint8_t type;
    uint8_t val[6];
} ble_addr_t;

static inline int ble_addr_cmp(const ble_addr_t *a, const ble_addr_t *b) {
    return a->type != b->type || memcmp(a->val, b->val, sizeof(a->val)) != 0;
}
