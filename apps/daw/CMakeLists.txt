# rgs-daw - the main program. Stays thin: it wires libraries together.

# Main window layout: pure geometry, linked by the app and the unit tests.
add_library(rgsdaw_daw_layout STATIC layout/MainLayout.cpp layout/PlaylistGeometry.cpp)
add_library(rgsdaw::daw_layout ALIAS rgsdaw_daw_layout)
target_include_directories(rgsdaw_daw_layout PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/layout")
target_link_libraries(rgsdaw_daw_layout PUBLIC rgsdaw::ui rgsdaw::model)
rgsdaw_set_warnings(rgsdaw_daw_layout)

# Skins: the runtime theme (colours, sizes, fonts, panel images), with
# loading, saving, contrast checks and the premade skins. Tested.
add_library(rgsdaw_daw_skin STATIC skin/Skin.cpp skin/PremadeSkins.cpp skin/SkinImages.cpp skin/SkinEditorModel.cpp Theme.cpp)
add_library(rgsdaw::daw_skin ALIAS rgsdaw_daw_skin)
target_include_directories(rgsdaw_daw_skin PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/skin" "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(rgsdaw_daw_skin PUBLIC rgsdaw::ui PRIVATE nlohmann_json::nlohmann_json rgsdaw::stb)
rgsdaw_set_warnings(rgsdaw_daw_skin)

# The arrangement as timed events for the engine. Tested.
add_library(rgsdaw_daw_song STATIC song/SongSchedule.cpp song/OpenRequests.cpp song/Takes.cpp song/Snapshots.cpp song/NoteCapture.cpp)
add_library(rgsdaw::daw_song ALIAS rgsdaw_daw_song)
target_include_directories(rgsdaw_daw_song PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/song")
target_link_libraries(rgsdaw_daw_song PUBLIC rgsdaw::model rgsdaw::audio)
rgsdaw_set_warnings(rgsdaw_daw_song)

# The mixer as an audio graph, and stem export: no UI, so the tests use it.
add_library(rgsdaw_daw_render STATIC render/MixGraph.cpp render/StemExport.cpp render/Print.cpp)
add_library(rgsdaw::daw_render ALIAS rgsdaw_daw_render)
target_include_directories(rgsdaw_daw_render PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/render")
target_link_libraries(rgsdaw_daw_render PUBLIC rgsdaw::model rgsdaw::audio rgsdaw::dsp rgsdaw::daw_song rgsdaw::songfile)
rgsdaw_set_warnings(rgsdaw_daw_render)

add_executable(rgs-daw
    main.cpp
    DawApp.cpp
    MainWindow.cpp
    SkinEditor.cpp
    ChannelRack.cpp
    Playlist.cpp
    SectionSnapshots.cpp
    PluginList.cpp
    Reamp.cpp
    MidiNotes.cpp
    Automation.cpp
    PianoRoll.cpp
    Mixer.cpp
    Inserts.cpp
    Samplers.cpp
    Exports.cpp)

target_link_libraries(rgs-daw PRIVATE rgsdaw::core rgsdaw::ui rgsdaw::audio rgsdaw::dsp rgsdaw::model rgsdaw::daw_layout rgsdaw::daw_skin rgsdaw::daw_song rgsdaw::daw_render)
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
