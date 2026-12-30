#include <mrs/core.hpp>
#include <mrs/mr_strip.hpp>
#include <mrs/arrangement.hpp>
#include <algorithm>
#include <filesystem>
#include <atomic>
#include <cmath>
#include <iomanip>
#include <random>
#include <sstream>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mrs {
namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}
}
Id new_id() {
    static std::atomic<std::uint64_t> counter{};
    std::random_device random;
    std::ostringstream out;
    out << "mrs-" << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) out << std::setw(8) << random();
    out << '-' << ++counter;
    return Id{out.str()};
}
void TimeMap::validate() const {
    require(!tempos.empty() && tempos.front().tick == 0, "tempo map must start at tick 0");
    Tick last = -1;
    for (const auto& p : tempos) {
        require(p.tick > last && p.tick <= max_tick, "tempo positions must be strictly increasing");
        require(std::isfinite(p.bpm) && p.bpm >= 1 && p.bpm <= 1000, "invalid tempo");
        last = p.tick;
    }
    require(!meters.empty() && meters.front().bar == 1, "meter map must start at bar 1");
    std::int64_t last_bar = 0;
    Tick start_tick = 0;
    MeterPoint previous;
    for (const auto& p : meters) {
        require(p.bar > last_bar && p.bar <= max_tick + 1, "invalid meter bar order");
        require(p.numerator >= 1 && p.numerator <= 64, "invalid meter numerator");
        require(p.denominator >= 1 && p.denominator <= 64 &&
                (p.denominator & (p.denominator - 1)) == 0, "invalid meter denominator");
        if (last_bar != 0) {
            start_tick += (p.bar - last_bar) * previous.numerator * (4 * ppq / previous.denominator);
            require(start_tick <= max_tick, "meter position out of range");
        }
        previous = p;
        last_bar = p.bar;
    }
}
void Track::Mix::validate() const {
    require(std::isfinite(gain) && gain >= minimum_gain && gain <= maximum_gain &&
        std::isfinite(pan) && pan >= minimum_pan && pan <= maximum_pan, "invalid track mix");
}
void CabIr::validate() const {
    require(name.size()<=4096 && sample_rate>=8000 && sample_rate<=192000 && (channels==1 || channels==2), "Cab IR requires mono/stereo at 8–192 kHz");
    require(!samples.empty() && samples.size()%channels==0 && samples.size()/channels<=sample_rate, "Cab IR length must be greater than zero and at most one second");
    bool nonzero=false; for(float v:samples){require(std::isfinite(v) && std::abs(v)<=16,"invalid Cab IR sample");nonzero|=v!=0;}require(nonzero,"Cab IR is silent");
    require(std::isfinite(mix)&&mix>=0&&mix<=1&&std::isfinite(low_cut)&&low_cut>=20&&low_cut<=20000&&std::isfinite(high_cut)&&high_cut>=20&&high_cut<=20000&&low_cut<high_cut,"invalid Cab IR controls");
}
void ReverbState::validate() const {
    require(std::isfinite(gate_threshold)&&gate_threshold>=-120&&gate_threshold<=-60,"invalid MR Reverb gate threshold");
    require(std::isfinite(pre_delay)&&pre_delay>=0&&pre_delay<=200&&std::isfinite(tone)&&tone>=-6&&tone<=6&&std::isfinite(mix)&&mix>=0&&mix<=1,"invalid MR Reverb controls");
    const auto reference=[](const ReverbReference& r){
        require(r.relative.size()<=32768&&r.absolute.size()<=32768,"invalid IR path");
        require(r.relative.find('\0')==std::string::npos&&r.absolute.find('\0')==std::string::npos,"invalid IR path characters");
        require(r.digest.empty()||(r.digest.size()==24&&r.digest.starts_with("fnv1a64:")&&r.digest.substr(8).find_first_not_of("0123456789abcdef")==std::string::npos),"invalid IR fingerprint");
        require(r.bytes<=128*1024*1024,"invalid IR byte budget");
    };
    reference(first);reference(second);require(name.size()<=4096&&quad_map<=1,"invalid IR identity");
    if(first.digest.empty()){require(first==ReverbReference{}&&second==ReverbReference{}&&name.empty()&&sample_rate==0&&channels==0&&frames==0&&quad_map==0,"incomplete IR identity");return;}
    require(!first.relative.empty()||!first.absolute.empty(),"IR path required");
    require(sample_rate>=8000&&sample_rate<=192000&&frames>0&&(channels==1||channels==2||channels==4)&&frames<=64*1024*1024/(sizeof(float)*channels),"invalid IR metadata");
    if(!second.digest.empty())require(channels==4&&(!second.relative.empty()||!second.absolute.empty()),"invalid stereo IR pair");
    else require(second==ReverbReference{},"incomplete IR pair");
    require(channels!=4||!second.digest.empty()||quad_map==1,"quad channel map must be confirmed");
}
void validate_cab_metadata(const std::map<std::string,std::string>& metadata){
    require(metadata.size()<=128,"Too many Cab metadata fields");
    std::size_t bytes{};
    for(const auto& [key,value]:metadata){
        require(!key.empty()&&key.size()<=128&&value.size()<=4096&&key.find('\0')==std::string::npos&&value.find('\0')==std::string::npos,"Invalid Cab metadata");
        bytes+=key.size()+value.size();
    }
    require(bytes<=16384,"Cab metadata byte budget exceeded");
    if(const auto it=metadata.find("ir_role");it!=metadata.end())require(it->second=="cabinet"||it->second=="full_combo"||it->second=="unknown","Invalid Cab role");
}
const ModuleDescriptor* rig_module_descriptor(const RigModule& module) noexcept {
    for(const auto& d:rig_modules)if(d.type_id==module.type_id&&d.version==module.version&&module.opaque_state.empty())return &d;
    return nullptr;
}
RigModule make_rig_module(std::string_view type){
    RigModule m;m.id=new_id();m.type_id=type;
    const auto* descriptor=rig_module_descriptor(m);require(descriptor!=nullptr,"Unavailable Rig module");
    for(const auto& p:descriptor->parameters){m.parameters.push_back({p.id,p.initial});}
    return m;
}
void RigState::validate() const {
    require(version==1||version==2,"Unsupported RigState version");
    require(std::isfinite(input_gain)&&input_gain>=0&&input_gain<=4&&std::isfinite(output_gain)&&output_gain>=0&&output_gain<=4,"Invalid Rig input/output gain");
    require(pre_fx.size()<=rig_lane_capacity&&post_fx.size()<=rig_lane_capacity,"Rig lane capacity exceeded");
    require(version>=2||(pre_fx.empty()&&post_fx.empty()),"Rig v1 has no modules");
    std::set<std::string> ids;
    for(const auto* lane:{&pre_fx,&post_fx})for(const auto& m:*lane){
        require(!m.id.value.empty()&&m.id.value.size()<=128&&m.id.value.find_first_of("\r\n")==std::string::npos&&m.id.value.find('\0')==std::string::npos&&ids.insert(m.id.value).second,"Invalid or duplicate Rig module identity");
        require(!m.type_id.empty()&&m.type_id.size()<=256&&m.type_id.find_first_of("\r\n")==std::string::npos&&m.type_id.find('\0')==std::string::npos&&m.version>0,"Invalid Rig module type/version");
        require(m.opaque_state.size()<=65536&&m.parameters.size()<=64,"Rig module state budget exceeded");
        const auto* descriptor=rig_module_descriptor(m);std::set<std::uint32_t> parameters;
        if(descriptor)require(m.parameters.size()==descriptor->parameters.size(),"Incomplete Rig module parameters");
        for(const auto& p:m.parameters){require(std::isfinite(p.value)&&parameters.insert(p.id).second,"Invalid Rig module parameter");if(descriptor){
            const auto at=std::find_if(descriptor->parameters.begin(),descriptor->parameters.end(),[&](const auto& info){return info.id==p.id;});
            require(at!=descriptor->parameters.end()&&p.value>=at->minimum&&p.value<=at->maximum,"Invalid Rig module parameter value");
        }}
    }
    require(name.size()<=256&&name.find_first_of("\r\n")==std::string::npos&&name.find('\0')==std::string::npos,"Invalid rig name");
    require(artwork.size()<=32768&&artwork.find('\0')==std::string::npos&&artwork_rights.size()<=1024,"Invalid Rig artwork");
    require(artwork_rights.find('\0')==std::string::npos,"Invalid Rig artwork rights text");
    require(artwork.empty()||(!artwork_rights.empty()&&std::filesystem::path(std::u8string(artwork.begin(),artwork.end())).is_absolute()),"Rig artwork needs an absolute path and rights note");
}
void NativeInsert::validate() const {
    require(!full_bypass || bypass, "invalid full bypass state");
    require(kind==InsertKind::rig||rig==RigState{},"RigState belongs to MR Rig only");
    if(kind==InsertKind::rig){rig.validate();require(ir.samples.empty()&&component_state.empty()&&controller_state.empty(),"Rig media stays external");}
    validate_cab_metadata(cab_metadata);
    require(wav_core(kind)||cab_metadata.empty(),"Cab metadata belongs to MR Cab only");
    require(preset_name.size()<=1024 && preset_name.find_first_of("\r\n") == std::string::npos,"invalid preset label");
    if(kind==InsertKind::cab_ir)ir.validate();
    if(kind==InsertKind::reverb||wav_core(kind))reverb.validate();
    if(wav_core(kind)){require(reverb.channels<=2&&reverb.frames<=reverb.sample_rate,"Cab requires mono/stereo <=1s");require(cab_collection_id.size()<=4096&&cab_variant_id.size()<=4096,"Invalid Cab identity");require(std::isfinite(ir.mix)&&ir.mix>=0&&ir.mix<=1&&std::isfinite(ir.low_cut)&&ir.low_cut>=20&&ir.low_cut<=20000&&std::isfinite(ir.high_cut)&&ir.high_cut>=20&&ir.high_cut<=20000&&ir.low_cut<ir.high_cut,"Invalid Cab controls");}
    for (const auto& b : bands) require(std::isfinite(b.frequency) && b.frequency>=20 && b.frequency<=20000 && std::isfinite(b.gain) && b.gain>=-24 && b.gain<=24 && std::isfinite(b.q) && b.q>=0.1f && b.q<=10,"invalid EQ band");
    // VST3 instruments may serialize multi-megabyte preset/component state.
    // Keep other insert types at the historical 1 MiB budget.
    constexpr std::size_t vst3StateBudget=16u*1024u*1024u;
    const auto stateBudget=kind==InsertKind::vst3?vst3StateBudget:1024u*1024u;
    require(component_state.size()<=stateBudget && controller_state.size()<=stateBudget && parameters.size()<=4096,"plugin state budget exceeded");
    if (kind==InsertKind::vst3) {
        require(!plugin_path.empty() && plugin_path.size()<=32768 && plugin_name.size()<=4096 && class_id.size()==32 && class_id.find_first_not_of("0123456789abcdefABCDEF")==std::string::npos,"invalid VST3 identity");
        for (std::size_t i=0;i<parameters.size();++i) { const auto& p=parameters[i]; require(std::isfinite(p.value) && p.value>=0 && p.value<=1,"invalid VST3 parameter"); for(std::size_t j=0;j<i;++j) require(p.id!=parameters[j].id,"duplicate VST3 parameter"); }
    }
    if(kind==InsertKind::mr_strip){
        require(plugin_path.empty()&&class_id.empty()&&component_state.empty()&&controller_state.empty(),"MR Strip stores native parameters only");
        for(std::size_t i=0;i<parameters.size();++i){
            require(strip::valid(parameters[i].id,parameters[i].value),"Invalid MR Strip parameter");
            for(std::size_t j=0;j<i;++j)require(parameters[i].id!=parameters[j].id,"Duplicate MR Strip parameter");
        }
    }
    require(kind >= InsertKind::gain && kind <= InsertKind::mr_strip,"invalid insert kind");
    require(std::isfinite(gain) && (kind == InsertKind::eq ? gain >= -24 && gain <= 24 : gain >= 0 && gain <= 4),"invalid insert gain");
    require(std::isfinite(frequency) && frequency >= 20 && frequency <= 20000 && std::isfinite(q) && q >= 0.1f && q <= 10,"invalid filter frequency/Q");
}
const InstrumentFreeze* Project::freeze_for(const Id& track) const noexcept {
    const auto at=std::find_if(instrument_freezes.begin(),instrument_freezes.end(),[&](const auto& f){return f.track==track;});
    return at==instrument_freezes.end()?nullptr:&*at;
}
void Project::validate() const {
    Sample videoEnd{};
    for(const auto& v:video) {
        require(!v.source.empty() && v.start>=videoEnd && v.offset>=0 && v.length>0 &&
                v.source_length>=v.length && v.offset<=v.source_length-v.length &&
                v.start<=std::numeric_limits<Sample>::max()-v.length && v.fps>0 && v.fps<=1000,
                "Invalid or overlapping video regions");
        videoEnd=v.start+v.length;
    }
    require(version == schema_version, "unsupported project schema");
    require(ara_bindings.size()<=8,"ARA supports up to eight source bindings");
    std::unordered_set<std::string> ara_sources,ara_ids;std::size_t ara_bytes{};
    for(const auto& b:ara_bindings){
        for(const auto* s:{&b.source,&b.persistent_id,&b.module,&b.class_id,&b.name,&b.factory_id,&b.version,&b.archive_id,&b.document_id})require(s->size()<=32768&&s->find('\0')==std::string::npos,"Invalid ARA metadata");
        if(!b.document_id.empty())for(const auto& other:ara_bindings)if(other.document_id==b.document_id)
            require(other.module==b.module&&other.class_id==b.class_id&&other.factory_id==b.factory_id&&other.version==b.version&&other.archive_id==b.archive_id,"ARA document contains different plugin identities");
        require(!b.source.empty()&&!b.persistent_id.empty()&&!b.module.empty()&&!b.class_id.empty(),"Incomplete ARA binding");
        require(ara_sources.insert(b.source).second&&ara_ids.insert(b.persistent_id).second,"Duplicate ARA source or persistent ID");
        for(const auto* data:{&b.archive,&b.component_state,&b.controller_state}){require(data->size()<=1024*1024,"ARA state exceeds 1 MiB per blob");ara_bytes+=data->size();}
    }
    require(ara_bytes<=4*1024*1024,"ARA project state exceeds 4 MiB");
    require(sample_rate >= 8000 && sample_rate <= 768000, "invalid sample rate");
    time.validate();
    require(!keys.empty()&&keys.front().bar==1&&keys.size()<=100000,"invalid key map anchor");
    std::int64_t previous_key_bar=0;
    for(const auto& point:keys){
        require(point.bar>previous_key_bar&&point.bar<=max_tick+1,"invalid key point bar");
        previous_key_bar=point.bar;
        if(point.key)require(point.key->tonic>=0&&point.key->tonic<12&&
            (point.key->mode==ProjectMode::major||point.key->mode==ProjectMode::minor),"invalid project key");
    }
    if(keys.size()>1)(void)Timeline{time,sample_rate}.to_ticks({keys.back().bar,1,0});
    require(std::isfinite(master_gain) && master_gain >= minimum_master_gain && master_gain <= maximum_master_gain, "invalid master gain");
    const auto physical = [](const std::vector<int>& outputs) {
        require(outputs.size() <= 2,"output route must be mono/stereo");
        for (const auto index : outputs) require(index >= 0 && index < 64,"invalid physical output index");
        require(outputs.size() != 2 || outputs[0] != outputs[1],"duplicate physical output");
    };
    physical(master_outputs);
    std::unordered_set<std::string> ids;
    const auto add_id = [&ids](const Id& entity) {
        require(!entity.value.empty() && entity.value.size() <= 128, "invalid entity ID");
        require(ids.insert(entity.value).second, "duplicate entity ID");
    };
    std::size_t insert_count{};
    const auto inserts = [&](const std::vector<NativeInsert>& chain) {
        require(chain.size() <= 8,"insert chain supports up to eight effects"); insert_count += chain.size();
        require(insert_count <= 32,"project supports up to 32 native inserts");
        for (const auto& effect : chain) { effect.validate(); add_id(effect.id); }
    };
    inserts(master_inserts);
    for(const auto& t:tracks)require((t.stretch_backend==stretch::Backend::signalsmith||t.stretch_backend==stretch::Backend::drums)&&
        (t.kind==TrackKind::audio||t.stretch_backend==stretch::Backend::signalsmith),"Invalid channel stretch mode");
    for(const auto& c:clips)if(c.stretch)for(const auto& t:tracks)if(t.id==c.track)
        require(stretch::supports(t.stretch_backend,c.stretch->parameters),"MR Timestretch Drums supports time ratios 0.25–4 without pitch/formants; select Signalsmith");
    require(separation_results.size()<=64,"Too many separation results (64)");
    const auto digest=[](const std::string& s){return s.size()==64&&s.find_first_not_of("0123456789abcdef")==std::string::npos;};
    const auto text=[](const std::string& s,std::size_t limit){return s.size()<=limit&&s.find('\0')==std::string::npos;};
    for(const auto& r:separation_results){
        add_id(r.id);
        require(r.id.value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==std::string::npos,"Unsafe separation identity");
        require(!r.source_clip.value.empty()&&text(r.source_clip.value,128)&&!r.source.empty()&&text(r.source,32768)&&digest(r.source_sha256),"Invalid separation source");
        require(!r.model.empty()&&text(r.model,128)&&!r.model_version.empty()&&text(r.model_version,128)&&!r.provenance.empty()&&text(r.provenance,65536),"Invalid separation provenance");
        require(r.source_rate>=8000&&r.source_rate<=96000&&r.sample_rate>=8000&&r.sample_rate<=96000&&r.source_offset>=0&&r.source_offset<=max_sample&&r.source_frames>0&&r.source_frames<=max_sample-r.source_offset,"Invalid separation source range");
        require(r.fade_curves.valid()&&(r.fade_in||!r.fade_curves.in)&&(r.fade_out||!r.fade_curves.out),"Invalid separation fade curve");
        require(r.start>=0&&r.start<=max_sample&&r.frames>0&&r.frames<=max_sample-r.start&&r.fade_in>=0&&r.fade_out>=0&&r.fade_in<=r.frames&&r.fade_out<=r.frames,"Invalid separation placement");
        require(r.manifest.role=="manifest"&&(!r.stems.empty()&&r.stems.size()<=53),"Unsupported separation outputs");
        std::set<std::string> roles,files;
        const auto file=[&](const SeparationFile& f){require(!f.source.empty()&&text(f.source,32768)&&digest(f.sha256)&&f.bytes>0&&f.bytes<=512*1024*1024&&files.insert(f.source).second,"Invalid separation file");};
        file(r.manifest);
        for(const auto& f:r.stems){file(f);require((!f.role.empty()&&f.role!="manifest"&&f.role.size()<=64&&f.role.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==std::string::npos)&&roles.insert(f.role).second,"Invalid separation stem");}

    }
    require(transcription_results.size()<=64,"Too many transcription records (64)");
    for(const auto& record:transcription_results){
        add_id(record.id);require(!record.source_clip.value.empty()&&text(record.source_clip.value,128),"Invalid transcription source identity");
        require(!record.provenance.empty()&&text(record.provenance,8192),"Invalid transcription provenance");
        require(!record.midi_clips.empty()&&record.midi_clips.size()<=128,"Invalid transcription clip count");
        std::set<std::string> references;for(const auto& clip:record.midi_clips)require(!clip.value.empty()&&text(clip.value,128)&&references.insert(clip.value).second,"Invalid transcription clip reference");
    }
    add_id(id);
    std::unordered_map<std::string, const Folder*> folder_by_id;
    for (const auto& folder : folders) {
        add_id(folder.id);
        folder_by_id.emplace(folder.id.value, &folder);
    }
    for (const auto& folder : folders) {
        std::unordered_set<std::string> visited{folder.id.value};
        auto parent = folder.parent;
        while (parent) {
            require(folder_by_id.contains(parent->value), "missing parent folder");
            require(visited.insert(parent->value).second, "folder hierarchy cycle");
            parent = folder_by_id.at(parent->value)->parent;
        }
    }
    std::unordered_map<std::string,const InstrumentFreeze*> frozen;
    for(const auto& freeze:instrument_freezes){
        require(frozen.emplace(freeze.track.value,&freeze).second,"Duplicate instrument freeze");
        require(!freeze.originals.empty()&&freeze.originals.size()<=4096,"Invalid original Freeze clips");
        require(freeze.mode==FreezeMode::instrument_only||freeze.mode==FreezeMode::with_inserts,"Invalid Freeze mode");
        inserts(freeze.inserts);
    }
    std::unordered_set<std::string> track_ids;
    for (const auto& track : tracks) {
        if (const auto& source = track.arranger_part) {
            require(track.kind == TrackKind::instrument, "Smart Arranger destination requires an instrument track");
            require(!source->arranger.value.empty() && text(source->arranger.value, 128) &&
                    !source->part.empty() && text(source->part, 128), "invalid Smart Arranger source");
        }
        track.mix.validate(); physical(track.hardware_outputs); inserts(track.inserts);
        require(track.kind!=TrackKind::midi||(!track.automation_expanded&&track.automation.empty()),"automation requires an audio mixer track");
        require(track.automation.size()<=max_automation_lanes,"too many automation lanes");
        std::map<std::string,std::size_t> automated;
        for(const auto& lane:track.automation){
            const auto target=static_cast<int>(lane.target.kind);
            require(target>=0&&target<=3&&(target>=2)==!lane.target.instance.value.empty()&&
                (target==3||(!lane.target.parameter&&!lane.steps))&&lane.steps<=2147483647u,"invalid automation target");
            if(target==3&&lane.read&&!lane.points.empty())
                require(++automated[lane.target.instance.value]<=max_automated_parameters,"too many automated parameters on one insert");
            require(lane.clip_regions.empty()&&std::ranges::count(track.automation,lane.target,&TrackAutomationLane::target)==1&&lane.color<=0xffffff&&lane.points.size()<=8192&&lane.height>=TrackAutomationLane::minimum_height&&lane.height<=TrackAutomationLane::maximum_height,"invalid automation lane");
            Tick previous=-1;
            for(const auto& point:lane.points){
                require(point.control_x>=0&&point.control_x<1&&point.tick>previous&&point.tick<=max_tick&&std::isfinite(point.value)&&std::isfinite(point.bend)&&point.bend>=-1.f&&point.bend<=1.f&&point.value>=(target==1?-1.f:0.f)&&point.value<=((target==0||target==2)?16.f:1.f),"invalid automation point");previous=point.tick;
            }
        }
        require(!track.fx_channel||track.kind==TrackKind::bus,"FX role requires bus");
        require(track.kind != TrackKind::midi || track.inserts.empty(),"audio inserts require an audio track or bus");
        require(track.hardware_outputs.empty() || (!track.output && track.kind != TrackKind::midi),"hardware output conflicts with bus/MIDI routing");
        add_id(track.id);
        require(track.kind == TrackKind::audio || track.kind == TrackKind::midi || track.kind == TrackKind::bus || track.kind == TrackKind::instrument, "invalid track kind");
        const auto& control=track.control;
        if(control!=MidiControl{}){
            require(track.kind==TrackKind::audio&&control.port.size()<=256&&control.channel>=-1&&control.channel<16&&
                (control.port.empty()||std::ranges::none_of(tracks,[&](const auto& other){return other.midi_output==control.port;}))&&
                control.effects.size()<=8&&
                control.bindings.size()<=max_automation_lanes,"invalid audio MIDI control");
            for(const auto& fx:control.effects)
                require(!fx.value.empty()&&fx.value.size()<=256&&std::ranges::count(control.effects,fx)==1,"invalid MIDI effect");
            for(const auto& b:control.bindings){
                const auto& k=b.target;
                require(!b.port.empty()&&b.port.size()<=256&&b.channel>=0&&b.channel<16&&b.cc>=0&&b.cc<128&&
                    std::ranges::count(control.bindings,k,&MidiBinding::target)==1&&k.instance.value.size()<=256&&
                    ((k.kind==TrackAutomationTarget::plugin&&!k.instance.value.empty())||
                     (k.kind==TrackAutomationTarget::send&&!k.instance.value.empty()&&!k.parameter)||
                     ((k.kind==TrackAutomationTarget::volume||k.kind==TrackAutomationTarget::pan)&&k.instance.value.empty()&&!k.parameter)),
                    "invalid MIDI assignment");
            }
        }
        require(track.midi_input.size()<=256 && track.midi_channel>=-1 && track.midi_channel<=15,"invalid MIDI input");
        require(track.midi_output.size()<=256&&track.midi_output_channel>=-1&&track.midi_output_channel<=15,"invalid MIDI output");
        require(track.kind==TrackKind::instrument||(track.midi_output.empty()&&track.midi_output_channel==-1),"MIDI output requires an instrument track");
        require(track.midi_output.empty()||track.midi_input!=track.midi_output,"MIDI feedback: input and output cannot use the same endpoint");
        require(track.kind==TrackKind::instrument || (track.midi_input.empty()&&track.midi_channel==-1&&track.midi_monitor),"MIDI input requires an instrument track");
        require(!track.midi_drum_mode || track.kind == TrackKind::instrument, "MIDI editor presentation requires an instrument track");
        require(track.midi_note_color_mode == MidiNoteColorMode::velocity ||
                (track.kind == TrackKind::instrument && (track.midi_note_color_mode == MidiNoteColorMode::clip || track.midi_note_color_mode == MidiNoteColorMode::instrument)),
                "invalid MIDI note color mode");
        require(track.articulation_lane_names.size()<=max_articulation_lanes,"too many articulation lane names");
        for(const auto& name:track.articulation_lane_names)require(name.size()<=256,"invalid articulation lane name");
        if(track.articulations){
            require(track.kind==TrackKind::instrument,"instrument required for articulations");
            track.articulations->validate();
        }
        if (track.drum_map) {
            require(track.kind == TrackKind::instrument, "drum map requires an instrument track");
            track.drum_map->validate();
        }
        if(const auto saved=frozen.find(track.id.value);saved!=frozen.end()){
            const auto& bake=*saved->second;
            const bool instrument=track.kind==TrackKind::instrument;
            require((instrument||track.kind==TrackKind::audio)&&track.midi_output.empty()&&!track.input_monitor,
                    "Unfreeze before changing the track configuration");
            require(track.inserts.size()+bake.inserts.size()<=8,"Frozen and live inserts exceed track capacity");
            require(instrument?(!bake.inserts.empty()&&bake.inserts.front().kind==InsertKind::vst3&&!bake.inserts.front().bypass):true,
                    "Invalid frozen instrument");
            if(bake.mode==FreezeMode::with_inserts)require(!bake.inserts.empty()&&track.inserts.empty(),"Unfreeze before editing the baked insert chain");
            else require(bake.inserts.size()==(instrument?1u:0u),"Invalid frozen insert chain for this track");
        }
        else
            require(track.kind!=TrackKind::instrument || track.inserts.empty() || track.inserts.front().kind==InsertKind::vst3,"instrument must be the first VST3 insert");
        require(!track.folder || folder_by_id.contains(track.folder->value), "missing track folder");
        require(!track.color || *track.color<=0xFFFFFF,"invalid channel RGB");
        track_ids.insert(track.id.value);
    }
    std::unordered_map<std::string, const Track*> channels;
    for (const auto& track : tracks) channels.emplace(track.id.value,&track);
    const auto midi_track = [&](const Id& id) {
        const auto track = channels.find(id.value);
        return track != channels.end() &&
            (track->second->kind == TrackKind::instrument || track->second->kind == TrackKind::midi);
    };
    std::unordered_map<std::string, const SmartArranger*> arranger_by_id;
    for (const auto& arranger : smart_arrangers) {
        add_id(arranger.id);
        arranger_by_id.emplace(arranger.id.value,&arranger);
        require(!arranger.name.empty() && text(arranger.name, 128), "invalid Smart Arranger name");
        require(folder_by_id.contains(arranger.owner.value) || midi_track(arranger.owner),
                "missing Smart Arranger owner");
        require(!arranger.lead || midi_track(*arranger.lead), "missing Smart Arranger lead");
        require((arranger.type == SmartArrangerType::smart_voicing || (arranger.type == SmartArrangerType::bass && arranger.input == SmartArrangerInput::track)) &&
                (arranger.bass_strings==0 || arranger.bass_strings==4 || arranger.bass_strings==5) &&
                arranger.bass_tessitura>=-1 && arranger.bass_tessitura<=127 &&
                arranger.input >= SmartArrangerInput::track && arranger.input <= SmartArrangerInput::live_direct &&
                arranger.settings.type >= SmartVoicingType::closed && arranger.settings.type <= SmartVoicingType::cluster &&
                arranger.settings.tension >= SmartVoicingTension::clean && arranger.settings.tension <= SmartVoicingTension::rich &&
                arranger.distribution >= DirectMidiDistribution::top_down && arranger.distribution <= DirectMidiDistribution::fill_four,
                "invalid Smart Arranger settings");
        if (const auto& voicing_key = arranger.settings.key)
            require(voicing_key->root >= 0 && voicing_key->root < 12 && (voicing_key->intervals & 1u) && voicing_key->intervals < 4096,
                    "invalid Smart Arranger key");
    }
    // Each destination has one input. Follow its upstream lead until reaching
    // authored MIDI. V1 on its own lead is the supported monitor route.
    std::unordered_map<const Track*,int> arranger_visit;
    std::vector<const Track*> arranger_path;
    for (const auto& track : tracks) {
        arranger_path.clear();
        const auto* destination=&track;
        while(destination->arranger_part) {
            const auto state=arranger_visit[destination];
            if(state==2)break;
            require(state!=1,"Smart Arranger routing cycle");
            arranger_visit[destination]=1;
            arranger_path.push_back(destination);
            const auto& source=*destination->arranger_part;
            const auto instance=arranger_by_id.find(source.arranger.value);
            if(instance==arranger_by_id.end()||!instance->second->lead)break;
            const auto& lead=*instance->second->lead;
            if(lead==destination->id&&source.part=="v1")break;
            destination=channels.at(lead.value);
        }
        for(const auto* visited:arranger_path)arranger_visit[visited]=2;
    }
    std::unordered_set<std::string> linked_buses;
    for(const auto& folder:folders)if(folder.bus){
        require(channels.contains(folder.bus->value)&&channels.at(folder.bus->value)->kind==TrackKind::bus,"Missing folder Bus");
        require(linked_buses.insert(folder.bus->value).second,"Bus linked to multiple folders");
    }
    std::unordered_map<std::string,int> color;
    for (const auto& track : tracks) {
        require(track.kind != TrackKind::midi || (!track.output && track.sends.empty()), "MIDI audio routing is not supported");
        require(!track.input_stereo || (track.kind == TrackKind::audio && track.input >= 0 && track.input < 63),"stereo input requires adjacent physical channels");
        require(!track.input_monitor || track.kind == TrackKind::audio,"only audio tracks can monitor input");
        require(track.input >= -2 && track.input < 64 && (track.kind == TrackKind::audio || track.input == -2), "invalid track input");
        require(track.sends.size() <= 8, "at most eight sends per channel");
        std::unordered_set<std::string> destinations;
        for (const auto& send : track.sends) {
            require(std::isfinite(send.gain) && send.gain >= 0 && send.gain <= 16, "invalid send gain");
            require(destinations.insert(send.bus.value).second, "duplicate send destination");
        }
    }
    // Iterative DFS avoids recursion limits for imported projects. Main output and
    // sends participate in the same DAG, including disabled/zero-level sends.
    for (const auto& root : tracks) {
        std::vector<std::pair<const Track*,std::size_t>> stack;
        if (color[root.id.value] == 2) continue;
        color[root.id.value] = 1; stack.emplace_back(&root,0);
        while (!stack.empty()) {
            auto& [track,index] = stack.back();
            if (index == track->sends.size()+1) { color[track->id.value] = 2; stack.pop_back(); continue; }
            const auto edge_index = index++;
            const auto destination = edge_index == 0 ? track->output : std::optional<Id>{track->sends[edge_index-1].bus};
            if (!destination) continue;
            require(channels.contains(destination->value), "missing output/send bus");
            const auto* bus = channels.at(destination->value);
            require(bus->kind == TrackKind::bus, "output/send destination must be a bus");
            require(color[bus->id.value] != 1, "audio routing cycle");
            if (color[bus->id.value] == 0) { color[bus->id.value] = 1; stack.emplace_back(bus,0); }
        }
    }
    std::size_t midi_notes{},saved_bass_notes{},midi_events{},riff_markers{},pitch_notes{},pitch_curve_points{},pitch_segments{},pitch_shift_spans{},pitch_overrides{},pitch_timing_anchors{},pitch_tone_edits{};
    // Bound the already existing prepared-graph parameter capacity for future
    // scoped lanes as well; unavailable targets remain stored but are not scheduled.
    std::map<std::pair<std::string,std::string>,std::set<std::uint32_t>> scoped_targets;
    const auto count_target=[&](const Track& track,const TrackAutomationLane& lane){
        if(!lane.read||lane.target.kind!=TrackAutomationTarget::plugin||
           (lane.points.empty()&&lane.clip_regions.empty())||
           std::ranges::find(track.inserts,lane.target.instance,&NativeInsert::id)==track.inserts.end())return;
        auto& parameters=scoped_targets[{track.id.value,lane.target.instance.value}];
        parameters.insert(lane.target.parameter);
        require(parameters.size()<=max_automated_parameters,"too many prepared automation parameters on one insert");
    };
    for(const auto& track:tracks)for(const auto& lane:track.automation)count_target(track,lane);
    for(const auto& clip:clips)if(!clip.muted){
        const auto track=channels.find(clip.track.value);
        if(track!=channels.end())for(const auto& lane:clip.automation)count_target(*track->second,lane);
    }
    const auto validate_clip=[&](const Clip& clip) {
        add_id(clip.id);
        require(!clip.color||*clip.color<=0xFFFFFF,"invalid clip color");
        require(track_ids.contains(clip.track.value), "missing clip track");
        require(channels.at(clip.track.value)->kind != TrackKind::bus, "bus cannot contain clips");
        require(clip.automation.size()<=max_automation_lanes,"too many clip automation lanes");
        std::map<std::string,std::size_t> clip_automated;
        for(const auto& lane:clip.automation){
            // Missing or moved plugin instances remain dormant; do not guess a new target.
            require(lane.target.kind==TrackAutomationTarget::plugin&&
                    !lane.target.instance.value.empty()&&text(lane.target.instance.value,128)&&
                    lane.steps<=2147483647u&&lane.color<=0xffffff&&
                    lane.points.size()<=8192&&lane.clip_regions.size()<=8192&&(lane.clip_regions.empty()||lane.points.empty())&&lane.height>=TrackAutomationLane::minimum_height&&
                    lane.height<=TrackAutomationLane::maximum_height&&
                    std::ranges::count(clip.automation,lane.target,&TrackAutomationLane::target)==1,
                    "invalid clip automation lane");
            if(lane.read&&(!lane.points.empty()||!lane.clip_regions.empty()))
                require(++clip_automated[lane.target.instance.value]<=max_automated_parameters,
                        "too many clip automated parameters on one insert");
            const auto maximum=clip.midi?max_tick:max_sample;
            const auto valid_points=[&](const auto& points,Tick minimum){
                Tick previous=minimum-1;
                for(const auto& point:points){
                    require(point.tick>previous&&point.tick<=maximum&&std::isfinite(point.value)&&
                            point.value>=0&&point.value<=1&&std::isfinite(point.bend)&&
                            point.bend>=-1&&point.bend<=1&&point.control_x>=0&&point.control_x<1,
                            "invalid clip automation point");
                    previous=point.tick;
                }
            };
            valid_points(lane.points,0);
            std::size_t total{};
            for(const auto& region:lane.clip_regions){
                total+=region.points.size();
                require(region.begin>=0&&region.end>region.begin&&region.end<=maximum&&
                        region.points.size()<=8192&&total<=65536,"invalid clip automation region");
                // Merging a trimmed source may leave its original shape's latent
                // control points just before the new source origin.
                valid_points(region.points,-maximum);
            }
        }
        if (clip.midi) {
            const auto& m=*clip.midi;
            require(channels.at(clip.track.value)->kind==TrackKind::instrument,"MIDI clip requires an instrument track");
            require(!clip.pitch&&!clip.stretch&&clip.fade_in==0&&clip.fade_out==0&&clip.fade_curves==FadeCurves{}&&clip.start==0 && clip.length==1 && clip.source_offset==0 && clip.source.empty(),"MIDI clip sample fields must be defaults");
            require(m.start>=0 && m.start<=max_tick && m.length>0 && m.length<=max_tick-m.start,"invalid MIDI clip range");
            require(m.source_offset>=0 && m.source_offset<=max_tick-m.length,"invalid MIDI source offset");
            require(std::isfinite(m.source_bpm)&&(m.source_bpm==0? !m.source_timing_preserved:
                m.source_bpm>0&&m.source_bpm<=60000000.0),"invalid MIDI source tempo");
            require(m.articulations.size()<=8192,"too many articulation events");
            require(m.articulation_lanes>=1&&m.articulation_lanes<=max_articulation_lanes,"invalid articulation lanes");
            Tick previous_switch=-1;int previous_lane=-1;
            for(const auto& e:m.articulations){
                require(e.velocity>=0&&e.velocity<=127&&e.lane>=0&&e.lane<m.articulation_lanes&&e.start>=0&&
                        (e.start>previous_switch||(e.start==previous_switch&&e.lane>previous_lane)) && e.start<=max_tick && e.length>0 && e.length<=max_tick-e.start
                        && !e.row.empty() && e.row.size()<=128,"invalid articulation event");
                previous_switch=e.start;previous_lane=e.lane;
            }
            require(m.source_chords.size()<=max_riff_source_chords&&m.source_chords.size()<=max_project_midi_notes-riff_markers,"too many source chords");
            riff_markers+=m.source_chords.size();
            require(!m.riff_adapt_enabled||(!clip.smart_arranger_enabled&&std::ranges::any_of(m.source_chords,
                [](const auto& marker){return marker.harmony.has_value();})),"Riff Adapt requires an ordinary clip with source harmony");
            Tick preceding_chord_end=0;
            for(const auto& marker:m.source_chords){
                require(marker.start>=preceding_chord_end&&marker.end>marker.start&&marker.end<=max_tick&&
                        !marker.symbol.empty()&&marker.symbol.size()<=256&&(!marker.harmony||marker.harmony->valid())&&
                        (!marker.next_harmony||marker.next_harmony->valid()),"invalid or overlapping riff source chords");
                require(!marker.key||(marker.key->root>=0&&marker.key->root<12&&(marker.key->intervals&1u)&&marker.key->intervals<4096),"invalid riff source key");
                preceding_chord_end=marker.end;
            }
            midi_notes+=m.notes.size();
            require(m.notes.size()<=max_project_midi_notes && midi_notes<=max_project_midi_notes,"project supports up to 32768 MIDI notes");
            const auto validate_note=[](const MidiNote& n){
                require(n.start>=0 && n.start<=max_tick && n.length>0 && n.length<=max_tick-n.start,"invalid MIDI note range");
                require(n.pitch>=0&&n.pitch<=127&&n.velocity>=1&&n.velocity<=127&&n.channel>=0&&n.channel<=15,"invalid MIDI note data");
                require(n.riff_tessitura>=-1&&n.riff_tessitura<=127,"invalid riff tessitura");
                require(n.tessitura_percent>=-100&&n.tessitura_percent<=100&&n.tessitura_original_pitch>=-1&&n.tessitura_original_pitch<=127&&n.tessitura_group>=0&&n.tessitura_rank_percent>=0&&n.tessitura_rank_percent<=100,"invalid relative tessitura");
                if(n.riff_source){
                    const auto& source=*n.riff_source;
                    require(source.chord.valid()&&(!source.next||source.next->valid())&&
                        (!source.key||(source.key->root>=0&&source.key->root<12&&(source.key->intervals&1u)&&source.key->intervals<4096))&&
                        !n.service&&!n.riff_literal,"invalid captured source harmony");
                }
            };
            for(const auto& n:m.notes){add_id(n.id);validate_note(n);}
            if(m.bass_degree_source){
                require(!clip.smart_arranger_enabled,"Bass source requires an ordinary MIDI clip");
                require(m.bass_degree_source->size()<=max_project_midi_notes-saved_bass_notes,"too many saved Bass degree notes");
                saved_bass_notes+=m.bass_degree_source->size();
                std::unordered_set<std::string> source_ids;
                for(const auto& n:*m.bass_degree_source){
                    require(!n.id.value.empty()&&n.id.value.size()<=128&&source_ids.insert(n.id.value).second,"invalid Bass degree note ID");
                    validate_note(n);
                }
            }
            midi_events+=m.events.size();require(m.events.size()<=8192&&midi_events<=65536,"too many MIDI channel events");
            for(const auto& e:m.events){add_id(e.id);require(e.start>=0&&e.start<=max_tick&&e.kind>=2&&e.kind<=6&&e.channel>=0&&e.channel<16&&e.data1>=0&&e.data1<128&&e.data2>=0&&e.data2<128&&e.control_x>=0&&e.control_x<1&&
                (e.control_x>0?((e.kind>=4||(e.kind==2&&continuous_cc(e.data1)))&&e.bend>=-(e.kind==5?16383:127)&&e.bend<=(e.kind==5?16383:127)):
                (e.bend>=-127&&e.bend<=127&&(!e.bend||(e.kind==2&&continuous_cc(e.data1))))),"invalid MIDI channel event");}
            return;
        }
        require(clip.start >= 0 && clip.start <= max_sample, "invalid clip start");
        require(clip.length > 0 && clip.length <= max_sample - clip.start, "invalid clip length");
        require(clip.fade_in>=0&&clip.fade_out>=0&&clip.fade_in<=clip.length&&clip.fade_out<=clip.length,"invalid audio fade duration");
        require(clip.fade_curves.valid()&&(clip.fade_in||!clip.fade_curves.in)&&(clip.fade_out||!clip.fade_curves.out),"invalid audio fade curve");
        validate_audio_stretch(clip);
        require(!clip.stretch||std::none_of(ara_bindings.begin(),ara_bindings.end(),[&](const auto& b){return b.source==clip.source;}),"Detach native time / pitch before attaching ARA processing");
        require(clip.source_offset >= 0 && clip.source_offset <= max_sample - audio_source_span(clip),
                "invalid source offset");
        if(clip.pitch){
            require(!clip.stretch,"Render in Place or reset native Time / Pitch before enabling MR Pitch");
            const auto& instance=*clip.pitch;
            const auto& key=instance.analysis;
            require(channels.at(clip.track.value)->kind==TrackKind::audio&&!clip.source.empty(),"MR Pitch requires an audio source");
            require(digest(key.source_sha256)&&digest(key.recipe)&&key.sample_rate==sample_rate&&
                    key.source_frames>0&&key.source_frames<=max_sample&&clip.source_offset<=key.source_frames&&
                    audio_source_span(clip)<=key.source_frames-clip.source_offset,"Invalid MR Pitch source identity");
            require(instance.timing.size()<=max_project_pitch_notes-pitch_timing_anchors&&
                    valid_pitch_timing(instance.timing,key.source_frames),"Invalid MR Pitch timing anchors");
            pitch_timing_anchors+=instance.timing.size();
            require(instance.tone.size()<=max_pitch_notes_per_clip &&
                    instance.tone.size()<=max_project_pitch_notes-pitch_tone_edits,"Too many MR Pitch tone edits");
            pitch_tone_edits+=instance.tone.size();
            Sample tone_end{};
            for(const auto& edit:instance.tone){
                require(edit.range.begin>=tone_end && edit.range.end>edit.range.begin &&
                        edit.range.end<=key.source_frames && std::abs(edit.formant)<=12 &&
                        edit.level_db>=-60 && edit.level_db<=24 && std::abs(edit.balance)<=1 &&
                        (!edit.breath||(!edit.formant&&!edit.balance)) &&
                        (edit.formant||edit.level_db||edit.balance),"Invalid MR Pitch tone edit");
                tone_end=edit.range.end;
            }
            require(std::none_of(ara_bindings.begin(),ara_bindings.end(),[&](const auto& b){return b.source==clip.source;}),"Detach ARA before enabling MR Pitch");
            require(instance.edits.size()<=max_pitch_notes_per_clip&&instance.edits.size()<=max_project_pitch_notes-pitch_notes,"Too many MR Pitch edits");
            pitch_notes+=instance.edits.size();
            require(instance.segments.size()<=max_pitch_notes_per_clip&&
                instance.segments.size()<=max_project_pitch_notes-pitch_segments,"Too many MR Pitch segments");
            pitch_segments+=instance.segments.size();
            Sample segment_end{};
            for(const auto& segment:instance.segments){
                require(segment.begin>=segment_end&&segment.end>segment.begin&&segment.end<=key.source_frames&&
                    std::isfinite(segment.midi_pitch)&&segment.midi_pitch>=0&&segment.midi_pitch<=127,
                    "Invalid MR Pitch segment");
                segment_end=segment.end;
            }
            require(instance.segment_shifts.size()<=max_pitch_notes_per_clip&&
                instance.segment_shifts.size()<=max_project_pitch_notes-pitch_shift_spans,
                "Too many MR Pitch segment shifts");
            pitch_shift_spans+=instance.segment_shifts.size();
            Sample shift_end{};
            for(const auto& span:instance.segment_shifts){
                require(span.begin>=shift_end&&span.end>span.begin&&span.end<=key.source_frames&&
                    std::isfinite(span.semitones)&&std::abs(span.semitones)>1.0e-9&&std::abs(span.semitones)<=48,
                    "Invalid MR Pitch segment shift");
                shift_end=span.end;
            }
            require(instance.segment_overrides.size()<=max_pitch_notes_per_clip&&
                instance.segment_overrides.size()<=max_project_pitch_notes-pitch_overrides,
                "Too many MR Pitch segment corrections");
            pitch_overrides+=instance.segment_overrides.size();
            Sample support_end{};
            auto previous_parameter=PitchSegmentParameter::restore;
            for(const auto& item:instance.segment_overrides){
                require(valid_segment_override(item,key.source_frames)&&item.parameter>=previous_parameter&&
                    (item.parameter!=previous_parameter||item.begin>=support_end),"Invalid MR Pitch segment correction");
                previous_parameter=item.parameter;support_end=item.end;
                require(item.curve.size()<=max_project_pitch_curve_points-pitch_curve_points,
                    "Too many MR Pitch curve points in project");
                pitch_curve_points+=item.curve.size();
            }
            Sample previous_end{};
            for(const auto& note:instance.edits){
                require(note.begin>=previous_end&&note.end>note.begin&&note.end<=key.source_frames&&
                        std::isfinite(note.original_pitch)&&note.original_pitch>=0&&note.original_pitch<=127&&
                        std::isfinite(note.semitones)&&note.semitones>=-48&&note.semitones<=48&&
                        note.original_pitch+note.semitones>=0&&note.original_pitch+note.semitones<=127&&
                        std::isfinite(note.center_offset)&&std::abs(note.center_offset)<=96.0&&
                        (!note.center_strength||(std::isfinite(*note.center_strength)&&*note.center_strength>0&&*note.center_strength<=1))&&
                        std::isfinite(note.contour.modulation)&&note.contour.modulation>=0&&note.contour.modulation<=2&&
                        std::isfinite(note.contour.left_slope)&&std::abs(note.contour.left_slope)<=12&&
                        std::isfinite(note.contour.right_slope)&&std::abs(note.contour.right_slope)<=12&&
                        valid_pitch_curve(note.drawn_curve,note.begin,note.end)&&
                        note.pitch_shift()>=-48&&note.pitch_shift()<=48&&
                        note.original_pitch+note.pitch_shift()>=0&&note.original_pitch+note.pitch_shift()<=127&&
                        std::isfinite(note.drift_correction)&&note.drift_correction>=0&&note.drift_correction<=1,
                        "Invalid MR Pitch note edit");
                previous_end=note.end;
                require(note.drawn_curve.size()<=max_project_pitch_curve_points-pitch_curve_points,
                    "Too many MR Pitch curve points in project");
                pitch_curve_points+=note.drawn_curve.size();
            }
            require(valid_segment_pitch_ranges(instance,{}),"Invalid combined MR Pitch segment shift");
        }
    };
    for(const auto& clip:clips){
        validate_clip(clip);
        if(const auto at=frozen.find(clip.track.value);at!=frozen.end()){
            const auto& f=*at->second;
            require(clip.id==f.rendered_clip&&!clip.midi&&clip.start==f.start&&clip.length==f.length&&
                    !clip.source.empty()&&clip.source_offset==0&&!clip.stretch&&!clip.pitch&&!clip.fade_in&&!clip.muted,
                    "Only fade-out is allowed on the Freeze render; unfreeze before editing its placement or adding clips");
        }
    }
    for(const auto& f:instrument_freezes){
        require(std::any_of(clips.begin(),clips.end(),[&](const auto& c){return c.track==f.track&&c.id==f.rendered_clip;}),
                "Unfreeze before deleting the rendered clip");
        const auto track=std::find_if(tracks.begin(),tracks.end(),[&](const auto& t){return t.id==f.track;});
        require(track!=tracks.end(),"Missing Freeze track");
        for(const auto& clip:f.originals){
            require(clip.track==f.track&&clip.midi.has_value()==(track->kind==TrackKind::instrument),"Invalid original Freeze clip");
            validate_clip(clip);
        }
    }
    const auto lane = [&add_id](const auto& events) {
        Tick last_end = 0;
        for (const auto& event : events) {
            add_id(event.id);
            require(event.start >= last_end && event.start >= 0, "unordered or overlapping musical lane");
            require(event.end > event.start && event.end <= max_tick, "invalid musical range");
            last_end = event.end;
        }
    };
    lane(chords);
    lane(sections);
    for (const auto& chord : chords) {
        require(!chord.symbol.empty() && chord.symbol.size() <= 256, "invalid chord symbol");
        require(!chord.harmony || chord.harmony->valid(), "invalid chord harmony");
        require(!chord.color||*chord.color<=0xFFFFFF,"invalid chord color");
    }
    for (const auto& section : sections) {
        require(!section.name.empty(), "empty section name");
        require(section.color <= 0xFFFFFF, "invalid section color");
    }
    for (const auto& marker : markers) {
        add_id(marker.id);
        require(marker.tick >= 0 && marker.tick <= max_tick, "invalid marker position");
        const auto kind = static_cast<int>(marker.kind);
        require(kind >= 0 && kind <= static_cast<int>(MarkerKind::navigation), "invalid marker kind");
        require(!marker.color || *marker.color<=0xFFFFFF,"invalid marker color");
    }
}
Connection::Connection(std::function<void()> disconnect) : disconnect_(std::move(disconnect)) {}
Connection::Connection(Connection&& other) noexcept
    : disconnect_(std::exchange(other.disconnect_, {})) {}
Connection& Connection::operator=(Connection&& other) noexcept {
    if (this != &other) {
        disconnect();
        disconnect_ = std::exchange(other.disconnect_, {});
    }
    return *this;
}
Connection::~Connection() { disconnect(); }
void Connection::disconnect() noexcept {
    if (disconnect_) {
        auto action = std::exchange(disconnect_, {});
        try { action(); } catch (...) {}
    }
}
} // namespace mrs
