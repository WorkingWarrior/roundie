"""Dispatch gate v2 (docs/performance-tracing.md 10.9): firmware histogram
bins, the RE1 DISPATCH parser, histogram statistics and the gate decision."""
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import dispatch_gate  # noqa: E402
import roundie_dispatch  # noqa: E402


def histogram(values):
    bins = [0] * roundie_dispatch.BINS
    for value in values:
        bins[roundie_dispatch.roundie_bin(value)] += 1
    return {"count": len(values), "max_us": max(values), "sum_us": sum(values), "bins": bins}


def wire(values):
    h = histogram(values)
    return [h["count"], h["max_us"], h["sum_us"], [[i, n] for i, n in enumerate(h["bins"]) if n]]


def boot(callback_shift=0, latency_shift=0, seed=0, requirements=True, first=300):
    rng = random.Random(seed)
    runs = []
    for run in range(4):
        callbacks = [rng.randint(40, 200) + callback_shift for _ in range(3000)]
        latencies = [rng.randint(100, 1500) + latency_shift for _ in range(3000)]
        runs.append({"requirements": requirements, "dispatch": {"instance": run + 1, "first_us": first,
                                                                 "callback": histogram(callbacks),
                                                                 "latency": histogram(latencies)}})
    return {"runs": runs}


class FirmwareBins(unittest.TestCase):
    def test_c_module(self):
        with tempfile.TemporaryDirectory() as directory:
            executable = str(Path(directory) / "dispatch_hist")
            subprocess.run(["cc", "-std=gnu2x", "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=address,undefined",
                            "-I" + str(ROOT / "components/roundie_elf/include"), str(ROOT / "tests/test_dispatch_hist.c"),
                            str(ROOT / "components/roundie_elf/dispatch_hist.c"), "-o", executable], check=True)
            result = subprocess.run([executable], capture_output=True, text=True, check=True)
            self.assertIn("dispatch_hist ok", result.stdout)

    def test_python_bins_match_firmware_constants(self):
        header = (ROOT / "components/roundie_elf/include/roundie_dispatch_hist.h").read_text()
        self.assertIn(f"#define ROUNDIE_DISPATCH_BIN_US {roundie_dispatch.BIN_US}U", header)
        self.assertIn(f"#define ROUNDIE_DISPATCH_BINS {roundie_dispatch.BINS}U", header)


class Parser(unittest.TestCase):
    def test_round_trip(self):
        values = [10, 20, 20, 900, 5000]
        parsed = roundie_dispatch.parse({"instance": 4, "first_us": 77, "callback": wire(values),
                                         "latency": wire([1, 2])})
        self.assertEqual(parsed["instance"], 4)
        self.assertEqual(parsed["callback"]["bins"][2], 2)
        self.assertEqual(parsed["callback"]["bins"][511], 1)

    def test_rejects_inconsistent_replies(self):
        good = wire([10, 20])
        for bad in ([3, 20, 30, [[1, 1], [2, 1]]],      # count differs from the bins
                    [2, 5000, 30, [[1, 1], [2, 1]]],    # maximum outside the highest bin
                    [2, 20, 30, [[512, 2]]],            # bin out of range
                    [2, 20, 30, [[2, 1], [2, 1]]]):     # bin twice
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                roundie_dispatch.parse({"instance": 1, "first_us": 0, "callback": bad, "latency": good})


class Statistics(unittest.TestCase):
    def test_quantile_is_bin_upper_edge_capped_by_maximum(self):
        h = histogram(list(range(1000)))
        self.assertEqual(roundie_dispatch.quantile(h, 0.5), 504)   # 500th value 499 -> bin 62 -> 504
        self.assertEqual(roundie_dispatch.quantile(h, 1.0), 999)   # capped at the exact maximum
        overflow = histogram([10] * 998 + [6000, 9000])
        self.assertEqual(roundie_dispatch.quantile(overflow, 0.999), 9000)
        for q in (0.5, 0.99, 0.999):
            exact = sorted(range(1000))[max(1, -(-int(q * 1000) // 1)) - 1]
            self.assertLessEqual(roundie_dispatch.quantile(h, q) - exact, roundie_dispatch.BIN_US)
            self.assertGreaterEqual(roundie_dispatch.quantile(h, q), exact)

    def test_merge(self):
        merged = roundie_dispatch.merge([histogram([1, 2]), histogram([3000])])
        self.assertEqual((merged["count"], merged["max_us"], merged["sum_us"]), (3, 3000, 3003))


class Decision(unittest.TestCase):
    def test_critical_rank_matches_the_table(self):
        # Mann-Whitney one-sided 0.05, n1 = n2 = 10: critical U = 27.
        self.assertEqual(dispatch_gate.critical_rank(10, 10), 28)
        counts = dispatch_gate.mann_whitney_null(10, 10)
        total = sum(counts)
        self.assertLessEqual(sum(counts[:28]) / total, 0.05)
        self.assertGreater(sum(counts[:29]) / total, 0.05)

    def test_hodges_lehmann(self):
        estimate, lower, upper = dispatch_gate.hodges_lehmann(list(range(10)), [v + 5 for v in range(10)])
        self.assertEqual(estimate, 5)
        self.assertLess(lower, 5)
        self.assertGreater(upper, 5)

    def gate(self, candidate_shift=0, latency_shift=0, requirements=True, first=300):
        baseline = {"boots": [boot(seed=i) for i in range(10)]}
        candidate = {"boots": [boot(candidate_shift, latency_shift, seed=100 + i, requirements=requirements,
                                    first=first) for i in range(10)]}
        return dispatch_gate.decide(baseline, candidate)

    def test_equal_images_pass(self):
        self.assertEqual(self.gate()["gate"], "PASS")

    def test_large_shift_fails(self):
        result = self.gate(candidate_shift=40)
        self.assertEqual(result["gate"], "FAIL")
        self.assertEqual(result["relative"]["steady callback_mean_us"]["verdict"], "FAIL")

    def test_absolute_requirement_fails_even_without_shift(self):
        result = self.gate(requirements=False)
        self.assertEqual(result["gate"], "FAIL")
        self.assertEqual(len(result["absolute_failures"]), 10)

    def test_first_callback_limit(self):
        self.assertEqual(self.gate(first=1500)["gate"], "FAIL")

    def test_latency_limit(self):
        result = self.gate(latency_shift=1000)  # P99.9 about 2500 us > 2000 us
        self.assertTrue(result["absolute_failures"])

    def test_needs_ten_boots(self):
        with self.assertRaises(ValueError):
            dispatch_gate.decide({"boots": [boot()] * 9}, {"boots": [boot()] * 10})

    def test_inconclusive_band(self):
        # Spread wider than the tolerance: neither bound decides.
        result = dispatch_gate.relative(list(range(0, 100, 10)), [v + 3 for v in range(0, 100, 10)], 5)
        self.assertEqual(result["verdict"], "INCONCLUSIVE")


if __name__ == "__main__":
    unittest.main()


class Runner(unittest.TestCase):
    """run_dispatch_v2.bench_run's absolute requirements without a board."""

    def run_once(self, **changes):
        import argparse
        from unittest import mock
        sys.path.insert(0, str(ROOT / "tools" / "hardware_validation"))
        import run_dispatch_v2
        import run_rep4_diag
        with tempfile.TemporaryDirectory() as directory:
            runner = run_dispatch_v2.GateRunner(argparse.Namespace(port="link", log="hub.log", elf_dir="elf",
                                                                   report=str(Path(directory) / "r.json")))
            account = {"state": "UNLOADED", "error": "", "alloc": 0, "outstanding": 0, "over_budget": False,
                       "dropped": 0}
            account.update(changes)
            running = {"state": run_rep4_diag.STATES.index("RUNNING"), "instance": 7}
            histograms = {"instance": 7, "first_us": 100, "callback": histogram([50]), "latency": histogram([60])}
            with mock.patch.object(run_dispatch_v2, "RUN_S", 0), \
                    mock.patch.object(runner, "launch", return_value=(0, running)), \
                    mock.patch.object(runner, "stop_unload", return_value=({}, {}, 0.1)), \
                    mock.patch.object(runner, "accounting", return_value=account), \
                    mock.patch.object(runner, "dispatch", return_value=histograms):
                return runner.bench_run(1)["requirements"]

    def test_requirements(self):
        self.assertTrue(self.run_once())
        self.assertFalse(self.run_once(dropped=1))
        self.assertFalse(self.run_once(over_budget=True))
        self.assertFalse(self.run_once(outstanding=1))
        self.assertFalse(self.run_once(state="UNLOAD_BLOCKED"))
