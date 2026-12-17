# plughost - the plugin sandbox process. Sits next to rgs-daw in bin/.
if(WIN32)
    # Native Windows: Win32 windows and loading, its own main loop.
    add_executable(plughost main.cpp HostLoop_win32.cpp ClapInstance.cpp Vst3Instance.cpp Platform_win32.cpp)
    target_compile_definitions(plughost PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(plughost PRIVATE rgsdaw::plugins rgsdaw::clap rgsdaw_vst3_hosting user32 gdi32 ole32 shell32 uuid)
else()
    # Linux (X11 editor windows) and macOS (Cocoa editor windows), both
    # through SDL; dlopen loading (macOS: the binary inside the bundle).
    add_executable(plughost main.cpp HostLoop.cpp ClapInstance.cpp Vst3Instance.cpp Platform_posix.cpp)
    target_link_libraries(plughost PRIVATE rgsdaw::plugins rgsdaw::clap rgsdaw_vst3_hosting SDL3::SDL3-static ${CMAKE_DL_LIBS})
    if(APPLE)
        target_link_libraries(plughost PRIVATE "-framework CoreFoundation" "-framework Cocoa" objc)
    endif()
endif()
rgsdaw_set_warnings(plughost)
set_target_properties(plughost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
