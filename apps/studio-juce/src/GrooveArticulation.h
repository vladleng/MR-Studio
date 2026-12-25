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
struct PreparedRiff {mrs::MidiClip midi;std::vector<std::string> blockers,warnings;bool playable() const{return blockers.empty()&&(!midi.notes.empty()||!midi.articulations.empty());}};
inline PreparedRiff prepare(const Riff& riff,const std::optional<mrs::ArticulationMap>& map,const Overrides& overrides,int channel){
    validate(riff);require(channel>=0&&channel<=15,"Invalid destination MIDI channel");PreparedRiff result;result.midi.length=riff.length;
    auto unique=[](auto& values,std::string msg){if(std::find(values.begin(),values.end(),msg)==values.end())values.push_back(std::move(msg));};
    std::map<std::string,int> lanes;std::map<std::pair<Tick,int>,std::size_t> atPosition;std::map<int,std::string> activeLatch;
    for(const auto& e:riff.events){
        if(normalizedName(get(e.source,"Muted"))=="true"||e.velocity==0){unique(result.warnings,"Muted or zero-velocity source events remain in the library but are not played");continue;}
        if(e.kind==EventKind::unresolved){unique(result.blockers,"Unresolved source pitch: import with the original instrument tuning");continue;}
        auto duration=e.end-e.start;if(e.source.contains("Duration-Percentage")){const auto pct=number(get(e.source,"Duration-Percentage"),1,100);duration=std::max<Tick>(1,tick(static_cast<double>(duration)*pct/100.));}
        const auto semantic=eventRole(e);const auto* row=map?mappedRow(*map,overrides,semantic):nullptr;
        if(!semantic.empty()&&!row&&(map.has_value()||semantic!="sustain"))unique(result.blockers,"No unique target articulation: "+semantic);
        if(e.kind==EventKind::unpitched&&(!row||!row->momentary))unique(result.blockers,"Unpitched effect needs an explicit momentary target: "+semantic);
        if(!get(e.source,"Bend-Type").empty()&&get(e.source,"Bend-Type")!="No Bend")unique(result.blockers,"Source bend needs a supported mapping");
        if(!get(e.source,"Vibrato-Type").empty()&&get(e.source,"Vibrato-Type")!="No Vibrato")unique(result.blockers,"Source vibrato needs a supported mapping");
        if(e.pitch)result.midi.notes.push_back({{},e.start,duration,*e.pitch,e.velocity,channel});
        if(!row)continue;
        const int switchChannel=row->channel<0?channel:row->channel;int lane{};
        if(row->momentary){const auto next=static_cast<int>(lanes.size())+1;lane=lanes.try_emplace(row->id,next).first->second;}
        else if(switchChannel!=channel){const auto next=static_cast<int>(lanes.size())+1;lane=lanes.try_emplace("latch-channel:"+std::to_string(switchChannel),next).first->second;}
        if(!row->momentary&&activeLatch[lane]==row->id)continue;
        const auto key=std::pair{e.start,lane};if(const auto previous=atPosition.find(key);previous!=atPosition.end()){
            auto& past=result.midi.articulations[previous->second];if(past.row!=row->id)unique(result.blockers,"Conflicting simultaneous target articulations");else past.length=std::max(past.length,duration);continue;
        }
        if(!row->momentary)activeLatch[lane]=row->id;
        atPosition.emplace(key,result.midi.articulations.size());result.midi.articulations.push_back({e.start,duration,row->id,lane,0}); // map owns keyswitch velocity
    }
    result.midi.articulation_lanes=static_cast<int>(lanes.size())+1;
    if(result.midi.articulation_lanes>mrs::max_articulation_lanes||result.midi.articulations.size()>8192)unique(result.blockers,"Riff exceeds project articulation capacity");
    if(result.midi.notes.empty()&&result.midi.articulations.empty())unique(result.blockers,"No playable events");
    std::sort(result.midi.articulations.begin(),result.midi.articulations.end(),[](const auto& a,const auto& b){return std::tie(a.start,a.lane)<std::tie(b.start,b.lane);});return result;
}
} // namespace ui::groove_riff
