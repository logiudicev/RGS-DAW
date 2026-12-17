# rgsdaw::ui - GPU renderer, text, geometry and damage tracking.
add_library(rgsdaw_ui STATIC
    src/Text.cpp
    src/Controls.cpp
    src/Painter.cpp
    src/Renderer.cpp)
add_library(rgsdaw::ui ALIAS rgsdaw_ui)

target_include_directories(rgsdaw_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(rgsdaw_ui PUBLIC cxx_std_20)
target_link_libraries(rgsdaw_ui
    PUBLIC SDL3::SDL3-static
    PRIVATE freetype rgsdaw::harfbuzz)
rgsdaw_set_warnings(rgsdaw_ui)

# Regenerates shaders/generated/QuadShaders.h from the GLSL and Metal sources.
# Only needed after editing a shader; needs glslangValidator on PATH.
add_custom_target(regenerate-shaders
    COMMAND "${CMAKE_COMMAND}" "-DSHADER_DIR=${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            -P "${PROJECT_SOURCE_DIR}/cmake/EmbedShaders.cmake"
    COMMENT "Regenerating UI shaders")
