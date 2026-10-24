#pragma once
#include <stdint.h>
typedef int StaticSemaphore_t;
typedef int *SemaphoreHandle_t;
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buffer) { return buffer; }
static inline int xSemaphoreTake(SemaphoreHandle_t handle, uint32_t ticks) { (void)handle; (void)ticks; return pdTRUE; }
static inline int xSemaphoreGive(SemaphoreHandle_t handle) { (void)handle; return pdTRUE; }
