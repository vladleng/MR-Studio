#pragma once
#include <mrs/arrangement.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <iomanip>
#include <sstream>
#include <mrs/persistence.hpp>
#include <stdexcept>

namespace mrs::desktop::tempo_edit {
// Curves interpolate in ticks. Re-anchor them where either time map changes slope.
inline void split_curves(MidiClip& m,const std::vector<Tick>& boundaries){
    if(boundaries.empty())return;
    std::map<std::pair<int,int>,std::vector<std::size_t>> lanes;
    for(std::size_t i=0;i<m.events.size();++i){
        const auto& e=m.events[i];
        if(e.kind==2&&continuous_cc(e.data1))lanes[{e.channel,e.data1}].push_back(i);
    }
    const auto origin=m.start-m.source_offset;
    for(auto& [key,indices]:lanes){
        std::stable_sort(indices.begin(),indices.end(),[&](auto a,auto b){return m.events[a].start<m.events[b].start;});
        for(std::size_t i=1;i<indices.size();++i){
            auto index=indices[i-1];
            const auto a=m.events[index],b=m.events[indices[i]];
            if(a.start==b.start||(!a.bend&&a.data2==b.data2))continue;
            const auto fraction=[&](Tick t){return double(t-a.start)/(b.start-a.start);};
            const auto bend=[&](Tick end){
                const auto width=fraction(end)-fraction(m.events[index].start);
                m.events[index].bend=static_cast<int>(std::lround(a.bend*width*width));
            };
            auto at=std::upper_bound(boundaries.begin(),boundaries.end(),origin+a.start);
            for(;at!=boundaries.end()&&*at<origin+b.start;++at){
                if(m.events.size()>=8192)throw std::invalid_argument("Tempo exceeds MIDI automation capacity");
                const auto t=*at-origin;
                bend(t);
                auto point=a;point.start=t;point.id=new_id();
                point.data2=static_cast<int>(std::lround(cc_curve(a.data2,b.data2,a.bend,fraction(t))));
                index=m.events.size();
                m.events.push_back(std::move(point));
            }
            bend(b.start);
        }
    }
}

inline void preserve(Project& p,const Timeline& old,const Timeline& next,const TimeMap& before) {
    std::vector<Tick> boundaries;
    for(const auto& point:before.tempos)if(point.tick)boundaries.push_back(point.tick);
    for(const auto& point:p.time.tempos)if(point.tick)boundaries.push_back(old.to_ticks(next.to_samples(point.tick)));
    std::sort(boundaries.begin(),boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    // All endpoints share the same rounding rule, including hidden source events.
    const auto tick=[&](Tick t) { return next.to_ticks(old.to_samples(t)); };
    for(auto& marker:p.markers)marker.tick=tick(marker.tick);
    for(auto& track:p.tracks)for(auto& lane:track.automation)for(auto& point:lane.points)point.tick=tick(point.tick);
    const auto ranges=[&](auto& lane){
        for(auto& item:lane){item.start=tick(item.start);item.end=tick(item.end);}
    };
    ranges(p.chords);
    ranges(p.sections);
    const auto retime=[&](MidiClip& m){
        split_curves(m,boundaries);
        const auto origin=m.start-m.source_offset;
        const auto absolute=[&](Tick t){
            return t<0?static_cast<Tick>(std::llround(t*p.time.tempos.front().bpm/before.tempos.front().bpm)):tick(t);
        };
        const auto zero=absolute(origin);
        const auto local=[&](Tick t){return absolute(origin+t)-zero;};
        const auto notes=[&](auto& lane){
            for(auto& event:lane){
                const auto end=local(event.start+event.length);
                event.start=local(event.start);
                event.length=std::max<Tick>(1,end-event.start);
            }
        };
        notes(m.notes);
        if(m.bass_degree_source)notes(*m.bass_degree_source);
        notes(m.articulations);
        for(auto& event:m.events)event.start=local(event.start);
        for(auto& chord:m.source_chords){chord.start=local(chord.start);chord.end=local(chord.end);}
        const auto end=tick(m.start+m.length);
        m.start=tick(m.start);
        m.length=std::max<Tick>(1,end-m.start);
        m.source_offset=m.start-zero;
    };
    for(auto& clip:p.clips)if(clip.midi)retime(*clip.midi);
    for(auto& freeze:p.instrument_freezes)
        for(auto& clip:freeze.originals)if(clip.midi)retime(*clip.midi);
}

// Piecewise-linear mapping in samples. Do not quantize audio to MIDI ticks.
struct Segment { Sample from,to; double ratio; };
inline std::vector<Segment> segments(const TimeMap& before,const TimeMap& after,
                                     const Timeline& old,const Timeline& next){
    std::vector<Segment> result;
    std::size_t i=0,j=0;
    for(;;){
        const auto tick=std::max(before.tempos[i].tick,after.tempos[j].tick);
        const auto ratio=before.tempos[i].bpm/after.tempos[j].bpm;
        if(result.empty()||result.back().ratio!=ratio)
            result.push_back({old.to_samples(tick),next.to_samples(tick),ratio});
        const auto a=i+1<before.tempos.size()?before.tempos[i+1].tick:max_tick+1;
        const auto b=j+1<after.tempos.size()?after.tempos[j+1].tick:max_tick+1;
        if(std::min(a,b)>max_tick)break;
        if(a<=b)++i;
        if(b<=a)++j;
    }
    return result;
}
inline void follow(Project& p,const std::vector<Segment>& map){
    const auto segment=[&](Sample position){
        return std::prev(std::upper_bound(map.begin(),map.end(),position,
            [](Sample t,const Segment& s){return t<s.from;}));
    };
    const auto sample=[&](Sample position)->Sample{
        const auto& s=*segment(position);
        const auto offset=(position-s.from)*s.ratio;
        if(offset>max_sample-s.to)throw std::out_of_range("Tempo exceeds project duration");
        return s.to+std::llround(offset);
    };
    std::vector<Clip> result;
    for(const auto& source:p.clips){
        if(source.midi){result.push_back(source);continue;}
        const auto end=source.start+source.length;
        for(auto begin=source.start;begin<end;){
            const auto part=segment(begin);
            const auto stop=part+1==map.end()?end:std::min(end,(part+1)->from);
            auto c=source;
            if(begin!=source.start)c.id=new_id();
            if(begin!=source.start||stop!=end)
                trim_audio_source(c,begin,stop,source.source_offset+audio_source_span(source));
            c.start=sample(begin);
            const Sample length=sample(stop)-c.start;
            if(length<1)throw std::invalid_argument("Tempo produces an empty audio segment");
            if(length!=c.length){
                if(c.pitch||std::any_of(p.ara_bindings.begin(),p.ara_bindings.end(),
                    [&](const auto& b){return b.source==c.source;}))
                    throw std::invalid_argument("Render MR Pitch or detach ARA before Follow Tempo");
                auto params=c.stretch?c.stretch->parameters:stretch::Parameters{};
                if(!params.enabled)params=stretch::Parameters{};
                const auto span=c.stretch?c.stretch->window_end-c.stretch->window_begin:double(c.length);
                params.duration_ratio=length/span;
                stretch_audio_source(c,params,StretchAnchor::start);
                if(c.length!=length)throw std::invalid_argument("Cannot represent stretched source window");
            }
            c.fade_in=begin==source.start?std::min(length,sample(begin+source.fade_in)-c.start):0;
            c.fade_out=stop==end?std::min(length,sample(end)-sample(end-source.fade_out)):0;
            if(!c.fade_in)c.fade_curves.in=0;
            if(!c.fade_out)c.fade_curves.out=0;
            if(result.size()>=65536)throw std::invalid_argument("Tempo exceeds project clip capacity");
            result.push_back(std::move(c));
            begin=stop;
        }
    }
    p.clips=std::move(result);
}

inline bool same_automation(const Project& a,const Project& b){
    if(a.tracks.size()!=b.tracks.size())return false;
    for(const auto& track:a.tracks){const auto other=std::ranges::find(b.tracks,track.id,&Track::id);if(other==b.tracks.end()||track.automation.size()!=other->automation.size())return false;
        for(const auto& lane:track.automation){const auto match=std::ranges::find(other->automation,lane.target,&TrackAutomationLane::target);if(match==other->automation.end()||lane.read!=match->read||lane.color!=match->color||lane.points!=match->points)return false;}}
    return true;
}
// Mixer changes, plugin parameter edits and renaming a project do not
// invalidate the source. Never replay a snapshot over edited clips or lanes.
inline bool matches(const Project& last,const Project& current,bool follows){
    return &last==&current||(last.id==current.id&&last.sample_rate==current.sample_rate&&
        last.time==current.time&&last.clips==current.clips&&
        (follows||(last.chords==current.chords&&last.sections==current.sections&&
                   last.markers==current.markers&&last.instrument_freezes==current.instrument_freezes&&same_automation(last,current))));
}
inline void project_from(Project& candidate,const Project& origin,bool follows){
    const Timeline old(origin.time,origin.sample_rate),next(candidate.time,candidate.sample_rate);
    candidate.clips=origin.clips;
    if(follows){
        follow(candidate,segments(origin.time,candidate.time,old,next));
    }else{
        candidate.instrument_freezes=origin.instrument_freezes;
        candidate.chords=origin.chords;
        candidate.sections=origin.sections;
        candidate.markers=origin.markers;
        for(auto& track:candidate.tracks){const auto source=std::ranges::find(origin.tracks,track.id,&Track::id);if(source!=origin.tracks.end()){
            auto original=source->automation;for(auto& lane:original){const auto view=std::ranges::find(track.automation,lane.target,&TrackAutomationLane::target);if(view!=track.automation.end()){lane.visible=view->visible;lane.height=view->height;}}track.automation=std::move(original);}}
        if(origin.time!=candidate.time)preserve(candidate,old,next,origin.time);
    }
}

// TMOR is optional. Only timing fields are stored. Media references, processors
// and musical content always come from the normal project, including Save As.
template<class P,class Fields,class Events>
void musical_fields(P& p,Fields fields,Events events){
    for(auto& marker:p.markers)fields(marker.tick);
    for(auto& chord:p.chords)fields(chord.start,chord.end);
    for(auto& section:p.sections)fields(section.start,section.end);
    const auto visit=[&](auto& clip){
        if(!clip.midi)return;
        auto& m=*clip.midi;
        fields(m.start,m.length,m.source_offset);
        for(auto& n:m.notes)fields(n.start,n.length);
        if(m.bass_degree_source)for(auto& n:*m.bass_degree_source)fields(n.start,n.length);
        for(auto& e:m.articulations)fields(e.start,e.length);
        for(auto& chord:m.source_chords)fields(chord.start,chord.end);
        events(m.events);
        for(auto& e:m.events)fields(e.start,e.bend);
    };
    for(auto& c:p.clips)visit(c);
    for(auto& f:p.instrument_freezes)for(auto& c:f.originals)visit(c);
}
inline std::string encode_origin(const Project& origin,bool follows){
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<std::setprecision(17);
    const auto put=[&](const auto&... values){((out<<values<<' '),...);};
    const bool automation=!follows&&std::ranges::any_of(origin.tracks,[](const auto& t){return !t.automation.empty();});
    put(automation?2:1,follows,origin.time.tempos.size());
    for(const auto& t:origin.time.tempos)put(t.tick,t.bpm);
    if(!follows){
        musical_fields(origin,put,[&](const auto& events){put(events.size());});
        if(automation){
            put(std::ranges::count_if(origin.tracks,[](const auto& t){return !t.automation.empty();}));
            for(const auto& t:origin.tracks)if(!t.automation.empty()){put(std::quoted(t.id.value),t.automation.size());for(const auto& lane:t.automation){put(int(lane.target.kind),lane.points.size());for(const auto& point:lane.points)put(point.tick);}}
        }
    }
    else{
        put(origin.clips.size());
        for(const auto& c:origin.clips){
            put(std::quoted(c.id.value));
            if(c.midi)continue;
            put(c.start,c.length,c.source_offset,c.fade_in,c.fade_out,c.fade_curves.in,c.fade_curves.out,c.stretch.has_value());
            if(c.stretch){
                const auto& s=*c.stretch;
                put(s.source_frames,s.window_begin,s.window_end,std::quoted(stretch::serialize(s.parameters)));
            }
        }
    }
    return out.str();
}
inline std::shared_ptr<const Project> restore_origin(const Project& current,const std::string& bytes,bool& follows){
    std::istringstream in(bytes);
    in.imbue(std::locale::classic());
    const auto check=[](bool ok){if(!ok)throw std::invalid_argument("Invalid tempo origin");};
    const auto get=[&](auto&&... values){check(static_cast<bool>((in>>...>>values)));};
    int version{};
    std::size_t count{};
    get(version,follows,count);
    check((version==1||version==2)&&(!follows||version==1)&&count&&count<=65536);
    auto origin=std::make_shared<Project>(current);
    origin->time.tempos.resize(count);
    for(auto& t:origin->time.tempos)get(t.tick,t.bpm);
    std::vector<std::size_t> originalIndices;
    if(!follows){
        musical_fields(*origin,get,[&](auto& events){
            std::size_t size{};get(size);check(size<=events.size());events.resize(size);
        });
        if(version==2){
            get(count);check(count<=origin->tracks.size());
            for(std::size_t i=0;i<count;++i){std::string id;std::size_t lanes{};get(std::quoted(id),lanes);auto track=std::ranges::find(origin->tracks,Id{id},&Track::id);check(track!=origin->tracks.end()&&lanes==track->automation.size());
                for(auto& lane:track->automation){int target{};std::size_t points{};get(target,points);check(target==int(lane.target.kind)&&points==lane.points.size());for(auto& point:lane.points)get(point.tick);}}
        }
    }else{
        get(count);
        check(count<=current.clips.size());
        origin->clips.clear();
        std::size_t index=0;
        for(std::size_t i=0;i<count;++i){
            std::string id;get(std::quoted(id));
            while(index<current.clips.size()&&current.clips[index].id.value!=id)++index;
            check(index<current.clips.size());
            originalIndices.push_back(index);
            auto& c=origin->clips.emplace_back(current.clips[index++]);
            if(c.midi)continue;
            bool stretched{};
            get(c.start,c.length,c.source_offset,c.fade_in,c.fade_out,c.fade_curves.in,c.fade_curves.out,stretched);
            c.stretch.reset();
            if(stretched){
                auto& s=c.stretch.emplace();
                std::string params;
                get(s.source_frames,s.window_begin,s.window_end,std::quoted(params));
                s.parameters=stretch::deserialize(params);
            }
        }
    }
    in>>std::ws;check(in.eof());
    origin->validate();
    // Reject stale data retained by an older editor. Only IDs generated for
    // extra split pieces and interpolation points can differ on replay.
    auto replay=current;
    project_from(replay,*origin,follows);
    check(replay.clips.size()==current.clips.size());
    if(follows){
        for(std::size_t i=0;i<replay.clips.size();++i)
            if(!std::binary_search(originalIndices.begin(),originalIndices.end(),i))
                replay.clips[i].id=current.clips[i].id;
    }else{
        const auto match=[](auto& clips,const auto& base,const auto& saved){
            for(std::size_t i=0;i<clips.size();++i)if(clips[i].midi){
                auto& lane=clips[i].midi->events;
                const auto& now=saved[i].midi->events;
                for(auto n=base[i].midi->events.size();n<lane.size()&&n<now.size();++n)lane[n].id=now[n].id;
            }
        };
        match(replay.clips,origin->clips,current.clips);
        for(std::size_t i=0;i<replay.instrument_freezes.size();++i)
            match(replay.instrument_freezes[i].originals,origin->instrument_freezes[i].originals,current.instrument_freezes[i].originals);
    }
    check(replay==current);
    return origin;
}

class Command final:public ICommand {
    const Project& value_;
public:
    explicit Command(const Project& value):value_(value){}
    static constexpr std::string_view label="Change project tempo";
    std::string_view name()const override{return label;}
    void apply(Project& p)const override{p=value_;}
};
}
