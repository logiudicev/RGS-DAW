# rgsdaw::core - real-time-safe building blocks. Depends on nothing.
add_library(rgsdaw_core STATIC
    src/Version.cpp)
add_library(rgsdaw::core ALIAS rgsdaw_core)

# Version numbers come from project() in the root CMakeLists.txt, so there is
# one place to bump them.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/rgsdaw/core/Version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/rgsdaw/core/Version.h"
    @ONLY)

target_include_directories(rgsdaw_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_BINARY_DIR}/generated")

target_compile_features(rgsdaw_core PUBLIC cxx_std_20)
rgsdaw_set_warnings(rgsdaw_core)
