# Builds libs/songfile the way Retro Game Studio will: alone, inside a host
# project that already provides nlohmann_json::nlohmann_json.
# Run by the songfile_standalone_build test (tests/CMakeLists.txt).
cmake_minimum_required(VERSION 3.25)
project(songfile_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT SONGFILE_DIR OR NOT JSON_INCLUDE_DIR)
    message(FATAL_ERROR "Pass -DSONGFILE_DIR=<repo>/libs/songfile and -DJSON_INCLUDE_DIR=<json include dir>")
endif()

# The host's own nlohmann/json, as vcpkg would provide it.
add_library(host_nlohmann_json INTERFACE)
add_library(nlohmann_json::nlohmann_json ALIAS host_nlohmann_json)
target_include_directories(host_nlohmann_json INTERFACE "${JSON_INCLUDE_DIR}")

add_subdirectory("${SONGFILE_DIR}" songfile)

# songfile must have used the host's copy, not downloaded its own.
include(FetchContent)
FetchContent_GetProperties(nlohmann_json)
if(nlohmann_json_POPULATED)
    message(FATAL_ERROR "songfile downloaded nlohmann/json although the host provides it")
endif()

add_executable(songfile_consumer main.cpp)
target_link_libraries(songfile_consumer PRIVATE rgsdaw::songfile)
