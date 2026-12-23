#include <mrs/smart_voicing.hpp>
#include <mrs/audio.hpp>
#include <mrs/musical.hpp>
#include <mrs/direct_midi_router.hpp>
#include <mrs/midi_recording.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace mrs;
using namespace mrs::audio;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

SmartVoicingKey c_major() {
    return {0, 1u | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 11)};
}

Project project_with_melody(MidiClip melody) {
    auto project = demo_project();
    project.tracks[2].kind = TrackKind::instrument;
    Clip source;
    source.id = {"melody"};
    source.track = project.tracks[2].id;
    source.name = "Melody";
    source.midi = std::move(melody);
    project.clips.push_back(std::move(source));
    return project;
}

void reference(const char* fixture) {
    auto project = project_with_melody(MidiClip{0,8*ppq,0,{}});
    auto& clip = project.clips.back();
    int step = 0;
    for (const int pitch : {67,69,71,72,74,71,69,67}) {
        clip.midi->notes.push_back({{"note" + std::to_string(step)},step*ppq,ppq,pitch,90,0});
        ++step;
    }
    project.chords = {{{"c"},"Cmaj7",0,2*ppq},{{"g"},"G7",2*ppq,6*ppq},{{"end"},"Cmaj7",6*ppq,8*ppq}};
    project.validate();
    const Timeline timeline(project.time,project.sample_rate);
    std::ifstream stream(fixture);
    std::string expected;
    check(static_cast<bool>(std::getline(stream,expected)) &&
          expected == "mode,tension,step,chord,input,v1,v2,v3,v4","read Harma Waves reference header");
    for (int mode = 0; mode <= static_cast<int>(SmartVoicingType::cluster); ++mode) {
        for (int tension = 1; tension <= static_cast<int>(SmartVoicingTension::rich); ++tension) {
            const auto parts = compile_smart_voicing(project,clip.id,
                {static_cast<SmartVoicingType>(mode),static_cast<SmartVoicingTension>(tension),c_major()});
            check(parts[0].size() == 8,"eight melody notes");
            for (std::size_t i = 0; i < parts[0].size(); ++i) {
                const auto& input = clip.midi->notes[i];
                const auto position = timeline.to_samples(input.start);
                check(parts[0][i].pitch == input.pitch,"preserve the reference melody");
                auto actual = std::to_string(mode) + "," + std::to_string(tension) + "," +
                    std::to_string(i) + (i >= 2 && i < 6 ? ",G7," : ",Cmaj7,") + std::to_string(input.pitch);
                for (const auto& part : parts) {
                    const auto active = std::find_if(part.begin(),part.end(),[position](const auto& note) {
                        return note.start <= position && position < note.end;
                    });
                    actual += "," + std::to_string(active == part.end() ? -1 : active->pitch);
                }
                if (!std::getline(stream,expected) || actual != expected)
                    throw std::runtime_error("Harma Waves parity: expected " + expected + ", got " + actual);
            }
        }
    }
    check(!std::getline(stream,expected) && stream.eof(),"all reference rows consumed");
}

void expression_curve(){
    auto project=project_with_melody(MidiClip{0,2*ppq,0,{}});
    auto& clip=*project.clips.back().midi;
    clip.events={{new_id(),0,2,0,11,10},{new_id(),ppq,2,0,11,110},
                 {new_id(),0,2,0,64,0},{new_id(),ppq,2,0,64,127}};
    project.time.tempos={{0,120}};
    const auto at=[&](Tick tick){
        MidiPlayback scheduler;
        auto lanes=compile_midi_events(project,std::array{project.clips.back().track});
        scheduler.prepare({},lanes[0]);
        processing::MidiBuffer buffer;
        check(scheduler.render(Timeline(project.time,project.sample_rate).to_samples(tick),1,true,buffer),"CC chase");
        int expression=-1,pedal=-1;
        for(auto event:buffer.view()){
            if(event.data1==11)expression=event.data2;
            if(event.data1==64)pedal=event.data2;
        }
        check(pedal==0,"pedal stays discrete");
        return expression;
    };
    check(std::abs(at(ppq/2)-60)<=1,"CC11 follows the drawn line between nodes");
    check(serialize(project).find("MRS_CORE_SNAPSHOT 58")==std::string::npos,"linear CC keeps prior wire");
    clip.events[0].bend=25;
    check(at(ppq/2)==85,"curved CC11 midpoint");
    project.time.tempos.push_back({ppq/4,60});
    check(at(ppq/2)==85,"tempo changes preserve musical curve");
    check(deserialize(serialize(project))==project,"CC curve snapshot roundtrip");
    clip.source_offset=ppq/2;
    check(at(0)==85,"trim starts inside CC curve");
    clip.source_offset=0;
    auto lanes=compile_midi_events(project,std::array{project.clips.back().track});
    MidiPlayback player;player.prepare({},lanes[0]);
    int last=-1,changes=0;
    const auto finish=Timeline(project.time,project.sample_rate).to_samples(ppq);
    for(Sample pos=0;pos<=finish;pos+=128){
        processing::MidiBuffer buffer;
        check(player.render(pos,128,true,buffer),"continuous CC playback");
        for(const auto& e:buffer.view())if(e.data1==11&&e.kind==processing::MidiKind::cc){
            if(pos>0)check(e.data2>=last&&e.data2<=last+2,"continuous CC no jumps");
            last=e.data2;++changes;
        }
    }
    check(changes>75&&last==110,"intermediate CC values reach playback");
    processing::MidiBuffer buffer;
    player.invalidate();
    check(player.render(0,128,false,buffer),"stop");
    bool released=false;
    for(const auto& e:buffer.view()){
        check(e.data1!=11,"stop must not reset expression");
        if(e.data1==64&&e.data2==0)released=true;
    }
    check(released,"stop releases sustain");
    const auto middle=Timeline(project.time,project.sample_rate).to_samples(ppq/2);
    for(const bool playing:{false,true}){
        buffer.clear();
        check(player.render(middle,1,playing,buffer),"seek and resume");
        check(std::ranges::any_of(buffer.view(),[](const auto& e){return e.data1==11&&e.data2==85;}),
              "seek and resume follow expression curve");
    }

}
void audition_schedule() {
    auto project = project_with_melody(MidiClip{0,3*ppq,ppq,{{{"held"},0,5*ppq,71,91,2}}});
    project.time.tempos = {{0,120},{ppq,60}};
    const auto& clip = project.clips.back();
    project.chords = {{{"g"},"G7(b9)",0,ppq,{},ChordHarmony{7,1u|(1u<<4)|(1u<<10)|(1u<<13),{}}},
                      {{"c"},"C/G",ppq,2*ppq}};
    project.validate();
    const auto parts = compile_smart_voicing(project,clip.id,{SmartVoicingType::closed,SmartVoicingTension::clean,c_major()});
    const Timeline timeline(project.time,project.sample_rate);
    const auto change = timeline.to_samples(ppq), gap = timeline.to_samples(2*ppq);
    check(parts[0] == std::vector<PlaybackMidiNote>{{0,timeline.to_samples(3*ppq),71,91,2}},
          "clip trim and tempo map preserve one sustained melody");
    for (std::size_t i = 1; i < parts.size(); ++i) {
        const auto& part = parts[i];
        check(!part.empty() && part.front().start == 0 && part.back().end == gap,"no generated harmonies in gap");
    }
    check(std::any_of(parts[3].begin(),parts[3].end(),[&](const auto& note) {
        return note.start <= change && change < note.end && note.pitch % 12 == 7;
    }),"C/G retains G as bass");
    MidiPlayback player;
    player.prepare(parts[3]);
    processing::MidiBuffer buffer;
    using Kind = processing::MidiKind;
    const auto emitted = [&](Kind kind) {
        return std::any_of(buffer.view().begin(),buffer.view().end(),
                           [kind](const auto& item) { return item.kind == kind; });
    };
    check(player.render(0,128,true,buffer) && emitted(Kind::note_on),"scheduled note on");
    buffer.clear();
    check(player.render(gap,128,true,buffer) && emitted(Kind::note_off),"seek into gap releases note");
    buffer.clear();
    check(player.render(0,128,true,buffer) && emitted(Kind::note_on),"loop wrap chases notes");
    buffer.clear();
    check(player.render(128,128,false,buffer) && emitted(Kind::note_off),"stop releases note");

    auto queue = std::make_shared<ExternalMidiQueue>();
    auto engine = std::make_unique<AudioEngine>();
    RenderGraph graph;
    graph.mixer.resize(parts.size());
    graph.external_midi = queue;
    graph.external_midi_tracks.assign(parts.size(),true);
    graph.midi_notes.assign(parts.begin(),parts.end());
    engine->prepare({project.sample_rate,0,2,128},std::move(graph));
    std::array<float,256> audio{};
    const auto render = [&] { engine->process(nullptr,audio.data(),128); };
    const auto note_ons = [&] {
        std::array<int,4> count{};
        ExternalMidiQueue::Packet packet;
        while (queue->pop(packet)) {
            if (packet.event.kind != Kind::note_on) continue;
            check(packet.track < count.size(),"voice routed to an existing track");
            ++count[packet.track];
        }
        return count;
    };
    check(engine->enqueue({ControlKind::loop,0,96}) && engine->enqueue({ControlKind::play}),"start loop");
    render();
    check(note_ons() == std::array{2,2,2,2},"four independent tracks restart on loop");
    check(engine->enqueue({ControlKind::loop,0,0}) && engine->enqueue({ControlKind::seek,gap}),"seek into gap");
    render();
    check(note_ons() == std::array{1,0,0,0},"only melody chased inside chord gap");
    const auto epoch = queue->epoch();
    check(engine->enqueue({ControlKind::stop}),"stop transport");
    render();
    check(queue->epoch() > epoch && note_ons() == std::array{0,0,0,0},"stop cancels pending voice events");
}

void direct_router() {
    using Kind=processing::MidiKind;
    std::vector<DirectMidiEvent> output;
    const auto chord=[&](DirectMidiDistribution mode,std::initializer_list<int> pitches) {
        DirectMidiRouter router(mode);
        output.clear();
        for(const auto pitch:pitches)router.input({0,Kind::note_on,0,static_cast<std::uint8_t>(pitch),90},0,output);
        router.flush(output);
        std::array<int,4> sounding{-1,-1,-1,-1};
        for(const auto& item:output){
            check(item.midi.kind==Kind::note_on&&item.midi.channel==item.voice,"one routed note-on per voice");
            sounding[item.voice]=item.midi.data1;
        }
        return sounding;
    };
    check(chord(DirectMidiDistribution::top_down,{60,64,67,71,74})==std::array{74,71,67,64},"Top Down four highest pitches");
    check(chord(DirectMidiDistribution::bottom_up,{60,64})==std::array{-1,-1,64,60},"Bottom Up starts with low voice");
    check(chord(DirectMidiDistribution::bottom_up,{60,64,67,71,74})==std::array{71,67,64,60},"Bottom Up four lowest pitches");
    check(chord(DirectMidiDistribution::fill_four,{60})==std::array{60,60,60,60},"Fill Four one pitch");
    check(chord(DirectMidiDistribution::fill_four,{60,67})==std::array{67,67,60,60},"Fill Four doubles dyad");
    check(chord(DirectMidiDistribution::fill_four,{60,64,67})==std::array{67,64,60,60},"Fill Four doubles lowest triad pitch");

    DirectMidiRouter router;
    const auto event=[&](Kind kind,int pitch,int value,std::uint64_t time){
        router.input({0,kind,0,static_cast<std::uint8_t>(pitch),static_cast<std::uint8_t>(value)},time,output);
        router.flush(output);
    };
    output.clear();event(Kind::note_on,60,100,0);
    event(Kind::note_on,64,80,10'000'000);
    check(output.size()==4&&output[1].midi.kind==Kind::note_off&&output[2].midi.data1==64&&output[3].voice==1,
          "staggered notes within the chord gesture reframe voices");
    output.clear();event(Kind::note_on,65,90,90'000'000);
    check(output.size()==1&&output[0].voice==0,"later note uses nearest voice without moving held notes");
    output.clear();event(Kind::cc,64,127,100'000'000);
    check(output.size()==4,"sustain sent to all four voices");
    output.clear();event(Kind::note_off,65,0,110'000'000);
    check(output.empty(),"sustain retains released note");
    event(Kind::note_on,65,73,120'000'000);
    check(output.size()==2&&output[0].midi.kind==Kind::note_off&&output[1].midi.data2==73,"restrike under pedal");
    output.clear();event(Kind::note_on,65,71,121'000'000);
    event(Kind::note_off,65,0,125'000'000);
    event(Kind::cc,64,0,130'000'000);
    check(output.size()==4,"one release cannot end two held note-ons");
    output.clear();event(Kind::note_off,65,0,140'000'000);
    check(output.size()==1&&output[0].midi.kind==Kind::note_off,"last note-off releases the owned voice");
    output.clear();event(Kind::cc,123,0,150'000'000);
    event(Kind::note_off,64,0,160'000'000);
    check(output.size()==4,"all notes off clears ownership");
    event(Kind::cc,64,127,170'000'000);
    output.clear();event(Kind::cc,123,0,180'000'000);
    check(output.size()==8&&output.front().midi.data1==64&&output.front().midi.data2==0,
          "all notes off also releases sustain on routed tracks");
}

void direct_live_ingress() {
    using Kind=processing::MidiKind;
    auto queue=std::make_shared<ExternalMidiQueue>();
    auto engine=std::make_unique<AudioEngine>();
    RenderGraph graph;
    graph.mixer.resize(5);
    graph.live_midi.assign(5,true);
    graph.midi_monitor={true,false,false,false,false};
    graph.external_midi=queue;
    graph.external_midi_tracks.assign(5,true);
    auto source_take=std::make_shared<MidiRecorder>(0);
    auto destination_take=std::make_shared<MidiRecorder>(0);
    graph.midi_recordings={{0,source_take},{1,destination_take}};
    engine->prepare({48000,0,2,128},std::move(graph));
    std::array<float,256> audio{};
    const auto raw=processing::MidiEvent{0,Kind::note_on,0,60,90};
    const auto generation=engine->midi_generation();
    const auto epoch=engine->midi_router_epoch();
    check(engine->enqueue({ControlKind::play}),"start recording clock");
    check(engine->enqueue_live_midi({generation,0,raw,0,0,0,true}),"accept original input for capture without monitoring");
    DirectMidiRouter router(DirectMidiDistribution::fill_four);
    std::vector<DirectMidiEvent> routed;
    router.input(raw,0,routed);router.flush(routed);
    for(const auto& item:routed)
        check(engine->enqueue_live_midi({generation,item.voice+1,item.midi,0,0,epoch}),"enqueue generated live voice");
    engine->process(nullptr,audio.data(),128);
    std::array<int,5> sounding{};
    ExternalMidiQueue::Packet packet;
    while(queue->pop(packet))if(packet.event.kind==Kind::note_on)++sounding.at(packet.track);
    check(sounding==std::array{0,1,1,1,1},"dry input suppressed and four destinations monitored");
    const auto release=processing::MidiEvent{0,Kind::note_off,0,60,0};
    check(engine->enqueue_live_midi({generation,0,release,0,0,0,true}),"capture original release");
    check(engine->enqueue_live_midi({generation,1,release,0,0,epoch}),"release generated destination");
    engine->process(nullptr,audio.data(),128);
    check(engine->enqueue({ControlKind::prepared_seek,512}),"seek during live monitor");
    check(engine->enqueue_live_midi({generation,1,raw,0,0,epoch}),"queue generated event at seek");
    engine->process(nullptr,audio.data(),128);
    const auto after_seek=engine->midi_router_epoch();
    check(after_seek!=epoch,"prepared seek resets the live monitor");
    while(queue->pop(packet))check(packet.event.kind!=Kind::note_on,"no stale note after seek");
    check(engine->enqueue({ControlKind::stop}),"stop direct routing");
    check(engine->enqueue_live_midi({generation,1,raw,0,0,after_seek}),"queue stale event before stop takes effect");
    engine->process(nullptr,audio.data(),128);
    check(engine->midi_router_epoch()!=after_seek,"stop invalidates old routed events");
    while(queue->pop(packet))check(packet.event.kind!=Kind::note_on,"no stale note after stop");
    const Timeline timeline(TimeMap{},48000);
    const auto source=source_take->finish(timeline);
    check(source.notes.size()==1&&source.notes[0].pitch==60,"raw performance records on the source");
    check(destination_take->finish(timeline).notes.empty(),"generated monitor events stay out of raw capture");
}

void melody_live() {
    using Kind=processing::MidiKind;
    auto project=project_with_melody(MidiClip{0,4*ppq,0,{{{"held"},0,4*ppq,71,91,0}}});
    project.time.tempos={{0,120},{ppq,60}};
    project.chords={{{"c"},"Cmaj7",0,ppq},{{"g"},"G7(b9)",ppq,2*ppq},{{"slash"},"C/G",3*ppq,4*ppq}};
    project.validate();
    const SmartVoicingSettings settings{SmartVoicingType::closed,SmartVoicingTension::clean,c_major()};
    const Timeline timeline(project.time,project.sample_rate);
    const LiveVoicingTimeline chords(project);
    const auto parts=compile_smart_voicing(project,project.clips.back().id,settings);
    const auto boundary=timeline.to_samples(ppq),gap=timeline.to_samples(2*ppq);
    check(chords.at(boundary-1).chord->root==0&&chords.at(boundary).chord->root==7&&
          !chords.at(gap).chord,"live timeline uses half-open sample ranges through a tempo change");
    LiveMelodyVoicing melody(settings);
    std::vector<DirectMidiEvent> out;
    std::array<int,4> sounding{-1,-1,-1,-1};
    const auto apply=[&]{
        for(const auto& item:out){
            if(item.midi.kind==Kind::note_on)sounding[item.voice]=item.midi.data1;
            if(item.midi.kind==Kind::note_off)sounding[item.voice]=-1;
        }
        out.clear();
    };
    const auto check_playback=[&](Sample sample){
        for(std::size_t voice=0;voice<parts.size();++voice){
            const auto& lane=parts[voice];
            const auto at=std::find_if(lane.begin(),lane.end(),[sample](const auto& note){
                return note.start<=sample&&sample<note.end;
            });
            check(sounding[voice]==(at==lane.end()?-1:at->pitch),"live and clip voicing match at chord change");
        }
    };
    melody.input({0,Kind::note_on,0,71,91},chords.at(0),out);apply();check_playback(0);
    melody.refresh(chords.at(boundary-1),out);
    check(out.empty(),"same harmony does not re-trigger voices");
    melody.refresh(chords.at(boundary),out);
    check(!out.empty()&&std::none_of(out.begin(),out.end(),[](const auto& item){return item.voice==0;}),
          "chord change leaves melody sounding");
    apply();check_playback(boundary);
    melody.input({0,Kind::cc,0,64,127},chords.at(boundary),out);
    check(out.empty(),"Melody Harmonize consumes sustain instead of holding old instrument voices");
    melody.input({0,Kind::note_off,0,71,0},chords.at(boundary),out);
    check(out.empty(),"sustain owns the released melody");
    melody.refresh(chords.at(gap),out);apply();check_playback(gap);
    check(sounding==std::array{71,-1,-1,-1},"gap keeps only the sustained melody");
    const auto slash_position=timeline.to_samples(3*ppq);
    melody.refresh(chords.at(slash_position),out);apply();check_playback(slash_position);
    melody.refresh(chords.at(0),out);
    check(std::none_of(out.begin(),out.end(),[](const auto& item){return item.voice==0;}),
          "loop wrap can revoice lower parts without retriggering melody");
    apply();
    melody.input({0,Kind::cc,0,64,0},chords.at(0),out);apply();
    check(sounding==std::array{-1,-1,-1,-1},"pedal release stops all generated notes");

    // At one input timestamp the note-on wins, even when the off is last.
    const std::array same_sample{
        processing::MidiEvent{0,Kind::note_on,0,67,80},
        processing::MidiEvent{0,Kind::note_on,0,71,91},
        processing::MidiEvent{0,Kind::note_off,0,71,0}};
    melody.reset();
    melody.notes(same_sample,chords.at(boundary),out);
    check(std::count_if(out.begin(),out.end(),[](const auto& item){
        return item.voice==0&&item.midi.kind==Kind::note_on&&item.midi.data1==71;
    })==1&&std::none_of(out.begin(),out.end(),[](const auto& item){return item.midi.kind==Kind::note_off;}),
          "coincident note messages do not emit an intermediate voicing");
    out.clear();melody.reset();melody.refresh(chords.at(0),out);
    check(out.empty(),"transport reset forgets the old voice");
}

void bass_degrees() {
    for(int low:{28,23})for(int anchor:{-1,24,40})for(int root=0;root<12;++root){
        auto chord=*parse_chord_harmony("Dm7");
        chord.root=root;
        for(int base:{12,24,36,48}){
            int first=-1;
            for(int i=0;i<12;++i){
                const int out=bass_degree(chord,base+i,c_major(),low,true,anchor,true).pitch;
                if(!i)first=out;
                check(first>=low&&first%12==root&&out==first+i,"root chromatic octave must ascend in semitones");
            }
        }
    }
    auto project=demo_project();
    project.chords={{{"unrelated-caption"},"C",0,ppq,{},parse_chord_harmony("G7(b9,#11)")}};
    const LiveVoicingTimeline timeline(project);
    check(bass_degree(timeline.at(0).chord,37).pitch==32,"G below C: structured notes override caption");
    const auto gap=timeline.at(Timeline(project.time,project.sample_rate).to_samples(ppq)).chord;
    check(bass_degree(gap,37,{},-1,false).pitch<0&&bass_degree(gap,37).pitch==37,
          "gap clears alterations but keeps free chromatic notes when enabled");
    check(bass_degree(parse_chord_harmony("Dm7"),69,c_major()).pitch==59,"key supplies natural sixth");
    check(bass_degree(parse_chord_harmony("B7"),127).pitch==126,"B below C in top octave");
    check(bass_degree(parse_chord_harmony("B7"),0).pitch==-1,"never emit negative MIDI");
    check(bass_degree(parse_chord_harmony("B7"),0,{},28).pitch==35,"four-string E1 wraps below-range root");
    check(bass_degree(parse_chord_harmony("B7"),0,{},23).pitch==23,"five-string B0 wraps below-range root");
    check(bass_degree(parse_chord_harmony("Cmaj7"),24,{},28).pitch==36,"four-string minimum E1");
    check(bass_degree(parse_chord_harmony("Cmaj7"),24,{},23).pitch==24,"five-string minimum B0");
    for(int root=0;root<12;++root)
        check(bass_degree(ChordHarmony{root},60).pitch==(root?48+root:60),"transpose root down from C");
    const auto altered = parse_chord_harmony("G7(b9,#11)");
    check(bass_degree(altered,25,{},23,false,31).pitch==32,"chromatic off still plays explicit flat ninth");
    check(bass_degree(altered,27,{},23,false,31).pitch==-1,"chromatic off blocks unspecified accidental");
    check(bass_degree(altered,25,{},23,true,31).pitch==32,"chromatic on plays supported accidental");
    check(bass_degree(altered,31,{},23,false,31).pitch==38,"chromatic off keeps diatonic degree");
    check(bass_degree(parse_chord_harmony("C"),24,{},23,true,30).pitch==24,"tessitura midpoint prefers lower root");
    check(bass_degree(parse_chord_harmony("C"),24,{},23,true,31).pitch==36,"tessitura changes at nearest octave");
    check(bass_degree(altered,24,{},23,true,31).pitch==31,"tessitura selects a different octave by chord");
    check(bass_degree(altered,36,{},23,true,31).pitch==43,"tessitura retains input octave");
    check(bass_degree(parse_chord_harmony("C"),24,{},23,true,40).pitch==36 &&
          bass_degree(parse_chord_harmony("E7"),24,{},23,true,40).pitch==40 &&
          bass_degree(parse_chord_harmony("Am"),24,{},23,true,40).pitch==45,
          "one anchor selects playable chord roots rather than transposing fixed output");
    check(bass_degree(parse_chord_harmony("C"),24,{},28,true,25).pitch==36,"tessitura honors instrument minimum");
    check(bass_degree(parse_chord_harmony("C"),127,{},23,true,127).pitch==-1,"tessitura never exceeds MIDI bounds");
    SmartArranger bass;
    bass.type=SmartArrangerType::bass;
    check(!apply_arranger_keyswitch(bass,37),"low Bass keys do not change voicing");
    for(int base : {24,36,60,84}) {
        const auto play=[&](const char* name,int key){
            return bass_degree(parse_chord_harmony(name),base+key);
        };
        for(int key : {0,7,4,7}) {
            check(play("Cmaj7",key).pitch==base+key,"C major pattern");
            check(play("Dm7",key).pitch==base-10+(key==4?3:key),"D minor pattern");
            check(play("E7",key).pitch==base-8+key,"E dominant pattern");
        }
        check(play("G7(b9,#11)",2).pitch==base-3 && play("G7(b9,#11)",5).pitch==base,"natural degrees");
        check(play("G7(b9,#11)",1).pitch==base-4 && play("G7(b9,#11)",6).pitch==base+1,"alterations");
        for(int key : {1,3,6,8,10}){
            const auto open=play("G7",key);
            const auto strict=bass_degree(parse_chord_harmony("G7"),base+key,{},-1,false);
            check(open.pitch==base-5+key&&open.role==BassRole::plain&&open.label[0]&&strict.pitch<0,
                  "black keys sound in chromatic mode without misleading alteration colours");
        }
        check(play("Bm7b5",7).pitch==base+5 && play("Bm7b5",7).role==BassRole::core &&
              play("Bm7b5",6).pitch==base+5&&play("Bm7b5",6).role==BassRole::plain,"structural flat fifth");
        check(play("G13(b9)",9).role==BassRole::extension && play("G13(b9)",1).role==BassRole::alteration &&
              play("G13(b9)",2).pitch==base-3 && play("C",11).role==BassRole::plain,"degree colours");
        check(play("C7(#9,b13)",3).pitch==base+3 && play("C7(#9,b13)",8).pitch==base+8 &&
              play("C7",11).pitch==base+10,"dominant seventh and altered extensions");
    }
}

void bass_functional_context() {
    // Reproduce the reported C#7 in F# minor. The very same dominant chord
    // has different colour when its actual destination is major.
    auto project=project_with_melody(MidiClip{0,8*ppq,0,{}});
    project.chords={{{"i"},"F#m7",0,ppq},{{"iv"},"Bm7",ppq,2*ppq},
        {{"v"},"C#7",2*ppq,3*ppq},{{"i2"},"F#m7",3*ppq,4*ppq},
        {{"major-v"},"C#7",4*ppq,5*ppq},{{"major-I"},"F#maj7",5*ppq,6*ppq}};
    const Timeline time(project.time,project.sample_rate);
    const LiveVoicingTimeline no_key(project,ppq/4.);
    const auto minor=no_key.at(time.to_samples(2*ppq));
    const auto major=no_key.at(time.to_samples(4*ppq));
    const auto plays=[](const LiveVoicingTimeline::Harmony& h,int input){
        return bass_context_degree(h,input).pitch;
    };
    check(plays(minor,62)==50&&plays(minor,69)==57,"F# minor dominant: flat 9 and flat 13 without a project key");
    check(plays(major,62)==51&&plays(major,69)==58,"F# major dominant: natural 9 and 13");
    for(int key:{60,64,67,71})check(plays(minor,key)==plays(major,key),"dominant structural notes never change");
    check(plays(no_key.at(time.to_samples(2*ppq-ppq/4)),69)==57,"prelisten sees upcoming dominant and actual resolution");
    check(no_key.at(time.to_samples(2*ppq-ppq/4))==
          arranger_harmony_at(project,2*ppq-ppq/4,ppq/4.),"sample and tick contexts agree");
    const auto explicit_colour=LiveVoicingTimeline::Harmony{parse_chord_harmony("C#13"),minor.next};
    check(plays(explicit_colour,69)==58,"explicit natural 13 takes priority over inference");
    check(bass_context_degree(minor,69,{},-1,true,-1,true).pitch==58,"chromatic mode stays literal");
    check(plays({minor.chord,{}},69)==58,"no next chord does not invent a minor resolution");
    check(plays({minor.chord,parse_chord_harmony("Bm7")},69)==58,"unrelated successor does not imply resolution");
    project.keys={{1,ProjectKey{6,ProjectMode::minor}},{2,ProjectKey{6,ProjectMode::major}}};
    const LiveVoicingTimeline keyed(project,ppq/4.);
    check(keyed.at(time.to_samples(2*ppq)).key==SmartVoicingKey{6,0x5AD},"project key map supplies minor context");
    check(keyed.at(time.to_samples(4*ppq)).key==SmartVoicingKey{6,0xAB5},"project key change applies at the bar");
    check(plays(keyed.at(time.to_samples(2*ppq)),69)==57&&plays(keyed.at(time.to_samples(4*ppq)),69)==58,
          "major/minor functional policy remains correct with actual project key");
}

void prelisten_context(){
    auto project=project_with_melody(MidiClip{0,4*ppq,0,{}});
    project.chords={{{"a"},"C",0,ppq},{{"b"},"Dm",ppq,2*ppq},{{"c"},"G7",3*ppq,4*ppq}};
    project.time.tempos={{0,120},{ppq/2,80}};
    const Timeline timing(project.time,project.sample_rate);
    const LiveVoicingTimeline off(project),early(project,ppq/4.);
    for(const Tick tick:{Tick{0},3*ppq/4-1,3*ppq/4,ppq-1,ppq,2*ppq-1,2*ppq,3*ppq-1,3*ppq}){
        const auto context=prelisten_harmony(project,tick,ppq/4.);
        check(early.at(timing.to_samples(tick)).chord==context,"same chord for live sample and MIDI tick with a tempo change");
    }
    const auto at=timing.to_samples(3*ppq/4);
    check(off.at(at).chord->root==0&&early.at(at).chord->root==2,"Off vs early next root");
    check(early.at(at).next==parse_chord_harmony("G7"),"anticipated context includes following chord");
    check(!early.at(timing.to_samples(2*ppq)).chord,"no anticipation across gap");
}
void preset_and_keyswitch() {
    SmartArranger arranger{{"a"},"Brass",{"folder"},Id{"lead"}};
    arranger.input=SmartArrangerInput::live_melody;
    check(apply_arranger_keyswitch(arranger,37)&&arranger.settings.type==SmartVoicingType::drop2,"Drop 2 keyswitch");
    check(apply_arranger_keyswitch(arranger,44)&&arranger.settings.tension==SmartVoicingTension::color,"Color keyswitch");
    check(apply_arranger_keyswitch(arranger,46)&&arranger.input==SmartArrangerInput::live_direct,"Direct keyswitch");
    check(!apply_arranger_keyswitch(arranger,37),"Direct mode keeps low musical notes");
    check(apply_arranger_keyswitch(arranger,47)&&arranger.input==SmartArrangerInput::live_melody,"Melody keyswitch");
    const SmartVoicingPreset preset{arranger.input,arranger.settings,DirectMidiDistribution::bottom_up};
    const auto bytes=encode_smart_voicing_preset(preset);
    check(decode_smart_voicing_preset(bytes)==preset,"portable preset settings");
    check(bytes.find("folder")==std::string::npos&&bytes.find("lead")==std::string::npos,"preset excludes project routing");
    bool rejected=false;
    try{(void)decode_smart_voicing_preset("MR_SMART_VOICING 2\n");}
    catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"unknown preset version rejected");
    arranger.input=SmartArrangerInput::track;
    check(arranger_voicing_key(SmartVoicingType::drop2)==37&&apply_arranger_keyswitch(arranger,37),"Main uses the original voicing keyswitch");
    check(!apply_arranger_keyswitch(arranger,46)&&arranger.input==SmartArrangerInput::track,"Main never switches its source mode by keyswitch");
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 2,"expected the Harma Waves reference CSV path");
        bass_degrees();
        bass_functional_context();
        prelisten_context();
        reference(argv[1]);
        expression_curve();
        audition_schedule();
        direct_router();
        direct_live_ingress();
        melody_live();
        preset_and_keyswitch();
        std::cout << "PASS Bass degrees, 264 Harma Waves reference rows, MIDI playback, Direct Router and live Melody Harmonize\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
