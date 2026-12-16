# rgsdaw::model - project document, undoable edits, commands and controller.
# No SDL, no audio: everything here is unit-testable on its own.
add_library(rgsdaw_model STATIC
    src/Model.cpp
    src/Commands.cpp
    src/Controller.cpp)
add_library(rgsdaw::model ALIAS rgsdaw_model)

target_include_directories(rgsdaw_model PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(rgsdaw_model PUBLIC cxx_std_20)
rgsdaw_set_warnings(rgsdaw_model)
