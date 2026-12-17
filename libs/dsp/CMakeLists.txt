# rgsdaw::dsp - our own effects (docs: DAW and adaptive music plan, "basic
# effects are ours to build"): EQ, compressor, and the rest as they land.
# Pure DSP: no UI, no files. Each effect is an audio::InsertProcessor, so the
# engine runs it in a channel's, bus's or Master's insert chain in-process.
add_library(rgsdaw_dsp STATIC
    src/Effect.cpp
    src/Biquad.cpp
    src/Eq.cpp
    src/Spectrum.cpp
    src/Compressor.cpp
    src/Dynamics.cpp
    src/Delay.cpp
    src/Reverb.cpp
    src/Sampler.cpp)
add_library(rgsdaw::dsp ALIAS rgsdaw_dsp)
target_include_directories(rgsdaw_dsp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(rgsdaw_dsp PUBLIC cxx_std_20)
target_link_libraries(rgsdaw_dsp PUBLIC rgsdaw::audio rgsdaw::core)
rgsdaw_set_warnings(rgsdaw_dsp)
