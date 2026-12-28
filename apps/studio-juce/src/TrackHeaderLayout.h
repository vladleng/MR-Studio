#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <vector>
#include "TrackHeaderVisual.h"

namespace ui {

// UI-thread-only layout contract exported by MR Design Lab (schemaVersion=1).
// Never parsed in paint/resized, and never read from the audio callback.
// A rejected document leaves the accepted legacy Track Header intact.
class TrackHeaderLayout final {
public:
    enum class Type { audio, bus, folder, fx, folderBus, instrument };
    static constexpr std::array<Type, 6> types{Type::audio, Type::bus, Type::folder, Type::fx, Type::folderBus, Type::instrument};
    static constexpr std::array<const char*, 6> typeNames{"audio", "bus", "folder", "fx", "folder-bus", "instrument"};

    struct Element {
        juce::String id, kind, style, assetId;
        juce::Rectangle<int> bounds;
        bool visible{};
        std::optional<TrackHeaderFaderVisual> faderVisual;
    };
    struct Profile {
        int referenceHeight{};
        std::vector<Element> elements;
        const Element* find(const juce::String& id) const noexcept {
            for (const auto& element : elements)
                if (element.id == id) return &element;
            return nullptr;
        }
    };

    static std::optional<TrackHeaderLayout> parse(const juce::String& json, juce::String& error) {
        error.clear();
        const auto root = juce::JSON::parse(json);
        if (!root.isObject() || root.getProperty("schemaVersion", {}).toString() != "1"
            || root.getProperty("component", {}).toString() != "arrangement.trackHeader"
            || root.getProperty("assetLibrary", {}).toString() != "assets/ui/mr-uds/manifest.json"
            || root.getProperty("width", {}).toString() != "244") {
            error = "Unsupported MR Design Lab Track Header JSON v1";
            return std::nullopt;
        }
        const auto profiles = root.getProperty("profiles", {});
        if (!profiles.isObject()) { error = "Missing Track Header profiles"; return std::nullopt; }

        TrackHeaderLayout result;
        constexpr std::array<const char*, 3> names{"compact", "medium", "expanded"};
        constexpr std::array<int, 3> low{38, 84, 124}, high{83, 123, 358};
        const auto integer = [](const juce::var& object, const char* key) -> std::optional<int> {
            const auto v = object.getProperty(key, {});
            if (!v.isInt() && !v.isInt64()) return std::nullopt;
            const auto n = static_cast<juce::int64>(v);
            if (n < -10000 || n > 10000) return std::nullopt;
            return static_cast<int>(n);
        };
        const auto variants = root.getProperty("trackTypes", {});
        if (root.getDynamicObject()->hasProperty("trackTypes") && !variants.isObject()) {
            error = "Invalid Track Header trackTypes";
            return std::nullopt;
        }
        if (auto* object = variants.getDynamicObject()) {
            const auto& properties = object->getProperties();
            for (int i = 0; i < properties.size(); ++i) {
                const auto key = properties.getName(i).toString();
                if (std::none_of(typeNames.begin()+1, typeNames.end(),
                    [&](const char* name){ return key == name; })) {
                    error = "Unknown Track Header type: " + key;
                    return std::nullopt;
                }
            }
        }
        for (std::size_t type = 0; type < types.size(); ++type) {
            if (type != 0 && (!variants.isObject() || !variants.getDynamicObject()->hasProperty(typeNames[type]))) continue;
            const auto group = type == 0 ? profiles : variants.getProperty(typeNames[type], {});
            if (!group.isObject()) { error = "Invalid Track Header variant: " + juce::String(typeNames[type]); return std::nullopt; }
            result.present_[type] = true;
            const bool recordable = types[type] == Type::audio || types[type] == Type::instrument;
            const bool folder = types[type] == Type::folder || types[type] == Type::folderBus;
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto data = group.getProperty(names[i], {});
                const auto h = integer(data, "height");
                const auto list = data.getProperty("elements", {});
                const auto* arr = list.getArray();
                if (!h || *h < low[i] || *h > high[i] || arr == nullptr || arr->size() > 100) {
                    error = "Invalid profile height/elements: " + juce::String(names[i]);
                    return std::nullopt;
                }
                auto& profile = result.profiles_[type][i];
                profile.referenceHeight = *h;
                std::set<juce::String> ids;
                const juce::String prefix = juce::String(names[i]) + "-";
                for (const auto& node : *arr) {
                    if (!node.isObject()) { error = "Invalid layout element"; return std::nullopt; }
                    Element el;
                    el.id = node.getProperty("id", {}).toString();
                    el.kind = node.getProperty("kind", {}).toString();
                    el.style = node.getProperty("style", {}).toString();
                    el.assetId = node.getProperty("assetId", {}).toString();
                    const auto x = integer(node, "x"), y = integer(node, "y");
                    const auto w = integer(node, "w"), height = integer(node, "h");
                    const auto visible = node.getProperty("visible", {});
                    const int minimumWidth = el.id == prefix + "color" ? 6 : 8;
                    if (el.id.length() > 100 || !el.id.startsWith(prefix) || !ids.insert(el.id).second
                        || ! (el.kind == "button" || el.kind == "label" || el.kind == "fader"
                              || el.kind == "badge" || el.kind == "meter" || el.kind == "asset")
                        || !x || !y || !w || !height || *x < 0 || *y < 0 || *w < minimumWidth || *height < 8
                        || *x + *w > 244 || *y + *height > *h || !visible.isBool()
                        || el.assetId.length() > 150 || (el.kind == "fader" && el.style != "micro"
                            && el.style != "slide" && el.style != "precision")) {
                        error = "Invalid layout element: " + el.id;
                        return std::nullopt;
                    }
                    if (auto* object = node.getDynamicObject(); object && object->hasProperty("faderVisual")) {
                        if (el.id != prefix + "gain" || el.kind != "fader"
                            || !(el.faderVisual = TrackHeaderFaderVisual::parse(node.getProperty("faderVisual", {})))) {
                            error = "Invalid Track Header fader visual: " + el.id;
                            return std::nullopt;
                        }
                    }
                    el.bounds = {*x, *y, *w, *height};
                    el.visible = static_cast<bool>(visible);
                    profile.elements.push_back(std::move(el));
                }
                // Validate semantic roles per track type. Optional legacy visual roles
                // retain the previous native fallback, but an explicitly supplied variant
                // must describe its real controls and cannot rebind a decorative asset.
                const auto role = [&](const char* name, const char* kind, bool required) {
                    const auto* el = profile.find(prefix + name);
                    if ((!el && required) || (el && el->kind != kind)) {
                        error = "Missing or invalid " + juce::String(typeNames[type]) + " role: " + prefix + name;
                        return false;
                    }
                    return true;
                };
                if (!role("icon", "asset", types[type] != Type::instrument)
                    || !role("instrument-editor", "button", types[type] == Type::instrument)
                    || !role("name", "label", true) || !role("mute", "button", true)
                    || !role("solo", "button", true) || !role("gain", "fader", true)
                    || !role("record", "button", recordable) || !role("monitor", "button", recordable)
                    || !role("folder-toggle", "button", folder) || !role("folder-menu", "button", folder)
                    || !role("freeze", "button", false) || !role("frozen", "badge", false) || !role("automation", "button", false)
                    || !role("color", "button", false) || !role("gain-value", "label", false)
                    || !role("link-bus", "label", false) || !role("pan", "badge", i > 0)
                    || !role("meter", "meter", i > 0 && types[type] != Type::folder)
                    || !role("input", "badge", i > 0 && recordable)
                    || !role("output", "badge", i == 2 && types[type] != Type::folder))
                    return std::nullopt;
            }
        }
        return result;
    }

    static std::optional<TrackHeaderLayout> readFile(const juce::File& file, juce::String& error) {
        if (!file.existsAsFile() || file.getSize() <= 0 || file.getSize() > 1024 * 1024) {
            error = "Missing or oversized Track Header JSON: " + file.getFullPathName();
            return std::nullopt;
        }
        return parse(file.loadFileAsString(), error);
    }

    static int profileIndex(int height) noexcept { return height < 84 ? 0 : height < 124 ? 1 : 2; }
    bool hasVariant(Type type) const noexcept { return present_[static_cast<std::size_t>(type)]; }
    const Profile& profile(int height, Type type = Type::audio) const noexcept {
        const auto index = hasVariant(type) ? static_cast<std::size_t>(type) : 0u;
        return profiles_[index][static_cast<std::size_t>(profileIndex(height))];
    }
    const Element* find(int height, const char* role, Type type = Type::audio) const noexcept {
        constexpr std::array<const char*, 3> prefixes{"compact-", "medium-", "expanded-"};
        const auto index = static_cast<std::size_t>(profileIndex(height));
        return profile(height,type).find(juce::String(prefixes[index]) + role);
    }

    juce::Rectangle<int> rectangle(int height, int width, const Element& element, const char* role,
                                   Type type = Type::audio) const noexcept {
        const auto& reference = profile(height,type);
        auto x = element.bounds.getX();
        auto w = element.bounds.getWidth();
        auto y = element.bounds.getY();
        auto h = element.bounds.getHeight();
        const int difference = width - 244;
        const juce::String name(role);
        if (name == "mute" || name == "solo" || name == "record"
            || name == "monitor" || name == "pan" || name == "freeze"
            || name == "frozen" || name == "folder-menu"
            || ((name == "color" || name == "icon" || name == "instrument-editor" || name == "gain-value")
                && element.bounds.getX() >= 122)) x += difference;
        else if (name == "gain" || name == "meter" || name == "input" || name == "output") w += difference;

        // Keep the first row at native hit-target size. Fit the lower controls to
        // the current Strip height without overlapping its header. Exact at each
        // saved reference height, responsive between profile boundaries.
        if (name == "color") h += height - reference.referenceHeight;
        else if (y >= 25 && reference.referenceHeight > 24) {
            // Match groupGeometry's Math.round, including positive half pixels.
            const double scale = static_cast<double>(juce::jmax(1, height - 24)) / (reference.referenceHeight - 24);
            y = 24 + static_cast<int>(std::round((y - 24) * scale));
            h = juce::jmax(8, static_cast<int>(std::round(h * scale)));
        }
        const int minimumWidth = name == "color" ? 6 : 8;
        x = juce::jlimit(0, juce::jmax(0, width - minimumWidth), x);
        y = juce::jlimit(0, juce::jmax(0, height - 8), y);
        w = juce::jlimit(minimumWidth, juce::jmax(minimumWidth, width - x), w);
        h = juce::jlimit(8, juce::jmax(8, height - y), h);
        return {x, y, w, h};
    }

private:
    std::array<std::array<Profile, 3>, 6> profiles_{};
    std::array<bool, 6> present_{};
};
} // namespace ui
