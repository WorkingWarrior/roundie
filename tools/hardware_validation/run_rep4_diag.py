#!/usr/bin/env python3
"""ABI 4 diagnostic procedure (docs/rep4-diag.md) on a board, unattended.

Runs through tools/roundie_serial_hub.py: --port is the hub's link, --log the
hub's log, which carries the application's `DIAG` lines. The board keeps its
data: test packages are installed one at a time into the free registry slot
and removed afterwards; nothing erases Flash.

  run_rep4_diag.py --port LINK --log HUB.log --elf-dir BUILD --report OUT.json
      [--only diag,early,fault] [--cycles 10] [--early 10] [--faults 1,2,3,4,5,6]

Steps:
  diag   steps 2-6: install, launch, the automatic checks, five SUSPEND/RESUME
         cycles while the reclaim phase holds timers, memory and a storage
         write, STOP, UNLOAD and the accounting; the write from on_stop runs
         detached and the next cycle reads the saved counter back (section
         8.3); repeated --cycles times.
  early  STOP and UNLOAD at a random point of the automatic phases (timers,
         storage operations and the flood in flight); --early times, at a
         uniform delay within --early-window seconds after launch.
  ack    T_ack (section 8.4 step 6): a system hold of N ms (RE1 HOLD, a
         development command) during STOP and UNLOAD; below T_ack the unload
         waits, above it UNLOAD_BLOCKED until the late release.
  fault  step 7: each fault build, its outcome, the crash record and the
         boot that follows.
  power  the power service (docs/device-services.md section 12.10): the
         rep4_power application checks the service through the public SDK
         and writes power.txt; the runner reads it with RE1 APPDATA (no log
         line decides the result), compares the reading with the board's own
         gauge report (roundie_gauge.py battery), then STOP, UNLOAD and the
         accounting; repeated --cycles times.
  display the display service and power leases (sections 11 and 12.3): the
         rep4_display application takes a brightness and a keep-on lease and
         follows their effect in the display state; the runner turns the
         screen off and on as the user would (RW1 SCREEN, roundie_power.py),
         which must end the keep-on lease; display.txt is read with RE1
         APPDATA, then STOP, UNLOAD and the accounting; --cycles times.
  motion the motion service (section 12.9): the rep4_motion application samples
         the accelerometer, both sensors, then the gyroscope alone, then
         waits; the runner suspends and resumes it, which must stop and restart
         sampling; then both sensors at the minimum period while the runner
         measures RTC reads on the shared I2C bus and a GUI full-frame
         benchmark, after the same measurement with no subscription;
         motion.txt is read with RE1 APPDATA, then STOP, UNLOAD and the
         accounting; --cycles times. The board must lie still.
  audio_out the audio_out service (section 12.6): the rep4_audio_out
         application plays and drains a session, starves one into UNDERRUN and
         PAUSED; the runner plays a system tone (RA1 TONE), which must preempt
         that session, then suspends and resumes the application, which must
         end the next one; audio_out.txt is read with RE1 APPDATA, then STOP,
         UNLOAD and the accounting; --cycles times. A speaker is audible.
  audio_in the audio_in service (section 12.7): the rep4_audio_in
         application records, checks that every frame is read or buffered,
         plays a 1 kHz sine through audio_out at the same rate and must hear
         it in its own recording (TONE_RATIO times the quiet level); the
         runner suspends and resumes it, which must end the session; then a
         closed session must free the microphones; audio_in.txt is read with
         RE1 APPDATA, then STOP, UNLOAD, the accounting and RA1 STATUS (no
         capture left); --cycles times. The room should be quiet.
  motion_recovery QMI8658 recovery (docs/performance-tracing.md section 10.4):
         RS1 IMUNACK (development image) makes the motion sensor NACK every
         transfer for --nack-ms; a motion cycle runs during it (its checks are
         recorded as INFO: samples are lost by design, but its reclaim must
         pass), then, after the injection, a clean motion cycle must pass and
         the board must not have reset (RS1 HEALTH uptime_us); --cycles times.
"""

import argparse
import json
import random
import statistics
import re
import subprocess
import sys
import time
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import roundie_elf  # noqa: E402
from roundie_time import open_serial  # noqa: E402
STATES = ["UNLOADED", "LOADING", "READY", "RUNNING", "STOPPING", "UNLOADING", "INITIALIZED", "STARTING",
          "SUSPENDING", "SUSPENDED", "RESUMING", "STOPPED", "UNLOAD_BLOCKED"]
DIAG_ID = "org.roundie.rep4diag"
FAULT_ID = "org.roundie.rep4fault"
POWER_ID = "org.roundie.rep4power"
DISPLAY_ID = "org.roundie.rep4display"
MOTION_ID = "org.roundie.rep4motion"
AUDIO_OUT_ID = "org.roundie.rep4audioout"
AUDIO_IN_ID = "org.roundie.rep4audioin"
BENCH_ID = "org.roundie.rep4bench"


# A small leak stays under the 2048 B spread of the stability check for many
# cycles. Fixed before any run: over at least 20 cycles past the warm-up, the
# median free memory of the last third is more than 192 B below that of the
# first third (about 15 B per cycle). Slower leaks need a longer series.
TREND_LOSS_BYTES = 192
TREND_MIN_SAMPLES = 20


def trend(series, warmup=1):
    """Loss of free memory from the first to the last third of the series. The
    medians ignore single outliers; a few small one-time allocations stay under
    the threshold."""
    steady = series[warmup:]
    if len(steady) < TREND_MIN_SAMPLES:
        return {"verdict": "insufficient", "samples": len(steady)}
    third = len(steady) // 3
    loss = statistics.median(steady[:third]) - statistics.median(steady[-third:])
    return {"verdict": "leak" if loss > TREND_LOSS_BYTES else "stable", "lost_bytes": loss,
            "samples": len(steady)}


class Runner:
    def __init__(self, args):
        self.port = args.port
        self.log = Path(args.log)
        self.elf_dir = Path(args.elf_dir)
        self.work = Path(args.report).with_suffix("")
        self.work.mkdir(parents=True, exist_ok=True)
        self.report = {"started": time.strftime("%Y-%m-%dT%H:%M:%S"), "steps": []}
        self.report_path = Path(args.report)
        self.saved = None  # the counter the previous diag instance saved at stop

    # ---- plumbing -----------------------------------------------------------

    def tool(self, name, *arguments, timeout=120, check=True):
        command = [sys.executable, str(TOOLS / name), "--port", self.port, *arguments]
        for attempt in range(3):
            result = subprocess.run(command, capture_output=True, text=True, timeout=timeout)
            transient = "response timeout" in result.stderr or "cannot open" in result.stderr
            if result.returncode == 0 or not transient:
                break
            time.sleep(1.0 + attempt)
        if check and result.returncode != 0:
            raise RuntimeError(f"{name} {' '.join(arguments)}: {result.stdout[-400:]} {result.stderr[-400:]}")
        return result

    def json_tool(self, name, *arguments, **options):
        result = self.tool(name, *arguments, **options)
        text = result.stdout
        start = text.find("{")
        return json.loads(text[start:text.rfind("}") + 1]) if start >= 0 else {}

    def elf_request(self, operation):
        # Not retried on a timeout: a lifecycle command may have been taken.
        with open_serial(self.port) as port:
            return roundie_elf.request(port, operation)

    def status(self):
        for attempt in range(3):
            try:
                return self.elf_request("STATUS")
            except roundie_elf.TransportError:
                if attempt == 2:
                    raise
                time.sleep(0.5)

    def wait_state(self, wanted, timeout):
        deadline = time.monotonic() + timeout
        status = self.status()
        while STATES[status["state"]] not in wanted and time.monotonic() < deadline:
            time.sleep(0.1)
            status = self.status()
        return status

    def log_offset(self):
        return self.log.stat().st_size

    def log_since(self, offset):
        with open(self.log, "rb") as stream:
            stream.seek(offset)
            return stream.read().decode("utf-8", "replace")

    def wait_log(self, pattern, offset, timeout):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            match = re.search(pattern, self.log_since(offset))
            if match:
                return match
            time.sleep(0.2)
        return None

    def record(self, name, passed, informative=False, **details):
        result = "PASS" if passed else "FAIL"
        if informative:
            # Recorded, never a failure: a check that cannot hold by design.
            result = "INFO"
            details["passed"] = bool(passed)
        self.report["steps"].append({"step": name, "result": result, **details})
        print(f"{result} {name} {json.dumps(details)[:600]}", flush=True)
        self.report_path.write_text(json.dumps(self.report, indent=1))
        return passed

    def rs1(self, operation, timeout=4.0):
        import run_e0_stall
        with open_serial(self.port) as port:
            code, payload, _, _, _ = run_e0_stall.exchange(port, "!RS1", operation, timeout)
        return code, json.loads(payload)

    def package(self, elf, package_id, name):
        rpk = self.work / f"{package_id}.rpk"
        subprocess.run([sys.executable, str(TOOLS / "roundie_package.py"), "build", str(elf), "--output", str(rpk),
                        "--id", package_id, "--name", name, "--version", "1.0.0"], check=True, capture_output=True)
        return rpk

    def wait_admitted(self, timeout):
        # Packages are admitted only in normal mode after the stable stage
        # (CONFIG_ROUNDIE_BOOT_STABILITY_SECONDS after boot).
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            status = self.json_tool("roundie_package.py", "status", check=False)
            if status.get("allowed") == 1:
                return True
            time.sleep(1.0)
        return False

    def install(self, elf, package_id, name):
        installed = [app[0] for app in self.json_tool("roundie_package.py", "list")["apps"]]
        if package_id in installed:
            self.tool("roundie_package.py", "remove", package_id)
        started = time.monotonic()
        self.tool("roundie_package.py", "upload", str(self.package(elf, package_id, name)), "--install", timeout=300)
        return time.monotonic() - started

    def remove(self, package_id):
        self.tool("roundie_package.py", "remove", package_id, check=False)

    def launch(self, package_id):
        offset = self.log_offset()
        self.tool("roundie_package.py", "launch", package_id)
        status = self.wait_state({"RUNNING", "STOPPED", "UNLOADED"}, 10)
        return offset, status

    def control(self, operation, instance):
        # The state is awaited by the caller; an over-budget callback is a
        # measurement here, not a reason to stop (roundie_elf.py refuses it).
        self.elf_request(f"{operation.upper()} {instance}")

    def stop_unload(self, instance):
        started = time.monotonic()
        self.control("stop", instance)
        stopped = self.wait_state({"STOPPED", "UNLOADED"}, 10)
        self.control("unload", instance)
        unloaded = self.wait_state({"UNLOADED", "UNLOAD_BLOCKED"}, 15)
        # Never expected, whatever the scenario: a lost event, or a record,
        # handle or operation still owned after the stop.
        # Operations detached at the stop must end on their own.
        ops = unloaded.get("ops", 0)
        deadline = time.monotonic() + 10
        while ops != 0 and time.monotonic() < deadline:
            time.sleep(0.2)
            ops = self.status().get("ops", 0)
        if ops != 0 or unloaded.get("dropped", 0) != 0 or unloaded.get("leaked", 0) != 0:
            self.record(f"instance {instance} lost or leaked", False, dropped=unloaded.get("dropped"),
                        leaked=unloaded.get("leaked"), ops_left=ops)
        return stopped, unloaded, time.monotonic() - started

    @staticmethod
    def accounting(status):
        acquired, released, reclaimed, outstanding = status["resources"]
        return {"state": STATES[status["state"]], "acquired": acquired, "released": released,
                "reclaimed": reclaimed, "outstanding": outstanding, "alloc": status["alloc"],
                "alloc_peak": status["alloc_peak"], "error": status["error"], "ack": status.get("ack"),
                "before": status["before"], "relocated": status["relocated"], "during": status["during"],
                "after": status["after"], "callback_max_us": status["callback_max_us"],
                "latency_max_us": status["latency_max_us"], "over_budget": status["over_budget"],
                "coalesced": status["coalesced"], "dropped": status["dropped"], "leaked": status.get("leaked"),
                "rejected": status["rejected"], "load_us": status["load_us"],
                "unload_us": status["unload_us"], "init_us": status["init_us"],
                "suspend_us": status["suspend_us"], "resume_us": status["resume_us"],
                "shutdown_us": status["shutdown_us"], "events": status["events"], "ticks": status["ticks"]}

    # ---- steps --------------------------------------------------------------

    def diag_cycle(self, index):
        offset, running = self.launch(DIAG_ID)
        instance = running["instance"]
        ready = self.wait_log(r"DIAG ready", offset, 90)
        text = self.log_since(offset)
        diag = [line.split("rep_app: ", 1)[-1] for line in text.splitlines() if "DIAG " in line]
        failures = [line for line in diag if re.search(r" FAIL\b", line)]
        summary = re.search(r"DIAG summary pass=(\d+) fail=(\d+)", text)
        measured = {}
        for line in diag:
            found = re.search(r"DIAG (timing|flood|storage|alloc)\b(.*)", line)
            if found and " PASS" not in line and " FAIL" not in line:
                measured[found.group(1)] = dict(pair.split("=", 1) for pair in found.group(2).split() if "=" in pair)
        self.record(f"diag[{index}] checks", ready is not None and summary is not None and summary.group(2) == "0"
                    and not failures and "DIAG flood-every-period-counted PASS" in text,
                    summary=summary.group(0) if summary else None, failures=failures, measured=measured)
        armed = self.status()
        cycles = []
        for _ in range(5):
            self.control("suspend", instance)
            suspended = self.wait_state({"SUSPENDED"}, 5)
            time.sleep(0.2)
            self.control("resume", instance)
            resumed = self.wait_state({"RUNNING"}, 5)
            cycles.append((STATES[suspended["state"]], STATES[resumed["state"]], resumed["ticks"]))
            time.sleep(0.2)
        later = self.status()
        self.record(f"diag[{index}] suspend-resume", all(s == "SUSPENDED" and r == "RUNNING" for s, r, _ in cycles)
                    and later["ticks"] > armed["ticks"], cycles=cycles, ticks=[armed["ticks"], later["ticks"]],
                    suspend_us=later["suspend_us"], resume_us=later["resume_us"])
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        self.record(f"diag[{index}] reclaim", account["state"] == "UNLOADED" and account["alloc"] == 0 and
                    account["outstanding"] == 0 and account["reclaimed"] > 0 and
                    account["acquired"] == account["released"] + account["reclaimed"] and account["error"] == "",
                    stop_unload_s=round(took, 3), stopped=STATES[stopped["state"]], **account)
        self.saving(index, offset)
        return account

    def saving(self, index, offset):
        """Section 8.3: the on_stop write runs after the unload; the next
        instance reads the counter the previous one saved (FIFO behind the
        detached job). (The reclaim write has finished long before STOP, so
        it is not detached.)"""
        previous = re.search(r"DIAG saved-previous status=(-?\d+) value=(\d+)", self.log_since(offset))
        saved = self.wait_log(r"DIAG stop-save status=(-?\d+) handle=(\d+) value=(\d+)", offset, 5)
        written = {name: self.wait_log(r"Detached write \S+/" + re.escape(name) + r": (-?\d+)", offset, 10)
                   for name in ("saved.bin",)}
        deadline = time.monotonic() + 10
        status = self.status()
        while status.get("detached", [0, 0])[1] != 0 and time.monotonic() < deadline:
            time.sleep(0.2)
            status = self.status()
        # The read-back line comes in the start burst, which the application
        # log ring may drop ("log lines dropped"); the saved value is then
        # the evidence: the application adds 1 only to a value it read.
        if self.saved is None:
            read_back = True
        elif previous is not None:
            read_back = previous.group(1) == "0" and int(previous.group(2)) == self.saved
        else:
            read_back = saved is not None and int(saved.group(3)) == self.saved + 1
        self.record(f"diag[{index}] detached save", read_back and saved is not None and
                    saved.group(1) == "0" and saved.group(2) == "0" and
                    all(match is not None and match.group(1) == "0" for match in written.values()) and
                    status.get("detached", [0, 1])[0] >= 1 and status["detached"][1] == 0,
                    previous=previous.group(0) if previous else None, expected=self.saved,
                    stop_save=saved.group(0) if saved else None,
                    written={name: match.group(0) if match else None for name, match in written.items()},
                    detached=status.get("detached"))
        self.saved = int(saved.group(3)) if saved else None

    def diag(self, cycles):
        seconds = self.install(self.elf_dir / "rep4_diag.app.elf", DIAG_ID, "ABI4 Diagnostics")
        self.record("install diag", True, seconds=round(seconds, 2))
        accounts = [self.diag_cycle(index) for index in range(cycles)]
        before = [a["before"] for a in accounts]
        after = [a["after"] for a in accounts]
        # internal free, internal largest, PSRAM free, exec free, exec largest
        self.record("diag memory stable across cycles",
                    max(b[0] for b in before) - min(b[0] for b in before) <= 2048 and
                    max(b[2] for b in before) - min(b[2] for b in before) <= 2048,
                    before=before, after=after)
        trends = {name: trend([b[index] for b in before]) for name, index in (("internal", 0), ("psram", 2))}
        judged = [t for t in trends.values() if t["verdict"] != "insufficient"]
        self.record("diag memory trend", all(t["verdict"] == "stable" for t in judged),
                    informative=not judged, **trends)
        self.remove(DIAG_ID)

    def early(self, count, seed, window):
        generator = random.Random(seed)
        self.install(self.elf_dir / "rep4_diag.app.elf", DIAG_ID, "ABI4 Diagnostics")
        for index in range(count):
            delay = generator.uniform(*window)
            offset, running = self.launch(DIAG_ID)
            time.sleep(delay)
            phase = re.findall(r"DIAG (\S+)", self.log_since(offset))
            before = self.status()
            stopped, unloaded, took = self.stop_unload(running["instance"])
            account = self.accounting(unloaded)
            self.record(f"early[{index}] stop at {delay:.2f}s", account["state"] == "UNLOADED" and
                        account["alloc"] == 0 and account["outstanding"] == 0 and
                        account["acquired"] == account["released"] + account["reclaimed"],
                        last=phase[-1] if phase else None, stop_unload_s=round(took, 3),
                        at_stop=dict(resources=before["resources"], timer=before["timer"], queue=before["queue"],
                                     alloc=before["alloc"]), **account)
        self.remove(DIAG_ID)

    def ack(self, holds_ms):
        self.install(self.elf_dir / "rep4_diag.app.elf", DIAG_ID, "ABI4 Diagnostics")
        timeout_ms = 200  # CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US of the image under test
        for hold_ms in holds_ms:
            offset, running = self.launch(DIAG_ID)
            instance = running["instance"]
            blocked_before = self.status()["ack"][1]
            time.sleep(1.0)
            self.elf_request(f"HOLD {instance} {hold_ms}")
            started = time.monotonic()
            self.control("stop", instance)
            self.wait_state({"STOPPED"}, 10)
            unload_at = time.monotonic()
            self.control("unload", instance)
            seen = set()
            deadline = time.monotonic() + hold_ms / 1000 + 10
            status = self.status()
            while STATES[status["state"]] != "UNLOADED" and time.monotonic() < deadline:
                seen.add(STATES[status["state"]])
                time.sleep(0.02)
                status = self.status()
            took = time.monotonic() - started
            holds, blocked, wait_us, wait_max_us = status["ack"]
            # The wait starts with UNLOAD, not with HOLD: the hold has
            # hold_ms - (unload - hold) left, give or take a serial round trip.
            left_ms = hold_ms - (unload_at - started) * 1000
            blocked_expected = left_ms > timeout_ms + 40
            ambiguous = abs(left_ms - timeout_ms) <= 40
            account = self.accounting(status)
            self.record(f"ack hold {hold_ms} ms", STATES[status["state"]] == "UNLOADED" and holds == 0 and
                        (ambiguous or (blocked - blocked_before == 1) == blocked_expected) and
                        (ambiguous or ("UNLOAD_BLOCKED" in seen) == blocked_expected) and
                        account["alloc"] == 0 and account["outstanding"] == 0 and
                        (left_ms <= 0 or abs(wait_us / 1000 - left_ms) < 40),
                        seen=sorted(seen), ack=status["ack"], host_s=round(took, 3), left_ms=round(left_ms, 1),
                        unload_blocked_delta=blocked - blocked_before, after=status["after"], error=status["error"])
        self.remove(DIAG_ID)

    def appdata(self, package_id, name):
        for attempt in range(3):
            try:
                with open_serial(self.port) as port:
                    return roundie_elf.appdata(port, package_id, name)
            except roundie_elf.TransportError:
                if attempt == 2:
                    raise
                time.sleep(0.5)
        return None

    def power(self, cycles):
        install_s = self.install(self.elf_dir / "rep4_power.app.elf", POWER_ID, "REP4 power")
        self.record("power install", True, install_s=round(install_s, 2))
        try:
            for index in range(cycles):
                self.power_cycle(index)
        finally:
            self.remove(POWER_ID)

    def power_cycle(self, index):
        offset, running = self.launch(POWER_ID)
        instance = running["instance"]
        report = {}
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            data = self.appdata(POWER_ID, "power.txt")
            if data is not None:
                report = dict(line.split("=", 1) for line in data.decode().splitlines() if "=" in line)
                if report.get("instance") == str(instance) and report.get("done") == "1":
                    break
            time.sleep(1.0)
        gauge = self.json_tool("roundie_gauge.py", "battery", check=False)
        fresh = report.get("instance") == str(instance) and report.get("done") == "1"
        values = {key: int(value) for key, value in report.items() if re.fullmatch(r"-?\d+", value)}
        checks = fresh and values.get("fail", 1) == 0 and values.get("pass", 0) > 0
        # The service's latest sample and the board's own read differ by up
        # to one sampling period (5 s): tolerances, not equality.
        compared = {}
        if fresh and values.get("state") == 1 and gauge.get("present") == 1:
            flags = values["flags"]
            if gauge.get("voltage_valid") == 1 and flags & 0x80:
                compared["voltage_mv"] = (values["voltage_mv"], gauge["voltage_mv"],
                                          abs(values["voltage_mv"] - gauge["voltage_mv"]) <= 60)
            if gauge.get("soc_valid") == 1 and flags & 0x40:
                compared["percent"] = (values["percent"], gauge["soc"], abs(values["percent"] - gauge["soc"]) <= 2)
            compared["charging"] = (bool(flags & 0x2), bool(gauge.get("charging")),
                                    bool(flags & 0x2) == bool(gauge.get("charging")))
            compared["present"] = (bool(flags & 0x1), True, bool(flags & 0x1))
        matches = all(entry[2] for entry in compared.values())
        self.record(f"power[{index}] checks", checks and matches, report=report, gauge=gauge, compared=compared,
                    log_marker=self.wait_log(r"DIAG power report written", offset, 1) is not None)
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        self.record(f"power[{index}] reclaim", account["state"] == "UNLOADED" and account["alloc"] == 0 and
                    account["outstanding"] == 0 and account["error"] == "" and
                    account["acquired"] == account["released"] + account["reclaimed"],
                    stop_unload_s=round(took, 3), stopped=STATES[stopped["state"]], **account)

    def report_file(self, package_id, name, instance, timeout, written=None):
        # Instance numbers start again after a restart, so a file left by an
        # earlier boot can carry this instance: with `written` (the log
        # marker the application prints after its last write since
        # `offset`) the file is read only once this run wrote it.
        report = {}
        deadline = time.monotonic() + timeout
        if written is not None:
            marker, offset = written
            if self.wait_log(rf"instance={instance} {marker}", offset, timeout) is None:
                return report
        while time.monotonic() < deadline:
            data = self.appdata(package_id, name)
            if data is not None:
                report = dict(line.split("=", 1) for line in data.decode().splitlines() if "=" in line)
                if report.get("instance") == str(instance) and report.get("done") == "1":
                    break
            time.sleep(1.0)
        return report

    def display(self, cycles):
        install_s = self.install(self.elf_dir / "rep4_display.app.elf", DISPLAY_ID, "REP4 display")
        self.record("display install", True, install_s=round(install_s, 2))
        try:
            for index in range(cycles):
                self.display_cycle(index)
        finally:
            self.remove(DISPLAY_ID)

    def display_cycle(self, index):
        # The application starts on a lit screen: the user's timeout may have
        # turned it off since the last step.
        self.tool("roundie_power.py", "screen-on")
        time.sleep(1.0)
        before = self.json_tool("roundie_power.py", "status")
        offset, running = self.launch(DISPLAY_ID)
        instance = running["instance"]
        # The application reaches PHASE_OFF once the GUI applied and dropped
        # its brightness lease; the log line only says when to act, the file
        # carries the result.
        ready = self.wait_log(r"DIAG display ready for screen-off", offset, 10) is not None
        self.tool("roundie_power.py", "screen-off")
        time.sleep(2.0)
        off = self.json_tool("roundie_power.py", "status")
        self.tool("roundie_power.py", "screen-on")
        report = self.report_file(DISPLAY_ID, "display.txt", instance, 45,
                                  ("DIAG display report written", offset))
        after = self.json_tool("roundie_power.py", "status")
        fresh = report.get("instance") == str(instance) and report.get("done") == "1"
        values = {key: int(value) for key, value in report.items() if re.fullmatch(r"-?\d+", value)}
        checks = fresh and values.get("fail", 1) == 0 and values.get("pass", 0) > 0 and values.get("phase") == 5
        # The user's level is the board's own report; the lease never changed it.
        user = values.get("user_brightness") == before.get("brightness") == after.get("brightness")
        self.record(f"display[{index}] checks", checks and user, report=report, ready_marker=ready,
                    brightness=(before.get("brightness"), after.get("brightness")),
                    pm=(before.get("state"), off.get("state"), after.get("state")))
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        self.record(f"display[{index}] reclaim", account["state"] == "UNLOADED" and account["alloc"] == 0 and
                    account["outstanding"] == 0 and account["error"] == "" and
                    account["acquired"] == account["released"] + account["reclaimed"],
                    stop_unload_s=round(took, 3), stopped=STATES[stopped["state"]], **account)

    def motion(self, cycles):
        install_s = self.install(self.elf_dir / "rep4_motion.app.elf", MOTION_ID, "REP4 motion")
        self.record("motion install", True, install_s=round(install_s, 2))
        try:
            for index in range(cycles):
                self.motion_cycle(index)
        finally:
            self.remove(MOTION_ID)

    def load_probe(self, rtc_samples=60, frames=120):
        """Shared-bus and GUI load: RT1 DIAG RTC reads (their on-device
        duration includes waiting for the I2C bus) and a full-frame GUI
        benchmark (roundie_display.py bench)."""
        import roundie_clock
        import roundie_display
        durations = []
        with open_serial(self.port) as port:
            for _ in range(rtc_samples):
                try:
                    durations.append(roundie_clock.query(port)["read_duration_us"])
                except (roundie_clock.TransportError, roundie_clock.DeviceError):
                    pass
        with open_serial(self.port) as port:
            bench = roundie_display.bench(port, frames)
        durations.sort()
        count = len(durations)
        return {
            "rtc_reads": count,
            "rtc_median_us": durations[count // 2] if count else None,
            "rtc_p90_us": durations[count * 9 // 10] if count else None,
            "rtc_max_us": durations[-1] if count else None,
            "frame_mean_us": round(bench["period_mean_us"]),
            "frame_max_us": bench["period_max_us"],
            "handler_mean_us": round(bench["handler_mean_us"]),
            "handler_max_us": bench["handler_max_us"],
        }

    def motion_recovery(self, cycles, nack_ms):
        install_s = self.install(self.elf_dir / "rep4_motion.app.elf", MOTION_ID, "REP4 motion")
        self.record("motion install", True, install_s=round(install_s, 2))
        try:
            for index in range(cycles):
                _, before = self.rs1("HEALTH")
                code, body = self.rs1(f"IMUNACK {nack_ms}")
                started = time.monotonic()
                if not self.record(f"motion_nack[{index}] inject", code == 0, body=body):
                    continue
                self.motion_cycle(index, label="motion_nack", informative=True)
                remaining = nack_ms / 1000.0 - (time.monotonic() - started)
                if remaining > 0:
                    time.sleep(remaining)
                time.sleep(1.0)
                self.motion_cycle(index, label="motion_after_nack")
                _, after = self.rs1("HEALTH")
                self.record(f"motion_nack[{index}] no reset", after.get("uptime_us", 0) > before.get("uptime_us", 0),
                            uptime_before_us=before.get("uptime_us"), uptime_after_us=after.get("uptime_us"),
                            injection_s=round(time.monotonic() - started, 1))
        finally:
            self.remove(MOTION_ID)

    def motion_cycle(self, index, label="motion", informative=False):
        offset, running = self.launch(MOTION_ID)
        instance = running["instance"]
        # The marker only times the suspend; the file carries the result.
        ready = self.wait_log(r"DIAG motion ready for suspend", offset, 20) is not None
        self.control("suspend", instance)
        suspended = self.wait_state({"SUSPENDED"}, 5)
        time.sleep(1.0)
        self.control("resume", instance)
        resumed = self.wait_state({"RUNNING"}, 5)
        # The same screen with and without motion: the application holds no
        # subscription first, then both sensors at the minimum period.
        idle = None
        loaded = None
        if self.wait_log(r"DIAG motion ready for idle load", offset, 20) is not None:
            idle = self.load_probe()
        if self.wait_log(r"DIAG motion ready for load", offset, 20) is not None:
            loaded = self.load_probe()
        report = self.report_file(MOTION_ID, "motion.txt", instance, 45, ("DIAG motion report written", offset))
        second = self.report_file(MOTION_ID, "motion2.txt", instance, 15)
        report.update({key: value for key, value in second.items() if key not in ("instance", "done")})
        fresh_second = second.get("instance") == str(instance) and second.get("done") == "1"
        fresh = report.get("instance") == str(instance) and report.get("done") == "1"
        values = {key: int(value) for key, value in report.items() if re.fullmatch(r"-?\d+", value)}
        checks = fresh and values.get("fail", 1) == 0 and values.get("pass", 0) > 0 and values.get("phase") == 8 and fresh_second
        self.record(f"{label}[{index}] checks", checks and STATES[suspended["state"]] == "SUSPENDED" and
                    STATES[resumed["state"]] == "RUNNING" and idle is not None and loaded is not None,
                    informative=informative, report=report, ready_marker=ready, load_idle=idle, load_motion=loaded)
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        self.record(f"{label}[{index}] reclaim", account["state"] == "UNLOADED" and account["alloc"] == 0 and
                    account["outstanding"] == 0 and account["error"] == "" and
                    account["acquired"] == account["released"] + account["reclaimed"],
                    stop_unload_s=round(took, 3), stopped=STATES[stopped["state"]], **account)
        # QMI8658 start (docs/progress.md, stale syncSmpl lock): a start that
        # still held an output for the gyroscope start, and starts that found
        # and released a lock left by the previous run. Recorded, not gated.
        driver_log = self.log_since(offset)
        held = sum(int(count) for count in re.findall(r"QMI8658 run \(\w+\): (\d+) outputs held for the gyroscope start",
                                                      driver_log))
        released = len(re.findall(r"QMI8658 start: released a stale lock", driver_log))
        self.record(f"{label}[{index}] gyro start", held == 0, informative=True, held_outputs=held,
                    stale_locks_released=released)
        # gyro-rest diagnosis (docs/progress.md): outputs whose gyro words were
        # all 0x8000, with the driver's line for the first one. Not gated.
        fill = re.findall(r"QMI8658 run \(\w+\): (\d+) outputs with gyro 0x8000, (.*)", driver_log)
        self.record(f"{label}[{index}] gyro fill", not fill, informative=True,
                    fill_outputs=sum(int(count) for count, _ in fill), fill_lines=[line for _, line in fill])

    def bench(self, seconds):
        """Dispatch benchmark (docs/performance-tracing.md): rep4_bench's
        empty callback for `seconds`, its timer and motion events. The
        runtime's counters are recorded; a trace taken meanwhile carries the
        timings."""
        install_s = self.install(self.elf_dir / "rep4_bench.app.elf", BENCH_ID, "REP4 bench")
        self.record("bench install", True, install_s=round(install_s, 2))
        try:
            offset, running = self.launch(BENCH_ID)
            instance = running["instance"]
            started = time.monotonic()
            time.sleep(seconds)
            stopped, unloaded, took = self.stop_unload(instance)
            account = self.accounting(unloaded)
            self.record("bench run", STATES[running["state"]] == "RUNNING" and account["state"] == "UNLOADED" and
                        account["error"] == "" and account["alloc"] == 0 and account["outstanding"] == 0,
                        seconds=round(time.monotonic() - started, 2), **account)
        finally:
            self.remove(BENCH_ID)

    def audio_out(self, cycles):
        install_s = self.install(self.elf_dir / "rep4_audio_out.app.elf", AUDIO_OUT_ID, "REP4 audio out")
        self.record("audio_out install", True, install_s=round(install_s, 2))
        try:
            for index in range(cycles):
                self.audio_out_cycle(index)
        finally:
            self.remove(AUDIO_OUT_ID)

    def audio_out_cycle(self, index):
        offset, running = self.launch(AUDIO_OUT_ID)
        instance = running["instance"]
        # The markers only time the host's actions; the file carries the result.
        tone_ready = self.wait_log(r"DIAG audio ready for tone", offset, 20) is not None
        tone = self.json_tool("roundie_audio.py", "tone", "880", "1500", "20", check=False)
        suspend_ready = self.wait_log(r"DIAG audio ready for suspend", offset, 20) is not None
        self.control("suspend", instance)
        suspended = self.wait_state({"SUSPENDED"}, 5)
        time.sleep(0.5)
        self.control("resume", instance)
        resumed = self.wait_state({"RUNNING"}, 5)
        report = self.report_file(AUDIO_OUT_ID, "audio_out.txt", instance, 45,
                                  ("DIAG audio report written", offset))
        fresh = report.get("instance") == str(instance) and report.get("done") == "1"
        values = {key: int(value) for key, value in report.items() if re.fullmatch(r"-?\d+", value)}
        # The tone was accepted (RA1 code 0; a refusal leaves no JSON), it
        # preempted the session and lasted: the
        # application found the speaker busy at least once afterwards.
        checks = (fresh and values.get("fail", 1) == 0 and values.get("pass", 0) > 0 and values.get("phase") == 9
                  and values.get("busy_retries", 0) > 0 and bool(tone))
        self.record(f"audio_out[{index}] checks", checks and STATES[suspended["state"]] == "SUSPENDED" and
                    STATES[resumed["state"]] == "RUNNING", report=report, tone_ready=tone_ready,
                    suspend_ready=suspend_ready, tone_accepted=bool(tone))
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        audio = self.json_tool("roundie_audio.py", "status", check=False)
        self.record(f"audio_out[{index}] reclaim", account["state"] == "UNLOADED" and account["alloc"] == 0 and
                    account["outstanding"] == 0 and account["error"] == "" and
                    account["acquired"] == account["released"] + account["reclaimed"] and
                    audio.get("stream") == 0, stop_unload_s=round(took, 3), stopped=STATES[stopped["state"]],
                    audio_stream=audio.get("stream"), **account)

    def audio_in(self, cycles):
        install_s = self.install(self.elf_dir / "rep4_audio_in.app.elf", AUDIO_IN_ID, "REP4 audio in")
        self.record("audio_in install", True, install_s=round(install_s, 2))
        try:
            for index in range(cycles):
                self.audio_in_cycle(index)
        finally:
            self.remove(AUDIO_IN_ID)

    def audio_in_cycle(self, index):
        offset, running = self.launch(AUDIO_IN_ID)
        instance = running["instance"]
        # The marker only times the suspend; the file carries the result.
        suspend_ready = self.wait_log(r"DIAG mic ready for suspend", offset, 20) is not None
        self.control("suspend", instance)
        suspended = self.wait_state({"SUSPENDED"}, 5)
        time.sleep(0.5)
        self.control("resume", instance)
        resumed = self.wait_state({"RUNNING"}, 5)
        report = self.report_file(AUDIO_IN_ID, "audio_in.txt", instance, 45,
                                  ("DIAG mic report written", offset))
        fresh = report.get("instance") == str(instance) and report.get("done") == "1"
        values = {key: int(value) for key, value in report.items() if re.fullmatch(r"-?\d+", value)}
        checks = (fresh and values.get("fail", 1) == 0 and values.get("pass", 0) > 0 and values.get("phase") == 7)
        self.record(f"audio_in[{index}] checks", checks and STATES[suspended["state"]] == "SUSPENDED" and
                    STATES[resumed["state"]] == "RUNNING", report=report, suspend_ready=suspend_ready)
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        audio = self.json_tool("roundie_audio.py", "status", check=False)
        self.record(f"audio_in[{index}] reclaim", account["state"] == "UNLOADED" and account["alloc"] == 0 and
                    account["outstanding"] == 0 and account["error"] == "" and
                    account["acquired"] == account["released"] + account["reclaimed"] and
                    audio.get("stream") == 0 and audio.get("capture") == 0, stop_unload_s=round(took, 3),
                    stopped=STATES[stopped["state"]], audio_stream=audio.get("stream"),
                    capture=audio.get("capture"), **account)

    def fault(self, number):
        elf = self.elf_dir / f"rep4_fault{number}.app.elf"
        self.install(elf, FAULT_ID, f"ABI4 Fault {number}")
        safe_before = self.json_tool("roundie_safe.py", "status")
        offset, running = self.launch(FAULT_ID)
        instance = running["instance"]
        details = {"launch_state": STATES[running["state"]], "launch_error": running["error"]}
        if number in (2, 3, 4):
            restarted = self.wait_log(r"rst:0x|ESP-ROM:|Rebooting|abort\(\)|Guru Meditation|Task watchdog", offset, 30)
            booted = self.wait_log(r"BootGuard reset=\d+", offset, 60)
            time.sleep(5)
            text = self.log_since(offset)
            safe = self.json_tool("roundie_safe.py", "status")
            crash = self.json_tool("roundie_safe.py", "crash-stored")
            cause = self.json_tool("roundie_safe.py", "cause")
            (self.work / f"fault{number}.log").write_text(text)
            (self.work / f"fault{number}-crash.json").write_text(json.dumps(crash, indent=1))
            record = crash.get("crash", {})
            details.update(restart=restarted.group(0) if restarted else None,
                           boot=booted.group(0) if booted else None, safe=safe["safe"], reason=safe["reason"],
                           latch=safe["latch"], crash_origin=record.get("origin"), crash_fault=record.get("fault"),
                           crash_digest=record.get("digest"), raw_reset=record.get("raw_reset"),
                           cause_latch=cause.get("cause", {}).get("latch"),
                           cause_active=cause.get("cause", {}).get("active"),
                           panic=[l for l in text.splitlines() if re.search(r"Guru|panic|watchdog|Backtrace|stack", l)][:8])
            # docs/safe-mode.md "Application faults": an app_* origin blocks
            # the image and the device starts normally; the next launch is
            # refused. The third attributed fault with no application session
            # ending in between (faults 2, 3 and 4 run back to back) enters
            # Safe Mode (core) instead: clear it and reboot, the image stays
            # blocked.
            app_faults = safe.get("app_faults")
            at_limit = app_faults == 3
            blocked_log = "is blocked until" in text
            if at_limit:
                expected_safe = safe["safe"] == 1 and safe["reason"] == "core"
                self.tool("roundie_safe.py", "clear", check=False)
                again = self.log_offset()
                self.tool("roundie_safe.py", "reboot", check=False)
                self.wait_log(r"BootGuard reset=\d+", again, 60)
                time.sleep(5)
                expected_safe = expected_safe and self.json_tool("roundie_safe.py", "status").get("safe") == 0
            else:
                expected_safe = safe["safe"] == 0 and blocked_log
            admitted = self.wait_admitted(30)
            refused = self.tool("roundie_package.py", "launch", FAULT_ID, check=False)
            blocked = refused.returncode != 0 and "launch-blocked-package" in refused.stdout + refused.stderr
            details.update(app_faults=app_faults, at_limit=at_limit, expected_safe=expected_safe,
                           admitted=admitted, blocked=blocked, blocked_log=blocked_log)
            # The list marks the image; an explicit unblock (no reinstall)
            # clears it. The removal below then needs no unblock.
            def listed_blocked():
                listing = self.json_tool("roundie_package.py", "list")
                ids = [app[0] for app in listing.get("apps", [])]
                if FAULT_ID not in ids:
                    return None
                return bool(listing.get("blocked", 0) >> ids.index(FAULT_ID) & 1)
            marked = listed_blocked()
            released = self.tool("roundie_package.py", "unblock", FAULT_ID, check=False).returncode == 0
            cleared = listed_blocked() is False
            details.update(listed_blocked=marked, unblocked=released and cleared)
            origin = record.get("origin") or ""
            named = origin.startswith("app_")
            # An application fault sets no latch: a stored cause is history.
            # Section 8.5: a fault restarts the device; on_stop never runs.
            stopped_after_fault = "DIAG stop" in text
            details.update(stopped_after_fault=stopped_after_fault)
            passed = (booted is not None and expected_safe and named and blocked and marked is True and
                      released and cleared and (at_limit or details["cause_active"] == 0) and
                      not stopped_after_fault)
            if number == 2:
                passed = passed and "watchdog" in text.lower()
            self.record(f"fault{number}", passed, safe_before=safe_before["safe"], **details)
            if self.json_tool("roundie_safe.py", "status").get("safe") != 0:
                self.tool("roundie_safe.py", "reboot", check=False)
                time.sleep(15)
        else:
            if number in (1, 6):
                self.wait_log(r"DIAG (summary|fault \d now)", offset, 10)
                time.sleep(2)
            status = self.status()
            text = self.log_since(offset)
            (self.work / f"fault{number}.log").write_text(text)
            diag = [l.split("rep_app: ", 1)[-1] for l in text.splitlines() if "DIAG " in l]
            if STATES[status["state"]] not in ("UNLOADED", "STOPPED"):
                _, unloaded, _ = self.stop_unload(instance)
            else:
                if STATES[status["state"]] == "STOPPED":
                    self.control("unload", instance)
                unloaded = self.wait_state({"UNLOADED"}, 10)
            account = self.accounting(unloaded)
            details.update(state_after=STATES[status["state"]], error_after=status["error"],
                           over_budget_running=status["over_budget"], callback_max_running_us=status["callback_max_us"],
                           diag=diag, warnings=[l for l in text.splitlines() if "xceeded" in l][:4], **account)
            if number == 1:
                passed = (status["over_budget"] > 0 and STATES[status["state"]] == "RUNNING" and
                          account["state"] == "UNLOADED" and account["alloc"] == 0)
            elif number == 5:
                # A failed start is a result, not a fault: on_stop cleans it up.
                passed = (status["error"] == "callback-start-or-policy" and account["state"] == "UNLOADED" and
                          account["alloc"] == 0 and account["outstanding"] == 0 and
                          any("DIAG stop" in l for l in diag))
            else:
                passed = (not any(" FAIL" in l for l in diag) and any("summary" in l for l in diag) and
                          account["state"] == "UNLOADED")
            self.record(f"fault{number}", passed, **details)
        self.remove(FAULT_ID)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--elf-dir", required=True)
    parser.add_argument("--report", required=True)
    parser.add_argument("--only", default="diag,early,ack,fault")
    parser.add_argument("--cycles", type=int, default=10)
    parser.add_argument("--early", type=int, default=10)
    parser.add_argument("--early-window", default="0.3,12.0")
    parser.add_argument("--holds", default="20,100,180,250,1000,3000")
    parser.add_argument("--faults", default="1,2,3,4,5,6")
    parser.add_argument("--seed", type=int, default=4)
    parser.add_argument("--bench-seconds", type=float, default=20.0)
    parser.add_argument("--nack-ms", type=int, default=30000, help="motion_recovery: injection time (1..60000)")
    args = parser.parse_args()
    runner = Runner(args)
    only = set(args.only.split(","))
    runner.report["baseline"] = runner.status()
    try:
        if "diag" in only:
            runner.diag(args.cycles)
        if "early" in only:
            runner.early(args.early, args.seed, tuple(float(v) for v in args.early_window.split(",")))
        if "ack" in only:
            runner.ack([int(v) for v in args.holds.split(",")])
        if "power" in only:
            runner.power(args.cycles)
        if "display" in only:
            runner.display(args.cycles)
        if "motion" in only:
            runner.motion(args.cycles)
        if "motion_recovery" in only:
            runner.motion_recovery(args.cycles, args.nack_ms)
        if "audio_out" in only:
            runner.audio_out(args.cycles)
        if "audio_in" in only:
            runner.audio_in(args.cycles)
        if "bench" in only:
            runner.bench(args.bench_seconds)
        if "fault" in only:
            for number in (int(n) for n in args.faults.split(",")):
                runner.fault(number)
    finally:
        runner.report["finished"] = time.strftime("%Y-%m-%dT%H:%M:%S")
        runner.report["final"] = runner.status()
        runner.report_path.write_text(json.dumps(runner.report, indent=1))
    failed = [step["step"] for step in runner.report["steps"] if step["result"] == "FAIL"]
    passed = [step["step"] for step in runner.report["steps"] if step["result"] == "PASS"]
    print(f"{len(passed)} PASS, {len(failed)} FAIL: {failed}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
