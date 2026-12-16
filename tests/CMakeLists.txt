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
