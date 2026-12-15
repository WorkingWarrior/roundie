#pragma once

/* Retained native-application crash record (M9, version 2 since M9.1). Firmware-internal; not part
 * of the REP ABI and not a coredump.
 *
 * The loader records the loaded image's identity and section map when an
 * application is relocated and clears it on unload. A panic records the
 * exception PC, cause, address and a short backtrace. The record lives in RTC
 * memory that survives software and panic resets, not power loss, and stays
 * until the next application load, so it is readable after a restart into
 * Safe Mode and after the RS1 REBOOT back. A torn write (a panic during an
 * update) fails the checksum and the record is reported as absent. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ROUNDIE_ELF_CRASH_SECTIONS 5U /* loader order: text, bss, data, rodata, drlro */
#define ROUNDIE_ELF_CRASH_FRAMES 8U
#define ROUNDIE_ELF_CRASH_FIRMWARE 8U

typedef struct {
    uint32_t vaddr; /* address in the ELF file's address space */
    uint32_t addr;  /* load address (data bus for text) */
    uint32_t size;
} roundie_elf_crash_section_t;

typedef struct {
    uint32_t instance;
    uint8_t digest[32];  /* SHA-256 of the ELF bytes, as package elf_digest */
    uint32_t text_exec;  /* instruction-bus address of the text section */
    roundie_elf_crash_section_t sections[ROUNDIE_ELF_CRASH_SECTIONS];
} roundie_elf_crash_context_t;

/* What the executor was doing when the panic hit (M9.1). Set by the manager
 * on the executor; read by the panic hook. */
typedef enum {
    ROUNDIE_ELF_PHASE_IDLE = 0,     /* no application code is running */
    ROUNDIE_ELF_PHASE_LOAD = 1,     /* relocation, entry point and v1 on_start */
    ROUNDIE_ELF_PHASE_CALLBACK = 2, /* an application callback is running */
    ROUNDIE_ELF_PHASE_UNLOAD = 3,   /* the image is being released */
} roundie_elf_crash_phase_t;

/* What raised the panic. */
typedef enum {
    ROUNDIE_ELF_TRIGGER_EXCEPTION = 0, /* CPU exception, abort, watchdog, ... */
    ROUNDIE_ELF_TRIGGER_MONITOR = 1,   /* executor stack-pointer monitor (idf/executor_stack.c) */
    ROUNDIE_ELF_TRIGGER_FOREIGN = 2,   /* the monitor fired while another task ran on its core */
} roundie_elf_crash_trigger_t;

/* Classification of a recorded panic (roundie_elf_crash_classify). Only the
 * APP_* origins attribute the panic to the loaded application. */
typedef enum {
    ROUNDIE_ELF_ORIGIN_NONE = 0,                  /* no panic recorded */
    ROUNDIE_ELF_ORIGIN_CORE = 1,                  /* firmware, no application running */
    ROUNDIE_ELF_ORIGIN_CORE_WHILE_APP_ACTIVE = 2, /* firmware off the executor while an app ran */
    ROUNDIE_ELF_ORIGIN_EXECUTOR_CORE = 3,         /* executor stack, no application code running */
    ROUNDIE_ELF_ORIGIN_EXECUTOR_STACK_OVERFLOW = 4, /* executor stack limit crossed, no app code running */
    ROUNDIE_ELF_ORIGIN_APP_CODE = 5,              /* PC inside the loaded application text */
    ROUNDIE_ELF_ORIGIN_APP_CALLBACK = 6,          /* executor, firmware PC, during an app callback */
    ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW = 7,    /* executor stack limit crossed during app code */
} roundie_elf_crash_origin_t;

/* Executor stack, ascending addresses: [guard_low, stack_low) unmapped guard
 * page, [stack_low, limit) red zone, [limit, stack_high) usable stack. All
 * zero when the executor has no guarded stack (host builds). */
typedef struct {
    uint32_t guard_low;
    uint32_t stack_low;
    uint32_t limit;      /* stack-pointer monitor threshold */
    uint32_t stack_high;
    uint32_t armed;      /* 1 when the monitor was armed and self-tested */
} roundie_elf_crash_stack_t;

typedef struct {
    uint32_t pc;
    uint32_t exccause; /* Xtensa EXCCAUSE, or the panic pseudo-cause */
    uint32_t excvaddr;
    uint32_t sp;
    uint32_t exception; /* panic_exception_t */
    uint32_t core;
    uint32_t depth;     /* valid entries in frames */
    uint32_t frames[ROUNDIE_ELF_CRASH_FRAMES];
    uint32_t phase;      /* roundie_elf_crash_phase_t */
    uint32_t trigger;    /* roundie_elf_crash_trigger_t */
    uint32_t monitor_pc; /* PC the stack-pointer monitor latched; 0 if it did not fire */
    uint32_t frame;      /* address of the exception frame; 0 when not read */
    roundie_elf_crash_stack_t stack;
    /* First bytes of the SHA-256 of the firmware ELF that panicked
     * (esp_app_desc_t.app_elf_sha256), stamped by roundie_elf_crash_fault:
     * after a rollback or an OTA the next boot runs another image, so this,
     * not the running image, finds the ELF to symbolize firmware addresses
     * (tools/roundie_build_archive.py). Zero when not set this boot. */
    uint8_t firmware[ROUNDIE_ELF_CRASH_FIRMWARE];
} roundie_elf_crash_fault_t;

typedef struct {
    bool loaded;  /* an application was loaded when the record was last written */
    bool fault;   /* a panic was recorded since the last application load */
    roundie_elf_crash_context_t context;
    roundie_elf_crash_fault_t details;
} roundie_elf_crash_report_t;

/* Once at boot, before any application load: keep a copy of the retained
 * record for roundie_elf_crash_last(). */
void roundie_elf_crash_boot(void);
/* Once at boot: the running firmware's ELF SHA-256, for faults of this boot. */
void roundie_elf_crash_firmware(const uint8_t elf_sha256[32]);
/* After roundie_elf_crash_boot(): the ELF digest of the application this
 * reset is attributed to, or NULL. Only a panic or watchdog reset
 * (fault_reset) with this reset's own record (fresh), an application loaded
 * and an origin in the application (app_code, app_callback,
 * app_stack_overflow) qualifies (docs/safe-mode.md, "Application faults"). */
const uint8_t *roundie_elf_crash_attributed_digest(bool fault_reset);
/* Executor: the image is relocated / about to be released. */
void roundie_elf_crash_loaded(const roundie_elf_crash_context_t *context);
void roundie_elf_crash_unloaded(void);
/* Executor: what it is doing now (roundie_elf_crash_phase_t). A plain
 * store, read by the panic hook. */
void roundie_elf_crash_phase(uint32_t phase);
uint32_t roundie_elf_crash_current_phase(void);
/* Once, when the executor stack is set up and again when its monitor is
 * armed: the layout copied into every later fault. */
void roundie_elf_crash_executor(const roundie_elf_crash_stack_t *stack);
void roundie_elf_crash_executor_layout(roundie_elf_crash_stack_t *out);
/* Panic hook only (IRAM-safe): whether a cache MMU fault at `address` is
 * evidence of an executor stack overflow. The address alone is not: any core
 * can touch the guard page, and the cache cannot say which one did. All must
 * hold:
 *  - the executor is the task running on its core;
 *  - the address lies in the guard page no deeper than
 *    ROUNDIE_ELF_CRASH_GUARD_WINDOW below its top (the largest frame one
 *    `entry` can allocate; a deeper first access needs `movsp`/alloca);
 *  - the executor's stack was really used below the monitor limit:
 *    `lowest_used`, the lowest red-zone address no longer holding the
 *    FreeRTOS fill pattern, is below `limit` (the per-boot self-test only
 *    descends relative to the current SP, never into the red zone).
 * Anything else keeps the conservative classification. */
#define ROUNDIE_ELF_CRASH_GUARD_WINDOW 32768U
bool roundie_elf_crash_guard_overflow(const roundie_elf_crash_stack_t *stack, uint32_t address,
                                      bool executor_current, uint32_t lowest_used);
/* Stack-pointer monitor interrupt only (IRAM-safe): the PC it latched and
 * whether the executor was the running task, just before it aborts. */
void roundie_elf_crash_monitor(uint32_t pc, bool executor);
/* Same interrupt: a trigger with no stack pointer below the limit, ignored;
 * the count is reported by RS1 HEALTH. */
void roundie_elf_crash_monitor_spurious(void);
uint32_t roundie_elf_crash_monitor_spurious_count(void);
/* Same interrupt: an ignored trigger past the per-tick budget left the monitor
 * off until the next tick of its core (P0). Then the tick hook: the monitor is
 * back on after `off_us`. Both IRAM-safe; RS1 HEALTH reports the count, the
 * longest time off and the total time off. */
void roundie_elf_crash_monitor_deferred(void);
void roundie_elf_crash_monitor_rearmed(uint32_t off_us);
uint32_t roundie_elf_crash_monitor_deferred_count(void);
uint32_t roundie_elf_crash_monitor_off_max_us(void);
uint32_t roundie_elf_crash_monitor_off_total_ms(void);
/* Panic handler only: IRAM-safe, no locks, no libc. Adds the phase, the
 * monitor state and the executor layout to the given details. */
void roundie_elf_crash_fault(const roundie_elf_crash_fault_t *fault);
/* Where the recorded panic came from; pure function of the report. */
roundie_elf_crash_origin_t roundie_elf_crash_classify(const roundie_elf_crash_report_t *report);
/* Short stable names for RS1 CRASH and the host tool. */
const char *roundie_elf_crash_origin_name(roundie_elf_crash_origin_t origin);
const char *roundie_elf_crash_phase_name(uint32_t phase);
/* The record found at boot; false when none was valid. */
bool roundie_elf_crash_last(roundie_elf_crash_report_t *out);
/* The record found at boot holds a fault no earlier boot has read: the fault
 * belongs to the reset this boot follows. Later boots still report the
 * record (RS1 CRASH) but no longer as fresh. */
bool roundie_elf_crash_fresh(void);

/* SHA-256 of the ELF bytes (platform part; ESP-IDF: idf/crash_target.c). */
bool roundie_elf_crash_digest(const uint8_t *bytes, size_t size, uint8_t digest[32]);

/* Map a run-time address to the ELF address space. Returns the section index
 * (0 text, ...) and the ELF virtual address, or -1 when the address is outside
 * the loaded image. Text matches either bus address. */
int roundie_elf_crash_locate(const roundie_elf_crash_context_t *context, uint32_t address,
                             uint32_t *vaddr);
