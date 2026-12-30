# Native application crash diagnostics (M9)

Native ELF applications run unisolated in the firmware address space
(spec §§4–10). A fault in one of them is a firmware panic; Boot Guard then
counts the failed start and may enter Safe Mode (`docs/boot-guard.md`). Before
M9 the panic printed a backtrace on the console only, and the run-time
addresses could not be tied to the application that was loaded. M9 adds a
small retained record and an offline symbolizer. Neither changes the REP ABI,
the Flash layout or the panic behaviour.

## Retained crash record

Implementation: `components/roundie_elf/crash.c` (logic, host-tested) and
`components/roundie_elf/idf/crash_target.c` (SHA-256 and panic hook).
Header: `components/roundie_elf/include/roundie_elf_crash.h`. The record is
firmware-internal and versioned (`RCR1`, version 2 since M9.1; a version 1
record from older firmware reads as absent); it is not part of the REP ABI.

| Moment | What is written |
| --- | --- |
| Application relocated (`idf/loader.c`) | Record reset; instance, SHA-256 of the ELF bytes (as package `elf_digest`), five-section map `{ELF vaddr, load address, size}` (text, bss, data, rodata, drlro) and the instruction-bus address of text; `loaded = 1` |
| Application unloaded | `loaded = 0`; an earlier fault is kept |
| Panic (`__wrap_esp_panic_handler`) | PC, EXCCAUSE (or panic pseudo-cause), EXCVADDR, SP, panic exception kind, core, and up to 8 backtrace PCs; `fault = 1`; then the normal IDF panic handler runs |
| Panic, since M9.1 | Also: the exception-frame address, the executor phase (`idle`, `load`, `callback`, `unload`), the trigger (0 exception, 1 executor stack monitor, 2 foreign), the PC latched by the stack monitor, and the executor stack layout `[guard, stack_low, limit, top, armed]` ([elf-runtime-hardening-m9-1.md](elf-runtime-hardening-m9-1.md)). A frame or stack pointer inside the unmapped guard page is not read: frame fields stay 0 |
| Boot (`main.c`, before any load) | A valid record is copied for reading; an invalid one is reset |

Properties:

- Lives in `RTC_NOINIT` memory: survives software and panic resets, not power
  loss. It is readable after the panic reset into normal boot or Safe Mode and
  stays until the next application load.
- A CRC-32 covers the record. A torn update (panic during a write) fails the
  check and the record reads as absent. The panic path uses byte loops in
  IRAM, no libc and no locks. If the record is not intact at panic time, the
  fault details are still kept without an application context.
- The panic hook is linked with `-Wl,--wrap=esp_panic_handler`;
  `esp_panic_handler` is called from a separate IDF translation unit, so the
  wrap applies. The backtrace walk stops at the first insane stack pointer.
- `roundie_elf_crash_locate()` maps a run-time address to `(section, ELF
  vaddr)`. Text matches either its data-bus or its instruction-bus address.

At boot, a recorded fault is logged once as a warning
(`Previous panic: pc=… application=… elf_pc=…`).

## Reading it: `RS1 CRASH`

`RS1 CRASH` is a read-only operation of the recovery protocol
(`main/recovery_diagnostics.c`). It works in normal boot and in Safe Mode and
changes no state. Reply:

```text
!RS1 <id> 0 {"crash":{"valid":0}}
!RS1 <id> 0 {"crash":{"valid":1,"loaded":1,"fault":1,"instance":7,"digest":"<64 hex>",
  "text_exec":…,"sections":[[vaddr,addr,size]×5],"pc":…,"cause":…,"vaddr":…,"sp":…,
  "exception":…,"core":…,"frames":[…],"frame":…,"phase":"callback","trigger":0,
  "monitor_pc":…,"stack":[guard,stack_low,limit,top,armed],"origin":"app_code","firmware":"<16 hex>"}}
```

The reply is one line (wrapped here) of at most 1024 bytes (768 before M9.1).

`firmware` (record version 4, 2026-12-09) is the first 8 bytes of the ELF
SHA-256 of the firmware that panicked, stamped by the panic hook; all zero
when the fault came before `app_main` stamped it. STATUS `elf` and the NVS
copy's `image` are the image of the boot that read the record, which differs
after a rollback or an OTA. `tools/roundie_crash.py` looks the ELF up in the
build archive that `tools/roundie_ota.py upload` fills
(`tools/roundie_build_archive.py`; `~/.local/share/roundie/builds` or
`$ROUNDIE_BUILD_ARCHIVE`). A record of an older version reads as absent
after the update.

`origin` is computed when the reply is formatted (`roundie_elf_crash_classify()`,
host-tested), first match wins:

| Origin | Condition |
| --- | --- |
| `app_stack_overflow` / `executor_stack_overflow` | Monitor trigger, SP below the monitor limit, or EXCVADDR in the guard page; `app_` when an image was loaded and the phase was `load` or `callback` |
| `app_code` | An image was loaded and PC lies in its text |
| `app_callback` | Phase `load`/`callback`, SP on the executor stack, PC in firmware (for example an SDK or libc call made by the application) |
| `core_while_app_active` | Phase `load`/`callback`, SP elsewhere |
| `executor_core` | SP on the executor stack, no application running |
| `core` | Anything else |

The classification is an attribution aid, not proof: an application can
corrupt firmware memory and leave the fault to be taken later in `core`. Firmware before
0.3.56 answers `CRASH` as an unknown operation, which the tool reports as
unsupported (exit code 3).

## Offline symbolization: `tools/roundie_crash.py`

The example builds keep the unstripped link output beside the installed file:
`X.app.elf` (stripped, installed, digest in the package) and
`X.app.debug.elf` (with `.symtab`). Producing the debug ELF does not change the
stripped bytes: all 14 example ELFs were byte-identical to the previous build
(verified with the target toolchain, GCC 15.2.0 xtensa). Adding `-g` did change
two stripped images, so the examples have function names, not line numbers.

```bash
python3 tools/roundie_crash.py --port /dev/serial/by-id/<board> --elf build/examples --firmware build/roundie.elf
```

```bash
python3 tools/roundie_crash.py --report crash.json --elf path/to/fault.app.elf
```

The tool:

1. reads the record (from the board, or a saved reply or JSON object);
2. finds the `*.app.elf` whose SHA-256 equals the recorded digest and reads
   function and object symbols from its `.app.debug.elf`;
3. maps PC, each backtrace frame and a faulting data address inside the image
   to `section + ELF address + symbol+offset`;
4. names addresses outside the image from `--firmware`, if given.

It parses ELF32 directly and needs no toolchain. When no file matches the
digest, addresses are still mapped to ELF offsets. Tests:
`tests/test_roundie_crash.py` (synthetic ELF32), `tests/test_elf.c`
(`crash_tests`, `crash_classify_tests`), `tests/test_boot_guard.c` (`RS1 CRASH`
formatting).

Limits:

- The backtrace is the walk available in the panic handler. A corrupted stack
  ends it early, and a fault in a leaf function may report the caller only
  through `a0`.
- Application data is not captured: only addresses.
- One record. A second panic before the next load overwrites the first fault.
- Power loss clears it.

## Coredump (developer images)

`rep` writes a core dump to the existing `coredump` partition (`0xfe0000`,
128 KiB, `partitions/rep.csv`) on a panic; `rep-nodev` keeps capture off. The
owner approved this for the developer variant on 2026-12-30; production is a
separate decision. No partition-table change.

- **Content.** ELF format with SHA-256: registers, TCBs and the used part of
  every task stack (at most 64 tasks). `.bss`, `.data` and the heap are not
  captured. Application code is loader-owned PSRAM and is not in the dump: the
  retained record (digest and section map) ties its PCs to the ELF.
- **Read.** `idf.py -B <build> -p <port> coredump-info` (or `coredump-debug`)
  with the build whose ELF is on the board. It resets the board. A new panic
  overwrites the dump.
- **Sensitive data.** Stacks can hold user data or network credentials. Never
  commit or publish a dump or its raw memory listing; share only the decoded
  backtrace.
- **Cost (1.85B `rep` build, map diff with capture off).** Static DIRAM
  +10,128 B: `espcoredump` 7,175 (of it `.bss` 2,712, which holds the 1,792 B
  dump stack that external task stacks require), FreeRTOS snapshot code in
  IRAM 1,270, `spi_flash` 1,041, other 642. On the board the free, minimum and
  largest internal figures fall by about the same 10 to 12 KB. `rep-nodev`
  pays nothing. Compare stage figures only between images with the same
  capture setting; readings on `rep` are lower than production, never higher.
- **Panic path.** The panic handler writes Flash before the restart; the crash
  record is stored first (`--wrap=esp_panic_handler`), and only for the first
  panic of a boot, so a fault during the dump does not replace it. An exception
  frame in the executor's guard page may make the dump itself fault (from
  source, not reproduced); the record is kept.
- **Board verification: PENDING.** A decoded dump from the fault_elf `store`
  and `stack` cases (the `stack` case may leave the stack pointer in the guard
  page), its size, the time to restart, no watchdog report during the write,
  unchanged RS1 CRASH, Safe Mode and OTA rollback behaviour, and a panic while
  an OTA confirmation is pending.

## Device status

**Verified on the 1.85B board (0.3.56, 2026-11-20):** `fault_elf` `store`
gave a valid record readable in Safe Mode and after RS1 REBOOT. The tool named
the faulting instruction (`event+0x12`, a store through null, checked with
objdump) and the firmware callers. With `stack`, the record named the loaded
application by digest, while the PC was a firmware ISR on the other core.
Details: [m9-stabilization.md](m9-stabilization.md) §4.

**PENDING:**

- a panic while an OTA confirmation is pending;
- a torn record. Host-tested only: the record checksum is covered in
  `tests/test_elf.c`.
