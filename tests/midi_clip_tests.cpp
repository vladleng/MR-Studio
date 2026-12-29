#include "legacy_midi_snapshot.hpp"
#include <mrs/desktop.hpp>
#include <mrs/midi_automation.hpp>
#include <mrs/vst3.hpp>
#include <mrs/ahead_renderer.hpp>
#include <cstdlib>
#include <iostream>
#include <new>
#include <cmath>
namespace {
using namespace mrs;using namespace mrs::audio;using namespace mrs::processing;using namespace mrs::desktop;
thread_local bool probe{};std::atomic<unsigned> allocations{};
void check(bool b,const char* s){if(!b)throw std::runtime_error(s);}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)),#__VA_ARGS__)
template<class F>void rejects(F f){bool caught=false;try{f();}catch(const std::exception&){caught=true;}CHECK(caught);}
struct Directory{std::filesystem::path path=std::filesystem::temp_directory_path()/("mrs-midi-clips-"+new_id().value);Directory(){std::filesystem::create_directory(path);}~Directory(){std::error_code e;std::filesystem::remove_all(path,e);}};
struct ManualDevice final:IAudioDevice{
    bool fail{};unsigned stops{};DevicePhase phase{DevicePhase::closed};std::vector<DeviceInfo> enumerate()override{return {{0,"MIDI clip fixture",{"Mic"}, {"L","R"},16,8192,128,1}};}
    void control_panel(int)override{}void open(const DeviceConfig&,std::shared_ptr<AudioEngine>)override{phase=DevicePhase::open;}void start()override{if(fail){fail=false;throw std::runtime_error("MIDI restart fixture failure");}phase=DevicePhase::running;}void stop()override{++stops;phase=DevicePhase::stopped;}void close()noexcept override{phase=DevicePhase::closed;}DeviceStatus status()override{return {phase,48000};}
};
struct Synth final:IProcessor{
    std::array<float,2048> held{};
    std::vector<ParameterInfo> parameters()const override{return {};}
    void prepare(ProcessConfig)override{}void restore(const PluginState&)override{}PluginState capture()const override{return {};}
    bool set_parameter(std::uint32_t,float)noexcept override{return false;}std::optional<float> parameter_value(std::uint32_t)const noexcept override{return {};}
    std::uint32_t latency()const noexcept override{return 0;}bool live_safe()const noexcept override{return true;}void warm()override{}void reset()noexcept override{held.fill(0);}
    void process(ProcessBlock b)noexcept override{for(std::uint32_t f=0;f<b.frames;++f){for(const auto& e:b.midi)if(e.offset==f){auto& n=held[e.channel*128+e.data1];if(e.kind==MidiKind::note_on)n=e.data2/127.f*.25f;else if(e.kind==MidiKind::note_off)n=0;else if(e.kind==MidiKind::cc&&(e.data1==120||e.data1==123))for(int pitch=0;pitch<128;++pitch)held[e.channel*128+pitch]=0;}float sum=0;for(const auto n:held)sum+=n;for(std::uint32_t c=0;c<b.channels;++c)b.audio[f*b.channels+c]=sum;}}
};
std::shared_ptr<PreparedGraph> synth(std::uint32_t rate=48000){GraphState g;g.id=new_id();NodeState n;n.id=new_id();n.processor_id="timeline-synth";g.nodes={n};g.outputs={n.id};return std::make_shared<PreparedGraph>(GraphSnapshot{std::make_shared<const GraphState>(g),0,false,false},ProcessConfig{rate,2,128,128,true},[](const NodeState&){return std::make_unique<Synth>();});}
Project project(){Project p;p.id=new_id();p.title="MIDI test";Track t;t.id=new_id();t.name="Keys";t.kind=TrackKind::instrument;p.tracks={t};Clip c;c.id=new_id();c.track=t.id;c.name="Phrase";c.midi=MidiClip{0,4*ppq,0,{{new_id(),0,2*ppq,60,127,0},{new_id(),2*ppq,ppq,64,90,2}}};p.clips={c};p.validate();return p;}
void copies(){
    auto p=project();p.clips.front().midi->start=ppq/3;p.clips.front().midi->length=ppq;
    p.clips.front().midi->events={{new_id(),50,2,0,64,127}};
    auto blocker=p.clips.front();blocker.id=new_id();blocker.midi->start=4*ppq;blocker.midi->length=1;
    for(auto& n:blocker.midi->notes)n.id=new_id();for(auto& e:blocker.midi->events)e.id=new_id();p.clips.push_back(blocker);
    ProjectStore store(p);const auto id=new_id();store.execute(DuplicateClip{p.clips.front().id,id});
    const auto after=*store.state().project;const auto& copy=after.clips.back();
    CHECK(copy.id==id&&copy.track==p.clips.front().track&&copy.midi->start==8*ppq+ppq/3);
    CHECK(copy.midi->length==ppq&&copy.midi->notes.front().id!=p.clips.front().midi->notes.front().id);
    CHECK(copy.midi->notes.front().pitch==60&&copy.midi->events.front().id!=p.clips.front().midi->events.front().id);
    CHECK(deserialize(serialize(after))==after);CHECK(store.undo()&&*store.state().project==p);CHECK(store.redo()&&*store.state().project==after);
    p=project();p.clips.front().midi->start=ppq/3;p.clips.front().midi->length=ppq;
    p.time.tempos={{0,120},{4*ppq,60}};p.time.meters={{1,4,4},{2,3,4}};
    ProjectStore changed(p);changed.execute(DuplicateClip{p.clips.front().id,new_id()});CHECK(changed.state().project->clips.back().midi->start==4*ppq+ppq/3);
}
void merges(){
    auto p=project();auto& first=*p.clips.front().midi;first.start=ppq;first.source_offset=ppq;first.length=2*ppq;
    first.events={{new_id(),0,2,0,64,127},{new_id(),ppq+10,5,0,1,65},{new_id(),ppq+20,4,0,7,0},{new_id(),9*ppq,2,0,11,50}};
    auto second=p.clips.front();second.id=new_id();second.midi=MidiClip{5*ppq,ppq,0,{{new_id(),0,2*ppq,72,95,3}},{{new_id(),0,3,3,5,0}}};p.clips.push_back(second);p.validate();
    ProjectStore store(p);const auto id=new_id();store.execute(MergeMidiClips{{second.id,p.clips.front().id},id});const auto merged=*store.state().project;
    CHECK(merged.clips.size()==1&&merged.clips[0].id==id);const auto& m=*merged.clips[0].midi;
    CHECK(m.start==ppq&&m.length==5*ppq&&m.source_offset==0&&m.notes.size()==3);
    CHECK(m.notes[0].start==0&&m.notes[0].length==ppq&&m.notes[2].start==4*ppq&&m.notes[2].length==ppq);
    CHECK(std::none_of(m.events.begin(),m.events.end(),[](const auto& e){return e.kind==2&&e.data1==11;}));
    CHECK(std::any_of(m.events.begin(),m.events.end(),[](const auto& e){return e.start==0&&e.kind==2&&e.data1==64&&e.data2==127;}));
    CHECK(std::any_of(m.events.begin(),m.events.end(),[](const auto& e){return e.start==2*ppq&&e.kind==2&&e.data1==64&&e.data2==0;}));
    const auto before=compile_midi_clips(p,std::array{p.tracks[0].id}),after=compile_midi_clips(merged,std::array{p.tracks[0].id});CHECK(before[0].size()==after[0].size());
    for(std::size_t i=0;i<before[0].size();++i)CHECK(before[0][i].start==after[0][i].start&&before[0][i].end==after[0][i].end&&before[0][i].pitch==after[0][i].pitch&&before[0][i].channel==after[0][i].channel);
    CHECK(deserialize(serialize(merged))==merged&&store.undo()&&*store.state().project==p&&store.redo()&&*store.state().project==merged);
    ProjectStore invalid(p);for(const auto ids:{std::vector<Id>{p.clips[0].id},std::vector<Id>{p.clips[0].id,p.clips[0].id},std::vector<Id>{p.clips[0].id,Id{"missing"}}})rejects([&]{invalid.execute(MergeMidiClips{ids,new_id()});});CHECK(*invalid.state().project==p&&invalid.state().revision==0);
    auto cross=p;auto other=cross.tracks[0];other.id=new_id();cross.tracks.push_back(other);cross.clips[1].track=other.id;ProjectStore two(cross);rejects([&]{two.execute(MergeMidiClips{{cross.clips[0].id,cross.clips[1].id},new_id()});});CHECK(*two.state().project==cross);
    auto split=project();ProjectStore halves(split);const auto right=new_id();halves.execute(SplitMidiClip{split.clips[0].id,ppq,right});halves.execute(MergeMidiClips{{split.clips[0].id,right},new_id()});CHECK(halves.state().project->clips.size()==1&&halves.state().project->clips[0].midi->notes.size()==3); // retrigger at split boundary retained
}
void model(){copies();
    {
        auto p=project();auto& track=p.tracks.front();track.color=0x24d67cu;
        auto clip=p.clips.front();clip.id=new_id();clip.color.reset();clip.midi=MidiClip{8*ppq,ppq,0,{}};
        ProjectStore store(p);store.execute(AddMidiClip{clip});
        CHECK(store.state().project->clips.front()==p.clips.front());
        CHECK(store.state().project->clips.back().color==0x24d67cu);
        CHECK(store.undo() && *store.state().project==p);CHECK(store.redo());
        auto explicitClip=clip;explicitClip.id=new_id();explicitClip.color=0x123456u;
        store.execute(AddMidiClip{explicitClip});
        CHECK(store.state().project->clips.back().color==explicitClip.color);
    }
    auto p=project();ProjectStore s(p);auto id=p.clips.front().id,track=p.tracks.front().id;const auto note=p.clips.front().midi->notes.front().id;
    {auto later=p;auto& m=*later.clips.front().midi;m.start=4*ppq;m.events={{new_id(),ppq,2,0,64,127}};ProjectStore extended(later);
        const auto before=compile_midi_clips(later,std::array{track});extended.execute(TrimMidiClip{id,0,8*ppq});
        const auto& after=*extended.state().project->clips.front().midi;CHECK(after.start==0&&after.source_offset==0&&after.length==8*ppq);
        CHECK(after.notes.front().id==note&&after.notes.front().start==4*ppq&&after.events.front().start==5*ppq);
        const auto played=compile_midi_clips(*extended.state().project,std::array{track});CHECK(played[0][0].start==before[0][0].start&&played[0][0].end==before[0][0].end);
        CHECK(deserialize(serialize(*extended.state().project))==*extended.state().project);CHECK(extended.undo()&&*extended.state().project==later);CHECK(extended.redo());}
    s.execute(TrimMidiClip{id,ppq,4*ppq});CHECK(s.state().project->clips.front().midi->source_offset==ppq);CHECK(s.undo());CHECK(s.redo());CHECK(s.undo());
    auto right=new_id();s.execute(SplitMidiClip{id,ppq,right});CHECK(s.state().project->clips.size()==2&&s.state().project->clips.front().midi->length==ppq);CHECK(s.state().project->clips.back().midi->notes.front().id!=note);CHECK(s.state().project->clips.back().midi->source_offset==ppq);CHECK(s.undo());
    auto duplicate=new_id();s.execute(DuplicateClip{id,duplicate});CHECK(s.state().project->clips.back().midi->start==4*ppq);CHECK(s.undo());s.execute(MoveMidiClip{id,track,8*ppq});CHECK(s.state().project->clips.front().midi->start==8*ppq);CHECK(s.undo());
    auto notes=p.clips.front().midi->notes;notes[0].pitch=72;s.execute(SetMidiNotes{id,notes});CHECK(s.state().project->clips.front().midi->notes.front().id==note);auto bytes=serialize(*s.state().project);CHECK(deserialize(bytes)==*s.state().project);CHECK(s.undo());CHECK(s.redo());
    auto rev=s.state().revision;notes[0].velocity=0;rejects([&]{s.execute(SetMidiNotes{id,notes});});CHECK(s.state().revision==rev);rejects([&]{s.execute(MoveMidiClip{id,Id{"missing"},0});});rejects([&]{s.execute(TrimMidiClip{id,-1,1});});
    s.execute(RemoveClip{id});CHECK(s.state().project->clips.empty());CHECK(s.undo());
    auto old=without_midi_outputs(serialize(demo_project()));const std::string line="MIDI 0\nMIDIEVENTS 0\n";for(auto at=old.find(line);at!=std::string::npos;at=old.find(line))old.erase(at,line.size());old.replace(0,std::string("MRS_CORE_SNAPSHOT 14").size(),"MRS_CORE_SNAPSHOT 11");CHECK(deserialize(old)==demo_project());
    p.time.tempos={{0,120},{ppq,60}};auto compiled=compile_midi_clips(p,std::array{track});CHECK(compiled[0][0].start==0&&compiled[0][0].end==72000);CHECK(compiled[0][1].start==72000&&compiled[0][1].end==120000);
    ProjectStore trimmed(p);trimmed.execute(SplitMidiClip{id,ppq,new_id()});compiled=compile_midi_clips(*trimmed.state().project,std::array{track});CHECK(compiled[0][0].end==24000&&compiled[0][1].start==24000);MidiPlayback scheduler;scheduler.prepare(compiled[0]); // shared boundary is off then on
}
void musical(){auto p=project();auto& m=*p.clips.front().midi;m.source_offset=240;m.notes[0].start=340;m.notes[0].length=390;m.notes[1].start=2400;m.events={{new_id(),240,2,0,64,127}};p.validate();const std::vector<Id> selected{m.notes[0].id},all{m.notes[0].id,m.notes[1].id};NoteEdit edit;edit.strength=50;edit.starts=true;edit.lengths=true;
    const auto half=transform_midi_notes(m,selected,edit);CHECK(half[0].start==290&&half[0].length==435&&half[1]==m.notes[1]);CHECK(half[0].id==m.notes[0].id&&half[0].channel==m.notes[0].channel);
    edit.strength=0;CHECK(transform_midi_notes(m,all,edit)==m.notes);edit.strength=100;edit.starts=false;CHECK(transform_midi_notes(m,selected,edit)[0].start==340);CHECK(transform_midi_notes(m,selected,edit)[0].length==480);
    edit.starts=true;edit.lengths=false;CHECK(transform_midi_notes(m,selected,edit)[0].start==240&&transform_midi_notes(m,selected,edit)[0].length==390);
    edit.kind=NoteEditKind::transpose;edit.value=127;auto transposed=transform_midi_notes(m,all,edit);CHECK(transposed[0].pitch==123&&transposed[1].pitch==127);edit.value=-127;transposed=transform_midi_notes(m,all,edit);CHECK(transposed[0].pitch==0&&transposed[1].pitch==4);CHECK(transform_midi_notes(m,{},edit)==m.notes);
    edit.kind=NoteEditKind::velocity;edit.mode=NoteValueMode::set;edit.value=0;CHECK(transform_midi_notes(m,all,edit)[0].velocity==1);edit.mode=NoteValueMode::scale;edit.value=50;CHECK(transform_midi_notes(m,all,edit)[0].velocity==64);edit.mode=NoteValueMode::add;edit.value=127;CHECK(transform_midi_notes(m,all,edit)[1].velocity==127);
    edit.kind=NoteEditKind::length;edit.mode=NoteValueMode::scale;edit.value=0;CHECK(transform_midi_notes(m,all,edit)[0].length==1);edit.mode=NoteValueMode::add;edit.value=-10000;CHECK(transform_midi_notes(m,all,edit)[0].length==1);edit.mode=NoteValueMode::set;edit.value=100000;const auto longNotes=transform_midi_notes(m,all,edit);CHECK(longNotes[0].start+longNotes[0].length==m.source_offset+m.length);
    ProjectStore store(p);edit.value=480;store.execute(EditMidiNotes{p.clips.front().id,all,edit});const auto after=*store.state().project;CHECK(after.clips.front().midi->events==m.events);CHECK(deserialize(serialize(after))==after);CHECK(store.undo()&&*store.state().project==p);CHECK(store.redo()&&*store.state().project==after);
    edit.kind=NoteEditKind::transpose;edit.value=.5;const auto revision=store.state().revision;rejects([&]{store.execute(EditMidiNotes{p.clips.front().id,all,edit});});CHECK(store.state().revision==revision);edit.value=1;rejects([&]{transform_midi_notes(m,std::array{Id{"missing"}},edit);});edit.kind=NoteEditKind::quantize;edit.grid=0;rejects([&]{transform_midi_notes(m,all,edit);});
    MidiClip edge;edge.source_offset=100;edge.length=100;edge.notes={{new_id(),90,130,127,127,0},{new_id(),199,1,0,1,15}};edit.grid=240;edit.strength=100;edit.starts=true;edit.lengths=true;const auto nearEdge=transform_midi_notes(edge,std::array{edge.notes[0].id,edge.notes[1].id},edit);for(const auto& n:nearEdge)CHECK(n.start>=0&&n.length>0&&n.start+n.length<=max_tick);CHECK(nearEdge[0].start+nearEdge[0].length<=220);
}
void controllers(){auto p=project();const auto id=p.clips.front().id;std::vector<MidiChannelEvent> events;for(int kind=2;kind<=6;++kind){MidiChannelEvent e{new_id(),ppq/2,kind,15,64,0};set_midi_event_value(e,kind==5?-1234:127);CHECK(midi_event_value(e)==(kind==5?-1234:127));events.push_back(e);}ProjectStore store(p);store.execute(SetMidiEvents{id,events});const auto after=*store.state().project;CHECK(after.clips.front().midi->notes==p.clips.front().midi->notes);CHECK(after.clips.front().midi->events==events);CHECK(deserialize(serialize(after))==after);CHECK(store.undo()&&*store.state().project==p);CHECK(store.redo()&&*store.state().project==after);
    const auto revision=store.state().revision;auto invalid=events;invalid[0].data2=128;rejects([&]{store.execute(SetMidiEvents{id,invalid});});CHECK(store.state().revision==revision);for(int v:{-8192,0,8191}){auto bend=events[3];set_midi_event_value(bend,v);CHECK(midi_event_value(bend)==v&&bend.data1>=0&&bend.data1<=127&&bend.data2>=0&&bend.data2<=127);}rejects([&]{set_midi_event_value(events[3],8192);});
    auto a=p.clips.front();a.midi->length=ppq;a.midi->events={{new_id(),0,2,0,64,127},{new_id(),0,5,0,1,70},{new_id(),ppq,5,0,2,75}};auto b=a;b.id=new_id();b.midi->start=ppq;for(auto& n:b.midi->notes)n.id=new_id();b.midi->events={{new_id(),0,2,0,64,127},{new_id(),0,5,0,5,80},{new_id(),0,3,0,12,0},{new_id(),0,4,0,44,0},{new_id(),0,6,0,60,99}};p.clips={b,a};p.validate();const auto compiled=compile_midi_events(p,std::array{p.tracks.front().id});MidiPlayback playback;playback.prepare({},compiled[0]);MidiBuffer buffer;allocations=0;probe=true;CHECK(playback.render(24000,128,true,buffer));probe=false;CHECK(allocations==0);int sustain=-1,bend=-1,program=-1,pressure=-1,poly=-1;for(const auto& e:buffer.view()){if(e.kind==MidiKind::cc&&e.data1==64)sustain=e.data2;if(e.kind==MidiKind::pitch_bend)bend=e.data1+128*e.data2;if(e.kind==MidiKind::program)program=e.data1;if(e.kind==MidiKind::pressure)pressure=e.data1;if(e.kind==MidiKind::poly_pressure)poly=e.data2;}CHECK(sustain==127&&bend==5+128*80&&program==12&&pressure==44&&poly==99);
    buffer.clear();CHECK(playback.render(48000,128,true,buffer));sustain=-1;bend=-1;for(const auto& e:buffer.view()){if(e.kind==MidiKind::cc&&e.data1==64)sustain=e.data2;if(e.kind==MidiKind::pitch_bend)bend=e.data1+128*e.data2;}CHECK(sustain==0&&bend==8192);buffer.clear();CHECK(playback.render(30000,128,true,buffer));bend=-1;for(const auto& e:buffer.view())if(e.kind==MidiKind::pitch_bend)bend=e.data1+128*e.data2;CHECK(bend==5+128*80);buffer.clear();CHECK(playback.render(30000,128,false,buffer));for(const auto& e:buffer.view()){if(e.kind==MidiKind::pitch_bend)CHECK(e.data1==0&&e.data2==64);if(e.kind==MidiKind::cc&&e.data1==64)CHECK(e.data2==0);}buffer.clear();CHECK(playback.render(0,128,true,buffer));
}
void automation_bezier_playback(){
    for(int kind:{2,4,5,6})for(float x:{.16f,.5f,.84f}){
        auto p=project();auto& clip=*p.clips.front().midi;
        clip.start=0;clip.source_offset=x<.3f?ppq/8:0;clip.length=ppq-clip.source_offset;
        if(x>.7f)p.time.tempos={{0,120},{ppq/2,80}};
        clip.events={{new_id(),0,kind,0,11,0,kind==5?4800:40,x},{new_id(),ppq,kind,0,11,0}};
        set_midi_event_value(clip.events[0],kind==5?-4000:20);
        set_midi_event_value(clip.events[1],kind==5?2000:75);
        CHECK(deserialize(serialize(p))==p);
        const auto compiled=compile_midi_events(p,std::array{p.tracks.front().id});
        MidiPlayback playback;playback.prepare({},compiled.front());
        const Timeline time(p.time,p.sample_rate);
        for(auto tick:{ppq/4,ppq/2,3*ppq/4}){
            const auto pos=time.to_samples(tick-clip.source_offset);
            MidiBuffer buffer;allocations=0;probe=true;
            const auto ok=playback.render(pos,128,true,buffer);probe=false;
            CHECK(ok&&allocations==0);
            bool found=false;
            for(const auto& e:buffer.view())if(int(e.kind)==kind&&e.offset==0){
                const auto expected=midi_automation_normalized_value(clip.events[0],clip.events[1],double(tick)/ppq);
                CHECK((kind==5?e.data1+128*e.data2:kind==4?e.data1:e.data2)==std::lround(expected*(kind==5?16383:127)));
                found=true;
            }
            CHECK(found);
        }
    }
}
void controller_budget(){MidiRecorder recorder(0);for(int i=0;i<8144;++i){const bool sustain=i%32<16;recorder.capture(i,{0,sustain?MidiKind::cc:MidiKind::pitch_bend,static_cast<std::uint8_t>(i%16),static_cast<std::uint8_t>(sustain?64:1),static_cast<std::uint8_t>(sustain?127:70)});}recorder.advance(48000);CHECK(!recorder.fault());auto p=project();p.clips.front().midi=recorder.finish(Timeline(TimeMap{},48000));CHECK(p.clips.front().midi->events.size()==8160);p.validate();const auto compiled=compile_midi_events(p,std::array{p.tracks.front().id});CHECK(compiled[0].size()==8192);}
void schedule(){MidiPlayback p;p.prepare({{63,64,60,127,0},{64,128,60,100,0}});MidiBuffer b;CHECK(p.render(0,64,true,b));CHECK(b.size==1&&b.events[0].offset==63&&b.events[0].kind==MidiKind::note_on);b.clear();CHECK(p.render(64,64,true,b));CHECK(b.size==2&&b.events[0].kind==MidiKind::note_off&&b.events[1].kind==MidiKind::note_on);b.clear();CHECK(p.render(128,17,true,b)&&b.size==1&&b.events[0].kind==MidiKind::note_off);
    p.prepare({{0,200,60,127,0},{50,250,60,80,0}});b.clear();CHECK(p.render(100,17,true,b)&&b.size==1&&b.events[0].kind==MidiKind::note_on);b.clear();CHECK(p.render(0,17,true,b)&&b.size==2&&b.events[0].kind==MidiKind::note_off&&b.events[1].kind==MidiKind::note_on);b.clear();CHECK(p.render(17,17,false,b)&&b.size==1);b.clear();CHECK(p.render(17,17,false,b)&&b.size==0);b.clear();CHECK(p.render(17,17,true,b)&&b.size==1);
    std::vector<PlaybackMidiNote> crowded;for(int i=0;i<129;++i)crowded.push_back({0,100,static_cast<std::uint8_t>(i%128),100,static_cast<std::uint8_t>(i/128)});rejects([&]{p.prepare(crowded);});
    crowded.clear();for(int i=0;i<128;++i){crowded.push_back({0,96,static_cast<std::uint8_t>(i),100,0});crowded.push_back({96,192,static_cast<std::uint8_t>(i),100,0});}p.prepare(crowded);b.clear();CHECK(p.render(0,96,true,b)&&b.size==128);b.clear();CHECK(p.render(96,32,true,b)&&b.size==256);b.clear();CHECK(p.render(96,32,true,b)&&b.size==256); // loop/seek head: no duplicate obsolete offs
    crowded.clear();for(int i=0;i<300;++i)crowded.push_back({i*2,i*2+1,60,100,0});p.prepare(crowded);b.clear();allocations=0;probe=true;CHECK(!p.render(0,1024,true,b));probe=false;CHECK(allocations==0);
}
void drum_grid_retrigger(){
    auto p=project();
    const auto track=p.tracks.front().id;
    const auto tracks=std::array{track};
    const auto time=Timeline(p.time,p.sample_rate);
    p.clips.front().midi->notes={
        {new_id(),0,3*ppq,36,110,9},
        {new_id(),0,3*ppq,38,100,9}, // another drum remains held
        {new_id(),0,3*ppq,36,100,8}, // same pitch on another MIDI channel
        {new_id(),ppq,ppq,36,73,9},
    };
    auto next=p.clips.front();next.id=new_id();
    next.midi=MidiClip{2*ppq,ppq,0,{{new_id(),0,ppq/2,36,88,9}}};
    p.clips.push_back(next);p.validate();
    const auto original=p.clips;
    const auto render_at=[&](MidiPlayback& playback,MidiBuffer& b,Tick tick){
        b.clear();allocations=0;probe=true;
        const auto ok=playback.render(time.to_samples(tick),1,true,b);
        probe=false;CHECK(ok&&allocations==0);
    };
    auto prepare=[&]{
        MidiPlayback playback;playback.prepare(compile_midi_clips(p,tracks).front());return playback;
    };
    MidiBuffer b;
    auto piano=prepare();
    render_at(piano,b,ppq);
    CHECK(std::count(b.view().begin(),b.view().end(),MidiEvent{0,MidiKind::note_on,9,36,110})==1);
    CHECK(std::count(b.view().begin(),b.view().end(),MidiEvent{0,MidiKind::note_on,9,36,73})==0);

    p.tracks.front().midi_drum_mode=true;
    auto drums=prepare();
    CHECK(p.clips==original);
    // Each attack is preserved, including one in a different overlapping clip.
    MidiBuffer block;
    CHECK(drums.render(0,static_cast<std::uint32_t>(time.to_samples(3*ppq)+1),true,block));
    CHECK(block.size==10);
    const auto pair=[&](Tick tick,std::uint8_t velocity){
        const auto offset=static_cast<std::uint32_t>(time.to_samples(tick));
        const auto at=std::find(block.view().begin(),block.view().end(),MidiEvent{offset,MidiKind::note_off,9,36,0});
        CHECK(at!=block.view().end()&&at+1!=block.view().end());
        CHECK((*(at+1)==MidiEvent{offset,MidiKind::note_on,9,36,velocity}));
    };
    pair(ppq,73);pair(2*ppq,88);
    CHECK(std::count(block.view().begin(),block.view().end(),MidiEvent{
        static_cast<std::uint32_t>(time.to_samples(3*ppq)),MidiKind::note_off,9,38,0})==1);
    CHECK(std::count(block.view().begin(),block.view().end(),MidiEvent{
        static_cast<std::uint32_t>(time.to_samples(3*ppq)),MidiKind::note_off,8,36,0})==1);
    // Seeking into the second hit chases its velocity, not the old first hit.
    render_at(drums,b,ppq+1);
    CHECK(std::count(b.view().begin(),b.view().end(),MidiEvent{0,MidiKind::note_on,9,36,73})==1);
    b.clear();CHECK(drums.render(time.to_samples(ppq+1)+1,1,false,b));
    CHECK(std::count(b.view().begin(),b.view().end(),MidiEvent{0,MidiKind::note_off,9,36,0})==1);
}
void engine(){for(auto workers:{1U,2U,4U}){auto e=std::make_shared<AudioEngine>();RenderGraph g;g.mixer.resize(2);g.inserts={synth(),{}};g.midi_notes={{{63,64,60,127,0},{64,128,60,127,0}}, {}};g.live_midi={true,false};e->prepare({48000,0,2,128,17,workers},g);std::array<float,256> out{};e->enqueue({ControlKind::play});allocations=0;probe=true;e->process(nullptr,out.data(),128);probe=false;CHECK(allocations==0);for(int f=0;f<128;++f)CHECK(out[f*2]==(f>=63?.25f:0.f));e->process(nullptr,out.data(),17);CHECK(out[0]==0);
        e->enqueue({ControlKind::seek,80});probe=true;e->process(nullptr,out.data(),17);probe=false;CHECK(allocations==0&&out[0]==.25f);e->enqueue({ControlKind::pause});e->process(nullptr,out.data(),17);CHECK(out[0]==0);e->enqueue({ControlKind::play});e->process(nullptr,out.data(),17);CHECK(out[0]==.25f);e->enqueue({ControlKind::stop});e->process(nullptr,out.data(),17);CHECK(out[0]==0);
        e->enqueue({ControlKind::seek,0});e->enqueue({ControlKind::loop,0,96});e->enqueue({ControlKind::play});e->process(nullptr,out.data(),128);for(int f=0;f<128;++f)CHECK(out[f*2]==(f>=63&&f<96?.25f:0.f));CHECK(!e->metrics().processing_fault);
    }
    auto e=std::make_shared<AudioEngine>();RenderGraph g;g.mixer.resize(3);g.inserts={synth(),{}, {}};g.live_midi={true,false,false};g.midi_notes={{{0,10000,60,127,0}}, {}, {}};g.outputs={2,2,no_mixer_track};g.buses={false,false,true};auto data=std::make_shared<AudioData>(sine_fixture(48000,2,10000,440));std::fill(data->samples.begin(),data->samples.end(),0.f);g.voices={{data,0,0,10000,{{0,0,1},{1,1,1}},{},1}};
    e->prepare({48000,0,2,128,128,4},g);AheadRenderer ahead(e,128,1024);ahead.start();CHECK(e->metrics().mixed_anticipation);e->enqueue({ControlKind::play});std::array<float,256> out{};probe=true;ahead.process(nullptr,out.data(),128);probe=false;CHECK(allocations==0&&out.back()==.25f&&!e->metrics().processing_fault);e->enqueue({ControlKind::seek,500});ahead.process(nullptr,out.data(),128);CHECK(out.back()==.25f);e->enqueue({ControlKind::stop});ahead.process(nullptr,out.data(),128);CHECK(out.back()==0);ahead.stop();
}
void audition(){for(auto workers:{1U,2U,4U}){auto e=std::make_shared<AudioEngine>();RenderGraph g;g.mixer.resize(1);g.inserts={synth()};g.live_midi={true};g.midi_monitor={false};e->prepare({48000,0,2,128,128,workers},g);const auto gen=e->midi_generation();std::array<float,256> out{};
    CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_on,0,60,127},0}));allocations=0;probe=true;e->process(nullptr,out.data(),128);probe=false;CHECK(allocations==0&&out.back()==.25f);
    CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_off,0,60,0},0}));e->process(nullptr,out.data(),128);CHECK(out.back()==0);
    CHECK(e->enqueue_audition_midi({gen-1,0,{0,MidiKind::note_on,0,60,127},0}));e->process(nullptr,out.data(),128);CHECK(out.back()==0);
    CHECK(e->enqueue_audition_midi({gen,9,{0,MidiKind::note_on,0,60,127},0}));e->process(nullptr,out.data(),128);CHECK(out.back()==0);
    for(int i=0;i<127;++i)CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_on,0,60,127},0}));CHECK(!e->enqueue_audition_midi({gen,0,{0,MidiKind::note_off,0,60,0},0}));e->process(nullptr,out.data(),128);CHECK(out.back()==0);
}}
void audition_tail(){for(auto rate:{44100U,48000U,96000U})for(auto workers:{1U,4U}){auto e=std::make_shared<AudioEngine>();RenderGraph g;g.mixer.resize(1);g.inserts={synth(rate)};g.live_midi={true};g.midi_monitor={true};e->prepare({rate,0,2,256,128,workers},g);const auto gen=e->midi_generation();std::array<float,512> out{};CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_on,0,60,127},0}));e->process(nullptr,out.data(),256);CHECK(out.back()==.25f);CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_off,0,60,0},0,70}));float last=.25f;bool faded=false;allocations=0;probe=true;for(unsigned block=0;block<rate/256/10+4;++block){e->process(nullptr,out.data(),256);for(std::size_t i=0;i<out.size();i+=2){CHECK(out[i]<=last+.000001f&&out[i]>=0&&last-out[i]<.001f);if(out[i]>.001f&&out[i]<.24f)faded=true;last=out[i];}}probe=false;CHECK(faded&&last==0&&allocations==0);CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_on,0,60,127},0}));e->process(nullptr,out.data(),256);CHECK(out.back()==.25f);CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_off,0,60,0},0,70}));e->process(nullptr,out.data(),256);CHECK(out.back()==.25f);CHECK(e->enqueue_live_midi({gen,0,{0,MidiKind::note_on,0,60,127},0}));e->process(nullptr,out.data(),256);CHECK(out.back()==.25f);CHECK(e->enqueue_live_midi({gen,0,{0,MidiKind::note_off,0,60,0},0}));e->process(nullptr,out.data(),256);CHECK(out.back()==0);CHECK(e->enqueue_live_midi({gen,0,{0,MidiKind::note_on,0,64,127},0}));CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_on,0,60,127},0}));e->process(nullptr,out.data(),256);CHECK(out.back()==.5f);CHECK(e->enqueue_audition_midi({gen,0,{0,MidiKind::note_off,0,60,0},0,70}));e->process(nullptr,out.data(),256);CHECK(out.back()==.25f);}}
void audition_not_recorded(){auto e=std::make_shared<AudioEngine>();RenderGraph g;g.mixer.resize(1);g.inserts={synth()};g.live_midi={true};auto recorder=std::make_shared<MidiRecorder>(0);g.midi_recordings={{0,recorder}};e->prepare({48000,0,2,128,128,2},g);const auto gen=e->midi_generation();std::array<float,256> out{};e->enqueue({ControlKind::play});e->enqueue_audition_midi({gen,0,{0,MidiKind::note_on,0,60,127},0});e->process(nullptr,out.data(),128);CHECK(out.back()==.25f);e->enqueue_audition_midi({gen,0,{0,MidiKind::note_off,0,60,0},0});e->process(nullptr,out.data(),128);CHECK(out.back()==0);const auto take=recorder->finish(Timeline(TimeMap{},48000));CHECK(take.notes.empty()&&take.events.empty());}
void tempo_context(const std::filesystem::path& fixture){
    Directory dir;const auto fxPath=dir.path/"tempo-context.vst3",instrumentPath=dir.path/"tempo-context-instrument.vst3";std::filesystem::copy_file(fixture,fxPath);std::filesystem::copy_file(fixture,instrumentPath);
    const auto descriptor=[](const auto& path){const auto u=path.u8string();return probe_vst3(std::string(u.begin(),u.end())).front();};
    const auto fxInfo=descriptor(fxPath),synthInfo=descriptor(instrumentPath);NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=fxInfo.path;fx.class_id=fxInfo.class_id;fx.plugin_name=fxInfo.name;
    auto prepare=[&](NativeInsert value,bool instrument){auto state=std::make_shared<const GraphState>(insert_graph(std::array{value}));return std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},ProcessConfig{48000,2,256,256,instrument},instrument?vst3_instrument_factory:vst3_factory);};
    RenderGraph graph;graph.mixer={{}};graph.inserts={prepare(fx,false)};graph.master_inserts=prepare(fx,false);graph.tempos={{0,120,0},{100,90,4./960},{200,140,7./960}};graph.click_time.tempos={{0,120},{4,90},{7,140}};
    auto data=std::make_shared<AudioData>(AudioData{48000,2,std::vector<float>(1024,1)});Voice voice;voice.asset=data;voice.length=512;voice.routes={{0,0,1},{1,1,1}};voice.mixer_track=0;graph.voices={voice};
    AudioEngine engine;engine.prepare({48000,0,2,256},graph);CHECK(engine.enqueue({ControlKind::play}));std::array<float,512> out{};probe=true;engine.process(nullptr,out.data(),256);probe=false;CHECK(allocations==0&&std::all_of(out.begin(),out.end(),[](float value){return value>0;}));
    engine.prepare({48000,0,2,256},graph,{PlaybackState::paused,50,LoopRange{0,220}});CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,out.data(),256);CHECK(std::all_of(out.begin(),out.end(),[](float value){return value>0;}));
    NativeInsert synth=fx;synth.id=new_id();synth.plugin_path=synthInfo.path;synth.class_id=synthInfo.class_id;synth.plugin_name=synthInfo.name;
    graph.voices.clear();graph.live_midi={true};graph.inserts={prepare(synth,true)};graph.midi_notes={{{0,221,60,127,0}}};engine.prepare({48000,0,2,256},graph);CHECK(engine.enqueue({ControlKind::play}));probe=true;engine.process(nullptr,out.data(),256);probe=false;CHECK(allocations==0);
    const auto parameters=graph.inserts.front()->parameter_infos(synth.id);
    CHECK(std::ranges::any_of(parameters,[](const auto& p){return p.id==300&&p.midi_cc==64;}));
    CHECK(std::ranges::all_of(parameters,[](const auto& p){return p.id==300||p.midi_cc<0;}));
    CHECK(out[2*99]>0&&out[2*100]>0&&out[2*199]>0&&out[2*200]>0&&out[2*220]>0&&out[2*221]==0);
}
void meter_context(const std::filesystem::path& fixture){
    Directory dir;const auto fxPath=dir.path/"meter-context.vst3",instrumentPath=dir.path/"meter-context-instrument.vst3";std::filesystem::copy_file(fixture,fxPath);std::filesystem::copy_file(fixture,instrumentPath);
    const auto descriptor=[](const auto& path){const auto u=path.u8string();return probe_vst3(std::string(u.begin(),u.end())).front();};
    const auto fxInfo=descriptor(fxPath),synthInfo=descriptor(instrumentPath);NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=fxInfo.path;fx.class_id=fxInfo.class_id;fx.plugin_name=fxInfo.name;
    auto prepare=[&](NativeInsert value,bool instrument){auto state=std::make_shared<const GraphState>(insert_graph(std::array{value}));return std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},ProcessConfig{48000,2,256,256,instrument},instrument?vst3_instrument_factory:vst3_factory);};
    RenderGraph graph;graph.mixer={{}};graph.inserts={prepare(fx,false)};graph.master_inserts=prepare(fx,false);graph.tempos={{0,1000,0}};graph.click_time.tempos={{0,1000}};graph.click_time.meters={{1,1,64},{2,6,8},{3,3,4}};
    auto data=std::make_shared<AudioData>(AudioData{48000,2,std::vector<float>(20000,1)});Voice voice;voice.asset=data;voice.length=10000;voice.routes={{0,0,1},{1,1,1}};voice.mixer_track=0;graph.voices={voice};
    AudioEngine engine;engine.prepare({48000,0,2,256},graph);CHECK(engine.enqueue({ControlKind::play}));std::array<float,512> out{};probe=true;engine.process(nullptr,out.data(),256);probe=false;CHECK(allocations==0&&std::all_of(out.begin(),out.end(),[](float value){return value>0;}));
    engine.prepare({48000,0,2,256},graph,{PlaybackState::paused,50,LoopRange{0,220}});CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,out.data(),256);CHECK(std::all_of(out.begin(),out.end(),[](float value){return value>0;}));
    NativeInsert synth=fx;synth.id=new_id();synth.plugin_path=synthInfo.path;synth.class_id=synthInfo.class_id;synth.plugin_name=synthInfo.name;
    graph.voices.clear();graph.live_midi={true};graph.inserts={prepare(synth,true)};graph.midi_notes={{{0,221,60,127,0}}};engine.prepare({48000,0,2,256},graph);CHECK(engine.enqueue({ControlKind::play}));probe=true;engine.process(nullptr,out.data(),256);probe=false;CHECK(allocations==0);
    CHECK(out[2*179]>0&&out[2*180]>0&&out[2*220]>0&&out[2*221]==0);
    graph.midi_notes={{{8750,9006,60,127,0}}};engine.prepare({48000,0,2,256},graph,{PlaybackState::paused,8750,{}});CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,out.data(),256);CHECK(std::all_of(out.begin(),out.end(),[](float v){return v>0;}));
    graph.live_midi.clear();graph.midi_notes.clear();graph.voices={voice};graph.inserts={prepare(fx,false)};engine.prepare({48000,0,2,256},graph,{PlaybackState::paused,8750,{}});CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,out.data(),256);CHECK(std::all_of(out.begin(),out.end(),[](float v){return v>0;}));
}
void render_loaded_instrument(const std::filesystem::path& fixture) {
    Directory dir;
    const auto plugin=dir.path/"loading-instrument.vst3";
    std::filesystem::copy_file(fixture,plugin);
    const auto path=plugin.u8string();
    const auto info=probe_vst3(std::string(path.begin(),path.end())).front();
    Application app;
    app.new_project();
    NativeInsert instrument;instrument.id=new_id();instrument.kind=InsertKind::vst3;
    instrument.plugin_path=info.path;instrument.class_id=info.class_id;instrument.plugin_name=info.name;
    const auto first=app.add_instrument_track("Kit 1");
    const auto second=app.add_instrument_track("Kit 2");
    NativeInsert gain;gain.id=new_id();gain.kind=InsertKind::gain;gain.gain=.5f;
    app.set_inserts(first,{instrument,gain});
    instrument.id=new_id();
    app.set_inserts(second,{instrument});
    const auto firstClip=app.create_midi_clip(first,0,4);
    app.set_midi_notes(firstClip,{{new_id(),0,2,36,127,9},{new_id(),0,1,38,127,9}});
    const auto secondClip=app.create_midi_clip(second,0,4);
    app.set_midi_notes(secondClip,{{new_id(),0,1,42,127,9}});
    app.set_master_gain(.25f);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    std::array<float,256> live{};
    const auto pump=[&]{app.engine()->process(nullptr,live.data(),128);app.poll();};
    // The fixture uses VST3's normalized, quantized MIDI pitch-bend value.
    const auto near=[](float actual,float expected){return std::abs(actual-expected)<5e-5f;};
    const auto check_level=[&](std::string_view render,std::span<const float> pcm,std::size_t frame,float expected){
        if(frame>=pcm.size()/2)throw std::runtime_error(std::string(render)+": missing frame "+std::to_string(frame));
        if(!near(pcm[2*frame],expected)||!near(pcm[2*frame+1],expected))
            throw std::runtime_error(std::string(render)+": frame "+std::to_string(frame)+
                " expected "+std::to_string(expected)+", got "+std::to_string(pcm[2*frame])+
                " / "+std::to_string(pcm[2*frame+1]));
    };
    for(int i=0;i<3;++i)pump();
    app.play();pump();
    const auto reference=live;
    // The foundation graph applies 0.5 gain before the 0.25 Master fader.
    check_level("Live master",reference,0,.125f);
    check_level("Live master",reference,25,.03125f);
    check_level("Live master",reference,50,0.f);
    app.stop();pump();
    const auto verify_playback=[&]{
        app.play();pump();
        check_level("Live master after render",live,0,reference[0]);
        check_level("Live master after render",live,25,reference[2*25]);
        app.stop();pump();
    };
    const auto before=app.services().projects->state().project;
    const auto identity=app.insert_runtime_identity(first);
    const auto failed=dir.path/"failed.wav";
    WavExportCallbacks fail;
    fail.continue_render=[](const OfflineRenderProgress& progress){
        if(progress.written)throw std::runtime_error("test sink failure");
        return true;
    };
    rejects([&]{app.export_wav(failed,0,128,fail);});
    CHECK(!std::filesystem::exists(failed)&&app.audio_running()&&app.insert_runtime_identity(first)==identity);
    verify_playback();
    for(const auto speed:{OfflineRenderSpeed::fast,OfflineRenderSpeed::realtime}){
        const auto mix=dir.path/(speed==OfflineRenderSpeed::fast?"fast-mix.wav":"realtime-mix.wav");
        CHECK(app.export_wav(mix,0,128,{},speed).completed);
        const auto mixed=open_wav(mix);
        CHECK(mixed.frames()==128);
        for(std::size_t frame=0;frame<reference.size()/2;++frame)
            check_level("Exported master",mixed.samples,frame,reference[2*frame]);
        CHECK(app.audio_running()&&app.insert_runtime_identity(first)==identity);
        verify_playback();
    }
    const auto stem=app.prepare_stem_export(0,128,std::array{first});
    CHECK(stem->render_stems({[&](std::size_t track,std::span<const float> pcm){
        CHECK(track==0&&pcm.size()==256);
        check_level("Stem",pcm,0,.5f);
        check_level("Stem",pcm,25,.25f);
    }}).completed);
    app.finish_master_export(stem);
    CHECK(app.services().projects->state().project==before&&app.audio_running());
    verify_playback();

    WavExportCallbacks cancel;
    cancel.continue_render=[](const OfflineRenderProgress& progress){return progress.written==0;};
    const auto cancelled=app.prepare_freeze_batch({first,second},FreezeMode::with_inserts);
    CHECK(!cancelled->render(0,cancel).completed);
    app.finish_freeze_batch(cancelled,false);
    CHECK(app.services().projects->state().project==before&&app.audio_running()&&app.insert_runtime_identity(first)==identity);
    verify_playback();

    const auto frozen_audio=[&](const Id& id) {
        const auto project=app.services().projects->state().project;
        const auto clip=std::find_if(project->clips.begin(),project->clips.end(),[&](const Clip& c){return c.track==id;});
        CHECK(clip!=project->clips.end()&&clip->start==0&&project->freeze_for(id));
        return open_wav(std::filesystem::path(std::u8string(clip->source.begin(),clip->source.end())));
    };
    for(const auto speed:{OfflineRenderSpeed::fast,OfflineRenderSpeed::realtime}){
        const auto single=app.prepare_instrument_freeze(first,FreezeMode::instrument_only,speed);
        CHECK(single->render().completed);
        app.finish_instrument_freeze(single,true);
        const auto dry=frozen_audio(first);
        check_level("Freeze without inserts",dry.samples,0,1.f);
        check_level("Freeze without inserts",dry.samples,25,.5f);
        CHECK(app.audio_running()&&!app.export_active());
        verify_playback();
        app.unfreeze_instrument(first);
        CHECK(!app.services().projects->state().project->freeze_for(first));
        for(int i=0;i<3;++i)pump();
    }

    const auto batch=app.prepare_freeze_batch({first,second},FreezeMode::with_inserts);
    CHECK(batch->render(0).completed&&batch->render(1).completed);
    app.finish_freeze_batch(batch,true);
    check_level("Group Freeze with inserts",frozen_audio(first).samples,0,.5f);
    check_level("Second track in group Freeze",frozen_audio(second).samples,0,.5f);
    app.unfreeze_instrument(first);pump();
    app.unfreeze_instrument(second);
    CHECK(app.audio_running()&&app.services().projects->state().project->clips.size()==2);

    for(const auto* name:{"realtime-only-loading-instrument.vst3","reset-on-offline-loading-instrument.vst3"}){
        const auto restricted=dir.path/name;
        std::filesystem::copy_file(fixture,restricted);
        const auto encoded=restricted.u8string();
        instrument.plugin_path=std::string(encoded.begin(),encoded.end());
        app.set_inserts(second,{instrument});
        for(int i=0;i<3;++i)pump();
        const auto realtimeIdentity=app.insert_runtime_identity(second);
        std::string rejection;
        const auto unsupported=dir.path/"unsupported.wav";
        try { (void)app.export_wav(unsupported,0,128); }
        catch(const std::runtime_error& error){rejection=error.what();}
        CHECK(rejection.find(info.name)!=std::string::npos&&rejection.find("Select Real Time")!=std::string::npos);
        CHECK(!std::filesystem::exists(unsupported)&&app.audio_running()&&!app.export_active());
        verify_playback();
        const auto realtime=dir.path/(restricted.stem().string()+".wav");
        CHECK(app.export_wav(realtime,0,128,{},OfflineRenderSpeed::realtime).completed);
        check_level("Explicit real-time fallback",open_wav(realtime).samples,0,.125f);
        CHECK(app.audio_running()&&app.insert_runtime_identity(second)==realtimeIdentity);
    }
    // A changed opaque state token after a successful return is not a
    // lifecycle failure. Both export and Freeze must remain usable.
    // Hard failures still reject the operation without publishing Freeze.
    for(const auto& [name,reason]:std::array<std::pair<const char*,const char*>,3>{{
            {"return-setup-failure-loading-instrument.vst3","kRealtime transition failed"},
            {"return-latency-change-loading-instrument.vst3","latency changed: 0 -> 13 samples"},
            {"return-state-change-loading-instrument.vst3","component state mismatch"}}}){
        const auto restricted=dir.path/name;
        std::filesystem::copy_file(fixture,restricted);
        const auto encoded=restricted.u8string();
        Application failing;
        failing.new_project();
        const auto track=failing.add_instrument_track("Recovery fixture");
        instrument.id=new_id();
        instrument.plugin_path=std::string(encoded.begin(),encoded.end());
        failing.set_inserts(track,{instrument});
        const auto clip=failing.create_midi_clip(track,0,4);
        failing.set_midi_notes(clip,{{new_id(),0,1,36,127,9}});
        failing.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
        for(int i=0;i<3;++i){failing.engine()->process(nullptr,live.data(),128);failing.poll();}
        const auto original=failing.services().projects->state().project;
        const auto runtime=failing.insert_runtime_identity(track);
        std::string rejection;
        if(std::string_view{name}.find("return-state-change")==0){
            const auto pumpRecovery=[&]{failing.engine()->process(nullptr,live.data(),128);failing.poll();};
            failing.play();pumpRecovery();
            const auto expected=live[0];
            CHECK(expected>0.f);
            failing.stop();pumpRecovery();
            const auto mix=dir.path/"changed-state-mix.wav";
            CHECK(failing.export_wav(mix,0,128).completed);
            check_level("Changed opaque state export",open_wav(mix).samples,0,expected);
            CHECK(failing.audio_running()&&!failing.export_active()&&
                  failing.insert_runtime_identity(track)==runtime&&
                  failing.services().projects->state().project==original);
            failing.play();pumpRecovery();
            check_level("Changed opaque state live after export",live,0,expected);
            failing.stop();pumpRecovery();
            const auto freeze=failing.prepare_instrument_freeze(track,FreezeMode::instrument_only);
            CHECK(freeze->render().completed);
            failing.finish_instrument_freeze(freeze,true);
            CHECK(failing.audio_running()&&!failing.export_active()&&
                  failing.services().projects->state().project->freeze_for(track));
            failing.play();pumpRecovery();
            check_level("Changed opaque state live after Freeze",live,0,expected);
            failing.stop();pumpRecovery();
            continue;
        }
        const auto freeze=failing.prepare_instrument_freeze(track,FreezeMode::instrument_only);
        CHECK(freeze->render().completed);
        try{failing.finish_instrument_freeze(freeze,true);}
        catch(const std::runtime_error& error){rejection=error.what();}
        CHECK(rejection.find(reason)!=std::string::npos);
        CHECK(failing.services().projects->state().project==original&&!original->freeze_for(track));
        CHECK(!failing.audio_running()&&!failing.export_active()&&failing.insert_runtime_identity(track)==runtime);
    }
}
void application(const std::filesystem::path& fixture,bool velocityOnly=false){Directory dir;const auto plugin=dir.path/"instrument.vst3";std::filesystem::copy_file(fixture,plugin);auto u=plugin.u8string();auto info=probe_vst3(std::string(u.begin(),u.end())).front();NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::vst3;fx.plugin_path=info.path;fx.class_id=info.class_id;fx.plugin_name=info.name;
    if(velocityOnly){
        Application history;history.new_project();const auto t=history.add_instrument_track("Velocity history");history.set_inserts(t,{fx});
        const auto c=history.create_midi_clip(t,0,8*ppq);
        const std::vector<MidiNote> next{{new_id(),ppq,ppq,72,32,2},{new_id(),2*ppq,ppq,64,96,5}};
        history.set_midi_notes(c,next);const auto saved=history.snapshot();
        auto device=std::make_unique<ManualDevice>(); auto* driver=device.get(); history.connect(std::move(device),{0,48000,128,{}, {0,1},1});
        const auto stops=driver->stops; const auto midiGeneration=history.engine()->midi_generation();
        auto velocity=next; velocity.front().velocity=55; history.set_midi_notes(c,velocity);
        CHECK(driver->stops==stops && history.engine()->midi_generation()==midiGeneration);
        CHECK(history.undo() && history.redo() && driver->stops==stops);
        history.seek(Timeline(saved.project.time,48000).to_samples(ppq+ppq/2));
        history.play(); std::array<float,256> monitor{};
        allocations=0;probe=true;history.engine()->process(nullptr,monitor.data(),128);probe=false;
        CHECK(allocations==0);
        CHECK(std::abs(monitor.back()-55.f/508.f)<.001f); // first chased note uses final velocity at fixture output gain
        return;
    }
    {
        Application history;history.new_project();const auto t=history.add_instrument_track("Note history");history.set_inserts(t,{fx});history.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},1});
        const auto c=history.create_midi_clip(t,0,8*ppq);const std::vector<MidiNote> original{{new_id(),ppq,ppq,60,32,2},{new_id(),2*ppq,ppq,64,96,5}};history.set_midi_notes(c,original);const auto generation=history.insert_generation();
        auto next=original;next[0].pitch+=12;auto copy=next[1];copy.id=new_id();copy.pitch+=12;next.push_back(copy);history.set_midi_notes(c,next);
        CHECK(history.history_preserves_plugins(false)&&history.insert_generation()==generation);CHECK(history.undo()&&history.services().projects->state().project->clips.front().midi->notes==original&&history.history_preserves_plugins(true));CHECK(history.redo()&&history.services().projects->state().project->clips.front().midi->notes==next&&history.insert_generation()==generation);
        const auto saved=history.snapshot();CHECK(deserialize(serialize(saved.project))==saved.project);
    }
    {
        Application drums;drums.new_project();const auto t=drums.add_instrument_track("Drum playback");
        drums.set_inserts(t,{fx});const auto c=drums.create_midi_clip(t,0,4*ppq);
        const std::vector<MidiNote> hits{{new_id(),0,3*ppq,36,110,0},{new_id(),ppq,ppq,36,73,0}};
        drums.set_midi_notes(c,hits);
        drums.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},1});
        const auto generation=drums.insert_generation();
        const auto time=Timeline(drums.snapshot().project.time,48000);
        const auto hear=[&](int velocity){
            drums.seek(time.to_samples(ppq+ppq/4));drums.play();
            std::array<float,256> monitor{};drums.engine()->process(nullptr,monitor.data(),128);
            CHECK(std::abs(monitor.back()-static_cast<float>(velocity)/508.f)<.001f);
            drums.pause();drums.engine()->process(nullptr,monitor.data(),128);drums.poll();
        };
        hear(110);
        drums.set_track_midi_drum_mode(t,true);hear(73);
        CHECK(drums.undo());hear(110);
        CHECK(drums.redo());hear(73);
        CHECK(drums.insert_generation()==generation);
        const auto saved=deserialize(serialize(drums.snapshot().project));
        CHECK(saved.tracks.front().midi_drum_mode&&saved.clips.front().midi->notes==hits);
    }
    Application a;
    a.new_project();
    const auto track=a.add_instrument_track("Keys");
    a.set_inserts(track,{fx});
    a.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});
    const auto clip=a.create_midi_clip(track,0,4*ppq);
    a.set_midi_notes(clip,{{new_id(),0,ppq,60,127,0}});
    auto time=a.services().projects->state().project->time;
    time.tempos={{0,60}};
    a.set_time_map(time);
    CHECK(a.services().projects->state().project->clips.front().midi->length==4*ppq);
    CHECK(a.undo());CHECK(a.redo());CHECK(a.undo());

    a.play();
    std::array<float,256> out{};
    a.engine()->process(nullptr,out.data(),128);
    CHECK(out.back()>.2f);
    const auto playing_generation=a.engine()->midi_generation();
    a.remove_clip(clip);
    a.engine()->process(nullptr,out.data(),128);
    CHECK(out.back()==0&&a.engine()->state().playback==PlaybackState::playing);
    CHECK(a.undo());
    a.engine()->process(nullptr,out.data(),128);
    CHECK(out.back()>.2f&&a.engine()->state().playback==PlaybackState::playing);
    CHECK(a.engine()->midi_generation()==playing_generation);
    a.pause();
    a.engine()->process(nullptr,out.data(),128);
    a.poll();
    CHECK(out.back()==0);
    a.seek(24000);
    a.engine()->process(nullptr,out.data(),128);
    a.poll();
    const auto stable=*a.services().projects->state().project;

    auto device=std::make_unique<ManualDevice>();
    auto* driver=device.get();
    DeviceConfig rollback_config{0,48000,128,{}, {0,1},2};
    // A stopped edit with Process Buffer configured exercises device restart
    // and rollback. Ordinary edits now commit at the render boundary.
    rollback_config.process_buffer_frames=2048;
    a.connect(std::move(device),rollback_config);
    const auto retained=a.insert_generation(),retainedMidi=a.engine()->midi_generation();
    a.services().transport->set_loop(LoopRange{0,96000});a.engine()->process(nullptr,out.data(),128);
    driver->fail=true;rejects([&]{a.split_clip(clip,24000);});CHECK(*a.services().projects->state().project==stable);
    const auto began=std::chrono::steady_clock::now();const auto right=a.split_clip(clip,24000);const auto halves=*a.services().projects->state().project;
    CHECK(halves.clips.size()==2&&a.history_preserves_plugins(false)&&a.undo()&&a.history_preserves_plugins(true)&&a.redo());
    driver->fail=true;rejects([&]{a.merge_midi_clips({clip,right});});CHECK(*a.services().projects->state().project==halves);
    const auto merged=a.merge_midi_clips({clip,right});const auto joined=*a.services().projects->state().project;CHECK(joined.clips.size()==1&&joined.clips[0].id==merged&&a.undo()&&*a.services().projects->state().project==halves&&a.redo()&&*a.services().projects->state().project==joined);
    CHECK(a.insert_generation()==retained&&a.engine()->midi_generation()==retainedMidi&&a.engine()->state().loop==std::optional<LoopRange>{{0,96000}});
    std::cout<<"MIDI split/merge/history fixture ms: "<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count()<<'\n';
    a.save_project(dir.path/"merged.mrsproject");a.open_project(dir.path/"merged.mrsproject");CHECK(*a.services().projects->state().project==joined);
    a.services().transport->set_loop({});a.engine()->process(nullptr,out.data(),128);a.duplicate_clip(merged);CHECK(a.undo());
    const auto file=dir.path/"song.mrsproject";a.save_project(file);a.save_project(dir.path/"copy"/"song.mrsproject");a.open_project(file);CHECK(a.services().projects->state().project->clips[0].midi->notes.size()==1);a.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});a.play();a.engine()->process(nullptr,out.data(),128);check(out.back()>.2f,"reopened MIDI clip audio");a.pause();a.engine()->process(nullptr,out.data(),128);a.poll();auto audioTrack=a.add_audio_track("Raw input");a.set_track_input(audioTrack,0);a.connect(std::make_unique<ManualDevice>(),{0,48000,128,{0}, {0,1},2});a.set_track_armed(audioTrack,true);a.start_recording(dir.path/"raw.wav");std::array<float,128> input;input.fill(.125f);a.engine()->process(input.data(),out.data(),128);a.stop_recording();CHECK(a.services().projects->state().project->clips.size()==2);auto raw=open_wav(dir.path/"raw.wav");CHECK(raw.frames()==128&&std::abs(raw.samples[0]-.125f)<.00001f);a.disconnect();
}
}
void* operator new(std::size_t n){if(probe)++allocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc{};}void operator delete(void* p)noexcept{std::free(p);}void operator delete(void* p,std::size_t)noexcept{std::free(p);}
int main(int argc,char** argv){try{if(argc==3&&std::string_view(argv[2])=="--velocity-only"){application(argv[1],true);std::cout<<"PASS MIDI velocity\n";return 0;}CHECK(argc==2);model();merges();musical();controllers();automation_bezier_playback();controller_budget();schedule();drum_grid_retrigger();engine();audition();audition_tail();audition_not_recorded();tempo_context(argv[1]);meter_context(argv[1]);render_loaded_instrument(argv[1]);application(argv[1]);std::cout<<"PASS MIDI clips\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
