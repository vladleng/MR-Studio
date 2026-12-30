#pragma once
#include <mrs/automation.hpp>
#include <atomic>
#include <mrs/profiling.hpp>
#include <array>
#include <bitset>
#include <cstddef>
#include <span>
#include <stdexcept>

namespace mrs::processing {
inline constexpr std::size_t event_capacity = 256;
inline constexpr std::size_t max_nodes = 32;
enum class MidiKind { note_off, note_on, cc, program, pressure, pitch_bend, poly_pressure };
struct MidiEvent {
    std::uint32_t offset{}; // sample offset within the processing block; live ingress targets next callback
    MidiKind kind{MidiKind::note_on};
    std::uint8_t channel{}, data1{}, data2{}; // channel 0..15, MIDI data 0..127
    bool operator==(const MidiEvent&) const = default;
    void validate() const;
};
struct MidiBuffer {
    std::array<MidiEvent,event_capacity> events{};
    std::size_t size{};
    bool push(MidiEvent) noexcept;
    std::span<const MidiEvent> view() const { return {events.data(),size}; }
    void clear() noexcept { size = 0; }
};
struct MidiPort {
    Id id;
    std::string name;
    bool input{}, output{};
};
class IMidiDevice {
public:
    virtual ~IMidiDevice() = default;
    virtual std::vector<MidiPort> ports() const = 0;
    virtual void open(const Id&) = 0;
    virtual void close() noexcept = 0;
    virtual bool connected() const = 0;
    virtual bool receive(MidiEvent&) = 0; // control-thread pump; never an audio callback syscall
    virtual void send(MidiEvent) = 0;
};
class MockMidiDevice final : public IMidiDevice {
public:
    std::vector<MidiPort> ports() const override;
    void open(const Id&) override;
    void close() noexcept override;
    bool connected() const override { return open_; }
    bool receive(MidiEvent&) override;
    void send(MidiEvent) override;
    void inject(MidiEvent);
    const std::vector<MidiEvent>& sent() const { return sent_; }
private:
    bool open_{};
    std::deque<MidiEvent> input_;
    std::vector<MidiEvent> sent_;
};
struct MidiRoute {
    Id source_port, target_node;
    int input_channel{-1}; // -1 all channels
    int output_channel{-1}; // -1 preserve
    int transpose{}; // note numbers only
    bool operator==(const MidiRoute&) const = default;
};
struct ParameterInfo {
    std::uint32_t id{};
    float minimum{}, maximum{1}, initial{};
    bool automatable{true};
    std::string name{};
    bool hidden{};
    std::uint32_t steps{};
    int midi_cc{-1}; // Display metadata only. Negative if unmapped or ambiguous across channels.
};
struct ParameterValue {
    std::uint32_t id{};
    float value{};
    bool operator==(const ParameterValue&) const = default;
};
struct ParameterChange {
    std::uint32_t offset{}, id{};
    float value{};
    bool controller_synced{}; // UI intent is newer than a possibly older audio block.
};
enum class ProcessorFormat { native, vst3 };
struct PluginState {
    static constexpr std::size_t maximum_bytes=16u*1024u*1024u;
    std::string class_id; // VST3 FUID: exactly 32 hexadecimal characters
    std::vector<std::byte> component, controller; // opaque, off-thread ownership
    bool operator==(const PluginState&) const = default;
};
struct NodeState {
    Id id;
    std::string processor_id;
    ProcessorFormat format{ProcessorFormat::native};
    PluginState plugin;
    std::vector<ParameterValue> parameters;
    bool bypass{};
    bool full_bypass{};
    bool operator==(const NodeState&) const = default;
};
struct AudioEdge {
    std::optional<Id> from; // null = engine's mixed playback + monitor input
    Id to;
    float gain{1};
    bool operator==(const AudioEdge&) const = default;
};
struct GraphState {
    Id id;
    std::string patch_name;
    std::vector<NodeState> nodes;
    std::vector<AudioEdge> edges;
    std::vector<Id> outputs; // unity-summed; empty graph is transparent
    std::vector<MidiRoute> midi_routes;
    void validate() const;
    bool operator==(const GraphState&) const = default;
};
struct GraphSnapshot {
    std::shared_ptr<const GraphState> graph;
    std::uint64_t revision{};
    bool can_undo{}, can_redo{};
};
// Application-thread state service injected once into Arrange/Mix/Live.
// Runtime graph preparation/publication is explicit and quiescent, not automatic.
class GraphStore {
public:
    explicit GraphStore(GraphState, std::size_t history_limit = 64);
    GraphSnapshot state() const;
    void replace(GraphState);
    bool undo();
    bool redo();
    Connection subscribe(std::function<void(const GraphSnapshot&)>);
private:
    std::shared_ptr<const GraphState> graph_;
    std::vector<std::shared_ptr<const GraphState>> undo_, redo_;
    std::uint64_t revision_{};
    std::size_t limit_;
    Signal<GraphSnapshot> changes_;
};
struct ProcessConfig {
    std::uint32_t sample_rate{48000}, channels{2}, max_block{8192}, live_latency_budget{128};
    bool instrument{}; // first node receives device-owned live MIDI
    bool offline{}; // prepare new processors for offline processing
    bool freeze_instrument{}; // isolated instrument render, with no audio input
    bool operator==(const ProcessConfig&) const = default;
};
struct MeterContext {int numerator{4},denominator{4};double bar_quarter{};bool valid{};};
struct ProcessBlock {
    std::span<float> audio; // interleaved, in-place, frames * channels
    std::uint32_t frames{}, channels{};
    std::span<const MidiEvent> midi;
    std::span<const ParameterChange> parameters;
    MidiBuffer& midi_output;
    Sample position{};bool playing{};double tempo{120}, quarter{};MeterContext meter{};
};
using ArticulationKeys = std::array<std::bitset<128>,16>;

// Shared ordering for edits from native controls and VST3 performEdit.
// One atomic snapshot prevents mixing the ID of one edit with another timestamp.
inline std::uint64_t parameter_touch(std::uint32_t id) noexcept {
    static std::atomic<std::uint32_t> serial{};
    return (std::uint64_t(++serial)<<32)|id;
}
class IProcessor {
public:
    virtual ~IProcessor() = default;
    virtual std::uint64_t last_touch() const noexcept {return 0;}
    // Per-parameter editor gesture information only; never generated by playback automation.
    virtual std::uint64_t editor_touch(std::uint32_t) const noexcept {return 0;}
    virtual bool editor_touch_active(std::uint32_t) const noexcept {return false;}
    // Audio-thread query of the prepared, channel-specific VST MIDI mapping.
    virtual std::optional<std::uint32_t> mapped_midi_parameter(const MidiEvent&) const noexcept {return std::nullopt;}
    virtual std::vector<ParameterInfo> parameters() const = 0;
    virtual void prepare(ProcessConfig) = 0;
    virtual void restore(const PluginState&) = 0;
    virtual PluginState capture() const = 0; // quiescent/control thread only
    virtual bool set_parameter(std::uint32_t,float) noexcept = 0;
    virtual std::optional<float> parameter_value(std::uint32_t) const noexcept = 0;
    virtual std::uint32_t latency() const noexcept = 0;
    // NON-RT: query the processor after state/parameter restoration.
    virtual std::uint32_t quiescent_latency() const noexcept {return latency();}
    // Non-RT; nullopt means a finite bound is not reported.
    virtual std::optional<std::uint32_t> quiescent_tail() const noexcept {return std::nullopt;}
    virtual bool live_safe() const noexcept = 0;
    // Opt in only when reset_anticipation clears DSP history while retaining parameter
    // targets, device-sized packet rendering is valid, and all external edits are
    // represented in PreparedGraph revisions. Unsupported processors stay direct.
    virtual bool anticipation_safe() const noexcept { return false; }
    virtual void reset_anticipation() noexcept { reset(); }
    virtual void warm() = 0; // off-thread after prepare/restore
    virtual void reset() noexcept = 0;
    virtual void advance_bypass(std::uint32_t) noexcept {} // RT ownership housekeeping; default retains existing bypass
    virtual void process(ProcessBlock) noexcept = 0; // bounded RT implementation required
    virtual bool open_editor(void*,int&,int&) { return false; }
    virtual void close_editor() noexcept {}
    // Controller thread only, before publishing a MIDI input route.
    virtual ArticulationKeys articulation_keys() const { return {}; }
    virtual int take_output_note() noexcept { return -1; } // channel * 128 + pitch, control thread
    virtual bool edited() noexcept { return false; }
    virtual bool failed() const noexcept { return false; }
    // A render can borrow a compatible, active instrument without reconfiguring it.
    virtual bool can_borrow_instrument(bool) const noexcept { return false; }
    virtual std::string_view instrument_name() const noexcept { return {}; }
    // Both lifecycle calls run on the control owner with all DSP quiesced.
    virtual void prepare_instrument_render(OfflineRenderSpeed speed) {
        if(speed==OfflineRenderSpeed::fast)throw std::runtime_error("Offline processing is unsupported");
    }
    virtual void restore_instrument_render() noexcept {}
    virtual bool instrument_recovery_failed() const noexcept { return false; }
    virtual std::string instrument_recovery_detail() const { return {}; } // control owner only
    virtual void begin_instrument_render(OfflineRenderSpeed) noexcept {}
    virtual void end_instrument_render() noexcept {}
    // UI thread only. No controller queries on the render thread.
    virtual bool accepts_control_cc() const {return false;}
    virtual std::optional<std::uint32_t> control_assignment(int,int) {return {};}
    virtual bool control_parameter(std::uint32_t,float) {return false;}
    virtual void sync_controller(std::uint32_t,float) {}
};
using ProcessorFactory = std::function<std::unique_ptr<IProcessor>(const NodeState&)>;
std::unique_ptr<IProcessor> native_factory(const NodeState&);
std::unique_ptr<IProcessor> cab_ir_factory();
PluginState cab_ir_state(const CabIr&);
struct NodeLatency {
    Id id;
    std::uint32_t own{};
    std::uint64_t path{};
    bool live_safe{};
};
struct LatencyReport {
    std::vector<NodeLatency> nodes;
    std::uint64_t output{};
    bool live_safe{true};
    bool parallel_paths_need_compensation{};
    bool compensation_applied{};
};
struct GraphMetrics {
    std::uint64_t dropped_midi{}, dropped_parameters{}, invalid_events{}, output_overflows{}, panics{};
};
struct MidiOutput { std::uint16_t node{}; MidiEvent event; };
struct ReverbImpulse;
class ReverbKernel;
class PreparedGraph {
public:
    // instrument_source requires a stopped device and quiesced DSP owners until
    // this graph is destroyed. Only the matching first instrument is borrowed.
    PreparedGraph(GraphSnapshot, ProcessConfig, ProcessorFactory = native_factory, bool explicit_parameters=false,
                  std::shared_ptr<PreparedGraph> instrument_source={}, OfflineRenderSpeed speed=OfflineRenderSpeed::fast);
    ~PreparedGraph();
    PreparedGraph(const PreparedGraph&) = delete;
    PreparedGraph& operator=(const PreparedGraph&) = delete;
    // Single application-thread producer; buffers refer to the next block.
    bool enqueue_midi(const Id& source_port, MidiEvent);
    bool enqueue_parameter(const Id& node, ParameterChange);
    bool enqueue_parameters(const GraphState&,bool compare_current=false); // atomic bounded parameter/bypass update
    bool stage_reverb(const Id&,const ReverbImpulse&); // NON-RT preparation + bounded handoff
    bool stage_reverb_kernel(const Id&,ReverbKernel&); // NON-RT publication of complete kernel
    std::array<float,2> reverb_levels(const Id&) const;
    bool reverb_switching(const Id&) const; // atomic ownership acknowledgement
    void collect_reverb_retired(); // NON-RT reclamation after DSP acknowledgement
    void collect_reverb_retired(const Id&); // per-node producer; independent loaders may share a graph
    void warm_reverb(const Id&); // NON-RT, graph/device quiescent: activate staged IR, reset history
    std::uint64_t reverb_tail_frames(const Id&) const; // quiescent render-range bound, not PDC
    void panic() noexcept;
    // Device-owned instrument only. Flush release events into discarded audio.
    void release_instrument_notes() noexcept;
    bool borrows_instrument() const noexcept;
    void begin_borrowed_instrument_render(OfflineRenderSpeed); // exclusive, single-use, offline worker
    void end_borrowed_instrument_render() noexcept;
    std::string_view failed_borrowed_instrument() const noexcept;
    std::string_view unrecovered_instrument() const noexcept;
    std::string unrecovered_instrument_detail() const; // control owner only
    void set_instrument_output(float gain,bool bypass) noexcept;
    void adopt_instrument_output(float gain,bool bypass) noexcept;
    void reset_anticipation() noexcept; // single quiescent DSP owner, retain parameter targets
    // Single audio-thread consumer; no allocation, locks or I/O.
    void process(float* interleaved, std::uint32_t frames, Sample position=0,bool playing=false,double tempo=120,double quarter=0,std::span<const MidiEvent> live_midi={},MeterContext meter={},
                 std::span<const audio::PluginEnvelope> automation={}) noexcept;
    bool pop_midi_output(MidiOutput&) noexcept; // single control-thread consumer
    const GraphSnapshot& snapshot() const;
    ProcessConfig config() const;
    const LatencyReport& latency() const;
    GraphMetrics metrics() const noexcept;
    void set_profiling(bool) noexcept;
    std::array<TimingSample,max_nodes> profile() const noexcept; // immutable node order
    GraphState capture() const; // quiescent: reads processor state
    std::uint32_t node_latency(const Id&) const;
    std::optional<std::uint32_t> node_tail(const Id&) const noexcept; // quiescent owner only
    std::uint64_t last_touch(const Id&) const noexcept;
    std::uint64_t editor_touch(const Id&,std::uint32_t) const noexcept;
    bool editor_touch_active(const Id&,std::uint32_t) const noexcept;
    // Control thread publishes a normalized write override; callback reads bounded atomic slots.
    bool set_automation_write(const Id&,std::uint32_t,std::optional<float>) noexcept;
    bool accepts_control_cc(const Id&) const;
    std::optional<std::uint32_t> control_assignment(const Id&,int channel,int cc);
    bool control_parameter(const Id&,std::uint32_t,float);
    std::vector<ParameterInfo> parameter_infos(const Id&) const;
    bool open_editor(const Id&,void*,int&,int&);
    void close_editor(const Id&) noexcept;
    ArticulationKeys articulation_keys(const Id&) const;
    int take_output_note(const Id&) noexcept;
    void close_editors() noexcept;
    void restore_node(const NodeState&); // quiescent: retain processor/editor instance
    // NON-RT, device stopped and workers quiesced. All-or-rollback settings;
    // rollbackFailed means the caller MUST keep the device stopped.
    void restore_settings(const GraphState&, bool& rollbackFailed);
    std::uint64_t instance_identity() const noexcept;
    // NON-RT, every DSP owner stopped/joined. Serial insert chains only;
    // retain node indices, processors, editors and pending parameter queues.
    void reorder_serial(std::span<const Id>, std::span<const NativeInsert> slots = {});
    bool consume_edits() noexcept;
    bool failed() const noexcept;
    bool anticipation_safe() const noexcept;
    std::uint64_t control_revision() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
double eq_response_db(const NativeInsert&, double frequency, std::uint32_t sample_rate);
GraphState insert_graph(std::span<const NativeInsert>);
GraphState demo_graph();
} // namespace mrs::processing
