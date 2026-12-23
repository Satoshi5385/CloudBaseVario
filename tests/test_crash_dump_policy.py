import csv
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
USB = (ROOT / "SRC/platform/usb_device_service.c").read_text(encoding="utf-8")
FILES = (ROOT / "SRC/platform/usb_generated_files.c").read_text(encoding="utf-8")
STARTUP = (ROOT / "SRC/app/startup_recovery.c").read_text(encoding="utf-8")
WORKERS = (ROOT / "SRC/app/console_diagnostics.c").read_text(encoding="utf-8")


class CrashDumpPolicyTests(unittest.TestCase):
    def test_partition_uses_unused_flash_without_moving_existing_entries(self) -> None:
        with (ROOT / "partitions.csv").open(encoding="utf-8", newline="") as stream:
            rows = {
                row[0].strip(): [field.strip() for field in row]
                for row in csv.reader(stream)
                if row and not row[0].startswith("#")
            }
        self.assertEqual(rows["board_data"][3:5], ["0xf20000", "0x1000"])
        self.assertEqual(
            rows["coredump"][1:5],
            ["data", "coredump", "0xf30000", "0x40000"],
        )
        self.assertLessEqual(0xF30000 + 0x40000, 0x1000000)

    def test_both_psram_volumes_export_before_msc_exposure(self) -> None:
        normal = USB[USB.index("static esp_err_t create_msc_storage(") :
                     USB.index("esp_err_t usb_device_storage_init(")]
        recovery = USB[USB.index("static esp_err_t seed_recovery_volume(") :
                       USB.index("static bool make_serial_number(")]
        self.assertIn("export_crash_files(NORMAL_MOUNT_PATH", normal)
        self.assertIn("export_crash_files(RECOVERY_MOUNT_PATH", recovery)
        self.assertLess(normal.index("export_crash_files("),
                        normal.index("normal_storage_active = true"))
        self.assertIn('"COREDUMP.BIN"', FILES)
        self.assertIn('"CRASH.TXT"', FILES)
        self.assertNotIn("esp_core_dump_image_erase", USB + FILES)

    def test_corrupt_missing_and_copy_failure_keep_diagnostics(self) -> None:
        exporter = FILES[FILES.index("usb_crash_export_t usb_files_export_crash("):
                         FILES.index("static void read_running_firmware(")]
        self.assertIn("esp_core_dump_image_check()", exporter)
        self.assertIn("USB_CRASH_DUMP_NONE", exporter)
        self.assertIn("USB_CRASH_DUMP_CORRUPT", exporter)
        self.assertIn("USB_CRASH_DUMP_READ_ERROR", exporter)
        self.assertIn("USB_CRASH_DUMP_COPY_ERROR", exporter)
        self.assertIn("write_read_only_file(", exporter)
        self.assertIn("This boot reset information may not describe", exporter)
        self.assertIn('"CRASH state=%s bytes=%"', STARTUP)
        self.assertIn('"CRASH state=%s bytes=%"', WORKERS)

    def test_binary_copy_is_bounded_and_not_saved_to_config_flash(self) -> None:
        copier = FILES[FILES.index("static esp_err_t copy_crash_dump("):
                       FILES.index("usb_crash_export_t usb_files_export_crash(")]
        self.assertIn("chunk > sizeof(generated_file_io_buffer)", copier)
        self.assertIn("esp_partition_read(partition, offset", copier)
        self.assertIn("f_chmod(fat_path, AM_RDO, AM_RDO)", copier)
        self.assertNotIn("CRASH_REPORT_FILENAME", USB)
        commit = USB[USB.index("static esp_err_t normal_commit_files("):
                     USB.index("static esp_err_t initialize_storage_service(")]
        self.assertNotIn("export_crash_files(", commit)


if __name__ == "__main__":
    unittest.main()
