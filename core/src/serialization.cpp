#include <algorithm>
#include <cmath>
#include <mrs/drum_maps.hpp>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace mrs {
namespace {
constexpr std::size_t max_bytes = 16 * 1024 * 1024;
constexpr std::size_t max_entities = 100000;
void tag(std::istream& in, std::string_view expected) {
    std::string value;
    if (!(in >> value) || value != expected) throw std::invalid_argument("invalid snapshot section");
}
std::size_t count(std::istream& in) {
    std::int64_t value{};
    if (!(in >> value) || value < 0 || value > static_cast<std::int64_t>(max_entities))
        throw std::invalid_argument("invalid snapshot count");
    return static_cast<std::size_t>(value);
}
std::string quoted(std::istream& in) {
    std::string value;
    in >> std::ws;
    if (in.peek() != '"' || !(in >> std::quoted(value)))
        throw std::invalid_argument("invalid snapshot string");
    return value;
}
std::optional<Id> parent(std::istream& in) {
    auto value = quoted(in);
    return value.empty() ? std::nullopt : std::optional<Id>{Id{std::move(value)}};
}
void check_stream(std::istream& in) {
    if (!in) throw std::invalid_argument("truncated or malformed snapshot");
}
template<class T> void section(std::ostream& out, std::string_view name, const std::vector<T>& values) {
    if (values.size() > max_entities) throw std::invalid_argument("snapshot entity limit exceeded");
    out << name << ' ' << values.size() << '\n';
}
void write_inserts(std::ostream& out, const std::vector<NativeInsert>& inserts) {
    out << "INSERTS " << inserts.size() << '\n';
    const auto blob=[&](const std::vector<std::byte>& data) { static constexpr char hex[]="0123456789abcdef"; std::string s; for(auto b:data) { auto v=std::to_integer<unsigned>(b);s+=hex[v>>4];s+=hex[v&15]; } out<<std::quoted(s)<<' '; };
    for (const auto& fx : inserts) {
        out << std::quoted(fx.id.value) << ' ' << static_cast<int>(fx.kind) << ' ' << fx.gain << ' ' << fx.frequency << ' ' << fx.q << ' ' << (fx.full_bypass ? 2 : int(fx.bypass)) << '\n';
        for(const auto& b:fx.bands){out<<b.frequency<<' '<<b.gain<<' '<<b.q<<' '<<b.enabled<<' ';}
        out<<'\n';
        out<<std::quoted(fx.plugin_path)<<' '<<std::quoted(fx.class_id)<<' '<<std::quoted(fx.plugin_name)<<' ';blob(fx.component_state);blob(fx.controller_state);out<<fx.parameters.size();for(const auto& p:fx.parameters) out<<' '<<p.id<<' '<<p.value;out<<'\n';
        const auto& ir=fx.ir;out<<std::quoted(ir.name)<<' '<<ir.sample_rate<<' '<<ir.channels<<' '<<ir.mix<<' '<<ir.low_cut<<' '<<ir.high_cut<<' '<<ir.invert<<' '<<ir.samples.size();for(float v:ir.samples)out<<' '<<v;out<<'\n';
        if(fx.kind==InsertKind::rig){const auto& r=fx.rig;out<<"RIG_STATE "<<r.version<<' '<<r.input_gain<<' '<<r.output_gain<<' '<<std::quoted(r.name)<<' '<<std::quoted(r.artwork)<<' '<<std::quoted(r.artwork_rights)<<' '<<r.pre_fx.size()<<' '<<r.post_fx.size()<<'\n';
            for(const auto* lane:{&r.pre_fx,&r.post_fx})for(const auto& m:*lane){out<<"RIG_MODULE "<<std::quoted(m.id.value)<<' '<<std::quoted(m.type_id)<<' '<<m.version<<' '<<m.bypass<<' '<<std::quoted(m.opaque_state)<<' '<<m.parameters.size();for(const auto& p:m.parameters)out<<' '<<p.id<<' '<<p.value;out<<'\n';}}
        out<<"PRESET_NAME "<<std::quoted(fx.preset_name)<<'\n';
        if(wav_core(fx.kind)){out<<"CAB_SELECTION "<<(fx.cab_metadata.empty()?1:2)<<' '<<std::quoted(fx.cab_collection_id)<<' '<<std::quoted(fx.cab_variant_id);
            if(!fx.cab_metadata.empty()){out<<' '<<fx.cab_metadata.size();for(const auto& [k,v]:fx.cab_metadata)out<<' '<<std::quoted(k)<<' '<<std::quoted(v);}out<<'\n';}
        if(fx.kind==InsertKind::reverb||wav_core(fx.kind)){const auto& r=fx.reverb;out<<"REVERB 2 "<<r.pre_delay<<' '<<r.tone<<' '<<r.mix<<' '<<std::quoted(r.name)<<' '<<r.sample_rate<<' '<<r.channels<<' '<<r.frames<<' '<<r.quad_map<<' '<<r.gate_enabled<<' '<<r.gate_threshold<<'\n';
            for(const auto* f:{&r.first,&r.second})out<<std::quoted(f->relative)<<' '<<std::quoted(f->absolute)<<' '<<std::quoted(f->digest)<<' '<<f->bytes<<'\n';}
    }
}
std::vector<NativeInsert> read_inserts(std::istream& in, std::uint32_t version) {
    tag(in,"INSERTS"); const auto n=count(in); if (n>8) throw std::invalid_argument("too many inserts");
    std::vector<NativeInsert> result;
    for (std::size_t i=0;i<n;++i) {
        NativeInsert fx; fx.id={quoted(in)}; int kind{},bypass{};
        in >> kind >> fx.gain >> fx.frequency >> fx.q >> bypass; check_stream(in);
        if (kind<0 || kind>(version>=24 ? 10 : version>=23 ? 8 : version>=16 ? 7 : version>=10 ? 6 : version>=9 ? 5 : 3) || (bypass<0 || bypass>(version>=45?2:1))) throw std::invalid_argument("invalid insert kind/bypass");
        fx.kind=static_cast<InsertKind>(kind); fx.bypass=bypass!=0; fx.full_bypass=bypass==2;
        if(version>=9) {
            for(auto& b:fx.bands) {int enabled{};in>>b.frequency>>b.gain>>b.q>>enabled;check_stream(in);if(enabled!=0 && enabled!=1) throw std::invalid_argument("invalid EQ enable");b.enabled=enabled!=0;}
            fx.plugin_path=quoted(in);fx.class_id=quoted(in);fx.plugin_name=quoted(in);
            const auto blob=[&]() { auto s=quoted(in);if(s.size()>2*1024*1024 || s.size()%2) throw std::invalid_argument("invalid plugin blob");std::vector<std::byte> data;const auto digit=[](char c)->unsigned {if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;throw std::invalid_argument("invalid plugin hex");};for(std::size_t j=0;j<s.size();j+=2)data.push_back(static_cast<std::byte>(digit(s[j])*16+digit(s[j+1])));return data;};
            fx.component_state=blob();fx.controller_state=blob();auto nparams=count(in);if(nparams>4096)throw std::invalid_argument("too many plugin parameters");for(std::size_t j=0;j<nparams;++j){InsertParameter p;in>>p.id>>p.value;check_stream(in);fx.parameters.push_back(p);}
        }
        if(version>=10){auto& ir=fx.ir;ir.name=quoted(in);int invert{};std::int64_t samples{};in>>ir.sample_rate>>ir.channels>>ir.mix>>ir.low_cut>>ir.high_cut>>invert>>samples;check_stream(in);if((invert!=0&&invert!=1)||samples<0||samples>384000)throw std::invalid_argument("invalid Cab IR snapshot");ir.invert=invert!=0;ir.samples.resize(static_cast<std::size_t>(samples));for(float& v:ir.samples)in>>v;check_stream(in);}
        if(fx.kind==InsertKind::rig){tag(in,"RIG_STATE");auto& r=fx.rig;in>>r.version>>r.input_gain>>r.output_gain;r.name=quoted(in);r.artwork=quoted(in);r.artwork_rights=quoted(in);const auto pre=count(in),post=count(in);if(pre>rig_lane_capacity||post>rig_lane_capacity||((version<25||r.version<2)&&(pre||post)))throw std::invalid_argument("Unsupported Rig modules");
            const auto read=[&](std::vector<RigModule>& lane,std::size_t total){for(std::size_t j=0;j<total;++j){tag(in,"RIG_MODULE");RigModule m;m.id={quoted(in)};m.type_id=quoted(in);int bypass{};in>>m.version>>bypass;check_stream(in);if(bypass!=0&&bypass!=1)throw std::invalid_argument("Invalid module bypass");m.bypass=bypass!=0;m.opaque_state=quoted(in);const auto nparams=count(in);if(nparams>64)throw std::invalid_argument("Too many module parameters");for(std::size_t k=0;k<nparams;++k){InsertParameter p;in>>p.id>>p.value;check_stream(in);m.parameters.push_back(p);}lane.push_back(std::move(m));}};
            read(r.pre_fx,pre);read(r.post_fx,post);r.validate();}
        if(version>=15){tag(in,"PRESET_NAME");fx.preset_name=quoted(in);}
        if(wav_core(fx.kind)){tag(in,"CAB_SELECTION");unsigned v{};in>>v;if(v!=1&&v!=2)throw std::invalid_argument("Unsupported Cab selection");fx.cab_collection_id=quoted(in);fx.cab_variant_id=quoted(in);
            if(v==2){const auto fields=count(in);if(fields>128)throw std::invalid_argument("Too many Cab metadata fields");for(std::size_t j=0;j<fields;++j){auto k=quoted(in),value=quoted(in);if(!fx.cab_metadata.emplace(k,value).second)throw std::invalid_argument("Duplicate Cab metadata");}validate_cab_metadata(fx.cab_metadata);}}
        if(fx.kind==InsertKind::reverb||wav_core(fx.kind)){tag(in,"REVERB");unsigned state_version{};in>>state_version;if(state_version!=1&&(state_version!=2||version<17))throw std::invalid_argument("unsupported MR Reverb state");auto& r=fx.reverb;
            in>>r.pre_delay>>r.tone>>r.mix;r.name=quoted(in);in>>r.sample_rate>>r.channels>>r.frames>>r.quad_map;
            if(state_version==2){int enabled{};in>>enabled>>r.gate_threshold;check_stream(in);if(enabled!=0&&enabled!=1)throw std::invalid_argument("invalid MR Reverb gate enable");r.gate_enabled=enabled!=0;}
            for(auto* f:{&r.first,&r.second}){f->relative=quoted(in);f->absolute=quoted(in);f->digest=quoted(in);in>>f->bytes;}check_stream(in);r.validate();}
        result.push_back(std::move(fx));
    }
    return result;
}
void write_clip(std::ostream& out,const Clip& clip,bool clip_mute,bool fade_curves,bool pitch_wire,bool drift_wire,bool strength_wire,bool contour_wire,bool drawn_wire,bool segment_wire,bool shift_wire,bool override_wire,bool timing_wire,bool curve_wire,bool arranger_clip_wire,bool bass_source_wire,bool art_wire,bool multi,bool velocity_wire,bool riff_wire,bool tessitura_wire,bool relative_tessitura_wire,bool source_tempo_wire,bool bezier_wire,bool tone_wire){
    out << std::quoted(clip.id.value) << ' ' << std::quoted(clip.track.value) << ' '
        << std::quoted(clip.name) << ' ' << clip.start << ' ' << clip.length << ' '
        << clip.source_offset << ' ' << std::quoted(clip.source) << '\n';
    out << "MIDI " << static_cast<int>(clip.midi.has_value()) << '\n';
    if(clip.midi){const auto& m=*clip.midi;out<<m.start<<' '<<m.length<<' '<<m.source_offset<<' '<<m.notes.size()<<'\n';for(const auto& n:m.notes)out<<std::quoted(n.id.value)<<' '<<n.start<<' '<<n.length<<' '<<n.pitch<<' '<<n.velocity<<' '<<n.channel<<'\n';}
    out<<"MIDIEVENTS "<<(clip.midi?clip.midi->events.size():0)<<'\n';if(clip.midi)for(const auto& e:clip.midi->events){out<<std::quoted(e.id.value)<<' '<<e.start<<' '<<e.kind<<' '<<e.channel<<' '<<e.data1<<' '<<e.data2;if(curve_wire)out<<' '<<e.bend;if(bezier_wire)out<<' '<<e.control_x;out<<'\n';}
    out<<"CLIPCOLOR "<<(clip.color?1:0)<<' '<<clip.color.value_or(0)<<'\n';
    out<<"AUDIOFADE "<<clip.fade_in<<' '<<clip.fade_out<<'\n';
    if(clip_mute||fade_curves)out<<"CLIPMUTE "<<clip.muted<<'\n';
    if(fade_curves)out<<"FADECURVES "<<clip.fade_curves.in<<' '<<clip.fade_curves.out<<'\n';
    if(pitch_wire){
        out<<"MR_PITCH "<<static_cast<int>(clip.pitch.has_value())<<'\n';
        if(clip.pitch){
            const auto& p=*clip.pitch;const auto& k=p.analysis;
            out<<std::quoted(k.source_sha256)<<' '<<std::quoted(k.recipe)<<' '<<k.sample_rate<<' '<<k.source_frames<<' '<<p.bypass<<' '<<p.edits.size()<<'\n';
            for(const auto& n:p.edits){
                out<<n.begin<<' '<<n.end<<' '<<n.original_pitch<<' '<<n.semitones;
                if(drift_wire)out<<' '<<n.drift_correction<<' '<<n.center_offset;
                if(strength_wire)out<<' '<<n.center_strength.value_or(-1.0);
                if(contour_wire)out<<' '<<n.contour.modulation<<' '<<n.contour.left_slope<<' '<<n.contour.right_slope;
                if(drawn_wire){
                    out<<' '<<n.drawn_curve.size();
                    for(const auto& point:n.drawn_curve)out<<' '<<point.sample<<' '<<point.semitones;
                }
                out<<'\n';
            }
            if(segment_wire){
                out<<"MR_PITCH_SEGMENTS "<<p.segments.size()<<'\n';
                for(const auto& n:p.segments)out<<n.begin<<' '<<n.end<<' '<<n.midi_pitch<<'\n';
            }
            if(shift_wire){
                out<<"MR_PITCH_SEGMENT_SHIFTS "<<p.segment_shifts.size()<<'\n';
                for(const auto& n:p.segment_shifts)out<<n.begin<<' '<<n.end<<' '<<n.semitones<<'\n';
            }
            if(override_wire){
                out<<"MR_PITCH_SEGMENT_OVERRIDES "<<p.segment_overrides.size()<<'\n';
                for(const auto& n:p.segment_overrides){
                    out<<n.begin<<' '<<n.end<<' '<<n.domain_begin<<' '<<n.domain_end<<' '
                        <<static_cast<unsigned>(n.parameter)<<' '<<n.value<<' '<<n.reference<<' '<<n.curve.size();
                    for(const auto& point:n.curve)out<<' '<<point.sample<<' '<<point.semitones;
                    out<<'\n';
                }
            }
            if(tone_wire){
                out<<"MR_PITCH_TONE "<<p.tone.size()<<'\n';
                for(const auto& edit:p.tone)
                    out<<edit.range.begin<<' '<<edit.range.end<<' '<<edit.formant<<' '
                       <<edit.level_db<<' '<<edit.balance<<' '<<edit.breath<<'\n';
            }
            if(timing_wire){
                out<<"MR_PITCH_TIMING "<<p.timing.size()<<'\n';
                for(const auto& anchor:p.timing)out<<anchor.source<<' '<<anchor.output<<'\n';
            }
        }
    }
    if(arranger_clip_wire)out<<"CLIP_ARRANGER "<<static_cast<int>(clip.smart_arranger_enabled)<<'\n';
    if(bass_source_wire){
        const auto* source=clip.midi&&clip.midi->bass_degree_source?&*clip.midi->bass_degree_source:nullptr;
        out<<"BASS_DEGREE_SOURCE "<<static_cast<int>(source!=nullptr);
        if(source){
            out<<' '<<source->size()<<'\n';
            for(const auto& n:*source)out<<std::quoted(n.id.value)<<' '<<n.start<<' '<<n.length<<' '<<n.pitch<<' '<<n.velocity<<' '<<n.channel<<'\n';
        }else out<<'\n';
    }
    if(art_wire&&clip.midi){
        if(multi)out<<"ART_LANES "<<clip.midi->articulation_lanes<<'\n';
        out<<"ART_EVENTS "<<clip.midi->articulations.size()<<'\n';
        for(const auto& e:clip.midi->articulations){
            if(multi)out<<e.lane<<' ';
            if(velocity_wire)out<<e.velocity<<' ';
            out<<e.start<<' '<<e.length<<' '<<std::quoted(e.row)<<'\n';
        }
    }
    if(riff_wire&&clip.midi){
        const auto& m=*clip.midi;
        out<<"RIFF_ADAPT "<<m.riff_adapt_enabled<<' '<<m.source_chords.size()<<'\n';
        const auto harmony=[&](const std::optional<ChordHarmony>& h){out<<' '<<(h?h->root:-1)<<' '<<(h?h->intervals:0)<<' '<<(h?h->bass.value_or(-1):-1);};
        for(const auto& marker:m.source_chords){
            out<<marker.start<<' '<<marker.end<<' '<<std::quoted(marker.symbol);
            harmony(marker.harmony);harmony(marker.next_harmony);
            out<<' '<<(marker.key?marker.key->root:-1)<<' '<<(marker.key?marker.key->intervals:0)<<'\n';
        }
        // IDs are not needed on wire: indexes point at the just-read note list.
        const auto flags=[&](const std::vector<MidiNote>& notes){
            out<<"RIFF_SERVICE "<<std::ranges::count_if(notes,&MidiNote::service)<<'\n';
            for(std::size_t i=0;i<notes.size();++i)if(notes[i].service)out<<i<<'\n';
            out<<"RIFF_LITERAL "<<std::ranges::count_if(notes,&MidiNote::riff_literal)<<'\n';
            for(std::size_t i=0;i<notes.size();++i)if(notes[i].riff_literal)out<<i<<'\n';
            out<<"RIFF_NOTE_HARMONY "<<std::ranges::count_if(notes,[](const auto& note){return note.riff_source.has_value();})<<'\n';
            for(std::size_t i=0;i<notes.size();++i)if(const auto& source=notes[i].riff_source){
                out<<i;harmony(source->chord);harmony(source->next);
                out<<' '<<(source->key?source->key->root:-1)<<' '<<(source->key?source->key->intervals:0)<<'\n';
            }
            if(tessitura_wire){
                out<<"RIFF_TESSITURA "<<std::ranges::count_if(notes,[](const auto& note){return note.riff_tessitura>=0;})<<'\n';
                for(std::size_t i=0;i<notes.size();++i)if(notes[i].riff_tessitura>=0)out<<i<<' '<<notes[i].riff_tessitura<<'\n';
            }
            if(relative_tessitura_wire){
                const auto active=[](const MidiNote& note){return note.tessitura_percent!=0||note.tessitura_chord_steps||note.tessitura_original_pitch>=0||note.tessitura_group!=0||note.tessitura_rank_percent!=0;};
                out<<"RELATIVE_TESSITURA "<<std::ranges::count_if(notes,active)<<'\n';
                for(std::size_t i=0;i<notes.size();++i)if(active(notes[i]))out<<i<<' '<<notes[i].tessitura_percent<<' '<<static_cast<int>(notes[i].tessitura_chord_steps)<<' '<<notes[i].tessitura_original_pitch<<' '<<notes[i].tessitura_group<<' '<<notes[i].tessitura_rank_percent<<'\n';
            }
        };
        flags(m.notes);
        if(m.bass_degree_source)flags(*m.bass_degree_source);
    }
    if(source_tempo_wire&&clip.midi)out<<"SOURCE_TEMPO "<<clip.midi->source_bpm<<' '<<clip.midi->source_timing_preserved<<'\n';
}
Clip read_clip(std::istream& in,unsigned input_version){
    Clip clip;
    clip.id = {quoted(in)};
    clip.track = {quoted(in)};
    clip.name = quoted(in);
    in >> clip.start >> clip.length >> clip.source_offset;
    check_stream(in);
    clip.source = quoted(in);
    if(input_version>=12){tag(in,"MIDI");int present{};in>>present;check_stream(in);if(present!=0&&present!=1)throw std::invalid_argument("invalid MIDI clip flag");if(present){clip.midi.emplace();auto& m=*clip.midi;in>>m.start>>m.length>>m.source_offset;check_stream(in);const auto notes=count(in);if(notes>max_project_midi_notes)throw std::invalid_argument("too many MIDI notes (32768 maximum)");for(std::size_t j=0;j<notes;++j){MidiNote note;note.id={quoted(in)};in>>note.start>>note.length>>note.pitch>>note.velocity>>note.channel;check_stream(in);m.notes.push_back(std::move(note));}}}
    if(input_version>=13){tag(in,"MIDIEVENTS");const auto events=count(in);if(events>8192||(!clip.midi&&events))throw std::invalid_argument("invalid MIDI event count");for(std::size_t j=0;j<events;++j){MidiChannelEvent e;e.id={quoted(in)};in>>e.start>>e.kind>>e.channel>>e.data1>>e.data2;if(input_version>=58)in>>e.bend;if(input_version>=76)in>>e.control_x;check_stream(in);clip.midi->events.push_back(std::move(e));}}
    if(input_version>=22){tag(in,"CLIPCOLOR");int present{};std::uint32_t color{};in>>present>>color;check_stream(in);if((present!=0&&present!=1)||color>0xFFFFFF||(!present&&color))throw std::invalid_argument("invalid clip color");if(present)clip.color=color;}
    if(input_version>=26){tag(in,"AUDIOFADE");in>>clip.fade_in>>clip.fade_out;check_stream(in);}
    if(input_version>=39){tag(in,"CLIPMUTE");int value{};in>>value;check_stream(in);if(value!=0&&value!=1)throw std::invalid_argument("invalid clip mute flag");clip.muted=value!=0;}
    if(input_version>=40){tag(in,"FADECURVES");in>>clip.fade_curves.in>>clip.fade_curves.out;check_stream(in);}
    if(input_version>=44){
        tag(in,"MR_PITCH");int present{};in>>present;check_stream(in);
        if(present!=0&&present!=1)throw std::invalid_argument("Invalid MR Pitch presence");
        if(present){
            PitchInstance p;auto& k=p.analysis;
            k.source_sha256=quoted(in);k.recipe=quoted(in);int bypass{};
            in>>k.sample_rate>>k.source_frames>>bypass;check_stream(in);
            if(bypass!=0&&bypass!=1)throw std::invalid_argument("Invalid MR Pitch bypass");
            p.bypass=bypass!=0;const auto n=count(in);
            if(n>max_pitch_notes_per_clip)throw std::invalid_argument("Too many MR Pitch edits");
            for(std::size_t i=0;i<n;++i){
                PitchNoteEdit edit;
                in>>edit.begin>>edit.end>>edit.original_pitch>>edit.semitones;
                if(input_version>=47)in>>edit.drift_correction>>edit.center_offset;
                if(input_version>=49){double strength{};in>>strength;if(strength!=-1.0)edit.center_strength=strength;}
                if(input_version>=50)in>>edit.contour.modulation>>edit.contour.left_slope>>edit.contour.right_slope;
                if(input_version>=51){
                    const auto points=count(in);
                    if(points>max_pitch_curve_points)throw std::invalid_argument("Too many MR Pitch curve points");
                    edit.drawn_curve.resize(points);
                    for(auto& point:edit.drawn_curve)in>>point.sample>>point.semitones;
                }
                check_stream(in);
                if(input_version==47&&std::abs(edit.center_offset)>0.5)
                    throw std::invalid_argument("Invalid chromatic pitch offset in snapshot");
                p.edits.push_back(std::move(edit));
            }
            if(input_version>=52){
                tag(in,"MR_PITCH_SEGMENTS");const auto segments=count(in);
                if(segments>max_pitch_notes_per_clip)throw std::invalid_argument("Too many MR Pitch segments");
                p.segments.resize(segments);
                for(auto& segment:p.segments)in>>segment.begin>>segment.end>>segment.midi_pitch;
                check_stream(in);
            }
            if(input_version>=53){
                tag(in,"MR_PITCH_SEGMENT_SHIFTS");const auto shifts=count(in);
                if(shifts>max_pitch_notes_per_clip)throw std::invalid_argument("Too many MR Pitch segment shifts");
                p.segment_shifts.resize(shifts);
                for(auto& span:p.segment_shifts)in>>span.begin>>span.end>>span.semitones;
                check_stream(in);
            }
            if(input_version>=54){
                tag(in,"MR_PITCH_SEGMENT_OVERRIDES");const auto overrides=count(in);
                if(overrides>max_pitch_notes_per_clip)throw std::invalid_argument("Too many MR Pitch segment corrections");
                p.segment_overrides.resize(overrides);
                for(auto& entry:p.segment_overrides){
                    unsigned parameter{};
                    in>>entry.begin>>entry.end>>entry.domain_begin>>entry.domain_end>>parameter>>entry.value>>entry.reference;
                    const auto last=input_version>=56?PitchSegmentParameter::transition:PitchSegmentParameter::draw;
                    if(parameter>static_cast<unsigned>(last))
                        throw std::invalid_argument("Invalid MR Pitch segment parameter");
                    entry.parameter=static_cast<PitchSegmentParameter>(parameter);
                    const auto points=count(in);
                    if(points>max_pitch_curve_points)throw std::invalid_argument("Too many MR Pitch curve points");
                    entry.curve.resize(points);
                    for(auto& point:entry.curve)in>>point.sample>>point.semitones;
                    check_stream(in);
                }
            }
            if(input_version>=79){
                tag(in,"MR_PITCH_TONE");
                const auto entries=count(in);
                if(entries>max_pitch_notes_per_clip)throw std::invalid_argument("Too many MR Pitch tone edits");
                p.tone.resize(entries);
                for(auto& edit:p.tone){
                    in>>edit.range.begin>>edit.range.end>>edit.formant>>edit.level_db>>edit.balance>>edit.breath;
                    check_stream(in);
                }
            }
            if(input_version>=55){
                tag(in,"MR_PITCH_TIMING");
                const auto anchors=count(in);
                if(anchors>max_pitch_timing_anchors)throw std::invalid_argument("Too many MR Pitch timing anchors");
                p.timing.resize(anchors);
                for(auto& anchor:p.timing)in>>anchor.source>>anchor.output;
                check_stream(in);
                if(!valid_pitch_timing(p.timing,p.analysis.source_frames))
                    throw std::invalid_argument("Invalid MR Pitch timing anchors");
            }
            clip.pitch=std::move(p);
        }
    }
    if(input_version>=59){tag(in,"CLIP_ARRANGER");int value{};in>>value;check_stream(in);if(value!=0&&value!=1)throw std::invalid_argument("invalid clip arranger flag");clip.smart_arranger_enabled=value!=0;}
    if(input_version>=62){
        tag(in,"BASS_DEGREE_SOURCE");int present{};in>>present;check_stream(in);
        if((present!=0&&present!=1)||(present&&(!clip.midi||clip.smart_arranger_enabled)))
            throw std::invalid_argument("invalid Bass degree source flag");
        if(present){
            const auto notes=count(in);
            if(notes>max_project_midi_notes)throw std::invalid_argument("too many Bass degree notes");
            auto& source=clip.midi->bass_degree_source.emplace();
            source.reserve(notes);
            for(std::size_t j=0;j<notes;++j){
                MidiNote n;n.id={quoted(in)};in>>n.start>>n.length>>n.pitch>>n.velocity>>n.channel;
                check_stream(in);source.push_back(std::move(n));
            }
        }
    }
    if(input_version>=63&&clip.midi){
        if(input_version>=64){tag(in,"ART_LANES");in>>clip.midi->articulation_lanes;check_stream(in);}
        tag(in,"ART_EVENTS");
        auto n=count(in);
        if(n>8192)throw std::invalid_argument("too many articulation events");
        while(n--){
            auto& e=clip.midi->articulations.emplace_back();
            if(input_version>=64)in>>e.lane;
            if(input_version>=65)in>>e.velocity;
            in>>e.start>>e.length;e.row=quoted(in);
        }
    }

    if(input_version>=70&&clip.midi){
        auto& m=*clip.midi;tag(in,"RIFF_ADAPT");int enabled{};in>>enabled;check_stream(in);
        const auto markers=count(in);if((enabled!=0&&enabled!=1)||markers>max_riff_source_chords)throw std::invalid_argument("invalid riff adaptation state");
        m.riff_adapt_enabled=enabled!=0;
        const auto harmony=[&]()->std::optional<ChordHarmony>{
            int root{},bass{};std::uint32_t intervals{};in>>root>>intervals>>bass;check_stream(in);
            if(root==-1&&intervals==0&&bass==-1)return {};
            ChordHarmony result{root,intervals,bass==-1?std::nullopt:std::optional<int>{bass}};
            if(!result.valid())throw std::invalid_argument("invalid source chord harmony");
            return result;
        };
        for(std::size_t i=0;i<markers;++i){
            SourceChordMarker marker;in>>marker.start>>marker.end;marker.symbol=quoted(in);
            marker.harmony=harmony();marker.next_harmony=harmony();
            int root{};std::uint16_t intervals{};in>>root>>intervals;check_stream(in);
            if(root!=-1||intervals)marker.key=SmartVoicingKey{root,intervals};
            m.source_chords.push_back(std::move(marker));
        }
        const auto flags=[&](std::vector<MidiNote>& notes, std::string_view section_name,bool MidiNote::*member){
            tag(in,section_name);const auto n=count(in);if(n>notes.size())throw std::invalid_argument("invalid riff note flag count");
            for(std::size_t i=0;i<n;++i){const auto index=count(in);if(index>=notes.size()||notes[index].*member)throw std::invalid_argument("invalid riff note flag index");notes[index].*member=true;}
        };
        const auto read_flags=[&](std::vector<MidiNote>& notes){
            flags(notes,"RIFF_SERVICE",&MidiNote::service);
            flags(notes,"RIFF_LITERAL",&MidiNote::riff_literal);
            tag(in,"RIFF_NOTE_HARMONY");const auto n=count(in);
            if(n>notes.size())throw std::invalid_argument("invalid riff note harmony count");
            for(std::size_t i=0;i<n;++i){
                const auto index=count(in);if(index>=notes.size()||notes[index].riff_source)throw std::invalid_argument("invalid riff note harmony index");
                auto chord=harmony(),next=harmony();
                if(!chord)throw std::invalid_argument("missing captured source chord");
                int root{};std::uint16_t intervals{};in>>root>>intervals;check_stream(in);
                std::optional<SmartVoicingKey> key;
                if(root!=-1||intervals)key=SmartVoicingKey{root,intervals};
                notes[index].riff_source=RiffNoteHarmony{*chord,key,next};
            }
            if(input_version>=71){
                tag(in,"RIFF_TESSITURA");const auto total=count(in);if(total>notes.size())throw std::invalid_argument("invalid riff tessitura count");
                for(std::size_t i=0;i<total;++i){const auto index=count(in);int anchor{};in>>anchor;check_stream(in);if(index>=notes.size()||notes[index].riff_tessitura>=0||anchor<0||anchor>127)throw std::invalid_argument("invalid riff tessitura");notes[index].riff_tessitura=anchor;}
            }
            if(input_version>=72){
                tag(in,"RELATIVE_TESSITURA");const auto total=count(in);if(total>notes.size())throw std::invalid_argument("invalid relative tessitura count");
                std::vector<bool> seen(notes.size());
                for(std::size_t i=0;i<total;++i){
                    const auto index=count(in);int percent{},steps{},original{},group{},rank{};in>>percent>>steps>>original>>group>>rank;check_stream(in);
                    if(index>=notes.size()||seen[index]||percent< -100||percent>100||(steps!=0&&steps!=1)||original< -1||original>127||group<0||rank<0||rank>100)throw std::invalid_argument("invalid relative tessitura");
                    auto& note=notes[index];seen[index]=true;note.tessitura_percent=percent;note.tessitura_chord_steps=steps!=0;note.tessitura_original_pitch=original;note.tessitura_group=group;note.tessitura_rank_percent=rank;
                }
            }
        };
        read_flags(m.notes);
        if(m.bass_degree_source)read_flags(*m.bass_degree_source);
    }
    if(input_version>=73&&clip.midi){
        tag(in,"SOURCE_TEMPO");int preserved{};in>>clip.midi->source_bpm>>preserved;check_stream(in);
        if(preserved!=0&&preserved!=1)throw std::invalid_argument("invalid source tempo mode");
        clip.midi->source_timing_preserved=preserved!=0;
    }
    return clip;
}
}
void ArticulationMap::validate() const {
    if(name.empty()||name.size()>512||lead_ms<0||lead_ms>500||pulse_ms<1||pulse_ms>2000||rows.empty()||rows.size()>512)
        throw std::invalid_argument("Invalid articulation map or timing");
    std::map<std::string,bool> ids;
    for(const auto& r:rows)
        if(r.id.empty()||r.id.size()>128||!ids.emplace(r.id,true).second||r.name.empty()||r.name.size()>512||
           r.rgb>0xffffff||r.pitch<0||r.pitch>127||r.velocity<1||r.velocity>127||r.channel< -1||r.channel>15)
            throw std::invalid_argument("Invalid or duplicate articulation");
    if(!default_id.empty()&&!ids.contains(default_id))throw std::invalid_argument("Unknown default articulation");
}
std::string serialize_articulations(const ArticulationMap& map){
    map.validate();
    std::ostringstream out;
    out<<"MR_ARTICULATIONS 1 "<<std::quoted(map.name)<<' '<<std::quoted(map.default_id)<<' '
       <<map.lead_ms<<' '<<map.pulse_ms<<' '<<map.rows.size()<<'\n';
    for(const auto& r:map.rows)
        out<<"NOTE "<<std::quoted(r.id)<<' '<<std::quoted(r.name)<<' '<<r.rgb<<' '<<r.pitch<<' '
           <<r.velocity<<' '<<r.channel<<' '<<r.momentary<<'\n';
    return out.str();
}
ArticulationMap read_articulations(std::string_view bytes){
    std::istringstream in{std::string(bytes)};
    tag(in,"MR_ARTICULATIONS");tag(in,"1");
    ArticulationMap map;
    map.name=quoted(in);map.default_id=quoted(in);
    in>>map.lead_ms>>map.pulse_ms;
    auto size=count(in);
    if(size>512)throw std::invalid_argument("Too many articulations");
    while(size--){
        tag(in,"NOTE");
        auto& r=map.rows.emplace_back();
        r.id=quoted(in);r.name=quoted(in);
        in>>r.rgb>>r.pitch>>r.velocity>>r.channel>>r.momentary;
        check_stream(in);
    }
    in>>std::ws;
    if(!in.eof())throw std::invalid_argument("Unexpected articulation data");
    map.validate();
    return map;
}
std::string serialize(const Project& p) {
    p.validate();
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    // Preserve the previous wire version for projects without Drum Maps.
    const auto drum_maps = std::count_if(p.tracks.begin(), p.tracks.end(), [](const auto& t) { return t.drum_map.has_value(); });
    const auto drum_views = std::count_if(p.tracks.begin(), p.tracks.end(), [](const auto& t) { return t.midi_drum_mode; });
    const auto note_color_views = std::count_if(p.tracks.begin(), p.tracks.end(), [](const auto& t) { return t.midi_note_color_mode != MidiNoteColorMode::velocity; });
    const bool clip_mute = std::any_of(p.clips.begin(),p.clips.end(),[](const auto& clip){return clip.muted;});
    const auto has_curve=[](const auto& item){return item.fade_curves!=FadeCurves{};};
    const bool fade_curves=std::any_of(p.clips.begin(),p.clips.end(),has_curve)||
        std::any_of(p.separation_results.begin(),p.separation_results.end(),has_curve);
    const bool has_freeze=!p.instrument_freezes.empty();
    // Records written before 42 stored the instrument only and had no mode field.
    const bool audio_freeze=std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[](const auto& f){return !f.originals.front().midi;});
    const bool freeze_chain=audio_freeze||std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[](const auto& f){return f.mode==FreezeMode::with_inserts;});
    const auto has_pitch=[](const Clip& c){return c.pitch.has_value();};
    // Retain the previous wire format unless a slot needs the third state.
    const auto full=[](const auto& slots){return std::any_of(slots.begin(),slots.end(),[](const auto& fx){return fx.full_bypass;});};
    const auto full_chain=[&](const auto& row){return full(row.inserts);};
    const auto any_pitch_edit=[&](auto predicate){
        const auto matches=[&](const Clip& clip){
            return clip.pitch&&std::any_of(clip.pitch->edits.begin(),clip.pitch->edits.end(),predicate);
        };
        return std::any_of(p.clips.begin(),p.clips.end(),matches)||
            std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){
                return std::any_of(f.originals.begin(),f.originals.end(),matches);
            });
    };
    // Schema 47 readers accept center offsets up to half a semitone.
    const auto has_segments=[](const Clip& c){return c.pitch&&!c.pitch->segments.empty();};
    const auto has_shifts=[](const Clip& c){return c.pitch&&!c.pitch->segment_shifts.empty();};
    const auto has_overrides=[](const Clip& c){return c.pitch&&!c.pitch->segment_overrides.empty();};
    const auto has_timing=[](const Clip& c){return c.pitch&&!c.pitch->timing.empty();};
    const auto has_transition=[](const Clip& c){
        return c.pitch&&std::any_of(c.pitch->segment_overrides.begin(),c.pitch->segment_overrides.end(),
            [](const auto& edit){return edit.parameter==PitchSegmentParameter::transition;});
    };
    const auto arranger_parts = std::count_if(p.tracks.begin(), p.tracks.end(),
        [](const Track& track) { return track.arranger_part.has_value(); });
    const auto curved=[](const Clip& c){
        return c.midi&&std::any_of(c.midi->events.begin(),c.midi->events.end(),[](const auto& e){return e.bend!=0;});
    };
    const bool curve_wire=std::any_of(p.clips.begin(),p.clips.end(),curved)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& freeze){
            return std::any_of(freeze.originals.begin(),freeze.originals.end(),curved);
        });
    const auto has_bass_source=[](const Clip& c){return c.midi&&c.midi->bass_degree_source.has_value();};
    const auto has_switches=[](const Clip& c){return c.midi&&!c.midi->articulations.empty();};
    const auto layered=[](const Clip& c){return c.midi&&c.midi->articulation_lanes!=1;};
    const auto custom_velocity=[](const Clip& c){
        return c.midi&&std::ranges::any_of(c.midi->articulations,[](const auto& e){return e.velocity!=0;});
    };
    const auto wide=[](const Clip& c){return c.midi&&c.midi->articulation_lanes>8;};
    const auto has_riff=[](const Clip& c){
        const auto flag=[](const MidiNote& note){return note.service||note.riff_literal||note.riff_source.has_value();};
        return c.midi&&(c.midi->riff_adapt_enabled||!c.midi->source_chords.empty()||std::ranges::any_of(c.midi->notes,flag)||
            (c.midi->bass_degree_source&&std::ranges::any_of(*c.midi->bass_degree_source,flag)));
    };
    const auto has_tessitura=[](const Clip& c){const auto set=[](const MidiNote& n){return n.riff_tessitura>=0;};return c.midi&&(std::ranges::any_of(c.midi->notes,set)||(c.midi->bass_degree_source&&std::ranges::any_of(*c.midi->bass_degree_source,set)));};
    const auto has_relative_tessitura=[](const Clip& c){const auto set=[](const MidiNote& n){return n.tessitura_percent!=0||n.tessitura_chord_steps||n.tessitura_original_pitch>=0||n.tessitura_group!=0||n.tessitura_rank_percent!=0;};return c.midi&&(std::ranges::any_of(c.midi->notes,set)||(c.midi->bass_degree_source&&std::ranges::any_of(*c.midi->bass_degree_source,set)));};
    const auto has_source_tempo=[](const Clip& c){return c.midi&&c.midi->source_bpm>0;};
    const auto shaped=[](const Clip& c){return c.midi&&std::ranges::any_of(c.midi->events,[](const auto& e){return e.control_x!=0;});};
    const auto has_clip_automation=[](const Clip& c){return !c.automation.empty();};
    const auto has_tone=[](const Clip& c){return c.pitch&&!c.pitch->tone.empty();};
    const bool tone_wire=std::ranges::any_of(p.clips,has_tone)||
        std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_tone);});
    const bool clip_automation_wire=tone_wire||std::ranges::any_of(p.clips,has_clip_automation)||
        std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_clip_automation);});
    const bool binding_wire=clip_automation_wire||std::ranges::any_of(p.tracks,[](const auto& t){
        return std::ranges::any_of(t.automation,[](const auto& lane){return !lane.target.instance.value.empty();});
    });
    const bool bezier_wire=binding_wire||std::ranges::any_of(p.clips,shaped)||
        std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,shaped);})||
        std::ranges::any_of(p.tracks,[](const auto& t){return std::ranges::any_of(t.automation,[](const auto& l){
            return std::ranges::any_of(l.points,[](const auto& point){return point.control_x!=0;});});});
    const bool automation_wire=bezier_wire||std::ranges::any_of(p.tracks,[](const auto& t){return t.automation_expanded||!t.automation.empty();});
    const bool automation_curve_wire=bezier_wire||std::ranges::any_of(p.tracks,[](const auto& t){return std::ranges::any_of(t.automation,[](const auto& l){return !l.visible||l.height!=TrackAutomationLane::default_height||std::ranges::any_of(l.points,[](const auto& point){return point.bend!=0;});});});
    const bool source_tempo_wire=automation_wire||std::ranges::any_of(p.clips,has_source_tempo)||
        std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_source_tempo);});
    const bool relative_tessitura_wire=source_tempo_wire||std::ranges::any_of(p.clips,has_relative_tessitura)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_relative_tessitura);});
    const bool tessitura_wire=relative_tessitura_wire||std::ranges::any_of(p.clips,has_tessitura)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_tessitura);});
    const bool riff_wire=tessitura_wire||std::ranges::any_of(p.clips,has_riff)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_riff);});
    const bool key_wire=riff_wire||p.keys.size()>1||p.keys.front().key.has_value();
    const bool lane_wire=key_wire||std::ranges::any_of(p.tracks,[](const Track& t){return !t.articulation_lane_names.empty();})||
        std::ranges::any_of(p.clips,wide)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){
            return std::ranges::any_of(f.originals,wide);
        });
    const bool root_wire=lane_wire||std::ranges::any_of(p.smart_arrangers,&SmartArranger::bass_root_chromatic);
    const bool velocity_wire=root_wire||std::ranges::any_of(p.clips,custom_velocity)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){
        return std::ranges::any_of(f.originals,custom_velocity);
    });
    const bool multi=velocity_wire||std::ranges::any_of(p.clips,layered)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){
        return std::ranges::any_of(f.originals,layered);
    });
    const bool art_wire=multi||std::ranges::any_of(p.tracks,[](const Track& t){return t.articulations.has_value();})||
        std::ranges::any_of(p.clips,has_switches)||std::ranges::any_of(p.instrument_freezes,[&](const auto& f){
            return std::ranges::any_of(f.originals,has_switches);
        });
    const bool bass_source_wire=art_wire||std::ranges::any_of(p.clips,has_bass_source)||
        std::ranges::any_of(p.instrument_freezes,[&](const auto& f){return std::ranges::any_of(f.originals,has_bass_source);});
    const bool bass_options_wire = bass_source_wire || std::ranges::any_of(p.smart_arrangers, [](const SmartArranger& a){return !a.bass_chromatic||a.bass_tessitura!=-1;});
    const bool bass_range_wire = bass_options_wire || std::ranges::any_of(p.smart_arrangers, [](const SmartArranger& a){return a.bass_strings!=0;});
    const bool arranger_clip_wire = bass_range_wire || std::any_of(p.clips.begin(),p.clips.end(),[](const Clip& clip){return !clip.smart_arranger_enabled;}) ||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[](const auto& freeze){return std::any_of(freeze.originals.begin(),freeze.originals.end(),[](const Clip& clip){return !clip.smart_arranger_enabled;});});
    const bool arranger_wire = arranger_clip_wire || curve_wire || !p.smart_arrangers.empty() || arranger_parts != 0;
    const bool transition_wire=arranger_wire||std::any_of(p.clips.begin(),p.clips.end(),has_transition)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){
            return std::any_of(f.originals.begin(),f.originals.end(),has_transition);
        });
    const bool timing_wire=transition_wire||std::any_of(p.clips.begin(),p.clips.end(),has_timing)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){
            return std::any_of(f.originals.begin(),f.originals.end(),has_timing);
        });
    const bool override_wire=timing_wire||std::any_of(p.clips.begin(),p.clips.end(),has_overrides)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){
            return std::any_of(f.originals.begin(),f.originals.end(),has_overrides);
        });
    const bool shift_wire=override_wire||std::any_of(p.clips.begin(),p.clips.end(),has_shifts)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){
            return std::any_of(f.originals.begin(),f.originals.end(),has_shifts);
        });
    const bool segment_wire=shift_wire||std::any_of(p.clips.begin(),p.clips.end(),has_segments)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){
            return std::any_of(f.originals.begin(),f.originals.end(),has_segments);
        });
    const bool drawn_wire=segment_wire||any_pitch_edit([](const PitchNoteEdit& edit){return !edit.drawn_curve.empty();});
    const bool contour_wire=drawn_wire||any_pitch_edit([](const PitchNoteEdit& edit){return edit.contour!=PitchContour{};});
    const bool strength_wire=contour_wire||any_pitch_edit([](const PitchNoteEdit& edit){return edit.center_strength.has_value();});
    const bool guided_wire=any_pitch_edit([](const PitchNoteEdit& edit){return std::abs(edit.center_offset)>0.5;});
    const bool drift_wire=strength_wire||guided_wire||any_pitch_edit([](const PitchNoteEdit& edit){
        return edit.drift_correction!=0.0||edit.center_offset!=0.0;
    });
    const bool harmony_wire = drift_wire || std::any_of(p.chords.begin(), p.chords.end(),
        [](const Chord& chord) { return chord.harmony.has_value(); });
    const bool full_wire=harmony_wire||full(p.master_inserts)||std::any_of(p.tracks.begin(),p.tracks.end(),full_chain)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),full_chain);
    const bool pitch_wire=full_wire||std::any_of(p.clips.begin(),p.clips.end(),has_pitch)||
        std::any_of(p.instrument_freezes.begin(),p.instrument_freezes.end(),[&](const auto& f){return std::any_of(f.originals.begin(),f.originals.end(),has_pitch);});
    const bool wire40=fade_curves||has_freeze||pitch_wire;
    out << "MRS_CORE_SNAPSHOT " << (tone_wire ? 79 : clip_automation_wire ? 78 : binding_wire ? 77 : bezier_wire ? 76 : automation_curve_wire ? 75 : automation_wire ? 74 : source_tempo_wire ? 73 : relative_tessitura_wire ? 72 : tessitura_wire ? 71 : riff_wire ? 70 : key_wire ? 69 : lane_wire ? 67 : root_wire ? 66 : velocity_wire ? 65 : multi ? 64 : art_wire ? 63 : bass_source_wire ? 62 : bass_options_wire ? 61 : bass_range_wire ? 60 : arranger_clip_wire ? 59 : curve_wire ? 58 : arranger_wire ? 57 : transition_wire ? 56 : timing_wire ? 55 : override_wire ? 54 : shift_wire ? 53 : segment_wire ? 52 : drawn_wire ? 51 : contour_wire ? 50 : strength_wire ? 49 : guided_wire ? 48 : drift_wire ? 47 : harmony_wire ? 46 : full_wire ? 45 : pitch_wire ? 44 : has_freeze ? (audio_freeze ? 43 : freeze_chain ? 42 : 41) : fade_curves ? 40 : clip_mute ? 39 : note_color_views ? 38 : drum_views ? 37 : drum_maps ? 36 : !p.transcription_results.empty()?35:p.separation_results.empty()?32:std::all_of(p.separation_results.begin(),p.separation_results.end(),legacy_separation)?33:34) << '\n';
    out << "PROJECT " << std::quoted(p.id.value) << ' ' << std::quoted(p.title) << ' '
        << std::quoted(p.artist) << ' ' << p.sample_rate << '\n';
    section(out, "TEMPOS", p.time.tempos);
    for (const auto& point : p.time.tempos) out << point.tick << ' ' << point.bpm << '\n';
    section(out, "METERS", p.time.meters);
    for (const auto& point : p.time.meters)
        out << point.bar << ' ' << point.numerator << ' ' << point.denominator << '\n';
    section(out, "FOLDERS", p.folders);
    for (const auto& folder : p.folders)
        out << std::quoted(folder.id.value) << ' ' << std::quoted(folder.name) << ' '
            << std::quoted(folder.parent ? folder.parent->value : "") << '\n';
    section(out, "TRACKS", p.tracks);
    for (const auto& track : p.tracks) {
        out << std::quoted(track.id.value) << ' ' << std::quoted(track.name) << ' '
            << static_cast<int>(track.kind) << ' ' << std::quoted(track.folder ? track.folder->value : "") << '\n';
        out << track.mix.gain << ' ' << track.mix.pan << ' ' << track.mix.mute << ' ' << track.mix.solo << '\n';
        out << std::quoted(track.output ? track.output->value : "") << '\n';
        out << track.input << ' ' << track.sends.size() << '\n';
        for (const auto& send : track.sends) out << std::quoted(send.bus.value) << ' ' << send.gain << ' ' << send.pre_fader << ' ' << send.bypass << '\n';
        out << track.input_stereo << ' ' << track.input_monitor << '\n';
        out << track.hardware_outputs.size(); for (const auto channel : track.hardware_outputs) out << ' ' << channel; out << '\n';
        write_inserts(out,track.inserts);
        out << std::quoted(track.midi_input) << ' ' << track.midi_channel << ' ' << track.midi_monitor << '\n';
        out << "MIDIOUT " << std::quoted(track.midi_output) << ' ' << track.midi_output_channel << '\n';
        out << "FX_ROLE " << track.fx_channel << '\n';
        out << "STRETCH_MODE " << static_cast<int>(track.stretch_backend) << '\n';
        out << "TRACKCOLOR " << (track.color?1:0) << ' ' << track.color.value_or(0) << '\n';
    }
    section(out, "CLIPS", p.clips);
    for(const auto& clip:p.clips)write_clip(out,clip,clip_mute||wire40,wire40,pitch_wire,drift_wire,strength_wire,contour_wire,drawn_wire,segment_wire,shift_wire,override_wire,timing_wire,curve_wire||arranger_clip_wire,arranger_clip_wire,bass_source_wire,art_wire,multi,velocity_wire,riff_wire,tessitura_wire,relative_tessitura_wire,source_tempo_wire,bezier_wire,tone_wire);
    section(out, "MARKERS", p.markers);
    for (const auto& marker : p.markers)
        out << std::quoted(marker.id.value) << ' ' << std::quoted(marker.name) << ' '
            << marker.tick << ' ' << static_cast<int>(marker.kind) << ' ' << (marker.color?1:0) << ' ' << marker.color.value_or(0) << '\n';
    section(out, "CHORDS", p.chords);
    for (const auto& chord : p.chords) {
        out << std::quoted(chord.id.value) << ' ' << std::quoted(chord.symbol) << ' '
            << chord.start << ' ' << chord.end << ' ' << (chord.color?1:0) << ' ' << chord.color.value_or(0);
        if (harmony_wire) {
            const auto harmony = chord.harmony.value_or(ChordHarmony{-1, 0, {}});
            out << ' ' << harmony.root << ' ' << harmony.intervals << ' ' << harmony.bass.value_or(-1);
        }
        out << '\n';
    }
    section(out, "SECTIONS", p.sections);
    for (const auto& part : p.sections)
        out << std::quoted(part.id.value) << ' ' << std::quoted(part.name) << ' '
            << part.start << ' ' << part.end << ' ' << part.color << '\n';
    out << "MASTER " << p.master_gain << '\n' << "HARDWARE " << p.master_outputs.size();
    for (const auto channel : p.master_outputs) out << ' ' << channel;
    out << '\n'; write_inserts(out,p.master_inserts);
    if(!p.ara_bindings.empty())out<<"ARA_BINDINGS "<<p.ara_bindings.size()<<'\n';
    for(const auto& b:p.ara_bindings){
        for(const auto* s:{&b.source,&b.persistent_id,&b.module,&b.class_id,&b.name,&b.factory_id,&b.version,&b.archive_id})out<<std::quoted(*s)<<' ';
        out<<std::quoted(b.document_id)<<' '<<b.bypass<<' '<<b.checksum<<' '<<b.source_checksum<<' ';
        for(const auto* blob:{&b.archive,&b.component_state,&b.controller_state}){std::string hex;hex.reserve(blob->size()*2);for(auto byte:*blob){const auto v=std::to_integer<unsigned>(byte);hex+="0123456789abcdef"[v>>4];hex+="0123456789abcdef"[v&15];}out<<std::quoted(hex)<<' ';}out<<'\n';
    }
    std::size_t folder_states{};for(const auto& f:p.folders)if(f.bus||f.collapsed)++folder_states;
    if(folder_states){out<<"FOLDER_STATE "<<folder_states<<'\n';for(const auto& f:p.folders)if(f.bus||f.collapsed)out<<std::quoted(f.id.value)<<' '<<std::quoted(f.bus?f.bus->value:"")<<' '<<f.collapsed<<'\n';}
    const auto stretched=std::count_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.stretch.has_value();});
    if(stretched){out<<"STRETCH_CLIPS "<<stretched<<'\n';for(const auto& c:p.clips)if(c.stretch){const auto& s=*c.stretch;
        out<<std::quoted(c.id.value)<<' '<<std::quoted(stretch::serialize(s.parameters))<<' '<<s.source_frames<<' '<<s.window_begin<<' '<<s.window_end<<'\n';}}
    if(!p.separation_results.empty()){
        out<<"SEPARATION_RESULTS "<<p.separation_results.size()<<'\n';
        const auto file=[&](const SeparationFile& f){out<<std::quoted(f.role)<<' '<<std::quoted(f.source)<<' '<<std::quoted(f.sha256)<<' '<<f.bytes<<'\n';};
        for(const auto& r:p.separation_results){
            out<<std::quoted(r.id.value)<<' '<<std::quoted(r.source_clip.value)<<' '<<std::quoted(r.source)<<' '<<std::quoted(r.source_sha256)<<' '<<std::quoted(r.model)<<' '<<std::quoted(r.model_version)<<' '<<std::quoted(r.provenance)<<'\n';
            out<<r.source_offset<<' '<<r.source_frames<<' '<<r.start<<' '<<r.frames<<' '<<r.fade_in<<' '<<r.fade_out<<' '<<r.source_rate<<' '<<r.sample_rate<<' '<<r.stems.size()<<'\n';
            if(wire40)out<<"FADECURVES "<<r.fade_curves.in<<' '<<r.fade_curves.out<<'\n';
            file(r.manifest);for(const auto& f:r.stems)file(f);
        }
    }
    if(!p.transcription_results.empty()){
        out<<"TRANSCRIPTION_RESULTS "<<p.transcription_results.size()<<'\n';
        for(const auto& r:p.transcription_results){out<<std::quoted(r.id.value)<<' '<<std::quoted(r.source_clip.value)<<' '<<std::quoted(r.provenance)<<' '<<r.midi_clips.size();for(const auto& clip:r.midi_clips)out<<' '<<std::quoted(clip.value);out<<'\n';}
    }
    if (drum_maps) {
        out << "DRUM_MAPS " << drum_maps << '\n';
        for (const auto& track : p.tracks) if (track.drum_map) {
            const auto& binding = *track.drum_map;
            out << std::quoted(track.id.value) << ' ' << std::quoted(serialize_drum_map(binding.snapshot))
                << ' ' << binding.collapsed.size();
            for (const auto& id : binding.collapsed) out << ' ' << std::quoted(id.value);
            out << '\n';
        }
    }
    if (drum_views) {
        out << "MIDI_DRUM_VIEWS " << drum_views << '\n';
        for (const auto& track : p.tracks) if (track.midi_drum_mode)
            out << std::quoted(track.id.value) << '\n';
    }
    if (note_color_views) {
        out << "MIDI_NOTE_COLORS " << note_color_views << '\n';
        for (const auto& track : p.tracks) if (track.midi_note_color_mode != MidiNoteColorMode::velocity)
            out << std::quoted(track.id.value) << ' ' << static_cast<int>(track.midi_note_color_mode) << '\n';
    }
    if(has_freeze){
        section(out,"INSTRUMENT_FREEZES",p.instrument_freezes);
        for(const auto& f:p.instrument_freezes){
            out<<std::quoted(f.track.value)<<' '<<std::quoted(f.rendered_clip.value)<<' '<<f.start<<' '<<f.length;
            if(freeze_chain||pitch_wire)out<<' '<<static_cast<int>(f.mode);
            out<<'\n';
            write_inserts(out,f.inserts);
            section(out,f.originals.front().midi?"ORIGINAL_MIDI":"ORIGINAL_AUDIO",f.originals);
            for(const auto& clip:f.originals)write_clip(out,clip,true,true,pitch_wire,drift_wire,strength_wire,contour_wire,drawn_wire,segment_wire,shift_wire,override_wire,timing_wire,curve_wire||arranger_clip_wire,arranger_clip_wire,bass_source_wire,art_wire,multi,velocity_wire,riff_wire,tessitura_wire,relative_tessitura_wire,source_tempo_wire,bezier_wire,tone_wire);
        }
    }
    if (arranger_wire) {
        section(out, "SMART_ARRANGERS", p.smart_arrangers);
        for (const auto& arranger : p.smart_arrangers) {
            out << std::quoted(arranger.id.value) << ' ' << std::quoted(arranger.name) << ' '
                << std::quoted(arranger.owner.value) << ' ' << std::quoted(arranger.lead ? arranger.lead->value : "")
                << ' ' << arranger.enabled << ' ' << static_cast<int>(arranger.type)
                << ' ' << static_cast<int>(arranger.input) << ' ' << static_cast<int>(arranger.settings.type)
                << ' ' << static_cast<int>(arranger.settings.tension) << ' ' << static_cast<int>(arranger.distribution)
                << ' ' << arranger.settings.key.has_value();
            if (const auto& key = arranger.settings.key) out << ' ' << key->root << ' ' << key->intervals;
            if (bass_range_wire) out << ' ' << arranger.bass_strings;
            if (bass_options_wire) out << ' ' << static_cast<int>(arranger.bass_chromatic) << ' ' << arranger.bass_tessitura;
            if (root_wire) out << ' ' << static_cast<int>(arranger.bass_root_chromatic);
            out << '\n';
        }
        out << "ARRANGER_PARTS " << arranger_parts << '\n';
        for (const auto& track : p.tracks)
            if (const auto& source = track.arranger_part)
                out << std::quoted(track.id.value) << ' ' << std::quoted(source->arranger.value)
                    << ' ' << std::quoted(source->part) << '\n';
    }
    if(art_wire)for(const auto& track:p.tracks)if(track.articulations)
        out<<"ART_MAP "<<std::quoted(track.id.value)<<' '<<std::quoted(serialize_articulations(*track.articulations))<<'\n';
    for(const auto& track:p.tracks)if(!track.articulation_lane_names.empty()){
        out<<"ART_NAMES "<<std::quoted(track.id.value)<<' '<<track.articulation_lane_names.size();
        for(const auto& name:track.articulation_lane_names)out<<' '<<std::quoted(name);
        out<<'\n';
    }
    if(key_wire){
        section(out,"KEY_MAP",p.keys);
        for(const auto& point:p.keys)
            out<<point.bar<<' '<<(point.key?point.key->tonic:-1)<<' '<<(point.key?static_cast<int>(point.key->mode):0)<<'\n';
    }
    if(automation_wire){
        out<<"TRACK_AUTOMATION "<<std::ranges::count_if(p.tracks,[](const auto& t){return t.automation_expanded||!t.automation.empty();})<<'\n';
        for(const auto& track:p.tracks)if(track.automation_expanded||!track.automation.empty()){
            out<<std::quoted(track.id.value)<<' '<<int(track.automation_expanded)<<' '<<track.automation.size()<<'\n';
            for(const auto& lane:track.automation){
                out<<int(lane.target.kind)<<' '<<int(lane.read)<<' '<<lane.color<<' '<<lane.points.size();
                if(automation_curve_wire)out<<' '<<int(lane.visible)<<' '<<lane.height;
                if(binding_wire)out<<' '<<std::quoted(lane.target.instance.value)<<' '<<lane.target.parameter<<' '<<lane.steps;
                out<<'\n';
                for(const auto& point:lane.points){out<<point.tick<<' '<<std::setprecision(9)<<point.value;if(automation_curve_wire)out<<' '<<point.bend;if(bezier_wire)out<<' '<<std::setprecision(9)<<point.control_x;out<<'\n';}
            }
        }
    }
    if(clip_automation_wire){
        std::vector<const Clip*> clips;
        for(const auto& c:p.clips)if(has_clip_automation(c))clips.push_back(&c);
        for(const auto& f:p.instrument_freezes)
            for(const auto& c:f.originals)if(has_clip_automation(c))clips.push_back(&c);
        section(out,"CLIP_AUTOMATION",clips);
        for(const auto* clip:clips){
            out<<std::quoted(clip->id.value)<<' '<<clip->automation.size()<<'\n';
            for(const auto& lane:clip->automation){
                out<<std::quoted(lane.target.instance.value)<<' '<<lane.target.parameter<<' '
                   <<int(lane.read)<<' '<<lane.color<<' '<<int(lane.visible)<<' '<<lane.height<<' '
                   <<lane.steps<<' '<<lane.points.size()<<' '<<lane.clip_regions.size()<<'\n';
                const auto write_points=[&](const auto& points){
                    for(const auto& point:points)
                        out<<point.tick<<' '<<std::setprecision(9)<<point.value<<' '<<point.bend<<' '<<point.control_x<<'\n';
                };
                write_points(lane.points);
                for(const auto& region:lane.clip_regions){
                    out<<region.begin<<' '<<region.end<<' '<<int(region.read)<<' '<<region.points.size()<<'\n';
                    write_points(region.points);
                }
            }
        }
    }
    if(!p.video.empty()){
        const bool detached=std::any_of(p.video.begin(),p.video.end(),[](const auto& v){return v.camera_detached;});
        section(out,detached?"VIDEO_2":"VIDEO_1",p.video);
        for(const auto& v:p.video){
            out<<std::quoted(v.source)<<' '<<v.start<<' '<<v.offset<<' '<<v.length<<' '<<v.source_length<<' '<<std::setprecision(17)<<v.fps;
            if(detached)out<<' '<<int(v.camera_detached);
            out<<'\n';
        }
    }
    const auto controls=std::ranges::count_if(p.tracks,[](const auto& t){return t.control!=MidiControl{};});
    if(controls){
        out<<"MIDI_CONTROL_1 "<<controls<<'\n';
        for(const auto& t:p.tracks)if(t.control!=MidiControl{}){
            const auto& c=t.control;
            out<<std::quoted(t.id.value)<<' '<<std::quoted(c.port)<<' '<<c.channel<<' '<<c.effects.size();
            for(const auto& fx:c.effects)out<<' '<<std::quoted(fx.value);
            out<<' '<<c.bindings.size()<<'\n';
            for(const auto& b:c.bindings)
                out<<std::quoted(b.port)<<' '<<b.channel<<' '<<b.cc<<' '<<int(b.target.kind)<<' '
                   <<std::quoted(b.target.instance.value)<<' '<<b.target.parameter<<'\n';
        }
    }
    out << "END\n";
    auto result = out.str();
    if (result.size() > max_bytes) throw std::invalid_argument("snapshot byte limit exceeded");
    return result;
}
Project deserialize(std::string_view bytes) {
    if (bytes.size() > max_bytes) throw std::invalid_argument("snapshot byte limit exceeded");
    std::istringstream in{std::string(bytes)};
    in.imbue(std::locale::classic());
    Project p;
    tag(in, "MRS_CORE_SNAPSHOT");
    in >> p.version;
    check_stream(in);
    const auto input_version = p.version;
    if (input_version < 1 || input_version > schema_version)
        throw std::invalid_argument("unsupported snapshot version");
    p.version = schema_version; // migrate v1 with empty musical lanes

    tag(in, "PROJECT");
    p.id = {quoted(in)};
    p.title = quoted(in);
    p.artist = quoted(in);
    in >> p.sample_rate;
    check_stream(in);
    tag(in, "TEMPOS");
    auto n = count(in);
    p.time.tempos.clear();
    for (std::size_t i = 0; i < n; ++i) {
        TempoPoint point;
        in >> point.tick >> point.bpm;
        check_stream(in);
        p.time.tempos.push_back(point);
    }
    tag(in, "METERS");
    n = count(in);
    p.time.meters.clear();
    for (std::size_t i = 0; i < n; ++i) {
        MeterPoint point;
        in >> point.bar >> point.numerator >> point.denominator;
        check_stream(in);
        p.time.meters.push_back(point);
    }
    tag(in, "FOLDERS");
    n = count(in);
    for (std::size_t i = 0; i < n; ++i) {
        Folder folder;
        folder.id = {quoted(in)};
        folder.name = quoted(in);
        folder.parent = parent(in);
        p.folders.push_back(std::move(folder));
    }
    tag(in, "TRACKS");
    n = count(in);
    for (std::size_t i = 0; i < n; ++i) {
        Track track;
        track.id = {quoted(in)};
        track.name = quoted(in);
        int kind{};
        in >> kind;
        check_stream(in);
        if (kind < 0 || kind > (input_version >= 11 ? 3 : input_version >= 4 ? 2 : 1)) throw std::invalid_argument("invalid track enum");
        track.kind = static_cast<TrackKind>(kind);
        track.folder = parent(in);
        if (input_version >= 3) {
            int mute{}, solo{};
            in >> track.mix.gain >> track.mix.pan >> mute >> solo;
            check_stream(in);
            if ((mute != 0 && mute != 1) || (solo != 0 && solo != 1)) throw std::invalid_argument("invalid mixer flags");
            track.mix.mute = mute != 0; track.mix.solo = solo != 0;
        }
        if (input_version >= 4) track.output = parent(in);
        if (input_version >= 5) {
            in >> track.input; check_stream(in);
            const auto sends = count(in);
            if (sends > 8) throw std::invalid_argument("send limit exceeded");
            for (std::size_t j=0; j<sends; ++j) {
                Track::Send send; send.bus = {quoted(in)}; int pre{};
                in >> send.gain >> pre; check_stream(in);
                if (pre != 0 && pre != 1) throw std::invalid_argument("invalid send mode");
                send.pre_fader = pre != 0;
                if(input_version>=18){int bypass{};in>>bypass;check_stream(in);if(bypass!=0&&bypass!=1)throw std::invalid_argument("invalid send bypass");send.bypass=bypass!=0;}
                track.sends.push_back(std::move(send));
            }
        }
        if (input_version >= 7) {
            int stereo{}, monitor{}; in >> stereo >> monitor; check_stream(in);
            if ((stereo != 0 && stereo != 1) || (monitor != 0 && monitor != 1)) throw std::invalid_argument("invalid input flags");
            track.input_stereo = stereo != 0; track.input_monitor = monitor != 0;
        }
        if (input_version >= 6) {
            const auto outputs = count(in); if (outputs > 2) throw std::invalid_argument("hardware output count");
            for (std::size_t j=0; j<outputs; ++j) { int channel{}; in >> channel; check_stream(in); track.hardware_outputs.push_back(channel); }
        }
        if (input_version >= 8) track.inserts=read_inserts(in,input_version);
        if(input_version>=11){track.midi_input=quoted(in);int monitor{};in>>track.midi_channel>>monitor;check_stream(in);if(monitor!=0&&monitor!=1)throw std::invalid_argument("invalid MIDI monitor flag");track.midi_monitor=monitor!=0;}
        if(input_version>=14){tag(in,"MIDIOUT");track.midi_output=quoted(in);in>>track.midi_output_channel;check_stream(in);}
        if(input_version>=19){tag(in,"FX_ROLE");int fx{};in>>fx;check_stream(in);if(fx!=0&&fx!=1)throw std::invalid_argument("invalid FX role");track.fx_channel=fx!=0;if(track.fx_channel&&track.kind!=TrackKind::bus)throw std::invalid_argument("FX role requires bus");}
        if(input_version>=32){tag(in,"STRETCH_MODE");int mode{};in>>mode;check_stream(in);if(mode<0||mode>1)throw std::invalid_argument("Invalid stretch mode");track.stretch_backend=static_cast<stretch::Backend>(mode);}
        if(input_version>=27){tag(in,"TRACKCOLOR");int present{};std::uint32_t color{};in>>present>>color;check_stream(in);if((present!=0&&present!=1)||color>0xFFFFFF||(!present&&color))throw std::invalid_argument("invalid track color");if(present)track.color=color;}
        p.tracks.push_back(std::move(track));
    }
    tag(in, "CLIPS");
    n = count(in);
    for (std::size_t i = 0; i < n; ++i) {
        p.clips.push_back(read_clip(in,input_version));
    }
    tag(in, "MARKERS");
    n = count(in);
    for (std::size_t i = 0; i < n; ++i) {
        Marker marker;
        marker.id = {quoted(in)};
        marker.name = quoted(in);
        int kind{};
        in >> marker.tick >> kind;
        check_stream(in);
        if (kind < 0 || kind > 5) throw std::invalid_argument("invalid marker enum");
        marker.kind = static_cast<MarkerKind>(kind);
        if(input_version>=20){int present{};std::uint32_t color{};in>>present>>color;check_stream(in);
            if((present!=0&&present!=1)||color>0xFFFFFF||(!present&&color))throw std::invalid_argument("invalid marker color snapshot");
            if(present)marker.color=color;
        }
        p.markers.push_back(std::move(marker));
    }
    if (input_version >= 2) {
        tag(in, "CHORDS");
        n = count(in);
        for (std::size_t i = 0; i < n; ++i) {
            Chord chord;
            chord.id = {quoted(in)}; chord.symbol = quoted(in);
            in >> chord.start >> chord.end;
            check_stream(in);
            if(input_version>=21){int present{};std::uint32_t color{};in>>present>>color;check_stream(in);if((present!=0&&present!=1)||color>0xFFFFFF||(!present&&color))throw std::invalid_argument("invalid chord color snapshot");if(present)chord.color=color;}
            if (input_version >= 46) {
                ChordHarmony harmony;
                int bass{};
                in >> harmony.root >> harmony.intervals >> bass;
                check_stream(in);
                if (bass != -1) harmony.bass = bass;
                if (harmony.root != -1) {
                    if (!harmony.valid()) throw std::invalid_argument("invalid chord harmony snapshot");
                    chord.harmony = harmony;
                } else if (harmony.intervals || harmony.bass) {
                    throw std::invalid_argument("invalid empty chord harmony snapshot");
                }
            }
            p.chords.push_back(std::move(chord));
        }
        tag(in, "SECTIONS");
        n = count(in);
        for (std::size_t i = 0; i < n; ++i) {
            ArrangerSection part;
            part.id = {quoted(in)}; part.name = quoted(in);
            in >> part.start >> part.end >> part.color;
            check_stream(in);
            p.sections.push_back(std::move(part));
        }
    }
    if (input_version >= 3) { tag(in, "MASTER"); in >> p.master_gain; check_stream(in); }
    if (input_version >= 6) {
        tag(in,"HARDWARE"); const auto outputs = count(in); if (outputs > 2) throw std::invalid_argument("master output count");
        for (std::size_t j=0; j<outputs; ++j) { int channel{}; in >> channel; check_stream(in); p.master_outputs.push_back(channel); }
    }
    if (input_version >= 8) p.master_inserts=read_inserts(in,input_version);
    std::string ending;in>>ending;check_stream(in);
    if(input_version>=28&&ending=="ARA_BINDINGS"){const auto total=count(in);if(total>8)throw std::invalid_argument("Too many ARA bindings");
        for(std::size_t i=0;i<total;++i){AraBinding b;for(auto* s:{&b.source,&b.persistent_id,&b.module,&b.class_id,&b.name,&b.factory_id,&b.version,&b.archive_id})*s=quoted(in);
            if(input_version>=29)b.document_id=quoted(in);
            int bypass{};in>>bypass>>b.checksum>>b.source_checksum;check_stream(in);if(bypass!=0&&bypass!=1)throw std::invalid_argument("Invalid ARA bypass");b.bypass=bypass!=0;
            for(auto* blob:{&b.archive,&b.component_state,&b.controller_state}){const auto hex=quoted(in);if(hex.size()>2*1024*1024||hex.size()%2)throw std::invalid_argument("Invalid ARA blob");auto digit=[](char c)->unsigned{if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;throw std::invalid_argument("Invalid ARA hex");};for(std::size_t j=0;j<hex.size();j+=2)blob->push_back(static_cast<std::byte>(digit(hex[j])*16+digit(hex[j+1])));}
            p.ara_bindings.push_back(std::move(b));}in>>ending;check_stream(in);}
    if(input_version>=30&&ending=="FOLDER_STATE"){const auto total=count(in);if(total>p.folders.size())throw std::invalid_argument("Too many folder states");std::vector<Id> seen;
        for(std::size_t i=0;i<total;++i){const Id id{quoted(in)};const auto bus=parent(in);int collapsed{};in>>collapsed;check_stream(in);
            if((collapsed!=0&&collapsed!=1)||std::find(seen.begin(),seen.end(),id)!=seen.end())throw std::invalid_argument("Invalid folder state");
            seen.push_back(id);
            const auto at=std::find_if(p.folders.begin(),p.folders.end(),[&](const auto& f){return f.id==id;});if(at==p.folders.end())throw std::invalid_argument("Unknown folder state");at->bus=bus;at->collapsed=collapsed!=0;}
        in>>ending;check_stream(in);}
    if(input_version>=31&&ending=="STRETCH_CLIPS"){
        const auto total=count(in);if(total>p.clips.size())throw std::invalid_argument("Too many stretch records");
        for(std::size_t i=0;i<total;++i){const Id id{quoted(in)};const auto found=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==id;});
            if(found==p.clips.end()||found->midi||found->stretch)throw std::invalid_argument("Invalid stretch clip identity");
            ClipStretch s;s.parameters=stretch::deserialize(quoted(in));in>>s.source_frames>>s.window_begin>>s.window_end;check_stream(in);found->stretch=s;}
        in>>ending;check_stream(in);
    }
    if(input_version>=33&&ending=="SEPARATION_RESULTS"){
        const auto total=count(in);if(total>64)throw std::invalid_argument("Too many separation results");
        const auto file=[&]{SeparationFile f;f.role=quoted(in);f.source=quoted(in);f.sha256=quoted(in);in>>f.bytes;check_stream(in);return f;};
        for(std::size_t i=0;i<total;++i){SeparationResult r;r.id={quoted(in)};r.source_clip={quoted(in)};r.source=quoted(in);r.source_sha256=quoted(in);r.model=quoted(in);r.model_version=quoted(in);r.provenance=quoted(in);
            in>>r.source_offset>>r.source_frames>>r.start>>r.frames>>r.fade_in>>r.fade_out>>r.source_rate>>r.sample_rate;const auto stems=count(in);if(stems==0||stems>53||(input_version<=33&&stems!=2&&stems!=4&&stems!=6))throw std::invalid_argument("Unsupported separation stems");
            if(input_version>=40){tag(in,"FADECURVES");in>>r.fade_curves.in>>r.fade_curves.out;check_stream(in);}
            r.manifest=file();for(std::size_t j=0;j<stems;++j)r.stems.push_back(file());if(input_version<=33&&!legacy_separation(r))throw std::invalid_argument("Unsupported legacy separation roles");p.separation_results.push_back(std::move(r));}
        in>>ending;check_stream(in);
    }
    if(input_version>=35&&ending=="TRANSCRIPTION_RESULTS"){
        const auto total=count(in);if(total>64)throw std::invalid_argument("Too many transcription records");
        for(std::size_t i=0;i<total;++i){TranscriptionRecord record;record.id={quoted(in)};record.source_clip={quoted(in)};record.provenance=quoted(in);const auto clips=count(in);if(clips==0||clips>128)throw std::invalid_argument("Invalid transcription clip count");for(std::size_t j=0;j<clips;++j)record.midi_clips.push_back(Id{quoted(in)});p.transcription_results.push_back(std::move(record));}
        in>>ending;check_stream(in);
    }
    if (input_version >= 36 && ending == "DRUM_MAPS") {
        const auto total = count(in);
        if (total > p.tracks.size()) throw std::invalid_argument("too many track drum maps");
        for (std::size_t i = 0; i < total; ++i) {
            const Id id{quoted(in)};
            const auto track = std::find_if(p.tracks.begin(), p.tracks.end(), [&](const auto& t) { return t.id == id; });
            if (track == p.tracks.end() || track->kind != TrackKind::instrument || track->drum_map)
                throw std::invalid_argument("invalid track drum map identity");
            DrumMapBinding binding{deserialize_drum_map(quoted(in)), {}};
            const auto collapsed = count(in);
            if (collapsed > max_drum_map_groups) throw std::invalid_argument("too many collapsed drum map groups");
            for (std::size_t j = 0; j < collapsed; ++j) binding.collapsed.push_back(Id{quoted(in)});
            track->drum_map = std::move(binding);
        }
        in >> ending; check_stream(in);
    }
    if (input_version >= 37 && ending == "MIDI_DRUM_VIEWS") {
        const auto total = count(in);
        if (total > p.tracks.size()) throw std::invalid_argument("too many MIDI drum views");
        for (std::size_t i = 0; i < total; ++i) {
            const Id id{quoted(in)};
            const auto track = std::find_if(p.tracks.begin(), p.tracks.end(), [&](const auto& t) { return t.id == id; });
            if (track == p.tracks.end() || track->kind != TrackKind::instrument || track->midi_drum_mode)
                throw std::invalid_argument("invalid MIDI drum view track identity");
            track->midi_drum_mode = true;
        }
        in >> ending; check_stream(in);
    }
    if (input_version >= 38 && ending == "MIDI_NOTE_COLORS") {
        const auto total = count(in);
        if (total > p.tracks.size()) throw std::invalid_argument("too many MIDI note color views");
        for (std::size_t i = 0; i < total; ++i) {
            const Id id{quoted(in)};
            int mode{}; in >> mode; check_stream(in);
            const auto track = std::find_if(p.tracks.begin(), p.tracks.end(), [&](const auto& t) { return t.id == id; });
            if (track == p.tracks.end() || track->kind != TrackKind::instrument ||
                track->midi_note_color_mode != MidiNoteColorMode::velocity ||
                (mode != static_cast<int>(MidiNoteColorMode::clip) && mode != static_cast<int>(MidiNoteColorMode::instrument)))
                throw std::invalid_argument("invalid MIDI note color view");
            track->midi_note_color_mode = static_cast<MidiNoteColorMode>(mode);
        }
        in >> ending; check_stream(in);
    }
    if((input_version>=41&&input_version<=43)||(input_version>=44&&ending=="INSTRUMENT_FREEZES")){
        if(ending!="INSTRUMENT_FREEZES")throw std::invalid_argument("Missing instrument freeze records");
        const auto total=count(in);
        if(total==0||total>p.tracks.size()||total>32)throw std::invalid_argument("Invalid instrument freeze count");
        for(std::size_t i=0;i<total;++i){
            InstrumentFreeze f;
            f.track={quoted(in)};f.rendered_clip={quoted(in)};in>>f.start>>f.length;
            if(input_version>=42){int mode{};in>>mode;check_stream(in);if(mode<1||mode>2)throw std::invalid_argument("Invalid freeze mode");f.mode=static_cast<FreezeMode>(mode);}
            check_stream(in);
            auto slots=read_inserts(in,input_version);
            if((input_version<43&&slots.empty())||(input_version<42&&slots.size()!=1))throw std::invalid_argument("Invalid frozen instrument slot");
            f.inserts=std::move(slots);
            std::string kind;in>>kind;check_stream(in);
            const bool midi=kind=="ORIGINAL_MIDI";
            if(!midi&&(input_version<43||kind!="ORIGINAL_AUDIO"))throw std::invalid_argument("Invalid original Freeze clip section");
            const auto originals=count(in);
            if(originals==0||originals>4096)throw std::invalid_argument("Invalid frozen clip count");
            for(std::size_t j=0;j<originals;++j){
                auto clip=read_clip(in,input_version);
                if(clip.midi.has_value()!=midi)throw std::invalid_argument("Invalid original Freeze clip type");
                f.originals.push_back(std::move(clip));
            }
            p.instrument_freezes.push_back(std::move(f));
        }
        in>>ending;check_stream(in);
    }
    if (input_version >= 57) {
        if (ending != "SMART_ARRANGERS") throw std::invalid_argument("missing Smart Arranger records");
        const auto arrangers = count(in);
        for (std::size_t i = 0; i < arrangers; ++i) {
            SmartArranger arranger;
            arranger.id = {quoted(in)};
            arranger.name = quoted(in);
            arranger.owner = {quoted(in)};
            auto lead = quoted(in);
            if (!lead.empty()) arranger.lead = Id{std::move(lead)};
            int type{}, input{}, voicing{}, tension{}, distribution{};
            bool has_key{};
            in >> arranger.enabled >> type >> input >> voicing >> tension >> distribution >> has_key;
            if (has_key) {
                SmartVoicingKey key;
                in >> key.root >> key.intervals;
                arranger.settings.key = key;
            }
            if (input_version>=60) in >> arranger.bass_strings;
            if (input_version>=61) in >> arranger.bass_chromatic >> arranger.bass_tessitura;
            if (input_version>=66) in >> arranger.bass_root_chromatic;
            check_stream(in);
            arranger.type = static_cast<SmartArrangerType>(type);
            arranger.input = static_cast<SmartArrangerInput>(input);
            arranger.settings.type = static_cast<SmartVoicingType>(voicing);
            arranger.settings.tension = static_cast<SmartVoicingTension>(tension);
            arranger.distribution = static_cast<DirectMidiDistribution>(distribution);
            p.smart_arrangers.push_back(std::move(arranger));
        }
        tag(in, "ARRANGER_PARTS");
        const auto parts = count(in);
        if (parts > p.tracks.size()) throw std::invalid_argument("too many Smart Arranger destinations");
        for (std::size_t i = 0; i < parts; ++i) {
            const auto id = quoted(in);
            const auto track = std::find_if(p.tracks.begin(), p.tracks.end(),
                [&](const Track& candidate) { return candidate.id.value == id; });
            if (track == p.tracks.end() || track->arranger_part)
                throw std::invalid_argument("invalid or duplicate Smart Arranger destination");
            track->arranger_part = ArrangerPartSource{Id{quoted(in)}, quoted(in)};
        }
        in >> ending;
        check_stream(in);
    }
    while(input_version>=63&&ending=="ART_MAP"){
        const auto id=quoted(in);
        auto it=std::ranges::find(p.tracks,Id{id},&Track::id);
        if(it==p.tracks.end()||it->articulations)throw std::invalid_argument("invalid articulation track");
        it->articulations=read_articulations(quoted(in));
        in>>ending;check_stream(in);
    }
    while(input_version>=67&&ending=="ART_NAMES"){
        const auto id=quoted(in);
        auto it=std::ranges::find(p.tracks,Id{id},&Track::id);
        int count{};
        in>>count;check_stream(in);
        if(it==p.tracks.end()||!it->articulation_lane_names.empty()||count<1||count>max_articulation_lanes)
            throw std::invalid_argument("invalid articulation names");
        for(int i=0;i<count;++i)it->articulation_lane_names.push_back(quoted(in));
        in>>ending;check_stream(in);
    }
    if(input_version>=68&&ending=="PROJECT_KEY"){
        ProjectKey key;int mode{};in>>key.tonic>>mode;check_stream(in);
        key.mode=static_cast<ProjectMode>(mode);p.keys.front().key=key;in>>ending;check_stream(in);
    }
    if(input_version>=69&&ending=="KEY_MAP"){
        p.keys.clear();
        const auto size=count(in);
        for(std::size_t i=0;i<size;++i){
            KeyPoint point;int tonic{},mode{};in>>point.bar>>tonic>>mode;check_stream(in);
            if(tonic!=-1||mode!=0)point.key=ProjectKey{tonic,static_cast<ProjectMode>(mode)};
            p.keys.push_back(point);
        }
        in>>ending;check_stream(in);
    }
    if(input_version>=74&&ending=="TRACK_AUTOMATION"){
        const auto size=count(in);if(size>p.tracks.size())throw std::invalid_argument("invalid automation track count");
        for(std::size_t i=0;i<size;++i){
            auto id=quoted(in);auto it=std::ranges::find(p.tracks,Id{id},&Track::id);
            int expanded{};in>>expanded;const auto lanes=count(in);
            if(it==p.tracks.end()||it->automation_expanded||!it->automation.empty()||expanded<0||expanded>1||lanes>(input_version>=77?max_automation_lanes:2)||(!expanded&&!lanes))throw std::invalid_argument("invalid automation track");
            it->automation_expanded=expanded!=0;
            for(std::size_t j=0;j<lanes;++j){
                TrackAutomationLane lane;int target{},read{};in>>target>>read>>lane.color;const auto points=count(in);
                if(target<0||target>(input_version>=77?3:1)||read<0||read>1||points>8192)throw std::invalid_argument("invalid automation lane");
                lane.target=static_cast<TrackAutomationTarget>(target);lane.read=read!=0;
                if(input_version>=75){int visible{};in>>visible>>lane.height;check_stream(in);if(visible<0||visible>1)throw std::invalid_argument("invalid automation visibility");lane.visible=visible!=0;}
                if(input_version>=77){lane.target.instance={quoted(in)};in>>lane.target.parameter>>lane.steps;check_stream(in);}
                for(std::size_t k=0;k<points;++k){TrackAutomationPoint point;in>>point.tick>>point.value;if(input_version>=75)in>>point.bend;if(input_version>=76)in>>point.control_x;check_stream(in);lane.points.push_back(point);}
                it->automation.push_back(std::move(lane));
            }
        }
        in>>ending;check_stream(in);
    }
    if(input_version>=78){
        if(ending!="CLIP_AUTOMATION")throw std::invalid_argument("missing clip automation");
        const auto size=count(in);
        std::size_t available=p.clips.size();
        for(const auto& f:p.instrument_freezes)available+=f.originals.size();
        // v78 was emitted only for actual clip automation. v79 can be
        // selected by tone edits alone, with an empty automation section.
        if((input_version==78&&!size)||size>available)throw std::invalid_argument("invalid clip automation count");
        for(std::size_t i=0;i<size;++i){
            const auto id=Id{quoted(in)};
            Clip* clip=nullptr;
            const auto locate=[&](auto& list){
                const auto at=std::ranges::find(list,id,&Clip::id);
                if(at!=list.end())clip=&*at;
            };
            locate(p.clips);
            for(auto& f:p.instrument_freezes)if(!clip)locate(f.originals);
            const auto lanes=count(in);
            if(!clip||!clip->automation.empty()||!lanes||lanes>max_automation_lanes)
                throw std::invalid_argument("invalid clip automation owner");
            for(std::size_t j=0;j<lanes;++j){
                TrackAutomationLane lane;
                lane.target={TrackAutomationTarget::plugin,Id{quoted(in)}};
                int read{},visible{};
                in>>lane.target.parameter>>read>>lane.color>>visible>>lane.height>>lane.steps;
                const auto points=count(in),regions=count(in);
                if(read<0||read>1||visible<0||visible>1||points>8192||regions>8192)
                    throw std::invalid_argument("invalid clip automation lane");
                lane.read=read!=0;lane.visible=visible!=0;
                const auto read_points=[&](std::size_t n,auto& target){
                    for(std::size_t k=0;k<n;++k){TrackAutomationPoint point;
                        in>>point.tick>>point.value>>point.bend>>point.control_x;check_stream(in);target.push_back(point);
                    }
                };
                read_points(points,lane.points);
                std::size_t total{};
                for(std::size_t k=0;k<regions;++k){
                    ClipAutomationRegion region;int on{};in>>region.begin>>region.end>>on;
                    const auto region_points=count(in);total+=region_points;
                    if(on<0||on>1||region_points>8192||total>65536)throw std::invalid_argument("invalid region automation");
                    region.read=on!=0;read_points(region_points,region.points);lane.clip_regions.push_back(std::move(region));
                }
                clip->automation.push_back(std::move(lane));
            }
        }
        in>>ending;check_stream(in);
    }
    if(ending=="VIDEO_1"||ending=="VIDEO_2"){
        const bool detached=ending=="VIDEO_2";
        const auto size=count(in);
        for(std::size_t i=0;i<size;++i){
            VideoRegion v;
            in>>std::quoted(v.source)>>v.start>>v.offset>>v.length>>v.source_length>>v.fps;
            if(detached){int flag{};in>>flag;if(flag!=0&&flag!=1)throw std::invalid_argument("invalid video camera flag");v.camera_detached=flag!=0;}
            check_stream(in);
            p.video.push_back(std::move(v));
        }
        in>>ending;
        check_stream(in);
    }
    if(ending=="MIDI_CONTROL_1"){
        const auto tracks=count(in);
        if(!tracks||tracks>p.tracks.size())throw std::invalid_argument("invalid MIDI controls");
        for(std::size_t i=0;i<tracks;++i){
            const auto t=std::ranges::find(p.tracks,Id{quoted(in)},&Track::id);
            if(t==p.tracks.end()||t->control!=MidiControl{})throw std::invalid_argument("invalid MIDI control track");
            auto& c=t->control;
            c.port=quoted(in);in>>c.channel;
            const auto effects=count(in);
            if(effects>8)throw std::invalid_argument("too many MIDI effects");
            for(std::size_t j=0;j<effects;++j)c.effects.push_back({quoted(in)});
            const auto bindings=count(in);
            if(bindings>max_automation_lanes)throw std::invalid_argument("too many MIDI bindings");
            for(std::size_t j=0;j<bindings;++j){
                MidiBinding b;int kind{};
                b.port=quoted(in);in>>b.channel>>b.cc>>kind;
                b.target.kind=static_cast<TrackAutomationTarget>(kind);
                b.target.instance={quoted(in)};in>>b.target.parameter;check_stream(in);
                c.bindings.push_back(std::move(b));
            }
            if(c==MidiControl{})throw std::invalid_argument("empty MIDI control");
        }
        in>>ending;check_stream(in);
    }
    if(ending!="END")throw std::invalid_argument("invalid snapshot ending");
    in >> std::ws;
    if (!in.eof()) throw std::invalid_argument("unknown trailing snapshot data");
    p.validate();
    return p;
}
} // namespace mrs
