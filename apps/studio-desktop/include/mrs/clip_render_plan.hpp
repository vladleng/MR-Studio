#pragma once
#include <mrs/core.hpp>
#include <mrs/arrangement.hpp>
#include <cmath>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace mrs::desktop {

// Control-thread snapshot of a clip-level render. No track processing or
// media IO is performed here. The renderer must use exactly these clips.
struct ClipRenderSelection {
    Id project;
    Id track;
    std::uint32_t sample_rate{};
    Sample begin{}, end{};
    std::vector<Clip> clips;
    bool operator==(const ClipRenderSelection&) const = default;
};

inline ClipRenderSelection plan_clip_render(const Project& project, const std::vector<Id>& ids) {
    if(ids.empty()) throw std::invalid_argument("Select audio clips to render");
    ClipRenderSelection result;
    result.project=project.id;
    result.sample_rate=project.sample_rate;
    result.begin=max_sample;
    std::set<std::string> selected;
    for(const auto& id:ids) {
        if(!selected.insert(id.value).second) throw std::invalid_argument("Duplicate render selection");
        const auto at=std::find_if(project.clips.begin(),project.clips.end(),
            [&](const Clip& clip){return clip.id==id;});
        if(at==project.clips.end()||at->midi)
            throw std::invalid_argument("Select existing audio clips");
        if(result.clips.empty()) result.track=at->track;
        if(at->track!=result.track) throw std::invalid_argument("Render clips on one track at a time");
        if(at->start<0||at->start>max_sample||at->length<=0||at->length>max_sample-at->start)
            throw std::invalid_argument("Invalid clip render range");
        if(std::any_of(project.ara_bindings.begin(),project.ara_bindings.end(),
            [&](const AraBinding& binding){return binding.source==at->source;}))
            throw std::invalid_argument("Render or remove ARA Event FX first");
        result.begin=std::min(result.begin,at->start);
        result.end=std::max(result.end,at->start+at->length);
        result.clips.push_back(*at);
    }
    const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),
        [&](const Track& item){return item.id==result.track;});
    if(track==project.tracks.end()||track->kind!=TrackKind::audio||project.freeze_for(result.track))
        throw std::invalid_argument("Select clips on an unfrozen audio track");
    // A single replacement covers the entire half-open range, including gaps.
    // Avoid changing unselected overlapping material (including gap material).
    for(const auto& clip:project.clips) {
        if(clip.track==result.track&&!selected.contains(clip.id.value)&&
            clip.start<result.end&&clip.start+clip.length>result.begin)
            throw std::invalid_argument("Unselected clip overlaps the render range");
    }
    std::stable_sort(result.clips.begin(),result.clips.end(),[](const Clip& a,const Clip& b){
        return a.start<b.start||(a.start==b.start&&a.id.value<b.id.value);
    });
    return result;
}

// Publish a completed, verified media asset as a single model transaction.
// The owner must first verify the render's source revisions, PCM format and
// duration, then retain the media for Undo/Redo and the saved project.
class CommitClipRender final : public ICommand {
public:
    CommitClipRender(ClipRenderSelection selection, Id rendered, std::string source)
        : selection_(std::move(selection)), rendered_(std::move(rendered)), source_(std::move(source)) {}
    std::string_view name() const override { return "Render in Place"; }
    void apply(Project& project) const override {
        std::vector<Id> ids;
        ids.reserve(selection_.clips.size());
        for(const auto& clip:selection_.clips) ids.push_back(clip.id);
        if(plan_clip_render(project,ids)!=selection_)
            throw std::invalid_argument("Clip selection changed; render again");
        if(source_.empty()||rendered_.value.empty()||
            std::any_of(project.clips.begin(),project.clips.end(),[&](const Clip& clip){
                return clip.id==rendered_||clip.source==source_;
            })||std::any_of(project.ara_bindings.begin(),project.ara_bindings.end(),
                [&](const AraBinding& binding){return binding.source==source_;}))
            throw std::invalid_argument("Render requires a new clip and media asset");
        const auto& first=selection_.clips.front();
        Clip replacement{rendered_,selection_.track,first.name+" Rendered",
            selection_.begin,selection_.end-selection_.begin,0,source_};
        replacement.color=first.color;
        // Render in Place intentionally excludes track inserts. Preserve the
        // source clip envelopes, mapped into the new neutral PCM time domain.
        for(const auto& clip:selection_.clips){
            const auto mapped=[&](Tick coordinate){
                const auto raw=static_cast<long double>(clip.start-selection_.begin)+
                    static_cast<long double>(coordinate-clip.source_offset)*audio_time_ratio(clip)-
                    (clip.stretch?audio_output_offset(clip):0);
                return static_cast<Tick>(std::llround(std::clamp(raw,-static_cast<long double>(max_sample),static_cast<long double>(max_sample))));
            };
            for(const auto& lane:clip.automation){
                auto at=std::ranges::find(replacement.automation,lane.target,&TrackAutomationLane::target);
                if(at==replacement.automation.end()){
                    auto fresh=lane;fresh.points.clear();fresh.clip_regions.clear();fresh.read=false;
                    replacement.automation.push_back(std::move(fresh));at=std::prev(replacement.automation.end());
                }
                at->read|=lane.read&&!clip.muted;
                const auto append=[&](Tick begin,Tick end,bool read,const std::vector<TrackAutomationPoint>& points){
                    begin=std::max(begin,clip.start-selection_.begin);
                    end=std::min(end,clip.start-selection_.begin+clip.length);
                    if(begin>=end||points.empty())return;
                    ClipAutomationRegion region{begin,end,read&&lane.read&&!clip.muted,{}};
                    for(auto point:points){
                        point.tick=mapped(point.tick);
                        if(!region.points.empty()&&region.points.back().tick==point.tick)region.points.back()=point;
                        else region.points.push_back(point);
                    }
                    at->clip_regions.push_back(std::move(region));
                };
                if(lane.clip_regions.empty())append(clip.start-selection_.begin,clip.start-selection_.begin+clip.length,true,lane.points);
                else for(const auto& region:lane.clip_regions)append(mapped(region.begin),mapped(region.end),region.read,region.points);
            }
        }
        replacement.muted=std::all_of(selection_.clips.begin(),selection_.clips.end(),
            [](const Clip& clip){return clip.muted;});
        // New clip defaults are neutral. Fades and stretch are already
        // reflected in the rendered PCM; retain mute only when every source was muted.
        auto next=project.clips;
        std::erase_if(next,[&](const Clip& clip){
            return std::any_of(ids.begin(),ids.end(),[&](const Id& id){return clip.id==id;});
        });
        next.push_back(std::move(replacement));
        project.clips=std::move(next);
    }
private:
    ClipRenderSelection selection_;
    Id rendered_;
    std::string source_;
};
} // namespace mrs::desktop
