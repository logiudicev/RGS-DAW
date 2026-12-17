#pragma once
// Owns the project and its history. The only way to change the project.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rgsdaw::model {

class UndoStack {
public:
    explicit UndoStack(Project initial = {}, std::size_t maxSteps = 1000);

    const Project& Document() const noexcept { return project_; }
    // Changes on every change (do, undo, redo); cheap "did anything change?"
    // check. Unique across all undo stacks, so replacing the stack (opening a
    // project) always looks like a change to anyone comparing versions.
    std::uint64_t Version() const noexcept { return version_; }

    // Applies the edit and records it. A null edit does nothing.
    // If `allowMerge` and the previous step accepts it, they become one step.
    void Do(std::unique_ptr<Edit> edit, bool allowMerge = false);
    bool Undo();
    bool Redo();

    bool CanUndo() const noexcept { return !done_.empty(); }
    bool CanRedo() const noexcept { return !undone_.empty(); }
    std::string UndoName() const { return done_.empty() ? std::string() : done_.back()->Name(); }
    std::string RedoName() const { return undone_.empty() ? std::string() : undone_.back()->Name(); }
    std::size_t UndoDepth() const noexcept { return done_.size(); }

    // Renames the project (Save As). The name is file-level metadata, like the
    // folder it lives in, so this is not an undo step.
    void SetProjectName(std::string name) {
        project_.name = std::move(name);
        version_ = NextVersion();
    }

    // Stops the next Do from merging into the current last step.
    void BreakMerge() noexcept { mergeOpen_ = false; }

private:
    static std::uint64_t NextVersion() noexcept;
    Project project_;
    std::vector<std::unique_ptr<Edit>> done_;
    std::vector<std::unique_ptr<Edit>> undone_;
    std::size_t maxSteps_;
    std::uint64_t version_ = NextVersion();
    bool mergeOpen_ = false;
};

} // namespace rgsdaw::model
