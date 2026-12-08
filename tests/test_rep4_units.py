"""ABI 4 runtime building blocks as host unit tests under ASan/UBSan
(docs/device-services.md section 16): handles (T6), struct extension (T4)
and the event dispatcher (T8). Pure logic; the manager wiring is covered by
the ELF runtime tests."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

UNITS = {
    "handles": ("tests/test_rep4_handles.c", "components/roundie_elf/rep4_handles.c"),
    "struct": ("tests/test_rep4_struct.c", "components/roundie_elf/rep4_struct.c"),
    "events": ("tests/test_rep4_events.c", "components/roundie_elf/rep4_events.c"),
}


class Rep4UnitTests(unittest.TestCase):
    def run_unit(self, name):
        with tempfile.TemporaryDirectory() as temporary:
            for standard in ("c11", "c2x"):
                output = Path(temporary) / f"{name}-{standard}"
                subprocess.run(["cc", f"-std={standard}", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-pedantic",
                                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                "-I" + str(ROOT / "include"),
                                *(str(ROOT / source) for source in UNITS[name]), "-o", str(output)], check=True)
                subprocess.run([str(output)], check=True, timeout=60)

    def test_handles(self):
        self.run_unit("handles")

    def test_struct(self):
        self.run_unit("struct")

    def test_events(self):
        self.run_unit("events")


if __name__ == "__main__":
    unittest.main()
