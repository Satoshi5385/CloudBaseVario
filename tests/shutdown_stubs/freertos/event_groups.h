#pragma once
#include "freertos/FreeRTOS.h"
typedef uint32_t EventBits_t;
typedef EventBits_t *EventGroupHandle_t;
EventBits_t xEventGroupWaitBits(EventGroupHandle_t, EventBits_t, int, int, uint32_t);
EventBits_t xEventGroupClearBits(EventGroupHandle_t, EventBits_t);
EventBits_t xEventGroupSetBits(EventGroupHandle_t, EventBits_t);
#define xEventGroupGetBits(group) (*(group))
