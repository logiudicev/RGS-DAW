# VST3 SDK (MIT since 3.8; docs/adr/0004-licences.md).
#
# We fetch only the parts we need (base, pluginterfaces, public.sdk; not
# VSTGUI or the docs) and build two small static libraries from them, without
# the SDK's own CMake setup:
#   rgsdaw::vst3_hosting     module loading and host-side helper classes;
#                            linked by plughost
#   rgsdaw::vst3_plugin_sdk  plugin-side base classes; linked only by our
#                            test VST3 plugins
# Linux, Windows and macOS, like the rest of plugin hosting.

FetchContent_Declare(vst3sdk
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
    GIT_TAG        v3.8.1_build_84
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES base pluginterfaces public.sdk
    SOURCE_SUBDIR  rgsdaw-no-sdk-cmake)
FetchContent_MakeAvailable(vst3sdk)

set(VST3 "${vst3sdk_SOURCE_DIR}")

# Code shared by both sides.
set(RGSDAW_VST3_COMMON_SOURCES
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

function(rgsdaw_vst3_target target)
    target_include_directories(${target} SYSTEM PUBLIC "${VST3}")
    target_compile_features(${target} PUBLIC cxx_std_17)
    # The SDK's own sources are C++17: in C++20 path::u8string() returns
    # std::u8string, which module_win32.cpp doesn't expect (MSVC rejects it).
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 OBJCXX_STANDARD 17)
    # The SDK picks debug or release behaviour from these.
    target_compile_definitions(${target} PUBLIC $<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>)
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(${target} PUBLIC ${CMAKE_DL_LIBS})
endfunction()

add_library(rgsdaw_vst3_hosting STATIC
    ${RGSDAW_VST3_COMMON_SOURCES}
    ${VST3}/public.sdk/source/vst/hosting/connectionproxy.cpp
    ${VST3}/public.sdk/source/vst/hosting/eventlist.cpp
    ${VST3}/public.sdk/source/common/memorystream.cpp
    ${VST3}/public.sdk/source/vst/hosting/hostclasses.cpp
    ${VST3}/public.sdk/source/vst/hosting/module.cpp
    ${VST3}/public.sdk/source/vst/hosting/parameterchanges.cpp
    ${VST3}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp
    ${VST3}/public.sdk/source/vst/hosting/processdata.cpp)
add_library(rgsdaw::vst3_hosting ALIAS rgsdaw_vst3_hosting)
rgsdaw_vst3_target(rgsdaw_vst3_hosting)
if(WIN32)
    target_sources(rgsdaw_vst3_hosting PRIVATE
        ${VST3}/public.sdk/source/common/threadchecker_win32.cpp
        ${VST3}/public.sdk/source/vst/hosting/module_win32.cpp)
    target_compile_definitions(rgsdaw_vst3_hosting PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(rgsdaw_vst3_hosting PUBLIC ole32 shell32 uuid)
elseif(APPLE)
    target_sources(rgsdaw_vst3_hosting PRIVATE
        ${VST3}/public.sdk/source/common/threadchecker_mac.mm
        ${VST3}/public.sdk/source/vst/hosting/module_mac.mm)
    set_source_files_properties(
        ${VST3}/public.sdk/source/common/threadchecker_mac.mm
        ${VST3}/public.sdk/source/vst/hosting/module_mac.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(rgsdaw_vst3_hosting PUBLIC "-framework CoreFoundation" "-framework Cocoa")
else()
    target_sources(rgsdaw_vst3_hosting PRIVATE
        ${VST3}/public.sdk/source/common/threadchecker_linux.cpp
        ${VST3}/public.sdk/source/vst/hosting/module_linux.cpp)
endif()

add_library(rgsdaw_vst3_plugin_sdk STATIC
    ${RGSDAW_VST3_COMMON_SOURCES}
    ${VST3}/public.sdk/source/main/pluginfactory.cpp
    ${VST3}/public.sdk/source/main/moduleinit.cpp
    ${VST3}/public.sdk/source/vst/vstbus.cpp
    ${VST3}/public.sdk/source/vst/vstcomponentbase.cpp
    ${VST3}/public.sdk/source/vst/vstparameters.cpp
    ${VST3}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
    ${VST3}/public.sdk/source/common/pluginview.cpp
    ${VST3}/base/source/timer.cpp)
# (vsteditcontroller.cpp is not listed: vstsinglecomponenteffect.cpp includes
# it, and a second copy is a duplicate-symbol error with MSVC.)
add_library(rgsdaw::vst3_plugin_sdk ALIAS rgsdaw_vst3_plugin_sdk)
rgsdaw_vst3_target(rgsdaw_vst3_plugin_sdk)
# The module entry points (ModuleEntry/ModuleExit on Linux, InitDll/ExitDll
# and DllMain on Windows, bundleEntry/bundleExit on macOS) must be compiled into each plugin: from a static
# library the linker would drop them, since nothing in the plugin calls them,
# but hosts look them up by name.
if(WIN32)
    set(RGSDAW_VST3_PLUGIN_ENTRY "${VST3}/public.sdk/source/main/dllmain.cpp")
    target_link_libraries(rgsdaw_vst3_plugin_sdk PUBLIC ole32 uuid user32 gdi32)
    target_compile_definitions(rgsdaw_vst3_plugin_sdk PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
elseif(APPLE)
    # bundleEntry/bundleExit; the SDK's mac entry also needs CoreFoundation.
    set(RGSDAW_VST3_PLUGIN_ENTRY "${VST3}/public.sdk/source/main/macmain.cpp")
    target_link_libraries(rgsdaw_vst3_plugin_sdk PUBLIC "-framework CoreFoundation")
else()
    set(RGSDAW_VST3_PLUGIN_ENTRY "${VST3}/public.sdk/source/main/linuxmain.cpp")
endif()
