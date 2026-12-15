cmake_minimum_required(VERSION 3.16)
project(rep_fault NONE)
find_program(REP_CC xtensa-esp32s3-elf-gcc REQUIRED)
find_program(REP_STRIP xtensa-esp-elf-strip REQUIRED)
execute_process(COMMAND ${REP_CC} -dumpfullversion OUTPUT_VARIABLE REP_GCC
                OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT REP_GCC STREQUAL "15.2.0")
    message(FATAL_ERROR "Use Roundie's pinned IDF v6.1 GCC 15.2.0 toolchain")
endif()
# name:FAULT_KIND; 8 is the desktop-only signed overflow (tests/test_desktop.py).
foreach(entry hang:1 load:2 store:3 illegal:4 fetch:5 intwdt:6 stack:7 alloca:9)
    string(REPLACE ":" ";" pair "${entry}")
    list(GET pair 0 name)
    list(GET pair 1 kind)
    add_custom_command(OUTPUT ${name}.app.elf ${name}.app.debug.elf
        COMMAND ${REP_CC} -std=c11 -Os -Wall -Wextra -Werror -mlongcalls -DFAULT_KIND=${kind}
            -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections
            -fno-builtin -fno-stack-protector -fno-optimize-sibling-calls
            -Wno-infinite-recursion -nostdlib -nostartfiles -shared
            -Wl,--gc-sections -Wl,-e,rep_app_entry_v2 -Wl,--undefined=rep_abi_metadata
            -Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/../hello_elf/text-padding.ld
            -I${CMAKE_CURRENT_SOURCE_DIR}/../../include
            ${CMAKE_CURRENT_SOURCE_DIR}/fault.c -o ${name}.app.debug.elf
        COMMAND ${REP_STRIP} --strip-unneeded --remove-section=.comment
            --remove-section=.got.loc --remove-section=.dynamic
            --remove-section=.xt.lit --remove-section=.xt.prop
            --remove-section=.xtensa.info -o ${name}.app.elf ${name}.app.debug.elf
        DEPENDS fault.c ../hello_elf/text-padding.ld ../../include/rep/rep_app_v2.h VERBATIM)
    list(APPEND outputs ${name}.app.elf)
endforeach()
add_custom_target(elf ALL DEPENDS ${outputs})
