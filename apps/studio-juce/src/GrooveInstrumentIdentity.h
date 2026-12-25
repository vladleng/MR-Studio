#pragma once
#include "GrooveArticulation.h"
#include <mrs/vst3.hpp>
#include <span>

namespace ui::groove_riff {
// This is an offline UI/control-plane lookup using the already scanned host
// catalogue, never the editable track label or a VST instance/probe in paint.
// A single visible Ample Bass family exposes documented model/version variants.
inline InstrumentProfile identifyAmpleBass(std::string_view name,std::string_view vendor,std::string_view version){
    const auto n=normalizedName(name),v=normalizedName(vendor);
    const bool registeredVendor=v=="amplesound"||v=="amplesoundtechnologyco"||v=="beijingamplesoundtechnologycoltd"||v=="amplesoundtechnologycoltd"||v=="amplesoundcoltd"||v=="beijingamplesound";
    if(!v.empty()&&!registeredVendor)return InstrumentProfile::unverified;
    enum class Model {unknown,j,p,y,jf,upright,acoustic,tr6,metal};
    const auto matches=[&](std::string_view full,std::string_view shortName){return n==full||(registeredVendor&&n==shortName);};
    Model model=Model::unknown;
    if(matches("amplebassj","abj"))model=Model::j;
    else if(matches("amplebassp","abp"))model=Model::p;
    else if(matches("amplebassyinyang","aby"))model=Model::y;
    else if(matches("amplebassjf","abjf")||n=="amplebassjacofretless")model=Model::jf;
    else if(matches("amplebassupright","abu"))model=Model::upright;
    else if(matches("amplebassacoustic","aba")||n=="amplebassa")model=Model::acoustic;
    else if(matches("amplebasstr6","abtr6")||n=="amplebasstotalrange6")model=Model::tr6;
    else if(matches("amplemetalray5","amr")||n=="amplemetalr")model=Model::metal;
    else if(n=="amplebass"&&registeredVendor)return InstrumentProfile::ampleBass;
    if(model==Model::unknown)return InstrumentProfile::unverified;
    // Parse only a recognized, numeric major token. New major versions and
    // unknown vendor metadata must not silently acquire a conflicting switch.
    if(!version.empty()&&(version.front()=='v'||version.front()=='V'))version.remove_prefix(1);
    const auto dot=version.find('.');const auto majorText=version.substr(0,dot);
    int major{};bool known{};
    if(!majorText.empty()){const auto [end,error]=std::from_chars(majorText.data(),majorText.data()+majorText.size(),major);known=error==std::errc{}&&end==majorText.data()+majorText.size();}
    const bool modern=known&&major==4,legacy=known&&major>=1&&major<=3;
    using P=InstrumentProfile;
    switch(model){
        case Model::j:return modern?P::ampleJ:legacy?P::ampleLegacyJP:P::ampleJUnknown;
        case Model::p:return modern?P::ampleP:legacy?P::ampleLegacyJP:P::amplePUnknown;
        case Model::y:return modern?P::ampleY:P::ampleYUnknown;
        case Model::jf:return modern?P::ampleJF:P::ampleJFUnknown;
        case Model::upright:return modern?P::ampleUpright:P::ampleUprightUnknown;
        case Model::acoustic:return modern?P::ampleAcoustic:P::ampleAcousticUnknown;
        case Model::tr6:return modern?P::ampleTR6:P::ampleTR6Unknown;
        case Model::metal:return modern?P::ampleRay5:legacy?P::ampleMetal:P::ampleMetalUnknown;
        case Model::unknown:break;
    }
    return P::unverified;
}
inline InstrumentProfile trackAmpleBassProfile(const mrs::Track& track,std::span<const mrs::processing::VstPlugin> catalogue={}){
    if(track.kind!=mrs::TrackKind::instrument||track.inserts.empty())return InstrumentProfile::unverified;
    const auto& instrument=track.inserts.front(); // host instrument occupies first slot
    if(instrument.kind!=mrs::InsertKind::vst3)return InstrumentProfile::unverified;
    const mrs::processing::VstPlugin* match=nullptr;
    for(const auto& item:catalogue){
        if(item.class_id.empty()||item.class_id!=instrument.class_id||item.path!=instrument.plugin_path||item.instrument==false)continue;
        if(match)return identifyAmpleBass(instrument.plugin_name,{},{}); // ambiguous metadata, no version guess
        match=&item;
    }
    return match?identifyAmpleBass(match->name,match->vendor,match->version):identifyAmpleBass(instrument.plugin_name,{},{});
}
} // namespace ui::groove_riff
