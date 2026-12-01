#include <mrs/desktop.hpp>
#include <mrs/arrangement.hpp>
#include <mrs/ahead_renderer.hpp>
#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>
#include <cmath>
#ifdef _MSC_VER
#include <malloc.h>
#endif
namespace {
thread_local bool probing{};
std::atomic<std::size_t> allocations{},deallocations{};
}
void* operator new(std::size_t n) {
    if(probing) ++allocations;
    if(auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { if(probing && p) ++deallocations; std::free(p); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p,std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p,std::size_t) noexcept { ::operator delete(p); }
void* operator new(std::size_t n,std::align_val_t a) {
    if(probing) ++allocations;
    void* p{};
#ifdef _MSC_VER
    p=_aligned_malloc(n?n:1,static_cast<std::size_t>(a));
#else
    if(posix_memalign(&p,static_cast<std::size_t>(a),n?n:1)!=0) p=nullptr;
#endif
    if(!p) throw std::bad_alloc{};
    return p;
}
void* operator new[](std::size_t n,std::align_val_t a) { return ::operator new(n,a); }
void operator delete(void* p,std::align_val_t) noexcept {
    if(probing && p) ++deallocations;
#ifdef _MSC_VER
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p,std::align_val_t a) noexcept { ::operator delete(p,a); }
void operator delete(void* p,std::size_t,std::align_val_t a) noexcept { ::operator delete(p,a); }
void operator delete[](void* p,std::size_t,std::align_val_t a) noexcept { ::operator delete(p,a); }
namespace {
using namespace mrs;using namespace mrs::desktop;
void check(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
struct Counts{unsigned stops{},starts{};bool fail{};};
class Device final:public audio::IAudioDevice{
    Counts& n;audio::DevicePhase phase{audio::DevicePhase::closed};
    bool run_ahead{};
    std::unique_ptr<audio::AheadRenderer> ahead;
public:explicit Device(Counts& counts,bool run=false):n(counts),run_ahead(run){}
    std::vector<audio::DeviceInfo> enumerate()override{return {{0,"Clip response fixture",{}, {"L","R"},32,2048,128,-1}};}
    void control_panel(int)override{}
    void open(const audio::DeviceConfig& config,std::shared_ptr<audio::AudioEngine> engine)override{
        if(run_ahead)ahead=std::make_unique<audio::AheadRenderer>(engine,config.buffer_frames,config.process_buffer_frames);
        phase=audio::DevicePhase::open;
    }
    void start()override{if(n.fail){n.fail=false;throw std::runtime_error("Injected restart failure");}if(ahead)ahead->start();++n.starts;phase=audio::DevicePhase::running;}
    void stop()override{if(ahead)ahead->stop();++n.stops;phase=audio::DevicePhase::stopped;}
    void close()noexcept override{if(ahead)ahead->stop();phase=audio::DevicePhase::closed;}
    void pump(float* out){ahead->process(nullptr,out,128);}
    audio::DeviceStatus status()override{return {phase,48000,0,0,0,{}};}
};
void callback(audio::AudioEngine& engine,std::span<float> out){
    allocations=0;deallocations=0;probing=true;engine.process(nullptr,out.data(),128);probing=false;
    check(allocations.load()==0&&deallocations.load()==0,"callback allocated/freed while adopting clip voices");
}
void shared_state(){
    NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path="synthetic-not-a-plugin";fx.class_id=std::string(32,'0');fx.component_state.assign(8*1024*1024,std::byte{42});
    auto copied=fx;check(copied.component_state.data()==fx.component_state.data(),"opaque state copy must share immutable storage");
    copied.component_state.assign(17,std::byte{7});check(fx.component_state.size()==8*1024*1024&&fx.component_state[0]==std::byte{42},"state mutation changed original snapshot");
    auto project=demo_project();project.tracks.front().inserts={fx};ProjectStore store(project);
    auto mix=project.tracks.front().mix;mix.gain=.5f;store.execute(SetTrackMix{project.tracks.front().id,mix});
    check(store.state().project->tracks.front().inserts.front().component_state.data()==fx.component_state.data(),"scalar command deep-copied plugin state");
    check(store.undo()&&store.state().project->tracks.front().mix.gain==1,"scalar undo corrupted snapshot");
    copied.component_state.assign(32,std::byte{11});project.tracks.front().inserts={copied};
    check(deserialize(serialize(project))==project,"shared opaque state serialization changed format");
}
void voice_publication(){
    audio::AudioEngine engine;audio::RenderGraph graph;graph.mixer.resize(1);graph.outputs={audio::no_mixer_track};
    auto source=std::make_shared<const audio::AudioData>(audio::AudioData{48000,1,std::vector<float>(512,.25f)});
    std::weak_ptr<const audio::AudioData> old=source;
    audio::Voice voice{source,0,0,512,{{0,0,1}}};voice.mixer_track=0;graph.voices={voice};voice.asset.reset();source.reset();
    engine.prepare({48000,0,1,128},std::move(graph));
    auto nextSource=std::make_shared<const audio::AudioData>(audio::AudioData{48000,1,std::vector<float>(512,.5f)});
    audio::Voice next{nextSource,0,0,512,{{0,0,1}}};next.mixer_track=0;
    auto plan=engine.prepare_voice_transition({next});check(engine.stage_transition(plan),"stage clip voices");
    check(engine.enqueue({audio::ControlKind::play}),"queue Play after clip edit");
    std::array<float,128> out{};callback(engine,out);
    check(engine.transition_phase(plan)==audio::AudioEngine::TransitionPhase::adopted,"callback did not adopt voices");
    check(std::abs(out[64]-.5f)<1e-6,"queued Play heard stale PCM");check(!old.expired(),"outgoing storage freed before control acknowledgement");
    check(engine.acknowledge_transition(plan),"ack clip publication");plan.reset();check(old.expired(),"outgoing storage not retired on control");
    check(engine.enqueue({audio::ControlKind::pause}),"pause");callback(engine,out);
    for(int i=0;i<100;++i){auto cancelled=engine.prepare_voice_transition({next});check(engine.stage_transition(cancelled),"stage cancelled plan");check(engine.cancel_transition(cancelled),"cancel pending voices");cancelled.reset();callback(engine,out);}
    auto stale=engine.prepare_voice_transition({next});check(engine.stage_transition(stale),"stage superseded plan");callback(engine,out);
    audio::RenderGraph replacement;replacement.mixer.resize(2);replacement.outputs={audio::no_mixer_track,audio::no_mixer_track};
    engine.prepare({48000,0,1,128},std::move(replacement));
    check(!engine.acknowledge_transition(stale)&&engine.stopped_graph().mixer.size()==2,"late ack overwrote newer engine prepare");

}
void publication_race(){
    audio::AudioEngine engine;audio::RenderGraph graph;graph.mixer.resize(1);graph.outputs={audio::no_mixer_track};engine.prepare({48000,0,1,128},std::move(graph));
    auto source=std::make_shared<const audio::AudioData>(audio::AudioData{48000,1,std::vector<float>(512,.25f)});
    audio::Voice voice{source,0,0,512,{{0,0,1}}};voice.mixer_track=0;
    std::atomic<bool> quit{},fault{};
    std::jthread consumer([&](std::stop_token stop){std::array<float,128> out{};while(!quit.load()&&!stop.stop_requested()){allocations=0;deallocations=0;probing=true;engine.process(nullptr,out.data(),128);probing=false;if(allocations.load()||deallocations.load())fault=true;}});
    bool success=true;unsigned accepted{};
    for(int i=0;i<1000&&success;++i){
        std::shared_ptr<audio::AudioEngine::PreparedTransition> plan;
        // The bounded status snapshot may be busy while this synthetic callback
        // spins continuously. Rejection before publication is a valid outcome.
        try{plan=engine.prepare_voice_transition(i%2?std::vector<audio::Voice>{voice}:std::vector<audio::Voice>{});}
        catch(const std::logic_error&){continue;}
        if(!engine.stage_transition(plan)){check(engine.cancel_transition(plan),"rejected publication was not cancellable");continue;}
        ++accepted;if(engine.cancel_transition(plan))continue;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;){const auto phase=engine.transition_phase(plan);if(phase==audio::AudioEngine::TransitionPhase::adopted){success=engine.acknowledge_transition(plan);break;}
            if(phase==audio::AudioEngine::TransitionPhase::cancelled)break;
            if(std::chrono::steady_clock::now()>until){success=false;break;}std::this_thread::yield();}
        if(!success){quit=true;consumer.join();engine.prepare({48000,0,1,128},{});break;}
    }
    quit=true;if(consumer.joinable())consumer.join();check(success&&accepted,"concurrent publication did not complete");check(!fault.load(),"concurrent publication allocated/freed on callback");
}
void wav(const std::filesystem::path& file){std::ofstream f(file,std::ios::binary);auto put=[&](unsigned n,int bytes){for(int i=0;i<bytes;++i)f.put(static_cast<char>((n>>(8*i))&255));};
    f.write("RIFF",4);put(36+48000*4,4);f.write("WAVEfmt ",8);put(16,4);put(1,2);put(2,2);put(48000,4);put(192000,4);put(4,2);put(16,2);f.write("data",4);put(48000*4,4);
    for(unsigned i=0;i<48000;++i){put(8192,2);put(8192,2);}
}
void midi_move_stream_budget(const std::filesystem::path& directory){
    // Existing large Studio projects may contain more than the historical
    // 32-stream edit guard. Build a valid saved project without going through
    // that guard; use one sparse WAV to keep fixture disk usage bounded.
    const auto file=directory/"stream.wav";
    constexpr unsigned frames=40'000'003;
    {
        std::ofstream f(file,std::ios::binary);
        const auto put=[&](unsigned n,int bytes){for(int i=0;i<bytes;++i)f.put(static_cast<char>((n>>(8*i))&255));};
        f.write("RIFF",4);put(36+frames*4,4);f.write("WAVEfmt ",8);put(16,4);
        put(1,2);put(2,2);put(48000,4);put(192000,4);put(4,2);put(16,2);
        f.write("data",4);put(frames*4,4);
        f.seekp(static_cast<std::streamoff>(44)+frames*4-1);f.put(0);
    }
    check(bool(audio::open_wav(file).file),"fixture must be disk streamed");
    Counts counts;Application app;app.import_wav(file);
    const auto first=app.add_instrument_track("MIDI 1"),second=app.add_instrument_track("MIDI 2");
    const auto one=app.create_midi_clip(first,0,ppq),two=app.create_midi_clip(first,2*ppq,ppq);
    auto doc=app.snapshot();const auto original=doc.project.clips.front();
    for(unsigned i=1;i<33;++i){auto clip=original;clip.id=new_id();clip.start=i*48000;clip.length=48000;doc.project.clips.push_back(clip);}
    doc.project.clips.front().length=48000;
    const auto saved=directory/"stream.mrsproject";
    persistence::save_project(saved,doc);app.open_project(saved);
    app.connect(std::make_unique<Device>(counts),{0,48000,128,{}, {0,1}});
    const auto engine=app.engine();const auto generation=app.insert_generation();
    const auto voices=engine->stopped_graph().voices;
    check(voices.size()==33&&std::all_of(voices.begin(),voices.end(),[](const auto& voice){return bool(voice.stream);}),"expected 33 live disk streams");
    const auto before=*app.services().projects->state().project;
    const Timeline time(before.time,before.sample_rate);
    const auto verify=[&]{
        check(app.audio_running()&&app.engine()==engine&&app.insert_generation()==generation,"MIDI edit rebuilt engine or plugins");
        const auto& current=engine->stopped_graph().voices;
        check(current.size()==voices.size(),"MIDI edit changed disk voice count");
        for(std::size_t i=0;i<voices.size();++i)check(current[i].stream==voices[i].stream&&current[i].start==voices[i].start&&current[i].length==voices[i].length,"MIDI edit replaced disk stream");
    };
    const auto midi=[&](const Id& id){
        const auto p=app.services().projects->state().project;
        const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==id;});
        check(c!=p->clips.end()&&c->midi.has_value(),"missing MIDI clip");return *c;
    };
    app.move_clip(one,second,time.to_samples(ppq));
    check(midi(one).track==second&&midi(one).midi->start==ppq,"single MIDI move");
    verify();check(app.undo()&&*app.services().projects->state().project==before,"single MIDI move undo");
    verify();check(app.redo()&&midi(one).track==second,"single MIDI move redo");verify();
    check(app.undo(),"restore initial MIDI clips");
    app.move_clips({one,two},time.to_samples(ppq),1);
    check(midi(one).track==second&&midi(one).midi->start==ppq&&midi(two).track==second&&midi(two).midi->start==3*ppq,"group MIDI move");
    verify();check(app.undo()&&*app.services().projects->state().project==before,"group MIDI move undo");verify();
    check(app.redo()&&midi(two).midi->start==3*ppq,"group MIDI move redo");verify();
}
void clip_mute(const std::filesystem::path& file,const std::filesystem::path& directory) {
    Counts counts;
    Application app;
    app.import_wav(file);
    const auto wave=app.services().projects->state().project->clips.front();
    const auto instrument=app.add_instrument_track("Clip mute MIDI");
    const auto midi=app.create_midi_clip(instrument,0,ppq);
    app.set_midi_notes(midi,{{new_id(),0,ppq,60,100,0}});
    app.set_midi_events(midi,{{new_id(),0,2,0,1,64}});
    app.connect(std::make_unique<Device>(counts),{0,48000,128,{}, {0,1}});
    const auto stops=counts.stops;
    const auto legacy=serialize(*app.services().projects->state().project);
    check(!legacy.starts_with("MRS_CORE_SNAPSHOT 39\n"),"unmuted project requires new snapshot version");
    const auto defaults=deserialize(legacy);
    check(std::none_of(defaults.clips.begin(),defaults.clips.end(),[](const auto& clip){return clip.muted;}),
          "legacy project loaded a muted clip");
    auto& engine=*app.engine();
    std::array<float,256> out{};
    const auto pump=[&](bool audible){
        callback(engine,out);app.poll();
        check((std::abs(out[128])>.01f)==audible,"audio clip mute did not reach the output");
    };
    app.play();
    pump(true);
    app.toggle_clip_mute({wave.id});
    pump(false);
    auto project=app.services().projects->state().project;
    check(project->clips.front().muted&&!project->clips.back().muted,"single clip mute changed another clip");
    app.toggle_clip_mute({wave.id,midi});
    pump(false);
    const auto muted=*app.services().projects->state().project;
    check(muted.clips.front().muted&&muted.clips.back().muted,"mixed selection did not mute as one group");
    const auto snapshot=serialize(muted);
    check(snapshot.starts_with("MRS_CORE_SNAPSHOT 39\n")&&deserialize(snapshot)==muted,
          "muted project lost state or uses the wrong snapshot version");
    check(engine.stopped_graph().midi_notes.back().empty()&&engine.stopped_graph().midi_events.back().empty(),
          "muted MIDI clip still schedules notes or controllers");
    check(app.undo(),"Undo group mute");
    pump(false);
    check(!engine.stopped_graph().midi_notes.back().empty(),"Undo did not restore MIDI");
    check(app.redo(),"Redo group mute");
    pump(false);
    app.toggle_clip_mute({wave.id,midi});
    pump(true);
    check(!engine.stopped_graph().midi_events.back().empty(),"unmute did not restore MIDI controllers");
    check(app.undo(),"Undo group unmute");
    pump(false);
    check(counts.stops==stops,"clip mute stopped the device during playback");

    app.stop();callback(engine,out);app.poll();
    const auto document=directory/"clip-mute.mrsproject";
    app.save_project(document);
    app.open_project(document);
    const auto restored=app.services().projects->state().project;
    check(restored->clips.front().muted&&restored->clips.back().muted,"Save/Open lost clip mute flags");
    check(!deserialize(serialize(*project)).clips.back().muted,"unmuted MIDI clip changed on round-trip");
    const auto exported=app.export_master(0,128,{[](std::span<const float> block){
        check(std::all_of(block.begin(),block.end(),[](float sample){return sample==0.f;}),"export contains muted audio");
    }});
    check(exported.completed&&exported.frames_written==128,"muted project export did not complete");
}
void playback_edits(const std::filesystem::path& file){
    Counts counts;
    Application app;
    app.import_wav(file);
    const auto reference=app.services().projects->state().project->clips.front();
    app.set_track_mix(reference.track,{.5f});
    const auto editedTrack=app.add_audio_track("Edited audio");
    app.import_wavs({file},editedTrack);
    const auto edited=app.services().projects->state().project->clips.back();
    const auto instrument=app.add_instrument_track("Edited MIDI");
    const auto midi=app.create_midi_clip(instrument,ppq,ppq);
    const MidiNote note{new_id(),0,ppq/4,60,100,0};
    app.set_midi_notes(midi,{note});
    app.connect(std::make_unique<Device>(counts),{0,48000,128,{}, {0,1}});
    auto& engine=*app.engine();
    std::array<float,256> out{};
    app.play();
    callback(engine,out);
    const auto stops=counts.stops, starts=counts.starts;
    const auto generation=app.insert_generation(), midiGeneration=engine.midi_generation();
    const auto pump=[&](float expected){
        const auto before=engine.state().sample;
        callback(engine,out);
        app.poll();
        check(engine.state().playback==PlaybackState::playing&&engine.state().sample==before+128,"editing interrupted transport");
        if(!std::all_of(out.begin(),out.end(),[&](float value){return std::abs(value-expected)<1e-5f;})){
            const auto [low,high]=std::minmax_element(out.begin(),out.end());
            std::cerr<<"sample "<<before<<", expected "<<expected<<", got "<<*low<<" to "<<*high<<'\n';
            throw std::runtime_error("editing interrupted the unrelated audio track");
        }
        check(counts.stops==stops&&counts.starts==starts&&app.insert_generation()==generation&&engine.midi_generation()==midiGeneration,"editing stopped the device or rebuilt DSP");
    };
    const Timeline time(app.services().projects->state().project->time,48000);
    auto moved=note;
    moved.start=ppq/4;
    app.set_midi_notes(midi,{moved});
    app.set_midi_events(midi,{{new_id(),ppq/2,2,0,1,50}});
    pump(.1875f);
    auto graph=engine.stopped_graph();
    check(graph.midi_notes.back().size()==1&&graph.midi_notes.back().front().start==time.to_samples(ppq+ppq/4),
          "rapid controller edit lost the pending note move");
    check(graph.midi_events.back().size()==1&&graph.midi_events.back().front().sample==time.to_samples(ppq+ppq/2),
          "controller edit did not reach the engine");
    app.move_clips({edited.id,midi},time.to_samples(ppq));
    pump(.0625f);
    auto clips=app.services().projects->state().project->clips;
    app.trim_clips({clips[1],clips.back()},-time.to_samples(ppq/4),false);
    pump(.0625f);
    app.remove_clips({edited.id,midi});
    pump(.0625f);
    graph=engine.stopped_graph();
    check(graph.voices.size()==1&&graph.midi_notes.back().empty()&&graph.midi_events.back().empty(),
          "mixed removal left a voice or MIDI events scheduled");
    check(app.services().projects->state().project->clips.size()==1,"clip deletion did not commit");
    check(app.undo(),"Undo mixed removal while playing");
    pump(.0625f);
    check(app.redo(),"Redo mixed removal while playing");
    pump(.0625f);
}
void mixed_device_midi_edit(){
    auto engine=std::make_shared<audio::AudioEngine>();
    audio::RenderGraph graph;
    graph.mixer.resize(2);
    graph.live_midi={true,false};
    auto source=std::make_shared<const audio::AudioData>(audio::AudioData{48000,1,std::vector<float>(2048,.25f)});
    graph.voices={{source,0,0,2048,{{0,0,1}},nullptr,1}};
    engine->prepare({48000,0,1,128,128,2},std::move(graph));
    audio::AheadRenderer renderer(engine,128,512);
    renderer.start();
    check(engine->metrics().mixed_anticipation,"fixture requires a mixed processing owner");

    Project edited;
    edited.id=new_id();
    edited.title="Mixed processing MIDI edit";
    const std::array tracks{new_id(),new_id()};
    edited.tracks={{tracks[0],"Live keys",TrackKind::instrument,{}},{tracks[1],"Ahead",TrackKind::instrument,{}}};
    Clip clip;
    clip.id=new_id();
    clip.track=tracks[0];
    clip.name="MIDI";
    clip.midi=MidiClip{0,ppq,0,{{new_id(),0,ppq/2,60,100,0}}};
    edited.clips={clip};

    auto prepared=engine->prepare_clip_transition({},engine->prepare_timing(edited,tracks));
    check(engine->stage_transition(prepared),"MIDI edit on a device-owned lane with Process Buffer");
    std::array<float,128> out{};
    renderer.process(nullptr,out.data(),128);
    check(engine->acknowledge_transition(prepared),"mixed device did not adopt the MIDI edit");
    check(engine->metrics().mixed_anticipation,"MIDI edit stopped the Process Buffer");
    edited.clips[0].track=tracks[1];
    check(!engine->prepare_clip_transition({},engine->prepare_timing(edited,tracks)),
          "hot edit incorrectly moved a MIDI lane to an ahead owner");
    renderer.stop();
    auto stopped=engine->prepare_timing(edited,tracks);
    engine->swap_timing(stopped,true);
    check(engine->processing_domains().channels[1].owner==audio::ProcessingDomains::Owner::device,
          "stopped edit restarted a MIDI lane on the ahead producer");
}
void mixed_device_pcm_edit(){
    auto engine=std::make_shared<audio::AudioEngine>();
    audio::RenderGraph graph;
    graph.mixer.resize(3);
    graph.live_midi={true,false,false};
    auto source=std::make_shared<const audio::AudioData>(audio::AudioData{48000,1,std::vector<float>(48000,.25f)});
    audio::Voice voice{source,0,0,48000,{{0,0,1}},nullptr,1};
    auto reference=voice;reference.mixer_track=2;reference.routes.front().gain=.5f;
    graph.voices={voice,reference};
    engine->prepare({48000,0,1,128,128,2},std::move(graph));
    // Keep plan handles alive until the renderer has joined both owners,
    // including when an assertion throws.
    std::shared_ptr<audio::AudioEngine::PreparedTransition> prepared,successor;
    audio::AheadRenderer renderer(engine,128,512);
    renderer.start();
    check(engine->metrics().mixed_anticipation,"PCM fixture requires mixed processing");
    check(engine->enqueue({audio::ControlKind::play}),"queue Play in mixed PCM fixture");
    std::array<float,128> out{};
    renderer.process(nullptr,out.data(),128);
    check(engine->state().playback==PlaybackState::playing,"mixed PCM fixture must be playing");
    check(engine->async_clip_transition_available(true,false),
          "PCM edit blocked during mixed Process Buffer playback");
    const auto pump=[&]{
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        const auto before=engine->state().sample;
        allocations=0;deallocations=0;probing=true;
        renderer.process(nullptr,out.data(),128);
        probing=false;
        check(!allocations.load()&&!deallocations.load(),"mixed PCM callback allocated/freed");
        check(engine->state().playback==PlaybackState::playing&&engine->state().sample==before+128,
              "mixed PCM interrupted transport");
        check(engine->metrics().mixed_anticipation,"PCM edit stopped the Process Buffer");
    };
    // Play itself invalidates the paused queue; establish steady playback
    // before measuring continuity through the edit.
    for(int i=0;i<8;++i)pump();
    const auto baseline=out.front();
    check(baseline>.1f&&std::all_of(out.begin(),out.end(),[&](float x){return std::abs(x-baseline)<1e-5f;}),"mixed PCM fixture did not produce steady audio");
    const auto reference_level=baseline/3.f;
    const auto stage=[&](const audio::Voice& edited){
        prepared=engine->prepare_voice_transition({edited,reference});
        check(bool(prepared),"prepare mixed PCM edit");
        const bool staged=engine->stage_transition(prepared);
        if(!staged)check(engine->cancel_transition(prepared),"rejected PCM plan must be cancellable");
        check(staged,"stage mixed PCM edit while playing");
    };
    const auto await=[&](float expected,float alternate){
        bool adopted=false;
        for(int i=0;i<64&&!adopted;++i){
            pump();
            check(std::all_of(out.begin(),out.end(),[&](float x){return std::abs(x-expected)<1e-5f||std::abs(x-alternate)<1e-5f;}),
                  "mixed PCM edit caused a gap or duplicate voice on an unrelated track");
            adopted=engine->acknowledge_transition(prepared);
        }
        check(adopted,"mixed PCM edit never acknowledged");
        pump();
        check(std::all_of(out.begin(),out.end(),[&](float x){return std::abs(x-expected)<1e-5f;}),
              "mixed PCM edit did not reach the heard output");
    };
    auto moved=voice;moved.start=24000;
    stage(moved);await(reference_level,baseline);
    // The heard-output assertion above verifies the move while both owners run.
    // stopped_graph() is intentionally unavailable until the renderer joins.
    stage(voice);await(baseline,reference_level); // restore original location
    // Moving between owners must not briefly double or drop the voice.
    auto deviceVoice=voice;deviceVoice.mixer_track=0;
    stage(deviceVoice);await(baseline,baseline);
    stage(voice);
    pump(); // first plan has been acquired, but its cutover is still ahead
    successor=engine->prepare_clip_transition(std::vector<audio::Voice>{deviceVoice,reference},{},prepared);
    check(bool(successor)&&engine->stage_transition(successor,prepared),"rapid PCM successor was rejected");
    await(baseline,baseline);
    prepared=successor;await(baseline,baseline);
    renderer.stop();
    const auto committed=engine->stopped_graph();
    check(committed.voices.size()==2&&committed.voices.front().mixer_track==0&&committed.voices.front().start==voice.start,
          "rapid PCM edit lost the latest mapping");
}
void midi_schedule_continuity(){
    using processing::MidiKind;
    audio::MidiPlayback lane, next;
    const audio::PlaybackMidiNote held{0,512,60,100,0};
    const audio::PlaybackMidiNote removed{0,512,62,100,0};
    const audio::PlaybackMidiEvent program{0,{0,MidiKind::program,0,4,0}};
    lane.prepare({held,removed},{{0,{0,MidiKind::cc,0,64,127}},program});
    processing::MidiBuffer events;
    check(lane.render(0,128,true,events),"initial MIDI block");
    next.prepare({held,{192,256,64,100,0}},{program});
    allocations=deallocations=0;
    probing=true;
    lane.swap_schedule(next,true,true);
    events.clear();
    const bool rendered=lane.render(128,128,true,events);
    probing=false;
    check(rendered&&allocations.load()==0&&deallocations.load()==0,"schedule adoption allocated or failed");
    check(events.size==3,"editing retriggered the unrelated held note");
    check(events.events[0]==processing::MidiEvent{0,MidiKind::note_off,0,62,0},"removed note not released");
    check(events.events[1]==processing::MidiEvent{0,MidiKind::cc,0,64,0},"removed sustain not reset");
    check(events.events[2]==processing::MidiEvent{64,MidiKind::note_on,0,64,100},"added note not scheduled");
}
void stopped_buffered_move(const std::filesystem::path& file) {
    Counts counts;
    Application app;
    app.new_project();
    app.import_wav(file);
    const auto clip=app.services().projects->state().project->clips.front();
    auto device=std::make_unique<Device>(counts,true);
    auto* fixture=device.get();
    app.connect(std::move(device),{0,48000,128,{}, {0,1},2,2048});
    const auto engine=app.engine();
    check(engine->metrics().anticipation_active,"stopped edit fixture requires active Process Buffer");
    check(engine->state().playback==PlaybackState::stopped,"stopped edit fixture started playing");
    const auto stops=counts.stops,starts=counts.starts;
    const auto move=[&](Sample expected) {
        std::array<float,256> output{};
        for(int block=0;block<24;++block) {
            fixture->pump(output.data());
            app.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(app.services().projects->state().project->clips.front().start==expected,"stopped clip edit did not update the project");
        check(counts.stops==stops&&counts.starts==starts,"stopped clip edit restarted the buffered device, interrupting the effect tail");
    };
    app.move_clip(clip.id,clip.track,1024);
    move(1024);
    check(app.undo(),"Undo stopped Move");
    move(0);
    check(app.redo(),"Redo stopped Move");
    move(1024);
    fixture->stop();
    check(engine->stopped_graph().voices.front().start==1024,"stopped clip edit did not publish PCM");
}
void application_edits(const std::filesystem::path& file,bool buffered){
    Counts counts;Application app;app.new_project();app.import_wav(file);
    const auto id=app.services().projects->state().project->clips.front().id,track=app.services().projects->state().project->clips.front().track;
    NativeInsert gain;gain.id=new_id();gain.kind=InsertKind::gain;gain.gain=.75f;app.set_inserts(track,{gain});
    audio::DeviceConfig config{0,48000,128,{}, {0,1}};if(buffered){config.processing_workers=2;config.process_buffer_frames=2048;}
    app.connect(std::make_unique<Device>(counts),config);std::array<float,256> out{};
    const auto original=app.engine()->stopped_graph().inserts.front();const auto generation=app.insert_generation();const auto stops=counts.stops;
    app.remove_clips({id});callback(*app.engine(),out);app.poll();check(app.engine()->stopped_graph().voices.empty(),"Delete left stale audio voice");
    check(app.history_preserves_plugins(false),"clip history closes unrelated plugins");check(app.undo(),"Undo Delete");callback(*app.engine(),out);app.poll();
    check(app.engine()->stopped_graph().voices.size()==1,"Undo lost audio voice");
    app.move_clip(id,track,128);callback(*app.engine(),out);app.poll();check(app.undo(),"Undo move");callback(*app.engine(),out);app.poll();
    app.trim_clip(id,0,24000);callback(*app.engine(),out);app.poll();check(app.undo(),"Undo trim");callback(*app.engine(),out);app.poll();
    (void)app.split_clip(id,24000);callback(*app.engine(),out);app.poll();check(app.engine()->stopped_graph().voices.size()==2,"Split voice mapping");check(app.undo(),"Undo split");callback(*app.engine(),out);app.poll();
    app.remove_clip(id);check(app.undo(),"rapid undo before callback");callback(*app.engine(),out);app.poll();check(app.engine()->stopped_graph().voices.size()==1,"rapid edit published stale voices");
    check(app.insert_generation()==generation&&app.engine()->stopped_graph().inserts.front()==original,"clip edit replaced/reset plugin instance");
    if(!buffered)check(counts.stops==stops,"ordinary clip edit stopped ASIO/device");
    else{
        const auto before=*app.services().projects->state().project;counts.fail=true;bool rejected=false;try{app.remove_clip(id);}catch(const std::exception&){rejected=true;}
        check(rejected&&*app.services().projects->state().project==before,"failed restart did not roll back project/history");
        check(app.engine()->stopped_graph().voices.size()==1&&app.engine()->stopped_graph().inserts.front()==original,"failed restart did not restore PCM/DSP");
    }
    app.play();callback(*app.engine(),out);check(std::abs(out[128])>.01,"edited playback silent");app.pause();callback(*app.engine(),out);app.poll();
    app.remove_clip(id); // intentionally no callback before timing preparation
    auto time=app.services().projects->state().project->time;time.tempos.front().bpm+=5;
    app.set_time_map(time);app.poll();
    check(app.engine()->stopped_graph().voices.empty()&&app.engine()->stopped_graph().click_time==time,"pending clip publication corrupted timing edit");
    check(app.undo()&&app.undo(),"Undo timing then pending clip edit");callback(*app.engine(),out);app.poll();
    app.remove_clip(id);callback(*app.engine(),out); // intentionally no poll/ack
    const auto channels=app.engine()->stopped_graph().mixer.size();
    (void)app.add_audio_track("Supersedes unacknowledged clip edit");app.poll();
    check(app.engine()->stopped_graph().mixer.size()==channels+1,"late voice acknowledgement restored stale routing");
    check(app.undo()&&app.undo(),"Undo channel then unacknowledged clip edit");callback(*app.engine(),out);app.poll();
    check(app.engine()->stopped_graph().voices.size()==1,"superseded edit history lost PCM");
    (void)app.add_audio_track("Unrelated empty channel");check(app.engine()->stopped_graph().inserts.front()==original,"adding empty channel recreated unrelated plugin");check(app.undo(),"Undo add channel");check(app.engine()->stopped_graph().inserts.front()==original,"channel history recreated unrelated plugin");
}
}
int main(){try{shared_state();voice_publication();publication_race();auto directory=std::filesystem::temp_directory_path()/("mrs-clip-response-"+mrs::new_id().value);std::filesystem::create_directory(directory);
    struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code e;std::filesystem::remove_all(path,e);}}cleanup{directory};
    auto file=directory/"fixture.wav";wav(file);stopped_buffered_move(file);application_edits(file,false);application_edits(file,true);clip_mute(file,directory);playback_edits(file);mixed_device_midi_edit();mixed_device_pcm_edit();midi_schedule_continuity();midi_move_stream_budget(directory);
    std::cout<<"PASS immutable opaque snapshots, value serialization, callback no alloc/free, PCM handoff/cancel, clip edits/Undo, plugin retention, queued Play, buffered restart rollback\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
