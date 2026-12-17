#pragma once
// Every user action is a registered command with an id, a title and a key.
// Keys, menus and the command palette all run commands, so everything the
// app can do is reachable from the keyboard and searchable by name.
//
// Key codes are SDL keycodes (letters are their lowercase ASCII values), kept
// as plain integers so this header doesn't depend on SDL.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::model {

enum KeyMod : std::uint8_t {
    kModNone = 0,
    kModCtrl = 1 << 0,  // Cmd on macOS is mapped to this by the app
    kModShift = 1 << 1,
    kModAlt = 1 << 2,
};

struct KeyChord {
    std::uint32_t key = 0;
    std::uint8_t mods = kModNone;
    bool operator==(const KeyChord&) const = default;
};

// "Ctrl+Shift+Z" style label for menus and the palette.
std::string ToLabel(const KeyChord& chord);

// Where a command's keys apply. Playlist commands win while the Playlist has
// focus (it was clicked last); global commands apply everywhere else, and
// under a Playlist key that is disabled.
enum class CommandScope : std::uint8_t { Global, Playlist, PianoRoll };

struct Command {
    std::string id;     // stable, dotted: "track.mute"
    std::string title;  // shown in the palette: "Mute or unmute track"
    std::vector<KeyChord> keys; // empty means palette-only (must say so explicitly)
    bool paletteOnly = false;
    std::function<bool()> enabled; // null means always enabled
    std::function<void()> run;
    CommandScope scope = CommandScope::Global;
};

class CommandRegistry {
public:
    // Ids must be unique, and a key chord unique within its scope; a
    // duplicate is a programming error and returns false.
    bool Add(Command command);

    const Command* Find(std::string_view id) const;
    // The command a chord runs with `focus` active: that scope's, else global.
    const Command* FindByKey(const KeyChord& chord, CommandScope focus = CommandScope::Global) const;
    const std::vector<Command>& All() const noexcept { return commands_; }

    // Runs the command bound to the chord if it is enabled. Returns true if a
    // command handled the key.
    bool RunKey(const KeyChord& chord, CommandScope focus = CommandScope::Global) const;
    bool Run(std::string_view id) const;

    // Palette search: enabled commands whose title or id contains the query's
    // letters in order, best matches first. Empty query lists everything.
    std::vector<const Command*> Search(std::string_view query) const;

private:
    std::vector<Command> commands_;
};

// Subsequence match score (higher is better), or nullopt if no match.
// Consecutive letters and word starts score higher.
std::optional<int> FuzzyScore(std::string_view query, std::string_view text);

} // namespace rgsdaw::model
