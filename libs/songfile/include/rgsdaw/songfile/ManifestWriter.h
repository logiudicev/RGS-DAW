#pragma once
// Turns a SongManifest into song.json text.
// Output is deterministic: same manifest, same bytes, so files diff cleanly.

#include "rgsdaw/songfile/ManifestParser.h"
#include "rgsdaw/songfile/SongManifest.h"

#include <string>
#include <vector>

namespace rgsdaw::songfile {

// Pretty-printed JSON, 2-space indent, fields in schema order, trailing newline.
// Optional fields that are unset (key, loudness, empty tags or phrases, a zero
// tail) are left out.
std::string WriteManifest(const SongManifest& manifest);

// Every rule ParseManifest enforces, applied to an in-memory manifest.
// Empty result means the manifest is valid and will read back unchanged.
std::vector<ParseError> ValidateManifest(const SongManifest& manifest);

} // namespace rgsdaw::songfile
