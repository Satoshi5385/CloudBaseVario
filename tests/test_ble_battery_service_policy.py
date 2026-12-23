import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BLE_SOURCE = "\n".join(
    (ROOT / path).read_text(encoding="utf-8")
    for path in (
        "SRC/platform/ble_vario.c",
        "SRC/domain/battery_level.c",
        "SRC/domain/lk8ex1.c",
    )
)
BLE_HEADER = (ROOT / "SRC/platform/ble_vario.h").read_text(encoding="utf-8")
BATTERY_HEADER = (ROOT / "SRC/domain/battery_level.h").read_text(encoding="utf-8")
TASK_SOURCE = "\n".join(
    (ROOT / path).read_text(encoding="utf-8")
    for path in ("SRC/app/system_worker.c", "SRC/app/ble_tx_worker.c")
)
BLE_WORKER_SOURCE = (ROOT / "SRC/app/ble_tx_worker.c").read_text(
    encoding="utf-8"
)
SDKCONFIG_DEFAULTS = (ROOT / "sdkconfig.defaults").read_text(encoding="utf-8")


class BleBatteryServicePolicyTests(unittest.TestCase):
    def test_display_uses_30_second_minimum_and_holds_invalid(self) -> None:
        self.assertIn(
            "BATTERY_DISPLAY_UPDATE_INTERVAL_US INT64_C(30000000)",
            BATTERY_HEADER,
        )
        self.assertIn("battery_display_update(", BLE_SOURCE)
        self.assertIn("sample_voltage_v < state->window_min_voltage_v", BLE_SOURCE)
        self.assertIn("snapshot.battery_display_valid = battery_display_update(", TASK_SOURCE)
        self.assertIn("ble_battery_display_level(system, &next_level)", BLE_SOURCE)
        self.assertRegex(
            BLE_SOURCE,
            re.compile(
                r"if \(level_valid\) \{\s*"
                r"level_changed = battery_level_percent != next_level;\s*"
                r"battery_level_percent = next_level;",
                re.DOTALL,
            ),
        )

    def test_gatt_service_and_cccd_contract(self) -> None:
        self.assertIn("BATTERY_SERVICE_UUID UINT16_C(0x180F)", BLE_SOURCE)
        self.assertIn("BATTERY_LEVEL_UUID UINT16_C(0x2A19)", BLE_SOURCE)
        self.assertIn("BATTERY_LEVEL_STATUS_UUID UINT16_C(0x2BED)", BLE_SOURCE)
        self.assertRegex(
            BLE_SOURCE,
            re.compile(
                r"\.uuid = &battery_level_uuid\.u,.*?"
                r"\.flags = BLE_GATT_CHR_F_READ \| BLE_GATT_CHR_F_NOTIFY,.*?"
                r"\.val_handle = &battery_level_value_handle,",
                re.DOTALL,
            ),
        )
        self.assertRegex(
            BLE_SOURCE,
            re.compile(
                r"\.uuid = &battery_level_status_uuid\.u,.*?"
                r"\.flags = BLE_GATT_CHR_F_READ \| BLE_GATT_CHR_F_NOTIFY,",
                re.DOTALL,
            ),
        )
        self.assertIn("CONFIG_BT_NIMBLE_MAX_CCCDS=3", SDKCONFIG_DEFAULTS)
        self.assertIn("#if CONFIG_BT_NIMBLE_BAS_SERVICE", BLE_SOURCE)
        self.assertIn("ble_gatts_count_cfg(nus_services)", BLE_SOURCE)
        self.assertIn("ble_gatts_count_cfg(battery_services)", BLE_SOURCE)
        self.assertIn(
            "scan_response_fields.uuids16 = (ble_uuid16_t *) &battery_service_uuid;",
            BLE_SOURCE,
        )

    def test_battery_updates_do_not_require_nus_subscription(self) -> None:
        update = BLE_WORKER_SOURCE.index("ble_vario_update_battery(&system);")
        link = BLE_WORKER_SOURCE.index("ble_vario_get_nus_link(&link);", update)
        self.assertLess(update, link)
        self.assertIn("app_resources_copy_system(&system)", BLE_WORKER_SOURCE)
        self.assertIn("ble_gatts_chr_updated(status_handle);", BLE_SOURCE)
        self.assertIn("notify_status = status_changed && nimble_initialized", BLE_SOURCE)
        self.assertIn("notify_level = level_changed && nimble_initialized", BLE_SOURCE)
        self.assertIn("ble_gatts_chr_updated(level_handle);", BLE_SOURCE)

    def test_lk8ex1_rate_uses_independent_absolute_deadline(self) -> None:
        self.assertIn(
            "#define BATTERY_UPDATE_PERIOD_US INT64_C(1000000)",
            BLE_WORKER_SOURCE,
        )
        self.assertNotIn("BLE_TX_PERIOD_MS", BLE_WORKER_SOURCE)
        self.assertIn(
            "MICROSECONDS_PER_SECOND / (int64_t) rate_hz",
            BLE_WORKER_SOURCE,
        )
        self.assertEqual(1_000_000 // 1, 1_000_000)
        self.assertEqual(1_000_000 // 10, 100_000)
        self.assertEqual(1_000_000 // 50, 20_000)
        self.assertIn(
            "periods_elapsed = (now_us - deadline_us) / period_us;",
            BLE_WORKER_SOURCE,
        )
        self.assertIn(
            "deadline_us + (periods_elapsed + 1) * period_us",
            BLE_WORKER_SOURCE,
        )
        self.assertIn("ulTaskNotifyTake(", BLE_WORKER_SOURCE)
        self.assertIn("if (link_usable)", BLE_WORKER_SOURCE)
        self.assertIn("ble_nus_tx_next_refill_us", BLE_WORKER_SOURCE)
        self.assertNotIn("vTaskDelay(", BLE_WORKER_SOURCE)

    def test_gap_state_changes_wake_the_ble_tx_worker(self) -> None:
        self.assertIn("ble_vario_set_tx_wakeup_task", BLE_HEADER)
        self.assertIn("xTaskNotifyGive(tx_wakeup_task);", BLE_SOURCE)
        self.assertIn(
            "ble_vario_set_tx_wakeup_task(xTaskGetCurrentTaskHandle());",
            BLE_WORKER_SOURCE,
        )
        self.assertIn(
            "ble_vario_set_tx_wakeup_task(NULL);", BLE_WORKER_SOURCE
        )
        self.assertIn("previous_notify_rate_hz", BLE_WORKER_SOURCE)
        battery_update = BLE_WORKER_SOURCE.index("ble_vario_update_battery(&system);")
        lk8ex1_notify = BLE_WORKER_SOURCE.index("offer_lk8ex1(&tx_state")
        self.assertLess(battery_update, lk8ex1_notify)

    def test_tx_power_presets_cover_advertising_and_connections(self) -> None:
        self.assertIn(
            "config_revision != previous_config_revision", BLE_WORKER_SOURCE
        )
        self.assertIn(
            "ble_vario_apply_tx_power(config.bluetooth_tx_power)",
            BLE_WORKER_SOURCE,
        )
        connect = BLE_SOURCE.index("static void ble_authorize_link(")
        disconnect = BLE_SOURCE.index("static void ble_reject_link(")
        self.assertIn(
            "ble_vario_apply_tx_power(tx_power)", BLE_SOURCE[connect:disconnect]
        )

    def test_locked_reconnection_waits_for_encryption(self) -> None:
        connect = BLE_SOURCE.index("static void ble_handle_connect(")
        disconnect = BLE_SOURCE.index("static void ble_handle_disconnect(")
        encryption = BLE_SOURCE.index("case BLE_GAP_EVENT_ENC_CHANGE:")
        subscribe = BLE_SOURCE.index("case BLE_GAP_EVENT_SUBSCRIBE:")
        self.assertIn("case BLE_PAIRING_LINK_PENDING:", BLE_SOURCE[connect:disconnect])
        self.assertIn("ble_gap_security_initiate(handle)", BLE_SOURCE[connect:disconnect])
        self.assertIn(
            "ble_pairing_encryption_changed(handle, event->enc_change.status)",
            BLE_SOURCE[encryption:subscribe],
        )
        self.assertIn("BLE_GAP_REPEAT_PAIRING_IGNORE", BLE_SOURCE[encryption:subscribe])

    def test_lk8ex1_percent_uses_protocol_offset(self) -> None:
        self.assertIn(
            "#define LK8EX1_BATTERY_PERCENT_OFFSET UINT16_C(1000)",
            BLE_SOURCE,
        )
        self.assertIn(
            "LK8EX1_BATTERY_PERCENT_OFFSET +",
            BLE_SOURCE,
        )

    def test_lk8ex1_wire_format_is_not_extended(self) -> None:
        self.assertIn(
            '"LK8EX1,%s,%s,%s,%s,%s,"',
            BLE_SOURCE,
        )


if __name__ == "__main__":
    unittest.main()
