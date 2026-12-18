#pragma once
// Song sections and stems, as stem export sees them: the ids it writes into
// the manifest, and which stem each channel exports as.

#include "rgsdaw/model/Project.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::model {

// "Verse A (live)" -> "verse-a-live": lowercase letters and digits, single
// dashes between, as manifest ids must be. Empty if nothing is left.
std::string ToKebab(std::string_view text);

// The manifest id of each section, in project.sections order: its name in
// kebab-case, "-2", "-3" ... for repeats, "section-N" for a name with no
// letters or digits.
std::vector<std::string> SectionExportIds(const Project& project);

// The stem a channel exports as: the stem of the first stem bus its output
// reaches (sends don't count). nullopt: it reaches Master without one.
std::optional<songfile::StemBus> StemOfTrack(const Project& project, std::uint32_t trackId);
// The stem whatever is routed to bus `busId` exports as (the first stem bus
// on its way to Master), or none. Master: none.
std::optional<songfile::StemBus> StemOfBus(const Project& project, std::uint32_t busId);

// The fixed stem buses in mix order, and their bus names ("Drums").
inline constexpr songfile::StemBus kStemBuses[] = {songfile::StemBus::Drums, songfile::StemBus::Guitars, songfile::StemBus::Bass,
                                                   songfile::StemBus::Leads, songfile::StemBus::Vocals};
std::string StemBusName(songfile::StemBus stem);

} // namespace rgsdaw::model
