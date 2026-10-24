#include "app/app_resources.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "freertos/semphr.h"
#include "app/audio_sim_service.h"
#include "app/switch_check_service.h"

#define AUDIO_QUEUE_LENGTH ((UBaseType_t) 1U)
#define BUTTON_SOUND_QUEUE_LENGTH ((UBaseType_t) 1U)
#define DIAGNOSTIC_QUEUE_LENGTH ((UBaseType_t) 16U)
#define SNAPSHOT_MUTEX_WAIT_MS UINT32_C(5)

/* RTOS handles are allocated once during application startup. */
static QueueHandle_t audio_queue = NULL;
static QueueHandle_t button_sound_queue = NULL;
static QueueHandle_t diagnostic_queue = NULL;
static SemaphoreHandle_t vario_mutex = NULL;
static SemaphoreHandle_t gps_mutex = NULL;
static SemaphoreHandle_t system_mutex = NULL;
static SemaphoreHandle_t config_mutex = NULL;
static SemaphoreHandle_t debug_mutex = NULL;
static EventGroupHandle_t app_event_group = NULL;

/* Complete latest-value snapshots protected by their respective mutexes. */
static vario_result_t latest_vario;
static gps_snapshot_t latest_gps;
static bool latest_gps_fix_valid;
static imu_diagnostics_t latest_imu_diagnostics;
static system_snapshot_t latest_system;
static app_config_profiles_t latest_profiles;
static size_t active_profile_index = 0U;
static uint32_t config_revision = 0U;
static struct {
    float climb_rate_mps;
    float altitude_m;
    int64_t altitude_timestamp_us;
    int32_t pressure_pa_x100;
    bool pressure_override_valid;
    bool altitude_valid;
    bool active;
} debug_vario;

static void app_resources_release_partial(void) {
    if (audio_queue != NULL) {
        vQueueDelete(audio_queue);
        audio_queue = NULL;
    }
    if (button_sound_queue != NULL) {
        vQueueDelete(button_sound_queue);
        button_sound_queue = NULL;
    }
    if (diagnostic_queue != NULL) {
        vQueueDelete(diagnostic_queue);
        diagnostic_queue = NULL;
    }
    if (vario_mutex != NULL) {
        vSemaphoreDelete(vario_mutex);
        vario_mutex = NULL;
    }
    if (gps_mutex != NULL) {
        vSemaphoreDelete(gps_mutex);
        gps_mutex = NULL;
    }
    if (system_mutex != NULL) {
        vSemaphoreDelete(system_mutex);
        system_mutex = NULL;
    }
    if (config_mutex != NULL) {
        vSemaphoreDelete(config_mutex);
        config_mutex = NULL;
    }
    if (debug_mutex != NULL) {
        vSemaphoreDelete(debug_mutex);
        debug_mutex = NULL;
    }
    if (app_event_group != NULL) {
        vEventGroupDelete(app_event_group);
        app_event_group = NULL;
    }
}

esp_err_t app_resources_init(void) {
    app_audio_sim_init();
    app_switch_check_init();
    memset(&latest_vario, 0, sizeof(latest_vario));
    memset(&latest_gps, 0, sizeof(latest_gps));
    __atomic_store_n(&latest_gps_fix_valid, false, __ATOMIC_RELAXED);
    memset(&latest_imu_diagnostics, 0, sizeof(latest_imu_diagnostics));
    memset(&latest_system, 0, sizeof(latest_system));
    app_config_profiles_set_defaults(&latest_profiles);
    active_profile_index = 0U;
    config_revision = 0U;
    memset(&debug_vario, 0, sizeof(debug_vario));

    audio_queue = xQueueCreate(AUDIO_QUEUE_LENGTH, sizeof(vario_result_t));
    button_sound_queue = xQueueCreate(BUTTON_SOUND_QUEUE_LENGTH,
                                      sizeof(audio_notification_request_t));
    diagnostic_queue = xQueueCreate(DIAGNOSTIC_QUEUE_LENGTH, sizeof(diagnostic_event_t));
    vario_mutex = xSemaphoreCreateMutex();
    gps_mutex = xSemaphoreCreateMutex();
    system_mutex = xSemaphoreCreateMutex();
    config_mutex = xSemaphoreCreateMutex();
    debug_mutex = xSemaphoreCreateMutex();
    app_event_group = xEventGroupCreate();

    if (audio_queue == NULL || button_sound_queue == NULL || diagnostic_queue == NULL ||
        vario_mutex == NULL || gps_mutex == NULL || system_mutex == NULL ||
        debug_mutex == NULL || app_event_group == NULL) {
        app_resources_release_partial();
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

QueueHandle_t app_resources_audio_queue(void) {
    return audio_queue;
}

QueueHandle_t app_resources_button_sound_queue(void) {
    return button_sound_queue;
}

QueueHandle_t app_resources_diagnostic_queue(void) {
    return diagnostic_queue;
}

EventGroupHandle_t app_resources_event_group(void) {
    return app_event_group;
}

bool app_resources_publish_vario(const vario_result_t *result) {
    BaseType_t lock_result = pdFALSE;

    if (result == NULL || vario_mutex == NULL || audio_queue == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(vario_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    latest_vario = *result;
    (void) xSemaphoreGive(vario_mutex);

    (void) xQueueOverwrite(audio_queue, result);
    return true;
}

bool app_resources_copy_vario(vario_result_t *result) {
    BaseType_t lock_result = pdFALSE;

    if (result == NULL || vario_mutex == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(vario_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    *result = latest_vario;
    (void) xSemaphoreGive(vario_mutex);
    return true;
}

bool app_resources_publish_gps(const gps_snapshot_t *snapshot) {
    if (snapshot == NULL || gps_mutex == NULL ||
        xSemaphoreTake(gps_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    latest_gps = *snapshot;
    __atomic_store_n(&latest_gps_fix_valid,
                     snapshot->installed && snapshot->fix_valid,
                     __ATOMIC_RELEASE);
    (void) xSemaphoreGive(gps_mutex);
    return true;
}

bool app_resources_gps_fix_valid(void) {
    return __atomic_load_n(&latest_gps_fix_valid, __ATOMIC_ACQUIRE);
}

bool app_resources_copy_gps(gps_snapshot_t *snapshot) {
    if (snapshot == NULL || gps_mutex == NULL ||
        xSemaphoreTake(gps_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    *snapshot = latest_gps;
    (void) xSemaphoreGive(gps_mutex);
    return true;
}

bool app_resources_publish_imu_diagnostics(const imu_diagnostics_t *diagnostics) {
    BaseType_t lock_result = pdFALSE;

    if (diagnostics == NULL || vario_mutex == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(vario_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    latest_imu_diagnostics = *diagnostics;
    (void) xSemaphoreGive(vario_mutex);
    return true;
}

bool app_resources_copy_imu_diagnostics(imu_diagnostics_t *diagnostics) {
    BaseType_t lock_result = pdFALSE;

    if (diagnostics == NULL || vario_mutex == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(vario_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    *diagnostics = latest_imu_diagnostics;
    (void) xSemaphoreGive(vario_mutex);
    return true;
}

bool app_resources_publish_system(const system_snapshot_t *snapshot) {
    BaseType_t lock_result = pdFALSE;

    if (snapshot == NULL || system_mutex == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(system_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    latest_system = *snapshot;
    (void) xSemaphoreGive(system_mutex);
    return true;
}

bool app_resources_copy_system(system_snapshot_t *snapshot) {
    BaseType_t lock_result = pdFALSE;

    if (snapshot == NULL || system_mutex == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(system_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    *snapshot = latest_system;
    (void) xSemaphoreGive(system_mutex);
    return true;
}

bool app_resources_publish_config_for_profile(const app_config_t *config,
                                              uint8_t parameter_number) {
    BaseType_t lock_result = pdFALSE;
    size_t profile_index = 0U;

    if (config == NULL || config_mutex == NULL || !app_config_validate(config)) {
        return false;
    }

    lock_result = xSemaphoreTake(config_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    if (!app_config_profiles_find(&latest_profiles, parameter_number,
                                  &profile_index)) {
        (void) xSemaphoreGive(config_mutex);
        return false;
    }
    if (!app_config_profiles_set_config(&latest_profiles, profile_index,
                                        config)) {
        (void) xSemaphoreGive(config_mutex);
        return false;
    }
    if (profile_index == active_profile_index) {
        config_revision++;
    }
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_copy_active_config(app_config_t *config,
                                      uint8_t *parameter_number) {
    if (config == NULL || parameter_number == NULL || config_mutex == NULL ||
        xSemaphoreTake(config_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    if (!app_config_profiles_get_config(&latest_profiles,
                                        active_profile_index, config)) {
        (void) xSemaphoreGive(config_mutex);
        return false;
    }
    *parameter_number =
        latest_profiles.profiles[active_profile_index].parameter_number;
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_copy_config(app_config_t *config) {
    BaseType_t lock_result = pdFALSE;

    if (config == NULL || config_mutex == NULL) {
        return false;
    }

    lock_result = xSemaphoreTake(config_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS));
    if (lock_result != pdTRUE) {
        return false;
    }
    if (!app_config_profiles_get_config(&latest_profiles,
                                        active_profile_index, config)) {
        (void) xSemaphoreGive(config_mutex);
        return false;
    }
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_publish_config_profiles(
    const app_config_profiles_t *profiles, uint8_t requested_number,
    uint8_t *selected_number) {
    size_t selected_index = 0U;

    if (profiles == NULL || config_mutex == NULL ||
        !app_config_profiles_validate(profiles)) {
        return false;
    }
    if (xSemaphoreTake(config_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    latest_profiles = *profiles;
    app_config_profiles_sort(&latest_profiles);
    if (!app_config_profiles_find(&latest_profiles, requested_number,
                                  &selected_index)) {
        selected_index = 0U;
    }
    active_profile_index = selected_index;
    config_revision++;
    if (selected_number != NULL) {
        *selected_number =
            latest_profiles.profiles[active_profile_index].parameter_number;
    }
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_copy_config_profiles(app_config_profiles_t *profiles) {
    if (profiles == NULL || config_mutex == NULL ||
        xSemaphoreTake(config_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    *profiles = latest_profiles;
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_select_config(uint8_t parameter_number) {
    size_t index = 0U;
    if (config_mutex == NULL ||
        xSemaphoreTake(config_mutex, pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    bool found = app_config_profiles_find(&latest_profiles, parameter_number, &index);
    if (found && active_profile_index != index) {
        active_profile_index = index;
        config_revision++;
    }
    (void) xSemaphoreGive(config_mutex);
    return found;
}

bool app_resources_select_next_config(uint8_t *parameter_number,
                                      uint8_t *parameter_set_count) {
    if (config_mutex == NULL ||
        xSemaphoreTake(config_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    active_profile_index = app_config_profiles_next_index(
        &latest_profiles, active_profile_index);
    config_revision++;
    if (parameter_number != NULL) {
        *parameter_number =
            latest_profiles.profiles[active_profile_index].parameter_number;
    }
    if (parameter_set_count != NULL) {
        *parameter_set_count = (uint8_t) latest_profiles.count;
    }
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_copy_config_with_revision(app_config_t *config,
                                             uint32_t *revision) {
    if (config == NULL || revision == NULL || config_mutex == NULL ||
        xSemaphoreTake(config_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    if (!app_config_profiles_get_config(&latest_profiles,
                                        active_profile_index, config)) {
        (void) xSemaphoreGive(config_mutex);
        return false;
    }
    *revision = config_revision;
    (void) xSemaphoreGive(config_mutex);
    return true;
}

bool app_resources_set_debug_vario(float climb_rate_mps,
                                   bool pressure_override_valid,
                                   int32_t pressure_pa_x100) {
    if (debug_mutex == NULL || !isfinite(climb_rate_mps) ||
        climb_rate_mps < -50.0f || climb_rate_mps > 50.0f ||
        (pressure_override_valid &&
         (pressure_pa_x100 < INT32_C(3000000) ||
          pressure_pa_x100 > INT32_C(12500000)))) {
        return false;
    }
    if (xSemaphoreTake(debug_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    if (!debug_vario.active) {
        debug_vario.altitude_m = 0.0f;
        debug_vario.altitude_timestamp_us = 0;
        debug_vario.altitude_valid = false;
    }
    debug_vario.climb_rate_mps = climb_rate_mps;
    debug_vario.pressure_pa_x100 = pressure_pa_x100;
    debug_vario.pressure_override_valid = pressure_override_valid;
    debug_vario.active = true;
    (void) xSemaphoreGive(debug_mutex);
    return true;
}

void app_resources_clear_debug_vario(void) {
    if (debug_mutex == NULL ||
        xSemaphoreTake(debug_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return;
    }
    memset(&debug_vario, 0, sizeof(debug_vario));
    (void) xSemaphoreGive(debug_mutex);
}

bool app_resources_apply_debug_vario(vario_result_t *result,
                                     int64_t current_time_us) {
    bool active = false;

    if (result == NULL || current_time_us <= 0 || debug_mutex == NULL ||
        xSemaphoreTake(debug_mutex,
                       pdMS_TO_TICKS(SNAPSHOT_MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    active = debug_vario.active;
    if (active) {
        if (!debug_vario.altitude_valid) {
            debug_vario.altitude_m = 0.0f;
            if (result->estimate_valid && isfinite(result->altitude_m)) {
                debug_vario.altitude_m = result->altitude_m;
            }
            debug_vario.altitude_timestamp_us = current_time_us;
            debug_vario.altitude_valid = true;
        } else if (current_time_us > debug_vario.altitude_timestamp_us) {
            double elapsed_seconds =
                (double) (current_time_us -
                          debug_vario.altitude_timestamp_us) /
                1000000.0;
            double altitude_m =
                (double) debug_vario.altitude_m +
                (double) debug_vario.climb_rate_mps * elapsed_seconds;

            if (isfinite(altitude_m) &&
                altitude_m >= -(double) FLT_MAX &&
                altitude_m <= (double) FLT_MAX) {
                debug_vario.altitude_m = (float) altitude_m;
            }
            debug_vario.altitude_timestamp_us = current_time_us;
        }
        result->timestamp_us = current_time_us;
        result->altitude_m = debug_vario.altitude_m;
        result->climb_rate_mps = debug_vario.climb_rate_mps;
        result->climb_rate_valid = true;
        result->estimate_valid = true;
        result->debug_input_active = true;
        if (debug_vario.pressure_override_valid) {
            result->pressure_pa_x100 = debug_vario.pressure_pa_x100;
            result->pressure_valid = true;
        }
    } else {
        result->debug_input_active = false;
    }
    (void) xSemaphoreGive(debug_mutex);
    return active;
}

bool app_resources_post_diagnostic(const diagnostic_event_t *event) {
    BaseType_t queue_result = pdFALSE;

    if (event == NULL || diagnostic_queue == NULL) {
        return false;
    }

    queue_result = xQueueSend(diagnostic_queue, event, 0U);
    return queue_result == pdTRUE;
}
