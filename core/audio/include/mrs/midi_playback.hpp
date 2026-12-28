#pragma once
#include <mrs/processing.hpp>
namespace mrs::audio {
class MidiRecorder;
enum class NoteRole { music, latch, momentary };
struct PlaybackMidiNote {
    Sample start{},end{};
    std::uint8_t pitch{},velocity{100},channel{};
    bool smart_arranger_enabled{true}; // Originating clip; not part of emitted MIDI.
    NoteRole role{NoteRole::music};
    int lane{};
    Sample latch_until{max_sample}; // Exclusive clip edge, independent of the pulse duration.
    bool service{}; // identified raw keyswitch/FX: same MIDI scheduling, not musical content
    bool operator==(const PlaybackMidiNote&) const = default;
};
struct PlaybackMidiEvent {
    Sample sample{};processing::MidiEvent event;unsigned order{1};
    // A subsegment within one clip and tempo. No interpolation across clips.
    Sample end{};
    double from{},to{},bend{};
    bool smart_arranger_enabled{true}; // Routing metadata, not emitted MIDI.
    float control_x{};
    double curve_begin{},curve_width{}; // original tick interval after clipping/tempo split
    bool operator==(const PlaybackMidiEvent&) const = default;
};
std::vector<std::vector<PlaybackMidiEvent>> compile_midi_events(const Project&,std::span<const Id>);
std::vector<std::vector<PlaybackMidiNote>> compile_midi_clips(const Project&,std::span<const Id> tracks,
    std::span<const double> prelisten_ticks={},bool riff_adapt=true);
// Prepared off RT, mutated only by its channel's device scheduler.
// Equal channel/pitch overlaps are merged into one interval during preparation.
class MidiPlayback {
public:
    void prepare(std::vector<PlaybackMidiNote>,std::vector<PlaybackMidiEvent> = {});
    // Velocity-only edits retain scheduler geometry, cursors, and active keys.
    void swap_note_tables(MidiPlayback& prepared) noexcept {
        notes_.swap(prepared.notes_);
        events_.swap(prepared.events_);
        std::swap(has_momentary_,prepared.has_momentary_);
        std::swap(has_service_,prepared.has_service_);
        latches_.swap(prepared.latches_);
    }
    // Adopt prepared tables without losing already sounding keys.
    void swap_schedule(MidiPlayback& prepared, bool notes_changed, bool controls_changed) noexcept;
    // Query only actual scheduled events in the preview window. Prepared
    // note tree, controller lanes and latch groups avoid RT scans of clips.
    bool preview_conflict(Sample begin,Sample end) const noexcept;
    // Restore the last authored controller values after a temporary audition.
    bool restore_preview_controls(const MidiPlayback& preview,Sample position,std::uint32_t offset,processing::MidiBuffer&) noexcept;
    void invalidate() noexcept {expected_=-1;}
    void forget() noexcept {switch_count_=0;active_count_=0;expected_=-1;was_playing_=false;}
    // Preview termination releases its temporary controller state; ordinary timeline stop keeps continuous CC.
    bool render(Sample,std::uint32_t,bool,processing::MidiBuffer&,bool reset_preview_controls=false,bool preview_owns_controls=false,const MidiRecorder* write=nullptr,Sample capture_position=0,int channel_override=-1) noexcept;
private:
    struct Event {Sample sample{};processing::MidiEvent midi;};
    std::vector<PlaybackMidiNote> notes_;
    std::vector<Event> events_;
    std::vector<std::vector<PlaybackMidiNote>> latches_;
    bool has_momentary_{},has_service_{};
    struct SwitchState { Sample end{}; std::size_t cursor{}; std::uint8_t channel{},pitch{}; bool down{}; };
    std::array<SwitchState,max_articulation_lanes> switches_{};
    std::size_t switch_count_{};
    bool render_switches(Sample,std::uint32_t,bool,bool,processing::MidiBuffer&) noexcept;
    std::vector<PlaybackMidiEvent> controls_;
    std::vector<std::uint16_t> control_keys_;
    std::vector<std::vector<PlaybackMidiEvent>> control_lanes_;
    std::size_t control_cursor_{};
    std::vector<Sample> chase_ends_; // prepared interval tree, skips expired/future subtrees
    std::size_t chase_leaves_{1};
    std::array<std::uint16_t,128> active_{};
    std::size_t active_count_{},cursor_{};
    Sample expected_{-1};
    bool was_playing_{}, notes_changed_{}, controls_changed_{},controller_overridden_{};
    std::array<std::pair<std::uint16_t,processing::MidiEvent>,64> previous_controls_{};
    std::size_t previous_control_count_{};
    bool emit(processing::MidiEvent,processing::MidiBuffer&) noexcept;
};
}
