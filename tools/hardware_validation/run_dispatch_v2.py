#!/usr/bin/env python3
"""Dispatch regression gate v2 (docs/performance-tracing.md section 10.9) on
a development board over USB Serial/JTAG.

Both images are built with CONFIG_ROUNDIE_DISPATCH_HISTOGRAM. Boots alternate
baseline, candidate, baseline, ...: each boot is a development USB OTA of the
image into the other slot and a restart; nothing erases Flash or user data.
Per boot: wait until packages are admitted, 30 s idle, then rep4_bench 4 x
60 s; after each run the instance's histograms (RE1 DISPATCH) and accounting
are recorded. Battery and USB state are recorded per boot. The decision is
made afterwards by tools/dispatch_gate.py from the two reports.

usage: run_dispatch_v2.py --port PORT --log LOG --elf-dir DIR --out DIR
                          --baseline BUILD_DIR --candidate BUILD_DIR [--boots 10]
                          [--baseline-elf-dir DIR] [--baseline-tools DIR]

The same rep4_bench ELF serves both images where the baseline accepts it.
A baseline from before an application-format change rejects the current
ELF; --baseline-elf-dir then names one built from the baseline's own tree
(same bench.c), and the report records which ELF each boot used.
--baseline-tools names that tree's tools/ directory: its roundie_package.py
builds, checks and uploads the baseline package, since the current one
rejects the older manifest declaration on the host.
"""
import argparse
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_rep4_diag  # noqa: E402
import roundie_dispatch  # noqa: E402
from roundie_time import TransportError, open_serial  # noqa: E402

TOOLS = Path(__file__).resolve().parents[1]
IDLE_S = 30
RUNS = 4
RUN_S = 60


def image(build):
    build = Path(build)
    version = json.loads((build / "project_description.json").read_text())["project_version"]
    binary = build / "roundie_rep.bin"
    return {"build": str(build), "binary": binary, "version": version,
            "sha256": hashlib.sha256(binary.read_bytes()).hexdigest()}


class GateRunner(run_rep4_diag.Runner):
    def boot_into(self, target):
        self.tool("roundie_ota.py", "upload", str(target["binary"]), timeout=300)
        self.tool("roundie_ota.py", "activate", "--sha256", target["sha256"], "--restart", timeout=120)
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline:
            time.sleep(3)
            status = self.json_tool("roundie_safe.py", "status", check=False)
            if status.get("version") == target["version"]:
                return status
        raise RuntimeError(f"board did not boot {target['version']}")

    def dispatch(self):
        # Read-only, so one repeat on a garbled reply (log lines interleaved).
        for attempt in range(2):
            try:
                with open_serial(self.port) as port:
                    return roundie_dispatch.request(port)
            except TransportError:
                if attempt == 1:
                    raise
                time.sleep(1.0)

    def bench_run(self, index):
        offset, running = self.launch(run_rep4_diag.BENCH_ID)
        instance = running["instance"]
        started = time.monotonic()
        time.sleep(RUN_S)
        stopped, unloaded, took = self.stop_unload(instance)
        account = self.accounting(unloaded)
        histograms = self.dispatch()
        requirements = (run_rep4_diag.STATES[running["state"]] == "RUNNING" and account["state"] == "UNLOADED" and
                        account["error"] == "" and account["alloc"] == 0 and account["outstanding"] == 0 and
                        not account["over_budget"] and account["dropped"] == 0 and histograms["instance"] == instance)
        return {"run": index, "instance": instance, "seconds": round(time.monotonic() - started, 2),
                "requirements": requirements, "account": account, "dispatch": histograms}

    def tool(self, name, *arguments, timeout=120, check=True):
        if name != "roundie_package.py":
            return super().tool(name, *arguments, timeout=timeout, check=check)
        package_tool = getattr(self, "package_tool", run_rep4_diag.TOOLS / name)
        command = [sys.executable, str(package_tool), "--port", self.port, *arguments]
        for attempt in range(3):
            result = subprocess.run(command, capture_output=True, text=True, timeout=timeout)
            transient = "response timeout" in result.stderr or "cannot open" in result.stderr
            if result.returncode == 0 or not transient:
                break
            time.sleep(1.0 + attempt)
        if check and result.returncode != 0:
            raise RuntimeError(f"{name} {' '.join(arguments)}: {result.stdout[-400:]} {result.stderr[-400:]}")
        return result

    def package(self, elf, package_id, name):
        rpk = self.work / f"{package_id}.rpk"
        subprocess.run([sys.executable, str(self.package_tool), "build", str(elf), "--output", str(rpk),
                        "--id", package_id, "--name", name, "--version", "1.0.0"], check=True, capture_output=True)
        return rpk

    def boot(self, label, target, index):
        self.elf_dir = Path(target["elf_dir"])
        self.package_tool = Path(target["tools"]) / "roundie_package.py"
        status = self.boot_into(target)
        admitted = self.wait_admitted(120)
        time.sleep(IDLE_S)
        bench_elf = self.elf_dir / "rep4_bench.app.elf"
        record = {"image": label, "index": index, "version": target["version"], "running": status.get("running"),
                  "bench_elf_sha256": hashlib.sha256(bench_elf.read_bytes()).hexdigest(),
                  "admitted": admitted, "power": self.json_tool("roundie_power.py", "status", check=False),
                  "battery": self.json_tool("roundie_gauge.py", "battery", check=False), "runs": []}
        self.install(bench_elf, run_rep4_diag.BENCH_ID, "REP4 bench")
        try:
            for run in range(RUNS):
                record["runs"].append(self.bench_run(run + 1))
        finally:
            self.remove(run_rep4_diag.BENCH_ID)
        record["health"] = self.json_tool("roundie_safe.py", "health", check=False)
        return record


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--elf-dir", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--baseline", required=True)
    parser.add_argument("--candidate", required=True)
    parser.add_argument("--boots", type=int, default=10)
    parser.add_argument("--baseline-elf-dir", help="rep4_bench built from the baseline's tree (default --elf-dir)")
    parser.add_argument("--baseline-tools", help="the baseline tree's tools/ directory (default this tree's)")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    args.report = str(args.out / "runner.json")
    runner = GateRunner(args)
    targets = {"baseline": image(args.baseline), "candidate": image(args.candidate)}
    targets["baseline"]["elf_dir"] = args.baseline_elf_dir or args.elf_dir
    targets["candidate"]["elf_dir"] = args.elf_dir
    targets["baseline"]["tools"] = args.baseline_tools or str(run_rep4_diag.TOOLS)
    targets["candidate"]["tools"] = str(run_rep4_diag.TOOLS)
    if targets["baseline"]["version"] == targets["candidate"]["version"]:
        raise SystemExit("baseline and candidate need distinct versions to verify each boot")
    reports = {label: {"image": {k: str(v) for k, v in target.items()}, "boots": []}
               for label, target in targets.items()}
    for index in range(args.boots):
        for label in ("baseline", "candidate"):
            record = runner.boot(label, targets[label], index)
            reports[label]["boots"].append(record)
            (args.out / f"{label}.json").write_text(json.dumps(reports[label], indent=1))
            ok = all(run["requirements"] for run in record["runs"])
            print(f"boot {index} {label} {target_summary(record)} requirements={'ok' if ok else 'FAIL'}", flush=True)
    result = subprocess.run([sys.executable, str(TOOLS / "dispatch_gate.py"), str(args.out / "baseline.json"),
                             str(args.out / "candidate.json")], capture_output=True, text=True)
    (args.out / "gate.json").write_text(result.stdout)
    print(result.stdout[-2000:])
    return result.returncode


def target_summary(record):
    last = record["runs"][-1]["dispatch"]
    return (f"callbacks={sum(run['dispatch']['callback']['count'] for run in record['runs'])} "
            f"latency_max={max(run['dispatch']['latency']['max_us'] for run in record['runs'])} "
            f"first={last['first_us']}")


if __name__ == "__main__":
    raise SystemExit(main())
