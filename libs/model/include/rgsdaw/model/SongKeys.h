#pragma once
// Keys between the project and the song manifest (libs/songfile): the
// manifest's key for a section comes from the key of the pattern it plays.

#include "rgsdaw/model/Project.h"
#include "rgsdaw/model/Scales.h"
#include "rgsdaw/songfile/SongManifest.h"

#include <cstdint>

namespace rgsdaw::model {

songfile::MusicalKey ToSongKey(const MusicalKey& key) noexcept;
MusicalKey FromSongKey(const songfile::MusicalKey& key) noexcept;

// The manifest key for a section playing `patternId`: the pattern's own key,
// else the project key.
songfile::MusicalKey SectionKeyForPattern(const Project& project, std::uint32_t patternId) noexcept;

} // namespace rgsdaw::model
