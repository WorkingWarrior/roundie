/* Target part of the crash record (M9): the ELF digest and the panic hook.
 *
 * The panic hook records the exception context in the retained crash record
 * (roundie_elf_crash.h), then hands over to the unchanged ESP-IDF handler.
 * Linked with -Wl,--wrap=esp_panic_handler (CMakeLists.txt). It runs in the
 * panic context with the other core stalled and possibly with Flash cache
 * disabled: IRAM code, RTC data, inline helpers and IRAM backtrace functions
 * only; no logging, locks or allocation. Since M9.1 it never reads the
 * executor's guard page (idf/executor_stack.c): an exception frame or stack
 * pointer there is recorded as absent rather than dereferenced. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_attr.h"
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "hal/cache_ll.h"
#include "soc/extmem_reg.h"
#include "psa/crypto.h"
#include "xtensa_context.h"
#include "roundie_elf_crash.h"
#include "executor_stack.h"

bool roundie_elf_crash_digest(const uint8_t *bytes, size_t size, uint8_t digest[32])
{
    size_t length = 0;
    return psa_hash_compute(PSA_ALG_SHA_256, bytes, size, digest, 32, &length) == PSA_SUCCESS &&
        length == 32;
}

void __real_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info);

/* Inside the executor's unmapped guard page: reading there raises a cache
 * error (MMU entry fault) inside the panic handler. */
static inline bool IRAM_ATTR in_guard(const roundie_elf_crash_stack_t *stack, uint32_t address)
{
    return stack->stack_high != 0U && address >= stack->guard_low && address < stack->stack_low;
}

/* The lowest red-zone address whose word no longer holds the FreeRTOS stack
 * fill pattern, or `limit` if the red zone is untouched. Reads only the mapped
 * red zone, never the guard page. */
static uint32_t IRAM_ATTR red_zone_lowest_used(const roundie_elf_crash_stack_t *stack)
{
    const uint32_t fill = 0xa5a5a5a5U; /* tskSTACK_FILL_BYTE, IDF FreeRTOS */
    for (uint32_t address = stack->stack_low; address < stack->limit; address += 4U) {
        if (*(volatile const uint32_t *)address != fill) {
            return address;
        }
    }
    return stack->limit;
}

/* An overflow into the guard page raises no exception on the executor's core:
 * the cache reports an MMU entry fault through the cache error interrupt,
 * which IDF routes to core 0 and cannot attribute to a core ("Core -1", device
 * test E5b.2/P0). The frame is then another core's, so the faulting address,
 * EXTMEM_CACHE_MMU_FAULT_VADDR, is read here; it is valid while the MMU fault
 * status is set, which IDF clears at boot and never in the panic path.
 * Register reads, then a scan of the mapped red zone; IDF re-enables the
 * cache before any panic hook runs (panic_enable_cache), so the red zone is
 * readable even after a fault with the cache disabled.
 * roundie_elf_crash_guard_overflow() decides whether this is an overflow.
 * Needs CONFIG_ESP_PANIC_HANDLER_IRAM: with the panic handler in Flash, IDF
 * takes a nested exception before this hook runs (device test). */
static inline uint32_t IRAM_ATTR guard_cache_fault(const roundie_elf_crash_stack_t *stack)
{
    if (stack->stack_high == 0U || cache_ll_l1_get_illegal_error_intr_status(0, EXTMEM_MMU_ENTRY_FAULT_ST) == 0U) {
        return 0U;
    }
    uint32_t address = REG_READ(EXTMEM_CACHE_MMU_FAULT_VADDR_REG);
    bool executor_current = roundie_elf_stack_executor_current();
    if (!executor_current || !in_guard(stack, address)) {
        return 0U; /* the red zone is scanned only for a candidate */
    }
    if (!roundie_elf_crash_guard_overflow(stack, address, executor_current, red_zone_lowest_used(stack))) {
        return 0U;
    }
    return address;
}

/* Only the first panic of a boot is recorded: a fault while the first one is
 * handled (for example during the core dump) must not replace it. */
static DRAM_ATTR volatile bool panic_recorded;

void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    if (info != NULL && !panic_recorded) {
        panic_recorded = true;
        roundie_elf_crash_stack_t stack;
        roundie_elf_crash_executor_layout(&stack);
        roundie_elf_crash_fault_t fault = {
            .exception = (uint32_t)info->exception,
            .core = (uint32_t)info->core,
        };
        const XtExcFrame *frame = info->frame;
        if (frame != NULL && !in_guard(&stack, (uint32_t)frame) &&
            !in_guard(&stack, (uint32_t)frame + sizeof(*frame) - 1U)) {
            fault.frame = (uint32_t)frame;
            fault.pc = (uint32_t)frame->pc;
            fault.exccause = (uint32_t)frame->exccause;
            fault.excvaddr = (uint32_t)frame->excvaddr;
            fault.sp = (uint32_t)frame->a1;
            /* The same walk and sanity checks as esp_backtrace_print_from_frame:
             * stop at the first frame whose stack pointer or PC is not sane,
             * and before any read of the guard page. */
            esp_backtrace_frame_t walk = {
                .pc = frame->pc, .sp = frame->a1, .next_pc = frame->a0, .exc_frame = frame,
            };
            fault.frames[0] = esp_cpu_process_stack_pc(walk.pc);
            fault.depth = 1;
            bool sane = esp_stack_ptr_is_sane(walk.sp) && !in_guard(&stack, walk.sp - 16U) &&
                !in_guard(&stack, walk.sp);
            while (sane && fault.depth < ROUNDIE_ELF_CRASH_FRAMES && walk.next_pc != 0) {
                if (!esp_backtrace_get_next_frame(&walk)) {
                    sane = false;
                } else {
                    fault.frames[fault.depth] = esp_cpu_process_stack_pc(walk.pc);
                    fault.depth++;
                    sane = !in_guard(&stack, walk.sp - 16U) && !in_guard(&stack, walk.sp);
                }
            }
        }
        uint32_t guard_address = guard_cache_fault(&stack);
        if (guard_address != 0U) {
            fault.excvaddr = guard_address; /* classified as a stack overflow */
        }
        roundie_elf_crash_fault(&fault);
    }
    __real_esp_panic_handler(info);
}
