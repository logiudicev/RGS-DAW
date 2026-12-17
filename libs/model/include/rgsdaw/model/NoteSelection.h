#pragma once
// Which notes of one channel in one pattern are selected in the Piano Roll.
// The selection belongs to that pattern and channel: moving to another
// clears it, and indices past the end (after an undo) are dropped.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rgsdaw::model {

class NoteSelection {
public:
    // Call each frame with what the Piano Roll shows.
    void SyncTo(std::uint32_t patternId, std::uint32_t trackId, std::size_t noteCount);
    void Clear() { indices_.clear(); }
    bool Empty() const noexcept { return indices_.empty(); }
    bool Contains(std::size_t index) const;
    // Click: select just this note. Shift+click (add): add it, or take it out.
    void Click(std::size_t index, bool add);
    void SelectAll(std::size_t noteCount);
    const std::vector<std::size_t>& Indices() const noexcept { return indices_; } // sorted, unique
    // What an edit like FIT acts on: the selection, or every note if none.
    std::vector<std::size_t> TargetsOrAll(std::size_t noteCount) const;

private:
    std::uint32_t patternId_ = 0, trackId_ = 0;
    std::vector<std::size_t> indices_;
};

} // namespace rgsdaw::model
