#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <optional>

namespace ui {
// Optional resolved horizontal gain skin. Native Handle retains the value,
// gestures, hit target, mapping and automation; the skin changes paint only.
struct TrackHeaderFaderVisual final {
    juce::String preset;
    int trackHeight{}, fillHeight{}, thumbWidth{}, thumbHeight{}, radius{};
    juce::Colour trackColour, fillColour, thumbColour, scaleColour;
    bool scaleVisible{};

    static std::optional<TrackHeaderFaderVisual> parse(const juce::var& node) {
        if (!node.isObject()) return std::nullopt;
        TrackHeaderFaderVisual v;
        v.preset = node.getProperty("preset", {}).toString();
        if (v.preset != "micro" && v.preset != "slide" && v.preset != "precision") return std::nullopt;
        const auto readInt = [&](const char* key, int lo, int hi, int& out) {
            const auto value = node.getProperty(key, {});
            if (!value.isInt() && !value.isInt64()) return false;
            const auto n = static_cast<juce::int64>(value);
            if (n < lo || n > hi) return false;
            out = static_cast<int>(n);
            return true;
        };
        const auto readColour = [&](const char* key, juce::Colour& out) {
            const auto value = node.getProperty(key, {});
            const auto s = value.toString();
            if (!value.isString() || s.length() != 7 || !s.startsWithChar('#')
                || !s.substring(1).containsOnly("0123456789abcdefABCDEF")) return false;
            out = juce::Colour::fromString(juce::String("ff") + s.substring(1));
            return true;
        };
        if (!readInt("trackHeight", 1, 12, v.trackHeight)
            || !readInt("fillHeight", 1, 12, v.fillHeight)
            || !readInt("thumbWidth", 1, 18, v.thumbWidth)
            || !readInt("thumbHeight", 1, 28, v.thumbHeight)
            || !readInt("radius", 0, 8, v.radius)
            || !readColour("trackColor", v.trackColour)
            || !readColour("fillColor", v.fillColour)
            || !readColour("thumbColor", v.thumbColour)
            || !readColour("scaleColor", v.scaleColour)
            || !node.getProperty("scaleVisible", {}).isBool()) return std::nullopt;
        v.scaleVisible = static_cast<bool>(node.getProperty("scaleVisible", {}));
        return v;
    }
};
} // namespace ui
