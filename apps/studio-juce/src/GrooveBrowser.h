#pragma once
#include "MRControls.h"
#include "ScopedTooltipWindow.h"
#include "GrooveInstrumentIdentity.h"
#include <mrs/riff_preview.hpp>
#include <future>
#include <chrono>

namespace ui {
class GrooveBrowser final:public juce::Component,private juce::ListBoxModel,private juce::Timer {
public:
    using Choose=std::function<void(bool,std::function<void(const juce::File&)>)>;
    struct Target {std::shared_ptr<const mrs::Project> project;std::optional<mrs::Id> track;bool operator==(const Target&) const=default;};
    using GetTarget=std::function<Target()>;
    using PreviewStart=std::function<bool(const mrs::Id&,mrs::MidiClip,const std::optional<mrs::ArticulationMap>&,mrs::audio::RiffPreviewOptions)>;
    using PreviewStop=std::function<void(bool stopTransport)>;
    using PreviewState=std::function<mrs::audio::RiffPreviewState()>;
    using ResolveProfile=std::function<groove_riff::InstrumentProfile(const mrs::Track&)>;
    GrooveBrowser(juce::File rootPath,Choose choosePath,GetTarget getTarget,PreviewStart start,PreviewStop stop,PreviewState state,ResolveProfile resolve={}):root(std::move(rootPath)),choose(std::move(choosePath)),target(std::move(getTarget)),previewStart(std::move(start)),previewStop(std::move(stop)),previewState(std::move(state)),resolveProfile(std::move(resolve)){
        tooltipReady=true;
        for(auto* c:{static_cast<juce::Component*>(&importFile),static_cast<juce::Component*>(&importFolder),static_cast<juce::Component*>(&cancelButton),static_cast<juce::Component*>(&search),static_cast<juce::Component*>(&folders),static_cast<juce::Component*>(&list),static_cast<juce::Component*>(&status),static_cast<juce::Component*>(&targetLabel),static_cast<juce::Component*>(&playButton),static_cast<juce::Component*>(&loopButton),static_cast<juce::Component*>(&syncButton),static_cast<juce::Component*>(&adaptButton)})addAndMakeVisible(c);
        setTitle("Grooves library");importFile.setTitle("Import Ample Sound BRiff file");importFolder.setTitle("Import Ample Sound BRiff folder");search.setTitle("Search grooves");search.setTextToShowWhenEmpty("Search grooves",juce::Colour(secondaryText));
        targetLabel.setTitle("Instrument on selected track");
        playButton.setTitle("Preview groove through selected track at project tempo (Space in list)");playButton.onClick=[this]{togglePreview();if(isShowing())list.grabKeyboardFocus();};
        loopButton.setTitle("Loop groove");loopButton.setTooltip("Repeat the groove continuously");loopButton.setClickingTogglesState(true);loopButton.setComponentID("groove-preview-loop");
        syncButton.setTitle("Sync groove with arrangement");syncButton.setTooltip("Play with the project transport; join at the next bar when already playing");syncButton.setClickingTogglesState(true);syncButton.setComponentID("groove-preview-sync");
        adaptButton.getProperties().set("mrHostIcon","arranger");
        adaptButton.setTitle("Riff Adapt");adaptButton.setTooltip("Adapt groove to the project Chord Track (Sync only)");adaptButton.setClickingTogglesState(true);adaptButton.setComponentID("groove-preview-riff-adapt");adaptButton.setEnabled(false);
        addChildComponent(tessituraMode);tessituraMode.setComponentID("groove-preview-tessitura-mode");
        tessituraMode.setClickingTogglesState(true);tessituraMode.setWantsKeyboardFocus(false);
        tessituraMode.setTooltip("Switch between octaves and chord steps (root stays in octaves)");
        tessituraMode.onClick=[this]{tessituraMode.setButtonText(tessituraMode.getToggleState()?"Chord steps":"Octaves");if(previewActive&&adaptEnabled())startSelectedPreview(true);};
        addChildComponent(tessituraKnob);tessituraKnob.setComponentID("groove-preview-tessitura");
        tessituraKnob.slider.setComponentID("groove-preview-tessitura-slider");
        tessituraKnob.slider.setDescription("Relative register: left lowers highest notes, right raises lowest notes. Double-click restores 0%.");
        tessituraKnob.slider.setRotaryDragUnitsPerPixel(1.);tessituraKnob.field.setVisible(false);
        tessituraKnob.label.setFont(Theme::browserFont());updateTessituraCaption();
        tessituraKnob.onEvent=[this](const kit::ControlEvent& event){
            updateTessituraCaption();
            if(event.phase==kit::Phase::preview)pendingTessituraPreview=true;
            else if(event.phase==kit::Phase::commit||event.phase==kit::Phase::cancel){
                pendingTessituraPreview=false;refreshAudibleTessitura();
            }
        };
        syncButton.onClick=[this]{updateAdaptAvailability();};
        adaptButton.onClick=[this]{updateAdaptAvailability();if(previewActive&&syncButton.getToggleState())startSelectedPreview(true);};
        loopButton.setWantsKeyboardFocus(false);syncButton.setWantsKeyboardFocus(false);adaptButton.setWantsKeyboardFocus(false);
        targetLabel.setFont(Theme::browserFont());targetLabel.setJustificationType(juce::Justification::centredLeft);list.setComponentID("mr-groove-results");
        search.setFont(Theme::browserFont());status.setFont(Theme::browserFont());status.setJustificationType(juce::Justification::centredLeft);list.setRowHeight(63);list.setColour(juce::ListBox::backgroundColourId,juce::Colour(contentSurface));
        importFile.onClick=[this]{chooseSource(false);};importFolder.onClick=[this]{chooseSource(true);};cancelButton.onClick=[this]{cancel->store(true);cancelButton.setEnabled(false);if(tuningDialog)tuningDialog->exitModalState(0);};search.onTextChange=[this]{filter();};folders.onChange=[this]{filter();};
        folders.addItem("All folders",1);folders.setSelectedId(1,juce::dontSendNotification);playButton.setEnabled(false);setBusy(true);auto cancelState=cancel;auto library=root;work=std::async(std::launch::async,[library,cancelState]{return groove_riff::loadLibrary(library,*cancelState);});startTimerHz(12);
        // Initialize target identity even before the component has a native peer.
        // isShowing() is false during construction and offscreen smoke tests.
        refreshTarget();
    }
    ~GrooveBrowser() override{tessituraKnob.onEvent=nullptr;tooltipReady=false;stopPreview();stopTimer();cancel->store(true);if(tuningDialog)tuningDialog->exitModalState(0);list.setModel(nullptr);if(tuningScan.valid())tuningScan.wait();if(work.valid())work.wait();}
    const groove_riff::LibraryEntry* selected() const{const auto i=list.getSelectedRow();return i>=0&&i<static_cast<int>(visible.size())?&entries[visible[static_cast<std::size_t>(i)]]:nullptr;}
    void resized() override{
        invalidateDiagnostic();
        auto area=getLocalBounds().reduced(4);
        auto filterRow=area.removeFromTop(26);
        folders.setBounds(filterRow.removeFromLeft(std::min(150,filterRow.getWidth()/2)).reduced(1));
        search.setBounds(filterRow.reduced(1));
        auto targetRow=area.removeFromTop(26);
        auto transportControls=targetRow.removeFromRight(std::min(164,targetRow.getWidth()*3/4));
        adaptButton.setBounds(transportControls.removeFromRight(std::min(26,transportControls.getWidth()/4)).reduced(1));
        playButton.setBounds(transportControls.removeFromLeft(transportControls.getWidth()/3).reduced(1));
        loopButton.setBounds(transportControls.removeFromLeft(transportControls.getWidth()/2).reduced(1));
        syncButton.setBounds(transportControls.reduced(1));
        targetLabel.setBounds(targetRow.reduced(1));
        if(tessituraKnob.isVisible()){
            auto registerRow=area.removeFromTop(36).reduced(1);
            tessituraMode.setBounds(registerRow.removeFromRight(std::min(76,registerRow.getWidth()/2)).reduced(1,5));
            tessituraKnob.setBounds(registerRow);
            auto content=tessituraKnob.getLocalBounds();
            tessituraKnob.slider.setBounds(content.removeFromLeft(34).reduced(2));
            tessituraKnob.label.setBounds(content.reduced(3,0));
        }
        auto actionRow=area.removeFromTop(26);
        auto controls=actionRow.removeFromLeft(std::min(300,actionRow.getWidth()));
        const auto third=controls.getWidth()/3;
        importFile.setBounds(controls.removeFromLeft(third).reduced(1));importFolder.setBounds(controls.removeFromLeft(third).reduced(1));cancelButton.setBounds(controls.reduced(1));
        status.setBounds(area.removeFromBottom(28).reduced(2));list.setBounds(area.reduced(1));
    }
    void visibilityChanged() override{if(isShowing())refreshTarget();else{invalidateDiagnostic();stopPreview();if(pendingSource)cancel->store(true);if(tuningDialog)tuningDialog->exitModalState(0);}}
    groove_riff::InstrumentProfile selectedProfile() const{return activeProfile;}
    groove_riff::InstrumentProfile profileFor(const mrs::Track& track) const{return resolveProfile?resolveProfile(track):groove_riff::trackAmpleBassProfile(track);}
    static const mrs::Track* trackFor(const Target& value){if(!value.project||!value.track)return nullptr;const auto found=std::ranges::find(value.project->tracks,*value.track,&mrs::Track::id);return found!=value.project->tracks.end()&&found->kind==mrs::TrackKind::instrument?&*found:nullptr;}
    const mrs::Track* targetTrack() const{return trackFor(current);}
    void selectedRowsChanged(int row) override {
        if(previewActive&&row!=previewRow){if(selected()&&targetTrack())startSelectedPreview(true);else stopPreview();}
        playButton.setEnabled(selected()!=nullptr&&targetTrack()!=nullptr);
    }
    bool adaptEnabled() const{return syncButton.getToggleState()&&adaptButton.getToggleState();}
    int tessituraPercent() const{return adaptEnabled()?juce::roundToInt(tessituraKnob.value()):0;}
    bool tessituraChordSteps() const{return adaptEnabled()&&tessituraMode.getToggleState();}
    void updateTessituraCaption(){
        const auto percent=juce::roundToInt(tessituraKnob.value());
        tessituraKnob.label.setText("Tess. "+juce::String(percent)+"%",juce::dontSendNotification);
    }
    static void setRiffTessitura(mrs::MidiClip& midi,int percent,bool chordSteps){
        for(auto& note:midi.notes)if(!note.service){
            note.riff_tessitura=-1;
            note.tessitura_percent=percent;
            note.tessitura_chord_steps=chordSteps;
        }
    }
    void updateAdaptAvailability(){
        const auto sync=syncButton.getToggleState();
        if(!sync)adaptButton.setToggleState(false,juce::dontSendNotification);
        adaptButton.setEnabled(sync);
        const auto show=adaptEnabled();
        if(tessituraKnob.isVisible()!=show){tessituraKnob.setVisible(show);tessituraKnob.setEnabled(show);tessituraMode.setVisible(show);tessituraMode.setEnabled(show);resized();}
    }
    void refreshAudibleTessitura(){
        if(previewActive&&adaptEnabled()&&tessituraPercent()!=audibleTessituraPercent){
            lastTessituraPreview=juce::Time::getMillisecondCounter();
            startSelectedPreview(true);
        }
    }
    void resetPreviewVisual(){
        pendingTessituraPreview=false;
        const auto oldRow=previewRow;previewActive=false;previewRow=-1;previewPosition={};
        playButton.setButtonText("Play");loopButton.setEnabled(true);syncButton.setEnabled(true);updateAdaptAvailability();startTimerHz(12);
        if(oldRow>=0&&oldRow<getNumRows())list.repaintRow(oldRow);
    }
    void stopPreview(bool explicitStop=false){if(previewActive&&previewStop)previewStop(explicitStop&&syncButton.getToggleState());resetPreviewVisual();}
    bool hasDrag() const{return draggedRiff.has_value();}
    mrs::Tick dragLength() const{return draggedRiff?draggedRiff->length:0;}
    void clearDrag(){draggedRiff.reset();draggedTessitura=0;draggedChordSteps=false;draggedAdapt=false;}
    void dropFeedback(const juce::String& text){status.setText(text.upToFirstOccurrenceOf("\n",false,false),juce::dontSendNotification);status.setTooltip(text);}
    bool dragMapMatches(const mrs::Track&) const{return hasDrag();} // partial/missing maps never prevent a pitched drop
    struct Drop {std::string name;mrs::MidiClip midi;std::optional<mrs::ArticulationMap> map;std::vector<std::string> warnings;};
    Drop takeDrag(const mrs::Track& track){
        stopPreview();groove_riff::require(draggedRiff.has_value(),"No Groove drag source");auto riff=std::move(*draggedRiff);
        const auto profile=profileFor(track);const auto percent=draggedTessitura;const auto chordSteps=draggedChordSteps;const auto adapt=draggedAdapt;clearDrag();const auto map=track.articulations;
        auto prepared=prepareFor(riff,track,map,profile,false);if(!prepared.playable())throw std::runtime_error(prepared.blockers.empty()?"No playable events":prepared.blockers.front());
        if(adapt)setRiffTessitura(prepared.midi,percent,chordSteps);
        if(adapt&&!track.midi_drum_mode&&std::ranges::any_of(prepared.midi.source_chords,[](const auto& marker){return marker.harmony.has_value();}))prepared.midi.riff_adapt_enabled=true;
        return {std::move(riff.name),std::move(prepared.midi),map,std::move(prepared.warnings)};
    }
    juce::var getDragSourceDescription(const juce::SparseSet<int>& rows) override {if(rows.size()!=1)return {};const int index=rows[0];if(index<0||index>=getNumRows())return {};draggedTessitura=tessituraPercent();draggedChordSteps=tessituraChordSteps();draggedAdapt=adaptEnabled();stopPreview();draggedRiff=entries[visible[static_cast<std::size_t>(index)]].riff;dropFeedback("Drag onto an instrument track");return juce::var("mrs-groove-riff");}
    bool mayDragToExternalWindows() const override{return false;} // private internal riff payload, not a file drag
    int getNumRows() override{return static_cast<int>(visible.size());}
    void paintListBoxItem(int index,juce::Graphics& g,int width,int height,bool selectedRow) override{
        if(index<0||index>=getNumRows())return;const auto& entry=entries[visible[static_cast<std::size_t>(index)]];const auto& riff=entry.riff;
        g.fillAll(juce::Colour(selectedRow?accent:index%2?surface:contentSurface).withAlpha(selectedRow?.40f:1.f));
        auto titleArea=rowTitleBounds(width);
        const auto severity=rowDiagnosticSeverity(index);
        const bool blocked=severity==2;
        if(severity!=0){
            g.setColour(DesignTokens::slate().colour(blocked?ColourRole::error:ColourRole::warning));g.setFont(Theme::browserFont().boldened());
            g.drawText(blocked?juce::String::fromUTF8("×"):juce::String("!"),diagnosticBounds(width),juce::Justification::centred,false);
            titleArea.removeFromRight(14);
        }
        g.setColour(juce::Colour(primaryText));g.setFont(Theme::browserFont());
        g.drawFittedText(rowTitle(riff),titleArea,juce::Justification::centredLeft,1);
        const auto area=rowPreviewBounds(width,height);
        paintPreview(g,riff,area);
        if(previewActive&&previewRow==index&&previewPosition.playing)paintPreviewPlayhead(g,area,previewPosition);
    }
    static juce::String rowTitle(const groove_riff::Riff& riff){
        auto title=groove_riff::string(riff.name)+" | "+juce::String(riff.numerator)+"/"+juce::String(riff.denominator)+" | "+juce::String(static_cast<double>(riff.length)/mrs::ppq,1)+" beats";
        if(riff.tempo)title+=" | "+juce::String(*riff.tempo,1)+" BPM";
        if(!riff.key.empty())title+=" | "+groove_riff::string(riff.key);
        return title;
    }
    static juce::Rectangle<int> rowTitleBounds(int width){return {6,1,std::max(1,width-12),16};}
    static juce::Rectangle<int> diagnosticBounds(int width){auto title=rowTitleBounds(width);return title.removeFromRight(14);}
    static juce::Rectangle<float> rowPreviewBounds(int width,int height){return {6.f,18.f,static_cast<float>(std::max(1,width-12)),static_cast<float>(std::max(1,height-21))};}
    static float previewPlayheadX(juce::Rectangle<float> area,double position){
        area=area.reduced(2.f);
        return area.getX()+static_cast<float>(std::clamp(position,0.,1.))*std::max(0.f,area.getWidth()-1.f);
    }
    static void paintPreviewPlayhead(juce::Graphics& g,juce::Rectangle<float> area,mrs::audio::RiffPreviewState playing){
        if(!playing.playing||area.getWidth()<5.f||area.getHeight()<5.f||!std::isfinite(playing.progress))return;
        const auto x=previewPlayheadX(area,playing.progress);area=area.reduced(2.f);
        juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(area.toNearestInt());
        g.setColour(juce::Colours::white.withAlpha(playing.waiting?.38f:.92f));g.drawLine(x,area.getY(),x,area.getBottom(),1.4f);
    }
    static void paintPreview(juce::Graphics& g,const groove_riff::Riff& riff,juce::Rectangle<float> area){
        if(riff.length<=0||area.isEmpty())return;g.setColour(juce::Colour(panel));g.fillRoundedRectangle(area,2.f);area=area.reduced(2.f);if(area.isEmpty())return;
        if(!riff.chords.empty()&&area.getHeight()>18.f){
            const auto chords=groove_riff::sourceChordMarkers(riff);
            if(!chords.empty()){
                const auto band=area.removeFromTop(12.f);
                const auto sx=band.getWidth()/static_cast<float>(riff.length);
                g.setFont(Theme::browserFont().withHeight(10.f));
                for(const auto& chord:chords){
                    auto r=juce::Rectangle<float>{band.getX()+static_cast<float>(chord.start)*sx,band.getY(),
                        static_cast<float>(chord.end-chord.start)*sx,band.getHeight()}.getIntersection(band);
                    if(r.isEmpty())continue;
                    g.setColour(juce::Colour(secondaryText).withAlpha(.13f));g.fillRoundedRectangle(r.reduced(.5f,0.f),1.5f);
                    if(r.getWidth()>9.f){g.setColour(juce::Colour(secondaryText).withAlpha(.9f));g.drawText(groove_riff::string(chord.symbol),r.toNearestInt().reduced(2,0),juce::Justification::centredLeft,true);}
                }
            }
        }
        // Real timing and pitch contour, not the one-row Groove template view.
        int low=127,high=0;bool effects{};for(const auto& e:riff.events){if(e.pitch){low=std::min(low,*e.pitch);high=std::max(high,*e.pitch);}else effects=true;}if(high<low){low=0;high=0;}const float effectBand=effects?4.f:0.f;const float pitchedHeight=std::max(1.f,area.getHeight()-effectBand);const float range=static_cast<float>(std::max(4,high-low+1));const float height=std::clamp(pitchedHeight/range,1.4f,5.f);const float scale=area.getWidth()/static_cast<float>(riff.length);
        const auto beatCount=riff.length/mrs::ppq;g.setColour(juce::Colour(secondaryText).withAlpha(.12f));if(beatCount<=64)for(mrs::Tick pos=mrs::ppq;pos<riff.length;pos+=mrs::ppq)g.drawVerticalLine(static_cast<int>(area.getX()+static_cast<float>(pos)*scale),area.getY(),area.getBottom());
        juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(area.toNearestInt());for(const auto& e:riff.events){const float x=area.getX()+static_cast<float>(e.start)*scale;const float w=std::max(1.2f,static_cast<float>(e.end-e.start)*scale);const float y=e.pitch?area.getY()+(high==low?(pitchedHeight-height)*.5f:static_cast<float>(high-*e.pitch)*(pitchedHeight-height)/static_cast<float>(high-low)):area.getBottom()-3.f;g.setColour(juce::Colour(e.pitch?accent:secondaryText).withAlpha(.40f+.60f*static_cast<float>(e.velocity)/127.f));g.fillRoundedRectangle(x,y,w,e.pitch?height:2.f,.7f);}
    }
    juce::String getTooltipForRow(int row) override{
        // JUCE calls this on the RowComponent under the mouse, not just an
        // arbitrary selected row. Resolve the current pointer in that row.
        return tooltipAt(row,list.getMouseXYRelative());
    }
    void listWasScrolled() override{invalidateDiagnostic();}
private:
    juce::String tooltipAt(int row,juce::Point<int> listPoint){
        if(row<0||row>=getNumRows())return {};
        const auto* viewport=list.getViewport();
        if(viewport==nullptr||viewport->getViewedComponent()==nullptr)return {};
        const auto* content=viewport->getViewedComponent();
        // Transform from the same viewed content which owns JUCE's painted
        // RowComponents. Intersect with the visible viewport (not scrollbar).
        const auto visibleBounds=list.getLocalArea(content,viewport->getViewArea());
        if(!visibleBounds.contains(listPoint))return {};
        const auto rowBounds=list.getLocalArea(content,juce::Rectangle<int>{0,row*list.getRowHeight(),content->getWidth(),list.getRowHeight()});
        const auto badge=diagnosticBounds(rowBounds.getWidth()).translated(rowBounds.getX(),rowBounds.getY());
        if(!badge.contains(listPoint)||rowDiagnosticSeverity(row)==0)return {};
        return diagnosticText(row);
    }
    juce::String diagnosticText(int row){
        const auto profile=selectedProfile();const auto* track=targetTrack();const int channel=track?(track->midi_output_channel>=0?track->midi_output_channel:std::max(0,track->midi_channel)):0;
        if(tooltipRow==row&&tooltipProfile==profile&&tooltipChannel==channel)return tooltipText;
        const auto& e=entries[visible[static_cast<std::size_t>(row)]];
        auto out=rowTitle(e.riff)+"\n"+groove_riff::string(e.folder);
        // Determine actual selected-profile playability lazily, never prepare a
        // full clip in paintListBoxItem or for the whole library on each scroll.
        try{
            const auto prepared=groove_riff::prepareProfile(e.riff,profile,previewMap(profile),channel,true);
            out+="\n"+juce::String(!prepared.playable()?"Preview blocked":prepared.warnings.empty()?"Preview available":"Preview available with warnings");
            for(const auto& blocker:prepared.blockers)out+="\nBlocked: "+groove_riff::string(blocker);
            juce::StringArray messages;for(const auto& warning:prepared.warnings)messages.addIfNotAlreadyThere(groove_riff::string(warning));
            for(const auto& warning:messages)out+="\nWarning: "+warning;
        }catch(const std::exception& error){out+="\nPreview blocked: "+juce::String::fromUTF8(error.what());}
        tooltipRow=row;tooltipProfile=profile;tooltipChannel=channel;tooltipText=out;return out;
    }
    friend void grooveBrowserSmoke();
    void invalidateDiagnostic(){
        tooltipRow=-1;
        tooltipText=juce::String{};
        // JUCE can issue listWasScrolled while the list is constructed or
        // destroyed, before the TooltipWindow member is available.
        if(tooltipReady)tooltips.hideTip();
    }
    bool tooltipReady{};
    static bool hasUnresolvedPitch(const groove_riff::Riff& riff){return std::ranges::any_of(riff.events,[](const auto& event){return event.kind==groove_riff::EventKind::unresolved&&event.velocity>0&&groove_riff::normalizedName(groove_riff::get(event.source,"Muted"))!="true";});}
    int rowDiagnosticSeverity(int row) const{
        if(row<0||row>=static_cast<int>(visible.size()))return 0;
        const auto diagnostic=groove_riff::inspectProfile(entries[visible[static_cast<std::size_t>(row)]].riff,selectedProfile());
        const int base=(!diagnostic.hasPlayableEvents||!diagnostic.blockers.empty())?2:diagnostic.warnings.empty()?0:1;
        const auto actual=previewDiagnostics.find(row);
        return actual==previewDiagnostics.end()?base:std::max(base,actual->second);
    }
    void rememberPreviewDiagnostic(int row,const groove_riff::PreparedRiff& prepared){
        if(row<0||row>=getNumRows())return;
        const int severity=!prepared.playable()?2:prepared.warnings.empty()?0:1;
        if(severity)previewDiagnostics[row]=severity;else previewDiagnostics.erase(row);
        invalidateDiagnostic();list.repaintRow(row);
    }
    std::map<int,int> previewDiagnostics;
    static std::optional<mrs::ArticulationMap> previewMap(groove_riff::InstrumentProfile profile){if(profile==groove_riff::InstrumentProfile::unverified)return {};return groove_riff::profileMap(profile);}
    int tooltipRow{-1},tooltipChannel{-1};groove_riff::InstrumentProfile tooltipProfile{groove_riff::InstrumentProfile::ampleBass};juce::String tooltipText;
    static bool samePreviewTarget(const mrs::Track* a,const mrs::Track* b){
        if(!a||!b)return a==b;
        if(a->id!=b->id||a->articulations!=b->articulations||a->midi_channel!=b->midi_channel||a->midi_output_channel!=b->midi_output_channel||a->midi_output!=b->midi_output)return false;
        if(a->inserts.empty()||b->inserts.empty())return a->inserts.empty()&&b->inserts.empty();
        const auto& x=a->inserts.front();const auto& y=b->inserts.front();
        return x.id==y.id&&x.kind==y.kind&&x.plugin_path==y.plugin_path&&x.class_id==y.class_id&&x.plugin_name==y.plugin_name&&x.bypass==y.bypass&&x.full_bypass==y.full_bypass;
    }
    void refreshTarget(){
        const auto next=target?target():Target{};const auto* t=trackFor(next);
        const auto profile=t?profileFor(*t):groove_riff::InstrumentProfile::unverified;
        // A project snapshot also changes on unrelated edits. They must not
        // interrupt audition; re-evaluate the exact target and its MIDI binding.
        const bool changed=current.track!=next.track||static_cast<bool>(current.project)!=static_cast<bool>(next.project)||
            (current.project&&next.project&&current.project->id!=next.project->id)||!samePreviewTarget(targetTrack(),t)||profile!=activeProfile;
        current=next;
        const auto instrument=t&&!t->inserts.empty()&&t->inserts.front().kind==mrs::InsertKind::vst3?groove_riff::string(t->inserts.front().plugin_name):juce::String{};
        const auto caption=instrument.isNotEmpty()?instrument:t?juce::String("No instrument loaded"):juce::String("Select an instrument track");
        if(targetLabel.getText()!=caption){targetLabel.setText(caption,juce::dontSendNotification);targetLabel.setTooltip(caption);}
        if(!changed)return;
        stopPreview();previewDiagnostics.clear();invalidateDiagnostic();activeProfile=profile;
        selectedRowsChanged(list.getSelectedRow());list.repaint();
    }
    groove_riff::PreparedRiff prepareFor(const groove_riff::Riff& riff,const mrs::Track& track,const std::optional<mrs::ArticulationMap>& map,groove_riff::InstrumentProfile profile,bool preview){const int channel=track.midi_output_channel>=0?track.midi_output_channel:std::max(0,track.midi_channel);return groove_riff::prepareProfile(riff,profile,map,channel,preview);}
    void restorePreviewSelection(){
        // Keep the currently audible riff selected when replacement is rejected.
        if(previewActive&&previewRow>=0&&previewRow<getNumRows()&&list.getSelectedRow()!=previewRow)
            list.selectRow(previewRow);
    }
    void togglePreview(){
        if(previewActive){stopPreview(true);return;}refreshTarget();startSelectedPreview(false);
    }
    void startSelectedPreview(bool replace){
        const auto* riff=selected();const auto* track=targetTrack();if(!riff||!track)return;
        updateAdaptAvailability();
        try{const auto profile=selectedProfile();const auto map=previewMap(profile);auto prepared=prepareFor(riff->riff,*track,map,profile,true);rememberPreviewDiagnostic(list.getSelectedRow(),prepared);if(!prepared.playable()){juce::String diagnostics;for(const auto& e:prepared.blockers)diagnostics+=groove_riff::string(e)+"\n";status.setText(prepared.blockers.empty()?juce::String("No playable events"):groove_riff::string(prepared.blockers.front()),juce::dontSendNotification);status.setTooltip(diagnostics);if(replace)restorePreviewSelection();return;}
            mrs::audio::RiffPreviewOptions options{loopButton.getToggleState(),syncButton.getToggleState()};
            options.riff_adapt=options.sync&&adaptButton.getToggleState();options.replace=replace;
            if(options.riff_adapt)setRiffTessitura(prepared.midi,tessituraPercent(),tessituraChordSteps());
            if(!previewStart||!previewStart(track->id,std::move(prepared.midi),map,options))
                throw std::runtime_error(options.sync?"Sync preview unavailable: use a track without conflicting MIDI/automation":"Groove preview unavailable");
            audibleTessituraPercent=tessituraPercent();pendingTessituraPreview=false;
            const auto oldRow=previewRow;
            previewActive=true;previewRow=list.getSelectedRow();if(!options.sync||!replace)previewPosition={true,options.sync,0.};
            if(oldRow>=0&&oldRow!=previewRow&&oldRow<getNumRows())list.repaintRow(oldRow);
            playButton.setButtonText("Stop");loopButton.setEnabled(false);syncButton.setEnabled(false);startTimerHz(30);
            list.repaintRow(previewRow);
            const auto caption=options.riff_adapt?juce::String("Sync + Riff Adapt"):options.sync?juce::String("Sync preview"):juce::String("Preview at project tempo");
            juce::String diagnostics=caption;for(const auto& warning:prepared.warnings)diagnostics+="\n"+groove_riff::string(warning);
            status.setText(prepared.warnings.empty()?caption:caption+" | Check ! for details",juce::dontSendNotification);status.setTooltip(diagnostics);
        }catch(const std::exception& e){if(replace)restorePreviewSelection();status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}
    }
    void chooseSource(bool directory){
        if(work.valid()||tuningScan.valid()||pendingSource)return;
        juce::Component::SafePointer<GrooveBrowser> safe(this);
        choose(directory,[safe](const juce::File& source){if(safe&&source!=juce::File{})safe->beginTuningScan(source);});
    }
    void beginTuningScan(const juce::File& source){
        if(work.valid()||tuningScan.valid()||pendingSource)return;
        cancel=std::make_shared<std::atomic<bool>>(false);pendingSource=source;tuningRequests.clear();tuningAssignments.clear();nextTuning=0;
        setBusy(true);status.setText("Reading source...",juce::dontSendNotification);status.setTooltip({});
        const auto library=root;const auto state=cancel;
        try{tuningScan=std::async(std::launch::async,[library,source,state]{return groove_riff::scanSourceTuning(library,source,*state);});}
        catch(const std::exception& e){abandonTuning(juce::String::fromUTF8(e.what()));}
    }
    void abandonTuning(const juce::String& message){
        pendingSource.reset();tuningRequests.clear();tuningAssignments.clear();nextTuning=0;
        status.setText(message,juce::dontSendNotification);status.setTooltip(message);setBusy(false);
    }
    class TuningAlert final:public juce::AlertWindow{
    public:
        TuningAlert(GrooveBrowser& owner,const juce::String& message):juce::AlertWindow("Original string pitches",message,juce::MessageBoxIconType::NoIcon,&owner),theme(true){setLookAndFeel(&theme);configureStudioDialogPanel(*this);}
        ~TuningAlert() override{setLookAndFeel(nullptr);}
    private:Theme theme;
    };
    void requestTuning(const juce::String& retry={},const juce::String& initial={}){
        if(!pendingSource||cancel->load()){abandonTuning("Import cancelled");return;}
        while(nextTuning<tuningRequests.size()&&tuningAssignments.contains(tuningRequests[nextTuning].file))++nextTuning;
        if(nextTuning==tuningRequests.size()){
            const auto source=*pendingSource;auto assignments=std::move(tuningAssignments);
            pendingSource.reset();tuningRequests.clear();nextTuning=0;
            beginImport(source,std::move(assignments));return;
        }
        const auto& request=tuningRequests[nextTuning];juce::StringArray ids;
        for(const auto& [id,fret]:request.strings)ids.add(juce::String(id)+" (MIDI 0-"+juce::String(127-fret)+")");
        const auto file=request.file.getRelativePathFrom(pendingSource->isDirectory()?*pendingSource:pendingSource->getParentDirectory());
        juce::String message=file+" needs open-string pitches for:\n"+ids.joinIntoString(", ")+"\nEnter only these string IDs as ID=MIDI, separated by commas.";
        if(tuningRequests.size()>1)message+="\nUse the same pitches for other files only if they have the same original tuning.";
        if(retry.isNotEmpty())message+="\n"+retry;
        auto* dialog=new TuningAlert(*this,message);tuningDialog=dialog;
        dialog->addTextEditor("tuning",initial,"Original open strings (ID=MIDI)");
        dialog->addButton("Import",1,juce::KeyPress(juce::KeyPress::returnKey));
        if(tuningRequests.size()>1)dialog->addButton("Apply to all same IDs",2);
        dialog->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
        if(auto* primary=dialog->getButton(0))configureStudioDialogPrimary(*primary);
        juce::Component::SafePointer<GrooveBrowser> safe(this);
        juce::Component::SafePointer<juce::AlertWindow> alert(dialog);
        dialog->enterModalState(true,juce::ModalCallbackFunction::create([safe,alert](int answer){
            if(!safe||!alert)return;safe->tuningDialog=nullptr;
            if(!answer||safe->cancel->load()){safe->abandonTuning("Import cancelled");return;}
            const auto input=alert->getTextEditorContents("tuning");
            juce::String error;
            try{
                const auto profile=groove_riff::parseTuning(input);const auto& currentRequest=safe->tuningRequests[safe->nextTuning];
                groove_riff::validateMissingTuning(profile,currentRequest.strings);
                safe->tuningAssignments.emplace(currentRequest.file,profile);
                if(answer==2){
                    for(const auto& other:safe->tuningRequests){
                        // This explicit opt-in reuses the entered pitches only
                        // if exactly the same IDs fit all missing frets.
                        try{groove_riff::validateMissingTuning(profile,other.strings);safe->tuningAssignments.try_emplace(other.file,profile);}
                        catch(const std::invalid_argument&){/* ask separately */}
                    }
                }
            }catch(const std::exception& e){error=juce::String::fromUTF8(e.what());}
            // Wait until this modal callback and its auto-deletion complete.
            juce::MessageManager::callAsync([safe,error,input]{if(safe)safe->requestTuning(error,error.isEmpty()?juce::String{}:input);});
        }),true);
    }
    void beginImport(const juce::File& source,groove_riff::TuningAssignments assignments){
        if(work.valid())return;
        setBusy(true);status.setText("Importing...",juce::dontSendNotification);status.setTooltip({});
        const auto library=root;const auto state=cancel;
        work=std::async(std::launch::async,[library,source,assignments=std::move(assignments),state]{return groove_riff::importLibrary(library,source,{},*state,&assignments);});
    }
    void setBusy(bool busy){importFile.setEnabled(!busy);importFolder.setEnabled(!busy);cancelButton.setEnabled(busy);}
    void filter(){stopPreview();previewDiagnostics.clear();invalidateDiagnostic();visible.clear();auto find=search.getText().trim();const auto folder=folders.getSelectedId();for(std::size_t i=0;i<entries.size();++i){const auto& e=entries[i];if(folder>1&&(folder-2>=static_cast<int>(folderNames.size())||e.folder!=folderNames[static_cast<std::size_t>(folder-2)]))continue;if(find.isNotEmpty()&&!groove_riff::string(e.riff.name+" "+e.folder+" "+groove_riff::get(e.riff.source,"Category")).containsIgnoreCase(find))continue;visible.push_back(i);}list.updateContent();list.deselectAllRows();list.repaint();}
    void timerCallback() override{if(isShowing())refreshTarget();
        // Coalesce pointer events instead of replacing the playback schedule
        // for every pixel of a knob drag; commit/cancel flush the final value.
        if(pendingTessituraPreview&&tessituraKnob.gesturing()&&previewActive&&adaptEnabled()&&
            juce::Time::getMillisecondCounter()-lastTessituraPreview>=120){
            pendingTessituraPreview=false;refreshAudibleTessitura();
        }
        if(previewActive&&previewState){
            const auto next=previewState();
            if(!next.playing){resetPreviewVisual();status.setText("Preview stopped",juce::dontSendNotification);}
            else{
                previewPosition=next;
                if(previewRow>=0&&previewRow<getNumRows())list.repaintRow(previewRow);
                if(next.waiting&&syncButton.getToggleState())status.setText("Waiting for next bar",juce::dontSendNotification);
                else if(status.getText()=="Waiting for next bar")status.setText(adaptButton.getToggleState()?"Sync + Riff Adapt":"Sync preview",juce::dontSendNotification);
            }
        }if(tuningScan.valid()&&tuningScan.wait_for(std::chrono::seconds(0))==std::future_status::ready){
            try{
                auto scan=tuningScan.get();
                if(scan.cancelled||cancel->load())abandonTuning("Import cancelled");
                else if(scan.limited)abandonTuning("Source folder limit reached; choose a smaller folder");
                else {tuningRequests=std::move(scan.requests);requestTuning();}
            }catch(const std::exception& e){abandonTuning(juce::String::fromUTF8(e.what()));}
        }
        if(!work.valid()||work.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;try{auto result=work.get();entries=std::move(result.entries);folderNames.clear();for(const auto& e:entries)if(std::find(folderNames.begin(),folderNames.end(),e.folder)==folderNames.end())folderNames.push_back(e.folder);std::sort(folderNames.begin(),folderNames.end());folders.clear(juce::dontSendNotification);folders.addItem("All folders",1);for(std::size_t i=0;i<folderNames.size();++i)folders.addItem(folderNames[i].empty()?"Root":groove_riff::string(folderNames[i]),static_cast<int>(i)+2);folders.setSelectedId(1,juce::dontSendNotification);filter();auto message=juce::String(static_cast<int>(entries.size()))+" grooves";if(result.imported||result.duplicates||result.failed)message+=" | +"+juce::String(static_cast<int>(result.imported))+" / duplicate "+juce::String(static_cast<int>(result.duplicates))+" / failed "+juce::String(static_cast<int>(result.failed));if(result.cancelled)message+=" | Cancelled";if(result.limited)message+=" | Limit reached";status.setText(message,juce::dontSendNotification);juce::String errors;for(const auto& e:result.errors)errors+=groove_riff::string(e)+"\n";status.setTooltip(errors);}catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}setBusy(false);}
    juce::File root;Choose choose;GetTarget target;PreviewStart previewStart;PreviewStop previewStop;PreviewState previewState;ResolveProfile resolveProfile;bool previewActive{};int previewRow{-1};mrs::audio::RiffPreviewState previewPosition{};std::optional<groove_riff::Riff> draggedRiff;int draggedTessitura{};bool draggedChordSteps{},draggedAdapt{};groove_riff::InstrumentProfile activeProfile{groove_riff::InstrumentProfile::unverified};Target current;std::vector<groove_riff::LibraryEntry> entries;std::vector<std::string> folderNames;std::vector<std::size_t> visible;
    juce::TextButton importFile{"Import file"},importFolder{"Import folder"},cancelButton{"Cancel"},playButton{"Play"},loopButton{"Loop"},syncButton{"Sync"},adaptButton;juce::TextEditor search;juce::ComboBox folders;juce::Label status,targetLabel;struct Results final:juce::ListBox {
        explicit Results(GrooveBrowser& browser):juce::ListBox("Grooves",&browser),owner(browser){}
        bool keyPressed(const juce::KeyPress& k) override{
            if(k.isKeyCode(juce::KeyPress::spaceKey)&&!k.getModifiers().isAnyModifierKeyDown()){
                if(!spaceHeld){spaceHeld=true;owner.togglePreview();}return true;
            }
            return juce::ListBox::keyPressed(k);
        }
        bool keyStateChanged(bool down) override{
            if(!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey))spaceHeld=false;
            else return true;
            return juce::ListBox::keyStateChanged(down);
        }
        void focusLost(FocusChangeType change) override{spaceHeld=false;juce::ListBox::focusLost(change);}
        GrooveBrowser& owner;bool spaceHeld{};
    };
    kit::MRKnob tessituraKnob{{"groove-preview-register","Tessitura",kit::Unit::percent,-100,100,0,1,kit::Mapping::bipolar,0},kit::KnobSize::mini};
    kit::MRButton tessituraMode{"Octaves"};
    bool pendingTessituraPreview{};int audibleTessituraPercent{};juce::uint32 lastTessituraPreview{};
    Results list{*this};ScopedTooltipWindow tooltips{*this};std::shared_ptr<std::atomic<bool>> cancel=std::make_shared<std::atomic<bool>>(false);std::future<groove_riff::LibraryResult> work;
    std::future<groove_riff::TuningScan> tuningScan;std::optional<juce::File> pendingSource;
    std::vector<groove_riff::TuningRequest> tuningRequests;groove_riff::TuningAssignments tuningAssignments;
    std::size_t nextTuning{};juce::Component::SafePointer<juce::AlertWindow> tuningDialog;
};
} // namespace ui
