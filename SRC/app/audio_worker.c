#include "app/worker_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "app/app_resources.h"
#include "app/audio_sim_service.h"
#include "domain/vario_audio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "platform/audio_output.h"

#define AUDIO_EVALUATION_PERIOD_MS UINT32_C(10)
#define SYSTEM_SOUND_LOW_HZ UINT32_C(700)
#define SYSTEM_SOUND_HIGH_HZ UINT32_C(1200)
#define BUTTON_SOUND_HZ UINT32_C(1000)
#define BUTTON_SOUND_MS UINT32_C(80)
#define BUTTON_SOUND_SILENCE_MS UINT32_C(80)
#define SINK_ENABLED_SOUND_MS UINT32_C(300)
#define SYSTEM_SOUND_DUTY_PERCENT UINT32_C(50)

static const char *TAG = "app_tasks";

typedef struct {
    uint32_t frequency_hz;
    uint32_t duration_ms;
} system_sound_step_t;

typedef enum {
    SYSTEM_SOUND_COMPLETE = 0,
    SYSTEM_SOUND_ABORTED,
    SYSTEM_SOUND_OUTPUT_ERROR,
} system_sound_result_t;

static const system_sound_step_t startup_sound_steps[] = {
    {SYSTEM_SOUND_LOW_HZ, SYSTEM_SOUND_LOW_MS},
    {0U, SYSTEM_SOUND_SILENCE_MS},
    {SYSTEM_SOUND_HIGH_HZ, SYSTEM_SOUND_HIGH_MS},
};

static const system_sound_step_t shutdown_sound_steps[] = {
    {SYSTEM_SOUND_HIGH_HZ, SYSTEM_SOUND_HIGH_MS},
    {0U, SYSTEM_SOUND_SILENCE_MS},
    {SYSTEM_SOUND_LOW_HZ, SYSTEM_SOUND_LOW_MS},
};

static const system_sound_step_t button_sound_steps[] = {
    {BUTTON_SOUND_HZ, BUTTON_SOUND_MS},
};

static const system_sound_step_t volume_muted_sound_steps[] = {
    {SYSTEM_SOUND_LOW_HZ, BUTTON_SOUND_MS},
};

static void apply_audio_overrides(app_config_t *config,
                                  const system_snapshot_t *system) {
    if (config == NULL || system == NULL) {
        return;
    }
    if (system->volume_override_active) {
        if (system->volume_level == AUDIO_VOLUME_MUTE) {
            config->audio_enabled = false;
        } else {
            config->audio_enabled = true;
            config->audio_amp_mode =
                (uint32_t) system->volume_level + UINT32_C(1);
        }
    }
    if (system->sink_override_active) {
        config->sink_enabled = system->sink_enabled_override;
    }
}

static bool system_sound_abort_requested(EventBits_t abort_mask) {
    EventGroupHandle_t event_group = app_resources_event_group();
    EventBits_t bits = 0U;

    if (event_group != NULL) {
        bits = xEventGroupGetBits(event_group);
    }

    if ((abort_mask & APP_EVENT_STOP_REQUEST) != 0U && app_audio_sim_active()) {
        return true;
    }
    return (bits & abort_mask) != 0U;
}

static bool system_sound_delay(uint32_t duration_ms,
                               EventBits_t abort_mask,
                               bool watchdog_registered) {
    uint32_t elapsed_ms = 0U;

    while (elapsed_ms < duration_ms) {
        uint32_t delay_ms = duration_ms - elapsed_ms;

        if (delay_ms > AUDIO_EVALUATION_PERIOD_MS) {
            delay_ms = AUDIO_EVALUATION_PERIOD_MS;
        }

        if (system_sound_abort_requested(abort_mask)) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        elapsed_ms += delay_ms;
        feed_critical_watchdog(WATCHDOG_ACTOR_AUDIO,
                               watchdog_registered);
    }
    return true;
}

static uint32_t system_sound_amplifier_mode(audio_volume_level_t volume_level) {
    switch (volume_level) {
    case AUDIO_VOLUME_MUTE:
        return (uint32_t) AUDIO_VOLUME_SMALL + UINT32_C(1);
    case AUDIO_VOLUME_SMALL:
    case AUDIO_VOLUME_MEDIUM:
    case AUDIO_VOLUME_LARGE:
        return (uint32_t) volume_level + UINT32_C(1);
    default:
        return 0U;
    }
}

static system_sound_result_t play_system_sound(
    const system_sound_step_t *steps, size_t step_count,
    EventBits_t abort_mask, bool watchdog_registered,
    audio_volume_level_t volume_level, esp_err_t *output_error) {
    uint32_t amplifier_mode = system_sound_amplifier_mode(volume_level);
    system_sound_result_t result = SYSTEM_SOUND_COMPLETE;

    audio_output_shutdown();
    if (output_error != NULL) {
        *output_error = ESP_OK;
    }
    if (amplifier_mode == 0U) {
        return result;
    }
    for (size_t index = 0U; index < step_count; index++) {
        if (system_sound_abort_requested(abort_mask)) {
            result = SYSTEM_SOUND_ABORTED;
            break;
        }
        if (steps[index].frequency_hz == 0U) {
            audio_output_shutdown();
        } else {
            esp_err_t ret = audio_output_apply(
                steps[index].frequency_hz, SYSTEM_SOUND_DUTY_PERCENT,
                amplifier_mode);

            if (ret != ESP_OK) {
                if (output_error != NULL) {
                    *output_error = ret;
                }
                ESP_LOGW(TAG,
                         "system sound step %u could not start: %s",
                         (unsigned int) index, esp_err_to_name(ret));
                post_runtime_diagnostic(
                    DIAGNOSTIC_EVENT_PERIPHERAL_FAILURE, ret);
                result = SYSTEM_SOUND_OUTPUT_ERROR;
                break;
            }
        }
        if (!system_sound_delay(steps[index].duration_ms, abort_mask,
                                watchdog_registered)) {
            result = SYSTEM_SOUND_ABORTED;
            break;
        }
        audio_output_shutdown();
    }
    audio_output_shutdown();
    return result;
}

esp_err_t app_workers_play_startup_sound(
    audio_volume_level_t volume_level) {
    esp_err_t output_error = ESP_OK;
    system_sound_result_t result = play_system_sound(
        startup_sound_steps,
        sizeof(startup_sound_steps) / sizeof(startup_sound_steps[0]),
        0U, false, volume_level, &output_error);

    if (result == SYSTEM_SOUND_OUTPUT_ERROR) {
        if (output_error == ESP_OK) {
            return ESP_FAIL;
        }
        return output_error;
    }
    if (result == SYSTEM_SOUND_COMPLETE) {
        return ESP_OK;
    }
    return ESP_ERR_INVALID_STATE;
}

static void play_latest_button_notification(
    QueueHandle_t queue, audio_notification_request_t request,
    bool watchdog_registered) {
    uint8_t completed = 0U;

    while (completed < request.repeat_count) {
        audio_notification_request_t newer = {0};
        system_sound_step_t sink_sound_step = {request.frequency_hz, BUTTON_SOUND_MS};
        const system_sound_step_t *steps = button_sound_steps;
        size_t step_count =
            sizeof(button_sound_steps) / sizeof(button_sound_steps[0]);

        if (request.kind == AUDIO_NOTIFICATION_SINK_ENABLED ||
            request.kind == AUDIO_NOTIFICATION_SINK_DISABLED) {
            if (request.kind == AUDIO_NOTIFICATION_SINK_ENABLED) {
                sink_sound_step.duration_ms = SINK_ENABLED_SOUND_MS;
            }
            steps = &sink_sound_step;
            step_count = 1U;
        } else if (request.kind == AUDIO_NOTIFICATION_VOLUME_MUTED) {
            steps = volume_muted_sound_steps;
            step_count = sizeof(volume_muted_sound_steps) /
                         sizeof(volume_muted_sound_steps[0]);
        }

        if (play_system_sound(
                steps, step_count,
                APP_EVENT_STOP_REQUEST | APP_EVENT_FATAL_STATE,
                watchdog_registered,
                request.volume_level, NULL) !=
            SYSTEM_SOUND_COMPLETE) {
            break;
        }
        completed++;
        if (xQueueReceive(queue, &newer, 0U) == pdTRUE) {
            request = newer;
            completed = 0U;
            continue;
        }
        if (completed < request.repeat_count &&
            !system_sound_delay(BUTTON_SOUND_SILENCE_MS,
                                APP_EVENT_STOP_REQUEST |
                                    APP_EVENT_FATAL_STATE,
                                watchdog_registered)) {
            break;
        }
        if (xQueueReceive(queue, &newer, 0U) == pdTRUE) {
            request = newer;
            completed = 0U;
        }
    }
    audio_output_shutdown();
}

void app_audio_worker_task(void *context) {
    QueueHandle_t queue = app_resources_audio_queue();
    QueueHandle_t button_sound_queue = app_resources_button_sound_queue();
    vario_result_t result = {0};
    system_snapshot_t system = {0};
    app_config_t config = {0};
    static vario_audio_state_t audio_state;
    vario_audio_command_t command = {0};
    uint32_t config_revision = 0U;
    uint32_t previous_config_revision = 0U;
    bool config_revision_valid = false;
    bool watchdog_registered = false;
    bool storage_quiesced = false;
    bool simulation_was_active = false;

    (void) context;
    ESP_LOGI(TAG, "audio_task started on core %d", xPortGetCoreID());
    audio_output_shutdown();
    app_config_set_defaults(&config);
    vario_audio_reset(&audio_state);
    watchdog_registered = register_critical_watchdog(
        WATCHDOG_ACTOR_AUDIO, "audio_task");

    for (;;) {
        if (app_stop_requested()) {
            EventGroupHandle_t event_group = app_resources_event_group();
            system_sound_result_t sound_result = SYSTEM_SOUND_ABORTED;

            app_audio_sim_end(AUDIO_SIM_END_SHUTDOWN);
            audio_output_shutdown();
            if (event_group != NULL) {
                (void) xEventGroupSetBits(
                    event_group,
                    APP_EVENT_AUDIO_QUIESCED);
            }
            for (;;) {
                EventBits_t bits = APP_EVENT_SHUTDOWN_SOUND_ABORT;

                if (event_group != NULL) {
                    bits = xEventGroupGetBits(event_group);
                }

                if ((bits & APP_EVENT_SHUTDOWN_SOUND_ABORT) != 0U) {
                    break;
                }
                if ((bits & APP_EVENT_SHUTDOWN_SOUND_REQUEST) != 0U) {
                    (void) app_resources_copy_system(&system);
                    sound_result = play_system_sound(
                        shutdown_sound_steps,
                        sizeof(shutdown_sound_steps) /
                            sizeof(shutdown_sound_steps[0]),
                        APP_EVENT_SHUTDOWN_SOUND_ABORT,
                        watchdog_registered,
                        selected_volume_level(&system), NULL);
                    break;
                }
                feed_critical_watchdog(WATCHDOG_ACTOR_AUDIO,
                                       watchdog_registered);
                vTaskDelay(pdMS_TO_TICKS(AUDIO_EVALUATION_PERIOD_MS));
            }
            audio_output_shutdown();
            if (sound_result != SYSTEM_SOUND_ABORTED &&
                event_group != NULL) {
                (void) xEventGroupSetBits(event_group,
                                          APP_EVENT_SHUTDOWN_SOUND_DONE);
            }
            unregister_critical_watchdog(WATCHDOG_ACTOR_AUDIO,
                                         &watchdog_registered);
            acknowledge_and_delete(APP_EVENT_AUDIO_ACK);
            return;
        }
        if (app_fatal_state()) {
            app_audio_sim_end(AUDIO_SIM_END_FATAL);
            audio_output_shutdown();
            unregister_critical_watchdog(WATCHDOG_ACTOR_AUDIO,
                                         &watchdog_registered);
            vTaskDelay(pdMS_TO_TICKS(AUDIO_EVALUATION_PERIOD_MS));
            continue;
        }
        {
            EventGroupHandle_t event_group = app_resources_event_group();
            bool storage_requested =
                event_group != NULL &&
                (xEventGroupGetBits(event_group) &
                 APP_EVENT_STORAGE_MODE_REQUEST) != 0U;

            if (storage_requested) {
                app_audio_sim_end(AUDIO_SIM_END_STORAGE);
                audio_output_shutdown();
                if (!storage_quiesced) {
                    vario_audio_reset(&audio_state);
                    if (queue != NULL) {
                        (void) xQueueReset(queue);
                    }
                    if (button_sound_queue != NULL) {
                        (void) xQueueReset(button_sound_queue);
                    }
                    (void) xEventGroupSetBits(event_group,
                                              APP_EVENT_AUDIO_QUIESCED);
                    storage_quiesced = true;
                }
                feed_critical_watchdog(WATCHDOG_ACTOR_AUDIO,
                                       watchdog_registered);
                vTaskDelay(pdMS_TO_TICKS(AUDIO_EVALUATION_PERIOD_MS));
                continue;
            }
            if (storage_quiesced) {
                (void) xEventGroupClearBits(event_group,
                                            APP_EVENT_AUDIO_QUIESCED);
                vario_audio_reset(&audio_state);
                storage_quiesced = false;
            }
        }
        if (app_audio_sim_active()) {
            if (!simulation_was_active) {
                audio_output_shutdown();
                vario_audio_reset(&audio_state);
                if (button_sound_queue != NULL) {
                    (void) xQueueReset(button_sound_queue);
                }
            }
            if (app_audio_sim_render(&audio_state, &command)) {
                simulation_was_active = true;
                if (!command.sounding) {
                    audio_output_shutdown();
                } else if (audio_output_apply(command.frequency_hz, command.duty_percent,
                                              command.amplifier_mode) != ESP_OK) {
                    audio_output_shutdown();
                    app_audio_sim_end(AUDIO_SIM_END_OUTPUT_ERROR);
                }
                feed_critical_watchdog(WATCHDOG_ACTOR_AUDIO, watchdog_registered);
                vTaskDelay(pdMS_TO_TICKS(AUDIO_EVALUATION_PERIOD_MS));
                continue;
            }
        }
        if (simulation_was_active) {
            audio_output_shutdown();
            vario_audio_reset(&audio_state);
            config_revision_valid = false;
            simulation_was_active = false;
            (void) app_resources_copy_vario(&result);
        }
        if (button_sound_queue != NULL) {
            audio_notification_request_t notification = {0};

            if (xQueueReceive(button_sound_queue, &notification, 0U) ==
                pdTRUE) {
                play_latest_button_notification(
                    button_sound_queue, notification,
                    watchdog_registered);
                vario_audio_reset(&audio_state);
                continue;
            }
        }

        if (queue != NULL) {
            (void) xQueueReceive(queue, &result, pdMS_TO_TICKS(AUDIO_EVALUATION_PERIOD_MS));
        } else {
            vTaskDelay(pdMS_TO_TICKS(AUDIO_EVALUATION_PERIOD_MS));
        }
        (void) app_resources_apply_debug_vario(&result,
                                               esp_timer_get_time());
        if (app_resources_copy_config_with_revision(&config,
                                                    &config_revision)) {
            if (config_revision_valid &&
                config_revision != previous_config_revision) {
                vario_audio_reset(&audio_state);
            }
            previous_config_revision = config_revision;
            config_revision_valid = true;
        }
        if (app_resources_copy_system(&system)) {
            apply_audio_overrides(&config, &system);
        }
        vario_audio_step(
            &audio_state, &config, &result, esp_timer_get_time(),
            system.motion_state == FLIGHT_STATE_STATIONARY, &command);
        if (command.sounding) {
            if (audio_output_apply(command.frequency_hz, command.duty_percent,
                                   command.amplifier_mode) != ESP_OK) {
                audio_output_shutdown();
            }
        } else {
            audio_output_shutdown();
        }
        feed_critical_watchdog(WATCHDOG_ACTOR_AUDIO,
                               watchdog_registered);
    }
}
