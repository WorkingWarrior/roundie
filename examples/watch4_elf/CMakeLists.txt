cmake_minimum_required(VERSION 3.16)
project(watch NONE)
include(${CMAKE_CURRENT_SOURCE_DIR}/../../sdk/cmake/Rep4App.cmake)
rep4_add_app(NAME watch SOURCES watch.c)
