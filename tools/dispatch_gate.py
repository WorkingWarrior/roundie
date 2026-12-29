#!/usr/bin/env python3
"""Decision of the dispatch regression gate v2 (docs/performance-tracing.md
section 10.9) from two run_dispatch_v2.py reports: baseline and candidate.

Per boot and phase (cold: run 1; steady: runs 2-4 pooled) the histogram
statistics are computed; the absolute limits must hold on every candidate
boot; for each metric with a tolerance, the Hodges-Lehmann shift (candidate
minus baseline) of the per-boot values and its exact one-sided 95 %
Mann-Whitney bounds decide PASS, FAIL or INCONCLUSIVE.
"""
import argparse
import json
import sys
from math import comb
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import roundie_dispatch  # noqa: E402

# Section 10.9 limits; the first-callback limit is the per-event duration
# limit (callback P99.9), applied to the single first callback of each load.
LIMITS = {"callback_p999_us": 1000, "latency_max_us": 14000, "latency_p999_us": 2000, "callback_mean_us": 143,
          "first_callback_us": 1000}
TOLERANCE = {"callback_p999_us": 100, "latency_p999_us": 200, "callback_mean_us": 14}
PHASES = ("cold", "steady")
ALPHA = 0.05


def boot_metrics(boot):
    """boot: {"runs": [{"dispatch": parsed RE1 DISPATCH, ...}, ...]} with 4 runs."""
    runs = boot["runs"]
    if len(runs) != 4:
        raise ValueError(f"boot has {len(runs)} runs, the protocol needs 4")
    phases = {"cold": runs[:1], "steady": runs[1:]}
    metrics = {}
    for phase, selected in phases.items():
        callback = roundie_dispatch.merge([run["dispatch"]["callback"] for run in selected])
        latency = roundie_dispatch.merge([run["dispatch"]["latency"] for run in selected])
        c = roundie_dispatch.summary(callback)
        lat = roundie_dispatch.summary(latency)
        metrics[phase] = {"callback_p50_us": c["p50_us"], "callback_p99_us": c["p99_us"],
                          "callback_p999_us": c["p999_us"], "callback_mean_us": c["mean_us"],
                          "callback_max_us": c["max_us"], "latency_p50_us": lat["p50_us"],
                          "latency_p99_us": lat["p99_us"], "latency_p999_us": lat["p999_us"],
                          "latency_mean_us": lat["mean_us"], "latency_max_us": lat["max_us"],
                          "callbacks": c["count"], "events": lat["count"]}
    metrics["cold"]["first_callback_us"] = max(run["dispatch"]["first_us"] for run in runs)
    metrics["requirements"] = all(run["requirements"] for run in runs)
    return metrics


def absolute_failures(metrics):
    failures = []
    if not metrics["requirements"]:
        failures.append("absolute requirements (over budget, dropped, bench run)")
    for phase in PHASES:
        for name, limit in LIMITS.items():
            if name in metrics[phase] and metrics[phase][name] > limit:
                failures.append(f"{phase} {name} {metrics[phase][name]} > {limit}")
    return failures


def mann_whitney_null(m, n):
    """Exact null distribution of U (no ties): counts[u] for u = 0..m*n."""
    # counts of subsets: number of ways for U = u with m and n samples.
    table = {(0, j): [1] for j in range(n + 1)}
    for i in range(1, m + 1):
        table[(i, 0)] = [1]
        for j in range(1, n + 1):
            a = table[(i - 1, j)]  # largest is from sample 1: adds j to U
            b = table[(i, j - 1)]
            size = i * j + 1
            row = [0] * size
            for u, value in enumerate(a):
                row[u + j] += value
            for u, value in enumerate(b):
                row[u] += value
            table[(i, j)] = row
    counts = table[(m, n)]
    if sum(counts) != comb(m + n, m):
        raise AssertionError("null distribution")
    return counts


def critical_rank(m, n, alpha=ALPHA):
    """Largest k with P(U <= k - 1) <= alpha: the k-th smallest pairwise
    difference is the one-sided (1 - alpha) lower bound, the k-th largest
    the upper bound."""
    counts = mann_whitney_null(m, n)
    total = sum(counts)
    cumulative = 0
    k = 0
    for u, value in enumerate(counts):
        cumulative += value
        if cumulative / total <= alpha:
            k = u + 1
        else:
            break
    if k == 0:
        raise ValueError("too few boots for a bound at this level")
    return k


def hodges_lehmann(baseline, candidate):
    differences = sorted(c - b for c in candidate for b in baseline)
    count = len(differences)
    middle = count // 2
    estimate = differences[middle] if count % 2 else (differences[middle - 1] + differences[middle]) / 2
    k = critical_rank(len(candidate), len(baseline))
    return estimate, differences[k - 1], differences[count - k]


def relative(baseline_values, candidate_values, tolerance):
    estimate, lower, upper = hodges_lehmann(baseline_values, candidate_values)
    if upper <= tolerance:
        verdict = "PASS"
    elif lower > 0 and estimate > tolerance:
        verdict = "FAIL"
    else:
        verdict = "INCONCLUSIVE"
    return {"estimate": estimate, "lower": lower, "upper": upper, "tolerance": tolerance, "verdict": verdict}


def decide(baseline_report, candidate_report):
    baseline = [boot_metrics(boot) for boot in baseline_report["boots"]]
    candidate = [boot_metrics(boot) for boot in candidate_report["boots"]]
    if len(baseline) != 10 or len(candidate) != 10:
        raise ValueError("the protocol needs 10 boots per image")
    absolute = {index: absolute_failures(metrics) for index, metrics in enumerate(candidate)}
    absolute = {index: failures for index, failures in absolute.items() if failures}
    tests = {}
    for phase in PHASES:
        for name, tolerance in TOLERANCE.items():
            tests[f"{phase} {name}"] = relative([m[phase][name] for m in baseline], [m[phase][name] for m in candidate],
                                                tolerance)
    verdicts = {test["verdict"] for test in tests.values()}
    if absolute or "FAIL" in verdicts:
        gate = "FAIL"
    elif verdicts == {"PASS"}:
        gate = "PASS"
    else:
        gate = "INCONCLUSIVE"
    return {"gate": gate, "absolute_failures": absolute, "relative": tests,
            "baseline_boots": baseline, "candidate_boots": candidate}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    result = decide(json.loads(args.baseline.read_text()), json.loads(args.candidate.read_text()))
    print(json.dumps(result, indent=1))
    return 0 if result["gate"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
