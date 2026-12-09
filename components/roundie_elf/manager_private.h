#pragma once
#include "roundie_elf.h"
#include "roundie_platform.h"
#include "rep/rep4_storage.h"

/* One persistent system executor; no direct invocation by diagnostics/GUI. */
bool roundie_elf_prepare(void);
void roundie_elf_cancel_prepare(void);
void roundie_elf_bind_executor(roundie_thread_t task);
bool roundie_elf_execute(const uint8_t *bytes, size_t size);
/* Wait hints returned by roundie_elf_step(), in microseconds. 0: a batch
 * used its whole budget with events still ready; the executor yields for at
 * least one tick before the next step. Otherwise the executor may sleep up to
 * the hint, and wakes earlier when roundie_elf_wake() is called. */
#define ROUNDIE_ELF_WAIT_SHORT_US 1U
#define ROUNDIE_ELF_WAIT_IDLE_US 10000U
uint32_t roundie_elf_step(int64_t now_us);
/* Implemented by the executor; any task, never blocks. Called after an event,
 * completion, hold release or control request is posted (section 9.4). */
void roundie_elf_wake(void);
/* ABI 4 storage service v1 (storage4.c): its table and its job slots, each
 * one admitted operation from submission until its result is released. */
#define ROUNDIE_ELF_STORAGE4_JOBS 4U
#include "sdkconfig.h"
#ifndef CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES
#define CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES 65536
#endif
#ifndef CONFIG_ROUNDIE_REP4_STORAGE_FILES
#define CONFIG_ROUNDIE_REP4_STORAGE_FILES 16
#endif
extern const rep_storage_service_v1_t roundie_elf_storage4_table;
void roundie_elf_storage4_released(uint32_t token); /* the release hook */
/* Timing of the slowest storage job (submission to completion) since the
 * last call, which resets it. Measurement only; read after the session's
 * jobs have finished (the worker writes it without a lock). */
typedef struct {
    int64_t total_us; /* submission to completion */
    int64_t wait_us;  /* queued until the worker took it */
    int64_t scan_us;  /* usage scan of a write */
    int64_t run_us;   /* the worker's run, the scan included */
    uint32_t files;   /* files the scan counted */
    uint32_t kind;
} roundie_elf_storage4_timing_t;
void roundie_elf_storage4_slowest(roundie_elf_storage4_timing_t *out);
bool roundie_elf_input_busy(void);
