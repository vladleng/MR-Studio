#pragma once
#include <mrs/automation.hpp>
#include <mrs/arrangement.hpp>
#include <set>
#include <cmath>
#include <stdexcept>
namespace mrs::audio {
struct PreparedTrackAutomation {
    std::vector<AutomationSamplePoint> volume, pan;
    std::array<std::vector<AutomationSamplePoint>,8> sends{};
    std::vector<PluginEnvelope> plugins{};
};
inline std::vector<PreparedTrackAutomation> compile_track_automation(const Project& p,std::span<const Id> tracks){
    const Timeline time(p.time,p.sample_rate);
    std::vector<PreparedTrackAutomation> result(tracks.size());
    for(std::size_t i=0;i<tracks.size();++i){
        const auto track=std::ranges::find(p.tracks,tracks[i],&Track::id);
        if(track==p.tracks.end())continue;
        auto& prepared=result[i];
        for(const auto& lane:track->automation)if(lane.read&&!lane.points.empty()){
            std::vector<AutomationSamplePoint>* destination{};
            switch(lane.target.kind){
            case TrackAutomationTarget::volume:destination=&prepared.volume;break;
            case TrackAutomationTarget::pan:destination=&prepared.pan;break;
            case TrackAutomationTarget::send:{
                const auto send=std::ranges::find(track->sends,lane.target.instance,&Track::Send::bus);
                if(send==track->sends.end())continue;
                destination=&prepared.sends[static_cast<std::size_t>(send-track->sends.begin())];break;
            }
            case TrackAutomationTarget::plugin:
                if(std::ranges::find(track->inserts,lane.target.instance,&NativeInsert::id)==track->inserts.end())continue;
                destination=&prepared.plugins.emplace_back(PluginEnvelope{lane.target,lane.steps,{}}).points;break;
            }
            if(!destination)continue;
            auto& out=*destination;
            for(const auto& point:lane.points){
                const auto sample=time.to_samples(point.tick);
                if(!out.empty()&&out.back().sample==sample)out.back()={sample,point.value,point.bend,point.control_x};
                else out.push_back({sample,point.value,point.bend,point.control_x});
            }
        }
        // Project clip order is the deterministic tie breaker for equal starts.
        // A later-starting unmuted clip takes precedence for its own parameter only.
        for(const auto& clip:p.clips){
            if(clip.track!=track->id||clip.muted||clip.automation.empty())continue;
            const auto begin=clip_start(clip,time),end=clip_end(clip,time);
            if(begin>=end)continue;
            for(const auto& lane:clip.automation){
                if(!lane.read||(lane.points.empty()&&lane.clip_regions.empty())||lane.target.kind!=TrackAutomationTarget::plugin||
                   std::ranges::find(track->inserts,lane.target.instance,&NativeInsert::id)==track->inserts.end())continue;
                auto it=std::ranges::find(prepared.plugins,lane.target,&PluginEnvelope::target);
                if(it==prepared.plugins.end()){
                    prepared.plugins.push_back({lane.target,lane.steps,{}});
                    it=std::prev(prepared.plugins.end());
                }
                const auto map=[&](Tick coordinate){
                    Sample s{};
                    if(clip.midi){
                        const auto t=clip.midi->start+coordinate-clip.midi->source_offset;
                        if(t<0){
                            const auto raw=static_cast<long double>(t)*60*p.sample_rate/(p.time.tempos.front().bpm*ppq);
                            s=static_cast<Sample>(std::llround(std::max(-static_cast<long double>(max_sample),raw)));
                        }else{
                            try{s=time.to_samples(std::min(t,max_tick));}
                            catch(const std::out_of_range&){s=max_sample;}
                        }
                    }else{
                        const auto raw=static_cast<long double>(clip.start)+
                            static_cast<long double>(coordinate-clip.source_offset)*audio_time_ratio(clip)-
                            (clip.stretch?audio_output_offset(clip):0);
                        s=static_cast<Sample>(std::llround(std::clamp(raw,-static_cast<long double>(max_sample),
                                                                       static_cast<long double>(max_sample))));
                    }
                    return s;
                };
                const auto append=[&](Sample first,Sample last,const auto& points){
                    if(first>=last||points.empty())return;
                    auto& region=it->clips.emplace_back(ScopedAutomationCurve{first,last,{}});
                    for(const auto& point:points){
                        const auto s=map(point.tick);
                        if(!region.points.empty()&&region.points.back().sample==s)
                            region.points.back()={s,point.value,point.bend,point.control_x};
                        else region.points.push_back({s,point.value,point.bend,point.control_x});
                    }
                };
                if(lane.clip_regions.empty())append(begin,end,lane.points);
                else for(const auto& region:lane.clip_regions)if(region.read)
                    append(std::max(begin,map(region.begin)),std::min(end,map(region.end)),region.points);
            }
        }
        for(auto& plugin:prepared.plugins){
            struct Edge {Sample position;std::size_t curve;bool starts;};
            std::vector<Edge> edges;edges.reserve(2*plugin.clips.size());
            for(std::size_t j=0;j<plugin.clips.size();++j){
                const auto& c=plugin.clips[j];
                edges.push_back({c.begin,j,true});edges.push_back({c.end,j,false});
            }
            std::ranges::sort(edges,{},&Edge::position);
            std::set<std::pair<Sample,std::size_t>> active;
            std::size_t j=0;
            while(j<edges.size()){
                const auto position=edges[j].position;
                do{
                    const auto& e=edges[j++];
                    const auto order=std::pair{plugin.clips[e.curve].begin,e.curve};
                    if(e.starts)active.insert(order);else active.erase(order);
                }while(j<edges.size()&&edges[j].position==position);
                if(j==edges.size()||active.empty())continue;
                const auto next=edges[j].position;
                const auto curve=active.rbegin()->second;
                if(!plugin.intervals.empty()&&plugin.intervals.back().end==position&&plugin.intervals.back().curve==curve)
                    plugin.intervals.back().end=next;
                else plugin.intervals.push_back({position,next,curve});
            }
        }
    }
    return result;
}
}
