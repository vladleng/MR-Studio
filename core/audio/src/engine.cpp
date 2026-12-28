#include <mrs/audio.hpp>
#include <mrs/library_preview.hpp>
#include <mrs/midi_recording.hpp>
#include <mrs/smart_voicing.hpp>
#include <mrs/read_ahead.hpp>
#include <mrs/recording.hpp>
#include <mrs/processing.hpp>
#include <mrs/no_denormals.hpp>
#include <mrs/channel_workers.hpp>
#include <mrs/ahead_renderer.hpp>
#include <mrs/mixed_renderer.hpp>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <thread>
#include <type_traits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mrs::audio {
namespace {
std::vector<RenderGraph::MeterSegment> prepare_meters(const TimeMap& map,std::uint32_t rate){
    const Timeline time(map,rate);std::vector<RenderGraph::MeterSegment> result;result.reserve(map.meters.size());
    for(const auto& point:map.meters){const auto tick=time.to_ticks({point.bar,1,0});const auto sample=time.to_samples(tick);if(!result.empty()&&sample<=result.back().sample)throw std::invalid_argument("Meter points must occupy distinct samples");result.push_back({sample,static_cast<double>(tick)/ppq,point.numerator,point.denominator});}return result;
}
}

namespace {
template<class T>
void check_voice_overlap(std::span<const T> items, std::size_t reserved, Sample from, Sample until) {
    if (reserved > max_voices) throw std::invalid_argument("Too many reserved recording voices");
    const auto available = max_voices - reserved;
    if (items.size() <= available) return;
    std::vector<std::pair<Sample, int>> edges;
    for (const auto& item : items) {
        if constexpr (std::is_same_v<T, Clip>) {
            if (item.midi) continue;
        }
        if (item.muted) continue;
        if (item.start < 0 || item.length <= 0 || item.start > max_sample - item.length)
            throw std::invalid_argument("Invalid audio clip range");
        const auto begin = std::max(from, item.start);
        const auto end = std::min(until, item.start + item.length);
        if (begin >= end) continue;
        edges.emplace_back(begin, 1);
        edges.emplace_back(end, -1);
    }
    std::sort(edges.begin(), edges.end()); // End precedes start at the same sample.
    int active{};
    for (const auto& edge : edges) {
        active += edge.second;
        if (active > static_cast<int>(available))
            throw std::invalid_argument("Playback exceeds 128 simultaneous audio voices");
    }
}
}
void validate_voice_capacity(std::span<const Clip> clips, std::size_t reserved, Sample from, Sample until) {
    check_voice_overlap(clips, reserved, from, until);
}
void validate_voice_capacity(std::span<const Voice> voices) { check_voice_overlap(voices, 0, 0, max_sample); }

static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
static_assert(std::atomic<std::size_t>::is_always_lock_free);
static_assert(std::atomic<Sample>::is_always_lock_free);
static_assert(std::atomic<float>::is_always_lock_free);
Sample AudioData::frames() const {
    return file ? file->frame_count : (channels ? static_cast<Sample>(samples.size() / channels) : 0);
}
void AudioData::validate() const {
    if (file) {
        if (!samples.empty() || file->sample_rate != sample_rate || file->channels != channels ||
            sample_rate < 8000 || sample_rate > 768000 || !channels || channels > max_channels || frames() <= 0 || frames() > max_sample)
            throw std::invalid_argument("invalid disk audio asset");
        Sample previous_end{};
        for (const auto& region : file->replacements) {
            if (!region || region->first < previous_end || region->first >= frames() ||
                region->samples.empty() || region->samples.size()%channels ||
                region->samples.size()/channels > static_cast<std::size_t>(frames()-region->first))
                throw std::invalid_argument("invalid regional PCM asset");
            previous_end=region->first+static_cast<Sample>(region->samples.size()/channels);
        }
        return;
    }
    if (sample_rate < 8000 || sample_rate > 768000 || channels == 0 || channels > max_channels ||
        samples.empty() || samples.size() % channels != 0 || frames() > max_sample)
        throw std::invalid_argument("invalid audio asset");
    for (const auto sample : samples)
        if (!std::isfinite(sample)) throw std::invalid_argument("non-finite audio sample");
}
AudioEngine::AudioEngine() { prepare(RenderConfig{}, {}); }
AudioEngine::~AudioEngine() {
    library_preview_ptr_.store(nullptr,std::memory_order_release);
    library_preview_.reset(); // device must have stopped before engine destruction
    workers_.reset();
}
LibraryPreviewStream& AudioEngine::preview_stream() {
    if(!library_preview_){
        auto instance=std::make_unique<LibraryPreviewStream>();
        library_preview_ptr_.store(instance.get(),std::memory_order_release);
        library_preview_=std::move(instance);
    }
    return *library_preview_;
}
void AudioEngine::play_library_preview(const std::filesystem::path& path,double fraction) {
    preview_stream().play(path,config_.sample_rate,fraction);
}
std::uint64_t AudioEngine::play_editor_preview(PreviewRange range) {
    if(!range.camera_audio&&state().playback==PlaybackState::playing)return 0;
    return preview_stream().play(std::move(range),config_.sample_rate);
}
void AudioEngine::release_editor_preview(std::uint64_t gen) noexcept {
    if(editor_preview_active(gen))library_preview_->release(gen);
}
void AudioEngine::stop_editor_preview(std::uint64_t gen) noexcept {
    if(editor_preview_active(gen))library_preview_->stop();
}
bool AudioEngine::editor_preview_active(std::uint64_t gen) const noexcept {
    return library_preview_&&library_preview_->active(gen);
}
void AudioEngine::stop_library_preview() noexcept {
    if(library_preview_)library_preview_->stop();
}
AudioEngine::LibraryPreviewState AudioEngine::library_preview_state() const noexcept {
    if(!library_preview_)return {};
    const auto state=library_preview_->status();
    return {state.playing,state.progress,state.failed};
}
void AudioEngine::mix_library_preview(float* output,std::uint32_t frames,const float* envelope,float level) noexcept {
    if(auto* preview=library_preview_ptr_.load(std::memory_order_acquire)){
        // The ahead consumer must only use its delivered head (see AheadRenderer).
        if(!speculative_&&(rt_.playback==PlaybackState::playing||rt_.count_remaining))preview->cancel_editor();
        preview->mix(output,frames,config_.output_channels,
            graph_.recordings.empty()&&graph_.midi_recordings.empty(),
            graph_.master_outputs,envelope,level);
    }
}
bool AudioEngine::riff_preview_sync_available(std::size_t track,bool /*stateful*/) const noexcept {
    const auto& graph=control_graph();
    // Admission is about the route, not the contents of the entire project.
    // The device scheduler checks actual sounding events in each preview window.
    return !graph.performance&&graph.recordings.empty()&&graph.midi_recordings.empty()&&
        track<graph.live_midi.size()&&graph.live_midi[track]&&track<graph.inserts.size()&&graph.inserts[track]&&
        track<graph.midi_events.size()&&track<graph.midi_notes.size();
}
bool AudioEngine::processing_workers_idle() const noexcept {return !workers_||workers_->idle();}
void AudioEngine::quiesce() noexcept {
    stop_library_preview();stop_riff_preview();
    if(workers_)workers_->quiesce();
    if(graph_.external_midi)graph_.external_midi->panic();
}
void AudioEngine::channel_job(void* context,std::uint32_t index) noexcept {
    auto& engine=*static_cast<AudioEngine*>(context);
    const auto track=engine.channel_levels_[engine.job_level_][index];
    engine.process_channel(track);
}
void AudioEngine::process_channel(std::size_t t) noexcept {
    const auto started=(measure_channels_||profile_block_)?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    const bool owned=domain_owned_[t];
    const auto* envelope=owned&&job_playing_&&t<graph_.track_automation.size()?&graph_.track_automation[t]:nullptr;
    if(owned&&!graph_.inserts.empty()&&graph_.inserts[t])graph_.inserts[t]->process(track_block_[t].data(),job_frames_,job_position_,job_playing_,job_tempo_,job_quarter_,chunk_midi_buffers_[t].view(),job_meter_,
        envelope?std::span<const PluginEnvelope>(envelope->plugins):std::span<const PluginEnvelope>{});
    channel_peaks_[t]=owned?std::array<float,2>{}:std::array<float,2>{domain_meters_[t].left,domain_meters_[t].right};
    AutomationCursor volume,pan;
    std::array<AutomationCursor,8> sendCurves{};
    if(envelope){
        for(std::size_t j=0;j<graph_.sends[t].size();++j)
            if(!last_mix_update_.send_bypass[t][j]&&!(last_mix_update_.automation_write[t]&(4u<<j)))sendCurves[j]=AutomationCursor(envelope->sends[j],job_position_,TrackAutomationTarget::send);
        const auto& lane=graph_.track_automation[t];
        if(!(last_mix_update_.automation_write[t]&1u))volume=AutomationCursor(lane.volume,job_position_);
        if(!(last_mix_update_.automation_write[t]&2u))pan=AutomationCursor(lane.pan,job_position_,TrackAutomationTarget::pan);
    }
    for(std::uint32_t local=0;local<job_frames_;++local) {
        const auto at=static_cast<std::size_t>(local)*config_.output_channels;
        auto& tail=audition_tails_[t];const float auditionGain=owned&&tail.active?std::min(1.f,static_cast<float>(tail.remaining)/std::max(1U,tail.fade)):1.f;
        if (owned && tail.active && tail.remaining)
          --tail.remaining;
        if (owned && audition_live_busy_[t])
          --audition_live_busy_[t];
        auto coefficients=mix_gain_[t];
        if(volume.active()||pan.active()){
            const auto manual=std::max(coefficients[0],coefficients[1]);
            const auto level=volume.active()?gate_[t]*volume.value(job_position_+local):manual;
            const auto balance=pan.active()?pan.value(job_position_+local):(manual>1e-10f?(coefficients[1]-coefficients[0])/manual:last_mix_update_.tracks[t].pan);
            coefficients={level*(1.f-std::max(0.f,balance)),level*(1.f+std::min(0.f,balance))};
        }
        for(std::uint32_t c=0;c<config_.output_channels;++c) {
            track_block_[t][at+c]*=auditionGain;
            const auto sample=track_block_[t][at+c]*coefficients[c%2];
            const auto boundary=[&](std::size_t edge){return domain_input_?domain_input_[edge*static_cast<std::size_t>(domain_stride_)*config_.output_channels+static_cast<std::size_t>(job_base_+local)*config_.output_channels+c]:0.f;};
            route_contributions_[t][at+c]=owned?route_delays_[t].sample(sample,c):boundary(domain_edges_[t]);
            for(std::size_t j=0;j<graph_.sends[t].size();++j) {
                const auto& send=graph_.sends[t][j];
                send_contributions_[t][j][at+c]=owned?send_delays_[t][j].sample((send.pre_fader?track_block_[t][at+c]*gate_[t]:sample)*(sendCurves[j].active()?sendCurves[j].value(job_position_+local):send_gain_[t][j]),c):boundary(domain_edges_[t]+1+j);
            }
            if(owned&&c<2)channel_peaks_[t][c]=std::max(channel_peaks_[t][c],std::abs(sample));
        }
        if(local<job_ramp_) {
            for(std::size_t c=0;c<2;++c)mix_gain_[t][c]+=mix_step_[t][c];
            gate_[t]+=gate_step_[t];
            for(std::size_t j=0;j<graph_.sends[t].size();++j)send_gain_[t][j]+=send_step_[t][j];
            if(local+1==job_ramp_){mix_gain_[t]=mix_target_[t];gate_[t]=gate_target_[t];send_gain_[t]=send_target_[t];}
        }
    }
    if(profile_block_){const auto ns=elapsed_ns(started);profile_duration_[t]=ns;
        auto& channels=speculative_?profile_->ahead:profile_->device;channels[t].record(ns,job_frames_);
        auto& participants=speculative_?profile_->ahead_workers:profile_->device_workers;participants[ChannelWorkers::participant()].record(ns,job_frames_);}
    if(measure_channels_){const auto elapsed=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count())/job_frames_;
        channel_cost_ns_[t]=channel_cost_ns_[t]?(channel_cost_ns_[t]*3+elapsed)/4:elapsed;}
}
void AudioEngine::reset_compensation() noexcept {legacy_delay_.reset();for(std::size_t t=0;t<route_delays_.size();++t)if(domain_owned_[t]){route_delays_[t].reset();for(auto& delay:send_delays_[t])delay.reset();}}
ProcessingDomains AudioEngine::compile_domains(const RenderGraph& graph,
    const std::vector<std::size_t>& order, const CompensationReport& compensation,
    const std::vector<std::uint64_t>& arrivals) const {
    using D = ProcessingDomains;
    D plan;
    plan.channels.resize(graph.mixer.size());
    if(!graph.editor_renderers.empty())plan.master.reasons|=D::live_input;
    for(const auto& voice:graph.voices)if(voice.renderer){if(voice.mixer_track==no_mixer_track)plan.master.reasons|=D::unsupported_processor;else plan.channels[voice.mixer_track].reasons|=D::unsupported_processor;}
    for(std::size_t t=0;t<graph.external_midi_tracks.size();++t)if(graph.external_midi_tracks[t])plan.channels[t].reasons|=D::unsupported_processor;
    for(std::size_t t=0;t<graph.live_midi.size();++t)if(graph.live_midi[t])plan.channels[t].reasons|=D::live_input;
    for(std::size_t t=0;t<graph.midi_notes.size();++t)if(!graph.midi_notes[t].empty())plan.channels[t].reasons|=D::unsupported_processor;
    plan.raw_capture = !graph.recordings.empty()||!graph.midi_recordings.empty();
    for(std::size_t t=0;t<graph.midi_events.size();++t)if(!graph.midi_events[t].empty())plan.channels[t].reasons|=D::unsupported_processor;
    plan.monitoring_compensation_frames = graph.monitor.empty()&&std::none_of(graph.live_midi.begin(),graph.live_midi.end(),[](bool v){return v;}) ? 0 : compensation.output;
    const auto unsupported = [](const auto& chain) { return chain && !chain->anticipation_safe(); };
    if (unsupported(graph.processors) || unsupported(graph.master_inserts))
        plan.master.reasons |= D::unsupported_processor;
    for (std::size_t t = 0; t < graph.inserts.size(); ++t)
        if (unsupported(graph.inserts[t])) plan.channels[t].reasons |= D::unsupported_processor;
    // Reserve ALL prepared input routes, even disabled ones. Monitor/mixer
    // toggles must not migrate a running plugin or its PDC history between owners.
    for (const auto& input : graph.monitor) {
        const auto t = input.mixer_track != no_mixer_track ? input.mixer_track : graph.monitor_track;
        if (t == no_mixer_track) plan.master.reasons |= D::live_input;
        else plan.channels[t].reasons |= D::live_input;
    }
    for (const auto t : order) {
        auto& channel = plan.channels[t];
        channel.owner = channel.reasons ? D::Owner::device : D::Owner::ahead;
        const auto propagate = [&](std::size_t destination) {
            plan.channels[destination].reasons |= channel.reasons;
        };
        if (graph.outputs[t] != no_mixer_track) propagate(graph.outputs[t]);
        else if (graph.hardware_outputs[t].empty()) plan.master.reasons |= channel.reasons;
        for (const auto& send : graph.sends[t]) propagate(send.destination);
    }
    plan.master.owner = plan.master.reasons ? D::Owner::device : D::Owner::ahead;
    const auto master_input = compensation.output - compensation.master;
    for (const auto t : order) {
        if (plan.channels[t].owner != D::Owner::ahead) continue;
        const auto dest = graph.outputs[t];
        if (!graph.hardware_outputs[t].empty())
            plan.merges.push_back({t, no_mixer_track, 0, D::MergeKind::hardware,
                compensation.output - compensation.track_paths[t]});
        else if (dest == no_mixer_track) {
            if (plan.master.owner == D::Owner::device)
                plan.merges.push_back({t, no_mixer_track, 0, D::MergeKind::master,
                    master_input - compensation.track_paths[t]});
        } else if (plan.channels[dest].owner == D::Owner::device)
            plan.merges.push_back({t, dest, 0, D::MergeKind::main,
                arrivals[dest] - compensation.track_paths[t]});
        for (std::size_t j = 0; j < graph.sends[t].size(); ++j) {
            const auto destination = graph.sends[t][j].destination;
            if (plan.channels[destination].owner == D::Owner::device)
                plan.merges.push_back({t, destination, j, D::MergeKind::send,
                    arrivals[destination] - compensation.track_paths[t]});
        }
    }
    if (plan.master.owner == D::Owner::ahead)
        plan.merges.push_back({no_mixer_track, no_mixer_track, 0, D::MergeKind::master_output, 0});
    else if (std::any_of(graph.voices.begin(), graph.voices.end(), [](const auto& voice) {
        return voice.mixer_track == no_mixer_track && !voice.routes.empty();
    }))
        plan.merges.push_back({no_mixer_track, no_mixer_track, 0, D::MergeKind::legacy, master_input});
    return plan;
}
RenderGraph AudioEngine::stopped_graph() const {
    if(speculative_||mixed_owner_)throw std::logic_error("quiesce the device before capturing its graph");
    auto copy=graph_;copy.click=click_;return copy;
}
// A balanced tree over clip starts, augmented with the latest end in each
// subtree. Queries are independent of the previous block (including after a
// seek, loop wrap or graph handoff).
struct AudioEngine::VoiceIndex {
    struct Interval {
        Sample start, end, latest_end;
        std::size_t voice;
    };
    std::vector<Interval> intervals;
    std::vector<std::size_t> active; // one slot per indexed voice, even for dense blocks

    explicit VoiceIndex(std::span<const Voice> voices) {
        for (std::size_t i = 0; i < voices.size(); ++i) {
            const auto& voice = voices[i];
            if (!voice.muted)
                intervals.push_back({voice.start, voice.start + voice.length, 0, i});
        }
        std::sort(intervals.begin(), intervals.end(), [](const auto& a, const auto& b) {
            return a.start < b.start;
        });
        prepare_ends(intervals);
        active.resize(intervals.size());
    }

    std::span<const std::size_t> intersect(Sample first, Sample end) noexcept {
        std::size_t count{};
        if (first < end) collect(intervals, first, end, count);
        // Keep the original accumulation order, including ties on clip start.
        auto selected = std::span(active).first(count);
        std::sort(selected.begin(), selected.end());
        return selected;
    }

private:
    static Sample prepare_ends(std::span<Interval> tree) noexcept {
        if (tree.empty()) return 0;
        const auto middle = tree.size() / 2;
        auto& root = tree[middle];
        root.latest_end = std::max({root.end, prepare_ends(tree.first(middle)),
                                    prepare_ends(tree.subspan(middle + 1))});
        return root.latest_end;
    }

    void collect(std::span<const Interval> tree, Sample first, Sample end, std::size_t& count) noexcept {
        if (tree.empty()) return;
        const auto middle = tree.size() / 2;
        const auto& root = tree[middle];
        if (root.latest_end <= first) return;
        collect(tree.first(middle), first, end, count);
        if (root.start >= end) return;
        if (root.end > first) active[count++] = root.voice;
        collect(tree.subspan(middle + 1), first, end, count);
    }
};
struct AudioEngine::PreparedState {
    Metronome metronome_{};
    ClickSettings click_{};
    RenderConfig config_{};
    RenderGraph graph_{};
    std::unique_ptr<VoiceIndex> voice_index_;
    std::vector<processing::MidiBuffer> live_midi_buffers_{};
    std::vector<processing::MidiBuffer> chunk_midi_buffers_{};
    std::vector<MidiPlayback> midi_playback_{};
    std::vector<MidiPlayback> external_playback_{};
    std::vector<std::size_t> mix_levels_{};
    std::vector<std::vector<std::size_t>> channel_levels_{};
    CompensationReport compensation_{};
    std::vector<CompensationDelay> route_delays_{};
    std::vector<std::vector<CompensationDelay>> send_delays_{};
    CompensationDelay legacy_delay_{};
    ProcessingDomains domains_{};
    std::vector<float> master_envelope_{};
    std::vector<float> direct_output_{};
    std::uint32_t insert_block_size_{};
    std::vector<std::vector<float>> track_block_{};
    std::vector<std::vector<float>> route_contributions_{};
    std::vector<std::vector<std::vector<float>>> send_contributions_{};
    std::vector<std::size_t> mix_order_{};
    std::uint64_t scheduler_overhead_ns_{};
    bool measure_channels_{};
    std::unique_ptr<ChannelWorkers> workers_{};
    RealtimeState initial;
};
struct AudioEngine::ControlInfo {
    // Voice-only copies share this identity; a full/timing prepare replaces it.
    std::shared_ptr<const unsigned char> generation=std::make_shared<const unsigned char>();
    RenderGraph graph;
    CompensationReport compensation;
    ProcessingDomains domains;
    std::uint32_t workers{1},scheduled{};
    std::uint64_t overhead{};
    explicit ControlInfo(const PreparedState& state):graph(state.graph_),compensation(state.compensation_),domains(state.domains_),
        workers(state.workers_?state.workers_->count()+1:1),scheduled(state.workers_?state.workers_->audio_scheduled():0),overhead(state.scheduler_overhead_ns_){}
    explicit ControlInfo(const AudioEngine& engine):graph(engine.graph_),compensation(engine.compensation_),domains(engine.domains_),
        workers(engine.workers_?engine.workers_->count()+1:1),scheduled(engine.workers_?engine.workers_->audio_scheduled():0),overhead(engine.scheduler_overhead_ns_){}
};
struct AudioEngine::PreparedInsertSwitch {
    std::vector<InsertGraphChange> changes; // new graphs; adopt the previous ones on swap
    std::vector<std::shared_ptr<processing::PreparedGraph>> previous; // expected current graphs
    CompensationReport compensation;
    std::vector<CompensationDelay> route_delays;
    std::vector<std::vector<CompensationDelay>> send_delays;
    CompensationDelay legacy_delay;
    ProcessingDomains domains;
    std::shared_ptr<const ControlInfo> info;
    std::atomic<TransitionPhase> phase{TransitionPhase::prepared};
};
struct AudioEngine::RoutingPlan {
    std::vector<std::size_t> order, levels;
    std::vector<std::vector<std::size_t>> channel_levels;
    CompensationReport compensation;
    std::vector<CompensationDelay> route_delays;
    std::vector<std::vector<CompensationDelay>> send_delays;
    CompensationDelay legacy_delay;
    ProcessingDomains domains;
    std::uint32_t insert_block_size{};
};
struct AudioEngine::PreparedTransition {
    std::unique_ptr<PreparedState> next;
    bool voices_only{};
    std::optional<std::vector<Voice>> voices;
    std::optional<std::vector<Voice>> ahead_voices; // prepared separately for the mixed producer
    std::unique_ptr<VoiceIndex> voice_index;
    std::unique_ptr<VoiceIndex> ahead_voice_index;
    std::optional<TimingPlan> timing;
    std::array<bool,max_mixer_tracks> notes_changed{}, events_changed{};
    std::shared_ptr<const ControlInfo> previous_info;
    std::shared_ptr<const ControlInfo> info;
    std::uint64_t expected{},mix{};
    std::atomic<TransitionPhase> phase{TransitionPhase::prepared};
};
const RenderGraph& AudioEngine::control_graph() const noexcept{return control_info_?control_info_->graph:graph_;}
void AudioEngine::refresh_control_info(){control_info_=std::make_shared<ControlInfo>(*this);}
const AudioEngine::CompensationReport& AudioEngine::compensation() const{return control_info_?control_info_->compensation:compensation_;}
const ProcessingDomains& AudioEngine::processing_domains() const{return control_info_?control_info_->domains:domains_;}
std::shared_ptr<AudioEngine::PreparedTransition> AudioEngine::prepare_transition(RenderGraph graph,std::uint64_t expected_token){
    const auto& current=control_graph();
    const auto sourceOnly=[](const RenderGraph& value){return value.recordings.empty()&&value.midi_recordings.empty()&&value.monitor.empty()&&value.editor_renderers.empty()&&
        std::none_of(value.live_midi.begin(),value.live_midi.end(),[](bool v){return v;})&&
        std::none_of(value.external_midi_tracks.begin(),value.external_midi_tracks.end(),[](bool v){return v;})&&
        std::none_of(value.voices.begin(),value.voices.end(),[](const auto& v){return static_cast<bool>(v.renderer);});};
    if(!current.performance || expected_token!=current.performance_token || !graph.performance || !graph.performance_token ||
        graph.performance->mode==PerformanceMode::skip || !sourceOnly(current)||!sourceOnly(graph)||current.master_outputs!=graph.master_outputs)
        throw std::invalid_argument("Automatic handoff requires prepared Playback/Cue graph with stable device routes");
    auto result=std::make_shared<PreparedTransition>();result->expected=expected_token;result->mix=last_mix_sent_.load(std::memory_order_acquire);
    result->next=prepare_state(config_,std::move(graph),{});result->info=std::make_shared<ControlInfo>(*result->next);return result;
}
std::shared_ptr<AudioEngine::PreparedInsertSwitch> AudioEngine::prepare_insert_switch(
    std::vector<InsertGraphChange> changes) {
    const auto& current=control_graph();
    if(changes.empty())throw std::invalid_argument("insert switch requires at least one channel");
    auto next=current;
    auto result=std::make_shared<PreparedInsertSwitch>();
    for(auto& change:changes) {
        if(change.track>=current.inserts.size())
            throw std::invalid_argument("insert switch track is outside the mixer");
        if(change.graph) {
            const auto chain=change.graph->config();
            if(chain.sample_rate!=config_.sample_rate||chain.channels!=config_.output_channels)
                throw std::invalid_argument("insert switch config differs from the device");
            if(config_.processing_block&&chain.max_block<config_.processing_block)
                throw std::invalid_argument("insert switch block size is below the device block");
        }
        for(const auto& earlier:result->changes)
            if(earlier.track==change.track)
                throw std::invalid_argument("insert switch repeats a channel");
        if(change.release_instrument) {
            const auto& prior=current.inserts[change.track];
            if((prior&&(!prior->config().instrument||prior->anticipation_safe()))||
               !change.graph||!change.graph->config().instrument||change.graph->anticipation_safe())
                throw std::invalid_argument("Live instrument release requires device-owned chains");
        }
        result->previous.push_back(current.inserts[change.track]);
        result->changes.push_back(std::move(change));
    }
    for(auto& change:result->changes)next.inserts[change.track]=change.graph;
    auto routing=build_routing(next,config_);
    if(routing.insert_block_size!=insert_block_size_)
        throw std::invalid_argument("insert switch changes the prepared block size; use a stopped load");
    result->compensation=std::move(routing.compensation);
    result->route_delays=std::move(routing.route_delays);
    result->send_delays=std::move(routing.send_delays);
    result->legacy_delay=std::move(routing.legacy_delay);
    result->domains=std::move(routing.domains);
    auto info=control_info_?std::make_shared<ControlInfo>(*control_info_):std::make_shared<ControlInfo>(*this);
    info->graph=std::move(next);info->compensation=result->compensation;info->domains=result->domains;
    result->info=std::move(info);
    if(profile_)for(const auto& change:result->changes)
        if(change.graph)change.graph->set_profiling(profile_->enabled.load(std::memory_order_relaxed));
    return result;
}
bool AudioEngine::stage_insert_switch(const std::shared_ptr<PreparedInsertSwitch>& next) {
    if(!next||next->phase.load(std::memory_order_acquire)!=TransitionPhase::prepared)return false;
    const auto& current=control_graph();
    if(next->changes.size()!=next->previous.size())return false;
    for(std::size_t i=0;i<next->changes.size();++i)
        if(next->changes[i].track>=current.inserts.size()||
           current.inserts[next->changes[i].track]!=next->previous[i])return false;
    if(pending_transition_.load(std::memory_order_acquire)!=nullptr||
       (mixed_owner_&&mixed_owner_->clip_transition_active()))return false;
    auto phase=TransitionPhase::prepared;
    if(!next->phase.compare_exchange_strong(phase,TransitionPhase::pending))return false;
    PreparedInsertSwitch* empty{};
    if(!pending_insert_switch_.compare_exchange_strong(empty,next.get(),std::memory_order_release)) {
        next->phase.store(TransitionPhase::prepared,std::memory_order_release);
        return false;
    }
    return true;
}
bool AudioEngine::cancel_insert_switch(const std::shared_ptr<PreparedInsertSwitch>& next) noexcept {
    if(!next)return true;
    auto* pointer=next.get();
    if(pending_insert_switch_.compare_exchange_strong(pointer,nullptr,std::memory_order_acq_rel)) {
        next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
        return true;
    }
    auto phase=TransitionPhase::prepared;
    if(next->phase.compare_exchange_strong(phase,TransitionPhase::cancelled))return true;
    phase=next->phase.load(std::memory_order_acquire);
    return phase==TransitionPhase::cancelled||phase==TransitionPhase::acknowledged;
}
AudioEngine::TransitionPhase AudioEngine::insert_switch_phase(const std::shared_ptr<PreparedInsertSwitch>& next) const noexcept {
    return next?next->phase.load(std::memory_order_acquire):TransitionPhase::cancelled;
}
bool AudioEngine::acknowledge_insert_switch(const std::shared_ptr<PreparedInsertSwitch>& next) {
    if(!next||next->phase.load(std::memory_order_acquire)!=TransitionPhase::adopted)return false;
    if(!control_info_||!next->info||control_info_->generation!=next->info->generation) {
        // A full prepare replaced the control graph while this switch was in
        // flight; publishing the old view would resurrect retired graphs.
        next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
        return false;
    }
    control_info_=next->info;
    next->phase.store(TransitionPhase::acknowledged,std::memory_order_release);
    return true;
}
bool AudioEngine::async_clip_transition_available(bool /*edits_audio*/,bool edits_midi) const noexcept {
    const bool mixed=mixed_anticipation_.load(std::memory_order_acquire);
    if(edits_midi&&!mixed&&anticipation_active_.load(std::memory_order_acquire))return false;
    RealtimeState head;
    return !processing_fault_.load()&&try_state(head)&&!head.count_remaining;
}
std::shared_ptr<AudioEngine::PreparedTransition> AudioEngine::prepare_voice_transition(std::vector<Voice> voices){
    return prepare_clip_transition(std::move(voices),std::nullopt);
}
std::shared_ptr<AudioEngine::PreparedTransition> AudioEngine::prepare_clip_transition(
    std::optional<std::vector<Voice>> edited_voices, std::optional<TimingPlan> timing,
    const std::shared_ptr<PreparedTransition>& prior)
{
    const auto& old=control_graph();
    RealtimeState head;
    if(!try_state(head)||head.count_remaining||old.performance||
       old.recording||!old.recordings.empty()||!old.midi_recordings.empty())
        throw std::logic_error("Clip publication requires Studio playback without capture");
    if(edited_voices&&(!old.editor_renderers.empty()||
       std::any_of(old.voices.begin(),old.voices.end(),[](const auto& v){return bool(v.renderer); })))
        throw std::logic_error("Clip publication cannot replace ARA voices");
    auto result=std::make_shared<PreparedTransition>();
    result->voices_only=true;
    result->expected=old.performance_token;
    result->previous_info=control_info_?control_info_:std::make_shared<ControlInfo>(*this);
    auto info=std::make_shared<ControlInfo>(*result->previous_info);
    const auto previous=prior&&prior->info->generation==info->generation?prior->info.get():nullptr;
    if(timing){
        if(timing->rate!=config_.sample_rate||timing->time!=old.click_time||timing->notes.size()!=old.mixer.size()||
           timing->events.size()!=old.mixer.size()||timing->playback.size()!=old.mixer.size()||
           timing->external.size()!=old.mixer.size())
            throw std::logic_error("Clip publication requires unchanged MIDI routing and timing");
        for(std::size_t t=0;t<old.mixer.size();++t){
            result->notes_changed[t]=old.midi_notes[t]!=timing->notes[t]||
                (previous&&previous->graph.midi_notes[t]!=timing->notes[t]);
            result->events_changed[t]=old.midi_events[t]!=timing->events[t]||
                (previous&&previous->graph.midi_events[t]!=timing->events[t]);
            if((result->notes_changed[t]||result->events_changed[t])&&mixed_anticipation_.load(std::memory_order_acquire)&&
               info->domains.channels[t].owner!=ProcessingDomains::Owner::device)
                return {}; // Moving a MIDI lane between owners requires joined producers.
        }
        info->graph.midi_notes=timing->notes;
        info->graph.midi_events=timing->events;
        result->timing=std::move(timing);
    }
    result->info=info;
    const auto prepare_indexes=[&]{
        if(!result->voices)return;
        result->voice_index=std::make_unique<VoiceIndex>(*result->voices);
        if(!mixed_anticipation_.load(std::memory_order_acquire))return;
        auto& filtered=result->ahead_voices.emplace();
        filtered.reserve(result->voices->size());
        for(const auto& voice:*result->voices)
            if(voice.mixer_track!=no_mixer_track&&info->domains.channels[voice.mixer_track].owner==ProcessingDomains::Owner::ahead)
                filtered.push_back(voice);
        result->ahead_voice_index=std::make_unique<VoiceIndex>(filtered);
    };
    if(!edited_voices){
        // A MIDI edit can supersede an unconsumed audio edit. Carry its PCM
        // mapping forward without opening files or touching stream cursors.
        if(previous&&prior->voices){
            result->voices=previous->graph.voices;
            info->graph.voices=*result->voices;
        }
        prepare_indexes();
        return result;
    }
    auto& voices=*edited_voices;
    validate_voice_capacity(voices);
    std::vector<bool> used(old.voices.size());std::size_t disk_bytes{}, disk_readers{};
    for(auto& voice:voices){
        if(!voice.asset||voice.renderer||voice.asset->sample_rate!=config_.sample_rate||voice.mixer_track>=old.mixer.size()||
           voice.start<0||voice.length<=0||voice.start>max_sample-voice.length||voice.source_offset<0||
           voice.source_offset>voice.asset->frames()||voice.length>voice.asset->frames()-voice.source_offset||
           voice.fade_in<0||voice.fade_out<0||voice.fade_in>voice.length||voice.fade_out>voice.length||!voice.fade_curves.valid())
            throw std::invalid_argument("Invalid edited audio voice");
        if(std::none_of(old.voices.begin(),old.voices.end(),[&](const auto& v){return v.asset==voice.asset;}))voice.asset->validate();
        for(const auto& route:voice.routes)if(route.source_channel>=voice.asset->channels||route.output_channel>=config_.output_channels||!std::isfinite(route.gain))
            throw std::invalid_argument("Invalid edited voice route");
        voice.stream.reset();
        if(voice.asset->file){
            if (++disk_readers > max_disk_readers) throw std::invalid_argument("Disk playback exceeds 128 prepared readers");
            disk_bytes+=ReadAhead::pages*static_cast<std::size_t>(ReadAhead::page_frames)*voice.asset->channels*sizeof(float);
            if(disk_bytes>256ull*1024*1024)throw std::invalid_argument("Disk voice memory budget exceeded (256 MiB)");
            for(std::size_t i=0;i<old.voices.size();++i){const auto& v=old.voices[i];
                if(!used[i]&&v.asset==voice.asset&&v.mixer_track==voice.mixer_track&&v.start==voice.start&&v.source_offset==voice.source_offset&&v.length==voice.length&&v.stream){voice.stream=v.stream;used[i]=true;break;}}
            if(!voice.stream){voice.stream=std::make_shared<ReadAhead>(voice.asset->file);
                voice.stream->prime(voice.source_offset+std::clamp(head.sample-voice.start,Sample{0},voice.length-1));
                if(head.loop&&head.loop->start<voice.start+voice.length&&head.loop->end>voice.start){const auto source=voice.source_offset+std::max(Sample{0},head.loop->start-voice.start);voice.stream->loop(source);voice.stream->prime(source);}}
        }
    }
    info->graph.voices=voices;
    result->voices=std::move(edited_voices);
    prepare_indexes();
    return result;
}
void AudioEngine::swap_voice_transition_stopped(const std::shared_ptr<PreparedTransition>& next){
    if(!next||!next->voices_only||!next->voices||next->timing||transition_phase(next)!=TransitionPhase::prepared||
       speculative_||mixed_owner_||rt_.playback==PlaybackState::playing||rt_.count_remaining||next->expected!=graph_.performance_token)
        throw std::logic_error("Join device/producers before clip swap");
    graph_.voices.swap(*next->voices);
    voice_index_.swap(next->voice_index);
    next->phase.store(TransitionPhase::adopted,std::memory_order_release);
}
void AudioEngine::rollback_voice_transition_stopped(const std::shared_ptr<PreparedTransition>& next){
    if(!next||!next->voices_only||!next->voices||next->timing||speculative_||mixed_owner_)
        throw std::logic_error("Join producers before clip rollback");
    const auto phase=transition_phase(next);
    if(phase==TransitionPhase::adopted||phase==TransitionPhase::acknowledged){
        graph_.voices.swap(*next->voices);
        voice_index_.swap(next->voice_index);
        control_info_=next->previous_info;
    }
    next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
}
AudioEngine::PreparedTransition* AudioEngine::acquire_voice_transition() noexcept {
    auto* next=pending_transition_.exchange(nullptr,std::memory_order_acq_rel);
    if(!next)return nullptr;
    next->phase.store(TransitionPhase::acquired,std::memory_order_release);
    if(!next->voices_only||next->expected!=graph_.performance_token){
        next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
        return nullptr;
    }
    return next;
}
bool AudioEngine::has_ahead_voice_transition(const PreparedTransition* next) noexcept {
    return next->ahead_voices.has_value();
}
void AudioEngine::swap_ahead_voice_transition(PreparedTransition* next,AudioEngine& ahead) noexcept {
    ahead.graph_.voices.swap(*next->ahead_voices);
    ahead.voice_index_.swap(next->ahead_voice_index);
}
void AudioEngine::apply_voice_transition(PreparedTransition* next) noexcept {
    // The render owner swaps only prepared storage. The control owner retires
    // the old PCM and MIDI tables after all owners acknowledge.
    if(next->voices){
        graph_.voices.swap(*next->voices);
        voice_index_.swap(next->voice_index);
    }
    if(next->timing){
        auto& timing=*next->timing;
        for(std::size_t t=0;t<timing.playback.size();++t){
            midi_playback_[t].swap_schedule(timing.playback[t],next->notes_changed[t],next->events_changed[t]);
            external_playback_[t].swap_schedule(timing.external[t],next->notes_changed[t],next->events_changed[t]);
        }
        graph_.midi_notes.swap(timing.notes);
        graph_.midi_events.swap(timing.events);
    }
}
void AudioEngine::complete_voice_transition(PreparedTransition* next) noexcept {
    next->phase.store(TransitionPhase::adopted,std::memory_order_release);
}
void AudioEngine::adopt_voice_transition() noexcept {
    if(mixed_owner_){mixed_owner_->adopt_clip_transition();return;}
    if(auto* next=acquire_voice_transition()){
        apply_voice_transition(next);
        complete_voice_transition(next);
    }
}
void AudioEngine::adopt_insert_switch() noexcept {
    auto* next=pending_insert_switch_.exchange(nullptr,std::memory_order_acq_rel);
    if(!next)return;
    next->phase.store(TransitionPhase::acquired,std::memory_order_release);
    if(next->changes.size()!=next->previous.size()) {
        next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
        return;
    }
    for(std::size_t i=0;i<next->changes.size();++i)
        if(next->changes[i].track>=graph_.inserts.size()||
           graph_.inserts[next->changes[i].track]!=next->previous[i]) {
            next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
            return;
        }
    // A worker fault can leave the outgoing graph in use. Cancel before
    // touching any processor in that case.
    if(processing_fault_.load(std::memory_order_relaxed)) {
        next->phase.store(TransitionPhase::cancelled,std::memory_order_release);
        return;
    }
    for(auto& change:next->changes) {
        auto& current=graph_.inserts[change.track];
        if(change.release_instrument&&current!=change.graph) {
            if(current)current->release_instrument_notes();
            if(change.graph)change.graph->panic();
            audition_tails_[change.track]={};riff_preview_.invalidateTrack(change.track);
            audition_live_notes_[change.track].reset();
            audition_live_sustain_[change.track]={};
            audition_live_busy_[change.track]={};
        }
        if(change.release_instrument)change.graph->adopt_instrument_output(change.instrument_gain,change.instrument_bypass);
        // Both owners retain their references until control-thread acknowledgement.
        std::swap(current,change.graph);
    }
    const bool compensationChanged=next->compensation.output!=compensation_.output||
        next->compensation.master!=compensation_.master||
        next->compensation.track_paths!=compensation_.track_paths;
    if(compensationChanged) {
        std::swap(compensation_,next->compensation);
        std::swap(route_delays_,next->route_delays);
        std::swap(send_delays_,next->send_delays);
        std::swap(legacy_delay_,next->legacy_delay);
    }
    std::swap(domains_,next->domains);
    next->phase.store(TransitionPhase::adopted,std::memory_order_release);
}
bool AudioEngine::stage_transition(const std::shared_ptr<PreparedTransition>& next,
                                   const std::shared_ptr<PreparedTransition>& supersede){
    if(!next || next->expected!=control_graph().performance_token || next->phase.load()!=TransitionPhase::prepared)return false;
    if(pending_insert_switch_.load(std::memory_order_acquire)!=nullptr)return false;
    if(next->voices_only&&(!async_clip_transition_available(next->voices.has_value(),next->timing.has_value())||
       !control_info_||next->previous_info->generation!=control_info_->generation||
       (next->voices&&mixed_anticipation_.load(std::memory_order_acquire)&&!next->ahead_voices)))return false;
    auto phase=TransitionPhase::prepared;if(!next->phase.compare_exchange_strong(phase,TransitionPhase::pending))return false;
    PreparedTransition* empty{};
    if(pending_transition_.compare_exchange_strong(empty,next.get(),std::memory_order_release))return true;
    if(next->voices_only&&supersede&&empty==supersede.get()){
        if(pending_transition_.compare_exchange_strong(empty,next.get(),std::memory_order_acq_rel)){
            supersede->phase.store(TransitionPhase::cancelled,std::memory_order_release);
            return true;
        }
        // The render owner acquired the previous plan while we were publishing.
        if(!empty&&pending_transition_.compare_exchange_strong(empty,next.get(),std::memory_order_release))return true;
    }
    next->phase=TransitionPhase::prepared;
    return false;
}
bool AudioEngine::cancel_transition(const std::shared_ptr<PreparedTransition>& next) noexcept {
    if(!next)return true;
    auto* pointer=next.get();
    if(pending_transition_.compare_exchange_strong(pointer,nullptr,std::memory_order_acq_rel)){next->phase.store(TransitionPhase::cancelled,std::memory_order_release);return true;}
    auto phase=TransitionPhase::prepared;
    if(next->phase.compare_exchange_strong(phase,TransitionPhase::cancelled))return true;
    phase=next->phase.load(std::memory_order_acquire);return phase==TransitionPhase::cancelled||phase==TransitionPhase::acknowledged;
}
AudioEngine::TransitionPhase AudioEngine::transition_phase(const std::shared_ptr<PreparedTransition>& next) const noexcept{return next?next->phase.load(std::memory_order_acquire):TransitionPhase::cancelled;}
bool AudioEngine::acknowledge_transition(const std::shared_ptr<PreparedTransition>& next){
    if(!next || transition_phase(next)!=TransitionPhase::adopted)return false;
    if(next->voices_only&&(!control_info_||next->previous_info->generation!=control_info_->generation)){next->phase.store(TransitionPhase::cancelled,std::memory_order_release);return false;}
    control_info_=next->info;set_profiling(profile_->enabled.load());next->phase.store(TransitionPhase::acknowledged,std::memory_order_release);return true;
}
AudioEngine::PerformanceStatus AudioEngine::performance_status() const noexcept {
    return {published_performance_token_.load(std::memory_order_acquire),published_manual_revision_.load(std::memory_order_acquire),
        published_end_serial_.load(std::memory_order_acquire),static_cast<PerformanceAction>(published_performance_action_.load()),published_performance_stalled_.load()};
}
// Shared by a full quiescent prepare and a #375 live insert switch. Reads only
// prepared/control data, never DSP instances or the device callback.
AudioEngine::RoutingPlan AudioEngine::build_routing(const RenderGraph& graph,
    const RenderConfig& config) const {
    RoutingPlan plan;
    if(graph.outputs.size()!=graph.mixer.size()||graph.sends.size()!=graph.mixer.size()||
       graph.hardware_outputs.size()!=graph.mixer.size()||
       (!graph.inserts.empty()&&graph.inserts.size()!=graph.mixer.size()))
        throw std::invalid_argument("routing size mismatch");
    std::vector<std::size_t> incoming(graph.mixer.size());
    const auto edge = [&](std::size_t destination) {
        if (destination == no_mixer_track) return;
        if (destination >= graph.mixer.size() || !graph.buses[destination]) throw std::invalid_argument("invalid output/send bus");
        ++incoming[destination];
    };
    for (std::size_t i=0; i<graph.mixer.size(); ++i) {
        edge(graph.outputs[i]);
        if (graph.sends[i].size() > 8) throw std::invalid_argument("send limit exceeded");
        for (std::size_t j=0; j<graph.sends[i].size(); ++j) {
            const auto& send = graph.sends[i][j];
            if (send.destination == no_mixer_track || !std::isfinite(send.gain) || send.gain < 0 || send.gain > 16) throw std::invalid_argument("invalid send");
            for (std::size_t k=0; k<j; ++k) if (graph.sends[i][k].destination == send.destination) throw std::invalid_argument("duplicate send destination");
            edge(send.destination);
        }
    }
    for (std::size_t i=0; i<incoming.size(); ++i) if (!incoming[i]) plan.order.push_back(i);
    const auto release = [&](std::size_t destination) {
        if (destination != no_mixer_track && --incoming[destination] == 0) plan.order.push_back(destination);
    };
    for (std::size_t i=0; i<plan.order.size(); ++i) {
        release(graph.outputs[plan.order[i]]);
        for (const auto& send : graph.sends[plan.order[i]]) release(send.destination);
    }
    if (plan.order.size() != graph.mixer.size()) throw std::invalid_argument("audio routing cycle");
    plan.levels.resize(graph.mixer.size());
    if(graph.processors && graph.master_inserts && graph.processors==graph.master_inserts)
        throw std::invalid_argument("processor graph must have a single channel owner");
    for(std::size_t t=0;t<graph.inserts.size();++t) {
        if(!graph.inserts[t])continue;
        if(graph.inserts[t]==graph.processors||graph.inserts[t]==graph.master_inserts)
            throw std::invalid_argument("processor graph must have a single channel owner");
        for(std::size_t earlier=0;earlier<t;++earlier)
            if(graph.inserts[t]==graph.inserts[earlier])
                throw std::invalid_argument("processor graph must have a single channel owner");
    }
    for(const auto t:plan.order) {
        if(plan.channel_levels.size()<=plan.levels[t])plan.channel_levels.resize(plan.levels[t]+1);
        plan.channel_levels[plan.levels[t]].push_back(t);
        const auto advance=[&](std::size_t dest){if(dest!=no_mixer_track)plan.levels[dest]=std::max(plan.levels[dest],plan.levels[t]+1);};
        advance(graph.outputs[t]);for(const auto& send:graph.sends[t])advance(send.destination);
    }
    // Keep muted paths in the plan: gates must never change prepared latency.
    std::vector<std::uint64_t> arrivals(graph.mixer.size());
    plan.compensation.track_paths.resize(graph.mixer.size());
    for(const auto t:plan.order){const auto own=graph.inserts.empty()||!graph.inserts[t]?0:graph.inserts[t]->latency().output;
        const auto path=arrivals[t]+own;if(path>262144)throw std::invalid_argument("PDC mixer path exceeds 262144 samples");
        plan.compensation.track_paths[t]=path;
        if(graph.outputs[t]!=no_mixer_track)arrivals[graph.outputs[t]]=std::max(arrivals[graph.outputs[t]],path);
        for(const auto& send:graph.sends[t])arrivals[send.destination]=std::max(arrivals[send.destination],path);
        plan.compensation.output=std::max(plan.compensation.output,path);
    }
    const auto master_input=plan.compensation.output;
    plan.compensation.master=(graph.processors?graph.processors->latency().output:0)+(graph.master_inserts?graph.master_inserts->latency().output:0);
    plan.compensation.output+=plan.compensation.master;
    if(plan.compensation.output>262144)throw std::invalid_argument("PDC output path exceeds 262144 samples");
    std::size_t delay_budget=128*1024*1024;
    std::vector<CompensationDelay> routes(graph.mixer.size());
    std::vector<std::vector<CompensationDelay>> sends(graph.mixer.size());
    for(std::size_t t=0;t<graph.mixer.size();++t){const auto destination=graph.outputs[t];
        const auto target=!graph.hardware_outputs[t].empty()?plan.compensation.output:destination==no_mixer_track?master_input:arrivals[destination];
        routes[t].prepare(target-plan.compensation.track_paths[t],config.output_channels,delay_budget);
        sends[t].resize(graph.sends[t].size());
        for(std::size_t j=0;j<sends[t].size();++j)sends[t][j].prepare(arrivals[graph.sends[t][j].destination]-plan.compensation.track_paths[t],config.output_channels,delay_budget);
    }
    CompensationDelay legacy;legacy.prepare(master_input,config.output_channels,delay_budget);
    plan.compensation.memory_bytes=128*1024*1024-delay_budget;
    plan.domains = compile_domains(graph, plan.order, plan.compensation, arrivals);
    plan.insert_block_size=config.processing_block?config.processing_block:config.max_block;
    for(const auto& chain:graph.inserts)if(chain)plan.insert_block_size=std::min(plan.insert_block_size,chain->config().max_block);
    plan.route_delays=std::move(routes);
    plan.send_delays=std::move(sends);
    plan.legacy_delay=std::move(legacy);
    return plan;
}
std::unique_ptr<AudioEngine::PreparedState> AudioEngine::prepare_state(RenderConfig config, RenderGraph graph, RealtimeState initial) const {
    auto next=std::make_unique<PreparedState>();
    if(graph.performance){graph.performance->validate();if(!graph.performance_token || !graph.recordings.empty() || !graph.midi_recordings.empty() || graph.recording)throw std::invalid_argument("Performance requires playback-only graph and nonzero identity");}
    graph.click.validate();if(graph.click.output_left>=static_cast<int>(config.output_channels)||graph.click.output_right>=static_cast<int>(config.output_channels))throw std::invalid_argument("Click output outside stream");next->metronome_.prepare(graph.click_time,config.sample_rate);graph.meters=prepare_meters(graph.click_time,config.sample_rate);next->click_=graph.click;
    if(graph.count_frames<0||graph.count_frames>max_sample||(graph.count_frames&&(!std::isfinite(graph.count_beat_frames)||graph.count_beat_frames<1||graph.count_beats<1||graph.count_beats>64)))throw std::invalid_argument("invalid precount");
    initial.count_remaining=graph.count_frames;
    // Caller has stopped the device; this also joins a timed-out worker batch.
    next->workers_.reset();
    if(graph.external_midi && graph.external_midi_tracks.size()!=graph.mixer.size())throw std::invalid_argument("external MIDI track size mismatch");
    if ((initial.playback != PlaybackState::stopped && initial.playback != PlaybackState::paused) ||
        initial.sample < 0 || initial.sample > max_sample || initial.play_start < 0 || initial.play_start > max_sample ||
        (initial.loop && (initial.loop->start < 0 || initial.loop->start >= initial.loop->end || initial.loop->end > max_sample)))
        throw std::invalid_argument("invalid quiescent transport state");

    if(graph.performance){
        initial.sample=std::clamp(initial.sample,graph.performance->start,graph.performance->end);
        initial.play_start=std::clamp(initial.play_start,graph.performance->start,graph.performance->end);
        if(initial.loop&&!performanceManualLoop(*graph.performance,initial.loop))initial.loop.reset();
    }
    if (config.sample_rate < 8000 || config.sample_rate > 768000 ||
        config.input_channels > max_channels || config.output_channels == 0 ||
        config.output_channels > max_channels || config.max_block == 0 || config.max_block > 65536 || config.processing_block>config.max_block ||
        config.processing_workers<1 || config.processing_workers>8 ||
        config.worker_wait_ms<1 || config.worker_wait_ms>1000 ||
        graph.monitor.size() > max_channels * max_channels ||
        graph.editor_renderers.size()>8 || std::any_of(graph.editor_renderers.begin(),graph.editor_renderers.end(),[](const auto& r){return !r;}))
        throw std::invalid_argument("invalid render configuration");
    validate_voice_capacity(graph.voices);
    if(!graph.track_automation.empty()&&graph.track_automation.size()!=graph.mixer.size())throw std::invalid_argument("track automation size mismatch");
    if (graph.mixer.size() > max_mixer_tracks || !std::isfinite(graph.master_gain) || graph.master_gain < 0 || graph.master_gain > 16 ||
        (graph.monitor_track != no_mixer_track && graph.monitor_track >= graph.mixer.size()))
        throw std::invalid_argument("invalid mixer configuration");
    for (const auto& mix : graph.mixer) mix.validate();
    if (graph.outputs.empty()) graph.outputs.assign(graph.mixer.size(),no_mixer_track);
    if (graph.buses.empty()) graph.buses.assign(graph.mixer.size(),false);
    if(graph.live_midi.empty())graph.live_midi.assign(graph.mixer.size(),false);
    if(graph.live_midi.size()!=graph.mixer.size())throw std::invalid_argument("MIDI channel size mismatch");
    next->live_midi_buffers_.resize(graph.mixer.size());
    if(graph.midi_notes.empty())graph.midi_notes.resize(graph.mixer.size());
    if(graph.midi_events.empty())graph.midi_events.resize(graph.mixer.size());
    if(graph.midi_monitor.empty())graph.midi_monitor.assign(graph.mixer.size(),true);
    if(graph.midi_events.size()!=graph.mixer.size()||graph.midi_monitor.size()!=graph.mixer.size())throw std::invalid_argument("MIDI event/monitor channel size mismatch");
    const bool invalid_capture_loop = initial.loop && initial.sample!=initial.loop->start;
    for(const auto& capture:graph.midi_recordings)
        if(!capture.recorder||capture.track>=graph.mixer.size()||!graph.live_midi[capture.track]||
           capture.recorder->loop()!=initial.loop||invalid_capture_loop)
            throw std::invalid_argument("invalid MIDI recorder route or loop");
    if(graph.midi_notes.size()!=graph.mixer.size())throw std::invalid_argument("MIDI playback channel size mismatch");
    next->chunk_midi_buffers_.resize(graph.mixer.size());next->midi_playback_.resize(graph.mixer.size());
    next->external_playback_.resize(graph.mixer.size());
    if(graph.external_midi){
        if(graph.external_midi_channels.empty())graph.external_midi_channels.assign(graph.mixer.size(),-1);
        if(graph.external_midi_channels.size()!=graph.mixer.size())throw std::invalid_argument("external MIDI channels mismatch");
        for(std::size_t t=0;t<graph.mixer.size();++t)if(graph.external_midi_tracks[t]){
            const auto channel=graph.external_midi_channels[t];if(channel<-1||channel>15)throw std::invalid_argument("external MIDI channel range");
            auto notes=graph.midi_notes[t];auto events=graph.midi_events[t];
            if(channel>=0){for(auto& n:notes)n.channel=static_cast<std::uint8_t>(channel);for(auto& e:events)e.event.channel=static_cast<std::uint8_t>(channel);}
            next->external_playback_[t].prepare(std::move(notes),std::move(events));
        }
    }
    for(std::size_t t=0;t<graph.mixer.size();++t){if(graph.buses.size()==graph.mixer.size()&&graph.buses[t]&&(!graph.midi_notes[t].empty()||!graph.midi_events[t].empty()))throw std::invalid_argument("bus cannot contain MIDI playback");next->midi_playback_[t].prepare(graph.midi_notes[t],graph.midi_events[t]);}
    if (graph.outputs.size() != graph.mixer.size() || graph.buses.size() != graph.mixer.size())
        throw std::invalid_argument("mixer routing size mismatch");
    if (graph.sends.empty()) graph.sends.resize(graph.mixer.size());
    if (graph.sends.size() != graph.mixer.size()) throw std::invalid_argument("send routing size mismatch");
    if (graph.hardware_outputs.empty()) graph.hardware_outputs.resize(graph.mixer.size());
    if (graph.hardware_outputs.size() != graph.mixer.size()) throw std::invalid_argument("hardware routing size mismatch");
    const auto physical = [&](const std::vector<std::size_t>& outputs) {
        if (outputs.size() > 2 || (outputs.size() == 2 && outputs[0] == outputs[1])) throw std::invalid_argument("invalid mono/stereo hardware route");
        for (const auto c : outputs) if (c >= config.output_channels) throw std::invalid_argument("missing hardware output");
    };
    physical(graph.master_outputs);
    for (std::size_t i=0; i<graph.hardware_outputs.size(); ++i) {
        physical(graph.hardware_outputs[i]);
        if (!graph.hardware_outputs[i].empty() && graph.outputs[i] != no_mixer_track) throw std::invalid_argument("bus/hardware route conflict");
    }
    auto routing=build_routing(graph,config);
    if (graph.monitor_track != no_mixer_track && graph.buses[graph.monitor_track]) throw std::invalid_argument("input requires an audio track");
    for (const auto& voice : graph.voices) {
        if (voice.mixer_track != no_mixer_track && voice.mixer_track >= graph.mixer.size()) throw std::invalid_argument("invalid voice mixer track");
        if (voice.mixer_track != no_mixer_track && graph.buses[voice.mixer_track]) throw std::invalid_argument("voice requires an audio track");
        if (!voice.asset) throw std::invalid_argument("missing asset");
        if(voice.renderer&&(config.max_block>8192||voice.renderer->channels()!=voice.asset->channels))throw std::invalid_argument("invalid prepared voice renderer");
        if(voice.renderer&&std::count_if(graph.voices.begin(),graph.voices.end(),[&](const auto& v){return v.renderer==voice.renderer;})!=1)throw std::invalid_argument("voice renderer must have one DSP owner");
        voice.asset->validate();
        if (voice.asset->sample_rate != config.sample_rate)
            throw std::invalid_argument("asset/device sample-rate mismatch (no realtime resampling)");
        if (voice.start < 0 || voice.start > max_sample || voice.length <= 0 ||
            voice.length > max_sample - voice.start || voice.source_offset < 0 ||
            voice.source_offset > voice.asset->frames() || voice.length > voice.asset->frames() - voice.source_offset ||
            voice.routes.size() > max_channels * max_channels || voice.fade_in<0 || voice.fade_out<0 || voice.fade_in>voice.length || voice.fade_out>voice.length||!voice.fade_curves.valid())
            throw std::invalid_argument("invalid voice range");
        for (const auto& route : voice.routes)
            if (route.source_channel >= voice.asset->channels || route.output_channel >= config.output_channels ||
                !std::isfinite(route.gain) || std::abs(route.gain) > 16)
                throw std::invalid_argument("invalid playback route");
    }
    for (const auto& route : graph.monitor)
        if (route.input_channel >= config.input_channels || route.output_channel >= config.output_channels ||
            !std::isfinite(route.gain) || std::abs(route.gain) > 16)
            throw std::invalid_argument("invalid monitoring route");
    if (graph.processors) {
        const auto processor = graph.processors->config();
        if (processor.sample_rate != config.sample_rate || processor.channels != config.output_channels ||
            processor.max_block < config.max_block)
            throw std::invalid_argument("processor/audio render configuration mismatch");
    }
    if (graph.recording) {
        if (!graph.recordings.empty()) throw std::invalid_argument("duplicate legacy capture sink");
        graph.recordings.push_back(graph.recording);
    }
    if (graph.recordings.size() > 32) throw std::invalid_argument("recording supports up to 32 tracks");
    for (std::size_t i=0; i<graph.recordings.size(); ++i) {
        const auto& recorder=graph.recordings[i];
        if (!recorder || recorder->rate() != config.sample_rate || recorder->start()>initial.sample ||
            initial.sample-recorder->start()>std::min(graph.count_frames,Sample{2}*config.sample_rate) || recorder->loop()!=initial.loop || invalid_capture_loop ||
            std::any_of(recorder->selectors().begin(),recorder->selectors().end(),[&](auto c) { return c >= config.input_channels; }) ||
            std::find(graph.recordings.begin(),graph.recordings.begin()+static_cast<std::ptrdiff_t>(i),recorder) != graph.recordings.begin()+static_cast<std::ptrdiff_t>(i))
            throw std::invalid_argument("invalid recording start/rate/selectors/sink");
    }
    if (!graph.input_monitoring.empty() && graph.input_monitoring.size() != graph.mixer.size()) throw std::invalid_argument("input monitoring count mismatch");
    for (const auto& route : graph.monitor) if (route.mixer_track != no_mixer_track && (route.mixer_track >= graph.mixer.size() || graph.buses[route.mixer_track])) throw std::invalid_argument("invalid input track");
    if (!graph.inserts.empty() && graph.inserts.size() != graph.mixer.size()) throw std::invalid_argument("insert channel count mismatch");
    for (const auto& chain : graph.inserts) if (chain) {
        const auto c=chain->config(); if (c.sample_rate != config.sample_rate || c.channels != config.output_channels || c.max_block < 1) throw std::invalid_argument("insert render config mismatch");
    }
    if (graph.master_inserts) { const auto c=graph.master_inserts->config(); if (c.sample_rate != config.sample_rate || c.channels != config.output_channels || c.max_block < config.max_block) throw std::invalid_argument("master insert config mismatch"); }
    const auto jump_targets=graph.performance?1+static_cast<std::size_t>(std::count_if(graph.performance->sections.begin(),graph.performance->sections.end(),
        [](const auto& section){return section.mode==PerformanceMode::skip||section.mode==PerformanceMode::loop;})):0;
    // Studio arrangements can have many non-overlapping file-backed clips.
    // Each file-backed voice owns a worker and pinned pages.
    const auto stream_limit=graph.performance?std::size_t{32}:max_disk_readers;
    std::size_t stream_bytes{}, stream_count{};
    for (auto& voice : graph.voices) if (voice.asset->file&&!voice.renderer) {
        if (config.max_block > static_cast<std::uint32_t>(ReadAhead::page_frames))
            throw std::invalid_argument("streaming supports callback blocks up to 8192 frames");
        stream_bytes += (ReadAhead::pages+2*jump_targets)*static_cast<std::size_t>(ReadAhead::page_frames)*voice.asset->channels*sizeof(float);
        if (++stream_count > stream_limit)
            throw std::invalid_argument(graph.performance ? "Live exceeds 32 prepared disk readers" : "Studio exceeds 128 prepared disk readers");
        if (stream_bytes > 256ull*1024*1024)
            throw std::invalid_argument("Disk read-ahead exceeds 256 MiB");
    }
    for (auto& voice : graph.voices) if (voice.asset->file&&!voice.renderer) {
        voice.stream = std::make_shared<ReadAhead>(voice.asset->file);
        if(graph.performance){std::vector<Sample> targets{voice.source_offset+std::clamp(graph.performance->start-voice.start,Sample{0},voice.length-1)};
            for(const auto& section:graph.performance->sections)if(section.mode==PerformanceMode::skip||section.mode==PerformanceMode::loop){
                const auto at=section.mode==PerformanceMode::skip?section.end:section.start;
                targets.push_back(voice.source_offset+std::clamp(at-voice.start,Sample{0},voice.length-1));}
            voice.stream->warm_jumps(targets);}
        voice.stream->prime(voice.source_offset+std::clamp(initial.sample-voice.start,Sample{0},voice.length-1));
        if (initial.loop && initial.loop->start < voice.start+voice.length && initial.loop->end > voice.start) {
            const auto source = voice.source_offset+std::max(Sample{0},initial.loop->start-voice.start);
            voice.stream->loop(source); voice.stream->prime(source);
        }
    }
    for(std::size_t i=0;i<graph.tempos.size();++i){const auto& t=graph.tempos[i];if(t.sample<0 || !std::isfinite(t.bpm) || t.bpm<1 || t.bpm>1000 || !std::isfinite(t.quarter) || (i && t.sample<=graph.tempos[i-1].sample))throw std::invalid_argument("invalid prepared tempo map");}
    const auto block_size=routing.insert_block_size;
    std::size_t scratch_blocks=graph.mixer.size()*2;
    for(const auto& sends_for_track:graph.sends)scratch_blocks+=sends_for_track.size();
    if(static_cast<std::uint64_t>(block_size)*config.output_channels*scratch_blocks*sizeof(float)>128ULL*1024*1024)
        throw std::invalid_argument("mixer scratch budget exceeded");
    const bool profiling=profile_&&profile_->enabled.load(std::memory_order_relaxed);
    next->config_ = config;
    next->mix_levels_=std::move(routing.levels);next->channel_levels_=std::move(routing.channel_levels);
    next->compensation_=std::move(routing.compensation);next->route_delays_=std::move(routing.route_delays);next->send_delays_=std::move(routing.send_delays);next->legacy_delay_=std::move(routing.legacy_delay);
    next->domains_=std::move(routing.domains);
    next->master_envelope_.resize(config.max_block);
    next->direct_output_.resize(static_cast<std::size_t>(config.max_block)*config.output_channels);
    next->voice_index_ = std::make_unique<VoiceIndex>(graph.voices);
    next->graph_ = std::move(graph);
    for(const auto& chain:next->graph_.inserts)if(chain)chain->set_profiling(profiling);
    if(next->graph_.processors)next->graph_.processors->set_profiling(profiling);
    if(next->graph_.master_inserts)next->graph_.master_inserts->set_profiling(profiling);
    next->insert_block_size_=block_size;
    next->track_block_.assign(next->graph_.mixer.size(),std::vector<float>(static_cast<std::size_t>(next->insert_block_size_)*config.output_channels));
    next->route_contributions_=next->track_block_;next->send_contributions_.clear();next->send_contributions_.resize(next->graph_.mixer.size());
    for(std::size_t t=0;t<next->graph_.mixer.size();++t)next->send_contributions_[t].assign(next->graph_.sends[t].size(),std::vector<float>(static_cast<std::size_t>(next->insert_block_size_)*config.output_channels));
    next->mix_order_ = std::move(routing.order);
    std::size_t width{};for(const auto& level:next->channel_levels_)width=std::max(width,level.size());
    if(config.processing_workers>1&&width>1)
        next->workers_=std::make_unique<ChannelWorkers>(static_cast<std::uint32_t>(std::min<std::size_t>(config.processing_workers-1,width-1)),config.worker_mmcss);
    next->scheduler_overhead_ns_=0;
    next->measure_channels_=next->workers_!=nullptr;
    if(next->workers_) {
        std::array<std::uint64_t,32> samples{};
        const auto empty_job=[](void*,std::uint32_t) noexcept {};
        for(auto& sample:samples){const auto started=std::chrono::steady_clock::now();
            if(!next->workers_->run(nullptr,empty_job,static_cast<std::uint32_t>(width),1000))throw std::runtime_error("audio worker calibration timed out");
            sample=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count());}
        std::sort(samples.begin(),samples.end());next->scheduler_overhead_ns_=std::max<std::uint64_t>(1,samples[samples.size()/2]);
    }
    next->initial=initial;return next;
}
void AudioEngine::swap_state(PreparedState& next,bool keep_device_buffers) noexcept {
    std::swap(metronome_,next.metronome_);
    std::swap(click_,next.click_);
    std::swap(graph_,next.graph_);
    voice_index_.swap(next.voice_index_);
    std::swap(live_midi_buffers_,next.live_midi_buffers_);
    std::swap(chunk_midi_buffers_,next.chunk_midi_buffers_);
    std::swap(midi_playback_,next.midi_playback_);
    std::swap(external_playback_,next.external_playback_);
    std::swap(mix_levels_,next.mix_levels_);
    std::swap(channel_levels_,next.channel_levels_);
    std::swap(compensation_,next.compensation_);
    std::swap(route_delays_,next.route_delays_);
    std::swap(send_delays_,next.send_delays_);
    std::swap(legacy_delay_,next.legacy_delay_);
    std::swap(domains_,next.domains_);
    if(!keep_device_buffers)std::swap(master_envelope_,next.master_envelope_);
    if(!keep_device_buffers)std::swap(direct_output_,next.direct_output_);
    std::swap(insert_block_size_,next.insert_block_size_);
    std::swap(track_block_,next.track_block_);
    std::swap(route_contributions_,next.route_contributions_);
    std::swap(send_contributions_,next.send_contributions_);
    std::swap(mix_order_,next.mix_order_);
    std::swap(scheduler_overhead_ns_,next.scheduler_overhead_ns_);
    std::swap(measure_channels_,next.measure_channels_);
    std::swap(workers_,next.workers_);
}
void AudioEngine::prepare(RenderConfig config, RenderGraph graph, RealtimeState initial) {
    if(speculative_||mixed_owner_)throw std::logic_error("stop the process producer before preparing audio");
    if(auto* pending=pending_transition_.exchange(nullptr))pending->phase.store(TransitionPhase::cancelled,std::memory_order_release);
    if(auto* pending=pending_insert_switch_.exchange(nullptr))pending->phase.store(TransitionPhase::cancelled,std::memory_order_release);
    stop_library_preview();
    auto next=prepare_state(config,std::move(graph),initial);
    pending_velocity_.store(nullptr,std::memory_order_relaxed);
    velocity_updates_.clear();riff_preview_.reset();midi_reset_for_joint_riff_.store(false,std::memory_order_relaxed);
    const bool profiling=profile_&&profile_->enabled.load(std::memory_order_relaxed);
    swap_state(*next);config_=config;initial=next->initial;
    if(graph_.external_midi)graph_.external_midi->recover();
    refresh_control_info();performance_arrived_=false;performance_stalled_=false;performance_action_=PerformanceAction::none;manual_revision_=last_manual_sent_.load(std::memory_order_acquire);
    profile_=std::make_shared<ProfileStorage>();profile_->enabled=profiling;
    count_started_=false;record_start_ns_=0;loop_capture_frames_=0;midi_record_fault_=false;midi_monitor_release_={};++midi_generation_;
    audition_tails_={};audition_live_busy_={};audition_live_notes_={};audition_live_sustain_={};external_gate_.fill(true);
    routed_monitor_seen_=false;
    domain_owned_.fill(true);domain_input_=nullptr;domain_output_=nullptr;domain_meters_={};channel_cost_ns_.fill(0);
    processing_fault_=false;parallel_batches_=0;worker_timeouts_=0;mixed_fault_reason_=0;
    MixerUpdate mix; mix.count = graph_.mixer.size(); mix.master_gain = graph_.master_gain;
    std::copy(graph_.mixer.begin(),graph_.mixer.end(),mix.tracks.begin());
    std::copy(graph_.input_monitoring.begin(),graph_.input_monitoring.end(),mix.input_monitoring.begin());
    std::copy(graph_.midi_monitor.begin(),graph_.midi_monitor.end(),mix.midi_monitor.begin());
    MixerUpdate discarded_mix; while (mixer_controls_.pop(discarded_mix)) {}
    for (std::size_t i=0; i<graph_.sends.size(); ++i) for (std::size_t j=0; j<graph_.sends[i].size(); ++j) {mix.send_gains[i][j] = graph_.sends[i][j].gain;mix.send_bypass[i][j]=graph_.sends[i][j].bypass;}
    set_mix(mix,false);
    for (auto& channel : meter_peaks_) for (auto& p : channel) p.store(0,std::memory_order_relaxed);
    monitor_enabled_ = graph_.monitoring; input_peak_ = 0;
    Control discarded;
    while (controls_.pop(discarded)) {}
    rt_ = initial; pending_seek_.reset(); pending_play_anchor_=false;
    callbacks_ = 0; input_overflows_ = 0; input_underflows_ = 0;
    output_underflows_ = 0; output_overflows_ = 0; deadlines_ = 0;
    invalid_blocks_ = 0; clipped_ = 0; missing_inputs_ = 0; disk_underruns_ = 0;
    max_ns_ = 0; measured_ = 0; min_frames_ = 0; max_frames_ = 0;
    for (auto& bin : load_histogram_) bin = 0;
    publish();
}
AudioEngine::TimingPlan AudioEngine::prepare_timing(const Project& p,std::span<const Id> tracks,bool capture_voices,
                                                const SmartVoicingRoute* smart_voicing,std::span<const double> prelisten_ticks) const {
    if(p.sample_rate!=config_.sample_rate||tracks.size()!=control_graph().mixer.size())throw std::invalid_argument("timing plan requires the current rate and routing");
    p.validate();TimingPlan plan;plan.rate=p.sample_rate;plan.time=p.time;const Timeline time(p.time,p.sample_rate);
    if(capture_voices)plan.voices=control_graph().voices;
    plan.notes=compile_midi_clips(p,tracks,prelisten_ticks,!control_graph().performance);plan.events=compile_midi_events(p,tracks);plan.metronome.prepare(p.time,p.sample_rate);
    if(!control_graph().performance)apply_project_arrangers(p,tracks,plan.notes,plan.events,prelisten_ticks);
    if(smart_voicing&&p.smart_arrangers.empty())append_smart_voicing(p,tracks,*smart_voicing,plan.notes);
    for(const auto& point:p.time.tempos){const auto sample=time.to_samples(point.tick);if(!plan.tempos.empty()&&sample<=plan.tempos.back().sample)throw std::invalid_argument("tempo points must occupy distinct audio samples");plan.tempos.push_back({sample,point.bpm,static_cast<double>(point.tick)/ppq});}
    plan.meters=prepare_meters(p.time,p.sample_rate);
    plan.track_automation=compile_track_automation(p,tracks);
    plan.playback.resize(tracks.size());plan.external.resize(tracks.size());
    for(std::size_t t=0;t<tracks.size();++t){plan.playback[t].prepare(plan.notes[t],plan.events[t]);
        if(control_graph().external_midi&&control_graph().external_midi_tracks[t]){auto notes=plan.notes[t];auto events=plan.events[t];const auto channel=control_graph().external_midi_channels[t];
            if(channel>=0){for(auto& n:notes)n.channel=static_cast<std::uint8_t>(channel);for(auto& e:events)e.event.channel=static_cast<std::uint8_t>(channel);}plan.external[t].prepare(std::move(notes),std::move(events));}}
    return plan;
}
void AudioEngine::publish_midi_velocities(TimingPlan&& plan) {
    const auto& domains=processing_domains();
    const auto& current=control_graph();
    if(current.performance || plan.playback.size()!=current.mixer.size()) throw std::logic_error("Velocity update requires current Studio routing");
    if(mixed_owner_) for(std::size_t t=0;t<plan.notes.size();++t)
        if(!plan.notes[t].empty() && domains.channels[t].owner!=ProcessingDomains::Owner::device)
            throw std::logic_error("Velocity update requires device-owned MIDI lanes");
    std::erase_if(velocity_updates_,[](const auto& p){return p->retired.load(std::memory_order_acquire);});
    auto update=std::make_unique<VelocityUpdate>();
    update->internal=std::move(plan.playback);update->external=std::move(plan.external);
    auto* published=update.get();velocity_updates_.push_back(std::move(update));
    if(auto* superseded=pending_velocity_.exchange(published,std::memory_order_acq_rel)) superseded->retired.store(true,std::memory_order_release);
}
void AudioEngine::adopt_midi_velocities() noexcept {
    if(auto* update=pending_velocity_.exchange(nullptr,std::memory_order_acquire)) {
        for(std::size_t t=0;t<update->internal.size();++t) midi_playback_[t].swap_note_tables(update->internal[t]);
        for(std::size_t t=0;t<update->external.size();++t) external_playback_[t].swap_note_tables(update->external[t]);
        update->retired.store(true,std::memory_order_release);
    }
}
void AudioEngine::swap_timing(TimingPlan& plan,bool midi_only){
    if(speculative_||mixed_owner_||rt_.playback==PlaybackState::playing||(!midi_only&&rt_.loop)||rt_.count_remaining||plan.rate!=config_.sample_rate||plan.playback.size()!=graph_.mixer.size()||(midi_only&&plan.time!=graph_.click_time))throw std::logic_error("stop/join playback and count-in; MIDI-only swaps require unchanged timing");
    adopt_midi_velocities();
    // Joined producers: preserve a preceding accepted clip edit before timing
    // refresh replaces the control snapshot identity.
    if(!graph_.performance)adopt_voice_transition();
    if(plan.voices){
        if(midi_only||plan.voices->size()!=graph_.voices.size())throw std::logic_error("timing PCM voice mapping mismatch");
        for(std::size_t i=0;i<plan.voices->size();++i){const auto& next=(*plan.voices)[i];const auto& previous=graph_.voices[i];
            if(!next.asset||next.asset->sample_rate!=config_.sample_rate||next.asset->channels!=previous.asset->channels||next.start!=previous.start||next.length!=previous.length||next.mixer_track!=previous.mixer_track||next.source_offset<0||next.source_offset>next.asset->frames()||next.length>next.asset->frames()-next.source_offset||(next.asset->file&&!next.stream)||next.fade_in!=previous.fade_in||next.fade_out!=previous.fade_out||next.fade_curves!=previous.fade_curves||next.routes.size()!=previous.routes.size())throw std::logic_error("invalid timing PCM replacement");
            next.asset->validate();
            for(std::size_t r=0;r<next.routes.size();++r)if(next.routes[r].source_channel!=previous.routes[r].source_channel||next.routes[r].output_channel!=previous.routes[r].output_channel||next.routes[r].gain!=previous.routes[r].gain)throw std::logic_error("timing replacement must retain routes");}
    }
    std::optional<ProcessingDomains> next_domains;
    if(midi_only&&process_buffer_frames_.load(std::memory_order_relaxed)){
        // A stopped fallback can put the first MIDI events on an ahead lane.
        // Reclassify before restarting producers so that lane stays on device.
        auto next_graph=graph_;
        next_graph.midi_notes=plan.notes;
        next_graph.midi_events=plan.events;
        next_domains=build_routing(next_graph,config_).domains;
    }
    auto next_voice_index=plan.voices?std::make_unique<VoiceIndex>(*plan.voices):nullptr;
    if(!midi_only){using std::swap;swap(metronome_,plan.metronome);swap(graph_.click_time,plan.time);graph_.tempos.swap(plan.tempos);graph_.meters.swap(plan.meters);graph_.track_automation.swap(plan.track_automation);}
    if(plan.voices){
        graph_.voices.swap(*plan.voices);
        voice_index_.swap(next_voice_index);
    }
    graph_.midi_notes.swap(plan.notes);graph_.midi_events.swap(plan.events);midi_playback_.swap(plan.playback);external_playback_.swap(plan.external);
    if(next_domains)domains_=std::move(*next_domains);
    refresh_control_info();
}
void AudioEngine::prime_streams(Sample position) {
    for (auto& voice : control_graph().voices) if (voice.stream)
        voice.stream->prime(voice.source_offset+std::clamp(position-voice.start,Sample{0},voice.length-1));
}
void AudioEngine::prime_loop(std::optional<LoopRange> loop) {
    for (auto& voice : control_graph().voices) if (voice.stream) {
        if (loop && loop->start < voice.start+voice.length && loop->end > voice.start) {
            const auto source = voice.source_offset+std::max(Sample{0},loop->start-voice.start);
            voice.stream->loop(source); voice.stream->prime(source);
        } else voice.stream->loop(-1);
    }
}
bool AudioEngine::enqueue(Control control) noexcept {
    control.serial=control_revision_.fetch_add(1,std::memory_order_acq_rel)+1;control.performance_token=control_graph().performance_token;
    const auto ok=controls_.push(control);
    if(ok&&(control.kind==ControlKind::play||control.kind==ControlKind::stop||control.kind==ControlKind::pause))
        if(auto* preview=library_preview_ptr_.load(std::memory_order_acquire))preview->cancel_editor();
    if(ok && control.kind!=ControlKind::monitor && control.kind!=ControlKind::click)last_manual_sent_.store(control.serial,std::memory_order_release);
    ++control_revision_;return ok;
}
bool AudioEngine::enqueue_mix(const MixerUpdate& update) noexcept {
    if (update.count > update.tracks.size() || update.count != control_graph().mixer.size() || !std::isfinite(update.master_gain) || update.master_gain < 0 || update.master_gain > 16) return false;
    for (std::size_t i=0; i<update.count; ++i) {
        const auto& m = update.tracks[i];
        for (std::size_t j=0; j<control_graph().sends[i].size(); ++j) if (!std::isfinite(update.send_gains[i][j]) || update.send_gains[i][j] < 0 || update.send_gains[i][j] > 16) return false;
        if (!std::isfinite(m.gain) || m.gain < 0 || m.gain > 16 || !std::isfinite(m.pan) || m.pan < -1 || m.pan > 1) return false;
    }
    // Scalar targets must not invalidate queued PCM or reset transport/DSP history.
    auto message=update;message.serial=next_mix_serial_.fetch_add(1,std::memory_order_relaxed)+1;message.performance_token=control_graph().performance_token;const auto ok=mixer_controls_.push(message);if(ok)last_mix_sent_.store(message.serial,std::memory_order_release);return ok;
}
void AudioEngine::set_mix(const MixerUpdate& update, bool ramp) noexcept {
    if (update.count > update.tracks.size()) return;
    last_mix_update_=update;
    input_monitoring_=update.input_monitoring;
    for(std::size_t t=0;t<max_mixer_tracks;++t){
        if(t>=update.count)break;
        if(ramp&&graph_.live_midi[t]&&domain_owned_[t]&&graph_.midi_monitor[t]&&!update.midi_monitor[t])midi_monitor_release_[t]=true;
        graph_.midi_monitor[t]=update.midi_monitor[t];
    }
    bool solo{}; for (std::size_t i=0; i<update.count; ++i) solo = solo || update.tracks[i].solo;
    // A solo bus admits its descendants; a solo track admits its downstream buses.
    std::array<bool,max_mixer_tracks> admitted{};
    for (std::size_t i=0; i<update.count; ++i) admitted[i] = update.tracks[i].solo;
    for (auto it = mix_order_.rbegin(); it != mix_order_.rend(); ++it) {
        const auto destination = graph_.outputs[*it];
        if (destination != no_mixer_track) admitted[*it] = admitted[*it] || admitted[destination];
        for (const auto& send : graph_.sends[*it]) admitted[*it] = admitted[*it] || admitted[send.destination];
    }
    for (const auto i : mix_order_) if (admitted[i]) {
        if (graph_.outputs[i] != no_mixer_track) admitted[graph_.outputs[i]] = true;
        for (const auto& send : graph_.sends[i]) admitted[send.destination] = true;
    }
    mix_ramp_ = ramp ? std::max(1U,config_.sample_rate/200) : 0;
    for (std::size_t i=0; i<update.count; ++i) {
        const auto& m = update.tracks[i];
        // Explicit solo overrides this channel's stored mute; routing admission alone does not.
        gate_target_[i] = (m.mute && !m.solo) || (solo && !admitted[i]) ? 0.0f : 1.0f;
        if (!ramp) gate_[i] = gate_target_[i];
        gate_step_[i] = ramp ? (gate_target_[i]-gate_[i])/static_cast<float>(mix_ramp_) : 0;
        for (std::size_t j=0; j<graph_.sends[i].size(); ++j) {
            send_target_[i][j] = update.send_gains[i][j];
            if (!ramp) send_gain_[i][j] = send_target_[i][j];
            send_step_[i][j] = ramp ? (send_target_[i][j]-send_gain_[i][j])/static_cast<float>(mix_ramp_) : 0;
        }
        const float gain = gate_target_[i]*m.gain;
        // Unity center preserves 0.1e levels; stereo balance and mono main-pair pan.
        mix_target_[i] = {gain*(m.pan > 0 ? 1-m.pan : 1),gain*(m.pan < 0 ? 1+m.pan : 1)};
        if (config_.output_channels == 1) mix_target_[i] = {gain,gain};
        if (!ramp) mix_gain_[i] = mix_target_[i];
        for (std::size_t c=0; c<2; ++c) mix_step_[i][c] = ramp ? (mix_target_[i][c]-mix_gain_[i][c])/static_cast<float>(mix_ramp_) : 0;
    }
    master_target_ = update.master_gain;
    if (!ramp) master_gain_ = master_target_;
    master_step_ = ramp ? (master_target_-master_gain_)/static_cast<float>(mix_ramp_) : 0;
}
MixerMeters AudioEngine::take_meters() noexcept {
    MixerMeters result;
    for (std::size_t i=0; i<max_mixer_tracks; ++i) result.tracks[i] = {meter_peaks_[i][0].exchange(0),meter_peaks_[i][1].exchange(0)};
    result.master = {meter_peaks_[max_mixer_tracks][0].exchange(0),meter_peaks_[max_mixer_tracks][1].exchange(0)};
    return result;
}
void AudioEngine::publish() noexcept {
    published_performance_token_.store(graph_.performance_token,std::memory_order_release);
    published_manual_revision_.store(manual_revision_,std::memory_order_release);
    published_end_serial_.store(performance_end_serial_,std::memory_order_release);
    published_performance_action_.store(static_cast<int>(performance_action_),std::memory_order_release);
    published_performance_stalled_.store(performance_stalled_,std::memory_order_release);
    if(speculative_)return;
    publish_delivered(rt_,{});
}
void AudioEngine::publish_delivered(const RealtimeState& delivered,const MixerMeters& meters) noexcept {
    sequence_.fetch_add(1, std::memory_order_acq_rel);
    published_sample_.store(delivered.sample, std::memory_order_relaxed);
    published_play_start_.store(delivered.play_start, std::memory_order_relaxed);
    published_count_.store(delivered.count_remaining,std::memory_order_relaxed);
    published_loop_start_.store(delivered.loop ? delivered.loop->start : 0, std::memory_order_relaxed);
    published_loop_end_.store(delivered.loop ? delivered.loop->end : 0, std::memory_order_relaxed);
    published_playback_.store(static_cast<int>(delivered.playback), std::memory_order_relaxed);
    sequence_.fetch_add(1, std::memory_order_release);
    if(speculative_) {
        for(std::size_t t=0;t<max_mixer_tracks;++t)for(std::size_t c=0;c<2;++c){const auto value=c?meters.tracks[t].right:meters.tracks[t].left;meter_peaks_[t][c].store(std::max(value,meter_peaks_[t][c].load(std::memory_order_relaxed)),std::memory_order_relaxed);}
        for(std::size_t c=0;c<2;++c){const auto value=c?meters.master.right:meters.master.left;meter_peaks_[max_mixer_tracks][c].store(std::max(value,meter_peaks_[max_mixer_tracks][c].load(std::memory_order_relaxed)),std::memory_order_relaxed);}
    }
}
bool AudioEngine::try_state(RealtimeState& result) const noexcept {
    for (int attempt = 0; attempt < 32; ++attempt) {
        const auto before = sequence_.load(std::memory_order_acquire);
        if (before & 1U) continue;
        RealtimeState candidate;
        candidate.play_start=published_play_start_.load(std::memory_order_relaxed);
        candidate.count_remaining=published_count_.load(std::memory_order_relaxed);
        candidate.sample = published_sample_.load(std::memory_order_relaxed);
        candidate.playback = static_cast<PlaybackState>(published_playback_.load(std::memory_order_relaxed));
        const auto start = published_loop_start_.load(std::memory_order_relaxed);
        const auto end = published_loop_end_.load(std::memory_order_relaxed);
        if (end > start) candidate.loop = LoopRange{start, end};
        std::atomic_thread_fence(std::memory_order_acquire);
        if (before == sequence_.load(std::memory_order_acquire)) {result=candidate;return true;}
    }
    return false;
}
RealtimeState AudioEngine::state() const {
    RealtimeState result;if(try_state(result))return result;
    throw std::runtime_error("audio state busy; poll again");
}
bool AudioEngine::anticipation_safe() const noexcept {
    if(graph_.performance)return false;
    if(!graph_.editor_renderers.empty())return false;
    for(const auto& voice:graph_.voices)if(voice.renderer)return false;
    if(graph_.external_midi)return false;
    for(const auto& notes:graph_.midi_notes)if(!notes.empty())return false;
    for(const auto& events:graph_.midi_events)if(!events.empty())return false;
    if(!graph_.midi_recordings.empty())return false;
    for(bool live:graph_.live_midi)if(live)return false;
    if(!graph_.monitor.empty() || !graph_.recordings.empty())return false;
    const auto safe=[](const auto& chain){return !chain||chain->anticipation_safe();};
    if(!safe(graph_.processors)||!safe(graph_.master_inserts))return false;
    for(const auto& chain:graph_.inserts)if(!safe(chain))return false;
    return true;
}
std::uint64_t AudioEngine::control_revision() const noexcept {
    auto revision=control_revision_.load(std::memory_order_acquire);
    if(graph_.processors)revision+=graph_.processors->control_revision();
    if(graph_.master_inserts)revision+=graph_.master_inserts->control_revision();
    for(const auto& chain:graph_.inserts)if(chain)revision+=chain->control_revision();
    return revision;
}
void AudioEngine::rebase_head(const RealtimeState& head) noexcept {
    rt_=head;metronome_.reset();pending_seek_.reset();pending_play_anchor_=false;reset_compensation();
    if (graph_.processors)
      graph_.processors->reset_anticipation();
    if (graph_.master_inserts)
      graph_.master_inserts->reset_anticipation();
    for(std::size_t t=0;t<graph_.inserts.size();++t)if(domain_owned_[t]&&graph_.inserts[t])graph_.inserts[t]->reset_anticipation();
}
AudioEngine::MixHead AudioEngine::mix_head() const noexcept {
    return {mix_gain_,mix_target_,mix_step_,send_gain_,send_target_,send_step_,gate_,gate_target_,gate_step_,master_gain_,master_target_,master_step_,mix_ramp_};
}
void AudioEngine::restore_mix(const MixHead& mix) noexcept {
    mix_gain_=mix.gain;mix_target_=mix.target;mix_step_=mix.step;send_gain_=mix.send;send_target_=mix.send_target;send_step_=mix.send_step;
    gate_=mix.gate;gate_target_=mix.gate_target;gate_step_=mix.gate_step;master_gain_=mix.master;master_target_=mix.master_target;master_step_=mix.master_step;mix_ramp_=mix.ramp;
}
void AudioEngine::apply_control(const Control& control) noexcept {
    if(control.performance_token!=graph_.performance_token&&control.kind!=ControlKind::stop&&control.kind!=ControlKind::pause)return;
    if(control.kind!=ControlKind::monitor && control.kind!=ControlKind::click){manual_revision_=control.serial;performance_arrived_=false;performance_action_=PerformanceAction::none;performance_stalled_=false;}

    if(!speculative_&&(control.kind==ControlKind::stop||control.kind==ControlKind::pause||control.kind==ControlKind::seek||control.kind==ControlKind::prepared_seek))
        riff_preview_.cancel_from_transport(control.serial);
    if(control.kind==ControlKind::seek||control.kind==ControlKind::prepared_seek)metronome_.reset();
    // Stop rewinds to play_start. Preserve the playing edge so the scheduler
    // releases keys and pedals without chasing continuous CC at the rewind.
    if(control.kind==ControlKind::stop&&rt_.playback==PlaybackState::playing)
        for(auto& lane:midi_playback_)lane.invalidate();
    if(control.kind==ControlKind::seek)for(auto& lane:midi_playback_)lane.forget();
    const bool capturing_loop=rt_.loop && (!graph_.recordings.empty() || !graph_.midi_recordings.empty());
    switch (control.kind) {
        case ControlKind::click: click_.playback=(control.a&1)!=0;click_.recording=(control.a&2)!=0;click_.accent=(control.a&4)!=0;click_.level=static_cast<int>(std::clamp(control.b,Sample{0},Sample{100}));
            click_.output_left=static_cast<int>((control.a>>8)&255)-1;
            click_.output_right=static_cast<int>((control.a>>16)&255)-1;
            if(click_.output_left>=static_cast<int>(config_.output_channels)||click_.output_right>=static_cast<int>(config_.output_channels)){click_.playback=click_.recording=false;click_.output_left=click_.output_right=-1;}
            metronome_.reset();break;
        case ControlKind::monitor: monitor_enabled_ = control.a != 0; break;
        case ControlKind::play: if(graph_.performance && (rt_.sample<graph_.performance->start||rt_.sample>=graph_.performance->end)){rt_.sample=graph_.performance->start;metronome_.reset();} if (rt_.playback != PlaybackState::playing) { rt_.play_start=rt_.sample; pending_play_anchor_=pending_seek_.has_value(); } if(rt_.count_remaining){count_started_=true;rt_.playback=PlaybackState::paused;}else rt_.playback = PlaybackState::playing; break;
        case ControlKind::pause:
            if(graph_.external_midi)graph_.external_midi->panic();
            rt_.count_remaining=0;count_started_=false;metronome_.reset();
            if (rt_.playback == PlaybackState::playing) rt_.playback = PlaybackState::paused;
            break;
        case ControlKind::stop:
            ++midi_router_epoch_;
            routed_monitor_seen_=false;
            if(graph_.external_midi)graph_.external_midi->panic();
            rt_.count_remaining=0;count_started_=false;metronome_.reset();
            audition_tails_={};audition_live_busy_={};audition_live_notes_={};audition_live_sustain_={};
            reset_compensation();
            pending_seek_.reset(); pending_play_anchor_=false;
            if(!graph_.performance)rt_.sample=rt_.play_start;
            else if(rt_.playback==PlaybackState::stopped)rt_.sample=graph_.performance->start;
            else if(graph_.performance->back_to_start)rt_.sample=std::clamp(rt_.play_start,graph_.performance->start,graph_.performance->end);
            rt_.playback = PlaybackState::stopped;
            if (graph_.processors) graph_.processors->panic();
            for(std::size_t t=0;t<graph_.inserts.size();++t)if(domain_owned_[t]&&graph_.inserts[t])graph_.inserts[t]->panic();
            if (graph_.master_inserts) graph_.master_inserts->panic();
            break;
        case ControlKind::prepared_seek:
            if (capturing_loop) break;
            if(graph_.external_midi)graph_.external_midi->panic();
            if (!graph_.recordings.empty()) { for (const auto& recorder : graph_.recordings) recorder->discontinuity(); break; }
            if (control.a >= 0 && control.a <= max_sample) pending_seek_ = graph_.performance?std::clamp(control.a,graph_.performance->start,graph_.performance->end):control.a;
            break;
        case ControlKind::seek:
            if (capturing_loop) break;
            if(graph_.external_midi)graph_.external_midi->panic();
            reset_compensation();
            pending_seek_.reset();
            if (!graph_.recordings.empty()) { for (const auto& recorder : graph_.recordings) recorder->discontinuity(); break; }
            if (control.a >= 0 && control.a <= max_sample) {
                ++midi_router_epoch_;
                if(routed_monitor_seen_){audition_live_notes_={};audition_live_sustain_={};audition_live_busy_={};}
                routed_monitor_seen_=false;
                rt_.sample = graph_.performance?std::clamp(control.a,graph_.performance->start,graph_.performance->end):control.a;
                if (graph_.processors) graph_.processors->panic();
                for(std::size_t t=0;t<graph_.inserts.size();++t)if(domain_owned_[t]&&graph_.inserts[t])graph_.inserts[t]->panic();
                if (graph_.master_inserts) graph_.master_inserts->panic();
            }
            break;
        case ControlKind::loop:
            if (capturing_loop) break;
            if (!graph_.recordings.empty()) { for (const auto& recorder : graph_.recordings) recorder->discontinuity(); break; }
            if (!graph_.midi_recordings.empty()) { for (const auto& capture : graph_.midi_recordings) capture.recorder->fail(); break; }
            if (control.a >= 0 && control.a < control.b && control.b <= max_sample && (!graph_.performance || (control.a>=graph_.performance->start && control.b<=graph_.performance->end)))
                rt_.loop = LoopRange{control.a, control.b};
            else if (control.a == 0 && control.b == 0) rt_.loop.reset();
            break;
        }
 }
void AudioEngine::consume_controls() noexcept {
    Control control;
    for(int i=0;i<63&&controls_.pop(control);++i){if(ahead_owner_)ahead_owner_->record_control(control);apply_control(control);if(mixed_owner_)++control_revision_;}
}
void AudioEngine::process(const float* input, float* output, std::uint32_t frames, std::uint32_t input_flags) noexcept {
    const ScopedNoDenormals no_denormals;
    if(!speculative_)callbacks_.fetch_add(1,std::memory_order_relaxed);
    if(!output||!frames||frames>config_.max_block){process_block(input,output,frames,input_flags);return;}
    if(!speculative_){const auto minimum=min_frames_.load(std::memory_order_relaxed);if(!minimum||frames<minimum)min_frames_=frames;if(frames>max_frames_.load(std::memory_order_relaxed))max_frames_=frames;}
    consume_controls();
    // In Direct mode the callback itself consumes the initial Play. Make
    // that transition visible before any raw capture can publish frames,
    // not only at the end of potentially expensive DSP processing.
    if(!speculative_&&(!graph_.recordings.empty()||!graph_.midi_recordings.empty())&&
       rt_.playback==PlaybackState::playing&&
       published_playback_.load(std::memory_order_relaxed)!=static_cast<int>(PlaybackState::playing))
        publish();
    if(pending_velocity_.load(std::memory_order_acquire)) adopt_midi_velocities();
    if(!graph_.performance&&(mixed_owner_||pending_transition_.load(std::memory_order_relaxed)))adopt_voice_transition();
    // Mixed PCM edits have a known delivered-sample boundary, independent of
    // loop/seek timeline position. Split a variable-size device block there.
    if(mixed_owner_){
        const auto first=mixed_owner_->clip_boundary(frames);
        if(first<frames){
            process_span(input,output,first,input_flags);
            if(!processing_fault_.load(std::memory_order_relaxed)){
                adopt_voice_transition();
                process_span(input?input+static_cast<std::size_t>(first)*config_.input_channels:nullptr,
                             output+static_cast<std::size_t>(first)*config_.output_channels,frames-first,input_flags);
            }else std::fill_n(output+static_cast<std::size_t>(first)*config_.output_channels,
                             static_cast<std::size_t>(frames-first)*config_.output_channels,0.f);
            return;
        }
    }
    process_span(input,output,frames,input_flags);
}
void AudioEngine::process_span(const float* input,float* output,std::uint32_t frames,std::uint32_t input_flags) noexcept {
    if(count_started_&&rt_.count_remaining&&!processing_fault_.load()){
        const auto count=static_cast<std::uint32_t>(std::min<Sample>(frames,rt_.count_remaining));
        const auto elapsed=graph_.count_frames-rt_.count_remaining;const auto now=midi_clock_ns();
        process_block(input,output,count,input_flags);
        if(processing_fault_.load()){rt_.count_remaining=0;count_started_=false;rt_.playback=PlaybackState::paused;publish();return;}
        for(std::uint32_t i=0;i<count;++i){const auto click=metronome_.count_sample(elapsed+i,graph_.count_beat_frames,graph_.count_beats,click_.accent,click_.level/100.f)*(click_.output_left<0?master_envelope_[i]:1.f);
            const auto add=[&](std::size_t c){auto& value=output[static_cast<std::size_t>(i)*config_.output_channels+c];value=std::clamp(value+click,-1.f,1.f);};
            if(click_.output_left>=0){add(static_cast<std::size_t>(click_.output_left));if(click_.output_right>=0)add(static_cast<std::size_t>(click_.output_right));}
            else if(graph_.master_outputs.empty()){for(std::uint32_t c=0;c<std::min(2U,config_.output_channels);++c)add(c);}else for(const auto c:graph_.master_outputs)add(c);
        }
        rt_.count_remaining-=count;
        if(!rt_.count_remaining){count_started_=false;rt_.playback=PlaybackState::playing;record_start_ns_=now+static_cast<std::uint64_t>(1e9*count/config_.sample_rate);metronome_.reset();if(mixed_owner_)++control_revision_;}
        if(count<frames)process_block(input?input+static_cast<std::size_t>(count)*config_.input_channels:nullptr,output+static_cast<std::size_t>(count)*config_.output_channels,frames-count,input_flags);
        publish();return;
    }
    process_block(input,output,frames,input_flags);
}
void AudioEngine::jump_performance(Sample sample) noexcept {
    for(auto& voice:graph_.voices)if(voice.stream){if(voice.stream->end())++disk_underruns_;}
    rt_.sample=sample;pending_seek_.reset();performance_arrived_=false;metronome_.reset();reset_compensation();
    if(graph_.external_midi)graph_.external_midi->panic();
    if(graph_.processors)graph_.processors->panic();
    for(const auto& chain:graph_.inserts)if(chain)chain->panic();
    if(graph_.master_inserts)graph_.master_inserts->panic();
    for(auto& voice:graph_.voices)if(voice.stream)voice.stream->begin(voice.source_offset+std::clamp(sample-voice.start,Sample{0},voice.length-1));
}
bool AudioEngine::adopt_transition(bool play) noexcept {
    auto* next=pending_transition_.exchange(nullptr,std::memory_order_acq_rel);if(!next)return false;
    if(next->expected!=graph_.performance_token || next->mix!=last_mix_sent_.load(std::memory_order_acquire)){
        next->phase.store(TransitionPhase::cancelled,std::memory_order_release);return false;
    }
    next->phase.store(TransitionPhase::acquired,std::memory_order_release);
    for(auto& voice:graph_.voices)if(voice.stream){if(voice.stream->end())++disk_underruns_;}
    if(graph_.external_midi)graph_.external_midi->panic();
    swap_state(*next->next,true);rt_={};rt_.sample=graph_.performance?graph_.performance->start:0;rt_.play_start=rt_.sample;rt_.playback=play?PlaybackState::playing:PlaybackState::stopped;
    performance_arrived_=false;performance_action_=PerformanceAction::none;performance_stalled_=false;
    pending_seek_.reset();pending_play_anchor_=false;count_started_=false;record_start_ns_=0;
    audition_tails_={};audition_live_busy_={};audition_live_notes_={};audition_live_sustain_={};external_gate_.fill(true);midi_monitor_release_={};++midi_generation_;routed_monitor_seen_=false;
    domain_owned_.fill(true);domain_input_=nullptr;domain_output_=nullptr;domain_meters_={};channel_cost_ns_.fill(0);
    MixerUpdate mix;mix.count=graph_.mixer.size();mix.master_gain=graph_.master_gain;
    std::copy(graph_.mixer.begin(),graph_.mixer.end(),mix.tracks.begin());
    std::copy(graph_.input_monitoring.begin(),graph_.input_monitoring.end(),mix.input_monitoring.begin());
    std::copy(graph_.midi_monitor.begin(),graph_.midi_monitor.end(),mix.midi_monitor.begin());
    for(std::size_t i=0;i<graph_.sends.size();++i)for(std::size_t j=0;j<graph_.sends[i].size();++j){mix.send_gains[i][j]=graph_.sends[i][j].gain;mix.send_bypass[i][j]=graph_.sends[i][j].bypass;}
    set_mix(mix,false);monitor_enabled_=graph_.monitoring;
    for(auto& row:meter_peaks_)for(auto& peak:row)peak.store(0,std::memory_order_relaxed);
    for(auto& voice:graph_.voices)if(voice.stream)voice.stream->begin(voice.source_offset+std::clamp(rt_.sample-voice.start,Sample{0},voice.length-1));
    // Last access to next: control thread may now adopt metadata/retire old state.
    next->phase.store(TransitionPhase::adopted,std::memory_order_release);return true;
}
void AudioEngine::resolve_performance() noexcept {
    if(!graph_.performance)return;
    const auto advances=[](PerformanceAction action){return action==PerformanceAction::next||action==PerformanceAction::next_stopped;};
    // Late preparation is accepted by the device clock. Stop/Pause/seek clear
    // this natural-end request, so control polling can never restart manually stopped audio.
    if(rt_.playback!=PlaybackState::playing){
        if(rt_.playback!=PlaybackState::stopped||!advances(performance_action_)||
           !adopt_transition(performance_action_==PerformanceAction::next))return;
        if(rt_.playback!=PlaybackState::playing)return;
    }
    for(unsigned remaining=0;remaining<130;++remaining){
        const auto decision=performanceDecision(*graph_.performance,rt_.sample,rt_.loop,performance_arrived_);
        if(decision.action==PerformanceAction::none)return;
        if(decision.action==PerformanceAction::skip || decision.action==PerformanceAction::loop){jump_performance(decision.target);continue;}
        if(advances(decision.action)&&adopt_transition(decision.action==PerformanceAction::next)){
            if(rt_.playback!=PlaybackState::playing)return;
            continue;
        }
        performance_action_=decision.action;performance_arrived_=false;++performance_end_serial_;rt_.playback=PlaybackState::stopped;return;
    }
    performance_stalled_=true;performance_action_=PerformanceAction::stop;++performance_end_serial_;rt_.playback=PlaybackState::stopped;
}
namespace {
// Offline-only adapter. prime() performs bounded disk IO before DSP entry.
// render()/sample() merely select already decoded memory, including when the
// engine splits a block at tempo/processing boundaries.
class OfflineWavVoice final : public VoiceRenderer {
    std::shared_ptr<const WavFile> file_;
    Sample start_, offset_, length_;
    std::vector<float> cache_;
    Sample cache_first_{}, cache_end_{}, prepared_first_{}, prepared_end_{}, chunk_{};
    bool failed_{};
public:
    static constexpr Sample cache_frames=8192;
    explicit OfflineWavVoice(const Voice& voice)
        :file_(voice.asset->file),start_(voice.start),offset_(voice.source_offset),length_(voice.length),
         cache_(static_cast<std::size_t>(cache_frames)*file_->channels) {}
    void prime(Sample position, Sample frames) {
        prepared_first_=position;
        prepared_end_=position+frames;
        const auto first=std::max(position,start_);
        const auto last=std::min(prepared_end_,start_+length_);
        if(first>=last)return;
        const auto source=offset_+(first-start_);
        const auto end=offset_+(last-start_);
        if(source>=cache_first_&&end<=cache_end_)return;
        const auto count=std::min(cache_frames,offset_+length_-source);
        file_->read(source,std::span<float>(cache_).first(static_cast<std::size_t>(count)*file_->channels));
        cache_first_=source;
        cache_end_=source+count;
    }
    bool render(Sample position,std::uint32_t frames,double,double,processing::MeterContext,
                std::optional<LoopRange> loop) noexcept override {
        chunk_=position;
        const auto first=std::max(position,start_);
        const auto last=std::min(position+frames,start_+length_);
        failed_=loop.has_value()||position<prepared_first_||position+frames>prepared_end_||
            (first<last&&(offset_+(first-start_)<cache_first_||offset_+(last-start_)>cache_end_));
        return !failed_;
    }
    float sample(std::uint32_t frame,std::uint32_t channel) const noexcept override {
        const auto position=chunk_+frame;
        if(failed_||position<start_||position>=start_+length_||channel>=file_->channels)return 0.f;
        const auto source=offset_+(position-start_);
        if(source<cache_first_||source>=cache_end_)return 0.f;
        return cache_[static_cast<std::size_t>(source-cache_first_)*file_->channels+channel];
    }
    std::uint32_t channels() const noexcept override{return file_->channels;}
    bool failed() const noexcept override{return failed_;}
};
}
std::vector<bool> stem_render_dependencies(const RenderGraph& graph,std::span<const std::size_t> selected){
    const auto n=graph.mixer.size();
    if((!graph.outputs.empty()&&graph.outputs.size()!=n)||(!graph.sends.empty()&&graph.sends.size()!=n))
        throw std::invalid_argument("Invalid stem routing dimensions");
    std::vector<bool> needed(n);
    for(const auto index:selected){if(index>=n)throw std::invalid_argument("Invalid stem channel");needed[index]=true;}
    for(std::size_t i=0;i<n;++i){
        if(!graph.outputs.empty()&&graph.outputs[i]!=no_mixer_track&&graph.outputs[i]>=n)
            throw std::invalid_argument("Invalid stem output route");
        if(!graph.sends.empty())for(const auto& send:graph.sends[i])
            if(send.destination>=n)throw std::invalid_argument("Invalid stem send route");
    }
    bool changed;
    do{
        changed=false;
        for(std::size_t i=0;i<n;++i)if(!needed[i]){
            const bool main=!graph.outputs.empty()&&graph.outputs[i]!=no_mixer_track&&needed[graph.outputs[i]];
            const bool send=!graph.sends.empty()&&std::any_of(graph.sends[i].begin(),graph.sends[i].end(),
                [&](const auto& s){return s.gain!=0.f&&needed[s.destination];});
            if(main||send){needed[i]=true;changed=true;}
        }
    }while(changed);
    return needed;
}
namespace {
class OfflineRenderClock {
    using Clock=std::chrono::steady_clock;
    Clock::time_point deadline_=Clock::now();
#ifdef _WIN32
    // The usual Windows sleep tick can exceed several device blocks.
    HANDLE timer_=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                         TIMER_MODIFY_STATE|SYNCHRONIZE);
#endif
public:
    OfflineRenderClock()=default;
    OfflineRenderClock(const OfflineRenderClock&)=delete;
    OfflineRenderClock& operator=(const OfflineRenderClock&)=delete;
    ~OfflineRenderClock(){
#ifdef _WIN32
        if(timer_)CloseHandle(timer_);
#endif
    }
    void start_block(std::size_t frames,std::uint32_t rate){
        const auto period=std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(static_cast<double>(frames)/rate));
        if(Clock::now()<deadline_){
#ifdef _WIN32
            using TimerTicks=std::chrono::duration<LONGLONG,std::ratio<1,10'000'000>>;
            const auto ticks=std::chrono::ceil<TimerTicks>(deadline_-Clock::now()).count();
            LARGE_INTEGER due{};
            due.QuadPart=-std::max<LONGLONG>(1,ticks);
            if(!timer_||!SetWaitableTimer(timer_,&due,0,nullptr,nullptr,FALSE)||
               WaitForSingleObject(timer_,INFINITE)!=WAIT_OBJECT_0)
#endif
                std::this_thread::sleep_until(deadline_);
        }
        const auto now=Clock::now();
        if(now>deadline_+std::chrono::milliseconds(100))deadline_=now;
        deadline_+=period;
    }
};
}
static OfflineRenderResult render_range(RenderConfig config, RenderGraph graph, Sample begin, Sample end,
                                        const OfflineRenderCallbacks& callbacks,
                                        std::span<const std::size_t> selected,
                                        const OfflineStemRenderCallbacks* stem_callbacks,
                                        OfflineRenderSpeed speed) {
    if (begin<0 || end<=begin || end>max_sample || config.output_channels<2 ||
        (stem_callbacks ? !stem_callbacks->write_stem : !callbacks.write_stereo))
        throw std::invalid_argument("invalid offline render range or sink");
    if(stem_callbacks) {
        if(config.output_channels!=2 || selected.empty() || selected.size()>max_mixer_tracks ||
           (!graph.outputs.empty() && graph.outputs.size()!=graph.mixer.size()) ||
           (!graph.hardware_outputs.empty() && graph.hardware_outputs.size()!=graph.mixer.size()))
            throw std::invalid_argument("invalid offline stem selection or stereo configuration");
        std::array<bool,max_mixer_tracks> seen{};
        for(const auto track:selected) {
            if(track>=graph.mixer.size() || track>=seen.size() || seen[track] ||
               (!graph.outputs.empty() && graph.outputs[track]!=no_mixer_track) ||
               (!graph.hardware_outputs.empty() && !graph.hardware_outputs[track].empty()))
                throw std::invalid_argument("stem must be a unique channel routed directly to Master");
            seen[track]=true;
        }
        // Keep original mixer slots and routes for mute/solo admission, but
        // remove independent voices and DSP before allocating offline caches.
        const auto needed=stem_render_dependencies(graph,selected);
        const auto n=needed.size();
        if((!graph.inserts.empty()&&graph.inserts.size()!=n)||
           (!graph.midi_notes.empty()&&graph.midi_notes.size()!=n)||
           (!graph.midi_events.empty()&&graph.midi_events.size()!=n))
            throw std::invalid_argument("Invalid stem graph dimensions");
        for(const auto& voice:graph.voices)if(voice.mixer_track!=no_mixer_track&&voice.mixer_track>=n)
            throw std::invalid_argument("Invalid stem voice route");
        std::erase_if(graph.voices,[&](const auto& voice){return voice.mixer_track==no_mixer_track||!needed[voice.mixer_track];});
        for(std::size_t i=0;i<n;++i)if(!needed[i]){
            if(!graph.inserts.empty())graph.inserts[i].reset();
            if(!graph.midi_notes.empty())graph.midi_notes[i].clear();
            if(!graph.midi_events.empty())graph.midi_events[i].clear();
        }
        // Stems are compensated Master inputs, not nonlinear Master outputs.
        graph.processors.reset();
        graph.master_inserts.reset();
        graph.master_gain=1.f;
    }
    if (graph.performance || graph.external_midi || graph.recording || !graph.recordings.empty() ||
        !graph.midi_recordings.empty() || std::any_of(graph.voices.begin(),graph.voices.end(),[](const auto& voice){
            return voice.renderer || (voice.stream && (!voice.asset || !voice.asset->file));
        }))
        throw std::invalid_argument("offline graph contains an unsupported capture, renderer or external route");
    // VST3 chains must be prepared for this renderer. An offline graph may
    // explicitly borrow its instrument while the live DSP owner is stopped.
    const auto require_offline=[](const std::shared_ptr<processing::PreparedGraph>& chain){
        if(chain&&!chain->config().offline&&std::any_of(chain->snapshot().graph->nodes.begin(),
            chain->snapshot().graph->nodes.end(),[](const auto& node){return node.format==processing::ProcessorFormat::vst3;}))
            throw std::invalid_argument("offline render requires an offline VST3 graph");
    };
    require_offline(graph.processors);require_offline(graph.master_inserts);
    for(const auto& chain:graph.inserts)require_offline(chain);
    // Keep references for non-RT fault inspection before publishing a block.
    auto chains=graph.inserts;
    chains.push_back(graph.processors);chains.push_back(graph.master_inserts);
    std::vector<Sample> realtime_boundaries;
    const bool paced=speed==OfflineRenderSpeed::realtime;
    const bool borrowed_instruments=std::any_of(chains.begin(),chains.end(),[](const auto& chain){
        return chain&&chain->borrows_instrument();
    });
    // Expose progress and cancellation between blocks of the borrowed VSTi.
    if(paced||borrowed_instruments) {
        if(config.processing_block)config.max_block=std::min(config.max_block,config.processing_block);
        for(const auto& chain:graph.inserts)if(chain)
            config.max_block=std::min(config.max_block,chain->config().max_block);
    }
    if(paced) {
        // Pace the actual processing chunks, including tempo and meter splits.
        for(const auto& point:graph.tempos)realtime_boundaries.push_back(point.sample);
        for(const auto& point:prepare_meters(graph.click_time,config.sample_rate))
            realtime_boundaries.push_back(point.sample);
        std::sort(realtime_boundaries.begin(),realtime_boundaries.end());
    }
    // No ReadAhead worker or full-file preload for disk-backed voices. Reuse
    // immutable WAV metadata, but never reuse the live stream cursor.
    std::vector<std::shared_ptr<OfflineWavVoice>> disk_voices;
    std::size_t cache_bytes{};
    for(auto& voice:graph.voices)if(voice.asset&&voice.asset->file){
        voice.asset->validate();
        if(config.max_block>static_cast<std::uint32_t>(OfflineWavVoice::cache_frames))
            throw std::invalid_argument("offline disk blocks must be at most 8192 frames");
        cache_bytes+=static_cast<std::size_t>(OfflineWavVoice::cache_frames)*voice.asset->channels*sizeof(float);
        if(disk_voices.size()>=max_disk_readers) throw std::invalid_argument("Offline render exceeds 128 prepared disk readers");
        if(cache_bytes>256ULL*1024*1024) throw std::invalid_argument("Offline disk cache exceeds 256 MiB");
        auto reader=std::make_shared<OfflineWavVoice>(voice);
        voice.stream.reset();
        voice.renderer=reader;
        disk_voices.push_back(std::move(reader));
    }
    // Never read live input, emit count-in or touch an editor audition renderer.
    graph.monitoring=false;
    graph.monitor.clear();
    graph.editor_renderers.clear();
    graph.click.playback=graph.click.recording=false;
    graph.count_frames=0;
    // Offline has no device deadline. A vendor can legitimately take much
    // longer than the real-time worker watchdog on a block (disk streaming,
    // internal oversampling, sample loading). Run on the exclusive offline
    // owner for now; never reuse or time out a live DSP worker.
    config.processing_workers=1;
    config.worker_mmcss=false;
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(config,std::move(graph));
    const auto latency=static_cast<Sample>(engine->compensation().output);
    if (end>max_sample-latency) throw std::invalid_argument("offline render range plus latency exceeds timeline");
    // Start at project origin for deterministic preroll, including preceding
    // notes/FX. Skip compensated leading frames; emit exactly [begin,end).
    const Sample first=begin+latency, last=end+latency;
    OfflineRenderProgress progress{0,last,0,end-begin};
    OfflineRenderResult result{};
    const auto& continuation=stem_callbacks?stem_callbacks->continue_render:callbacks.continue_render;
    const auto keep_going=[&]{return !continuation || continuation(progress);};
    if (!keep_going()) return result;
    std::vector<float> scratch(static_cast<std::size_t>(config.max_block)*config.output_channels);
    std::vector<float> stereo(static_cast<std::size_t>(config.max_block)*2);
    std::vector<std::vector<float>> stem_buffers(selected.size());
    std::vector<StemBlockCapture> captures(selected.size());
    for(std::size_t i=0;i<selected.size();++i) {
        stem_buffers[i].resize(stereo.size());
        captures[i].track=selected[i];
    }
    if (!engine->enqueue({ControlKind::play})) throw std::runtime_error("offline transport start failed");
    struct BorrowedInstruments {
        std::vector<processing::PreparedGraph*> started;
        ~BorrowedInstruments(){for(auto* chain:started)chain->end_borrowed_instrument_render();}
    } borrowed;
    borrowed.started.reserve(chains.size());
    for(const auto& chain:chains)if(chain&&chain->borrows_instrument()){
        chain->begin_borrowed_instrument_render(speed);
        borrowed.started.push_back(chain.get());
    }
    std::optional<OfflineRenderClock> clock;
    if(paced)clock.emplace();
    while (progress.processed<last) {
        auto count=static_cast<std::size_t>(std::min<Sample>(config.max_block,last-progress.processed));
        if(paced) {
            const auto boundary=std::upper_bound(realtime_boundaries.begin(),realtime_boundaries.end(),progress.processed);
            if(boundary!=realtime_boundaries.end())
                count=static_cast<std::size_t>(std::min<Sample>(count,*boundary-progress.processed));
            clock->start_block(count,config.sample_rate);
        }
        // A read failure propagates before any DSP or sink write for this block.
        for(const auto& reader:disk_voices)reader->prime(progress.processed,static_cast<Sample>(count));
        auto output=std::span<float>(stereo).first(count*2);
        for(std::size_t i=0;i<captures.size();++i)
            captures[i].stereo=std::span<float>(stem_buffers[i]).first(count*2);
        const auto rendered=engine->render_master_block(std::span<float>(scratch).first(count*config.output_channels),output,captures);
        const auto location=" at sample "+std::to_string(progress.processed)+" ("+
            std::to_string(static_cast<double>(progress.processed)/config.sample_rate)+" s)";
        for(std::size_t i=0;i<chains.size();++i)if(chains[i]&&chains[i]->failed()){
            const auto instrument=chains[i]->failed_borrowed_instrument();
            if(speed==OfflineRenderSpeed::fast&&!instrument.empty())
                throw std::runtime_error(std::string(instrument)+" could not finish Fast Offline"+location+
                    ". Select Real Time (1×).");
            std::string detail=i+2<chains.size()?"mixer channel "+std::to_string(i+1):"Master";
            for(const auto& node:chains[i]->snapshot().graph->nodes)detail+=" ["+node.processor_id+"]";
            throw std::runtime_error("Offline plugin processing failed: "+detail+location);
        }
        if(!rendered){
            if(std::any_of(disk_voices.begin(),disk_voices.end(),[](const auto& voice){return voice->failed();}))
                throw std::runtime_error("Offline disk voice cache failed"+location);
            if(engine->metrics().worker_timeouts)throw std::runtime_error("Offline worker timeout"+location);
            throw std::runtime_error("Offline engine could not advance the render block"+location);
        }
        const Sample next=progress.processed+static_cast<Sample>(count);
        const auto from=std::max(first,progress.processed);
        if (next>from) {
            const auto slice=[&](std::span<const float> block){
                const auto data=block.subspan(static_cast<std::size_t>(from-progress.processed)*2,
                                              static_cast<std::size_t>(next-from)*2);
                for(const float sample:data)result.peak=std::max(result.peak,std::abs(sample));
                return data;
            };
            if(stem_callbacks) {
                for(const auto& capture:captures)
                    stem_callbacks->write_stem(capture.track,slice(capture.stereo));
            } else callbacks.write_stereo(slice(output));
            progress.written+=next-from;
            result.frames_written=progress.written;
        }
        progress.processed=next;
        if (!keep_going()) return result;
    }
    result.completed=true;
    return result;
}
OfflineRenderResult render_master_range(RenderConfig config, RenderGraph graph, Sample begin, Sample end,
                                        const OfflineRenderCallbacks& callbacks, OfflineRenderSpeed speed) {
    return render_range(config,std::move(graph),begin,end,callbacks,{},nullptr,speed);
}
OfflineRenderResult render_stem_range(RenderConfig config, RenderGraph graph, Sample begin, Sample end,
                                      std::span<const std::size_t> tracks,
                                      const OfflineStemRenderCallbacks& callbacks, OfflineRenderSpeed speed) {
    return render_range(config,std::move(graph),begin,end,{},tracks,&callbacks,speed);
}
bool AudioEngine::render_master_block(std::span<float> device_scratch, std::span<float> stereo,
                                      std::span<const StemBlockCapture> stems) noexcept {
    const auto frames = stereo.size()/2;
    if (!frames || stereo.size()%2 || frames>config_.max_block || config_.output_channels<2 ||
        device_scratch.size()!=frames*config_.output_channels || speculative_ || ahead_owner_ || mixed_owner_ ||
        graph_.performance || graph_.external_midi || !graph_.recordings.empty() || !graph_.midi_recordings.empty() ||
        graph_.count_frames || rt_.count_remaining || processing_fault_.load(std::memory_order_relaxed) ||
        pending_transition_.load(std::memory_order_acquire) || pending_insert_switch_.load(std::memory_order_acquire) ||
        std::any_of(graph_.voices.begin(),graph_.voices.end(),[](const auto& voice){return static_cast<bool>(voice.stream);}))
        return false;
    if(!stems.empty()) {
        if(config_.output_channels!=2 || stems.size()>max_mixer_tracks)return false;
        std::array<bool,max_mixer_tracks> seen{};
        for(const auto& stem:stems) {
            if(stem.track>=graph_.mixer.size() || stem.track>=seen.size() || seen[stem.track] ||
               stem.stereo.size()!=stereo.size() || graph_.outputs[stem.track]!=no_mixer_track ||
               !graph_.hardware_outputs[stem.track].empty())return false;
            seen[stem.track]=true;
        }
    }
    consume_controls();
    if (rt_.playback!=PlaybackState::playing || rt_.loop || pending_seek_ || rt_.count_remaining ||
        rt_.sample>max_sample-static_cast<Sample>(frames)) return false;
    const auto end=rt_.sample+static_cast<Sample>(frames);
    std::fill(stereo.begin(),stereo.end(),0.f);
    process_block(nullptr,device_scratch.data(),static_cast<std::uint32_t>(frames),0,stereo.data(),stems);
    return !processing_fault_.load(std::memory_order_relaxed) && rt_.sample==end;
}
void AudioEngine::process_block(const float* input, float* output, std::uint32_t frames, std::uint32_t input_flags,
                                float* master_capture, std::span<const StemBlockCapture> stems) noexcept {
    const auto external_now=graph_.external_midi?midi_clock_ns():0;
    const ScopedNoDenormals no_denormals;
    profile_block_=profile_->enabled.load(std::memory_order_relaxed);
    std::uint64_t critical_ns{};
    if (!output || frames == 0 || frames > config_.max_block) {
        for (const auto& recorder : graph_.recordings) recorder->input_dropout();
        for(const auto& capture:graph_.midi_recordings)capture.recorder->fail();
        invalid_blocks_.fetch_add(1, std::memory_order_relaxed);
        // Silence an oversized but valid device buffer without indexing assets.
        if (output) std::fill_n(output, static_cast<std::size_t>(frames) * config_.output_channels, 0.0F);
        return;
    }
    // The device callback owns adoption. A same-engine ahead producer never
    // consumes a live channel switch.
    if(!speculative_)adopt_insert_switch();
    if(processing_fault_.load(std::memory_order_relaxed)) {
        if(mixed_owner_){rt_.playback=PlaybackState::paused;publish();}
        std::fill_n(output,static_cast<std::size_t>(frames)*config_.output_channels,0.f);
        for(const auto& recorder:graph_.recordings)recorder->input_dropout();
        for(const auto& capture:graph_.midi_recordings)capture.recorder->fail();
        return;
    }
    std::fill_n(direct_output_.data(),static_cast<std::size_t>(frames)*config_.output_channels,0.0f);
    for(auto& buffer:live_midi_buffers_)buffer.clear();
    for(std::size_t t=0;t<graph_.mixer.size();++t)if(midi_monitor_release_[t]){
        midi_monitor_release_[t]=false;
        // Release only monitored live notes/pedals on this device-owned track.
        // Playback MIDI and other instruments keep their state. Fixed buffers;
        // a pathological overflow falls back to the existing processor panic.
        auto& buffer=live_midi_buffers_[t];buffer.clear();bool overflow=false;
        const auto emit=[&](processing::MidiKind kind,std::uint8_t channel,std::uint8_t data){overflow=!buffer.push({0,kind,channel,data,0})||overflow;};
        for(std::size_t key=0;key<2048;++key)if(audition_live_notes_[t].test(key))emit(processing::MidiKind::note_off,static_cast<std::uint8_t>(key/128),static_cast<std::uint8_t>(key%128));
        for(std::size_t key=0;key<32;++key)if(audition_live_sustain_[t].test(key))emit(processing::MidiKind::cc,static_cast<std::uint8_t>(key/2),key%2?66:64);
        audition_live_notes_[t].reset();audition_live_sustain_[t].reset();audition_live_busy_[t]=0;
        if(overflow){buffer.clear();if(graph_.inserts[t])graph_.inserts[t]->panic();++midi_dropped_;}
    }

    const auto midi_now=graph_.midi_recordings.empty()?0:midi_clock_ns();
    // Source time advances during count, but the public transport remains at the visible origin.
    const bool counting=count_started_&&rt_.count_remaining>0;
    const bool loop_capture = rt_.loop && (!graph_.recordings.empty() || !graph_.midi_recordings.empty());
    // Feed capture sinks a continuous sample clock. Playback wraps independently.
    const auto capture_head = counting ? rt_.sample-rt_.count_remaining
        : loop_capture ? rt_.loop->start+loop_capture_frames_ : rt_.sample;
    LiveMidi midi;
    std::bitset<max_mixer_tracks> routed_monitor;
    for(int n=0;n<1023&&live_midi_queue_.pop(midi);++n){
        if(midi.generation!=midi_generation_.load(std::memory_order_relaxed))continue;
        if(midi.router_epoch&&midi.router_epoch!=midi_router_epoch())continue;
        if(midi.track>=graph_.live_midi.size()||!graph_.live_midi[midi.track]||midi.event.channel>15||midi.event.data1>127||midi.event.data2>127||static_cast<int>(midi.event.kind)<0||midi.event.kind>processing::MidiKind::poly_pressure){++midi_dropped_;continue;}
        for(const auto& capture:graph_.midi_recordings)if((!midi.router_epoch||midi.record_routed||capture.recorder->controller_write())&&capture.track==midi.track&&capture_head>=capture.recorder->start()&&(rt_.playback==PlaybackState::playing||counting)){
            const auto prefix_ns=static_cast<std::uint64_t>(1e9*(rt_.play_start-capture.recorder->start())/config_.sample_rate);
            const auto earliest=record_start_ns_>prefix_ns?record_start_ns_-prefix_ns:0;
            if(!earliest||!midi.timestamp_ns||midi.timestamp_ns>=earliest)capture.recorder->capture(midi_record_sample(capture_head,capture.recorder->start(),midi_now,midi.timestamp_ns,config_.sample_rate),midi.event,midi.riff_source,midi.riff_service);
        }
        if(midi.suppress_monitor||(!midi.router_epoch&&!graph_.midi_monitor[midi.track]))continue;
        if(midi.router_epoch){routed_monitor.set(midi.track);routed_monitor_seen_=true;}
        auto& tail=audition_tails_[midi.track];if(tail.pending){tail.off.offset=0;if(!live_midi_buffers_[midi.track].push(tail.off)){++midi_dropped_;midi_panic_=true;}}tail={};
        audition_live_busy_[midi.track]=config_.sample_rate/5;
        auto& held=audition_live_notes_[midi.track];auto& pedal=audition_live_sustain_[midi.track];const auto key=static_cast<std::size_t>(midi.event.channel)*128+midi.event.data1;
        if(midi.event.kind==processing::MidiKind::note_on)held.set(key,midi.event.data2!=0);else if(midi.event.kind==processing::MidiKind::note_off)held.reset(key);else if(midi.event.kind==processing::MidiKind::cc){if(midi.event.data1==64||midi.event.data1==66)pedal.set(midi.event.channel*2+(midi.event.data1==66?1:0),midi.event.data2>=64);if(midi.event.data1==120||midi.event.data1==123){for(std::size_t pitch=0;pitch<128;++pitch)held.reset(static_cast<std::size_t>(midi.event.channel)*128+pitch);pedal.reset(midi.event.channel*2);pedal.reset(midi.event.channel*2+1);}}
        midi.event.offset=0;
        if(!live_midi_buffers_[midi.track].push(midi.event)){++midi_dropped_;midi_panic_=true;for(const auto& capture:graph_.midi_recordings)capture.recorder->fail();}
    }
    for(int n=0;n<127&&audition_midi_queue_.pop(midi);++n){
        if(midi.generation!=midi_generation_.load(std::memory_order_relaxed))continue;
        if(midi.track>=graph_.live_midi.size()||!graph_.live_midi[midi.track]||midi.event.channel>15||midi.event.data1>127||midi.event.data2>127||(midi.event.kind!=processing::MidiKind::note_on&&midi.event.kind!=processing::MidiKind::note_off)){++midi_dropped_;continue;}
        auto& tail=audition_tails_[midi.track];
        const bool isolated=rt_.playback!=PlaybackState::playing&&!audition_live_busy_[midi.track]&&audition_live_notes_[midi.track].none()&&audition_live_sustain_[midi.track].none()&&(!monitor_enabled_||std::none_of(graph_.monitor.begin(),graph_.monitor.end(),[&](const auto& route){return route.mixer_track==midi.track||(route.mixer_track==no_mixer_track&&graph_.monitor_track==midi.track);}));
        if(midi.event.kind==processing::MidiKind::note_off&&midi.audition_release_ms&&isolated){tail.off=midi.event;tail.remaining=static_cast<std::uint32_t>(config_.sample_rate*std::min(2000U,midi.audition_release_ms)/1000);tail.fade=std::max(1U,tail.remaining/2);tail.active=tail.pending=true;continue;}
        if(tail.pending){tail.off.offset=0;if(!live_midi_buffers_[midi.track].push(tail.off)){++midi_dropped_;midi_panic_=true;}}tail={};
        midi.event.offset=0;if(!live_midi_buffers_[midi.track].push(midi.event)){++midi_dropped_;midi_panic_=true;}
    }
    if(rt_.playback==PlaybackState::playing)for(std::size_t t=0;t<graph_.mixer.size();++t){auto& tail=audition_tails_[t];if(tail.pending){tail.off.offset=0;if(!live_midi_buffers_[t].push(tail.off)){++midi_dropped_;midi_panic_=true;}}tail={};}
    if(midi_record_fault_.exchange(false))for(const auto& capture:graph_.midi_recordings)capture.recorder->fail();
    const bool midi_panic=midi_panic_.exchange(false);
    const bool joint_riff_reset=midi_reset_for_joint_riff_.exchange(false);
    if(midi_panic||joint_riff_reset){if(midi_panic)riff_preview_.discard();++midi_router_epoch_;routed_monitor_seen_=false;if(graph_.external_midi)graph_.external_midi->panic();audition_tails_={};audition_live_busy_={};audition_live_notes_={};audition_live_sustain_={};if(rt_.playback==PlaybackState::playing)for(const auto& capture:graph_.midi_recordings)capture.recorder->cut(capture_head);for(auto& buffer:live_midi_buffers_)buffer.clear();for(std::size_t t=0;t<graph_.inserts.size();++t)if(domain_owned_[t]&&graph_.live_midi[t]&&graph_.inserts[t])graph_.inserts[t]->panic();}
    // A later control prime can replace an earlier queued seek's warm target.
    // Pin/verify the candidate before changing RT position. If unavailable, keep
    // rendering the current head and retry next block; callback never waits.
    bool seek_pinned = false;
    if (pending_seek_) {
        bool ready = true;
        for (auto& voice : graph_.voices) if (owns_voice(voice)&&voice.stream) {
            const auto source = voice.source_offset+std::clamp(*pending_seek_-voice.start,Sample{0},voice.length-1);
            if (!voice.stream->try_begin(source,frames)) ready = false;
        }
        if (ready) {
            ++midi_router_epoch_;
            // These packets were accepted before the prepared seek took effect.
            for(std::size_t t=0;t<live_midi_buffers_.size();++t)if(routed_monitor.test(t))live_midi_buffers_[t].clear();
            if(routed_monitor_seen_){
                if(graph_.external_midi)graph_.external_midi->panic();
                audition_live_notes_={};audition_live_sustain_={};audition_live_busy_={};
            }
            routed_monitor_seen_=false;
            reset_compensation();rt_.sample = *pending_seek_; pending_seek_.reset(); seek_pinned = true;
            if(mixed_owner_)++control_revision_;
            if (pending_play_anchor_) { rt_.play_start=rt_.sample; pending_play_anchor_=false; }
            for (auto& voice : graph_.voices) if (owns_voice(voice)&&voice.stream)
                voice.stream->accept_seek(voice.source_offset+std::clamp(rt_.sample-voice.start,Sample{0},voice.length-1));
            if (graph_.processors) graph_.processors->panic();
            for(std::size_t t=0;t<graph_.inserts.size();++t)if(domain_owned_[t]&&graph_.inserts[t])graph_.inserts[t]->panic();
            if (graph_.master_inserts) graph_.master_inserts->panic();
        } else {
            for (auto& voice : graph_.voices) if (owns_voice(voice)&&voice.stream) (void)voice.stream->end();
        }
    }
    std::fill_n(output, static_cast<std::size_t>(frames) * config_.output_channels, 0.0F);
    MixerUpdate mix;
    for(int n=0;n<7&&mixer_controls_.pop(mix);++n){if(mix.performance_token!=graph_.performance_token)continue;if(ahead_owner_)ahead_owner_->record_mix(mix);set_mix(mix,true);}
    if(mixed_owner_)mixed_owner_->begin(frames);
    if(speculative_)last_render_mix_=mix_head();
    std::array<std::array<float,2>,max_mixer_tracks+1> block_peaks{};
    float peak{};
    if (input) for (std::size_t n=0; n<static_cast<std::size_t>(frames)*config_.input_channels; ++n)
        if (std::isfinite(input[n])) peak = std::max(peak,std::abs(input[n]));
    input_peak_.store(peak,std::memory_order_relaxed);
    if (rt_.playback == PlaybackState::playing||counting) for (const auto& recorder : graph_.recordings) {
        const auto skip=static_cast<std::uint32_t>(std::clamp(recorder->start()-capture_head,Sample{0},static_cast<Sample>(frames)));
        if(skip==frames)continue;
        if (input_flags & 3U) recorder->input_dropout();
        recorder->capture(input?input+static_cast<std::size_t>(skip)*config_.input_channels:nullptr,config_.input_channels,frames-skip,capture_head+skip);
    }
    if(rt_.playback==PlaybackState::playing||counting)for(const auto& capture:graph_.midi_recordings)if(capture_head+frames>capture.recorder->start())capture.recorder->advance(capture_head+frames);
    if (loop_capture && rt_.playback==PlaybackState::playing)
        loop_capture_frames_=std::min(loop_capture_frames_+frames,max_sample-rt_.loop->start);
    if (!input && monitor_enabled_ && !graph_.monitor.empty()) missing_inputs_.fetch_add(1, std::memory_order_relaxed);
    if (!seek_pinned) for (auto& voice : graph_.voices) if (owns_voice(voice)&&voice.stream) {
        if (!pending_seek_) voice.stream->cancel_seek();
        voice.stream->begin(voice.source_offset+std::clamp(rt_.sample-voice.start,Sample{0},voice.length-1));
    }
    const auto next_tempo=[&](Sample sample){return std::upper_bound(graph_.tempos.begin(),graph_.tempos.end(),sample,[](Sample sample,const auto& point){return sample<point.sample;});};
    const auto tempo_at=[&](Sample sample){RenderGraph::TempoSegment result;const auto next=next_tempo(sample);if(next!=graph_.tempos.begin())result=*(next-1);result.quarter+=static_cast<double>(sample-result.sample)*result.bpm/(60*config_.sample_rate);return result;};
    const auto next_meter=[&](Sample sample){return std::upper_bound(graph_.meters.begin(),graph_.meters.end(),sample,[](Sample sample,const auto& point){return sample<point.sample;});};
    const auto meter_at=[&](Sample sample,double quarter,double bpm){const auto next=next_meter(sample);const auto& point=*(next-1);const double width=point.numerator*4./point.denominator;const double bars=std::floor((std::max(0.,quarter-point.quarter)+bpm/(120.*config_.sample_rate))/width);return processing::MeterContext{point.numerator,point.denominator,point.quarter+bars*width,true};};
    std::array<MidiRecorder*,max_mixer_tracks> loop_midi{},controller_midi{};
    for(const auto& capture:graph_.midi_recordings){
        if(loop_capture)loop_midi[capture.track]=capture.recorder.get();
        if(capture.recorder->controller_write())controller_midi[capture.track]=capture.recorder.get();
    }
    std::uint64_t master_ns{};
    last_render_start_=rt_;
    processing::MidiBuffer overdub;
    for(std::uint32_t base=0;base<frames;){
        if(profile_block_){profile_duration_.fill(0);profile_path_.fill(0);}
        if(rt_.playback==PlaybackState::playing&&rt_.loop&&rt_.sample>=rt_.loop->end)
            rt_.sample=rt_.loop->start+(rt_.sample-rt_.loop->start)%(rt_.loop->end-rt_.loop->start);
        resolve_performance();
        const auto position=rt_.sample;const auto playing=rt_.playback==PlaybackState::playing;const auto tempo=tempo_at(position);const auto meter=meter_at(position,tempo.quarter,tempo.bpm);
        auto count=std::min(insert_block_size_,frames-base);
        if(playing){const auto next=next_tempo(position);if(next!=graph_.tempos.end())count=static_cast<std::uint32_t>(std::min<Sample>(count,next->sample-position));}
        if(playing){const auto next=next_meter(position);if(next!=graph_.meters.end())count=static_cast<std::uint32_t>(std::min<Sample>(count,next->sample-position));}
        if(playing && graph_.performance)count=static_cast<std::uint32_t>((std::min<Sample>)(count,nextPerformanceBoundary(*graph_.performance,rt_.sample,rt_.loop,performance_arrived_)-rt_.sample));
        if(playing&&rt_.loop)count=static_cast<std::uint32_t>(std::min<Sample>(count,rt_.loop->end-rt_.sample));
        if(graph_.external_midi){bool changed=false;for(std::size_t t=0;t<graph_.mixer.size();++t)if(graph_.external_midi_tracks[t]&&external_gate_[t]!=(gate_target_[t]>0)){external_gate_[t]=gate_target_[t]>0;changed=true;}
            if(changed){graph_.external_midi->panic();for(auto& scheduler:external_playback_)scheduler.invalidate();}}
        for(auto& buffer:chunk_midi_buffers_)buffer.clear();
        if(!speculative_)riff_preview_.render(chunk_midi_buffers_,count,midi_generation_.load(std::memory_order_relaxed),
            RiffPreviewClock{playing,playing||count_started_,position,tempo.quarter,tempo.bpm/(60.*config_.sample_rate),meter,rt_.loop},
            [&](std::size_t track,bool sync,bool /*stateful*/){
                return track<graph_.live_midi.size()&&graph_.live_midi[track]&&domain_owned_[track]&&track<graph_.inserts.size()&&graph_.inserts[track]&&
                    audition_live_notes_[track].none()&&audition_live_sustain_[track].none()&&(!base?live_midi_buffers_[track].view().empty():true)&&
                    (!sync||(!count_started_&&!graph_.performance&&graph_.recordings.empty()&&graph_.midi_recordings.empty()));
            },[&](std::size_t track,Sample begin,Sample end){return midi_playback_[track].preview_conflict(begin,end);},
            [&](std::size_t track,const MidiPlayback& preview,Sample position,std::uint32_t offset,processing::MidiBuffer& buffer){return midi_playback_[track].restore_preview_controls(preview,position,offset,buffer);},
            [&](std::size_t track){++midi_dropped_;if(track<graph_.inserts.size()&&graph_.inserts[track])graph_.inserts[track]->panic();});
        for(std::size_t t=0;t<chunk_midi_buffers_.size();++t){
            auto& buffer=chunk_midi_buffers_[t];if(!domain_owned_[t])continue;
            if(base==0)for(const auto& event:live_midi_buffers_[t].view())(void)buffer.push(event);
            auto& tail=audition_tails_[t];const bool externalTailDue=tail.pending&&tail.remaining<=count;auto externalOff=tail.off;
            if(externalTailDue){tail.off.offset=tail.remaining?tail.remaining-1:0;externalOff=tail.off;if(!buffer.push(tail.off)){++midi_dropped_;midi_panic_=true;}tail.pending=false;}
            overdub.clear();
            bool overdub_ok=true;
            if (playing && loop_midi[t]) {
                overdub_ok=loop_midi[t]->replay(capture_head+base,count,position+count==rt_.loop->end,overdub);
                for (const auto& event : overdub.view()) if(!buffer.push(event)) {overdub_ok=false;break;}
                if (!overdub_ok) {overdub.clear();midi_panic_=true;}
            }
            if(!overdub_ok||!midi_playback_[t].render(position,count,playing,buffer,false,riff_preview_.owns_controls(t),controller_midi[t],capture_head+base)){buffer.clear();++midi_dropped_;if(graph_.external_midi)graph_.external_midi->fail();if(t<graph_.inserts.size()&&graph_.inserts[t])graph_.inserts[t]->panic();}
            if(graph_.external_midi&&graph_.external_midi_tracks[t]){
                processing::MidiBuffer external;const bool gate=gate_target_[t]>0;
                if(gate&&base==0)for(auto event:live_midi_buffers_[t].view()){if(graph_.external_midi_channels[t]>=0)event.channel=static_cast<std::uint8_t>(graph_.external_midi_channels[t]);if(!external.push(event))graph_.external_midi->fail();}
                if(gate&&externalTailDue){if(graph_.external_midi_channels[t]>=0)externalOff.channel=static_cast<std::uint8_t>(graph_.external_midi_channels[t]);if(!external.push(externalOff))graph_.external_midi->fail();}
                if (gate) for(auto event:overdub.view()){
                    if(graph_.external_midi_channels[t]>=0)event.channel=static_cast<std::uint8_t>(graph_.external_midi_channels[t]);
                    if(!external.push(event)){graph_.external_midi->fail();break;}
                }
                if(!external_playback_[t].render(position,count,playing&&gate,external,false,false,controller_midi[t],capture_head+base,graph_.external_midi_channels[t])){graph_.external_midi->fail();external.clear();}
                for(const auto& event:external.view())(void)graph_.external_midi->push(t,event,external_now+static_cast<std::uint64_t>(base+event.offset)*1000000000ULL/config_.sample_rate,midi_generation_.load(std::memory_order_relaxed));
            }
        }
        for(auto& block:track_block_)std::fill_n(block.begin(),static_cast<std::size_t>(count)*config_.output_channels,0.f);
        const auto voice_end=std::min<Sample>(position+count,max_sample);
        const auto active_voices=playing?voice_index_->intersect(position,voice_end)
                                        :std::span<const std::size_t>{};
        for(const auto index:active_voices){
            const auto& voice=graph_.voices[index];
            if(owns_voice(voice)&&voice.renderer&&
               !voice.renderer->render(position,count,tempo.bpm,tempo.quarter,meter,rt_.loop))
                processing_fault_=true;
        }
        // Monitoring supplies the first contribution to each destination sample.
        if(input&&monitor_enabled_)for(std::uint32_t local=0;local<count;++local){
            const auto frame=base+local;
            const auto at=static_cast<std::size_t>(local)*config_.output_channels;
            const auto out=static_cast<std::size_t>(frame)*config_.output_channels;
            const auto in=static_cast<std::size_t>(frame)*config_.input_channels;
            for(const auto& route:graph_.monitor){
                const float sample=std::isfinite(input[in+route.input_channel])?input[in+route.input_channel]*route.gain:0;
                if(route.mixer_track!=no_mixer_track){
                    if(input_monitoring_[route.mixer_track])track_block_[route.mixer_track][at+route.output_channel]+=sample;
                }else if(graph_.monitor_track==no_mixer_track)output[out+route.output_channel]+=sample;
                else track_block_[graph_.monitor_track][at+route.output_channel]+=sample;
            }
        }
        for(const auto index:active_voices){
            const auto& voice=graph_.voices[index];
            if(!owns_voice(voice))continue;
            const auto first=std::max(position,voice.start);
            const auto end=std::min(voice_end,voice.start+voice.length);
            auto* destination=voice.mixer_track==no_mixer_track
                ?output+static_cast<std::size_t>(base)*config_.output_channels
                :track_block_[voice.mixer_track].data();
            for(auto sample_position=first;sample_position<end;++sample_position){
                const auto local=static_cast<std::uint32_t>(sample_position-position);
                const auto relative=sample_position-voice.start;
                const auto envelope=voice.envelope(relative);
                const auto source_frame=relative+voice.source_offset;
                const auto source=static_cast<std::size_t>(source_frame)*voice.asset->channels;
                const auto at=static_cast<std::size_t>(local)*config_.output_channels;
                for(const auto& route:voice.routes){
                    float sample{};
                    if(voice.renderer)sample=voice.renderer->sample(local,route.source_channel);
                    else if(voice.stream)(void)voice.stream->read(source_frame,route.source_channel,sample);
                    else sample=voice.asset->samples[source+route.source_channel];
                    destination[at+route.output_channel]+=sample*route.gain*envelope;
                }
            }
        }
        if(playing){
            rt_.sample=voice_end;
            if(position+count>max_sample)rt_.playback=PlaybackState::stopped;
        }
        job_base_=base;job_ramp_=mix_ramp_;job_frames_=count;job_position_=position;
        job_playing_=playing;job_tempo_=tempo.bpm;job_quarter_=tempo.quarter;job_meter_=meter;
        for(std::uint32_t local=0;local<count;++local)for(std::uint32_t c=0;c<config_.output_channels;++c){const auto out=static_cast<std::size_t>(base+local)*config_.output_channels+c;output[out]=legacy_delay_.sample(output[out],c);}
        for (const auto t : mix_order_) {
            if(workers_) {
                if(t==mix_order_.front() || mix_levels_[t]!=job_level_) {
                    job_level_=mix_levels_[t];job_frames_=count;job_position_=position;
                    job_playing_=playing;job_tempo_=tempo.bpm;job_quarter_=tempo.quarter;job_meter_=meter;
                    const auto jobs=static_cast<std::uint32_t>(channel_levels_[job_level_].size());
                    std::uint64_t total{},largest{};
                    for(const auto channel:channel_levels_[job_level_]){const auto cost=channel_cost_ns_[channel]*count;total+=cost;largest=std::max(largest,cost);}
                    const auto predicted=std::max(largest,total/(workers_->count()+1));
                    // First chunk measures serial cost. Avoid dispatch when predicted savings cannot cover calibrated wake cost.
                    const bool dispatch=jobs>1&&(!config_.adaptive_parallel||total>predicted+scheduler_overhead_ns_*2);
                    if(dispatch)parallel_batches_.fetch_add(1,std::memory_order_relaxed);
                    bool completed=true;
                    if(dispatch)completed=workers_->run(this,channel_job,jobs,config_.worker_wait_ms);
                    else for(std::uint32_t index=0;index<jobs;++index)channel_job(this,index);
                    if(!completed) {
                        processing_fault_.store(true,std::memory_order_relaxed);worker_timeouts_.fetch_add(1,std::memory_order_relaxed);
                        rt_.playback=PlaybackState::paused;
                        std::fill_n(output,static_cast<std::size_t>(frames)*config_.output_channels,0.f);
                        for(const auto& recorder:graph_.recordings)recorder->input_dropout();
        for(const auto& capture:graph_.midi_recordings)capture.recorder->fail();
                        // Leave worker-owned buffers/plugins/context intact until control-thread join.
                        for(auto& voice:graph_.voices)if(owns_voice(voice)&&voice.stream)(void)voice.stream->end();
                        publish();return;
                    }
                }
            } else process_channel(t);
            for(std::size_t c=0;c<2;++c)block_peaks[t][c]=std::max(block_peaks[t][c],channel_peaks_[t][c]);
            // Only the exclusive offline caller supplies captures. Workers have
            // joined, so the compensated post-fader route buffer is immutable.
            if(!stems.empty()) {
                const auto capture=std::find_if(stems.begin(),stems.end(),[t](const auto& s){return s.track==t;});
                if(capture!=stems.end()) {
                    auto destination=capture->stereo.subspan(static_cast<std::size_t>(base)*2,
                                                             static_cast<std::size_t>(count)*2);
                    for(std::size_t i=0;i<destination.size();++i) {
                        const float sample=route_contributions_[t][i];
                        destination[i]=std::isfinite(sample)?sample:0.f;
                    }
                }
            }
            if(domain_output_&&domain_owned_[t]) {
                const auto copy=[&](std::size_t edge,const auto& source){std::copy_n(source.data(),static_cast<std::size_t>(count)*config_.output_channels,
                    domain_output_+edge*static_cast<std::size_t>(domain_stride_)*config_.output_channels+static_cast<std::size_t>(base)*config_.output_channels);};
                copy(domain_edges_[t],route_contributions_[t]);
                for(std::size_t j=0;j<graph_.sends[t].size();++j)copy(domain_edges_[t]+1+j,send_contributions_[t][j]);
            }
            for(std::uint32_t local=0;local<count;++local){const auto at=static_cast<std::size_t>(local)*config_.output_channels;const auto out=static_cast<std::size_t>(base+local)*config_.output_channels;
            for (std::uint32_t c=0; c<config_.output_channels; ++c) {
                const float routed=route_contributions_[t][at+c];
                const auto destination = graph_.outputs[t];
                const auto& hardware = graph_.hardware_outputs[t];
                if (!hardware.empty()) {
                    if (hardware.size() == 1 && c < 2) direct_output_[out+hardware[0]] += routed*(config_.output_channels == 1 ? 1.0f : 0.5f);
                    else if (hardware.size() == 2 && c < 2) direct_output_[out+hardware[c]] += routed;
                }
                else if (destination == no_mixer_track) output[out+c] += routed;
                else track_block_[destination][at+c] += routed;
                for (std::size_t j=0; j<graph_.sends[t].size(); ++j) {
                    const auto& send = graph_.sends[t][j];
                    track_block_[send.destination][at+c] += send_contributions_[t][j][at+c];
                }
            }
            }
        }
        for(std::uint32_t local=0;local<count;++local){const auto frame=base+local;
        master_envelope_[frame] = master_gain_;
        if (mix_ramp_) {
            master_gain_ += master_step_;
            if (--mix_ramp_ == 0) { master_gain_ = master_target_; mix_gain_ = mix_target_; gate_ = gate_target_; send_gain_ = send_target_; }
        }
    }
        if(profile_block_){std::uint64_t longest{};for(const auto t:mix_order_){const auto path=profile_path_[t]+profile_duration_[t];longest=std::max(longest,path);
            const auto propagate=[&](std::size_t to){if(to!=no_mixer_track)profile_path_[to]=std::max(profile_path_[to],path);};propagate(graph_.outputs[t]);for(const auto& send:graph_.sends[t])propagate(send.destination);}
            critical_ns+=longest;}
        auto* master_audio=output+static_cast<std::size_t>(base)*config_.output_channels;
        if(!speculative_&&!master_capture)for(const auto& editor:graph_.editor_renderers)
            (void)editor->mix(master_audio,count,config_.output_channels,position,playing,tempo.bpm,tempo.quarter,meter,rt_.loop,graph_.recordings.empty()&&graph_.midi_recordings.empty()); // audition faults are isolated from clip playback
        for(std::size_t i=0;i<static_cast<std::size_t>(count)*config_.output_channels;++i)if(!std::isfinite(master_audio[i]))master_audio[i]=0;
        const auto master_start=profile_block_?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
        if(graph_.processors)graph_.processors->process(master_audio,count,position,playing,tempo.bpm,tempo.quarter,{},meter);
        if(graph_.master_inserts)graph_.master_inserts->process(master_audio,count,position,playing,tempo.bpm,tempo.quarter,{},meter);
        if(profile_block_)master_ns+=elapsed_ns(master_start);
        if(master_capture)for(std::uint32_t local=0;local<count;++local){
            const auto frame=base+local;
            for(std::uint32_t c=0;c<2;++c){
                const auto sample=master_audio[static_cast<std::size_t>(local)*config_.output_channels+c]*master_envelope_[frame];
                master_capture[static_cast<std::size_t>(frame)*2+c]=std::isfinite(sample)?sample:0.f;
            }
        }
        // Click follows the exact per-chunk transport/graph, including a mid-block handoff.
        const bool capturing=!graph_.recordings.empty()||!graph_.midi_recordings.empty();
        for(std::uint32_t local=0;local<count;++local){const auto frame=base+local;const auto offset=static_cast<std::size_t>(frame)*config_.output_channels;
            const auto click=rt_.count_remaining?0.f:metronome_.sample(position+local,playing&&(capturing?click_.recording:click_.playback),click_.accent,click_.level/100.f);
            if(click_.output_left<0){for(std::uint32_t c=0;c<(std::min)(2u,config_.output_channels);++c)output[offset+c]+=click;}
            else{direct_output_[offset+static_cast<std::size_t>(click_.output_left)]+=click;if(click_.output_right>=0)direct_output_[offset+static_cast<std::size_t>(click_.output_right)]+=click;}
        }
        if(playing)performance_arrived_=true;
        base+=count;
    }
    resolve_performance();
    for (auto& voice : graph_.voices) if (owns_voice(voice)&&voice.stream && voice.stream->end())
        disk_underruns_.fetch_add(1,std::memory_order_relaxed);
    if(profile_block_){(speculative_?profile_->ahead_master:profile_->device_master).record(master_ns,frames);
        (speculative_?profile_->ahead_path:profile_->device_path).record(critical_ns+master_ns,frames);}
    for (std::uint32_t frame=0; frame<frames; ++frame) {
        const auto offset = static_cast<std::size_t>(frame)*config_.output_channels;
        std::array<float,max_channels> master{};
        for (std::uint32_t c=0; c<config_.output_channels; ++c) {
            auto sample = output[offset+c]*master_envelope_[frame];
            if (!std::isfinite(sample)) sample = 0;
            master[c] = sample;
            if (c<2) block_peaks[max_mixer_tracks][c] = std::max(block_peaks[max_mixer_tracks][c],std::abs(sample));
            output[offset+c] = direct_output_[offset+c];
        }
        if (graph_.master_outputs.empty()) {
            for (std::uint32_t c=0; c<config_.output_channels; ++c) output[offset+c] += master[c];
        } else if (graph_.master_outputs.size() == 1) {
            output[offset+graph_.master_outputs[0]] += config_.output_channels == 1 ? master[0] : (master[0]+master[1])*0.5f;
        } else {
            output[offset+graph_.master_outputs[0]] += master[0]; output[offset+graph_.master_outputs[1]] += master[1];
        }
        for (std::uint32_t c=0; c<config_.output_channels; ++c) {
            auto& sample = output[offset+c]; if (!std::isfinite(sample)) sample = 0;
            if (sample > 1 || sample < -1) { clipped_.fetch_add(1,std::memory_order_relaxed); sample = std::clamp(sample,-1.0f,1.0f); }
        }
    }
    if(!speculative_&&!master_capture)mix_library_preview(output,frames,master_envelope_.data());
    last_render_meters_={};for(std::size_t t=0;t<max_mixer_tracks;++t)last_render_meters_.tracks[t]={block_peaks[t][0],block_peaks[t][1]};last_render_meters_.master={block_peaks[max_mixer_tracks][0],block_peaks[max_mixer_tracks][1]};
    if(!speculative_)for (std::size_t t=0; t<=max_mixer_tracks; ++t) for (std::size_t c=0; c<2; ++c)
        meter_peaks_[t][c].store(std::max(block_peaks[t][c],meter_peaks_[t][c].load(std::memory_order_relaxed)),std::memory_order_relaxed);
    // Normalize at an exact block boundary for coherent displayed loop position.
    if (rt_.loop && rt_.playback == PlaybackState::playing && rt_.sample >= rt_.loop->end)
        rt_.sample = rt_.loop->start + (rt_.sample - rt_.loop->start) % (rt_.loop->end - rt_.loop->start);
    if(mixed_owner_)mixed_owner_->end();
    publish();
}
void AudioEngine::observe(std::uint64_t ns, std::uint32_t frames, std::uint32_t flags) noexcept {
    // Backend-neutral bits: 1 input underflow, 2 input overflow,
    // 4 output underflow, 8 output overflow.
    if (flags & 1U) input_underflows_.fetch_add(1, std::memory_order_relaxed);
    if (flags & 2U) input_overflows_.fetch_add(1, std::memory_order_relaxed);
    if (flags & 4U) output_underflows_.fetch_add(1, std::memory_order_relaxed);
    if (flags & 8U) output_overflows_.fetch_add(1, std::memory_order_relaxed);
    measured_.fetch_add(1, std::memory_order_relaxed);
    if (ns > max_ns_.load(std::memory_order_relaxed)) max_ns_.store(ns, std::memory_order_relaxed);
    if (!frames) return;
    const double load = static_cast<double>(ns) * config_.sample_rate / (static_cast<double>(frames) * 1e9);
    if (load >= 1) deadlines_.fetch_add(1, std::memory_order_relaxed);
    const auto bin = static_cast<std::size_t>(std::clamp(std::ceil(load * 100), 0.0, 100.0));
    load_histogram_[bin].fetch_add(1, std::memory_order_relaxed);
}
void AudioEngine::set_profiling(bool enabled) noexcept {
    profile_->enabled.store(enabled,std::memory_order_relaxed);
    for(const auto& chain:control_graph().inserts)if(chain)chain->set_profiling(enabled);
    if (control_graph().processors)
      control_graph().processors->set_profiling(enabled);
    if (control_graph().master_inserts)
      control_graph().master_inserts->set_profiling(enabled);
}
EngineProfile AudioEngine::profile() const noexcept {EngineProfile p;p.enabled=profile_->enabled.load(std::memory_order_relaxed);p.channels=control_graph().mixer.size();
    for(std::size_t i=0;i<p.channels;++i){p.device[i]=profile_->device[i].read();p.ahead[i]=profile_->ahead[i].read();}
    for(std::size_t i=0;i<8;++i){p.device_workers[i]=profile_->device_workers[i].read();p.ahead_workers[i]=profile_->ahead_workers[i].read();}
    p.device_master=profile_->device_master.read();p.ahead_master=profile_->ahead_master.read();p.device_path=profile_->device_path.read();p.ahead_path=profile_->ahead_path.read();return p;
}
std::vector<std::shared_ptr<processing::PreparedGraph>> AudioEngine::profile_graphs() const {auto graphs=control_graph().inserts;graphs.resize(control_graph().mixer.size());graphs.push_back(control_graph().processors);graphs.push_back(control_graph().master_inserts);return graphs;}
Metrics AudioEngine::metrics() const {
    Metrics m;
    m.ahead_memory_bytes=ahead_memory_bytes_.load();
    m.anticipation_active=anticipation_active_.load();m.process_buffer_frames=process_buffer_frames_.load();m.ahead_buffered_frames=ahead_buffered_frames_.load();
    m.mixed_anticipation=mixed_anticipation_.load();m.monitoring_available=!control_graph().monitor.empty()||std::any_of(control_graph().live_midi.begin(),control_graph().live_midi.end(),[](bool v){return v;});m.monitoring_compensation_frames=processing_domains().monitoring_compensation_frames;
    m.ahead_underruns=ahead_underruns_.load();m.ahead_invalidations=ahead_invalidations_.load();m.ahead_max_process_ns=ahead_max_process_ns_.load();
    m.processing_workers=(control_info_?control_info_->workers:1)+(m.mixed_anticipation?1:0);
    m.audio_scheduled_workers=control_info_?control_info_->scheduled:0;
    m.parallel_batches=parallel_batches_.load();m.worker_timeouts=worker_timeouts_.load();m.processing_fault=processing_fault_.load();m.mixed_fault_reason=mixed_fault_reason_.load();
    m.scheduler_overhead_ns=control_info_?control_info_->overhead:0;
    m.input_peak = input_peak_.load();
    m.disk_underruns = disk_underruns_.load();
    for (const auto& voice : control_graph().voices) if (voice.stream) m.disk_errors += voice.stream->errors();
    m.callbacks = callbacks_.load(); m.input_overflows = input_overflows_.load();
    m.input_underflows = input_underflows_.load(); m.output_underflows = output_underflows_.load();
    m.output_overflows = output_overflows_.load(); m.deadline_misses = deadlines_.load();
    m.invalid_blocks = invalid_blocks_.load(); m.clipped_samples = clipped_.load();
    m.missing_inputs = missing_inputs_.load(); m.max_callback_ns = max_ns_.load();
    m.measured_callbacks = measured_.load(); m.min_frames = min_frames_.load(); m.max_frames = max_frames_.load();
    const auto percentile = [this](double fraction) {
        std::array<std::uint64_t, 101> bins{};
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < bins.size(); ++i) { bins[i] = load_histogram_[i].load(); total += bins[i]; }
        if (!total) return 0.0;
        const auto wanted = static_cast<std::uint64_t>(std::ceil(static_cast<double>(total) * fraction));
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < bins.size(); ++i) { sum += bins[i]; if (sum >= wanted) return static_cast<double>(i); }
        return 100.0;
    };
    m.p50_load_percent = percentile(0.5); m.p95_load_percent = percentile(0.95); m.p99_load_percent = percentile(0.99);
    return m;
}
EngineTransport::EngineTransport(std::shared_ptr<AudioEngine> engine, Timeline timeline)
    : engine_(std::move(engine)), timeline_(std::move(timeline)) {
    if (!engine_) throw std::invalid_argument("missing shared audio engine");
    last_ = state();
}
TransportState EngineTransport::state() const {
    RealtimeState s;
    if(!engine_->try_state(s))return last_; // control/UI projection, never a processing owner
    return {s.playback, s.sample, timeline_.musical_position(timeline_.to_ticks(s.sample)), s.loop};
}
void EngineTransport::rebind_timeline(Timeline timeline) {
    if (timeline.sample_rate() != engine_->config().sample_rate)
        throw std::invalid_argument("timeline sample rate must match audio device");
    (void)timeline.to_ticks(engine_->state().sample);
    timeline_ = std::move(timeline);
    poll();
}
void EngineTransport::send(Control control) {
    if (!engine_->enqueue(control)) throw std::runtime_error("audio command queue full; retry on control thread");
}
void EngineTransport::play() { send({ControlKind::play}); }
void EngineTransport::pause() { send({ControlKind::pause}); }
void EngineTransport::stop() {
    send({ControlKind::stop}); // stopping must work even when media disappears
    try { engine_->prime_streams(0); } catch (const std::exception&) {}
}
void EngineTransport::seek(Sample sample) {
    if (sample < 0 || sample > max_sample) throw std::invalid_argument("invalid seek");
    (void)timeline_.to_ticks(sample);
    engine_->prime_streams(sample);
    send({ControlKind::prepared_seek, sample});
}
void EngineTransport::set_loop(std::optional<LoopRange> loop) {
    if (loop && (loop->start < 0 || loop->end > max_sample || loop->start >= loop->end))
        throw std::invalid_argument("invalid loop");
    if (loop) { (void)timeline_.to_ticks(loop->start); (void)timeline_.to_ticks(loop->end); }
    engine_->prime_loop(loop);
    send({ControlKind::loop, loop ? loop->start : 0, loop ? loop->end : 0});
}
Connection EngineTransport::subscribe(std::function<void(const TransportState&)> callback) {
    return changes_.subscribe(std::move(callback));
}
void EngineTransport::poll() {
    auto next = state();
    if (next == last_) return;
    last_ = next;
    changes_.publish(last_);
}
} // namespace mrs::audio
