#pragma once
#include <mrs/audio.hpp>
#include <mrs/direct_midi_router.hpp>
#include <mrs/smart_voicing.hpp>
#include <mrs/midi_automation.hpp>
#include <bitset>
#include <memory>
#include <string>
#include <utility>
#include <vector>
namespace mrs::desktop {
struct MidiInputPort {std::string id,name;unsigned index{};bool operator==(const MidiInputPort&)const=default;};
struct MidiInputRoute {std::string port;std::size_t track{};int channel{-1};bool control_only{};bool operator==(const MidiInputRoute&)const=default;};
inline constexpr double max_prelisten=25.;
inline constexpr int prelisten_off=1; // ComboBox item IDs are positive; not a note division.
using audio::prelisten_harmony;
Sample arranger_event_sample(const audio::RealtimeState&,std::uint64_t now,std::uint64_t stamp,std::uint32_t rate) noexcept;
struct ArrangerMidiInputRoute {
    std::size_t source{};
    audio::ArrangerDestinations destinations;
    audio::DirectMidiDistribution mode{};
    std::optional<audio::SmartVoicingSettings> melody{};
    bool preview{};
    std::optional<Id> instance{};
    bool clip_playback{};
    bool recording{};
    bool monitor{true};
    bool bass{};
    int bass_minimum_pitch{-1};
    bool bass_chromatic{true};
    bool bass_root_chromatic{};
    int bass_tessitura{-1};
    // Non-RT MIDI bridge data; an enabled clip takes priority when clips overlap.
    std::vector<std::pair<Sample,Sample>> arranger_off{}, arranger_on{};
    bool bass_record_degrees{};
    processing::ArticulationKeys articulation_keys{};
    struct PrelistenWindow {
        Sample begin,end;
        audio::LiveVoicingTimeline::Harmony upcoming;
        bool operator==(const PrelistenWindow&) const = default;
    };
    std::vector<PrelistenWindow> prelisten_windows{};
    void prepare_prelisten(const Project&,double advanceTicks);
    bool operator==(const ArrangerMidiInputRoute&) const = default;
};
// Owned by the non-RT MIDI bridge. Each route keeps its own held notes and sustain.
class ArrangerMidiRouter {
public:
    explicit ArrangerMidiRouter(audio::AudioEngine&);
    ~ArrangerMidiRouter();
    void configure(std::span<const ArrangerMidiInputRoute>);
    bool update_melody_settings(std::span<const ArrangerMidiInputRoute>);
    void reset(std::uint64_t generation, std::uint64_t epoch);
    void set_playing(bool);
    void input(std::size_t source, processing::MidiEvent, std::uint64_t timestamp,
               const audio::LiveVoicingTimeline::Harmony&, Sample position=0);
    void flush(const audio::LiveVoicingTimeline::Harmony&,Sample position=0);
private:
    struct State;
    audio::AudioEngine& engine_;
    std::vector<State> arrangers_;
    std::uint64_t generation_{}, epoch_{};
    bool playing_{};
};
// One temporary mapping per session. Device identity/channel and input CC
// are independent from the destination lane. The bridge owns this state under
// its existing non-RT request mutex; no device/audio callback consults it.
struct TemporaryCcMapping {
    std::size_t track{};std::optional<MidiAutomationKey> output;
    std::string port{};int channel{-1},cc{-1};
    bool learned()const noexcept{return cc>=0;}
    bool accept(std::string_view source,processing::MidiEvent event){
        if(event.kind!=processing::MidiKind::cc||event.data1>=120)return false;
        if(!learned()){port=source;channel=event.channel;cc=event.data1;}
        return source==port&&channel==event.channel&&cc==event.data1;
    }
    processing::MidiEvent remap(processing::MidiEvent event)const noexcept{
        if(!output)return event;
        const auto key=*output;const auto value=event.data2;
        event.kind=static_cast<processing::MidiKind>(key.type);event.channel=static_cast<std::uint8_t>(key.channel);
        if(key.type==5){const auto bend=static_cast<int>(value)*129;event.data1=static_cast<std::uint8_t>(bend&127);event.data2=static_cast<std::uint8_t>(bend>>7);}
        else if(key.type==3||key.type==4){event.data1=value;event.data2=0;}
        else{event.data1=static_cast<std::uint8_t>(key.number);event.data2=value;}
        return event;
    }
};
// Windows driver callbacks -> bounded port queues -> one non-RT bridge producer
// -> engine SPSC -> device-owned instrument processor. No graph pointers cross here.
struct ControlCc {
    std::string port;
    int channel{}, number{}, value{};
};
// Bridge worker only. Bound UI work during floods, retaining switch edges
// and the latest pedal position for each source.
struct ControlInbox {
    std::vector<ControlCc> pending;
    void receive(const MidiInputRoute& route,const std::string& port,const processing::MidiEvent& event){
        if(!route.control_only||event.kind!=processing::MidiKind::cc||route.port!=port||
           (route.channel>=0&&route.channel!=event.channel))return;
        for(auto it=pending.rbegin();it!=pending.rend();++it){
            if(it->channel!=event.channel||it->number!=event.data1||it->port!=port)continue;
            if((it->value>=64)==(event.data2>=64)){it->value=event.data2;return;}
            break;
        }
        if(pending.size()==256)pending.erase(pending.begin());
        pending.push_back({port,event.channel,event.data1,event.data2});
    }
};
class MidiInputs {
public:
    struct Keyswitch { Id instance; int pitch{}; std::uint64_t generation{}; };
    explicit MidiInputs(std::shared_ptr<audio::AudioEngine>);
    ~MidiInputs();
    static std::vector<MidiInputPort> ports();
    void routes(std::vector<MidiInputRoute>,std::uint64_t generation,std::vector<ArrangerMidiInputRoute> arrangers={},
                std::bitset<audio::max_mixer_tracks> arranged_tracks={},
                std::shared_ptr<const audio::LiveVoicingTimeline> harmony={});
    std::string status(const std::string&) const;
    std::bitset<128> held_notes(const std::string& port, int channel) const;
    std::vector<Keyswitch> take_keyswitches();
    std::vector<ControlCc> take_control_cc();
    void begin_cc_learn(std::size_t track,std::optional<MidiAutomationKey> output={});
    void clear_cc_learn();void update_cc_learn_track(std::size_t);
    std::optional<TemporaryCcMapping> cc_learn()const;
    std::vector<std::uint8_t> take_cc_learn_values();
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
bool decode_midi_short(std::uint32_t,processing::MidiEvent&) noexcept;
}
