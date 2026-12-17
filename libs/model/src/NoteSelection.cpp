#include "rgsdaw/model/NoteSelection.h"

#include <algorithm>

namespace rgsdaw::model {

void NoteSelection::SyncTo(std::uint32_t patternId, std::uint32_t trackId, std::size_t noteCount) {
    if (patternId != patternId_ || trackId != trackId_) {
        indices_.clear();
        patternId_ = patternId;
        trackId_ = trackId;
    }
    indices_.erase(std::remove_if(indices_.begin(), indices_.end(), [noteCount](std::size_t i) { return i >= noteCount; }),
                   indices_.end());
}

bool NoteSelection::Contains(std::size_t index) const {
    return std::binary_search(indices_.begin(), indices_.end(), index);
}

void NoteSelection::Click(std::size_t index, bool add) {
    if (!add) {
        indices_.assign(1, index);
        return;
    }
    const auto it = std::lower_bound(indices_.begin(), indices_.end(), index);
    if (it != indices_.end() && *it == index) indices_.erase(it);
    else indices_.insert(it, index);
}

void NoteSelection::SelectAll(std::size_t noteCount) {
    indices_.resize(noteCount);
    for (std::size_t i = 0; i < noteCount; ++i) indices_[i] = i;
}

std::vector<std::size_t> NoteSelection::TargetsOrAll(std::size_t noteCount) const {
    if (!indices_.empty()) return indices_;
    std::vector<std::size_t> all(noteCount);
    for (std::size_t i = 0; i < noteCount; ++i) all[i] = i;
    return all;
}

} // namespace rgsdaw::model
