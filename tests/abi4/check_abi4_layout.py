#!/usr/bin/env python3
"""ABI 4 foundation layout conformance (include/rep/rep4.h, rep4_storage.h, rep4_power.h, rep4_display.h,
rep4_motion.h, rep4_audio_out.h, rep4_audio_in.h,
docs/device-services.md §4, T1-T3).

Compiles layout_probe.c with every available target toolchain, extracts the
layout table from the object's .rep_layout section with objcopy (nothing is
executed on the target), and checks that

  * every data struct has one identical layout on all targets;
  * native structs (pointer tables) match the expected size for their pointer
    width;
  * the public headers compile cleanly as C11, C17, C23, C++17 and C++20.

EXPECTED_DATA is the golden layout: a change to it is an ABI change and needs
the matching decision in docs/device-services.md.

A target whose compiler is missing is reported as SKIPPED, never as passed.
Exit status is non-zero on any mismatch or compile failure.
"""
import glob
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PROBE = os.path.join(HERE, "layout_probe.c")
INCLUDE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "include")
HEADERS = [os.path.join(INCLUDE, "rep", name) for name in ("rep4.h", "rep4_storage.h", "rep4_power.h", "rep4_display.h",
                                                                    "rep4_motion.h", "rep4_audio_out.h",
                                                                    "rep4_audio_in.h")]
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
    "core.size", "core.service_info", "core.handle_status",
    "descriptor.size", "descriptor.on_event", "descriptor.destroy",
    "handle_status.size", "handle_status.final_status",
    "service_decl.size", "service_decl.features", "service_decl.major_max",
    "manifest_header.size", "manifest_header.count",
    "manifest.size", "manifest.services", "timer_event.size",
    "storage_completion.size", "storage_completion.file_size",
    "storage.size", "storage.write", "storage.result",
    "power_battery.size", "power_battery.percent", "power_battery.temperature_deci_c",
    "power_battery.sampled_us", "power_event.size", "power_event.current_ma",
    "power.size", "power.subscribe", "power.renew_lease",
    "lease_end.size", "lease_end.reason",
    "display_info.size", "display_info.visible_radius", "display_info.formats", "display_info.flags",
    "display_state.size", "display_state.state", "display_state.flags", "display_state.changed_us",
    "display_event.size", "display_event.flags",
    "display.size", "display.subscribe",
    "motion_info.size", "motion_info.period_max_us", "motion_info.accel_range_mg", "motion_info.gyro_range_dps",
    "motion_sample.size", "motion_sample.period_us", "motion_sample.accel_mg", "motion_sample.gyro_ddps",
    "motion_sample.sampled_us", "motion_event.size", "motion_event.gyro_ddps", "motion_event.flags",
    "motion_event.period_us", "motion.size", "motion.latest",
    "audio_info.size", "audio_info.channels_max", "audio_info.prebuffer_ms", "audio_info.buffer_bytes",
    "audio_state.size", "audio_state.phase", "audio_state.buffered_bytes", "audio_state.underruns",
    "audio_end.size", "audio_end.underruns", "audio_event.size", "audio_event.underruns",
    "audio.size", "audio.write", "audio.subscribe",
    "input_info.size", "input_info.channels_max", "input_info.microphones", "input_info.buffer_bytes",
    "input_info.warmup_ms", "input_info.chunk_frames", "input_state.size", "input_state.phase",
    "input_state.buffered_bytes", "input_state.frames", "input_state.peak", "input_end.size",
    "input_end.overruns", "input_end.frames", "input_event.size", "input_event.buffered_bytes",
    "input_event.frames", "input.size", "input.read", "input.subscribe",
]
# Data-struct fields must agree on every target, except alignment of structs
# holding uint64_t, which may be 4 on i386 without changing any offset.
NATIVE = {"magic", "pointer_size", "uint64_align", "event.align",
          "core.size", "core.service_info", "core.handle_status",
          "descriptor.size", "descriptor.on_event", "descriptor.destroy",
          "storage.size", "storage.write", "storage.result", "power.size", "power.subscribe", "power.renew_lease",
          "display.size", "display.subscribe", "motion.size", "motion.latest", "audio.size", "audio.write",
          "audio.subscribe", "input.size", "input.read", "input.subscribe"}
EXPECTED_DATA = {
    "service_info.size": 32, "service_info.features": 20,
    "event.size": 64, "event.monotonic_us": 24, "event.data": 40,
    "service_info.state": 8, "service_info.major_min": 12, "service_info.permission": 18,
    "event.kind": 2, "event.handle": 8, "event.correlation": 16, "event.status": 32,
    "limits.size": 48, "limits.alloc_alignment": 32,
    "system_info.size": 64, "system_info.firmware_version": 16, "system_info.locale": 48,
    "context.size": 16, "table_header.size": 16,
    "handle_status.size": 16, "handle_status.final_status": 8,
    "service_decl.size": 16, "service_decl.features": 8, "service_decl.major_max": 3,
    "manifest_header.size": 32, "manifest_header.count": 16,
    "manifest.size": 64, "manifest.services": 32, "timer_event.size": 8,
    "storage_completion.size": 8, "storage_completion.file_size": 4,
    "power_battery.size": 32, "power_battery.percent": 12, "power_battery.temperature_deci_c": 18,
    "power_battery.sampled_us": 24, "power_event.size": 16, "power_event.current_ma": 8,
    "lease_end.size": 8, "lease_end.reason": 2,
    "display_info.size": 24, "display_info.visible_radius": 10, "display_info.formats": 16,
    "display_info.flags": 20, "display_state.size": 24, "display_state.state": 8,
    "display_state.flags": 11, "display_state.changed_us": 16,
    "display_event.size": 8, "display_event.flags": 3,
    "motion_info.size": 24, "motion_info.period_max_us": 12, "motion_info.accel_range_mg": 16,
    "motion_info.gyro_range_dps": 18, "motion_sample.size": 40, "motion_sample.period_us": 12,
    "motion_sample.accel_mg": 16, "motion_sample.gyro_ddps": 22, "motion_sample.sampled_us": 32,
    "motion_event.size": 20, "motion_event.gyro_ddps": 6, "motion_event.flags": 12, "motion_event.period_us": 16,
    "audio_info.size": 20, "audio_info.channels_max": 8, "audio_info.prebuffer_ms": 10,
    "audio_info.buffer_bytes": 12, "audio_state.size": 24, "audio_state.phase": 4,
    "audio_state.buffered_bytes": 8, "audio_state.underruns": 16, "audio_end.size": 8, "audio_end.underruns": 4,
    "audio_event.size": 8, "audio_event.underruns": 4,
    "input_info.size": 24, "input_info.channels_max": 8, "input_info.microphones": 10,
    "input_info.buffer_bytes": 12, "input_info.warmup_ms": 16, "input_info.chunk_frames": 20,
    "input_state.size": 24, "input_state.phase": 4, "input_state.buffered_bytes": 8, "input_state.frames": 16,
    "input_state.peak": 20, "input_end.size": 12, "input_end.overruns": 4, "input_end.frames": 8,
    "input_event.size": 16, "input_event.buffered_bytes": 4, "input_event.frames": 12,
}


def native_expected(pointer_size):
    header = 16
    return {
        "core.size": header + 12 * pointer_size,
        "core.service_info": header,
        "core.handle_status": header + 10 * pointer_size,
        "descriptor.size": 8 + 7 * pointer_size,
        "descriptor.on_event": 8 + 2 * pointer_size,
        "descriptor.destroy": 8 + 6 * pointer_size,
        "storage.size": header + 5 * pointer_size,
        "storage.write": header + pointer_size,
        "storage.result": header + 4 * pointer_size,
        "power.size": header + 4 * pointer_size,
        "power.subscribe": header + pointer_size,
        "power.renew_lease": header + 3 * pointer_size,
        "display.size": header + 3 * pointer_size,
        "display.subscribe": header + 2 * pointer_size,
        "motion.size": header + 3 * pointer_size,
        "motion.latest": header + 2 * pointer_size,
        "audio.size": header + 6 * pointer_size,
        "audio.write": header + 2 * pointer_size,
        "audio.subscribe": header + 5 * pointer_size,
        "input.size": header + 5 * pointer_size,
        "input.read": header + 2 * pointer_size,
        "input.subscribe": header + 4 * pointer_size,
    }


def host_tool(name):
    """A host compiler or binutil from PATH, skipping ESP-IDF's tool
    directories: with export.sh sourced, its clang comes first and has no
    multilib for the bare targets below."""
    tools = os.path.realpath(ESP_TOOLS)
    for directory in os.environ.get("PATH", "").split(os.pathsep):
        if os.path.realpath(directory).startswith(tools + os.sep):
            continue
        candidate = shutil.which(name, path=directory)
        if candidate is not None:
            return candidate
    return None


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
    host_objcopy = host_tool("objcopy")
    gcc = host_tool("gcc")
    if gcc is not None:
        result.append(("x86-64 gcc", [gcc, "-m64"], host_objcopy))
        result.append(("i386 gcc", [gcc, "-m32"], host_objcopy))
    clang = host_tool("clang")
    if clang is not None:
        llvm_objcopy = host_tool("llvm-objcopy") or host_objcopy
        for name, triple in (("aarch64 clang", "aarch64-none-elf"),
                             ("armv7e-m clang", "thumbv7em-none-eabi"),
                             ("riscv32 rv32imac clang", "riscv32-unknown-elf")):
            result.append((name, [clang, "--target=" + triple, "-ffreestanding"],
                           llvm_objcopy))
    return result


def probe(name, compiler, objcopy, workdir):
    obj = os.path.join(workdir, name.replace(" ", "_").replace("/", "_") + ".o")
    raw = obj + ".bin"
    command = compiler + ["-std=c11", "-O0", "-Wall", "-Wextra", "-pedantic", "-Werror", "-I" + INCLUDE,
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
            # rep4_storage.h first: it must include what it needs.
            handle.write("".join('#include "%s"\n' % header for header in reversed(HEADERS)) +
                         "int rep4_header_probe;\n")
    matrix = []
    for compiler in ("gcc", "clang"):
        path = host_tool(compiler)
        if path is not None:
            for standard in ("c11", "c17", "c23"):
                matrix.append(([path, "-std=" + standard], source_c))
    for compiler in ("g++", "clang++"):
        path = host_tool(compiler)
        if path is not None:
            for standard in ("c++17", "c++20"):
                matrix.append(([path, "-std=" + standard], source_cpp))
    for command, source in matrix:
        run = subprocess.run(command + ["-fsyntax-only", "-Wall", "-Wextra", "-pedantic",
                                        "-Werror", "-I" + INCLUDE, source], capture_output=True, text=True)
        label = " ".join([os.path.basename(command[0])] + command[1:])
        status = "ok" if run.returncode == 0 else "FAIL"
        print("header  %-22s %s" % (label, status))
        if run.returncode != 0:
            failures.append(label + ": " + run.stderr.strip().splitlines()[0])
    return failures


MANIFEST_SOURCE = """#include "rep/rep4.h"
REP4_MANIFEST(rep4_manifest, REP_PERMISSION_MIC,
              REP4_REQUIRE(REP_SVC_CORE, 1, 2, 0x11, 0x22),
              REP4_USE(REP_SVC_AUDIO_OUT, 1, 3));
"""


def manifest_matrix(workdir):
    """REP4_MANIFEST from C and C++ must emit the same .rep.abi bytes (T2)."""
    failures = []
    paths = {}
    for language in ("c", "cpp"):
        paths[language] = os.path.join(workdir, "manifest." + language)
        with open(paths[language], "w") as handle:
            handle.write(MANIFEST_SOURCE)
    matrix = []
    xtensa = find_tool("xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp-elf-gcc")
    if xtensa is not None:
        # The esp32s3 wrappers select the core (little-endian); the bare
        # xtensa-esp-elf drivers default to a different configuration.
        prefix = xtensa[: -len("gcc")]
        chip = os.path.join(os.path.dirname(xtensa), "xtensa-esp32s3-elf-")
        for compiler, standards, language in ((chip + "gcc", ("c11", "c23"), "c"),
                                              (chip + "g++", ("c++17", "c++20"), "cpp")):
            for standard in standards:
                matrix.append(("xtensa " + os.path.basename(compiler), compiler, standard,
                               language, prefix + "objcopy"))
    else:
        print("manifest xtensa                        SKIPPED (toolchain not found)")
    host_objcopy = host_tool("objcopy")
    for compiler, standards, language in (("gcc", ("c11", "c23"), "c"), ("clang", ("c11", "c23"), "c"),
                                          ("g++", ("c++17", "c++20"), "cpp"),
                                          ("clang++", ("c++17", "c++20"), "cpp")):
        path = host_tool(compiler)
        if path is None:
            continue
        for standard in standards:
            matrix.append(("host " + compiler, path, standard, language, host_objcopy))
    reference = None
    for label, compiler, standard, language, objcopy in matrix:
        label = "%s -std=%s" % (label, standard)
        obj = os.path.join(workdir, "manifest_%d.o" % len(label + str(reference)))
        raw = obj + ".bin"
        run = subprocess.run([compiler, "-std=" + standard, "-O2", "-Wall", "-Wextra", "-pedantic",
                              "-Werror", "-I" + INCLUDE, "-c", paths[language], "-o", obj],
                             capture_output=True, text=True)
        if run.returncode == 0:
            run = subprocess.run([objcopy, "-O", "binary", "--only-section=.rep.abi", obj, raw],
                                 capture_output=True, text=True)
        if run.returncode != 0:
            print("manifest %-30s FAIL" % label)
            failures.append(label + ": " + (run.stderr.strip().splitlines() or ["?"])[0])
            continue
        with open(raw, "rb") as handle:
            data = handle.read()
        words = struct.unpack("<8I", data[:32]) if len(data) >= 32 else ()
        problems = []
        if len(data) != 64 or words[1] != 4 or words[2] != 64 or words[4] != 2:
            problems.append("header %r, %d bytes" % (words, len(data)))
        elif struct.unpack("<HBBHH2I", data[32:48]) != (0x0001, 1, 1, 2, 1, 0x11, 0x22):
            problems.append("first declaration %r" % (struct.unpack("<HBBHH2I", data[32:48]),))
        if reference is None:
            reference = data
        elif data != reference:
            problems.append("bytes differ from the first compiler")
        print("manifest %-30s %s" % (label, "ok" if not problems else "FAIL"))
        failures.extend("%s: %s" % (label, problem) for problem in problems)
    return failures


SDK_APP_CPP = """#include "rep/rep4.h"
REP4_MANIFEST(rep4_manifest, 0, REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0));

namespace {
struct Counter {
    uint64_t total = 0;
    void add(uint64_t value) { total += value; }
    uint32_t average(uint64_t count) const { return (uint32_t)(total / count); } // libgcc __udivdi3
};
Counter counter;
struct Snapshot { uint32_t words[16]; };
Snapshot latest;
const rep_core_v1_t *core;

int32_t pass(const rep_context_v4_t *) { return 0; }
int32_t event(const rep_context_v4_t *, const rep_event_v4_t *event)
{
    Snapshot copy = {};                     // memset
    copy.words[0] = event->kind;
    latest = copy;                          // memcpy
    counter.add(event->monotonic_us);
    return counter.average(event->kind + 1U) == 0xFFFFFFFFU ? -1 : 0;
}
const rep_descriptor_v4_t descriptor = {REP4_ABI, sizeof(rep_descriptor_v4_t), pass, pass, event,
                                        pass, pass, pass, pass};
} // namespace

const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    core = table;
    return core != nullptr ? &descriptor : nullptr;
}
"""

SDK_APP_CMAKE = """cmake_minimum_required(VERSION 3.16)
project(sdk_check NONE)
include(%s)
rep4_add_app(NAME sdkcpp SOURCES app.cpp)
"""


def sdk_cpp_app(workdir):
    """sdk/cmake/Rep4App.cmake builds a C++ application (classes, default
    member initialisers, 64-bit division, structure copies) into an ABI 4
    ELF that the validator accepts with no import."""
    xtensa = find_tool("xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp-elf-gcc")
    cmake = shutil.which("cmake")
    if xtensa is None or cmake is None:
        print("sdk     C++ application               SKIPPED (toolchain or cmake not found)")
        return []
    source = os.path.join(workdir, "sdkcpp")
    build = os.path.join(source, "build")
    os.makedirs(source)
    with open(os.path.join(source, "app.cpp"), "w") as handle:
        handle.write(SDK_APP_CPP)
    module = os.path.join(os.path.dirname(INCLUDE), "sdk", "cmake", "Rep4App.cmake")
    with open(os.path.join(source, "CMakeLists.txt"), "w") as handle:
        handle.write(SDK_APP_CMAKE % module)
    environment = dict(os.environ, PATH=os.path.dirname(xtensa) + os.pathsep + os.environ.get("PATH", ""))
    for command in ([cmake, "-S", source, "-B", build], [cmake, "--build", build]):
        run = subprocess.run(command, capture_output=True, text=True, env=environment)
        if run.returncode != 0:
            print("sdk     C++ application               FAIL")
            return ["sdk C++ application: " + (run.stdout + run.stderr).strip()[-600:]]
    tool = os.path.join(os.path.dirname(INCLUDE), "tools", "roundie_elf.py")
    run = subprocess.run([sys.executable, tool, "inspect", os.path.join(build, "sdkcpp.app.elf")],
                         capture_output=True, text=True, env=environment)
    problems = []
    if run.returncode != 0:
        problems.append("inspect: " + (run.stdout + run.stderr).strip()[-300:])
    else:
        info = json.loads(run.stdout)
        if info.get("abi") != 4 or info.get("imports") != 0 or info.get("manifest_size") != 48:
            problems.append("abi %r imports %r manifest %r" % (info.get("abi"), info.get("imports"),
                                                                info.get("manifest_size")))
    print("sdk     %-30s %s" % ("C++ application", "ok" if not problems else "FAIL"))
    return ["sdk C++ application: " + problem for problem in problems]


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
        failures.extend(manifest_matrix(workdir))
        failures.extend(sdk_cpp_app(workdir))
    for failure in failures:
        print("FAIL " + failure)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
