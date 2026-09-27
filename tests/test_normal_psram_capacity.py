import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def constant(source: str, name: str) -> int:
    match = re.search(rf"^#define {name} (?:UINT32_C\()?([0-9a-fA-Fx]+)", source, re.M)
    if match is None:
        raise AssertionError(f"missing {name}")
    return int(match.group(1), 0)


class NormalPsramCapacityTests(unittest.TestCase):
    def test_largest_signed_update_coexists_with_generated_files(self) -> None:
        authentication = (ROOT / "SRC/platform/firmware_auth.h").read_text(
            encoding="utf-8"
        )
        service = (ROOT / "SRC/platform/usb_device_service.c").read_text(
            encoding="utf-8"
        )
        board_info = (ROOT / "SRC/domain/board_info.h").read_text(
            encoding="utf-8"
        )
        editor_size = (ROOT / "DOC/setting_editor.html").stat().st_size
        cluster_size = 4096
        disk_size = constant(service, "RECOVERY_DISK_BYTES")
        self.assertIn("#define SETTING_MAX_BYTES (32U * 1024U)", service)
        self.assertEqual(constant(service, "MC_DATA_MAX_BYTES"), 2048)
        self.assertEqual(constant(service, "UPDATE_RESULT_MAX_BYTES"), 2048)
        file_sizes = (
            constant(authentication, "FIRMWARE_AUTH_MAX_PAYLOAD_SIZE")
            + constant(authentication, "FIRMWARE_AUTH_HEADER_SIZE"),
            32 * 1024,  # setting.json bound
            2048,  # mc_data.json bound
            2048,  # UPDATE_RESULT.TXT bound
            constant(board_info, "BOARD_INFO_TEXT_CAPACITY"),
            editor_size,
        )
        allocated_bytes = sum(
            ((size + cluster_size - 1) // cluster_size) * cluster_size
            for size in file_sizes
        )
        # Leave 128 KiB for FAT tables, directories, and format overhead.
        self.assertLess(allocated_bytes + 128 * 1024, disk_size)


if __name__ == "__main__":
    unittest.main()
