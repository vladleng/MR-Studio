#include "legacy_midi_snapshot.hpp"
#include <mrs/desktop.hpp>
#include <mrs/musical.hpp>
#include <mrs/vst3.hpp>
#include <mrs/ahead_renderer.hpp>
#include <iostream>
#include <cmath>
#include <new>
#include <cstdlib>
#include <thread>
namespace {
using namespace mrs;using namespace mrs::audio;using namespace mrs::processing;using namespace mrs::desktop;
thread_local bool probe{};unsigned allocations{};
void check(bool value,const char* text){if(!value)throw std::runtime_error(text);}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)),#__VA_ARGS__)
template<class F>void rejects(F f){bool caught=false;try{f();}catch(const std::exception&){caught=true;}CHECK(caught);}
struct Directory{std::filesystem::path path=std::filesystem::temp_directory_path()/("mrs-midi-record-"+new_id().value);Directory(){std::filesystem::create_directory(path);}~Directory(){std::error_code e;std::filesystem::remove_all(path,e);}};
struct Device final:IAudioDevice {DevicePhase phase{DevicePhase::closed};bool fail_next_start{};std::vector<DeviceInfo> enumerate()override{return {{0,"Record fixture",{"Mic"},{"L","R"},16,8192,128,1}};}void control_panel(int)override{}void open(const DeviceConfig&,std::shared_ptr<AudioEngine>)override{phase=DevicePhase::open;}void start()override{if(fail_next_start){fail_next_start=false;throw std::runtime_error("test device start failure");}phase=DevicePhase::running;}void stop()override{phase=DevicePhase::stopped;}void close()noexcept override{phase=DevicePhase::closed;}DeviceStatus status()override{return {phase,48000};}};
void capture(){
 CHECK(midi_record_sample(48000,0,1000000000,900000000,48000)==43200);
 CHECK(midi_record_sample(100,80,1000000000,900000000,48000)==80);
 CHECK(midi_record_sample(100,0,1000000000,0,48000)==100);
 MidiRecorder recorder(4800);const Timeline time(TimeMap{},48000);
 recorder.capture(4800,{0,MidiKind::note_on,1,60,100});recorder.capture(9600,{0,MidiKind::cc,1,64,127});recorder.capture(12000,{0,MidiKind::pitch_bend,1,0,80});recorder.capture(14400,{0,MidiKind::note_off,1,60,0});recorder.capture(15000,{0,MidiKind::note_on,2,67,90});recorder.advance(24000);
 const auto clip=recorder.finish(time);CHECK(clip.notes.size()==2&&clip.events.size()==3);CHECK(clip.start==time.to_ticks(4800));CHECK(clip.notes[0].length==time.to_ticks(14400)-time.to_ticks(4800));CHECK(clip.notes[1].length==clip.length-clip.notes[1].start);CHECK(clip.events.back().data1==64&&clip.events.back().data2==0&&clip.events.back().start==clip.length);
 Project p;p.id=new_id();Track t;t.id=new_id();t.kind=TrackKind::instrument;t.name="Keys";p.tracks={t};Clip c;c.id=new_id();c.track=t.id;c.name="Take";c.midi=clip;p.clips={c};p.validate();CHECK(deserialize(serialize(p))==p);ProjectStore store(p);store.execute(DuplicateClip{c.id,new_id()});CHECK(store.state().project->clips[1].midi->events[0].id!=clip.events[0].id);CHECK(store.undo());
 auto old=without_midi_outputs(serialize(p));auto at=old.find("MIDIEVENTS ");const auto end=old.find("MARKERS",at);old.erase(at,end-at);old.replace(0,std::string("MRS_CORE_SNAPSHOT 14").size(),"MRS_CORE_SNAPSHOT 12");auto migrated=deserialize(old);CHECK(migrated.clips[0].midi->events.empty()&&migrated.clips[0].midi->notes==clip.notes);
 auto notes=compile_midi_clips(p,std::span<const Id>(&t.id,1));auto events=compile_midi_events(p,std::span<const Id>(&t.id,1));MidiPlayback playback;playback.prepare(notes[0],events[0]);MidiBuffer buffer;probe=true;CHECK(playback.render(13000,100,true,buffer));probe=false;CHECK(allocations==0);CHECK(std::any_of(buffer.view().begin(),buffer.view().end(),[](const auto& e){return e.kind==MidiKind::pitch_bend&&e.data2==80;}));buffer.clear();CHECK(playback.render(13100,100,false,buffer));CHECK(std::any_of(buffer.view().begin(),buffer.view().end(),[](const auto& e){return e.kind==MidiKind::cc&&e.data1==64&&e.data2==0;}));
 MidiRecorder source(0);
 RiffNoteHarmony captured{*parse_chord_harmony("Cm"),SmartVoicingKey{0,0x5AD},parse_chord_harmony("F7")};
 probe=true;source.capture(0,{0,MidiKind::note_on,0,48,100},captured);source.capture(240,{0,MidiKind::note_off,0,48,0});
 source.capture(300,{0,MidiKind::note_on,0,52,80});source.capture(540,{0,MidiKind::note_off,0,52,0});
 source.capture(600,{0,MidiKind::note_on,0,26,70},{},true);source.capture(840,{0,MidiKind::note_off,0,26,0});
 source.advance(960);probe=false;CHECK(allocations==0);
 const auto roles=source.finish(time);CHECK(roles.notes.size()==3&&roles.notes[0].riff_source==captured&&!roles.notes[0].riff_literal&&roles.notes[1].riff_literal&&roles.notes[2].service&&!roles.notes[2].riff_literal);
 MidiRecorder dense(0);for(std::size_t i=0;i<MidiRecorder::capacity+1;++i)dense.capture(static_cast<Sample>(i),{0,MidiKind::cc,0,1,1});CHECK(dense.fault());
}
void temporary_cc_learn(){
 TemporaryCcMapping map{2,MidiAutomationKey{2,3,11}};
 CHECK(!map.accept("portA",{0,MidiKind::note_on,0,60,100}));CHECK(!map.learned());
 CHECK(map.accept("portA",{0,MidiKind::cc,0,1,71})&&map.learned());
 CHECK(!map.accept("portB",{0,MidiKind::cc,0,1,71}));CHECK(!map.accept("portA",{0,MidiKind::cc,1,1,71}));CHECK(!map.accept("portA",{0,MidiKind::cc,0,11,71}));
 const auto remapped=map.remap({0,MidiKind::cc,0,1,71});CHECK(remapped.kind==MidiKind::cc&&remapped.channel==3&&remapped.data1==11&&remapped.data2==71);
 map.output=MidiAutomationKey{5,0,0};const auto bend=map.remap({0,MidiKind::cc,0,1,127});CHECK(bend.kind==MidiKind::pitch_bend&&bend.data1==127&&bend.data2==127);
}
void controller_punch(){
 const Timeline time(TimeMap{},48000);
 const MidiAutomationKey key{2,0,1};
 const auto mk=[&](MidiControllerWriteMode mode){return MidiControllerWriteSpec{new_id(),key,mode,0,96000,48000,{0,MidiKind::cc,0,1,20}};};
 MidiClip clip;clip.length=4*ppq;clip.notes={{new_id(),0,ppq,60,90,0}};
 const MidiChannelEvent original1{new_id(),0,2,0,1,20},original2{new_id(),2*ppq,2,0,1,80},other{new_id(),ppq,2,0,11,45};
 clip.events={original1,other,original2};const auto original=clip;
 MidiRecorder touch(0,0,100,{}, {},mk(MidiControllerWriteMode::touch));
 allocations=0;probe=true;touch.capture(1000,{0,MidiKind::note_on,0,70,100});touch.capture(1000,{0,MidiKind::cc,0,11,88});
 touch.capture(2400,{0,MidiKind::cc,0,1,100});touch.capture(4800,{0,MidiKind::cc,0,1,110});touch.capture(24000,{0,MidiKind::cc,0,1,50});touch.advance(36000);probe=false;
 CHECK(!allocations&&!touch.fault());CHECK(!touch.controller_active(36000));
 const auto punches=touch.controller_punches(time);CHECK(punches.size()==2);CHECK(punches.front().events.front().data2==100);
 apply_midi_controller_punches(clip,key,punches);
 CHECK(clip.notes==original.notes&&clip.start==original.start&&clip.length==original.length);
 CHECK(std::ranges::find(clip.events,other)!=clip.events.end());CHECK(std::ranges::find(clip.events,original2)!=clip.events.end());
 CHECK(std::ranges::any_of(clip.events,[](const auto& e){return e.kind==2&&e.data1==1&&e.data2==110;}));
 MidiRecorder latch(0,0,100,{}, {},mk(MidiControllerWriteMode::latch));latch.capture(2400,{0,MidiKind::cc,0,1,92});latch.advance(36000);
 CHECK(latch.controller_active(35000));CHECK(latch.controller_punches(time).size()==1);
 MidiRecorder write(0,0,100,{}, {},mk(MidiControllerWriteMode::write));write.advance(24000);CHECK(write.controller_active(0));CHECK(write.controller_punches(time).front().events.front().data2==20);
 MidiRecorder loop(0,0,100,{},LoopRange{0,24000},mk(MidiControllerWriteMode::latch));
 loop.capture(2400,{0,MidiKind::cc,0,1,34});loop.capture(26400,{0,MidiKind::cc,0,1,95});loop.advance(48000);
 auto loopClip=original;apply_midi_controller_punches(loopClip,key,loop.controller_punches(time));CHECK(midi_controller_at(loopClip,key,time.to_ticks(2400)).data2==95);CHECK(loopClip.notes==original.notes);
 MidiPlayback playback;playback.prepare({{0,24000,60,90,0}},{{0,{0,MidiKind::cc,0,1,20}},{3000,{0,MidiKind::cc,0,1,30}},{3000,{0,MidiKind::cc,0,11,45}}});
 MidiBuffer buffer;CHECK(playback.render(0,128,true,buffer));buffer.clear();
 MidiRecorder sensor(0,0,100,{}, {},mk(MidiControllerWriteMode::touch));sensor.capture(3000,{0,MidiKind::cc,0,1,99});allocations=0;probe=true;CHECK(playback.render(3000,128,true,buffer,false,false,&sensor,3000));probe=false;CHECK(!allocations);
 CHECK(std::ranges::none_of(buffer.view(),[](const auto& e){return e.kind==MidiKind::cc&&e.data1==1&&e.data2!=99;}));
 CHECK(std::ranges::any_of(buffer.view(),[](const auto& e){return e.kind==MidiKind::cc&&e.data1==11;}));
}
void preview(){MidiRecorder recorder(0);std::atomic<bool> done{};std::thread producer([&]{for(int i=0;i<2000;++i){recorder.capture(i*24,{0,MidiKind::note_on,0,60,100});recorder.capture(i*24+12,{0,MidiKind::note_off,0,60,0});recorder.advance(i*24+24);}done.store(true,std::memory_order_release);});bool valid=true;do{const auto take=recorder.preview(Timeline(TimeMap{},48000));valid=valid&&take.notes.size()<=2000&&std::all_of(take.notes.begin(),take.notes.end(),[](const auto& n){return n.pitch==60&&n.velocity==100&&n.length>0;});}while(!done.load(std::memory_order_acquire));producer.join();CHECK(valid);const auto before=recorder.preview(Timeline(TimeMap{},48000)),after=recorder.finish(Timeline(TimeMap{},48000));CHECK(before.notes.size()==after.notes.size()&&before.length==after.length);}
void ordering(){
 MidiPlayback playback;playback.prepare({},{{0,{0,MidiKind::cc,0,1,100}},{100,{0,MidiKind::pitch_bend,0,0,70}}});MidiBuffer buffer;buffer.push({0,MidiKind::note_on,0,60,100});buffer.push({0,MidiKind::note_off,0,60,0});CHECK(playback.render(0,64,true,buffer));CHECK(buffer.events[0].kind==MidiKind::note_on&&buffer.events[1].kind==MidiKind::note_off);for(const auto& e:buffer.view())CHECK(e.offset<64);
 std::vector<PlaybackMidiEvent> burst;for(int i=0;i<300;++i)burst.push_back({0,{0,MidiKind::cc,0,1,static_cast<std::uint8_t>(i%128)}});burst.push_back({129,{0,MidiKind::cc,0,1,55}});playback.prepare({},burst);buffer.clear();CHECK(!playback.render(0,128,true,buffer));buffer.clear();CHECK(playback.render(128,128,true,buffer));CHECK(buffer.size==1&&buffer.events[0].offset==1&&buffer.events[0].data2==55);
 Project p;p.id=new_id();Track t;t.id=new_id();t.kind=TrackKind::instrument;t.name="Trim";p.tracks={t};Clip c;c.id=new_id();c.track=t.id;c.name="Controls";c.midi=MidiClip{};c.midi->source_offset=ppq;c.midi->events={{new_id(),0,2,0,64,127},{new_id(),ppq,2,0,64,0}};p.clips={c};p.validate();const auto controls=compile_midi_events(p,std::span<const Id>(&t.id,1));playback.prepare({},controls[0]);buffer.clear();CHECK(playback.render(0,128,true,buffer));int sustain=-1;for(const auto& e:buffer.view())if(e.kind==MidiKind::cc&&e.data1==64)sustain=e.data2;CHECK(sustain==0);
}
void transitions(){
 for(const unsigned workers:{1U,2U,4U}){auto engine=std::make_shared<AudioEngine>();auto recorder=std::make_shared<MidiRecorder>(0);RenderGraph graph;graph.mixer.resize(2);graph.live_midi={true,false};graph.midi_recordings={{0,recorder}};graph.outputs={no_mixer_track,no_mixer_track};auto data=std::make_shared<AudioData>(sine_fixture(48000,2,2048,440));graph.voices={{data,0,0,2048,{{0,0,1},{1,1,1}},{},1}};engine->prepare({48000,0,2,128,17,workers},graph);AheadRenderer ahead(engine,128,1024);ahead.start();engine->enqueue({ControlKind::play});engine->enqueue_live_midi({engine->midi_generation()-1,0,{0,MidiKind::note_on,0,10,100}});engine->enqueue_live_midi({engine->midi_generation(),0,{0,MidiKind::note_on,0,60,100}});std::array<float,256> out{};probe=true;ahead.process(nullptr,out.data(),128);probe=false;CHECK(allocations==0);engine->midi_input_lost();ahead.process(nullptr,out.data(),128);ahead.stop();CHECK(recorder->fault());const auto take=recorder->finish(Timeline(TimeMap{},48000));CHECK(take.notes.size()==1&&take.notes[0].pitch==60&&take.notes[0].length>0);}
 MidiRecorder cut(0);cut.capture(0,{0,MidiKind::note_on,0,60,100});cut.capture(100,{0,MidiKind::cc,0,64,127});cut.cut(24000);cut.advance(48000);const auto result=cut.finish(Timeline(TimeMap{},48000));CHECK(result.notes.front().length==ppq&&result.events.back().data2==0&&result.events.back().start==ppq);
 MidiRecorder instant(0);instant.capture(0,{0,MidiKind::note_on,0,60,100});instant.capture(0,{0,MidiKind::note_off,0,60,0});instant.advance(128);CHECK(instant.finish(Timeline(TimeMap{},48000)).notes.empty());
}
void precount_poll(){
 for(const unsigned bars:{1U,2U})for(const bool cancel:{false,true}){
  Directory dir;Application app;app.new_project();const auto keys=app.add_instrument_track("Count poll");app.set_midi_input(keys,"fixture:unavailable",-1,false);app.set_track_armed(keys,true);
  app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1}});std::array<float,256> output{};app.seek(192000);app.engine()->process(nullptr,output.data(),128);auto click=app.click_settings();click.count_bars=bars;app.set_click_settings(click);app.start_recording(dir.path/"unused.wav");
  for(unsigned block=0;block<bars*750;++block){app.engine()->process(nullptr,output.data(),128);app.poll();CHECK(app.recording());if(cancel&&block==bars*750-2){CHECK(app.engine()->enqueue({ControlKind::pause}));app.engine()->process(nullptr,output.data(),128);app.poll();CHECK(!app.recording()&&app.services().projects->state().project->clips.empty());break;}}
  if(!cancel){CHECK(app.engine()->state().playback==PlaybackState::playing);CHECK(app.engine()->enqueue_live_midi({app.engine()->midi_generation(),0,{0,MidiKind::note_on,0,60,100}}));app.engine()->process(nullptr,output.data(),128);app.poll();CHECK(app.recording());CHECK(app.engine()->enqueue({ControlKind::pause}));app.engine()->process(nullptr,output.data(),128);app.poll();CHECK(!app.recording()&&app.services().projects->state().project->clips.size()==1);}
  app.disconnect();
 }
}
void prerecord(){
 Directory dir;Application app;app.new_project();const auto keys=app.add_instrument_track("Early keys");app.set_midi_input(keys,"fixture:unavailable",-1,false);app.set_track_armed(keys,true);
 const auto audio=app.add_audio_track("Early raw");app.set_track_input(audio,0);app.set_track_armed(audio,true);
 app.connect(std::make_unique<Device>(),{0,48000,128,{0},{0,1}});std::array<float,128> input;input.fill(.125f);std::array<float,256> output{};
 app.seek(192000);app.engine()->process(input.data(),output.data(),128);auto click=app.click_settings();click.count_bars=1;app.set_click_settings(click);
 app.start_recording(dir.path/"early.wav");const auto generation=app.engine()->midi_generation();
 for(int block=0;block<750;++block){if(block==100)CHECK(app.engine()->enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,100}}));probe=true;app.engine()->process(input.data(),output.data(),128);probe=false;CHECK(allocations==0);app.poll();CHECK(app.recording());}
 CHECK(app.engine()->state().sample==192000&&app.engine()->state().count_remaining==0);CHECK(app.recording_start()==192000);
 app.engine()->process(input.data(),output.data(),128);CHECK(app.engine()->enqueue_live_midi({generation,0,{0,MidiKind::note_off,0,60,0}}));app.engine()->process(input.data(),output.data(),128);
 CHECK(app.audio_recording_preview().front().clip.start==192000&&app.audio_recording_preview().front().clip.source_offset==96000);
 CHECK(app.stop_recording());const auto recorded=*app.services().projects->state().project;CHECK(recorded.clips.size()==2);
 const auto midi=std::find_if(recorded.clips.begin(),recorded.clips.end(),[](const auto& c){return c.midi.has_value();});const auto raw=std::find_if(recorded.clips.begin(),recorded.clips.end(),[](const auto& c){return !c.midi;});
 CHECK(raw->start==192000&&raw->source_offset==96000&&raw->length==256);CHECK(midi->midi->start==8*ppq&&midi->midi->source_offset==4*ppq&&midi->midi->notes.size()==1);CHECK(midi->midi->notes.front().start<midi->midi->source_offset);
 const auto wave=open_wav(dir.path/"early.wav");CHECK(wave.frames()==96256&&wave.samples.front()==.125f&&wave.samples.back()==.125f);
 CHECK(app.undo()&&app.services().projects->state().project->clips.empty());CHECK(app.redo()&&*app.services().projects->state().project==recorded);CHECK(deserialize(serialize(recorded))==recorded);
 app.services().projects->execute(TrimMidiClip{midi->id,4*ppq,midi->midi->start+midi->midi->length});CHECK(app.services().projects->state().project->clips.back().midi->source_offset==0);
 app.undo();const auto file=dir.path/"early.mrsproject";app.save_project(file);app.open_project(file);const auto loaded=app.services().projects->state().project;const auto restored=std::find_if(loaded->clips.begin(),loaded->clips.end(),[](const auto& c){return c.midi.has_value();});CHECK(restored!=loaded->clips.end()&&restored->midi==midi->midi);
 app.set_track_armed(keys,true);app.set_track_armed(audio,true);app.connect(std::make_unique<Device>(),{0,48000,128,{0},{0,1}});app.seek(192000);app.engine()->process(input.data(),output.data(),128);const auto clips_before=loaded->clips.size();app.start_recording(dir.path/"cancel.wav");app.engine()->process(input.data(),output.data(),128);CHECK(!app.stop_recording()&&app.services().projects->state().project->clips.size()==clips_before);
 app.seek(0);app.engine()->process(input.data(),output.data(),128);app.start_recording(dir.path/"zero.wav");for(int block=0;block<751;++block)app.engine()->process(input.data(),output.data(),128);CHECK(app.stop_recording());const auto zero=app.services().projects->state().project->clips.back();CHECK(!zero.midi&&zero.start==0&&zero.source_offset==0&&zero.length==128);
 app.disconnect();
}
void bass_take(const NativeInsert& fx,int strings,bool chromatic){
    Directory dir;
    Application app;
    app.new_project(48000);
    const auto track=app.add_instrument_track("Bass");
    app.set_inserts(track,{fx});
    app.select_smart_voicing_main(track,track);
    auto mode=app.snapshot().project.smart_arrangers.front();
    mode.type=SmartArrangerType::bass;
    mode.bass_strings=strings;
    mode.bass_root_chromatic=chromatic;
    mode.bass_tessitura=24; // C1 anchor keeps the progression in one register.
    app.set_smart_arranger(mode);
    app.add_chord("Cmaj7",0,ppq);
    app.add_chord("Dm7",ppq,2*ppq);
    app.add_chord("E7",2*ppq,3*ppq);
    CHECK(app.snapshot().project.clips.empty()&&!app.bass_record_degrees(mode.id));
    app.set_bass_record_degrees(mode.id,true);
    app.set_midi_input(track,"fixture:bass",-1,true);
    app.set_track_armed(track,true);
    auto click=app.click_settings();click.count_bars=0;app.set_click_settings(click);
    app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1}});
    app.start_recording({});
    const auto engine=app.engine();
    std::array<float,256> out{};
    const auto pump=[&]{allocations=0;probe=true;engine->process(nullptr,out.data(),128);probe=false;CHECK(!allocations);};
    pump();
    const auto epoch=engine->midi_router_epoch();
    ArrangerMidiRouter router(*engine);
    ArrangerMidiInputRoute route{0,{},DirectMidiDistribution::top_down,mode.settings};
    route.bass=true;route.recording=true;route.destinations[0]={0};
    route.bass_minimum_pitch=-1;
    route.bass_tessitura=mode.bass_tessitura;
    route.bass_root_chromatic=mode.bass_root_chromatic;
    route.bass_record_degrees=app.bass_record_degrees(mode.id);
    route.articulation_keys=app.instrument_articulation_keys(track);
    CHECK(route.articulation_keys[0].count()==3&&route.articulation_keys[0][15]&&route.articulation_keys[1].none());
    router.configure(std::array{route});router.reset(engine->midi_generation(),epoch);
    const auto project=app.snapshot().project;
    const LiveVoicingTimeline harmony(project);
    const Timeline time(project.time,48000);
    const auto toggle=[&](bool enabled){
        app.set_bass_record_degrees(mode.id,enabled);
        route.bass_record_degrees=app.bass_record_degrees(mode.id);
        CHECK(route.bass_record_degrees==enabled&&router.update_melody_settings(std::array{route}));
        CHECK(engine->midi_router_epoch()==epoch);
    };
    std::vector<MidiNote> expected;
    const auto strike=[&](std::uint8_t key,int pitch,bool change=false){
        const auto start=engine->state().sample;
        const bool service=route.articulation_keys[0][key];
        const auto sourceContext=arranger_harmony_at(project,time.to_ticks(start),app.prelisten_ticks(track));
        std::optional<RiffNoteHarmony> source;
        if(route.bass_record_degrees&&!service&&sourceContext.chord)
            source=RiffNoteHarmony{*sourceContext.chord,mode.settings.key?mode.settings.key:sourceContext.key,sourceContext.next};
        router.input(0,{0,MidiKind::note_on,0,key,95},0,harmony.at(start),start);
        pump();
        const int monitored=app.take_instrument_output_note(track);
        std::cout<<"Bass sample="<<start<<" input="<<int(key)<<" monitor="<<monitored<<" expected="<<pitch<<'\n';
        CHECK(monitored==pitch);
        if(change)toggle(false);
        const auto end=engine->state().sample;
        router.input(0,{0,MidiKind::note_off,0,key,0},0,harmony.at(end),end);
        pump();pump();
        CHECK(std::abs(out.back())<.01f);
        expected.push_back({new_id(),time.to_ticks(start),time.to_ticks(end)-time.to_ticks(start),pitch,95,0,service,!source&&!service,source});
    };
    strike(36,36);
    if(!chromatic){
        CHECK(app.track_prelisten(track)==0.);
        for(int division:{32,16,8,4}){
            app.set_track_prelisten(track,0.,division);
            CHECK(app.prelisten_ticks(track)==4.*ppq/division);
            app.set_track_prelisten(track,25.);
            CHECK(app.prelisten_ticks(track)==5.*ppq/division);
        }
        app.set_track_prelisten(track,25.,prelisten_off);
        CHECK(app.prelisten_ticks(track)==0.);
        app.set_track_prelisten(track,25.,16);
        route.prepare_prelisten(project,app.prelisten_ticks(track));
        CHECK(router.update_melody_settings(std::array{route}));
        CHECK(prelisten_harmony(project,ppq*3/4-1,ppq/4.)->root==0);
        CHECK(prelisten_harmony(project,ppq*3/4,ppq/4.)->root==2);
        CHECK(prelisten_harmony(project,ppq*3/4,ppq/8.)->root==0);
        for(int i=0;i<150;++i)pump();
        CHECK(engine->state().sample<time.to_samples(ppq));
        strike(36,38);
        app.set_track_prelisten(track,0.,32);
        route.prepare_prelisten(project,app.prelisten_ticks(track));
        CHECK(router.update_melody_settings(std::array{route}));
        strike(36,36);
        for(int i=0;i<29;++i)pump();
    }else for(int i=0;i<185;++i)pump();
    if(chromatic){
        const int root=26;
        for(int i=0;i<12;++i)strike(static_cast<std::uint8_t>(24+i),root+i);
        for(int i=0;i<152;++i)pump();
    }else{
        strike(36,38);
        for(int i=0;i<185;++i)pump();
    }
    strike(12,12);strike(13,13);
    CHECK(app.bass_record_degrees(mode.id));
    strike(36,40,true);
    strike(36,36);
    toggle(true);
    const auto preview=app.midi_recording_preview();
    CHECK(preview.size()==1&&!preview.front().smart_arranger_enabled&&preview.front().midi->notes.size()==expected.size());
    CHECK(!preview.front().midi->source_chords.empty());
    CHECK(app.stop_recording());
    const auto take=app.snapshot().project.clips.front();
    CHECK(!take.smart_arranger_enabled&&!take.midi->bass_degree_source&&take.midi->notes.size()==expected.size());
    CHECK(!take.midi->source_chords.empty()&&!take.midi->riff_adapt_enabled);
    CHECK(take.midi->notes.back().riff_literal&&!take.midi->notes.back().riff_source);
    for(std::size_t i=0;i<expected.size();++i){
        expected[i].id=take.midi->notes[i].id;
        CHECK(take.midi->notes[i]==expected[i]);
    }
    app.set_bass_record_degrees(mode.id,false);
    app.remove_chords(project.chords);
    app.add_chord("G7",0,3*ppq);
    CHECK(app.snapshot().project.clips.front()==take);
    const auto playback=engine->stopped_graph().midi_notes.front();
    CHECK(playback.size()==expected.size());
    for(std::size_t i=0;i<expected.size();++i)CHECK(playback[i].pitch==expected[i].pitch);
    if(chromatic){
        app.set_clip_smart_arranger_enabled(take.id,true);
        const auto mapped=engine->stopped_graph().midi_notes.front();
        CHECK(mapped.size()==expected.size());
        for(std::size_t i=0;i<expected.size();++i)
            if(expected[i].pitch==12||expected[i].pitch==13)CHECK(mapped[i].pitch==expected[i].pitch);
        CHECK(app.undo());
    }
    expected.back().pitch=45;
    app.set_midi_notes(take.id,expected);
    const auto file=dir.path/"bass.mrsproject";
    app.save_project(file);app.open_project(file);
    CHECK(app.snapshot().project.clips.front().midi->notes==expected);
    CHECK(!app.snapshot().project.clips.front().smart_arranger_enabled);
    if(chromatic){
        app.set_clip_smart_arranger_enabled(take.id,true);
        const auto mappedFile=dir.path/"mapped.mrsproject";
        app.save_project(mappedFile);app.open_project(mappedFile);
        app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1}});
        const auto reopened=app.engine()->stopped_graph().midi_notes.front();
        CHECK(reopened.size()==expected.size());
        for(std::size_t i=0;i<expected.size();++i)
            if(expected[i].pitch==12||expected[i].pitch==13)CHECK(reopened[i].pitch==expected[i].pitch);
    }
}
// The saved bass case has many split/trimmed clips with retained source notes.
// This fixture uses the same aggregate budget, without any user MIDI data.
void add_capacity_fixture(Application& app,const Id& track,std::span<const int> sizes,bool with_controls,bool articulation){
    Tick start=0;
    for(const int size:sizes){
        Clip clip;clip.id=new_id();clip.track=track;clip.name="Trimmed fixture";
        clip.midi=MidiClip{start,8*ppq,0,{}};
        for(int i=0;i<size;++i)clip.midi->notes.push_back({new_id(),100*i,40,40,100,0});
        if(with_controls)for(int cc=1;cc<=11;++cc)
            clip.midi->events.push_back({new_id(),cc,2,0,cc,64});
        if(articulation&&start==0)clip.midi->articulations.push_back({0,ppq,"finger",0,0});
        app.services().projects->execute(AddMidiClip{clip});
        start+=8*ppq;
    }
}
void recording_capacity(const NativeInsert& fx){
    const std::array<int,10> bass_sizes{897,897,114,895,897,897,897,897,9,897};
    const std::array<int,2> drum_sizes{1300,1281};
    for(bool existing:{true,false})for(bool articulation:{false,true})for(bool arranger:{false,true}){
        Application app;app.new_project(48000);
        const auto bass=app.add_instrument_track("Bass"),drums=app.add_instrument_track("Drums");
        app.set_inserts(bass,{fx});
        if(articulation)app.set_articulation_map(bass,ArticulationMap{"Bass","finger",10,30,
            {{"finger","Finger",0x436784,12,100,0,false},{"slide","Slide",0x9a3487,13,100,0,true}}});
        app.set_track_midi_drum_mode(drums,true);
        app.set_midi_input(bass,"fixture:bass",-1,true);
        app.set_midi_input(drums,"fixture:drums",-1,true);
        if(existing){
            add_capacity_fixture(app,bass,bass_sizes,true,articulation);
            add_capacity_fixture(app,drums,drum_sizes,false,false);
            auto time=app.snapshot().project.time;
            time.tempos={{0,120},{4*ppq,156}};time.meters={{1,4,4},{3,3,4}};
            app.set_time_map(time);
            auto keys=app.snapshot().project.keys;
            app.set_keys(keys,{{1,ProjectKey{6,ProjectMode::minor}},{4,ProjectKey{9,ProjectMode::minor}}});
        }
        if(arranger){
            app.select_smart_voicing_main(bass,bass);
            auto mode=app.snapshot().project.smart_arrangers.front();mode.type=SmartArrangerType::bass;
            mode.bass_strings=4;mode.bass_tessitura=24;
            app.set_smart_arranger(mode);app.add_chord("C",0,4*ppq);
        }
        auto click=app.click_settings();click.count_bars=0;app.set_click_settings(click);
        app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1}});
        std::array<float,256> out{};
        const auto pump=[&]{allocations=0;probe=true;app.engine()->process(nullptr,out.data(),128);probe=false;CHECK(!allocations);};
        const auto record=[&](const Id& id,std::size_t channel,int pitch){
            const auto prior=app.snapshot().project;
            app.set_track_armed(id,true);
            const Timeline time(prior.time,48000);
            app.seek(time.to_samples(existing?82*ppq:2*ppq));pump();
            app.start_recording({});CHECK(app.recording()&&app.audio_running());pump();
            const auto generation=app.engine()->midi_generation();
            CHECK(app.engine()->enqueue_live_midi({generation,channel,{0,MidiKind::note_on,0,static_cast<std::uint8_t>(pitch),100}}));pump();
            CHECK(app.engine()->enqueue_live_midi({generation,channel,{0,MidiKind::note_off,0,static_cast<std::uint8_t>(pitch),0}}));pump();
            CHECK(app.stop_recording()&&app.audio_running());
            const auto result=app.snapshot().project;
            CHECK(result.clips.size()==prior.clips.size()+1);
            const auto& take=result.clips.back();CHECK(take.track==id&&take.midi&&take.midi->notes.size()==1&&take.midi->notes[0].pitch==pitch);
            CHECK(std::equal(prior.clips.begin(),prior.clips.end(),result.clips.begin()));
            app.set_track_armed(id,false);
        };
        std::cout<<"record capacity existing="<<existing<<" articulations="<<articulation<<" arranger="<<arranger<<std::endl;
        record(drums,1,36);record(bass,0,43);
        app.disconnect();
    }
}
void recording_preparation_failure(){
    Directory dir;
    Application app;app.new_project();
    const auto bass=app.add_instrument_track("Bass");
    const auto audio=app.add_audio_track("Audio");
    app.set_midi_input(bass,"fixture:bass",-1,true);
    const std::array<int,1> full{static_cast<int>(max_project_midi_notes)};
    add_capacity_fixture(app,bass,full,false,false);
    app.set_track_armed(bass,true);
    app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1}});
    std::array<float,256> out{};
    app.seek(1024);app.engine()->process(nullptr,out.data(),128);
    app.play();app.engine()->process(nullptr,out.data(),128);
    const auto before=app.engine()->state();
    const auto graph=app.snapshot().project;
    rejects([&]{app.start_recording({});});
    CHECK(app.audio_running()&&!app.recording()&&app.snapshot().project==graph);
    CHECK(app.engine()->state().sample==before.sample&&app.engine()->state().playback==before.playback);
    app.engine()->process(nullptr,out.data(),128);CHECK(app.engine()->state().sample>before.sample);
    app.stop();app.engine()->process(nullptr,out.data(),128);
    app.set_track_armed(bass,false);app.set_track_input(audio,0);app.set_track_armed(audio,true);
    auto device=std::make_unique<Device>();auto* mock=device.get();
    app.connect(std::move(device),{0,48000,128,{0},{0,1}});
    app.seek(2048);std::array<float,128> input{};app.engine()->process(input.data(),out.data(),128);
    const auto stopped=app.engine()->state();
    rejects([&]{app.start_recording(dir.path/"missing-directory"/"take.wav");});
    CHECK(app.audio_running()&&!app.recording());
    CHECK(app.engine()->state().sample==stopped.sample&&app.engine()->state().playback==stopped.playback);
    mock->fail_next_start=true;
    rejects([&]{app.start_recording(dir.path/"failed-take.wav");});
    CHECK(app.audio_running()&&!app.recording());
    CHECK(app.engine()->state().sample==stopped.sample&&app.engine()->state().playback==stopped.playback);
    app.play();app.engine()->process(input.data(),out.data(),128);CHECK(app.engine()->state().sample>stopped.sample);
    app.disconnect();
}
void controller_application(const NativeInsert& fx){
 Directory dir;Application app;app.new_project();const auto track=app.add_instrument_track("Controller overdub");
 app.set_inserts(track,{fx});app.set_midi_input(track,"fixture:midi",-1,true);
 const auto clip=app.create_midi_clip(track,0,4*ppq);
 app.set_midi_notes(clip,{{new_id(),0,ppq,60,91,0}});
 const MidiChannelEvent expression{new_id(),ppq,2,0,11,63};app.set_midi_events(clip,{{new_id(),0,2,0,1,12},expression,{new_id(),3*ppq,2,0,1,80}});
 const MidiAutomationKey modulation{2,0,1};
 app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1}});
 app.set_midi_automation_mode(clip,modulation,AutomationMode::touch);const auto before=*app.services().projects->state().project;CHECK(app.midi_automation_mode(clip,modulation)==AutomationMode::touch);
 app.play();CHECK(app.recording());std::array<float,256> out{};
 auto engine=app.engine();engine->process(nullptr,out.data(),128);
 CHECK(engine->enqueue_live_midi({engine->midi_generation(),0,{0,MidiKind::cc,0,1,99}}));
 CHECK(engine->enqueue_live_midi({engine->midi_generation(),0,{0,MidiKind::cc,0,11,88}}));
 CHECK(engine->enqueue_live_midi({engine->midi_generation(),0,{0,MidiKind::note_on,0,67,100}}));
 for(int i=0;i<8;++i)engine->process(nullptr,out.data(),128);
 CHECK(app.midi_controller_preview(clip).has_value());CHECK(app.midi_recording_preview().empty());
 app.stop();engine->process(nullptr,out.data(),128);
 const auto after=*app.services().projects->state().project;CHECK(after.clips.size()==1&&after.clips.front().id==clip);
 CHECK(after.clips.front().midi->notes==before.clips.front().midi->notes);
 CHECK(std::ranges::find(after.clips.front().midi->events,expression)!=after.clips.front().midi->events.end());
 CHECK(std::ranges::any_of(after.clips.front().midi->events,[](const auto& e){return e.kind==2&&e.data1==1&&e.data2==99;}));
 CHECK(app.undo());CHECK(*app.services().projects->state().project==before);CHECK(app.redo());CHECK(*app.services().projects->state().project==after);
 app.set_midi_automation_mode(clip,modulation,AutomationMode::off);CHECK(app.midi_enabled_project(after)->clips.front().midi->events.size()==1);
 const auto file=dir.path/"cc.mrsproject";app.save_project(file);app.open_project(file);
 CHECK(app.midi_automation_mode(clip,modulation)==AutomationMode::off);CHECK(app.services().projects->state().project->clips==after.clips);
 app.disconnect();
}
void application(const std::filesystem::path& fixture){
 Directory dir;const auto plugin=dir.path/"instrument.vst3";std::filesystem::copy_file(fixture,plugin);const auto u=plugin.u8string();const auto info=probe_vst3(std::string(u.begin(),u.end())).front();NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=info.path;fx.class_id=info.class_id;fx.plugin_name=info.name;
 controller_application(fx);
 recording_capacity(fx);
 recording_preparation_failure();
 bass_take(fx,4,false);
 bass_take(fx,4,true);
 bass_take(fx,5,true);
 for(const bool combined:{false,true})for(const bool monitor:{false,true}){
 Application app;app.new_project();const auto track=app.add_instrument_track("Keys");app.set_inserts(track,{fx});app.set_midi_input(track,"fixture:unavailable",-1,monitor);app.set_track_armed(track,true);CHECK(app.services().projects->state().project->tracks.back().midi_monitor);app.set_midi_input(track,"fixture:unavailable",-1,monitor);std::optional<Id> audio;
 if(combined){audio=app.add_audio_track("Raw");app.set_track_input(*audio,0);app.set_track_armed(*audio,true);app.set_track_monitoring(*audio,false);}
 app.connect(std::make_unique<Device>(),{0,48000,128,combined?std::vector<int>{0}:std::vector<int>{}, {0,1},4});if(monitor){app.play();std::array<float,256> beforeRecord{};app.engine()->process(combined?beforeRecord.data():nullptr,beforeRecord.data(),128);CHECK(app.engine()->state().playback==PlaybackState::playing);}app.start_recording(dir.path/("raw-"+std::to_string(monitor)+".wav"));CHECK(app.recording());rejects([&]{app.seek(0);});rejects([&]{app.undo();});
 std::array<float,256> out{};std::array<float,128> in;in.fill(.125f);app.engine()->process(combined?in.data():nullptr,out.data(),128);const auto generation=app.engine()->midi_generation();CHECK(app.engine()->enqueue_live_midi({generation,0,{0,MidiKind::note_on,0,60,127}}));CHECK(app.engine()->enqueue_live_midi({generation,0,{0,MidiKind::cc,0,64,127}}));CHECK(app.engine()->enqueue_live_midi({generation,0,{0,MidiKind::pitch_bend,0,0,75}}));probe=true;app.engine()->process(combined?in.data():nullptr,out.data(),128);probe=false;CHECK(allocations==0);if(monitor)CHECK(out.back()>.2f);else CHECK(std::abs(out.back())<.01f);
 const auto livePreview=app.midi_recording_preview();CHECK(livePreview.size()==1&&livePreview.front().track==track&&livePreview.front().midi->notes.size()==1&&livePreview.front().midi->notes.front().length>0);CHECK(app.services().projects->state().project->clips.empty());app.engine()->process(combined?in.data():nullptr,out.data(),128);CHECK(app.stop_recording());CHECK(app.midi_recording_preview().empty());CHECK(!app.recording());const auto project=app.services().projects->state().project;CHECK(project->clips.size()==(combined?2U:1U));const auto midi=std::find_if(project->clips.begin(),project->clips.end(),[](const auto& c){return c.midi.has_value();});CHECK(midi!=project->clips.end()&&midi->midi->notes.size()==1);CHECK(midi->midi->notes[0].velocity==127&&midi->midi->events.size()>=3);const auto expected=*project;CHECK(app.undo());CHECK(app.services().projects->state().project->clips.empty());CHECK(app.redo());CHECK(*app.services().projects->state().project==expected);
 if(!combined&&!monitor){
     const auto recordAt=[&](Sample position){
         app.seek(position);app.engine()->process(nullptr,out.data(),128);
         app.start_recording({});
         app.engine()->process(nullptr,out.data(),128);
         CHECK(app.engine()->enqueue_live_midi({app.engine()->midi_generation(),0,{0,MidiKind::note_on,0,66,92}}));
         for(int block=0;block<12;++block)app.engine()->process(nullptr,out.data(),128);
         CHECK(app.stop_recording());
         return app.services().projects->state().project;
     };
     const auto overdub=recordAt(0);
     CHECK(overdub->clips.size()==1&&overdub->clips.front().id==midi->id);
     const auto& merged=*overdub->clips.front().midi;
     CHECK(merged.notes.size()==2&&merged.notes.front()==midi->midi->notes.front());
     CHECK(merged.notes.back().pitch==66&&merged.notes.back().velocity==92);
     CHECK(merged.length>midi->midi->length&&merged.length==merged.notes.back().start+merged.notes.back().length);
     CHECK(app.undo()&&*app.services().projects->state().project==expected);
     CHECK(recordAt(48000)->clips.size()==2);
     CHECK(app.undo()&&*app.services().projects->state().project==expected);
     const auto second=app.create_midi_clip(track,36,32);
     const auto beforePass=*app.services().projects->state().project;
     app.seek(0);app.engine()->process(nullptr,out.data(),128);
     app.start_recording({});
     for(int block=0;block<12;++block){
         if(block==1||block==5||block==9)
             CHECK(app.engine()->enqueue_live_midi({app.engine()->midi_generation(),0,{0,MidiKind::note_on,0,70,90}}));
         if(block==2||block==6||block==10)
             CHECK(app.engine()->enqueue_live_midi({app.engine()->midi_generation(),0,{0,MidiKind::note_off,0,70,0}}));
         app.engine()->process(nullptr,out.data(),128);
     }
     CHECK(app.stop_recording());
     const auto pass=app.services().projects->state().project;
     CHECK(pass->clips.size()==3&&pass->clips.front().midi->notes.size()==2);
     CHECK(pass->clips[1].id==second&&pass->clips[1].midi->notes.size()==1);
     CHECK(pass->clips[2].midi->notes.size()==1&&pass->clips[2].midi->start+pass->clips[2].midi->length==36);
     CHECK(app.undo()&&*app.services().projects->state().project==beforePass);
     CHECK(app.undo()&&*app.services().projects->state().project==expected);
 }
 if(combined){const auto raw=open_wav(dir.path/("raw-"+std::to_string(monitor)+".wav"));CHECK(raw.frames()==384&&raw.samples[0]==.125f);}
 const auto file=dir.path/("song-"+std::to_string(combined)+std::to_string(monitor)+".mrsproject");app.save_project(file);const auto saved=persistence::load_project(file).project;app.open_project(file);CHECK(*app.services().projects->state().project==saved);const auto restored=app.services().projects->state().project;const auto restored_midi=std::find_if(restored->clips.begin(),restored->clips.end(),[](const auto& c){return c.midi.has_value();});CHECK(restored_midi->midi==midi->midi&&restored_midi->id==midi->id);app.connect(std::make_unique<Device>(),{0,48000,128,{}, {0,1},2});app.seek(128);app.engine()->process(nullptr,out.data(),128);app.play();app.engine()->process(nullptr,out.data(),128);CHECK(out.back()>.2f);app.stop();app.engine()->process(nullptr,out.data(),128);CHECK(std::abs(out.back())<.01f);app.disconnect();
 }
}
}
void* operator new(std::size_t n){if(probe)++allocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc{};}void operator delete(void* p)noexcept{std::free(p);}void operator delete(void* p,std::size_t)noexcept{std::free(p);}
int main(int argc,char** argv){try{CHECK(argc==2);capture();temporary_cc_learn();controller_punch();preview();ordering();transitions();precount_poll();prerecord();application(argv[1]);std::cout<<"PASS MIDI recording\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
