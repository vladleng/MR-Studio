#pragma once
#include <mrs/automation_write.hpp>
#include <set>
#include <algorithm>
#include <tuple>
#include <ranges>
namespace mrs::desktop {
// Clip automation is stored on the track, in project ticks. Work on an
// immutable pre-edit project so an overlapping move or group cannot read
// points already shifted by a preceding clip.
namespace clip_automation {
inline void boundary(TrackAutomationLane& lane,Tick t){
    if(lane.points.empty())return;
    auto right=std::ranges::lower_bound(lane.points,t,{},&TrackAutomationPoint::tick);
    if(right!=lane.points.end()&&right->tick==t)return;
    const auto value=envelope_value(lane,t,lane.points.front().value);
    TrackAutomationPoint point{t,value};
    if(!lane.steps&&right!=lane.points.begin()&&right!=lane.points.end()){
        const auto a=*std::prev(right),b=*right;
        AutomationWriteEntry::split_shape(*std::prev(right),a,b,t,lane.target.kind,false);
        AutomationWriteEntry::split_shape(point,a,b,t,lane.target.kind,true);
    }
    lane.points.insert(right,point);
}
inline std::vector<TrackAutomationPoint> slice(TrackAutomationLane lane,Tick first,Tick last){
    if(first>last||lane.points.empty()||last<lane.points.front().tick||first>lane.points.back().tick)return {};
    boundary(lane,first);boundary(lane,last);
    std::erase_if(lane.points,[&](const auto& point){return point.tick<first||point.tick>last;});
    if(!lane.points.empty()){lane.points.back().bend=0;lane.points.back().control_x=0;}
    return lane.points;
}
inline void replace(TrackAutomationLane& lane,Tick first,Tick last,std::span<const TrackAutomationPoint> replacement){
    if(first>last)return;
    // Keep interpolation outside the edited region intact; the two one-tick
    // anchors confine any discontinuity to the region boundary.
    if(first>0)boundary(lane,first-1);
    if(last<max_tick)boundary(lane,last+1);
    std::erase_if(lane.points,[&](const auto& point){return point.tick>=first&&point.tick<=last;});
    if(first>0){const auto previous=std::ranges::find(lane.points,first-1,&TrackAutomationPoint::tick);if(previous!=lane.points.end()){
        previous->bend=0;previous->control_x=lane.target.kind==TrackAutomationTarget::volume||lane.target.kind==TrackAutomationTarget::send?.5f:0.f;}}
    lane.points.insert(lane.points.end(),replacement.begin(),replacement.end());std::ranges::sort(lane.points,{},&TrackAutomationPoint::tick);
}
inline bool compatible(const Track& target,const AutomationKey& key){
    if(target.kind==TrackKind::midi)return false;
    if(key.kind==TrackAutomationTarget::send)return std::ranges::find(target.sends,key.instance,&Track::Send::bus)!=target.sends.end();
    if(key.kind==TrackAutomationTarget::plugin)return std::ranges::find(target.inserts,key.instance,&NativeInsert::id)!=target.inserts.end();
    return true;
}
struct Transfer {
    Id source,target;Sample sourceBegin{},sourceEnd{},targetBegin{},targetEnd{};Tick first{},last{},toFirst{},toLast{};bool midi{};
};
inline Transfer span(const Clip& from,const Clip& to,const Timeline& time){
    const auto begin=clip_start(from,time),end=clip_end(from,time),dest=clip_start(to,time),destEnd=clip_end(to,time);
    const auto first=from.midi?from.midi->start:time.to_ticks(begin),finish=from.midi?from.midi->start+from.midi->length:time.to_ticks(end);
    const auto toFirst=to.midi?to.midi->start:time.to_ticks(dest),toEnd=to.midi?to.midi->start+to.midi->length:time.to_ticks(destEnd);
    return {from.track,to.track,begin,end,dest,destEnd,first,std::max(first,finish-1),toFirst,std::max(toFirst,toEnd-1),from.midi.has_value()};
}
inline void apply(Project& p,const Project& before,std::vector<Transfer> transfers,const std::set<std::string>& movedIds={}){
    const Timeline time(before.time,before.sample_rate);
    // Adjacent and overlapping group members with the same displacement
    // share one envelope segment, avoiding artificial seams.
    std::ranges::sort(transfers,{},[](const auto& t){return std::tuple{t.source.value,t.target.value,t.midi,t.midi?t.toFirst-t.first:t.targetBegin-t.sourceBegin,t.first};});
    std::vector<Transfer> combined;
    for(const auto& item:transfers){
        if(!combined.empty()){
            auto& prev=combined.back();const bool same=prev.source==item.source&&prev.target==item.target&&prev.midi==item.midi&&
                (item.midi?prev.toFirst-prev.first==item.toFirst-item.first:prev.targetBegin-prev.sourceBegin==item.targetBegin-item.sourceBegin);
            if(same&&item.first<=prev.last+1){prev.last=std::max(prev.last,item.last);prev.toLast=std::max(prev.toLast,item.toLast);prev.sourceEnd=std::max(prev.sourceEnd,item.sourceEnd);prev.targetEnd=std::max(prev.targetEnd,item.targetEnd);continue;}
        }combined.push_back(item);
    }
    struct Job {Transfer range;TrackAutomationLane lane;std::vector<TrackAutomationPoint> points;bool erase{};};std::vector<Job> jobs;
    for(const auto& item:combined){
        if(item.source==item.target&&item.first==item.toFirst&&item.last==item.toLast)continue;
        const auto source=std::ranges::find(before.tracks,item.source,&Track::id),target=std::ranges::find(before.tracks,item.target,&Track::id);
        if(source==before.tracks.end()||target==before.tracks.end())continue;
        const bool shared=std::ranges::any_of(before.clips,[&](const auto& c){return c.track==item.source&&!movedIds.contains(c.id.value)&&clip_start(c,time)<item.sourceEnd&&clip_end(c,time)>item.sourceBegin;});
        for(const auto& lane:source->automation){
            if(!compatible(*target,lane.target))continue;
            const auto existing=std::ranges::find(target->automation,lane.target,&TrackAutomationLane::target);
            if(existing!=target->automation.end()&&existing->steps!=lane.steps)continue;
            auto segment=slice(lane,item.first,item.last);if(segment.empty())continue;
            std::vector<TrackAutomationPoint> shifted;
            for(auto point:segment){
                if(point.tick==item.first)point.tick=item.toFirst;
                else if(point.tick==item.last)point.tick=item.toLast;
                else if(item.midi)point.tick+=item.toFirst-item.first;
                else point.tick=time.to_ticks(std::clamp(item.targetBegin+time.to_samples(point.tick)-item.sourceBegin,item.targetBegin,item.targetEnd-1));
                point.tick=std::clamp(point.tick,item.toFirst,item.toLast);
                if(!shifted.empty()&&shifted.back().tick==point.tick)shifted.back()=point;else shifted.push_back(point);
            }
            jobs.push_back({item,lane,std::move(shifted),!movedIds.empty()&&!shared});
        }
    }
    // Clear source regions first, then paste all immutable source slices.
    // Overlapping unselected clips share the original track lane; leave those
    // source ranges in place rather than destroying their automation.
    for(const auto& job:jobs)if(job.erase){
        auto t=std::ranges::find(p.tracks,job.range.source,&Track::id);if(t==p.tracks.end())continue;
        auto lane=std::ranges::find(t->automation,job.lane.target,&TrackAutomationLane::target);if(lane!=t->automation.end())replace(*lane,job.range.first,job.range.last,{});
    }
    for(const auto& job:jobs){
        auto t=std::ranges::find(p.tracks,job.range.target,&Track::id);if(t==p.tracks.end())continue;
        auto lane=std::ranges::find(t->automation,job.lane.target,&TrackAutomationLane::target);
        if(lane==t->automation.end()){auto added=job.lane;added.points.clear();t->automation.push_back(std::move(added));lane=std::prev(t->automation.end());}
        replace(*lane,job.range.toFirst,job.range.toLast,job.points);
    }
}
inline void fromClips(Project& p,const Project& before,std::span<const Id> sources,std::span<const Id> targets,bool move){
    const Timeline time(before.time,before.sample_rate);std::vector<Transfer> transfers;std::set<std::string> moved;
    for(std::size_t n=0;n<sources.size()&&n<targets.size();++n){
        const auto a=std::ranges::find(before.clips,sources[n],&Clip::id);const auto b=std::ranges::find(p.clips,targets[n],&Clip::id);
        if(a==before.clips.end()||b==p.clips.end())continue;
        transfers.push_back(span(*a,*b,time));if(move)moved.insert(sources[n].value);
    }
    apply(p,before,std::move(transfers),moved);
}
inline bool scoped_changed(const Project& a,const Project& b){
    const auto scoped=[](const Clip& c){return !c.automation.empty();};
    const auto same=[](const Clip& l,const Clip& r){
        if(std::tie(l.id,l.track,l.start,l.length,l.source_offset,l.stretch,l.muted,l.automation)!=
           std::tie(r.id,r.track,r.start,r.length,r.source_offset,r.stretch,r.muted,r.automation))return false;
        if(l.midi.has_value()!=r.midi.has_value())return false;
        return !l.midi||std::tie(l.midi->start,l.midi->length,l.midi->source_offset)==
                        std::tie(r.midi->start,r.midi->length,r.midi->source_offset);
    };
    return !std::ranges::equal(a.clips|std::views::filter(scoped),b.clips|std::views::filter(scoped),same);
}
inline bool changed(const Project& a,const Project& b){
    if(!std::ranges::equal(a.tracks,b.tracks,[](const auto& l,const auto& r){return l.id==r.id;}))return false;
    return scoped_changed(a,b)||!std::ranges::equal(a.tracks,b.tracks,[](const auto& l,const auto& r){return l.automation==r.automation;});
}
inline bool clips_and_envelopes_only(Project a,const Project& b){
    if(!changed(a,b)||a.clips==b.clips)return false;
    a.clips=b.clips;
    for(std::size_t n=0;n<a.tracks.size();++n)a.tracks[n].automation=b.tracks[n].automation;
    return a==b;
}
}
}
