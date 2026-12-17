#pragma once
// Included first in every file of the Windows bridge (plughost-win). The VST3
// SDK compiles its Windows code here, but against Wine's headers and glibc
// instead of MSVC's; these settings make that work.
//
// Rule for bridge code: no std::filesystem. With _WIN32 defined, libstdc++'s
// headers lay std::filesystem::path out the Windows way (wide characters),
// but the libstdc++ the bridge links is the Linux build: the two disagree and
// the heap is corrupted. Use POSIX calls (stat, opendir) instead.

// Release builds of the SDK mark functions __forceinline, an MSVC keyword
// that Wine's headers define only after <windows.h>.
#ifndef __forceinline
#define __forceinline inline __attribute__((always_inline))
#endif

// The SDK's Windows deprecation marker uses __declspec(deprecated(msg)),
// which Wine's headers turn into invalid code. Its platform header has an
// include guard, so set the marker right after it once.
#include "pluginterfaces/base/fplatform.h"
#undef SMTG_DEPRECATED_ATTRIBUTE
#define SMTG_DEPRECATED_ATTRIBUTE(msg) [[deprecated(msg)]]
