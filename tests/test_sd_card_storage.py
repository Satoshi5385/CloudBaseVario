"""Exercise production SD lifecycle and startup task with fake I/O."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class SdCardStorageTests(unittest.TestCase):
    def test_initialization_and_failure_paths(self):
        source = (ROOT / "SRC/platform/sd_card_storage.c").read_text(encoding="utf-8")
        production = "\n".join(
            line for line in source.splitlines() if not line.startswith("#include")
        )
        startup = (ROOT / "SRC/app/startup.c").read_text(encoding="utf-8")
        startup = startup[startup.index("static void startup_sd_task("):
                          startup.index("static void post_peripheral_failure(")]
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)
            (temporary / "production_sd.inc").write_text(production, encoding="utf-8")
            (temporary / "production_startup_sd.inc").write_text(startup, encoding="utf-8")
            binary = temporary / "sd_card_test"
            compiled = subprocess.run(
                [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                 "-Werror", "-pedantic", "-I", str(temporary),
                 "-I", str(ROOT / "tests/host_stubs"), "-I", str(ROOT / "SRC"),
                 str(ROOT / "tests/test_sd_card_storage.c"), "-o", str(binary)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            tested = subprocess.run([str(binary)], capture_output=True, text=True, check=False)
            self.assertEqual(tested.returncode, 0, tested.stdout + tested.stderr)


if __name__ == "__main__":
    unittest.main()
