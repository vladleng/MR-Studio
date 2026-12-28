#pragma once
#include <mrs/automation.hpp>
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
    }
    return result;
}
}
