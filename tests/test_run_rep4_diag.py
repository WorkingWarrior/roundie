"""run_rep4_diag.py motion_recovery (QMI8658 NACK recovery) without a board."""
import argparse
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "hardware_validation"))
import run_rep4_diag  # noqa: E402


class FakeRunner(run_rep4_diag.Runner):
    """Runner whose board is a script: HEALTH uptimes, IMUNACK replies and
    the outcome of each motion cycle (checks, reclaim) by label."""

    def __init__(self, report, uptimes, inject_code=0, outcomes=None):
        super().__init__(argparse.Namespace(port="link", log="hub.log", elf_dir="elf", report=report))
        self.uptimes = list(uptimes)
        self.inject_code = inject_code
        self.outcomes = outcomes or {}
        self.operations = []
        self.cycles = []

    def install(self, elf, package_id, name):
        return 0.0

    def remove(self, package_id):
        self.operations.append(("remove", package_id))

    def rs1(self, operation, timeout=4.0):
        self.operations.append(("rs1", operation))
        if operation == "HEALTH":
            return 0, {"uptime_us": self.uptimes.pop(0)}
        return self.inject_code, {"code": self.inject_code}

    def motion_cycle(self, index, label="motion", informative=False):
        self.cycles.append((label, index, informative))
        checks, reclaim = self.outcomes.get(label, (True, True))
        self.record(f"{label}[{index}] checks", checks, informative=informative)
        self.record(f"{label}[{index}] reclaim", reclaim)


def results(runner):
    return {step["step"]: step["result"] for step in runner.report["steps"]}


class MotionRecoveryTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.report = str(Path(self.directory.name) / "r.json")
        sleep = mock.patch.object(run_rep4_diag.time, "sleep", lambda seconds: None)
        sleep.start()
        self.addCleanup(sleep.stop)
        self.addCleanup(self.directory.cleanup)

    def test_failed_checks_during_the_injection_are_informative(self):
        runner = FakeRunner(self.report, [10, 50_000_000], outcomes={"motion_nack": (False, True)})
        with mock.patch("builtins.print"):
            runner.motion_recovery(1, 2000)
        self.assertEqual(results(runner), {
            "motion install": "PASS", "motion_nack[0] inject": "PASS", "motion_nack[0] checks": "INFO",
            "motion_nack[0] reclaim": "PASS", "motion_after_nack[0] checks": "PASS",
            "motion_after_nack[0] reclaim": "PASS", "motion_nack[0] no reset": "PASS"})
        self.assertIn(("rs1", "IMUNACK 2000"), runner.operations)
        self.assertEqual(runner.cycles, [("motion_nack", 0, True), ("motion_after_nack", 0, False)])
        self.assertEqual(runner.operations[-1], ("remove", run_rep4_diag.MOTION_ID))

    def test_reclaim_during_the_injection_must_pass(self):
        runner = FakeRunner(self.report, [10, 50_000_000], outcomes={"motion_nack": (True, False)})
        with mock.patch("builtins.print"):
            runner.motion_recovery(1, 2000)
        self.assertEqual(results(runner)["motion_nack[0] reclaim"], "FAIL")

    def test_the_clean_cycle_after_the_injection_must_pass(self):
        runner = FakeRunner(self.report, [10, 50_000_000], outcomes={"motion_after_nack": (False, True)})
        with mock.patch("builtins.print"):
            runner.motion_recovery(1, 2000)
        self.assertEqual(results(runner)["motion_after_nack[0] checks"], "FAIL")

    def test_a_reset_fails(self):
        runner = FakeRunner(self.report, [90_000_000, 4_000_000])
        with mock.patch("builtins.print"):
            runner.motion_recovery(1, 2000)
        self.assertEqual(results(runner)["motion_nack[0] no reset"], "FAIL")

    def test_a_refused_injection_fails_and_runs_no_cycle(self):
        runner = FakeRunner(self.report, [10, 20], inject_code=1)
        with mock.patch("builtins.print"):
            runner.motion_recovery(2, 2000)
        self.assertEqual(results(runner)["motion_nack[0] inject"], "FAIL")
        self.assertEqual(runner.cycles, [])
        self.assertEqual(runner.operations[-1], ("remove", run_rep4_diag.MOTION_ID))


class TrendTests(unittest.TestCase):
    def verdict(self, series):
        return run_rep4_diag.trend(series)["verdict"]

    def test_stable_series_and_one_time_steps_pass(self):
        self.assertEqual(self.verdict([200000] * 21), "stable")
        self.assertEqual(self.verdict([200000] * 7 + [199936] * 7 + [199872] * 7), "stable")
        noisy = [200000, 200000, 199984, 200000, 200016, 200000, 199984] * 3
        self.assertEqual(self.verdict(noisy), "stable")

    def test_injected_small_leaks_are_found(self):
        steady = [200000 - 32 * cycle for cycle in range(21)]
        self.assertLessEqual(max(steady) - min(steady), 2048)  # the spread check misses it
        self.assertEqual(self.verdict(steady), "leak")
        self.assertEqual(self.verdict([200000 - 100 * (cycle // 5) for cycle in range(21)]), "leak")

    def test_too_few_cycles_are_not_judged(self):
        self.assertEqual(self.verdict([200000 - 500 * cycle for cycle in range(20)]), "insufficient")


class LostOrLeakedTests(unittest.TestCase):
    """An injected loss or leak in the unload status fails the run."""

    def stop_unload(self, **counters):
        with tempfile.TemporaryDirectory() as directory:
            runner = run_rep4_diag.Runner(argparse.Namespace(port="link", log="hub.log", elf_dir="elf",
                                                             report=str(Path(directory) / "r.json")))
            states = iter([{"state": 9}, {"state": 3, **counters}])
            with mock.patch.multiple(runner, control=lambda *arguments: None,
                                     wait_state=lambda *arguments: next(states),
                                     status=lambda: {"ops": counters.get("ops", 0)}), mock.patch("builtins.print"), \
                    mock.patch.object(run_rep4_diag.time, "sleep", lambda seconds: None), \
                    mock.patch.object(run_rep4_diag.time, "monotonic", side_effect=range(0, 1000, 4)):
                runner.stop_unload(7)
            return results(runner)

    def test_clean_unload_records_nothing(self):
        self.assertEqual(self.stop_unload(dropped=0, leaked=0), {})

    def test_injected_loss_and_leak_fail(self):
        self.assertEqual(self.stop_unload(dropped=1, leaked=0), {"instance 7 lost or leaked": "FAIL"})
        self.assertEqual(self.stop_unload(dropped=0, leaked=1), {"instance 7 lost or leaked": "FAIL"})
        # A detached operation that never ends.
        self.assertEqual(self.stop_unload(dropped=0, leaked=0, ops=1), {"instance 7 lost or leaked": "FAIL"})


class MotionCycleLabelTests(unittest.TestCase):
    """The real motion_cycle with a board that gives no samples (as under an
    injected NACK): the checks fail, informative only when asked."""

    def run_cycle(self, driver_log="", **options):
        with tempfile.TemporaryDirectory() as directory:
            runner = run_rep4_diag.Runner(argparse.Namespace(port="link", log="hub.log", elf_dir="elf",
                                                             report=str(Path(directory) / "r.json")))
            unloaded = {key: 0 for key in ("alloc", "alloc_peak", "before", "relocated", "during", "after",
                                           "callback_max_us", "latency_max_us", "over_budget", "coalesced",
                                           "dropped", "leaked", "rejected", "load_us", "unload_us", "init_us", "suspend_us",
                                           "resume_us", "shutdown_us", "events", "ticks")}
            unloaded.update(state=0, resources=[1, 1, 0, 0], error="")
            states = iter([{"state": 9}, {"state": 3}])
            with mock.patch.multiple(runner, launch=lambda package_id: (0, {"instance": 7}),
                                     wait_log=lambda *arguments: None, control=lambda *arguments: None,
                                     wait_state=lambda *arguments: next(states),
                                     report_file=lambda *arguments: {"instance": "7", "done": "1", "fail": "3",
                                                                     "pass": "0", "phase": "2"},
                                     stop_unload=lambda instance: ({"state": 11}, unloaded, 0.1),
                                     log_since=lambda offset: driver_log), \
                    mock.patch("builtins.print"), mock.patch.object(run_rep4_diag.time, "sleep", lambda seconds: None):
                runner.motion_cycle(0, **options)
            self.steps = runner.report["steps"]
            return results(runner)

    def test_checks_fail_by_default(self):
        self.assertEqual(self.run_cycle(), {"motion[0] checks": "FAIL", "motion[0] reclaim": "PASS",
                                            "motion[0] gyro start": "INFO", "motion[0] gyro fill": "INFO"})

    def test_checks_are_informative_when_asked(self):
        self.assertEqual(self.run_cycle(label="motion_nack", informative=True),
                         {"motion_nack[0] checks": "INFO", "motion_nack[0] reclaim": "PASS",
                          "motion_nack[0] gyro start": "INFO", "motion_nack[0] gyro fill": "INFO"})

    def test_gyro_start_counts_held_outputs_and_released_locks(self):
        driver_log = ("I (1) qmi8658: QMI8658 start: released a stale lock, STATUSINT 0x03 STATUS0 0x01 stamp 250\n"
                      "I (2) qmi8658: QMI8658 run (stop): 1 outputs held for the gyroscope start\n"
                      "I (3) qmi8658: QMI8658 run (restart): 2 outputs held for the gyroscope start\n")
        self.run_cycle(driver_log=driver_log)
        step = [step for step in self.steps if step["step"] == "motion[0] gyro start"][0]
        self.assertEqual((step["held_outputs"], step["stale_locks_released"], step["passed"]), (3, 1, False))
        self.run_cycle()
        step = [step for step in self.steps if step["step"] == "motion[0] gyro start"][0]
        self.assertEqual((step["held_outputs"], step["stale_locks_released"], step["passed"]), (0, 0, True))

    def test_gyro_fill_records_the_driver_line(self):
        line = "first at read 3, 120 us after settling, held 1, block 01 03 00 08 00 00 00 00 0000 0000 1000 8000 8000 8000"
        driver_log = f"W (4) qmi8658: QMI8658 run (stop): 20 outputs with gyro 0x8000, {line}\n"
        self.run_cycle(driver_log=driver_log)
        step = [step for step in self.steps if step["step"] == "motion[0] gyro fill"][0]
        self.assertEqual((step["fill_outputs"], step["fill_lines"], step["passed"]), (20, [line], False))
        self.run_cycle()
        step = [step for step in self.steps if step["step"] == "motion[0] gyro fill"][0]
        self.assertEqual((step["fill_outputs"], step["fill_lines"], step["passed"]), (0, [], True))


if __name__ == "__main__":
    unittest.main()
