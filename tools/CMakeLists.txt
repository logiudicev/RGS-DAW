# Command-line tools and benchmarks.

add_executable(songfile-check
    songfile-check/main.cpp)
target_link_libraries(songfile-check PRIVATE rgsdaw::songfile)
rgsdaw_set_warnings(songfile-check)
