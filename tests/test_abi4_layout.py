"""ABI 4 layout and header conformance (T1-T3, docs/device-services.md §16)."""
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]


class Abi4LayoutTests(unittest.TestCase):
    def test_layout_identical_on_every_target_and_header_matrix(self):
        run = subprocess.run([sys.executable, "-I", str(ROOT / "tests/abi4/check_abi4_layout.py")],
                             capture_output=True, text=True, timeout=300)
        print(run.stdout)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertNotIn("SKIPPED", run.stdout, "a target toolchain is missing")


if __name__ == "__main__":
    unittest.main()
