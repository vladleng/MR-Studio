#pragma once

#include <mrs/midi_playback.hpp>
#include <mrs/direct_midi_router.hpp>

namespace mrs::audio {

enum class SmartVoicingType {
    closed, drop2, unison, octaves, doubling, drop3, drop24, spread, quartal, ust, cluster
};
enum class SmartVoicingTension { clean = 1, color, rich };

struct SmartVoicingKey {
    int root{};
    std::uint16_t intervals{}; // bit n denotes a pitch class relative to the tonic
    bool operator==(const SmartVoicingKey&) const = default;
};
struct SmartVoicingSettings {
    SmartVoicingType type{SmartVoicingType::closed};
    SmartVoicingTension tension{SmartVoicingTension::clean};
    std::optional<SmartVoicingKey> key{};
    bool operator==(const SmartVoicingSettings&) const = default;
};

// Immutable sample-domain view, prepared from the Studio project on the control thread.
class LiveVoicingTimeline {
public:
    struct Harmony {
        std::optional<ChordHarmony> chord,next;
        bool operator==(const Harmony&) const = default;
    };
    explicit LiveVoicingTimeline(const Project&);
    Harmony at(Sample position) const;
private:
    struct Point {Sample sample{};Harmony harmony;};
    std::vector<Point> points_;
};

// State belongs to the existing non-RT MIDI bridge.
class LiveMelodyVoicing {
public:
    explicit LiveMelodyVoicing(const SmartVoicingSettings&);
    ~LiveMelodyVoicing();
    void reset() noexcept;
    void input(processing::MidiEvent, const LiveVoicingTimeline::Harmony&, std::vector<DirectMidiEvent>&);
    // Consecutive note messages with one input timestamp. Note-on wins over
    // note-off at the same timestamp, as in Harma Waves.
    void notes(std::span<const processing::MidiEvent>, const LiveVoicingTimeline::Harmony&,
               std::vector<DirectMidiEvent>&);
    void refresh(const LiveVoicingTimeline::Harmony&, std::vector<DirectMidiEvent>&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
using SmartVoicingParts = std::array<std::vector<PlaybackMidiNote>, 4>;
struct SmartVoicingRoute {
    Id source;
    std::array<std::optional<Id>, 3> harmony_tracks;
    SmartVoicingSettings settings;
    bool whole_track{}; // source is a track ID when enabled
};

// Control thread. Prepare independent playback lanes from one project MIDI clip.
// The caller assigns each lane to a destination and prepares its MidiPlayback.
SmartVoicingParts compile_smart_voicing(const Project&, const Id& source,
                                        const SmartVoicingSettings& = {});
// Adds V2–V4 to the normal mixer schedule. V1 is owned by the source clip.
void append_smart_voicing(const Project&, std::span<const Id> mixer_tracks,
                          const SmartVoicingRoute&, std::vector<std::vector<PlaybackMidiNote>>&);
}
