#pragma once
// Undoable changes to the project. Every change to a Project goes through an
// Edit pushed onto the UndoStack; nothing else mutates the document.

#include "rgsdaw/model/Project.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>

namespace rgsdaw::model {

class Edit {
public:
    virtual ~Edit() = default;
    virtual void Apply(Project& project) = 0;
    virtual void Revert(Project& project) = 0;
    virtual std::string Name() const = 0;

    // Lets a quick run of the same edit (e.g. nudging gain five times) become
    // one undo step. Return true and absorb `next` to merge.
    virtual bool MergeWith(const Edit& next) { (void)next; return false; }
};

std::unique_ptr<Edit> MakeAddTrack(Track track, int index);
std::unique_ptr<Edit> MakeRemoveTrack(const Project& project, std::uint32_t trackId);
std::unique_ptr<Edit> MakeSetGain(const Project& project, std::uint32_t trackId, float newGainDb);
std::unique_ptr<Edit> MakeSetMute(const Project& project, std::uint32_t trackId, bool muted);
std::unique_ptr<Edit> MakeRenameTrack(const Project& project, std::uint32_t trackId, std::string name);
std::unique_ptr<Edit> MakeSetPlugin(const Project& project, std::uint32_t trackId, std::optional<PluginRef> plugin);
// Pan is clamped to -1..+1; quick runs of pan nudges merge into one undo step.
std::unique_ptr<Edit> MakeSetPan(const Project& project, std::uint32_t trackId, float pan);
// Source: test tone, mono input (channel 0 or 1), or stereo input (1+2).
std::unique_ptr<Edit> MakeSetSource(const Project& project, std::uint32_t trackId, TrackSource source, bool stereo,
                                    std::uint32_t inputChannel);
std::unique_ptr<Edit> MakeSetArmed(const Project& project, std::uint32_t trackId, bool armed);
std::unique_ptr<Edit> MakeSetMonitoring(const Project& project, std::uint32_t trackId, bool monitoring);
std::unique_ptr<Edit> MakeSetTake(const Project& project, std::uint32_t trackId, std::optional<std::string> take);

} // namespace rgsdaw::model
