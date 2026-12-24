import unittest
from pathlib import Path

from tests.worker_source import worker_function, worker_sources


ROOT = Path(__file__).resolve().parents[1]
DEFAULTS = (ROOT / "sdkconfig.defaults").read_text(encoding="utf-8")
STARTUP = (ROOT / "SRC/app/startup.c").read_text(encoding="utf-8")
TASKS = (ROOT / "SRC/app/app_tasks.c").read_text(encoding="utf-8")
WORKERS = worker_sources(
    "app_workers.c",
    "sensor_worker.c",
    "audio_worker.c",
    "shutdown_service.c",
    "safe_stop_service.c",
    "console_worker.c",
    "console_diagnostics.c",
)
BLE_WORKER = (ROOT / "SRC/app/ble_tx_worker.c").read_text(encoding="utf-8")
UPDATE = (ROOT / "SRC/platform/firmware_update.c").read_text(encoding="utf-8")
SERVICE = (ROOT / "SRC/platform/watchdog_service.c").read_text(encoding="utf-8")
POLICY = (ROOT / "SRC/domain/watchdog_recovery_policy.c").read_text(
    encoding="utf-8"
)
WORKFLOW = "\n".join(
    (
        (ROOT / ".github/workflows/build.yml").read_text(encoding="utf-8"),
        (ROOT / "ci/run_ci.sh").read_text(encoding="utf-8"),
    )
)


class WatchdogPolicyTests(unittest.TestCase):
    def test_product_watchdog_defaults_are_explicit(self) -> None:
        for setting in (
            "CONFIG_BOOTLOADER_WDT_ENABLE=y",
            "CONFIG_BOOTLOADER_WDT_TIME_MS=9000",
            "CONFIG_ESP_INT_WDT=y",
            "CONFIG_ESP_INT_WDT_TIMEOUT_MS=300",
            "CONFIG_ESP_TASK_WDT_EN=y",
            "CONFIG_ESP_TASK_WDT_INIT=y",
            "CONFIG_ESP_TASK_WDT_PANIC=y",
            "CONFIG_ESP_TASK_WDT_TIMEOUT_S=5",
            "CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0=y",
            "CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288",
            "CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT=y",
            "CONFIG_ESP_SYSTEM_PANIC_REBOOT_DELAY_SECONDS=0",
            "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y",
            "CONFIG_ESP_COREDUMP_MAX_TASKS_NUM=16",
            "CONFIG_ESP_COREDUMP_STACK_SIZE=2048",
        ):
            self.assertIn(setting, DEFAULTS)
        self.assertIn("CONFIG_FREERTOS_UNICORE=y", DEFAULTS)
        self.assertNotIn("CONFIG_ESP_INT_WDT_CHECK_CPU1=y", DEFAULTS)
        self.assertNotIn("CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1=y", DEFAULTS)
        self.assertIn(
            "# CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE is not set",
            DEFAULTS,
        )
        self.assertNotIn("CONFIG_ESP_COREDUMP_ENABLE_TO_NONE=y", DEFAULTS)
        self.assertIn("# CONFIG_ESP_COREDUMP_FLASH_NO_OVERWRITE is not set", DEFAULTS)
        self.assertIn("# CONFIG_ESP_COREDUMP_CAPTURE_DRAM is not set", DEFAULTS)

    def test_only_typed_watchdog_resets_are_auto_recovery_candidates(self) -> None:
        eligible = POLICY[
            POLICY.index("bool watchdog_recovery_reset_is_eligible") :
            POLICY.index("void watchdog_recovery_state_initialize")
        ]
        self.assertIn("WATCHDOG_RESET_TASK_WDT", eligible)
        self.assertIn("WATCHDOG_RESET_INTERRUPT_WDT", eligible)
        self.assertNotIn("WATCHDOG_RESET_OTHER_WDT", eligible)
        self.assertIn("watchdog_reset_count == 1U", POLICY)
        self.assertIn("WATCHDOG_BOOT_OTA_CONFIRMATION", POLICY)
        self.assertIn("WATCHDOG_RECOVERY_STABLE_PERIOD_MS", POLICY)

    def test_rtc_record_is_lightweight_and_power_on_gate_uses_decision(self) -> None:
        self.assertIn("RTC_NOINIT_ATTR watchdog_rtc_store_t", SERVICE)
        self.assertIn("watchdog_recovery_select_state(", SERVICE)
        self.assertIn("heartbeat_inverse", SERVICE)
        self.assertIn("current_diagnostics.previous_stage = retained_stage;", SERVICE)
        self.assertIn("current_diagnostics.suspected_actor = suspected;", SERVICE)
        self.assertIn("watchdog_service_begin_boot(ota_confirmation_boot,", STARTUP)
        self.assertIn("WATCHDOG_BOOT_REQUIRE_SW1", STARTUP)
        self.assertIn("watchdog_service_mark_user_confirmed();", STARTUP)
        self.assertNotIn("nvs_", SERVICE.lower())

    def test_critical_tasks_are_registered_but_communications_are_not(self) -> None:
        for actor in (
            "WATCHDOG_ACTOR_STARTUP",
            "WATCHDOG_ACTOR_STARTUP_PREP",
            "WATCHDOG_ACTOR_SENSOR",
            "WATCHDOG_ACTOR_AUDIO",
            "WATCHDOG_ACTOR_SYSTEM",
        ):
            self.assertIn(actor, STARTUP + TASKS + WORKERS)
        console = worker_function(WORKERS, "void app_console_worker_task")
        self.assertNotIn("watchdog_service_register_current", console)
        self.assertNotIn("watchdog_service_register_current", BLE_WORKER)

    def test_safe_stop_sw1_confirmation_clears_recovery_window(self) -> None:
        request = SERVICE[
            SERVICE.index("esp_err_t watchdog_service_request_safe_stop_resume") :
            SERVICE.index("void watchdog_service_update_active")
        ]
        self.assertIn("previous_stage() != WATCHDOG_STAGE_SAFE_STOP", request)
        self.assertLess(
            request.index("clear_recovery_attempts();"),
            request.index("watchdog_safe_stop_resume_arm("),
        )

    def test_resume_is_consumed_before_runtime_stage_is_reinitialized(self) -> None:
        boot = SERVICE[
            SERVICE.index("esp_err_t watchdog_service_begin_boot") :
            SERVICE.index("esp_err_t watchdog_service_register_current")
        ]
        self.assertLess(
            boot.index("watchdog_recovery_decide("),
            boot.index("watchdog_safe_stop_resume_consume("),
        )
        self.assertLess(
            boot.index("watchdog_safe_stop_resume_consume("),
            boot.index("initialize_runtime_record();"),
        )
        self.assertIn("current_diagnostics.boot_action = decision.action;", boot)

    def test_intentional_fatal_and_shutdown_paths_are_wdt_safe(self) -> None:
        self.assertIn(
            "unregister_critical_watchdog(WATCHDOG_ACTOR_SENSOR", WORKERS
        )
        self.assertIn(
            "unregister_critical_watchdog(WATCHDOG_ACTOR_AUDIO", WORKERS
        )
        shutdown_wait = WORKERS[
            WORKERS.index("static bool wait_for_shutdown_bits") :
            WORKERS.index("static void run_safe_stop_loop")
        ]
        self.assertIn("wait_ms > SHUTDOWN_WAIT_SLICE_MS", shutdown_wait)
        self.assertIn("wait_ms = SHUTDOWN_WAIT_SLICE_MS", shutdown_wait)
        self.assertIn("WATCHDOG_ACTOR_SYSTEM", shutdown_wait)
        self.assertIn("WATCHDOG_STAGE_SAFE_STOP", WORKERS)

    def test_ota_write_feeds_startup_watchdog(self) -> None:
        apply_update = UPDATE[
            UPDATE.index("static esp_err_t apply_update") :
            UPDATE.index("bool firmware_update_running_image_pending_verify")
        ]
        self.assertIn("esp_ota_write", apply_update)
        self.assertIn(
            "watchdog_service_feed(WATCHDOG_ACTOR_STARTUP)", apply_update
        )

    def test_startup_storage_progress_feeds_startup_watchdog(self) -> None:
        callback_start = STARTUP.index(
            "static void report_startup_storage_progress"
        )
        callback_end = STARTUP.index(
            "static bool nvs_recovery_required", callback_start
        )
        callback = STARTUP[callback_start:callback_end]
        storage_call = STARTUP.index("usb_device_storage_init(")

        self.assertIn("feed_startup_watchdog();", callback)
        self.assertIn(
            "report_startup_storage_progress, NULL",
            STARTUP[storage_call : storage_call + 240],
        )

    def test_diag_and_build_contract_cover_effective_configuration(self) -> None:
        self.assertIn('"WATCHDOG reset=%s action=%s', WORKERS)
        self.assertIn("CONFIG_ESP_TASK_WDT_PANIC 1", WORKFLOW)
        self.assertIn("CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH 1", WORKFLOW)
        self.assertIn("test_watchdog_recovery_policy", WORKFLOW)


if __name__ == "__main__":
    unittest.main()
