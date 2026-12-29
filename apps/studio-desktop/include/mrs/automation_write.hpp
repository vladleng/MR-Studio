#pragma once
#include <mrs/core.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace mrs::desktop {
// Record arming is deliberately session-local: reopening a project must never
// overwrite envelopes merely by pressing Play. The resulting Read state and
// curves are ordinary project data, with the existing serialization/Undo.
enum class AutomationMode { off, read, touch, latch, write };
inline bool writing_mode(AutomationMode mode) noexcept {return mode>=AutomationMode::touch;}

inline const ClipAutomationRegion* clip_region_at(const TrackAutomationLane& lane,Tick t,bool include_off=false) noexcept {
    const ClipAutomationRegion* selected=nullptr;
    for(const auto& region:lane.clip_regions)
        if((region.read||include_off)&&region.begin<=t&&t<region.end&&
           (!selected||region.begin>=selected->begin))selected=&region;
    return selected;
}
inline float envelope_value(const TrackAutomationLane& lane,Tick t,float fallback) noexcept {
    const auto* region=lane.clip_regions.empty()?nullptr:clip_region_at(lane,t);
    if(!lane.clip_regions.empty()&&!region)return fallback;
    const auto& points=region?region->points:lane.points;
    if(points.empty())return fallback;
    const auto at=std::upper_bound(points.begin(),points.end(),t,[](Tick tick,const auto& p){return tick<p.tick;});
    if(at==points.begin())return at->value;
    const auto& left=*std::prev(at);if(at==points.end()||lane.steps)return left.value;
    return static_cast<float>(track_automation_curve(lane.target.kind,left.value,at->value,left.bend,
        double(t-left.tick)/double(at->tick-left.tick),left.control_x));
}
// One lane's control-thread take. The existing model is unchanged until the
// transport stops; each continuous punch replaces only its recorded range.
struct AutomationWriteEntry {
    Id track;
    std::optional<Id> clip{};
    Tick coordinate_limit{max_tick};
    AutomationKey target;
    AutomationMode mode{AutomationMode::touch};
    TrackAutomationLane lane;
    std::vector<TrackAutomationPoint> segment;
    std::optional<float> active;
    Tick tail{};
    bool changed{},started{},native_gesture{};
    std::uint64_t plugin_touch{};
    float base{};
    bool matches(const Id& id,const AutomationKey& key)const noexcept{return track==id&&target==key;}

    static void put(std::vector<TrackAutomationPoint>& points,TrackAutomationPoint p){
        if(!points.empty()&&points.back().tick==p.tick)points.back()=p;
        else points.push_back(p);
    }
    // A punch boundary divides the pre-existing curve. Re-express the
    // left/right quadratic with de Casteljau so the untouched portions retain
    // their original shape (including the nonlinear fader scale).
    static void split_shape(TrackAutomationPoint& out,const TrackAutomationPoint& a,
                            const TrackAutomationPoint& b,Tick tick,TrackAutomationTarget target,bool right) noexcept {
        out.bend=0;out.control_x=0;
        if(tick<=a.tick||tick>=b.tick){if(tick==a.tick){out.bend=a.bend;out.control_x=a.control_x;}return;}
        const double t=double(tick-a.tick)/double(b.tick-a.tick);
        if(a.control_x==0){const double fraction=right?1-t:t;out.bend=static_cast<float>(a.bend*fraction*fraction);return;}
        const double x=a.control_x;
        const double y0=automation_fraction(target,a.value),y2=automation_fraction(target,b.value);
        const double chord=std::lerp(y0,y2,x),y1=std::clamp(chord+a.bend,0.,1.);
        const auto u=t/(x+std::sqrt(x*x*(1-t)+(1-x)*(1-x)*t));
        const double x01=x*u,x12=x+(1-x)*u;
        const double y01=std::lerp(y0,y1,u),y12=std::lerp(y1,y2,u),y=std::lerp(y01,y12,u);
        const double control=std::clamp(right?(x12-t)/(1-t):x01/t,.000001,.999999);
        const double depth=(right?y12:y01)-std::lerp(right?y:y0,right?y2:y,control);
        out.control_x=static_cast<float>(control);out.bend=static_cast<float>(std::clamp(depth,-1.,1.));
    }
    TrackAutomationLane projected() const {
        if(segment.empty())return lane;
        auto out=lane;const auto first=segment.front().tick;
        if(clip&&!lane.clip_regions.empty()){
            const auto last=std::min(coordinate_limit,tail+1);
            if(last<=first)return out;
            out.clip_regions.clear();
            for(auto region:lane.clip_regions){
                if(region.end<=first||region.begin>=last){out.clip_regions.push_back(std::move(region));continue;}
                if(region.begin<first){auto left=region;left.end=first;out.clip_regions.push_back(std::move(left));}
                if(region.end>last){region.begin=last;out.clip_regions.push_back(std::move(region));}
            }
            auto points=segment;if(tail>points.back().tick)put(points,{tail,points.back().value});
            out.clip_regions.push_back({first,last,true,std::move(points)});out.points.clear();out.read=true;
            return out;
        }
        std::vector<TrackAutomationPoint> points;points.reserve(lane.points.size()+segment.size()+3);
        for(const auto& p:lane.points)if(p.tick<first)points.push_back(p);
        if(first>0&&(!points.empty()||!lane.points.empty())){
            const auto before=first-1;
            if(points.empty()||points.back().tick<before){
                const auto next=std::upper_bound(lane.points.begin(),lane.points.end(),before,[](Tick t,const auto& p){return t<p.tick;});
                if(!lane.steps&&!points.empty()&&next!=lane.points.end()&&next!=lane.points.begin())
                    split_shape(points.back(),*std::prev(next),*next,before,lane.target.kind,false);
                put(points,{before,envelope_value(lane,before,base)});
            }
            // Keep the new discontinuity local to one tick.
            if(!points.empty()&&points.back().tick==before){points.back().bend=0;points.back().control_x=0;}
        }else if(first>0)put(points,{first-1,base});
        for(const auto& p:segment)put(points,p);
        if(tail>points.back().tick)put(points,{tail,segment.back().value});
        if(tail<coordinate_limit){
            TrackAutomationPoint restore{tail+1,envelope_value(lane,tail+1,base)};
            const auto next=std::upper_bound(lane.points.begin(),lane.points.end(),restore.tick,[](Tick t,const auto& p){return t<p.tick;});
            if(!lane.steps&&next!=lane.points.begin()&&next!=lane.points.end())split_shape(restore,*std::prev(next),*next,restore.tick,lane.target.kind,true);
            put(points,restore);
        }
        for(const auto& p:lane.points)if(p.tick>tail+1)put(points,p);
        out.points=std::move(points);out.read=true;
        return out;
    }
    void close_segment(){
        if(segment.empty())return;
        auto projectedLane=projected();
        if(projectedLane.points.size()>8192||projectedLane.clip_regions.size()>8192)throw std::runtime_error("Automation take exceeds 8192 points; stop and continue with a shorter pass");
        lane=std::move(projectedLane);segment.clear();changed=true;
    }
    void write_at(Tick t,float v){
        if(!segment.empty()&&t<tail)close_segment(); // loop / discontinuity, never draw a bridge
        if(segment.empty()){segment.push_back({t,v});tail=t;active=v;return;}
        if(v!=segment.back().value){
            if(tail>segment.back().tick&&tail<t)put(segment,{tail,segment.back().value});
            put(segment,{t,v});
            // Bound control-thread storage as well. A long smooth gesture can be
            // extended without retaining identical values at every GUI poll.
            if(segment.size()>4096){
                std::vector<TrackAutomationPoint> reduced;reduced.reserve(2050);
                for(std::size_t i=0;i<segment.size();i+=2)reduced.push_back(segment[i]);
                if(reduced.back().tick!=segment.back().tick)reduced.push_back(segment.back());
                if(!lane.steps)segment=std::move(reduced);
                else throw std::runtime_error("Discrete automation take exceeds 4096 changes; stop and continue with a shorter pass");
            }
        }
        tail=t;active=v;
    }
    void release(Tick t){if(active){write_at(t,*active);close_segment();active.reset();}}
};
}
