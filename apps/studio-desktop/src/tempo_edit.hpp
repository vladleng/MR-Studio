#pragma once
#include <mrs/arrangement.hpp>
#include <algorithm>
#include <cmath>
#include <map>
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
            result.push_back(std::move(c));
            begin=stop;
        }
    }
    p.clips=std::move(result);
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
