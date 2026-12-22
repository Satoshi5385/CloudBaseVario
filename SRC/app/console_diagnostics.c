#include "app/worker_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app/app_resources.h"
#include "app/app_tasks.h"
#include "app/audio_sim_service.h"
#include "app/console_diagnostics.h"
#include "domain/firmware_metadata.h"
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "platform/app_power.h"
#include "platform/ble_vario.h"
#include "platform/bmp581.h"
#include "platform/board.h"
#include "platform/firmware_update.h"
#include "platform/icm42688_hxy.h"
#include "platform/sd_card_storage.h"
#include "platform/usb_device_service.h"

static UBaseType_t worker_stack_watermark(app_task_worker_t worker) {
    TaskHandle_t handle = app_tasks_worker_handle(worker);

    if (handle == NULL) {
        return 0U;
    }
    return uxTaskGetStackHighWaterMark(handle);
}

void console_print_board_info(void) {
    const board_identity_t *identity = board_active_identity();
    const board_descriptor_t *descriptor = board_active_descriptor();
    const esp_app_desc_t *app = esp_app_get_description();
    uint8_t mac[6] = {0};
    const char *status = "INVALID";
    const char *code = "-";
    const char *model = "-";
    const char *serial = "-";
    const char *project = "-";
    firmware_metadata_t firmware = {0};
    uint8_t schema = 0U;
    uint16_t board_id = 0U;
    uint8_t gps_installed = 0U;

    if (identity != NULL && descriptor != NULL &&
        board_identity_validate(identity)) {
        status = "VALID";
        schema = identity->schema_version;
        board_id = identity->board_id;
        code = descriptor->code;
        model = descriptor->model;
        serial = identity->serial;
        gps_installed = identity->gps_installed;
    }
    if (app != NULL) {
        project = app->project_name;
        (void) firmware_metadata_parse(app->version, sizeof(app->version),
                                       &firmware);
    } else {
        (void) firmware_metadata_parse(NULL, 0U, &firmware);
    }
    (void) esp_read_mac(mac, ESP_MAC_WIFI_STA);
    console_writef(
        "BOARD status=%s schema=%u id=0x%04x code=%s model=%s "
        "serial=%s gps_installed=%u mac=%02X%02X%02X%02X%02X%02X "
        "firmware_project=%s firmware_version=%s firmware_hash=%s\r\n",
        status, (unsigned int) schema, (unsigned int) board_id,
        code, model, serial, (unsigned int) gps_installed,
        mac[0], mac[1], mac[2], mac[3], mac[4],
        mac[5], project, firmware.version, firmware.git_hash);
}

void console_diag_status(uint32_t serial_monitor_drop_count) {
    vario_result_t vario = {0};
    sd_card_boot_diagnostics_t sd = {0};
    bmp581_init_diagnostics_t bmp_init = {0};
    imu_diagnostics_t imu = {0};
    system_snapshot_t system = {0};
    usb_device_diagnostics_t usb = {0};
    firmware_update_diagnostics_t update = {0};
    ble_vario_diagnostics_t ble = {0};
    gps_snapshot_t gps = {0};
    app_power_diagnostics_t power = {0};
    switch_preferences_diagnostics_t switch_diagnostics = {0};
    watchdog_diagnostics_t watchdog = {0};
    const char *bmp_stage = "-";
    const char *bmp_first_stage = "-";
    int64_t now_us = esp_timer_get_time();
    int64_t gps_age_ms = -1;
    int64_t bmp_age_ms = -1;
    const char *config_key = usb.config.key;
    const char *update_target = update.target_partition;
    const char *update_version = update.image_version;
    const char *update_hash = update.image_hash;
    const char *update_fingerprint = update.image_fingerprint;

    bmp581_get_init_diagnostics(&bmp_init);
    if (bmp_init.stage != NULL) {
        bmp_stage = bmp_init.stage;
    }
    if (bmp_init.first_stage != NULL) {
        bmp_first_stage = bmp_init.first_stage;
    }
    console_print_board_info();

    (void) app_resources_copy_vario(&vario);
    if (vario.timestamp_us > 0 && now_us >= vario.timestamp_us) {
        bmp_age_ms = (now_us - vario.timestamp_us) / INT64_C(1000);
    }
    (void) app_resources_apply_debug_vario(&vario, now_us);
    (void) app_resources_copy_imu_diagnostics(&imu);
    (void) app_resources_copy_system(&system);
    usb_device_get_diagnostics(&usb);
    firmware_update_get_diagnostics(&update);
    ble_vario_get_diagnostics(&ble);
    (void) app_resources_copy_gps(&gps);
    app_power_get_diagnostics(&power);
    switch_preferences_get_diagnostics(&switch_diagnostics);
    watchdog_service_get_diagnostics(&watchdog);
    sd_card_storage_get_boot_diagnostics(&sd);
    if (gps.last_receive_us > 0 && now_us >= gps.last_receive_us) {
        gps_age_ms = (now_us - gps.last_receive_us) / INT64_C(1000);
    }
    if (usb.config.key[0] == '\0') {
        config_key = "-";
    }
    if (update.target_partition[0] == '\0') {
        update_target = "-";
    }
    if (update.image_version[0] == '\0') {
        update_version = "-";
    }
    if (update.image_hash[0] == '\0') {
        update_hash = "-";
    }
    if (update.image_fingerprint[0] == '\0') {
        update_fingerprint = "-";
    }

    console_writef(
        "SD boot_checked=%d detect_level=%" PRId32 " inserted=%d"
        " mounted_at_boot=%d stage=%s init_error=%s(%d)"
        " fat_result=%" PRId32 "\r\n",
        sd.checked, sd.detect_level, sd.inserted, sd.mounted_at_boot,
        sd.stage, esp_err_to_name(sd.init_error), (int) sd.init_error,
        sd.fat_result);
    console_writef(
        "VARIO sequence=%" PRIu32 " timestamp_us=%" PRId64 " age_ms=%" PRId64
        " bmp=%d pressure_valid=%d climb_valid=%d fusion=%d "
        "vertical_accel_valid=%d debug=%d pressure_pa=%.2f "
        "raw_temp=%" PRId32 " raw_pressure=%" PRIu32
        " altitude_m=%.2f climb_mps=%.2f vertical_accel_mps2=%.3f "
        "kalman_accel_bias_mps2=%.4f "
        "kalman_baro_innovation_m=%.4f kalman_baro_innovation_valid=%d "
        "kalman_accel_innovation_mps2=%.4f "
        "kalman_accel_innovation_valid=%d "
        "kalman_baro_r_m2=%.5f kalman_accel_r_m2_s4=%.5f "
        "i2c_errors=%" PRIu32 " bmp_overruns=%" PRIu32
        " imu_missed=%" PRIu32 "\r\n",
        vario.sequence, vario.timestamp_us, bmp_age_ms,
        vario.bmp581_online, vario.pressure_valid, vario.climb_rate_valid,
        vario.imu_fusion_active, vario.vertical_accel_valid,
        vario.debug_input_active,
        (double) vario.pressure_pa_x100 / 100.0,
        vario.raw_temperature, vario.raw_pressure,
        (double) vario.altitude_m, (double) vario.climb_rate_mps,
        (double) vario.vertical_accel_mps2,
        (double) vario.kalman_accel_bias_mps2,
        (double) vario.kalman_baro_innovation_m,
        vario.kalman_baro_innovation_valid,
        (double) vario.kalman_accel_innovation_mps2,
        vario.kalman_accel_innovation_valid,
        (double) vario.kalman_baro_r_m2,
        (double) vario.kalman_accel_r_m2_s4,
        vario.i2c_error_count,
        vario.bmp_period_overrun_count, vario.missed_imu_sample_count);
    console_writef(
        "BMP_INIT attempts=%" PRIu32 " failed=%" PRIu32
        " startup_retries=%" PRIu32 " error=%s(%d) stage=%s "
        "first_error=%s(%d) first_stage=%s "
        "chip_id=0x%02x int_status=0x%02x status=0x%02x\r\n",
        bmp_init.attempts, bmp_init.failed_attempts,
        sensor_worker_startup_retries(),
        esp_err_to_name(bmp_init.error),
        (int) bmp_init.error, bmp_stage,
        esp_err_to_name(bmp_init.first_error), (int) bmp_init.first_error,
        bmp_first_stage,
        bmp_init.chip_id, bmp_init.interrupt_status, bmp_init.status);
    console_writef(
        "IMU enabled=%d online=%d configured=%d calibrated=%d "
        "accel_calibrated=%d accel_persisted=%d accel_save_pending=%d "
        "accel_skipped=%d "
        "attitude=%d stale=%d fusion=%d target_address=0x%02x "
        "address=0x%02x who_am_i=0x%02x status=0x%02x "
        "retries=%" PRIu32 " samples=%" PRIu32 " calibration=%" PRIu32
        " accel_calibration=%" PRIu32
        " missed=%" PRIu32 " buffer_high_watermark=%" PRIu32
        " buffer_overflows=%" PRIu32
        " errors=%" PRIu32 " accel_norm_g=%.3f "
        "accel_offset_mps2=%.5f,%.5f,%.5f "
        "gyro_bias_radps=%.5f,%.5f,%.5f "
        "confidence=%.3f vibration_rms_g=%.4f "
        "motion_valid=%d motion_accel_rms_g=%.4f "
        "motion_gyro_rms_dps=%.3f "
        "kp_effective=%.4f ki_effective=%.4f ki_active=%d "
        "mc_data=%s mc_error=%" PRId32 " "
        "q=%.5f,%.5f,%.5f,%.5f roll_deg=%.2f pitch_deg=%.2f "
        "yaw_deg=%.2f last_error=%s(%" PRId32 ")\r\n",
        imu.enabled, imu.online, imu.configured, imu.calibrated,
        imu.accel_calibrated, imu.accel_calibration_persisted,
        imu.accel_calibration_save_pending,
        imu.accel_calibration_skipped, imu.attitude_valid,
        imu.stale, imu.fusion_active,
        ICM42688_HXY_I2C_ADDRESS, imu.address, imu.who_am_i,
        imu.data_status, imu.retry_count, imu.sample_count,
        imu.calibration_sample_count,
        imu.accel_calibration_sample_count,
        imu.missed_interrupt_count,
        imu.buffer_high_watermark,
        imu.buffer_overflow_count,
        imu.consecutive_error_count, (double) imu.accel_norm_g,
        (double) imu.accel_offset_mps2[0],
        (double) imu.accel_offset_mps2[1],
        (double) imu.accel_offset_mps2[2],
        (double) imu.gyro_bias_radps[0],
        (double) imu.gyro_bias_radps[1],
        (double) imu.gyro_bias_radps[2],
        (double) imu.confidence, (double) imu.vibration_rms_g,
        imu.motion_valid, (double) imu.motion_acceleration_rms_g,
        (double) imu.motion_gyro_rms_dps,
        (double) imu.kp_effective, (double) imu.ki_effective,
        imu.ki_active,
        imu_calibration_storage_result_name(
            (imu_calibration_storage_result_t)
                imu.accel_calibration_storage_result),
        imu.accel_calibration_storage_error,
        (double) imu.quaternion[0], (double) imu.quaternion[1],
        (double) imu.quaternion[2], (double) imu.quaternion[3],
        (double) imu.roll_deg, (double) imu.pitch_deg,
        (double) imu.yaw_deg,
        esp_err_to_name((esp_err_t) imu.last_error), imu.last_error);
    console_writef(
        "SYSTEM battery_valid=%d battery_v=%.2f"
        " battery_display_valid=%d battery_display_v=%.2f"
        " battery_raw=%" PRId32
        " battery_adc_mv=%" PRId32 " battery_samples=%" PRIu32
        " battery_errors=%" PRIu32 " battery_saturations=%" PRIu32
        " ext_power=%d sw=%d,%d,%d sw1_hold_ms=%" PRIu32
        " sw3_hold_ms=%" PRIu32
        " volume_override=%d volume_level=%d sink_override=%d"
        " sink_enabled=%d parameter_number=%u vario_parameter_sets=%u"
        " switch_dirty=%d power_off=%d motion_state=%s"
        " motion_evidence=%" PRIu32
        " motion_state_elapsed_s=%" PRIu32
        " stationary_elapsed_s=%" PRIu32
        " motion_altitude_range_m=%.2f motion_vario_used=%d"
        " motion_gps_used=%d motion_gps_high_elapsed_s=%" PRIu32
        " motion_gps_high_updates=%u motion_gps_high_pending=%d"
        " auto_power_off_elapsed_s=%" PRIu32 "\r\n",
        system.battery_valid, (double) system.battery_voltage_v,
        system.battery_display_valid,
        (double) system.battery_display_voltage_v,
        system.battery_raw, system.battery_adc_mv,
        system.battery_sample_count, system.battery_error_count,
        system.battery_saturation_count, system.external_power_present,
        system.sw1_pressed, system.sw2_pressed, system.sw3_pressed,
        system.sw1_hold_ms, system.sw3_hold_ms,
        system.volume_override_active,
        (int) system.volume_level, system.sink_override_active,
        system.sink_enabled_override,
        (unsigned int) system.parameter_number,
        (unsigned int) system.parameter_set_count,
        system.switch_preferences_dirty,
        system.power_off_requested, flight_state_name(system.motion_state),
        system.motion_evidence, system.motion_state_elapsed_s,
        system.stationary_elapsed_s,
        (double) system.motion_altitude_range_m,
        system.motion_vario_used, system.motion_gps_used,
        system.motion_gps_high_speed_elapsed_s,
        (unsigned int) system.motion_gps_high_speed_updates,
        system.motion_gps_high_speed_pending,
        system.auto_power_off_elapsed_s);
    console_writef(
        "SWITCH source=%s load=%s load_error=%s save_result=%s"
        " clear_result=%s load_errors=%" PRIu32
        " saves=%" PRIu32 " save_errors=%" PRIu32
        " clear_errors=%" PRIu32 "\r\n",
        switch_preferences_source_name(switch_diagnostics.source),
        switch_preferences_load_result_name(switch_diagnostics.load_result),
        esp_err_to_name(switch_diagnostics.last_load_error),
        esp_err_to_name(switch_diagnostics.last_save_result),
        esp_err_to_name(switch_diagnostics.last_clear_result),
        switch_diagnostics.load_error_count,
        switch_diagnostics.save_count,
        switch_diagnostics.save_error_count,
        switch_diagnostics.clear_error_count);
    console_writef(
        "USB tinyusb=%d cdc=%d msc_driver=%d msc_enabled=%d msc_media=%d"
        " attached=%d dtr=%d vbus=%d storage=%d owner=%s load=%d"
        " config_source=%s config_validation=%s config_version=%" PRId32
        " config_key=%s config_io_error=%" PRId32 " "
        "storage_error=%s last_save=%s attach_count=%" PRIu32
        " detach_count=%" PRIu32 " mount_errors=%" PRIu32
        " format_required=%" PRIu32 " rx_errors=%" PRIu32
        " tx_errors=%" PRIu32
        " storage_mode=%d pending_writes=%" PRIu32
        " mode_starts=%" PRIu32 " mode_ends=%" PRIu32
        " quiesce_timeouts=%" PRIu32 " writes=%" PRIu32
        " write_errors=%" PRIu32 " written_bytes=%" PRIu64
        " last_write_us=%" PRIu32 " max_write_us=%" PRIu32
        " recovery_medium=%s recovery_config=%d recovery_config_error=%s"
        " recovery_bytes=%" PRIu32
        " psram_free_before=%" PRIu32 " psram_largest_before=%" PRIu32
        " psram_free_after=%" PRIu32 " psram_largest_after=%" PRIu32
        " psram_alloc_error=%s psram_reads=%" PRIu32
        " psram_read_errors=%" PRIu32 " psram_read_bytes=%" PRIu64
        " psram_writes=%" PRIu32 " psram_write_errors=%" PRIu32
        " psram_written_bytes=%" PRIu64
        " stream_drops=%" PRIu32 "\r\n",
        usb.driver_ready, usb.cdc_ready, usb.msc_driver_ready,
        usb.msc_enabled,
        usb.msc_media_ready, usb.device_attached, usb.cdc_connected,
        usb.vbus_present, usb.storage_ready,
        usb_device_storage_owner_name(usb.storage_owner),
        (int) usb.load_result,
        config_storage_source_name(usb.config.source),
        config_storage_validation_name(usb.config.validation),
        usb.config.format_version,
        config_key,
        usb.config.io_error, esp_err_to_name(usb.last_storage_error),
        esp_err_to_name(usb.last_save_result),
        usb.attach_count, usb.detach_count, usb.mount_failure_count,
        usb.format_required_count, usb.rx_error_count, usb.tx_error_count,
        usb.storage_mode_active, usb.pending_write_count,
        usb.storage_mode_start_count, usb.storage_mode_end_count,
        usb.storage_mode_quiesce_timeout_count, usb.msc_write_count,
        usb.msc_write_error_count, usb.msc_written_bytes,
        usb.last_msc_write_duration_us, usb.max_msc_write_duration_us,
        usb_device_recovery_medium_name(usb.recovery_medium),
        usb.recovery_config_ready,
        esp_err_to_name(usb.recovery_config_error),
        usb.recovery_disk_size_bytes,
        usb.psram_free_before_bytes, usb.psram_largest_before_bytes,
        usb.psram_free_after_bytes, usb.psram_largest_after_bytes,
        esp_err_to_name(usb.psram_allocation_error),
        usb.psram_read_count, usb.psram_read_error_count,
        usb.psram_read_bytes, usb.psram_write_count,
        usb.psram_write_error_count, usb.psram_written_bytes,
        serial_monitor_drop_count);
    const char *normal_medium = "NONE";
    if (usb.normal_psram_ready) {
        normal_medium = "PSRAM";
    }
    console_writef(
        "MSC normal_medium=%s private_config=%d durable_ejects=%" PRIu32
        " eject_save=%s stop_saves=%" PRIu32
        " stop_save=%s stop_retry=%d\r\n",
        normal_medium,
        usb.private_config_ready, usb.durable_eject_count,
        esp_err_to_name(usb.last_eject_save_result),
        usb.stop_save_count, esp_err_to_name(usb.last_stop_save_result),
        usb.stop_save_pending);
    console_writef(
        "UPDATE state=%s error=%s size=%" PRIu32
        " written=%" PRIu32 " source=%s digest_verified=%d"
        " confirm=%d workers=%d"
        " power_allowed=%d ext_power=%d battery_valid=%d"
        " battery_v=%.2f target=%s"
        " version=%s hash=%s fingerprint=%s\r\n",
        firmware_update_state_name(update.state),
        esp_err_to_name(update.last_error), update.image_size_bytes,
        update.bytes_written,
        firmware_update_source_name(update.source),
        update.transfer_digest_verified, update.confirmation_required,
        update.required_workers_started, update.update_power_allowed,
        update.external_power_present, update.battery_valid,
        (double) update.battery_voltage_v,
        update_target, update_version, update_hash, update_fingerprint);
    console_writef(
        "WATCHDOG reset=%s action=%s recoveries=%" PRIu32
        " stable_ms=%" PRIu32 " previous_stage=%s suspected=%s"
        " registered=0x%02" PRIx32 " registration_failures=%" PRIu32
        " feed_failures=%" PRIu32 " record_valid=%d\r\n",
        watchdog_reset_kind_name(watchdog.reset_kind),
        watchdog_boot_action_name(watchdog.boot_action),
        watchdog.watchdog_reset_count, watchdog.active_stable_ms,
        watchdog_stage_name(watchdog.previous_stage),
        watchdog_actor_name(watchdog.suspected_actor),
        watchdog.registered_actor_mask,
        watchdog.registration_failure_count,
        watchdog.feed_failure_count, watchdog.recovery_record_valid);
    console_writef(
        "CRASH state=%s bytes=%" PRIu32 " check=%s(%d) copy=%s(%d)"
        " report=%s(%d)\r\n",
        usb_device_crash_dump_state_name(usb.crash_dump_state),
        usb.crash_dump_size_bytes,
        esp_err_to_name(usb.crash_check_error), (int) usb.crash_check_error,
        esp_err_to_name(usb.crash_copy_error), (int) usb.crash_copy_error,
        esp_err_to_name(usb.crash_report_error), (int) usb.crash_report_error);
    console_writef(
        "GPS installed=%d identified=%d communicating=%d fix=%d"
        " speed_valid=%d speed_kmh=%.2f motion_speed_used=%d"
        " age_ms=%" PRId64
        " baud=%" PRIu32 " sequence=%" PRIu32
        " received=%" PRIu32 " invalid=%" PRIu32
        " updates=%" PRIu32 " retries=%" PRIu32
        " sent=%" PRIu32 " dropped=%" PRIu32
        " last_receive_us=%" PRId64 " last_error=%s(%" PRId32 ")\r\n",
        gps.installed, gps.identified, gps.communicating, gps.fix_valid,
        gps.speed_valid, gps.speed_kmh, system.motion_gps_used,
        gps_age_ms, gps.baud_rate, gps.sequence, gps.received_sentence_count,
        gps.invalid_sentence_count, gps.paired_update_count, gps.retry_count,
        ble.gps_pair_count, ble.gps_dropped_pair_count, gps.last_receive_us,
        esp_err_to_name((esp_err_t) gps.last_error), gps.last_error);
    console_writef(
        "BLE connected=%d subscribed=%d notify=%d active=%d"
        " sent=%" PRIu32 " dropped=%" PRIu32
        " gps_sent=%" PRIu32 " gps_dropped=%" PRIu32
        " mtu=%u connection_interval_us=%" PRIu32
        " generation=%" PRIu32
        " fragment_attempts=%" PRIu32
        " fragment_accepted=%" PRIu32
        " fragment_errors=%" PRIu32
        " lk8_coalesced=%" PRIu32
        " gps_coalesced=%" PRIu32
        " partial_aborts=%" PRIu32
        " stream_resyncs=%" PRIu32
        " last_success_us=%" PRId64 " last_error=%" PRId32 "\r\n",
        ble.connected, ble.subscribed, ble_vario_can_notify(),
        ble_vario_notify_active(), ble.sentence_count,
        ble.dropped_sentence_count, ble.gps_pair_count,
        ble.gps_dropped_pair_count, (unsigned int) ble.att_mtu,
        ble.connection_interval_us, ble.link_generation,
        ble.fragment_attempt_count, ble.fragment_accepted_count,
        ble.fragment_error_count, ble.lk8ex1_coalesced_count,
        ble.gps_coalesced_count, ble.partial_abort_count,
        ble.stream_resync_count, ble.last_notify_success_us,
        ble.last_notify_error);
    console_writef(
        "POWER cpu=%" PRIu32 "MHz sensor_lock=%d usb_lock=%d sleep_lock=%d fixed=%d "
        "sleep_count=%" PRIu32 " freq_changes=%" PRIu32
        " lock_errors=%" PRIu32 "\r\n",
        power.current_cpu_frequency_mhz, power.sensor_cpu_lock_held,
        power.usb_cpu_lock_held, power.light_sleep_lock_held,
        power.fixed_frequency_fallback,
        power.light_sleep_entry_count,
        power.observed_frequency_switch_count, power.lock_error_count);
    console_writef(
        "STACK bytes sensor=%u audio=%u system=%u console=%u ble=%u gps=%u\r\n",
        (unsigned int) worker_stack_watermark(APP_TASK_WORKER_SENSOR),
        (unsigned int) worker_stack_watermark(APP_TASK_WORKER_AUDIO),
        (unsigned int) worker_stack_watermark(APP_TASK_WORKER_SYSTEM),
        (unsigned int) worker_stack_watermark(APP_TASK_WORKER_CONSOLE),
        (unsigned int) worker_stack_watermark(APP_TASK_WORKER_BLE_TX),
        (unsigned int) worker_stack_watermark(APP_TASK_WORKER_GPS));
    {
        char simulation_status[AUDIO_SIM_REPLY_BYTES / 2U] = {0};

        app_audio_sim_status(simulation_status, sizeof(simulation_status));
        console_writef("AUDIO_SIM_STATUS %s\r\n", simulation_status);
    }
    console_writef("OK\r\n");
}
