#include <mrs/processing.hpp>
#include <mrs/strip_spectrum.hpp>
#include <mutex>
#include <mrs/reverb.hpp>
#include <mrs/audio.hpp>
#include <mrs/delay.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <unordered_map>
#include <map>

namespace mrs::processing {
namespace {
template<class T> void sort_offsets(T* events, std::size_t size) noexcept {
    // Stable bounded insertion sort; std::stable_sort may allocate.
    for (std::size_t i = 1; i < size; ++i) {
        auto value = events[i];
        auto j = i;
        while (j && events[j-1].offset > value.offset) { events[j] = events[j-1]; --j; }
        events[j] = value;
    }
}
struct MidiCommand { std::uint16_t node{}; MidiEvent event; };
struct ParamCommand { std::uint16_t node{}; ParameterChange event; };
struct ParamBatch {std::array<ParamCommand,1024> changes{};std::size_t size{};};
}
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4324) // intentional SPSC alignment propagated into Impl
#endif
namespace {
std::atomic<std::uint64_t> nextInstanceIdentity{1};
std::mutex spectrumRegistryMutex;
std::map<std::pair<std::uint64_t,std::string>,std::weak_ptr<StripSpectrumTap>> spectrumRegistry;
void register_spectrum(std::uint64_t graph,const Id& slot,const std::shared_ptr<StripSpectrumTap>& tap) {
    const std::lock_guard lock(spectrumRegistryMutex);
    for(auto at=spectrumRegistry.begin();at!=spectrumRegistry.end();)if(at->second.expired())at=spectrumRegistry.erase(at);else ++at;
    spectrumRegistry[{graph,slot.value}]=tap;
}
}
std::shared_ptr<StripSpectrumTap> find_strip_spectrum(std::uint64_t graph,const Id& slot) {
    const std::lock_guard lock(spectrumRegistryMutex);
    const auto at=spectrumRegistry.find({graph,slot.value});
    return at==spectrumRegistry.end()?nullptr:at->second.lock();
}
struct PreparedGraph::Impl {
    const std::uint64_t identity{nextInstanceIdentity.fetch_add(1)};
    struct Edge { std::optional<std::size_t> from; float gain; CompensationDelay delay; };
    struct Node {
        std::shared_ptr<IProcessor> processor;
        std::shared_ptr<StripSpectrumTap> spectrum;
        std::vector<ParameterInfo> infos;
        std::vector<float> audio;
        std::vector<Edge> inputs;
        MidiBuffer midi, output;
        std::array<ParameterChange,event_capacity> parameters{};
        std::size_t parameter_count{};
        std::array<ParameterValue,max_automated_parameters> manual{};
        std::size_t manual_count{};
        std::vector<std::pair<std::uint32_t,std::size_t>> automation_index;
        struct WriteSlots {std::array<std::atomic<std::uint64_t>,max_automated_parameters> values{};std::atomic<unsigned> count{};};
        std::unique_ptr<WriteSlots> write_slots{std::make_unique<WriteSlots>()};
        // Render into this node's existing, bounded event buffer. Remember manual
        // controls separately so stopping or disabling Read restores the control.
        void automate(const Id& slot,std::span<const audio::PluginEnvelope> lanes,Sample position,
                      std::uint32_t frames,bool vst,bool writing,std::atomic<std::uint64_t>& dropped) noexcept {
            static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
            std::array<ParameterValue,max_automated_parameters> writes{};std::size_t writeCount{};
            if(writing&&write_slots->count.load(std::memory_order_acquire))for(const auto& item:write_slots->values){
                const auto packed=item.load(std::memory_order_acquire);if(!packed)continue;
                writes[writeCount++]={static_cast<std::uint32_t>(packed>>32),std::bit_cast<float>(static_cast<std::uint32_t>(packed)&0x7fffffffu)};
            }
            const auto writeValue=[&](std::uint32_t id){return std::find_if(writes.begin(),writes.begin()+writeCount,[&](const auto& v){return v.id==id;});};
            if(lanes.empty()&&!manual_count&&!writeCount)return;
            const auto overrides=[&](std::uint32_t id)->const audio::PluginEnvelope*{
                for(const auto& lane:lanes)if(lane.target.instance==slot&&lane.target.parameter==id&&lane.active(position,position+frames))return &lane;
                return nullptr;
            };
            for(std::size_t i=0;i<manual_count;){
                auto& saved=manual[i];
                if(vst)saved.value=processor->parameter_value(saved.id).value_or(saved.value);
                if(overrides(saved.id)||writeValue(saved.id)!=writes.begin()+writeCount){++i;continue;}
                const auto pending=std::find_if(parameters.begin(),parameters.begin()+parameter_count,[&](const auto& c){return c.id==saved.id;});
                if(pending==parameters.begin()+parameter_count){
                    if(parameter_count==event_capacity){++dropped;++i;continue;}
                    parameters[parameter_count++]={0,saved.id,saved.value,true};
                }
                saved=manual[--manual_count];
            }
            const auto active=std::count_if(lanes.begin(),lanes.end(),[&](const auto& lane){
                return lane.target.instance==slot&&lane.active(position,position+frames);
            });
            if(!active&&!writeCount)return;
            // Suppress only the exact mapped parameter in this node, at this
            // sample. The original source CC and other channels remain intact.
            std::size_t keptMidi{};
            for(const auto& event:midi.view()){
                const auto param=processor->mapped_midi_parameter(event);
                const auto it=param?std::lower_bound(automation_index.begin(),automation_index.end(),*param,
                    [](const auto& entry,auto key){return entry.first<key;}):automation_index.end();
                if(it!=automation_index.end()&&it->first==*param){
                    const auto* lane=overrides(*param);
                    if(writeValue(*param)!=writes.begin()+writeCount||(lane&&!lane->at(position+event.offset).empty()))continue;
                }
                midi.events[keptMidi++]=event;
            }
            midi.size=keptMidi;
            // Keep space for every other lane and MIDI-related VST3 changes.
            const auto capacity=static_cast<unsigned>(event_capacity/std::max<std::size_t>(1,static_cast<std::size_t>(active)+writeCount));
            const auto budget=vst?std::min(8u,capacity):capacity;
            for(const auto& lane:lanes){
                if(lane.target.instance!=slot||!lane.active(position,position+frames))continue;
                const auto id=lane.target.parameter;if(writeValue(id)!=writes.begin()+writeCount)continue;
                const auto at=std::lower_bound(automation_index.begin(),automation_index.end(),id,
                    [](const auto& entry,auto key){return entry.first<key;});
                if(at==automation_index.end()||at->first!=id)continue;
                const auto& info=infos[at->second];
                auto saved=std::find_if(manual.begin(),manual.begin()+manual_count,[&](const auto& v){return v.id==id;});
                if(saved==manual.begin()+manual_count){
                    if(manual_count==manual.size()){++dropped;continue;}
                    manual[manual_count++]={id,processor->parameter_value(id).value_or(info.initial)};
                }
                // A manual update in Read changes the return value, not this block.
                std::size_t kept=0;
                for(std::size_t k=0;k<parameter_count;++k){
                    if(parameters[k].id==id)saved->value=parameters[k].value;
                    else parameters[kept++]=parameters[k];
                }
                parameter_count=kept;
                audio::AutomationCursor curve(lane.points,position,TrackAutomationTarget::plugin);
                const auto steps=info.steps?info.steps:lane.steps;
                if(!lane.intervals.empty()){
                    // Include exact clip transitions before using the remaining event budget
                    // for continuous samples. No allocation, locks, or unbounded scan.
                    std::array<std::uint32_t,event_capacity> offsets{};
                    unsigned count{};
                    const auto add=[&](Sample sample,bool required){
                        if(sample<position||sample>=position+frames)return;
                        const auto offset=static_cast<std::uint32_t>(sample-position);
                        if(std::find(offsets.begin(),offsets.begin()+count,offset)!=offsets.begin()+count)return;
                        if(count>=budget){if(required)++dropped;return;}
                        offsets[count++]=offset;
                    };
                    add(position,true);
                    const auto global_end=position+frames;
                    unsigned inspected{};
                    for(auto interval=lane.first_interval(position);
                        interval!=lane.intervals.end()&&interval->begin<global_end;++interval){
                        if(inspected++>=event_capacity){++dropped;break;}
                        add(interval->begin,true);add(interval->end,true);
                        if(steps){
                            const auto& points=lane.clips[interval->curve].points;
                            const auto lower=std::max(position,interval->begin),upper=std::min(global_end,interval->end);
                            auto knot=std::upper_bound(points.begin(),points.end(),lower,
                                [](Sample s,const auto& p){return s<p.sample;});
                            for(;knot!=points.end()&&knot->sample<upper;++knot){
                                if(inspected++>=event_capacity){++dropped;break;}
                                add(knot->sample,true);
                            }
                        }
                    }
                    if(steps){
                        auto knot=std::upper_bound(lane.points.begin(),lane.points.end(),position,
                            [](Sample s,const auto& p){return s<p.sample;});
                        for(;knot!=lane.points.end()&&knot->sample<global_end;++knot){
                            if(inspected++>=event_capacity){++dropped;break;}
                            if(lane.at(knot->sample).data()==lane.points.data())add(knot->sample,true);
                        }
                    }else{
                        const auto n=std::min(budget,frames);
                        for(unsigned j=1;j<n;++j)add(position+j*(frames-1)/(n-1),false);
                    }
                    std::sort(offsets.begin(),offsets.begin()+count);
                    for(unsigned j=0;j<count;++j){
                        if(parameter_count==event_capacity){++dropped;break;}
                        const auto offset=offsets[j];const auto sample=position+offset;
                        const auto points=lane.at(sample);
                        float value=saved->value;
                        if(!points.empty()){
                            audio::AutomationCursor scoped(points,sample,TrackAutomationTarget::plugin);
                            auto normalized=double(scoped.value(sample,steps!=0));
                            if(steps)normalized=std::round(normalized*steps)/steps;
                            value=static_cast<float>(std::lerp(double(info.minimum),double(info.maximum),normalized));
                        }
                        parameters[parameter_count++]={offset,id,value,true};
                    }
                    continue;
                }
                const auto emit=[&](std::uint32_t offset){
                    if(parameter_count==event_capacity){++dropped;return;}
                    double v=curve.value(position+offset,steps!=0);
                    if(steps)v=std::round(v*steps)/steps;
                    parameters[parameter_count++]={offset,id,static_cast<float>(std::lerp(double(info.minimum),double(info.maximum),v)),true};
                };
                emit(0);
                if(steps){
                    auto point=std::upper_bound(lane.points.begin(),lane.points.end(),position,[](Sample s,const auto& p){return s<p.sample;});
                    for(unsigned n=1;point!=lane.points.end()&&point->sample<position+frames;++n,++point){
                        if(n>=budget){++dropped;break;}
                        emit(static_cast<std::uint32_t>(point->sample-position));
                    }
                }else if(lane.points.size()>1){
                    const auto n=std::min(budget,frames);
                    for(unsigned j=1;j<n;++j)emit(j*(frames-1)/(n-1));
                }
            }
            for(std::size_t i=0;i<writeCount;++i){
                const auto [id,value]=writes[i];const auto at=std::lower_bound(automation_index.begin(),automation_index.end(),id,[](const auto& e,auto key){return e.first<key;});
                if(at==automation_index.end()||at->first!=id)continue;
                const auto& info=infos[at->second];
                auto saved=std::find_if(manual.begin(),manual.begin()+manual_count,[&](const auto& v){return v.id==id;});
                if(saved==manual.begin()+manual_count){if(manual_count==manual.size()){++dropped;continue;}manual[manual_count++]={id,processor->parameter_value(id).value_or(info.initial)};}
                std::size_t kept=0;for(std::size_t k=0;k<parameter_count;++k)if(parameters[k].id!=id)parameters[kept++]=parameters[k];parameter_count=kept;
                if(parameter_count==event_capacity){++dropped;continue;}const auto normalized=info.steps?std::round(double(value)*info.steps)/info.steps:value;
                parameters[parameter_count++]={0,id,static_cast<float>(std::lerp(double(info.minimum),double(info.maximum),normalized)),true};
            }
        }
        bool bypass{}, full_bypass{};
        CompensationDelay bypass_delay;
    };
    GraphSnapshot snapshot;
    std::atomic<bool> profiling{};
    std::array<TimingCounter,max_nodes> timings;
    std::map<std::string,std::vector<ParameterValue>> last_parameters;
    ProcessConfig config;
    std::shared_ptr<PreparedGraph> instrument_source;
    OfflineRenderSpeed instrument_speed{OfflineRenderSpeed::fast};
    bool instrument_prepared{};
    std::atomic<bool> instrument_lent{}, borrowed_render_used{};
    ~Impl() {
        if(instrument_source){
            auto& source=*instrument_source->impl_;
            if(instrument_prepared)source.nodes.front().processor->restore_instrument_render();
            source.instrument_lent.store(false);
        }
    }
    // A negative value represents bypass, distinct from an enabled instrument at zero gain.
    std::atomic<float> instrument_output{1.f};
    float previous_instrument_gain{1.f};
    bool previous_instrument_bypass{};
    LatencyReport report;
    std::vector<Node> nodes;
    std::vector<std::size_t> order, outputs;
    std::vector<CompensationDelay> output_delays;
    std::unordered_map<std::string,std::size_t> index;
    audio::SpscQueue<MidiCommand,1024> midi_queue;
    audio::SpscQueue<ParamCommand,1024> parameter_queue;
    audio::SpscQueue<ParamBatch,64> batch_queue;
    audio::SpscQueue<MidiOutput,4096> output_queue;
    // Quiescent only. A queued yellow/active command must not overwrite a later PDC edit.
    void drain_controls() {
        const auto apply=[&](const auto& c){auto& n=nodes[c.node];if(c.event.id==UINT32_MAX)n.bypass=c.event.value>=0.5f;else {n.processor->set_parameter(c.event.id,c.event.value);n.processor->sync_controller(c.event.id,c.event.value);}};
        ParamCommand command;for(int i=0;i<1023&&parameter_queue.pop(command);++i)apply(command);
        ParamBatch batch;for(int i=0;i<63&&batch_queue.pop(batch);++i)for(std::size_t j=0;j<batch.size;++j)apply(batch.changes[j]);
    }
    std::atomic<bool> panic_requested{};
    std::atomic<std::uint64_t> control_revision{};
    std::atomic<bool> external_schedule{};
    std::atomic<std::uint64_t> dropped_midi{}, dropped_parameters{}, invalid{}, output_overflows{}, panics{};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif
PreparedGraph::PreparedGraph(GraphSnapshot snapshot, ProcessConfig config, ProcessorFactory factory,bool explicit_parameters,
                             std::shared_ptr<PreparedGraph> instrument_source,OfflineRenderSpeed speed)
    : impl_(std::make_unique<Impl>()) {
    if (!snapshot.graph || !factory || config.sample_rate < 8000 || config.sample_rate > 768000 ||
        !config.channels || config.channels > 64 || !config.max_block || config.max_block > 65536 ||
        (config.freeze_instrument&&!instrument_source))
        throw std::invalid_argument("invalid processor preparation");
    snapshot.graph->validate();
    const auto& state = *snapshot.graph;
    const auto samples = static_cast<std::size_t>(config.max_block) * config.channels;
    if (samples * sizeof(float) * state.nodes.size() > 128 * 1024 * 1024)
        throw std::invalid_argument("processor graph scratch budget exceeded");
    auto& p = *impl_; p.snapshot = std::move(snapshot); p.config = config;
    if(instrument_source) {
        const auto& source=*instrument_source->impl_;
        const auto& from=source.snapshot.graph->nodes;
        if(!config.offline||!config.instrument||explicit_parameters||!source.config.instrument||source.config.offline||
           config.sample_rate!=source.config.sample_rate||config.channels!=2||source.config.channels<2||
           from.empty()||state.nodes.empty()||source.order.empty()||source.order.front()!=0||
           from.front().format!=ProcessorFormat::vst3||state.nodes.front().format!=ProcessorFormat::vst3||
           from.front().id!=state.nodes.front().id||from.front().processor_id!=state.nodes.front().processor_id||
           from.front().plugin.class_id!=state.nodes.front().plugin.class_id||
           !source.nodes.front().processor->can_borrow_instrument(config.freeze_instrument))
            throw std::invalid_argument("The loaded VST3 instrument cannot be rendered with its current audio layout");
        if(instrument_source->impl_->instrument_lent.exchange(true))
            throw std::logic_error("The VST3 instrument is already reserved for rendering");
        p.instrument_source=std::move(instrument_source);
        p.instrument_speed=speed;
        if(!state.nodes.front().bypass) {
            auto& processor=*source.nodes.front().processor;
            p.instrument_prepared=true;
            try{
                processor.prepare_instrument_render(speed);
            }catch(const std::exception& error){
                const auto name=processor.instrument_name();
                throw std::runtime_error(std::string(name.empty()?std::string_view{from.front().processor_id}:name)+
                    " cannot use Fast Offline: "+error.what()+". Select Real Time (1×).");
            }
        }
        p.config.max_block=std::min(config.max_block,source.config.max_block);
    }
    p.nodes.resize(state.nodes.size());
    for (std::size_t i = 0; i < state.nodes.size(); ++i) p.index.emplace(state.nodes[i].id.value,i);
    for (std::size_t i = 0; i < state.nodes.size(); ++i) {
        auto& node = p.nodes[i]; const auto& saved = state.nodes[i];
        node.bypass = saved.bypass; node.full_bypass = saved.full_bypass;
        p.last_parameters[saved.id.value]=saved.parameters;
        if(i==0&&p.instrument_source) {
            node.processor=p.instrument_source->impl_->nodes.front().processor;
            node.infos=node.processor->parameters();
            node.audio.resize(samples);
            continue;
        }
        node.processor = factory(saved);
        if (!node.processor) throw std::invalid_argument("processor factory returned null");
        auto node_config=config;node_config.instrument=config.instrument&&i==0;
        node_config.freeze_instrument=false;
        node.processor->prepare(node_config);
        node.processor->restore(saved.plugin);
        node.infos = node.processor->parameters();
        if (node.infos.size() > 4096) throw std::invalid_argument("too many processor parameters");
        for (std::size_t a = 0; a < node.infos.size(); ++a) {
            const auto& info = node.infos[a];
            if (!std::isfinite(info.minimum) || !std::isfinite(info.maximum) ||
                !std::isfinite(info.initial) || info.minimum > info.maximum ||
                info.initial < info.minimum || info.initial > info.maximum)
                throw std::invalid_argument("invalid processor parameter metadata");
            for (std::size_t b = 0; b < a; ++b)
                if (node.infos[b].id == info.id) throw std::invalid_argument("duplicate processor parameter ID");
        }
        // Older hosts appended a complete parameter snapshot to opaque state.
        // Complete lists are legacy snapshots, not sparse host overrides;
        // replaying them (notably TH-U) can reset a restored preset over many blocks.
        const bool legacy_full_state=!explicit_parameters&&saved.format==ProcessorFormat::vst3&&!saved.plugin.component.empty()&&saved.parameters.size()>1&&
            static_cast<std::size_t>(std::count_if(node.infos.begin(),node.infos.end(),[](const auto& p){return p.automatable;}))==saved.parameters.size()&&
            std::all_of(saved.parameters.begin(),saved.parameters.end(),[&](const auto& value){return std::any_of(node.infos.begin(),node.infos.end(),[&](const auto& p){return p.id==value.id&&p.automatable;});});
        for (const auto& value : saved.parameters) {
            const auto it = std::find_if(node.infos.begin(),node.infos.end(),[&](const auto& info) { return info.id == value.id; });
            if (it == node.infos.end() || value.value < it->minimum || value.value > it->maximum ||
                (!legacy_full_state && !(saved.format==ProcessorFormat::vst3&&value.value==it->initial) && !node.processor->set_parameter(value.id,value.value)))
                throw std::invalid_argument("unsupported or out-of-range processor parameter");
        }
        node.audio.resize(samples);
        node.processor->warm();
        if(explicit_parameters && saved.format==ProcessorFormat::vst3) {
            // Materialize explicit controls before preparing PDC. A subsequent
            // ordinary rebuild can then use authoritative opaque state alone.
            const auto actual=node.processor->capture();
            node.processor->restore(actual);
            p.last_parameters[saved.id.value].clear();
        }
    }
    for(auto& node:p.nodes){
        for(std::size_t i=0;i<node.infos.size();++i){
            const auto& info=node.infos[i];
            if(info.automatable&&!info.hidden&&info.maximum>info.minimum)node.automation_index.emplace_back(info.id,i);
        }
        std::sort(node.automation_index.begin(),node.automation_index.end());
    }
    std::vector<std::size_t> degrees(state.nodes.size());
    for (const auto& edge : state.edges) {
        const auto to = p.index.at(edge.to.value);
        const auto from = edge.from ? std::optional<std::size_t>{p.index.at(edge.from->value)} : std::nullopt;
        p.nodes[to].inputs.push_back({from,edge.gain,{}});
        if (from) ++degrees[to];
    }
    for (std::size_t i = 0; i < degrees.size(); ++i) if (!degrees[i]) p.order.push_back(i);
    for (std::size_t i = 0; i < p.order.size(); ++i)
        for (const auto& edge : state.edges)
            if (edge.from && p.index.at(edge.from->value) == p.order[i])
                if (--degrees[p.index.at(edge.to.value)] == 0) p.order.push_back(p.index.at(edge.to.value));
    std::size_t delay_budget=64*1024*1024;
    std::vector<std::uint64_t> paths(state.nodes.size());
    for (auto index : p.order) {
        auto& node = p.nodes[index];
        std::uint64_t upstream = 0;
        std::optional<std::uint64_t> first;
        for (const auto& edge : node.inputs) {
            const auto latency = edge.from ? paths[*edge.from] : 0;
            if (first && *first != latency) p.report.parallel_paths_need_compensation = true;
            first = latency; upstream = std::max(upstream,latency);
        }
        const auto latency = node.processor->latency();
        const auto own = node.full_bypass ? 0u : latency;
        node.bypass_delay.prepare(latency,config.channels,delay_budget);
        for(auto& edge:node.inputs)edge.delay.prepare(upstream-(edge.from?paths[*edge.from]:0),config.channels,delay_budget);
        paths[index] = upstream + own;
        if(paths[index]>262144)throw std::invalid_argument("PDC processor path exceeds 262144 samples");
        const bool safe = node.processor->live_safe();
        p.report.nodes.push_back({state.nodes[index].id,own,paths[index],safe});
        p.report.live_safe = p.report.live_safe && safe;
    }
    std::optional<std::uint64_t> first;
    for (const auto& output : state.outputs) {
        const auto index = p.index.at(output.value); p.outputs.push_back(index);
        if (first && *first != paths[index]) p.report.parallel_paths_need_compensation = true;
        first = paths[index]; p.report.output = std::max(p.report.output,paths[index]);
    }
    p.output_delays.resize(p.outputs.size());
    for(std::size_t i=0;i<p.outputs.size();++i)p.output_delays[i].prepare(p.report.output-paths[p.outputs[i]],config.channels,delay_budget);
    p.report.compensation_applied=p.report.parallel_paths_need_compensation;
    p.report.parallel_paths_need_compensation=false;
    // Allocate and register only the live MR Strip observation endpoints.
    if(!config.offline)for(std::size_t i=0;i<state.nodes.size();++i)
        if(state.nodes[i].format==ProcessorFormat::native&&state.nodes[i].processor_id=="mrs.strip"){
            auto tap=std::make_shared<StripSpectrumTap>(config.sample_rate);
            register_spectrum(p.identity,state.nodes[i].id,tap);
            p.nodes[i].spectrum=std::move(tap);
        }
    if (p.report.output > config.live_latency_budget)
        p.report.live_safe = false;
}
PreparedGraph::~PreparedGraph() = default;
void PreparedGraph::reorder_serial(std::span<const Id> ids, std::span<const NativeInsert> slots) {
    if(!slots.empty() && slots.size()!=ids.size())throw std::invalid_argument("invalid serial bypass settings");
    auto& p=*impl_;
    if(ids.size()!=p.nodes.size()||ids.empty())throw std::invalid_argument("invalid insert permutation");
    if(p.outputs.size()!=1||p.outputs.front()!=p.order.back())throw std::invalid_argument("reorder requires a serial chain");
    for(std::size_t i=0;i<p.order.size();++i){const auto& edges=p.nodes[p.order[i]].inputs;
        if(edges.size()!=1||edges[0].gain!=1||edges[0].from!=(i?std::optional<std::size_t>{p.order[i-1]}:std::nullopt))throw std::invalid_argument("reorder requires a serial chain");}
    std::vector<std::size_t> order;
    for(const auto& id:ids){const auto at=p.index.find(id.value);
        if(at==p.index.end()||std::find(order.begin(),order.end(),at->second)!=order.end())throw std::invalid_argument("invalid insert permutation");
        order.push_back(at->second);}
    if(p.config.instrument&&order.front()!=0)throw std::invalid_argument("instrument must remain first");
    auto next=std::make_shared<GraphState>(*p.snapshot.graph);
    next->edges.clear();next->outputs={ids.back()};
    std::vector<std::vector<Impl::Edge>> inputs(p.nodes.size());
    LatencyReport report;std::uint64_t path{};
    for(std::size_t i=0;i<order.size();++i){const auto index=order[i];
        const auto from=i?std::optional<std::size_t>{order[i-1]}:std::nullopt;
        inputs[index].push_back({from,1,{}});
        next->edges.push_back({i?std::optional<Id>{ids[i-1]}:std::nullopt,ids[i],1});
        auto& saved=next->nodes[index];
        if(!slots.empty()){
            if(slots[i].id!=ids[i])throw std::invalid_argument("serial bypass slot mismatch");
            saved.bypass=slots[i].bypass;
            saved.full_bypass=slots[i].full_bypass;
        }
        const auto own=saved.full_bypass?0u:p.nodes[index].processor->latency();path+=own;
        if(path>262144)throw std::invalid_argument("PDC processor path exceeds 262144 samples");
        const auto safe=p.nodes[index].processor->live_safe();
        report.nodes.push_back({ids[i],own,path,safe});report.live_safe=report.live_safe&&safe;
    }
    report.output=path;report.live_safe=report.live_safe&&path<=p.config.live_latency_budget;
    next->validate();
    std::vector<std::size_t> outputs{order.back()};std::vector<CompensationDelay> delays(1);
    if(!slots.empty()){
        p.drain_controls();
        for(std::size_t i=0;i<p.nodes.size();++i){
            p.nodes[i].bypass=next->nodes[i].bypass;
            p.nodes[i].full_bypass=next->nodes[i].full_bypass;
        }
    }
    // Commit only after every allocating/validating operation succeeds. Existing
    // per-node bypass delays and all processor-owned memory remain untouched.
    for(std::size_t i=0;i<p.nodes.size();++i)p.nodes[i].inputs.swap(inputs[i]);
    p.order.swap(order);p.outputs.swap(outputs);p.output_delays.swap(delays);
    p.report=std::move(report);p.snapshot.graph=std::move(next);++p.control_revision;
}
const GraphSnapshot& PreparedGraph::snapshot() const { return impl_->snapshot; }
ProcessConfig PreparedGraph::config() const { return impl_->config; }
const LatencyReport& PreparedGraph::latency() const { return impl_->report; }
bool PreparedGraph::enqueue_midi(const Id& source, MidiEvent event) {
    event.validate();
    if (event.offset >= impl_->config.max_block) throw std::invalid_argument("MIDI offset exceeds prepared block");
    impl_->external_schedule=true;
    ++impl_->control_revision;
    if (event.kind == MidiKind::note_on && event.data2 == 0) event.kind = MidiKind::note_off;
    bool accepted = true;
    for (const auto& route : impl_->snapshot.graph->midi_routes) {
        if (route.source_port != source || (route.input_channel >= 0 && route.input_channel != event.channel)) continue;
        auto routed = event;
        if (route.output_channel >= 0) routed.channel = static_cast<std::uint8_t>(route.output_channel);
        if (event.kind == MidiKind::note_on || event.kind == MidiKind::note_off || event.kind == MidiKind::poly_pressure) {
            const int note = event.data1 + route.transpose;
            if (note < 0 || note > 127) continue;
            routed.data1 = static_cast<std::uint8_t>(note);
        }
        const auto index = impl_->index.at(route.target_node.value);
        if (!impl_->midi_queue.push({static_cast<std::uint16_t>(index),routed})) {
            ++impl_->dropped_midi; impl_->panic_requested = true; accepted = false;
        }
    }
    return accepted; // unmatched routes/filter drops are intentional
}
bool PreparedGraph::enqueue_parameter(const Id& node, ParameterChange change) {
    if (!std::isfinite(change.value) || change.offset >= impl_->config.max_block)
        throw std::invalid_argument("invalid parameter change");
    const auto found = impl_->index.find(node.value);
    if (found == impl_->index.end()) throw std::invalid_argument("unknown parameter node");
    const auto& infos = impl_->nodes[found->second].infos;
    const auto it = std::find_if(infos.begin(),infos.end(),[&](const auto& p) { return p.id == change.id; });
    if (it == infos.end() || !it->automatable || change.value < it->minimum || change.value > it->maximum)
        throw std::invalid_argument("unsupported automation parameter");
    if(change.offset)impl_->external_schedule=true;
    ++impl_->control_revision;
    if (!impl_->parameter_queue.push({static_cast<std::uint16_t>(found->second),change})) {
        ++impl_->control_revision;++impl_->dropped_parameters; return false;
    }
    ++impl_->control_revision;return true;
}
bool PreparedGraph::enqueue_parameters(const GraphState& state,bool compare_current) {
    ParamBatch batch;
    for(const auto& saved:state.nodes){const auto at=impl_->index.find(saved.id.value);if(at==impl_->index.end())throw std::invalid_argument("unknown insert node");
        if(saved.full_bypass!=impl_->nodes[at->second].full_bypass)
            throw std::invalid_argument("Full bypass requires quiescent PDC update");
        if(batch.size>=batch.changes.size())throw std::invalid_argument("parameter transaction too large");
        batch.changes[batch.size++]={static_cast<std::uint16_t>(at->second),{0,UINT32_MAX,saved.bypass?1.f:0.f}};
        for(const auto& v:saved.parameters){
            // The preprepared Rig rack uses hidden coherent state fields. Avoid
            // repeatedly queueing its unchanged private fields on every utility drag.
            if(saved.format==ProcessorFormat::vst3||(saved.processor_id=="mrs.rig"&&v.id>=32)) {
                const auto& old=impl_->last_parameters.at(saved.id.value);
                const auto cached=std::find_if(old.begin(),old.end(),[&](const auto& p){return p.id==v.id;});
                if(compare_current && saved.format==ProcessorFormat::vst3) {
                    // Include a reset even if DSP still has the baseline when
                    // an earlier, different batch is waiting for its callback.
                    if((cached==old.end()||*cached==v) && impl_->nodes[at->second].processor->parameter_value(v.id)==v.value)continue;
                } else if(cached!=old.end()&&*cached==v)continue;
            }
            const auto& infos=impl_->nodes[at->second].infos;const auto it=std::find_if(infos.begin(),infos.end(),[&](const auto& p){return p.id==v.id;});
            if(it==infos.end() || !std::isfinite(v.value) || v.value<it->minimum || v.value>it->maximum)throw std::invalid_argument("invalid insert parameter update");
            if (batch.size >= batch.changes.size())
              throw std::invalid_argument("parameter transaction too large");
            batch.changes[batch.size++] = {static_cast<std::uint16_t>(at->second), {0, v.id, v.value,saved.format==ProcessorFormat::vst3}};
        }
        if(saved.format==ProcessorFormat::vst3)for(const auto& old:impl_->last_parameters.at(saved.id.value)){
            if(std::none_of(saved.parameters.begin(),saved.parameters.end(),[&](const auto& p){return p.id==old.id;})){
                const auto& infos=impl_->nodes[at->second].infos;const auto it=std::find_if(infos.begin(),infos.end(),[&](const auto& p){return p.id==old.id;});
                if(it!=infos.end()){if(batch.size>=batch.changes.size())throw std::invalid_argument("parameter transaction too large");batch.changes[batch.size++]={static_cast<std::uint16_t>(at->second),{0,old.id,it->initial,true}};}
            }
        }
    }
    // Allocate/cache before publication; a full queue leaves every control and
    // model untouched. Publication and the final cache swap cannot allocate.
    auto nextParameters=impl_->last_parameters;
    for(const auto& n:state.nodes)nextParameters[n.id.value]=n.parameters;
    ++impl_->control_revision;
    if(!impl_->batch_queue.push(batch)){++impl_->control_revision;++impl_->dropped_parameters;return false;}
    ++impl_->control_revision;
    for(std::size_t i=0;i<batch.size;++i){const auto& c=batch.changes[i];if(c.event.id!=UINT32_MAX && impl_->snapshot.graph->nodes[c.node].format==ProcessorFormat::vst3)impl_->nodes[c.node].processor->sync_controller(c.event.id,c.event.value);}
    impl_->last_parameters.swap(nextParameters);
    return true;
}
bool PreparedGraph::stage_reverb(const Id& id,const ReverbImpulse& ir){
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())throw std::invalid_argument("Unknown MR Reverb node");
    auto* reverb=dynamic_cast<ReverbProcessor*>(impl_->nodes[at->second].processor.get());
    if(!reverb)throw std::invalid_argument("Node is not MR Reverb");
    if (!reverb->stage_impulse(ir))
      return false;
    ++impl_->control_revision;
    return true;
}
void PreparedGraph::collect_reverb_retired(){for(auto& n:impl_->nodes)if(auto* reverb=dynamic_cast<ReverbProcessor*>(n.processor.get()))reverb->collect_retired();}
void PreparedGraph::collect_reverb_retired(const Id& id){
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())throw std::invalid_argument("Unknown MR Reverb node");
    auto* reverb=dynamic_cast<ReverbProcessor*>(impl_->nodes[at->second].processor.get());
    if (!reverb)
      throw std::invalid_argument("Node is not MR Reverb");
    reverb->collect_retired();
}
bool PreparedGraph::stage_reverb_kernel(const Id& id,ReverbKernel& kernel){
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())throw std::invalid_argument("Unknown MR Reverb node");
    auto* reverb=dynamic_cast<ReverbProcessor*>(impl_->nodes[at->second].processor.get());
    if(!reverb)throw std::invalid_argument("Node is not MR Reverb");
    if (!reverb->stage_kernel(kernel))
      return false;
    ++impl_->control_revision;
    return true;
}
std::array<float,2> PreparedGraph::reverb_levels(const Id& id) const{
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())return {};
    const auto* processor=dynamic_cast<const ReverbProcessor*>(impl_->nodes[at->second].processor.get());return processor?processor->levels():std::array<float,2>{};
}
bool PreparedGraph::reverb_switching(const Id& id) const{
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())throw std::invalid_argument("Unknown MR Reverb node");
    const auto* reverb=dynamic_cast<const ReverbProcessor*>(impl_->nodes[at->second].processor.get());
    if (!reverb)
      throw std::invalid_argument("Node is not MR Reverb");
    return reverb->switching();
}
void PreparedGraph::warm_reverb(const Id& id){
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())throw std::invalid_argument("Unknown MR Reverb node");
    auto* reverb=dynamic_cast<ReverbProcessor*>(impl_->nodes[at->second].processor.get());
    if (!reverb)
      throw std::invalid_argument("Node is not MR Reverb");
    reverb->warm();
}
std::uint64_t PreparedGraph::reverb_tail_frames(const Id& id) const{
    const auto at=impl_->index.find(id.value);if(at==impl_->index.end())throw std::invalid_argument("Unknown MR Reverb node");
    const auto* reverb=dynamic_cast<const ReverbProcessor*>(impl_->nodes[at->second].processor.get());
    if (!reverb)
      throw std::invalid_argument("Node is not MR Reverb");
    return reverb->tail_frames();
}
void PreparedGraph::panic() noexcept { impl_->panic_requested = true; }
bool PreparedGraph::borrows_instrument() const noexcept { return static_cast<bool>(impl_->instrument_source); }
std::string_view PreparedGraph::failed_borrowed_instrument() const noexcept {
    if(!borrows_instrument()||!impl_->nodes.front().processor->failed())return {};
    const auto name=impl_->nodes.front().processor->instrument_name();
    return name.empty()?std::string_view{impl_->snapshot.graph->nodes.front().processor_id}:name;
}
std::string_view PreparedGraph::unrecovered_instrument() const noexcept {
    if(!impl_->config.instrument||impl_->nodes.empty()||
       !impl_->nodes.front().processor->instrument_recovery_failed())return {};
    const auto name=impl_->nodes.front().processor->instrument_name();
    return name.empty()?std::string_view{impl_->snapshot.graph->nodes.front().processor_id}:name;
}
std::string PreparedGraph::unrecovered_instrument_detail() const {
    if(unrecovered_instrument().empty())return {};
    return impl_->nodes.front().processor->instrument_recovery_detail();
}
void PreparedGraph::begin_borrowed_instrument_render(OfflineRenderSpeed speed) {
    if(speed!=impl_->instrument_speed)
        throw std::logic_error("VST3 instrument was reserved for a different render speed");
    if(!borrows_instrument()||impl_->borrowed_render_used.exchange(true))
        throw std::logic_error("The borrowed instrument render is single-use");
    if(!impl_->nodes.front().bypass){
        impl_->nodes.front().processor->begin_instrument_render(speed);
        panic();
    }
}
void PreparedGraph::end_borrowed_instrument_render() noexcept {
    if(!impl_->nodes.front().bypass){
        release_instrument_notes();
        impl_->nodes.front().processor->end_instrument_render();
    }
}
void PreparedGraph::set_instrument_output(float gain,bool bypass) noexcept {
    static_assert(std::atomic<float>::is_always_lock_free);
    impl_->instrument_output.store(bypass?-1.f:gain,std::memory_order_relaxed);
}
void PreparedGraph::adopt_instrument_output(float gain,bool bypass) noexcept {
    set_instrument_output(gain,bypass);
    impl_->previous_instrument_gain=bypass?0.f:gain;
}
void PreparedGraph::release_instrument_notes() noexcept {
    auto& graph=*impl_;
    if(!graph.config.instrument||graph.nodes.empty())return;
    auto& instrument=graph.nodes.front();
    instrument.processor->reset();
    MidiBuffer release;
    for(std::uint8_t channel=0;channel<16;++channel) {
        (void)release.push({0,MidiKind::cc,channel,64,0});
        (void)release.push({0,MidiKind::cc,channel,66,0});
        if(graph.instrument_source)(void)release.push({0,MidiKind::cc,channel,120,0});
        (void)release.push({0,MidiKind::cc,channel,123,0});
    }
    MidiBuffer discarded;
    std::fill_n(instrument.audio.data(),graph.config.channels,0.f);
    instrument.processor->process({{instrument.audio.data(),graph.config.channels},1,
        graph.config.channels,release.view(),{},discarded});
}

void PreparedGraph::reset_anticipation() noexcept {
    for(auto& node:impl_->nodes){node.processor->reset_anticipation();node.bypass_delay.reset();for(auto& edge:node.inputs)edge.delay.reset();}
    for(auto& delay:impl_->output_delays)delay.reset();
}
void PreparedGraph::process(float* audio, std::uint32_t frames,Sample position,bool playing,double tempo,double quarter,std::span<const MidiEvent> live_midi,MeterContext meter,std::span<const audio::PluginEnvelope> automation) noexcept {
    auto& p = *impl_;
    const bool profiling=p.profiling.load(std::memory_order_relaxed);
    if (!audio || !frames || frames > p.config.max_block) { ++p.invalid; return; }
    const auto instrumentOutput=p.instrument_output.load(std::memory_order_relaxed);
    const bool instrumentBypassed=p.config.instrument&&instrumentOutput<0.f;
    if(instrumentBypassed&&!p.previous_instrument_bypass)release_instrument_notes();
    p.previous_instrument_bypass=instrumentBypassed;
    for (auto& node : p.nodes) { node.midi.clear(); node.output.clear(); node.parameter_count = 0; }
    bool incoming_valid=live_midi.size()<=event_capacity;
    for(const auto& event:live_midi.first(std::min(live_midi.size(),event_capacity)))if(event.offset>=frames||event.channel>15||event.data1>127||event.data2>127||static_cast<int>(event.kind)<0||event.kind>MidiKind::poly_pressure)incoming_valid=false;
    if(!incoming_valid){++p.dropped_midi;p.panic_requested=true;}
    MidiCommand midi;
    // Bound the drain even if producer keeps writing.
    for (int i = 0; i < 1023 && p.midi_queue.pop(midi); ++i) {
        if (midi.event.offset >= frames) { ++p.invalid; p.panic_requested = true; continue; }
        if(instrumentBypassed&&midi.node==0)continue;
        if (!p.nodes[midi.node].midi.push(midi.event)) { ++p.dropped_midi; p.panic_requested = true; }
    }
    if (p.panic_requested.exchange(false)) {
        ++p.panics;
        for (auto& node : p.nodes) {
            node.processor->reset();node.bypass_delay.reset(); node.midi.clear();
            for(auto& edge:node.inputs)edge.delay.reset();
            for (std::uint8_t ch = 0; ch < 16; ++ch) {
                (void)node.midi.push({0,MidiKind::cc,ch,120,0});
                (void)node.midi.push({0,MidiKind::cc,ch,123,0});
            }
        }
        for(auto& delay:p.output_delays)delay.reset();
    }
    // New timeline/chased notes belong AFTER a pending Seek/Stop reset.
    // Queued old graph MIDI is still cleared by panic above.
    if(incoming_valid&&p.config.instrument&&!instrumentBypassed&&!p.nodes.empty())for(const auto& event:live_midi)if(!p.nodes.front().midi.push(event)){++p.dropped_midi;p.panic_requested=true;p.nodes.front().midi.clear();break;}
    ParamCommand param;
    for (int i = 0; i < 1023 && p.parameter_queue.pop(param); ++i) {
        auto& node = p.nodes[param.node];
        if (param.event.offset >= frames) { ++p.invalid; continue; }
        if (node.parameter_count == event_capacity) { ++p.dropped_parameters; continue; }
        node.parameters[node.parameter_count++] = param.event;
    }
    ParamBatch batch;
    // Last complete transaction wins at the block boundary. No partial EQ state.
    for(int i=0;i<63 && p.batch_queue.pop(batch);++i) {
        for(std::size_t j=0;j<batch.size;++j){const auto& c=batch.changes[j];auto& node=p.nodes[c.node];if(c.event.id==UINT32_MAX)node.bypass=c.event.value>=0.5f;else {std::size_t k=0;for(;k<node.parameter_count;++k)if(node.parameters[k].id==c.event.id)break;if(k<event_capacity){node.parameters[k]=c.event;if(k==node.parameter_count)++node.parameter_count;}else ++p.dropped_parameters;}}
    }
    const auto count = static_cast<std::size_t>(frames) * p.config.channels;
    for (auto index : p.order) {
        auto& node = p.nodes[index];
        std::fill_n(node.audio.data(),count,0.0F);
        for (auto& edge : node.inputs) {
            const auto* input = edge.from ? p.nodes[*edge.from].audio.data() : audio;
            for (std::size_t i = 0; i < count; ++i) node.audio[i] += edge.delay.sample(input[i],static_cast<std::uint32_t>(i%p.config.channels)) * edge.gain;
        }
        sort_offsets(node.midi.events.data(),node.midi.size);
        const auto& source=p.snapshot.graph->nodes[index];
        node.automate(source.id,playing&&!node.bypass?automation:std::span<const audio::PluginEnvelope>{},
                      position,frames,source.format==ProcessorFormat::vst3,playing&&!node.bypass,p.dropped_parameters);
        sort_offsets(node.parameters.data(),node.parameter_count);
        // Keep the dry compensation history warm even while processing wet.
        // Only latency-preserving bypass substitutes the delayed dry signal.
        for(std::uint32_t f=0;f<frames;++f)for(std::uint32_t ch=0;ch<p.config.channels;++ch){const auto at=static_cast<std::size_t>(f)*p.config.channels+ch;const auto dry=node.bypass_delay.sample(node.audio[at],ch);if(node.bypass&&!node.full_bypass)node.audio[at]=dry;}
        if(node.spectrum)node.spectrum->begin(std::span<const float>{node.audio.data(),count},frames,p.config.channels);
        if (node.bypass) {
            for (std::size_t i = 0; i < node.parameter_count; ++i)
                (void)node.processor->set_parameter(node.parameters[i].id,node.parameters[i].value);
            node.processor->advance_bypass(frames);
            for (auto event : node.midi.view()) (void)node.output.push(event);
        } else {
            const auto start=profiling?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
            node.processor->process({{node.audio.data(),count},frames,p.config.channels,
                node.midi.view(),{node.parameters.data(),node.parameter_count},node.output,position,playing,tempo,quarter,meter});
            if(profiling)p.timings[index].record(elapsed_ns(start),frames);
        }
        if(node.spectrum)node.spectrum->end(std::span<const float>{node.audio.data(),count},p.config.channels);
        if(p.config.instrument&&index==0) {
            const auto target=instrumentBypassed?0.f:instrumentOutput;
            const auto previous=p.previous_instrument_gain;
            if(target!=1.f||previous!=1.f) {
                for(std::uint32_t frame=0;frame<frames;++frame) {
                    const auto gain=previous+(target-previous)*static_cast<float>(frame+1)/static_cast<float>(frames);
                    for(std::uint32_t channel=0;channel<p.config.channels;++channel)
                        node.audio[static_cast<std::size_t>(frame)*p.config.channels+channel]*=gain;
                }
            }
            p.previous_instrument_gain=target;
        }
        // Sanitize each node before its output feeds other nodes.
        for (std::size_t i = 0; i < count; ++i) if (!std::isfinite(node.audio[i])) node.audio[i] = 0;
        for (auto event : node.output.view()) {
            if (event.offset >= frames || event.channel > 15 || event.data1 > 127 || event.data2 > 127 ||
                static_cast<int>(event.kind) < 0 || static_cast<int>(event.kind) > static_cast<int>(MidiKind::poly_pressure)) {
                ++p.invalid; continue;
            }
            if (!p.output_queue.push({static_cast<std::uint16_t>(index),event})) ++p.output_overflows;
        }
    }
    if (!p.nodes.empty()) {
        std::fill_n(audio,count,0.0F);
        for(std::size_t j=0;j<p.outputs.size();++j)
            for (std::size_t i = 0; i < count; ++i) audio[i] += p.output_delays[j].sample(p.nodes[p.outputs[j]].audio[i],static_cast<std::uint32_t>(i%p.config.channels));
    }
}
bool PreparedGraph::pop_midi_output(MidiOutput& event) noexcept { return impl_->output_queue.pop(event); }
void PreparedGraph::set_profiling(bool enabled) noexcept {impl_->profiling.store(enabled,std::memory_order_relaxed);}
std::array<TimingSample,max_nodes> PreparedGraph::profile() const noexcept {std::array<TimingSample,max_nodes> result{};for(std::size_t i=0;i<impl_->nodes.size();++i)result[i]=impl_->timings[i].read();return result;}
GraphMetrics PreparedGraph::metrics() const noexcept {
    return {impl_->dropped_midi.load(),impl_->dropped_parameters.load(),impl_->invalid.load(),
        impl_->output_overflows.load(),impl_->panics.load()};
}
GraphState PreparedGraph::capture() const {
    // Capture is quiescent. Apply queued controls before taking opaque state so
    // Save immediately after a gesture cannot lose an edit waiting for a callback.
    // A save/export can quiesce the device before its first stopped block.
    // Never bake the last envelope sample into an opaque preset.
    for(std::size_t i=0;i<impl_->nodes.size();++i){
        auto& node=impl_->nodes[i];
        const bool vst=impl_->snapshot.graph->nodes[i].format==ProcessorFormat::vst3;
        for(std::size_t k=0;k<node.manual_count;++k){
            const auto& base=node.manual[k];
            const auto value=vst?node.processor->parameter_value(base.id).value_or(base.value):base.value;
            (void)node.processor->set_parameter(base.id,value);
        }
        node.manual_count=0;
    }
    impl_->drain_controls();
    auto saved = *impl_->snapshot.graph;
    for (std::size_t i = 0; i < saved.nodes.size(); ++i) {
        const auto& processor = impl_->nodes[i].processor;
        saved.nodes[i].bypass=impl_->nodes[i].bypass;
        saved.nodes[i].plugin = processor->capture();
        saved.nodes[i].parameters.clear();
        // Opaque VST3 state is authoritative; replaying every normalized parameter
        // can reset program/preset selectors after setState.
        if(saved.nodes[i].format==ProcessorFormat::vst3)continue;
        for (const auto& info : impl_->nodes[i].infos) {
            const auto value = processor->parameter_value(info.id);
            if (value) saved.nodes[i].parameters.push_back({info.id,*value});
        }
    }
    saved.validate(); return saved;
}
std::uint32_t PreparedGraph::node_latency(const Id& id) const{auto it=impl_->index.find(id.value);return it==impl_->index.end()||impl_->nodes[it->second].full_bypass?0:impl_->nodes[it->second].processor->latency();}
std::optional<std::uint32_t> PreparedGraph::node_tail(const Id& id) const noexcept {
    const auto it=impl_->index.find(id.value);
    return it==impl_->index.end()?std::nullopt:impl_->nodes[it->second].processor->quiescent_tail();
}
std::uint64_t PreparedGraph::last_touch(const Id& id) const noexcept {
    const auto at=impl_->index.find(id.value);
    return at==impl_->index.end()?0:impl_->nodes[at->second].processor->last_touch();
}
std::uint64_t PreparedGraph::editor_touch(const Id& id,std::uint32_t parameter)const noexcept {
    const auto at=impl_->index.find(id.value);return at==impl_->index.end()?0:impl_->nodes[at->second].processor->editor_touch(parameter);
}
bool PreparedGraph::editor_touch_active(const Id& id,std::uint32_t parameter)const noexcept {
    const auto at=impl_->index.find(id.value);return at!=impl_->index.end()&&impl_->nodes[at->second].processor->editor_touch_active(parameter);
}
bool PreparedGraph::set_automation_write(const Id& id,std::uint32_t parameter,std::optional<float> value) noexcept {
    const auto found=impl_->index.find(id.value);if(found==impl_->index.end())return false;
    auto& node=impl_->nodes[found->second];auto& slots=*node.write_slots;
    const auto at=std::lower_bound(node.automation_index.begin(),node.automation_index.end(),parameter,[](const auto& e,auto key){return e.first<key;});
    if(at==node.automation_index.end()||at->first!=parameter||(value&&(!std::isfinite(*value)||*value<0||*value>1)))return false;
    const auto packed=value?(std::uint64_t(parameter)<<32)|0x80000000u|std::bit_cast<std::uint32_t>(*value):0;
    std::atomic<std::uint64_t>* empty{};
    for(auto& slot:slots.values){const auto current=slot.load(std::memory_order_relaxed);if(!current){if(!empty)empty=&slot;continue;}
        if(static_cast<std::uint32_t>(current>>32)!=parameter)continue;
        slot.store(packed,std::memory_order_release);if(!value)slots.count.fetch_sub(1,std::memory_order_release);return true;}
    if(!value)return true;
    if(!empty)return false;
    empty->store(packed,std::memory_order_release);slots.count.fetch_add(1,std::memory_order_release);return true;
}
bool PreparedGraph::accepts_control_cc(const Id& id) const {
    const auto it=impl_->index.find(id.value);
    return it!=impl_->index.end()&&impl_->nodes[it->second].processor->accepts_control_cc();
}
std::optional<std::uint32_t> PreparedGraph::control_assignment(const Id& id,int channel,int cc){
    const auto it=impl_->index.find(id.value);
    if(it==impl_->index.end()||channel<0||channel>15||cc<0||cc>127)return {};
    return impl_->nodes[it->second].processor->control_assignment(channel,cc);
}
bool PreparedGraph::control_parameter(const Id& id,std::uint32_t param,float value){
    const auto it=impl_->index.find(id.value);
    if(it==impl_->index.end()||!std::isfinite(value)||value<0||value>1)return false;
    auto& node=impl_->nodes[it->second];
    const auto info=std::ranges::find(node.infos,param,&ParameterInfo::id);
    if(info==node.infos.end())return false;
    if(info->steps)value=static_cast<float>(std::round(double(value)*info->steps)/info->steps);
    // Same queue as a live editor gesture. Device-owned VST3 changes
    // cannot affect prerendered PCM from independent playback channels.
    if(!node.processor->control_parameter(param,value))return false;
    if(node.processor->anticipation_safe())++impl_->control_revision;
    return true;
}
std::vector<ParameterInfo> PreparedGraph::parameter_infos(const Id& id) const{auto it=impl_->index.find(id.value);return it==impl_->index.end()?std::vector<ParameterInfo>{}:[&]{auto infos=impl_->nodes[it->second].infos;if(impl_->snapshot.graph->nodes[it->second].format==ProcessorFormat::vst3)for(auto& p:infos)if(auto v=impl_->nodes[it->second].processor->parameter_value(p.id))p.initial=*v;return infos;}();}
std::uint64_t PreparedGraph::instance_identity() const noexcept {return impl_->identity;}
void PreparedGraph::restore_settings(const GraphState& target,bool& rollbackFailed) {
    rollbackFailed=false;
    auto& p=*impl_;
    target.validate();
    const auto& original=*p.snapshot.graph;
    if(target.nodes.size()!=original.nodes.size() || target.edges!=original.edges ||
       target.outputs!=original.outputs || target.midi_routes!=original.midi_routes)
        throw std::invalid_argument("Sub-patch changes graph structure");
    for(std::size_t i=0;i<target.nodes.size();++i) {
        const auto& a=target.nodes[i];const auto& b=original.nodes[i];
        if(a.full_bypass!=b.full_bypass || a.id!=b.id || a.format!=b.format || a.processor_id!=b.processor_id ||
           (a.format==ProcessorFormat::vst3 && a.plugin.class_id!=b.plugin.class_id))
            throw std::invalid_argument("Sub-patch changes insert slot, order, type or plugin class");
    }
    // Drain outstanding UI controls before backing up the actual sound.
    const auto backup=capture();
    auto next=std::make_shared<GraphState>(target);
    auto nextParameters=p.last_parameters;
    for(const auto& n:target.nodes) {
        nextParameters[n.id.value]=n.parameters;
        if(n.format==ProcessorFormat::vst3)nextParameters[n.id.value].clear();
    }
    std::vector<std::uint32_t> latencies;
    for(const auto& node:p.nodes)latencies.push_back(node.processor->latency());
    const auto restore=[&](std::size_t i,const NodeState& state) {
        auto& node=p.nodes[i];
        if(state.format==ProcessorFormat::vst3)node.processor->restore(state.plugin);
        // Native resources are unchanged (validated by the application); apply
        // their complete control set without replacing/resetting the processor.
        const auto infos=node.processor->parameters();
        // This API receives explicit target controls. Even a variant changing
        // every exposed control is authoritative; legacy normalization belongs
        // to the caller that knows the saved representation.
        for(const auto& v:state.parameters) {
            const auto at=std::find_if(infos.begin(),infos.end(),[&](const auto& info){return info.id==v.id;});
            if(at==infos.end() || !std::isfinite(v.value) || v.value<at->minimum || v.value>at->maximum ||
               (state.format==ProcessorFormat::vst3 && !at->automatable))
                throw std::invalid_argument("Sub-patch has an unsupported parameter");
            if(node.processor->parameter_value(v.id)!=v.value) {
                if(!node.processor->set_parameter(v.id,v.value))throw std::runtime_error("Sub-patch parameter rejected");
                node.processor->sync_controller(v.id,v.value);
            }
        }
        (void)node.processor->capture(); // flush VST3 sparse controls without rendering frames
        if(node.processor->quiescent_latency()!=latencies[i])
            throw std::runtime_error("Sub-patch changes plugin latency; PDC requires a full Patch load");
        node.bypass=state.bypass;
    };
    try {
        for(std::size_t i=0;i<target.nodes.size();++i)restore(i,target.nodes[i]);
    } catch(...) {
        const auto failure=std::current_exception();
        // Continue across failures so every other slot gets its previous sound.
        for(std::size_t i=0;i<backup.nodes.size();++i)
            try{restore(i,backup.nodes[i]);}catch(...){rollbackFailed=true;}
        if(rollbackFailed)throw std::runtime_error("Sub-patch restore failed and rollback failed; audio remains stopped. Reload the parent Patch");
        std::rethrow_exception(failure);
    }
    p.snapshot.graph=std::move(next);p.last_parameters.swap(nextParameters);++p.control_revision;
}
void PreparedGraph::restore_node(const NodeState& state) {
    auto& p=*impl_;const auto found=p.index.find(state.id.value);
    if(found==p.index.end())throw std::invalid_argument("unknown preset processor");
    const auto index=found->second;const auto& original=p.snapshot.graph->nodes[index];
    if(state.full_bypass!=original.full_bypass||state.format!=ProcessorFormat::vst3||state.processor_id!=original.processor_id||state.plugin.class_id!=original.plugin.class_id)throw std::invalid_argument("preset changes processor structure");
    auto saved=capture();auto next=std::make_shared<GraphState>(*p.snapshot.graph);next->nodes[index]=state;next->validate();
    auto& node=p.nodes[index];const auto latency=node.processor->latency();
    try {
        node.processor->restore(state.plugin);
        auto infos=node.processor->parameters();
        const bool legacyFull=!state.plugin.component.empty()&&state.parameters.size()>1&&state.parameters.size()==static_cast<std::size_t>(std::count_if(infos.begin(),infos.end(),[](const auto& info){return info.automatable;}))&&std::all_of(state.parameters.begin(),state.parameters.end(),[&](const auto& value){return std::any_of(infos.begin(),infos.end(),[&](const auto& info){return info.id==value.id&&info.automatable;});});
        if(!legacyFull)for(const auto& value:state.parameters){auto at=std::find_if(infos.begin(),infos.end(),[&](const auto& info){return info.id==value.id&&info.automatable;});
            if(at==infos.end()||value.value<at->minimum||value.value>at->maximum)throw std::invalid_argument("invalid preset parameter");
            if(node.processor->parameter_value(value.id)!=value.value){if(!node.processor->set_parameter(value.id,value.value))throw std::invalid_argument("preset parameter rejected");node.processor->sync_controller(value.id,value.value);}
        }
        (void)node.processor->capture(); // flush sparse overrides without advancing audio
        if(node.processor->latency()!=latency)throw std::runtime_error("Preset changes plugin latency; reload the insert before using this mode");
        node.infos=std::move(infos);node.bypass=state.bypass;p.last_parameters[state.id.value]=state.parameters;p.snapshot.graph=std::move(next);
    }catch(...){node.processor->restore(saved.nodes[index].plugin);throw;}
}
bool PreparedGraph::open_editor(const Id& id,void* parent,int& w,int& h){const auto it=impl_->index.find(id.value);if(it==impl_->index.end())return false;return impl_->nodes[it->second].processor->open_editor(parent,w,h);}
void PreparedGraph::close_editors() noexcept {for(auto& n:impl_->nodes)n.processor->close_editor();}
void PreparedGraph::close_editor(const Id& id) noexcept {const auto it=impl_->index.find(id.value);if(it!=impl_->index.end())impl_->nodes[it->second].processor->close_editor();}
ArticulationKeys PreparedGraph::articulation_keys(const Id& id) const {
    const auto it=impl_->index.find(id.value);
    return it==impl_->index.end()?ArticulationKeys{}:impl_->nodes[it->second].processor->articulation_keys();
}
int PreparedGraph::take_output_note(const Id& id) noexcept {const auto it=impl_->index.find(id.value);return it==impl_->index.end()?-1:impl_->nodes[it->second].processor->take_output_note();}
bool PreparedGraph::consume_edits() noexcept{bool any=false;for(auto& n:impl_->nodes)any=n.processor->edited()||any;return any;}
bool PreparedGraph::failed() const noexcept{for(const auto& n:impl_->nodes)if(n.processor->failed())return true;return false;}
bool PreparedGraph::anticipation_safe() const noexcept {
    if(impl_->config.instrument)return false;
    if(impl_->external_schedule.load(std::memory_order_acquire))return false;
    for(const auto& node:impl_->nodes)if(!node.processor->anticipation_safe())return false;
    return true;
}
std::uint64_t PreparedGraph::control_revision() const noexcept {return impl_->control_revision.load(std::memory_order_acquire);}
} // namespace mrs::processing
