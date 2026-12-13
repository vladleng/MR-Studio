#include "mrs/musical.hpp"

#include <algorithm>
#include <string_view>

namespace mrs {
namespace {
constexpr std::uint32_t tone(unsigned semitones) { return 1u << semitones; }

std::optional<int> read_pitch(std::string_view& text) noexcept {
    constexpr std::string_view names = "CDEFGAB";
    constexpr int pitches[] = {0, 2, 4, 5, 7, 9, 11};
    if (text.empty()) return {};
    const auto index = names.find(text.front());
    if (index == names.npos) return {};
    int pitch = pitches[index];
    text.remove_prefix(1);
    for (const auto& [mark, offset] : {
             std::pair<std::string_view, int>{"#", 1}, {"b", -1}, {"♯", 1}, {"♭", -1}}) {
        if (text.starts_with(mark)) {
            pitch += offset;
            text.remove_prefix(mark.size());
            break;
        }
    }
    return (pitch + 12) % 12;
}

constexpr auto major = tone(0) | tone(4) | tone(7);
constexpr auto minor = tone(0) | tone(3) | tone(7);
constexpr auto diminished = tone(0) | tone(3) | tone(6);
struct Quality { std::string_view name; std::uint32_t intervals; };
constexpr Quality qualities[] = {
    {"maj13", major | tone(11) | tone(14) | tone(21)},
    {"m7b5", diminished | tone(10)}, {"dim7", diminished | tone(9)},
    {"maj9", major | tone(11) | tone(14)}, {"maj7", major | tone(11)},
    {"min7", minor | tone(10)}, {"sus2", tone(0) | tone(2) | tone(7)},
    {"sus4", tone(0) | tone(5) | tone(7)}, {"add9", major | tone(14)},
    {"mMaj7", minor | tone(11)}, {"dim", diminished},
    {"aug", tone(0) | tone(4) | tone(8)}, {"maj", major}, {"min", minor},
    {"m9", minor | tone(10) | tone(14)}, {"m7", minor | tone(10)},
    {"m6", minor | tone(9)}, {"13", major | tone(10) | tone(14) | tone(21)},
    {"11", major | tone(10) | tone(14) | tone(17)},
    {"9", major | tone(10) | tone(14)}, {"7", major | tone(10)},
    {"6", major | tone(9)}, {"m", minor}, {"", major}
};
constexpr Quality extensions[] = {
    {"b9", tone(13)}, {"#9", tone(15)}, {"#11", tone(18)}, {"b13", tone(20)},
    {"9", tone(14)}, {"11", tone(17)}, {"13", tone(21)}, {"b5", tone(6)}, {"#5", tone(8)}
};
}

std::optional<ChordHarmony> parse_chord_harmony(std::string_view symbol) noexcept {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = symbol.find_first_not_of(whitespace);
    if (first == symbol.npos) return {};
    symbol = symbol.substr(first, symbol.find_last_not_of(whitespace) - first + 1);
    const auto root = read_pitch(symbol);
    if (!root) return {};
    ChordHarmony result;
    result.root = *root;
    const auto slash = symbol.find('/');
    if (slash != symbol.npos) {
        auto bass = symbol.substr(slash + 1);
        result.bass = read_pitch(bass);
        if (!result.bass || !bass.empty()) return {};
        symbol = symbol.substr(0, slash);
    }
    const auto opening = symbol.find('(');
    const auto quality = symbol.substr(0, opening);
    const auto found = std::find_if(std::begin(qualities), std::end(qualities),
                                    [quality](const auto& q) { return q.name == quality; });
    if (found == std::end(qualities)) return {};
    result.intervals = found->intervals;
    if (opening == symbol.npos) return result;
    if (!symbol.ends_with(')')) return {};
    symbol = symbol.substr(opening + 1, symbol.size() - opening - 2);
    for (;;) {
        const auto comma = symbol.find(',');
        auto name = symbol.substr(0, comma);
        std::string_view accidental;
        if (name.starts_with("♭") || name.starts_with("♯")) {
            accidental = name.substr(0, std::string_view{"♭"}.size());
            name.remove_prefix(accidental.size());
        }
        const auto extension = std::find_if(std::begin(extensions), std::end(extensions),
            [name, accidental](const auto& q) {
                if (accidental.empty()) return q.name == name;
                return q.name.front() == (accidental == "♭" ? 'b' : '#') && q.name.substr(1) == name;
            });
        if (extension == std::end(extensions)) return {};
        if (extension->intervals & (tone(6) | tone(8))) result.intervals &= ~tone(7);
        result.intervals |= extension->intervals;
        if (comma == symbol.npos) return result;
        symbol.remove_prefix(comma + 1);
    }
}

std::optional<ChordHarmony> chord_harmony(const Chord& chord) noexcept {
    return chord.harmony ? chord.harmony : parse_chord_harmony(chord.symbol);
}

std::optional<ChordHarmony> harmony_at(const Project& project, Tick tick) noexcept {
    const auto after = std::upper_bound(project.chords.begin(), project.chords.end(), tick,
        [](Tick position, const Chord& chord) { return position < chord.start; });
    if (after == project.chords.begin()) return {};
    const auto& chord = *std::prev(after);
    return tick < chord.end ? chord_harmony(chord) : std::nullopt;
}
}
