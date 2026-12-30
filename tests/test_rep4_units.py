"""ABI 4 runtime building blocks as host unit tests under ASan/UBSan
(docs/device-services.md section 16): handles (T6), struct extension (T4),
the event dispatcher (T8), the service states and the core v1 state (negotiation, timers,
teardown of handles). Pure logic; the manager wiring is covered by the ELF
runtime tests."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

UNITS = {
    "handles": ("tests/test_rep4_handles.c", "components/roundie_elf/rep4_handles.c"),
    "struct": ("tests/test_rep4_struct.c", "components/roundie_elf/rep4_struct.c"),
    "events": ("tests/test_rep4_events.c", "components/roundie_elf/rep4_events.c"),
    "core": ("tests/test_rep4_core.c", "components/roundie_elf/rep4_core.c", "components/roundie_elf/rep4_events.c",
             "components/roundie_elf/rep4_handles.c"),
    "log_ring": ("tests/test_log_ring.c", "components/roundie_elf/log_ring.c"),
    "power": ("tests/test_rep4_power.c", "components/roundie_elf/power4_state.c"),
    "lease": ("tests/test_rep4_lease.c", "components/roundie_elf/power4_lease.c",
              "components/roundie_elf/display4_state.c"),
    "motion": ("tests/test_rep4_motion.c", "components/roundie_elf/motion4_state.c",
               "components/roundie_board/qmi8658.c", "components/roundie_elf/motion_sampler.c"),
    "random": ("tests/test_rep4_random.c", "components/roundie_elf/random4_state.c"),
    "deadline": ("tests/test_rep4_deadline.c", "components/roundie_elf/deadline4_state.c"),
    "audio": ("tests/test_rep4_audio.c", "components/roundie_elf/audio4_state.c"),
    "audio_in": ("tests/test_rep4_audio_in.c", "components/roundie_elf/audio_in4_state.c"),
    "input": ("tests/test_rep4_input.c", "components/roundie_elf/input4_state.c"),
    "draw": ("tests/test_rep4_draw.c", "components/roundie_elf/draw4_state.c"),
    "ui": ("tests/test_rep4_ui.c", "components/roundie_elf/ui4_state.c"),
    "setting": ("tests/test_setting_persist.c",),
    "transition": ("tests/test_transition.c", "components/roundie_power/transition.c"),
}


class Rep4UnitTests(unittest.TestCase):
    def run_unit(self, name):
        with tempfile.TemporaryDirectory() as temporary:
            for standard in ("c11", "c2x"):
                output = Path(temporary) / f"{name}-{standard}"
                subprocess.run(["cc", f"-std={standard}", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread",
                                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                "-I" + str(ROOT / "include"), "-I" + str(ROOT / "main"),
                                "-I" + str(ROOT / "components/roundie_elf/include"),
                                "-I" + str(ROOT / "components/roundie_board/include"),
                                "-I" + str(ROOT / "components/roundie_power/include"),
                                "-I" + str(ROOT / "components/roundie_audio/include"),
                                "-I" + str(ROOT / "components/roundie_app_ui/include"),
                                *(str(ROOT / source) for source in UNITS[name]), "-o", str(output)], check=True)
                subprocess.run([str(output)], check=True, timeout=60)

    def test_handles(self):
        self.run_unit("handles")

    def test_struct(self):
        self.run_unit("struct")

    def test_events(self):
        self.run_unit("events")

    def test_core(self):
        self.run_unit("core")

    def test_log_ring(self):
        self.run_unit("log_ring")

    def test_power(self):
        self.run_unit("power")

    def test_lease(self):
        self.run_unit("lease")

    def test_motion(self):
        self.run_unit("motion")

    def test_random(self):
        self.run_unit("random")

    def test_deadline(self):
        self.run_unit("deadline")

    def test_transition(self):
        self.run_unit("transition")

    def test_setting(self):
        self.run_unit("setting")

    def test_audio(self):
        self.run_unit("audio")

    def test_audio_in(self):
        self.run_unit("audio_in")

    def test_input(self):
        self.run_unit("input")

    def test_draw(self):
        self.run_unit("draw")

    def test_ui(self):
        self.run_unit("ui")


if __name__ == "__main__":
    unittest.main()
