#include "LibraryBrowserView.h"
#include "GrooveBrowser.h"
#include <mrs/recording.hpp>
#include <chrono>
#include <thread>
namespace ui {
void wavDrop263Smoke();
void browserFocus263Smoke(juce::Component&,juce::Component&);
void grooveBrowserSmoke(){
    const auto requireTest=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    const auto temporary=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mr-groove-browser","");struct Cleanup {juce::File path;~Cleanup(){path.deleteRecursively();}} cleanup{temporary};
    const auto sourceDir=temporary.getChildFile("Source");requireTest(sourceDir.createDirectory().wasOk(),"Create riff browser fixture");const auto file=sourceDir.getChildFile("Single note.briff");requireTest(file.replaceWithText(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1" Tempo="90"><String ID="2"><Note Begin="17" End="61" NoteID="48" Velocity="65" Articulation="Sus"/></String></Riff>)"),"Write isolated note fixture");
    const auto library=temporary.getChildFile("Grooves");const std::atomic<bool> cancel{false};requireTest(groove_riff::importLibrary(library,file,{},cancel).imported==1,"Import Groove fixture");
    using P=groove_riff::InstrumentProfile;
    requireTest(groove_riff::identifyAmpleBass("Ample Bass J","Ample Sound","4.0.1")==P::ampleJ&&groove_riff::identifyAmpleBass("Ample Bass Jaco Fretless","Ample Sound","4.0")==P::ampleJF,"Recognize modern bass models by plugin metadata");
    requireTest(groove_riff::identifyAmpleBass("Ample Metal Ray5","Ample Sound","3.7")==P::ampleMetal&&groove_riff::identifyAmpleBass("Ample Metal Ray5","Ample Sound","4.0")==P::ampleRay5&&groove_riff::identifyAmpleBass("Ample Metal Ray5","Ample Sound",{})==P::ampleMetalUnknown,"Metal variants require recognized version");
    requireTest(groove_riff::identifyAmpleBass("Ample Bass J","Unrelated vendor","4.0")==P::unverified&&groove_riff::identifyAmpleBass("Ample Bass J",{},"5.0")==P::ampleJUnknown,"Unrecognized vendor or version is not a guessed modern profile");
    auto project=std::make_shared<mrs::Project>();mrs::Track track;track.id=mrs::new_id();track.name="Target";track.kind=mrs::TrackKind::instrument;
    mrs::NativeInsert instrument;instrument.kind=mrs::InsertKind::vst3;instrument.plugin_name="Ample Bass J";instrument.plugin_path="abj.vst3";instrument.class_id="test-abj";track.inserts.push_back(instrument);
    std::vector<mrs::processing::VstPlugin> catalogue{{"abj.vst3","test-abj","Ample Bass J","Ample Sound","4.0",true}};
    requireTest(groove_riff::trackAmpleBassProfile(track,catalogue)==P::ampleJ&&groove_riff::trackAmpleBassProfile(track)==P::ampleJUnknown,"Recognize version from exact catalogue record only");
    auto generic=track;generic.inserts.clear();generic.name="Ample Bass J";requireTest(groove_riff::trackAmpleBassProfile(generic,catalogue)==P::unverified,"Editable track name never identifies plugin");
    project->tracks.push_back(track);bool playing{},waiting{};double progress{};mrs::audio::RiffPreviewOptions requested;bool sourceMarkers{},rejectNext{},requestedChordSteps{};int requestedPercent{},starts{},stops{},transportStops{};
    auto browser=std::make_unique<GrooveBrowser>(library,[](bool,auto){},[&]{return GrooveBrowser::Target{project,track.id};},[&](const mrs::Id& id,mrs::MidiClip clip,const std::optional<mrs::ArticulationMap>& map,mrs::audio::RiffPreviewOptions options){requested=options;sourceMarkers=!clip.source_chords.empty();requestedPercent=clip.notes.empty()?0:clip.notes.front().tessitura_percent;requestedChordSteps=!clip.notes.empty()&&clip.notes.front().tessitura_chord_steps;requireTest(id==track.id&&map&&*map==groove_riff::profileMap(P::ampleJ)&&clip.notes.size()==1&&clip.notes.front().pitch==48&&clip.notes.front().start==34&&clip.articulations.front().row=="ks24","Preview prepared clip and target without track map");++starts;if(rejectNext){rejectNext=false;return false;}playing=true;return true;},[&](bool stopTransport){++stops;if(stopTransport)++transportStops;playing=false;},[&]{return mrs::audio::RiffPreviewState{playing,waiting,progress};},[&](const mrs::Track& selected){return groove_riff::trackAmpleBassProfile(selected,catalogue);});
    requireTest(browser->targetLabel.getText()=="Ample Bass J"&&browser->targetTrack()!=nullptr,"Groove target is initialized before native peer attachment");
    browser->setSize(192,400);browser->work.wait();browser->timerCallback();requireTest(browser->getNumRows()==1&&browser->getLocalBounds().contains(browser->playButton.getBounds())&&browser->getLocalBounds().contains(browser->list.getBounds()),"Compact Groove browser bounds");
    requireTest(browser->targetLabel.getText()=="Ample Bass J"&&browser->targetLabel.getText()!=groove_riff::string(track.name),"Header shows actual VSTi, not track label");
    for(int width:{192,260,440,600,960}){
        browser->setSize(width,400);
        const std::array<const juce::Component*,12> controls{&browser->importFile,&browser->importFolder,&browser->cancelButton,&browser->search,&browser->folders,&browser->list,&browser->status,&browser->targetLabel,&browser->playButton,&browser->loopButton,&browser->syncButton,&browser->adaptButton};
        for(std::size_t i=0;i<controls.size();++i){
            requireTest(browser->getLocalBounds().contains(controls[i]->getBounds())&&!controls[i]->getBounds().isEmpty(),"Groove header controls fit responsive browser");
            for(std::size_t j=i+1;j<controls.size();++j)requireTest(!controls[i]->getBounds().intersects(controls[j]->getBounds()),"Groove header controls do not overlap");
        }
        requireTest(browser->folders.getY()==browser->search.getY()&&browser->folders.getWidth()<=150,"Folders and search share compact row");
        requireTest(browser->folders.getY()<browser->targetLabel.getY()&&browser->targetLabel.getY()==browser->playButton.getY()&&browser->playButton.getRight()<=width-4,"Selected instrument below the filter with transport on its right");
        requireTest(browser->adaptButton.getX()>browser->syncButton.getX()&&browser->adaptButton.getY()==browser->syncButton.getY(),"Adapt is immediately right of Sync");
        requireTest(browser->list.getY()<90,"No permanent source/profile selector rows");
    }
    browser->setSize(192,400);
    // Keep the 16-pixel metadata row and the 12-pixel chord band intact.
    // The preview has 2-pixel inner padding; chord-bearing riffs gain 5/21
    // of their former note area, not 5/58 of the whole row.
    const auto rowHeight=browser->list.getRowHeight();
    requireTest(rowHeight==63&&GrooveBrowser::rowTitleBounds(180)==juce::Rectangle<int>{6,1,168,16},
        "Groove title stays at the same size while the list row grows");
    for(int width:{180,248,428,588,948}){
        const auto bounds=GrooveBrowser::rowPreviewBounds(width,rowHeight);
        requireTest(bounds==juce::Rectangle<float>{6.f,18.f,static_cast<float>(width-12),42.f}
            &&bounds.reduced(2.f).getHeight()-12.f==26.f,
            "Groove preview adds five pixels to the note region at every width");
        requireTest(GrooveBrowser::previewPlayheadX(bounds,.5)==GrooveBrowser::previewPlayheadX(GrooveBrowser::rowPreviewBounds(width,58),.5),
            "Groove playhead timing remains horizontally aligned after enlarging the note preview");
    }
    const auto badgeCentre=[&](int row){const auto bounds=browser->list.getRowPosition(row,true);return GrooveBrowser::diagnosticBounds(bounds.getWidth()).getCentre()+bounds.getPosition();};
    requireTest(browser->tooltips.getTipFor(browser->loopButton).isEmpty(),"Grooves only shows row diagnostics");
    juce::Label outside;
    outside.setTooltip("Articulation");
    requireTest(browser->tooltips.getTipFor(outside).isEmpty(),"Grooves ignores editor tooltips");
    requireTest(browser->tooltipAt(0,badgeCentre(0)).isEmpty(),"Clean Groove has no diagnostic tooltip, even over badge location");
    browser->entries.front().riff.warnings={"Missing source articulation"};browser->invalidateDiagnostic();
    requireTest(browser->tooltipAt(0,badgeCentre(0)).isEmpty(),"Stale import-only warning does not paint a badge for known playback");
    browser->entries.front().riff.warnings.clear();
    {
        auto& currentRiff=browser->entries.front().riff;auto original=currentRiff;
        currentRiff.controls.push_back({"cc-Bend",0,{{"value","32"},{"curveType","curve"},{"curvePointTickProp","0.5"},{"curvePointValueProp","0.3"}}});
        currentRiff.controls.push_back({"cc-Bend",240,{{"value","0"},{"curveType","stair"}}});
        browser->invalidateDiagnostic();
        requireTest(browser->rowDiagnosticSeverity(0)==0&&browser->tooltipAt(0,badgeCentre(0)).isEmpty(),"Retained curve and scale diagnostics do not show warning badge");
        auto prepared=groove_riff::prepareProfile(currentRiff,P::ampleJ,groove_riff::profileMap(P::ampleJ),0,true);
        requireTest(prepared.playable()&&!prepared.midi.events.empty()&&!prepared.information.empty(),"Original controller values remain playable and diagnosed internally");
        browser->rememberPreviewDiagnostic(0,prepared);
        requireTest(browser->rowDiagnosticSeverity(0)==0,"Runtime approximation should not cache warning badge");
        currentRiff=std::move(original);browser->invalidateDiagnostic();
    }
    { // A real playback warning not stored in historical import warnings.
        auto& currentRiff=browser->entries.front().riff;auto original=currentRiff;
        currentRiff.events.front().legato="hammer-on-pull-off";
        auto next=currentRiff.events.front();next.start=currentRiff.events.front().end+4;next.end=next.start+20;next.pitch=50;next.legato.clear();currentRiff.events.push_back(next);
        browser->invalidateDiagnostic();
        requireTest(browser->rowDiagnosticSeverity(0)==1&&browser->tooltipAt(0,badgeCentre(0)).contains("Legato needs"),"A legato gap warns only on its badge before playback");
        const auto bounds=browser->list.getRowPosition(0,true);
        requireTest(browser->tooltipAt(0,bounds.getPosition()+juce::Point<int>{12,8}).isEmpty(),"Gap diagnostic does not pop up over name");
        currentRiff.events[1].start=currentRiff.events.front().end-2;browser->invalidateDiagnostic();
        requireTest(browser->rowDiagnosticSeverity(0)==0,"True overlapping legato has no false warning");
        currentRiff=std::move(original);browser->invalidateDiagnostic();
    }
    { // Unknown technique is a warning, not a blocker; unresolved pitch is
      // genuinely blocked. Both are distinguished by an actual row tooltip.
        auto& riff=browser->entries.front().riff;auto original=riff;
        riff.events.front().articulation="unmapped:Test technique";
        riff.warnings={"Unsupported source technique: Test technique"};
        browser->invalidateDiagnostic();
        const auto warning=browser->tooltipAt(0,badgeCentre(0));
        requireTest(warning.contains("Single note | 4/4 | ")&&warning.contains("90.0 BPM")&&warning.contains("Preview available with warnings")&&warning.contains("Test technique")&&!GrooveBrowser::hasUnresolvedPitch(riff),"Groove badge names unsupported technique while allowing preview");
        const auto rowBounds=browser->list.getRowPosition(0,true);
        requireTest(browser->tooltipAt(0,rowBounds.getPosition()+juce::Point<int>{12,8}).isEmpty()&&browser->tooltipAt(0,rowBounds.getPosition()+juce::Point<int>{rowBounds.getWidth()/2,30}).isEmpty(),"Hovered name and note preview do not display warnings");
        requireTest(browser->tooltipAt(0,badgeCentre(0)+juce::Point<int>{0,18}).isEmpty(),"Leaving the painted badge does not return cached warning");
        riff.events.front().kind=groove_riff::EventKind::unresolved;riff.events.front().pitch.reset();browser->invalidateDiagnostic();
        requireTest(browser->tooltipAt(0,badgeCentre(0)).contains("Preview blocked")&&GrooveBrowser::hasUnresolvedPitch(riff),"Groove badge distinguishes unresolved pitch blocker");
        riff=std::move(original);browser->invalidateDiagnostic();
    }
    {
        // Force row recycling and test exact current scroll offset and width,
        // with different diagnostic text per row to expose stale cache reuse.
        const auto original=browser->entries;
        for(int i=1;i<=12;++i){
            auto e=original.front();e.riff.name="Fixture "+std::to_string(i);e.riff.events.front().articulation="unmapped:Diagnostic "+std::to_string(i);e.riff.warnings={"Unsupported source technique: Diagnostic "+std::to_string(i)};
            browser->entries.push_back(std::move(e));
        }
        browser->filter();
        browser->list.getViewport()->setViewPosition(0,5*browser->list.getRowHeight());
        requireTest(browser->list.getViewport()->getViewPositionY()>0,"Fixture scrolls Groove list");
        requireTest(browser->tooltipAt(5,badgeCentre(5)).contains("Diagnostic 5"),"Scrolled badge maps to current row");
        requireTest(browser->tooltipAt(0,badgeCentre(0)).isEmpty()&&browser->tooltipAt(5,badgeCentre(5)+juce::Point<int>{-20,0}).isEmpty(),"Offscreen row and scrolled name never return diagnostics");
        browser->list.getViewport()->setViewPosition(0,6*browser->list.getRowHeight());
        requireTest(browser->tooltipText.isEmpty()&&browser->tooltipAt(6,badgeCentre(6)).contains("Diagnostic 6"),"Scroll invalidates cache and newly hovered badge shows current warning");
        browser->entries=original;browser->filter();
        requireTest(browser->tooltipText.isEmpty()&&browser->tooltipAt(0,badgeCentre(0)).isEmpty(),"Filter/reload invalidates previous diagnostics");
    }
    browser->list.selectRow(0);requireTest(browser->list.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))&&playing&&starts==1,"Space did not preview selected riff without a track map");{auto edited=std::make_shared<mrs::Project>(*project);edited->title="Unrelated title edit";project=edited;browser->refreshTarget();requireTest(playing&&starts==1&&stops==0,"Unrelated project snapshot does not stop preview");}requireTest(browser->list.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))&&playing&&starts==1,"Held Space must not retrigger preview");browser->list.keyStateChanged(false);requireTest(browser->list.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))&&!playing&&stops==1,"Space did not stop preview");browser->list.keyStateChanged(false);
    // A second independent riff with the same pitched fixture and one source chord.
    auto second=browser->entries.front();second.riff.name="Second";second.riff.chords.push_back({0,second.riff.length,"C","Maj","","",{}});
    browser->entries.push_back(second);browser->filter();browser->list.selectRow(0);
    requireTest(!browser->adaptButton.isEnabled(),"Riff Adapt is disabled without Sync");
    browser->togglePreview();const auto soloStarts=starts;
    browser->list.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    requireTest(playing&&starts==soloStarts+1&&requested.replace&&!requested.sync&&!requested.riff_adapt&&browser->previewRow==1&&transportStops==0,"Down switches solo preview without stopping transport");
    browser->togglePreview();requireTest(!playing&&transportStops==0,"Solo Stop only stops preview");
    browser->list.selectRow(0);browser->loopButton.setToggleState(true,juce::dontSendNotification);
    browser->syncButton.setToggleState(true,juce::dontSendNotification);browser->syncButton.onClick();
    requireTest(browser->adaptButton.isEnabled(),"Riff Adapt is enabled by Sync");
    browser->adaptButton.setToggleState(true,juce::dontSendNotification);
    browser->togglePreview();
    requireTest(playing&&requested.loop&&requested.sync&&requested.riff_adapt&&!requested.replace&&browser->previewRow==0&&!browser->loopButton.isEnabled(),"Loop and Sync are passed to actual preview start");
    waiting=true;progress=0.;browser->timerCallback();
    requireTest(browser->previewPosition.waiting,"Preview display waits for actual start");
    waiting=false;progress=.5;browser->timerCallback();
    requireTest(!browser->previewPosition.waiting&&browser->previewPosition.progress==.5,"Playhead follows real normalized scheduler position");
    const auto syncStarts=starts;
    browser->list.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    requireTest(playing&&starts==syncStarts+1&&requested.replace&&requested.sync&&requested.riff_adapt&&sourceMarkers&&browser->previewRow==1&&browser->previewPosition.progress==.5&&transportStops==0,"Down replaces synced riff at existing phase without stopping");
    browser->list.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
    requireTest(starts==syncStarts+2&&requested.replace&&browser->previewRow==0,"Up switches back while playing");
    const auto stopsBeforeRejectedSwitch=stops;rejectNext=true;
    browser->list.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    requireTest(playing&&starts==syncStarts+3&&stops==stopsBeforeRejectedSwitch&&browser->previewRow==0&&browser->list.getSelectedRow()==0,"Rejected Sync replacement keeps the old preview and selection");
    browser->adaptButton.setToggleState(false,juce::dontSendNotification);browser->adaptButton.onClick();
    requireTest(starts==syncStarts+4&&requested.replace&&!requested.riff_adapt&&requested.sync,"Adapt can be toggled while synced preview plays");
    progress=.03;browser->timerCallback();
    requireTest(browser->previewPosition.progress==.03,"Playhead follows scheduler loop wrap without timer drift");
    juce::Image cursorImage(juce::Image::ARGB,180,26,true,juce::SoftwareImageType{});
    {juce::Graphics graphics(cursorImage);graphics.fillAll(juce::Colour(panel));GrooveBrowser::paintPreviewPlayhead(graphics,{0,0,180,26},{true,false,.5});}
    const auto x=juce::roundToInt(GrooveBrowser::previewPlayheadX({0,0,180,26},.5));
    requireTest(cursorImage.getPixelAt(x,10).getBrightness()>juce::Colour(panel).getBrightness()&&cursorImage.getPixelAt(20,10)==juce::Colour(panel),"Render one thin preview playhead at the actual position");
    browser->togglePreview();requireTest(!playing&&transportStops==1,"Explicit Sync Stop also stops transport");
    browser->togglePreview();playing=false;browser->timerCallback();
    requireTest(transportStops==1,"Natural preview end does not stop transport");
    requireTest(!browser->previewActive&&browser->previewRow<0&&browser->loopButton.isEnabled(),"Finished preview removes the playhead and releases controls");
    browser->loopButton.setToggleState(false,juce::dontSendNotification);
    browser->syncButton.setToggleState(false,juce::dontSendNotification);browser->syncButton.onClick();
    requireTest(!browser->adaptButton.isEnabled()&&!browser->adaptButton.getToggleState(),"Disabling Sync clears Adapt");
    { // Register belongs to transient preview and the inserted clip, never to the library source.
        requireTest(!browser->tessituraKnob.isVisible(),"No extra register row without active Riff Adapt");
        browser->list.selectRow(1);browser->syncButton.setToggleState(true,juce::dontSendNotification);browser->syncButton.onClick();
        browser->adaptButton.setToggleState(true,juce::dontSendNotification);browser->adaptButton.onClick();
        for(int width:{192,440,960}){
            browser->setSize(width,400);
            requireTest(browser->tessituraKnob.isVisible()&&browser->tessituraMode.isVisible()&&!browser->tessituraKnob.getBounds().intersects(browser->tessituraMode.getBounds())&&browser->getLocalBounds().contains(browser->tessituraMode.getBounds())&&browser->tessituraKnob.slider.getMinimum()==-100&&browser->tessituraKnob.slider.getMaximum()==100&&browser->tessituraKnob.slider.getInterval()==1&&browser->tessituraKnob.slider.getSliderStyle()==juce::Slider::RotaryHorizontalVerticalDrag&&browser->getLocalBounds().contains(browser->tessituraKnob.getBounds())&&!browser->tessituraKnob.getBounds().intersects(browser->importFile.getBounds())&&!browser->tessituraKnob.getBounds().intersects(browser->targetLabel.getBounds()),"Conditional bipolar percent knob fits compact browser");
        }
        browser->togglePreview();requireTest(playing&&sourceMarkers&&requestedPercent==0&&!requestedChordSteps,"Default keeps the source register");
        const auto registerStarts=starts;
        browser->tessituraKnob.slider.setValue(36,juce::sendNotificationSync);
        requireTest(starts==registerStarts+1&&playing&&requested.replace&&requested.riff_adapt&&requestedPercent==36&&!requestedChordSteps&&browser->tessituraKnob.label.getText().contains("36%"),"Turning register restarts harmonic preview at the current phase with selected percentage");
        browser->tessituraMode.setToggleState(true,juce::dontSendNotification);browser->tessituraMode.onClick();
        requireTest(starts==registerStarts+2&&playing&&requested.replace&&requestedChordSteps,"Chord steps replaces preview at current phase");
        juce::SparseSet<int> rows;rows.addRange({1,2});requireTest(browser->getDragSourceDescription(rows).toString()=="mrs-groove-riff","Drag register-adjusted riff");
        browser->tessituraKnob.setValue(48);browser->tessituraMode.setToggleState(false,juce::dontSendNotification);const auto adjusted=browser->takeDrag(track);
        requireTest(adjusted.midi.riff_adapt_enabled&&adjusted.midi.notes.front().tessitura_percent==36&&adjusted.midi.notes.front().tessitura_chord_steps&&adjusted.midi.notes.front().pitch==48&&browser->entries[1].riff.events.front().pitch==48,"Drop captures register and preserves raw note and library pitch");
        requireTest(std::ranges::all_of(adjusted.midi.notes,[](const auto& n){return n.tessitura_percent==(n.service?0:36);}),"Register does not affect service keyswitches");
        browser->syncButton.setToggleState(false,juce::dontSendNotification);browser->syncButton.onClick();browser->list.selectRow(0);browser->setSize(192,400);
        requireTest(!browser->tessituraKnob.isVisible()&&!browser->tessituraMode.isVisible(),"Register hides when Sync is disabled");
    }
    // Inspect a completed software raster, not an active Direct2D drawing context.
    juce::Image preview(juce::Image::ARGB,180,26,true,juce::SoftwareImageType{});
    {juce::Graphics graphics(preview);GrooveBrowser::paintPreview(graphics,browser->selected()->riff,{0,0,180,26});}
    requireTest(preview.getPixelAt(5,12).getBlue()>juce::Colour(panel).getBlue(),"Pitch preview should paint a real note");
    requireTest(preview.getPixelAt(5,6)==juce::Colour(panel)&&preview.getPixelAt(20,12)==juce::Colour(panel),"Pitch preview respects note pitch and timing bounds");
    {auto source=browser->selected()->riff;
        source.chords.push_back({0,source.length,"C","Maj","","",{}});
        // A second pitch makes the first note sit on the bottom of the
        // actual note range. Compare the old and enlarged raster; the chord
        // strip stays fixed while the bottom note moves down five pixels.
        auto high=source.events.front();high.pitch=60;high.start=mrs::ppq;high.end=high.start+mrs::ppq/4;
        source.events.push_back(high);
        const auto height=juce::roundToInt(GrooveBrowser::rowPreviewBounds(192,rowHeight).getHeight());
        juce::Image former(juce::Image::ARGB,180,37,true,juce::SoftwareImageType{});
        juce::Image withSource(juce::Image::ARGB,180,height,true,juce::SoftwareImageType{});
        {juce::Graphics graphics(former);GrooveBrowser::paintPreview(graphics,source,{0,0,180,37});}
        {juce::Graphics graphics(withSource);GrooveBrowser::paintPreview(graphics,source,{0,0,180,static_cast<float>(height)});}
        requireTest(withSource.getPixelAt(150,6)!=juce::Colour(panel),"Source chord marker is rendered above the note preview");
        for(int pixelY=2;pixelY<14;++pixelY)for(int pixelX=2;pixelX<178;++pixelX)
            requireTest(withSource.getPixelAt(pixelX,pixelY)==former.getPixelAt(pixelX,pixelY),"Source chord strip did not grow or move");
        requireTest(former.getPixelAt(5,34).getBlue()>juce::Colour(panel).getBlue()
            &&withSource.getPixelAt(5,34)==juce::Colour(panel)
            &&withSource.getPixelAt(5,39).getBlue()>juce::Colour(panel).getBlue(),
            "Bottom pitched note uses the enlarged area and keeps its time position");
    }
    juce::SparseSet<int> selected;selected.addRange({0,1});requireTest(browser->getDragSourceDescription(selected).toString()=="mrs-groove-riff"&&browser->hasDrag(),"Groove drag payload missing");track.articulations=mrs::ArticulationMap{"Map","sus",10,30,{{"sus","Any user label",0,24,71,-1,false}}};const auto drop=browser->takeDrag(track);requireTest(drop.midi.notes.front().start==34&&drop.midi.articulations.front().row=="sus"&&drop.map==track.articulations&&!browser->hasDrag(),"Drop preserves riff and target map");
    // The target of a drag can be different from the selected audition track.
    // Map by the receiving instrument, not by the previously selected model.
    auto& riff=browser->entries.front().riff;riff.events.front().articulation="tap";browser->invalidateDiagnostic();
    requireTest(browser->getDragSourceDescription(selected).toString()=="mrs-groove-riff","Drag Tap fixture");
    auto fretless=track;fretless.articulations.reset();fretless.inserts.front().plugin_name="Ample Bass Jaco Fretless";fretless.inserts.front().plugin_path="jf.vst3";fretless.inserts.front().class_id="test-jf";
    catalogue.push_back({"jf.vst3","test-jf","Ample Bass Jaco Fretless","Ample Sound","4.0",true});
    const auto unsupported=browser->takeDrag(fretless);
    requireTest(!unsupported.warnings.empty()&&std::ranges::none_of(unsupported.midi.notes,[](const auto& note){return note.pitch==32;})&&std::ranges::any_of(unsupported.midi.notes,[](const auto& note){return note.pitch==48;}),"Tap must not become artificial harmonics on a fretless destination");
    track.articulations.reset();requireTest(browser->getDragSourceDescription(selected).toString()=="mrs-groove-riff","Drag Tap again");
    const auto raw=browser->takeDrag(track);requireTest(!raw.map&&raw.midi.articulations.empty()&&std::ranges::any_of(raw.midi.notes,[](const auto& note){return note.pitch==32;})&&std::ranges::any_of(raw.midi.notes,[](const auto& note){return note.pitch==48;}),"Verified missing target keyswitch remains an ordinary MIDI note");
}
void libraryBrowserSmoke(){
    grooveBrowserSmoke();
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    const auto root=std::filesystem::temp_directory_path()/("mrs-library261-"+mrs::new_id().value);
    std::filesystem::create_directories(root/"samples"/"Jazz");
    struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code ec;std::filesystem::remove_all(path,ec);}}cleanup{root};
    for(const auto* name:{"Brush_120BPM_Loop.wav","Kick_oneshot.wav"}){
        mrs::audio::Recorder recorder(root/"samples"/"Jazz"/name,48000,0,{0});std::array<float,512> pcm{};pcm.fill(.25f);recorder.capture(pcm.data(),1,512,0);recorder.finish();
    }
    mrs::library::SampleLibrary library(root/"catalog.sqlite");
    Theme theme;
    bool playing{};int previews{};
    LibraryBrowserView browser(library,[&](const auto&,double){++previews;playing=true;return true;},[&]{playing=false;},[&]{return std::tuple{playing,.25f,false};});
    browser.setLookAndFeel(&theme);
    const auto pump=[&](const auto& ready){
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(std::chrono::steady_clock::now()<until){auto snap=library.snapshot();browser.setSnapshot(snap);if(ready(*snap)&&!browser.pendingQuery)return;std::this_thread::sleep_for(std::chrono::milliseconds(2));}
        throw std::runtime_error("Library UI worker timed out");
    };
    library.add_source(root/"samples");pump([](const auto& snap){return snap.phase==mrs::library::Phase::idle&&snap.visible_assets==2&&!snap.analysis.running;});
    browser.setSize(260,640);check(browser.rootMode&&browser.cards.size()==1,"Folders root should show source cover cards");
    check(browser.assetIndex(0,0)<0,"Folder card must not masquerade as a WAV drag");
    const auto snapshot=[&](const juce::String& name){for(float scale:{1.f,1.25f,1.5f,2.f}){
        const auto file=juce::File::getCurrentWorkingDirectory().getChildFile("juce-library261-"+name+"-"+juce::String(static_cast<int>(scale*100))+".png");
        auto output=file.createOutputStream();check(output!=nullptr,"Create Library preview");
        check(juce::PNGImageFormat().writeImageToStream(browser.createComponentSnapshot(browser.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*output),"Write Library preview");
    }};
    snapshot("folders-260");
    const auto actualSources=browser.view;
    auto tiles=std::make_shared<mrs::library::Snapshot>(*actualSources);++tiles->revision;
    for(int i=1;i<4;++i){auto source=tiles->sources.front();source.id+=i;source.root=root/("Pack "+std::to_string(i));tiles->sources.push_back(source);}
    browser.setSize(600,640);browser.setSnapshot(tiles);
    check(browser.cardColumns()==4&&browser.cardRows()==browser.cardRowSpan(),"Normal-width folder grid fits four large cards across");
    const auto checkTile=[&](int column){
        const int cell=browser.results.getVisibleRowWidth()/browser.cardColumns();
        const auto tile=browser.largeCardLayout(cell,column);
        check(tile.bounds.getWidth()==tile.bounds.getHeight()&&tile.bounds.getWidth()>0,"Folder and pack covers are square");
        check(tile.bounds.contains(tile.caption)&&tile.caption.getX()<tile.menu.getX()
              &&tile.caption.getBottom()<tile.title.getY(),"Pack information sits at the upper left of the cover");
        check(tile.bounds.contains(tile.title)&&tile.title.getBottom()==tile.bounds.getBottom()&&tile.title.getHeight()==36,
              "Two-line title ends at the bottom of the cover");
        const auto point=tile.title.getCentre();
        const int height=browser.results.getRowHeight();
        check(browser.cardIndex(point.y/height,{point.x,point.y%height})==column
              &&browser.assetIndex(point.y/height,point.x)<0,"The title opens its folder or pack and cannot drag a WAV");
        check(browser.cardIndex(0,{tile.bounds.getCentreX(),0})<0,"Spacing outside the cover is not a card");
    };
    checkTile(3);
    snapshot("folders-600");
    browser.setSnapshot(actualSources);
    browser.section=LibraryBrowserView::Section::tags;browser.tagPath="Pack";browser.refreshControls();
    check(browser.cards.size()==1&&browser.cards.front().label=="samples"&&browser.cards.front().artSource==actualSources->sources.front().id&&browser.largeCards(),"Pack cards represent added sources and inherit their cover source");
    checkTile(0);
    snapshot("packs-600");
    browser.section=LibraryBrowserView::Section::folders;browser.tagPath.clear();browser.refreshControls();browser.setSize(260,640);
    browser.openCard(browser.cards.front());pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    check(browser.cards.size()==1&&browser.cards.front().key=="Jazz","Folder navigation must list direct children");
    check(browser.assetIndex(browser.cardRows(),0)==0&&browser.results.getRowHeight()==60,"Tall folder covers preserve compact sample rows and their indices in a mixed list");
    browser.results.selectRow(browser.cardRows());const auto beforeResize=browser.selectedAssets();browser.setSize(600,640);
    check(browser.selectedAssets()==beforeResize,"Changing cover grid size preserves the selected sample below folders");
    browser.setSize(260,640);
    browser.openCard(browser.cards.front());pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    check(browser.cards.empty()&&browser.assetIndex(0,0)==0,"Folder navigation must preserve WAV indices");
    check(browser.results.getRowHeight()==60,"Sample rows stay compact without a separate waveform lane");
    check(browser.rowLayout(260,60).wave.isEmpty(),"Narrow results hide waveforms");
    for(int width:{380,440,500,559}){
        const auto compact=browser.rowLayout(width,60);
        check(compact.wave.getWidth()>=64&&compact.wave.getRight()<=width-30&&compact.title.getWidth()>=std::clamp(browser.pageNameWidth,1,150),"Waveforms remain visible when medium-width rows still have room");
    }
    const auto wide=browser.rowLayout(960,60);
    check(wide.wave.getWidth()<=160&&wide.wave.getX()>wide.title.getRight()&&wide.wave.getBottom()<=60,"Wide waveform stays short, beside filename and inside row");
    check(wide.instrument.getCentreY()==wide.wave.getCentreY()&&wide.instrument.getRight()<wide.wave.getX()&&wide.title.getRight()<wide.instrument.getX(),"Instrument and waveform share a horizontal line after the filename column");
    const auto bounded=browser.rowLayout(560,60);
    check(bounded.wave.getRight()<=560-30&&bounded.title.getWidth()>0&&bounded.title.getRight()<bounded.wave.getX(),"Shared page columns keep separate waveform/title hit regions");
    const auto font=Theme::detailFont().withHeight(14.f).boldened();int widest{};
    for(const auto& item:browser.view->assets){const auto at=item.relative_path.find_last_of('/');widest=std::max(widest,juce::GlyphArrangement::getStringWidthInt(font,juce::String(item.relative_path.substr(at==std::string::npos?0:at+1)))+2);}
    check(browser.pageNameWidth==widest&&wide.title.getWidth()==widest,"Wave and instrument columns align to longest filename on current page");
    browser.invalidatePreview();
    const auto firstWave=browser.waveKey(browser.view->assets.front());
    {
        std::lock_guard lock(browser.waveMutex);
        for(std::size_t i=0;i<browser.waveCapacity-1;++i){LibraryBrowserView::RowWave stale;stale.lastUse=++browser.waveUse;browser.waveCache.emplace("zz-stale-"+std::to_string(i),std::move(stale));}
        LibraryBrowserView::RowWave visible;visible.wav.peaks.fill(.25f);visible.lastUse=++browser.waveUse;browser.waveCache.emplace(firstWave,std::move(visible));
    }
    check(browser.rowWave(browser.view->assets.front()).has_value(),"Painted waveform remains cached");
    const auto untilWave=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(!browser.rowWave(browser.view->assets[1])&&std::chrono::steady_clock::now()<untilWave)std::this_thread::sleep_for(std::chrono::milliseconds(2));
    {
        std::lock_guard lock(browser.waveMutex);
        check(browser.waveCache.contains(browser.waveKey(browser.view->assets[1]))&&browser.waveCache.contains(firstWave)&&!browser.waveCache.contains("zz-stale-0"),"Worker completion evicts the oldest unused wave, never the visible lexically first key");
        check(browser.waveCache.size()==browser.waveCapacity&&browser.waveCapacity>=300,"Bounded waveform cache holds a complete maximum results page");
    }
    const auto point=juce::Point<int>{123,234};
    check(browser.popupOptions(&browser.results,point).getTargetScreenArea()==juce::Rectangle<int>{123,234,1,1},"Context menu anchors at exact screen click rather than full list bounds");
    check(browser.back.getY()==browser.counter.getY()&&browser.breadcrumb.getY()==browser.counter.getY(),"Back and location share the results toolbar row");
    check(browser.packButton.getX()>browser.genres.getX()&&browser.packButton.getY()==browser.genres.getY(),"Pack chooser follows Genres");
    check(browser.stopPreview.getWidth()==28&&browser.stopPreview.getHeight()==24,"Player does not reserve an oversized Stop field");
    const auto ordinaryQuery=browser.query;
    browser.query.similar_asset_id=browser.view->assets.front().id;browser.sendQuery();pump([&](const auto& snap){return snap.query==browser.query;});
    check(browser.view->visible_assets==1&&!browser.sorts.isEnabled()&&browser.sorts.getText()=="Feature match","Similar-sound mode ranks analysed assets and identifies its sort");
    check(browser.getTooltipForRow(0).contains("Feature comparison:"),"Similarity exposes the descriptor differences behind ranking");
    browser.query=ordinaryQuery;browser.sendQuery();pump([&](const auto& snap){return snap.query==browser.query;});check(browser.sorts.isEnabled(),"Leaving similarity restores ordinary sorting");
    browser.results.selectRow(0);const auto selectedBefore=browser.selectedAssets();
    const auto beforePublication=browser.view;
    auto analysed=std::make_shared<mrs::library::Snapshot>(*browser.view);++analysed->revision;analysed->analysis.completed++;
    browser.setSnapshot(analysed);check(browser.selectedAssets()==selectedBefore,"Background feature publications preserve browser selection");
    browser.setSnapshot(beforePublication);
    mrs::library::AudioAsset unknown;unknown.id=-1;check(browser.rowGlyph(unknown,false,false)=="unknown","Unknown type must not masquerade as One-shot");
    check(browser.rowGlyph(browser.view->assets[0],false,false)=="loop"&&browser.rowGlyph(browser.view->assets[1],false,false)=="sample_one_shot","Loop and One-shot have separate glyphs");
    check(browser.rowGlyph(browser.view->assets[0],false,true)=="play"&&browser.rowGlyph(browser.view->assets[1],true,false)=="play","Hover and keyboard selection expose Play");
    juce::SparseSet<int> dragRows;dragRows.addRange({0,1});int dragX{},dragY{};
    const auto drag=browser.results.createSnapshotOfRows(dragRows,dragX,dragY);
    const auto mouse=browser.results.getMouseXYRelative();
    check(drag.getImage().getWidth()==240&&drag.getImage().getHeight()==36&&dragX==mouse.x+18&&dragY==mouse.y+12,"Compact drag label follows cursor leaving insertion preview ahead");
    browserFocus263Smoke(browser,browser.results);
    browser.sendQuery();pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    const auto catalogue=browser.view;auto covers=std::make_shared<mrs::library::Snapshot>(*catalogue);
    const auto sourceId=covers->assets.front().source_id;
    covers->covers.push_back({"folder",sourceId,"","pack.png"});
    covers->covers.push_back({"folder",sourceId,"Jazz","category.png"});
    browser.view=covers;
    check(browser.sampleCover(covers->assets.front())=="managed:pack.png","Sample cover comes from pack rather than nested category");
    browser.view=catalogue;
    browser.results.selectRow(0);browser.results.selectRow(1,true,false);
    check(browser.selectedAssets().size()==2,"List mode must retain multiple WAV selection");
    browser.results.selectRow(1,false,true);browser.playPause.onClick();
    check(previews==1&&playing&&browser.activePreviewId==browser.view->assets[1].id,"Footer Play follows selected WAV using the existing preview path");
    browser.previousSound.onClick();check(previews==2&&browser.activePreviewId==browser.view->assets.front().id,"Footer previous sample follows active audition");
    browser.stopPreview.onClick();check(!playing&&browser.activePreviewId==0,"Footer Stop cancels audition");
    browser.results.selectRow(0,false,true);
    check(browser.results.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))&&playing,"Space starts browser audition");
    check(browser.rowGlyph(browser.view->assets[0],false,false)=="stop","Playing sample exposes Stop even without hover");
    const auto started=previews;
    check(browser.results.keyPressed(juce::KeyPress(juce::KeyPress::downKey))&&previews==started+1&&browser.activePreviewId==browser.view->assets[1].id,"Down selects and auditions next sample");
    browser.results.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    check(previews==started+1,"Last-row arrow does not restart the same sample");
    browser.results.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));
    check(!playing&&!browser.keyboardAudition,"Second Space disables audition");
    browser.results.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
    check(previews==started+1&&browser.selectedAssets().front()==browser.view->assets[0].id,"Arrows select silently after stopping");
    check(browser.details.getText().contains("Brush_120BPM_Loop.wav")&&browser.details.getText().contains("BPM"),"Selected file path and technical details belong in footer");
    browser.setSize(960,640);
    const auto control=browser.rowLayout(browser.results.getWidth(),browser.results.getRowHeight()).control.getCentre().toFloat();
    const auto click=juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),control,juce::ModifierKeys::leftButtonModifier,1,0,0,0,0,&browser.results,&browser.results,juce::Time::getCurrentTime(),control,juce::Time::getCurrentTime(),1,false);
    browser.listBoxItemClicked(0,click);check(playing&&browser.rowGlyph(browser.view->assets[0],true,false)=="stop","Inline Play starts existing preview");
    snapshot("samples-playing-960");
    browser.listBoxItemClicked(0,click);check(!playing&&!browser.keyboardAudition&&browser.activePreviewId==0,"Inline Stop stops and disarms arrow audition");
    browser.setSize(260,640);snapshot("samples-260");
    check(!browser.browserKey(juce::KeyPress('A')),"Unrelated browser keys remain unhandled");

    browser.setVisible(true);
    browser.setSize(440,330);
    browser.results.selectRow(1);
    const auto selectedBeforeClose=browser.selectedAssets();
    const auto queryBeforeClose=browser.query;
    browser.results.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));
    check(playing,"Browser reopen fixture starts audition");
    auto* viewport=browser.results.getViewport();
    viewport->setViewPosition(0,20);
    const int scrollBeforeClose=viewport->getViewPositionY();
    check(scrollBeforeClose>0&&!selectedBeforeClose.empty(),"Browser reopen fixture has a vertical scroll position and selected sample");
    browser.setVisible(false);
    check(!playing&&!browser.keyboardAudition,"Hiding the library stops audition");
    auto otherQuery=std::make_shared<mrs::library::Snapshot>(*browser.view);
    otherQuery->revision+=100;otherQuery->query.search="Edit Tags search";
    browser.setSnapshot(otherQuery);
    check(browser.query==queryBeforeClose,"An editor query cannot overwrite the hidden library");
    const auto beforeReopen=browser.revision;
    browser.setVisible(true);
    pump([&](const auto& snap){return snap.revision>beforeReopen&&snap.query==queryBeforeClose;});
    check(browser.selectedAssets()==selectedBeforeClose&&viewport->getViewPositionY()==scrollBeforeClose,
          "Reopening the library restores the sample selection and scroll position");
    check(!playing&&!browser.keyboardAudition,"Reopening the library does not restart audition");
    browser.setSize(260,640);

    browser.query.search="jazz brushes";browser.rootMode=false;browser.sendQuery();
    pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    check(browser.view->visible_assets==1,"Library text query must combine filename and tags");
    auto foreign=std::make_shared<mrs::library::Snapshot>(*browser.view);foreign->revision+=100;foreign->query.search="Edit Tags search";
    browser.pendingQuery=true;browser.setSnapshot(foreign);
    check(browser.query.search=="jazz brushes","A foreign editor query must not replace a pending browser search");
    browser.sendQuery();pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    browser.setSize(440,640);browser.listGrid.onClick();
    check(browser.gridView,"Grid mode uses a single WAV card");
    snapshot("samples-440");
    for(const auto* component:std::array<const juce::Component*,8>{&browser.search,&browser.instruments,&browser.genres,&browser.packButton,&browser.typeButton,&browser.keyButton,&browser.bpmButton,&browser.results})
        check(browser.getLocalBounds().contains(component->getBounds()),"Library controls escape narrow/wide browser bounds");
    browser.chooseSection(LibraryBrowserView::Section::tags);pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    check(browser.rootMode&&!browser.cards.empty()&&browser.cards.front().kind=="group","Tags root needs category cover cards");
    browser.openCard(browser.cards.front());check(!browser.cards.empty()&&browser.cards.front().kind=="tag","Category opens tag cards");
    library.create_collection("Session");pump([](const auto& snap){return snap.phase==mrs::library::Phase::idle&&!snap.collections.empty();});
    browser.chooseSection(LibraryBrowserView::Section::collections);pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    check(browser.cards.size()==1&&browser.cards.front().kind=="collection","Collections root needs cover cards");
    browser.openCard(browser.cards.front());pump([&](const auto& snap){return snap.query==browser.query&&snap.phase==mrs::library::Phase::idle;});
    check(browser.view->visible_assets==0&&!browser.rootMode,"Empty collection should stay in collection scope");
    wavDrop263Smoke();
}
}
