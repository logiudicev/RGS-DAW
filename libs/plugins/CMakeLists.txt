# rgsdaw::plugins - DAW side of out-of-process plugin hosting: shared-memory
# audio exchange, control protocol, RemotePlugin, scanner. Linux only in
# milestone 1 (memfd, futexes, posix_spawn).
add_library(rgsdaw_plugins STATIC
    src/Ipc_posix.cpp
    src/PluginHosts.cpp
    src/Protocol.cpp
    src/RemotePlugin.cpp
    src/Scanner.cpp)
add_library(rgsdaw::plugins ALIAS rgsdaw_plugins)

target_include_directories(rgsdaw_plugins PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(rgsdaw_plugins PUBLIC cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(rgsdaw_plugins PUBLIC rgsdaw::core rgsdaw::audio Threads::Threads)
rgsdaw_set_warnings(rgsdaw_plugins)
