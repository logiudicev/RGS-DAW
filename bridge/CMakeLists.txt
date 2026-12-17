# The Windows plugin bridge (docs/adr/0003-plugin-hosting.md).
#
# Built by the main project through ExternalProject (cmake/WineBridge.cmake),
# once per part, each with its own toolchain:
#
#   RGSDAW_BRIDGE_PART=host          toolchain cmake/toolchains/winegcc.cmake
#       plughost-win.exe.so: the same plughost sources as the Linux host,
#       built as a Winelib program. The DAW runs it under its pinned Wine to
#       load Windows plugins (CLAP DLLs and VST3 bundles).
#
#   RGSDAW_BRIDGE_PART=test-plugins  toolchain cmake/toolchains/mingw-w64.cmake
#       Windows builds of the test plugins, which the bridge's tests load.
#
# Written from scratch: yabridge (GPL-3.0) is not used and none of its code is
# copied (docs/adr/0004-licences.md).

cmake_minimum_required(VERSION 3.25)
project(RGS_DAW_Bridge LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(RGSDAW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(RGSDAW_BRIDGE_PART "host" CACHE STRING "host or test-plugins")

# Same versions as the main build (cmake/Dependencies.cmake, cmake/Vst3Sdk.cmake);
# the main build passes its own checkouts in with FETCHCONTENT_SOURCE_DIR_*.
include(FetchContent)
FetchContent_Declare(clap
    GIT_REPOSITORY https://github.com/free-audio/clap.git
    GIT_TAG        1.2.11
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  rgsdaw-headers-only)
FetchContent_Declare(vst3sdk
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
    GIT_TAG        v3.8.1_build_84
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES base pluginterfaces public.sdk
    SOURCE_SUBDIR  rgsdaw-no-sdk-cmake)
FetchContent_MakeAvailable(clap vst3sdk)
set(VST3 "${vst3sdk_SOURCE_DIR}")

set(VST3_COMMON_SOURCES
    ${VST3}/base/source/baseiids.cpp
    ${VST3}/base/source/fbuffer.cpp
    ${VST3}/base/source/fdebug.cpp
    ${VST3}/base/source/fobject.cpp
    ${VST3}/base/source/fstreamer.cpp
    ${VST3}/base/source/fstring.cpp
    ${VST3}/base/source/updatehandler.cpp
    ${VST3}/base/thread/source/flock.cpp
    ${VST3}/pluginterfaces/base/conststringtable.cpp
    ${VST3}/pluginterfaces/base/coreiids.cpp
    ${VST3}/pluginterfaces/base/funknown.cpp
    ${VST3}/pluginterfaces/base/ustring.cpp
    ${VST3}/public.sdk/source/common/commoniids.cpp
    ${VST3}/public.sdk/source/common/commonstringconvert.cpp
    ${VST3}/public.sdk/source/vst/utility/stringconvert.cpp
    ${VST3}/public.sdk/source/vst/vstinitiids.cpp)
set(VST3_DEFINES $<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>)
# The host side needs no base/ utilities (FString and friends assume MSVC's
# runtime and a 2-byte wchar_t when _WIN32 is defined, which a Winelib
# program, using glibc, doesn't have).
set(VST3_HOST_COMMON_SOURCES
    ${VST3}/pluginterfaces/base/conststringtable.cpp
    ${VST3}/pluginterfaces/base/coreiids.cpp
    ${VST3}/pluginterfaces/base/funknown.cpp
    ${VST3}/public.sdk/source/common/commoniids.cpp
    ${VST3}/public.sdk/source/common/commonstringconvert.cpp
    ${VST3}/public.sdk/source/vst/utility/stringconvert.cpp
    ${VST3}/public.sdk/source/vst/vstinitiids.cpp)

if(RGSDAW_BRIDGE_PART STREQUAL "host")
    set(PH "${RGSDAW_ROOT}/apps/plughost")
    add_executable(plughost-win
        ${PH}/main.cpp
        ${PH}/HostLoop.cpp
        ${PH}/ClapInstance.cpp
        ${PH}/Vst3Instance.cpp
        ${PH}/Platform_win32.cpp
        ${PH}/Vst3Module_wine.cpp
        ${RGSDAW_ROOT}/libs/plugins/src/Protocol.cpp
        ${RGSDAW_ROOT}/libs/plugins/src/Ipc_posix.cpp
        ${VST3_HOST_COMMON_SOURCES}
        ${VST3}/public.sdk/source/vst/hosting/connectionproxy.cpp
        ${VST3}/public.sdk/source/vst/hosting/eventlist.cpp
        ${VST3}/public.sdk/source/common/memorystream.cpp
        ${VST3}/public.sdk/source/common/threadchecker_win32.cpp
        ${VST3}/public.sdk/source/vst/hosting/hostclasses.cpp
        ${VST3}/public.sdk/source/vst/hosting/module.cpp
        ${VST3}/public.sdk/source/vst/hosting/parameterchanges.cpp
        ${VST3}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp
        ${VST3}/public.sdk/source/vst/hosting/processdata.cpp)
    target_include_directories(plughost-win PRIVATE
        ${PH}
        ${RGSDAW_ROOT}/libs/plugins/include
        ${RGSDAW_ROOT}/libs/core/include
        ${RGSDAW_ROOT}/libs/audio/include
        ${RGSDAW_CORE_GENERATED_DIR})
    target_include_directories(plughost-win SYSTEM PRIVATE "${clap_SOURCE_DIR}/include" "${VST3}")
    # The SDK compiles its Windows code here, against Wine's headers and glibc:
    #   NOMINMAX            <windows.h> must not define min/max macros
    #   SMTG_HIDE_...       deprecated helpers we don't use (see also WineBuildFixes.h)
    #   _vsnprintf/_snprintf  MSVC names it maps printf functions to; glibc has the plain ones
    target_compile_definitions(plughost-win PRIVATE RGSDAW_WINE=1 NOMINMAX WIN32_LEAN_AND_MEAN
        SMTG_HIDE_DEPRECATED_INLINE_FUNCTIONS=1 _vsnprintf=vsnprintf _snprintf=snprintf ${VST3_DEFINES})
    target_compile_options(plughost-win PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/WineBuildFixes.h")
    # The SDK's Windows code is compiled for Wine's headers; keep its warnings quiet.
    target_compile_options(plughost-win PRIVATE -w)
    target_link_libraries(plughost-win PRIVATE rt pthread ole32 user32 gdi32)
    # winegcc writes these two (the .exe is a stub; the DAW runs the .exe.so).
    install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/plughost-win.exe.so" "${CMAKE_CURRENT_BINARY_DIR}/plughost-win.exe"
        DESTINATION bin)

elseif(RGSDAW_BRIDGE_PART STREQUAL "test-plugins")
    set(TP "${RGSDAW_ROOT}/tests/plugins")
    add_library(rgsdaw-test-plugins-win SHARED ${TP}/TestPlugins.cpp)
    target_include_directories(rgsdaw-test-plugins-win SYSTEM PRIVATE "${clap_SOURCE_DIR}/include")
    set_target_properties(rgsdaw-test-plugins-win PROPERTIES PREFIX "" OUTPUT_NAME "rgsdaw-test-plugins-win" SUFFIX ".clap")

    add_library(rgsdaw-test-vst3-win SHARED
        ${TP}/TestVst3Plugin.cpp
        ${VST3_COMMON_SOURCES}
        ${VST3}/public.sdk/source/main/pluginfactory.cpp
        ${VST3}/public.sdk/source/main/moduleinit.cpp
        ${VST3}/public.sdk/source/main/dllmain.cpp
        ${VST3}/public.sdk/source/vst/vstbus.cpp
        ${VST3}/public.sdk/source/vst/vstcomponentbase.cpp
        ${VST3}/public.sdk/source/vst/vstparameters.cpp
        ${VST3}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
        ${VST3}/public.sdk/source/common/pluginview.cpp
        ${VST3}/base/source/timer.cpp)
    # (vstsinglecomponenteffect.cpp includes vsteditcontroller.cpp itself.)
    target_include_directories(rgsdaw-test-vst3-win SYSTEM PRIVATE "${VST3}")
    target_compile_definitions(rgsdaw-test-vst3-win PRIVATE ${VST3_DEFINES})
    target_compile_options(rgsdaw-test-vst3-win PRIVATE -w)
    target_link_libraries(rgsdaw-test-vst3-win PRIVATE ole32 uuid user32 gdi32)
    target_link_libraries(rgsdaw-test-plugins-win PRIVATE user32 gdi32)
    set_target_properties(rgsdaw-test-vst3-win PROPERTIES PREFIX "" OUTPUT_NAME "rgsdaw-test-vst3-win" SUFFIX ".vst3")

    # Installed as a Windows user has them: a CLAP file and a VST3 bundle.
    install(TARGETS rgsdaw-test-plugins-win RUNTIME DESTINATION .)
    install(TARGETS rgsdaw-test-vst3-win RUNTIME DESTINATION rgsdaw-test-vst3-win.vst3/Contents/x86_64-win)
else()
    message(FATAL_ERROR "RGSDAW_BRIDGE_PART must be host or test-plugins")
endif()
