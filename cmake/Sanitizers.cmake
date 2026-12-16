# RGSDAW_RTSAN: build everything with Clang's RealtimeSanitizer.
# Functions marked RGSDAW_NONBLOCKING then abort the program if they allocate,
# lock, sleep or do file I/O. Needs Clang 20 or newer (the linux-rtsan preset).

option(RGSDAW_RTSAN "Build with Clang RealtimeSanitizer (-fsanitize=realtime)" OFF)

if(RGSDAW_RTSAN)
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=realtime")
    set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=realtime")
    check_cxx_source_compiles("
        void f() noexcept [[clang::nonblocking]] {}
        int main() { f(); return 0; }" RGSDAW_HAS_RTSAN)
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NOT RGSDAW_HAS_RTSAN)
        message(FATAL_ERROR
            "RGSDAW_RTSAN needs Clang 20 or newer with RealtimeSanitizer. "
            "Compiler in use: ${CMAKE_CXX_COMPILER} ${CMAKE_CXX_COMPILER_VERSION}")
    endif()
    # C++ only: C dependencies (SDL, FreeType) may be built by a C compiler
    # that doesn't know -fsanitize=realtime, and RTSan only checks our
    # RGSDAW_NONBLOCKING C++ functions anyway.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fsanitize=realtime> $<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>)
    add_link_options(-fsanitize=realtime)
endif()
