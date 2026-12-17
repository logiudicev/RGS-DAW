# rgs-daw - the main program. Stays thin: it wires libraries together.

# Main window layout: pure geometry, linked by the app and the unit tests.
add_library(rgsdaw_daw_layout STATIC layout/MainLayout.cpp)
add_library(rgsdaw::daw_layout ALIAS rgsdaw_daw_layout)
target_include_directories(rgsdaw_daw_layout PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/layout")
target_link_libraries(rgsdaw_daw_layout PUBLIC rgsdaw::ui)
rgsdaw_set_warnings(rgsdaw_daw_layout)

add_executable(rgs-daw
    main.cpp
    DawApp.cpp
    MainWindow.cpp
    ChannelRack.cpp
    Playlist.cpp
    PianoRoll.cpp
    Mixer.cpp)

target_link_libraries(rgs-daw PRIVATE rgsdaw::core rgsdaw::ui rgsdaw::audio rgsdaw::model rgsdaw::daw_layout)
rgsdaw_set_warnings(rgs-daw)
set_target_properties(rgs-daw PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(TARGET rgsdaw::plugins)
    target_link_libraries(rgs-daw PRIVATE rgsdaw::plugins)
    target_compile_definitions(rgs-daw PRIVATE RGSDAW_HAVE_PLUGINS=1)
    add_dependencies(rgs-daw plughost)
endif()

# Fonts and other assets sit next to the executable, found via SDL_GetBasePath.
add_custom_command(TARGET rgs-daw POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${PROJECT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:rgs-daw>/assets"
    COMMENT "Copying assets next to rgs-daw")
