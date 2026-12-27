#pragma once
#include "GrooveRiffLibrary.h"
#include <mrs/sha256.hpp>
#include <cctype>
#include <sstream>
#include <iomanip>

namespace ui::groove_riff {
using Overrides=std::map<std::string,std::string>; // canonical role -> stable target row id
inline std::string normalizedName(std::string_view value){std::string result;for(const unsigned char c:value)if(c<128&&std::isalnum(c))result+=static_cast<char>(std::tolower(c));return result;}
inline std::string mapRole(std::string_view value){const auto name=normalizedName(value);if(name=="sus"||name=="sustain")return "sustain";if(name=="pm"||name=="palmmute")return "palm-mute";if(name=="dn"||name=="deadnote")return "dead-note";if(name=="slapleft")return "slap-left";if(name=="slapright")return "slap-right";if(name=="legatoslide"||name=="slidelegato")return "legato-slide";if(name=="slideout")return "slide-out";if(name=="hammeronpulloff"||name=="hammeronandpulloff")return "hammer-on-pull-off";return {};}
inline std::string eventRole(const Event& e){if(e.legato.empty())return e.articulation;if(e.articulation.empty()||e.articulation=="sustain")return e.legato;return e.articulation+"+"+e.legato;}
inline const mrs::Articulation* mappedRow(const mrs::ArticulationMap& map,const Overrides& overrides,const std::string& semantic){
    const auto explicitRow=overrides.find(semantic);if(explicitRow!=overrides.end()){const auto found=std::ranges::find(map.rows,explicitRow->second,&mrs::Articulation::id);return found==map.rows.end()?nullptr:&*found;}
    if(semantic.empty()||semantic.starts_with("unmapped:"))return nullptr;
    const mrs::Articulation* matched=nullptr;for(const auto& row:map.rows)if(mapRole(row.name)==semantic){if(matched)return nullptr;matched=&row;}return matched;
}
inline std::vector<std::string> usedRoles(const Riff& r){std::vector<std::string> values;for(const auto& e:r.events){const auto roleName=eventRole(e);if(!roleName.empty()&&std::find(values.begin(),values.end(),roleName)==values.end())values.push_back(roleName);}std::sort(values.begin(),values.end());return values;}
// Content-address the exact target map, including row identity and switch behavior.
// A different revision must not silently reuse the assignment of a coincidentally named map.
inline std::string mapKey(const mrs::ArticulationMap& map){std::ostringstream s;s<<std::quoted(map.name)<<' '<<std::quoted(map.default_id)<<' '<<map.lead_ms<<' '<<map.pulse_ms;for(const auto& row:map.rows)s<<' '<<std::quoted(row.id)<<' '<<std::quoted(row.name)<<' '<<row.pitch<<' '<<row.velocity<<' '<<row.channel<<' '<<row.momentary;return mrs::sha256(s.str());}
inline Overrides readOverrides(const juce::File& root,const mrs::ArticulationMap& map){const auto file=root.getChildFile(mapKey(map)+".xml");if(!file.exists())return {};auto xml=boundedXml(readBoundedFile(file,256*1024),256*1024);require(xml->hasTagName("GrooveArticulationMap")&&xml->getStringAttribute("version")=="1"&&xml->getStringAttribute("target")==string(mapKey(map)),"Invalid Groove mapping profile");Overrides result;for(const auto* node:xml->getChildIterator()){require(node->hasTagName("Mapping")&&result.size()<512,"Invalid mapping row");auto f=attributes(*node);auto semantic=get(f,"role"),id=get(f,"id");require(!semantic.empty()&&!id.empty()&&std::ranges::find(map.rows,id,&mrs::Articulation::id)!=map.rows.end()&&result.emplace(semantic,id).second,"Unknown or duplicate map row");}
    // Preserve user-created bindings from before DN became a first-class role.
    // Prefer a new explicit assignment if both spellings exist.
    for(const auto* oldRole:{"unmapped:DN","unmapped:Dead Note"}){
        if(const auto old=result.find(oldRole);old!=result.end()){
            result.try_emplace("dead-note",old->second);result.erase(old);
        }
    }
    return result;
}
inline void writeOverrides(const juce::File& root,const mrs::ArticulationMap& map,const Overrides& overrides){require(overrides.size()<=512&&root.createDirectory().wasOk()&&!root.isSymbolicLink(),"Cannot save Groove mappings");const auto file=root.getChildFile(mapKey(map)+".xml");require(!file.isSymbolicLink(),"Invalid mapping file");juce::XmlElement xml("GrooveArticulationMap");xml.setAttribute("version",1);xml.setAttribute("target",string(mapKey(map)));for(const auto& [semantic,id]:overrides){require(!semantic.empty()&&std::ranges::find(map.rows,id,&mrs::Articulation::id)!=map.rows.end(),"Unknown target articulation");auto* node=xml.createNewChildElement("Mapping");node->setAttribute("role",string(semantic));node->setAttribute("id",string(id));}auto encoded=xml.toString().toStdString();juce::TemporaryFile temp(file);require(temp.getFile().replaceWithData(encoded.data(),encoded.size())&&temp.overwriteTargetFileWithTemporary(),"Cannot write Groove mappings");}
// A single family profile, with internal model/version policy. Modern tables:
// https://amplesound.net/en/Main_Panel_Manual-ABJ.pdf (and ABP, ABY,
// ABJF, ABU, ABA, ABTR6, AMR). Legacy: https://amplesound.net/en/tutorial-b.asp.
// C0 is absolute MIDI 24. Unknown version must not send conflicting slots.
enum class InstrumentProfile {
    ampleBass, ampleMetal, // common modern nonmetal, explicit legacy Metal
    ampleJ, ampleP, ampleY, ampleJF, ampleUpright, ampleAcoustic, ampleTR6, ampleRay5,
    ampleLegacyBass, ampleLegacyJP, ampleMetalUnknown,
    ampleJUnknown, amplePUnknown, ampleYUnknown, ampleJFUnknown,
    ampleUprightUnknown, ampleAcousticUnknown, ampleTR6Unknown, unverified
};
inline bool knownJP(InstrumentProfile p){return p==InstrumentProfile::ampleJ||p==InstrumentProfile::ampleP||p==InstrumentProfile::ampleLegacyJP||p==InstrumentProfile::ampleJUnknown||p==InstrumentProfile::amplePUnknown;}
inline bool knownY(InstrumentProfile p){return p==InstrumentProfile::ampleY||p==InstrumentProfile::ampleYUnknown;}
inline bool knownJF(InstrumentProfile p){return p==InstrumentProfile::ampleJF||p==InstrumentProfile::ampleJFUnknown;}
inline bool knownUpright(InstrumentProfile p){return p==InstrumentProfile::ampleUpright||p==InstrumentProfile::ampleUprightUnknown;}
inline bool knownAcoustic(InstrumentProfile p){return p==InstrumentProfile::ampleAcoustic||p==InstrumentProfile::ampleAcousticUnknown;}
inline bool knownStandardFX(InstrumentProfile p){return knownJP(p)||knownY(p)||knownJF(p)||knownUpright(p)||knownAcoustic(p);}
inline std::optional<int> profilePitch(InstrumentProfile profile,const std::string& semantic){
    using P=InstrumentProfile;
    if(profile==P::unverified)return {};
    const bool oldMetal=profile==P::ampleMetal, modernMetal=profile==P::ampleRay5;
    const bool standardFX=knownStandardFX(profile), tr6=profile==P::ampleTR6;
    const bool modernJP=profile==P::ampleJ||profile==P::ampleP;
    const bool modernStandard=modernJP||profile==P::ampleY||profile==P::ampleJF||profile==P::ampleUpright||profile==P::ampleAcoustic;
    if(semantic=="sustain"||semantic=="accent")return 24;
    if(semantic=="slide-in"||semantic=="slide-out"||semantic=="slide-out-quarter"||semantic=="slide-out-eighth"||semantic=="slide-out-marker")return 27;
    if(profile==P::ampleMetalUnknown)return {}; // old/modern AMR switch slots conflict
    if(semantic=="palm-mute"||semantic=="dead-note")return oldMetal?24:26;
    if(semantic=="natural-harmonic"&&!oldMetal)return 25;
    if(semantic=="legato-slide")return oldMetal?25:28;
    if(semantic=="hammer-on-pull-off")return oldMetal?26:29;
    if(semantic=="repeat-note"&&(modernJP||profile==P::ampleY||profile==P::ampleJF||modernMetal))return 30;
    if(semantic=="staccato"&&profile==P::ampleLegacyJP)return 30;
    if((semantic=="slap"||semantic=="dead-slap")&&(knownJP(profile)||knownY(profile)||knownJF(profile)||knownAcoustic(profile)||tr6))return 31;
    if(semantic=="tap"&&(knownJP(profile)||knownY(profile)||tr6))return 32;
    if(semantic=="artificial-harmonic"&&profile==P::ampleJF)return 32;
    if(semantic=="pop"||semantic=="dead-pop"){
        if(tr6)return 30;
        if(knownJP(profile)||knownY(profile)||knownJF(profile))return 33;
        return {}; // ABA Pop selection depends on string and combined/velocity mode
    }
    if(semantic=="slap-left"){if(modernMetal)return 83;if(oldMetal)return 82;if(standardFX||tr6)return 92;}
    if(semantic=="slap-right"){if(modernMetal)return 84;if(oldMetal)return 83;if(standardFX||tr6)return 93;}
    if(semantic=="scratch-1"&&(standardFX||tr6||modernMetal||oldMetal))return 89;
    if(semantic=="scratch-2"&&(knownJP(profile)||knownY(profile)||knownJF(profile)||knownAcoustic(profile)||modernMetal||oldMetal))return 90;
    if(semantic=="string-slap"&&(modernStandard||tr6))return 91;
    // Numbered BRiff FX Slide names documented against four-string E/A
    // positions. Different 5/6-string maps must not interpret these numbers
    // as equivalent commands without an actual source export.
    if(standardFX){
        if(semantic=="fx-slide-1")return 94;
        if(semantic=="fx-slide-2")return 95;
        if(semantic=="fx-slide-3")return 96;
        if(semantic=="fx-slide-4")return 97;
    }
    if(oldMetal){
        if(semantic=="fx-slide-1")return 92;
        if(semantic=="fx-slide-2")return 93;
        if(semantic=="fx-slide-3")return 94;
        if(semantic=="fx-slide-4")return 95;
    }
    // Modern model-specific FX, not substitutions for pitched techniques.
    if(profile==P::ampleUpright){
        if(semantic=="fx-breath")return 90;
        if(semantic=="fx-hit-rim-mute")return 78;
        if(semantic=="fx-hit-top-palm")return 79;
        if(semantic=="fx-hit-top-finger")return 80;
        if(semantic=="fx-hit-top-open")return 81;
        if(semantic=="fx-hit-rim-open")return 82;
    }
    if(profile==P::ampleAcoustic){
        if(semantic=="fx-hit-top-mute")return 80;
        if(semantic=="fx-hit-top-open")return 81;
        if(semantic=="fx-hit-rim")return 82;
    }
    if(tr6&&semantic=="fx-raking")return 90;
    if(modernMetal){
        if(semantic=="fx-downstroke-noise")return 86;
        if(semantic=="fx-upstroke-noise")return 88;
        if(semantic=="fx-muting")return 91;
        if(semantic=="fx-slide-return-5")return 92;
        if(semantic=="fx-slide-return-4")return 93;
        if(semantic=="fx-slide-return-3")return 94;
        if(semantic=="fx-slide-down-5")return 95;
        if(semantic=="fx-slide-down-4")return 96;
        if(semantic=="fx-slide-down-3")return 97;
    }
    if(modernStandard){
        if(semantic=="fx-slide-return-4")return 94;
        if(semantic=="fx-slide-return-3")return 95;
        if(semantic=="fx-slide-down-4")return 96;
        if(semantic=="fx-slide-down-3")return 97;
    }
    if(tr6){
        if(semantic=="fx-slide-return-6")return 94;
        if(semantic=="fx-slide-return-2")return 95;
        if(semantic=="fx-slide-return-4")return 96;
        if(semantic=="fx-slide-down-6")return 97;
        if(semantic=="fx-slide-down-5")return 98;
        // TR6 manual assigns D#6 both slide-down 4 and auto-legato; no guess.
    }
    if(semantic=="mordent"&&tr6)return 22; // Slide Turn manual conflicts, do not infer
    if(semantic=="buzz-marker"&&profile==P::ampleLegacyJP)return 81; // old manual only; modern body FX overlap
    return {};
}
inline mrs::ArticulationMap profileMap(InstrumentProfile profile){
    mrs::ArticulationMap map{"Ample Bass","",10,30,{}};
    // Build exactly the known command set from the same semantic table.
    for(const auto* semantic:{"sustain","natural-harmonic","palm-mute","legato-slide","hammer-on-pull-off","slide-in","repeat-note","staccato","slap","tap","artificial-harmonic","pop","scratch-1","scratch-2","string-slap","slap-left","slap-right","fx-slide-1","fx-slide-2","fx-slide-3","fx-slide-4","fx-breath","fx-raking","fx-muting","fx-downstroke-noise","fx-upstroke-noise","fx-hit-rim-mute","fx-hit-rim-open","fx-hit-rim","fx-hit-top-palm","fx-hit-top-finger","fx-hit-top-mute","fx-hit-top-open","fx-slide-return-2","fx-slide-return-3","fx-slide-return-4","fx-slide-return-5","fx-slide-return-6","fx-slide-down-3","fx-slide-down-4","fx-slide-down-5","fx-slide-down-6","mordent","buzz-marker"}){
        const auto pitch=profilePitch(profile,semantic);
        if(!pitch||std::ranges::find(map.rows,*pitch,&mrs::Articulation::pitch)!=map.rows.end())continue;
        map.rows.push_back({"ks"+std::to_string(*pitch),"MIDI "+std::to_string(*pitch),0x58aaca,*pitch,100,-1,*pitch==27||*pitch==22||*pitch>=81||std::string_view(semantic).starts_with("fx-")||std::string_view(semantic)=="legato-slide"||std::string_view(semantic)=="hammer-on-pull-off"});
    }
    if(profilePitch(profile,"sustain"))map.default_id="ks24";
    return map;
}
inline const mrs::Articulation* pitchRow(const mrs::ArticulationMap& map,int pitch,int channel){
    // A unique absolute MIDI pitch is authoritative even when the map sends
    // its keyswitch to another channel. Only use channel to disambiguate duplicates.
    const mrs::Articulation* only=nullptr;
    const mrs::Articulation* channelMatch=nullptr;
    int matches{},channelMatches{};
    for(const auto& row:map.rows)if(row.pitch==pitch){
        only=&row;++matches;
        if(row.channel<0||row.channel==channel){channelMatch=&row;++channelMatches;}
    }
    return matches==1?only:channelMatches==1?channelMatch:nullptr;
}
struct ProfileDiagnostics {
    std::vector<std::string> warnings,blockers,information;
    bool hasPlayableEvents{};
};
inline void appendUnique(std::vector<std::string>& values,std::string value){
    if(std::find(values.begin(),values.end(),value)==values.end()&&values.size()<128)values.push_back(std::move(value));
}
inline bool pairedLegato(const Event& e){
    return (e.legato=="legato-slide"||e.legato=="hammer-on-pull-off")&&
        (e.articulation=="palm-mute"||e.articulation=="slap"||e.articulation=="pop");
}
inline Tick sourceGate(const Event& event){
    const auto duration=event.end-event.start;
    if(!event.source.contains("Duration-Percentage"))return duration;
    const auto percent=number(get(event.source,"Duration-Percentage"),1,100);
    return std::max<Tick>(1,tick(static_cast<double>(duration)*percent/100.));
}
inline std::vector<std::optional<std::size_t>> followingSourceNotes(const Riff& riff){
    std::vector<std::optional<std::size_t>> following(riff.events.size());
    std::map<int,std::size_t> nextOnString;
    for(std::size_t i=riff.events.size();i>0;){
        --i;const auto& event=riff.events[i];
        if(!event.pitch||!event.stringId||!event.velocity||normalizedName(get(event.source,"Muted"))=="true")continue;
        if(const auto next=nextOnString.find(*event.stringId);next!=nextOnString.end())following[i]=next->second;
        nextOnString[*event.stringId]=i;
    }
    return following;
}
inline bool hasLegatoOverlap(const Riff& riff,std::size_t index,const std::vector<std::optional<std::size_t>>& following){
    return index<following.size()&&following[index]&&riff.events[*following[index]].start<riff.events[index].start+sourceGate(riff.events[index]);
}
inline ProfileDiagnostics inspectProfile(const Riff& riff,InstrumentProfile profile){
    ProfileDiagnostics result;
    const auto following=followingSourceNotes(riff);
    for(std::size_t i=0;i<riff.events.size();++i){
        const auto& e=riff.events[i];
        if(normalizedName(get(e.source,"Muted"))=="true"||!e.velocity){appendUnique(result.information,"Muted source events are intentionally not played");continue;}
        if(e.kind==EventKind::unresolved){appendUnique(result.blockers,"Unresolved source pitch: select original tuning");continue;}
        const bool pair=pairedLegato(e)&&profilePitch(profile,e.articulation)&&profilePitch(profile,e.legato);
        const auto semantic=pair?e.legato:eventRole(e);
        const auto pitch=profilePitch(profile,semantic);
        if(e.pitch||pitch)result.hasPlayableEvents=true;
        if(!semantic.empty()&&semantic!="sustain"&&!pitch)
            appendUnique(result.warnings,"No verified command for this instrument: "+semantic);
        if(e.kind==EventKind::unpitched&&!pitch)
            appendUnique(result.warnings,"Unpitched effect retained in source only: "+semantic);
        if(e.stringId&&*e.stringId>4&&knownStandardFX(profile))appendUnique(result.information,"Source string exceeds documented four-string model; pitch retained without forcing fingering");
        if(e.stringId)appendUnique(result.information,"Source string/fret metadata retained; exact fingering command export not yet verified");
        if(e.pitch&&e.articulation.empty()&&e.source.contains("Articulation"))appendUnique(result.information,"Empty source articulation uses ordinary playback");
        if(profile==InstrumentProfile::unverified&&e.pitch)appendUnique(result.information,"Instrument identity unverified; no automatic keyswitches sent");
        if(pitch){
            if(semantic=="legato-slide"||semantic=="hammer-on-pull-off"){
                try{if(!hasLegatoOverlap(riff,i,following))appendUnique(result.warnings,"Legato needs an existing overlapping next note on the same string");}
                catch(const std::exception&){appendUnique(result.blockers,"Invalid source note duration");}
            }
            if((semantic=="dead-pop"||semantic=="dead-slap"||semantic=="dead-note")&&e.velocity>63&&profile!=InstrumentProfile::ampleMetal)
                appendUnique(result.warnings,"Dead technique requires low note velocity: "+semantic);
            const auto& baseRole=pair?e.articulation:semantic;
            if((baseRole=="pop"||baseRole=="slap"||baseRole=="palm-mute")&&e.velocity<64&&profile!=InstrumentProfile::ampleMetal)
                appendUnique(result.warnings,"Technique may select dead variant at low velocity: "+baseRole);
            if((profile==InstrumentProfile::ampleRay5||profile==InstrumentProfile::ampleMetal||profile==InstrumentProfile::ampleMetalUnknown)&&semantic=="sustain"&&e.velocity<64)appendUnique(result.warnings,"Metal low Sustain velocity may select Palm Mute or Dead Note");
            const bool accent127=profile==InstrumentProfile::ampleRay5||profile==InstrumentProfile::ampleMetal||profile==InstrumentProfile::ampleLegacyJP||profile==InstrumentProfile::ampleLegacyBass;
            if(semantic=="accent"&&e.velocity<(accent127?127:126))
                appendUnique(result.warnings,"Accent velocity does not meet the documented layer; original velocity retained");
        }
        if(e.releaseVelocity){
            // Common/default values in observed files are informational;
            // visibly different release values can alter the intended sound.
            if(*e.releaseVelocity!=0&&*e.releaseVelocity!=64&&*e.releaseVelocity!=65)appendUnique(result.information,"Authored note release velocity retained in source; ordinary MIDI clip cannot represent it");
            else appendUnique(result.information,"Source note-off velocity retained; ordinary MIDI uses existing release behavior");
        }
        if(!get(e.source,"Bend-Type").empty()&&get(e.source,"Bend-Type")!="No Bend")appendUnique(result.warnings,"Source note bend needs a verified mapping");
        if(!get(e.source,"Vibrato-Type").empty()&&get(e.source,"Vibrato-Type")!="No Vibrato")appendUnique(result.warnings,"Source note vibrato needs a verified mapping");
    }
    for(const auto& c:riff.controls){
        const bool bend=c.lane=="cc-Bend";
        try{
            if(!bend){
                if(!c.lane.starts_with("cc-"))throw std::invalid_argument("controller");
                const auto code=std::string_view(c.lane).substr(3,c.lane.find('.',3)==std::string::npos?std::string::npos:c.lane.find('.',3)-3);
                (void)integer(code,0,127);
            }
            const auto v=number(get(c.source,"value"),bend?-127.:0.,127.);
            result.hasPlayableEvents=true;
            if(bend&&v!=0)appendUnique(result.information,"Pitch Bend source scale is not documented; signed range approximated");
            const auto curve=get(c.source,"curveType");
            if(curve=="curve"&&hasNonlinearControlPoint(c.source))appendUnique(result.information,"Custom "+c.lane+" curve retained; playback uses linear approximation");
            if(curve!="curve"&&curve!="stair")appendUnique(result.information,"Unknown "+c.lane+" curve type; held value used");
        }catch(const std::exception&){appendUnique(result.warnings,"Unsupported controller/value retained: "+c.lane);}
    }
    if(!result.hasPlayableEvents)appendUnique(result.blockers,"No playable events");
    return result;
}
struct PreparedRiff {mrs::MidiClip midi;std::vector<std::string> blockers,warnings,information;bool playable() const{return blockers.empty()&&(!midi.notes.empty()||!midi.articulations.empty()||!midi.events.empty());}};
// Convert source point lanes to the existing editable MIDI channel events.
// The final point is emitted exactly once. Continuous CC stair segments get a
// hold point one tick before the next point; switches already use discrete events.
inline void prepareControls(const Riff& riff,int channel,PreparedRiff& result){
    auto warning=[&](std::string value){if(std::find(result.warnings.begin(),result.warnings.end(),value)==result.warnings.end())result.warnings.push_back(std::move(value));};
    auto information=[&](std::string value){appendUnique(result.information,std::move(value));};
    std::map<std::string,std::vector<const SourceControl*>> lanes;
    for(const auto& c:riff.controls)lanes[c.lane].push_back(&c);
    for(auto& [name,points]:lanes){
        const bool bend=name=="cc-Bend";
        int cc{};
        if(!bend){
            try{
                if(!name.starts_with("cc-"))throw std::invalid_argument("controller");
                const auto code=std::string_view(name).substr(3,name.find('.',3)==std::string::npos?std::string::npos:name.find('.',3)-3);
                cc=integer(code,0,127);
            }catch(const std::exception&){warning("Unsupported controller retained: "+name);continue;}
        }
        std::stable_sort(points.begin(),points.end(),[](auto a,auto b){return a->start<b->start;});
        std::vector<std::pair<const SourceControl*,double>> values;
        for(auto* c:points){
            try{
                const auto value=number(get(c->source,"value"),bend?-127.:0.,127.);
                if(!values.empty()&&values.back().first->start==c->start){values.back()={c,value};information("Duplicate controller position: "+name+" (last point used)");}
                else values.emplace_back(c,value);
            }catch(const std::exception&){warning("Unsupported controller value retained: "+name);}
        }
        bool limited=false;
        auto emit=[&](Tick at,double v){
            if(result.midi.events.size()>=8192){limited=true;return;}
            if(bend){
                // Observed source data has neutral 0 and positive excursions;
                // exact vendor units are undocumented. Preserve raw value in library.
                const int raw=std::clamp(8192+static_cast<int>(std::lround(v*(v<0?8192.:8191.)/127.)),0,16383);
                result.midi.events.push_back({{},at,5,channel,raw&127,(raw>>7)&127});
            }else result.midi.events.push_back({{},at,2,channel,cc,static_cast<int>(std::lround(v))});
        };
        if(bend&&std::ranges::any_of(values,[](const auto& item){return item.second!=0;}))information("Pitch Bend source scale is not documented; signed range approximated");
        for(std::size_t i=0;i<values.size()&&!limited;++i){
            const auto [point,v]=values[i];
            emit(point->start,v);
            if(i+1==values.size())continue;
            const auto [next,endValue]=values[i+1];
            const auto span=next->start-point->start;
            const auto curve=get(point->source,"curveType");
            if(curve=="curve"){
                if(hasNonlinearControlPoint(point->source))information("Custom "+name+" curve retained; playback uses linear approximation");
                if(bend){
                    // Ordinary Pitch Bend is discrete in the existing scheduler.
                    // Bounded 1/64-beat steps approximate the linear source curve.
                    const auto step=std::max<Tick>(1,mrs::ppq/64);
                    for(Tick t=step;t<span&&!limited;t+=step)emit(point->start+t,v+(endValue-v)*static_cast<double>(t)/span);
                }
            }else{
                if(curve!="stair")information("Unknown "+name+" curve type; held value used");
                if(!bend&&mrs::continuous_cc(cc)&&span>1&&v!=endValue)emit(next->start-1,v);
            }
        }
        if(limited){result.blockers.push_back("Riff exceeds project controller capacity");break;}
    }
    std::stable_sort(result.midi.events.begin(),result.midi.events.end(),[](const auto& a,const auto& b){return a.start<b.start;});
}
template<class Resolve>
inline PreparedRiff prepareMapped(const Riff& riff,int channel,Resolve resolve,bool strict,bool preview=false,bool /*hasMap*/=true,bool metal=false){
    validate(riff);require(channel>=0&&channel<=15,"Invalid destination MIDI channel");PreparedRiff result;result.midi.length=riff.length;result.midi.source_chords=sourceChordMarkers(riff);
    auto unique=[](auto& values,std::string msg){appendUnique(values,std::move(msg));};
    std::map<std::string,int> lanes;std::map<std::pair<Tick,int>,std::size_t> atPosition;std::map<int,std::string> activeLatch;
    const auto following=strict?std::vector<std::optional<std::size_t>>(riff.events.size()):followingSourceNotes(riff);
    std::vector<bool> continuation(riff.events.size());
    for(std::size_t eventIndex=0;eventIndex<riff.events.size();++eventIndex){
        const auto& e=riff.events[eventIndex];
        if(normalizedName(get(e.source,"Muted"))=="true"||e.velocity==0){unique(result.information,"Muted or zero-velocity source events remain in the library but are not played");continue;}
        if(e.kind==EventKind::unresolved){unique(result.blockers,"Unresolved source pitch: import with the original instrument tuning");continue;}
        const auto duration=sourceGate(e);
        auto semantic=eventRole(e);
        // Emit the base latch once and let the usual legato path process
        // the overlap, continuation and gate on its own momentary lane.
        if(!strict&&e.pitch&&pairedLegato(e)){
            const auto* base=resolve(e.articulation);
            const auto* leg=resolve(e.legato);
            if(leg&&leg->momentary&&(!base||!base->momentary)){
                semantic=e.legato;
                if(!base)unique(result.warnings,"No verified base articulation: "+e.articulation);
                else if(activeLatch[0]!=base->id){
                    if(atPosition.emplace(std::pair{e.start,0},result.midi.articulations.size()).second){
                        activeLatch[0]=base->id;
                        result.midi.articulations.push_back({e.start,duration,base->id,0,0});
                    }else unique(result.warnings,"Conflicting simultaneous target articulations");
                }
            }
        }
        const mrs::Articulation* row=resolve(semantic);
        if(!semantic.empty()&&!row&&(semantic!="sustain"))unique(strict?result.blockers:result.warnings,"No unique target articulation: "+semantic);
        if(e.kind==EventKind::unpitched&&(!row||!row->momentary)){
            unique(strict?result.blockers:result.warnings,"Unpitched effect needs an explicit momentary target: "+semantic);if(!strict)continue;
        }
        // Preserve the explicitly supported basic articulation when a composite
        // technique cannot be represented by one keyswitch; warn rather than
        // silently converting it to Sustain. The full role stays in the library.
        if(!strict&&!row&&e.pitch&&!e.legato.empty()&&!e.articulation.empty()){
            row=resolve(e.articulation);
            if(row)unique(result.warnings,"Combined legato unavailable: "+semantic);
        }
        if(preview&&!strict&&e.pitch&&!row)row=resolve("sustain");
        if(preview&&metal&&((semantic=="palm-mute"&&(e.velocity<32||e.velocity>=64))||(semantic=="dead-note"&&e.velocity>=32)))unique(result.warnings,"Legacy Metal velocity-selected Sustain/PM/DN differs from requested technique");
        if(!get(e.source,"Bend-Type").empty()&&get(e.source,"Bend-Type")!="No Bend")unique(strict?result.blockers:result.warnings,"Source bend needs a supported mapping");
        if(!get(e.source,"Vibrato-Type").empty()&&get(e.source,"Vibrato-Type")!="No Vibrato")unique(strict?result.blockers:result.warnings,"Source vibrato needs a supported mapping");
        if(e.pitch)result.midi.notes.push_back({{},e.start,duration,*e.pitch,e.velocity,channel});
        if(!row||(!strict&&continuation[eventIndex]&&row==resolve("sustain")&&(e.articulation.empty()||e.articulation=="sustain")&&e.legato.empty()))continue;
        // The vendor's Riffer rules (section 5.4.3) specify Slide Out at
        // 50%, quarter at 75%, eighth at 87.5% of the note. Slide In is
        // triggered before its onset. Ambiguous "SIO" stays unmapped.
        Tick switchOffset{};
        const bool slideTrigger=!strict&&(semantic=="slide-in"||semantic=="slide-out"||semantic=="slide-out-quarter"||semantic=="slide-out-eighth");
        if(!strict){
            if(semantic=="slide-out")switchOffset=duration/2;
            else if(semantic=="slide-out-quarter")switchOffset=duration*3/4;
            else if(semantic=="slide-out-eighth")switchOffset=duration*7/8;
            if(slideTrigger&&semantic!="slide-in"&&switchOffset<=0){unique(result.warnings,"Slide Out note too short for an interior trigger");continue;}
        }
        const auto switchStart=e.start+switchOffset;
        auto switchDuration=duration-switchOffset;
        // Legato requires two existing overlapping notes on the same string.
        // Preserve the actual written gates, and hold the profile command
        // through the destination note; do not insert an early Sustain latch.
        if(!strict&&row->momentary&&(semantic=="legato-slide"||semantic=="hammer-on-pull-off")){
            if(hasLegatoOverlap(riff,eventIndex,following)){
                const auto& next=riff.events[*following[eventIndex]];
                switchDuration=std::max(switchDuration,next.start+sourceGate(next)-e.start);
                continuation[*following[eventIndex]]=true;
            }else unique(result.warnings,"Legato needs an existing overlapping next note on the same string");
        }
        const int switchChannel=row->channel<0?channel:row->channel;int lane{};
        if(row->momentary){const auto next=static_cast<int>(lanes.size())+1;lane=lanes.try_emplace(row->id,next).first->second;}
        else if(switchChannel!=channel){const auto next=static_cast<int>(lanes.size())+1;lane=lanes.try_emplace("latch-channel:"+std::to_string(switchChannel),next).first->second;}
        if(!row->momentary&&!slideTrigger&&activeLatch[lane]==row->id)continue;
        const auto key=std::pair{switchStart,lane};if(const auto previous=atPosition.find(key);previous!=atPosition.end()){
            auto& past=result.midi.articulations[previous->second];if(past.row!=row->id)unique(strict?result.blockers:result.warnings,"Conflicting simultaneous target articulations");else past.length=std::max(past.length,switchDuration);continue;
        }
        if(!row->momentary)activeLatch[lane]=row->id;
        atPosition.emplace(key,result.midi.articulations.size());result.midi.articulations.push_back({switchStart,switchDuration,row->id,lane,e.kind==EventKind::unpitched?e.velocity:0}); // target map owns technique velocity, FX uses authored velocity
    }
    result.midi.articulation_lanes=static_cast<int>(lanes.size())+1;
    if(result.midi.articulation_lanes>mrs::max_articulation_lanes||result.midi.articulations.size()>8192)unique(result.blockers,"Riff exceeds project articulation capacity");
    prepareControls(riff,channel,result);
    if(result.midi.notes.empty()&&result.midi.articulations.empty()&&result.midi.events.empty())unique(result.blockers,"No playable events");
    std::sort(result.midi.articulations.begin(),result.midi.articulations.end(),[](const auto& a,const auto& b){return std::tie(a.start,a.lane)<std::tie(b.start,b.lane);});return result;
}
inline PreparedRiff prepare(const Riff& riff,const std::optional<mrs::ArticulationMap>& map,const Overrides& overrides,int channel){
    return prepareMapped(riff,channel,[&](const std::string& semantic){return map?mappedRow(*map,overrides,semantic):nullptr;},true,false,map.has_value());
}
inline PreparedRiff prepareProfile(const Riff& riff,InstrumentProfile profile,const std::optional<mrs::ArticulationMap>& map,int channel,bool preview=false){
    const auto sourceMap=profileMap(profile);
    auto result=prepareMapped(riff,channel,[&](const std::string& semantic)->const mrs::Articulation*{
        const auto pitch=profilePitch(profile,semantic);return pitch?pitchRow(sourceMap,*pitch,channel):nullptr;
    },false,true,!sourceMap.rows.empty(),profile==InstrumentProfile::ampleMetal);
    const auto diagnostics=inspectProfile(riff,profile);
    for(const auto& warning:diagnostics.warnings)appendUnique(result.warnings,warning);
    for(const auto& info:diagnostics.information)appendUnique(result.information,info);
    for(const auto& blocker:diagnostics.blockers)appendUnique(result.blockers,blocker);
    // Mapping is a second stage: source semantic command -> concrete MIDI pitch
    // -> destination articulation row. Without a row retain an ordinary MIDI
    // keyswitch note, not a fabricated music note and not an installed map.
    const auto musicalCount=result.midi.notes.size();
    const auto ticksPerMs=riff.tempo.value_or(120.)*mrs::ppq/60000.;
    const auto lead=static_cast<Tick>(std::llround(sourceMap.lead_ms*ticksPerMs));
    const auto pulse=std::max<Tick>(1,static_cast<Tick>(std::llround(sourceMap.pulse_ms*ticksPerMs)));
    std::map<std::pair<int,int>,std::vector<std::pair<Tick,Tick>>> musicIntervals;
    for(const auto& n:result.midi.notes)musicIntervals[{n.channel,n.pitch}].push_back({n.start,n.start+n.length});
    // Raw commands can overlap a musical pitch on extended-range instruments.
    // The existing MIDI player merges overlapping equal-pitch notes, so never
    // inject a colliding controller note. Preserve the source and report loss.
    auto collides=[&](int ch,int pitch,Tick start,Tick end){
        const auto found=musicIntervals.find({ch,pitch});
        if(found==musicIntervals.end())return false;
        return std::ranges::any_of(found->second,[&](const auto& range){return start<range.second&&end>range.first;});
    };
    auto sourceRow=[&](const mrs::ArticulationEvent& e)->const mrs::Articulation*{
        const auto at=std::ranges::find(sourceMap.rows,e.row,&mrs::Articulation::id);
        return at==sourceMap.rows.end()?nullptr:&*at;
    };
    // Same-channel same-pitch service vs music collisions are unsafe in
    // preview, too. Never sacrifice the authored musical event.
    if(preview){
        std::erase_if(result.midi.articulations,[&](const mrs::ArticulationEvent& e){
            const auto* source=sourceRow(e);if(!source)return true;
            const auto start=std::max<Tick>(0,e.start-lead);
            const auto end=std::min(riff.length,source->momentary?e.start+e.length:start+pulse);
            if(!collides(channel,source->pitch,start,end))return false;
            appendUnique(result.warnings,"Keyswitch pitch collides with musical MIDI note: "+std::to_string(source->pitch));return true;
        });
        if(result.midi.notes.empty()&&result.midi.articulations.empty()&&result.midi.events.empty())appendUnique(result.blockers,"No playable events after conversion");
        return result;
    }
    auto sourceEvents=std::move(result.midi.articulations);
    // Preview's scheduler initializes the map default when there is no
    // authored latch at its origin. Make that implicit command explicit for
    // ordinary MIDI transfer, or the instrument could retain a prior mode.
    if(!sourceMap.default_id.empty()&&(!result.midi.notes.empty()||!sourceEvents.empty())){
        const auto initial=std::ranges::any_of(sourceEvents,[&](const mrs::ArticulationEvent& e){
            const auto* source=sourceRow(e);
            return e.start<=lead&&e.lane==0&&source&&!source->momentary;
        });
        if(!initial)sourceEvents.insert(sourceEvents.begin(),{0,1,sourceMap.default_id,0,0});
    }
    result.midi.articulations.clear();result.midi.articulation_lanes=1;
    struct RawCommand {Tick start{},end{};int pitch{},velocity{},channel{};};
    std::vector<RawCommand> raw;
    std::map<std::pair<Tick,int>,std::size_t> mappedAt;
    std::map<std::string,int> lanes;
    auto place=[&](const mrs::ArticulationEvent& e,const mrs::Articulation& source){
        const auto start=std::max<Tick>(0,e.start-lead);
        const auto end=std::min(riff.length,source.momentary?e.start+e.length:start+pulse);
        const auto target=map?pitchRow(*map,source.pitch,channel):nullptr;
        const int effective=target&&target->channel>=0?target->channel:channel;
        if(end<=start)return;
        if(collides(effective,source.pitch,start,end)){
            appendUnique(result.warnings,"Keyswitch pitch collides with musical MIDI note: "+std::to_string(source.pitch));
            return;
        }
        if(!target){
            raw.push_back({start,end,source.pitch,e.velocity?e.velocity:source.velocity,channel});
            appendUnique(result.information,"Unmapped keyswitch retained as ordinary MIDI note");
            return;
        }
        if(target->momentary!=source.momentary)appendUnique(result.warnings,"Track map changes keyswitch hold behavior: MIDI "+std::to_string(source.pitch));
        int lane=0;
        if(target->momentary||effective!=channel){
            const auto key=target->momentary?target->id:"latch-channel:"+std::to_string(effective);
            lane=lanes.try_emplace(key,static_cast<int>(lanes.size())+1).first->second;
        }
        const auto key=std::pair{e.start,lane};
        if(const auto old=mappedAt.find(key);old!=mappedAt.end()){
            auto& past=result.midi.articulations[old->second];
            if(past.row==target->id)past.length=std::max(past.length,e.length);
            else appendUnique(result.warnings,"Conflicting simultaneous target keyswitches");
            return;
        }
        mappedAt.emplace(key,result.midi.articulations.size());
        result.midi.articulations.push_back({e.start,e.length,target->id,lane,e.velocity});
        result.midi.articulation_lanes=std::max(result.midi.articulation_lanes,lane+1);
    };
    for(const auto& e:sourceEvents)if(const auto* source=sourceRow(e))place(e,*source);
    // Raw momentary notes do not participate in the engine's articulation
    // restoration. Restore the preceding source latch after the union of
    // overlapping momentary events when no mapped event already starts there.
    struct Moment {Tick start{},end{};bool raw{};};
    std::vector<Moment> moments;
    for(const auto& e:sourceEvents)if(const auto* source=sourceRow(e);source&&source->momentary){
        const auto* target=map?pitchRow(*map,source->pitch,channel):nullptr;
        moments.push_back({e.start,e.start+e.length,!target||!target->momentary});
    }
    std::sort(moments.begin(),moments.end(),[](const auto& a,const auto& b){return a.start<b.start;});
    for(std::size_t i=0;i<moments.size();){
        auto end=moments[i].end;bool hasRaw=moments[i++].raw;
        while(i<moments.size()&&moments[i].start<=end){hasRaw=hasRaw||moments[i].raw;end=std::max(end,moments[i++].end);}
        if(!hasRaw)continue;
        if(end>=riff.length)continue;
        const mrs::ArticulationEvent* active=nullptr;
        for(const auto& e:sourceEvents){if(e.start>end)break;if(const auto* source=sourceRow(e);source&&!source->momentary)active=&e;}
        if(active&&active->start==end)continue;
        if(active){
            auto restore=*active;restore.start=end;restore.length=1;
            // Do not anticipate a restoration while the raw momentary is still held.
            const auto* source=sourceRow(restore);
            if(source){
                const auto* target=map?pitchRow(*map,source->pitch,channel):nullptr;
                if(target){
                    restore.start=std::min(riff.length-1,end+static_cast<Tick>(std::llround(map->lead_ms*ticksPerMs)));
                    place(restore,*source);
                }else if(!collides(channel,source->pitch,end,std::min(riff.length,end+pulse)))
                    raw.push_back({end,std::min(riff.length,end+pulse),source->pitch,source->velocity,channel});
            }
        }
    }
    std::sort(raw.begin(),raw.end(),[](const auto& a,const auto& b){return std::tie(a.channel,a.pitch,a.start)<std::tie(b.channel,b.pitch,b.start);});
    // Equal-pitch ordinary commands cannot overlap because the scheduler
    // would merge their attacks. Coalesce identical-time commands and shorten
    // preceding pulses instead of touching musical notes.
    for(std::size_t i=0;i<raw.size();){
        auto command=raw[i++];
        while(i<raw.size()&&raw[i].channel==command.channel&&raw[i].pitch==command.pitch&&raw[i].start==command.start){
            if(raw[i].velocity!=command.velocity)appendUnique(result.warnings,"Coincident keyswitch velocity conflict");
            command.end=std::max(command.end,raw[i++].end);
        }
        if(i<raw.size()&&raw[i].channel==command.channel&&raw[i].pitch==command.pitch)command.end=std::min(command.end,raw[i].start);
        if(command.end>command.start)result.midi.notes.push_back({{},command.start,command.end-command.start,command.pitch,command.velocity,command.channel,true});
    }
    if(result.midi.notes.size()>musicalCount)appendUnique(result.information,"Ordinary keyswitch lead/pulse converted at source tempo; project-tempo timing may differ");
    if(result.midi.notes.size()>mrs::max_project_midi_notes||result.midi.articulations.size()>8192||result.midi.articulation_lanes>mrs::max_articulation_lanes)appendUnique(result.blockers,"Riff exceeds project MIDI capacity");
    if(result.midi.notes.empty()&&result.midi.articulations.empty()&&result.midi.events.empty())appendUnique(result.blockers,"No playable events after conversion");
    std::sort(result.midi.articulations.begin(),result.midi.articulations.end(),[](const auto& a,const auto& b){return std::tie(a.start,a.lane)<std::tie(b.start,b.lane);});
    return result;
}
} // namespace ui::groove_riff
