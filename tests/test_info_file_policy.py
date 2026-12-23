from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
USB_SOURCE = (ROOT / "SRC/platform/usb_device_service.c").read_text(
    encoding="utf-8"
)
FILES = (ROOT / "SRC/platform/usb_generated_files.c").read_text(encoding="utf-8")
COMPONENT_CMAKE = (ROOT / "SRC/CMakeLists.txt").read_text(encoding="utf-8")
SDKCONFIG_DEFAULTS = (ROOT / "sdkconfig.defaults").read_text(encoding="utf-8")


class InfoFilePolicyTests(unittest.TestCase):
    def test_info_file_is_generated_on_psram_before_msc_exposure(self) -> None:
        creation = USB_SOURCE.split("static esp_err_t create_msc_storage(", 1)[1].split(
            "esp_err_t usb_device_storage_init(", 1
        )[0]
        self.assertLess(
            creation.index("ret = usb_files_write_info(NORMAL_MOUNT_PATH,"),
            creation.index("usb_diagnostics.normal_psram_ready = true;"),
        )

    def test_info_file_is_synced_and_marked_read_only(self) -> None:
        start = FILES.index("static esp_err_t write_read_only_file")
        end = FILES.index("static void read_running_firmware", start)
        writer = FILES[start:end]

        self.assertIn("generated_file_matches", writer)
        self.assertIn("if (matches)", writer)
        self.assertIn("f_chmod(fat_path, 0U, AM_RDO)", writer)
        self.assertIn("fflush(file) != 0", writer)
        self.assertIn("fsync(fileno(file)) != 0", writer)
        self.assertIn("f_chmod(fat_path, AM_RDO, AM_RDO)", writer)

    def test_generated_files_compare_and_write_in_bounded_chunks(self) -> None:
        comparison_start = FILES.index(
            "static esp_err_t generated_file_matches"
        )
        writer_end = FILES.index("static void read_running_firmware")
        writer = FILES[comparison_start:writer_end]

        self.assertIn(
            "#define GENERATED_FILE_IO_CHUNK_BYTES UINT32_C(4096)",
            FILES,
        )
        self.assertIn("fopen(vfs_path, \"rb\")", writer)
        self.assertIn("errno == ENOENT", writer)
        self.assertIn("ferror(file)", writer)
        self.assertIn("memcmp(generated_file_io_buffer", writer)
        self.assertIn("fgetc(file)", writer)
        self.assertIn("while (offset < content_length)", writer)
        self.assertIn("fwrite(contents + offset, 1U, chunk_size, file)", writer)
        self.assertNotIn("fwrite(contents, 1U, content_length, file)", writer)

    def test_generated_file_io_reports_progress_around_slow_operations(self) -> None:
        start = FILES.index("static esp_err_t write_read_only_file")
        end = FILES.index("static void read_running_firmware", start)
        writer = FILES[start:end]

        self.assertGreaterEqual(
            writer.count("report_storage_progress(progress_cb, progress_arg)"),
            10,
        )
        write = writer.index("fwrite(contents + offset, 1U, chunk_size, file)")
        flush = writer.index("fflush(file)")
        sync = writer.index("fsync(fileno(file))")
        self.assertIn("report_storage_progress", writer[:write])
        self.assertIn("report_storage_progress", writer[write:flush])
        self.assertIn("report_storage_progress", writer[flush:sync])
        self.assertIn("report_storage_progress", writer[sync:])

    def test_generated_file_read_and_write_failures_are_not_ignored(self) -> None:
        comparison_start = FILES.index(
            "static esp_err_t generated_file_matches"
        )
        writer_end = FILES.index("static void read_running_firmware")
        writer = FILES[comparison_start:writer_end]

        for failure in (
            "comparison open failed",
            "comparison read failed",
            "comparison close failed",
            "write failed",
            "flush failed",
            "sync failed",
            "close failed",
            "read-only attribute set failed",
        ):
            with self.subTest(failure=failure):
                self.assertIn(failure, writer)

    def test_info_file_failure_keeps_msc_unavailable(self) -> None:
        failure = USB_SOURCE.split("static esp_err_t create_msc_storage(", 1)[1].split(
            "esp_err_t usb_device_storage_init(", 1
        )[0]
        self.assertIn("ret = usb_files_write_info(NORMAL_MOUNT_PATH,", failure)
        self.assertIn("if (ret != ESP_OK) {\n        goto fail;", failure)
        self.assertIn("set_normal_msc_unavailable(ret);", failure)
        self.assertIn("return ret;", failure)

    def test_info_file_reports_running_firmware_authenticity(self) -> None:
        verifier = FILES[FILES.index("static void read_running_firmware"):
                         FILES.index("esp_err_t usb_files_write_info")]
        self.assertIn("firmware_authenticate_partition", verifier)
        self.assertIn("FIRMWARE_AUTH_UNKNOWN", verifier)
        self.assertIn("progress_arg) != ESP_OK", verifier)
        normal = FILES[FILES.index("esp_err_t usb_files_write_info"):
                       FILES.index("esp_err_t usb_files_write_recovery_info")]
        self.assertIn("read_running_firmware(", normal)
        self.assertIn("board_info_format(", normal)

    def test_recovery_info_is_generated_before_exposure_with_shared_writer(self) -> None:
        seed = USB_SOURCE[USB_SOURCE.index("static esp_err_t seed_recovery_volume("):
                          USB_SOURCE.index("static bool make_serial_number")]
        writer = FILES[FILES.index("esp_err_t usb_files_write_recovery_info("):
                       FILES.index("esp_err_t usb_files_write_editor")]
        self.assertIn("usb_files_write_recovery_info(RECOVERY_MOUNT_PATH", seed)
        self.assertNotIn("write_recovery_text_file(INFO_FILENAME", seed)
        self.assertIn("write_read_only_file(base_path, pdrv, INFO_FILENAME", writer)
        self.assertIn("board_identity_storage_load", writer)
        self.assertIn("board_info_format_recovery", writer)
        self.assertIn("read_running_firmware(", writer)
        self.assertNotIn("board_select_identity", writer)
        self.assertNotIn("nvs_flash_erase", writer)


class SettingEditorFilePolicyTests(unittest.TestCase):
    def test_editor_is_embedded_from_canonical_doc_file(self) -> None:
        self.assertIn(
            '"${CMAKE_SOURCE_DIR}/DOC/setting_editor.html"', COMPONENT_CMAKE
        )
        self.assertIn('RENAME_TO "setting_editor_html"', COMPONENT_CMAKE)
        self.assertIn("_binary_setting_editor_html_start", FILES)
        self.assertIn("_binary_setting_editor_html_end", FILES)

    def test_editor_is_generated_on_psram_before_msc_exposure(self) -> None:
        creation = USB_SOURCE.split("static esp_err_t create_msc_storage(", 1)[1].split(
            "esp_err_t usb_device_storage_init(", 1
        )[0]
        self.assertLess(
            creation.index("ret = usb_files_write_editor(NORMAL_MOUNT_PATH,"),
            creation.index("usb_diagnostics.normal_psram_ready = true;"),
        )

    def test_editor_uses_shared_read_only_synced_writer(self) -> None:
        writer = FILES[FILES.index("esp_err_t usb_files_write_editor("):]
        self.assertIn("SETTING_EDITOR_FILENAME", writer)
        self.assertIn("write_read_only_file", writer)

    def test_editor_failure_keeps_msc_unavailable(self) -> None:
        failure = USB_SOURCE.split("static esp_err_t create_msc_storage(", 1)[1].split(
            "esp_err_t usb_device_storage_init(", 1
        )[0]
        self.assertIn("ret = usb_files_write_editor(NORMAL_MOUNT_PATH,", failure)
        self.assertIn("if (ret != ESP_OK) {\n        goto fail;", failure)
        self.assertIn("set_normal_msc_unavailable(ret);", failure)
        self.assertIn("return ret;", failure)

    def test_long_filename_support_is_enabled(self) -> None:
        self.assertIn("CONFIG_FATFS_LFN_HEAP=y", SDKCONFIG_DEFAULTS)
        self.assertIn("CONFIG_FATFS_MAX_LFN=255", SDKCONFIG_DEFAULTS)


if __name__ == "__main__":
    unittest.main()
