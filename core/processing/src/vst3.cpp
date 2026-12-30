#include <mrs/vst3.hpp>
#include <mrs/audio.hpp>
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/common/memorystream.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstmidilearn.h"
#include "pluginterfaces/gui/iplugview.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
namespace mrs::processing {
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace {
class FixedEvents final : public IEventList {
public:
    std::array<Event,4096> events{};int32 count{};
    void clear() noexcept {count=0;}
    tresult PLUGIN_API queryInterface(const TUID iid,void** out) override{if(FUnknownPrivate::iidEqual(iid,IEventList::iid)||FUnknownPrivate::iidEqual(iid,FUnknown::iid)){*out=this;return kResultOk;}*out=nullptr;return kNoInterface;}
    uint32 PLUGIN_API addRef() override{return 1;}uint32 PLUGIN_API release() override{return 1;}
    int32 PLUGIN_API getEventCount() override{return count;}
    tresult PLUGIN_API getEvent(int32 i,Event& e) override{if(i<0||i>=count)return kInvalidArgument;e=events[i];return kResultOk;}
    tresult PLUGIN_API addEvent(Event& e) override{if(count>=static_cast<int32>(events.size()))return kOutOfMemory;events[count++]=e;return kResultOk;}
};
HostApplication& host(){static auto p=owned(new HostApplication);return *p;}
void ok(tresult result,const char* operation){if(result!=kResultOk)throw std::runtime_error(std::string("VST3: ")+operation);}
class FixedQueue final : public IParamValueQueue {
public:
    ParamID id{};int32 count{};
    struct Point{int32 offset;ParamValue value;};std::array<Point,16> points{};
    tresult PLUGIN_API queryInterface(const TUID iid,void** out) override{if(FUnknownPrivate::iidEqual(iid,IParamValueQueue::iid)||FUnknownPrivate::iidEqual(iid,FUnknown::iid)){*out=this;return kResultOk;}*out=nullptr;return kNoInterface;}
    uint32 PLUGIN_API addRef() override{return 1;}uint32 PLUGIN_API release() override{return 1;}
    ParamID PLUGIN_API getParameterId() override{return id;}
    int32 PLUGIN_API getPointCount() override{return count;}
    tresult PLUGIN_API getPoint(int32 i,int32& offset,ParamValue& value) override{if(i<0||i>=count)return kInvalidArgument;offset=points[i].offset;value=points[i].value;return kResultOk;}
    tresult PLUGIN_API addPoint(int32 offset,ParamValue value,int32& index) override{if(count>=16)return kOutOfMemory;index=count;points[count++]={offset,value};return kResultOk;}
};
class FixedChanges final : public IParameterChanges {
public:
    std::array<FixedQueue,256> queues{};int32 count{};
    void clear(){for(int32 i=0;i<count;++i)queues[i].count=0;count=0;}
    tresult PLUGIN_API queryInterface(const TUID iid,void** out) override{if(FUnknownPrivate::iidEqual(iid,IParameterChanges::iid)||FUnknownPrivate::iidEqual(iid,FUnknown::iid)){*out=this;return kResultOk;}*out=nullptr;return kNoInterface;}
    uint32 PLUGIN_API addRef() override{return 1;}uint32 PLUGIN_API release() override{return 1;}
    int32 PLUGIN_API getParameterCount() override{return count;}
    IParamValueQueue* PLUGIN_API getParameterData(int32 i) override{return i>=0&&i<count?&queues[i]:nullptr;}
    IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id,int32& index) override{for(int32 i=0;i<count;++i)if(queues[i].id==id){index=i;return &queues[i];}if(count>=256)return nullptr;index=count;auto& q=queues[count++];q.id=id;q.count=0;return &q;}
    bool add(ParamID id,float v,int32 offset){int32 index{};if(auto* q=addParameterData(id,index)){auto& queue=static_cast<FixedQueue&>(*q);if(queue.count&&queue.points[queue.count-1].offset==offset){queue.points[queue.count-1].value=v;return true;}return q->addPoint(offset,v,index)==kResultOk;}return false;}
};
bool safe_process(IAudioProcessor* processor,ProcessData* data) noexcept {
#ifdef _MSC_VER
    __try {return processor->process(*data)==kResultOk;} __except(EXCEPTION_EXECUTE_HANDLER){return false;}
#else
    return processor->process(*data)==kResultOk;
#endif
}
class Plugin final : public IProcessor, public IComponentHandler, public IPlugFrame {
    VST3::Hosting::Module::Ptr module_;
    std::unique_ptr<PlugProvider> provider_;
    IPtr<IComponent> component_;
    IPtr<IEditController> controller_;
    FUnknownPtr<IAudioProcessor> processor_;
    IPtr<IPlugView> view_;
    std::string uid_, display_name_;
    bool realtime_only_{};
    ProcessConfig config_{};
    HostProcessData data_;
    Vst::ProcessContext context_{};
    FixedChanges input_,output_;
    FixedEvents events_in_,events_out_;
    static_assert(std::atomic<int>::is_always_lock_free);
    std::atomic<int> output_note_{-1};
    bool observe_output_{};
    std::array<std::array<ParamID,131>,16> midi_mapping_{};
    std::array<std::array<bool,128>,16> held_{};
    bool reset_midi_{},has_events_{},borrowed_render_{};
    void midi_event(const MidiEvent& m) noexcept {
        const auto parameter=[&](int cc,float value){const auto id=midi_mapping_[m.channel][cc];if(id!=kNoParamId&&!input_.add(id,value,static_cast<int32>(m.offset)))reset_midi_=true;};
        if(m.kind==MidiKind::cc){
            parameter(m.data1,static_cast<float>(m.data2)/127);
            if(m.data1==120||m.data1==123){for(int note=0;note<128;++note)if(held_[m.channel][note]){MidiEvent off{m.offset,MidiKind::note_off,m.channel,static_cast<std::uint8_t>(note),0};midi_event(off);}parameter(64,0);}
            return;
        }
        if(m.kind==MidiKind::pitch_bend){parameter(129,static_cast<float>(m.data1+128*m.data2)/16383);return;}
        if(m.kind==MidiKind::pressure){parameter(128,static_cast<float>(m.data1)/127);return;}
        if(m.kind==MidiKind::program){parameter(130,static_cast<float>(m.data1)/127);return;}
        if(!has_events_)return;
        Event e{};e.busIndex=0;e.sampleOffset=static_cast<int32>(m.offset);e.flags=Event::kIsLive;
        if(m.kind==MidiKind::note_on&&m.data2){e.type=Event::kNoteOnEvent;e.noteOn.channel=m.channel;e.noteOn.pitch=m.data1;e.noteOn.velocity=static_cast<float>(m.data2)/127;e.noteOn.noteId=-1;held_[m.channel][m.data1]=true;}
        else if(m.kind==MidiKind::poly_pressure){e.type=Event::kPolyPressureEvent;e.polyPressure.channel=m.channel;e.polyPressure.pitch=m.data1;e.polyPressure.pressure=static_cast<float>(m.data2)/127;e.polyPressure.noteId=-1;}
        else {e.type=Event::kNoteOffEvent;e.noteOff.channel=m.channel;e.noteOff.pitch=m.data1;e.noteOff.velocity=static_cast<float>(m.data2)/127;e.noteOff.noteId=-1;held_[m.channel][m.data1]=false;}
        if(events_in_.addEvent(e)!=kResultOk)reset_midi_=true;
    }
    std::vector<mrs::processing::ParameterInfo> infos_;
    std::array<std::atomic<float>,4096> values_{};
    std::atomic<std::uint64_t> touch_{};
    std::array<std::atomic<std::uint64_t>,4096> editor_touch_{};
    std::array<std::atomic<bool>,4096> editor_active_{};
    audio::SpscQueue<ParameterChange,1024> editor_changes_;
    std::array<bool,4096> initial_pending_{};std::size_t initial_count_{};
    std::unordered_map<ParamID,std::size_t> parameter_index_;
    std::atomic<bool> edited_{},fault_{},refresh_values_{},fast_render_{},offline_invalidated_{};
    bool render_recovery_failed_{};
    // Written/read only on the control owner while callbacks are stopped.
    std::array<char,256> recovery_transition_error_{};
    bool recovery_latency_changed_{}, recovery_state_changed_{}, recovery_state_unreadable_{};
    uint32 recovery_latency_before_{}, recovery_latency_after_{};
    std::size_t recovery_state_before_{}, recovery_state_after_{};
    struct OfflineBaseline {
        std::vector<std::byte> component;
        uint32 latency{};
    };
    std::optional<OfflineBaseline> offline_baseline_;
    HWND parent_{};
    uint32 latency_{};bool active_{},processing_{};
    std::optional<std::size_t> index(ParamID id) const noexcept{auto it=parameter_index_.find(id);return it==parameter_index_.end()?std::nullopt:std::optional<std::size_t>{it->second};}
    static std::vector<std::byte> state_bytes(MemoryStream& stream){
        const auto size=stream.getSize();
        if(size<0||static_cast<std::uint64_t>(size)>PluginState::maximum_bytes)
            throw std::runtime_error("VST3 state exceeds 16 MiB budget");
        std::vector<std::byte> bytes(static_cast<std::size_t>(size));
        if(!bytes.empty())std::memcpy(bytes.data(),stream.getData(),bytes.size());
        return bytes;
    }
    std::vector<std::byte> component_state() const {
        MemoryStream stream;
        ok(component_->getState(&stream),"capture component state failed");
        return state_bytes(stream);
    }
    void setup_mode(int32 mode){
        ProcessSetup setup{mode,kSample32,static_cast<int32>(config_.max_block),static_cast<double>(config_.sample_rate)};
        ok(processor_->setupProcessing(setup),"setup processing failed");
        data_.processMode=mode;
    }
    void check_render_layout() const {
        for(auto direction:{kInput,kOutput}){
            const auto count=direction==kInput?data_.numInputs:data_.numOutputs;
            const auto* buses=direction==kInput?data_.inputs:data_.outputs;
            if(component_->getBusCount(kAudio,direction)!=count)
                throw std::runtime_error("VST3 changed its audio bus count");
            for(int32 i=0;i<count;++i){
                BusInfo info{};
                ok(component_->getBusInfo(kAudio,direction,i,info),"cannot verify the audio bus");
                if(info.channelCount!=buses[i].numChannels)
                    throw std::runtime_error("VST3 changed its audio channel layout");
            }
        }
        if(component_->getBusCount(kEvent,kInput)<1)
            throw std::runtime_error("VST3 removed its MIDI input");
    }
    void switch_render_mode(int32 mode){
        // VST3 requires setupProcessing on an inactive component (UI thread).
        if(processing_){
            ok(processor_->setProcessing(false),"stop processing failed");
            processing_=false;
        }
        if(active_){
            ok(component_->setActive(false),"deactivation failed");
            active_=false;
        }
        setup_mode(mode);
        ok(component_->setActive(true),"activation failed");
        active_=true;
        check_render_layout();
        ok(processor_->setProcessing(true),"start processing failed");
        processing_=true;
        latency_=processor_->getLatencySamples();
    }
public:
    explicit Plugin(const NodeState& node,bool instrument_only=false):uid_(node.plugin.class_id){
        std::string error;module_=VST3::Hosting::Module::create(node.processor_id,error);if(!module_)throw std::runtime_error("Cannot load VST3: "+error);
        auto factory=module_->getFactory();factory.setHostContext(&host());PluginContextFactory::instance().setPluginContext(&host());
        for(const auto& info:factory.classInfos())if(info.category()==kVstAudioEffectClass && info.ID().toString()==uid_){
            if(instrument_only&&std::find(info.subCategories().begin(),info.subCategories().end(),"Instrument")==info.subCategories().end())throw std::runtime_error("Choose a VST3 instrument; effects can be dropped onto existing channels");
            display_name_=info.name();
            const auto has_category=[&](std::string_view category){
                const auto& categories=info.subCategories();
                return std::find(categories.begin(),categories.end(),category)!=categories.end();
            };
            realtime_only_=has_category(PlugType::kOnlyRealTime)||has_category(PlugType::kNoOfflineProcess);
            provider_=std::make_unique<PlugProvider>(factory,info,true);
        }
        if(!provider_ || !provider_->initialize())throw std::runtime_error("VST3 component/controller initialization failed: "+uid_);
        component_=provider_->getComponentPtr();controller_=provider_->getControllerPtr();processor_=FUnknownPtr<IAudioProcessor>(component_);
        if(!processor_ || !controller_)throw std::runtime_error("VST3 requires audio processor and controller");
        controller_->setComponentHandler(this);
        auto n=controller_->getParameterCount();if(n<0||n>4096)throw std::runtime_error("VST3 parameter count "+std::to_string(n)+" exceeds 4096 parameter limit");
        for(int32 i=0;i<n;++i){Vst::ParameterInfo p{};if(controller_->getParameterInfo(i,p)!=kResultOk)continue;auto v=static_cast<float>(controller_->getParamNormalized(p.id));infos_.push_back({p.id,0,1,v,(p.flags&Vst::ParameterInfo::kCanAutomate)!=0});infos_.back().steps=static_cast<std::uint32_t>(std::max<int32>(0,p.stepCount));infos_.back().name=StringConvert::convert(p.title);infos_.back().hidden=(p.flags&Vst::ParameterInfo::kIsHidden)!=0;parameter_index_[p.id]=infos_.size()-1;values_[infos_.size()-1]=v;}
    }
    ~Plugin() override{close_editor();if(controller_)controller_->setComponentHandler(nullptr);if(processor_&&processing_)processor_->setProcessing(false);if(component_&&active_)component_->setActive(false);processor_=nullptr;controller_=nullptr;component_=nullptr;provider_.reset();}
    void prepare(ProcessConfig c) override{
        config_=c;const SpeakerArrangement arrangement=c.channels==1?SpeakerArr::kMono:SpeakerArr::kStereo;
        if(component_->getBusCount(kAudio,kOutput)<1||(!c.instrument&&component_->getBusCount(kAudio,kInput)<1))throw std::runtime_error("VST3 requires an audio output; generators belong on instrument tracks");
        has_events_=component_->getBusCount(kEvent,kInput)>0;
        if(c.instrument&&!has_events_)throw std::runtime_error("Choose a VST3 instrument with a MIDI event input");
        // Negotiate every declared bus, including inactive sidechain/auxiliary buses.
        std::vector<SpeakerArrangement> inputs(component_->getBusCount(kAudio,kInput)),outputs(component_->getBusCount(kAudio,kOutput));
        for(auto dir:{kInput,kOutput}){auto& buses=dir==kInput?inputs:outputs;for(int32 i=0;i<static_cast<int32>(buses.size());++i){ok(processor_->getBusArrangement(dir,i,buses[i]),"cannot query audio bus layout");if(i==0)buses[i]=arrangement;}}
        ok(processor_->setBusArrangements(inputs.data(),static_cast<int32>(inputs.size()),outputs.data(),static_cast<int32>(outputs.size())),"effect must support selected mono/stereo layout");
        for(auto dir:{kInput,kOutput}){
            for(int32 i=0;i<component_->getBusCount(kAudio,dir);++i)
                ok(component_->activateBus(kAudio,dir,i,i==0),"audio bus activation failed");
            for(int32 i=0;i<component_->getBusCount(kEvent,dir);++i){if(c.instrument&&dir==kOutput&&i==0) observe_output_=component_->activateBus(kEvent,dir,i,true)==kResultOk; else ok(component_->activateBus(kEvent,dir,i,c.instrument&&dir==kInput&&i==0),"event bus activation failed");}}
        for(auto& ch:midi_mapping_)ch.fill(kNoParamId);
        FUnknownPtr<IMidiMapping> mapping(controller_);
        if(mapping&&c.instrument)for(int16 ch=0;ch<16;++ch)for(int16 cc=0;cc<131;++cc){ParamID id=kNoParamId;if(mapping->getMidiControllerAssignment(0,ch,cc,id)==kResultOk)midi_mapping_[ch][cc]=id;}
        // Reuse the prepared assignment table. Pitch bend and pressure are not CCs.
        if(mapping&&c.instrument)for(const auto& channel:midi_mapping_)for(int cc=0;cc<128;++cc){
            if(channel[cc]==kNoParamId)continue;
            if(auto i=index(channel[cc])){
                auto& number=infos_[*i].midi_cc;
                if(number==-1)number=cc;
                else if(number!=cc)number=-2;
            }
        }
        const auto mode=c.offline?kOffline:kRealtime;
        ok(processor_->canProcessSampleSize(kSample32),"32-bit processing unsupported");
        setup_mode(mode);
        if(!data_.prepare(*component_,static_cast<int32>(c.max_block),kSample32))throw std::runtime_error("VST3 audio buffer preparation failed");
        const int32 channels=c.channels==1?1:2;
        if((data_.numInputs&&data_.inputs[0].numChannels!=channels)||data_.outputs[0].numChannels!=channels)throw std::runtime_error("VST3 bus layout mismatch");
        data_.inputEvents=&events_in_;data_.outputEvents=&events_out_;
        context_.sampleRate=c.sample_rate;data_.processContext=&context_;data_.processMode=mode;data_.inputParameterChanges=&input_;data_.outputParameterChanges=&output_;
        // Restore into an activated component, as desktop hosts do. TH-U resets
        // DSP internals on activation even while getState/UI retains the preset.
        // Activating after setState therefore loses the audible state.
        ok(component_->setActive(true),"activation failed");active_=true;
        latency_=processor_->getLatencySamples();
    }
    void restore(const PluginState& state) override{
        ParameterChange stale;while(editor_changes_.pop(stale)){}initial_pending_.fill(false);initial_count_=0;
        edited_=false;refresh_values_=false;

        if(!state.component.empty()){MemoryStream s(const_cast<std::byte*>(state.component.data()),state.component.size());ok(component_->setState(&s),"restore component state failed");s.seek(0,IBStream::kIBSeekSet,nullptr);controller_->setComponentState(&s);}
        if(!state.controller.empty()){MemoryStream s(const_cast<std::byte*>(state.controller.data()),state.controller.size());ok(controller_->setState(&s),"restore controller state failed");}
        for(std::size_t i=0;i<infos_.size();++i){const auto v=static_cast<float>(controller_->getParamNormalized(infos_[i].id));values_[i]=v;infos_[i].initial=v;}
        latency_=processor_->getLatencySamples();
    }
    PluginState capture() const override{
        // VST3's zero-sample parameter flush, off the audio thread with callbacks
        // stopped. Do not render/advance audio merely to commit pending controls.
        auto& self=*const_cast<Plugin*>(this);
        self.events_in_.clear();self.events_out_.clear();
        for(int pass=0;pass<20;++pass){
            self.input_.clear();self.output_.clear();std::size_t emitted=0;
            ParameterChange change;while(emitted<256&&self.editor_changes_.pop(change)){self.input_.add(change.id,change.value,0);++emitted;}
            for(std::size_t i=0;i<infos_.size()&&emitted<256;++i)if(self.initial_pending_[i]){self.input_.add(infos_[i].id,values_[i].load(),0);self.initial_pending_[i]=false;--self.initial_count_;++emitted;}
            if(!emitted)break;
            self.data_.numSamples=0;if(!safe_process(processor_,&self.data_))throw std::runtime_error("VST3: pending parameter state flush failed");
        }
        PluginState state;state.class_id=uid_;state.component=component_state();
        MemoryStream controller;
        if(controller_->getState(&controller)==kResultOk)state.controller=state_bytes(controller);
        return state;
    }
    // Capture/dirty reads run on the control thread. ParameterInfo.initial
    // is the host's captured normalized value here, not the creation-time
    // preset default: vendor performEdit writes values_ but not infos_.
    std::vector<mrs::processing::ParameterInfo> parameters() const override {
        auto sampled=infos_;
        for(std::size_t i=0;i<sampled.size();++i)
            sampled[i].initial=values_[i].load(std::memory_order_relaxed);
        return sampled;
    }
    bool set_parameter(std::uint32_t id,float value) noexcept override{const auto i=index(id);if(!i||!std::isfinite(value)||value<0||value>1)return false;values_[*i]=value;if(!initial_pending_[*i]){initial_pending_[*i]=true;++initial_count_;}return true;}
    std::optional<float> parameter_value(std::uint32_t id) const noexcept override{auto i=index(id);return i?std::optional<float>{values_[*i].load()}:std::nullopt;}
    std::uint32_t quiescent_latency() const noexcept override{return processor_->getLatencySamples();}
    std::optional<std::uint32_t> quiescent_tail() const noexcept override{
        const auto tail=processor_->getTailSamples();
        return tail==kInfiniteTail?std::nullopt:std::optional<std::uint32_t>{tail};
    }
    std::uint32_t latency() const noexcept override{return latency_;}bool live_safe() const noexcept override{return false;}
    void warm() override{for(std::size_t i=0;i<infos_.size();++i)if(initial_pending_[i])controller_->setParamNormalized(infos_[i].id,values_[i].load());if(!active_){ok(component_->setActive(true),"activation failed");active_=true;}ok(processor_->setProcessing(true),"start processing failed");processing_=true;latency_=processor_->getLatencySamples();}
    void reset() noexcept override{context_.projectTimeSamples=0;reset_midi_=true;}
    bool edited() noexcept override{if(refresh_values_.exchange(false))for(std::size_t i=0;i<infos_.size();++i)values_[i]=static_cast<float>(controller_->getParamNormalized(infos_[i].id));return edited_.exchange(false);}
    bool accepts_control_cc() const override {
        if(!has_events_)return false;
        FUnknownPtr<IMidiMapping> mapping(controller_);
        FUnknownPtr<IMidiLearn> learn(controller_);
        return mapping||learn;
    }
    std::optional<std::uint32_t> control_assignment(int channel,int cc) override {
        if(!has_events_)return {};
        const auto ch=static_cast<int16>(channel),number=static_cast<int16>(cc);
        FUnknownPtr<IMidiLearn> learn(controller_);
        if(learn)learn->onLiveMIDIControllerInput(0,ch,number);
        FUnknownPtr<IMidiMapping> mapping(controller_);
        ParamID id=kNoParamId;
        if(mapping&&mapping->getMidiControllerAssignment(0,ch,number,id)==kResultOk&&index(id))return id;
        return {};
    }
    bool control_parameter(std::uint32_t id,float value) override {
        if(!index(id)||!editor_changes_.push({0,id,value}))return false;
        sync_controller(id,value);
        edited_=true;
        return true;
    }
    void sync_controller(std::uint32_t id,float value) override{controller_->setParamNormalized(id,value);if(auto i=index(id))values_[*i]=value;}
    ArticulationKeys articulation_keys() const override {
        ArticulationKeys keys{};
        FUnknownPtr<IKeyswitchController> controller(controller_);
        if(!controller)return keys;
        for(int16 channel=0;channel<16;++channel){
            const auto count=controller->getKeyswitchCount(0,channel);
            for(int32 i=0;i<count&&i<1024;++i){
                KeyswitchInfo info{};
                info.keyRemapped=-1;
                if(controller->getKeyswitchInfo(0,channel,i,info)!=kResultOk)continue;
                if(info.keyswitchMin>=0&&info.keyswitchMax<128)
                    for(int key=info.keyswitchMin;key<=info.keyswitchMax;++key)keys[channel].set(key);
                if(info.keyRemapped>=0&&info.keyRemapped<128)keys[channel].set(info.keyRemapped);
            }
        }
        return keys;
    }
    int take_output_note() noexcept override { return output_note_.exchange(-1, std::memory_order_relaxed); }
    bool failed() const noexcept override{return fault_.load();}
    bool can_borrow_instrument(bool freeze) const noexcept override {
        return config_.instrument&&!config_.offline&&active_&&processing_&&!fault_&&
            (!freeze||component_->getBusCount(kEvent,kInput)==1);
    }
    std::string_view instrument_name() const noexcept override { return display_name_; }
    void prepare_instrument_render(OfflineRenderSpeed speed) override {
        if(speed!=OfflineRenderSpeed::fast)return;
        if(realtime_only_)throw std::runtime_error("the plug-in declares real-time processing only");
        offline_baseline_.emplace(OfflineBaseline{component_state(),latency_});
        offline_invalidated_=false;
        fast_render_=true;
        switch_render_mode(kOffline);
        if(offline_invalidated_||component_state()!=offline_baseline_->component)
            throw std::runtime_error("the plug-in changed its configuration or state during activation");
    }
    void restore_instrument_render() noexcept override {
        if(!offline_baseline_)return;
        fast_render_=false;
        recovery_transition_error_.fill('\0');
        recovery_latency_changed_=recovery_state_changed_=recovery_state_unreadable_=false;
        recovery_latency_before_=offline_baseline_->latency;
        recovery_state_before_=offline_baseline_->component.size();
        try{
            if(data_.processMode!=kRealtime||!active_||!processing_)
                switch_render_mode(kRealtime);
        }catch(const std::exception& error){
            const std::string_view detail{error.what()};
            std::copy_n(detail.begin(),(std::min)(detail.size(),recovery_transition_error_.size()-1),
                        recovery_transition_error_.begin());
        }catch(...){
            constexpr std::string_view detail{"unknown VST3 lifecycle exception"};
            std::copy(detail.begin(),detail.end(),recovery_transition_error_.begin());
        }
        // Only query an active, successfully restored component. Test PDC and
        // opaque state independently: the old short circuit hid state failures.
        // Opaque state may include counters or other transient data. A byte
        // difference alone does not establish a failed real-time transition.
        if(!recovery_transition_error_[0]){
            recovery_latency_after_=latency_;
            recovery_latency_changed_=recovery_latency_after_!=recovery_latency_before_;
            try{
                const auto actual=component_state();
                recovery_state_after_=actual.size();
                recovery_state_changed_=actual!=offline_baseline_->component;
            }catch(...){recovery_state_unreadable_=true;}
        }
        render_recovery_failed_=recovery_transition_error_[0]||recovery_latency_changed_||
            recovery_state_unreadable_;
        offline_baseline_.reset();
        fault_=render_recovery_failed_;
        reset();
        // Keep the diagnostic on the control owner without invalidating the
        // successful render or silencing a live, successfully resumed VSTi.
        if(recovery_state_changed_&&!render_recovery_failed_){
            try{
                const auto message=display_name_+": "+instrument_recovery_detail()+
                    " (non-blocking; real-time processing resumed)\n";
                OutputDebugStringA(message.c_str());
            }catch(...){ /* Diagnostic allocation must not prevent recovery. */ }
        }
    }
    bool instrument_recovery_failed() const noexcept override { return render_recovery_failed_; }
    std::string instrument_recovery_detail() const override {
        std::string detail;
        const auto append=[&](std::string reason){if(!detail.empty())detail+="; ";detail+=reason;};
        if(recovery_transition_error_[0])
            append(std::string("kRealtime transition failed: ")+recovery_transition_error_.data());
        if(recovery_latency_changed_)
            append("latency changed: "+std::to_string(recovery_latency_before_)+" -> "+
                   std::to_string(recovery_latency_after_)+" samples");
        if(recovery_state_changed_)
            append("component state mismatch: "+std::to_string(recovery_state_before_)+" -> "+
                   std::to_string(recovery_state_after_)+" bytes (content differs)");
        if(recovery_state_unreadable_)append("component state capture failed after kRealtime");
        return detail;
    }
    void begin_instrument_render(OfflineRenderSpeed) noexcept override { borrowed_render_=true; }
    void end_instrument_render() noexcept override {
        // The next live block retries DSP through the ordinary fault handling.
        fault_=false;
        reset();
        borrowed_render_=false;
    }
    bool open_editor(void* parent,int& width,int& height) override{
        close_editor();view_=owned(controller_->createView(ViewType::kEditor));if(!view_ || view_->isPlatformTypeSupported(kPlatformTypeHWND)!=kResultOk){view_=nullptr;return false;}
        parent_=static_cast<HWND>(parent);view_->setFrame(this);ViewRect rect{};ok(view_->getSize(&rect),"editor size unavailable");width=rect.getWidth();height=rect.getHeight();ok(view_->attached(parent,kPlatformTypeHWND),"editor attachment failed");return true;
    }
    void close_editor() noexcept override{if(view_){view_->removed();view_->setFrame(nullptr);view_=nullptr;}parent_=nullptr;}
    tresult PLUGIN_API queryInterface(const TUID iid,void** out) override{
        if(FUnknownPrivate::iidEqual(iid,IComponentHandler::iid)||FUnknownPrivate::iidEqual(iid,FUnknown::iid))*out=static_cast<IComponentHandler*>(this);
        else if(FUnknownPrivate::iidEqual(iid,IPlugFrame::iid))*out=static_cast<IPlugFrame*>(this);else{*out=nullptr;return kNoInterface;}return kResultOk;
    }
    uint32 PLUGIN_API addRef() override{return 1;}uint32 PLUGIN_API release() override{return 1;}
    tresult PLUGIN_API beginEdit(ParamID id) override{if(auto i=index(id))editor_active_[*i]=true;return kResultOk;}
    std::uint64_t last_touch()const noexcept override{return touch_.load();}
    std::uint64_t editor_touch(std::uint32_t id)const noexcept override{const auto i=index(id);return i?editor_touch_[*i].load():0;}
    bool editor_touch_active(std::uint32_t id)const noexcept override{const auto i=index(id);return i&&editor_active_[*i].load();}
    tresult PLUGIN_API performEdit(ParamID id,ParamValue value) override{const auto i=index(id);if(!i||!std::isfinite(value)||value<0||value>1)return kInvalidArgument;values_[*i]=static_cast<float>(value);edited_=true;const auto stamp=mrs::processing::parameter_touch(id);editor_touch_[*i]=stamp;touch_=stamp;return editor_changes_.push({0,id,static_cast<float>(value)})?kResultOk:kOutOfMemory;}
    tresult PLUGIN_API endEdit(ParamID id) override{if(auto i=index(id))editor_active_[*i]=false;edited_=true;return kResultOk;}
    tresult PLUGIN_API restartComponent(int32 flags) override{
        constexpr auto restart_required=kIoChanged|kLatencyChanged|kReloadComponent;
        if(flags&restart_required){
            if(fast_render_)offline_invalidated_=true;
            return kNotImplemented;
        }
        if(flags&kParamValuesChanged)refresh_values_=true;
        edited_=true;
        return kResultOk;
    }
    tresult PLUGIN_API resizeView(IPlugView* view,ViewRect* rect) override{if(!parent_||!rect||rect->getWidth()<1||rect->getHeight()<1||rect->getWidth()>4096||rect->getHeight()>4096)return kInvalidArgument;RECT r{0,0,rect->getWidth(),rect->getHeight()};AdjustWindowRect(&r,static_cast<DWORD>(GetWindowLongPtrW(parent_,GWL_STYLE)),FALSE);SetWindowPos(parent_,nullptr,0,0,r.right-r.left,r.bottom-r.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);return view->onSize(rect);}
    std::optional<std::uint32_t> mapped_midi_parameter(const MidiEvent& m) const noexcept override {
        // Channel-mode/reset and pedal release must never be swallowed by automation.
        if(m.kind!=MidiKind::cc||m.channel>=16||m.data1>=120||m.data1==64||m.data1==66||m.data1==67)return std::nullopt;
        const auto id=midi_mapping_[m.channel][m.data1];
        if(id==kNoParamId)return std::nullopt;
        return id;
    }
    void process(ProcessBlock block) noexcept override{
        if(fault_)return;
        if(borrowed_render_&&data_.processMode==kOffline&&offline_invalidated_){fault_=true;return;}
        input_.clear();output_.clear();if(initial_count_){std::size_t emitted=0;for(std::size_t i=0;i<infos_.size()&&emitted<256;++i)if(initial_pending_[i]){input_.add(infos_[i].id,values_[i].load(),0);initial_pending_[i]=false;--initial_count_;++emitted;}}
        events_in_.clear();events_out_.clear();
        if(reset_midi_){reset_midi_=false;for(std::uint8_t ch=0;ch<16;++ch){midi_event({0,MidiKind::cc,ch,123,0});midi_event({0,MidiKind::pitch_bend,ch,0,64});}}
        for(const auto& event:block.midi)midi_event(event);
        // An explicit host batch wins over editor changes already pending at
        // this processing boundary (e.g. reselect a saved Sub-patch after editing).
        ParameterChange change;for(int i=0;i<256&&editor_changes_.pop(change);++i)input_.add(change.id,change.value,0);
        for(const auto& p:block.parameters){if(!p.controller_synced)if(auto i=index(p.id))values_[*i]=p.value;input_.add(p.id,p.value,static_cast<int32>(p.offset));}
        for(int32 b=0;b<data_.numInputs;++b){data_.inputs[b].silenceFlags=0;for(int32 c=0;c<data_.inputs[b].numChannels;++c){auto* out=data_.inputs[b].channelBuffers32[c];for(std::uint32_t f=0;f<block.frames;++f)out[f]=b==0?block.audio[static_cast<std::size_t>(f)*block.channels+c]:0;}}
        for(int32 b=0;b<data_.numOutputs;++b){data_.outputs[b].silenceFlags=0;for(int32 c=0;c<data_.outputs[b].numChannels;++c)std::fill_n(data_.outputs[b].channelBuffers32[c],block.frames,0.f);}
        data_.numSamples=static_cast<int32>(block.frames);
        context_.projectTimeSamples=block.position;context_.tempo=block.tempo;context_.projectTimeMusic=block.quarter;
        context_.state=(block.playing?Vst::ProcessContext::kPlaying:0)|Vst::ProcessContext::kTempoValid|Vst::ProcessContext::kProjectTimeMusicValid;
        if(block.meter.valid){context_.timeSigNumerator=block.meter.numerator;context_.timeSigDenominator=block.meter.denominator;context_.barPositionMusic=block.meter.bar_quarter;context_.state|=Vst::ProcessContext::kTimeSigValid|Vst::ProcessContext::kBarPositionValid;}
        if(!safe_process(processor_,&data_)||
           (borrowed_render_&&data_.processMode==kOffline&&offline_invalidated_)){fault_=true;return;}
        if (observe_output_&&!borrowed_render_) for (int32 i = events_out_.getEventCount(); i > 0; --i) {
            Event e{};
            if (events_out_.getEvent(i - 1, e) == kResultOk && e.busIndex == 0 && e.type == Event::kNoteOnEvent &&
                e.noteOn.velocity > 0 && e.noteOn.channel >= 0 && e.noteOn.channel < 16 && e.noteOn.pitch >= 0 && e.noteOn.pitch < 128) {
                output_note_.store(e.noteOn.channel * 128 + e.noteOn.pitch, std::memory_order_relaxed);
                break;
            }
        }
        for(std::uint32_t f=0;f<block.frames;++f)for(int32 c=0;c<data_.outputs[0].numChannels;++c){const auto v=(data_.outputs[0].silenceFlags&(uint64{1}<<c))?0.f:data_.outputs[0].channelBuffers32[c][f];block.audio[static_cast<std::size_t>(f)*block.channels+c]=std::isfinite(v)?v:0;}
        context_.projectTimeSamples+=block.frames;
    }
};
}
std::vector<VstPlugin> probe_vst3(const std::string& path){std::string error;auto m=VST3::Hosting::Module::create(path,error);if(!m)throw std::runtime_error(error);std::vector<VstPlugin> list;for(const auto& c:m->getFactory().classInfos())if(c.category()==kVstAudioEffectClass)list.push_back({path,c.ID().toString(),c.name(),c.vendor(),c.version(),std::find(c.subCategories().begin(),c.subCategories().end(),"Instrument")!=c.subCategories().end()});return list;}
std::unique_ptr<IProcessor> vst3_factory(const NodeState& node){return std::make_unique<Plugin>(node);}
std::unique_ptr<IProcessor> vst3_instrument_factory(const NodeState& node){return std::make_unique<Plugin>(node,true);}
std::unique_ptr<IProcessor> hosted_factory(const NodeState& node){return node.format==ProcessorFormat::vst3?vst3_factory(node):native_factory(node);}
}
