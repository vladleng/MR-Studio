#include <tuple>
#include <mrs/smart_voicing.hpp>
#include <mrs/musical.hpp>

#include "HarmonicFunction.h"
#include "VoicingStrategy.h"
#include "VoiceLeading.h"
#include "LiveReharmonizer.h"

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace mrs::audio {
namespace {
namespace hw = smartvoicing::harmony;
static_assert(static_cast<int>(SmartVoicingType::cluster) == static_cast<int>(hw::VoicingType::cluster));
static_assert(static_cast<int>(SmartVoicingTension::rich) == static_cast<int>(hw::TensionLevel::rich));

int fifths(int pitch) { return (pitch * 7) % 12; }

hw::NormalizedChord normalize(const std::optional<ChordHarmony>& chord) {
    hw::ChordContext source;
    if (!chord) return hw::normalizeChord(source);
    source.available = source.defined = true;
    source.root = fifths(chord->root);
    source.bass = fifths(chord->bass.value_or(chord->root));
    constexpr std::array<std::uint8_t,24> degrees{
        1,0,2,3,3,4,5,5,5,6,7,7,0,9,9,9,0,11,11,0,13,13,0,0
    };
    for (std::size_t i = 0; i < degrees.size(); ++i) {
        if (!(chord->intervals & (1u << i))) continue;
        auto& value = source.intervals.values[i % 12];
        // ARA has one degree per pitch class. Retain the structural third
        // when an enharmonic extension shares the same pitch class.
        if (!value) value = degrees[i] ? degrees[i] : std::uint8_t{0xff};
    }
    if (source.intervals.values[6] == 5 && source.intervals.values[3] == 3 &&
        source.intervals.values[9] == 6 && !source.intervals.values[7] &&
        !source.intervals.values[10] && !source.intervals.values[11])
        source.intervals.values[9] = 7; // diminished seventh
    auto result = hw::normalizeChord(source);
    if (chord->intervals & (1u << 15)) {
        result.extensions |= hw::flag(hw::ChordExtension::ninth);
        result.alterations |= hw::flag(hw::ChordAlteration::sharpNinth);
    }
    return result;
}

hw::NormalizedKey normalize_key(const std::optional<SmartVoicingKey>& key) {
    hw::KeyContext source;
    if (!key) return hw::normalizeKey(source);
    if (key->root < 0 || key->root >= 12 || !(key->intervals & 1u) || key->intervals >= 4096)
        throw std::invalid_argument("Invalid Smart Voicing key");
    source.available = source.defined = true;
    source.root = fifths(key->root);
    for (std::size_t i = 0; i < source.intervals.values.size(); ++i)
        if (key->intervals & (1u << i)) source.intervals.values[i] = 0xffu;
    return hw::normalizeKey(source);
}

void validate_settings(const SmartVoicingSettings& settings) {
    if (settings.type < SmartVoicingType::closed || settings.type > SmartVoicingType::cluster ||
        settings.tension < SmartVoicingTension::clean || settings.tension > SmartVoicingTension::rich)
        throw std::invalid_argument("Invalid Smart Voicing settings");
}

// Shared Harma Waves adapter. Keep the upstream core intact: when no key is
// specified, the known next chord can supply a LOCAL hypothesis only if the
// existing functional analyser confirms the resolution. Never change project key.
hw::VoicingContext harmonic_context(const LiveVoicingTimeline::Harmony& harmony,
                                     hw::NormalizedKey key,int melody=-1) {
    hw::VoicingContext context;
    context.chord=normalize(harmony.chord);
    const auto future=normalize(harmony.next);
    if(!key.valid && future.valid){
        const auto quality=future.quality;
        const bool minor=quality==hw::ChordQuality::minor||quality==hw::ChordQuality::halfDiminished||
                         quality==hw::ChordQuality::diminished;
        const bool major=quality==hw::ChordQuality::major||quality==hw::ChordQuality::dominant||
                         quality==hw::ChordQuality::augmented;
        if(minor||major){
            constexpr std::uint16_t major_mask=0xAB5,minor_mask=0x5AD;
            const auto local=normalize_key(SmartVoicingKey{future.rootPitchClass,minor?minor_mask:major_mask});
            if(hw::analyzeHarmonicFunction(context.chord,local,future).dominantResolutionConfirmed)
                key=local;
        }
    }
    context.key=key;
    context.harmonic=future.valid?hw::analyzeHarmonicFunction(context.chord,key,future)
                                 :hw::analyzeHarmonicFunction(context.chord,key);
    context.tension=hw::buildTensionPolicy(context.chord,key,context.harmonic,melody);
    return context;
}

hw::VoiceOutput voice(int melody, const LiveVoicingTimeline::Harmony& harmony,
                      const SmartVoicingSettings& settings, const hw::NormalizedKey& key,
                      hw::VoiceLeadingState& history) {
    auto context=harmonic_context(harmony,key.valid?key:normalize_key(harmony.key),melody);
    context.tensionLevel=static_cast<hw::TensionLevel>(settings.tension);
    context.voiceLeading = &history;
    auto output = hw::buildVoicing(melody,static_cast<hw::VoicingType>(settings.type),context);
    history.commit(output);
    return output;
}
}

BassDegree bass_context_degree(const LiveVoicingTimeline::Harmony& harmony,int pitch,
                               const std::optional<SmartVoicingKey>& key,int minimum_pitch,
                               bool chromatic,int tessitura,bool root_chromatic) noexcept {
    if(pitch<0||pitch>127)return {};
    const auto& chord=harmony.chord;
    const auto& active_key=key?key:harmony.key;
    // The bridge and scheduler are non-RT. This analysis uses only fixed-size
    // value objects; no allocation, IO or modification of the stored notes.
    const bool key_valid=active_key&&active_key->root>=0&&active_key->root<12&&
                         (active_key->intervals&1u)&&active_key->intervals<4096;
    const auto context=harmonic_context(harmony,normalize_key(key_valid?active_key:std::nullopt));
    const auto& policy=context.tension;
    constexpr const char* labels[]{"1","♭9","2","♯9","3","4","♯11","5","♭13","6","","7"};
    constexpr const char* chromatic_labels[]{"","♭2","","♯2","","","♯4","","♭6","","♭7",""};
    constexpr int extensions[]{0,13,14,15,0,17,18,0,20,21,0,0};
    const int pc=pitch%12,root=chord?chord->root:0;
    const auto has=[&](int n){return chord && (chord->intervals&(1u<<n));};
    const bool minor=has(3)&&!has(4);
    const bool dim7=minor&&has(6)&&has(9)&&!has(10)&&!has(11);
    int interval=pc;
    BassRole role=BassRole::plain;
    const bool black_key=chromatic_labels[pc][0]!='\0';
    const char* label=labels[pc];
    switch(pc){
        case 1:case 3:case 6:case 8:case 10:
            if(extensions[pc]&&has(extensions[pc]))
                role=BassRole::alteration;
            else{
                if(!chromatic&&!root_chromatic)return {};
                label=chromatic_labels[pc];
            }
            break;
        case 4:if(minor)interval=3;break;
        case 7:if(!has(7))interval=has(6)?6:has(8)?8:7;break;
        case 11:interval=dim7?9:has(10)?10:11;break;
        default:break;
    }
    if(!black_key){
        if(has(interval)&&!(pc==9&&dim7))role=BassRole::core;
        else if(extensions[pc]&&has(extensions[pc]))role=BassRole::extension;
        else if(chord){
            // Preserve a natural extension alongside its altered counterpart.
            const bool altered=(pc==2&&(has(13)||has(15)))||(pc==5&&has(18))||(pc==9&&has(20));
            if(!altered){
                using Profile=hw::FunctionalTensionProfile;
                using Role=hw::TensionRole;
                // Bass maps a performed degree, not a generated harmony voice:
                // keep 1/3/5/7 and explicit extensions above all inferred colour.
                // For 9/13, the same functional policy used by Smart Voicing
                // determines natural vs target-directed altered equivalents.
                const bool colour=pc==2||pc==9;
                if(colour&&policy.resolutionConfirmed&&
                   policy.functionalProfile==Profile::dominantMinorTarget){
                    const auto& natural=policy.tone(pc);
                    const auto& flat=policy.tone(pc-1);
                    if(natural.role==Role::unavailable&&flat.functionallyDirected){
                        interval=pc-1;role=BassRole::alteration;label=pc==2?"♭9":"♭13";
                    }
                }else if(colour&&policy.resolutionConfirmed&&
                         policy.functionalProfile==Profile::dominantMajorTarget){
                    // Confirmed major-like target retains the preferred natural extension.
                }else if(key_valid){
                    const auto in_key=[&](int n){return context.key.hasPitchClass((root+n)%12);};
                    if(!in_key(pc)){
                        if(pc==5&&in_key(6))interval=6;
                        else if(pc>0&&in_key(pc-1))interval=pc-1;
                    }
                }else if(minor&&(pc==9||pc==11))interval=pc-1;
            }
        }
    }
    if(root_chromatic){
        interval=pc;
        role=has(pc)?BassRole::core:extensions[pc]&&has(extensions[pc])?BassRole::extension:BassRole::plain;
        label=black_key?chromatic_labels[pc]:labels[pc];
    }
    // Anchor each input C to the closest chord root at or below it.
    // Only the explicit instrument range folds low notes into playable octaves.
    const int shift=root==0?0:root-12;
    int output=pitch-pc+shift+interval;
    if(minimum_pitch>127||tessitura<-1||tessitura>127)return {};
    if(tessitura>=0){
        // Explicit tessitura anchors the input C1 row to the nearest chord root.
        // Midpoints prefer the lower root; other input octaves keep their offset.
        const int below=(tessitura-root+12)%12;
        const int anchored_root=tessitura-below+(below>6?12:0);
        constexpr int reference_c1=24;
        output=anchored_root+(pitch-pc-reference_c1)+interval;
    }
    // Fold the C anchor once for the entire chromatic octave.
    const int floor=minimum_pitch+(root_chromatic?pc:0);
    if(minimum_pitch>=0&&output<floor)output+=12*((floor-output+11)/12);
    return {output>=0&&output<=127?output:-1,role,label};
}

BassDegree bass_degree(const std::optional<ChordHarmony>& chord,int pitch,
                       const std::optional<SmartVoicingKey>& key,int minimum_pitch,
                       bool chromatic,int tessitura,bool root_chromatic) noexcept {
    return bass_context_degree({chord,{}},pitch,key,minimum_pitch,chromatic,tessitura,root_chromatic);
}

Tick prelisten_start(const Chord& current,const Chord& next,double advance_ticks){
    if(!(advance_ticks>0.)||current.end!=next.start||!chord_harmony(current)||!chord_harmony(next))return current.end;
    return current.end-static_cast<Tick>(std::llround(std::min(advance_ticks,static_cast<double>(current.end-current.start))));
}
namespace {
std::optional<SmartVoicingKey> arranger_key(const Project& project,const Timeline& time,Tick tick) {
    if(project.keys.empty())return {};
    const auto key=key_at_bar(project,time.musical_position(tick).bar).key;
    if(!key)return {};
    constexpr std::uint16_t major_mask=0xAB5,minor_mask=0x5AD;
    return SmartVoicingKey{key->tonic,key->mode==ProjectMode::minor?minor_mask:major_mask};
}
LiveVoicingTimeline::Harmony harmony_at_tick(const Project& project,const Timeline& time,Tick tick,double advance) {
    const auto& chords=project.chords;
    const auto next=std::upper_bound(chords.begin(),chords.end(),tick,
        [](Tick t,const Chord& chord){return t<chord.start;});
    const auto following=next==chords.end()?std::nullopt:chord_harmony(*next);
    if(next==chords.begin()||tick>=std::prev(next)->end)
        return {{},following,arranger_key(project,time,tick)};
    const auto& current=*std::prev(next);
    if(next!=chords.end()&&tick>=prelisten_start(current,*next,advance)){
        const auto future=std::next(next);
        return {following,future==chords.end()?std::nullopt:chord_harmony(*future),
                arranger_key(project,time,next->start)};
    }
    return {chord_harmony(current),following,arranger_key(project,time,tick)};
}
}

LiveVoicingTimeline::Harmony arranger_harmony_at(const Project& project,Tick tick,double advance_ticks) {
    const Timeline timeline(project.time,project.sample_rate);
    return harmony_at_tick(project,timeline,tick,advance_ticks);
}

// Source and destination both use the same Harma Waves functional policy,
 // not inferred chord guesses. The recorded pitch is always the source of truth.
namespace {
int pitch_class(int value){return (value%12+12)%12;}
int nearest_delta(int value){const auto pc=pitch_class(value);return pc>=6?pc-12:pc;}
struct RiffDegreeMap {
    std::array<int,7> pitch{};
    std::array<int,7> priority{};
};
RiffDegreeMap riff_degrees(const LiveVoicingTimeline::Harmony& harmony){
    RiffDegreeMap map;
    // The white-row mapping calls the existing functional analysis, including
    // altered tensions of dominants resolving to minor vs. major.
    constexpr std::array<int,7> white{0,2,4,5,7,9,11};
    constexpr std::array<int,7> priority{8,3,7,2,6,1,5};
    for(std::size_t i=0;i<white.size();++i){
        const auto degree=bass_context_degree(harmony,60+white[i],{},-1,true,-1,false);
        map.pitch[i]=pitch_class(degree.pitch-harmony.chord->root);
        map.priority[i]=priority[i]+(degree.role==BassRole::core?16:degree.role==BassRole::extension?8:0);
    }
    const auto mask=harmony.chord->intervals;
    const auto has=[&](int n){return (mask&(1u<<n))!=0;};
    if(has(13)&&!has(14)){map.pitch[1]=1;map.priority[1]+=8;}
    if(has(15)&&!has(14)&&!has(13)){map.pitch[1]=3;map.priority[1]+=8;}
    if(has(18)&&!has(17)){map.pitch[3]=6;map.priority[3]+=8;}
    if(has(20)&&!has(21)){map.pitch[5]=8;map.priority[5]+=8;}
    if(!has(3)&&!has(4)){
        if(has(2))map.pitch[2]=2;
        else if(has(5))map.pitch[2]=5;
    }
    return map;
}
int riff_note_pitch(int pitch,const LiveVoicingTimeline::Harmony& source,
                    const LiveVoicingTimeline::Harmony& target,const RiffDegreeMap& from,const RiffDegreeMap& to,
                    int floor,bool& structural){
    structural=true;
    if(!source.chord||!target.chord)return pitch;
    const bool unchanged=source.chord==target.chord&&source.key==target.key&&source.next==target.next;
    const auto root=source.chord->root;
    const auto relative=pitch_class(pitch-root);
    int delta=nearest_delta(target.chord->root-root);
    // An explicitly authored slash bass is a separate structural role.
    if(source.chord->bass&&*source.chord->bass!=root&&pitch_class(pitch)==*source.chord->bass&&target.chord->bass){
        delta=nearest_delta(*target.chord->bass-*source.chord->bass);
    }else{
        std::optional<std::size_t> best;
        for(std::size_t i=0;i<from.pitch.size();++i)
            if(from.pitch[i]==relative&&(!best||from.priority[i]>from.priority[*best]))best=i;
        if(best){
            delta+=nearest_delta(to.pitch[*best]-from.pitch[*best]);
        }else{
            structural=false;
            // Keep a chromatic note's exact semitone interval from the
            // nearest uniquely identifiable degree; ambiguous approaches keep
            // their source relative chromatic interval rather than snapping.
            std::optional<std::size_t> near;
            int distance=2;
            bool ambiguous=false;
            for(std::size_t i=0;i<from.pitch.size();++i){
                const int d=std::abs(nearest_delta(relative-from.pitch[i]));
                if(d<distance){distance=d;near=i;ambiguous=false;}
                else if(near&&d==distance&&from.pitch[i]!=from.pitch[*near])ambiguous=true;
            }
            if(near&&!ambiguous)delta+=nearest_delta(to.pitch[*near]-from.pitch[*near]);
        }
    }
    if(unchanged)return pitch;
    int result=pitch+delta;
    while(result<std::max(0,floor))result+=12;
    while(result>127)result-=12;
    return result;
}
}
std::vector<SourceChordMarker> capture_riff_source_chords(const Project& project,const MidiClip& clip,
    double advance_ticks,const std::optional<SmartVoicingKey>& key_override){
    const Timeline timeline(project.time,project.sample_rate);
    const auto start=clip.start,finish=start+clip.length;
    std::vector<Tick> boundaries{start,finish};
    const auto add=[&](Tick tick){if(tick>start&&tick<finish)boundaries.push_back(tick);};
    for(std::size_t i=0;i<project.chords.size();++i){
        const auto& chord=project.chords[i];add(chord.start);add(chord.end);
        if(i+1<project.chords.size())add(prelisten_start(chord,project.chords[i+1],advance_ticks));
    }
    for(const auto& key:project.keys)add(timeline.to_ticks({key.bar,1,0}));
    std::ranges::sort(boundaries);boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    std::vector<SourceChordMarker> result;
    for(std::size_t i=0;i+1<boundaries.size();++i){
        const auto tick=boundaries[i];
        const auto context=harmony_at_tick(project,timeline,tick,advance_ticks);
        if(!context.chord)continue; // do not invent a chord for a gap
        const auto next=std::upper_bound(project.chords.begin(),project.chords.end(),tick,
            [](Tick t,const Chord& chord){return t<chord.start;});
        const auto active=next!=project.chords.end()&&next!=project.chords.begin()&&
            tick>=prelisten_start(*std::prev(next),*next,advance_ticks)?next:std::prev(next);
        SourceChordMarker marker{clip.source_offset+tick-start,clip.source_offset+boundaries[i+1]-start,
            active->symbol,context.chord,key_override?key_override:context.key,context.next};
        if(!result.empty()&&result.back().end==marker.start&&result.back().symbol==marker.symbol&&
            result.back().harmony==marker.harmony&&result.back().key==marker.key&&result.back().next_harmony==marker.next_harmony)
            result.back().end=marker.end;
        else if(result.size()<max_riff_source_chords)result.push_back(std::move(marker));
        else break; // Note-specific captured harmony remains exact beyond the marker limit.
    }
    // The bridge captured the exact harmonic context of each actual attack.
    // If Pre-listen changed mid-take, refine the displayed marker lane rather
    // than pretending the final Pre-listen setting was used throughout.
    // Distinct loop passes can have different contexts at the same tick;
    // their immutable note-level provenance keeps both correct.
    std::vector<const MidiNote*> source_notes;
    for(const auto& note:clip.notes)if(note.riff_source&&note.start+note.length>clip.source_offset&&note.start<clip.source_offset+clip.length)
        source_notes.push_back(&note);
    std::stable_sort(source_notes.begin(),source_notes.end(),[](auto a,auto b){return a->start<b->start;});
    Tick last_attack=-1;
    for(std::size_t index=0;index<source_notes.size();++index){
        const auto& note=*source_notes[index];const auto& actual=*note.riff_source;
        const auto at=std::max(note.start,clip.source_offset);
        if(at==last_attack)continue;
        last_attack=at;
        auto next=std::ranges::upper_bound(result,at,{},&SourceChordMarker::start);
        auto active=next!=result.begin()&&at<std::prev(next)->end?std::prev(next):result.end();
        if(active!=result.end()&&active->harmony==actual.chord&&active->key==actual.key&&active->next_harmony==actual.next)continue;
        Tick end=active!=result.end()?active->end:next==result.end()?clip.source_offset+clip.length:next->start;
        for(std::size_t following=index+1;following<source_notes.size();++following)
            if(source_notes[following]->start>at){end=std::min(end,source_notes[following]->start);break;}
        if(end<=at||result.size()+2>max_riff_source_chords)continue;
        // Match authored spelling, never infer a chord from the pitches.
        const auto absolute=clip.start+at-clip.source_offset;
        const Chord* exact=nullptr;Tick distance=max_tick;
        for(const auto& chord:project.chords)if(chord_harmony(chord)==actual.chord){
            const auto delta=absolute<chord.start?chord.start-absolute:absolute>=chord.end?absolute-chord.end+1:Tick{0};
            if(delta<distance){distance=delta;exact=&chord;}
        }
        SourceChordMarker marker{at,end,exact?exact->symbol:"Captured chord",actual.chord,actual.key,actual.next};
        if(active!=result.end()){
            const auto original=*active;
            const auto offset=static_cast<std::size_t>(active-result.begin());
            std::vector<SourceChordMarker> replacement;
            if(original.start<at){auto left=original;left.end=at;replacement.push_back(std::move(left));}
            replacement.push_back(std::move(marker));
            if(end<original.end){auto right=original;right.start=end;replacement.push_back(std::move(right));}
            result.erase(active);
            result.insert(result.begin()+static_cast<std::ptrdiff_t>(offset),replacement.begin(),replacement.end());
        }else result.insert(next,std::move(marker));
    }
    std::vector<SourceChordMarker> merged;
    for(auto marker:result){
        if(!merged.empty()&&merged.back().end==marker.start&&merged.back().symbol==marker.symbol&&
            merged.back().harmony==marker.harmony&&merged.back().key==marker.key&&merged.back().next_harmony==marker.next_harmony)
            merged.back().end=marker.end;
        else merged.push_back(std::move(marker));
    }
    return merged;
}
std::vector<MidiNote> adapt_riff_notes(const Project& p,const Clip& clip,double advance_ticks,bool capture_ranks){
    if(!clip.midi)return {};
    const auto& m=*clip.midi;
    auto notes=m.notes;
    if(!m.riff_adapt_enabled||m.source_chords.empty()){enforce_bass_range(p,clip,notes);return notes;}
    const Timeline time(p.time,p.sample_rate);
    const LiveVoicingTimeline target(p,advance_ticks);
    const auto track=std::ranges::find(p.tracks,clip.track,&Track::id);
    const auto* bass=bass_arranger(p,clip.track);
    if(track!=p.tracks.end()&&track->midi_drum_mode)return notes;
    std::vector<bool> eligible(notes.size()),chromatic(notes.size());
    const auto floor=bass?bass->bass_minimum_pitch():-1;
    std::optional<LiveVoicingTimeline::Harmony> previous_from,previous_to;
    RiffDegreeMap from_degrees,to_degrees;
    for(std::size_t i=0;i<notes.size();++i){
        auto& note=notes[i];
        if(note.service||note.riff_literal||note.start+note.length<=m.source_offset||note.start>=m.source_offset+m.length)continue;
        if(!note.riff_source&&track!=p.tracks.end()&&track->articulations&&std::ranges::any_of(track->articulations->rows,[&](const auto& row){
            return row.pitch==note.pitch&&(row.channel<0||row.channel==note.channel);}))continue;
        // A trimmed attack's original role is anchored to the source note's
        // actual onset, even when playback begins midway through that note.
        LiveVoicingTimeline::Harmony from;
        if(note.riff_source){
            const auto& captured=*note.riff_source;
            from={captured.chord,captured.next,captured.key};
        }else{
            const auto following=std::ranges::upper_bound(m.source_chords,note.start,{},&SourceChordMarker::start);
            if(following==m.source_chords.begin())continue;
            const auto& source=*std::prev(following);
            if(note.start>=source.end||!source.harmony)continue;
            from={source.harmony,source.next_harmony,source.key};
            if(!from.next&&following!=m.source_chords.end())from.next=following->harmony;
        }
        const auto onset=std::max(Tick{0},m.start+note.start-m.source_offset);
        auto to=target.at(time.to_samples(onset));
        if(bass&&bass->settings.key)to.key=bass->settings.key;
        if(!to.chord)continue;
        if(previous_from!=from){from_degrees=riff_degrees(from);previous_from=from;}
        if(previous_to!=to){to_degrees=riff_degrees(to);previous_to=to;}
        bool structural{};
        note.pitch=riff_note_pitch(note.pitch,from,to,from_degrees,to_degrees,floor,structural);
        eligible[i]=true;chromatic[i]=!structural;
    }
    // When a source chromatic approach resolves by a half-step into an
    // existing following structural note, keep that actual gesture after
    // adaptation. Do not generate any new notes or infer a missing chord.
    std::vector<std::size_t> order(notes.size());
    for(std::size_t i=0;i<order.size();++i)order[i]=i;
    std::ranges::stable_sort(order,[&](std::size_t a,std::size_t b){
        return std::pair{m.notes[a].channel,m.notes[a].start}<std::pair{m.notes[b].channel,m.notes[b].start};});
    for(std::size_t at=0;at+1<order.size();++at){
        const auto i=order[at],j=order[at+1];
        const auto& original=m.notes[i];const auto& next=m.notes[j];
        const int interval=original.pitch-next.pitch;
        if(!eligible[i]||!chromatic[i]||!eligible[j]||chromatic[j]||
            next.start<=original.start||next.start>original.start+original.length+ppq||
            original.channel!=next.channel||std::abs(interval)!=1)continue;
        const int approached=notes[j].pitch+interval;
        if(approached>=std::max(0,floor)&&approached<=127)notes[i].pitch=approached;
    }
    apply_riff_tessitura(p,clip,notes,advance_ticks,capture_ranks);
    return notes;
}

void apply_riff_tessitura(const Project& p,const Clip& clip,std::vector<MidiNote>& notes,double advance_ticks,bool capture_ranks){
    if(!clip.midi||notes.size()!=clip.midi->notes.size())return;
    const auto& m=*clip.midi;
    const auto track=std::ranges::find(p.tracks,clip.track,&Track::id);
    if(track!=p.tracks.end()&&track->midi_drum_mode)return;
    const auto* bass=bass_arranger(p,clip.track);
    const auto floor=bass?bass->bass_minimum_pitch():-1;
    // Protect known note-based switches: do not introduce a new pitch
    // collision with a service event or another explicitly reserved row.
    // Choose the closest safe octave, or preserve the authored pitch.
    std::array<std::array<bool,128>,16> reserved{};
    for(const auto& note:m.notes)if(note.service&&note.channel>=0&&note.channel<16&&note.pitch>=0&&note.pitch<128)reserved[note.channel][note.pitch]=true;
    if(track!=p.tracks.end()&&track->articulations)for(const auto& row:track->articulations->rows){
        if(row.channel<0){for(auto& channel:reserved)channel[row.pitch]=true;}
        else reserved[row.channel][row.pitch]=true;
    }
    // All notes assigned the same anchor share one octave shift. This retains
    // the melodic contour; range and reserved switches are then enforced per note.
    std::array<int,128> sums{},counts{},shifts{};
    const auto musical=[&](std::size_t index){
        const auto& original=m.notes[index];
        return !original.service&&original.channel>=0&&original.channel<16&&original.pitch>=0&&original.pitch<128&&
            (original.riff_source.has_value()||!reserved[original.channel][original.pitch]);
    };
    for(std::size_t i=0;i<notes.size();++i){
        const auto& note=notes[i];
        if(musical(i)&&note.riff_tessitura>=0){sums[note.riff_tessitura]+=note.pitch;++counts[note.riff_tessitura];}
    }
    for(std::size_t a=0;a<counts.size();++a)if(counts[a])shifts[a]=12*static_cast<int>(std::lround((static_cast<double>(a)-static_cast<double>(sums[a])/counts[a])/12.));
    // Sort once by group (signed setting, movement mode) and baseline pitch.
    // Rank distinct pitches, so repeated occurrences of the same note move
    // together rather than arbitrarily breaking the rhythmic phrase.
    std::vector<std::size_t> relative;
    for(std::size_t i=0;i<notes.size();++i)if(musical(i)&&notes[i].tessitura_percent!=0&&
        (!m.riff_adapt_enabled||notes[i].tessitura_original_pitch<0)&&
        notes[i].start+notes[i].length>m.source_offset&&notes[i].start<m.source_offset+m.length)relative.push_back(i);
    const auto group=[&](std::size_t i){return std::tuple{notes[i].tessitura_group,notes[i].tessitura_percent,notes[i].tessitura_chord_steps};};
    std::ranges::stable_sort(relative,[&](std::size_t a,std::size_t b){
        if(group(a)!=group(b))return group(a)<group(b);
        return notes[a].tessitura_percent>0?notes[a].pitch<notes[b].pitch:notes[a].pitch>notes[b].pitch;
    });
    for(std::size_t first=0;first<relative.size();){
        std::size_t end=first+1;
        while(end<relative.size()&&group(relative[end])==group(relative[first]))++end;
        const auto grouping=group(relative[first]); const auto amount=std::get<1>(grouping);const auto steps=std::get<2>(grouping);
        const int direction=amount>0?1:-1;
        int levels=1;
        for(std::size_t j=first+1;j<end;++j)if(notes[relative[j]].pitch!=notes[relative[j-1]].pitch)++levels;
        int rank=0,last=-1;
        for(std::size_t j=first;j<end;++j){
            auto& note=notes[relative[j]];
            if(note.pitch!=last){last=note.pitch;++rank;}
            // The threshold matches ceil(abs(amount) * levels / 100) and
            // stays valid if an edited subset leaves the previous group.
            const int threshold=note.tessitura_rank_percent>0?note.tessitura_rank_percent:(rank-1)*100/levels+1;
            if(capture_ranks&&note.tessitura_rank_percent==0)note.tessitura_rank_percent=threshold;
            if(std::abs(amount)<threshold)continue;
            int candidate=note.pitch+12*direction;
            if(steps){
                const auto onset=std::max(Tick{0},m.start+note.start-m.source_offset);
                const auto context=prelisten_harmony(p,onset,advance_ticks);
                if(context){
                    const auto& chord=*context;
                    const int pc=(note.pitch-chord.root+12)%12;
                    if(pc!=0){
                        const auto mask=(chord.intervals|(chord.intervals>>12))&0xfffu;
                        for(int d=1;d<=12;++d){
                            const auto interval=(pc+direction*d+12)%12;
                            if(mask&(1u<<interval)){candidate=note.pitch+direction*d;break;}
                        }
                    }
                }
            }
            if(candidate>=std::max(0,floor)&&candidate<=127&&!reserved[note.channel][candidate])note.pitch=candidate;
        }
        first=end;
    }
    for(std::size_t i=0;i<notes.size();++i){
        auto& note=notes[i];
        if(!musical(i))continue;
        int candidate=note.pitch;
        if(note.riff_tessitura>=0)candidate+=shifts[note.riff_tessitura];
        while(candidate<std::max(0,floor))candidate+=12;
        while(candidate>127)candidate-=12;
        // Never introduce new collisions with known articulation pitches.
        if(!reserved[note.channel][candidate]){note.pitch=candidate;continue;}
        for(int octave=12;octave<128;octave+=12){
            if(candidate+octave<=127&&!reserved[note.channel][candidate+octave]){note.pitch=candidate+octave;break;}
            if(candidate-octave>=std::max(0,floor)&&!reserved[note.channel][candidate-octave]){note.pitch=candidate-octave;break;}
        }
    }
}

void lock_riff_tessitura_ranks(const Project& p,const Clip& clip,std::vector<MidiNote>& notes,double advance_ticks){
    if(!clip.midi||!clip.midi->riff_adapt_enabled)return;
    auto snapshot=clip;snapshot.midi->notes=notes;
    const auto projection=adapt_riff_notes(p,snapshot,advance_ticks,true);
    for(std::size_t i=0;i<notes.size();++i)notes[i].tessitura_rank_percent=projection[i].tessitura_rank_percent;
}

std::optional<ChordHarmony> prelisten_harmony(const Project& project,Tick tick,double advance_ticks){
    const auto& chords=project.chords;
    const auto next=std::upper_bound(chords.begin(),chords.end(),tick,
        [](Tick t,const Chord& chord){return t<chord.start;});
    if(next==chords.begin())return {};
    const auto& current=*std::prev(next);
    if(tick>=current.end)return {};
    if(next!=chords.end()&&tick>=prelisten_start(current,*next,advance_ticks))return chord_harmony(*next);
    return chord_harmony(current);
}

LiveVoicingTimeline::LiveVoicingTimeline(const Project& project,double advance_ticks):sample_rate_(project.sample_rate) {
    const Timeline timeline(project.time,project.sample_rate);
    std::vector<Tick> ticks{0};
    for(std::size_t i=0;i<project.chords.size();++i){
        const auto& chord=project.chords[i];
        ticks.push_back(chord.start);
        ticks.push_back(chord.end);
        if(i+1<project.chords.size())
            ticks.push_back(prelisten_start(chord,project.chords[i+1],advance_ticks));
    }
    for(const auto& key:project.keys)ticks.push_back(timeline.to_ticks({key.bar,1,0}));
    std::ranges::sort(ticks);
    ticks.erase(std::unique(ticks.begin(),ticks.end()),ticks.end());
    for(const auto tick:ticks){
        const auto sample=timeline.to_samples(tick);
        auto harmony=harmony_at_tick(project,timeline,tick,advance_ticks);
        if(!points_.empty()&&points_.back().sample==sample)points_.back().harmony=std::move(harmony);
        else if(points_.empty()||points_.back().harmony!=harmony)points_.push_back({sample,std::move(harmony)});
    }
}
LiveVoicingTimeline::Harmony LiveVoicingTimeline::at(Sample position) const {
    const auto next=std::upper_bound(points_.begin(),points_.end(),position,
        [](Sample sample,const Point& point){return sample<point.sample;});
    return next==points_.begin()?Harmony{}:std::prev(next)->harmony;
}

struct LiveMelodyVoicing::Impl {
    SmartVoicingSettings settings;
    hw::NormalizedKey key;
    hw::VoiceLeadingState history;
    hw::MelodyGateState gate;
    hw::VoiceOutput sounding;
    LiveVoicingTimeline::Harmony current;
    std::uint8_t velocity{};

    void send(hw::ReharmonizationPlan plan, std::vector<DirectMidiEvent>& out) const {
        using Kind=processing::MidiKind;
        for(std::size_t i=0;i<plan.voices.size();++i)if(plan.voices[i].noteOff)
            out.push_back({i,{0,Kind::note_off,static_cast<std::uint8_t>(i),
                static_cast<std::uint8_t>(plan.voices[i].oldNote),0}});
        for(std::size_t i=0;i<plan.voices.size();++i)if(plan.voices[i].noteOn)
            out.push_back({i,{0,Kind::note_on,static_cast<std::uint8_t>(i),
                static_cast<std::uint8_t>(plan.voices[i].newNote),velocity}});
    }
    void release(std::vector<DirectMidiEvent>& out) {
        send(hw::planVoicingTransition(sounding,{},false),out);
        sounding.clear();gate.releaseMelody();
    }
};

LiveMelodyVoicing::LiveMelodyVoicing(const SmartVoicingSettings& settings):impl_(std::make_unique<Impl>()) {
    validate_settings(settings);
    impl_->settings=settings;
    impl_->key=normalize_key(settings.key);
}
LiveMelodyVoicing::~LiveMelodyVoicing() = default;
void LiveMelodyVoicing::reset() noexcept {
    impl_->gate.reset();impl_->history.reset();impl_->sounding.clear();impl_->current={};
}
void LiveMelodyVoicing::release(std::vector<DirectMidiEvent>& out) {
    impl_->release(out);
    reset();
}
void LiveMelodyVoicing::set_settings(const SmartVoicingSettings& settings,std::vector<DirectMidiEvent>& out) {
    validate_settings(settings);
    auto key=normalize_key(settings.key);
    auto& state=*impl_;
    if(state.settings==settings)return;
    state.settings=settings;
    state.key=std::move(key);
    state.history.reset();
    if(!state.gate.ownsVoicing())return;
    auto desired=voice(state.gate.activeNote(),state.current,state.settings,state.key,state.history);
    state.send(hw::planVoicingTransition(state.sounding,desired,false,false),out);
    state.sounding=desired;
}
void LiveMelodyVoicing::refresh(const LiveVoicingTimeline::Harmony& harmony,std::vector<DirectMidiEvent>& out) {
    auto& state=*impl_;
    if(!state.gate.ownsVoicing()||state.current==harmony)return;
    if(state.settings.key&&state.current.chord==harmony.chord&&state.current.next==harmony.next){
        state.current=harmony;return;
    }
    auto desired=voice(state.gate.activeNote(),harmony,state.settings,state.key,state.history);
    state.send(hw::planLowerVoiceReharmonization(state.sounding,desired),out);
    state.sounding=desired;
    state.current=harmony;
}
void LiveMelodyVoicing::input(processing::MidiEvent event,const LiveVoicingTimeline::Harmony& harmony,
                              std::vector<DirectMidiEvent>& out) {
    using Kind=processing::MidiKind;
    if(event.data1>=128||event.data2>=128||event.channel>=16)return;
    auto& state=*impl_;
    if(event.kind==Kind::note_on&&event.data2){
        state.gate.beginNote(event.data1);
        state.velocity=event.data2;
        auto desired=voice(event.data1,harmony,state.settings,state.key,state.history);
        const auto type=state.settings.type;
        const bool retrigger_all=type==SmartVoicingType::unison||type==SmartVoicingType::octaves||type==SmartVoicingType::doubling;
        state.send(hw::planVoicingTransition(state.sounding,desired,true,retrigger_all),out);
        state.sounding=desired;state.current=harmony;
        return;
    }
    if(event.kind==Kind::note_off||event.kind==Kind::note_on){
        if(state.gate.endNote(event.data1).releaseVoicing)state.release(out);
        return;
    }
    if(event.kind==Kind::cc&&event.data1==64){
        if(state.gate.setSustain(event.data2>=64).releaseVoicing)state.release(out);
        // The gate owns sustain. Passing the pedal to the instruments would
        // keep old lower notes sounding after a chord change.
        return;
    }
    const bool clear=event.kind==Kind::cc&&(event.data1==120||event.data1==123);
    if(clear)state.release(out);
    for(std::size_t i=0;i<4;++i){
        event.channel=static_cast<std::uint8_t>(i);
        out.push_back({i,event});
    }
    if(clear)reset();
}
void LiveMelodyVoicing::notes(std::span<const processing::MidiEvent> group,const LiveVoicingTimeline::Harmony& harmony,
                              std::vector<DirectMidiEvent>& out) {
    using Kind=processing::MidiKind;
    for(auto at=group.rbegin();at!=group.rend();++at)
        if(at->kind==Kind::note_on&&at->data2){input(*at,harmony,out);return;}
    for(const auto& item:group)if(item.data1==impl_->gate.activeNote()){
        input(item,harmony,out);
        return;
    }
}

namespace {
SmartVoicingParts compile_melody(const Project& project, const SmartVoicingSettings& settings,
                                  const Id& source, bool whole_track, bool natural_gestures=false, double advance_ticks=0.) {
    validate_settings(settings);
    SmartVoicingParts parts;
    const auto key = normalize_key(settings.key);
    const Timeline timeline(project.time,project.sample_rate);
    const auto by_start = [](Tick tick, const Chord& chord) { return tick < chord.start; };
    std::vector<Tick> key_ticks;
    if(!settings.key)for(const auto& point:project.keys)key_ticks.push_back(timeline.to_ticks({point.bar,1,0}));

    struct Input {Tick start,end;const MidiNote* note;};
    std::vector<Input> notes;
    const auto collect = [&](const Clip& source_clip) {
        if (!source_clip.midi || source_clip.muted || !source_clip.smart_arranger_enabled || source_clip.midi->riff_adapt_enabled || (whole_track ? source_clip.track : source_clip.id) != source) return;
        const auto& clip = *source_clip.midi;
        std::array<std::vector<std::pair<Tick,bool>>,16> pedal_changes;
        std::array<std::vector<Tick>,16> pedal_releases;
        if(natural_gestures){
            for(const auto& event:clip.events)
                if(event.kind==static_cast<int>(processing::MidiKind::cc)&&event.data1==64){
                    const auto channel=static_cast<std::size_t>(event.channel);
                    pedal_changes[channel].emplace_back(event.start,event.data2>=64);
                    if(event.data2<64)pedal_releases[channel].push_back(event.start);
                }
            for(auto& changes:pedal_changes)std::ranges::stable_sort(changes,{},&std::pair<Tick,bool>::first);
            for(auto& releases:pedal_releases)std::ranges::sort(releases);
        }
        for (const auto& note : clip.notes) {
            const auto begin = std::max(note.start,clip.source_offset);
            auto end = std::min(note.start + note.length,clip.source_offset + clip.length);
            if(natural_gestures&&begin<end&&end<clip.source_offset+clip.length){
                const auto channel=static_cast<std::size_t>(note.channel);
                const auto& changes=pedal_changes[channel];
                const auto next=std::ranges::upper_bound(changes,end,{},&std::pair<Tick,bool>::first);
                if(next!=changes.begin()&&std::prev(next)->second){
                    const auto& releases=pedal_releases[channel];
                    const auto release=std::ranges::upper_bound(releases,end);
                    end=release==releases.end()?clip.source_offset+clip.length:
                        std::min(*release,clip.source_offset+clip.length);
                }
            }
            if (begin < end)
                notes.push_back({clip.start + (begin - clip.source_offset),
                                 clip.start + (end - clip.source_offset),&note});
        }
    };
    for (const auto& clip : project.clips) collect(clip);
    if (whole_track)
        if (const auto* freeze = project.freeze_for(source))
            for (const auto& clip : freeze->originals) collect(clip);
    std::stable_sort(notes.begin(),notes.end(),[](const auto& a,const auto& b) { return a.start < b.start; });
    if(natural_gestures)
        for(std::size_t i=0;i+1<notes.size();++i)
            notes[i].end=std::min(notes[i].end,notes[i+1].start);

    hw::VoiceLeadingState history;
    Tick previous_end = -1;
    for (const auto& [start,end,note] : notes) {
        if(start>=end)continue;
        if (start < previous_end)
            throw std::invalid_argument("Smart Voicing needs a monophonic melody");
        if (start > previous_end) history.reset();
        previous_end = end;
        for (auto tick = start; tick < end;) {
            const auto next = std::upper_bound(project.chords.begin(),project.chords.end(),tick,by_start);
            auto boundary = next == project.chords.end() ? end : std::min(end,next->start);
            if (next != project.chords.begin() && std::prev(next)->end > tick)
                boundary = std::min(boundary,std::prev(next)->end);
            const bool continuation = tick != start;
            const auto harmony=harmony_at_tick(project,timeline,tick,continuation?0.:advance_ticks);
            // Anticipate only on a fresh attack. An already held voice must not
            // change merely because the playhead entered the early window.
            const bool anticipated=!continuation&&next!=project.chords.begin()&&next!=project.chords.end()&&
               tick<std::prev(next)->end&&tick>=prelisten_start(*std::prev(next),*next,advance_ticks);
            if(anticipated)boundary=std::min(end,next->end);
            const auto next_key=std::upper_bound(key_ticks.begin(),key_ticks.end(),anticipated?next->start:tick);
            if(next_key!=key_ticks.end())boundary=std::min(boundary,*next_key);
            const auto begin_sample = timeline.to_samples(tick);
            const auto end_sample = timeline.to_samples(boundary);
            tick = boundary;
            if (begin_sample >= end_sample) continue;

            const auto voices = voice(note->pitch,harmony,settings,key,history);
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (!voices.voices[i].active) continue;
                auto& part = parts[i];
                const auto pitch = static_cast<std::uint8_t>(voices.voices[i].midiNote);
                if (continuation && !part.empty() && part.back().end == begin_sample && part.back().pitch == pitch) {
                    part.back().end = end_sample;
                    continue;
                }
                if (part.size() >= max_project_midi_notes)
                    throw std::invalid_argument("Smart Voicing output exceeds the MIDI playback note limit");
                part.push_back({begin_sample,end_sample,pitch,static_cast<std::uint8_t>(note->velocity),
                                static_cast<std::uint8_t>(natural_gestures?static_cast<int>(i):note->channel)});
            }
        }
    }
    return parts;
}
}

std::string encode_smart_voicing_preset(const SmartVoicingPreset& preset) {
    validate_settings(preset.settings);
    (void)normalize_key(preset.settings.key);
    if(preset.input<SmartArrangerInput::track||preset.input>SmartArrangerInput::live_direct||
       preset.distribution<DirectMidiDistribution::top_down||preset.distribution>DirectMidiDistribution::fill_four)
        throw std::invalid_argument("Invalid Smart Voicing preset");
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<"MR_SMART_VOICING 1\n"<<static_cast<int>(preset.input)<<' '<<static_cast<int>(preset.distribution)
       <<' '<<static_cast<int>(preset.settings.type)<<' '<<static_cast<int>(preset.settings.tension)
       <<' '<<preset.settings.key.has_value();
    if(const auto& key=preset.settings.key)out<<' '<<key->root<<' '<<key->intervals;
    out<<'\n';
    return out.str();
}
SmartVoicingPreset decode_smart_voicing_preset(std::string_view bytes) {
    if(bytes.size()>4096)throw std::invalid_argument("Smart Voicing preset is too large");
    std::istringstream in{std::string(bytes)};
    in.imbue(std::locale::classic());
    std::string tag;
    int version{},input{},distribution{},voicing{},tension{};
    bool key{};
    if(!(in>>tag>>version>>input>>distribution>>voicing>>tension>>key)||tag!="MR_SMART_VOICING"||version!=1)
        throw std::invalid_argument("Unsupported Smart Voicing preset");
    SmartVoicingPreset preset{static_cast<SmartArrangerInput>(input),
        {static_cast<SmartVoicingType>(voicing),static_cast<SmartVoicingTension>(tension),{}},
        static_cast<DirectMidiDistribution>(distribution)};
    if(key){
        SmartVoicingKey value;
        if(!(in>>value.root>>value.intervals))throw std::invalid_argument("Invalid Smart Voicing preset key");
        preset.settings.key=value;
    }
    in>>std::ws;
    if(!in.eof())throw std::invalid_argument("Unexpected Smart Voicing preset data");
    (void)encode_smart_voicing_preset(preset);
    return preset;
}
namespace {
constexpr std::array voicing_keys{SmartVoicingType::ust,SmartVoicingType::cluster,SmartVoicingType::quartal,
    SmartVoicingType::spread,SmartVoicingType::closed,SmartVoicingType::drop2,SmartVoicingType::drop3,
    SmartVoicingType::drop24,SmartVoicingType::unison,SmartVoicingType::octaves,SmartVoicingType::doubling};
}
int arranger_voicing_key(SmartVoicingType type) noexcept {
    const auto at=std::ranges::find(voicing_keys,type);
    return at==voicing_keys.end()?-1:32+static_cast<int>(at-voicing_keys.begin());
}
bool is_arranger_keyswitch(SmartArrangerInput input,int pitch) noexcept {
    return (input==SmartArrangerInput::track&&pitch>=32&&pitch<=45)||
           (input==SmartArrangerInput::live_melody&&pitch>=32&&pitch<=47)||
           (input==SmartArrangerInput::live_direct&&pitch>=46&&pitch<=47);
}
bool apply_arranger_keyswitch(SmartArranger& arranger,int pitch) {
    if(arranger.type==SmartArrangerType::bass||!is_arranger_keyswitch(arranger.input,pitch))return false;
    if(pitch>=46)arranger.input=pitch==46?SmartArrangerInput::live_direct:SmartArrangerInput::live_melody;
    else if(pitch>=43)arranger.settings.tension=static_cast<SmartVoicingTension>(pitch-42);
    else arranger.settings.type=voicing_keys[static_cast<std::size_t>(pitch-32)];
    return true;
}

SmartVoicingParts compile_smart_voicing(const Project& project, const Id& source,
                                        const SmartVoicingSettings& settings) {
    if(std::none_of(project.clips.begin(),project.clips.end(),[&](const Clip& clip){
        return clip.id==source&&clip.midi.has_value();
    }))throw std::invalid_argument("Select a MIDI clip for Smart Voicing");
    return compile_melody(project,settings,source,false);
}

const SmartArranger* bass_arranger(const Project& project,const Id& track) {
    const auto at=std::ranges::find_if(project.smart_arrangers,[&](const auto& value){
        return value.enabled&&value.type==SmartArrangerType::bass&&value.lead==track;
    });
    return at==project.smart_arrangers.end()||project.freeze_for(track)?nullptr:&*at;
}

int bass_range_pitch(int pitch,int minimum_pitch,const std::bitset<128>& reserved) noexcept {
    if(pitch<0||pitch>127||minimum_pitch<0||pitch>=minimum_pitch)return pitch;
    const int first=pitch+12*((minimum_pitch-pitch+11)/12);
    for(int candidate=first;candidate<=127;candidate+=12)
        if(!reserved.test(static_cast<std::size_t>(candidate)))return candidate;
    // An impossible range (every octave reserved) cannot safely synthesize
    // a different pitch class or trigger an articulation; keep authored pitch.
    return pitch;
}
void enforce_bass_range(const Project& project,const Clip& clip,std::vector<MidiNote>& notes){
    const auto* bass=bass_arranger(project,clip.track);
    if(!bass||bass->bass_minimum_pitch()<0||(clip.smart_arranger_enabled&&clip.midi&&!clip.midi->riff_adapt_enabled))return;
    const auto track=std::ranges::find(project.tracks,clip.track,&Track::id);
    if(track==project.tracks.end()||track->midi_drum_mode)return;
    processing::ArticulationKeys reserved{};
    if(track->articulations)for(const auto& row:track->articulations->rows){
        if(row.channel<0){for(auto& channel:reserved)channel.set(row.pitch);}
        else reserved[row.channel].set(row.pitch);
    }
    for(const auto& note:notes)if(note.service)reserved[note.channel].set(note.pitch);
    for(auto& note:notes){
        if(note.service||(!note.riff_source&&reserved[note.channel].test(note.pitch)))continue;
        note.pitch=bass_range_pitch(note.pitch,bass->bass_minimum_pitch(),reserved[note.channel]);
    }
}

bool arranger_replaces_track_midi(const Project& project, const Track& track) {
    if (bass_arranger(project,track.id))return true;
    if (!track.arranger_part || project.freeze_for(track.id)) return false;
    const auto instance = std::ranges::find(project.smart_arrangers, track.arranger_part->arranger, &SmartArranger::id);
    // An unresolved assignment stays silent until the user chooses another source.
    return instance == project.smart_arrangers.end() || (instance->enabled&&instance->type!=SmartArrangerType::bass);
}

ArrangerDestinations arranger_destinations(const Project& project, std::span<const Id> mixer_tracks,
                                         const SmartArranger& arranger) {
    ArrangerDestinations destinations;
    if (!arranger.enabled || !arranger.lead ||
        (arranger.input != SmartArrangerInput::track && project.freeze_for(*arranger.lead))) return destinations;
    if(arranger.type==SmartArrangerType::bass){
        const auto mixer=std::ranges::find(mixer_tracks,*arranger.lead);
        if(mixer!=mixer_tracks.end()&&bass_arranger(project,*arranger.lead)==&arranger)
            destinations[0].push_back(static_cast<std::size_t>(mixer-mixer_tracks.begin()));
        return destinations;
    }
    constexpr std::array<std::string_view, 4> names{"v1", "v2", "v3", "v4"};
    for (const auto& track : project.tracks) {
        const auto& source = track.arranger_part;
        if (track.kind != TrackKind::instrument || !source || source->arranger != arranger.id ||
            project.freeze_for(track.id)||bass_arranger(project,track.id)) continue;
        const auto part = std::find(names.begin(), names.end(), source->part);
        const auto mixer = std::find(mixer_tracks.begin(), mixer_tracks.end(), track.id);
        if (part != names.end() && mixer != mixer_tracks.end())
            destinations[part - names.begin()].push_back(static_cast<std::size_t>(mixer - mixer_tracks.begin()));
    }
    return destinations;
}

namespace {
// An arranged voice has one output channel. A local curve replaces only its
// matching controller for the whole track. Sustain is already in note lengths.
std::vector<PlaybackMidiEvent> voice_controls(const std::vector<PlaybackMidiEvent>& lead,
                                               const std::vector<PlaybackMidiEvent>& local,
                                               std::uint8_t channel) {
    using processing::MidiKind;
    const auto lane=[](const processing::MidiEvent& event)->int {
        if(event.kind==MidiKind::cc && event.data1<120 && event.data1!=64)return event.data1;
        if(event.kind==MidiKind::pitch_bend)return 128;
        if(event.kind==MidiKind::pressure)return 129;
        return -1;
    };
    std::array<bool,130> overridden{};
    std::vector<PlaybackMidiEvent> result;
    for(auto point:local){
        if(!point.smart_arranger_enabled){result.push_back(point);continue;}
        const int key=lane(point.event);
        if(key<0)continue;
        overridden[static_cast<std::size_t>(key)]=true;
        point.event.channel=channel;
        result.push_back(point);
    }
    if(&lead!=&local)for(auto point:lead){
        if(!point.smart_arranger_enabled)continue;
        const int key=lane(point.event);
        if(key<0||overridden[static_cast<std::size_t>(key)])continue;
        point.event.channel=channel;
        result.push_back(point);
    }
    // Validate merged lanes before publishing the edit, including without a device.
    if(!result.empty()){MidiPlayback check;check.prepare({},result);}
    return result;
}
}

void apply_project_arrangers(const Project& project, std::span<const Id> mixer_tracks,
                            std::vector<std::vector<PlaybackMidiNote>>& notes,
                            std::vector<std::vector<PlaybackMidiEvent>>& events,std::span<const double> prelisten_ticks) {
    if (notes.size() != mixer_tracks.size() || events.size() != mixer_tracks.size() ||
        (!prelisten_ticks.empty()&&prelisten_ticks.size()!=mixer_tracks.size()))
        throw std::invalid_argument("Smart Arranger schedule size mismatch");
    if(project.smart_arrangers.empty()&&std::ranges::none_of(project.tracks,[](const Track& t){return t.arranger_part.has_value();}))return;
    // Keep source lanes independent of destination iteration order, including V1.
    std::vector<std::optional<std::vector<PlaybackMidiEvent>>> routed(events.size());
    const auto advance=[&](std::size_t track){return prelisten_ticks.empty()?0.:prelisten_ticks[track];};
    for (const auto& track : project.tracks) {
        if (!arranger_replaces_track_midi(project,track)) continue;
        const auto mixer = std::find(mixer_tracks.begin(),mixer_tracks.end(),track.id);
        if (mixer != mixer_tracks.end()) {
            const auto index = static_cast<std::size_t>(mixer-mixer_tracks.begin());
            if(const auto* bass=bass_arranger(project,track.id)){
                const LiveVoicingTimeline timeline(project,advance(index));
                auto& lane=notes[index];
                auto out=lane.begin();
                for(auto note:lane){
                    if(!note.smart_arranger_enabled){*out++=note;continue;}
                    const auto mapped=bass_context_degree(timeline.at(note.start),note.pitch,bass->settings.key,bass->bass_minimum_pitch(),
                                                  bass->bass_chromatic,bass->bass_tessitura,bass->bass_root_chromatic);
                    if(mapped.pitch<0)continue;
                    note.pitch=static_cast<std::uint8_t>(mapped.pitch);
                    *out++=note;
                }
                lane.erase(out,lane.end());
                continue;
            }
            // Keep untouched notes from clips with Smart Arranger disabled.
            auto& lane=notes[index];
            lane.erase(std::remove_if(lane.begin(),lane.end(),[](const PlaybackMidiNote& note){return note.smart_arranger_enabled;}),lane.end());
            routed[index].emplace();
            for(const auto& point:events[index])if(!point.smart_arranger_enabled)routed[index]->push_back(point);
        }
    }
    for (const auto& arranger : project.smart_arrangers) {
        if (arranger.type==SmartArrangerType::bass||arranger.input != SmartArrangerInput::track) continue;
        const auto destinations = arranger_destinations(project, mixer_tracks, arranger);
        if (std::ranges::all_of(destinations, [](const auto& tracks) { return tracks.empty(); })) continue;
        const auto source=std::find(mixer_tracks.begin(),mixer_tracks.end(),*arranger.lead);
        const auto index=static_cast<std::size_t>(source-mixer_tracks.begin());
        const auto parts = compile_melody(project, arranger.settings, *arranger.lead, true, true,
                                          source==mixer_tracks.end()?0.:advance(index));
        const std::vector<PlaybackMidiEvent> empty;
        const auto& lead=source==mixer_tracks.end()?empty:events[index];
        for (std::size_t voice = 0; voice < destinations.size(); ++voice)
            for (const auto track : destinations[voice]) {
                auto& destination=notes[track];
                destination.erase(std::remove_if(destination.begin(),destination.end(),[](const PlaybackMidiNote& note){return note.smart_arranger_enabled;}),destination.end());
                destination.insert(destination.end(),parts[voice].begin(),parts[voice].end());
                routed[track]=voice_controls(lead,events[track],static_cast<std::uint8_t>(voice));
            }
    }
    for(std::size_t i=0;i<events.size();++i)
        if(routed[i])events[i]=std::move(*routed[i]);
}

void append_smart_voicing(const Project& project, std::span<const Id> mixer_tracks,
                          const SmartVoicingRoute& route, std::vector<std::vector<PlaybackMidiNote>>& schedule) {
    if (schedule.size() != mixer_tracks.size())
        throw std::invalid_argument("Smart Voicing mixer schedule size mismatch");
    Id source_track=route.source;
    if(!route.whole_track){
        const auto clip=std::find_if(project.clips.begin(),project.clips.end(),
                                     [&](const Clip& value){return value.id==route.source;});
        if(clip==project.clips.end()||!clip->midi)return;
        source_track=clip->track;
    }
    if(std::find(mixer_tracks.begin(),mixer_tracks.end(),source_track)==mixer_tracks.end()||
       project.freeze_for(source_track))return;
    std::array<std::optional<std::size_t>,3> destinations{};
    for (std::size_t i = 0; i < destinations.size(); ++i) {
        const auto& id = route.harmony_tracks[i];
        if (!id) continue;
        const auto track = std::find_if(project.tracks.begin(),project.tracks.end(),
                                        [&](const Track& value) { return value.id == *id; });
        const auto mixer = std::find(mixer_tracks.begin(),mixer_tracks.end(),*id);
        if (track == project.tracks.end() || track->kind != TrackKind::instrument ||
            mixer == mixer_tracks.end() || project.freeze_for(*id)) continue;
        const auto index = static_cast<std::size_t>(mixer-mixer_tracks.begin());
        if (*id == source_track || std::find(destinations.begin(),destinations.end(),index) != destinations.end())
            throw std::invalid_argument("Smart Voicing requires distinct harmony destinations");
        destinations[i] = index;
    }
    if (std::none_of(destinations.begin(),destinations.end(),[](auto index){return index.has_value();})) return;
    const auto parts = compile_melody(project,route.settings,route.source,route.whole_track);
    for (std::size_t i = 0; i < destinations.size(); ++i) {
        if (!destinations[i]) continue;
        auto& notes = schedule[*destinations[i]];
        notes.insert(notes.end(),parts[i+1].begin(),parts[i+1].end());
        MidiPlayback validated;
        validated.prepare(notes);
    }
}
}
