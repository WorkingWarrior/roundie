#pragma once
#include "roundie_elf.h"
#include "roundie_platform.h"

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
bool roundie_elf_input_busy(void);
