from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
STARTUP = (ROOT / "SRC/app/startup.c").read_text(encoding="utf-8")
BOARD = (ROOT / "SRC/platform/board.c").read_text(encoding="utf-8")
USB = (ROOT / "SRC/platform/usb_device_service.c").read_text(encoding="utf-8")
USB_HEADER = (ROOT / "SRC/platform/usb_device_service.h").read_text(
    encoding="utf-8"
)
UPDATE = (ROOT / "SRC/platform/firmware_update.c").read_text(encoding="utf-8")
UPDATE_HEADER = (ROOT / "SRC/platform/firmware_update.h").read_text(
    encoding="utf-8"
)


def body(source: str, start_text: str, end_text: str) -> str:
    start = source.index(start_text)
    return source[start : source.index(end_text, start)]


class RecoveryModePolicyTests(unittest.TestCase):
    def test_recovery_flash_boot_restarts_without_storage_shutdown(self) -> None:
        command = body(
            STARTUP,
            "static void recovery_service_cdc(void)",
            "static esp_err_t recovery_release_storage",
        )
        self.assertIn('strcmp(command, "FLASH BOOT") == 0', command)
        self.assertIn("RTC_CNTL_FORCE_DOWNLOAD_BOOT", command)
        self.assertIn("esp_rom_software_reset_system();", command)
        self.assertIn("gpio_hold_en(PIN_PWR_HOLD)", command)
        self.assertLess(
            command.index("RTC_CNTL_FORCE_DOWNLOAD_BOOT"),
            command.index("esp_rom_software_reset_system();"),
        )
        self.assertNotIn("usb_device_wait_for_host_release", command)
        self.assertNotIn("usb_device_stop", command)

    def test_power_hold_is_released_after_gpio_is_driven_high(self) -> None:
        init = body(
            BOARD,
            "esp_err_t board_init_power_hold(void)",
            "bool board_select_identity",
        )
        self.assertLess(
            init.rindex("gpio_set_level(PIN_PWR_HOLD, 1U)"),
            init.index("gpio_hold_dis(PIN_PWR_HOLD)"),
        )

    def test_recovery_status_reports_previous_reset(self) -> None:
        diagnostics = body(
            STARTUP,
            "static void recovery_write_diagnostics(void)",
            "static void recovery_service_cdc(void)",
        )
        self.assertIn("watchdog_service_get_diagnostics(&watchdog)", diagnostics)
        self.assertIn('"WATCHDOG reset=%s action=%s previous_stage=%s', diagnostics)

    def test_recovery_gesture_is_early_bounded_and_manual_recovery_wins(self) -> None:
        gesture = body(
            STARTUP,
            "static startup_boot_gesture_t startup_recovery_gesture(void)",
            "static void recovery_stop",
        )
        startup = STARTUP[STARTUP.index("void app_startup_run(void)") :]
        safe_gpio = startup.index("board_init_safe_gpio();")
        pending = startup.index("firmware_update_running_image_pending_verify();")
        recovery = startup.index("boot_gesture = startup_recovery_gesture();")
        identity = startup.index("board_identity_storage_load(")
        preparation = startup.index("start_startup_preparation();")

        self.assertIn("system_io_sw2_pressed()", gesture)
        self.assertIn("system_io_sw3_pressed()", gesture)
        self.assertIn("STARTUP_RECOVERY_HOLD_MS", gesture)
        self.assertIn("feed_startup_watchdog();", gesture)
        self.assertIn("#define STARTUP_MODE_HOLD_MS UINT32_C(2000)", STARTUP)
        self.assertNotIn("if (!ota_confirmation_boot)", startup)
        self.assertLess(safe_gpio, pending)
        self.assertLess(pending, recovery)
        self.assertLess(recovery, identity)
        self.assertLess(identity, preparation)

    def test_sw3_only_cannot_format_runtime_storage(self) -> None:
        power_wait = body(
            STARTUP,
            "static startup_power_on_result_t startup_power_on_confirmed(",
            "void app_startup_run(void)",
        )
        normal_storage = body(
            USB,
            "esp_err_t usb_device_storage_init(",
            "esp_err_t usb_device_recovery_storage_init(",
        )

        self.assertNotIn("system_io_sw3_pressed()", power_wait)
        self.assertNotIn("config_format_requested", STARTUP)
        self.assertNotIn("esp_vfs_fat_spiflash_format_cfg_rw_wl", normal_storage)
        self.assertNotIn("format_if_mount_failed = true", normal_storage)
        self.assertNotIn("switch_preferences_clear()", STARTUP)

    def test_recovery_skips_normal_startup_services(self) -> None:
        recovery = body(
            STARTUP,
            "static void run_recovery_mode(void)",
            "static bool nvs_recovery_required",
        )

        self.assertIn("usb_device_recovery_storage_init(", recovery)
        self.assertIn("firmware_update_process_recovery(true)", recovery)
        self.assertIn("usb_device_start_recovery();", recovery)
        for forbidden in (
            "nvs_flash_init",
            "audio_output_init",
            "config_storage_load",
            "sensor_bus_init",
            "ble_vario_init",
            "app_tasks_start",
        ):
            self.assertNotIn(forbidden, recovery)

    def test_recovery_storage_uses_only_zeroed_psram_for_the_lun(self) -> None:
        recovery_storage = body(
            USB,
            "esp_err_t usb_device_recovery_storage_init(",
            "static esp_err_t start_usb_device",
        )

        self.assertIn("initialize_storage_service(false);", recovery_storage)
        self.assertIn("tinyusb_msc_new_storage_psram", recovery_storage)
        self.assertIn("heap_caps_calloc(", recovery_storage)
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", recovery_storage)
        self.assertIn("RECOVERY_DISK_BYTES", recovery_storage)
        self.assertIn("RECOVERY_SECTOR_BYTES", recovery_storage)
        self.assertIn("seed_recovery_volume(progress_cb, progress_arg);", recovery_storage)
        self.assertIn("esp_vfs_fat_spiflash_mount_rw_wl(", recovery_storage)
        self.assertNotIn("create_msc_storage(", recovery_storage)
        self.assertNotIn("tinyusb_msc_new_storage_spiflash", recovery_storage)
        for forbidden in (
            "write_info_file",
            "write_setting_editor_file",
            "config_storage_load",
            "config_storage_save",
            "esp_vfs_fat_spiflash_format_cfg_rw_wl",
        ):
            self.assertNotIn(forbidden, recovery_storage)

    def test_recovery_usb_uses_unique_efuse_mac_serial(self) -> None:
        serial = body(
            USB,
            "static bool make_recovery_serial_number(void)",
            "static void tinyusb_device_event",
        )

        self.assertIn("esp_read_mac(mac, ESP_MAC_WIFI_STA)", serial)
        self.assertIn('"REC-%02X%02X%02X%02X%02X%02X"', serial)
        self.assertIn("esp_err_t usb_device_start_recovery(void);", USB_HEADER)

    def test_host_release_requires_a_real_drained_host_session(self) -> None:
        events = body(
            USB,
            "static void msc_storage_event(",
            "static esp_err_t initialize_storage_service",
        )
        wait = body(
            USB,
            "esp_err_t usb_device_wait_for_host_release(",
            "void usb_device_set_storage_mode_callbacks",
        )

        self.assertIn("storage_transition_from = usb_diagnostics.storage_owner", events)
        self.assertIn("storage_transition_from == USB_STORAGE_HOST_OWNED", events)
        self.assertIn("usb_diagnostics.host_release_count++", events)
        self.assertIn("current_release_count != release_count", wait)
        self.assertIn("owner == USB_STORAGE_APP_OWNED", wait)
        self.assertIn("pending_writes == 0U", wait)

    def test_recovery_waits_for_safe_eject_and_feeds_wdt(self) -> None:
        recovery = body(
            STARTUP,
            "static void run_recovery_mode(void)",
            "static bool nvs_recovery_required",
        )
        usb_start = recovery.index("usb_device_start_recovery();")
        release_wait = recovery.index("usb_device_wait_for_host_release(")
        update = recovery.index("firmware_update_process_recovery(true)")

        self.assertLess(usb_start, release_wait)
        self.assertLess(release_wait, update)
        self.assertEqual(1, recovery.count("firmware_update_process_recovery(true)"))
        self.assertIn("RECOVERY_STORAGE_RELEASE_WAIT_MS UINT32_C(100)", STARTUP)
        self.assertIn("feed_startup_watchdog();", recovery)
        self.assertGreaterEqual(recovery.count("system_io_external_power_present()"), 2)

    def test_recovery_power_off_uses_normal_policy_and_safe_cleanup(self) -> None:
        recovery = body(STARTUP, "static void run_recovery_mode(void)",
                        "static bool nvs_recovery_required")
        cleanup = body(STARTUP, "static esp_err_t recovery_release_storage(void)",
                       "static void run_recovery_mode(void)")
        self.assertIn("system_policy_init(&power_policy, &power_input)", recovery)
        self.assertIn("release_count, STARTUP_POWER_SAMPLE_PERIOD_MS)", recovery)
        self.assertIn("system_policy_step(&power_policy, &power_input, &power_actions)", recovery)
        self.assertIn("if (power_actions.request_power_off)", recovery)
        self.assertIn("recovery_stop(ESP_OK, NULL)", recovery)
        self.assertLess(cleanup.index("usb_device_stop()"),
                        cleanup.index("usb_device_recovery_storage_deinit()"))
        self.assertLess(cleanup.index("recovery_release_storage();"),
                        cleanup.index("app_tasks_run_safe_stop();"))

    def test_empty_eject_cleans_up_then_continues_normal_startup(self) -> None:
        recovery = body(STARTUP, "static void run_recovery_mode(void)",
                        "static bool nvs_recovery_required")
        empty = body(recovery, "if (ret == ESP_ERR_NOT_FOUND)",
                     "        feed_startup_watchdog();")
        self.assertIn("recovery_release_storage();", empty)
        self.assertIn("return;", empty)
        self.assertNotIn("esp_restart", empty)
        self.assertNotIn("usb_device_enable_msc", empty)
        self.assertIn("recovery_completed = true;", STARTUP)
        self.assertIn("else if (recovery_completed ||", STARTUP)

    def test_missing_input_is_checked_before_config_and_pending_confirmation(self) -> None:
        wrapper = body(UPDATE, "esp_err_t firmware_update_process_recovery(",
                       "esp_err_t firmware_update_process_normal_psram")
        self.assertLess(wrapper.index("usb_device_storage_begin_app_io"),
                        wrapper.index("stat(path, &file_info)"))
        self.assertLess(wrapper.index("usb_device_storage_end_app_io"),
                        wrapper.index("return ESP_ERR_NOT_FOUND"))
        self.assertIn("if (stat_error == ENOENT)", wrapper)
        self.assertLess(wrapper.index("return ESP_ERR_NOT_FOUND"),
                        wrapper.index("usb_device_recovery_storage_ready()"))
        self.assertLess(wrapper.index("return ESP_ERR_NOT_FOUND"),
                        wrapper.index("return process_update"))

    def test_recovery_cleanup_allows_normal_storage_reinitialization(self) -> None:
        cleanup = body(USB, "esp_err_t usb_device_recovery_storage_deinit(",
                       "bool usb_device_recovery_storage_ready(")
        self.assertLess(cleanup.index("tinyusb_msc_uninstall_driver()"),
                        cleanup.index("vSemaphoreDelete(storage_io_mutex)"))
        self.assertIn("storage_io_mutex = NULL;", cleanup)
        self.assertIn("msc_policy_mutex = NULL;", cleanup)
        self.assertIn("msc_exposure_enabled = false;", cleanup)
        self.assertIn("msc_exposure_requested = false;", cleanup)

    def test_recovery_ota_reuses_boot_authentication_path(self) -> None:
        process = body(
            UPDATE,
            "static esp_err_t process_update(",
            "static void confirmation_task",
        )
        recovery_wrapper = body(
            UPDATE,
            "esp_err_t firmware_update_process_recovery(",
            "static void confirmation_task",
        )

        self.assertIn("inspect_input_image(UPDATE_INPUT_NAME", process)
        self.assertIn("apply_update(&image_info)", process)
        self.assertIn("report_missing_input", process)
        self.assertIn("return ESP_ERR_NOT_FOUND;", process)
        self.assertIn("usb_device_recovery_storage_ready()", recovery_wrapper)
        self.assertIn(
            "return process_update(&psram_source_context, true, false, 0.0f, true);",
            recovery_wrapper,
        )
        self.assertIn(
            "esp_err_t firmware_update_process_recovery(bool external_power_present);",
            UPDATE_HEADER,
        )

if __name__ == "__main__":
    unittest.main()
