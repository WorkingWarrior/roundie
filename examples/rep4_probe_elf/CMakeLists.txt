cmake_minimum_required(VERSION 3.16)
project(rep4_probe NONE)
find_program(REP_CC xtensa-esp32s3-elf-gcc REQUIRED)
find_program(REP_STRIP xtensa-esp-elf-strip REQUIRED)
execute_process(COMMAND ${REP_CC} -dumpfullversion OUTPUT_VARIABLE REP_GCC
                OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT REP_GCC STREQUAL "15.2.0")
    message(FATAL_ERROR "Use Roundie's pinned IDF v6.1 GCC 15.2.0 toolchain")
endif()
set(REP4_TEST_VARIANT "0" CACHE STRING
    "0 valid, 1 firmware import, 2 ABI 3 import, 3 ABI 5, 4 no core")
find_program(REP_OBJCOPY xtensa-esp-elf-objcopy REQUIRED)
# ABI 4 imports nothing (docs/device-services.md 3.2): libgcc helpers are
# linked into the ELF instead of being resolved from firmware.
#
# Toolchain workaround (verified 2026-12-08, GNU ld 2.45 from
# esp-15.2.0_20251204): a -shared link that pulls a libgcc member such as
# _udivdi3.o aborts in ld ("double free or corruption"); discarding .eh_frame
# with a linker script fails instead in elf_xtensa_finish_dynamic_sections.
# The member's .eh_frame triggers it. So: partial link with libgcc, drop
# .eh_frame (ABI 4 has no unwinding), then the shared link.
add_custom_command(OUTPUT probe.app.elf probe.app.debug.elf
    COMMAND ${REP_CC} -std=c11 -Os -Wall -Wextra -Werror -mlongcalls
        -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections
        -fno-builtin -fno-stack-protector
        -DREP4_TEST_VARIANT=${REP4_TEST_VARIANT}
        -I${CMAKE_CURRENT_SOURCE_DIR}/../../include
        -c ${CMAKE_CURRENT_SOURCE_DIR}/probe.c -o probe.o
    COMMAND ${REP_CC} -nostdlib -r -Wl,--undefined=rep_app_entry_v4 probe.o -lgcc -o probe.partial.o
    COMMAND ${REP_OBJCOPY} --remove-section=.eh_frame --remove-section=.rela.eh_frame
        probe.partial.o probe.linked.o
    COMMAND ${REP_CC} -nostdlib -nostartfiles -shared
        -Wl,--gc-sections -Wl,-e,rep_app_entry_v4 -Wl,--undefined=rep4_manifest
        -Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/../hello_elf/text-padding.ld
        probe.linked.o -o probe.app.debug.elf
    COMMAND ${REP_STRIP} --strip-unneeded --remove-section=.comment
        --remove-section=.got.loc --remove-section=.dynamic
        --remove-section=.xt.lit --remove-section=.xt.prop
        --remove-section=.xtensa.info -o probe.app.elf probe.app.debug.elf
    DEPENDS probe.c ../hello_elf/text-padding.ld ../../include/rep/rep4.h VERBATIM)
add_custom_target(elf ALL DEPENDS probe.app.elf)
