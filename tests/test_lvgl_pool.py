"""The LVGL built-in pool size against its measured peak (P1 heap audit)."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]

# docs/internal-heap-audit.md section 8 (0.3.213-lvmem, 2026-12-28): TLSF
# max_used over the watch faces, the launcher, the installed applications and
# the REP4 runner; usable pool 61,540 B of 65,536, so up to 3,996 B overhead.
MEASURED_PEAK = 34092
TLSF_OVERHEAD = 65536 - 61540
MARGIN = 1.25


def kconfig(path, name):
    values = [line.split("=", 1)[1] for line in path.read_text().splitlines() if line.startswith(name + "=")]
    return values


class LvglPoolTests(unittest.TestCase):
    def test_pool_set_once_in_the_common_defaults(self):
        values = kconfig(ROOT / "sdkconfig.defaults", "CONFIG_LV_MEM_SIZE_KILOBYTES")
        self.assertEqual(len(values), 1)
        others = list((ROOT / "components/roundie_board/boards").glob("*/sdkconfig.defaults"))
        others += [path for path in ROOT.glob("sdkconfig.*defaults") if path.name != "sdkconfig.defaults"]
        self.assertTrue(others)
        for path in others:
            self.assertEqual(kconfig(path, "CONFIG_LV_MEM_SIZE_KILOBYTES"), [], path.name)

    def test_pool_keeps_the_margin_above_the_measured_peak(self):
        kib = int(kconfig(ROOT / "sdkconfig.defaults", "CONFIG_LV_MEM_SIZE_KILOBYTES")[0])
        usable = kib * 1024 - TLSF_OVERHEAD
        self.assertGreaterEqual(usable, MEASURED_PEAK * MARGIN)

    def test_desktop_pool_matches_the_firmware(self):
        kib = kconfig(ROOT / "sdkconfig.defaults", "CONFIG_LV_MEM_SIZE_KILOBYTES")[0]
        match = re.search(r"#define\s+LV_MEM_SIZE\s+\((\d+) \* 1024\)", (ROOT / "platform/linux/lv_conf.h").read_text())
        self.assertIsNotNone(match)
        # Twice the firmware pool: 64-bit LVGL objects are about twice the size.
        self.assertEqual(int(match.group(1)), 2 * int(kib))


if __name__ == "__main__":
    unittest.main()
