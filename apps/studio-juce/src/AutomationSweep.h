#pragma once
#include <mrs/midi_automation.hpp>
#include <algorithm>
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
}
