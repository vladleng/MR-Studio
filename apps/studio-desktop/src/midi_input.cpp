#include "arranger_control.hpp"
#include <deque>
#include <cmath>
#include <mrs/musical.hpp>
#include <mrs/midi_recording.hpp>
#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#endif
namespace mrs::desktop {
// The bridge may drain attacks from both sides of a chord boundary in one poll.
// Resolve each attack against its original event time, using the same clock
// conversion as the recorder. This does not delay or move any MIDI event.
Sample arranger_event_sample(const audio::RealtimeState& state,std::uint64_t now,std::uint64_t stamp,std::uint32_t rate) noexcept {
    if(state.playback!=PlaybackState::playing&&!state.count_remaining)return state.sample;
    const auto head=std::max<Sample>(0,state.sample-state.count_remaining);
    if(!stamp||stamp>=now)return head;
    const auto elapsed=static_cast<Sample>(std::min(static_cast<long double>(max_sample),
        static_cast<long double>(now-stamp)*rate/1000000000.L));
    if(state.loop&&!state.count_remaining&&head>=state.loop->start&&head<state.loop->end){
        const auto length=state.loop->end-state.loop->start;
        if(length>0&&elapsed>head-state.loop->start)
            return state.loop->start+(head-state.loop->start-(elapsed%length)+length)%length;
    }
    return audio::midi_record_sample(head,0,now,stamp,rate);
}
void ArrangerMidiInputRoute::prepare_prelisten(const Project& project,double advanceTicks){
    prelisten_windows.clear();
    if(advanceTicks<=0.)return;
    const Timeline timeline(project.time,project.sample_rate);
    for(std::size_t i=1;i<project.chords.size();++i){
        const auto& current=project.chords[i-1];
        const auto begin=audio::prelisten_start(current,project.chords[i],advanceTicks);
        if(begin<current.end){
            prelisten_windows.push_back({timeline.to_samples(begin),timeline.to_samples(current.end),
                                         audio::arranger_harmony_at(project,project.chords[i].start)});
        }
    }
}
bool decode_midi_short(std::uint32_t raw,processing::MidiEvent& e) noexcept {
    using K=processing::MidiKind;
    const auto status=raw&255U;const auto type=status>>4;
    if(status<0x80||type>0xE)return false;
    e={0,K::note_off,static_cast<std::uint8_t>(status&15),static_cast<std::uint8_t>((raw>>8)&127),static_cast<std::uint8_t>((raw>>16)&127)};
    switch(type){case 8:e.kind=K::note_off;break;case 9:e.kind=e.data2?K::note_on:K::note_off;break;case 10:e.kind=K::poly_pressure;break;case 11:e.kind=K::cc;break;case 12:e.kind=K::program;e.data2=0;break;case 13:e.kind=K::pressure;e.data2=0;break;case 14:e.kind=K::pitch_bend;break;default:return false;}
    return true;
}
std::vector<MidiInputPort> MidiInputs::ports(){
    std::vector<MidiInputPort> result;
#ifdef _WIN32
    std::map<std::string,unsigned> duplicates;
    for(UINT i=0;i<midiInGetNumDevs();++i){MIDIINCAPSW caps{};if(midiInGetDevCapsW(i,&caps,sizeof(caps))!=MMSYSERR_NOERROR)continue;
        const int n=WideCharToMultiByte(CP_UTF8,0,caps.szPname,-1,nullptr,0,nullptr,nullptr);if(n<=0)continue;
        std::string name(static_cast<std::size_t>(n),0);WideCharToMultiByte(CP_UTF8,0,caps.szPname,-1,name.data(),n,nullptr,nullptr);name.pop_back();
        auto key="winmm:"+std::to_string(caps.wMid)+":"+std::to_string(caps.wPid)+":"+name;key+=":"+std::to_string(duplicates[key]++);result.push_back({key,name,i});
    }
#endif
    return result;
}
struct ArrangerMidiRouter::State {
    ArrangerMidiInputRoute route;
    audio::DirectMidiRouter router;
    std::unique_ptr<audio::LiveMelodyVoicing> melody;
    std::vector<processing::MidiEvent> group;
    std::optional<audio::LiveVoicingTimeline::Harmony> group_harmony;
    std::vector<audio::DirectMidiEvent> routed;
    std::uint64_t timestamp{};
    std::optional<ArrangerMidiInputRoute::PrelistenWindow> anticipation;

    // Latch only on attack. A held melody must not reharmonize merely because
    // the playhead entered the window, or jump back on the next MIDI poll.
    void attack(Sample position){
        anticipation.reset();
        const auto& windows=route.prelisten_windows;
        const auto at=std::upper_bound(windows.begin(),windows.end(),position,
            [](Sample sample,const auto& window){return sample<window.begin;});
        if(at!=windows.begin()&&position<std::prev(at)->end)anticipation=*std::prev(at);
    }
    const audio::LiveVoicingTimeline::Harmony& effective(const audio::LiveVoicingTimeline::Harmony& current) const {
        return anticipation?anticipation->upcoming:current;
    }

    // The bridge owns these queues. Pair by source key even for overlapping
    // strikes and silent alterations, independently of later chord changes.
    std::map<int,std::deque<int>> bass_notes;
    std::map<int,std::deque<bool>> bypass_notes;
    std::bitset<16> bypass_sustain;
    // Keep Note Off on its attack's path even if playhead/clip state changes.
    bool bypass_melody_note(processing::MidiEvent event,bool bypass){
        using Kind=processing::MidiKind;
        const int index=128*event.channel+event.data1;
        if(event.kind==Kind::note_on&&event.data2){bypass_notes[index].push_back(bypass);return bypass;}
        const auto at=bypass_notes.find(index);
        if(at==bypass_notes.end())return bypass;
        const bool raw=at->second.front();
        at->second.pop_front();
        if(at->second.empty())bypass_notes.erase(at);
        return raw;
    }
    void bass_input(processing::MidiEvent event,const audio::LiveVoicingTimeline::Harmony& harmony){
        using Kind=processing::MidiKind;
        const int index=128*event.channel+event.data1;
        std::optional<RiffNoteHarmony> source;
        bool service=false;
        if(event.kind==Kind::note_on&&event.data2){
            service=route.articulation_keys[event.channel][event.data1];
            const bool bypass=!route.bass_record_degrees||service;
            if(!bypass&&harmony.chord)source=RiffNoteHarmony{*harmony.chord,
                route.melody&&route.melody->key?route.melody->key:harmony.key,harmony.next};
            const int pitch=bypass ? (service?event.data1:audio::bass_range_pitch(event.data1,route.bass_minimum_pitch,route.articulation_keys[event.channel])) : audio::bass_context_degree(harmony,event.data1,route.melody?route.melody->key:std::nullopt,route.bass_minimum_pitch,route.bass_chromatic,route.bass_tessitura,route.bass_root_chromatic).pitch;
            bass_notes[index].push_back(pitch);
            if(pitch<0)return;
            event.data1=static_cast<std::uint8_t>(pitch);
        }else if(event.kind==Kind::note_off||event.kind==Kind::note_on){
            const auto at=bass_notes.find(index);
            if(at==bass_notes.end())return;
            const auto pitch=at->second.front();
            at->second.pop_front();
            if(at->second.empty())bass_notes.erase(at);
            if(pitch<0)return;
            event.data1=static_cast<std::uint8_t>(pitch);
        }
        if(event.kind==Kind::cc&&(event.data1==120||event.data1==123))
            std::erase_if(bass_notes,[&](const auto& entry){return entry.first/128==event.channel;});
        routed.push_back({0,event,source,service});
    }

    explicit State(const ArrangerMidiInputRoute& config)
        : route(config), router(config.mode),
          melody(!config.bass&&config.melody ? std::make_unique<audio::LiveMelodyVoicing>(*config.melody) : nullptr) {}
    void reset() {
        router.reset();
        anticipation.reset();
        bass_notes.clear();
        bypass_notes.clear();
        bypass_sustain.reset();
        if (melody) melody->reset();
        group.clear();group_harmony.reset();
        routed.clear();
        timestamp = 0;
    }
    void forward(audio::AudioEngine& engine, std::uint64_t generation, std::uint64_t epoch, std::uint64_t time) {
        for (const auto& event : routed)
            for (const auto destination : route.destinations[event.voice])
                engine.enqueue_live_midi({generation, destination, event.midi, time, 0, epoch, false, route.bass&&route.recording,event.riff_source,event.riff_service});
        routed.clear();
    }
    void flush_group(const audio::LiveVoicingTimeline::Harmony& harmony) {
        if (group.empty()) return;
        melody->notes(group,group_harmony?*group_harmony:effective(harmony),routed);
        group.clear();group_harmony.reset();
    }
};

ArrangerMidiRouter::ArrangerMidiRouter(audio::AudioEngine& engine):engine_(engine) {}
ArrangerMidiRouter::~ArrangerMidiRouter()=default;
void ArrangerMidiRouter::configure(std::span<const ArrangerMidiInputRoute> routes) {
    arrangers_.clear();
    arrangers_.reserve(routes.size());
    for (const auto& route : routes) arrangers_.emplace_back(route);
}
bool ArrangerMidiRouter::update_melody_settings(std::span<const ArrangerMidiInputRoute> routes) {
    if(routes.size()!=arrangers_.size())return false;
    for(std::size_t i=0;i<routes.size();++i){
        const auto& before=arrangers_[i].route;
        const auto& after=routes[i];
        if(before.bass!=after.bass||(before.bass&&before.melody!=after.melody)||
           before.melody.has_value()!=after.melody.has_value()||before.source!=after.source||
           before.destinations!=after.destinations||before.mode!=after.mode||before.preview!=after.preview||
           before.instance!=after.instance||before.clip_playback!=after.clip_playback||
           before.recording!=after.recording||before.monitor!=after.monitor||before.bass_minimum_pitch!=after.bass_minimum_pitch||
           before.bass_root_chromatic!=after.bass_root_chromatic||before.bass_chromatic!=after.bass_chromatic||before.bass_tessitura!=after.bass_tessitura||
           before.arranger_off!=after.arranger_off||before.arranger_on!=after.arranger_on)return false;
    }
    for(std::size_t i=0;i<routes.size();++i){
        auto& current=arrangers_[i];
        // Input-only changes affect the next attack. Retain the FIFO for held notes.
        current.route.bass_record_degrees=routes[i].bass_record_degrees;
        current.route.prelisten_windows=routes[i].prelisten_windows;
        current.route.articulation_keys=routes[i].articulation_keys;
        if(current.route.melody==routes[i].melody)continue;
        current.melody->set_settings(*routes[i].melody,current.routed);
        current.forward(engine_,generation_,epoch_,audio::midi_clock_ns());
        current.route.melody=routes[i].melody;
    }
    return true;
}
void ArrangerMidiRouter::reset(std::uint64_t generation, std::uint64_t epoch) {
    generation_=generation;
    epoch_=epoch;
    for (auto& arranger : arrangers_) arranger.reset();
}
void ArrangerMidiRouter::set_playing(bool playing) {
    if(playing&&!playing_)for(auto& arranger:arrangers_){
        if(!arranger.route.clip_playback||arranger.route.recording||!arranger.melody)continue;
        arranger.group.clear();arranger.group_harmony.reset();
        arranger.melody->release(arranger.routed);
        arranger.forward(engine_,generation_,epoch_,audio::midi_clock_ns());
    }
    playing_=playing;
}
void ArrangerMidiRouter::input(std::size_t source, processing::MidiEvent event, std::uint64_t timestamp,
                              const audio::LiveVoicingTimeline::Harmony& harmony, Sample position) {
    using Kind=processing::MidiKind;
    for (auto& arranger : arrangers_) {
        const auto& route=arranger.route;
        if(route.source!=source||!route.monitor)continue;
        const bool bypass=arranger_bypassed_at(route,position);
        const bool keyswitch=arranger_control_note(route,event);
        if(!route.bass&&route.clip_playback&&!route.arranger_off.empty()){
            const auto send_raw=[&]{
                engine_.enqueue_live_midi({generation_,source,event,timestamp,0,epoch_});
            };
            const bool note=event.kind==Kind::note_on||event.kind==Kind::note_off;
            if(note){
                if(keyswitch&&!bypass&&event.kind==Kind::note_on&&event.data2)continue;
                if(arranger.bypass_melody_note(event,bypass)){send_raw();continue;}
            }else{
                const bool pedal=event.kind==Kind::cc&&event.data1==64;
                const bool panic=event.kind==Kind::cc&&(event.data1==120||event.data1==123);
                const bool release=panic||(pedal&&event.data2<64);
                if(bypass||(release&&arranger.bypass_sustain[event.channel])){
                    send_raw();
                    if(pedal||panic)arranger.bypass_sustain.set(event.channel,!release);
                    if(panic)std::erase_if(arranger.bypass_notes,[&](const auto& entry){return entry.first/128==event.channel;});
                }
                // A pedal or panic release also reaches previously arranged notes.
                if(bypass&&!release)continue;
            }
        }
        if(keyswitch||(playing_&&!route.bass&&route.clip_playback&&!route.recording))continue;
        const bool attack=event.kind==Kind::note_on&&event.data2;
        if(route.bass){
            if(attack)arranger.attack(position);
            arranger.bass_input(event,arranger.effective(harmony));
            arranger.forward(engine_,generation_,epoch_,timestamp);
        }else if (arranger.melody) {
            const bool note=event.kind==Kind::note_on||event.kind==Kind::note_off;
            if (timestamp!=arranger.timestamp||!note) {
                arranger.flush_group(harmony);
                arranger.forward(engine_,generation_,epoch_,arranger.timestamp);
            }
            if (note) {
                if(attack){arranger.attack(position);arranger.group_harmony=arranger.effective(harmony);}
                arranger.group.push_back(event);
            }
            else {
                arranger.melody->input(event,harmony,arranger.routed);
                arranger.forward(engine_,generation_,epoch_,timestamp);
            }
        } else {
            arranger.router.input(event,timestamp,arranger.routed);
            arranger.forward(engine_,generation_,epoch_,timestamp);
        }
        arranger.timestamp=timestamp;
    }
}
void ArrangerMidiRouter::flush(const audio::LiveVoicingTimeline::Harmony& harmony,Sample position) {
    for (auto& arranger : arrangers_) {
        if(arranger.route.bass)continue;
        if (arranger.melody) {
            arranger.flush_group(harmony);
            arranger.forward(engine_,generation_,epoch_,arranger.timestamp);
            auto& early=arranger.anticipation;
            if(early&&(position<early->begin||position>=early->end))early.reset();
            arranger.melody->refresh(arranger.effective(harmony),arranger.routed);
            arranger.forward(engine_,generation_,epoch_,audio::midi_clock_ns());
        } else {
            arranger.router.flush(arranger.routed);
            arranger.forward(engine_,generation_,epoch_,arranger.timestamp);
        }
    }
}
struct MidiInputs::Impl {
    std::shared_ptr<audio::AudioEngine> engine;
    mutable std::mutex requests;
    std::vector<MidiInputRoute> requested;
    std::vector<ArrangerMidiInputRoute> requested_arrangers;
    std::bitset<audio::max_mixer_tracks> requested_arranged_tracks;
    std::shared_ptr<const audio::LiveVoicingTimeline> requested_harmony;
    std::vector<MidiInputs::Keyswitch> keyswitches;
    ControlInbox controls;
    std::optional<TemporaryCcMapping> cc_mapping;std::vector<std::uint8_t> cc_values;
    std::uint64_t generation{},request_serial{};
    std::map<std::string,std::string> statuses;
    std::map<std::string,std::array<std::bitset<128>,16>> held;
    std::atomic<bool> quit{};
    std::thread worker;
#ifdef _WIN32
    struct Port {
        Impl* owner{};MidiInputPort info;HMIDIIN handle{};
        struct Message {std::uint32_t raw{};std::uint64_t timestamp{};};
        std::uint64_t start_ns{};std::mutex mutex;audio::SpscQueue<Message,1024> queue;
        ~Port(){if(handle){midiInStop(handle);midiInReset(handle);midiInClose(handle);}}
        static void CALLBACK receive(HMIDIIN,UINT message,DWORD_PTR user,DWORD_PTR data,DWORD_PTR stamp){
            auto& port=*reinterpret_cast<Port*>(user);
            if(message==MIM_DATA){std::lock_guard lock(port.mutex);if(!port.queue.push({static_cast<std::uint32_t>(data),port.start_ns+static_cast<std::uint64_t>(static_cast<DWORD>(stamp))*1000000ULL}))port.owner->engine->midi_overflow();}
            else if(message==MIM_ERROR)port.owner->engine->midi_input_lost();
        }
    };
#endif
    explicit Impl(std::shared_ptr<audio::AudioEngine> e):engine(std::move(e)){worker=std::thread([this]{run();});}
    ~Impl(){quit=true;if(worker.joinable())worker.join();engine->midi_panic();}
    void run() noexcept {
        try{
            std::vector<MidiInputRoute> active;std::uint64_t applied_request=~std::uint64_t{};
#ifdef _WIN32
            std::uint64_t active_generation=~std::uint64_t{};
            std::uint64_t router_epoch=engine->midi_router_epoch();
            std::vector<ArrangerMidiInputRoute> active_config;
            ArrangerMidiRouter arranger_router(*engine);
            std::bitset<audio::max_mixer_tracks> arranged_tracks;
            std::shared_ptr<const audio::LiveVoicingTimeline> active_harmony;
            audio::RealtimeState position;
#endif
            std::vector<MidiInputPort> inventory;
            auto check=std::chrono::steady_clock::time_point{};
#ifdef _WIN32
            std::vector<std::unique_ptr<Port>> opened;
#endif
            while(!quit){
                bool changed=false;
                {std::lock_guard lock(requests);if(applied_request!=request_serial){changed=active!=requested;active=requested;
#ifdef _WIN32
                    if(active_config!=requested_arrangers || arranged_tracks!=requested_arranged_tracks){
                        const bool same_graph=active_generation==generation;
                        if(!same_graph||arranged_tracks!=requested_arranged_tracks||
                           !arranger_router.update_melody_settings(requested_arrangers)){
                            if(same_graph)engine->reset_live_router();
                            arranger_router.configure(requested_arrangers);
                        }
                        active_config=requested_arrangers;
                        arranged_tracks=requested_arranged_tracks;
                    }
                    if(active_generation!=generation||changed)
                        arranger_router.reset(generation,engine->midi_router_epoch());
                    active_generation=generation;
                    active_harmony=requested_harmony;
#endif
                    applied_request=request_serial;}}
                const auto now=std::chrono::steady_clock::now();
                if(now>=check){auto current=ports();changed|=current!=inventory;inventory=std::move(current);check=now+std::chrono::seconds(1);}
                if(changed){
#ifdef _WIN32
                    arranger_router.reset(active_generation,engine->midi_router_epoch());
                    if(!opened.empty())engine->midi_input_lost();opened.clear();std::map<std::string,std::string> state;
                    for(const auto& route:active){if(state.contains(route.port))continue;auto at=std::find_if(inventory.begin(),inventory.end(),[&](const auto& p){return p.id==route.port;});
                        if(at==inventory.end()){state[route.port]="MIDI: missing";continue;}
                        auto port=std::make_unique<Port>();port->owner=this;port->info=*at;
                        if(midiInOpen(&port->handle,at->index,reinterpret_cast<DWORD_PTR>(&Port::receive),reinterpret_cast<DWORD_PTR>(port.get()),CALLBACK_FUNCTION)!=MMSYSERR_NOERROR){state[route.port]="MIDI: unavailable";continue;}
                        port->start_ns=audio::midi_clock_ns();
                        if(midiInStart(port->handle)!=MMSYSERR_NOERROR){state[route.port]="MIDI: unavailable";continue;}
                        state[route.port]="MIDI: connected";opened.push_back(std::move(port));
                    }
                    {std::lock_guard lock(requests);statuses=std::move(state);held.clear();}
#endif
                }
#ifdef _WIN32
                const auto now_epoch=engine->midi_router_epoch();
                if(router_epoch!=now_epoch){
                    arranger_router.reset(active_generation,now_epoch);
                    router_epoch=now_epoch;
                }
                engine->try_state(position);
                const auto poll_time=audio::midi_clock_ns();
                arranger_router.set_playing(position.playback==PlaybackState::playing);
                const auto harmony=active_harmony?active_harmony->at(position.sample):audio::LiveVoicingTimeline::Harmony{};
                for(auto& port:opened)for(int n=0;n<1023;++n){Port::Message message{};{std::lock_guard lock(port->mutex);if(!port->queue.pop(message))break;}
                    processing::MidiEvent event;if(!decode_midi_short(message.raw,event))continue;
                    using Kind = processing::MidiKind;
                    if (event.kind == Kind::note_on || event.kind == Kind::note_off ||
                        (event.kind == Kind::cc && (event.data1 == 120 || event.data1 == 123))) {
                        std::lock_guard lock(requests);
                        auto& notes = held[port->info.id][event.channel];
                        if (event.kind == Kind::cc) notes.reset();
                        else notes.set(event.data1,event.kind == Kind::note_on);
                    }
                    // Learn only from decoded CC messages on the bridge worker.
                    // Suppress the input CC on the destination track, not on
                    // unrelated routes, and deliver converted MIDI to the same
                    // existing live queue/recorder with its original timestamp.
                    std::optional<std::size_t> intercepted;
                    if(event.kind==Kind::cc){
                        std::lock_guard lock(requests);
                        if(applied_request==request_serial){
                            for(const auto& route:active)if(route.control_only&&route.port==port->info.id&&
                                (route.channel<0||route.channel==event.channel)){
                                controls.receive(route,port->info.id,event);break;
                            }
                        }
                        if(cc_mapping&&cc_mapping->accept(port->info.id,event)){
                            intercepted=cc_mapping->track;
                            if(cc_mapping->output){
                                engine->enqueue_live_midi({active_generation,*intercepted,cc_mapping->remap(event),message.timestamp});
                            }else{
                                if(cc_values.size()==128)cc_values.erase(cc_values.begin());
                                cc_values.push_back(event.data2);
                            }
                        }
                    }
                    const auto attack_sample=active_harmony?arranger_event_sample(position,poll_time,message.timestamp,active_harmony->sample_rate()):position.sample;
                    const auto attack_harmony=active_harmony?active_harmony->at(attack_sample):harmony;
                    const auto matches=[&](const MidiInputRoute& route){
                        return !route.control_only&&route.port==port->info.id&&(route.channel<0||route.channel==event.channel);
                    };
                    auto suppressed=arranged_tracks;
                    for(const auto& arranger:active_config)if(arranger.preview &&
                        std::ranges::any_of(active,[&](const auto& route){return route.track==arranger.source&&matches(route);})){
                        suppressed.set(arranger.source);
                        for(const auto& part:arranger.destinations)
                            for(const auto track:part)suppressed.set(track);
                    }
                    for(const auto& route:active)if(matches(route)&&(!intercepted||*intercepted!=route.track)){
                        bool keyswitch=false;
                        for(const auto& arranger:active_config)if(arranger.source==route.track&&!arranger_bypassed_at(arranger,attack_sample)&&arranger_control_note(arranger,event)){
                            keyswitch=true;
                            if(event.kind==Kind::note_on&&event.data2){
                                std::lock_guard lock(requests);
                                if(keyswitches.size()<128)
                                    keyswitches.push_back({*arranger.instance,event.data1,active_generation});
                            }
                        }
                        // Bass owns the source event even for a silent alteration.
                        const bool bass=std::ranges::any_of(active_config,[&](const auto& a){
                            return a.bass&&a.monitor&&a.source==route.track;
                        });
                        if(!keyswitch&&!bass)engine->enqueue_live_midi({active_generation,route.track,event,message.timestamp,0,0,suppressed.test(route.track)});
                        arranger_router.input(route.track,event,message.timestamp,attack_harmony,attack_sample);
                    }
                }
                arranger_router.flush(harmony,position.sample);
#endif
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }catch(...){engine->midi_input_lost();std::lock_guard lock(requests);held.clear();for(const auto& route:requested)statuses[route.port]="MIDI: bridge failed";}
    }
};
MidiInputs::MidiInputs(std::shared_ptr<audio::AudioEngine> engine):impl_(std::make_unique<Impl>(std::move(engine))){}
MidiInputs::~MidiInputs()=default;
void MidiInputs::routes(std::vector<MidiInputRoute> routes,std::uint64_t generation,
                       std::vector<ArrangerMidiInputRoute> arrangers,std::bitset<audio::max_mixer_tracks> arranged_tracks,
                       std::shared_ptr<const audio::LiveVoicingTimeline> harmony){
    std::lock_guard lock(impl_->requests);
    if(impl_->requested!=routes||impl_->generation!=generation||impl_->requested_arrangers!=arrangers||
       impl_->requested_arranged_tracks!=arranged_tracks||impl_->requested_harmony!=harmony){
        if(impl_->requested!=routes||impl_->generation!=generation)impl_->controls.pending.clear();
        impl_->requested=std::move(routes);impl_->generation=generation;
        impl_->requested_arrangers=std::move(arrangers);impl_->requested_arranged_tracks=arranged_tracks;
        impl_->requested_harmony=std::move(harmony);++impl_->request_serial;
    }
}
std::string MidiInputs::status(const std::string& port)const{if(port.empty())return "MIDI: off";std::lock_guard lock(impl_->requests);const auto at=impl_->statuses.find(port);return at==impl_->statuses.end()?"MIDI: opening":at->second;}
std::vector<MidiInputs::Keyswitch> MidiInputs::take_keyswitches(){
    std::lock_guard lock(impl_->requests);
    return std::exchange(impl_->keyswitches,{});
}
std::vector<ControlCc> MidiInputs::take_control_cc(){
    std::lock_guard lock(impl_->requests);
    return std::exchange(impl_->controls.pending,{});
}
void MidiInputs::begin_cc_learn(std::size_t track,std::optional<MidiAutomationKey> output){
    std::lock_guard lock(impl_->requests);impl_->cc_mapping=TemporaryCcMapping{track,output};impl_->cc_values.clear();
}
void MidiInputs::clear_cc_learn(){std::lock_guard lock(impl_->requests);impl_->cc_mapping.reset();impl_->cc_values.clear();}
void MidiInputs::update_cc_learn_track(std::size_t track){std::lock_guard lock(impl_->requests);if(impl_->cc_mapping)impl_->cc_mapping->track=track;}
std::optional<TemporaryCcMapping> MidiInputs::cc_learn()const{std::lock_guard lock(impl_->requests);return impl_->cc_mapping;}
std::vector<std::uint8_t> MidiInputs::take_cc_learn_values(){std::lock_guard lock(impl_->requests);return std::exchange(impl_->cc_values,{});}
std::bitset<128> MidiInputs::held_notes(const std::string& port, int channel) const {
    std::lock_guard lock(impl_->requests);
    const auto found = impl_->held.find(port);
    if (found == impl_->held.end() || channel >= 16) return {};
    if (channel >= 0) return found->second[static_cast<std::size_t>(channel)];
    std::bitset<128> notes;
    for (const auto& channel_notes : found->second) notes |= channel_notes;
    return notes;
}
}
