"""new and delete of the ABI 4 C++ SDK: sdk/src/rep4_new.cpp on the host, and
the application that uses them built and accepted by the validator, which
refuses every import."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from xtensa_toolchain import TOOLCHAIN

ROOT = Path(__file__).resolve().parent.parent


class Rep4NewTest(unittest.TestCase):
    def test_operators_on_a_fake_core(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = str(Path(temporary) / "rep4_new")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=undefined",
                            "-fno-exceptions", "-fno-rtti", "-I" + str(ROOT / "include"),
                            str(ROOT / "sdk/src/rep4_new.cpp"), str(ROOT / "tests/test_rep4_new.cpp"),
                            "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=30)

    def test_application_imports_nothing(self):
        env = dict(os.environ, PATH=str(TOOLCHAIN) + os.pathsep + os.environ["PATH"])
        with tempfile.TemporaryDirectory() as build:
            subprocess.run(["cmake", "-S", str(ROOT / "examples/rep4_cpp_elf"), "-B", build],
                           env=env, check=True, capture_output=True)
            subprocess.run(["cmake", "--build", build], env=env, check=True, capture_output=True)
            run = subprocess.run([sys.executable, str(ROOT / "tools/roundie_elf.py"), "inspect",
                                  str(Path(build) / "cpp.app.elf")],
                                 env=env, check=True, capture_output=True, text=True)
            report = json.loads(run.stdout)
            self.assertEqual(report["abi"], 4)
            # The application's checks of the heap are real only if the
            # compiler kept its calls: unused operators are not linked in.
            symbols = subprocess.run([str(TOOLCHAIN / "xtensa-esp-elf-nm"), str(Path(build) / "cpp.app.debug.elf")],
                                     check=True, capture_output=True, text=True).stdout.split()
            for operator in ("_Znwj", "_ZnwjRKSt9nothrow_t", "_ZnajRKSt9nothrow_t", "_ZdlPvj", "_ZdaPv"):
                self.assertIn(operator, symbols)


if __name__ == "__main__":
    unittest.main()
