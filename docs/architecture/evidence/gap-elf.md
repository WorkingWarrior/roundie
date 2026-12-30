# Gap audit: roundie_elf / app_ui render / packages (read-only, static; nothing built or run; tree not modified)

No P0 or P1 found in these files.

## Findings

### G1 (P2, implementation, VERIFIED by source) time.now and deadline.read write past the checked range
- components/roundie_elf/deadline4.c:116+130 and :153+172 validate only `sizeof(*out)` (app_range), then call rep4_struct_write.
- rep4_struct.c:46 zero-fills `struct_size - sizeof` bytes, with struct_size taken from the app's buffer.
- Sequence: app declares `rep_time_t t;` with struct_size left as stack garbage (e.g. 0x40000000) and calls time->now(&t).
  Range check passes, system code memsets about 1 GB from &t, panic (likely blamed on the app callback).
- Every other sized output (display4, draw4, ui4, audio4, input4, motion4, power4, core) uses roundie_elf_struct_output
  (manager.c:378-380), which checks the declared size and returns REP_ERR_INVALID.
- Refutation: native apps are not memory-isolated, so this is no privilege problem; it is a missing contract check.
- Fix: use roundie_elf_struct_output in both.

### G2 (P2, implementation, VERIFIED) "oldest fired alarm" compares mixed units
- deadline4_state.c:154 orders by `due_us + utc_s`: microseconds of the retained clock for relative records,
  UTC seconds (~1.8e9) for absolute ones.
- Sequence: an absolute alarm fires first; a relative record due at retained time < ~30 min (due_us < 1.8e9) fires later and is shown first.
  After 30 min of retained clock a relative one always sorts behind absolute ones. Only the display order is wrong; each is still shown after acknowledge.

### G3 (P2, hardening, HYPOTHESIS, Linux host only) x86_64 validator allows relocations into data ld.so reads later
- validate_x86_64.c:420 accepts any 8-byte target in a PF_W segment; no rule keeps DT_SYMTAB (:321) or .dynamic out of relocation targets.
- A RELATIVE entry could rewrite a symbol entry that a later GLOB_DAT/64 reads (for example into IFUNC, which runs at load).
  No working construction was made (the written value is ASLR-dependent). Device firmware is not affected.

## Tried and refuted
- draw4.c:561-565 reads the slot after unlock: a close in that window only yields unused completion values; op_finish returns STOPPING
  for a detached op (rep4_core.c:623) and the worker frees the slot (draw4.c:572). No leak or double free.
- draw4 frame lifetime: GUI copy is under a hold; partial allocation in frames_allocate is rolled back; rect bounds checked.
- render.c:523 cached system_screen: launcher, watchface and main screens are persistent (deleted only on creation failure/Safe Mode).
- render.c:340 set_color on NULL needles after a partial create: bridge.c sets status.error and drops later commands.
- main.c:2275 lv_obj_clean under a live app view: runs only when app_ui.generation == 0.
- render.c:436 canvas stride/alignment: no LV_DRAW_BUF_STRIDE_ALIGN/ALIGN override found, defaults fit width*2.
- audio_in4 open vs early end/failed submit: session and operation are each ended once.
- Package envelope and resources parsing (format.c, resources.c, resource_read.c, manager.c:57-227): bounds and allocations checked.
- executor_stack partial init: block is kept once the guard is unmapped; layout.stack_high == 0 refuses creation.

Already in lifecycle-concurrency.md and not repeated: F3 (lost alarm flush), F23 (deadline timer), F28 (frame hold in Safe Mode).

## Coverage
Scope note: files outside the list (manager.c of roundie_elf, rep4_core.c, bridge.c, app_runtime.c) were read only in excerpts.

| file | fully read |
|---|---|
| components/roundie_elf/rep4_events.c | yes |
| components/roundie_elf/rep4_handles.c | yes |
| components/roundie_elf/rep4_struct.c | yes |
| components/roundie_elf/crash.c | yes |
| components/roundie_elf/deadline4_state.c | yes |
| components/roundie_elf/dispatch_hist.c | yes |
| components/roundie_elf/display4.c | yes |
| components/roundie_elf/display4_state.c | yes |
| components/roundie_elf/draw4_state.c | yes |
| components/roundie_elf/audio_in4_state.c | yes |
| components/roundie_elf/log_ring.c | yes |
| components/roundie_elf/motion4_state.c | yes |
| components/roundie_elf/motion_sampler.c | yes |
| components/roundie_elf/random4.c | yes |
| components/roundie_elf/random4_state.c | yes |
| components/roundie_elf/validate_x86_64.c | yes |
| components/roundie_elf/draw4.c | yes |
| components/roundie_elf/audio_in4.c | yes |
| components/roundie_elf/deadline4.c | yes |
| components/roundie_elf/idf/crash_target.c | yes |
| components/roundie_elf/idf/executor_stack.c | yes |
| components/roundie_app_ui/render.c | yes |
| components/roundie_packages/format.c | yes |
| components/roundie_packages/resource_read.c | yes |
| components/roundie_packages/resources.c | yes |
| components/roundie_packages/manager.c | no (lines 1-330 as assigned, plus 540-582) |
