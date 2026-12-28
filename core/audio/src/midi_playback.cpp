#include <mrs/midi_playback.hpp>
#include <mrs/midi_recording.hpp>
#include <mrs/midi_automation.hpp>
#include <mrs/riff_preview.hpp>
#include <mrs/smart_voicing.hpp>
#include <algorithm>
#include <bitset>
#include <stdexcept>
namespace mrs::audio {
using processing::MidiKind;
namespace {
void preserve_drum_attacks(std::vector<PlaybackMidiNote>& notes){
    if(notes.size()<2)return;
    std::vector<PlaybackMidiNote*> ordered;
    ordered.reserve(notes.size());
    for(auto& note:notes)ordered.push_back(&note);
    std::sort(ordered.begin(),ordered.end(),[](const auto* a,const auto* b){
        if(a->channel!=b->channel)return a->channel<b->channel;
        if(a->pitch!=b->pitch)return a->pitch<b->pitch;
        return a->start>b->start;
    });
    PlaybackMidiNote* previous=nullptr;
    auto next_start=max_sample;
    for(auto* note:ordered){
        if(!previous||note->channel!=previous->channel||note->pitch!=previous->pitch)
            next_start=max_sample;
        else if(note->start<previous->start)
            next_start=previous->start;
        // Only playback is shortened. The regular scheduler emits Note Off
        // before Note On at the same sample and still merges coincident hits.
        note->end=std::min(note->end,next_start);
        previous=note;
    }
}
}
std::vector<std::vector<PlaybackMidiNote>> compile_midi_clips(const Project& p,std::span<const Id> tracks,std::span<const double> prelisten_ticks,bool riff_adapt){
    if(!prelisten_ticks.empty()&&prelisten_ticks.size()!=tracks.size())throw std::invalid_argument("Riff Adapt pre-listen schedule size mismatch");
    const Timeline time(p.time,p.sample_rate);std::vector<std::vector<PlaybackMidiNote>> result(tracks.size());
    for(const auto& clip:p.clips)if(clip.midi&&!clip.muted){const auto& m=*clip.midi;(void)time.to_samples(m.start);(void)time.to_samples(m.start+m.length);const auto at=std::find(tracks.begin(),tracks.end(),clip.track);if(at==tracks.end())throw std::invalid_argument("missing MIDI mixer track");auto& notes=result[static_cast<std::size_t>(at-tracks.begin())];
        const bool adapting=riff_adapt&&m.riff_adapt_enabled;
        const auto adapted=adapting?adapt_riff_notes(p,clip,prelisten_ticks.empty()?0.:prelisten_ticks[static_cast<std::size_t>(at-tracks.begin())]):std::vector<MidiNote>{};
        for(const auto& n:adapting?adapted:m.notes){const auto begin=std::max(n.start,m.source_offset),end=std::min(n.start+n.length,m.source_offset+m.length);if(begin>=end)continue;const auto a=time.to_samples(m.start+begin-m.source_offset),b=time.to_samples(m.start+end-m.source_offset);if(b<=a)continue;notes.push_back({a,b,static_cast<std::uint8_t>(n.pitch),static_cast<std::uint8_t>(n.velocity),static_cast<std::uint8_t>(n.channel),clip.smart_arranger_enabled&&!adapting&&!n.service,NoteRole::music,0,max_sample,n.service});}
    }
    for(const auto& track:p.tracks)if(track.midi_drum_mode){
        const auto at=std::find(tracks.begin(),tracks.end(),track.id);
        if(at!=tracks.end())preserve_drum_attacks(result[static_cast<std::size_t>(at-tracks.begin())]);
    }
    // Separate service notes after drum articulation and before Smart Arranger.
    // These are never lead notes or degree input.
    for(const auto& track:p.tracks)if(track.articulations){
        const auto at=std::find(tracks.begin(),tracks.end(),track.id);
        if(at==tracks.end())continue;
        auto& notes=result[static_cast<std::size_t>(at-tracks.begin())];
        const auto& map=*track.articulations;
        auto samples=[&](int ms){return static_cast<Sample>(ms*p.sample_rate/1000.0+0.5);};
        auto add=[&](const std::string& id,Tick tick,Tick until,int channel,int lane,int velocity,Sample limit){
            auto row=std::ranges::find(map.rows,id,&Articulation::id);
            if(row==map.rows.end())return;
            const auto start=std::max<Sample>(0,time.to_samples(tick)-samples(map.lead_ms));
            const auto end=row->momentary?time.to_samples(until):start+samples(map.pulse_ms);
            if(end<=start)return;
            notes.push_back({start,end,static_cast<std::uint8_t>(row->pitch),static_cast<std::uint8_t>(row->momentary&&velocity?velocity:row->velocity),
                static_cast<std::uint8_t>(row->channel<0?channel:row->channel),false,
                row->momentary?NoteRole::momentary:NoteRole::latch,lane,limit});
        };
        const auto def=std::ranges::find(map.rows,map.default_id,&Articulation::id);
        for(const auto& c:p.clips)if(c.track==track.id&&c.midi&&!c.muted){
            const auto& m=*c.midi;
            const auto left=m.source_offset,right=left+m.length;
            auto inherited=[&](Tick t){
                if(track.midi_output_channel>=0)return track.midi_output_channel;
                const MidiNote* first=nullptr;
                for(const auto& n:m.notes)if(n.start+n.length>t&&n.start<right&&(!first||n.start<first->start))first=&n;
                return first?first->channel:std::max(0,track.midi_channel);
            };
            const auto first_switch=notes.size();
            const auto limit=time.to_samples(m.start+m.length);
            for(const auto& e:m.articulations){
                if(e.start>=right)break;
                if(e.start<left&&e.start+e.length<=left){
                    const auto row=std::ranges::find(map.rows,e.row,&Articulation::id);
                    if(row==map.rows.end()||row->momentary)continue;
                }
                const auto t=std::max(left,e.start);
                add(e.row,m.start+(t-left),m.start+(std::min(right,e.start+e.length)-left),inherited(t),e.lane,e.velocity,limit);
            }
            if(def==map.rows.end()||def->momentary)continue;
            const auto origin=std::max<Sample>(0,time.to_samples(m.start)-samples(map.lead_ms));
            const bool at_origin=std::any_of(notes.begin()+static_cast<std::ptrdiff_t>(first_switch),notes.end(),
                [origin](const auto& n){return n.start==origin&&n.role==NoteRole::latch&&n.lane==0;});
            if(!at_origin&&(notes.size()!=first_switch||std::ranges::any_of(m.notes,[&](const auto& n){
                return n.start<right&&n.start+n.length>left;
            }))){
                // A temporary switch at clip entry owns its physical channel.
                // Keep the implicit default for the release, never send it
                // alongside the attack (also when seeking past the lead-in).
                const auto channel=def->channel<0?inherited(left):def->channel;
                auto resume=origin;
                bool superseded=false;
                for(auto i=first_switch;i<notes.size();++i){
                    const auto& sw=notes[i];
                    if(sw.start>resume)break;
                    if(sw.channel!=channel)continue;
                    if(sw.role==NoteRole::latch){superseded=true;continue;}
                    if(sw.role==NoteRole::momentary)resume=std::max(resume,sw.end);
                }
                if((resume==origin||!superseded)&&resume<limit)
                    notes.push_back({resume,resume+samples(map.pulse_ms),static_cast<std::uint8_t>(def->pitch),
                        static_cast<std::uint8_t>(def->velocity),static_cast<std::uint8_t>(channel),false,NoteRole::latch,0,limit});
            }
        }
    }
    for(const auto& notes:result){MidiPlayback prepared;prepared.prepare(notes);} // reject budgets before model commit
    return result;
}
Tick riff_preview_sync_anchor(const Timeline& timeline,Tick head,bool next_bar,bool replace,bool playing){
    const auto bar=timeline.musical_position(head).bar;
    return next_bar?timeline.to_ticks({bar+1,1,0}):replace&&playing?timeline.to_ticks({bar,1,0}):head;
}
std::vector<RiffPreviewVariation> prepare_harmonic_riff_preview(const Project& target,Project preview,const Id& track,
        Tick anchor,double advance,const std::vector<PlaybackMidiNote>& original,std::size_t controller_count){
    if(preview.clips.size()!=1||!preview.clips.front().midi||preview.clips.front().midi->length<=0||anchor<0||anchor>max_tick)
        throw std::invalid_argument("Invalid harmony preview source");
    auto adapted=preview.clips.front();
    const auto& midi=*adapted.midi;
    const bool hasSourceHarmony=std::ranges::any_of(midi.source_chords,[](const auto& marker){return marker.harmony.has_value();});
    const bool hasTessitura=std::ranges::any_of(midi.notes,[](const auto& note){return !note.service&&note.tessitura_percent!=0;});
    if(!hasSourceHarmony&&!hasTessitura)return {};
    const bool followsHarmony=hasSourceHarmony||std::ranges::any_of(midi.notes,[](const auto& note){
        return !note.service&&note.tessitura_percent!=0&&note.tessitura_chord_steps;
    });
    adapted.midi->riff_adapt_enabled=hasSourceHarmony;
    const auto riff_length=preview.clips.front().midi->length;
    auto cycle_at=[&](Tick t){const auto delta=t-anchor;return delta/riff_length-(delta%riff_length<0?1:0);};
    // Every harmonic boundary may change the variant that crosses it.
    // The entire intervening run of cycles shares a single prepared
    // schedule, so long pieces need not expand every loop occurrence.
    std::vector<std::int64_t> cuts{cycle_at(0)};
    auto add_boundary=[&](Tick t){const auto cycle=cycle_at(t);cuts.push_back(cycle);cuts.push_back(cycle+1);};
    if(followsHarmony)for(std::size_t n=0;n<target.chords.size();++n){
        add_boundary(target.chords[n].start);add_boundary(target.chords[n].end);
        if(n+1<target.chords.size())add_boundary(prelisten_start(target.chords[n],target.chords[n+1],advance));
    }
    const Timeline timeline(target.time,target.sample_rate);
    if(hasSourceHarmony)for(const auto& key:target.keys)add_boundary(timeline.to_ticks({key.bar,1,0}));
    std::ranges::sort(cuts);cuts.erase(std::unique(cuts.begin(),cuts.end()),cuts.end());
    // Bound prepared control-thread memory. Division avoids overflowing a
    // product with externally supplied riff/event counts.
    constexpr std::size_t budget=262144;
    if(cuts.size()>4096||original.size()>budget||controller_count>budget-original.size()||
       cuts.size()>budget/std::max<std::size_t>(1,original.size()+controller_count))
        throw std::invalid_argument("Groove harmony preview exceeds prepared schedule capacity");
    std::vector<RiffPreviewVariation> variations;
    const std::array<Id,1> tracks{track};
    for(const auto cycle:cuts){
        // The first cycle can begin before tick zero. The normal shared
        // adaptation routine clamps each onset to >=0, and scheduler chase
        // only starts at the nonnegative project phase.
        const auto start=anchor+cycle*riff_length;
        if(start>max_tick-riff_length)continue;
        adapted.midi->start=start;
        if(hasSourceHarmony)preview.clips.front().midi->notes=adapt_riff_notes(target,adapted,advance);
        else{
            // Markerless grooves do not adapt to a source chord, but the
            // optional chord-step register edit still follows the target.
            auto projected=adapted.midi->notes;
            apply_riff_tessitura(target,adapted,projected,advance);
            preview.clips.front().midi->notes=std::move(projected);
        }
        auto prepared=compile_midi_clips(preview,tracks);
        const auto& prior=variations.empty()?original:variations.back().notes;
        if(prepared.front()!=prior)variations.push_back({cycle,std::move(prepared.front())});
    }
    return variations;
}

namespace {
void encode_control(processing::MidiEvent& event,double normalized) noexcept {
    const auto value=static_cast<int>(std::clamp(normalized,0.,1.)*(event.kind==MidiKind::pitch_bend?16383:127)+.5);
    if(event.kind==MidiKind::pitch_bend){
        event.data1=static_cast<std::uint8_t>(value%128);
        event.data2=static_cast<std::uint8_t>(value/128);
    }else if(event.kind==MidiKind::pressure)event.data1=static_cast<std::uint8_t>(value);
    else event.data2=static_cast<std::uint8_t>(value);
}
void compile_cc(const MidiClip& clip,const std::set<MidiAutomationKey>& shaped,const TimeMap& map,const Timeline& time,
                std::vector<PlaybackMidiEvent>& lane){
    std::map<MidiAutomationKey,std::vector<const MidiChannelEvent*>> groups;
    for(const auto& e:clip.events)if((e.kind==2&&continuous_cc(e.data1))||shaped.contains(midi_automation_key(e)))
        groups[midi_automation_key(e)].push_back(&e);
    const auto left=clip.source_offset,right=left+clip.length;
    const auto tick=[&](Tick t){return clip.start+(t-left);};
    for(auto& entry:groups){
        auto& points=entry.second;
        std::stable_sort(points.begin(),points.end(),[](auto a,auto b){return a->start<b->start;});
        for(std::size_t i=0;i<points.size();++i){
            const auto& a=*points[i];
            const auto* b=i+1<points.size()?points[i+1]:nullptr;
            if(a.start>right||(b&&b->start<=left&&a.start<left))continue;
            auto start=std::max(left,a.start);
            const auto end=b?std::min(right,b->start):start;
            const auto value=[&](double t){
                const auto x=b&&b->start>a.start?(t-a.start)/(b->start-a.start):0.;
                return a.data2+(b?b->data2-a.data2:0)*x+4.*a.bend*x*(1.-x);
            };
            if(a.kind!=2&&(!a.control_x||!b||b->start==a.start)){
                lane.push_back({time.to_samples(tick(start)),{0,static_cast<MidiKind>(a.kind),
                    static_cast<std::uint8_t>(a.channel),static_cast<std::uint8_t>(a.data1),static_cast<std::uint8_t>(a.data2)},start==left?3U:1U});
                continue;
            }
            auto tempo=std::upper_bound(map.tempos.begin(),map.tempos.end(),tick(start),
                [](Tick t,const auto& change){return t<change.tick;});
            for(;;){
                Tick stop=end;
                if(tempo!=map.tempos.end()&&tempo->tick<tick(end))stop=left+(tempo++->tick-clip.start);
                const auto from=value(static_cast<double>(start)),to=value(static_cast<double>(stop));
                const auto level=static_cast<std::uint8_t>(std::clamp(from,0.,127.)+.5);
                PlaybackMidiEvent event{time.to_samples(tick(start)),{0,MidiKind::cc,
                    static_cast<std::uint8_t>(a.channel),static_cast<std::uint8_t>(a.data1),level},start==left?3U:1U};
                if(a.control_x&&b&&b->start>a.start){
                    if(a.kind==4)event.event.data2=0;
                    event.event.kind=static_cast<MidiKind>(a.kind);
                    event.end=time.to_samples(tick(stop));
                    event.control_x=a.control_x;
                    event.from=midi_automation_normalized_value(a);
                    event.to=midi_automation_normalized_value(*b);
                    event.bend=a.bend/(a.kind==5?16383.:127.);
                    event.curve_begin=double(start-a.start)/(b->start-a.start);
                    event.curve_width=double(stop-start)/(b->start-a.start);
                    encode_control(event.event,midi_automation_normalized_value(a,*b,event.curve_begin));
                }else if(stop>start&&(a.data2!=b->data2||a.bend)){
                    event.end=time.to_samples(tick(stop));
                    event.from=from;event.to=to;event.bend=value(.5*(start+stop))-.5*(from+to);
                }
                lane.push_back(event);
                if(lane.size()>8192)throw std::invalid_argument("MIDI playback supports 8192 channel events per track");
                if(stop==end)break;
                start=stop;
            }
        }
    }
}
}
std::vector<std::vector<PlaybackMidiEvent>> compile_midi_events(const Project& p,std::span<const Id> tracks){
    const Timeline time(p.time,p.sample_rate);std::vector<std::vector<PlaybackMidiEvent>> result(tracks.size());
    for(const auto& c:p.clips)if(c.midi&&!c.muted){const auto& m=*c.midi;const auto at=std::find(tracks.begin(),tracks.end(),c.track);if(at==tracks.end())throw std::invalid_argument("missing MIDI event track");auto& lane=result[static_cast<std::size_t>(at-tracks.begin())];const auto first=lane.size();
        std::set<MidiAutomationKey> shaped;
        for(const auto& e:m.events)if(e.control_x&&e.kind!=2)shaped.insert(midi_automation_key(e));
        for(const auto& e:m.events)if(!shaped.contains(midi_automation_key(e))&&!(e.kind==2&&continuous_cc(e.data1))&&e.start>=m.source_offset&&e.start<=m.source_offset+m.length)lane.push_back({time.to_samples(m.start+e.start-m.source_offset),{0,static_cast<MidiKind>(e.kind),static_cast<std::uint8_t>(e.channel),static_cast<std::uint8_t>(e.data1),static_cast<std::uint8_t>(e.data2)},e.start==m.source_offset?3U:1U});
        if(m.source_offset){std::vector<MidiChannelEvent> latest;for(const auto& event:m.events)if(event.start<m.source_offset&&!shaped.contains(midi_automation_key(event))&&!(event.kind==2&&continuous_cc(event.data1))){const auto value_at=std::find_if(latest.begin(),latest.end(),[&](const auto& value){return value.kind==event.kind&&value.channel==event.channel&&((event.kind!=2&&event.kind!=6)||value.data1==event.data1);});if(value_at==latest.end())latest.push_back(event);else if(event.start>=value_at->start)*value_at=event;}for(const auto& e:latest)lane.insert(lane.begin()+static_cast<std::ptrdiff_t>(first),{time.to_samples(m.start),{0,static_cast<MidiKind>(e.kind),static_cast<std::uint8_t>(e.channel),static_cast<std::uint8_t>(e.data1),static_cast<std::uint8_t>(e.data2)},3U});}
        compile_cc(m,shaped,p.time,time,lane);
        // Release sustain at each clip boundary; a split therefore cannot hang a voice.
        std::array<bool,16> channels{},bend{};for(const auto& e:m.events){if(e.kind==2&&e.data1==64)channels[static_cast<std::size_t>(e.channel)]=true;if(e.kind==5)bend[static_cast<std::size_t>(e.channel)]=true;}
        for(std::size_t ch=0;ch<channels.size();++ch)if(channels[ch])lane.push_back({time.to_samples(m.start+m.length),{0,MidiKind::cc,static_cast<std::uint8_t>(ch),64,0},2U});
        for(std::size_t ch=0;ch<bend.size();++ch)if(bend[ch])lane.push_back({time.to_samples(m.start+m.length),{0,MidiKind::pitch_bend,static_cast<std::uint8_t>(ch),0,64},2U});
        for(std::size_t i=first;i<lane.size();++i)lane[i].smart_arranger_enabled=c.smart_arranger_enabled&&!m.riff_adapt_enabled;
    }
    for(const auto& lane:result){MidiPlayback check;check.prepare({},lane);}return result;
}
void MidiPlayback::prepare(std::vector<PlaybackMidiNote> notes,std::vector<PlaybackMidiEvent> controls){
    controller_overridden_=false;
    if(notes.size()>max_project_midi_notes)throw std::invalid_argument("MIDI playback supports 32768 notes per track");
    for(const auto& n:notes)if(n.start<0||n.end<=n.start||n.end>max_sample||n.channel>15||n.pitch>127||n.velocity<1||n.velocity>127)throw std::invalid_argument("invalid playback MIDI note");
    has_momentary_=false;has_service_=std::ranges::any_of(notes,[](const auto& note){return note.service;});latches_.clear();
    std::array<std::vector<const PlaybackMidiNote*>,16> moments;
    for(const auto& n:notes){
        if(n.role==NoteRole::music)continue;
        if(n.lane<0||n.lane>=max_articulation_lanes)throw std::invalid_argument("invalid articulation lane");
        if(n.role==NoteRole::latch){
            const auto idx=static_cast<std::size_t>(n.lane)*16+n.channel;
            if(latches_.size()<=idx)latches_.resize(idx+1);
            latches_[idx].push_back(n);
        }else if(n.role==NoteRole::momentary){has_momentary_=true;moments[n.channel].push_back(&n);}
    }
    for(auto& lane:latches_){
        std::stable_sort(lane.begin(),lane.end(),[](const auto& a,const auto& b){return a.start<b.start;});
        auto write=lane.begin();
        for(const auto& n:lane){
            if(write!=lane.begin()&&(write-1)->start==n.start)--write;
            *write++=n;
        }
        lane.erase(write,lane.end());
    }
    // Momentary lanes may be independent UI rows while using the same physical
    // keyswitch channel. Touching/overlapping holds cannot restore a latch
    // prematurely. Resolve the current authored latch only when the union ends.
    std::vector<std::pair<std::size_t,PlaybackMidiNote>> restores;
    auto active_latch=[&](std::size_t index,Sample at)->const PlaybackMidiNote*{
        if(index>=latches_.size())return nullptr;
        const auto& lane=latches_[index];
        const auto next=std::upper_bound(lane.begin(),lane.end(),at,[](Sample sample,const auto& n){return sample<n.start;});
        return next!=lane.begin()&&at<(next-1)->latch_until?&*(next-1):nullptr;
    };
    for(std::size_t channel=0;channel<moments.size();++channel){
        auto& holds=moments[channel];
        std::sort(holds.begin(),holds.end(),[](const auto* a,const auto* b){return a->start<b->start;});
        for(std::size_t i=0;i<holds.size();){
            auto end=holds[i]->end;
            std::bitset<max_articulation_lanes> affected;
            affected.set(static_cast<std::size_t>(holds[i++]->lane));
            while(i<holds.size()&&holds[i]->start<=end){affected.set(static_cast<std::size_t>(holds[i]->lane));end=std::max(end,holds[i++]->end);}
            std::bitset<max_articulation_lanes> restored;
            for(std::size_t lane=0;lane<affected.size();++lane)if(affected.test(lane)){
                auto scope=lane;
                auto index=scope*16+channel;
                auto* latch=active_latch(index,end);
                // Imported/manual momentary-only rows may have no persistent
                // switch of their own. Find the most recent active latch on
                // the same physical channel (explicit switch-channel lanes
                // can be distinct from the default lane). Prefer lane 0 only
                // for equal-time ties; never restore a different MIDI channel.
                // Lane zero can still hold the clip default while another
                // row has since selected a different latch on this channel.
                if(!latch||lane==0){
                    bool tied=false;
                    for(std::size_t candidateScope=0;candidateScope<affected.size();++candidateScope){
                        const auto candidateIndex=candidateScope*16+channel;
                        const auto* candidate=active_latch(candidateIndex,end);
                        if(!candidate)continue;
                        if(!latch||candidate->start>latch->start){latch=candidate;scope=candidateScope;index=candidateIndex;tied=false;}
                        else if(candidate->start==latch->start&&scope!=0)tied=true;
                    }
                    if(tied)latch=nullptr;
                }
                if(!latch||restored.test(scope))continue;
                restored.set(scope);
                // An authored switch at this exact boundary already restores.
                if(latch->start==end)continue;
                auto pulse=*latch;
                pulse.start=end;
                pulse.end=end+std::min(latch->end-latch->start,std::min(latch->latch_until,max_sample)-end);
                if(pulse.end>pulse.start)restores.emplace_back(index,pulse);
            }
        }
    }
    for(const auto& [index,pulse]:restores)latches_[index].push_back(pulse);
    for(auto& lane:latches_)std::stable_sort(lane.begin(),lane.end(),[](const auto& a,const auto& b){return a.start<b.start;});
    // Compact sparse channel/lane groups off RT, keeping deterministic order.
    std::erase_if(latches_,[](const auto& lane){return lane.empty();});
    // Keep the existing scheduler state/event bound even when a lane uses multiple channels.
    if(latches_.size()>max_articulation_lanes)throw std::invalid_argument("too many independent articulation lanes/channels");
    std::erase_if(notes,[](const auto& n){return n.role==NoteRole::latch;});
    std::sort(notes.begin(),notes.end(),[](const auto& a,const auto& b){if(a.channel!=b.channel)return a.channel<b.channel;if(a.pitch!=b.pitch)return a.pitch<b.pitch;return a.start<b.start;});
    notes_.clear();events_.clear();
    for(const auto& n:notes){if(!notes_.empty()){auto& last=notes_.back();if(last.channel==n.channel&&last.pitch==n.pitch&&n.start<last.end){last.end=std::max(last.end,n.end);continue;}}notes_.push_back(n);}
    std::stable_sort(notes_.begin(),notes_.end(),[](const auto& a,const auto& b){
        return a.start!=b.start?a.start<b.start:a.role>b.role;
    });
    chase_leaves_=1;while(chase_leaves_<notes_.size())chase_leaves_*=2;chase_ends_.assign(2*chase_leaves_,0);
    for(std::size_t i=0;i<notes_.size();++i)chase_ends_[chase_leaves_+i]=notes_[i].end;
    for(std::size_t i=chase_leaves_-1;i>0;--i)chase_ends_[i]=std::max(chase_ends_[2*i],chase_ends_[2*i+1]);
    for(const auto& n:notes_){events_.push_back({n.start,{0,MidiKind::note_on,n.channel,n.pitch,n.velocity}});events_.push_back({n.end,{0,MidiKind::note_off,n.channel,n.pitch,0}});}
    std::stable_sort(events_.begin(),events_.end(),[](const auto& a,const auto& b){if(a.sample!=b.sample)return a.sample<b.sample;return a.midi.kind<b.midi.kind;});
    int active=0;for(const auto& e:events_){active+=e.midi.kind==MidiKind::note_on?1:-1;if(active>128)throw std::invalid_argument("MIDI playback supports 128 simultaneous notes per track");}
    if(controls.size()>8192)throw std::invalid_argument("MIDI playback supports 8192 channel events per track");
    controls_=std::move(controls);std::stable_sort(controls_.begin(),controls_.end(),[](const auto& a,const auto& b){return a.sample!=b.sample?a.sample<b.sample:a.order<b.order;});control_keys_.clear();
    for(const auto& e:controls_){if(e.sample<0||e.sample>max_sample||e.event.kind<MidiKind::cc||e.event.kind>MidiKind::poly_pressure||e.event.channel>15||e.event.data1>127||e.event.data2>127)throw std::invalid_argument("invalid MIDI playback channel event");const auto key=static_cast<std::uint16_t>((static_cast<int>(e.event.kind)*16+e.event.channel)*128+((e.event.kind==MidiKind::cc||e.event.kind==MidiKind::poly_pressure)?e.event.data1:0));if(std::find(control_keys_.begin(),control_keys_.end(),key)==control_keys_.end())control_keys_.push_back(key);}
    if(control_keys_.size()>64)throw std::invalid_argument("MIDI playback supports 64 distinct channel controls per track");
    control_lanes_.assign(control_keys_.size(),{});for(const auto& e:controls_){const auto key=static_cast<std::uint16_t>((static_cast<int>(e.event.kind)*16+e.event.channel)*128+((e.event.kind==MidiKind::cc||e.event.kind==MidiKind::poly_pressure)?e.event.data1:0));const auto at=std::find(control_keys_.begin(),control_keys_.end(),key)-control_keys_.begin();control_lanes_[static_cast<std::size_t>(at)].push_back(e);}
    forget();cursor_=0;control_cursor_=0;
}
bool MidiPlayback::preview_conflict(Sample begin,Sample end) const noexcept{
    if(begin>=end)return false;
    // A real controller point, active interpolation, or held latch pulse
    // conflicts. A controller elsewhere in the project is not a conflict.
    for(const auto& lane:control_lanes_){
        const auto next=std::lower_bound(lane.begin(),lane.end(),begin,[](const auto& event,Sample sample){return event.sample<sample;});
        if(next!=lane.end()&&next->sample<end)return true;
        if(next!=lane.begin()&&(next-1)->end>=begin&&(next-1)->end>(next-1)->sample)return true;
    }
    for(const auto& lane:latches_){
        const auto next=std::lower_bound(lane.begin(),lane.end(),begin,[](const auto& note,Sample sample){return note.start<sample;});
        if(next!=lane.end()&&next->start<end)return true;
        if(next!=lane.begin()&&std::min((next-1)->end,(next-1)->latch_until)>=begin)return true;
    }
    for(std::size_t i=0;i<switch_count_;++i)if(switches_[i].down&&switches_[i].end>=begin)return true;
    // Any interval starting strictly before end and ending at or after begin (including a boundary Note Off)
    // conflicts, including an already held note. O(log n), no callback copies.
    const auto at=std::lower_bound(notes_.begin(),notes_.end(),end,[](const auto& note,Sample sample){return note.start<sample;});
    auto left=chase_leaves_,right=left+static_cast<std::size_t>(at-notes_.begin());
    while(left<right){
        if(left&1u){if(chase_ends_[left]>=begin)return true;++left;}
        if(right&1u){--right;if(chase_ends_[right]>=begin)return true;}
        left/=2;right/=2;
    }
    return false;
}
bool MidiPlayback::emit(processing::MidiEvent e,processing::MidiBuffer& buffer) noexcept{
    const auto key=static_cast<std::uint16_t>(e.channel*128+e.data1);
    const auto active_end=active_.begin()+static_cast<std::ptrdiff_t>(active_count_);
    // Discontinuity already released these keys. Do not duplicate scheduled
    // offs at the new head (or consume capacity needed for 128 chased ons).
    if(e.kind==MidiKind::note_off&&std::find(active_.begin(),active_end,key)==active_end)return true;
    if(!buffer.push(e))return false;
    if(e.kind==MidiKind::note_on){if(active_count_==active_.size())return false;active_[active_count_++]=key;}
    else if(e.kind==MidiKind::note_off){auto it=std::find(active_.begin(),active_.begin()+static_cast<std::ptrdiff_t>(active_count_),key);if(it!=active_.begin()+static_cast<std::ptrdiff_t>(active_count_)){*it=active_[--active_count_];}}
    return true;
}
namespace {
processing::MidiEvent control_at(const PlaybackMidiEvent& point,Sample position) noexcept {
    auto result=point.event;
    if(point.end>point.sample){
        const auto x=static_cast<double>(std::min(position,point.end)-point.sample)/(point.end-point.sample);
        if(point.control_x)encode_control(result,automation_bezier(point.from,point.to,point.bend,point.control_x,
            point.curve_begin+x*point.curve_width));
        else result.data2=static_cast<std::uint8_t>(cc_curve(point.from,point.to,point.bend,x)+.5);
    }
    return result;
}
processing::MidiEvent chase_control(std::uint16_t key,std::span<const PlaybackMidiEvent> values,
                                   Sample position,bool playing) noexcept {
    const auto kind=static_cast<MidiKind>(key/128/16);
    const auto channel=static_cast<std::uint8_t>(key/128%16),number=static_cast<std::uint8_t>(key%128);
    processing::MidiEvent state{0,kind,channel,number,0};
    if(kind==MidiKind::pitch_bend){state.data1=0;state.data2=64;}
    else if(kind==MidiKind::cc){if(number==7)state.data2=100;else if(number==11)state.data2=127;else if(number==10)state.data2=64;}
    if(playing){
        const auto at=std::lower_bound(values.begin(),values.end(),position,[](const auto& e,Sample sample){return e.sample<sample;});
        if(at!=values.begin()){state=control_at(*(at-1),position);state.offset=0;}
    }
    return state;
}
}
bool MidiPlayback::restore_preview_controls(const MidiPlayback& preview,Sample position,std::uint32_t offset,processing::MidiBuffer& buffer) noexcept {
    for(std::size_t lane=0;lane<control_lanes_.size();++lane){
        if(std::find(preview.control_keys_.begin(),preview.control_keys_.end(),control_keys_[lane])==preview.control_keys_.end())continue;
        const auto& points=control_lanes_[lane];
        if(points.empty()||points.front().sample>=position)continue;
        auto event=chase_control(control_keys_[lane],points,position,true);
        event.offset=offset;if(!buffer.push(event))return false;
    }
    // Reassert a known previously authored latch, with the original pulse
    // duration. Never guess a default for unidentified raw keyswitch notes.
    // The timeline's own switch scheduler releases the restored pulse.
    if(!preview.has_service_&&!preview.has_momentary_&&preview.latches_.empty())return true;
    for(std::size_t i=0;was_playing_&&!notes_changed_&&position-offset==expected_&&i<switch_count_&&i<latches_.size();++i){
        auto& state=switches_[i];
        const auto& lane=latches_[i];
        if(state.down)continue;
        const auto next=std::lower_bound(lane.begin(),lane.end(),position,[](const auto& note,Sample sample){return note.start<sample;});
        if(next==lane.begin()||(next!=lane.end()&&next->start==position))continue;
        const auto& previous=*(next-1);
        if(!buffer.push({offset,MidiKind::note_on,previous.channel,previous.pitch,previous.velocity}))return false;
        state.pitch=previous.pitch;state.channel=previous.channel;state.down=true;
        state.end=position+std::min(previous.end-previous.start,max_sample-position);
    }
    return true;
}
void MidiPlayback::swap_schedule(MidiPlayback& prepared, bool notes_changed, bool controls_changed) noexcept {
    if(notes_changed){
        swap_note_tables(prepared);
        chase_ends_.swap(prepared.chase_ends_);
        std::swap(chase_leaves_,prepared.chase_leaves_);
        notes_changed_=true;
    }
    if(controls_changed){
        if(!controls_changed_){
            previous_control_count_=control_keys_.size();
            for(std::size_t i=0;i<previous_control_count_;++i){
                const auto key=control_keys_[i];
                previous_controls_[i]={key,chase_control(key,control_lanes_[i],expected_,was_playing_)};
            }
        }
        controls_.swap(prepared.controls_);
        control_keys_.swap(prepared.control_keys_);
        control_lanes_.swap(prepared.control_lanes_);
        controls_changed_=true;
    }
}
// A new latch supersedes the previous latch. Its state survives
// its short pulse. A discontinuity must chase it even after Note Off.
bool MidiPlayback::render_switches(Sample pos,std::uint32_t frames,bool playing,bool reset,processing::MidiBuffer& out) noexcept {
    auto render_lane=[&](SwitchState& state,std::span<const PlaybackMidiNote> lane){
        auto release=[&](Sample at){
            if(!state.down)return true;
            if(!out.push({static_cast<std::uint32_t>(at-pos),MidiKind::note_off,state.channel,state.pitch,0}))return false;
            state.down=false;
            return true;
        };
        auto press=[&](const PlaybackMidiNote& n,Sample at){
            if(!release(at)||!out.push({static_cast<std::uint32_t>(at-pos),MidiKind::note_on,n.channel,n.pitch,n.velocity}))return false;
            state.pitch=n.pitch;state.channel=n.channel;state.down=true;
            state.end=std::min(n.latch_until,at+(n.end-n.start));
            return true;
        };
        if(reset){
            state={};
            const auto it=std::ranges::lower_bound(lane,pos,{},&PlaybackMidiNote::start);
            state.cursor=static_cast<std::size_t>(it-lane.begin());
            if(playing&&it!=lane.begin()&&pos<(it-1)->latch_until&&(it==lane.end()||it->start!=pos))
                if(!press(*(it-1),pos))return false;
        }
        if(!playing)return true;
        while(state.cursor<lane.size()&&lane[state.cursor].start<pos+frames){
            const auto& n=lane[state.cursor++];
            if(state.down&&state.end<=n.start&&!release(state.end))return false;
            if(!press(n,n.start))return false;
        }
        return !state.down||state.end>=pos+frames||release(state.end);
    };
    // A changed schedule may reorder compact groups. Release old held pulses
    // before chasing the new table; steady-state visits only active groups.
    if(reset){
        for(std::size_t i=0;i<switch_count_;++i){
            auto& state=switches_[i];
            if(state.down){if(!out.push({0,MidiKind::note_off,state.channel,state.pitch,0}))return false;state.down=false;}
        }
        for(std::size_t i=0;i<switch_count_;++i)switches_[i]={};
        switch_count_=0;
    }
    for(std::size_t i=0;i<latches_.size();++i){
        if(reset)switch_count_=i+1;
        if(!render_lane(switches_[i],latches_[i]))return false;
    }
    switch_count_=latches_.size();
    return true;
}
bool MidiPlayback::render(Sample position,std::uint32_t frames,bool playing,processing::MidiBuffer& buffer,bool reset_preview_controls,bool preview_owns_controls,const MidiRecorder* write,Sample capture_position,int channel_override) noexcept{
    const auto ingress=buffer.size;
    const bool discontinuity=position!=expected_||playing!=was_playing_;
    bool ok=true;
    const bool writeActive=playing&&write&&write->controller_active(capture_position);
    const auto push_control=[&](processing::MidiEvent event){return write&&playing&&write->owns_controller(event,capture_position+event.offset,channel_override)?true:buffer.push(event);};
    if(writeActive&&(!controller_overridden_||discontinuity))ok=buffer.push(write->controller_value(channel_override));
    if(playing&&controller_overridden_&&!writeActive&&write&&write->controller_write()){
        for(std::size_t lane=0;lane<control_lanes_.size()&&ok;++lane)if(!control_lanes_[lane].empty()&&write->controller_write()->matches(control_lanes_[lane].front().event,channel_override)){
            const auto& points=control_lanes_[lane];const auto next=std::upper_bound(points.begin(),points.end(),position,[](Sample t,const auto& e){return t<e.sample;});
            if(next!=points.begin())ok=buffer.push(control_at(*(next-1),position));else ok=buffer.push(chase_control(control_keys_[lane],points,position,true));
        }
    }
    controller_overridden_=writeActive;
    std::array<const PlaybackMidiNote*,128> chased;
    std::size_t chase_count{};
    if((discontinuity||notes_changed_)&&playing&&!notes_.empty()){
        struct Range{std::size_t node{},begin{},end{};};
        std::array<Range,32> stack{};
        std::size_t size=1;
        stack[0]={1,0,chase_leaves_};
        while(size){
            const auto r=stack[--size];
            if(r.begin>=notes_.size()||notes_[r.begin].start>=position||chase_ends_[r.node]<=position)continue;
            if(r.end-r.begin==1)chased[chase_count++]=&notes_[r.begin];
            else {
                const auto mid=(r.begin+r.end)/2;
                stack[size++]={r.node*2+1,mid,r.end};stack[size++]={r.node*2,r.begin,mid};
            }
        }
    }
    if(discontinuity||notes_changed_){
        std::bitset<2048> keep;
        if(!discontinuity)for(std::size_t i=0;i<chase_count;++i)if(chased[i]->role!=NoteRole::momentary||latches_.empty())keep.set(chased[i]->channel*128+chased[i]->pitch);
        for(std::size_t i=active_count_;i>0&&ok;--i){
            const auto key=active_[i-1];
            if(!keep.test(key))ok=emit({0,MidiKind::note_off,static_cast<std::uint8_t>(key/128),static_cast<std::uint8_t>(key%128),0},buffer);
        }
        cursor_=static_cast<std::size_t>(std::lower_bound(events_.begin(),events_.end(),position,[](const Event& e,Sample s){return e.sample<s;})-events_.begin());
    }
    if(discontinuity||controls_changed_){
        const auto previous=std::span(previous_controls_).first(previous_control_count_);
        for(const auto& [key,old]:previous){
            if(ok&&std::find(control_keys_.begin(),control_keys_.end(),key)==control_keys_.end()){
                const auto reset=chase_control(key,{},0,false);
                if(old!=reset)ok=push_control(reset);
            }
        }
        // Preview owns this gap; don't overwrite its first CC/Bend with
        // a timeline seek chase or a default for a controller in a future clip.
        for(std::size_t lane=0;lane<control_keys_.size()&&ok&&!preview_owns_controls;++lane){
            const auto key=control_keys_[lane];
            const auto& points=control_lanes_[lane];
            const auto& first=points.front();
            if(first.event.kind==MidiKind::cc&&continuous_cc(first.event.data1)&&!reset_preview_controls){
                // Keep the last value on stop/pause. A manual stopped seek
                // includes nodes exactly under the cursor, unlike playing
                // where the event loop below delivers those nodes itself.
                if(!playing){
                    if(was_playing_||position<first.sample)continue;
                    const auto next=std::upper_bound(points.begin(),points.end(),position,
                        [](Sample t,const auto& point){return t<point.sample;});
                    ok=push_control(control_at(*(next-1),position));
                    continue;
                }
                const auto next=std::lower_bound(points.begin(),points.end(),position,
                    [](const auto& point,Sample t){return point.sample<t;});
                if(next!=points.end()&&next->sample==position)continue;
            }
            const auto state=chase_control(key,points,position,playing);
            if(discontinuity){ok=push_control(state);continue;}
            const auto old=std::find_if(previous.begin(),previous.end(),[key](const auto& value){return value.first==key;});
            if(state!=(old!=previous.end()?old->second:chase_control(key,{},0,false)))ok=push_control(state);
        }
        control_cursor_=static_cast<std::size_t>(std::lower_bound(controls_.begin(),controls_.end(),position,[](const auto& e,Sample s){return e.sample<s;})-controls_.begin());
    }
    if(ok&&(!latches_.empty()||switch_count_))
        ok=render_switches(position,frames,playing,discontinuity||notes_changed_,buffer);
    auto chase=[&](const PlaybackMidiNote& n){
        const auto key=static_cast<std::uint16_t>(n.channel*128+n.pitch);
        const auto end=active_.begin()+static_cast<std::ptrdiff_t>(active_count_);
        if(std::find(active_.begin(),end,key)==end)ok=emit({0,MidiKind::note_on,n.channel,n.pitch,n.velocity},buffer);
    };
    std::size_t note_budget=processing::event_capacity;
    if(chase_count&&has_momentary_){
        for(std::size_t i=0;i<chase_count&&ok;++i)
            if(chased[i]->role==NoteRole::momentary)chase(*chased[i]);
        // A switch exactly on a seek boundary precedes resumed music too.
        while(ok&&frames&&cursor_<events_.size()&&events_[cursor_].sample==position){
            if(!note_budget--){ok=false;break;}
            ok=emit(events_[cursor_++].midi,buffer);
        }
    }
    for(std::size_t i=0;i<chase_count&&ok;++i)
        if(chased[i]->role==NoteRole::music)chase(*chased[i]);
    notes_changed_=controls_changed_=false;
    previous_control_count_=0;
    if(playing&&ok){
        while(cursor_<events_.size()&&events_[cursor_].sample<position+frames){
            if(!note_budget--){ok=false;break;}
            auto e=events_[cursor_++];e.midi.offset=static_cast<std::uint32_t>(e.sample-position);
            if(!emit(e.midi,buffer)){ok=false;break;}
        }
    }
    if(playing&&ok){std::size_t budget=processing::event_capacity;while(control_cursor_<controls_.size()&&controls_[control_cursor_].sample<position+frames){if(!budget--){ok=false;break;}auto e=controls_[control_cursor_++];e.event.offset=static_cast<std::uint32_t>(e.sample-position);if(!push_control(e.event)){ok=false;break;}}}
    // Sample active curves only. Authored events and note-offs have priority.
    // Bound the extra messages per block and per VST3 parameter queue.
    if(playing&&ok&&frames&&!control_lanes_.empty()){
        const auto steps=std::min<std::size_t>({8,(frames+127u)/128u,
            (processing::event_capacity-buffer.size)/control_lanes_.size()});
        for(const auto& lane:control_lanes_){
            if(lane.empty())continue;
            for(std::size_t i=0;i<steps;++i){
                const auto offset=static_cast<std::uint32_t>((i+1)*frames/steps-1);
                const Sample sample=position+offset;
                const auto next=std::upper_bound(lane.begin(),lane.end(),sample,
                    [](Sample t,const auto& e){return t<e.sample;});
                if(next==lane.begin())continue;
                const auto& point=*(next-1);
                if(!point.end||sample==point.sample||point.end<position)continue;
                const auto prior=i?position+static_cast<Sample>(i*frames/steps)-1:position-1;
                auto event=control_at(point,sample);
                if(event==control_at(point,std::max(prior,point.sample)))continue;
                event.offset=offset;
                push_control(event);
            }
        }
    }
    // Stable offset order: chasing controllers were appended before chased notes.
    const auto priority=[](MidiKind kind){return kind==MidiKind::note_off?0:kind==MidiKind::note_on?2:1;};
    for(std::size_t i=ingress+1;i<buffer.size;++i){const auto item=buffer.events[i];auto j=i;while(j>ingress&&(buffer.events[j-1].offset>item.offset||(buffer.events[j-1].offset==item.offset&&priority(buffer.events[j-1].kind)>priority(item.kind)))){buffer.events[j]=buffer.events[j-1];--j;}buffer.events[j]=item;}
    // Merge timeline events with ingress by offset, preserving the driver order.
    for(std::size_t i=1;i<buffer.size;++i){const auto item=buffer.events[i];auto j=i;while(j&&buffer.events[j-1].offset>item.offset){buffer.events[j]=buffer.events[j-1];--j;}buffer.events[j]=item;}
    expected_=playing?position+frames:position;was_playing_=playing;
    if(!ok){if(!latches_.empty()||switch_count_)expected_=-1;control_cursor_=static_cast<std::size_t>(std::lower_bound(controls_.begin(),controls_.end(),expected_,[](const auto& e,Sample s){return e.sample<s;})-controls_.begin());active_count_=0;cursor_=static_cast<std::size_t>(std::lower_bound(events_.begin(),events_.end(),expected_,[](const Event& e,Sample s){return e.sample<s;})-events_.begin());}
    return ok;
}
}
