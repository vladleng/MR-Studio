#pragma once

#include <mrs/midi_playback.hpp>
#include <mrs/direct_midi_router.hpp>

namespace mrs::audio {

using mrs::SmartVoicingKey;
using mrs::SmartVoicingSettings;
using mrs::SmartVoicingTension;
using mrs::SmartVoicingType;

enum class BassRole { plain, core, extension, alteration };
struct BassDegree {
    int pitch{-1};
    BassRole role{BassRole::plain};
    const char* label{""};
};
BassDegree bass_degree(const std::optional<ChordHarmony>&, int pitch,
                       const std::optional<SmartVoicingKey>& key = {}, int minimum_pitch = -1,
                       bool chromatic = true, int tessitura = -1, bool root_chromatic = false) noexcept;

struct SmartVoicingPreset {
    SmartArrangerInput input{SmartArrangerInput::track};
    SmartVoicingSettings settings;
    DirectMidiDistribution distribution{DirectMidiDistribution::top_down};
    bool operator==(const SmartVoicingPreset&) const = default;
};
std::string encode_smart_voicing_preset(const SmartVoicingPreset&);
SmartVoicingPreset decode_smart_voicing_preset(std::string_view);
bool is_arranger_keyswitch(SmartArrangerInput, int pitch) noexcept;
int arranger_voicing_key(SmartVoicingType) noexcept;
bool apply_arranger_keyswitch(SmartArranger&, int pitch);

// Common attack-time chord lookup. Never shift a MIDI timestamp.
Tick prelisten_start(const Chord&,const Chord&,double advance_ticks);
std::optional<ChordHarmony> prelisten_harmony(const Project&,Tick,double advance_ticks);

// Immutable sample-domain view, prepared from the Studio project on the control thread.
class LiveVoicingTimeline {
public:
    struct Harmony {
        std::optional<ChordHarmony> chord,next;
        std::optional<SmartVoicingKey> key{}; // actual project key at the harmonic position
        bool operator==(const Harmony&) const = default;
    };
    explicit LiveVoicingTimeline(const Project&,double advance_ticks=0.);
    Harmony at(Sample position) const;
    std::uint32_t sample_rate() const noexcept {return sample_rate_;}
private:
    struct Point {Sample sample{};Harmony harmony;};
    std::vector<Point> points_;
    std::uint32_t sample_rate_{};
};

// Shared harmonic lookup for audition, prepared playback and MIDI input.
LiveVoicingTimeline::Harmony arranger_harmony_at(const Project&,Tick,double advance_ticks=0.);
BassDegree bass_context_degree(const LiveVoicingTimeline::Harmony&,int pitch,
                               const std::optional<SmartVoicingKey>& key = {},int minimum_pitch=-1,
                               bool chromatic=true,int tessitura=-1,bool root_chromatic=false) noexcept;

// Source harmony uses the same authored chord and functional context as Bass.
std::vector<SourceChordMarker> capture_riff_source_chords(const Project&,const MidiClip&,
    double advance_ticks=0.,const std::optional<SmartVoicingKey>& key_override={});
// Control-thread projection; notes contain the baseline or harmonically adapted pitches.
void apply_riff_tessitura(const Project&,const Clip&,std::vector<MidiNote>& notes,double advance_ticks=0.,bool capture_ranks=false);
std::vector<MidiNote> adapt_riff_notes(const Project&,const Clip&,double advance_ticks=0.,bool capture_ranks=false);
// Capture current relative ranks without changing source pitches or other metadata.
void lock_riff_tessitura_ranks(const Project&,const Clip&,std::vector<MidiNote>& notes,double advance_ticks=0.);
// State belongs to the existing non-RT MIDI bridge.
class LiveMelodyVoicing {
public:
    explicit LiveMelodyVoicing(const SmartVoicingSettings&);
    ~LiveMelodyVoicing();
    void reset() noexcept;
    void release(std::vector<DirectMidiEvent>&);
    void set_settings(const SmartVoicingSettings&, std::vector<DirectMidiEvent>&);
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
using ArrangerDestinations = std::array<std::vector<std::size_t>, 4>;
const SmartArranger* bass_arranger(const Project&,const Id& track);
// Fold only out-of-range musical pitches by octave, without relabeling keyswitches.
int bass_range_pitch(int pitch,int minimum_pitch,const std::bitset<128>& reserved={}) noexcept;
void enforce_bass_range(const Project&,const Clip&,std::vector<MidiNote>&);

bool arranger_replaces_track_midi(const Project&, const Track&);
ArrangerDestinations arranger_destinations(const Project&, std::span<const Id>, const SmartArranger&);
void apply_project_arrangers(const Project&, std::span<const Id>,
                            std::vector<std::vector<PlaybackMidiNote>>&,
                            std::vector<std::vector<PlaybackMidiEvent>>&,
                            std::span<const double> prelisten_ticks={});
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
