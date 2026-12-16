# Command-line tools and benchmarks.

add_executable(songfile-check
    songfile-check/main.cpp)
target_link_libraries(songfile-check PRIVATE rgsdaw::songfile)
rgsdaw_set_warnings(songfile-check)

# Performance budget benchmarks (Linux: uses fork and /proc).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(rgsdaw-bench bench/main.cpp)
    rgsdaw_set_warnings(rgsdaw-bench)
endif()
