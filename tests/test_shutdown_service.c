#include <assert.h>
#include <stdio.h>
#include "app/worker_internal.h"
#include "app/app_resources.h"
#include "app/app_tasks.h"
#include "domain/shutdown_policy.h"
#include "freertos/semphr.h"
#include "platform/app_power.h"
#include "platform/ble_vario.h"
#include "platform/board.h"
#include "platform/sd_card_storage.h"
#include "platform/usb_device_service.h"

typedef enum {
    NORMAL, NO_ACK, LATE_ACK, SOUND_HANG, USB_ERROR, SD_ERROR,
    IO_STALL, USB_STALL, SLEEP_BLOCKED, NO_TASK, POWER_ERROR, HOLD_ERROR
} scenario_t;

static scenario_t scenario;
static int64_t now, release_at;
static EventBits_t events;
static bool published, gated, sound, slept, stopped;
static unsigned feeds, usb_calls, sd_calls, releases;
static void (*delayed_task)(void *);
static const int64_t start = 1234567;
static const int64_t limit = 15000000;

int64_t esp_timer_get_time(void) { return now; }
EventGroupHandle_t app_resources_event_group(void) { return &events; }
EventBits_t app_tasks_active_ack_mask(void) {
    return APP_EVENT_AUDIO_ACK | APP_EVENT_SENSOR_ACK | APP_EVENT_SYSTEM_ACK;
}
bool app_resources_publish_system(const system_snapshot_t *snapshot) {
    assert(snapshot->power_off_requested && snapshot->timestamp_us == start);
    published = true;
    return true;
}
void watchdog_service_mark_stage(watchdog_stage_t stage) {
    assert(stage == WATCHDOG_STAGE_SHUTTING_DOWN);
}
void feed_critical_watchdog(watchdog_actor_t actor, bool registered) {
    assert(registered && actor == WATCHDOG_ACTOR_SYSTEM);
    ++feeds;
}
void board_set_status_leds(bool green, bool yellow) { assert(!green && !yellow); }
void board_set_safe_indicators(void) { assert(gated); }
void ble_vario_gate_tx(void) { gated = true; }

EventBits_t xEventGroupClearBits(EventGroupHandle_t group, EventBits_t mask) {
    *group &= ~mask;
    return *group;
}
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t mask) {
    if (mask & APP_EVENT_STOP_REQUEST) assert(published);
    if (mask & APP_EVENT_SHUTDOWN_SOUND_REQUEST) {
        assert(gated && (*group & APP_EVENT_AUDIO_QUIESCED));
        sound = true;
    }
    if (mask & APP_EVENT_SHUTDOWN_SOUND_ABORT) *group |= APP_EVENT_AUDIO_ACK;
    *group |= mask;
    return *group;
}
EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t mask,
                                int clear, int all, uint32_t ms) {
    assert(!clear && all && ms > 0 && ms <= 250);
    assert(*group & APP_EVENT_STOP_REQUEST);
    if ((*group & mask) == mask) return *group;
    if (scenario == NO_ACK || (scenario == SOUND_HANG && sound)) {
        now += ms * 1000;
    } else if (scenario == LATE_ACK && now < start + limit - 380000) {
        int64_t left = start + limit - 380000 - now;
        now += left < ms * 1000 ? left : ms * 1000;
        if (now == start + limit - 380000) *group |= mask;
    } else {
        *group |= mask;
        if (scenario == SLEEP_BLOCKED) *group |= APP_EVENT_SAFE_SLEEP_BLOCKED;
    }
    return *group;
}

SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage) {
    *storage = 0;
    return storage;
}
int xSemaphoreGive(SemaphoreHandle_t done) { *done = 1; return pdTRUE; }
int xSemaphoreTake(SemaphoreHandle_t done, uint32_t ms) {
    assert(ms > 0 && ms <= 250);
    if (*done) return pdTRUE;
    now += ms * 1000;
    return pdFALSE;
}
TaskHandle_t xTaskCreateStaticPinnedToCore(void (*fn)(void *), const char *name,
        unsigned size, void *arg, unsigned priority, StackType_t *stack,
        StaticTask_t *task, int core) {
    assert(name && size && priority && stack && core == 0);
    if (scenario == NO_TASK) return NULL;
    if (scenario == IO_STALL) delayed_task = fn;
    else fn(arg);
    return task;
}
void vTaskDelete(TaskHandle_t task) { assert(!task); }
esp_err_t usb_device_stop_before(int64_t deadline) {
    assert(deadline == start + limit && !sd_calls);
    ++usb_calls;
    if (scenario == USB_STALL) now = deadline;
    return scenario == USB_ERROR || now >= deadline ? ESP_FAIL : ESP_OK;
}
esp_err_t sd_card_storage_deinit(void) {
    assert(usb_calls == 1 && now < start + limit);
    ++sd_calls;
    return scenario == SD_ERROR ? ESP_FAIL : ESP_OK;
}
esp_err_t board_set_power_hold(bool enabled) {
    assert(!enabled && releases++ == 0);
    release_at = now;
    return scenario == HOLD_ERROR ? ESP_FAIL : ESP_OK;
}
esp_err_t app_power_prepare_safe_stop(void) {
    assert(releases == 1 && sd_calls == 1 && usb_calls == 1);
    return scenario == POWER_ERROR ? ESP_FAIL : ESP_OK;
}
void enter_runtime_safe_stop(bool enabled) {
    assert(events & APP_EVENT_SYSTEM_ACK);
    slept = enabled;
    stopped = true;
}
static void exercise(scenario_t test) {
    system_snapshot_t snapshot = {0};
    scenario = test;
    now = start;
    events = 0;
    published = gated = sound = slept = stopped = false;
    feeds = usb_calls = sd_calls = releases = 0;
    delayed_task = NULL;
    request_power_off(&snapshot);
    assert(stopped && releases == 1 && release_at <= start + limit);
    assert(slept == (test == NORMAL || test == LATE_ACK));
    assert(sound == (test != NO_ACK && test != LATE_ACK));
    if (test == NO_ACK || test == SOUND_HANG || test == IO_STALL) {
        assert(release_at == start + limit && feeds >= 60 && !usb_calls && !sd_calls);
    }
    if (test == NO_ACK || test == SOUND_HANG || test == LATE_ACK)
        assert(events & APP_EVENT_SHUTDOWN_SOUND_ABORT);
    if (test == USB_ERROR || test == SD_ERROR || test == SLEEP_BLOCKED)
        assert(usb_calls && sd_calls);
    if (test == USB_STALL) assert(release_at == start + limit && usb_calls && !sd_calls);
    if (test == IO_STALL) {
        assert(delayed_task);
        delayed_task(NULL);
        assert(!usb_calls && !sd_calls && releases == 1 && !slept);
    }
}
int main(void) {
    for (int i = NORMAL; i <= HOLD_ERROR; ++i) exercise((scenario_t)i);
    puts("shutdown service tests passed");
    return 0;
}
