# Gap audit: board, watchface parsers, import, tone/audio, main diagnostics, RN1 parser
Read-only; no repository file changed. Line refs: /home/user/roundie (N1 = /home/user/roundie-n1). Static reading only, nothing run.
No P0 or P1 found in this scope. All findings are P2.

B=components/roundie_board/boards/waveshare_s3_touch_lcd_1_85b

## F1 P2, INFERENCE, structural: screen off then on during an update leaves the panel without the update view
Sequence: OTA phase RECEIVING -> main/main.c:2293 creates the view; main/update_screen.c:32-33 lv_refr_now, then invalidation disabled.
Screen timeout or screen off: nothing inhibits it for OTA (keep_display is bench/storage only, main.c main loop; power_gui.c:351-353 inhibitors/leases, no OTA holder found).
User wakes -> power_gui.c:358-366 (or :374-378) roundie_board_display_restore resets the panel (B/board.c:630-650, memory lost, repaint=true)
-> lv_obj_invalidate is ignored while disabled -> blank/noise panel until the update ends; the "do not power off" text is gone.
Refutation tried: no lv_display_enable_invalidation or OTA check in power_gui.c. In nodev there is no OTA sender (DEV_OTA off), so it matters for dev builds and any future production OTA. Device test needed.

## F2 P2, VERIFIED (code), implementation: tap fires on an element inside a hidden layer
components/roundie_watchface/declarative.c apply() hides each object by its own condition only; tap() tests only the element's own
LV_OBJ_FLAG_HIDDEN, not its ancestors'. A RECT with a false condition and a child with an action and ALWAYS: the child is not drawn,
but a tap at its coordinates cycles the setting / requests a refresh. format.c allows this (element_valid has no rule against it).

## F3 P2, VERIFIED, implementation: Inbox listing cap counts ignored entries
main/storage_import.c ops_list stops at 24 directory entries of any kind (capacity ROUNDIE_IMPORT_LIST_MAX); classification runs later
(components/roundie_storage_mode/import.c scan()). >=24 junk entries ahead of a .rpk in Inbox (e.g. macOS "._" files) -> the package is never
seen, over_limit stays 0, the screen can say there are no packages. No error is reported.

## F4 P2, INFERENCE, structural: install consent carries no file identity
storage_import.c roundie_storage_import_decide() stores only install/skip; import.c roundie_import_decide() applies it to whatever is AWAITING.
File N's dialog times out (45 s) or a second tap arrives as file N+1 reaches AWAITING -> the answer can install N+1.
Refutation: a stale answer polled while WORKING is discarded, and the GUI hides the dialog between files, so the window is very narrow.

## F5 P2, VERIFIED (code) / trigger HYPOTHESIS, structural: reset during gauge CFGUPDATE is never recovered
Reset/panic/restart inside the up-to-7 s of roundie_bq27220_initialize (B/bq27220_config.c ENTER..EXIT) leaves the gauge (battery powered) in CFGUPDATE.
After boot: battery.initialized is false (B/board.c battery_read), so main.c gauge_ready never retries; roundie_bq27220_plan returns
REFUSE_STATE on CFGUPDATE; no other path sends EXIT_CFG_UPDATE. Gauging stays stopped until the gauge loses power, unless the chip has its
own timeout (not checked in the TRM). Reachable only with DESIGN_CAPACITY_MAH>0 (default 0) or the dev CAPACITY command.

## F6 P2, VERIFIED, implementation (latent): speaker_start failure leaves dangling handles
B/board.c roundie_board_speaker_start: the "codec interfaces", "es8311", "codec device" paths delete both I2S channels and clear codec_data, but leave
board->microphone_channel = receive (freed) and codec_control set; control/data/gpio/codec objects leak.
roundie_board_microphone_dma() would pass the NULL check on a freed handle. Not reachable today: roundie_audio_init returns before capture start,
and microphone_start refuses on codec_data==NULL.

## F7 P2, HYPOTHESIS, structural: draw cost of a hostile face is not bounded in practice
32 TICKS elements x 60 ticks = 1920 lv_draw_line calls per draw callback per strip (declarative.c draw_element). Limits are per element only.
Possibly a very slow GUI; watchdog reach and LVGL pool behaviour not measured.

## Hardening note (dev builds only)
N1 main/network_console.c memset(&command) is a dead store the compiler may drop (INFERENCE); the serial line buffers holding the base64
password are not wiped by this path. DEV_NETWORK is off in nodev.

## Checked, nothing found
- format.c: package/definition bounds, offsets, parent/depth, setting/resource indices, string table and templates: no out-of-bounds found.
  Odd RGB565 resource offsets are possible (unaligned pixels); ESP32-S3 scalar loads tolerate them (from memory, not verified).
- text.c, fallback.c, sensor_codec.c, rtc_time.c, bq27220 block/checksum/write bounds, tone.c, audio.c 735-end, display_scale.c, clock_diagnostic.c.
- N1 command.c + headers: base64 and word parsing bounded; no defect.

## Production (rep + nodev) compile/reach, from CMake, Kconfig and sdkconfig files (no build inspected)
| file | in nodev |
|---|---|
| gui_diagnostics.c | compiled and ACTIVE (roundie_gui_record/batch/bench_due every GUI pass; traces in PSRAM BSS); serial commands unreachable (DEV_PACKAGES off) |
| gauge_diagnostics.c | compiled; caller is under DEV_POWER, so unreachable; LEARN excluded |
| clock_diagnostic.c | compiled (pure); time-sync command path off |
| heap_audit.c, input_latency.c, watchdog_gap.c, memory_probe.c, audio_diagnostics.c | stubs only (HEAP_AUDIT, DEV_ELF, DEV_PACKAGES, DEV_AUDIO off) |
| stall_probe.c, face_diagnostics.c | empty (DEV_PACKAGES off) |
| board i2c_twdt_dump / P0 probes; N1 network_console | excluded |
| display_scale.c, update_screen.c | production code |
Note: ROUNDIE_RECOVERY_USB (RS1) defaults y and sdkconfig.nodev.defaults does not turn it off.

## Coverage
| file | fully read |
|---|---|
| B/board.c (1-1321) | yes |
| B/bq27220_config.c (+.h) | yes |
| B/sensor_codec.c (+.h) | yes |
| components/roundie_board/rtc_time.c | yes |
| roundie_watchface/format.c, declarative.c, fallback.c, text.c | yes |
| roundie_storage_mode/import.c (+header) | yes |
| roundie_audio/tone.c | yes |
| roundie_audio/audio.c (whole file, incl. 735-end) | yes |
| main/audio_diagnostics.c, clock_diagnostic.c, display_scale.c, face_diagnostics.c, gauge_diagnostics.c, gui_diagnostics.c, heap_audit.c, input_latency.c, memory_probe.c, stall_probe.c, update_screen.c, watchdog_gap.c | yes |
| main/main.c 1-60 and 1620-1828 | yes (those ranges; other parts only spot-checked) |
| N1 roundie_network/command.c, include/roundie_network_command.h, _credentials.h, _policy.h | yes |
| N1 roundie_network/include/roundie_network.h | no (not included by command.c) |
