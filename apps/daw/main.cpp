// RGS-DAW entry point. Step 1a stub: proves the build and the core link.
// The SDL3 window replaces this in milestone 1, step 4.

#include "rgsdaw/core/Version.h"

#include <cstdio>

int main() {
    const auto version = rgsdaw::core::VersionString();
    std::printf("%.*s\n", static_cast<int>(version.size()), version.data());
    return 0;
}
