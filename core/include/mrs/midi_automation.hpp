#pragma once
#include <mrs/midi_clips.hpp>
#include <algorithm>
#include <tuple>
#include <set>
#include <map>
namespace mrs {
struct MidiAutomationKey {
    int type{},channel{},number{};
    bool operator==(const MidiAutomationKey&)const=default;
    bool operator<(const MidiAutomationKey& b)const{
        return std::tie(type,channel,number)<std::tie(b.type,b.channel,b.number);
    }
    bool valid()const noexcept{return type>=2&&type<=6&&channel>=0&&channel<16&&
        ((type==2||type==6)?number>=0&&number<128:number==0);}
};
inline MidiAutomationKey midi_automation_key(const MidiChannelEvent& e){
    return {e.kind,e.channel,(e.kind==2||e.kind==6)?e.data1:0};
}
inline std::vector<MidiAutomationKey> midi_automation_lanes(std::span<const MidiChannelEvent> events){
    std::set<MidiAutomationKey> unique;
    for(const auto& e:events)unique.insert(midi_automation_key(e));
    return {unique.begin(),unique.end()};
}
inline bool midi_automation_steps(MidiAutomationKey k){return k.type==3||(k.type==2&&!continuous_cc(k.number));}
inline double midi_automation_normalized_value(const MidiChannelEvent& e){
    const auto v=midi_event_value(e);
    return e.kind==5?(v+8192.0)/16383.0:v/127.0;
}
inline double midi_automation_normalized_value(const MidiChannelEvent& a,const MidiChannelEvent& b,double t){
    t=std::clamp(t,0.0,1.0);
    if(midi_automation_steps(midi_automation_key(a)))return midi_automation_normalized_value(t>=1.0?b:a);
    if(a.control_x)return automation_bezier(midi_automation_normalized_value(a),midi_automation_normalized_value(b),
        a.bend/(a.kind==5?16383.:127.),a.control_x,t);
    if(a.kind==2&&a.bend)return cc_curve(a.data2,b.data2,a.bend,t)/127.0;
    const auto x=midi_automation_normalized_value(a),y=midi_automation_normalized_value(b);
    return x+(y-x)*t;
}
}
