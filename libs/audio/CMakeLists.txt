# rgsdaw::audio - render graph, engine and device backends.
add_library(rgsdaw_audio STATIC
    src/Engine.cpp
    src/RenderGraph.cpp
    src/JackDevice.cpp
    src/WavFile.cpp
    src/TakeStream.cpp
    src/Recorder.cpp
    src/DeviceSelect.cpp
    src/AlsaDevice.cpp)
add_library(rgsdaw::audio ALIAS rgsdaw_audio)

target_include_directories(rgsdaw_audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(rgsdaw_audio PUBLIC cxx_std_20)
target_link_libraries(rgsdaw_audio PUBLIC rgsdaw::core ${CMAKE_DL_LIBS})
rgsdaw_set_warnings(rgsdaw_audio)
