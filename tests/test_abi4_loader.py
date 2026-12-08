"""ABI 4 loader gate (docs/device-services.md section 16, T5; freeze condition F2).

* The ABI 4 manifest parser and the ABI dispatch table, as a host unit test
  under ASan/UBSan.
* examples/rep4_probe_elf built with the pinned Xtensa GCC 15.2.0: accepted
  with zero imports and libgcc's __udivdi3 linked in; each negative variant
  refused for its own reason by both validators' entry point.
* The same source built for linux-x64.rep1 and checked by the x86-64 validator.

Compile and host checks only: nothing here runs an ABI 4 ELF on the board.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import roundie_elf
import roundie_native_app
from roundie_time import DeviceError

from xtensa_toolchain import TOOLCHAIN

VARIANTS = {1: "import:esp_restart", 2: "import:rep_abi_v3", 3: "ABI-version", 4: "manifest-core-required"}


def sanitized(output, *sources, defines=()):
    subprocess.run(["cc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    *defines, "-I" + str(ROOT / "include"),
                    "-I" + str(ROOT / "components/roundie_elf/include"),
                    *(str(source) for source in sources), "-o", str(output)], check=True)
    return output


def verdict(check, path):
    result = subprocess.run([str(check), str(path)], capture_output=True, text=True)
    if result.returncode == 0:
        return "OK"
    return result.stderr.strip().removeprefix("ELF rejected: ")


class Abi4LoaderTests(unittest.TestCase):
    def test_manifest_parser_and_abi_table(self):
        with tempfile.TemporaryDirectory() as temporary:
            test = sanitized(Path(temporary) / "manifest", ROOT / "tests/test_rep4_manifest.c",
                             ROOT / "components/roundie_elf/validate.c",
                             ROOT / "components/roundie_elf/validate_x86_64.c")
            subprocess.run([str(test)], check=True, timeout=20)

    def test_xtensa_probe_and_negative_variants(self):
        env = dict(os.environ, PATH=str(TOOLCHAIN) + os.pathsep + os.environ["PATH"])
        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary) / "probe"
            for variant in (0, *VARIANTS):
                subprocess.run(["cmake", "-S", str(ROOT / "examples/rep4_probe_elf"), "-B", str(build),
                                f"-DREP4_TEST_VARIANT={variant}"], env=env, check=True, capture_output=True)
                subprocess.run(["cmake", "--build", str(build)], env=env, check=True, capture_output=True)
                elf = build / "probe.app.elf"
                if variant == 0:
                    info = roundie_elf.inspect(elf)
                    self.assertEqual(info["abi"], 4)
                    self.assertEqual(info["imports"], 0)
                    symbols = subprocess.run([str(TOOLCHAIN / "xtensa-esp-elf-nm"), str(build / "probe.app.debug.elf")],
                                             capture_output=True, text=True, check=True).stdout.split("\n")
                    # The helper is inside the ELF, local, and nothing is undefined.
                    self.assertIn("t __udivdi3", "\n".join(line[9:] for line in symbols))
                    self.assertFalse([line for line in symbols if " U " in line])
                    continue
                with self.assertRaisesRegex(DeviceError, VARIANTS[variant]):
                    roundie_elf.inspect(elf)

    def test_x86_64_probe(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            check = sanitized(directory / "check", ROOT / "tools/validate_elf.c",
                              ROOT / "components/roundie_elf/validate.c",
                              ROOT / "components/roundie_elf/validate_x86_64.c",
                              defines=["-DROUNDIE_TARGET_LINUX_X64=1"])
            flags = [flag for flag in roundie_native_app.FLAGS if flag != "-Wl,--undefined=rep_abi_metadata"]
            for variant in (0, *VARIANTS):
                output = directory / f"probe-{variant}.so"
                subprocess.run(["cc", *flags, "-Wl,-e,rep_app_entry_v4", "-Wl,--undefined=rep4_manifest",
                                f"-DREP4_TEST_VARIANT={variant}", "-I" + str(ROOT / "include"),
                                str(ROOT / "examples/rep4_probe_elf/probe.c"), "-o", str(output)], check=True)
                self.assertEqual(verdict(check, output), "OK" if variant == 0 else VARIANTS[variant],
                                 f"variant {variant}")


if __name__ == "__main__":
    unittest.main()
