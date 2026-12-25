#pragma once

#include <mrs/processing.hpp>
#include <mrs/core.hpp>

namespace mrs::audio {
using mrs::DirectMidiDistribution;

struct DirectMidiEvent {
    std::size_t voice{};
    processing::MidiEvent midi;
    std::optional<RiffNoteHarmony> riff_source{};
    bool riff_service{};
};

// One instance per live source, owned by the MIDI bridge worker.
// Events with an identical timestamp share a chord frame.
class DirectMidiRouter {
public:
    explicit DirectMidiRouter(DirectMidiDistribution mode = DirectMidiDistribution::top_down) : mode_(mode) {}
    void input(processing::MidiEvent, std::uint64_t time_ns, std::vector<DirectMidiEvent>&);
    void flush(std::vector<DirectMidiEvent>&);
    void reset() noexcept;

private:
    static constexpr int pitch_count = 128;
    static constexpr std::size_t voice_count = 4;
    using Frame = std::array<int,voice_count>;
    DirectMidiDistribution mode_;
    std::array<std::uint8_t,pitch_count> held_{}, velocities_{};
    std::array<bool,pitch_count> ignored_{}, retrigger_{};
    std::array<std::vector<int>,voice_count> stacks_;
    Frame frame_{-1,-1,-1,-1};
    std::optional<std::uint64_t> gesture_, pending_;
    std::size_t distinct_{};
    bool sustain_{}, reframe_{};

    Frame distribution() const;
    bool owns(std::size_t voice, int pitch) const;
    void note(std::size_t voice, int pitch, bool on, std::vector<DirectMidiEvent>&) const;
    void push(std::size_t voice, int pitch, std::vector<DirectMidiEvent>&);
    void remove(std::size_t voice, int pitch, std::vector<DirectMidiEvent>&);
    void reconcile(std::vector<DirectMidiEvent>&);
};
}
