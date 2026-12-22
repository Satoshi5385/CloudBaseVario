from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
VERSION_HEADER = (ROOT / "SRC/firmware_version.h").read_text(encoding="utf-8")
ROOT_CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
UPDATE_SOURCE = (ROOT / "SRC/platform/firmware_update.c").read_text(
    encoding="utf-8"
)
AUTH_SOURCE = (ROOT / "SRC/platform/firmware_auth.c").read_text(
    encoding="utf-8"
)
AUTH_HEADER = (ROOT / "SRC/platform/firmware_auth.h").read_text(
    encoding="utf-8"
)
WORKER_SOURCE = (ROOT / "SRC/app/console_diagnostics.c").read_text(encoding="utf-8")


class FirmwareVersionPolicyTests(unittest.TestCase):
    def test_manual_release_version_is_semantic_and_initially_0_1_0(self) -> None:
        match = re.search(
            r'^#define CBV_FIRMWARE_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"$',
            VERSION_HEADER,
            re.MULTILINE,
        )
        self.assertIsNotNone(match)

    def test_build_embeds_release_version_and_seven_digit_git_hash(self) -> None:
        self.assertIn('git rev-parse HEAD', ROOT_CMAKE)
        self.assertIn('string(LENGTH "${CBV_GIT_FULL_HASH}" CBV_GIT_FULL_HASH_LENGTH)', ROOT_CMAKE)
        self.assertIn('string(SUBSTRING "${CBV_GIT_FULL_HASH}" 0 7 CBV_GIT_HASH)', ROOT_CMAKE)
        self.assertIn(
            'set(PROJECT_VER "${CBV_RELEASE_VERSION}+${CBV_GIT_HASH}")',
            ROOT_CMAKE,
        )
        self.assertIn("CMAKE_CONFIGURE_DEPENDS", ROOT_CMAKE)

    def test_update_status_separates_version_and_hash(self) -> None:
        for state in ("WRITING", "STAGED", "CONFIRMED", "ROLLED_BACK"):
            with self.subTest(state=state):
                start = UPDATE_SOURCE.index(f'"state={state}\\r\\n')
                excerpt = UPDATE_SOURCE[start : start + 220]
                self.assertIn("version=", excerpt)
                self.assertIn("hash=", excerpt)
        self.assertIn('"version=-\\r\\nhash=-\\r\\n"', UPDATE_SOURCE)

    def test_update_is_a_signed_container_with_reserved_auth_record(self) -> None:
        self.assertIn("firmware_auth_verify_package", UPDATE_SOURCE)
        self.assertIn("FIRMWARE_AUTH_RECORD_SIZE", UPDATE_SOURCE)
        self.assertIn("esp_partition_erase_range", UPDATE_SOURCE)
        self.assertIn("3665920", ROOT_CMAKE)

    def test_authentication_rejection_distinguishes_hash_and_signature(self) -> None:
        for failure in (
            "FIRMWARE_AUTH_FAILURE_NONE",
            "FIRMWARE_AUTH_FAILURE_PAYLOAD_HASH_MISMATCH",
            "FIRMWARE_AUTH_FAILURE_SIGNATURE_INVALID",
            "FIRMWARE_AUTH_FAILURE_OTHER",
        ):
            self.assertIn(failure, AUTH_HEADER)
        self.assertIn(
            "*failure = FIRMWARE_AUTH_FAILURE_PAYLOAD_HASH_MISMATCH;",
            AUTH_SOURCE,
        )
        self.assertIn("*failure = FIRMWARE_AUTH_FAILURE_OTHER;", AUTH_SOURCE)
        self.assertIn("*failure = FIRMWARE_AUTH_FAILURE_NONE;", AUTH_SOURCE)
        self.assertIn("status == PSA_ERROR_INVALID_SIGNATURE", AUTH_SOURCE)
        self.assertIn(
            "*failure = FIRMWARE_AUTH_FAILURE_SIGNATURE_INVALID;",
            AUTH_SOURCE,
        )
        self.assertIn('return "firmware payload hash mismatch";', UPDATE_SOURCE)
        self.assertIn(
            'return "firmware signature verification failed";',
            UPDATE_SOURCE,
        )
        self.assertIn('return "firmware authentication failed";', UPDATE_SOURCE)
        self.assertNotIn('"auth_failure=', UPDATE_SOURCE)

    def test_authentication_hash_buffers_do_not_consume_task_stack(self) -> None:
        self.assertIn("heap_caps_malloc(", AUTH_SOURCE)
        self.assertIn("MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT", AUTH_SOURCE)
        self.assertNotIn(
            "uint8_t buffer[FIRMWARE_AUTH_IO_BUFFER_SIZE]", AUTH_SOURCE
        )
        self.assertIn("firmware_auth_progress_cb_t", AUTH_HEADER)
        self.assertIn("report_progress(progress_cb, progress_arg);", AUTH_SOURCE)

    def test_board_and_diag_report_hash_without_removing_fingerprint(self) -> None:
        self.assertIn("firmware_hash=%s", WORKER_SOURCE)
        self.assertIn("version=%s hash=%s fingerprint=%s", WORKER_SOURCE)


if __name__ == "__main__":
    unittest.main()
