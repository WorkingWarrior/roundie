cmake_minimum_required(VERSION 3.16)
project(rep4_diag NONE)
include(${CMAKE_CURRENT_SOURCE_DIR}/../../sdk/cmake/Rep4App.cmake)
# One ELF for every board; the fault builds are for device tests only
# (docs/rep4-diag.md).
rep4_add_app(NAME rep4_diag SOURCES diag.c)
foreach(fault 1 2 3 4 5 6)
    rep4_add_app(NAME rep4_fault${fault} SOURCES diag.c DEFINES REP4_DIAG_FAULT=${fault})
endforeach()
rep4_add_app(NAME rep4_power SOURCES power.c)
rep4_add_app(NAME rep4_display SOURCES display.c)
rep4_add_app(NAME rep4_motion SOURCES motion.c)
rep4_add_app(NAME rep4_audio_out SOURCES audio_out.c)
rep4_add_app(NAME rep4_bench SOURCES bench.c)
