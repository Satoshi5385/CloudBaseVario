"""Run production boot reconciliation and confirmation with fake OTA/FAT I/O."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "SRC/platform/firmware_update.c"
STARTUP = ROOT / "SRC/app/startup.c"
TEST = ROOT / "tests/test_firmware_update_psram_only.c"


def section(text: str, start: str, end: str) -> str:
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


class PsramOnlyUpdateTests(unittest.TestCase):
    def test_boot_and_pending_failures(self):
        source = SOURCE.read_text(encoding="utf-8")
        production = "\n".join((
            section(source, "static esp_err_t finish_pending_cleanup(",
                    "static esp_err_t discard_uncommitted_pending("),
            section(source, "static esp_err_t discard_uncommitted_pending(",
                    "static esp_err_t reconcile_pending_file("),
            section(source, "static esp_err_t reconcile_pending_file(",
                    "static esp_err_t apply_update("),
            section(source, "static esp_err_t process_update(",
                    "esp_err_t firmware_update_process_boot("),
            section(source, "esp_err_t firmware_update_process_boot(",
                    "esp_err_t firmware_update_process_recovery("),
            section(source, "esp_err_t firmware_update_process_recovery(",
                    "static void confirmation_task("),
            section(source, "static void confirmation_task(",
                    "esp_err_t firmware_update_begin_confirmation("),
        ))
        # A Flash BAD transition must not be hidden in an untested OTA branch.
        self.assertNotIn("move_state_file(", source)
        self.assertNotIn("firmware_file_move(active_source->state_mount_path,", source)
        self.assertEqual(source.count("UPDATE_BAD_NAME"), 3)
        boot = section(source, "esp_err_t firmware_update_process_boot(",
                       "esp_err_t firmware_update_process_recovery(")
        self.assertNotIn("UPDATE_INPUT_NAME", boot)
        self.assertNotIn("inspect_input_image", boot)
        startup = STARTUP.read_text(encoding="utf-8")
        self.assertIn(
            "update_diagnostics.state == FIRMWARE_UPDATE_STORAGE_BUSY ||",
            startup,
        )
        recovery = (ROOT / "SRC/app/startup_recovery.c").read_text(encoding="utf-8")
        self.assertIn("recovery pending-state cleanup failed", recovery)
        apply = section(source, "static esp_err_t apply_update(",
                        "bool firmware_update_running_image_pending_verify(")
        self.assertNotIn("move_input_file(", apply)
        self.assertIn("ret = write_pending_record(target, info);", apply)
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)
            (temporary / "production_update.inc").write_text(
                production, encoding="utf-8"
            )
            binary = temporary / "firmware_update_psram_only"
            compile_result = subprocess.run(
                [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                 "-Werror", "-I", str(temporary), str(TEST), "-o", str(binary)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(compile_result.returncode, 0,
                             compile_result.stdout + compile_result.stderr)
            run_result = subprocess.run(
                [str(binary)], capture_output=True, text=True, check=False,
            )
            self.assertEqual(run_result.returncode, 0,
                             run_result.stdout + run_result.stderr)


if __name__ == "__main__":
    unittest.main()
