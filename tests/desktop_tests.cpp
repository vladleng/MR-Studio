#include <mrs/desktop.hpp>
#include <mrs/sha256.hpp>
#include <mrs/project_folders.hpp>
#include "../apps/studio-desktop/src/arranger_control.hpp"
#include <mrs/musical.hpp>
#include <mrs/clip_render_plan.hpp>
#include <mrs/offline_device.hpp>
#include <mrs/ahead_renderer.hpp>
#include <mrs/wav_resample.hpp>
#ifdef MRS_HAS_VST3
#include <mrs/vst3.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#endif
#include "audio_state_test_access.hpp"
#include <array>
#include <chrono>
#include <cmath>
#include <thread>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
namespace {
using namespace mrs; using namespace mrs::desktop;
void check(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)),#__VA_ARGS__)
template<class F> void rejects(F f) { bool bad{}; try { f(); } catch (const std::exception&) { bad = true; } CHECK(bad); }
struct Directory {
    std::filesystem::path path = std::filesystem::temp_directory_path()/("mrs-shell-"+new_id().value);
    Directory() { std::filesystem::create_directory(path); }
    ~Directory() { std::error_code error; std::filesystem::remove_all(path,error); }
};
void wav(const std::filesystem::path&,std::uint16_t,std::uint32_t);
void wav_tone(const std::filesystem::path&,std::uint16_t,std::uint32_t,std::uint32_t);
template<class F> void eventually(F f) {
    auto end = std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (std::chrono::steady_clock::now()<end) {
        try { if (f()) return; } catch (const std::runtime_error&) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("timed out");
}
void settle_clip_edits(Application& app){
    for(int i=0;i<24;++i){
        try{app.poll();}
        catch(const std::runtime_error& e){if(std::string(e.what())!="audio state busy; poll again")throw;}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
void clip_render_plan() {
    Project project;
    project.id=new_id();project.title="Clip render";
    const auto track=new_id(),other=new_id(),first=new_id(),second=new_id(),neighbor=new_id();
    project.tracks.push_back(Track{track,"Audio",TrackKind::audio,{}});
    project.tracks.push_back(Track{other,"Other",TrackKind::audio,{}});
    Clip a{first,track,"A",100,80,7,"a.wav"};
    a.fade_in=8;a.fade_out=12;a.fade_curves={-20,30};a.color=0x1166AAu;
    Clip b{second,track,"B",200,60,3,"b.wav"};
    Clip c{neighbor,track,"Neighbor",260,40,0,"c.wav"};
    Clip d{new_id(),other,"Other",120,50,0,"other.wav"};
    project.clips={a,b,c,d};
    project.validate();
    {
        Directory dir;const auto path=dir.path/"native-mono.wav";
        const auto source=[](const audio::OfflineRenderCallbacks& callbacks){
            const std::array<float,8> block{.25f,.25f,-.5f,-.5f,.125f,.125f,0.f,0.f};
            callbacks.write_stereo(block);return audio::OfflineRenderResult{true,4,.5f};
        };
        const auto result=audio::export_native_float_wav(path,48000,4,source,{},1);
        const auto info=audio::inspect_wav(path);const auto data=audio::load_wav(path);
        CHECK(result.completed&&result.frames==4&&info.channels==1&&info.sample_rate==48000&&info.bits==32&&info.format==3);
        CHECK(data.channels==1&&data.samples==std::vector<float>({.25f,-.5f,.125f,0.f}));
        rejects([&]{(void)audio::export_native_float_wav(dir.path/"bad.wav",48000,4,source,{},3);});
    }
    const std::array<std::uint16_t,2> channel_counts{1,2};
    for(const auto channels:channel_counts){
        Directory dir;const auto source=dir.path/"source.wav";wav(source,channels,48000);
        Application app;app.import_wav(source);
        const auto original=app.snapshot().project.clips.front();
        app.set_clip_fades(original,32,64,FadeCurves{-20,30});
        const auto faded=app.snapshot().project.clips.front();
        settle_clip_edits(app);
        const std::array<Id,1> selected{faded.id};auto plan=app.prepare_clip_render(selected);
        CHECK(plan->channels()==channels&&plan->render().completed);
        app.finish_clip_render(plan,true);settle_clip_edits(app);
        const auto rendered=app.snapshot().project.clips.front();
        CHECK(app.snapshot().project.clips.size()==1&&rendered.id==plan->rendered_clip());
        CHECK(rendered.track==faded.track&&rendered.start==faded.start&&rendered.length==faded.length);
        CHECK(rendered.fade_in==0&&rendered.fade_out==0&&rendered.fade_curves==FadeCurves{}&&!rendered.stretch);
        const auto file=std::filesystem::path(rendered.source);
        const auto info=audio::inspect_wav(file);const auto data=audio::load_wav(file);
        CHECK(info.channels==channels&&info.sample_rate==48000&&info.frame_count==faded.length&&info.bits==32&&info.format==3);
        const auto raw=audio::load_wav(source);
        CHECK(data.channels==channels&&data.samples.size()==raw.samples.size());
        const auto middle=static_cast<std::size_t>(data.frames()/2);
        const auto last=(static_cast<std::size_t>(data.frames())-1)*channels;
        for(std::size_t channel=0;channel<channels;++channel){
            CHECK(std::abs(data.samples[channel])<std::abs(raw.samples[channel]));
            CHECK(std::abs(data.samples[last+channel])<std::abs(raw.samples[last+channel]));
            CHECK(std::abs(data.samples[middle*channels+channel]-raw.samples[middle*channels+channel])<1e-7f);
        }
        const auto renderedSamples=data.samples;
        CHECK(app.undo());settle_clip_edits(app);
        CHECK(app.snapshot().project.clips.front().id==faded.id);
        CHECK(app.redo());settle_clip_edits(app);
        CHECK(app.snapshot().project.clips.front().id==rendered.id);
        const auto projectFile=dir.path/"Rendered.mrsproject";
        app.save_project(projectFile);app.open_project(projectFile);
        // Saved project media references are relative to the project root.
        const auto reopenedSource=app.snapshot().project.clips.front().source;
        auto reopenedPath=std::filesystem::path(std::u8string(reopenedSource.begin(),reopenedSource.end()));
        if(reopenedPath.is_relative())reopenedPath=projectFile.parent_path()/reopenedPath;
        CHECK(std::filesystem::exists(reopenedPath));
        const auto reopened=audio::load_wav(reopenedPath);
        CHECK(reopened.samples==renderedSamples);
    }
    {
        Directory dir;const auto source=dir.path/"group.wav";wav(source,2,48000);
        Application app;app.import_wav(source);
        const auto original=app.snapshot().project.clips.front();
        const auto second_clip_id=app.duplicate_clip(original.id);
        app.move_clip(second_clip_id,original.track,original.length+128);
        auto mix=Track::Mix{};mix.gain=.25f;app.set_track_mix(original.track,mix);app.set_master_gain(.25f);
        settle_clip_edits(app);
        const auto raw=audio::load_wav(source);
        const std::array<Id,2> selected{original.id,second_clip_id};
        auto plan=app.prepare_clip_render(selected);
        CHECK(plan->channels()==2&&plan->render().completed);
        app.finish_clip_render(plan,true);settle_clip_edits(app);
        const auto rendered_project=app.snapshot().project;
        CHECK(rendered_project.clips.size()==1&&rendered_project.tracks.size()==1);
        const auto merged=rendered_project.clips.front();
        CHECK(merged.track==original.track&&merged.start==original.start&&merged.length==2*original.length+128);
        CHECK(rendered_project.tracks.front().mix.gain==.25f&&rendered_project.master_gain==.25f);
        const auto data=audio::load_wav(merged.source);
        CHECK(data.channels==2&&data.frames()==merged.length&&data.samples.size()==static_cast<std::size_t>(merged.length)*2);
        for(std::size_t frame=0;frame<static_cast<std::size_t>(merged.length);++frame)for(std::size_t channel=0;channel<2;++channel){
            float expected{};
            if(frame<static_cast<std::size_t>(original.length))expected=raw.samples[frame*2+channel];
            else if(frame>=static_cast<std::size_t>(original.length)+128)
                expected=raw.samples[(frame-static_cast<std::size_t>(original.length)-128)*2+channel];
            CHECK(std::abs(data.samples[frame*2+channel]-expected)<1e-7f);
        }
        CHECK(app.undo());settle_clip_edits(app);CHECK(app.snapshot().project.clips.size()==2);
        CHECK(app.redo());settle_clip_edits(app);CHECK(app.snapshot().project.clips.size()==1);
    }
    {
        Directory dir;const auto source=dir.path/"cancel.wav";wav(source,2,48000);
        Application app;app.import_wav(source);
        const auto before=app.snapshot().project;
        const std::array<Id,1> selected{before.clips.front().id};
        auto cancelled=app.prepare_clip_render(selected);
        audio::WavExportCallbacks stop;stop.continue_render=[](const auto&){return false;};
        CHECK(!cancelled->render(stop).completed);
        app.finish_clip_render(cancelled,false);settle_clip_edits(app);
        CHECK(app.snapshot().project==before&&!app.export_active()&&app.audio_running());
        auto failed=app.prepare_clip_render(selected);
        audio::WavExportCallbacks failure;failure.continue_render=[](const auto&)->bool{throw std::runtime_error("render fixture failure");};
        bool threw{};try{(void)failed->render(failure);}catch(const std::exception&){threw=true;}
        CHECK(threw);
        app.finish_clip_render(failed,false);settle_clip_edits(app);
        CHECK(app.snapshot().project==before&&!app.export_active()&&app.audio_running());
        CHECK(std::filesystem::exists(source));
    }
    const auto selection=plan_clip_render(project,{second,first});
    CHECK(selection.track==track&&selection.begin==100&&selection.end==260);
    CHECK(selection.clips==std::vector<Clip>({a,b}));
    CHECK(plan_clip_render(project,{first}).end==180);
    rejects([&]{plan_clip_render(project,{});});
    rejects([&]{plan_clip_render(project,{first,first});});
    rejects([&]{plan_clip_render(project,{new_id()});});
    rejects([&]{plan_clip_render(project,{first,d.id});});
    auto overlapping=project;
    overlapping.clips[2].start=190;
    rejects([&]{plan_clip_render(overlapping,{first,second});});
    auto ara=project;
    AraBinding binding;binding.source=a.source;ara.ara_bindings.push_back(binding);
    rejects([&]{plan_clip_render(ara,{first});});
    {
        auto muted=project;muted.clips[0].muted=true;
        const auto mutedSelection=plan_clip_render(muted,{first});
        ProjectStore mutedStore(muted);
        mutedStore.execute(CommitClipRender{mutedSelection,new_id(),"muted-render.wav"});
        CHECK(mutedStore.state().project->clips.back().muted);
    }
    const auto rendered=new_id();
    const CommitClipRender command{selection,rendered,"rendered.wav"};
    ProjectStore store(project);
    store.execute(command);
    const auto result=*store.state().project;
    CHECK(result.tracks==project.tracks&&result.clips.size()==3);
    CHECK(result.clips[0]==c&&result.clips[1]==d);
    const auto& clip=result.clips.back();
    CHECK(clip.id==rendered&&clip.track==track&&clip.start==100&&clip.length==160);
    CHECK(clip.source=="rendered.wav"&&clip.source_offset==0&&clip.color==a.color);
    CHECK(clip.fade_in==0&&clip.fade_out==0&&clip.fade_curves==FadeCurves{}&&!clip.stretch&&!clip.muted);
    CHECK(store.undo()&&*store.state().project==project);
    CHECK(store.redo()&&*store.state().project==result);
    auto stale=project;stale.clips[0].fade_in=9;
    ProjectStore changed(stale);
    const auto revision=changed.state().revision;
    rejects([&]{changed.execute(command);});
    CHECK(changed.state().revision==revision&&*changed.state().project==stale);
    ProjectStore invalid(project);
    rejects([&]{invalid.execute(CommitClipRender{selection,rendered,a.source});});
    CHECK(*invalid.state().project==project);
    auto automated=project;
    TrackAutomationLane fx;fx.target={TrackAutomationTarget::plugin,Id{"missing-slot"},42};fx.points={{7,.1f},{87,.9f}};
    automated.clips[0].automation={fx};fx.points={{3,.7f},{63,.4f}};automated.clips[1].automation={fx};
    ProjectStore renderedStore(automated);
    renderedStore.execute(CommitClipRender{plan_clip_render(automated,{first,second}),new_id(),"automated.wav"});
    const auto combined=renderedStore.state().project;
    const auto& scoped=combined->clips.back().automation.front().clip_regions;
    CHECK(scoped.size()==2&&scoped[0].begin==0&&scoped[0].end==80&&scoped[0].points.front().tick==0);
    CHECK(scoped[1].begin==100&&scoped[1].end==160&&scoped[1].points.front().tick==100);
    CHECK(deserialize(serialize(*combined))==*combined);
    CHECK(renderedStore.undo()&&*renderedStore.state().project==automated);
}
#ifdef MRS_HAS_VST3
// Opt-in local probe. No vendor files or presets required by CTest.
void upright_probe(const char* path){
    using namespace processing;
    // Mirror Studio: read mrs_vst3_scan output and load the module only once.
    const auto plugins=load_vst3_cache(path);
    CHECK(!plugins.empty());
    NodeState node;node.id=new_id();node.format=ProcessorFormat::vst3;
    node.processor_id=plugins.front().path;node.plugin.class_id=plugins.front().class_id;
    std::cout<<plugins.front().name<<" "<<plugins.front().version<<std::endl;
    Application app;app.new_project(48000);
    std::array<Id,2> tracks;
    std::array<std::unique_ptr<IProcessor>,2> processors;
    for(int i=0;i<2;++i){
        auto& proc=processors[i];
        std::cout<<"instance "<<i<<" load"<<std::endl;
        proc=vst3_instrument_factory(node);
        std::cout<<"prepare"<<std::endl;
        proc->prepare({48000,2,128,128,true});
        std::cout<<"warm"<<std::endl;
        proc->warm();
        std::cout<<"ready"<<std::endl;
        tracks[i]=app.add_instrument_track("Bass");
        const auto clip=app.create_midi_clip(tracks[i],0);
        app.set_midi_notes(clip,{{new_id(),ppq,ppq,48,93,0}});
        app.set_articulation_map(tracks[i],ArticulationMap{"Bass","",10,30,
            {{"row",i?"Palm Mute":"Sustain",0x428acf,i?26:24,i?78:99,i,i!=0}}});
        app.set_articulations(clip,{{ppq,ppq,"row"}});
    }
    const auto lanes=audio::compile_midi_clips(app.snapshot().project,tracks);
    std::cout<<"begin process"<<std::endl;
    for(int i=0;i<2;++i){
        audio::MidiPlayback player;player.prepare(lanes[i]);
        std::array<float,256> samples{};
        float peak=0;int messages=0;
        for(Sample pos=0;pos<96000;pos+=128){
            MidiBuffer input{},output{};
            CHECK(player.render(pos,128,pos<72000,input));
            for(auto e:input.view()){
                std::cout<<i<<" "<<pos+e.offset<<" "<<(e.kind==MidiKind::note_on?"on ":"off ")<<int(e.channel)+1<<" "<<int(e.data1)<<" "<<int(e.data2)<<std::endl;
                if(!messages)CHECK(e.data1==(i?26:24)&&e.channel==i&&e.data2==(i?78:99));
                ++messages;
            }
            samples.fill(0);
            processors[i]->process({samples,128,2,input.view(),{},output,pos,pos<72000});
            CHECK(!processors[i]->failed());
            for(float v:samples){CHECK(std::isfinite(v));peak=std::max(peak,std::abs(v));}
        }
        std::cout<<"peak "<<peak<<std::endl;
        CHECK(messages==4&&peak>0);
    }
}
#endif
void riff_import(){Application app;app.new_project();const auto track=app.add_instrument_track("Groove target");ArticulationMap map{"Target","sus",10,30,{{"sus","Sustain",0,24,71,-1,false}}};app.set_articulation_map(track,map);const auto before=app.snapshot().project;MidiClip clip;clip.length=ppq;clip.notes.push_back({{},7,100,48,70,2});clip.articulations.push_back({7,100,"sus",0,0});clip.events.push_back({new_id(),7,2,2,1,80});clip.events.push_back({new_id(),31,5,2,0,64});
    rejects([&]{app.import_riff_clip(track,0,"Riff",clip,{});});CHECK(app.snapshot().project==before);const auto id=app.import_riff_clip(track,ppq,"Riff",clip,map);const auto after=app.snapshot().project;const auto found=std::ranges::find(after.clips,id,&Clip::id);CHECK(found!=after.clips.end()&&found->midi&&found->midi->start==ppq&&found->midi->notes.front().start==7&&found->midi->notes.front().pitch==48&&found->midi->events.size()==2&&found->midi->events[0].start==7&&found->midi->events[0].kind==2&&found->midi->events[0].data1==1&&found->midi->events[0].data2==80&&found->midi->events[1].kind==5&&found->midi->events[1].start==31&&found->midi->events[1].data2==64&&found->midi->articulations==clip.articulations&&!found->smart_arranger_enabled);CHECK(app.undo()&&app.snapshot().project==before);CHECK(app.redo()&&app.snapshot().project==after);Directory dir;const auto file=dir.path/"riff.mrsproject";app.save_project(file);app.open_project(file);CHECK(app.snapshot().project==after);
    const auto unmapped=app.add_instrument_track("Unmapped target");const auto unmappedBefore=app.snapshot().project;
    rejects([&]{app.import_riff_clip(unmapped,ppq,"Riff",clip,map);});CHECK(app.snapshot().project==unmappedBefore);auto plain=clip;plain.articulations.clear();const auto imported=app.import_riff_clip(unmapped,ppq,"Riff",plain,{});const auto mappedAfter=app.snapshot().project;
    const auto installed=std::ranges::find(mappedAfter.tracks,unmapped,&Track::id);CHECK(installed!=mappedAfter.tracks.end()&&!installed->articulations);
    CHECK(std::ranges::find(mappedAfter.clips,imported,&Clip::id)!=mappedAfter.clips.end());
    CHECK(app.undo()&&app.snapshot().project==unmappedBefore);CHECK(app.redo()&&app.snapshot().project==mappedAfter);
    // Markerless groove retains the chosen register after ordinary import,
    // and its original note pitch remains available for a neutral gesture.
    auto percentPlain=plain;percentPlain.notes.front().tessitura_percent=100;
    const auto percentId=app.import_riff_clip(unmapped,4*ppq,"Register only",percentPlain,{});
    const auto percentSnapshot=app.snapshot().project;
    const auto percentClip=std::ranges::find(percentSnapshot.clips,percentId,&Clip::id);
    CHECK(percentClip->midi->notes.front().pitch==60&&percentClip->midi->notes.front().tessitura_original_pitch==48&&percentClip->midi->notes.front().tessitura_percent==100);
    CHECK(app.undo()&&app.snapshot().project==mappedAfter);
    app.add_chord("C",0,4*ppq);app.add_chord("Dm",4*ppq,8*ppq);
    auto stepPlain=percentPlain;stepPlain.notes.front().pitch=52;stepPlain.notes.front().tessitura_chord_steps=true;
    const auto stepId=app.import_riff_clip(unmapped,4*ppq,"Markerless step",stepPlain,{});
    const auto stepSnapshot=app.snapshot().project;
    const auto stepClip=std::ranges::find(stepSnapshot.clips,stepId,&Clip::id);
    CHECK(stepClip->midi->notes.front().pitch==53&&stepClip->midi->notes.front().tessitura_original_pitch==52);
    CHECK(app.undo()&&app.undo()&&app.undo()&&app.snapshot().project==mappedAfter);
    auto different=map;different.rows.front().pitch=25;rejects([&]{app.import_riff_clip(unmapped,0,"Different",clip,different);});CHECK(app.snapshot().project==mappedAfter);
    // Ordinary imported pitches are retained immutably until explicit Apply.
    MidiClip original;original.length=4*ppq;
    original.notes={{{},0,ppq/2,48,90,0},{{},ppq,ppq/2,52,80,0},{{},2*ppq,ppq/2,24,70,0,true},{{},3*ppq,ppq/2,55,60,0}};
    original.events={{new_id(),100,2,0,1,79}};
    original.source_chords={{0,3*ppq,"C",parse_chord_harmony("C")}};
    const auto adaptive=app.import_riff_clip(unmapped,8*ppq,"Adaptive",original,{});
    app.add_chord("Dm",8*ppq,11*ppq);
    auto findClip=[&](){const auto snapshot=app.snapshot().project;return *std::ranges::find(snapshot.clips,adaptive,&Clip::id);};
    const auto sourceClip=findClip();const auto sourceNotes=sourceClip.midi->notes;
    app.set_clip_riff_adapt_enabled(adaptive,true);
    auto adjusted=app.adapted_riff_notes(adaptive);
    CHECK(adjusted.size()==4&&adjusted[0].pitch==50&&adjusted[1].pitch==53&&adjusted[2].pitch==24&&adjusted[3].pitch==55);
    for(std::size_t n=0;n<adjusted.size();++n){auto restored=adjusted[n];restored.pitch=sourceNotes[n].pitch;CHECK(restored==sourceNotes[n]);}
    CHECK(findClip().midi->notes==sourceNotes&&findClip().midi->events==sourceClip.midi->events);
    const auto enabled=app.snapshot().project;
    const auto schedule=audio::compile_midi_clips(enabled,std::array{track,unmapped});
    CHECK(std::ranges::any_of(schedule.back(),[](const auto& note){return note.pitch==53&&!note.smart_arranger_enabled;}));
    app.save_project(dir.path/"adapt.mrsproject");app.open_project(dir.path/"adapt.mrsproject");CHECK(app.snapshot().project==enabled);
    app.set_clip_riff_adapt_enabled(adaptive,false);CHECK(app.adapted_riff_notes(adaptive)==sourceNotes);
    CHECK(app.undo()&&app.adapted_riff_notes(adaptive)==adjusted);
    CHECK(app.redo()&&app.adapted_riff_notes(adaptive)==sourceNotes);
    app.set_clip_riff_adapt_enabled(adaptive,true);CHECK(app.adapted_riff_notes(adaptive)==adjusted);
    // Register preference is per selected note; original pitch and service
    // events remain untouched, and one command survives Undo/Redo and reopen.
    auto registerNotes=sourceNotes;registerNotes[0].riff_tessitura=38;registerNotes[1].riff_tessitura=38;
    app.set_midi_notes(adaptive,registerNotes);
    const auto registered=app.adapted_riff_notes(adaptive);
    CHECK(registered[0].pitch==38&&registered[1].pitch==41&&registered[2].pitch==24&&registered[3].pitch==55);
    CHECK(findClip().midi->notes==registerNotes);
    const auto registerProject=app.snapshot().project;
    app.save_project(dir.path/"register.mrsproject");app.open_project(dir.path/"register.mrsproject");
    CHECK(app.snapshot().project==registerProject&&app.adapted_riff_notes(adaptive)==registered);
    app.set_clip_riff_adapt_enabled(adaptive,false);CHECK(app.adapted_riff_notes(adaptive)==registerNotes);
    CHECK(app.undo()&&app.adapted_riff_notes(adaptive)==registered);
    app.set_midi_notes(adaptive,sourceNotes);
    CHECK(app.adapted_riff_notes(adaptive)==adjusted);
    // Relative tessitura raises lowest distinct pitches first, lowers highest
    // first; the centre always resolves from original notes, never last output.
    auto relativeNotes=sourceNotes;
    relativeNotes[0].tessitura_percent=50;relativeNotes[1].tessitura_percent=50;
    app.set_midi_notes(adaptive,relativeNotes);
    const auto positive=app.adapted_riff_notes(adaptive);
    CHECK(positive[0].pitch==62&&positive[1].pitch==53&&positive[2]==sourceNotes[2]&&positive[3]==sourceNotes[3]);
    CHECK(findClip().midi->notes==relativeNotes);
    relativeNotes[0].tessitura_percent=-50;relativeNotes[1].tessitura_percent=-50;
    app.set_midi_notes(adaptive,relativeNotes);
    const auto negative=app.adapted_riff_notes(adaptive);
    CHECK(negative[0].pitch==50&&negative[1].pitch==41);
    CHECK(app.undo()&&app.adapted_riff_notes(adaptive)==positive);
    CHECK(app.redo()&&app.adapted_riff_notes(adaptive)==negative);
    relativeNotes[0].tessitura_percent=100;relativeNotes[1].tessitura_percent=100;
    relativeNotes[0].tessitura_chord_steps=true;relativeNotes[1].tessitura_chord_steps=true;
    app.set_midi_notes(adaptive,relativeNotes);
    const auto stepped=app.adapted_riff_notes(adaptive);
    CHECK(stepped[0].pitch==62&&stepped[1].pitch==57); // D root octaves, F goes to A.
    relativeNotes[0].tessitura_group=1;relativeNotes[1].tessitura_group=2;
    app.set_midi_notes(adaptive,relativeNotes);
    const auto independent=app.adapted_riff_notes(adaptive);CHECK(independent[0].pitch==62&&independent[1].pitch==57);
    // Lock current group ranks before assigning a subset a new setting.
    // Previously the unselected high note became eligible (group shrank).
    auto stableNotes=sourceNotes;
    stableNotes[0].tessitura_percent=50;stableNotes[1].tessitura_percent=50;
    stableNotes[0].tessitura_group=3;stableNotes[1].tessitura_group=3;
    auto stableClip=findClip();const auto stableProject=app.snapshot().project;
    audio::lock_riff_tessitura_ranks(stableProject,stableClip,stableNotes);
    CHECK(stableNotes[0].tessitura_rank_percent==1&&stableNotes[1].tessitura_rank_percent==51);
    stableNotes[0].tessitura_percent=0;stableNotes[0].tessitura_group=0;stableNotes[0].tessitura_rank_percent=0;
    app.set_midi_notes(adaptive,stableNotes);
    const auto stableProjection=app.adapted_riff_notes(adaptive);
    CHECK(stableProjection[0].pitch==50&&stableProjection[1].pitch==53);
    app.set_midi_notes(adaptive,relativeNotes);
    const auto relativeProject=app.snapshot().project;
    app.save_project(dir.path/"relative.mrsproject");app.open_project(dir.path/"relative.mrsproject");
    CHECK(app.snapshot().project==relativeProject&&app.adapted_riff_notes(adaptive)==independent);
    app.set_clip_riff_adapt_enabled(adaptive,false);CHECK(app.adapted_riff_notes(adaptive)==relativeNotes);
    CHECK(app.undo()&&app.adapted_riff_notes(adaptive)==independent);
    relativeNotes[0].tessitura_percent=0;relativeNotes[1].tessitura_percent=0;
    relativeNotes[0].tessitura_chord_steps=false;relativeNotes[1].tessitura_chord_steps=false;
    relativeNotes[0].tessitura_group=0;relativeNotes[1].tessitura_group=0;
    app.set_midi_notes(adaptive,relativeNotes);CHECK(app.adapted_riff_notes(adaptive)==adjusted);
    const auto peer=app.import_riff_clip(unmapped,20*ppq,"Peer",original,{});
    const auto groupBefore=app.snapshot().project;
    app.toggle_clip_riff_adapt({adaptive,peer,imported}); // plain/unmarked clips remain untouched
    const auto groupOn=app.snapshot().project;
    CHECK(std::ranges::find(groupOn.clips,adaptive,&Clip::id)->midi->riff_adapt_enabled);
    CHECK(std::ranges::find(groupOn.clips,peer,&Clip::id)->midi->riff_adapt_enabled);
    CHECK(!std::ranges::find(groupOn.clips,imported,&Clip::id)->midi->riff_adapt_enabled);
    app.toggle_clip_riff_adapt({adaptive,peer});
    const auto groupOff=app.snapshot().project;
    CHECK(!std::ranges::find(groupOff.clips,adaptive,&Clip::id)->midi->riff_adapt_enabled);
    CHECK(!std::ranges::find(groupOff.clips,peer,&Clip::id)->midi->riff_adapt_enabled);
    CHECK(app.undo()&&app.snapshot().project==groupOn);
    CHECK(app.undo()&&app.snapshot().project==groupBefore);
    CHECK(app.undo()); // remove peer so remaining existing regression fixtures are unchanged
    // Arrangement G must materialize the current result even for a single clip.
    CHECK(app.merge_midi_clips({adaptive})==adaptive);
    CHECK(!findClip().midi->riff_adapt_enabled&&!findClip().smart_arranger_enabled&&findClip().midi->notes==adjusted&&findClip().midi->source_chords.empty());
    CHECK(findClip().midi->events==sourceClip.midi->events);

    CHECK(app.undo()&&app.adapted_riff_notes(adaptive)==adjusted&&findClip().midi->notes==sourceNotes);
    app.set_clip_riff_adapt_enabled(adaptive,false);
    CHECK(app.merge_midi_clips({adaptive})==adaptive&&findClip().midi->notes==sourceNotes&&findClip().midi->source_chords.empty());
    CHECK(app.undo()&&!findClip().midi->riff_adapt_enabled&&!findClip().midi->source_chords.empty());
    CHECK(app.undo()&&findClip().midi->riff_adapt_enabled);
    // Split/copy preserve source coordinates and IDs while the source harmony remains independent.
    const auto right=app.split_clip(adaptive,Timeline(enabled.time,enabled.sample_rate).to_samples(9*ppq));
    const auto split=app.snapshot().project;
    const auto& rightClip=*std::ranges::find(split.clips,right,&Clip::id);
    CHECK(rightClip.midi->source_offset==ppq&&rightClip.midi->source_chords==sourceClip.midi->source_chords&&rightClip.midi->riff_adapt_enabled);
    CHECK(app.undo());const auto duplicate=app.duplicate_clip(adaptive);
    const auto duplicated=app.snapshot().project;
    CHECK(std::ranges::find(duplicated.clips,duplicate,&Clip::id)->midi->source_chords==sourceClip.midi->source_chords);
    CHECK(app.undo());
    app.set_riff_source_chords(adaptive,{});CHECK(!findClip().midi->riff_adapt_enabled&&findClip().midi->source_chords.empty());
    rejects([&]{app.set_clip_riff_adapt_enabled(adaptive,true);});
    CHECK(app.undo()&&findClip().midi->riff_adapt_enabled&&findClip().midi->source_chords==sourceClip.midi->source_chords);
    // A manually marked legacy Bass clip is converted to actual pitches in
    // the same command; its source markers are now usable by Riff Adapt.
    const auto legacyTrack=app.add_instrument_track("Legacy Bass");
    app.select_smart_voicing_main(legacyTrack,legacyTrack);
    auto bass=app.snapshot().project.smart_arrangers.back();bass.type=SmartArrangerType::bass;
    app.set_smart_arranger(bass);
    const auto legacy=app.create_midi_clip(legacyTrack,8*ppq,ppq);
    app.set_clip_smart_arranger_enabled(legacy,true);
    app.set_midi_notes(legacy,{{new_id(),0,ppq/2,36,90,0}});
    const auto beforeLegacy=app.snapshot().project;
    app.set_riff_source_chords(legacy,{{0,ppq,"Dm",parse_chord_harmony("Dm")}});
    const auto converted=app.snapshot().project;
    const auto oldClip=std::ranges::find(converted.clips,legacy,&Clip::id);
    CHECK(!oldClip->smart_arranger_enabled&&!oldClip->midi->source_chords.empty()&&oldClip->midi->notes.front().pitch%12==2);
    app.set_clip_riff_adapt_enabled(legacy,true);
    CHECK(app.undo()&&app.undo()&&app.snapshot().project==beforeLegacy);
    // Same chord and missing source markers ignore legacy string limits.
    auto rangeProject=app.snapshot().project;
    auto& rangeBass=rangeProject.smart_arrangers.back();rangeBass.enabled=true;rangeBass.bass_strings=4;
    Clip ranged; ranged.track=legacyTrack;ranged.smart_arranger_enabled=false;ranged.midi=MidiClip{};
    ranged.midi->start=8*ppq;ranged.midi->riff_adapt_enabled=true;
    ranged.midi->source_chords={{0,ppq,"Dm",parse_chord_harmony("Dm")}};
    ranged.midi->notes={{new_id(),0,ppq/2,26,80,0},{new_id(),ppq,ppq/2,24,80,0,true},{new_id(),2*ppq,ppq/2,23,80,0}};
    auto fourString=audio::adapt_riff_notes(rangeProject,ranged,0.);
    CHECK(fourString[0].pitch==26&&fourString[1].pitch==24&&fourString[2].pitch==23);
    rangeBass.bass_strings=5;
    auto fiveString=audio::adapt_riff_notes(rangeProject,ranged,0.);
    CHECK(fiveString[0].pitch==26&&fiveString[1].pitch==24&&fiveString[2].pitch==23);
    // Markerless clips also keep their original register.
    rangeBass.bass_strings=4;
    ranged.midi->length=3*ppq;
    ranged.midi->source_chords.clear();
    CHECK(audio::adapt_riff_notes(rangeProject,ranged,0.)[0].pitch==26);
    ranged.midi->riff_adapt_enabled=false;
    CHECK(audio::adapt_riff_notes(rangeProject,ranged,0.)[0].pitch==26);
    rangeProject.clips={ranged};
    const auto ordinaryRange=audio::compile_midi_clips(rangeProject,std::array{legacyTrack});
    CHECK(ordinaryRange[0][0].pitch==26&&ordinaryRange[0][1].pitch==24&&ordinaryRange[0][2].pitch==23);
    auto& mappedBassTrack=*std::ranges::find(rangeProject.tracks,legacyTrack,&Track::id);
    mappedBassTrack.articulations=ArticulationMap{"Bass map","",10,30,{{"switch","Switch",0,26,70,-1,false}}};
    CHECK(audio::adapt_riff_notes(rangeProject,ranged,0.)[0].pitch==26);
    ranged.midi->notes[0].riff_source=RiffNoteHarmony{*parse_chord_harmony("Dm"),{},{}};
    CHECK(audio::adapt_riff_notes(rangeProject,ranged,0.)[0].pitch==26);
    CHECK(audio::bass_range_pitch(26,28)==38&&audio::bass_range_pitch(38,28)==38&&audio::bass_range_pitch(26,23)==26);
    // Captured context snapshots anticipations, including minor dominant function.
    Project capture=app.snapshot().project;capture.chords.clear();
    capture.chords={{new_id(),"F#m",0,ppq},{new_id(),"C#7",ppq,2*ppq},{new_id(),"F#m",2*ppq,3*ppq}};
    MidiClip take{0,3*ppq,0,{}};
    const auto markers=audio::capture_riff_source_chords(capture,take,ppq/4);
    CHECK(markers.size()==3&&markers[0].end==3*ppq/4&&markers[1].start==3*ppq/4&&markers[1].end==7*ppq/4&&markers[1].symbol=="C#7");
    CHECK(markers[1].next_harmony&&markers[1].next_harmony->root==6);
    // An actual anticipated attack at a wider earlier Pre-listen setting
    // must keep its source when the final setting is different.
    take.notes={{new_id(),ppq/2,120,49,80,0,false,false,RiffNoteHarmony{*parse_chord_harmony("C#7"),{},parse_chord_harmony("F#m")}}};
    const auto exactMarkers=audio::capture_riff_source_chords(capture,take,0.);
    CHECK(std::ranges::any_of(exactMarkers,[](const auto& m){return m.start<=ppq/2&&m.end>ppq/2&&m.harmony&&m.harmony->root==1;}));

}
void articulations(){
    Application app;app.new_project();
    const auto a=app.add_instrument_track("Keys A"),b=app.add_instrument_track("Keys B");
    const auto clip=app.create_midi_clip(a,0),other=app.create_midi_clip(b,0),note=new_id();
    app.set_midi_notes(clip,{{note,0,3*ppq,60,91,2}});
    app.set_midi_notes(other,{{new_id(),0,ppq,61,83,4}});
    ArticulationMap map{"Strings","a",10,30,{{"a","Long",0x436784,85,42,3,false},{"b","Short",0x9a3487,87,73,-1,true}}};
    CHECK(read_articulations(serialize_articulations(map))==map);
    app.set_articulation_map(a,map);
    map.rows.front().pitch=24;map.rows.front().channel=-1;
    app.set_articulation_map(b,map);
    const auto before=app.snapshot().project;
    CHECK(app.undo()&&!app.snapshot().project.tracks.back().articulations);
    CHECK(app.redo()&&app.snapshot().project==before);
    app.set_articulations(clip,{{0,ppq,"a"},{ppq,ppq,"b"}});
    const auto assigned=app.snapshot().project;
    CHECK(app.undo()&&app.snapshot().project==before);
    CHECK(app.redo()&&app.snapshot().project==assigned);
    app.set_articulations(clip,{{0,ppq,"a",0,111},{ppq,ppq,"b",0,17},{2*ppq,ppq,"b"}});
    const auto dynamic=app.snapshot().project;
    CHECK(serialize(dynamic).starts_with("MRS_CORE_SNAPSHOT 65")&&deserialize(serialize(dynamic))==dynamic);
    const auto rendered=audio::compile_midi_clips(dynamic,std::array{a,b});
    CHECK(rendered.front().size()==4&&rendered.front()[0].velocity==91&&rendered.front()[1].velocity==42&&
          rendered.front()[2].velocity==17&&rendered.front()[3].velocity==73);
    CHECK(app.undo()&&app.snapshot().project==assigned&&app.redo()&&app.snapshot().project==dynamic&&app.undo());
    app.set_articulations(clip,{{0,ppq,"b",1},{0,ppq,"a",0}},3);
    const auto layered=app.snapshot().project;
    CHECK(serialize(layered).starts_with("MRS_CORE_SNAPSHOT 64")&&deserialize(serialize(layered))==layered);
    CHECK(app.undo()&&app.snapshot().project==assigned&&app.redo()&&app.snapshot().project==layered&&app.undo());
    NoteEdit edit;edit.kind=NoteEditKind::transpose;edit.value=12;
    app.edit_midi_notes(clip,{note},edit);
    const auto p=app.snapshot().project;
    CHECK(p.clips.front().midi->notes.front().pitch==72);
    CHECK(p.clips.front().midi->articulations==assigned.clips.front().midi->articulations);
    Directory dir;
    const auto file=dir.path/"art.mrsproject";
    app.save_project(file);app.open_project(file);
    CHECK(app.snapshot().project==p);
    const auto lanes=audio::compile_midi_clips(p,std::array{a,b});
    audio::MidiPlayback player;
    using processing::MidiKind;
    processing::MidiBuffer log{};
    auto render=[&](Sample at,bool play=true){
        log.size=0;CHECK(player.render(at,64,play,log));
        for(std::size_t i=0;i<log.size;++i){
            const auto& e=log.events[i];
            std::cout<<at+e.offset<<" "<<(e.kind==MidiKind::note_on?"on ":"off ")<<int(e.channel)+1<<" "<<int(e.data1)<<" "<<int(e.data2)<<'\n';
        }
    };
    player.prepare(lanes[1]);render(0);
    CHECK(log.size==2&&log.events[0].data1==24&&log.events[0].channel==4);
    player.prepare(lanes[0]);render(0);
    CHECK(log.size==2&&log.events[0].data1==85&&log.events[0].channel==3&&log.events[0].data2==42);
    CHECK(log.events[1].data1==72&&log.events[1].data2==91);
    const Timeline timeline(p.time,p.sample_rate);
    const auto beat=timeline.to_samples(ppq),lead=static_cast<Sample>(p.sample_rate/100);
    render(64,false);CHECK(log.size==2&&log.events[0].kind==MidiKind::note_off&&log.events[1].kind==MidiKind::note_off);
    render(beat/2);CHECK(log.size==2&&log.events[0].data1==85);
    render(beat-lead);CHECK(log.size>=2&&log.events[log.size-2].data1==87&&log.events[log.size-2].channel==2);
    render(beat+64);CHECK(log.size>=2&&log.events[log.size-2].data1==87&&log.events[log.size-2].data2==73);
    render(0);CHECK(log.size==5&&log.events[2].kind==MidiKind::note_off&&log.events[3].data1==85);
    render(beat*2-64);render(beat*2);
    CHECK(log.size==1&&log.events[0].kind==MidiKind::note_off&&log.events[0].data1==87);
    render(beat*2+64,false);CHECK(log.size==2&&log.events[0].kind==MidiKind::note_off&&log.events[1].kind==MidiKind::note_off);
    // A later latch cannot cut a momentary interval short.
    player.prepare({{0,180,89,63,0,false,audio::NoteRole::momentary},
                    {64,86,24,80,0,false,audio::NoteRole::latch},{0,190,52,93,0}});
    render(0);CHECK(log.size==2&&log.events[0].data1==89);
    render(64);CHECK(log.size==2&&log.events[0].data1==24&&log.events[1].data1==24&&log.events[1].offset==22);
    render(128);CHECK(log.size==3&&log.events[0].data1==89&&log.events[0].offset==52&&log.events[1].data1==24&&log.events[1].kind==MidiKind::note_on&&log.events[1].offset==52);
    render(192,false);CHECK(log.size==1&&log.events[0].kind==MidiKind::note_off&&log.events[0].data1==24);
    for(const int laneIndex:{1,max_articulation_lanes-1}){
        player.prepare({{0,32,24,80,0,false,audio::NoteRole::latch,0},
                        {0,32,26,60,0,false,audio::NoteRole::latch,laneIndex}});
        render(0);CHECK(log.size==4&&log.events[0].data1==24&&log.events[1].data1==26);
        render(512);CHECK(log.size==4&&log.events[0].data1==24&&log.events[1].data1==26);
        render(576,false);CHECK(!log.size);
    }
    const auto later=app.create_midi_clip(a,6*ppq,2*ppq);
    app.set_midi_notes(later,{{new_id(),0,ppq,64,92,2}});
    auto extended=*std::ranges::find(p.tracks,a,&Track::id)->articulations;
    extended.rows.push_back({"c","Alternative",0x436784,86,42,3,false});
    app.set_articulation_map(a,extended);
    app.edit_track_articulations(a,{{clip,{{0,ppq,"c",1}}},{later,{{ppq,ppq,"b",1}}}},2);
    const auto shared=app.snapshot().project;
    CHECK(shared.clips.front().midi->articulation_lanes==2&&shared.clips.back().midi->articulation_lanes==2);
    CHECK(shared.clips[1].midi->articulation_lanes==1&&deserialize(serialize(shared))==shared);
    CHECK(app.undo()&&app.redo()&&app.snapshot().project==shared);
    player.prepare(audio::compile_midi_clips(shared,std::array{a,b})[0]);
    render(beat*4-32);CHECK(log.size==4&&std::ranges::count(log.view(),32u,&processing::MidiEvent::offset)==2);
    render(beat*5);CHECK(log.size==0);
    render(beat*6);CHECK(log.size==2&&log.events[0].data1==85&&log.events[1].data1==64);
    app.create_midi_clip(a,10*ppq);
    CHECK(app.snapshot().project.clips.back().midi->articulation_lanes==2);
    const auto oldProject=app.snapshot().project;
    const std::vector<std::string> labels{"Palm Mute","Sustain","","Part \"4\""};
    app.edit_track_articulations(a,{{clip,{{0,ppq,"c",8}}}},9,labels);
    const auto wide=app.snapshot().project;
    CHECK(serialize(wide).starts_with("MRS_CORE_SNAPSHOT 67\n"));
    CHECK(deserialize(serialize(wide))==wide);
    CHECK(std::ranges::find(wide.tracks,a,&Track::id)->articulation_lane_names==labels);
    CHECK(app.undo()&&app.snapshot().project==oldProject);
    CHECK(app.redo()&&app.snapshot().project==wide);

}
void drum_maps() {
    Application app;
    app.new_project();
    const auto track = app.add_instrument_track("Drums");
    const auto audio = app.add_audio_track("Audio");
    const auto clip = app.create_midi_clip(track, 0);
    app.set_midi_notes(clip, {{new_id(), 17, 99, 36, 111, 9}, {new_id(), 120, 200, 127, 3, 0}});
    app.set_midi_events(clip, {{new_id(), 12, 2, 9, 4, 92}});
    const auto original = app.snapshot().project;
    DrumMapProfile p;
    p.id = new_id(); p.name = "Base";
    p.categories = {{{"toms"}, "Toms", {{{"floor"}, "Floor", {{{"hit"}, "Hit", 36, 9, {}}}}}}};
    DrumMapBinding binding{p, {{"toms"}, {"floor"}}};
    rejects([&] { app.set_track_drum_map(audio, binding); });
    CHECK(app.snapshot().project == original);
    auto oversized = binding;
    auto& rows = oversized.snapshot.categories.front().instruments.front().articulations;
    for (int i = 0; i < 64; ++i)
        rows.push_back({new_id(), "Hit", 36, 9, std::vector<std::string>(32, std::string(256, '\\'))});
    const auto before_invalid = app.services().projects->state();
    rejects([&] { app.set_track_drum_map(track, oversized); });
    CHECK(app.services().projects->state().revision == before_invalid.revision && app.snapshot().project == original);
    app.set_track_drum_map(track, binding);
    const auto assigned = app.snapshot().project;
    CHECK(assigned.tracks.front().drum_map == binding && assigned.clips == original.clips);
    CHECK(app.history_preserves_plugins(false) && app.undo() && app.snapshot().project == original);
    CHECK(app.history_preserves_plugins(true) && app.redo() && app.snapshot().project == assigned);
    app.set_track_drum_map(track, {});
    CHECK(app.snapshot().project == original && app.undo());
    Directory dir;
    const auto file = dir.path / "Drums.mrsproject", copy = dir.path / "Copy.mrsproject";
    app.save_project(file);
    app.open_project(file);
    CHECK(app.snapshot().project == assigned);
    app.save_project(copy);
    app.open_project(copy);
    CHECK(app.snapshot().project == assigned);
    CHECK(persistence::load_project(file).project == assigned);
}
void track_folders(){
    Application app;app.disconnect();app.new_project();const auto a=app.add_audio_track("A"),b=app.add_audio_track("B");
    const auto id=app.create_track_folder("Drums",{a,b});app.update_track_folder(id,"Rhythm",true);
    CHECK(app.services().projects->state().project->folders.back().collapsed);CHECK(app.history_preserves_plugins(false));CHECK(app.undo()&&app.redo());
    app.link_folder_bus(id,{},true);const auto linked=*app.services().projects->state().project;const auto bus=*linked.folders.back().bus;
    CHECK(linked.tracks.size()==3&&linked.tracks[0].output==bus&&linked.tracks[1].output==bus);
    CHECK(app.undo()&&app.services().projects->state().project->tracks.size()==2);CHECK(app.redo());
    Directory dir;app.save_project(dir.path/"folders.mrsproject");app.open_project(app.path());CHECK(*app.services().projects->state().project==linked);
    app.play();eventually([&]{return app.engine()->state().playback==PlaybackState::playing;});const auto generation=app.insert_generation();
    app.update_track_folder(id,"Playing folder",false);CHECK(app.engine()->state().playback==PlaybackState::playing&&app.insert_generation()==generation);
    CHECK(app.undo()&&app.redo()&&app.engine()->state().playback==PlaybackState::playing);
    app.remove_track_folder(id);CHECK(app.services().projects->state().project->folders.empty()&&app.services().projects->state().project->tracks[0].output==bus);
    CHECK(app.undo());app.pause();eventually([&]{return app.engine()->state().playback!=PlaybackState::playing;});
    app.remove_track(bus);CHECK(!app.services().projects->state().project->folders.back().bus);CHECK(app.undo());
}
void remove_tracks(){
    Directory dir;Application app;app.disconnect();app.new_project();
    const auto a=app.add_audio_track("Keep"),b=app.add_audio_track("Remove"),c=app.add_instrument_track("Keys");
    const auto midi=app.create_midi_clip(c,0);(void)midi;
    const auto folder=app.create_track_folder("Group",{a,b});app.link_folder_bus(folder,{},true);
    const auto before=*app.services().projects->state().project;const auto bus=*before.folders.back().bus;
    const auto revision=app.services().projects->state().revision;
    app.remove_tracks({b,c,bus});const auto after=*app.services().projects->state().project;
    CHECK(app.services().projects->state().revision==revision+1&&after.tracks.size()==1&&after.tracks.front().id==a);
    CHECK(after.clips.empty()&&!after.tracks.front().output&&!after.folders.back().bus);
    CHECK(app.undo()&&*app.services().projects->state().project==before);
    CHECK(app.redo()&&*app.services().projects->state().project==after);
    const auto stable=app.services().projects->state();rejects([&]{app.remove_tracks({a,Id{"missing"}});});
    CHECK(app.services().projects->state().revision==stable.revision&&app.services().projects->state().project==stable.project);
    app.save_project(dir.path/"Removed.mrsproject");app.open_project(app.path());CHECK(*app.services().projects->state().project==after);
}
void workspaces() {
    Application app; auto services = app.services(); auto graph = app.graphs(); auto engine = app.engine();
    for (auto w : {Workspace::arrange,Workspace::mix,Workspace::edit,Workspace::live}) {
        app.workspace(w); CHECK(app.workspace() == w && app.services().projects == services.projects &&
            app.services().transport == services.transport && app.graphs() == graph && app.engine() == engine);
    }
    app.rename_track(services.projects->state().project->tracks.front().id,"From Arrange");
    CHECK(app.musical().state().project->tracks.front().name == "From Arrange");
    CHECK(services.projects->undo() && app.musical().state().project->tracks.front().name == "Demo tone");
    CHECK(services.projects->redo()); rejects([&] { app.workspace(static_cast<Workspace>(10)); });
}
void transport() {
    Application app; app.play();
    // Do not pump the application/UI: audio callback must continue independently.
    eventually([&] { return app.engine()->state().sample >= 1024; });
    app.poll(); CHECK(app.musical().state().transport.playback == PlaybackState::playing);
    app.pause(); eventually([&] { return app.engine()->state().playback == PlaybackState::paused; });
    const auto sample = app.engine()->state().sample; std::this_thread::sleep_for(std::chrono::milliseconds(10)); CHECK(app.engine()->state().sample == sample);
    app.musical().seek_section({"section-verse"}); eventually([&] { return app.engine()->state().sample > sample; });
    app.poll(); CHECK(app.musical().state().current_section->name == "Verse");
    app.musical().loop_section({"section-verse"}); eventually([&] { return app.engine()->state().loop.has_value(); });
    app.stop(); eventually([&] { return app.engine()->state().sample == 0 && app.engine()->state().playback == PlaybackState::stopped; });
    app.poll(); CHECK(app.musical().state().transport.sample == 0);
    rejects([&] { app.seek(-1); });
}
void freeze_recovery() {
    Directory dir;
    const auto media = dir.path / "freeze.wav";
    const auto rendered = audio::export_native_float_wav(media,48000,64,[&](const auto& sink){
        std::array<float,128> block{};sink.write_stereo(block);
        return audio::OfflineRenderResult{true,64,0.f};
    });
    CHECK(rendered.completed && rendered.frames == 64);
    const auto text = [](const std::filesystem::path& path){
        const auto value=path.u8string();return std::string(reinterpret_cast<const char*>(value.data()),value.size());
    };
    NativeInsert synth;synth.id=new_id();synth.kind=InsertKind::vst3;
    synth.plugin_path="C:/missing/VSTi.vst3";synth.class_id=std::string(32,'A');
    Project project;project.id=new_id();project.time=demo_project().time;
    // A frozen track no longer owns the instrument insert in its live chain.
    Track track{new_id(),"Keys",TrackKind::instrument,{}};
    project.tracks.push_back(track);
    Clip frozen{new_id(),track.id,"Instrument Freeze",0,64,0,text(media)};
    project.clips.push_back(frozen);
    Clip original;original.id=new_id();original.track=track.id;original.name="Keys MIDI";
    original.midi=MidiClip{0,480,0,{MidiNote{new_id(),0,240,60,100,0}},{}};
    project.instrument_freezes.push_back(InstrumentFreeze{track.id,frozen.id,0,64,FreezeMode::instrument_only,{synth},{original}});
    project.validate();
    auto document = persistence::demo_document();document.project = project;
    document.mixer = {{track.id,1,0,false,false}};document.actions.clear();document.live_notes.clear();
    document.validate();
    const auto file = dir.path / "freeze.mrsproject";
    persistence::save_project(file,document);
    { Application app;app.open_project(file);
      CHECK(app.services().projects->state().project->freeze_for(track.id) != nullptr);
      CHECK(app.waveform_error().empty()); }
    std::filesystem::remove(media);
    { Application app;app.open_project(file);
      const auto p = app.services().projects->state().project;
      CHECK(p->freeze_for(track.id) == nullptr);
      CHECK(p->tracks.front().inserts.size() == 1 && p->tracks.front().inserts.front().id == synth.id);
      CHECK(p->clips.size() == 1 && p->clips.front().id == original.id && p->clips.front().midi.has_value());
      CHECK(app.waveform_error().find("restored") != std::string::npos); }
    // The model itself never loses the original MIDI or instrument state.
    CHECK(document.project.freeze_for(track.id) != nullptr &&
          document.project.freeze_for(track.id)->originals.front().id == original.id);
}
void project_versions(){
    namespace fs=std::filesystem;
    Directory dir;Application app;app.new_project(48000);
    rejects([&]{app.create_project_version("Unsaved");});
    const auto wav1=dir.path/"one.wav",wav2=dir.path/"two.wav";
    wav_tone(wav1,1,48000,48000);wav_tone(wav2,2,48000,48000);
    app.import_wav(wav1);app.queue_wav_import({wav2});
    eventually([&]{app.poll();return !app.wav_import_status().busy;});
    const auto midi=app.add_instrument_track("MIDI");
    const auto clip=app.create_midi_clip(midi,0,ppq);
    app.set_midi_notes(clip,{{new_id(),0,ppq/2,36,95,0}});
    const auto source=dir.path/"camera.mov";std::ofstream(source)<<"external camera";
    app.set_video({{source.string(),0,0,48000,48000,25,true}});
    const auto original=dir.path/"Song"/"Song.mrsproject";
    app.save_project(original);
    auto doc=app.snapshot();
    // Opaque unavailable ARA data and native processor state are still saved.
    AraBinding binding;binding.source=doc.project.clips.front().source;binding.persistent_id="version-ara";
    binding.module=(dir.path/"missing-ara.vst3").string();binding.class_id="missing-class";binding.factory_id="factory";
    binding.version="1";binding.archive_id="opaque";binding.archive={std::byte{1},std::byte{3}};
    binding.component_state={std::byte{7}};binding.controller_state={std::byte{8}};
    binding.checksum=17;binding.source_checksum=99;doc.project.ara_bindings={binding};
    NativeInsert plugin;plugin.id=new_id();plugin.kind=InsertKind::gain;plugin.gain=.8f;
    doc.project.tracks.front().inserts.push_back(plugin);
    persistence::save_project(original,doc);app.open_project(original);
    const auto first=persistence::load_project(original);
    const auto originalHash=sha256_file(original),backupHash=sha256_file(original.string()+".bak");
    const auto media=original.parent_path()/"Media",mixdown=original.parent_path()/"Mixdown";
    const auto files=[&](const fs::path& folder){
        std::map<fs::path,std::string> result;
        for(const auto& entry:fs::recursive_directory_iterator(folder))
            if(entry.is_regular_file())result.emplace(entry.path().lexically_relative(folder),sha256_file(entry.path()));
        return result;
    };
    wav_tone(mixdown/"mix.wav",2,48000,48000);
    const auto beforeMedia=files(media),beforeMix=files(mixdown);
    CHECK(beforeMedia.size()==2&&beforeMix.size()==1);
    auto mix=first.project.tracks.front().mix;mix.gain=.5f;
    app.set_track_mix(first.project.tracks.front().id,mix);
    CHECK(app.dirty());
    auto oldRecovery=first;oldRecovery.generation+=1;
    persistence::save_autosave(original,oldRecovery);
    const auto autosaveHash=sha256_file(original.string()+".autosave");
    rejects([&]{app.create_project_version("Song");});
    rejects([&]{app.create_project_version("../escape");});
    rejects([&]{app.create_project_version("NUL");});
    std::ofstream(original.parent_path()/"Orphan.mrsproject.autosave")<<"not ours";
    rejects([&]{app.create_project_version("Orphan");});
    const auto version=app.create_project_version("Alternative 2");
    CHECK(version==original.parent_path()/"Alternative 2.mrsproject"&&app.path()==original&&app.dirty());
    CHECK(sha256_file(original)==originalHash&&sha256_file(original.string()+".bak")==backupHash&&
        sha256_file(original.string()+".autosave")==autosaveHash);
    CHECK(files(media)==beforeMedia&&files(mixdown)==beforeMix&&sha256_file(source)==sha256("external camera"));
    const auto variant=persistence::load_project(version);
    CHECK(variant.project.id!=first.project.id&&variant.project.title=="Alternative 2");
    CHECK(variant.project.tracks.front().mix==mix&&variant.project.clips==first.project.clips);
    CHECK(variant.project.video==first.project.video&&variant.project.ara_bindings==first.project.ara_bindings);
    CHECK(variant.project.tracks.front().inserts==first.project.tracks.front().inserts);
    const auto variantHash=sha256_file(version);
    rejects([&]{app.create_project_version("Alternative 2.mrsproject");});
    rejects([&]{persistence::create_project(version,first);});
    CHECK(sha256_file(version)==variantHash);
    app.open_project(version);CHECK(!app.dirty()&&app.path()==version&&app.snapshot().project.id==variant.project.id);
    app.rename_track(variant.project.tracks.front().id,"Alternative track");app.save_project(version);
    const auto secondHash=sha256_file(version);
    auto recovery=app.snapshot();recovery.generation+=1;persistence::save_autosave(version,recovery);
    CHECK(persistence::recover_project(version).document.project.id==variant.project.id);
    CHECK(persistence::recover_project(original).document.project.id==first.project.id);
    rejects([&]{persistence::save_autosave(original,recovery);});
    app.open_project(original);CHECK(app.snapshot().project.tracks.front().mix==first.project.tracks.front().mix);
    app.rename_track(first.project.tracks.front().id,"Original track");app.save_project(original);
    CHECK(sha256_file(version)==secondHash);
    app.open_project(version);CHECK(app.snapshot().project.tracks.front().name=="Alternative track");
    const auto independent=project_folder_file(dir.path/"Independent.mrsproject");app.save_project(independent);
    CHECK(independent.parent_path()!=original.parent_path()&&files(independent.parent_path()/"Media")==beforeMedia&&
        files(independent.parent_path()/"Mixdown")==beforeMix);
    CHECK(persistence::load_project(independent).project.video==first.project.video);
}
void files() {
    project_versions();
    Directory dir; Application app; auto path = dir.path / std::filesystem::path(std::u8string(u8"Песня.mrsproject"));
    auto id = app.services().projects->state().project->id; app.save_project(path); CHECK(!app.dirty());
    app.rename_track(app.services().projects->state().project->tracks.front().id,"Saved"); CHECK(app.dirty()); app.save_project(path);
    auto graph = app.graphs()->state().graph; app.workspace(Workspace::live); app.open_project(path);
    CHECK(app.services().projects->state().project->id == id && app.services().projects->state().project->tracks.front().name == "Saved");
    CHECK(app.graphs()->state().graph->id == graph->id && app.workspace() == Workspace::live && !app.dirty());
    CHECK(app.services().transport->state().playback == PlaybackState::stopped);
    auto snapshot = app.snapshot(); snapshot.extensions = {{"FUTR","opaque"}};
    auto second = dir.path / "future.mrsproject"; persistence::save_project(second,snapshot);
    app.open_project(second); app.rename_track(app.services().projects->state().project->tracks.front().id,"Future"); app.save_project(second);
    CHECK(persistence::load_project(second).extensions == snapshot.extensions);
    auto before = app.services().projects; rejects([&] { app.open_project(dir.path / "missing"); }); CHECK(app.services().projects == before);
    { std::ofstream out(dir.path / "broken"); out << "bad"; }
    rejects([&] { app.open_project(dir.path / "broken"); }); CHECK(app.services().projects == before);
    app.demo(); CHECK(app.dirty() && app.path().empty());
    auto opaque=app.snapshot();AraBinding binding;binding.source=opaque.project.clips.front().source;binding.persistent_id="saved-ara-id";binding.module=(dir.path/"missing-ara.vst3").string();binding.class_id="missing-class";binding.factory_id="factory";binding.version="1";binding.archive_id="opaque";binding.archive={std::byte{0},std::byte{255},std::byte{42}};binding.component_state={std::byte{7}};binding.controller_state={std::byte{8}};binding.checksum=17;binding.source_checksum=99;opaque.project.ara_bindings={binding};
    const auto araFile=dir.path/"opaque-ara.mrsproject";persistence::save_project(araFile,opaque);app.open_project(araFile);app.save_project(araFile);CHECK(persistence::load_project(araFile).project.ara_bindings==opaque.project.ara_bindings); // also runs with ARA OFF/no SDK
}
void wav(const std::filesystem::path& path, std::uint16_t channels = 2,std::uint32_t rate=44100) {
    // Exact PCM16 stereo RIFF fixture at a non-default sample rate.
    std::ofstream f(path,std::ios::binary);
    auto u16 = [&](std::uint16_t value) { for (int i = 0; i < 2; ++i) f.put(static_cast<char>((value >> (8*i)) & 255)); };
    auto u32 = [&](std::uint32_t value) { for (int i = 0; i < 4; ++i) f.put(static_cast<char>((value >> (8*i)) & 255)); };
    f.write("RIFF",4); u32(36+4000); f.write("WAVEfmt ",8); u32(16); u16(1); u16(channels); u32(rate); u32(rate*channels*2); u16(static_cast<std::uint16_t>(channels*2)); u16(16);
    f.write("data",4); u32(4000); for (int i = 0; i < 2000; ++i) u16(4000);
}
void wav_tone(const std::filesystem::path& path,std::uint16_t channels,std::uint32_t rate,std::uint32_t frames){
    std::ofstream f(path,std::ios::binary);
    const auto bytes=frames*channels*2;
    const auto u16=[&](std::uint16_t value){for(int i=0;i<2;++i)f.put(static_cast<char>((value>>(8*i))&255));};
    const auto u32=[&](std::uint32_t value){for(int i=0;i<4;++i)f.put(static_cast<char>((value>>(8*i))&255));};
    f.write("RIFF",4);u32(36+bytes);f.write("WAVEfmt ",8);u32(16);u16(1);u16(channels);
    u32(rate);u32(rate*channels*2);u16(static_cast<std::uint16_t>(channels*2));u16(16);
    f.write("data",4);u32(bytes);
    for(std::uint32_t frame=0;frame<frames;++frame){
        const auto value=static_cast<std::int16_t>(std::lround(12000.0*std::sin(2.0*std::numbers::pi*220.0*frame/rate)));
        for(std::uint16_t channel=0;channel<channels;++channel)u16(static_cast<std::uint16_t>(value));
    }
}
class ManualDevice final : public audio::IAudioDevice {
public:
    std::vector<audio::DeviceInfo> enumerate() override { if (phase_ != audio::DevicePhase::closed) throw std::runtime_error("driver cannot enumerate an open stream"); return {{0,"Manual render test",{"Mic","Line","DI","Aux"},{"L","R","Cue 1","Cue 2"},32,2048,128,-1}}; }
    void control_panel(int) override {}
    audio::DeviceConfig last_config{};
    unsigned opens{},stops{};
    void open(const audio::DeviceConfig& c,std::shared_ptr<audio::AudioEngine>) override { last_config=c; ++opens; phase_ = audio::DevicePhase::open; }
    void start() override { phase_ = audio::DevicePhase::running; }
    void stop() override { if (fail_stop_) throw std::runtime_error("test driver stop failure"); ++stops;phase_ = audio::DevicePhase::stopped; }
    void fail_driver() { phase_ = audio::DevicePhase::error; fail_stop_ = true; }
    void close() noexcept override { phase_ = audio::DevicePhase::closed; }
    audio::DeviceStatus status() override { return {phase_,44100,0,0,0,{}}; }
private:
    audio::DevicePhase phase_{audio::DevicePhase::closed};
    bool fail_stop_{};
};
void clip_render_stretch(){
    Directory dir;const auto source=dir.path/"stretched-mono.wav";wav_tone(source,1,44100,44100);
    Application app;app.import_wav(source);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    const auto original=app.snapshot().project.clips.front();
    stretch::Parameters params;params.duration_ratio=1.25;params.semitones=3;params.cents=7;
    app.set_clip_stretch(original.id,params);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(app.stretch_status().message!="Time / pitch ready"&&std::chrono::steady_clock::now()<deadline){
        try{app.poll();}
        catch(const std::runtime_error& e){if(std::string(e.what())!="audio state busy; poll again")throw;}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!app.stretch_status().busy&&app.stretch_status().message=="Time / pitch ready");
    const auto settle=[&]{
        std::array<float,256> output{};
        for(int i=0;i<24;++i){
            app.engine()->process(nullptr,output.data(),128);
            try{app.poll();}
            catch(const std::runtime_error& e){if(std::string(e.what())!="audio state busy; poll again")throw;}
        }
    };
    settle();
    const auto stretched=app.snapshot().project.clips.front();
    CHECK(stretched.length>original.length&&stretched.stretch.has_value());
    // Render in Place deliberately excludes Master processing. Build a neutral
    // reference, then restore a non-unity Master gain before rendering so this
    // comparison verifies that the clip render does not bake the Master graph.
    const auto masterGraph=app.graphs()->state().graph;
    processing::GraphState neutralMaster;neutralMaster.id=new_id();neutralMaster.patch_name="Neutral reference";
    app.graphs()->replace(std::move(neutralMaster));
    std::vector<float> baseline;
    CHECK(app.export_master(0,stretched.length,{[&](std::span<const float> block){baseline.insert(baseline.end(),block.begin(),block.end());}}).completed);
    settle();
    app.graphs()->replace(*masterGraph);
    const std::array<Id,1> selected{stretched.id};
    auto plan=app.prepare_clip_render(selected);
    CHECK(plan->channels()==1&&plan->render().completed);
    app.finish_clip_render(plan,true);settle();
    const auto rendered=app.snapshot().project.clips.front();
    CHECK(rendered.id==plan->rendered_clip()&&rendered.length==stretched.length&&!rendered.stretch);
    const auto data=audio::load_wav(rendered.source);
    CHECK(data.channels==1&&data.frames()==stretched.length&&baseline.size()==data.samples.size()*2);
    for(std::size_t frame=0;frame<data.samples.size();++frame)
        CHECK(std::abs(data.samples[frame]-baseline[frame*2])<1e-6f);
}

void tempo(){
    Directory dir;Application app;app.new_project(48000);const auto id=app.add_instrument_track("Tempo keys");app.create_midi_clip(id,0,8*ppq);app.add_section("Verse",0,4*ppq);app.add_marker("Cue",ppq,MarkerKind::cue);const auto audioFile=dir.path/"Tempo.wav";wav(audioFile,2,48000);app.import_wavs({audioFile});
    struct Device final:audio::IAudioDevice{
        bool fail{},fail_always{};int starts{},stops{};audio::DevicePhase phase{audio::DevicePhase::closed};
        std::vector<audio::DeviceInfo> enumerate()override{return {{0,"Timing fixture",{"Mic"},{"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const audio::DeviceConfig&,std::shared_ptr<audio::AudioEngine>)override{phase=audio::DevicePhase::open;}
        void start()override{++starts;if(fail||fail_always){fail=false;throw std::runtime_error("timing start failure");}phase=audio::DevicePhase::running;}
        void stop()override{++stops;phase=audio::DevicePhase::stopped;}void close()noexcept override{phase=audio::DevicePhase::closed;}
        audio::DeviceStatus status()override{return {phase,48000,0,0,0,{}};}
    };
    auto device=std::make_unique<Device>();auto* driver=device.get();app.connect(std::move(device),{0,48000,128,{}, {0,1}});
    std::array<float,256> out{};app.seek(34567);app.engine()->process(nullptr,out.data(),128);app.poll();app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();
    const auto original=*app.services().projects->state().project;const auto head=app.engine()->state();const auto generation=app.insert_generation(),midi_generation=app.engine()->midi_generation();
    auto map=original.time;map.tempos={{0,120},{4*ppq,90},{8*ppq,140}};unsigned events{};auto connection=app.services().projects->subscribe([&](const auto&){++events;});
    app.set_tempos(original.time,map.tempos);CHECK(app.services().projects->state().project->time==map&&events==1);
    CHECK(app.engine()->state().sample==head.sample&&app.engine()->state().playback==head.playback&&app.insert_generation()==generation&&app.engine()->midi_generation()==midi_generation);
    auto preserved=*app.services().projects->state().project;preserved.time=original.time;CHECK(preserved==original&&app.history_preserves_plugins(false));CHECK(app.undo()&&app.redo());
    auto before=app.services().projects->state();const auto event_count=events;auto changed=map;changed.tempos.front().bpm=150;driver->fail=true;rejects([&]{app.set_time_map(changed);});
    CHECK(app.services().projects->state().project==before.project&&app.services().projects->state().revision==before.revision&&events==event_count&&driver->phase==audio::DevicePhase::running&&app.engine()->state().sample==head.sample);
    struct FailingListener{bool* fail;unsigned* count;FailingListener(bool& f,unsigned& c):fail(&f),count(&c){}FailingListener(const FailingListener& other):fail(other.fail),count(other.count){if(*fail)throw std::runtime_error("publish preparation failure");}void operator()(const ProjectState&)const{++*count;}};
    bool failPublish=false;unsigned notified{};auto failing=app.services().projects->subscribe(FailingListener{failPublish,notified});failPublish=true;before=app.services().projects->state();rejects([&]{app.set_time_map(changed);});failPublish=false;
    CHECK(app.services().projects->state().revision==before.revision&&app.services().projects->state().project==before.project&&notified==0&&driver->phase==audio::DevicePhase::running);
    CHECK(app.undo());before=app.services().projects->state();driver->fail=true;rejects([&]{app.redo();});CHECK(app.services().projects->state().revision==before.revision&&app.services().projects->state().can_redo==before.can_redo);CHECK(app.redo());
    before=app.services().projects->state();app.set_time_map(map);CHECK(app.services().projects->state().revision==before.revision);
    rejects([&]{app.set_tempos(original.time,map.tempos);});auto invalid=map;invalid.tempos.erase(invalid.tempos.begin());rejects([&]{app.set_time_map(invalid);});invalid=map;invalid.tempos.push_back(invalid.tempos.back());rejects([&]{app.set_time_map(invalid);});invalid=map;invalid.tempos[0].bpm=std::numeric_limits<double>::quiet_NaN();rejects([&]{app.set_time_map(invalid);});invalid=map;invalid.tempos[0].bpm=1001;rejects([&]{app.set_time_map(invalid);});
    const auto stops=driver->stops;invalid=map;invalid.tempos.front().bpm=0;rejects([&]{app.set_time_map(invalid);});CHECK(driver->stops==stops&&app.services().projects->state().revision==before.revision);
    {Application high;high.new_project(768000);const auto originalState=high.services().projects->state();auto distant=originalState.project->time;distant.tempos={{0,1},{max_tick,120}};rejects([&]{high.set_time_map(distant);});CHECK(high.services().projects->state().revision==originalState.revision&&high.services().projects->state().project==originalState.project);}
    {Application distant;distant.new_project(48000);const auto initial=distant.services().projects->state();const auto sample=Timeline(initial.project->time,48000).to_samples(max_tick/2);distant.seek(sample);distant.engine()->process(nullptr,out.data(),128);distant.poll();auto fast=initial.project->time;fast.tempos={{0,1000}};rejects([&]{distant.set_time_map(fast);});CHECK(distant.services().projects->state().project==initial.project&&distant.services().projects->state().revision==initial.revision&&distant.engine()->state().sample==sample);}
    const auto loopSection=app.services().projects->state().project->sections.front().id;app.musical().loop_section(loopSection);app.engine()->process(nullptr,out.data(),128);rejects([&]{app.set_time_map(changed);});rejects([&]{app.undo();});app.musical().clear_loop();app.engine()->process(nullptr,out.data(),128);
    app.play();app.engine()->process(nullptr,out.data(),128);rejects([&]{app.set_time_map(changed);});app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();
    auto clicks=app.click_settings();clicks.playback=true;app.set_click_settings(clicks);
    for(Sample start:{Sample{95940},Sample{223940}}){app.seek(start);app.engine()->process(nullptr,out.data(),128);app.poll();audio::Metronome reference;reference.prepare(map,48000);app.play();for(int block=0;block<3;++block){app.engine()->process(nullptr,out.data(),128);for(int f=0;f<128;++f){const auto expected=reference.sample(start+block*128+f,true,clicks.accent,clicks.level/100.f);CHECK(out[2*f]==expected&&out[2*f+1]==expected);}}app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();}
    app.save_project(dir.path/"Tempo.mrsproject");const auto saved=app.snapshot().project;app.open_project(dir.path/"Tempo.mrsproject");CHECK(app.snapshot().project==saved);
    ProjectStore store{original};const UpdateTempoMap edit{original.time,map.tempos};auto transaction=store.prepare_transaction(&edit);const auto state=store.state();unsigned notifications{};auto observer=store.subscribe([&](const auto&){++notifications;});transaction->commit();CHECK(notifications==0&&store.state().project->time==map);transaction->rollback();CHECK(store.state().project==state.project&&store.state().revision==state.revision&&notifications==0);
    transaction=store.prepare_transaction(&edit);transaction->commit();transaction->finish();CHECK(notifications==1&&store.undo()&&*store.state().project==original);
}
void meter(){
    Directory dir;Application app;app.new_project(48000);const auto id=app.add_instrument_track("Meter keys");app.create_midi_clip(id,0,8*ppq);app.add_section("Verse",0,4*ppq);app.add_marker("Cue",ppq,MarkerKind::cue);const auto audioFile=dir.path/"Meter.wav";wav(audioFile,2,48000);app.import_wavs({audioFile});
    struct Device final:audio::IAudioDevice{
        bool fail{},fail_always{};int starts{},stops{};audio::DevicePhase phase{audio::DevicePhase::closed};
        std::vector<audio::DeviceInfo> enumerate()override{return {{0,"Meter fixture",{"Mic"},{"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const audio::DeviceConfig&,std::shared_ptr<audio::AudioEngine>)override{phase=audio::DevicePhase::open;}
        void start()override{++starts;if(fail||fail_always){fail=false;throw std::runtime_error("meter start failure");}phase=audio::DevicePhase::running;}
        void stop()override{++stops;phase=audio::DevicePhase::stopped;}void close()noexcept override{phase=audio::DevicePhase::closed;}
        audio::DeviceStatus status()override{return {phase,48000,0,0,0,{}};}
    };
    auto device=std::make_unique<Device>();auto* driver=device.get();app.connect(std::move(device),{0,48000,128,{}, {0,1}});
    std::array<float,256> out{};app.seek(34567);app.engine()->process(nullptr,out.data(),128);app.poll();app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();
    const auto original=*app.services().projects->state().project;const auto head=app.engine()->state();const auto generation=app.insert_generation(),midi_generation=app.engine()->midi_generation();
    auto map=original.time;map.meters={{1,4,4},{3,6,8},{5,3,4}};unsigned events{};auto connection=app.services().projects->subscribe([&](const auto&){++events;});
    app.set_meters(original.time,map.meters);CHECK(app.services().projects->state().project->time==map&&events==1);
    CHECK(app.engine()->state().sample==head.sample&&app.engine()->state().playback==head.playback&&app.insert_generation()==generation&&app.engine()->midi_generation()==midi_generation);
    auto preserved=*app.services().projects->state().project;preserved.time=original.time;CHECK(preserved==original&&app.history_preserves_plugins(false));CHECK(app.undo()&&app.redo());
    auto before=app.services().projects->state();const auto event_count=events;auto changed=map;changed.meters.front().numerator=2;driver->fail=true;rejects([&]{app.set_time_map(changed);});
    CHECK(app.services().projects->state().project==before.project&&app.services().projects->state().revision==before.revision&&events==event_count&&driver->phase==audio::DevicePhase::running&&app.engine()->state().sample==head.sample);
    struct FailingListener{bool* fail;unsigned* count;FailingListener(bool& f,unsigned& c):fail(&f),count(&c){}FailingListener(const FailingListener& other):fail(other.fail),count(other.count){if(*fail)throw std::runtime_error("publish preparation failure");}void operator()(const ProjectState&)const{++*count;}};
    bool failPublish=false;unsigned notified{};auto failing=app.services().projects->subscribe(FailingListener{failPublish,notified});failPublish=true;before=app.services().projects->state();rejects([&]{app.set_time_map(changed);});failPublish=false;
    CHECK(app.services().projects->state().revision==before.revision&&app.services().projects->state().project==before.project&&notified==0&&driver->phase==audio::DevicePhase::running);
    CHECK(app.undo());before=app.services().projects->state();driver->fail=true;rejects([&]{app.redo();});CHECK(app.services().projects->state().revision==before.revision&&app.services().projects->state().can_redo==before.can_redo);CHECK(app.redo());
    before=app.services().projects->state();app.set_time_map(map);CHECK(app.services().projects->state().revision==before.revision);
    CHECK(Timeline(map,48000).to_ticks({5,1,0})==14*ppq);app.set_meters(map,changed.meters);CHECK(Timeline(app.services().projects->state().project->time,48000).to_ticks({5,1,0})==10*ppq);auto kept=*app.services().projects->state().project;kept.time=map;CHECK(kept==*before.project);CHECK(app.undo());
    before=app.services().projects->state();rejects([&]{app.set_meters(original.time,map.meters);});
    for(auto invalid:std::vector<TimeMap>{[&]{auto t=map;t.meters.erase(t.meters.begin());return t;}(),[&]{auto t=map;t.meters.push_back(t.meters.back());return t;}(),[&]{auto t=map;t.meters[1].denominator=3;return t;}(),[&]{auto t=map;t.meters[1].numerator=65;return t;}(),[&]{auto t=map;t.meters[1].numerator=0;return t;}(),[&]{auto t=map;t.meters[1].bar=0;return t;}(),[&]{auto t=map;t.meters.push_back({max_tick,64,1});return t;}()}){const auto stops=driver->stops;rejects([&]{app.set_time_map(invalid);});CHECK(driver->stops==stops&&app.services().projects->state().revision==before.revision);}
    {Application high;high.new_project(768000);high.disconnect();auto slow=high.services().projects->state().project->time;slow.tempos={{0,1}};high.set_time_map(slow);auto time=slow;time.meters={{1,4,4},{max_tick/4000,4,4}};const auto prior=high.services().projects->state();rejects([&]{high.set_meters(prior.project->time,time.meters);});CHECK(high.services().projects->state().revision==prior.revision);}
    const auto loopSection=app.services().projects->state().project->sections.front().id;app.musical().loop_section(loopSection);app.engine()->process(nullptr,out.data(),128);rejects([&]{app.set_time_map(changed);});rejects([&]{app.undo();});app.musical().clear_loop();app.engine()->process(nullptr,out.data(),128);
    app.play();app.engine()->process(nullptr,out.data(),128);rejects([&]{app.set_time_map(changed);});app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();
    auto clicks=app.click_settings();clicks.playback=true;app.set_click_settings(clicks);
    for(Sample start:{Sample{191940},Sample{335940}}){app.seek(start);app.engine()->process(nullptr,out.data(),128);app.poll();audio::Metronome reference;reference.prepare(map,48000);app.play();for(int block=0;block<3;++block){app.engine()->process(nullptr,out.data(),128);for(int f=0;f<128;++f){const auto expected=reference.sample(start+block*128+f,true,clicks.accent,clicks.level/100.f);CHECK(out[2*f]==expected&&out[2*f+1]==expected);}}app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();}
    const auto audioTrack=app.services().projects->state().project->tracks.back().id;app.set_track_input(audioTrack,0);app.set_track_armed(audioTrack,true);clicks.count_bars=1;app.set_click_settings(clicks);app.seek(192000);app.engine()->process(nullptr,out.data(),128);app.poll();app.start_recording(dir.path/"Meter-count.wav");
    std::array<float,128> input{};app.engine()->process(input.data(),out.data(),128);CHECK(app.engine()->state().count_remaining==72000-128&&app.engine()->state().sample==192000);const auto recordingRevision=app.services().projects->state().revision;rejects([&]{app.set_meters(map,changed.meters);});rejects([&]{app.undo();});CHECK(app.services().projects->state().revision==recordingRevision);
    for(int i=0;i<600&&app.engine()->state().count_remaining;++i){app.engine()->process(input.data(),out.data(),128);}CHECK(app.engine()->state().count_remaining==0&&app.engine()->state().sample>=192000);app.engine()->process(input.data(),out.data(),128);app.stop_recording();CHECK(!app.recording());
    app.save_project(dir.path/"Meter.mrsproject");const auto saved=app.snapshot().project;app.open_project(dir.path/"Meter.mrsproject");CHECK(app.snapshot().project==saved);
    ProjectStore store{original};const UpdateMeterMap edit{original.time,map.meters};auto transaction=store.prepare_transaction(&edit);const auto state=store.state();unsigned notifications{};auto observer=store.subscribe([&](const auto&){++notifications;});transaction->commit();CHECK(notifications==0&&store.state().project->time==map);transaction->rollback();CHECK(store.state().project==state.project&&store.state().revision==state.revision&&notifications==0);
    transaction=store.prepare_transaction(&edit);transaction->commit();transaction->finish();CHECK(notifications==1&&store.undo()&&*store.state().project==original);
}
void sections(){
    Directory dir;Application app;app.new_project(44100);const auto track=app.add_instrument_track("Keys");app.create_midi_clip(track,0,4*ppq);auto device=std::make_unique<ManualDevice>();auto* driver=device.get();app.connect(std::move(device),{0,44100,128,{}, {0,1}});const auto original=*app.services().projects->state().project;
    const auto id=app.add_section("Intro",0,4*ppq);app.add_section("Припев",8*ppq,12*ppq,0xD5B63E);const auto before=*app.services().projects->state().project;auto current=before.sections.front();auto changed=current;changed.color=0xFFFFFF;
    std::array<float,256> out{};app.play();app.engine()->process(nullptr,out.data(),128);const auto stops=driver->stops;const auto generation=app.insert_generation();const auto position=app.engine()->state().sample;app.update_section(current,changed);CHECK(app.undo());CHECK(app.redo());CHECK(driver->stops==stops&&app.insert_generation()==generation&&app.engine()->state().sample==position&&app.engine()->state().playback==PlaybackState::playing);
    auto moved=changed;moved.end=3*ppq;const auto revision=app.services().projects->state().revision;rejects([&]{app.update_section(changed,moved);});CHECK(app.services().projects->state().revision==revision);app.pause();app.engine()->process(nullptr,out.data(),128);app.update_section(changed,moved);CHECK(driver->stops==stops&&app.insert_generation()==generation);CHECK(app.undo());CHECK(app.redo());
    const auto state=app.services().projects->state();auto bad=moved;bad.end=9*ppq;rejects([&]{app.update_section(moved,bad);});bad=moved;bad.end=bad.start;rejects([&]{app.update_section(moved,bad);});bad=moved;bad.color=0x1000000;rejects([&]{app.update_section(moved,bad);});rejects([&]{app.update_section(current,changed);});CHECK(app.services().projects->state().revision==state.revision);
    app.musical().loop_section(id);app.engine()->process(nullptr,out.data(),128);bad=moved;bad.start=ppq;rejects([&]{app.update_section(moved,bad);});rejects([&]{app.undo();});changed=moved;changed.color=0x287B89;app.update_section(moved,changed);CHECK(app.undo()&&app.redo());CHECK(app.engine()->state().loop.has_value());app.musical().clear_loop();app.engine()->process(nullptr,out.data(),128);app.update_section(changed,bad);
    const auto bodyBefore=*app.services().projects->state().project;auto body=bodyBefore.sections.front();auto bodyMoved=body;bodyMoved.start+=ppq;bodyMoved.end+=ppq;app.update_section(body,bodyMoved);CHECK(app.undo()&&app.redo());CHECK(app.undo()&&*app.services().projects->state().project==bodyBefore);
    auto unaffected=*app.services().projects->state().project;unaffected.sections.clear();CHECK(unaffected==original);app.save_project(dir.path/"Sections.mrsproject");const auto saved=*app.services().projects->state().project;app.open_project(dir.path/"Sections.mrsproject");CHECK(*app.services().projects->state().project==saved&&saved.sections.front().id==id);
    const auto renameBefore=app.services().projects->state().project->sections.front();auto renamed=renameBefore;renamed.name="Вступление";app.update_section(renameBefore,renamed);
    CHECK(app.services().projects->state().project->sections.front()==renamed);CHECK(app.undo()&&app.redo());
    auto removeRevision=app.services().projects->state().revision;rejects([&]{app.remove_section(renameBefore);});CHECK(app.services().projects->state().revision==removeRevision);
    app.remove_section(renamed);CHECK(app.services().projects->state().project->sections.size()==1);CHECK(app.undo()&&app.services().projects->state().project->sections.front()==renamed);CHECK(app.redo()&&app.undo());
    app.save_project(dir.path/"Renamed.mrsproject");app.open_project(dir.path/"Renamed.mrsproject");CHECK(app.services().projects->state().project->sections.front()==renamed);
    auto linked=app.snapshot();const auto patch=new_id();linked.patches.push_back({patch,linked.graph});linked.section_patches.push_back({id,patch});linked.extensions.push_back({"FUTR","section appearance"});persistence::save_project(dir.path/"Linked.mrsproject",linked);app.open_project(dir.path/"Linked.mrsproject");auto linkedSection=app.services().projects->state().project->sections.front();auto linkedValue=linkedSection;linkedValue.end-=ppq/4;linkedValue.color=0x7050A0;app.update_section(linkedSection,linkedValue);CHECK(app.history_preserves_plugins(false));CHECK(app.undo()&&app.redo());CHECK(app.snapshot().section_patches==linked.section_patches&&app.snapshot().extensions==linked.extensions);
    removeRevision=app.services().projects->state().revision;rejects([&]{app.remove_section(linkedValue);});CHECK(app.services().projects->state().revision==removeRevision&&app.snapshot().section_patches==linked.section_patches);
    app.new_project(44100);const auto mic=app.add_audio_track("Mic");app.set_track_armed(mic,true);app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});auto settings=app.click_settings();settings.count_bars=1;app.set_click_settings(settings);app.start_recording(dir.path/"SectionGuard.wav");rejects([&]{app.add_section("Blocked",0,ppq);});rejects([&]{app.undo();});app.stop();app.engine()->process(nullptr,out.data(),128);app.poll();
    // Copy is a single metadata transaction, never copies clip content or Live bindings.
    app.new_project(44100);const auto keys=app.add_instrument_track("Keys");app.create_midi_clip(keys,0,ppq);
    const auto sectionId=app.add_section("Verse",0,ppq,0x7050A0);const auto source=app.services().projects->state().project->sections.front();
    auto copyDoc=app.snapshot();const auto copyPatch=new_id();copyDoc.patches.push_back({copyPatch,copyDoc.graph});copyDoc.section_patches.push_back({sectionId,copyPatch});
    persistence::save_project(dir.path/"CopyBinding.mrsproject",copyDoc);app.open_project(dir.path/"CopyBinding.mrsproject");
    auto copyDevice=std::make_unique<ManualDevice>();auto* copyDriver=copyDevice.get();app.connect(std::move(copyDevice),{0,44100,128,{}, {0,1}});
    const auto copyBefore=app.services().projects->state();const auto inserts=app.insert_generation();const auto head=app.engine()->state().sample;
    const auto copiedId=app.copy_section(source,ppq);const auto copiedProject=*app.services().projects->state().project;const auto copy=copiedProject.sections.back();
    CHECK(copy.id==copiedId&&copy.id!=source.id&&copy.name==source.name&&copy.color==source.color&&copy.start==ppq&&copy.end==2*ppq);
    auto contents=copiedProject;contents.sections=copyBefore.project->sections;CHECK(contents==*copyBefore.project);
    CHECK(copyDriver->stops==0&&app.insert_generation()==inserts&&app.engine()->state().sample==head&&app.history_preserves_plugins(false));
    CHECK(app.snapshot().section_patches==copyDoc.section_patches);CHECK(app.undo()&&*app.services().projects->state().project==*copyBefore.project&&app.redo());
    const auto copiedRevision=app.services().projects->state().revision;auto stale=source;stale.name="Stale";
    rejects([&]{app.copy_section(stale,4*ppq);});rejects([&]{app.copy_section(source,0);});rejects([&]{app.copy_section(source,-1);});rejects([&]{app.copy_section(source,max_tick);});
    CHECK(app.services().projects->state().revision==copiedRevision);
    app.play();app.engine()->process(nullptr,out.data(),128);rejects([&]{app.copy_section(source,4*ppq);});app.pause();app.engine()->process(nullptr,out.data(),128);
    app.musical().loop_section(sectionId);app.engine()->process(nullptr,out.data(),128);rejects([&]{app.copy_section(source,4*ppq);});app.musical().clear_loop();app.engine()->process(nullptr,out.data(),128);
    CHECK(app.services().projects->state().revision==copiedRevision);
    app.save_project(dir.path/"Copied.mrsproject");app.open_project(dir.path/"Copied.mrsproject");CHECK(*app.services().projects->state().project==copiedProject&&app.snapshot().section_patches==copyDoc.section_patches);
    const auto groupBefore=app.services().projects->state();const std::vector<ArrangerSection> group{groupBefore.project->sections.front(),groupBefore.project->sections.back()};
    app.set_section_colors(group,0x123456u);auto expectedColors=*groupBefore.project;
    for(auto& section:expectedColors.sections)section.color=0x123456u;
    CHECK(*app.services().projects->state().project==expectedColors&&app.undo()&&*app.services().projects->state().project==*groupBefore.project);
    const auto groupIds=app.transform_sections(group,4*ppq,true);CHECK(groupIds.size()==2&&groupIds[0]!=group[0].id&&app.services().projects->state().project->sections.size()==4&&app.snapshot().section_patches==copyDoc.section_patches);
    CHECK(app.undo()&&*app.services().projects->state().project==*groupBefore.project&&app.redo()&&app.undo());
    auto staleGroup=group;staleGroup.back().name="stale";const auto groupRevision=app.services().projects->state().revision;rejects([&]{app.transform_sections(staleGroup,4*ppq,true);});rejects([&]{app.transform_sections(group,ppq,true);});rejects([&]{app.remove_sections(group);});CHECK(app.services().projects->state().revision==groupRevision);
    app.transform_sections(group,4*ppq,false);CHECK(app.services().projects->state().project->sections.front().id==source.id&&app.snapshot().section_patches==copyDoc.section_patches);CHECK(app.undo()&&*app.services().projects->state().project==*groupBefore.project);
    ProjectStore copyCommands{*copyBefore.project};rejects([&]{copyCommands.execute(CopySection{source,source.id,ppq});});CHECK(copyCommands.state().revision==0);
    ProjectStore commands{original};commands.execute(AddSection{{new_id(),"Section",0,ppq,0x505B70}});CHECK(commands.undo()&&*commands.state().project==original&&commands.redo());
}
void lane_group_regressions(){
    Directory dir;Application app;app.new_project();app.add_chord("Am",0,ppq);app.add_chord("C",3*ppq,4*ppq);app.add_marker("A",0,MarkerKind::cue);app.add_marker("B",3*ppq,MarkerKind::warning);
    auto color=app.services().projects->state().project->chords.front();auto colored=color;colored.color=0x287B89;app.update_chord(color,colored);const auto before=*app.services().projects->state().project;const auto generation=app.insert_generation();
    app.set_chord_colors(before.chords,0x123456u);auto expectedColors=before;
    for(auto& chord:expectedColors.chords)chord.color=0x123456u;
    CHECK(*app.services().projects->state().project==expectedColors&&app.undo()&&*app.services().projects->state().project==before);
    const auto copies=app.transform_chords(before.chords,4*ppq,true);CHECK(copies.size()==2&&copies.front()!=before.chords.front().id&&app.services().projects->state().project->chords[2].color==colored.color);
    app.save_project(dir.path/"Colors.mrsproject");CHECK(persistence::load_project(dir.path/"Colors.mrsproject").project==*app.services().projects->state().project);CHECK(app.undo()&&*app.services().projects->state().project==before&&app.redo()&&app.undo());
    const auto rev=app.services().projects->state().revision;rejects([&]{app.transform_chords(before.chords,0,true);});auto stale=before.chords;stale.back().symbol="Stale";rejects([&]{app.transform_chords(stale,4*ppq,true);});rejects([&]{app.transform_chords(before.chords,-1,true);});CHECK(app.services().projects->state().revision==rev);
    app.transform_markers(before.markers,0,true);const auto marked=*app.services().projects->state().project;CHECK(marked.markers.size()==4&&marked.markers[0]==before.markers[0]&&marked.markers[1]==before.markers[1]&&marked.markers[2].id!=before.markers[0].id&&marked.markers[3].kind==MarkerKind::warning);
    app.save_project(dir.path/"Markers.mrsproject");CHECK(persistence::load_project(dir.path/"Markers.mrsproject").project==marked);CHECK(app.undo()&&*app.services().projects->state().project==before);
    app.transform_markers(before.markers,ppq,false);CHECK(app.services().projects->state().project->markers.front().id==before.markers.front().id&&app.services().projects->state().project->markers.front().tick==ppq);CHECK(app.undo());CHECK(app.insert_generation()==generation);
    app.remove_chords(before.chords);CHECK(app.services().projects->state().project->chords.empty()&&app.undo());app.remove_markers(before.markers);CHECK(app.services().projects->state().project->markers.empty()&&app.undo());
    auto bad=colored;bad.color=0x1000000;rejects([&]{app.update_chord(colored,bad);});
}
void smart_voicing_preview() {
    Application app;
    app.new_project(44100);
    const auto melody=app.add_instrument_track("Lead");
    const auto v2=app.add_instrument_track("Voice 2"),v3=app.add_instrument_track("Voice 3"),v4=app.add_instrument_track("Voice 4");
    const auto clip=app.create_midi_clip(melody,0,4*ppq);
    app.set_midi_notes(clip,{{new_id(),0,4*ppq,71,90,0}});
    app.add_chord("Cmaj7",0,4*ppq);
    const auto second=app.create_midi_clip(melody,5*ppq,2*ppq);
    app.set_midi_notes(second,{{new_id(),0,2*ppq,67,84,0}});
    app.add_chord("Dm7",5*ppq,7*ppq);
    const auto before=*app.services().projects->state().project;
    auto device=std::make_unique<ManualDevice>();
    auto* driver=device.get();
    app.connect(std::move(device),{0,44100,128,{}, {0,1}});
    const auto notes=[&]{return app.engine()->stopped_graph().midi_notes;};
    const auto dry=notes();
    CHECK(dry[1].empty()&&dry[2].empty()&&dry[3].empty());
    app.set_smart_voicing_preview(audio::SmartVoicingRoute{melody,{v2,v3,v4},{},true});
    const auto wet=notes();
    CHECK(wet[0]==dry[0]&&!wet[1].empty()&&!wet[2].empty()&&!wet[3].empty());
    const Timeline timeline(before.time,before.sample_rate);
    for(std::size_t voice=1;voice<wet.size();++voice){
        CHECK(wet[voice].size()==2&&wet[voice][0].end==timeline.to_samples(4*ppq));
        CHECK(wet[voice][1].start==timeline.to_samples(5*ppq)&&wet[voice][1].velocity==84);
    }
    CHECK(*app.services().projects->state().project==before);
    rejects([&]{app.set_smart_voicing_preview(audio::SmartVoicingRoute{clip,{v2,v2,v4},{}});});
    CHECK(notes()==wet);
    const auto upper=before.chords.front();
    auto changed=upper;changed.symbol="G7(b9)";
    app.play();
    std::array<float,256> out{};
    const auto pump=[&]{app.engine()->process(nullptr,out.data(),128);app.poll();};
    pump();
    const auto generation=app.insert_generation();
    app.update_chord(upper,changed);pump();
    CHECK(app.engine()->state().playback==PlaybackState::playing&&driver->opens==1);
    CHECK(notes()!=wet&&notes()[0]==dry[0]&&app.insert_generation()==generation);
    CHECK(app.undo());pump();
    CHECK(notes()==wet);
    app.stop();pump();
    app.set_tempos(before.time,{{0,70}});
    const auto slow=notes();
    CHECK(slow[0].front().end>wet[0].front().end&&slow[3].back().end>wet[3].back().end);
    app.set_smart_voicing_preview(std::nullopt);
    CHECK(notes()[0]==slow[0]&&notes()[1].empty()&&notes()[2].empty()&&notes()[3].empty());
    CHECK(app.services().projects->state().project->clips==before.clips);
    const Application::LiveArrangerPreview direct{melody,{melody,v2,v3,v4},audio::DirectMidiDistribution::fill_four};
    rejects([&]{app.set_live_arranger_preview(direct);});
    app.set_midi_input(melody,"winmm:smart-arranger-test-unavailable",-1,true);
    const auto revision=app.services().projects->state().revision;
    app.set_live_arranger_preview(direct);
    auto invalid=direct;invalid.destinations[1]=melody;
    rejects([&]{app.set_live_arranger_preview(invalid);});
    auto harmonize=direct;
    harmonize.melody=audio::SmartVoicingSettings{audio::SmartVoicingType::closed,audio::SmartVoicingTension::clean,
                                                audio::SmartVoicingKey{0,0x0ab5}};
    app.set_live_arranger_preview(harmonize);
    auto invalid_key=harmonize;invalid_key.melody->key=audio::SmartVoicingKey{12,1};
    rejects([&]{app.set_live_arranger_preview(invalid_key);});
    app.set_live_arranger_preview(std::nullopt);
    CHECK(app.services().projects->state().revision==revision&&app.insert_generation()==generation);
}
void project_arranger_routes() {
    Application app;
    app.new_project(44100);
    const auto a=app.add_instrument_track("Brass lead"),b=app.add_instrument_track("Backing lead");
    const auto brass=app.add_instrument_track("Trombone"),doubled=app.add_instrument_track("Double");
    const auto backing=app.add_instrument_track("Backing V2");
    const auto add_note=[&](const Id& track,int pitch,int velocity){
        const auto clip=app.create_midi_clip(track,0,ppq);
        app.set_midi_notes(clip,{{new_id(),0,ppq,pitch,velocity,0}});
        return clip;
    };
    add_note(a,71,90);
    add_note(b,64,76);
    const auto authored=add_note(brass,36,101);
    app.set_midi_events(authored,{{new_id(),0,2,0,64,127}});
    app.add_chord("Cmaj7",0,ppq);
    auto device=std::make_unique<ManualDevice>();
    auto* driver=device.get();
    app.connect(std::move(device),{0,44100,128,{}, {0,1}});
    const auto notes=[&]{return app.engine()->stopped_graph().midi_notes;};
    const auto dry=notes();
    SmartArranger first{new_id(),"Brass",a,a},second{new_id(),"Backing",b,b};
    app.set_smart_arranger(first);
    app.set_smart_arranger(second);
    app.set_track_arranger_part(brass,ArrangerPartSource{first.id,"v2"});
    app.set_track_arranger_part(doubled,ArrangerPartSource{first.id,"v2"});
    app.set_track_arranger_part(backing,ArrangerPartSource{second.id,"v2"});
    const auto wet=notes();
    CHECK(wet[0]==dry[0]&&wet[1]==dry[1]);
    CHECK(wet[2]==wet[3]&&wet[2].size()==1&&wet[2].front().velocity==90);
    CHECK(wet[4].size()==1&&wet[4].front().velocity==76);
    CHECK(app.engine()->stopped_graph().midi_events[2].empty());
    app.set_track_arranger_part(brass,ArrangerPartSource{second.id,"v2"});
    CHECK(notes()[2]==wet[4]&&notes()[3]==wet[3]);
    CHECK(app.undo()&&notes()==wet);
    CHECK(app.redo()&&notes()[2]==wet[4]);
    CHECK(app.undo()&&notes()==wet);
    app.set_track_arranger_part(brass,std::nullopt);
    CHECK(notes()[2]==dry[2]&&notes()[3]==wet[3]&&notes()[4]==wet[4]);
    CHECK(app.undo()&&notes()==wet);
    first.enabled=false;
    app.set_smart_arranger(first);
    CHECK(notes()[2]==dry[2]&&notes()[3].empty()&&notes()[4]==wet[4]);
    CHECK(app.undo()&&notes()==wet);
    first.enabled=true;
    first.input=SmartArrangerInput::live_direct;
    app.set_smart_arranger(first);
    CHECK(notes()[2].empty()&&notes()[3].empty()&&notes()[4]==wet[4]);
    CHECK(app.undo()&&notes()==wet);
    app.remove_smart_arranger(first.id);
    CHECK(notes()[2].empty()&&notes()[3].empty()&&notes()[4]==wet[4]);
    app.set_track_arranger_part(brass,std::nullopt);
    CHECK(notes()[2]==dry[2]);
    CHECK(app.undo()&&notes()[2].empty());
    CHECK(app.undo()&&notes()==wet);
    app.play();
    std::array<float,256> out{};
    const auto pump=[&]{app.engine()->process(nullptr,out.data(),128);app.poll();};
    pump();
    auto chord=app.services().projects->state().project->chords.front();
    auto changed=chord;changed.symbol="G7(b9)";
    const auto opens=driver->opens;
    app.update_chord(chord,changed);pump();
    CHECK(notes()!=wet&&driver->opens==opens);
    CHECK(app.undo());pump();
    CHECK(notes()==wet);
    app.stop();pump();
}
void arranger_expression() {
    Application app;
    app.new_project(48000);
    const auto a=app.add_instrument_track("Brass"),b=app.add_instrument_track("Strings");
    const auto own=app.add_instrument_track("Local expression"),copy=app.add_instrument_track("Double");
    const auto other=app.add_instrument_track("Other V2");
    const auto third=app.add_instrument_track("V3"),fourth=app.add_instrument_track("V4");
    const auto lead=app.create_midi_clip(a,0,ppq),second=app.create_midi_clip(b,0,ppq);
    app.set_midi_notes(lead,{{new_id(),0,ppq,71,90,0}});
    app.set_midi_notes(second,{{new_id(),0,ppq,67,80,0}});
    app.set_midi_events(lead,{{new_id(),0,2,0,11,30},{new_id(),ppq/2,2,0,11,110},
                              {new_id(),0,2,0,1,55},{new_id(),0,2,0,64,127}});
    app.set_midi_events(second,{{new_id(),0,2,0,11,70}});
    const auto local=app.create_midi_clip(own,0,ppq);
    app.set_midi_events(local,{{new_id(),0,2,0,11,95}});
    app.add_chord("Cmaj7",0,ppq);
    app.select_smart_voicing_main(a,a);
    app.select_smart_voicing_main(b,b);
    const auto instances=app.snapshot().project.smart_arrangers;
    for(const auto& track:{own,copy})app.set_track_arranger_part(track,ArrangerPartSource{instances[0].id,"v2"});
    app.set_track_arranger_part(other,ArrangerPartSource{instances[1].id,"v2"});
    app.set_track_arranger_part(third,ArrangerPartSource{instances[0].id,"v3"});
    app.set_track_arranger_part(fourth,ArrangerPartSource{instances[0].id,"v4"});
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto values=[&](std::size_t track,int cc){
        const auto& graph=app.engine()->stopped_graph();
        std::vector<int> result;
        for(const auto& e:graph.midi_events[track])if(e.event.kind==processing::MidiKind::cc&&e.event.data1==cc){
            CHECK(e.event.channel==graph.midi_notes[track].at(0).channel);
            result.push_back(e.event.data2);
        }
        return result;
    };
    const std::vector<int> expression{30,110};
    CHECK(values(0,11)==expression);
    CHECK(values(2,11)==std::vector<int>{95}&&values(2,1)==std::vector<int>{55});
    CHECK(values(3,11)==expression&&values(4,11)==std::vector<int>{70});
    CHECK(values(0,64).empty()&&values(3,64).empty());
    CHECK(values(5,11)==expression&&values(6,11)==expression);
    std::array<float,256> out{};
    const auto pump=[&]{app.engine()->process(nullptr,out.data(),128);app.poll();};
    app.play();pump();
    app.set_midi_events(local,{});pump();
    CHECK(values(2,11)==expression);
    CHECK(app.undo());pump();
    CHECK(values(2,11)==std::vector<int>{95});
    CHECK(app.redo());pump();
    CHECK(values(2,11)==expression);
    app.stop();pump();
}
void automatic_smart_voicing_take() {
    using Kind=processing::MidiKind;
    Application app;
    app.new_project(48000);
    const auto lead=app.add_instrument_track("Lead"),part=app.add_instrument_track("Brass V2");
    app.select_smart_voicing_main(lead,lead);
    const auto first=app.snapshot().project.smart_arrangers.front();
    CHECK(first.name=="Smart Arranger"&&first.input==SmartArrangerInput::track);
    CHECK(app.snapshot().project.tracks.front().arranger_part==ArrangerPartSource(first.id,"v1"));
    app.set_track_arranger_part(part,ArrangerPartSource{first.id,"v2"});
    app.set_midi_input(lead,"fixture:smart-voicing-no-hardware",-1,true);
    app.set_track_armed(lead,true);
    app.add_chord("Cmaj7",0,8*ppq);
    const auto later=app.create_midi_clip(lead,4*ppq,ppq);
    app.set_midi_notes(later,{{new_id(),0,ppq,72,80,0}});
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    CHECK(app.engine()->stopped_graph().midi_notes[1].size()==1);
    auto clicks=app.click_settings();clicks.count_bars=0;app.set_click_settings(clicks);
    app.start_recording({});
    CHECK(app.engine()->stopped_graph().midi_notes[0].empty()&&app.engine()->stopped_graph().midi_notes[1].empty());
    const auto generation=app.engine()->midi_generation();
    std::array<float,256> out{};
    app.engine()->process(nullptr,out.data(),128);
    CHECK(app.engine()->state().playback==PlaybackState::playing);
    const auto push=[&](Kind kind,int pitch,int velocity){
        CHECK(app.engine()->enqueue_live_midi({generation,0,{0,kind,0,
            static_cast<std::uint8_t>(pitch),static_cast<std::uint8_t>(velocity)},0,0,0,true}));
        app.engine()->process(nullptr,out.data(),128);
    };
    push(Kind::note_on,71,90);
    push(Kind::cc,64,127);
    push(Kind::note_off,71,0);
    push(Kind::cc,64,0);
    CHECK(app.stop_recording());
    const auto after=app.snapshot().project;
    CHECK(after.smart_arrangers.front()==first&&after.clips.size()==2);
    const auto take=std::ranges::find_if(after.clips,[&](const auto& clip){return clip.id!=later;});
    CHECK(take!=after.clips.end()&&take->track==lead&&take->midi.has_value());
    CHECK(take->midi->notes.size()==1);
    CHECK(take->midi->notes.front().pitch==71);
    const auto& graph=app.engine()->stopped_graph();
    CHECK(graph.midi_notes[1].size()==2&&graph.midi_notes[0][0].pitch==71);
    const Timeline timeline(after.time,after.sample_rate);
    const auto& raw=take->midi->notes.front();
    const auto raw_end=timeline.to_samples(take->midi->start+raw.start+raw.length-take->midi->source_offset);
    CHECK(graph.midi_notes[1][0].end>raw_end);
    CHECK(app.engine()->state().playback!=PlaybackState::playing);
    app.play();app.engine()->process(nullptr,out.data(),128);
    CHECK(app.engine()->state().playback==PlaybackState::playing);
    auto drop2=first.settings;drop2.type=SmartVoicingType::drop2;
    CHECK(app.set_smart_voicing_settings(first.id,drop2));
    app.engine()->process(nullptr,out.data(),128);app.poll();
    CHECK(app.engine()->state().playback==PlaybackState::playing&&
          app.snapshot().project.smart_arrangers.front().settings==drop2);
    app.stop();
    app.engine()->process(nullptr,out.data(),128);
}
void bass_bypass_shared_input(){
    Application app;
    app.new_project(48000);
    const auto lead=app.add_instrument_track("Lead"),bass=app.add_instrument_track("Bass");
    app.select_smart_voicing_main(lead,lead);
    app.select_smart_voicing_main(bass,bass);
    auto bypass=app.snapshot().project.smart_arrangers.back();
    bypass.type=SmartArrangerType::bass;
    bypass.enabled=false;
    app.set_smart_arranger(bypass);
    app.set_midi_input(lead,"fixture:shared",-1,false);
    app.set_midi_input(bass,"fixture:shared",-1,true);
    auto device=std::make_unique<ManualDevice>();
    auto* driver=device.get();
    app.connect(std::move(device),{0,48000,256,{}, {0,1},8,512});
    const auto before=app.snapshot().project;
    CHECK(!audio::arranger_replaces_track_midi(before,before.tracks.back()));
    const auto& brass=before.smart_arrangers.front();
    ArrangerMidiInputRoute route{0,{},brass.distribution,brass.settings,false,brass.id,true,false,
                                 before.tracks.front().midi_monitor};
    const auto stops=driver->stops;
    using Kind=processing::MidiKind;
    for(std::uint8_t pitch=35;pitch>=31;--pitch){
        if(!arranger_control_note(route,{0,Kind::note_on,0,pitch,96}))continue;
        auto next=brass;
        if(audio::apply_arranger_keyswitch(next,pitch))CHECK(app.set_smart_voicing_settings(brass.id,next.settings));
    }
    std::cout<<"Shared MIDI below C2: device stops="<<driver->stops-stops<<"\n";
    CHECK(driver->stops==stops);
    CHECK(app.snapshot().project.smart_arrangers==before.smart_arrangers);
    route.monitor=true;
    CHECK(arranger_control_note(route,{0,Kind::note_on,0,35,96}));
    route.bass=true;
    CHECK(!arranger_control_note(route,{0,Kind::note_on,0,35,96}));
}

void prelisten_project(){
    Application app;
    app.new_project(48000);
    const auto bass=app.add_instrument_track("Bass");
    app.select_smart_voicing_main(bass,bass);
    app.add_chord("C",0,ppq);app.add_chord("Dm",ppq,2*ppq);
    // Existing degree-coded clips remain supported; newly created Bass clips are literal MIDI.
    const auto legacy=app.create_midi_clip(bass,0,ppq);
    app.set_midi_notes(legacy,{{new_id(),3*ppq/4-1,1,36,95,0},{new_id(),3*ppq/4,60,36,95,0}});
    auto mode=app.snapshot().project.smart_arrangers.front();mode.type=SmartArrangerType::bass;mode.bass_strings=4;
    app.set_smart_arranger(mode);
    const auto literal=app.create_midi_clip(bass,ppq,ppq/8);
    app.set_midi_notes(literal,{{new_id(),0,60,36,95,0}});
    app.set_track_prelisten(bass,0.,prelisten_off);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto source=app.snapshot().project;
    const auto off=app.engine()->stopped_graph().midi_notes.front();
    CHECK(off.size()==3&&off[0].pitch==36&&off[1].pitch==36&&off[2].pitch==36);
    app.set_track_prelisten(bass,0.,16);
    const auto on=app.engine()->stopped_graph().midi_notes.front();
    CHECK(on.size()==3&&on[0].pitch==36&&on[1].pitch==26&&on[2].pitch==36);
    for(std::size_t i=0;i<on.size();++i)
        CHECK(on[i].start==off[i].start&&on[i].end==off[i].end&&on[i].velocity==off[i].velocity);
    CHECK(app.snapshot().project==source);
    app.set_track_prelisten(bass,25.,prelisten_off);
    CHECK(app.engine()->stopped_graph().midi_notes.front()==off);
}
void prelisten_persistence(){
    Directory dir;
    Application app;
    app.new_project(48000);
    const auto bass=app.add_instrument_track("Bass"),keys=app.add_instrument_track("Keys");
    const auto defaults=app.add_instrument_track("Defaults");
    app.select_smart_voicing_main(bass,bass);
    auto mode=app.snapshot().project.smart_arrangers.front();mode.type=SmartArrangerType::bass;mode.bass_strings=4;
    app.add_chord("C",0,ppq);app.add_chord("Dm",ppq,2*ppq);
    // Construct a legacy arranged clip so the reloaded settings are tested
    // through actual graph preparation, not just the two UI-facing getters.
    const auto clip=app.create_midi_clip(bass,0,ppq);
    app.set_midi_notes(clip,{{new_id(),3*ppq/4-1,1,36,95,0}});
    app.set_smart_arranger(mode);
    const auto original=dir.path/"Original.mrsproject";
    const auto saved=dir.path/"Configured.mrsproject";
    app.save_project(original);
    CHECK(!app.dirty());
    app.set_track_prelisten(bass,12.375,16);
    app.set_track_prelisten(keys,20.,prelisten_off);
    const bool changed=app.dirty();
    const auto model=app.snapshot().project;
    app.save_project(saved);
    CHECK(!app.dirty());
    Application reopened;
    reopened.open_project(saved);
    CHECK(reopened.prelisten_division(bass)==16&&reopened.track_prelisten(bass)==12.375);
    CHECK(changed);
    CHECK(reopened.prelisten_division(keys)==prelisten_off&&reopened.track_prelisten(keys)==20.);
    CHECK(reopened.prelisten_division(defaults)==32&&reopened.track_prelisten(defaults)==0.);
    CHECK(reopened.prelisten_ticks(keys)==0.);
    CHECK(reopened.snapshot().project==model);
    reopened.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto notes=reopened.engine()->stopped_graph().midi_notes.front();
    CHECK(notes.size()==1&&notes.front().pitch==26);
    reopened.set_track_prelisten(bass,12.375,prelisten_off);
    CHECK(reopened.engine()->stopped_graph().midi_notes.front().front().pitch==36);
    reopened.save_project(saved);
    reopened.open_project(saved);
    CHECK(reopened.prelisten_division(bass)==prelisten_off&&reopened.track_prelisten(bass)==12.375);
    reopened.open_project(original);
    CHECK(reopened.prelisten_division(bass)==32&&reopened.track_prelisten(bass)==0.);
    CHECK(reopened.prelisten_division(keys)==32&&reopened.track_prelisten(keys)==0.);
}

void bass_functional_project() {
    Application app;app.new_project(48000);
    const auto bass=app.add_instrument_track("Bass");
    app.select_smart_voicing_main(bass,bass);
    app.add_chord("C#7",0,ppq);app.add_chord("F#m7",ppq,2*ppq);
    app.add_chord("C#7",2*ppq,3*ppq);app.add_chord("F#maj7",3*ppq,4*ppq);
    // Last unresolved Dm7 can use key-map changes independently of dominant resolution.
    app.add_chord("Dm7",4*ppq,8*ppq);
    const auto legacy=app.create_midi_clip(bass,0,8*ppq);
    app.set_midi_notes(legacy,{{new_id(),0,60,62,90,0},{new_id(),ppq/2,60,69,91,0},
        {new_id(),2*ppq,60,62,92,0},{new_id(),2*ppq+ppq/2,60,69,93,0},
        {new_id(),4*ppq,60,69,94,0}});
    auto mode=app.snapshot().project.smart_arrangers.front();mode.type=SmartArrangerType::bass;
    app.set_smart_arranger(mode);
    app.set_track_prelisten(bass,0.,prelisten_off);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto pitches=[&]{
        std::vector<int> result;
        const auto graph=app.engine()->stopped_graph();
        for(const auto& note:graph.midi_notes.front())result.push_back(note.pitch);
        return result;
    };
    CHECK((pitches()==std::vector{50,57,51,58,58}));
    const auto originals=app.snapshot().project.clips;
    // ManualDevice does not invoke its callback by itself. Adopt the queued
    // MIDI schedule via the same callback/poll path as the real device.
    const auto await_pitch=[&](int expected){
        eventually([&]{
            std::array<float,256> out{};
            app.engine()->process(nullptr,out.data(),128);app.poll();
            return pitches().back()==expected;
        });
    };
    app.set_project_key(ProjectKey{0,ProjectMode::major});
    await_pitch(59);
    CHECK(app.snapshot().project.clips==originals);
    CHECK(app.undo());await_pitch(58);
    CHECK(app.redo());await_pitch(59);
}
void bass_project() {
    Application app;
    app.new_project(48000);
    const auto brass=app.add_instrument_track("Brass"),bass=app.add_instrument_track("Bass");
    app.select_smart_voicing_main(brass,brass);
    app.select_smart_voicing_main(bass,bass);
    app.add_chord("G7(b9,#11)",0,ppq);
    app.add_chord("G7",ppq,2*ppq);
    const auto clip=app.create_midi_clip(bass,0,3*ppq);
    app.set_midi_notes(clip,{{new_id(),0,ppq+120,37,97,2},{new_id(),240,120,42,81,2},
                             {new_id(),ppq,120,37,77,2},{new_id(),ppq+120,120,38,86,2},
                             {new_id(),2*ppq,120,42,99,2}});
    const auto melody=app.create_midi_clip(brass,0,ppq);
    app.set_midi_notes(melody,{{new_id(),0,ppq,72,80,0}});
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto original=app.snapshot().project;
    const auto dry=app.engine()->stopped_graph().midi_notes;
    auto mode=original.smart_arrangers.back();
    CHECK(mode.type==SmartArrangerType::smart_voicing);
    mode.type=SmartArrangerType::bass;
    app.set_smart_arranger(mode);
    const auto wet=app.engine()->stopped_graph().midi_notes;
    CHECK(wet[0]==dry[0]&&!wet[0].empty()&&wet[1].size()==5);
    CHECK(wet[1][0].pitch==32&&wet[1][1].pitch==37&&wet[1][2].pitch==32&&
          wet[1][3].pitch==33&&wet[1][4].pitch==42);
    CHECK(wet[1][0].velocity==97&&wet[1][0].channel==2&&wet[1][0].start==0&&
          wet[1][0].end==Timeline(original.time,48000).to_samples(ppq+120));
    CHECK(app.undo()&&app.engine()->stopped_graph().midi_notes==dry);
    CHECK(app.redo()&&app.engine()->stopped_graph().midi_notes==wet);
    app.set_smart_arranger_bass_options(mode.id,false,-1);
    const auto strict=app.engine()->stopped_graph().midi_notes;
    CHECK(strict[0]==wet[0]&&strict[1].size()==3);
    CHECK(strict[1][0]==wet[1][0]&&strict[1][1]==wet[1][1]&&strict[1][2]==wet[1][3]);
    app.set_smart_arranger_bass_options(mode.id,true,-1);
    CHECK(app.engine()->stopped_graph().midi_notes==wet);
    Directory dir;
    const auto file=dir.path/"Bass.mrsproject";
    app.save_project(file);
    app.open_project(file);
    const auto loaded=app.snapshot().project;
    CHECK(loaded.clips==original.clips&&loaded.tracks==original.tracks);
    CHECK(loaded.smart_arrangers.front()==original.smart_arrangers.front()&&loaded.smart_arrangers.back()==mode);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    app.set_midi_input(bass,"fixture:bass-no-hardware",-1,true);
    app.set_track_armed(bass,true);
    auto click=app.click_settings();click.count_bars=0;app.set_click_settings(click);
    app.start_recording({});
    const auto generation=app.engine()->midi_generation();
    const auto epoch=app.engine()->midi_router_epoch();
    std::array<float,256> out{};
    app.engine()->process(nullptr,out.data(),128);
    ArrangerMidiRouter router(*app.engine());
    ArrangerMidiInputRoute route{1,{},DirectMidiDistribution::top_down,mode.settings};
    route.bass=true;route.bass_record_degrees=true;route.recording=true;route.destinations[0]={1};
    router.configure(std::array{route});router.reset(generation,epoch);
    const auto harmony=audio::LiveVoicingTimeline(loaded).at(0);
    for(const auto kind:{processing::MidiKind::note_on,processing::MidiKind::note_off}){
        const processing::MidiEvent event{0,kind,2,37,93};
        router.input(1,event,0,harmony);
        app.engine()->process(nullptr,out.data(),128);
    }
    CHECK(app.stop_recording());
    const auto recorded=app.snapshot().project;
    const auto take=std::ranges::find(recorded.clips,clip,&Clip::id);
    CHECK(take!=recorded.clips.end()&&take->midi&&take->midi->notes.size()==6);
    CHECK(recorded.clips.size()==loaded.clips.size()&&!take->smart_arranger_enabled);
    CHECK(std::ranges::any_of(take->midi->notes,[](const auto& note){return note.pitch==32&&note.velocity==93;}));
    CHECK(app.undo()&&app.snapshot().project.clips==loaded.clips);
    CHECK(app.redo()&&app.snapshot().project.clips==recorded.clips);

}

void bass_bake_chord_progression(){
    Application app;
    app.new_project(48000);
    const auto bass=app.add_instrument_track("Bass");
    app.select_smart_voicing_main(bass,bass);
    auto mode=app.snapshot().project.smart_arrangers.front();
    mode.type=SmartArrangerType::bass;
    mode.bass_strings=4;
    app.set_smart_arranger(mode);
    app.set_smart_arranger_bass_options(mode.id,false,40);
    app.add_chord("C",0,ppq);
    app.add_chord("E7(b9)",ppq,2*ppq);
    app.add_chord("Am",2*ppq,3*ppq);
    const auto clip=app.create_midi_clip(bass,0,3*ppq);
    const auto sibling=app.create_midi_clip(bass,3*ppq,ppq);
    // Reconstruct pre-Upd6 project flags to exercise legacy conversion and undo.
    app.set_clip_smart_arranger_enabled(clip,true);
    app.set_clip_smart_arranger_enabled(sibling,true);
    const std::vector<MidiNote> degrees{
        {new_id(),0,ppq+20,24,91,2}, // stays on its attack chord when held over a change
        {new_id(),ppq,ppq/2,24,83,2},
        {new_id(),ppq+ppq/2,ppq/4,25,79,2}, // explicit b9 plays even with Chromatic OFF
        {new_id(),2*ppq,ppq/2,24,101,2},
        {new_id(),2*ppq+3*ppq/4,ppq/8,25,85,2} // unsupported key remains literal on Bake
    };
    app.set_midi_notes(clip,degrees);
    app.set_midi_notes(sibling,{{new_id(),0,ppq,24,91,2}});
    app.set_midi_events(clip,{{new_id(),ppq,2,2,11,101}});
    const auto before=app.snapshot().project;
    app.set_clip_smart_arranger_enabled(clip,false);
    const auto baked=app.snapshot().project;
    CHECK(!baked.clips[0].smart_arranger_enabled);
    CHECK(baked.clips[1]==before.clips[1]);
    CHECK(baked.clips[0].midi->events==before.clips[0].midi->events);
    auto expected=degrees;
    expected[0].pitch=36; expected[1].pitch=40; expected[2].pitch=41; expected[3].pitch=45;
    CHECK(baked.clips[0].midi->notes==expected);
    app.set_clip_smart_arranger_enabled(clip,false);
    CHECK(app.undo()&&app.snapshot().project==before);
    CHECK(app.redo()&&app.snapshot().project==baked);
    CHECK(deserialize(serialize(baked))==baked);
    // Explicit toggle is not Undo: it must restore the source after unrelated
    // edits and use the newer harmony the next time it bakes.
    app.set_clip_smart_arranger_enabled(clip,true);
    CHECK(app.snapshot().project==before);
    CHECK(app.undo()&&app.snapshot().project==baked);
    CHECK(app.redo()&&app.snapshot().project==before);
    app.set_clip_smart_arranger_enabled(clip,false);
    Directory dir;
    const auto file=dir.path/"Bass ordinary.mrsproject";
    app.save_project(file);
    app.open_project(file);
    CHECK(app.snapshot().project==baked);
    const auto copy=app.duplicate_clip(clip);
    app.set_clip_smart_arranger_enabled(copy,true);
    const auto copied=app.snapshot().project;
    const auto& copyNotes=std::ranges::find(copied.clips,copy,&Clip::id)->midi->notes;
    CHECK(copyNotes.size()==degrees.size());
    for(std::size_t i=0;i<degrees.size();++i){
        auto expectedNote=degrees[i];
        CHECK(copyNotes[i].id!=expectedNote.id);
        expectedNote.id=copyNotes[i].id;
        CHECK(copyNotes[i]==expectedNote);
    }
    app.set_clip_smart_arranger_enabled(clip,true);
    CHECK(app.snapshot().project.clips[0].midi->notes==degrees);

    // Literal chromatic notes already entered in an ordinary clip must not
    // disappear after trying the Bass interpretation and returning to MIDI.
    const auto ordinary=app.create_midi_clip(bass,2*ppq,ppq);
    app.set_clip_smart_arranger_enabled(ordinary,false);
    const std::vector<MidiNote> authored{{new_id(),ppq/4,ppq/2,37,78,3}};
    app.set_midi_notes(ordinary,authored);
    app.set_clip_smart_arranger_enabled(ordinary,true);
    app.set_clip_smart_arranger_enabled(ordinary,false);
    const auto round_trip=app.snapshot().project;
    CHECK(std::ranges::find(round_trip.clips,ordinary,&Clip::id)->midi->notes==authored);
    CHECK(deserialize(serialize(round_trip))==round_trip);
}

void bass_range_and_clip_bypass() {
    using Kind=processing::MidiKind;
    Application app;
    app.new_project(48000);
    const auto bass=app.add_instrument_track("Bass");
    app.select_smart_voicing_main(bass,bass);
    auto mode=app.snapshot().project.smart_arrangers.front();
    mode.type=SmartArrangerType::bass;
    mode.bass_strings=4;
    app.set_smart_arranger(mode);
    app.add_chord("Cmaj7",0,3*ppq);
    const auto dry=app.create_midi_clip(bass,0,ppq);
    const auto wet=app.create_midi_clip(bass,ppq,ppq);
    app.set_clip_smart_arranger_enabled(dry,true);
    app.set_clip_smart_arranger_enabled(wet,true);
    for(const auto& clip:{dry,wet})
        app.set_midi_notes(clip,{{new_id(),0,ppq,26,93,2}});
    const auto before=app.snapshot().project;
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    CHECK(app.engine()->stopped_graph().midi_notes.front()[0].pitch==26);
    app.set_clip_smart_arranger_enabled(dry,false);
    const auto pitches=[&]{
        std::array<float,256> buffer{};
        app.engine()->process(nullptr,buffer.data(),128);
        app.poll(); // Adopt staged MIDI edits on a device block before reading the graph.
        const auto lane=app.engine()->stopped_graph().midi_notes.front();
        CHECK(lane.size()==2);
        return (std::array{int(lane[0].pitch),int(lane[1].pitch)});
    };
    CHECK((pitches()==std::array{26,26}));
    CHECK(app.undo()&&(pitches()==std::array{26,26}));
    CHECK(app.redo()&&(pitches()==std::array{26,26}));
    mode.bass_strings=5;
    app.set_smart_arranger(mode);
    CHECK((pitches()==std::array{26,26}));
    auto expected_dry=before.clips[0].midi;
    expected_dry->bass_degree_source=expected_dry->notes;
    expected_dry->notes[0].pitch=26;
    CHECK(app.snapshot().project.clips[0].midi==expected_dry);
    CHECK(app.snapshot().project.clips[1].midi==before.clips[1].midi);
    const auto copy=app.duplicate_clip(dry);
    const auto copied=app.snapshot().project;
    CHECK(!std::ranges::find(copied.clips,copy,&Clip::id)->smart_arranger_enabled);
    CHECK(serialize(copied).starts_with("MRS_CORE_SNAPSHOT 62\n"));
    CHECK(deserialize(serialize(copied))==copied);
    Directory dir;
    const auto file=dir.path/"Bass clip bypass.mrsproject";
    app.save_project(file);
    app.open_project(file);
    CHECK(app.snapshot().project==copied);

    auto engine=std::make_unique<audio::AudioEngine>();
    auto external=std::make_shared<audio::ExternalMidiQueue>();
    audio::RenderGraph graph;
    graph.mixer.resize(1);
    graph.live_midi={true};
    graph.midi_monitor={false};
    graph.external_midi=external;
    graph.external_midi_tracks={true};
    engine->prepare({48000,0,2,128},std::move(graph));
    ArrangerMidiRouter router(*engine);
    ArrangerMidiInputRoute route{0,{},DirectMidiDistribution::top_down,mode.settings};
    route.bass=true;
    route.destinations[0]={0};
    route.bass_minimum_pitch=28;
    route.arranger_off={{0,100}};
    route.arranger_on={{100,200}};
    router.configure(std::array{route});
    router.reset(engine->midi_generation(),engine->midi_router_epoch());
    const auto harmony=audio::LiveVoicingTimeline(copied).at(0);
    std::array<float,256> out{};
    const auto match=[&](Kind kind,int pitch,int channel=-1){
        engine->process(nullptr,out.data(),128);
        audio::ExternalMidiQueue::Packet packet;
        while(external->pop(packet))if(packet.event.kind==kind&&packet.event.data1==pitch&&(channel<0||packet.event.channel==channel))return true;
        return false;
    };
    router.input(0,{0,Kind::note_on,2,26,93},0,harmony,99);
    // Degree recording OFF bypasses harmony, not the selected string range.
    CHECK(match(Kind::note_on,38));
    route.bass_record_degrees=true;
    CHECK(router.update_melody_settings(std::array{route}));
    router.input(0,{0,Kind::note_off,2,26,0},0,harmony,100);
    CHECK(match(Kind::note_off,38));
    router.input(0,{0,Kind::note_on,2,26,93},0,harmony,100);
    CHECK(match(Kind::note_on,38));
    route.bass_record_degrees=false;
    CHECK(router.update_melody_settings(std::array{route}));
    router.input(0,{0,Kind::note_off,2,26,0},0,harmony,99);
    CHECK(match(Kind::note_off,38));

    route.bass=false;
    route.clip_playback=true;
    route.instance=Id{"voicing"};
    router.configure(std::array{route});
    router.reset(engine->midi_generation(),engine->midi_router_epoch());
    router.input(0,{0,Kind::note_on,2,37,93},0,harmony,99);
    CHECK(match(Kind::note_on,37,2)); // Normally a voicing keyswitch.
    router.input(0,{0,Kind::note_off,2,37,0},0,harmony,100);
    CHECK(match(Kind::note_off,37,2)); // Raw release across the clip boundary.
    router.input(0,{0,Kind::cc,2,11,101},0,harmony,99);
    CHECK(match(Kind::cc,11,2));
}

void arranger_clip_controller_bypass() {
    using Kind=processing::MidiKind;
    Application app;
    app.new_project(48000);
    const auto lead=app.add_instrument_track("Lead"),voice=app.add_instrument_track("Voice");
    app.select_smart_voicing_main(lead,lead);
    app.set_track_arranger_part(voice,ArrangerPartSource{app.snapshot().project.smart_arrangers.front().id,"v2"});
    app.add_chord("Cmaj7",0,2*ppq);
    const auto off=app.create_midi_clip(lead,0,ppq);
    const auto on=app.create_midi_clip(lead,ppq,ppq);
    app.set_midi_notes(on,{{new_id(),0,ppq,64,100,0}});
    app.set_midi_events(off,{{new_id(),0,2,3,11,101},{new_id(),100,5,3,17,99}});
    app.set_midi_events(on,{{new_id(),0,2,3,11,41}});
    app.set_clip_smart_arranger_enabled(off,false);
    const auto destination=app.create_midi_clip(voice,0,ppq);
    app.set_midi_events(destination,{{new_id(),30,2,5,64,127}});
    app.set_clip_smart_arranger_enabled(destination,false);
    const auto project=app.snapshot().project;
    const std::array tracks{lead,voice};
    auto notes=audio::compile_midi_clips(project,tracks);
    auto events=audio::compile_midi_events(project,tracks);
    audio::apply_project_arrangers(project,tracks,notes,events);
    const auto has=[&](int track,Kind kind,int channel,int data1,int data2){
        return std::ranges::any_of(events[track],[&](const auto& point){
            const auto& e=point.event;
            return e.kind==kind&&e.channel==channel&&e.data1==data1&&e.data2==data2;
        });
    };
    CHECK(has(0,Kind::cc,3,11,101)&&has(0,Kind::pitch_bend,3,17,99));
    CHECK(!has(1,Kind::cc,1,11,101)&&!has(1,Kind::pitch_bend,1,17,99));
    CHECK(has(1,Kind::cc,5,64,127)&&has(1,Kind::cc,5,64,0));
    CHECK(has(1,Kind::cc,1,11,41));
}

void arranger_project_roundtrip() {
    Application app;
    app.new_project(48000);
    const auto lead=app.add_instrument_track("Lead"),voice=app.add_instrument_track("Voice");
    const auto folder=app.create_track_folder("Brass",{lead,voice});
    SmartArranger brass{new_id(),"Brass",folder,lead};
    brass.settings={SmartVoicingType::drop2,SmartVoicingTension::color,SmartVoicingKey{0,0x0ab5}};
    app.set_smart_arranger(brass);
    const ArrangerPartSource part{brass.id,"v2"};
    app.set_track_arranger_part(voice,part);
    SmartArranger other{new_id(),"Voice",voice,voice};
    app.set_smart_arranger(other);
    rejects([&]{app.set_track_arranger_part(lead,ArrangerPartSource{other.id,"v2"});});
    NativeInsert synth;synth.id=new_id();synth.kind=InsertKind::vst3;
    synth.plugin_path="C:/missing/Trombone.vst3";synth.class_id=std::string(32,'A');
    app.services().projects->execute(SetInserts{voice,{synth}});
    synth.id=new_id();synth.plugin_path="C:/missing/Sax.vst3";synth.class_id=std::string(32,'B');
    app.services().projects->execute(SetInserts{voice,{synth}});
    CHECK(std::ranges::find(app.services().projects->state().project->tracks,voice,&Track::id)->arranger_part==part);
    app.services().projects->execute(SetInserts{voice,{}});
    app.rename_track(lead,"Trumpet");
    app.rename_track(voice,"Trombone");
    const auto one=app.duplicate_arranger_tracks(voice);
    auto project=app.snapshot().project;
    CHECK((std::ranges::find(project.tracks,one,&Track::id)->arranger_part==part));
    CHECK(app.undo());
    const auto copy=app.duplicate_arranger_tracks(folder);
    project=app.snapshot().project;
    const auto copied=std::ranges::find(project.smart_arrangers,copy,&SmartArranger::owner);
    CHECK(copied!=project.smart_arrangers.end()&&copied->id!=brass.id&&copied->lead!=brass.lead);
    const auto copy_voice=std::ranges::find_if(project.tracks,[&](const auto& track){
        return track.folder==copy&&track.name=="Trombone";
    });
    CHECK(copy_voice!=project.tracks.end()&&copy_voice->arranger_part==ArrangerPartSource(copied->id,"v2"));
    CHECK(app.undo()&&app.redo()&&app.snapshot().project==project);
    Directory dir;
    const auto file=dir.path/"Arrangers.mrsproject";
    app.save_project(file);
    app.open_project(file);
    CHECK(app.snapshot().project==project);
    app.remove_smart_arranger(brass.id);
    CHECK(std::ranges::find(app.services().projects->state().project->tracks,voice,&Track::id)->arranger_part==part);
    CHECK(app.undo()&&app.snapshot().project==project);
}
void multiple_live_arranger_routes() {
    using Kind=processing::MidiKind;
    auto engine=std::make_unique<audio::AudioEngine>();
    auto external=std::make_shared<audio::ExternalMidiQueue>();
    audio::RenderGraph graph;
    graph.mixer.resize(5);
    graph.live_midi.assign(5,true);
    graph.midi_monitor.assign(5,false);
    graph.external_midi=external;
    graph.external_midi_tracks.assign(5,true);
    engine->prepare({48000,0,2,128},std::move(graph));
    std::array<float,256> out{};
    const auto pump=[&]{engine->process(nullptr,out.data(),128);};
    const auto count=[&](Kind kind){
        std::array<int,5> totals{};
        audio::ExternalMidiQueue::Packet packet;
        while(external->pop(packet))if(packet.event.kind==kind)++totals.at(packet.track);
        return totals;
    };
    auto project=demo_project();
    project.chords={{{"chord"},"Cmaj7",0,ppq}};
    const auto harmony=audio::LiveVoicingTimeline(project).at(0);
    ArrangerMidiInputRoute brass{0,{},DirectMidiDistribution::fill_four};
    brass.destinations[1]={2,3};
    ArrangerMidiInputRoute backing{1,{},DirectMidiDistribution::top_down,SmartVoicingSettings{}};
    backing.destinations[1]={4};
    ArrangerMidiRouter router(*engine);
    router.configure(std::array{brass,backing});
    const auto generation=engine->midi_generation();
    const auto epoch=engine->midi_router_epoch();
    router.reset(generation,epoch);
    CHECK(engine->enqueue({audio::ControlKind::play}));
    router.input(0,{0,Kind::note_on,0,60,90},0,harmony);
    router.input(1,{0,Kind::note_on,0,71,76},0,harmony);
    router.flush(harmony);pump();
    const std::array both{0,0,1,1,1}, brass_only{0,0,1,1,0}, backing_only{0,0,0,0,1}, none{0,0,0,0,0};
    CHECK(count(Kind::note_on)==both);
    router.input(1,{0,Kind::cc,0,64,127},0,harmony);
    router.input(1,{0,Kind::note_off,0,71,0},0,harmony);
    router.input(0,{0,Kind::note_off,0,60,0},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_off)==brass_only);
    router.input(1,{0,Kind::cc,0,64,0},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_off)==backing_only);

    router.input(0,{0,Kind::note_on,0,62,90},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_on)==brass_only);
    engine->reset_live_router();
    router.input(0,{0,Kind::note_on,0,64,90},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_on)==none);
    router.reset(generation,engine->midi_router_epoch());
    brass.destinations[1]={3};
    router.configure(std::array{brass,backing});
    router.input(0,{0,Kind::note_on,0,65,90},0,harmony);
    router.flush(harmony);pump();
    const std::array reassigned{0,0,0,1,0};
    CHECK(count(Kind::note_on)==reassigned);

    // Compare the same Smart Voicing attack before and after the chord change.
    project.chords.push_back({{"next"},"Fm7",ppq,2*ppq});
    const audio::LiveVoicingTimeline changes(project);
    const Timeline timing(project.time,project.sample_rate);
    const auto attackVoice=[&](Tick tick,double advance_ticks){
        backing.prepare_prelisten(project,advance_ticks);
        router.configure(std::array{backing});
        const auto sample=timing.to_samples(tick);
        const auto context=changes.at(sample);
        router.input(1,{0,Kind::note_on,0,71,76},0,context,sample);
        router.flush(context,sample);pump();
        audio::ExternalMidiQueue::Packet packet;
        int voice=-1;
        while(external->pop(packet))if(packet.event.kind==Kind::note_on&&packet.track==4){
            CHECK(voice==-1);voice=packet.event.data1;
        }
        CHECK(voice>=0);
        router.flush(context,sample+1);pump();
        CHECK(count(Kind::note_on)==none);
        router.input(1,{0,Kind::note_off,0,71,0},0,context,sample+1);
        router.flush(context,sample+1);pump();
        CHECK(count(Kind::note_off)==backing_only);
        return voice;
    };
    const auto originalVoice=attackVoice(ppq-1,0.);
    const auto nextVoice=attackVoice(ppq,0.);
    CHECK(originalVoice!=nextVoice);
    CHECK(attackVoice(3*ppq/4-1,ppq/4.)==originalVoice);
    CHECK(attackVoice(3*ppq/4,ppq/4.)==nextVoice);
    // Two physical attacks drained in a single poll must not share the poll's harmony.
    const auto boundary=timing.to_samples(3*ppq/4);
    audio::RealtimeState poll;poll.playback=PlaybackState::playing;poll.sample=boundary+192;
    constexpr std::uint64_t now=1000000000;
    const auto before_sample=arranger_event_sample(poll,now,now-6000000,48000);
    const auto after_sample=arranger_event_sample(poll,now,now-2000000,48000);
    CHECK(before_sample==boundary-96&&after_sample==boundary+96);
    backing.prepare_prelisten(project,ppq/4.);
    router.configure(std::array{backing});
    router.input(1,{0,Kind::note_on,0,71,76},now-6000000,changes.at(before_sample),before_sample);
    router.input(1,{0,Kind::note_on,0,71,76},now-2000000,changes.at(after_sample),after_sample);
    router.flush(changes.at(poll.sample),poll.sample);pump();
    std::vector<int> actual;
    audio::ExternalMidiQueue::Packet packet;
    while(external->pop(packet))if(packet.event.kind==Kind::note_on&&packet.track==4)actual.push_back(packet.event.data1);
    CHECK((actual==std::vector{originalVoice,nextVoice}));
    router.input(1,{0,Kind::note_off,0,71,0},now,changes.at(poll.sample),poll.sample);
    router.flush(changes.at(poll.sample),poll.sample);pump();CHECK(count(Kind::note_off)==backing_only);
    backing.prepare_prelisten(project,0.);
    backing.clip_playback=true;
    router.configure(std::array{backing});
    router.set_playing(true);
    router.input(1,{0,Kind::note_on,0,71,76},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_on)==none);
    router.set_playing(false);
    router.input(1,{0,Kind::note_on,0,71,76},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_on)==backing_only);
    router.set_playing(true);pump();
    CHECK(count(Kind::note_off)==backing_only);
    backing.recording=true;
    router.configure(std::array{backing});
    router.input(1,{0,Kind::note_on,0,71,76},0,harmony);
    router.flush(harmony);pump();
    CHECK(count(Kind::note_on)==backing_only);

    ArrangerMidiInputRoute bass{0,{},DirectMidiDistribution::top_down,SmartVoicingSettings{}};
    bass.bass=true;bass.bass_record_degrees=true;bass.clip_playback=true;bass.instance=new_id();bass.destinations[0]={0};
    router.configure(std::array{bass,backing});
    const audio::LiveVoicingTimeline::Harmony altered{parse_chord_harmony("G7(b9,#11)"),{}};
    const auto expect=[&](Kind kind,int pitch){
        audio::ExternalMidiQueue::Packet packet;
        int seen=0;
        while(external->pop(packet))if(packet.track==0&&packet.event.kind==kind){
            CHECK(packet.event.data1==pitch&&packet.event.channel==2);
            if(kind==Kind::note_on)CHECK(packet.event.data2==93);
            ++seen;
        }
        CHECK(seen==(pitch<0?0:1));
    };
    router.input(0,{0,Kind::note_on,2,37,93},0,altered);pump();expect(Kind::note_on,32);
    router.input(0,{0,Kind::note_off,2,37,0},0,harmony);pump();expect(Kind::note_off,32);
    const audio::LiveVoicingTimeline::Harmony dominant_minor{parse_chord_harmony("C#7"),parse_chord_harmony("F#m7")};
    const audio::LiveVoicingTimeline::Harmony dominant_major{parse_chord_harmony("C#7"),parse_chord_harmony("F#maj7")};
    router.input(0,{0,Kind::note_on,2,69,93},0,dominant_minor);pump();expect(Kind::note_on,57);
    router.input(0,{0,Kind::note_off,2,69,0},0,dominant_major);pump();expect(Kind::note_off,57);
    router.input(0,{0,Kind::note_on,2,69,93},0,dominant_major);pump();expect(Kind::note_on,58);
    router.input(0,{0,Kind::note_off,2,69,0},0,dominant_minor);pump();expect(Kind::note_off,58);
    // Chromatic ON keeps the literal note through a gap and releases that
    // same pitch when harmony changes while the key is held.
    router.input(0,{0,Kind::note_on,2,42,93},0,{});pump();expect(Kind::note_on,42);
    router.input(0,{0,Kind::note_off,2,42,0},0,altered);pump();expect(Kind::note_off,42);
    bass.bass_chromatic=false;
    router.configure(std::array{bass,backing});
    router.input(0,{0,Kind::note_on,2,42,93},0,{});pump();expect(Kind::note_on,-1);
    router.input(0,{0,Kind::note_off,2,42,0},0,altered);pump();expect(Kind::note_off,-1);
    router.input(0,{0,Kind::note_on,2,42,93},0,altered);pump();expect(Kind::note_on,37);
    const auto before_stop=external->epoch(),old_epoch=engine->midi_router_epoch();
    CHECK(engine->enqueue({audio::ControlKind::stop}));pump();
    CHECK(external->epoch()!=before_stop&&engine->midi_router_epoch()!=old_epoch);
    router.reset(generation,engine->midi_router_epoch());
    router.input(0,{0,Kind::note_off,2,42,0},0,harmony);pump();expect(Kind::note_off,-1);
}
void chords() {
    lane_group_regressions();
    smart_voicing_preview();
    Directory dir;const auto media=dir.path/"tone.wav";wav(media);
    Application app;app.import_wav(media);const auto before=*app.services().projects->state().project;
    auto device=std::make_unique<ManualDevice>();auto* driver=device.get();
    app.connect(std::move(device),{0,44100,128,{}, {0,1}});
    const auto id=app.add_chord("C/G",8*ppq,12*ppq),first=app.add_chord("Am",0,4*ppq);
    const auto state=app.services().projects->state();
    CHECK(state.project->chords.front().id==first&&state.project->chords.back().id==id);
    auto other=*state.project;other.chords.clear();CHECK(other==before);
    const auto c=state.project->chords.front();auto value=c;value.symbol="Авторский аккорд";value.end=2*ppq;
    app.services().transport->set_loop(LoopRange{0,1000});
    app.play();std::array<float,256> out{};app.engine()->process(nullptr,out.data(),128);app.poll();
    const auto transport=app.engine()->state();const auto midi_generation=app.engine()->midi_generation();
    const auto insert_generation=app.insert_generation();
    app.update_chord(c,value);
    CHECK(app.engine()->state().sample==transport.sample&&app.engine()->state().loop==transport.loop);
    CHECK(app.engine()->state().playback==PlaybackState::playing&&driver->opens==1);
    CHECK(app.engine()->midi_generation()==midi_generation&&app.insert_generation()==insert_generation);
    CHECK(app.musical().state().current_chord->symbol==value.symbol);
    CHECK(!app.musical().state().harmony);
    CHECK(app.undo()&&app.services().projects->state().project->chords.front()==c);
    CHECK(app.redo()&&app.services().projects->state().project->chords.front()==value);
    const auto revision=app.services().projects->state().revision;
    app.update_chord(value,value);CHECK(app.services().projects->state().revision==revision);
    rejects([&]{app.update_chord(c,c);});
    auto bad=value;bad.end=0;rejects([&]{app.update_chord(value,bad);});
    bad=value;bad.end=9*ppq;rejects([&]{app.update_chord(value,bad);});
    bad=value;bad.symbol.clear();rejects([&]{app.update_chord(value,bad);});
    bad=value;bad.symbol=std::string(257,'a');rejects([&]{app.update_chord(value,bad);});
    bad=value;bad.id=id;rejects([&]{app.update_chord(value,bad);});
    rejects([&]{app.add_chord("Overlap",1,ppq);});rejects([&]{app.add_chord("Negative",-1,1);});
    CHECK(app.services().projects->state().revision==revision);
    CHECK(app.engine()->midi_generation()==midi_generation&&app.insert_generation()==insert_generation);
    const auto copied=app.copy_chord(value,value.end);
    const auto copiedState=app.services().projects->state().project;
    const auto copy=std::find_if(copiedState->chords.begin(),copiedState->chords.end(),[&](const auto& chord){return chord.id==copied;});
    CHECK(copy!=copiedState->chords.end()&&copy->id!=value.id&&copy->symbol==value.symbol);
    CHECK(copy->start==value.end&&copy->end==2*value.end-value.start);
    CHECK(app.engine()->state().sample==transport.sample&&driver->opens==1);
    CHECK(app.engine()->midi_generation()==midi_generation&&app.insert_generation()==insert_generation);
    CHECK(app.undo()&&app.services().projects->state().project->chords.size()==2);
    CHECK(app.redo()&&app.services().projects->state().project->chords==copiedState->chords);
    CHECK(app.undo());
    const auto copyRevision=app.services().projects->state().revision;
    rejects([&]{app.copy_chord(value,0);}); // source overlap: no partial copy/history
    rejects([&]{app.copy_chord(value,8*ppq);});
    rejects([&]{app.copy_chord(c,4*ppq);}); // stale source
    rejects([&]{app.copy_chord(value,max_tick);});
    CHECK(app.services().projects->state().revision==copyRevision);
    app.engine()->process(nullptr,out.data(),128);app.poll();CHECK(app.engine()->state().sample==256&&out.front()!=0);
    app.remove_chord(value);CHECK(app.undo());CHECK(app.redo());CHECK(app.undo());
    app.pause();app.engine()->process(nullptr,out.data(),128);app.poll();
    app.services().transport->set_loop({});
    app.seek(Timeline(before.time,before.sample_rate).to_samples(2*ppq));
    app.engine()->process(nullptr,out.data(),128);app.poll();
    CHECK(!app.musical().state().current_chord&&app.musical().state().next_chord->id==id);
    CHECK(!app.musical().state().harmony);
    app.seek(Timeline(before.time,before.sample_rate).to_samples(8*ppq));
    app.engine()->process(nullptr,out.data(),128);app.poll();
    const auto slash = app.musical().state().harmony;
    CHECK(slash && slash->root == 0 && slash->bass == 7);
    app.stop();app.engine()->process(nullptr,out.data(),128);app.poll();
    auto document=app.snapshot();document.extensions={{"FUTR","keep chord metadata edits"}};
    const auto path=dir.path/"Chords.mrsproject";persistence::save_project(path,document);
    app.open_project(path);CHECK(app.services().projects->state().project->chords==document.project.chords);
    app.update_chord(value,value);CHECK(!app.dirty());
    app.remove_chord(value);app.save_project(path);
    const auto loaded=persistence::load_project(path);
    CHECK(loaded.extensions==document.extensions&&loaded.project.chords.back().id==id);
    auto saved_clips=loaded.project.clips,original_clips=before.clips;
    // Save migrates absolute external media refs to managed relative paths.
    // Chord edits must preserve every clip field except that intended path rewrite.
    for(auto& clip:saved_clips)clip.source.clear();
    for(auto& clip:original_clips)clip.source.clear();
    CHECK(saved_clips==original_clips&&loaded.project.time==before.time);
    rejects([&]{app.remove_chord(value);});
    app.new_project(44100);const auto mic=app.add_audio_track("Mic");app.set_track_armed(mic,true);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    auto settings=app.click_settings();settings.count_bars=1;app.set_click_settings(settings);
    app.start_recording(dir.path/"Precount.wav");CHECK(app.recording());
    rejects([&]{app.add_chord("Blocked",0,ppq);});rejects([&]{app.undo();});
    CHECK(app.services().projects->state().project->chords.empty());
    app.stop();app.engine()->process(nullptr,out.data(),128);app.poll();
}
void video_regions() {
    Directory dir;
    Application app;
    app.new_project();
    const auto source=dir.path/"external.mov";
    std::ofstream(source)<<"untouched";
    const VideoRegion full{source.string(),48000,0,144000,144000,25};
    app.set_video({full});
    auto left=full,right=full;
    left.length=48000;
    right.start+=48000;
    right.offset=48000;
    right.length=72000;
    app.set_video({right,left});
    CHECK(app.undo() && app.snapshot().project.video==std::vector<VideoRegion>{full});
    CHECK(app.redo());
    const auto expected=app.snapshot().project.video;
    CHECK(expected.size()==2 && expected[0]==left && expected[1]==right);
    rejects([&]{app.set_video({full,right});});
    const auto file=dir.path/"edit.mrsproject";
    app.save_project(file);
    const auto moved=dir.path/"moved.mov";
    std::filesystem::rename(source,moved);
    app.open_project(file);
    CHECK(app.snapshot().project.video==expected);
    auto linked=expected;
    for(auto& c:linked)c.source=moved.string();
    app.set_video(linked);
    app.save_project(dir.path/"copy.mrsproject");
    app.open_project(dir.path/"copy.mrsproject");
    CHECK(app.snapshot().project.video==linked);
    // Camera audio import is the normal async audio path, with an atomic video-detach flag.
    app.queue_wav_import({moved},{},linked[1].start,
        [](const auto&,const auto& output,std::stop_token){wav_tone(output,1,48000,144000);},linked[1]);
    eventually([&]{app.poll();return !app.wav_import_status().busy;});
    auto detached=linked;detached[1].camera_detached=true;
    const auto imported=app.snapshot().project;
    CHECK(imported.video==detached&&imported.tracks.size()==1&&imported.clips.size()==1);
    CHECK(imported.clips[0].start==linked[1].start&&imported.clips[0].source_offset==linked[1].offset
          &&imported.clips[0].length==linked[1].length);
    CHECK(app.undo()&&app.snapshot().project.video==linked&&app.snapshot().project.clips.empty());
    CHECK(app.redo()&&app.snapshot().project==imported);
    app.save_project(dir.path/"copy.mrsproject");
    app.open_project(dir.path/"copy.mrsproject");
    CHECK(app.snapshot().project.video==detached&&app.snapshot().project.clips.size()==1);
    int copies=0;
    for(auto& item:std::filesystem::recursive_directory_iterator(dir.path))
        if(item.path().extension()==".mov")++copies;
    CHECK(copies==1 && std::filesystem::file_size(moved)==9);
}
void markers() {
    video_regions();
    Directory dir;Application app;app.new_project();const auto track=app.add_audio_track("Marker fixture");
    const auto before=*app.services().projects->state().project;
    std::vector<Id> ids;for(int kind=0;kind<6;++kind)ids.push_back(app.add_marker("Marker "+std::to_string(kind),ppq,static_cast<MarkerKind>(kind)));
    auto state=app.services().projects->state().project;CHECK(state->markers.size()==6);
    for(std::size_t i=0;i<ids.size();++i)CHECK(state->markers[i].id==ids[i]&&state->markers[i].kind==static_cast<MarkerKind>(i));
    auto other=*state;other.markers.clear();CHECK(other==before);
    auto device=std::make_unique<ManualDevice>();auto* driver=device.get();app.connect(std::move(device),{0,48000,128,{}, {0,1}});
    app.services().transport->set_loop(LoopRange{0,48000});app.play();std::array<float,256> out{};app.engine()->process(nullptr,out.data(),128);app.poll();
    const auto head=app.engine()->state();const auto source=state->markers[2];auto value=source;value.name="Авторский маркер";value.tick=3*ppq;value.kind=MarkerKind::lyric;
    value.color=0xAD5677;
    const auto midi=app.engine()->midi_generation(),inserts=app.insert_generation();app.update_marker(source,value);
    CHECK(app.services().projects->state().project->markers[2]==value&&app.dirty());
    CHECK(driver->opens==1&&app.engine()->state().sample==head.sample&&app.engine()->state().loop==head.loop&&app.engine()->state().playback==head.playback);
    CHECK(app.engine()->midi_generation()==midi&&app.insert_generation()==inserts);
    CHECK(app.undo()&&app.services().projects->state().project->markers[2]==source);CHECK(app.redo());
    const auto revision=app.services().projects->state().revision;app.update_marker(value,value);CHECK(app.services().projects->state().revision==revision);
    rejects([&]{app.update_marker(source,source);});auto bad=value;bad.id=ids[1];rejects([&]{app.update_marker(value,bad);});
    bad=value;bad.tick=-1;rejects([&]{app.update_marker(value,bad);});bad=value;bad.tick=max_tick+1;rejects([&]{app.update_marker(value,bad);});
    bad=value;bad.kind=static_cast<MarkerKind>(6);rejects([&]{app.update_marker(value,bad);});
    rejects([&]{app.add_marker(" ",0);});rejects([&]{app.add_marker(std::string(257,'a'),0);});
    CHECK(app.services().projects->state().revision==revision);
    app.remove_marker(value);CHECK(app.services().projects->state().project->markers.size()==5);CHECK(app.undo()&&app.services().projects->state().project->markers[2]==value);
    app.seek(Timeline(before.time,before.sample_rate).to_samples(ppq));app.engine()->process(nullptr,out.data(),128);app.poll();
    CHECK(app.musical().state().current_marker->id==ids.back()&&app.musical().state().next_marker->id==value.id);
    app.stop();app.engine()->process(nullptr,out.data(),128);app.poll();
    auto document=app.snapshot();document.extensions={{"FUTR","preserve marker metadata"}};
    document.midi.push_back({{"marker-port"},"missing-fixture","Fixture",false,true});
    document.actions.push_back({{"marker-action"},value.id,{"marker-port"},{0,processing::MidiKind::cc,0,1,64}});
    const auto file=dir.path/"Markers.mrsproject";persistence::save_project(file,document);app.open_project(file);
    CHECK(app.services().projects->state().project->markers==document.project.markers&&!app.dirty());
    const auto linkedRevision=app.services().projects->state().revision;rejects([&]{app.remove_marker(value);});
    rejects([&]{app.remove_markers(document.project.markers);});
    CHECK(app.services().projects->state().revision==linkedRevision&&!app.dirty());
    app.transform_markers({value},ppq,true);CHECK(app.snapshot().actions==document.actions&&app.services().projects->state().project->markers.size()==document.project.markers.size()+1);CHECK(app.undo()&&app.services().projects->state().project->markers==document.project.markers);
    auto renamed=value;renamed.name="Linked rename";app.update_marker(value,renamed);CHECK(app.undo()&&app.redo());
    app.save_project(file);const auto saved=persistence::load_project(file);
    CHECK(saved.actions==document.actions&&saved.midi==document.midi&&saved.extensions==document.extensions&&saved.project.markers[2]==renamed);
    app.open_project(file);CHECK(app.services().projects->state().project->markers==saved.project.markers);
    app.set_track_armed(track,true);auto settings=app.click_settings();settings.count_bars=1;app.set_click_settings(settings);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{0}, {0,1}});
    app.start_recording(dir.path/"Precount.wav");CHECK(app.recording());
    rejects([&]{app.add_marker("Blocked",0);});rejects([&]{app.update_marker(renamed,renamed);});rejects([&]{app.remove_marker(source);});rejects([&]{app.undo();});
    app.stop();app.engine()->process(nullptr,out.data(),128);app.poll();
}
void assets() {
    Directory dir; auto file = dir.path / "music.wav"; wav(file); Application app; app.import_wav(file);
    const auto p = app.services().projects->state().project;
    CHECK(p->sample_rate == 44100 && p->clips.front().length == 1000 && p->chords.empty() && p->sections.empty());
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    app.play(); std::array<float,256> output{};
    app.engine()->process(nullptr,output.data(),128); // manual device has no concurrent consumer
    CHECK(output[0] == 0.06103515625f && output[1] == 0.06103515625f); // PCM16 4000/32768 through shared native gain 0.5
    app.poll(); CHECK(app.musical().state().transport.sample == 128);
    app.disconnect(); CHECK(app.engine()->state().sample == 0);
    auto services = app.services(); rejects([&] { app.import_wav(dir.path / "absent.wav"); }); CHECK(app.services().projects == services.projects);
}
void mono_route() {
    Directory dir; const auto file = dir.path / "mono.wav"; wav(file,1);
    Application app; app.import_wav(file);
    CHECK(audio::inspect_wav(file).channels == 1);
    for (const auto& outputs : {std::vector<int>{0},std::vector<int>{0,1},std::vector<int>{0,1,2,3}}) {
        app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{},outputs});
        app.play(); std::array<float,512> buffer{};
        app.engine()->process(nullptr,buffer.data(),128);
        for (std::size_t frame = 0; frame < 128; ++frame) for (std::size_t channel = 0; channel < outputs.size(); ++channel)
            CHECK(buffer[frame*outputs.size()+channel] == (channel < 2 ? 0.06103515625f : 0.0f));
    }
}
void hardware() {
    Directory dir; const auto file = dir.path/"hardware.wav"; wav(file);
    Application app; app.import_wav(file); const auto id = app.services().projects->state().project->tracks.front().id;
    const auto bus=app.add_bus("Cue"); app.set_track_output(id,bus); app.set_hardware_output(bus,{2,3}); app.set_hardware_output(std::nullopt,{0,1});
    // Offline clock remains running while unavailable hardware routes are edited/saved.
    CHECK(app.audio_running()); app.rename_track(bus,"Monitor"); CHECK(app.audio_running());
    app.save_project(dir.path/"routes.mrsproject"); app.open_project(dir.path/"routes.mrsproject"); CHECK(app.audio_running());
    auto device=std::make_unique<ManualDevice>(); const auto driver=device.get(); app.connect(std::move(device),{0,44100,128,{}, {3,1,0,2}});
    CHECK(app.input_names().size() == 4 && app.output_names().size() == 4);
    app.play(); std::array<float,512> out{}; app.engine()->process(nullptr,out.data(),128);
    CHECK(out[0] == 0.1220703125f && out[1] == 0 && out[2] == 0 && out[3] == 0.1220703125f); // selected physical order, bypass master FX
    app.pause(); app.engine()->process(nullptr,out.data(),128); const auto position=app.engine()->state().sample;
    app.set_hardware_output(bus,{3}); CHECK(app.engine()->state().sample == position && driver->opens == 1);
    CHECK(app.undo() && app.redo() && app.engine()->state().sample == position);
    const auto before=app.services().projects->state().revision; rejects([&] { app.set_hardware_output(id,{4}); }); CHECK(app.services().projects->state().revision == before && app.audio_running());
    rejects([&] { app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}}); }); CHECK(app.audio_running() && app.active_outputs() == std::vector<int>{3,1,0,2});
    rejects([&] { app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1,2,3}}); }); CHECK(app.audio_running());
    app.remove_track(bus); CHECK(app.services().projects->state().project->tracks.front().hardware_outputs == std::vector<int>{3}); CHECK(app.undo());
    app.set_hardware_output(bus,{}); app.set_track_output(id,std::nullopt); app.set_hardware_output(std::nullopt,{2,3});
    app.seek(0); app.play(); app.engine()->process(nullptr,out.data(),128); CHECK(out[0] == 0.06103515625f && out[3] == 0.06103515625f && out[1] == 0 && out[2] == 0);
    rejects([&] { app.set_hardware_output(id,{0}); });
}
void offline_export() {
    Directory dir;const auto file=dir.path/"export.wav";wav(file,2,48000);
    Application app;app.import_wav(file);
    const auto track=app.services().projects->state().project->tracks.front().id;
    NativeInsert gain;gain.id=new_id();gain.gain=.5f;
    app.set_inserts(track,{gain});
    NativeInsert master;master.id=new_id();master.gain=.5f;
    app.set_inserts(std::nullopt,{master});
    auto device=std::make_unique<ManualDevice>();auto* driver=device.get();
    app.connect(std::move(device),{0,48000,128,{}, {0,1,2,3}});
    app.seek(100);std::array<float,512> scratch{};app.engine()->process(nullptr,scratch.data(),128);
    const auto before=app.services().projects->state();const auto head=app.engine()->state();
    const auto generation=app.insert_generation();const auto stops=driver->stops;
    std::vector<float> data;
    const auto sink=[&](std::span<const float> block){data.insert(data.end(),block.begin(),block.end());};
    const auto result=app.export_master(3,37,{sink});
    CHECK(result.completed&&result.frames_written==34&&data.size()==68);
    for(float value:data)CHECK(std::abs(value-0.0152587890625f)<1e-7f);
    CHECK(app.audio_running()&&driver->opens==1&&driver->stops==stops+1);
    CHECK(app.services().projects->state().project==before.project&&app.services().projects->state().revision==before.revision);
    CHECK(app.engine()->state().sample==head.sample&&app.engine()->state().playback==head.playback&&app.insert_generation()==generation);
    const auto cancelled=app.export_master(0,1000,{sink,[](const audio::OfflineRenderProgress& p){return p.written<512;}});
    CHECK(!cancelled.completed&&cancelled.frames_written==512&&app.audio_running());
    rejects([&]{app.export_master(0,32,{[](std::span<const float>){throw std::runtime_error("sink failure");}});});
    CHECK(app.audio_running()&&app.engine()->state().sample==head.sample&&app.services().projects->state().project==before.project);
    // Export reads committed clip settings before the device adopts the edit.
    app.set_clip_fades(before.project->clips.front(),32,0);
    data.clear();
    CHECK(app.export_master(0,64,{sink}).completed);
    CHECK(data.size()==128&&data[0]==0.f&&data[1]==0.f);
    CHECK(std::abs(data[64]-0.0152587890625f)<1e-7f);
    app.engine()->process(nullptr,scratch.data(),128);
    app.poll();
    app.set_hardware_output(track,{2,3});data.clear();
    CHECK(app.export_master(0,8,{sink}).completed);
    CHECK(data.size()==16&&std::all_of(data.begin(),data.end(),[](float value){return value==0.f;}));
}
void audio_freeze() {
    for(const auto mode:{FreezeMode::instrument_only,FreezeMode::with_inserts}){
        Directory dir;const auto file=dir.path/"source.wav";wav(file,2,48000);
        Application app;app.import_wav(file);
        const auto track=app.snapshot().project.tracks.front().id;
        app.set_track_color(track,0xC05533u);
        const auto input=app.snapshot().project.clips.front();
        app.set_clip_colors({input.id},0x1166AAu);
        app.set_clip_fades(app.snapshot().project.clips.front(),32,128,FadeCurves{-40,20});
        NativeInsert gain;gain.id=new_id();gain.gain=.5f;app.set_inserts(track,{gain});
        NativeInsert master;master.id=new_id();master.gain=.6f;app.set_inserts(std::nullopt,{master});
        app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
        const auto before=app.snapshot().project;
        const auto length=before.clips.front().length;
        const auto render=[&]{std::vector<float> output;
            CHECK(app.export_master(0,length,{[&](std::span<const float> block){output.insert(output.end(),block.begin(),block.end());}}).completed);
            return output;
        };
        const auto baseline=render();
        CHECK(std::any_of(baseline.begin(),baseline.end(),[](float sample){return sample!=0.f;}));
        auto cancelled=app.prepare_instrument_freeze(track,mode);
        app.finish_instrument_freeze(cancelled,false);
        CHECK(app.snapshot().project==before&&app.audio_running());
        const auto generation=app.insert_generation();
        auto plan=app.prepare_instrument_freeze(track,mode);CHECK(plan->render().completed);
        app.finish_instrument_freeze(plan,true);
        const auto frozen=app.snapshot().project;
        const auto* record=frozen.freeze_for(track);
        const bool baked=mode==FreezeMode::with_inserts;
        CHECK(record&&record->mode==mode&&record->originals==before.clips);
        CHECK(frozen.clips.front().color==0xC05533u&&frozen.clips.front().fade_in==0&&frozen.clips.front().fade_out==0);
        CHECK(frozen.tracks.front().inserts.size()==(baked?0u:1u)&&record->inserts.size()==(baked?1u:0u));
        const auto after=render();
        CHECK(after.size()==baseline.size());
        for(std::size_t i=0;i<after.size();++i)CHECK(std::abs(after[i]-baseline[i])<1e-6f);
        rejects([&]{app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0}});});
        CHECK(app.audio_running());
        CHECK(app.undo()&&app.snapshot().project==before);
        CHECK(app.redo()&&app.snapshot().project==frozen);
        if(!baked)CHECK(app.insert_generation()==generation);
        app.save_project(dir.path/"first"/"Audio.mrsproject");
        const auto relocated=dir.path/"second"/"Audio.mrsproject";
        app.save_project(relocated);
        const auto saved=persistence::load_project(relocated).project;
        const auto& original=saved.freeze_for(track)->originals.front();
        CHECK(original.color==0x1166AAu&&original.fade_curves==before.clips.front().fade_curves);
        for(const auto& key:{saved.clips.front().source,original.source}){
            const auto media=std::filesystem::path(std::u8string(key.begin(),key.end()));
            CHECK(media.is_relative()&&*media.begin()=="Media"&&std::filesystem::exists(relocated.parent_path()/media));
        }
        Application reopened;reopened.open_project(relocated);
        CHECK(reopened.snapshot().project.clips.front().color==0xC05533u);
        reopened.unfreeze_instrument(track);
        CHECK(reopened.snapshot().project.clips==std::vector<Clip>{original});
        CHECK(reopened.snapshot().project.tracks.front().inserts==before.tracks.front().inserts);
        const auto& key=saved.clips.front().source;
        const auto frozen_media=relocated.parent_path()/std::filesystem::path(std::u8string(key.begin(),key.end()));
        CHECK(std::filesystem::remove(frozen_media));
        Application recovered;recovered.open_project(relocated);
        CHECK(!recovered.snapshot().project.freeze_for(track));
        CHECK(recovered.snapshot().project.clips==std::vector<Clip>{original});
    }
}
void freeze_batch() {
    Directory dir;const auto file=dir.path/"source.wav";wav(file,2,48000);
    Application app;app.import_wav(file);
    const auto first=app.snapshot().project.tracks.front().id;
    app.set_track_color(first,0xC05533u);
    const auto second=app.add_audio_track("Bass");
    app.import_wavs({file},second);
    NativeInsert gain_a;gain_a.id=new_id();gain_a.gain=.5f;app.set_inserts(first,{gain_a});
    NativeInsert gain_b;gain_b.id=new_id();gain_b.gain=.4f;app.set_inserts(second,{gain_b});
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto before=app.snapshot().project;
    CHECK(before.clips.size()==2&&before.freeze_for(first)==nullptr&&before.freeze_for(second)==nullptr);
    // Cancelling the batch after one rendered track keeps the project unchanged.
    auto cancelled=app.prepare_freeze_batch({first,second},FreezeMode::with_inserts);
    CHECK(app.export_active()&&cancelled->size()==2);
    CHECK(cancelled->render(0).completed);
    app.finish_freeze_batch(cancelled,false);
    CHECK(app.snapshot().project==before&&app.audio_running());
    // Publishing commits both tracks as one Undo entry.
    auto batch=app.prepare_freeze_batch({first,second},FreezeMode::with_inserts);
    for(std::size_t i=0;i<batch->size();++i)CHECK(batch->render(i).completed);
    CHECK(batch->completed());
    app.finish_freeze_batch(batch,true);
    const auto frozen=app.snapshot().project;
    CHECK(frozen.freeze_for(first)&&frozen.freeze_for(second));
    CHECK(frozen.tracks[0].inserts.empty()&&frozen.tracks[1].inserts.empty());
    CHECK(frozen.clips.size()==2);
    CHECK(app.undo());
    const auto undone=app.snapshot().project;
    CHECK(undone.instrument_freezes.empty()&&undone.clips.size()==2);
    CHECK(undone.tracks[0].inserts.size()==1&&undone.tracks[1].inserts.size()==1);
    CHECK(app.redo()&&app.snapshot().project==frozen);
    app.save_project(dir.path/"Batch.mrsproject");
    Application reopened;reopened.open_project(dir.path/"Batch.mrsproject");
    const auto reopened_project=reopened.snapshot().project;
    CHECK(reopened_project.freeze_for(first)&&reopened_project.freeze_for(second));
}
void offline_worker_export() {
    Directory dir;const auto file=dir.path/"worker.wav";wav(file,2,48000);
    Application app;app.import_wav(file);
    auto device=std::make_unique<ManualDevice>();auto* driver=device.get();
    app.connect(std::move(device),{0,48000,128,{}, {0,1}});
    app.seek(77);std::array<float,256> buffer{};app.engine()->process(nullptr,buffer.data(),128);
    const auto before=app.services().projects->state();const auto head=app.engine()->state();
    auto plan=app.prepare_master_export(3,37);
    CHECK(app.export_active()&&!app.audio_running()&&plan->rate()==48000);
    rejects([&]{app.play();});rejects([&]{app.disconnect();});rejects([&]{app.new_project();});
    rejects([&]{app.prepare_master_export(0,1);});
    std::vector<float> samples;
    auto worker=std::async(std::launch::async,[&]{
        return plan->render({[&](std::span<const float> block){samples.insert(samples.end(),block.begin(),block.end());}});
    });
    const auto result=worker.get();
    CHECK(result.completed&&result.frames_written==34&&samples.size()==68);
    for(float value:samples)CHECK(value==4000.f/65536.f);
    CHECK(app.export_active()&&!app.audio_running());
    rejects([&]{plan->render({[](std::span<const float>){}});});
    app.finish_master_export(plan);plan.reset();
    CHECK(!app.export_active()&&app.audio_running()&&driver->opens==1);
    CHECK(app.services().projects->state().project==before.project&&app.engine()->state().sample==head.sample);
}
void offline_stem_plan() {
    Directory dir;const auto a=dir.path/"A.wav",b=dir.path/"B.wav";wav(a,2,48000);wav(b,2,48000);
    Application app;app.new_project(48000);app.import_wavs({a,b});
    const auto tracks=app.services().projects->state().project->tracks;
    CHECK(tracks.size()==2);
    NativeInsert gain;gain.id=new_id();gain.gain=.5f;app.set_inserts(tracks[1].id,{gain});
    NativeInsert master;master.id=new_id();master.gain=.5f;app.set_inserts(std::nullopt,{master});
    auto device=std::make_unique<ManualDevice>();auto* driver=device.get();
    app.connect(std::move(device),{0,48000,128,{}, {0,1}});
    const auto before=app.services().projects->state();const auto stops=driver->stops;
    const std::array<Id,2> duplicate{tracks[0].id,tracks[0].id};
    const std::array<Id,1> missing{new_id()};
    rejects([&]{app.prepare_stem_export(0,32,{});});
    rejects([&]{app.prepare_stem_export(0,32,duplicate);});
    rejects([&]{app.prepare_stem_export(0,32,missing);});
    CHECK(app.audio_running()&&driver->stops==stops&&!app.export_active());
    const std::array<Id,2> selection{tracks[1].id,tracks[0].id};
    auto plan=app.prepare_stem_export(3,37,selection);
    CHECK(plan->stem_tracks()==std::vector<Id>(selection.begin(),selection.end()));
    CHECK(app.export_active()&&!app.audio_running());
    rejects([&]{plan->render({[](std::span<const float>){}});});
    std::array<std::vector<float>,2> samples;
    auto worker=std::async(std::launch::async,[&]{
        return plan->render_stems({[&](std::size_t index,std::span<const float> data){
            CHECK(index<samples.size());
            samples[index].insert(samples[index].end(),data.begin(),data.end());
        }});
    });
    const auto result=worker.get();
    CHECK(result.completed&&result.frames_written==34&&samples[0].size()==68&&samples[1].size()==68);
    // PCM16 fixture amplitude is 4000/32768. The stem tap precedes both
    // the legacy demo master processor (0.5) and the explicit master insert.
    // Only the selected track's own gain insert is applied to the first stem.
    constexpr float source_sample=4000.f/32768.f;
    for(float value:samples[0])CHECK(std::abs(value-source_sample*.5f)<1e-7f);
    for(float value:samples[1])CHECK(std::abs(value-source_sample)<1e-7f);
    rejects([&]{plan->render_stems({[](std::size_t,std::span<const float>){}});});
    app.finish_master_export(plan);plan.reset();
    CHECK(!app.export_active()&&app.audio_running()&&driver->opens==1);
    CHECK(app.services().projects->state().project==before.project&&app.services().projects->state().revision==before.revision);
    // Inject a late worker-side failure, then finish and retry from the same
    // project/device. No published partial folder, no consumed plan reuse.
    auto failing=app.prepare_stem_export(3,37,selection);
    audio::WavExportCallbacks fail;
    fail.finalize_stems=[](const auto&){throw std::runtime_error("Injected package failure");};
    const auto retry=dir.path/"retry";
    auto failed=std::async(std::launch::async,[&]{return failing->export_stem_wavs(retry,fail);});
    rejects([&]{(void)failed.get();});
    app.finish_master_export(failing);
    CHECK(!std::filesystem::exists(retry)&&app.audio_running()&&!app.export_active());
    rejects([&]{failing->render_stems({[](std::size_t,std::span<const float>){}});});
    auto second=app.prepare_stem_export(3,37,selection);
    auto again=std::async(std::launch::async,[&]{return second->export_stem_wavs(retry);});
    CHECK(again.get().completed);app.finish_master_export(second);
    CHECK(app.audio_running()&&!app.export_active()&&driver->opens==1);
    CHECK(app.services().projects->state().project==before.project&&app.services().projects->state().revision==before.revision);
}
void offline_stem_wavs() {
    Directory dir;
    unsigned passes{};
    const audio::StemRenderSource source=[&](const auto& cb){
        ++passes;
        const std::array<float,8> first{.25f,-.25f,1.5f,-1.5f,0.f,0.f,.5f,.5f};
        const std::array<float,8> second{0.f,0.f,.125f,.125f,.25f,.25f,.5f,.5f};
        cb.write_stem(0,first);cb.write_stem(1,second);
        return audio::OfflineRenderResult{true,4,1.5f};
    };
    const auto dest=dir.path/"stems";
    const auto result=audio::export_stem_wavs24(dest,48000,4,2,source);
    CHECK(result.completed&&passes==1&&result.stems.size()==2);
    CHECK(result.stems[0].frames==4&&result.stems[0].clipped_samples==2&&result.stems[0].peak==1.5f);
    CHECK(result.stems[1].frames==4&&result.stems[1].clipped_samples==0);
    for(const auto name:{"stem-1.wav","stem-2.wav"}){
        const auto info=audio::inspect_wav(dest/name);
        CHECK(info.sample_rate==48000&&info.bits==24&&info.channels==2&&info.frame_count==4&&info.format==1);
    }
    CHECK(audio::load_wav(dest/"stem-1.wav").samples==std::vector<float>({.25f,-.25f,8388607.f/8388608.f,-1.f,0.f,0.f,.5f,.5f}));
    CHECK(audio::load_wav(dest/"stem-2.wav").samples==std::vector<float>({0.f,0.f,.125f,.125f,.25f,.25f,.5f,.5f}));
    rejects([&]{audio::export_stem_wavs24(dest,48000,4,2,source);});
    CHECK(passes==1);
    const auto missing=dir.path/"missing";
    rejects([&]{audio::export_stem_wavs24(missing,48000,4,2,[](const auto& cb){
        const std::array<float,8> data{};cb.write_stem(0,data);
        return audio::OfflineRenderResult{true,4,0.f};
    });});
    CHECK(!std::filesystem::exists(missing));
    const auto race=dir.path/"race";
    rejects([&]{audio::export_stem_wavs24(race,48000,4,2,[&](const auto& cb){
        CHECK(std::filesystem::create_directory(race));return source(cb);
    });});
    CHECK(std::filesystem::is_directory(race)&&std::filesystem::is_empty(race));
    const auto cancel=dir.path/"cancel";
    CHECK(!audio::export_stem_wavs24(cancel,48000,4,2,[](const auto& cb){
        const std::array<float,4> block{};cb.write_stem(0,block);
        return audio::OfflineRenderResult{false,2,0.f};
    }).completed);
    CHECK(!std::filesystem::exists(cancel));
    const auto constant=[](const auto& cb){
        const std::vector<float> first(441*2,.25f),second(441*2,.5f);
        cb.write_stem(0,first);cb.write_stem(1,second);
        return audio::OfflineRenderResult{true,441,.5f};
    };
    const auto converted=dir.path/"converted";
    float progress{};
    const auto converted_result=audio::export_stem_wavs24(converted,44100,441,2,constant,
        {{},[&](float p){CHECK(p>=progress&&p<=1.f);progress=p;return true;}});
    CHECK(converted_result.completed&&progress==1.f&&converted_result.stems[0].frames==480&&converted_result.stems[1].frames==480);
    for(float value:audio::load_wav(converted/"stem-1.wav").samples)CHECK(std::abs(value-.25f)<1e-6f);
    for(float value:audio::load_wav(converted/"stem-2.wav").samples)CHECK(std::abs(value-.5f)<1e-6f);
    const auto cancel_conversion=dir.path/"cancel-conversion";
    CHECK(!audio::export_stem_wavs24(cancel_conversion,44100,441,2,constant,{{},[](float p){return p<.75f;}}).completed);
    CHECK(!std::filesystem::exists(cancel_conversion));
    const auto metadata=dir.path/"metadata";
    audio::WavExportCallbacks finalize;
    finalize.finalize_stems=[&](const auto& staged){
        CHECK(!std::filesystem::exists(metadata));
        CHECK(audio::inspect_wav(staged/"stem-1.wav").frame_count==4);
        std::ofstream file(staged/"Item.mrlive");file<<"fixture";file.close();
    };
    CHECK(audio::export_stem_wavs24(metadata,48000,4,2,source,finalize).completed);
    CHECK(std::filesystem::exists(metadata/"Item.mrlive"));
    const auto broken_metadata=dir.path/"broken-metadata";
    finalize.finalize_stems=[](const auto& staged){
        std::ofstream file(staged/"Item.mrlive");file<<"partial";
        throw std::runtime_error("metadata failure");
    };
    rejects([&]{audio::export_stem_wavs24(broken_metadata,48000,4,2,source,finalize);});
    CHECK(!std::filesystem::exists(broken_metadata));
    const auto input=dir.path/"input.wav";wav(input,2,48000);
    Application app;app.import_wav(input);
    const auto id=app.services().projects->state().project->tracks.front().id;
    const std::array<Id,1> selected{id};
    auto plan=app.prepare_stem_export(3,37,selected);
    const auto actual=dir.path/"actual";
    const auto written=plan->export_stem_wavs(actual);
    CHECK(written.completed&&written.stems[0].frames==34);
    for(float value:audio::load_wav(actual/"stem-1.wav").samples)CHECK(value==4000.f/32768.f);
    app.finish_master_export(plan);
    CHECK(!app.export_active());
    for(const auto& entry:std::filesystem::directory_iterator(dir.path))
        CHECK(!entry.path().filename().string().starts_with(".mrs-export-"));
}
void automation_export(){
    Directory dir;const auto input=dir.path/"source.wav";wav(input,2,48000);
    Application app;app.import_wav(input);
    const auto track=app.services().projects->state().project->clips.front().track;
    const auto bus=app.add_bus("Automated return");
    app.set_track_sends(track,{{bus,.1f,false}});
    app.set_send_gain(track,0,.25f);
    TrackAutomationLane send;send.target={TrackAutomationTarget::send,bus};send.points={{0,.5f}};
    CHECK(app.last_touched(track)==send.target);
    app.set_track_automation(track,send);
    NativeInsert a,b;a.id=new_id();b.id=new_id();a.gain=.75f;b.gain=.5f;
    app.set_inserts(track,{a,b});
    a.gain=1;app.set_inserts(track,{a,b});
    TrackAutomationLane fx;fx.target={TrackAutomationTarget::plugin,a.id,0};fx.points={{0,.5f}};
    CHECK(app.last_touched(track)==fx.target);
    app.set_track_automation(track,fx);
    const auto render=[&](int n,double factor){
        const auto dest=dir.path/("automation-"+std::to_string(n)+".wav");
        CHECK(app.export_wav(dest,0,512).completed);
        const auto pcm=audio::load_wav(dest);
        for(const auto value:pcm.samples)CHECK(std::abs(value-factor*4000./65536)<3e-7);
    };
    render(1,1.5);
    app.set_inserts(track,{b,a});render(2,1.5);
    app.save_project(dir.path/"auto.mrsproject");app.open_project(dir.path/"auto.mrsproject");
    CHECK(app.services().projects->state().project->tracks.front().automation==std::vector<TrackAutomationLane>({send,fx}));
    render(3,1.5);
    const auto clip=app.services().projects->state().project->clips.front().id;
    auto scoped=fx;scoped.points={{0,.25f}};
    app.set_clip_plugin_automation(clip,scoped);render(10,.75);
    CHECK(app.undo());render(11,1.5);CHECK(app.redo());render(12,.75);
    app.save_project(dir.path/"auto-clip.mrsproject");app.open_project(dir.path/"auto-clip.mrsproject");
    CHECK(app.services().projects->state().project->clips.front().automation==std::vector<TrackAutomationLane>{scoped});
    render(13,.75);
    scoped.read=false;app.set_clip_plugin_automation(clip,scoped);render(14,1.5);
    fx.read=false;app.set_track_automation(track,fx);render(4,.75);
    CHECK(app.undo());render(5,1.5);CHECK(app.redo());render(6,.75);
    send.read=false;app.set_track_automation(track,send);render(7,.625);
    send.read=true;app.set_track_automation(track,send);app.set_send_bypassed(track,0,true);render(8,.5);
    app.set_send_bypassed(track,0,false);fx.read=true;app.set_track_automation(track,fx);
    app.set_inserts(track,{b});render(9,.75);
}
void offline_wav_file() {
    automation_export();
    Directory dir;const auto input=dir.path/"input.wav";wav(input,2,48000);
    Application app;app.import_wav(input);
    const auto before=app.services().projects->state();
    const auto dest=dir.path/"mix.wav";
    const auto result=app.export_wav(dest,3,37);
    const auto info=audio::inspect_wav(dest);
    CHECK(result.completed&&result.frames==34&&info.frame_count==34&&info.format==1&&info.bits==24&&info.channels==2&&info.sample_rate==48000);
    const auto data=audio::load_wav(dest);
    for(float value:data.samples)CHECK(value==4000.f/65536.f);
    CHECK(result.clipped_samples==0&&app.services().projects->state().project==before.project&&app.audio_running());
    rejects([&]{app.export_wav(dest,0,32);});
    CHECK(audio::load_wav(dest).samples==data.samples);
    const auto cancelled=dir.path/"cancelled.wav";
    CHECK(!app.export_wav(cancelled,0,1000,{[](const audio::OfflineRenderProgress& p){return p.written<512;}}).completed);
    CHECK(!std::filesystem::exists(cancelled)&&app.audio_running());
    TrackAutomationLane lane;lane.points={{0,.5f,.39f,.21f},{32,1.f}};
    app.set_track_automation(before.project->clips.front().track,lane);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    std::array<float,1792> live{};
    app.seek(0);app.play();
    for(int block=0;block<7;++block)app.engine()->process(nullptr,live.data()+256*block,128);
    app.stop();std::array<float,256> tail{};app.engine()->process(nullptr,tail.data(),128);app.poll();
    const auto automated=dir.path/"bezier.wav";
    CHECK(app.export_wav(automated,0,800).completed);
    const auto pcm=audio::load_wav(automated);
    const auto length=Timeline(before.project->time,48000).to_samples(32);
    CHECK(pcm.samples.size()==1600);
    for(int i=0;i<800;++i){
        const auto expected=(4000./65536)*track_automation_curve(TrackAutomationTarget::volume,.5,1,.39f,std::min(1.,double(i)/length),.21f);
        CHECK(std::abs(live[2*i]-expected)<2e-7&&std::abs(live[2*i+1]-expected)<2e-7);
        CHECK(std::abs(pcm.samples[2*i]-expected)<2e-7&&std::abs(pcm.samples[2*i+1]-expected)<2e-7);
    }
    const auto source=[](const audio::OfflineRenderCallbacks& cb){
        const std::array<float,8> block{1.5f,-1.5f,1.f,-1.f,.25f,-.25f,0.f,0.f};
        cb.write_stereo(block);return audio::OfflineRenderResult{true,4,1.5f};
    };
    const auto clipped=audio::export_wav24(dir.path/"clipped.wav",48000,4,source);
    CHECK(clipped.completed&&clipped.clipped_samples==2&&clipped.peak==1.5f);
    CHECK(audio::load_wav(dir.path/"clipped.wav").samples==std::vector<float>({8388607.f/8388608.f,-1.f,8388607.f/8388608.f,-1.f,.25f,-.25f,0.f,0.f}));
    const auto converted=dir.path/"converted.wav";
    const auto constant=[](const audio::OfflineRenderCallbacks& cb){
        const std::vector<float> samples(441*2,.25f);cb.write_stereo(samples);
        return audio::OfflineRenderResult{true,441,.25f};
    };
    CHECK(audio::export_wav24(converted,44100,441,constant).frames==480);
    const auto resampled=audio::load_wav(converted);
    CHECK(resampled.sample_rate==48000&&resampled.frames()==480);
    for(float value:resampled.samples)CHECK(std::abs(value-.25f)<1e-6f);
    const auto cancel_src=dir.path/"cancel-src.wav";
    CHECK(!audio::export_wav24(cancel_src,44100,441,constant,{{},[](float p){return p<.25f;}}).completed);
    CHECK(!std::filesystem::exists(cancel_src));
    const auto race=dir.path/"race.wav";
    rejects([&]{audio::export_wav24(race,48000,4,[&](const auto& cb){
        std::ofstream other(race,std::ios::binary);other<<"original";other.close();return source(cb);
    });});
    std::ifstream other(race,std::ios::binary);std::string text;other>>text;CHECK(text=="original");
    const auto broken=dir.path/"broken.wav";
    rejects([&]{audio::export_wav24(broken,48000,5,source);});
    CHECK(!std::filesystem::exists(broken));
    for(const auto& entry:std::filesystem::directory_iterator(dir.path))
        CHECK(!entry.path().filename().string().starts_with(".mrs-export-"));
}
void offline_external_ir() {
    Directory dir;const auto root=dir.path/"IR",moved=dir.path/"Moved";
    std::filesystem::create_directory(root);
    const auto source=dir.path/"source.wav";wav(source,2,48000);
    const auto impulse_file=root/"Half.wav";
    std::array<float,128> impulse{};impulse[0]=.5f;
    {audio::Recorder writer(impulse_file,48000,0,{0});writer.capture(impulse.data(),1,128,0);writer.finish();}
    NativeInsert reverb;reverb.id=new_id();reverb.kind=InsertKind::reverb;reverb.reverb.mix=1.f;
    const auto config=processing::ProcessConfig{48000,2,512};
    const auto state=std::make_shared<const processing::GraphState>(processing::insert_graph(std::span<const NativeInsert>(&reverb,1)));
    auto selection_graph=std::make_shared<processing::PreparedGraph>(processing::GraphSnapshot{state,0,false,false},config);
    audio::ReverbLoader selector(selection_graph,reverb.id,config);
    const auto index=audio::index_reverb_library(root);
    CHECK(index.entries.size()==1);
    selector.select(index.entries.front(),root);
    eventually([&]{return selector.snapshot()->phase!=audio::ReverbLoadPhase::loading;});
    CHECK(selector.snapshot()->phase==audio::ReverbLoadPhase::ready&&selector.snapshot()->active);
    reverb.reverb=audio::reverb_selection_state(*selector.snapshot()->active,reverb.reverb);
    selector.shutdown();
    // Relocation must resolve identical bytes from the current library root.
    std::filesystem::rename(root,moved);
    for(const auto kind:{InsertKind::reverb,InsertKind::cab_collection,InsertKind::rig}){
        Application app;app.import_wav(source);
        app.set_reverb_root(moved);app.set_cab_root(moved);
        const auto track=app.services().projects->state().project->tracks.front().id;
        auto fx=reverb;fx.id=new_id();fx.kind=kind;
        app.set_inserts(track,{fx});
        auto device=std::make_unique<ManualDevice>();
        app.connect(std::move(device),{0,48000,128,{}, {0,1}});
        eventually([&]{app.poll();return app.reverb_loader(track,fx.id)->snapshot()->phase==audio::ReverbLoadPhase::ready;});
        app.poll();
        const auto before=app.services().projects->state();
        std::vector<float> output;
        const auto sink=[&](std::span<const float> block){output.insert(output.end(),block.begin(),block.end());};
        CHECK(app.export_master(0,64,{sink}).completed&&output.size()==128);
        // The same native chain prepared by the ordinary asynchronous loader
        // is the reference. Compare first block, including the Cab/Rig filters.
        const auto saved=std::make_shared<const processing::GraphState>(processing::insert_graph(std::span<const NativeInsert>(&fx,1)));
        auto reference=std::make_shared<processing::PreparedGraph>(processing::GraphSnapshot{saved,0,false,false},config);
        audio::ReverbLoader loader(reference,fx.id,config);
        loader.restore(fx.reverb,moved);
        eventually([&]{return loader.snapshot()->phase!=audio::ReverbLoadPhase::loading;});
        CHECK(loader.snapshot()->phase==audio::ReverbLoadPhase::ready);
        loader.activate_quiescent();loader.shutdown();
        std::array<float,128> expected;expected.fill(4000.f/32768.f);
        reference->process(expected.data(),64,0,true);
        for(std::size_t i=0;i<expected.size();++i)CHECK(std::abs(output[i]-expected[i]*.5f)<1e-6f);
        CHECK(app.services().projects->state().project==before.project&&app.audio_running());
        // A missing external file is an explicit failure, not a dry mix.
        const auto hidden=moved/"Hidden.wav";std::filesystem::rename(moved/"Half.wav",hidden);
        output.clear();rejects([&]{app.export_master(0,64,{sink});});
        CHECK(output.empty()&&app.audio_running()&&app.services().projects->state().project==before.project);
        std::filesystem::rename(hidden,moved/"Half.wav");
    }
}
void profiles() {
    ManualDevice driver; auto info=driver.enumerate().front(); auto profile=capture_profile("Stage",info,{0,44100,128,{1},{2,3,0,1}});
    info.index=7; CHECK(resolve_profile(profile,info).device == 7 && resolve_profile(profile,info).inputs == std::vector<int>{1});
    Preferences prefs; prefs.profiles={profile}; CHECK(decode_preferences(encode_preferences(prefs)) == prefs);
    CHECK(decode_preferences("MRS_DESKTOP_CONFIG 3\n0 48000 128 -1 \"\" 2 0 1 0\n0\n").profiles.empty());
    auto bad=info; bad.name="Another interface"; rejects([&] { (void)resolve_profile(profile,bad); });
    bad=info; bad.outputs.resize(2); rejects([&] { (void)resolve_profile(profile,bad); });
    bad=info; std::swap(bad.outputs[2],bad.outputs[3]); rejects([&] { (void)resolve_profile(profile,bad); });
    bad=info; bad.inputs[1]="Renamed"; rejects([&] { (void)resolve_profile(profile,bad); });
    bad=info; bad.max_buffer=64; rejects([&] { (void)resolve_profile(profile,bad); });
    prefs.profiles.push_back(profile); rejects([&] { (void)encode_preferences(prefs); });
    rejects([&] { (void)capture_profile("",info,{7,44100,128,{}, {0,1}}); });
    rejects([&] { (void)decode_preferences("MRS_DESKTOP_CONFIG 4\n0 48000 128 -1 \"\" 2 0 1 0\n0\n17\n"); });
}
void sends() {
    Directory dir; Application app; app.new_project(44100);
    const auto id = app.add_audio_track("Audio"), bus=app.add_bus("Return"), second=app.add_bus("Return 2");
    auto device=std::make_unique<ManualDevice>(); const auto driver=device.get();
    app.connect(std::move(device),{0,44100,128,{0},{0,1}});
    app.set_track_input(id,1); CHECK(driver->last_config.inputs == std::vector<int>{0});
    app.arm_track(id); CHECK(driver->last_config.inputs == std::vector<int>{1} && driver->opens == 2);
    app.set_track_sends(id,{{bus,0.5f,true},{second,0.25f,false}}); CHECK(driver->opens == 2);
    const auto return_count=app.services().projects->state().project->tracks.size();
    (void)app.add_return_send(id,"Atomic return");
    CHECK(app.services().projects->state().project->tracks.size() == return_count+1);
    CHECK(app.undo() && app.services().projects->state().project->tracks.size() == return_count && app.services().projects->state().project->tracks.front().sends.size() == 2);
    const auto position=app.engine()->state().sample; app.set_track_input(id,-1);
    CHECK(!app.has_input() && driver->last_config.inputs.empty() && app.engine()->state().sample == position);
    CHECK(app.undo() && app.has_input() && driver->last_config.inputs == std::vector<int>{1});
    const auto revision=app.services().projects->state().revision;
    rejects([&] { app.set_track_input(id,7); }); CHECK(app.services().projects->state().revision == revision);
    app.play(); std::array<float,256> output{}; app.engine()->process(nullptr,output.data(),128);
    const auto before_preview=*app.services().projects->state().project;
    const auto preview_revision=app.services().projects->state().revision;
    CHECK(app.preview_send_gain(id,second,0.f));app.engine()->process(nullptr,output.data(),128);
    CHECK(app.preview_send_gain(id,bus,16.f));app.engine()->process(nullptr,output.data(),128);
    CHECK(*app.services().projects->state().project==before_preview&&app.services().projects->state().revision==preview_revision);
    CHECK(!app.preview_send_gain(id,new_id(),1.f)&&!app.preview_send_gain(new_id(),bus,1.f));
    rejects([&]{app.preview_send_gain(id,bus,-1.f);});rejects([&]{app.preview_send_gain(id,bus,std::numeric_limits<float>::infinity());});
    bool full=false;for(int i=0;i<1000;++i)if(!app.preview_send_gain(id,bus,.125f)){full=true;break;}CHECK(full);
    app.cancel_mix_preview();app.engine()->process(nullptr,output.data(),128);app.poll();app.engine()->process(nullptr,output.data(),128);
    CHECK(*app.services().projects->state().project==before_preview&&app.services().projects->state().revision==preview_revision);
    CHECK(app.preview_send_gain(id,bus,.75f));app.set_send_gain(id,0,0.75f);
    CHECK(app.services().projects->state().revision==preview_revision+1);
    CHECK(app.services().projects->state().project->tracks.front().sends[1].gain==.25f);
    CHECK(app.undo()&&*app.services().projects->state().project==before_preview&&app.redo());
    const auto stops=driver->stops;const auto generation=app.insert_generation();
    app.set_send_bypassed(id,0,true);app.engine()->process(nullptr,output.data(),128);
    CHECK(app.services().projects->state().project->tracks.front().sends[0].bypass&&app.services().projects->state().project->tracks.front().sends[0].gain==.75f);
    CHECK(app.undo());app.engine()->process(nullptr,output.data(),128);CHECK(!app.services().projects->state().project->tracks.front().sends[0].bypass);
    CHECK(app.redo());app.engine()->process(nullptr,output.data(),128);
    CHECK(driver->stops==stops&&app.insert_generation()==generation&&app.engine()->state().playback==PlaybackState::playing);
    rejects([&] { app.set_track_sends(id,{}); }); rejects([&] { app.set_track_input(id,0); });
    app.pause(); app.engine()->process(nullptr,output.data(),128);
    const auto file=dir.path/"sends.mrsproject"; app.save_project(file);
    const auto saved=*app.services().projects->state().project; app.open_project(file); CHECK(*app.services().projects->state().project == saved);
    CHECK(saved.tracks.front().input == 1 && saved.tracks.front().sends.front().gain == 0.75f);
    CHECK(saved.tracks.front().sends.front().bypass);
    app.remove_track(bus); CHECK(app.services().projects->state().project->tracks.front().sends.size() == 1);
    CHECK(app.undo() && app.services().projects->state().project->tracks.front().sends.size() == 2);
    Preferences p; for (int n=0; n<12; ++n) remember_project(p,dir.path/(std::to_string(n)+".mrsproject"));
    CHECK(p.recent_projects.size() == 10); const auto last=p.recent_projects.front();
    remember_project(p,dir.path/"11.mrsproject"); CHECK(p.recent_projects.front() == last && p.recent_projects.size() == 10);
    CHECK(decode_preferences(encode_preferences(p)) == p);
    CHECK(decode_preferences("MRS_DESKTOP_CONFIG 2\n0 48000 128 -1 \"\" 2 0 1 0\n").recent_projects.empty());
    rejects([&] { (void)decode_preferences("MRS_DESKTOP_CONFIG 3\n0 48000 128 -1 \"\" 2 0 1 0\n11\n"); });
}
void buses() {
    Directory dir; const auto file = dir.path / "bus.wav"; wav(file,1);
    Application app; app.import_wav(file);
    const auto track = app.services().projects->state().project->tracks.front().id;
    const auto bus = app.add_bus("Drums"), parent = app.add_bus("Band");
    app.set_track_output(track,bus); app.set_track_output(bus,parent);
    app.set_track_mix(bus,{0.5f,0,false,false}); app.set_track_mix(parent,{0.5f,0,false,false});
    auto before = app.services().projects->state();
    rejects([&] { app.set_track_output(parent,bus); });
    rejects([&] { app.arm_track(bus); });
    CHECK(app.services().projects->state().revision == before.revision);
    app.save_project(dir.path / "bus.mrsproject");
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    const auto engine = app.engine(); app.play(); std::array<float,1024> output{}; engine->process(nullptr,output.data(),512);
    CHECK(output[0] == 0.0152587890625f);
    rejects([&] { app.set_track_output(track,std::nullopt); }); rejects([&] { (void)app.add_bus("Blocked"); });
    app.set_track_mix(bus,{0.5f,0,true,false}); engine->process(nullptr,output.data(),512); CHECK(output[1022] == 0);
    CHECK(app.undo()); engine->process(nullptr,output.data(),512); CHECK(output[1022] == 0.0152587890625f);
    app.pause(); engine->process(nullptr,output.data(),128); const auto position = engine->state().sample;
    app.remove_track(bus); CHECK(app.engine() == engine && engine->state().sample == position);
    CHECK(app.services().projects->state().project->tracks.front().output == parent);
    CHECK(app.undo()); CHECK(app.services().projects->state().project->tracks.front().output == bus);
    app.save_project(dir.path / "bus.mrsproject"); const auto snapshot = app.snapshot();
    app.open_project(dir.path / "bus.mrsproject"); CHECK(app.snapshot().project == snapshot.project);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}}); app.play(); engine->process(nullptr,output.data(),512);
    CHECK(output[0] == 0.0152587890625f);
    app.stop(); engine->process(nullptr,output.data(),128); app.new_project(44100);
    const auto vocal = app.add_audio_track("Raw"), monitor_bus = app.add_bus("Monitor");
    app.set_track_output(vocal,monitor_bus); app.arm_track(vocal);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    const auto take = dir.path / "raw-bus.wav"; app.start_recording(take);
    std::array<float,512> input{}; input.fill(0.25f); engine->process(input.data(),output.data(),512);
    CHECK(output[0] == 0.125f); // existing demo master processor has gain 0.5
    app.set_track_mix(monitor_bus,{0,1,true,true}); engine->process(input.data(),output.data(),512);
    CHECK(output[1022] == 0 && output[1023] == 0);
    CHECK(app.stop_recording()); const auto raw = audio::load_wav(take);
    CHECK(raw.frames() == 1024); for (const auto value : raw.samples) CHECK(value == 0.25f);
}
void midi_control_write(){
    Directory dir;const auto source=dir.path/"cc.wav";
    CHECK(audio::export_native_float_wav(source,48000,48000*2,[](const auto& sink){
        std::vector<float> signal(48000*4,.25f);sink.write_stereo(signal);
        return audio::OfflineRenderResult{true,48000*2,.25f};
    }).completed);
    Application app;app.import_wav(source);
    const auto track=app.services().projects->state().project->tracks.front().id;
    const auto bus=app.add_bus("CC Send");app.set_track_sends(track,{{bus,.1f,false}});
    const AutomationKey volume{TrackAutomationTarget::volume},pan{TrackAutomationTarget::pan},send{TrackAutomationTarget::send,bus};
    app.set_midi_control(track,{"pedal",-1,{},{{"pedal",0,7,volume},{"pedal",0,10,pan},{"pedal",0,12,send}}});
    for(const auto& key:{volume,pan,send}){
        TrackAutomationLane lane;lane.target=key;
        if(key!=pan)lane.points={{0,.25f},{ppq*2,.25f}};
        app.set_track_automation(track,lane);
    }
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    std::array<float,256> output{};
    auto process=[&]{app.engine()->process(nullptr,output.data(),128);app.poll();};
    app.play();process();
    app.receive_control({"pedal",0,7,0});process();
    CHECK(!app.automation_write_value(track,volume)&&app.automation_control_value(track,volume)==.25f);
    CHECK(app.automation_mode(track,pan)==AutomationMode::read);
    app.receive_control({"pedal",0,10,127});process();
    CHECK(app.automation_write_value(track,pan)==1);
    std::this_thread::sleep_for(std::chrono::milliseconds(170));process();
    CHECK(app.services().projects->state().project->tracks.front().mix.pan==1);
    app.stop();process();
    app.set_automation_mode(track,volume,AutomationMode::touch);
    app.set_automation_mode(track,pan,AutomationMode::latch);
    app.set_automation_mode(track,send,AutomationMode::write);
    const auto rev=app.services().projects->state().revision;
    app.play();process();
    app.receive_control({"pedal",0,7,0});app.receive_control({"pedal",0,10,127});app.receive_control({"pedal",0,12,0});
    process();
    CHECK(app.automation_write_value(track,volume)==0&&app.automation_write_value(track,pan)==1&&app.automation_write_value(track,send)==0);
    std::this_thread::sleep_for(std::chrono::milliseconds(170));process();
    CHECK(!app.automation_write_value(track,volume)&&app.automation_write_value(track,pan)==1&&app.automation_write_value(track,send)==0);
    CHECK(app.services().projects->state().revision==rev);
    app.stop();process();CHECK(app.services().projects->state().revision==rev+1);
}
void automation_write(){
    midi_control_write();
    Directory dir;const auto source=dir.path/"write.wav";
    CHECK(audio::export_native_float_wav(source,48000,48000*4,[](const auto& sink){
        std::vector<float> signal(48000*8,.25f);sink.write_stereo(signal);
        return audio::OfflineRenderResult{true,48000*4,.25f};
    }).completed);
    Application app;app.import_wav(source);
    const auto track=app.services().projects->state().project->tracks.front().id;
    const auto bus=app.add_bus("Send write");app.set_track_sends(track,{{bus,.1f,false}});
    NativeInsert gain;gain.id=new_id();gain.gain=.75f;app.set_inserts(track,{gain});
    const AutomationKey volume{TrackAutomationTarget::volume},pan{TrackAutomationTarget::pan},send{TrackAutomationTarget::send,bus},plugin{TrackAutomationTarget::plugin,gain.id,0};
    app.set_automation_mode(track,volume,AutomationMode::touch);
    CHECK(app.services().projects->state().project->tracks.front().automation.size()==1);
    app.set_automation_mode(track,volume,AutomationMode::read);
    for(const auto& key:{volume,pan,send,plugin}){
        TrackAutomationLane lane;lane.target=key;lane.points={{0,key==volume?.4f:key==plugin?.25f:0.f},{ppq*4,key==volume?.4f:key==plugin?.25f:0.f}};
        app.set_track_automation(track,lane);
    }
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto lanes=[&]{return app.services().projects->state().project->tracks.front().automation;};
    const auto lane=[&](const AutomationKey& key){const auto all=lanes();return *std::ranges::find(all,key,&TrackAutomationLane::target);};
    const auto before=lanes();
    app.set_automation_mode(track,volume,AutomationMode::touch);
    app.set_automation_mode(track,pan,AutomationMode::latch);
    app.set_automation_mode(track,send,AutomationMode::latch);
    app.set_automation_mode(track,plugin,AutomationMode::touch);
    CHECK(!app.write_automation_value(track,volume,.1f,false)); // stopped does not record
    const auto revision=app.services().projects->state().revision;
    app.play();std::array<float,1024> output{};
    auto process=[&]{app.engine()->process(nullptr,output.data(),512);app.poll();};
    process();CHECK(std::abs(output.back()-.05f)<1e-5f);const auto tick=[&]{const auto p=app.services().projects->state().project;return Timeline(p->time,p->sample_rate).to_ticks(app.engine()->state().sample);};
    const auto begin=tick();CHECK(app.write_automation_value(track,volume,.8f,false));
    CHECK(app.automation_write_value(track,volume)==.8f);process();CHECK(std::abs(output.back()-.1f)<1e-5f);
    CHECK(app.write_automation_value(track,pan,-.5f,true));
    CHECK(app.preview_send_gain(track,bus,.3f));app.set_send_gain(track,0,.3f);
    CHECK(app.automation_write_value(track,send)==.3f);
    auto adjusted=gain;adjusted.gain=1.5f;app.preview_inserts(track,{adjusted});CHECK(app.automation_write_value(track,plugin).has_value());process();
    // .25 * 1.5 plugin * .8 volume * .5 (legacy master) * .5 right pan, plus existing Send route.
    CHECK(output[1022]>output[1023]&&output[1023]>.075f);
    app.set_inserts(track,{adjusted});CHECK(!app.automation_write_value(track,plugin));
    CHECK(app.write_automation_value(track,volume,.6f,true));const auto end=tick();
    CHECK(!app.automation_write_value(track,volume)&&app.automation_write_value(track,pan)==-.5f);
    process();CHECK(app.services().projects->state().revision==revision);CHECK(lanes()==before);
    CHECK(app.automation_write_lane(track,volume)->points.size()>2);
    app.stop();process();
    CHECK(app.services().projects->state().revision==revision+1);
    auto written=lanes();CHECK(written!=before);
    CHECK(envelope_value(lane(volume),begin,0)==.8f);CHECK(envelope_value(lane(volume),end,0)==.6f);
    CHECK(envelope_value(lane(volume),end+2,0)==.4f);
    CHECK(envelope_value(lane(pan),end,0)==-.5f);CHECK(envelope_value(lane(send),end,0)==.3f);
    CHECK(lane(plugin).points.size()>2);
    CHECK(app.services().projects->state().project->tracks.front().mix==Track::Mix{});
    CHECK(app.services().projects->state().project->tracks.front().inserts.front()==gain);
    CHECK(app.undo()&&lanes()==before);CHECK(app.redo()&&lanes()==written);
    app.save_project(dir.path/"written.mrsproject");app.open_project(dir.path/"written.mrsproject");
    CHECK(lanes()==written);CHECK(app.automation_mode(track,volume)==AutomationMode::read);
    app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    app.set_automation_mode(track,volume,AutomationMode::write);
    app.play();process();CHECK(app.automation_write_value(track,volume));process();
    app.stop();process();CHECK(app.automation_mode(track,volume)==AutomationMode::read);
    // Record a direct plugin parameter into the clip, never into its track lane.
    const auto clipId=app.services().projects->state().project->clips.front().id;
    const auto trackBeforeClipWrite=lanes();
    TrackAutomationLane clipLane;clipLane.target=plugin;clipLane.points={{0,.25f},{48000*4,.25f}};
    app.set_clip_plugin_automation(clipId,clipLane);
    app.set_clip_plugin_automation_mode(clipId,plugin,AutomationMode::touch);
    CHECK(app.clip_plugin_automation_mode(clipId,plugin)==AutomationMode::touch);
    CHECK(app.automation_mode(track,plugin)==AutomationMode::read);
    app.seek(0);app.play();process();const auto onset=app.engine()->state().sample;
    CHECK(app.write_automation_value(track,plugin,.65f,false));process();
    CHECK(app.clip_plugin_automation_preview(clipId,plugin).has_value());
    CHECK(lanes()==trackBeforeClipWrite);
    CHECK(app.write_automation_value(track,plugin,.7f,true));app.stop();process();
    const auto recorded=app.services().projects->state().project->clips.front().automation.front();
    CHECK(std::abs(envelope_value(recorded,onset,0)-.65f)<1e-5f&&lanes()==trackBeforeClipWrite);
    CHECK(app.undo()&&app.services().projects->state().project->clips.front().automation.front()==clipLane);
    CHECK(app.redo()&&app.services().projects->state().project->clips.front().automation.front()==recorded);
    // Seek/punch and loop use disjoint segments rather than connecting across a gap.
    AutomationWriteEntry w;w.lane=before.front();w.target=volume;w.base=.4f;
    w.write_at(100,.8f);w.write_at(200,.8f);w.write_at(50,.2f);w.write_at(60,.2f);w.close_segment();
    CHECK(envelope_value(w.lane,55,0)==.2f);CHECK(envelope_value(w.lane,80,0)==.4f);CHECK(envelope_value(w.lane,150,0)==.8f);
    TrackAutomationLane curved;curved.target=volume;curved.points={{0,.2f,.19f,.32f},{1000,1.2f}};
    AutomationWriteEntry punch;punch.lane=curved;punch.target=volume;punch.write_at(400,.8f);punch.write_at(600,.8f);punch.close_segment();
    for(Tick t:{100,200,300,700,800,900})CHECK(std::abs(envelope_value(punch.lane,t,0)-envelope_value(curved,t,0))<1e-5f);
    // Clip moves and duplicates include the relevant track envelope in one Undo.
    app.new_project(48000);
    const auto sourceTrack=app.add_instrument_track("Automation source");
    const auto targetTrack=app.add_instrument_track("Automation target");
    const auto moving=app.create_midi_clip(sourceTrack,ppq,ppq);
    TrackAutomationLane authored;authored.target=pan;authored.points={{0,-.8f},{ppq+40,-.4f,.1f,.3f},{ppq+600,.6f},{3*ppq,.9f}};
    app.set_track_automation(sourceTrack,authored);
    const auto original=*app.services().projects->state().project;
    const Timeline timeline(original.time,original.sample_rate);
    app.move_clips({moving},timeline.to_samples(3*ppq)-timeline.to_samples(ppq),1);
    const auto moved=*app.services().projects->state().project;
    CHECK(moved.clips.front().track==targetTrack&&moved.clips.front().midi->start==3*ppq);
    const auto& sourceLane=moved.tracks[0].automation.front();const auto& targetLane=moved.tracks[1].automation.front();
    CHECK(std::ranges::find(sourceLane.points,ppq+40,&TrackAutomationPoint::tick)==sourceLane.points.end());
    const auto targetFirst=std::ranges::find(targetLane.points,3*ppq+40,&TrackAutomationPoint::tick);CHECK(targetFirst!=targetLane.points.end()&&targetFirst->value==-.4f);
    const auto targetSecond=std::ranges::find(targetLane.points,3*ppq+600,&TrackAutomationPoint::tick);CHECK(targetSecond!=targetLane.points.end()&&targetSecond->value==.6f);
    CHECK(std::abs(envelope_value(sourceLane,ppq-10,0)-envelope_value(authored,ppq-10,0))<1e-5f);
    CHECK(app.undo()&&*app.services().projects->state().project==original);CHECK(app.redo()&&*app.services().projects->state().project==moved);
    const auto copies=app.duplicate_clips_at_ticks({moving},2*ppq);
    CHECK(copies.size()==1&&app.services().projects->state().project->clips.size()==2);
    const auto& copiedLane=app.services().projects->state().project->tracks[1].automation.front();
    const auto copiedFirst=std::ranges::find(copiedLane.points,5*ppq+40,&TrackAutomationPoint::tick);CHECK(copiedFirst!=copiedLane.points.end()&&copiedFirst->value==-.4f);
    CHECK(app.undo()&&*app.services().projects->state().project==moved);
    const std::vector<MidiChannelEvent> controllers{{new_id(),100,2,0,11,45},{new_id(),700,2,0,11,99},{new_id(),320,2,0,1,80}};
    app.set_midi_events(moving,controllers);
    const auto midiBefore=*app.services().projects->state().project;
    const auto split=app.split_clip(moving,timeline.to_samples(3*ppq+ppq/2));
    CHECK(app.services().projects->state().project->clips.size()==2);
    const auto& right=app.services().projects->state().project->clips.back();
    CHECK(right.id==split&&right.midi->events.size()==controllers.size()&&right.midi->source_offset==ppq/2);
    for(std::size_t n=0;n<controllers.size();++n){auto event=right.midi->events[n];event.id=controllers[n].id;CHECK(event==controllers[n]);}
    const auto merged=app.merge_midi_clips({moving,split});
    const auto& result=app.services().projects->state().project->clips.front();CHECK(result.id==merged&&result.midi->start==3*ppq);
    CHECK(std::ranges::any_of(result.midi->events,[](const auto& event){return event.kind==2&&event.data1==11&&event.start==700&&event.data2==99;}));
    CHECK(app.undo()&&app.undo()&&*app.services().projects->state().project==midiBefore);

}
void mixer() {
    Directory dir; const auto file = dir.path / "mix.wav"; wav(file,1);
    Application app; app.import_wav(file);
    const auto track = app.services().projects->state().project->tracks.front().id;
    app.save_project(dir.path / "mix.mrsproject");
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    const auto engine = app.engine(); app.play(); std::array<float,1024> output{};
    engine->process(nullptr,output.data(),128);
    const auto callbacks = engine->metrics().callbacks;
    app.set_track_mix(track,{0.5f,1,false,false}); app.set_master_gain(0.5f);
    CHECK(app.dirty() && app.engine() == engine && engine->metrics().callbacks == callbacks);
    engine->process(nullptr,output.data(),512);
    CHECK(output[1022] == 0 && output[1023] == 0.0152587890625f);
    CHECK(app.undo()); engine->process(nullptr,output.data(),128);
    CHECK(app.services().projects->state().project->master_gain == 1);
    CHECK(app.redo()); engine->process(nullptr,output.data(),128);
    app.stop(); engine->process(nullptr,output.data(),128); app.save_project(dir.path / "mix.mrsproject");
    app.open_project(dir.path / "mix.mrsproject");
    CHECK(!app.dirty()); const auto p = app.services().projects->state().project;
    CHECK(p->tracks.front().mix.gain == 0.5f && p->tracks.front().mix.pan == 1 && p->master_gain == 0.5f);
    const auto revision = app.services().projects->state().revision;
    rejects([&] { app.set_track_mix(track,{1,2,false,false}); });
    rejects([&] { app.set_master_gain(-1); });
    CHECK(app.services().projects->state().revision == revision);
    app.remove_track(track); CHECK(app.undo() && app.services().projects->state().project->tracks.front().mix.gain == 0.5f);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    // Saturated previews must restore even when commit is a model no-op.
    for (int n=0; n<20; ++n) (void)app.preview_mix(track,{0,0,false,false},0);
    app.cancel_mix_preview(); app.engine()->process(nullptr,output.data(),512); app.poll();
    app.play(); app.engine()->process(nullptr,output.data(),512);
    CHECK(output[1022] == 0 && output[1023] == 0.0152587890625f);
    app.stop(); app.engine()->process(nullptr,output.data(),128);
    app.set_track_automation_expanded(track,true);
    TrackAutomationLane lane;lane.target=TrackAutomationTarget::volume;lane.color=0x44aa88;lane.points={{0,.25f},{ppq,1.f}};
    app.set_track_automation(track,lane);CHECK(app.services().projects->state().project->tracks.front().automation==std::vector<TrackAutomationLane>{lane});
    CHECK(app.undo());CHECK(app.services().projects->state().project->tracks.front().automation.empty());CHECK(app.redo());
    app.save_project(dir.path/"mix.mrsproject");app.open_project(dir.path/"mix.mrsproject");
    CHECK(app.services().projects->state().project->tracks.front().automation==std::vector<TrackAutomationLane>{lane});CHECK(app.services().projects->state().project->tracks.front().automation_expanded);
    lane.points.front().bend=.04f;app.set_track_automation(track,lane);
    app.set_track_automation_view(track,TrackAutomationTarget::volume,false,112);lane.visible=false;lane.height=112;
    CHECK(app.services().projects->state().project->tracks.front().automation.front()==lane);
    {const std::array<Id,1> tracks{track};const auto projected=audio::compile_track_automation(*app.services().projects->state().project,tracks);CHECK(projected.front().volume.size()==2&&projected.front().volume.front().bend==.04f);}
    app.save_project(dir.path/"mix.mrsproject");app.open_project(dir.path/"mix.mrsproject");CHECK(app.services().projects->state().project->tracks.front().automation.front()==lane);
    app.set_track_automation_view(track,TrackAutomationTarget::volume,true,112);lane.visible=true;CHECK(app.services().projects->state().project->tracks.front().automation.front()==lane);
    lane.points.front().control_x=.23f;app.set_track_automation(track,lane);
    app.save_project(dir.path/"mix.mrsproject");app.open_project(dir.path/"mix.mrsproject");
    CHECK(app.services().projects->state().project->tracks.front().automation.front()==lane);
    auto disabled=lane;disabled.read=false;app.set_track_automation(track,disabled);CHECK(app.services().projects->state().project->tracks.front().automation.front()==disabled);
    const auto initialMap=app.services().projects->state().project->time;
    app.edit_project_tempos(initialMap,{{0,115}},false);const auto fasterMap=app.services().projects->state().project->time;
    CHECK(app.services().projects->state().project->tracks.front().automation.front().points.back().tick==ppq*115/120);
    app.set_track_automation_view(track,TrackAutomationTarget::volume,false,130);disabled.visible=false;disabled.height=130;
    app.save_project(dir.path/"mix.mrsproject");app.open_project(dir.path/"mix.mrsproject");
    app.edit_project_tempos(fasterMap,initialMap.tempos,false);
    CHECK(app.services().projects->state().project->tracks.front().automation.front()==disabled);
    app.new_project(44100); const auto vocal = app.add_audio_track("Raw take"); app.arm_track(vocal);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    const auto take = dir.path / "raw-mix.wav"; app.start_recording(take);
    std::array<float,512> input{}; input.fill(0.25f);
    app.engine()->process(input.data(),output.data(),512);
    app.set_track_mix(vocal,{0,1,true,true}); app.set_master_gain(0);
    app.engine()->process(input.data(),output.data(),512); CHECK(output[1022] == 0 && output[1023] == 0);
    CHECK(app.stop_recording()); const auto raw = audio::load_wav(take);
    CHECK(raw.frames() == 1024); for (const auto value : raw.samples) CHECK(value == 0.25f);
}

void studio_worker_timeout_recovery() {
    Directory dir;
    Application app;
    app.new_project(44100);
    const auto track=app.add_audio_track("Monitoring");
    app.set_track_input(track,0);
    app.set_track_monitoring(track,true);
    app.save_project(dir.path/"Recovery.mrsproject");
    auto device=std::make_unique<ManualDevice>();auto* manual=device.get();
    app.connect(std::move(device),{0,44100,128,{0},{0,1},2});
    std::array<float,128> input{};input.fill(.25f);
    std::array<float,256> output{};
    app.seek(1234);app.engine()->process(input.data(),output.data(),128);app.poll();
    const auto project=app.services().projects->state();
    const auto position=app.engine()->state();
    const auto generation=app.insert_generation(),recovered=app.processing_recovery_count();
    const auto faultSequence=app.processing_fault_report().sequence;
    CHECK(app.workspace()!=Workspace::live&&!app.path().empty()&&app.audio_running());
    // Inject the exact latched state of a completed watchdog fault with the
    // manual device quiescent; no sleeps, vendor plugin or concurrent DSP.
    audio::AudioEngineTestAccess::worker_timeout(*app.engine());
    app.engine()->process(input.data(),output.data(),128);
    CHECK(std::all_of(output.begin(),output.end(),[](float v){return v==0.f;}));
    app.poll();
    CHECK(app.audio_running()&&!app.engine()->metrics().processing_fault&&
          app.processing_recovery_count()==recovered+1&&manual->opens==1);
    CHECK(app.processing_fault_report().sequence==faultSequence+1&&
          app.processing_fault_report().worker_timeouts==1&&!app.processing_fault_report().plugin_failed);
    CHECK(app.engine()->state().sample==position.sample&&app.engine()->state().playback==position.playback&&
          app.insert_generation()==generation&&app.services().projects->state().project==project.project&&
          app.services().projects->state().revision==project.revision);
    app.engine()->process(input.data(),output.data(),128);
    CHECK(std::any_of(output.begin(),output.end(),[](float v){return v!=0.f;}));
    // Persistent failure without a new editor revision remains latched,
    // rather than spinning in automatic stop/rebuild/restart cycles.
    audio::AudioEngineTestAccess::worker_timeout(*app.engine());
    app.poll();app.poll();
    CHECK(!app.audio_running()&&app.engine()->metrics().processing_fault&&
          app.processing_recovery_count()==recovered+1);
    // A different fault category is not a worker timeout and stays explicit.
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1},2});
    audio::AudioEngineTestAccess::processing_fault(*app.engine());
    app.poll();
    CHECK(!app.audio_running()&&app.engine()->metrics().processing_fault&&
          app.processing_fault_report().worker_timeouts==0&&app.processing_recovery_count()==recovered+1);
}
void audio_settings() {
    Application app;
    app.connect(audio::make_offline_device(),{0,48000,128,{}, {0,1}}); CHECK(app.audio_running());
    app.connect(audio::make_offline_device(),{0,48000,64,{0}, {0,1}}); CHECK(app.audio_running() && app.engine()->config().input_channels == 1);
    rejects([&] { app.connect(audio::make_offline_device(),{0,48000,63,{}, {0,1}}); }); CHECK(app.audio_running()); // validate before closing
    rejects([&] { app.connect(audio::make_offline_device(),{0,44100,128,{}, {0,1}}); });
    CHECK(app.audio_running() && app.engine()->config().sample_rate == 48000 && app.engine()->config().input_channels == 1);
    app.connect(audio::make_offline_device(),{0,48000,128,{}, {0,1}}); CHECK(app.audio_running());
    app.disconnect(); CHECK(!app.audio_running() && app.engine()->state().sample == 0);
}
void arrangement() {
    {
        Application channels;channels.new_project(48000);const auto a=channels.add_audio_track("Audio"),b=channels.add_bus("Return");channels.set_track_output(a,b);channels.set_track_sends(a,{{b,1,false}});
        channels.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});const auto original=channels.snapshot().project;const auto generation=channels.insert_generation();
        channels.set_track_color(a,0x36b9b7);CHECK(channels.insert_generation()==generation&&channels.history_preserves_plugins(false));
        const auto colored=channels.snapshot().project;CHECK(colored.clips==original.clips&&colored.tracks.front().color==0x36b9b7u);CHECK(deserialize(serialize(colored))==colored);
        CHECK(channels.undo()&&channels.snapshot().project==original);CHECK(channels.redo()&&channels.snapshot().project==colored);
        const auto revision=channels.services().projects->state().revision;channels.set_track_color(a,0x36b9b7);channels.reorder_track(a,0);CHECK(channels.services().projects->state().revision==revision);
        channels.reorder_track(a,1);auto reordered=colored;std::swap(reordered.tracks[0],reordered.tracks[1]);CHECK(channels.snapshot().project==reordered&&channels.insert_generation()==generation&&channels.history_preserves_plugins(false));
        CHECK(channels.undo()&&channels.snapshot().project==colored&&channels.insert_generation()==generation);CHECK(channels.redo()&&channels.snapshot().project==reordered&&channels.insert_generation()==generation);
        rejects([&]{channels.reorder_track(a,99);});CHECK(channels.snapshot().project==reordered);rejects([&]{channels.set_track_color(a,0x1000000);});
    }
    Directory dir; auto a = dir.path / "one.wav", b = dir.path / "two.wav"; wav(a); wav(b);
    Application app; app.new_project(44100);
    const auto service = app.services().projects; const auto graph = app.graphs(); const auto id = service->state().project->id;
    app.import_wavs({a,b});
    CHECK(service == app.services().projects && graph == app.graphs());
    CHECK(service->state().project->id == id && service->state().project->tracks.size() == 2);
    CHECK(service->state().project->clips.size() == 2);
    CHECK(app.undo() && service->state().project->tracks.empty());
    CHECK(app.redo() && service->state().project->tracks.size() == 2);
    auto before = *service->state().project;
    rejects([&] { app.import_wavs({a,dir.path / "missing.wav"}); });
    CHECK(*service->state().project == before);
    app.reorder_track(before.tracks.front().id,1);
    CHECK(service->state().project->tracks.back().id == before.tracks.front().id);
    app.remove_track(before.tracks.front().id);
    CHECK(service->state().project->tracks.size() == 1 && service->state().project->clips.size() == 1);
    auto saved = dir.path / "arrange.mrsproject"; app.save_project(saved);
    CHECK(persistence::load_project(saved).project.tracks.size() == 1);
    CHECK(app.undo() && service->state().project->tracks.size() == 2);
    CHECK(app.snapshot().mixer.size() == 2);
    auto third = app.add_audio_track("Empty"); CHECK(service->state().project->tracks.back().id == third);
    app.prepare_waveforms();
    const auto source = service->state().project->clips.front().source;
    eventually([&] { app.poll(); return app.waveform(source) != nullptr; });
    CHECK(app.waveform(source)->frames() == 1000);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    app.remove_track(third); // same opened backend, rebuilt renderer
    CHECK(app.audio_running());
    app.play(); std::array<float,256> output{}; app.engine()->process(nullptr,output.data(),128);
    CHECK(output[0] == 0.1220703125f); // BOTH imported tracks, shared gain 0.5
    rejects([&] { app.add_audio_track("While playing"); });
    rejects([&] { app.undo(); });
    app.stop(); app.engine()->process(nullptr,output.data(),128); app.poll();
    app.save_project(saved); auto snapshot = app.snapshot(); app.open_project(saved);
    CHECK(app.snapshot().project == snapshot.project);
    // Reopen a session whose monitored input/output selectors exceed the offline clock.
    Application session;session.new_project(44100);const auto mic=session.add_audio_track("Stereo input");
    session.connect(std::make_unique<ManualDevice>(),{0,44100,256,{}, {0,1,2,3}});
    session.set_track_input(mic,2,true);session.set_track_monitoring(mic,true);session.set_hardware_output({}, {2,3});
    const auto sessionFile=dir.path/"hardware-session.mrsproject";session.save_project(sessionFile);session.open_project(sessionFile);
    session.connect(audio::make_offline_device(),{0,44100,128,{}, {0,1}});
    CHECK(session.audio_running() && session.audio_name()=="Offline clock (no sound)");
    CHECK(session.services().projects->state().project->tracks.front().input==2);
    CHECK(session.services().projects->state().project->master_outputs==std::vector<int>({2,3}));
    auto reconnected=std::make_unique<ManualDevice>();auto* driver=reconnected.get();
    session.connect(std::move(reconnected),{0,44100,256,{0}, {0,1,2,3}});
    CHECK(session.audio_running() && driver->last_config.inputs==std::vector<int>({2,3}));
    CHECK(driver->last_config.buffer_frames==256 && driver->last_config.outputs==std::vector<int>({0,1,2,3}));
    Application other; other.new_project(48000);other.import_wavs({a});
    CHECK(other.services().projects->state().project->clips.front().length == 1089); // ceil(1000*48000/44100)
}
void nonplaying_edits() {
    Directory dir; auto file = dir.path / "edit.wav"; wav(file);
    Application app; app.new_project(44100);
    app.import_wavs({file});
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    std::array<float,256> output{};
    // Seeking away from zero while stopped must not prevent edits or reset position.
    app.seek(400); app.engine()->process(nullptr,output.data(),128);
    const auto empty = app.add_audio_track("Remove while stopped");
    CHECK(app.engine()->state().sample == 400 && app.engine()->state().playback == PlaybackState::stopped);
    app.remove_track(empty);
    CHECK(app.engine()->state().sample == 400);
    CHECK(app.undo() && app.engine()->state().sample == 400);
    CHECK(app.redo() && app.engine()->state().sample == 400);
    // Pause is an idle transport at a useful edit position, not a playing session.
    app.play(); app.engine()->process(nullptr,output.data(),128); app.pause();
    app.engine()->process(nullptr,output.data(),128);
    const auto paused = app.engine()->state(); CHECK(paused.playback == PlaybackState::paused && paused.sample == 528);
    auto track = app.services().projects->state().project->tracks.front().id;
    app.remove_track(track); CHECK(app.services().projects->state().project->clips.empty());
    CHECK(app.audio_running() && app.engine()->state().sample == paused.sample && app.engine()->state().playback == PlaybackState::paused);
    CHECK(app.undo() && app.services().projects->state().project->clips.size() == 1);
    CHECK(app.engine()->state().sample == paused.sample && app.engine()->state().playback == PlaybackState::paused);
    app.import_wavs({file}); CHECK(app.engine()->state().sample == paused.sample && app.engine()->state().playback == PlaybackState::paused);
    app.engine()->process(nullptr,output.data(),128);
    CHECK(output[0] == 0 && app.engine()->state().sample == paused.sample); // no accidental restart
    app.play(); app.engine()->process(nullptr,output.data(),128);
    CHECK(output[0] == 0.1220703125f && app.engine()->state().sample == paused.sample+128);
    rejects([&] { app.remove_track(track); }); // actual playback remains protected
    app.disconnect();
    // Invalid quiescent state is rejected atomically; prepare never restores Play.
    audio::AudioEngine engine;
    engine.prepare({}, {}, {PlaybackState::paused,123,LoopRange{100,400}});
    CHECK(engine.state().sample == 123 && engine.state().loop == std::optional<LoopRange>{{100,400}});
    rejects([&] { engine.prepare({}, {}, {PlaybackState::playing,100,{}}); });
    rejects([&] { engine.prepare({}, {}, {PlaybackState::stopped,-1,{}}); });
    rejects([&] { engine.prepare({}, {}, {PlaybackState::stopped,0,LoopRange{400,100}}); });
    CHECK(engine.state().sample == 123 && engine.state().playback == PlaybackState::paused);
}
void clip_capacity() {
    Directory dir;
    Application app;
    app.new_project(44100);
    const auto file = dir.path / "Capacity.wav";
    wav(file);
    app.import_wavs({file});
    const auto projectFile = dir.path / "Capacity.mrsproject";
    CHECK(app.export_wav(dir.path / "Reference.wav", 0, 896).completed);
    app.save_project(projectFile);
    auto document = app.snapshot();
    const auto original = document.project.clips.front();
    document.project.clips.clear();
    for (Sample i = 0; i < 128; ++i) {
        auto clip = original;
        clip.id = new_id();
        clip.start = i * 7;
        clip.source_offset = clip.start;
        clip.length = 7;
        document.project.clips.push_back(clip);
    }
    persistence::save_project(projectFile, document);
    app.open_project(projectFile);
    app.split_clip(document.project.clips.back().id, 892);
    CHECK(app.snapshot().project.clips.size() == 129);
    CHECK(app.undo() && app.snapshot().project.clips.size() == 128);
    CHECK(app.redo() && app.snapshot().project.clips.size() == 129);
    app.save_project(projectFile);
    const auto arrangement = app.snapshot().project;
    app.open_project(projectFile);
    CHECK(app.snapshot().project == arrangement);
    CHECK(app.export_wav(dir.path / "Split.wav", 0, 896).completed);
    CHECK(audio::load_wav(dir.path / "Split.wav").samples == audio::load_wav(dir.path / "Reference.wav").samples);
    app.connect(std::make_unique<ManualDevice>(), {0,44100,128,{0},{0,1}});
    app.play();
    std::array<float,256> pcm{};
    for (int block = 0; block < 7; ++block) {
        app.engine()->process(nullptr, pcm.data(), 128);
        for (auto sample : pcm) CHECK(sample > 0);
    }
    app.stop();
    app.engine()->process(nullptr, pcm.data(), 128);
    app.poll();
    app.seek(880);
    app.engine()->process(nullptr, pcm.data(), 128);
    app.services().transport->set_loop(LoopRange{880,896});
    app.play();
    app.engine()->process(nullptr, pcm.data(), 128);
    for (auto sample : pcm) CHECK(sample > 0);
    app.pause();
    app.engine()->process(nullptr, pcm.data(), 128);
    app.services().transport->set_loop({});
    app.engine()->process(nullptr, pcm.data(), 128);
    app.poll();
    const auto freeze = app.prepare_instrument_freeze(original.track);
    CHECK(freeze->render().completed);
    app.finish_instrument_freeze(freeze, true);
    CHECK(app.snapshot().project.freeze_for(original.track)->originals.size() == 129);
    app.unfreeze_instrument(original.track);
    CHECK(app.snapshot().project.clips == arrangement.clips);
    const auto instrument = app.add_instrument_track("Keys");
    const auto midi = app.create_midi_clip(instrument, 0, 4 * ppq);
    app.set_midi_notes(midi, {{new_id(),0,ppq,60,90,0},{new_id(),2*ppq,ppq,67,80,0}});
    const auto expectedNotes = audio::compile_midi_clips(app.snapshot().project, std::array{instrument});
    CHECK(expectedNotes.front().size() == 2);
    app.split_clip(midi, Timeline(arrangement.time,44100).to_samples(2*ppq));
    CHECK(audio::compile_midi_clips(app.snapshot().project, std::array{instrument}) == expectedNotes);
    const auto inputTrack = app.add_audio_track("Take");
    app.arm_track(inputTrack);
    const auto take = dir.path / "Take.wav";
    app.start_recording(take);
    std::array<float,128> input{};
    input.fill(.25f);
    app.engine()->process(input.data(), pcm.data(), 128);
    CHECK(app.stop_recording());
    const auto recorded = audio::load_wav(take);
    CHECK(recorded.frames() == 128 && recorded.samples.front() == .25f);
    app.save_project(projectFile);
    const auto saved = app.snapshot().project;
    CHECK(saved.clips.size() == 132);
    app.open_project(projectFile);
    CHECK(app.snapshot().project == saved);
    CHECK(audio::compile_midi_clips(saved, std::array{instrument}) == expectedNotes);
}
void backlog150(){
    Directory dir;auto file=dir.path/"Group.wav";wav(file);Application app;app.new_project(44100);app.import_wavs({file});const auto audio=app.services().projects->state().project->clips.front().id;
    const auto track=app.add_instrument_track("Group MIDI");const auto midi=app.create_midi_clip(track,0,4*ppq);app.set_midi_notes(midi,{{new_id(),0,4*ppq,60,90,0}});
    auto state=[&]{return *app.services().projects->state().project;};auto before=state();
    app.set_clip_colors({audio,midi},0xF15E62);auto colored=state();CHECK(colored.clips[0].color==0xF15E62u&&colored.clips[1].color==0xF15E62u);CHECK(deserialize(serialize(colored))==colored);CHECK(app.history_preserves_plugins(false));CHECK(app.undo()&&state()==before);CHECK(app.redo()&&state()==colored);rejects([&]{app.set_clip_colors({audio},0x1000000);});CHECK(state()==colored);
    auto legacy=serialize(colored);for(auto at=legacy.find("STRETCH_MODE ");at!=std::string::npos;at=legacy.find("STRETCH_MODE "))legacy.erase(at,legacy.find('\n',at)-at+1);for(auto at=legacy.find("TRACKCOLOR ");at!=std::string::npos;at=legacy.find("TRACKCOLOR "))legacy.erase(at,legacy.find('\n',at)-at+1);for(auto at=legacy.find("AUDIOFADE ");at!=std::string::npos;at=legacy.find("AUDIOFADE "))legacy.erase(at,legacy.find('\n',at)-at+1);for(auto at=legacy.find("CLIPCOLOR ");at!=std::string::npos;at=legacy.find("CLIPCOLOR "))legacy.erase(at,legacy.find('\n',at)-at+1);legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 22").size(),"MRS_CORE_SNAPSHOT 21");const auto old=deserialize(legacy);CHECK(!old.clips[0].color&&!old.clips[1].color);
    app.trim_clips(colored.clips,-100,false);auto resized=state();CHECK(resized.clips[0].length==colored.clips[0].length-100&&resized.clips[1].midi->length<colored.clips[1].midi->length);CHECK(app.undo()&&state()==colored);CHECK(app.redo()&&state()==resized);
    rejects([&]{app.trim_clips(colored.clips,-20,false);});CHECK(state()==resized);rejects([&]{app.trim_clips(resized.clips,-100000000,false);});CHECK(state()==resized);
    const auto rights=app.split_clips({audio,midi},300);auto split=state();CHECK(rights.size()==2&&split.clips.size()==4);CHECK(split.clips[2].color==0xF15E62u&&split.clips[3].color==0xF15E62u);CHECK(app.undo()&&state()==resized);CHECK(app.redo()&&state()==split);rejects([&]{app.split_clips({audio},0);});CHECK(state()==split);
    app.save_project(dir.path/"Group.mrsproject");const auto saved=app.snapshot().project;app.open_project(dir.path/"Group.mrsproject");CHECK(state()==saved);
    const auto section=app.add_section("Verse",0,4*ppq,0x845CFF);const auto chord=app.add_chord("Em",0,4*ppq);auto lanes=state();app.split_sections({lanes.sections.front()},2*ppq);auto sectionSplit=state();CHECK(sectionSplit.sections.size()==2&&sectionSplit.sections[0].id==section&&sectionSplit.sections[0].end==2*ppq&&sectionSplit.sections[1].start==2*ppq&&sectionSplit.sections[1].color==0x845CFFu);CHECK(app.undo()&&state()==lanes);CHECK(app.redo()&&state()==sectionSplit);
    app.split_chords({lanes.chords.front()},ppq);auto chordSplit=state();CHECK(chordSplit.chords.size()==2&&chordSplit.chords[0].id==chord&&chordSplit.chords[1].symbol=="Em");CHECK(app.undo()&&state()==sectionSplit);CHECK(app.redo()&&state()==chordSplit);rejects([&]{app.split_chords({lanes.chords.front()},0);});CHECK(state()==chordSplit);
}
void pitch_session_lifecycle(){
    Directory dir;const auto file=dir.path/"Pitch.wav";wav_tone(file,1,48000,2000);
    Application app;app.import_wav(file);
    const auto session=app.pitch_session();CHECK(session&&session==app.pitch_session());
    const auto cache=session->cache();
    const auto original=app.services().projects->state().project->clips.front();
    const std::string recipe(64,'b');
    const auto source=app.pitch_source_file(original.id);
    const auto key=make_pitch_analysis_key(source,recipe);
    CHECK(key.sample_rate==48000&&key.source_frames==2000);
    const auto twin=dir.path/"Twin.wav";std::filesystem::copy_file(file,twin);
    CHECK(make_pitch_analysis_key(twin,recipe)==key);
    CHECK(make_pitch_analysis_key(source,std::string(64,'c'))!=key);
    pitch::Analysis analysis{key,{{10,50,60.0},{1500,1900,64.0}},{{10,261.6f,.95f}}};
    const auto shared=cache->publish(analysis);
    PitchInstance instance{key,{{10,50,60.0,1.0},{1500,1900,64.0,-0.5}},false};
    app.services().projects->execute(pitch::SetInstance{original,instance});
    CHECK(session->find(original.id)&&session->find(original.id)->pitch==instance);
    CHECK(find_current_pitch_analysis(session,instance,source)==shared);

    const auto destination=app.add_audio_track("Pitch destination");
    CHECK(session==app.pitch_session());
    CHECK(session->instances(original.track).size()==1&&session->instances(original.track).front().editable);
    CHECK(session->instances(destination).size()==1&&!session->instances(destination).front().editable);
    const auto duplicate=app.duplicate_clip(original.id);
    CHECK(session->find(duplicate)->pitch==instance);
    CHECK(make_pitch_analysis_key(app.pitch_source_file(duplicate),recipe)==key);
    app.move_clip(duplicate,destination,2500);
    CHECK(session->find(duplicate)->track==destination&&session->cache()==cache);
    const auto copied=app.copy_clips({original.id,duplicate},5000);
    CHECK(copied.size()==2);
    for(const auto& id:copied){
        const auto clip=session->find(id);
        CHECK(clip&&clip->pitch->analysis==key);
        CHECK(find_current_pitch_analysis(session,*clip->pitch,app.pitch_source_file(id))==shared);
    }

    app.trim_clip(original.id,100,1900);
    const auto trimmed=session->find(original.id);
    CHECK(trimmed->source_offset==100&&trimmed->length==1800);
    CHECK(trimmed->pitch->edits==instance.edits); // hidden source-range edits survive Trim
    const auto right=app.split_clip(original.id,1000);
    const auto left_pitch=session->find(original.id)->pitch;
    const auto right_pitch=session->find(right)->pitch;
    CHECK(left_pitch==right_pitch&&left_pitch->analysis==key);
    CHECK(find_current_pitch_analysis(session,*left_pitch,source)==shared);
    CHECK(find_current_pitch_analysis(session,*right_pitch,source)==shared);
    auto independent=*right_pitch;independent.edits[1].semitones=3;
    app.services().projects->execute(pitch::SetInstance{*session->find(right),independent});
    CHECK(session->find(original.id)->pitch==left_pitch&&session->find(right)->pitch==independent);
    CHECK(find_current_pitch_analysis(session,*session->find(right)->pitch,source)==shared);

    app.remove_clip(duplicate);CHECK(!session->find(duplicate));
    CHECK(app.undo()&&session->find(duplicate));
    CHECK(app.redo()&&!session->find(duplicate));
    CHECK(app.undo()&&session->find(duplicate));
    const auto projectFile=dir.path/"Pitch.mrsproject";
    app.save_project(projectFile);const auto saved=app.snapshot().project;
    const auto old_session=session;
    const auto old_token=old_session->stop_token();
    app.open_project(projectFile);
    const auto reopened=app.pitch_session();
    CHECK(reopened&&reopened!=old_session&&old_session->closed()&&cache->closed()&&old_token.stop_requested());
    CHECK(*app.services().projects->state().project==saved);
    CHECK(reopened->find(original.id)->pitch==left_pitch);
    CHECK(reopened->find(right)->pitch==independent);
    CHECK(reopened->find(copied[0])->pitch->analysis==key&&reopened->find(copied[1])->pitch->analysis==key);
    // The persisted analysis must be hydrated into a new project-owned cache,
    // with independent edits sharing the same immutable analysis after Open.
    const auto reopened_analysis=reopened->cache()->find(key);
    CHECK(reopened_analysis&&*reopened_analysis==analysis&&reopened_analysis!=shared);
    CHECK(reopened->cache()!=cache);
    const auto reopened_source=app.pitch_source_file(original.id);
    CHECK(find_current_pitch_analysis(reopened,*left_pitch,reopened_source)==reopened_analysis);
    CHECK(find_current_pitch_analysis(reopened,independent,reopened_source)==reopened_analysis);
    for(const auto& id:copied)
        CHECK(find_current_pitch_analysis(reopened,*reopened->find(id)->pitch,app.pitch_source_file(id))==reopened_analysis);
    // Legacy archives without PANA must still open and keep note edits; the
    // analysis is then populated on demand, not borrowed from another session.
    auto legacy=app.snapshot();
    std::erase_if(legacy.extensions,[](const auto& extension){return extension.tag=="PANA";});
    const auto legacyFile=dir.path/"LegacyPitch.mrsproject";
    persistence::save_project(legacyFile,legacy);
    Application legacyApp;legacyApp.open_project(legacyFile);
    CHECK(legacyApp.pitch_session()->find(right)->pitch==independent);
    CHECK(!legacyApp.pitch_session()->cache()->find(key));
    wav(reopened_source,1,48000); // same path and WAV geometry, replaced content
    CHECK(!pitch_analysis_source_matches(reopened_source,key));
    CHECK(!find_current_pitch_analysis(reopened,*left_pitch,reopened_source));
    CHECK(reopened->cache()->find(key)==reopened_analysis); // raw cache entry cannot bypass the source guard
    std::stop_source cancelled;cancelled.request_stop();
    rejects([&]{(void)make_pitch_analysis_key(reopened_source,recipe,cancelled.get_token());});
    app.new_project();
    CHECK(reopened->closed()&&reopened->cache()->closed());
}
void musical_group_duplicate(){
    Application app;app.new_project(48000);
    const auto t=app.add_instrument_track("Duplicate");
    TimeMap map;map.tempos={{0,120.},{4*ppq,90.}};map.meters={{1,4,4}};
    app.set_musical_data(map,{},{},{});
    const auto a=app.create_midi_clip(t,37,ppq);
    const auto b=app.create_midi_clip(t,2*ppq+37,ppq/2);
    app.set_midi_notes(a,{{new_id(),12,ppq/4,65,73,4}});
    const auto before=app.snapshot().project;
    const auto ids=app.duplicate_clips_at_ticks({a,b},4*ppq);
    const auto after=app.snapshot().project;
    CHECK(ids.size()==2&&after.clips.size()==before.clips.size()+2);
    const auto first=std::ranges::find(after.clips,ids[0],&Clip::id);
    const auto second=std::ranges::find(after.clips,ids[1],&Clip::id);
    CHECK(first->midi->start==4*ppq+37&&second->midi->start==6*ppq+37);
    auto note=before.clips.front().midi->notes.front();
    CHECK(first->midi->notes.front().id!=note.id);
    note.id=first->midi->notes.front().id;
    CHECK(first->midi->notes.front()==note);
    CHECK(app.undo()&&app.snapshot().project==before);
    CHECK(app.redo()&&app.snapshot().project==after);
    rejects([&]{app.duplicate_clips_at_ticks({a,b},4*ppq);});
    CHECK(app.snapshot().project==after);
}
void clip_edits() {
    musical_group_duplicate();
    pitch_session_lifecycle();
    {Directory fadeDir;const auto sourceFile=fadeDir.path/"Fades.wav";wav(sourceFile);Application faded;faded.new_project(44100);faded.import_wavs({sourceFile});const auto first=faded.services().projects->state().project->clips.front();const auto second=faded.duplicate_clip(first.id);
        faded.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});const auto generation=faded.insert_generation();
        std::array<float,256> baselineFade{},scratchFade{},renderedFade{};faded.play();faded.engine()->process(nullptr,baselineFade.data(),128);faded.stop();faded.engine()->process(nullptr,scratchFade.data(),128);
        faded.set_clip_fades(first,32,64);CHECK(faded.services().projects->state().project->clips.front().fade_out==64&&faded.insert_generation()==generation);faded.play();faded.engine()->process(nullptr,renderedFade.data(),128);CHECK(baselineFade[0]!=0&&renderedFade[0]==0&&std::abs(renderedFade[62]-baselineFade[62])<1e-6f);
        CHECK(std::abs(renderedFade[30]-baselineFade[30]*std::sin(15.f/31.f*1.570796327f))<1e-6f);faded.stop();faded.engine()->process(nullptr,renderedFade.data(),128);CHECK(faded.history_preserves_plugins(false)&&faded.undo());CHECK(faded.redo());
        rejects([&]{faded.set_clip_fades(first,2,3);});const auto current=faded.services().projects->state().project->clips.front();const auto revision=faded.services().projects->state().revision;faded.set_clip_fades(current,32,64);CHECK(faded.services().projects->state().revision==revision);
        CHECK(current.fade_curves==(FadeCurves{100,100}));
        faded.set_clip_fades(current,32,64,FadeCurves{-100,40});
        const auto curved=faded.services().projects->state().project->clips.front();
        CHECK(curved.fade_curves==(FadeCurves{-100,40})&&faded.insert_generation()==generation);
        CHECK(faded.history_preserves_plugins(false)&&faded.undo()&&faded.services().projects->state().project->clips.front()==current);
        CHECK(faded.redo()&&faded.services().projects->state().project->clips.front()==curved);
        faded.rename_clips({second,first.id},"Verse");CHECK(faded.services().projects->state().project->clips.front().name=="Verse 01"&&faded.services().projects->state().project->clips.back().name=="Verse 02");CHECK(faded.history_preserves_plugins(false)&&faded.undo()&&faded.insert_generation()==generation);CHECK(faded.redo());
        faded.save_project(fadeDir.path/"Fades.mrsproject");const auto saved=faded.snapshot().project;faded.open_project(fadeDir.path/"Fades.mrsproject");CHECK(*faded.services().projects->state().project==saved);const auto raw=audio::load_wav(sourceFile);CHECK(raw.frames()==first.length);
    }

    backlog150();
    Directory dir; auto file = dir.path / "source.wav"; wav(file);
    Application app; app.new_project(44100); app.import_wavs({file});
    const auto projects = app.services().projects;
    const auto original = projects->state().project->clips.front();
    const auto destination = app.add_audio_track("Destination");
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    app.seek(700); std::array<float,256> output{}; app.engine()->process(nullptr,output.data(),128);
    app.move_clip(original.id,destination,200);
    auto clip = projects->state().project->clips.front();
    CHECK(clip.start == 200 && clip.track == destination && clip.source == original.source && clip.source_offset == 0);
    CHECK(app.engine()->state().sample == 700);
    const Timeline copyTime(projects->state().project->time,44100);
    const auto copied=app.duplicate_clip(original.id);
    const auto copiedAudio=projects->state().project->clips.back();
    CHECK(copiedAudio.id==copied&&copiedAudio.track==destination&&copiedAudio.start==copyTime.to_samples(4*ppq)+200);
    CHECK(copiedAudio.source==original.source&&copiedAudio.length==original.length);
    app.seek(copiedAudio.start);app.play();app.engine()->process(nullptr,output.data(),128);
    CHECK(output[0]==0.06103515625f);app.pause();app.engine()->process(nullptr,output.data(),128);
    CHECK(app.undo()&&projects->state().project->clips.size()==1);CHECK(app.redo()&&projects->state().project->clips.back()==copiedAudio);CHECK(app.undo());
    const auto midiTrack=app.add_instrument_track("Copy keys");const auto midi=app.create_midi_clip(midiTrack,ppq/3,ppq);
    app.set_midi_notes(midi,{{new_id(),0,ppq/2,67,90,3}});
    const auto copyBefore=*projects->state().project;
    const auto group=app.copy_clips({original.id,midi},copyTime.to_samples(4*ppq));
    const auto copyAfter=*projects->state().project;CHECK(group.size()==2&&copyAfter.clips.size()==4);
    CHECK(copyAfter.clips[2].start==200+copyTime.to_samples(4*ppq));
    CHECK(copyAfter.clips[3].midi->start==4*ppq+ppq/3&&copyAfter.clips[3].midi->notes.front().id!=copyBefore.clips[1].midi->notes.front().id);
    CHECK(deserialize(serialize(copyAfter))==copyAfter);CHECK(app.undo()&&*projects->state().project==copyBefore);CHECK(app.redo()&&*projects->state().project==copyAfter);CHECK(app.undo());
    rejects([&]{app.copy_clips({original.id,midi},-1000);});rejects([&]{app.copy_clips({original.id,midi},100,1);});rejects([&]{app.copy_clips({original.id,original.id},100);});CHECK(*projects->state().project==copyBefore);
    CHECK(app.undo());CHECK(app.undo());CHECK(app.undo()); // notes, MIDI clip, track
    app.trim_clip(original.id,300,1000);
    clip = projects->state().project->clips.front();
    CHECK(clip.start == 300 && clip.length == 700 && clip.source_offset == 100);
    auto right = app.split_clip(original.id,600);
    const auto split = projects->state().project;
    CHECK(split->clips.size() == 2 && split->clips[0].length == 300);
    CHECK(split->clips[1].id == right && split->clips[1].start == 600 && split->clips[1].length == 400 && split->clips[1].source_offset == 400);
    CHECK(split->clips[1].source == original.source && split->clips[1].track == destination);
    // Boundary playback: no gap/double amplitude at a split, silence outside trim.
    app.seek(599); app.play(); app.engine()->process(nullptr,output.data(),128);
    for (auto value : output) CHECK(value == 0.06103515625f);
    app.pause(); app.engine()->process(nullptr,output.data(),128);
    const auto position = app.engine()->state().sample;
    app.remove_clip(right); CHECK(projects->state().project->clips.size() == 1);
    CHECK(app.engine()->state().playback == PlaybackState::paused && app.engine()->state().sample == position);
    CHECK(app.undo() && projects->state().project->clips.size() == 2);
    CHECK(app.undo() && projects->state().project->clips.size() == 1 && projects->state().project->clips.front().length == 700);
    CHECK(app.redo() && projects->state().project->clips.back().id == right);
    auto before = *projects->state().project;
    for (auto sample : {Sample{300},Sample{600},Sample{-1}}) rejects([&] { app.split_clip(original.id,sample); });
    rejects([&] { app.trim_clip(original.id,0,1000); });
    rejects([&] { app.trim_clip(original.id,300,5000); });
    rejects([&] { app.move_clip(original.id,{"missing"},0); });
    CHECK(*projects->state().project == before);
    app.trim_clip(right,600,1200); // recover hidden source at right end
    CHECK(projects->state().project->clips.back().length == 600 && projects->state().project->clips.back().source_offset == 400);
    app.seek(1199); app.play(); app.engine()->process(nullptr,output.data(),128);
    CHECK(output[0] == 0.06103515625f && output[2] == 0);
    app.pause(); app.engine()->process(nullptr,output.data(),128);
    app.save_project(dir.path / "clips.mrsproject"); auto saved = app.snapshot();
    app.open_project(dir.path / "clips.mrsproject"); CHECK(app.snapshot().project == saved.project);
    CHECK(audio::load_wav(file).frames() == 1000);
    Project p = saved.project; p.time = TimeMap{}; // explicit 120 BPM, not demo's 72 BPM
    CHECK(snap_to_grid(p,5513) == 5513);
    CHECK(snap_to_grid(p,5000) == 5513);
    p.time.tempos = {{0,60},{ppq,120}};
    CHECK(snap_to_grid(p,10000) == 11025);
    CHECK(snap_to_grid(p,49000) == 49613);
}
void waveform() {
    audio::AudioData data{48000,2,std::vector<float>(2050,0)};
    data.samples[600] = 0.75f; data.samples[601] = -0.9f;
    data.samples[2048] = -0.4f; data.samples[2049] = 0.3f;
    audio::Waveform peaks(data);
    CHECK(peaks.channels() == 2 && peaks.frames() == 1025);
    auto l = peaks.range(0,1025,0), r = peaks.range(0,1025,1);
    CHECK(l.maximum == 0.75f && l.minimum == -0.4f);
    CHECK(r.minimum == -0.9f && r.maximum == 0.3f);
    CHECK(peaks.range(1024,1025,0).minimum == -0.4f);
    CHECK(peaks.range(0,0,0).maximum == 0);
    CHECK(peaks.range(-10,99999,1).minimum == -0.9f);
    rejects([&] { (void)peaks.range(0,1,2); });
    rejects([&] { (void)peaks.display(0,1,2); });
    CHECK(peaks.display(0,0,0).maximum==0);
    CHECK(peaks.display(9999,10000,0).maximum==0);
    audio::AudioData ramp{48000,1,std::vector<float>(32)};
    std::fill(ramp.samples.begin()+16,ramp.samples.end(),1.f);
    audio::Waveform smooth(ramp);
    float previous=-1;bool fractional=false;
    for(int x=0;x<64;++x){const auto p=smooth.display(x*.5,x*.5+.5,0);CHECK(p.minimum>=0&&p.maximum<=1&&p.minimum==p.maximum&&p.maximum>=previous);previous=p.maximum;fractional|=p.maximum>0&&p.maximum<1;}
    CHECK(fractional);CHECK(smooth.display(0,32,0).maximum==1&&smooth.display(0,32,0).minimum==0);
    CHECK(smooth.range(16,17,0).maximum==1); // smoothing never changes conservative extrema
}
void streaming(NativeInsert master={}) {
    Directory dir; const auto file = dir.path / "long.wav";
    constexpr std::uint32_t frames = 40'000'003;
    {
        std::ofstream out(file,std::ios::binary);
        const auto u16 = [&](std::uint16_t n) { for (int i=0; i<2; ++i) out.put(static_cast<char>((n>>(8*i))&255)); };
        const auto u32 = [&](std::uint32_t n) { for (int i=0; i<4; ++i) out.put(static_cast<char>((n>>(8*i))&255)); };
        out.write("RIFF",4); u32(36+frames*4); out.write("WAVEfmt ",8); u32(16);
        u16(1); u16(2); u32(44100); u32(176400); u16(4); u16(16);
        out.write("data",4); u32(frames*4);
        out.seekp(static_cast<std::streamoff>(44)+frames*4-1); out.put(0);
    }
    const auto source = audio::open_wav(file);
    CHECK(source.file && source.samples.empty() && source.frames() == frames);
    rejects([&] { (void)audio::load_wav(file); }); // exceeds old decoded preload cap
    Application app; app.new_project(44100);
    const auto revision = app.services().projects->state().revision;
    rejects([&] { app.import_wavs(std::vector<std::filesystem::path>(129,file)); });
    CHECK(app.services().projects->state().revision == revision && app.services().projects->state().project->clips.empty());
    app.import_wavs({file});
    const auto p = app.services().projects->state().project;
    CHECK(p->clips.size() == 1 && p->clips.front().length == frames);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    app.seek(frames-1000);
    std::array<float,256> out{};
    app.engine()->process(nullptr,out.data(),128);
    app.play(); app.engine()->process(nullptr,out.data(),128);
    app.pause(); app.engine()->process(nullptr,out.data(),128);
    const auto position = app.engine()->state().sample;
    CHECK(position == frames-872);
    const auto clip = p->clips.front().id;
    app.trim_clip(clip,100,frames-100);
    CHECK(app.engine()->state().sample == position && app.engine()->state().playback == PlaybackState::paused);
    CHECK(app.undo() && app.source_frames(clip) == frames);
    const auto saved = dir.path / "long.mrsproject"; app.save_project(saved); app.open_project(saved);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    CHECK(app.services().projects->state().project->clips.front().length == frames);
    CHECK(app.engine()->metrics().disk_underruns == 0);
    // #134: Bypass must support the same reader budget as every Studio edit,
    // including a large reopened arrangement.
    auto large=app.snapshot();
    const auto sourceClip=large.project.clips.front();
    for(const Sample clipCount:{33,92}){
        large.project.clips.clear();
        for(Sample i=0;i<clipCount;++i){
            auto part=sourceClip;
            part.id=new_id();part.start=i*4096;part.source_offset=i*4096;part.length=4096;
            large.project.clips.push_back(part);
        }
        NativeInsert slot;slot.id=new_id();slot.gain=.5f;
        const auto track=large.project.tracks.front().id;
        large.project.tracks.front().inserts={slot};
        master.id=new_id();
        large.project.master_inserts={master};
        persistence::save_project(saved,large);
        app.open_project(saved);
        app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
        app.play();app.engine()->process(nullptr,out.data(),128);
        app.stop();app.engine()->process(nullptr,out.data(),128);
        CHECK(app.engine()->state().playback==PlaybackState::stopped);
        const auto generation=app.insert_generation();
        const auto latency=app.plugin_latency({},master.id);
        const auto initialMaster=app.engine()->compensation().master;
        const auto initialOutput=app.engine()->compensation().output;
        CHECK(initialMaster>=latency&&initialOutput>=initialMaster);
        if(master.kind==InsertKind::vst3)CHECK(!app.plugin_parameters({},master.id).empty());
        for(const auto& target:{std::optional<Id>{track},std::optional<Id>{}}){
            const auto current=[&]{
                const auto project=app.services().projects->state().project;
                return target?project->tracks.front().inserts.front():project->master_inserts.front();
            };
            auto fx=current();
            for(bool ctrl:{false,true,true,true,false,false}){
                fx.toggle_bypass(ctrl);
                app.set_inserts(target,{fx});
                app.engine()->process(nullptr,out.data(),128);
                CHECK(current()==fx&&app.insert_generation()==generation);
                CHECK(!app.plugin_failed());
                const auto removed=!target&&fx.full_bypass?latency:0u;
                CHECK(app.plugin_latency({},master.id)==latency-removed);
                CHECK(app.engine()->compensation().master==initialMaster-removed);
                CHECK(app.engine()->compensation().output==initialOutput-removed);
                CHECK(app.engine()->state().playback==PlaybackState::stopped);
            }
            CHECK(!current().bypass);
            CHECK(app.undo()&&current().full_bypass);
            CHECK(app.engine()->compensation().output==initialOutput-(target?0u:latency));
            CHECK(app.redo()&&!current().bypass);
            CHECK(app.engine()->compensation().output==initialOutput);
            CHECK(app.services().projects->state().project->clips==large.project.clips);
        }
        std::cout<<"PASS stopped bypass: "<<clipCount<<" clips, track and master, latency="<<latency<<" samples\n";
    }
    app.new_project(); // cancels the long waveform scan before clearing retained media
    CHECK(app.services().projects->state().project->clips.empty());
}


// A manually clocked backend still exercises the same AheadRenderer lifecycle
// as ASIO, including the direct/mixed transition around each recording.
class FreezeRecordingDevice final : public audio::IAudioDevice {
    std::shared_ptr<audio::AudioEngine> engine_;
    std::unique_ptr<audio::AheadRenderer> renderer_;
    audio::DevicePhase phase_{audio::DevicePhase::closed};
public:
    std::vector<audio::DeviceInfo> enumerate() override {
        return {{0,"Freeze recording test",{"Mic"},{"L","R"},32,2048,256,-1}};
    }
    void control_panel(int) override {}
    void open(const audio::DeviceConfig& c,std::shared_ptr<audio::AudioEngine> e) override {
        engine_=std::move(e);
        renderer_=std::make_unique<audio::AheadRenderer>(engine_,c.buffer_frames,c.process_buffer_frames);
        phase_=audio::DevicePhase::open;
    }
    void start() override {renderer_->start();phase_=audio::DevicePhase::running;}
    void stop() override {if(renderer_)renderer_->stop();if(engine_)engine_->quiesce();phase_=audio::DevicePhase::stopped;}
    void close() noexcept override {if(renderer_)renderer_->stop();renderer_.reset();engine_.reset();phase_=audio::DevicePhase::closed;}
    audio::DeviceStatus status() override {return {phase_,48000,0,0,0,{}};}
    void process(const float* in,float* out,std::uint32_t frames) {
        CHECK(phase_==audio::DevicePhase::running);renderer_->process(in,out,frames);
    }
};
void frozen_recording() {
    Directory dir;
    constexpr Sample frames=1100000; // >8 MiB decoded stereo: file-backed voices
    const auto source=dir.path/"Frozen.wav";
    CHECK(audio::export_native_float_wav(source,48000,frames,[&](const auto& sink){
        std::array<float,16384> pcm;pcm.fill(.0625f);
        for(Sample offset=0;offset<frames;){
            const auto n=std::min<Sample>(8192,frames-offset);
            sink.write_stereo(std::span<const float>(pcm).first(static_cast<std::size_t>(n)*2));
            offset+=n;
        }
        return audio::OfflineRenderResult{true,frames,.0625f};
    }).completed);
    CHECK(audio::open_wav(source).file);
    Project project;project.id=new_id();project.time=demo_project().time;
    auto document=persistence::demo_document();
    document.mixer.clear();document.actions.clear();document.live_notes.clear();
    for(int n=0;n<4;++n) {
        const auto path=dir.path/("Frozen-"+std::to_string(n)+".wav");
        std::filesystem::copy_file(source,path);
        const auto name=path.u8string();
        Track track{new_id(),"Frozen keys "+std::to_string(n),TrackKind::instrument,{}};
        NativeInsert synth;synth.id=new_id();synth.kind=InsertKind::vst3;
        synth.plugin_path="C:/missing/VSTi.vst3";synth.class_id=std::string(32,'A');
        Clip frozen{new_id(),track.id,"Freeze",0,frames,0,std::string(name.begin(),name.end())};
        Clip original;original.id=new_id();original.track=track.id;original.name="MIDI";
        original.midi=MidiClip{0,480,0,{MidiNote{new_id(),0,240,60,100,0}},{}};
        project.tracks.push_back(track);project.clips.push_back(frozen);
        project.instrument_freezes.push_back(InstrumentFreeze{track.id,frozen.id,0,frames,FreezeMode::instrument_only,{synth},{original}});
        document.mixer.push_back({track.id,1,0,false,false});
    }
    const Id mic=new_id();project.tracks.push_back(Track{mic,"Vocal",TrackKind::audio,{}});
    document.mixer.push_back({mic,1,0,false,false});document.project=project;document.validate();
    const auto file=dir.path/"Frozen.mrsproject";persistence::save_project(file,document);
    for(const auto process_buffer:{0U,1024U}) {
        Application app;app.open_project(file);app.arm_track(mic);
        auto device=std::make_unique<FreezeRecordingDevice>();auto* driver=device.get();
        app.connect(std::move(device),{0,48000,256,{0},{0,1},2,process_buffer});
        std::array<float,256> in;in.fill(.125f);std::array<float,512> out{};
        for(int take=0;take<10;++take) {
            app.set_track_monitoring(mic,take%2==0);
            app.seek(0);driver->process(in.data(),out.data(),256);app.poll();
            const auto target=dir.path/("Take-"+std::to_string(process_buffer)+"-"+std::to_string(take)+".wav");
            app.start_recording(target);
            CHECK(app.engine()->metrics().mixed_anticipation==(process_buffer!=0));
            if(process_buffer)CHECK(app.engine()->state().playback==PlaybackState::playing);
            CHECK(app.recording_status().frames==0);
            app.poll();CHECK(app.recording());
            for(int block=0;block<16;++block) {
                driver->process(in.data(),out.data(),256);app.poll();
                CHECK(app.recording());
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            CHECK(app.stop_recording()&&app.recording_error().empty());
            const auto raw=audio::load_wav(target);CHECK(raw.channels==1&&raw.frames()==4096);
            for(const auto value:raw.samples)CHECK(value==.125f);
            CHECK(app.services().projects->state().project->instrument_freezes.size()==4);
            CHECK(app.services().projects->state().project->clips.size()==static_cast<std::size_t>(5+take));
        }
        app.disconnect();
    }
}
void studio_disk_reader_capacity() {
    // One long, truly file-backed source split into many non-overlapping clips.
    // Reopen the project first: a valid running graph must also allow Send edits.
    Directory dir;
    const auto source=dir.path/"Streamed.wav";
    constexpr Sample frames=1100000;
    CHECK(audio::export_native_float_wav(source,44100,frames,[&](const auto& sink){
        std::array<float,16384> pcm;pcm.fill(.125f);
        for(Sample offset=0;offset<frames;){
            const auto n=std::min<Sample>(8192,frames-offset);
            sink.write_stereo(std::span<const float>(pcm).first(static_cast<std::size_t>(n)*2));
            offset+=n;
        }
        return audio::OfflineRenderResult{true,frames,.125f};
    }).completed);
    CHECK(audio::open_wav(source).file);
    Application app;app.new_project(44100);app.import_wavs({source});
    const auto backing=app.snapshot().project.tracks.front().id;
    const auto bus=app.add_bus("Return"),mic=app.add_audio_track("Mic");
    const auto saved=dir.path/"Readers.mrsproject";
    app.save_project(saved);
    auto doc=app.snapshot();
    const auto original=doc.project.clips.front();
    doc.project.clips.clear();
    for(Sample i=0;i<33;++i){
        auto clip=original;clip.id=new_id();clip.start=i*512;clip.source_offset=i*512;clip.length=512;
        doc.project.clips.push_back(clip);
    }
    persistence::save_project(saved,doc);app.open_project(saved);
    app.arm_track(mic);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    const auto before=app.snapshot().project;
    app.set_track_sends(backing,{{bus,.5f,false}});
    const auto withSend=app.snapshot().project;
    CHECK(withSend.clips==before.clips&&withSend.tracks.front().sends.size()==1);
    CHECK(app.undo()&&app.snapshot().project==before);
    CHECK(app.redo()&&app.snapshot().project==withSend);
    app.set_track_sends(backing,{});
    CHECK(app.snapshot().project.tracks.front().sends.empty());
    CHECK(app.undo()&&app.snapshot().project==withSend);
    const auto createdReturn=app.add_return_send(backing,"Created FX return");
    CHECK(app.snapshot().project.tracks.back().id==createdReturn);
    CHECK(app.snapshot().project.clips==before.clips&&app.snapshot().project.tracks.front().sends.size()==2);
    CHECK(app.undo()&&app.snapshot().project==withSend);
    app.save_project(saved);app.open_project(saved);
    CHECK(app.snapshot().project==withSend);
    app.arm_track(mic);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    std::array<float,128> in;in.fill(.0625f);std::array<float,256> out{};
    app.play();app.engine()->process(nullptr,out.data(),128);
    CHECK(out.front()>0&&app.engine()->metrics().disk_underruns==0);
    app.stop();app.engine()->process(nullptr,out.data(),128);
    const auto target=dir.path/"Take.wav";
    app.start_recording(target);
    app.engine()->process(in.data(),out.data(),128);app.poll();
    CHECK(app.stop_recording()&&app.recording_error().empty());
    CHECK(audio::load_wav(target).frames()==128&&app.audio_running());
    CHECK(app.snapshot().project.clips.size()==34);
    app.disconnect();

    // The existing Live cap remains intact; an edit there is rejected without
    // publishing the command or moving the project revision.
    Application live;live.workspace(Workspace::live);live.open_project(saved);
    const auto liveBefore=live.snapshot().project;
    rejects([&]{live.set_track_sends(backing,{});});
    CHECK(live.snapshot().project==liveBefore);
    live.new_project();

    // Hard Studio cap still rejects the 129th reader before committing import.
    for(Sample i=33;i<128;++i){
        auto clip=original;clip.id=new_id();clip.start=i*512;clip.source_offset=i*512;clip.length=512;
        doc.project.clips.push_back(clip);
    }
    // A fresh archive: the earlier Save advanced its generation.
    const auto fullSaved=dir.path/"Readers-128.mrsproject";
    persistence::save_project(fullSaved,doc);app.open_project(fullSaved);
    app.set_track_sends(backing,{{bus,.5f,false}});
    const auto full=app.snapshot().project;
    CHECK(full.clips.size()==128);
    bool capacityRejected=false;
    try{app.import_wavs({source},backing,128*512);}
    catch(const std::invalid_argument& error){
        // Both the application preflight and the engine's prepared-voice
        // validation enforce the same hard limit. Either capacity-specific
        // rejection is valid; unrelated import errors must still fail.
        const std::string_view reason=error.what();
        capacityRejected=reason=="Edit exceeds Studio prepared disk reader capacity"||
            reason=="Disk playback exceeds 128 prepared readers";
        if(!capacityRejected)std::cerr<<"Unexpected 129th reader rejection: "<<reason<<'\n';
    }
    const auto afterLimit=app.snapshot().project;
    std::cerr<<"129th reader: rejected="<<capacityRejected<<", expected clips="<<full.clips.size()
        <<", actual clips="<<afterLimit.clips.size()<<", equal="<<(afterLimit==full)<<'\n';
    CHECK(capacityRejected);
    CHECK(afterLimit==full);
    std::cout<<"PASS Studio disk reader capacity: 33 reader Send/recording, 128/129 boundary, Live limit unchanged\n";
}
void recording() {
    studio_disk_reader_capacity();
    frozen_recording();
    { // First automatic save while playing also manages imported media.
        Directory imported;const auto source=imported.path/"External.wav";wav(source);
        Application a;a.new_project(44100);a.import_wavs({source});a.arm_track(a.services().projects->state().project->tracks.front().id);
        a.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
        std::array<float,128> in;in.fill(.125f);std::array<float,256> out{};
        a.play();a.engine()->process(in.data(),out.data(),128);const auto generation=a.insert_generation();
        a.start_project_recording(imported.path/"Projects");CHECK(a.recording()&&a.insert_generation()==generation);
        CHECK(persistence::load_project(a.path()).project.clips.front().source.starts_with("Media/"));
        a.engine()->process(in.data(),out.data(),128);CHECK(a.stop_recording()&&a.insert_generation()==generation);
        const auto recorded=*a.services().projects->state().project;
        CHECK(a.audio_running()&&recorded.clips.size()==2);
        CHECK(a.undo()&&a.services().projects->state().project->clips.size()==1);
        CHECK(a.redo()&&*a.services().projects->state().project==recorded);
        CHECK(a.insert_generation()==generation);a.disconnect();
    }
    { // Managed destinations: no chooser, never overwrite, raw input, portable references.
        Directory managed;Application a;a.new_project(44100);
        const auto one=a.add_audio_track("One"),two=a.add_audio_track("Two");
        a.set_track_armed(one,true);a.set_track_armed(two,true);
        rejects([&]{a.start_project_recording(managed.path/"Projects");});
        CHECK(a.path().empty()&&!std::filesystem::exists(managed.path/"Projects"));
        a.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
        std::array<float,128> in;in.fill(.25f);std::array<float,256> out{};
        a.play();a.engine()->process(in.data(),out.data(),128);const auto start=a.engine()->state().sample;
        a.start_project_recording(managed.path/"Projects");CHECK(a.recording()&&!a.path().empty());
        const auto file=a.path();CHECK(std::filesystem::exists(file));
        a.engine()->process(in.data(),out.data(),128);CHECK(a.stop_recording());
        CHECK(a.services().projects->state().project->clips.size()==2);
        const auto takes=a.last_takes();CHECK(takes.size()==2&&takes[0]!=takes[1]);
        for(const auto& take:takes){CHECK(take.parent_path()==file.parent_path()/"Media");const auto raw=audio::open_wav(take);CHECK(raw.frames()==128&&raw.samples.front()==.25f);}
        CHECK(a.services().projects->state().project->clips.front().start==start);
        CHECK(a.undo()&&a.services().projects->state().project->clips.empty());
        CHECK(std::filesystem::exists(takes[0])&&a.redo());
        a.start_project_recording(managed.path/"unused");a.engine()->process(in.data(),out.data(),128);CHECK(a.stop_recording());
        CHECK(a.path()==file&&a.last_takes()[0]!=takes[0]&&!std::filesystem::exists(managed.path/"unused"));
        CHECK(audio::open_wav(takes[0]).samples.front()==.25f);
        a.save_project(file);const auto saved=persistence::load_project(file);
        for(const auto& c:saved.project.clips)CHECK(c.source.starts_with("Media/")&&!std::filesystem::path(c.source).is_absolute());
        a.open_project(file);CHECK(a.services().projects->state().project->clips.size()==4);a.disconnect();
    }
    Directory dir; Application app; app.new_project(44100);
    const auto backing = dir.path/"Backing.wav"; wav(backing);
    app.import_wavs({backing});
    const auto armed = app.add_audio_track("Vocal");
    const auto project_file = dir.path/std::filesystem::path(std::u8string(u8"Запись.mrsproject"));
    app.save_project(project_file);
    rejects([&] { app.start_recording(dir.path/"No-arm.wav"); });
    app.arm_track(armed);
    rejects([&] { app.start_recording(dir.path/"Offline.wav"); });
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1,2,3}});
    std::array<float,128> input{}; input.fill(0.25f);
    std::array<float,512> output{};
    app.seek(500); app.engine()->process(input.data(),output.data(),128);
    CHECK(output[0] == 0.125f && output[1] == 0.125f && output[2] == 0 && output[3] == 0);
    const auto project = app.services().projects;
    const auto revision = project->state().revision;
    const auto take = dir.path/"Take.wav";
    app.start_recording(take); CHECK(app.recording());
    app.engine()->process(input.data(),output.data(),128);
    CHECK(output[0] == 0.18603515625f && output[1] == 0.18603515625f); // backing + monitor through gain
    app.monitoring(false); app.engine()->process(input.data(),output.data(),128);
    CHECK(output[0] == 0.06103515625f); // backing stays audible, input still captured
    rejects([&] { app.new_project(); }); rejects([&] { app.save_project(project_file); });
    rejects([&] { app.disconnect(); }); rejects([&] { app.seek(0); });
    rejects([&] { app.undo(); }); rejects([&] { app.arm_track({}); });
    rejects([&] { app.remove_track(armed); }); rejects([&] { app.rename_track(armed,"During rec"); });
    CHECK(project->state().revision == revision && app.recording());
    CHECK(app.stop_recording() && !app.recording() && app.audio_running());
    CHECK(project->state().revision == revision+1 && app.dirty());
    CHECK(project->state().project->tracks.size() == 2 && project->state().project->clips.size() == 2);
    const auto clip = project->state().project->clips.back();
    CHECK(clip.track == armed && clip.start == 500 && clip.length == 256 && clip.source_offset == 0);
    CHECK(app.engine()->state().sample == 756 && app.engine()->state().playback == PlaybackState::paused);
    const auto raw = audio::load_wav(take); CHECK(raw.channels == 1 && raw.frames() == 256);
    for (auto value : raw.samples) CHECK(value == 0.25f);
    CHECK(app.recording_status().frames == 256 && app.recording_error().empty());
    CHECK(app.undo() && project->state().project->clips.size() == 1 && std::filesystem::exists(take));
    CHECK(app.redo() && project->state().project->clips.back() == clip);
    // Integrated import/edit/record/processor state/unknown-chunk save/load.
    const auto imported = project->state().project->clips.front().id;
    app.trim_clip(imported,100,900);
    auto snapshot = app.snapshot(); snapshot.extensions = {{"FUTR","preserve with take"}};
    persistence::save_project(project_file,snapshot);
    app.open_project(project_file);
    CHECK(app.snapshot().project == snapshot.project && app.snapshot().extensions == snapshot.extensions);
    CHECK(app.snapshot().graph == snapshot.graph);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1,2,3}});
    app.seek(500); app.engine()->process(input.data(),output.data(),128);
    app.play(); app.engine()->process(input.data(),output.data(),128);
    CHECK(output[0] == 0.18603515625f && output[1] == output[0]); // recorded mono centered with backing
    CHECK(output[2] == 0 && output[3] == 0);
    app.pause(); app.engine()->process(input.data(),output.data(),128);
    app.save_project(project_file); CHECK(!app.dirty());
    app.arm_track(armed); app.start_recording(dir.path/"Dropout.wav");
    app.engine()->process(input.data(),output.data(),128);
    app.engine()->process(nullptr,output.data(),128);
    app.poll();
    CHECK(!app.recording() && !app.recording_error().empty() && app.audio_running());
    CHECK(app.recording_status().missing_blocks == 1);
    CHECK(app.recording_stop_report().find("fault=missing_input frames=128")!=std::string::npos);
    // project pointer was replaced by Open, so inspect current store.
    CHECK(app.services().projects->state().project->clips.back().length == 128);
    CHECK(audio::load_wav(dir.path/"Dropout.wav").frames() == 128);
    const auto count = app.services().projects->state().project->clips.size();
    app.start_recording(dir.path/"Empty.wav"); CHECK(!app.stop_recording());
    CHECK(app.services().projects->state().project->clips.size() == count && !std::filesystem::exists(dir.path/"Empty.wav"));
    {
        Application loop_app;
        loop_app.new_project(44100);
        const auto mic=loop_app.add_audio_track("Loop audio");
        const auto keys=loop_app.add_instrument_track("Loop MIDI");
        loop_app.set_track_input(mic,0);
        loop_app.set_track_armed(mic,true);
        loop_app.set_midi_input(keys,"fixture:unavailable",-1,false);
        loop_app.set_track_armed(keys,true);
        loop_app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
        const LoopRange record_loop{1000,1230}; // two wraps, both inside a device block
        loop_app.seek(1100);
        loop_app.services().transport->set_loop(record_loop);
        std::array<float,128> loop_input{};
        std::array<float,256> loop_output{};
        loop_app.engine()->process(loop_input.data(),loop_output.data(),128);
        const auto destination=dir.path/"Loop.wav";
        loop_app.start_recording(destination);
        const auto engine=loop_app.engine();
        const auto generation=engine->midi_generation();
        using processing::MidiKind;
        std::array<float,512> captured_input{};
        for (int block=0;block<4;++block) {
            const auto kind=block%2==0?MidiKind::note_on:MidiKind::note_off;
            CHECK(engine->enqueue_live_midi({generation,1,{0,kind,0,static_cast<std::uint8_t>(60+block/2),100}}));
            loop_input.fill(static_cast<float>(block+1)/8);
            for (std::size_t f=0;f<loop_input.size();++f)
                captured_input[static_cast<std::size_t>(block)*loop_input.size()+f]=loop_input[f];
            engine->process(loop_input.data(),loop_output.data(),128);
            loop_app.poll();
            CHECK(loop_app.recording()&&engine->state().loop==record_loop);
        }
        CHECK(engine->state().sample==1052);
        const auto preview=loop_app.midi_recording_preview();
        CHECK(preview.size()==1&&preview.front().midi->notes.size()==2);
        CHECK(loop_app.stop_recording()&&engine->state().loop==record_loop);
        CHECK(loop_app.recording_error().empty());
        const auto recorded_project=*loop_app.services().projects->state().project;
        CHECK(recorded_project.clips.size()==3);
        const auto& newest=recorded_project.clips[0];
        const auto& previous=recorded_project.clips[1];
        CHECK(newest.start==record_loop.start&&newest.length==52);
        CHECK(previous.start==newest.start+newest.length&&previous.length==178);
        const auto& midi=*recorded_project.clips[2].midi;
        const Timeline time(recorded_project.time,recorded_project.sample_rate);
        CHECK(midi.start==time.to_ticks(record_loop.start)&&midi.length==time.to_ticks(record_loop.end)-midi.start);
        CHECK(midi.notes.size()==2&&midi.notes[0].pitch==60&&midi.notes[1].pitch==61);
        CHECK(midi.notes[1].start==time.to_ticks(1026)-midi.start);
        const auto wave=audio::load_wav(destination);
        CHECK(wave.frames()==460);
        CHECK(std::equal(wave.samples.begin()+newest.source_offset,wave.samples.begin()+newest.source_offset+newest.length,
            captured_input.begin()+460,captured_input.end()));
        const auto previous_start=previous.source_offset-newest.length;
        CHECK(std::equal(wave.samples.begin()+previous_start,wave.samples.begin()+previous_start+230,
            captured_input.begin()+230,captured_input.begin()+460));
        CHECK(loop_app.undo()&&loop_app.services().projects->state().project->clips.empty());
        CHECK(loop_app.redo()&&*loop_app.services().projects->state().project==recorded_project);
        const auto file=dir.path/"Loop.mrsproject";
        loop_app.save_project(file);
        loop_app.open_project(file);
        CHECK(loop_app.services().projects->state().project->clips[2].midi==midi);
        loop_app.remove_clip(newest.id);
        loop_app.trim_clip(previous.id,record_loop.start,record_loop.end);
        const auto& restored=loop_app.services().projects->state().project->clips.front();
        CHECK(restored.id==previous.id&&restored.source_offset==previous_start&&restored.length==230);
    }
    const auto stop_start=app.engine()->state().sample;
    app.start_recording(dir.path/"Stop.wav"); app.engine()->process(input.data(),output.data(),128);
    app.stop(); CHECK(!app.recording() && app.services().projects->state().project->clips.size() == count+1);
    app.engine()->process(input.data(),output.data(),128); CHECK(app.engine()->state().sample == stop_start);
    app.remove_track(armed); CHECK(!app.armed_track()); CHECK(app.undo());
    app.arm_track(armed); app.redo(); CHECK(!app.armed_track());
    CHECK(app.undo()); app.arm_track(armed);
    auto broken = std::make_unique<ManualDevice>(); auto* driver = broken.get();
    app.connect(std::move(broken),{0,44100,128,{0},{0,1}});
    app.start_recording(dir.path/"Driver-failure.wav");
    app.engine()->process(input.data(),output.data(),128);
    driver->fail_driver(); app.poll();
    CHECK(!app.recording() && !app.audio_running() && app.audio_name() == "Disconnected");
    CHECK(!app.recording_error().empty() && audio::load_wav(dir.path/"Driver-failure.wav").frames() == 128);
    CHECK(app.services().projects->state().project->clips.back().length == 128);
    {
        // Lost streamed backing must not prevent finalization of the captured take.
        const auto missing = dir.path/"Streamed-backing.wav";
        constexpr std::uint32_t frames = 3'000'000;
        {
            std::ofstream out(missing,std::ios::binary);
            const auto u16 = [&](std::uint16_t n) { for (int i=0; i<2; ++i) out.put(static_cast<char>((n>>(8*i))&255)); };
            const auto u32 = [&](std::uint32_t n) { for (int i=0; i<4; ++i) out.put(static_cast<char>((n>>(8*i))&255)); };
            out.write("RIFF",4); u32(36+frames*4); out.write("WAVEfmt ",8); u32(16);
            u16(3); u16(1); u32(44100); u32(176400); u16(4); u16(32);
            out.write("data",4); u32(frames*4);
            out.seekp(static_cast<std::streamoff>(44)+frames*4-1); out.put(0);
        }
        Application failure; failure.new_project(44100); failure.import_wavs({missing});
        const auto source = failure.services().projects->state().project->clips.front().source;
        eventually([&] { failure.poll(); return failure.waveform(source) != nullptr; });
        const auto target = failure.add_audio_track("Captured");
        failure.arm_track(target);
        failure.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
        const auto final = dir.path/"Preserved-take.wav";
        failure.start_recording(final); failure.engine()->process(input.data(),output.data(),128);
        CHECK(std::filesystem::remove(missing));
        rejects([&] { (void)failure.stop_recording(); });
        CHECK(!failure.recording() && !failure.audio_running() && !failure.recording_error().empty());
        CHECK(failure.last_take() == std::filesystem::absolute(final) && audio::load_wav(final).frames() == 128);
        CHECK(failure.services().projects->state().project->clips.back().track == target);
    }
}


std::size_t file_count(const std::filesystem::path& folder) {
    std::size_t count{}; for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) if (entry.is_regular_file()) ++count;
    return count;
}
void project_folders() {
    Directory dir, originals; StudioFolders studio{dir.path/"MR Studio"}; studio.ensure();
    CHECK(std::filesystem::is_directory(studio.projects()) && std::filesystem::is_directory(studio.lives()));
    const auto name = std::filesystem::path(std::u8string(u8"Песня"));
    const auto file = project_folder_file(studio.projects()/(name.native()+std::filesystem::path(".mrsproject").native()));
    CHECK(file.parent_path() == studio.projects()/name && file.filename().stem() == name);
    CHECK(project_folder_file(file) == file);
    Application app; app.demo(); app.new_project(44100,"Song");
    CHECK(app.services().projects->state().project->time == TimeMap{});
    const Timeline blankTime(app.services().projects->state().project->time,44100);
    CHECK(blankTime.to_samples(4*ppq)==88200 && blankTime.to_samples(8*ppq)==176400);
    app.save_project(file);
    CHECK(persistence::load_project(file).project.time == TimeMap{});
    CHECK(std::filesystem::exists(file) && std::filesystem::is_directory(file.parent_path()/"Media") && std::filesystem::is_directory(file.parent_path()/"Mixdown"));
    std::filesystem::create_directory(originals.path/"A"); std::filesystem::create_directory(originals.path/"B");
    const auto a = originals.path/"A"/"same.wav", b = originals.path/"B"/"same.wav"; wav(a,1); wav(b);
    app.import_wavs({a,b,a});
    const auto clips = app.services().projects->state().project->clips;
    CHECK(clips.size() == 3 && clips[0].source == clips[2].source && clips[0].source != clips[1].source);
    CHECK(file_count(file.parent_path()/"Media") == 2 && std::filesystem::exists(a) && std::filesystem::exists(b));
    const auto count = file_count(file.parent_path()/"Media");
    rejects([&] { app.import_wavs({a,originals.path/"missing.wav"}); });
    CHECK(file_count(file.parent_path()/"Media") == count && app.services().projects->state().project->clips.size() == 3);
    app.save_project(file);
    const auto saved = persistence::load_project(file);
    for (const auto& clip : saved.project.clips) {
        const auto source = std::filesystem::path(std::u8string(clip.source.begin(),clip.source.end()));
        CHECK(source.is_relative() && *source.begin() == "Media" && std::filesystem::exists(file.parent_path()/source));
    }
    CHECK(std::filesystem::remove(a) && std::filesystem::remove(b)); // imported media is independent
    std::filesystem::copy_file(file.parent_path()/std::filesystem::path(std::u8string(clips[0].source.begin(),clips[0].source.end())),file.parent_path()/"Media"/"Unused.wav");
    { std::ofstream export_file(file.parent_path()/"Mixdown"/"render.txt"); export_file << "future export content"; }
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    std::array<float,256> output{};
    app.seek(600); app.engine()->process(nullptr,output.data(),128);
    app.play(); app.engine()->process(nullptr,output.data(),128);
    app.save_project(file); CHECK(app.engine()->state().playback == PlaybackState::playing); // ordinary save remains possible while playing
    app.pause(); app.engine()->process(nullptr,output.data(),128);
    const auto position = app.engine()->state().sample;
    const auto copy = project_folder_file(studio.projects()/"Copy.mrsproject");
    app.save_project(copy);
    CHECK(app.path() == copy && app.audio_running() && app.engine()->state().sample == position && app.engine()->state().playback == PlaybackState::paused);
    CHECK(file_count(copy.parent_path()/"Media") == 3 && std::filesystem::exists(copy.parent_path()/"Mixdown"/"render.txt"));
    CHECK(app.undo() && app.services().projects->state().project->clips.empty());
    CHECK(app.redo() && app.services().projects->state().project->clips.size() == 3);
    app.save_project(copy); const auto snapshot = app.snapshot();
    app.new_project(44100); // close device/workers before moving folders
    const auto moved = dir.path/"Portable";
    std::filesystem::rename(copy.parent_path(),moved);
    app.open_project(moved/copy.filename()); CHECK(app.snapshot().project == snapshot.project);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}}); app.play();
    app.engine()->process(nullptr,output.data(),128);
    CHECK(output[0] == 0.18310546875f && output[1] == output[0]);
    app.pause(); app.engine()->process(nullptr,output.data(),128);
    const auto foreign = project_folder_file(studio.projects()/"Foreign.mrsproject");
    Application other; other.save_project(foreign);
    const auto identity = persistence::load_project(foreign).project.id;
    rejects([&] { app.save_project(foreign); });
    CHECK(app.path() == moved/copy.filename() && persistence::load_project(foreign).project.id == identity);

    // Upgrade an external long source, then Save As again without the original.
    const auto long_file = originals.path/"Long.wav";
    constexpr std::uint32_t frames = 3'000'000;
    {
        std::ofstream out(long_file,std::ios::binary);
        const auto u16 = [&](std::uint16_t n) { for (int i=0; i<2; ++i) out.put(static_cast<char>((n>>(8*i))&255)); };
        const auto u32 = [&](std::uint32_t n) { for (int i=0; i<4; ++i) out.put(static_cast<char>((n>>(8*i))&255)); };
        out.write("RIFF",4); u32(36+frames*4); out.write("WAVEfmt ",8); u32(16);
        u16(3); u16(1); u32(44100); u32(176400); u16(4); u16(32);
        out.write("data",4); u32(frames*4); u32(0x3e800000); // first frame 0.25f
        out.seekp(static_cast<std::streamoff>(44)+frames*4-1); out.put(0);
    }
    Application legacy; legacy.import_wav(long_file);
    const auto legacy_source = legacy.services().projects->state().project->clips.front().source;
    const auto long_project = project_folder_file(studio.projects()/"Long.mrsproject");
    legacy.save_project(long_project);
    CHECK(persistence::load_project(long_project).project.clips.front().source.starts_with("Media/"));
    CHECK(std::filesystem::remove(long_file));
    legacy.connect(std::make_unique<ManualDevice>(),{0,44100,128,{}, {0,1}});
    legacy.play(); legacy.engine()->process(nullptr,output.data(),128); CHECK(output[0] == 0.125f);
    legacy.pause(); legacy.engine()->process(nullptr,output.data(),128);
    const auto long_copy = project_folder_file(studio.projects()/"Long-copy.mrsproject");
    legacy.save_project(long_copy);
    CHECK(legacy.services().projects->state().project->clips.front().source == legacy_source); // stable source aliases/Undo
    legacy.seek(0); legacy.play(); legacy.engine()->process(nullptr,output.data(),128); CHECK(output[0] == 0.125f);
    legacy.pause(); legacy.engine()->process(nullptr,output.data(),128);
    legacy.open_project(long_copy); CHECK(legacy.snapshot().project == persistence::load_project(long_copy).project);
}

void config() {
    Preferences p; p.workspace = Workspace::live; p.device_name = "Komplete Audio ASIO Driver"; p.reconnect_audio = true;
    p.click={true,true,false,35,2};
    p.process_buffer_frames=1024;
    CHECK(decode_preferences(encode_preferences(p)) == p);
    auto disabled = p; disabled.reconnect_audio = false;
    CHECK(decode_preferences(encode_preferences(disabled)) == disabled);
    const auto legacy = decode_preferences("MRS_DESKTOP_CONFIG 1\n0 48000 128 -1 \"Komplete Audio ASIO Driver\" 2 0 1\n");
    CHECK(legacy.reconnect_audio && legacy.device_name == p.device_name);
    CHECK(legacy.process_buffer_frames==0);
    CHECK(legacy.click==audio::ClickSettings{});auto bad_click=p;bad_click.click.count_bars=5;rejects([&]{encode_preferences(bad_click);});bad_click=p;bad_click.click.level=-1;rejects([&]{encode_preferences(bad_click);});
    auto invalid_process=p;invalid_process.process_buffer_frames=64;rejects([&]{(void)encode_preferences(invalid_process);});
    CHECK(!decode_preferences("MRS_DESKTOP_CONFIG 1\n0 48000 128 -1 \"\" 2 0 1\n").reconnect_audio);
    rejects([&] { (void)decode_preferences("MRS_DESKTOP_CONFIG 2\n0 48000 128 -1 \"\" 2 0 1 2\n"); });
    CHECK(parse_outputs("1, 2,6") == std::vector<int>({0,1,5}));
    for (auto text : {"","1,","0","1,1","65","x","1,,2","-1"}) rejects([&] { (void)parse_outputs(text); });
    rejects([&] { (void)decode_preferences("MRS_DESKTOP_CONFIG 2"); });
    rejects([&] { (void)decode_preferences(encode_preferences(p)+"extra"); });
    auto bad = p; bad.outputs = {0,0}; rejects([&] { (void)encode_preferences(bad); });
    Directory dir; Logger log(dir.path / "app.log"); log.write("control-thread log");
}


void inserts() {
    {Application app;app.new_project(48000);const auto a=app.add_audio_track("A"),b=app.add_bus("B");
        NativeInsert first;first.id=new_id();first.gain=.5f;NativeInsert second;second.id=new_id();second.gain=.25f;second.bypass=true;
        app.set_inserts(a,{first,second});app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
        const auto generation=app.insert_generation();const auto revision=app.services().projects->state().revision;
        app.transfer_insert(a,first.id,a,1,false);CHECK(app.services().projects->state().revision==revision);
        app.transfer_insert(a,first.id,a,2,false);CHECK(app.insert_generation()==generation&&app.services().projects->state().project->tracks.front().inserts.front().id==second.id);
        CHECK(app.history_preserves_plugins(false)&&app.undo()&&app.insert_generation()==generation);CHECK(app.redo()&&app.insert_generation()==generation);
        app.transfer_insert(a,first.id,b,0,false);const auto copy=app.services().projects->state().project->tracks.back().inserts.front();CHECK(copy.id!=first.id&&copy.gain==first.gain);
        CHECK(app.undo()&&app.services().projects->state().project->tracks.back().inserts.empty());CHECK(app.redo()&&app.services().projects->state().project->tracks.back().inserts.front().id==copy.id);
        app.transfer_insert(a,second.id,b,1,true);CHECK(app.services().projects->state().project->tracks.front().inserts.size()==1&&app.services().projects->state().project->tracks.back().inserts.back()==second);
        CHECK(app.undo()&&app.services().projects->state().project->tracks.front().inserts.size()==2);CHECK(app.redo());
        const auto before=*app.services().projects->state().project;rejects([&]{app.transfer_insert(a,first.id,b,99,false);});CHECK(*app.services().projects->state().project==before);
        Directory dir;app.save_project(dir.path/"Transfer.mrsproject");app.open_project(dir.path/"Transfer.mrsproject");CHECK(*app.services().projects->state().project==before);
    }

    {Application live;const auto id=live.services().projects->state().project->tracks.front().id;NativeInsert eq;eq.id=new_id();eq.kind=InsertKind::channel_eq;live.set_inserts(id,{eq});auto device=std::make_unique<ManualDevice>();auto* driver=device.get();live.connect(std::move(device),{0,48000,128,{}, {0,1}});live.play();std::array<float,256> out{};live.engine()->process(nullptr,out.data(),128);const auto at=live.engine()->state().sample;
        eq.bands[2].gain=6;live.preview_inserts(id,{eq});CHECK(live.services().projects->state().project->tracks.front().inserts.front().bands[2].gain==0);live.set_inserts(id,{eq});live.engine()->process(nullptr,out.data(),128);CHECK(live.engine()->state().sample==at+128&&live.engine()->state().playback==PlaybackState::playing&&driver->opens==1);CHECK(live.undo());live.engine()->process(nullptr,out.data(),128);CHECK(live.services().projects->state().project->tracks.front().inserts.front().bands[2].gain==0);CHECK(live.redo());live.engine()->process(nullptr,out.data(),128);CHECK(driver->opens==1);rejects([&]{live.set_inserts(id,{});});}

    Directory dir; Application app; app.new_project(44100);
    const auto track=app.add_audio_track("Mic"), bus=app.add_bus("Bus"); app.set_track_output(track,bus);
    NativeInsert a;a.id=new_id();a.gain=.5f;NativeInsert b;b.id=new_id();b.gain=.25f;NativeInsert c;c.id=new_id();c.gain=.5f;
    app.set_inserts(track,{a,b}); CHECK(app.undo() && app.services().projects->state().project->tracks.front().inserts.empty()); CHECK(app.redo());
    app.set_inserts(track,{b,a}); CHECK(app.services().projects->state().project->tracks.front().inserts.front().id==b.id);
    NativeInsert master;master.id=new_id();master.gain=.5f;app.set_inserts(bus,{c}); app.set_inserts(std::nullopt,{master});
    app.arm_track(track); app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    std::array<float,128> in{}; in.fill(.8f); std::array<float,256> out{};
    app.engine()->process(in.data(),out.data(),128); CHECK(std::abs(out[0]-.0125f)<1e-6f && out[0]==out[1]);
    app.seek(500); app.engine()->process(in.data(),out.data(),128);
    a.bypass=true; app.set_inserts(track,{b,a}); CHECK(app.engine()->state().sample==500);
    app.engine()->process(in.data(),out.data(),128); CHECK(std::abs(out[0]-.025f)<1e-6f);
    app.start_recording(dir.path/"Raw.wav"); app.engine()->process(in.data(),out.data(),128);
    rejects([&] { app.set_inserts(bus,{}); }); app.stop(); app.engine()->process(in.data(),out.data(),128);
    CHECK(app.engine()->state().sample==500 && audio::load_wav(dir.path/"Raw.wav").samples.front()==.8f);
    app.play(); app.engine()->process(in.data(),out.data(),128); rejects([&] { app.set_inserts(track,{}); });
    app.pause(); app.engine()->process(in.data(),out.data(),128);
    app.save_project(dir.path/"FX.mrsproject"); const auto saved=app.snapshot(); app.open_project(dir.path/"FX.mrsproject");
    CHECK(app.snapshot().project==saved.project && app.snapshot().graph==saved.graph);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}}); app.engine()->process(in.data(),out.data(),128); CHECK(std::abs(out[0]-.025f)<1e-6f);
}

void multi_input() {
    {
        Directory dir;const auto source=dir.path/"Playback.wav";wav(source);Application mixed;mixed.import_wav(source);
        const auto playback=mixed.services().projects->state().project->tracks.front().id;
        const auto live=mixed.add_audio_track("Live input");mixed.set_track_monitoring(live,true);
        auto device=std::make_unique<ManualDevice>();auto* driver=device.get();mixed.connect(std::move(device),{0,44100,128,{0},{0,1},2,1024});
        const auto monitorGeneration=mixed.insert_generation();
        const auto owner=[&]{return mixed.engine()->processing_domains().channels.front().owner;};
        CHECK(owner()==audio::ProcessingDomains::Owner::ahead);
        CHECK(mixed.engine()->processing_domains().channels[1].owner==audio::ProcessingDomains::Owner::device);
        std::array<float,256> output{};mixed.play();mixed.engine()->process(nullptr,output.data(),128);
        rejects([&]{mixed.set_track_monitoring(playback,true);});
        mixed.pause();mixed.engine()->process(nullptr,output.data(),128);mixed.set_track_monitoring(playback,true);
        CHECK(owner()==audio::ProcessingDomains::Owner::device&&driver->opens==1);
        mixed.set_track_monitoring(playback,false);CHECK(owner()==audio::ProcessingDomains::Owner::ahead);
        CHECK(mixed.undo()&&owner()==audio::ProcessingDomains::Owner::device);
        CHECK(mixed.redo()&&owner()==audio::ProcessingDomains::Owner::ahead);
        mixed.set_track_armed(playback,true);CHECK(owner()==audio::ProcessingDomains::Owner::device);
        mixed.play();mixed.engine()->process(nullptr,output.data(),128);mixed.set_track_monitoring(playback,true);
        mixed.engine()->process(nullptr,output.data(),128);CHECK(owner()==audio::ProcessingDomains::Owner::device&&driver->opens==1);
        mixed.pause();mixed.engine()->process(nullptr,output.data(),128);mixed.set_track_monitoring(playback,false);mixed.set_track_armed(playback,false);
        CHECK(owner()==audio::ProcessingDomains::Owner::ahead);
        CHECK(mixed.insert_generation()==monitorGeneration); // ownership transitions retain plugins
    }
    Directory dir; Application app; app.new_project(44100);
    const auto mono=app.add_audio_track("Mic"), stereo=app.add_audio_track("Keys");
    auto device=std::make_unique<ManualDevice>(); auto* manual=device.get();
    app.connect(std::move(device),{0,44100,128,{2},{0,1}});
    app.set_track_input(mono,3); app.set_track_input(stereo,0,true);
    app.set_track_monitoring(stereo,true); CHECK(app.stereo_track(stereo) && !app.stereo_track(mono));
    app.set_track_armed(mono,true); app.set_track_armed(stereo,true);
    CHECK(app.track_armed(mono) && app.track_armed(stereo));
    CHECK(app.services().projects->state().project->tracks[0].input_monitor);app.set_track_monitoring(mono,false); // R enables I; explicit off preserves raw recording.
    CHECK(manual->last_config.inputs == std::vector<int>({3,0,1}));
    std::array<float,384> input{}; for (std::size_t n=0; n<128; ++n) { input[n*3]=.8f; input[n*3+1]=.1f; input[n*3+2]=.4f; }
    std::array<float,256> out{}; app.seek(500); app.engine()->process(input.data(),out.data(),128);
    CHECK(out[0] == .05f && out[1] == .2f);
    rejects([&] { app.set_track_input(stereo,3,true); }); CHECK(app.stereo_track(stereo));
    app.start_recording(dir.path/"Take.wav"); app.engine()->process(input.data(),out.data(),128);
    app.set_track_monitoring(stereo,false); app.engine()->process(input.data(),out.data(),128);
    CHECK(out[0] == 0 && out[1] == 0); // monitoring off, both raw captures keep running
    app.stop(); app.engine()->process(input.data(),out.data(),128);
    CHECK(!app.recording() && app.engine()->state().sample == 500);
    const auto p=app.services().projects->state().project;
    CHECK(p->clips.size() == 2 && p->clips[0].start == 500 && p->clips[1].start == 500);
    const auto a=audio::load_wav(dir.path/"Take-1.wav"), b=audio::load_wav(dir.path/"Take-2.wav");
    CHECK(a.channels == 1 && b.channels == 2 && a.frames() == 256 && b.frames() == 256);
    CHECK(a.samples.front() == .8f && b.samples[0] == .1f && b.samples[1] == .4f);
    CHECK(app.last_takes().size() == 2);
    CHECK(app.undo() && app.services().projects->state().project->clips.empty());
    CHECK(std::filesystem::exists(dir.path/"Take-1.wav") && std::filesystem::exists(dir.path/"Take-2.wav"));
    CHECK(app.redo() && app.services().projects->state().project->clips.size() == 2);
    app.save_project(dir.path/"Session.mrsproject"); app.open_project(dir.path/"Session.mrsproject");
    CHECK(app.stereo_track(stereo) && app.armed_tracks().empty());
    app.set_track_monitoring(stereo,true); CHECK(app.undo() && !app.services().projects->state().project->tracks[1].input_monitor);
    app.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});
    app.set_track_input(mono,-1); app.set_track_armed(mono,true);
    rejects([&] { app.start_recording(dir.path/"Off.wav"); }); CHECK(!std::filesystem::exists(dir.path/"Off.wav"));
}

#include "reverb_desktop_cases.hpp"
#include "cab_desktop_cases.hpp"

void cab_ir(){
    Directory dir;const auto path=dir.path/"Test.wav";wav(path,2);auto ir=audio::load_cab_ir(path);CHECK(ir.channels==2&&!ir.samples.empty());
    Application app;app.new_project(44100);const auto track=app.add_audio_track("IR"),bus=app.add_bus("Cab bus");app.set_track_output(track,bus);NativeInsert fx;fx.id=new_id();fx.kind=InsertKind::cab_ir;fx.ir=ir;app.set_inserts(track,{fx});auto busfx=fx;busfx.id=new_id();app.set_inserts(bus,{busfx});auto masterfx=fx;masterfx.id=new_id();app.set_inserts(std::nullopt,{masterfx});
    auto device=std::make_unique<ManualDevice>();auto* driver=device.get();app.connect(std::move(device),{0,44100,128,{}, {0,1}});app.play();std::array<float,256> out{};app.engine()->process(nullptr,out.data(),128);const auto at=app.engine()->state().sample;fx.ir.mix=.25f;fx.ir.low_cut=80;fx.ir.high_cut=5000;fx.ir.invert=true;app.set_inserts(track,{fx});app.engine()->process(nullptr,out.data(),128);CHECK(driver->opens==1&&app.engine()->state().sample==at+128&&app.engine()->state().playback==PlaybackState::playing);CHECK(app.undo());app.engine()->process(nullptr,out.data(),128);CHECK(app.redo());app.engine()->process(nullptr,out.data(),128);CHECK(driver->opens==1);rejects([&]{auto changed=fx;changed.ir.samples[0]+=.1f;app.set_inserts(track,{changed});});app.stop();app.engine()->process(nullptr,out.data(),128);app.save_project(dir.path/"Cab.mrsproject");std::filesystem::remove(path);app.open_project(dir.path/"Cab.mrsproject");CHECK(app.services().projects->state().project->tracks.front().inserts.front().ir==fx.ir);
    rejects([&]{audio::load_cab_ir(path);});
    Application record;record.new_project(44100);const auto mic=record.add_audio_track("Mic");record.set_track_input(mic,0);record.set_track_monitoring(mic,true);NativeInsert half;half.id=new_id();half.kind=InsertKind::cab_ir;half.ir.name="Half";half.ir.sample_rate=44100;half.ir.samples={.5f};record.set_inserts(mic,{half});record.connect(std::make_unique<ManualDevice>(),{0,44100,128,{0},{0,1}});record.set_track_armed(mic,true);std::array<float,128> input{};input.fill(.8f);record.start_recording(dir.path/"RawCab.wav");record.engine()->process(input.data(),out.data(),128);record.stop();record.engine()->process(input.data(),out.data(),128);const auto raw=audio::load_wav(dir.path/"RawCab.wav");CHECK(raw.samples.front()==.8f&&raw.samples.back()==.8f);

}

}
int main(int argc, char** argv) {
    try {
#ifdef MRS_HAS_VST3
        if(argc==3&&std::string_view(argv[1])=="upright_probe"){
            CHECK(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)));
            struct ComScope { ~ComScope(){CoUninitialize();} } scope;
            upright_probe(argv[2]);return 0;
        }
        if(argc==3&&std::string_view(argv[1])=="streaming_vst3"){
            CHECK(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)));
            struct ComScope { ~ComScope(){CoUninitialize();} } scope;
            const auto plugins=processing::probe_vst3(argv[2]);
            CHECK(!plugins.empty());
            NativeInsert master;master.kind=InsertKind::vst3;
            master.plugin_path=plugins.front().path;master.class_id=plugins.front().class_id;
            master.plugin_name=plugins.front().name;
            std::cout<<"Master VST3: "<<master.plugin_name<<std::endl;
            streaming(master);
            return 0;
        }
#endif
        if(argc==3&&std::string_view(argv[1])=="cab_combo_real"){cab_combo_real(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(argv[2]))));return 0;}
        if (argc != 2) throw std::runtime_error("expected suite");
        std::string name = argv[1];
        if(name=="automation_write"){automation_write();std::cout<<"PASS desktop automation_write\n";return 0;}
        if(name=="clip_capacity"){clip_capacity();return 0;}
        if(name=="disk_reader_capacity"){studio_disk_reader_capacity();return 0;}
        if(name=="processing_recovery"){studio_worker_timeout_recovery();std::cout<<"PASS desktop processing_recovery\n";return 0;}
        if(name=="riff_import"){riff_import();std::cout<<"PASS desktop riff_import\n";return 0;}
        if(name=="articulations"){articulations();return 0;}
        if(name=="drum_maps"){drum_maps();std::cout<<"PASS desktop drum_maps\n";return 0;}
        if(name=="track_folders"){track_folders();std::cout<<"PASS desktop track_folders\n";return 0;}
        if(name=="remove_tracks"){remove_tracks();std::cout<<"PASS desktop remove_tracks\n";return 0;}
        if(name=="meter"){meter();std::cout<<"PASS desktop meter\n";return 0;}
        if(name=="tempo"){tempo();std::cout<<"PASS desktop tempo\n";return 0;}
        if(name=="sections"){sections();std::cout<<"PASS desktop sections\n";return 0;}
        if(name=="chords"){chords();std::cout<<"PASS desktop chords\n";return 0;}
        if(name=="arranger_routes"){arranger_expression();project_arranger_routes();multiple_live_arranger_routes();automatic_smart_voicing_take();std::cout<<"PASS desktop arranger_routes\n";return 0;}
        if(name=="arranger_project"){arranger_project_roundtrip();prelisten_project();prelisten_persistence();bass_functional_project();bass_bypass_shared_input();bass_project();bass_range_and_clip_bypass();bass_bake_chord_progression();arranger_clip_controller_bypass();std::cout<<"PASS desktop arranger_project\n";return 0;}
        if(name=="markers"){markers();std::cout<<"PASS desktop markers\n";return 0;}
        if(name=="cab_combo")cab_combo();else if(name=="cab_collection")cab_collection();else if(name=="reverb")reverb();else if(name=="cab_ir")cab_ir();else if (name == "inserts") inserts(); else if (name == "multi_input") multi_input(); else if (name == "hardware") hardware(); else if (name == "offline_export") {offline_export();offline_external_ir();offline_wav_file();offline_worker_export();offline_stem_plan();offline_stem_wavs();} else if (name == "profiles") profiles(); else if (name == "sends") sends(); else if (name == "buses") buses(); else if (name == "mixer") mixer(); else if (name == "workspaces") workspaces(); else if (name == "transport") transport();
        else if (name == "files") files(); else if (name == "freeze_recovery") freeze_recovery(); else if(name=="audio_freeze") audio_freeze(); else if(name=="freeze_batch") freeze_batch(); else if (name == "assets") assets();
        else if (name == "mono_route") mono_route(); else if (name == "audio") audio_settings(); else if (name == "config") config(); else if (name == "arrangement") arrangement(); else if (name == "waveform") waveform(); else if (name == "nonplaying_edits") nonplaying_edits(); else if (name == "streaming") streaming(); else if (name == "clip_edits") {clip_capacity();clip_edits();clip_render_plan();clip_render_stretch();} else if (name == "recording") recording(); else if (name == "project_folders") project_folders(); else throw std::runtime_error("unknown suite");
        std::cout << "PASS desktop " << name << '\n'; return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
