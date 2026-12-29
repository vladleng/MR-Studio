#pragma once
#include <mrs/core.hpp>
#include <algorithm>
#include <span>

namespace mrs::audio {
struct AutomationSamplePoint { Sample sample{}; float value{}; float bend{}; float control_x{}; };
struct ScopedAutomationCurve {
    Sample begin{},end{};
    std::vector<AutomationSamplePoint> points;
};
struct ScopedAutomationInterval {
    Sample begin{},end{};
    std::size_t curve{};
};
struct PluginEnvelope {
    AutomationKey target;
    std::uint32_t steps{};
    std::vector<AutomationSamplePoint> points;
    // Curves retain their source shape; intervals are a prepared, disjoint priority map.
    std::vector<ScopedAutomationCurve> clips{};
    std::vector<ScopedAutomationInterval> intervals{};
    auto first_interval(Sample start) const noexcept {
        return std::upper_bound(intervals.begin(),intervals.end(),start,
            [](Sample s,const auto& interval){return s<interval.end;});
    }
    bool active(Sample start,Sample end) const noexcept {
        if(!points.empty())return true;
        const auto at=first_interval(start);
        return at!=intervals.end()&&at->begin<end;
    }
    std::span<const AutomationSamplePoint> at(Sample sample) const noexcept {
        const auto i=first_interval(sample);
        if(i!=intervals.end()&&i->begin<=sample)return clips[i->curve].points;
        return points;
    }
};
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
    float value(Sample s,bool stepped=false) noexcept {
        while(next_<points_.size()&&points_[next_].sample<=s)++next_;
        if(!next_)return points_.front().value;
        const auto& a=points_[next_-1];if(stepped||next_==points_.size())return a.value;
        const auto& b=points_[next_];
        const auto t=double(s-a.sample)/double(b.sample-a.sample);
        return a.bend==0&&!a.control_x?a.value+(b.value-a.value)*static_cast<float>(t):static_cast<float>(track_automation_curve(target_,a.value,b.value,a.bend,t,a.control_x));
    }
};
}
