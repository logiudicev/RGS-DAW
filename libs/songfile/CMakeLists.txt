# rgsdaw::songfile - the song folder and manifest format (song.json).
#
# Shared with Retro Game Studio (ADR 0002). Rules for this file:
#   - Depends on nlohmann/json and nothing else from RGS-DAW.
#   - Works when added from the RGS-DAW root AND when pulled in alone through
#     FetchContent with SOURCE_SUBDIR libs/songfile.

include(FetchContent)

# Use the host project's nlohmann/json if it has one (Retro Game Studio gets it
# from vcpkg); download our pinned copy only when nobody provides it.
if(NOT TARGET nlohmann_json::nlohmann_json)
    find_package(nlohmann_json 3.11 CONFIG QUIET)
endif()
if(NOT TARGET nlohmann_json::nlohmann_json)
    FetchContent_Declare(nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG        v3.12.0
        GIT_SHALLOW    TRUE)
    set(JSON_BuildTests OFF CACHE INTERNAL "")
    set(JSON_Install OFF CACHE INTERNAL "")
    FetchContent_MakeAvailable(nlohmann_json)
endif()

add_library(rgsdaw_songfile STATIC
    src/Enums.cpp
    src/ManifestParser.cpp
    src/ManifestWriter.cpp
    src/SongFolder.cpp
    src/Loudness.cpp
    src/MusicLibrary.cpp)
add_library(rgsdaw::songfile ALIAS rgsdaw_songfile)

target_include_directories(rgsdaw_songfile PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_compile_features(rgsdaw_songfile PUBLIC cxx_std_20)

# nlohmann/json is PRIVATE: it never appears in our public headers, so a host
# project doesn't inherit it through us.
target_link_libraries(rgsdaw_songfile PRIVATE nlohmann_json::nlohmann_json)

# Strict warnings only when built inside RGS-DAW; a host project keeps its own.
if(COMMAND rgsdaw_set_warnings)
    rgsdaw_set_warnings(rgsdaw_songfile)
endif()
