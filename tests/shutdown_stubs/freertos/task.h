#pragma once
#include "freertos/FreeRTOS.h"
typedef StaticTask_t *TaskHandle_t;
TaskHandle_t xTaskCreateStaticPinnedToCore(void (*fn)(void *), const char *, unsigned,
    void *, unsigned, StackType_t *, StaticTask_t *, int);
void vTaskDelete(TaskHandle_t);
