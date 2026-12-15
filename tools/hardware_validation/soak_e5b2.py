#!/usr/bin/env python3
"""E5b.2 soak runner for one Roundie board on USB power (development image).

Repeats rounds until --hours have passed (or SIGTERM/Ctrl-C). One round:

  telemetry   RS1 HEALTH (heap, min heap, largest block, tasks, stack high
              water marks, failed allocations), RS1 IOSTAT (longest watchdog
              feed gap of the GUI, system_worker and io_worker), RE1 STATUS
              (executor counters), BootGuard STATUS (reset reason, latch).
  workload    one cycle each of the REP4 diagnostic suites of run_rep4_diag.py:
              motion, display (screen off and on, leases), power, audio out,
              audio in; the dispatch benchmark (--bench-s); a GUI benchmark of
              --gui-frames full frames.
  fault       every --nack-every rounds the motion cycle starts with RS1
              IMUNACK (a real I2C address NACK on the motion sensor for
              --nack-ms): its checks are reported apart ("motion_nack
              checks", informative: samples are lost by design), its reclaim
              and every later cycle must pass.
  idle        screen off for --idle-s, then on.

The packages are installed once at the start and removed at the end, so a
round does not write Flash except the diagnostic apps' own report files.
A reset is detected when uptime_us drops; the runner then records BootGuard's
status and continues. The PASS/FAIL criteria are fixed below and copied into
the report.

Outputs in --out: telemetry.jsonl (one line per snapshot), steps.jsonl (one
line per workload step), report.json (summary; also written on every round).
"""
import argparse
import json
import signal
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run_rep4_diag as diag  # noqa: E402
import run_e0_stall as stall  # noqa: E402
from run_rep4_diag import open_serial  # noqa: E402

RUNNER_VERSION = 1
CRITERIA = (
    ("resets", "0 resets (uptime_us never drops)"),
    ("steps", "every workload step PASS"),
    ("alloc_failed", "no failed allocation"),
    ("heap", "internal free and largest block show no steady decline (first vs last hour, same state)"),
    ("stacks", "every reported stack high water mark stays above 512 bytes"),
    ("watchdog", "no watchdog feed gap above 6 s (5 s heartbeat plus 1 s; 4 s margin to the 10 s timeout)"),
)
PACKAGES = (
    ("rep4_motion.app.elf", diag.MOTION_ID, "REP4 motion"),
    ("rep4_display.app.elf", diag.DISPLAY_ID, "REP4 display"),
    ("rep4_power.app.elf", diag.POWER_ID, "REP4 power"),
    ("rep4_audio_out.app.elf", diag.AUDIO_OUT_ID, "REP4 audio out"),
    ("rep4_audio_in.app.elf", diag.AUDIO_IN_ID, "REP4 audio in"),
    ("rep4_bench.app.elf", diag.BENCH_ID, "REP4 bench"),
)
STACK_MIN = 512
# The heartbeats feed every 5 s, so an idle gap is 5 s plus scheduling
# jitter (5.010 s measured on 0.3.184); the limit keeps 4 s to the TWDT.
GAP_LIMIT_US = 6_000_000

stopping = False


def stop(signum, frame):
    global stopping
    stopping = True


def rs1(port_path, operation, timeout=4.0):
    with open_serial(port_path) as port:
        code, payload, _, _, _ = stall.exchange(port, "!RS1", operation, timeout)
    return code, json.loads(payload)


class Soak:
    def __init__(self, args):
        self.args = args
        self.out = Path(args.out)
        self.out.mkdir(parents=True, exist_ok=True)
        runner_args = argparse.Namespace(port=args.port, log=args.log, elf_dir=args.elf_dir,
                                         report=str(self.out / "runner.json"))
        self.runner = diag.Runner(runner_args)
        self.started = time.monotonic()
        self.summary = {"runner_version": RUNNER_VERSION, "criteria": dict(CRITERIA),
                        "started": time.strftime("%Y-%m-%dT%H:%M:%S"), "rounds": 0, "resets": [],
                        "steps": {}, "errors": []}
        self.last_uptime = None
        self.snapshots = []

    def write(self, name, record):
        with open(self.out / name, "a") as handle:
            handle.write(json.dumps(record) + "\n")

    def telemetry(self, label):
        record = {"t": round(time.monotonic() - self.started, 1), "wall": time.strftime("%H:%M:%S"),
                  "round": self.summary["rounds"], "label": label}
        try:
            record["health"] = self.runner.json_tool("roundie_safe.py", "health")
            code, body = rs1(self.args.port, "IOSTAT")
            record["iostat"] = body if code == 0 else {"code": code}
            record["elf"] = self.runner.status()
        except Exception as error:  # noqa: BLE001 - recorded, the soak goes on
            record["error"] = str(error)[:300]
        uptime = record.get("health", {}).get("uptime_us")
        if uptime is not None:
            if self.last_uptime is not None and uptime < self.last_uptime:
                status = self.runner.json_tool("roundie_safe.py", "status", check=False)
                self.summary["resets"].append({"t": record["t"], "uptime_us": uptime, "status": status})
            self.last_uptime = uptime
        self.write("telemetry.jsonl", record)
        self.snapshots.append(record)
        return record

    def step(self, name, action):
        before = len(self.runner.report["steps"])
        try:
            action()
        except Exception as error:  # noqa: BLE001 - recorded as a failed step
            self.runner.record(f"{name} exception", False, error=str(error)[:300])
        for entry in self.runner.report["steps"][before:]:
            entry = dict(entry, round=self.summary["rounds"], t=round(time.monotonic() - self.started, 1))
            self.write("steps.jsonl", entry)
            kind = name + " " + entry["step"].split(" ")[-1]
            counts = self.summary["steps"].setdefault(kind, {"PASS": 0, "FAIL": 0})
            counts["PASS" if entry["result"] == "PASS" else "FAIL"] += 1
        del self.runner.report["steps"][:]

    def bench(self):
        offset, running = self.runner.launch(diag.BENCH_ID)
        time.sleep(self.args.bench_s)
        stopped, unloaded, took = self.runner.stop_unload(running["instance"])
        account = self.runner.accounting(unloaded)
        self.runner.record("bench[0] run", account["state"] == "UNLOADED" and account["error"] == "" and
                           account["alloc"] == 0 and account["outstanding"] == 0, **account)

    def gui(self):
        result = self.runner.json_tool("roundie_display.py", "bench", str(self.args.gui_frames), timeout=120)
        self.runner.record("gui[0] bench", bool(result), **{k: result.get(k) for k in list(result)[:12]})

    def motion_nack(self, index):
        code, body = rs1(self.args.port, f"IMUNACK {self.args.nack_ms}")
        self.runner.record("nack[0] inject", code == 0, body=body)
        self.runner.motion_cycle(index)

    def idle(self):
        self.runner.tool("roundie_power.py", "screen-off")
        deadline = time.monotonic() + self.args.idle_s
        while not stopping and time.monotonic() < deadline:
            time.sleep(1.0)
        self.runner.tool("roundie_power.py", "screen-on")
        time.sleep(1.0)

    def evaluate(self):
        healths = [s["health"] for s in self.snapshots if "health" in s]
        gaps = [s["iostat"] for s in self.snapshots if "iostat" in s and "code" not in s["iostat"]]
        stacks = {}
        for health in healths:
            for task, value in health.get("stacks", {}).items():
                if value >= 0:
                    stacks[task] = min(stacks.get(task, value), value)
        gap_max = {key: max((g.get(key, 0) for g in gaps), default=None)
                   for key in ("gui_gap_max_us", "system_gap_max_us", "feed_gap_max_us")}
        failed_steps = sum(c["FAIL"] for kind, c in self.summary["steps"].items() if kind != "motion_nack checks")
        self.summary.update({
            "hours": round((time.monotonic() - self.started) / 3600, 3),
            "snapshots": len(self.snapshots),
            "internal_free": [healths[0].get("internal_free"), healths[-1].get("internal_free")] if healths else None,
            "internal_min": min((h.get("internal_min", 0) for h in healths), default=None),
            "internal_largest_min": min((h.get("internal_largest", 0) for h in healths), default=None),
            "psram_min": min((h.get("psram_min", 0) for h in healths), default=None),
            "alloc_failed": max((h.get("alloc_failed", 0) for h in healths), default=None),
            "tasks": sorted({h.get("tasks") for h in healths}),
            "stack_min": stacks,
            "gap_max_us": gap_max,
            "verdict": {
                "resets": not self.summary["resets"],
                "steps": failed_steps == 0,
                "alloc_failed": all(h.get("alloc_failed", 0) == 0 for h in healths),
                "stacks": all(v > STACK_MIN for v in stacks.values()),
                "watchdog": all(v is None or v <= GAP_LIMIT_US for v in gap_max.values()),
                "heap": "manual: compare telemetry.jsonl in one state",
            },
        })
        (self.out / "report.json").write_text(json.dumps(self.summary, indent=1))

    def run(self):
        for elf, package_id, name in PACKAGES:
            self.runner.install(self.runner.elf_dir / elf, package_id, name)
        rs1(self.args.port, "IOSTAT RESET")
        self.telemetry("start")
        try:
            while not stopping and time.monotonic() - self.started < self.args.hours * 3600:
                index = self.summary["rounds"]
                if self.args.nack_every and index % self.args.nack_every == self.args.nack_every - 1:
                    self.step("motion_nack", lambda: self.motion_nack(index))
                else:
                    self.step("motion", lambda: self.runner.motion_cycle(index))
                for name, action in (("display", lambda: self.runner.display_cycle(index)),
                                     ("power", lambda: self.runner.power_cycle(index)),
                                     ("audio_out", lambda: self.runner.audio_out_cycle(index)),
                                     ("audio_in", lambda: self.runner.audio_in_cycle(index)),
                                     ("bench", self.bench), ("gui", self.gui)):
                    if stopping:
                        break
                    self.step(name, action)
                self.telemetry("loaded")
                if not stopping:
                    self.idle()
                    self.telemetry("idle")
                self.summary["rounds"] += 1
                self.evaluate()
        finally:
            for _, package_id, _ in PACKAGES:
                try:
                    self.runner.remove(package_id)
                except Exception as error:  # noqa: BLE001
                    self.summary["errors"].append(f"remove {package_id}: {str(error)[:200]}")
            self.summary["finished"] = time.strftime("%Y-%m-%dT%H:%M:%S")
            self.evaluate()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True)
    parser.add_argument("--log", required=True, help="the serial hub log (tools/roundie_serial_hub.py)")
    parser.add_argument("--elf-dir", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--hours", type=float, default=72.0)
    parser.add_argument("--idle-s", type=float, default=300.0)
    parser.add_argument("--bench-s", type=float, default=10.0)
    parser.add_argument("--gui-frames", type=int, default=60)
    parser.add_argument("--nack-every", type=int, default=4, help="0: no fault injection")
    parser.add_argument("--nack-ms", type=int, default=2000)
    args = parser.parse_args()
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    soak = Soak(args)
    soak.run()
    verdict = soak.summary["verdict"]
    print(json.dumps({"rounds": soak.summary["rounds"], "hours": soak.summary["hours"], "verdict": verdict}))
    sys.exit(0 if all(v is True for k, v in verdict.items() if k != "heap") else 1)


if __name__ == "__main__":
    main()
