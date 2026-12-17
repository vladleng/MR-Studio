#pragma once
#include <mrs/audio.hpp>
#include <mrs/direct_midi_router.hpp>
#include <mrs/smart_voicing.hpp>
#include <bitset>
#include <memory>
#include <string>
#include <vector>
namespace mrs::desktop {
struct MidiInputPort {std::string id,name;unsigned index{};bool operator==(const MidiInputPort&)const=default;};
struct MidiInputRoute {std::string port;std::size_t track{};int channel{-1};bool operator==(const MidiInputRoute&)const=default;};
struct ArrangerMidiInputRoute {
    std::size_t source{};
    std::array<std::optional<std::size_t>,4> destinations;
    audio::DirectMidiDistribution mode{};
    std::optional<audio::SmartVoicingSettings> melody{};
    bool operator==(const ArrangerMidiInputRoute&) const = default;
};
// Windows driver callbacks -> bounded port queues -> one non-RT bridge producer
// -> engine SPSC -> device-owned instrument processor. No graph pointers cross here.
class MidiInputs {
public:
    explicit MidiInputs(std::shared_ptr<audio::AudioEngine>);
    ~MidiInputs();
    static std::vector<MidiInputPort> ports();
    void routes(std::vector<MidiInputRoute>,std::uint64_t generation,std::optional<ArrangerMidiInputRoute> arranger={},
                std::shared_ptr<const audio::LiveVoicingTimeline> harmony={});
    std::string status(const std::string&) const;
    std::bitset<128> held_notes(const std::string& port, int channel) const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
bool decode_midi_short(std::uint32_t,processing::MidiEvent&) noexcept;
}
