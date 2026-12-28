#pragma once
#include <mrs/midi_automation.hpp>
#include <mrs/processing.hpp>
#include <algorithm>
#include <cmath>

namespace mrs::audio {
enum class MidiControllerWriteMode { touch, latch, write };
struct MidiControllerWriteSpec {
    Id clip;
    MidiAutomationKey key;
    MidiControllerWriteMode mode{MidiControllerWriteMode::touch};
    Sample begin{},end{}; // actual arrangement sample range, independent of source trim
    std::uint32_t rate{48000};
    processing::MidiEvent initial;
    bool matches(processing::MidiEvent event,int channel_override=-1)const noexcept{
        return static_cast<int>(event.kind)==key.type&&event.channel==(channel_override>=0?channel_override:key.channel)&&
            ((key.type!=2&&key.type!=6)||event.data1==key.number);
    }
};
struct MidiControllerPunch {
    Tick begin{},end{}; // timeline ticks, inclusive. No other lane is affected.
    std::vector<MidiChannelEvent> events; // timeline ticks; last event at a tick wins
};

inline MidiChannelEvent midi_controller_at(const MidiClip& clip,MidiAutomationKey key,Tick source_tick){
    MidiChannelEvent out;out.kind=key.type;out.channel=key.channel;out.data1=key.number;out.start=source_tick;
    const MidiChannelEvent* left{},*right{};
    for(const auto& item:clip.events)if(midi_automation_key(item)==key){
        if(item.start<=source_tick&&(!left||item.start>=left->start))left=&item;
        else if(item.start>source_tick&&(!right||item.start<right->start))right=&item;
    }
    if(!left){if(right)out=*right;else set_midi_event_value(out,key.type==2&&(key.number==7||key.number==11)?127:key.type==2&&key.number==10?64:0);}
    else if(!right||source_tick==left->start||midi_automation_steps(key))out=*left;
    else {
        const auto value=midi_automation_normalized_value(*left,*right,double(source_tick-left->start)/double(right->start-left->start));
        set_midi_event_value(out,static_cast<int>(std::lround(key.type==5?value*16383-8192:value*127)));
    }
    out.start=source_tick;return out;
}
// Only the selected lane and the recorded source ranges are changed. Preserve
// all other MIDI note/CC/articulation/harmonic info exactly, including trim.
inline void apply_midi_controller_punches(MidiClip& clip,MidiAutomationKey key,std::span<const MidiControllerPunch> punches){
    for(const auto& punch:punches){
        if(punch.events.empty())continue;
        const auto zero=clip.start-clip.source_offset;
        const auto begin=std::max(clip.source_offset,punch.begin-zero);
        const auto end=std::min(clip.source_offset+clip.length-1,punch.end-zero);
        if(begin>end)continue;
        const auto before=midi_controller_at(clip,key,std::max(Tick{0},begin-1));
        const auto after=midi_controller_at(clip,key,end+1);
        const bool original=std::ranges::any_of(clip.events,[&](const auto& e){return midi_automation_key(e)==key;});
        std::erase_if(clip.events,[&](const auto& e){return midi_automation_key(e)==key&&e.start>=begin&&e.start<=end;});
        const auto put=[&](MidiChannelEvent e,Tick at,bool replace){
            if(const auto old=std::ranges::find_if(clip.events,[&](const auto& x){return x.start==at&&midi_automation_key(x)==key;});old!=clip.events.end()){
                if(replace){e.id=old->id;e.start=at;e.bend=0;e.control_x=0;*old=e;}return;
            }
            e.id=new_id();e.start=at;e.bend=0;e.control_x=0;clip.events.push_back(std::move(e));
        };
        // One-tick boundary anchors avoid interpolation into untouched time.
        if(original&&begin>clip.source_offset)put(before,begin-1,false);
        for(auto event:punch.events)put(event,std::clamp(event.start-zero,begin,end),true);
        if(punch.events.back().start-zero<end)put(punch.events.back(),end,true);
        if(original&&end+1<clip.source_offset+clip.length)put(after,end+1,false);
        std::ranges::stable_sort(clip.events,{},&MidiChannelEvent::start);
    }
}
}
