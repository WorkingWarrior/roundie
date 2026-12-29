cmake_minimum_required(VERSION 3.16)
project(rep4_cpp NONE)
include(${CMAKE_CURRENT_SOURCE_DIR}/../../sdk/cmake/Rep4App.cmake)
rep4_add_app(NAME cpp SOURCES cpp.cpp)
