import unittest
from pathlib import Path

from tests.worker_source import worker_function


ROOT = Path(__file__).resolve().parents[1]
TASK_SOURCE = (ROOT / "SRC/app/system_worker.c").read_text(encoding="utf-8")
FLIGHT_HEADER = (ROOT / "SRC/domain/flight_state.h").read_text(
    encoding="utf-8"
)
CONFIG_HEADER = (ROOT / "SRC/platform/config_storage.h").read_text(
    encoding="utf-8"
)


class AutoPowerOffPolicyTests(unittest.TestCase):
    def test_motion_thresholds_and_public_settings(self) -> None:
        self.assertIn(
            "#define FLIGHT_STATE_ALTITUDE_RANGE_M 5.0f",
            FLIGHT_HEADER,
        )
        self.assertIn("#define CONFIG_FORMAT_VERSION 1", CONFIG_HEADER)

    def test_system_task_uses_raw_shared_vario_and_normal_shutdown(self) -> None:
        system_task = worker_function(TASK_SOURCE, "void app_system_worker_task(void *context)")
        self.assertIn("app_resources_copy_vario(", system_task)
        self.assertIn("motion_policy_update(", system_task)
        self.assertIn("request_power_off(&snapshot);", system_task)
        self.assertNotIn("app_resources_apply_debug_vario", system_task)


if __name__ == "__main__":
    unittest.main()
