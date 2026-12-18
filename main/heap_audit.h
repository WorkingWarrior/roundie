#pragma once

/* Diagnostic build only (Kconfig ROUNDIE_HEAP_AUDIT, internal-heap P1 audit,
 * docs/progress.md): logs every new low of the internal heap with its time
 * and, once after the boot, the per-task internal allocations. No-op when
 * the option is off. */
void roundie_heap_audit_start(void);
