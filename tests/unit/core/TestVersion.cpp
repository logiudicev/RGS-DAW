#include "rgsdaw/core/Version.h"

#include <doctest/doctest.h>

#include <string>

TEST_SUITE("core/Version") {

TEST_CASE("VersionString matches the numbers from project()") {
    const std::string expected = "RGS-DAW "
        + std::to_string(rgsdaw::core::kVersionMajor) + "."
        + std::to_string(rgsdaw::core::kVersionMinor) + "."
        + std::to_string(rgsdaw::core::kVersionPatch);

    CHECK(rgsdaw::core::VersionString() == expected);
}

TEST_CASE("VersionString returns the same view every call") {
    // Same pointer both times proves it points at static storage,
    // so it never allocates and is safe on the audio thread.
    const auto first = rgsdaw::core::VersionString();
    const auto second = rgsdaw::core::VersionString();
    CHECK(first.data() == second.data());
    CHECK_FALSE(first.empty());
}

} // TEST_SUITE
