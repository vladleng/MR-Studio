#pragma once
#include <mrs/processing.hpp>
#include <mrs/midi_controller_write.hpp>
#include <atomic>
#include <bitset>
namespace mrs::audio {
std::uint64_t midi_clock_ns() noexcept;
// Maps input arrival time to the current transport anchor, never before take start.
Sample midi_record_sample(Sample head,Sample start,std::uint64_t now,std::uint64_t stamp,std::uint32_t rate) noexcept;
class MidiRecorder {
public:
    static constexpr std::size_t capacity=65536;
    static constexpr std::size_t max_take_notes=4096;
    static constexpr std::size_t default_take_events=8144;
    static constexpr std::size_t max_take_events=8176;
    static constexpr std::size_t max_controller_keys=64;
    struct Entry {Sample sample{};processing::MidiEvent event;bool cut{};std::optional<RiffNoteHarmony> riff_source{};bool riff_service{};};
    explicit MidiRecorder(Sample start,std::size_t note_limit=max_take_notes,std::size_t event_limit=default_take_events,std::vector<std::uint16_t> existing_keys={},
                          std::optional<LoopRange> loop={},std::optional<MidiControllerWriteSpec> controller={});
    void capture(Sample,processing::MidiEvent,const std::optional<RiffNoteHarmony>& source={},bool service=false) noexcept;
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
    const std::optional<MidiControllerWriteSpec>& controller_write()const noexcept{return controller_;}
    bool controller_active(Sample absolute)const noexcept;
    bool owns_controller(processing::MidiEvent event,Sample absolute,int channel_override=-1)const noexcept;
    processing::MidiEvent controller_value(int channel_override=-1)const noexcept;
    std::vector<MidiControllerPunch> controller_punches(const Timeline&,bool preview=false)const;
    // Message-thread copy of the immutable published prefix; never reads live counters.
    MidiClip preview(const Timeline&) const;
private:
    MidiClip materialize(const Timeline&,std::size_t,Sample) const;
    std::atomic<std::size_t> published_{};
    Sample start_{};
    std::optional<LoopRange> loop_;
    std::optional<MidiControllerWriteSpec> controller_;
    Sample controller_first_{-1},controller_last_{-1};
    processing::MidiEvent controller_held_{};
    Sample controller_timeline(Sample)const noexcept;
    std::atomic<Sample> end_{};
    std::vector<Entry> entries_;
    std::size_t count_{},note_count_{},event_count_{},key_count_{};
    std::array<std::uint16_t,max_controller_keys> keys_{};
    std::array<bool,2048> held_{};std::size_t held_count_{},note_limit_{max_take_notes},event_limit_{default_take_events};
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
