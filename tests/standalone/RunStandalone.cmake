# cmake -P script: configure, build and run tests/standalone in a scratch dir.
# Inputs: SOURCE_DIR, BINARY_DIR, SONGFILE_DIR, JSON_INCLUDE_DIR, GENERATOR, CXX_COMPILER

file(REMOVE_RECURSE "${BINARY_DIR}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${BINARY_DIR}" -G "${GENERATOR}"
            "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}"
            "-DSONGFILE_DIR=${SONGFILE_DIR}" "-DJSON_INCLUDE_DIR=${JSON_INCLUDE_DIR}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "standalone configure failed")
endif()

execute_process(COMMAND "${CMAKE_COMMAND}" --build "${BINARY_DIR}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "standalone build failed")
endif()

execute_process(COMMAND "${BINARY_DIR}/songfile_consumer" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "standalone consumer failed")
endif()
