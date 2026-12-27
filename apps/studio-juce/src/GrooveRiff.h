#pragma once
#include <mrs/core.hpp>
#include <mrs/musical.hpp>
#include <juce_core/juce_core.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// A performance riff, not a MIDI Groove timing template. No project, device,
// library filesystem or plugin state is touched by these source adapters.
namespace ui::groove_riff {
using Tick = mrs::Tick;
using Fields = std::map<std::string,std::string>;
inline constexpr std::size_t maxSourceBytes = 2*1024*1024;
inline constexpr std::size_t maxStoredBytes = 8*1024*1024;
inline constexpr std::size_t maxEvents = 32768;
inline constexpr Tick maxTicks = mrs::ppq*64*4096;

// Explicit string-ID -> sounding open-string MIDI pitch, chosen by the user.
struct SourceProfile {
    std::string name;
    std::map<int,int> openStrings;
    bool operator==(const SourceProfile&) const = default;
};
enum class EventKind { note, unpitched, unresolved };
struct Event {
    Tick start{}, end{}; // exclusive end, native project ticks
    std::optional<int> pitch, stringId, fret, releaseVelocity;
    int velocity{};
    EventKind kind{EventKind::unresolved};
    std::string articulation, legato; // canonical semantic roles, not MIDI keys
    Fields source; // original values (including timings, effects and unknown attributes)
    bool operator==(const Event&) const = default;
};
struct SourceChord {
    Tick start{}, end{};
    std::string root, quality, bass, symbol;
    Fields source;
    bool operator==(const SourceChord&) const = default;
};
struct SourceControl {
    std::string lane; Tick start{}; Fields source;
    bool operator==(const SourceControl&) const = default;
};
struct Riff {
    std::string name, sourceFormat, sourceVersion, key;
    int numerator{}, denominator{};
    std::optional<double> tempo;
    Tick length{};
    std::optional<Tick> loopStart, loopEnd;
    SourceProfile profile;
    Fields source;
    std::vector<Event> events;
    std::vector<SourceChord> chords;
    std::vector<SourceControl> controls;
    std::vector<std::string> warnings;
    bool operator==(const Riff&) const = default;
};
// BRiff 2.1 uses named roots and qualities (Maj/minor). Keep unsupported
// quality spellings visible but unharmonized. Never infer from MIDI notes.
inline std::vector<mrs::SourceChordMarker> sourceChordMarkers(const Riff& riff){
    std::vector<mrs::SourceChordMarker> result;
    result.reserve(riff.chords.size());
    const auto key=[&]()->std::optional<mrs::SmartVoicingKey>{
        const auto h=mrs::parse_chord_harmony(riff.key);
        if(!h)return {};
        if(h->intervals==0x91)return mrs::SmartVoicingKey{h->root,0xAB5};
        if(h->intervals==0x89)return mrs::SmartVoicingKey{h->root,0x5AD};
        return {};
    }();
    std::vector<const SourceChord*> ordered;ordered.reserve(riff.chords.size());
    for(const auto& chord:riff.chords)ordered.push_back(&chord);
    std::stable_sort(ordered.begin(),ordered.end(),[](auto a,auto b){return a->start<b->start;});
    for(std::size_t i=0;i<ordered.size();++i){
        const auto& c=*ordered[i];auto end=std::min(c.end,riff.length);
        // Keep explicit source gaps; if two ranges overlap, the later
        // authored marker takes precedence at its own onset.
        if(i+1<ordered.size())end=std::min(end,ordered[i+1]->start);
        if(c.start<0||c.start>=end)continue;
        std::string symbol=c.symbol,parsed;
        if(!symbol.empty())parsed=symbol;
        else if(!c.root.empty()){
            const auto quality=c.quality=="Maj"||c.quality=="major"||c.quality=="Major"?std::string{}:
                c.quality=="minor"||c.quality=="Minor"||c.quality=="Min"?"m":c.quality;
            symbol=c.root+quality;
            if(!c.bass.empty()&&c.bass!=c.root)symbol+="/"+c.bass;
            // Do not turn an omitted quality into a major chord.
            if(!c.quality.empty())parsed=symbol;
        }
        if(symbol.empty()||symbol.size()>256)continue;
        result.push_back({c.start,end,std::move(symbol),mrs::parse_chord_harmony(parsed),key,{}});
    }
    return result;
}


inline void require(bool condition,const char* message){if(!condition)throw std::invalid_argument(message);}
inline std::string get(const Fields& f,std::string_view key){auto i=f.find(std::string(key));return i==f.end()?std::string{}:i->second;}
inline int integer(std::string_view s,int low,int high){int number{};const auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),number);require(!s.empty()&&error==std::errc{}&&end==s.data()+s.size()&&number>=low&&number<=high,"Invalid riff integer");return number;}
inline double number(std::string_view s,double low,double high){double value{};const auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),value);require(!s.empty()&&error==std::errc{}&&end==s.data()+s.size()&&std::isfinite(value)&&value>=low&&value<=high,"Invalid riff number");return value;}
// A control point with equal normalized time/value proportions lies on the
// straight segment. Everything else remains an explicit approximation until
// the vendor's exact curve encoding is verified against MIDI export.
inline bool hasNonlinearControlPoint(const Fields& f){
    const bool x=f.contains("curvePointTickProp"),y=f.contains("curvePointValueProp");
    if(!x&&!y)return false;
    if(!x||!y)return true;
    try{return std::abs(number(get(f,"curvePointTickProp"),0.,1.)-number(get(f,"curvePointValueProp"),0.,1.))>1.e-6;}
    catch(const std::exception&){return true;}
}
inline std::optional<int> optionalInt(const Fields& f,std::string_view k,int low,int high){if(!f.contains(std::string(k)))return {};return integer(get(f,k),low,high);}
inline juce::String string(const std::string& value){return juce::String::fromUTF8(value.data(),static_cast<int>(value.size()));}
inline Fields attributes(const juce::XmlElement& node){Fields f;require(node.getNumAttributes()<=128,"Too many XML fields");for(int i=0;i<node.getNumAttributes();++i){auto name=node.getAttributeName(i).toStdString(),value=node.getAttributeValue(i).toStdString();require(name.size()<=128&&value.size()<=4096,"Oversized XML field");f.emplace(std::move(name),std::move(value));}return f;}
// BRiff and the canonical schema use shallow, attribute-only XML. Reject DTD,
// entity declarations and pathological nesting before calling the existing parser.
inline std::unique_ptr<juce::XmlElement> boundedXml(std::string_view bytes,std::size_t limit){
    require(!bytes.empty()&&bytes.size()<=limit&&bytes.find('\0')==std::string_view::npos,"Invalid or oversized riff XML");
    std::size_t count{};int depth{};char quote{};bool inTag{};std::size_t tagStart{};
    for(std::size_t i=0;i<bytes.size();++i){const char c=bytes[i];if(!inTag){if(c!='<')continue;
        if(bytes.substr(i,4)=="<!--"){auto end=bytes.find("-->",i+4);require(end!=std::string_view::npos,"Malformed XML comment");i=end+2;continue;}
        require(bytes.substr(i,2)!="<!","DTD, external entities and declarations are unsupported");inTag=true;tagStart=i;require(++count<=maxEvents*5,"Too many XML elements");continue;}
        if(quote){if(c==quote)quote=0;continue;}if(c=='\''||c=='\"'){quote=c;continue;}
        require(c!='<',"Malformed XML tag");if(c!='>')continue;
        const bool declaration=bytes[tagStart+1]=='?', closing=bytes[tagStart+1]=='/', empty=i>tagStart+1&&bytes[i-1]=='/';
        if(!declaration){if(closing)--depth;else if(!empty)++depth;require(depth>=0&&depth<=8,"XML nesting exceeds riff schema");}inTag=false;
    }
    require(!inTag&&!quote&&depth==0,"Malformed XML nesting");
    auto node=juce::XmlDocument::parse(juce::String::fromUTF8(bytes.data(),static_cast<int>(bytes.size())));require(node!=nullptr,"Malformed riff XML");return node;
}
inline std::pair<int,int> fraction(std::string_view s){const auto slash=s.find('/');require(slash!=std::string_view::npos,"Missing riff fraction");return {integer(s.substr(0,slash),1,64),integer(s.substr(slash+1),1,256)};}
inline Tick tick(double value){require(value>=0&&value<=static_cast<double>(maxTicks),"Riff timing outside bounds");return static_cast<Tick>(std::llround(value));}
inline void warn(Riff& r,std::string s){if(std::find(r.warnings.begin(),r.warnings.end(),s)!=r.warnings.end())return;if(r.warnings.size()<127)r.warnings.push_back(std::move(s));else if(r.warnings.size()==127)r.warnings.push_back("Additional source warnings retained in event metadata");}
inline std::string documentedFxRole(std::string_view value){
    // Exact names published in the Main Panel manuals. Undocumented BRiff
    // abbreviations still require an actual export, not inferred spellings.
    if(value=="Scratch")return "scratch-1";
    if(value=="Breath")return "fx-breath";
    if(value=="Raking")return "fx-raking";
    if(value=="Muting")return "fx-muting";
    if(value=="Downstroke Noise")return "fx-downstroke-noise";
    if(value=="Upstroke Noise")return "fx-upstroke-noise";
    if(value=="Left-Hand Slap Noise"||value=="Left-Hand Slap")return "slap-left";
    if(value=="Right-Hand Slap Noise"||value=="Right-Hand Slap")return "slap-right";
    if(value=="Hit Rim (Mute)")return "fx-hit-rim-mute";
    if(value=="Hit Rim (Open)")return "fx-hit-rim-open";
    if(value=="Hit Rim")return "fx-hit-rim";
    if(value=="Hit Top (Palm Mute)")return "fx-hit-top-palm";
    if(value=="Hit Top (Finger Mute)")return "fx-hit-top-finger";
    if(value=="Hit Top (Mute)"||value=="Hit Top(mute)")return "fx-hit-top-mute";
    if(value=="Hit Top (Open)"||value=="Hit Top(open)")return "fx-hit-top-open";
    if(!value.starts_with("FX Slide")&&!value.starts_with("Fx Slide"))return {};
    for(int string=2;string<=6;++string){
        const auto suffix=std::to_string(string);
        if(value=="FX Slide and Return on string "+suffix||value=="Fx Slide Turn "+suffix||value=="FX Slide Turn "+suffix)return "fx-slide-return-"+suffix;
        if(value=="FX Slide Down on string "+suffix||value=="Fx Slide Down "+suffix||value=="FX Slide Down "+suffix)return "fx-slide-down-"+suffix;
    }
    return {};
}
inline std::string role(const std::string& v){if(auto fx=documentedFxRole(v);!fx.empty())return fx;if(v=="Sus"||v=="Sustain")return "sustain";if(v=="PM"||v=="Palm Mute")return "palm-mute";if(v=="DN"||v=="Dead Note")return "dead-note";if(v=="Slap Left")return "slap-left";if(v=="Slap Right")return "slap-right";if(v=="Legato Slide"||v=="LS")return "legato-slide";if(v=="SI")return "slide-in";if(v=="STA"||v=="Sta"||v=="Staccato")return "staccato";if(v=="Slap")return "slap";if(v=="Pop")return "pop";if(v=="PopX"||v=="Pop X"||v=="Dead Pop")return "dead-pop";if(v=="Slap X"||v=="Dead Slap")return "dead-slap";if(v=="String Slap"||v=="Single String Slap")return "string-slap";if(v=="Rep"||v=="Repeat Note")return "repeat-note";if(v=="Artificial Harmonic")return "artificial-harmonic";if(v=="Mor"||v=="Mordent")return "mordent";if(v=="Tap")return "tap";if(v=="Acc")return "accent";if(v=="Scratch 1")return "scratch-1";if(v=="Scratch 2")return "scratch-2";if(v=="FX Slide 1")return "fx-slide-1";if(v=="FX Slide 2")return "fx-slide-2";if(v=="FX Slide 3")return "fx-slide-3";if(v=="FX Slide 4")return "fx-slide-4";if(v=="Slide In"||v=="Slide In from below")return "slide-in";if(v=="Slide Out"||v=="Slide Out downwards")return "slide-out";if(v=="1/4 Slide Out")return "slide-out-quarter";if(v=="1/8 Slide Out")return "slide-out-eighth";if(v=="HP"||v=="Hammer-On/Pull-Off")return "hammer-on-pull-off";if(v=="NH"||v=="Natural Harmonic"||v=="Natural Harmonics")return "natural-harmonic";if(v.empty()||v=="No Legato")return {};return "unmapped:"+v;}
inline bool isUnpitched(const std::string& v){return v=="slap-left"||v=="slap-right"||v=="string-slap"||v=="scratch-1"||v=="scratch-2"||v.starts_with("fx-");}
inline void validateProfile(const SourceProfile& p){require(p.name.size()<=512&&p.openStrings.size()<=16,"Invalid source profile");for(const auto& [id,pitch]:p.openStrings)require(id>=0&&id<=15&&pitch>=0&&pitch<=127,"Invalid source string tuning");}
inline void validate(const Riff& r){
    validateProfile(r.profile);require(!r.name.empty()&&r.name.size()<=512&&r.length>0&&r.length<=maxTicks&&r.numerator>=1&&r.numerator<=64&&r.denominator>=1&&r.denominator<=64&&(r.denominator&(r.denominator-1))==0,"Invalid riff header");
    require(!r.tempo||(std::isfinite(*r.tempo)&&*r.tempo>=1&&*r.tempo<=1000),"Invalid riff tempo");
    require(r.loopStart.has_value()==r.loopEnd.has_value()&&(!r.loopStart||(*r.loopStart>=0&&*r.loopEnd>*r.loopStart&&*r.loopEnd<=r.length)),"Invalid riff loop");
    require(r.events.size()<=maxEvents&&r.chords.size()<=4096&&r.controls.size()<=8192,"Riff exceeds event capacity");
    for(const auto& e:r.events){require(e.start>=0&&e.end>e.start&&e.end<=r.length&&e.velocity>=0&&e.velocity<=127&&(!e.releaseVelocity||(*e.releaseVelocity>=0&&*e.releaseVelocity<=127))&&(!e.pitch||(*e.pitch>=0&&*e.pitch<=127))&&((e.kind==EventKind::note)==e.pitch.has_value()),"Invalid riff event");require(!e.stringId||(*e.stringId>=0&&*e.stringId<=15),"Invalid string ID");require(!e.fret||(*e.fret>=0&&*e.fret<=96),"Invalid fret");}
    for(const auto& c:r.controls)require(c.lane.starts_with("cc-")&&c.lane.size()<=128&&c.start>=0&&c.start<=r.length,"Invalid source control");
    for(const auto& c:r.chords)require(c.start>=0&&c.end>c.start&&c.end<=r.length&&(!c.root.empty()||!c.symbol.empty()),"Invalid source chord");
}
inline Riff importAmple(std::string_view bytes,std::string name,SourceProfile profile={}){
    auto root=boundedXml(bytes,maxSourceBytes);require(root->hasTagName("Riff"),"Expected Ample Sound Riff");Riff r;r.name=std::move(name);r.profile=std::move(profile);validateProfile(r.profile);r.source=attributes(*root);r.sourceVersion=get(r.source,"Ver");
    const bool ppqFormat=r.source.contains("PPQBase");r.sourceFormat=ppqFormat?"ample.briff.ppq":"ample.briff.grid";if(r.sourceVersion.empty())r.sourceVersion=ppqFormat?"unknown":"legacy";
    const auto [numerator,denominator]=fraction(get(r.source,"Time-Signature"));r.numerator=numerator;r.denominator=denominator;require(denominator<=64&&(denominator&(denominator-1))==0,"Invalid meter denominator");
    const Tick measureTicks=mrs::ppq*4*numerator/denominator;
    double scale{};if(ppqFormat)scale=static_cast<double>(mrs::ppq)/integer(get(r.source,"PPQBase"),1,1000000);else{const auto [q,d]=fraction(get(r.source,"Quantize"));scale=static_cast<double>(mrs::ppq)*4*q/d;}
    if(r.source.contains("Tempo"))r.tempo=number(get(r.source,"Tempo"),1,1000);
    r.key=get(r.source,"Key");
    int measures=optionalInt(r.source,"Measures",1,4096).value_or(0);
    auto position=[&](const Fields& f,std::string_view k,Tick base,bool begin){auto value=number(get(f,k),ppqFormat?0.:1.,static_cast<double>(maxTicks));if(!ppqFormat&&begin)value-=1.;return tick(static_cast<double>(base)+value*scale);};
    auto addEvent=[&](const juce::XmlElement& note,Tick base,std::optional<int> stringId){
        require(note.hasTagName("Note")&&!note.getFirstChildElement(),"Unsupported BRiff note child");require(r.events.size()<maxEvents,"Too many riff events");
        Event e;e.source=attributes(note);e.stringId=stringId;e.fret=optionalInt(e.source,"Fret",0,96);e.start=position(e.source,"Begin",base,true);e.end=position(e.source,"End",base,false);e.velocity=integer(get(e.source,"Velocity"),0,127);e.releaseVelocity=optionalInt(e.source,"Off-Velocity",0,127);e.articulation=role(get(e.source,"Articulation"));e.legato=role(get(e.source,"Legato"));
        // Legacy Begin and End denote one-based inclusive grid cells. A
        // single-cell event has equal source indices (not zero duration).
        // Preserve Duration-Percentage verbatim instead of assuming DSP semantics.
        if(e.source.contains("NoteID"))e.pitch=optionalInt(e.source,"NoteID",0,127);
        // Open-string inference and explicit tuning are applied after all
        // source notes have been read. A later exact NoteID/fret can establish
        // the string's pitch even if an earlier note omits NoteID.
        // FX and Leg flags identify source control/technique events, not musical pitches.
        // Root legato markers may carry no articulation name, but never require tuning.
        const bool sourceEffect=!e.pitch&&!stringId&&(get(e.source,"FX")=="1"||get(e.source,"Leg")=="1");
        if(sourceEffect&&get(e.source,"Leg")=="1"){
            const auto legType=get(e.source,"LegType");
            e.articulation=legType=="SO"?"slide-out-marker":legType=="BZ"?"buzz-marker":"unmapped:Leg "+legType;
        }
        e.kind=e.pitch?EventKind::note:((sourceEffect||isUnpitched(e.articulation))&&!e.fret?EventKind::unpitched:EventKind::unresolved);
        if(e.articulation.starts_with("unmapped:")||e.legato.starts_with("unmapped:"))warn(r,"Unmapped articulation or legato retained");
        for(const auto& technique:{e.articulation,e.legato})if(technique.starts_with("unmapped:")&&r.warnings.size()<120)warn(r,"Unsupported technique: "+technique.substr(9));
        if(sourceEffect&&e.articulation.empty())warn(r,"FX without a known type retained without pitch");
        if(!e.legato.empty()&&!e.articulation.empty()&&e.articulation!="sustain"&&r.warnings.size()<120)warn(r,"Combined technique requires mapping: "+e.articulation+"+"+e.legato);
        if(!e.source.contains("Articulation")&&!sourceEffect)warn(r,"Missing source articulation");
        require(e.end>e.start,"Invalid BRiff note duration");r.events.push_back(std::move(e));
    };
    auto addString=[&](const juce::XmlElement& node,Tick base){
        const auto stringFields=attributes(node);const int stringId=integer(get(stringFields,"ID"),0,15);
        for(const auto* note:node.getChildIterator())addEvent(*note,base,stringId);
    };
    for(const auto* node:root->getChildIterator()){
        if(node->hasTagName("String")){require(ppqFormat,"Expected legacy Measure container");addString(*node,0);}
        else if(node->hasTagName("Measure")){require(!ppqFormat,"Unexpected Measure in PPQ riff");const auto id=integer(node->getStringAttribute("ID").toStdString(),1,4096);measures=std::max(measures,id);for(const auto* lane:node->getChildIterator()){if(lane->hasTagName("String"))addString(*lane,measureTicks*(id-1));else if(lane->hasTagName("Note"))addEvent(*lane,measureTicks*(id-1),{});else throw std::invalid_argument("Unsupported measure child");}}
        else if(node->hasTagName("Note")&&ppqFormat)addEvent(*node,0,{});
        else if(ppqFormat&&node->getTagName().startsWith("cc-")){
            const auto lane=node->getTagName().toStdString();
            require(lane.size()<=128&&!node->getNumAttributes(),"Unsupported BRiff automation container");
            for(const auto* point:node->getChildIterator()){
                require(point->hasTagName("p")&&!point->getFirstChildElement()&&r.controls.size()<8192,"Unsupported BRiff control point");
                auto fields=attributes(*point);
                auto at=position(fields,"tick",0,true);
                const auto type=get(fields,"curveType");
                if(lane=="cc-Bend")warn(r,"Pitch Bend source scale is not documented; signed range approximated");
                else{
                    const auto code=std::string_view(lane).substr(3,lane.find('.',3)==std::string::npos?std::string::npos:lane.find('.',3)-3);
                    try{integer(code,0,127);}catch(const std::exception&){warn(r,"Unsupported controller retained: "+lane);}
                }
                if(type=="curve"&&hasNonlinearControlPoint(fields))warn(r,"Custom "+lane+" curve retained; playback uses linear approximation");
                if(type!="curve"&&type!="stair")warn(r,"Unknown "+lane+" curve type retained: "+type);
                r.controls.push_back({lane,at,std::move(fields)});
            }
        }
        else if(node->hasTagName("Chord")){require(ppqFormat&&!node->getFirstChildElement(),"Unsupported BRiff chord container");SourceChord c;c.source=attributes(*node);c.start=position(c.source,"Begin",0,true);c.end=position(c.source,"End",0,false);c.root=get(c.source,"RootNote");c.quality=get(c.source,"ChordType");c.bass=get(c.source,"BassNote");require(r.chords.size()<4096,"Too many riff chords");r.chords.push_back(std::move(c));}
        else throw std::invalid_argument("Unsupported BRiff XML element");
    }
    // A consistent source NoteID minus fret is a sufficient open-string
    // reference, but inconsistent or out-of-range observations are not.
    std::map<int,int> inferred;
    for(const auto& e:r.events)if(e.stringId&&e.fret&&e.pitch){
        const int pitch=*e.pitch-*e.fret;
        auto [at,inserted]=inferred.try_emplace(*e.stringId,pitch>=0?pitch:-1);
        if(!inserted&&at->second!=pitch)at->second=-1;
    }
    for(const auto& e:r.events)if(e.kind==EventKind::unresolved&&e.stringId&&e.fret&&e.velocity&&
        !string(get(e.source,"Muted")).equalsIgnoreCase("true")){
        const auto at=inferred.find(*e.stringId);
        if(at!=inferred.end()&&at->second>=0&&at->second+*e.fret>127)at->second=-1;
    }
    for(auto& e:r.events)if(e.kind==EventKind::unresolved){
        if(e.stringId&&e.fret){
            const auto id=*e.stringId;const auto fromSource=inferred.find(id);
            if(fromSource!=inferred.end()&&fromSource->second>=0)r.profile.openStrings[id]=fromSource->second;
            const auto tuning=r.profile.openStrings.find(id);
            if(tuning!=r.profile.openStrings.end()){
                const int pitch=tuning->second+*e.fret;
                if(pitch>127&&(!e.velocity||string(get(e.source,"Muted")).equalsIgnoreCase("true")))continue;
                require(pitch<=127,"Resolved note outside MIDI range");e.pitch=pitch;e.kind=EventKind::note;
            }
        }
        if(e.kind==EventKind::unresolved)warn(r,"Source pitch unresolved: import with the original instrument tuning");
    }
    require(measures>0,"Riff measure count missing");r.length=measureTicks*measures;
    if(!get(r.source,"Chord").empty()&&r.chords.empty()){SourceChord c;c.start=0;c.end=r.length;c.symbol=get(r.source,"Chord");c.source.emplace("Chord",c.symbol);r.chords.push_back(std::move(c));}
    if(get(r.source,"loopMode")=="true"){r.loopStart=position(r.source,"loopStart",0,true);r.loopEnd=position(r.source,"loopEnd",0,false);}
    std::stable_sort(r.events.begin(),r.events.end(),[](const Event& a,const Event& b){return a.start<b.start;});std::stable_sort(r.chords.begin(),r.chords.end(),[](const SourceChord& a,const SourceChord& b){return a.start<b.start;});
    validate(r);return r;
}
// Canonical independent XML. Source attributes are retained as attributes on a
// separate node, so future importer/mapper versions can interpret unknown fields.
inline void storeFields(juce::XmlElement& parent,const Fields& f){auto* child=parent.createNewChildElement("Source");for(const auto& [k,v]:f)child->setAttribute(string(k),string(v));}
inline Fields readFields(const juce::XmlElement& parent){auto* node=parent.getChildByName("Source");require(node!=nullptr&&!node->getFirstChildElement(),"Missing riff source metadata");return attributes(*node);}
inline void putOptional(juce::XmlElement& e,const char* key,const std::optional<int>& value){if(value)e.setAttribute(key,*value);}
inline void putTick(juce::XmlElement& e,const char* key,Tick value){e.setAttribute(key,juce::String(static_cast<juce::int64>(value)));}
inline Tick readTick(const juce::XmlElement& e,const char* key){const auto s=e.getStringAttribute(key).toStdString();Tick value{};const auto [end,ec]=std::from_chars(s.data(),s.data()+s.size(),value);require(!s.empty()&&end==s.data()+s.size()&&ec==std::errc{}&&value>=0&&value<=maxTicks,"Invalid canonical riff tick");return value;}
inline std::string encode(const Riff& r){
    validate(r);juce::XmlElement root("MRGroove");root.setAttribute("schema",r.controls.empty()?1:2);root.setAttribute("name",string(r.name));root.setAttribute("format",string(r.sourceFormat));root.setAttribute("sourceVersion",string(r.sourceVersion));root.setAttribute("key",string(r.key));root.setAttribute("numerator",r.numerator);root.setAttribute("denominator",r.denominator);putTick(root,"length",r.length);if(r.tempo)root.setAttribute("tempo",*r.tempo);if(r.loopStart){putTick(root,"loopStart",*r.loopStart);putTick(root,"loopEnd",*r.loopEnd);}storeFields(root,r.source);
    auto* profile=root.createNewChildElement("Profile");profile->setAttribute("name",string(r.profile.name));for(const auto& [id,pitch]:r.profile.openStrings){auto* item=profile->createNewChildElement("String");item->setAttribute("id",id);item->setAttribute("pitch",pitch);}
    for(const auto& c:r.chords){auto* node=root.createNewChildElement("Chord");putTick(*node,"start",c.start);putTick(*node,"end",c.end);node->setAttribute("root",string(c.root));node->setAttribute("quality",string(c.quality));node->setAttribute("bass",string(c.bass));node->setAttribute("symbol",string(c.symbol));storeFields(*node,c.source);}
    for(const auto& e:r.events){auto* node=root.createNewChildElement("Event");putTick(*node,"start",e.start);putTick(*node,"end",e.end);node->setAttribute("kind",static_cast<int>(e.kind));node->setAttribute("velocity",e.velocity);putOptional(*node,"pitch",e.pitch);putOptional(*node,"stringId",e.stringId);putOptional(*node,"fret",e.fret);putOptional(*node,"offVelocity",e.releaseVelocity);node->setAttribute("articulation",string(e.articulation));node->setAttribute("legato",string(e.legato));storeFields(*node,e.source);}
    for(const auto& c:r.controls){auto* control=root.createNewChildElement("Control");control->setAttribute("lane",string(c.lane));putTick(*control,"start",c.start);storeFields(*control,c.source);}
    for(const auto& w:r.warnings)root.createNewChildElement("Warning")->setAttribute("text",string(w));
    auto output=root.toString().toStdString();require(output.size()<=maxStoredBytes,"Canonical riff exceeds storage limit");return output;
}
inline Riff decode(std::string_view source){
    auto root=boundedXml(source,maxStoredBytes);require(root->hasTagName("MRGroove")&&(root->getStringAttribute("schema")=="1"||root->getStringAttribute("schema")=="2"),"Unsupported MR Groove schema");const auto h=attributes(*root);Riff r;r.name=get(h,"name");r.sourceFormat=get(h,"format");r.sourceVersion=get(h,"sourceVersion");r.key=get(h,"key");r.numerator=integer(get(h,"numerator"),1,64);r.denominator=integer(get(h,"denominator"),1,64);r.length=readTick(*root,"length");if(h.contains("tempo"))r.tempo=number(get(h,"tempo"),1,1000);if(h.contains("loopStart")||h.contains("loopEnd")){r.loopStart=readTick(*root,"loopStart");r.loopEnd=readTick(*root,"loopEnd");}r.source=readFields(*root);bool profileRead{};
    for(const auto* node:root->getChildIterator()){
        if(node->hasTagName("Source"))continue;
        const auto f=attributes(*node);
        if(node->hasTagName("Profile")){require(!profileRead,"Duplicate riff source profile");profileRead=true;r.profile.name=get(f,"name");for(const auto* lane:node->getChildIterator()){require(lane->hasTagName("String")&&!lane->getFirstChildElement(),"Invalid source profile node");auto a=attributes(*lane);require(r.profile.openStrings.emplace(integer(get(a,"id"),0,15),integer(get(a,"pitch"),0,127)).second,"Duplicate source string");}}
        else if(node->hasTagName("Chord")){require(r.chords.size()<4096,"Too many canonical chords");SourceChord c;c.start=readTick(*node,"start");c.end=readTick(*node,"end");c.root=get(f,"root");c.quality=get(f,"quality");c.bass=get(f,"bass");c.symbol=get(f,"symbol");c.source=readFields(*node);r.chords.push_back(std::move(c));}
        else if(node->hasTagName("Event")){require(r.events.size()<maxEvents,"Too many canonical events");Event e;e.start=readTick(*node,"start");e.end=readTick(*node,"end");e.kind=static_cast<EventKind>(integer(get(f,"kind"),0,2));e.velocity=integer(get(f,"velocity"),0,127);e.pitch=optionalInt(f,"pitch",0,127);e.stringId=optionalInt(f,"stringId",0,15);e.fret=optionalInt(f,"fret",0,96);e.releaseVelocity=optionalInt(f,"offVelocity",0,127);e.articulation=get(f,"articulation");e.legato=get(f,"legato");e.source=readFields(*node);r.events.push_back(std::move(e));}
        else if(node->hasTagName("Control")){require(r.controls.size()<8192,"Too many canonical controls");r.controls.push_back({get(f,"lane"),readTick(*node,"start"),readFields(*node)});}
        else if(node->hasTagName("Warning")){require(r.warnings.size()<128,"Too many riff warnings");r.warnings.push_back(get(f,"text"));}
        else throw std::invalid_argument("Unknown canonical riff node");
    }
    require(profileRead,"Missing riff profile");
    // Upgrade previously unknown but now documented Ample roles on read;
    // never rewrite or discard original source fields.
    if(r.sourceFormat=="ample.briff.ppq"||r.sourceFormat=="ample.briff.grid"){
        bool upgraded{};
        for(auto& e:r.events){
            auto upgrade=[&](std::string& value){if(!value.starts_with("unmapped:"))return;auto known=role(value.substr(9));if(!known.empty()&&!known.starts_with("unmapped:")){value=std::move(known);upgraded=true;}};
            upgrade(e.articulation);upgrade(e.legato);
        }
        if(upgraded&&std::none_of(r.events.begin(),r.events.end(),[](const Event& e){return e.articulation.starts_with("unmapped:")||e.legato.starts_with("unmapped:");}))
            std::erase(r.warnings,std::string("Unmapped articulation or legato retained"));
        if(upgraded)std::erase_if(r.warnings,[&](const std::string& w){return w.starts_with("Unsupported technique: ")&&!role(w.substr(23)).starts_with("unmapped:");});
    }
    validate(r);return r;
}
} // namespace ui::groove_riff
