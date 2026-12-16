# rgsdaw_set_warnings(<target>)
# Strict warnings on our own code only. Third-party targets never get these.
# Warnings are errors, so a warning can't sit unnoticed in a build log.
function(rgsdaw_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4 /WX /permissive- /utf-8
            # C4324: structure padded due to alignas. Intentional: the
            # lock-free queues pad to keep threads on separate cache lines.
            /wd4324)
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Werror
            -Wshadow -Wconversion -Wsign-conversion
            -Wnon-virtual-dtor -Wold-style-cast -Wcast-align
            -Woverloaded-virtual -Wnull-dereference
            -Wdouble-promotion -Wimplicit-fallthrough)
    endif()
endfunction()
