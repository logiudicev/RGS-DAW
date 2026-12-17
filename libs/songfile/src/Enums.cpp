#include "rgsdaw/songfile/Enums.h"

#include <array>
#include <cstddef>
#include <utility>

namespace rgsdaw::songfile {
namespace {

// One table per enum, in enum order. The static_asserts below fail the build
// if an enum value is added without a spelling.
constexpr std::array kSectionKindNames{
    std::pair{SectionKind::Intro, std::string_view{"intro"}},
    std::pair{SectionKind::Verse, std::string_view{"verse"}},
    std::pair{SectionKind::PreChorus, std::string_view{"pre-chorus"}},
    std::pair{SectionKind::Chorus, std::string_view{"chorus"}},
    std::pair{SectionKind::Bridge, std::string_view{"bridge"}},
    std::pair{SectionKind::Breakdown, std::string_view{"breakdown"}},
    std::pair{SectionKind::Solo, std::string_view{"solo"}},
    std::pair{SectionKind::Interlude, std::string_view{"interlude"}},
    std::pair{SectionKind::Outro, std::string_view{"outro"}},
    std::pair{SectionKind::Other, std::string_view{"other"}},
};

constexpr std::array kStemBusNames{
    std::pair{StemBus::Drums, std::string_view{"drums"}},
    std::pair{StemBus::Guitars, std::string_view{"guitars"}},
    std::pair{StemBus::Bass, std::string_view{"bass"}},
    std::pair{StemBus::Leads, std::string_view{"leads"}},
    std::pair{StemBus::Vocals, std::string_view{"vocals"}},
    std::pair{StemBus::Other, std::string_view{"other"}},
};

constexpr std::array kPitchClassNames{
    std::pair{PitchClass::C, std::string_view{"C"}},
    std::pair{PitchClass::CSharp, std::string_view{"C#"}},
    std::pair{PitchClass::D, std::string_view{"D"}},
    std::pair{PitchClass::DSharp, std::string_view{"D#"}},
    std::pair{PitchClass::E, std::string_view{"E"}},
    std::pair{PitchClass::F, std::string_view{"F"}},
    std::pair{PitchClass::FSharp, std::string_view{"F#"}},
    std::pair{PitchClass::G, std::string_view{"G"}},
    std::pair{PitchClass::GSharp, std::string_view{"G#"}},
    std::pair{PitchClass::A, std::string_view{"A"}},
    std::pair{PitchClass::ASharp, std::string_view{"A#"}},
    std::pair{PitchClass::B, std::string_view{"B"}},
};

constexpr std::array kKeyModeNames{
    std::pair{KeyMode::Major, std::string_view{"major"}},
    std::pair{KeyMode::Minor, std::string_view{"minor"}},
    std::pair{KeyMode::HarmonicMinor, std::string_view{"harmonic-minor"}},
    std::pair{KeyMode::MelodicMinor, std::string_view{"melodic-minor"}},
    std::pair{KeyMode::Dorian, std::string_view{"dorian"}},
    std::pair{KeyMode::Phrygian, std::string_view{"phrygian"}},
    std::pair{KeyMode::Lydian, std::string_view{"lydian"}},
    std::pair{KeyMode::Mixolydian, std::string_view{"mixolydian"}},
    std::pair{KeyMode::Locrian, std::string_view{"locrian"}},
    std::pair{KeyMode::MajorPentatonic, std::string_view{"major-pentatonic"}},
    std::pair{KeyMode::MinorPentatonic, std::string_view{"minor-pentatonic"}},
    std::pair{KeyMode::Blues, std::string_view{"blues"}},
    std::pair{KeyMode::PhrygianDominant, std::string_view{"phrygian-dominant"}},
    std::pair{KeyMode::Chromatic, std::string_view{"chromatic"}},
};

// True when table[i].first == Enum(i) for every row, so a lookup by index
// is the same as a search and the table can't drift out of order.
template <typename Table>
constexpr bool IsInEnumOrder(const Table& table) {
    for (std::size_t i = 0; i < table.size(); ++i) {
        if (static_cast<std::size_t>(table[i].first) != i) {
            return false;
        }
    }
    return true;
}

static_assert(IsInEnumOrder(kSectionKindNames));
static_assert(kSectionKindNames.size() == static_cast<std::size_t>(SectionKind::Other) + 1);
static_assert(IsInEnumOrder(kStemBusNames));
static_assert(kStemBusNames.size() == static_cast<std::size_t>(StemBus::Other) + 1);
static_assert(IsInEnumOrder(kPitchClassNames));
static_assert(kPitchClassNames.size() == static_cast<std::size_t>(PitchClass::B) + 1);
static_assert(IsInEnumOrder(kKeyModeNames));
static_assert(kKeyModeNames.size() == static_cast<std::size_t>(KeyMode::Chromatic) + 1);

template <typename Table, typename Enum>
std::string_view NameOf(const Table& table, Enum value) noexcept {
    const auto index = static_cast<std::size_t>(value);
    return index < table.size() ? table[index].second : std::string_view{};
}

template <typename Table>
auto ValueOf(const Table& table, std::string_view text) noexcept
    -> std::optional<typename Table::value_type::first_type> {
    for (const auto& [value, name] : table) {
        if (name == text) {
            return value;
        }
    }
    return std::nullopt;
}

} // namespace

std::string_view ToString(SectionKind value) noexcept { return NameOf(kSectionKindNames, value); }
std::string_view ToString(StemBus value) noexcept { return NameOf(kStemBusNames, value); }
std::string_view ToString(PitchClass value) noexcept { return NameOf(kPitchClassNames, value); }
std::string_view ToString(KeyMode value) noexcept { return NameOf(kKeyModeNames, value); }

std::optional<SectionKind> ParseSectionKind(std::string_view text) noexcept {
    return ValueOf(kSectionKindNames, text);
}
std::optional<StemBus> ParseStemBus(std::string_view text) noexcept {
    return ValueOf(kStemBusNames, text);
}
std::optional<PitchClass> ParsePitchClass(std::string_view text) noexcept {
    return ValueOf(kPitchClassNames, text);
}
std::optional<KeyMode> ParseKeyMode(std::string_view text) noexcept {
    if (text == "natural-minor") return KeyMode::Minor; // the model's spelling
    return ValueOf(kKeyModeNames, text);
}

} // namespace rgsdaw::songfile
