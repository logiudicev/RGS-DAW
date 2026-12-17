#include "rgsdaw/model/Commands.h"

#include <algorithm>
#include <cctype>

namespace rgsdaw::model {

namespace {

// SDL keycode values for the few non-printable keys we label.
constexpr std::uint32_t kKeyReturn = 0x0000000du;
constexpr std::uint32_t kKeyEscape = 0x0000001bu;
constexpr std::uint32_t kKeyDelete = 0x0000007fu;
constexpr std::uint32_t kKeySpace = 0x00000020u;
constexpr std::uint32_t kKeyRight = 0x4000004fu;
constexpr std::uint32_t kKeyLeft = 0x40000050u;
constexpr std::uint32_t kKeyDown = 0x40000051u;
constexpr std::uint32_t kKeyUp = 0x40000052u;

char Lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

} // namespace

std::string ToLabel(const KeyChord& chord) {
    std::string label;
    if (chord.mods & kModCtrl) label += "Ctrl+";
    if (chord.mods & kModAlt) label += "Alt+";
    if (chord.mods & kModShift) label += "Shift+";
    switch (chord.key) {
    case kKeyReturn: label += "Enter"; break;
    case kKeyEscape: label += "Esc"; break;
    case kKeyDelete: label += "Delete"; break;
    case kKeySpace: label += "Space"; break;
    case kKeyUp: label += "Up"; break;
    case kKeyDown: label += "Down"; break;
    case kKeyLeft: label += "Left"; break;
    case kKeyRight: label += "Right"; break;
    default:
        if (chord.key < 128 && std::isprint(static_cast<int>(chord.key))) {
            label += static_cast<char>(std::toupper(static_cast<int>(chord.key)));
        } else {
            label += "Key " + std::to_string(chord.key);
        }
    }
    return label;
}

bool CommandRegistry::Add(Command command) {
    if (command.id.empty() || command.title.empty() || !command.run || Find(command.id) != nullptr) {
        return false;
    }
    for (const KeyChord& key : command.keys) {
        for (const Command& other : commands_) {
            if (other.scope == command.scope && std::find(other.keys.begin(), other.keys.end(), key) != other.keys.end()) {
                return false;
            }
        }
    }
    commands_.push_back(std::move(command));
    return true;
}

const Command* CommandRegistry::Find(std::string_view id) const {
    for (const Command& c : commands_) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

namespace {
const Command* InScope(const std::vector<Command>& all, const KeyChord& chord, CommandScope scope) {
    for (const Command& c : all) {
        if (c.scope == scope && std::find(c.keys.begin(), c.keys.end(), chord) != c.keys.end()) return &c;
    }
    return nullptr;
}
} // namespace

const Command* CommandRegistry::FindByKey(const KeyChord& chord, CommandScope focus) const {
    if (focus != CommandScope::Global) {
        if (const Command* c = InScope(commands_, chord, focus)) return c;
    }
    return InScope(commands_, chord, CommandScope::Global);
}

bool CommandRegistry::RunKey(const KeyChord& chord, CommandScope focus) const {
    if (focus != CommandScope::Global) {
        const Command* c = InScope(commands_, chord, focus);
        if (c != nullptr && (!c->enabled || c->enabled())) {
            c->run();
            return true;
        }
    }
    const Command* c = InScope(commands_, chord, CommandScope::Global);
    if (c == nullptr || (c->enabled && !c->enabled())) {
        return false;
    }
    c->run();
    return true;
}

bool CommandRegistry::Run(std::string_view id) const {
    const Command* c = Find(id);
    if (c == nullptr || (c->enabled && !c->enabled())) {
        return false;
    }
    c->run();
    return true;
}

std::optional<int> FuzzyScore(std::string_view query, std::string_view text) {
    if (query.empty()) {
        return 0;
    }
    int score = 0;
    std::size_t q = 0;
    bool previousMatched = false;
    for (std::size_t i = 0; i < text.size() && q < query.size(); ++i) {
        if (Lower(text[i]) == Lower(query[q])) {
            int points = 1;
            if (previousMatched) points += 5;                                        // consecutive
            if (i == 0 || text[i - 1] == ' ' || text[i - 1] == '.') points += 8;     // word start
            score += points;
            ++q;
            previousMatched = true;
        } else {
            previousMatched = false;
        }
    }
    if (q < query.size()) {
        return std::nullopt;
    }
    return score - static_cast<int>(text.size()) / 8; // prefer shorter titles on ties
}

std::vector<const Command*> CommandRegistry::Search(std::string_view query) const {
    std::vector<std::pair<int, const Command*>> scored;
    for (const Command& c : commands_) {
        if (c.enabled && !c.enabled()) continue;
        const auto titleScore = FuzzyScore(query, c.title);
        const auto idScore = FuzzyScore(query, c.id);
        if (!titleScore && !idScore) continue;
        scored.emplace_back(std::max(titleScore.value_or(-1000), idScore.value_or(-1000)), &c);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<const Command*> result;
    result.reserve(scored.size());
    for (const auto& entry : scored) result.push_back(entry.second);
    return result;
}

} // namespace rgsdaw::model
