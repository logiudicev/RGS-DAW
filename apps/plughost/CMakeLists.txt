# plughost - the plugin sandbox process. Sits next to rgs-daw in bin/.
add_executable(plughost main.cpp)
target_link_libraries(plughost PRIVATE rgsdaw::plugins rgsdaw::clap SDL3::SDL3-static ${CMAKE_DL_LIBS})
rgsdaw_set_warnings(plughost)
set_target_properties(plughost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
