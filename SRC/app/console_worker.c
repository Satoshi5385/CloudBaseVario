#include "app/worker_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "app/app_resources.h"
#include "app/app_tasks.h"
#include "app/audio_sim_service.h"
#include "app/console_diagnostics.h"
#include "app/switch_check_service.h"
#include "domain/console_line_reader.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "platform/app_power.h"
#include "platform/ble_vario.h"
#include "platform/firmware_update.h"
#include "platform/usb_device_service.h"

#define SERIAL_MONITOR_PERIOD_US INT64_C(100000)
#define GPS_MONITOR_HEARTBEAT_US INT64_C(1000000)
#define CONSOLE_CONNECTED_POLL_MS UINT32_C(10)
#define CONSOLE_DISCONNECTED_POLL_MS UINT32_C(250)
#define USB_VBUS_STABLE_MS UINT32_C(30)
#define USB_LIFECYCLE_DRAIN_RETRY_MS UINT32_C(50)
#define USB_LIFECYCLE_ERROR_RETRY_MS UINT32_C(1000)
#define NORMAL_OTA_TASK_STACK_BYTES UINT32_C(8192)
#define NORMAL_OTA_QUIESCE_TIMEOUT_MS UINT32_C(1000)

static const char *TAG = "app_tasks";

static uint32_t serial_monitor_drop_count = 0U;
static app_config_profiles_t console_profile_snapshot;

bool console_writef(const char *format, ...) {
    char output[2048] = {0};
    va_list arguments;
    int written = 0;

    va_start(arguments, format);
    written = vsnprintf(output, sizeof(output), format, arguments);
    va_end(arguments);
    if (written > 0 && (size_t) written < sizeof(output)) {
        return usb_device_write(output);
    }
    return false;
}

static void console_print_parameter(const app_config_t *config, size_t index) {
    app_parameter_info_t info = {0};
    char value[48] = {0};

    if (app_config_parameter_info(index, &info) &&
        app_config_format_value(config, index, value, sizeof(value))) {
        console_writef("%s=%s\r\n", info.name, value);
    }
}

static bool console_write_monitor_line(void) {
    app_config_t config = {0};
    vario_result_t vario = {0};
    imu_diagnostics_t imu = {0};
    system_snapshot_t system = {0};
    ble_vario_lk8ex1_fields_t ble_fields = {0};
    int64_t now_us = esp_timer_get_time();

    if (!app_resources_copy_vario(&vario) ||
        !app_resources_copy_imu_diagnostics(&imu) ||
        !app_resources_copy_system(&system) ||
        !app_resources_copy_config(&config)) {
        return false;
    }
    (void) app_resources_apply_debug_vario(&vario, now_us);
    if (!ble_vario_format_lk8ex1_fields(
            &vario, &system, config.bluetooth_battery_mode, &ble_fields)) {
        return false;
    }

    return console_writef(
        "BARO seq=%" PRIu32 " timestamp_us=%" PRId64
        " online=%d pressure_valid=%d raw_temp=%" PRId32
        " raw_pressure=%" PRIu32 " temp_c=%.2f pressure_pa=%.2f"
        " altitude_m=%.2f climb_mps=%.3f climb_valid=%d"
        " estimate_valid=%d i2c_errors=%" PRIu32
        " overruns=%" PRIu32 " ble_pressure_pa=%s"
        " ble_altitude_m=%s ble_vario_cm_s=%s"
        " ble_temperature_c=%s ble_battery=%s"
        " ble_available=%d ble_notify=%d"
        " imu_online=%d imu_calibrated=%d imu_attitude_valid=%d"
        " imu_accel_calibrated=%d imu_accel_cal_persisted=%d"
        " imu_accel_cal_skipped=%d"
        " imu_stale=%d q_w=%.5f q_x=%.5f q_y=%.5f q_z=%.5f"
        " roll_deg=%.2f pitch_deg=%.2f yaw_deg=%.2f"
        " vertical_accel_mps2=%.3f vertical_accel_valid=%d"
        " fusion_active=%d"
        " kalman_accel_bias_mps2=%.4f"
        " kalman_baro_innovation_m=%.4f"
        " kalman_baro_innovation_valid=%d"
        " kalman_accel_innovation_mps2=%.4f"
        " kalman_accel_innovation_valid=%d"
        " kalman_baro_r_m2=%.5f kalman_accel_r_m2_s4=%.5f"
        " imu_samples=%" PRIu32
        " imu_missed=%" PRIu32
        " imu_buffer_high_watermark=%" PRIu32
        " imu_buffer_overflows=%" PRIu32
        " imu_confidence=%.3f imu_vibration_rms_g=%.4f"
        " imu_motion_valid=%d imu_motion_accel_rms_g=%.4f"
        " imu_motion_gyro_rms_dps=%.3f"
        " imu_kp_effective=%.4f imu_ki_effective=%.4f"
        " imu_ki_active=%d"
        " imu_cal_samples=%" PRIu32
        " imu_cal_save_pending=%d imu_cal_storage=%s"
        " imu_cal_storage_error=%" PRId32
        " motion_state=%s motion_evidence=%" PRIu32
        " motion_altitude_evidence=%d motion_gps_evidence=%d"
        " motion_state_elapsed_s=%" PRIu32
        " stationary_elapsed_s=%" PRIu32
        " motion_altitude_range_m=%.2f motion_vario_used=%d"
        " motion_gps_used=%d motion_gps_high_elapsed_s=%" PRIu32
        " motion_gps_high_updates=%u motion_gps_high_pending=%d"
        " auto_power_off_elapsed_s=%" PRIu32
        " stream_drops=%" PRIu32 "\r\n",
        vario.sequence, vario.timestamp_us, vario.bmp581_online,
        vario.pressure_valid, vario.raw_temperature, vario.raw_pressure,
        (double) vario.temperature_c_x100 / 100.0,
        (double) vario.pressure_pa_x100 / 100.0,
        (double) vario.altitude_m, (double) vario.climb_rate_mps,
        vario.climb_rate_valid, vario.estimate_valid,
        vario.i2c_error_count, vario.bmp_period_overrun_count,
        ble_fields.raw_pressure, ble_fields.altitude, ble_fields.vario,
        ble_fields.temperature, ble_fields.battery,
        ble_fields.sentence_available, ble_vario_can_notify(),
        imu.online, imu.calibrated, imu.attitude_valid,
        imu.accel_calibrated, imu.accel_calibration_persisted,
        imu.accel_calibration_skipped,
        imu.stale,
        (double) imu.quaternion[0], (double) imu.quaternion[1],
        (double) imu.quaternion[2], (double) imu.quaternion[3],
        (double) imu.roll_deg, (double) imu.pitch_deg,
        (double) imu.yaw_deg, (double) vario.vertical_accel_mps2,
        vario.vertical_accel_valid, vario.imu_fusion_active,
        (double) vario.kalman_accel_bias_mps2,
        (double) vario.kalman_baro_innovation_m,
        vario.kalman_baro_innovation_valid,
        (double) vario.kalman_accel_innovation_mps2,
        vario.kalman_accel_innovation_valid,
        (double) vario.kalman_baro_r_m2,
        (double) vario.kalman_accel_r_m2_s4,
        imu.sample_count, vario.missed_imu_sample_count,
        imu.buffer_high_watermark, imu.buffer_overflow_count,
        (double) imu.confidence, (double) imu.vibration_rms_g,
        imu.motion_valid, (double) imu.motion_acceleration_rms_g,
        (double) imu.motion_gyro_rms_dps,
        (double) imu.kp_effective, (double) imu.ki_effective,
        imu.ki_active,
        imu.accel_calibration_sample_count,
        imu.accel_calibration_save_pending,
        imu_calibration_storage_result_name(
            (imu_calibration_storage_result_t)
                imu.accel_calibration_storage_result),
        imu.accel_calibration_storage_error,
        flight_state_name(system.motion_state), system.motion_evidence,
        (system.motion_evidence & FLIGHT_EVIDENCE_ALTITUDE_RANGE) != 0U,
        (system.motion_evidence & FLIGHT_EVIDENCE_GPS_SPEED) != 0U,
        system.motion_state_elapsed_s, system.stationary_elapsed_s,
        (double) system.motion_altitude_range_m,
        system.motion_vario_used, system.motion_gps_used,
        system.motion_gps_high_speed_elapsed_s,
        (unsigned int) system.motion_gps_high_speed_updates,
        system.motion_gps_high_speed_pending,
        system.auto_power_off_elapsed_s,
        serial_monitor_drop_count);
}

static bool console_write_gps_monitor_line(
    const gps_snapshot_t *gps, const app_config_t *config,
    const ble_vario_diagnostics_t *ble, int64_t now_us) {
    int64_t age_ms = -1;
    const char *utc = "-";

    if (gps->last_receive_us > 0 && now_us >= gps->last_receive_us) {
        age_ms = (now_us - gps->last_receive_us) / 1000;
    }
    if (gps->utc_valid) {
        utc = gps->utc;
    }
    return console_writef(
        "GPS installed=%d identified=%d communicating=%d fix=%d"
        " utc_valid=%d position_valid=%d altitude_valid=%d"
        " satellites_valid=%d hdop_valid=%d speed_valid=%d"
        " course_valid=%d baud=%" PRIu32 " interval_ms=%" PRIu32
        " sequence=%" PRIu32 " utc=%s latitude_deg=%.7f"
        " longitude_deg=%.7f altitude_m=%.2f satellites=%u"
        " hdop=%.2f speed_kmh=%.2f course_deg=%.2f"
        " received=%" PRIu32 " invalid=%" PRIu32
        " updates=%" PRIu32 " retries=%" PRIu32
        " sent=%" PRIu32 " dropped=%" PRIu32
        " age_ms=%" PRId64 " last_error=%s"
        " last_error_code=%" PRId32 "\r\n",
        gps->installed, gps->identified, gps->communicating,
        gps->fix_valid, gps->utc_valid, gps->position_valid,
        gps->altitude_valid, gps->satellites_valid, gps->hdop_valid,
        gps->speed_valid, gps->course_valid, gps->baud_rate,
        config->gps_send_interval_ms, gps->sequence, utc,
        gps->latitude_deg, gps->longitude_deg, gps->altitude_m,
        (unsigned int) gps->satellites, gps->hdop, gps->speed_kmh,
        gps->course_deg, gps->received_sentence_count,
        gps->invalid_sentence_count, gps->paired_update_count,
        gps->retry_count, ble->gps_pair_count,
        ble->gps_dropped_pair_count, age_ms,
        esp_err_to_name((esp_err_t) gps->last_error), gps->last_error);
}

static bool gps_monitor_changed(
    const gps_snapshot_t *gps, const gps_snapshot_t *previous_gps,
    const app_config_t *config, uint32_t previous_interval_ms,
    const ble_vario_diagnostics_t *ble, uint32_t previous_sent,
    uint32_t previous_dropped, bool previous_valid) {
    if (!previous_valid ||
        memcmp(gps, previous_gps, sizeof(*gps)) != 0 ||
        config->gps_send_interval_ms != previous_interval_ms ||
        ble->gps_pair_count != previous_sent ||
        ble->gps_dropped_pair_count != previous_dropped) {
        return true;
    }
    return false;
}

static void console_handle_parameter(char *tokens[], size_t token_count) {
    app_config_t config = {0};
    uint8_t parameter_number = 0U;

    if (token_count < 2U ||
        !app_resources_copy_active_config(&config, &parameter_number)) {
        console_writef("ERR PARAM\r\n");
        return;
    }
    if (strcasecmp(tokens[1], "LIST") == 0 && token_count == 2U) {
        for (size_t index = 0U; index < app_config_parameter_count(); index++) {
            console_print_parameter(&config, index);
        }
        console_writef("OK\r\n");
        return;
    }
    if (strcasecmp(tokens[1], "GET") == 0 && token_count == 3U) {
        size_t index = 0U;

        if (!app_config_parameter_index(tokens[2], &index)) {
            console_writef("ERR UNKNOWN_PARAMETER\r\n");
            return;
        }
        console_print_parameter(&config, index);
        console_writef("OK\r\n");
        return;
    }
    if (strcasecmp(tokens[1], "SET") == 0 && token_count == 4U) {
        if (!app_config_set_text(&config, tokens[2], tokens[3]) ||
            !app_resources_publish_config_for_profile(&config,
                                                      parameter_number)) {
            console_writef("ERR INVALID_VALUE\r\n");
            return;
        }
        console_writef("OK\r\n");
        return;
    }
    if (strcasecmp(tokens[1], "RESET") == 0 && token_count == 3U) {
        if (!app_config_reset(&config, parameter_number, tokens[2]) ||
            !app_resources_publish_config_for_profile(&config,
                                                      parameter_number)) {
            console_writef("ERR INVALID_RESET\r\n");
            return;
        }
        console_writef("OK\r\n");
        return;
    }
    if (strcasecmp(tokens[1], "SAVE") == 0 && token_count == 2U) {
        esp_err_t ret = ESP_OK;

        if (!app_resources_copy_config_profiles(&console_profile_snapshot)) {
            console_writef("ERR PARAM\r\n");
            return;
        }
        ret = usb_device_save_config(&console_profile_snapshot);
        if (ret == ESP_OK) {
            console_writef("OK\r\n");
        } else if (ret == ESP_ERR_INVALID_STATE) {
            console_writef("ERR SAVE BUSY\r\n");
        } else {
            console_writef("ERR SAVE %s\r\n", esp_err_to_name(ret));
        }
        return;
    }
    console_writef("ERR PARAM_COMMAND\r\n");
}

static void console_handle_debug(char *tokens[], size_t token_count) {
    if (token_count == 2U && strcasecmp(tokens[1], "CLEAR") == 0) {
        app_resources_clear_debug_vario();
        console_writef("OK\r\n");
        return;
    }
    if ((token_count == 3U || token_count == 4U) &&
        strcasecmp(tokens[1], "VARIO") == 0) {
        float climb_rate_mps = 0.0f;
        float pressure_pa = 0.0f;
        bool pressure_valid = token_count == 4U;
        int32_t pressure_pa_x100 = 0;

        if (!app_config_parse_float(tokens[2], &climb_rate_mps)) {
            console_writef("ERR INVALID_VARIO\r\n");
            return;
        }
        if (pressure_valid) {
            if (!app_config_parse_float(tokens[3], &pressure_pa) ||
                pressure_pa < 30000.0f || pressure_pa > 125000.0f) {
                console_writef("ERR INVALID_PRESSURE\r\n");
                return;
            }
            pressure_pa_x100 = (int32_t) lroundf(pressure_pa * 100.0f);
        }
        if (!app_resources_set_debug_vario(
                climb_rate_mps, pressure_valid, pressure_pa_x100)) {
            console_writef("ERR INVALID_VARIO\r\n");
            return;
        }
        console_writef("OK\r\n");
        return;
    }
    console_writef("ERR DEBUG_COMMAND\r\n");
}

static void console_process_line(char *line) {
    if (console_line_is_audio_sim(line)) {
        char reply[AUDIO_SIM_REPLY_BYTES] = {0};

        app_audio_sim_request(line, reply, sizeof(reply));
        (void) usb_device_write(reply);
        return;
    }
    char *tokens[5] = {0};
    char *save_pointer = NULL;
    char *token = NULL;
    size_t token_count = 0U;

    token = strtok_r(line, " \t", &save_pointer);
    while (token != NULL && token_count < sizeof(tokens) / sizeof(tokens[0])) {
        tokens[token_count] = token;
        token_count++;
        token = strtok_r(NULL, " \t", &save_pointer);
    }
    if (token != NULL) {
        console_writef("ERR TOO_MANY_ARGUMENTS\r\n");
        return;
    }
    if (token_count == 0U) {
        return;
    }
    if (strcasecmp(tokens[0], "PARAM") == 0) {
        console_handle_parameter(tokens, token_count);
    } else if (strcasecmp(tokens[0], "DEBUG") == 0) {
        console_handle_debug(tokens, token_count);
    } else if (token_count == 3U && strcasecmp(tokens[0], "DIAG") == 0 &&
               strcasecmp(tokens[1], "SWITCH") == 0) {
        char reply[512] = {0};
        app_switch_check_command(tokens[2], reply, sizeof(reply));
        (void) usb_device_write(reply);
    } else if (token_count == 2U && strcasecmp(tokens[0], "DIAG") == 0 &&
               strcasecmp(tokens[1], "STATUS") == 0) {
        console_diag_status(serial_monitor_drop_count);
    } else if (token_count == 2U && strcasecmp(tokens[0], "BOARD") == 0 &&
               strcasecmp(tokens[1], "INFO") == 0) {
        console_print_board_info();
        console_writef("OK\r\n");
    } else {
        console_writef("ERR UNKNOWN_COMMAND\r\n");
    }
}

static void normal_ota_task(void *context) {
    esp_err_t ret;
    usb_device_diagnostics_t diagnostics = {0};

    (void) context;
    ret = watchdog_service_register_current(WATCHDOG_ACTOR_STARTUP);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "normal OTA watchdog registration failed: %s",
                 esp_err_to_name(ret));
        (void) firmware_update_record_normal_failure(
            ret, "normal OTA watchdog unavailable");
        app_tasks_end_storage_mode(NULL);
        vTaskDelete(NULL);
        return;
    }
    if (!app_tasks_begin_storage_mode(NORMAL_OTA_QUIESCE_TIMEOUT_MS, NULL)) {
        ESP_LOGE(TAG, "normal OTA worker quiesce timed out");
        (void) firmware_update_record_normal_failure(
            ESP_ERR_TIMEOUT, "normal OTA worker quiesce timeout");
        app_tasks_end_storage_mode(NULL);
        (void) watchdog_service_unregister_current(WATCHDOG_ACTOR_STARTUP);
        vTaskDelete(NULL);
        return;
    }
    /* Keep shutdown deferred while the USB task sends the eject response. */
    vTaskDelay(pdMS_TO_TICKS(1000));
    usb_device_get_diagnostics(&diagnostics);
    if (app_stop_requested() ||
        diagnostics.storage_owner != USB_STORAGE_APP_OWNED ||
        !usb_device_vbus_present()) {
        app_tasks_end_storage_mode(NULL);
        (void) watchdog_service_unregister_current(WATCHDOG_ACTOR_STARTUP);
        vTaskDelete(NULL);
        return;
    }
    ret = firmware_update_process_normal_psram();
    if (ret != ESP_OK && ret != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "normal PSRAM update rejected: %s",
                 esp_err_to_name(ret));
    }
    app_tasks_end_storage_mode(NULL);
    (void) watchdog_service_unregister_current(WATCHDOG_ACTOR_STARTUP);
    vTaskDelete(NULL);
}

void app_console_worker_task(void *context) {
    QueueHandle_t queue = app_resources_diagnostic_queue();
    EventGroupHandle_t event_group = app_resources_event_group();
    diagnostic_event_t event = {0};
    uint8_t input[64] = {0};
    static console_line_reader_t line_reader;
    size_t input_length = 0U;
    bool previously_connected = false;
    uint32_t cdc_generation = usb_device_cdc_generation();
    bool previous_gps_valid = false;
    gps_snapshot_t previous_gps = {0};
    uint32_t previous_gps_interval_ms = 0U;
    uint32_t previous_gps_sent = 0U;
    uint32_t previous_gps_dropped = 0U;
    bool vbus_candidate_present = usb_device_vbus_present();
    int64_t vbus_candidate_since_us = esp_timer_get_time();
    esp_err_t previous_usb_lifecycle_error = ESP_OK;
    int64_t next_monitor_us = 0;
    int64_t next_gps_heartbeat_us = 0;
    uint32_t last_durable_eject_count = 0U;

    (void) context;
    ESP_LOGI(TAG, "console_task started on core %d", xPortGetCoreID());
    next_monitor_us = esp_timer_get_time() + SERIAL_MONITOR_PERIOD_US;
    {
        usb_device_diagnostics_t diagnostics = {0};
        usb_device_get_diagnostics(&diagnostics);
        last_durable_eject_count = diagnostics.durable_eject_count;
    }

    for (;;) {
        int64_t now_us = esp_timer_get_time();
        bool connected;
        bool vbus_present = usb_device_vbus_present();
        uint32_t poll_ms = CONSOLE_DISCONNECTED_POLL_MS;

        {
            usb_device_diagnostics_t diagnostics = {0};
            struct stat update_file;

            usb_device_get_diagnostics(&diagnostics);
            if (diagnostics.durable_eject_count !=
                last_durable_eject_count) {
                last_durable_eject_count = diagnostics.durable_eject_count;
                  if (!app_stop_requested() &&
                      diagnostics.storage_owner == USB_STORAGE_APP_OWNED &&
                      stat("/msc/UPDATE.BIN", &update_file) == 0 &&
                      S_ISREG(update_file.st_mode)) {
                      /* Defer power-off before the new task can be scheduled. */
                      if (event_group != NULL) {
                          (void) xEventGroupSetBits(
                              event_group, APP_EVENT_STORAGE_MODE_REQUEST);
                      }
                      if (xTaskCreatePinnedToCore(
                              normal_ota_task, "normal_ota",
                              NORMAL_OTA_TASK_STACK_BYTES, NULL, 4U, NULL,
                              0) != pdPASS) {
                          ESP_LOGE(TAG, "normal OTA task creation failed");
                          (void) firmware_update_record_normal_failure(
                              ESP_ERR_NO_MEM, "normal OTA task unavailable");
                          if (event_group != NULL) {
                              (void) xEventGroupClearBits(
                                  event_group, APP_EVENT_STORAGE_MODE_REQUEST);
                          }
                      }
                  }
            }
        }

        if (app_stop_requested()) {
            system_snapshot_t final_system = {0};

            if (event_group != NULL) {
                (void) xEventGroupWaitBits(
                    event_group, APP_EVENT_AUDIO_QUIESCED,
                    pdFALSE, pdFALSE, portMAX_DELAY);
            }
            if (app_resources_copy_system(&final_system) &&
                final_system.switch_preferences_dirty) {
                switch_preferences_t preferences = {
                    .volume_level = final_system.volume_level,
                    .sink_enabled = final_system.sink_enabled_override,
                    .parameter_number = final_system.parameter_number,
                };
                esp_err_t save_ret =
                    switch_preferences_save(&preferences);

                if (save_ret != ESP_OK) {
                    ESP_LOGW(TAG,
                             "switch preferences shutdown save failed: %s",
                             esp_err_to_name(save_ret));
                    post_runtime_diagnostic(
                        DIAGNOSTIC_EVENT_PERIPHERAL_FAILURE, save_ret);
                }
            }
            acknowledge_and_delete(APP_EVENT_CONSOLE_ACK);
        }

        if (vbus_present != vbus_candidate_present) {
            vbus_candidate_present = vbus_present;
            vbus_candidate_since_us = now_us;
            poll_ms = USB_VBUS_STABLE_MS;
        } else if (vbus_present &&
                   (event_group == NULL ||
                    (xEventGroupGetBits(event_group) &
                     APP_EVENT_BMP581_STARTUP_COMPLETE) == 0U)) {
            /* The console task can start while BMP581 is still settling. */
            poll_ms = USB_VBUS_STABLE_MS;
        } else if (now_us - vbus_candidate_since_us >=
                   (int64_t) USB_VBUS_STABLE_MS * INT64_C(1000)) {
            esp_err_t lifecycle_ret = ESP_OK;

            if (vbus_present) {
                /* Hold 80 MHz before starting or exposing the USB device. */
                lifecycle_ret = app_power_set_usb_power_present(true);
            }
            if (lifecycle_ret == ESP_OK) {
                lifecycle_ret = usb_device_update_vbus();
            }
            if (lifecycle_ret == ESP_OK && !vbus_present) {
                /* Keep 80 MHz until accepted MSC writes and USB stop finish. */
                lifecycle_ret = app_power_set_usb_power_present(false);
            }

            if (lifecycle_ret == ESP_OK) {
                previous_usb_lifecycle_error = ESP_OK;
            } else {
                if (lifecycle_ret != previous_usb_lifecycle_error &&
                    lifecycle_ret != ESP_ERR_NOT_FINISHED &&
                    !(lifecycle_ret == ESP_ERR_INVALID_STATE &&
                      !vbus_present)) {
                    ESP_LOGW(TAG, "USB VBUS lifecycle update failed: %s",
                             esp_err_to_name(lifecycle_ret));
                    post_runtime_diagnostic(
                        DIAGNOSTIC_EVENT_PERIPHERAL_FAILURE,
                        lifecycle_ret);
                }
                previous_usb_lifecycle_error = lifecycle_ret;
                if (vbus_present || lifecycle_ret != ESP_ERR_NOT_FINISHED) {
                    poll_ms = USB_LIFECYCLE_ERROR_RETRY_MS;
                } else {
                    poll_ms = USB_LIFECYCLE_DRAIN_RETRY_MS;
                }
            }
        } else {
            int64_t remaining_us =
                (int64_t) USB_VBUS_STABLE_MS * INT64_C(1000) -
                (now_us - vbus_candidate_since_us);
            uint32_t remaining_ms =
                (uint32_t) ((remaining_us + INT64_C(999)) / INT64_C(1000));

            if (remaining_ms < poll_ms) {
                poll_ms = remaining_ms;
            }
        }

        connected = usb_device_cdc_connected();
        if (cdc_generation != usb_device_cdc_generation()) {
            cdc_generation = usb_device_cdc_generation();
            console_line_reader_reset(&line_reader);
        }
        if (!connected) {
            app_audio_sim_end(AUDIO_SIM_END_DISCONNECTED);
            console_line_reader_reset(&line_reader);
        }

        if (connected && !previously_connected) {
            next_monitor_us = now_us + SERIAL_MONITOR_PERIOD_US;
            next_gps_heartbeat_us = now_us;
            previous_gps_valid = false;
        } else if (!connected) {
            next_monitor_us = now_us + SERIAL_MONITOR_PERIOD_US;
            next_gps_heartbeat_us = now_us;
            previous_gps_valid = false;
        }
        if (connected && now_us >= next_monitor_us) {
            int64_t periods_elapsed =
                (now_us - next_monitor_us) / SERIAL_MONITOR_PERIOD_US;

            if (periods_elapsed > 0) {
                uint32_t skipped = UINT32_MAX;

                if (periods_elapsed <= (int64_t) UINT32_MAX) {
                    skipped = (uint32_t) periods_elapsed;
                }
                add_saturating_u32(&serial_monitor_drop_count, skipped);
            }
            next_monitor_us +=
                (periods_elapsed + 1) * SERIAL_MONITOR_PERIOD_US;
            if (event_group == NULL ||
                (xEventGroupGetBits(event_group) &
                 APP_EVENT_STORAGE_MODE_REQUEST) == 0U) {
                gps_snapshot_t gps = {0};
                app_config_t config = {0};
                ble_vario_diagnostics_t ble = {0};

                if (!console_write_monitor_line()) {
                    add_saturating_u32(&serial_monitor_drop_count, 1U);
                }
                if (app_resources_copy_gps(&gps) &&
                    app_resources_copy_config(&config)) {
                    bool changed = false;

                    ble_vario_get_diagnostics(&ble);
                    changed = gps_monitor_changed(
                        &gps, &previous_gps, &config,
                        previous_gps_interval_ms, &ble,
                        previous_gps_sent, previous_gps_dropped,
                        previous_gps_valid);
                    if (changed || now_us >= next_gps_heartbeat_us) {
                        if (console_write_gps_monitor_line(
                                &gps, &config, &ble, now_us)) {
                            previous_gps = gps;
                            previous_gps_interval_ms =
                                config.gps_send_interval_ms;
                            previous_gps_sent = ble.gps_pair_count;
                            previous_gps_dropped =
                                ble.gps_dropped_pair_count;
                            previous_gps_valid = true;
                            next_gps_heartbeat_us =
                                now_us + GPS_MONITOR_HEARTBEAT_US;
                        } else {
                            add_saturating_u32(
                                &serial_monitor_drop_count, 1U);
                        }
                    }
                }
            }
        }

        if (queue != NULL && xQueueReceive(queue, &event, 0U) == pdTRUE) {
            console_writef("EVENT type=%d detail=%" PRId32 "\r\n",
                           (int) event.type, event.detail);
        }

        while (usb_device_read(input, sizeof(input), &input_length)) {
            for (size_t index = 0U; index < input_length; index++) {
                console_line_result_t line_result = CONSOLE_LINE_NONE;

                if (cdc_generation != usb_device_cdc_generation() ||
                    !usb_device_cdc_connected()) {
                    console_line_reader_reset(&line_reader);
                    break;
                }
                line_result = console_line_reader_feed(&line_reader, (char) input[index]);

                if (line_result == CONSOLE_LINE_TOO_LONG) {
                    if (console_line_is_audio_sim(line_reader.line)) {
                        console_writef("AUDIO_SIM 0 ERR error=LINE_TOO_LONG\r\n");
                    } else {
                        console_writef("ERR LINE_TOO_LONG\r\n");
                    }
                } else if (line_result == CONSOLE_LINE_READY) {
                    console_process_line(line_reader.line);
                }
            }
        }
        previously_connected = connected;
        if (connected) {
            poll_ms = CONSOLE_CONNECTED_POLL_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(poll_ms));
    }
}
