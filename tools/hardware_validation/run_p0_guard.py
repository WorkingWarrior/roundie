#!/usr/bin/env python3
"""P0 / M9.1: executor stack monitor and guard tests on the 1.85B.

Cases (one per run, each on the image named in its report):

  alloca  MOVSP/alloca load in the executor: examples/fault_elf alloca.app.elf
          (a 20-deep descent with a VLA per frame, 1000 times every 50 ms).
          --cycles times: install once, then LAUNCH, run --seconds, STOP,
          UNLOAD. Every 10 s the executor's callback count must grow (progress
          checked without the watchdog) and RS1 HEALTH executor_guard is
          sampled (spurious, deferred, off_max_us). FAIL on a task watchdog,
          a reboot or a callback count that stops.
  stack   deliberate executor stack overflow: fault_elf stack.app.elf (a
          512-byte-frame recursion in the first timer callback). Expects a
          panic and a fresh RS1 CRASH record of that ELF (an application fault
          need not latch Safe Mode); reports the origin, the abort reason and
          the reset reason from the device log, leaves Safe Mode if it was
          entered and removes the package. The verdict
          on which mechanism caught it (monitor or guard page) is left to the
          report: --expect monitor|guard names the one this image must show.

  load    monitor coverage per workload, --seconds each, after a planned
          restart (off_max_us is a maximum since boot): idle with the monitor
          armed, the watch, the stopwatch, the watch during GUI benchmarks,
          the watch while the screen is turned off and on, and the alloca
          load. From RS1 HEALTH executor_guard before and after: ignored hits
          and deferrals per second, the share of time the monitor was off,
          the mean and the maximum time to re-arm. FAIL only on a panic, a
          watchdog or Safe Mode; the numbers are the result.

Nothing erases NVS, Flash or storage. The stack case panics on purpose.
"""

import argparse
import hashlib
import json
import re
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run_rep4_diag as rep4  # noqa: E402

ALLOCA_ID = "org.roundie.p0alloca"
STACK_ID = "org.roundie.p0stack"
FAULT_DIR = rep4.TOOLS.parent / "examples" / "fault_elf" / "build"
WATCHDOG = "task_wdt: Task watchdog got triggered"
MONITOR_ABORT = "rep_executor stack limit crossed"


class GuardRunner(rep4.Runner):
    def safe(self, operation="status"):
        return self.json_tool("roundie_safe.py", operation, check=False)

    def guard(self):
        """RS1 HEALTH executor_guard. The reply is longer than roundie_safe.py
        accepts (256 B), so the fields are taken from the reply in the hub log."""
        return self.health().get("executor_guard", {})

    def health(self):
        offset = self.log_offset()
        reply = self.safe("health")
        if reply:
            return reply
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            for line in reversed(self.log_since(offset).splitlines()):
                match = re.search(r"!RS1 [0-9a-f]{8} 0 (\{.*\"executor_guard\".*\})\s*$", line)
                if match:
                    return json.loads(match.group(1))
            time.sleep(0.2)
        return {}

    def alloca(self, cycles, seconds):
        try:
            return self.alloca_cycles(cycles, seconds)
        finally:
            self.remove(ALLOCA_ID)  # also after a stall, or the package count limit fills up

    def alloca_cycles(self, cycles, seconds):
        if not self.wait_admitted(60):
            return self.record("admission", False)
        self.record("alloca install", True, install_s=round(self.install(FAULT_DIR / "alloca.app.elf",
                                                                          ALLOCA_ID, "P0 alloca"), 2))
        boot = self.safe()
        for cycle in range(cycles):
            offset, status = self.launch(ALLOCA_ID)
            instance = status["instance"]
            if not self.record(f"alloca[{cycle}] launch", rep4.STATES[status["state"]] == "RUNNING",
                               state=rep4.STATES[status["state"]]):
                return False
            samples = []
            stalled = False
            last = status["callbacks"]
            started = time.monotonic()
            while time.monotonic() - started < seconds:
                time.sleep(10.0)
                try:
                    status = self.status()
                    guard = self.guard()
                except (rep4.roundie_elf.TransportError, rep4.roundie_elf.DeviceError, RuntimeError) as error:
                    samples.append({"t": round(time.monotonic() - started, 1), "error": str(error)[:200]})
                    stalled = True
                    break
                samples.append({"t": round(time.monotonic() - started, 1), "callbacks": status["callbacks"],
                                "callback_max_us": status["callback_max_us"], **guard})
                if status["callbacks"] <= last:
                    stalled = True
                    break
                last = status["callbacks"]
            text = self.log_since(offset)
            if stalled:
                time.sleep(20.0)  # let a watchdog panic and the restart reach the log
                text = self.log_since(offset)
                return self.record(f"alloca[{cycle}] run", False, stalled=True, watchdog=WATCHDOG in text,
                                   samples=samples, after=self.safe())
            stopped, unloaded, stop_s = self.stop_unload(instance)
            account = self.accounting(unloaded)
            now = self.safe()
            passed = (not stalled and WATCHDOG not in text and now.get("safe") == 0 and
                      now.get("stage") == boot.get("stage") and rep4.STATES[unloaded["state"]] == "UNLOADED")
            self.record(f"alloca[{cycle}] run", passed, stalled=stalled, watchdog=WATCHDOG in text,
                        stop_s=round(stop_s, 3), stopped=rep4.STATES[stopped["state"]],
                        unloaded=rep4.STATES[unloaded["state"]], samples=samples, **account)
            if not passed:
                return False
        return True

    def stack(self, expect):
        if not self.wait_admitted(60):
            return self.record("admission", False)
        self.install(FAULT_DIR / "stack.app.elf", STACK_ID, "P0 stack")
        offset = self.log_offset()
        before = self.guard()
        try:
            self.tool("roundie_package.py", "launch", STACK_ID, check=False)
        except Exception:  # noqa: BLE001 - the panic may cut the reply
            pass
        digest = hashlib.sha256((FAULT_DIR / "stack.app.elf").read_bytes()).hexdigest()
        deadline = time.monotonic() + 90
        status = {}
        crash = {}
        while time.monotonic() < deadline:
            time.sleep(2.0)
            status = self.safe()
            crash = self.safe("crash-stored") if status else {}
            if crash.get("crash", {}).get("digest") == digest:
                break
        time.sleep(3.0)
        text = self.log_since(offset)
        cause = self.safe("cause")
        panic = re.findall(r"(Guru Meditation Error: [^\n]*|abort\(\) was called[^\n]*|"
                           r"Cache error[^\n]*|Double exception[^\n]*|rst:0x[0-9a-f]+ \([A-Z_0-9]+\)[^\n]*)", text)
        caught_by = "monitor" if MONITOR_ABORT in text else ("guard" if panic else "none")
        record = crash.get("crash", {})
        self.record("stack panic", record.get("digest") == digest and caught_by == expect, caught_by=caught_by,
                    expect=expect, before=before, safe={k: status.get(k) for k in ("reason", "fault_app", "latch")},
                    origin=record.get("origin"), crash=record, cause=cause, panic=panic[:8])
        if status.get("safe") == 1:
            self.tool("roundie_safe.py", "reboot", check=False)
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            time.sleep(3.0)
            if self.safe().get("safe") == 0:
                break
        normal = self.safe()
        self.wait_admitted(60)
        self.remove(STACK_ID)
        return self.record("stack recovered", normal.get("safe") == 0, status={k: normal.get(k) for k in
                                                                              ("safe", "reason", "version")})

    # ---- load: monitor coverage per workload ------------------------------

    def reboot(self):
        """Planned restart (RS1 REBOOT): no BootGuard count, and off_max_us,
        a maximum since boot, starts again from zero for the next workload."""
        self.tool("roundie_safe.py", "reboot", check=False)
        time.sleep(8.0)
        return self.wait_admitted(90)

    def workload(self, name, seconds, package_id=None, during=None):
        if not self.reboot():
            return self.record(f"load {name}", False, error="not admitted after reboot")
        # The executor stack and its monitor are armed by the first launch.
        offset, status = self.launch(package_id or IDLE_ID)
        instance = status["instance"]
        if package_id is None:
            self.stop_unload(instance)
        before = self.health()
        started = time.monotonic()
        extra = during(seconds) if during else time.sleep(seconds)
        elapsed = time.monotonic() - started
        after = self.health()
        details = {"seconds": round(elapsed, 1)}
        if package_id is not None:
            status = self.status()
            details.update(callbacks=status["callbacks"], callback_max_us=status["callback_max_us"],
                           latency_max_us=status["latency_max_us"])
            self.stop_unload(instance)
        g0 = before.get("executor_guard", {})
        g1 = after.get("executor_guard", {})
        text = self.log_since(offset)
        if not g0 or not g1 or g1.get("armed") != 1:
            return self.record(f"load {name}", False, error="no armed executor_guard", before=g0, after=g1)
        hits = g1["spurious"] - g0["spurious"]
        deferred = g1["deferred"] - g0["deferred"]
        off_ms = g1["off_ms"] - g0["off_ms"]
        details.update(
            hits=hits, hits_per_s=round(hits / elapsed, 1), deferred=deferred,
            deferred_per_s=round(deferred / elapsed, 2), off_ms=off_ms,
            off_share_pct=round(100.0 * off_ms / (elapsed * 1000.0), 3),
            rearm_mean_us=round(1000.0 * off_ms / deferred) if deferred else None,
            off_max_us=g1["off_max_us"], usable_min=g1["usable_min"],
            since_boot_before={key: g0[key] for key in ("spurious", "deferred", "off_ms", "off_max_us")},
            internal_free=after.get("internal_free"), internal_min=after.get("internal_min"),
            extra=extra)
        # Coverage is measured, not judged here; a reset or watchdog fails it.
        passed = WATCHDOG not in text and "Guru Meditation" not in text and after.get("safe") == 0
        return self.record(f"load {name}", passed, **details)

    def gui_bench(self, seconds):
        deadline = time.monotonic() + seconds
        runs = []
        while time.monotonic() < deadline - 15:
            result = self.tool("roundie_display.py", "bench", "300", timeout=120, check=False)
            runs.append(result.stdout.strip()[-300:])
        time.sleep(max(0.0, deadline - time.monotonic()))
        return {"bench": runs}

    def screen_cycle(self, seconds):
        replies = []
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline - 20:
            replies.append(self.tool("roundie_power.py", "screen-off", check=False).returncode)
            time.sleep(8.0)
            replies.append(self.tool("roundie_power.py", "screen-on", check=False).returncode)
            time.sleep(8.0)
        time.sleep(max(0.0, deadline - time.monotonic()))
        return {"screen_rc": replies}

    def load(self, seconds):
        if not self.wait_admitted(60):
            return self.record("admission", False)
        self.install(FAULT_DIR / "alloca.app.elf", ALLOCA_ID, "P0 alloca")
        try:
            self.workload("idle", seconds)
            self.workload("watch", seconds, "org.roundie.watch")
            self.workload("stopwatch", seconds, "org.roundie.stopwatch")
            self.workload("watch+gui_bench", seconds, "org.roundie.watch", self.gui_bench)
            self.workload("watch+screen_off_on", seconds, "org.roundie.watch", self.screen_cycle)
            self.workload("alloca", seconds, ALLOCA_ID)
        finally:
            self.remove(ALLOCA_ID)
        return all(step["result"] == "PASS" for step in self.report["steps"])


IDLE_ID = "org.roundie.watch"  # any resident application; it is stopped before the idle window


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--report", required=True)
    parser.add_argument("--elf-dir", default=str(FAULT_DIR))
    parser.add_argument("--case", choices=("alloca", "stack", "load"), required=True)
    parser.add_argument("--cycles", type=int, default=3)
    parser.add_argument("--seconds", type=float, default=200.0)
    parser.add_argument("--expect", choices=("monitor", "guard"), default="monitor")
    args = parser.parse_args(argv)
    runner = GuardRunner(args)
    runner.report["image"] = runner.safe().get("version")
    if args.case == "alloca":
        passed = runner.alloca(args.cycles, args.seconds)
    elif args.case == "load":
        passed = runner.load(args.seconds)
    else:
        passed = runner.stack(args.expect)
    steps = runner.report["steps"]
    failed = [step["step"] for step in steps if step["result"] != "PASS"]
    print(f"{sum(step['result'] == 'PASS' for step in steps)} PASS, {len(failed)} FAIL: {json.dumps(failed)}")
    return 0 if passed and not failed else 1


if __name__ == "__main__":
    sys.exit(main())
