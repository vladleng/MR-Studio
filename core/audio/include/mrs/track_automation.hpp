#pragma once
#include <mrs/core.hpp>
#include <algorithm>
#include <span>

namespace mrs::audio {
struct AutomationSamplePoint { Sample sample{}; float value{}; float bend{}; float control_x{}; };
struct PreparedTrackAutomation { std::vector<AutomationSamplePoint> volume, pan; };
inline std::vector<PreparedTrackAutomation> compile_track_automation(const Project& p,std::span<const Id> tracks){
    const Timeline time(p.time,p.sample_rate);
    std::vector<PreparedTrackAutomation> result(tracks.size());
    for(std::size_t i=0;i<tracks.size();++i){
        const auto track=std::ranges::find(p.tracks,tracks[i],&Track::id);
        if(track==p.tracks.end())continue;
        for(const auto& lane:track->automation)if(lane.read){
            auto& out=lane.target==TrackAutomationTarget::volume?result[i].volume:result[i].pan;
            for(const auto& point:lane.points){
                const auto sample=time.to_samples(point.tick);
                if(!out.empty()&&out.back().sample==sample)out.back()={sample,point.value,point.bend,point.control_x};
                else out.push_back({sample,point.value,point.bend,point.control_x});
            }
        }
    }
    return result;
}
// Created on the stack once per processing chunk. No callback allocation.
class AutomationCursor {
    std::span<const AutomationSamplePoint> points_;
    std::size_t next_{};
    TrackAutomationTarget target_{TrackAutomationTarget::volume};
public:
    AutomationCursor()=default;
    AutomationCursor(std::span<const AutomationSamplePoint> points,Sample start,TrackAutomationTarget target=TrackAutomationTarget::volume) noexcept:points_(points),target_(target){
        if(points.empty())return;
        next_=static_cast<std::size_t>(std::upper_bound(points.begin(),points.end(),start,[](Sample s,const auto& p){return s<p.sample;})-points.begin());
    }
    bool active()const noexcept{return !points_.empty();}
    float value(Sample s) noexcept {
        while(next_<points_.size()&&points_[next_].sample<=s)++next_;
        if(!next_)return points_.front().value;
        const auto& a=points_[next_-1];if(next_==points_.size())return a.value;
        const auto& b=points_[next_];
        const auto t=double(s-a.sample)/double(b.sample-a.sample);
        return a.bend==0&&!a.control_x?a.value+(b.value-a.value)*static_cast<float>(t):static_cast<float>(track_automation_curve(target_,a.value,b.value,a.bend,t,a.control_x));
    }
};
}
