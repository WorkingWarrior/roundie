#!/usr/bin/env python3
"""Device check: GUI frame period while Flash is written (docs/internal-heap-audit.md §8).

    python3 tools/hardware_validation/run_gui_flash_stall.py --port PORT --log LOG \\
        --elf DIR/rep4_bench.app.elf --out DIR --image internal=BUILD_DIR --image psram=BUILD_DIR

The firmware's full-frame benchmark (RP1 BENCH) runs on the device while the
host writes Flash; the host reads the result after the write, so the serial
port is never shared between two tools. Per image and pass, REPEATS times:
- idle: BENCH 300;
- ota: BENCH 1000, then an OTA upload of the next image's binary to the
  other slot (no activation);
- package: BENCH 300, then a package upload and install; removed afterwards.
Images alternate for PASSES passes. Writes report.json to --out. Nothing
erases NVS, LittleFS or Flash outside the OTA slot.
"""

import argparse
import json
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_rep4_diag  # noqa: E402
import roundie_display  # noqa: E402
from roundie_time import TransportError, open_serial  # noqa: E402
from run_dispatch_v2 import GateRunner, image  # noqa: E402

PASSES = 2
REPEATS = 3
PACKAGE_ID = "org.roundie.flashload"
FAULT = re.compile(r"Guru Meditation|abort\(\)|task_wdt|Interrupt wdt|rst:0x|Rebooting")


class StallRunner(GateRunner):
    def bench_request(self, command):
        for attempt in range(3):
            try:
                with open_serial(self.port) as port:
                    return roundie_display.request(port, command)
            except TransportError:
                if attempt == 2:
                    raise
                time.sleep(1.0)

    def bench_wait(self, frames):
        deadline = time.monotonic() + frames * 0.3 + 30
        while time.monotonic() < deadline:
            result = self.bench_request("BENCH")
            if not result["active"]:
                result["complete"] = result["frames"] == frames
                if result["frames"] != 0:
                    result["period_mean_us"] = result["period_sum_us"] / result["frames"]
                    result["handler_mean_us"] = result["handler_sum_us"] / result["frames"]
                return result
            time.sleep(1.0)
        raise RuntimeError("benchmark deadline exceeded")

    def case(self, name, frames, write):
        self.tool("roundie_power.py", "screen-on")
        offset = self.log_offset()
        started = self.bench_request(f"BENCH {frames}")
        if not started["active"]:
            raise RuntimeError(f"benchmark did not start: {started}")
        write_s = None
        write_ok = True
        if write is not None:
            begin = time.monotonic()
            try:
                write()
            except RuntimeError as error:
                write_ok = False
                print(f"{name} write failed: {error}", flush=True)
            write_s = round(time.monotonic() - begin, 2)
        result = self.bench_wait(frames)
        faults = FAULT.findall(self.log_since(offset))
        record = {"case": name, "frames": frames, "write_s": write_s, "write_ok": write_ok,
                  "faults": faults, **result}
        print(f"  {name} complete={result['complete']} period_max={result['period_max_us']} "
              f"mean={round(result.get('period_mean_us', 0))} write_s={write_s} faults={len(faults)}", flush=True)
        return record

    def ota_abort(self):
        # A finished upload waits in READY for activation and blocks package
        # admission and the next upload: the case only wants the writes.
        status = self.json_tool("roundie_ota.py", "status")
        if status.get("phase") != "IDLE":
            self.tool("roundie_ota.py", "abort", "--session", status["session"])

    def ota_write(self, binary):
        def write():
            try:
                self.tool("roundie_ota.py", "upload", str(binary), timeout=300)
            finally:
                self.ota_abort()
        return write

    def package_write(self, rpk):
        return lambda: self.tool("roundie_package.py", "upload", str(rpk), "--install", timeout=300)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--elf", required=True, type=Path, help="ELF installed in the package case")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--image", action="append", required=True, help="LABEL=BUILD_DIR, two of them")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    args.report = str(args.out / "runner.json")
    args.elf_dir = str(args.elf.parent)
    runner = StallRunner(args)
    runner.package_tool = run_rep4_diag.TOOLS / "roundie_package.py"
    labels = []
    targets = {}
    for item in args.image:
        label, build = item.split("=", 1)
        labels.append(label)
        targets[label] = image(build)
    rpk = runner.package(args.elf, PACKAGE_ID, "Flashload")
    report = {"started": time.strftime("%Y-%m-%dT%H:%M:%S"), "images": {k: {**v, "binary": str(v["binary"])}
              for k, v in targets.items()}, "elf": str(args.elf), "records": []}
    for number in range(PASSES):
        for position, label in enumerate(labels):
            target = targets[label]
            other = targets[labels[(position + 1) % len(labels)]]
            runner.boot_into(target)
            runner.wait_admitted(120)
            health = runner.json_tool("roundie_safe.py", "health")
            print(f"pass {number} {label} {target['version']} internal_free={health.get('internal_free')}", flush=True)
            runner.ota_abort()
            runner.wait_admitted(60)
            runner.remove(PACKAGE_ID)
            for repeat in range(REPEATS):
                cases = [runner.case("idle", 300, None),
                         runner.case("ota", 1000, runner.ota_write(other["binary"])),
                         runner.case("package", 300, runner.package_write(rpk))]
                runner.remove(PACKAGE_ID)
                for record in cases:
                    report["records"].append({"image": label, "pass": number, "repeat": repeat,
                                              "version": target["version"], **record})
                (args.out / "report.json").write_text(json.dumps(report, indent=1))
    report["finished"] = time.strftime("%Y-%m-%dT%H:%M:%S")
    (args.out / "report.json").write_text(json.dumps(report, indent=1))
    print("done", flush=True)


if __name__ == "__main__":
    main()
