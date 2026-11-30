#pragma once
#include <mrs/processing.hpp>
#include <atomic>
#include <bitset>
namespace mrs::audio {
std::uint64_t midi_clock_ns() noexcept;
// Maps input arrival time to the current transport anchor, never before take start.
Sample midi_record_sample(Sample head,Sample start,std::uint64_t now,std::uint64_t stamp,std::uint32_t rate) noexcept;
class MidiRecorder {
public:
    static constexpr std::size_t capacity=65536;
    struct Entry {Sample sample{};processing::MidiEvent event;bool cut{};};
    explicit MidiRecorder(Sample start,std::size_t note_limit=4096,std::size_t event_limit=8144,std::vector<std::uint16_t> existing_keys={},
                          std::optional<LoopRange> loop={});
    void capture(Sample,processing::MidiEvent) noexcept;
    void cut(Sample sample) noexcept;
    bool replay(Sample position,std::uint32_t frames,bool wrap,processing::MidiBuffer&) noexcept;
    void advance(Sample end) noexcept {end_.store(end);}
    void fail() noexcept {fault_=true;}
    bool fault() const noexcept {return fault_.load();}
    Sample start() const noexcept {return start_;}
    std::optional<LoopRange> loop() const noexcept {return loop_;}
    Sample end() const noexcept {return end_.load();}
    // Callback must be stopped and joined before finish reads entries.
    MidiClip finish(const Timeline&) const;
    // Message-thread copy of the immutable published prefix; never reads live counters.
    MidiClip preview(const Timeline&) const;
private:
    MidiClip materialize(const Timeline&,std::size_t,Sample) const;
    std::atomic<std::size_t> published_{};
    Sample start_{};
    std::optional<LoopRange> loop_;
    std::atomic<Sample> end_{};
    std::vector<Entry> entries_;
    std::size_t count_{},note_count_{},event_count_{},key_count_{};
    std::array<std::uint16_t,64> keys_{};
    std::array<bool,2048> held_{};std::size_t held_count_{},note_limit_{4096},event_limit_{8144};
    struct ReplayEvent {
        Sample next{};
        std::size_t order{};
        processing::MidiEvent event;
        bool operator<(const ReplayEvent& other) const noexcept {
            return next>other.next || (next==other.next && order>other.order);
        }
    };
    void schedule_replay(Sample,processing::MidiEvent) noexcept;
    std::vector<ReplayEvent> replay_;
    std::array<Sample,2048> replay_note_origin_{};
    std::bitset<2048> replay_held_;
    std::bitset<16> replay_sustain_;
    std::atomic<bool> fault_{};
};
}
