"""Run the real inline editor scripts with Node's built-in test runner."""
from pathlib import Path
import shutil
import subprocess
import unittest


class AudioSimBrowserTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "Node.js is required for browser-script tests")
    def test_inline_scripts_with_mock_serial(self):
        root = Path(__file__).resolve().parents[1]
        result = subprocess.run(
            [shutil.which("node"), "--test", "tests/test_audio_sim_browser.cjs"],
            cwd=root, capture_output=True, text=True, encoding="utf-8", timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
