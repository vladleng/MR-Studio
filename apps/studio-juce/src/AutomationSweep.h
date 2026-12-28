#pragma once
#include <mrs/midi_automation.hpp>
#include <algorithm>
#include <set>
#include <cmath>
namespace ui {
// A single dragged point can cross neighbours. Keep both ends of a swept
// section and remove only points of the same lane within that section.
inline void sweepMidiAutomation(std::vector<mrs::MidiChannelEvent>& events,
    mrs::MidiChannelEvent anchor,mrs::MidiChannelEvent moved,const mrs::Id& originId){
    const auto key=mrs::midi_automation_key(anchor);
    const auto low=std::min(anchor.start,moved.start),high=std::max(anchor.start,moved.start);
    const auto crossed=[&](const auto& e){return e.id!=anchor.id&&mrs::midi_automation_key(e)==key&&
        e.start>=low&&e.start<=high;};
    const bool clear=low!=high&&std::ranges::any_of(events,crossed);
    if(clear)std::erase_if(events,crossed);
    if(clear){if(anchor.start<moved.start){anchor.bend=0;anchor.control_x=0;}else{moved.bend=0;moved.control_x=0;}}
    const auto at=std::ranges::find(events,anchor.id,&mrs::MidiChannelEvent::id);
    if(at!=events.end())*at=moved;else events.push_back(moved);
    if(clear){anchor.id=originId;events.push_back(anchor);}
}
inline std::size_t sweepTrackAutomation(std::vector<mrs::TrackAutomationPoint>& points,
    mrs::TrackAutomationPoint anchor,mrs::TrackAutomationPoint moved,bool logarithmic=false){
    const auto low=std::min(anchor.tick,moved.tick),high=std::max(anchor.tick,moved.tick);
    const auto crossed=[&](const auto& p){return p.tick!=anchor.tick&&p.tick>=low&&p.tick<=high;};
    const bool clear=low!=high&&std::ranges::any_of(points,crossed);
    std::erase_if(points,[&](const auto& p){return p.tick==anchor.tick||(clear&&crossed(p));});
    if(clear){if(anchor.tick<moved.tick){anchor.bend=0;anchor.control_x=logarithmic?.5f:0.f;}else{moved.bend=0;moved.control_x=logarithmic?.5f:0.f;}points.push_back(anchor);}
    points.push_back(moved);std::ranges::sort(points,{},&mrs::TrackAutomationPoint::tick);
    return std::ranges::find(points,moved.tick,&mrs::TrackAutomationPoint::tick)-points.begin();
}
// Group moves preserve offsets and curvatures; only exact same-lane collisions
// at the destination are replaced. Unlike the single-point sweep, intervening
// unselected points outside the landing coordinates are not consumed.
inline std::set<mrs::Tick> placeTrackAutomationGroup(
    std::vector<mrs::TrackAutomationPoint>& points,const std::vector<mrs::TrackAutomationPoint>& group,
    mrs::TrackAutomationTarget target,std::uint32_t steps,mrs::Tick dt,double dv,bool copy,bool paste=false){
    std::set<mrs::Tick> selected;
    if(group.empty())return selected;
    mrs::Tick low=-mrs::max_tick,high=mrs::max_tick;double vlow=-1,vhigh=1;
    std::set<mrs::Tick> origins;
    for(const auto& item:group){origins.insert(item.tick);low=std::max(low,-item.tick);high=std::min(high,mrs::max_tick-item.tick);
        const auto v=mrs::automation_fraction(target,item.value);vlow=std::max(vlow,-v);vhigh=std::min(vhigh,1-v);}
    dt=std::clamp(dt,low,high);dv=std::clamp(dv,vlow,vhigh);
    if(copy&&!paste&&(!dt||std::ranges::any_of(group,[&](const auto& item){return origins.contains(item.tick+dt);})))return {};
    std::vector<mrs::TrackAutomationPoint> moved;
    for(auto item:group){item.tick+=dt;if(dv!=0){auto normalized=std::clamp(mrs::automation_fraction(target,item.value)+dv,0.,1.);if(steps)normalized=std::round(normalized*steps)/steps;item.value=static_cast<float>(mrs::automation_value(target,normalized));}selected.insert(item.tick);moved.push_back(item);}
    std::erase_if(points,[&](const auto& item){return (!copy&&origins.contains(item.tick))||selected.contains(item.tick);});
    points.insert(points.end(),moved.begin(),moved.end());std::ranges::sort(points,{},&mrs::TrackAutomationPoint::tick);
    return selected;
}
inline std::set<std::string> placeMidiAutomationGroup(std::vector<mrs::MidiChannelEvent>& events,
    const std::vector<mrs::MidiChannelEvent>& group,mrs::MidiAutomationKey key,mrs::Tick begin,mrs::Tick end,
    mrs::Tick dt,int dv,bool copy,bool paste=false){
    std::set<std::string> selected;
    if(group.empty())return selected;
    mrs::Tick low=-mrs::max_tick,high=mrs::max_tick;int vlow=-16383,vhigh=16383;std::set<std::string> origins;std::set<mrs::Tick> originTicks,landing;
    for(const auto& item:group){origins.insert(item.id.value);originTicks.insert(item.start);low=std::max(low,begin-item.start);high=std::min(high,end-item.start);const auto value=mrs::midi_event_value(item);vlow=std::max(vlow,(key.type==5?-8192:0)-value);vhigh=std::min(vhigh,(key.type==5?8191:127)-value);}
    if(low>high)return selected;dt=std::clamp(dt,low,high);dv=std::clamp(dv,vlow,vhigh);
    if(copy&&!paste&&(!dt||std::ranges::any_of(group,[&](const auto& item){return originTicks.contains(item.start+dt)&&mrs::midi_automation_key(item)==key;})))return {};
    std::vector<mrs::MidiChannelEvent> moved;
    for(auto item:group){const auto value=mrs::midi_event_value(item)+dv;item.start+=dt;if(copy)item.id=mrs::new_id();item.kind=key.type;item.channel=key.channel;if(key.type==2||key.type==6)item.data1=key.number;mrs::set_midi_event_value(item,value);landing.insert(item.start);selected.insert(item.id.value);moved.push_back(item);}
    std::erase_if(events,[&](const auto& item){return (!copy&&origins.contains(item.id.value))||(mrs::midi_automation_key(item)==key&&landing.contains(item.start));});
    events.insert(events.end(),moved.begin(),moved.end());return selected;
}
}
