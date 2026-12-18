# rgsdaw_unit_tests - one test program for every library's unit tests.
# Sources live in tests/unit/<library>/. Each new library adds its folder here.
add_executable(rgsdaw_unit_tests
    unit/TestMain.cpp
    unit/core/TestVersion.cpp
    unit/core/TestSpscQueue.cpp
    unit/core/TestAudioRingBuffer.cpp
    unit/songfile/TestEnums.cpp
    unit/songfile/TestManifestParser.cpp
    unit/songfile/TestManifestWriter.cpp
    unit/songfile/TestLoudness.cpp
    unit/songfile/TestMusicLibrary.cpp
    unit/ui/TestGeometryAndText.cpp
    unit/ui/TestPainter.cpp
    unit/ui/TestControls.cpp
    unit/audio/TestEngine.cpp
    unit/audio/TestEngineSequencing.cpp
    unit/audio/TestEngineInstruments.cpp
    unit/audio/TestMultiOutput.cpp
    unit/audio/TestTakeStream.cpp
    unit/audio/TestMetronome.cpp
    unit/audio/TestEngineIdle.cpp
    unit/audio/TestLiveNotes.cpp
    unit/audio/TestEngineBuses.cpp
    unit/audio/TestEngineLatency.cpp
    unit/audio/TestRecording.cpp
    unit/model/TestUndoStack.cpp
    unit/model/TestCommands.cpp
    unit/model/TestRecordingModel.cpp
    unit/model/TestComping.cpp
    unit/model/TestOutputRoutes.cpp
    unit/model/TestSectionSnapshots.cpp
    unit/model/TestPluginStatus.cpp
    unit/model/TestQuantize.cpp
    unit/model/TestAutomation.cpp
    unit/model/TestProjectFile.cpp
    unit/model/TestUserSettings.cpp
    unit/model/TestScales.cpp
    unit/model/TestSongKeys.cpp
    unit/model/TestNoteSelection.cpp
    unit/model/TestPlaylistEdits.cpp
    unit/model/TestMixerRouting.cpp
    unit/model/TestPluginStates.cpp
    unit/model/TestInserts.cpp
    unit/model/TestSamplerChannels.cpp
    unit/model/TestNoteEdits.cpp
    unit/model/TestArrangement.cpp
    unit/daw/TestMainLayout.cpp
    unit/daw/TestSkin.cpp
    unit/daw/TestSkinImages.cpp
    unit/daw/TestSkinEditorModel.cpp
    unit/daw/TestSongSchedule.cpp
    unit/daw/TestTakes.cpp
    unit/daw/TestSnapshots.cpp
    unit/daw/TestPrint.cpp
    unit/daw/TestFreeze.cpp
    unit/daw/TestAutomationRender.cpp
    unit/daw/TestNoteCapture.cpp
    unit/daw/TestStemExport.cpp
    unit/daw/TestOpenRequests.cpp
    unit/daw/TestPlaylistGeometry.cpp
    unit/dsp/TestEffects.cpp
    unit/dsp/TestTimeEffects.cpp
    unit/dsp/TestSpectrum.cpp
    unit/dsp/TestSampler.cpp)

target_link_libraries(rgsdaw_unit_tests PRIVATE
    rgsdaw::core
    rgsdaw::dsp
    rgsdaw::songfile
    rgsdaw::ui
    rgsdaw::audio
    rgsdaw::model
    rgsdaw::daw_layout
    rgsdaw::daw_skin
    rgsdaw::daw_song
    rgsdaw::daw_render
    rgsdaw::doctest)

rgsdaw_set_warnings(rgsdaw_unit_tests)

set(RGSDAW_TEST_FONT "${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf")
target_compile_definitions(rgsdaw_unit_tests PRIVATE RGSDAW_TEST_FONT="${RGSDAW_TEST_FONT}"
                                                    RGSDAW_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

find_package(Threads REQUIRED)
target_link_libraries(rgsdaw_unit_tests PRIVATE Threads::Threads)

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

# --- RealtimeSanitizer self-check (linux-rtsan preset only) ----------------
# Must FAIL: it allocates inside a RGSDAW_NONBLOCKING function on purpose.
if(RGSDAW_RTSAN)
    add_executable(rtsan_selfcheck rtsan/RtsanSelfCheck.cpp)
    target_link_libraries(rtsan_selfcheck PRIVATE rgsdaw::core)
    add_test(NAME rtsan_selfcheck_must_abort COMMAND rtsan_selfcheck)
    set_tests_properties(rtsan_selfcheck_must_abort PROPERTIES WILL_FAIL TRUE)
endif()

# --- GPU: offscreen render through the real pipeline -----------------------
# Skipped (exit 77) on machines with no usable GPU device.
add_executable(gpu_render_offscreen gpu/RenderOffscreen.cpp)
target_link_libraries(gpu_render_offscreen PRIVATE rgsdaw::ui)
target_compile_definitions(gpu_render_offscreen PRIVATE RGSDAW_TEST_FONT="${RGSDAW_TEST_FONT}")
rgsdaw_set_warnings(gpu_render_offscreen)
add_test(NAME gpu_render_offscreen COMMAND gpu_render_offscreen)
set_tests_properties(gpu_render_offscreen PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# --- Performance budgets (docs/PERFORMANCE-BUDGETS.md) ----------------------
# Skipped (exit 77) without a display. Budgets: first frame under 1000 ms,
# idle CPU under 1% both without audio and with JACK running (if a JACK
# server is up, the app connects and its audio thread is included).
if(TARGET rgsdaw-bench)
    add_test(NAME bench_startup_under_1s
        COMMAND rgsdaw-bench startup $<TARGET_FILE:rgs-daw> 10 1000)
    add_test(NAME bench_idle_under_1_percent_no_audio
        COMMAND rgsdaw-bench idle $<TARGET_FILE:rgs-daw> 10 1.0 --no-audio)
    add_test(NAME bench_idle_under_1_percent_with_audio
        COMMAND rgsdaw-bench idle $<TARGET_FILE:rgs-daw> 20 1.0)
    set_tests_properties(bench_startup_under_1s bench_idle_under_1_percent_no_audio
        bench_idle_under_1_percent_with_audio PROPERTIES
        SKIP_RETURN_CODE 77 LABELS bench RUN_SERIAL TRUE)
endif()

# --- JACK: real-server smoke test --------------------------------------------
# Skipped (exit 77) when no JACK server is running. CI runs `jackd -d dummy`.
add_executable(jack_smoke audio/JackSmoke.cpp)
target_link_libraries(jack_smoke PRIVATE rgsdaw::audio)
rgsdaw_set_warnings(jack_smoke)
add_test(NAME jack_smoke COMMAND jack_smoke)
set_tests_properties(jack_smoke PROPERTIES SKIP_RETURN_CODE 77 LABELS audio)

# --- Plugin hosting (Linux, Windows, macOS): test plugins and integration tests
if(TARGET rgsdaw::plugins)
    set(RGSDAW_TEST_PLUGIN_DIR "${CMAKE_BINARY_DIR}/test-plugins")
    # macOS: the test synths' Cocoa editor view, its class named per plugin
    # (one Objective-C class namespace per process).
    function(rgsdaw_test_plugin_mac_view name)
        target_sources(${name} PRIVATE plugins/TestPluginWindow_mac.mm)
        string(MAKE_C_IDENTIFIER "RgsDawTestView_${name}" _class)
        target_compile_definitions(${name} PRIVATE RGSDAW_TEST_VIEW_CLASS=${_class})
        set_source_files_properties(plugins/TestPluginWindow_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(${name} PRIVATE "-framework Cocoa")
    endfunction()

    # Linux: the test synths' X11 editor view (its own thread and X connection).
    function(rgsdaw_test_plugin_x11_view name)
        if(UNIX AND NOT APPLE)
            find_package(X11 REQUIRED)
            find_package(Threads REQUIRED)
            target_sources(${name} PRIVATE plugins/TestPluginWindow_x11.cpp)
            target_link_libraries(${name} PRIVATE X11::X11 Threads::Threads)
        endif()
    endfunction()

    function(rgsdaw_test_plugin name)
        add_library(${name} MODULE plugins/TestPlugins.cpp)
        target_link_libraries(${name} PRIVATE rgsdaw::clap)
        rgsdaw_test_plugin_x11_view(${name})
        if(WIN32)
            target_link_libraries(${name} PRIVATE user32 gdi32)
        endif()
        if(APPLE)
            # A bundle: <name>.clap/Contents/MacOS/<name>
            rgsdaw_test_plugin_mac_view(${name})
            set_target_properties(${name} PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION clap PREFIX "" SUFFIX ""
                LIBRARY_OUTPUT_DIRECTORY "${RGSDAW_TEST_PLUGIN_DIR}/${ARGV1}")
        else()
            set_target_properties(${name} PROPERTIES PREFIX "" SUFFIX ".clap"
                LIBRARY_OUTPUT_DIRECTORY "${RGSDAW_TEST_PLUGIN_DIR}/${ARGV1}"
                RUNTIME_OUTPUT_DIRECTORY "${RGSDAW_TEST_PLUGIN_DIR}/${ARGV1}")
        endif()
    endfunction()
    rgsdaw_test_plugin(rgsdaw-test-plugins good)
    rgsdaw_test_plugin(rgsdaw-test-crash-on-scan bad)
    target_compile_definitions(rgsdaw-test-crash-on-scan PRIVATE RGSDAW_TEST_BAD_SCAN=1)
    rgsdaw_test_plugin(rgsdaw-test-hang-on-scan bad)
    target_compile_definitions(rgsdaw-test-hang-on-scan PRIVATE RGSDAW_TEST_BAD_SCAN=2)

    # VST3 test plugin as a real bundle: <name>.vst3/Contents/x86_64-linux/<name>.so
    # (Windows: Contents/x86_64-win/<name>.vst3; macOS: Contents/MacOS/<name>).
    add_library(rgsdaw-test-vst3 MODULE plugins/TestVst3Plugin.cpp ${RGSDAW_VST3_PLUGIN_ENTRY})
    target_link_libraries(rgsdaw-test-vst3 PRIVATE rgsdaw::vst3_plugin_sdk)
    rgsdaw_test_plugin_x11_view(rgsdaw-test-vst3)
    if(WIN32)
        set(_vst3_dir "${RGSDAW_TEST_PLUGIN_DIR}/good/rgsdaw-test-vst3.vst3/Contents/x86_64-win")
        set_target_properties(rgsdaw-test-vst3 PROPERTIES PREFIX "" SUFFIX ".vst3"
            LIBRARY_OUTPUT_DIRECTORY "${_vst3_dir}" RUNTIME_OUTPUT_DIRECTORY "${_vst3_dir}")
    elseif(APPLE)
        rgsdaw_test_plugin_mac_view(rgsdaw-test-vst3)
        set_target_properties(rgsdaw-test-vst3 PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION vst3 PREFIX "" SUFFIX ""
            LIBRARY_OUTPUT_DIRECTORY "${RGSDAW_TEST_PLUGIN_DIR}/good")
    else()
        set_target_properties(rgsdaw-test-vst3 PROPERTIES PREFIX "" SUFFIX ".so"
            LIBRARY_OUTPUT_DIRECTORY "${RGSDAW_TEST_PLUGIN_DIR}/good/rgsdaw-test-vst3.vst3/Contents/x86_64-linux")
    endif()

    add_executable(plugin_tests unit/TestMain.cpp plugins/TestPluginHosting.cpp)
    target_link_libraries(plugin_tests PRIVATE rgsdaw::plugins rgsdaw::doctest)
    target_compile_definitions(plugin_tests PRIVATE
        RGSDAW_PLUGHOST="$<TARGET_FILE:plughost>"
        RGSDAW_TEST_PLUGIN_DIR="${RGSDAW_TEST_PLUGIN_DIR}")
    rgsdaw_set_warnings(plugin_tests)
    add_dependencies(plugin_tests plughost rgsdaw-test-plugins rgsdaw-test-crash-on-scan rgsdaw-test-hang-on-scan
        rgsdaw-test-vst3)
    add_test(NAME plugin_tests COMMAND plugin_tests)
    set_tests_properties(plugin_tests PROPERTIES LABELS plugins)
    if(WIN32)
        target_link_libraries(plugin_tests PRIVATE user32 gdi32)
    elseif(APPLE)
        target_link_libraries(plugin_tests PRIVATE "-framework CoreGraphics" "-framework CoreFoundation")
    endif()

    # The Windows bridge under Wine (cmake/WineBridge.cmake).
    if(RGSDAW_HAVE_WINE_BRIDGE)
        target_sources(plugin_tests PRIVATE plugins/TestWindowsBridge.cpp)
        target_compile_definitions(plugin_tests PRIVATE
            RGSDAW_PLUGHOST_WIN="${CMAKE_BINARY_DIR}/bin/plughost-win.exe.so"
            RGSDAW_WIN_TEST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/test-plugins/windows"
            RGSDAW_WINE_TEST_PREFIX="${CMAKE_BINARY_DIR}/wine-test-prefix")
        add_dependencies(plugin_tests rgsdaw_wine_bridge rgsdaw_windows_test_plugins)
    endif()
    # Linux: plugin windows (native and bridged) are checked on the X display.
    if(UNIX AND NOT APPLE)
        find_package(X11)
        if(X11_FOUND)
            target_link_libraries(plugin_tests PRIVATE X11::X11)
            target_compile_definitions(plugin_tests PRIVATE RGSDAW_TEST_HAVE_X11=1)
        endif()
    endif()
endif()

# --- Recording through a real JACK server (a helper client plays a tone into
# input 1). Skipped without JACK. Linux/macOS (dlopen).
if(NOT WIN32)
    add_executable(jack_record_smoke audio/JackRecordSmoke.cpp)
    target_link_libraries(jack_record_smoke PRIVATE rgsdaw::audio)
    rgsdaw_set_warnings(jack_record_smoke)
    add_test(NAME jack_record_smoke COMMAND jack_record_smoke)
    set_tests_properties(jack_record_smoke PROPERTIES SKIP_RETURN_CODE 77 LABELS audio)

    # --- Hardware check with a real MOTU M4 (see the file for how to run it).
    # Skipped unless RGSDAW_HARDWARE_TESTS=1 and an M4 is connected.
    add_executable(hardware_m4_record hardware/M4RecordCheck.cpp)
    target_link_libraries(hardware_m4_record PRIVATE rgsdaw::audio)
    rgsdaw_set_warnings(hardware_m4_record)
    add_test(NAME hardware_m4_record COMMAND hardware_m4_record)
    set_tests_properties(hardware_m4_record PROPERTIES SKIP_RETURN_CODE 77 LABELS hardware RUN_SERIAL TRUE TIMEOUT 60)
endif()

# --- ALSA fallback against ALSA's "null" device (Linux). Skipped if unavailable.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(alsa_null_smoke audio/AlsaNullSmoke.cpp)
    target_link_libraries(alsa_null_smoke PRIVATE rgsdaw::audio)
    rgsdaw_set_warnings(alsa_null_smoke)
    add_test(NAME alsa_null_smoke COMMAND alsa_null_smoke)
    set_tests_properties(alsa_null_smoke PROPERTIES SKIP_RETURN_CODE 77 LABELS audio)
endif()
