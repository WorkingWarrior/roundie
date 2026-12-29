# Builds an ABI 4 application ELF from C and C++ sources with only the public
# SDK headers (include/rep). EXPERIMENTAL: ABI 4 is not frozen.
#
#   include(<roundie>/sdk/cmake/Rep4App.cmake)
#   rep4_add_app(NAME diag SOURCES diag.c [helper.cpp] [DEFINES KEY=VALUE ...])
#
# produces <NAME>.app.elf (stripped, for packaging) and <NAME>.app.debug.elf.
# The ELF imports nothing (docs/device-services.md section 3.2): libgcc is
# linked in, and C++ is built without exceptions, RTTI, thread-safe statics or
# a C++ runtime, so operator new, __cxa_* and the like are absent. Static
# objects that need dynamic initialisation are not supported (the loader runs
# no constructors); the import-free validation rejects code that needs them.
#
# Toolchain workaround (verified 2026-12-08, GNU ld 2.45 from
# esp-15.2.0_20251204): a -shared link that pulls a libgcc member such as
# _udivdi3.o aborts in ld ("double free or corruption"); discarding .eh_frame
# with a linker script fails instead in elf_xtensa_finish_dynamic_sections.
# So: partial link with libgcc, drop .eh_frame (ABI 4 has no unwinding), then
# the shared link.

set(REP4_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
get_filename_component(REP4_SDK_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../include" ABSOLUTE)

find_program(REP4_CC xtensa-esp32s3-elf-gcc REQUIRED)
find_program(REP4_CXX xtensa-esp32s3-elf-g++ REQUIRED)
find_program(REP4_OBJCOPY xtensa-esp-elf-objcopy REQUIRED)
find_program(REP4_STRIP xtensa-esp-elf-strip REQUIRED)
execute_process(COMMAND ${REP4_CC} -dumpfullversion OUTPUT_VARIABLE REP4_GCC_VERSION
                OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT REP4_GCC_VERSION STREQUAL "15.2.0")
    message(FATAL_ERROR "Use Roundie's pinned IDF v6.1 GCC 15.2.0 toolchain")
endif()

set(REP4_COMMON_FLAGS -Os -Wall -Wextra -Werror -mlongcalls -fPIC -fvisibility=hidden
    -ffunction-sections -fdata-sections -fno-builtin -fno-stack-protector
    -fno-tree-loop-distribute-patterns -I${REP4_SDK_INCLUDE})
set(REP4_C_FLAGS -std=c11)
set(REP4_CXX_FLAGS -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics
    -fno-use-cxa-atexit -fno-asynchronous-unwind-tables)

function(rep4_add_app)
    cmake_parse_arguments(APP "" "NAME" "SOURCES;DEFINES" ${ARGN})
    if(NOT APP_NAME OR NOT APP_SOURCES)
        message(FATAL_ERROR "rep4_add_app(NAME <name> SOURCES <files> [DEFINES ...])")
    endif()
    set(objects)
    set(dependencies)
    set(defines)
    foreach(define IN LISTS APP_DEFINES)
        list(APPEND defines -D${define})
    endforeach()
    file(GLOB headers ${REP4_SDK_INCLUDE}/rep/rep4*.h ${REP4_SDK_INCLUDE}/rep/rep4*.hpp)
    set(runtime ${REP4_SDK_ROOT}/src/rep4_runtime.c)
    foreach(source IN LISTS APP_SOURCES)
        if(source MATCHES "\\.(cpp|cc|cxx)$")
            # operator new and delete (rep4_heap.hpp); unused ones are
            # dropped by --gc-sections.
            list(APPEND runtime ${REP4_SDK_ROOT}/src/rep4_new.cpp)
            break()
        endif()
    endforeach()
    # memset/memcpy/memmove/memcmp: emitted by the compiler, never imported.
    foreach(source IN LISTS APP_SOURCES runtime)
        get_filename_component(path ${source} ABSOLUTE)
        get_filename_component(stem ${source} NAME)
        set(object ${APP_NAME}.${stem}.o)
        if(path MATCHES "\\.(cpp|cc|cxx)$")
            set(compiler ${REP4_CXX})
            set(language_flags ${REP4_CXX_FLAGS})
        else()
            set(compiler ${REP4_CC})
            set(language_flags ${REP4_C_FLAGS})
        endif()
        add_custom_command(OUTPUT ${object}
            COMMAND ${compiler} ${language_flags} ${REP4_COMMON_FLAGS} ${defines} -c ${path} -o ${object}
            DEPENDS ${path} ${headers} VERBATIM)
        list(APPEND objects ${object})
    endforeach()
    add_custom_command(OUTPUT ${APP_NAME}.app.elf ${APP_NAME}.app.debug.elf
        COMMAND ${REP4_CC} -nostdlib -r -Wl,--undefined=rep_app_entry_v4 ${objects} -lgcc
            -o ${APP_NAME}.partial.o
        COMMAND ${REP4_OBJCOPY} --remove-section=.eh_frame --remove-section=.rela.eh_frame
            ${APP_NAME}.partial.o ${APP_NAME}.linked.o
        COMMAND ${REP4_CC} -nostdlib -nostartfiles -shared
            -Wl,--gc-sections -Wl,-e,rep_app_entry_v4 -Wl,--undefined=rep4_manifest
            -Wl,-T,${REP4_SDK_ROOT}/ld/rep4-app.ld
            ${APP_NAME}.linked.o -o ${APP_NAME}.app.debug.elf
        COMMAND ${REP4_STRIP} --strip-unneeded --remove-section=.comment
            --remove-section=.got.loc --remove-section=.dynamic
            --remove-section=.xt.lit --remove-section=.xt.prop
            --remove-section=.xtensa.info -o ${APP_NAME}.app.elf ${APP_NAME}.app.debug.elf
        DEPENDS ${objects} ${REP4_SDK_ROOT}/ld/rep4-app.ld VERBATIM)
    add_custom_target(${APP_NAME} ALL DEPENDS ${APP_NAME}.app.elf)
endfunction()
