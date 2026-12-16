#pragma once
// Marks code that runs on the audio thread.
//
// RGSDAW_NONBLOCKING goes after a function's parameter list:
//     void Process(Block& block) noexcept RGSDAW_NONBLOCKING;
// With Clang 20+ and the linux-rtsan preset, RealtimeSanitizer aborts the
// program if such a function (or anything it calls) allocates, takes a lock,
// sleeps or touches a file. With other compilers it expands to nothing.

#if defined(__has_cpp_attribute)
#    if __has_cpp_attribute(clang::nonblocking)
#        define RGSDAW_NONBLOCKING [[clang::nonblocking]]
#    endif
#endif

#ifndef RGSDAW_NONBLOCKING
#    define RGSDAW_NONBLOCKING
#endif

#include <cstddef>
#include <new>

namespace rgsdaw::core {

// Size used to keep data written by different threads on different cache
// lines, so the producer and consumer don't slow each other down.
// A fixed 64 rather than std::hardware_destructive_interference_size, whose
// value can differ between compilers and would change struct layouts.
inline constexpr std::size_t kCacheLineSize = 64;

} // namespace rgsdaw::core
