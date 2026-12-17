cmake_minimum_required(VERSION 3.25)

project(RGS_DAW
    VERSION 0.0.1
    DESCRIPTION "Squashed Bug Games DAW for Retro Game Studio"
    LANGUAGES CXX)
# macOS: Objective-C++ for the VST3 SDK's bundle loading and the test plugins'
# Cocoa views. Enabled here, before any subdirectory, so every directory gets
# the language's build rules.
if(APPLE)
    enable_language(OBJCXX)
endif()

# Only the top-level project sets global options. When Retro Game Studio pulls
# libs/songfile in through FetchContent, this file is not run at all.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(RGSDAW_BUILD_TESTS "Build the RGS-DAW unit tests" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerWarnings)
include(Sanitizers)
include(Dependencies)

# Libraries first (dependencies point downward), then apps.
add_subdirectory(libs/core)
add_subdirectory(libs/songfile)
add_subdirectory(libs/ui)
add_subdirectory(libs/audio)
add_subdirectory(libs/dsp)
add_subdirectory(libs/model)
# Out-of-process plugin hosting (ADR 0003, ADR 0011): Linux, Windows and
# macOS. The Windows bridge (Windows plugins under Wine) is Linux only.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32 OR APPLE)
    include(Vst3Sdk)
    add_subdirectory(libs/plugins)
    add_subdirectory(apps/plughost)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(WineBridge)
endif()
add_subdirectory(apps/daw)
add_subdirectory(tools)

if(RGSDAW_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
