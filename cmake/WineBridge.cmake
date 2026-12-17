# The Windows plugin bridge (bridge/CMakeLists.txt), built when its tools are
# installed: winegcc (Debian/Ubuntu: wine64-tools) for the bridge host, and
# MinGW-w64 for the Windows test plugins its tests load.
#
#   RGSDAW_WINE_BRIDGE=AUTO (default)  build it if the tools are found
#                      ON              require it
#                      OFF             skip it
#
# Results: bin/plughost-win.exe(.so) next to plughost, and
# test-plugins/windows/ (rgsdaw-test-plugins-win.clap, rgsdaw-test-vst3-win.vst3).

set(RGSDAW_WINE_BRIDGE "AUTO" CACHE STRING "Build the Windows plugin bridge: AUTO, ON or OFF")
set_property(CACHE RGSDAW_WINE_BRIDGE PROPERTY STRINGS AUTO ON OFF)

set(RGSDAW_HAVE_WINE_BRIDGE OFF)
if(NOT RGSDAW_WINE_BRIDGE STREQUAL "OFF")
    find_program(RGSDAW_FOUND_WINEGXX NAMES wineg++ wineg++-stable)
    find_program(RGSDAW_FOUND_MINGW NAMES x86_64-w64-mingw32-g++-posix x86_64-w64-mingw32-g++)
    if(RGSDAW_FOUND_WINEGXX AND RGSDAW_FOUND_MINGW)
        set(RGSDAW_HAVE_WINE_BRIDGE ON)
    elseif(RGSDAW_WINE_BRIDGE STREQUAL "ON")
        message(FATAL_ERROR "RGSDAW_WINE_BRIDGE=ON needs wineg++ (wine64-tools) and x86_64-w64-mingw32-g++ (mingw-w64)")
    else()
        message(STATUS "Windows plugin bridge: skipped (needs wine64-tools and mingw-w64)")
    endif()
endif()

if(RGSDAW_HAVE_WINE_BRIDGE)
    message(STATUS "Windows plugin bridge: building (${RGSDAW_FOUND_WINEGXX})")
    include(ExternalProject)
    set(_bridge_common
        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
        -DFETCHCONTENT_SOURCE_DIR_CLAP=${clap_SOURCE_DIR}
        -DFETCHCONTENT_SOURCE_DIR_VST3SDK=${vst3sdk_SOURCE_DIR}
        -DRGSDAW_CORE_GENERATED_DIR=${CMAKE_BINARY_DIR}/libs/core/generated)
    # BUILD_ALWAYS: the inner Ninja build is incremental, and this way edits to
    # plughost's shared sources rebuild the bridge too.
    ExternalProject_Add(rgsdaw_wine_bridge
        SOURCE_DIR "${CMAKE_SOURCE_DIR}/bridge"
        BINARY_DIR "${CMAKE_BINARY_DIR}/bridge-host"
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS ${_bridge_common}
            -DRGSDAW_BRIDGE_PART=host
            -DCMAKE_TOOLCHAIN_FILE=${CMAKE_SOURCE_DIR}/cmake/toolchains/winegcc.cmake
            -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS "${CMAKE_BINARY_DIR}/bin/plughost-win.exe.so")
    ExternalProject_Add(rgsdaw_windows_test_plugins
        SOURCE_DIR "${CMAKE_SOURCE_DIR}/bridge"
        BINARY_DIR "${CMAKE_BINARY_DIR}/bridge-test-plugins"
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS ${_bridge_common}
            -DRGSDAW_BRIDGE_PART=test-plugins
            -DCMAKE_TOOLCHAIN_FILE=${CMAKE_SOURCE_DIR}/cmake/toolchains/mingw-w64.cmake
            -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}/test-plugins/windows
        BUILD_ALWAYS ON)
    # The DAW looks for the bridge next to itself.
    add_dependencies(plughost rgsdaw_wine_bridge)
endif()
