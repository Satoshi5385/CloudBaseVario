import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
STARTUP_SOURCE = (ROOT / "SRC/app/startup.c").read_text(encoding="utf-8")
WORKER_SOURCE = (ROOT / "SRC/app/system_worker.c").read_text(encoding="utf-8")


class LowVoltagePolicyTests(unittest.TestCase):
    def test_startup_gate_uses_safe_stop_before_services(self) -> None:
        gate = STARTUP_SOURCE.index("battery_power_startup_blocked(")
        safe_stop = STARTUP_SOURCE.index("app_tasks_run_safe_stop();", gate)
        sound = STARTUP_SOURCE.index("app_tasks_play_startup_sound(")
        storage = STARTUP_SOURCE.index("usb_device_storage_init(")
        update = STARTUP_SOURCE.index("firmware_update_process_boot(")
        workers = STARTUP_SOURCE.index("ret = app_tasks_start();")
        self.assertLess(gate, safe_stop)
        self.assertLess(safe_stop, sound)
        self.assertLess(safe_stop, storage)
        self.assertLess(safe_stop, update)
        self.assertLess(safe_stop, workers)

    def test_runtime_shutdown_is_raw_and_latched_through_storage(self) -> None:
        self.assertRegex(
            WORKER_SOURCE,
            re.compile(
                r"battery_power_shutdown_required\(\s*"
                r"snapshot\.external_power_present, snapshot\.battery_valid,\s*"
                r"snapshot\.battery_voltage_v\)",
                re.DOTALL,
            ),
        )
if __name__ == "__main__":
    unittest.main()
