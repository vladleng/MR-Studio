#pragma once
#include <mrs/core.hpp>
#include <cmath>
#include <algorithm>
#include <map>
#include <stop_token>
#include <mutex>

namespace mrs::pitch {
struct Analysis;
inline bool affects_audio(const PitchNoteEdit& edit) noexcept {
    return std::abs(edit.pitch_shift())>1.0e-9||edit.drift_correction>0.0||edit.contour!=PitchContour{}||!edit.drawn_curve.empty();
}
inline bool segment_override_affects_audio(const PitchSegmentOverride& n) noexcept {
    using P=PitchSegmentParameter;
    switch(n.parameter){
        case P::restore:return false; // only suppresses inherited edits
        case P::modulation:return n.value!=1.0;
        case P::draw:return !n.curve.empty();
        case P::transition:return n.value!=0.0;
        default:return n.value!=0.0;
    }
}
inline bool has_audio_edits(const PitchInstance& instance) noexcept {
    return !instance.bypass&&(!instance.tone.empty()||!instance.timing.empty()||!instance.segment_shifts.empty()||
        std::any_of(instance.edits.begin(),instance.edits.end(),affects_audio)||
        std::any_of(instance.segment_overrides.begin(),instance.segment_overrides.end(),segment_override_affects_audio));
}
// Immutable runtime analysis; never mutated by a clip edit. Caller provides
// content and recipe digests (including model, preprocessing and parameters).
struct AnalysisNote {
    Sample begin{}, end{};
    double midi_pitch{};
    bool operator==(const AnalysisNote&) const = default;
};
enum class TimingEdge { begin, end, attack };
struct TimingBoundary {
    std::size_t note{};
    TimingEdge edge{};
};
struct TimingMove {
    Sample delta{};
    std::vector<PitchSegment> segments;
};
// Plan a single gesture in source coordinates. A shared edge moves once,
// even when both adjoining notes are selected. Apply project snap to the
// requested delta before planning, so hard bounds take precedence.
TimingMove plan_timing_move(const std::vector<PitchSegment>& notes,
                            const std::vector<TimingBoundary>& selection,
                            Sample clip_begin, Sample clip_end, Sample requested_delta);
Sample timing_output_sample(const std::vector<PitchTimingAnchor>&, Sample source);
Sample timing_source_sample(const std::vector<PitchTimingAnchor>&, Sample output);
std::optional<Sample> timing_vowel_attack(const Analysis&, const PitchSegment&);
struct NoteTimingPreview {
    Sample delta{};
    std::vector<PitchTimingAnchor> anchors;
};
NoteTimingPreview preview_note_timing(const Clip&,const Analysis&,
                                      const std::vector<TimingBoundary>&,Sample requested_delta, bool share_lead_in=false);
struct PitchFrame {
    Sample source_sample{};
    float hz{}, confidence{};
    bool operator==(const PitchFrame&) const = default;
};
struct Analysis {
    PitchAnalysisKey key;
    std::vector<AnalysisNote> notes;
    std::vector<PitchFrame> frames;
    bool operator==(const Analysis&) const = default;
};
// One control-owned cache per project, worker-safe; never called from audio RT.
// No mutable ownership escapes the cache; erasure cannot invalidate a reader.
class AnalysisCache {
public:
    std::shared_ptr<const Analysis> publish(Analysis);
    std::shared_ptr<const Analysis> find(const PitchAnalysisKey&) const;
    void clear();
    // Permanently retires this project cache. Workers retaining the cache may
    // finish safely, but cannot publish results into a closed project session.
    void close();
    bool closed() const;
private:
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<const Analysis>> entries_;
    bool closed_{};
};
// The projection owns its project snapshot, not another editable copy.
// All analyzed clips are visible; only the active track is editable in stage 2.
struct InstanceView {
    Id clip, track;
    Sample start{}, length{};
    double source_begin{}, source_end{}, time_ratio{1};
    bool editable{};
};
// Read-only MIDI guide projected on the same project timeline as the vocal
// clips. Ticks are authoritative; samples follow the current tempo map.
struct MidiReferenceNote {
    Id clip,track,note;
    Tick begin_tick{},end_tick{};
    Sample begin_sample{},end_sample{};
    int pitch{};
};
class Session {
public:
    // Session and its project projection are owned/updated by the application
    // control thread. The cache is independently safe for worker access.
    explicit Session(std::shared_ptr<const Project> project);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    void update(std::shared_ptr<const Project> project);
    void close();
    bool closed() const noexcept { return closed_; }
    const Id& project_id() const noexcept { return project_id_; }
    std::vector<InstanceView> instances(const Id& active_track) const;
    // Stage 5: only explicitly allowed clip IDs are writable. The remaining
    // projections are reference-only even when sharing the active track.
    std::vector<InstanceView> instances_for_edit(const std::vector<Id>& editable_clips) const;
    // Select either a MIDI clip ID or an entire MIDI/instrument track ID.
    // No notes or edits are written to the project or analysis cache.
    std::vector<MidiReferenceNote> midi_reference(const Id& source,bool entire_track) const;
    // Aliasing ownership keeps the immutable project snapshot alive across updates.
    std::shared_ptr<const Clip> find(const Id&) const noexcept;
    std::shared_ptr<AnalysisCache> cache() const noexcept { return cache_; }
    std::stop_token stop_token() const noexcept { return cancellation_.get_token(); }
    // The caller must first verify the source file against the stored key.
    // Use the desktop source-identity guard before exposing a cached result.
    std::shared_ptr<const Analysis> find_analysis(const PitchAnalysisKey&) const;
private:
    Id project_id_;
    std::shared_ptr<const Project> project_;
    std::shared_ptr<AnalysisCache> cache_{std::make_shared<AnalysisCache>()};
    std::stop_source cancellation_;
    bool closed_{};
};
// Atomically replace one clip's instance via the existing project store.
// Exact baseline prevents a stale worker/gesture overwriting newer edits.
class SetInstance final : public ICommand {
public:
    SetInstance(Clip expected,std::optional<PitchInstance> next):expected_(std::move(expected)),next_(std::move(next)){}
    std::string_view name() const override {return "MR Pitch edit";}
    void apply(Project&) const override;
private:
    Clip expected_;
    std::optional<PitchInstance> next_;
};
class MoveNoteTiming final : public ICommand {
public:
    MoveNoteTiming(Clip expected, std::shared_ptr<const Analysis> analysis,
                   std::vector<TimingBoundary> selection, Sample delta, bool share_lead_in=false)
        : expected_(std::move(expected)), analysis_(std::move(analysis)),
          selection_(std::move(selection)), delta_(delta), share_lead_in_(share_lead_in) {}
    std::string_view name() const override { return "MR Pitch timing"; }
    void apply(Project&) const override;
private:
    Clip expected_;
    std::shared_ptr<const Analysis> analysis_;
    std::vector<TimingBoundary> selection_;
    Sample delta_{};
    bool share_lead_in_{};
};
// A gesture captures the exact clip baseline and immutable, source-verified
// analysis. The UI supplies only explicitly editable notes (never reference
// notes). Indices are local to this captured analysis, not global clip IDs.
struct NoteSelection {
    Clip expected;
    std::shared_ptr<const Analysis> analysis;
    std::vector<std::size_t> notes;
    std::map<std::size_t,int> center_targets{}; // Resolved guide pitches for the captured notes.
    std::map<std::size_t,PitchCurve> drawn_curves{}; // Replacement contours for captured notes.
    bool effective_segment_indices{}; // Explicit opt-in; legacy UI indices refer to analysis notes.
};
// Source coordinates only; never mutate the immutable analysis or DSP edits.
std::vector<PitchSegment> effective_segments(const Analysis&,const PitchInstance&);
// A cut splits the addressed note; absent cut merges with the next note in
// this clip. The captured clip and source-verified analysis guard stale gestures.
class ResegmentNote final : public ICommand {
public:
    ResegmentNote(Clip expected,std::shared_ptr<const Analysis> analysis,
                  std::size_t index,std::optional<Sample> cut)
        :expected_(std::move(expected)),analysis_(std::move(analysis)),index_(index),cut_(cut){}
    std::string_view name() const override {return cut_?"MR Pitch split note":"MR Pitch merge notes";}
    void apply(Project&) const override;
private:
    Clip expected_;
    std::shared_ptr<const Analysis> analysis_;
    std::size_t index_{};
    std::optional<Sample> cut_;
};
struct NoteAddress {
    Id clip;
    std::size_t index{};
    bool operator==(const NoteAddress&) const = default;
};
struct PhraseEdges {
    std::optional<NoteAddress> left,right;
};
PhraseEdges phrase_edges(const std::vector<NoteSelection>& selection);
enum class TargetMode { chromatic, scale, midi_reference };
struct PitchCorrection {
    std::optional<double> center, drift; // Strengths in [0, 1]; absent retains the prior setting.
    TargetMode mode{TargetMode::chromatic};
    std::optional<double> modulation{},left_slope{},right_slope{};
    // Zero restores only the supplied control. Nullopt preserves its value.
    std::optional<double> formant{},level_db{},balance{};
    bool restore_timing{},restore_all{};
};
double chromatic_center_offset(double original_pitch,double manual_shift,double strength) noexcept;
double guided_center_offset(double original_pitch,double manual_shift,double strength,int target) noexcept;
std::optional<int> nearest_scale_pitch(double pitch,int root,std::uint16_t intervals) noexcept;
// A common relative shift preserves intervals; nullopt restores only the
// selected notes' original pitch. Execute once through ProjectStore for one
// Undo/Redo step, including when selections span independent clips/tracks.
class EditSelectedNotes final : public ICommand {
public:
    EditSelectedNotes(std::vector<NoteSelection> selection,std::optional<double> relative_semitones,
                      std::optional<PitchCorrection> correction={})
        :selection_(std::move(selection)),relative_semitones_(relative_semitones),correction_(correction){}
    std::string_view name() const override {
        if(correction_)return "MR Pitch Correct Pitch";
        return relative_semitones_?"MR Pitch group shift":"MR Pitch restore selected notes";
    }
    void apply(Project&) const override;
private:
    std::vector<NoteSelection> selection_;
    std::optional<double> relative_semitones_;
    std::optional<PitchCorrection> correction_;
};
} // namespace mrs::pitch
