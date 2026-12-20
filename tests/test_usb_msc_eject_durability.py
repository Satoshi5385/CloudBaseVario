import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MSC = (ROOT / "components/esp_tinyusb/tinyusb_msc.c").read_text(
    encoding="utf-8"
)
TINYUSB = (ROOT / "components/esp_tinyusb/tinyusb.c").read_text(
    encoding="utf-8"
)
USB_SERVICE = (ROOT / "SRC/platform/usb_device_service.c").read_text(
    encoding="utf-8"
)
SDKCONFIG_DEFAULTS = (ROOT / "sdkconfig.defaults").read_text(encoding="utf-8")


def function_body(source: str, signature: str, next_signature: str) -> str:
    start = source.index(signature)
    end = source.index(next_signature, start)
    return source[start:end]


class UsbMscEjectDurabilityTests(unittest.TestCase):
    def test_esp32s3_msc_transfer_buffer_is_4096_bytes(self) -> None:
        self.assertIn("CONFIG_TINYUSB_MSC_BUFSIZE=4096", SDKCONFIG_DEFAULTS)
        self.assertNotIn("CONFIG_TINYUSB_MSC_BUFSIZE=8192", SDKCONFIG_DEFAULTS)

    def test_write_runs_on_worker_and_drains_in_usb_task(self) -> None:
        write = function_body(
            MSC,
            "static void msc_storage_process_write(",
            "static void msc_storage_write_worker_task",
        )
        self.assertIn("usbd_defer_func(msc_storage_complete_write", write)
        self.assertNotIn("storage->deffered_writes--;", write)
        complete = function_body(
            MSC,
            "static void msc_storage_complete_write(",
            "static void msc_storage_process_write(",
        )
        self.assertIn("msc_device_complete_write", complete)
        self.assertNotIn("usbd_defer_func", complete)
        self.assertLess(
            complete.index("msc_device_complete_write"),
            complete.index("storage->deffered_writes--;"),
        )
        self.assertLess(
            complete.index("storage->deffered_writes--;"),
            complete.index("tusb_apply_requested_mount(storage)"),
        )

        worker = function_body(
            MSC,
            "static void msc_storage_write_worker_task",
            "static void msc_storage_stop_write_worker",
        )
        self.assertIn("ulTaskNotifyTake", worker)
        self.assertIn("msc_storage_process_write(storage);", worker)

        submit = function_body(
            MSC,
            "static inline esp_err_t msc_storage_write_sector_deferred",
            "static esp_err_t vfs_fat_format",
        )
        self.assertIn("xTaskNotifyGive(worker_handle);", submit)
        self.assertNotIn("usbd_defer_func", submit)
        self.assertIn("storage->deffered_writes != 0U", submit)

    def test_write_worker_lifecycle_is_owned_by_storage(self) -> None:
        create = function_body(
            MSC,
            "static esp_err_t msc_storage_new(",
            "/**\n * @brief Delete an MSC storage object",
        )
        delete = function_body(
            MSC,
            "static void msc_storage_delete",
            "/**\n * @brief Install the MSC driver",
        )
        self.assertIn("xTaskCreate(", create)
        self.assertIn("msc_storage_write_worker_task", create)
        self.assertIn("msc_storage_stop_write_worker(storage_obj);", create)
        self.assertIn("msc_storage_stop_write_worker(storage);", delete)
        self.assertIn("vSemaphoreDelete(storage->write_worker_stopped)", delete)

    def test_mount_request_freezes_host_io_and_defers_while_pending(self) -> None:
        request = function_body(
            MSC,
            "static esp_err_t msc_storage_request_mount(\n"
            "    msc_storage_obj_t *storage, "
            "tinyusb_msc_mount_point_t mount_point)\n{",
            "static void tusb_apply_requested_mount",
        )
        self.assertIn("storage->host_io_enabled = false;", request)
        self.assertIn("pending_writes = storage->deffered_writes;", request)
        self.assertIn("return ESP_ERR_NOT_FINISHED;", request)
        self.assertLess(
            request.index("storage->host_io_enabled = false;"),
            request.index("pending_writes = storage->deffered_writes;"),
        )

    def test_sync_and_eject_use_the_same_drain_boundary(self) -> None:
        eject = function_body(
            MSC,
            "bool tud_msc_start_stop_cb",
            "int32_t tud_msc_read10_cb",
        )
        scsi = function_body(
            MSC,
            "int32_t tud_msc_scsi_cb",
            "/*********************************************************************** TinyUSB MSC callbacks*/",
        )
        self.assertIn("msc_storage_request_mount", eject)
        self.assertIn("return false;", eject)
        self.assertLess(
            eject.index("msc_storage_sync_lun(lun)"),
            eject.index("TINYUSB_MSC_STORAGE_MOUNT_APP"),
        )
        self.assertLess(
            eject.index("TINYUSB_MSC_STORAGE_MOUNT_APP"),
            eject.index("p_msc_driver->dynamic.eject_cb("),
        )
        self.assertIn("TINYUSB_MSC_STORAGE_MOUNT_USB", eject)
        self.assertIn("SCSI_CODE_ASC_WRITE_FAULT", eject)
        self.assertIn("msc_storage_sync_lun(lun)", scsi)
        self.assertIn("ret = -1;", scsi)

    def test_usb_unmount_uses_drain_aware_mount_request(self) -> None:
        unmount = function_body(
            TINYUSB,
            "void tud_umount_cb",
            "#ifdef CONFIG_TINYUSB_SUSPEND_CALLBACK",
        )
        mount_all = function_body(
            MSC,
            "void msc_storage_mount_to_app(void)",
            "void msc_storage_mount_to_usb(void)",
        )
        self.assertIn("msc_storage_mount_to_app();", unmount)
        self.assertIn("msc_storage_request_mount", mount_all)
        self.assertIn("ESP_ERR_NOT_FINISHED", mount_all)

    def test_normal_eject_commits_settings_calibration_and_pairing_deletion(self) -> None:
        files = function_body(
            USB_SERVICE,
            "static esp_err_t normal_commit_files(bool safe_eject) {",
            "static esp_err_t normal_eject_commit(tinyusb_msc_storage_handle_t handle,\n"
            "                                      void *arg) {",
        )
        commit = function_body(
            USB_SERVICE,
            "static esp_err_t normal_eject_commit(tinyusb_msc_storage_handle_t handle,\n"
            "                                      void *arg) {",
            "static esp_err_t initialize_storage_service(",
        )
        self.assertIn('"setting.json"', files)
        self.assertIn('"mc_data.json"', files)
        self.assertNotIn("UPDATE.BIN", files)
        self.assertIn("ret = normal_commit_files(true);", commit)
        self.assertIn("normal_commit_files(false)", commit)
        self.assertIn("ret == ESP_OK && safe_eject && pairing_export_current", files)
        self.assertIn("ble_pairing_commit_deletion(NORMAL_PAIRING_PATH,", files)
        self.assertLess(
            commit.index("ret = normal_commit_files(true);"),
            commit.index("usb_diagnostics.durable_eject_count++"),
        )
        install = function_body(
            USB_SERVICE,
            "static esp_err_t initialize_storage_service(",
            "static esp_err_t create_msc_storage(",
        )
        self.assertIn("if (normal_mode)", install)
        self.assertIn("driver_config.eject_callback = normal_eject_commit", install)

    def test_pairing_export_is_tied_to_the_msc_handoff(self) -> None:
        mount = function_body(
            USB_SERVICE,
            "static void msc_storage_event(",
            "static esp_err_t normal_commit_files(",
        )
        self.assertIn("msc_exposure_enabled", mount)
        self.assertIn("storage_transition_from == USB_STORAGE_APP_OWNED", mount)
        self.assertIn("if (publish_pairing && !pairing_export_current)", mount)
        self.assertIn("ble_pairing_export_file(NORMAL_PAIRING_PATH,", mount)

    def test_usb_stop_saves_only_after_accepted_writes_and_app_mount(self) -> None:
        stop = function_body(
            USB_SERVICE,
            "esp_err_t usb_device_stop(void) {",
            "esp_err_t usb_device_enable_msc(void) {",
        )
        self.assertLess(
            stop.index("tinyusb_msc_stop_host_io("),
            stop.index("TINYUSB_MSC_STORAGE_MOUNT_APP"),
        )
        self.assertLess(
            stop.index("TINYUSB_MSC_STORAGE_MOUNT_APP"),
            stop.index("save_result = normal_stop_commit();", stop.index("if (owner ==")),
        )
        self.assertLess(
            stop.index("save_result = normal_stop_commit();", stop.index("if (owner ==")),
            stop.index("tinyusb_driver_uninstall();"),
        )
        self.assertIn("if (normal_stop_save_pending)", stop)

    def test_vbus_loss_retries_failed_flash_save(self) -> None:
        lifecycle = function_body(
            USB_SERVICE,
            "esp_err_t usb_device_update_vbus(void) {",
            "esp_err_t usb_device_stop(void) {",
        )
        self.assertIn("retry_stop_save = normal_stop_save_pending;", lifecycle)
        self.assertIn("if (!driver_ready && !retry_stop_save)", lifecycle)
        self.assertIn("return usb_device_stop();", lifecycle)

if __name__ == "__main__":
    unittest.main()
