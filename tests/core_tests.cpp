#include "legacy_midi_snapshot.hpp"
#include <mrs/core.hpp>
#include <mrs/arrangement.hpp>
#include <mrs/midi_clips.hpp>
#include <mrs/pitch.hpp>
#include <mrs/musical.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
int assertions = 0;
void check(bool condition, const char* expression, int line) {
    ++assertions;
    if (!condition) throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __LINE__)
template<class F> void rejects(F action) {
    bool threw = false;
    try { action(); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}
template<class F> void invalid_project(F edit) {
    auto project = mrs::demo_project();
    edit(project);
    rejects([&] { project.validate(); });
}


void pitch_model(){
    using namespace mrs;
    using namespace mrs::pitch;
    Project p;p.id=new_id();
    Track lead{new_id(),"Lead",TrackKind::audio,{}},back{new_id(),"Back",TrackKind::audio,{}};
    p.tracks={lead,back};
    Clip first{new_id(),lead.id,"Vocal",100,1000,100,"Audio/voice.wav"};
    Clip second=first;second.id=new_id();second.start=2000;
    Clip third=second;third.id=new_id();third.track=back.id;
    p.clips={first,second,third};
    const auto legacy=serialize(p);
    CHECK(legacy.starts_with("MRS_CORE_SNAPSHOT 32\n")&&deserialize(legacy)==p);
    PitchAnalysisKey key{std::string(64,'a'),std::string(64,'b'),48000,2000};
    PitchInstance instance{key,{{100,500,60.25,1.0},{600,1000,64,-0.5}},false};
    // Native Time / Pitch and MR Pitch are mutually exclusive per clip.
    {
        ProjectStore exclusive(p);
        stretch::Parameters duration;duration.duration_ratio=1.25;
        exclusive.execute(SetAudioStretch{first.id,duration});
        const auto stretched=exclusive.state().project;
        rejects([&]{exclusive.execute(SetInstance{stretched->clips.front(),instance});});
        CHECK(exclusive.state().project==stretched);
        auto invalid=*stretched;invalid.clips.front().pitch=instance;
        rejects([&]{invalid.validate();});
        // Another clip on the same track remains eligible.
        exclusive.execute(SetInstance{stretched->clips[1],instance});
        const auto separate=exclusive.state().project;
        CHECK(separate->clips[0].stretch&&separate->clips[1].pitch);
        rejects([&]{exclusive.execute(SetAudioStretch{second.id,duration});});
        CHECK(exclusive.state().project==separate);
        exclusive.execute(SetAudioStretch{first.id,duration,true});
        exclusive.execute(SetInstance{exclusive.state().project->clips.front(),instance});
        CHECK(exclusive.state().project->clips.front().pitch==instance);
        // A pitch-shift-only native edit must also reject MR Pitch.
        ProjectStore shifted(p);stretch::Parameters pitch_shift;pitch_shift.semitones=3;
        shifted.execute(SetAudioStretch{first.id,pitch_shift});
        rejects([&]{shifted.execute(SetInstance{shifted.state().project->clips.front(),instance});});
        pitch_shift.enabled=false;
        shifted.execute(SetAudioStretch{first.id,pitch_shift});
        rejects([&]{shifted.execute(SetInstance{shifted.state().project->clips.front(),instance});});
    }
    ProjectStore store(p);
    store.execute(SetInstance{first,instance});
    store.execute(SetInstance{second,instance});
    store.execute(SetInstance{third,instance});
    const auto prepared=store.state().project;
    {
        auto analysis=std::make_shared<Analysis>();
        analysis->key=key;
        analysis->notes={{100,500,60.25},{600,1000,64}};
        auto seed=*prepared;
        seed.clips.front().pitch->timing={{0,0},{100,100},{500,510},{600,600},{1000,990},{2000,2000}};
        ProjectStore toneStore(seed);
        const auto commit=[&](PitchCorrection value){
            const auto snapshot=toneStore.state().project;
            toneStore.execute(EditSelectedNotes{{{snapshot->clips.front(),analysis,{0}},
                {snapshot->clips[1],analysis,{1}}},std::nullopt,value});
        };
        PitchCorrection settings;
        settings.formant=3;settings.balance=-.5;settings.level_db=-6;
        commit(settings);
        const auto changed=toneStore.state().project;
        CHECK(changed->clips[0].pitch->tone.front().range.begin==100);
        CHECK(changed->clips[1].pitch->tone.front().range.begin==600);
        CHECK(changed->clips[2]==seed.clips[2]);
        const auto encoded=serialize(*changed);
        CHECK(encoded.starts_with("MRS_CORE_SNAPSHOT 79\n")&&deserialize(encoded)==*changed);
        CHECK(toneStore.undo()&&*toneStore.state().project==seed);
        CHECK(toneStore.redo()&&*toneStore.state().project==*changed);
        PitchCorrection reset;reset.level_db=0;commit(reset);
        const auto quiet=toneStore.state().project;
        const auto& kept=quiet->clips[0].pitch->tone.front();
        CHECK(kept.formant==3&&kept.level_db==0&&kept.balance==-.5f);
        reset={};reset.restore_timing=true;commit(reset);
        const auto retimed=toneStore.state().project;
        CHECK(retimed->clips[0].pitch->timing.at(2).output==500);
        CHECK(retimed->clips[0].pitch->timing.at(4).output==990);
        CHECK(retimed->clips[0].pitch->tone==quiet->clips[0].pitch->tone);
        reset={};reset.restore_all=true;commit(reset);
        const auto restored=toneStore.state().project;
        CHECK(restored->clips[0].pitch->tone.empty()&&restored->clips[0].pitch->edits.size()==1);
        CHECK(restored->clips[0].pitch->edits.front()==instance.edits.back());
        CHECK(restored->clips[2]==seed.clips[2]);
        CHECK(!serialize(*restored).starts_with("MRS_CORE_SNAPSHOT 79\n"));
        {
            auto split=*prepared;
            auto& target=split.clips.front();
            target.pitch->segments={{100,550,60.25},{550,1000,64}};
            const PitchToneEdit breath{{500,600},0,-9,0,true};
            target.pitch->tone={breath};
            ProjectStore breathsStore(split);
            NoteSelection group{breathsStore.state().project->clips.front(),analysis,{0,1}};
            group.effective_segment_indices=true;
            PitchCorrection adjust;adjust.level_db=-3;
            breathsStore.execute(EditSelectedNotes{{group},std::nullopt,adjust});
            const auto& edits=breathsStore.state().project->clips.front().pitch->tone;
            CHECK(edits.size()==3&&edits[1]==breath&&edits[0].range.end==500&&edits[2].range.begin==600);
            CHECK(breathsStore.undo()&&*breathsStore.state().project==split);
        }
        auto bad=*changed;
        bad.clips.front().pitch->tone.front().balance=2;
        rejects([&]{bad.validate();});
    }
    Session session(prepared);const auto views=session.instances(lead.id);
    CHECK(views.size()==3&&views[0].editable&&views[1].editable&&!views[2].editable);
    CHECK(views[0].source_begin==100&&views[0].source_end==1100);
    CHECK(session.find(first.id)->pitch==instance);
    const auto explicit_views=session.instances_for_edit({first.id,third.id});
    CHECK(explicit_views.size()==3&&explicit_views[0].editable&&
        !explicit_views[1].editable&&explicit_views[2].editable);
    CHECK(session.instances_for_edit({}).size()==3);
    CHECK(!session.instances_for_edit({})[0].editable);
    // MIDI guides are clip/track projections, not pitch instances. Trim both
    // ends in source ticks and map endpoints across a real tempo change.
    {
        auto guide_project=*prepared;
        guide_project.sample_rate=48000;
        guide_project.time.tempos={{0,120.0},{ppq+ppq/4,60.0}};
        Track guide_track{new_id(),"Guide",TrackKind::instrument,{}};
        guide_project.tracks.push_back(guide_track);
        Clip guide;guide.id=new_id();guide.track=guide_track.id;guide.name="Guide A";
        const auto note_a=new_id(),note_b=new_id(),note_hidden=new_id();
        guide.midi=MidiClip{ppq,ppq,ppq/2,{{note_a,0,ppq,60,90,0},
            {note_b,ppq,ppq,64,90,0},{note_hidden,2*ppq,ppq,67,90,0}}};
        Clip guide_next;guide_next.id=new_id();guide_next.track=guide_track.id;guide_next.name="Guide B";
        guide_next.midi=MidiClip{3*ppq,ppq,0,{{new_id(),0,ppq,69,90,0}}};
        guide_project.clips.push_back(guide);guide_project.clips.push_back(guide_next);
        ProjectStore guides(guide_project);
        const auto before=guides.state().project;
        Session guide_session(before);
        const auto clip_guide=guide_session.midi_reference(guide.id,false);
        CHECK(clip_guide.size()==2);
        CHECK(clip_guide[0].note==note_a&&clip_guide[0].pitch==60&&
            clip_guide[0].begin_tick==ppq&&clip_guide[0].end_tick==ppq+ppq/2&&
            clip_guide[0].begin_sample==24000&&clip_guide[0].end_sample==42000);
        CHECK(clip_guide[1].note==note_b&&clip_guide[1].pitch==64&&
            clip_guide[1].begin_sample==42000&&clip_guide[1].end_sample==66000);
        const auto track_guide=guide_session.midi_reference(guide_track.id,true);
        CHECK(track_guide.size()==3&&track_guide[2].clip==guide_next.id&&
            track_guide[2].begin_tick==3*ppq&&track_guide[2].begin_sample==114000);
        CHECK(guide_session.midi_reference(first.id,false).empty());
        auto changed_tempo=guide_project;changed_tempo.time.tempos={{0,120.0}};
        guide_session.update(std::make_shared<const Project>(changed_tempo));
        const auto updated_guide=guide_session.midi_reference(guide.id,false);
        CHECK(updated_guide[0].end_tick==clip_guide[0].end_tick&&updated_guide[0].end_sample==36000);
        CHECK(*guides.state().project==guide_project&&!guides.state().can_undo);
        guide_session.close();CHECK(guide_session.midi_reference(guide.id,false).empty());
    }
    AnalysisCache cache;
    Analysis analysis{key,{{100,500,60.25},{600,1000,64}},{{100,261.6f,.95f},{600,329.6f,.9f}}};
    const auto shared=cache.publish(analysis);
    CHECK(cache.publish(analysis)==shared&&cache.find(key)==shared);
    std::vector<std::shared_ptr<const Analysis>> concurrent(8);
    std::vector<std::thread> publishers;
    for(std::size_t i=0;i<concurrent.size();++i)
        publishers.emplace_back([&,i]{concurrent[i]=cache.publish(analysis);});
    for(auto& publisher:publishers)publisher.join();
    for(const auto& result:concurrent)CHECK(result==shared);
    {
        const std::vector<PitchSegment> notes{{100,300,60},{300,500,62},{600,800,64}};
        const auto shared_edge=plan_timing_move(notes,
            {{0,TimingEdge::end},{1,TimingEdge::begin}},0,1000,250);
        CHECK(shared_edge.delta==199);
        CHECK(shared_edge.segments[0].end==499&&shared_edge.segments[1].begin==499);
        CHECK(shared_edge.segments[1].end==500&&shared_edge.segments[2]==notes[2]);

        const auto group=plan_timing_move(notes,
            {{1,TimingEdge::end},{2,TimingEdge::end}},0,1000,120);
        CHECK(group.delta==99&&group.segments[1].end==599&&group.segments[2].end==899);
        CHECK(group.segments[2].begin==600);

        const auto left=plan_timing_move(notes,{{0,TimingEdge::begin}},80,1000,-100);
        CHECK(left.delta==-20&&left.segments[0].begin==80&&left.segments[0].end==300);
        rejects([&]{plan_timing_move(notes,{{0,TimingEdge::begin}},120,1000,10);});
        rejects([&]{plan_timing_move(notes,{{3,TimingEdge::end}},0,1000,10);});
    }
    {
        ProjectStore timing(*prepared);
        const auto initial=timing.state().project;
        const auto& original=initial->clips.front();
        const auto preview=preview_note_timing(original,*shared,{{0,TimingEdge::end},{1,TimingEdge::end}},75);
        CHECK(preview.delta==75&&timing_output_sample(preview.anchors,500)==575&&
              timing_output_sample(preview.anchors,1000)==1075);
        CHECK(timing_output_sample(preview.anchors,300)>300&&
              timing_output_sample(preview.anchors,800)>800);
        CHECK(timing.state().project==initial&&!timing.state().can_undo);
        timing.execute(MoveNoteTiming{original,shared,{{0,TimingEdge::end}},75});
        const auto moved=timing.state().project;
        const auto& clip=moved->clips.front();
        CHECK(timing_output_sample(clip.pitch->timing,500)==575);
        CHECK(timing_output_sample(clip.pitch->timing,600)==600);
        CHECK(clip.pitch->edits==original.pitch->edits&&clip.pitch->segments==original.pitch->segments);
        CHECK(clip.source==original.source&&clip.start==original.start&&
              clip.length==original.length&&clip.source_offset==original.source_offset);
        CHECK(moved->clips[1]==initial->clips[1]&&moved->clips[2]==initial->clips[2]);
        const auto encoded=serialize(*moved);
        CHECK(encoded.starts_with("MRS_CORE_SNAPSHOT 55\n")&&deserialize(encoded)==*moved);
        auto invalid=*moved;
        invalid.clips.front().pitch->timing[1].output=0;
        rejects([&]{invalid.validate();});
        rejects([&]{timing.execute(MoveNoteTiming{original,shared,{{0,TimingEdge::end}},50});});
        CHECK(timing.undo()&&*timing.state().project==*initial);
        CHECK(timing.redo()&&*timing.state().project==*moved);
        timing.execute(MoveNoteTiming{clip,shared,{{0,TimingEdge::end}},-75});
        CHECK(*timing.state().project==*initial);
        auto vowel_analysis=std::make_shared<Analysis>(analysis);
        vowel_analysis->frames={{100,0.f,0.f},{140,261.6f,.95f},{160,261.6f,.95f}};
        CHECK(timing_vowel_attack(*vowel_analysis,{100,500,60.25})==140);
        timing.execute(MoveNoteTiming{original,vowel_analysis,{{0,TimingEdge::attack}},25});
        const auto& attack_map=timing.state().project->clips.front().pitch->timing;
        CHECK(timing_output_sample(attack_map,140)==165);
        CHECK(timing_output_sample(attack_map,100)==125);
        CHECK(timing_source_sample(attack_map,165)==140);
        CHECK(timing_output_sample(attack_map,500)==500);
        auto gap_analysis=*vowel_analysis;
        gap_analysis.frames={{100,261.6f,.95f},{120,261.6f,.95f},
            {500,0.f,0.f},{600,0.f,0.f},{660,329.6f,.95f},{680,329.6f,.95f}};
        const auto protected_gap=preview_note_timing(original,gap_analysis,{{1,TimingEdge::attack}},-45,true);
        CHECK(protected_gap.delta==-45);
        CHECK(timing_output_sample(protected_gap.anchors,500)==455);
        CHECK(timing_output_sample(protected_gap.anchors,600)==555);
        CHECK(timing_output_sample(protected_gap.anchors,660)==615);
        CHECK(timing_output_sample(protected_gap.anchors,1000)==1000);

        auto smooth=*initial;
        smooth.clips.front().pitch->segment_overrides={{460,540,460,540,PitchSegmentParameter::transition,.5}};
        const auto smooth_text=serialize(smooth);
        CHECK(smooth_text.starts_with("MRS_CORE_SNAPSHOT 56\n")&&deserialize(smooth_text)==smooth);
        smooth.clips.front().pitch->segment_overrides.front().value=-.75;
        CHECK(deserialize(serialize(smooth))==smooth);
    }
    {
        auto shaped=*prepared;
        auto& edit=shaped.clips[0].pitch->edits.front();
        edit.drift_correction=.4;edit.contour={.7,-1.0,2.0};
        edit.drawn_curve={{200,1.0},{400,-1.0}};
        ProjectStore segmentation(shaped);
        const auto initial=segmentation.state().project;
        const auto& original=initial->clips[0];
        rejects([&]{segmentation.execute(ResegmentNote{original,shared,0,100});});
        rejects([&]{segmentation.execute(ResegmentNote{original,shared,0,500});});
        rejects([&]{segmentation.execute(ResegmentNote{original,shared,1,std::nullopt});});
        CHECK(segmentation.state().project==initial&&!segmentation.state().can_undo);
        segmentation.execute(ResegmentNote{original,shared,0,300});
        const auto separated=segmentation.state().project;
        const auto& split_clip=separated->clips[0];
        CHECK(effective_segments(*shared,*split_clip.pitch)==
            std::vector<PitchSegment>{{100,300,60.25},{300,500,60.25},{600,1000,64}});
        CHECK(split_clip.pitch->edits==original.pitch->edits);
        auto unchanged=split_clip;unchanged.pitch=original.pitch;
        CHECK(unchanged==original&&separated->clips[1]==initial->clips[1]&&*shared==analysis);
        CHECK(serialize(*separated).starts_with("MRS_CORE_SNAPSHOT 52\n"));
        CHECK(deserialize(serialize(*separated))==*separated);
        rejects([&]{segmentation.execute(ResegmentNote{original,shared,0,250});});
        CHECK(segmentation.state().project==separated);
        segmentation.execute(ResegmentNote{split_clip,shared,0,std::nullopt});
        CHECK(*segmentation.state().project==*initial);
        CHECK(segmentation.undo()&&*segmentation.state().project==*separated);
        CHECK(segmentation.redo()&&*segmentation.state().project==*initial);
        CHECK(segmentation.undo());
        segmentation.execute(ResegmentNote{segmentation.state().project->clips[0],shared,1,std::nullopt});
        const auto merged=segmentation.state().project;
        CHECK(merged->clips[0].pitch->segments.size()==2);
        CHECK(merged->clips[0].pitch->segments[1].begin==300&&merged->clips[0].pitch->segments[1].end==1000);
        CHECK(merged->clips[0].pitch->edits==original.pitch->edits);
        CHECK(deserialize(serialize(*merged))==*merged);
        auto malformed=*merged;malformed.clips[0].pitch->segments[1].begin=200;
        rejects([&]{malformed.validate();});
        auto trimmed=*initial;trimmed.clips[0].length=100;
        ProjectStore hidden(trimmed);
        rejects([&]{hidden.execute(ResegmentNote{trimmed.clips[0],shared,0,300});});
        rejects([&]{hidden.execute(ResegmentNote{trimmed.clips[0],shared,0,std::nullopt});});
        CHECK(!hidden.state().can_undo);

        ProjectStore independent(*separated);
        const auto initialSplit=independent.state().project;
        const auto select=[&](std::size_t i){
            NoteSelection group{independent.state().project->clips[0],shared,{i}};
            group.effective_segment_indices=true;
            return group;
        };
        // The original-index GUI cannot accidentally edit a different segment.
        rejects([&]{independent.execute(EditSelectedNotes{{{initialSplit->clips[0],shared,{1}}},2.0});});
        independent.execute(EditSelectedNotes{{select(1)},2.0});
        const auto shifted=independent.state().project;
        CHECK(shifted->clips[0].pitch->edits==original.pitch->edits);
        CHECK(shifted->clips[0].pitch->segment_shifts==std::vector<PitchShiftSpan>{{300,500,2.0}});
        CHECK(shifted->clips[1]==initialSplit->clips[1]);
        CHECK(serialize(*shifted).starts_with("MRS_CORE_SNAPSHOT 53\n")&&deserialize(serialize(*shifted))==*shifted);
        CHECK(independent.undo()&&*independent.state().project==*initialSplit);
        CHECK(independent.redo()&&*independent.state().project==*shifted);
        independent.execute(ResegmentNote{shifted->clips[0],shared,0,std::nullopt});
        const auto joined=independent.state().project;
        CHECK(joined->clips[0].pitch->segments.empty());
        CHECK(joined->clips[0].pitch->segment_shifts==shifted->clips[0].pitch->segment_shifts);
        independent.execute(EditSelectedNotes{{select(0)},1.0});
        CHECK(independent.state().project->clips[0].pitch->segment_shifts==
            std::vector<PitchShiftSpan>{{100,300,1.0},{300,500,3.0}});
        independent.execute(ResegmentNote{independent.state().project->clips[0],shared,0,300});
        independent.execute(EditSelectedNotes{{select(0)},2.0});
        CHECK(independent.state().project->clips[0].pitch->segment_shifts==
            std::vector<PitchShiftSpan>{{100,500,3.0}});
        independent.execute(EditSelectedNotes{{select(1)},-3.0});
        CHECK(independent.state().project->clips[0].pitch->segment_shifts==
            std::vector<PitchShiftSpan>{{100,300,3.0}});
        const auto beforeRejected=independent.state().project;
        rejects([&]{independent.execute(EditSelectedNotes{{select(0)},48.0});});
        CHECK(independent.state().project==beforeRejected);
        auto invalid=*shifted;invalid.clips[0].pitch->segment_shifts.push_back({400,600,1.0});
        rejects([&]{invalid.validate();});
        invalid=*shifted;invalid.clips[0].pitch->segment_shifts[0].semitones=48.0;
        rejects([&]{invalid.validate();});
        // Offset-only processing must not be mistaken for dry/bypassed audio.
        auto offsetOnly=*shifted->clips[0].pitch;offsetOnly.edits.clear();
        CHECK(has_audio_edits(offsetOnly));
        offsetOnly.bypass=true;CHECK(!has_audio_edits(offsetOnly));

        ProjectStore controls(*shifted);
        const auto controlSelection=[&](std::size_t i){
            NoteSelection group{controls.state().project->clips[0],shared,{i}};
            group.effective_segment_indices=true;return group;
        };
        auto group=controlSelection(1);
        group.drawn_curves[1]={{350,2.0},{450,-1.0}};
        group.center_targets[1]=65;
        PitchCorrection local;local.center=.5;local.drift=.8;local.modulation=.25;
        local.left_slope=1.5;local.right_slope=-2.0;
        controls.execute(EditSelectedNotes{{group},std::nullopt,local});
        const auto corrected=controls.state().project;
        const auto& overrides=corrected->clips[0].pitch->segment_overrides;
        CHECK(overrides.size()==6&&corrected->clips[0].pitch->edits==original.pitch->edits);
        CHECK(corrected->clips[0].pitch->segment_shifts==shifted->clips[0].pitch->segment_shifts);
        for(const auto& item:overrides)CHECK(item.begin==300&&item.end==500&&item.domain_begin==300&&item.domain_end==500);
        CHECK(overrides.front().parameter==PitchSegmentParameter::center&&
            overrides.front().reference==.5&&std::abs(overrides.front().value-.875)<1.e-9);
        CHECK(serialize(*corrected).starts_with("MRS_CORE_SNAPSHOT 54\n")&&deserialize(serialize(*corrected))==*corrected);
        controls.execute(ResegmentNote{corrected->clips[0],shared,1,400});
        const auto cut=controls.state().project;
        CHECK(cut->clips[0].pitch->segment_overrides==overrides);
        auto part=controlSelection(2);part.drawn_curves[2]={{450,3.0}};
        controls.execute(EditSelectedNotes{{part},std::nullopt,PitchCorrection{}});
        const auto changedDraw=controls.state().project;
        const auto& patches=changedDraw->clips[0].pitch->segment_overrides;
        CHECK(patches.size()==7);
        CHECK(patches[5].parameter==PitchSegmentParameter::draw&&patches[5].begin==300&&patches[5].end==400&&
            patches[5].domain_begin==300&&patches[5].domain_end==500&&patches[5].curve==overrides[5].curve);
        CHECK(patches[6].begin==400&&patches[6].domain_begin==400&&patches[6].curve==part.drawn_curves[2]);
        controls.execute(EditSelectedNotes{{controlSelection(2)},std::nullopt});
        const auto restored=controls.state().project;
        CHECK(restored->clips[0].pitch->segment_shifts==std::vector<PitchShiftSpan>{{300,400,2.0}});
        CHECK(restored->clips[0].pitch->segment_overrides.size()==7);
        CHECK(restored->clips[0].pitch->segment_overrides.front().parameter==PitchSegmentParameter::restore&&
            restored->clips[0].pitch->segment_overrides.front().begin==400);
        CHECK(restored->clips[0].pitch->segments==cut->clips[0].pitch->segments);
        CHECK(deserialize(serialize(*restored))==*restored);
        CHECK(controls.undo()&&*controls.state().project==*changedDraw);
        CHECK(controls.redo()&&*controls.state().project==*restored);
        auto bad=*restored;bad.clips[0].pitch->segment_overrides.front().domain_end=399;
        rejects([&]{bad.validate();});
        controls.execute(ResegmentNote{restored->clips[0],shared,1,std::nullopt});
        CHECK(controls.state().project->clips[0].pitch->segment_overrides==restored->clips[0].pitch->segment_overrides);
        // No local reset layer is needed when there is no inherited DSP.
        auto clean=*separated;clean.clips[0].pitch->edits.clear();
        ProjectStore cleanStore(clean);
        NoteSelection cleanGroup{clean.clips[0],shared,{1}};cleanGroup.effective_segment_indices=true;
        cleanStore.execute(EditSelectedNotes{{cleanGroup},std::nullopt});
        CHECK(!has_audio_edits(*cleanStore.state().project->clips[0].pitch));
        cleanGroup.expected=cleanStore.state().project->clips[0];
        PitchCorrection neutral;neutral.drift=0.0;neutral.modulation=1.0;
        neutral.left_slope=0.0;neutral.right_slope=0.0;
        cleanGroup.drawn_curves[1]={};
        cleanStore.execute(EditSelectedNotes{{cleanGroup},std::nullopt,neutral});
        CHECK(!has_audio_edits(*cleanStore.state().project->clips[0].pitch));
        ProjectStore range(*corrected);
        NoteSelection rangeGroup{range.state().project->clips[0],shared,{1}};
        rangeGroup.effective_segment_indices=true;
        rejects([&]{range.execute(EditSelectedNotes{{rangeGroup},45.0});});
        CHECK(*range.state().project==*corrected);
        range.execute(EditSelectedNotes{{rangeGroup},std::nullopt});
        rangeGroup.expected=range.state().project->clips[0];
        range.execute(EditSelectedNotes{{rangeGroup},48.0});
        CHECK(range.state().project->clips[0].pitch->segment_shifts==std::vector<PitchShiftSpan>{{300,500,48.0}});
    }
    auto conflicting=analysis;conflicting.notes[0].midi_pitch=61;
    rejects([&]{cache.publish(conflicting);});
    auto other_key=key;other_key.recipe=std::string(64,'c');
    CHECK(!cache.find(other_key));
    auto other_source=key;other_source.source_sha256=std::string(64,'d');
    CHECK(!cache.find(other_source));
    cache.clear();CHECK(!cache.find(key)&&shared->notes.size()==2);
    {
        auto with_chord=*prepared;
        with_chord.chords.push_back({new_id(),"C",0,ppq,{},ChordHarmony{0,145,{}}});
        CHECK(serialize(with_chord).starts_with("MRS_CORE_SNAPSHOT 46\n"));
        ProjectStore correction(with_chord);
        const std::vector<NoteSelection> targets{{with_chord.clips[0],shared,{0}},
            {with_chord.clips[2],shared,{1}}};
        auto neutral=with_chord;
        EditSelectedNotes{targets,std::nullopt,PitchCorrection{0,0}}.apply(neutral);
        CHECK(neutral==with_chord);
        correction.execute(EditSelectedNotes{targets,std::nullopt,PitchCorrection{1,0.5}});
        const auto corrected=correction.state().project;
        CHECK(corrected->clips[0].pitch->edits[0]==PitchNoteEdit{100,500,60.25,1.0,0.5,-0.25,1.0});
        CHECK(corrected->clips[0].pitch->edits[1]==instance.edits[1]);
        CHECK(corrected->clips[2].pitch->edits[1]==PitchNoteEdit{600,1000,64,-0.5,0.5,0.5,1.0});
        CHECK(corrected->clips[1]==with_chord.clips[1]&&corrected->chords==with_chord.chords);
        const auto encoded=serialize(*corrected);
        CHECK(encoded.starts_with("MRS_CORE_SNAPSHOT 49\n")&&deserialize(encoded)==*corrected);
        auto legacyCenter=*corrected;
        for(auto& c:legacyCenter.clips)for(auto& edit:c.pitch->edits)edit.center_strength.reset();
        const auto older=serialize(legacyCenter);
        CHECK(older.starts_with("MRS_CORE_SNAPSHOT 47\n")&&deserialize(older)==legacyCenter);
        CHECK(correction.undo()&&*correction.state().project==with_chord&&!correction.state().can_undo);
        CHECK(correction.redo()&&*correction.state().project==*corrected);
        auto half=*corrected;
        EditSelectedNotes{{{half.clips[2],shared,{1}}},std::nullopt,PitchCorrection{0.5,std::nullopt}}.apply(half);
        CHECK(half.clips[2].pitch->edits[1]==PitchNoteEdit{600,1000,64,-0.5,0.5,0.25,0.5});
        EditSelectedNotes{{{half.clips[2],shared,{1}}},std::nullopt,PitchCorrection{0,0}}.apply(half);
        CHECK(half.clips[2].pitch->edits==instance.edits);
        correction.execute(EditSelectedNotes{{{corrected->clips[2],shared,{1}}},1.0});
        CHECK(correction.state().project->clips[2].pitch->edits[1]==PitchNoteEdit{600,1000,64,1,0.5});
    }
    CHECK(nearest_scale_pitch(61.1,0,0x0ab5)==62);
    {
        ProjectStore handles(*prepared);
        PitchCorrection edit;
        edit.modulation=.6;edit.left_slope=-1.25;edit.right_slope=.75;
        handles.execute(EditSelectedNotes{{{prepared->clips[0],shared,{0}}},std::nullopt,edit});
        const auto shaped=handles.state().project;
        CHECK(shaped->clips[0].pitch->edits[0].contour==PitchContour{.6,-1.25,.75});
        CHECK(shaped->clips[0].pitch->edits[0].semitones==1.0&&shaped->clips[1]==prepared->clips[1]);
        const auto encoded=serialize(*shaped);
        CHECK(encoded.starts_with("MRS_CORE_SNAPSHOT 50\n")&&deserialize(encoded)==*shaped);
        CHECK(handles.undo()&&*handles.state().project==*prepared);
        CHECK(handles.redo()&&*handles.state().project==*shaped);
        PitchCorrection reset;reset.modulation=1.0;
        handles.execute(EditSelectedNotes{{{shaped->clips[0],shared,{0}}},std::nullopt,reset});
        CHECK(handles.state().project->clips[0].pitch->edits[0].contour==PitchContour{1.0,-1.25,.75});
    }
    CHECK(nearest_scale_pitch(61.0,0,0x0ab5)==62);
    {
        ProjectStore drawing(*prepared);
        NoteSelection group{prepared->clips[0],shared,{0}};
        group.drawn_curves[0]={{200,1.0},{300,-1.0}};
        drawing.execute(EditSelectedNotes{{group},std::nullopt,PitchCorrection{}});
        const auto applied=drawing.state().project;
        const auto& edit=applied->clips[0].pitch->edits.front();
        CHECK(edit.drawn_curve==group.drawn_curves[0]&&edit.semitones==1.0);
        CHECK(applied->clips[0].pitch->edits[1]==instance.edits[1]);
        CHECK(drawn_pitch_offset(edit.drawn_curve,100,500,100)==0.0);
        CHECK(drawn_pitch_offset(edit.drawn_curve,100,500,150)==.5);
        CHECK(drawn_pitch_offset(edit.drawn_curve,100,500,200)==1.0);
        CHECK(drawn_pitch_offset(edit.drawn_curve,100,500,225)==.6875);
        CHECK(drawn_pitch_offset(edit.drawn_curve,100,500,500)==0.0);
        const auto encoded=serialize(*applied);
        CHECK(encoded.starts_with("MRS_CORE_SNAPSHOT 51\n")&&deserialize(encoded)==*applied);
        CHECK(drawing.undo()&&*drawing.state().project==*prepared&&!drawing.state().can_undo);
        CHECK(drawing.redo()&&*drawing.state().project==*applied);
        group.expected=applied->clips[0];
        group.drawn_curves[0]={{200,1.0},{200,-1.0}};
        rejects([&]{drawing.execute(EditSelectedNotes{{group},std::nullopt,PitchCorrection{}});});
        CHECK(*drawing.state().project==*applied);
    }
    {
        auto phrase=*prepared;
        const auto notes=std::make_shared<const Analysis>(Analysis{key,
            {{100,600,60.3},{600,850,62.2},{850,1100,64.1}},{}});
        auto& clip=phrase.clips[0];
        clip.pitch->edits={{100,600,60.3,0,.4,0,std::nullopt,{.7,0,0}},
            {600,850,62.2,-.08,.2,0,std::nullopt,{.9,.1,-.2}}};
        ProjectStore center(phrase);
        for(const auto strength:{.1,.5,1.0,.1}){
            const auto before=center.state().project;
            center.execute(EditSelectedNotes{{{before->clips[0],notes,{0}}},std::nullopt,
                PitchCorrection{strength,std::nullopt}});
            const auto& edit=center.state().project->clips[0].pitch->edits.front();
            CHECK(std::abs(60.3+edit.pitch_shift()-60.0-.3*(1-strength))<1e-9);
            CHECK(edit.drift_correction==.4&&edit.contour==PitchContour{.7,0,0});
        }
        ProjectStore edits(phrase);
        const std::vector<NoteSelection> group{{clip,notes,{1,2,0}}};
        PitchCorrection left;left.left_slope=.2;
        edits.execute(EditSelectedNotes{group,std::nullopt,left});
        const auto after_left=edits.state().project;
        CHECK(after_left->clips[0].pitch->edits.size()==2);
        CHECK(after_left->clips[0].pitch->edits[0].contour==PitchContour{.7,.2,0});
        CHECK(after_left->clips[0].pitch->edits[1]==clip.pitch->edits[1]);
        CHECK(edits.undo()&&*edits.state().project==phrase&&!edits.state().can_undo);
        PitchCorrection right;right.right_slope=-.2;
        edits.execute(EditSelectedNotes{group,std::nullopt,right});
        const auto after_right=edits.state().project;
        CHECK(after_right->clips[0].pitch->edits.size()==3);
        CHECK(after_right->clips[0].pitch->edits[0]==clip.pitch->edits[0]);
        CHECK(after_right->clips[0].pitch->edits[1]==clip.pitch->edits[1]);
        CHECK(after_right->clips[0].pitch->edits[2].contour==PitchContour{1,0,-.2});
        CHECK(edits.undo()&&*edits.state().project==phrase&&!edits.state().can_undo);
        edits.execute(EditSelectedNotes{group,.05});
        const auto& shifted=edits.state().project->clips[0].pitch->edits;
        CHECK(shifted.size()==3);
        CHECK(std::abs(shifted[0].pitch_shift()-.05)<1e-9&&
            std::abs(shifted[1].pitch_shift()+.03)<1e-9&&std::abs(shifted[2].pitch_shift()-.05)<1e-9);
        CHECK(edits.undo()&&*edits.state().project==phrase&&!edits.state().can_undo);
    }
    CHECK(nearest_scale_pitch(63.1,10,0x0ab5)==63);
    CHECK(!nearest_scale_pitch(60,0,0));
    {
        ProjectStore guided(*prepared);
        NoteSelection group{prepared->clips[0],shared,{0,1},{{0,64}}};
        guided.execute(EditSelectedNotes{{group},std::nullopt,PitchCorrection{0.5,std::nullopt,TargetMode::scale}});
        const auto corrected=guided.state().project;
        CHECK(corrected->clips[0].pitch->edits[0].pitch_shift()==2.375);
        CHECK(corrected->clips[0].pitch->edits[0].center_strength==0.5);
        CHECK(corrected->clips[0].pitch->edits[1]==instance.edits[1]);
        const auto encoded=serialize(*corrected);
        CHECK(encoded.starts_with("MRS_CORE_SNAPSHOT 49\n")&&deserialize(encoded)==*corrected);
        auto legacyGuided=*corrected;
        legacyGuided.clips[0].pitch->edits[0].center_strength.reset();
        const auto older=serialize(legacyGuided);
        CHECK(older.starts_with("MRS_CORE_SNAPSHOT 48\n")&&deserialize(older)==legacyGuided);
        auto wrong_version=older;wrong_version.replace(18,2,"47");
        rejects([&]{(void)deserialize(wrong_version);});
        CHECK(guided.undo()&&*guided.state().project==*prepared);
        CHECK(guided.redo()&&*guided.state().project==*corrected);
    }
    // Stage 5: explicit group targets, same source but independent instances,
    // a reference-only clip, and a single atomic history transaction.
    {
        ProjectStore grouped(*prepared);
        const std::vector<NoteSelection> targets{
            {prepared->clips[0],shared,{0}},
            {prepared->clips[2],shared,{1}}
        };
        grouped.execute(EditSelectedNotes{targets,1.25});
        const auto shifted=grouped.state().project;
        CHECK(shifted->clips[0].pitch->edits[0].semitones==2.25);
        CHECK(shifted->clips[0].pitch->edits[1]==instance.edits[1]);
        CHECK(shifted->clips[1]==prepared->clips[1]);
        CHECK(shifted->clips[2].pitch->edits[0]==instance.edits[0]);
        CHECK(shifted->clips[2].pitch->edits[1].semitones==0.75);
        CHECK(grouped.undo()&&*grouped.state().project==*prepared&&!grouped.state().can_undo);
        CHECK(grouped.redo()&&*grouped.state().project==*shifted);
        CHECK(deserialize(serialize(*shifted))==*shifted);
        // The first target is current but the last is stale: no partial
        // publication or history entry is allowed.
        const auto revision=grouped.state().revision;
        rejects([&]{grouped.execute(EditSelectedNotes{{
            {shifted->clips[0],shared,{0}},
            {prepared->clips[2],shared,{1}}},1.0});});
        CHECK(grouped.state().project==shifted&&grouped.state().revision==revision);
        rejects([&]{grouped.execute(EditSelectedNotes{{
            {shifted->clips[0],shared,{0,0}}},1.0});});
        rejects([&]{grouped.execute(EditSelectedNotes{{
            {shifted->clips[0],shared,{0}},
            {shifted->clips[2],shared,{1}}},100.0});});
        CHECK(grouped.state().project==shifted&&grouped.state().revision==revision);
        grouped.execute(EditSelectedNotes{{
            {shifted->clips[0],shared,{0}},
            {shifted->clips[2],shared,{1}}},std::nullopt});
        const auto restored=grouped.state().project;
        CHECK(restored->clips[0].pitch->edits==std::vector<PitchNoteEdit>{instance.edits[1]});
        CHECK(restored->clips[2].pitch->edits==std::vector<PitchNoteEdit>{instance.edits[0]});
        CHECK(restored->clips[1]==prepared->clips[1]);
        CHECK(grouped.undo()&&*grouped.state().project==*shifted);

        auto trimmed=*prepared;trimmed.clips[0].length=100;
        ProjectStore hidden(std::move(trimmed));
        const auto before=hidden.state().project;
        rejects([&]{hidden.execute(EditSelectedNotes{{
            {before->clips[0],shared,{1}}},1.0});});
        CHECK(hidden.state().project==before&&!hidden.state().can_undo);
    }
    auto changed=instance;changed.edits[0].semitones=2;
    store.execute(SetInstance{*session.find(first.id),changed});
    CHECK(store.state().project->clips[1].pitch==instance&&session.find(first.id)->pitch==instance);
    const auto edited=store.state().project;
    rejects([&]{store.execute(SetInstance{*session.find(first.id),instance});});
    CHECK(store.state().project==edited);
    CHECK(store.undo()&&*store.state().project==*prepared);
    CHECK(store.redo()&&*store.state().project==*edited);
    store.execute(MoveAudioClip{first.id,back.id,300});
    CHECK(store.state().project->clips[0].pitch==changed);
    store.execute(TrimAudioClip{first.id,500,1000,2000});
    CHECK(store.state().project->clips[0].pitch==changed);
    CHECK(Session(store.state().project).instances(back.id).size()==3);
    const auto right=new_id();
    store.execute(SplitAudioClip{first.id,750,right});
    const auto split=store.state().project;
    CHECK(split->clips[0].pitch==changed&&split->clips[1].pitch==changed);
    auto right_edit=changed;right_edit.edits[1].semitones=3;
    store.execute(SetInstance{split->clips[1],right_edit});
    CHECK(store.state().project->clips[0].pitch==changed);
    auto copy=store.state().project->clips[1];copy.id=new_id();copy.start=4000;
    store.execute(ImportAudio{{},{copy}});
    CHECK(store.state().project->clips.back().pitch==right_edit);
    store.execute(RemoveAudioClip{right});
    CHECK(!Session(store.state().project).find(right));
    CHECK(store.undo()&&Session(store.state().project).find(right));
    const auto saved=*store.state().project;
    const auto bytes=serialize(saved);
    CHECK(bytes.starts_with("MRS_CORE_SNAPSHOT 44\n")&&deserialize(bytes)==saved);
    auto malformed=saved;malformed.clips[0].pitch->edits[0].end=3000;
    rejects([&]{malformed.validate();});
    malformed=saved;malformed.clips[0].pitch->analysis.source_sha256="bad";
    rejects([&]{malformed.validate();});
    malformed=saved;malformed.clips[0].pitch->edits[0].semitones=std::numeric_limits<double>::quiet_NaN();
    rejects([&]{malformed.validate();});
    store.execute(SetInstance{store.state().project->clips[0],std::nullopt});
    CHECK(!store.state().project->clips[0].pitch&&store.undo());

    Session lifecycle(prepared);
    const auto lifecycle_cache=lifecycle.cache();
    const auto lifecycle_token=lifecycle.stop_token();
    const auto held_clip=lifecycle.find(first.id);
    auto updated=std::make_shared<Project>(*prepared);
    updated->clips.front().start+=10;
    lifecycle.update(updated);
    CHECK(held_clip&&held_clip->start==100&&lifecycle.find(first.id)->start==110&&lifecycle.cache()==lifecycle_cache);
    auto foreign=std::make_shared<Project>(*updated);foreign->id=new_id();
    rejects([&]{lifecycle.update(foreign);});
    lifecycle.close();
    CHECK(lifecycle.closed()&&!lifecycle.find(first.id)&&lifecycle_cache->closed());
    CHECK(lifecycle_token.stop_requested()&&held_clip&&held_clip->start==100);
    CHECK(!lifecycle_cache->find(key));
    rejects([&]{lifecycle_cache->publish(analysis);});
    CHECK(shared->notes.size()==2);

    const auto legacy_freeze=[](TrackKind kind,FreezeMode mode,bool audio){
        Project source;source.id=new_id();
        NativeInsert insert;insert.id=new_id();
        if(kind==TrackKind::instrument){insert.kind=InsertKind::vst3;insert.plugin_path="test.vst3";insert.class_id=std::string(32,'A');insert.component_state={std::byte{0x11}};}
        Track track{new_id(),"Legacy",kind,{}};track.inserts={insert};source.tracks.push_back(track);
        Clip original;original.id=new_id();original.track=track.id;original.name="Original";
        if(audio){original.start=0;original.length=4800;original.source="Audio/original.wav";}
        else original.midi=MidiClip{0,ppq,0,{}};
        source.clips.push_back(original);source.validate();
        Clip rendered{new_id(),track.id,"Freeze",0,4800,0,"Audio/freeze.wav"};
        ProjectStore legacy(source);
        legacy.execute(FreezeInstrument{rendered,{insert},mode});
        return *legacy.state().project;
    };
    const auto schema41=legacy_freeze(TrackKind::instrument,FreezeMode::instrument_only,false);
    const auto schema42=legacy_freeze(TrackKind::instrument,FreezeMode::with_inserts,false);
    const auto schema43=legacy_freeze(TrackKind::audio,FreezeMode::with_inserts,true);
    CHECK(serialize(schema41).starts_with("MRS_CORE_SNAPSHOT 41\n")&&deserialize(serialize(schema41))==schema41);
    CHECK(serialize(schema42).starts_with("MRS_CORE_SNAPSHOT 42\n")&&deserialize(serialize(schema42))==schema42);
    CHECK(serialize(schema43).starts_with("MRS_CORE_SNAPSHOT 43\n")&&deserialize(serialize(schema43))==schema43);
}

void marker_colors(){
    auto p=mrs::demo_project();p.markers.front().color=0xAD5677;CHECK(mrs::deserialize(mrs::serialize(p))==p);
    auto bad=p;bad.markers.front().color=0x1000000;rejects([&]{bad.validate();});
    p.markers.front().color.reset();auto legacy=without_marker_colors(mrs::serialize(p));legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 20").size(),"MRS_CORE_SNAPSHOT 19");CHECK(mrs::deserialize(without_stretch_modes(legacy))==p);
}
void instrument_freeze_model(){
    using namespace mrs;
    Project source;source.id=new_id();
    NativeInsert synth;synth.id=new_id();synth.kind=InsertKind::vst3;synth.plugin_path="test.vst3";
    synth.class_id=std::string(32,'A');synth.component_state={std::byte{0x11}};
    NativeInsert gain;gain.id=new_id();gain.gain=.75f;
    Track track{new_id(),"Keys",TrackKind::instrument,{}};track.inserts={synth,gain};
    track.mix.pan=.25f;source.tracks.push_back(track);
    Clip midi;midi.id=new_id();midi.track=track.id;midi.name="Original";
    midi.midi=MidiClip{ppq,2*ppq,ppq/2,{{new_id(),ppq/2,ppq,64,84,2}},{{new_id(),ppq/2,2,2,64,127}}};
    Clip other=midi;other.id=new_id();other.midi->notes[0].id=new_id();other.midi->events[0].id=new_id();other.midi->start+=3*ppq;other.muted=true;
    source.clips={midi,other};
    Clip printed{new_id(),track.id,"Freeze",24000,144000,0,"Audio/freeze.wav"};
    ProjectStore store(source);
    store.execute(FreezeInstrument{printed,{synth}});
    const auto frozen=*store.state().project;
    CHECK(frozen.tracks.front().inserts==std::vector<NativeInsert>{gain});
    CHECK(frozen.tracks.front().mix==track.mix&&frozen.clips==std::vector<Clip>{printed});
    CHECK(frozen.freeze_for(track.id)->originals==source.clips);
    CHECK(deserialize(serialize(frozen))==frozen);
    CHECK(store.undo()&&*store.state().project==source);
    CHECK(store.redo()&&*store.state().project==frozen);
    auto moved=frozen;moved.clips.front().start+=1;rejects([&]{moved.validate();});
    auto deleted=frozen;deleted.clips.clear();rejects([&]{deleted.validate();});
    ProjectStore reopened(deserialize(serialize(frozen)));
    reopened.execute(UnfreezeInstrument{track.id});
    CHECK(*reopened.state().project==source);
    CHECK(reopened.undo()&&*reopened.state().project==frozen);
}
void instrument_freeze_model_with_inserts(){
    using namespace mrs;
    Project source;source.id=new_id();
    NativeInsert synth;synth.id=new_id();synth.kind=InsertKind::vst3;synth.plugin_path="test.vst3";
    synth.class_id=std::string(32,'A');synth.component_state={std::byte{0x21}};
    NativeInsert gain;gain.id=new_id();gain.gain=.75f;
    NativeInsert eq;eq.id=new_id();eq.kind=InsertKind::eq;eq.gain=3;
    Track track{new_id(),"Pad",TrackKind::instrument,{}};track.inserts={synth,gain,eq};
    track.mix.pan=-.5f;source.tracks.push_back(track);
    Clip midi;midi.id=new_id();midi.track=track.id;midi.name="Original";
    midi.midi=MidiClip{ppq,2*ppq,ppq/2,{{new_id(),ppq/2,ppq,60,90,2}},{{new_id(),ppq/2,2,2,60,110}}};
    source.clips={midi};source.validate();
    Clip printed{new_id(),track.id,"Freeze",24000,144000,0,"Audio/freeze-chain.wav"};
    ProjectStore store(source);
    store.execute(FreezeInstrument{printed,{synth,gain,eq},FreezeMode::with_inserts});
    const auto frozen=*store.state().project;
    CHECK(frozen.tracks.front().inserts.empty());
    const auto* record=frozen.freeze_for(track.id);
    CHECK(record&&record->mode==FreezeMode::with_inserts&&record->inserts==source.tracks.front().inserts);
    CHECK(frozen.clips==std::vector<Clip>{printed}&&frozen.tracks.front().mix==track.mix);
    CHECK(deserialize(serialize(frozen))==frozen);
    // The baked chain may not keep a live copy; that would process the track twice.
    NativeInsert extra;extra.id=new_id();
    auto doubled=frozen;doubled.tracks.front().inserts={extra};rejects([&]{doubled.validate();});
    auto dropped=frozen;dropped.instrument_freezes.front().inserts.pop_back();dropped.instrument_freezes.front().mode=FreezeMode::instrument_only;rejects([&]{dropped.validate();});
    CHECK(store.undo()&&*store.state().project==source);
    CHECK(store.redo()&&*store.state().project==frozen);
    ProjectStore reopened(deserialize(serialize(frozen)));
    reopened.execute(UnfreezeInstrument{track.id});
    CHECK(*reopened.state().project==source);
    CHECK(reopened.undo()&&*reopened.state().project==frozen);
    // A chain that no longer matches the live track is rejected before any change.
    rejects([&]{ProjectStore s(source);s.execute(FreezeInstrument{printed,{gain},FreezeMode::with_inserts});});
    rejects([&]{ProjectStore s(source);s.execute(FreezeInstrument{printed,{synth,gain},FreezeMode::instrument_only});});
}
void group_freeze_model(){
    using namespace mrs;
    Project source;source.id=new_id();
    NativeInsert gain_a;gain_a.id=new_id();gain_a.gain=.5f;
    NativeInsert gain_b;gain_b.id=new_id();gain_b.gain=.4f;
    Track a{new_id(),"Audio A",TrackKind::audio,{}};a.inserts={gain_a};
    Track b{new_id(),"Audio B",TrackKind::audio,{}};b.inserts={gain_b};
    source.tracks={a,b};
    Clip ca{new_id(),a.id,"A",0,4800,0,"Audio/a.wav"};
    Clip cb{new_id(),b.id,"B",0,4800,0,"Audio/b.wav"};
    source.clips={ca,cb};source.validate();
    Clip pa{new_id(),a.id,"Freeze",0,4800,0,"Audio/fa.wav"};
    Clip pb{new_id(),b.id,"Freeze",0,4800,0,"Audio/fb.wav"};
    NativeInsert baked_a=gain_a;baked_a.gain=.75f;
    NativeInsert baked_b=gain_b;baked_b.gain=.25f;
    const auto steps=std::vector<FreezeInstrument>{
        FreezeInstrument{pa,{baked_a},FreezeMode::with_inserts},
        FreezeInstrument{pb,{baked_b},FreezeMode::with_inserts}};
    ProjectStore store(source);
    store.execute(FreezeTracks{steps});
    CHECK(store.state().command=="Freeze selected tracks");
    const auto frozen=*store.state().project;
    CHECK(frozen.freeze_for(a.id)&&frozen.freeze_for(b.id));
    CHECK(frozen.tracks[0].inserts.empty()&&frozen.tracks[1].inserts.empty());
    CHECK(frozen.clips==std::vector<Clip>{pa,pb});
    CHECK(deserialize(serialize(frozen))==frozen);
    // One Undo restores both tracks: original clips plus the live captured chains.
    CHECK(store.undo());
    const auto undone=*store.state().project;
    CHECK(undone.instrument_freezes.empty()&&undone.clips==source.clips);
    CHECK(undone.tracks[0].inserts[0].gain==.75f&&undone.tracks[1].inserts[0].gain==.25f);
    CHECK(store.redo()&&*store.state().project==frozen);
    ProjectStore reopened(deserialize(serialize(frozen)));
    reopened.execute(UnfreezeInstrument{a.id});
    reopened.execute(UnfreezeInstrument{b.id});
    CHECK(reopened.state().project->clips==source.clips&&reopened.state().project->instrument_freezes.empty());
    // A batch may not freeze the same track twice or an already frozen one.
    rejects([&]{ProjectStore s(source);s.execute(FreezeTracks{{FreezeInstrument{pa,{baked_a},FreezeMode::with_inserts},
        FreezeInstrument{pa,{baked_b},FreezeMode::with_inserts}}});});
}
void inserts() {
    marker_colors();
    instrument_freeze_model();
    instrument_freeze_model_with_inserts();
    group_freeze_model();
    using namespace mrs;
    auto p=demo_project(); const auto track=p.tracks.front().id; ProjectStore store{p};
    NativeInsert gain{};gain.id=new_id();gain.gain=.5f;
    NativeInsert eq{};eq.id=new_id();eq.kind=InsertKind::eq;eq.gain=6;eq.frequency=1000;eq.q=1;
    NativeInsert highpass{};highpass.id=new_id();highpass.kind=InsertKind::highpass;
    store.execute(SetInserts{track,{gain,eq}}); store.execute(SetInserts{std::nullopt,{highpass}});
    const auto saved=*store.state().project; CHECK(deserialize(serialize(saved)) == saved);
    CHECK(store.undo() && store.state().project->master_inserts.empty()); CHECK(store.undo() && *store.state().project == p);
    CHECK(store.redo() && store.redo() && *store.state().project == saved);
    auto named=gain;named.preset_name="Keys/Тёплый звук";store.execute(SetInserts{track,{named,eq}});
    CHECK(deserialize(serialize(*store.state().project))==*store.state().project);
    CHECK(store.undo()&&*store.state().project==saved);CHECK(store.redo()&&store.state().project->tracks.front().inserts.front().preset_name==named.preset_name);CHECK(store.undo());
    auto old14=without_fx_roles(serialize(saved));for(auto at=old14.find("PRESET_NAME ");at!=std::string::npos;at=old14.find("PRESET_NAME ")){auto end=old14.find('\n',at);old14.erase(at,end-at+1);}
    old14.replace(0,std::string("MRS_CORE_SNAPSHOT 15").size(),"MRS_CORE_SNAPSHOT 14");CHECK(deserialize(old14)==saved);
    auto invalidLabel=gain;invalidLabel.preset_name=std::string(1025,'x');rejects([&]{store.execute(SetInserts{track,{invalidLabel}});});
    auto invalid=gain; invalid.gain=5; rejects([&] { store.execute(SetInserts{track,{invalid}}); });
    invalid=eq; invalid.frequency=0; rejects([&] { store.execute(SetInserts{track,{invalid}}); });
    rejects([&] { store.execute(SetInserts{track,{gain,gain}}); });
    rejects([&] { store.execute(SetInserts{Id{"absent"},{gain}}); });
    CHECK(*store.state().project == saved);
    NativeInsert reverb;reverb.id=new_id();reverb.kind=InsertKind::reverb;
    CHECK(reverb.reverb.mix==.25f);store.execute(SetInserts{track,{reverb}});
    CHECK(deserialize(serialize(*store.state().project))==*store.state().project);
    auto legacyReverb=without_fx_roles(serialize(*store.state().project));legacyReverb.replace(0,legacyReverb.find('\n'),"MRS_CORE_SNAPSHOT 16");
    const auto stateAt=legacyReverb.find("REVERB 2 "),lineEnd=legacyReverb.find('\n',stateAt);legacyReverb.erase(lineEnd-6,6); // default " 0 -90"
    legacyReverb.replace(stateAt,std::string("REVERB 2").size(),"REVERB 1");
    CHECK(deserialize(legacyReverb)==*store.state().project); // legacy gate disabled, default threshold
    auto& r=reverb.reverb;r.name="Зал / True Stereo";r.pre_delay=199.5f;r.tone=-5.5f;r.mix=1;
    r.gate_enabled=true;r.gate_threshold=-75.3f;
    r.first={"Halls/Зал L.wav","D:/IR/Halls/Зал L.wav","fnv1a64:0123456789abcdef",256};r.second={"Halls/Зал R.wav","D:/IR/Halls/Зал R.wav","fnv1a64:fedcba9876543210",256};r.sample_rate=48000;r.channels=4;r.frames=16;
    reverb.bypass=true;store.execute(SetInserts{track,{reverb}});CHECK(deserialize(serialize(*store.state().project))==*store.state().project);
    auto invalidGate=serialize(*store.state().project);const auto gateEnd=invalidGate.find('\n',invalidGate.find("REVERB 2 ")),thresholdAt=invalidGate.rfind(' ',gateEnd),enableAt=invalidGate.rfind(' ',thresholdAt-1);invalidGate[enableAt+1]='2';rejects([&]{deserialize(invalidGate);});
    CHECK(store.undo()&&store.state().project->tracks.front().inserts.front().reverb.name.empty());CHECK(store.redo());
    auto badReverb=reverb;badReverb.reverb.tone=7;rejects([&]{badReverb.validate();});badReverb=reverb;badReverb.reverb.first.digest="wrong";rejects([&]{badReverb.validate();});
    badReverb=reverb;badReverb.reverb.gate_threshold=-59;rejects([&]{badReverb.validate();});
    CHECK(store.undo());CHECK(store.undo());CHECK(*store.state().project==saved);
    p.tracks.push_back({new_id(),"MIDI",TrackKind::midi,{}}); ProjectStore midi{p}; rejects([&] { midi.execute(SetInserts{p.tracks.back().id,{gain}}); });
    std::vector<NativeInsert> excess; for (int n=0;n<9;++n){NativeInsert insert{};insert.id=new_id();excess.push_back(insert);} rejects([&] { store.execute(SetInserts{track,excess}); });
    auto legacy=without_midi_outputs(serialize(demo_project())); const std::string clipMidi="MIDI 0\nMIDIEVENTS 0\n";for(auto pos=legacy.find(clipMidi);pos!=std::string::npos;pos=legacy.find(clipMidi))legacy.erase(pos,clipMidi.size()); const std::string midiLine="\"\" -1 1\n";for(auto pos=legacy.find(midiLine);pos!=std::string::npos;pos=legacy.find(midiLine))legacy.erase(pos,midiLine.size()); legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 14").size(),"MRS_CORE_SNAPSHOT 7");
    const std::string line="INSERTS 0\n"; for (auto pos=legacy.find(line);pos!=std::string::npos;pos=legacy.find(line)) legacy.erase(pos,line.size());
    CHECK(deserialize(without_stretch_modes(legacy)) == demo_project());
    auto v9project=demo_project();NativeInsert channel;channel.id=new_id();channel.kind=InsertKind::channel_eq;channel.bands[2].gain=4;v9project.tracks.front().inserts={channel};auto v9=without_midi_outputs(serialize(v9project));for(auto pos=v9.find(clipMidi);pos!=std::string::npos;pos=v9.find(clipMidi))v9.erase(pos,clipMidi.size());for(auto pos=v9.find(midiLine);pos!=std::string::npos;pos=v9.find(midiLine))v9.erase(pos,midiLine.size());v9.replace(0,std::string("MRS_CORE_SNAPSHOT 14").size(),"MRS_CORE_SNAPSHOT 9");const std::string irline="\"\" 48000 1 1 20 20000 0 0\n";for(auto pos=v9.find(irline);pos!=std::string::npos;pos=v9.find(irline))v9.erase(pos,irline.size());CHECK(deserialize(v9)==v9project);

}

void inputs() {
    using namespace mrs;
    auto p=demo_project(); const auto id=p.tracks.front().id; ProjectStore store{p};
    store.execute(SetTrackInput{id,4,true}); store.execute(SetTrackMonitoring{id,true});
    CHECK(store.state().project->tracks.front().input_stereo && store.state().project->tracks.front().input_monitor);
    CHECK(deserialize(serialize(*store.state().project)) == *store.state().project);
    CHECK(store.undo() && !store.state().project->tracks.front().input_monitor);
    CHECK(store.redo() && store.state().project->tracks.front().input_monitor);
    CHECK(store.undo() && store.undo() && *store.state().project == p);
    const auto before=*store.state().project;
    rejects([&] { store.execute(SetTrackInput{id,63,true}); });
    rejects([&] { store.execute(SetTrackInput{id,-2,true}); });
    rejects([&] { store.execute(SetTrackMonitoring{Id{"missing"},true}); });
    CHECK(*store.state().project == before);
    p.tracks.push_back({{"bus"},"Bus",TrackKind::bus,{}}); ProjectStore buses{p};
    rejects([&] { buses.execute(SetTrackMonitoring{Id{"bus"},true}); });
    rejects([&] { buses.execute(SetTrackInput{Id{"bus"},0,true}); });
}

void hardware() {
    using namespace mrs;
    auto p = demo_project(); const auto id = p.tracks.front().id;
    p.tracks.push_back({{"cue"},"Cue",TrackKind::bus,{}}); ProjectStore store{p};
    store.execute(SetTrackOutput{id,Id{"cue"}}); store.execute(SetHardwareOutput{Id{"cue"},{4,5}});
    store.execute(SetHardwareOutput{std::nullopt,{2,3}});
    CHECK(deserialize(serialize(*store.state().project)) == *store.state().project);
    store.execute(RemoveTrack{Id{"cue"}}); CHECK(store.state().project->tracks.front().hardware_outputs == std::vector<int>{4,5});
    CHECK(store.undo() && store.state().project->tracks.front().output == Id{"cue"});
    store.execute(SetHardwareOutput{id,{7}}); CHECK(!store.state().project->tracks.front().output);
    CHECK(store.undo() && store.state().project->tracks.front().hardware_outputs.empty()); CHECK(store.redo());
    const auto before = store.state();
    rejects([&] { store.execute(SetHardwareOutput{id,{1,1}}); });
    rejects([&] { store.execute(SetHardwareOutput{id,{-1}}); });
    rejects([&] { store.execute(SetHardwareOutput{std::nullopt,{64}}); });
    rejects([&] { store.execute(SetHardwareOutput{id,{0,1,2}}); });
    rejects([&] { store.execute(SetHardwareOutput{Id{"missing"},{0}}); });
    CHECK(store.state().revision == before.revision);
    store.execute(SetTrackOutput{id,Id{"cue"}}); CHECK(store.state().project->tracks.front().hardware_outputs.empty());
    const std::string old = "MRS_CORE_SNAPSHOT 5\nPROJECT \"old\" \"Old\" \"\" 48000\nTEMPOS 1\n0 120\nMETERS 1\n1 4 4\nFOLDERS 0\nTRACKS 1\n\"a\" \"Audio\" 0 \"\"\n1 0 0 0\n\"\"\n-2 0\nCLIPS 0\nMARKERS 0\nCHORDS 0\nSECTIONS 0\nMASTER 1\nEND\n";
    const auto migrated = deserialize(old); CHECK(migrated.master_outputs.empty() && migrated.tracks.front().hardware_outputs.empty());
}
void sends() {
    using namespace mrs;
    auto p = demo_project(); const auto id = p.tracks.front().id;
    p.tracks.push_back({{"r1"},"Return 1",TrackKind::bus,{}});
    p.tracks.push_back({{"r2"},"Return 2",TrackKind::bus,{}});
    ProjectStore store{p};
    store.execute(SetTrackSends{id,{{{"r1"},0.5f,true},{{"r2"},0.25f,false}}});
    store.execute(SetTrackInput{id,3});
    const auto saved = *store.state().project;
    CHECK(deserialize(serialize(saved)) == saved);
    auto disabled=saved;disabled.tracks.front().sends[1].bypass=true;
    CHECK(deserialize(serialize(disabled))==disabled);
    auto invalidBypass=serialize(saved);const auto sendLine=invalidBypass.find("\"r2\" 0.25 0 0\n");CHECK(sendLine!=std::string::npos);
    invalidBypass.replace(sendLine,std::string("\"r2\" 0.25 0 0\n").size(),"\"r2\" 0.25 0 2\n");rejects([&]{deserialize(invalidBypass);});
    auto legacy=without_marker_colors(serialize(saved));legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 19").size(),"MRS_CORE_SNAPSHOT 17");
    for(const auto& send:saved.tracks.front().sends){const auto prefix="\""+send.bus.value+"\" ";const auto at=legacy.find(prefix),end=legacy.find('\n',at);CHECK(at!=std::string::npos);legacy.erase(end-2,2);}
    for(auto at=legacy.find("FX_ROLE ");at!=std::string::npos;at=legacy.find("FX_ROLE "))legacy.erase(at,legacy.find('\n',at)-at+1);
    CHECK(deserialize(without_stretch_modes(legacy))==saved); // all old sends remain enabled
    store.execute(SetTrackOutput{Id{"r1"},Id{"r2"}});
    const auto before = store.state();
    rejects([&] { store.execute(SetTrackSends{Id{"r2"},{{{"r1"},0,false}}}); });
    rejects([&] { store.execute(SetTrackSends{id,{{{"r1"},1,false},{{"r1"},1,true}}}); });
    rejects([&] { store.execute(SetTrackSends{id,{{id,1,false}}}); });
    rejects([&] { store.execute(SetTrackSends{id,{{{"absent"},1,false}}}); });
    rejects([&] { store.execute(SetTrackSends{id,{{{"r1"},-1,false}}}); });
    rejects([&] { store.execute(SetTrackInput{Id{"r1"},0}); });
    CHECK(store.state().revision == before.revision && store.state().project == before.project);
    store.execute(RemoveTrack{Id{"r1"}});
    CHECK(store.state().project->tracks.front().sends.size() == 1);
    CHECK(store.undo() && store.state().project->tracks.front().sends.size() == 2);
    auto bytes = serialize(saved); CHECK(bytes.starts_with("MRS_CORE_SNAPSHOT 32\n")); // no separation records: preserve existing wire compatibility
    const std::string old = "MRS_CORE_SNAPSHOT 4\nPROJECT \"old\" \"Old\" \"\" 48000\nTEMPOS 1\n0 120\nMETERS 1\n1 4 4\nFOLDERS 0\nTRACKS 1\n\"a\" \"Audio\" 0 \"\"\n1 0 0 0\n\"\"\nCLIPS 0\nMARKERS 0\nCHORDS 0\nSECTIONS 0\nMASTER 1\nEND\n";
    const auto migrated = deserialize(old); CHECK(migrated.tracks.front().sends.empty() && migrated.tracks.front().input == -2);
}
void buses() {
    using namespace mrs;
    auto p = demo_project();
    const auto track = p.tracks.front().id;
    p.tracks.push_back({{"sub"},"Subgroup",TrackKind::bus,{}});
    p.tracks.push_back({{"sum"},"Sum",TrackKind::bus,{}});
    ProjectStore store{p};
    store.execute(SetTrackOutput{track,Id{"sub"}});
    store.execute(SetTrackOutput{Id{"sub"},Id{"sum"}});
    const auto before = store.state();
    rejects([&] { store.execute(SetTrackOutput{Id{"sum"},Id{"sub"}}); });
    rejects([&] { store.execute(SetTrackOutput{Id{"sub"},Id{"sub"}}); });
    rejects([&] { store.execute(SetTrackOutput{track,Id{"absent"}}); });
    rejects([&] { store.execute(SetTrackOutput{Id{"sub"},track}); });
    CHECK(store.state().revision == before.revision && store.state().project == before.project);
    store.execute(SetTrackMix{Id{"sub"},{0.5f,-0.5f,true,true}});
    CHECK(deserialize(serialize(*store.state().project)) == *store.state().project);
    const auto routed = *store.state().project;
    store.execute(RemoveTrack{Id{"sub"}});
    CHECK(store.state().project->tracks.front().output == Id{"sum"});
    CHECK(store.undo() && *store.state().project == routed);
    auto bad = routed; bad.clips.front().track = {"sub"}; rejects([&] { bad.validate(); });
    const std::string v3 = "MRS_CORE_SNAPSHOT 3\nPROJECT \"old\" \"Old\" \"\" 48000\nTEMPOS 1\n0 120\nMETERS 1\n1 4 4\nFOLDERS 0\nTRACKS 1\n\"a\" \"Audio\" 0 \"\"\n0.5 -0.25 1 0\nCLIPS 0\nMARKERS 0\nCHORDS 0\nSECTIONS 0\nMASTER 0.75\nEND\n";
    const auto migrated = deserialize(v3);
    CHECK(!migrated.tracks.front().output && migrated.tracks.front().mix.gain == 0.5f && migrated.master_gain == 0.75f);
}
void model() {
    auto p = mrs::demo_project();
    p.validate();
    CHECK(p.version == mrs::schema_version && p.tracks.size() == 4 && p.clips.size() == 2);
    CHECK(p.tracks.front().folder == mrs::Id{"folder-rhythm"});
    CHECK(mrs::new_id() != mrs::new_id());
    invalid_project([](auto& q) { q.id.value.clear(); });
    invalid_project([](auto& q) { q.version = 99; });
    invalid_project([](auto& q) { q.sample_rate = 0; });
    invalid_project([](auto& q) { q.tracks[1].id = q.tracks[0].id; });
    invalid_project([](auto& q) { q.markers[0].id = q.id; });
    invalid_project([](auto& q) { q.folders[0].parent = q.folders[0].id; });
    invalid_project([](auto& q) {
        q.folders.push_back({{"folder-child"}, "Child", q.folders[0].id});
        q.folders[0].parent = mrs::Id{"folder-child"};
    });
    invalid_project([](auto& q) { q.folders[0].parent = mrs::Id{"missing"}; });
    invalid_project([](auto& q) { q.tracks[0].folder = mrs::Id{"missing"}; });
    invalid_project([](auto& q) { q.clips[0].track = {"missing"}; });
    invalid_project([](auto& q) { q.clips[0].start = -1; });
    invalid_project([](auto& q) { q.clips[0].length = 0; });
    invalid_project([](auto& q) { q.clips[0].start = mrs::max_sample; });
    invalid_project([](auto& q) { q.clips[0].source_offset = mrs::max_sample; });
    invalid_project([](auto& q) { q.markers[0].tick = -1; });
    invalid_project([](auto& q) { q.tracks[0].kind = static_cast<mrs::TrackKind>(9); });
    invalid_project([](auto& q) { q.markers[0].kind = static_cast<mrs::MarkerKind>(9); });
    invalid_project([](auto& q) { q.time.tempos.clear(); });
    invalid_project([](auto& q) { q.time.tempos[0].tick = 1; });
    invalid_project([](auto& q) { q.time.tempos[1].tick = 0; });
    invalid_project([](auto& q) { q.time.tempos[0].bpm = 0; });
    invalid_project([](auto& q) { q.time.tempos[0].bpm = std::numeric_limits<double>::quiet_NaN(); });
    invalid_project([](auto& q) { q.time.tempos[0].bpm = std::numeric_limits<double>::infinity(); });
    invalid_project([](auto& q) { q.time.meters[0].bar = 2; });
    invalid_project([](auto& q) { q.time.meters[1].bar = 1; });
    invalid_project([](auto& q) { q.time.meters[0].denominator = 3; });
    invalid_project([](auto& q) { q.time.meters[0].numerator = 0; });
    p.folders.push_back({{"folder-child"}, "Child", p.folders[0].id});
    p.tracks[1].folder = mrs::Id{"folder-child"};
    p.validate();
    CHECK(p.folders.size() == 2);
}
void timeline() {
    mrs::TimeMap map;
    map.tempos = {{0, 120}, {4 * mrs::ppq, 60}};
    map.meters = {{1, 4, 4}, {3, 3, 4}, {5, 6, 8}};
    const mrs::Timeline time{map, 48000};
    CHECK(time.to_samples(0) == 0);
    CHECK(time.to_samples(mrs::ppq) == 24000);
    CHECK(time.to_samples(4 * mrs::ppq) == 96000);
    CHECK(time.to_samples(5 * mrs::ppq) == 144000);
    CHECK(time.to_ticks(96000) == 4 * mrs::ppq);
    CHECK(time.to_ticks(144000) == 5 * mrs::ppq);
    CHECK(time.musical_position(8 * mrs::ppq) == mrs::MusicalPosition{3, 1, 0});
    CHECK(time.musical_position(14 * mrs::ppq) == mrs::MusicalPosition{5, 1, 0});
    CHECK(time.to_ticks({5, 6, 0}) == 14 * mrs::ppq + 5 * mrs::ppq / 2);
    CHECK(time.to_ticks({5, 2, 20}) == 14 * mrs::ppq + mrs::ppq / 2 + 20);
    for (mrs::Tick tick = 0; tick < 20000; tick += 17) {
        CHECK(time.to_ticks(time.to_samples(tick)) == tick);
        CHECK(time.to_ticks(time.musical_position(tick)) == tick);
    }
    for (const auto rate : {44100U, 48000U, 96000U}) {
        mrs::TimeMap fractional;
        fractional.tempos = {{0, 112.25}, {1234, 137.125}, {5678, 92.75}};
        const mrs::Timeline variable{fractional, rate};
        for (const auto tick : {0LL, 1LL, 1233LL, 1234LL, 1235LL, 5678LL, 1000000LL})
            CHECK(variable.to_ticks(variable.to_samples(tick)) == tick);
    }
    mrs::TimeMap narrow;
    narrow.meters = {{1, 1, 64}};
    const mrs::Timeline narrow_time{narrow, 48000};
    CHECK(narrow_time.to_ticks(narrow_time.musical_position(mrs::max_tick)) == mrs::max_tick);
    rejects([&] { (void)time.to_samples(-1); });
    rejects([&] { (void)time.to_ticks(mrs::Sample{-1}); });
    rejects([&] { (void)time.to_ticks(mrs::MusicalPosition{0, 1, 0}); });
    rejects([&] { (void)time.to_ticks(mrs::MusicalPosition{3, 4, 0}); });
    rejects([&] { (void)time.to_ticks(mrs::MusicalPosition{5, 1, 480}); });
    rejects([&] { (void)time.to_samples(mrs::max_tick + 1); });
    rejects([] { (void)mrs::Timeline{mrs::TimeMap{}, 0}; });
}
void transport() {
    mrs::MockTransport transport{mrs::Timeline{mrs::TimeMap{}, 48000}};
    std::vector<mrs::TransportState> states;
    auto connection = transport.subscribe([&](const auto& s) { states.push_back(s); });
    CHECK(transport.state().playback == mrs::PlaybackState::stopped);
    transport.advance(48000);
    CHECK(states.empty());
    transport.play();
    transport.play(); // idempotent, no duplicate events
    CHECK(states.size() == 1);
    transport.advance(48000);
    CHECK(transport.state().sample == 48000);
    CHECK(transport.state().musical == mrs::MusicalPosition{1, 3, 0});
    transport.pause();
    transport.advance(48000);
    CHECK(transport.state().sample == 48000);
    transport.seek(96000);
    CHECK(transport.state().playback == mrs::PlaybackState::paused);
    transport.play();
    transport.stop();
    CHECK(transport.state().sample == 0);
    transport.set_loop(mrs::LoopRange{100, 200});
    transport.seek(150);
    transport.play();
    transport.advance(50); // exact exclusive boundary
    CHECK(transport.state().sample == 100);
    transport.advance(275); // retain multi-loop overshoot
    CHECK(transport.state().sample == 175);
    transport.seek(0); // before loop, preserve intro
    transport.advance(199);
    CHECK(transport.state().sample == 199);
    transport.advance(1);
    CHECK(transport.state().sample == 100);
    transport.seek(250);
    transport.advance(25);
    CHECK(transport.state().sample == 175);
    transport.set_loop(std::nullopt);
    transport.advance(50);
    CHECK(transport.state().sample == 225);
    const auto before = transport.state();
    const auto events = states.size();
    rejects([&] { transport.seek(-1); });
    rejects([&] { transport.set_loop(mrs::LoopRange{200, 100}); });
    rejects([&] { transport.set_loop(mrs::LoopRange{100, 100}); });
    rejects([&] { transport.advance(-1); });
    CHECK(transport.state() == before && states.size() == events);
    connection.disconnect();
    transport.stop();
    CHECK(states.size() == events);
    mrs::Signal<int> signal;
    std::vector<int> first, second;
    auto one = signal.subscribe([&](int value) { first.push_back(value); if (value == 1) signal.publish(2); });
    auto two = signal.subscribe([&](int value) { second.push_back(value); });
    auto bad = signal.subscribe([](int) { throw std::runtime_error("observer"); });
    signal.publish(1);
    CHECK(first == std::vector<int>({1, 2}) && second == first);
    CHECK(signal.observer_errors() == 2);
    two.disconnect();
    signal.publish(3);
    CHECK(second.size() == 2);
    mrs::Connection surviving;
    {
        mrs::Signal<int> temporary;
        surviving = temporary.subscribe([](int) {});
    }
    surviving.disconnect(); // safe after service destruction
}
struct FailingCommand final : mrs::ICommand {
    std::string_view name() const override { return "Fail"; }
    void apply(mrs::Project& p) const override {
        p.title = "partial mutation";
        throw std::runtime_error("rejected");
    }
};
struct ReentrantCommand final : mrs::ICommand {
    mrs::IProjectStore& store;
    explicit ReentrantCommand(mrs::IProjectStore& s) : store(s) {}
    std::string_view name() const override { return "Reentrant"; }
    void apply(mrs::Project&) const override { (void)store.undo(); }
};
void remove_tracks() {
    using namespace mrs;
    auto p=demo_project();p.tracks.resize(1);p.clips.resize(1);const auto kept=p.tracks.front().id;
    p.tracks.push_back({{"sub"},"Sub",TrackKind::bus,{}});
    p.tracks.push_back({{"sum"},"Sum",TrackKind::bus,{}});
    p.tracks.push_back({{"discard"},"Discard",TrackKind::audio,{}});
    p.tracks.front().output=Id{"sub"};p.tracks.front().hardware_outputs.clear();
    p.tracks[1].output=Id{"sum"};p.tracks[1].hardware_outputs.clear();p.tracks[2].hardware_outputs={4,5};
    p.tracks.front().sends={{{"sub"},.5f,false},{{"sum"},.25f,false}};
    auto clip=p.clips.front();clip.id={"discard-clip"};clip.track={"discard"};p.clips.push_back(clip);p.validate();
    ProjectStore store{p};const auto revision=store.state().revision;
    store.execute(RemoveTracks{{Id{"sub"},Id{"sum"},Id{"discard"}}});
    const auto removed=*store.state().project;
    CHECK(store.state().revision==revision+1&&removed.tracks.size()==1&&removed.tracks.front().id==kept);
    CHECK(!removed.tracks.front().output&&removed.tracks.front().hardware_outputs==std::vector<int>({4,5})&&removed.tracks.front().sends.empty());
    CHECK(removed.clips.size()==p.clips.size()-1&&deserialize(serialize(removed))==removed);
    CHECK(store.undo()&&*store.state().project==p);CHECK(store.redo()&&*store.state().project==removed);
    auto reverse=p;RemoveTracks{{Id{"discard"},Id{"sum"},Id{"sub"}}}.apply(reverse);CHECK(reverse==removed);
    for(const auto& ids:std::vector<std::vector<Id>>{{},{kept,kept},{kept,Id{"missing"}}}){
        const auto before=store.state();rejects([&]{store.execute(RemoveTracks{ids});});CHECK(store.state().revision==before.revision&&store.state().project==before.project);
        auto direct=removed;rejects([&]{RemoveTracks{ids}.apply(direct);});CHECK(direct==removed);
    }
    store.execute(RemoveTracks{{kept}});CHECK(store.state().project->tracks.empty()&&store.state().project->clips.empty());
    CHECK(store.undo()&&*store.state().project==removed);
}
void commands() {
    mrs::ProjectStore store{mrs::demo_project()};
    std::vector<mrs::ProjectState> events;
    auto connection = store.subscribe([&](const auto& s) { events.push_back(s); });
    const auto original = store.state().project;
    CHECK(!store.undo() && !store.redo());
    store.execute(mrs::RenameTrack{{"track-guitar"}, "Lead"});
    CHECK(store.state().revision == 1 && store.state().can_undo);
    CHECK(original->tracks.back().name == "Guitar"); // snapshot is immutable
    CHECK(store.state().project->tracks.back().id == original->tracks.back().id);
    CHECK(store.undo() && store.state().project == original);
    CHECK(store.state().revision == 2 && store.state().can_redo);
    const auto before = store.state();
    rejects([&] { store.execute(FailingCommand{}); });
    rejects([&] { store.execute(mrs::RenameTrack{{"absent"}, "Lead"}); });
    rejects([&] { store.execute(mrs::AddTrack{{{"track-guitar"}, "Duplicate", mrs::TrackKind::audio, std::nullopt}}); });
    rejects([&] { store.execute(ReentrantCommand{store}); });
    CHECK(store.state().project == before.project && store.state().revision == before.revision);
    CHECK(store.state().can_redo && events.size() == 2);
    store.execute(mrs::RenameTrack{{"track-guitar"}, "Guitar"}); // no-op preserves redo
    CHECK(store.state().revision == 2 && store.state().can_redo);
    CHECK(store.redo() && store.state().project->tracks.back().name == "Lead");
    CHECK(store.undo());
    store.execute(mrs::RenameTrack{{"track-guitar"}, "New branch"});
    CHECK(!store.redo() && !store.state().can_redo);
    store.execute(mrs::AddTrack{{{"track-vocal"}, "Vocal", mrs::TrackKind::audio, std::nullopt}});
    CHECK(store.state().project->tracks.size() == 5);
    CHECK(store.undo() && store.state().project->tracks.size() == 4);
    CHECK(store.redo() && store.state().project->tracks.back().id == mrs::Id{"track-vocal"});
    mrs::ProjectStore bounded{mrs::demo_project(), 2};
    for (const auto name : {"A", "B", "C"}) bounded.execute(mrs::RenameTrack{{"track-guitar"}, name});
    CHECK(bounded.undo() && bounded.undo() && !bounded.undo());
    CHECK(bounded.state().project->tracks.back().name == "A");
    CHECK(bounded.redo() && bounded.redo() && !bounded.redo());
    rejects([] { (void)mrs::ProjectStore{mrs::demo_project(), 0}; });
    auto observer = store.subscribe([](const auto&) { throw std::runtime_error("UI"); });
    store.execute(mrs::RenameTrack{{"track-guitar"}, "Still committed"});
    CHECK(store.state().project->tracks[3].name == "Still committed");
}
void track_folders(){
    using namespace mrs;auto p=demo_project();const auto drums=p.tracks[0].id,bass=p.tracks[1].id,guitar=p.tracks[3].id;ProjectStore store(p);
    Folder group;group.id=new_id();group.name="Drum group";store.execute(CreateTrackFolder{group,{drums,bass}});
    CHECK(store.state().project->tracks[0].folder==group.id&&store.state().project->tracks[1].folder==group.id);
    CHECK(store.undo()&&*store.state().project==p);CHECK(store.redo());
    store.execute(UpdateTrackFolder{group.id,"Percussion",true});CHECK(store.state().project->folders.back().collapsed);
    Track bus;bus.id=new_id();bus.name="Percussion Bus";bus.kind=TrackKind::bus;store.execute(LinkFolderBus{group.id,bus.id,bus});
    const auto linked=*store.state().project;CHECK(linked.folders.back().bus==bus.id&&linked.tracks[0].output==bus.id&&linked.tracks[1].output==bus.id);
    CHECK(deserialize(serialize(linked))==linked);CHECK(store.undo()&&store.state().project->tracks.size()==p.tracks.size());CHECK(store.redo()&&*store.state().project==linked);
    store.execute(MoveTracksToFolder{{guitar},group.id});CHECK(store.state().project->tracks[3].folder==group.id&&store.state().project->tracks[3].output==bus.id);
    store.execute(MoveTracksToFolder{{guitar},{}});CHECK(!store.state().project->tracks[3].folder&&store.state().project->tracks[3].output==bus.id);
    // Nested folders feed their own Bus and then the outer folder Bus once.
    Folder child;child.id=new_id();child.name="Nested";child.parent=group.id;store.execute(CreateTrackFolder{child,{bass}});
    Track sub;sub.id=new_id();sub.name="Nested Bus";sub.kind=TrackKind::bus;sub.folder=group.id;store.execute(LinkFolderBus{child.id,sub.id,sub});
    store.execute(LinkFolderBus{group.id,bus.id});CHECK(store.state().project->tracks[1].output==sub.id&&store.state().project->tracks.back().output==bus.id);
    const auto before=store.state();rejects([&]{store.execute(LinkFolderBus{group.id,drums});});rejects([&]{store.execute(MoveTracksToFolder{{Id{"missing"}},group.id});});
    rejects([&]{store.execute(LinkFolderBus{child.id,bus.id});});CHECK(store.state().project==before.project&&store.state().revision==before.revision);
    // A Bus send back into a member would create feedback; reject atomically.
    rejects([&]{store.execute(SetTrackOutput{bus.id,sub.id});});CHECK(store.state().project==before.project);
    store.execute(RemoveTrack{bus.id});CHECK(!store.state().project->folders[1].bus);CHECK(store.undo());
    const auto clips=store.state().project->clips;store.execute(RemoveTrackFolder{group.id});CHECK(store.state().project->clips==clips&&store.state().project->tracks.size()==p.tracks.size()+2);
    CHECK(store.state().project->folders.back().parent==std::nullopt&&store.state().project->tracks[0].output==bus.id);CHECK(store.undo());
    store.execute(LinkFolderBus{group.id,{}});CHECK(!store.state().project->folders[1].bus&&store.state().project->tracks[0].output==bus.id);
    auto legacy=serialize(p);legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 30").size(),"MRS_CORE_SNAPSHOT 29");CHECK(deserialize(without_stretch_modes(legacy))==p);
    auto invalid=linked;invalid.folders.back().bus=drums;rejects([&]{invalid.validate();});
    auto oldFolder=p;oldFolder.folders.front().name.clear();oldFolder.validate();auto oldBytes=serialize(oldFolder);oldBytes.replace(0,std::string("MRS_CORE_SNAPSHOT 30").size(),"MRS_CORE_SNAPSHOT 29");CHECK(deserialize(without_stretch_modes(oldBytes))==oldFolder);UpdateTrackFolder{oldFolder.folders.front().id,"",true}.apply(oldFolder);CHECK(oldFolder.folders.front().collapsed);
    Folder unnamed;unnamed.id=new_id();rejects([&]{store.execute(CreateTrackFolder{unnamed,{drums}});});
}
void clip_automation_model(){
    using namespace mrs;
    auto project=demo_project();
    const auto legacy=serialize(project);
    CHECK(legacy.starts_with("MRS_CORE_SNAPSHOT 32\n"));
    Track instrument{new_id(),"Instrument",TrackKind::instrument,{}};
    project.tracks.push_back(instrument);
    Clip midi; midi.id=new_id(); midi.track=instrument.id; midi.name="MIDI";
    midi.midi=MidiClip{ppq,4*ppq,ppq,{},{}};
    TrackAutomationLane lane;
    lane.target={TrackAutomationTarget::plugin,Id{"fx-unavailable"},23};
    lane.color=0x456789; lane.visible=false; lane.height=90;
    lane.points={{0,.2f,.15f,.4f},{300,.8f,0,0},{480,.3f,0,0}};
    midi.automation={lane};
    project.clips.push_back(midi);
    auto audioLane=lane; audioLane.target.parameter=47;audioLane.read=false;
    audioLane.points={{512,.12f,0,0},{2500,.9f,.2f,.7f}};
    project.clips.front().automation={audioLane};
    project.validate();
    const auto bytes=serialize(project);
    CHECK(bytes.starts_with("MRS_CORE_SNAPSHOT 78\n"));
    CHECK(deserialize(bytes)==project);
    CHECK(serialize(deserialize(bytes))==bytes);
    auto old=project;for(auto& c:old.clips)c.automation.clear();
    CHECK(serialize(old).find("CLIP_AUTOMATION")==std::string::npos);
    CHECK(!serialize(old).starts_with("MRS_CORE_SNAPSHOT 78\n"));
    auto invalid=project;invalid.clips.front().automation.push_back(audioLane);
    rejects([&]{invalid.validate();});
    invalid=project;invalid.clips.front().automation.front().points.front().value=1.1f;
    rejects([&]{invalid.validate();});
    invalid=project;invalid.clips.back().automation.front().target.instance.value.clear();
    rejects([&]{invalid.validate();});
    invalid=project;invalid.clips.back().automation.front().points[1].tick=-1;
    rejects([&]{invalid.validate();});
    auto bad=bytes;bad.replace(bad.find("CLIP_AUTOMATION"),15,"INVALID_SECTION");
    rejects([&]{(void)deserialize(bad);});
    ProjectStore store(project);
    const auto audio=project.clips.front();
    const auto right=new_id();
    store.execute(SplitAudioClip{audio.id,1000,right});
    const auto split=store.state().project;
    CHECK(split->clips.front().automation==audio.automation);
    const auto at=std::ranges::find(split->clips,right,&Clip::id);
    CHECK(at!=split->clips.end()&&at->automation==audio.automation&&at->source_offset==1000);
    CHECK(store.undo()&&*store.state().project==project);
    CHECK(store.redo()&&*store.state().project==*split);
    auto disjoint=project;auto second=midi;second.id=new_id();second.midi->start=7*ppq;
    disjoint.clips.push_back(second);
    ProjectStore merging(disjoint);const auto mergedId=new_id();
    merging.execute(MergeMidiClips{{midi.id,second.id},mergedId});
    const auto combined=merging.state().project;
    const auto merged=std::ranges::find(combined->clips,mergedId,&Clip::id);
    CHECK(merged!=combined->clips.end()&&merged->automation.size()==1);
    const auto& regions=merged->automation.front().clip_regions;
    CHECK(regions.size()==2&&regions[0].begin==0&&regions[0].end==4*ppq);
    CHECK(regions[1].begin==6*ppq&&regions[1].end==10*ppq);
    CHECK(regions[0].points.front().tick==-ppq&&regions[1].points.front().tick==5*ppq);
    CHECK(deserialize(serialize(*combined))==*combined);
    CHECK(merging.undo()&&*merging.state().project==disjoint);
}
void serialization() {
    clip_automation_model();
    {
        using namespace mrs;
        auto project = demo_project();
        project.folders.push_back({{"brass-folder"}, "Brass"});
        for (const auto* name : {"lead", "trombone", "double", "sax"})
            project.tracks.push_back({{name}, name, TrackKind::instrument});
        CHECK(deserialize(serialize(project)) == project);
        CHECK(project.clips.front().smart_arranger_enabled); // Legacy clips default to ON.
        project.clips.front().smart_arranger_enabled=false;
        CHECK(serialize(project).starts_with("MRS_CORE_SNAPSHOT 59\n"));
        CHECK(deserialize(serialize(project)) == project); // Clip-level OFF survives Save/Open.
        project.clips.front().smart_arranger_enabled=true;
        ProjectStore store{project};
        SmartArranger brass{{"brass-arranger"}, "Brass", {"brass-folder"}, Id{"lead"}};
        brass.settings = {SmartVoicingType::drop2, SmartVoicingTension::color, SmartVoicingKey{2, 0x555}};
        SmartArranger sax{{"sax-arranger"}, "Sax", {"lead"}, Id{"lead"}};
        sax.input = SmartArrangerInput::live_direct;
        sax.distribution = DirectMidiDistribution::bottom_up;
        store.execute(SetSmartArranger{brass});
        store.execute(SetSmartArranger{sax});
        {
            auto ranged = *store.state().project;
            auto& bass = ranged.smart_arrangers.front();
            bass.type = SmartArrangerType::bass;
            bass.bass_strings = 4;
            CHECK(serialize(ranged).starts_with("MRS_CORE_SNAPSHOT 60\n"));
            const auto prior = deserialize(serialize(ranged));
            CHECK(prior == ranged && prior.smart_arrangers.front().bass_chromatic &&
                  prior.smart_arrangers.front().bass_tessitura == -1);
            bass.bass_chromatic = false;
            bass.bass_tessitura = 37;
            CHECK(serialize(ranged).starts_with("MRS_CORE_SNAPSHOT 61\n"));
            CHECK(deserialize(serialize(ranged)) == ranged);
            bass.bass_root_chromatic=true;
            CHECK(serialize(ranged).starts_with("MRS_CORE_SNAPSHOT 66\n"));
            CHECK(deserialize(serialize(ranged))==ranged);
            bass.bass_tessitura = 128;
            rejects([&] { store.execute(SetSmartArranger{bass}); });
        }
        const ArrangerPartSource brass_v2{brass.id, "v2"}, sax_v2{sax.id, "v2"};
        store.execute(SetArrangerPart{{"trombone"}, brass_v2});
        store.execute(SetArrangerPart{{"double"}, brass_v2});
        store.execute(SetArrangerPart{{"sax"}, sax_v2});
        const auto assigned = *store.state().project;
        CHECK(deserialize(serialize(assigned)) == assigned);
        CHECK(assigned.tracks[project.tracks.size()-3].arranger_part == brass_v2);
        CHECK(assigned.tracks.back().arranger_part == sax_v2);
        rejects([&] { store.execute(SetArrangerPart{{"sax"}, ArrangerPartSource{brass.id, "bass"}}); });
        CHECK(*store.state().project == assigned);
        store.execute(RemoveSmartArranger{brass.id});
        const auto removed = *store.state().project;
        CHECK(removed.smart_arrangers.size() == 1 && removed.smart_arrangers.front().id == sax.id);
        CHECK(removed.tracks[project.tracks.size()-3].arranger_part == brass_v2);
        CHECK(deserialize(serialize(removed)) == removed);
        CHECK(store.undo() && *store.state().project == assigned);
        CHECK(store.redo() && *store.state().project == removed);
        CHECK(store.undo());
        store.execute(RemoveTrack{{"lead"}});
        const auto without_lead = *store.state().project;
        CHECK(without_lead.smart_arrangers.size() == 1 && !without_lead.smart_arrangers.front().lead);
        CHECK(without_lead.tracks.back().arranger_part == sax_v2);
        CHECK(store.undo() && *store.state().project == assigned);
        store.execute(RemoveTrackFolder{{"brass-folder"}});
        CHECK(store.state().project->smart_arrangers.size() == 1);
        CHECK(store.undo() && *store.state().project == assigned);
    }
    {
        auto project = mrs::demo_project();
        project.chords = {{{"dm"}, "Dm7", 0, 960}, {{"g"}, "G7(b9)", 960, 1920},
                          {{"c"}, "C/G", 1920, 2880}, {{"label"}, "Custom cue", 3840, 4800}};
        const auto legacy = mrs::deserialize(mrs::serialize(project));
        CHECK(legacy == project);
        const auto dm = mrs::harmony_at(legacy, 0);
        CHECK(dm && dm->root == 2 && dm->intervals == ((1u << 3) | (1u << 7) | (1u << 10) | 1u));
        const auto g = mrs::harmony_at(legacy, 960);
        CHECK(g && g->root == 7 && (g->intervals & (1u << 13)));
        const auto c = mrs::harmony_at(legacy, 1920);
        CHECK(c && c->root == 0 && c->bass == 7);
        CHECK(!mrs::harmony_at(legacy, 2880) && !mrs::harmony_at(legacy, 3840));
        project.chords[1].harmony = mrs::ChordHarmony{7, 1u | (1u << 4) | (1u << 10) | (1u << 13), {}};
        const auto restored = mrs::deserialize(mrs::serialize(project));
        CHECK(restored == project && mrs::harmony_at(restored, 960) == project.chords[1].harmony);
        project.chords[1].harmony->bass = 12;
        rejects([&] { (void)mrs::serialize(project); });
    }
    {auto project=mrs::demo_project();mrs::AraBinding binding;binding.source=project.clips.front().source;binding.persistent_id="ara-persistent";binding.module="missing.vst3";binding.class_id="saved-class";binding.factory_id="factory";binding.version="1";binding.archive_id="archive";binding.archive={std::byte{0},std::byte{255}};binding.checksum=123;binding.source_checksum=456;project.ara_bindings={binding};
        CHECK(mrs::deserialize(mrs::serialize(project))==project);mrs::ProjectStore store(mrs::demo_project());store.execute(mrs::SetAraBindings{project.ara_bindings});CHECK(store.state().project->ara_bindings==project.ara_bindings);CHECK(store.undo()&&store.state().project->ara_bindings.empty());CHECK(store.redo()&&store.state().project->ara_bindings==project.ara_bindings);
        auto duplicate=project;duplicate.ara_bindings.push_back(binding);rejects([&]{duplicate.validate();});auto oversized=project;oversized.ara_bindings.front().archive.resize(1024*1024+1);rejects([&]{oversized.validate();});
        auto bad=mrs::serialize(project);const auto at=bad.find("ARA_BINDINGS 1");bad.replace(at,std::string("ARA_BINDINGS 1").size(),"ARA_BINDINGS 99");rejects([&]{(void)mrs::deserialize(bad);});
        auto legacy=mrs::serialize(project);legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 29").size(),"MRS_CORE_SNAPSHOT 28");const auto groupField=legacy.find("\"archive\" \"\" ");CHECK(groupField!=std::string::npos);legacy.erase(groupField+std::string("\"archive\" ").size(),3);CHECK(mrs::deserialize(without_stretch_modes(legacy))==project);
        project.ara_bindings.front().document_id="shared-document";auto second=project.ara_bindings.front();second.source="second-source";second.persistent_id="second-persistent";project.ara_bindings.push_back(second);CHECK(mrs::deserialize(mrs::serialize(project))==project);
        project.ara_bindings.back().class_id="different-plugin";rejects([&]{project.validate();});
    }
    {auto colored=mrs::demo_project();colored.tracks.front().color=0x36b9b7u;CHECK(mrs::deserialize(mrs::serialize(colored))==colored);
        auto bad=colored;bad.tracks.front().color=0x1000000u;rejects([&]{bad.validate();});
        auto legacy=mrs::serialize(mrs::demo_project());for(auto at=legacy.find("TRACKCOLOR ");at!=std::string::npos;at=legacy.find("TRACKCOLOR "))legacy.erase(at,legacy.find('\n',at)-at+1);
        legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 27").size(),"MRS_CORE_SNAPSHOT 26");CHECK(mrs::deserialize(without_stretch_modes(legacy))==mrs::demo_project());
        auto invalid=mrs::serialize(colored);auto at=invalid.find("TRACKCOLOR ");invalid.replace(at,invalid.find('\n',at)-at,"TRACKCOLOR 2 0");rejects([&]{(void)mrs::deserialize(invalid);});
    }
    {auto faded=mrs::demo_project();auto& audio=faded.clips.front();audio.fade_in=64;audio.fade_out=128;CHECK(mrs::deserialize(mrs::serialize(faded))==faded);
        auto bad=faded;bad.clips.front().fade_in=bad.clips.front().length+1;rejects([&]{bad.validate();});
        CHECK(mrs::serialize(faded).starts_with("MRS_CORE_SNAPSHOT 32\n"));
        audio.fade_curves={100,-70};
        auto curved=mrs::serialize(faded);
        CHECK(curved.starts_with("MRS_CORE_SNAPSHOT 40\n")&&mrs::deserialize(curved)==faded);
        const auto shape=curved.find("FADECURVES 100 -70");
        CHECK(shape!=std::string::npos);curved.replace(shape,std::string_view("FADECURVES 100 -70").size(),"FADECURVES 101 -70");
        rejects([&]{(void)mrs::deserialize(curved);});
        auto legacy=mrs::serialize(mrs::demo_project());for(auto at=legacy.find("TRACKCOLOR ");at!=std::string::npos;at=legacy.find("TRACKCOLOR "))legacy.erase(at,legacy.find('\n',at)-at+1);for(auto at=legacy.find("AUDIOFADE ");at!=std::string::npos;at=legacy.find("AUDIOFADE "))legacy.erase(at,legacy.find('\n',at)-at+1);
        legacy.replace(0,std::string("MRS_CORE_SNAPSHOT 26").size(),"MRS_CORE_SNAPSHOT 25");CHECK(mrs::deserialize(without_stretch_modes(legacy))==mrs::demo_project());
        const auto id=audio.id;const auto length=audio.length;mrs::TrimAudioClip{id,audio.start,audio.start+32,audio.source_offset+length}.apply(faded);CHECK(faded.clips.front().fade_in==32&&faded.clips.front().fade_out==32);faded.validate();
        faded=mrs::demo_project();faded.clips.front().fade_in=64;faded.clips.front().fade_out=128;faded.clips.front().fade_curves={100,-70};const auto right=mrs::new_id();mrs::SplitAudioClip{id,faded.clips.front().start+faded.clips.front().length/2,right}.apply(faded);CHECK(faded.clips.front().fade_in==64&&faded.clips.front().fade_out==0&&faded.clips[1].fade_in==0&&faded.clips[1].fade_out==128);CHECK(faded.clips.front().fade_curves==(mrs::FadeCurves{100,0})&&faded.clips[1].fade_curves==(mrs::FadeCurves{0,-70}));faded.validate();
    }

    auto project = mrs::demo_project();
    project.title = "Лунная река \"кавер\"\n第二行";
    project.artist = "Евгения и Влад";
    project.tracks[0].name = "Drums \\ \"room\"";
    project.folders.push_back({{"child"}, "Вложенная папка", project.folders[0].id});
    project.time.tempos[0].bpm = 112.123456789;
    project.clips[0].source_offset = 128;
    const auto bytes = mrs::serialize(project);
    CHECK(mrs::deserialize(bytes) == project);
    CHECK(mrs::serialize(mrs::deserialize(bytes)) == bytes); // canonical, locale independent
    rejects([] { (void)mrs::deserialize(""); });
    rejects([] { (void)mrs::deserialize("MRS_CORE_SNAPSHOT 129\n"); });
    rejects([&] { (void)mrs::deserialize(bytes + "UNKNOWN\n"); });
    rejects([&] { (void)mrs::deserialize(bytes.substr(0, bytes.size() / 2)); });
    for (const auto& replacement : {"TEMPOS -1", "TEMPOS 100001", "TEMPOS abc"}) {
        auto bad = bytes;
        const auto start = bad.find("TEMPOS ");
        bad.replace(start, bad.find('\n', start) - start, replacement);
        rejects([&] { (void)mrs::deserialize(bad); });
    }
    auto bad_id = bytes;
    const auto start = bad_id.find("\"track-bass\"");
    bad_id.replace(start, std::string("\"track-bass\"").size(), "\"track-drums\"");
    rejects([&] { (void)mrs::deserialize(bad_id); });
    rejects([] { (void)mrs::deserialize("MRS_CORE_SNAPSHOT 1\nPROJECT unquoted"); });
    rejects([] { (void)mrs::deserialize(std::string(16 * 1024 * 1024 + 1, 'x')); });
    auto invalid = project;
    invalid.version = 99;
    rejects([&] { (void)mrs::serialize(invalid); });
}
void integration() {
    const auto services = mrs::demo_services();
    const auto arrange = services;
    const auto edit = services;
    const auto mix = services;
    const auto live = services;
    CHECK(arrange.projects == live.projects && edit.projects == mix.projects);
    CHECK(arrange.transport == live.transport && edit.transport == mix.transport);
    int live_changes = 0, arrange_changes = 0;
    auto lp = live.projects->subscribe([&](const auto&) { ++live_changes; });
    auto ap = arrange.projects->subscribe([&](const auto&) { ++arrange_changes; });
    mix.projects->execute(mrs::RenameTrack{{"track-guitar"}, "Lead"});
    CHECK(edit.projects->state().project->tracks.back().name == "Lead");
    CHECK(live_changes == 1 && arrange_changes == 1);
    CHECK(live.projects->undo());
    CHECK(mix.projects->state().project->tracks.back().name == "Guitar");
    live.transport->play();
    arrange.transport->seek(48000);
    CHECK(mix.transport->state().sample == 48000);
    edit.transport->pause();
    CHECK(live.transport->state().playback == mrs::PlaybackState::paused);
    const auto saved = mrs::serialize(*live.projects->state().project);
    mrs::ProjectStore restored{mrs::deserialize(saved)};
    CHECK(*restored.state().project == *arrange.projects->state().project);
    CHECK(!restored.state().can_undo); // history is runtime-only
}
}
int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("expected test suite");
        const std::string suite = argv[1];
        if (suite == "inserts") inserts(); else if (suite == "inputs") inputs(); else if (suite == "hardware") hardware(); else if (suite == "sends") sends();
        else if (suite == "buses") buses();
        else if (suite == "track_folders") track_folders();
        else if (suite == "pitch") pitch_model();
        else if (suite == "model") model();
        else if (suite == "timeline") timeline();
        else if (suite == "transport") transport();
        else if (suite == "commands") commands();
        else if (suite == "remove_tracks") remove_tracks();
        else if (suite == "serialization") serialization();
        else if (suite == "integration") integration();
        else throw std::runtime_error("unknown suite");
        std::cout << "PASS " << suite << ": " << assertions << " assertions\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
