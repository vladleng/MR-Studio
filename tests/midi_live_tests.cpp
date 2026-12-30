#include "legacy_midi_snapshot.hpp"
#include <mrs/desktop.hpp>
#include <mrs/vst3.hpp>
#include <mrs/ahead_renderer.hpp>
#include <mrs/wav_resample.hpp>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>
#include <thread>
namespace {
thread_local bool probe{};std::atomic<unsigned> allocations{};
void check(bool value,const char* text){if(!value)throw std::runtime_error(text);}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)),#__VA_ARGS__)
using namespace mrs;using namespace mrs::processing;using namespace mrs::audio;using namespace mrs::desktop;
struct Directory {std::filesystem::path path=std::filesystem::temp_directory_path()/("mrs-midi-"+new_id().value);Directory(){std::filesystem::create_directory(path);}~Directory(){std::error_code ec;std::filesystem::remove_all(path,ec);}};
std::string utf8(const std::filesystem::path& p){auto s=p.u8string();return {s.begin(),s.end()};}
struct ManualDevice final:IAudioDevice {
    DevicePhase phase{DevicePhase::closed};
    bool fail_start{};
    std::vector<DeviceInfo> enumerate()override{return {{0,"Manual MIDI fixture",{"DI"}, {"L","R"},16,8192,128,1}};}
    void control_panel(int)override{}
    void open(const DeviceConfig&,std::shared_ptr<AudioEngine>)override{phase=DevicePhase::open;}
    void start()override{if(fail_start){fail_start=false;throw std::runtime_error("fixture start failure");}phase=DevicePhase::running;}void stop()override{phase=DevicePhase::stopped;}void close()noexcept override{phase=DevicePhase::closed;}
    DeviceStatus status()override{return {phase,48000};}
};
void decode(){
    ControlInbox inbox;
    MidiInputRoute route{"captain",0,2,true};
    MidiEvent cc{0,MidiKind::cc,2,11,0};
    inbox.receive(route,"other",cc);
    cc.channel=1;inbox.receive(route,"captain",cc);
    cc.channel=2;inbox.receive({"captain",0,-1},"captain",cc);
    CHECK(inbox.pending.empty());
    for(int i=0;i<10000;++i){cc.data2=i%128;inbox.receive(route,"captain",cc);}
    CHECK(inbox.pending.size()<=256&&inbox.pending.back().value==9999%128);
    route.channel=-1;cc.channel=8;cc.data1=7;cc.data2=127;inbox.receive(route,"captain",cc);
    cc.data2=0;inbox.receive(route,"captain",cc);
    CHECK(inbox.pending.back().value==0&&inbox.pending[inbox.pending.size()-2].value==127);
    MidiEvent e;CHECK(decode_midi_short(0x643C92,e)&&e.kind==MidiKind::note_on&&e.channel==2&&e.data1==60&&e.data2==100);CHECK(decode_midi_short(0x003C92,e)&&e.kind==MidiKind::note_off);CHECK(decode_midi_short(0x0040B0,e)&&e.kind==MidiKind::cc);CHECK(decode_midi_short(0x407FE0,e)&&e.kind==MidiKind::pitch_bend);CHECK(!decode_midi_short(0xF8,e));}
void model(){auto p=demo_project();Track t{new_id(),"Keys",TrackKind::instrument,{}};p.tracks.push_back(t);ProjectStore store{p};store.execute(SetMidiInput{t.id,"missing-port",3,true});CHECK(store.state().project->tracks.back().midi_channel==3);CHECK(store.undo()&&store.state().project->tracks.back().midi_input.empty());CHECK(store.redo());CHECK(deserialize(serialize(*store.state().project))==*store.state().project);
    auto old=without_midi_outputs(serialize(demo_project()));const std::string clipMidi="MIDI 0\nMIDIEVENTS 0\n";for(auto at=old.find(clipMidi);at!=std::string::npos;at=old.find(clipMidi))old.erase(at,clipMidi.size());const std::string line="\"\" -1 1\n";for(auto at=old.find(line);at!=std::string::npos;at=old.find(line))old.erase(at,line.size());old.replace(0,std::string("MRS_CORE_SNAPSHOT 14").size(),"MRS_CORE_SNAPSHOT 10");CHECK(deserialize(old)==demo_project());}
// A pedal on a device-owned insert must not flush another track's queued PCM.
void recorded_guitar_cc(const std::filesystem::path& fixture){
    Directory dir;
    const auto guitar=dir.path/"guitar.wav",backing=dir.path/"backing.wav";
    for(const auto& file:{guitar,backing}){
        CHECK(export_native_float_wav(file,48000,48000,[&](const auto& sink){
            std::vector<float> signal(96000);
            for(int i=0;i<48000;++i)signal[2*i+(file==backing)]=.25f;
            sink.write_stereo(signal);
            return OfflineRenderResult{true,48000,.25f};
        }).completed);
    }
    Application app;app.new_project(48000);app.import_wavs({guitar,backing});
    const auto tracks=app.services().projects->state().project->tracks;
    CHECK(tracks.size()==2);
    const auto id=tracks.front().id;
    const auto info=probe_vst3(utf8(fixture)).front();
    NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=info.path;
    fx.class_id=info.class_id;fx.plugin_name=info.name;
    app.set_inserts(id,{fx});
    const AutomationKey wah{TrackAutomationTarget::plugin,fx.id,100};
    TrackAutomationLane lane;lane.target=wah;lane.read=true;app.set_track_automation(id,lane);
    app.set_midi_control(id,{"captain",-1,{},{{"captain",0,13,wah}}});
    app.connect(std::make_unique<ManualDevice>(),{0,48000,256,{}, {0,1},8,512});
    app.play();
    const auto engine=app.engine();
    AheadRenderer renderer(engine,256,512);renderer.start();
    CHECK(engine->metrics().mixed_anticipation);
    std::array<float,512> out{};
    auto block=[&]{
        std::this_thread::sleep_for(std::chrono::milliseconds(6));
        probe=true;renderer.process(nullptr,out.data(),256);probe=false;
    };
    for(int i=0;i<4;++i)block();
    CHECK(out.back()>0&&out[510]>0);
    const auto reference=out.back();
    const auto initial=engine->metrics();
    const auto revision=engine->control_revision();
    allocations=0;
    int gaps=0;
    for(int i=0;i<32;++i){
        app.receive_control({"captain",0,13,16+3*i});
        block();
        for(int f=0;f<256;++f)if(std::abs(out[f*2+1]-reference)>1e-5f)++gaps;
    }
    const auto end=engine->metrics();
    const auto changes=engine->control_revision()-revision;
    renderer.stop();
    std::cout<<"Play CC13: damaged backing samples="<<gaps<<" revisions="<<changes
             <<" underruns="<<end.ahead_underruns-initial.ahead_underruns
             <<" invalidations="<<end.ahead_invalidations-initial.ahead_invalidations
             <<" allocations="<<allocations<<"\n";
    CHECK(!gaps&&!changes&&!allocations&&!end.processing_fault);
    CHECK(end.ahead_underruns==initial.ahead_underruns&&end.ahead_invalidations==initial.ahead_invalidations);
    CHECK(out[510]>reference*.8f);
}
void audio_control(const std::filesystem::path& fixture){
    Directory dir;
    const auto path=dir.path/"control-fx.vst3";
    std::filesystem::copy_file(fixture,path);
    const auto make=[](const auto& file){
        const auto info=probe_vst3(utf8(file)).front();
        NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=info.path;
        fx.class_id=info.class_id;fx.plugin_name=info.name;return fx;
    };
    const auto fx=make(path),plain=make(fixture);
    Application app;app.new_project();
    const auto id=app.add_audio_track("Guitar"),other=app.add_audio_track("Unaffected");
    app.set_inserts(id,{fx,plain});
    app.set_track_input(id,0);app.set_track_monitoring(id,true);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{0}, {0,1},1});
    const auto project=[&]{return app.services().projects->state().project;};
    const auto track=[&]{return *std::ranges::find(project()->tracks,id,&Track::id);};
    const auto before=track();
    CHECK(serialize(*project()).find("MIDI_CONTROL_1")==std::string::npos);
    CHECK(app.accepts_control_cc(id,fx.id)&&!app.accepts_control_cc(id,plain.id));
    const AutomationKey wah{TrackAutomationTarget::plugin,plain.id,100},native{TrackAutomationTarget::plugin,fx.id,100};
    const AutomationKey volume{TrackAutomationTarget::volume};
    TrackAutomationLane lane;lane.target=wah;lane.read=true;app.set_track_automation(id,lane);
    const auto dragRevision=app.services().projects->state().revision;
    app.set_automation_control(id,wah,.75f,false);
    CHECK(app.plugin_parameters(id,plain.id).front().initial==.75f);
    CHECK(app.services().projects->state().revision==dragRevision);
    app.set_automation_control(id,wah,.5f,true);
    app.set_midi_control(id,{"captain",2,{},{}});
    app.learn_track_automation(id,wah);
    app.receive_control({"wrong",2,11,127});app.receive_control({"captain",1,11,127});
    CHECK(app.learning_control(id,wah));
    app.receive_control({"captain",2,11,127});
    CHECK(!app.learning_control(id,wah));
    CHECK(app.automation_control_value(id,wah)==1&&app.automation_control_value(id,native)==1);
    std::array<float,128> input{};input.fill(.25f);
    std::array<float,256> out{};
    app.engine()->process(input.data(),out.data(),128);
    CHECK(out.back()>0);
    allocations=0;
    for(int i=0;i<1024;++i){
        app.receive_control({"captain",2,11,i%128});
        const auto start=std::chrono::steady_clock::now();
        probe=true;app.engine()->process(input.data(),out.data(),128);probe=false;
        const auto duration=std::chrono::steady_clock::now()-start;
        app.engine()->observe(std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count(),128,0);
        if(i%128==0)CHECK(out.back()==0);
        if(i%128==127)CHECK(out.back()>0);
    }
    const auto stats=app.engine()->metrics();
    CHECK(stats.measured_callbacks==1024&&allocations==0&&!stats.processing_fault&&!stats.invalid_blocks&&!stats.input_overflows&&!stats.output_underflows);
    std::cout<<"Audio CC callbacks="<<stats.callbacks<<" measured="<<stats.measured_callbacks
             <<" p99_load_percent="<<stats.p99_load_percent<<" max_ns="<<stats.max_callback_ns<<" deadline_misses="<<stats.deadline_misses
             <<" allocations="<<allocations<<"\n";
    app.learn_control(id,volume);app.receive_control({"captain",2,7,0});
    CHECK(track().control.bindings.size()==2&&track().input==before.input&&track().input_stereo==before.input_stereo);
    const auto revision=app.services().projects->state().revision;
    for(int i=0;i<128;++i)app.receive_control({"captain",2,7,i});
    CHECK(app.services().projects->state().revision==revision&&app.automation_write_value(id,volume)==16);
    CHECK(!app.automation_write_value(other,volume));
    const auto data=serialize(*project());CHECK(deserialize(data)==*project());
    auto invalid=*project();invalid.tracks.front().control.bindings.front().cc=128;
    bool rejected=false;try{invalid.validate();}catch(const std::exception&){rejected=true;}CHECK(rejected);
    app.receive_control({"captain",2,11,0});
    app.poll();app.engine()->process(input.data(),out.data(),128);
    CHECK(app.automation_control_value(id,wah)==0&&app.automation_control_value(id,native)==0);
    auto off=track().control;off.port.clear();app.set_midi_control(id,off);
    app.receive_control({"captain",2,11,127});CHECK(app.automation_control_value(id,wah)==0);
    CHECK(track().mix.gain==16&&app.undo()&&track().control.port=="captain");
    app.set_inserts(id,{plain,fx});app.receive_control({"captain",2,11,64});
    CHECK(std::abs(app.automation_control_value(id,wah)-64.f/127)<1e-6f);
    app.set_inserts(id,{fx});app.receive_control({"captain",2,11,127});
    CHECK(app.automation_control_value(id,native)==1);
    app.set_inserts(id,{});
    CHECK(track().control.effects.empty());
    app.set_inserts(id,{fx});
    CHECK(track().control.effects==std::vector<Id>{fx.id});
    app.rename_track(id,"Renamed guitar");
    const auto saved=track().control;
    const auto file=dir.path/"control.mrsproject";
    app.save_project(file);app.open_project(file);
    CHECK(track().control==saved&&track().name=="Renamed guitar");
    app.receive_control({"captain",2,7,0});CHECK(app.automation_write_value(id,volume)==0);
}
void engine(const std::filesystem::path& fixture){
    Directory dir;const auto plugin=dir.path/"instrument.vst3";std::filesystem::copy_file(fixture,plugin);
    auto info=probe_vst3(utf8(plugin)).front();NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=info.path;fx.class_id=info.class_id;fx.plugin_name=info.name;
    auto state=std::make_shared<const GraphState>(insert_graph(std::array{fx}));
    auto synth=std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},ProcessConfig{48000,2,128,128,true},hosted_factory);
    CHECK(!synth->anticipation_safe());RenderGraph graph;graph.mixer.resize(1);graph.live_midi={true};graph.inserts={synth};AudioEngine engine;engine.prepare({48000,0,2,128,128,1},graph);
    CHECK(!engine.anticipation_safe());CHECK(engine.processing_domains().channels[0].owner==ProcessingDomains::Owner::device);
    std::array<float,256> output{};const auto generation=engine.midi_generation();
    {
        ArrangerMidiInputRoute bass{0,{},DirectMidiDistribution::top_down,SmartVoicingSettings{}};
        bass.bass=true;bass.bass_record_degrees=true;bass.destinations[0]={0};bass.instance=new_id();bass.clip_playback=true;
        ArrangerMidiRouter router(engine);
        router.configure(std::array{bass});router.reset(generation,engine.midi_router_epoch());
        const LiveVoicingTimeline::Harmony altered{parse_chord_harmony("G7(b9,#11)"),{}};
        const LiveVoicingTimeline::Harmony plain{parse_chord_harmony("G7"),{}};
        const auto pump=[&]{
            allocations=0;probe=true;engine.process(nullptr,output.data(),128);probe=false;
            CHECK(allocations==0);
        };
        router.input(0,{0,MidiKind::note_on,0,37,127},0,altered);pump();
        CHECK(synth->take_output_note(fx.id)==32&&output.back()>0.49f);
        router.input(0,{0,MidiKind::note_off,0,37,0},0,plain);pump();
        CHECK(output.back()==0);
        // Open chromatic mode sounds the same key even without a chord alteration.
        router.input(0,{0,MidiKind::note_on,0,42,127},0,plain);pump();
        CHECK(synth->take_output_note(fx.id)==37&&output.back()>0.49f);
        router.input(0,{0,MidiKind::note_off,0,42,0},0,altered);pump();
        CHECK(output.back()==0);
        bass.bass_root_chromatic=true;
        bass.bass_minimum_pitch=28;
        router.configure(std::array{bass});
        const LiveVoicingTimeline::Harmony dm{parse_chord_harmony("Dm7"),{}};
        router.input(0,{0,MidiKind::note_on,0,28,127},0,dm);pump();
        CHECK(synth->take_output_note(fx.id)==42&&output.back()>0.49f);
        router.input(0,{0,MidiKind::note_off,0,28,0},0,plain);pump();
        CHECK(output.back()==0);
        bass.bass_root_chromatic=false;
        bass.bass_chromatic=false;
        router.configure(std::array{bass});
        router.input(0,{0,MidiKind::note_on,0,42,127},0,plain);pump();
        CHECK(output.back()==0&&synth->take_output_note(fx.id)==-1);
        router.input(0,{0,MidiKind::note_off,0,42,0},0,plain);
        router.input(0,{0,MidiKind::note_on,0,42,127},0,altered);pump();
        CHECK(synth->take_output_note(fx.id)==37&&output.back()>0.49f);
        CHECK(engine.enqueue({ControlKind::stop}));pump();pump();
        CHECK(output.back()==0);
    }
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}}));allocations=0;probe=true;engine.process(nullptr,output.data(),128);probe=false;CHECK(allocations==0&&output.back()>0.49f); // fixed PDC 7 frames, also plays while stopped
    CHECK(synth->take_output_note(fx.id)==60 && synth->take_output_note(fx.id)==-1);
    const auto activity=engine.live_note_activity(0);
    CHECK(activity!=0 && (activity&2047)==60 && engine.live_note_activity(0)==activity && engine.live_note_activity(1)==0);
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::cc,0,64,127}}));engine.process(nullptr,output.data(),128);
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_off,0,60,0}}));engine.process(nullptr,output.data(),128);CHECK(output.back()>0.49f);
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::pitch_bend,0,127,127}}));engine.process(nullptr,output.data(),128);CHECK(output.back()>0.74f);
    for(int i=0;i<64;++i)CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::cc,0,64,127}}));
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::cc,0,64,0}}));engine.process(nullptr,output.data(),128);CHECK(output.back()==0); // controller burst retains final sustain release
    engine.midi_panic();engine.process(nullptr,output.data(),128);CHECK(output.back()==0);
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,2,64,0}}));engine.process(nullptr,output.data(),128);CHECK(output.back()==0);
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}}));engine.process(nullptr,output.data(),128);CHECK(output.back()>0);
    MixerUpdate monitor;monitor.count=1;monitor.tracks[0]=graph.mixer[0];monitor.midi_monitor[0]=false;
    CHECK(engine.enqueue_mix(monitor));probe=true;engine.process(nullptr,output.data(),128);engine.process(nullptr,output.data(),128);probe=false;
    CHECK(allocations==0&&output.back()==0&&engine.midi_generation()==generation); // held note released; no reprepare
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}}));engine.process(nullptr,output.data(),128);CHECK(output.back()==0);
    monitor.midi_monitor[0]=true;CHECK(engine.enqueue_mix(monitor));engine.process(nullptr,output.data(),128);
    CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}}));engine.process(nullptr,output.data(),128);CHECK(output.back()>0);
    CHECK(engine.enqueue({ControlKind::stop}));engine.process(nullptr,output.data(),128);CHECK(output.back()==0);
    for(int i=0;i<1100;++i)(void)engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}});
    probe=true;engine.process(nullptr,output.data(),128);probe=false;CHECK(allocations==0&&engine.midi_dropped()>0&&output.back()==0);
    engine.prepare({48000,0,2,128,128,1},graph);CHECK(engine.enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}}));engine.process(nullptr,output.data(),128);CHECK(output.back()==0); // stale generation rejected
    for(auto frames:{17U,64U,128U}){CHECK(engine.enqueue_live_midi({engine.midi_generation(),0,{0,MidiKind::note_on,0,60,100}}));probe=true;engine.process(nullptr,output.data(),frames);probe=false;CHECK(allocations==0&&output[frames*2-1]>0);engine.midi_panic();engine.process(nullptr,output.data(),frames);}
    engine.prepare({48000,0,2,128},{});
    RenderGraph routed;routed.mixer.resize(2);routed.mixer[0].gain=.5f;routed.mixer[1].gain=.5f;routed.outputs={1,no_mixer_track};routed.buses={false,true};routed.live_midi={true,false};routed.inserts={synth,{}};
    engine.prepare({48000,0,2,128,128,1},routed);engine.midi_panic();engine.process(nullptr,output.data(),128);engine.enqueue_live_midi({engine.midi_generation(),0,{0,MidiKind::note_on,0,60,127}});engine.process(nullptr,output.data(),128);CHECK(std::abs(output.back()-.125f)<.0001f);engine.midi_panic();engine.process(nullptr,output.data(),128);CHECK(output.back()==0);engine.prepare({48000,0,2,128},{});routed.inserts.clear();
    for(auto workers:{2U,4U})for(auto window:{1024U,4096U}){
        auto shared=std::make_shared<AudioEngine>();auto mixed=graph;mixed.mixer.resize(2);mixed.live_midi={true,false};mixed.inserts={synth,{}};
        auto asset=std::make_shared<AudioData>(sine_fixture(48000,2,1024,440));std::fill(asset->samples.begin(),asset->samples.end(),0.f);
        mixed.voices={{asset,0,0,1024,{{0,0,1},{1,1,1}},{},1}};
        shared->prepare({48000,0,2,128,128,workers},mixed);AheadRenderer renderer(shared,128,window);renderer.start();CHECK(shared->metrics().mixed_anticipation&&!shared->metrics().processing_fault);
        shared->midi_panic();renderer.process(nullptr,output.data(),128);CHECK(shared->enqueue_live_midi({shared->midi_generation(),0,{0,MidiKind::note_on,0,60,127}}));
        probe=true;renderer.process(nullptr,output.data(),128);probe=false;CHECK(allocations==0&&output.back()>.49f);
        CHECK(shared->enqueue({ControlKind::play}));renderer.process(nullptr,output.data(),128);CHECK(output.back()>.49f);
        shared->midi_panic();renderer.process(nullptr,output.data(),128);CHECK(output.back()==0&&!shared->metrics().processing_fault);renderer.stop();
    }
    Application app;app.new_project();auto track=app.add_instrument_track("Keys");app.set_inserts(track,{fx});app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},1});
    app.set_midi_input(track,"missing-port",2,true);CHECK(app.services().projects->state().project->tracks.back().midi_channel==2);CHECK(app.undo());CHECK(app.redo());
    const auto insertGeneration=app.insert_generation(),midiGeneration=app.engine()->midi_generation();
    app.set_midi_input(track,"missing-port",2,false);app.set_track_armed(track,true);
    CHECK(app.services().projects->state().project->tracks.back().midi_monitor&&app.track_armed(track));
    app.set_track_armed(track,false);CHECK(app.services().projects->state().project->tracks.back().midi_monitor);
    app.set_midi_input(track,"missing-port",2,false);CHECK(app.undo()&&app.services().projects->state().project->tracks.back().midi_monitor);
    CHECK(app.redo()&&!app.services().projects->state().project->tracks.back().midi_monitor);
    CHECK(app.insert_generation()==insertGeneration&&app.engine()->midi_generation()==midiGeneration);
    app.set_midi_input(track,"missing-port",2,true);
    {
        const auto audio=app.add_audio_track("Arm transition");app.set_track_input(audio,-1);
        const auto beforeOrder=*app.services().projects->state().project;const auto orderGeneration=app.insert_generation();
        app.set_track_armed(track,true);const auto armed=app.track_armed(track);app.reorder_track(track,1);
        CHECK(app.insert_generation()==orderGeneration&&app.track_armed(track)==armed&&app.history_preserves_plugins(false));
        CHECK(app.services().projects->state().project->tracks.back()==beforeOrder.tracks.front());
        CHECK(app.engine()->enqueue_live_midi({app.engine()->midi_generation(),1,{0,MidiKind::note_on,0,60,127}}));app.engine()->process(nullptr,output.data(),128);CHECK(output.back()>0);
        CHECK(app.undo()&&app.insert_generation()==orderGeneration&&app.track_armed(track)==armed);app.engine()->process(nullptr,output.data(),128);CHECK(output.back()==0);
        CHECK(app.redo()&&app.insert_generation()==orderGeneration);CHECK(app.undo());app.set_track_armed(track,false);
        CHECK(app.engine()->enqueue_live_midi({app.engine()->midi_generation(),0,{0,MidiKind::note_on,0,60,127}}));
        app.engine()->process(nullptr,output.data(),128);CHECK(output.back()>0);
        const auto retainedGeneration=app.insert_generation();app.set_track_armed(audio,true);
        app.engine()->process(nullptr,output.data(),128);CHECK(output.back()==0&&app.insert_generation()==retainedGeneration);
        app.set_track_armed(audio,false);app.remove_track(audio);
    }
    const auto project=dir.path/"keys.mrsproject";app.save_project(project);app.open_project(project);const auto saved=app.services().projects->state().project->tracks.back();CHECK(saved.kind==TrackKind::instrument&&saved.midi_input=="missing-port"&&saved.inserts.front().class_id==fx.class_id&&!saved.inserts.front().component_state.empty());
    app.poll();for(int attempt=0;attempt<200&&!app.midi_status(track).starts_with("MIDI: missing");++attempt)std::this_thread::sleep_for(std::chrono::milliseconds(10));if(!app.midi_status(track).starts_with("MIDI: missing"))throw std::runtime_error(app.midi_status(track));app.disconnect();
    engine.prepare({48000,0,2,128},{});graph.inserts.clear();synth.reset();std::filesystem::remove(plugin);app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},1});CHECK(app.midi_status(track).find("Instrument unavailable:")==0);CHECK(app.services().projects->state().project->tracks.back().inserts.front().class_id==fx.class_id);
}
void create_instrument(const std::filesystem::path& fixture){
    Directory dir;const auto module=dir.path/"instrument.vst3";std::filesystem::copy_file(fixture,module);
    const auto midiEffect=dir.path/"midi-effect-instrument.vst3",noMidi=dir.path/"instrument-no-midi.vst3";std::filesystem::copy_file(fixture,midiEffect);std::filesystem::copy_file(fixture,noMidi);
    const auto info=probe_vst3(utf8(module)).front();NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=info.path;fx.class_id=info.class_id;fx.plugin_name=info.name;
    for(bool connected:{false,true}){
        Application app;app.new_project();const auto existing=app.add_audio_track("Existing");
        ManualDevice* device{};if(connected){auto backend=std::make_unique<ManualDevice>();device=backend.get();app.connect(std::move(backend),{0,48000,128,{}, {0,1},2});}
        const auto before=*app.services().projects->state().project;const auto revision=app.services().projects->state().revision;
        const auto id=app.add_instrument_track("Dropped keys",fx);const auto after=*app.services().projects->state().project;
        CHECK(after.tracks.size()==before.tracks.size()+1&&after.tracks.back().id==id&&after.tracks.back().kind==TrackKind::instrument&&after.tracks.back().inserts==std::vector<NativeInsert>{fx});
        CHECK(app.services().projects->state().revision==revision+1&&app.undo()&&*app.services().projects->state().project==before);
        // Failed create preserves the existing Redo and the running graph.
        for(int failure:{0,1,2,3,4}){auto bad=fx;if(failure==0)bad.plugin_path=utf8(dir.path/"missing.vst3");else if(failure==1)bad.class_id=std::string(32,'0');else if(failure==2)bad.plugin_path=utf8(fixture);else bad.plugin_path=utf8(failure==3?midiEffect:noMidi);
            const auto state=app.services().projects->state();bool rejected=false;try{app.add_instrument_track("Invalid",bad);}catch(const std::exception&){rejected=true;}
            CHECK(rejected&&*app.services().projects->state().project==before&&app.services().projects->state().revision==state.revision&&app.services().projects->state().can_redo);
            CHECK(!connected||app.audio_running());
        }
        if(device){device->fail_start=true;const auto state=app.services().projects->state();bool rejected=false;try{app.add_instrument_track("Restart failure",fx);}catch(const std::exception&){rejected=true;}CHECK(rejected&&*app.services().projects->state().project==before&&app.services().projects->state().revision==state.revision&&app.services().projects->state().can_redo&&app.audio_running());}
        CHECK(app.redo()&&*app.services().projects->state().project==after);
        if(connected){std::array<float,256> out{};app.engine()->process(nullptr,out.data(),128);CHECK(app.audition_note(id,60,127));for(int n=0;n<4;++n)app.engine()->process(nullptr,out.data(),128);CHECK(std::abs(out.back()-.25f)<.00001f); // fixture .5 through the existing foundation graph gain .5
            app.midi_panic();app.engine()->process(nullptr,out.data(),128);app.play();app.engine()->process(nullptr,out.data(),128);const auto state=app.services().projects->state();bool rejected=false;try{app.add_instrument_track("During playback",fx);}catch(const std::exception&){rejected=true;}CHECK(rejected&&app.services().projects->state().revision==state.revision);app.stop();app.engine()->process(nullptr,out.data(),128);}
        const auto file=dir.path/(connected?"connected.mrsproject":"disconnected.mrsproject");app.save_project(file);app.open_project(file);
        const auto restored=app.services().projects->state().project->tracks.back();CHECK(restored.id==id&&restored.inserts.front().class_id==fx.class_id&&restored.kind==TrackKind::instrument);
        CHECK(app.services().projects->state().project->tracks.front().id==existing);app.disconnect();
    }
}
}
void* operator new(std::size_t n){if(probe)++allocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc{};}void operator delete(void* p)noexcept{std::free(p);}void operator delete(void* p,std::size_t)noexcept{std::free(p);}
int main(int argc,char** argv){try{CHECK(argc==2);decode();model();recorded_guitar_cc(std::filesystem::path(argv[1]));audio_control(std::filesystem::path(argv[1]));create_instrument(std::filesystem::path(argv[1]));engine(std::filesystem::path(argv[1]));std::cout<<"PASS MIDI live\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
