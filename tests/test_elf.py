"""Production preflight and manager with mock IDF/loader, under ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import roundie_elf

ROOT = Path(__file__).resolve().parents[1]
from xtensa_toolchain import TOOLCHAIN


SHORT_LIMIT = 700


class ElfTests(unittest.TestCase):
    def test_validation_lifecycle_and_target_sdk_layout(self):
        with tempfile.TemporaryDirectory() as temporary:
            env = dict(os.environ, PATH=str(TOOLCHAIN) + os.pathsep + os.environ["PATH"])
            probe = str(Path(temporary) / "probe")
            subprocess.run(["cmake", "-S", str(ROOT / "examples/rep4_probe_elf"), "-B", probe,
                            "-DREP4_TEST_VARIANT=0"], env=env, check=True, capture_output=True)
            subprocess.run(["cmake", "--build", probe], env=env, check=True, capture_output=True)
            self.assertEqual(roundie_elf.inspect(Path(probe) / "probe.app.elf")["abi"], 4)
            executable = str(Path(temporary) / "tests")
            subprocess.run(["cc", "-std=gnu2x", "-Wall", "-Wextra", "-Werror", "-g",
                            "-fsanitize=address,undefined", "-pthread",
                            # ABI 4 accepts pointers into the callback's real stack
                            # (section 4.4); ASan's fake stack would move locals to the heap.
                            "--param=asan-use-after-return=0",
                            "-I" + str(ROOT / "tests/elf_mocks"), "-I" + str(ROOT / "include"),
                            "-I" + str(ROOT / "components/roundie_elf/include"),
                            "-I" + str(ROOT / "components/roundie_platform/include"),
                            "-I" + str(ROOT / "components/roundie_platform/idf"),
                            "-I" + str(ROOT / "components/roundie_app_ui/include"),
                            "-I" + str(ROOT / "components/roundie_audio/include"),
                            str(ROOT / "tests/test_elf.c"), str(ROOT / "components/roundie_elf/validate.c"),
                            str(ROOT / "components/roundie_elf/storage4.c"),
                            str(ROOT / "components/roundie_elf/power4.c"),
                            str(ROOT / "components/roundie_elf/power4_state.c"),
                            str(ROOT / "components/roundie_elf/power4_lease.c"),
                            str(ROOT / "components/roundie_elf/display4.c"),
                            str(ROOT / "components/roundie_elf/display4_state.c"),
                            str(ROOT / "components/roundie_elf/random4.c"),
                            str(ROOT / "components/roundie_elf/random4_state.c"),
                            str(ROOT / "components/roundie_elf/deadline4.c"),
                            str(ROOT / "components/roundie_elf/deadline4_state.c"),
                            str(ROOT / "components/roundie_elf/motion4.c"),
                            str(ROOT / "components/roundie_elf/motion4_state.c"),
                            str(ROOT / "components/roundie_elf/audio4.c"),
                            str(ROOT / "components/roundie_elf/audio4_state.c"),
                            str(ROOT / "components/roundie_elf/audio_in4.c"),
                            str(ROOT / "components/roundie_elf/audio_in4_state.c"),
                            str(ROOT / "components/roundie_storage/bounded_io.c"),
                            "-I" + str(ROOT / "components/roundie_storage/include"),
                            # Small quotas so the storage tests reach them.
                            "-DCONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES=10000",
                            "-DCONFIG_ROUNDIE_REP4_STORAGE_FILES=4",
                            # Holds the storage worker at a chosen point.
                            "-DTEST_ELF_WRAP_IO", "-Wl,--wrap=roundie_io_opendir", "-Wl,--wrap=roundie_elf_op_finish",
                            "-o", executable], check=True)
            subprocess.run([executable, str(Path(probe) / "probe.app.elf")], check=True, timeout=20)
            subprocess.run([executable, str(Path(probe) / "probe.app.elf"), "struct-size"], check=True,
                           timeout=20)
            staging = str(Path(temporary) / "staging")
            staging_command = ["cc", "-std=gnu2x", "-Wall", "-Wextra", "-Werror", "-g",
                            "-fsanitize=address,undefined", "-ffunction-sections", "-Wl,--gc-sections",
                            "-DCONFIG_ROUNDIE_DEV_PACKAGES=1",
                            "-I" + str(ROOT / "main"),
                            '-DDEVELOPMENT_DIRECTORY="' + str(Path(temporary) / "dev") + '"',
                            "-I" + str(ROOT / "tests/elf_mocks"), "-I" + str(ROOT / "tests/ota_mocks"),
                            "-I" + str(ROOT / "include"), "-I" + str(ROOT / "components/roundie_elf/include"),
                            "-I" + str(ROOT / "components/roundie_ota/include"),
                            "-I" + str(ROOT / "components/roundie_packages/include"),
                            "-I" + str(ROOT / "components/roundie_watchface/include"),
                            "-I" + str(ROOT / "components/roundie_app_ui/include"),
                            "-I" + str(ROOT / "components/roundie_boot_guard/include"),
                            "-I" + str(ROOT / "components/roundie_storage_mode/include"),
                            "-I" + str(ROOT / "components/roundie_storage/include"),
                            "-I" + str(ROOT / "components/roundie_platform/include"),
                            "-I" + str(ROOT / "platform/linux/include"), "-pthread",
                            str(ROOT / "components/roundie_storage_mode/storage_mode.c"),
                            str(ROOT / "tests/test_elf_development.c"), str(ROOT / "main/app_runtime.c"),
                            str(ROOT / "components/roundie_storage/bounded_io.c"),
                            str(ROOT / "components/roundie_storage/claim.c"),
                            str(ROOT / "components/roundie_elf/validate.c"),
                            str(ROOT / "components/roundie_ota/ota_protocol.c"), "-lcrypto"]
            subprocess.run([*staging_command, "-o", staging], check=True)
            subprocess.run([staging, str(Path(probe) / "probe.app.elf")], check=True, timeout=10)
            # Substituted VFS: the same harness with every bounded call cut to
            # SHORT_LIMIT bytes, then EOF inside a 4 KiB chunk of the
            # development ELF read (read_candidate) on a larger ELF.
            diag = str(Path(temporary) / "diag")
            subprocess.run(["cmake", "-S", str(ROOT / "examples/rep4_diag_elf"), "-B", diag], env=env,
                           check=True, capture_output=True)
            subprocess.run(["cmake", "--build", diag], env=env, check=True, capture_output=True)
            vfs = str(Path(temporary) / "staging-vfs")
            subprocess.run([*staging_command, "-I" + str(ROOT / "tests"), "-DROUNDIE_IO_READ=fake_read",
                            "-DROUNDIE_IO_WRITE=fake_write", "-DFAKE_VFS_SHORT=" + str(SHORT_LIMIT),
                            str(ROOT / "tests/fake_vfs.c"), "-o", vfs], check=True)
            subprocess.run([vfs, str(Path(probe) / "probe.app.elf"), str(Path(diag) / "rep4_diag.app.elf")],
                           check=True, timeout=20)
            policy = str(Path(temporary) / "policy")
            subprocess.run(["cc", "-std=gnu2x", "-Wall", "-Wextra", "-Werror", "-g",
                            "-fsanitize=address,undefined", "-ffunction-sections", "-Wl,--gc-sections",
                            "-DCONFIG_ROUNDIE_APP_RUNTIME=1",
                            "-I" + str(ROOT / "tests/ota_mocks"),
                            "-I" + str(ROOT / "components/roundie_ota/include"),
                            "-I" + str(ROOT / "components/roundie_boot_guard/include"),
                            "-I" + str(ROOT / "components/roundie_storage/include"), "-I" + str(ROOT / "main"),
                            "-I" + str(ROOT / "components/roundie_platform/include"),
                            "-I" + str(ROOT / "platform/linux/include"), "-pthread", str(ROOT / "tests/io_worker_stub.c"),
                            str(ROOT / "components/roundie_storage/claim.c"),
                            str(ROOT / "tests/test_runtime_policy.c"), "-o", policy], check=True)
            subprocess.run([policy], check=True, timeout=10)
            variant = str(Path(temporary) / "variant")
            for number, reason in ((1, "import:esp_restart"), (2, "import:rep_abi_v3"), (3, "ABI-version")):
                subprocess.run(["cmake", "-S", str(ROOT / "examples/rep4_probe_elf"), "-B", variant,
                                f"-DREP4_TEST_VARIANT={number}"], env=env, check=True, capture_output=True)
                subprocess.run(["cmake", "--build", variant], env=env, check=True, capture_output=True)
                with self.assertRaisesRegex(roundie_elf.DeviceError, reason):
                    roundie_elf.inspect(Path(variant) / "probe.app.elf")
            for number in (0, 1, 2):
                path = Path(temporary) / f"probe-{number}.elf"
                subprocess.run([str(TOOLCHAIN / "xtensa-esp32s3-elf-gcc"), "-std=c11", "-Os", "-fPIC",
                                "-fno-builtin", "-nostdlib", "-shared", "-mlongcalls", "-fvisibility=hidden",
                                "-Wl,-e,rep_app_entry_v4", "-Wl,--undefined=rep4_manifest",
                                f"-DREP_COMPAT_PROBE={number}", "-I" + str(ROOT / "include"),
                                str(ROOT / "tests/elf_compat_probe.c"), "-o", str(path)], check=True)
                with self.assertRaisesRegex(roundie_elf.DeviceError, "import:|TLS|unsupported-relocation") as rejected:
                    roundie_elf.inspect(path)
                print(f"Xtensa compatibility probe {number}: {rejected.exception}")

if __name__ == "__main__":
    unittest.main()
