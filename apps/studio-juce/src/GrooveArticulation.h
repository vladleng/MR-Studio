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
// Ample Sound official bass manual: https://amplesound.net/en/tutorial-b.asp
// Sections 4.2 (articulations) and 4.11 (FX). MIDI C0=24 in this vendor's
// mapping; acoustic/electric and metal modes have distinct switch tables.
enum class InstrumentProfile { ampleBass, ampleMetal };
inline std::optional<int> profilePitch(InstrumentProfile profile,const std::string& semantic){
    const bool metal=profile==InstrumentProfile::ampleMetal;
    if(semantic=="sustain")return 24;
    if(semantic=="palm-mute"||semantic=="dead-note")return metal?24:26;
    if(semantic=="legato-slide")return metal?25:28;
    if(semantic=="hammer-on-pull-off")return metal?26:29;
    if(semantic=="slap-left")return metal?82:92;
    if(semantic=="slap-right")return metal?83:93;
    if(semantic=="slide-in"||semantic=="slide-out"||semantic=="slide-out-quarter"||semantic=="slide-out-eighth")return 27;
    if(semantic=="natural-harmonic"&&!metal)return 25;
    return {};
}
inline mrs::ArticulationMap profileMap(InstrumentProfile profile){
    const bool metal=profile==InstrumentProfile::ampleMetal;
    mrs::ArticulationMap map{metal?"Ample Bass Metal":"Ample Bass Acoustic/Electric","ks24",10,30,{}};
    for(const auto pitch:{24,25,26,27,metal?25:28,metal?26:29,metal?82:92,metal?83:93}){
        if(std::ranges::find(map.rows,pitch,&mrs::Articulation::pitch)!=map.rows.end())continue;
        map.rows.push_back({"ks"+std::to_string(pitch),"MIDI "+std::to_string(pitch),0x58aaca,pitch,100,-1,pitch==27||pitch>=82});
    }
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
struct PreparedRiff {mrs::MidiClip midi;std::vector<std::string> blockers,warnings;bool playable() const{return blockers.empty()&&(!midi.notes.empty()||!midi.articulations.empty());}};
template<class Resolve>
inline PreparedRiff prepareMapped(const Riff& riff,int channel,Resolve resolve,bool strict,bool preview=false,bool hasMap=true,bool metal=false){
    validate(riff);require(channel>=0&&channel<=15,"Invalid destination MIDI channel");PreparedRiff result;result.midi.length=riff.length;
    auto unique=[](auto& values,std::string msg){if(std::find(values.begin(),values.end(),msg)==values.end())values.push_back(std::move(msg));};
    std::map<std::string,int> lanes;std::map<std::pair<Tick,int>,std::size_t> atPosition;std::map<int,std::string> activeLatch;
    for(const auto& e:riff.events){
        if(normalizedName(get(e.source,"Muted"))=="true"||e.velocity==0){unique(result.warnings,"Muted or zero-velocity source events remain in the library but are not played");continue;}
        if(e.kind==EventKind::unresolved){unique(result.blockers,"Unresolved source pitch: import with the original instrument tuning");continue;}
        auto duration=e.end-e.start;if(e.source.contains("Duration-Percentage")){const auto pct=number(get(e.source,"Duration-Percentage"),1,100);duration=std::max<Tick>(1,tick(static_cast<double>(duration)*pct/100.));}
        const auto semantic=eventRole(e);const mrs::Articulation* row=resolve(semantic);
        if(!semantic.empty()&&!row&&(semantic!="sustain"||hasMap))unique(strict?result.blockers:result.warnings,"No unique target articulation: "+semantic);
        if(e.kind==EventKind::unpitched&&(!row||!row->momentary)){
            unique(strict?result.blockers:result.warnings,"Unpitched effect needs an explicit momentary target: "+semantic);if(!strict)continue;
        }
        if(preview&&!strict&&e.pitch&&!row)row=resolve("sustain");
        if(preview&&metal&&(semantic=="palm-mute"||semantic=="dead-note"))unique(result.warnings,"Metal uses velocity-selected Sustain/PM/DN; original velocity preserved");
        else if(preview&&!metal&&((semantic=="dead-note"&&e.velocity>63)||(semantic=="palm-mute"&&e.velocity<64)))
            unique(result.warnings,"Ample Palm Mute/Dead Note depends on musical velocity; original velocity preserved");
        if(!get(e.source,"Bend-Type").empty()&&get(e.source,"Bend-Type")!="No Bend")unique(strict?result.blockers:result.warnings,"Source bend needs a supported mapping");
        if(!get(e.source,"Vibrato-Type").empty()&&get(e.source,"Vibrato-Type")!="No Vibrato")unique(strict?result.blockers:result.warnings,"Source vibrato needs a supported mapping");
        if(e.pitch)result.midi.notes.push_back({{},e.start,duration,*e.pitch,e.velocity,channel});
        if(!row)continue;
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
        const auto switchStart=e.start+switchOffset,switchDuration=duration-switchOffset;
        const int switchChannel=row->channel<0?channel:row->channel;int lane{};
        if(row->momentary){const auto next=static_cast<int>(lanes.size())+1;lane=lanes.try_emplace(row->id,next).first->second;}
        else if(switchChannel!=channel){const auto next=static_cast<int>(lanes.size())+1;lane=lanes.try_emplace("latch-channel:"+std::to_string(switchChannel),next).first->second;}
        if(!row->momentary&&!slideTrigger&&activeLatch[lane]==row->id)continue;
        const auto key=std::pair{switchStart,lane};if(const auto previous=atPosition.find(key);previous!=atPosition.end()){
            auto& past=result.midi.articulations[previous->second];if(past.row!=row->id)unique(strict?result.blockers:result.warnings,"Conflicting simultaneous target articulations");else past.length=std::max(past.length,switchDuration);continue;
        }
        if(!row->momentary)activeLatch[lane]=row->id;
        atPosition.emplace(key,result.midi.articulations.size());result.midi.articulations.push_back({switchStart,switchDuration,row->id,lane,preview&&e.kind==EventKind::unpitched?e.velocity:0}); // target map owns keyswitch velocity, FX audition uses authored velocity
    }
    result.midi.articulation_lanes=static_cast<int>(lanes.size())+1;
    if(result.midi.articulation_lanes>mrs::max_articulation_lanes||result.midi.articulations.size()>8192)unique(result.blockers,"Riff exceeds project articulation capacity");
    if(result.midi.notes.empty()&&result.midi.articulations.empty())unique(result.blockers,"No playable events");
    std::sort(result.midi.articulations.begin(),result.midi.articulations.end(),[](const auto& a,const auto& b){return std::tie(a.start,a.lane)<std::tie(b.start,b.lane);});return result;
}
inline PreparedRiff prepare(const Riff& riff,const std::optional<mrs::ArticulationMap>& map,const Overrides& overrides,int channel){
    return prepareMapped(riff,channel,[&](const std::string& semantic){return map?mappedRow(*map,overrides,semantic):nullptr;},true,false,map.has_value());
}
inline PreparedRiff prepareProfile(const Riff& riff,InstrumentProfile profile,const std::optional<mrs::ArticulationMap>& map,int channel,bool preview=false){
    return prepareMapped(riff,channel,[&](const std::string& semantic)->const mrs::Articulation*{
        const auto pitch=profilePitch(profile,semantic);return map&&pitch?pitchRow(*map,*pitch,channel):nullptr;
    },false,preview,map.has_value(),profile==InstrumentProfile::ampleMetal);
}
} // namespace ui::groove_riff
