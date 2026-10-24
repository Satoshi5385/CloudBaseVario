#include "app/audio_sim_service.h"

#include "app/app_events.h"
#include "app/app_resources.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "platform/usb_device_service.h"

/* Session mutations are serialized; no I/O or allocation occurs under the mutex.
 * Only audio_task supplies the audio engine history to the controller.
 */
static audio_simulation_t simulation;
static StaticSemaphore_t simulation_mutex_buffer;
static SemaphoreHandle_t simulation_mutex = NULL;
static uint32_t connection_generation;

static audio_sim_end_t inhibition(void) {
    EventGroupHandle_t group = app_resources_event_group();
    EventBits_t bits = 0U;

    if (group == NULL) {
        return AUDIO_SIM_END_STARTUP;
    }
    bits = xEventGroupGetBits(group);
    if ((bits & APP_EVENT_STOP_REQUEST) != 0U) {
        return AUDIO_SIM_END_SHUTDOWN;
    }
    if ((bits & APP_EVENT_FATAL_STATE) != 0U) {
        return AUDIO_SIM_END_FATAL;
    }
    if ((bits & APP_EVENT_STORAGE_MODE_REQUEST) != 0U) {
        return AUDIO_SIM_END_STORAGE;
    }
    if ((bits & APP_EVENT_BMP581_STARTUP_COMPLETE) == 0U ||
        (bits & (APP_EVENT_IMU_CALIBRATING | APP_EVENT_IMU_ACCEL_CALIBRATION_REQUIRED)) != 0U) {
        return AUDIO_SIM_END_STARTUP;
    }
    return AUDIO_SIM_END_NONE;
}

/* Precondition: initialization has completed and the mutex is held. */
static void check_session(void) {
    uint32_t generation = usb_device_cdc_generation();

    if (generation != connection_generation) {
        audio_simulation_end(&simulation, AUDIO_SIM_END_DISCONNECTED);
        connection_generation = generation;
    }
    audio_simulation_check(&simulation, esp_timer_get_time(), usb_device_cdc_connected(),
                           inhibition());
}

void app_audio_sim_init(void) {
    audio_simulation_init(&simulation);
    connection_generation = usb_device_cdc_generation();
    simulation_mutex = xSemaphoreCreateMutexStatic(&simulation_mutex_buffer);
}

void app_audio_sim_end(audio_sim_end_t reason) {
    if (simulation_mutex != NULL && xSemaphoreTake(simulation_mutex, portMAX_DELAY) == pdTRUE) {
        audio_simulation_end(&simulation, reason);
        (void) xSemaphoreGive(simulation_mutex);
    }
}

bool app_audio_sim_active(void) {
    bool active = false;

    if (simulation_mutex != NULL && xSemaphoreTake(simulation_mutex, portMAX_DELAY) == pdTRUE) {
        check_session();
        active = simulation.active;
        (void) xSemaphoreGive(simulation_mutex);
    }
    return active;
}

void app_audio_sim_request(char *line, char *reply, size_t reply_size) {
    if (line == NULL || reply == NULL || reply_size == 0U) {
        return;
    }
    reply[0] = '\0';
    if (simulation_mutex != NULL && xSemaphoreTake(simulation_mutex, portMAX_DELAY) == pdTRUE) {
        check_session();
        audio_simulation_request(&simulation, line, esp_timer_get_time(),
                                 usb_device_cdc_connected(), inhibition(), reply, reply_size);
        (void) xSemaphoreGive(simulation_mutex);
    }
}

bool app_audio_sim_render(vario_audio_state_t *state, vario_audio_command_t *command) {
    bool active = false;

    if (state == NULL || command == NULL) {
        return false;
    }
    if (simulation_mutex != NULL && xSemaphoreTake(simulation_mutex, portMAX_DELAY) == pdTRUE) {
        check_session();
        active = audio_simulation_render(&simulation, state, esp_timer_get_time(), command);
        (void) xSemaphoreGive(simulation_mutex);
    }
    return active;
}

void app_audio_sim_status(char *text, size_t text_size) {
    if (text == NULL || text_size == 0U) {
        return;
    }
    text[0] = '\0';
    if (simulation_mutex != NULL && xSemaphoreTake(simulation_mutex, portMAX_DELAY) == pdTRUE) {
        check_session();
        audio_simulation_status(&simulation, text, text_size);
        (void) xSemaphoreGive(simulation_mutex);
    }
}
