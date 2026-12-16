# rgsdaw_unit_tests - one test program for every library's unit tests.
# Sources live in tests/unit/<library>/. Each new library adds its folder here.
add_executable(rgsdaw_unit_tests
    unit/TestMain.cpp
    unit/core/TestVersion.cpp
    unit/songfile/TestEnums.cpp
    unit/songfile/TestManifestParser.cpp
    unit/songfile/TestManifestWriter.cpp)

target_link_libraries(rgsdaw_unit_tests PRIVATE
    rgsdaw::core
    rgsdaw::songfile
    rgsdaw::doctest)

rgsdaw_set_warnings(rgsdaw_unit_tests)

# Registered with CTest so `ctest --preset linux-debug` runs it.
# CLion also detects doctest programs and shows each case in its test runner.
add_test(NAME rgsdaw_unit_tests COMMAND rgsdaw_unit_tests)

# --- songfile-check against fixture song folders (tests/data/songs) ---------
set(RGSDAW_SONG_FIXTURES "${CMAKE_CURRENT_SOURCE_DIR}/data/songs")
add_test(NAME songfile_check_good
    COMMAND songfile-check "${RGSDAW_SONG_FIXTURES}/good-song")
add_test(NAME songfile_check_broken
    COMMAND songfile-check "${RGSDAW_SONG_FIXTURES}/broken-song")
set_tests_properties(songfile_check_broken PROPERTIES WILL_FAIL TRUE)
add_test(NAME songfile_check_broken_link
    COMMAND songfile-check "${RGSDAW_SONG_FIXTURES}/good-song" "${RGSDAW_SONG_FIXTURES}/linking-song")
set_tests_properties(songfile_check_broken_link PROPERTIES
    PASS_REGULAR_EXPRESSION "has no section \"no-such-section\"")

# --- songfile built alone inside a host project (ADR 0002) -----------------
FetchContent_GetProperties(nlohmann_json SOURCE_DIR rgsdaw_json_source)
if(rgsdaw_json_source)
    add_test(NAME songfile_standalone_build
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/standalone"
            "-DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/standalone"
            "-DSONGFILE_DIR=${PROJECT_SOURCE_DIR}/libs/songfile"
            "-DJSON_INCLUDE_DIR=${rgsdaw_json_source}/single_include"
            "-DGENERATOR=${CMAKE_GENERATOR}"
            "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/standalone/RunStandalone.cmake")
endif()
