"""Exercise the production Flash MSC medium against a WL page-remap model."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "components" / "esp_tinyusb" / "storage_spiflash.c"
TEST = ROOT / "tests" / "test_storage_spiflash_wl_boundary.c"


class StorageSpiflashWlBoundaryTests(unittest.TestCase):
    def test_unaligned_read_write_and_errors(self):
        source = "\n".join(
            line for line in SOURCE.read_text(encoding="utf-8").splitlines()
            if not line.startswith("#include")
        )
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)
            (temporary / "production_flash.inc").write_text(source, encoding="utf-8")
            binary = temporary / "wl_boundary_test"
            compile_result = subprocess.run(
                [
                    os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Werror", "-pedantic", "-I", str(temporary), str(TEST),
                    "-o", str(binary),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                compile_result.returncode, 0,
                compile_result.stdout + compile_result.stderr,
            )
            run_result = subprocess.run(
                [str(binary)], capture_output=True, text=True, check=False,
            )
            self.assertEqual(
                run_result.returncode, 0,
                run_result.stdout + run_result.stderr,
            )


if __name__ == "__main__":
    unittest.main()
