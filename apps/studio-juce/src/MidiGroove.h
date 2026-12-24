#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ui::midi_groove {

using Tick = std::int64_t;
struct Step { std::optional<Tick> timing; std::optional<int> velocity; std::optional<Tick> duration{}; };
// Source-meter metadata is descriptive only; application never consults it.
struct Meter { int numerator{}; int denominator{}; bool operator==(const Meter&) const = default; };
enum class Kind { unassigned=0, pianoRoll=1, drumGrid=2 };
struct Groove {
    std::string name;
    Tick grid{};
    std::vector<Step> steps;
    std::optional<Meter> sourceMeter{};
    Kind kind{Kind::unassigned};
    std::string folder{};
};
struct Folder { Kind kind{Kind::unassigned}; std::string name; bool operator==(const Folder&) const = default; };
struct Library { std::vector<Groove> grooves; std::vector<Folder> folders; };
inline bool validKind(Kind kind) {
    return kind == Kind::unassigned || kind == Kind::pianoRoll || kind == Kind::drumGrid;
}
inline bool visibleIn(const Groove& groove, Kind kind) {
    return groove.kind == Kind::unassigned || groove.kind == kind;
}
struct Event { Tick tick{}; int velocity{}; Tick duration{}; };

inline constexpr std::size_t maxSteps = 4096;
inline constexpr std::size_t maxGrooves = 256;
inline constexpr std::size_t maxFolders = 256;
inline constexpr std::size_t maxNameBytes = 128;
inline constexpr Tick maxGrid = 1000000;
inline constexpr Tick maxDuration = 1'000'000'000'000;
inline constexpr std::size_t maxEncodedBytes = 32 * 1024 * 1024;

inline bool validFolderName(std::string_view name) {
    if (name.empty() || name.size() > maxNameBytes) return false;
    bool hasNonSpace = false;
    for (unsigned char ch : name) {
        if (ch < 32 || ch == 127) return false;
        hasNonSpace |= ch != ' ';
    }
    return hasNonSpace;
}
inline bool validShape(const Groove& groove) {
    if (groove.grid < 1 || groove.grid > maxGrid || groove.steps.empty() || groove.steps.size() > maxSteps ||
        !validFolderName(groove.name) || !validKind(groove.kind) ||
        (!groove.folder.empty() && (groove.kind == Kind::unassigned || !validFolderName(groove.folder)))) return false;
    if (groove.sourceMeter) {
        const auto [numerator, denominator] = *groove.sourceMeter;
        if (numerator < 1 || numerator > 64 || denominator < 1 || denominator > 64 ||
            (denominator & (denominator - 1)) != 0) return false;
    }
    return true;
}

inline bool valid(const Groove& groove) {
    if (!validShape(groove)) return false;
    const Tick half = groove.grid / 2;
    for (const auto& step : groove.steps) {
        if (step.timing && (*step.timing < -half || *step.timing > half)) return false;
        if (step.velocity && (*step.velocity < 1 || *step.velocity > 127)) return false;
        if (step.duration && (*step.duration < 1 || *step.duration > maxDuration)) return false;
    }
    return true;
}

namespace detail {

inline Tick positiveModulo(Tick value, Tick divisor) {
    const auto remainder = value % divisor;
    return remainder < 0 ? remainder + divisor : remainder;
}

struct Position { std::size_t step; Tick offset; };

inline Position position(Tick grid, std::size_t count, Tick anchor, Tick tick) {
    const auto period = grid * static_cast<Tick>(count);
    // Reduce both absolute ticks before subtraction so even extreme anchors remain safe.
    const auto phase = positiveModulo(positiveModulo(tick, period) - positiveModulo(anchor, period), period);
    auto step = phase / grid;
    auto offset = phase % grid;
    if (offset >= grid - offset) {
        ++step; // Half-grid ties belong to the following slot, including at a loop boundary.
        offset -= grid;
    }
    return {static_cast<std::size_t>(step) % count, offset};
}

inline Tick mean(Tick sum, Tick count) {
    const auto quotient = sum / count;
    const auto remainder = sum % count;
    const auto threshold = count / 2 + count % 2;
    return quotient + (remainder >= threshold ? 1 : remainder <= -threshold ? -1 : 0);
}

} // namespace detail

inline Groove capture(std::string name, Tick grid, std::size_t stepCount, Tick anchor,
                      const std::vector<Event>& events) {
    if (stepCount == 0 || stepCount > maxSteps || grid < 1 || grid > maxGrid)
        throw std::invalid_argument("Invalid MIDI groove grid or length");
    Groove groove{std::move(name), grid, std::vector<Step>(stepCount)};
    if (!validShape(groove)) throw std::invalid_argument("Invalid MIDI groove name");
    struct Sum { Tick timing{}, velocity{}, count{}, duration{}, durationCount{}; };
    std::vector<Sum> sums(stepCount);
    for (const auto& event : events) {
        if (event.velocity < 1 || event.velocity > 127) continue;
        const auto position = detail::position(grid, stepCount, anchor, event.tick);
        auto& sum = sums[position.step];
        sum.timing += position.offset;
        sum.velocity += event.velocity;
        ++sum.count;
        if (event.duration > 0 && event.duration <= maxDuration) {
            sum.duration += event.duration;
            ++sum.durationCount;
        }
    }
    for (std::size_t i = 0; i < stepCount; ++i) {
        const auto& sum = sums[i];
        if (sum.count != 0)
            groove.steps[i] = {detail::mean(sum.timing, sum.count), static_cast<int>(detail::mean(sum.velocity, sum.count))};
        if (sum.durationCount != 0) groove.steps[i].duration = detail::mean(sum.duration, sum.durationCount);
    }
    return groove;
}

inline Event apply(const Groove& groove, Tick anchor, Event event, bool timing, bool velocity, bool duration = false) {
    if (groove.grid < 1 || groove.grid > maxGrid || groove.steps.empty() || groove.steps.size() > maxSteps)
        return event;
    const auto position = detail::position(groove.grid, groove.steps.size(), anchor, event.tick);
    const auto& step = groove.steps[position.step];
    const auto half = groove.grid / 2;
    if (timing && step.timing && *step.timing >= -half && *step.timing <= half) {
        const auto delta = *step.timing - position.offset;
        if ((delta >= 0 && event.tick <= (std::numeric_limits<Tick>::max)() - delta) ||
            (delta < 0 && event.tick >= (std::numeric_limits<Tick>::min)() - delta))
            event.tick += delta;
    }
    if (velocity && step.velocity && *step.velocity >= 1 && *step.velocity <= 127)
        event.velocity = *step.velocity;
    if (duration && step.duration && *step.duration >= 1 && *step.duration <= maxDuration)
        event.duration = *step.duration;
    return event;
}

inline bool valid(const Library& library) {
    if (library.grooves.size() > maxGrooves || library.folders.size() > maxFolders) return false;
    for (auto it = library.folders.begin(); it != library.folders.end(); ++it) {
        if (!validKind(it->kind) || it->kind == Kind::unassigned || !validFolderName(it->name) ||
            std::find(library.folders.begin(), it, *it) != it) return false;
    }
    for (auto it = library.grooves.begin(); it != library.grooves.end(); ++it) {
        if (!valid(*it) ||
            std::find_if(library.grooves.begin(), it, [&](const Groove& other) { return other.name == it->name; }) != it)
            return false;
        if (!it->folder.empty() &&
            std::find(library.folders.begin(), library.folders.end(), Folder{it->kind, it->folder}) == library.folders.end())
            return false;
    }
    return true;
}

inline std::string encodeLibrary(const Library& library) {
    if (!valid(library)) throw std::invalid_argument("Invalid MIDI groove library");
    const auto& grooves = library.grooves;
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    bool hasDuration = false, hasMeter = false, hasCategories = !library.folders.empty();
    for (const auto& groove : grooves) {
        hasMeter |= groove.sourceMeter.has_value();
        hasCategories |= groove.kind != Kind::unassigned;
        for (const auto& step : groove.steps) hasDuration |= step.duration.has_value();
    }
    stream << "MR_MIDI_GROOVE " << (hasCategories ? 4 : hasMeter ? 3 : hasDuration ? 2 : 1) << ' ' << grooves.size();
    if (hasCategories) stream << ' ' << library.folders.size();
    stream << '\n';
    if (hasCategories) {
        for (const auto& entry : library.folders)
            stream << static_cast<int>(entry.kind) << ' ' << std::quoted(entry.name) << '\n';
    }
    for (const auto& groove : grooves) {
        stream << std::quoted(groove.name) << ' ' << groove.grid << ' ' << groove.steps.size();
        if (hasMeter || hasCategories) stream << ' ' << (groove.sourceMeter ? groove.sourceMeter->numerator : 0)
                             << ' ' << (groove.sourceMeter ? groove.sourceMeter->denominator : 0);
        if (hasCategories) stream << ' ' << static_cast<int>(groove.kind) << ' ' << std::quoted(groove.folder);
        stream << '\n';
        for (const auto& step : groove.steps) {
            const int flags = (step.timing ? 1 : 0) | (step.velocity ? 2 : 0) | (step.duration ? 4 : 0);
            stream << flags << ' ' << step.timing.value_or(0) << ' ' << step.velocity.value_or(0);
            if (hasDuration || hasMeter || hasCategories) stream << ' ' << step.duration.value_or(0);
            stream << '\n';
        }
    }
    auto encoded = stream.str();
    if (encoded.size() > maxEncodedBytes) throw std::invalid_argument("MIDI Groove library is too large");
    return encoded;
}

inline Library decodeLibrary(std::string_view text, bool* parsed = nullptr) {
    if (parsed) *parsed = false;
    if (text.empty() || text.size() > maxEncodedBytes) return {};
    std::istringstream stream{std::string(text)};
    stream.imbue(std::locale::classic());
    std::string tag;
    int version{};
    std::size_t count{};
    if (!(stream >> tag >> version >> count) || tag != "MR_MIDI_GROOVE" || (version < 1 || version > 4) || count > maxGrooves)
        return {};
    Library library;
    if (version == 4) {
        std::size_t folderCount{};
        if (!(stream >> folderCount) || folderCount > maxFolders) return {};
        library.folders.reserve(folderCount);
        for (std::size_t i = 0; i < folderCount; ++i) {
            int folderKind{};
            Folder entry;
            if (!(stream >> folderKind) || (folderKind != 1 && folderKind != 2) ||
                (stream >> std::ws).peek() != '"' || !(stream >> std::quoted(entry.name))) return {};
            entry.kind = static_cast<Kind>(folderKind);
            library.folders.push_back(std::move(entry));
        }
    }
    auto& grooves = library.grooves;
    grooves.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        Groove groove;
        std::size_t stepCount{};
        if ((stream >> std::ws).peek() != '"' ||
            !(stream >> std::quoted(groove.name) >> groove.grid >> stepCount) ||
            stepCount == 0 || stepCount > maxSteps) return {};
        if (version >= 3) {
            Meter meter;
            if (!(stream >> meter.numerator >> meter.denominator)) return {};
            if (meter.numerator != 0 || meter.denominator != 0) groove.sourceMeter = meter;
        }
        if (version == 4) {
            int grooveKind{};
            if (!(stream >> grooveKind) || grooveKind < 0 || grooveKind > 2 ||
                (stream >> std::ws).peek() != '"' || !(stream >> std::quoted(groove.folder))) return {};
            groove.kind = static_cast<Kind>(grooveKind);
        }
        groove.steps.resize(stepCount);
        for (auto& step : groove.steps) {
            int flags{}, velocity{};
            Tick timing{}, duration{};
            if (!(stream >> flags >> timing >> velocity) || flags < 0 || flags > (version >= 2 ? 7 : 3) ||
                (!(flags & 1) && timing != 0) || (!(flags & 2) && velocity != 0)) return {};
            if (version >= 2 && (!(stream >> duration) || (!(flags & 4) && duration != 0))) return {};
            if (flags & 1) step.timing = timing;
            if (flags & 2) step.velocity = velocity;
            if (flags & 4) step.duration = duration;
        }
        if (!valid(groove)) return {};
        grooves.push_back(std::move(groove));
    }
    if ((stream >> std::ws).peek() != std::char_traits<char>::eof() || !valid(library)) return {};
    if (parsed) *parsed = true;
    return library;
}

// Vector API is retained for existing callers and legacy formats. Folder-only
// declarations require the Library API; infer occupied folders from typed grooves
// when encoding a standalone vector so each folder reference remains valid.
inline std::string encode(const std::vector<Groove>& grooves) {
    Library library{grooves, {}};
    for (const auto& groove : grooves) {
        if (!groove.folder.empty()) {
            const Folder entry{groove.kind, groove.folder};
            if (std::find(library.folders.begin(), library.folders.end(), entry) == library.folders.end())
                library.folders.push_back(entry);
        }
    }
    return encodeLibrary(library);
}
inline std::vector<Groove> decode(std::string_view text, bool* parsed = nullptr) {
    return decodeLibrary(text, parsed).grooves;
}

} // namespace ui::midi_groove
