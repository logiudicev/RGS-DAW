# rgsdaw::model - project document, undoable edits, commands and controller.
# No SDL, no audio: everything here is unit-testable on its own.
# project.json is read and written with nlohmann/json.
add_library(rgsdaw_model STATIC
    src/Model.cpp
    src/Commands.cpp
    src/Controller.cpp
    src/ProjectFile.cpp
    src/UserSettings.cpp
    src/Scales.cpp
    src/Timing.cpp
    src/Arrangement.cpp
    src/Inserts.cpp
    src/Sections.cpp
    src/SongKeys.cpp
    src/NoteSelection.cpp
    src/PluginStates.cpp
    src/PluginStatus.cpp
    src/Reamp.cpp
    src/Automation.cpp)
add_library(rgsdaw::model ALIAS rgsdaw_model)

target_include_directories(rgsdaw_model PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(rgsdaw_model PUBLIC cxx_std_20)
# nlohmann/json comes from libs/songfile's setup (added before this library).
target_link_libraries(rgsdaw_model PUBLIC rgsdaw::songfile PRIVATE nlohmann_json::nlohmann_json)
rgsdaw_set_warnings(rgsdaw_model)
