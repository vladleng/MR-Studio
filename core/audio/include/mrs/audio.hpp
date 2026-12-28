#pragma once
#include <mrs/delay.hpp>
#include <mrs/metronome.hpp>
#include <mrs/midi_playback.hpp>
#include <mrs/riff_preview.hpp>
#include <mrs/core.hpp>
#include <mrs/track_automation.hpp>
#include <mrs/performance.hpp>
#include <mrs/processing.hpp>
#include <mrs/profiling.hpp>
#include <array>
#include <bitset>
#include <atomic>
#include <filesystem>
#include <span>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4324) // intentional cache-line padding of SPSC indices
#endif

namespace mrs::processing { class PreparedGraph; }

namespace mrs::audio {
inline constexpr std::size_t max_channels = 64;
inline constexpr std::size_t max_disk_readers = 128;
inline constexpr std::size_t max_voices = 128;
inline constexpr std::size_t max_mixer_tracks = 128;
inline constexpr std::size_t no_mixer_track = max_mixer_tracks;
struct MixerUpdate {
    std::array<Track::Mix,max_mixer_tracks> tracks{};
    std::size_t count{};
    float master_gain{1};
    std::array<std::array<float,8>,max_mixer_tracks> send_gains{};
    std::array<std::array<bool,8>,max_mixer_tracks> send_bypass{};
    // A write pass temporarily gives the physical control priority over Read.
    // Bits: volume, pan, then eight sends. Published through the existing mixer queue.
    std::array<std::uint16_t,max_mixer_tracks> automation_write{};
    std::array<bool,max_mixer_tracks> input_monitoring{};
    std::array<bool,max_mixer_tracks> midi_monitor = [] { std::array<bool,max_mixer_tracks> v{};v.fill(true);return v; }();
    std::uint64_t serial{}, performance_token{};
};
struct StereoPeak { float left{}, right{}; };
struct MixerMeters {
    std::array<StereoPeak,max_mixer_tracks> tracks{};
    StereoPeak master{};
};
// Immutable worker-prepared replacement PCM. Frame coordinates belong to
// the original source. Shared region objects can survive multiple edit states.
struct PcmRegion {
    Sample first{};
    std::vector<float> samples;
};
struct WavFile {
    std::filesystem::path path;
    std::uint32_t sample_rate{}, channels{}, bits{}, format{};
    std::uint64_t data_offset{};
    Sample frame_count{};
    std::shared_ptr<const void> lifetime; // optional backing-file owner, retired outside callbacks
    // Optional virtual PCM: path always names the unmodified backing WAV.
    // Sorted, disjoint, immutable replacements are applied only by read()
    // on worker/control threads, never by the real-time callback.
    std::vector<std::shared_ptr<const PcmRegion>> replacements{};
    // Worker/control only: bounded block decode, independent file handle.
    void read(Sample first, std::span<float> interleaved) const;
};
WavFile inspect_wav(const std::filesystem::path&);
CabIr load_cab_ir(const std::filesystem::path&);
class ReadAhead;
class Recorder;
class ChannelWorkers;
class AheadRenderer;
class MixedRenderer;
class LibraryPreviewStream;
struct PreviewRange;
struct AudioData {
    std::uint32_t sample_rate{48000};
    std::uint32_t channels{2};
    std::vector<float> samples; // interleaved, immutable after preload
    std::shared_ptr<const WavFile> file{}; // long sources retain metadata only
    Sample frames() const;
    void validate() const;
};
struct PlaybackRoute { std::uint32_t source_channel{}, output_channel{}; float gain{1}; };
class MidiRecorder;
// Prepared on the control thread. A graph owns the renderer until all DSP
// owners are quiescent; no preparation or reclamation is performed in render.
class VoiceRenderer {
public:
    virtual ~VoiceRenderer() = default;
    virtual bool render(Sample position,std::uint32_t frames,double tempo,double quarter,
                        processing::MeterContext meter,std::optional<LoopRange> loop) noexcept = 0;
    virtual float sample(std::uint32_t frame,std::uint32_t channel) const noexcept = 0;
    virtual std::uint32_t channels() const noexcept = 0;
    virtual bool failed() const noexcept = 0;
};
// Optional editor-only preview, prepared/retired on the control thread.
// The device domain mixes it once before Master; never captured as raw input.
class EditorRenderer {
public:
    virtual ~EditorRenderer() = default;
    virtual bool mix(float*,std::uint32_t frames,std::uint32_t channels,Sample position,bool playing,
                     double tempo,double quarter,processing::MeterContext,std::optional<LoopRange>,bool audible) noexcept = 0;
    virtual void suspend() = 0; // closes the entry gate and quiesces on control thread
};
struct Voice {
    std::shared_ptr<const AudioData> asset;
    Sample start{}, source_offset{}, length{};
    std::vector<PlaybackRoute> routes;
    std::shared_ptr<ReadAhead> stream{}; // per-voice cursor, prepared off RT
    std::size_t mixer_track{no_mixer_track};
    Sample fade_in{},fade_out{};
    std::shared_ptr<VoiceRenderer> renderer{}; // replaces this voice's asset, never sums a second path
    bool muted{};
    FadeCurves fade_curves{};
    float envelope(Sample relative) const noexcept {
        return audio_fade_gain(relative,length,fade_in,fade_out,fade_curves);
    }
};
// Control-thread admission for the half-open sample ranges of audible PCM clips.
void validate_voice_capacity(std::span<const Clip>, std::size_t reserved = 0,
                             Sample from = 0, Sample until = max_sample);
void validate_voice_capacity(std::span<const Voice>);
struct MonitorRoute { std::uint32_t input_channel{}, output_channel{}; float gain{1}; std::size_t mixer_track{no_mixer_track}; };
struct SendRoute { std::size_t destination{}; float gain{1}; bool pre_fader{},bypass{}; };
class ExternalMidiQueue;
struct SmartVoicingRoute;
struct RenderGraph {
    std::optional<PerformancePlan> performance{};
    std::uint64_t performance_token{};
    std::vector<Voice> voices;
    std::vector<MonitorRoute> monitor;
    std::shared_ptr<processing::PreparedGraph> processors{};
    std::shared_ptr<Recorder> recording{};
    bool monitoring{true};
    std::vector<Track::Mix> mixer{};
    std::vector<PreparedTrackAutomation> track_automation;
    float master_gain{1};
    std::size_t monitor_track{no_mixer_track};
    std::vector<std::size_t> outputs{}; // channel destinations, no_mixer_track -> master
    std::vector<std::vector<std::size_t>> hardware_outputs{}; // explicit routes bypass master processor/gain
    std::vector<std::size_t> master_outputs{}; // empty preserves legacy interleaved renderer
    std::vector<std::vector<SendRoute>> sends{};
    std::vector<std::shared_ptr<Recorder>> recordings{};
    struct MidiCapture {std::size_t track{};std::shared_ptr<MidiRecorder> recorder;};
    std::vector<MidiCapture> midi_recordings{};
    std::vector<bool> midi_monitor{};
    std::vector<std::vector<PlaybackMidiEvent>> midi_events{};
    std::vector<bool> input_monitoring{};
    std::vector<std::shared_ptr<processing::PreparedGraph>> inserts{};
    std::shared_ptr<processing::PreparedGraph> master_inserts{};
    struct TempoSegment{Sample sample{};double bpm{120},quarter{};};
    std::vector<TempoSegment> tempos{};
    struct MeterSegment{Sample sample{};double quarter{};int numerator{4},denominator{4};};
    std::vector<MeterSegment> meters{};
    std::vector<bool> buses{}; // same indices as mixer; no clips/input directly on buses
    std::vector<bool> live_midi{}; // reserves device ownership even with monitoring disabled
    std::vector<std::vector<PlaybackMidiNote>> midi_notes{}; // sample projection of immutable tick data
    ClickSettings click{};
    TimeMap click_time{};
    Sample count_frames{};
    double count_beat_frames{};
    int count_beats{4};
    std::shared_ptr<ExternalMidiQueue> external_midi{};
    std::vector<bool> external_midi_tracks{};
    std::vector<int> external_midi_channels{};
    std::vector<std::shared_ptr<EditorRenderer>> editor_renderers;
};
struct RenderConfig {
    std::uint32_t sample_rate{48000};
    std::uint32_t input_channels{};
    std::uint32_t output_channels{2};
    std::uint32_t max_block{8192};
    std::uint32_t processing_block{}; // preferred host chunk; zero uses max_block
    std::uint32_t processing_workers{1}; // total participants including callback; 1 = serial reference
    bool worker_mmcss{true}; // Windows Pro Audio scheduling, no affinity
    std::uint32_t worker_wait_ms{20}; // bounded scheduler watchdog, separate from buffer deadline
    bool adaptive_parallel{true}; // skip dispatch if measured savings do not cover calibrated wake cost
};
// Prepared P3 candidate ownership; runtime may retain additional device nodes
// (in particular Master), and requires supported capabilities and worker budget.
// Mutable plugin/PDC instances belong to exactly one domain. Never use this
// snapshot after external scheduling capabilities change without revalidation.
struct ProcessingDomains {
    enum class Owner { ahead, device };
    enum Reason : std::uint8_t { live_input = 1, unsupported_processor = 2 };
    struct Channel { Owner owner{Owner::ahead}; std::uint8_t reasons{}; };
    enum class MergeKind { main, send, master, hardware, legacy, master_output };
    struct Merge {
        std::size_t source{}, destination{no_mixer_track}, send_index{};
        MergeKind kind{};
        std::uint64_t compensation_frames{};
    };
    std::vector<Channel> channels;
    Channel master;
    std::vector<Merge> merges; // ahead -> device edges, including physical outputs
    bool raw_capture{}; // capture belongs to the device, never the producer
    std::uint64_t monitoring_compensation_frames{}; // excludes driver latency
};
struct EngineProfile {
    bool enabled{};
    std::size_t channels{};
    std::array<TimingSample,max_mixer_tracks> device{},ahead{};
    std::array<TimingSample,8> device_workers{},ahead_workers{};
    TimingSample device_master{},ahead_master{},device_path{},ahead_path{};
};
struct Metrics {
    std::uint64_t callbacks{}, input_overflows{}, input_underflows{};
    std::uint64_t output_underflows{}, output_overflows{}, deadline_misses{};
    std::uint64_t invalid_blocks{}, clipped_samples{}, missing_inputs{};
    std::uint64_t disk_underruns{}, disk_errors{};
    std::uint64_t max_callback_ns{}, measured_callbacks{};
    std::uint32_t min_frames{}, max_frames{};
    double p50_load_percent{}, p95_load_percent{}, p99_load_percent{};
    float input_peak{};
    std::uint32_t processing_workers{1}, audio_scheduled_workers{};
    std::uint64_t parallel_batches{}, worker_timeouts{};
    std::uint64_t scheduler_overhead_ns{};
    bool processing_fault{}; // silence until stopped/reprepared; never concurrent serial retry
    bool anticipation_active{};
    bool mixed_anticipation{},monitoring_available{};
    std::uint64_t monitoring_compensation_frames{};
    std::uint32_t process_buffer_frames{}, ahead_buffered_frames{};
    std::uint64_t ahead_underruns{}, ahead_invalidations{}, ahead_max_process_ns{};
    std::uint64_t ahead_memory_bytes{}; // bounded packet/mailbox/journal storage, excludes DSP/assets
    std::uint32_t mixed_fault_reason{}; // 0 none, 1 producer DSP fault, 2 producer no longer eligible
};
// One producer (control thread), one consumer (audio thread), fixed storage.
template<class T, std::size_t Capacity> class SpscQueue {
    static_assert(Capacity > 1);
    std::array<T, Capacity> values_{};
    alignas(64) std::atomic<std::size_t> write_{};
    alignas(64) std::atomic<std::size_t> read_{};
public:
    bool push(const T& value) noexcept {
        const auto write = write_.load(std::memory_order_relaxed);
        const auto next = (write + 1) % Capacity;
        if (next == read_.load(std::memory_order_acquire)) return false;
        values_[write] = value;
        write_.store(next, std::memory_order_release);
        return true;
    }
    bool pop(T& value) noexcept {
        const auto read = read_.load(std::memory_order_relaxed);
        if (read == write_.load(std::memory_order_acquire)) return false;
        value = values_[read];
        read_.store((read + 1) % Capacity, std::memory_order_release);
        return true;
    }
};
enum class ControlKind { play, pause, stop, seek, loop, monitor, prepared_seek, click };
// One device producer, one non-RT output worker consumer. Lifetime exceeds callbacks.
// Epoch changes discard stale scheduled events; overflow latches fail-closed until prepare.
class ExternalMidiQueue {
public:
    struct Packet {std::uint64_t epoch{},due_ns{},generation{};std::size_t track{};processing::MidiEvent event;};
    bool push(std::size_t track,processing::MidiEvent event,std::uint64_t due,std::uint64_t generation=0) noexcept {
        if(fault_.load())return false;
        if(queue_.push({epoch_.load(),due,generation,track,event}))return true;
        fail();return false;
    }
    bool pop(Packet& packet) noexcept {return queue_.pop(packet);}
    void panic() noexcept {++epoch_;}
    void fail() noexcept {fault_=true;++dropped_;panic();}
    void recover() noexcept {panic();fault_=false;} // stopped control thread only
    bool fault() const noexcept {return fault_.load();}
    std::uint64_t epoch() const noexcept {return epoch_.load();}
    std::uint64_t dropped() const noexcept {return dropped_.load();}
private:
    SpscQueue<Packet,8192> queue_;
    std::atomic<std::uint64_t> epoch_{1},dropped_{};
    std::atomic<bool> fault_{};
};
struct Control { ControlKind kind{}; Sample a{}, b{}; std::uint64_t serial{}, performance_token{}; };
struct RealtimeState {
    PlaybackState playback{PlaybackState::stopped};
    Sample sample{};
    std::optional<LoopRange> loop;
    Sample play_start{};
    Sample count_remaining{};
};
// Non-RT range renderer. Graph and all its processors must be independently
// prepared and exclusively owned by the caller for this render, never shared
// with a live device. Output is at config.sample_rate; encoder/resampler is
// downstream. Disk WAVs use bounded offline caches (block <= 8192 frames).
// Callbacks run synchronously on the offline owner, not a UI/RT thread.
// The sink must stage output and publish only after a completed result.
struct OfflineRenderProgress {
    Sample processed{}, total{}, written{}, requested{};
};
struct OfflineRenderCallbacks {
    std::function<void(std::span<const float>)> write_stereo;
    // Called before the first block and after each block. False cancels.
    std::function<bool(const OfflineRenderProgress&)> continue_render{};
};
struct OfflineRenderResult {
    bool completed{};
    Sample frames_written{};
    float peak{};
};
OfflineRenderResult render_master_range(RenderConfig, RenderGraph, Sample begin, Sample end,
                                        const OfflineRenderCallbacks&, OfflineRenderSpeed=OfflineRenderSpeed::fast);
// First stem slice: explicitly selected channels routed directly to Master,
// including terminal buses. Preserve the prepared mix and PDC up to Master
// input; never bake Master processors/fader into individual files. Nonterminal
// channels and hardware-bypass routes are rejected until grouping is defined.
// Selection is by prepared mixer index; sink receives each selected channel in
// request order for the same exact timeline range. Stage all files atomically.
struct OfflineStemRenderCallbacks {
    std::function<void(std::size_t,std::span<const float>)> write_stem;
    std::function<bool(const OfflineRenderProgress&)> continue_render{};
};
// Backward closure of the selected Master routes. Includes main bus inputs
// and nonzero sends feeding any retained channel. Indices remain unchanged.
std::vector<bool> stem_render_dependencies(const RenderGraph&,std::span<const std::size_t>);
OfflineRenderResult render_stem_range(RenderConfig, RenderGraph, Sample begin, Sample end,
                                      std::span<const std::size_t> tracks,
                                      const OfflineStemRenderCallbacks&, OfflineRenderSpeed=OfflineRenderSpeed::fast);
struct StemBlockCapture {
    std::size_t track{};
    std::span<float> stereo;
};
class AudioEngine {
public:
    struct LiveMidi {
        std::uint64_t generation{};std::size_t track{};processing::MidiEvent event;
        std::uint64_t timestamp_ns{};std::uint32_t audition_release_ms{};
        std::uint64_t router_epoch{}; // generated monitor events are scoped to this reset epoch
        bool suppress_monitor{}; // retain the original input in the recorder
        bool record_routed{}; // Bass input: one event for both capture and monitoring
        std::optional<RiffNoteHarmony> riff_source{};
        bool riff_service{};
    };
    // Single non-RT MIDI bridge producer, device callback consumer. No graph access here.
    bool enqueue_live_midi(const LiveMidi& message) noexcept {
        if (live_midi_queue_.push(message)) {
            const auto& e = message.event;
            if (message.track < max_mixer_tracks && e.kind == processing::MidiKind::note_on &&
                e.data2 > 0 && e.channel < 16 && e.data1 < 128 && message.generation == midi_generation()) {
                const auto token = (message.generation << 32) | (((++live_note_serial_ & 0xfffffULL) + 1) << 11) |
                    (static_cast<std::uint64_t>(e.channel) * 128 + e.data1);
                live_note_activity_[message.track].store(token, std::memory_order_relaxed);
            }
            return true;
        }
        ++midi_dropped_;midi_panic_=true;midi_record_fault_=true;return false;
    }
    // Non-destructive: multiple UI views may independently observe the same routed Note On.
    std::uint64_t live_note_activity(std::size_t track) const noexcept {
        if (track >= max_mixer_tracks) return 0;
        const auto token = live_note_activity_[track].load(std::memory_order_relaxed);
        return (token >> 32) == (midi_generation() & 0xffffffffULL) ? token : 0;
    }
    // Message-thread producer only; independent of the driver bridge SPSC. Audition is not recorded.
    bool enqueue_audition_midi(const LiveMidi& event) noexcept {if(audition_midi_queue_.push(event))return true;++midi_dropped_;midi_panic_=true;return false;}
    bool riff_preview_sync_available(std::size_t track,bool stateful=false) const noexcept;
    bool start_riff_preview(std::size_t track,std::vector<PlaybackMidiNote> notes,Sample length,std::vector<PlaybackMidiEvent> controls={},RiffPreviewOptions options={},std::vector<RiffPreviewVariation> variations={}){
        if(options.sync){
            const bool stateful=!controls.empty()||std::ranges::any_of(notes,[](const auto& note){return note.role!=NoteRole::music||note.service;});
            if(!riff_preview_sync_available(track,stateful))return false;
        }
        return riff_preview_.start(track,std::move(notes),length,midi_generation(),std::move(controls),options,last_manual_sent_.load(std::memory_order_acquire),std::move(variations));
    }
    void stop_riff_preview() noexcept{riff_preview_.stop();}
    bool riff_preview_playing() const noexcept{return riff_preview_.playing();}
    RiffPreviewState riff_preview_state() const noexcept{return riff_preview_.state();}
    void midi_panic() noexcept {midi_panic_=true;}
    void midi_overflow() noexcept {++midi_dropped_;midi_panic_=true;midi_record_fault_=true;}
    void midi_input_lost() noexcept {midi_panic_=true;midi_record_fault_=true;}
    std::uint64_t midi_generation() const noexcept {return midi_generation_.load();}
    std::uint64_t midi_router_epoch() const noexcept {return midi_router_epoch_.load(std::memory_order_relaxed);}
    void reset_live_router(bool joint_riff_start=false) noexcept {
        ++midi_router_epoch_;
        if(joint_riff_start)midi_reset_for_joint_riff_=true;
        else midi_panic_=true;
    }
    std::uint64_t midi_dropped() const noexcept {return midi_dropped_.load();}
    AudioEngine();
    ~AudioEngine();
    // Control thread, ONLY while callback/device is stopped; graph/assets stay
    // alive until callback is stopped again. No RT ownership/deallocation.
    // Optional quiescent state retains a stopped/paused position and loop; never autoplay.
    void prepare(RenderConfig, RenderGraph, RealtimeState initial = {});
    // Control owns each handle through cancel/acknowledgement. The callback
    // borrows a raw pointer, swaps only prepared storage, then release-publishes
    // adopted. Retire the outgoing state on control, after acknowledgement (or
    // after the device is stopped and prepare has withdrawn its pending pointer).
    struct PreparedTransition;
    enum class TransitionPhase { prepared, pending, acquired, adopted, acknowledged, cancelled };
    std::shared_ptr<PreparedTransition> prepare_transition(RenderGraph,std::uint64_t expected_token);
    // Clip-only publication: preserves DSP, PDC, mixer, MIDI and transport.
    // All allocation/stream priming is done by the control owner beforehand.
    std::shared_ptr<PreparedTransition> prepare_voice_transition(std::vector<Voice>);
    bool async_clip_transition_available(bool edits_audio, bool edits_midi) const noexcept;
    void swap_voice_transition_stopped(const std::shared_ptr<PreparedTransition>&); // device/producers joined
    void rollback_voice_transition_stopped(const std::shared_ptr<PreparedTransition>&); // failed restart
    // #375: one channel's complete insert chain is replaced at the next device
    // block boundary. Preparation (plugin instantiation, state restore, warm)
    // is control-thread only; the callback swaps prepared storage without
    // allocation, locks, I/O or transport reset. The previous graph stays owned
    // by the caller until acknowledge.
    struct PreparedInsertSwitch;
    struct InsertGraphChange {
        std::size_t track{};
        std::shared_ptr<processing::PreparedGraph> graph;
        bool release_instrument{};
        float instrument_gain{1.f};
        bool instrument_bypass{};
    };
    std::shared_ptr<PreparedInsertSwitch> prepare_insert_switch(std::vector<InsertGraphChange> changes);
    bool stage_insert_switch(const std::shared_ptr<PreparedInsertSwitch>&);
    bool cancel_insert_switch(const std::shared_ptr<PreparedInsertSwitch>&) noexcept;
    TransitionPhase insert_switch_phase(const std::shared_ptr<PreparedInsertSwitch>&) const noexcept;
    bool acknowledge_insert_switch(const std::shared_ptr<PreparedInsertSwitch>&);
    bool stage_transition(const std::shared_ptr<PreparedTransition>&,
                          const std::shared_ptr<PreparedTransition>& supersede = {});
    bool cancel_transition(const std::shared_ptr<PreparedTransition>&) noexcept;
    TransitionPhase transition_phase(const std::shared_ptr<PreparedTransition>&) const noexcept;
    bool acknowledge_transition(const std::shared_ptr<PreparedTransition>&);
    struct PerformanceStatus {std::uint64_t token{},manual_revision{},end_serial{};PerformanceAction action{PerformanceAction::none};bool stalled{};};
    PerformanceStatus performance_status() const noexcept;

    // Device stopped and quiesced. Control-thread rollback ownership, never an RT snapshot.
    RenderGraph stopped_graph() const;
    struct TimingPlan {
        std::uint32_t rate{};TimeMap time;Metronome metronome;
        std::vector<RenderGraph::TempoSegment> tempos;
        std::vector<RenderGraph::MeterSegment> meters;
        std::vector<PreparedTrackAutomation> track_automation;
        std::vector<std::vector<PlaybackMidiNote>> notes;
        std::vector<std::vector<PlaybackMidiEvent>> events;
        std::vector<MidiPlayback> playback,external;
        std::optional<std::vector<Voice>> voices; // optional stopped PCM replacement; swap also rolls back
    };
    TimingPlan prepare_timing(const Project&,std::span<const Id>,bool capture_voices=false,
                              const SmartVoicingRoute* smart_voicing=nullptr,
                              std::span<const double> prelisten_ticks={}) const; // control thread; no mutation
    std::shared_ptr<PreparedTransition> prepare_clip_transition(
        std::optional<std::vector<Voice>>, std::optional<TimingPlan>,
        const std::shared_ptr<PreparedTransition>& prior = {});

    void swap_timing(TimingPlan&,bool midi_only=false); // stopped/joined; MIDI-only retains timing/loop
    // Control thread, only for velocity-only model diffs with unchanged event geometry.
    void publish_midi_velocities(TimingPlan&&);
    bool processing_workers_idle() const noexcept; // control-thread only, no DSP access
    void quiesce() noexcept; // device stopped, before plugin state/editor access
    bool enqueue(Control) noexcept;
    bool enqueue_mix(const MixerUpdate&) noexcept;
    MixerMeters take_meters() noexcept; // one UI consumer; peak hold since previous read
    void prime_streams(Sample); // control thread, before publishing a seek/play
    void prime_loop(std::optional<LoopRange>); // control thread
    // RT entry: supplied interleaved buffers have frames * configured channels.
    // No locks/allocations/I/O/listeners/ProjectStore calls in this function.
    void process(const float* input, float* output, std::uint32_t frames, std::uint32_t input_flags = 0) noexcept;
    // First offline render primitive: caller exclusively owns a prepared engine,
    // with device, ahead producers and live MIDI/control producers stopped.
    // No streams/recording/external MIDI/performance or loop/count-in yet.
    // Caller supplies disjoint buffers; false means discard the entire block.
    // Stereo captures Master after FX/fader, before click/physical output clipping.
    bool render_master_block(std::span<float> device_scratch, std::span<float> stereo,
                             std::span<const StemBlockCapture> stems = {}) noexcept;
    // Backend passes measured callback body duration, on the same audio thread.
    void observe(std::uint64_t duration_ns, std::uint32_t frames, std::uint32_t flags) noexcept;
    RealtimeState state() const; // control-thread bounded coherent mailbox read
    bool try_state(RealtimeState&) const noexcept; // failure leaves caller's snapshot unchanged
    bool anticipation_safe() const noexcept;
    std::uint64_t control_revision() const noexcept;
    Metrics metrics() const;
    void set_profiling(bool) noexcept; // UI/control thread; counters reset only on stopped prepare
    // WAV audition uses the same prepared hardware callback, never an extra device.
    // Prepare/decode and requests are strictly non-RT; playback is lock-free.
    void play_library_preview(const std::filesystem::path&,double fraction=0);
    std::uint64_t play_editor_preview(PreviewRange);
    void release_editor_preview(std::uint64_t generation) noexcept;
    void stop_editor_preview(std::uint64_t generation) noexcept;
    bool editor_preview_active(std::uint64_t generation) const noexcept;
    void stop_library_preview() noexcept;
    struct LibraryPreviewState {bool playing{};float progress{};bool failed{};};
    LibraryPreviewState library_preview_state() const noexcept;
    EngineProfile profile() const noexcept;
    std::vector<std::shared_ptr<processing::PreparedGraph>> profile_graphs() const; // UI only, channel order + legacy + Master
    RenderConfig config() const { return config_; }
    struct CompensationReport {std::vector<std::uint64_t> track_paths;std::uint64_t output{},master{};std::size_t memory_bytes{};};
    const CompensationReport& compensation() const; // prepared, control thread
    const ProcessingDomains& processing_domains() const; // candidate plan, control thread
private:
    friend struct AudioEngineTestAccess; // deterministic stopped-engine mailbox regression
    void process_block(const float*,float*,std::uint32_t,std::uint32_t,float* master_capture = nullptr,
                       std::span<const StemBlockCapture> stems = {}) noexcept;
    // Device consumer only, after project FX; never mixed into speculative packets.
    void mix_library_preview(float*,std::uint32_t,const float* envelope=nullptr,float level=1.f) noexcept;
    Metronome metronome_;
    ClickSettings click_;
    bool count_started_{};
    std::uint64_t record_start_ns_{};
    Sample loop_capture_frames_{}; // device-owned; never wrapped with the playhead
    std::atomic<Sample> published_count_{};
    SpscQueue<LiveMidi,1024> live_midi_queue_;
    SpscQueue<LiveMidi,128> audition_midi_queue_;
    RiffPreview riff_preview_;
    struct AuditionTail {processing::MidiEvent off;std::uint32_t remaining{},fade{};bool active{},pending{};};
    // Callback prepares each track's tail; its channel worker alone advances it, then joins.
    std::array<AuditionTail,max_mixer_tracks> audition_tails_{};
    std::array<std::uint32_t,max_mixer_tracks> audition_live_busy_{};
    std::array<std::bitset<2048>,max_mixer_tracks> audition_live_notes_{};
    std::array<std::bitset<32>,max_mixer_tracks> audition_live_sustain_{};
    std::vector<processing::MidiBuffer> live_midi_buffers_; // allocated only by quiescent prepare
    std::vector<processing::MidiBuffer> chunk_midi_buffers_;
    std::vector<MidiPlayback> midi_playback_;
    std::vector<MidiPlayback> external_playback_;
    struct VelocityUpdate {
        std::vector<MidiPlayback> internal, external;
        std::atomic<bool> retired{};
    };
    std::vector<std::unique_ptr<VelocityUpdate>> velocity_updates_; // control-thread ownership
    std::atomic<VelocityUpdate*> pending_velocity_{};
    void adopt_midi_velocities() noexcept;
    std::array<bool,max_mixer_tracks> external_gate_{};
    std::atomic<std::uint64_t> midi_generation_{},midi_dropped_{};
    std::atomic<std::uint64_t> midi_router_epoch_{1};
    bool routed_monitor_seen_{}; // callback-owned since the last discontinuity
    std::array<std::atomic<std::uint64_t>,max_mixer_tracks> live_note_activity_{};
    std::uint64_t live_note_serial_{}; // single MIDI bridge producer
    std::atomic<bool> midi_panic_{},midi_record_fault_{},midi_reset_for_joint_riff_{};
    LibraryPreviewStream& preview_stream();
    std::unique_ptr<LibraryPreviewStream> library_preview_;
    std::atomic<LibraryPreviewStream*> library_preview_ptr_{nullptr};
    friend class AheadRenderer;
    friend class MixedRenderer;
    MixedRenderer* mixed_owner_{}; // immutable while device runs
    std::array<bool,max_mixer_tracks> domain_owned_{};
    std::array<std::size_t,max_mixer_tracks> domain_edges_{};
    const float* domain_input_{};
    float* domain_output_{};
    std::uint32_t domain_stride_{}, job_base_{};
    std::array<StereoPeak,max_mixer_tracks> domain_meters_{};
    struct PreparedState;
    std::unique_ptr<PreparedState> prepare_state(RenderConfig,RenderGraph,RealtimeState) const;
    void swap_state(PreparedState&,bool keep_device_buffers=false) noexcept;
    struct ControlInfo;
    std::shared_ptr<const ControlInfo> control_info_;
    void refresh_control_info();
    const RenderGraph& control_graph() const noexcept;
    std::atomic<PreparedTransition*> pending_transition_{};
    std::atomic<PreparedInsertSwitch*> pending_insert_switch_{};
    void adopt_insert_switch() noexcept;
    void adopt_voice_transition() noexcept;
    PreparedTransition* acquire_voice_transition() noexcept;
    static bool has_ahead_voice_transition(const PreparedTransition*) noexcept;
    static void swap_ahead_voice_transition(PreparedTransition*,AudioEngine&) noexcept;
    void apply_voice_transition(PreparedTransition*) noexcept;
    static void complete_voice_transition(PreparedTransition*) noexcept;
    void process_span(const float*,float*,std::uint32_t,std::uint32_t) noexcept;
    std::atomic<std::uint64_t> published_performance_token_{},published_manual_revision_{},published_end_serial_{};
    std::atomic<int> published_performance_action_{};
    std::atomic<bool> published_performance_stalled_{};
    std::atomic<std::uint64_t> last_manual_sent_{},last_mix_sent_{};
    std::uint64_t manual_revision_{},performance_end_serial_{};
    PerformanceAction performance_action_{PerformanceAction::none};
    bool performance_arrived_{},performance_stalled_{};
    void resolve_performance() noexcept;
    void jump_performance(Sample) noexcept;
    bool adopt_transition(bool play) noexcept;

    void consume_controls() noexcept;
    bool owns_voice(const Voice& v) const noexcept {return v.mixer_track==no_mixer_track||domain_owned_[v.mixer_track];}
    bool speculative_{}; // changed only while both device and producer are stopped
    AheadRenderer* ahead_owner_{};
    void apply_control(const Control&) noexcept;
    RealtimeState last_render_start_{};
    MixerMeters last_render_meters_{};
    struct MixHead {
        std::array<std::array<float,2>,max_mixer_tracks> gain{},target{},step{};
        std::array<std::array<float,8>,max_mixer_tracks> send{},send_target{},send_step{};
        std::array<float,max_mixer_tracks> gate{},gate_target{},gate_step{};
        float master{1},master_target{1},master_step{};
        std::uint32_t ramp{};
    };
    MixHead last_render_mix_{};
    MixHead mix_head() const noexcept;
    void restore_mix(const MixHead&) noexcept;
    std::atomic<std::uint64_t> control_revision_{};
    std::atomic<std::uint64_t> next_mix_serial_{};
    MixerUpdate last_mix_update_{}; // owned by the processing thread
    std::atomic<bool> anticipation_active_{};
    std::atomic<bool> mixed_anticipation_{};
    std::atomic<std::uint32_t> mixed_fault_reason_{}; // latched until graph preparation
    std::atomic<std::uint32_t> process_buffer_frames_{}, ahead_buffered_frames_{};
    std::atomic<std::uint64_t> ahead_underruns_{},ahead_invalidations_{},ahead_max_process_ns_{};
    std::atomic<std::uint64_t> ahead_memory_bytes_{};
    void publish_delivered(const RealtimeState&,const MixerMeters&) noexcept;
    void rebase_head(const RealtimeState&) noexcept;
    RenderConfig config_;
    RenderGraph graph_;
    struct VoiceIndex;
    std::unique_ptr<VoiceIndex> voice_index_;
    std::unique_ptr<ChannelWorkers> workers_; // joined before graph/plugin storage is replaced
    std::vector<std::vector<std::size_t>> channel_levels_;
    std::vector<std::size_t> mix_levels_;
    std::size_t job_level_{};
    std::uint32_t job_frames_{};
    std::uint32_t job_ramp_{};
    Sample job_position_{};
    bool job_playing_{};
    double job_tempo_{120}, job_quarter_{};
    processing::MeterContext job_meter_{};
    static void channel_job(void*, std::uint32_t) noexcept;
    void process_channel(std::size_t) noexcept;
    std::vector<std::vector<float>> route_contributions_;
    std::vector<std::vector<std::vector<float>>> send_contributions_;
    std::array<std::array<float,2>,max_mixer_tracks> channel_peaks_{};
    std::array<std::uint64_t,max_mixer_tracks> channel_cost_ns_{};
    std::uint64_t scheduler_overhead_ns_{};
    bool measure_channels_{}; // immutable until previous workers are joined
    struct ProfileStorage {
        std::atomic<bool> enabled{};
        std::array<TimingCounter,max_mixer_tracks> device,ahead;
        std::array<TimingCounter,8> device_workers,ahead_workers;
        TimingCounter device_master,ahead_master,device_path,ahead_path;
    };
    std::shared_ptr<ProfileStorage> profile_;
    bool profile_block_{}; // fixed for this callback and its joined jobs
    std::array<std::uint64_t,max_mixer_tracks> profile_duration_{},profile_path_{};
    std::atomic<bool> processing_fault_{};
    std::atomic<std::uint64_t> parallel_batches_{}, worker_timeouts_{};
    CompensationReport compensation_;
    ProcessingDomains domains_;
    struct RoutingPlan;
    RoutingPlan build_routing(const RenderGraph&, const RenderConfig&) const;
    ProcessingDomains compile_domains(const RenderGraph&, const std::vector<std::size_t>&,
        const CompensationReport&, const std::vector<std::uint64_t>&) const;
    std::vector<CompensationDelay> route_delays_;
    std::vector<std::vector<CompensationDelay>> send_delays_;
    CompensationDelay legacy_delay_;
    void reset_compensation() noexcept;
    bool monitor_enabled_{true};
    bool pending_play_anchor_{};
    std::array<bool,max_mixer_tracks> input_monitoring_{};
    std::array<bool,max_mixer_tracks> midi_monitor_release_{}; // device-owned; emit releases after clearing callback MIDI buffers
    std::atomic<Sample> published_play_start_{};
    std::atomic<float> input_peak_{};
    SpscQueue<Control, 64> controls_;
    SpscQueue<MixerUpdate,8> mixer_controls_;
    std::vector<std::vector<float>> track_block_;
    std::uint32_t insert_block_size_{64};
    std::array<std::array<float,2>,max_mixer_tracks> mix_gain_{}, mix_target_{}, mix_step_{};
    std::array<std::array<float,8>,max_mixer_tracks> send_gain_{}, send_target_{}, send_step_{};
    std::array<float,max_mixer_tracks> gate_{}, gate_target_{}, gate_step_{};
    float master_gain_{1}, master_target_{1}, master_step_{};
    std::vector<float> master_envelope_;
    std::vector<float> direct_output_; // prepared, never resized in callback
    std::uint32_t mix_ramp_{};
    std::vector<std::size_t> mix_order_; // source before destination, prepared off RT
    std::array<std::array<std::atomic<float>,2>,max_mixer_tracks+1> meter_peaks_{};
    void set_mix(const MixerUpdate&, bool ramp) noexcept;
    RealtimeState rt_;
    std::optional<Sample> pending_seek_; // RT-owned, coalesces prepared UI seeks
    std::atomic<std::uint64_t> sequence_{};
    std::atomic<Sample> published_sample_{}, published_loop_start_{}, published_loop_end_{};
    std::atomic<int> published_playback_{};
    std::atomic<std::uint64_t> callbacks_{}, input_overflows_{}, input_underflows_{};
    std::atomic<std::uint64_t> output_underflows_{}, output_overflows_{}, deadlines_{};
    std::atomic<std::uint64_t> invalid_blocks_{}, clipped_{}, missing_inputs_{};
    std::atomic<std::uint64_t> disk_underruns_{};
    std::atomic<std::uint64_t> max_ns_{}, measured_{};
    std::atomic<std::uint32_t> min_frames_{}, max_frames_{};
    std::array<std::atomic<std::uint64_t>, 101> load_histogram_{};
    void publish() noexcept;
};
class EngineTransport final : public ITransport {
public:
    EngineTransport(std::shared_ptr<AudioEngine>, Timeline);
    TransportState state() const override;
    void rebind_timeline(Timeline) override;
    void play() override;
    void pause() override;
    void stop() override;
    void seek(Sample sample) override;
    void set_loop(std::optional<LoopRange> loop) override;
    Connection subscribe(std::function<void(const TransportState&)>) override;
    void poll(); // control/UI pump only; audio keeps running if it stalls
private:
    std::shared_ptr<AudioEngine> engine_;
    Timeline timeline_;
    TransportState last_;
    Signal<TransportState> changes_;
    void send(Control);
};
AudioData load_wav(const std::filesystem::path&, std::size_t max_decoded_bytes = 256 * 1024 * 1024);
AudioData open_wav(const std::filesystem::path&, std::size_t preload_bytes = 8 * 1024 * 1024);
AudioData sine_fixture(std::uint32_t rate, std::uint32_t channels, Sample frames, double frequency);
} // namespace mrs::audio
#ifdef _MSC_VER
#pragma warning(pop)
#endif
