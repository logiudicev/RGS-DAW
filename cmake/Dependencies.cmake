# Third-party dependencies, each pinned to an exact tag so every machine builds
# the same code. A fresh clone needs no manual installs: CMake fetches these
# on the first configure and caches them under build/<preset>/_deps.
# Every dependency here has a row in docs/adr/0004-licences.md.

include(FetchContent)

# Some dependencies still declare very old cmake_minimum_required versions,
# which CMake 4 rejects. This lets them configure; it has no effect on CMake 3.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# --- doctest (tests only) -------------------------------------------------
# Same framework Retro Game Studio uses. We take only its single header and
# skip doctest's own CMakeLists.txt (SOURCE_SUBDIR points at a folder with no
# CMakeLists.txt).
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
    # Include the real <ostream> etc. instead of doctest's forward declarations,
    # which break with MSVC 14.5x standard headers.
    target_compile_definitions(rgsdaw_doctest INTERFACE DOCTEST_CONFIG_USE_STD_HEADERS)
endif()

# --- SDL3: window, input, HiDPI, GPU API ----------------------------------
# Static, and without SDL's audio (we talk to JACK directly) or extras.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-3.4.22
    GIT_SHALLOW    TRUE
    SYSTEM)
FetchContent_MakeAvailable(SDL3)

# --- FreeType: glyph rasterising -------------------------------------------
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG        VER-2-14-3
    GIT_SHALLOW    TRUE
    SYSTEM)
FetchContent_MakeAvailable(freetype)

# --- HarfBuzz: text shaping --------------------------------------------------
# Built from its single-file amalgamation (src/harfbuzz.cc) against our
# FreeType, skipping HarfBuzz's own CMakeLists.txt.
FetchContent_Declare(harfbuzz
    GIT_REPOSITORY https://github.com/harfbuzz/harfbuzz.git
    GIT_TAG        15.2.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  rgsdaw-amalgamation-only)
FetchContent_MakeAvailable(harfbuzz)

add_library(rgsdaw_harfbuzz STATIC "${harfbuzz_SOURCE_DIR}/src/harfbuzz.cc")
add_library(rgsdaw::harfbuzz ALIAS rgsdaw_harfbuzz)
target_compile_definitions(rgsdaw_harfbuzz PRIVATE HAVE_FREETYPE=1)
target_include_directories(rgsdaw_harfbuzz SYSTEM PUBLIC "${harfbuzz_SOURCE_DIR}/src")
target_link_libraries(rgsdaw_harfbuzz PUBLIC freetype)
set_target_properties(rgsdaw_harfbuzz PROPERTIES CXX_STANDARD 17 POSITION_INDEPENDENT_CODE ON)
# The amalgamation has more sections than MSVC's default object format allows.
target_compile_options(rgsdaw_harfbuzz PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

# --- CLAP: plugin API headers (MIT) ------------------------------------------
# Header-only; we skip its CMakeLists.txt and define our own include target.
FetchContent_Declare(clap
    GIT_REPOSITORY https://github.com/free-audio/clap.git
    GIT_TAG        1.2.11
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  rgsdaw-headers-only)
FetchContent_MakeAvailable(clap)
add_library(rgsdaw_clap INTERFACE)
add_library(rgsdaw::clap ALIAS rgsdaw_clap)
target_include_directories(rgsdaw_clap SYSTEM INTERFACE "${clap_SOURCE_DIR}/include")

# --- stb_image: PNG/JPG decoding for skin images (public domain / MIT) -------
# Header-only; pinned to a commit since stb has no release tags.
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        21866938dc8288aec83f31bb02e655a0d3847cd7
    SOURCE_SUBDIR  rgsdaw-headers-only)
FetchContent_MakeAvailable(stb)
add_library(rgsdaw_stb INTERFACE)
add_library(rgsdaw::stb ALIAS rgsdaw_stb)
target_include_directories(rgsdaw_stb SYSTEM INTERFACE "${stb_SOURCE_DIR}")

unset(CMAKE_POLICY_VERSION_MINIMUM)
