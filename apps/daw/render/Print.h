#pragma once
// Printing a channel through its effects (reamp): the channel's audio clips
// played through its insert chain only, with nothing else in the mix. The
// print is pre-fader: no fader, pan, sends, buses or Master, so the printed
// channel can keep the source's fader and pan without applying them twice.
//
// It covers the channel's audio clips, from the first clip's start to the end
// of the last one, plus the chain's tail (an amp's reverb, a delay) until it
// dies away. It starts exactly at the first clip: the chain's latency is
// taken off the front.

#include "MixGraph.h"
#include "StemExport.h"

#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rgsdaw::app {

struct PrintSettings {
    double sampleRate = 48000.0;
    double maxTailSeconds = 10.0;
    double silenceDb = -80.0;
    double preRollSeconds = 0.0; // silence run through first, to settle plugins
    // Freezing: everything the channel plays in the song (notes through its
    // instrument, and its audio clips), not just its audio clips; and with
    // its pan in, so the frozen audio plays back as the channel sounded.
    bool wholeChannel = false;
    bool bakePan = false;
};

struct PrintResult {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    double startBeat = 0.0;   // where the print starts on the timeline
    double partBeats = 0.0;   // the clips' span
    double lengthBeats = 0.0; // the whole file, tail included: the printed clip's length
    std::vector<float> left, right;
};

// Reports progress 0..1; returning false cancels.
PrintResult PrintTrack(const model::Project& project, std::uint32_t trackId, const PrintSettings& settings,
                       const StemExportSources& sources, const std::function<bool(double)>& progress = {});

} // namespace rgsdaw::app
