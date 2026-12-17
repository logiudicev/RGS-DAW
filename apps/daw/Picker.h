#pragma once
// A keyboard-driven list overlay: type to filter, Up/Down to move, Enter to
// choose, Esc to close. Used by the command palette and the plugin chooser.

#include "rgsdaw/model/Commands.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace rgsdaw::app {

struct PickerItem {
    std::string title;
    std::string hint; // right-aligned: a key label, a vendor, a status
    std::function<void()> choose;
};

class Picker {
public:
    // True while the starting text of a text prompt is still selected.
    bool StartTextSelected() const noexcept { return replaceOnType_; }
    void Open(std::string prompt, std::vector<PickerItem> items) {
        textMode_ = false;
        replaceOnType_ = false;
        submit_ = nullptr;
        prompt_ = std::move(prompt);
        items_ = std::move(items);
        query_.clear();
        open_ = true;
        Refilter();
    }
    // Free-text prompt: Enter submits whatever was typed.
    void OpenText(std::string prompt, std::string initial, std::function<void(const std::string&)> submit) {
        prompt_ = std::move(prompt);
        items_.clear();
        visible_.clear();
        query_ = std::move(initial);
        submit_ = std::move(submit);
        textMode_ = true;
        open_ = true;
        replaceOnType_ = !query_.empty(); // the starting text is "selected": typing replaces it
    }
    bool IsTextPrompt() const noexcept { return textMode_; }
    void Close() { open_ = false; }
    // Swaps the items of an open picker, keeping what was typed.
    void ReplaceItems(std::vector<PickerItem> items) {
        items_ = std::move(items);
        Refilter();
    }
    bool IsOpen() const noexcept { return open_; }

    void Type(const std::string& text) {
        if (replaceOnType_) query_.clear();
        replaceOnType_ = false;
        query_ += text;
        if (!textMode_) Refilter();
    }
    void Backspace() {
        if (replaceOnType_) {
            query_.clear(); // deletes the selected starting text
            replaceOnType_ = false;
            return;
        }
        if (query_.empty()) return;
        // Remove one UTF-8 code point.
        std::size_t cut = query_.size() - 1;
        while (cut > 0 && (static_cast<unsigned char>(query_[cut]) & 0xC0) == 0x80) --cut;
        query_.erase(cut);
        if (!textMode_) Refilter();
    }
    void Move(int step) {
        if (visible_.empty()) return;
        selected_ = std::clamp(selected_ + step, 0, static_cast<int>(visible_.size()) - 1);
    }
    void SelectVisible(int index) {
        if (index >= 0 && index < static_cast<int>(visible_.size())) selected_ = index;
    }
    // Closes the picker, then runs the chosen item's action.
    void Choose() {
        if (textMode_) {
            auto submit = submit_;
            const std::string text = query_;
            open_ = false;
            if (submit) submit(text);
            return;
        }
        if (visible_.empty()) return;
        auto action = items_[visible_[static_cast<std::size_t>(selected_)]].choose;
        open_ = false;
        if (action) action();
    }

    const std::string& Prompt() const noexcept { return prompt_; }
    const std::string& Query() const noexcept { return query_; }
    int Selected() const noexcept { return selected_; }
    std::size_t VisibleCount() const noexcept { return visible_.size(); }
    const PickerItem& Visible(std::size_t i) const { return items_[visible_[i]]; }

private:
    bool replaceOnType_ = false;
    void Refilter() {
        std::vector<std::pair<int, std::size_t>> scored;
        for (std::size_t i = 0; i < items_.size(); ++i) {
            if (const auto score = model::FuzzyScore(query_, items_[i].title)) {
                scored.emplace_back(*score, i);
            }
        }
        std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        visible_.clear();
        for (const auto& s : scored) visible_.push_back(s.second);
        selected_ = 0;
    }

    bool open_ = false;
    bool textMode_ = false;
    std::function<void(const std::string&)> submit_;
    std::string prompt_;
    std::string query_;
    std::vector<PickerItem> items_;
    std::vector<std::size_t> visible_;
    int selected_ = 0;
};

} // namespace rgsdaw::app
