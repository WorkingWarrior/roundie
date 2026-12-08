#!/usr/bin/env python3
"""ABI 4 foundation layout conformance (draft, docs/device-services.md §4).

Compiles layout_probe.c with every available target toolchain, extracts the
layout table from the object's .rep_layout section with objcopy (nothing is
executed on the target), and checks that

  * every data struct has one identical layout on all targets;
  * native structs (pointer tables) match the expected size for their pointer
    width;
  * the draft header compiles cleanly as C11, C17, C23, C++17 and C++20.

A target whose compiler is missing is reported as SKIPPED, never as passed.
Exit status is non-zero on any mismatch or compile failure.
"""
import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PROBE = os.path.join(HERE, "layout_probe.c")
HEADER = os.path.join(HERE, "rep4_foundation_draft.h")
ESP_TOOLS = os.path.expanduser("~/.espressif/tools")

FIELDS = [
    "magic", "pointer_size", "uint64_align",
    "service_info.size", "service_info.state", "service_info.major_min",
    "service_info.permission", "service_info.features", "service_info.align",
    "event.size", "event.kind", "event.handle", "event.correlation",
    "event.monotonic_us", "event.status", "event.data", "event.align",
    "limits.size", "limits.alloc_alignment",
    "system_info.size", "system_info.firmware_version", "system_info.locale",
    "context.size", "table_header.size",
    "core.size", "core.service_info", "core.handle_close",
    "descriptor.size", "descriptor.on_event", "descriptor.destroy",
]
# Data-struct fields must agree on every target, except alignment of structs
# holding uint64_t, which may be 4 on i386 without changing any offset.
NATIVE = {"magic", "pointer_size", "uint64_align", "event.align",
          "core.size", "core.service_info", "core.handle_close",
          "descriptor.size", "descriptor.on_event", "descriptor.destroy"}
EXPECTED_DATA = {
    "service_info.size": 32, "service_info.features": 20,
    "event.size": 64, "event.monotonic_us": 24, "event.data": 40,
    "limits.size": 48, "system_info.size": 64, "context.size": 16,
    "table_header.size": 16,
}


def native_expected(pointer_size):
    header = 16
    return {
        "core.size": header + 10 * pointer_size,
        "core.service_info": header,
        "core.handle_close": header + 9 * pointer_size,
        "descriptor.size": 8 + 7 * pointer_size,
        "descriptor.on_event": 8 + 2 * pointer_size,
        "descriptor.destroy": 8 + 6 * pointer_size,
    }


def find_tool(pattern):
    matches = sorted(glob.glob(os.path.join(ESP_TOOLS, pattern)))
    if matches:
        return matches[-1]
    return None


def targets():
    xtensa = find_tool("xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp-elf-gcc")
    riscv = find_tool("riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-gcc")
    result = []
    if xtensa is not None:
        prefix = xtensa[: -len("gcc")]
        dynconfig = os.path.join(os.path.dirname(os.path.dirname(xtensa)), "lib",
                                 "xtensa_esp32s3.so")
        flags = ["-mlongcalls"]
        if os.path.exists(dynconfig):
            flags.insert(0, "-mdynconfig=" + dynconfig)
        result.append(("xtensa-esp32s3 gcc", [xtensa] + flags, prefix + "objcopy"))
    else:
        result.append(("xtensa-esp32s3 gcc", None, None))
    if riscv is not None:
        prefix = riscv[: -len("gcc")]
        result.append(("riscv32 rv32imc/ilp32 gcc",
                       [riscv, "-march=rv32imc_zicsr", "-mabi=ilp32"], prefix + "objcopy"))
        result.append(("riscv32 rv32imafc/ilp32f gcc",
                       [riscv, "-march=rv32imafc_zicsr", "-mabi=ilp32f"], prefix + "objcopy"))
    else:
        result.append(("riscv32 gcc", None, None))
    host_objcopy = shutil.which("objcopy")
    if shutil.which("gcc"):
        result.append(("x86-64 gcc", ["gcc", "-m64"], host_objcopy))
        result.append(("i386 gcc", ["gcc", "-m32"], host_objcopy))
    if shutil.which("clang"):
        llvm_objcopy = shutil.which("llvm-objcopy") or host_objcopy
        for name, triple in (("aarch64 clang", "aarch64-none-elf"),
                             ("armv7e-m clang", "thumbv7em-none-eabi"),
                             ("riscv32 rv32imac clang", "riscv32-unknown-elf")):
            result.append((name, ["clang", "--target=" + triple, "-ffreestanding"],
                           llvm_objcopy))
    return result


def probe(name, compiler, objcopy, workdir):
    obj = os.path.join(workdir, name.replace(" ", "_").replace("/", "_") + ".o")
    raw = obj + ".bin"
    command = compiler + ["-std=c11", "-O0", "-Wall", "-Wextra", "-pedantic", "-Werror",
                          "-c", PROBE, "-o", obj]
    run = subprocess.run(command, capture_output=True, text=True)
    if run.returncode != 0:
        return None, run.stderr.strip()
    run = subprocess.run([objcopy, "-O", "binary", "--only-section=.rep_layout", obj, raw],
                         capture_output=True, text=True)
    if run.returncode != 0:
        return None, run.stderr.strip()
    with open(raw, "rb") as handle:
        data = handle.read()
    values = struct.unpack("<%dI" % (len(data) // 4), data)
    if len(values) != len(FIELDS) or values[0] != 0x344C5952:
        return None, "unexpected layout section (%d words)" % len(values)
    return dict(zip(FIELDS, values)), None


def header_matrix(workdir):
    failures = []
    source_c = os.path.join(workdir, "header.c")
    source_cpp = os.path.join(workdir, "header.cpp")
    for path in (source_c, source_cpp):
        with open(path, "w") as handle:
            handle.write('#include "%s"\nint rep4_header_probe;\n' % HEADER)
    matrix = []
    for compiler in ("gcc", "clang"):
        if shutil.which(compiler):
            for standard in ("c11", "c17", "c23"):
                matrix.append(([compiler, "-std=" + standard], source_c))
    for compiler in ("g++", "clang++"):
        if shutil.which(compiler):
            for standard in ("c++17", "c++20"):
                matrix.append(([compiler, "-std=" + standard], source_cpp))
    for command, source in matrix:
        run = subprocess.run(command + ["-fsyntax-only", "-Wall", "-Wextra", "-pedantic",
                                        "-Werror", source], capture_output=True, text=True)
        label = " ".join(command)
        status = "ok" if run.returncode == 0 else "FAIL"
        print("header  %-22s %s" % (label, status))
        if run.returncode != 0:
            failures.append(label + ": " + run.stderr.strip().splitlines()[0])
    return failures


def main():
    failures = []
    reference = None
    with tempfile.TemporaryDirectory() as workdir:
        for name, compiler, objcopy in targets():
            if compiler is None:
                print("layout  %-30s SKIPPED (toolchain not found)" % name)
                continue
            layout, error = probe(name, compiler, objcopy, workdir)
            if layout is None:
                print("layout  %-30s FAIL" % name)
                failures.append("%s: %s" % (name, error))
                continue
            problems = []
            for field, value in EXPECTED_DATA.items():
                if layout[field] != value:
                    problems.append("%s=%d expected %d" % (field, layout[field], value))
            for field, value in native_expected(layout["pointer_size"]).items():
                if layout[field] != value:
                    problems.append("%s=%d expected %d" % (field, layout[field], value))
            if reference is None:
                reference = layout
            for field in FIELDS:
                if field in NATIVE:
                    continue
                if layout[field] != reference[field]:
                    problems.append("%s=%d differs from first target (%d)"
                                    % (field, layout[field], reference[field]))
            summary = "ptr=%d u64align=%d event=%d/%d core=%d descriptor=%d" % (
                layout["pointer_size"], layout["uint64_align"], layout["event.size"],
                layout["event.align"], layout["core.size"], layout["descriptor.size"])
            print("layout  %-30s %s  %s" % (name, "ok" if not problems else "FAIL", summary))
            failures.extend("%s: %s" % (name, problem) for problem in problems)
        failures.extend(header_matrix(workdir))
    for failure in failures:
        print("FAIL " + failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
