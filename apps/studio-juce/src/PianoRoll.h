#include "MusicalGrid.h"
#include "MusicalDuplicate.h"
#pragma once
#include "Desktop.h"
#include <mrs/smart_voicing.hpp>
#include <mrs/musical.hpp>
#include "DrumGridRows.h"
#include "NoteGrid.h"
#include "MidiGroove.h"
#include <set>
#include <map>
#include <iterator>
namespace ui {
juce::MouseCursor noteTrimCursor(bool right);
// All gestures are local previews. Only release submits one shared SetMidiNotes command.
class PianoRoll final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer {
public:
    PianoRoll(Desktop& d,mrs::Id clip):owner(d),id(std::move(clip)),playhead([this]{const float timelineX=static_cast<float>(owner.visualTick()/mrs::ppq)*beatWidth;if(!gesture&&followPosition)followPosition(timelineX);const float x=railWidth()+timelineX;const int top=scrollY()+ruler;return x>=scrollX()+railWidth()&&x<getWidth()?juce::Rectangle<float>{x,static_cast<float>(top),1.f,static_cast<float>(juce::jmax(0,getHeight()-top))}:juce::Rectangle<float>{};}){setName("Piano roll");setComponentID("piano-roll");setWantsKeyboardFocus(true);addAndMakeVisible(playhead);sync();startTimer(120);}
    void resized() override{playhead.update();}
    ~PianoRoll() override{releaseNote();}
    std::function<void()> changed,viewChanged,selectionChanged,applyRememberedGroove;
    using MenuHandler=std::function<void(int)>;
    std::function<MenuHandler(juce::PopupMenu&)> addArticulationMenu;
    bool contextualSelection() const{return !owner.standaloneLive;}
    void repaintSelection(){if(tessituraPreviewProject&&!tessituraPreviewValid())clearTessituraPreview();repaint();if(selectionChanged)selectionChanged();}
    bool noteDisplayedIn(const mrs::MidiNote& n,const mrs::MidiClip& midi) const{
        return drums?!displayedRect(n,midi).isEmpty():n.start<midi.source_offset+midi.length&&n.start+n.length>midi.source_offset;
    }
    // Pitch/structural tools still require an exposed articulation row.
    bool noteEditableIn(const mrs::MidiNote& n,const mrs::MidiClip& midi) const{
        return !drums||(drumAddressVisible(n)&&noteDisplayedIn(n,midi));
    }
    bool noteTimeEditableIn(const mrs::MidiNote& n,const mrs::MidiClip& midi)const{
        if(noteEditableIn(n,midi))return true;
        if(!contextualSelection()||!noteDisplayedIn(n,midi))return false;
        const int row=drumRows.summaryIndex(n.pitch,n.channel);
        return row>=0&&drumRows.rows[static_cast<std::size_t>(row)].instrumentHeader;
    }
    using BatchEdit=mrs::desktop::Application::MidiNoteBatchEdit;
    bool submitBatch(std::vector<BatchEdit> edits){
        if(edits.empty())return true;
        try{
            releaseNote();owner.app.set_midi_notes_batch(std::move(edits));
            owner.refresh();sync();if(changed)changed();return true;
        }catch(const std::exception& e){report(juce::String::fromUTF8(e.what()));sync();return false;}
    }
    bool tessituraMusical(const mrs::MidiNote& n) const {
        if(n.service)return false;
        const auto project=owner.project();
        const auto t=std::ranges::find(project->tracks,track,&mrs::Track::id);
        return n.riff_source.has_value()||t==project->tracks.end()||!t->articulations||
            !std::ranges::any_of(t->articulations->rows,[&](const auto& row){return row.pitch==n.pitch&&(row.channel<0||row.channel==n.channel);});
    }
    std::pair<int,bool> tessituraSettings() const {
        std::optional<std::pair<int,bool>> common;
        for(const auto& source:contextClips)if(source.midi&&(selected.empty()?source.id==id:true))
            for(const auto& n:source.midi->notes)if((selected.empty()||selected.contains(n.id.value))&&tessituraMusical(n)){
                const std::pair<int,bool> setting{n.tessitura_percent,n.tessitura_chord_steps};
                if(common&&*common!=setting)return {0,false};
                common=setting;
            }
        return common.value_or(std::pair<int,bool>{0,false});
    }
    std::vector<BatchEdit> tessituraEdits(int percent,bool chordSteps) {
        if(drums||!editable()||percent< -100||percent>100)return {};
        const auto project=owner.project();std::vector<BatchEdit> edits;
        for(const auto& source:contextClips)if(source.midi&&(selected.empty()?source.id==id:true)){
            auto next=source.midi->notes;
            const auto advance=owner.app.prelisten_ticks(source.track);
            if(source.midi->riff_adapt_enabled)mrs::audio::lock_riff_tessitura_ranks(*project,source,next,advance);
            auto chosen=[&](const auto& n){return (selected.empty()||selected.contains(n.id.value))&&tessituraMusical(n);};
            auto projected=next;
            std::set<int> usedGroups;for(const auto& n:next)if(n.tessitura_group>0)usedGroups.insert(n.tessitura_group);
            int groupId=1;while(usedGroups.contains(groupId))++groupId;
            std::vector<bool> affected(next.size());
            bool hasChosen=false;
            for(std::size_t i=0;i<next.size();++i){
                auto& n=next[i];
                if(!chosen(n)){
                    projected[i].tessitura_percent=0;
                    projected[i].tessitura_chord_steps=false;
                    projected[i].riff_tessitura=-1;
                    continue;
                }
                hasChosen=true;affected[i]=true;
                n.riff_tessitura=-1;
                n.tessitura_percent=percent;
                n.tessitura_group=percent==0?0:groupId;
                n.tessitura_rank_percent=0;
                n.tessitura_chord_steps=chordSteps;
                if(!source.midi->riff_adapt_enabled){
                    if(n.tessitura_original_pitch<0)n.tessitura_original_pitch=n.pitch;
                    n.pitch=n.tessitura_original_pitch;
                }else n.tessitura_original_pitch=-1;
                projected[i]=n;
            }
            if(!hasChosen)continue;
            if(!source.midi->riff_adapt_enabled){
                mrs::audio::apply_riff_tessitura(*project,source,projected,advance);
                for(std::size_t i=0;i<next.size();++i)if(affected[i]){
                    next[i].pitch=projected[i].pitch;
                    if(percent==0)next[i].tessitura_original_pitch=-1;
                }
            }
            if(source.midi->riff_adapt_enabled)mrs::audio::lock_riff_tessitura_ranks(*project,source,next,advance);
            if(next!=source.midi->notes)edits.push_back({source,std::move(next),true});
        }
        return edits;
    }
    void setTessitura(int percent,bool chordSteps=false){
        clearTessituraPreview();
        if(drums||!editable()||percent< -100||percent>100)return;
        cancel();sync();submitBatch(tessituraEdits(percent,chordSteps));
    }
    // A knob gesture is only a local pitch overlay. The source clip, graph and
    // undo stack are untouched until the single commit at mouse release.
    std::shared_ptr<const mrs::Project> tessituraPreviewProject;
    mrs::Id tessituraPreviewClip;
    std::set<std::string> tessituraPreviewSelection;
    std::map<std::string,int> tessituraPreviewPitches;
    bool tessituraPreviewValid() const {
        return tessituraPreviewProject&&owner.project()==tessituraPreviewProject&&
            id==tessituraPreviewClip&&selected==tessituraPreviewSelection&&!drums&&!gesture&&isEnabled()&&!owner.app.recording();
    }
    void beginTessituraPreview(){
        clearTessituraPreview();
        if(drums||gesture||!editable())return;
        tessituraPreviewProject=owner.project();tessituraPreviewClip=id;tessituraPreviewSelection=selected;
    }
    void previewTessitura(int percent,bool chordSteps){
        if(!tessituraPreviewValid()){clearTessituraPreview();return;}
        tessituraPreviewPitches.clear();
        try{
            for(auto& edit:tessituraEdits(percent,chordSteps)){
                auto source=edit.before;
                source.midi->notes=std::move(edit.notes);
                const auto projected=mrs::audio::adapt_riff_notes(*tessituraPreviewProject,source,owner.app.prelisten_ticks(source.track));
                for(const auto& n:projected)tessituraPreviewPitches[n.id.value]=n.pitch;
            }
        }catch(const std::exception&){clearTessituraPreview();}
        repaint();
    }
    void clearTessituraPreview(){
        const bool changedPreview=!tessituraPreviewPitches.empty();
        tessituraPreviewProject.reset();tessituraPreviewPitches.clear();tessituraPreviewSelection.clear();
        if(changedPreview)repaint();
    }
    void commitTessituraPreview(int percent,bool chordSteps){
        if(!tessituraPreviewValid()){clearTessituraPreview();return;}
        setTessitura(percent,chordSteps);
    }
    std::function<void(float)> followPosition;
    void refreshPlayhead(){playhead.update();}
    static constexpr unsigned velocityPreviewTailMs=1500;
    std::function<void()> toolChanged;
    std::function<void(const mrs::Id&)> toggleDrumGroup;
    std::function<void(bool)> foldAllDrums;
    bool hasDrumGroups() const {
        return std::ranges::any_of(drumRows.rows,[](const auto& row){return row.header&&!row.group.value.empty();});
    }
    bool allDrumGroupsFolded() const {
        return hasDrumGroups()&&std::ranges::all_of(drumRows.rows,[](const auto& row){return !row.header||row.group.value.empty()||row.closed;});
    }
    juce::Rectangle<int> drumFoldButtonBounds() const {return {scrollX()+4,scrollY()+1,28,ruler-2};}
    bool drums{};
    int railWidth() const{return drums?188:keys;}
    const mrs::Id& trackId() const{return track;}
    mrs::MidiNoteColorMode noteColorMode() const{return owner.standaloneLive?(owner.view.noteInstrumentColors?mrs::MidiNoteColorMode::instrument:owner.view.noteClipColors?mrs::MidiNoteColorMode::clip:mrs::MidiNoteColorMode::velocity):trackNoteColorMode;}
    void setDrums(bool active){cancel();drums=active;rowProject.reset();sync();}
    void selectVisible(){cancel();sync();if(contextualSelection())selected.clear();for(const auto& n:notes)if(noteDisplayed(n))selected.insert(n.id.value);repaintSelection();}
    bool noteVisible(const mrs::MidiNote& n) const{return visible(n);}
    bool noteDisplayed(const mrs::MidiNote& n) const{return drums?!displayedRect(n,clip).isEmpty():visible(n);}
    juce::Rectangle<float> displayedNoteRect(const mrs::MidiNote& n)const{return displayedRect(n,clip);}
    bool drumAddressVisible(const mrs::MidiNote& n) const{return !drums||drumRows.index(n.pitch,n.channel)>=0;}
    const DrumGridRows& drumLayout() const{return drumRows;}
    bool splitTool{};
    void setSplitTool(bool next){cancel();splitTool=next;if(toolChanged)toolChanged();repaint();}
    std::function<void(float,juce::ModifierKeys,float,float)> wheel;
    void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{if(wheel){const bool horizontal=std::abs(w.deltaX)>std::abs(w.deltaY);wheel(horizontal?w.deltaX:w.deltaY,horizontal?juce::ModifierKeys(e.mods.getRawFlags()|juce::ModifierKeys::shiftModifier):e.mods,e.position.x,e.position.y);}}
    std::function<void(juce::String)> error;
    std::set<std::string> selected;
    mrs::Tick grid{mrs::ppq/4},cursor{};
    // Note-value grid (straight/triplet/5:4/7:8/swing) and its snap switch.
    // grid stays the nominal step in ticks for callers that only need a length.
    NoteGridSpec gridSpec{};
    bool snapGrid{true};
    NoteGridSpec visibleGridSpec() const{return owner.standaloneLive?gridSpec:visibleNoteGrid(gridSpec,beatWidth);}
    mrs::Tick snapTime(mrs::Tick tick) const{return visibleGridSpec().snap(tick);}
    template<class Emit> void visitTimeGrid(mrs::Tick first,mrs::Tick last,Emit emit) const{
        if(!owner.standaloneLive||gridSpec.step()*beatWidth/mrs::ppq>=3.)
            visitNoteGrid(visibleGridSpec(),first,last,[&](mrs::Tick tick){emit(tick,false,false);});
        visitMeterGrid(owner.project()->time,first,last,owner.standaloneLive?std::max(mrs::Tick{1},static_cast<mrs::Tick>(std::ceil(14*mrs::ppq/beatWidth))):spacingForGrid(beatWidth),[&](mrs::Tick tick,mrs::MusicalPosition pos){emit(tick,true,pos.beat==1);});
    }
    // Lane coordinates are viewport-relative, just like the fixed keyboard.
    template<class Emit> void visitLaneGrid(int viewX,int width,Emit emit) const{
        const auto first=std::max(mrs::Tick{0},static_cast<mrs::Tick>(std::floor(static_cast<double>(viewX)/beatWidth*mrs::ppq)));
        const auto last=std::min(timelineEnd,static_cast<mrs::Tick>(std::ceil(static_cast<double>(viewX+std::max(0,width-railWidth()))/beatWidth*mrs::ppq)));
        visitTimeGrid(first,last,[&](mrs::Tick tick,bool meter,bool bar){emit(juce::roundToInt(timelineX(tick))-viewX,meter,bar);});
    }
    bool quantizeKeyHeld{},grooveKeyHeld{};
    void releaseQuantizeKey(){if(!juce::KeyPress::isKeyCurrentlyDown('Q'))quantizeKeyHeld=false;}
    void quantize(){
        cancel();sync();if(selected.empty()||!editable())return;
        const auto p=owner.app.midi_quantize_preferences();
        const auto spec=canonicalNoteGrid({p.divisor,p.swing,static_cast<NoteGridSpec::Shape>(p.shape)});
        if(contextualSelection()&&hasContextSelection()){
            std::vector<BatchEdit> edits;for(const auto& source:contextClips){auto next=quantizeSelectedNotes(*source.midi,selected,spec,{p.start,p.end,p.range});if(next!=source.midi->notes)edits.push_back({source,std::move(next)});}submitBatch(std::move(edits));return;
        }
        submit(quantizeSelectedNotes(clip,selected,spec,{p.start,p.end,p.range}));
    }
    bool hasGrooveSelection() const{
        if(owner.standaloneLive||selected.empty())return false;
        for(const auto& source:contextClips)if(source.midi)
            for(const auto& note:source.midi->notes)if(grooveEligible(note,*source.midi))return true;
        return false;
    }
    std::optional<midi_groove::Groove> captureGroove(std::string name,mrs::Tick straightGrid,std::size_t stepCount) const{
        if(owner.standaloneLive||selected.empty())return std::nullopt;
        std::vector<midi_groove::Event> events;
        for(const auto& source:contextClips)if(source.midi)
            for(const auto& note:source.midi->notes)if(grooveEligible(note,*source.midi))
                events.push_back({source.midi->start+note.start-source.midi->source_offset,note.velocity,
                    std::min(note.length,source.midi->source_offset+source.midi->length-note.start)});
        if(events.empty())return std::nullopt;
        const auto earliest=std::min_element(events.begin(),events.end(),[](auto a,auto b){return a.tick<b.tick;})->tick;
        auto groove=midi_groove::capture(std::move(name),straightGrid,stepCount,earliest,events);
        // Keep only a real, unambiguous source meter. The template is still
        // anchored at the first note (not a bar) and has its own cycle length.
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        const auto cycleTicks=groove.grid*static_cast<mrs::Tick>(groove.steps.size());
        const auto latest=std::max_element(events.begin(),events.end(),[](auto a,auto b){return a.tick<b.tick;})->tick;
        if(earliest>=0&&cycleTicks<=mrs::max_tick-earliest){
            const auto firstBar=time.musical_position(earliest).bar;
            const auto lastBar=time.musical_position((std::max)(latest,earliest+cycleTicks-1)).bar;
            const auto& meters=project->time.meters;
            const auto after=std::upper_bound(meters.begin(),meters.end(),firstBar,
                [](auto bar,const auto& meter){return bar<meter.bar;});
            if(after!=meters.begin()&&(after==meters.end()||after->bar>lastBar)){
                const auto& meter=*std::prev(after);
                groove.sourceMeter=midi_groove::Meter{meter.numerator,meter.denominator};
            }
        }
        return groove;
    }
    bool applyGroove(const midi_groove::Groove& groove,bool timing,bool velocity,bool duration=false){
        if(owner.standaloneLive||(!timing&&!velocity&&!duration)||!midi_groove::valid(groove))return false;
        cancel();sync();if(selected.empty()||!editable())return false;
        auto earliest=mrs::max_tick;
        for(const auto& source:contextClips)if(source.midi)
            for(const auto& note:source.midi->notes)if(grooveEligible(note,*source.midi))
                earliest=std::min(earliest,source.midi->start+note.start-source.midi->source_offset);
        if(earliest==mrs::max_tick)return false;
        const auto anchor=earliest; // Step 1 begins at the first selected onset, regardless of bar or clip.
        std::vector<BatchEdit> edits;
        for(const auto& source:contextClips)if(source.midi){
            const auto& midi=*source.midi;
            auto next=midi.notes;
            for(auto& note:next){
                if(!grooveEligible(note,midi))continue;
                const auto tick=midi.start+note.start-midi.source_offset;
                const auto end=midi.source_offset+midi.length;
                const auto adjusted=midi_groove::apply(groove,anchor,{tick,note.velocity,note.length},timing,velocity,duration);
                const auto newStart=adjusted.tick-midi.start+midi.source_offset;
                // Preserve clip bounds. Retry an individually valid edit if two requested edits do not fit together.
                const bool validStart=newStart>=midi.source_offset&&newStart<end;
                if(validStart&&adjusted.duration<=end-newStart){
                    note.start=newStart;
                    note.length=adjusted.duration;
                }else if(adjusted.duration!=note.length&&adjusted.duration<=end-note.start){
                    note.length=adjusted.duration;
                }else if(validStart&&note.length<=end-newStart){
                    note.start=newStart;
                }
                note.velocity=static_cast<decltype(note.velocity)>(adjusted.velocity);
            }
            if(next!=midi.notes)edits.push_back({source,std::move(next)});
        }
        return !edits.empty()&&submitBatch(std::move(edits));
    }
    void setNoteGrid(const NoteGridSpec& spec,bool snapEnabled){
        cancel();gridSpec=spec;snapGrid=snapEnabled;
        grid=std::max<mrs::Tick>(1,static_cast<mrs::Tick>(std::llround(gridSpec.step())));
        repaint();
    }
    float beatWidth{96.f},rowHeight{18.f};
    static constexpr int keys=43,ruler=24;
    std::vector<mrs::MidiNote> notes;std::vector<mrs::Clip> contextClips;mrs::Tick timelineEnd{};
    static int bassWhiteDegree(int pitch) noexcept {
        if(pitch<0||pitch>127)return 0;
        constexpr int white[]{1,0,2,0,3,4,0,5,0,6,0,7};
        constexpr int firstBassOctave=24; // C1–B1 are degrees 1–7; C2–B2 are degrees 8–14.
        const auto degree=white[pitch%12];
        const auto octave=((pitch-firstBassOctave)%24+24)%24/12;
        return degree?degree+(octave%2)*7:0;
    }
    static juce::String bassDegreeLabel(int pitch,const mrs::audio::BassDegree& harmony){
        if(harmony.role==mrs::audio::BassRole::plain)return {};
        const auto white=bassWhiteDegree(pitch);
        return white?juce::String(white):juce::String::fromUTF8(harmony.label);
    }
    static mrs::audio::BassRole harmonicGuideRole(const mrs::ChordHarmony& chord,int pitch) noexcept {
        using Role=mrs::audio::BassRole;
        if(pitch<0||pitch>127)return Role::plain;
        const auto relative=(pitch%12+12-chord.root)%12;
        const auto compound=relative+12;
        if((chord.intervals&(1u<<relative))||chord.bass==pitch%12)
            return Role::core;
        if(!(chord.intervals&(1u<<compound)))return Role::plain;
        return compound==13||compound==15||compound==18||compound==20?Role::alteration:Role::extension;
    }
    // The guide uses the same seven performed degrees as Bass, but only to
    // colour the grid. The keyboard, note positions and MIDI events stay literal.
    static unsigned guideWhitePitchClasses(const mrs::audio::LiveVoicingTimeline::Harmony& harmony,
                                           const std::optional<mrs::SmartVoicingKey>& key={}){
        unsigned mask=0;
        for(int degreePitch:{60,62,64,65,67,69,71}){
            const auto mapped=mrs::audio::bass_context_degree(harmony,degreePitch,key);
            if(mapped.pitch>=0)mask|=1u<<(mapped.pitch%12);
        }
        return mask;
    }
    static juce::Colour guideColour(const mrs::ChordHarmony& chord,int pitch){
        const int interval=(pitch+12-chord.root)%12;
        if(harmonicGuideRole(chord,pitch)==mrs::audio::BassRole::plain)return juce::Colours::transparentBlack;
        if(!(chord.intervals&(1u<<interval))&&(chord.intervals&(1u<<(interval+12))))
            return juce::Colour(interval==2||interval==5||interval==9?0x18ff922e:0x18ff4242);
        switch(interval){
            case 0:return juce::Colour(0x185bc6ff);
            case 3:case 4:return juce::Colour(0x18ffda38);
            case 7:return juce::Colour(0x184cde91);
            case 10:case 11:return juce::Colour(0x18b477ff);
            case 1:case 6:case 8:return juce::Colour(0x18ff4242);
            default:return juce::Colour(0x18ff922e);
        }
    }
    static juce::String noteCaption(const mrs::Project& project,const mrs::MidiClip& midi,const mrs::MidiNote& note,bool degrees,double prelisten=0.){
        if(!degrees)return noteName(note.pitch);
        const auto tick=midi.start+note.start-midi.source_offset;
        const auto chord=mrs::desktop::prelisten_harmony(project,tick,prelisten);
        if(!chord)return noteName(note.pitch);
        const int interval=(note.pitch+12-chord->root)%12;
        constexpr const char* names[]{"1","b2","2","3","3","4","b5","5","#5","6","7","7"};
        constexpr const char* extensions[]{"1","b9","9","#9","3","11","#11","5","b13","13","7","7"};
        const bool compound=!(chord->intervals&(1u<<interval))&&(chord->intervals&(1u<<(interval+12)));
        return compound?extensions[interval]:names[interval];
    }
    struct RiffPitchProjection {int source{},sounding{};};
    std::map<std::string,RiffPitchProjection> riffPitches;
    std::shared_ptr<const mrs::Project> riffProjectionProject;
    std::map<std::string,double> riffProjectionAdvances;
    void updateRiffProjection(const std::shared_ptr<const mrs::Project>& project){
        std::map<std::string,double> advances;
        for(const auto& source:project->clips)
            if(source.midi&&(source.midi->riff_adapt_enabled||(!source.smart_arranger_enabled&&mrs::audio::bass_arranger(*project,source.track)))&&
                (source.track==track||ghostTrackIds.contains(source.track.value)))
                advances.try_emplace(source.track.value,owner.app.prelisten_ticks(source.track));
        if(riffProjectionProject==project&&riffProjectionAdvances==advances)return;
        // The map also depends on the selected/ghost tracks. Rebuild whenever
        // their advance map changes, not for each note rectangle or mouse hit.
        riffProjectionProject=project;riffProjectionAdvances=std::move(advances);
        riffPitches.clear();
        for(const auto& source:project->clips){
            if(!source.midi||!riffProjectionAdvances.contains(source.track.value)||(source.smart_arranger_enabled&&!source.midi->riff_adapt_enabled))continue;
            const auto projected=mrs::audio::adapt_riff_notes(*project,source,riffProjectionAdvances.at(source.track.value));
            for(std::size_t n=0;n<projected.size();++n)
                riffPitches.emplace(projected[n].id.value,RiffPitchProjection{source.midi->notes[n].pitch,projected[n].pitch});
        }
    }
    void updateRiffGestureProjection(){
        const auto project=owner.project();
        const auto projected=[&](const auto& source){return source.midi&&(source.midi->riff_adapt_enabled||(!source.smart_arranger_enabled&&mrs::audio::bass_arranger(*project,source.track)));};
        if(beforeContext.empty()||(!std::ranges::any_of(beforeContext,projected)&&!std::ranges::any_of(contextClips,projected)))return;
        // Clear original and copied IDs so transfers into ordinary clips do
        // not inherit the source clip's projected pitch. The next sync after
        // release/cancel restores the immutable project's projection.
        for(const auto& source:beforeContext)
            for(const auto& note:source.midi->notes)riffPitches.erase(note.id.value);
        for(const auto& copy:copyIds)riffPitches.erase(copy.second.value);
        riffProjectionProject.reset();
        for(const auto& source:contextClips){
            if(!projected(source))continue;
            const auto mapped=mrs::audio::adapt_riff_notes(*project,source,owner.app.prelisten_ticks(source.track));
            for(std::size_t n=0;n<mapped.size();++n)
                riffPitches[mapped[n].id.value]={source.midi->notes[n].pitch,mapped[n].pitch};
        }
    }
    int displayedPitch(const mrs::MidiNote& note)const{
        if(const auto transient=tessituraPreviewPitches.find(note.id.value);transient!=tessituraPreviewPitches.end())return transient->second;
        const auto entry=riffPitches.find(note.id.value);
        if(entry==riffPitches.end())return note.pitch;
        return std::clamp(entry->second.sounding+note.pitch-entry->second.source,0,127);
    }
    int previewPitch(int pitch,const mrs::MidiNote* note=nullptr) const{
        if(note&&riffPitches.contains(note->id.value))return displayedPitch(*note);
        if(note&&note->service)return pitch;
        const auto project=owner.project();
        const auto* bass=owner.standaloneLive?nullptr:mrs::audio::bass_arranger(*project,track);
        if(!bass)return pitch;
        auto tick=playheadTick();
        auto sourceId=id;
        if(note){
            // A newly edited/copied note may not be in the old clip snapshot.
            tick=clip.start+std::max(mrs::Tick{},note->start-clip.source_offset);
            for(const auto& source:contextClips){
                const auto& midi=*source.midi;
                if(std::ranges::find(midi.notes,note->id,&mrs::MidiNote::id)==midi.notes.end())continue;
                tick=midi.start+note->start-midi.source_offset;
                sourceId=source.id;
                break;
            }
        }
        // Only legacy clip notes need interpretation. Keyboard input follows the track.
        if(note){
            if(!clipUsesArranger(*project,sourceId))return mrs::audio::bass_range_pitch(pitch,bass->bass_minimum_pitch());
        }else{
            if(drums||pitch<0||pitch>127)return pitch;
            auto articulationKeys=owner.app.instrument_articulation_keys(track)[0];
            const auto destination=std::ranges::find(project->tracks,track,&mrs::Track::id);
            if(destination!=project->tracks.end()&&destination->articulations)for(const auto& row:destination->articulations->rows)
                if(row.channel<=0)articulationKeys.set(row.pitch);
            if(articulationKeys[pitch])return pitch;
            if(!owner.app.bass_record_degrees(bass->id))return mrs::audio::bass_range_pitch(pitch,bass->bass_minimum_pitch(),articulationKeys);
        }
        const auto harmony=mrs::audio::arranger_harmony_at(*project,tick,owner.app.prelisten_ticks(track));
        return mrs::audio::bass_context_degree(harmony,pitch,bass->settings.key,bass->bass_minimum_pitch(),bass->bass_chromatic,bass->bass_tessitura,bass->bass_root_chromatic).pitch;
    }
    int auditionPitch() const{return sounding;}
    mrs::Tick playheadTick() const{const auto p=owner.project();return mrs::Timeline(p->time,p->sample_rate).to_ticks(owner.displayState().sample);}
    void transport(int command){cancel();owner.action(command);repaint();}
    void activate(mrs::Id next){cancel();id=std::move(next);selected.clear();cursor=0;setEnabled(true);sync();}
    void setGhostTrack(const mrs::Id& source,bool visible){
        cancel();
        if(visible)ghostTrackIds.insert(source.value);else ghostTrackIds.erase(source.value);
        rowProject.reset();sync();
    }
    bool ghostTrackEnabled(const mrs::Id& source) const{return ghostTrackIds.contains(source.value);}
    std::set<std::string> ghostTrackIds;
    std::vector<mrs::Clip> ghostClips;
    std::set<std::string> ghostDrumTracks;
    void activateGap(const mrs::Id& target){
        cancel();id={};track=target;selected.clear();cursor=0;liveActivity=owner.app.live_note_activity(track);liveKey=-1;rowProject.reset();sync();
    }
    bool ghostIsDrum(const mrs::Clip& source) const{return ghostDrumTracks.contains(source.track.value);}
    float timelineX(mrs::Tick tick)const{return railWidth()+static_cast<float>(static_cast<double>(tick)/mrs::ppq)*beatWidth;}
    juce::Rectangle<float> ghostRect(const mrs::MidiNote& n,const mrs::MidiClip& midi,bool hit) const{
        const int row=rowOf(n);
        if(row<0||n.start>=midi.source_offset+midi.length||
           (hit?n.start<midi.source_offset:n.start+n.length<=midi.source_offset))return {};
        const auto x=timelineX(midi.start+n.start-midi.source_offset);
        const auto y=ruler+row*rowHeight;
        if(hit)return {x-rowHeight*.5f,y,rowHeight,rowHeight};
        return {x,y,static_cast<float>(static_cast<double>(n.length)/mrs::ppq)*beatWidth,rowHeight-1.f};
    }
    mrs::MidiClip clip;
    void sync(){if(gesture)return;if(tessituraPreviewProject&&!tessituraPreviewValid())clearTessituraPreview();const auto p=owner.project();const auto at=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});const bool gap=id.value.empty();if(!gap&&(at==p->clips.end()||!at->midi)){setEnabled(false);releaseNote();return;}setEnabled(true);if(!gap&&track!=at->track){track=at->track;liveActivity=owner.app.live_note_activity(track);liveKey=-1;}clip=gap?mrs::MidiClip{}:*at->midi;notes=clip.notes;updateRiffProjection(p);contextClips.clear();ghostClips.clear();timelineEnd=clip.start+clip.length;for(const auto& c:p->clips)if(c.midi){if(!owner.standaloneLive||c.track==track)timelineEnd=std::max(timelineEnd,c.midi->start+c.midi->length);if(c.track!=track&&ghostTrackIds.contains(c.track.value))ghostClips.push_back(c);else if(!gap&&c.track==track)contextClips.push_back(c);}std::stable_partition(contextClips.begin(),contextClips.end(),[&](const auto& c){return c.id!=id;});timelineEnd=std::min(mrs::max_tick,timelineEnd+4*mrs::ppq);ghostDrumTracks.clear();for(const auto& item:p->tracks)if(item.midi_drum_mode&&ghostTrackIds.contains(item.id.value))ghostDrumTracks.insert(item.id.value);const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& value){return value.id==track;});trackNoteColorMode=t!=p->tracks.end()?t->midi_note_color_mode:mrs::MidiNoteColorMode::velocity;if((drums||noteColorMode()==mrs::MidiNoteColorMode::instrument)&&(rowProject!=p||rowTrack!=track)){auto rowsFrom=contextClips;rowsFrom.insert(rowsFrom.end(),ghostClips.begin(),ghostClips.end());drumRows.rebuild(t!=p->tracks.end()&&t->drum_map?&*t->drum_map:nullptr,rowsFrom);rowProject=p;rowTrack=track;}if(cursor<clip.source_offset)cursor=clip.source_offset;if(!selected.empty()){std::set<std::string> retained;if(contextualSelection()){for(const auto& source:contextClips)for(const auto& n:source.midi->notes)if(selected.contains(n.id.value)&&(!drums||noteDisplayedIn(n,*source.midi)))retained.insert(n.id.value);}else for(const auto& n:notes)if(selected.contains(n.id.value)&&(!drums||noteDisplayed(n)))retained.insert(n.id.value);selected.swap(retained);}setSize(railWidth()+static_cast<int>(std::min(1000000.,std::ceil(static_cast<double>(timelineEnd)/mrs::ppq*beatWidth)))+2,ruler+std::max(1,rowCount())*static_cast<int>(rowHeight));repaint();if(viewChanged)viewChanged();}
    juce::Rectangle<float> noteRect(const mrs::MidiNote& n) const{return eventRect(n,clip);}
    juce::Rectangle<float> eventRect(const mrs::MidiNote& n,const mrs::MidiClip& midi) const{
        const int row=rowOf(n);if(row<0)return {};
        const float x=railWidth()+static_cast<float>(static_cast<double>(midi.start+n.start-midi.source_offset)/mrs::ppq)*beatWidth;
        const float y=ruler+row*rowHeight;
        if(drums){if(!drumHitTouchesClip(n,midi,x))return {};const float size=rowHeight;return {x-size*.5f,y+(rowHeight-size)*.5f,size,size};}
        return {x,y,static_cast<float>(static_cast<double>(n.length)/mrs::ppq)*beatWidth,rowHeight-1};
    }
    static juce::String noteName(int pitch){static const std::array<const char*,12> names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};return juce::String(names[static_cast<std::size_t>(pitch%12)])+juce::String(pitch/12-2);}
    static juce::Colour pianoVelocityColour(int velocity){
        return ObjectPalette::studioMidiVelocityColour(velocity);
    }
    juce::Colour noteColour(const mrs::MidiNote& n,const mrs::Clip& c,int velocity=-1)const{
        if(noteColorMode()==mrs::MidiNoteColorMode::instrument){const auto rgb=drumRows.color(n.pitch,n.channel);return juce::Colour(0xff000000u | rgb.value_or(c.color.value_or(ObjectPalette::defaultClip)));}
        if(noteColorMode()==mrs::MidiNoteColorMode::clip)return juce::Colour(0xff000000|c.color.value_or(ObjectPalette::defaultClip));
        const int value=velocity<0?n.velocity:velocity;
        return owner.standaloneLive?ObjectPalette::midiVelocityColour(value):pianoVelocityColour(value);
    }
    juce::Colour displayedNoteColour(const mrs::MidiNote& n,const mrs::Clip& c,bool active,int velocity=-1)const{
        const int value=velocity<0?n.velocity:velocity;
        return shadeNote(noteColour(n,c,value),value,active,!owner.standaloneLive&&noteColorMode()!=mrs::MidiNoteColorMode::velocity);
    }
    int edgeAt(const mrs::MidiNote& n,juce::Point<float> point)const{const auto r=noteRect(n);if(drums||!r.contains(point))return 0;const auto left=point.x-r.getX(),right=r.getRight()-point.x;return std::min(left,right)<std::min(6.f,r.getWidth()/3)?(left<=right?-1:1):0;}
    void mouseMove(const juce::MouseEvent& e)override{
        juce::String tip;
        const auto project=owner.project();
        if(!drums&&e.x>=scrollX()+railWidth()&&e.y>=scrollY()+ruler){
            const auto tick=static_cast<mrs::Tick>((e.x-railWidth())/beatWidth*mrs::ppq);
            const auto pitch=127-static_cast<int>((e.y-ruler)/rowHeight);
            if(const auto* bass=activeBass(*project);bass&&insideActive(e.position.x)){
                const auto degree=mrs::audio::bass_context_degree(mrs::audio::arranger_harmony_at(*project,tick,owner.app.prelisten_ticks(track)),pitch,
                    bass->settings.key,bass->bass_minimum_pitch(),bass->bass_chromatic,bass->bass_tessitura,bass->bass_root_chromatic);
                if(degree.pitch>=0&&degree.role!=mrs::audio::BassRole::plain)tip=bassDegreeLabel(pitch,degree)+"  →  "+noteName(degree.pitch);
            }else if(!bass&&harmonyGuideEnabled()&&pitch>=0&&pitch<128){
                if(const auto chord=mrs::harmony_at(*project,tick)){
                    using Role=mrs::audio::BassRole;
                    const auto role=harmonicGuideRole(*chord,pitch);
                    if(role!=Role::plain)
                        tip=noteName(pitch)+(chord->bass==pitch%12?" · Bass of chord":
                            role==Role::core?" · Chord tone":role==Role::extension?" · Extension":" · Altered extension");
                }
            }
        }
        if(drums&&foldAllDrums&&hasDrumGroups()&&drumFoldButtonBounds().contains(e.getPosition())){
            setTooltip(allDrumGroupsFolded()?"Expand all drum groups":"Collapse all drum groups");
            setMouseCursor(juce::MouseCursor::PointingHandCursor);return;
        }
        setTooltip(tip);
        if(splitTool){setMouseCursor(juce::MouseCursor::CrosshairCursor);return;}
        if(const auto target=clipTrimTarget(e.position);target.source){setMouseCursor(noteTrimCursor(target.edge>0));return;}
        int edge=0;if(contextualSelection()){if(!drums)if(const auto hit=contextHit(e.position);hit.note)edge=edgeAtRect(eventRect(*hit.note,*hit.source->midi),e.position);}else{const auto hit=hitNote(e.position);if(hit>=0)edge=edgeAt(notes[static_cast<std::size_t>(hit)],e.position);}setMouseCursor(edge?noteTrimCursor(edge>0):juce::MouseCursor::NormalCursor);}
    void mouseExit(const juce::MouseEvent&)override{if(!gesture)setMouseCursor(juce::MouseCursor::NormalCursor);}
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(surface));const auto bounds=g.getClipBounds();const int keyboardX=scrollX(),headerY=scrollY();g.setFont(owner.theme.font(10));
        const auto xAt=[&](mrs::Tick t){return railWidth()+static_cast<float>(static_cast<double>(t)/mrs::ppq)*beatWidth;};
        for(int row=0;row<rowCount();++row){const int y=ruler+row*static_cast<int>(rowHeight);if(y+rowHeight<bounds.getY()||y>bounds.getBottom())continue;const bool black=drums?drumRows.rows[static_cast<std::size_t>(row)].header||row%2!=0:isBlackKey(127-row);
            for(const auto& c:contextClips){const bool active=c.id==id;const float x=xAt(c.midi->start),right=xAt(c.midi->start+c.midi->length);g.setColour(juce::Colour(active?(black?0xff25292e:0xff30363c):(black?0xff202429:0xff292e33)));g.fillRect(x,static_cast<float>(y),right-x,rowHeight);g.setColour(juce::Colour(active?0xff41474d:0xff343a40));g.drawHorizontalLine(y,x,right);}}
        const auto project=owner.project();
        const double prelisten=!drums&&harmonyGuideEnabled()?owner.app.prelisten_ticks(track):0.;
        if(!drums&&harmonyGuideEnabled()){
            const auto from=mrs::Tick{0};
            const auto to=timelineEnd;
            const auto* bass=mrs::audio::bass_arranger(*project,track);
            const auto first=std::ranges::lower_bound(project->chords,std::max(static_cast<float>(bounds.getX()),xAt(from)),{},[&](const auto& c){return xAt(c.end);});
            for(auto at=first;at!=project->chords.end()&&at->start<to&&xAt(at->start)<bounds.getRight();++at){
                const auto harmony=mrs::chord_harmony(*at);
                if(!harmony)continue;
                const auto left=xAt(std::max(at->start,from)),width=xAt(std::min(at->end,to))-left;
                if(width<=0)continue;
                const auto context=mrs::audio::arranger_harmony_at(*project,at->start);
                const auto white=guideWhitePitchClasses(context,bass?bass->settings.key:std::nullopt);
                struct ClipSpan{float left,right;bool active;};
                std::vector<ClipSpan> spans;
                for(const auto& clipView:contextClips){
                    const auto& midi=*clipView.midi;
                    const auto a=std::max(left,xAt(midi.start));
                    const auto b=std::min(left+width,xAt(midi.start+midi.length));
                    if(b>a)spans.push_back({a,b,clipView.id==id});
                }
                for(int row=0;row<128;++row){
                    const auto y=ruler+row*rowHeight;
                    if(y+rowHeight<bounds.getY()||y>bounds.getBottom())continue;
                    const int pitch=127-row;
                    const bool dark=(white&(1u<<(pitch%12)))==0;
                    if(dark!=isBlackKey(pitch)){
                        // Replace only the backgrounds inside visible MIDI clips,
                        // keeping active/inactive styling and existing grid lines.
                        for(const auto& span:spans){
                            g.setColour(juce::Colour(span.active?(dark?0xff25292e:0xff30363c):(dark?0xff202429:0xff292e33)));
                            g.fillRect(span.left,y+1.f,span.right-span.left,rowHeight-1.f);
                        }
                    }
                    const auto colour=guideColour(*harmony,pitch);
                    if(colour.isTransparent())continue;
                    g.setColour(colour);
                    g.fillRect(left,static_cast<float>(y),width,rowHeight);
                }
            }
        }
        const auto gridFirst=std::max(mrs::Tick{0},static_cast<mrs::Tick>(std::floor(static_cast<double>(bounds.getX()-railWidth())/beatWidth*mrs::ppq)));
        const auto gridLast=std::min(timelineEnd,static_cast<mrs::Tick>(std::ceil(static_cast<double>(bounds.getRight()-railWidth())/beatWidth*mrs::ppq)));
        visitTimeGrid(gridFirst,gridLast,[&](mrs::Tick tick,bool meter,bool bar){
            const auto ink=juce::Colour(meter?(bar?outline:separatorColour):0xff30363c).withMultipliedAlpha(meter||snapGrid?1.f:.55f);
            g.setColour(ink);g.drawVerticalLine(juce::roundToInt(xAt(tick)),ruler,static_cast<float>(getHeight()));
        });
        g.saveState();g.reduceClipRegion(juce::Rectangle<int>(keyboardX+railWidth(),headerY+ruler,getWidth()-keyboardX-railWidth(),getHeight()-headerY-ruler));
        for(const auto& c:ghostClips){
            const auto& midi=*c.midi;
            const auto left=xAt(midi.start),right=xAt(midi.start+midi.length);
            if(right<=bounds.getX()||left>=bounds.getRight())continue;
            juce::Graphics::ScopedSaveState ghostState(g);
            g.reduceClipRegion(juce::Rectangle<float>{left,static_cast<float>(ruler),right-left,static_cast<float>(getHeight()-ruler)}.toNearestInt());
            const bool hit=ghostIsDrum(c);
            for(const auto& n:midi.notes){auto rect=ghostRect(n,midi,hit);if(rect.intersects(bounds.toFloat()))drawNote(g,*project,n,c,rect,false,.55f,hit,prelisten);}
        }
        for(const auto& c:contextClips){
            const auto& midi=*c.midi;const bool active=c.id==id;const auto& visibleNotes=active?notes:midi.notes;
            g.saveState();g.reduceClipRegion(juce::Rectangle<float>{xAt(midi.start),static_cast<float>(ruler),xAt(midi.start+midi.length)-xAt(midi.start),static_cast<float>(getHeight()-ruler)}.toNearestInt());
            for(const auto& n:visibleNotes){const auto rect=displayedRect(n,midi);if(rect.intersects(bounds.toFloat()))drawNote(g,*project,n,c,rect,active,1.f,std::nullopt,prelisten);}
             g.restoreState();
        }
        if(gesture==4){g.setColour(juce::Colours::skyblue.withAlpha(.15f));g.fillRect(box);g.setColour(juce::Colours::skyblue);g.drawRect(box,1);}
        if(gesture==clipTrimGesture&&dragged){
            const auto x=timelineX(trimPreview);
            g.setColour(juce::Colour(accent));g.drawLine(x,static_cast<float>(headerY+ruler),x,static_cast<float>(getHeight()),1.5f);
        }
        g.restoreState();
        if(drums)paintDrumRail(g,keyboardX,headerY+ruler);else paintKeyboard(g,keyboardX,headerY+ruler);
        g.setColour(juce::Colour(surface));g.fillRect(keyboardX,headerY,getWidth(),ruler);const auto p=owner.project();const auto visibleFirst=std::max(mrs::Tick{0},static_cast<mrs::Tick>((bounds.getX()-railWidth())/beatWidth*mrs::ppq));const auto visibleLast=std::min(timelineEnd,static_cast<mrs::Tick>((bounds.getRight()-railWidth())/beatWidth*mrs::ppq));int lastLabel=keyboardX+railWidth()-64;visitMeterGrid(p->time,visibleFirst,visibleLast,spacingForGrid(beatWidth),[&](mrs::Tick tick,mrs::MusicalPosition pos){const int x=static_cast<int>(xAt(tick));if(x-lastLabel>=32){g.setColour(juce::Colours::lightgrey);g.drawText(juce::String(pos.bar)+":"+juce::String(pos.beat),x+3,headerY,60,ruler,juce::Justification::centredLeft);lastLabel=x;}});
        if(drums&&foldAllDrums&&hasDrumGroups()){
            const auto button=drumFoldButtonBounds().toFloat();
            drawCard(g,button,juce::Colour(raised));
            const float cx=button.getCentreX(),cy=button.getCentreY();
            const bool expand=allDrumGroupsFolded();
            juce::Path chevrons;
            for(float center:{cy-4.f,cy+4.f}){
                chevrons.startNewSubPath(cx-5,center+(expand?-2.f:2.f));
                chevrons.lineTo(cx,center+(expand?2.f:-2.f));
                chevrons.lineTo(cx+5,center+(expand?-2.f:2.f));
            }
            g.setColour(juce::Colour(accent));g.strokePath(chevrons,juce::PathStrokeType(1.5f));
        }
        if(hasKeyboardFocus(true)){g.setColour(juce::Colours::skyblue);g.drawRect(getLocalBounds(),1);}
    }
    void mouseDown(const juce::MouseEvent& e) override{
        grabKeyboardFocus();sync();releaseNote();
        if(e.mods.isPopupMenu()){showNoteMenu(e);return;}
        if(!e.mods.isLeftButtonDown())return;
        if(drums&&foldAllDrums&&hasDrumGroups()&&drumFoldButtonBounds().contains(e.getPosition())){
            foldAllDrums(!allDrumGroupsFolded());return;
        }
        if(e.y>=scrollY()&&e.y<scrollY()+ruler&&e.x>=scrollX()+railWidth()){
            const auto p=owner.project();
            const auto raw=std::clamp(static_cast<mrs::Tick>(std::llround((e.position.x-railWidth())/beatWidth*mrs::ppq)),mrs::Tick{0},mrs::max_tick);
            // Ruler positions are global ticks, unlike note positions inside a clip.
            const auto tick=snapGrid?std::clamp(snapTime(raw),mrs::Tick{0},mrs::max_tick):raw;
            owner.run([&]{owner.app.seek(mrs::Timeline(p->time,p->sample_rate).to_samples(tick));});
            repaint();return;
        }
        if(const auto target=clipTrimTarget(e.position);target.source&&editable()){
            const auto expected=*target.source;cancel();trimExpected=expected;trimSide=target.edge;
            trimPreview=target.edge<0?expected.midi->start:expected.midi->start+expected.midi->length;
            gestureStore=owner.app.services().projects;trimRevision=gestureStore->state().revision;
            origin=e.position;dragged=false;gesture=clipTrimGesture;
            setMouseCursor(noteTrimCursor(trimSide>0));return;
        }
        if(contextualSelection()&&!splitTool&&e.x>=scrollX()+railWidth()&&e.y>=scrollY()+ruler){beginPianoPointer(e);return;}
        if(e.x>=scrollX()+railWidth()&&e.y>=scrollY()+ruler)for(const auto& c:contextClips)if(c.id!=id&&e.x>=railWidth()+static_cast<double>(c.midi->start)/mrs::ppq*beatWidth&&e.x<railWidth()+static_cast<double>(c.midi->start+c.midi->length)/mrs::ppq*beatWidth){
            // Preserve a neighbouring clip click; only a pointer drag becomes a marquee
            // over the active clip. Live and the split tool keep their old route.
            const auto neighbour=c.id;
            cancel();
            if(owner.standaloneLive||splitTool||!editable()){owner.activateClip(neighbour);return;}
            pendingNeighbour=neighbour;gestureStore=owner.app.services().projects;
            selectionBefore=selected;initialSelection=selected;
            if(!e.mods.isCtrlDown()&&!e.mods.isShiftDown())initialSelection.clear();
            origin=e.position;box={origin,origin};dragged=false;gesture=4;repaint();return;
        }
        if(drums&&e.x<scrollX()+railWidth()&&e.y>=scrollY()+ruler){
            if(const auto* r=drumRowAt(e.position.y)){
                if(r->header&&!r->group.value.empty()&&toggleDrumGroup){const auto group=r->group;toggleDrumGroup(group);}
                else if(r->pitch>=0&&editable())audition(r->pitch,100,r->channel);
            }return;
        }
        if(!editable())return;
        if(e.x<scrollX()+railWidth()){if(e.y>=scrollY()+ruler)if(const int pitch=keyboardPitchAt(e.getPosition());pitch>=0)audition(pitch,100,0);return; }
        cursor=position(e.position.x);if(!insideActive(e.position.x))return;
        const auto hit=hitNote(e.position,true);selectionBefore=selected;shiftRemove=false;dragged=false;copyIds.clear();copying=false;
        if(hit>=0){
            const auto& n=notes[static_cast<std::size_t>(hit)];
            if(splitTool){if(!visible(n))return;if(!selected.contains(n.id.value))selected={n.id.value};splitAt(cursor);return;}
            const bool velocityDrag=e.mods.isCtrlDown()&&(e.mods.isShiftDown()||e.mods.isAltDown());
            const bool additive=!velocityDrag&&(e.mods.isShiftDown()||(e.mods.isCtrlDown()&&!e.mods.isAltDown()));
            if(additive){shiftRemove=selected.contains(n.id.value);selected.insert(n.id.value);}
            else if(!selected.contains(n.id.value))selected={n.id.value};
            dragNote=n.id;origin=e.position;before=notes;beforeClip=clip;gestureStore=owner.app.services().projects;initialSelection=selected;
            const auto edge=edgeAt(n,e.position);copying=e.mods.isAltDown()&&!e.mods.isCtrlDown();
            gesture=velocityDrag?3:!visible(n)?6:copying?1:edge<0?5:edge>0?2:1;
             if(gesture!=3)for(const auto& item:before)if(!visible(item))initialSelection.erase(item.id.value);
            audition(n.pitch,n.velocity,n.channel,&n);
        }else{
            if(splitTool)return;
            if(!e.mods.isCtrlDown()&&!e.mods.isShiftDown())selected.clear();
            initialSelection=selected;origin=e.position;gesture=4;box={e.position,e.position};
        }
        repaint();
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override{
        if(splitTool)return;cancel();sync();if(!editable()||e.x<scrollX()+railWidth()||e.y<scrollY()+ruler||!e.mods.isLeftButtonDown())return;
        if(clipTrimTarget(e.position).source)return;
        if(contextualSelection())if(const auto hit=contextHit(e.position);hit.note){selected={hit.note->id.value};erase();return;}
        if(!insideActive(e.position.x))return;const auto hit=hitNote(e.position);if(hit>=0){selected={notes[static_cast<std::size_t>(hit)].id.value};erase();return;}
        if(drums&&contextualSelection())if(const auto* row=drumRowAt(e.position.y);row&&row->header&&row->closed){
            if(row->instrumentHeader)showFoldedArticulationMenu(e,*row,id,{},position(e.position.x));
            return;
        }
        auto next=notes;mrs::MidiNote n;n.id=mrs::new_id();n.start=position(static_cast<float>(e.x));n.length=std::min(snapGrid?grid:mrs::ppq/4,clip.source_offset+clip.length-n.start);n.pitch=juce::jlimit(0,127,127-(e.y-ruler)/static_cast<int>(rowHeight));n.velocity=100;n.channel=0;if(drums){const auto* r=drumRowAt(e.position.y);if(!r||r->pitch<0)return;n.pitch=r->pitch;n.channel=r->channel;}if(n.length<1)return;next.push_back(n);selected={n.id.value};submit(std::move(next));
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(gesture==clipTrimGesture){updateClipTrim(e);return;}
        if(!gesture||gesture==6)return;dragged=dragged||origin.getDistanceFrom(e.position)>4.f;
        if(gesture==4){if(pendingNeighbour&&!dragged)return;box=juce::Rectangle<float>(origin,e.position);selected=initialSelection;
            if(contextualSelection()){for(const auto& source:contextClips)for(const auto& n:source.midi->notes)if(noteDisplayedIn(n,*source.midi)&&contextVisibleRect(n,*source.midi).intersects(box))selected.insert(n.id.value);}
            else for(const auto& n:notes)if(noteDisplayed(n)&&visibleRect(n).intersects(box))selected.insert(n.id.value);
            repaintSelection();return;}
        if(!dragged)return;
        if(!beforeContext.empty()){dragPianoContext(e);return;}
        shiftRemove=false;notes=before;
        const auto dt=static_cast<mrs::Tick>(std::llround((e.position.x-origin.x)/beatWidth*mrs::ppq));const bool useSnap=snapGrid&&!e.mods.isShiftDown();
        auto snapped=useSnap?snapTime(dt):dt;
        if(gesture==1){
            if(!e.mods.isShiftDown()&&std::abs(e.position.x-origin.x)<12.f)snapped=0;
            else if(useSnap){const auto anchor=std::find_if(before.begin(),before.end(),[&](const auto& n){return n.id==dragNote;});if(anchor!=before.end()){const auto global=clip.start+anchor->start-clip.source_offset;snapped=snapTime(global+dt)-global;}}
        }
        if(gesture==3){const int dv=static_cast<int>(std::lround((origin.y-e.position.y)*.7f));for(auto& n:notes)if(initialSelection.contains(n.id.value))n.velocity=juce::jlimit(1,127,n.velocity+dv);}
        else{
            mrs::Tick low=-mrs::max_tick,high=mrs::max_tick;int pitchLow=-127,pitchHigh=127;
            for(const auto& n:before)if(initialSelection.contains(n.id.value)){
                const auto left=std::min(clip.source_offset,n.start),right=std::max(clip.source_offset+clip.length,n.start+n.length);
                low=std::max(low,gesture==2?1-n.length:left-n.start);
                high=std::min(high,gesture==5?n.length-1:right-n.start-n.length);
                pitchLow=std::max(pitchLow,-n.pitch);pitchHigh=std::min(pitchHigh,127-n.pitch);
            }
            const auto delta=std::clamp(snapped,low,std::max(low,high));const int dp=juce::jlimit(pitchLow,pitchHigh,static_cast<int>(std::lround((origin.y-e.position.y)/rowHeight)));
            int rowDelta=drums&&gesture==1?rowAt(e.position.y)-rowAt(origin.y):0;
            if(rowDelta)for(const auto& n:before)if(initialSelection.contains(n.id.value)&&!drumTarget(n,rowDelta)){rowDelta=0;break;}
            const auto movePitch=[&](mrs::MidiNote& n){if(!drums)n.pitch+=dp;else if(rowDelta)if(const auto address=drumTarget(n,rowDelta)){n.pitch=address->first;n.channel=address->second;}};
            if(copying&&(delta||(drums?rowDelta:dp))){
                selected.clear();
                for(auto n:before)if(initialSelection.contains(n.id.value)){if(!copyIds.contains(n.id.value))copyIds[n.id.value]=mrs::new_id();n.id=copyIds[n.id.value];n.start+=delta;movePitch(n);selected.insert(n.id.value);notes.push_back(n);}
            }else{
                selected=initialSelection;
                if(!copying)for(auto& n:notes)if(initialSelection.contains(n.id.value)){if(gesture==2)n.length+=delta;else if(gesture==5){n.start+=delta;n.length-=delta;}else{n.start+=delta;movePitch(n);}}
            }
        }
        if(gesture==1){const auto soundingId=copyIds.contains(dragNote.value)?copyIds.at(dragNote.value):dragNote;for(const auto& n:notes)if(n.id==soundingId&&(n.pitch!=sounding||n.channel!=soundChannel)){releaseNote();audition(n.pitch,n.velocity,n.channel,&n);break;}}
        repaintSelection();
    }
    void mouseUp(const juce::MouseEvent& e) override{
        if(gesture==clipTrimGesture){finishClipTrim(e);return;}
        // A fast drag can deliver its final displacement only at mouse-up.
        // Never interpret that as a click that activates the neighbouring clip.
        if(gesture==4&&contextualSelection()&&origin.getDistanceFrom(e.position)>4.f)mouseDrag(e);
        constexpr int normalReleaseMs=70,quickTapMs=150,quickPreviewMs=2000;
        // Extend only a short tap; held notes and edit drags keep their usual fade.
        const int heldMs=e.getLengthOfMousePress();
        const bool quickTap=heldMs<quickTapMs&&!(gesture&&dragged);
        releaseNote(gesture==3&&dragged?velocityPreviewTailMs:static_cast<unsigned>(quickTap?quickPreviewMs-heldMs:normalReleaseMs));
        if(pendingNeighbour){
            const auto neighbour=*pendingNeighbour;pendingNeighbour.reset();
            const bool current=gestureStore==owner.app.services().projects;
            if(!current){cancel();sync();return;}
            if(!dragged){gesture=0;gestureStore.reset();owner.activateClip(neighbour);return;}
        }
        if(gesture&&gesture!=4&&!beforeContext.empty()){
            std::vector<BatchEdit> edits;
            for(std::size_t i=0;i<beforeContext.size();++i)if(beforeContext[i].midi->notes!=contextClips[i].midi->notes||
                (copying&&std::ranges::any_of(beforeContext[i].midi->notes,[&](const auto& n){return initialSelection.contains(n.id.value);})))
                edits.push_back({beforeContext[i],contextClips[i].midi->notes});
            contextClips=std::move(beforeContext);beforeContext.clear();notes=before;gesture=0;
            if(shiftRemove&&!dragged)selected.erase(dragNote.value);
            if(dragged){
                if(owner.app.services().projects!=gestureStore){selected=selectionBefore;report("Project changed during gesture; preview cancelled");sync();}
                else if(!submitBatch(std::move(edits))){selected=selectionBefore;sync();}
            }
        }
        else if(gesture&&gesture!=4){
            auto next=notes;notes=before;gesture=0;
            if(shiftRemove&&!dragged)selected.erase(dragNote.value);
            if(dragged){
                const auto p=owner.project();const auto at=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});
                if(owner.app.services().projects==gestureStore&&at!=p->clips.end()&&at->midi&&*at->midi==beforeClip)submit(std::move(next));
                else{selected=selectionBefore;report("Notes or project changed during gesture; preview cancelled");sync();}
            }
        }
        gesture=0;gestureStore.reset();beforeContext.clear();copying=false;copyIds.clear();shiftRemove=false;if(!riffProjectionProject)updateRiffProjection(owner.project());repaintSelection();
    }
    void visibilityChanged() override{if(!isShowing())cancel();}
    void focusLost(FocusChangeType) override{cancel();}
    bool keyStateChanged(bool) override{
        releaseQuantizeKey();
        if(!juce::KeyPress::isKeyCurrentlyDown('G'))grooveKeyHeld=false;
        const bool down=juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey);
        if(!down){owner.spaceKey(false);return false;}
        if(juce::Component::getCurrentlyModalComponent()||juce::ModifierKeys::getCurrentModifiersRealtime().isAnyModifierKeyDown())return false;
        return keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));
    }
    bool keyPressed(const juce::KeyPress& key) override{
        const int code=key.getKeyCode();const auto mods=key.getModifiers();
        if(code==juce::KeyPress::spaceKey&&!mods.isAnyModifierKeyDown()){
            if(juce::Component::getCurrentlyModalComponent())return false;
            owner.spaceKey(true,owner.view.midiResumePlayback,[this]{cancel();repaint();});return true;
        }
        if(!owner.standaloneLive&&!mods.isAnyModifierKeyDown()&&(code=='Q'||code=='q')){
            if(juce::Component::getCurrentlyModalComponent())return false;
            releaseQuantizeKey();if(!quantizeKeyHeld){quantizeKeyHeld=juce::KeyPress::isKeyCurrentlyDown('Q');quantize();}return true;
        }
        if(applyRememberedGroove&&!mods.isAnyModifierKeyDown()&&(code=='G'||code=='g')){
            if(juce::Component::getCurrentlyModalComponent())return false;
            const bool down=juce::KeyPress::isKeyCurrentlyDown('G');
            if(!down)grooveKeyHeld=false;
            if(!grooveKeyHeld){grooveKeyHeld=down;applyRememberedGroove();}
            return true;
        }
        if(!owner.standaloneLive&&mods.isCtrlDown()&&!mods.isAltDown()&&!mods.isShiftDown()&&(code=='G'||code=='g')){
            if(juce::Component::getCurrentlyModalComponent())return false;
            cancel();const bool handled=owner.toggleSelectedRiffAdapt(id);sync();if(handled&&changed)changed();return handled;
        }
        if(code==juce::KeyPress::escapeKey){cancel();return true;}
        if(!mods.isAnyModifierKeyDown()&&(code=='1'||code=='3')){setSplitTool(code=='3');return true;}
        if(mods.isCtrlDown()&&!mods.isAltDown()){
            if(code=='A'){selectVisible();return true;}
            if(code=='C'){copy();return true;}if(code=='V'){paste();return true;}
            if(code=='Z'||code=='Y'){cancel();owner.run([&]{if(code=='Y'||mods.isShiftDown())owner.app.redo();else owner.app.undo();owner.refresh();});sync();if(changed)changed();return true;}
        }
        if((code==juce::KeyPress::upKey||code==juce::KeyPress::downKey)&&!mods.isAltDown()&&(!mods.isCtrlDown()||mods.isShiftDown())){
            const bool up=code==juce::KeyPress::upKey;
            if(drums&&!mods.isAnyModifierKeyDown())stepDrumRows(up?-1:1);
            else transpose((up?1:-1)*(mods.isShiftDown()?12:1),mods.isCtrlDown()&&mods.isShiftDown());
            return true;
        }
        if(!mods.isAnyModifierKeyDown()&&code=='D'){duplicate();return true;}
        if(!mods.isAnyModifierKeyDown()&&code=='S'){splitAt(cursor);return true;}
        if(code==juce::KeyPress::deleteKey||code==juce::KeyPress::backspaceKey){erase();return true;}return false;
    }
    void copy(){cancel();sync();owner.noteClipboard.clear();
        if(contextualSelection()&&hasContextSelection()){
            for(const auto& source:contextClips)for(auto n:source.midi->notes)if(selected.contains(n.id.value)&&noteEditableIn(n,*source.midi)){n.start+=source.midi->start-source.midi->source_offset;owner.noteClipboard.push_back(n);}
        }else for(const auto& n:notes)if((!drums||visible(n))&&selected.contains(n.id.value))owner.noteClipboard.push_back(n);
    }
    void paste(){
        cancel();sync();if(!editable()||owner.noteClipboard.empty())return;
        const auto& source=owner.noteClipboard;
        if(drums&&std::any_of(source.begin(),source.end(),[&](const auto& n){return !drumAddressVisible(n);})){report("Show the destination rows before pasting notes");return;}
        const auto begin=std::min_element(source.begin(),source.end(),[](const auto& a,const auto& b){return a.start<b.start;})->start;
        for(const auto& n:source)if(n.start-begin>mrs::max_tick-cursor||n.length>clip.source_offset+clip.length-(cursor+n.start-begin)){report("Pasted group must fit inside the MIDI clip");return;}
        auto next=notes;selected.clear();for(auto n:source){n.id=mrs::new_id();n.start=cursor+n.start-begin;selected.insert(n.id.value);next.push_back(n);}submit(std::move(next));
    }
    mrs::Tick duplicateDelta(mrs::Tick first,mrs::Tick last,std::size_t count) const{
        if(owner.standaloneLive)return last-first;
        const auto p=owner.project();
        const mrs::Timeline time(p->time,p->sample_rate);
        return musicalDuplicateDelta(time,first,last,count,nextNoteGridDelta(visibleGridSpec(),first));
    }
    void duplicate(){
        cancel();sync();if(!editable()||selected.empty())return;
        if(contextualSelection()&&hasContextSelection()){
            mrs::Tick first=mrs::max_tick,last=-mrs::max_tick;std::size_t count{};
            for(const auto& source:contextClips)for(const auto& n:source.midi->notes)if(selected.contains(n.id.value)&&noteEditableIn(n,*source.midi)){const auto tick=source.midi->start+n.start-source.midi->source_offset;first=std::min(first,tick);last=std::max(last,tick+n.length);++count;}
            if(first==mrs::max_tick)return;
            const auto offset=duplicateDelta(first,last,count);if(offset<1)return;
            std::set<std::string> result;std::vector<BatchEdit> edits;
            for(const auto& source:contextClips){auto next=source.midi->notes;for(auto n:source.midi->notes)if(selected.contains(n.id.value)&&noteEditableIn(n,*source.midi)){
                if(offset>source.midi->source_offset+source.midi->length-n.start-n.length){report("Duplicated group must fit inside each MIDI clip");return;}
                n.start+=offset;
                if(std::ranges::any_of(next,[&](const auto& other){return other.start==n.start&&other.pitch==n.pitch&&other.channel==n.channel;})){report("Duplicated notes collide at the destination");return;}
                n.id=mrs::new_id();result.insert(n.id.value);next.push_back(n);}
                if(next!=source.midi->notes)edits.push_back({source,std::move(next)});
            }
            if(submitBatch(std::move(edits))){selected=std::move(result);repaintSelection();}return;
        }
        mrs::Tick begin=mrs::max_tick,end{};std::size_t count{};for(const auto& n:notes)if((!drums||visible(n))&&selected.contains(n.id.value)){begin=std::min(begin,n.start);end=std::max(end,n.start+n.length);++count;}
        if(!count)return;
        const auto delta=duplicateDelta(clip.start+begin-clip.source_offset,clip.start+end-clip.source_offset,count);if(delta<1)return;
        for(const auto& n:notes)if((!drums||visible(n))&&selected.contains(n.id.value)&&delta>clip.source_offset+clip.length-n.start-n.length){report("Duplicated group must fit inside the MIDI clip");return;}
        auto next=notes;std::set<std::string> result;for(auto n:notes)if((!drums||visible(n))&&selected.contains(n.id.value)){
            n.start+=delta;
            if(std::ranges::any_of(next,[&](const auto& other){return other.start==n.start&&other.pitch==n.pitch&&other.channel==n.channel;})){report("Duplicated notes collide at the destination");return;}
            n.id=mrs::new_id();result.insert(n.id.value);next.push_back(n);
        }selected=std::move(result);submit(std::move(next));
    }
    void stepDrumRows(int direction){
        cancel();sync();if(!editable()||selected.empty())return;
        std::optional<mrs::MidiNote> preview;
        const auto move=[&](std::vector<mrs::MidiNote>& next){
            for(auto& n:next)if(selected.contains(n.id.value)){
                const int originRow=rowOf(n);
                if(originRow<0){report("Expand the selected drum rows before moving notes");return false;}
                std::optional<DrumGridRows::Address> address;
                for(int row=originRow+direction;row>=0&&row<rowCount();row+=direction){
                    const auto& target=drumRows.rows[static_cast<std::size_t>(row)];
                    if(target.header && target.group.value.empty())break; // keep Unmapped separate
                    if((address=drumTarget(n,row-originRow)))break;
                }
                if(!address)return false;
                n.pitch=address->first;n.channel=address->second;
                if(!preview)preview=n;
            }
            return true;
        };
        if(contextualSelection()){
            std::vector<BatchEdit> edits;
            for(auto it=contextClips.rbegin();it!=contextClips.rend();++it){const auto& source=*it;auto next=source.midi->notes;if(!move(next))return;
                if(next!=source.midi->notes)edits.push_back({source,std::move(next)});}
            if(!edits.empty()&&submitBatch(std::move(edits))&&preview){audition(preview->pitch,preview->velocity,preview->channel,&*preview);releaseNote(velocityPreviewTailMs);}
            return;
        }
        auto next=notes;if(move(next)&&next!=notes)submit(std::move(next));
    }
    void transpose(int delta,bool copyNotes){
        cancel();sync();if(!editable()||selected.empty())return;
        if(contextualSelection()){
            for(const auto& source:contextClips)for(auto n:source.midi->notes)if(selected.contains(n.id.value)&&noteEditableIn(n,*source.midi)){
                if(n.pitch+delta<0||n.pitch+delta>127){report("The whole note group must stay within MIDI pitches 0..127");return;}
                n.pitch+=delta;if(!drumAddressVisible(n)){report("Target pitch is outside the visible drum rows");return;}
            }
            std::vector<BatchEdit> edits;std::set<std::string> result;std::optional<mrs::MidiNote> preview;
            // Active clip first for an audition anchor; if only neighbours are
            // selected, use their first selected note on this same track.
            for(auto at=contextClips.rbegin();at!=contextClips.rend();++at){
                const auto& source=*at;auto next=source.midi->notes;
                for(std::size_t i=0;i<source.midi->notes.size();++i){auto n=source.midi->notes[i];if(!selected.contains(n.id.value)||!noteEditableIn(n,*source.midi))continue;
                    n.pitch+=delta;
                    if(copyNotes){n.id=mrs::new_id();next.push_back(n);}else next[i]=n;
                    result.insert(n.id.value);if(!preview)preview=n;
                }
                if(next!=source.midi->notes)edits.push_back({source,std::move(next)});
            }
            if(!edits.empty()&&submitBatch(std::move(edits))){selected=std::move(result);if(preview){audition(preview->pitch,preview->velocity,preview->channel,&*preview);releaseNote(velocityPreviewTailMs);}repaintSelection();}return;
        }
        for(const auto& n:notes)if((!drums||visible(n))&&selected.contains(n.id.value)&&(n.pitch+delta<0||n.pitch+delta>127)){report("The whole note group must stay within MIDI pitches 0..127");return;}
        if(drums)for(auto n:notes)if((!drums||visible(n))&&selected.contains(n.id.value)){n.pitch+=delta;if(!drumAddressVisible(n)){report("Target pitch is outside the visible drum rows");return;}}
        auto next=notes;if(copyNotes){std::set<std::string> result;for(auto n:notes)if((!drums||visible(n))&&selected.contains(n.id.value)){n.id=mrs::new_id();n.pitch+=delta;result.insert(n.id.value);next.push_back(n);}selected=std::move(result);}
        else for(auto& n:next)if((!drums||visible(n))&&selected.contains(n.id.value))n.pitch+=delta;
        submit(std::move(next));
    }
    void splitAt(mrs::Tick cut){
        cancel();sync();if(!editable()||selected.empty())return;
        if(contextualSelection()&&hasContextSelection()){
            const auto global=clip.start+cut-clip.source_offset;auto result=selected;std::vector<BatchEdit> edits;
            for(const auto& source:contextClips){const auto& midi=*source.midi;const auto local=global-midi.start+midi.source_offset;auto next=midi.notes;
                for(std::size_t i=0;i<midi.notes.size();++i){const auto& n=midi.notes[i];if(selected.contains(n.id.value)&&noteEditableIn(n,midi)&&local>n.start&&local<n.start+n.length){auto right=n;right.id=mrs::new_id();right.start=local;right.length=n.start+n.length-local;next[i].length=local-n.start;next.push_back(right);result.insert(right.id.value);}}
                if(next!=midi.notes)edits.push_back({source,std::move(next)});
            }
            if(submitBatch(std::move(edits))){selected=std::move(result);repaintSelection();}return;
        }
        auto next=notes;std::set<std::string> result=selected;
        for(std::size_t i=0;i<notes.size();++i){const auto& n=notes[i];if((!drums||visible(n))&&selected.contains(n.id.value)&&cut>n.start&&cut<n.start+n.length){auto right=n;right.id=mrs::new_id();right.start=cut;right.length=n.start+n.length-cut;next[i].length=cut-n.start;next.push_back(right);result.insert(right.id.value);}}
        selected=std::move(result);submit(std::move(next));
    }
    void erase(){cancel();sync();if(!editable())return;
        if(contextualSelection()&&(drums||hasContextSelection())){
            std::vector<BatchEdit> edits;for(const auto& source:contextClips){auto next=source.midi->notes;std::erase_if(next,[&](const auto& n){return selected.contains(n.id.value)&&(drums?noteTimeEditableIn(n,*source.midi):noteEditableIn(n,*source.midi));});if(next!=source.midi->notes)edits.push_back({source,std::move(next)});}
            if(submitBatch(std::move(edits)))selected.clear();repaintSelection();return;
        }
        auto next=notes;std::erase_if(next,[&](const auto& n){return (!drums||visible(n))&&selected.contains(n.id.value);});submit(std::move(next));selected.clear();repaintSelection();}
    void cancel(){releaseNote();if(gesture&&gesture!=clipTrimGesture){if(gesture!=4)notes=before;selected=selectionBefore;}if(!beforeContext.empty()){contextClips=std::move(beforeContext);beforeContext.clear();}gesture=0;trimExpected.reset();pendingNeighbour.reset();gestureStore.reset();copying=false;shiftRemove=false;copyIds.clear();if(!riffProjectionProject)updateRiffProjection(owner.project());repaintSelection();}
private:
    bool grooveEligible(const mrs::MidiNote& n,const mrs::MidiClip& midi)const{
        return selected.contains(n.id.value)&&n.start>=midi.source_offset&&n.start<midi.source_offset+midi.length
            &&noteTimeEditableIn(n,midi);
    }
    friend void stateBusySmoke();
    friend void pianoRoll214Smoke();
    friend void articulationSmoke();
    friend void drumGridSmoke();
    Desktop& owner;mrs::Id id,track,dragNote;int gesture{};juce::Point<float> origin;juce::Rectangle<float> box;std::set<std::string> initialSelection;std::vector<mrs::MidiNote> before;mrs::MidiClip beforeClip;
    bool copying{},dragged{},shiftRemove{};
    static constexpr int clipTrimGesture=7;
    std::optional<mrs::Clip> trimExpected;
    mrs::Tick trimPreview{};
    std::uint64_t trimRevision{};
    int trimSide{};
    struct ClipTrimTarget{const mrs::Clip* source{};int edge{};};
    ClipTrimTarget clipTrimTarget(juce::Point<float> point)const{
        constexpr float depth=14.f,threshold=5.f;
        if(owner.standaloneLive||splitTool||id.value.empty()||owner.app.recording()||
           point.x<scrollX()+railWidth()||point.y<scrollY()+ruler||point.y>=scrollY()+ruler+depth)return {};
        ClipTrimTarget result;float distance=threshold;
        for(auto source=contextClips.rbegin();source!=contextClips.rend();++source){
            const auto& midi=*source->midi;
            for(const int edge:{-1,1}){
                const auto x=timelineX(edge<0?midi.start:midi.start+midi.length);
                const auto dx=std::abs(point.x-x);
                if(dx<distance){distance=dx;result={&*source,edge};}
            }
        }
        // A visible diamond fragment must remain draggable even in the top row.
        if(result.source&&drums&&contextHit(point).note)return {};
        return result;
    }
    void updateClipTrim(const juce::MouseEvent& e){
        if(!trimExpected)return;
        dragged=dragged||std::abs(e.position.x-origin.x)>3.f;
        if(!dragged)return;
        const auto& midi=*trimExpected->midi;
        const auto end=midi.start+midi.length;
        const auto initial=trimSide<0?midi.start:end;
        const auto movement=static_cast<mrs::Tick>(std::llround((e.position.x-origin.x)/beatWidth*mrs::ppq));
        auto candidate=std::clamp(initial+movement,mrs::Tick{0},mrs::max_tick);
        if(snapGrid&&!e.mods.isShiftDown())candidate=snapTime(candidate);
        trimPreview=trimSide<0?std::clamp(candidate,mrs::Tick{0},end-1):std::clamp(candidate,midi.start+1,mrs::max_tick);
        repaint();
    }
    void finishClipTrim(const juce::MouseEvent& e){
        updateClipTrim(e);
        auto expected=std::move(trimExpected);trimExpected.reset();
        const auto target=trimPreview;
        const bool left=trimSide<0;
        const bool current=gestureStore&&gestureStore==owner.app.services().projects&&gestureStore->state().revision==trimRevision;
        gesture=0;gestureStore.reset();
        if(expected&&dragged&&current){
            const auto& midi=*expected->midi;
            const auto initial=left?midi.start:midi.start+midi.length;
            const auto project=owner.project();const mrs::Timeline time(project->time,project->sample_rate);
            const auto delta=time.to_samples(target)-time.to_samples(initial);
            if(delta){
                owner.run([&]{owner.app.trim_clips({*expected},delta,left);});
                sync();if(changed)changed();
            }
        }
        mouseMove(e);repaint();
    }
    std::optional<mrs::Id> pendingNeighbour;
    std::vector<mrs::Clip> beforeContext;
    bool hasContextSelection()const{
        for(const auto& source:contextClips)if(source.id!=id)for(const auto& n:source.midi->notes)if(selected.contains(n.id.value))return true;
        return false;
    }
    struct ContextHit {const mrs::Clip* source{};const mrs::MidiNote* note{};};
    juce::Rectangle<float> contextVisibleRect(const mrs::MidiNote& n,const mrs::MidiClip& midi)const{
        const float left=std::max(static_cast<float>(scrollX()+railWidth()),railWidth()+static_cast<float>(midi.start)/mrs::ppq*beatWidth);
        const float right=railWidth()+static_cast<float>(midi.start+midi.length)/mrs::ppq*beatWidth;
        return displayedRect(n,midi).getIntersection({left,static_cast<float>(scrollY()+ruler),std::max(0.f,right-left),static_cast<float>(getHeight()-scrollY()-ruler)});
    }
    ContextHit contextHit(juce::Point<float> point)const{
        if(point.x<scrollX()+railWidth()||point.y<scrollY()+ruler)return {};
        for(auto source=contextClips.rbegin();source!=contextClips.rend();++source){
            const auto& items=source->id==id?notes:source->midi->notes;
            for(auto n=items.rbegin();n!=items.rend();++n)if(contextVisibleRect(*n,*source->midi).contains(point))return {&*source,&*n};
        }
        return {};
    }
    static int edgeAtRect(juce::Rectangle<float> rect,juce::Point<float> point){
        if(!rect.contains(point))return 0;
        const auto left=point.x-rect.getX(),right=rect.getRight()-point.x;
        return std::min(left,right)<std::min(6.f,rect.getWidth()/3)?(left<=right?-1:1):0;
    }
    void beginPianoPointer(const juce::MouseEvent& e){
        cancel();sync();if(!editable())return;
        cursor=position(e.position.x);selectionBefore=selected;origin=e.position;dragged=false;shiftRemove=false;copying=false;copyIds.clear();
        gestureStore=owner.app.services().projects;
        if(const auto hit=contextHit(e.position);hit.note){
            const auto& n=*hit.note;const auto& midi=*hit.source->midi;
            const bool velocityDrag=e.mods.isCtrlDown()&&(e.mods.isShiftDown()||e.mods.isAltDown());
            const bool additive=!velocityDrag&&(e.mods.isShiftDown()||(e.mods.isCtrlDown()&&!e.mods.isAltDown()));
            if(additive){shiftRemove=selected.contains(n.id.value);selected.insert(n.id.value);}
            else if(!selected.contains(n.id.value))selected={n.id.value};
            dragNote=n.id;before=notes;beforeClip=clip;initialSelection=selected;
            beforeContext=contextClips;
            const auto edge=drums?0:edgeAtRect(eventRect(n,midi),e.position);copying=e.mods.isAltDown()&&!e.mods.isCtrlDown();
            gesture=velocityDrag?3:!noteDisplayedIn(n,midi)?6:copying?1:edge<0?5:edge>0?2:1;
            for(const auto& source:contextClips)for(const auto& item:source.midi->notes)
                if(((drums||gesture!=3)&&!noteDisplayedIn(item,*source.midi))||(gesture!=3&&!(gesture==1?noteDisplayedIn(item,*source.midi):noteEditableIn(item,*source.midi))))initialSelection.erase(item.id.value);
            audition(n.pitch,n.velocity,n.channel,&n);
        }else{
            // Empty neighbouring background may activate on a genuine click,
            // but no clip selection occurs at press or during the marquee.
            const bool additive=e.mods.isCtrlDown()||e.mods.isShiftDown();
            if(!additive){
                selected.clear();
                if(!insideActive(e.position.x))for(auto source=contextClips.rbegin();source!=contextClips.rend();++source){
                    if(source->id==id)continue;
                    const float left=railWidth()+static_cast<float>(source->midi->start)/mrs::ppq*beatWidth;
                    const float right=railWidth()+static_cast<float>(source->midi->start+source->midi->length)/mrs::ppq*beatWidth;
                    if(e.position.x>=left&&e.position.x<right){pendingNeighbour=source->id;break;}
                }
            }
            initialSelection=selected;gesture=4;box={origin,origin};
        }
        repaintSelection();
    }
    void dragPianoContext(const juce::MouseEvent& e){
        shiftRemove=false;contextClips=beforeContext;notes=before;
        const auto dt=static_cast<mrs::Tick>(std::llround((e.position.x-origin.x)/beatWidth*mrs::ppq));const bool useSnap=snapGrid&&!e.mods.isShiftDown();
        auto snapped=dt;
        const mrs::Clip* anchorClip=nullptr;
        for(const auto& source:beforeContext){
            const auto& midi=*source.midi;
            const auto anchor=std::ranges::find(midi.notes,dragNote,&mrs::MidiNote::id);
            if(anchor==midi.notes.end())continue;
            anchorClip=&source;
            const auto edge=midi.start+anchor->start-midi.source_offset+(gesture==2?anchor->length:0);
            if(useSnap)snapped=snapTime(edge+dt)-edge;
            break;
        }
        mrs::MidiClip* destination=nullptr;
        if(gesture==1&&anchorClip){
            const auto tick=static_cast<mrs::Tick>(std::floor((e.position.x-railWidth())/beatWidth*mrs::ppq));
            for(auto it=contextClips.rbegin();it!=contextClips.rend();++it){
                auto& midi=*it->midi;
                if(tick<midi.start||tick>=midi.start+midi.length)continue;
                if(it->id!=anchorClip->id)destination=&midi;
                break;
            }
        }
        if(destination){
            // One timeline delta, independent of each clip's source trim.
            mrs::Tick low=-mrs::max_tick,high=mrs::max_tick;
            std::vector<mrs::MidiNote> incoming;
            for(const auto& source:beforeContext){
                const auto& midi=*source.midi;
                for(auto n:midi.notes)if(initialSelection.contains(n.id.value)){
                    n.start+=midi.start-midi.source_offset-destination->start+destination->source_offset;
                    low=std::max(low,destination->source_offset-n.start);
                    high=std::min(high,destination->source_offset+destination->length-n.start-n.length);
                    incoming.push_back(n);
                }
            }
            selected=initialSelection;
            if(!incoming.empty()){
                // A short target expands on commit instead of truncating the group.
                const auto delta=std::clamp(snapped,low,std::max(low,high));
                destination->length+=std::max(mrs::Tick{},delta-high);
                if(!copying)for(auto& source:contextClips)
                    std::erase_if(source.midi->notes,[&](const auto& n){return initialSelection.contains(n.id.value);});
                selected.clear();
                for(auto n:incoming){
                    if(copying){
                        if(!copyIds.contains(n.id.value))copyIds[n.id.value]=mrs::new_id();
                        n.id=copyIds.at(n.id.value);
                    }
                    n.start+=delta;
                    selected.insert(n.id.value);
                    destination->notes.push_back(n);
                }
            }
        }else if(gesture==3){
            const int dv=static_cast<int>(std::lround((origin.y-e.position.y)*.7f));
            for(auto& source:contextClips)for(auto& n:source.midi->notes)if(initialSelection.contains(n.id.value))n.velocity=juce::jlimit(1,127,n.velocity+dv);
        }else{
            mrs::Tick low=-mrs::max_tick,high=mrs::max_tick;int pitchLow=-127,pitchHigh=127;
            for(const auto& source:beforeContext){const auto& midi=*source.midi;
                for(const auto& n:midi.notes)if(initialSelection.contains(n.id.value)){
                    const auto left=std::min(midi.source_offset,n.start),right=std::max(midi.source_offset+midi.length,n.start+n.length);
                    low=std::max(low,gesture==2?1-n.length:left-n.start);high=std::min(high,gesture==5?n.length-1:right-n.start-n.length);
                    pitchLow=std::max(pitchLow,-n.pitch);pitchHigh=std::min(pitchHigh,127-n.pitch);
                }
            }
            const auto delta=std::clamp(snapped,low,std::max(low,high));const int dp=juce::jlimit(pitchLow,pitchHigh,static_cast<int>(std::lround((origin.y-e.position.y)/rowHeight)));
            int rowDelta=drums&&gesture==1?rowAt(e.position.y)-rowAt(origin.y):0;
            if(rowDelta)for(const auto& source:beforeContext)for(const auto& n:source.midi->notes)
                if(initialSelection.contains(n.id.value)&&!drumTarget(n,rowDelta)){rowDelta=0;break;}
            const auto movePitch=[&](mrs::MidiNote& n){if(!drums)n.pitch+=dp;else if(rowDelta)if(const auto address=drumTarget(n,rowDelta)){n.pitch=address->first;n.channel=address->second;}};
            if(copying&&(delta||(drums?rowDelta:dp))){
                selected.clear();for(std::size_t i=0;i<contextClips.size();++i)for(auto n:beforeContext[i].midi->notes)if(initialSelection.contains(n.id.value)){
                    if(!copyIds.contains(n.id.value))copyIds[n.id.value]=mrs::new_id();n.id=copyIds[n.id.value];n.start+=delta;movePitch(n);selected.insert(n.id.value);contextClips[i].midi->notes.push_back(n);
                }
            }else{
                selected=initialSelection;
                if(!copying)for(auto& source:contextClips)for(auto& n:source.midi->notes)if(initialSelection.contains(n.id.value)){
                    if(gesture==2)n.length+=delta;else if(gesture==5){n.start+=delta;n.length-=delta;}else{n.start+=delta;movePitch(n);}
                }
            }
        }
        for(const auto& source:contextClips)if(source.id==id){notes=source.midi->notes;break;}
        updateRiffGestureProjection();
        if(gesture==1){const auto soundingId=copyIds.contains(dragNote.value)?copyIds.at(dragNote.value):dragNote;for(const auto& source:contextClips)for(const auto& n:source.midi->notes)if(n.id==soundingId&&(n.pitch!=sounding||displayedPitch(n)!=outputPitch||n.channel!=soundChannel)){releaseNote();audition(n.pitch,n.velocity,n.channel,&n);}}
        repaintSelection();
    }
    std::set<std::string> selectionBefore;
    std::map<std::string,mrs::Id> copyIds;
    std::shared_ptr<mrs::IProjectStore> gestureStore;
    std::shared_ptr<const mrs::Project> rowProject;
    mrs::Id rowTrack;
    DrumGridRows drumRows;
    mrs::MidiNoteColorMode trackNoteColorMode{mrs::MidiNoteColorMode::velocity};
    int rowCount() const{return drums?static_cast<int>(drumRows.rows.size()):128;}
    int rowOf(const mrs::MidiNote& n) const{return drums?drumRows.index(n.pitch,n.channel):127-displayedPitch(n);}
    int rowAt(float y) const{return static_cast<int>(std::floor((y-ruler)/rowHeight));}
    const DrumGridRows::Row* drumRowAt(float y) const{
        const int row=rowAt(y);return row>=0&&row<rowCount()?&drumRows.rows[static_cast<std::size_t>(row)]:nullptr;
    }
    std::optional<DrumGridRows::Address> drumTarget(const mrs::MidiNote& note,int delta) const{
        const int originRow=rowOf(note);if(originRow<0)return {}; // folded diamonds cannot change articulation by dragging
        const int row=originRow+delta;if(row<0||row>=rowCount())return {};
        if (rowOf(note)==row) return DrumGridRows::Address{note.pitch,note.channel};
        const auto& r=drumRows.rows[static_cast<std::size_t>(row)];if(r.pitch<0)return {};
        return DrumGridRows::Address{r.pitch,drumRows.index(r.pitch,note.channel)==row?note.channel:r.channel};
    }
    std::uint64_t liveActivity{};
    int liveKey{-1};
    double liveUntil{};
    void paintDrumRail(juce::Graphics& g,int x,int top) const{
        const juce::Graphics::ScopedSaveState scoped(g);
        if(!g.reduceClipRegion(juce::Rectangle<int>{x,top,railWidth(),getHeight()-top}))return;
        g.setColour(juce::Colour(0xff202832));g.fillRect(x,top,railWidth(),getHeight()-top);
        const int liveRow=liveKey<0?-1:drumRows.index(liveKey%128,liveKey/128);
        for(int i=0;i<rowCount();++i){const auto& row=drumRows.rows[static_cast<std::size_t>(i)];
            juce::Rectangle<int> bounds{x,ruler+i*static_cast<int>(rowHeight),railWidth(),static_cast<int>(rowHeight)};
            if(!g.clipRegionIntersects(bounds))continue;
            const auto fill=row.header?(row.depth==0?0xff344253:0xff2c3948):(i%2==0?0xff252f3a:0xff202932);
            g.setColour(juce::Colour(i==liveRow?0xff295a62:fill));g.fillRect(bounds);g.setColour(juce::Colour(outline));g.fillRect(bounds.withHeight(1));
            if(row.color&&row.header){g.setColour(juce::Colour(0xff000000u|*row.color));g.fillRect(bounds.withWidth(3));}
            if(row.header&&!row.group.value.empty()){
                const float cx=static_cast<float>(bounds.getX()+12+row.depth*13),cy=static_cast<float>(bounds.getCentreY());
                juce::Path arrow;if(row.closed)arrow.addTriangle(cx-2,cy-4,cx+3,cy,cx-2,cy+4);else arrow.addTriangle(cx-4,cy-2,cx+4,cy-2,cx,cy+3);
                g.setColour(juce::Colour(accent));g.fillPath(arrow);
            }
            if(row.pitch>=0){g.setColour(juce::Colours::lightgrey.withAlpha(.7f));g.setFont(owner.theme.font(10));g.drawText(juce::String(row.pitch),bounds.removeFromRight(29),juce::Justification::centred);}
            g.setColour(juce::Colours::whitesmoke.withAlpha(!row.header&&row.pitch<0?.45f:1.f));
            g.setFont(owner.theme.font(std::clamp(rowHeight-3.f,8.f,13.f)));
            g.drawFittedText(juce::String::fromUTF8(row.name.c_str()),bounds.withTrimmedLeft(23+row.depth*13).reduced(2,0),juce::Justification::centredLeft,1);
        }
    }
    static bool isBlackKey(int pitch){const int pc=pitch%12;return pc==1||pc==3||pc==6||pc==8||pc==10;}
    int keyCentre(int pitch) const{const int h=static_cast<int>(rowHeight);return ruler+(127-pitch)*h+h/2;}
    juce::Rectangle<int> blackKeyBounds(int pitch,int x) const{
        const int h=static_cast<int>(rowHeight);
        return {x,ruler+(127-pitch)*h+1,keys*3/5,h-2};
    }
    juce::Rectangle<int> whiteKeyBounds(int pitch,int x) const{
        const int centre=keyCentre(pitch);
        // White keys meet midway between their pitch centres. Black keys straddle those joins.
        const int top=pitch==127?ruler:(centre+keyCentre(pitch+(isBlackKey(pitch+1)?2:1)))/2;
        const int bottom=pitch==0?getHeight():(centre+keyCentre(pitch-(isBlackKey(pitch-1)?2:1)))/2;
        return {x,top,keys,bottom-top};
    }
    int keyboardPitchAt(juce::Point<int> point) const{
        const int x=scrollX();
        for(int pitch=0;pitch<128;++pitch)if(isBlackKey(pitch)&&blackKeyBounds(pitch,x).contains(point))return pitch;
        for(int pitch=0;pitch<128;++pitch)if(!isBlackKey(pitch)&&whiteKeyBounds(pitch,x).contains(point))return pitch;
        return -1;
    }
    static bool clipUsesArranger(const mrs::Project& project,const mrs::Id& id){
        const auto at=std::ranges::find(project.clips,id,&mrs::Clip::id);
        return at!=project.clips.end()&&at->smart_arranger_enabled;
    }
    bool harmonyGuideEnabled() const{
        return !owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live&&owner.view.midiShowHarmonyGuide;
    }
    const mrs::SmartArranger* activeBass(const mrs::Project& project) const{
        if(owner.standaloneLive||owner.app.workspace()==mrs::desktop::Workspace::live)return nullptr;
        const auto* bass=mrs::audio::bass_arranger(project,track);
        return bass&&clipUsesArranger(project,id)?bass:nullptr;
    }
    void paintKeyboard(juce::Graphics& g,int x,int top) const{
        const juce::Graphics::ScopedSaveState state(g);
        const juce::Rectangle<int> keyboard{x,top,keys,getHeight()-top};
        if(keyboard.isEmpty()||!g.reduceClipRegion(keyboard))return;
        const auto pale=juce::Colour(0xffedf0f1);
        g.setGradientFill({juce::Colour(0xff949a9f),static_cast<float>(x),0.f,pale,static_cast<float>(x+14),0.f,false});
        g.fillRect(keyboard);
        for(int pitch=0;pitch<128;++pitch){
            if(isBlackKey(pitch))continue;
            const auto key=whiteKeyBounds(pitch,x);
            if(!g.clipRegionIntersects(key))continue;
            if((pitch==sounding||(liveKey>=0&&pitch==liveKey%128))){g.setColour(pale.interpolatedWith(juce::Colour(accent),.45f));g.fillRect(key);}
            g.setColour(juce::Colour(0xffa4aab0));g.fillRect(key.withHeight(1));
            if(pitch%12==0){
                g.setFont(owner.theme.font(10));g.setColour(juce::Colour(0xff192026));
                g.drawText(noteName(pitch),key.reduced(4,0),juce::Justification::centredRight);
            }
        }
        for(int pitch=0;pitch<128;++pitch){
            if(!isBlackKey(pitch))continue;
            auto key=blackKeyBounds(pitch,x);
            if(!g.clipRegionIntersects(key))continue;
            const auto dark=juce::Colour((pitch==sounding||(liveKey>=0&&pitch==liveKey%128))?accent:0xff333a40);
            g.setColour(juce::Colour(0xff13181c));g.fillRect(key);
            key=key.reduced(1);
            const auto tip=key.removeFromRight(3);
            g.setGradientFill({dark.darker(.26f),static_cast<float>(key.getX()),0.f,dark,static_cast<float>(key.getRight()),0.f,false});
            g.fillRect(key);
            g.setColour(dark.darker(.55f));g.fillRect(tip);

        }
        g.setColour(juce::Colour(0xff181d21));g.fillRect(keyboard.withWidth(1));g.fillRect(keyboard.withLeft(keyboard.getRight()-1));
    }
    bool drumHitTouchesClip(const mrs::MidiNote& note,const mrs::MidiClip& midi,float x)const{
        if(note.start>=midi.source_offset&&note.start<midi.source_offset+midi.length)return true;
        if(owner.standaloneLive)return false;
        return x+rowHeight*.5f>timelineX(midi.start)&&x-rowHeight*.5f<timelineX(midi.start+midi.length);
    }
    juce::Rectangle<float> displayedRect(const mrs::MidiNote& note,const mrs::MidiClip& midi)const{
        const auto normal=eventRect(note,midi);
        if(!normal.isEmpty()||!drums)return normal;
        const auto x=timelineX(midi.start+note.start-midi.source_offset);
        if(!drumHitTouchesClip(note,midi,x))return {};
        const int row=drumRows.summaryIndex(note.pitch,note.channel);if(row<0)return {};
        const float size=rowHeight;
        return {x-size*.5f,ruler+row*rowHeight+(rowHeight-size)*.5f,size,size};
    }
    bool visible(const mrs::MidiNote& n)const{return drumAddressVisible(n)&&n.start<clip.source_offset+clip.length&&(drums?n.start>=clip.source_offset:n.start+n.length>clip.source_offset);}
    juce::Rectangle<float> visibleRect(const mrs::MidiNote& n)const{const auto left=std::max(static_cast<float>(scrollX()+railWidth()),railWidth()+static_cast<float>(clip.start)/mrs::ppq*beatWidth),right=railWidth()+static_cast<float>(clip.start+clip.length)/mrs::ppq*beatWidth;return displayedNoteRect(n).getIntersection({left,static_cast<float>(scrollY()+ruler),std::max(0.f,right-left),static_cast<float>(getHeight()-scrollY()-ruler)});}
    static juce::Colour shadeNote(juce::Colour base,int velocity,bool active,bool expandedContrast){
        const float unit=velocity/127.f;
        const float alphaRange=.286f*(expandedContrast?1.1f:1.f);
        return base.withMultipliedBrightness(.76f+.24f*unit).withAlpha((active?1.f:.55f)*(1.f-alphaRange*(1.f-unit)));
    }
    void drawNote(juce::Graphics& g,const mrs::Project& project,const mrs::MidiNote& n,const mrs::Clip& c,juce::Rectangle<float> rect,bool active,float opacity=1.f,std::optional<bool> shapeOverride=std::nullopt,double prelisten=0.){
        juce::Graphics::ScopedSaveState noteState(g);
        const auto color=noteColour(n,c);
        const auto shaded=displayedNoteColour(n,c,active).withMultipliedAlpha(opacity);
        if(shapeOverride.value_or(drums)){
            const auto center=rect.getCentre();juce::Path diamond;diamond.startNewSubPath(center.x,rect.getY());diamond.lineTo(rect.getRight(),center.y);diamond.lineTo(center.x,rect.getBottom());diamond.lineTo(rect.getX(),center.y);diamond.closeSubPath();
            const bool chosen=opacity==1.f&&(active||contextualSelection())&&selected.contains(n.id.value);
            g.setColour(shaded);g.fillPath(diamond);
            g.setColour(chosen?juce::Colour(accent):juce::Colour(surface).withMultipliedAlpha(opacity));g.strokePath(diamond,juce::PathStrokeType(chosen?1.6f:1.f));return;
        }
        juce::Path shape;shape.addRoundedRectangle(rect,2.f);g.saveState();g.reduceClipRegion(shape);
        g.setColour(shaded);g.fillRect(rect);g.restoreState();
        const bool chosen=opacity==1.f&&(active||contextualSelection())&&selected.contains(n.id.value);
        g.setColour(chosen?juce::Colour(accent):shaded);g.drawRoundedRectangle(rect.reduced(.5f),2.f,chosen?1.5f:1.f);
        if(rect.getWidth()>=34&&rect.getHeight()>=15){
            const auto ink=ObjectPalette::ink(color.getARGB()&0xffffff,.8f,surface);g.setFont(owner.theme.font(std::min(12.f,rect.getHeight()-3)));
            g.setColour(ink==juce::Colour(0xff111720)?juce::Colours::white.withAlpha(.4f*opacity):juce::Colours::black.withAlpha(.65f*opacity));
            auto soundingNote=n;soundingNote.pitch=displayedPitch(n);
            const auto caption=noteCaption(project,*c.midi,soundingNote,!drums&&harmonyGuideEnabled(),prelisten);
            g.drawText(caption,rect.reduced(3,0).translated(.5f,.5f),juce::Justification::centredLeft);
            g.setColour(ink.withMultipliedAlpha((active?1.f:.6f)*opacity));g.drawText(caption,rect.reduced(3,0),juce::Justification::centredLeft);
        }
    }
    // Both folded-row actions use the same validated MIDI command. Capture the
    // exact clip and project when opening the menu; a stale choice is a no-op.
    bool applyFoldedArticulation(const mrs::Clip& source,std::optional<mrs::Id> noteId,mrs::Tick start,const DrumGridRows::Articulation& choice){
        if(!editable()||!source.midi)return false;
        auto next=source.midi->notes;
        mrs::MidiNote note;
        if(noteId){
            const auto at=std::find_if(next.begin(),next.end(),[&](const auto& n){return n.id==*noteId;});
            if(at==next.end())return false;
            note=*at;const int channel=choice.channelFor(note.channel);if(channel<0)return false;
            note.pitch=choice.pitch;note.channel=channel;if(note==*at)return false;*at=note;
        }else{
            const auto& midi=*source.midi;
            note.id=mrs::new_id();note.start=start;note.length=std::min(snapGrid?grid:mrs::ppq/4,midi.source_offset+midi.length-start);
            const int channel=choice.channelFor(0);if(channel<0||note.length<1||start<midi.source_offset)return false;
            note.pitch=choice.pitch;note.channel=channel;note.velocity=100;next.push_back(note);
        }
        if(!submitBatch({{source,std::move(next)}}))return false;
        selected={note.id.value};audition(note.pitch,note.velocity,note.channel,&note);releaseNote(velocityPreviewTailMs);repaintSelection();return true;
    }
    void showFoldedArticulationMenu(const juce::MouseEvent& e,const DrumGridRows::Row& row,mrs::Id sourceId,std::optional<mrs::Id> noteId,mrs::Tick start){
        if(!row.header||!row.closed||!row.instrumentHeader||row.articulations.empty()||!editable())return;
        const auto project=owner.project();const auto store=owner.app.services().projects;
        const auto source=std::find_if(project->clips.begin(),project->clips.end(),[&](const auto& c){return c.id==sourceId&&c.midi&&c.track==track;});
        if(source==project->clips.end())return;
        const auto choices=row.articulations;const auto activeId=id;
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        menu.addSectionHeader(juce::String::fromUTF8(row.name.c_str()));
        for(std::size_t i=0;i<choices.size();++i)menu.addItem(static_cast<int>(i)+1,juce::String::fromUTF8(choices[i].name.c_str()));
        juce::Component::SafePointer<PianoRoll> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({e.getScreenX(),e.getScreenY(),1,1}),
            [safe,project,store,source=*source,activeId,noteId,start,choices](int action){
                if(!safe||action<1||action>static_cast<int>(choices.size())||!safe->drums||safe->id!=activeId||
                    safe->owner.app.services().projects!=store||safe->owner.project()!=project)return;
                safe->applyFoldedArticulation(source,noteId,start,choices[static_cast<std::size_t>(action-1)]);
            });
    }
    MenuHandler populateNoteMenu(juce::PopupMenu& menu,bool onNote){
        MenuHandler assign;
        if(onNote&&addArticulationMenu)assign=addArticulationMenu(menu);
        const bool has=!selected.empty();
        menu.addItem(1,"Copy notes (Ctrl+C)",has);
        menu.addItem(2,"Paste notes (Ctrl+V)",!owner.noteClipboard.empty());
        menu.addItem(3,"Duplicate notes (D)",has);
        menu.addItem(4,"Split selected notes (S)",has);
        menu.addItem(5,"Delete selected notes",has);
        menu.addItem(6,"Select all notes (Ctrl+A)");
        return assign;
    }
    void showNoteMenu(const juce::MouseEvent& e){
        cancel();sync();
        bool onNote=false;
        if(contextualSelection()){
            if(const auto hit=contextHit(e.position);hit.note){
                onNote=true;
                if(!selected.contains(hit.note->id.value))selected={hit.note->id.value};
                if(drums){
                    const int summary=drumRows.summaryIndex(hit.note->pitch,hit.note->channel);
                    if(summary>=0){
                        const auto& row=drumRows.rows[static_cast<std::size_t>(summary)];
                        if(row.instrumentHeader){repaintSelection();showFoldedArticulationMenu(e,row,hit.source->id,hit.note->id,hit.note->start);return;}
                    }
                }
            }
        }else if(const auto hit=hitNote(e.position);hit>=0){
            onNote=true;
            const auto& key=notes[static_cast<std::size_t>(hit)].id.value;
            if(!selected.contains(key))selected={key};
        }
        cursor=position(e.position.x);
        const auto store=owner.app.services().projects;const auto expected=clip;const auto clipId=id;const auto cut=cursor;juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        auto assign=populateNoteMenu(menu,onNote);
        juce::Component::SafePointer<PianoRoll> safe(this);
        menu.showMenuAsync(studioPopupOptions(this,e.getScreenPosition()),[safe,store,expected,clipId,cut,assign](int action){
            if(!safe||!action||safe->id!=clipId||safe->owner.app.services().projects!=store)return;
            const auto p=safe->owner.project();
            const auto at=std::ranges::find(p->clips,clipId,&mrs::Clip::id);
            if(at==p->clips.end()||!at->midi||*at->midi!=expected)return;
            if(action==1)safe->copy();
            else if(action==2)safe->paste();
            else if(action==3)safe->duplicate();
            else if(action==4)safe->splitAt(cut);
            else if(action==5)safe->erase();
            else if(action==6)safe->keyPressed(juce::KeyPress('A',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));
            else if(assign)assign(action);
        });
        repaintSelection();
    }
    int sounding{-1},soundChannel{},outputPitch{};
    PlayheadLine playhead;
    void timerCallback() override{
        const auto current = owner.app.live_note_activity(track);
        const auto now = juce::Time::getMillisecondCounterHiRes();
        if (current != liveActivity) { liveActivity = current; liveKey = current && isShowing() ? static_cast<int>(current & 2047) : -1; liveUntil = now + 600; }
        if (now >= liveUntil || !isShowing()) liveKey = -1;
        mrs::audio::RealtimeState state;if(gesture&&(owner.app.recording()||!owner.app.engine()->try_state(state)||(owner.standaloneLive&&state.playback==mrs::PlaybackState::playing)))cancel();repaint();if(!gesture){const auto previous=notes;const auto previousMarkers=clip.source_chords;const auto previousAdapt=clip.riff_adapt_enabled;const auto previousRows=rowProject;sync();if(isEnabled()&&(notes!=previous||clip.source_chords!=previousMarkers||clip.riff_adapt_enabled!=previousAdapt||(drums&&rowProject!=previousRows))&&changed)changed();}}
    void report(const juce::String& text){if(error)error(text);}
    bool editable(){if(id.value.empty())return false;mrs::audio::RealtimeState state;if(!owner.app.engine()->try_state(state)){report("Audio state updating; try again");return false;}if(owner.app.recording()){report("End recording before editing notes");return false;}if(owner.standaloneLive&&state.playback==mrs::PlaybackState::playing){report("Pause or stop before editing notes");return false;}return isEnabled();}
    mrs::Tick position(float x) const{auto tick=static_cast<mrs::Tick>(std::llround((x-railWidth())/beatWidth*mrs::ppq));if(snapGrid)tick=snapTime(tick);return clip.source_offset+std::clamp(tick-clip.start,mrs::Tick{0},std::max(mrs::Tick{0},clip.length-1));}
    int scrollX() const{if(auto* viewport=findParentComponentOfClass<juce::Viewport>())return viewport->getViewPositionX();return 0;}
    int scrollY() const{if(auto* viewport=findParentComponentOfClass<juce::Viewport>())return viewport->getViewPositionY();return 0;}
    bool insideActive(float x) const{return x>=railWidth()+static_cast<double>(clip.start)/mrs::ppq*beatWidth&&x<railWidth()+static_cast<double>(clip.start+clip.length)/mrs::ppq*beatWidth;}
    int hitNote(juce::Point<float> p,bool includeFolded=false) const{if(!insideActive(p.x))return -1;if(p.x<scrollX()+railWidth()||p.y<scrollY()+ruler)return -1;for(std::size_t i=notes.size();i>0;--i)if((includeFolded?displayedNoteRect(notes[i-1]):noteRect(notes[i-1])).contains(p))return static_cast<int>(i-1);return -1;}
    void submit(std::vector<mrs::MidiNote> next){try{releaseNote();if(next==notes)return;mrs::diagnostics::event("midi_note_commit_begin clip="+id.value+" count="+std::to_string(next.size()));owner.app.set_midi_notes(id,std::move(next));owner.refresh();sync();if(changed)changed();mrs::diagnostics::event("midi_note_commit_end");}catch(const std::exception& e){mrs::diagnostics::event(std::string("midi_note_error ")+e.what());report(juce::String::fromUTF8(e.what()));sync();}}
    void audition(int pitch,int velocity,int channel,const mrs::MidiNote* note=nullptr){
        mrs::audio::RealtimeState state;
        // A preview Note Off must not release an identical playback key.
        if(!owner.app.engine()->try_state(state)||state.playback==mrs::PlaybackState::playing)return;
        const int mapped=previewPitch(pitch,note);
        if(mapped>=0&&owner.app.audition_note(track,mapped,velocity,channel)){outputPitch=mapped;sounding=pitch;soundChannel=channel;}
    }
    void releaseNote(unsigned releaseMs=0){if(sounding>=0){owner.app.audition_note(track,outputPitch,100,soundChannel,false,releaseMs);sounding=-1;}}
};
}
