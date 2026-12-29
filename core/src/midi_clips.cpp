#include <mrs/midi_clips.hpp>
#include <algorithm>
#include <stdexcept>
#include <cmath>
#include <unordered_map>
namespace mrs {
namespace {
auto find_clip(Project& p,const Id& id){auto i=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==id;});if(i==p.clips.end())throw std::invalid_argument("unknown clip");return i;}
auto midi_clip(Project& p,const Id& id){auto i=find_clip(p,id);if(!i->midi)throw std::invalid_argument("select a MIDI clip");return i;}
void instrument(const Project& p,const Id& id){auto i=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;});if(i==p.tracks.end()||i->kind!=TrackKind::instrument)throw std::invalid_argument("MIDI clip needs an instrument track");}
void fresh_notes(Clip& c){if(c.midi){for(auto& n:c.midi->notes)n.id=new_id();if(c.midi->bass_degree_source)for(auto& n:*c.midi->bass_degree_source)n.id=new_id();for(auto& e:c.midi->events)e.id=new_id();}}
Sample free_copy_start(const Project& p,const Clip& source){
    const Timeline time(p.time,p.sample_rate);const auto original=clip_start(source,time),end=clip_end(source,time);
    auto tick=source.midi?source.midi->start:time.to_ticks(original);
    if(!source.midi&&tick&&time.to_samples(tick)>original)--tick;
    const auto originBar=time.musical_position(tick).bar;
    const auto offset=tick-time.to_ticks(MusicalPosition{originBar,1,0});
    const auto remainder=source.midi?Sample{0}:original-time.to_samples(tick);
    auto bar=time.musical_position(time.to_ticks(end)).bar;
    if(time.to_samples(time.to_ticks(MusicalPosition{bar,1,0}))<end)++bar;
    // Skip past blockers/meter segments, rather than scanning empty bars.
    for(std::size_t attempt=0;attempt<p.clips.size()+p.time.meters.size()+2;++attempt){
        const auto begin=time.to_ticks(MusicalPosition{bar,1,0}),next=time.to_ticks(MusicalPosition{bar+1,1,0});
        if(offset>=next-begin){auto meter=std::find_if(p.time.meters.begin(),p.time.meters.end(),[&](const auto& m){return m.bar>bar;});if(meter==p.time.meters.end())break;bar=meter->bar;continue;}
        if(begin>max_tick-offset){break;}
        const auto targetTick=begin+offset;
        const auto target=time.to_samples(targetTick)+remainder;
        if(target>max_sample||(source.midi&&targetTick>max_tick-source.midi->length)||(!source.midi&&target>max_sample-source.length))break;
        const auto copyEnd=source.midi?time.to_samples(targetTick+source.midi->length):target+source.length;
        const auto reservedEnd=std::max(copyEnd,time.to_samples(next));
        Sample blockedUntil{};for(const auto& c:p.clips)if(c.track==source.track&&clip_start(c,time)<reservedEnd&&clip_end(c,time)>time.to_samples(begin))blockedUntil=std::max(blockedUntil,clip_end(c,time));
        if(!blockedUntil)return target;
        const auto previous=bar;bar=time.musical_position(time.to_ticks(blockedUntil)).bar;
        if(time.to_samples(time.to_ticks(MusicalPosition{bar,1,0}))<blockedUntil)++bar;
        bar=std::max(bar,previous+1);
    }
    throw std::invalid_argument("no free bar for clip copy within timeline range");
}
}
void AddMidiClip::apply(Project& p) const{instrument(p,clip_.track);if(!clip_.midi)throw std::invalid_argument("missing MIDI clip data");auto clip=clip_;if(!clip.color){const auto t=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==clip.track;});clip.color=t->default_clip_color();}p.clips.push_back(std::move(clip));}
void SetMidiNotes::apply(Project& p) const{
    auto& clip=*midi_clip(p,id_)->midi;
    if(clip.notes==notes_)return;
    auto next=notes_;
    if(!preserve_tessitura_){
        // A manual pitch change becomes the new authored baseline. Do not
        // discard it when the ordinary tessitura dial is operated later.
        std::unordered_map<std::string,int> old_pitches;
        for(const auto& n:clip.notes)if(n.tessitura_original_pitch>=0)old_pitches.emplace(n.id.value,n.pitch);
        for(auto& n:next)if(n.tessitura_original_pitch>=0){
            const auto prior=old_pitches.find(n.id.value);
            if(prior!=old_pitches.end()&&prior->second!=n.pitch){n.tessitura_original_pitch=-1;n.tessitura_percent=0;n.tessitura_group=0;n.tessitura_rank_percent=0;n.tessitura_chord_steps=false;}
        }
    }
    clip.notes=std::move(next);
    // Literal edits supersede the degree snapshot from before the Bake.
    // Re-enabling Bass must not resurrect old notes over the user's edits.
    clip.bass_degree_source.reset();
}
int midi_event_value(const MidiChannelEvent& e){if(e.kind<2||e.kind>6)throw std::invalid_argument("unsupported MIDI event kind");return e.kind==5?(e.data2*128+e.data1)-8192:e.kind==3||e.kind==4?e.data1:e.data2;}
void set_midi_event_value(MidiChannelEvent& e,int value){if(e.kind<2||e.kind>6||value<(e.kind==5?-8192:0)||value>(e.kind==5?8191:127))throw std::invalid_argument("MIDI event value outside range");if(e.kind==5){const int bend=value+8192;e.data1=bend%128;e.data2=bend/128;}else if(e.kind==3||e.kind==4){e.data1=value;e.data2=0;}else e.data2=value;}
void SetMidiEvents::apply(Project& p) const{midi_clip(p,clip_)->midi->events=events_;}
std::vector<MidiNote> transform_midi_notes(const MidiClip& clip,std::span<const Id> ids,const NoteEdit& edit){
    if(edit.kind<NoteEditKind::quantize||edit.kind>NoteEditKind::length||edit.mode<NoteValueMode::set||edit.mode>NoteValueMode::scale)throw std::invalid_argument("unknown musical edit operation");
    if(!std::isfinite(edit.value)||!std::isfinite(edit.strength)||edit.strength<0||edit.strength>100||edit.grid<1||edit.grid>max_tick)throw std::invalid_argument("invalid musical edit settings");
    if(edit.kind==NoteEditKind::transpose&&(edit.value<-127||edit.value>127||std::floor(edit.value)!=edit.value))throw std::invalid_argument("transpose must be -127..127 semitones");
    if(edit.kind==NoteEditKind::velocity&&(edit.value<-127||edit.value>1000||(edit.mode==NoteValueMode::scale&&edit.value<0)))throw std::invalid_argument("invalid velocity value");
    if(edit.kind==NoteEditKind::length&&(edit.value<-max_tick||edit.value>max_tick||(edit.mode==NoteValueMode::set&&edit.value<1)||(edit.mode==NoteValueMode::scale&&(edit.value<0||edit.value>1000))))throw std::invalid_argument("invalid note length");
    auto notes=clip.notes;auto chosen=[&](const MidiNote& n){return std::find(ids.begin(),ids.end(),n.id)!=ids.end();};
    for(const auto& id:ids)if(std::none_of(notes.begin(),notes.end(),[&](const auto& n){return n.id==id;}))throw std::invalid_argument("selected note no longer exists");
    int low=-127,high=127;for(const auto& n:notes)if(chosen(n)){low=std::max(low,-n.pitch);high=std::min(high,127-n.pitch);}const int transpose=edit.kind==NoteEditKind::transpose?std::clamp(static_cast<int>(edit.value),low,high):0;
    const auto snapped=[&](Tick tick){return static_cast<Tick>(std::llround(static_cast<double>(tick)/edit.grid))*edit.grid;};
    for(auto& n:notes)if(chosen(n)){
        const Tick originalEnd=n.start+n.length,limit=std::max(clip.source_offset+clip.length,originalEnd);
        if(edit.kind==NoteEditKind::transpose){n.pitch+=transpose;if(transpose&&n.tessitura_original_pitch>=0){n.tessitura_original_pitch=-1;n.tessitura_percent=0;n.tessitura_group=0;n.tessitura_rank_percent=0;n.tessitura_chord_steps=false;}continue;}
        if(edit.kind==NoteEditKind::velocity){const auto value=edit.mode==NoteValueMode::set?edit.value:edit.mode==NoteValueMode::add?n.velocity+edit.value:n.velocity*edit.value/100.;n.velocity=static_cast<int>(std::clamp(std::round(value),1.,127.));continue;}
        if(edit.kind==NoteEditKind::quantize){
            if(edit.starts){const auto target=clip.source_offset+snapped(n.start-clip.source_offset);const auto next=static_cast<Tick>(std::llround(n.start+(target-n.start)*edit.strength/100.));n.start=std::clamp(next,std::min(clip.source_offset,n.start),std::max(std::min(clip.source_offset,n.start),limit-n.length));}
            if(edit.lengths){const auto target=std::max(Tick{1},snapped(n.length));n.length=static_cast<Tick>(std::llround(n.length+(target-n.length)*edit.strength/100.));}
        }else if(edit.kind==NoteEditKind::length){const double value=edit.mode==NoteValueMode::set?edit.value:edit.mode==NoteValueMode::add?n.length+edit.value:n.length*edit.value/100.;n.length=static_cast<Tick>(std::clamp(std::round(value),1.,static_cast<double>(max_tick-n.start)));}
        n.length=std::clamp(n.length,Tick{1},std::max(Tick{1},std::min(max_tick-n.start,limit-n.start)));
    }
    return notes;
}
void EditMidiNotes::apply(Project& p) const{
    const auto& clip=*midi_clip(p,clip_)->midi;
    SetMidiNotes{clip_,transform_midi_notes(clip,selected_,edit_)}.apply(p);
}
void MoveMidiClip::apply(Project& p) const{instrument(p,track_);auto i=midi_clip(p,id_);i->track=track_;i->midi->start=start_;}
void trim_midi_source(MidiClip& m,Tick start,Tick end){
    if(start<0||end<=start||end>max_tick)throw std::invalid_argument("invalid MIDI trim bounds");
    const auto offset=m.source_offset+start-m.start;
    if(std::max(Tick{0},offset)>max_tick-(end-start))throw std::invalid_argument("MIDI trim exceeds source range");
    if(offset<0){const auto prefix=-offset;
        const auto check_notes=[&](const auto& notes){
            for(const auto& n:notes)if(n.start>max_tick-n.length-prefix)throw std::invalid_argument("MIDI prefix exceeds note range");
        };
        check_notes(m.articulations);
        for(auto& e:m.articulations)e.start+=prefix;
        check_notes(m.notes);if(m.bass_degree_source)check_notes(*m.bass_degree_source);
        for(const auto& e:m.events)if(e.start>max_tick-prefix)throw std::invalid_argument("MIDI prefix exceeds event range");
        for(auto& marker:m.source_chords){
            if(marker.end>max_tick-prefix)throw std::invalid_argument("MIDI prefix exceeds source chord range");
            marker.start+=prefix;marker.end+=prefix;
        }
        for(auto& n:m.notes){n.start+=prefix;}
        if(m.bass_degree_source)for(auto& n:*m.bass_degree_source)n.start+=prefix;
        for(auto& e:m.events){e.start+=prefix;}
    }
    m.source_offset=std::max(Tick{0},offset);m.start=start;m.length=end-start;
}
void TrimMidiClip::apply(Project& p) const{trim_midi_source(*midi_clip(p,id_)->midi,start_,end_);}
void SplitMidiClip::apply(Project& p) const{auto i=midi_clip(p,id_);auto& m=*i->midi;if(at_<=m.start||at_>=m.start+m.length)throw std::invalid_argument("split cursor must be inside MIDI clip");auto right=*i;right.id=right_;fresh_notes(right);const auto left=at_-m.start;right.midi->start=at_;right.midi->length-=left;right.midi->source_offset+=left;m.length=left;p.clips.insert(i+1,std::move(right));}
void MergeMidiClips::apply(Project& p) const {
    if(ids_.size()<2)throw std::invalid_argument("Select at least two MIDI clips on one track");
    std::vector<Clip> sources;std::size_t insertion=p.clips.size();
    for(const auto& id:ids_){
        if(std::any_of(sources.begin(),sources.end(),[&](const auto& c){return c.id==id;}))throw std::invalid_argument("duplicate merge source");
        const auto at=midi_clip(p,id);insertion=std::min(insertion,static_cast<std::size_t>(at-p.clips.begin()));
        if(!sources.empty()&&at->track!=sources.front().track){throw std::invalid_argument("Merge MIDI clips needs one track");}
        sources.push_back(*at);
    }
    instrument(p,sources.front().track);
    if(std::any_of(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==merged_;}))throw std::invalid_argument("merge ID already exists");
    std::stable_sort(sources.begin(),sources.end(),[&](const auto& a,const auto& b){return find_clip(p,a.id)<find_clip(p,b.id);});
    Tick start=max_tick,end=0;for(const auto& c:sources)start=std::min(start,c.midi->start);
    for(const auto& c:sources)end=std::max(end,c.midi->start+c.midi->length);
    Clip result;result.id=merged_;result.track=sources.front().track;result.name="Merged MIDI clip";result.color=sources.front().color;result.midi=MidiClip{start,end-start,0,{},{}};
    auto& merged=*result.midi;
    merged.riff_adapt_enabled=sources.front().midi->riff_adapt_enabled;
    if(std::ranges::any_of(sources,[&](const auto& c){return c.midi->riff_adapt_enabled!=merged.riff_adapt_enabled;}))
        throw std::invalid_argument("Apply or disable Riff Adapt before merging clips with different adaptation modes");
    if(merged.riff_adapt_enabled)result.smart_arranger_enabled=false;
    struct OrderedEvent{MidiChannelEvent event;unsigned order;};std::vector<OrderedEvent> controls;
    for(const auto& c:sources){const auto& m=*c.midi;const auto offset=m.start-start;
        for(const auto& lane:c.automation){
            auto at=std::ranges::find(result.automation,lane.target,&TrackAutomationLane::target);
            if(at==result.automation.end()){
                auto fresh=lane;fresh.points.clear();fresh.clip_regions.clear();fresh.read=false;
                result.automation.push_back(std::move(fresh));at=std::prev(result.automation.end());
            }
            at->read|=lane.read&&!c.muted;
            const auto append=[&](Tick begin,Tick finish,bool read,const std::vector<TrackAutomationPoint>& points){
                begin=std::max(begin,m.source_offset);finish=std::min(finish,m.source_offset+m.length);
                if(begin>=finish||points.empty())return;
                ClipAutomationRegion part{offset+begin-m.source_offset,offset+finish-m.source_offset,read&&lane.read&&!c.muted,points};
                for(auto& point:part.points)point.tick+=offset-m.source_offset;
                at->clip_regions.push_back(std::move(part));
            };
            if(lane.clip_regions.empty())append(m.source_offset,m.source_offset+m.length,true,lane.points);
            else for(const auto& part:lane.clip_regions)append(part.begin,part.end,part.read,part.points);
        }
        for(const auto& n:m.notes){const auto a=std::max(n.start,m.source_offset),b=std::min(n.start+n.length,m.source_offset+m.length);if(a>=b)continue;
            auto note=n;note.id=new_id();note.start=offset+a-m.source_offset;note.length=b-a;merged.notes.push_back(note);}
        for(auto marker:m.source_chords){
            const auto begin=std::max(marker.start,m.source_offset),finish=std::min(marker.end,m.source_offset+m.length);
            if(begin>=finish)continue;
            marker.start=offset+begin-m.source_offset;marker.end=offset+finish-m.source_offset;
            merged.source_chords.push_back(std::move(marker));
        }
        for(auto event:m.articulations){
            if(event.start<m.source_offset||event.start>=m.source_offset+m.length)continue;
            event.length=std::min(event.length,m.source_offset+m.length-event.start);
            event.start+=offset-m.source_offset;
            merged.articulation_lanes=std::max(merged.articulation_lanes,m.articulation_lanes);
            merged.articulations.push_back(std::move(event));
        }
        // Materialize the same controller chase as playback of a trimmed clip.
        std::vector<MidiChannelEvent> chase;
        for(const auto& e:m.events)if(e.start<m.source_offset){auto at=std::find_if(chase.begin(),chase.end(),[&](const auto& v){return v.kind==e.kind&&v.channel==e.channel&&((e.kind!=2&&e.kind!=6)||v.data1==e.data1);});if(at==chase.end())chase.push_back(e);else if(e.start>=at->start)*at=e;}
        for(auto i=chase.rbegin();i!=chase.rend();++i){auto e=*i;e.id=new_id();e.start=offset;controls.push_back({e,3U});}
        for(auto e:m.events)if(e.start>=m.source_offset&&e.start<=m.source_offset+m.length){const auto order=e.start==m.source_offset?3U:1U;e.id=new_id();e.start=offset+e.start-m.source_offset;controls.push_back({e,order});}
        // Keep sustain/bend releases at former clip ends, including gaps.
        for(int channel=0;channel<16;++channel){bool sustain=false,bend=false;for(const auto& e:m.events)if(e.channel==channel){sustain|=e.kind==2&&e.data1==64;bend|=e.kind==5;}
            if(sustain)controls.push_back({{new_id(),offset+m.length,2,channel,64,0},2U});
            if(bend)controls.push_back({{new_id(),offset+m.length,5,channel,0,64},2U});}
    }
    std::ranges::sort(merged.source_chords,{},&SourceChordMarker::start);
    std::vector<SourceChordMarker> normalized;
    for(auto marker:merged.source_chords){
        if(!normalized.empty()&&marker.start<normalized.back().end){
            auto& prev=normalized.back();
            if(marker.symbol!=prev.symbol||marker.harmony!=prev.harmony||marker.key!=prev.key||marker.next_harmony!=prev.next_harmony)
                throw std::invalid_argument("Conflicting source chords in overlapping MIDI clips");
            prev.end=std::max(prev.end,marker.end);
        }else normalized.push_back(std::move(marker));
    }
    merged.source_chords=std::move(normalized);
    std::ranges::sort(merged.articulations,{},[](const auto& e){return std::pair{e.start,e.lane};});
    std::stable_sort(merged.notes.begin(),merged.notes.end(),[](const auto& a,const auto& b){return a.start<b.start;});
    std::stable_sort(controls.begin(),controls.end(),[](const auto& a,const auto& b){return a.event.start!=b.event.start?a.event.start<b.event.start:a.order<b.order;});
    for(auto& e:controls)merged.events.push_back(std::move(e.event));
    std::erase_if(p.clips,[&](const auto& c){return std::find(ids_.begin(),ids_.end(),c.id)!=ids_.end();});
    p.clips.insert(p.clips.begin()+static_cast<std::ptrdiff_t>(insertion),std::move(result));
}
void DuplicateClip::apply(Project& p) const{auto c=*find_clip(p,id_);const auto start=start_?*start_:free_copy_start(p,c);if(start<0||start>max_sample)throw std::invalid_argument("invalid copy position");c.id=duplicate_;if(track_)c.track=*track_;fresh_notes(c);if(c.midi){instrument(p,c.track);c.midi->start=Timeline(p.time,p.sample_rate).to_ticks(start);}else c.start=start;p.clips.push_back(std::move(c));}
void RemoveClip::apply(Project& p) const{p.clips.erase(find_clip(p,id_));}
}
