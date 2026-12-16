# Third-party dependencies, each pinned to an exact tag so every machine builds
# the same code. A fresh clone needs no manual installs: CMake fetches these
# on the first configure and caches them under build/<preset>/_deps.

include(FetchContent)

# --- doctest (tests only) -------------------------------------------------
# Same framework Retro Game Studio uses. We take only its single header and
# skip doctest's own CMakeLists.txt (SOURCE_SUBDIR points at a folder with no
# CMakeLists.txt), because its old cmake_minimum_required breaks on CMake 4.
if(RGSDAW_BUILD_TESTS)
    FetchContent_Declare(doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG        v2.4.12
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  rgsdaw-header-only)
    FetchContent_MakeAvailable(doctest)

    add_library(rgsdaw_doctest INTERFACE)
    add_library(rgsdaw::doctest ALIAS rgsdaw_doctest)
    # SYSTEM keeps doctest's header out of our strict warnings.
    target_include_directories(rgsdaw_doctest SYSTEM INTERFACE
        "${doctest_SOURCE_DIR}")
endif()
