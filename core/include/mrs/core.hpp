#pragma once
#include <mrs/stretch.hpp>
#include <mrs/shared_bytes.hpp>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace mrs {
using Sample = std::int64_t;
using Tick = std::int64_t;
inline constexpr Tick ppq = 960;
inline constexpr std::size_t max_project_midi_notes = 32768;
inline constexpr Tick max_tick = 1'000'000'000'000;
inline constexpr Sample max_sample = 4'503'599'627'370'496;
inline constexpr std::uint32_t schema_version = 79;
struct Id {
    std::string value;
    bool operator==(const Id&) const = default;
};
// Generation is off the realtime thread; saved/imported IDs are preserved.
Id new_id();
struct MusicalPosition {
    std::int64_t bar{1};
    int beat{1}; // denominator-note beat, one-based
    Tick tick{}; // ticks within this beat
    bool operator==(const MusicalPosition&) const = default;
};
struct TempoPoint {
    Tick tick{};
    double bpm{120.0};
    bool operator==(const TempoPoint&) const = default;
};
struct MeterPoint {
    std::int64_t bar{1}; // changes at bar boundaries
    int numerator{4};
    int denominator{4};
    bool operator==(const MeterPoint&) const = default;
};
struct TimeMap {
    std::vector<TempoPoint> tempos{{}};
    std::vector<MeterPoint> meters{{}};
    void validate() const;
    bool operator==(const TimeMap&) const = default;
};
enum class TrackKind { audio, midi, bus, instrument };
enum class MarkerKind { generic, cue, warning, lyric, action, navigation };
struct Folder {
    Id id;
    std::string name;
    std::optional<Id> parent{};
    std::optional<Id> bus{};
    bool collapsed{};
    bool operator==(const Folder&) const = default;
};
enum class InsertKind { gain, highpass, lowpass, eq, channel_eq, vst3, cab_ir, reverb, cab_collection, rig, mr_strip };
struct ReverbReference {
    std::string relative, absolute, digest;
    std::uint64_t bytes{};
    bool operator==(const ReverbReference&) const = default;
};
struct ReverbState {
    float pre_delay{}, tone{}, mix{.25f};
    bool gate_enabled{};
    float gate_threshold{-90.f};
    std::string name;
    ReverbReference first, second;
    std::uint32_t sample_rate{}, channels{}, quad_map{};
    std::uint64_t frames{};
    void validate() const;
    bool operator==(const ReverbState&) const = default;
};
struct CabIr {
    std::string name;
    std::uint32_t sample_rate{48000}, channels{1};
    std::vector<float> samples; // embedded original, mono or independent L/R kernels
    float mix{1}, low_cut{20}, high_cut{20000};
    bool invert{};
    void validate() const;
    bool operator==(const CabIr&) const = default;
};
struct EqBand {
    float frequency{1000}, gain{}, q{0.70710678f};
    bool enabled{true};
    bool operator==(const EqBand&) const = default;
};
struct InsertParameter {
    std::uint32_t id{}; float value{};
    bool operator==(const InsertParameter&) const = default;
};
struct RigModule {
    Id id;
    std::string type_id;
    std::uint32_t version{1};
    bool bypass{};
    std::vector<InsertParameter> parameters;
    std::string opaque_state; // Unsupported modules remain recoverable, never substituted.
    bool operator==(const RigModule&) const = default;
};
struct RigParameterDescriptor {
    std::uint32_t id;
    std::string_view name, unit;
    float minimum, maximum, initial;
};
struct ModuleDescriptor {
    std::string_view type_id, name;
    std::uint32_t version{1};
    bool pre{true}, post{true};
    std::uint32_t latency{};
    std::uint32_t channel_layouts{3}; // mono | stereo
    bool realtime_safe{true};
    std::span<const RigParameterDescriptor> parameters;
};
inline constexpr std::array<RigParameterDescriptor,1> rig_gain_parameters{{{0,"Gain","linear",0,4,1}}};
inline constexpr std::array<RigParameterDescriptor,2> rig_filter_parameters{{{0,"Frequency","Hz",20,20000,1000},{1,"Q","",.1f,10,.70710678f}}};
inline constexpr std::array<RigParameterDescriptor,3> rig_eq_parameters{{{0,"Frequency","Hz",20,20000,1000},{1,"Q","",.1f,10,.70710678f},{2,"Gain","dB",-24,24,0}}};
inline constexpr std::array<RigParameterDescriptor,5> rig_compressor_parameters{{
    {0,"Threshold","dB",-60,0,-18},{1,"Ratio",":1",1,20,4},{2,"Attack","ms",.1f,100,10},
    {3,"Release","ms",10,1000,100},{4,"Output","dB",-24,24,0}
}};
inline constexpr std::array<RigParameterDescriptor,3> rig_drive_parameters{{
    {0,"Gain","dB",0,36,6},{1,"Tone","Hz",200,12000,6000},{2,"Level","dB",-24,12,0}
}};
// Private numeric host transport, never a public automation or preset identity.
inline constexpr std::size_t rig_slot_fields=7; // type, bypass, five descriptor parameters
inline constexpr std::array<ModuleDescriptor,6> rig_modules{{
    {"mrs.gain","Gain",1,true,true,0,3,true,rig_gain_parameters},
    {"mrs.highpass","High pass",1,true,true,0,3,true,rig_filter_parameters},
    {"mrs.lowpass","Low pass",1,true,true,0,3,true,rig_filter_parameters},
    {"mrs.eq","Bell EQ",1,true,true,0,3,true,rig_eq_parameters},
    {"mrs.compressor","Compressor",1,true,true,0,3,true,rig_compressor_parameters},
    {"mrs.drive","Drive",1,true,true,0,3,true,rig_drive_parameters}
}};
inline constexpr std::size_t rig_lane_capacity=8;
const ModuleDescriptor* rig_module_descriptor(const RigModule&) noexcept;
RigModule make_rig_module(std::string_view type);
struct RigState {
    std::uint32_t version{2};
    float input_gain{1}, output_gain{1};
    std::string name, artwork, artwork_rights;
    std::vector<RigModule> pre_fx, post_fx;
    void validate() const;
    bool operator==(const RigState&) const = default;
};
struct NativeInsert {
    Id id;
    InsertKind kind{InsertKind::gain};
    float gain{1}, frequency{1000}, q{0.70710678f}; // gain: linear trim or EQ dB
    bool bypass{};
    // HP, three bell bands, LP. Filters initially off, bell bands flat.
    std::array<EqBand,5> bands{{{40,0,0.70710678f,false},{150,0,0.70710678f,true},{1000,0,0.70710678f,true},{6000,0,0.70710678f,true},{16000,0,0.70710678f,false}}};
    std::string plugin_path, class_id, plugin_name;
    SharedBytes component_state, controller_state;
    std::vector<InsertParameter> parameters;
    CabIr ir;
    ReverbState reverb; // External identity only; global library root belongs to preferences.
    std::string cab_collection_id, cab_variant_id;
    std::map<std::string,std::string> cab_metadata; // Selected external IR role/capture; survives absent catalog.
    std::string preset_name; // Last MR preset saved/loaded; library label, not a file dependency.
    RigState rig;
    // Legacy bypass=true keeps latency. Full bypass also removes this slot from PDC.
    bool full_bypass{};
    void toggle_bypass(bool ctrl) {
        const bool enable = bypass && (ctrl != full_bypass);
        bypass = !enable;
        full_bypass = bypass && !ctrl;
    }
    void validate() const;
    bool operator==(const NativeInsert&) const = default;
};
inline bool wav_core(InsertKind kind){return kind==InsertKind::cab_collection||kind==InsertKind::rig;}
void validate_cab_metadata(const std::map<std::string,std::string>&);
inline constexpr std::uint32_t drum_map_schema_version = 1;
struct DrumMapArticulation {
    Id id;
    std::string name;
    std::optional<int> note; // default MIDI note 0..127; absent = Unmapped
    std::optional<int> channel; // zero-based 0..15; absent = any channel
    std::vector<std::string> aliases; // alternative names for the same articulation
    std::vector<int> alternate_notes{}; // same channel as the default note
    bool operator==(const DrumMapArticulation&) const = default;
};
struct DrumMapInstrument {
    Id id;
    std::string name;
    std::vector<DrumMapArticulation> articulations;
    std::optional<std::uint32_t> color{}; // optional override of the enclosing group color
    bool operator==(const DrumMapInstrument&) const = default;
};
struct DrumMapCategory {
    Id id;
    std::string name;
    std::vector<DrumMapInstrument> instruments;
    std::optional<std::uint32_t> color{}; // optional RGB for the group and its notes
    bool operator==(const DrumMapCategory&) const = default;
};
struct DrumMapProfile {
    Id id;
    std::string name, description, vendor, plugin, library, kit, technique;
    std::vector<DrumMapCategory> categories;
    std::uint32_t version{drum_map_schema_version};
    void validate() const;
    bool operator==(const DrumMapProfile&) const = default;
};
struct DrumMapBinding {
    DrumMapProfile snapshot; // snapshot.id is the stable catalog reference, independent of file location
    std::vector<Id> collapsed; // category/instrument IDs; view state, never part of the MIDI clip
    void validate() const;
    bool operator==(const DrumMapBinding&) const = default;
};
enum class MidiNoteColorMode { velocity = 1, clip = 2, instrument = 3 };
inline constexpr std::uint32_t default_channel_color = 0x3797ef;
struct ArrangerPartSource {
    Id arranger;
    std::string part;
    bool operator==(const ArrangerPartSource&) const = default;
};
struct Articulation {
    std::string id, name;
    std::uint32_t rgb{0x58aaca};
    int pitch{24}, velocity{100}, channel{-1};
    bool momentary{};
    bool operator==(const Articulation&) const = default;
};
struct ArticulationMap {
    std::string name, default_id;
    int lead_ms{10}, pulse_ms{30};
    std::vector<Articulation> rows;
    void validate() const;
    bool operator==(const ArticulationMap&) const = default;
};
std::string serialize_articulations(const ArticulationMap&);
ArticulationMap read_articulations(std::string_view);
inline constexpr int max_articulation_lanes=128;
struct ArticulationEvent {
    Tick start{}, length{ppq};
    std::string row;
    int lane{};
    int velocity{}; // Zero inherits the map. Only Momentary uses an override.
    bool operator==(const ArticulationEvent&) const = default;
};
enum class TrackAutomationTarget { volume, pan, send, plugin };
// Track-local identity. Sends are unique per destination bus. Plugin parameters
// follow the insert UUID, never its position in the chain.
struct AutomationKey {
    TrackAutomationTarget kind{TrackAutomationTarget::volume};
    Id instance{};
    std::uint32_t parameter{};
    AutomationKey()=default;
    AutomationKey(TrackAutomationTarget type,Id slot={},std::uint32_t param=0)
        :kind(type),instance(std::move(slot)),parameter(param){}
    bool operator==(const AutomationKey&) const=default;
};
inline constexpr std::size_t max_automation_lanes=128;
inline constexpr std::size_t max_automated_parameters=32; // per insert, 8 events each

inline double automation_curve(double a,double b,double midpoint,double t,double minimum,double maximum)noexcept{
    const auto value=a+(b-a)*t+4.0*midpoint*t*(1.0-t);
    return value<minimum?minimum:value>maximum?maximum:value;
}
// Smooth fader scale, with unity at half height and exact endpoints.
inline double automation_fraction(TrackAutomationTarget target,double v) noexcept {
    if(target==TrackAutomationTarget::plugin)return v;
    return target==TrackAutomationTarget::pan?(v+1)*.5:15*v/(16+14*v);
}
inline double automation_value(TrackAutomationTarget target,double y) noexcept {
    if(target==TrackAutomationTarget::plugin)return y;
    return target==TrackAutomationTarget::pan?2*y-1:16*y/(15-14*y);
}
// Invert x(u) of a quadratic Bezier using the rationalized quadratic root.
// Keep the control inside the lane instead of clipping the evaluated arc.
inline double bezier_weight(double x,double t) noexcept {
    if(t<=0||t>=1)return 0;
    const auto u=t/(x+std::sqrt(x*x*(1-t)+(1-x)*(1-x)*t));
    return 2*u*(1-u);
}
inline double automation_bezier(double a,double b,double depth,double x,double t) noexcept {
    const auto chord=a+(b-a)*x;
    return a+(b-a)*t+bezier_weight(x,t)*std::clamp(depth,-chord,1-chord);
}
inline double track_automation_curve(TrackAutomationTarget target,double a,double b,double bend,double t,double control_x=0)noexcept{
    if(control_x>0)return automation_value(target,automation_bezier(automation_fraction(target,a),
        automation_fraction(target,b),bend,control_x,t));
    const double low=target==TrackAutomationTarget::pan?-1.:0.;
    const double high=target==TrackAutomationTarget::volume||target==TrackAutomationTarget::send?16.:1.;
    return automation_curve(a,b,bend*(high-low),t,low,high);
}
struct TrackAutomationPoint {
    Tick tick{};
    float value{};
    float bend{}; // legacy midpoint deviation, or control offset from normalized chord
    float control_x{}; // zero selects legacy interpolation
    bool operator==(const TrackAutomationPoint&) const = default;
};
// A merged clip can contain disjoint, independently shaped source windows.
struct ClipAutomationRegion {
    Tick begin{},end{};
    bool read{true};
    std::vector<TrackAutomationPoint> points{};
    bool operator==(const ClipAutomationRegion&) const=default;
};
struct TrackAutomationLane {
    AutomationKey target{};
    bool read{true};
    std::uint32_t color{0x91bbee};
    std::vector<TrackAutomationPoint> points;
    bool visible{true};
    static constexpr int default_height=58,minimum_height=42,maximum_height=320;
    int height{default_height};
    std::uint32_t steps{}; // 0 continuous, otherwise normalized intervals
    // Empty for track lanes and ordinary clips; merged clip windows are independent.
    std::vector<ClipAutomationRegion> clip_regions{};
    bool operator==(const TrackAutomationLane&) const = default;
};
struct MidiBinding {
    std::string port;
    int channel{}, cc{};
    AutomationKey target;
    bool operator==(const MidiBinding&)const=default;
};
struct MidiControl {
    std::string port;
    int channel{-1};
    std::vector<Id> effects;
    std::vector<MidiBinding> bindings;
    bool operator==(const MidiControl&)const=default;
};
struct Track {
    Id id;
    std::string name;
    TrackKind kind{TrackKind::audio};
    std::optional<Id> folder{};
    struct Mix {
        static constexpr float minimum_gain=0,maximum_gain=16,initial_gain=1;
        static constexpr float minimum_pan=-1,maximum_pan=1,initial_pan=0;
        float gain{initial_gain}, pan{initial_pan};
        bool mute{}, solo{};
        bool operator==(const Mix&) const = default;
        void validate() const;
    } mix{};
    std::optional<Id> output{}; // no destination means master; otherwise a shared bus
    struct Send {
        Id bus;
        float gain{1};
        bool pre_fader{};
        bool bypass{}; // Preserve the configured gain while the send is off.
        bool operator==(const Send&) const = default;
    };
    std::vector<Send> sends{}; // up to eight independent sends to shared buses/returns
    int input{-2}; // audio only: -2 default device input, -1 off, otherwise physical index
    bool input_stereo{};
    bool input_monitor{};
    std::vector<int> hardware_outputs{}; // mono or stereo physical channels; exclusive with output bus
    std::vector<NativeInsert> inserts{}; // pre-fader; at most eight, 32 total in project
    std::string midi_input{}; // stable Windows port key; empty = off
    int midi_channel{-1}; // -1 all, otherwise zero-based 0..15
    bool midi_monitor{true}; // instrument live ingress; no MIDI recording in 4a
    std::string midi_output{}; // external Windows port key; empty = off
    int midi_output_channel{-1}; // -1 preserve authored channel, otherwise 0..15
    stretch::Backend stretch_backend{stretch::Backend::signalsmith};
    bool fx_channel{}; // FX return role; processing/routing remains TrackKind::bus.
    std::optional<std::uint32_t> color{}; // Channel RGB; independent of clip colors.
    std::optional<DrumMapBinding> drum_map{}; // display only, instrument tracks
    bool midi_drum_mode{}; // Drum Grid presentation and repeat-hit playback; instrument tracks
    MidiNoteColorMode midi_note_color_mode{MidiNoteColorMode::velocity}; // MIDI editor display only
    // Keep a missing source reference so the Inspector can show it as unassigned.
    std::optional<ArrangerPartSource> arranger_part{};
    std::optional<ArticulationMap> articulations{};
    std::vector<std::string> articulation_lane_names{};
    std::vector<TrackAutomationLane> automation{};
    bool automation_expanded{};
    MidiControl control{};
    std::uint32_t default_clip_color() const noexcept { return color.value_or(default_channel_color); }
    bool operator==(const Track&) const = default;
};
struct ChordHarmony {
    int root{}; // pitch class, C = 0
    std::uint32_t intervals{1}; // bit n denotes an interval of n semitones above root
    std::optional<int> bass{};
    bool valid() const noexcept {
        return root >= 0 && root < 12 && (intervals & 1u) &&
            (intervals >> 24) == 0 && (!bass || (*bass >= 0 && *bass < 12));
    }
    bool operator==(const ChordHarmony&) const = default;
};
struct SmartVoicingKey {
    int root{};
    std::uint16_t intervals{}; // bit n denotes a pitch class relative to the tonic
    bool operator==(const SmartVoicingKey&) const = default;
};
// Source-relative interval, independent of the arrangement Chord Track.
struct SourceChordMarker {
    Tick start{}, end{};
    std::string symbol;
    std::optional<ChordHarmony> harmony{};
    std::optional<SmartVoicingKey> key{};
    std::optional<ChordHarmony> next_harmony{}; // actual recorded context, if known
    bool operator==(const SourceChordMarker&) const = default;
};
inline constexpr std::size_t max_riff_source_chords=4096;
// Exact harmony from the MIDI bridge at a degree-mode note attack. This
// optional snapshot remains independent of later edits to Pre-listen/Chord
// Track and of other passes recorded onto the same timeline position.
struct RiffNoteHarmony {
    ChordHarmony chord;
    std::optional<SmartVoicingKey> key{};
    std::optional<ChordHarmony> next{};
    bool operator==(const RiffNoteHarmony&) const = default;
};
struct MidiNote {
    Id id;
    Tick start{}, length{ppq}; // source-relative ticks
    int pitch{60}, velocity{100}, channel{}; // channel zero-based
    bool service{}; // Identified keyswitch/FX note, not a harmonic pitch.
    bool riff_literal{}; // Literal attack in a degree-mode take, or unknown source.
    std::optional<RiffNoteHarmony> riff_source{};
    int riff_tessitura{-1}; // Legacy v71 absolute register anchor.
    int tessitura_percent{}; // Relative redistribution, -100..100.
    int tessitura_group{}; // Independent selections with equal amount/mode retain their own ranks.
    int tessitura_rank_percent{}; // 0 dynamic rank, 1..100 frozen threshold.
    bool tessitura_chord_steps{}; // Neighboring chord tone rather than octave.
    int tessitura_original_pitch{-1}; // Baseline for explicitly edited ordinary notes.
    bool operator==(const MidiNote&) const = default;
};
struct MidiChannelEvent {
    Id id; Tick start{}; int kind{2},channel{},data1{},data2{}; // MidiKind ordinals 2..6
    int bend{}; // legacy midpoint deviation, or control offset in MIDI units
    float control_x{}; // zero selects legacy interpolation
    bool operator==(const MidiChannelEvent&) const = default;
};
// Switches, bank selection, data entry and channel mode are discrete.
inline bool continuous_cc(int n) noexcept {
    return n>0 && n<120 && n!=6 && n!=32 && n!=38 && (n<64||n>69) && (n<96||n>101);
}
inline double cc_curve(double a,double b,double bend,double t) noexcept {
    return automation_curve(a,b,bend,t,0,127);
}
struct MidiClip {
    Tick start{}, length{4*ppq}, source_offset{};
    std::vector<MidiNote> notes;
    std::vector<MidiChannelEvent> events{};
    // Dormant degree notes while a Bass clip is in ordinary (baked) MIDI mode.
    // Not read by playback. Empty is distinct from a legacy bake with no source.
    std::optional<std::vector<MidiNote>> bass_degree_source{};
    std::vector<ArticulationEvent> articulations{};
    int articulation_lanes{1};
    std::vector<SourceChordMarker> source_chords{};
    bool riff_adapt_enabled{};
    // Nominal source BPM; zero means not established (legacy or authored clip).
    double source_bpm{};
    bool source_timing_preserved{};
    bool operator==(const MidiClip&) const = default;
};
// A view into a non-destructive processed source span. Shared source-domain
// endpoints survive ratio/bypass changes and keep adjacent splits contiguous.
struct ClipStretch {
    stretch::Parameters parameters;
    Sample source_frames{};
    double window_begin{}, window_end{};
    bool operator==(const ClipStretch&) const = default;
};
struct FadeCurves {
    static constexpr int sine = 100;
    int in{}, out{}; // Zero preserves legacy linear gain. Negative values bend the other way.
    constexpr bool valid() const noexcept {return in>=-sine&&in<=sine&&out>=-sine&&out<=sine;}
    bool operator==(const FadeCurves&) const = default;
};
inline float fade_curve_gain(float progress,int curve) noexcept {
    if(curve==0||progress<=0.f||progress>=1.f)return progress;
    const auto phase=(curve>0?progress:1.f-progress)*1.57079632679f;
    const auto p2=phase*phase;
    // sin(phase) through degree 11 on [0, pi/2], within float rounding
    // of sine at musical gain precision, with fixed work per faded sample.
    const auto sine=phase*(1.f+p2*(-1.f/6.f+p2*(1.f/120.f+p2*(-1.f/5040.f+
        p2*(1.f/362880.f-p2/39916800.f)))));
    const auto shaped=curve>0?sine:1.f-sine;
    const auto amount=static_cast<float>(curve>0?curve:-curve)/FadeCurves::sine;
    return progress+(shaped-progress)*amount;
}
inline float audio_fade_gain(Sample relative,Sample length,Sample fade_in,Sample fade_out,FadeCurves curves) noexcept {
    const auto ramp=[](Sample distance,Sample duration,int curve) noexcept {
        if(distance>=duration)return 1.f;
        if(duration<=1)return 0.f;
        return fade_curve_gain(static_cast<float>(static_cast<double>(distance)/static_cast<double>(duration-1)),curve);
    };
    return ramp(relative,fade_in,curves.in)*ramp(length-1-relative,fade_out,curves.out);
}
// MR Pitch edits use absolute source coordinates in project-rate samples.
// Cache identity includes the source content and the analysis recipe, not its path.
struct PitchAnalysisKey {
    std::string source_sha256, recipe;
    std::uint32_t sample_rate{};
    Sample source_frames{};
    bool operator==(const PitchAnalysisKey&) const = default;
};
struct PitchContour {
    double modulation{1.0},left_slope{},right_slope{};
    bool operator==(const PitchContour&) const = default;
};
struct PitchCurvePoint {
    Sample sample{};
    double semitones{};
    bool operator==(const PitchCurvePoint&) const = default;
};
inline constexpr std::size_t max_pitch_curve_points = 1024;
inline constexpr std::size_t max_project_pitch_curve_points = 262144;
using PitchCurve = std::vector<PitchCurvePoint>;
struct PitchNoteEdit {
    Sample begin{}, end{}; // original, untrimmed source range [begin,end)
    double original_pitch{}, semitones{};
    double drift_correction{}; // Fraction of the original slow pitch trend removed.
    double center_offset{}; // Correction relative to the manually shifted center.
    std::optional<double> center_strength{}; // Last applied Center macro; older edits may omit it.
    PitchContour contour{};
    PitchCurve drawn_curve{};
    double pitch_shift() const noexcept { return semitones+center_offset; }
    bool operator==(const PitchNoteEdit&) const = default;
};
bool valid_pitch_curve(const PitchCurve&,Sample begin,Sample end) noexcept;
double drawn_pitch_offset(const PitchCurve&,Sample begin,Sample end,Sample sample) noexcept;
inline constexpr std::size_t max_pitch_notes_per_clip = 32768;
inline constexpr std::size_t max_project_pitch_notes = 100000;
// User-facing source segmentation is independent of the original analysis
// and of the intervals used to calculate the existing correction contour.
struct PitchSegment {
    Sample begin{},end{};
    double midi_pitch{};
    bool operator==(const PitchSegment&) const = default;
};
// Additional pitch offsets after a segmentation edit. Their support is
// independent of blob boundaries; the inherited analysis/edits are untouched.
// Sorted, nonoverlapping, nonzero spans in untrimmed source samples.
struct PitchShiftSpan {
    Sample begin{},end{};
    double semitones{};
    bool operator==(const PitchShiftSpan&) const = default;
};
enum class PitchSegmentParameter : unsigned {
    restore,center,drift,modulation,left_slope,right_slope,draw,transition
};
struct PitchSegmentOverride {
    Sample begin{},end{}; // applied support [begin,end)
    Sample domain_begin{},domain_end{}; // stable interpolation/filter domain
    PitchSegmentParameter parameter{};
    double value{}; // absolute parameter contribution/settings
    double reference{}; // Center strength, or original MIDI anchor for Drift/Modulation
    PitchCurve curve{};
    bool operator==(const PitchSegmentOverride&) const = default;
};
bool valid_segment_override(const PitchSegmentOverride&,Sample source_frames) noexcept;
struct PitchTimingAnchor {
    Sample source{}, output{};
    bool operator==(const PitchTimingAnchor&) const = default;
};
inline constexpr std::size_t max_pitch_timing_anchors = 2 * max_pitch_notes_per_clip + 2;
bool valid_pitch_timing(const std::vector<PitchTimingAnchor>&, Sample source_frames) noexcept;
struct PitchToneSpan {
    Sample begin{}, end{};
    bool operator==(const PitchToneSpan&) const = default;
};
// Independent source-domain supports survive changes to note boundaries.
struct PitchToneEdit {
    PitchToneSpan range;
    float formant{}, level_db{}, balance{};
    bool breath{};
    bool operator==(const PitchToneEdit&) const = default;
};
struct PitchInstance {
    PitchAnalysisKey analysis;
    std::vector<PitchNoteEdit> edits;
    bool bypass{};
    std::vector<PitchSegment> segments{}; // Empty: use the immutable analysis notes.
    std::vector<PitchShiftSpan> segment_shifts{};
    std::vector<PitchSegmentOverride> segment_overrides{};
    std::vector<PitchTimingAnchor> timing{};
    std::vector<PitchToneEdit> tone{};
    bool operator==(const PitchInstance&) const = default;
};
// Original analysis notes are supplied by the editor; persistence can still
// validate every combined range anchored by an inherited edit without them.
bool valid_segment_pitch_ranges(const PitchInstance&,const std::vector<PitchSegment>& original_notes);
struct Clip {
    Id id;
    Id track;
    std::string name;
    Sample start{};
    Sample length{1};
    Sample source_offset{};
    std::string source; // opaque asset reference, Stage 0 does not open it
    std::optional<MidiClip> midi{}; // when present, sample fields stay at defaults
    std::optional<std::uint32_t> color{}; // RGB; absent preserves legacy blue
    Sample fade_in{},fade_out{}; // Audio only, in visible clip samples.
    std::optional<ClipStretch> stretch{};
    bool muted{};
    bool smart_arranger_enabled{true}; // Legacy clips retain existing arranger playback.
    FadeCurves fade_curves{};
    std::optional<PitchInstance> pitch{};
    // Direct plugin parameters in the source domain: MIDI ticks / audio source samples.
    // Keep latent points outside an edited clip window so trims remain reversible.
    std::vector<TrackAutomationLane> automation{};
    bool operator==(const Clip&) const = default;
};
struct Marker {
    Id id;
    std::string name;
    Tick tick{};
    MarkerKind kind{MarkerKind::generic};
    std::optional<std::uint32_t> color{}; // unset retains the legacy kind color
    bool operator==(const Marker&) const = default;
};
// Single non-overlapping lanes. Ranges are [start, end); gaps mean no chord/section.
struct Chord {
    Id id;
    std::string symbol; // authored spelling, no harmonic inference
    Tick start{};
    Tick end{1};
    std::optional<std::uint32_t> color{}; // unset retains the legacy neutral fill
    std::optional<ChordHarmony> harmony{};
    bool operator==(const Chord&) const = default;
};
struct ArrangerSection {
    Id id;
    std::string name;
    Tick start{};
    Tick end{1};
    std::uint32_t color{0x4056D6}; // 0xRRGGBB
    bool operator==(const ArrangerSection&) const = default;
};
// Durable ARA host binding; runtime handles and prepared PCM are never serialized.
// Source is a media reference; persistent_id remains stable across Save As/relink.
struct AraBinding {
    std::string source,persistent_id,module,class_id,name,factory_id,version,archive_id;
    bool bypass{};
    std::vector<std::byte> archive,component_state,controller_state;
    std::uint64_t checksum{},source_checksum{};
    // Empty in schema28: legacy isolated source document. A nonempty ID groups
    // sources of the same plugin within this project.
    std::string document_id;
    bool operator==(const AraBinding&) const = default;
};
// Durable separation records are hidden media, independent of audible clips.
// File references participate in project Save As and Undo media retention.
struct SeparationFile {
    std::string role, source, sha256;
    std::uint64_t bytes{};
    bool operator==(const SeparationFile&) const = default;
};
struct SeparationResult {
    Id id, source_clip;
    std::string source, source_sha256, model, model_version, provenance;
    Sample source_offset{}, source_frames{}, start{}, frames{}, fade_in{}, fade_out{};
    std::uint32_t source_rate{}, sample_rate{};
    SeparationFile manifest;
    std::vector<SeparationFile> stems;
    FadeCurves fade_curves{};
    bool operator==(const SeparationResult&) const = default;
};
bool legacy_separation(const SeparationResult&);
// Hidden transcription audit; ordinary MIDI clips own all playable note data.
// References survive editing/deleting clips, like separation source provenance.
struct TranscriptionRecord {
    Id id, source_clip;
    std::vector<Id> midi_clips;
    std::string provenance;
    bool operator==(const TranscriptionRecord&) const = default;
};
// A continuous instrument render replaces the active MIDI clips on the same
// track. The originals and instrument are not part of the playback graph.
// instrument_only keeps the track insert chain live and bakes the instrument;
// with_inserts bakes the whole pre-fader chain and removes it from the live graph.
enum class FreezeMode { instrument_only = 1, with_inserts = 2 };
enum class OfflineRenderSpeed { fast, realtime };
struct InstrumentFreeze {
    Id track, rendered_clip;
    Sample start{}, length{};
    FreezeMode mode{FreezeMode::instrument_only};
    std::vector<NativeInsert> inserts; // captured chain; front() is always the instrument
    std::vector<Clip> originals;
    bool operator==(const InstrumentFreeze&) const = default;
};
enum class SmartArrangerType { smart_voicing = 1, bass = 2 };
enum class SmartArrangerInput { track = 1, live_melody, live_direct };
enum class SmartVoicingType {
    closed, drop2, unison, octaves, doubling, drop3, drop24, spread, quartal, ust, cluster
};
enum class SmartVoicingTension { clean = 1, color, rich };
enum class DirectMidiDistribution { top_down, bottom_up, fill_four };
struct SmartVoicingSettings {
    SmartVoicingType type{SmartVoicingType::closed};
    SmartVoicingTension tension{SmartVoicingTension::clean};
    std::optional<SmartVoicingKey> key;
    bool operator==(const SmartVoicingSettings&) const = default;
};
struct SmartArranger {
    Id id;
    std::string name;
    Id owner; // Project entity IDs are unique across tracks and folders.
    std::optional<Id> lead;
    bool enabled{true};
    SmartArrangerType type{SmartArrangerType::smart_voicing};
    SmartArrangerInput input{SmartArrangerInput::track};
    SmartVoicingSettings settings{};
    DirectMidiDistribution distribution{DirectMidiDistribution::top_down};
    int bass_strings{}; // Legacy snapshot field only. Preserve on round trip, never constrain pitch.
    bool bass_chromatic{true}; // Legacy accidental policy in degree mode.
    bool bass_root_chromatic{};
    int bass_tessitura{-1}; // Legacy at -1; otherwise concert MIDI anchor for the C1 root row.
    bool operator==(const SmartArranger&) const = default;
};
enum class ProjectMode { major = 1, minor = 2 };
struct ProjectKey {
    int tonic{};
    ProjectMode mode{ProjectMode::major};
    bool operator==(const ProjectKey&) const = default;
};
struct KeyPoint {
    std::int64_t bar{1};
    std::optional<ProjectKey> key;
    bool operator==(const KeyPoint&) const = default;
};
struct VideoRegion {
    std::string source;
    Sample start{}, offset{}, length{}, source_length{};
    double fps{};
    bool camera_detached{}; // Camera audio is represented by an ordinary audio clip.
    bool operator==(const VideoRegion&) const = default;
};
struct Project {
    static constexpr float minimum_master_gain=0,maximum_master_gain=16,initial_master_gain=1;
    std::uint32_t version{schema_version};
    Id id;
    std::string title;
    std::string artist;
    std::uint32_t sample_rate{48'000};
    TimeMap time;
    std::vector<Folder> folders;
    std::vector<Track> tracks;
    std::vector<Clip> clips;
    std::vector<Marker> markers;
    std::vector<Chord> chords;
    std::vector<ArrangerSection> sections;
    std::vector<VideoRegion> video;
    float master_gain{initial_master_gain};
    std::vector<int> master_outputs{}; // empty = first selected mono/stereo hardware outputs
    std::vector<NativeInsert> master_inserts{};
    std::vector<AraBinding> ara_bindings;
    std::vector<SeparationResult> separation_results;
    std::vector<TranscriptionRecord> transcription_results;
    std::vector<InstrumentFreeze> instrument_freezes;
    std::vector<SmartArranger> smart_arrangers;
    std::vector<KeyPoint> keys{{}};
    const InstrumentFreeze* freeze_for(const Id&) const noexcept;
    void validate() const;
    bool operator==(const Project&) const = default;
};
class Timeline {
public:
    Timeline(TimeMap map, std::uint32_t sample_rate);
    Sample to_samples(Tick tick) const; // nearest sample
    Tick to_ticks(Sample sample) const; // nearest tick
    MusicalPosition musical_position(Tick tick) const;
    Tick to_ticks(MusicalPosition position) const;
    std::uint32_t sample_rate() const { return rate_; }
private:
    struct TempoSegment { Tick tick; double sample; double samples_per_tick; };
    struct MeterSegment { Tick tick; MeterPoint meter; };
    std::vector<TempoSegment> tempos_;
    std::vector<MeterSegment> meters_;
    std::uint32_t rate_;
};
// Non-RT projections. MIDI ticks are authoritative; audio sample ranges unchanged.
Sample clip_start(const Clip&, const Timeline&);
Sample clip_end(const Clip&, const Timeline&);
class Connection {
public:
    explicit Connection(std::function<void()> disconnect = {});
    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection();
    void disconnect() noexcept;
private:
    std::function<void()> disconnect_;
};
// Application-thread only, never invoked from an audio callback.
// RAII subscriptions; reentrant events are FIFO; listener exceptions are isolated.
template<class T> class Signal {
    struct State {
        std::uint64_t next{1};
        std::map<std::uint64_t, std::function<void(const T&)>> listeners;
        std::deque<T> pending;
        bool dispatching{};
        std::uint64_t errors{};
    };
    std::shared_ptr<State> state_{std::make_shared<State>()};
public:
    Signal() = default;
    Signal(const Signal&) = delete;
    Signal& operator=(const Signal&) = delete;
    Connection subscribe(std::function<void(const T&)> callback) {
        const auto key = state_->next++;
        state_->listeners.emplace(key, std::move(callback));
        return Connection{[weak = std::weak_ptr<State>(state_), key] {
            if (auto state = weak.lock()) state->listeners.erase(key);
        }};
    }
    void publish(T value) {
        auto state = state_;
        state->pending.push_back(std::move(value));
        if (state->dispatching) return;
        state->dispatching = true;
        try {
            while (!state->pending.empty()) {
                auto event = std::move(state->pending.front());
                state->pending.pop_front();
                const auto callbacks = state->listeners;
                for (const auto& [key, callback] : callbacks) {
                    if (!state->listeners.contains(key)) continue;
                    try { callback(event); } catch (...) { ++state->errors; }
                }
            }
        } catch (...) {
            state->dispatching = false;
            state->pending.clear();
            throw;
        }
        state->dispatching = false;
    }
    std::uint64_t observer_errors() const { return state_->errors; }
};
enum class PlaybackState { stopped, paused, playing };
struct LoopRange {
    Sample start{};
    Sample end{1}; // exclusive
    bool operator==(const LoopRange&) const = default;
};
struct TransportState {
    PlaybackState playback{PlaybackState::stopped};
    Sample sample{};
    MusicalPosition musical;
    std::optional<LoopRange> loop;
    bool operator==(const TransportState&) const = default;
};
class ITransport {
public:
    virtual ~ITransport() = default;
    virtual TransportState state() const = 0;
    // Control thread only. Rebind musical interpretation, preserving sample clock.
    virtual void rebind_timeline(Timeline) = 0;
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void stop() = 0; // reset to sample zero
    virtual void seek(Sample sample) = 0;
    virtual void set_loop(std::optional<LoopRange> loop) = 0;
    virtual Connection subscribe(std::function<void(const TransportState&)>) = 0;
};
class MockTransport final : public ITransport {
public:
    explicit MockTransport(Timeline timeline);
    TransportState state() const override;
    void rebind_timeline(Timeline) override;
    void play() override;
    void pause() override;
    void stop() override;
    void seek(Sample sample) override;
    void set_loop(std::optional<LoopRange> loop) override;
    Connection subscribe(std::function<void(const TransportState&)>) override;
    void advance(Sample frames); // deterministic fixture clock, not an audio engine
private:
    Timeline timeline_;
    TransportState state_;
    Signal<TransportState> changes_;
    void commit(TransportState next);
};
class ICommand {
public:
    virtual ~ICommand() = default;
    virtual std::string_view name() const = 0;
    // A private candidate is validated before committing; rejection is atomic.
    virtual void apply(Project& candidate) const = 0;
    // A command that captures an external live state can supply the exact
    // pre-edit snapshot for Undo. Does not publish an intermediate revision.
    virtual std::optional<Project> undo_baseline(const Project&) const {return std::nullopt;}
};
class SetSmartArranger final : public ICommand {
public:
    explicit SetSmartArranger(SmartArranger arranger): arranger_(std::move(arranger)) {}
    std::string_view name() const override { return "Set Smart Arranger"; }
    void apply(Project&) const override;
private:
    SmartArranger arranger_;
};
class RemoveSmartArranger final : public ICommand {
public:
    explicit RemoveSmartArranger(Id id): id_(std::move(id)) {}
    std::string_view name() const override { return "Remove Smart Arranger"; }
    void apply(Project&) const override;
private:
    Id id_;
};
class SetArrangerPart final : public ICommand {
public:
    SetArrangerPart(Id track, std::optional<ArrangerPartSource> source)
        : track_(std::move(track)), source_(std::move(source)) {}
    std::string_view name() const override { return "Set Arranger Part"; }
    void apply(Project&) const override;
private:
    Id track_;
    std::optional<ArrangerPartSource> source_;
};
class SetAraBindings final : public ICommand {
public:
    explicit SetAraBindings(std::vector<AraBinding> bindings):bindings_(std::move(bindings)){}
    std::string_view name() const override{return "ARA source bindings";}
    void apply(Project& p) const override{p.ara_bindings=bindings_;}
private:
    std::vector<AraBinding> bindings_;
};
class RegisterSeparation final : public ICommand {
public:
    RegisterSeparation(Clip expected, SeparationResult result):expected_(std::move(expected)),result_(std::move(result)){}
    std::string_view name() const override{return "Keep separated stems";}
    void apply(Project&) const override;
private: Clip expected_; SeparationResult result_;
};
class RemoveSeparation final : public ICommand {
public:
    explicit RemoveSeparation(Id id):id_(std::move(id)){}
    std::string_view name() const override{return "Remove separation result";}
    void apply(Project&) const override;
private: Id id_;
};
class PlaceSeparation final : public ICommand {
public:
    PlaceSeparation(Id result,std::vector<Id> tracks,std::vector<Id> clips):result_(std::move(result)),tracks_(std::move(tracks)),clips_(std::move(clips)){}
    std::string_view name() const override{return "Place separated stems";}
    void apply(Project&) const override;
private: Id result_; std::vector<Id> tracks_,clips_;
};
// Track folders own presentation membership; only LinkFolderBus changes routing.
class CreateTrackFolder final : public ICommand {
public:
    CreateTrackFolder(Folder folder,std::vector<Id> tracks):folder_(std::move(folder)),tracks_(std::move(tracks)){}
    std::string_view name() const override{return "Group tracks in folder";}
    void apply(Project&) const override;
private: Folder folder_;std::vector<Id> tracks_;
};
class MoveTracksToFolder final : public ICommand {
public:
    MoveTracksToFolder(std::vector<Id> tracks,std::optional<Id> folder):tracks_(std::move(tracks)),folder_(std::move(folder)){}
    std::string_view name() const override{return "Move tracks to folder";}
    void apply(Project&) const override;
private: std::vector<Id> tracks_;std::optional<Id> folder_;
};
class UpdateTrackFolder final : public ICommand {
public:
    UpdateTrackFolder(Id id,std::string name,bool collapsed):id_(std::move(id)),name_(std::move(name)),collapsed_(collapsed){}
    std::string_view name() const override{return "Track folder settings";}
    void apply(Project&) const override;
private: Id id_;std::string name_;bool collapsed_;
};
class RemoveTrackFolder final : public ICommand {
public:
    explicit RemoveTrackFolder(Id id):id_(std::move(id)){}
    std::string_view name() const override{return "Dissolve track folder";}
    void apply(Project&) const override;
private: Id id_;
};
class LinkFolderBus final : public ICommand {
public:
    LinkFolderBus(Id folder,std::optional<Id> bus,std::optional<Track> create={}):folder_(std::move(folder)),bus_(std::move(bus)),create_(std::move(create)){}
    std::string_view name() const override{return "Link folder Bus";}
    void apply(Project&) const override;
private: Id folder_;std::optional<Id> bus_;std::optional<Track> create_;
};
class SetTrackMix final : public ICommand {
public:
    SetTrackMix(Id track, Track::Mix mix) : track_(std::move(track)), mix_(mix) {}
    std::string_view name() const override { return "Track mix"; }
    void apply(Project&) const override;
private:
    Id track_;
    Track::Mix mix_;
};
class SetMasterGain final : public ICommand {
public:
    explicit SetMasterGain(float gain) : gain_(gain) {}
    std::string_view name() const override { return "Master gain"; }
    void apply(Project& p) const override { p.master_gain = gain_; }
private:
    float gain_;
};
class SetTrackSends final : public ICommand {
public:
    SetTrackSends(Id track, std::vector<Track::Send> sends) : track_(std::move(track)), sends_(std::move(sends)) {}
    std::string_view name() const override { return "Set track sends"; }
    void apply(Project&) const override;
private:
    Id track_; std::vector<Track::Send> sends_;
};
class SetInserts final : public ICommand {
public:
    SetInserts(std::optional<Id> track, std::vector<NativeInsert> inserts) : track_(std::move(track)), inserts_(std::move(inserts)) {}
    std::string_view name() const override { return "Set insert chain"; }
    void apply(Project&) const override;
private:
    std::optional<Id> track_; std::vector<NativeInsert> inserts_;
};
class FreezeInstrument final : public ICommand {
public:
    FreezeInstrument(Clip rendered, std::vector<NativeInsert> captured, FreezeMode mode = FreezeMode::instrument_only)
        : rendered_(std::move(rendered)), captured_(std::move(captured)), mode_(mode) {}
    std::string_view name() const override { return mode_ == FreezeMode::with_inserts ? "Freeze instrument with inserts" : "Freeze instrument"; }
    const Id& track() const noexcept { return rendered_.track; }
    void apply(Project&) const override;
    std::optional<Project> undo_baseline(const Project&) const override;
private:
    Clip rendered_;
    std::vector<NativeInsert> captured_;
    FreezeMode mode_;
};
// Freezes several tracks as one edit: a single Undo/Redo entry restores every
// rendered clip, original clip and captured insert chain together.
class FreezeTracks final : public ICommand {
public:
    explicit FreezeTracks(std::vector<FreezeInstrument> steps) : steps_(std::move(steps)) {}
    std::string_view name() const override { return steps_.size() > 1 ? "Freeze selected tracks" : "Freeze track"; }
    void apply(Project&) const override;
    std::optional<Project> undo_baseline(const Project&) const override;
private:
    std::vector<FreezeInstrument> steps_;
};
class UnfreezeInstrument final : public ICommand {
public:
    explicit UnfreezeInstrument(Id track) : track_(std::move(track)) {}
    std::string_view name() const override { return "Unfreeze instrument"; }
    void apply(Project&) const override;
private:
    Id track_;
};
class SetTrackInput final : public ICommand {
public:
    SetTrackInput(Id track, int input, bool stereo = false) : track_(std::move(track)), input_(input), stereo_(stereo) {}
    std::string_view name() const override { return "Set track input"; }
    void apply(Project&) const override;
private:
    Id track_; int input_; bool stereo_;
};
class SetTrackMonitoring final : public ICommand {
public:
    SetTrackMonitoring(Id track, bool enabled) : track_(std::move(track)), enabled_(enabled) {}
    std::string_view name() const override { return "Set track monitoring"; }
    void apply(Project&) const override;
private:
    Id track_; bool enabled_;
};
class SetMidiInput final : public ICommand {
public:
    SetMidiInput(Id track, std::string port, int channel, bool monitor)
        : track_(std::move(track)), port_(std::move(port)), channel_(channel), monitor_(monitor) {}
    std::string_view name() const override { return "Set MIDI input"; }
    void apply(Project&) const override;
private:
    Id track_; std::string port_; int channel_; bool monitor_;
};
class SetMidiOutput final : public ICommand {
public:
    SetMidiOutput(Id track,std::string port,int channel=-1):track_(std::move(track)),port_(std::move(port)),channel_(channel){}
    std::string_view name() const override {return "Set external MIDI output";}
    void apply(Project&) const override;
private: Id track_;std::string port_;int channel_;
};
class SetHardwareOutput final : public ICommand {
public:
    SetHardwareOutput(std::optional<Id> track, std::vector<int> outputs) : track_(std::move(track)), outputs_(std::move(outputs)) {}
    std::string_view name() const override { return "Set hardware output"; }
    void apply(Project&) const override;
private:
    std::optional<Id> track_; std::vector<int> outputs_;
};
class SetTrackOutput final : public ICommand {
public:
    SetTrackOutput(Id track, std::optional<Id> output) : track_(std::move(track)), output_(std::move(output)) {}
    std::string_view name() const override { return "Channel output"; }
    void apply(Project&) const override;
private:
    Id track_;
    std::optional<Id> output_;
};
class AddTrack final : public ICommand {
public:
    explicit AddTrack(Track track);
    std::string_view name() const override;
    void apply(Project&) const override;
private:
    Track track_;
};
class RenameTrack final : public ICommand {
public:
    RenameTrack(Id track, std::string name);
    std::string_view name() const override;
    void apply(Project&) const override;
private:
    Id track_;
    std::string name_;
};
struct ProjectState {
    std::shared_ptr<const Project> project;
    std::uint64_t revision{};
    bool can_undo{};
    bool can_redo{};
    std::string command;
};
// Control-thread two-phase edit: preallocate, commit silently, publish only after
// dependent runtime starts. Destruction rolls back an unfinished transaction.
class IProjectTransaction {
public:
    virtual ~IProjectTransaction()=default;
    virtual void commit() noexcept=0;
    virtual void finish()=0;
    virtual void rollback() noexcept=0;
};
class IProjectStore {
public:
    virtual ~IProjectStore() = default;
    virtual ProjectState state() const = 0;
    virtual void execute(const ICommand&) = 0;
    virtual std::unique_ptr<IProjectTransaction> prepare_transaction(const ICommand*,std::optional<bool> = {}) {return {}; }
    virtual std::unique_ptr<IProjectTransaction> prepare_projection(const ICommand* command){return prepare_transaction(command);}
    virtual bool undo() = 0;
    virtual bool redo() = 0;
    virtual std::shared_ptr<const Project> history_target(bool) const { return {}; }
    virtual std::string_view history_name(bool) const {return {};}
    virtual Connection subscribe(std::function<void(const ProjectState&)>) = 0;
};
class ProjectStore final : public IProjectStore {
public:
    explicit ProjectStore(Project project, std::size_t history_limit = 128);
    ProjectState state() const override;
    void execute(const ICommand&) override;
    std::unique_ptr<IProjectTransaction> prepare_transaction(const ICommand*,std::optional<bool> = {}) override;
    std::unique_ptr<IProjectTransaction> prepare_projection(const ICommand*) override;
    bool undo() override;
    bool redo() override;
    std::shared_ptr<const Project> history_target(bool redo) const override;
    std::string_view history_name(bool redo) const override;
    Connection subscribe(std::function<void(const ProjectState&)>) override;
private:
    class Transaction;
    struct Edit {
        std::shared_ptr<const Project> before;
        std::shared_ptr<const Project> after;
        std::string name;
    };
    std::shared_ptr<const Project> project_;
    std::vector<Edit> undo_;
    std::vector<Edit> redo_;
    std::uint64_t revision_{};
    std::size_t history_limit_;
    std::string command_;
    Signal<ProjectState> changes_;
    bool editing_{};
    void publish();
};
// Versioned Stage 0 text snapshot, NOT a final DAW project package.
// Reject unknown versions/extra data instead of silently discarding it.
std::string serialize(const Project&);
Project deserialize(std::string_view);
Project demo_project();
struct Services {
    std::shared_ptr<IProjectStore> projects;
    std::shared_ptr<ITransport> transport;
};
Services demo_services();
} // namespace mrs
