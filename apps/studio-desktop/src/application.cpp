#include <mrs/desktop.hpp>
#include <mrs/mr_strip.hpp>
#include <mrs/automation_clip_ops.hpp>
#include "tempo_edit.hpp"
#include <mrs/playback_preflight.hpp>
#include <mrs/midi_import.hpp>
#include <mrs/drum_maps.hpp>
#ifdef MRS_HAS_VST3
#include <mrs/vst3.hpp>
#endif
#include <mrs/offline_device.hpp>
#ifdef MRS_HAS_ARA
#include <mrs/read_ahead.hpp>
#endif
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <exception>
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>
#include <stdexcept>
namespace mrs::desktop {
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::invalid_argument(message); }
// Pre-listen is a per-track Studio performance preference, like the MIDI
// Quantize preferences: keep it in a versioned archive extension rather than
// changing the shared Project schema or the existing project Undo history.
constexpr std::string_view prelisten_tag="PLST";
bool valid_prelisten_division(int division) noexcept {
    return division==prelisten_off||division==32||division==16||division==8||division==4;
}
struct PrelistenPreferences {
    std::map<std::string,double> percentages;
    std::map<std::string,int> divisions;
};
PrelistenPreferences read_prelisten_preferences(const persistence::ProjectDocument& document) {
    const auto found=std::ranges::find(document.extensions,prelisten_tag,&persistence::Extension::tag);
    if(found==document.extensions.end())return {};
    // Unknown or malformed optional preferences must never prevent loading a
    // valid older project, and partial/corrupt settings must not be published.
    std::istringstream in(found->bytes);
    in.imbue(std::locale::classic());
    unsigned revision{};
    std::size_t count{};
    if(!(in>>revision>>count)||revision!=1||count>65536)return {};
    PrelistenPreferences result;
    for(std::size_t i=0;i<count;++i){
        std::string id;
        double percent{};
        int division{};
        if(!(in>>std::quoted(id)>>division>>percent)||!std::isfinite(percent)||
           percent<0.||percent>max_prelisten||!valid_prelisten_division(division))return {};
        if(std::ranges::find(document.project.tracks,Id{id},&Track::id)==document.project.tracks.end())continue;
        if(!result.percentages.emplace(id,percent).second)return {};
        result.divisions.emplace(id,division);
    }
    in>>std::ws;
    if(!in.eof())return {};
    return result;
}
void capture_prelisten_preferences(persistence::ProjectDocument& document,const Application& app) {
    std::size_t count{};
    std::ostringstream rows;
    rows.imbue(std::locale::classic());
    rows<<std::setprecision(std::numeric_limits<double>::max_digits10);
    for(const auto& track:document.project.tracks){
        const auto division=app.prelisten_division(track.id);
        const auto percent=app.track_prelisten(track.id);
        if(division==32&&percent==0.)continue;
        rows<<std::quoted(track.id.value)<<' '<<division<<' '<<percent<<'\n';
        ++count;
    }
    std::erase_if(document.extensions,[](const auto& extension){return extension.tag==prelisten_tag;});
    if(count)document.extensions.push_back({std::string(prelisten_tag),"1 "+std::to_string(count)+"\n"+rows.str()});
}
void validate_project_midi(const Project& project,const audio::SmartVoicingRoute* preview=nullptr){
    std::vector<Id> tracks;
    for(const auto& track:project.tracks)if(track.kind!=TrackKind::midi)tracks.push_back(track.id);
    auto notes=audio::compile_midi_clips(project,tracks);
    auto events=audio::compile_midi_events(project,tracks);
    audio::apply_project_arrangers(project,tracks,notes,events);
    if(preview&&project.smart_arrangers.empty())audio::append_smart_voicing(project,tracks,*preview,notes);
}
struct PitchSessionBinding {
    std::shared_ptr<pitch::Session> session;
    Connection observer;
};
PitchSessionBinding bind_pitch_session(const std::shared_ptr<IProjectStore>& projects) {
    auto session=std::make_shared<pitch::Session>(projects->state().project);
    const std::weak_ptr<pitch::Session> weak=session;
    auto observer=projects->subscribe([weak](const ProjectState& state){
        if(auto active=weak.lock())active->update(state.project);
    });
    return {std::move(session),std::move(observer)};
}
const char* record_fault_name(audio::RecordFault fault) noexcept {
    switch(fault) {
        case audio::RecordFault::none: return "none";
        case audio::RecordFault::missing_input: return "missing_input";
        case audio::RecordFault::overflow: return "overflow";
        case audio::RecordFault::discontinuity: return "discontinuity";
        case audio::RecordFault::disk: return "disk";
        case audio::RecordFault::size_limit: return "size_limit";
    }
    return "unknown";
}
struct PruneMissingSeparation final:ICommand {
    std::vector<Id> ids;
    std::string_view name()const override{return "Remove missing separation results";}
    void apply(Project& project)const override{for(const auto& id:ids)RemoveSeparation{id}.apply(project);}
};
bool same_except_clips(const Project& a,const Project& b){
    const auto fields=[](const Project& p){return std::tie(p.version,p.id,p.title,p.artist,p.sample_rate,p.time,p.folders,p.tracks,p.markers,p.chords,p.sections,p.master_gain,p.master_outputs,p.master_inserts,p.ara_bindings,p.separation_results,p.smart_arrangers,p.keys);};
    return fields(a)==fields(b);
}
bool same_clip_kind(const Project& a,const Project& b,bool midi){
    auto x=a.clips.begin(),y=b.clips.begin();
    for(;;){while(x!=a.clips.end()&&x->midi.has_value()!=midi)++x;while(y!=b.clips.end()&&y->midi.has_value()!=midi)++y;
        if(x==a.clips.end()||y==b.clips.end())return x==a.clips.end()&&y==b.clips.end();
        if(*x!=*y)return false;
        ++x;++y;
    }
}
bool same_metadata(const Project& a,const Project& b){
    const auto base=[](const Project& p){return std::tie(p.version,p.id,p.title,p.artist,p.sample_rate,p.time,p.master_gain,p.master_outputs,p.master_inserts,p.ara_bindings,p.smart_arrangers);};
    if(base(a)!=base(b)||a.tracks.size()!=b.tracks.size()||a.clips.size()!=b.clips.size())return false;
    const auto track=[](const Track& t){return std::tie(t.id,t.kind,t.mix,t.output,t.sends,t.input,t.input_stereo,t.input_monitor,t.hardware_outputs,t.inserts,t.midi_input,t.midi_channel,t.midi_monitor,t.midi_output,t.midi_output_channel,t.stretch_backend,t.fx_channel,t.arranger_part,t.automation);};
    for(std::size_t i=0;i<a.tracks.size();++i)if(track(a.tracks[i])!=track(b.tracks[i]))return false;
    const auto clip=[](const Clip& c){return std::tie(c.id,c.track,c.start,c.length,c.source_offset,c.source,c.midi,c.fade_in,c.fade_out,c.stretch,c.muted,c.smart_arranger_enabled,c.fade_curves,c.pitch,c.automation);};
    for(std::size_t i=0;i<a.clips.size();++i)if(clip(a.clips[i])!=clip(b.clips[i]))return false;
    return true;
}
bool same_mix_only(const Project& a,const Project& b){
    const auto base=[](const Project& p){return std::tie(p.version,p.id,p.title,p.artist,p.sample_rate,p.time,p.folders,p.clips,p.markers,p.chords,p.sections,p.master_outputs,p.master_inserts,p.ara_bindings,p.separation_results,p.smart_arrangers,p.keys);};
    if(base(a)!=base(b)||a.tracks.size()!=b.tracks.size())return false;
    const auto track=[](const Track& t){return std::tie(t.id,t.name,t.kind,t.folder,t.output,t.sends,t.input,t.input_stereo,t.input_monitor,t.hardware_outputs,t.inserts,t.midi_input,t.midi_channel,t.midi_monitor,t.midi_output,t.midi_output_channel,t.stretch_backend,t.fx_channel,t.color,t.drum_map,t.midi_drum_mode,t.midi_note_color_mode,t.arranger_part,t.articulations,t.automation,t.automation_expanded);};
    for(std::size_t i=0;i<a.tracks.size();++i)if(track(a.tracks[i])!=track(b.tracks[i]))return false;
    return true;
}
bool automation_only(Project a,const Project& b){
    if(a.tracks.size()!=b.tracks.size())return false;
    for(std::size_t i=0;i<a.tracks.size();++i){a.tracks[i].automation=b.tracks[i].automation;a.tracks[i].automation_expanded=b.tracks[i].automation_expanded;}
    return a==b;
}
bool channel_order_only(Project a,Project b){
    const auto byId=[](const Track& x,const Track& y){return x.id.value<y.id.value;};
    std::sort(a.tracks.begin(),a.tracks.end(),byId);std::sort(b.tracks.begin(),b.tracks.end(),byId);
    return a==b;
}
bool channel_color_only(Project a,const Project& b){
    if(a.tracks.size()!=b.tracks.size())return false;
    for(std::size_t i=0;i<a.tracks.size();++i)a.tracks[i].color=b.tracks[i].color;
    return a==b;
}
audio::ClickSettings mapped_click(audio::ClickSettings settings, const std::vector<int>& outputs) {
    for (auto* channel : {&settings.output_left, &settings.output_right}) {
        if (*channel < 0) continue;
        const auto found = std::find(outputs.begin(), outputs.end(), *channel);
        require(found != outputs.end(), "Click output is unavailable; enable it in Audio settings");
        *channel = static_cast<int>(found - outputs.begin());
    }
    return settings;
}
void configure_count(audio::RenderGraph& graph,const Project& project,const audio::ClickSettings& click,Sample sample){
    if(!click.count_bars)return;
    const Timeline timeline(project.time,project.sample_rate);const auto tick=timeline.to_ticks(sample);const auto musical=timeline.musical_position(tick);
    auto meter=project.time.meters.front();for(const auto& m:project.time.meters){if(m.bar>musical.bar)break;meter=m;}
    auto tempo=project.time.tempos.front();for(const auto& t:project.time.tempos){if(t.tick>tick)break;tempo=t;}
    graph.count_beats=meter.numerator;graph.count_beat_frames=60.*project.sample_rate/tempo.bpm*4/meter.denominator;
    graph.count_frames=static_cast<Sample>(std::llround(graph.count_beat_frames*meter.numerator*click.count_bars));
}
std::string utf8(const std::filesystem::path& path) {
    auto value = path.u8string(); return {reinterpret_cast<const char*>(value.data()),value.size()};
}
std::string media_ref(const std::filesystem::path& path) {
    const auto value = path.generic_u8string(); return {reinterpret_cast<const char*>(value.data()),value.size()};
}
}
std::string_view workspace_name(Workspace w) {
    switch (w) { case Workspace::arrange: return "Arrange"; case Workspace::edit: return "Edit";
        case Workspace::mix: return "Mix"; case Workspace::live: return "Live"; }
    throw std::invalid_argument("unknown workspace");
}
void DeviceProfile::validate() const {
    require(!name.empty() && name.size() <= 128 && !device_name.empty() && device_name.size() <= 4096,"invalid profile name/device");
    require(rate >= 8000 && rate <= 768000 && buffer >= 8 && buffer <= 8192,"invalid profile rate/buffer");
    require(monitor_input >= -1 && monitor_input < 64 && input_label.size() <= 256,"invalid profile input");
    require(!outputs.empty() && outputs.size() <= 64 && output_labels.size() == outputs.size(),"invalid profile outputs");
    std::set<int> seen;
    for (std::size_t i=0; i<outputs.size(); ++i) require(outputs[i] >= 0 && outputs[i] < 64 && seen.insert(outputs[i]).second && output_labels[i].size() <= 256,"invalid profile channel");
    require(monitor_input >= 0 || input_label.empty(),"disabled profile input has a label");
}
DeviceProfile capture_profile(std::string name, const audio::DeviceInfo& info, const audio::DeviceConfig& config) {
    audio::validate_device_config(info,config);
    require(config.inputs.size() <= 1,"profiles support one monitor input");
    DeviceProfile result; result.name = std::move(name); result.device_name = info.name;
    result.rate = config.sample_rate; result.buffer = config.buffer_frames; result.outputs = config.outputs;
    for (const auto channel : config.outputs) result.output_labels.push_back(info.outputs[static_cast<std::size_t>(channel)]);
    if (!config.inputs.empty()) { result.monitor_input = config.inputs.front(); result.input_label = info.inputs[static_cast<std::size_t>(result.monitor_input)]; }
    result.validate(); return result;
}
audio::DeviceConfig resolve_profile(const DeviceProfile& profile, const audio::DeviceInfo& info) {
    profile.validate(); require(profile.device_name == info.name,"profile device is unavailable; select its original device");
    audio::DeviceConfig result{info.index,profile.rate,profile.buffer,{},profile.outputs};
    if (profile.monitor_input >= 0) result.inputs = {profile.monitor_input};
    audio::validate_device_config(info,result);
    for (std::size_t i=0; i<profile.outputs.size(); ++i) require(info.outputs[static_cast<std::size_t>(profile.outputs[i])] == profile.output_labels[i],"profile output labels changed; review channels and save a new profile");
    if (profile.monitor_input >= 0) require(info.inputs[static_cast<std::size_t>(profile.monitor_input)] == profile.input_label,"profile input label changed; review channels and save a new profile");
    return result;
}
void Preferences::validate() const {
    ai.validate();
    click.validate();
    (void)workspace_name(workspace); require(rate >= 8000 && rate <= 768000,"invalid sample rate");
    require(buffer >= 8 && buffer <= 8192,"invalid buffer"); require(monitor_input >= -1 && monitor_input < 64,"invalid monitor input");
    require(processing_workers>=1&&processing_workers<=8,"invalid audio worker limit (1..8)");
    require(process_buffer_frames<=8192&&(!process_buffer_frames||process_buffer_frames>=buffer),"Process Buffer must be off or at least Device Buffer (max 8192)");
    require(!outputs.empty() && outputs.size() <= 64 && device_name.size() <= 4096,"invalid device preferences");
    require(recent_projects.size() <= 10,"too many recent projects");
    require(profiles.size() <= 16,"too many device profiles (maximum 16)");
    std::set<std::string> names;
    for (const auto& profile : profiles) { profile.validate(); require(names.insert(profile.name).second,"duplicate profile name"); }
    std::set<std::string> paths;
    for (const auto& path : recent_projects) require(!path.empty() && path.size() <= 4096 && paths.insert(path).second,"invalid recent project");
    std::set<int> seen; for (auto o : outputs) require(o >= 0 && o < 64 && seen.insert(o).second,"invalid/duplicate output");
}
std::string encode_preferences(const Preferences& p) {
    p.validate(); std::ostringstream out;
    out << "MRS_DESKTOP_CONFIG 8\n" << static_cast<int>(p.workspace) << ' ' << p.rate << ' ' << p.buffer << ' ' << p.monitor_input
        << ' ' << std::quoted(p.device_name) << ' ' << p.outputs.size();
    for (auto o : p.outputs) out << ' ' << o;
    out << ' ' << p.reconnect_audio << "\n" << p.recent_projects.size() << '\n';
    for (const auto& path : p.recent_projects) out << std::quoted(path) << '\n';
    out << p.profiles.size() << '\n';
    for (const auto& v : p.profiles) {
        out << std::quoted(v.name) << ' ' << std::quoted(v.device_name) << ' ' << v.rate << ' ' << v.buffer << ' ' << v.monitor_input << ' ' << std::quoted(v.input_label) << ' ' << v.outputs.size();
        for (std::size_t i=0; i<v.outputs.size(); ++i) out << ' ' << v.outputs[i] << ' ' << std::quoted(v.output_labels[i]);
        out << '\n';
    }
    out << p.processing_workers << ' ' << p.process_buffer_frames << '\n';
    out << p.click.playback << ' ' << p.click.recording << ' ' << p.click.accent << ' ' << p.click.level << ' ' << p.click.count_bars << '\n';
    out << static_cast<int>(p.ai.mode) << ' ' << p.ai.enabled << ' ' << p.ai.stored_plugin_parameters << ' ' << p.ai.automatic_tools << '\n';
    const auto bytes = out.str(); require(bytes.size() <= 524288,"config too large"); return bytes;
}
Preferences decode_preferences(std::string_view bytes) {
    require(bytes.size() <= 524288,"config too large"); std::istringstream in{std::string(bytes)};
    std::string magic; int version{},workspace{}; std::size_t count{}; Preferences p;
    require(static_cast<bool>(in >> magic >> version) && magic == "MRS_DESKTOP_CONFIG" && (version >= 1 && version <= 8),"unsupported config");
    require(static_cast<bool>(in >> workspace >> p.rate >> p.buffer >> p.monitor_input >> std::quoted(p.device_name) >> count) && workspace >= 0 && workspace <= 3 && count > 0 && count <= 64,"invalid config");
    p.workspace = static_cast<Workspace>(workspace); p.outputs.clear();
    for (std::size_t i = 0; i < count; ++i) { int o{}; require(static_cast<bool>(in >> o),"truncated config"); p.outputs.push_back(o); }
    if (version >= 2) {
        int enabled{}; require(static_cast<bool>(in >> enabled) && (enabled == 0 || enabled == 1),"invalid reconnect preference");
        p.reconnect_audio = enabled != 0;
    } else p.reconnect_audio = !p.device_name.empty();
    if (version >= 3) {
        require(static_cast<bool>(in >> count) && count <= 10,"invalid recent project count");
        for (std::size_t i=0; i<count; ++i) {
            std::string path; in >> std::ws;
            require(in.peek() == '"' && static_cast<bool>(in >> std::quoted(path)),"invalid recent project path");
            p.recent_projects.push_back(std::move(path));
        }
    }
    if (version >= 4) {
        require(static_cast<bool>(in >> count) && count <= 16,"invalid profile count");
        const auto quoted = [&](std::string& value) { in >> std::ws; require(in.peek() == '"' && static_cast<bool>(in >> std::quoted(value)),"invalid profile string"); };
        for (std::size_t i=0; i<count; ++i) {
            DeviceProfile v; std::size_t channels{}; quoted(v.name); quoted(v.device_name);
            require(static_cast<bool>(in >> v.rate >> v.buffer >> v.monitor_input),"truncated profile"); quoted(v.input_label);
            require(static_cast<bool>(in >> channels) && channels > 0 && channels <= 64,"invalid profile channels");
            v.outputs.clear();
            for (std::size_t j=0; j<channels; ++j) { int channel{}; std::string label; require(static_cast<bool>(in >> channel),"truncated profile output"); quoted(label); v.outputs.push_back(channel); v.output_labels.push_back(std::move(label)); }
            p.profiles.push_back(std::move(v));
        }
    }
    if(version>=5)require(static_cast<bool>(in>>p.processing_workers),"truncated audio worker limit");
    if(version>=6)require(static_cast<bool>(in>>p.process_buffer_frames),"truncated Process Buffer");
    if(version>=7){int play{},record{},accent{};require(static_cast<bool>(in>>play>>record>>accent>>p.click.level>>p.click.count_bars)&&play>=0&&play<=1&&record>=0&&record<=1&&accent>=0&&accent<=1,"invalid metronome preferences");p.click.playback=play!=0;p.click.recording=record!=0;p.click.accent=accent!=0;}
    if(version>=8){int mode{},enabled{},parameters{};require(static_cast<bool>(in>>mode>>enabled>>parameters>>p.ai.automatic_tools)&&mode>=0&&mode<=3&&enabled>=0&&enabled<=1&&parameters>=0&&parameters<=1,"invalid AI permission preferences");p.ai.mode=static_cast<ai::PermissionMode>(mode);p.ai.enabled=enabled!=0;p.ai.stored_plugin_parameters=parameters!=0;}
    in >> std::ws; require(in.eof(),"extra config data"); p.validate(); return p;
}
void remember_project(Preferences& p, const std::filesystem::path& path) {
    const auto name = utf8(std::filesystem::absolute(path).lexically_normal());
    require(!name.empty() && name.size() <= 4096,"recent project path too long");
    auto next = p;
    std::erase(next.recent_projects,name); next.recent_projects.insert(next.recent_projects.begin(),name);
    if (next.recent_projects.size() > 10) next.recent_projects.resize(10);
    next.validate(); p = std::move(next);
}
std::vector<int> parse_outputs(std::string_view bytes) {
    require(!bytes.empty() && bytes.size() <= 256,"enter output numbers, e.g. 1,2");
    std::vector<int> result; std::set<int> seen;
    while (!bytes.empty()) {
        const auto comma = bytes.find(','); auto part = bytes.substr(0,comma);
        while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
        while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
        int n{}; const auto parsed = std::from_chars(part.data(),part.data()+part.size(),n);
        require(parsed.ec == std::errc{} && parsed.ptr == part.data()+part.size() && n >= 1 && n <= 64 && seen.insert(n).second,"invalid/duplicate physical output");
        result.push_back(n-1);
        if (comma == std::string_view::npos) break;
        bytes.remove_prefix(comma+1); require(!bytes.empty(),"trailing output comma");
    }
    return result;
}
Logger::Logger(const std::filesystem::path& path) : stream_(path,std::ios::app) {}
void Logger::write(std::string_view text) {
    if (stream_) { stream_ << text << '\n'; stream_.flush(); }
}
persistence::ProjectDocument foundation_demo() {
    auto d = persistence::demo_document(); d.project = musical_demo_project();
    d.project.folders.clear(); d.project.tracks = {{{"demo-track"},"Demo tone",TrackKind::audio,{}}};
    d.project.clips = {{{"demo-clip"},{"demo-track"},"Demo tone 220 Hz",0,32*48000,0,"mrs:demo-tone"}};
    d.project.title = "Moon River — Foundation Demo";
    d.mixer = {{{"demo-track"},1,0,false,false}}; d.actions.clear();
    d.live_notes = "Demo harmony and sections; not inferred from audio.";
    d.validate(); return d;
}
Application::Application(std::unique_ptr<IMidiOutputBackend> backend) : engine_(std::make_shared<audio::AudioEngine>()),external_midi_(std::make_shared<audio::ExternalMidiQueue>()) {if(backend)midi_outputs_=std::make_unique<MidiOutputs>(external_midi_,std::move(backend));demo();}
Application::~Application() {
    if(transcription_)transcription_->shutdown();
    midi_inputs_.reset(); // joins bridge/closes driver callbacks before engine/device retirement
    if (device_) device_->close();
    stop_wav_imports();
    stop_stretch();
    pitch_project_changed_.disconnect();
    if(pitch_session_)pitch_session_->close();
    pitch_session_.reset();
    ++*ai_permission_revision_; // invalidate captured reads before worker shutdown
    if (ai_worker_) ai_worker_->shutdown(); // no audio callback waits for AI
    stop_reverb_loaders();
    external_midi_->panic();midi_outputs_.reset();
    // Finalize on clean shutdown; a completed file remains recoverable even if
    // the UI did not attach/save its project reference.
    for (auto& capture : captures_) try { (void)capture.recorder->finish(); } catch (const std::exception&) {}
    for (auto& [key,value] : assets_) { (void)key; *value.cancel = true; }
    assets_.clear();temporary_clip_renders_.clear();temporary_freezes_.clear();
}
void Application::workspace(Workspace w) {
    require(!export_active(),"Audio export in progress");(void)workspace_name(w);
    if(w==Workspace::live&&smart_voicing_route())set_smart_voicing_preview(std::nullopt);
    if(w==Workspace::live&&live_arranger_preview_)set_live_arranger_preview(std::nullopt);
    workspace_=w;
}
void Application::replace(persistence::ProjectDocument next) {
    cancel_wav_import();
    cancel_transcription();
    require_ai_owner();
    require_not_recording(); next.validate(); armed_.reset(); armed_tracks_.clear();
    // Existing MIXR channels hydrate the shared command model, including legacy archives.
    for (const auto& m : next.mixer) for (auto& t : next.project.tracks) if (t.id == m.track)
        t.mix = {m.gain,m.pan,m.mute,m.solo};
    // Build application models before releasing the old session.
    auto prelisten=read_prelisten_preferences(next);
    validate_project_midi(next.project);
    auto projects = std::make_shared<ProjectStore>(next.project);
    auto pitchBinding = bind_pitch_session(projects);
    // Hydrate only validated, referenced analysis before retiring the old
    // project. No model inference, render or generated WAV on archive load.
    persistence::restore_pitch_analyses(next,*pitchBinding.session->cache());
    auto graphs = std::make_shared<processing::GraphStore>(next.graph);
    const auto ai_session = new_id();
    if(ai_worker_)ai_worker_->cancel_all();
    disconnect();performance_plan_.reset();performance_token_=0;staged_playback_.reset();
    live_arranger_preview_.reset();live_arranger_store_.reset();
    live_arranger_harmony_source_.reset();live_arranger_harmony_.reset();
    smart_voicing_preview_.reset();smart_voicing_store_.reset();
    stop_stretch();
    engine_->prepare({next.project.sample_rate,0,2,8192},{});
    auto transport = std::make_shared<audio::EngineTransport>(engine_,Timeline(next.project.time,next.project.sample_rate));
    auto musical = std::make_unique<MusicalTimeline>(Services{projects,transport},[this]{require_not_recording();require(!engine_->state().count_remaining,"End count-in before navigating");});
    for (auto& [key,value] : assets_) { (void)key; *value.cancel = true; }
    assets_.clear(); import_staging_.clear(); separation_media_.clear(); separation_files_.clear(); owned_media_.clear(); waveform_error_.clear();
    // Unsaved-document Freeze renders die with the closed document; saved ones
    // belong to the project folder and are released by their project only.
    temporary_clip_renders_.clear();temporary_freezes_.clear();
#ifdef MRS_HAS_ARA
    ara_.reset();ara_cycle_.reset();
#endif
    tempo_origin_.reset();tempo_result_.reset();
    for(const auto& item:next.extensions)if(item.tag=="TMOR"){
        try{
            tempo_origin_=tempo_edit::restore_origin(next.project,item.bytes,tempo_follow_);
            tempo_result_=projects->state().project;
        }catch(const std::exception&){ /* Invalid optional timing cannot prevent opening the document. */ }
        break;
    }
    std::erase_if(next.extensions,[](const auto& item){return item.tag=="TMOR";});
    document_ = std::move(next);
    mixer_tracks_.clear(); applied_mix_revision_ = 0;
    services_ = {projects,transport}; graphs_ = std::move(graphs);control_gestures_.clear();control_learn_.reset();parameter_touches_.clear();if(midi_inputs_)midi_inputs_->clear_cc_learn();automation_learn_.reset();automation_writes_.clear();automation_stop_pending_=false;automation_seek_from_.reset();midi_write_arms_.clear();controller_pass_requested_=false;
    // Hydrate before the initial audio preparation, live routes or preview
    // so the first rendered/pre-listened note uses the restored settings.
    prelisten_store_=services_.projects;
    track_prelisten_=std::move(prelisten.percentages);
    prelisten_divisions_=std::move(prelisten.divisions);
    pitch_project_changed_ = std::move(pitchBinding.observer);
    if(pitch_session_)pitch_session_->close();
    pitch_session_ = std::move(pitchBinding.session);
    ai_session_ = ai_session;
    ++*ai_permission_revision_;
    ai_receipts_.clear();ai_operations_.clear();for(auto& preview:ai_previews_)if(preview->state_==ai::PreviewState::preview)preview->state_=ai::PreviewState::stale;ai_previews_.clear();
    ai_applied_operations_.clear();
    ai_project_changed_=projects->subscribe([this](const ProjectState&){if(ai_worker_)ai_worker_->cancel_all();});
    ai_graph_changed_=graphs_->subscribe([this](const processing::GraphSnapshot&){if(ai_worker_)ai_worker_->cancel_all();});
    transport_ = std::move(transport); musical_ = std::move(musical);
    saved_project_revision_ = saved_graph_revision_ = 0; unsaved_ = true;
    engine_->prepare({document_.project.sample_rate,0,2,8192},{});
    start_empty_clock(); transport_->poll(); musical_->refresh();
}
void Application::start_empty_clock(bool prepare_plugins) {
    auto device = audio::make_offline_device();
    audio::DeviceConfig c{0,document_.project.sample_rate,128,{}, {0,1}};
    audio::RenderGraph graph;
    const auto p = services_.projects->state().project;
    prepare_mixer(graph);
    if(prepare_plugins)prepare_inserts(graph,c);
    prepare_midi_clips(graph);
    engine_->prepare({p->sample_rate,0,2,8192},std::move(graph));
    const auto clock_infos = device->enumerate(); device_info_ = clock_infos.front();
    device->open(c,engine_); device->start(); device_ = std::move(device); device_config_ = c; default_inputs_.clear(); audio_name_ = "Offline clock (no sound)";
}
void Application::demo() {
    require_not_recording();
    path_.clear(); asset_root_.clear(); replace(foundation_demo());
}
void Application::open_project(const std::filesystem::path& path) {
    require_not_recording();
    auto next = persistence::load_project(path);
    // A missing managed Freeze render must not lock the project away: the
    // durable record still owns the original clips and processor state, so the
    // affected tracks are restored instead of silently dropping their sound.
    std::vector<Id> restore;
    for(const auto& freeze:next.project.instrument_freezes){
        const auto clip=std::find_if(next.project.clips.begin(),next.project.clips.end(),
            [&](const auto& c){return c.id==freeze.rendered_clip;});
        if(clip==next.project.clips.end())continue;
        auto source=std::filesystem::path(std::u8string(clip->source.begin(),clip->source.end()));
        if(!source.is_absolute())source=std::filesystem::absolute(path).parent_path()/source;
        std::error_code error;
        if(std::filesystem::exists(source,error)&&!error)continue;
        restore.push_back(freeze.track);
    }
    if(!restore.empty()){
        for(const auto& id:restore)UnfreezeInstrument{id}.apply(next.project);
        next.project.validate();
    }
    const auto recovered=restore.size();
    replace(std::move(next));
    if(recovered)waveform_error_="Freeze audio was missing; original clips and processors restored for "
        +std::to_string(recovered)+" track(s)";
    path_ = std::filesystem::absolute(path).lexically_normal(); asset_root_ = path_.parent_path(); unsaved_ = false;
    for(const auto& result:services_.projects->state().project->separation_results)retain_separation_files(result);
}
void Application::import_wav(const std::filesystem::path& path) {
    require_not_recording();
    const auto asset = audio::open_wav(path); // validate before touching the current session
    auto d = persistence::demo_document(); d.project = Project{};
    d.project.id = new_id(); d.project.title = utf8(path.stem()); d.project.sample_rate = asset.sample_rate;
    const auto track = new_id();
    d.project.tracks = {{track,"Audio",TrackKind::audio,{}}};
    d.project.clips = {{new_id(),track,utf8(path.filename()),0,asset.frames(),0,utf8(std::filesystem::absolute(path))}};
    d.mixer = {{track,1,0,false,false}}; d.actions.clear(); d.live_notes.clear();
    replace(std::move(d)); path_.clear(); asset_root_.clear();
}
persistence::ProjectDocument Application::snapshot() const {
    auto result = document_; const auto p = services_.projects->state(); const auto g = graphs_->state();
    require(p.revision <= std::numeric_limits<std::uint64_t>::max()-result.generation,"generation overflow");
    result.generation += p.revision;
    require(g.revision <= std::numeric_limits<std::uint64_t>::max()-result.generation,"generation overflow");
    result.generation += g.revision; result.project = *p.project; result.graph = *g.graph;
    result.mixer.clear();
#ifdef MRS_HAS_ARA
    if(ara_)for(auto& binding:result.project.ara_bindings)if(ara_->status(binding.source)!="unbound"){auto cached=ara_->binding(binding.source);cached.bypass=binding.bypass;binding=std::move(cached);}
#endif
    for (const auto& t : result.project.tracks)
        result.mixer.push_back({t.id,t.mix.gain,t.mix.pan,t.mix.mute,t.mix.solo});
    const auto reference_clip=[&](Clip& clip){
        if(clip.midi)return;
        if (const auto found = owned_media_.find(clip.source); found != owned_media_.end())
            clip.source = media_ref(found->second.lexically_relative(asset_root_));
        else if (!asset_root_.empty()) {
            const auto source = std::filesystem::path(std::u8string(clip.source.begin(),clip.source.end()));
            const auto relative = source.lexically_normal().lexically_relative(asset_root_/"Media");
            if (source.is_absolute() && !relative.empty() && !relative.is_absolute() && *relative.begin() != "..")
                clip.source = media_ref(std::filesystem::path("Media")/relative);
        }
    };
    for(auto& clip:result.project.clips)reference_clip(clip);
    for(auto& frozen:result.project.instrument_freezes)for(auto& clip:frozen.originals)reference_clip(clip);
    for(auto& record:result.project.separation_results){
        const auto reference=[&](std::string& key){if(const auto owned=owned_media_.find(key);owned!=owned_media_.end())key=media_ref(owned->second.lexically_relative(asset_root_));};
        reference(record.source);reference(record.manifest.source);for(auto& file:record.stems)reference(file.source);
    }
    for(auto& binding:result.project.ara_bindings){
        const auto original=std::find_if(p.project->clips.begin(),p.project->clips.end(),[&](const auto& c){return !c.midi&&c.source==binding.source;});
        if(original!=p.project->clips.end())binding.source=result.project.clips[static_cast<std::size_t>(original-p.project->clips.begin())].source;
        else if(const auto owned=owned_media_.find(binding.source);owned!=owned_media_.end())binding.source=media_ref(owned->second.lexically_relative(asset_root_));
    }
    if(pitch_session_)persistence::capture_pitch_analyses(result,*pitch_session_->cache());
    capture_prelisten_preferences(result,*this);
    result.validate(); return result;
}
void Application::require_ai_owner() const {
    if(std::this_thread::get_id()!=ai_owner_)throw std::logic_error("AI API requires application thread");
}
ai::ContextKey Application::ai_key() const {
    require_ai_owner();const auto p=services_.projects->state();
    return {p.project->id,ai_session_,p.revision,graphs_->state().revision};
}
ai::ContextResult Application::ai_context(ai::Selection selection) const {
    require_ai_owner();if(!ai_permissions_.enabled)return {ai::Error::permission_denied,{}};
    require_ai_owner();const auto p=services_.projects->state();
    return ai::make_context(p,ai_key(),services_.transport->state(),std::move(selection));
}
ai::ViewResult Application::ai_read_view(ai::Selection selection) const {
    require_ai_owner();if(!ai_permissions_.enabled)return {ai::Error::permission_denied,{}};
    require_ai_owner();const auto project=services_.projects->state();const auto graph=graphs_->state();
    return ai::capture_view(project,graph,document_,ai_key(),services_.transport->state(),std::move(selection),
        {ai_permission_revision_,ai_permission_revision_->load(),ai_permissions_.stored_plugin_parameters},ai_ara_read_state());
}
ai::Page Application::ai_query(const ai::ContextKey& expected,const ai::Query& query,ai::Selection selection,ai::ReadPolicy policy) const {
    require_ai_owner();ai::Page error;error.kind=query.kind;error.key=expected;
    if(expected!=ai_key()){error.error=ai::Error::stale_context;return error;}
    const auto view=ai_read_view(std::move(selection));
    if(view.error!=ai::Error::none){error.error=view.error;return error;}
    return view.value->query(query,policy);
}
ai::SnapshotResult Application::ai_snapshot(const ai::ContextKey& expected,const std::vector<ai::Query>& queries,
    ai::Selection selection,ai::SnapshotBudget budget,ai::ReadPolicy policy) const {
    require_ai_owner();if(expected!=ai_key())return {ai::Error::stale_context,{}};
    const auto view=ai_read_view(std::move(selection));if(view.error!=ai::Error::none)return {view.error,{}};
    return view.value->snapshot(queries,budget,policy);
}
std::vector<Application::AnalysisSource> Application::ai_analysis_sources() const {
    require_ai_owner();std::vector<AnalysisSource> result;if(!ai_permissions_.enabled)return result;
    for(const auto& clip:services_.projects->state().project->clips)if(!clip.midi){auto at=assets_.find(clip.source);result.push_back({clip.id,clip.source_offset,audio_source_span(clip),at==assets_.end()?nullptr:at->second.data});if(result.size()==16)break;}
    return result;
}
ai::Submitted Application::request_ai(ai::Request request,ai::Task task) {
    require_ai_owner();
    if(!ai_permissions_.enabled || (request.snapshot && !request.snapshot->access_valid()))return {ai::Error::permission_denied,0};
    if(ai_receipts_.size()>=128)return {ai::Error::busy,0};
    if(request.context.version!=ai::contract_version)return {ai::Error::unsupported,0};
    if(request.context.key!=ai_key())return {ai::Error::stale_context,0};
    if(request.snapshot && request.snapshot->context.key!=ai_key())return {ai::Error::stale_context,0};
    // Only Application-authored domain data enters a job; caller supplies selection.
    auto context=ai_context(request.snapshot?request.snapshot->context.selection:std::move(request.context.selection));
    if(context.error!=ai::Error::none)return {context.error,0};
    request.context=request.snapshot?request.snapshot->context:std::move(*context.value);
    request.policy_revision=ai_permission_revision_->load();const auto key=request.context.key;const auto snapshot=request.snapshot;
    if(!ai_worker_)ai_worker_=std::make_unique<ai::Worker>();
    auto submitted=ai_worker_->submit(std::move(request),std::move(task));
    if(submitted.error==ai::Error::none)ai_receipts_.emplace(submitted.request_id,AiReceipt{key,ai_permission_revision_->load(),snapshot,snapshot?snapshot->context.selection:ai::Selection{}});
    return submitted;
}
bool Application::cancel_ai(std::uint64_t id) {
    require_ai_owner();if(!ai_worker_||!ai_worker_->cancel(id))return false;
    ai_receipts_.erase(id);std::erase_if(ai_operations_,[&](const auto& p){return p.second->call.request_id==id;});
    for(auto& p:ai_previews_)if(p->state_==ai::PreviewState::preview&&std::any_of(p->plans.begin(),p->plans.end(),[&](const auto& plan){return plan->call.request_id==id;}))p->state_=ai::PreviewState::rejected;
    return true;
}
std::optional<ai::Result> Application::take_ai_result() {
    require_ai_owner();if(!ai_worker_)return {};
    const auto key=ai_key();
    while(auto r=ai_worker_->take()) {
        if(r->key==key && r->policy_revision==ai_permission_revision_->load() && ai_permissions_.enabled)return r;
        // Drop late replies, including reopened projects with the same ID/revision.
    }
    return {};
}
void Application::set_ai_permissions(ai::PermissionPolicy policy){
    require_ai_owner();policy.validate();if(policy==ai_permissions_)return;
    require(ai_permission_revision_->load()<std::numeric_limits<std::uint64_t>::max(),"AI permission revision overflow");
    ai_permissions_=policy;++*ai_permission_revision_;if(ai_worker_)ai_worker_->cancel_all();
    ai_receipts_.clear();ai_operations_.clear();for(auto& preview:ai_previews_)if(preview->state_==ai::PreviewState::preview)preview->state_=ai::PreviewState::stale;ai_previews_.clear();
}
ai::RuntimeSafety Application::ai_safety() const {
    const auto state=engine_->state();return {state.playback==PlaybackState::playing,recording(),state.count_remaining!=0,workspace_==Workspace::live};
}
ai::Error Application::ai_receipt(const ai::ToolCall& call,const std::shared_ptr<const ai::Snapshot>& snapshot) const {
    if(!ai_permissions_.enabled || !snapshot || !snapshot->access_valid())return ai::Error::permission_denied;
    const auto at=ai_receipts_.find(call.request_id);
    if(at==ai_receipts_.end() || at->second.snapshot.lock()!=snapshot || at->second.policy!=ai_permission_revision_->load())return ai::Error::permission_denied;
    if(call.key!=snapshot->context.key || at->second.key!=call.key || call.key!=ai_key())return ai::Error::stale_context;
    if((ai::ara_action(call.tool)||(call.tool>=ai::ToolKind::list_ara_capabilities&&call.tool<=ai::ToolKind::get_ara_status))&&ai_selection_&&at->second.selection!=*ai_selection_)return ai::Error::stale_context;
    return ai::Error::none;
}
ai::PreparedTool Application::ai_propose(const ai::ToolCall& call,std::shared_ptr<const ai::Snapshot> snapshot){
    require_ai_owner();const auto error=ai_receipt(call,snapshot);if(error!=ai::Error::none)return {error,ai::Block::none,{}};
    const auto access=ai::authorize(ai_permissions_,call.tool,ai::Intent::suggest,ai_safety());if(!access.allowed())return {access.error,access.block,{}};
    if(const auto at=ai_operations_.find(call.operation_id);at!=ai_operations_.end()){
        if(at->second->call!=call)return {ai::Error::invalid_input,ai::Block::none,{}};
        return {ai::Error::none,ai::Block::none,at->second,true};
    }
    if(ai_operations_.size()>=128)return {ai::Error::busy,ai::Block::none,{}};
    auto result=ai::prepare_tool(call,services_.projects->state(),ai_key(),ai_permissions_,ai_permission_revision_->load(),ai_safety());
    if(result.value&&ai::ara_action(call.tool)){const auto valid=ai_ara_validate(call);if(valid!=ai::Error::none)return {valid,ai::Block::none,{}};}
    if(result.value)ai_operations_.emplace(call.operation_id,result.value);
    return result;
}
ai::Decision Application::ai_apply(const std::shared_ptr<const ai::ToolPlan>& plan){
    require_ai_owner();if(!plan)return {ai::Error::invalid_input,ai::Block::none};
    if(plan->policy_revision!=ai_permission_revision_->load())return {ai::Error::permission_denied,ai::Block::stale_policy};
    const auto at=ai_operations_.find(plan->call.operation_id);
    if(at==ai_operations_.end() || at->second!=plan)return {ai::Error::permission_denied,ai::Block::confirmation};
    if(plan->call.key!=ai_key())return {ai::Error::stale_context,ai::Block::none};
    // No model-controlled flags open these gates. Trusted preview/confirmation,
    // atomic Undo and MIDI application are subsequent #163/#164/#165 slices.
    return ai::authorize(ai_permissions_,plan->call.tool,ai::Intent::apply,ai_safety(),{});
}
ai::PreviewResult Application::build_ai_preview(const std::vector<std::shared_ptr<const ai::ToolPlan>>& plans){
    std::erase_if(ai_previews_,[](const auto& preview){return preview->state()!=ai::PreviewState::preview && preview.use_count()==1;});
    if(plans.empty()||plans.size()>8)return {ai::Error::invalid_input,{}};
    if(ai_previews_.size()>=8)return {ai::Error::busy,{}};
    if(std::any_of(plans.begin(),plans.end(),[](const auto& p){return p&&ai::ara_action(p->call.tool);}))return ai_ara_preview(plans);
    const auto before=services_.projects->state().project;std::shared_ptr<const ai::ProjectEdit> edit;std::vector<ai::Change> diff;std::size_t bytes{};
    std::set<std::pair<std::string,std::string>> fields;
    auto change=[&](Id id,std::string property,std::string oldValue,std::string newValue,std::string scope){if(!fields.emplace(id.value,property).second)return;bytes+=id.value.size()+property.size()+oldValue.size()+newValue.size()+scope.size();if(bytes>65536||diff.size()>=1024)throw std::runtime_error("AI preview exceeds diff budget");diff.push_back({std::move(id),std::move(property),std::move(oldValue),std::move(newValue),std::move(scope)});};
    try{std::vector<std::shared_ptr<const ICommand>> commands;for(const auto& plan:plans){if(!plan||!plan->command_)return {ai::Error::unsupported,{}};commands.push_back(plan->command_);}edit=std::make_shared<const ai::ProjectEdit>(before,commands);const auto& after=edit->after();
        for(const auto& marker:after->markers){const auto old=std::find_if(before->markers.begin(),before->markers.end(),[&](const auto& value){return value.id==marker.id;});
            const auto scope="Marker at tick "+std::to_string(marker.tick);
            if(old==before->markers.end()){change(marker.id,"marker.name","(absent)",marker.name,scope);change(marker.id,"marker.tick","(absent)",std::to_string(marker.tick),scope);}
            else if(old->name!=marker.name)change(marker.id,"marker.name",old->name,marker.name,scope);}
        for(const auto& plan:plans)if(plan->call.tool==ai::ToolKind::transpose_notes||plan->call.tool==ai::ToolKind::set_note_velocity){const auto& args=std::get<ai::MidiArgs>(plan->call.arguments);
            const auto oldClip=std::find_if(before->clips.begin(),before->clips.end(),[&](const auto& clip){return clip.id==args.clip;});const auto newClip=std::find_if(after->clips.begin(),after->clips.end(),[&](const auto& clip){return clip.id==args.clip;});
            for(const auto& id:args.notes){const auto old=std::find_if(oldClip->midi->notes.begin(),oldClip->midi->notes.end(),[&](const auto& note){return note.id==id;});const auto value=std::find_if(newClip->midi->notes.begin(),newClip->midi->notes.end(),[&](const auto& note){return note.id==id;});
                const auto first=std::max(old->start,oldClip->midi->source_offset),last=std::min(old->start+old->length,oldClip->midi->source_offset+oldClip->midi->length);
                const auto tick=oldClip->midi->start+first-oldClip->midi->source_offset;
                const auto scope="Clip "+oldClip->name+", note "+id.value+", visible ticks ["+std::to_string(tick)+", "+std::to_string(tick+last-first)+"), channel "+std::to_string(old->channel+1);
                if(old->pitch!=value->pitch)change(id,"note.pitch",std::to_string(old->pitch),std::to_string(value->pitch),scope);
                if(old->velocity!=value->velocity)change(id,"note.velocity",std::to_string(old->velocity),std::to_string(value->velocity),scope);}}
        if(std::any_of(plans.begin(),plans.end(),[](const auto& plan){return plan->call.tool==ai::ToolKind::midi_draft;})){
            auto noteValue=[](const auto& n){return "pitch "+std::to_string(n.pitch)+", velocity "+std::to_string(n.velocity)+", channel "+std::to_string(n.channel+1)+", source start "+std::to_string(n.start)+", duration "+std::to_string(n.length);};
            auto eventValue=[](const auto& e){return "CC "+std::to_string(e.data1)+", value "+std::to_string(e.data2)+", channel "+std::to_string(e.channel+1)+", source tick "+std::to_string(e.start);};
            for(const auto& clip:after->clips)if(clip.midi){const auto old=std::find_if(before->clips.begin(),before->clips.end(),[&](const auto& c){return c.id==clip.id;});if(old!=before->clips.end()&&*old==clip)continue;const MidiClip* previous=old==before->clips.end()?nullptr:&*old->midi;
                std::map<std::string,const MidiNote*> oldNotes,newNotes;std::map<std::string,const MidiChannelEvent*> oldEvents,newEvents;if(previous){for(const auto& n:previous->notes)oldNotes.emplace(n.id.value,&n);for(const auto& e:previous->events)oldEvents.emplace(e.id.value,&e);}for(const auto& n:clip.midi->notes)newNotes.emplace(n.id.value,&n);for(const auto& e:clip.midi->events)newEvents.emplace(e.id.value,&e);
                auto scope="MIDI clip "+clip.name+", target "+clip.id.value+", project ticks ["+std::to_string(clip.midi->start)+", "+std::to_string(clip.midi->start+clip.midi->length)+")";
                for(const auto& plan:plans)if(plan->call.tool==ai::ToolKind::midi_draft){const auto& a=std::get<ai::MidiDraftArgs>(plan->call.arguments);if(a.clip==clip.id||(!a.clip&&a.track==clip.track&&a.start==clip.midi->start))scope+="; "+std::string(a.mode==ai::MidiDraftMode::insert?"INSERT":a.mode==ai::MidiDraftMode::replace?"REPLACE":"EDIT")+" confirmed range ["+std::to_string(a.start)+", "+std::to_string(a.end)+")";}
                if(!previous)change(clip.id,"midi.clip","(absent)","Create on track "+clip.track.value,scope);
                for(const auto& n:clip.midi->notes){const auto at=oldNotes.find(n.id.value);if(at==oldNotes.end())change(n.id,"midi.note","(absent)",noteValue(n),scope);else if(*at->second!=n)change(n.id,"midi.note",noteValue(*at->second),noteValue(n),scope);}
                if(previous)for(const auto& n:previous->notes)if(!newNotes.contains(n.id.value))change(n.id,"midi.note",noteValue(n),"(removed)",scope);
                for(const auto& e:clip.midi->events){const auto at=oldEvents.find(e.id.value);if(at==oldEvents.end())change(e.id,"midi.cc","(absent)",eventValue(e),scope);else if(*at->second!=e)change(e.id,"midi.cc",eventValue(*at->second),eventValue(e),scope);}
                if(previous)for(const auto& e:previous->events)if(!newEvents.contains(e.id.value))change(e.id,"midi.cc",eventValue(e),"(removed)",scope);
            }
        }
    }catch(...){return {ai::Error::invalid_input,{}};}
    if(std::any_of(plans.begin(),plans.end(),[](const auto& plan){return plan->call.tool==ai::ToolKind::midi_draft||plan->call.tool==ai::ToolKind::transpose_notes||plan->call.tool==ai::ToolKind::set_note_velocity;}))try{const auto& candidate=*edit->after();audio::validate_voice_capacity(candidate.clips);validate_project_midi(candidate,smart_voicing_route());}catch(...){return {ai::Error::invalid_input,{}};}
    auto result=std::shared_ptr<ai::Preview>(new ai::Preview(ai_key(),ai_permission_revision_->load(),std::move(diff),plans,std::move(edit)));ai_previews_.push_back(result);return {ai::Error::none,std::move(result)};
}
ai::PreviewResult Application::ai_preview(const std::vector<std::shared_ptr<const ai::ToolPlan>>& plans){
    require_ai_owner();std::set<std::string> unique;for(const auto& plan:plans){if(!plan||!unique.insert(plan->call.operation_id).second)return {ai::Error::invalid_input,{}};
        const auto at=ai_operations_.find(plan->call.operation_id);if(at==ai_operations_.end()||at->second!=plan||plan->policy_revision!=ai_permission_revision_->load())return {ai::Error::permission_denied,{}};
        if(plan->call.key!=ai_key())return {ai::Error::stale_context,{}};
        const auto decision=ai::authorize(ai_permissions_,plan->call.tool,ai::Intent::suggest,ai_safety());if(!decision.allowed())return {decision.error,{}};}
    return build_ai_preview(plans);
}
ai::Decision Application::ai_preview_status(const std::shared_ptr<ai::Preview>& preview){
    require_ai_owner();if(!preview||std::find(ai_previews_.begin(),ai_previews_.end(),preview)==ai_previews_.end())return {ai::Error::permission_denied,ai::Block::preview};
    if(preview->policy_revision!=ai_permission_revision_->load()||preview->key!=ai_key()){if(preview->state_==ai::PreviewState::preview)preview->state_=ai::PreviewState::stale;return {ai::Error::stale_context,ai::Block::stale_policy};}
    if(preview->state_!=ai::PreviewState::preview||preview->changes.empty())return {ai::Error::invalid_input,ai::Block::preview};
    for(const auto& plan:preview->plans){if(ai_applied_operations_.contains({plan->call.request_id,plan->call.operation_id}))return {ai::Error::invalid_input,ai::Block::undo};auto decision=ai::authorize(ai_permissions_,plan->call.tool,ai::Intent::apply,ai_safety(),{true,true,true,true});if(!decision.allowed())return decision;
        if(ai::ara_action(plan->call.tool)){const auto valid=ai_ara_validate(plan->call);if(valid!=ai::Error::none){if(valid==ai::Error::stale_context)preview->state_=ai::PreviewState::stale;return {valid,ai::Block::none};}}
        if(plan->call.tool!=ai::ToolKind::add_marker&&plan->call.tool!=ai::ToolKind::rename_marker){const auto head=engine_->state();if(head.playback==PlaybackState::playing||head.loop||head.count_remaining)return {ai::Error::permission_denied,ai::Block::midi_playback};}}
    return {};
}
ai::PreviewResult Application::ai_rebuild_preview(const std::shared_ptr<ai::Preview>& preview){
    require_ai_owner();if(!preview||std::find(ai_previews_.begin(),ai_previews_.end(),preview)==ai_previews_.end())return {ai::Error::permission_denied,{}};
    if(preview->state_==ai::PreviewState::accepted||preview->state_==ai::PreviewState::rejected)return {ai::Error::invalid_input,{}};
    if(preview->policy_revision!=ai_permission_revision_->load()||preview->key.project!=ai_key().project||preview->key.session!=ai_key().session)return {ai::Error::permission_denied,{}};
    std::vector<std::shared_ptr<const ai::ToolPlan>> refreshed;for(const auto& plan:preview->plans){if(ai_applied_operations_.contains({plan->call.request_id,plan->call.operation_id}))return {ai::Error::invalid_input,{}};auto call=plan->call;call.key=ai_key();auto result=ai::prepare_tool(call,services_.projects->state(),ai_key(),ai_permissions_,ai_permission_revision_->load(),ai_safety());if(!result.value)return {result.error,{}};refreshed.push_back(result.value);}
    preview->state_=ai::PreviewState::stale;return build_ai_preview(refreshed);
}
void Application::ai_reject_preview(const std::shared_ptr<ai::Preview>& preview){require_ai_owner();if(preview&&std::find(ai_previews_.begin(),ai_previews_.end(),preview)!=ai_previews_.end()&&preview->state_!=ai::PreviewState::accepted)preview->state_=ai::PreviewState::rejected;}
ai::Decision Application::ai_accept_preview(const std::shared_ptr<ai::Preview>& preview){
    const auto decision=ai_preview_status(preview);if(!decision.allowed())return decision;
    try{if(ai_applied_operations_.size()+preview->plans.size()>1024)return {ai::Error::busy,ai::Block::undo};auto applied=ai_applied_operations_;for(const auto& plan:preview->plans)applied.emplace(plan->call.request_id,plan->call.operation_id);
        const bool midi=std::any_of(preview->plans.begin(),preview->plans.end(),[](const auto& p){return p->call.tool==ai::ToolKind::transpose_notes||p->call.tool==ai::ToolKind::set_note_velocity||p->call.tool==ai::ToolKind::midi_draft;});
        if(preview->plans.size()==1&&ai::ara_action(preview->plans.front()->call.tool))ai_ara_execute(preview->plans.front()->call);
        else if(midi)edit_timing(*preview->edit_->after(),preview->edit_.get(),{},true);else edit_metadata(*preview->edit_,true);
        ai_applied_operations_.swap(applied);preview->state_=ai::PreviewState::accepted;return {};}catch(...){preview->state_=ai::PreviewState::failed;return {ai::Error::backend_failure,ai::Block::none};}
}
ai::Page Application::ai_tool_query(const ai::ToolCall& call,std::shared_ptr<const ai::Snapshot> snapshot) const {
    require_ai_owner();ai::Page error;error.key=call.key;
    const auto receipt=ai_receipt(call,snapshot);if(receipt!=ai::Error::none){error.error=receipt;return error;}
    if(call.version!=1 || !call.request_id || call.operation_id.empty() || call.operation_id.size()>128 || !std::holds_alternative<ai::Query>(call.arguments)){error.error=ai::Error::invalid_input;return error;}
    const auto access=ai::authorize(ai_permissions_,call.tool,ai::Intent::read,ai_safety());if(!access.allowed()){error.error=access.error;return error;}
    const auto kind=std::get<ai::Query>(call.arguments).kind;
    if((call.tool==ai::ToolKind::list_ara_capabilities&&kind!=ai::QueryKind::ara_capabilities)||(call.tool==ai::ToolKind::query_ara_binding&&kind!=ai::QueryKind::ara_binding)||(call.tool==ai::ToolKind::get_ara_status&&kind!=ai::QueryKind::ara_status)){error.error=ai::Error::invalid_input;return error;}
    return ai_query(call.key,std::get<ai::Query>(call.arguments),snapshot->context.selection,{ai_permissions_.stored_plugin_parameters});
}
void Application::save_project(const std::filesystem::path& requested) {
    save_project_impl(requested,false);
}
std::filesystem::path Application::create_project_version(const std::filesystem::path& name) {
    require_not_playing();
    require(!path_.empty() && std::filesystem::is_regular_file(path_),"Save the project before creating a version");
    require(!wav_import_status_.busy,"Wait for audio import to finish before creating a version");
    require(!name.empty() && name==name.filename() && name!="." && name!="..","Enter a version filename, not a path");
    auto filename=name;
    auto extension=filename.extension().wstring();
    std::transform(extension.begin(),extension.end(),extension.begin(),[](wchar_t c){return static_cast<wchar_t>(c>=L'A'&&c<=L'Z'?c+L'a'-L'A':c);});
    if(extension!=L".mrsproject")filename+=L".mrsproject";
    const auto stem=filename.stem().wstring();
    require(!stem.empty() && stem.size()<=180 && stem.front()!=L' ' && stem.back()!=L' ' && stem.back()!=L'.',
        "Enter a valid version name");
    require(std::none_of(stem.begin(),stem.end(),[](wchar_t c){return c<32 || std::wstring_view(LR"bad(<>:"/\|?*)bad").find(c)!=std::wstring_view::npos;}),
        "Version name contains an invalid filename character");
    auto reserved=stem.substr(0,stem.find(L'.'));
    std::transform(reserved.begin(),reserved.end(),reserved.begin(),[](wchar_t c){return static_cast<wchar_t>(c>=L'a'&&c<=L'z'?c-L'a'+L'A':c);});
    require(reserved!=L"CON"&&reserved!=L"PRN"&&reserved!=L"AUX"&&reserved!=L"NUL"&&
            !(reserved.size()==4&&(reserved.starts_with(L"COM")||reserved.starts_with(L"LPT"))&&reserved[3]>=L'1'&&reserved[3]<=L'9'),
            "Version name is reserved by the operating system");
    const auto destination=path_.parent_path()/filename;
    const auto available=[](const std::filesystem::path& p){
        return std::filesystem::symlink_status(p).type()==std::filesystem::file_type::not_found;
    };
    auto backup=destination;backup+=L".bak";auto recovery=destination;recovery+=L".autosave";
    auto thumbnail=destination;thumbnail+=L".arrange.png";auto assets=destination;assets.replace_extension(L".assets");
    require(available(destination)&&available(backup)&&available(recovery)&&available(thumbnail)&&available(assets),
        "A version or its saved data already exists; choose another name");
    save_project_impl(destination,true);
    return destination;
}
void Application::save_project_impl(const std::filesystem::path& requested,bool new_version) {
    poll_reverbs();
    finish_controls(true);
    require_not_recording();require(!automation_take_pending(),"Stop the automation take before saving the project");
    const auto path = std::filesystem::absolute(requested).lexically_normal();
    require(!path.filename().empty(),"choose a project filename");
#ifdef MRS_HAS_ARA
    if(ara_){if(ara_->poll())unsaved_=true;(void)ara_->save_bindings();}
#endif
    auto document = snapshot();
    const auto timingState=services_.projects->state().project;
    if(tempo_result_&&tempo_origin_->time!=timingState->time&&
       tempo_edit::matches(*tempo_result_,*timingState,tempo_follow_))
        document.extensions.push_back({"TMOR",tempo_edit::encode_origin(*tempo_origin_,tempo_follow_)});
    capture_insert_state(document.project);
    if(new_version){document.project.id=new_id();document.project.title=utf8(path.stem());}
    // Validate identity BEFORE adding content to an existing project directory.
    if (std::filesystem::exists(path)) {
        require(!new_version,"Version already exists; choose another name");
        const auto previous = persistence::load_project(path);
        require(previous.project.id == document.project.id && previous.generation <= document.generation,"project identity/generation mismatch");
    }
    const auto root = path.parent_path();
    const bool relocating = !asset_root_.empty() && root != asset_root_;
    const auto resolve = [&](const std::string& key) {
        if (const auto found = owned_media_.find(key); found != owned_media_.end()) return found->second;
        auto source = std::filesystem::path(std::u8string(key.begin(),key.end()));
        return source.is_absolute() ? source : asset_root_/source;
    };
    auto source_project=services_.projects->state().project;
    PruneMissingSeparation cleanup;
    const auto absent=[&](const SeparationFile& file){
        const auto source=resolve(file.source);std::error_code error;
        const bool exists=std::filesystem::exists(source,error);
        if(error)throw std::filesystem::filesystem_error("Cannot inspect separation asset",source,error);
        return !exists;
    };
    for(const auto& result:source_project->separation_results)
        if(absent(result.manifest)||std::any_of(result.stems.begin(),result.stems.end(),absent))cleanup.ids.push_back(result.id);
    std::unique_ptr<IProjectTransaction> cleanup_transaction;
    if(!cleanup.ids.empty()){
        auto candidate=*source_project;cleanup.apply(candidate);candidate.validate();
        source_project=std::make_shared<const Project>(std::move(candidate));
        cleanup.apply(document.project);
        require(document.generation<std::numeric_limits<std::uint64_t>::max(),"generation overflow");++document.generation;
        // Allocate the complete Undo transaction now; publish only after the
        // archive has been saved successfully. Failure leaves the menu intact.
        if(!new_version){
            cleanup_transaction=services_.projects->prepare_transaction(&cleanup);
            require(cleanup_transaction!=nullptr,"Project store cannot stage missing-result cleanup");
        }
    }
    std::set<std::string> keys, current;
    const auto require_clip_source=[&](const Clip& clip){if(!clip.midi&&clip.source!="mrs:demo-tone"){keys.insert(clip.source);current.insert(clip.source);}};
    for(const auto& clip:source_project->clips)require_clip_source(clip);
    for(const auto& frozen:source_project->instrument_freezes)for(const auto& clip:frozen.originals)require_clip_source(clip);
    for(const auto& b:source_project->ara_bindings)if(b.source!="mrs:demo-tone")keys.insert(b.source);
    for (const auto& [key,value] : assets_) { (void)value; if (key != "mrs:demo-tone") keys.insert(key); }
    for(const auto& result:source_project->separation_results){
        keys.insert(result.source);keys.insert(result.manifest.source);current.insert(result.manifest.source);
        for(const auto& file:result.stems){keys.insert(file.source);current.insert(file.source);}
    }
    for(const auto& [key,value]:separation_files_){(void)value;keys.insert(key);}

    bool needs_copy = relocating;
    for (const auto& key : keys) {
        const auto relative = resolve(key).lexically_normal().lexically_relative(root/"Media");
        if (!separation_files_.contains(key)&&(relative.empty() || relative.is_absolute() || *relative.begin() == "..")) needs_copy = true;
    }
    if (needs_copy) require_not_playing(); // media/Save As rebuilds need quiescent callbacks
    MediaCopy copies(root);
    if (relocating) { copies.content(asset_root_,"Media"); copies.content(asset_root_,"Mixdown"); }
    std::map<std::string,std::filesystem::path> owned;
    for (const auto& key : keys) {
        const auto source = resolve(key);
        const bool ara_source=std::any_of(source_project->ara_bindings.begin(),source_project->ara_bindings.end(),[&](const auto& b){return b.source==key;});
        if (!std::filesystem::exists(source)&&(!current.contains(key)||ara_source)) continue; // preserve missing ARA/Undo references
        if(const auto retained=separation_files_.find(key);retained!=separation_files_.end()){
            const auto& item=retained->second;
            const auto name=item.file.role=="manifest"?std::string("manifest.json"):[&]{auto name=item.file.role;std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});return name+".wav";}();
            auto folder=path.stem();folder+=".assets";
            owned[key]=copies.verified(source,folder/"separation"/item.result.value/name,item.file.sha256);
        }else owned[key] = copies.media(source);
    }
    // snapshot() has already normalized references for the old root; use
    // the live keys to look up the media that was copied to the new root.
    const auto relocate_clips=[&](std::vector<Clip>& saved,const std::vector<Clip>& live){
        for(std::size_t i=0;i<saved.size();++i){
            const auto& key=live[i].source;
            if(live[i].midi||key=="mrs:demo-tone")continue;
            const auto at=owned.find(key);
            saved[i].source=at!=owned.end()?media_ref(at->second.lexically_relative(root)):utf8(resolve(key));
        }
    };
    relocate_clips(document.project.clips,source_project->clips);
    for(std::size_t i=0;i<document.project.instrument_freezes.size();++i)
        relocate_clips(document.project.instrument_freezes[i].originals,source_project->instrument_freezes[i].originals);
    for(std::size_t i=0;i<document.project.separation_results.size();++i){
        auto& saved=document.project.separation_results[i];const auto& live=source_project->separation_results[i];
        const auto reference=[&](std::string& target,const std::string& key){const auto at=owned.find(key);target=at==owned.end()?utf8(resolve(key)):media_ref(at->second.lexically_relative(root));};
        reference(saved.source,live.source);reference(saved.manifest.source,live.manifest.source);
        for(std::size_t j=0;j<saved.stems.size();++j)reference(saved.stems[j].source,live.stems[j].source);
    }
    for(auto& b:document.project.ara_bindings){const auto& bindings=source_project->ara_bindings;const auto original=std::find_if(bindings.begin(),bindings.end(),[&](const auto& item){return item.persistent_id==b.persistent_id;});
        if(original!=bindings.end()){if(original->source=="mrs:demo-tone"){b.source=original->source;continue;}const auto at=owned.find(original->source);b.source=at!=owned.end()?media_ref(at->second.lexically_relative(root)):utf8(resolve(original->source));}}
    document.validate();
    if (copies.copied()) require_not_playing();
    std::map<std::string,std::filesystem::path> old_pitch_paths;
    for(const auto& clip:source_project->clips)
        if(!clip.midi&&clip.pitch)
            old_pitch_paths.try_emplace(clip.source,
                std::filesystem::absolute(resolve(clip.source)).lexically_normal());
    if(new_version){
        // Unlike Save As, publish exclusively; the old session/archive remains
        // intact until the caller opens the new identity. MediaCopy reuses shared Media.
        persistence::create_project(path,document);copies.commit();return;
    }
    persistence::save_project(path,document); copies.commit();
    path_ = path; asset_root_ = root; owned_media_ = std::move(owned);
    // Runtime keys/Undo are stable; move only their physical disk backing.
    if (copies.copied()) {
        for (auto& [key,cached] : assets_) if (cached.data->file) {
            const auto found = owned_media_.find(key); if (found == owned_media_.end()) continue;
            auto data = *cached.data; auto file = std::make_shared<audio::WavFile>(*data.file); file->path = found->second; data.file = std::move(file);
            *cached.cancel = true; cached.pending = {}; // cancelled worker stops before the old source can be retired
            cached.cancel = std::make_shared<std::atomic<bool>>(false);
            cached.data = std::make_shared<const audio::AudioData>(std::move(data));
#ifdef MRS_HAS_ARA
            if(ara_)ara_->relocate_source(key,cached.data);
#endif
            if (!cached.peaks) cached.pending = std::async(std::launch::async,[data=cached.data,cancel=cached.cancel] { return audio::Waveform(*data,cancel); });
        }
    }
    const bool pitch_relocated=relocate_pitch_sources(old_pitch_paths);
    if(copies.copied()||pitch_relocated){
        const bool retain=insert_runtime_.contains(std::string{})&&std::all_of(document.project.tracks.begin(),document.project.tracks.end(),[&](const auto& t){return t.kind==TrackKind::midi||insert_runtime_.contains(t.id.value);});
        rebuild_audio(retain); // retain prepared processors; bootstrap an empty offline graph if needed
    }
    if(cleanup_transaction){cleanup_transaction->commit();cleanup_transaction->finish();}
    saved_project_revision_ = services_.projects->state().revision;
    saved_graph_revision_ = graphs_->state().revision; unsaved_ = false;
}
bool Application::dirty() const {
    return unsaved_ || services_.projects->state().revision != saved_project_revision_ || graphs_->state().revision != saved_graph_revision_;
}
void Application::rename_track(const Id& id, std::string name) {
    require_not_recording();
    require(!name.empty() && name.size() <= 4096,"enter a track name");
    services_.projects->execute(RenameTrack{id,std::move(name)});
}
void Application::require_not_recording() const {
    require(!export_active(),"Audio export in progress");
    require(!recording(),"End recording before changing project, files or device");
}
void Application::sync_arm() {
    const auto p=services_.projects->state().project;
    std::erase_if(armed_tracks_,[&](const auto& id) { return std::none_of(p->tracks.begin(),p->tracks.end(),[&](const auto& t) { return t.id == id && (t.kind == TrackKind::audio||t.kind==TrackKind::instrument); }); });
    armed_=armed_tracks_.empty() ? std::nullopt : std::optional<Id>{armed_tracks_.front()};
}
void Application::require_not_playing() const {
    require_not_recording();
    require(engine_->state().playback != PlaybackState::playing,"Pause or stop playback before changing tracks or importing audio");
}
void Application::new_project(std::uint32_t rate, std::string title) {
    require_not_recording();
    auto d = foundation_demo(); d.project.id = new_id(); d.project.title = std::move(title);
    d.project.sample_rate = rate; d.project.time = TimeMap{}; d.project.tracks.clear(); d.project.clips.clear();
    d.project.chords.clear(); d.project.sections.clear(); d.project.markers.clear(); d.mixer.clear(); d.live_notes.clear();
    d.validate(); replace(std::move(d)); path_.clear(); asset_root_.clear();
}
void Application::cache_asset(std::string source, std::shared_ptr<const audio::AudioData> data) {
    if (assets_.contains(source)) return;
    require(assets_.size() < 128,"retained source limit reached (128); start a new project to release Undo media");
    std::size_t bytes = data->samples.size()*sizeof(float);
    for (const auto& [key,cached] : assets_) { (void)key; bytes += cached.data->samples.size()*sizeof(float); }
    require(bytes <= 512*1024*1024,"project preload/cache exceeds 512 MiB");
    CachedAsset value; value.data = data;
    value.pending = std::async(std::launch::async,[data,cancel = value.cancel] { return audio::Waveform(*data,cancel); });
    assets_.emplace(std::move(source),std::move(value));
}
std::shared_ptr<const audio::AudioData> Application::asset(const std::string& source) {
    if (const auto it = assets_.find(source); it != assets_.end()) return it->second.data;
    audio::AudioData data;
    if (source == "mrs:demo-tone") data = audio::sine_fixture(document_.project.sample_rate,2,32*static_cast<Sample>(document_.project.sample_rate),220);
    else {
        require(!source.empty(),"clip has no audio source");
        auto path = std::filesystem::path(std::u8string(source.begin(),source.end()));
        if (const auto owned = owned_media_.find(source); owned != owned_media_.end()) path = owned->second;
        else if (path.is_relative()) path = asset_root_ / path;
        data = audio::open_wav(path);
    }
    auto ptr = std::make_shared<const audio::AudioData>(std::move(data)); cache_asset(source,ptr); return ptr;
}
void Application::prepare_waveforms() {
    const auto project=services_.projects->state().project;
    for (const auto& clip : project->clips) if(!clip.midi)try{(void)asset(clip.source);}catch(const std::exception& e){if(std::none_of(project->ara_bindings.begin(),project->ara_bindings.end(),[&](const auto& b){return b.source==clip.source;}))throw;waveform_error_=e.what();}
}
const audio::Waveform* Application::waveform(std::string_view source) const {
    const auto it = assets_.find(std::string(source));
    return it != assets_.end() && it->second.peaks ? &*it->second.peaks : nullptr;
}
namespace {
std::vector<int> track_inputs(const Track& track, const std::vector<int>& defaults) {
    if (track.input == -1) return {};
    if (track.input == -2) return defaults.empty() ? std::vector<int>{} : std::vector<int>{defaults.front()};
    return track.input_stereo ? std::vector<int>{track.input,track.input+1} : std::vector<int>{track.input};
}
}
std::vector<int> Application::selected_inputs(const Project& p) const { return selected_inputs(p,default_inputs_); }
std::vector<int> Application::selected_inputs(const Project& p, const std::vector<int>& defaults) const {
    std::vector<int> result; bool assigned{};
    for (const auto& track : p.tracks) if (track.kind == TrackKind::audio && (track_armed(track.id) || track.input_monitor)) {
        assigned=true; for (const auto c : track_inputs(track,defaults)) if (std::find(result.begin(),result.end(),c) == result.end()) result.push_back(c);
    }
    return assigned ? result : defaults;
}
bool Application::track_armed(const Id& id) const { return std::find(armed_tracks_.begin(),armed_tracks_.end(),id) != armed_tracks_.end(); }
bool Application::stereo_track(const Id& id) const {
    const auto p=services_.projects->state().project;
    for (const auto& t : p->tracks) if (t.id == id && (t.input_stereo || t.kind == TrackKind::bus || t.kind == TrackKind::instrument)) return true;
    for (const auto& clip : p->clips) if (clip.track == id) { const auto found=assets_.find(clip.source); if (found != assets_.end() && found->second.data->channels > 1) return true; }
    return false;
}
std::vector<std::string> Application::input_names() { return device_info_ ? device_info_->inputs : std::vector<std::string>{}; }
std::vector<std::string> Application::output_names() const { return device_info_ ? device_info_->outputs : std::vector<std::string>{}; }
std::vector<int> Application::active_outputs() const { return device_config_ ? device_config_->outputs : std::vector<int>{}; }
void Application::validate_hardware(const Project& p, const audio::DeviceConfig& c) const {
    if(c.outputs.size()<2)require(std::none_of(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.kind==TrackKind::audio&&p.freeze_for(t.id);}),
                                 "Frozen audio tracks require stereo output; unfreeze before switching to mono");
    const auto route = [&](const std::vector<int>& outputs, const std::string& owner) {
        for (const auto channel : outputs) if (std::find(c.outputs.begin(),c.outputs.end(),channel) == c.outputs.end())
            throw std::invalid_argument(owner+": physical output "+std::to_string(channel+1)+" is not active; enable it in Audio settings");
    };
    route(p.master_outputs,"Master"); for (const auto& track : p.tracks) route(track.hardware_outputs,track.name);
}
void Application::set_hardware_output(std::optional<Id> track, std::vector<int> outputs) { edit(SetHardwareOutput{std::move(track),std::move(outputs)}); }
void Application::set_live_hardware_output(const Id& track,std::vector<int> outputs) {
    require_not_playing();require_not_recording();
    require(workspace_==Workspace::live&&device_&&device_config_,"Connect the intended Live audio device first");
    require(cancel_staged_playback(),"Finish the pending Playback transition first");
    const auto before=services_.projects->state().project;
    const auto at=std::find_if(before->tracks.begin(),before->tracks.end(),[&](const auto& row){return row.id==track;});
    require(at!=before->tracks.end(),"Live channel Core track is missing");
    if(at->hardware_outputs==outputs)return;
    SetHardwareOutput command{track,std::move(outputs)};
    auto candidate=*before;command.apply(candidate);candidate.validate();validate_hardware(candidate,*device_config_);
    auto transaction=services_.projects->prepare_transaction(&command);
    require(static_cast<bool>(transaction),"Live route transaction is empty");
    const auto config=*device_config_;
    device_->stop();engine_->quiesce();
    const auto head=engine_->state();auto rollback=engine_->stopped_graph();
    rollback.master_gain=before->master_gain;
    std::size_t index=0;
    for(const auto& row:before->tracks)if(row.kind!=TrackKind::midi){
        rollback.mixer[index]=row.mix;rollback.input_monitoring[index]=row.input_monitor;rollback.midi_monitor[index]=row.midi_monitor;
        for(std::size_t j=0;j<row.sends.size();++j){rollback.sends[index][j].bypass=row.sends[j].bypass;rollback.sends[index][j].gain=row.sends[j].bypass?0.f:row.sends[j].gain;}
        ++index;
    }
    auto oldRuntime=insert_runtime_;auto oldMixer=mixer_tracks_;auto oldPrepared=prepared_;const auto oldApplied=applied_mix_revision_;
    try {
        preparing_project_=&candidate;auto graph=render(config,true);preparing_project_=nullptr;
        // Reprepare resets MIDI ingress bookkeeping. Release held notes in
        // every retained instrument before that reset, as rebuild_audio does.
        for(const auto& row:candidate.tracks)if(row.kind==TrackKind::instrument){
            const auto& runtime=insert_runtime_.at(row.id.value);if(runtime.graph)runtime.graph->panic();
        }
        engine_->prepare({config.sample_rate,static_cast<std::uint32_t>(config.inputs.size()),static_cast<std::uint32_t>(config.outputs.size()),8192,config.buffer_frames,config.processing_workers},std::move(graph),head);
        transaction->commit();device_->start();transaction->finish();
    }catch(...){
        const auto error=std::current_exception();preparing_project_=nullptr;transaction->rollback();
        try{
            device_->stop();engine_->quiesce();insert_runtime_=std::move(oldRuntime);mixer_tracks_=std::move(oldMixer);prepared_=std::move(oldPrepared);applied_mix_revision_=oldApplied;
            engine_->prepare({config.sample_rate,static_cast<std::uint32_t>(config.inputs.size()),static_cast<std::uint32_t>(config.outputs.size()),8192,config.buffer_frames,config.processing_workers},std::move(rollback),head);
            device_->start();
        }catch(...){disconnect();throw std::runtime_error("Route rolled back; audio could not restart");}
        std::rethrow_exception(error);
    }
    applied_mix_revision_=services_.projects->state().revision;poll();
}
namespace {
// Full bypass alters PDC, but like a permutation can reuse every prepared processor.
bool serial_pdc_edit(const std::vector<NativeInsert>& old,const std::vector<NativeInsert>& next){
    if(old.size()!=next.size())return false;
    bool changed=false;
    for(std::size_t i=0;i<old.size();++i){
        if(old[i]==next[i])continue;
        if(old[i].full_bypass==next[i].full_bypass)return false;
        auto fx=old[i];
        fx.bypass=next[i].bypass;
        fx.full_bypass=next[i].full_bypass;
        if(fx!=next[i])return false;
        changed=true;
    }
    return changed;
}
bool insert_order_only(Project before,const Project& after){
    const auto permutation=[](const auto& a,const auto& b){return serial_pdc_edit(a,b)||(a.size()==b.size()&&std::all_of(a.begin(),a.end(),[&](const auto& fx){return std::find(b.begin(),b.end(),fx)!=b.end();}));};
    if(!permutation(before.master_inserts,after.master_inserts)||before.tracks.size()!=after.tracks.size())return false;
    before.master_inserts=after.master_inserts;
    for(std::size_t i=0;i<before.tracks.size();++i){if(!permutation(before.tracks[i].inserts,after.tracks[i].inserts))return false;before.tracks[i].inserts=after.tracks[i].inserts;}
    return before==after;
}
bool parameter_only(const std::vector<NativeInsert>& before,const std::vector<NativeInsert>& after){
    if(before.size()!=after.size())return false;
    for(std::size_t i=0;i<before.size();++i){auto a=before[i],b=after[i];a.gain=b.gain;a.frequency=b.frequency;a.q=b.q;a.bands=b.bands;a.ir.mix=b.ir.mix;a.ir.low_cut=b.ir.low_cut;a.ir.high_cut=b.ir.high_cut;a.ir.invert=b.ir.invert;
        // The native-only bounded rack is preprepared inside the Rig processor.
        // Its complete ordered snapshot travels through the host parameter batch.
        if(a.kind==InsertKind::rig)a.rig=b.rig;
        a.preset_name=b.preset_name; // Host provenance never changes processor structure.
        if(wav_core(a.kind)){a.cab_metadata=b.cab_metadata;a.cab_collection_id=b.cab_collection_id;a.cab_variant_id=b.cab_variant_id;}
        a.reverb.pre_delay=b.reverb.pre_delay;a.reverb.tone=b.reverb.tone;a.reverb.mix=b.reverb.mix;
        a.reverb.gate_enabled=b.reverb.gate_enabled;a.reverb.gate_threshold=b.reverb.gate_threshold;
        // Native EQ/gain/filter parameters and bypass may change without rebuilding.
        a.bypass=b.bypass;if(a.kind==InsertKind::vst3||a.kind==InsertKind::mr_strip)a.parameters=b.parameters;
        if(a!=b)return false;
    }return true;
}
const std::vector<NativeInsert>& insert_chain(const Project& p,const std::optional<Id>& track){if(!track)return p.master_inserts;for(const auto& t:p.tracks)if(t.id==track)return t.inserts;throw std::invalid_argument("unknown insert track");}
void capture_vst_settings(std::vector<NativeInsert>& effects,const processing::GraphState& captured) {
    for(auto& fx:effects)if(fx.kind==InsertKind::vst3) {
        const auto node=std::find_if(captured.nodes.begin(),captured.nodes.end(),[&](const auto& n){return n.id==fx.id&&n.processor_id==fx.plugin_path&&n.plugin.class_id==fx.class_id;});
        require(node!=captured.nodes.end(),"Captured Sub-patch slot does not match its runtime");
        fx.component_state=node->plugin.component;fx.controller_state=node->plugin.controller;
        fx.parameters.clear();
    }
}
bool insert_parameters_only(Project before,const Project& after){
    if(!parameter_only(before.master_inserts,after.master_inserts)||before.tracks.size()!=after.tracks.size())return false;
    before.master_inserts=after.master_inserts;for(std::size_t i=0;i<before.tracks.size();++i){if(!parameter_only(before.tracks[i].inserts,after.tracks[i].inserts))return false;before.tracks[i].inserts=after.tracks[i].inserts;}
    return before==after;
}
}
void Application::publish_inserts(){for(auto& [key,r]:insert_runtime_){(void)key;if(r.pending && r.graph && r.graph->enqueue_parameters(*r.pending))r.pending.reset();}}
void Application::stop_reverb_loaders(){for(auto& r:reverb_runtime_)r.loader->shutdown();reverb_runtime_.clear();}
void Application::set_cab_root(std::filesystem::path root,std::string manifest){
    cab_root_=std::move(root);cab_library_->scan(cab_root_,"cab-user-library",manifest.empty()?*cab_library_->snapshot():audio::deserialize_cab_manifest(manifest));
    const auto project=services_.projects->state().project;
    for(auto& r:reverb_runtime_)for(const auto& fx:insert_chain(*project,r.track))if(fx.id==r.slot&&wav_core(fx.kind)){r.loader->cancel();if(!fx.reverb.first.digest.empty())r.loader->restore(fx.reverb,cab_root_);}
}
void Application::map_cab_assets(std::optional<Id> track,const Id& slot,const std::vector<std::string>& paths,const std::map<std::string,std::string>& metadata,std::string suffix){
    auto catalog=*cab_library_->snapshot();require(!catalog.collection_id.empty()&&!catalog.root.empty(),"Choose a scanned collection first");
    require(catalog.root==std::filesystem::absolute(cab_root_),"Collection changed; wait for its scan before mapping");
    audio::map_cab_assets(catalog,paths,metadata,suffix);
    auto effects=insert_chain(*services_.projects->state().project,track);
    auto fx=std::find_if(effects.begin(),effects.end(),[&](const auto& f){return f.id==slot&&wav_core(f.kind);});
    require(fx!=effects.end(),"Unknown MR Cab insert");
    auto relative=fx->reverb.first.relative;
    if(auto loader=reverb_loader(track,slot)){const auto s=loader->snapshot();if(s->active){const auto p=s->active->first.relative.generic_u8string();relative={p.begin(),p.end()};}}
    if(std::find(paths.begin(),paths.end(),relative)!=paths.end())for(const auto& a:catalog.assets)if(a.relative==relative&&a.digest==fx->reverb.first.digest){
        fx->cab_metadata=audio::cab_asset_metadata(a);fx->cab_variant_id=a.variant_id;fx->cab_collection_id=catalog.collection_id;
        fx->validate();break;
    }
    cab_library_->publish_mapping(std::move(catalog));
    if(effects!=insert_chain(*services_.projects->state().project,track)){set_inserts(track,std::move(effects));unsaved_=true;}
}
void Application::set_reverb_root(std::filesystem::path root){
    if(reverb_library_->snapshot()->root!=root)reverb_library_->set_root(root);
    const auto project=services_.projects->state().project;
    for(auto& r:reverb_runtime_){const auto status=r.loader->snapshot();if(!status->active){
        for(const auto& fx:insert_chain(*project,r.track))if(fx.id==r.slot&&fx.kind==InsertKind::reverb&&!fx.reverb.first.digest.empty())r.loader->restore(fx.reverb,root);}}
}
std::shared_ptr<audio::ReverbLoader> Application::reverb_loader(std::optional<Id> track,const Id& slot,bool ensure){
    if(ensure&&!device_)start_empty_clock(true);
    for(auto& r:reverb_runtime_)if(r.track==track&&r.slot==slot)return r.loader;
    if(ensure){require_not_playing();rebuild_audio();for(auto& r:reverb_runtime_)if(r.track==track&&r.slot==slot)return r.loader;}
    if(ensure)throw std::invalid_argument("MR Reverb instance is not prepared");
    return {};
}
void Application::poll_reverbs(){
    for(auto& r:reverb_runtime_){const auto status=r.loader->snapshot();
        if(r.tone&&(status->revision!=r.tone->revision||status->phase==audio::ReverbLoadPhase::error||status->phase==audio::ReverbLoadPhase::missing))r.tone.reset();
        // A newer request can already be Loading while the previous completed
        // kernel still needs acknowledgement with transport stopped.
        if(!status->active||status->active_revision==r.observed)continue;
        if(device_&&!recording()&&engine_->state().playback!=PlaybackState::playing){device_->stop();try{r.loader->activate_quiescent();device_->start();}catch(...){device_->start();throw;}}
        r.observed=status->active_revision;
        auto effects=insert_chain(*services_.projects->state().project,r.track);
        auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& fx){return fx.id==r.slot;});if(at==effects.end())continue;
        auto selected=audio::reverb_selection_state(*status->active,at->reverb);
        // Restoring the same verified content may resolve a new root. It must not
        // add a history entry or overwrite the durable original fallback paths.
        const bool tone=r.tone&&r.tone->revision==status->active_revision;
        if(!tone&&selected.first.digest==at->reverb.first.digest&&selected.second.digest==at->reverb.second.digest)continue;
        const auto before=*at;
        const auto rigPreset=tone?r.tone->rig:std::nullopt;
        if(rigPreset){const auto id=at->id;*at=*rigPreset;at->id=id;}
        if(tone){at->cab_metadata=r.tone->metadata;if(!rigPreset){at->cab_collection_id="tone-library";at->cab_variant_id=r.tone->asset;}r.tone.reset();}
        else if(wav_core(at->kind)){
            const auto catalog=cab_library_->snapshot();at->cab_metadata={{"ir_role","unknown"}};
            const auto p=status->active->first.relative.generic_u8string();const std::string relative(p.begin(),p.end());
            for(const auto& a:catalog->assets)if(a.relative==relative&&a.digest==selected.first.digest){at->cab_collection_id=catalog->collection_id;at->cab_variant_id=a.variant_id;at->cab_metadata=audio::cab_asset_metadata(a);break;}
        }
        at->reverb=rigPreset?rigPreset->reverb:std::move(selected);if(*at!=before){
            if(rigPreset){auto runtime=insert_runtime_.find(r.track?r.track->value:std::string{});if(runtime!=insert_runtime_.end())runtime->second.pending=processing::insert_graph(effects);}
            services_.projects->execute(SetInserts{r.track,std::move(effects)});publish_inserts();unsaved_=true;}
    }
}
bool Application::model_load_pending(std::optional<Id> track,const Id& slot)const{for(const auto& runtime:reverb_runtime_)if(runtime.track==track&&runtime.slot==slot)return runtime.tone.has_value();return false;}
std::array<float,2> Application::rig_levels(std::optional<Id> track,const Id& slot)const{
    const auto at=insert_runtime_.find(track?track->value:std::string{});return at!=insert_runtime_.end()&&at->second.graph?at->second.graph->reverb_levels(slot):std::array<float,2>{};
}
void Application::select_rig_preset(std::optional<Id> track,const Id& slot,const RigPreset& preset){
    preset.validate();const auto chain=insert_chain(*services_.projects->state().project,track);
    const auto target=std::find_if(chain.begin(),chain.end(),[&](const auto& fx){return fx.id==slot&&fx.kind==InsertKind::rig;});require(target!=chain.end(),"Rig insert no longer exists");
    auto runtime=std::find_if(reverb_runtime_.begin(),reverb_runtime_.end(),[&](const auto& r){return r.track==track&&r.slot==slot;});require(runtime!=reverb_runtime_.end(),"Rig is not prepared");
    const auto& fx=preset.state;runtime->loader->restore(fx.reverb,cab_root_);
    const auto value=[&](const char* key){const auto at=fx.cab_metadata.find(key);return at==fx.cab_metadata.end()?std::string{}:at->second;};
    runtime->tone=ToneRequest{runtime->loader->snapshot()->revision,fx.cab_metadata,fx.cab_variant_id,value("tone_model_id"),fx};
}
void Application::select_tone_model(std::optional<Id> track,const Id& slot,const audio::ToneModel& model,const audio::SourceAsset& source){
    require(model.kind==audio::ToneKind::wav_ir,"NAM runtime is not available");
    require(std::find(model.sources.begin(),model.sources.end(),source.id)!=model.sources.end(),"Source does not belong to model");
    auto selectedModel=model;selectedModel.sources={source.id};audio::ToneLibrary{{source},{selectedModel}}.validate();
    auto at=std::find_if(reverb_runtime_.begin(),reverb_runtime_.end(),[&](const auto& r){return r.track==track&&r.slot==slot;});
    require(at!=reverb_runtime_.end(),"Model insert is not prepared");
    const auto chain=insert_chain(*services_.projects->state().project,track);const auto fx=std::find_if(chain.begin(),chain.end(),[&](const auto& n){return n.id==slot;});require(fx!=chain.end()&&wav_core(fx->kind),"Model selection requires WAV core");
    auto role=model.role=="cabinet_only"?"cabinet":model.role;
    auto metadata=std::map<std::string,std::string>{{"ir_role",role},{"tone_model_id",model.id},{"tone_model_title",model.title},{"source_asset_id",source.id},{"amp_make",model.maker},{"capture_variant",model.variant},{"provenance",model.provenance},{"capture_notes",model.notes}};
    validate_cab_metadata(metadata);at->loader->restore(audio::tone_source_state(source,model.title),std::filesystem::path(std::u8string(source.root.begin(),source.root.end())));
    at->tone=ToneRequest{at->loader->snapshot()->revision,std::move(metadata),source.id,model.id,std::nullopt};
}
std::optional<AutomationKey> Application::last_touched(const Id& track) const {
    const auto p=services_.projects->state().project;
    const auto t=std::ranges::find(p->tracks,track,&Track::id);
    if(t==p->tracks.end())return {};
    std::optional<AutomationKey> result;
    std::uint64_t latest{};
    if(const auto touch=parameter_touches_.find(track.value);touch!=parameter_touches_.end()){
        latest=touch->second.first;result=touch->second.second;
    }
    const auto runtime=insert_runtime_.find(track.value);
    if(runtime!=insert_runtime_.end()&&runtime->second.graph)for(const auto& insert:t->inserts){
        const auto stamp=runtime->second.graph->last_touch(insert.id);
        if(stamp>latest){latest=stamp;result=AutomationKey{TrackAutomationTarget::plugin,insert.id,static_cast<std::uint32_t>(stamp)};}
    }
    return result;
}
void Application::preview_inserts(std::optional<Id> track,const std::vector<NativeInsert>& inserts){
    const auto p=services_.projects->state().project;require(parameter_only(insert_chain(*p,track),inserts),"Pause/Stop to change insert structure");
    if(track&&capture_insert_automation(*track,inserts,false))return;
    const auto found=insert_runtime_.find(track?track->value:std::string{});if(found!=insert_runtime_.end()){
        auto next=processing::insert_graph(inserts);
        if(track){
            const auto before=processing::insert_graph(insert_chain(*p,track));
            for(std::size_t i=0;i<next.nodes.size();++i){
                const auto& node=next.nodes[i];const auto& values=before.nodes[i].parameters;
                for(const auto& param:node.parameters){
                    const auto old=std::ranges::find(values,param.id,&processing::ParameterValue::id);
                    if(old==values.end()||param.value!=old->value)
                        parameter_touches_[track->value]={processing::parameter_touch(param.id),{TrackAutomationTarget::plugin,node.id,param.id}};
                }
            }
        }
        found->second.pending=std::move(next);publish_inserts();
    }
}
void Application::cancel_insert_preview(){for(auto& w:automation_writes_)if(w.native_gesture&&w.target.kind==TrackAutomationTarget::plugin)release_automation_touch(w.track,w.target);const auto p=services_.projects->state().project;for(auto& [key,r]:insert_runtime_){r.pending=processing::insert_graph(insert_chain(*p,key.empty()?std::nullopt:std::optional<Id>{Id{key}}));}publish_inserts();}
void Application::set_inserts(std::optional<Id> track, std::vector<NativeInsert> inserts) {
    const auto p=services_.projects->state().project;
    if(track)if(const auto* freeze=p->freeze_for(*track))
        require(freeze->mode!=FreezeMode::with_inserts,"Unfreeze the track before changing baked inserts");
    const auto& old=insert_chain(*p,track);
    if(track&&capture_insert_automation(*track,inserts,true))return;
    if(old==inserts){cancel_insert_preview();return;}
    const bool permutation=old.size()==inserts.size()&&std::all_of(old.begin(),old.end(),[&](const auto& fx){return std::find(inserts.begin(),inserts.end(),fx)!=inserts.end();});
    const auto runtime=insert_runtime_.find(track?track->value:std::string{});
    const bool pdc_edit=serial_pdc_edit(old,inserts);
    if(pdc_edit)require(!recording()&&engine_->state().playback!=PlaybackState::playing,
        "Pause or stop before changing full bypass (PDC). Ctrl+click for latency-preserving bypass while active.");
    if((permutation||pdc_edit)&&runtime!=insert_runtime_.end()&&runtime->second.graph){
        require_not_playing();auto candidate=*p;SetInserts{track,inserts}.apply(candidate);candidate.validate();
        std::vector<Id> ids,previous;for(const auto& fx:inserts)ids.push_back(fx.id);for(const auto& fx:old)previous.push_back(fx.id);
        if(device_)device_->stop();
        engine_->quiesce();
        try{
            runtime->second.graph->reorder_serial(ids,inserts);
            if(runtime->second.pending)runtime->second.pending=processing::insert_graph(inserts);
            edit(SetInserts{track,std::move(inserts)},{},true);
        }
        catch(...){if(services_.projects->state().project==p){runtime->second.graph->reorder_serial(previous,old);if(runtime->second.pending)runtime->second.pending=processing::insert_graph(old);if(device_)device_->start();}throw;}
        return;
    }
    if(parameter_only(insert_chain(*p,track),inserts)){auto candidate=*p;SetInserts{track,inserts}.apply(candidate);candidate.validate();preview_inserts(track,inserts);services_.projects->execute(SetInserts{track,std::move(inserts)});}
    else {
        require_not_playing();
#ifndef MRS_HAS_VST3
        require(std::none_of(inserts.begin(),inserts.end(),[](const auto& fx){return fx.kind==InsertKind::vst3;}),"This build has no VST3 support");
#endif
        auto candidate=*p;SetInserts{track,inserts}.apply(candidate);candidate.validate();
        const auto revision=services_.projects->state().revision;
        staged_insert_target_=track?track->value:std::string{};
        try {
            // Stop every DSP owner before capturing or replacing a chain.
            if(device_){device_->stop();engine_->quiesce();}
            capture_insert_state(candidate,{},true);
            inserts=insert_chain(candidate,track);
            const auto channels=device_config_?static_cast<std::uint32_t>(device_config_->outputs.size()):2;
            const auto block=device_config_?device_config_->buffer_frames:128;
            const bool instrument=track&&!p->freeze_for(*track)&&std::any_of(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*track&&t.kind==TrackKind::instrument;});
            if(!inserts.empty())staged_insert_graph_=std::make_shared<processing::PreparedGraph>(
                processing::GraphSnapshot{std::make_shared<const processing::GraphState>(processing::insert_graph(inserts)),0,false,false},
                processing::ProcessConfig{p->sample_rate,channels,track?block:8192,block,instrument}
#ifdef MRS_HAS_VST3
                ,processing::hosted_factory
#endif
            );
            // This prepared graph becomes the actual runtime; no throwaway VST3 preflight.
            const auto channel=track?std::ranges::find(p->tracks,*track,&Track::id):p->tracks.end();
            if(channel!=p->tracks.end()&&!channel->control.port.empty()&&workspace_!=Workspace::live&&!performance_plan_){
                // Keep routing and the insert change in one undo transaction.
                struct RoutedInserts final:ICommand {
                    Id track;
                    std::vector<NativeInsert> slots;
                    std::vector<Id> effects;
                    std::string_view name()const override{return "Set inserts";}
                    void apply(Project& project)const override{
                        SetInserts{track,slots}.apply(project);
                        std::ranges::find(project.tracks,track,&Track::id)->control.effects=effects;
                    }
                } change;
                change.track=*track;
                for(const auto& fx:inserts){
                    if(fx.kind!=InsertKind::vst3)continue;
                    const auto& selected=channel->control.effects;
                    if(std::ranges::find(selected,fx.id)!=selected.end()||
                       (std::ranges::find(old,fx.id,&NativeInsert::id)==old.end()&&staged_insert_graph_&&
                        staged_insert_graph_->accepts_control_cc(fx.id)))change.effects.push_back(fx.id);
                }
                change.slots=std::move(inserts);
                edit(change);
            }else edit(SetInserts{track,std::move(inserts)});
            staged_insert_target_.reset();staged_insert_graph_.reset();
        }catch(...){
            const auto error=std::current_exception();staged_insert_target_.reset();staged_insert_graph_.reset();
            // Failed validation must leave the previous document and its DSP usable.
            if(device_){if(services_.projects->state().revision==revision){try{rebuild_audio(true);}catch(...){disconnect();}}else disconnect();}
            std::rethrow_exception(error);
        }
    }
}
void Application::transfer_insert(std::optional<Id> source,const Id& slot,std::optional<Id> destination,std::size_t boundary,bool move){
    require((!source||!services_.projects->state().project->freeze_for(*source))&&
            (!destination||!services_.projects->state().project->freeze_for(*destination)),
            "Unfreeze the instrument before moving its inserts");
    require_not_playing();auto candidate=*services_.projects->state().project;
    auto from=insert_chain(candidate,source);auto at=std::find_if(from.begin(),from.end(),[&](const auto& fx){return fx.id==slot;});
    require(at!=from.end(),"Insert no longer exists");
    const auto instrument=[&](std::optional<Id> id){return id&&!candidate.freeze_for(*id)&&std::any_of(candidate.tracks.begin(),candidate.tracks.end(),[&](const auto& t){return t.id==*id&&t.kind==TrackKind::instrument;});};
    const auto index=static_cast<std::size_t>(at-from.begin());
    require(!instrument(source)||index>0,"Drag effects only; instrument stays on its channel");
    auto to=insert_chain(candidate,destination);require(boundary<=to.size(),"Invalid insert position");
    require(!instrument(destination)||boundary>0,"Instrument must remain first");
    if(source==destination){const auto position=boundary-(index<boundary?1:0);if(position==index)return;auto fx=*at;from.erase(at);from.insert(from.begin()+static_cast<std::ptrdiff_t>(position),std::move(fx));set_inserts(source,std::move(from));return;}
    require(to.size()<8,"Insert chain supports up to eight effects");
    const auto revision=services_.projects->state().revision;
    if(device_)device_->stop();
    engine_->quiesce();
    try{
        capture_insert_state(candidate,{},true);from=insert_chain(candidate,source);to=insert_chain(candidate,destination);
        auto fx=from[index];if(!move)fx.id=new_id();to.insert(to.begin()+static_cast<std::ptrdiff_t>(boundary),fx);
        SetInserts{destination,to}.apply(candidate);if(move){from.erase(from.begin()+static_cast<std::ptrdiff_t>(index));SetInserts{source,from}.apply(candidate);}candidate.validate();
        const auto prepare=[&](std::optional<Id> id,const std::vector<NativeInsert>& chain){const auto block=device_config_?device_config_->buffer_frames:128;
            std::shared_ptr<processing::PreparedGraph> graph;
            if(!chain.empty())graph=std::make_shared<processing::PreparedGraph>(processing::GraphSnapshot{std::make_shared<const processing::GraphState>(processing::insert_graph(chain)),0,false,false},
                processing::ProcessConfig{candidate.sample_rate,device_config_?static_cast<std::uint32_t>(device_config_->outputs.size()):2u,id?block:8192u,block,instrument(id)}
#ifdef MRS_HAS_VST3
                ,processing::hosted_factory
#endif
            );staged_insert_graphs_[id?id->value:std::string{}]=std::move(graph);};
        prepare(destination,to);if(move)prepare(source,from);
        class Transfer final:public ICommand{Project next_;bool move_;public:Transfer(Project p,bool m):next_(std::move(p)),move_(m){}std::string_view name()const override{return move_?"Move insert":"Copy insert";}void apply(Project& p)const override{p=next_;}};
        edit(Transfer{std::move(candidate),move});staged_insert_graphs_.clear();
    }catch(...){staged_insert_graphs_.clear();if(device_&&services_.projects->state().revision==revision)device_->start();throw;}
}
void Application::load_insert_preset(std::optional<Id> track,NativeInsert preset) {
    require_not_playing();preset.validate();
    auto effects=insert_chain(*services_.projects->state().project,track);
    auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& effect){return effect.id==preset.id;});
    require(at!=effects.end()&&at->kind==preset.kind,"unknown preset insert");
    require(preset.kind!=InsertKind::vst3||(at->class_id==preset.class_id&&at->plugin_path==preset.plugin_path),"preset plugin mismatch");
    const auto id=preset.id;
    if(preset.kind==InsertKind::vst3){
        preset.bypass=at->bypass;
        preset.full_bypass=at->full_bypass;
        auto runtime=insert_runtime_.find(track?track->value:std::string{});
        require(device_&&runtime!=insert_runtime_.end()&&runtime->second.graph,"Plugin is not prepared; connect audio or offline clock");
        auto candidate=*services_.projects->state().project;*at=preset;SetInserts{track,effects}.apply(candidate);candidate.validate();
        device_->stop();
        try {
            auto previous=runtime->second.graph->capture();auto requested=processing::insert_graph(std::array{preset}).nodes.front();
            runtime->second.graph->restore_node(requested);runtime->second.pending.reset();
            try{services_.projects->execute(SetInserts{track,std::move(effects)});}catch(...){auto old=std::find_if(previous.nodes.begin(),previous.nodes.end(),[&](const auto& n){return n.id==id;});if(old!=previous.nodes.end())runtime->second.graph->restore_node(*old);throw;}
            unsaved_=true;device_->start();return;
        }catch(...){device_->start();throw;}
    }
    *at=std::move(preset);
    // An explicit load must restore even identical serialized state: the active
    // controller/DSP may have been edited since the last project snapshot.
    edit(SetInserts{track,std::move(effects)},id);
}
void Application::name_insert_preset(std::optional<Id> track,const Id& slot,std::string name) {
    auto effects=insert_chain(*services_.projects->state().project,track);
    auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& fx){return fx.id==slot;});
    require(at!=effects.end(),"unknown preset insert");at->preset_name=std::move(name);at->validate();
    // Metadata only: never restore/rebuild a processor or query it from a callback.
    services_.projects->execute(SetInserts{track,std::move(effects)});unsaved_=true;
}
bool Application::open_plugin_editor(std::optional<Id> track,const Id& slot,void* parent,int& w,int& h){
    if(!device_){require_not_playing();start_empty_clock(true);}
    auto it=insert_runtime_.find(track?track->value:std::string{});
    if(it==insert_runtime_.end()){require_not_playing();rebuild_audio();it=insert_runtime_.find(track?track->value:std::string{});}
    if(it==insert_runtime_.end()||!it->second.graph)throw std::runtime_error("Plugin is not prepared: "+(track?midi_status(*track):std::string{"connect audio or offline clock"}));
    return it->second.graph->open_editor(slot,parent,w,h);
}
void Application::close_plugin_editors(){for(auto& [key,r]:insert_runtime_){(void)key;if(r.graph)r.graph->close_editors();}}
void Application::close_plugin_editor(std::optional<Id> track,const Id& slot){auto it=insert_runtime_.find(track?track->value:std::string{});if(it!=insert_runtime_.end()&&it->second.graph)it->second.graph->close_editor(slot);}
std::uint32_t Application::plugin_latency(std::optional<Id> track,const Id& slot) const{auto it=insert_runtime_.find(track?track->value:std::string{});return it==insert_runtime_.end()||!it->second.graph?0:it->second.graph->node_latency(slot);}
bool Application::plugin_failed() const{for(const auto& [key,r]:insert_runtime_){(void)key;if(r.graph && r.graph->failed())return true;}return false;}
std::vector<processing::ParameterInfo> Application::plugin_parameters(std::optional<Id> track,const Id& slot) const{
    auto it=insert_runtime_.find(track?track->value:std::string{});if(it==insert_runtime_.end()||!it->second.graph){
        // Native MR Strip has static parameter metadata, including in disconnected projects.
        const auto project=services_.projects->state().project;const std::vector<NativeInsert>* chain=&project->master_inserts;
        if(track){const auto at=std::ranges::find(project->tracks,*track,&Track::id);if(at==project->tracks.end())return {};chain=&at->inserts;}
        const auto fx=std::ranges::find(*chain,slot,&NativeInsert::id);if(fx==chain->end()||fx->kind!=InsertKind::mr_strip)return {};
        std::vector<processing::ParameterInfo> out;out.reserve(strip::parameters.size());
        for(const auto& d:strip::parameters)out.push_back({d.id,d.minimum,d.maximum,strip::value(*fx,d.id),true,d.name,false,d.steps});
        return out;
    }
    // Metadata belongs to the prepared instance; no processing-thread calls.
    return it->second.graph->parameter_infos(slot);
}
std::uint64_t Application::insert_runtime_identity(std::optional<Id> track) const {
    const auto at=insert_runtime_.find(track?track->value:std::string{});
    return at==insert_runtime_.end()||!at->second.graph?0:at->second.graph->instance_identity();
}
std::shared_ptr<processing::PreparedGraph> Application::live_instrument_graph(const Id& track) const {
    const auto at=insert_runtime_.find(track.value);
    if(at!=insert_runtime_.end()&&at->second.graph&&at->second.graph->config().instrument)return at->second.graph;
    return {};
}
void Application::set_live_instrument_output(const Id& track,float gain,bool bypass) {
    require(std::isfinite(gain)&&gain>=0.f&&gain<=16.f,"Invalid Live instrument output gain");
    if(const auto graph=live_instrument_graph(track))graph->set_instrument_output(gain,bypass);
}
std::vector<NativeInsert> Application::insert_parameter_settings(std::optional<Id> track) const {
    const auto project=services_.projects->state().project;
    std::vector<NativeInsert> settings;
    for(const auto& source:insert_chain(*project,track)) {
        NativeInsert fx;
        if(source.kind!=InsertKind::vst3)fx=source;
        else {
            fx.id=source.id;fx.kind=source.kind;fx.plugin_path=source.plugin_path;
            fx.class_id=source.class_id;fx.plugin_name=source.plugin_name;fx.preset_name=source.preset_name;fx.bypass=source.bypass;
            for(const auto& p:plugin_parameters(track,source.id))
                if(p.automatable&&!p.hidden)fx.parameters.push_back({p.id,p.initial});
        }
        settings.push_back(std::move(fx));
    }
    return settings;
}
void Application::apply_insert_parameters(std::optional<Id> track,const std::vector<NativeInsert>& settings) {
    require_not_recording();require(engine_->state().playback==PlaybackState::stopped,"Stop playback before applying Sub-patch parameters");
    const auto& old=insert_chain(*services_.projects->state().project,track);
    require(old.size()==settings.size(),"Sub-patch insert count differs from the active chain");
    const auto runtime=insert_runtime_.find(track?track->value:std::string{});
    require(runtime!=insert_runtime_.end()&&!runtime->second.settings_failed,"Sub-patch runtime is unavailable");
    for(std::size_t i=0;i<old.size();++i) {
        const auto& a=old[i];const auto& b=settings[i];
        require(a.id==b.id&&a.kind==b.kind&&a.plugin_path==b.plugin_path&&a.class_id==b.class_id,
                "Sub-patch slot, order or plugin class differs from the active chain");
        require(b.kind==InsertKind::gain||b.kind==InsertKind::vst3,"Unsupported Live parameter insert");
    }
    const auto desired=processing::insert_graph(settings);
    if(runtime->second.graph) {
        const auto& nodes=runtime->second.graph->snapshot().graph->nodes;
        require(nodes.size()==desired.nodes.size(),"Prepared Sub-patch chain differs from its model");
        for(std::size_t i=0;i<nodes.size();++i)
            require(nodes[i].id==desired.nodes[i].id&&nodes[i].format==desired.nodes[i].format&&
                    nodes[i].processor_id==desired.nodes[i].processor_id&&
                    (nodes[i].format!=processing::ProcessorFormat::vst3||nodes[i].plugin.class_id==desired.nodes[i].plugin.class_id),
                    "Prepared Sub-patch slot/order/class differs from its model");
    }else require(settings.empty(),"Sub-patch has no prepared processor");
    class Parameters final:public ICommand {
        std::optional<Id> track_;const std::vector<NativeInsert>& values_;
    public:
        Parameters(std::optional<Id> id,const std::vector<NativeInsert>& values):track_(std::move(id)),values_(values){}
        std::string_view name()const override{return "Sub-patch parameters";}
        void apply(Project& p)const override {
            auto* chain=&p.master_inserts;
            if(track_){const auto t=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& row){return row.id==*track_;});require(t!=p.tracks.end(),"Missing Sub-patch track");chain=&t->inserts;}
            require(chain->size()==values_.size(),"Changed Sub-patch chain");
            for(std::size_t i=0;i<values_.size();++i){auto& fx=(*chain)[i];const auto& value=values_[i];fx.bypass=value.bypass;if(fx.kind==InsertKind::vst3)fx.parameters=value.parameters;else fx.gain=value.gain;}
        }
    } command{track,settings};
    auto transaction=services_.projects->prepare_projection(&command);
    if(runtime->second.graph)require(runtime->second.graph->enqueue_parameters(desired,true),"Sub-patch parameter queue is full; retry");
    if(transaction){transaction->commit();transaction->finish();}
    runtime->second.pending.reset();unsaved_=true;++plugin_edit_revision_;
}
bool Application::apply_insert_parameters_live(std::optional<Id> track,const std::vector<NativeInsert>& settings) {
    require_not_recording();
    const auto& old=insert_chain(*services_.projects->state().project,track);
    require(old.size()==settings.size(),"Sub-patch insert count differs from the active chain");
    const auto runtime=insert_runtime_.find(track?track->value:std::string{});
    require(runtime!=insert_runtime_.end()&&runtime->second.graph&&!runtime->second.settings_failed,
            "Sub-patch runtime is unavailable");
    for(std::size_t i=0;i<old.size();++i) {
        const auto& a=old[i];const auto& b=settings[i];
        require(a.id==b.id&&a.kind==b.kind&&a.plugin_path==b.plugin_path&&a.class_id==b.class_id,
                "Sub-patch slot, order or plugin class differs from the active chain");
        require(b.kind==InsertKind::gain||b.kind==InsertKind::vst3,"Unsupported Live parameter insert");
    }
    const auto desired=processing::insert_graph(settings);
    const auto& nodes=runtime->second.graph->snapshot().graph->nodes;
    require(nodes.size()==desired.nodes.size(),"Prepared Sub-patch chain differs from its model");
    for(std::size_t i=0;i<nodes.size();++i)
        require(nodes[i].id==desired.nodes[i].id&&nodes[i].format==desired.nodes[i].format&&
                nodes[i].processor_id==desired.nodes[i].processor_id&&
                (nodes[i].format!=processing::ProcessorFormat::vst3||nodes[i].plugin.class_id==desired.nodes[i].plugin.class_id),
                "Prepared Sub-patch slot/order/class differs from its model");
    return runtime->second.graph->enqueue_parameters(desired,true);
}
namespace {
std::shared_ptr<processing::PreparedGraph> prepare_insert_chain(
    const std::vector<NativeInsert>& inserts,processing::ProcessConfig config,bool explicitParameters,
    bool requireInstrument=false) {
    if(inserts.empty())return {};
    auto saved=std::make_shared<const processing::GraphState>(processing::insert_graph(inserts));
#ifdef MRS_HAS_VST3
    processing::ProcessorFactory factory=processing::hosted_factory;
    if(requireInstrument) {
        const auto first=saved->nodes.front().id;
        factory=[first](const processing::NodeState& node) {
            return node.id==first ? processing::vst3_instrument_factory(node) : processing::hosted_factory(node);
        };
    }
#else
    require(!requireInstrument,"VST3 hosting is unavailable");
    processing::ProcessorFactory factory=processing::native_factory;
#endif
    return std::make_shared<processing::PreparedGraph>(
        processing::GraphSnapshot{saved,0,false,false},config,std::move(factory),explicitParameters);
}
}
std::shared_ptr<processing::PreparedGraph> Application::prepare_insert_graph(
    std::optional<Id> track,const std::vector<NativeInsert>& inserts,bool explicitParameters) {
    require(device_&&device_config_,"Connect audio before preparing a Live Patch");
    const auto project=services_.projects->state().project;
    const auto channels=static_cast<std::uint32_t>(device_config_->outputs.size());
    const auto block=device_config_->buffer_frames;
    const bool instrument=track&&std::any_of(project->tracks.begin(),project->tracks.end(),
        [&](const auto& row){return row.id==*track&&row.kind==TrackKind::instrument;});
    return prepare_insert_chain(inserts,{project->sample_rate,channels,block,block,instrument},explicitParameters);
}
std::optional<processing::ProcessConfig> Application::live_instrument_graph_config() const {
    if(!device_config_||audio_name_=="Offline clock (no sound)")return {};
    const auto& config=*device_config_;
    return processing::ProcessConfig{config.sample_rate,
        static_cast<std::uint32_t>(config.outputs.size()),config.buffer_frames,config.buffer_frames,true};
}
std::shared_ptr<processing::PreparedGraph> Application::prepare_live_instrument_graph(
    const std::vector<NativeInsert>& inserts,bool explicitParameters) {
    const auto config=live_instrument_graph_config();
    require(config.has_value(),"Connect audio before preparing a Live instrument");
    require(!inserts.empty()&&inserts.front().kind==InsertKind::vst3,
            "The first Live instrument slot requires a VST3 instrument");
    return prepare_insert_chain(inserts,*config,explicitParameters,true);
}
bool Application::stage_insert_graphs_live(
    const std::vector<LiveInsertGraphRequest>& requests) {
    require(!recording(),"Stop recording before changing a Live channel chain");
    audio::RealtimeState head;
    if(!engine_->try_state(head)||head.count_remaining||!audio_running())return false;
    require(requests.size()<=8,"Too many channel graphs in one Live switch");
    if(pending_live_insert_switch_.transition)return false;
    live_insert_switch_failed_=false;
    live_insert_switch_applied_=false;
    PendingLiveInsertSwitch pending;
    std::vector<audio::AudioEngine::InsertGraphChange> changes;
    for(const auto& [track,graph,inserts,gain,bypass]:requests) {
        require(track.has_value(),"Live channel graph switch requires a channel");
        const auto mixer=std::find(mixer_tracks_.begin(),mixer_tracks_.end(),*track);
        require(mixer!=mixer_tracks_.end(),"Live channel is not prepared in the mixer");
        require(pending.graphs.emplace(track->value,graph).second,"Duplicate Live channel in one switch");
        if(inserts) {
            require(workspace_==Workspace::live&&path_.empty()&&graph&&graph->config().instrument,
                    "Pooled insert switch requires a Live instrument");
            const auto project=services_.projects->state().project;
            const auto target=std::find_if(project->tracks.begin(),project->tracks.end(),
                                          [&](const auto& row){return row.id==*track;});
            require(target!=project->tracks.end()&&target->kind==TrackKind::instrument,
                    "Pooled insert switch requires an active instrument channel");
            require(std::isfinite(gain)&&gain>=0.f&&gain<=16.f,"Invalid Live instrument output gain");
            pending.instrument_inserts.emplace(track->value,*inserts);
        } else if(head.playback!=PlaybackState::playing)return false;
        changes.push_back({static_cast<std::size_t>(mixer-mixer_tracks_.begin()),graph,inserts!=nullptr,gain,bypass});
    }
    auto transition=engine_->prepare_insert_switch(std::move(changes));
    if(!engine_->stage_insert_switch(transition))return false;
    pending.transition=std::move(transition);
    pending_live_insert_switch_=std::move(pending);
    live_insert_switch_failed_=false;
    live_insert_switch_applied_=false;
    return true;
}
Application::LiveInsertSwitchState Application::live_insert_switch_state() const {
    if(pending_live_insert_switch_.transition) {
        if(engine_->insert_switch_phase(pending_live_insert_switch_.transition)==audio::AudioEngine::TransitionPhase::cancelled)
            return LiveInsertSwitchState::failed;
        return LiveInsertSwitchState::pending;
    }
    if(live_insert_switch_failed_)return LiveInsertSwitchState::failed;
    if(live_insert_switch_applied_)return LiveInsertSwitchState::applied;
    return LiveInsertSwitchState::none;
}
bool Application::acknowledge_live_insert_switch() {
    auto& pending=pending_live_insert_switch_;
    if(!engine_->acknowledge_insert_switch(pending.transition))return false;
    for(auto& [key,graph]:pending.graphs)
        if(auto runtime=insert_runtime_.find(key);runtime!=insert_runtime_.end()) {
            runtime->second.graph=std::move(graph);
            runtime->second.pending.reset();
            runtime->second.settings_failed=false;
        }
    ++insert_generation_;
    if(!pending.instrument_inserts.empty()) {
        class InstrumentProjection final:public ICommand {
            const std::map<std::string,std::vector<NativeInsert>>& inserts_;
        public:
            explicit InstrumentProjection(const std::map<std::string,std::vector<NativeInsert>>& inserts):inserts_(inserts){}
            std::string_view name()const override{return "Project Live instrument sound";}
            void apply(Project& project)const override {
                for(auto& track:project.tracks)
                    if(auto at=inserts_.find(track.id.value);at!=inserts_.end())track.inserts=at->second;
            }
        } command{pending.instrument_inserts};
        if(auto transaction=services_.projects->prepare_projection(&command)) {
            transaction->commit();
            transaction->finish();
        }
    }
    return true;
}
void Application::cancel_live_insert_switch() {
    if(pending_live_insert_switch_.transition) {
        const auto phase=engine_->insert_switch_phase(pending_live_insert_switch_.transition);
        if(phase==audio::AudioEngine::TransitionPhase::adopted) {
            // The device has already made the change. Publish the exact sound
            // before a stopped Playback install borrows its model and graph.
            (void)acknowledge_live_insert_switch();
        } else if(!engine_->cancel_insert_switch(pending_live_insert_switch_.transition)) {
            return; // callback acquired it; ownership remains until poll
        }
    }
    pending_live_insert_switch_={};
    live_insert_switch_failed_=false;
    live_insert_switch_applied_=false;
}
void Application::poll_live_insert_switch() {
    if(!pending_live_insert_switch_.transition)return;
    const auto phase=engine_->insert_switch_phase(pending_live_insert_switch_.transition);
    if(phase!=audio::AudioEngine::TransitionPhase::cancelled&&phase!=audio::AudioEngine::TransitionPhase::adopted)return;
    const bool applied=phase==audio::AudioEngine::TransitionPhase::adopted&&acknowledge_live_insert_switch();
    pending_live_insert_switch_={};
    live_insert_switch_failed_=!applied;
    live_insert_switch_applied_=applied;
}
void Application::apply_insert_settings(std::optional<Id> track,const std::vector<NativeInsert>& effects) {
    require_not_recording();
    require(engine_->state().playback==PlaybackState::stopped,"Stop playback before applying Sub-patch settings");
    const auto project=services_.projects->state().project;
    const auto& before=insert_chain(*project,track);
    auto comparable=before;
    require(before.size()==effects.size(),"Sub-patch insert count differs from the active Patch");
    for(std::size_t i=0;i<before.size();++i) {
        const auto& a=before[i];const auto& b=effects[i];
        require(a.id==b.id&&a.kind==b.kind&&a.plugin_path==b.plugin_path&&a.class_id==b.class_id,
                "Sub-patch insert slot, order, type or plugin class differs from the active Patch");
        if(a.kind==InsertKind::vst3){comparable[i].component_state=b.component_state;comparable[i].controller_state=b.controller_state;}
    }
    require(parameter_only(comparable,effects),"Sub-patch changes native resources; load or update the parent Patch");
    auto at=insert_runtime_.find(track?track->value:std::string{});
    require(device_&&at!=insert_runtime_.end(),"Sub-patch has no prepared runtime");
    require(!at->second.settings_failed,"Previous Sub-patch rollback failed; reconnect audio before loading the parent Patch");
    require(effects.empty()||at->second.graph,"Sub-patch has no prepared insert chain");
    const auto desired=processing::insert_graph(effects);
    auto committedEffects=effects;
    std::unique_ptr<IProjectTransaction> transaction;
    const bool restart=device_->status().phase==audio::DevicePhase::running;
    device_->stop();engine_->quiesce();
    std::optional<processing::GraphState> backup;
    bool applied=false,rollbackFailed=false;
    try {
        if(at->second.graph){
            backup=at->second.graph->capture();at->second.graph->restore_settings(desired,rollbackFailed);applied=true;
            capture_vst_settings(committedEffects,at->second.graph->capture());
        }
        // Persist the actual selected sound, not a base state plus an ambiguous
        // complete parameter mirror that an ordinary rebuild treats as legacy.
        SetInserts command{track,std::move(committedEffects)};
        transaction=services_.projects->prepare_transaction(&command);
        if(transaction)transaction->commit();
        if(restart)device_->start();
        if(transaction)transaction->finish();
        at->second.pending.reset();unsaved_=true;++plugin_edit_revision_;
    } catch(...) {
        const auto failure=std::current_exception();
        if(transaction)transaction->rollback();
        if(applied) {
            device_->stop();engine_->quiesce();
            try{bool failed=false;at->second.graph->restore_settings(*backup,failed);}catch(...){rollbackFailed=true;}
        }
        if(rollbackFailed) {
            at->second.settings_failed=true;
            try{device_->stop();}catch(...){}engine_->quiesce();
            throw std::runtime_error("Sub-patch failed; rollback failed. Audio remains stopped; reconnect audio before loading the parent Patch");
        }
        if(restart)device_->start();
        std::rethrow_exception(failure);
    }
}
void Application::set_plugin_parameter(std::optional<Id> track,const Id& slot,std::uint32_t id,float value){auto chain=insert_chain(*services_.projects->state().project,track);auto it=std::find_if(chain.begin(),chain.end(),[&](const auto& fx){return fx.id==slot;});if(it!=chain.end()&&wav_core(it->kind)){require(id<(it->kind==InsertKind::rig?7u:5u),"unknown WAV core parameter");if(id==5)it->rig.input_gain=value;else if(id==6)it->rig.output_gain=value;else if(id==0)it->gain=value;else if(id==1)it->ir.mix=value;else if(id==2)it->ir.low_cut=value;else if(id==3)it->ir.high_cut=value;else {require(value==0||value==1,"invalid Cab polarity");it->ir.invert=value==1;}set_inserts(track,std::move(chain));return;}if(it!=chain.end()&&it->kind==InsertKind::reverb){require(id<5,"unknown MR Reverb parameter");if(id==0)it->reverb.pre_delay=value;else if(id==1)it->reverb.tone=value;else if(id==2)it->reverb.mix=value;else if(id==3){require(value==0||value==1,"invalid MR Reverb gate enable");it->reverb.gate_enabled=value==1;}else it->reverb.gate_threshold=value;set_inserts(track,std::move(chain));return;}if(it!=chain.end()&&it->kind==InsertKind::mr_strip){strip::set(*it,id,value);set_inserts(track,std::move(chain));return;}require(it!=chain.end() && it->kind==InsertKind::vst3,"unknown VST3 insert");auto p=std::find_if(it->parameters.begin(),it->parameters.end(),[&](const auto& p){return p.id==id;});if(p==it->parameters.end())it->parameters.push_back({id,value});else p->value=value;set_inserts(track,std::move(chain));}
NativeInsert Application::capture_insert(std::optional<Id> track,const Id& slot){
    poll_reverbs();
    auto candidate=*services_.projects->state().project;capture_insert_state(candidate);
    const auto& effects=insert_chain(candidate,track);auto found=std::find_if(effects.begin(),effects.end(),[&](const auto& n){return n.id==slot;});
    require(found!=effects.end(),"unknown insert");return *found;
}
void Application::capture_insert_state(Project& project,std::optional<Id> authoritative,bool callbacks_stopped){
    bool has_vst=false;for(const auto& [key,r]:insert_runtime_){(void)key;if(r.graph)for(const auto& n:r.graph->snapshot().graph->nodes)has_vst=has_vst||n.format==processing::ProcessorFormat::vst3;}if(!has_vst || !device_)return;
    const bool restart=!callbacks_stopped && device_->status().phase==audio::DevicePhase::running;
    if(!callbacks_stopped){require_not_playing();device_->stop();engine_->quiesce();}
    try{const auto original=services_.projects->state().project;
        for(const auto& [key,r]:insert_runtime_)if(r.graph&&!retained_insert_keys_.contains(key)&&(!staged_insert_target_||key==*staged_insert_target_)){auto* chain=&project.master_inserts;if(!key.empty()){chain=nullptr;for(auto& t:project.tracks)if(t.id.value==key)chain=&t.inserts;}if(!chain)continue;
            const auto original_track=key.empty()?std::optional<Id>{}:std::optional<Id>{Id{key}};
            const auto& old_chain=insert_chain(*original,original_track);
            // No state serialization is needed for a removed/replaced plugin.
            if(std::none_of(chain->begin(),chain->end(),[&](const auto& fx){return fx.kind==InsertKind::vst3&&(!authoritative||fx.id!=*authoritative)&&std::any_of(old_chain.begin(),old_chain.end(),[&](const auto& old){return old.id==fx.id&&old.class_id==fx.class_id&&old.plugin_path==fx.plugin_path&&old.component_state==fx.component_state&&old.controller_state==fx.controller_state;});}))continue;
            const auto saved=r.graph->capture();
            for(auto& fx:*chain)if(fx.kind==InsertKind::vst3 && (!authoritative || fx.id!=*authoritative))for(const auto& node:saved.nodes)if(node.id==fx.id && node.processor_id==fx.plugin_path && node.plugin.class_id==fx.class_id){
                const auto old=std::find_if(old_chain.begin(),old_chain.end(),[&](const auto& f){return f.id==fx.id;});if(old==old_chain.end() || fx.component_state!=old->component_state || fx.controller_state!=old->controller_state)continue;
                const auto overrides=fx.parameters;fx.component_state=node.plugin.component;fx.controller_state=node.plugin.controller;fx.parameters.clear();const auto infos=r.graph->parameter_infos(node.id);
                for(const auto& p:node.parameters)if(std::any_of(infos.begin(),infos.end(),[&](const auto& info){return info.id==p.id&&info.automatable;}))fx.parameters.push_back({p.id,p.value});
                for(const auto& p:overrides)if(std::find(old->parameters.begin(),old->parameters.end(),p)==old->parameters.end()){auto at=std::find_if(fx.parameters.begin(),fx.parameters.end(),[&](const auto& v){return v.id==p.id;});if(at==fx.parameters.end())fx.parameters.push_back(p);else *at=p;}
            }
        }if(restart)device_->start();
    }catch(...){if(restart)device_->start();throw;}
}
void Application::set_track_input(const Id& id, int input, bool stereo) {
    require_not_playing();
    const auto names = input_names();
    require(input < 0 || static_cast<std::size_t>(input+(stereo ? 1 : 0)) < names.size(),"physical input is unavailable; connect the intended device first");
    edit(SetTrackInput{id,input,stereo});
}
void Application::set_track_sends(const Id& id, std::vector<Track::Send> sends) { edit(SetTrackSends{id,std::move(sends)}); }
void Application::set_send_gain(const Id& id, std::size_t index, float gain) {
    const auto p = services_.projects->state().project;
    const auto t = std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& track) { return track.id == id; });
    require(t != p->tracks.end() && index < t->sends.size(),"unknown send");
    auto sends = t->sends; sends[index].gain = gain;
    const auto bus=sends[index].bus;
    if(write_automation_value(id,{TrackAutomationTarget::send,bus},gain,true))return;
    services_.projects->execute(SetTrackSends{id,std::move(sends)}); cancel_mix_preview();
    parameter_touches_[id.value]={processing::parameter_touch(0),{TrackAutomationTarget::send,bus}};
}
void Application::set_send_bypassed(const Id& id,std::size_t index,bool bypass) {
    const auto p=services_.projects->state().project;
    const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& track){return track.id==id;});
    require(t!=p->tracks.end()&&index<t->sends.size(),"unknown send");
    auto sends=t->sends;sends[index].bypass=bypass;
    services_.projects->execute(SetTrackSends{id,std::move(sends)});cancel_mix_preview();
}
// Performance projection, not a user project edit. Preparation happens while the old
// graph owns its immutable assets; only stop/quiesce/prepare/start touches the device.
void Application::install_playback(Project candidate,
    std::map<std::string,std::shared_ptr<const audio::AudioData>> decoded,
    std::shared_ptr<PreparedWavImport> media,audio::ClickSettings click,std::optional<PerformancePlan> performance,
    std::uint64_t token,bool staged,std::vector<Id> live_tracks) {
    require(workspace_==Workspace::live&&path_.empty(),"Playback handoff requires a Live runtime");
    require_not_recording();
    cancel_live_insert_switch();
    require(!pending_live_insert_switch_.transition,"Finish the pending instrument switch first");
    if(!live_tracks.empty())
        require(device_ && device_config_ && audio_name_!="Offline clock (no sound)" &&
                audio_name_!="Disconnected" && audio_running(),
                "Live Input + Playback requires a connected physical device; offline handoff is disabled");
    if(!device_||!device_config_){
        // Editing/preparing a show remains available after explicit Disconnect.
        // Reuse the normal Core offline clock; never reopen a live hardware handle here.
        const auto savedClick=click_settings_;click_settings_={};
        try{start_empty_clock();}catch(...){click_settings_=savedClick;throw;}
        click_settings_=savedClick;
    }
    const auto previous=services_.projects->state().project;
    const bool keepLive=!live_tracks.empty();
    const auto retainedTrack=[&](const Id& id){return std::find(live_tracks.begin(),live_tracks.end(),id)!=live_tracks.end();};
    if(keepLive) {
        // Manual quiescent-only bridge. The insert graph is borrowed by the new
        // project only after the device and ahead workers have stopped.
        require(!staged && engine_->state().playback!=PlaybackState::playing,
                "Stop Playback before switching items with Live Input; seamless staging awaits #301");
        require(live_tracks.size()<=64,"Too many persistent Live channels");
        for(std::size_t i=0;i<live_tracks.size();++i) {
        const auto& live_track=live_tracks[i];
        require(std::find(live_tracks.begin(),live_tracks.begin()+i,live_track)==live_tracks.begin()+i,
                "Duplicate persistent Live channel");
        const auto anchor=std::find_if(previous->tracks.begin(),previous->tracks.end(),
            [&](const Track& track){return track.id==live_track;});
        require(anchor!=previous->tracks.end() &&
                ((anchor->kind==TrackKind::audio && anchor->input>=0) || anchor->kind==TrackKind::instrument),
                "Live Input anchor must be a configured audio or instrument channel");
        require(anchor->kind!=TrackKind::audio || !anchor->input_monitor || (std::find(device_config_->inputs.begin(),device_config_->inputs.end(),anchor->input)
                    !=device_config_->inputs.end() &&
                (!anchor->input_stereo ||
                 std::find(device_config_->inputs.begin(),device_config_->inputs.end(),anchor->input+1)
                    !=device_config_->inputs.end())),
                "Physical Live Input is no longer assigned to active ASIO input streams");
        require(std::none_of(candidate.tracks.begin(),candidate.tracks.end(),
                [&](const Track& track){return track.id==live_track;}),
                "Live Input anchor collides with Playback track");
        candidate.tracks.push_back(*anchor); // stable VST3 IDs and hardware/input routing
        }
    }
    require(previous->master_inserts.empty()&&previous->ara_bindings.empty()&&
        std::all_of(previous->tracks.begin(),previous->tracks.end(),[&](const auto& track){
            return retainedTrack(track.id) || (track.kind==TrackKind::audio &&
                 track.inserts.empty()&&!track.input_monitor);
        }),"Prepared Playback handoff does not replace unrelated live instruments/plugins");
    require(std::all_of(graphs_->state().graph->nodes.begin(),graphs_->state().graph->nodes.end(),[](const auto& node){return node.format==processing::ProcessorFormat::native;}),"Prepared Playback handoff does not replace hosted graph plugins");
    candidate.validate();click.validate();const auto config=*device_config_;
    require(candidate.sample_rate==config.sample_rate,"Prepared Playback rate no longer matches the device");
    validate_hardware(candidate,config);(void)mapped_click(click,config.outputs);
    auto head=engine_->state();require(!head.count_remaining,"End count-in before switching items");
    auto nextProjects=std::make_shared<ProjectStore>(candidate);
    auto nextPitchBinding=bind_pitch_session(nextProjects);
    auto nextTransport=std::make_shared<audio::EngineTransport>(engine_,Timeline(candidate.time,candidate.sample_rate));
    auto nextMusical=std::make_unique<MusicalTimeline>(Services{nextProjects,nextTransport},[this]{require_not_recording();require(!engine_->state().count_remaining,"End count-in before navigating");});
    auto nextObserver=nextProjects->subscribe([this](const ProjectState&){if(ai_worker_)ai_worker_->cancel_all();});
    auto nextSession=new_id();
    const auto oldServices=services_;const auto oldTransport=transport_;const auto oldClick=click_settings_;
    const auto oldApplied=applied_mix_revision_;auto oldPrepared=std::move(prepared_);
    auto oldAssets=std::move(assets_);auto oldStaging=std::move(import_staging_);
    auto oldTracks=std::move(mixer_tracks_);auto oldInserts=std::move(insert_runtime_);
    std::unique_ptr<MusicalTimeline> oldMusical;
    std::optional<audio::RenderGraph> rollbackGraph;
    bool stopped=false,published=false;
    try {
        // The default WAV-only fast path remains unchanged. With a live anchor
        // this stop/quiesce MUST precede reusing the mutable PreparedGraph.
        if(keepLive) {
            device_->stop();stopped=true;engine_->quiesce();
            head=engine_->state();rollbackGraph=engine_->stopped_graph();
            const auto master=oldInserts.find(std::string{});
            require(master!=oldInserts.end(),
                    "Prepared Live Input insert runtime is missing");
            for(const auto& id:live_tracks) {
                const auto retained=oldInserts.find(id.value);
                require(retained!=oldInserts.end(),"Prepared Live channel insert runtime is missing");
                insert_runtime_.emplace(id.value,retained->second);
            }
            insert_runtime_.emplace(std::string{},master->second);
            // WAV stems have no inserts: they still reserve ordered Core slots.
            for(const auto& track:candidate.tracks)
                if(!retainedTrack(track.id))insert_runtime_.emplace(track.id.value,InsertRuntime{});
        }
        for(auto& [source,data]:decoded)cache_asset(source,std::move(data));
        import_staging_.push_back(std::move(media));
        click_settings_=click;preparing_project_=&candidate;
        auto graph=render(config,keepLive); // one shared graph; plugin identity retained
        preparing_project_=nullptr;
        graph.performance=performance;graph.performance_token=token;
        if(staged){
            auto pending=std::make_shared<StagedPlayback>();
            pending->transition=engine_->prepare_transition(std::move(graph),performance_token_);
            pending->project=std::move(candidate);pending->assets=std::move(assets_);pending->media=std::move(import_staging_);
            pending->tracks=std::move(mixer_tracks_);pending->inserts=std::move(insert_runtime_);pending->prepared=std::move(prepared_);
            pending->click=click;pending->performance=std::move(performance);pending->token=token;
            require(engine_->stage_transition(pending->transition),"Playback changed while staging transition");
            staged_playback_=std::move(pending);
            assets_=std::move(oldAssets);import_staging_=std::move(oldStaging);mixer_tracks_=std::move(oldTracks);
            insert_runtime_=std::move(oldInserts);prepared_=std::move(oldPrepared);click_settings_=oldClick;applied_mix_revision_=oldApplied;return;
        }
        if(!stopped) {device_->stop();stopped=true;engine_->quiesce();
                      head=engine_->state();rollbackGraph=engine_->stopped_graph();}
        // Scalar mixer controls may be newer than the graph's original construction.
        rollbackGraph->master_gain=previous->master_gain;
        for(std::size_t i=0;i<previous->tracks.size();++i)rollbackGraph->mixer[i]=previous->tracks[i].mix;
        auto initial=audio::RealtimeState{};initial.playback=PlaybackState::stopped;
        for(const auto& track:candidate.tracks)if(track.kind==TrackKind::instrument) {
            const auto& runtime=insert_runtime_.at(track.id.value);
            if(runtime.graph)runtime.graph->panic();
        }
        engine_->prepare({config.sample_rate,static_cast<std::uint32_t>(config.inputs.size()),
            static_cast<std::uint32_t>(config.outputs.size()),8192,config.buffer_frames,config.processing_workers},std::move(graph),initial);
        oldMusical=std::move(musical_);services_={nextProjects,nextTransport};transport_=nextTransport;musical_=std::move(nextMusical);published=true;
        device_->start(); // same open hardware handle: no close/open/enumeration on handoff
    } catch (...) {
        const auto error=std::current_exception();preparing_project_=nullptr;
        if(stopped){try{device_->stop();}catch(...){}engine_->quiesce();}
        for(auto& [source,cached]:assets_){(void)source;*cached.cancel=true;}
        assets_=std::move(oldAssets);import_staging_=std::move(oldStaging);
        mixer_tracks_=std::move(oldTracks);insert_runtime_=std::move(oldInserts);
        prepared_=std::move(oldPrepared);applied_mix_revision_=oldApplied;click_settings_=oldClick;
        if(published){services_=oldServices;transport_=oldTransport;musical_=std::move(oldMusical);}
        if(stopped&&rollbackGraph){
            auto restore=head;if(restore.playback==PlaybackState::playing)restore.playback=PlaybackState::paused;
            try {
                engine_->prepare({config.sample_rate,static_cast<std::uint32_t>(config.inputs.size()),
                    static_cast<std::uint32_t>(config.outputs.size()),8192,config.buffer_frames,config.processing_workers},std::move(*rollbackGraph),restore);
                if(head.playback==PlaybackState::playing)require(engine_->enqueue({audio::ControlKind::play}),"Cannot resume previous Playback");
                device_->start();
            }catch(...){disconnect();throw std::runtime_error("Playback handoff rolled back; audio could not restart");}
        }else if(stopped){try{device_->start();}catch(...){disconnect();}}
        std::rethrow_exception(error);
    }
    performance_plan_=std::move(performance);performance_token_=token;
    // Commit application metadata only after the prepared graph/device successfully started.
    for(auto& [source,cached]:oldAssets){(void)source;*cached.cancel=true;}
    cancel_wav_import();if(ai_worker_)ai_worker_->cancel_all();
    ai_project_changed_=std::move(nextObserver);
    pitch_project_changed_=std::move(nextPitchBinding.observer);
    if(pitch_session_)pitch_session_->close();
    pitch_session_=std::move(nextPitchBinding.session);
    ai_session_=std::move(nextSession);++*ai_permission_revision_;ai_receipts_.clear();ai_operations_.clear();ai_applied_operations_.clear();
    document_.project=std::move(candidate);document_.mixer.clear();
    armed_.reset();armed_tracks_.clear();owned_media_.clear();waveform_error_.clear();
    applied_mix_revision_=nextProjects->state().revision;saved_project_revision_=saved_graph_revision_=0;unsaved_=true;
    try{transport_->poll();musical_->refresh();}catch(const std::exception&){/* UI poll retries projections; audio/model already committed. */}
}
bool Application::cancel_staged_playback(){
    if(!staged_playback_)return true;
    if(engine_->cancel_transition(staged_playback_->transition)){staged_playback_.reset();return true;}
    poll_staged_playback();return !staged_playback_;
}
void Application::poll_staged_playback(){
    if(!staged_playback_)return;
    const auto phase=engine_->transition_phase(staged_playback_->transition);
    if(phase==audio::AudioEngine::TransitionPhase::cancelled){staged_playback_.reset();return;}
    if(phase!=audio::AudioEngine::TransitionPhase::adopted)return;
    auto& next=*staged_playback_;
    // Construct control-side services before retiring the outgoing render state.
    auto projects=std::make_shared<ProjectStore>(next.project);
    auto pitchBinding=bind_pitch_session(projects);
    auto transport=std::make_shared<audio::EngineTransport>(engine_,Timeline(next.project.time,next.project.sample_rate));
    auto musical=std::make_unique<MusicalTimeline>(Services{projects,transport},[this]{require_not_recording();});
    auto observer=projects->subscribe([this](const ProjectState&){if(ai_worker_)ai_worker_->cancel_all();});
    require(engine_->acknowledge_transition(next.transition),"Playback transition acknowledgement failed");
    for(auto& [key,value]:assets_){(void)key;*value.cancel=true;}
    assets_=std::move(next.assets);import_staging_=std::move(next.media);mixer_tracks_=std::move(next.tracks);
    insert_runtime_=std::move(next.inserts);prepared_=std::move(next.prepared);click_settings_=next.click;
    performance_plan_=std::move(next.performance);performance_token_=next.token;
    services_={projects,transport};transport_=std::move(transport);musical_=std::move(musical);ai_project_changed_=std::move(observer);
    pitch_project_changed_=std::move(pitchBinding.observer);
    if(pitch_session_)pitch_session_->close();
    pitch_session_=std::move(pitchBinding.session);
    playback_sources_=std::move(next.sources);playback_source_project_=next.project.id;
    document_.project=std::move(next.project);document_.mixer.clear();armed_.reset();armed_tracks_.clear();owned_media_.clear();
    applied_mix_revision_=projects->state().revision;staged_playback_.reset();
    transport_->poll();musical_->refresh();
}
void Application::set_performance_plan(PerformancePlan plan){
    plan.validate();require_not_playing();require_not_recording();
    if(performance_plan_&&*performance_plan_==plan)return;
    const auto expected=performance_token_;
    require(cancel_staged_playback()&&expected==performance_token_,"Playback transition in progress; retry policy edit");
    auto previous=performance_plan_;performance_plan_=std::move(plan);
    try{rebuild_audio(true);}catch(...){performance_plan_=std::move(previous);throw;}
}
void Application::rebuild_audio(bool retain_inserts) {
    require(cancel_staged_playback(),"Playback transition in progress; retry edit");
    if (!device_ || !device_config_) return;
    // A freshly opened offline document can deliberately have no plugin runtime
    // yet. Bootstrap that runtime once; subsequent I/R transitions retain it.
    const auto project=services_.projects->state().project;
    const bool staged=!staged_insert_graphs_.empty();
    retain_inserts=retain_inserts&&insert_runtime_.contains(std::string{})&&
        std::all_of(project->tracks.begin(),project->tracks.end(),[&](const auto& t){return t.kind==TrackKind::midi||insert_runtime_.contains(t.id.value);});
    auto c = *device_config_;
    c.inputs = audio_name_ == "Offline clock (no sound)" ? std::vector<int>{} : selected_inputs(*services_.projects->state().project);
    const bool reopen = c.inputs != device_config_->inputs;
    if (reopen) {
        require(device_info_.has_value(),"audio device unavailable"); audio::validate_device_config(*device_info_,c);
    }
    // Retain the same open hardware handle; rebuild ONLY after callbacks stop.
    device_->stop();
    try {
        engine_->quiesce();
#ifdef MRS_HAS_ARA
        synchronize_ara();
#endif
        const auto position = engine_->state();
        if (reopen) device_->close();
        audio::RenderGraph graph;
        if (audio_name_ == "Offline clock (no sound)") { prepare_mixer(graph); prepare_inserts(graph,c,retain_inserts); prepare_midi_clips(graph); }
        else graph = render(c,retain_inserts);
        // Reprepare clears live MIDI tracking/generation. With every processing
        // owner stopped and joined, release retained instruments before that
        // reset; new-generation ingress must not be swallowed by a later panic.
        if(retain_inserts||!retained_insert_keys_.empty()||staged_insert_target_||staged){
            for(const auto& t:project->tracks)if(t.kind==TrackKind::instrument){const auto& runtime=insert_runtime_.at(t.id.value);if(runtime.graph)runtime.graph->panic();}
        }
        engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);
        // Full preparation supersedes every earlier voice publication. Callback
        // ownership is joined and pending pointers withdrawn by prepare().
        clip_updates_.clear();
        if (reopen) device_->open(c,engine_);
        device_config_ = c; device_->start(); poll();
    } catch (...) { disconnect(); throw; }
}
bool Application::edit_midi_velocities(const Project& before,const Project& after,const ICommand* command,std::optional<bool> history) {
    if(before.clips.size()!=after.clips.size())return false;
    bool changed=false;
    auto normalized=before;
    for(std::size_t i=0;i<before.clips.size();++i){
        auto& clip=normalized.clips[i];const auto& target=after.clips[i];
        if(clip==target)continue;
        if(!clip.midi||!target.midi||clip.midi->notes.size()!=target.midi->notes.size())return false;
        for(std::size_t n=0;n<clip.midi->notes.size();++n){auto& note=clip.midi->notes[n];const auto velocity=target.midi->notes[n].velocity;changed|=note.velocity!=velocity;note.velocity=velocity;}
        if(clip!=target)return false;
    }
    if(!changed||normalized!=after)return false;
    require_not_playing();require_not_recording();
    std::optional<audio::AudioEngine::TimingPlan> plan;
    if(device_){const auto enabled=midi_enabled_project(after);plan=engine_->prepare_timing(enabled?*enabled:after,mixer_tracks_,false,smart_voicing_route(),prelisten_schedule(mixer_tracks_));}
    auto transaction=services_.projects->prepare_transaction(command,history);
    require(transaction!=nullptr,"Project store cannot stage velocity edits");
    transaction->commit();
    try {if(plan)engine_->publish_midi_velocities(std::move(*plan));}
    catch(...){transaction->rollback();throw;}
    transaction->finish();unsaved_=true;
    return true;
}
void Application::validate_audio_edit_capacity(const Project& candidate) {
    std::size_t streamed{}, bytes{};
    for (const auto& clip : candidate.clips) {
        if(clip.midi)continue;
        const auto data = asset(clip.source);
        require(data->sample_rate == candidate.sample_rate,"WAV/project sample-rate mismatch");
        require(clip.source_offset <= data->frames() && audio_source_span(clip) <= data->frames()-clip.source_offset,"clip exceeds source audio");
        if (data->file || (clip.stretch&&!stretch::neutral(clip.stretch->parameters))) {
            ++streamed; bytes += 8*8192*static_cast<std::size_t>(data->channels)*sizeof(float);
        }
    }
    // Admit the same number of file-backed voices as the Studio engine for
    // every edit, including routing changes that don't change the media.
    // Live performance keeps its existing tighter preparation budget.
    const bool live=workspace_==Workspace::live||performance_plan_.has_value();
    require(streamed<=(live?std::size_t{32}:audio::max_disk_readers),
            live?"Edit exceeds 32 prepared disk readers":"Edit exceeds Studio prepared disk reader capacity");
    require(bytes <= 256*1024*1024,"Disk read-ahead exceeds 256 MiB");
}
void Application::edit(const ICommand& command,std::optional<Id> authoritative,bool retain_inserts,bool force_graph_rebuild) {
    require_not_playing();
    auto candidate = *services_.projects->state().project;
    command.apply(candidate); candidate.validate();
    if(!force_graph_rebuild&&edit_midi_velocities(*services_.projects->state().project,candidate,&command))return;
    if(!force_graph_rebuild&&same_except_clips(*services_.projects->state().project,candidate)&&same_clip_kind(*services_.projects->state().project,candidate,true)&&
       edit_clip_state(candidate,&command))return;
    validate_project_midi(candidate);
    const auto original=services_.projects->state().project;
    struct ClearRetained {std::set<std::string>& keys;~ClearRetained(){keys.clear();}} clearRetained{retained_insert_keys_};
    retained_insert_keys_.clear();
    const auto retain=[&](const std::string& key,const auto& old,const auto& next){
        if(old==next&&(!authoritative||std::none_of(next.begin(),next.end(),[&](const auto& fx){return fx.id==*authoritative;})))retained_insert_keys_.insert(key);
    };
    if(original->sample_rate==candidate.sample_rate&&!staged_insert_target_&&staged_insert_graphs_.empty()){
        retain({},original->master_inserts,candidate.master_inserts);
        for(const auto& t:candidate.tracks){const auto old=std::find_if(original->tracks.begin(),original->tracks.end(),[&](const auto& v){return v.id==t.id&&v.kind==t.kind;});
            if(old!=original->tracks.end())retain(t.id.value,old->inserts,t.inserts);}
    }
    if(!retain_inserts&&!staged_insert_target_&&staged_insert_graphs_.empty())capture_insert_state(candidate,authoritative);
    candidate.validate();
    if (device_config_ && audio_name_ != "Offline clock (no sound)") validate_hardware(candidate,*device_config_);
    if (device_ && device_config_ && audio_name_ != "Offline clock (no sound)") {
        auto c = *device_config_; c.inputs = selected_inputs(candidate);
        require(device_info_.has_value(),"audio device unavailable"); audio::validate_device_config(*device_info_,c);
    }
    audio::validate_voice_capacity(candidate.clips);
    require(std::count_if(candidate.tracks.begin(),candidate.tracks.end(),[](const auto& t) { return t.kind != TrackKind::midi; }) <= static_cast<std::ptrdiff_t>(audio::max_mixer_tracks),"mixer supports up to 128 audio tracks and buses");
    validate_audio_edit_capacity(candidate);
    class PreparedEdit final:public ICommand{Project project_;std::string name_;public:PreparedEdit(Project p,std::string_view name):project_(std::move(p)),name_(name){}std::string_view name() const override{return name_;}void apply(Project& p) const override{p=project_;}};
    services_.projects->execute(PreparedEdit{std::move(candidate),command.name()}); sync_arm(); rebuild_audio(retain_inserts);
}
#ifdef MRS_HAS_ARA
void Application::synchronize_ara(const Project* candidate) {
    const auto& project=candidate?*candidate:*services_.projects->state().project;
    if(!ara_&&!project.ara_bindings.empty()){ara_=std::make_unique<ara::Arrangement>();ara_->set_preparation(ara_cancel_,ara_wait_);ara_->prefer_live(true);}
    if (ara_) {ara_->prefer_live(true);ara_->restore_bindings(project.ara_bindings);ara_->synchronize(project,[this](const auto& source) { return asset(source); });}
}
void Application::change_ara_bindings(std::vector<AraBinding> bindings,const std::string& strict_source){
    require_not_playing();require_not_recording();
    const auto before=services_.projects->state().project;SetAraBindings command(std::move(bindings));auto candidate=*before;command.apply(candidate);candidate.validate();
    auto transaction=services_.projects->prepare_transaction(&command);if(!transaction)return;
    if(!ara_){ara_=std::make_unique<ara::Arrangement>();ara_->set_preparation(ara_cancel_,ara_wait_);ara_->prefer_live(true);}
    try{ara_->restore_bindings(candidate.ara_bindings);ara_->synchronize(candidate,[this](const auto& source){return asset(source);});
        if(!strict_source.empty()){const auto state=ara_->status(strict_source);require(state.starts_with("ready")||state.starts_with("analysing")||state.starts_with("pending refresh (plugin still updating)"),state.c_str());}
        transaction->commit();rebuild_audio(true);transaction->finish();
    }catch(...){transaction->rollback();try{ara_->restore_bindings(before->ara_bindings);ara_->synchronize(*before,[this](const auto& source){return asset(source);});rebuild_audio(true);}catch(const std::exception& e){waveform_error_=std::string("ARA rollback: ")+e.what();}throw;}
}
void Application::attach_ara_source(const std::string& source,const std::string& module,const std::string& class_id) {
    require_not_playing(); require_not_recording();
    const auto project = services_.projects->state().project;
    require(std::any_of(project->clips.begin(),project->clips.end(),[&](const auto& c) { return !c.midi && c.source == source; }),"ARA requires an audio source in this project");
    if (!ara_) { ara_ = std::make_unique<ara::Arrangement>(); ara_->set_preparation(ara_cancel_,ara_wait_);ara_->prefer_live(true); }
    require(ara_->status(source) == "unbound","Detach the existing ARA source binding before replacing it");
    ara_->attach(source,module,class_id);auto bindings=project->ara_bindings;bindings.push_back(ara_->binding(source));
    try{change_ara_bindings(std::move(bindings),source);}catch(...){ara_->detach(source);throw;}
}
void Application::detach_ara_source(const std::string& source) {
    require_not_playing(); require_not_recording();
    auto bindings=services_.projects->state().project->ara_bindings;std::erase_if(bindings,[&](const auto& b){return b.source==source;});change_ara_bindings(std::move(bindings));
}
void Application::relink_ara_source(const std::string& source,const std::string& module,const std::string& class_id){
    auto bindings=services_.projects->state().project->ara_bindings;auto at=std::find_if(bindings.begin(),bindings.end(),[&](const auto& b){return b.source==source;});require(at!=bindings.end(),"No saved ARA binding");
    const auto document=at->document_id;
    const auto selected=[&](const auto& b){return b.source==source||(!document.empty()&&b.document_id==document);};
    if(ara_){const auto current=ara_->save_bindings();for(auto& b:bindings)if(selected(b)){const auto cached=std::find_if(current.begin(),current.end(),[&](const auto& c){return c.persistent_id==b.persistent_id;});if(cached!=current.end())b=*cached;}}
    for(auto& b:bindings)if(selected(b)){b.module=module;b.class_id=class_id;}change_ara_bindings(std::move(bindings),source);
}
void Application::retry_ara_source(const std::string& source){
    require_not_playing();require_not_recording();synchronize_ara();require(ara_!=nullptr,"No ARA binding");
    const auto state=ara_->status(source);require(state.starts_with("unavailable")||state.starts_with("failed"),"ARA binding is already available");
    ara_->retry(source);synchronize_ara();rebuild_audio(true);
}
void Application::relink_ara_media(const std::string& source,const std::filesystem::path& path){
    require_not_playing();require_not_recording();const auto before=services_.projects->state().project;
    const auto at=std::find_if(before->ara_bindings.begin(),before->ara_bindings.end(),[&](const auto& b){return b.source==source;});require(at!=before->ara_bindings.end(),"No ARA source binding");
    const auto input=audio::open_wav(path);require(input.sample_rate==before->sample_rate,"Relink WAV sample rate mismatch");
    const auto replacement=utf8(std::filesystem::absolute(path));
    const bool previously_cached=assets_.contains(replacement);
    struct Relink final:ICommand{std::string source,replacement;Relink(std::string a,std::string b):source(std::move(a)),replacement(std::move(b)){}std::string_view name()const override{return "Relink ARA source media";}void apply(Project& p)const override{for(auto& c:p.clips)if(!c.midi&&c.source==source)c.source=replacement;for(auto& b:p.ara_bindings)if(b.source==source)b.source=replacement;}} command(source,replacement);
    auto candidate=*before;command.apply(candidate);candidate.validate();auto transaction=services_.projects->prepare_transaction(&command);if(!transaction)return;
    if(!ara_)synchronize_ara();
    try{ara_->restore_bindings(candidate.ara_bindings);ara_->synchronize(candidate,[this](const auto& s){return asset(s);});const auto state=ara_->status(replacement);require(state.starts_with("ready")||state.starts_with("analysing"),state.c_str());transaction->commit();rebuild_audio(true);transaction->finish();}
    catch(...){transaction->rollback();try{synchronize_ara();rebuild_audio(true);}catch(const std::exception& e){waveform_error_=std::string("ARA media rollback: ")+e.what();}
        if(!previously_cached){const auto cached=assets_.find(replacement);if(cached!=assets_.end()){*cached->second.cancel=true;assets_.erase(cached);}}throw;}
}
void Application::refresh_ara(bool force) {
    require_not_playing(); require_not_recording();
    if (ara_) { if(ara_->poll())unsaved_=true;if(!force&&!ara_->pending_revision())return;if(force)ara_->invalidate(); synchronize_ara(); rebuild_audio(true);require(!ara_cancel_||!ara_cancel_->load(),"ARA playback preparation cancelled"); }
}
std::optional<std::uint64_t> Application::ara_pending_revision() const {return ara_?ara_->pending_revision():std::nullopt;}
std::string Application::ara_status(const std::string& source) const { if(ara_)return ara_->status(source);for(const auto& b:services_.projects->state().project->ara_bindings)if(b.source==source)return "pending (saved ARA binding)";return "unbound"; }
std::string Application::ara_document_key(const std::string& source) const {for(const auto& b:services_.projects->state().project->ara_bindings)if(b.source==source&&!b.document_id.empty())return "document:"+b.document_id;return "source:"+source;}
std::vector<ara::ClipCache> Application::ara_caches() const { return ara_ ? ara_->caches() : std::vector<ara::ClipCache>{}; }
void Application::bypass_ara_source(const std::string& source,bool disabled) {
    auto bindings=services_.projects->state().project->ara_bindings;auto at=std::find_if(bindings.begin(),bindings.end(),[&](const auto& b){return b.source==source;});require(at!=bindings.end(),"No ARA binding");at->bypass=disabled;change_ara_bindings(std::move(bindings));
}
bool Application::ara_bypassed(const std::string& source) const {for(const auto& b:services_.projects->state().project->ara_bindings)if(b.source==source)return b.bypass;return false;}
bool Application::poll_ara() {
    if(!ara_)return false;
    const bool dirty=ara_->poll();
    if(dirty)unsaved_=true;
    auto state=engine_->state();if(state.loop)ara_cycle_=state.loop;
    bool cycling=state.loop.has_value();
    const auto rate=services_.projects->state().project->sample_rate;
    auto sample=[&](double seconds){require(std::isfinite(seconds)&&seconds>=0&&seconds<=static_cast<double>(max_sample)/rate,"Invalid ARA transport position");return static_cast<Sample>(std::llround(seconds*rate));};
    for(const auto& request:ara_->take_transport_requests()){
        switch(request.action){
            case ara::TransportAction::play:play();break;
            case ara::TransportAction::stop:pause();break;
            case ara::TransportAction::seek:seek(sample(request.position));break;
            case ara::TransportAction::cycle_range:{require_not_recording();const LoopRange range{sample(request.position),sample(request.position+request.duration)};require(std::isfinite(request.duration)&&request.duration>0&&range.end>range.start,"Invalid ARA loop range");ara_cycle_=range;if(cycling)services_.transport->set_loop(range);break;}
            case ara::TransportAction::cycle_enabled:require_not_recording();cycling=request.enabled;if(cycling)require(ara_cycle_.has_value(),"ARA loop range is not set");services_.transport->set_loop(cycling?ara_cycle_:std::nullopt);break;
        }
    }
    if(engine_->try_state(state))ara_->transport(*services_.projects->state().project,state);
    return dirty;
}
bool Application::open_ara_editor(const std::string& source,const Id& clip,void* parent,int& width,int& height) {
    require(ara_!=nullptr,"No ARA binding"); return ara_->open_editor(source,clip,parent,width,height);
}
void Application::close_ara_editor(const std::string& source) { if (ara_) ara_->close_editor(source); }
bool Application::resize_ara_editor(const std::string& source,int& width,int& height) {return ara_&&ara_->resize_editor(source,width,height);}
void Application::close_ara_editors() { if (ara_) ara_->close_editors(); }
void Application::select_ara_clip(const std::string& source,const Id& clip) { if(!ara_)synchronize_ara();require(ara_!=nullptr,"No ARA binding");ara_->select_clip(source,clip); }
void Application::set_ara_preparation(std::shared_ptr<std::atomic<bool>> cancel,std::function<void()> wait) {
    ara_cancel_=std::move(cancel);ara_wait_=std::move(wait);if(ara_)ara_->set_preparation(ara_cancel_,ara_wait_);
}
#endif
Id Application::add_audio_track(std::string name) {
    require(!name.empty() && name.size() <= 4096,"enter a track name");
    auto id = new_id(); edit(AddTrack{{id,std::move(name),TrackKind::audio,{}}}); return id;
}
Id Application::add_instrument_track(std::string name) {
    require(!name.empty()&&name.size()<=4096,"enter a track name");
    auto id=new_id();edit(AddTrack{{id,std::move(name),TrackKind::instrument,{}}});return id;
}
Id Application::add_instrument_track(std::string name,NativeInsert instrument) {
    require_not_playing();require_not_recording();
    require(!name.empty()&&name.size()<=4096,"enter a track name");
    require(instrument.kind==InsertKind::vst3,"Choose a VST3 instrument");instrument.validate();
#ifndef MRS_HAS_VST3
    throw std::invalid_argument("This build has no VST3 support");
#else
    auto candidate=*services_.projects->state().project;
    require(std::count_if(candidate.tracks.begin(),candidate.tracks.end(),[](const auto& t){return t.kind!=TrackKind::midi;})<static_cast<std::ptrdiff_t>(audio::max_mixer_tracks),"mixer supports up to 128 audio tracks and buses");
    const auto id=new_id();Track track{id,std::move(name),TrackKind::instrument,{}};track.inserts={std::move(instrument)};
    candidate.tracks.push_back(track);candidate.validate();
    const auto c=device_config_.value_or(audio::DeviceConfig{0,candidate.sample_rate,128,{}, {0,1}});
    if(device_)device_->stop();
    const auto position=engine_->state();
    bool prepared_engine=false;
    try {
        capture_insert_state(candidate,{},true);
        auto state=std::make_shared<const processing::GraphState>(processing::insert_graph(track.inserts));
        auto synth=std::make_shared<processing::PreparedGraph>(processing::GraphSnapshot{state,0,false,false},processing::ProcessConfig{c.sample_rate,static_cast<std::uint32_t>(c.outputs.size()),c.buffer_frames,c.buffer_frames,true},processing::vst3_instrument_factory);
        // Reuse this exact validated instance; do not load the plugin again after commit.
        if(device_){
            insert_runtime_.emplace(id.value,InsertRuntime{synth,{}});prepared_engine=true;preparing_project_=&candidate;
            audio::RenderGraph graph;
            if(audio_name_=="Offline clock (no sound)"){prepare_mixer(graph);prepare_midi_clips(graph);prepare_inserts(graph,c,true);}
            else graph=render(c,true);
            engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);
            preparing_project_=nullptr;
            device_->start();
        }
        class Create final:public ICommand {
            Project candidate_;public:explicit Create(Project p):candidate_(std::move(p)){}
            std::string_view name()const override{return "Create instrument track";}
            void apply(Project& p)const override{p=candidate_;}
        };
        services_.projects->execute(Create{std::move(candidate)});unsaved_=true;
    } catch(...) {
        preparing_project_=nullptr;
        if(device_)device_->stop();
        insert_runtime_.erase(id.value);
        if(prepared_engine){try{rebuild_audio(true);}catch(...){disconnect();}}
        else if(device_)device_->start();
        throw;
    }
    sync_arm();publish_midi_routes();return id;
#endif
}
void Application::update_live_channels(const std::vector<Id>& owned,std::vector<Track> channels,bool explicit_parameters) {
    require(workspace_==Workspace::live && path_.empty(),"Live channels require a show runtime");
    require_not_playing();require_not_recording();
    require(device_ && device_config_ && audio_running() && audio_name_!="Offline clock (no sound)",
            "Connect the intended audio device before activating a Live channel");
    require(cancel_staged_playback(),"Finish the pending Playback transition first");
    cancel_live_insert_switch();
    require(!pending_live_insert_switch_.transition,"Finish the pending instrument switch first");
    require(channels.size()<=64,"Live supports at most 64 input channels");
    const auto before=services_.projects->state().project;
    auto candidate=*before;
    const auto ownedTrack=[&](const Id& id){return std::find(owned.begin(),owned.end(),id)!=owned.end();};
    require(std::none_of(candidate.clips.begin(),candidate.clips.end(),[&](const auto& clip){return ownedTrack(clip.track);}),
            "A Live input cannot own Playback clips");
    std::erase_if(candidate.tracks,[&](const auto& track){return ownedTrack(track.id);});
    std::vector<Id> changed;
    for(auto& track:channels) {
        require(track.kind==TrackKind::audio || track.kind==TrackKind::instrument,"Unsupported Live channel type");
        require(std::none_of(candidate.tracks.begin(),candidate.tracks.end(),[&](const auto& t){return t.id==track.id;}),
                "Duplicate Live channel or Playback ID collision");
        const auto old=std::find_if(before->tracks.begin(),before->tracks.end(),[&](const auto& t){return t.id==track.id;});
        if(old==before->tracks.end() || old->kind!=track.kind || old->inserts!=track.inserts)
            changed.push_back(track.id);
        candidate.tracks.push_back(std::move(track));
    }
    candidate.validate();
    require(candidate.tracks.size()<=audio::max_mixer_tracks,"Live + Playback exceeds the mixer channel budget");
    if(candidate==*before)return;
    require(device_info_.has_value(),"Audio device metadata unavailable");
    auto config=*device_config_;config.inputs=selected_inputs(candidate);
    audio::validate_device_config(*device_info_,config);validate_hardware(candidate,config);
    const auto oldConfig=*device_config_;
    const bool reopen=config.inputs!=oldConfig.inputs;
    class Projection final:public ICommand {
        Project next_;public:explicit Projection(Project p):next_(std::move(p)){}
        std::string_view name()const override{return "Configure Live channels";}
        void apply(Project& p)const override{p=next_;}
    };
    device_->stop();engine_->quiesce();
    const auto head=engine_->state();auto rollback=engine_->stopped_graph();
    // Scalar mixer updates do not rewrite the graph's construction snapshot.
    // A failed rebuild must restore the current committed mix, not that snapshot.
    rollback.master_gain=before->master_gain;
    std::size_t mixerIndex=0;
    for(const auto& track:before->tracks)if(track.kind!=TrackKind::midi) {
        rollback.mixer[mixerIndex]=track.mix;
        rollback.input_monitoring[mixerIndex]=track.input_monitor;
        rollback.midi_monitor[mixerIndex]=track.midi_monitor;
        for(std::size_t j=0;j<track.sends.size();++j)
            {rollback.sends[mixerIndex][j].bypass=track.sends[j].bypass;rollback.sends[mixerIndex][j].gain=track.sends[j].bypass?0.f:track.sends[j].gain;}
        ++mixerIndex;
    }
    const auto oldApplied=applied_mix_revision_;
    auto oldRuntime=insert_runtime_;auto oldMixer=mixer_tracks_;auto oldPrepared=prepared_;
    bool closed=false;
    try {
        capture_insert_state(candidate,{},true);
        for(auto& track:candidate.tracks) {
            if(std::find(changed.begin(),changed.end(),track.id)==changed.end())continue;
            std::shared_ptr<processing::PreparedGraph> graph;
            if(!track.inserts.empty())graph=std::make_shared<processing::PreparedGraph>(
                processing::GraphSnapshot{std::make_shared<const processing::GraphState>(processing::insert_graph(track.inserts)),0,false,false},
                processing::ProcessConfig{config.sample_rate,static_cast<std::uint32_t>(config.outputs.size()),config.buffer_frames,config.buffer_frames,track.kind==TrackKind::instrument}
#ifdef MRS_HAS_VST3
                ,processing::hosted_factory
#else
                ,processing::native_factory
#endif
                ,explicit_parameters
            );
            if(explicit_parameters && graph)capture_vst_settings(track.inserts,graph->capture());
            insert_runtime_[track.id.value]={std::move(graph),{}};
        }
        std::erase_if(insert_runtime_,[&](const auto& entry){return !entry.first.empty() &&
            std::none_of(candidate.tracks.begin(),candidate.tracks.end(),[&](const auto& track){return track.id.value==entry.first;});});
        insert_runtime_.try_emplace(std::string{},InsertRuntime{});
        preparing_project_=&candidate;auto graph=render(config,true);preparing_project_=nullptr;
        Projection command{candidate};auto transaction=services_.projects->prepare_transaction(&command);
        // Capturing/materializing explicit controls can normalize a requested
        // channel profile back to the committed project. The prepared runtime
        // still needs publication, but that no-op needs no model transaction.
        if(reopen){device_->close();closed=true;}
        for(const auto& track:candidate.tracks)if(track.kind==TrackKind::instrument) {
            const auto& runtime=insert_runtime_.at(track.id.value);if(runtime.graph)runtime.graph->panic();
        }
        engine_->prepare({config.sample_rate,static_cast<std::uint32_t>(config.inputs.size()),static_cast<std::uint32_t>(config.outputs.size()),8192,config.buffer_frames,config.processing_workers},std::move(graph),head);
        if(reopen)device_->open(config,engine_);
        try {
            if(transaction)transaction->commit();
            device_config_=config;device_->start();
            if(transaction)transaction->finish();
        } catch(...) {if(transaction)transaction->rollback();throw;}
    } catch(...) {
        const auto error=std::current_exception();preparing_project_=nullptr;
        try {
            device_->stop();engine_->quiesce();
            insert_runtime_=std::move(oldRuntime);mixer_tracks_=std::move(oldMixer);prepared_=std::move(oldPrepared);applied_mix_revision_=oldApplied;
            if(closed)device_->close();
            engine_->prepare({oldConfig.sample_rate,static_cast<std::uint32_t>(oldConfig.inputs.size()),static_cast<std::uint32_t>(oldConfig.outputs.size()),8192,oldConfig.buffer_frames,oldConfig.processing_workers},std::move(rollback),head);
            if(closed)device_->open(oldConfig,engine_);
            device_config_=oldConfig;device_->start();
        }catch(...){disconnect();}
        std::rethrow_exception(error);
    }
    sync_arm();publish_midi_routes();unsaved_=true;
}
void Application::set_midi_input(const Id& id,std::string port,int channel,bool monitor){
    require(!services_.projects->state().project->freeze_for(id),"Unfreeze the instrument before changing its MIDI input");
    require_not_recording();
    const SetMidiInput command{id,std::move(port),channel,monitor};auto candidate=*services_.projects->state().project;
    command.apply(candidate);candidate.validate();services_.projects->execute(command);
    publish_mix();publish_midi_routes();
}
void Application::set_midi_output(const Id& id,std::string port,int channel){edit(SetMidiOutput{id,std::move(port),channel},{},true);publish_midi_routes();}
void Application::set_articulation_map(const Id& id,std::optional<ArticulationMap> map){
    struct Command final : ICommand {
        Id track;
        std::optional<ArticulationMap> value;
        std::string_view name() const override{return "Set articulation map";}
        void apply(Project& p) const override{
            auto it=std::ranges::find(p.tracks,track,&Track::id);
            require(it!=p.tracks.end(),"Missing instrument");
            it->articulations=value;
        }
    } command;
    command.track=id;command.value=std::move(map);
    require_not_recording();
    auto candidate=*services_.projects->state().project;
    command.apply(candidate);candidate.validate();
    if(candidate==*services_.projects->state().project||edit_clip_state(candidate,&command))return;
    edit_timing(std::move(candidate),&command,{},true,true,true);
}
void Application::set_articulations(const Id& id,std::vector<ArticulationEvent> events,int lanes){
    const auto p=services_.projects->state().project;
    const auto it=std::ranges::find(p->clips,id,&Clip::id);
    require(it!=p->clips.end()&&it->midi,"Missing MIDI clip");
    std::vector<ArticulationEdit> edits;
    edits.push_back({id,std::move(events)});
    edit_track_articulations(it->track,std::move(edits),lanes);
}
void Application::edit_track_articulations(const Id& track,std::vector<ArticulationEdit> edits,int lanes,
                                            std::optional<std::vector<std::string>> names){
    struct Command final : ICommand {
        Id track;
        std::vector<ArticulationEdit> edits;
        int count{};
        std::optional<std::vector<std::string>> labels;
        std::string_view name() const override{return "Edit articulations";}
        void apply(Project& p) const override{
            if(labels){
                auto it=std::ranges::find(p.tracks,track,&Track::id);
                require(it!=p.tracks.end(),"Missing articulation track");
                it->articulation_lane_names=*labels;
            }
            int shared=1;
            for(const auto& c:p.clips)if(c.track==track&&c.midi)shared=std::max(shared,c.midi->articulation_lanes);
            for(auto& c:p.clips)if(c.track==track&&c.midi)c.midi->articulation_lanes=count?count:shared;
            for(const auto& change:edits){
                auto it=std::ranges::find(p.clips,change.clip,&Clip::id);
                require(it!=p.clips.end()&&it->track==track&&it->midi,"Missing MIDI clip on track");
                it->midi->articulations=change.events;
            }
        }
    } command;
    command.track=track;command.edits=std::move(edits);command.count=lanes;command.labels=std::move(names);
    for(auto& change:command.edits)
        std::ranges::sort(change.events,{},[](const auto& e){return std::pair{e.start,e.lane};});
    edit_clip_command(command);
}
void Application::set_track_drum_map(const Id& id, std::optional<DrumMapBinding> binding) {
    require_not_recording();
    // Display metadata only; do not prepare a graph or republish MIDI routes.
    services_.projects->execute(SetTrackDrumMap{id, std::move(binding)});
}
void Application::set_track_midi_drum_mode(const Id& id, bool active) {
    require_not_recording();
    const SetTrackMidiDrumMode command{id,active};
    const auto before=services_.projects->state().project;
    auto candidate=*before;command.apply(candidate);
    if(candidate==*before)return;
    if(edit_clip_state(candidate,&command))return;
    edit_timing(std::move(candidate),&command,{},true,true,true);
}
void Application::set_track_midi_note_color_mode(const Id& id, MidiNoteColorMode mode) {
    require_not_recording();
    // Display metadata only: no audio graph or MIDI-route publication.
    services_.projects->execute(SetTrackMidiNoteColorMode{id, mode});
}
void Application::reconnect_midi(){require_not_recording();require_not_playing();clear_temporary_cc();midi_inputs_.reset();midi_route_revision_=~std::uint64_t{};rebuild_audio(true);if(midi_outputs_)midi_outputs_->reconnect();publish_midi_routes();}
std::string Application::midi_output_status(const Id& id)const{
    const auto p=services_.projects->state().project;const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& track){return track.id==id;});
    if(t==p->tracks.end()||t->midi_output.empty())return "MIDI out: off";
    const auto channel=t->midi_output_channel<0?std::string{"Original"}:std::to_string(t->midi_output_channel+1);
    return (device_config_?(midi_outputs_?midi_outputs_->status(t->midi_output):"MIDI out: opening"):"MIDI out: audio disconnected")+" / "+channel;
}
std::string Application::midi_status(const Id& id)const{
    const auto p=services_.projects->state().project;const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& track){return track.id==id;});
    if(t!=p->tracks.end()&&t->kind==TrackKind::audio&&!t->control.port.empty())
        return midi_inputs_?midi_inputs_->status(t->control.port):"MIDI: audio disconnected";
    if(t==p->tracks.end()||t->kind!=TrackKind::instrument)return {};
    if(!t->midi_output.empty())return midi_output_status(id)+" | "+(t->midi_input.empty()?"Input off":t->midi_monitor?"Thru on":"Thru off");
    if(auto error=instrument_errors_.find(id.value);error!=instrument_errors_.end())return "Instrument unavailable: "+error->second;
    if(t->inserts.empty())return "Choose instrument in Mix";
    if(!t->midi_monitor&&!track_armed(id))return "MIDI: monitor off";
    if(t->midi_input.empty())return "MIDI: off";
    auto name=t->midi_input;
    if(name.starts_with("winmm:")){auto begin=std::size_t{0};for(int part=0;part<3&&begin!=std::string::npos;++part){const auto colon=name.find(':',begin);begin=colon==std::string::npos?colon:colon+1;}const auto end=name.rfind(':');if(begin!=std::string::npos&&end>=begin)name=name.substr(begin,end-begin);}
    const auto channel=t->midi_channel<0?std::string{"All"}:std::to_string(t->midi_channel+1);
    if(!device_config_)return "MIDI: "+name+" / "+channel+" | audio disconnected";
    return (midi_inputs_?midi_inputs_->status(t->midi_input):"MIDI: opening")+" | "+name+" / "+channel;
}
void Application::publish_midi_routes(){
    const auto snapshot=services_.projects->state();const auto generation=engine_->midi_generation();
    if(snapshot.revision==midi_route_revision_&&generation==midi_route_generation_)return;
    std::vector<MidiInputRoute> routes;std::vector<MidiOutputRoute> outputs;std::size_t index=0;
    for(const auto& track:snapshot.project->tracks)if(track.kind!=TrackKind::midi){if(track.kind==TrackKind::instrument&&!snapshot.project->freeze_for(track.id)&&!track.midi_input.empty())routes.push_back({track.midi_input,index,track.midi_channel});if(!track.midi_output.empty())outputs.push_back({track.midi_output,index,track.midi_output_channel});++index;}
    if(workspace_!=Workspace::live&&!performance_plan_){
        index=0;
        for(const auto& track:snapshot.project->tracks)if(track.kind!=TrackKind::midi){
            if(track.kind==TrackKind::audio&&!track.control.port.empty()&&!snapshot.project->freeze_for(track.id))
                routes.push_back({track.control.port,index,track.control.channel,true});
            ++index;
        }
    }
    if(!device_config_){routes.clear();outputs.clear();}
    if(!routes.empty()&&!midi_inputs_)midi_inputs_=std::make_unique<MidiInputs>(engine_);
    std::vector<ArrangerMidiInputRoute> arrangers;
    std::bitset<audio::max_mixer_tracks> arranged_tracks;
    if(workspace_!=Workspace::live&&!performance_plan_){
        const auto mixer_index=[&](const Id& id)->std::optional<std::size_t>{
            const auto track=std::find_if(snapshot.project->tracks.begin(),snapshot.project->tracks.end(),
                                          [&](const Track& t){return t.id==id;});
            const auto index=std::find(mixer_tracks_.begin(),mixer_tracks_.end(),id);
            if(track==snapshot.project->tracks.end()||track->kind!=TrackKind::instrument||
               index==mixer_tracks_.end()||snapshot.project->freeze_for(id))return {};
            return static_cast<std::size_t>(index-mixer_tracks_.begin());
        };
        const auto has_input=[&](std::size_t mixer){
            return std::ranges::any_of(routes,[&](const MidiInputRoute& route){return !route.control_only&&route.track==mixer;});
        };
        const auto has_destination=[](const auto& destinations){
            return std::ranges::any_of(destinations,[](const auto& tracks){return !tracks.empty();});
        };
        for(const auto& track:snapshot.project->tracks)
            if(audio::arranger_replaces_track_midi(*snapshot.project,track))
                if(const auto destination=mixer_index(track.id))arranged_tracks.set(*destination);
        for(const auto& arranger:snapshot.project->smart_arrangers){
            auto destinations=audio::arranger_destinations(*snapshot.project,mixer_tracks_,arranger);
            if(!has_destination(destinations))continue;
            const auto source=mixer_index(*arranger.lead);
            if(!source||!has_input(*source))continue;
            const auto recording=std::ranges::any_of(midi_captures_,[&](const auto& take){return take.track==*arranger.lead&&!take.recorder->controller_write();});
            const auto lead=std::ranges::find(snapshot.project->tracks,*arranger.lead,&Track::id);
            const bool automatic=arranger.input==SmartArrangerInput::track;
            arrangers.push_back({*source,std::move(destinations),arranger.distribution,
                arranger.input==SmartArrangerInput::live_direct ? std::nullopt : std::optional{arranger.settings},
                false,arranger.id,automatic,recording,!automatic||recording||lead->midi_monitor||track_armed(lead->id),
                arranger.type==SmartArrangerType::bass,-1,
                arranger.bass_chromatic,arranger.bass_root_chromatic,arranger.bass_tessitura});
            if(arrangers.back().melody)
                arrangers.back().prepare_prelisten(*snapshot.project,prelisten_ticks(*arranger.lead));
            if(arrangers.back().bass){
                auto& route=arrangers.back();
                route.bass_record_degrees=bass_record_degrees(arranger.id);
                route.articulation_keys=instrument_articulation_keys(lead->id);
                if(lead->articulations)for(const auto& row:lead->articulations->rows){
                    if(row.channel<0){for(auto& channel:route.articulation_keys)channel.set(row.pitch);}
                    else route.articulation_keys[row.channel].set(row.pitch);
                }
            }else if(automatic){
                auto& route=arrangers.back();
                const Timeline time(snapshot.project->time,snapshot.project->sample_rate);
                for(const auto& clip:snapshot.project->clips)if(clip.track==*arranger.lead&&clip.midi&&!clip.muted){
                    const auto& midi=*clip.midi;
                    (clip.smart_arranger_enabled?route.arranger_on:route.arranger_off).emplace_back(
                        time.to_samples(midi.start),time.to_samples(midi.start+midi.length));
                }
                if(route.arranger_off.empty())route.arranger_on.clear();
            }
        }
        if(snapshot.project->smart_arrangers.empty()&&live_arranger_preview_&&live_arranger_store_.lock()==services_.projects){
            const auto& preview=*live_arranger_preview_;
            if(const auto source=mixer_index(preview.source_track);source&&has_input(*source)){
                ArrangerMidiInputRoute candidate{*source,{},preview.distribution,preview.melody,true};
                for(std::size_t voice=0;voice<candidate.destinations.size();++voice)
                    if(const auto& id=preview.destinations[voice])
                        if(const auto destination=mixer_index(*id))candidate.destinations[voice].push_back(*destination);
                if(has_destination(candidate.destinations)){
                    if(candidate.melody)candidate.prepare_prelisten(*snapshot.project,prelisten_ticks(preview.source_track));
                    arrangers.push_back(std::move(candidate));
                }
            }
        }
    }
    if(std::ranges::any_of(arrangers,[](const auto& route){return route.melody.has_value();})){
        const auto& previous=live_arranger_harmony_source_;
        if(!previous||previous->sample_rate!=snapshot.project->sample_rate||
           previous->time!=snapshot.project->time||previous->chords!=snapshot.project->chords||previous->keys!=snapshot.project->keys)
            live_arranger_harmony_=std::make_shared<audio::LiveVoicingTimeline>(*snapshot.project);
        live_arranger_harmony_source_=snapshot.project;
    }else{
        live_arranger_harmony_.reset();live_arranger_harmony_source_.reset();
    }
    if(control_learn_){
        const auto& [id,key]=*control_learn_;
        const auto t=std::ranges::find(snapshot.project->tracks,id,&Track::id);
        if(t==snapshot.project->tracks.end()||workspace_==Workspace::live||performance_plan_||
           snapshot.project->freeze_for(id)||t->control.port.empty()||
           (key.kind==TrackAutomationTarget::plugin&&std::ranges::find(t->inserts,key.instance,&NativeInsert::id)==t->inserts.end())||
           (key.kind==TrackAutomationTarget::send&&std::ranges::find(t->sends,key.instance,&Track::Send::bus)==t->sends.end()))
            control_learn_.reset();
    }
    if(automation_learn_&&midi_inputs_){
        const auto learnedTrack=std::ranges::find(mixer_tracks_,automation_learn_->track);
        if(learnedTrack==mixer_tracks_.end()||workspace_==Workspace::live||performance_plan_)clear_temporary_cc();
        else midi_inputs_->update_cc_learn_track(static_cast<std::size_t>(learnedTrack-mixer_tracks_.begin()));
    }
    if(midi_inputs_)midi_inputs_->routes(std::move(routes),generation,std::move(arrangers),arranged_tracks,live_arranger_harmony_);
    if(!outputs.empty()&&!midi_outputs_)midi_outputs_=std::make_unique<MidiOutputs>(external_midi_);
    if(midi_outputs_)midi_outputs_->routes(std::move(outputs),generation);
    midi_route_revision_=snapshot.revision;midi_route_generation_=generation;
}
void Application::set_live_arranger_preview(std::optional<LiveArrangerPreview> preview){
    if(!preview&&!live_arranger_preview_)return;
    require(!preview||(workspace_!=Workspace::live&&!performance_plan_),"Live Smart Arranger preview is Studio-only");
    require_not_playing();require_not_recording();
    const auto project=services_.projects->state().project;
    const auto instrument=[&](const Id& id)->const Track*{
        const auto track=std::find_if(project->tracks.begin(),project->tracks.end(),
                                      [&](const Track& t){return t.id==id;});
        return track!=project->tracks.end()&&track->kind==TrackKind::instrument&&!project->freeze_for(id)?&*track:nullptr;
    };
    if(preview){
        const auto* source=instrument(preview->source_track);
        require(source&&!source->midi_input.empty(),"Choose an instrument track with a MIDI input");
        require(preview->distribution>=audio::DirectMidiDistribution::top_down&&
                preview->distribution<=audio::DirectMidiDistribution::fill_four,"Invalid Direct Router mode");
        if(preview->melody)(void)audio::LiveMelodyVoicing(*preview->melody);
        std::set<std::string> selected;
        for(const auto& id:preview->destinations)if(id)
            require(instrument(*id)&&selected.insert(id->value).second,"Choose distinct unfrozen instrument destinations");
        require(!selected.empty(),"Choose at least one Smart Arranger destination");
    }
    live_arranger_store_=services_.projects;
    live_arranger_preview_=std::move(preview);
    midi_route_revision_=~std::uint64_t{};
    publish_midi_routes();
}
void Application::set_smart_arranger(SmartArranger arranger){
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Arranger is Studio-only");
    require_not_recording();
    edit(SetSmartArranger{std::move(arranger)}, {}, true);
    smart_voicing_preview_.reset();
    live_arranger_preview_.reset();
}
// A live input switch, like record arm. Do not edit the project or rebuild the
// graph during a take, and never carry a switch into a different project.
bool Application::bass_record_degrees(const Id& id) const {
    return bass_input_store_.lock()==services_.projects&&bass_input_enabled_.contains(id.value);
}
double Application::track_prelisten(const Id& id) const {
    if(prelisten_store_.lock()!=services_.projects)return 0.;
    const auto at=track_prelisten_.find(id.value);
    return at==track_prelisten_.end()?0.:at->second;
}
int Application::prelisten_division(const Id& id) const {
    const auto at=prelisten_divisions_.find(id.value);
    return prelisten_store_.lock()==services_.projects&&at!=prelisten_divisions_.end()?at->second:32;
}
double Application::prelisten_ticks(const Id& id) const {
    const auto division=prelisten_division(id);
    return workspace_==Workspace::live||division==prelisten_off?0.:4.*ppq/division*(1.+track_prelisten(id)/100.);
}
std::vector<double> Application::prelisten_schedule(std::span<const Id> tracks) const {
    std::vector<double> result;result.reserve(tracks.size());
    for(const auto& track:tracks)result.push_back(prelisten_ticks(track));
    return result;
}
void Application::set_track_prelisten(const Id& id,double percent,int division){
    require(workspace_!=Workspace::live&&!performance_plan_,"Pre-listen is Studio-only");
    const auto project=services_.projects->state().project;
    require(std::ranges::find(project->tracks,id,&Track::id)!=project->tracks.end(),"Unknown pre-listen track");
    require(percent>=0.&&percent<=max_prelisten,"Invalid pre-listen percentage");
    if(!division)division=prelisten_division(id);
    require(valid_prelisten_division(division),"Invalid pre-listen division");
    if(track_prelisten(id)==percent&&division==prelisten_division(id))return;
    if(prelisten_store_.lock()!=services_.projects){
        track_prelisten_.clear();prelisten_divisions_.clear();
        prelisten_store_=services_.projects;
    }
    const auto old_percent=track_prelisten(id);const auto old_division=prelisten_division(id);
    track_prelisten_[id.value]=percent;prelisten_divisions_[id.value]=division;
    midi_route_revision_=~std::uint64_t{};
    const bool riff_clips=std::ranges::any_of(project->clips,[&](const auto& clip){
        return clip.track==id&&clip.midi&&clip.midi->riff_adapt_enabled&&!clip.muted;});
    const bool arranged_clips=std::ranges::any_of(project->smart_arrangers,[&](const auto& arranger){
        return arranger.enabled&&arranger.lead==id&&arranger.input==SmartArrangerInput::track;
    })&&std::ranges::any_of(project->clips,[&](const auto& clip){
        return clip.track==id&&clip.midi&&clip.smart_arranger_enabled&&!clip.muted;
    });
    try {
        if((arranged_clips||riff_clips)&&!recording()&&device_)rebuild_audio(true);
        publish_midi_routes();
    }catch(...){
        track_prelisten_[id.value]=old_percent;prelisten_divisions_[id.value]=old_division;
        midi_route_revision_=~std::uint64_t{};publish_midi_routes();throw;
    }
    unsaved_=true;
}
void Application::set_bass_record_degrees(const Id& id,bool enabled){
    require(workspace_!=Workspace::live&&!performance_plan_,"Bass recording is Studio-only");
    const auto p=services_.projects->state().project;
    const auto at=std::ranges::find(p->smart_arrangers,id,&SmartArranger::id);
    require(at!=p->smart_arrangers.end()&&at->type==SmartArrangerType::bass,"Choose a Bass arranger");
    if(bass_record_degrees(id)==enabled)return;
    if(bass_input_store_.lock()!=services_.projects){
        bass_input_enabled_.clear();
        bass_input_store_=services_.projects;
    }
    if(enabled)bass_input_enabled_.insert(id.value);
    else bass_input_enabled_.erase(id.value);
    midi_route_revision_=~std::uint64_t{};
    publish_midi_routes();
}
void Application::set_smart_arranger_bass_options(const Id& id,bool chromatic,int tessitura){
    const auto project=services_.projects->state().project;
    const auto found=std::ranges::find(project->smart_arrangers,id,&SmartArranger::id);
    require(found!=project->smart_arrangers.end()&&found->type==SmartArrangerType::bass,"Choose a Bass arranger");
    require(tessitura>=-1&&tessitura<=127,"Invalid Bass tessitura");
    if(found->bass_chromatic==chromatic&&found->bass_tessitura==tessitura)return;
    auto arranger=*found;
    arranger.bass_chromatic=chromatic;
    arranger.bass_tessitura=tessitura;
    set_smart_arranger(std::move(arranger));
}
void Application::select_smart_voicing_main(const Id& owner,std::optional<Id> lead){
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Voicing is Studio-only");
    require_not_recording();
    const auto project=services_.projects->state().project;
    const auto found=std::ranges::find(project->smart_arrangers,owner,&SmartArranger::owner);
    struct SelectMain final:ICommand {
        SmartArranger value;
        std::string_view name() const override{return "Add Smart Arranger";}
        void apply(Project& p) const override{
            SetSmartArranger{value}.apply(p);
            if(value.lead){
                const auto track=std::ranges::find(p.tracks,*value.lead,&Track::id);
                if(track!=p.tracks.end()&&track->kind==TrackKind::instrument)
                    SetArrangerPart{track->id,ArrangerPartSource{value.id,"v1"}}.apply(p);
            }
        }
    } command;
    if(found!=project->smart_arrangers.end())command.value=*found;
    else {
        std::string name="Smart Arranger";
        for(int number=2;std::ranges::find(project->smart_arrangers,name,&SmartArranger::name)!=project->smart_arrangers.end();++number)
            name="Smart Arranger "+std::to_string(number);
        command.value={new_id(),std::move(name),owner,lead};
    }
    command.value.enabled=true;
    command.value.input=SmartArrangerInput::track;
    if(lead)command.value.lead=std::move(lead);
    edit(command,{},true);
    smart_voicing_preview_.reset();
    live_arranger_preview_.reset();
}
void Application::remove_smart_arranger(const Id& id){
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Arranger is Studio-only");
    require_not_recording();
    edit(RemoveSmartArranger{id}, {}, true);
}
void Application::set_track_arranger_part(const Id& track,std::optional<ArrangerPartSource> part){
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Arranger is Studio-only");
    require_not_recording();
    edit(SetArrangerPart{track,std::move(part)}, {}, true);
}
bool Application::set_smart_voicing_settings(const Id& id,SmartVoicingSettings settings){
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Voicing is Studio-only");
    const auto project=services_.projects->state().project;
    const auto instance=std::ranges::find(project->smart_arrangers,id,&SmartArranger::id);
    require(instance!=project->smart_arrangers.end()&&instance->input==SmartArrangerInput::track,
            "Add Smart Arranger before editing settings");
    if(instance->settings==settings)return true;
    auto next=*instance;
    next.settings=std::move(settings);
    SetSmartArranger command{next};
    if(recording()){
        services_.projects->execute(command);
        return true;
    }
    auto candidate=*project;
    command.apply(candidate);
    if(edit_clip_state(candidate,&command))return true;
    if(engine_->state().playback==PlaybackState::playing)return false;
    edit(command,{},true);
    return true;
}
Id Application::duplicate_arranger_tracks(const Id& root){
    require(workspace_!=Workspace::live&&!performance_plan_,"Track duplication is Studio-only");
    require_not_recording();
    require_not_playing();
    const auto published=services_.projects->state().project;
    auto snapshot=*published;
    capture_insert_state(snapshot);
    const auto* source=&snapshot;
    struct Duplicate final:ICommand {
        Project value;
        std::string_view name() const override{return "Duplicate tracks";}
        void apply(Project& p) const override{p=value;}
    } command;
    command.value=*published;
    const auto by_id=[](const Id& left,const Id& right){return left.value<right.value;};
    std::map<Id,Id,decltype(by_id)> folders,tracks,arrangers;
    const bool folder=std::ranges::find(source->folders,root,&Folder::id)!=source->folders.end();
    if(folder){
        folders.emplace(root,new_id());
        for(bool changed=true;changed;){
            changed=false;
            for(const auto& item:source->folders)if(item.parent&&folders.contains(*item.parent)&&!folders.contains(item.id)){
                folders.emplace(item.id,new_id());changed=true;
            }
        }
        for(const auto& track:source->tracks)
            if(track.folder&&folders.contains(*track.folder))tracks.emplace(track.id,new_id());
    }else{
        require(std::ranges::find(source->tracks,root,&Track::id)!=source->tracks.end(),"Unknown track");
        tracks.emplace(root,new_id());
    }
    const auto remap=[](std::optional<Id>& value,const auto& ids){
        if(value)if(const auto match=ids.find(*value);match!=ids.end())value=match->second;
    };
    for(auto item:source->folders)if(folders.contains(item.id)){
        if(item.id==root)item.name+=" Copy";
        item.id=folders.at(item.id);
        remap(item.parent,folders);
        if(item.bus&&!tracks.contains(*item.bus))item.bus.reset();
        remap(item.bus,tracks);
        command.value.folders.push_back(std::move(item));
    }
    for(auto item:source->smart_arrangers)if(folders.contains(item.owner)||tracks.contains(item.owner)){
        // A single track copy keeps its incoming assignment. Only a group
        // copy remaps internal Arranger references.
        if(!folder)continue;
        const auto id=new_id();
        arrangers.emplace(item.id,id);
        item.id=id;
        if(item.name.size()<=123)item.name+=" Copy";
        item.owner=folders.contains(item.owner)?folders.at(item.owner):tracks.at(item.owner);
        remap(item.lead,tracks);
        command.value.smart_arrangers.push_back(std::move(item));
    }
    for(auto track:source->tracks)if(tracks.contains(track.id)){
        require(!source->freeze_for(track.id),"Unfreeze tracks before duplicating");
        if(track.id==root)track.name+=" Copy";
        track.id=tracks.at(track.id);
        remap(track.folder,folders);
        remap(track.output,tracks);
        for(auto& send:track.sends)if(tracks.contains(send.bus))send.bus=tracks.at(send.bus);
        for(auto& insert:track.inserts)insert.id=new_id();
        if(track.arranger_part&&arrangers.contains(track.arranger_part->arranger))
            track.arranger_part->arranger=arrangers.at(track.arranger_part->arranger);
        command.value.tracks.push_back(std::move(track));
    }
    for(auto clip:source->clips)if(tracks.contains(clip.track)){
        clip.id=new_id();
        clip.track=tracks.at(clip.track);
        if(clip.midi){
            for(auto& note:clip.midi->notes)note.id=new_id();
            if(clip.midi->bass_degree_source)
                for(auto& note:*clip.midi->bass_degree_source)note.id=new_id();
            for(auto& event:clip.midi->events)event.id=new_id();
        }
        command.value.clips.push_back(std::move(clip));
    }
    edit(command,{},true);
    return folder?folders.at(root):tracks.at(root);
}
Id Application::add_bus(std::string name) {
    require(!name.empty() && name.size() <= 4096,"enter a bus name");
    auto id = new_id(); edit(AddTrack{{id,std::move(name),TrackKind::bus,{}}}); return id;
}
void Application::set_track_output(const Id& id, std::optional<Id> output) { edit(SetTrackOutput{id,std::move(output)}); }
Id Application::add_fx_channel(std::string name) {
    require(!name.empty()&&name.size()<=4096,"enter an FX name");
    Track track{new_id(),std::move(name),TrackKind::bus,{}};track.fx_channel=true;
    const auto id=track.id;edit(AddTrack{std::move(track)});return id;
}
Id Application::add_return_send(const Id& source, std::string name) {
    require(!name.empty() && name.size() <= 4096,"enter a return name");
    class CreateReturn final : public ICommand {
    public:
        Id source; Track bus;
        CreateReturn(Id from, Track destination) : source(std::move(from)), bus(std::move(destination)) {bus.fx_channel=true;}
        std::string_view name() const override { return "Create return and send"; }
        void apply(Project& p) const override {
            auto t = std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& track) { return track.id == source; });
            require(t != p.tracks.end() && t->kind != TrackKind::midi,"send requires an audio channel");
            t->sends.push_back({bus.id,1,false}); p.tracks.push_back(bus);
        }
    };
    const auto id = new_id(); edit(CreateReturn{source,{id,std::move(name),TrackKind::bus,{}}}); return id;
}
void Application::edit_track_folders(const ICommand& command){
    require_not_recording();const auto before=services_.projects->state().project;auto candidate=*before;
    command.apply(candidate);candidate.validate();if(candidate==*before)return;auto presentation=candidate;presentation.folders=before->folders;
    if(presentation.tracks.size()==before->tracks.size())for(std::size_t i=0;i<presentation.tracks.size();++i)presentation.tracks[i].folder=before->tracks[i].folder;
    if(presentation==*before){auto document=snapshot();document.project=candidate;document.validate();services_.projects->execute(command);}
    else edit(command,{},true); // routing changes use the stopped/quiesced graph lifecycle
}
Id Application::create_track_folder(std::string name,const std::vector<Id>& tracks){
    Folder folder;folder.id=new_id();folder.name=std::move(name);edit_track_folders(CreateTrackFolder{folder,tracks});return folder.id;
}
void Application::move_tracks_to_folder(const std::vector<Id>& tracks,std::optional<Id> folder){edit_track_folders(MoveTracksToFolder{tracks,std::move(folder)});}
void Application::update_track_folder(const Id& id,std::string name,bool collapsed){edit_track_folders(UpdateTrackFolder{id,std::move(name),collapsed});}
void Application::remove_track_folder(const Id& id){edit_track_folders(RemoveTrackFolder{id});}
void Application::link_folder_bus(const Id& id,std::optional<Id> bus,bool create){
    std::optional<Track> channel;
    if(create){const auto p=services_.projects->state().project;const auto f=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& item){return item.id==id;});require(f!=p->folders.end(),"Unknown folder");
        channel.emplace();channel->id=new_id();channel->name=f->name+" Bus";channel->kind=TrackKind::bus;channel->folder=f->parent;bus=channel->id;}
    edit_track_folders(LinkFolderBus{id,std::move(bus),std::move(channel)});
}
void Application::remove_track(const Id& id) { edit(RemoveTrack{id}); }
void Application::remove_tracks(std::vector<Id> ids) { edit(RemoveTracks{std::move(ids)}); }
void Application::reorder_track(const Id& id, std::size_t index) {
    require_not_recording();auto candidate=*services_.projects->state().project;
    ReorderTrack{id,index}.apply(candidate);if(candidate==*services_.projects->state().project)return;
    edit(ReorderTrack{id,index},{},true);
}
void Application::set_track_color(const Id& id,std::optional<std::uint32_t> color){
    require_not_recording();require(!color||*color<=0xFFFFFF,"Invalid channel RGB");
    struct Color final:ICommand{Id id;std::optional<std::uint32_t> color;std::string_view name()const override{return "Channel color";}void apply(Project& p)const override{auto t=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;});require(t!=p.tracks.end(),"Unknown channel");t->color=color;}} command;
    command.id=id;command.color=color;auto candidate=*services_.projects->state().project;command.apply(candidate);candidate.validate();
    if(candidate!=*services_.projects->state().project)services_.projects->execute(command);
}
bool Application::history_preserves_plugins(bool redo) const {
    const auto target=services_.projects->history_target(redo);if(!target)return true;
    const auto& current=*services_.projects->state().project;
    if(same_except_clips(current,*target)||same_metadata(current,*target)||same_mix_only(current,*target)||automation_only(current,*target))return true;
    if(history_changes_only_inputs(redo))return true;
    if(same_except_clips(*services_.projects->state().project,*target))return true;
    if(channel_order_only(*services_.projects->state().project,*target))return true;
    if(channel_color_only(*services_.projects->state().project,*target))return true;
    if(insert_order_only(*services_.projects->state().project,*target))return true;
    if(insert_parameters_only(*services_.projects->state().project,*target))return true;
    const auto name=services_.projects->history_name(redo);
    if(name==tempo_edit::Command::label)return true;
    if(name=="Audio clip fades"){auto prior=*services_.projects->state().project;if(prior.clips.size()==target->clips.size())for(std::size_t i=0;i<prior.clips.size();++i){prior.clips[i].fade_in=target->clips[i].fade_in;prior.clips[i].fade_out=target->clips[i].fade_out;prior.clips[i].fade_curves=target->clips[i].fade_curves;}if(prior==*target)return true;}
    if(name=="Edit MIDI notes"||name=="Musical note edit"||name=="Delete clip"||name=="Remove selected clips"||name=="Split MIDI clip"||name=="Merge MIDI clips"||name=="Duplicate clip"||name=="Split selected clips"||name=="Resize selected clips"||name.starts_with("AI proposal (")){auto prior=*services_.projects->state().project,after=*target;std::erase_if(prior.clips,[](const auto& c){return c.midi.has_value();});std::erase_if(after.clips,[](const auto& c){return c.midi.has_value();});prior.markers=after.markers;if(prior==after)return true;}
    auto time_before=*services_.projects->state().project;time_before.time=target->time;if(time_before==*target)return true;
    auto before=*services_.projects->state().project;before.folders=target->folders;
    if(before.tracks.size()==target->tracks.size())for(std::size_t i=0;i<before.tracks.size();++i)before.tracks[i].folder=target->tracks[i].folder;
    before.video=target->video;before.chords=target->chords;before.markers=target->markers;before.sections=target->sections;
    if(before.clips.size()==target->clips.size())for(std::size_t i=0;i<before.clips.size();++i){before.clips[i].color=target->clips[i].color;before.clips[i].name=target->clips[i].name;}
    return before==*target;
}
bool Application::history_changes_only_inputs(bool redo) const {
    const auto target=services_.projects->history_target(redo);if(!target)return true;
    auto before=*services_.projects->state().project,after=*target;
    for(auto& t:before.tracks){t.input_monitor=false;t.midi_input.clear();t.midi_channel=-1;t.midi_monitor=false;}
    for(auto& t:after.tracks){t.input_monitor=false;t.midi_input.clear();t.midi_channel=-1;t.midi_monitor=false;}
    return before==after;
}
namespace {
bool section_ranges_changed(const Project& a,const Project& b){if(a.sections.size()!=b.sections.size())return true;for(std::size_t i=0;i<a.sections.size();++i)if(a.sections[i].id!=b.sections[i].id||a.sections[i].start!=b.sections[i].start||a.sections[i].end!=b.sections[i].end)return true;return false;}
}
bool Application::history(bool redo) {
    require_not_recording();
    const auto target = services_.projects->history_target(redo);
    if (!target) return false;
    const auto& currentSnapshot=*services_.projects->state().project;
    if(services_.projects->history_name(redo)==tempo_edit::Command::label)return edit_timing(*target,nullptr,redo);
    // Pitch history changes the prepared audio, not just editor metadata.
    // Preserve the stopped-transport contract while regional PCM is pending.
    if(services_.projects->history_name(redo).starts_with("MR Pitch "))
        require_not_playing();
    if(currentSnapshot.clips!=target->clips&&same_except_clips(currentSnapshot,*target)&&
       !same_metadata(currentSnapshot,*target)&&edit_clip_state(*target,nullptr,redo))return true;
    if(edit_midi_velocities(currentSnapshot,*target,nullptr,redo))return true;
    if(services_.projects->history_name(redo)=="MIDI Control"){
        const bool changed=redo?services_.projects->redo():services_.projects->undo();
        if(changed)publish_midi_routes();
        return changed;
    }
    if(same_mix_only(currentSnapshot,*target)){
        const bool changed=redo?services_.projects->redo():services_.projects->undo();if(changed){publish_mix();cancel_insert_preview();}return changed;
    }
    if(same_metadata(currentSnapshot,*target)){
        if(section_ranges_changed(currentSnapshot,*target)){require_not_playing();require(!engine_->state().count_remaining,"End count-in before section history");require(!engine_->state().loop,"Turn off loop before section history");
            auto document=snapshot();document.project=*target;document.validate();}
        if(drum_playback_changed(currentSnapshot,*target)||
           (has_arranged_clip_playback(currentSnapshot)&&(currentSnapshot.chords!=target->chords||currentSnapshot.keys!=target->keys))){
            if(edit_clip_state(*target,nullptr,redo))return true;
            return edit_timing(*target,nullptr,redo,true,true,true);
        }
        return redo?services_.projects->redo():services_.projects->undo();
    }
    auto before = *services_.projects->state().project, after = *target;
    if(clip_automation::clips_and_envelopes_only(before,after)){
        require_not_playing();auto transaction=services_.projects->prepare_transaction(nullptr,redo);if(!transaction)return false;
        try{transaction->commit();rebuild_audio(true);transaction->finish();return true;}catch(...){transaction->rollback();try{rebuild_audio(true);}catch(...){disconnect();}throw;}
    }
    if(automation_only(before,after)){
        require_not_playing();const bool changed=redo?services_.projects->redo():services_.projects->undo();if(changed)rebuild_audio(true);return changed;
    }
    if(before.instrument_freezes!=after.instrument_freezes){
        commit_freeze_change(after,nullptr,redo);return true;
    }
#ifdef MRS_HAS_ARA
    if(before.ara_bindings!=after.ara_bindings){
        require_not_playing();auto transaction=services_.projects->prepare_transaction(nullptr,redo);if(!transaction)return false;
        if(!ara_){ara_=std::make_unique<ara::Arrangement>();ara_->set_preparation(ara_cancel_,ara_wait_);ara_->prefer_live(true);}
        try{ara_->restore_bindings(after.ara_bindings);transaction->commit();rebuild_audio(true);transaction->finish();return true;}
        catch(...){transaction->rollback();try{synchronize_ara();rebuild_audio(true);}catch(const std::exception& e){waveform_error_=std::string("ARA history rollback: ")+e.what();}throw;}
    }
#endif
    if(before!=after&&channel_order_only(before,after)){
        require_not_playing();const bool changed=redo?services_.projects->redo():services_.projects->undo();
        if(changed){sync_arm();rebuild_audio(true);}return changed;
    }
    if(before!=after&&insert_order_only(before,after)&&!insert_runtime_.empty()){
        require_not_playing();
        struct Order {
            InsertRuntime* runtime;
            std::vector<Id> before,after;
            const std::vector<NativeInsert>& old_slots;
            const std::vector<NativeInsert>& new_slots;
            void apply(bool forward){
                const auto& slots=forward?new_slots:old_slots;
                runtime->graph->reorder_serial(forward?after:before,slots);
                if(runtime->pending)runtime->pending=processing::insert_graph(slots);
            }
        };std::vector<Order> orders;
        const auto add=[&](std::optional<Id> id){const auto& old=insert_chain(before,id);const auto& next=insert_chain(after,id);if(old==next)return;
            const auto at=insert_runtime_.find(id?id->value:std::string{});require(at!=insert_runtime_.end()&&at->second.graph,"Missing insert runtime");
            Order order{&at->second,{},{},old,next};for(const auto& fx:old)order.before.push_back(fx.id);for(const auto& fx:next)order.after.push_back(fx.id);orders.push_back(std::move(order));};
        add({});for(const auto& t:before.tracks)if(t.kind!=TrackKind::midi)add(t.id);
        if(device_)device_->stop();
        engine_->quiesce();std::size_t applied{};
        try{for(auto& order:orders){order.apply(true);++applied;}
            const bool changed=redo?services_.projects->redo():services_.projects->undo();rebuild_audio(true);return changed;
        }catch(...){if(*services_.projects->state().project==before){while(applied){auto& order=orders[--applied];order.apply(false);}if(device_)device_->start();}throw;}
    }
    auto midi_before=before,midi_after=after;midi_before.markers=midi_after.markers;
    std::erase_if(midi_before.clips,[](const auto& clip){return clip.midi.has_value();});std::erase_if(midi_after.clips,[](const auto& clip){return clip.midi.has_value();});
    const auto historyName=services_.projects->history_name(redo);
    const bool midiEdit=historyName=="Delete clip"||historyName=="Remove selected clips"||historyName=="Split MIDI clip"||historyName=="Merge MIDI clips"||historyName=="Duplicate clip"||historyName=="Split selected clips"||historyName=="Resize selected clips";
    // Pure MIDI clip history (including single/group moves) uses the same
    // schedule-only publication as the forward edit. Audio clips and every
    // other project field must be unchanged; AI marker edits retain their
    // existing separate contract.
    const bool pureMidi=midi_before==midi_after&&before.markers==after.markers&&before.clips!=after.clips;
    if(pureMidi)return edit_timing(after,nullptr,redo,true,true);
    if((historyName.starts_with("AI proposal (")||midiEdit)&&midi_before==midi_after&&before.clips!=after.clips)return edit_timing(after,nullptr,redo,true,midiEdit);
    auto time_before=before;time_before.time=after.time;if(time_before==after&&before.time!=after.time)return edit_timing(after,nullptr,redo);
    // Chord/marker metadata has no DSP/MIDI/transport effect. Preserve processor state,
    // editors, playback and active loop for its history just as for its commands.
    auto metadata_before = before;
    metadata_before.folders = after.folders;
    metadata_before.chords = after.chords;
    metadata_before.video=after.video;metadata_before.markers = after.markers;metadata_before.sections=after.sections;
    if(metadata_before.tracks.size()==after.tracks.size())for(std::size_t i=0;i<after.tracks.size();++i){metadata_before.tracks[i].color=after.tracks[i].color;metadata_before.tracks[i].folder=after.tracks[i].folder;}
    if(metadata_before.clips.size()==after.clips.size())for(std::size_t i=0;i<after.clips.size();++i){metadata_before.clips[i].color=after.clips[i].color;metadata_before.clips[i].name=after.clips[i].name;}
    if (metadata_before == after){
        if(section_ranges_changed(before,after)){require_not_playing();require(!engine_->state().count_remaining,"End count-in before section history");require(!engine_->state().loop,"Turn off loop before section history");}
        auto document=snapshot();document.project=after;document.validate();
        return redo ? services_.projects->redo() : services_.projects->undo();
    }
    auto clip_before=before,clip_after=after;clip_before.clips.clear();clip_after.clips.clear();const bool clips_only=clip_before==clip_after;
    before.master_gain = after.master_gain = 1;
    const bool partitioned=device_config_&&device_config_->process_buffer_frames&&device_config_->processing_workers>=2&&audio_name_!="Offline clock (no sound)";
    auto route_before=before,route_after=after;
    for(auto& t:route_before.tracks){t.input_monitor=false;t.midi_input.clear();t.midi_channel=-1;t.midi_monitor=false;}
    for(auto& t:route_after.tracks){t.input_monitor=false;t.midi_input.clear();t.midi_channel=-1;t.midi_monitor=false;}
    const bool input_only=route_before==route_after;
    for (auto& t : before.tracks) { t.mix = {}; if(!partitioned||track_armed(t.id))t.input_monitor=false;t.midi_input.clear();t.midi_channel=-1;t.midi_monitor=false; for (auto& send : t.sends) {send.gain = 1;send.bypass=false;} }
    for (auto& t : after.tracks) { t.mix = {}; if(!partitioned||track_armed(t.id))t.input_monitor=false;t.midi_input.clear();t.midi_channel=-1;t.midi_monitor=false; for (auto& send : t.sends) {send.gain = 1;send.bypass=false;} }
    bool inserts_only=true;
    if(!parameter_only(before.master_inserts,after.master_inserts))inserts_only=false;
    before.master_inserts=after.master_inserts;
    if(before.tracks.size()!=after.tracks.size())inserts_only=false;
    else for(std::size_t i=0;i<before.tracks.size();++i){if(!parameter_only(before.tracks[i].inserts,after.tracks[i].inserts))inserts_only=false;before.tracks[i].inserts=after.tracks[i].inserts;}
    bool mix_only = inserts_only && before == after;
    if (mix_only && device_config_)for(const auto input:selected_inputs(*target))
        if(std::find(device_config_->inputs.begin(),device_config_->inputs.end(),input)==device_config_->inputs.end())mix_only=false;
    if (!mix_only) {
        require_not_playing();
        if (device_config_ && audio_name_ != "Offline clock (no sound)") validate_hardware(*target,*device_config_);
        if (device_ && device_config_ && audio_name_ != "Offline clock (no sound)") {
            auto c = *device_config_; c.inputs = selected_inputs(*target);
            require(device_info_.has_value(),"audio device unavailable"); audio::validate_device_config(*device_info_,c);
        }
    }
    struct ClearHistoryRetained {std::set<std::string>& keys;~ClearHistoryRetained(){keys.clear();}} clearHistoryRetained{retained_insert_keys_};
    retained_insert_keys_.clear();
    const auto& current=*services_.projects->state().project;
    if(current.master_inserts==target->master_inserts)retained_insert_keys_.insert(std::string{});
    for(const auto& t:target->tracks){const auto old=std::find_if(current.tracks.begin(),current.tracks.end(),[&](const auto& row){return row.id==t.id&&row.kind==t.kind;});
        if(old!=current.tracks.end()&&old->inserts==t.inserts)retained_insert_keys_.insert(t.id.value);}
    const bool changed = redo ? services_.projects->redo() : services_.projects->undo();
    if (changed) { sync_arm(); if (mix_only) {publish_mix();cancel_insert_preview();publish_midi_routes();} else rebuild_audio(clips_only||input_only); }
    return changed;
}
bool Application::undo() { finish_controls(true);control_learn_.reset();require(!automation_take_pending(),"Stop the automation take before Undo");return history(false); }
bool Application::redo() { finish_controls(true);control_learn_.reset();require(!automation_take_pending(),"Stop the automation take before Redo");return history(true); }
namespace {
class EditTrackAutomation final:public ICommand {
    Id id_;std::optional<TrackAutomationLane> lane_;bool expanded_{};
public:
    EditTrackAutomation(Id id,TrackAutomationLane lane):id_(std::move(id)),lane_(std::move(lane)){}
    EditTrackAutomation(Id id,bool expanded):id_(std::move(id)),expanded_(expanded){}
    std::string_view name()const override{return lane_?"Edit track automation":"Show track automation";}
    void apply(Project& p)const override{
        auto track=std::ranges::find(p.tracks,id_,&Track::id);
        require(track!=p.tracks.end()&&track->kind!=TrackKind::midi,"Missing mixer track");
        if(!lane_){track->automation_expanded=expanded_;return;}
        auto at=std::ranges::find(track->automation,lane_->target,&TrackAutomationLane::target);
        if(at==track->automation.end())track->automation.push_back(*lane_);else *at=*lane_;
    }
};
}
void Application::set_clip_plugin_automation(const Id& id,TrackAutomationLane lane){
    require_not_playing();require_not_recording();
    require(!automation_take_pending(),"Finish the automation take first");
    require(workspace_!=Workspace::live&&!performance_plan_,"Clip plugin automation is Studio-only");
    struct Command final:ICommand{
        Id id;TrackAutomationLane lane;
        Command(Id i,TrackAutomationLane l):id(std::move(i)),lane(std::move(l)){}
        std::string_view name()const override{return "Edit clip plugin automation";}
        void apply(Project& p)const override{
            const auto clip=std::ranges::find(p.clips,id,&Clip::id);
            require(clip!=p.clips.end(),"Missing automation clip");
            auto at=std::ranges::find(clip->automation,lane.target,&TrackAutomationLane::target);
            if(at==clip->automation.end())clip->automation.push_back(lane);else *at=lane;
        }
    };
    const auto p=services_.projects->state().project;
    const auto clip=std::ranges::find(p->clips,id,&Clip::id);
    require(clip!=p->clips.end(),"Missing automation clip");
    require(!p->freeze_for(clip->track),"Unfreeze before changing clip automation");
    const auto at=std::ranges::find(clip->automation,lane.target,&TrackAutomationLane::target);
    if(at!=clip->automation.end()&&*at==lane)return;
    edit(Command{id,std::move(lane)},{},true,true);
}
void Application::set_track_automation(const Id& id,TrackAutomationLane lane){
    require_not_playing();require_not_recording();require(!automation_take_pending(),"Finish the automation take first");edit(EditTrackAutomation{id,std::move(lane)},{},true,true);
}
void Application::set_track_automation_expanded(const Id& id,bool expanded){
    services_.projects->execute(EditTrackAutomation{id,expanded});
}
void Application::set_track_automation_view(const Id& id,AutomationKey target,bool visible,int height,std::uint32_t steps){
    const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,id,&Track::id);
    require(t!=p->tracks.end()&&t->kind!=TrackKind::midi,"Missing mixer track");
    const auto existing=std::ranges::find(t->automation,target,&TrackAutomationLane::target);
    TrackAutomationLane lane;lane.target=target;lane.color=target==TrackAutomationTarget::volume?0x91bbee:0xe4b879;
    if(existing!=t->automation.end())lane=*existing;
    else {
        lane.steps=steps;
        if(!target.instance.value.empty()){
            constexpr std::array<std::uint32_t,6> colors{0x69c7ad,0xd18cce,0xe2c36d,0x82abed,0xe88d7b,0x88cc76};
            lane.color=colors[t->automation.size()%colors.size()];
        }
    }
    if(existing!=t->automation.end()&&lane.visible==visible&&lane.height==height)return;
    lane.visible=visible;lane.height=height;
    services_.projects->execute(EditTrackAutomation{id,std::move(lane)});
}
AutomationMode Application::automation_mode(const Id& id,const AutomationKey& key)const{
    const auto armed=std::ranges::find_if(automation_writes_,[&](const auto& w){return !w.clip&&w.matches(id,key);});
    if(armed!=automation_writes_.end())return armed->mode;
    const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,id,&Track::id);
    if(t==p->tracks.end())return AutomationMode::off;
    const auto lane=std::ranges::find(t->automation,key,&TrackAutomationLane::target);
    return lane!=t->automation.end()&&lane->read?AutomationMode::read:AutomationMode::off;
}
bool Application::automation_take_pending()const noexcept{
    return std::ranges::any_of(automation_writes_,[](const auto& w){return w.active||w.changed||!w.segment.empty();});
}
float Application::automation_manual_value(const Id& id,const AutomationKey& key)const{
    const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,id,&Track::id);
    require(t!=p->tracks.end(),"Missing automation track");
    if(key.kind==TrackAutomationTarget::volume)return t->mix.gain;
    if(key.kind==TrackAutomationTarget::pan)return t->mix.pan;
    if(key.kind==TrackAutomationTarget::send){const auto s=std::ranges::find(t->sends,key.instance,&Track::Send::bus);require(s!=t->sends.end(),"Missing automated Send");return s->gain;}
    const auto infos=plugin_parameters(id,key.instance);const auto info=std::ranges::find(infos,key.parameter,&processing::ParameterInfo::id);
    require(info!=infos.end()&&info->automatable&&!info->hidden&&info->maximum>info->minimum,"Unavailable plugin parameter");
    float value=info->initial;
    if(std::ranges::find(t->control.bindings,key,&MidiBinding::target)!=t->control.bindings.end()||
       std::ranges::find(t->control.effects,key.instance)!=t->control.effects.end())return value;
    const auto graph=processing::insert_graph(t->inserts);const auto node=std::ranges::find(graph.nodes,key.instance,&processing::NodeState::id);
    if(node!=graph.nodes.end()){const auto param=std::ranges::find(node->parameters,key.parameter,&processing::ParameterValue::id);if(param!=node->parameters.end())value=param->value;}
    return std::clamp((value-info->minimum)/(info->maximum-info->minimum),0.f,1.f);
}
float Application::automation_control_value(const Id& id,const AutomationKey& key)const{
    if(const auto active=automation_write_value(id,key))return *active;

    const auto base=automation_manual_value(id,key);const auto p=services_.projects->state().project;
    const auto t=std::ranges::find(p->tracks,id,&Track::id);if(t==p->tracks.end())return base;
    const auto lane=std::ranges::find(t->automation,key,&TrackAutomationLane::target);
    if(lane==t->automation.end()||!lane->read)return base;
    const Timeline time(p->time,p->sample_rate);return envelope_value(*lane,time.to_ticks(engine_->state().sample),base);
}
namespace {
bool has_read_envelope(const Track& track,const AutomationKey& key){
    const auto lane=std::ranges::find(track.automation,key,&TrackAutomationLane::target);
    return lane!=track.automation.end()&&lane->read&&!lane->points.empty();
}
}
void Application::set_automation_control(const Id& id,const AutomationKey& key,float value,bool commit){
    if(write_automation_value(id,key,value,commit))return;
    const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,id,&Track::id);require(t!=p->tracks.end(),"Missing automation track");
    if(engine_->state().playback==PlaybackState::playing&&has_read_envelope(*t,key)&&automation_mode(id,key)==AutomationMode::read)return;
    if(key.kind==TrackAutomationTarget::volume||key.kind==TrackAutomationTarget::pan){
        auto mix=t->mix;if(key.kind==TrackAutomationTarget::volume)mix.gain=value;else mix.pan=value;
        if(commit)set_track_mix(id,mix);else preview_mix(id,mix,p->master_gain);return;
    }
    if(key.kind==TrackAutomationTarget::send){const auto send=std::ranges::find(t->sends,key.instance,&Track::Send::bus);require(send!=t->sends.end(),"Missing automated Send");
        if(commit)set_send_gain(id,static_cast<std::size_t>(send-t->sends.begin()),value);else preview_send_gain(id,key.instance,value);return;}
    // A drag previews on the existing VST3 editor queue. Only mouse-up
    // changes the project, retaining a single undo step.
    if(!commit){
        const auto runtime=insert_runtime_.find(id.value);
        if(runtime!=insert_runtime_.end()&&runtime->second.graph)
            runtime->second.graph->control_parameter(key.instance,key.parameter,value);
        return;
    }
    if(commit){const auto infos=plugin_parameters(id,key.instance);const auto info=std::ranges::find(infos,key.parameter,&processing::ParameterInfo::id);
        require(info!=infos.end()&&info->automatable,"Unavailable plugin parameter");
        set_plugin_parameter(id,key.instance,key.parameter,info->minimum+(info->maximum-info->minimum)*value);}
}
void Application::set_midi_control(const Id& id,MidiControl config){
    require(workspace_!=Workspace::live&&!performance_plan_,"MIDI Control requires Studio");
    struct Configure final:ICommand {
        Id track;MidiControl next;
        std::string_view name()const override{return "MIDI Control";}
        void apply(Project& p)const override{
            const auto t=std::ranges::find(p.tracks,track,&Track::id);
            require(t!=p.tracks.end()&&t->kind==TrackKind::audio,"Select an audio track");
            t->control=next;
        }
    } command;
    const auto p=services_.projects->state().project;
    const auto t=std::ranges::find(p->tracks,id,&Track::id);
    if(t!=p->tracks.end()&&!config.port.empty()&&config.port!=t->control.port&&config.effects.empty()){
        for(const auto& fx:t->inserts)
            if(fx.kind==InsertKind::vst3&&accepts_control_cc(id,fx.id))config.effects.push_back(fx.id);
    }
    command.track=id;command.next=std::move(config);
    finish_controls(true);
    services_.projects->execute(command);
    control_learn_.reset();unsaved_=true;publish_midi_routes();
}
bool Application::accepts_control_cc(const Id& track,const Id& fx)const{
    const auto it=insert_runtime_.find(track.value);
    return it!=insert_runtime_.end()&&it->second.graph&&it->second.graph->accepts_control_cc(fx);
}
bool Application::learning_control(const Id& track,const AutomationKey& key)const{
    return control_learn_&&control_learn_->first==track&&control_learn_->second==key;
}
void Application::learn_control(const Id& track,const AutomationKey& key){
    if(learning_control(track,key)){control_learn_.reset();return;}
    const auto p=services_.projects->state().project;
    const auto t=std::ranges::find(p->tracks,track,&Track::id);
    require(workspace_!=Workspace::live&&!performance_plan_&&t!=p->tracks.end()&&
        !t->control.port.empty()&&!p->freeze_for(track),"Select MIDI Control input first");
    (void)automation_manual_value(track,key);
    require(t->control.bindings.size()<max_automation_lanes||
        std::ranges::find(t->control.bindings,key,&MidiBinding::target)!=t->control.bindings.end(),"Too many MIDI bindings");
    if(key.kind==TrackAutomationTarget::plugin){
        const auto fx=std::ranges::find(t->inserts,key.instance,&NativeInsert::id);
        require(fx!=t->inserts.end()&&fx->kind==InsertKind::vst3,"Select an automatable VST3 parameter");
    }
    clear_temporary_cc();
    if(midi_inputs_)(void)midi_inputs_->take_control_cc();
    control_learn_=std::pair{track,key};
}
void Application::poll_controls(){
    if(!midi_inputs_&&control_gestures_.empty())return;
    if(export_active()||workspace_==Workspace::live||performance_plan_||engine_->metrics().processing_fault)return;
    if(midi_inputs_){
        const auto batch=midi_inputs_->take_control_cc();
        for(const auto& cc:batch)receive_control(cc);
        if(!batch.empty())publish_mix();
    }
    finish_controls(false);
}
void Application::receive_control(const ControlCc& cc){
    if(workspace_==Workspace::live||performance_plan_||export_active()||cc.port.empty()||
       cc.channel<0||cc.channel>15||cc.number<0||cc.number>127||cc.value<0||cc.value>127)return;
    const auto p=services_.projects->state().project;
    const auto now=std::chrono::steady_clock::now();
    for(const auto& t:p->tracks){
        const auto& c=t.control;
        if(t.kind!=TrackKind::audio||c.port!=cc.port||(c.channel>=0&&c.channel!=cc.channel)||p->freeze_for(t.id))continue;
        const auto runtime=insert_runtime_.find(t.id.value);
        const auto graph=runtime==insert_runtime_.end()?nullptr:runtime->second.graph;
        const auto apply=[&](const AutomationKey& key){
            if(key.kind==TrackAutomationTarget::send&&std::ranges::find(t.sends,key.instance,&Track::Send::bus)==t.sends.end())return;
            if(key.kind==TrackAutomationTarget::plugin&&(!graph||std::ranges::find(t.inserts,key.instance,&NativeInsert::id)==t.inserts.end()))return;
            const auto value=static_cast<float>(automation_value(key.kind,double(cc.value)/127));
            const bool writing=write_automation_value(t.id,key,value,false);
            std::optional<float> mix;
            if(writing&&key.kind==TrackAutomationTarget::plugin){
                for(auto& w:automation_writes_)if(w.matches(t.id,key))w.native_gesture=true;
            }
            if(!writing){
                if(engine_->state().playback==PlaybackState::playing&&has_read_envelope(t,key)&&automation_mode(t.id,key)==AutomationMode::read)return;
                if(key.kind==TrackAutomationTarget::plugin){
                    if(graph->control_parameter(key.instance,key.parameter,value))unsaved_=true;
                    return;
                }
                mix=value;applied_mix_revision_=~std::uint64_t{};unsaved_=true;
            }
            const auto it=std::ranges::find_if(control_gestures_,[&](const auto& g){return g.track==t.id&&g.target==key;});
            if(it==control_gestures_.end())control_gestures_.push_back({t.id,key,mix,now});
            else {it->mix=mix;it->last=now;}
        };
        std::optional<AutomationKey> learned;
        if(control_learn_&&control_learn_->first==t.id){
            learned=control_learn_->second;
            auto next=c;
            std::erase_if(next.bindings,[&](const auto& b){return b.target==*learned;});
            next.bindings.push_back({cc.port,cc.channel,cc.number,*learned});
            set_midi_control(t.id,std::move(next));
            apply(*learned);
        }
        const auto matches=[&](const MidiBinding& b){return b.port==cc.port&&b.channel==cc.channel&&b.cc==cc.number;};
        for(const auto& b:c.bindings)if(matches(b)&&learned!=b.target)apply(b.target);
        if(graph)for(const auto& fx:c.effects){
            if(const auto param=graph->control_assignment(fx,cc.channel,cc.number)){
                const AutomationKey key{TrackAutomationTarget::plugin,fx,*param};
                if(learned!=key&&!std::ranges::any_of(c.bindings,[&](const auto& b){return b.target==key&&matches(b);}))apply(key);
            }
        }
    }
}
void Application::finish_controls(bool all){
    const auto now=std::chrono::steady_clock::now();
    std::erase_if(control_gestures_,[&](const ControlGesture& g){
        if(!all&&now-g.last<std::chrono::milliseconds(150))return false;
        if(!g.mix){release_automation_touch(g.track,g.target);return true;}
        const auto p=services_.projects->state().project;
        const auto t=std::ranges::find(p->tracks,g.track,&Track::id);
        if(t==p->tracks.end())return true;
        if(g.target.kind==TrackAutomationTarget::send){
            auto sends=t->sends;
            const auto s=std::ranges::find(sends,g.target.instance,&Track::Send::bus);
            if(s==sends.end())return true;
            s->gain=*g.mix;services_.projects->execute(SetTrackSends{g.track,std::move(sends)});
        }else{
            auto mix=t->mix;
            if(g.target.kind==TrackAutomationTarget::volume)mix.gain=*g.mix;else mix.pan=*g.mix;
            services_.projects->execute(SetTrackMix{g.track,mix});
        }
        return true;
    });
}
void Application::clear_temporary_cc(){
    control_learn_.reset();
    if(midi_inputs_)midi_inputs_->clear_cc_learn();
    const auto previous=std::exchange(automation_learn_,{});
    if(previous&&previous->target&&previous->touched)release_automation_touch(previous->track,*previous->target);
}
void Application::learn_track_automation(const Id& id,const AutomationKey& key){
    const auto project=services_.projects->state().project;
    const auto audio=std::ranges::find(project->tracks,id,&Track::id);
    if(audio!=project->tracks.end()&&audio->kind==TrackKind::audio&&!audio->control.port.empty()&&
       (key.kind!=TrackAutomationTarget::plugin||std::ranges::any_of(audio->inserts,[&](const auto& fx){
           return fx.id==key.instance&&fx.kind==InsertKind::vst3;
       }))){
        learn_control(id,key);
        return;
    }
    require(workspace_!=Workspace::live&&!performance_plan_,"MIDI Learn is Studio-only");
    require(midi_inputs_!=nullptr,"Connect a MIDI input on an instrument track first");
    (void)automation_manual_value(id,key);const auto track=std::ranges::find(mixer_tracks_,id);require(track!=mixer_tracks_.end(),"Missing automation track");
    clear_temporary_cc();automation_learn_=AutomationLearn{id,{},key,{}, {},false};midi_inputs_->begin_cc_learn(static_cast<std::size_t>(track-mixer_tracks_.begin()));
}
void Application::learn_clip_plugin_automation(const Id& id,const AutomationKey& key){
    require(workspace_!=Workspace::live&&!performance_plan_,"MIDI Learn is Studio-only");
    require(midi_inputs_!=nullptr,"Connect a MIDI input first");
    const auto p=services_.projects->state().project;const auto clip=std::ranges::find(p->clips,id,&Clip::id);
    require(clip!=p->clips.end(),"Missing automation clip");
    (void)automation_manual_value(clip->track,key);
    const auto track=std::ranges::find(mixer_tracks_,clip->track);require(track!=mixer_tracks_.end(),"Missing automation track");
    clear_temporary_cc();automation_learn_=AutomationLearn{clip->track,id,key,{}, {},false};
    midi_inputs_->begin_cc_learn(static_cast<std::size_t>(track-mixer_tracks_.begin()));
}
void Application::learn_midi_automation(const Id& id,MidiAutomationKey key){
    require(workspace_!=Workspace::live&&!performance_plan_&&key.valid(),"Select a valid MIDI automation");
    require(midi_inputs_!=nullptr,"Connect a MIDI input on an instrument track first");
    const auto p=services_.projects->state().project;const auto clip=std::ranges::find(p->clips,id,&Clip::id);require(clip!=p->clips.end()&&clip->midi,"Missing MIDI clip");
    const auto track=std::ranges::find(mixer_tracks_,clip->track);require(track!=mixer_tracks_.end(),"Missing automation track");
    clear_temporary_cc();automation_learn_=AutomationLearn{clip->track,id,{},key,{},false};midi_inputs_->begin_cc_learn(static_cast<std::size_t>(track-mixer_tracks_.begin()),key);
}
namespace {
std::string cc_mapping_label(const MidiInputs* inputs){
    if(!inputs)return {};const auto state=inputs->cc_learn();if(!state)return {};
    if(!state->learned())return "Move MIDI controller...";
    return "CC"+std::to_string(state->cc)+" / ch "+std::to_string(state->channel+1);
}
}
std::string Application::temporary_cc_label(const Id& id,const AutomationKey& target)const{
    return automation_learn_&&!automation_learn_->clip&&automation_learn_->track==id&&automation_learn_->target==target?cc_mapping_label(midi_inputs_.get()):std::string{};
}
std::string Application::temporary_clip_plugin_cc_label(const Id& id,const AutomationKey& key)const{
    return automation_learn_&&automation_learn_->clip==id&&automation_learn_->target==key?cc_mapping_label(midi_inputs_.get()):std::string{};
}
std::string Application::temporary_cc_label(const Id& id,MidiAutomationKey key)const{
    return automation_learn_&&automation_learn_->clip==id&&automation_learn_->midi==key?cc_mapping_label(midi_inputs_.get()):std::string{};
}
void Application::poll_temporary_cc(){
    if(!automation_learn_||!midi_inputs_)return;
    const auto p=services_.projects->state().project;auto& state=*automation_learn_;
    const auto track=std::ranges::find(p->tracks,state.track,&Track::id);
    const auto clip=state.clip?std::ranges::find(p->clips,*state.clip,&Clip::id):p->clips.end();
    if(track==p->tracks.end()||(state.clip&&(clip==p->clips.end()||clip->track!=state.track||(state.midi&&!clip->midi)))){clear_temporary_cc();return;}
    if(!state.target)return;
    const auto now=std::chrono::steady_clock::now();const auto values=midi_inputs_->take_cc_learn_values();
    if(state.clip&&std::ranges::none_of(automation_writes_,[&](const auto& w){return w.clip==state.clip&&w.matches(state.track,*state.target);}))return;
    if(!values.empty()){
        const auto value=static_cast<float>(automation_value(state.target->kind,double(values.back())/127));
        if(write_automation_value(state.track,*state.target,value,false)){state.last=now;state.touched=true;}
    }
    if(state.touched&&now-state.last>=std::chrono::milliseconds(150)){release_automation_touch(state.track,*state.target);state.touched=false;}
}
void Application::set_automation_mode(const Id& id,const AutomationKey& key,AutomationMode mode){
    require_not_playing();require(!automation_take_pending(),"Finish the automation take first");
    require(workspace_!=Workspace::live&&!performance_plan_,"Automation writing is Studio-only");
    const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,id,&Track::id);
    require(t!=p->tracks.end(),"Missing automation track");
    const auto found=std::ranges::find(t->automation,key,&TrackAutomationLane::target);
    TrackAutomationLane lane;
    if(found!=t->automation.end())lane=*found;
    else {
        if(mode==AutomationMode::off)return;
        std::uint32_t steps{};if(key.kind==TrackAutomationTarget::plugin){const auto infos=plugin_parameters(id,key.instance);const auto info=std::ranges::find(infos,key.parameter,&processing::ParameterInfo::id);require(info!=infos.end()&&info->automatable&&!info->hidden,"Unavailable plugin parameter");steps=info->steps;}
        if(writing_mode(mode))(void)automation_manual_value(id,key); // verify target before creating its lane
        set_track_automation_view(id,key,true,TrackAutomationLane::default_height,steps);
        const auto created=services_.projects->state().project;const auto track=std::ranges::find(created->tracks,id,&Track::id);lane=*std::ranges::find(track->automation,key,&TrackAutomationLane::target);
    }
    if(writing_mode(mode)){
        const auto base=automation_manual_value(id,key);
        if(key.kind==TrackAutomationTarget::plugin){
            const auto n=std::ranges::count_if(t->automation,[&](const auto& other){return other.target.kind==TrackAutomationTarget::plugin&&other.target.instance==key.instance&&other.target!=key&&
                ((other.read&&!other.points.empty())||std::ranges::any_of(automation_writes_,[&](const auto& w){return w.matches(id,other.target);}));});
            require(n<static_cast<std::ptrdiff_t>(max_automated_parameters),"Too many armed plugin parameters");
        }
        if(!lane.read){lane.read=true;set_track_automation(id,lane);}
        std::erase_if(automation_writes_,[&](const auto& w){return w.matches(id,key);});
        AutomationWriteEntry w;w.track=id;w.target=key;w.mode=mode;w.lane=std::move(lane);w.base=base;
        if(const auto runtime=insert_runtime_.find(id.value);key.kind==TrackAutomationTarget::plugin&&runtime!=insert_runtime_.end()&&runtime->second.graph)w.plugin_touch=runtime->second.graph->editor_touch(key.instance,key.parameter);
        automation_writes_.push_back(std::move(w));return;
    }
    std::erase_if(automation_writes_,[&](const auto& w){return !w.clip&&w.matches(id,key);});
    const bool read=mode==AutomationMode::read;if(lane.read!=read){lane.read=read;set_track_automation(id,std::move(lane));}
}
AutomationMode Application::clip_plugin_automation_mode(const Id& id,const AutomationKey& key)const{
    const auto armed=std::ranges::find_if(automation_writes_,[&](const auto& w){return w.clip==id&&w.target==key;});
    if(armed!=automation_writes_.end())return armed->mode;
    const auto p=services_.projects->state().project;const auto c=std::ranges::find(p->clips,id,&Clip::id);
    if(c==p->clips.end())return AutomationMode::off;
    const auto lane=std::ranges::find(c->automation,key,&TrackAutomationLane::target);
    return lane!=c->automation.end()&&lane->read?AutomationMode::read:AutomationMode::off;
}
void Application::set_clip_plugin_automation_mode(const Id& id,const AutomationKey& key,AutomationMode mode){
    require_not_playing();require_not_recording();require(!automation_take_pending(),"Finish the automation take first");
    require(workspace_!=Workspace::live&&!performance_plan_&&key.kind==TrackAutomationTarget::plugin,"Select a clip plugin parameter");
    const auto p=services_.projects->state().project;const auto c=std::ranges::find(p->clips,id,&Clip::id);
    require(c!=p->clips.end(),"Missing automation clip");
    const auto found=std::ranges::find(c->automation,key,&TrackAutomationLane::target);
    require(found!=c->automation.end(),"Missing clip automation lane");
    auto lane=*found;
    if(writing_mode(mode)){
        require(!c->muted&&!p->freeze_for(c->track),"Write requires an active unfrozen clip");
        const Timeline time(p->time,p->sample_rate);
        for(const auto& other:p->clips)if(other.id!=id&&other.track==c->track&&!other.muted&&
            clip_start(other,time)<clip_end(*c,time)&&clip_end(other,time)>clip_start(*c,time))
            require(std::ranges::none_of(other.automation,[&](const auto& l){return l.target==key&&l.read&&!l.points.empty();}),
                "Overlapping clips automate this parameter; separate them before writing");
        const auto base=automation_manual_value(c->track,key);
        if(!lane.read){lane.read=true;set_clip_plugin_automation(id,lane);}
        std::erase_if(automation_writes_,[&](const auto& w){return w.matches(c->track,key);});
        AutomationWriteEntry w;w.track=c->track;w.clip=id;w.coordinate_limit=c->midi?max_tick:max_sample;w.target=key;w.mode=mode;w.lane=std::move(lane);w.base=base;
        const auto runtime=insert_runtime_.find(c->track.value);
        if(runtime!=insert_runtime_.end()&&runtime->second.graph)w.plugin_touch=runtime->second.graph->editor_touch(key.instance,key.parameter);
        automation_writes_.push_back(std::move(w));return;
    }
    std::erase_if(automation_writes_,[&](const auto& w){return w.clip==id&&w.target==key;});
    const bool read=mode==AutomationMode::read;if(lane.read!=read){lane.read=read;set_clip_plugin_automation(id,std::move(lane));}
}
std::optional<TrackAutomationLane> Application::clip_plugin_automation_preview(const Id& id,const AutomationKey& key)const{
    const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return e.clip==id&&e.target==key;});
    if(w==automation_writes_.end()||(!w->changed&&w->segment.empty()))return {};
    return w->projected();
}
namespace {
std::optional<Tick> automation_write_position(const AutomationWriteEntry& w,const Project& p,const Timeline& time,Sample sample){
    if(!w.clip)return time.to_ticks(sample);
    const auto c=std::ranges::find(p.clips,*w.clip,&Clip::id);
    if(c==p.clips.end()||c->muted||c->track!=w.track||sample<clip_start(*c,time)||sample>=clip_end(*c,time))return {};
    if(c->midi)return std::clamp(c->midi->source_offset+time.to_ticks(sample)-c->midi->start,c->midi->source_offset,c->midi->source_offset+c->midi->length);
    const auto local=audio_time_ratio(*c);
    const auto raw=static_cast<long double>(c->source_offset)+(sample-c->start+(c->stretch?audio_output_offset(*c):0))/local;
    return static_cast<Tick>(std::llround(std::clamp(raw,0.L,static_cast<long double>(max_sample))));
}
const TrackAutomationLane* write_lane(const AutomationWriteEntry& w,const Project& p){
    if(w.clip){const auto c=std::ranges::find(p.clips,*w.clip,&Clip::id);if(c==p.clips.end())return nullptr;
        const auto lane=std::ranges::find(c->automation,w.target,&TrackAutomationLane::target);return lane==c->automation.end()?nullptr:&*lane;}
    const auto t=std::ranges::find(p.tracks,w.track,&Track::id);if(t==p.tracks.end())return nullptr;
    const auto lane=std::ranges::find(t->automation,w.target,&TrackAutomationLane::target);return lane==t->automation.end()?nullptr:&*lane;
}
}
void Application::update_automation_write(AutomationWriteEntry& w,std::optional<float> value){
    if(w.target.kind==TrackAutomationTarget::plugin){
        const auto runtime=insert_runtime_.find(w.track.value);
        if(runtime!=insert_runtime_.end()&&runtime->second.graph)
            require(runtime->second.graph->set_automation_write(w.target.instance,w.target.parameter,value),"Plugin automation write override unavailable");
        else require(!value,"Plugin automation write target unavailable");
    }
    w.active=value;applied_mix_revision_=~std::uint64_t{};publish_mix();
}
void Application::apply_automation_write(audio::MixerUpdate& update)const{
    const auto p=services_.projects->state().project;
    for(const auto& g:control_gestures_)if(g.mix){
        const auto it=std::ranges::find(mixer_tracks_,g.track);
        const auto i=static_cast<std::size_t>(it-mixer_tracks_.begin());
        if(i>=update.count)continue;
        if(g.target.kind==TrackAutomationTarget::volume)update.tracks[i].gain=*g.mix;
        else if(g.target.kind==TrackAutomationTarget::pan)update.tracks[i].pan=*g.mix;
        else if(const auto t=std::ranges::find(p->tracks,g.track,&Track::id);t!=p->tracks.end()){
            const auto s=std::ranges::find(t->sends,g.target.instance,&Track::Send::bus);
            if(s!=t->sends.end()&&!s->bypass)update.send_gains[i][s-t->sends.begin()]=*g.mix;
        }
    }
    for(const auto& w:automation_writes_)if(w.active&&w.target.kind!=TrackAutomationTarget::plugin){
        const auto it=std::ranges::find(mixer_tracks_,w.track);if(it==mixer_tracks_.end())continue;const auto i=static_cast<std::size_t>(it-mixer_tracks_.begin());if(i>=update.count)continue;
        if(w.target.kind==TrackAutomationTarget::volume){update.automation_write[i]|=1;update.tracks[i].gain=*w.active;}
        else if(w.target.kind==TrackAutomationTarget::pan){update.automation_write[i]|=2;update.tracks[i].pan=*w.active;}
        else {const auto t=std::ranges::find(p->tracks,w.track,&Track::id);if(t==p->tracks.end())continue;const auto s=std::ranges::find(t->sends,w.target.instance,&Track::Send::bus);if(s==t->sends.end())continue;
            const auto j=static_cast<std::size_t>(s-t->sends.begin());update.automation_write[i]|=static_cast<std::uint16_t>(4u<<j);if(!update.send_bypass[i][j])update.send_gains[i][j]=*w.active;}
    }
}
std::optional<float> Application::automation_write_value(const Id& id,const AutomationKey& key)const noexcept{
    for(const auto& g:control_gestures_)if(g.mix&&g.track==id&&g.target==key)return *g.mix;
    const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return e.matches(id,key);});return w==automation_writes_.end()?std::nullopt:w->active;
}
std::optional<TrackAutomationLane> Application::automation_write_lane(const Id& id,const AutomationKey& key)const{
    const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return !e.clip&&e.matches(id,key);});if(w==automation_writes_.end()||(!w->changed&&w->segment.empty()))return {};return w->projected();
}
bool Application::write_automation_value(const Id& id,const AutomationKey& key,float value,bool commit){
    const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return e.matches(id,key);});
    const auto head=engine_->state();if(w==automation_writes_.end()||head.playback!=PlaybackState::playing||head.count_remaining)return false;
    if(automation_stop_pending_||automation_seek_from_)return true;
    const auto low=key.kind==TrackAutomationTarget::pan?-1.f:0.f;
    const auto high=key.kind==TrackAutomationTarget::volume||key.kind==TrackAutomationTarget::send?16.f:1.f;
    require(std::isfinite(value)&&value>=low&&value<=high,"Invalid automation write value");
    const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);
    const auto tick=automation_write_position(*w,*p,time,head.sample);
    if(!tick){if(w->active){w->close_segment();update_automation_write(*w,{});}return false;}
    if(!w->started){const auto lane=write_lane(*w,*p);require(lane!=nullptr,"Automation lane deleted");w->lane=*lane;w->started=true;}
    if(w->lane.steps)value=static_cast<float>(std::round(double(value)*w->lane.steps)/w->lane.steps);
    w->write_at(*tick,value);unsaved_=true;
    if(commit&&w->mode==AutomationMode::touch){w->close_segment();update_automation_write(*w,{});}
    else update_automation_write(*w,value);
    return true;
}
void Application::release_automation_touch(const Id& id,const AutomationKey& key){
    const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return e.matches(id,key);});
    if(w==automation_writes_.end())return;w->native_gesture=false;
    if(w->mode!=AutomationMode::touch||!w->active)return;
    const auto head=engine_->state();if(head.playback==PlaybackState::playing){
        const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);if(const auto tick=automation_write_position(*w,*p,time,head.sample))w->write_at(*tick,*w->active);
    }
    w->close_segment();update_automation_write(*w,{});
}
bool Application::capture_insert_automation(const Id& track,const std::vector<NativeInsert>& inserts,bool commit){
    if(automation_writes_.empty()||engine_->state().playback!=PlaybackState::playing)return false;
    const auto p=services_.projects->state().project;const auto& old=insert_chain(*p,track);
    if(!parameter_only(old,inserts))return false;
    const auto before=processing::insert_graph(old),after=processing::insert_graph(inserts);
    std::vector<std::pair<AutomationKey,float>> changes;bool other=false;
    for(std::size_t i=0;i<after.nodes.size();++i){
        const auto& node=after.nodes[i];const auto& previous=before.nodes[i];
        if(node.bypass!=previous.bypass)other=true;
        for(const auto& param:node.parameters){
            const auto oldParam=std::ranges::find(previous.parameters,param.id,&processing::ParameterValue::id);
            const AutomationKey key{TrackAutomationTarget::plugin,node.id,param.id};
            const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return e.matches(track,key);});
            const bool diff=oldParam==previous.parameters.end()||param.value!=oldParam->value;
            if(w==automation_writes_.end()){other|=diff;continue;}
            if(!diff&&!w->native_gesture)continue;
            const auto infos=plugin_parameters(track,node.id);const auto info=std::ranges::find(infos,param.id,&processing::ParameterInfo::id);
            if(info==infos.end()||!info->automatable||info->maximum<=info->minimum){other|=diff;continue;}
            changes.emplace_back(key,std::clamp((param.value-info->minimum)/(info->maximum-info->minimum),0.f,1.f));
        }
    }
    // A native knob gesture changes a single target. Never silently swallow a
    // compound preset edit containing unrelated controls while writing.
    require(changes.empty()||!other,"Finish the automation gesture before changing other plugin parameters");
    bool captured=false;
    for(const auto& [key,value]:changes)if(write_automation_value(track,key,value,commit)){
        const auto w=std::ranges::find_if(automation_writes_,[&](const auto& e){return e.matches(track,key);});
        w->native_gesture=!commit;captured=true;
    }
    return captured;
}
void Application::finish_automation_write(bool seek){
    if(automation_writes_.empty())return;
    const auto head=engine_->state();const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);
    std::exception_ptr failed;
    for(auto& w:automation_writes_){
        if(w.active){
            try{
                if(head.playback==PlaybackState::playing&&!head.count_remaining)if(const auto tick=automation_write_position(w,*p,time,head.sample))w.write_at(*tick,*w.active);
                w.close_segment();
            }catch(...){
                // Even an over-limit punch must not prevent Stop or leave an
                // override active. Preserve previously completed punches; report
                // the rejected last segment rather than silently dropping it.
                failed=std::current_exception();w.segment.clear();
            }
            update_automation_write(w,{});
        }
        w.native_gesture=false;
    }
    if(seek)automation_seek_from_=head.sample;else automation_stop_pending_=true;
    if(failed)throw std::runtime_error("Automation point limit: last punch not saved; previously completed punches retained");
}
void Application::poll_automation_write(){
    if(automation_writes_.empty())return;
    const auto head=engine_->state();
    if(head.playback!=PlaybackState::playing&&!head.count_remaining){
        if(recording())return;
        for(auto& w:automation_writes_)if(w.target.kind==TrackAutomationTarget::plugin){
            const auto runtime=insert_runtime_.find(w.track.value);if(runtime!=insert_runtime_.end()&&runtime->second.graph)w.plugin_touch=runtime->second.graph->editor_touch(w.target.instance,w.target.parameter);
        }
        if(automation_stop_pending_||automation_take_pending()){
            for(auto& w:automation_writes_)if(w.active){w.close_segment();update_automation_write(w,{});}
            struct Batch final:ICommand{
                struct Recorded{Id track;std::optional<Id> clip;TrackAutomationLane lane;};
                std::vector<Recorded> lanes;
                std::string_view name()const override{return "Record automation";}
                void apply(Project& p)const override{for(const auto& [id,clip,lane]:lanes){
                    std::vector<TrackAutomationLane>* targets{};
                    if(clip){const auto c=std::ranges::find(p.clips,*clip,&Clip::id);require(c!=p.clips.end()&&c->track==id,"Recorded automation clip no longer exists");targets=&c->automation;}
                    else{const auto track=std::ranges::find(p.tracks,id,&Track::id);require(track!=p.tracks.end(),"Recorded automation track no longer exists");targets=&track->automation;}
                    const auto at=std::ranges::find(*targets,lane.target,&TrackAutomationLane::target);
                    require(at!=targets->end(),"Recorded automation lane no longer exists");
                    at->points=lane.points;at->clip_regions=lane.clip_regions;at->read=true;
                }}
            } command;
            for(auto& w:automation_writes_)if(w.changed)command.lanes.push_back({w.track,w.clip,w.lane});
            if(!command.lanes.empty()){auto candidate=*services_.projects->state().project;command.apply(candidate);candidate.validate();}
            // Clear state before rebuild_audio calls poll() recursively.
            for(auto& w:automation_writes_){w.changed=false;w.started=false;w.native_gesture=false;w.segment.clear();}
            std::erase_if(automation_writes_,[](const auto& w){return w.mode==AutomationMode::write;}); // Write disarms after each pass
            automation_stop_pending_=false;automation_seek_from_.reset();
            if(!command.lanes.empty())edit(command,{},true,true);
        }
        return;
    }
    if(head.count_remaining||automation_stop_pending_)return;
    if(automation_seek_from_){if(head.sample==*automation_seek_from_)return;automation_seek_from_.reset();}
    const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);
    for(auto& w:automation_writes_){
        const auto tick=automation_write_position(w,*p,time,head.sample);
        if(!tick){
            if(w.active){w.close_segment();update_automation_write(w,{});}
            w.native_gesture=false;
            const auto runtime=insert_runtime_.find(w.track.value);
            if(runtime!=insert_runtime_.end()&&runtime->second.graph)w.plugin_touch=runtime->second.graph->editor_touch(w.target.instance,w.target.parameter);
            continue;
        }
        if(w.target.kind==TrackAutomationTarget::plugin){
            const auto at=insert_runtime_.find(w.track.value);
            if(at!=insert_runtime_.end()&&at->second.graph){
                const auto stamp=at->second.graph->editor_touch(w.target.instance,w.target.parameter);
                const auto touch=at->second.graph->editor_touch_active(w.target.instance,w.target.parameter);
                if(stamp!=w.plugin_touch&&stamp){w.plugin_touch=stamp;const auto infos=plugin_parameters(w.track,w.target.instance);const auto info=std::ranges::find(infos,w.target.parameter,&processing::ParameterInfo::id);
                    if(info!=infos.end()&&info->maximum>info->minimum)write_automation_value(w.track,w.target,std::clamp((info->initial-info->minimum)/(info->maximum-info->minimum),0.f,1.f),!touch);}
                else if(w.active&&w.mode==AutomationMode::touch&&w.plugin_touch&&!w.native_gesture&&!touch){w.write_at(*tick,*w.active);w.close_segment();update_automation_write(w,{});}
            }
        }
        if(w.active)w.write_at(*tick,*w.active);
        else if(w.mode==AutomationMode::write)if(const auto lane=write_lane(w,*p)){
            const auto base=automation_manual_value(w.track,w.target);write_automation_value(w.track,w.target,envelope_value(*lane,*tick,base),false);}
    }
}
void Application::set_track_mix(const Id& id, Track::Mix mix) {
    const auto p=services_.projects->state().project;
    const auto before=std::ranges::find(p->tracks,id,&Track::id);
    services_.projects->execute(SetTrackMix{id,mix}); cancel_mix_preview();
    if(before!=p->tracks.end()&&(before->mix.gain!=mix.gain||before->mix.pan!=mix.pan))
        parameter_touches_[id.value]={processing::parameter_touch(0),before->mix.pan!=mix.pan?TrackAutomationTarget::pan:TrackAutomationTarget::volume};
}
void Application::set_master_gain(float gain) {
    services_.projects->execute(SetMasterGain{gain}); cancel_mix_preview();
}
void Application::cancel_mix_preview() {
    applied_mix_revision_ = std::numeric_limits<std::uint64_t>::max(); publish_mix();
}
void Application::publish_mix() {
    const auto state = services_.projects->state();
    if (state.revision == applied_mix_revision_) return;
    audio::MixerUpdate update; update.master_gain = state.project->master_gain;
    for (const auto& t : state.project->tracks) if (t.kind != TrackKind::midi) {
        if (update.count >= mixer_tracks_.size() || mixer_tracks_[update.count] != t.id) return;
        for (std::size_t j=0; j<t.sends.size(); ++j) {update.send_bypass[update.count][j]=t.sends[j].bypass;update.send_gains[update.count][j] = t.sends[j].bypass?0.f:t.sends[j].gain;}
        update.midi_monitor[update.count]=t.midi_monitor;update.input_monitoring[update.count]=t.input_monitor; update.tracks[update.count++] = t.mix;
    }
    if (update.count != mixer_tracks_.size()) return;
    // A full queue keeps this revision pending; the next UI poll retries without blocking RT.
    apply_automation_write(update);
    if (engine_->enqueue_mix(update)) applied_mix_revision_ = state.revision;
}
bool Application::preview_mix(std::optional<Id> id, Track::Mix mix, float master) {
    mix.validate();
    audio::MixerUpdate update; update.master_gain = master;
    const auto p = services_.projects->state().project;
    for (const auto& t : p->tracks) if (t.kind != TrackKind::midi) {
        if (update.count >= mixer_tracks_.size() || mixer_tracks_[update.count] != t.id) return false;
        for (std::size_t j=0; j<t.sends.size(); ++j) {update.send_bypass[update.count][j]=t.sends[j].bypass;update.send_gains[update.count][j] = t.sends[j].bypass?0.f:t.sends[j].gain;}
        update.midi_monitor[update.count]=t.midi_monitor;update.input_monitoring[update.count]=t.input_monitor; update.tracks[update.count++] = id && t.id == *id ? mix : t.mix;
    }
    apply_automation_write(update);return engine_->enqueue_mix(update);
}
bool Application::preview_mixes(const std::vector<std::pair<Id, Track::Mix>>& mixes, float master) {
    // UI-thread preparation; one bounded, coherent update uses the existing RT queue.
    require(std::isfinite(master) && master >= 0 && master <= 16, "invalid master gain");
    const auto p = services_.projects->state().project;
    for (const auto& [id, mix] : mixes) {
        mix.validate();
        if (std::none_of(p->tracks.begin(), p->tracks.end(), [&](const auto& t) { return t.id == id && t.kind != TrackKind::midi; })) return false;
    }
    audio::MixerUpdate update; update.master_gain = master;
    for (const auto& t : p->tracks) if (t.kind != TrackKind::midi) {
        if (update.count >= mixer_tracks_.size() || mixer_tracks_[update.count] != t.id) return false;
        for (std::size_t j=0; j<t.sends.size(); ++j) {update.send_bypass[update.count][j]=t.sends[j].bypass;update.send_gains[update.count][j] = t.sends[j].bypass?0.f:t.sends[j].gain;}
        update.midi_monitor[update.count] = t.midi_monitor; update.input_monitoring[update.count] = t.input_monitor;
        auto mix = t.mix;
        for (const auto& entry : mixes) if (entry.first == t.id) { mix = entry.second; break; }
        update.tracks[update.count++] = mix;
    }
    apply_automation_write(update);return update.count == mixer_tracks_.size() && engine_->enqueue_mix(update);
}
bool Application::preview_send_gain(const Id& source,const Id& bus,float gain) {
    require(std::isfinite(gain)&&gain>=0&&gain<=16,"invalid send gain");
    if(write_automation_value(source,{TrackAutomationTarget::send,bus},gain,false))return true;
    audio::MixerUpdate update;const auto p=services_.projects->state().project;update.master_gain=p->master_gain;bool found=false;
    for(const auto& t:p->tracks)if(t.kind!=TrackKind::midi){
        if(update.count>=mixer_tracks_.size()||mixer_tracks_[update.count]!=t.id)return false;
        for(std::size_t j=0;j<t.sends.size();++j){const bool selected=t.id==source&&t.sends[j].bus==bus;found|=selected;update.send_bypass[update.count][j]=t.sends[j].bypass;update.send_gains[update.count][j]=t.sends[j].bypass?0.f:(selected?gain:t.sends[j].gain);}
        update.midi_monitor[update.count]=t.midi_monitor;update.input_monitoring[update.count]=t.input_monitor;update.tracks[update.count++]=t.mix;
    }
    if(!found||update.count!=mixer_tracks_.size())return false;
    apply_automation_write(update);return engine_->enqueue_mix(update);
}
const std::vector<Clip>& Application::playback_sources() const {
    static const std::vector<Clip> empty;
    return services_.projects->state().project->id==playback_source_project_?playback_sources_:empty;
}
Sample Application::source_frames(const Id& id) {
    const auto p = services_.projects->state().project;
    const auto it = std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip) { return clip.id == id; });
    if(it!=p->clips.end())return asset(it->source)->frames();
    const auto& sources=playback_sources();
    const auto source=std::find_if(sources.begin(),sources.end(),[&](const auto& clip){return clip.id==id;});
    require(source!=sources.end(),"unknown clip");return asset(source->source)->frames();
}
void Application::set_playback_regions(const std::vector<PlaybackStem>& stems) {configure_playback_regions(stems,true);}
void Application::validate_playback_regions(const std::vector<PlaybackStem>& stems) {configure_playback_regions(stems,false);}
void Application::configure_playback_regions(const std::vector<PlaybackStem>& stems,bool publish) {
    require_not_playing();require_not_recording();
    const auto current=services_.projects->state().project;
    require(workspace_==Workspace::live && path_.empty() && current->id==playback_source_project_,"Region editing requires prepared Live Playback");
    require(current->tracks.size()>=playback_sources_.size()&&current->tracks.size()-playback_sources_.size()<=64,
            "Playback tracks changed; reload the item");
    for(std::size_t i=playback_sources_.size();i<current->tracks.size();++i){
        const auto& track=current->tracks[i];
        require((track.kind==TrackKind::audio&&track.input>=0)||track.kind==TrackKind::instrument,
                "Playback contains an unrelated track; reload the item");
    }
    for(std::size_t i=0;i<playback_sources_.size();++i)require(current->tracks[i].id==playback_sources_[i].track,"Playback source mapping changed");
    const auto& sources=playback_sources();require(stems.size()==sources.size(),"Playback source mapping changed");
    auto nextSources=sources;
    struct Regions final:ICommand {
        std::vector<Clip> clips;
        std::string_view name()const override{return "Set Playback regions";}
        void apply(Project& p)const override{p.clips=clips;}
    } command;
    // Region editing owns only the prepared WAV tracks. Preserve any captures
    // on the persistent input/instrument tracks and every channel descriptor.
    for(const auto& clip:current->clips)
        if(std::none_of(sources.begin(),sources.end(),[&](const auto& source){return source.track==clip.track;}))
            command.clips.push_back(clip);
    const auto rate=services_.projects->state().project->sample_rate;
    for(std::size_t i=0;i<stems.size();++i){
        const auto& settings=stems[i];auto& source=nextSources[i];const auto frames=source_frames(source.id);
        require(std::isfinite(settings.begin)&&std::isfinite(settings.end)&&settings.begin>=0&&settings.begin<=static_cast<double>(max_sample)/rate&&settings.end>=-1&&settings.end<=static_cast<double>(max_sample)/rate,"Invalid Playback trim");
        const auto start=static_cast<Sample>(std::llround(settings.begin*rate));
        const auto end=settings.end<0?frames:static_cast<Sample>(std::llround(settings.end*rate));
        require(start>=0&&end>start&&end<=frames,"Playback trim exceeds source WAV");
        source.start=start;source.source_offset=start;source.length=end-start;
        if(!settings.regions){command.clips.push_back(source);continue;}
        for(const auto& region:*settings.regions){
            auto clip=source;clip.id=region.id;clip.start=region.start;clip.length=region.length;clip.source_offset=region.offset;
            const auto length=audio::playback_region_length(clip.source_offset,clip.length,frames,region.legacy_silent_tail);
            require(length.has_value(),"Playback region exceeds source WAV");
            if(!*length)continue;
            clip.length=*length;
            command.clips.push_back(std::move(clip));
        }
    }
    auto candidate=*services_.projects->state().project;candidate.clips=command.clips;candidate.validate();
    audio::validate_voice_capacity(candidate.clips);
    std::size_t streamed{},bytes{};
    for(const auto& clip:candidate.clips){if(clip.midi)continue;const auto data=asset(clip.source);if(data->file||(clip.stretch&&!stretch::neutral(clip.stretch->parameters))){++streamed;bytes+=8*8192*static_cast<std::size_t>(data->channels)*sizeof(float);}}
    require(streamed <= 32,"Playback exceeds 32 prepared disk readers");
    require(bytes <= 256*1024*1024,"Disk read-ahead exceeds 256 MiB");
    if(!publish)return;
    // Unchanged track/input/insert identities: keep the processors and avoid
    // capturing/reloading large vendor states for a WAV-only geometry edit.
    if(command.clips!=services_.projects->state().project->clips)edit(command,{},true);
    playback_sources_=std::move(nextSources);
}
void Application::edit_clip_command(const ICommand& command){
    require_not_recording();
    const auto before=services_.projects->state().project;
    auto candidate=*before;
    command.apply(candidate);
    candidate.validate();
    if(candidate==*before)return;
    if(clip_automation::changed(*before,candidate)){require_not_playing();require(!automation_take_pending(),"Finish the automation take first");edit(command,{},true,true);return;}
    if(edit_clip_state(candidate,&command))return;
    require(engine_->state().playback!=PlaybackState::playing,
            "Pause or stop before editing clips with the current audio configuration");
    if(same_clip_kind(*before,candidate,false)){
        if(!edit_midi_velocities(*before,candidate,&command))
            edit_timing(std::move(candidate),&command,{},true,true);
    }else edit(command,{},true);
}
void Application::move_clip(const Id& id, const Id& track, Sample start) {
    const auto p=services_.projects->state().project;
    const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==id;});
    require(c!=p->clips.end(),"unknown clip");
    const auto src=std::ranges::find(p->tracks,c->track,&Track::id),dst=std::ranges::find(p->tracks,track,&Track::id);
    require(src!=p->tracks.end()&&dst!=p->tracks.end(),"unknown clip track");
    move_clips({id},start-clip_start(*c,Timeline(p->time,p->sample_rate)),static_cast<int>(dst-src));
}
void Application::trim_clip(const Id& id, Sample start, Sample end) {
    const auto p=services_.projects->state().project;
    const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==id;});
    require(c!=p->clips.end(),"unknown clip");
    if(c->midi){
        const Timeline time(p->time,p->sample_rate);
        edit_clip_command(TrimMidiClip{id,time.to_ticks(start),time.to_ticks(end)});
    }else edit_clip_command(TrimAudioClip{id,start,end,source_frames(id)});
}
Id Application::split_clip(const Id& id, Sample position) {
    const auto p=services_.projects->state().project;
    const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==id;});
    require(c!=p->clips.end(),"unknown clip");
    const auto right=new_id();
    if(c->midi)edit_clip_command(SplitMidiClip{id,Timeline(p->time,p->sample_rate).to_ticks(position),right});
    else edit_clip_command(SplitAudioClip{id,position,right});
    return right;
}
std::vector<Id> Application::split_clips(std::vector<Id> ids,Sample position){
    const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);
    struct Batch final:ICommand{std::vector<Id> ids,right;Sample position{};std::string_view name()const override{return "Split selected clips";}void apply(Project& p)const override{const Timeline t(p.time,p.sample_rate);for(std::size_t i=0;i<ids.size();++i){const auto c=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==ids[i];});require(c!=p.clips.end(),"Unknown split clip");if(c->midi)SplitMidiClip{ids[i],t.to_ticks(position),right[i]}.apply(p);else SplitAudioClip{ids[i],position,right[i]}.apply(p);}}} command;
    std::set<std::string> seen;for(const auto& id:ids){require(seen.insert(id.value).second,"Duplicate split target");const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});require(c!=p->clips.end(),"Unknown split clip");if(position<=clip_start(*c,time)||position>=clip_end(*c,time))continue;if(c->midi){const auto tick=time.to_ticks(position);if(tick<=c->midi->start||tick>=c->midi->start+c->midi->length)continue;}command.ids.push_back(id);command.right.push_back(new_id());}
    require(!command.ids.empty(),"Split point must be inside a selected clip");command.position=position;
    edit_clip_command(command);return command.right;
}
void Application::trim_clips(const std::vector<Clip>& expected,Sample delta,bool left){
    require(!expected.empty(),"Select clips to resize");if(!delta)return;
    struct Batch final:ICommand{std::vector<Clip> expected;std::vector<Sample> frames;Sample delta{};bool left{};std::string_view name()const override{return "Resize selected clips";}void apply(Project& p)const override{const Timeline t(p.time,p.sample_rate);for(std::size_t i=0;i<expected.size();++i){const auto& c=expected[i];require(std::find(p.clips.begin(),p.clips.end(),c)!=p.clips.end(),"Clip changed; retry resize");const auto start=clip_start(c,t),finish=clip_end(c,t);require(left?(delta>=-start&&delta<finish-start):(delta>start-finish&&delta<=max_sample-finish),"Resize exceeds timeline range");const auto begin=start+(left?delta:0),end=finish+(left?0:delta);if(c.midi)TrimMidiClip{c.id,t.to_ticks(begin),t.to_ticks(end)}.apply(p);else TrimAudioClip{c.id,begin,end,frames[i]}.apply(p);}}} command;
    command.expected=expected;command.delta=delta;command.left=left;std::set<std::string> seen;for(const auto& c:expected){require(seen.insert(c.id.value).second,"Duplicate resize target");command.frames.push_back(c.midi?0:source_frames(c.id));}
    edit_clip_command(command);
}
void Application::set_clip_colors(std::vector<Id> ids,std::optional<std::uint32_t> color){
    require(!color||*color<=0xFFFFFF,"Invalid clip RGB");require(!ids.empty(),"Select clips to color");require_not_recording();
    struct Colors final:ICommand{std::vector<Id> ids;std::optional<std::uint32_t> color;std::string_view name()const override{return "Color selected clips";}void apply(Project& p)const override{for(const auto& id:ids){auto c=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==id;});require(c!=p.clips.end(),"Unknown color target");c->color=color;}}} command;command.ids=std::move(ids);command.color=color;
    auto candidate=*services_.projects->state().project;command.apply(candidate);candidate.validate();if(candidate!=*services_.projects->state().project)services_.projects->execute(command);
}
void Application::rename_clips(std::vector<Id> ids,std::string base){
    require_not_recording();require(!ids.empty()&&!base.empty()&&base.size()<=4000,"Enter a clip base name (maximum 4000 bytes)");
    const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);std::set<std::string> seen;
    std::vector<Clip> selected;for(const auto& id:ids){require(seen.insert(id.value).second,"Duplicate rename target");const auto at=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});require(at!=p->clips.end(),"Unknown rename target");selected.push_back(*at);}
    const auto track_index=[&](const Id& id){return std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;})-p->tracks.begin();};
    std::sort(selected.begin(),selected.end(),[&](const auto& a,const auto& b){if(a.track!=b.track)return track_index(a.track)<track_index(b.track);const auto x=clip_start(a,time),y=clip_start(b,time);return x!=y?x<y:a.id.value<b.id.value;});
    struct Rename final:ICommand{std::vector<std::pair<Id,std::string>> names;std::string_view name()const override{return "Rename selected clips";}void apply(Project& p)const override{for(const auto& [id,name]:names){auto at=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==id;});require(at!=p.clips.end(),"Unknown rename target");at->name=name;}}} command;
    for(std::size_t i=0;i<selected.size();++i)command.names.emplace_back(selected[i].id,base+(selected.size()>1?" "+(i<9?std::string{"0"}:std::string{})+std::to_string(i+1):std::string{}));
    auto candidate=*p;command.apply(candidate);candidate.validate();if(candidate!=*p){services_.projects->execute(command);unsaved_=true;}
}
void Application::set_clip_fades(const Clip& expected,Sample fade_in,Sample fade_out,std::optional<FadeCurves> curves){
    require(!expected.midi&&fade_in>=0&&fade_out>=0&&fade_in<=expected.length&&fade_out<=expected.length,"Invalid audio fades");
    auto shape=curves.value_or(FadeCurves{expected.fade_in?expected.fade_curves.in:FadeCurves::sine,
                                        expected.fade_out?expected.fade_curves.out:FadeCurves::sine});
    require(shape.valid(),"Invalid audio fade curve");
    if(!fade_in)shape.in=0;
    if(!fade_out)shape.out=0;
    if(expected.fade_in==fade_in&&expected.fade_out==fade_out&&expected.fade_curves==shape)return;
    struct Fades final:ICommand{
        Clip expected;
        Sample in,out;
        FadeCurves shape;
        Fades(const Clip& clip,Sample a,Sample b,FadeCurves curves):expected(clip),in(a),out(b),shape(curves){}
        std::string_view name()const override{return "Audio clip fades";}
        void apply(Project& p)const override{
            const auto at=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==expected.id;});
            require(at!=p.clips.end()&&*at==expected,"Clip changed; retry fade gesture");
            at->fade_in=in;
            at->fade_out=out;
            at->fade_curves=shape;
        }
    };
    edit_clip_command(Fades{expected,fade_in,fade_out,shape});
}
void Application::split_sections(const std::vector<ArrangerSection>& expected,Tick tick){auto values=expected;bool changed=false;for(std::size_t i=0;i<expected.size();++i)if(expected[i].start<tick&&tick<expected[i].end){values[i].end=tick;auto right=expected[i];right.id=new_id();right.start=tick;values.push_back(right);changed=true;}require(changed,"Split point must be inside a selected section");edit_metadata(EditSectionGroup{expected,std::move(values)});}
void Application::split_chords(const std::vector<Chord>& expected,Tick tick){auto values=expected;bool changed=false;for(std::size_t i=0;i<expected.size();++i)if(expected[i].start<tick&&tick<expected[i].end){values[i].end=tick;auto right=expected[i];right.id=new_id();right.start=tick;values.push_back(right);changed=true;}require(changed,"Split point must be inside a selected chord");edit_metadata(EditChordGroup{expected,std::move(values)});}
void Application::toggle_clip_mute(std::vector<Id> ids) {
    if(ids.empty())return;
    struct ToggleMute final : ICommand {
        std::set<std::string> ids;
        std::string_view name() const override {return "Toggle clip mute";}
        void apply(Project& project) const override {
            std::vector<Clip*> selected;
            for(auto& clip:project.clips)if(ids.contains(clip.id.value))selected.push_back(&clip);
            require(selected.size()==ids.size(),"Unknown clip mute target");
            const bool mute=std::any_of(selected.begin(),selected.end(),[](const auto* clip){return !clip->muted;});
            for(auto* clip:selected)clip->muted=mute;
        }
    } command;
    for(const auto& id:ids)command.ids.insert(id.value);
    edit_clip_command(command);
}
void Application::remove_clip(const Id& id) {edit_clip_command(RemoveClip{id});}
void Application::move_clips(std::vector<Id> ids,Sample delta,int track_delta){
    struct MoveClips final:ICommand{std::vector<Id> ids;Sample delta;int track_delta;bool follow{};std::string_view name()const override{return "Move selected clips";}void apply(Project& p)const override{const auto before=p;const Timeline time(p.time,p.sample_rate);for(const auto& id:ids){const auto c=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& clip){return clip.id==id;});require(c!=p.clips.end(),"unknown selected clip");const auto t=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& track){return track.id==c->track;});const auto index=static_cast<int>(t-p.tracks.begin())+track_delta;require(index>=0&&index<static_cast<int>(p.tracks.size()),"group exceeds track range");const auto start=clip_start(*c,time);require(delta>=-start&&delta<=max_sample-start,"group exceeds timeline range");if(c->midi)MoveMidiClip{id,p.tracks[static_cast<std::size_t>(index)].id,time.to_ticks(start+delta)}.apply(p);else MoveAudioClip{id,p.tracks[static_cast<std::size_t>(index)].id,start+delta}.apply(p);}if(follow)clip_automation::fromClips(p,before,ids,ids,true);}} command;command.follow=workspace_!=Workspace::live&&!performance_plan_;require(!ids.empty(),"Select clips to move");command.ids=std::move(ids);command.delta=delta;command.track_delta=track_delta;if(!delta&&!track_delta)return;
    edit_clip_command(command);
}
void Application::remove_clips(std::vector<Id> ids){
    struct RemoveClips final:ICommand {
        std::vector<Id> ids;
        std::string_view name()const override{return "Remove selected clips";}
        void apply(Project& p)const override{for(const auto& id:ids)RemoveClip{id}.apply(p);}
    } command;
    require(!ids.empty(),"Select clips to delete");
    command.ids=std::move(ids);
    edit_clip_command(command);
}
namespace {
void bake_bass_notes(const Project& p,MidiClip& midi,const SmartArranger& bass,
                     const processing::ArticulationKeys& keys,double advance_ticks){
    const audio::LiveVoicingTimeline harmony(p,advance_ticks);
    const Timeline time(p.time,p.sample_rate);
    const auto left=midi.source_offset,right=left+midi.length;
    for(auto& note:midi.notes){
        const auto begin=std::max(note.start,left),end=std::min(note.start+note.length,right);
        if(begin<end&&!note.service&&!(bass.bass_root_chromatic&&keys[note.channel][note.pitch])){
            const auto on=time.to_samples(midi.start+begin-left);
            const auto degree=audio::bass_context_degree(harmony.at(on),note.pitch,bass.settings.key,
                -1,bass.bass_chromatic,bass.bass_tessitura,bass.bass_root_chromatic);
            // Keep authored notes even if the degree mode could not map them.
            if(degree.pitch>=0)note.pitch=degree.pitch;
        }
    }
}
}
void Application::set_clip_smart_arranger_enabled(const Id& id,bool enabled){
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Arranger is Studio-only");
    struct SetClipArranger final : ICommand {
        Id clip;
        bool enabled{};
        processing::ArticulationKeys keys{};
        double advance_ticks{};
        std::string_view name() const override {
            return enabled?"Enable clip Smart Arranger":"Convert Smart Arranger clip to MIDI";
        }
        void apply(Project& p) const override {
            const auto at=std::ranges::find(p.clips,clip,&Clip::id);
            require(at!=p.clips.end()&&at->midi,"Smart Arranger requires a MIDI clip");
            if(at->smart_arranger_enabled==enabled)return;
            if(enabled&&at->midi->riff_adapt_enabled)throw std::invalid_argument("Disable Riff Adapt before enabling legacy Smart Arranger");
            if(enabled&&at->midi->bass_degree_source){
                at->midi->notes=std::move(*at->midi->bass_degree_source);
                at->midi->bass_degree_source.reset();
            }
            if(!enabled)if(const auto* bass=audio::bass_arranger(p,at->track)){
                auto& midi=*at->midi;
                midi.bass_degree_source=midi.notes;
                bake_bass_notes(p,midi,*bass,keys,advance_ticks);
            }
            at->smart_arranger_enabled=enabled;
        }
    } command;
    command.clip=id;
    if(!enabled){
        const auto p=services_.projects->state().project;
        const auto clip=std::ranges::find(p->clips,id,&Clip::id);
        if(clip!=p->clips.end()){command.keys=instrument_articulation_keys(clip->track);command.advance_ticks=prelisten_ticks(clip->track);}
    }
    command.enabled=enabled;
    edit_clip_command(command);
}
void Application::set_riff_source_chords(const Id& id,std::vector<SourceChordMarker> markers){
    require(workspace_!=Workspace::live&&!performance_plan_,"Riff Adapt is Studio-only");
    struct Command final:ICommand {
        Id clip;std::vector<SourceChordMarker> markers;processing::ArticulationKeys keys{};double advance_ticks{};
        std::string_view name()const override{return "Edit riff source chords";}
        void apply(Project& p)const override{
            const auto at=std::ranges::find(p.clips,clip,&Clip::id);
            require(at!=p.clips.end()&&at->midi,"Select a MIDI clip");
            // Assigning source harmony is the explicit migration boundary for
            // legacy degree-coded Bass clips. Preserve the current audible pitches,
            // then use the user's authored source harmony rather than raw C degrees.
            if(!markers.empty()&&at->smart_arranger_enabled)
                if(const auto* bass=audio::bass_arranger(p,at->track)){
                    bake_bass_notes(p,*at->midi,*bass,keys,advance_ticks);
                    at->midi->bass_degree_source.reset();
                    at->smart_arranger_enabled=false;
                }
            if(at->midi->source_chords!=markers){
                const auto marker_at=[](const std::vector<SourceChordMarker>& values,Tick tick)->std::optional<SourceChordMarker>{
                    const auto next=std::ranges::upper_bound(values,tick,{},&SourceChordMarker::start);
                    if(next==values.begin()||tick>=std::prev(next)->end)return {};
                    return *std::prev(next);
                };
                for(auto& note:at->midi->notes){
                    const auto old=marker_at(at->midi->source_chords,note.start),next=marker_at(markers,note.start);
                    const bool unchanged=(!old&&!next)||(old&&next&&old->symbol==next->symbol&&
                        old->harmony==next->harmony&&old->key==next->key&&old->next_harmony==next->next_harmony);
                    if(!unchanged){note.riff_literal=false;note.riff_source.reset();}
                }
                at->midi->source_chords=markers;
                if(std::ranges::none_of(markers,[](const auto& m){return m.harmony.has_value();})){
                    at->midi->riff_adapt_enabled=false;
                    for(auto& note:at->midi->notes){note.riff_source.reset();note.riff_literal=false;note.riff_tessitura=-1;note.tessitura_percent=0;note.tessitura_group=0;note.tessitura_rank_percent=0;note.tessitura_chord_steps=false;note.tessitura_original_pitch=-1;}
                }
            }
        }
    } command;command.clip=id;command.markers=std::move(markers);
    std::ranges::sort(command.markers,{},&SourceChordMarker::start);
    const auto p=services_.projects->state().project;
    if(const auto at=std::ranges::find(p->clips,id,&Clip::id);at!=p->clips.end()){
        command.keys=instrument_articulation_keys(at->track);command.advance_ticks=prelisten_ticks(at->track);
    }
    edit_clip_command(command);
}
bool Application::riff_adapt_eligible(const Project& p,const Clip& c){
    if(!c.midi)return false;
    const auto track=std::ranges::find(p.tracks,c.track,&Track::id);
    if(track==p.tracks.end()||track->midi_drum_mode)return false;
    if(c.midi->riff_adapt_enabled)return true;
    return std::ranges::any_of(c.midi->source_chords,[](const auto& marker){return marker.harmony.has_value();})&&
        !(c.smart_arranger_enabled&&(audio::bass_arranger(p,c.track)||
        std::ranges::any_of(p.smart_arrangers,[&](const SmartArranger& a){return a.enabled&&a.lead==c.track;})));
}
void Application::set_clip_riff_adapt_enabled(const Id& id,bool enabled){
    set_clips_riff_adapt_enabled({id},enabled);
}
void Application::toggle_clip_riff_adapt(std::vector<Id> ids){
    require(workspace_!=Workspace::live&&!performance_plan_,"Riff Adapt is Studio-only");
    const auto p=services_.projects->state().project;
    std::erase_if(ids,[&](const Id& id){const auto at=std::ranges::find(p->clips,id,&Clip::id);return at==p->clips.end()||!riff_adapt_eligible(*p,*at);});
    if(ids.empty())return;
    const bool enabled=std::ranges::any_of(ids,[&](const Id& id){return !std::ranges::find(p->clips,id,&Clip::id)->midi->riff_adapt_enabled;});
    set_clips_riff_adapt_enabled(std::move(ids),enabled);
}
void Application::set_clips_riff_adapt_enabled(std::vector<Id> ids,bool enabled){
    require(workspace_!=Workspace::live&&!performance_plan_,"Riff Adapt is Studio-only");
    const auto p=services_.projects->state().project;
    struct Command final:ICommand {
        std::vector<std::pair<Id,processing::ArticulationKeys>> clips;bool enabled{};
        std::string_view name()const override{return enabled?"Enable Riff Adapt":"Disable Riff Adapt";}
        void apply(Project& p)const override{
            for(const auto& [id,keys]:clips){
                const auto at=std::ranges::find(p.clips,id,&Clip::id);
                require(at!=p.clips.end()&&at->midi,"Select a MIDI clip");
                at->midi->riff_adapt_enabled=enabled;
                if(enabled){
                    at->smart_arranger_enabled=false;
                    for(auto& n:at->midi->notes)if(!n.riff_source&&keys[n.channel][n.pitch]){n.service=true;n.riff_literal=false;}
                }
            }
        }
    } command;command.enabled=enabled;
    for(const auto& id:ids){
        const auto at=std::ranges::find(p->clips,id,&Clip::id);
        require(at!=p->clips.end()&&at->midi,"Select a MIDI clip");
        if(at->midi->riff_adapt_enabled==enabled)continue;
        if(enabled)require(std::ranges::any_of(at->midi->source_chords,[](const auto& marker){return marker.harmony.has_value();}),"Assign a source chord before enabling Riff Adapt");
        const auto track=std::ranges::find(p->tracks,at->track,&Track::id);
        require(track!=p->tracks.end()&&!track->midi_drum_mode,"Riff Adapt requires a melodic MIDI track");
        if(enabled)require(riff_adapt_eligible(*p,*at),"Convert legacy Smart Arranger clip to actual MIDI before Riff Adapt");
        command.clips.emplace_back(id,enabled?instrument_articulation_keys(at->track):processing::ArticulationKeys{});
    }
    if(!command.clips.empty())edit_clip_command(command);
}
std::vector<MidiNote> Application::adapted_riff_notes(const Id& id)const{
    const auto p=services_.projects->state().project;
    const auto at=std::ranges::find(p->clips,id,&Clip::id);
    require(at!=p->clips.end()&&at->midi,"Select a MIDI clip");
    return audio::adapt_riff_notes(*p,*at,prelisten_ticks(at->track));
}
void Application::apply_clip_riff_adapt(const Id& id){
    require(workspace_!=Workspace::live&&!performance_plan_,"Riff Adapt is Studio-only");
    const auto p=services_.projects->state().project;
    const auto at=std::ranges::find(p->clips,id,&Clip::id);
    require(at!=p->clips.end()&&at->midi&&at->midi->riff_adapt_enabled,"Enable Riff Adapt first");
    struct Command final:ICommand {
        Id clip;double advance{};
        std::string_view name()const override{return "Apply Riff Adapt to MIDI";}
        void apply(Project& p)const override{
            const auto at=std::ranges::find(p.clips,clip,&Clip::id);
            require(at!=p.clips.end()&&at->midi&&at->midi->riff_adapt_enabled,"Select an enabled Riff Adapt clip");
            at->midi->notes=audio::adapt_riff_notes(p,*at,advance);
            at->midi->riff_adapt_enabled=false;at->smart_arranger_enabled=false;
            at->midi->source_chords.clear();at->midi->bass_degree_source.reset();
            for(auto& n:at->midi->notes){n.riff_literal=false;n.riff_source.reset();n.riff_tessitura=-1;n.tessitura_percent=0;n.tessitura_group=0;n.tessitura_rank_percent=0;n.tessitura_chord_steps=false;n.tessitura_original_pitch=-1;}
        }
    } command;command.clip=id;command.advance=prelisten_ticks(at->track);
    edit_clip_command(command);
}
// Preserve the legacy flag on loaded/copied clips. New Bass clips always
// contain literal MIDI, including when the arranger itself is bypassed.
static bool use_clip_arranger(const Project& project,const Id& track){
    return std::ranges::none_of(project.smart_arrangers,[&](const auto& a){
        return a.type==SmartArrangerType::bass&&a.lead==track;
    });
}
Id Application::create_midi_clip(const Id& track,Tick start,Tick length){Clip c;c.id=new_id();c.track=track;c.name="MIDI clip";c.smart_arranger_enabled=use_clip_arranger(*services_.projects->state().project,track);c.midi=MidiClip{start,length,0,{}};
    const auto p=services_.projects->state().project;
    for(const auto& item:p->clips)if(item.track==track&&item.midi)
        c.midi->articulation_lanes=std::max(c.midi->articulation_lanes,item.midi->articulation_lanes);
    edit(AddMidiClip{c});return c.id;}
std::uint64_t Application::live_note_activity(const Id& track) const noexcept {
    const auto at = std::find(mixer_tracks_.begin(), mixer_tracks_.end(), track);
    return at == mixer_tracks_.end() ? 0 : engine_->live_note_activity(static_cast<std::size_t>(at - mixer_tracks_.begin()));
}
processing::ArticulationKeys Application::instrument_articulation_keys(const Id& id) const {
    const auto runtime=insert_runtime_.find(id.value);
    if(runtime==insert_runtime_.end()||!runtime->second.graph)return {};
    const auto p=services_.projects->state().project;
    const auto track=std::ranges::find(p->tracks,id,&Track::id);
    if(track==p->tracks.end()||track->inserts.empty())return {};
    return runtime->second.graph->articulation_keys(track->inserts.front().id);
}
int Application::take_instrument_output_note(const Id& id) {
    const auto runtime = insert_runtime_.find(id.value);
    if (runtime == insert_runtime_.end() || !runtime->second.graph) return -1;
    const auto p = services_.projects->state().project;
    const auto track = std::find_if(p->tracks.begin(), p->tracks.end(), [&](const auto& t) { return t.id == id; });
    if (track == p->tracks.end() || track->kind != TrackKind::instrument || track->inserts.empty()) return -1;
    return runtime->second.graph->take_output_note(track->inserts.front().id);
}
bool Application::audition_note(const Id& track,int pitch,int velocity,int channel,bool on,unsigned release_ms){
    if(recording()||pitch<0||pitch>127||velocity<1||velocity>127||channel<0||channel>15)return false;
    const auto at=std::find(mixer_tracks_.begin(),mixer_tracks_.end(),track);if(at==mixer_tracks_.end())return false;
    return engine_->enqueue_audition_midi({engine_->midi_generation(),static_cast<std::size_t>(at-mixer_tracks_.begin()),{0,on?processing::MidiKind::note_on:processing::MidiKind::note_off,static_cast<std::uint8_t>(channel),static_cast<std::uint8_t>(pitch),static_cast<std::uint8_t>(velocity)},0,on?0U:release_ms});
}
bool Application::preview_riff(const Id& track,MidiClip midi,const std::optional<ArticulationMap>& map,audio::RiffPreviewOptions options){
    if(!options.sync)require_not_playing();
    require_not_recording();require(!export_active()&&audio_running(),"Connect audio before previewing a groove");
    const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,track,&Track::id);
    require(t!=p->tracks.end()&&t->kind==TrackKind::instrument&&!t->inserts.empty()&&!p->freeze_for(track),"Select an unfrozen instrument track with a loaded instrument");
    const auto at=std::ranges::find(mixer_tracks_,track);require(at!=mixer_tracks_.end(),"Instrument route unavailable");
    const auto index=static_cast<std::size_t>(at-mixer_tracks_.begin());
    if(options.sync){
        require(workspace_!=Workspace::live&&!performance_plan_,"Sync preview is available in Studio only");
        require(engine_->riff_preview_sync_available(index),"Sync preview requires an available instrument route");
        options.next_bar=engine_->state().playback==PlaybackState::playing&&!options.replace;
    }
    if(map)map->validate();
    // The existing MIDI scheduler compiles at a constant reference tempo in
    // Sync, so every authored tick remains exact. The device callback maps
    // this reference directly onto the project tempo map. Autonomous preview
    // retains its existing constant tempo from the current playhead.
    Project preview;preview.id=new_id();preview.title="Groove preview";preview.sample_rate=options.sync?audio::RiffPreview::sync_reference_rate:engine_->config().sample_rate;
    const Timeline timeline(p->time,p->sample_rate);const auto tick=timeline.to_ticks(engine_->state().sample);
    auto tempo=std::upper_bound(p->time.tempos.begin(),p->time.tempos.end(),tick,[](Tick position,const TempoPoint& point){return position<point.tick;});
    preview.time.tempos={{0,options.sync||tempo==p->time.tempos.begin()?120.0:(tempo-1)->bpm}};
    Track source;source.id=track;source.name=t->name;source.kind=TrackKind::instrument;source.midi_channel=t->midi_channel;source.midi_output_channel=t->midi_output_channel;source.articulations=map;preview.tracks.push_back(std::move(source));
    midi.start=0;midi.source_offset=0;require(midi.length>0&&midi.length<=max_tick,"Invalid riff preview range");for(auto& n:midi.notes)n.id=new_id();for(auto& e:midi.events)e.id=new_id();
    Clip clip;clip.id=new_id();clip.track=track;clip.name="Groove preview";clip.smart_arranger_enabled=false;clip.midi=std::move(midi);preview.clips.push_back(std::move(clip));preview.validate();
    const auto& sourceMidi=*preview.clips.front().midi;
    const bool hasSourceHarmony=std::ranges::any_of(sourceMidi.source_chords,[](const auto& marker){return marker.harmony.has_value();});
    const bool hasTessitura=std::ranges::any_of(sourceMidi.notes,[](const auto& note){return !note.service&&note.tessitura_percent!=0;});
    const std::array<Id,1> tracks{track};auto notes=audio::compile_midi_clips(preview,tracks);auto controls=audio::compile_midi_events(preview,tracks);const auto length=Timeline(preview.time,preview.sample_rate).to_samples(preview.clips.front().midi->length);
    std::vector<audio::RiffPreviewVariation> variations;
    if(options.sync&&options.riff_adapt&&(hasSourceHarmony||hasTessitura)){
        // Both marked riffs and markerless register projection use the exact
        // origin that the RT scheduler uses for launch and replacement.
        const auto anchor=audio::riff_preview_sync_anchor(timeline,tick,options.next_bar,options.replace,
            engine_->state().playback==PlaybackState::playing);
        options.sync_origin_quarter=static_cast<double>(anchor)/ppq;
        auto target=*p;
        if(auto dest=std::ranges::find(target.tracks,track,&Track::id);dest!=target.tracks.end())dest->articulations=map;
        variations=audio::prepare_harmonic_riff_preview(target,preview,track,anchor,prelisten_ticks(track),
            notes.front(),controls.front().size());
    }
    const bool joint_start=options.sync&&engine_->state().playback!=PlaybackState::playing;
    // Preserve the usual stretch/ARA/live-router preparation when starting
    // the project from an idle transport. Starting preview itself does not
    // restart the device or modify the project.
    if(joint_start)prepare_transport_play(true);
    const auto current=std::ranges::find(mixer_tracks_,track);
    require(current!=mixer_tracks_.end(),"Instrument route unavailable");
    const bool ok=engine_->start_riff_preview(static_cast<std::size_t>(current-mixer_tracks_.begin()),std::move(notes.front()),length,std::move(controls.front()),options,std::move(variations));
    // Publish the prepared request before Play so the device cannot advance
    // the project head before its synchronized preview is ready. A callback
    // arriving before the Play command simply keeps the request waiting.
    if(ok&&joint_start){try{transport_->play();}catch(...){stop_riff_preview();throw;}}
    return ok;
}
Id Application::import_riff_clip(const Id& track,Tick start,std::string name,MidiClip midi,const std::optional<ArticulationMap>& map){
    require_not_playing();require_not_recording();const auto p=services_.projects->state().project;const auto t=std::ranges::find(p->tracks,track,&Track::id);
    require(t!=p->tracks.end()&&t->kind==TrackKind::instrument&&!p->freeze_for(track),"Drop the groove on an unfrozen instrument track");
    require(map==t->articulations,"Destination articulation map changed before drop");
    require(start>=0&&start<=max_tick&&midi.length>0&&midi.length<=max_tick-start,"Riff exceeds timeline range");
    stop_riff_preview();midi.start=start;midi.source_offset=0;for(auto& n:midi.notes)n.id=new_id();for(auto& e:midi.events)e.id=new_id();
    Clip clip;clip.id=new_id();clip.track=track;clip.name=std::move(name);clip.smart_arranger_enabled=false;clip.midi=std::move(midi);const auto id=clip.id;
    if(!clip.midi->riff_adapt_enabled&&std::ranges::any_of(clip.midi->notes,[](const auto& note){return note.tessitura_percent!=0;})){
        auto projected=clip.midi->notes;
        audio::apply_riff_tessitura(*p,clip,projected,prelisten_ticks(track));
        for(std::size_t n=0;n<projected.size();++n){
            auto& note=projected[n];
            if(!note.service&&note.tessitura_percent!=0)note.tessitura_original_pitch=clip.midi->notes[n].pitch;
        }
        clip.midi->notes=std::move(projected);
    }
    // One ordinary MIDI clip command carries notes and articulation events, so
    // its complete import can be undone/redone together with existing contracts.
    edit_clip_command(AddMidiClip{std::move(clip)});
    return id;
}
void Application::edit_midi_notes(const Id& id,std::vector<Id> selected,const NoteEdit& settings){
    require_not_recording();const auto p=services_.projects->state().project;const auto at=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});require(at!=p->clips.end()&&at->midi.has_value(),"select a MIDI clip");
    if(transform_midi_notes(*at->midi,selected,settings)==at->midi->notes)return;
    edit_clip_command(EditMidiNotes{id,std::move(selected),settings});
}
void Application::set_midi_events(const Id& id,std::vector<MidiChannelEvent> events){edit_clip_command(SetMidiEvents{id,std::move(events)});}
void Application::set_midi_notes(const Id& id,std::vector<MidiNote> notes){edit_clip_command(SetMidiNotes{id,std::move(notes)});}
void Application::set_midi_notes_batch(std::vector<MidiNoteBatchEdit> edits){
    if(edits.empty())return;
    struct Batch final:ICommand {
        std::vector<MidiNoteBatchEdit> edits;
        std::string_view name()const override{return "Edit selected MIDI notes";}
        void apply(Project& p)const override{
            std::set<std::string> seen;
            for(const auto& item:edits){
                require(item.before.midi.has_value()&&seen.insert(item.before.id.value).second,"Invalid MIDI batch target");
                const auto at=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==item.before.id;});
                require(at!=p.clips.end()&&*at==item.before,"MIDI clip changed; retry note edit");
            }
            for(const auto& item:edits){
                SetMidiNotes{item.before.id,item.notes,item.preserve_tessitura}.apply(p);
                // Only newly inserted notes can grow a short destination. Existing
                // trimmed notes must not reveal their hidden tails on velocity edits.
                auto& dest=*std::ranges::find(p.clips,item.before.id,&Clip::id)->midi;
                std::set<std::string> original;
                for(const auto& n:item.before.midi->notes)original.insert(n.id.value);
                for(const auto& n:item.notes)if(!original.contains(n.id.value))
                    dest.length=std::max(dest.length,n.start+n.length-dest.source_offset);
            }
        }
    } command;
    command.edits=std::move(edits);
    edit_clip_command(command);
}
namespace {
bool valid_quantize_preferences(const MidiQuantizePreferences& p){
    const auto percent=[](int v){return v>=0&&v<=100;};
    return p.divisor>=1&&p.divisor<=64&&(p.divisor&(p.divisor-1))==0&&p.shape>=0&&p.shape<=4
        &&percent(p.swing)&&percent(p.start)&&percent(p.end)&&percent(p.range);
}
}
MidiQuantizePreferences Application::midi_quantize_preferences() const {
    const auto found=std::find_if(document_.extensions.begin(),document_.extensions.end(),[](const auto& e){return e.tag=="MQTZ";});
    if(found==document_.extensions.end())return {};
    MidiQuantizePreferences p;int revision{},snap{};
    std::istringstream in(found->bytes);
    if(!(in>>revision>>p.divisor>>p.shape>>p.swing>>p.start>>p.end>>p.range>>snap)||revision!=1||snap<0||snap>1||!valid_quantize_preferences(p))return {};
    in>>std::ws;if(!in.eof())return {};
    p.snap=snap!=0;return p;
}
void Application::set_midi_quantize_preferences(MidiQuantizePreferences p){
    require(valid_quantize_preferences(p),"invalid MIDI quantize preferences");
    if(p==midi_quantize_preferences())return;
    const auto bytes=std::string("1 ")+std::to_string(p.divisor)+" "+std::to_string(p.shape)+" "+std::to_string(p.swing)+" "+std::to_string(p.start)+" "+std::to_string(p.end)+" "+std::to_string(p.range)+" "+std::to_string(p.snap?1:0);
    std::erase_if(document_.extensions,[](const auto& e){return e.tag=="MQTZ";});
    document_.extensions.push_back({"MQTZ",bytes});
    unsaved_=true;
}
ClipAutomationPreferencesMap Application::clip_automation_preferences()const{
    const auto found=std::ranges::find(document_.extensions,"CAVW",&persistence::Extension::tag);
    ClipAutomationPreferencesMap result;
    if(found!=document_.extensions.end()){
    std::istringstream in(found->bytes);int version{};std::size_t count{};
    if(!(in>>version>>count)||version!=1||count>65536)return {};
    for(std::size_t i=0;i<count;++i){
        std::string id;ClipAutomationPreferences prefs;int visible{},hasKey{};MidiAutomationKey key;
        std::size_t colors{};
        if(!(in>>std::quoted(id)>>visible>>hasKey>>key.type>>key.channel>>key.number>>colors)||
            id.empty()||id.size()>128||visible<0||visible>1||hasKey<0||hasKey>1||colors>4096||
            (hasKey&&!key.valid()))return {};
        prefs.visible=visible!=0;if(hasKey)prefs.selected=key;
        for(std::size_t j=0;j<colors;++j){MidiAutomationKey lane;std::uint32_t rgb{};
            if(!(in>>lane.type>>lane.channel>>lane.number>>rgb)||!lane.valid()||rgb>0xffffffu||
                !prefs.colors.emplace(lane,rgb).second)return {};
        }
        if(!result.emplace(id,std::move(prefs)).second)return {};
    }
    in>>std::ws;if(!in.eof())return {};
    }
    // A separate optional extension preserves compatibility with old CAVW readers.
    const auto off=std::ranges::find(document_.extensions,"CAOF",&persistence::Extension::tag);
    if(off!=document_.extensions.end()){
        std::istringstream stream(off->bytes);int version{};std::size_t count{};
        if(!(stream>>version>>count)||version!=1||count>65536)return result;
        ClipAutomationPreferencesMap disabled;
        for(std::size_t i=0;i<count;++i){std::string id;std::size_t n{};
            if(!(stream>>std::quoted(id)>>n)||id.empty()||id.size()>128||n>4096)return result;
            auto& target=disabled[id].disabled;
            for(std::size_t j=0;j<n;++j){MidiAutomationKey key;if(!(stream>>key.type>>key.channel>>key.number)||!key.valid()||!target.insert(key).second)return result;}
        }
        stream>>std::ws;if(!stream.eof())return result;
        for(auto& [id,prefs]:disabled)result[id].disabled=std::move(prefs.disabled);
    }
    const auto plugin=std::ranges::find(document_.extensions,"CAPV",&persistence::Extension::tag);
    if(plugin!=document_.extensions.end()){
        std::istringstream input(plugin->bytes);int version{};std::size_t count{};
        if(!(input>>version>>count)||version!=1||count>65536)return result;
        std::map<std::string,AutomationKey> selections;
        for(std::size_t i=0;i<count;++i){
            std::string id,slot;std::uint32_t parameter{};
            if(!(input>>std::quoted(id)>>std::quoted(slot)>>parameter)||id.empty()||id.size()>128||slot.empty()||slot.size()>128||
               !selections.emplace(id,AutomationKey{TrackAutomationTarget::plugin,Id{slot},parameter}).second)return result;
        }
        input>>std::ws;if(!input.eof())return result;
        for(const auto& [id,key]:selections)result[id].plugin_selected=key;
    }
    return result;
}
void Application::set_clip_automation_preferences(const Id& id,ClipAutomationPreferences prefs){
    const auto p=services_.projects->state().project;
    const auto clip=std::ranges::find(p->clips,id,&Clip::id);
    require(clip!=p->clips.end(),"Select a clip");
    const auto lanes=clip->midi?midi_automation_lanes(clip->midi->events):std::vector<MidiAutomationKey>{};
    require(clip->midi||(!prefs.selected&&prefs.colors.empty()&&prefs.disabled.empty()),"MIDI controller requires a MIDI clip");
    require(!prefs.plugin_selected||std::ranges::find(clip->automation,*prefs.plugin_selected,&TrackAutomationLane::target)!=clip->automation.end(),"Missing clip plugin automation");
    const auto exists=[&](MidiAutomationKey key){return std::ranges::find(lanes,key)!=lanes.end();};
    require(!prefs.selected||prefs.selected->valid(),"Invalid MIDI automation lane");
    require(prefs.colors.size()<=4096&&prefs.disabled.size()<=4096,"Too many MIDI automation settings");
    std::erase_if(prefs.colors,[&](const auto& pair){return !exists(pair.first)&&prefs.selected!=pair.first;});
    for(const auto& [key,rgb]:prefs.colors)require(key.valid()&&rgb<=0xffffffu,"Invalid MIDI automation color");
    for(const auto& key:prefs.disabled)require(key.valid(),"Invalid disabled MIDI automation lane");
    auto all=clip_automation_preferences();
    if(const auto old=all.find(id.value);old!=all.end()&&old->second==prefs)return;
    std::erase_if(all,[&](const auto& pair){return std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id.value==pair.first;});});
    if(!prefs.visible&&!prefs.selected&&!prefs.plugin_selected&&prefs.colors.empty()&&prefs.disabled.empty())all.erase(id.value);else all.insert_or_assign(id.value,std::move(prefs));
    require(all.size()<=65536,"Too many MIDI automation views");
    std::ostringstream bytes;bytes<<"1 "<<all.size()<<'\n';
    for(const auto& [key,value]:all){
        const auto selected=value.selected.value_or(MidiAutomationKey{});
        bytes<<std::quoted(key)<<' '<<value.visible<<' '<<value.selected.has_value()<<' '<<selected.type<<' '<<selected.channel<<' '<<selected.number<<' '<<value.colors.size()<<'\n';
        for(const auto& [lane,rgb]:value.colors)bytes<<lane.type<<' '<<lane.channel<<' '<<lane.number<<' '<<rgb<<'\n';
    }
    std::erase_if(document_.extensions,[](const auto& e){return e.tag=="CAVW";});
    if(!all.empty())document_.extensions.push_back({"CAVW",bytes.str()});
    const auto offCount=std::ranges::count_if(all,[](const auto& e){return !e.second.disabled.empty();});
    std::ostringstream off;off<<"1 "<<offCount<<'\n';
    for(const auto& [key,value]:all)if(!value.disabled.empty()){
        off<<std::quoted(key)<<' '<<value.disabled.size()<<'\n';
        for(const auto& lane:value.disabled)off<<lane.type<<' '<<lane.channel<<' '<<lane.number<<'\n';
    }
    std::erase_if(document_.extensions,[](const auto& e){return e.tag=="CAOF";});if(offCount)document_.extensions.push_back({"CAOF",off.str()});
    const auto pluginCount=std::ranges::count_if(all,[](const auto& e){return e.second.plugin_selected.has_value();});
    std::ostringstream plugin;plugin<<"1 "<<pluginCount<<'\n';
    for(const auto& [key,value]:all)if(value.plugin_selected)
        plugin<<std::quoted(key)<<' '<<std::quoted(value.plugin_selected->instance.value)<<' '<<value.plugin_selected->parameter<<'\n';
    std::erase_if(document_.extensions,[](const auto& e){return e.tag=="CAPV";});
    if(pluginCount)document_.extensions.push_back({"CAPV",plugin.str()});
    unsaved_=true;
}
AutomationMode Application::midi_automation_mode(const Id& id,MidiAutomationKey key,std::optional<bool> known_off)const{
    const auto armed=std::ranges::find_if(midi_write_arms_,[&](const auto& a){return a.clip==id&&a.key==key;});
    if(armed!=midi_write_arms_.end())return armed->mode;
    if(known_off)return *known_off?AutomationMode::off:AutomationMode::read;
    const auto prefs=clip_automation_preferences();const auto at=prefs.find(id.value);
    return at!=prefs.end()&&at->second.disabled.contains(key)?AutomationMode::off:AutomationMode::read;
}
void Application::set_midi_automation_mode(const Id& id,MidiAutomationKey key,AutomationMode mode){
    require_not_playing();require(workspace_!=Workspace::live&&!performance_plan_,"MIDI automation modes are Studio-only");
    const auto p=services_.projects->state().project;const auto clip=std::ranges::find(p->clips,id,&Clip::id);
    require(clip!=p->clips.end()&&clip->midi&&key.valid(),"Select a valid MIDI automation lane");
    const auto track=std::ranges::find(p->tracks,clip->track,&Track::id);
    if(writing_mode(mode)){
        require(track!=p->tracks.end()&&track->kind==TrackKind::instrument&&!p->freeze_for(track->id)&&!clip->muted,"Write requires an active instrument MIDI clip");
        // Avoid ambiguity if two overlapping clips schedule the same physical
        // channel/controller. Never suppress the other clip's automation.
        const auto& m=*clip->midi;
        for(const auto& other:p->clips)if(other.id!=id&&other.track==clip->track&&other.midi&&!other.muted&&
            other.midi->start<m.start+m.length&&other.midi->start+other.midi->length>m.start){
            require(std::ranges::none_of(other.midi->events,[&](const auto& e){return midi_automation_key(e)==key;}),"Overlapping clips use the same controller; separate them before writing");
        }
    }
    auto prefs=clip_automation_preferences()[id.value];prefs.selected=key;
    const bool wasOff=prefs.disabled.contains(key);if(mode==AutomationMode::off)prefs.disabled.insert(key);else prefs.disabled.erase(key);
    set_clip_automation_preferences(id,prefs);
    if(writing_mode(mode)){
        // One controller target per instrument track at a time; all other
        // controllers remain in Read. Other tracks may be armed independently.
        std::erase_if(midi_write_arms_,[&](const auto& a){return a.track==clip->track;});
        midi_write_arms_.push_back({id,clip->track,key,mode});
    }else std::erase_if(midi_write_arms_,[&](const auto& a){return a.clip==id&&a.key==key;});
    if(wasOff!=prefs.disabled.contains(key)&&device_)rebuild_audio(true);
}
std::optional<Project> Application::midi_enabled_project(const Project& source)const{
    if(workspace_==Workspace::live||performance_plan_)return {};
    const auto prefs=clip_automation_preferences();if(std::ranges::none_of(prefs,[](const auto& e){return !e.second.disabled.empty();}))return {};
    Project result=source;bool changed=false;
    for(auto& clip:result.clips)if(clip.midi){
        const auto at=prefs.find(clip.id.value);if(at==prefs.end()||at->second.disabled.empty())continue;
        changed|=std::erase_if(clip.midi->events,[&](const auto& e){return at->second.disabled.contains(midi_automation_key(e));})!=0;
    }
    if(!changed)return {};return result;
}
std::optional<MidiClip> Application::midi_controller_preview(const Id& id)const{
    const auto at=std::ranges::find_if(midi_captures_,[&](const auto& c){const auto& spec=c.recorder->controller_write();return spec&&spec->clip==id;});
    if(at==midi_captures_.end())return {};
    const auto p=services_.projects->state().project;const auto clip=std::ranges::find(p->clips,id,&Clip::id);if(clip==p->clips.end()||!clip->midi)return {};
    const Timeline time(p->time,p->sample_rate);auto midi=*clip->midi;const auto punches=at->recorder->controller_punches(time,true);
    apply_midi_controller_punches(midi,at->recorder->controller_write()->key,punches);return midi;
}
Id Application::duplicate_clip(const Id& id){
    struct CopyOne final:ICommand{
        Id source,result;bool follow{};std::string_view name()const override{return "Duplicate clip";}
        void apply(Project& p)const override{const auto before=p;DuplicateClip{source,result}.apply(p);if(follow)clip_automation::fromClips(p,before,std::array{source},std::array{result},false);}
    } command;command.source=id;command.result=new_id();command.follow=workspace_!=Workspace::live&&!performance_plan_;edit_clip_command(command);return command.result;
}
std::vector<Id> Application::duplicate_clips_at_ticks(std::vector<Id> ids,Tick delta){
    struct DuplicateGroup final:ICommand {
        std::vector<Id> ids,created;Tick shift{};bool follow{};
        std::string_view name()const override{return "Duplicate selected clips";}
        void apply(Project& p)const override{
            const auto before=p;const Timeline time(p.time,p.sample_rate);
            struct Destination {Id source,copy,track;Sample start;Tick tick;};
            std::vector<Destination> destinations;
            for(std::size_t index=0;index<ids.size();++index){
                const auto c=std::ranges::find(p.clips,ids[index],&Clip::id);
                require(c!=p.clips.end(),"Unknown source clip for duplication");
                const auto origin=clip_start(*c,time);
                const auto tick=c->midi?c->midi->start:time.to_ticks(origin);
                require(shift>0&&tick<=max_tick-shift,"Duplicated clip exceeds timeline");
                const auto targetTick=tick+shift;
                const auto remainder=c->midi?Sample{0}:origin-time.to_samples(tick);
                const auto target=time.to_samples(targetTick)+remainder;
                require(target>=0&&target<=max_sample,"Duplicated clip exceeds timeline");
                Sample end{};
                if(c->midi){
                    require(targetTick<=max_tick-c->midi->length,"Duplicated MIDI clip exceeds timeline");
                    end=time.to_samples(targetTick+c->midi->length);
                }else{
                    const auto duration=clip_end(*c,time)-origin;
                    require(duration>0&&target<=max_sample-duration,"Duplicated audio clip exceeds timeline");
                    end=target+duration;
                }
                // Do not jump, overwrite or silently overlap an unrelated
                // clip. Within the copied group, existing layering is retained.
                for(const auto& other:p.clips)
                    require(other.track!=c->track||clip_start(other,time)>=end||clip_end(other,time)<=target,
                            "Duplicated clips overlap existing clips");
                destinations.push_back({c->id,created[index],c->track,target,targetTick});
            }
            for(const auto& item:destinations){
                DuplicateClip{item.source,item.copy,item.track,item.start}.apply(p);
                // The command constructor uses samples for legacy drag/copy.
                // D is explicitly tick-based; avoid any round-trip at tempo boundaries.
                if(auto& clip=p.clips.back();clip.midi)clip.midi->start=item.tick;
            }
            if(follow)clip_automation::fromClips(p,before,ids,created,false);
        }
    } command;
    require(!ids.empty(),"Select clips to duplicate");
    std::set<std::string> unique;
    for(const auto& id:ids)require(unique.insert(id.value).second,"Duplicate source clip");
    command.ids=std::move(ids);command.shift=delta;command.follow=workspace_!=Workspace::live&&!performance_plan_;
    for(std::size_t i=0;i<command.ids.size();++i)command.created.push_back(new_id());
    edit_clip_command(command);
    return command.created;
}
Id Application::merge_midi_clips(std::vector<Id> ids){
    require(!ids.empty(),"Select MIDI clips to merge");
    const auto project=services_.projects->state().project;
    struct Merge final:ICommand{
        std::vector<Id> ids;Id result;
        std::map<std::string,double> advance;
        std::map<std::string,processing::ArticulationKeys> keys;
        std::string_view name()const override{return "Merge MIDI clips";}
        void apply(Project& p)const override{
            bool materialized=false;
            for(const auto& id:ids){
                const auto at=std::ranges::find(p.clips,id,&Clip::id);
                require(at!=p.clips.end()&&at->midi,"Select MIDI clips to merge");
                auto& m=*at->midi;
                const auto* bass=at->smart_arranger_enabled?audio::bass_arranger(p,at->track):nullptr;
                if(!m.riff_adapt_enabled&&m.source_chords.empty()&&!bass)continue;
                if(m.riff_adapt_enabled)m.notes=audio::adapt_riff_notes(p,*at,advance.at(at->track.value));
                else if(bass)bake_bass_notes(p,m,*bass,keys.at(at->track.value),advance.at(at->track.value));
                m.riff_adapt_enabled=false;m.source_chords.clear();m.bass_degree_source.reset();
                at->smart_arranger_enabled=false;
                for(auto& note:m.notes){note.riff_source.reset();note.riff_literal=false;note.riff_tessitura=-1;note.tessitura_percent=0;note.tessitura_group=0;note.tessitura_rank_percent=0;note.tessitura_chord_steps=false;note.tessitura_original_pitch=-1;}
                materialized=true;
            }
            if(ids.size()==1){require(materialized,"Select at least two MIDI clips on one track");return;}
            MergeMidiClips{ids,result}.apply(p);
            if(materialized){
                const auto merged=std::ranges::find(p.clips,result,&Clip::id);
                merged->smart_arranger_enabled=false;
            }
        }
    } command;
    command.ids=std::move(ids);command.result=command.ids.size()==1?command.ids.front():new_id();
    for(const auto& id:command.ids){
        const auto at=std::ranges::find(project->clips,id,&Clip::id);
        require(at!=project->clips.end()&&at->midi,"Select MIDI clips to merge");
        command.advance.try_emplace(at->track.value,prelisten_ticks(at->track));
        command.keys.try_emplace(at->track.value,instrument_articulation_keys(at->track));
    }
    const auto result=command.result;
    edit_clip_command(command);
    return result;
}
Id Application::copy_clip_range(const Clip& expected,Sample offset,Sample length,Sample destination,int track_delta){
    struct CopyRange final:ICommand {
        Clip source;
        Id result{new_id()},target;
        Sample begin{},end{},frames{},position{};bool follow{};
        std::string_view name()const override{return "Copy clip range";}
        void apply(Project& p)const override{
            require(std::ranges::find(p.clips,source)!=p.clips.end(),"Source clip changed; retry copy drag");
            const auto before=p;const Timeline time(p.time,p.sample_rate);
            DuplicateClip{source.id,result,target,clip_start(source,time)}.apply(p);
            auto& copy=p.clips.back();
            if(copy.midi){
                trim_midi_source(*copy.midi,time.to_ticks(begin),time.to_ticks(end));
                copy.midi->start=time.to_ticks(position);
            }else{
                trim_audio_source(copy,begin,end,frames);
                copy.start=position;
            }
            if(follow){auto window=source;if(window.midi)trim_midi_source(*window.midi,time.to_ticks(begin),time.to_ticks(end));else trim_audio_source(window,begin,end,frames);clip_automation::apply(p,before,{clip_automation::span(window,copy,time)});}
        }
    } command;
    const auto p=services_.projects->state().project;
    const Timeline time(p->time,p->sample_rate);
    const auto start=clip_start(expected,time),duration=clip_end(expected,time)-start;
    require(offset>=0&&length>0&&offset<=duration-length&&destination>=0&&destination<=max_sample-length,"Invalid copy range");
    const auto track=std::ranges::find(p->tracks,expected.track,&Track::id);
    const auto index=(track-p->tracks.begin())+track_delta;
    require(track!=p->tracks.end()&&index>=0&&index<std::ssize(p->tracks),"Invalid destination track");
    command.source=expected;
    command.target=p->tracks[static_cast<std::size_t>(index)].id;
    command.begin=start+offset;
    command.end=command.begin+length;
    command.position=destination;command.follow=workspace_!=Workspace::live&&!performance_plan_;
    if(!expected.midi)command.frames=source_frames(expected.id);
    edit_clip_command(command);
    return command.result;
}
std::vector<Id> Application::copy_clips(std::vector<Id> ids,Sample delta,int track_delta){
    struct Copies final:ICommand{std::vector<Id> source,created;Sample delta{};int track_delta{};bool follow{};std::string_view name()const override{return "Copy selected clips";}void apply(Project& p)const override{const auto before=p;const Timeline time(p.time,p.sample_rate);for(std::size_t i=0;i<source.size();++i){const auto c=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& item){return item.id==source[i];});require(c!=p.clips.end(),"unknown source clip");const auto t=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& item){return item.id==c->track;});const auto index=static_cast<int>(t-p.tracks.begin())+track_delta;require(index>=0&&index<static_cast<int>(p.tracks.size()),"copy exceeds track range");const auto start=clip_start(*c,time);require(delta>=-start&&delta<=max_sample-start,"copy exceeds timeline range");DuplicateClip{source[i],created[i],p.tracks[static_cast<std::size_t>(index)].id,start+delta}.apply(p);}if(follow)clip_automation::fromClips(p,before,source,created,false);}} command;
    require(!ids.empty(),"Select clips to copy");std::set<std::string> unique;for(const auto& id:ids)require(unique.insert(id.value).second,"duplicate source clip");
    command.source=std::move(ids);for(std::size_t i=0;i<command.source.size();++i)command.created.push_back(new_id());command.delta=delta;command.track_delta=track_delta;command.follow=workspace_!=Workspace::live&&!performance_plan_;edit_clip_command(command);return command.created;
}
void Application::set_musical_data(TimeMap time,std::vector<Chord> chords,std::vector<ArrangerSection> sections,std::vector<Marker> markers){
    require_not_playing();require_not_recording();require(!engine_->state().loop,"Turn off section loop before replacing musical data");
    const auto p=services_.projects->state().project;
    if(p->time==time&&p->chords==chords&&p->sections==sections&&p->markers==markers)return;
    if(p->time==time) {
        SetMusicalData command{std::move(time),std::move(chords),std::move(sections),std::move(markers)};
        auto candidate=*p;command.apply(candidate);candidate.validate();
        services_.projects->execute(command);return;
    }
    edit(SetMusicalData{std::move(time),std::move(chords),std::move(sections),std::move(markers)});
}
void Application::set_project_key(std::optional<ProjectKey> value){
    require_not_recording();
    if(services_.projects->state().project->keys.front().key!=value)
        edit_metadata(SetProjectKey{value});
}
void Application::set_keys(const std::vector<KeyPoint>& expected,std::vector<KeyPoint> values){
    require_not_recording();
    if(expected!=values)edit_metadata(SetKeyMap{expected,std::move(values)});
}
void Application::edit_project_tempos(const TimeMap& expected,std::vector<TempoPoint> values,bool follow){
    const auto current=services_.projects->state().project;
    auto candidate=*current;
    UpdateTempoMap{expected,std::move(values)}.apply(candidate);
    if(candidate.time==current->time)return;
    // Consecutive edits always project from the same unrounded source snapshot.
    const auto origin=tempo_result_&&tempo_follow_==follow&&
        tempo_edit::matches(*tempo_result_,*current,follow)?tempo_origin_:current;
    tempo_edit::project_from(candidate,*origin,follow);
    const tempo_edit::Command command(candidate);
    edit_timing(candidate,&command);
    tempo_origin_=origin;
    tempo_result_=services_.projects->state().project;
    tempo_follow_=follow;
}
bool Application::publish_tempo(const Project& candidate,const ICommand* command,std::optional<bool> history){
    validate_project_midi(candidate,smart_voicing_route());
    if(device_)validate_audio_edit_capacity(candidate);
    auto transaction=services_.projects->prepare_transaction(command,history);
    require(transaction!=nullptr,"Cannot stage tempo change");
    try{
        transaction->commit();
        rebuild_audio(true);
        transaction->finish();
    }catch(...){
        transaction->rollback();
        if(device_)try{rebuild_audio(true);}catch(...){disconnect();}
        throw;
    }
    transport_->poll();musical_->refresh();
    return true;
}
void Application::set_time_map(TimeMap time){
    const auto p=services_.projects->state().project;const SetMusicalData command{std::move(time),p->chords,p->sections,p->markers};auto candidate=*p;command.apply(candidate);edit_timing(std::move(candidate),&command);
}
void Application::set_meters(const TimeMap& expected,std::vector<MeterPoint> values){
    const UpdateMeterMap command{expected,std::move(values)};auto candidate=*services_.projects->state().project;command.apply(candidate);edit_timing(std::move(candidate),&command);
}
void Application::set_tempos(const TimeMap& expected,std::vector<TempoPoint> values){
    const UpdateTempoMap command{expected,std::move(values)};auto candidate=*services_.projects->state().project;command.apply(candidate);edit_timing(std::move(candidate),&command);
}
bool Application::edit_timing(Project candidate,const ICommand* command,std::optional<bool> history,bool midi,bool allow_loop,
                              bool harmony_metadata){
    require_not_playing();require_not_recording();const auto head=engine_->state();
    require(allow_loop||!head.loop,"Turn off loop before editing tempo/meter");require(!head.count_remaining,"End count-in before editing tempo/meter");
    const auto before=services_.projects->state().project;candidate.validate();if(candidate==*before)return false;
    auto only_time=candidate;only_time.time=before->time;
    const bool projectTempo=command?dynamic_cast<const tempo_edit::Command*>(command)!=nullptr:
        history&&services_.projects->history_name(*history)==tempo_edit::Command::label;
    bool audioChanged=false;
    if(projectTempo){
        only_time.markers=before->markers;only_time.chords=before->chords;only_time.sections=before->sections;
        require(only_time.tracks.size()==before->tracks.size(),"Unexpected automation track change");
        for(std::size_t i=0;i<only_time.tracks.size();++i){
            auto& target=only_time.tracks[i].automation;const auto& source=before->tracks[i].automation;
            require(target.size()==source.size(),"Unexpected automation lane change");
            for(std::size_t l=0;l<target.size();++l){require(target[l].points.size()==source[l].points.size(),"Unexpected automation point count");for(std::size_t j=0;j<target[l].points.size();++j)target[l].points[j].tick=source[l].points[j].tick;}
        }
        require(only_time.instrument_freezes.size()==before->instrument_freezes.size(),"Unexpected Freeze change");
        for(std::size_t i=0;i<only_time.instrument_freezes.size();++i)
            only_time.instrument_freezes[i].originals=before->instrument_freezes[i].originals;
        auto prior=*before;
        const auto midiClip=[](const Clip& clip){return clip.midi.has_value();};
        std::erase_if(only_time.clips,midiClip);
        std::erase_if(prior.clips,midiClip);
        audioChanged=only_time.clips!=prior.clips;
        only_time.clips.clear();prior.clips.clear();
        require(only_time==prior,"Unexpected change outside project timing");
        audio::validate_voice_capacity(candidate.clips);
    }
    else if(harmony_metadata)require(midi&&same_metadata(*before,candidate),"MIDI metadata publication must only edit metadata");
    else if(midi){auto prior=*before;std::erase_if(only_time.clips,[](const auto& c){return c.midi.has_value();});std::erase_if(prior.clips,[](const auto& c){return c.midi.has_value();});only_time.markers=prior.markers;require(only_time==prior&&candidate.time==before->time,"MIDI command must only change MIDI clips and markers");audio::validate_voice_capacity(candidate.clips);}
    else require(only_time==*before,"Timing command must only change the time map");
    auto document=snapshot();document.project=candidate;document.validate();
    const Timeline prepared_time(candidate.time,candidate.sample_rate);(void)prepared_time.musical_position(prepared_time.to_ticks(head.sample));Sample prior=-1;for(const auto& point:candidate.time.tempos){const auto sample=prepared_time.to_samples(point.tick);require(sample>prior,"Tempo points must occupy distinct samples");prior=sample;}
    prior=-1;for(const auto& point:candidate.time.meters){const auto sample=prepared_time.to_samples(prepared_time.to_ticks({point.bar,1,0}));require(sample>prior,"Meter points must occupy distinct samples");prior=sample;}
    std::optional<audio::AudioEngine::TimingPlan> plan;
    // A TimingPlan can reuse existing voices only when the audio is unchanged.
    if(audioChanged)return publish_tempo(candidate,command,history);
    bool ara_timing=false;
#ifdef MRS_HAS_ARA
    ara_timing=ara_&&!midi&&audio_name_!="Offline clock (no sound)";
#endif
    if(device_){const auto enabled=midi_enabled_project(candidate);plan=engine_->prepare_timing(enabled?*enabled:candidate,mixer_tracks_,ara_timing,smart_voicing_route(),prelisten_schedule(mixer_tracks_));}
    else validate_project_midi(candidate,smart_voicing_route());
    auto transaction=services_.projects->prepare_transaction(command,history);require(transaction!=nullptr,"Project store cannot stage timing edits");
    bool swapped=false,stopped=false;
    try{
#ifdef MRS_HAS_ARA
        if(ara_&&!midi){
            ara_->synchronize(candidate,[this](const auto& source){return asset(source);});
            if(plan&&plan->voices){
                audio::RenderGraph preview;preview.voices.swap(*plan->voices);std::size_t at{};
                for(const auto& clip:candidate.clips)if(!clip.midi){auto& voice=preview.voices.at(at++);const auto original=asset(clip.source);
                    if(voice.asset!=original){voice.asset=original;voice.source_offset=clip.source_offset;voice.stream.reset();}}
                ara_->apply(candidate,preview);
                for(auto& voice:preview.voices)if(voice.asset->file&&!voice.stream){voice.stream=std::make_shared<audio::ReadAhead>(voice.asset->file);voice.stream->prime(voice.source_offset+std::clamp(head.sample-voice.start,Sample{0},voice.length-1));}
                plan->voices->swap(preview.voices);
            }
        }
#endif
        if(device_){device_->stop();stopped=true;engine_->quiesce();engine_->swap_timing(*plan,midi);swapped=true;}
        transaction->commit();
        if(device_)device_->start(); // no project observers see an edit whose backend cannot restart
        transaction->finish();
    }catch(...){
        const auto error=std::current_exception();bool reopen=false;
        if(device_&&stopped){try{device_->stop();}catch(...){device_->close();reopen=true;}engine_->quiesce();}
        if(swapped)engine_->swap_timing(*plan,midi);
        transaction->rollback();
#ifdef MRS_HAS_ARA
        if(ara_&&!midi)ara_->synchronize(*before,[this](const auto& source){return asset(source);});
#endif
        if(device_&&stopped){try{if(reopen)device_->open(*device_config_,engine_);device_->start();}catch(const std::exception& recovery){throw std::runtime_error(std::string("Timing edit rolled back; audio could not restart: ")+recovery.what());}}
        std::rethrow_exception(error);
    }
    // After publication the model and engine are committed; projection failures must not undo only audio.
    // MIDI-only edits keep timing/head unchanged. Store publication and the UI
    // poll refresh projections; no throwing work may turn a committed AI edit
    // into a reported failure before its replay ledger is marked.
    if(!midi){transport_->poll();musical_->refresh();}return true;
}
Id Application::add_section(std::string name,Tick start,Tick end,std::uint32_t color){const auto id=new_id();edit_metadata(AddSection{{id,std::move(name),start,end,color}});return id;}
std::vector<Id> Application::transform_sections(const std::vector<ArrangerSection>& expected,Tick delta,bool copy){
    require(!expected.empty(),"Select sections first");auto values=expected;std::vector<Id> ids;
    for(auto& s:values){require(s.start>=0&&s.end>s.start&&s.end<=max_tick&&delta>=-s.start&&delta<=max_tick-s.end,"Section group exceeds timeline range");s.start+=delta;s.end+=delta;if(copy)s.id=new_id();ids.push_back(s.id);}
    // Copy still checks all source snapshots in this same metadata transaction.
    if(copy){values.insert(values.end(),expected.begin(),expected.end());}
    edit_metadata(EditSectionGroup{expected,std::move(values)});return ids;
}
void Application::remove_sections(const std::vector<ArrangerSection>& expected){
    require_not_recording();for(const auto& s:expected)require(std::none_of(document_.section_patches.begin(),document_.section_patches.end(),[&](const auto& b){return b.section==s.id;}),"Section is linked to a Live patch; remove the binding before deleting the group");
    edit_metadata(EditSectionGroup{expected,{}});
}
Id Application::copy_section(const ArrangerSection& expected,Tick start){const auto id=new_id();edit_metadata(CopySection{expected,id,start});return id;}
void Application::update_section(const ArrangerSection& expected,ArrangerSection value){edit_metadata(UpdateSection{expected,std::move(value)});}
void Application::set_section_colors(const std::vector<ArrangerSection>& expected,std::uint32_t color){
    auto values=expected;for(auto& s:values)s.color=color;edit_metadata(EditSectionGroup{expected,std::move(values)});
}
void Application::remove_section(const ArrangerSection& expected){
    require_not_recording();
    require(std::none_of(document_.section_patches.begin(),document_.section_patches.end(),[&](const auto& binding){return binding.section==expected.id;}),
        "Section is linked to a Live patch; remove the binding before deleting the section");
    edit_metadata(RemoveSection{expected});
}
void Application::edit_metadata(const ICommand& command,bool staged) {
    require_not_recording();
    const auto before = services_.projects->state().project;
    auto candidate = *before;
    command.apply(candidate); candidate.validate();
    if (candidate == *before) return;
    auto unchanged = candidate; unchanged.video=before->video;unchanged.chords = before->chords; unchanged.markers = before->markers;unchanged.sections=before->sections;unchanged.keys=before->keys;
    require(unchanged == *before, "Metadata command must only edit musical lanes");
    if(section_ranges_changed(*before,candidate)){require_not_playing();require(!engine_->state().count_remaining,"End count-in before editing section bounds");require(!engine_->state().loop,"Turn off loop before editing section bounds");}
    auto document=snapshot();document.project=candidate;document.validate();
    if(has_arranged_clip_playback(*before)&&(candidate.chords!=before->chords||candidate.keys!=before->keys)){
        if(!edit_clip_state(candidate,&command))edit_timing(std::move(candidate),&command,{},true,true,true);
        return;
    }
    // Control-thread ProjectStore publication refreshes the shared musical service.
    // No plugin capture, graph preparation, device restart or audio mailbox update.
    if(staged){auto transaction=services_.projects->prepare_transaction(&command);require(transaction!=nullptr,"Project store cannot stage AI edits");transaction->commit();try{transaction->finish();}catch(...){transaction->rollback();throw;}}
    else services_.projects->execute(command);
}
std::bitset<128> Application::held_chord_notes(const Id& instrument) const {
    const auto project = services_.projects->state().project;
    const auto track = std::find_if(project->tracks.begin(),project->tracks.end(),
        [&](const auto& value) {return value.id == instrument && value.kind == TrackKind::instrument;});
    return midi_inputs_ && track != project->tracks.end()
        ? midi_inputs_->held_notes(track->midi_input, track->midi_channel) : std::bitset<128>{};
}
Id Application::add_chord(std::string symbol, Tick start, Tick end, std::optional<ChordHarmony> harmony,
                          std::optional<std::uint32_t> color) {
    const auto id = new_id();
    edit_metadata(AddChord{{id,std::move(symbol),start,end,color,harmony}}); return id;
}
void Application::update_chord(const Chord& expected, Chord value) {
    edit_metadata(UpdateChord{expected,std::move(value)});
}
void Application::set_chord_colors(const std::vector<Chord>& expected,std::optional<std::uint32_t> color){
    auto values=expected;for(auto& c:values)c.color=color;edit_metadata(EditChordGroup{expected,std::move(values)});
}
void Application::remove_chord(const Chord& expected) { edit_metadata(RemoveChord{expected}); }
std::vector<Id> Application::transform_chords(const std::vector<Chord>& expected,Tick delta,bool copy){
    require(!expected.empty(),"Select chords first");auto values=expected;std::vector<Id> ids;
    for(auto& s:values){require(s.start>=0&&s.end>s.start&&s.end<=max_tick&&delta>=-s.start&&delta<=max_tick-s.end,"Chord group exceeds timeline range");s.start+=delta;s.end+=delta;if(copy)s.id=new_id();ids.push_back(s.id);}
    if(copy)values.insert(values.end(),expected.begin(),expected.end());
    edit_metadata(EditChordGroup{expected,std::move(values)});return ids;
}
void Application::remove_chords(const std::vector<Chord>& expected){require_not_recording();edit_metadata(EditChordGroup{expected,{}});}
std::vector<Id> Application::transform_markers(const std::vector<Marker>& expected,Tick delta,bool copy){
    require(!expected.empty(),"Select markers first");auto values=expected;std::vector<Id> ids;
    for(auto& s:values){require(s.tick>=0&&s.tick<=max_tick&&delta>=-s.tick&&delta<=max_tick-s.tick,"Marker group exceeds timeline range");s.tick+=delta;if(copy)s.id=new_id();ids.push_back(s.id);}
    if(copy)values.insert(values.end(),expected.begin(),expected.end());
    edit_metadata(EditMarkerGroup{expected,std::move(values)});return ids;
}
void Application::remove_markers(const std::vector<Marker>& expected){require_not_recording();for(const auto& s:expected)require(std::none_of(document_.actions.begin(),document_.actions.end(),[&](const auto& a){return a.marker==s.id;}),"Marker is linked to a LiveAction; remove the binding before deleting the group");edit_metadata(EditMarkerGroup{expected,{}});}
Id Application::copy_chord(const Chord& expected, Tick start) {
    const auto id = new_id(); edit_metadata(CopyChord{expected,id,start}); return id;
}
Id Application::add_marker(std::string name,Tick tick,MarkerKind kind) {
    const auto id=new_id();edit_metadata(AddMarker{{id,std::move(name),tick,kind}});return id;
}
void Application::set_video(std::vector<VideoRegion> regions) {
    struct EditVideo final : ICommand {
        std::vector<VideoRegion> value;
        std::string_view name() const override { return "Edit video"; }
        void apply(Project& p) const override { p.video=value; }
    } command;
    std::sort(regions.begin(),regions.end(),[](const auto& a,const auto& b){return a.start<b.start;});
    command.value=std::move(regions);
    edit_metadata(command);
}
void Application::update_marker(const Marker& expected,Marker value) { edit_metadata(UpdateMarker{expected,std::move(value)}); }
void Application::remove_marker(const Marker& expected) {
    require_not_recording();
    require(std::none_of(document_.actions.begin(),document_.actions.end(),[&](const auto& action){return action.marker==expected.id;}),
        "Marker is linked to a LiveAction; remove the binding before deleting the marker");
    edit_metadata(RemoveMarker{expected});
}
namespace {
template<class Mapping> void remap_midi_source(MidiClip& m,Mapping map){
    const auto offset=map(m.source_offset),end=map(m.source_offset+m.length);
    const auto notes=[&](auto& lane){for(auto& event:lane){
        const auto stop=map(event.start+event.length);event.start=map(event.start);
        event.length=std::max<Tick>(1,stop-event.start);
    }};
    notes(m.notes);if(m.bass_degree_source)notes(*m.bass_degree_source);notes(m.articulations);
    for(auto& event:m.events)event.start=map(event.start);
    for(auto& chord:m.source_chords){chord.start=map(chord.start);chord.end=map(chord.end);}
    m.source_offset=offset;m.length=std::max<Tick>(1,end-offset);
}
}
std::vector<Id> Application::import_midi(const std::vector<std::filesystem::path>& paths,std::optional<Id> target,Tick start,bool follow_tempo){
    require_not_playing();require_not_recording();require(!paths.empty()&&paths.size()<=128,"Select 1..128 MIDI files");require(start>=0&&start<=max_tick,"Invalid MIDI drop position");
    const auto current=services_.projects->state().project;
    if(target){const auto t=std::find_if(current->tracks.begin(),current->tracks.end(),[&](const auto& t){return t.id==*target;});require(t!=current->tracks.end()&&t->kind==TrackKind::instrument,"Drop MIDI on an instrument track or empty area");}
    auto candidate=*current;std::vector<Id> clips;bool usedTarget=false;
    const Timeline destination(candidate.time,candidate.sample_rate);
    const auto anchor=destination.to_samples(start);
    for(const auto& file:paths){auto parts=load_midi_file(file);for(auto& part:parts){
        auto& m=part.midi;m.source_bpm=part.source_time.tempos.front().bpm;
        if(!follow_tempo){
            const Timeline source(part.source_time,candidate.sample_rate);
            remap_midi_source(m,[&](Tick t){
                const auto elapsed=source.to_samples(t);require(elapsed<=max_sample-anchor,"MIDI import exceeds timeline range");
                return destination.to_ticks(anchor+elapsed)-start;
            });
            for(const auto& n:m.notes)m.length=std::max(m.length,n.start+n.length);
            for(const auto& e:m.events)m.length=std::max(m.length,e.start+1);
            m.source_timing_preserved=true;
        }
        const auto id=target&&!usedTarget?*target:new_id();if(!target||usedTarget)candidate.tracks.push_back({id,utf8(file.stem())+" — "+part.name,TrackKind::instrument,{}});usedTarget=true;
        require(part.midi.length<=max_tick-start,"MIDI drop exceeds timeline range");part.midi.start=start;
        Clip c;c.id=new_id();c.track=id;c.name=utf8(file.stem())+" — "+part.name;c.smart_arranger_enabled=use_clip_arranger(candidate,id);c.midi=std::move(part.midi);AddMidiClip{c}.apply(candidate);clips.push_back(c.id);
    }}
    commit_midi_project(std::move(candidate),"Import MIDI");return clips;
}
void Application::set_midi_source_tempo(const Id& id,double bpm){
    require_not_playing();require_not_recording();
    require(std::isfinite(bpm)&&bpm>=1&&bpm<=1000,"Source Tempo must be 1–1000 BPM");
    auto candidate=*services_.projects->state().project;
    const auto c=std::ranges::find(candidate.clips,id,&Clip::id);
    require(c!=candidate.clips.end()&&c->midi,"Select a MIDI clip");
    auto& m=*c->midi;
    if(m.source_timing_preserved&&m.source_bpm==bpm)return;
    const Timeline projectTime(candidate.time,candidate.sample_rate);
    const auto anchor=projectTime.to_samples(m.start);
    const auto origin=m.start-m.source_offset;
    TimeMap constant;constant.tempos={{0,bpm}};
    const Timeline source(constant,candidate.sample_rate);
    const double ratio=m.source_timing_preserved?m.source_bpm/bpm:1.0;
    const auto elapsed=[&](Tick t)->double{
        if(!m.source_timing_preserved)return static_cast<double>(source.to_samples(t));
        const auto global=origin+t;
        require(global<=max_tick,"MIDI source exceeds timeline");
        return global<0?double(global)*60.0*candidate.sample_rate/(candidate.time.tempos.front().bpm*ppq):double(projectTime.to_samples(global));
    };
    const auto base=elapsed(m.source_offset);
    const auto mapped=[&](Tick t)->Tick{
        const auto sample=double(anchor)+(elapsed(t)-base)*ratio;
        require(std::isfinite(sample)&&sample<=max_sample,"MIDI source exceeds timeline");
        if(sample<0)return static_cast<Tick>(std::llround(sample*candidate.time.tempos.front().bpm*ppq/(60.0*candidate.sample_rate)));
        return projectTime.to_ticks(static_cast<Sample>(std::llround(sample)));
    };
    const auto zero=mapped(0);
    remap_midi_source(m,[&](Tick t){return mapped(t)-zero;});
    m.source_bpm=bpm;m.source_timing_preserved=true;
    struct SourceTempoCommand final:ICommand{
        Id id;MidiClip value;
        std::string_view name()const override{return "Set MIDI Source Tempo";}
        void apply(Project& p)const override{auto c=std::ranges::find(p.clips,id,&Clip::id);
            require(c!=p.clips.end()&&c->midi,"MIDI clip changed");c->midi=value;}
    } command;
    command.id=id;command.value=std::move(m);edit_clip_command(command);
}
void Application::commit_midi_project(Project candidate,std::string operation){
    require_not_playing();require_not_recording();candidate.validate();
    const auto current=services_.projects->state().project;
    class Import final:public ICommand {Project p_;std::string operation_;public:Import(Project p,std::string name):p_(std::move(p)),operation_(std::move(name)){}std::string_view name()const override{return operation_;}void apply(Project& p)const override{p=p_;}};
    audio::validate_voice_capacity(candidate.clips);
    std::vector<Id> tracks;for(const auto& t:candidate.tracks)if(t.kind!=TrackKind::midi)tracks.push_back(t.id);
    require(tracks.size()<=audio::max_mixer_tracks,"Too many mixer tracks");validate_project_midi(candidate,smart_voicing_route());
    if(device_){
        // Bootstrap a document opened without processors, then retain every existing chain.
        if(!insert_runtime_.contains(std::string{}))rebuild_audio();
        const auto c=*device_config_;device_->stop();engine_->quiesce();const auto position=engine_->state();std::vector<std::string> added;
        try {
            capture_insert_state(candidate,{},true);
            for(const auto& t:candidate.tracks)if(t.kind==TrackKind::instrument&&!insert_runtime_.contains(t.id.value)){insert_runtime_.emplace(t.id.value,InsertRuntime{});added.push_back(t.id.value);}
            for(const auto& t:current->tracks)if(t.kind==TrackKind::instrument){const auto& runtime=insert_runtime_.at(t.id.value);if(runtime.graph)runtime.graph->panic();}
            preparing_project_=&candidate;audio::RenderGraph graph;
            if(audio_name_=="Offline clock (no sound)"){prepare_mixer(graph);prepare_midi_clips(graph);prepare_inserts(graph,c,true);}else graph=render(c,true);
            engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);preparing_project_=nullptr;
            device_->start();
        }catch(...){const auto error=std::current_exception();preparing_project_=nullptr;device_->stop();for(const auto& key:added)insert_runtime_.erase(key);try{rebuild_audio(true);}catch(...){disconnect();}std::rethrow_exception(error);}
    }
    services_.projects->execute(Import{std::move(candidate),std::move(operation)});unsaved_=true;sync_arm();publish_midi_routes();
}
namespace {
void project_mixer(const Project* project,audio::RenderGraph& result,std::vector<Id>& mixer_tracks,const std::shared_ptr<audio::ExternalMidiQueue>& external_midi) {
    mixer_tracks.clear();
    for (const auto& t : project->tracks) if (t.kind != TrackKind::midi) {
        require(mixer_tracks.size() < audio::max_mixer_tracks,"mixer supports up to 128 audio tracks and buses");
        mixer_tracks.push_back(t.id); result.mixer.push_back(t.mix); result.input_monitoring.push_back(t.input_monitor); result.buses.push_back(t.kind == TrackKind::bus);result.live_midi.push_back(t.kind==TrackKind::instrument&&!project->freeze_for(t.id));result.midi_monitor.push_back(t.midi_monitor&&!project->freeze_for(t.id));
        result.external_midi_tracks.push_back(!t.midi_output.empty());result.external_midi_channels.push_back(t.midi_output_channel);if(!t.midi_output.empty())result.external_midi=external_midi;
    }
    for (const auto& t : project->tracks) if (t.kind != TrackKind::midi) {
        const auto destination = t.output ? std::find(mixer_tracks.begin(),mixer_tracks.end(),*t.output) : mixer_tracks.end();
        require(!t.output || destination != mixer_tracks.end(),"missing output bus");
        result.sends.emplace_back();
        for (const auto& send : t.sends) {
            const auto bus = std::find(mixer_tracks.begin(),mixer_tracks.end(),send.bus);
            require(bus != mixer_tracks.end(),"missing send bus");
            result.sends.back().push_back({static_cast<std::size_t>(bus-mixer_tracks.begin()),send.bypass?0.f:send.gain,send.pre_fader,send.bypass});
        }
        result.outputs.push_back(destination == mixer_tracks.end() ? audio::no_mixer_track : static_cast<std::size_t>(destination-mixer_tracks.begin()));
    }
    result.track_automation=audio::compile_track_automation(*project,mixer_tracks);
    result.master_gain = project->master_gain;
}
void project_midi(const Application& app,const Project* p,audio::RenderGraph& graph,const std::vector<Id>& mixer_tracks,
                  const audio::ClickSettings& click,bool arrangers=true){
    const Timeline time(p->time,p->sample_rate);graph.click_time=p->time;graph.click=click;const auto enabled=app.midi_enabled_project(*p);graph.midi_events=audio::compile_midi_events(enabled?*enabled:*p,mixer_tracks);graph.midi_notes=audio::compile_midi_clips(*p,mixer_tracks,app.prelisten_schedule(mixer_tracks),arrangers);
    if(arrangers){
        // Resolve VST3 keyswitches during graph preparation, never in the callback.
        for(std::size_t i=0;i<mixer_tracks.size();++i){
            const auto* bass=audio::bass_arranger(*p,mixer_tracks[i]);
            if(!bass||!bass->bass_root_chromatic)continue;
            const auto track=std::ranges::find(p->tracks,mixer_tracks[i],&Track::id);
            const auto keys=i<graph.inserts.size()&&graph.inserts[i]&&track!=p->tracks.end()&&!track->inserts.empty()
                ?graph.inserts[i]->articulation_keys(track->inserts.front().id)
                :app.instrument_articulation_keys(mixer_tracks[i]);
            for(auto& note:graph.midi_notes[i])
                if(note.role!=audio::NoteRole::music||keys[note.channel][note.pitch])note.smart_arranger_enabled=false;
        }
        audio::apply_project_arrangers(*p,mixer_tracks,graph.midi_notes,graph.midi_events,app.prelisten_schedule(mixer_tracks));
    }
    for(const auto& tempo:p->time.tempos)graph.tempos.push_back({time.to_samples(tempo.tick),tempo.bpm,static_cast<double>(tempo.tick)/ppq});
}
}
void Application::prepare_mixer(audio::RenderGraph& result) {
    const auto project=preparing_project_?preparing_project_:services_.projects->state().project.get();
    project_mixer(project,result,mixer_tracks_,external_midi_);
    applied_mix_revision_=services_.projects->state().revision;
}
void Application::prepare_midi_clips(audio::RenderGraph& result) {
    const auto project=preparing_project_?preparing_project_:services_.projects->state().project.get();
    project_midi(*this,project,result,mixer_tracks_,click_settings_,workspace_!=Workspace::live&&!performance_plan_);
    // Targets of a recording Main listen to the keyboard. Existing clips stay
    // in the project and return to the schedule when the take ends.
    for(const auto& instance:project->smart_arrangers){
        if(instance.input!=SmartArrangerInput::track||!instance.lead||
           std::ranges::none_of(midi_captures_,[&](const auto& capture){return capture.track==*instance.lead&&!capture.recorder->controller_write();}))continue;
        for(const auto& part:audio::arranger_destinations(*project,mixer_tracks_,instance))
            for(const auto destination:part){
                result.midi_notes[destination].clear();
                result.midi_events[destination].clear();
            }
    }
    if(project->smart_arrangers.empty())
        if(const auto* route=smart_voicing_route())audio::append_smart_voicing(*project,mixer_tracks_,*route,result.midi_notes);
}

const audio::SmartVoicingRoute* Application::smart_voicing_route() const {
    return workspace_!=Workspace::live && !performance_plan_ && smart_voicing_preview_ &&
        smart_voicing_store_.lock()==services_.projects &&
        services_.projects->state().project->smart_arrangers.empty() ? &*smart_voicing_preview_ : nullptr;
}
bool Application::has_arranged_clip_playback(const Project& project) const {
    return workspace_!=Workspace::live && !performance_plan_ &&
        (smart_voicing_route() || std::ranges::any_of(project.clips,[](const Clip& clip){
            return clip.midi&&clip.midi->riff_adapt_enabled&&!clip.muted;}) ||
        std::ranges::any_of(project.smart_arrangers,[](const SmartArranger& arranger){
            return arranger.enabled && arranger.lead && arranger.input==SmartArrangerInput::track;
        }));
}

void Application::set_smart_voicing_preview(std::optional<audio::SmartVoicingRoute> route) {
    if(!route&&!smart_voicing_preview_)return;
    require(workspace_!=Workspace::live&&!performance_plan_,"Smart Voicing preview is Studio-only");
    require_not_playing();require_not_recording();
    poll_clip_updates();
    require(clip_updates_.empty(),"Wait for the pending clip edit before changing Smart Voicing");
    const auto project=services_.projects->state().project;
    if(route){
        Id source_track=route->source;
        if(!route->whole_track){
            const auto source=std::find_if(project->clips.begin(),project->clips.end(),
                                          [&](const Clip& clip){return clip.id==route->source;});
            require(source!=project->clips.end()&&source->midi,"Select a MIDI clip for Smart Voicing");
            source_track=source->track;
        }
        require(std::any_of(project->tracks.begin(),project->tracks.end(),[&](const Track& track){
            return track.id==source_track&&track.kind==TrackKind::instrument;
        }),"Select an instrument lead track for Smart Voicing");
        require(!project->freeze_for(source_track),"Unfreeze the Smart Voicing source track");
        bool assigned=false;
        for(const auto& id:route->harmony_tracks)if(id){
            assigned=true;
            const auto track=std::find_if(project->tracks.begin(),project->tracks.end(),
                                          [&](const Track& t){return t.id==*id;});
            require(track!=project->tracks.end()&&track->kind==TrackKind::instrument&&!project->freeze_for(*id),
                    "Choose an unfrozen instrument track for each harmony voice");
        }
        require(assigned,"Choose at least one Smart Voicing destination");
    }
    if(device_){
        const auto enabled=midi_enabled_project(*project);auto plan=engine_->prepare_timing(enabled?*enabled:*project,mixer_tracks_,false,route?&*route:nullptr,prelisten_schedule(mixer_tracks_));
        bool swapped=false;
        try {
            device_->stop();engine_->quiesce();
            engine_->swap_timing(plan,true);swapped=true;
            device_->start();
        } catch(...) {
            const auto failure=std::current_exception();
            try{device_->stop();engine_->quiesce();if(swapped)engine_->swap_timing(plan,true);device_->start();}
            catch(...){disconnect();throw std::runtime_error("Smart Voicing preview could not restore audio");}
            std::rethrow_exception(failure);
        }
    }else if(route){
        std::vector<Id> tracks;
        for(const auto& track:project->tracks)if(track.kind!=TrackKind::midi)tracks.push_back(track.id);
        auto notes=audio::compile_midi_clips(*project,tracks);
        audio::append_smart_voicing(*project,tracks,*route,notes);
    }
    smart_voicing_store_=services_.projects;
    smart_voicing_preview_=std::move(route);
}
audio::WavExportResult Application::export_wav(const std::filesystem::path& destination,Sample begin,Sample end,
                                               const audio::WavExportCallbacks& callbacks,OfflineRenderSpeed speed) {
    require_not_playing();
    require(workspace_!=Workspace::live&&!performance_plan_,"Audio export is Studio-only");
    require(begin>=0&&end>begin&&end<=max_sample,"Invalid export range");
    const auto rate=services_.projects->state().project->sample_rate;
    return audio::export_wav24(destination,rate,end-begin,[&](const auto& sink){
        return export_master(begin,end,sink,speed);
    },callbacks);
}
audio::Mp3ExportResult Application::export_mp3(const std::filesystem::path& destination,Sample begin,Sample end,
                                               const audio::WavExportCallbacks& callbacks,OfflineRenderSpeed speed) {
    require_not_playing();
    require(workspace_!=Workspace::live&&!performance_plan_,"Audio export is Studio-only");
    require(begin>=0&&end>begin&&end<=max_sample,"Invalid export range");
    const auto rate=services_.projects->state().project->sample_rate;
    return audio::export_mp3(destination,rate,end-begin,[&](const auto& sink){
        return export_master(begin,end,sink,speed);
    },callbacks);
}
audio::OfflineRenderResult Application::PreparedMasterExport::render(const audio::OfflineRenderCallbacks& callbacks){
    if(!stem_ids_.empty())throw std::logic_error("Use render_stems for a stem export plan");
    if(used_.exchange(true))throw std::logic_error("Export plan already rendered");
    // A copy retains all processors on the control owner while the temporary
    // engine and its workers are destroyed here.
    return audio::render_master_range(config_,graph_,begin_,end_,callbacks,speed_);
}
audio::OfflineRenderResult Application::PreparedMasterExport::render_stems(const audio::OfflineStemRenderCallbacks& callbacks){
    if(stem_ids_.empty())throw std::logic_error("Not a stem export plan");
    if(!callbacks.write_stem)throw std::invalid_argument("Invalid stem export sink");
    if(used_.exchange(true))throw std::logic_error("Export plan already rendered");
    return audio::render_stem_range(config_,graph_,begin_,end_,stem_indices_,{
        [&](std::size_t mixer_index,std::span<const float> data){
            const auto index=std::find(stem_indices_.begin(),stem_indices_.end(),mixer_index);
            if(index==stem_indices_.end())throw std::logic_error("Unexpected stem mixer index");
            callbacks.write_stem(static_cast<std::size_t>(index-stem_indices_.begin()),data);
        },callbacks.continue_render
    },speed_);
}
audio::StemWavExportResult Application::PreparedMasterExport::export_stem_wavs(
        const std::filesystem::path& destination,const audio::WavExportCallbacks& callbacks){
    if(stem_ids_.empty())throw std::logic_error("Not a stem export plan");
    return audio::export_stem_wavs24(destination,rate(),end()-begin(),stem_ids_.size(),
        [this](const auto& sink){return render_stems(sink);},callbacks);
}
void Application::finish_master_export(const std::shared_ptr<PreparedMasterExport>& plan){
    require_ai_owner();
    require(plan&&active_export_==plan,"Export plan is not active");
    // The caller has joined the offline worker. Release instrument reservations
    // and destroy the offline chains on this owner before restarting live DSP.
    plan->used_.store(true);
    plan->graph_=audio::RenderGraph{};
    active_export_.reset();
    const bool restart=std::exchange(export_restart_device_,false);
    resume_audio_after_render(restart);
}
void Application::resume_audio_after_render(bool restart){
    for(const auto& [key,runtime]:insert_runtime_)if(runtime.graph){
        const auto failed=runtime.graph->unrecovered_instrument();
        if(!failed.empty()){
            const auto detail=runtime.graph->unrecovered_instrument_detail();
            throw std::runtime_error(std::string(failed)+
                " could not return safely to real-time playback. "+
                (detail.empty()?"":detail+". ")+
                "Audio remains stopped. Reconnect audio, then select Real Time (1×).");
        }
    }
    if(restart)device_->start();
}
audio::OfflineRenderResult Application::export_master(Sample begin,Sample end,const audio::OfflineRenderCallbacks& callbacks,OfflineRenderSpeed speed) {
    require(static_cast<bool>(callbacks.write_stereo),"Invalid export sink");
    auto plan=prepare_master_export(begin,end,speed);
    audio::OfflineRenderResult rendered;
    try{rendered=plan->render(callbacks);}
    catch(...){const auto error=std::current_exception();finish_master_export(plan);std::rethrow_exception(error);}
    finish_master_export(plan);return rendered;
}
std::shared_ptr<Application::PreparedMasterExport> Application::prepare_master_export(Sample begin,Sample end,OfflineRenderSpeed speed) {
    return prepare_audio_export(begin,end,{},speed);
}
std::shared_ptr<Application::PreparedMasterExport> Application::prepare_stem_export(Sample begin,Sample end,std::span<const Id> tracks,OfflineRenderSpeed speed) {
    require(!tracks.empty(),"Select at least one stem track");
    return prepare_audio_export(begin,end,tracks,speed);
}
Application::PreparedClipRender::~PreparedClipRender(){
    if(!keep_file_&&!directory_.empty()){
        std::error_code ignored;
        std::filesystem::remove(file_,ignored);
        std::filesystem::remove(directory_,ignored);
    }
}
audio::WavExportResult Application::PreparedClipRender::render(const audio::WavExportCallbacks& callbacks){
    if(completed_||!offline_)throw std::logic_error("Render in Place plan is not available");
    const auto result=audio::export_native_float_wav(file_,offline_->rate(),
        selection_.end-selection_.begin,[job=offline_](const auto& sink){return job->render(sink);},
        callbacks,channels_);
    completed_=result.completed;
    return result;
}
Application::PreparedInstrumentFreeze::~PreparedInstrumentFreeze(){
    if(!keep_file_&&!directory_.empty()){
        std::error_code ignored;
        std::filesystem::remove(file_,ignored);
        std::filesystem::remove(directory_,ignored);
    }
}
audio::WavExportResult Application::PreparedInstrumentFreeze::render(const audio::WavExportCallbacks& callbacks){
    if(completed_||!offline_)throw std::logic_error("Freeze plan is not available");
    float final_peak{};
    const auto result=audio::export_native_float_wav(file_,offline_->rate(),length_,[&](const auto& sink){
        if(!check_tail_)return offline_->render(sink);
        Sample frames{};
        const Sample check_from=length_-static_cast<Sample>(offline_->rate()/4);
        auto output=sink;
        output.write_stereo=[&](std::span<const float> block){
            const auto count=static_cast<Sample>(block.size()/2);
            for(Sample n=std::max<Sample>(0,check_from-frames);n<count;++n){
                const auto i=static_cast<std::size_t>(2*n);
                final_peak=std::max({final_peak,std::abs(block[i]),std::abs(block[i+1])});
            }
            frames+=count;sink.write_stereo(block);
        };
        return offline_->render(output);
    },callbacks);
    completed_=result.completed;
    tail_not_silent_=completed_&&check_tail_&&final_peak>0.0001f;
    return result;
}
std::shared_ptr<Application::PreparedInstrumentFreeze> Application::prepare_instrument_freeze(const Id& id,FreezeMode mode,OfflineRenderSpeed speed){
    require_ai_owner();require_not_playing();
    require(workspace_!=Workspace::live&&!performance_plan_,"Instrument Freeze is Studio-only");
    require(!preparing_project_&&!pending_live_insert_switch_.transition&&!staged_insert_target_&&
            staged_insert_graphs_.empty()&&retained_insert_keys_.empty(),"Wait for pending graph changes before Freeze");
    poll_clip_updates();
    require(clip_updates_.empty(),"Wait for pending clip edits before Freeze");
    const auto phase=device_?device_->status().phase:audio::DevicePhase::closed;
    require(phase!=audio::DevicePhase::error,"Recover audio device before Freeze");
    const bool restart=phase==audio::DevicePhase::running;
    if(restart)device_->stop();
    try{
        if(device_)engine_->quiesce();
        require(!engine_->state().count_remaining,"End count-in before Freeze");
        auto plan=make_instrument_freeze_plan(id,mode,speed);
        export_restart_device_=restart;
        active_export_=plan->offline_;
        return plan;
    }catch(...){resume_audio_after_render(restart);throw;}
}
std::shared_ptr<Application::PreparedInstrumentFreeze> Application::make_instrument_freeze_plan(const Id& id,FreezeMode mode,OfflineRenderSpeed speed){
    require(workspace_!=Workspace::live&&!performance_plan_,"Instrument Freeze is Studio-only");
    require(!preparing_project_&&!pending_live_insert_switch_.transition&&!staged_insert_target_&&
            staged_insert_graphs_.empty()&&retained_insert_keys_.empty(),"Wait for pending graph changes before Freeze");
    poll_clip_updates();
    require(clip_updates_.empty(),"Wait for pending clip edits before Freeze");
    require(!track_armed(id),"Disarm the track before freezing it");
    const auto original=services_.projects->state().project;
    const auto at=std::find_if(original->tracks.begin(),original->tracks.end(),[&](const auto& t){return t.id==id;});
    require(at!=original->tracks.end()&&!original->freeze_for(id)&&
            (at->kind==TrackKind::instrument||at->kind==TrackKind::audio),"Choose an unfrozen audio or instrument track");
    require(!audio::arranger_replaces_track_midi(*original,*at),
            "Choose ordinary MIDI or bypass Smart Arranger before Freeze");
    const bool instrument=at->kind==TrackKind::instrument;
    // A group Freeze can mix tracks with and without insert chains: a track
    // without a chain is baked without inserts instead of failing the batch.
    if(mode==FreezeMode::with_inserts&&at->inserts.empty())mode=FreezeMode::instrument_only;
    require(!instrument||(!at->inserts.empty()&&at->inserts.front().kind==InsertKind::vst3&&!at->inserts.front().bypass),
            "Freeze requires an active VST3 instrument");
    require(mode==FreezeMode::instrument_only||(mode==FreezeMode::with_inserts&&!at->inserts.empty()),"Freeze with inserts requires an insert chain");
    require(!at->input_monitor,"Turn off input monitoring before Freeze");
    require(at->midi_output.empty(),"External MIDI output cannot be frozen");
    require(!device_config_||device_config_->outputs.size()>=2,"Freeze requires stereo audio output");
    const auto runtime=insert_runtime_.find(id.value);
    require(!instrument_errors_.contains(id.value)&&(runtime==insert_runtime_.end()||
            (!runtime->second.settings_failed&&!runtime->second.pending&&(!runtime->second.graph||!runtime->second.graph->failed()))),
            "Resolve pending or failed instrument state before Freeze");
    Project isolated;
    isolated.id=original->id;isolated.title=original->title;isolated.sample_rate=original->sample_rate;isolated.time=original->time;
    auto track=*at;track.folder.reset();track.mix={};track.automation.clear();track.automation_expanded=false;track.output.reset();track.sends.clear();track.hardware_outputs.clear();
    // With inserts the rendered take has to be exactly what the live pre-fader
    // chain produces; without inserts only the instrument is baked and the FX
    // stay live and editable.
    if(mode==FreezeMode::instrument_only)track.inserts.resize(instrument?1:0);
    for(const auto& r:reverb_runtime_)if(r.track==id&&std::any_of(track.inserts.begin(),track.inserts.end(),[&](const auto& fx){return !fx.bypass&&fx.id==r.slot;})){
        const auto status=r.loader->snapshot();
        require(!r.tone&&status->phase!=audio::ReverbLoadPhase::loading&&(!status->active||status->active_revision==r.observed),
                "Wait for IR selection to finish before Freeze");
    }
    track.midi_input.clear();isolated.tracks.push_back(std::move(track));
    const Timeline timeline(original->time,original->sample_rate);
    Sample begin=max_sample,end{};
    for(const auto& clip:original->clips)if(clip.track==id){
        require(clip.midi.has_value()==instrument,"Freeze does not support mixed MIDI and audio on this track");
        if(!instrument)require(std::none_of(original->ara_bindings.begin(),original->ara_bindings.end(),[&](const auto& b){return b.source==clip.source;}),
                              "Freeze does not support clips with ARA bindings");
        isolated.clips.push_back(clip);
        begin=std::min(begin,clip_start(clip,timeline));end=std::max(end,clip_end(clip,timeline));
    }
    require(begin<end&&end<=max_sample,"Freeze requires a non-empty clip range");
    if(!instrument)require(stretch_ready(true,&id),"Wait for current time / pitch preparation before Freeze");
    capture_insert_state(isolated,{},true);
        const auto& chain=isolated.tracks.front().inserts;
        constexpr std::uint32_t block=512;
        audio::RenderGraph graph;
        std::vector<Id> ids;
        project_mixer(&isolated,graph,ids,{});project_midi(*this,&isolated,graph,ids,{});
        graph.monitoring=false;graph.live_midi.assign(1,false);graph.midi_monitor.assign(1,false);
        graph.master_outputs={0,1};
        if(!instrument)graph.voices=prepare_clip_voices(isolated,ids,2,true);
        auto synth=prepare_offline_insert_chain(chain,id,isolated.sample_rate,block,instrument,speed,true);
        // Some instruments report zero or unknown while release envelopes still
        // ring out; a baked chain also adds the tails of its effects. Keep one
        // bounded release window and report residual signal without blocking Freeze.
        const auto rate=static_cast<Sample>(isolated.sample_rate);
        Sample reported{};
        bool unknown=false;
        for(const auto& node:chain)if(!node.bypass){
            if(const auto tail=synth->node_tail(node.id))reported+=static_cast<Sample>(*tail);
            else unknown=true;
        }
        const auto tail=synth?std::max(rate*(unknown?15:5),reported+rate/4):0;
        require(end<=max_sample-tail,"Instrument Freeze tail exceeds the timeline");end+=tail;
        require(static_cast<std::uint64_t>(end-begin)<=(0xffffffffULL-36)/8,"Instrument Freeze exceeds the WAV size limit");
        graph.inserts.push_back(std::move(synth));
        auto prepared=std::make_shared<PreparedInstrumentFreeze>();
        auto offline=std::make_shared<PreparedMasterExport>();
        offline->config_={isolated.sample_rate,0,2,block};offline->graph_=std::move(graph);
        offline->begin_=begin;offline->end_=end;offline->speed_=speed;
        prepared->offline_=offline;prepared->track_=id;prepared->inserts_=chain;prepared->mode_=mode;prepared->project_=original;
        prepared->graph_revision_=graphs_->state().revision;prepared->start_=begin;prepared->length_=end-begin;prepared->check_tail_=tail>0;
        const auto root=asset_root_.empty()?std::filesystem::temp_directory_path():asset_root_/"Media";
        std::filesystem::create_directories(root);
        auto folder=root/(".mrs-freeze-"+new_id().value);
        auto file=folder/"Instrument Freeze.wav";
        require(std::filesystem::create_directory(folder),"Cannot create a private Freeze directory");
        prepared->directory_=std::move(folder);prepared->file_=std::move(file);
        return prepared;
}
void Application::finish_instrument_freeze(const std::shared_ptr<PreparedInstrumentFreeze>& plan,bool publish){
    require_ai_owner();
    require(plan&&plan->offline_&&active_export_==plan->offline_,"Freeze plan is not active");
    // Finish on this owner after joining the worker, even on cancellation.
    // Clear the plan's render ownership even when real-time recovery fails.
    auto offline=std::move(plan->offline_);
    finish_master_export(offline);
    if(!publish)return;
    require(plan->completed_,"Freeze render was not completed");
    const auto current=services_.projects->state().project;
    require(current==plan->project_&&graphs_->state().revision==plan->graph_revision_,"Project changed during Freeze; render again");
    if(const auto live=insert_runtime_.find(plan->track_.value);live!=insert_runtime_.end()&&live->second.graph&&live->second.graph->consume_edits()){
        unsaved_=true;++plugin_edit_revision_;
        throw std::runtime_error("Instrument or insert editor changed during Freeze; render again");
    }
    const auto source=utf8(plan->file_);
    const auto data=asset(source);
    const bool temporary=asset_root_.empty();
    try{
        require(data->sample_rate==current->sample_rate&&data->channels==2&&data->frames()==plan->length_,"Freeze WAV has unexpected format or length");
        if(temporary)temporary_freezes_.reserve(temporary_freezes_.size()+1);
        FreezeInstrument command{Clip{new_id(),plan->track_,"Freeze",plan->start_,plan->length_,0,source},plan->inserts_,plan->mode_};
        auto candidate=*current;command.apply(candidate);candidate.validate();
        commit_freeze_change(candidate,&command);
        if(temporary)temporary_freezes_.push_back(plan);else plan->keep_file_=true;
    }catch(...){
        if(const auto at=assets_.find(source);at!=assets_.end()){*at->second.cancel=true;assets_.erase(at);}
        throw;
    }
}
Id Application::PreparedFreezeBatch::track(std::size_t index) const {
    require(index<plans_.size(),"Invalid Freeze track");
    return plans_[index]->track();
}
std::string_view Application::PreparedFreezeBatch::track_name(std::size_t index) const {
    require(index<plans_.size(),"Invalid Freeze track");
    const auto at=std::find_if(project_->tracks.begin(),project_->tracks.end(),[&](const auto& t){return t.id==plans_[index]->track();});
    return at!=project_->tracks.end()?std::string_view{at->name}:std::string_view{};
}
audio::WavExportResult Application::PreparedFreezeBatch::render(std::size_t index,const audio::WavExportCallbacks& callbacks) {
    require(index<plans_.size(),"Invalid Freeze track");
    return plans_[index]->render(callbacks);
}
bool Application::PreparedFreezeBatch::completed() const noexcept {
    return std::all_of(plans_.begin(),plans_.end(),[](const auto& plan){return plan->completed();});
}
bool Application::PreparedFreezeBatch::tail_not_silent() const noexcept {
    return std::any_of(plans_.begin(),plans_.end(),[](const auto& plan){return plan->tail_not_silent();});
}
std::shared_ptr<Application::PreparedFreezeBatch> Application::prepare_freeze_batch(const std::vector<Id>& tracks,FreezeMode mode,OfflineRenderSpeed speed){
    require_ai_owner();require_not_playing();
    require(workspace_!=Workspace::live&&!performance_plan_,"Instrument Freeze is Studio-only");
    require(!tracks.empty(),"Select at least one track to freeze");
    require(tracks.size()<=audio::max_mixer_tracks,"Too many tracks to freeze");
    require(!preparing_project_&&!pending_live_insert_switch_.transition&&!staged_insert_target_&&
            staged_insert_graphs_.empty()&&retained_insert_keys_.empty(),"Wait for pending graph changes before Freeze");
    poll_clip_updates();
    require(clip_updates_.empty(),"Wait for pending clip edits before Freeze");
    const auto phase=device_?device_->status().phase:audio::DevicePhase::closed;
    require(phase!=audio::DevicePhase::error,"Recover audio device before Freeze");
    const bool restart=phase==audio::DevicePhase::running;
    if(restart)device_->stop();
    try{
        if(device_)engine_->quiesce();
        require(!engine_->state().count_remaining,"End count-in before Freeze");
        auto batch=std::make_shared<PreparedFreezeBatch>();
        batch->project_=services_.projects->state().project;
        batch->graph_revision_=graphs_->state().revision;
        batch->plans_.reserve(tracks.size());
        std::set<std::string> seen;
        for(const auto& id:tracks){
            require(seen.insert(id.value).second,"Duplicate Freeze track");
            batch->plans_.push_back(make_instrument_freeze_plan(id,mode,speed));
        }
        export_restart_device_=restart;
        active_freeze_batch_=batch;
        return batch;
    }catch(...){resume_audio_after_render(restart);throw;}
}
void Application::finish_freeze_batch(const std::shared_ptr<PreparedFreezeBatch>& batch,bool publish){
    require_ai_owner();
    require(batch&&active_freeze_batch_==batch,"Freeze plan is not active");
    // Join the worker before destroying its processors, on this owner.
    for(auto& plan:batch->plans_)if(plan->offline_){
        plan->offline_->used_.store(true);
        plan->offline_->graph_=audio::RenderGraph{};
        plan->offline_.reset();
    }
    active_freeze_batch_.reset();
    const bool restart=std::exchange(export_restart_device_,false);
    resume_audio_after_render(restart);
    if(!publish)return;
    const auto current=services_.projects->state().project;
    require(current==batch->project_&&graphs_->state().revision==batch->graph_revision_,"Project changed during Freeze; render again");
    require(batch->completed(),"Freeze render was not completed");
    for(const auto& plan:batch->plans_){
        if(const auto live=insert_runtime_.find(plan->track_.value);live!=insert_runtime_.end()&&live->second.graph&&live->second.graph->consume_edits()){
            unsaved_=true;++plugin_edit_revision_;
            throw std::runtime_error("Instrument or insert editor changed during Freeze; render again");
        }
    }
    std::vector<FreezeInstrument> steps;
    std::vector<std::string> sources;
    const bool temporary=asset_root_.empty();
    try{
        for(const auto& plan:batch->plans_){
            const auto source=utf8(plan->file_);
            const auto data=asset(source);
            require(data->sample_rate==current->sample_rate&&data->channels==2&&data->frames()==plan->length_,"Freeze WAV has unexpected format or length");
            steps.emplace_back(Clip{new_id(),plan->track_,"Freeze",plan->start_,plan->length_,0,source},plan->inserts_,plan->mode_);
            sources.push_back(source);
        }
        if(temporary)temporary_freezes_.reserve(temporary_freezes_.size()+batch->plans_.size());
        commit_freeze_batch(steps);
        for(const auto& plan:batch->plans_){
            if(temporary)temporary_freezes_.push_back(plan);else plan->keep_file_=true;
        }
    }catch(...){
        for(const auto& source:sources)if(const auto at=assets_.find(source);at!=assets_.end()){*at->second.cancel=true;assets_.erase(at);}
        throw;
    }
}
void Application::commit_freeze_batch(std::span<const FreezeInstrument> steps){
    require_not_playing();poll_clip_updates();
    require(!steps.empty(),"Select at least one track to freeze");
    require(clip_updates_.empty()&&!preparing_project_&&!staged_insert_target_&&staged_insert_graphs_.empty()&&
            retained_insert_keys_.empty()&&!pending_live_insert_switch_.transition,"Wait for pending graph or clip changes");
    const auto before=services_.projects->state().project;
    const auto find_track=[&](const Project& p,const Id& id)->const Track&{
        const auto at=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;});
        require(at!=p.tracks.end(),"Missing Freeze track");
        return *at;
    };
    const auto track_index=[&](const Project& p,const Id& id)->std::size_t{
        const auto at=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;});
        require(at!=p.tracks.end(),"Missing Freeze track");
        return static_cast<std::size_t>(at-p.tracks.begin());
    };
    std::vector<Id> changed;
    for(const auto& step:steps){
        require(!before->freeze_for(step.track()),"Track is already frozen");
        require(std::none_of(changed.begin(),changed.end(),[&](const auto& id){return id==step.track();}),"Duplicate Freeze track");
        changed.push_back(step.track());
    }
    // Live plugin states become the Undo baseline even when the model was stale.
    auto baseline=*before;
    if(device_)for(const auto& id:changed){
        staged_insert_target_=id.value;
        capture_insert_state(baseline,{},true);
    }
    staged_insert_target_.reset();
    for(const auto& step:steps)if(auto captured=step.undo_baseline(*before))
        baseline.tracks[track_index(baseline,step.track())].inserts=find_track(*captured,step.track()).inserts;
    auto candidate=baseline;
    for(const auto& step:steps)step.apply(candidate);
    candidate.validate();
    const auto check_audio=[&](const Project& p){
        for(const auto& id:changed)if(const auto* freeze=p.freeze_for(id)){
            const auto clip=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==freeze->rendered_clip;});
            require(clip!=p.clips.end(),"Missing Freeze clip");
            const auto data=asset(clip->source);
            require(data->sample_rate==p.sample_rate&&data->channels==2&&data->frames()==freeze->length,"Invalid Freeze WAV");
        }
    };
    check_audio(candidate);
    class FreezeBatchEdit final:public ICommand {
        const Project& after_;const Project& before_;std::string_view name_;
    public:
        FreezeBatchEdit(const Project& after,const Project& before,std::string_view name):after_(after),before_(before),name_(name){}
        std::string_view name()const override{return name_;}
        void apply(Project& p)const override{p=after_;}
        std::optional<Project> undo_baseline(const Project& p)const override{return p==before_?std::nullopt:std::optional<Project>{before_};}
    };
    FreezeBatchEdit edit(candidate,baseline,"Freeze selected tracks");
    if(!device_){
        auto transaction=services_.projects->prepare_transaction(&edit);
        require(transaction!=nullptr,"Project store cannot stage Freeze");
        transaction->commit();transaction->finish();unsaved_=true;sync_arm();return;
    }
    const auto c=*device_config_;
    const auto phase=device_->status().phase;
    require(phase!=audio::DevicePhase::error,"Recover audio device before Freeze");
    const bool restart=phase==audio::DevicePhase::running;
    const bool silent=audio_name_=="Offline clock (no sound)";
    const bool bootstrapped=insert_runtime_.contains(std::string{})&&std::all_of(before->tracks.begin(),before->tracks.end(),
        [&](const auto& t){return t.kind==TrackKind::midi||insert_runtime_.contains(t.id.value);});
    std::vector<bool> retain(changed.size(),false);
    for(std::size_t i=0;i<changed.size();++i){
        const auto* freeze=candidate.freeze_for(changed[i]);
        retain[i]=bootstrapped&&find_track(*before,changed[i]).kind==TrackKind::audio&&freeze&&
            freeze->mode==FreezeMode::instrument_only&&find_track(*before,changed[i]).inserts==find_track(candidate,changed[i]).inserts;
    }
    const bool retain_graph=bootstrapped&&std::all_of(retain.begin(),retain.end(),[](bool value){return value;});
    const auto loader_replaced=[&](const ReverbRuntime& r){
        if(!bootstrapped)return true;
        if(!r.track)return false;
        for(std::size_t i=0;i<changed.size();++i)if(changed[i]==*r.track&&!retain[i])return true;
        return false;
    };
    auto saved_runtime=insert_runtime_;
    auto saved_errors=instrument_errors_;
    auto saved_loaders=reverb_runtime_;
    std::unique_ptr<IProjectTransaction> transaction;
    bool changed_graph=false;
    bool snapped_position=false;
    audio::RealtimeState position;
    if(restart)device_->stop();
    try{
        engine_->quiesce();
        position=engine_->state();snapped_position=true;
        require(!engine_->state().count_remaining,"End count-in before changing Freeze");
        changed_graph=true;
        if(bootstrapped){
            // Only chains whose model changed are rebuilt; other channels keep
            // their processors, state and IR loaders.
            for(std::size_t i=0;i<changed.size();++i)if(!retain[i]){
                const auto& effects=find_track(candidate,changed[i]).inserts;
                std::shared_ptr<processing::PreparedGraph> chain;
                if(!effects.empty()){
                    const bool instrument=find_track(candidate,changed[i]).kind==TrackKind::instrument&&!candidate.freeze_for(changed[i]);
                    chain=std::make_shared<processing::PreparedGraph>(
                        processing::GraphSnapshot{std::make_shared<const processing::GraphState>(processing::insert_graph(effects)),0,false,false},
                        processing::ProcessConfig{c.sample_rate,static_cast<std::uint32_t>(c.outputs.size()),c.buffer_frames,c.buffer_frames,instrument}
#ifdef MRS_HAS_VST3
                        ,processing::hosted_factory
#endif
                    );
                }
                staged_insert_graphs_[changed[i].value]=chain;
            }
        }else{
            insert_runtime_.clear();instrument_errors_.clear();
        }
        std::erase_if(reverb_runtime_,loader_replaced);
        transaction=services_.projects->prepare_transaction(&edit);
        require(transaction!=nullptr,"Project store cannot stage Freeze");
        preparing_project_=&candidate;
        audio::RenderGraph graph;
        if(silent){prepare_mixer(graph);prepare_inserts(graph,c,retain_graph);prepare_midi_clips(graph);graph.click=mapped_click(click_settings_,c.outputs);}
        else graph=render(c,retain_graph);
        for(const auto& id:changed)require(!instrument_errors_.contains(id.value),"Could not restore the VST3 instrument");
        preparing_project_=nullptr;
        staged_insert_target_.reset();staged_insert_graph_.reset();staged_insert_graphs_.clear();
        engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),
            static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);
        transaction->commit();
        if(restart)device_->start();
        transaction->finish();
        unsaved_=true;sync_arm();midi_route_revision_=~std::uint64_t{};
        for(auto& loader:saved_loaders)if(loader_replaced(loader))loader.loader->shutdown();
    }catch(...){
        const auto error=std::current_exception();
        preparing_project_=nullptr;staged_insert_target_.reset();staged_insert_graph_.reset();staged_insert_graphs_.clear();
        if(transaction)transaction->rollback();
        try{
            if(changed_graph){
                device_->stop();engine_->quiesce();
                for(auto& loader:saved_loaders)if(loader_replaced(loader))loader.loader->shutdown();
                insert_runtime_=std::move(saved_runtime);instrument_errors_=std::move(saved_errors);reverb_runtime_=std::move(saved_loaders);
                audio::RenderGraph graph;
                if(silent){prepare_mixer(graph);prepare_midi_clips(graph);graph.click=mapped_click(click_settings_,c.outputs);if(bootstrapped)prepare_inserts(graph,c,true);}
                else graph=render(c,bootstrapped);
                if(snapped_position)engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),
                    static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);
            }
            if(restart)device_->start();
        }catch(...){disconnect();throw std::runtime_error("Freeze change rolled back; audio could not restart");}
        std::rethrow_exception(error);
    }
}
void Application::unfreeze_instrument(const Id& id){
    require_ai_owner();require_not_playing();
    require(workspace_!=Workspace::live&&!performance_plan_,"Instrument Freeze is Studio-only");
    auto candidate=*services_.projects->state().project;
    UnfreezeInstrument command{id};command.apply(candidate);candidate.validate();
    commit_freeze_change(candidate,&command);
}
void Application::commit_freeze_change(const Project& requested,const ICommand* command,std::optional<bool> history){
    require_not_playing();poll_clip_updates();
    require(clip_updates_.empty()&&!preparing_project_&&!staged_insert_target_&&staged_insert_graphs_.empty()&&
            retained_insert_keys_.empty()&&!pending_live_insert_switch_.transition,"Wait for pending graph or clip changes");
    const auto before=services_.projects->state().project;
    const auto changed=std::find_if(before->tracks.begin(),before->tracks.end(),[&](const auto& t){
        return (before->freeze_for(t.id)!=nullptr)!=(requested.freeze_for(t.id)!=nullptr);
    });
    require(changed!=before->tracks.end(),"No instrument freeze change");
    const auto id=changed->id;
    const auto new_track=[&](const Project& p)->const Track&{
        const auto at=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;});
        require(at!=p.tracks.end(),"Missing Freeze track");return *at;
    };
    const auto check_audio=[&](const Project& p){
        audio::validate_voice_capacity(p.clips);
        if(const auto* freeze=p.freeze_for(id)){
            const auto clip=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==freeze->rendered_clip;});
            require(clip!=p.clips.end(),"Missing Freeze clip");
            const auto data=asset(clip->source);require(data->sample_rate==p.sample_rate&&data->channels==2&&data->frames()==freeze->length,"Invalid Freeze WAV");
        }
    };
    check_audio(requested);
    if(!device_){
        auto transaction=services_.projects->prepare_transaction(command,history);
        require(transaction!=nullptr,"Project store cannot stage Freeze");
        transaction->commit();transaction->finish();unsaved_=true;sync_arm();return;
    }
    const auto c=*device_config_;
    const auto phase=device_->status().phase;
    require(phase!=audio::DevicePhase::error,"Recover audio device before Freeze or Unfreeze");
    const bool restart=phase==audio::DevicePhase::running;
    const bool silent=audio_name_=="Offline clock (no sound)";
    const bool bootstrapped=insert_runtime_.contains(std::string{})&&std::all_of(before->tracks.begin(),before->tracks.end(),
        [&](const auto& t){return t.kind==TrackKind::midi||insert_runtime_.contains(t.id.value);});
    const auto* frozen=requested.freeze_for(id);
    if(!frozen)frozen=before->freeze_for(id);
    const bool retain_chain=bootstrapped&&changed->kind==TrackKind::audio&&frozen&&
        frozen->mode==FreezeMode::instrument_only&&changed->inserts==new_track(requested).inserts;
    const auto replace_loader=[&](const auto& r){return !retain_chain&&(!bootstrapped||r.track==id);};
    auto saved_runtime=insert_runtime_;
    auto saved_errors=instrument_errors_;
    auto saved_loaders=reverb_runtime_;
    std::unique_ptr<IProjectTransaction> transaction;
    bool changed_graph=false;
    bool snapped_position=false;
    audio::RealtimeState position;
    if(restart)device_->stop();
    try{
        engine_->quiesce();position=engine_->state();snapped_position=true;
        require(!engine_->state().count_remaining,"End count-in before changing Freeze");
        auto candidate=requested;
        auto baseline=*before;
        if(command){
            // Capture live inserts without recapturing unrelated channels. The
            // original snapshot supplies the exact pre-render synth for Undo.
            staged_insert_target_=id.value;
            capture_insert_state(baseline,{},true);
            staged_insert_target_.reset();
            if(auto captured=command->undo_baseline(*before)){
                const auto& authored=new_track(*captured);
                const auto at=std::find_if(baseline.tracks.begin(),baseline.tracks.end(),[&](const auto& t){return t.id==id;});
                // undo_baseline already merged the captured chain into this prefix.
                at->inserts=authored.inserts;
            }
            candidate=baseline;command->apply(candidate);candidate.validate();
        }
        class FreezeEdit final:public ICommand {
            const Project& after_;const Project& before_;std::string_view name_;
        public:
            FreezeEdit(const Project& after,const Project& before,std::string_view name):after_(after),before_(before),name_(name){}
            std::string_view name()const override{return name_;}
            void apply(Project& p)const override{p=after_;}
            std::optional<Project> undo_baseline(const Project& p)const override{return p==before_?std::nullopt:std::optional<Project>{before_};}
        };
        std::optional<FreezeEdit> edit;
        if(command)edit.emplace(candidate,baseline,command->name());
        transaction=services_.projects->prepare_transaction(edit?&*edit:nullptr,history);
        require(transaction!=nullptr,"Project store cannot stage Freeze");
        const auto& effects=new_track(candidate).inserts;
        const bool instrument=new_track(candidate).kind==TrackKind::instrument&&!candidate.freeze_for(id);
        std::shared_ptr<processing::PreparedGraph> chain;
        if(!retain_chain&&!effects.empty())chain=std::make_shared<processing::PreparedGraph>(
            processing::GraphSnapshot{std::make_shared<const processing::GraphState>(processing::insert_graph(effects)),0,false,false},
            processing::ProcessConfig{c.sample_rate,static_cast<std::uint32_t>(c.outputs.size()),c.buffer_frames,c.buffer_frames,instrument}
#ifdef MRS_HAS_VST3
            ,processing::hosted_factory
#endif
        );
        changed_graph=true;
        // Retain the old graph/IR loaders until the new graph and model commit.
        // Only the affected track is rebuilt if the runtime was already loaded.
        std::erase_if(reverb_runtime_,replace_loader);
        if(!bootstrapped){insert_runtime_.clear();instrument_errors_.clear();}
        if(bootstrapped&&!retain_chain){staged_insert_target_=id.value;staged_insert_graph_=chain;}
        preparing_project_=&candidate;
        audio::RenderGraph graph;
        if(silent){prepare_mixer(graph);prepare_inserts(graph,c,retain_chain);prepare_midi_clips(graph);graph.click=mapped_click(click_settings_,c.outputs);}
        else graph=render(c,retain_chain);
        require(!instrument_errors_.contains(id.value),"Could not restore the VST3 instrument");
        preparing_project_=nullptr;staged_insert_target_.reset();staged_insert_graph_.reset();
        const auto prepare=[&](audio::RenderGraph g){engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),
            static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(g),position);};
        prepare(std::move(graph));
        transaction->commit();
        if(restart)device_->start();
        transaction->finish();
        unsaved_=true;sync_arm();midi_route_revision_=~std::uint64_t{};
        for(auto& loader:saved_loaders)if(replace_loader(loader))loader.loader->shutdown();
    }catch(...){
        const auto error=std::current_exception();
        preparing_project_=nullptr;staged_insert_target_.reset();staged_insert_graph_.reset();staged_insert_graphs_.clear();
        if(transaction)transaction->rollback();
        try{
            if(changed_graph){
                device_->stop();engine_->quiesce();
                for(auto& loader:reverb_runtime_)if(replace_loader(loader))loader.loader->shutdown();
                insert_runtime_=std::move(saved_runtime);instrument_errors_=std::move(saved_errors);reverb_runtime_=std::move(saved_loaders);
                audio::RenderGraph graph;
                if(silent){prepare_mixer(graph);prepare_midi_clips(graph);graph.click=mapped_click(click_settings_,c.outputs);if(bootstrapped)prepare_inserts(graph,c,true);}
                else graph=render(c,bootstrapped);
                if(snapped_position)engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),
                    static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);
            }
            if(restart)device_->start();
        }catch(...){disconnect();throw std::runtime_error("Freeze change rolled back; audio could not restart");}
        std::rethrow_exception(error);
    }
}
std::shared_ptr<processing::PreparedGraph> Application::prepare_offline_insert_chain(
        const std::vector<NativeInsert>& effects,const Id& track,std::uint32_t rate,
        std::uint32_t block,bool instrument,OfflineRenderSpeed speed,bool freeze) {
    if(effects.empty())return {};
    std::shared_ptr<processing::PreparedGraph> source;
    if(instrument&&effects.front().kind==InsertKind::vst3) {
        source=live_instrument_graph(track);
        require(static_cast<bool>(source),"Load the VST3 instrument on an active audio device or Offline clock before rendering");
    }
    auto saved=std::make_shared<const processing::GraphState>(processing::insert_graph(effects));
    auto prepared=std::make_shared<processing::PreparedGraph>(processing::GraphSnapshot{saved,0,false,false},
        processing::ProcessConfig{rate,2,block,block,instrument,true,freeze&&instrument},
#ifdef MRS_HAS_VST3
        processing::hosted_factory,
#else
        processing::native_factory,
#endif
        false,std::move(source),speed);
    for(const auto& fx:effects)if(!fx.bypass&&(fx.kind==InsertKind::reverb||wav_core(fx.kind))&&!fx.reverb.first.digest.empty()){
        try{
            audio::restore_reverb_quiescent(*prepared,fx.id,fx.reverb,
                wav_core(fx.kind)?cab_root_:reverb_library_->snapshot()->root);
        }catch(const std::exception& error){
            throw std::runtime_error("Offline IR "+fx.reverb.name+": "+error.what());
        }
    }
    return prepared;
}
std::shared_ptr<Application::PreparedClipRender> Application::prepare_clip_render(std::span<const Id> ids,OfflineRenderSpeed speed){
    require_ai_owner();require_not_playing();require_not_recording();
    require(!export_active(),"Another render is already active");
    require(workspace_!=Workspace::live&&!performance_plan_,"Render in Place is Studio-only");
    require(!preparing_project_&&!pending_live_insert_switch_.transition&&!staged_insert_target_&&
            staged_insert_graphs_.empty()&&retained_insert_keys_.empty(),"Wait for pending graph changes before Render in Place");
    poll_clip_updates();
    const auto original=services_.projects->state().project;
    auto selection=plan_clip_render(*original,std::vector<Id>(ids.begin(),ids.end()));
    require(original->ara_bindings.empty(),"Render in Place is unavailable while this project contains ARA bindings; render/restore ARA Event FX first");
    const auto track=std::find_if(original->tracks.begin(),original->tracks.end(),[&](const auto& item){return item.id==selection.track;});
    require(track!=original->tracks.end()&&!track_armed(selection.track),"Disarm the track before Render in Place");
    require(!track->input_monitor,"Turn off input monitoring before Render in Place");
    std::uint32_t channels=1;
    for(const auto& clip:selection.clips){
        const auto source=asset(clip.source);
        require(source->channels==1||source->channels==2,"Render in Place supports mono and stereo clips");
        if(clip.stretch&&!stretch::neutral(clip.stretch->parameters)){
            const auto key=audio::stretch_cache_key(*source,clip,clip_stretch_backend(clip));
            const auto entry=stretch_cache_.find(key);
            require(!stretch_publication_failed_&&entry!=stretch_cache_.end()&&entry->second->source_current(),
                    "Wait for current Time / Pitch preparation before Render in Place");
        }
        const auto data=clip_audio(clip,source);
        require(static_cast<bool>(data),"Wait for current Time / Pitch preparation before Render in Place");
        require(data->channels==1||data->channels==2,"Render in Place supports mono and stereo clips");
        channels=std::max(channels,data->channels);
    }
    const auto phase=device_?device_->status().phase:audio::DevicePhase::closed;
    require(phase!=audio::DevicePhase::error,"Recover audio device before Render in Place");
    const bool restart=phase==audio::DevicePhase::running;
    if(restart)device_->stop();
    try{
        if(device_)engine_->quiesce();
        require(!engine_->state().count_remaining,"End count-in before Render in Place");
        Project isolated;
        isolated.id=original->id;isolated.title=original->title;isolated.sample_rate=original->sample_rate;
        isolated.time=original->time;isolated.master_gain=1.f;
        auto isolated_track=*track;
        isolated_track.folder.reset();isolated_track.mix={};isolated_track.automation.clear();isolated_track.automation_expanded=false;isolated_track.output.reset();
        isolated_track.sends.clear();isolated_track.hardware_outputs.clear();isolated_track.inserts.clear();
        isolated_track.midi_input.clear();isolated_track.midi_output.clear();isolated_track.input_monitor=false;
        isolated_track.midi_monitor=false;
        isolated.tracks.push_back(std::move(isolated_track));
        isolated.clips=selection.clips;
        audio::RenderGraph graph;std::vector<Id> mixer_ids;
        project_mixer(&isolated,graph,mixer_ids,{});
        project_midi(*this,&isolated,graph,mixer_ids,{});
        graph.monitoring=false;graph.live_midi.assign(mixer_ids.size(),false);
        graph.midi_monitor.assign(mixer_ids.size(),false);graph.input_monitoring.assign(mixer_ids.size(),false);
        // Render into a neutral stereo pair, independent of the project's Master output mapping.
        graph.master_outputs={0,1};graph.master_gain=1.f;
        graph.voices=prepare_clip_voices(isolated,mixer_ids,2,true);
        constexpr std::uint32_t block=512;
        graph.inserts.push_back(prepare_offline_insert_chain(isolated.tracks.front().inserts,
            selection.track,isolated.sample_rate,block,false,speed));
        auto offline=std::make_shared<PreparedMasterExport>();
        offline->config_={isolated.sample_rate,0,2,block};offline->graph_=std::move(graph);
        offline->begin_=selection.begin;offline->end_=selection.end;offline->speed_=speed;
        auto plan=std::make_shared<PreparedClipRender>();
        plan->offline_=offline;plan->selection_=std::move(selection);plan->project_=original;
        plan->rendered_=new_id();plan->channels_=channels;
        const auto root=asset_root_.empty()?std::filesystem::temp_directory_path():asset_root_/"Media";
        std::filesystem::create_directories(root);
        auto folder=root/(".mrs-render-"+new_id().value);
        require(std::filesystem::create_directory(folder),"Cannot create private Render in Place directory");
        plan->directory_=std::move(folder);plan->file_=plan->directory_/"Rendered Audio.wav";
        export_restart_device_=restart;active_export_=std::move(offline);
        return plan;
    }catch(...){
        const auto original_error=std::current_exception();
        resume_audio_after_render(restart);
        std::rethrow_exception(original_error);
    }
}
void Application::finish_clip_render(const std::shared_ptr<PreparedClipRender>& plan,bool publish){
    require_ai_owner();
    require(plan&&plan->offline_&&active_export_==plan->offline_,"Render in Place plan is not active");
    auto offline=std::move(plan->offline_);
    finish_master_export(offline);
    if(!publish)return;
    require(plan->completed_,"Render in Place was not completed");
    const auto current=services_.projects->state().project;
    require(current==plan->project_,"Project changed during Render in Place; render again");
    const auto source=utf8(plan->file_);
    try{
        for(const auto& clip:plan->selection_.clips){
            const auto original=asset(clip.source);original->validate();
            if(clip.stretch&&!stretch::neutral(clip.stretch->parameters)){
                const auto key=audio::stretch_cache_key(*original,clip,clip_stretch_backend(clip));
                const auto entry=stretch_cache_.find(key);
                require(!stretch_publication_failed_&&entry!=stretch_cache_.end()&&entry->second->source_current(),
                        "Source WAV or Time / Pitch cache changed during Render in Place");
            }
        }
        const auto data=asset(source);
        require(data->sample_rate==current->sample_rate&&data->channels==plan->channels_&&
                data->frames()==plan->selection_.end-plan->selection_.begin,
                "Render in Place WAV has unexpected format or length");
        const bool temporary=asset_root_.empty();
        if(temporary)temporary_clip_renders_.reserve(temporary_clip_renders_.size()+1);
        edit_clip_command(CommitClipRender{plan->selection_,plan->rendered_,source});
        const auto updated=services_.projects->state().project;
        require(std::any_of(updated->clips.begin(),updated->clips.end(),[&](const auto& clip){return clip.id==plan->rendered_;}),
                "Render in Place command did not publish its clip");
        if(temporary)temporary_clip_renders_.push_back(plan);else plan->keep_file_=true;
        plan->project_.reset();plan->selection_.clips.clear();
    }catch(...){
        const auto updated=services_.projects->state().project;
        const bool referenced=std::any_of(updated->clips.begin(),updated->clips.end(),[&](const auto& clip){return !clip.midi&&clip.source==source;});
        if(referenced){
            if(asset_root_.empty()){
                if(temporary_clip_renders_.capacity()>temporary_clip_renders_.size())temporary_clip_renders_.push_back(plan);
                else plan->keep_file_=true;
            }else plan->keep_file_=true;
        }else if(const auto at=assets_.find(source);at!=assets_.end()){*at->second.cancel=true;assets_.erase(at);}
        throw;
    }
}
std::shared_ptr<Application::PreparedMasterExport> Application::prepare_audio_export(Sample begin,Sample end,
        std::span<const Id> stem_tracks,OfflineRenderSpeed speed) {
    require_ai_owner();
    require_not_playing();
    require(workspace_!=Workspace::live&&!performance_plan_,"Audio export is Studio-only");
    require(begin>=0&&end>begin&&end<=max_sample,"Invalid export range");
    require(!preparing_project_&&!pending_live_insert_switch_.transition&&!staged_insert_target_&&staged_insert_graphs_.empty()&&retained_insert_keys_.empty(),"Wait for pending graph changes before export");
    await_pitch_export();
    // Keep the existing source-identity and native Time / Pitch gate.
    require(stretch_ready(true),"Wait for current time / pitch preparation before export");
    std::vector<std::size_t> stem_indices;
    if(!stem_tracks.empty()) {
        require(stem_tracks.size()<=audio::max_mixer_tracks,"Too many selected stems");
        const auto project=services_.projects->state().project;
        std::vector<Id> mixer_ids;
        for(const auto& track:project->tracks)if(track.kind!=TrackKind::midi)mixer_ids.push_back(track.id);
        for(const auto& id:stem_tracks) {
            const auto track=std::find_if(project->tracks.begin(),project->tracks.end(),[&](const auto& t){return t.id==id;});
            require(track!=project->tracks.end()&&track->kind!=TrackKind::midi,"Missing or unsupported stem track");
            require(!track->output&&track->hardware_outputs.empty(),"Stem must be routed directly to Master");
            const auto index=static_cast<std::size_t>(std::find(mixer_ids.begin(),mixer_ids.end(),id)-mixer_ids.begin());
            require(index<audio::max_mixer_tracks&&std::find(stem_indices.begin(),stem_indices.end(),index)==stem_indices.end(),"Duplicate or invalid stem track");
            stem_indices.push_back(index);
        }
    }
    const auto phase=device_?device_->status().phase:audio::DevicePhase::closed;
    require(phase!=audio::DevicePhase::error,"Recover audio device before export");
    const bool restart=phase==audio::DevicePhase::running;
    if(restart)device_->stop();
    // Keep the live graph and its device configuration in place.
    try {
        if(device_)engine_->quiesce();
        // The offline graph builds its clip voices and MIDI from the committed
        // model. The device may still have a clip update queued for its next callback.
        auto project=*services_.projects->state().project;
        require(engine_->state().playback!=PlaybackState::playing,"Stop playback before export");
        require(!engine_->state().count_remaining,"End count-in before export");
        // Retain original channel indices, routing and mute/solo state.
        // Prune only the private render snapshot, before plugin state capture,
        // WAV/ARA loading or offline processor instantiation.
        audio::RenderGraph routing;
        std::vector<Id> routing_ids;
        project_mixer(&project,routing,routing_ids,{});
        const auto needed=stem_tracks.empty()?std::vector<bool>(routing_ids.size(),true):
            audio::stem_render_dependencies(routing,stem_indices);
        const auto keep=[&](const std::string& key){
            if(stem_tracks.empty())return true;
            const auto at=std::find_if(routing_ids.begin(),routing_ids.end(),[&](const auto& id){return id.value==key;});
            return at!=routing_ids.end()&&needed[static_cast<std::size_t>(at-routing_ids.begin())];
        };
        if(!stem_tracks.empty()){
            project.master_inserts.clear();
            for(auto& t:project.tracks)if(!keep(t.id.value)){t.inserts.clear();t.midi_output.clear();}
            std::vector<Id> melody_sources;
            for(const auto& arranger:project.smart_arrangers){
                if(arranger.input!=SmartArrangerInput::track)continue;
                const auto destinations=audio::arranger_destinations(project,routing_ids,arranger);
                if(std::ranges::any_of(destinations,[&](const auto& part){
                    return std::ranges::any_of(part,[&](std::size_t track){return needed[track];});
                }))melody_sources.push_back(*arranger.lead);
            }
            std::erase_if(project.clips,[&](const auto& clip){
                return !keep(clip.track.value) &&
                    !(clip.midi&&std::ranges::find(melody_sources,clip.track)!=melody_sources.end());
            });
            std::erase_if(project.ara_bindings,[&](const auto& binding){
                return std::none_of(project.clips.begin(),project.clips.end(),[&](const auto& clip){return !clip.midi&&clip.source==binding.source;});
            });
        }
        for(const auto& t:project.tracks)require(t.midi_output.empty(),"External MIDI cannot be rendered offline");
        // Reuse the existing stopped-state capture contract, writing only into
        // a private project copy. Fail rather than omit an unavailable plugin.
        for(const auto& [key,runtime]:insert_runtime_){
            if(!keep(key))continue;
            require(!runtime.settings_failed&&!runtime.pending&&(!runtime.graph||!runtime.graph->failed()),"Resolve pending or failed plugin state before export");
        }
        require(std::none_of(instrument_errors_.begin(),instrument_errors_.end(),[&](const auto& error){return keep(error.first);}),"Resolve unavailable instruments before export");
        // Don't export an old persisted IR/preset while a newer selection is
        // loading or awaiting the normal control-thread model acknowledgement.
        for(const auto& runtime:reverb_runtime_){
            if(!keep(runtime.track?runtime.track->value:std::string{}))continue;
            const auto status=runtime.loader->snapshot();
            require(!runtime.tone&&status->phase!=audio::ReverbLoadPhase::loading&&
                (!status->active||status->active_revision==runtime.observed),
                "Wait for IR selection to finish before export");
        }
        capture_insert_state(project,{},true);
        auto graph_state=*graphs_->state().graph;
        if(stem_tracks.empty()&&prepared_&&prepared_->snapshot().graph==graphs_->state().graph)graph_state=prepared_->capture();
        audio::RenderGraph graph;
        std::vector<Id> tracks;
        project_mixer(&project,graph,tracks,{});
        project_midi(*this,&project,graph,tracks,{});
        graph.monitoring=false;
        graph.live_midi.assign(tracks.size(),false);
        graph.midi_monitor.assign(tracks.size(),false);
        graph.input_monitoring.assign(tracks.size(),false);
        graph.master_outputs={0,1};
        // Preserve Master bypass routing without requiring physical outputs.
        for(const auto& t:project.tracks)if(t.kind!=TrackKind::midi)
            graph.hardware_outputs.push_back(t.hardware_outputs.empty()?std::vector<std::size_t>{}:std::vector<std::size_t>{0,1});
        graph.voices=prepare_clip_voices(project,tracks,2,true);
#ifdef MRS_HAS_ARA
        if(!project.ara_bindings.empty()){
            if(ara_){
                for(const auto& binding:project.ara_bindings)if(!binding.bypass)
                    require(ara_->status(binding.source).starts_with("ready"),"Resolve pending or failed ARA source before export");
                const auto saved=ara_->save_bindings();
                for(auto& binding:project.ara_bindings){
                    const auto current=std::find_if(saved.begin(),saved.end(),[&](const auto& b){return b.persistent_id==binding.persistent_id&&b.source==binding.source;});
                    if(current!=saved.end()){const auto bypass=binding.bypass;binding=*current;binding.bypass=bypass;}
                }
            }
            ara::Arrangement offline_ara;
            offline_ara.restore_bindings(project.ara_bindings);
            offline_ara.synchronize(project,[this](const auto& source){return asset(source);});
            offline_ara.apply_offline(project,graph);
        }
#else
        require(std::none_of(project.ara_bindings.begin(),project.ara_bindings.end(),[](const auto& b){return !b.bypass;}),"This build cannot export active ARA processing");
#endif
        constexpr std::uint32_t block=512;
        for(const auto& t:project.tracks)if(t.kind!=TrackKind::midi){
            try{
                graph.inserts.push_back(prepare_offline_insert_chain(t.inserts,t.id,project.sample_rate,block,
                    t.kind==TrackKind::instrument&&!project.freeze_for(t.id),speed));
            }catch(const std::exception& error){throw std::runtime_error("Offline preparation: "+t.name+": "+error.what());}
        }
        if(stem_tracks.empty()) {
            graph.master_inserts=prepare_offline_insert_chain(project.master_inserts,{},project.sample_rate,block,false,speed);
            graph.processors=std::make_shared<processing::PreparedGraph>(
                processing::GraphSnapshot{std::make_shared<const processing::GraphState>(std::move(graph_state)),0,false,false},
                processing::ProcessConfig{project.sample_rate,2,block,block,false,true});
        }
        audio::RenderConfig config{project.sample_rate,0,2,block};
        // Independent serial offline policy: never inherit real-time workers.
        auto plan=std::make_shared<PreparedMasterExport>();
        plan->config_=config;plan->graph_=std::move(graph);plan->begin_=begin;plan->end_=end;plan->speed_=speed;
        plan->stem_ids_.assign(stem_tracks.begin(),stem_tracks.end());
        plan->stem_indices_=std::move(stem_indices);
        export_restart_device_=restart;active_export_=plan;return plan;
    }catch(...){
        const auto original=std::current_exception();
        resume_audio_after_render(restart);
        std::rethrow_exception(original);
    }
}
audio::RenderGraph Application::render(const audio::DeviceConfig& c,bool retain_inserts) {
    const auto project=preparing_project_?preparing_project_:services_.projects->state().project.get();
    require(c.sample_rate == project->sample_rate,"device/project rate mismatch; choose the project rate (resampling is a later stage)");
    require(!c.outputs.empty() && c.outputs.size() <= audio::max_channels && c.inputs.size() <= audio::max_channels,"invalid channel selection");
    validate_hardware(*project,c);
#ifdef MRS_HAS_ARA
    synchronize_ara(project);
#endif
    audio::RenderGraph result;
    result.performance=performance_plan_;result.performance_token=performance_token_;
    result.click=click_settings_;result.click_time=project->time;
    if(recording()&&!controller_pass_active())configure_count(result,*project,click_settings_,recording_visible_start_);
    for (const auto& capture : captures_) result.recordings.push_back(capture.recorder);
    for(const auto& capture:midi_captures_){const auto at=std::find(mixer_tracks_.begin(),mixer_tracks_.end(),capture.track);require(at!=mixer_tracks_.end(),"missing MIDI record track");result.midi_recordings.push_back({static_cast<std::size_t>(at-mixer_tracks_.begin()),capture.recorder});}
    result.monitoring = monitoring_;
    const auto config = processing::ProcessConfig{c.sample_rate,static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames};
    const auto graphState=graphs_->state();
    if(!prepared_||prepared_->snapshot().graph!=graphState.graph||prepared_->config()!=config)
        prepared_ = std::make_shared<processing::PreparedGraph>(graphState,config);
    result.processors = prepared_;
    prepare_mixer(result);
    // Resolve instrument keyswitches before compiling Bass pitches on first open.
    prepare_inserts(result,c,retain_inserts);
    prepare_midi_clips(result);
    const auto mapped = [&](const std::vector<int>& outputs) {
        std::vector<std::size_t> result;
        for (const auto channel : outputs) {
            const auto found = std::find(c.outputs.begin(),c.outputs.end(),channel);
            require(found != c.outputs.end(),"missing physical output in stream");
            result.push_back(static_cast<std::size_t>(found-c.outputs.begin()));
        }
        return result;
    };
    result.click = mapped_click(click_settings_, c.outputs);
    result.master_outputs = project->master_outputs.empty() ? std::vector<std::size_t>{0} : mapped(project->master_outputs);
    if (project->master_outputs.empty() && c.outputs.size()>1) result.master_outputs.push_back(1);
    for (const auto& track : project->tracks) if (track.kind != TrackKind::midi) result.hardware_outputs.push_back(mapped(track.hardware_outputs));
    std::set<std::string> missing_ara_sources,pending_stretch_clips;
    for (const auto& clip : project->clips) {
        if(clip.midi)continue;
        std::shared_ptr<const audio::AudioData> asset_data;
        try{asset_data=asset(clip.source);}catch(const std::exception& e){
            if(std::none_of(project->ara_bindings.begin(),project->ara_bindings.end(),[&](const auto& b){return b.source==clip.source;}))throw;
            missing_ara_sources.insert(clip.source);waveform_error_=e.what();continue;
        }
        require(asset_data->sample_rate == c.sample_rate,"WAV/project sample-rate mismatch");
        asset_data=clip_audio(clip,std::move(asset_data));
        if(!asset_data){pending_stretch_clips.insert(clip.id.value);continue;} // No wrong-speed PCM fallback.
        audio::Voice voice{asset_data,clip.start,clip_playback_offset(clip),clip.length,{}};voice.fade_in=clip.fade_in;voice.fade_out=clip.fade_out;voice.fade_curves=clip.fade_curves;voice.muted=clip.muted;
        const auto track = std::find(mixer_tracks_.begin(),mixer_tracks_.end(),clip.track);
        require(track != mixer_tracks_.end(),"audio clip requires an audio track");
        voice.mixer_track = static_cast<std::size_t>(track-mixer_tracks_.begin());
        const auto gain = clip.source == "mrs:demo-tone" ? 0.15f : 1.0f;
        if (asset_data->channels == 1) {
            // A mono track is centered in the selected main pair, without
            // spilling into extra click/cue outputs. Single-output remains unity.
            const auto outputs = std::min<std::size_t>(2,c.outputs.size());
            for (std::uint32_t output = 0; output < outputs; ++output) voice.routes.push_back({0,output,gain});
        } else for (std::uint32_t channel = 0; channel < asset_data->channels; ++channel)
            voice.routes.push_back({channel,channel % static_cast<std::uint32_t>(std::min<std::size_t>(2,c.outputs.size())),gain});
        result.voices.push_back(std::move(voice));
    }
#ifdef MRS_HAS_ARA
    if (ara_) {if(missing_ara_sources.empty()&&pending_stretch_clips.empty())ara_->apply(*project,result,true);else{auto available=*project;std::erase_if(available.clips,[&](const auto& clip){return !clip.midi&&(missing_ara_sources.contains(clip.source)||pending_stretch_clips.contains(clip.id.value));});ara_->apply(available,result,true);}}
#endif
    for (const auto& track : project->tracks) if (track.kind == TrackKind::audio) {
        // A connected physical selector alone is not a live DSP dependency.
        // Mixed ownership changes are rebuilt while stopped by Monitor/Arm.
        const bool livePlayback=workspace_==Workspace::live&&path_.empty()&&(preparing_project_||result.performance.has_value());
        // Enabled ASIO inputs do not make a muted Playback track a live-input
        // graph. Keep real Monitor/Arm routes and their handoff safety guards.
        if((livePlayback||(c.process_buffer_frames&&c.processing_workers>=2))&&!track.input_monitor&&!track_armed(track.id))continue;
        const auto inputs=track_inputs(track,default_inputs_);
        const auto found_track=std::find(mixer_tracks_.begin(),mixer_tracks_.end(),track.id);
        const auto index=static_cast<std::size_t>(found_track-mixer_tracks_.begin());
        for (std::size_t i=0; i<inputs.size(); ++i) {
            const auto input=std::find(c.inputs.begin(),c.inputs.end(),inputs[i]); if (input == c.inputs.end()) continue;
            const auto stream=static_cast<std::uint32_t>(input-c.inputs.begin());
            if (inputs.size() == 1) for (std::uint32_t out=0; out<std::min<std::size_t>(2,c.outputs.size()); ++out) result.monitor.push_back({stream,out,1,index});
            else result.monitor.push_back({stream,static_cast<std::uint32_t>(c.outputs.size() == 1 ? 0 : i),c.outputs.size() == 1 ? 0.5f : 1.0f,index});
        }
    }
    return result;
}
void Application::prepare_inserts(audio::RenderGraph& result,const audio::DeviceConfig& c,bool retain) {
    const auto project=preparing_project_?preparing_project_:services_.projects->state().project.get();
    // Recording and clip-only transitions retain instances: chains and device configuration are unchanged.
    if(retain){for(const auto& t:project->tracks)if(t.kind!=TrackKind::midi){const auto at=insert_runtime_.find(t.id.value);require(at!=insert_runtime_.end(),"missing retained insert runtime");result.inserts.push_back(at->second.graph);}const auto master=insert_runtime_.find(std::string{});require(master!=insert_runtime_.end(),"missing retained master runtime");result.master_inserts=master->second.graph;return;}
    std::vector<std::string> changed;
    if(staged_insert_target_||!staged_insert_graphs_.empty()){
        if(staged_insert_target_)staged_insert_graphs_[*staged_insert_target_]=staged_insert_graph_;
        // Unchanged channels retain their plugins, opaque state and IR loaders.
        for(auto at=reverb_runtime_.begin();at!=reverb_runtime_.end();){
            const auto key=at->track?at->track->value:std::string{};
            if(staged_insert_graphs_.contains(key)){at->loader->shutdown();at=reverb_runtime_.erase(at);}else ++at;
        }
        for(const auto& [key,graph]:staged_insert_graphs_){insert_runtime_[key]={graph,{}};instrument_errors_.erase(key);changed.push_back(key);}
        staged_insert_graphs_.clear();
    }else if(!retained_insert_keys_.empty()){
        for(auto it=reverb_runtime_.begin();it!=reverb_runtime_.end();){const auto key=it->track?it->track->value:std::string{};
            if(!retained_insert_keys_.contains(key)){it->loader->shutdown();it=reverb_runtime_.erase(it);}else ++it;}
        std::erase_if(insert_runtime_,[&](const auto& row){return !retained_insert_keys_.contains(row.first);});
        std::erase_if(instrument_errors_,[&](const auto& row){return !retained_insert_keys_.contains(row.first);});
    }else{stop_reverb_loaders();insert_runtime_.clear();instrument_errors_.clear();}
    ++insert_generation_;
    const auto chain=[&](const std::vector<NativeInsert>& effects,std::uint32_t block,bool instrument=false) -> std::shared_ptr<processing::PreparedGraph> {
        if (effects.empty()) return {};
        auto saved=std::make_shared<const processing::GraphState>(processing::insert_graph(effects));
        return std::make_shared<processing::PreparedGraph>(processing::GraphSnapshot{saved,0,false,false},processing::ProcessConfig{c.sample_rate,static_cast<std::uint32_t>(c.outputs.size()),block,c.buffer_frames,instrument}
#ifdef MRS_HAS_VST3
            ,processing::hosted_factory
#endif
        );
    };
    for (const auto& t : project->tracks) if (t.kind != TrackKind::midi) {
        if(!insert_runtime_.contains(t.id.value)){const bool instrument=t.kind==TrackKind::instrument&&!project->freeze_for(t.id);std::shared_ptr<processing::PreparedGraph> prepared;try{prepared=chain(t.inserts,c.buffer_frames,instrument);}catch(const std::exception& e){if(!instrument)throw;instrument_errors_[t.id.value]=e.what();}insert_runtime_[t.id.value]={prepared,{}};changed.push_back(t.id.value);}
        result.inserts.push_back(insert_runtime_.at(t.id.value).graph);
    }
    if(!insert_runtime_.contains(std::string{})){insert_runtime_[std::string{}]={chain(project->master_inserts,8192),{}};changed.push_back(std::string{});}
    result.master_inserts=insert_runtime_.at(std::string{}).graph;
    for(const auto& [key,r]:insert_runtime_)if(r.graph&&std::find(changed.begin(),changed.end(),key)!=changed.end()){const auto target=key.empty()?std::optional<Id>{}:std::optional<Id>{Id{key}};
        const auto block=key.empty()?8192:c.buffer_frames;const auto config=processing::ProcessConfig{c.sample_rate,static_cast<std::uint32_t>(c.outputs.size()),block,c.buffer_frames};
        for(const auto& fx:insert_chain(*project,target))if(fx.kind==InsertKind::reverb||wav_core(fx.kind)){auto loader=std::make_shared<audio::ReverbLoader>(r.graph,fx.id,config,fx.kind==InsertKind::reverb?reverb_library_:nullptr);
            if(!fx.reverb.first.digest.empty())loader->restore(fx.reverb,wav_core(fx.kind)?cab_root_:reverb_library_->snapshot()->root);
            reverb_runtime_.push_back({std::move(loader),target,fx.id,0,std::nullopt});}}
}
void Application::connect(std::unique_ptr<audio::IAudioDevice> device, audio::DeviceConfig c) {
    processing_recovery_attempt_.reset();
    processing_fault_report_active_=false;
    require_not_recording();
    require(static_cast<bool>(device),"missing audio backend");
    const auto defaults=c.inputs;
    auto infos = device->enumerate();
    const auto info = std::find_if(infos.begin(),infos.end(),[&](const auto& v) { return v.index == c.device; });
    require(info != infos.end(),"audio device no longer available");
    const bool offline=info->name == "Offline clock (no sound)";
    c.inputs=offline ? defaults : selected_inputs(*services_.projects->state().project,defaults);
    audio::validate_device_config(*info,c);
    if (!offline) validate_hardware(*services_.projects->state().project,c);
    require(c.sample_rate == services_.projects->state().project->sample_rate,"device/project rate mismatch; choose the project rate");
    // Capture live component/controller state before releasing the old instances.
    // In particular a buffer change must retain edits made inside native editors.
    if(device_){
        device_->stop();
        try {
            auto candidate=*services_.projects->state().project;
            capture_insert_state(candidate,{},true);
            struct Capture final:ICommand {
                Project saved;
                explicit Capture(Project p):saved(std::move(p)){}
                std::string_view name() const override{return "Capture plugin state before audio reconnect";}
                void apply(Project& p) const override{p=saved;}
            };
            services_.projects->execute(Capture{std::move(candidate)});
        }catch(...){device_->start();throw;}
    }
    auto position=engine_->state();
    if(position.playback==PlaybackState::playing)position.playback=PlaybackState::paused;
    // Existing callbacks must be stopped before preparing or releasing graphs.
    disconnect();
    const auto previous_defaults=default_inputs_; default_inputs_=defaults;
    try {
        audio::RenderGraph graph;
        if (offline) { prepare_mixer(graph); prepare_inserts(graph,c); prepare_midi_clips(graph); graph.click=mapped_click(click_settings_,c.outputs); }
        else graph = render(c);
        engine_->prepare({c.sample_rate,static_cast<std::uint32_t>(c.inputs.size()),static_cast<std::uint32_t>(c.outputs.size()),8192,c.buffer_frames,c.processing_workers},std::move(graph),position);
        device->open(c,engine_); device->start(); audio_name_ = info->name; device_ = std::move(device); device_config_ = c; device_info_ = *info; default_inputs_ = defaults; poll();
    } catch (...) {
        default_inputs_=previous_defaults; device->close(); prepared_.reset();
        engine_->prepare({services_.projects->state().project->sample_rate,0,2,8192},{});
        transport_->poll(); throw;
    }
}
void Application::disconnect() {
    require_not_recording();
    ++audio_device_generation_;
    clear_temporary_cc();midi_inputs_.reset();midi_route_revision_=~std::uint64_t{};instrument_errors_.clear();
    if (device_) { device_->close(); device_.reset(); }
    external_midi_->panic();if(midi_outputs_)midi_outputs_->routes({});
    stop_reverb_loaders();++insert_generation_;insert_runtime_.clear(); prepared_.reset(); device_config_.reset(); device_info_.reset(); audio_name_ = "Disconnected";
    pending_live_insert_switch_={};live_insert_switch_failed_=false;live_insert_switch_applied_=false;
    if (transport_) { engine_->prepare({engine_->config().sample_rate,0,2,8192},{}); transport_->poll(); }
    clip_updates_.clear();
    staged_playback_.reset();
}
void Application::poll() {
    if(export_active())return;
    poll_clip_updates();
    const auto processing=engine_->metrics();
    bool timedOut=false;
    bool pluginFailed=false;
    // A quarantined job still owns its plugin and buffers. Never ask that
    // plugin for editor/parameter/state data until every DSP job has returned.
    if(processing.processing_fault) {
        // The fault flag and diagnostic counter are separate atomics. The
        // counter may lag this read; it must never gate DSP ownership safety.
        if(!engine_->processing_workers_idle()) {transport_->poll();return;}
        // Stop/join every owner (including anticipation), then inspect edits.
        if(device_)device_->stop();
        engine_->quiesce();
        // The callback is joined. Re-read the counter after publication, not
        // the possibly earlier metrics snapshot. Keep evidence after prepare
        // resets the engine counters, even if recovery succeeds immediately.
        const auto stopped=engine_->metrics();
        timedOut=stopped.worker_timeouts>0;
        pluginFailed=plugin_failed();
        if(!processing_fault_report_active_) {
            processing_fault_report_={processing_fault_report_.sequence+1,stopped.worker_timeouts,pluginFailed};
            processing_fault_report_active_=true;
        }
    } else processing_fault_report_active_=false;
    poll_staged_playback();
    poll_live_insert_switch();
    poll_reverbs();
    if(midi_inputs_&&workspace_!=Workspace::live&&!performance_plan_){
        const auto generation=engine_->midi_generation();
        for(const auto& change:midi_inputs_->take_keyswitches()){
            if(change.generation!=generation)continue;
            const auto project=services_.projects->state().project;
            const auto current=std::ranges::find(project->smart_arrangers,change.instance,&SmartArranger::id);
            if(current==project->smart_arrangers.end()||!current->enabled)continue;
            auto next=*current;
            if(!audio::apply_arranger_keyswitch(next,change.pitch)||next==*current)continue;
            if(next.input==SmartArrangerInput::track)(void)set_smart_voicing_settings(next.id,next.settings);
            else services_.projects->execute(SetSmartArranger{std::move(next)});
        }
    }
    poll_controls();
    poll_temporary_cc();
    poll_automation_write();
    publish_midi_routes();
    publish_inserts();
    for(auto& [key,r]:insert_runtime_){(void)key;if(r.graph && r.graph->consume_edits()){unsaved_=true;++plugin_edit_revision_;}}
    // #446: a slow preset load can trip the same watchdog in Studio. Keep
    // the existing native Live scope, but do not require Studio to reconnect
    // a healthy driver after a completed worker timeout. A failed processor
    // is NOT healthy and must not be automatically re-used in Studio.
    const bool nativeLive=workspace_==Workspace::live&&path_.empty();
    const bool studio=workspace_!=Workspace::live&&!pluginFailed;
    if(timedOut&&(nativeLive||studio)&&!recording()&&device_&&device_config_) {
        const auto attempt=std::pair{services_.projects->state().project->id,plugin_edit_revision_};
        // At most one recovery for a given project/editor revision. A bad
        // processor cannot drive an automatic stop/rebuild/retry loop.
        if(processing_recovery_attempt_!=attempt) {
            processing_recovery_attempt_=attempt;
            rebuild_audio(true); // stopped + joined, same device/FX, no autoplay
            ++processing_recovery_count_;
        }
    }
    publish_mix();
    // Capture publication may race this control-thread poll. Read progress
    // BEFORE the transport snapshot: a new frame count must never be paired
    // with an older Stop/Pause snapshot from before the take's accepted Play.
    // Hidden pre-record capture deliberately runs while pre-count holds playback.
    const bool captured=recording_?recording_->status().frames>0:
        !midi_captures_.empty()&&midi_captures_.front().recorder->end()>midi_captures_.front().recorder->start();
    const auto recording_transport = engine_->state();
    if (recording() && (std::any_of(captures_.begin(),captures_.end(),[](const auto& capture) { return capture.recorder->status().fault != audio::RecordFault::none; }) ||
        (captured && recording_transport.playback != PlaybackState::playing && recording_transport.count_remaining == 0) || std::any_of(midi_captures_.begin(),midi_captures_.end(),[](const auto& c){return c.recorder->fault();}) ||
        device_status().phase != audio::DevicePhase::running)) {
        // Capture diagnostics on the control thread before stop_recording()
        // detaches the sinks and resets the audio engine counters.
        const auto end=engine_->metrics();
        const auto project=services_.projects->state().project;
        std::ostringstream report;
        report<<"recording_auto_stop"
            <<" mode="<<(processing.mixed_anticipation?"Mixed":processing.anticipation_active?"Ahead":"Direct")
            <<" sample="<<recording_transport.sample
            <<" transport="<<static_cast<int>(recording_transport.playback)
            <<" count_remaining="<<recording_transport.count_remaining
            <<" device_phase="<<static_cast<int>(device_status().phase)
            <<" processing_fault="<<(processing.processing_fault||end.processing_fault)
            <<" mixed_fault_reason="<<end.mixed_fault_reason
            <<" worker_timeouts="<<end.worker_timeouts
            <<" plugin_failed="<<pluginFailed
            <<" input_underflows="<<end.input_underflows
            <<" input_overflows="<<end.input_overflows
            <<" missing_inputs="<<end.missing_inputs
            <<" invalid_blocks="<<end.invalid_blocks
            <<" deadline_misses="<<end.deadline_misses
            <<" disk_underruns="<<end.disk_underruns
            <<" disk_errors="<<end.disk_errors
            <<" ahead_underruns="<<end.ahead_underruns
            <<" clips="<<project->clips.size()<<" frozen_tracks="<<project->instrument_freezes.size()
            <<" audio_captures="<<captures_.size()<<" midi_captures="<<midi_captures_.size();
        for(const auto& capture:captures_){
            const auto status=capture.recorder->status();
            report<<" [fault="<<record_fault_name(status.fault)<<" frames="<<status.frames
                <<" dropped="<<status.dropped_blocks<<" missing="<<status.missing_blocks
                <<" discontinuities="<<status.discontinuities<<"]";
        }
        recording_stop_report_=report.str();
        try { (void)stop_recording(); } catch (const std::exception& e) { recording_error_ = e.what(); }
        if(recording_error_.empty())recording_error_="Recording interrupted by transport or audio device; see diagnostics";
    }
    transport_->poll();
    for (auto& [key,value] : assets_) {
        (void)key;
        if (value.pending.valid() && value.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            try { value.peaks = value.pending.get(); } catch (const std::exception& e) { waveform_error_ = e.what(); }
    }
    poll_wav_import();
    poll_transcription();
    poll_stretch();
}
audio::DeviceStatus Application::device_status() { return device_ ? device_->status() : audio::DeviceStatus{}; }
bool Application::audio_running() { return device_status().phase == audio::DevicePhase::running; }
bool Application::play_library_preview(const std::filesystem::path& file,double fraction) {
    if(!device_config_||audio_name_=="Offline clock (no sound)"||
       !audio_running()||recording())return false;
    engine_->play_library_preview(file,fraction);
    return true;
}
void Application::stop_library_preview() noexcept {engine_->stop_library_preview();}
audio::AudioEngine::LibraryPreviewState Application::library_preview_state() const noexcept {
    return engine_->library_preview_state();
}
void Application::play(){
    finish_controls(true);
    if(!midi_write_arms_.empty()&&!recording()&&engine_->state().playback!=PlaybackState::playing){start_midi_controller_recording();return;}
    prepare_transport_play(false);
    if(engine_->state().playback!=PlaybackState::playing&&!automation_take_pending()){
        const auto p=services_.projects->state().project;
        for(auto& w:automation_writes_){
            const auto t=std::ranges::find(p->tracks,w.track,&Track::id);
            if(t==p->tracks.end()||std::ranges::find(t->automation,w.target,&TrackAutomationLane::target)==t->automation.end()){w.mode=AutomationMode::off;continue;}
            try{w.base=automation_manual_value(w.track,w.target);}catch(const std::invalid_argument&){w.mode=AutomationMode::off;continue;}
            if(const auto runtime=insert_runtime_.find(w.track.value);w.target.kind==TrackAutomationTarget::plugin&&runtime!=insert_runtime_.end()&&runtime->second.graph)
                w.plugin_touch=runtime->second.graph->editor_touch(w.target.instance,w.target.parameter);
        }
        std::erase_if(automation_writes_,[](const auto& w){return w.mode==AutomationMode::off;});
    }
    transport_->play();
}
void Application::prepare_transport_play(bool joint_riff_start) { require(!export_active(),"Audio export in progress");require(audio_running(),"connect audio or choose Offline clock first");if(!joint_riff_start)stop_riff_preview();
    if(!stretch_ready(true)){
        if(stretch_publication_failed_)throw std::runtime_error(stretch_status_.message);
        throw std::invalid_argument("Time / pitch is not ready. Wait for preparation, apply again after cancellation, or reopen a changed source.");
    }
#ifdef MRS_HAS_ARA
    if (ara_ && engine_->state().playback!=PlaybackState::playing && ara_->poll()) {unsaved_=true;refresh_ara(false);}
#endif
    if(workspace_!=Workspace::live&&!performance_plan_&&!recording()&&engine_->state().playback!=PlaybackState::playing&&
       std::ranges::any_of(services_.projects->state().project->smart_arrangers,[](const auto& value){
           return value.enabled&&value.lead&&value.input==SmartArrangerInput::track;
       }))engine_->reset_live_router(joint_riff_start);
}
void Application::set_click_settings(audio::ClickSettings settings){settings.validate();require_not_recording();if(settings==click_settings_)return;const auto mapped = mapped_click(settings, active_outputs());require(engine_->enqueue({audio::ControlKind::click,mapped.control_flags(),settings.level}),"transport control queue full");click_settings_=settings;}
void Application::pause() { require(!export_active(),"Audio export in progress");stop_riff_preview();std::exception_ptr failure;try{finish_automation_write();}catch(...){failure=std::current_exception();}if (recording()) (void)stop_recording(); else transport_->pause();if(failure)std::rethrow_exception(failure); }
void Application::stop() { require(!export_active(),"Audio export in progress");stop_riff_preview();std::exception_ptr failure;try{finish_automation_write();}catch(...){failure=std::current_exception();}if (recording()) (void)stop_recording(); transport_->stop();if(failure)std::rethrow_exception(failure); }
void Application::seek(Sample sample) { require_not_recording();stop_riff_preview();if(engine_->state().playback==PlaybackState::playing)finish_automation_write(true);transport_->seek(sample); }

void Application::set_track_armed(const Id& id, bool enabled) {
    require_not_playing();
    const auto p=services_.projects->state().project;
    const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});
    require(t!=p->tracks.end()&&(t->kind==TrackKind::audio||t->kind==TrackKind::instrument),"arm an audio or instrument track");
    const auto before=armed_tracks_;
    require(!enabled || track_armed(id) || armed_tracks_.size() < 32,"recording supports up to 32 armed tracks");
    if(enabled&&!track_armed(id))armed_tracks_.push_back(id);else if(!enabled)std::erase(armed_tracks_,id);
    try {
        if(device_config_&&audio_name_!="Offline clock (no sound)"){auto c=*device_config_;c.inputs=selected_inputs(*p);audio::validate_device_config(*device_info_,c);}
        sync_arm();
        // A monitored track already belongs to the live domain. Arm is a session
        // capture selector; no recorder is installed until Record starts.
        if(enabled){
            if(t->kind==TrackKind::instrument)set_midi_input(id,t->midi_input,t->midi_channel,true);
            else if(!t->input_monitor){
                services_.projects->execute(SetTrackMonitoring{id,true});
                rebuild_audio(true); // quiesce ahead/device ownership; keep every DSP instance/editor
            }
        } else if(t->kind==TrackKind::audio&&!t->input_monitor)rebuild_audio(true);
        publish_mix();midi_route_revision_=~std::uint64_t{};publish_midi_routes();
    } catch (...) {armed_tracks_=before;sync_arm();throw;}
}
void Application::arm_track(std::optional<Id> id) {
    require(!id||!services_.projects->state().project->freeze_for(*id),"Unfreeze the instrument before arming it");
    require_not_playing();const auto before=armed_tracks_;armed_tracks_.clear();
    try {if(id)set_track_armed(*id,true);else {sync_arm();rebuild_audio(true);midi_route_revision_=~std::uint64_t{};publish_midi_routes();}}
    catch (...) {armed_tracks_=before;sync_arm();throw;}
}
void Application::set_track_monitoring(const Id& id, bool enabled) {
    require(!services_.projects->state().project->freeze_for(id),"Unfreeze the instrument before changing monitoring");
    const SetTrackMonitoring command{id,enabled}; auto candidate=*services_.projects->state().project;
    command.apply(candidate); candidate.validate();
    const auto track=std::find_if(services_.projects->state().project->tracks.begin(),services_.projects->state().project->tracks.end(),[&](const auto& t){return t.id==id;});
    const bool liveRouteChange=workspace_==Workspace::live && path_.empty() &&
        track->kind==TrackKind::audio && track->input_monitor!=enabled;
    // Live Playback intentionally omits unmonitored device routes at graph
    // preparation. Enabling a monitor must rebuild that route off callback,
    // even when its physical input is already selected/open in ASIO.
    if (liveRouteChange) require_not_playing();
    if(!liveRouteChange&&device_config_&&device_config_->process_buffer_frames&&device_config_->processing_workers>=2&&
        audio_name_!="Offline clock (no sound)"&&!track_armed(id)&&track->input_monitor!=enabled){
        edit(command,{},true);return;
    }
    auto next=device_config_; if (next) next->inputs=selected_inputs(candidate);
    const bool rebind=enabled && next && audio_name_ != "Offline clock (no sound)" &&
        std::any_of(next->inputs.begin(),next->inputs.end(),[&](int input) {
            return std::find(device_config_->inputs.begin(),device_config_->inputs.end(),input) == device_config_->inputs.end();
        });
    if (rebind) require_not_playing();
    if (rebind) audio::validate_device_config(*device_info_,*next);
    services_.projects->execute(command);
    if (rebind || liveRouteChange) rebuild_audio(true); else publish_mix();
}
void Application::monitoring(bool enabled) {
    require(engine_->enqueue({audio::ControlKind::monitor,enabled ? 1 : 0}),"audio command queue full");
    monitoring_ = enabled;
}
audio::RecordStatus Application::recording_status() const {if(recording_)return recording_->status();if(!midi_captures_.empty()){audio::RecordStatus status;status.frames=static_cast<std::uint64_t>(midi_captures_.front().recorder->end()-midi_captures_.front().recorder->start());if(midi_captures_.front().recorder->fault())status.fault=audio::RecordFault::overflow;return status;}return last_recording_status_;}
std::vector<Clip> Application::midi_recording_preview() const {
    if(engine_->state().count_remaining)return {};
    const auto p=services_.projects->state().project;const Timeline time(p->time,p->sample_rate);std::vector<Clip> result;
    for(const auto& capture:midi_captures_){if(capture.recorder->controller_write())continue;Clip c;c.id=Id{"record-preview-"+capture.track.value};c.track=capture.track;c.name="Recording MIDI";c.smart_arranger_enabled=use_clip_arranger(*p,capture.track);c.midi=capture.recorder->preview(time);const auto visible=time.to_ticks(recording_visible_start_);c.midi->source_offset=visible-c.midi->start;c.midi->length=std::max(Tick{1},c.midi->length-c.midi->source_offset);c.midi->start=visible;
        if(std::ranges::any_of(c.midi->notes,[](const MidiNote& note){return note.riff_source.has_value();})){
            const auto* bass=audio::bass_arranger(*p,capture.track);
            c.midi->source_chords=audio::capture_riff_source_chords(*p,*c.midi,prelisten_ticks(capture.track),bass?bass->settings.key:std::nullopt);
        }
        result.push_back(std::move(c));}return result;
}
std::vector<AudioRecordingPreview> Application::audio_recording_preview() const {
    if(engine_->state().count_remaining)return {};
    std::vector<AudioRecordingPreview> result;result.reserve(captures_.size());
    for(const auto& capture:captures_){const auto frames=static_cast<Sample>(capture.recorder->status().frames);
        Clip clip;clip.id=Id{"audio-record-preview-"+capture.track.value+"-"+utf8(capture.recorder->destination().filename())};clip.track=capture.track;clip.name="Recording audio";
        clip.start=recording_visible_start_;clip.source_offset=clip.start-capture.recorder->start();clip.length=std::max(Sample{1},frames-clip.source_offset);
        result.push_back({std::move(clip),capture.recorder->preview()});}
    return result;
}
bool Application::controller_pass_active()const noexcept{
    return std::ranges::any_of(midi_captures_,[](const auto& c){return c.recorder->controller_write().has_value();});
}
void Application::start_midi_controller_recording(){
    require_not_recording();require(!automation_take_pending(),"Finish the track automation take first");
    stop_riff_preview();controller_pass_requested_=true;
    try{start_recording({});controller_pass_requested_=false;}catch(...){controller_pass_requested_=false;throw;}
}
void Application::start_project_recording(const std::filesystem::path& projects_folder) {
    require_not_recording();if(!midi_write_arms_.empty()){start_midi_controller_recording();return;}sync_arm();
    const auto p=services_.projects->state().project;
    const bool audio=std::any_of(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.kind==TrackKind::audio&&track_armed(t.id);});
    if(!audio){start_recording({});return;}
    require(audio_running()&&device_config_,"connect audio before recording");
    require(audio_name_!="Offline clock (no sound)","recording needs a hardware input; Offline clock cannot record");
    for(const auto& t:p->tracks)if(track_armed(t.id)){
        if(t.kind==TrackKind::instrument){require(!t.midi_input.empty(),"select a MIDI input for the armed instrument track");continue;}
        const auto inputs=track_inputs(t,default_inputs_);require(!inputs.empty(),"armed track has no selected input");
        for(const auto input:inputs)require(std::find(device_config_->inputs.begin(),device_config_->inputs.end(),input)!=device_config_->inputs.end(),"armed input is not active");
    }
    bool resume_on_failure=false;
    if(path_.empty()) {
        // Saving imported media requires quiescent callbacks. Keep sample position,
        // processors and device configuration; Record then resumes from this point.
        const bool playing=engine_->state().playback==PlaybackState::playing;
        resume_on_failure=playing;
        if(playing){device_->stop();auto position=engine_->state();position.playback=PlaybackState::paused;
            try{engine_->prepare({device_config_->sample_rate,static_cast<std::uint32_t>(device_config_->inputs.size()),static_cast<std::uint32_t>(device_config_->outputs.size()),8192,device_config_->buffer_frames,device_config_->processing_workers},render(*device_config_,true),position);device_->start();}
            catch(...){disconnect();throw;}}
        try {
            const auto name="Untitled-"+new_id().value;
            const auto file=projects_folder/name/(name+".mrsproject");
            require(!std::filesystem::exists(file.parent_path()),"automatic project directory already exists");
            save_project(file);
        } catch(...){if(playing)play();throw;}
    }
    try {
        ensure_project_folders(path_);
        start_recording(path_.parent_path()/"Media"/("Take-"+new_id().value+".wav"));
    } catch(...) {
        if(resume_on_failure&&audio_running())play();
        throw;
    }
}
void Application::start_recording(const std::filesystem::path& destination) {
    stop_library_preview(); // never audition into a live or recording session
    require_not_recording();
    require(stretch_ready(true),"Wait for time / pitch preparation before recording");
    sync_arm();const bool controller_pass=controller_pass_requested_;
    require(controller_pass?!midi_write_arms_.empty():!armed_tracks_.empty(),"Arm one or more audio/instrument tracks before recording");
    require(audio_running() && device_config_,"connect audio before recording");
    require(audio_name_ != "Offline clock (no sound)","recording needs a hardware input; Offline clock cannot record");
    const auto p=services_.projects->state().project;
    const bool live=workspace_==Workspace::live||performance_plan_.has_value();
    const auto head=engine_->state();
    std::size_t disk{}, bytes{};
    for (const auto& clip : p->clips) if(!clip.midi){
        const auto source=asset(clip.source);
        // Studio has already prepared time/pitch before Record. Count its
        // actual PCM backing, not just the original source.
        auto data=live?source:clip_audio(clip,source);
        if(!data)data=source;
        if(data->file){++disk;bytes+=8*8192*static_cast<std::size_t>(data->channels)*sizeof(float);}
    }
    struct Pending { Id track; std::vector<std::uint32_t> selectors; std::filesystem::path path; };
    std::vector<Pending> pending;std::vector<Id> midi_pending;
    if(controller_pass)for(const auto& arm:midi_write_arms_){
        const auto t=std::ranges::find(p->tracks,arm.track,&Track::id);
        const auto clip=std::ranges::find(p->clips,arm.clip,&Clip::id);
        require(t!=p->tracks.end()&&t->kind==TrackKind::instrument&&!p->freeze_for(t->id)&&t->midi_monitor&&!t->midi_input.empty()&&clip!=p->clips.end()&&clip->midi&&!clip->muted,"Controller Write needs an active MIDI input and monitored instrument clip");
        require(t->midi_channel<0||t->midi_channel==arm.key.channel||(automation_learn_&&automation_learn_->clip==arm.clip&&automation_learn_->midi==arm.key),"MIDI controller lane channel does not match the track input");
        midi_pending.push_back(arm.track);
    }
    for (std::size_t i=0; !controller_pass&&i<armed_tracks_.size(); ++i) {
        const auto& id=armed_tracks_[i]; const auto track=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t) { return t.id == id; });
        if(track->kind==TrackKind::instrument){require(!track->midi_input.empty(),"select a MIDI input for the armed instrument track");midi_pending.push_back(id);continue;}
        const auto inputs=track_inputs(*track,default_inputs_); require(!inputs.empty(),"armed track has no selected input");
        Pending take{id,{},destination};
        for (const auto input : inputs) { const auto found=std::find(device_config_->inputs.begin(),device_config_->inputs.end(),input); require(found != device_config_->inputs.end(),"armed input is not active"); take.selectors.push_back(static_cast<std::uint32_t>(found-device_config_->inputs.begin())); }
        if (std::count_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.kind==TrackKind::audio&&track_armed(t.id);})>1) take.path=destination.parent_path()/(destination.stem().wstring()+L"-"+std::to_wstring(i+1)+L".wav");
        require(!std::filesystem::exists(take.path),"recording destination exists; choose a new take name");
        bytes+=8*8192*inputs.size()*sizeof(float)*(!live&&head.loop?2:1); pending.push_back(std::move(take));
    }
    const auto audio_voices=pending.size()*(head.loop?2:1);
    audio::validate_voice_capacity(p->clips,pending.size(),head.loop?head.loop->start:head.sample,
                                   head.loop?head.loop->end:max_sample);
    require(assets_.size()+pending.size()<=128,"No retained audio source capacity for recording (128)");
    require(disk+audio_voices <= (live?std::size_t{32}:audio::max_disk_readers),
            live?"Recording would exceed 32 prepared disk readers":"Recording would exceed Studio prepared disk reader capacity");
    require(bytes <= 256*1024*1024,"Recording read-ahead exceeds 256 MiB");

    // ProjectStore validates retained source notes (including Freeze originals),
    // whereas the recorder's note limit is the capacity of ONE new take.
    // The existing track may legally contain more notes than a single take.
    struct MidiBudget {
        Id track;
        std::size_t notes{}, events{};
        std::vector<std::uint16_t> keys;
        std::optional<audio::MidiControllerWriteSpec> controller;
    };
    std::vector<MidiBudget> midi_budgets;
    if(!midi_pending.empty()){
        std::size_t project_notes{},project_events{};
        const auto count_midi=[&](const Clip& clip){
            if(clip.midi){project_notes+=clip.midi->notes.size();project_events+=clip.midi->events.size();}
        };
        for(const auto& clip:p->clips)count_midi(clip);
        for(const auto& freeze:p->instrument_freezes)
            for(const auto& clip:freeze.originals)count_midi(clip);
        constexpr std::size_t project_event_limit=65536,track_event_limit=8192,reserved_release_events=48;
        const auto spare_notes=(max_project_midi_notes-std::min(project_notes,max_project_midi_notes))/midi_pending.size();
        const auto spare_events=(project_event_limit-std::min(project_events,project_event_limit))/midi_pending.size();
        for(const auto& id:midi_pending){
            const auto track=std::ranges::find(p->tracks,id,&Track::id);
            std::size_t track_notes{},track_events{};
            MidiBudget budget{id,0,0,{}};
            for(const auto& clip:p->clips)if(clip.midi&&clip.track==id){
                track_notes+=clip.midi->notes.size();
                // Retain the controller/release reservation for existing clips.
                track_events+=clip.midi->events.size()+32;
                for(const auto& event:clip.midi->events)
                    budget.keys.push_back(static_cast<std::uint16_t>((event.kind*16+event.channel)*128+((event.kind==2||event.kind==6)?event.data1:0)));
            }
            std::sort(budget.keys.begin(),budget.keys.end());
            budget.keys.erase(std::unique(budget.keys.begin(),budget.keys.end()),budget.keys.end());
            budget.notes=std::min(audio::MidiRecorder::max_take_notes,spare_notes);
            std::size_t replaced{};
            if(controller_pass){
                const auto arm=std::ranges::find(midi_write_arms_,id,&MidiWriteArm::track);
                const auto clip=std::ranges::find(p->clips,arm->clip,&Clip::id);const auto& m=*clip->midi;
                const Timeline timeline(p->time,p->sample_rate);
                const auto onset=std::clamp(timeline.to_ticks(head.loop?head.loop->start:head.sample),m.start,m.start+m.length-1);
                const auto initial=audio::midi_controller_at(m,arm->key,m.source_offset+onset-m.start);
                const auto mode=arm->mode==AutomationMode::touch?audio::MidiControllerWriteMode::touch:arm->mode==AutomationMode::latch?audio::MidiControllerWriteMode::latch:audio::MidiControllerWriteMode::write;
                budget.controller=audio::MidiControllerWriteSpec{clip->id,arm->key,mode,timeline.to_samples(m.start),timeline.to_samples(m.start+m.length),p->sample_rate,{0,static_cast<processing::MidiKind>(initial.kind),static_cast<std::uint8_t>(initial.channel),static_cast<std::uint8_t>(initial.data1),static_cast<std::uint8_t>(initial.data2)}};
                replaced=static_cast<std::size_t>(std::ranges::count_if(m.events,[&](const auto& e){return midi_automation_key(e)==arm->key&&e.start>=m.source_offset&&e.start<m.source_offset+m.length;}));
                budget.notes=0;
            }
            const auto event_capacity=std::min(track_event_limit-std::min(track_events,track_event_limit)+replaced,spare_events+replaced);
            const auto context=" on "+track->name+" (stored track notes="+std::to_string(track_notes)+
                ", project notes="+std::to_string(project_notes)+", take notes="+std::to_string(budget.notes)+
                ", project events="+std::to_string(project_events)+", controller reservation="+std::to_string(track_events)+
                ", distinct controllers="+std::to_string(budget.keys.size())+")";
            if(!budget.notes&&!controller_pass)throw std::invalid_argument("no MIDI recording capacity: project note budget exhausted"+context);
            if(event_capacity<=reserved_release_events)throw std::invalid_argument("no MIDI controller recording capacity"+context);
            if(budget.keys.size()>audio::MidiRecorder::max_controller_keys)
                throw std::invalid_argument("no MIDI recording capacity: controller key budget exceeded"+context);
            budget.events=std::min(audio::MidiRecorder::default_take_events,event_capacity-reserved_release_events);
            midi_budgets.push_back(std::move(budget));
        }
    }

    // Capacity and input errors above leave the running device and transport
    // untouched. If a later preparation fails, restore the previous graph and
    // acknowledged transport state on the same open device.
    device_->stop();
    engine_->quiesce();
    const auto previous_position=engine_->state();
    const auto previous_config=engine_->config();
    const auto previous_visible_start=recording_visible_start_;
    auto position=previous_position;
    if(position.playback==PlaybackState::playing)position.playback=PlaybackState::paused;
    std::optional<audio::RenderGraph> rollback;
    bool prepare_attempted=false,start_attempted=false;
    try {
        if (position.loop) position.sample=position.loop->start;
        recording_visible_start_=position.sample;audio::RenderGraph count;if(!controller_pass)configure_count(count,*p,click_settings_,position.sample);
        const auto source_start=position.sample-std::min({position.sample,count.count_frames,Sample{2}*p->sample_rate});
        for (const auto& take : pending) captures_.push_back({take.track,std::make_shared<audio::Recorder>(take.path,p->sample_rate,source_start,take.selectors,position.loop)});
        for(auto& budget:midi_budgets)
            midi_captures_.push_back({budget.track,std::make_shared<audio::MidiRecorder>(
                source_start,budget.notes,budget.events,std::move(budget.keys),position.loop,std::move(budget.controller))});
        if(!captures_.empty())recording_=captures_.front().recorder;
        auto next=render(*device_config_,true);
        rollback=engine_->stopped_graph();
        // Runtime mix changes may have been published since the old graph
        // was built; the newly prepared mix reflects the committed project.
        rollback->mixer=next.mixer;
        rollback->master_gain=next.master_gain;
        rollback->sends=next.sends;
        rollback->input_monitoring=next.input_monitoring;
        rollback->midi_monitor=next.midi_monitor;
        prepare_attempted=true;
        engine_->prepare(previous_config,std::move(next),position);
        publish_midi_routes();transport_->play();
        start_attempted=true;
        device_->start();
        recording_error_.clear();recording_stop_report_.clear();last_take_.clear();last_takes_.clear();last_recording_status_={};
    } catch (...) {
        const auto error=std::current_exception();
        try {
            if(start_attempted)device_->stop();
            engine_->quiesce();
            auto failed_captures=std::move(captures_);
            captures_.clear();midi_captures_.clear();recording_.reset();
            recording_visible_start_=previous_visible_start;
            for(auto& capture:failed_captures)try{(void)capture.recorder->finish();}catch(...){}
            if(prepare_attempted){
                engine_->prepare(previous_config,std::move(*rollback),previous_position);
                clip_updates_.clear();
                publish_midi_routes();
            }
            transport_->poll();
            device_->start();
        }catch(...){
            // Only a genuine failure to restore the device/graph warrants disconnection.
            captures_.clear();midi_captures_.clear();recording_.reset();
            disconnect();
        }
        std::rethrow_exception(error);
    }
}
bool Application::stop_recording() {
    if (!recording()) return false;
    try { device_->stop(); }
    catch (const std::exception& e) {
        recording_error_=std::string("Audio device failed; takes retained, device disconnected: ")+e.what();
        device_->close(); device_.reset(); device_config_.reset(); device_info_.reset(); audio_name_="Disconnected";
    }
    auto position=engine_->state(); if (position.playback == PlaybackState::playing) position.playback=PlaybackState::paused;
    if(!recording_)last_recording_status_=recording_status();
    auto sessions=std::move(captures_);captures_.clear();auto midi_sessions=std::move(midi_captures_);midi_captures_.clear();recording_.reset();
    struct AddTakes final : ICommand {
        std::vector<Clip> clips;
        bool controller_only{};
        std::string_view name() const override { return controller_only?"Write MIDI controller automation":"Add recorded takes"; }
        std::vector<Clip> overdubs;
        void addMidi(const Project& project,Clip clip,const processing::ArticulationKeys& keys,double advance_ticks){
            const auto& take=*clip.midi;
            const auto sourceZero=take.start-take.source_offset;
            const auto takeEnd=take.start+take.length;
            std::vector<const Clip*> existing;
            for(const auto& c:project.clips)
                if(c.track==clip.track&&c.midi&&c.midi->start<takeEnd&&c.midi->start+c.midi->length>take.start)
                    existing.push_back(&c);
            if(existing.empty()){clips.push_back(std::move(clip));return;}

            // Split a pass by onset, before extending any right edges. A sustained
            // note stays intact even if its release lands in a different clip.
            std::map<Tick,Clip> gaps;
            std::map<std::string,Clip> changed;
            auto destination=[&](Tick tick)->MidiClip&{
                Tick begin=take.start,end=takeEnd;
                for(auto it=existing.rbegin();it!=existing.rend();++it){
                    const auto& midi=*(*it)->midi;
                    if(midi.start>tick)end=std::min(end,midi.start);
                    else if(midi.start+midi.length<=tick)begin=std::max(begin,midi.start+midi.length);
                    else {
                        auto [entry,created]=changed.try_emplace((*it)->id.value,**it);
                        auto& target=entry->second;
                        // An actual-pitch Bass take cannot be mixed into a degree-coded
                        // clip and transposed again. Bake the old sound once, then
                        // append the literal take in the same undoable clip edit.
                        if(created&&target.smart_arranger_enabled&&!clip.smart_arranger_enabled){
                            if(const auto* bass=audio::bass_arranger(project,target.track)){
                                auto& prior=*target.midi;
                                if(prior.source_chords.empty())
                                    prior.source_chords=audio::capture_riff_source_chords(project,prior,advance_ticks,bass->settings.key);
                                bake_bass_notes(project,prior,*bass,keys,advance_ticks);
                            }
                            target.smart_arranger_enabled=false;
                            target.midi->bass_degree_source.reset();
                        }
                        return *target.midi;
                    }
                }
                auto [it,created]=gaps.try_emplace(begin);
                if(created){
                    auto& part=it->second;
                    part.id=new_id();part.track=clip.track;part.name=clip.name;
                    part.smart_arranger_enabled=clip.smart_arranger_enabled;
                    auto& midi=part.midi.emplace();
                    midi.start=begin;midi.length=end-begin;
                }
                return *it->second.midi;
            };
            // Existing source ranges are not silently replaced by overdubs.
            // Every degree-mode attack carries its exact source chord, so even
            // a new note over a different authored source remains adaptive;
            // literal attacks over marked ranges must not be reinterpreted.
            const auto marker_at=[](const std::vector<SourceChordMarker>& markers,Tick tick)->const SourceChordMarker*{
                const auto next=std::ranges::upper_bound(markers,tick,{},&SourceChordMarker::start);
                if(next==markers.begin()||tick>=std::prev(next)->end)return nullptr;
                return &*std::prev(next);
            };
            for(auto n:take.notes){
                const auto onset=std::max(take.start,sourceZero+n.start);
                const auto end=sourceZero+n.start+n.length;
                if(end<=onset)continue;
                auto& dest=destination(onset);
                const auto destOnset=onset-dest.start+dest.source_offset;
                if(!n.riff_source&&!n.service&&marker_at(dest.source_chords,destOnset))n.riff_literal=true;
                n.start=destOnset;n.length=end-onset;
                dest.length=std::max(dest.length,end-dest.start);
                dest.notes.push_back(n);
                dest.bass_degree_source.reset();
            }
            // Fill the complete captured source intervals against the final
            // clip bounds, including rests and extensions from later notes.
            // Only fill source gaps, leaving earlier authored context intact.
            const auto fill_source=[&](MidiClip& dest,std::size_t old_notes){
                const auto offset=sourceZero-dest.start+dest.source_offset;
                const auto left=dest.source_offset,right=left+dest.length;
                std::vector<SourceChordMarker> additions;
                const auto add=[&](const SourceChordMarker& source,Tick begin,Tick finish){
                    if(begin>=finish||dest.source_chords.size()+additions.size()>=max_riff_source_chords)return;
                    auto marker=source;marker.start=begin;marker.end=finish;
                    for(std::size_t index=0;index<old_notes;++index){auto& old=dest.notes[index];
                        if(!old.riff_source&&!old.service&&old.start>=begin&&old.start<finish)old.riff_literal=true;}
                    additions.push_back(std::move(marker));
                };
                for(const auto& source:take.source_chords){
                    auto begin=std::max(left,source.start+offset);
                    const auto finish=std::min(right,source.end+offset);
                    if(begin>=finish)continue;
                    for(const auto& existingRange:dest.source_chords){
                        if(existingRange.end<=begin)continue;
                        if(existingRange.start>=finish)break;
                        add(source,begin,std::min(finish,existingRange.start));
                        begin=std::max(begin,existingRange.end);
                        if(begin>=finish)break;
                    }
                    add(source,begin,finish);
                }
                dest.source_chords.insert(dest.source_chords.end(),additions.begin(),additions.end());
                std::ranges::sort(dest.source_chords,{},&SourceChordMarker::start);
            };
            for(auto e:take.events){
                const auto tick=std::clamp(sourceZero+e.start,take.start,takeEnd-1);
                auto& dest=destination(tick);
                e.start=tick-dest.start+dest.source_offset;
                dest.events.push_back(e);
            }
            for(auto& entry:changed){
                auto& dest=entry.second;
                const auto prior=std::ranges::find(project.clips,dest.id,&Clip::id);
                fill_source(*dest.midi,prior->midi->notes.size());
                std::ranges::stable_sort(dest.midi->events,{},&MidiChannelEvent::start);
                overdubs.push_back(std::move(dest));
            }
            for(auto& entry:gaps){fill_source(*entry.second.midi,0);clips.push_back(std::move(entry.second));}
        }
        bool empty()const{return clips.empty()&&overdubs.empty();}
        void apply(Project& p) const override {
            for(const auto& replacement:overdubs){
                auto at=std::ranges::find(p.clips,replacement.id,&Clip::id);
                require(at!=p.clips.end(),"Recording target changed");
                *at=replacement;
            }
            for(const auto& clip:clips){
                if(clip.midi)AddMidiClip{clip}.apply(p);
                else AddRecordedClip{clip}.apply(p);
            }
        }
    } command;
    std::string failure;
    try {
        engine_->prepare({services_.projects->state().project->sample_rate,device_config_ ? static_cast<std::uint32_t>(device_config_->inputs.size()) : 0U,
            device_config_ ? static_cast<std::uint32_t>(device_config_->outputs.size()) : 2U,8192},{},position);
        for (const auto& capture : sessions) {
            try {
                const auto result=capture.recorder->finish();
                if (capture.track == sessions.front().track) last_recording_status_=result.status;
                if (result.status.fault != audio::RecordFault::none) recording_error_=std::string("Recording ended early (")+record_fault_name(result.status.fault)+"); valid prefixes retained";
                else if (result.status.nonfinite_samples) recording_error_="Non-finite input replaced with silence";
                const auto hidden=recording_visible_start_-capture.recorder->start();
                if (result.frames<=hidden) continue;
                last_takes_.push_back(result.path); if (last_take_.empty()) last_take_=result.path;
                const auto append=[&](Sample start,Sample length,Sample source_offset) {
                    command.clips.push_back({new_id(),capture.track,utf8(result.path.stem()),
                        start,length,source_offset,utf8(result.path)});
                };
                if (result.loop) {
                    const auto& pass=*result.loop;
                    append(recording_visible_start_,pass.length,pass.source);
                    if (pass.previous) {
                        const auto tail=capture.recorder->loop()->end-recording_visible_start_-pass.length;
                        append(recording_visible_start_+pass.length,tail,*pass.previous+pass.length);
                    }
                } else {
                    append(recording_visible_start_,result.frames-hidden,hidden);
                }
            } catch (const std::exception& e) { failure=e.what(); }
        }
        const auto project=services_.projects->state().project;const Timeline time(project->time,project->sample_rate);
        for(const auto& capture:midi_sessions){
            if(const auto& spec=capture.recorder->controller_write()){
                command.controller_only=true;
                const auto clip=std::ranges::find(project->clips,spec->clip,&Clip::id);
                require(clip!=project->clips.end()&&clip->midi,"MIDI controller target no longer exists");
                auto punch=capture.recorder->controller_punches(time);
                if(capture.recorder->fault())recording_error_="MIDI controller write interrupted; captured prefix retained";
                if(!punch.empty()){
                    auto replacement=*clip;apply_midi_controller_punches(*replacement.midi,spec->key,punch);
                    if(replacement!=*clip)command.overdubs.push_back(std::move(replacement));
                }
                std::erase_if(midi_write_arms_,[&](const auto& a){return a.clip==spec->clip&&a.key==spec->key&&a.mode==AutomationMode::write;});
                continue;
            }
            if(capture.recorder->end()<=recording_visible_start_)continue;auto data=capture.recorder->finish(time);if(capture.recorder->fault())recording_error_="MIDI recording interrupted (input/queue/capacity); captured prefix retained";if(data.notes.empty()&&data.events.empty())continue;const auto visible=time.to_ticks(recording_visible_start_);data.source_offset=visible-data.start;data.length=std::max(Tick{1},data.length-data.source_offset);data.start=visible;Clip clip;clip.id=new_id();clip.track=capture.track;clip.name=capture.recorder->loop()?"MIDI recording":"MIDI take";clip.smart_arranger_enabled=use_clip_arranger(*project,capture.track);const auto keys=instrument_articulation_keys(capture.track);
            if(std::ranges::any_of(data.notes,[](const MidiNote& note){return note.riff_source.has_value();})){
                const auto* bass=audio::bass_arranger(*project,capture.track);
                data.source_chords=audio::capture_riff_source_chords(*project,data,prelisten_ticks(capture.track),bass?bass->settings.key:std::nullopt);
            }
            for(auto& n:data.notes)if(!n.riff_source&&keys[n.channel][n.pitch]){n.service=true;n.riff_literal=false;}
            clip.midi=std::move(data);command.addMidi(*project,std::move(clip),keys,prelisten_ticks(capture.track));}
        // Capture sinks have been detached by preparing an empty render graph.
        // A voice-only transition cannot restore that graph's mixer, inserts or MIDI.
        // Rebuild the complete graph while retaining the existing insert runtimes.
        if (!command.empty()) edit(command,{},true,true); else rebuild_audio(true);
        if (!failure.empty()) throw std::runtime_error(failure);
        return !command.empty();
    } catch (const std::exception& e) {
        recording_error_=e.what(); if (!last_take_.empty()) recording_error_+="; retained file: "+utf8(last_take_);
        if (device_ && device_config_) try { rebuild_audio(); } catch (...) { disconnect(); }
        throw;
    }
}
} // namespace mrs::desktop
