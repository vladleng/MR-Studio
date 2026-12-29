#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <set>
#include "PianoRoll.h"
#include "ArticulationLane.h"
#include "ArticulationEditor.h"
#include "MidiGroovePanel.h"
#include "GraphiteWindow.h"
// Native caption support includes windows.h; keep its legacy macros out of editor code.
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif
#include "MusicalGrid.h"
#include "MusicalEdit.h"
#include "ControllerEditor.h"
#include "LastTouchedControl.h"
#include "ClipPluginAutomationPanel.h"
#include "WaveformView.h"
#include "ChordTrack.h"
#include "SectionTrack.h"
#include "MarkerTrack.h"
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <map>
#include <limits>
#include <numeric>
#include <stop_token>
#include <vector>
#include <mrs/vst3.hpp>
#include <mrs/pitch_net.hpp>
#include <mrs/pitch_tone.hpp>
namespace ui {
namespace {
class EditorDialLook final : public juce::LookAndFeel_V4 {
    void drawRotarySlider(juce::Graphics& g,int x,int y,int width,int height,float position,
                          float start,float end,juce::Slider& slider) override {
        const auto area=juce::Rectangle<int>{x,y,width,height}.toFloat();
        const auto center=area.getCentre();
        const auto radius=area.getWidth()<area.getHeight()?area.getWidth()*0.5f-3.f:area.getHeight()*0.5f-3.f;
        if(radius<=0.f)return;
        const bool pressed=slider.isEnabled()&&(slider.isMouseButtonDown()||
            static_cast<bool>(slider.getProperties()["mrPitchDialGesture"]));
        const auto drawArc=[&](float from,float stop,juce::Colour colour,float thickness){
            juce::Path arc;
            arc.addCentredArc(center.x,center.y,radius,radius,0.f,from,stop,true);
            g.setColour(colour);
            g.strokePath(arc,juce::PathStrokeType(thickness,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
        };
        const auto blue=slider.findColour(juce::Slider::rotarySliderFillColourId);
        if(static_cast<bool>(slider.getProperties()["mrPitchTransitionDial"])){
            const auto face=juce::Rectangle<float>{radius*2.f,radius*2.f}.withCentre(center);
            const auto angle=start+(end-start)*position;
            const auto neutral=(start+end)*.5f;
            g.setColour(kit::colour(slider,ColourRole::raised));
            g.fillEllipse(face);
            drawArc(start,end,slider.findColour(juce::Slider::rotarySliderOutlineColourId),1.8f);
            if(std::abs(angle-neutral)>.002f)
                drawArc(std::min(angle,neutral),std::max(angle,neutral),blue,2.4f);
            const juce::Point<float> direction{std::sin(angle),-std::cos(angle)};
            g.setColour(blue);
            g.drawLine({center+direction*(radius*.35f),center+direction*(radius*.78f)},2.f);
            return;
        }
        drawArc(start,end,pressed&&position<=0.f?blue.withAlpha(.38f):slider.findColour(juce::Slider::rotarySliderOutlineColourId),1.6f);
        if(position>0.f)drawArc(start,start+(end-start)*position,
            pressed?blue.brighter(.45f):blue.withMultipliedAlpha(slider.isEnabled()?1.f:.35f),pressed?2.4f:1.6f);
    }
};
} // namespace
class MidiClipPanel final : public juce::Component {
public:
    MidiClipPanel(Desktop& d,mrs::Id clip):owner(d),id(std::move(clip)),hostClip(id),roll(d,id),controllerLane(d,id){
        setLookAndFeel(&owner.theme);setName("Piano roll");
        getProperties().set("mrs-midi-editor",true);
        velocityHeight=owner.view.midiVelocityHeight;laneHeight=owner.view.midiControllerHeight;
        for(auto* b:{&drumMode,&drumMap,&expand,&collapse})b->setVisible(false);
        addAndMakeVisible(controllerLane);controllerLane.setComponentID("embedded-controllers");controllerLane.setEmbedded();controllerLane.setVisible(owner.view.controllersOpen);
        if(!owner.standaloneLive){
            pluginAutomation=std::make_unique<ClipPluginAutomationPanel>(owner);
            addChildComponent(*pluginAutomation);
            lastTouch=std::make_unique<LastTouchedControl>(owner,[this]()->std::optional<mrs::Id>{
                const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
                return c==p->clips.end()?std::optional<mrs::Id>{}:c->track;
            });
            lastTouch->onAdd=[this](auto key,auto steps){selectPluginAutomation(key,steps);};
            addAndMakeVisible(*lastTouch);
            divider.addAndMakeVisible(automationCatalogue);
            automationCatalogue.setComponentID("piano-automation-catalogue");
            automationCatalogue.setTooltip("Choose MIDI or plugin automation");
            automationCatalogue.onClick=[this]{chooseAutomation();};
        }
        addAndMakeVisible(artLane);
        if(!owner.standaloneLive)artLane.install(sideBody);
        viewport.changed=[this]{alignControllers();velocity.repaint();};roll.selectionChanged=[this]{velocity.repaint();artLane.update();syncTessitura();};roll.viewChanged=[this]{
            if(viewport.getWidth()>0 && (artLane.getHeight()!=artLane.height()||(roll.drums&&lastRollExtent!=juce::Point<int>{roll.getWidth(),roll.getHeight()})))
                layoutEditorPanes(viewport.getX(),viewport.getWidth());
            alignControllers();velocity.repaint();
            if(clipArranger.isVisible())syncClipArrangerAvailability();
            syncEditorTrackControls();
        };
        roll.followPosition=[this](float x){followPlayback(x);};
#if defined(MRS_DRUM_MAP_UI)
        if(!owner.standaloneLive){
            for(auto* b:{&drumMode,&drumMap,&expand,&collapse})sideBody.addAndMakeVisible(*b);
            drumMode.setComponentID("midi-view-mode");drumMap.setComponentID("midi-display-map");
            drumMode.onClick=[this]{owner.run([this]{setDrumMode(!roll.drums);});};drumMap.onClick=[this]{chooseMap();};
            expand.onClick=[this]{foldAll(false);};collapse.onClick=[this]{foldAll(true);};
            roll.foldAllDrums=[this](bool folded){foldAll(folded);};
            roll.toggleDrumGroup=[this](const auto& group){updateFold([&](auto& binding){const auto at=std::find(binding.collapsed.begin(),binding.collapsed.end(),group);if(at==binding.collapsed.end())binding.collapsed.push_back(group);else binding.collapsed.erase(at);});};
        }
#endif
        if(!owner.standaloneLive){addChildComponent(velocity);velocity.setVisible(false);}
        roll.wheel=[this](float delta,juce::ModifierKeys mods,float x,float y){wheel(delta,mods,x,y);};
        controllerLane.wheel=[this](const juce::MouseEvent& e,const juce::MouseWheelDetails& w){
            // Translate lane coordinates into the shared roll, including scroll offset.
            // Vertical zoom uses the visible roll centre, not an offscreen lane Y.
            const auto translated=e.getEventRelativeTo(&roll);
            const auto anchored=translated.withNewPosition(juce::Point<float>{translated.position.x,viewport.getViewPositionY()+viewport.getViewHeight()*.5f});
            roll.mouseWheelMove(anchored,w);
        };
        if(pluginAutomation)pluginAutomation->wheel=controllerLane.wheel;
        addAndMakeVisible(sideViewport);sideViewport.setViewedComponent(&sideBody,false);sideViewport.setScrollBarsShown(true,false);
        if(!owner.standaloneLive){
            addChildComponent(musicalLanes);musicalLanes.setComponentID("midi-musical-lanes");musicalLanes.setInterceptsMouseClicks(true,false);
            for(auto* b:{&showSections,&showChords,&pianoVelocity}){sideBody.addAndMakeVisible(*b);b->getProperties().set("channelFont",true);b->setWantsKeyboardFocus(false);}
            showSections.setComponentID("midi-show-sections");showSections.setTitle("Show Sections");showSections.setTooltip("Show or hide Sections");
            showChords.setComponentID("midi-show-chord-track");showChords.setTitle("Show Chord Track");showChords.setTooltip("Show or hide Chord Track");
            pianoVelocity.setComponentID("midi-show-velocity");pianoVelocity.setTitle("Show Velocity");pianoVelocity.setTooltip("Show or hide the MIDI velocity lane");
            pianoVelocity.onClick=[this]{roll.cancel();controllerLane.cancelGesture();velocity.cancel();owner.view.midiVelocityOpen=!owner.view.midiVelocityOpen;updateVelocityVisibility();resized();owner.syncMidiEditorTools();owner.saveSettings();};
            showSections.onClick=[this]{owner.view.midiShowSections=!owner.view.midiShowSections;updateMusicalLanes();owner.syncMidiEditorTools();owner.saveSettings();};
            showChords.onClick=[this]{owner.view.midiShowChords=!owner.view.midiShowChords;updateMusicalLanes();owner.syncMidiEditorTools();owner.saveSettings();};
            for(auto* b:{&harmonyGuide,&clipArranger}){
                addChildComponent(*b);
                b->getProperties().set("mrSmallToolbarIcon",true);
            }
            sideBody.addChildComponent(tessitura);sideBody.addChildComponent(tessituraMode);
            tessituraMode.setComponentID("piano-tessitura-mode");tessituraMode.setTooltip("Switch between octave shifts and chord steps (root stays in octaves)");
            tessituraMode.setClickingTogglesState(true);tessituraMode.setWantsKeyboardFocus(false);
            tessituraMode.onClick=[this]{roll.setTessitura(juce::roundToInt(tessitura.value()),tessituraMode.getToggleState());syncTessitura();};
            tessitura.setComponentID("piano-tessitura");tessitura.slider.setTooltip("Relative register: left lowers highest notes, right raises lowest notes; selection or whole clip");
            tessitura.slider.setLookAndFeel(&quantizeDialLook);
            tessitura.slider.setColour(juce::Slider::rotarySliderFillColourId,juce::Colour(0xff32aaff));
            tessitura.onEvent=[this](const kit::ControlEvent& e){const auto value=static_cast<int>(e.value);tessitura.label.setText("Tessitura: "+juce::String(value)+"%",juce::dontSendNotification);switch(e.phase){case kit::Phase::begin:roll.beginTessituraPreview();break;case kit::Phase::preview:roll.previewTessitura(value,tessituraMode.getToggleState());break;case kit::Phase::commit:roll.commitTessituraPreview(value,tessituraMode.getToggleState());syncTessitura();break;case kit::Phase::cancel:roll.clearTessituraPreview();syncTessitura();break;}};
            prelisten.rotary=true;
            prelisten.setComponentID("piano-prelisten");
            prelisten.setTitle("Pre-listen");
            sideBody.addChildComponent(prelisten);
            sideBody.addChildComponent(prelistenBase);
            sideBody.addChildComponent(prelistenLabel);
            prelistenLabel.setText("Pre-listen",juce::dontSendNotification);
            prelistenLabel.setFont(Theme::channelFont());
            prelistenBase.setComponentID("piano-prelisten-base");
            prelistenBase.setTitle("Pre-listen duration");
            prelistenBase.addItem("Off",mrs::desktop::prelisten_off);
            for(int division:{32,16,8,4})prelistenBase.addItem("1/"+juce::String(division),division);
            prelistenBase.onChange=[this]{
                const auto track=roll.trackId();
                owner.run([&]{owner.app.set_track_prelisten(track,owner.app.track_prelisten(track),prelistenBase.getSelectedId());});
                owner.syncInspector(true);owner.syncMidiEditorTools();roll.repaint();
            };
            prelisten.preview=[this](double value){showPrelisten(value);};
            prelisten.cancel=[this]{showPrelisten(prelisten.value);};
            prelisten.commit=[this](double value){
                const auto track=roll.trackId();
                owner.run([&]{owner.app.set_track_prelisten(track,value*mrs::desktop::max_prelisten);});
                owner.syncInspector(true);owner.syncMidiEditorTools();
                showPrelisten(value);roll.repaint();
            };
            harmonyGuide.getProperties().set("mrHostIcon","harmony_colours");
            clipArranger.getProperties().set("mrHostIcon","arranger");
            harmonyGuide.setComponentID("piano-harmony-guide");
            harmonyGuide.setTitle("Piano Roll harmony colours and note degrees");
            harmonyGuide.setTooltip("Show chord degrees on notes and highlight root (blue), third (yellow), fifth (green), seventh (purple), extensions (orange) and alterations (red). Visual only.");
            harmonyGuide.onClick=[this]{
                owner.view.midiShowHarmonyGuide=!owner.view.midiShowHarmonyGuide;
                syncArrangerTools();roll.repaint();owner.syncMidiEditorTools();owner.saveSettings();
            };
            clipArranger.setComponentID("piano-clip-smart-arranger");
            clipArranger.setTitle("Smart Arranger for this MIDI clip");
            clipArranger.onClick=[this]{
                syncArrangerTools();
                if(roll.drums||!clipArranger.isVisible()||!clipArranger.isEnabled())return;
                const auto p=owner.project();
                const auto at=std::ranges::find(p->clips,id,&mrs::Clip::id);
                if(at==p->clips.end()||!at->midi)return;
                const auto clipId=at->id;
                roll.cancel();controllerLane.cancelGesture();velocity.cancel();
                if(riffAdaptControl){
                    if(at->smart_arranger_enabled&&mrs::audio::bass_arranger(*p,at->track)){
                        sourceLaneRequested=clipId;updateMusicalLanes();
                        sourceChordMenu(clipArranger,clipArranger.getLocalBounds().getCentre(),at->midi->source_offset);
                        return;
                    }
                    if(!at->midi->riff_adapt_enabled&&std::ranges::none_of(at->midi->source_chords,[](const auto& marker){return marker.harmony.has_value();})){
                        sourceLaneRequested=clipId;updateMusicalLanes();
                        const auto sourceStart=at->midi->source_offset;
                        const auto marker=std::ranges::find_if(at->midi->source_chords,[&](const auto& c){return c.end>sourceStart&&c.start<sourceStart+at->midi->length;});
                        editSourceChord(marker==at->midi->source_chords.end()?sourceStart:std::max(sourceStart,marker->start),false);
                        return;
                    }
                    const bool enabled=!at->midi->riff_adapt_enabled;
                    owner.run([&]{owner.app.set_clip_riff_adapt_enabled(clipId,enabled);});
                }else{
                    const bool enabled=!at->smart_arranger_enabled;
                    owner.run([&]{owner.app.set_clip_smart_arranger_enabled(clipId,enabled);});
                }
                roll.sync();reload();
            };
        }
        addAndMakeVisible(viewport);viewport.setViewedComponent(&roll,false);viewport.setScrollBarsShown(true,true);
        controllerLane.toFront(false);addAndMakeVisible(divider);addAndMakeVisible(blockDivider);
        for(std::size_t i=0;i<quickCC.size();++i){auto& b=quickCC[i];divider.addChildComponent(b);b.setComponentID("controller-lane-"+juce::String(static_cast<int>(i)+1));b.getProperties().set("channelFont",true);b.onClick=[this,i]{if(i<controllerKeys.size()){roll.cancel();if(pluginAutomation)pluginAutomation->clear();controllerLane.selectLane(controllerKeys[i]);resized();}};}
        divider.addChildComponent(controllerMenu);controllerMenu.setComponentID("controller-populated-lanes");controllerMenu.setTitle("Select a controller in this MIDI clip");controllerMenu.setTextWhenNothingSelected("Controllers");
        controllerMenu.getProperties().set("channelFont",true);controllerMenu.onChange=[this]{const int at=controllerMenu.getSelectedId()-1;if(at>=0&&at<static_cast<int>(controllerKeys.size())){roll.cancel();if(pluginAutomation)pluginAutomation->clear();controllerLane.selectLane(controllerKeys[static_cast<std::size_t>(at)]);resized();}};
        controllerLane.laneChanged=[this]{updateQuickCC();};updateQuickCC();
        addAndMakeVisible(noteGrid);noteGrid.setState(noteGridFromView(),gridSnapEnabled());roll.setNoteGrid(noteGrid.spec(),noteGrid.snapEnabled());noteGrid.onClick=[this]{chooseNoteGrid();};
        for(auto* b:{&zoomIn,&zoomOut,&copy,&paste,&selectAll,&musical,&controllers,&attach,&details,&fullScreen})addAndMakeVisible(b);
        zoomIn.onClick=[this]{zoom(1.25f);};zoomOut.onClick=[this]{zoom(.8f);};copy.onClick=[this]{roll.copy();};paste.onClick=[this]{roll.paste();};selectAll.onClick=[this]{if(roll.drums||roll.contextualSelection())roll.selectVisible();else{for(const auto& n:roll.notes)roll.selected.insert(n.id.value);roll.repaint();}};
        musical.setComponentID("musical-edit-open");musical.onClick=[this]{roll.cancel();auto* musicalPanel=new MusicalEditPanel(owner.theme,[safe=juce::Component::SafePointer<MidiClipPanel>(this)](bool all,const mrs::NoteEdit& edit){if(!safe||!safe->isShowing())throw std::runtime_error("Piano roll is closed");safe->roll.cancel();safe->roll.sync();const auto p=safe->owner.project();const auto& clip=*safe->current(*p).midi;std::vector<mrs::Id> selected;for(const auto& n:clip.notes)if((!safe->roll.drums||safe->roll.noteVisible(n))&&(all?(n.start<clip.source_offset+clip.length&&n.start+n.length>clip.source_offset):safe->roll.selected.contains(n.id.value)))selected.push_back(n.id);if(selected.empty())throw std::runtime_error("Select visible notes or choose Whole clip");if(safe->roll.drums&&edit.kind==mrs::NoteEditKind::transpose){const auto next=mrs::transform_midi_notes(clip,selected,edit);std::set<std::string> targets;for(const auto& note:selected)targets.insert(note.value);for(const auto& n:next)if(targets.contains(n.id.value)&&!safe->roll.drumAddressVisible(n))throw std::runtime_error("Show the destination drum rows before transposing");}safe->owner.app.edit_midi_notes(safe->id,std::move(selected),edit);safe->owner.refresh();safe->roll.sync();safe->reload();});auto window=std::make_unique<EditorWindow>("Musical note edit",musicalPanel);window->getProperties().set("mrs-midi-clip",true);window->setOwner(owner);owner.windows.push_back(std::move(window));};
        controllers.setComponentID("controller-edit-open");controllers.onClick=[this]{roll.cancel();controllerLane.cancelGesture();controllerLane.setVisible(!controllerLane.isVisible());owner.view.controllersOpen=controllerLane.isVisible();owner.saveSettings();resized();};
        fullScreen.setComponentID("editor-fullscreen");fullScreen.setTitle("Toggle MIDI editor full screen (F11)");fullScreen.onClick=[this]{deferFullScreen();};attach.setComponentID("editor-attach");attach.onClick=[this]{deferAttach();};details.onClick=[this]{roll.cancel();controllerLane.cancelGesture();showDetails=!showDetails;resized();};
        roll.error=[this](auto text){hint.setText(text,juce::dontSendNotification);};roll.changed=[this]{reload();};
        for(auto* b:{&pointer,&split}){addAndMakeVisible(b);b->getProperties().set("mrSmallToolbarIcon",true);}
        pointer.getProperties().set("mrHostIcon","tool_pointer");split.getProperties().set("mrHostIcon","tool_split");
        pointer.setComponentID("piano-pointer");split.setComponentID("piano-split");pointer.setTitle("Pointer (1)");split.setTitle("Split notes (3)");pointer.setTooltip(pointer.getTitle());split.setTooltip("Split notes (3); S splits selected notes at the cursor");
        pointer.onClick=[this]{roll.setSplitTool(false);roll.grabKeyboardFocus();};split.onClick=[this]{roll.setSplitTool(true);roll.grabKeyboardFocus();};
        roll.toolChanged=[this]{pointer.setToggleState(!roll.splitTool,juce::dontSendNotification);split.setToggleState(roll.splitTool,juce::dontSendNotification);};roll.toolChanged();
        addAndMakeVisible(noteColors);noteColors.setComponentID("piano-note-colors");noteColors.setTitle("Note color mode");noteColors.setTooltip("Velocity, clip or drum group color");noteColors.addItem("Velocity colors",1);noteColors.addItem("Clip color",2);noteColors.addItem("Instrument color",3);noteColors.setSelectedId(static_cast<int>(roll.noteColorMode()),juce::dontSendNotification);
        noteColors.onChange=[this]{
            const int selected=noteColors.getSelectedId();if(selected<1||selected>3)return;
            roll.cancel();roll.sync();if(!roll.isEnabled()){syncNoteColors();return;}
            const auto mode=static_cast<mrs::MidiNoteColorMode>(selected);
            if(owner.standaloneLive){
                owner.view.noteClipColors=mode==mrs::MidiNoteColorMode::clip;owner.view.noteInstrumentColors=mode==mrs::MidiNoteColorMode::instrument;owner.saveSettings();
            }else owner.run([this,mode]{owner.app.set_track_midi_note_color_mode(roll.trackId(),mode);});
            roll.sync();syncNoteColors();
        };
        addAndMakeVisible(selector);selector.setTitle("Select MIDI note");selector.onChange=[this]{loadNote();const int index=selector.getSelectedId()-1;if(index>=0&&index<static_cast<int>(notes.size())){roll.selected={notes[static_cast<std::size_t>(index)].id.value};roll.repaint();}};
        const std::array<juce::String,5> names{"Pitch (0..127)","Start (beats)","Length (beats)","Velocity (1..127)","Channel (1..16)"};
        for(std::size_t i=0;i<fields.size();++i){labels[i].setText(names[i],juce::dontSendNotification);labels[i].setFont(owner.theme.font(13));addAndMakeVisible(labels[i]);fields[i].setFont(owner.theme.font(13));fields[i].setTitle(names[i]);fields[i].setComponentID("midi-note-"+juce::String(static_cast<int>(i)));addAndMakeVisible(fields[i]);}
        for(auto* b:{&add,&apply,&remove})addAndMakeVisible(*b);
        add.setComponentID("midi-note-add");apply.setComponentID("midi-note-apply");remove.setComponentID("midi-note-delete");
        add.onClick=[this]{edit(0);};apply.onClick=[this]{edit(1);};remove.onClick=[this]{edit(2);};
        hint.setFont(Theme::channelFont());hint.setJustificationType(juce::Justification::topLeft);addAndMakeVisible(hint);
        for(auto* c:std::array<juce::Component*,14>{&zoomIn,&zoomOut,&copy,&paste,&selectAll,&musical,&controllers,&attach,&details,&fullScreen,&selector,&add,&apply,&remove}){sideBody.addAndMakeVisible(c);c->getProperties().set("channelFont",true);}
        for(auto& l:labels){sideBody.addAndMakeVisible(l);l.setFont(Theme::channelFont());}
        for(auto& f:fields){sideBody.addAndMakeVisible(f);f.setFont(Theme::channelFont());}
        sideBody.addAndMakeVisible(hint);sideBody.addAndMakeVisible(controllerLane.controlsContent());
        details.setButtonText("Notes");details.setTitle("Show note details");
        const std::array<juce::String,5> compactNames{"Pitch","Start beat","Length","Velocity","Channel"};for(std::size_t i=0;i<labels.size();++i)labels[i].setText(compactNames[i],juce::dontSendNotification);
        for(auto* b:{&gridSnap,&playheadMode}){addAndMakeVisible(b);b->setWantsKeyboardFocus(false);}
        gridSnap.setComponentID("midi-grid-snap");gridSnap.setTitle("Snap grid");
        gridSnap.getProperties().set("mrHostIcon","action_snap");gridSnap.getProperties().set("mrSmallToolbarIcon",true);
        gridSnap.onClick=[this]{applyNoteGrid(noteGrid.spec(),!noteGrid.snapEnabled());};
        playheadMode.setComponentID("midi-playhead-mode");playheadMode.setTitle("Playback stop mode");
        playheadMode.onClick=[this]{
            owner.view.midiResumePlayback=!owner.view.midiResumePlayback;
            syncToolbarPreferences();owner.syncMidiEditorTools();owner.saveSettings();
            if(roll.isShowing())roll.grabKeyboardFocus();
        };
        if(!owner.standaloneLive){setupQuantizePanel();setupGroovePanel();}
        syncToolbarPreferences();
        addAndMakeVisible(follow);follow.setComponentID("midi-follow-playhead");follow.setClickingTogglesState(true);
        follow.setToggleState(owner.view.midiFollowPlayhead,juce::dontSendNotification);
        follow.onClick=[this]{
            owner.view.midiFollowPlayhead=follow.getToggleState();roll.refreshPlayhead();
            juce::Component::SafePointer<Desktop> safe(&owner);
            juce::MessageManager::callAsync([safe]{if(safe)safe->saveSettings();});
        };
        if(!owner.standaloneLive)setupEditorTrackControls();
        reload();setSize(1000,800);
        restoreDrumMode();updateVelocityVisibility();
    }
    bool keyPressed(const juce::KeyPress& key) override{if(owner.workspaceShortcut(key))return true;if(key.getKeyCode()==juce::KeyPress::F11Key){deferFullScreen();return true;}for(auto* c=juce::Component::getCurrentlyFocusedComponent();c&&c!=this;c=c->getParentComponent())if(dynamic_cast<juce::TextEditor*>(c)||dynamic_cast<juce::ComboBox*>(c))return false;return roll.keyPressed(key);}
    bool keyStateChanged(bool isKeyDown) override{
        roll.releaseQuantizeKey();
        if(!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey)){owner.spaceKey(false);return false;}
        for(auto* c=juce::Component::getCurrentlyFocusedComponent();c&&c!=this;c=c->getParentComponent())
            if(dynamic_cast<juce::TextEditor*>(c)||dynamic_cast<juce::ComboBox*>(c))return false;
        return roll.keyStateChanged(isKeyDown);
    }
    void activate(mrs::Id next){closeGrooveWindow();velocity.cancel();if(pluginAutomation)pluginAutomation->clear();id=next;hostClip=next;roll.activate(next);controllerLane.activate(next);showDetails=false;controllerLane.setVisible(owner.view.controllersOpen);restoreDrumMode();syncToolbarPreferences();reload();resized();}
    void focusClip(){
        if(roll.drums||!roll.contextualSelection())return;
        int y=viewport.getViewPositionY();
        std::vector<int> pitches;
        for(const auto& n:roll.notes)if(roll.noteDisplayed(n))pitches.push_back(n.pitch);
        if(!pitches.empty()){
            const auto middle=pitches.begin()+static_cast<std::ptrdiff_t>(pitches.size()/2);
            std::nth_element(pitches.begin(),middle,pitches.end());
            y=static_cast<int>(PianoRoll::ruler+(127-*middle)*roll.rowHeight)-viewport.getViewHeight()/2;
        }
        const int x=static_cast<int>(static_cast<double>(roll.clip.start)/mrs::ppq*roll.beatWidth);
        viewport.setViewPosition(std::max(0,x),std::max(0,y));
        if(roll.isShowing())roll.grabKeyboardFocus();
    }
    void visibilityChanged() override{if(!isVisible())closeGrooveWindow();}
    ~MidiClipPanel() override{tessitura.onEvent={};tessitura.slider.setLookAndFeel(nullptr);closeGrooveWindow();for(auto& knob:quantizeKnobs){knob.onEvent={};knob.slider.setLookAndFeel(nullptr);}velocity.cancel();roll.selectionChanged=nullptr;controllerLane.laneChanged=nullptr;sideViewport.setViewedComponent(nullptr,false);viewport.setViewedComponent(nullptr,false);setLookAndFeel(nullptr);}
    void resized() override{
        const int sideWidth=juce::jlimit(156,196,getWidth()/4);
        const int footer=owner.standaloneLive?0:30;
        const int sideHeader=owner.standaloneLive?0:30;
        auto trackHeader=juce::Rectangle<int>{4,2,sideWidth-8,26};
        trackInstrument.setBounds(trackHeader.removeFromLeft(26));
        trackHeader.removeFromLeft(4);
        trackPicker.setBounds(trackHeader);
        sideViewport.setBounds(0,sideHeader,sideWidth,std::max(0,getHeight()-footer-sideHeader));
        auto footerBounds=juce::Rectangle<int>{3,std::max(0,getHeight()-footer),sideWidth-6,footer}.reduced(0,3);
        for(auto* b:{&trackMute,&trackSolo,&trackRecord,&trackArm})b->setBounds(footerBounds.removeFromLeft((sideWidth-6)/4).reduced(1,0));
        const int width=sideWidth-14,w=width-12,half=(w-4)/2;
        int drumTools=drumMode.isVisible()?(roll.drums?84:28):0;
        if(prelisten.isVisible()){
            const bool narrow=w<158;
            prelistenLabel.setBounds(6,6+drumTools,narrow?w:w-110,narrow?18:26);
            if(narrow)drumTools+=19;
            prelistenBase.setBounds(6+(narrow?0:w-110),7+drumTools,narrow?w-30:80,24);
            prelisten.setBounds(6+w-28,5+drumTools,28,28);
            drumTools+=32;
        }
        if(tessitura.isVisible()){tessitura.setBounds(6,6+drumTools,w,88);drumTools+=90;tessituraMode.setBounds(6,6+drumTools,w,24);drumTools+=28;}
        drumMode.setBounds(6,6,w,24);
        drumMap.setVisible(roll.drums);expand.setVisible(roll.drums);collapse.setVisible(roll.drums);
        drumMap.setBounds(6,34,w,24);expand.setBounds(6,62,half,24);collapse.setBounds(10+half,62,half,24);
        zoomIn.setBounds(6,6+drumTools,half,24);zoomOut.setBounds(10+half,6+drumTools,half,24);
        copy.setBounds(6,34+drumTools,half,24);paste.setBounds(10+half,34+drumTools,half,24);
        selectAll.setBounds(6,62+drumTools,w,24);musical.setBounds(6,90+drumTools,w,24);
        controllers.setBounds(6,118+drumTools,half,24);details.setBounds(10+half,118+drumTools,half,24);
        attach.setBounds(6,146+drumTools,half,24);fullScreen.setBounds(10+half,146+drumTools,half,24);
        fullScreen.setButtonText(fullScreenActive?"Restore":"Full screen");
        attach.setButtonText(static_cast<bool>(getProperties()["mrs-attached"])?"Detach":"Attach");
        controllers.setToggleState(controllerLane.isVisible(),juce::dontSendNotification);
        details.setToggleState(showDetails,juce::dontSendNotification);
        selector.setVisible(showDetails);for(auto& l:labels)l.setVisible(showDetails);
        for(auto& f:fields)f.setVisible(showDetails);
        for(auto* b:{&add,&apply,&remove})b->setVisible(showDetails);hint.setVisible(showDetails);
        const int musicalTools=owner.standaloneLive?0:112;
        if(musicalTools)artLane.layoutSide(230+drumTools,w);
        if(musicalTools){showSections.setBounds(6,174+drumTools,half,24);showChords.setBounds(10+half,174+drumTools,half,24);}
        if(!owner.standaloneLive)pianoVelocity.setBounds(6,202+drumTools,w,24);
        int y=178+drumTools+musicalTools;selector.setBounds(6,y,w,24);y+=28;
        for(std::size_t i=0;i<fields.size();++i){labels[i].setBounds(6,y,76,24);fields[i].setBounds(82,y,w-76,24);y+=28;}
        add.setBounds(6,y,w,24);apply.setBounds(6,y+28,half,24);remove.setBounds(10+half,y+28,half,24);
        hint.setBounds(6,y+56,w,58);hint.setTooltip(hint.getText());
        if(!showDetails)y=178+drumTools+musicalTools;else y+=118;
        auto& form=controllerLane.controlsContent();form.setVisible(controllerLane.isVisible()&&(!pluginAutomation||!pluginAutomation->selected()));
        controllerLane.layoutControls(width);form.setTopLeftPosition(0,y);
        sideBody.setSize(width,juce::jmax(sideViewport.getHeight(),y+(form.isVisible()?form.getHeight():0)));
        pointer.setBounds(sideWidth+4,2,32,28);split.setBounds(sideWidth+38,2,32,28);
        const int toolbarLeft=sideWidth+74;
        auto toolbarArea=juce::Rectangle<int>{toolbarLeft,2,std::max(0,getWidth()-toolbarLeft-8),28};
        if(lastTouch){
            auto tail=toolbarArea.removeFromRight(std::min(154,std::max(28,toolbarArea.getWidth()/3)));
            lastTouch->setBounds(tail);
        }
        const int available=toolbarArea.getWidth();
        const auto take=[&](int requested){auto cell=toolbarArea.removeFromLeft(std::min(requested,toolbarArea.getWidth()));toolbarArea.removeFromLeft(std::min(4,toolbarArea.getWidth()));return cell;};
        if(!owner.standaloneLive){quantizeButton.setBounds(take(32));grooveButton.setBounds(take(32));}
        gridSnap.setBounds(take(32));
        noteGrid.setBounds(take(juce::jlimit(72,104,available-300)));
        playheadMode.setBounds(take(juce::jlimit(70,94,available-270)));
        const int followWidth=juce::jlimit(62,118,available-320);
        noteColors.setBounds(take(std::max(0,std::min(156,toolbarArea.getWidth()-followWidth-4))).reduced(0,2));
        follow.setBounds(toolbarArea.removeFromLeft(std::min(followWidth,toolbarArea.getWidth())).reduced(0,2));
        follow.setButtonText(follow.getWidth()<100?"Follow":"Follow playhead");
        layoutQuantizePanel(sideWidth+4,juce::jmax(90,getWidth()-sideWidth-12));
        layoutEditorPanes(sideWidth+4,juce::jmax(90,getWidth()-sideWidth-12));alignControllers();
        if(firstLayout){firstLayout=false;viewport.setViewPosition(static_cast<int>(static_cast<double>(roll.clip.start)/mrs::ppq*roll.beatWidth),PianoRoll::ruler+(127-78)*static_cast<int>(roll.rowHeight));}
    }
    void paint(juce::Graphics& g) override{g.fillAll(juce::Colour(background));}
private:
    friend void controllerScrollSmoke();
    friend void noteEditorLayoutSmoke();
    friend void pianoRoll214Smoke();
    friend void drumGridSmoke();
    friend void articulationSmoke();
    friend void noteGridChecks(MidiClipPanel&,Desktop&);
    friend void noteGridSmoke();
    friend void midiEditorWorkflowSmoke();
    friend void midiGrooveUiSmoke();
    friend class Desktop;
    friend void bassPianoRollToolsSmoke(Desktop&,const mrs::Id&);
    Desktop& owner;mrs::Id id,hostClip;
    std::unique_ptr<EditorWindow> grooveWindow;
    struct TrackPickerButton final:juce::TextButton {
        TrackPickerButton():juce::TextButton("MIDI track"){}
        std::function<void(int)> cycle;
        void mouseWheelMove(const juce::MouseEvent&,const juce::MouseWheelDetails& wheel) override{
            if(!isEnabled()||!cycle||wheel.isInertial||std::abs(wheel.deltaY)<=std::abs(wheel.deltaX))return;
            cycle(wheel.deltaY<0.f?1:-1);
        }
    } trackPicker;
    juce::DrawableButton trackInstrument{"Open instrument editor",juce::DrawableButton::ImageOnButtonBackground};
    juce::TextButton trackMute{"M"},trackSolo{"S"},trackRecord{"Rec"},trackArm{"Arm"};
    struct TrackPickerRow final:juce::PopupMenu::CustomComponent {
        TrackPickerRow(juce::String label,bool active,bool ghost,std::function<void(bool)> change)
            :juce::PopupMenu::CustomComponent(false),name(std::move(label)),choose(name),showGhost(""){
            choose.setTitle("Edit "+name);showGhost.setTitle("Show ghost notes: "+name);
            choose.setToggleState(active,juce::dontSendNotification);
            showGhost.setToggleState(ghost,juce::dontSendNotification);
            showGhost.setClickingTogglesState(true);
            showGhost.setTooltip("Show ghost notes when editing another track");
            choose.onClick=[this]{triggerMenuItem();};
            showGhost.onClick=[this,change=std::move(change)]{change(showGhost.getToggleState());};
            addAndMakeVisible(choose);addAndMakeVisible(showGhost);
        }
        void getIdealSize(int& width,int& height) override{width=296;height=26;}
        void resized() override{auto area=getLocalBounds().reduced(1);showGhost.setBounds(area.removeFromLeft(27));choose.setBounds(area);}
        juce::String name;juce::TextButton choose;juce::ToggleButton showGhost;
    };
    static juce::String clipPickerLabel(const std::string& value){return juce::String::fromUTF8(value.c_str());}
    static bool isEditorMidiTrack(const mrs::Track& t){return t.kind==mrs::TrackKind::instrument||t.kind==mrs::TrackKind::midi;}
    void setupEditorTrackControls(){
        for(auto* b:std::array<juce::TextButton*,5>{&trackPicker,&trackMute,&trackSolo,&trackRecord,&trackArm}){addAndMakeVisible(*b);b->setWantsKeyboardFocus(false);b->getProperties().set("stripFont",true);b->getProperties().set("flatMixerButton",true);}
        trackPicker.setComponentID("midi-track-picker");trackPicker.setTitle("Choose MIDI track");trackPicker.onClick=[this]{openTrackPicker();};
        trackPicker.cycle=[this](int direction){cycleEditorTrack(direction);};
        addAndMakeVisible(trackInstrument);
        trackInstrument.setComponentID("midi-track-instrument-editor");
        trackInstrument.setTitle("Open instrument editor");
        trackInstrument.setWantsKeyboardFocus(false);
        trackInstrument.getProperties().set("flatMixerButton",true);
        int iconSize{};
        if(const auto* iconBytes=MRConceptAssets::getNamedResource("track_piano_compact_svg",iconSize)){
            auto icon=juce::Drawable::createFromImageData(iconBytes,static_cast<std::size_t>(iconSize));
            if(icon)trackInstrument.setImages(icon.get());
        }
        trackInstrument.onClick=[this]{
            const auto snapshot=owner.project();
            const auto source=roll.trackId();
            const auto found=std::ranges::find(snapshot->tracks,source,&mrs::Track::id);
            if(found==snapshot->tracks.end()||!editorInstrumentAvailable(*snapshot,*found))return;
            owner.openInsert(source,found->inserts.front().id);
        };
        trackMute.setTitle("Mute track");trackSolo.setTitle("Solo track");trackArm.setTitle("Arm recording");trackRecord.setTitle("Record transport");
        trackMute.setComponentID("midi-track-mute");trackSolo.setComponentID("midi-track-solo");trackArm.setComponentID("midi-track-arm");trackRecord.setComponentID("midi-track-record");
        for(auto* b:{&trackMute,&trackArm,&trackRecord})b->setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd94747));
        trackSolo.setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd5b63e));trackSolo.setColour(juce::TextButton::textColourOnId,juce::Colour(0xff212830));
        trackMute.onClick=[this]{toggleTrackMix(true);};trackSolo.onClick=[this]{toggleTrackMix(false);};
        trackArm.onClick=[this]{const auto track=roll.trackId();owner.run([&]{owner.app.set_track_armed(track,!owner.app.track_armed(track));});syncEditorTrackControls();};
        trackRecord.onClick=[this]{if(owner.record.isEnabled()&&owner.record.onClick)owner.record.onClick();syncEditorTrackControls();};
    }
    void toggleTrackMix(bool mute){
        const auto project=owner.project();const auto track=roll.trackId();
        const auto t=std::ranges::find(project->tracks,track,&mrs::Track::id);if(t==project->tracks.end())return;
        auto mix=t->mix;if(mute)mix.mute=!mix.mute;else mix.solo=!mix.solo;
        owner.run([&]{owner.app.set_track_mix(track,mix);});syncEditorTrackControls();
    }
    static bool editorInstrumentAvailable(const mrs::Project& snapshot,const mrs::Track& source){
        // The channel's instrument is the first VST3 slot, not a later insert effect.
        return source.kind==mrs::TrackKind::instrument&&!snapshot.freeze_for(source.id)&&
               !source.inserts.empty()&&source.inserts.front().kind==mrs::InsertKind::vst3;
    }
    void syncEditorTrackControls(){
        if(owner.standaloneLive)return;
        const auto project=owner.project();const auto track=roll.trackId();
        const auto t=std::ranges::find(project->tracks,track,&mrs::Track::id);
        const auto clip=std::ranges::find(project->clips,id,&mrs::Clip::id);
        const bool valid=t!=project->tracks.end();
        const bool instrumentAvailable=valid&&editorInstrumentAvailable(*project,*t);
        trackInstrument.setEnabled(instrumentAvailable);
        trackInstrument.setTooltip(instrumentAvailable?"Open or raise this track's instrument":"No instrument editor available on this track");
        for(auto* b:{&trackMute,&trackSolo,&trackArm,&trackRecord})b->setEnabled(valid);
        if(!valid)return;
        trackPicker.setButtonText(clipPickerLabel(t->name)+" ▾");
        trackPicker.setTooltip(clipPickerLabel(t->name)+(clip==project->clips.end()?juce::String(" / No clip at the playhead"):" / "+clipPickerLabel(clip->name))+" • Scroll to switch MIDI tracks");
        trackMute.setToggleState(t->mix.mute,juce::dontSendNotification);trackSolo.setToggleState(t->mix.solo,juce::dontSendNotification);
        trackArm.setToggleState(owner.app.track_armed(track),juce::dontSendNotification);trackArm.setEnabled(t->kind==mrs::TrackKind::instrument&&!project->freeze_for(track));
        trackRecord.setToggleState(owner.app.recording(),juce::dontSendNotification);trackRecord.setEnabled(owner.record.isEnabled());
    }
    void switchEditorTrack(const mrs::Id& requested,mrs::Tick atTick){
        const auto project=owner.project();
        const auto t=std::ranges::find(project->tracks,requested,&mrs::Track::id);
        if(t==project->tracks.end()||!isEditorMidiTrack(*t)||owner.app.recording())return;
        const mrs::Clip* hit=nullptr;
        for(const auto& c:project->clips)if(c.track==requested&&c.midi&&c.midi->start<=atTick&&atTick<c.midi->start+c.midi->length&&
            (!hit||c.midi->start>=hit->midi->start))hit=&c;
        const auto position=viewport.getViewPosition();
        const auto rail=roll.railWidth();
        juce::Component::SafePointer<MidiClipPanel> safe(this);
        if(hit){
            const auto next=hit->id;
            if(id!=next)owner.activateClip(next);
            if(!safe)return;
            if(id!=next)activate(next);
        }else{
            closeGrooveWindow();velocity.cancel();controllerLane.cancelGesture();
            id={};roll.activateGap(requested);controllerLane.activate({});
            controllerLane.setVisible(false);
            showDetails=false;
            owner.selectedTrack=requested;owner.selectedClip.reset();owner.selectedClips.clear();owner.selectedTracks={requested.value};
            restoreDrumMode();reload();resized();owner.refresh();
            if(!safe)return;
        }
        // Viewport X is shared timeline distance, independent of the pitch/drum rail.
        viewport.setViewPosition(position.x,rail==roll.railWidth()?position.y:viewport.getViewPositionY());
        if(roll.isShowing())roll.grabKeyboardFocus();
    }
    void cycleEditorTrack(int direction){
        if(owner.standaloneLive||owner.app.recording()||!direction)return;
        const auto project=owner.project();
        std::vector<mrs::Id> available;
        for(const auto& track:project->tracks)if(isEditorMidiTrack(track))available.push_back(track.id);
        if(available.empty())return;
        const auto current=std::ranges::find(available,roll.trackId());
        const auto index=current==available.end()?(direction>0?0:available.size()-1):
            (static_cast<std::size_t>(current-available.begin())+
             (direction>0?std::size_t{1}:available.size()-1))%available.size();
        if(available[index]!=roll.trackId())switchEditorTrack(available[index],roll.playheadTick());
    }
    void openTrackPicker(){
        const auto p=owner.project();
        const auto store=owner.app.services().projects;
        juce::Component::SafePointer<MidiClipPanel> safe(this);
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        std::vector<mrs::Id> available;
        for(const auto& track:p->tracks){
            if(!isEditorMidiTrack(track))continue;
            available.push_back(track.id);
            const auto source=track.id;
            auto row=std::make_unique<TrackPickerRow>(clipPickerLabel(track.name),source==roll.trackId(),roll.ghostTrackEnabled(source),[safe,store,source](bool show){
                if(safe&&safe->owner.app.services().projects==store)safe->roll.setGhostTrack(source,show);
            });
            menu.addCustomItem(static_cast<int>(available.size()),std::move(row),nullptr,clipPickerLabel(track.name));
        }
        if(available.empty())return;
        menu.showMenuAsync(studioPopupOptions(&trackPicker),[safe,store,available=std::move(available)](int result){
            if(safe&&result>0&&static_cast<std::size_t>(result)<=available.size()&&safe->owner.app.services().projects==store)
                safe->switchEditorTrack(available[static_cast<std::size_t>(result-1)],safe->roll.playheadTick());
        });
    }
    juce::TextButton drumMode{"Piano Roll / Drums"},drumMap{"Display map..."},expand{"Expand all"},collapse{"Collapse all"};
    int pianoY{},drumsY{};
    static int followedScrollX(int x,int left,int span,int maximum){
        return span>0 && (x<left || x>=left+span) ? std::clamp(x-span/8,0,maximum) : left;
    }
    void followPlayback(float timelineX){
        if(!follow.getToggleState() || !isShowing() || !roll.isEnabled() || velocity.grabbed||velocity.selecting)return;
        mrs::audio::RealtimeState state;
        if(!owner.app.engine()->try_state(state) || state.playback!=mrs::PlaybackState::playing)return;
        const auto visible=viewport.getViewArea();
        const int x=static_cast<int>(std::clamp(timelineX,0.f,static_cast<float>(roll.getWidth())));
        const auto next=followedScrollX(x,visible.getX(),visible.getWidth()-roll.railWidth(),std::max(0,roll.getWidth()-visible.getWidth()));
        if(next!=visible.getX())viewport.setViewPosition(next,visible.getY());
    }
    void syncNoteColors(){
        if(!owner.standaloneLive){
            const auto p=owner.project();
            const auto* track=currentTrack(*p);
            if(track&&track->midi_note_color_mode!=roll.noteColorMode()){roll.cancel();roll.sync();}
        }
        noteColors.setSelectedId(static_cast<int>(roll.noteColorMode()),juce::dontSendNotification);
    }
    void restoreDrumMode(){
        syncNoteColors();syncArrangerTools();
        if(!drumMode.isVisible())return;
        const auto p=owner.project();
        const auto track=std::ranges::find(p->tracks,roll.trackId(),&mrs::Track::id);
        if(track!=p->tracks.end()&&track->midi_drum_mode!=roll.drums)setDrumMode(track->midi_drum_mode,false);
    }
    void setDrumMode(bool active,bool persist=true){
        if(roll.drums==active)return;
        closeGrooveWindow();
        (roll.drums?drumsY:pianoY)=viewport.getViewPositionY();
        const auto x=viewport.getViewPositionX();
        roll.cancel();roll.sync();if(!roll.isEnabled())return;
        controllerLane.cancelGesture();velocity.cancel();
        if(persist)owner.app.set_track_midi_drum_mode(roll.trackId(),active);
        roll.setDrums(active);setName(active?"Drum Grid":"Piano roll");
        drumMode.setToggleState(active,juce::dontSendNotification);drumMode.setButtonText(active?"Drum Grid / Piano":"Piano Roll / Drums");
        updateVelocityVisibility();reload();resized();viewport.setViewPosition(x,active?drumsY:pianoY);
        if(persist&&roll.isShowing())roll.grabKeyboardFocus();
    }
    const mrs::Track* currentTrack(const mrs::Project& project) const{
        const auto at=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t){return t.id==roll.trackId();});
        return at==project.tracks.end()?nullptr:&*at;
    }
    template<class Edit> void updateFold(Edit edit){try{
        roll.cancel();roll.sync();if(!roll.isEnabled())return;const auto p=owner.project();const auto* track=currentTrack(*p);if(!track||!track->drum_map)return;
        auto binding=*track->drum_map;edit(binding);
        owner.app.set_track_drum_map(track->id,std::move(binding));owner.refresh();roll.sync();reload();
    }catch(const std::exception& e){hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}}
    void foldAll(bool folded){updateFold([folded](auto& b){b.collapsed.clear();if(folded)for(const auto& c:b.snapshot.categories){b.collapsed.push_back(c.id);for(const auto& i:c.instruments)b.collapsed.push_back(i.id);}});}
    bool gridSnapEnabled() const{return owner.standaloneLive?owner.view.midiGridSnap:owner.app.midi_quantize_preferences().snap;}
    NoteGridSpec noteGridFromView() const{
        if(owner.standaloneLive)return canonicalNoteGrid({owner.view.midiGridDivisor,owner.view.midiGridSwing,static_cast<NoteGridSpec::Shape>(owner.view.midiGridShape)});
        const auto p=owner.app.midi_quantize_preferences();
        return canonicalNoteGrid({p.divisor,p.swing,static_cast<NoteGridSpec::Shape>(p.shape)});
    }
    juce::File grooveLibraryPath()const{
        return juce::File(juce::String((owner.prefsFile.parent_path()/"midi-grooves.txt").wstring().c_str()));
    }
    juce::String& rememberedGroove(bool forDrums){return forDrums?owner.view.lastDrumGroove:owner.view.lastMidiGroove;}
    int& rememberedGrooveFlags(bool forDrums){return forDrums?owner.view.drumGrooveParameters:owner.view.midiGrooveParameters;}
    void rememberGrooveFor(bool forDrums,const std::string& named,int parameters){
        const auto text=juce::String::fromUTF8(named.c_str());
        if(text==rememberedGroove(forDrums)&&parameters==rememberedGrooveFlags(forDrums))return;
        rememberedGroove(forDrums)=text;rememberedGrooveFlags(forDrums)=parameters;
        owner.saveSettings();
    }
    void rememberGroove(const std::string& named,int parameters){rememberGrooveFor(roll.drums,named,parameters);}
    void reconcileGrooveChoices(const midi_groove::Library& data,const std::string& prior={},const std::string& renamed={}){
        for(const bool forDrums:{false,true}){
            const auto kind=forDrums?midi_groove::Kind::drumGrid:midi_groove::Kind::pianoRoll;
            auto named=rememberedGroove(forDrums).toStdString();
            if(named.empty())continue;
            if(!prior.empty()&&named==prior)named=renamed;
            const auto found=std::ranges::find(data.grooves,named,&midi_groove::Groove::name);
            if(found==data.grooves.end()||!midi_groove::visibleIn(*found,kind))named.clear();
            rememberGrooveFor(forDrums,named,rememberedGrooveFlags(forDrums));
        }
    }
    void applyLastGroove(){
        const auto named=rememberedGroove(roll.drums).toStdString();
        const auto parameters=rememberedGrooveFlags(roll.drums);
        if(!parameters||named.empty()||!roll.hasGrooveSelection())return;
        try{
            const auto library=readMidiGrooves(grooveLibraryPath());
            const auto chosen=std::ranges::find(library,named,&midi_groove::Groove::name);
            const auto kind=roll.drums?midi_groove::Kind::drumGrid:midi_groove::Kind::pianoRoll;
            if(chosen==library.end()||!midi_groove::visibleIn(*chosen,kind)){rememberGroove({},parameters);return;}
            roll.applyGroove(*chosen,(parameters&1)!=0,(parameters&2)!=0,(parameters&4)!=0);
        }catch(const std::exception& e){
            owner.message="MIDI Groove: "+juce::String::fromUTF8(e.what());owner.repaint();
        }
    }
    void rememberGrooveSize(){
        if(!grooveWindow||!grooveWindow->getContentComponent())return;
        const auto size=grooveWindow->getContentComponent()->getLocalBounds();
        const auto w=juce::jlimit(540,1800,size.getWidth()),h=juce::jlimit(360,1200,size.getHeight());
        if(w==owner.view.midiGrooveWidth&&h==owner.view.midiGrooveHeight)return;
        owner.view.midiGrooveWidth=w;owner.view.midiGrooveHeight=h;
        // A preference failure must not prevent closing an editor window.
        try{owner.saveSettings();}catch(...){}
    }
    void closeGrooveWindow(){
        if(!grooveWindow)return;
        rememberGrooveSize();
        grooveWindow->onClose={};grooveWindow->setLookAndFeel(nullptr);
        grooveWindow.reset();
    }
    void setupGroovePanel(){
        addAndMakeVisible(grooveButton);
        grooveButton.setComponentID("midi-groove");
        grooveButton.setTitle("MIDI Groove");
        grooveButton.setTooltip("Open MIDI Groove settings (keyboard G applies the last selected groove)");
        grooveButton.setWantsKeyboardFocus(false);
        grooveButton.onClick=[this]{openGroovePanel();};
        roll.applyRememberedGroove=[this]{applyLastGroove();};
    }
    void openGroovePanel(){
        try{
            closeGrooveWindow();
            const auto libraryPath=grooveLibraryPath();
            auto library=readMidiGrooveLibrary(libraryPath);
            // Multiple editor windows may be open. Never silently overwrite
            // another browser's newer library (including a newly added folder).
            auto expected=std::make_shared<std::string>(midi_groove::encodeLibrary(library));
            const auto ensureFresh=[libraryPath,expected]{
                if(midi_groove::encodeLibrary(readMidiGrooveLibrary(libraryPath))!=*expected)
                    throw std::runtime_error("MIDI Groove library changed. Reopen this window.");
            };
            const auto store=owner.app.services().projects;
            const auto clipId=id;
            const auto revision=store->state().revision;
            const bool forDrums=roll.drums;
            juce::Component::SafePointer<MidiClipPanel> safe(this);
            const auto sessionValid=[safe,store,clipId,revision,forDrums]{
                return safe&&safe->id==clipId&&safe->roll.drums==forDrums&&safe->owner.app.services().projects==store&&store->state().revision==revision;
            };
            const auto selected=roll.hasGrooveSelection();
            auto content=std::make_unique<MidiGroovePanel>(owner.theme,std::move(library),selected,
                [safe,sessionValid](auto name,auto grid,auto count)->std::optional<midi_groove::Groove>{
                    if(!sessionValid())throw std::runtime_error("The project changed. Reopen MIDI Groove.");
                    return safe->roll.captureGroove(std::move(name),grid,count);
                },
                [safe,sessionValid,ensureFresh](const auto& groove,bool timing,bool velocity,bool duration){
                    if(!sessionValid())throw std::runtime_error("The project changed. Reopen MIDI Groove.");
                    ensureFresh();
                    return safe->roll.applyGroove(groove,timing,velocity,duration);
                },
                [libraryPath,safe,expected,ensureFresh](const auto& groove,const std::string& replacedName){
                    ensureFresh();
                    saveMidiGroove(libraryPath,groove,replacedName);
                    const auto next=readMidiGrooveLibrary(libraryPath);
                    *expected=midi_groove::encodeLibrary(next);
                    if(safe)safe->reconcileGrooveChoices(next,replacedName,groove.name);
                },forDrums);
            content->libraryChanged=[libraryPath,safe,expected,ensureFresh](const midi_groove::Library& next){
                ensureFresh();
                const auto encoded=midi_groove::encodeLibrary(next);
                writeMidiGrooveLibrary(libraryPath,next);
                *expected=encoded;
                if(safe)safe->reconcileGrooveChoices(next);
            };
            content->restoreApplyChoice(rememberedGroove(forDrums).toStdString(),rememberedGrooveFlags(forDrums));
            content->applyChoiceChanged=[safe,forDrums](const std::string& named,int parameters){
                if(safe)safe->rememberGrooveFor(forDrums,named,parameters);
            };
            content->setRemoveTemplate([libraryPath,safe,expected,ensureFresh](const std::string& named){
                ensureFresh();deleteMidiGroove(libraryPath,named);
                const auto next=readMidiGrooveLibrary(libraryPath);
                *expected=midi_groove::encodeLibrary(next);
                if(safe)safe->reconcileGrooveChoices(next);
            });
            content->setSize(owner.view.midiGrooveWidth,owner.view.midiGrooveHeight);
            auto* groovePanel=content.get();
            grooveWindow=std::make_unique<EditorWindow>(forDrums?"MIDI Groove / Drum Grid":"MIDI Groove / Piano Roll",content.release(),false);
            auto& box=*grooveWindow;
            box.setComponentID("midi-groove-window");
            box.setLookAndFeel(&owner.theme);
            box.setResizable(true,false);
            const int windowBorderWidth=box.getWidth()-groovePanel->getWidth(),borderHeight=box.getHeight()-groovePanel->getHeight();
            box.setResizeLimits(540+windowBorderWidth,360+borderHeight,1800+windowBorderWidth,1200+borderHeight);
            // Open near the toolbar button, but keep the native window inside
            // the monitor work area. Borders and corner resize in both axes.
            auto bounds=box.getBounds().withPosition(grooveButton.getScreenBounds().getBottomLeft());
            if(const auto* display=juce::Desktop::getInstance().getDisplays().getDisplayForRect(grooveButton.getScreenBounds())){
                const auto area=display->userBounds.toNearestInt().reduced(8);
                bounds.setSize(juce::jmin(bounds.getWidth(),area.getWidth()),juce::jmin(bounds.getHeight(),area.getHeight()));
                bounds=bounds.constrainedWithin(area);
            }
            box.setBounds(bounds);
            box.onClose=[safe]{if(safe)safe->rememberGrooveSize();};
            box.setVisible(true);box.setOwner(*this);applyGraphiteWindowCaption(box);
            groovePanel->completed=[safe]{
                if(safe&&safe->grooveWindow)safe->grooveWindow->closeButtonPressed();
                juce::MessageManager::callAsync([safe]{if(safe&&safe->roll.isShowing())safe->roll.grabKeyboardFocus();});
            };
        }catch(const std::exception& e){
            owner.message="MIDI Groove: "+juce::String::fromUTF8(e.what());owner.repaint();
        }
    }
    void setupQuantizePanel(){
        addAndMakeVisible(quantizeButton);quantizeButton.setComponentID("midi-quantize-toggle");
        quantizeButton.setTitle("Quantize settings");quantizeButton.setTooltip("Show quantize settings (keyboard Q applies to selected notes)");
        quantizeButton.setWantsKeyboardFocus(false);
        quantizeButton.onClick=[this]{owner.view.midiQuantizeOpen=!owner.view.midiQuantizeOpen;owner.saveSettings();syncToolbarPreferences();owner.syncMidiEditorTools();if(roll.isShowing())roll.grabKeyboardFocus();};
        addChildComponent(quantizePanel);
        quantizePanel.addAndMakeVisible(quantizeDivision);
        quantizeDivision.setComponentID("midi-quantize-division");
        quantizeDivision.onChange=[this]{
            const auto index=quantizeDivision.selected();
            if(index<0||index>=quantizeDivision.getNumItems())return;
            auto spec=noteGridFromView();spec.divisor=1<<index;
            applyNoteGrid(spec,gridSnapEnabled());
        };
        quantizePanel.addAndMakeVisible(quantizeShape);
        quantizeShape.setComponentID("midi-quantize-shape");
        quantizeShape.onChange=[this]{
            const auto index=quantizeShape.selected();
            if(index<0||index>=quantizeShape.getNumItems())return;
            auto spec=noteGridFromView();
            if(index==0&&spec.shape==NoteGridSpec::Shape::swing)return;
            spec.shape=static_cast<NoteGridSpec::Shape>(index);spec.swing=0;
            applyNoteGrid(spec,gridSnapEnabled());
        };
        for(std::size_t i=0;i<quantizeKnobs.size();++i){
            auto& knob=quantizeKnobs[i];
            quantizePanel.addAndMakeVisible(knob);
            knob.setComponentID(knob.spec().id);
            knob.slider.setFocusOutlineVisible(false);
            knob.slider.setLookAndFeel(&quantizeDialLook);
            knob.slider.setColour(juce::Slider::rotarySliderFillColourId,juce::Colour(0xff32aaff));
            knob.slider.setColour(juce::Slider::rotarySliderOutlineColourId,kit::colour(*this,ColourRole::border));
            knob.onEvent=[this,i](const kit::ControlEvent& e){
                auto& dial=quantizeKnobs[i].slider;
                if(e.phase!=kit::Phase::preview)
                    dial.getProperties().set("mrPitchDialGesture",e.phase==kit::Phase::begin);
                dial.repaint();
                if(i==4||(e.phase!=kit::Phase::preview&&e.phase!=kit::Phase::cancel))return;
                auto p=owner.app.midi_quantize_preferences();const auto value=static_cast<int>(e.value);
                if(i==0){p.swing=value;p.shape=value?4:0;}else if(i==1)p.start=value;else if(i==2)p.end=value;else p.range=value;
                owner.app.set_midi_quantize_preferences(p);syncToolbarPreferences();owner.syncMidiEditorTools();
            };
        }
        quantizeKnobs[4].setEnabled(false);
        quantizeKnobs[4].slider.setTooltip("Velocity is available with Groove Quantize");
    }
    void syncQuantizePanel(){
        if(owner.standaloneLive)return;
        const auto p=owner.app.midi_quantize_preferences();
        const bool visible=owner.view.midiQuantizeOpen,changed=quantizePanel.isVisible()!=visible;
        quantizePanel.setVisible(visible);quantizeButton.setToggleState(visible,juce::dontSendNotification);
        for(int i=0;i<quantizeDivision.getNumItems();++i)
            if(p.divisor==(1<<i)){quantizeDivision.select(i,juce::dontSendNotification);break;}
        quantizeShape.select(p.shape==4?0:p.shape,juce::dontSendNotification);
        const std::array<int,5> values{p.swing,p.start,p.end,p.range,0};
        for(std::size_t i=0;i<values.size();++i)quantizeKnobs[i].setValue(values[i]);
        quantizeKnobs[0].setEnabled(p.shape==0||p.shape==4);
        if(changed&&getWidth()>0)resized();
    }
    void layoutQuantizePanel(int x,int width){
        if(owner.standaloneLive||!quantizePanel.isVisible())return;
        constexpr int maxWidth=448;
        quantizePanel.setBounds(x,rollTop,std::min(width,maxWidth),quantizePanelHeight);
        auto area=quantizePanel.getLocalBounds().reduced(4);
        auto selectors=area.removeFromLeft(std::min(104,area.getWidth()/3));
        selectors.removeFromTop(8);
        quantizeDivision.setBounds(selectors.removeFromTop(26));
        selectors.removeFromTop(6);
        quantizeShape.setBounds(selectors.removeFromTop(26));
        area.removeFromLeft(4);
        for(std::size_t i=0;i<quantizeKnobs.size();++i)
            quantizeKnobs[i].setBounds(area.removeFromLeft(area.getWidth()/static_cast<int>(quantizeKnobs.size()-i)));
    }
    void chooseNoteGrid(){
        roll.cancel();controllerLane.cancelGesture();
        juce::Component::SafePointer<MidiClipPanel> safe(this);
        showNoteGridMenu(noteGrid,noteGrid.spec(),noteGrid.snapEnabled(),[safe](const NoteGridSpec& spec,bool snap){
            if(safe)safe->applyNoteGrid(spec,snap);
        },!owner.standaloneLive);
    }
    // One project grid for both Piano Roll and Drum Grid; Live retains its prior preference path.
    void syncToolbarPreferences(){
        follow.setToggleState(owner.view.midiFollowPlayhead,juce::dontSendNotification);
        updateMusicalLanes();
        const bool velocityChanged=velocity.isVisible()!=(!owner.standaloneLive&&owner.view.midiVelocityOpen);
        if(velocityChanged)velocity.cancel();
        updateVelocityVisibility();
        if(velocityChanged)resized();
        syncNoteColors();syncArrangerTools();roll.repaint();
        const auto spec=noteGridFromView();const bool enabled=gridSnapEnabled();
        if(roll.gridSpec!=spec||roll.snapGrid!=enabled){
            controllerLane.cancelGesture();velocity.cancel();roll.setNoteGrid(spec,enabled);alignControllers();velocity.repaint();
        }
        noteGrid.setState(spec,enabled);
        gridSnap.setToggleState(enabled,juce::dontSendNotification);
        gridSnap.setTooltip(enabled?"Snap enabled":"Snap disabled");
        const bool resume=owner.view.midiResumePlayback;
        playheadMode.setToggleState(resume,juce::dontSendNotification);
        playheadMode.setButtonText(resume?"Resume":"Return");
        playheadMode.setTooltip(resume?"Resume from the last stop position (click to return to start)":"Return to the last playback start (click to resume)");
        syncQuantizePanel();
    }
    void applyNoteGrid(const NoteGridSpec& spec,bool snap){
        const auto canonical=canonicalNoteGrid(spec);
        if(owner.standaloneLive){
            owner.view.midiGridDivisor=canonical.divisor;owner.view.midiGridShape=static_cast<int>(canonical.shape);
            owner.view.midiGridSwing=canonical.swing;owner.view.midiGridSnap=snap;owner.saveSettings();
        }else{
            auto p=owner.app.midi_quantize_preferences();p.divisor=canonical.divisor;p.shape=static_cast<int>(canonical.shape);p.swing=canonical.swing;p.snap=snap;
            owner.app.set_midi_quantize_preferences(p);
        }
        syncToolbarPreferences();owner.syncMidiEditorTools();
        if(roll.isShowing())roll.grabKeyboardFocus();
    }
#if defined(MRS_DRUM_MAP_UI)
    void chooseMap(){try{
        roll.cancel();roll.sync();if(!roll.isEnabled())return;const auto p=owner.project();const auto* track=currentTrack(*p);
        if(!track||track->kind!=mrs::TrackKind::instrument)throw std::runtime_error("Drum maps require an instrument track");
        const auto root=owner.prefsFile.parent_path()/"DrumMaps";const auto catalog=mrs::persistence::list_drum_maps(root);
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        menu.addItem(9999,"Open Drum Maps…");
        menu.addItem(1,"No display map",track->drum_map.has_value());
        if(track->drum_map)menu.addItem(2,"Project snapshot: "+juce::String::fromUTF8(track->drum_map->snapshot.name.c_str()),false,true);
        std::vector<mrs::Id> catalogIds;
        for(const auto& entry:catalog.entries){catalogIds.push_back(entry.id);menu.addItem(2+static_cast<int>(catalogIds.size()),juce::String::fromUTF8(entry.name.c_str()));}
        if(catalogIds.empty())menu.addItem(3,"No saved maps. Use Options > Drum Maps.",false);
        auto safe=juce::Component::SafePointer<MidiClipPanel>(this);const auto store=owner.app.services().projects;
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&drumMap),[safe,store,trackId=track->id,root,catalogIds=std::move(catalogIds)](int choice){
            if(!safe||!choice||!safe->roll.drums||safe->roll.trackId()!=trackId||safe->owner.app.services().projects!=store)return;
            try{
                if (choice == 9999) { safe->owner.openDrumMaps(trackId); return; }
                std::optional<mrs::DrumMapBinding> binding;
                if(choice>=3&&static_cast<std::size_t>(choice-3)<catalogIds.size()){
                    auto profile=mrs::persistence::load_drum_map(root,catalogIds[static_cast<std::size_t>(choice-3)]);
                    if(!profile)throw std::runtime_error("The map no longer exists");
                    const auto pNow=safe->owner.project();const auto* t=safe->currentTrack(*pNow);
                    if(t&&t->drum_map&&t->drum_map->snapshot==*profile)return;
                    binding=mrs::DrumMapBinding{std::move(*profile),{}};
                }else if(choice!=1)return;
                safe->owner.app.set_track_drum_map(trackId,std::move(binding));safe->owner.refresh();safe->roll.sync();safe->reload();
            }catch(const std::exception& e){juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Drum Grid",juce::String::fromUTF8(e.what()),"OK",safe.getComponent());}
        });
    }catch(const std::exception& e){juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Drum Grid",juce::String::fromUTF8(e.what()),"OK",this);}}
#endif
    struct VelocityPane final:juce::Component {
        MidiClipPanel& panel;
        void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{
            if(e.mods.isShiftDown()||std::abs(w.deltaX)>std::abs(w.deltaY)){
                cancel();panel.roll.mouseWheelMove(e.getEventRelativeTo(&panel.roll),w);return;
            }
            juce::Component::mouseWheelMove(e,w);
        }
        std::optional<mrs::MidiNote> grabbed;
        std::shared_ptr<mrs::IProjectStore> store;
        mrs::Id clipId;
        int preview{}, delta{};
        double lastAudition{};
        std::unordered_map<std::string,int> originalVelocity;
        std::vector<mrs::Clip> expectedClips;
        bool selecting{};
        juce::Point<float> marqueeOrigin;
        juce::Rectangle<float> marquee;
        std::set<std::string> selectionBefore,selectionBase;
        explicit VelocityPane(MidiClipPanel& p):panel(p){setTitle("Velocity");setComponentID("midi-velocity");}
        float xForNote(const mrs::MidiNote& n) const {return xForNote(n,panel.roll.clip);}
        float xForNote(const mrs::MidiNote& n,const mrs::MidiClip& midi) const {
            const auto& pianoRoll=panel.roll;
            const auto rect=pianoRoll.eventRect(n,midi);
            const float onset=pianoRoll.railWidth()+static_cast<float>(static_cast<double>(midi.start+n.start-midi.source_offset)/mrs::ppq)*pianoRoll.beatWidth;
            const float x=pianoRoll.drums?onset:std::max(rect.getX(),pianoRoll.railWidth()+static_cast<float>(static_cast<double>(midi.start)/mrs::ppq)*pianoRoll.beatWidth);
            return x-panel.viewport.getViewPositionX();
        }
        float yForValue(int value)const{return static_cast<float>(getHeight()-4)-value/127.f*std::max(1,getHeight()-9);}
        bool visibleHandle(float x)const{return x>=panel.roll.railWidth()&&x<panel.viewport.getViewWidth();}
        template<class Visit> void visitNotes(Visit&& visit)const{
            for(const auto& source:panel.roll.contextClips){
                const bool active=source.id==panel.id;
                if(!active&&!panel.roll.contextualSelection())continue;
                const auto& items=active?panel.roll.notes:source.midi->notes;
                for(const auto& n:items)if(panel.roll.noteDisplayedIn(n,*source.midi))visit(source,n);
            }
        }
        void rollGrid(juce::Graphics& g){
            juce::Graphics::ScopedSaveState saved(g);
            g.reduceClipRegion(panel.roll.railWidth(),0,std::max(0,panel.viewport.getViewWidth()-panel.roll.railWidth()),getHeight());
            panel.roll.visitLaneGrid(panel.viewport.getViewPositionX(),panel.viewport.getViewWidth(),[&](int pixel,bool meter,bool bar){
                g.setColour(juce::Colour(meter?(bar?outline:separatorColour):0xff30363c).withMultipliedAlpha(meter||panel.roll.snapGrid?1.f:.55f));
                g.drawVerticalLine(pixel,1.f,static_cast<float>(getHeight()));
            });
        }
        void paint(juce::Graphics& g) override{
            g.fillAll(juce::Colour(surface));g.setColour(juce::Colour(outline));g.drawHorizontalLine(0,0.f,static_cast<float>(getWidth()));
            g.setFont(panel.owner.theme.font(12));g.setColour(juce::Colours::lightgrey);g.drawText(panel.roll.drums?"Velocity":"Vel.",panel.roll.drums?10:4,0,panel.roll.railWidth()-(panel.roll.drums?20:8),getHeight(),juce::Justification::centredLeft);
            if(!panel.roll.isEnabled())return;
            rollGrid(g);
            visitNotes([&](const auto& source,const auto& n){
                const auto x=xForNote(n,*source.midi);if(!visibleHandle(x))return;
                const auto found=originalVelocity.find(n.id.value);
                const auto value=found!=originalVelocity.end()?std::clamp(found->second+delta,1,127):n.velocity;
                const auto y=yForValue(value);
                const bool chosen=panel.roll.selected.contains(n.id.value);
                g.setColour(panel.roll.displayedNoteColour(n,source,source.id==panel.id||chosen,value));
                g.drawLine(x,y,x,static_cast<float>(getHeight()-3),3.f);g.fillEllipse(x-2.5f,y-2.5f,5.f,5.f);
                if(chosen){g.setColour(juce::Colour(accent));g.drawEllipse(x-3.5f,y-3.5f,7.f,7.f,1.f);}
            });
            if(selecting){juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(panel.roll.railWidth(),0,std::max(0,panel.viewport.getViewWidth()-panel.roll.railWidth()),getHeight());g.setColour(juce::Colours::skyblue.withAlpha(.15f));g.fillRect(marquee);g.setColour(juce::Colours::skyblue);g.drawRect(marquee,1);}
        }
        void cancel(){
            if(selecting){panel.roll.selected=selectionBefore;panel.roll.repaint();}
            selecting=false;grabbed.reset();store.reset();originalVelocity.clear();expectedClips.clear();selectionBefore.clear();selectionBase.clear();delta=0;repaint();
        }
        void begin(juce::Point<float> point,bool sameLevel=false,bool additive=false){
            cancel();panel.roll.cancel();panel.roll.sync();
            if(!visibleHandle(point.x)||!panel.roll.isEnabled())return;
            float best=8.f;
            bool bestActive=false;
            visitNotes([&](const auto& source,const auto& n){
                const auto x=xForNote(n,*source.midi);if(!visibleHandle(x))return;
                const float distance=point.getDistanceFrom({x,yForValue(n.velocity)});
                const bool chosen=panel.roll.selected.contains(n.id.value),active=source.id==panel.id;
                const bool previousChosen=grabbed&&panel.roll.selected.contains(grabbed->id.value);
                const bool preferred=panel.roll.contextualSelection()&&grabbed&&distance==best&&((chosen&&!previousChosen)||(chosen==previousChosen&&active&&!bestActive));
                if(distance<best||preferred){best=distance;grabbed=n;bestActive=active;}
            });
            if(grabbed){
                preview=grabbed->velocity;lastAudition=-1000.;
                store=panel.owner.app.services().projects;clipId=panel.id;
                const bool selectedGroup=panel.roll.selected.contains(grabbed->id.value);
                visitNotes([&](const auto&,const auto& n){
                    if(n.id==grabbed->id||(sameLevel?n.velocity==grabbed->velocity:selectedGroup&&panel.roll.selected.contains(n.id.value)))originalVelocity.emplace(n.id.value,n.velocity);
                });
                if(panel.roll.contextualSelection()){
                    for(const auto& source:panel.roll.contextClips)if(std::any_of(source.midi->notes.begin(),source.midi->notes.end(),[&](const auto& n){return originalVelocity.contains(n.id.value);}))expectedClips.push_back(source);
                    panel.roll.selected.clear();for(const auto& entry:originalVelocity)panel.roll.selected.insert(entry.first);panel.roll.repaint();
                }
                repaint();
            }else if(panel.roll.contextualSelection()){
                store=panel.owner.app.services().projects;clipId=panel.id;
                selectionBefore=panel.roll.selected;selectionBase=additive?selectionBefore:std::set<std::string>{};
                panel.roll.selected=selectionBase;marqueeOrigin=point;marquee={point,point};selecting=true;panel.roll.repaint();repaint();
            }
        }
        void selectTo(juce::Point<float> point){
            if(!selecting)return;
            if(store!=panel.owner.app.services().projects||clipId!=panel.id){cancel();return;}
            marquee=juce::Rectangle<float>(marqueeOrigin,point);panel.roll.selected=selectionBase;
            visitNotes([&](const auto& source,const auto& n){
                const auto x=xForNote(n,*source.midi);
                if(visibleHandle(x)&&marquee.contains(x,yForValue(n.velocity)))panel.roll.selected.insert(n.id.value);
            });
            panel.roll.repaint();repaint();
        }
        void drag(float deltaY) {
            if (!grabbed) return;
            delta=-static_cast<int>(std::lround(deltaY*127.f/std::max(1,getHeight()-9)));
            const int next=std::clamp(grabbed->velocity+delta,1,127);
            const auto now=juce::Time::getMillisecondCounterHiRes();
            if(next!=preview && now-lastAudition>=125. && store==panel.owner.app.services().projects && clipId==panel.id){
                const auto track=panel.roll.trackId();
                const int mapped=panel.roll.previewPitch(grabbed->pitch,&*grabbed);
                if(mapped>=0&&panel.owner.app.audition_note(track,mapped,next,grabbed->channel))
                    panel.owner.app.audition_note(track,mapped,next,grabbed->channel,false,PianoRoll::velocityPreviewTailMs);
                lastAudition=now;
            }
            preview=next;repaint();
        }
        void commit() {
            if(selecting){if(store!=panel.owner.app.services().projects||clipId!=panel.id){cancel();return;}selecting=false;cancel();panel.roll.repaint();return;}
            if(!grabbed)return;
            const bool current=store==panel.owner.app.services().projects&&clipId==panel.id;
            const int offset=delta;auto targets=std::move(originalVelocity);auto expected=std::move(expectedClips);cancel();
            if(!current||!offset)return;
            if(panel.roll.contextualSelection()){
                std::vector<PianoRoll::BatchEdit> edits;std::size_t found=0;
                for(const auto& source:expected){auto next=source.midi->notes;
                    for(auto& n:next)if(const auto at=targets.find(n.id.value);at!=targets.end()){
                        if(n.velocity!=at->second)return;
                        ++found;n.velocity=std::clamp(n.velocity+offset,1,127);
                    }
                    // Include even a clamped/no-op target in the baseline validation.
                    edits.push_back({source,std::move(next)});
                }
                if(found==targets.size()&&panel.roll.submitBatch(std::move(edits))){panel.roll.selected.clear();for(const auto& item:targets)panel.roll.selected.insert(item.first);panel.roll.repaintSelection();}
                return;
            }
            try{
                auto next=panel.current(*panel.owner.project()).midi->notes;
                std::set<std::string> selection;bool changed=false;
                for(auto& n:next)if(const auto at=targets.find(n.id.value);at!=targets.end()){
                    if(n.velocity!=at->second||!panel.roll.noteDisplayed(n))return;
                    selection.insert(n.id.value);const int nextValue=std::clamp(n.velocity+offset,1,127);
                    changed|=nextValue!=n.velocity;n.velocity=nextValue;
                }
                if(!changed||selection.size()!=targets.size())return;
                panel.owner.app.set_midi_notes(panel.id,std::move(next));
                panel.owner.refresh();panel.roll.sync();panel.roll.selected=std::move(selection);panel.reload();
            }catch(const std::exception& e){panel.hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}
        }
        void mouseDown(const juce::MouseEvent& e) override{
            if(!e.mods.isLeftButtonDown())return;
            if(panel.roll.contextualSelection()&&isShowing())grabKeyboardFocus();
            begin(e.position,e.mods.isCtrlDown()&&e.mods.isShiftDown(),e.mods.isCtrlDown()||e.mods.isShiftDown());
        }
        void mouseDrag(const juce::MouseEvent& e) override{if(selecting)selectTo(e.position);else drag(static_cast<float>(e.getDistanceFromDragStartY()));}
        void mouseUp(const juce::MouseEvent& e) override{if(selecting)selectTo(e.position);commit();}
        bool keyPressed(const juce::KeyPress& key)override{if(key.getKeyCode()==juce::KeyPress::escapeKey){cancel();return true;}return false;}
        void focusLost(FocusChangeType)override{if(panel.roll.contextualSelection())cancel();}
        void visibilityChanged() override {if(!isShowing())cancel();}
    } velocity{*this};
    struct RollViewport : juce::Viewport {std::function<void()> changed;void visibleAreaChanged(const juce::Rectangle<int>&) override{if(changed)changed();}};
    PianoRoll roll;ControllerPanel controllerLane;RollViewport viewport;bool showDetails{};bool firstLayout{true};
    std::unique_ptr<LastTouchedControl> lastTouch;
    std::unique_ptr<ClipPluginAutomationPanel> pluginAutomation;
    juce::TextButton automationCatalogue{"Automation"};
    void selectPluginAutomation(mrs::AutomationKey key,std::uint32_t steps){
        if(!pluginAutomation)return;
        roll.cancel();controllerLane.cancelGesture();
        pluginAutomation->select(id,key,steps);
        controllerLane.setVisible(true);pluginAutomation->setVisible(true);
        owner.view.controllersOpen=true;owner.saveSettings();owner.refresh();resized();
    }
    void chooseAutomation(){
        if(!pluginAutomation)return;
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        const auto choices=clipParameterChoices(owner,id);const auto p=owner.project();
        const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);if(c==p->clips.end()||!c->midi)return;
        const auto used=mrs::midi_automation_lanes(c->midi->events);
        std::vector<mrs::MidiAutomationKey> midiChoices=used;
        const auto channel=controllerLane.currentLane().channel;
        const auto addChoice=[&](mrs::MidiAutomationKey key){if(std::ranges::find(midiChoices,key)==midiChoices.end())midiChoices.push_back(key);};
        for(int cc=0;cc<128;++cc)addChoice({2,channel,cc});
        addChoice({5,channel,0});addChoice({4,channel,0});addChoice({3,channel,0});
        juce::PopupMenu populated,allMidi;
        for(std::size_t n=0;n<midiChoices.size();++n){
            allMidi.addItem(int(n)+1,midi_automation::laneLabel(midiChoices[n]));
            if(n<used.size())populated.addItem(int(n)+1,midi_automation::laneLabel(midiChoices[n]));
        }
        constexpr int pluginBase=10000;
        std::map<juce::String,juce::PopupMenu> groups;
        for(std::size_t n=0;n<choices.size();++n){
            const auto& item=choices[n];groups[item.group].addItem(pluginBase+int(n),item.name);
            if(std::ranges::find(c->automation,item.key,&mrs::TrackAutomationLane::target)!=c->automation.end())
                populated.addItem(pluginBase+int(n),item.group+" / "+item.name);
        }
        menu.addSubMenu("Used in Clip",populated);menu.addSubMenu("MIDI controllers",allMidi);
        for(auto& [group,sub]:groups)menu.addSubMenu(group,sub);
        juce::Component::SafePointer<MidiClipPanel> safe(this);const auto clip=id;const auto store=owner.app.services().projects;
        menu.showMenuAsync(studioPopupOptions(&automationCatalogue),[safe,clip,store,choices,midiChoices](int result){
            if(!safe||!result||safe->id!=clip||safe->owner.app.services().projects!=store)return;
            safe->owner.run([&]{
                if(result>=pluginBase&&std::size_t(result-pluginBase)<choices.size()){
                    const auto& choice=choices[std::size_t(result-pluginBase)];safe->selectPluginAutomation(choice.key,choice.steps);
                }else if(result>0&&std::size_t(result)<=midiChoices.size()){
                    safe->pluginAutomation->clear();safe->controllerLane.selectLane(midiChoices[std::size_t(result-1)]);
                    safe->controllerLane.setVisible(true);safe->resized();
                }
            });
        });
    }
    ArticulationLane artLane{owner,roll,viewport,id};
    bool fullScreenActive{},returnAttached{};
    juce::TextButton pointer{""},split{""},follow{"Follow playhead"},gridSnap{""},playheadMode{"Resume"};juce::ComboBox noteColors;NoteGridButton noteGrid;
    juce::TextButton quantizeButton{"Q"},grooveButton{"G"};juce::Component quantizePanel;
    kit::MRDropdown quantizeDivision{"Grid division",{"1/1","1/2","1/4","1/8","1/16","1/32","1/64"}},
                    quantizeShape{"Grid shape",{"Straight","Triplet","Quintuplet","Septuplet"}};
    EditorDialLook quantizeDialLook;
    std::array<kit::MRKnob,5> quantizeKnobs{{
        kit::MRKnob{{"midi-quantize-swing","Swing",kit::Unit::percent,0,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        kit::MRKnob{{"midi-quantize-start","Start",kit::Unit::percent,0,100,100,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        kit::MRKnob{{"midi-quantize-end","End",kit::Unit::percent,0,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        kit::MRKnob{{"midi-quantize-range","Range",kit::Unit::percent,0,100,100,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        kit::MRKnob{{"midi-quantize-velocity","Velocity",kit::Unit::percent,0,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini}
    }};
    juce::Component sideBody;juce::Viewport sideViewport;
    std::array<juce::TextButton,8> quickCC;
    juce::ComboBox controllerMenu;
    std::vector<ControllerPanel::LaneKey> controllerKeys;
    int laneHeight{180}, velocityHeight{62};
    juce::Point<int> lastRollExtent;
    struct Divider final : juce::Component {
        MidiClipPanel& owner;bool total{};int startHeight{}, screenY{};bool dragging{};
        explicit Divider(MidiClipPanel& p,bool whole=false):owner(p),total(whole){setComponentID(total?"midi-lanes-divider":"controller-divider");setName(total?"Resize MIDI lanes":"Resize controller pane");setMouseCursor(juce::MouseCursor::UpDownResizeCursor);setWantsKeyboardFocus(true);}
        void paint(juce::Graphics& g) override{g.fillAll(juce::Colour(panel));g.setColour(juce::Colour(menuBorder));g.drawHorizontalLine(0,0.f,static_cast<float>(getWidth()));g.setColour(juce::Colours::lightgrey.withAlpha(isMouseOver()?.8f:.35f));const float x=(getWidth()+160.f)*.5f;g.drawLine(x-16,9,x+16,9,1);g.drawLine(x-16,13,x+16,13,1);}
        void mouseDown(const juce::MouseEvent& e) override{if(!e.mods.isLeftButtonDown())return;owner.roll.cancel();owner.controllerLane.cancelGesture();owner.velocity.cancel();startHeight=height();screenY=e.getScreenY();dragging=true;grabKeyboardFocus();}
        void mouseDrag(const juce::MouseEvent& e) override{if(dragging&&e.mods.isLeftButtonDown())apply(startHeight+screenY-e.getScreenY());}
        void mouseUp(const juce::MouseEvent&) override{if(dragging)owner.saveMidiLaneHeights();dragging=false;}
        void focusLost(FocusChangeType) override{if(dragging)owner.saveMidiLaneHeights();dragging=false;}
        bool keyPressed(const juce::KeyPress& k) override{if(k.getKeyCode()==juce::KeyPress::upKey||k.getKeyCode()==juce::KeyPress::downKey){owner.roll.cancel();owner.controllerLane.cancelGesture();apply(height()+(k.getKeyCode()==juce::KeyPress::upKey?16:-16));owner.saveMidiLaneHeights();return true;}if(k==juce::KeyPress::escapeKey&&dragging){dragging=false;apply(startHeight);return true;}return false;}
        int height() const {return total ? owner.velocity.getHeight()+owner.controllerLane.getHeight()*owner.controllerLane.isVisible() : owner.controllerLane.getHeight();}
        void apply(int h) { if(total) owner.setBlockHeight(h); else owner.setLaneHeight(h); }
    } divider{*this},blockDivider{*this,true};
    juce::String quickControllerName(ControllerPanel::LaneKey key) const{
        const bool duplicate=std::count_if(controllerKeys.begin(),controllerKeys.end(),[&](const auto& k){return k.type==key.type&&k.number==key.number;})>1;
        return duplicate||key.channel!=0?ControllerPanel::laneLabel(key):ControllerPanel::laneName(key);
    }
    void layoutControllerSelectors(){
        // Leave the central resize grip and its hit region free even at narrow widths.
        const int right=std::max(0,(divider.getWidth()+160)/2-24);
        const int menuWidth=std::min(172,std::max(0,right-8));
        int x=4;if(pluginAutomation){automationCatalogue.setBounds(x,2,86,18);x+=90;}
        std::size_t shown=0;
        for(std::size_t i=0;i<quickCC.size();++i){
            if(i>=controllerKeys.size())break;
            const auto width=std::clamp(20+static_cast<int>(quickControllerName(controllerKeys[i]).length())*6,56,192);
            const bool last=i+1==controllerKeys.size();
            if(x+width+(last?0:menuWidth+4)>right)break;
            quickCC[i].setBounds(x,2,width,18);x+=width+4;++shown;
        }
        for(std::size_t i=0;i<quickCC.size();++i){quickCC[i].setVisible(i<shown);if(i>=shown)quickCC[i].setBounds(0,0,0,0);}
        const bool overflow=shown<controllerKeys.size();
        controllerMenu.setVisible(overflow&&menuWidth>0);
        if(overflow)controllerMenu.setBounds(x,2,std::max(0,std::min(menuWidth,right-x)),18);
    }
    void updateQuickCC(){
        auto keys=controllerLane.populatedLanes();
        if(keys!=controllerKeys){
            controllerKeys=std::move(keys);controllerMenu.clear(juce::dontSendNotification);
            for(std::size_t i=0;i<controllerKeys.size();++i)controllerMenu.addItem(ControllerPanel::laneTooltip(controllerKeys[i]),static_cast<int>(i)+1);
        }
        const auto active=controllerLane.currentLane();
        int selected=0;
        for(std::size_t i=0;i<controllerKeys.size();++i)if(controllerKeys[i]==active)selected=static_cast<int>(i)+1;
        for(std::size_t i=0;i<quickCC.size();++i){
            auto& b=quickCC[i];const bool exists=i<controllerKeys.size();
            if(exists){b.setButtonText(quickControllerName(controllerKeys[i]));b.setTooltip(ControllerPanel::laneTooltip(controllerKeys[i]));b.setTitle(ControllerPanel::laneTooltip(controllerKeys[i]));}
            b.setToggleState(exists&&static_cast<int>(i)+1==selected,juce::dontSendNotification);
        }
        controllerMenu.setSelectedId(selected,juce::dontSendNotification);controllerMenu.setTextWhenNothingSelected("Controllers ("+juce::String(static_cast<int>(controllerKeys.size()))+")");
        layoutControllerSelectors();
    }
    // Outer and inner padding (8 px each), 20 px label, 28 px value and 40 px dial.
    static constexpr int rollTop=36,dividerHeight=22,maxRowHeight=48,quantizePanelHeight=104,musicalLaneHeight=22;
    juce::TextButton showSections{"Sections"},showChords{"Chords"},pianoVelocity{"Velocity"},harmonyGuide,clipArranger;
    kit::MRKnob tessitura{{"piano-tessitura","Tessitura",kit::Unit::percent,-100,100,0,1,kit::Mapping::bipolar,0},kit::KnobSize::mini};
    kit::MRButton tessituraMode{"Octaves"};
    Handle prelisten{false};
    juce::ComboBox prelistenBase;juce::Label prelistenLabel;
    void showPrelisten(double value){
        prelisten.setTooltip("Pre-listen  "+juce::String(value*mrs::desktop::max_prelisten,2)+"%  (0–25%)");
    }
    bool trackHasArranger{},riffAdaptControl{},bassSourceLane{};
    std::optional<mrs::Id> sourceLaneRequested;
    static constexpr int sourceLaneHeight=18;
    bool sourceChordsVisible() const{
        return !owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live&&!roll.drums&&!id.value.empty()&&
            (bassSourceLane||!roll.clip.source_chords.empty()||roll.clip.riff_adapt_enabled||sourceLaneRequested==id);
    }
    void editSourceChord(mrs::Tick at,bool insert){
        const auto p=owner.project();const auto found=std::ranges::find(p->clips,id,&mrs::Clip::id);
        if(found==p->clips.end()||!found->midi||owner.app.recording()||p->freeze_for(found->track))return;
        const auto midi=*found->midi;const auto first=midi.source_offset,last=first+midi.length;
        at=std::clamp(at,first,last-1);
        auto markers=midi.source_chords;
        const auto selected=std::ranges::find_if(markers,[&](const auto& c){return c.start<=at&&at<c.end;});
        const auto existing=selected!=markers.end()?std::optional<mrs::SourceChordMarker>{*selected}:std::nullopt;
        if(existing&&at==existing->start)insert=false;
        auto begin=existing&&!insert?std::max(first,existing->start):at;
        auto end=existing?std::min(last,existing->end):last;
        if(!existing)for(const auto& c:markers)if(c.start>begin)end=std::min(end,c.start);
        if(begin>=end)return;
        const auto global=[&](mrs::Tick t){return midi.start+t-first;};
        const auto clipId=id;const auto store=owner.app.services().projects;
        juce::Component::SafePointer<MidiClipPanel> safe(this);
        showRiffSourceChordSelector(owner,*this,existing?existing->symbol:"",existing?existing->harmony:std::nullopt,global(begin),global(end),
            [safe,clipId,store,midi,existing,insert,at](std::string symbol,std::optional<mrs::ChordHarmony> harmony,mrs::Tick globalBegin,mrs::Tick globalEnd){
                if(!safe||safe->id!=clipId||store!=safe->owner.app.services().projects)return;
                const auto latestProject=safe->owner.project();const auto latestClip=std::ranges::find(latestProject->clips,clipId,&mrs::Clip::id);
                if(latestClip==latestProject->clips.end()||!latestClip->midi||*latestClip->midi!=midi)throw std::runtime_error("MIDI clip changed; reopen Source Chord Selector");
                if(globalBegin<midi.start||globalEnd>midi.start+midi.length||globalBegin>=globalEnd)throw std::invalid_argument("Source chord must be inside the clip");
                const auto acceptedBegin=midi.source_offset+globalBegin-midi.start,acceptedEnd=midi.source_offset+globalEnd-midi.start;
                auto next=midi.source_chords;
                if(existing){
                    const auto i=std::ranges::find(next,*existing);
                    if(i==next.end())throw std::runtime_error("Source chord changed");
                    auto before=*i,after=*i;next.erase(i);
                    // Preserve the inaccessible portions of a trimmed source and the left side of a split.
                    before.end=insert?at:std::min(existing->end,midi.source_offset);
                    after.start=std::max(existing->start,midi.source_offset+midi.length);
                    if(before.end>before.start)next.push_back(before);
                    if(after.end>after.start)next.push_back(after);
                }
                next.push_back({acceptedBegin,acceptedEnd,std::move(symbol),harmony});
                std::sort(next.begin(),next.end(),[](const auto& a,const auto& b){return a.start<b.start;});
                safe->sourceLaneRequested=clipId;
                safe->owner.app.set_riff_source_chords(clipId,std::move(next));
                safe->owner.refresh();safe->roll.sync();safe->reload();
            });
    }
    void sourceChordMenu(juce::Component& lane,juce::Point<int> point,mrs::Tick at){
        const auto p=owner.project();const auto found=std::ranges::find(p->clips,id,&mrs::Clip::id);
        if(found==p->clips.end()||!found->midi||owner.app.recording()||p->freeze_for(found->track))return;
        const auto expected=*found->midi;
        const auto selected=std::ranges::find_if(expected.source_chords,[&](const auto& c){return c.start<=at&&at<c.end;});
        const auto existing=selected!=expected.source_chords.end()?std::optional<mrs::SourceChordMarker>{*selected}:std::nullopt;
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        menu.addItem(1,existing?"Edit source chord...":"Add source chord...");
        if(existing){
            menu.addItem(2,"Insert source chord at cursor...",at>existing->start);
            menu.addItem(3,"Remove source chord");
        }
        const bool legacyBass=found->smart_arranger_enabled&&mrs::audio::bass_arranger(*p,found->track)!=nullptr;
        if(legacyBass)menu.addItem(5,"Capture current harmony and convert legacy Bass clip");
        const auto clipId=id;const auto store=owner.app.services().projects;
        juce::Component::SafePointer<MidiClipPanel> safe(this);
        menu.showMenuAsync(studioPopupOptions(&lane,lane.localPointToGlobal(point)),[safe,clipId,store,expected,existing,at](int result){
            if(!safe||!result||safe->id!=clipId||store!=safe->owner.app.services().projects)return;
            const auto latestProject=safe->owner.project();const auto latestClip=std::ranges::find(latestProject->clips,clipId,&mrs::Clip::id);
            if(latestClip==latestProject->clips.end()||!latestClip->midi||*latestClip->midi!=expected)return;
            if(result==1||result==2){safe->editSourceChord(at,result==2);return;}
            safe->owner.run([&]{
                if(result==3&&existing){auto next=expected.source_chords;std::erase(next,*existing);safe->owner.app.set_riff_source_chords(clipId,std::move(next));}
                if(result==5){
                    const auto* bass=mrs::audio::bass_arranger(*latestProject,latestClip->track);
                    auto markers=mrs::audio::capture_riff_source_chords(*latestProject,expected,
                        safe->owner.app.prelisten_ticks(latestClip->track),bass?bass->settings.key:std::nullopt);
                    if(markers.empty())throw std::runtime_error("No current chord harmony to capture; assign an original chord first");
                    safe->owner.app.set_riff_source_chords(clipId,std::move(markers));
                }
            });
            safe->roll.sync();safe->reload();
        });
    }
    void syncClipArrangerAvailability(){
        clipArranger.setEnabled(trackHasArranger&&!owner.app.recording()&&owner.displayState().playback!=mrs::PlaybackState::playing);
    }
    void syncTessitura(){if(!tessitura.gesturing()&&tessitura.isVisible()){const auto [percent,chordSteps]=roll.tessituraSettings();tessitura.setValue(percent);tessitura.label.setText("Tessitura: "+juce::String(percent)+"%",juce::dontSendNotification);tessituraMode.setToggleState(chordSteps,juce::dontSendNotification);tessituraMode.setButtonText(chordSteps?"Chord steps":"Octaves");}}
    void syncArrangerTools(){
        if(owner.standaloneLive)return;
        const auto p=owner.project();
        const auto at=std::ranges::find(p->clips,id,&mrs::Clip::id);
        const bool valid=owner.app.workspace()!=mrs::desktop::Workspace::live&&!roll.drums&&at!=p->clips.end()&&at->midi.has_value();
        const bool bass=valid&&std::ranges::any_of(p->smart_arrangers,[&](const auto& a){
            return a.type==mrs::SmartArrangerType::bass&&a.lead==at->track;
        });
        const bool nonBass=valid&&std::ranges::any_of(p->smart_arrangers,[&](const auto& a){
            return a.type!=mrs::SmartArrangerType::bass&&a.lead==at->track;
        });
        riffAdaptControl=valid&&(bass||!nonBass||at->midi->riff_adapt_enabled||!at->midi->source_chords.empty());
        bassSourceLane=bass;
        trackHasArranger=valid&&!p->freeze_for(at->track)&&(riffAdaptControl||std::ranges::any_of(p->smart_arrangers,[&](const auto& a){
            return a.enabled&&a.lead==at->track;
        }));
        const bool visibilityChanged=harmonyGuide.isVisible()!=valid||clipArranger.isVisible()!=valid;
        harmonyGuide.setVisible(valid);clipArranger.setVisible(valid);
        prelisten.setVisible(valid);prelistenBase.setVisible(valid);prelistenLabel.setVisible(valid);
        tessitura.setVisible(valid);tessituraMode.setVisible(valid);tessitura.setEnabled(valid&&!owner.app.recording()&&owner.displayState().playback!=mrs::PlaybackState::playing);tessituraMode.setEnabled(tessitura.isEnabled());syncTessitura();
        if(valid){
            prelistenBase.setSelectedId(owner.app.prelisten_division(at->track),juce::dontSendNotification);
            prelisten.setEnabled(prelistenBase.getSelectedId()!=mrs::desktop::prelisten_off);
        }
        if(valid&&!prelisten.dragging()){
            prelisten.value=owner.app.track_prelisten(at->track)/mrs::desktop::max_prelisten;
            showPrelisten(prelisten.value);prelisten.repaint();
        }
        harmonyGuide.setToggleState(owner.view.midiShowHarmonyGuide,juce::dontSendNotification);
        syncClipArrangerAvailability();
        if(valid){
            const auto enabled=riffAdaptControl?at->midi->riff_adapt_enabled:trackHasArranger&&at->smart_arranger_enabled;
            clipArranger.setToggleState(enabled,juce::dontSendNotification);
            clipArranger.setTitle(riffAdaptControl?"Riff Adapt for this MIDI clip":"Smart Arranger for this MIDI clip");
            clipArranger.setTooltip(riffAdaptControl?
                    "Adapt this riff to project chords without changing source notes. Merge (G) in the arrangement to keep the result.":
                    !trackHasArranger?"Enable Smart Arranger on this track first.":"Enable or bypass Smart Arranger for this clip only.");
        }
        updateMusicalLanes();
        if(visibilityChanged)resized();
    }
    void updateVelocityVisibility(){
        pianoVelocity.setVisible(!owner.standaloneLive);
        pianoVelocity.setToggleState(owner.view.midiVelocityOpen,juce::dontSendNotification);
        velocity.setWantsKeyboardFocus(roll.contextualSelection());
        velocity.setVisible(!owner.standaloneLive&&owner.view.midiVelocityOpen);
    }
    bool sectionsVisible() const{return !owner.standaloneLive&&owner.view.midiShowSections;}
    bool chordsVisible() const{return !owner.standaloneLive&&owner.view.midiShowChords;}
    int sourceLaneTop() const{return musicalLaneHeight*(static_cast<int>(sectionsVisible())+static_cast<int>(chordsVisible()));}
    int musicalHeaderHeight() const{return sourceLaneTop()+(sourceChordsVisible()?sourceLaneHeight:0);}
    int musicalHeaderTop() const{return rollTop+(quantizePanel.isVisible()&&!owner.standaloneLive?quantizePanelHeight:0);}
    int editorRollTop() const{return musicalHeaderTop()+musicalHeaderHeight();}
    void updateMusicalLanes(){
        if(owner.standaloneLive)return;
        const bool changed=showSections.getToggleState()!=sectionsVisible()||showChords.getToggleState()!=chordsVisible()||musicalLanes.getHeight()!=musicalHeaderHeight();
        showSections.setToggleState(sectionsVisible(),juce::dontSendNotification);
        showChords.setToggleState(chordsVisible(),juce::dontSendNotification);
        musicalLanes.setVisible(musicalHeaderHeight()>0);
        if(changed)resized();
        musicalLanes.repaint();
    }
    // Read-only project-tick projection, fixed above the vertically scrolling roll.
    // The note ruler, note hit testing and controller coordinates remain unchanged.
    struct MusicalLanes final:juce::Component{
        MidiClipPanel& editor;
        explicit MusicalLanes(MidiClipPanel& e):editor(e){}
        bool hitTest(int x,int y) override{
            if(!editor.sourceChordsVisible()||x<editor.roll.railWidth()||x>=editor.viewport.getViewWidth()||y<editor.sourceLaneTop())return false;
            const auto& m=editor.roll.clip;
            const auto tick=globalTick(static_cast<float>(x),false);
            return tick>=m.start&&tick<m.start+m.length;
        }
        mrs::Tick globalTick(float x,bool snap) const{
            const auto raw=std::clamp(static_cast<mrs::Tick>(std::llround((x-editor.roll.railWidth()+editor.viewport.getViewPositionX())/editor.roll.beatWidth*mrs::ppq)),mrs::Tick{0},mrs::max_tick);
            return snap&&editor.roll.snapGrid?editor.roll.snapTime(raw):raw;
        }
        mrs::Tick sourceTick(const juce::MouseEvent& e) const{
            const auto& m=editor.roll.clip;
            // Clicking a marker selects its real (unsnapped) span; insertion follows the grid.
            const auto raw=std::clamp(globalTick(e.position.x,false),m.start,m.start+m.length-1)-m.start+m.source_offset;
            if(std::ranges::any_of(m.source_chords,[&](const auto& c){return c.start<=raw&&raw<c.end;}))return raw;
            return std::clamp(globalTick(e.position.x,!e.mods.isShiftDown()),m.start,m.start+m.length-1)-m.start+m.source_offset;
        }
        void mouseDown(const juce::MouseEvent& e) override{
            if(e.mods.isPopupMenu())editor.sourceChordMenu(*this,e.getPosition(),sourceTick(e));
        }
        void mouseDoubleClick(const juce::MouseEvent& e) override{
            if(!e.mods.isPopupMenu())editor.editSourceChord(sourceTick(e),false);
        }
        void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{
            const auto translated=e.getEventRelativeTo(&editor.roll);
            const auto anchored=translated.withNewPosition(juce::Point<float>{translated.position.x,editor.viewport.getViewPositionY()+editor.viewport.getViewHeight()*.5f});
            editor.roll.mouseWheelMove(anchored,w);
        }
        juce::Rectangle<float> span(mrs::Tick start,mrs::Tick end,int row) const{
            const auto xAt=[&](mrs::Tick t){return editor.roll.railWidth()+static_cast<float>(static_cast<double>(t)/mrs::ppq)*editor.roll.beatWidth-editor.viewport.getViewPositionX();};
            const float x=xAt(start);
            return {x,static_cast<float>(row)+1.f,std::max(1.f,xAt(end)-x),static_cast<float>(musicalLaneHeight-2)};
        }
        void paint(juce::Graphics& g) override{
            g.fillAll(juce::Colour(surface));
            const auto p=editor.owner.project();
            const int rail=editor.roll.railWidth(),right=std::min(getWidth(),editor.viewport.getViewWidth());
            g.setFont(Theme::channelFont());
            const auto lane=[&](int row,const juce::String& title,const auto& items,auto name,auto colour){
                g.setColour(juce::Colour(panel));g.fillRect(0,row,getWidth(),musicalLaneHeight);
                g.setColour(juce::Colour(outline));g.drawHorizontalLine(row+musicalLaneHeight-1,0.f,static_cast<float>(getWidth()));
                g.setColour(juce::Colours::lightgrey);g.drawText(title,2,row,std::max(0,rail-4),musicalLaneHeight,juce::Justification::centredLeft,true);
                if(right<=rail)return;
                const juce::Rectangle<int> plot{rail,row,right-rail,musicalLaneHeight};
                g.saveState();g.reduceClipRegion(plot);
                for(const auto& item:items){
                    const auto rect=span(item.start,item.end,row).getIntersection(plot.toFloat());
                    if(rect.isEmpty())continue;
                    const auto rgb=colour(item);const auto ink=juce::Colour(0xff000000u|(rgb&0xffffffu));
                    g.setColour(ink.withAlpha(clipFillAlpha));g.fillRect(rect);
                    g.setColour(juce::Colour(outline));g.drawRect(rect,.5f);
                    if(rect.getWidth()>8.f){g.setColour(ObjectPalette::ink(rgb&0xffffffu,clipFillAlpha,arrangementCanvas));g.drawText(name(item),rect.toNearestInt().reduced(3,0),juce::Justification::centredLeft,true);}
                }
                g.restoreState();
            };
            int row=0;
            if(editor.sectionsVisible()){
                lane(row,rail>80?"Sections":"Sec.",p->sections,[](const auto& s){return juce::String::fromUTF8(s.name.c_str());},[](const auto& s){return s.color;});
                row+=musicalLaneHeight;
            }
            if(editor.chordsVisible()){lane(row,rail>80?"Chord Track":"Chord",p->chords,[](const auto& c){return juce::String::fromUTF8(c.symbol.c_str());},[](const auto& c){return c.color.value_or(0x414c58u);});row+=musicalLaneHeight;}
            if(editor.sourceChordsVisible()){
                const auto& m=editor.roll.clip;
                const juce::Rectangle<int> plot{rail,row,std::max(0,right-rail),sourceLaneHeight};
                g.setColour(juce::Colour(panel));g.fillRect(0,row,getWidth(),sourceLaneHeight);
                g.setColour(juce::Colour(secondaryText).withAlpha(.8f));g.drawText("Src.",2,row,std::max(0,rail-4),sourceLaneHeight,juce::Justification::centredLeft,true);
                juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(plot);
                const auto range=span(m.start,m.start+m.length,row).withHeight(sourceLaneHeight-2.f).getIntersection(plot.toFloat());
                g.setColour(juce::Colour(secondaryText).withAlpha(.08f));g.fillRect(range);
                if(m.source_chords.empty()){
                    g.setColour(juce::Colour(secondaryText).withAlpha(.68f));
                    g.drawText("Double-click to add source chord",range.toNearestInt().reduced(3,0),juce::Justification::centredLeft,true);
                }
                for(const auto& c:m.source_chords){
                    const auto begin=std::max(m.source_offset,c.start),end=std::min(m.source_offset+m.length,c.end);
                    if(end<=begin)continue;
                    const auto rect=span(m.start+begin-m.source_offset,m.start+end-m.source_offset,row).withHeight(sourceLaneHeight-2.f).getIntersection(plot.toFloat());
                    if(rect.isEmpty())continue;
                    g.setColour(juce::Colour(secondaryText).withAlpha(.18f));g.fillRoundedRectangle(rect,2.f);
                    g.setColour(juce::Colour(secondaryText).withAlpha(.9f));g.drawText(juce::String::fromUTF8(c.symbol.c_str()),rect.toNearestInt().reduced(3,0),juce::Justification::centredLeft,true);
                }
            }
        }
    } musicalLanes{*this};
    int clampLaneHeight(int height) const{
        // Keep room for the ruler, a full pitch row even at maximum zoom, and the scrollbar.
        const int minRollHeight=PianoRoll::ruler+maxRowHeight+viewport.getScrollBarThickness();
        const int maxHeight=juce::jmax(0,getHeight()-editorRollTop()-artLane.height()-dividerHeight-minRollHeight);
        return juce::jlimit(juce::jmin(90,maxHeight),maxHeight,height);
    }
    static constexpr int minVelocityHeight=24;
    int blockCapacity() const {
        const int minRollHeight=PianoRoll::ruler+maxRowHeight+viewport.getScrollBarThickness();
        return std::max(0,getHeight()-editorRollTop()-artLane.height()-minRollHeight-dividerHeight*(controllerLane.isVisible()?2:1));
    }
    void saveMidiLaneHeights(){
        if(owner.view.midiVelocityHeight==velocityHeight && owner.view.midiControllerHeight==laneHeight)return;
        owner.view.midiVelocityHeight=velocityHeight;owner.view.midiControllerHeight=laneHeight;owner.saveSettings();
    }
    void setBlockHeight(int height) {
        const int cc=controllerLane.isVisible()?controllerLane.getHeight():0;
        if(velocity.getHeight()>velocityHeight && height<=cc+velocity.getHeight())return;
        velocityHeight=std::max(minVelocityHeight,std::min(height,blockCapacity())-cc);
        layoutEditorPanes(viewport.getX(),viewport.getWidth());
    }
    void setLaneHeight(int height){
        if (velocity.isVisible() && controllerLane.isVisible()) {
            const int sum=velocity.getHeight()+controllerLane.getHeight();
            const int autoFill=std::max(0,velocity.getHeight()-velocityHeight);
            laneHeight=std::clamp(height,std::min(90,std::max(0,sum-minVelocityHeight)),std::max(0,sum-minVelocityHeight));
            velocityHeight=std::max(minVelocityHeight,sum-laneHeight-autoFill);
        } else laneHeight=clampLaneHeight(height);
        layoutEditorPanes(viewport.getX(),viewport.getWidth());
    }
    void layoutEditorPanes(int x,int width){
        const bool showLane=controllerLane.isVisible(), showVelocity=velocity.isVisible();
        lastRollExtent={roll.getWidth(),roll.getHeight()};
        divider.setVisible(showLane); blockDivider.setVisible(showVelocity);
        musicalLanes.setBounds(x,musicalHeaderTop(),width,musicalHeaderHeight());
        const int top=editorRollTop();juce::Rectangle<int> rollArea{x,top,width,juce::jmax(0,getHeight()-top)};
        artLane.limitHeight(rollArea.getHeight()-PianoRoll::ruler-maxRowHeight-viewport.getScrollBarThickness()
                            -(showVelocity?minVelocityHeight+dividerHeight:0)-(showLane?dividerHeight:0));
        const int capacity=blockCapacity();
        const int ccHeight=showLane?(showVelocity?std::min(laneHeight,std::max(0,capacity-minVelocityHeight)):clampLaneHeight(laneHeight)):0;
        if(showLane){
            controllerLane.setBounds(rollArea.removeFromBottom(ccHeight));
            if(pluginAutomation){pluginAutomation->setBounds(controllerLane.getBounds());pluginAutomation->setVisible(pluginAutomation->selected());if(pluginAutomation->selected())pluginAutomation->toFront(false);}
            divider.setBounds(rollArea.removeFromBottom(dividerHeight));
            layoutControllerSelectors();
        }else if(pluginAutomation)pluginAutomation->setVisible(false);
        if(showVelocity){
            const int scrollbar=roll.getWidth()>width?viewport.getScrollBarThickness():0;
            const int gridExtent=roll.getHeight()+scrollbar;
            const int spareHeight=rollArea.getHeight()-artLane.height()-dividerHeight-gridExtent;
            const int effectiveVelocity=std::max(std::min(velocityHeight,std::max(0,capacity-ccHeight)),spareHeight);
            velocity.setBounds(rollArea.removeFromBottom(effectiveVelocity));
            blockDivider.setBounds(rollArea.removeFromBottom(dividerHeight));
        }
        if(!owner.standaloneLive){
            artLane.setBounds(rollArea.removeFromBottom(artLane.height()));
            const auto gutter=rollArea.withWidth(roll.railWidth()).withHeight(PianoRoll::ruler);
            auto tools=gutter;
            const int iconWidth=clipArranger.isVisible()?14:20;
            clipArranger.setBounds(clipArranger.isVisible()?tools.removeFromLeft(iconWidth):juce::Rectangle<int>{});
            harmonyGuide.setBounds(tools.removeFromRight(iconWidth));
            clipArranger.toFront(false);harmonyGuide.toFront(false);

        }
        if(viewport.getBounds()==rollArea)return;
        const bool atBottom=viewport.getViewPositionY()>0&&viewport.getViewArea().getBottom()>=roll.getHeight();
        viewport.setBounds(rollArea);
        if(atBottom)viewport.setViewPosition(viewport.getViewPositionX(),roll.getHeight());
    }
    juce::TextButton fullScreen{"Full screen"},zoomIn{"Zoom +"},zoomOut{"Zoom -"},copy{"Copy"},paste{"Paste"},selectAll{"Select all"},musical{"Musical edit..."},controllers{"Controllers"},attach{"Attach"},details{"Note details"};
    void deferFullScreen(){juce::Component::SafePointer<MidiClipPanel> safe(this);juce::MessageManager::callAsync([safe]{if(!safe)return;safe->roll.cancel();safe->controllerLane.cancelGesture();if(!safe->fullScreenActive){safe->returnAttached=static_cast<bool>(safe->getProperties()["mrs-attached"]);if(safe->returnAttached){safe->owner.attachClipEditor(safe,safe->hostClip,false,false);safe->owner.view.editorAttached=true;}if(auto* w=safe->findParentComponentOfClass<EditorWindow>()){safe->fullScreenActive=true;w->onClose=[safe]{if(!safe)return;if(safe->fullScreenActive){if(auto* host=safe->findParentComponentOfClass<EditorWindow>())host->setFullScreen(false);safe->fullScreenActive=false;if(safe->returnAttached){safe->owner.attachClipEditor(safe,safe->hostClip,true,false);safe->setVisible(false);}safe->resized();}safe->owner.setWorkspace(mrs::desktop::Workspace::arrange);};w->setFullScreen(true);safe->resized();}}else{if(auto* w=safe->findParentComponentOfClass<EditorWindow>())w->setFullScreen(false);safe->fullScreenActive=false;if(safe->returnAttached)safe->owner.attachClipEditor(safe,safe->hostClip,true,false);safe->resized();}});}
    void deferAttach(){juce::Component::SafePointer<MidiClipPanel> safe(this);juce::MessageManager::callAsync([safe]{if(safe){safe->roll.cancel();safe->controllerLane.cancelGesture();if(safe->fullScreenActive){if(auto* w=safe->findParentComponentOfClass<EditorWindow>())w->setFullScreen(false);safe->fullScreenActive=false;}safe->owner.attachClipEditor(safe,safe->hostClip,!static_cast<bool>(safe->getProperties()["mrs-attached"]));}});}
    void alignControllers(){artLane.update();if(musicalLanes.isVisible())musicalLanes.repaint();if(viewport.getWidth()<=0)return;if(!owner.standaloneLive)controllerLane.setSharedGrid(roll.visibleGridSpec(),roll.snapGrid);controllerLane.setTimeView(roll.clip.source_offset-roll.clip.start+static_cast<double>(viewport.getViewPositionX())/roll.beatWidth*mrs::ppq,juce::jmax(1,viewport.getWidth()-roll.railWidth()-ControllerPanel::timeViewRightInset)/roll.beatWidth*mrs::ppq,roll.railWidth());if(pluginAutomation){pluginAutomation->setGrid(roll.visibleGridSpec(),roll.snapGrid);pluginAutomation->setTimeView(roll.clip.source_offset-roll.clip.start+static_cast<double>(viewport.getViewPositionX())/roll.beatWidth*mrs::ppq,juce::jmax(1,viewport.getWidth()-roll.railWidth()-ControllerPanel::timeViewRightInset)/roll.beatWidth*mrs::ppq,roll.railWidth());}}
    void wheel(float delta,juce::ModifierKeys mods,float x,float y){roll.cancel();const auto vx=viewport.getViewPositionX(),vy=viewport.getViewPositionY();if(mods.isCtrlDown()){if(mods.isShiftDown()){const float before=roll.beatWidth;roll.beatWidth=juce::jlimit(24.f,384.f,before*std::pow(1.25f,delta*4));roll.sync();viewport.setViewPosition(juce::jmax(0,static_cast<int>((x-roll.railWidth())*roll.beatWidth/before-(x-vx-roll.railWidth()))),vy);}else{const float before=roll.rowHeight;roll.rowHeight=juce::jlimit(8.f,static_cast<float>(maxRowHeight),before+std::round(delta*24));roll.sync();viewport.setViewPosition(vx,juce::jmax(0,static_cast<int>((y-PianoRoll::ruler)*roll.rowHeight/before-(y-vy-PianoRoll::ruler))));}}else if(mods.isShiftDown())viewport.setViewPosition(juce::jmax(0,vx-static_cast<int>(delta*160)),vy);else viewport.setViewPosition(vx,juce::jmax(0,vy-static_cast<int>(delta*128)));alignControllers();}
    void zoom(float factor){const auto x=viewport.getViewPositionX();roll.cancel();roll.beatWidth=juce::jlimit(24.f,384.f,roll.beatWidth*factor);roll.sync();viewport.setViewPosition(static_cast<int>(x*factor),viewport.getViewPositionY());alignControllers();}
    juce::ComboBox selector;
    std::array<juce::Label,5> labels;std::array<juce::TextEditor,5> fields;
    juce::TextButton add{"Add note"},apply{"Apply note"},remove{"Delete note"};juce::Label hint;
    std::vector<mrs::MidiNote> notes;
    const mrs::Clip& current(const mrs::Project& p) const{auto i=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==id;});if(i==p.clips.end()||!i->midi)throw std::runtime_error("MIDI clip no longer exists");return *i;}
    double number(std::size_t i) const{std::istringstream in(fields[i].getText().toStdString());in.imbue(std::locale::classic());double value{};if(!(in>>value)||!std::isfinite(value))throw std::runtime_error("Enter a valid number in every field");in>>std::ws;if(!in.eof())throw std::runtime_error("Unexpected characters in note field");return value;}
    void loadNote(){const int index=selector.getSelectedId()-1;mrs::MidiNote n;if(index>=0&&index<static_cast<int>(notes.size()))n=notes[static_cast<std::size_t>(index)];else{const auto p=owner.project();n.start=current(*p).midi->source_offset;}
        fields[0].setText(juce::String(n.pitch));fields[1].setText(juce::String(static_cast<double>(n.start)/mrs::ppq,6));fields[2].setText(juce::String(static_cast<double>(n.length)/mrs::ppq,6));fields[3].setText(juce::String(n.velocity));fields[4].setText(juce::String(n.channel+1));apply.setEnabled(index>=0);remove.setEnabled(index>=0);}
    void reload(int selected=1){const auto p=owner.project();syncArrangerTools();
        syncEditorTrackControls();
        const bool hasClip=!id.value.empty();
        for(auto* b:{&controllers,&musical,&details,&add})b->setEnabled(hasClip);
        if(!hasClip){notes.clear();selector.clear(juce::dontSendNotification);apply.setEnabled(false);remove.setEnabled(false);hint.setText("No MIDI clip at the playhead",juce::dontSendNotification);velocity.repaint();return;}
        const auto& c=current(*p);notes=c.midi->notes;if(roll.drums)std::erase_if(notes,[&](const auto& n){return !roll.noteVisible(n);});velocity.repaint();selector.clear(juce::dontSendNotification);for(std::size_t i=0;i<notes.size();++i){const auto& n=notes[i];selector.addItem("Note "+juce::String(static_cast<int>(i)+1)+" | pitch "+juce::String(n.pitch)+" | beat "+juce::String(static_cast<double>(n.start)/mrs::ppq,3),static_cast<int>(i)+1);}selector.setTextWhenNothingSelected("Empty MIDI clip — add a note");selector.setSelectedId(juce::jlimit(0,static_cast<int>(notes.size()),selected),juce::dontSendNotification);loadNote();
        hint.setText("Start and length use quarter-note beats. Start is relative to the original clip source;\nDouble click: create/remove. Ctrl/Shift click or drag empty space: select. Drag: move; both edges: trim. Alt-drag: copy; Ctrl+Shift-drag: velocity.\nD: duplicate; S: split; Shift+Up/Down: octave; Ctrl+Shift: octave copy. Ctrl+C/V/A/Z/Y; Delete.",juce::dontSendNotification);}
    void edit(int operation){try{if(roll.drums){roll.cancel();roll.sync();}const auto p=owner.project();auto next=current(*p).midi->notes;const int index=selector.getSelectedId()-1;
        if(operation!=0&&(index<0||index>=static_cast<int>(notes.size())))throw std::runtime_error("Select a note");
        auto at=next.end();if(operation!=0){at=std::find_if(next.begin(),next.end(),[&](const auto& n){return n.id==notes[static_cast<std::size_t>(index)].id;});if(at==next.end()||(roll.drums&&!roll.noteVisible(*at)))throw std::runtime_error("Note is no longer visible; reopen its drum group");}
        int selected=index+1;
        if(operation==2){next.erase(at);}else{mrs::MidiNote n=operation==0?mrs::MidiNote{}:*at;n.id=operation==0?mrs::new_id():at->id;const auto pitch=number(0),start=number(1),length=number(2),vel=number(3),channel=number(4);
            if(pitch<0||pitch>127||std::floor(pitch)!=pitch||vel<1||vel>127||std::floor(vel)!=vel||channel<1||channel>16||std::floor(channel)!=channel||start<0||start>static_cast<double>(mrs::max_tick)/mrs::ppq||length<=0||length>static_cast<double>(mrs::max_tick)/mrs::ppq)throw std::runtime_error("Note values are outside their allowed ranges");
            n.pitch=static_cast<int>(pitch);n.channel=static_cast<int>(channel)-1;if(roll.drums&&!roll.drumAddressVisible(n))throw std::runtime_error("Choose a visible drum row and channel");n.velocity=static_cast<int>(vel);n.start=static_cast<mrs::Tick>(std::llround(start*mrs::ppq));n.length=static_cast<mrs::Tick>(std::llround(length*mrs::ppq));if(operation==0){next.push_back(n);selected=static_cast<int>(next.size());}else *at=n;
        }
        owner.app.set_midi_notes(id,std::move(next));owner.refresh();roll.sync();reload(selected);
    }catch(const std::exception& e){hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}}
};

void bassPianoRollToolsSmoke(Desktop& d,const mrs::Id& id){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    MidiClipPanel bassClipPanel(d,id);
    const auto find=[](auto&& visit,juce::Component& parent,const char* componentId)->juce::TextButton*{
        if(parent.getComponentID()==componentId)return dynamic_cast<juce::TextButton*>(&parent);
        for(auto* child:parent.getChildren())if(auto* control=visit(visit,*child,componentId))return control;
        return nullptr;
    };
    auto* clipMode=find(find,bassClipPanel,"piano-clip-smart-arranger");
    auto* guide=find(find,bassClipPanel,"piano-harmony-guide");
    const auto project=d.project();
    bassClipPanel.setSize(900,480);
    check(clipMode&&clipMode->isVisible()&&clipMode->getTitle().contains("Riff Adapt"),"Bass clip has an independent Riff Adapt switch");
    check(guide&&guide->isVisible()&&guide->getParentComponent()==&bassClipPanel&&
          guide->getProperties()["mrHostIcon"].toString().isNotEmpty(),"Harmony colours remains available");
    const auto previous=d.view.midiShowHarmonyGuide;
    guide->onClick();
    check(guide->getToggleState()!=previous&&ViewSettings::decode(d.view.encode()).midiShowHarmonyGuide!=previous&&
          *d.project()==*project,"Harmony colours is a persistent view setting, not a MIDI edit");
    guide->onClick();
    const auto source=std::ranges::find(project->clips,id,&mrs::Clip::id)->midi.value();
    d.app.set_riff_source_chords(id,{{source.source_offset,source.source_offset+source.length,"C",mrs::parse_chord_harmony("C")}});
    bassClipPanel.roll.sync();bassClipPanel.syncToolbarPreferences();bassClipPanel.setSize(901,480);
    check(bassClipPanel.sourceChordsVisible()&&bassClipPanel.musicalLanes.getHeight()>=18,"Source chord strip visible and placed above note grid");
    check(d.app.undo(),"Source marker supports Undo");
    bassClipPanel.roll.sync();bassClipPanel.syncToolbarPreferences();
    const auto plainTrack=d.app.add_instrument_track("No Smart Arranger");
    const auto plainClip=d.app.create_midi_clip(plainTrack,0,mrs::ppq);
    bassClipPanel.activate(plainClip);
    check(clipMode->isVisible()&&!clipMode->getToggleState()&&guide->isVisible()&&clipMode->getTitle().contains("Riff Adapt"),
          "Literal imported MIDI can get source chords even without a track arranger");
    const auto plainProject=d.project();
    check(!std::ranges::find(plainProject->clips,plainClip,&mrs::Clip::id)->midi->riff_adapt_enabled,"A new clip is never adapted implicitly");
    // Ordinary MIDI marker changes must immediately lay out the source lane,
    // and the note rectangle/hit projection must use the shared sounded pitch.
    const auto at=64*mrs::ppq;
    const auto riff=d.app.create_midi_clip(plainTrack,at,mrs::ppq);
    mrs::MidiNote root{mrs::new_id(),0,mrs::ppq/2,48,90,0};
    d.app.set_midi_notes(riff,{root});
    const auto targetChord=d.app.add_chord("Dm",at,at+mrs::ppq);
    bassClipPanel.activate(riff);
    d.app.set_riff_source_chords(riff,{{0,mrs::ppq,"C",mrs::parse_chord_harmony("C")}});
    bassClipPanel.roll.sync();bassClipPanel.syncToolbarPreferences();
    check(bassClipPanel.sourceChordsVisible()&&bassClipPanel.musicalLanes.getHeight()>=18,"Manual source chord shows on ordinary track");
    const auto originalY=bassClipPanel.roll.noteRect(root).getY();
    d.activateClip(riff);
    const auto markedProject=d.project();
    const auto& markedClip=*std::ranges::find(markedProject->clips,riff,&mrs::Clip::id);
    const juce::Rectangle<float> testBounds{100.f,50.f,200.f,80.f};
    const auto badge=d.arrangement->riffAdaptBadge(*markedProject,markedClip,testBounds);
    check(!badge.isEmpty()&&badge.getX()>testBounds.getX()+7.f&&badge.getY()==testBounds.getY()+22.f,"Riff Adapt below title outside trim");
    const auto compact=testBounds.withSizeKeepingCentre(48.f,38.f);
    const auto compactRiff=d.arrangement->riffAdaptBadge(*markedProject,markedClip,compact);
    const auto automation=d.arrangement->automationBadge(*markedProject,markedClip,compact);
    check(compactRiff.getWidth()==14.f&&automation.getWidth()==14.f&&compactRiff.getY()==automation.getY()&&
          compactRiff.getRight()<automation.getX()&&compact.contains(compactRiff)&&compact.contains(automation),"compact MIDI badges share one row");
    check(d.keyPressed(juce::KeyPress('G',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0)),"Ctrl+G toggles selected clip");
    bassClipPanel.roll.sync();
    check(bassClipPanel.roll.displayedPitch(root)==50&&bassClipPanel.roll.noteRect(root).getY()==originalY-2*bassClipPanel.roll.rowHeight,"Visual adaptation follows sounded pitch without modifying source");
    check(bassClipPanel.roll.notes.front().pitch==48,"Riff projection never mutates the authored note");
    const auto projectAfter=d.project();
    const auto target=*std::ranges::find(projectAfter->chords,targetChord,&mrs::Chord::id);
    auto changedChord=target;changedChord.symbol="Em";changedChord.harmony=mrs::parse_chord_harmony("Em");
    d.app.update_chord(target,changedChord);bassClipPanel.roll.sync();
    check(bassClipPanel.roll.displayedPitch(root)==52&&bassClipPanel.roll.noteRect(root).getY()==originalY-4*bassClipPanel.roll.rowHeight,"Projected notes refresh after independent Chord Track edit");
    check(bassClipPanel.roll.keyPressed(juce::KeyPress('G',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0)),"Ctrl+G also toggles from Piano Roll");
    bassClipPanel.roll.sync();
    check(bassClipPanel.roll.noteRect(root).getY()==originalY,"Riff OFF returns the source note row");

}

// Note grid: complete value list, swing displacement, palette hit testing and
// the shared piano roll / drum grid projection of the chosen grid.
void noteGridChecks(MidiClipPanel& editor,Desktop& d){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    auto& roll=editor.roll;
    auto mouse=[](juce::Component& c,juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&c,&c,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
    const NoteGridSpec defaultGrid,tripletEighth{8,0,NoteGridSpec::Shape::triplet},swingEighth{8,60,NoteGridSpec::Shape::swing};
    const NoteGridSpec septupletEighth{8,0,NoteGridSpec::Shape::septuplet},lastGrid{16,100,NoteGridSpec::Shape::swing};
    for(const auto& chosenSpec:{defaultGrid,tripletEighth,swingEighth,septupletEighth,lastGrid}){
        for(const auto scale:{24.,40.,96.,384.}){
            const auto effective=visibleNoteGrid(chosenSpec,scale);
            check(effective.divisor<=chosenSpec.divisor&&effective.shape==chosenSpec.shape&&effective.swing==chosenSpec.swing,"adaptive display preserves explicit note shape and swing");
            std::vector<mrs::Tick> lines;
            visitNoteGrid(effective,0,16*mrs::ppq,[&](auto tick){lines.push_back(tick);});
            for(mrs::Tick tick=0;tick<15*mrs::ppq;tick+=137)
                check(std::ranges::find(lines,effective.snap(tick))!=lines.end(),"adaptive MIDI Snap lands on a visible line");
        }
    }
    check(visibleNoteGrid(defaultGrid,24.).divisor==8&&visibleNoteGrid(defaultGrid,40.)==defaultGrid,"sixteenth lines reappear with their Snap step");
    const auto& choices=noteGridChoices();
    check(choices.size()==27&&choices.front().divisor==1&&choices.back()==lastGrid,"note grid lists every size including swing");
    check(NoteGridSpec{16,0,NoteGridSpec::Shape::straight}.snap(mrs::ppq/4-30)==mrs::ppq/4,"straight grid snaps to the nearest sixteenth");
    check(tripletEighth.position(3)==mrs::ppq&&tripletEighth.snap(mrs::ppq-40)==mrs::ppq,"triplet grid keeps three lines per quarter");
    check(swingEighth.position(1)==mrs::ppq/2+96&&swingEighth.snap(swingEighth.position(1)+20)==swingEighth.position(1),"swing displaces the weak eighth and snaps to it");
    check(swingEighth.position(-1)==-mrs::ppq/2+96&&swingEighth.snap(-300)==swingEighth.position(-1),"negative drag deltas continue the same grid pattern");
    check(septupletEighth.position(7)==4*mrs::ppq,"7:8 septuplet returns to the shared PPQ boundary");
    check(swingEighth.snap(swingEighth.position(501)+20)==swingEighth.position(501),"swing snap remains aligned late in the song");
    check(canonicalNoteGrid({16,37,NoteGridSpec::Shape::swing}).swing==37,"exact swing percentage is retained");
    {
        mrs::TimeMap meter;meter.meters={{1,4,4},{3,6,8},{5,3,4}};
        const mrs::Timeline time(meter,48000);
        const auto step=mrs::ppq/4,offset=mrs::Tick{37};
        check(nextNoteGridDelta(defaultGrid,mrs::ppq+offset)==step,"single duplicate keeps offset at next sixteenth");
        check(nextNoteGridDelta(swingEighth,swingEighth.position(1)+offset)==swingEighth.position(2)-swingEighth.position(1),"swing duplicate follows displaced lines");
        check(musicalDuplicateDelta(time,offset,offset+step,1,step)==step,"single D uses visible grid");
        check(musicalDuplicateDelta(time,offset,offset+step,2,step)==mrs::ppq,"short group repeats after quarter");
        check(musicalDuplicateDelta(time,offset,offset+mrs::ppq+1,2,step)==2*mrs::ppq,"group repeats after half bar");
        check(musicalDuplicateDelta(time,offset,offset+3*mrs::ppq,2,step)==4*mrs::ppq,"three-quarter span repeats after whole bar");
        check(musicalDuplicateDelta(time,8*mrs::ppq+offset,8*mrs::ppq+offset+2*mrs::ppq,2,step)==3*mrs::ppq,"group respects 6/8 measure");
        check(musicalDuplicateDelta(time,4*mrs::ppq+offset,11*mrs::ppq+offset,2,step)==7*mrs::ppq,"multibar repetition follows actual meter change");
        check(musicalDuplicateDelta(time,offset,offset+mrs::ppq,1,step,true)==mrs::ppq,"long single clip never overlaps itself");
        check(nextArrangerGridDelta(meter,mrs::ppq+offset,step)==step,"arranger same sixteenth step");
    }

    {
        mrs::MidiClip clip;clip.start=mrs::ppq+30;clip.source_offset=120;clip.length=4*mrs::ppq;
        mrs::MidiNote a;a.id=mrs::new_id();a.start=350;a.length=100;a.pitch=64;a.velocity=73;a.channel=3;
        mrs::MidiNote b=a;b.id=mrs::new_id();b.start=700;
        clip.notes={a,b};const std::set<std::string> selected{a.id.value};
        const auto full=quantizeSelectedNotes(clip,selected,defaultGrid,{});
        auto expected=a;expected.start=330;
        check(full[0]==expected&&full[1]==b,"quantize selected start in project ticks preserves duration and metadata");
        expected.start=340;
        check(quantizeSelectedNotes(clip,selected,defaultGrid,{50,0,100})[0]==expected,"half strength moves halfway");
        check(quantizeSelectedNotes(clip,selected,defaultGrid,{100,0,10})==clip.notes,"range excludes distant start");
        check(quantizeSelectedNotes(clip,{},defaultGrid,{})==clip.notes,"empty selection is a no-op");
        check(quantizeSelectedNotes(clip,selected,defaultGrid,{0,0,100})==clip.notes,"zero strength is a no-op");
        expected.start=330;expected.length=1;
        check(quantizeSelectedNotes(clip,selected,defaultGrid,{100,100,100})[0]==expected,"end quantize never creates a zero-length note");
        auto edge=clip;edge.notes[0].start=edge.source_offset+edge.length-100;
        const auto bounded=quantizeSelectedNotes(edge,selected,defaultGrid,{});
        check(bounded[0].start+bounded[0].length<=edge.source_offset+edge.length&&bounded[0].length==100,"start quantize stays inside clip");
    }
    NoteGridSpec chosen;bool chosenSnap=true;NoteGridMenu palette{defaultGrid,true};
    palette.choose=[&](const NoteGridSpec& spec,bool snap){chosen=spec;chosenSnap=snap;};
    palette.mouseDown(mouse(palette,{90.f,72.f},juce::ModifierKeys::leftButtonModifier));
    check(chosen==tripletEighth&&chosenSnap,"grid palette selects the triplet eighth cell");
    palette.mouseDown(mouse(palette,{202.f,203.f},juce::ModifierKeys::leftButtonModifier));
    check(!chosenSnap&&chosen==defaultGrid,"grid palette turns snap off from the footer");
    check(editor.noteGrid.getComponentID()=="piano-note-grid"&&editor.noteGrid.getBounds().getRight()<=editor.getWidth()&&
          editor.noteGrid.getBounds().getY()<PianoRoll::ruler+8,"grid menu button sits on the piano roll top toolbar");
    editor.applyNoteGrid(tripletEighth,true);
    check(roll.gridSpec==tripletEighth&&roll.snapGrid&&roll.grid==mrs::ppq/3&&d.app.midi_quantize_preferences().divisor==8&&d.app.midi_quantize_preferences().shape==1,"grid selection drives the piano roll and settings");
    // Painted lines follow the same grid: the triplet line is only inked when selected.
    const auto gridPixels=[&](mrs::Tick tick){
        const int x=roll.railWidth()+static_cast<int>(static_cast<double>(tick)/mrs::ppq*roll.beatWidth);
        const auto image=roll.createComponentSnapshot({x-2,static_cast<int>(PianoRoll::ruler+roll.rowHeight)+6,5,1},true,1.f,juce::SoftwareImageType{});
        juce::Array<juce::uint32> values;for(int i=0;i<5;++i)values.add(image.getPixelAt(i,0).getARGB());
        return values;
    };
    const auto tripletLine=gridPixels(tripletEighth.position(1));
    editor.applyNoteGrid(defaultGrid,true);
    const auto sixteenthLine=gridPixels(tripletEighth.position(1));
    check(tripletLine!=sixteenthLine,"piano roll grid lines follow the selected note grid");
    editor.applyNoteGrid(defaultGrid,false);
    check(!roll.snapGrid&&roll.grid==mrs::ppq/4&&!d.app.midi_quantize_preferences().snap,"snap off keeps the nominal step in ticks");
    const auto settings=d.app.midi_quantize_preferences();
    check(settings.divisor==16&&settings.shape==0&&settings.swing==0&&!settings.snap,"note grid is stored on the active project");
    const auto document=mrs::persistence::decode_project(mrs::persistence::encode(d.app.snapshot()));
    check(std::any_of(document.extensions.begin(),document.extensions.end(),[](const auto& e){return e.tag=="MQTZ"&&e.bytes=="1 16 0 0 100 0 100 0";}),"project quantize settings survive archive round trip");
    const bool oldPanel=d.view.midiQuantizeOpen;editor.quantizeButton.onClick();
    check(editor.quantizePanel.isVisible()==!oldPanel&&ViewSettings::decode(d.view.encode()).midiQuantizeOpen==!oldPanel,"quantize panel visibility persists");
    editor.quantizeButton.onClick();
    const auto preLayout=editor.getBounds();
    editor.setSize(1280,420);
    if(!editor.quantizePanel.isVisible())editor.quantizeButton.onClick();
    check(editor.quantizePanel.getWidth()==448&&editor.quantizePanel.getX()<editor.getWidth()/2&&
          !editor.quantizeDivision.getBounds().intersects(editor.quantizeShape.getBounds()),"quantize choices stay left and do not stretch across the editor");
    editor.quantizeDivision.select(3);
    editor.quantizeShape.select(1);
    check(d.app.midi_quantize_preferences().divisor==8&&d.app.midi_quantize_preferences().shape==1&&
          !editor.quantizeKnobs[0].isEnabled(),"quantize selectors apply eighth triplets and disable swing");
    editor.quantizeShape.select(0);
    editor.quantizeKnobs[0].change(37);
    check(d.app.midi_quantize_preferences().swing==37&&d.app.midi_quantize_preferences().shape==4&&
          editor.quantizeShape.selected()==0,"swing knob retains the straight-family selector");
    editor.quantizeKnobs[1].change(65);
    editor.quantizeKnobs[2].change(20);
    editor.quantizeKnobs[3].change(80);
    const auto rotary=d.app.midi_quantize_preferences();
    check(rotary.start==65&&rotary.end==20&&rotary.range==80&&
          editor.quantizeKnobs[1].slider.getSliderStyle()==juce::Slider::RotaryHorizontalVerticalDrag&&
          !editor.quantizeKnobs[4].isEnabled(),"quantize rotary controls update supported preferences");
    auto& dial=editor.quantizeKnobs[1].slider;
    check(dial.getWidth()>=36&&dial.getHeight()>=36&&
          dial.getBottom()<=editor.quantizeKnobs[1].field.getY(),"quantize dial has room above its value field");
    juce::Image dialImage(juce::Image::ARGB,dial.getWidth(),dial.getHeight(),true);
    {juce::Graphics dialGraphics(dialImage);dial.paintEntireComponent(dialGraphics,false);}
    int visibleBluePixels=0;
    for(int y=0;y<dialImage.getHeight();++y)for(int x=0;x<dialImage.getWidth();++x){
        const auto pixel=dialImage.getPixelAt(x,y);
        if(pixel.getAlpha()>80&&pixel.getBlue()>150&&pixel.getBlue()>pixel.getRed()+60)++visibleBluePixels;
    }
    check(visibleBluePixels>20,"the quantize knob paints a visible MR Pitch-style value arc");
    editor.quantizeKnobs[1].change(100);
    editor.quantizeKnobs[2].change(0);
    editor.quantizeKnobs[3].change(100);
    if(editor.quantizePanel.isVisible()!=oldPanel)editor.quantizeButton.onClick();
    editor.setSize(preLayout.getWidth(),preLayout.getHeight());
    editor.applyNoteGrid(defaultGrid,true);
    check(roll.snapGrid&&d.app.midi_quantize_preferences().snap,"snap stays on after the grid checks");
    editor.gridSnap.onClick();
    check(!roll.snapGrid&&!d.app.midi_quantize_preferences().snap&&!editor.gridSnap.getToggleState()&&editor.noteGrid.spec()==defaultGrid,"direct Snap button disables the existing grid without changing resolution");
    editor.gridSnap.onClick();
    check(roll.snapGrid&&editor.gridSnap.getToggleState(),"direct Snap button restores snapping");
    const auto previousResume=d.view.midiResumePlayback;
    editor.playheadMode.onClick();
    check(d.view.midiResumePlayback!=previousResume&&editor.playheadMode.getToggleState()==d.view.midiResumePlayback&&ViewSettings::decode(d.view.encode()).midiResumePlayback==d.view.midiResumePlayback,"playback mode toggle and persisted setting");
    editor.playheadMode.onClick();
    const auto originalSize=editor.getBounds();
    editor.setSize(720,300);
    check(editor.gridSnap.getWidth()>0&&editor.playheadMode.getWidth()>0&&editor.follow.getRight()<=editor.getWidth()&&!editor.gridSnap.getBounds().intersects(editor.noteGrid.getBounds())&&!editor.playheadMode.getBounds().intersects(editor.noteColors.getBounds()),"MIDI toolbar controls fit the small editor");
    editor.setSize(originalSize.getWidth(),originalSize.getHeight());
}
void midiEditorWorkflowSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project(48000);d.app.disconnect();
    const auto track=d.app.add_instrument_track("Main MIDI");
    const auto id=d.app.create_midi_clip(track,0,16*mrs::ppq);
    mrs::MidiNote n;n.id=mrs::new_id();n.start=2*mrs::ppq;n.length=mrs::ppq;n.pitch=60;n.velocity=90;
    d.app.set_midi_notes(id,{n});
    MidiClipPanel editor(d,id);editor.setSize(1000,800);editor.setVisible(true);
    const auto railHeader=editor.viewport.getBounds().withWidth(editor.roll.railWidth()).withHeight(PianoRoll::ruler);
    check(editor.prelisten.getParentComponent()==&editor.sideBody&&editor.sideBody.getLocalBounds().contains(editor.prelisten.getBounds())&&
          editor.prelistenBase.getSelectedId()==32&&!editor.prelisten.getBounds().intersects(editor.prelistenBase.getBounds()),"Pre-listen sidebar");
    check(railHeader.contains(editor.clipArranger.getBounds())&&railHeader.contains(editor.harmonyGuide.getBounds())&&
          editor.getComponentAt(editor.harmonyGuide.getBounds().getCentre())==&editor.harmonyGuide,
          "#572 arranger and Harmony Colors belong to the ruler header above the keys");
    const auto secondTrack=d.app.add_instrument_track("Second MIDI");
    const auto thirdTrack=d.app.add_instrument_track("Third MIDI");
    const auto second=d.app.create_midi_clip(secondTrack,0,16*mrs::ppq);
    const auto third=d.app.create_midi_clip(thirdTrack,4*mrs::ppq,16*mrs::ppq);
    auto guide=n;guide.id=mrs::new_id();
    d.app.set_midi_notes(second,{guide});d.app.set_track_midi_drum_mode(secondTrack,true);
    guide.id=mrs::new_id();d.app.set_midi_notes(third,{guide});
    check(editor.trackPicker.getBottom()<=editor.sideViewport.getY()&&
          editor.trackArm.getY()>=editor.sideViewport.getBottom(),"#572 sidebar picker/footer are fixed outside the scroll view");
    check(editor.trackInstrument.isVisible()&&!editor.trackInstrument.isEnabled(),
          "Sidebar piano is initially visible but disabled on an empty instrument track");
    check(editor.trackInstrument.getRight()<editor.trackPicker.getX()&&
          editor.trackPicker.getRight()<=editor.sideViewport.getRight(),
          "Sidebar piano and track selector both fit in the editor sidebar");
    editor.roll.setGhostTrack(secondTrack,true);editor.roll.setGhostTrack(thirdTrack,true);
    check(editor.roll.ghostClips.size()==2&&editor.roll.contextClips.size()==1,"#572 ghost clips stay outside the editable note source");
    const auto& ghost=editor.roll.ghostClips.front();
    const auto rect=editor.roll.ghostRect(ghost.midi->notes.front(),*ghost.midi,true);
    check(editor.roll.ghostIsDrum(ghost)&&!editor.roll.drums&&std::abs(rect.getWidth()-rect.getHeight())<.01f&&
          std::abs(rect.getCentreX()-editor.roll.timelineX(ghost.midi->start+ghost.midi->notes.front().start-ghost.midi->source_offset))<.01f,
          "#572 Drum Grid ghost uses a drum hit at its real onset in a Piano Roll");
    editor.roll.selectVisible();
    check(!editor.roll.selected.contains(guide.id.value),"#572 Select All excludes ghost notes");
    editor.viewport.setViewPosition(160,0);const auto horizontal=editor.viewport.getViewPositionX();
    editor.switchEditorTrack(secondTrack,0);
    check(editor.id==second&&editor.roll.drums&&editor.roll.trackId()==secondTrack&&editor.viewport.getViewPositionX()==horizontal&&
          editor.roll.ghostClips.size()==1,"#572 switch retargets the editor without losing the timeline position or other ghosts");
    editor.trackMute.onClick();editor.trackSolo.onClick();editor.trackArm.onClick();
    const auto mixed=d.project();const auto mixedTrack=std::ranges::find(mixed->tracks,secondTrack,&mrs::Track::id);
    check(mixedTrack!=mixed->tracks.end()&&mixedTrack->mix.mute&&mixedTrack->mix.solo&&d.app.track_armed(secondTrack),
          "#572 mixer shortcuts target the active MIDI track");
    editor.switchEditorTrack(thirdTrack,0);
    check(editor.id.value.empty()&&editor.roll.trackId()==thirdTrack&&editor.roll.notes.empty()&&editor.roll.contextClips.empty()&&
          !editor.controllers.isEnabled()&&editor.viewport.getViewPositionX()==horizontal,"#572 an empty track position stays empty without a viewport jump");
    editor.switchEditorTrack(track,0);
    check(editor.id==id&&!editor.roll.drums&&editor.roll.ghostClips.size()==2,"#572 track switching restores its own mode and retains multiple ghost overlays");
    editor.roll.setGhostTrack(thirdTrack,false);
    MidiClipPanel::TrackPickerRow row("Active track",true,false,[&](bool show){editor.roll.setGhostTrack(track,show);});
    check(row.showGhost.isEnabled(),"#444 active track's overlay checkbox stays available");
    row.showGhost.setToggleState(true,juce::sendNotificationSync);
    const auto now=juce::Time::getCurrentTime();
    const auto point=juce::Point<float>{10.f,10.f};
    auto& picker=editor.trackPicker;
    const juce::MouseEvent wheelEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
        juce::ModifierKeys{},1.f,0.f,0.f,0.f,0.f,&picker,&picker,now,point,now,0,false);
    auto scroll=[&](float delta){juce::MouseWheelDetails wheel{};wheel.deltaY=delta;picker.mouseWheelMove(wheelEvent,wheel);};
    scroll(-1.f);
    check(editor.id==second&&editor.roll.drums&&editor.viewport.getViewPositionX()==horizontal,
          "#444 wheel selects the next track without moving the editor timeline");
    scroll(-1.f);
    check(editor.id.value.empty()&&editor.roll.trackId()==thirdTrack,
          "#444 wheel visits unchecked tracks and preserves a gap at the playhead");
    check(editor.roll.ghostTrackEnabled(track)&&editor.roll.ghostTrackEnabled(secondTrack)&&!editor.roll.ghostTrackEnabled(thirdTrack),
          "#444 wheel does not alter any ghost overlay checkmarks");
    scroll(-1.f);
    check(editor.id==id&&!editor.roll.drums,"#444 wheel wraps through MIDI tracks in list order");
    scroll(+1.f);
    check(editor.roll.trackId()==thirdTrack,"#444 reverse scroll wraps through the same list");
    editor.roll.setGhostTrack(track,false);editor.roll.setGhostTrack(secondTrack,false);
    editor.viewport.setViewPosition(0,0);
}
static void midiGrooveEditSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    constexpr auto grid=mrs::ppq/4;
    constexpr auto bar=4*mrs::ppq;
    auto desktopFixture=std::make_unique<Desktop>(true);auto& d=*desktopFixture;d.app.new_project(48000);d.app.disconnect();
    const auto track=d.app.add_instrument_track("Groove fixture");
    const auto a=d.app.create_midi_clip(track,0,bar),b=d.app.create_midi_clip(track,bar,bar);
    const auto source=d.app.create_midi_clip(track,2*bar,bar);
    const auto note=[](mrs::Tick at,int pitch,int velocity){return mrs::MidiNote{mrs::new_id(),at,24,pitch,velocity,0};};
    const auto a1=note(grid,42,66),a2=note(2*grid,44,55),untouched=note(grid,46,74);
    const auto b1=note(grid,46,72);
    const auto hat1=note(grid+8,42,96);auto hat2=note(grid+12,44,104);hat2.length=40;
    d.app.set_midi_notes(a,{a1,a2,untouched});d.app.set_midi_notes(b,{b1});d.app.set_midi_notes(source,{hat1,hat2});
    const auto findNote=[](const mrs::Project& p,const mrs::Id& id,const mrs::Id& noteId){
        const auto clip=std::ranges::find(p.clips,id,&mrs::Clip::id);
        if(clip==p.clips.end()||!clip->midi)throw std::runtime_error("MIDI Groove fixture: clip missing");
        const auto at=std::ranges::find(clip->midi->notes,noteId,&mrs::MidiNote::id);
        if(at==clip->midi->notes.end())throw std::runtime_error("MIDI Groove fixture: note missing");
        return *at;
    };
    auto rollFixture=std::make_unique<PianoRoll>(d,source);auto& roll=*rollFixture;
    roll.selected={hat1.id.value,hat2.id.value};
    const auto captured=roll.captureGroove("Hi-hat",grid,16);
    check(captured&&captured->steps[0].timing==2&&captured->steps[0].velocity==100&&captured->steps[0].duration==32,
          "MIDI Groove captures mixed hi-hat pitches and average step timing/velocity");
    check(captured->sourceMeter==midi_groove::Meter{4,4},"#444 capture records the actual source meter");
    const auto before=*d.project();
    roll.activate(a);
    check(!roll.applyGroove(*captured,true,true)&&*d.project()==before,"MIDI Groove ignores empty selections");
    roll.selected={a1.id.value,a2.id.value,b1.id.value};
    const auto revision=d.app.services().projects->state().revision;
    check(roll.applyGroove(*captured,true,true,true),"MIDI Groove applies all three parameters from the first selected onset");
    const auto after=*d.project();
    auto expected=a1;expected.start+=2;expected.velocity=100;expected.length=32;
    auto expectedB=b1;expectedB.start+=2;expectedB.velocity=100;expectedB.length=32;
    check(findNote(after,a,a1.id)==expected&&findNote(after,b,b1.id)==expectedB&&
          findNote(after,a,a2.id)==a2&&findNote(after,a,untouched.id)==untouched&&findNote(after,source,hat1.id)==hat1,
          "MIDI Groove preserves pitches, missing steps, non-selected notes and source");
    check(d.app.services().projects->state().revision==revision+1&&d.app.undo()&&*d.project()==before,
          "MIDI Groove uses one Undo for multiple clips");
    check(d.app.redo()&&*d.project()==after,"MIDI Groove Redo restores both clips");
    const auto reopened=mrs::persistence::decode_project(mrs::persistence::encode(d.app.snapshot())).project;
    check(findNote(reopened,a,a1.id)==expected&&findNote(reopened,b,b1.id)==expectedB,
          "MIDI Groove note edits survive Save/Open");
    check(d.app.undo(),"Restore groove fixtures");
    roll.sync();roll.setDrums(true);roll.selected={a1.id.value};
    check(roll.applyGroove(*captured,true,false),"Drum Grid accepts Timing-only");
    expected=a1;expected.start+=2;
    check(findNote(*d.project(),a,a1.id)==expected&&d.app.undo(),"Timing-only does not alter velocity");
    auto manual=midi_groove::Groove{"Accents",grid,std::vector<midi_groove::Step>(16)};
    manual.steps[0].velocity=110;
    manual.steps[0].duration=48;
    roll.sync();roll.selected={a1.id.value,a2.id.value};
    check(!roll.applyGroove(manual,false,false)&&*d.project()==before,"No enabled Groove parameters is a no-op");
    check(roll.applyGroove(manual,false,true),"Drum Grid applies a manually authored Velocity-only template");
    expected=a1;expected.velocity=110;
    check(findNote(*d.project(),a,a1.id)==expected&&findNote(*d.project(),a,a2.id)==a2,
          "Manual accents leave timing and unmatched notes intact");
    check(d.app.undo(),"Undo isolated Groove velocity");
    roll.sync();roll.selected={a1.id.value,a2.id.value};
    check(roll.applyGroove(manual,false,false,true),"Drum Grid accepts End Note alone");
    expected=a1;expected.length=48;
    check(findNote(*d.project(),a,a1.id)==expected&&findNote(*d.project(),a,a2.id)==a2,
          "End Note changes only duration and only at populated steps");
}
void midiGrooveUiSmoke();
static void harmonyGuideRowsSmoke(){
    const auto check=[](bool ok,const char* why){if(!ok)throw std::runtime_error(why);};
    Desktop d(true);d.app.new_project();d.app.disconnect();
    const auto track=d.app.add_instrument_track("Harmony guide");
    const auto clip=d.app.create_midi_clip(track,0,4*mrs::ppq);
    d.app.add_chord("C#7",0,mrs::ppq);
    d.app.add_chord("F#m7",mrs::ppq,2*mrs::ppq);
    d.app.add_chord("Bm7",3*mrs::ppq,4*mrs::ppq);
    d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);
    PianoRoll roll(d,clip);
    const auto before=*d.project();
    const auto render=[&](bool enabled){
        d.view.midiShowHarmonyGuide=enabled;
        juce::Image image(juce::Image::ARGB,450,2400,true,juce::SoftwareImageType{});
        juce::Graphics graphics(image);roll.paint(graphics);return image;
    };
    const auto off=render(false),on=render(true);
    const auto pixel=[&](const juce::Image& image,int beat,int pitch){
        return image.getPixelAt(roll.railWidth()+static_cast<int>(beat*roll.beatWidth)+17,
                               PianoRoll::ruler+static_cast<int>((127-pitch+.5f)*roll.rowHeight));
    };
    check(pixel(off,1,68)==juce::Colour(0xff25292e),"Guide Off: physical G sharp is dark");
    check(pixel(on,1,68)==juce::Colour(0xff30363c),"F sharp minor: second G sharp has a light lane");
    check(pixel(on,1,67)==juce::Colour(0xff25292e),"F sharp minor: chromatic G has a dark lane");
    check(pixel(on,3,68)==pixel(off,3,68),"B minor: chromatic G sharp remains dark");
    check(pixel(on,0,62)==juce::Colour(0xff30363c)&&pixel(on,0,63)==juce::Colour(0xff25292e),
          "C sharp dominant before minor target uses its resolved second");
    for(int pitch=0;pitch<128;++pitch){
        const int y=PianoRoll::ruler+static_cast<int>((127-pitch+.5f)*roll.rowHeight);
        check(pixel(on,2,pitch)==pixel(off,2,pitch),"No harmony shading in the gap");
        check(on.getPixelAt(10,y)==off.getPixelAt(10,y),"Keyboard remains physical");
    }
    check(*d.project()==before,"Harmony guide does not change model or MIDI");
    d.view.midiShowHarmonyGuide=false;
}
void noteGridSmoke(){
    // Complex JUCE fixtures contain many controls. Keep the fixture objects off
    // the Windows test process stack; report the last completed stage on a crash.
    const auto progressFile=juce::File::getCurrentWorkingDirectory().getChildFile("note-grid-failure.txt");
    const auto stage=[&](const char* description){progressFile.replaceWithText(description);};
    stage("note grid: begin duplicate fixture");
    {
        auto desktopFixture=std::make_unique<Desktop>(true);auto& d=*desktopFixture;d.app.new_project();d.app.disconnect();
        const auto track=d.app.add_instrument_track("Musical duplicate");
        const auto id=d.app.create_midi_clip(track,0,8*mrs::ppq);
        const mrs::MidiNote a{mrs::new_id(),37,100,60,74,0},b{mrs::new_id(),mrs::ppq+37,100,62,81,0};
        d.app.set_midi_notes(id,{a,b});d.refresh(true);
        stage("note grid: duplicate fixture editor construction");
        auto editorFixture=std::make_unique<MidiClipPanel>(d,id);auto& editor=*editorFixture;editor.setSize(1500,680);
        stage("note grid: configure duplicate grid");
        editor.roll.beatWidth=96;editor.applyNoteGrid(NoteGridSpec{},true);
        editor.roll.sync();editor.roll.selected={a.id.value};
        const auto before=d.project();
        stage("note grid: duplicate single note");
        editor.roll.keyPressed(juce::KeyPress('D'));
        const auto expected=a.start+mrs::ppq/4;
        auto getNotes=[&]{const auto p=d.project();const auto at=std::ranges::find(p->clips,id,&mrs::Clip::id);if(at==p->clips.end()||!at->midi)throw std::runtime_error("Missing duplicate fixture clip");return at->midi->notes;};
        auto notes=getNotes();
        auto copied=std::ranges::find(notes,expected,&mrs::MidiNote::start);
        if(notes.size()!=3||copied==notes.end()||copied->velocity!=a.velocity||copied->length!=a.length||copied->id==a.id)
            throw std::runtime_error("D duplicate single note preserves its offset and metadata");
        if(!d.app.undo()||*d.project()!=*before)throw std::runtime_error("D single undo");
        stage("note grid: duplicate note group");
        editor.roll.sync();editor.roll.selected={a.id.value,b.id.value};editor.roll.keyPressed(juce::KeyPress('D'));notes=getNotes();
        if(notes.size()!=4||std::ranges::find(notes,a.start+2*mrs::ppq,&mrs::MidiNote::start)==notes.end()||
           std::ranges::find(notes,b.start+2*mrs::ppq,&mrs::MidiNote::start)==notes.end())
            throw std::runtime_error("D duplicate group uses half-bar period");
        if(!d.app.undo()||*d.project()!=*before)throw std::runtime_error("D group undo");
        stage("note grid: duplicate arranger clip group");
        const auto clipsTrack=d.app.add_instrument_track("Duplicate clips");
        const auto firstClip=d.app.create_midi_clip(clipsTrack,37,mrs::ppq/2);
        const auto secondClip=d.app.create_midi_clip(clipsTrack,mrs::ppq+37,mrs::ppq/2);
        d.refresh(true);d.arrangement->pixelsPerSecond=192;
        d.activateClip(firstClip);d.selectedClips={firstClip.value,secondClip.value};
        const auto clipBefore=d.project();d.action(45);
        const auto clipAfter=d.project();
        if(clipAfter->clips.size()!=clipBefore->clips.size()+2||d.selectedClips.size()!=2)
            throw std::runtime_error("D arranger duplicates whole selected group and selects copies");
        for(const auto start:{2*mrs::ppq+37,3*mrs::ppq+37})
            if(std::ranges::none_of(clipAfter->clips,[&](const auto& c){return c.track==clipsTrack&&c.midi&&c.midi->start==start&&d.selectedClips.contains(c.id.value);}))
                throw std::runtime_error("D arranger group preserves offset");
        if(!d.app.undo()||*d.project()!=*clipBefore)throw std::runtime_error("D arranger group undo");
    }
    stage("note grid: harmony guide");harmonyGuideRowsSmoke();
    stage("note grid: controller and lane scroll");controllerScrollSmoke();
    stage("note grid: MIDI editor workflow");midiEditorWorkflowSmoke();
    stage("note grid: MIDI groove model");midiGrooveEditSmoke();
    stage("note grid: MIDI groove UI");midiGrooveUiSmoke();
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    {
        auto desktopFixture=std::make_unique<Desktop>(true);auto& d=*desktopFixture;d.app.new_project();d.app.disconnect();
        stage("note grid: articulation velocity");
        const auto track=d.app.add_instrument_track("Articulation velocity"),id=d.app.create_midi_clip(track,0,8*mrs::ppq);
        mrs::ArticulationMap map{"Velocity map","mute",10,30,{{"mute","Palm Mute",0x58aaca,26,100,-1,true}}};
        d.app.set_articulation_map(track,map);
        d.app.set_articulations(id,{{0,mrs::ppq,"mute",0},{0,mrs::ppq/2,"mute",1}},2);
        auto editorFixture=std::make_unique<MidiClipPanel>(d,id);auto& editor=*editorFixture;editor.setSize(1500,680);
        auto gesture=[&](ArticulationLane& lane,int beat,int row,int velocityDelta){
            const int modifiers=juce::ModifierKeys::leftButtonModifier|
                (velocityDelta?(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier):0);
            const auto start=juce::Point<float>{static_cast<float>(lane.timelineX(beat*mrs::ppq)+(velocityDelta?12:0)),40.f+24.f*row};
            auto pointer=[&](juce::Point<float> pt,bool dragging){
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(modifiers),
                    1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),start,juce::Time::getCurrentTime(),1,dragging);
            };
            lane.mouseDown(pointer(start,false));
            if(velocityDelta)lane.mouseDrag(pointer(start.translated(0.f,static_cast<float>(velocityDelta)),true));
            lane.mouseUp(pointer(start,velocityDelta!=0));
        };
        auto eventAt=[&](int beat,int row){
            const auto p=d.project();
            const auto& events=std::ranges::find(p->clips,id,&mrs::Clip::id)->midi->articulations;
            const auto it=std::ranges::find_if(events,[&](const auto& ev){return ev.start==beat*mrs::ppq&&ev.lane==row;});
            if(it==events.end())throw std::runtime_error("Missing repeated articulation");
            return *it;
        };
        auto& lane=editor.artLane;
        gesture(lane,0,0,30);gesture(lane,0,1,60);
        check(eventAt(0,0).velocity==70&&eventAt(0,1).velocity==40,"Edit Momentary velocity independently on both lanes");
        gesture(lane,2,0,0);gesture(lane,2,1,0);
        check(eventAt(2,0).velocity==70&&eventAt(2,0).length==mrs::ppq&&
              eventAt(2,1).velocity==40&&eventAt(2,1).length==mrs::ppq/2,
              "LMB repeats each lane's own velocity and duration for the same articulation");
        // Recreate the editor from committed data; no ephemeral state needed to
        // seed the last articulation of each lane when the panel reopens.
        auto reopenedFixture=std::make_unique<MidiClipPanel>(d,id);auto& reopened=*reopenedFixture;reopened.setSize(1500,680);
        gesture(reopened.artLane,4,0,0);gesture(reopened.artLane,4,1,0);
        check(eventAt(4,0).velocity==70&&eventAt(4,1).velocity==40,"Repeat velocity after editor reopen");
        auto& reopenedLane=reopened.artLane;
        juce::PopupMenu popup;
        auto resetVelocity=reopenedLane.laneMenu(popup,eventAt(4,1),{});
        check(bool(resetVelocity),"Velocity reset menu");resetVelocity(1001);
        gesture(reopenedLane,6,1,0);gesture(reopenedLane,6,0,0);
        check(eventAt(4,1).velocity==0&&eventAt(6,1).velocity==0&&eventAt(6,0).velocity==70,
              "Reset follows map velocity for only the edited lane");
    }
    {
        auto desktopFixture=std::make_unique<Desktop>(true);auto& d=*desktopFixture;d.app.new_project();d.app.disconnect();
        stage("note grid: articulation group drag");
        const auto track=d.app.add_instrument_track("Articulation group drag");
        const auto left=d.app.create_midi_clip(track,0,4*mrs::ppq),right=d.app.create_midi_clip(track,4*mrs::ppq,4*mrs::ppq);
        mrs::ArticulationMap map{"Group map","mute",10,30,{{"mute","Palm Mute",0x58aaca,26,100,-1,true}}};
        d.app.set_articulation_map(track,map);
        const mrs::ArticulationEvent first{0,mrs::ppq/2,"mute",0,70},second{mrs::ppq,mrs::ppq/4,"mute",1,40},obstacle{mrs::ppq,mrs::ppq/4,"mute",1,90};
        d.app.set_articulations(left,{first,second},2);d.app.set_articulations(right,{obstacle},2);
        auto editorFixture=std::make_unique<MidiClipPanel>(d,left);auto& editor=*editorFixture;editor.setSize(1500,680);editor.roll.snapGrid=true;
        auto& lane=editor.artLane;
        auto pointer=[&](juce::Point<float> pt,juce::Point<float> start,int flags,bool moving){
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,
                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier|flags),1,0,0,0,0,&lane,&lane,
                juce::Time::getCurrentTime(),start,juce::Time::getCurrentTime(),1,moving);
        };
        auto events=[&](const mrs::Id& id){const auto p=d.project();return std::ranges::find(p->clips,id,&mrs::Clip::id)->midi->articulations;};
        const auto baseline=d.project();
        auto selectGroup=[&]{
            const auto start=juce::Point<float>{static_cast<float>(lane.timelineX(2*mrs::ppq)),64.f};
            const auto end=juce::Point<float>{static_cast<float>(lane.timelineX(0)+1),40.f};
            lane.mouseDown(pointer(start,start,0,false));lane.mouseDrag(pointer(end,start,0,true));lane.mouseUp(pointer(end,start,0,true));
            check(lane.group.size()==2,"Marquee selects both articulation lanes");
        };
        auto moveGroup=[&](int fromTick,int toTick,int offset,int flags,bool valid){
            const auto before=d.project();
            const auto start=juce::Point<float>{static_cast<float>(lane.timelineX(fromTick)+8),40.f};
            const auto end=juce::Point<float>{static_cast<float>(lane.timelineX(toTick)+8+offset),40.f};
            lane.mouseDown(pointer(start,start,flags,false));
            lane.mouseDrag(pointer(end,start,flags,true));
            check(*d.project()==*before&&bool(lane.groupPlan)==valid,"Group drag preview is atomic and non-destructive");
            lane.mouseUp(pointer(end,start,flags,true));
        };
        selectGroup();
        stage("note grid: articulation group context menu");
        const auto rightClick=juce::Point<float>{static_cast<float>(lane.timelineX(0)+8),40.f};
        lane.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),rightClick,
            juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier),1,0,0,0,0,&lane,&lane,
            juce::Time::getCurrentTime(),rightClick,juce::Time::getCurrentTime(),1,false));
        check(lane.group.size()==2&&!lane.selection,"Right click selected articulation preserves the marquee");
        juce::PopupMenu::dismissAllActiveMenus();
        juce::PopupMenu resetMenu;
        auto resetVelocity=lane.laneMenu(resetMenu,first,{});
        check(bool(resetVelocity),"Group Velocity reset menu");resetVelocity(1001);
        auto inheritedFirst=first,inheritedSecond=second;inheritedFirst.velocity=0;inheritedSecond.velocity=0;
        check(events(left)==std::vector{inheritedFirst,inheritedSecond}&&events(right)==std::vector{obstacle}&&
              d.project()->tracks.back().articulations==map,"Group menu resets both Velocities without changing map or unselected events");
        check(d.app.undo()&&*d.project()==*baseline,"One Undo per group Velocity reset");
        editor.roll.sync();selectGroup();moveGroup(0,3*mrs::ppq,0,0,true);
        auto shiftedFirst=first;shiftedFirst.start=3*mrs::ppq;
        auto shiftedSecond=second;shiftedSecond.start=0;
        check(events(left)==std::vector{shiftedFirst}&&events(right)==std::vector{shiftedSecond,obstacle},
              "Drag group across clips with independent lanes, velocities, durations and spacing");
        const auto moved=d.project();
        moveGroup(3*mrs::ppq,4*mrs::ppq,0,0,false);
        check(*d.project()==*moved,"Group collision leaves every original event in place");
        moveGroup(3*mrs::ppq,7*mrs::ppq,0,0,false);
        check(*d.project()==*moved,"Group outside clip is rejected as a whole");
        check(d.app.undo()&&*d.project()==*baseline,"One Undo restores the cross-clip drag");editor.roll.sync();
        selectGroup();moveGroup(0,0,13,juce::ModifierKeys::shiftModifier,true);
        const auto free=events(left);
        check(free.size()==2&&free[0].start>0&&editor.roll.gridSpec.snap(free[0].start)!=free[0].start&&
              free[1].start-free[0].start==mrs::ppq&&free[0].length==first.length&&free[1].velocity==second.velocity,
              "Shift group drag bypasses grid without changing relative timing");
        check(d.app.undo()&&*d.project()==*baseline,"Undo fine group drag");editor.roll.sync();
        selectGroup();moveGroup(0,3*mrs::ppq,0,juce::ModifierKeys::altModifier,true);
        check(events(left)==std::vector{first,second,shiftedFirst}&&events(right)==std::vector{shiftedSecond,obstacle},
              "Alt group drag copies instead of removing originals");
        check(d.app.undo()&&*d.project()==*baseline,"Undo group copy");
    }
    stage("note grid: toolbar, editing and model fixtures");
    // These UI/model fixtures have no transport assertions before the
    // manually pumped ruler clock below. Do not let the background Offline
    // clock race their clip transactions' bounded transport snapshots.
    auto desktopFixture=std::make_unique<Desktop>(true);auto& d=*desktopFixture;d.app.new_project();d.app.disconnect();
    const auto pathFont=HomeDesign::projectPathFont();
    check(pathFont.getTypefaceName()=="Segoe UI"&&pathFont.getHeightInPoints()==11.f,
          "Home uses Segoe UI at the existing 11-point size");
    juce::MenuBarComponent menuBar(&d);
    check(d.theme.getMenuBarFont(menuBar,0,"File")==pathFont,"Studio menu bar uses the Home project-path typeface");
    check(d.theme.getPopupMenuFont()==pathFont,"Studio popup uses the Home project-path typeface");
    Theme themedPopup;themedPopup.applyPreview(DesignTokens::slate());
    check(themedPopup.getPopupMenuFont()==pathFont,"Studio scoped themes use the same popup typeface");
    juce::Image popupImage(juce::Image::ARGB,100,60,true,juce::SoftwareImageType{});
    {juce::Graphics g(popupImage);themedPopup.drawPopupMenuBackground(g,100,60);}
    check(std::abs(popupImage.getPixelAt(50,30).getFloatAlpha()-.95f)<.01f,"Studio popup background is 95 percent opaque");
    check(popupImage.getPixelAt(2,2).getAlpha()==0,"Studio popup has transparent rounded corners");
    check(popupImage.getPixelAt(0,30).getAlpha()==255,"Studio popup keeps a thin opaque outline");
    int itemWidth{},itemHeight{};
    themedPopup.getIdealPopupMenuItemSize("Open project",false,22,itemWidth,itemHeight);
    check(itemWidth>0&&itemHeight==28,"Standard Studio popup rows are 28 logical units tall (#481)");
    themedPopup.getIdealPopupMenuItemSize("Open project",false,36,itemWidth,itemHeight);
    check(itemHeight==36,"Studio popup preserves explicitly taller rows");
    // The new dialog control style is opt-in; previously accepted popup/Live
    // and ordinary Studio controls keep their existing appearance.
    {
        juce::Component dialog;juce::TextButton action("Separate"),ordinary("Separate");juce::ComboBox chooser;
        configureStudioDialogPanel(dialog);dialog.addAndMakeVisible(action);dialog.addAndMakeVisible(chooser);
        configureStudioDialogPrimary(action);
        check(isStudioDialogControl(action)&&!isStudioDialogControl(ordinary),"Dialog styling stays scoped to marked panels");
        check(themedPopup.getTextButtonFont(action,28)==pathFont&&themedPopup.getComboBoxFont(chooser)==pathFont,"Dialog controls share menu typography");
        Theme live(false);check(live.getTextButtonFont(action,28)==live.getTextButtonFont(ordinary,28),"Live ignores Studio dialog control opt-in");
        action.setSize(144,28);juce::Image image(juce::Image::ARGB,144,28,true,juce::SoftwareImageType{});
        {juce::Graphics g(image);themedPopup.drawButtonBackground(g,action,juce::Colour(raised),false,false);}
        check(image.getPixelAt(72,14)==juce::Colour(accent),"Dialog primary action actually paints Slate blue");
    }
    NoteGridMenu gridMenu(NoteGridSpec{},true);
    const auto gridImage=gridMenu.createComponentSnapshot(gridMenu.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
    check(std::abs(gridImage.getPixelAt(4,18).getFloatAlpha()-.95f)<.01f,"Studio note-grid menu uses the same background opacity");
    const Theme liveOwnerMenu(false);
    check(liveOwnerMenu.popupOpacity()==legacyPopupFillAlpha,"Studio popup styling is isolated from the Live owner");
    const auto track=d.app.add_instrument_track("Note grid fixture");
    const auto clip=d.app.create_midi_clip(track,0,16*mrs::ppq);
    auto editorFixture=std::make_unique<MidiClipPanel>(d,clip);auto& editor=*editorFixture;editor.setSize(1000,800);editor.setVisible(true);
    stage("note grid: note grid checks");noteGridChecks(editor,d);
    // Snapping itself follows the chosen grid, including displaced swing lines.
    auto& roll=editor.roll;
    const auto tickX=[&](mrs::Tick tick){
        return editor.viewport.getViewPositionX()+roll.railWidth()+static_cast<float>(tick)/mrs::ppq*roll.beatWidth;
    };
    const auto doubleClick=[&](mrs::Tick tick){
        const auto point=juce::Point<float>{tickX(tick),static_cast<float>(editor.viewport.getViewPositionY()+PianoRoll::ruler)+6.f};
        roll.mouseDoubleClick(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&roll,&roll,
            juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true));
    };
    editor.applyNoteGrid(NoteGridSpec{8,0,NoteGridSpec::Shape::triplet},true);
    doubleClick(2*mrs::ppq+30);
    check(roll.notes.size()==1&&roll.notes.front().start==2*mrs::ppq,"triplet double click snaps the new note to a triplet line");
    d.app.undo();roll.sync();
    const NoteGridSpec swing{8,60,NoteGridSpec::Shape::swing};
    editor.applyNoteGrid(swing,true);
    doubleClick(swing.position(1)+40);
    check(roll.notes.size()==1&&roll.notes.front().start==swing.position(1),"swing double click snaps to the displaced eighth line");
    d.app.undo();roll.sync();
    editor.applyNoteGrid(NoteGridSpec{},true);
    {
        const float oldWidth=roll.beatWidth;roll.beatWidth=96.f;
        const mrs::MidiNote a{mrs::new_id(),mrs::ppq+37,mrs::ppq+24,60,78,0};
        auto b=a;b.id=mrs::new_id();b.start+=333;b.pitch=64;
        d.app.set_midi_notes(clip,{a,b});roll.sync();
        editor.viewport.setViewPosition(0,std::max(0,static_cast<int>(roll.noteRect(a).getY())-100));
        for(int edge:{0,-1,1})for(int mode:{0,1,2}){
            editor.applyNoteGrid(NoteGridSpec{},mode!=2);
            roll.selected={a.id.value,b.id.value};
            const auto r=roll.noteRect(a);
            auto from=r.getCentre();if(edge)from.x=edge<0?r.getX()+1:r.getRight()-1;
            const auto to=from.translated(24,0);
            auto ev=[&](juce::Point<float> pt,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),from,juce::Time::getCurrentTime(),1,true);};
            const int mods=juce::ModifierKeys::leftButtonModifier|(mode==1?juce::ModifierKeys::shiftModifier:0);
            roll.mouseDown(ev(from,mods));roll.mouseDrag(ev(to,mods));roll.mouseUp(ev(to,mods));
            const auto anchor=a.start+(edge>0?a.length:0);
            const auto change=mode?mrs::ppq/4:roll.gridSpec.snap(anchor+mrs::ppq/4)-anchor;
            auto expected=std::vector<mrs::MidiNote>{a,b};
            for(auto& n:expected){if(edge<=0)n.start+=change;n.length+=edge*change;}
            check(roll.notes==expected,"off-grid group drag, trim, Shift and free editing");
            check(d.app.undo(),"Undo off-grid gesture");roll.sync();
        }
        roll.beatWidth=oldWidth;d.app.set_midi_notes(clip,{});roll.sync();editor.applyNoteGrid(NoteGridSpec{},true);
    }
    // Exercise the actual Q command with a disabled Snap switch and one Undo/Redo.
    {
        mrs::MidiNote a;a.id=mrs::new_id();a.start=mrs::ppq+30;a.length=100;a.velocity=72;a.channel=2;
        mrs::MidiNote b=a;b.id=mrs::new_id();b.start=2*mrs::ppq+30;
        d.app.set_midi_notes(clip,{a,b});roll.sync();roll.selected.clear();
        editor.applyNoteGrid(NoteGridSpec{},false);
        const auto rev=d.app.services().projects->state().revision;
        check(roll.keyPressed(juce::KeyPress('Q'))&&d.app.services().projects->state().revision==rev,"Q with no selection creates no command");
        roll.selected={a.id.value};
        check(roll.keyPressed(juce::KeyPress('Q')),"Q is consumed by MIDI editor");
        auto expected=a;expected.start=mrs::ppq;
        check(roll.notes==std::vector<mrs::MidiNote>{expected,b},"Q quantizes only selected note, even with Snap off");
        check(d.app.undo(),"undo quantize");roll.sync();
        check(roll.notes==std::vector<mrs::MidiNote>{a,b},"one Undo restores the note group");
        check(d.app.redo(),"redo quantize");roll.sync();
        check(roll.notes==std::vector<mrs::MidiNote>{expected,b},"Redo restores quantized note IDs and values");
        d.app.set_midi_notes(clip,{});roll.sync();editor.applyNoteGrid(NoteGridSpec{},true);
    }
    // Exercise actual ruler mouse events and transport, not just grid arithmetic.
    struct RulerClock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"MIDI ruler fixture",{}, {"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}
        void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}
        mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };
    d.app.connect(std::make_unique<RulerClock>(),{0,48000,128,{}, {0,1}});
    std::array<float,256> audio{};const auto render=[&]{d.app.engine()->process(nullptr,audio.data(),128);};
    const auto sampleAt=[&](mrs::Tick tick){const auto p=d.project();return mrs::Timeline(p->time,p->sample_rate).to_samples(tick);};
    const auto seekRuler=[&](mrs::Tick raw,mrs::Tick expected){
        const auto before=d.app.services().projects->state().revision;
        const juce::Point<float> point{roll.railWidth()+static_cast<float>(raw)/mrs::ppq*roll.beatWidth,
            static_cast<float>(editor.viewport.getViewPositionY())+8.f};
        const auto event=juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&roll,&roll,
            juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);
        roll.mouseDown(event);render();
        check(d.message.isEmpty()&&d.app.engine()->state().sample==sampleAt(expected),"MIDI ruler seeks to the expected global grid or free position");
        check(d.app.services().projects->state().revision==before,"ruler seek is not a project edit");
    };
    const auto pressSpace=[&]{
        d.spaceKey(false);check(roll.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),"MIDI editor consumes Space");render();
    };
    for(bool drumView:{false,true}){
        editor.setDrumMode(drumView);check(roll.drums==drumView,"ruler fixture editor mode");
        editor.viewport.setViewPosition(0,0);
        editor.applyNoteGrid(NoteGridSpec{},true);
        seekRuler(2*mrs::ppq+80,2*mrs::ppq);
        editor.gridSnap.onClick();seekRuler(2*mrs::ppq+80,2*mrs::ppq+80);
        editor.gridSnap.onClick();
        const NoteGridSpec triplet{8,0,NoteGridSpec::Shape::triplet};
        editor.applyNoteGrid(triplet,true);seekRuler(triplet.position(4)+40,triplet.position(4));
        editor.applyNoteGrid(swing,true);seekRuler(swing.position(1)+40,swing.position(1));
        // A scrolled timeline still uses project ticks, not viewport-relative ticks.
        editor.applyNoteGrid(NoteGridSpec{},true);
        editor.viewport.setViewPosition(100,0);
        seekRuler(4*mrs::ppq+80,4*mrs::ppq);
        editor.viewport.setViewPosition(0,0);
        if(!d.view.midiResumePlayback)editor.playheadMode.onClick();
        seekRuler(2*mrs::ppq+80,2*mrs::ppq);
        pressSpace();check(d.app.engine()->state().playback==mrs::PlaybackState::playing,"MIDI editor starts at snapped position");
        pressSpace();const auto pausedAt=d.app.engine()->state().sample;
        check(d.app.engine()->state().playback==mrs::PlaybackState::paused&&pausedAt>sampleAt(2*mrs::ppq),"Resume preserves the last pause");
        roll.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));render();
        check(d.app.engine()->state().playback==mrs::PlaybackState::paused,"held Space does not restart playback");
        pressSpace();check(d.app.engine()->state().sample>pausedAt,"Resume continues at the pause point");
        d.action(31);render();d.spaceKey(false);
        editor.playheadMode.onClick();seekRuler(2*mrs::ppq+80,2*mrs::ppq);
        pressSpace();pressSpace();
        check(d.app.engine()->state().playback==mrs::PlaybackState::stopped&&d.app.engine()->state().sample==sampleAt(2*mrs::ppq),"Return stops at the snapped playback start");
        d.spaceKey(false);editor.playheadMode.onClick();
    }
    editor.setDrumMode(false);
    // Section interaction regression on the same connected clock and native lane.
    {
        d.app.add_section("Click fixture",5*mrs::ppq,7*mrs::ppq,0x4056D6);d.setSize(1200,700);d.setVisible(true);d.refresh();
        auto& lane=*d.arrangement->sections;d.arrangement->pixelsPerSecond=120.;d.arrangement->horizontal=0.;
        const auto point=lane.sectionRect(d.project()->sections.front()).getCentre();
        const auto click=[&](int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,false);};
        d.app.seek(sampleAt(2*mrs::ppq));render();d.app.poll();d.refresh();
        const auto revision=d.app.services().projects->state().revision;
        lane.mouseDown(click(juce::ModifierKeys::leftButtonModifier));lane.mouseUp(click(0));render();
        check(lane.hasSelection()&&d.app.engine()->state().sample==sampleAt(2*mrs::ppq),"Plain section click selects without seeking");
        lane.mouseDown(click(juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::ctrlModifier));lane.mouseUp(click(0));render();
        check(d.app.engine()->state().sample==sampleAt(5*mrs::ppq)&&d.app.services().projects->state().revision==revision,"Ctrl+section click seeks to start without edit");
        d.app.remove_section(d.project()->sections.front());d.refresh();
    }
    d.app.disconnect();
    sectionTemplateSmoke(d);
    // #469: UI-only lane preferences and global tick alignment, in both modes.
    d.app.set_meters(d.project()->time,{{1,4,4},{2,3,4}});
    d.app.add_section("Verse",2*mrs::ppq,6*mrs::ppq,0x526d80);
    d.app.add_chord("Cmaj7",2*mrs::ppq,4*mrs::ppq);
    {
        const auto revision=d.app.services().projects->state().revision;
        for(bool drums:{false,true}){
            editor.setDrumMode(drums,false);
            for(bool sections:{false,true})for(bool chords:{false,true}){
                if(d.view.midiShowSections!=sections)editor.showSections.onClick();
                if(d.view.midiShowChords!=chords)editor.showChords.onClick();
                const auto saved=ViewSettings::decode(d.view.encode());
                const int height=MidiClipPanel::musicalLaneHeight*(static_cast<int>(sections)+static_cast<int>(chords));
                check(saved.midiShowSections==sections&&saved.midiShowChords==chords,"#469 independent persisted lane visibility");
                check(editor.musicalLanes.isVisible()==(height>0)&&editor.musicalLanes.getHeight()==height&&editor.viewport.getY()==editor.musicalHeaderTop()+height,"#469 hidden lanes release all height");
                editor.viewport.setViewPosition(40,0);
                for(float zoom:{96.f,144.f}){
                    roll.beatWidth=zoom;roll.sync();
                    const auto r=editor.musicalLanes.span(2*mrs::ppq,4*mrs::ppq,0);
                    check(std::abs(r.getX()-(roll.railWidth()+2.f*zoom-editor.viewport.getViewPositionX()))<.01f&&std::abs(r.getWidth()-2.f*zoom)<.01f,"#469 lane geometry uses the same global ticks, rail, scroll and zoom");
                }
            }
        }
        check(d.app.services().projects->state().revision==revision,"#469 lane preferences and mode projection do not mutate project");
        editor.setDrumMode(false,false);
        editor.viewport.setViewPosition(40,0);
        const auto chordRect=editor.musicalLanes.span(2*mrs::ppq,4*mrs::ppq,MidiClipPanel::musicalLaneHeight);
        const auto point=chordRect.getCentre().toInt();
        const auto renderLane=[&]{return editor.musicalLanes.createComponentSnapshot(editor.musicalLanes.getLocalBounds(),true,1.f,juce::SoftwareImageType{});};
        const auto painted=renderLane().getPixelAt(point.x,point.y);
        check(d.app.undo(),"#469 Undo chord");roll.sync();
        const auto empty=renderLane().getPixelAt(point.x,point.y);
        check(painted!=empty,"#469 chord paint follows current project after Undo");
        check(d.app.redo(),"#469 Redo chord");roll.sync();
        check(renderLane().getPixelAt(point.x,point.y)==painted,"#469 chord paint restored by Redo");
        { auto reopenedFixture=std::make_unique<MidiClipPanel>(d,clip);auto& reopened=*reopenedFixture;check(reopened.showSections.getToggleState()&&reopened.showChords.getToggleState(),"#469 reopened editor preserves lane visibility"); }
        editor.showSections.onClick();editor.showChords.onClick();
        roll.beatWidth=96.f;roll.sync();
    }
    // #469 continuation: exercise the Piano velocity pane and neighbour marquee
    // inside juce_note_grid, which is an actual studio-ui candidate gate.
    {
        mrs::MidiNote a;a.id=mrs::new_id();a.start=12*mrs::ppq;a.length=mrs::ppq;a.pitch=60;a.velocity=40;
        auto b=a;b.id=mrs::new_id();b.pitch=64;b.start=13*mrs::ppq;b.velocity=80;
        auto c=a;c.id=mrs::new_id();c.pitch=20;c.start=14*mrs::ppq;c.velocity=110;
        const std::vector<mrs::MidiNote> original{a,b,c};
        d.app.set_midi_notes(clip,original);roll.sync();
        auto& vp=editor.viewport;
        vp.setViewPosition(0,0);
        const auto revision=d.app.services().projects->state().revision;
        const auto height=vp.getHeight();
        check(!editor.velocity.isVisible(),"Piano velocity starts collapsed");
        editor.pianoVelocity.onClick();
        check(editor.velocity.isVisible()&&vp.getHeight()<height&&d.app.services().projects->state().revision==revision,"Piano velocity toggle uses roll height without model edits");
        for(float zoom:{48.f,96.f,144.f}){
            roll.beatWidth=zoom;roll.sync();
            vp.setViewPosition(std::max(0,static_cast<int>(roll.noteRect(a).getX())-160),0);
            check(std::abs(editor.velocity.xForNote(a)-(roll.noteRect(a).getX()-vp.getViewPositionX()))<.01f,"Piano velocity onset aligns at every zoom/scroll");
        }
        roll.beatWidth=48.f;roll.sync();vp.setViewPosition(0,0);
        roll.selected={a.id.value,b.id.value,c.id.value};
        // Pitch 20 is offscreen: velocity editing must not filter it by visible pitch rows.
        const auto x=editor.velocity.xForNote(a);
        const auto y=static_cast<float>(editor.velocity.getHeight()-4)-a.velocity/127.f*std::max(1,editor.velocity.getHeight()-9);
        editor.velocity.begin({x,y});check(editor.velocity.grabbed&&editor.velocity.grabbed->id==a.id&&editor.velocity.originalVelocity.size()==3,"Piano velocity hit and full pitch selection");
        editor.velocity.drag(-8.f);check(d.app.services().projects->state().revision==revision,"Piano velocity drag remains a preview");
        editor.velocity.commit();roll.sync();
        const auto edited=roll.notes;check(edited.size()==original.size(),"Velocity preserves note count");
        auto restored=edited;
        for(std::size_t i=0;i<restored.size();++i){check(edited[i].velocity>original[i].velocity,"Group velocity increases");restored[i].velocity=original[i].velocity;}
        check(restored==original&&d.app.services().projects->state().revision==revision+1,"Only velocity changes in a single command");
        check(d.app.undo(),"Undo velocity");roll.sync();check(roll.notes==original,"Undo restores all note fields");
        check(d.app.redo(),"Redo velocity");roll.sync();check(roll.notes==edited,"Redo restores velocities");
        check(d.app.undo(),"Restore fixture velocities");roll.sync();
        editor.setDrumMode(true,false);check(editor.velocity.isVisible()&&editor.pianoVelocity.isVisible()&&editor.pianoVelocity.getToggleState(),"Drum Grid uses the shared open velocity pane and button");
        editor.pianoVelocity.onClick();check(!editor.velocity.isVisible(),"Drum Grid collapses the shared pane");
        editor.setDrumMode(false,false);check(!editor.velocity.isVisible()&&editor.pianoVelocity.isVisible(),"Piano inherits the closed state");
        editor.pianoVelocity.onClick();check(editor.velocity.isVisible(),"Piano can reopen the shared pane");
        editor.pianoVelocity.onClick();check(!editor.velocity.isVisible()&&vp.getHeight()==height,"Piano velocity collapse restores height");
        const auto p=d.project();const auto source=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& value){return value.id==clip;});
        check(source!=p->clips.end(),"Velocity colour fixture");
        auto low=a,high=a;low.velocity=1;high.velocity=127;
        check(roll.noteColour(low,*source)==juce::Colour(0xffb76cf0u)&&roll.noteColour(high,*source)==juce::Colour(0xffef4545u),"Piano velocity violet/red endpoints");
        for(int v=22;v<=127;v+=21)check(PianoRoll::pianoVelocityColour(v)!=PianoRoll::pianoVelocityColour(v-21),"Distinct velocity bands");
        // Adjacent clips on either side of the active editor: no project edit.
        const auto next=d.app.create_midi_clip(track,16*mrs::ppq,4*mrs::ppq);
        auto neighbour=a;neighbour.id=mrs::new_id();neighbour.start=mrs::ppq;d.app.set_midi_notes(next,{neighbour});
        const auto snapshot=*d.project();const auto selectionRevision=d.app.services().projects->state().revision;
        const int left=juce::ModifierKeys::leftButtonModifier;
        const auto marquee=[&](mrs::Id active,const mrs::MidiNote& target,float start){
            editor.activate(active);roll.beatWidth=24.f;roll.sync();
            const auto point=roll.noteRect(target).getCentre();
            vp.setViewPosition(0,std::max(0,static_cast<int>(point.y)-100));
            const juce::Point<float> from{roll.railWidth()+start*roll.beatWidth,point.y-6.f};
            const auto to=point.translated(0,6.f);
            const auto mouse=[&](juce::Point<float> pos,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pos,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),from,juce::Time::getCurrentTime(),1,true);};
            roll.mouseDown(mouse(from,left));roll.mouseDrag(mouse(to,left));roll.mouseUp(mouse(to,0));
            check(editor.id==active&&roll.selected.contains(target.id.value)&&*d.project()==snapshot&&d.app.services().projects->state().revision==selectionRevision,"Neighbour-start marquee selects active notes without changing either clip");
        };
        marquee(clip,a,16.5f);marquee(next,neighbour,15.5f);
        editor.activate(clip);roll.beatWidth=24.f;roll.sync();vp.setViewPosition(0,std::max(0,static_cast<int>(roll.noteRect(a).getY())-100));
        // Real pointer events across the boundary, including the inactive note.
        d.selectedClip=clip;d.selectedClips={clip.value};
        const auto begin=roll.noteRect(a).getTopLeft().translated(-3,-6);
        const auto end=roll.eventRect(neighbour,*std::find_if(roll.contextClips.begin(),roll.contextClips.end(),[&](const auto& value){return value.id==next;})->midi).getBottomRight().translated(3,6);
        const auto pointerEvent=[&](juce::Point<float> point,juce::Point<float> originPoint,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),originPoint,juce::Time::getCurrentTime(),1,true);};
        // A click directly on an inactive note selects that note, never the clip.
        const auto inactivePoint=end.translated(-15.f,-15.f);
        roll.mouseDown(pointerEvent(inactivePoint,inactivePoint,left));roll.mouseUp(pointerEvent(inactivePoint,inactivePoint,0));
        check(roll.selected==std::set<std::string>{neighbour.id.value}&&d.selectedClip==clip&&*d.project()==snapshot,"Inactive note click preserves active clip");
        // Start on inactive background, drag left, and keep both clip identities.
        roll.mouseDown(pointerEvent(end,end,left));roll.mouseDrag(pointerEvent(begin,end,left));roll.mouseUp(pointerEvent(begin,end,0));
        check(roll.selected.contains(a.id.value)&&roll.selected.contains(neighbour.id.value)&&editor.id==clip&&d.selectedClip==clip&&d.selectedClips==std::set<std::string>{clip.value}&&*d.project()==snapshot,"Cross-clip note marquee selects only notes");
        const auto anchorPoint=roll.noteRect(a).getCentre(),movedPoint=anchorPoint.translated(0,-roll.rowHeight);
        roll.mouseDown(pointerEvent(anchorPoint,anchorPoint,left));roll.mouseDrag(pointerEvent(movedPoint,anchorPoint,left));
        check(*d.project()==snapshot,"Cross-clip note move remains preview");roll.mouseUp(pointerEvent(movedPoint,anchorPoint,0));
        auto movedGroup=*d.project();for(auto& sourceClip:movedGroup.clips)if(sourceClip.midi)for(auto& n:sourceClip.midi->notes)if(n.id==a.id||n.id==neighbour.id){check(n.pitch==a.pitch+1,"Both selected clips move together");n.pitch=a.pitch;}
        check(movedGroup==snapshot&&d.app.services().projects->state().revision==selectionRevision+1&&d.app.undo()&&*d.project()==snapshot,"One Undo restores cross-clip note move");roll.sync();
        for(bool copy:{false,true}){
            roll.selected={a.id.value,b.id.value};
            const auto target=anchorPoint.translated(roll.beatWidth*4,0);
            const int mods=left|(copy?juce::ModifierKeys::altModifier:0);
            roll.mouseDown(pointerEvent(anchorPoint,anchorPoint,mods));roll.mouseDrag(pointerEvent(target,anchorPoint,mods));
            roll.mouseUp(pointerEvent(target,anchorPoint,0));
            const auto after=d.project();
            const auto& received=std::ranges::find(after->clips,next,&mrs::Clip::id)->midi->notes;
            check(received.size()==3&&received[2].start-received[1].start==b.start-a.start&&
                  received[1].velocity==a.velocity&&received[2].length==b.length&&
                  (received[1].id==a.id)==!copy&&roll.notes.size()==(copy?3U:1U),"transfer selected group into adjacent clip");
            check(d.app.undo()&&*d.project()==snapshot,"one Undo restores both clips");roll.sync();
        }
        roll.keyPressed(juce::KeyPress('A',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));
        check(roll.selected.size()==original.size()&&!roll.selected.contains(neighbour.id.value),"Ctrl+A replaces selection with active clip notes");
        editor.pianoVelocity.onClick();
        const auto adjacent=std::find_if(roll.contextClips.begin(),roll.contextClips.end(),[&](const auto& value){return value.id==next;});
        const float ax=editor.velocity.xForNote(a),nx=editor.velocity.xForNote(neighbour,*adjacent->midi);
        const float ay=editor.velocity.yForValue(a.velocity);
        const juce::Point<float> from{nx+10,ay-10},to{ax-10,ay+3};
        editor.velocity.begin(from);check(editor.velocity.selecting,"Velocity blank press begins marquee");
        editor.velocity.selectTo(to);editor.velocity.commit();
        check(roll.selected==std::set<std::string>{a.id.value,neighbour.id.value}&&*d.project()==snapshot,"Velocity marquee uses handle endpoints across active and inactive clips");
        const auto velocityRevision=d.app.services().projects->state().revision;
        editor.velocity.begin({nx,ay});check(editor.velocity.grabbed&&editor.velocity.originalVelocity.size()==2,"Selected neighbour velocity participates in group");
        editor.velocity.drag(-4.f);check(*d.project()==snapshot,"Cross-clip velocity drag is local preview");editor.velocity.commit();
        const auto groupEdited=*d.project();auto normalized=groupEdited;
        for(auto& sourceClip:normalized.clips)if(sourceClip.midi)for(auto& n:sourceClip.midi->notes)if(n.id==a.id||n.id==neighbour.id){check(n.velocity>a.velocity,"Both clip velocities increase");n.velocity=a.velocity;}
        check(normalized==snapshot&&d.app.services().projects->state().revision==velocityRevision+1,"One atomic velocity command, other MIDI unchanged");
        check(d.app.undo()&&*d.project()==snapshot,"Undo restores both clips");roll.sync();
        check(d.app.redo()&&*d.project()==groupEdited,"Redo restores both clips");check(d.app.undo(),"Restore group fixture");roll.sync();
        roll.selected={a.id.value,neighbour.id.value};editor.velocity.begin({nx,ay});editor.velocity.drag(-4.f);
        auto changedNeighbour=neighbour;++changedNeighbour.velocity;d.app.set_midi_notes(next,{changedNeighbour});
        const auto concurrent=*d.project();editor.velocity.commit();
        check(*d.project()==concurrent,"Stale neighbouring velocity aborts the entire batch");
        check(d.app.undo()&&*d.project()==snapshot,"Restore concurrent fixture");roll.sync();
        roll.selected={neighbour.id.value};roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
        auto transposed=*d.project();for(auto& sourceClip:transposed.clips)if(sourceClip.midi)for(auto& n:sourceClip.midi->notes)if(n.id==neighbour.id){check(n.pitch==neighbour.pitch+1,"Up edits nonactive note");n.pitch=neighbour.pitch;}
        check(transposed==snapshot&&d.app.undo(),"Up/Undo preserves clip identity and other fields");roll.sync();
        editor.pianoVelocity.onClick();editor.activate(clip);roll.beatWidth=96.f;roll.sync();
    }
    // Exercise the existing dock divider, not a second maximize mode.
    d.setSize(1600,1000);d.view.editorAttached=true;d.openClipEditor(clip);
    auto* attached=d.dockedEditor.get();
    check(attached!=nullptr,"#469 MIDI editor attached");
    d.resizeMixer(10000);
    check(d.arrangeArea.getHeight()==0&&d.mixerDivider.getY()==d.arrangeArea.getY()&&d.dockedEditor.get()==attached,"#469 existing divider reaches the top of Arrange");
    auto* attachedMidi=dynamic_cast<MidiClipPanel*>(attached);
    check(attachedMidi!=nullptr,"#469 attached MIDI panel");
    if(!attachedMidi->sectionsVisible())attachedMidi->showSections.onClick();
    if(!attachedMidi->chordsVisible())attachedMidi->showChords.onClick();
    if(!attachedMidi->velocity.isVisible())attachedMidi->pianoVelocity.onClick();
    check(attachedMidi->velocity.isVisible()&&attachedMidi->velocity.getHeight()>0&&attachedMidi->viewport.getHeight()>0&&attachedMidi->musicalHeaderHeight()==2*MidiClipPanel::musicalLaneHeight,"Velocity coexists with both musical lanes at full Arrange height");
    d.setSize(1600,800);
    check(d.arrangeArea.getHeight()==0&&d.dockedEditor.get()==attached,"#469 shrinking window clamps the dock to available height");
    d.resizeMixer(500);
    check(d.arrangeArea.getHeight()>0&&d.dockedEditor.get()==attached,"#469 existing divider restores arrangement without replacing the editor");
    check(attachedMidi->velocity.isVisible()&&attachedMidi->viewport.getHeight()>0,"Velocity survives dock resize");
    const auto distant=d.app.create_midi_clip(track,48*mrs::ppq,8*mrs::ppq);
    mrs::MidiNote focusNote;focusNote.id=mrs::new_id();focusNote.start=mrs::ppq;focusNote.length=mrs::ppq;focusNote.pitch=45;focusNote.velocity=80;d.app.set_midi_notes(distant,{focusNote});
    d.openClipEditor(distant,true);
    check(d.dockedEditor.get()==attached&&d.selectedClip==distant&&d.selectedClips==std::set<std::string>{distant.value}&&attachedMidi->id==distant,"Explicit double-click focus switches to requested clip in existing dock");
    const auto focusedRect=attachedMidi->roll.noteRect(focusNote);const auto visible=attachedMidi->viewport.getViewArea();
    check(focusedRect.getX()>=visible.getX()+attachedMidi->roll.railWidth()&&focusedRect.getX()<visible.getRight()&&focusedRect.getCentreY()>=visible.getY()+PianoRoll::ruler&&focusedRect.getCentreY()<visible.getBottom(),"Focused MIDI clip note is in the viewport");
    d.closeEditors();
    const auto folder=juce::File::getCurrentWorkingDirectory();
    auto save=[&](juce::Component& component,const juce::String& name,float scale){
        auto stream=folder.getChildFile(name+"-"+juce::String(static_cast<int>(scale*100))+".png").createOutputStream();
        if(!stream)throw std::runtime_error("Note grid preview stream");
        stream->setPosition(0);stream->truncate();
        if(!juce::PNGImageFormat().writeImageToStream(component.createComponentSnapshot(component.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream))
            throw std::runtime_error("Note grid preview PNG");
    };
    NoteGridMenu menu{NoteGridSpec{},true};
    for(float scale:{1.f,1.5f})save(menu,"note-grid-menu",scale);
    save(editor,"note-grid-toolbar",1.f);
    progressFile.deleteFile();
}

#if defined(MRS_DRUM_MAP_UI)
void articulationSmoke(){
    const auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    auto test=importVariations(R"xml(<Music.KeySwitchList name="Demo">
      <Attributes id="9" name="Same" pitch="13" activation="note85" color="FF4488FF"/>
      <Attributes id="7" name="Same" pitch="14" activation="note87" color="FFAA3388" momentary="1" velocity="66" channel="3"/>
      <Attributes id="3" name="Sequence" activation="note21;note22"/>
      <Attributes id="4" name="Control" activation="cc11"/>
      <Attributes id="5" name="Program" activation="note48" bank="1"/>
      <Attributes id="6" name="Nested" activation="note42"><CC/></Attributes>
      <Attributes x:id="score" defaultVariation="9"/>
    </Music.KeySwitchList>)xml");
    const auto& rows=test.map.rows;
    check(rows.size()==2&&rows[0].pitch==85&&rows[1].pitch==87&&rows[0].rgb!=rows[1].rgb,"activation, duplicate names");
    check(test.map.default_id=="9"&&rows[1].momentary&&rows[1].velocity==66&&rows[1].channel==2,"id, channel, velocity, mode");
    check(rows[0].channel==-1&&rows[0].velocity==100&&test.report.contains("100*")&&test.report.contains("Track*"),"fallback preview");
    for(auto name:{"Sequence","Control","Program","Nested"})check(test.report.contains(name),"unsupported commands");
    auto file=juce::SystemStats::getEnvironmentVariable("MRS_LOCAL_KEYSWITCH",{});
    if(file.isNotEmpty()){
        test=importVariations(juce::File(file).loadFileAsString());
        const auto count=juce::SystemStats::getEnvironmentVariable("MRS_LOCAL_VARIATIONS","24").getIntValue();
        check(static_cast<int>(rows.size())==count&&test.map.default_id=="24","sample count/default");
        auto row=[&](int n){return std::ranges::find(rows,n,&mrs::Articulation::pitch);};
        check(row(24)!=rows.end()&&row(24)->name=="Sustain"&&row(24)->id=="24"&&!row(24)->momentary,"Sustain");
        check(row(26)!=rows.end()&&row(26)->name=="Palm Mute"&&row(26)->momentary,"Palm Mute");
        check(row(85)!=rows.end()&&row(87)!=rows.end()&&row(85)->name==row(87)->name&&row(85)->rgb!=row(87)->rgb,"repeats");
        for(const auto& r:rows)check(r.velocity==100&&r.channel==-1,"sample fallback");
    }
    check(std::ranges::find(rows,true,&mrs::Articulation::momentary)!=rows.end(),"momentary required");
    Desktop d(true);d.app.new_project(48000);
    const auto track=d.app.add_instrument_track("Demo"),id=d.app.create_midi_clip(track,0,8*mrs::ppq);
    d.app.set_articulation_map(track,test.map);
    d.app.set_midi_notes(id,{{mrs::new_id(),0,mrs::ppq,60,92,0}});
    d.app.set_articulations(id,{{0,mrs::ppq,rows[0].id},{3*mrs::ppq,2*mrs::ppq,std::ranges::find(rows,true,&mrs::Articulation::momentary)->id},{6*mrs::ppq,mrs::ppq,rows[0].id}});
    check(mrs::deserialize(mrs::serialize(*d.project()))==*d.project(),"imported project round trip");
    const auto notes=mrs::audio::compile_midi_clips(*d.project(),std::array{track});
    mrs::audio::MidiPlayback player;player.prepare(notes.front());
    mrs::processing::MidiBuffer midiLog{};
    check(player.render(0,128,true,midiLog)&&midiLog.size==2&&midiLog.events[0].data1==rows[0].pitch&&
        midiLog.events[1].data1==60&&midiLog.events[1].data2==92,"imported activation before musical note");
    MidiClipPanel artEditor(d,id);artEditor.setSize(1100,680);
    auto& lane=artEditor.artLane;
    check(lane.getHeight()==53,"lane expanded");
    const auto before=lane.getBounds();
    artEditor.viewport.setViewPosition(0,420);
    check(lane.getBounds()==before,"fixed lane");
    auto* fold=dynamic_cast<juce::TextButton*>(lane.getChildComponent(0));
    check(fold!=nullptr,"fold control");fold->onClick();check(lane.getHeight()==24,"collapse");fold->onClick();
    auto drag=[&](float from,float to,bool freeResize=false){
        auto mouse=[&](float beat){
            const auto pt=juce::Point<float>{artEditor.roll.timelineX(static_cast<mrs::Tick>(beat*mrs::ppq))+(from==0?12.f:0.f),40.f};
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,
                juce::ModifierKeys::leftButtonModifier|(freeResize?juce::ModifierKeys::shiftModifier:0),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),pt,juce::Time::getCurrentTime(),1,true);
        };
        lane.mouseDown(mouse(from));lane.mouseDrag(mouse(to));lane.mouseUp(mouse(to));
    };
    drag(0,1);
    check(d.project()->clips.front().midi->articulations.front().start==mrs::ppq,"drag latch");
    artEditor.roll.snapGrid=true;
    for(bool leftEdge:{false,true}){
        drag(leftEdge?3.f:5.f,3.37f,true);
        const auto resized=d.project()->clips.front().midi->articulations[1];
        const auto edge=leftEdge?resized.start:resized.start+resized.length;
        check(edge>3*mrs::ppq&&edge<4*mrs::ppq&&artEditor.roll.gridSpec.snap(edge)!=edge,"Shift bypasses snap at either edge");
        check(d.app.undo(),"free resize undo");artEditor.roll.sync();
    }
    drag(5,3.5f);
    check(d.project()->clips.front().midi->articulations[1].length==mrs::ppq/2,"resize momentary");
    auto click=[&](int beat,int laneIndex){
        const auto pt=juce::Point<float>{artEditor.roll.timelineX(beat*mrs::ppq),40.f+24.f*laneIndex};
        auto ev=juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys::leftButtonModifier,
            1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),pt,juce::Time::getCurrentTime(),1,false);
        lane.mouseDown(ev);lane.mouseUp(ev);
    };
    const auto momentary=std::ranges::find(rows,true,&mrs::Articulation::momentary)->id;
    for(int beat:{4,5}){
        click(beat,0);
        const auto p=d.project();
        const auto& events=p->clips.front().midi->articulations;
        check(std::ranges::any_of(events,[&](const auto& ev){
            return ev.start==beat*mrs::ppq&&ev.row==momentary&&ev.length==mrs::ppq/2;
        }),"click remembers resized row");
    }
    check(d.app.undo()&&d.app.undo(),"undo click inserts");
    check(d.app.undo()&&d.app.undo(),"gesture undo");artEditor.roll.sync();
    auto* addLane=dynamic_cast<juce::TextButton*>(lane.findChildWithID("art-add-lane"));
    auto* removeLane=dynamic_cast<juce::TextButton*>(lane.findChildWithID("art-remove-lane"));
    check(addLane&&removeLane&&artEditor.sideBody.findChildWithID("piano-articulation-choice"),"lane controls");
    addLane->onClick();check(lane.getHeight()==77,"second lane");
    removeLane->onClick();check(lane.getHeight()==53,"remove empty lane");
    addLane->onClick();
    click(3,0);click(0,1);
    check(d.project()->clips.front().midi->articulations.size()==4&&!removeLane->isEnabled(),"simultaneous events retained");
    check(d.project()->clips.front().midi->articulations[1].lane==1,"new event on second lane");
    auto tmp=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(juce::String(mrs::new_id().value));
    d.prefsFile=std::filesystem::path(tmp.getChildFile("preferences.json").getFullPathName().toWideCharPointer());
    const auto library=articulationLibrary(d);
    const auto saved=storeArticulation(library,test.map);
    check(loadArticulationFile(saved)==test.map,"saved map library round trip");
    {
        const auto snapshot=d.project();
        const auto bound=std::ranges::find(snapshot->tracks,track,&mrs::Track::id);
        ArticulationEditor patch(d,*bound);
        auto* update=dynamic_cast<juce::TextButton*>(patch.findChildWithID("art-map-update"));
        auto* value=dynamic_cast<juce::TextEditor*>(patch.findChildWithID("art-map-velocity"));
        check(update&&value,"patch update controls");
        value->setText("39");update->onClick();
        const auto changed=d.project();
        check(std::ranges::find(changed->tracks,track,&mrs::Track::id)->articulations->rows.front().velocity==39&&
            loadArticulationFile(saved).rows.front().velocity==39&&library.getNumberOfChildFiles(juce::File::findFiles)==1,"update in place");
        check(d.app.undo()&&*d.project()==*snapshot,"undo track patch");artEditor.roll.sync();
    }
    saved.deleteFile();library.deleteFile();tmp.deleteFile();
    const auto mods=juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier;
    auto gesture=[&](int beat,int dx,int dy,int flags,int inset=20){
        auto start=juce::Point<float>{artEditor.roll.timelineX(beat*mrs::ppq)+static_cast<float>(inset),40.f};
        auto pointer=[&](juce::Point<float> pt){
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,
                juce::ModifierKeys::leftButtonModifier|flags,1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),start,juce::Time::getCurrentTime(),1,true);
        };
        lane.mouseMove(pointer(start));
        lane.mouseDown(pointer(start));
        lane.mouseDrag(pointer(start.translated(static_cast<float>(dx),static_cast<float>(dy))));
        return pointer(start);
    };
    const auto baseline=d.project();
    lane.mouseUp(gesture(0,0,50,mods));check(*d.project()==*baseline,"Latch ignores velocity");
    const auto down=gesture(3,0,127,mods);
    auto* dialHost=artEditor.findChildWithID("art-velocity-panel");
    check(dialHost&&dialHost->isVisible(),"Momentary velocity wheel");
    lane.mouseUp(down);
    auto events=[&]{return d.project()->clips.front().midi->articulations;};
    check(!dialHost->isVisible()&&events()[2].velocity==1,"Momentary velocity drag");
    check(lane.keyPressed(juce::KeyPress('D'))&&events().size()==5&&events()[3].velocity==1&&events()[3].start==3*mrs::ppq+mrs::ppq/4,"D copies velocity at next visible grid line");
    check(lane.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey))&&events().size()==4,"delete duplicate");
    lane.mouseUp(gesture(3,0,30,juce::ModifierKeys::altModifier));
    check(events().size()==5&&events()[3].lane==1&&events()[3].velocity==1,"Alt drag copies across lanes");
    lane.mouseUp(gesture(3,96,0,0,0));
    check(lane.getMouseCursor()==juce::MouseCursor::LeftRightResizeCursor,"edge cursor");
    check(events().back().start==6*mrs::ppq&&events()[3].start==4*mrs::ppq&&events()[3].length==mrs::ppq,"left resize preserves end");
    for(int i=0;i<5;++i)check(d.app.undo(),"gesture undo step");
    artEditor.roll.sync();check(*d.project()==*baseline,"gesture undo restores events");
    const auto adjacent=d.app.create_midi_clip(track,9*mrs::ppq,4*mrs::ppq);
    const auto adjacentNote=mrs::new_id();
    d.app.set_midi_notes(adjacent,{{adjacentNote,mrs::ppq,mrs::ppq,72,93,0}});
    artEditor.setSize(1500,680);artEditor.roll.sync();lane.update();
    auto otherMidi=[&]{const auto p=d.project();return *std::ranges::find(p->clips,adjacent,&mrs::Clip::id)->midi;};
    check(otherMidi().articulation_lanes==2,"shared new clip lanes");
    addLane->onClick();check(otherMidi().articulation_lanes==3&&lane.getHeight()==101,"add track lane");
    click(9,2);lane.update();
    check(otherMidi().articulations.size()==1&&!removeLane->isEnabled()&&artEditor.roll.clip.start==0,"edit unselected clip and protect occupied row");
    click(8,0);check(otherMidi().articulations.size()==1&&events().size()==4,"gap rejects edits");
    lane.mouseUp(gesture(3,7*96,0,0));
    check(events().size()==3&&otherMidi().articulations.size()==2&&otherMidi().articulations.back().start==mrs::ppq,"move across clips");
    check(d.app.undo()&&events().size()==4&&otherMidi().articulations.size()==1,"atomic cross clip undo");artEditor.roll.sync();
    lane.mouseUp(gesture(3,7*96,0,juce::ModifierKeys::altModifier));
    check(events().size()==4&&otherMidi().articulations.size()==2,"copy to unselected clip");
    lane.mouseUp(gesture(10,0,127,mods));
    check(otherMidi().articulations.back().velocity==1&&events()[2].velocity==0,"independent velocity in second clip");
    check(lane.keyPressed(juce::KeyPress('D'))&&otherMidi().articulations.size()==3&&otherMidi().articulations.back().start==mrs::ppq+mrs::ppq/4,"D retains actual sixteenth step even for long events");
    check(d.app.undo(),"undo single next-step duplicate");artEditor.roll.sync();
    lane.mouseUp(gesture(12,-96,0,0,0));
    check(otherMidi().articulations.back().length==mrs::ppq,"resize in second clip");
    check(lane.keyPressed(juce::KeyPress('D'))&&otherMidi().articulations.size()==3&&
          otherMidi().articulations.back().start==mrs::ppq+mrs::ppq/4,"duplicate in second clip");
    check(d.app.undo(),"undo duplicate");artEditor.roll.sync();
    artEditor.roll.selected={adjacentNote.value};lane.update();
    check(!lane.findChildWithID("art-assign"),"old assignment button removed");
    const int momentId=ArticulationLane::rowBase+1+static_cast<int>(std::ranges::find(rows,momentary,&mrs::Articulation::id)-rows.begin());
    juce::PopupMenu notePopup;
    auto assignNote=artEditor.roll.populateNoteMenu(notePopup,true);
    juce::PopupMenu::MenuItemIterator firstItem(notePopup);
    check(assignNote&&firstItem.next()&&firstItem.getItem().subMenu&&
          firstItem.getItem().subMenu->getNumItems()==static_cast<int>(rows.size()),"articulation submenu first");
    assignNote(momentId);
    check(otherMidi().articulations.back().length==mrs::ppq&&otherMidi().articulations.back().velocity==0&&artEditor.roll.clip.start==0,"assign to unselected clip notes");
    const auto folder=juce::SystemStats::getEnvironmentVariable("MRS_ART_PREVIEW",{});
    {
        auto capture=[&](juce::Component& c,const char* filename){
            if(folder.isEmpty())return;
            auto stream=juce::File(folder).getChildFile(filename).createOutputStream();
            check(stream&&stream->setPosition(0)&&stream->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(c.createComponentSnapshot(c.getLocalBounds()),*stream),"preview");
        };
        addLane->onClick();
        check(otherMidi().articulation_lanes==4&&lane.getHeight()==101,"fourth row scrolls into view");
        auto pointer=[&](float x,float y,bool moving=false){
            const auto pt=juce::Point<float>{x,y};
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys::leftButtonModifier,
                1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),pt,juce::Time::getCurrentTime(),1,moving);
        };
        const auto bottom=lane.getBottom();
        lane.mouseDown(pointer(80,2));lane.mouseDrag(pointer(80,-22,true));lane.mouseUp(pointer(80,2));
        check(lane.getHeight()==125&&lane.getBottom()==bottom,"expand four rows upwards");
        for(int i=0;i<4;++i){
            lane.mouseDoubleClick(pointer(8,40.f+i*24.f));
            auto* field=dynamic_cast<juce::TextEditor*>(lane.findChildWithID("art-lane-name"));
            check(field&&field->isVisible(),"inline lane name");
            field->setText(juce::String("Part ")+juce::String(i+1));field->onReturnKey();
        }
        const auto decoded=mrs::deserialize(mrs::serialize(*d.project()));
        check(decoded==*d.project()&&std::ranges::find(decoded.tracks,track,&mrs::Track::id)->articulation_lane_names==
              std::vector<std::string>{"Part 1","Part 2","Part 3","Part 4"},"four names saved");
        d.app.set_articulations(id,{},4);artEditor.roll.sync();lane.update();
        lane.mouseDown(pointer(8,40));lane.chooseVariation(momentary);click(1,0);
        lane.mouseDown(pointer(8,64));lane.chooseVariation(test.map.default_id);click(1,1);
        click(1,3);
        check(events().size()==3&&events()[0].length==mrs::ppq&&events()[1].length==mrs::ppq,"first three inserts");
        check(lane.hit(pointer(artEditor.roll.timelineX(2*mrs::ppq),40)).event!=nullptr,"right edge stays a resize target");
        click(3,0);click(3,1);click(3,2);
        check(events().size()==6,"six inserts at empty positions");
        drag(4,3.5f);
        const auto marked=events();
        check(marked.size()==6&&marked[0].row==momentary&&marked[1].row==test.map.default_id&&
              marked[3].row==momentary&&marked[3].length==mrs::ppq/2&&marked[4].row==test.map.default_id,
              "per-lane click choices survive switching");
        const auto beforeBox=d.project();
        artEditor.roll.selected={adjacentNote.value};
        lane.mouseDown(pointer(artEditor.roll.timelineX(0),40));
        lane.mouseDrag(pointer(artEditor.roll.timelineX(3*mrs::ppq)+2,113,true));
        lane.mouseUp(pointer(artEditor.roll.timelineX(3*mrs::ppq)+2,113));
        check(*d.project()==*beforeBox&&artEditor.roll.selected.size()==1,"marquee only selects articulations");
        check(lane.keyPressed(juce::KeyPress('D'))&&events().size()==12,"duplicate six events across four rows");
        auto copies=events();
        for(std::size_t i=0;i<marked.size();++i){
            auto expected=marked[i];expected.start+=4*mrs::ppq;
            check(copies[i+marked.size()]==expected,"duplicate preserves lanes and timing");
        }
        check(otherMidi().notes.size()==1&&d.project()->clips.front().midi->notes.size()==1,"notes untouched");
        capture(artEditor,"lane.png");
        check(d.app.undo()&&*d.project()==*beforeBox,"one Undo for entire selection");
        artEditor.roll.sync();
        const auto block=pointer(artEditor.roll.timelineX(mrs::ppq)+12,112);
        lane.mouseDown(block);lane.mouseUp(block);lane.mouseDoubleClick(block);
        const auto afterDelete=events();
        check(afterDelete.size()+1==marked.size()&&std::ranges::find(afterDelete,marked[2])==afterDelete.end(),
              "double click deletes only the hit block on lane four");
        check(d.app.undo()&&*d.project()==*beforeBox,"undo double click");artEditor.roll.sync();
        const auto& c=*d.project()->clips.front().midi;
        const int px=juce::roundToInt(artEditor.roll.timelineX(5*mrs::ppq))-4;
        artEditor.roll.snapGrid=false;
        const auto at=lane.tick(c,px,false,false,true);
        check(at==5*mrs::ppq,"popup snaps to closest subdivision");
        juce::PopupMenu fieldPopup;
        auto insert=lane.laneMenu(fieldPopup,{},at);
        check(insert&&fieldPopup.getNumItems()==static_cast<int>(rows.size()),"empty lane menu");
        insert(0);check(*d.project()==*beforeBox,"cancel leaves field untouched");
        insert(momentId);
        check(events().size()==7&&events().back().lane==3&&events().back().start==at&&events().back().row==momentary,
              "popup inserts on captured lane and grid position");
        check(d.app.undo()&&*d.project()==*beforeBox,"undo popup");artEditor.roll.sync();
        artEditor.roll.snapGrid=true;
        const auto one=mrs::new_id(),two=mrs::new_id();
        d.app.set_midi_notes(id,{{one,2*mrs::ppq,mrs::ppq,60,90,0},{two,4*mrs::ppq,mrs::ppq/2,67,80,0}});
        artEditor.roll.sync();artEditor.roll.selected={one.value,two.value,adjacentNote.value};
        lane.mouseDown(pointer(8,88));
        const auto beforeAssign=d.project();
        juce::PopupMenu groupPopup;
        auto assignGroup=artEditor.roll.populateNoteMenu(groupPopup,true);
        check(bool(assignGroup),"group note menu");
        assignGroup(momentId);
        const auto assigned=events();
        check(std::ranges::any_of(assigned,[&](const auto& ev){
            return ev.lane==2&&ev.start==2*mrs::ppq&&ev.length==5*mrs::ppq/2&&ev.row==momentary;
        })&&otherMidi().articulations.back().lane==2&&otherMidi().articulations.back().row==momentary&&
           d.project()->clips.front().midi->notes==beforeAssign->clips.front().midi->notes,"assign group across clips on chosen lane");
        check(d.app.undo()&&*d.project()==*beforeAssign,"undo group assignment");artEditor.roll.sync();
        auto* window=openArticulationEditor(d,track);
        check(window&&window->isShowing()&&window->getContentComponent()->getWidth()>=626,"map window geometry");
        auto* table=dynamic_cast<juce::ListBox*>(window->getContentComponent()->findChildWithID("art-map-table"));
        check(table&&table->getListBoxModel()->getNumRows()==static_cast<int>(rows.size()),"all variations in table");
        table->selectRow(1);check(table->getSelectedRow()==1,"select variation");
        capture(*window,"map.png");
        check(!window->isCurrentlyModal()&&window->isAlwaysOnTop(),"nonmodal floating articulation editor");
        check(articulationPitch("C2")==48&&articulationPitch("F#3")==66&&articulationPitch("Bb1")==46,"named notes");
        for(int n=0;n<128;++n)check(articulationPitch(PianoRoll::noteName(n))==n,"MIDI label round trip");
        auto* side=dynamic_cast<juce::TextEditor*>(window->getContentComponent()->findChildWithID("art-side-pitch"));
        check(side!=nullptr,"sidebar MIDI field");
        side->setText("Bb1",false);side->onTextChange();
        auto& mapEditor=*dynamic_cast<ArticulationEditor*>(window->getContentComponent());
        check(mapEditor.inlinePitch.getText()=="Bb1","sidebar updates table");
        auto* hitCell=mapEditor.getComponentAt(mapEditor.getLocalPoint(&mapEditor.inlinePitch,mapEditor.inlinePitch.getLocalBounds().getCentre()));
        check(hitCell==&mapEditor.inlinePitch||mapEditor.inlinePitch.isParentOf(hitCell),"table editors above row paint");
        mapEditor.inlinePitch.setText("F#3",false);mapEditor.inlinePitch.onTextChange();
        d.toFront(true);
        check(openArticulationEditor(d,track)==window&&side->getText()=="F#3","switch focus retains draft");
        mapEditor.commitRow();mapEditor.showRow();
        check(std::ranges::is_sorted(mapEditor.map.rows,{},&mrs::Articulation::pitch),"pitch sorting");
        auto dragRow=[&](int row,int mods){
            const auto point=table->getRowPosition(row,true).getCentre().withX(22).toFloat();
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,table,table,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);
        };
        auto expected=mapEditor.map;
        std::swap(expected.rows[0],expected.rows[1]);
        mapEditor.mouseDown(dragRow(0,juce::ModifierKeys::leftButtonModifier));mapEditor.mouseUp(dragRow(1,0));
        check(mapEditor.map==expected,"row reorder keeps every assignment");
        mapEditor.inlineName.setText("Edited",false);mapEditor.inlineName.onTextChange();mapEditor.commitRow();
        expected.rows[1].name="Edited";
        auto reopened=*std::ranges::find(d.project()->tracks,track,&mrs::Track::id);
        reopened.articulations=mrs::read_articulations(mrs::serialize_articulations(mapEditor.map));
        ArticulationEditor restored(d,reopened);
        check(restored.map==expected,"manual row order survives edits and reopening");
        window->setVisible(false);
    }
}
void drumGridSmoke(){
    const auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    {
        Desktop fixture(true);fixture.app.new_project(48000);
        const auto track=fixture.app.add_instrument_track("Clip edge fixture");
        const auto id=fixture.app.create_midi_clip(track,2*mrs::ppq,4*mrs::ppq);
        constexpr auto offset=mrs::ppq/2;
        const auto left=3*mrs::ppq-offset,right=6*mrs::ppq;
        fixture.app.set_midi_notes(id,{
            {{"edge-left"},offset-36,24,36,90,0},
            {{"edge-right"},4*mrs::ppq+36,24,38,92,0},
            {{"edge-distant"},6*mrs::ppq,24,42,88,0}
        });
        const auto project=fixture.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        fixture.app.trim_clip(id,time.to_samples(left),time.to_samples(right));
        MidiClipPanel edgeEditor(fixture,id);edgeEditor.setSize(1000,700);edgeEditor.setDrumMode(true,false);
        auto& roll=edgeEditor.roll;edgeEditor.viewport.setViewPosition(0,0);
        auto mouse=[&](juce::Point<float> current,juce::Point<float> origin,int mods){
            const auto now=juce::Time::getCurrentTime();
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),current,juce::ModifierKeys(mods),
                1.f,0.f,0.f,0.f,0.f,&roll,&roll,now,origin,now,1,current!=origin);
        };
        auto drag=[&](juce::Point<float> from,juce::Point<float> to,int modifiers=0){
            const auto pressed=juce::ModifierKeys::leftButtonModifier|modifiers;
            roll.mouseDown(mouse(from,from,pressed));roll.mouseDrag(mouse(to,from,pressed));roll.mouseUp(mouse(to,from,modifiers));
        };
        const auto snapshot=[&]{const auto p=fixture.project();return *std::ranges::find(p->clips,id,&mrs::Clip::id)->midi;};
        const auto original=snapshot();
        check(original.source_offset==offset,"Drum edge fixture uses a nonzero source trim");
        check(roll.displayedNoteRect(original.notes[2]).isEmpty(),"A distant clipped drum onset stays hidden");
        for(const bool leading:{true,false}){
            const auto index=leading?std::size_t{0}:std::size_t{1};
            const auto& note=original.notes[index];const auto rect=roll.displayedNoteRect(note);
            const auto from=rect.getCentre().withX(roll.timelineX(leading?left:right)+(leading?2.f:-2.f));
            const auto hit=roll.contextHit(from);
            check(!rect.isEmpty()&&hit.note&&hit.note->id==note.id,"Clipped drum diamond has a reachable edge fragment");
            drag(from,from.translated(leading?18.f:-18.f,0.f),juce::ModifierKeys::shiftModifier);
            const auto recovered=snapshot();
            check(recovered.notes[index].start>=offset&&recovered.notes[index].start<offset+original.length&&
                  recovered.notes[index].length==note.length,"Dragging a clipped diamond restores its onset inside without resizing the note");
            check(fixture.app.undo()&&snapshot()==original,"A drum edge recovery is one Undo");roll.sync();
            roll.selected.clear();
        }
        edgeEditor.setDrumMode(false,false);edgeEditor.viewport.setViewPosition(0,0);
        NoteGridSpec sixteenths;sixteenths.divisor=16;roll.setNoteGrid(sixteenths,true);
        constexpr auto quarter=mrs::ppq/4;
        const auto headY=static_cast<float>(PianoRoll::ruler+3);
        for(const bool leading:{true,false}){
            const auto edge=leading?left:right;
            const auto from=juce::Point<float>{roll.timelineX(edge)+(leading?1.f:-1.f),headY};
            const auto target=roll.clipTrimTarget(from);
            check(target.source&&target.source->id==id&&target.edge==(leading?-1:1),"Piano Roll trim bracket targets the clip edge");
            const auto to=from.translated(leading?26.f:-26.f,0.f);
            roll.mouseDown(mouse(from,from,juce::ModifierKeys::leftButtonModifier));
            roll.mouseDrag(mouse(to,from,juce::ModifierKeys::leftButtonModifier));
            check(snapshot()==original,"Clip trim preview does not edit the project");
            roll.mouseUp(mouse(to,from,0));
            const auto edited=snapshot();
            check(edited.start==(leading?left+quarter:left)&&edited.length==original.length-quarter&&
                  edited.source_offset==(leading?offset+quarter:offset)&&edited.notes==original.notes,
                  "Canvas trim snaps the chosen edge without stretching or changing source notes");
            check(fixture.app.undo()&&snapshot()==original,"One Undo restores the original MIDI clip");roll.sync();
        }
    }
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Drums");
    const auto id=d.app.create_midi_clip(track,0,16*mrs::ppq);
    mrs::DrumMapProfile map;map.id={"map"};map.name="Test kit";
    const mrs::DrumMapInstrument rack{{"rack"},"Rack Tom",{{{"rack-center"},"Center",48,{},{}},{{"rack-rim"},"Rimshot",82,1,{}}}};
    const mrs::DrumMapInstrument floor{{"floor"},"Floor Tom",{{{"floor-center"},"Center",43,{},{}}}};
    const mrs::DrumMapInstrument ride{{"ride"},"Ride",{{{"ride-bell"},"Bell",53,{},{}}}};
    map.categories={{{"toms"},"Toms",{rack,floor}},{{"cymbals"},"Cymbals",{ride}}};
    {
        auto compactMap=map;
        const mrs::DrumMapInstrument hh{{"hh"},"HH",{{{"closed"},"Closed",42,{},{}}}};
        compactMap.categories.push_back({{"hi-hat"},"Hi-Hat",{hh}});
        mrs::DrumMapBinding binding{compactMap,{}};DrumGridRows rows;rows.rebuild(&binding,{});
        const auto at=rows.index(42,0);
        check(at>0&&rows.rows[static_cast<std::size_t>(at)].depth==1&&rows.rows[static_cast<std::size_t>(at-1)].group==mrs::Id{"hi-hat"},"single Hi-Hat layer keeps note assignment");
        check(rows.rows[static_cast<std::size_t>(rows.index(53,0))].depth==2,"Cymbals keep nested instruments");
        binding.collapsed={{"hi-hat"}};rows.rebuild(&binding,{});
        check(rows.index(42,0)<0&&rows.index(53,0)>=0,"compact group folds independently");
        const auto& compact=rows.rows[static_cast<std::size_t>(rows.summaryIndex(42,0))];
        check(compact.instrumentHeader&&compact.articulations.size()==1&&compact.articulations.front().pitch==42,"compact leaf exposes its articulations");
    }
    map.categories.front().instruments.front().articulations.front().alternate_notes = {50};
    map.categories.front().color = 0xf07468;
    map.categories.front().instruments.back().color=0x53bce4;
    const mrs::MidiNote a{{"a"},0,240,50,100,0},b{{"b"},480,240,43,86,0},c{{"c"},960,240,53,110,0},u{{"u"},1440,240,99,86,0};
    d.app.set_midi_notes(id,{a,b,c,u});d.app.set_track_drum_map(track,mrs::DrumMapBinding{map,{}});
    MidiClipPanel editor(d,id);editor.setSize(1100,650);editor.setDrumMode(true);
    check(editor.pianoVelocity.isVisible(),"Drum Grid exposes the common Velocity button");
    if(!editor.velocity.isVisible())editor.pianoVelocity.onClick();
    check(editor.velocity.isVisible()&&ViewSettings::decode(d.view.encode()).midiVelocityOpen,"Drum Velocity shares persisted visibility");
    auto& roll=editor.roll;const auto original=d.project()->clips.front().midi->notes;
    check(!roll.noteRect(a).isEmpty()&&!roll.noteRect(u).isEmpty(),"mapped and unmapped notes visible");
    check(roll.drumLayout().index(48,0)==roll.drumLayout().index(50,0),"default and alternate share one row");
    editor.noteColors.setSelectedId(3,juce::sendNotificationSync);
    check(roll.noteColour(a,d.project()->clips.front()).getARGB()==0xfff07468u && editor.currentTrack(*d.project())->midi_note_color_mode==mrs::MidiNoteColorMode::instrument,"third mode inherits category RGB and persists on track");
    const auto heightBefore=roll.rowHeight;
    for(float height:{8.f,18.f,32.f}){roll.rowHeight=height;roll.sync();check(std::abs(roll.noteRect(a).getHeight()-height)<.01f&&std::abs(roll.noteRect(a).getWidth()-height)<.01f,"drum diamond follows row height");}
    roll.rowHeight=heightBefore;roll.sync();
    const auto alphaRange=[&](int mode){editor.noteColors.setSelectedId(mode,juce::sendNotificationSync);const auto p=d.project();return int(roll.displayedNoteColour(a,p->clips.front(),true,127).getAlpha())-int(roll.displayedNoteColour(a,p->clips.front(),true,1).getAlpha());};
    const int velocityRange=alphaRange(1),clipRange=alphaRange(2),instrumentRange=alphaRange(3);
    check(std::abs(clipRange-velocityRange*1.1f)<=1.f&&clipRange==instrumentRange,"ten percent wider velocity alpha range for fixed RGB modes");
    check(roll.noteColour(b,d.project()->clips.front()).getARGB()==0xff53bce4u && editor.currentTrack(*d.project())->midi_drum_mode,"instrument overrides category and drum mode persists on track");
    editor.noteColors.setSelectedId(1,juce::sendNotificationSync);
    check(roll.noteColour(a,d.project()->clips.front(),1).getARGB()==0xffb76cf0u&&roll.noteColour(a,d.project()->clips.front(),127).getARGB()==0xffef4545u,"Drum velocity uses Piano violet/red endpoints");
    // Restore the Instrument color fixture for the existing track-switch regression.
    editor.noteColors.setSelectedId(3,juce::sendNotificationSync);
    check(editor.currentTrack(*d.project())->midi_note_color_mode==mrs::MidiNoteColorMode::instrument,"Velocity palette check restores Instrument color");
    roll.selectVisible();check(roll.selected.size()==4,"select all visible");
    roll.toggleDrumGroup({"rack"});check(roll.noteRect(a).isEmpty()&&!roll.noteRect(b).isEmpty()&&!roll.noteRect(c).isEmpty(),"independent instrument fold");
    check(roll.selected.contains("a")&&d.project()->clips.front().midi->notes==original,"fold keeps displayed selection and events");
    const int foldedRow=roll.drumLayout().summaryIndex(50,0);
    check(foldedRow>=0 && roll.drumLayout().rows[static_cast<std::size_t>(foldedRow)].group==mrs::Id{"rack"},"folded alternate note projects onto instrument header only");
    d.resetDevice();
    for(float height:{8.f,18.f,32.f}){roll.rowHeight=height;roll.sync();check(std::abs(roll.displayedNoteRect(a).getHeight()-height)<.01f,"folded diamond follows row height");}
    roll.rowHeight=heightBefore;roll.sync();
    const auto foldedPoint=roll.displayedNoteRect(a).getCentre();
    const auto foldedEvent=[&](int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),foldedPoint,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),foldedPoint,juce::Time::getCurrentTime(),1,false);};
    roll.selected.clear();roll.mouseDown(foldedEvent(juce::ModifierKeys::leftButtonModifier));
    check(roll.selected.contains(a.id.value)&&roll.auditionPitch()==a.pitch,"folded diamond selects and auditions the actual alternate note");
    roll.mouseUp(foldedEvent(0));roll.selected={a.id.value,b.id.value};
    editor.velocity.begin({foldedPoint.x-editor.viewport.getViewPositionX(),static_cast<float>(editor.velocity.getHeight()-4)-a.velocity/127.f*std::max(1,editor.velocity.getHeight()-9)});
    check(editor.velocity.originalVelocity.size()==2&&editor.velocity.originalVelocity.contains(a.id.value),"folded diamond has a velocity handle and joins the selected group");
    editor.velocity.drag(-4.f);editor.velocity.commit();
    const auto editedFold=d.project()->clips.front().midi->notes;
    check(editedFold[0].velocity>a.velocity&&editedFold[1].velocity>b.velocity&&editedFold[2]==c,"mixed folded and open selection edits velocity only");
    check(d.app.undo(),"undo folded velocity group");roll.sync();check(roll.notes==original,"undo restores folded group velocities");
    // Folded instrument notes are editable in time, not by vertical dragging.
    {
        roll.selected.clear();
        const auto from=roll.displayedNoteRect(a).getCentre(),to=from.translated(roll.beatWidth,2*roll.rowHeight);
        const auto event=[&](juce::Point<float> pt,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),from,juce::Time::getCurrentTime(),1,true);};
        const auto before=*d.project();
        roll.mouseDown(event(from,juce::ModifierKeys::leftButtonModifier));roll.mouseDrag(event(to,juce::ModifierKeys::leftButtonModifier));
        check(*d.project()==before,"folded drag is a preview");roll.mouseUp(event(to,0));
        const auto moved=d.project()->clips.front().midi->notes;const auto at=std::find_if(moved.begin(),moved.end(),[&](const auto& n){return n.id==a.id;});
        auto expected=a;expected.start+=mrs::ppq;
        check(at!=moved.end()&&*at==expected,"folded drag moves time only, retains alternate and channel");
        check(d.app.undo()&&*d.project()==before,"folded drag Undo exact");roll.sync();
        const auto& header=roll.drumLayout().rows[static_cast<std::size_t>(roll.drumLayout().summaryIndex(a.pitch,a.channel))];
        check(header.instrumentHeader&&header.articulations.size()==2&&header.articulations[0].name=="Center"&&header.articulations[1].name=="Rimshot","folded instrument offers only own articulations");
        const auto rim=header.articulations[1];
        check(rim.pitch==82&&rim.channelFor(0)==1,"articulation choice resolves explicit MIDI channel");
        const auto source=d.project()->clips.front();
        check(roll.applyFoldedArticulation(source,a.id,a.start,rim),"folded articulation move");
        auto changed=a;changed.pitch=82;changed.channel=1;
        check(d.project()->clips.front().midi->notes.front()==changed,"articulation move changes only pitch/channel");
        check(d.app.undo()&&*d.project()==before,"articulation move Undo exact");roll.sync();
        check(roll.applyFoldedArticulation(d.project()->clips.front(),{},4*mrs::ppq,rim),"insert on folded instrument");
        const auto inserted=d.project()->clips.front().midi->notes.back();
        check(inserted.start==4*mrs::ppq&&inserted.pitch==82&&inserted.channel==1&&inserted.velocity==100,"folded insert uses chosen address");
        check(d.app.undo()&&*d.project()==before,"folded insert Undo exact");roll.sync();
    }
    roll.selected={a.id.value};roll.erase();check(d.project()->clips.front().midi->notes==std::vector<mrs::MidiNote>{b,c,u},"delete selected folded instrument note");
    check(d.app.undo(),"undo folded delete");roll.sync();check(roll.notes==original&&roll.noteRect(a).isEmpty(),"undo retains fold");
    const auto transferFolded=[&]{
        const auto target=d.app.create_midi_clip(track,16*mrs::ppq,4*mrs::ppq);roll.sync();
        const auto snapshot=*d.project();
        for(bool copy:{false,true}){
            roll.selected={a.id.value,b.id.value};
            auto from=roll.displayedNoteRect(a).getCentre(),to=from.translated(17*roll.beatWidth,roll.rowHeight);
            auto ev=[&](juce::Point<float> pt,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),from,juce::Time::getCurrentTime(),1,true);};
            const int mods=juce::ModifierKeys::leftButtonModifier|(copy?juce::ModifierKeys::altModifier:0);
            roll.mouseDown(ev(from,mods));roll.mouseDrag(ev(to,mods));roll.mouseUp(ev(to,0));
            const auto p=d.project();
            const auto& received=std::ranges::find(p->clips,target,&mrs::Clip::id)->midi->notes;
            check(received.size()==2&&roll.notes.size()==(copy?4U:2U),"folded group transfer");
            auto expected=std::vector<mrs::MidiNote>{a,b};
            for(size_t i=0;i<2;++i){
                expected[i].start+=mrs::ppq;
                if(copy)expected[i].id=received[i].id;
            }
            check(received==expected,"folded transfer preserves addresses, spacing and velocity");
            check(d.app.undo()&&*d.project()==snapshot,"Undo folded group transfer");roll.sync();
        }
        check(d.app.undo(),"remove transfer fixture");roll.sync();
    };
    transferFolded();
    roll.toggleDrumGroup({"toms"});
    transferFolded();
    {
        const auto& group=roll.drumLayout().rows[static_cast<std::size_t>(roll.drumLayout().summaryIndex(a.pitch,a.channel))];
        check(!group.instrumentHeader&&group.articulations.empty(),"Toms group has no direct articulation menu");
        roll.selected={a.id.value,b.id.value};const auto before=*d.project();roll.erase();check(*d.project()==before,"aggregate group notes stay protected");
    }
    roll.toggleDrumGroup({"toms"});check(roll.noteRect(a).isEmpty()&&!roll.noteRect(b).isEmpty(),"parent retains nested fold state");
    editor.foldAll(true);check(roll.noteRect(c).isEmpty()&&!roll.noteRect(u).isEmpty()&&roll.allDrumGroupsFolded(),"collapse all retains unmapped access");
    editor.foldAll(false);check(!roll.noteRect(a).isEmpty()&&!roll.noteRect(c).isEmpty()&&!roll.allDrumGroupsFolded(),"expand all returns mapped notes");
    const auto headerClick=[&]{
        const auto point=roll.drumFoldButtonBounds().getCentre().toFloat();
        roll.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&roll,&roll,
            juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,false));
    };
    headerClick();check(roll.allDrumGroupsFolded()&&roll.noteRect(c).isEmpty(),"drum header icon collapses all");
    headerClick();check(!roll.allDrumGroupsFolded()&&!roll.noteRect(c).isEmpty(),"drum header icon expands all");
    for(const auto& note:original){
        const auto tickX=roll.railWidth()+static_cast<float>(roll.clip.start+note.start-roll.clip.source_offset)/mrs::ppq*roll.beatWidth;
        check(std::abs(roll.noteRect(note).getCentreX()-tickX)<.01f,"diamond centre aligns with the MIDI onset");
    }
    roll.selected.clear();
    const juce::Point<float> velocityHandle{roll.noteRect(b).getCentreX()-editor.viewport.getViewPositionX(),static_cast<float>(editor.velocity.getHeight()-4)-b.velocity/127.f*std::max(1,editor.velocity.getHeight()-9)};
    editor.velocity.begin(velocityHandle);
    check(editor.velocity.grabbed && editor.velocity.preview==b.velocity && d.project()->clips.front().midi->notes==original,"grabbing does not jump or edit MIDI");
    check(roll.selected==std::set<std::string>{b.id.value},"Drum velocity handle selects the matching note immediately");
    editor.velocity.drag(-8.f);
    check(editor.velocity.preview>b.velocity && d.project()->clips.front().midi->notes==original,"velocity drag remains a local preview");
    editor.velocity.commit();
    check(d.project()->clips.front().midi->notes[1].velocity!=b.velocity&&d.project()->clips.front().midi->notes[0]==a,"velocity edit is isolated");
    check(d.app.undo(),"undo velocity");roll.sync();check(roll.notes==original,"undo restores original events");
    editor.velocity.begin(velocityHandle,true); editor.velocity.drag(-6.f); editor.velocity.commit();
    const auto grouped=d.project()->clips.front().midi->notes;
    check(grouped[1].velocity>b.velocity && grouped[1].velocity==grouped[3].velocity && grouped[0]==a && grouped[2]==c,"Shift drag applies only to original velocity peers");
    check(d.app.undo(),"undo grouped velocity in one step");roll.sync();check(roll.notes==original,"group undo restores all events");
    // Match Piano Roll marquee and atomic Velocity edits across neighbouring clips.
    {
        const auto neighbourId=d.app.create_midi_clip(track,16*mrs::ppq,4*mrs::ppq);
        auto neighbour=b;neighbour.id=mrs::new_id();neighbour.start=mrs::ppq;d.app.set_midi_notes(neighbourId,{neighbour});
        roll.beatWidth=24.f;roll.sync();editor.viewport.setViewPosition(0,0);
        const auto adjacent=std::find_if(roll.contextClips.begin(),roll.contextClips.end(),[&](const auto& value){return value.id==neighbourId;});
        check(adjacent!=roll.contextClips.end(),"Drum neighbour clip fixture");
        const auto ax=editor.velocity.xForNote(b),nx=editor.velocity.xForNote(neighbour,*adjacent->midi),ay=editor.velocity.yForValue(b.velocity);
        const auto snapshot=*d.project();const auto revision=d.app.services().projects->state().revision;
        const auto noteFrom=roll.eventRect(neighbour,*adjacent->midi).getCentre().translated(12.f,-5.f);
        const auto noteTo=roll.noteRect(b).getCentre().translated(-12.f,5.f);
        const auto noteMouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),noteFrom,juce::Time::getCurrentTime(),1,true);};
        roll.mouseDown(noteMouse(noteFrom,juce::ModifierKeys::leftButtonModifier));roll.mouseDrag(noteMouse(noteTo,juce::ModifierKeys::leftButtonModifier));roll.mouseUp(noteMouse(noteTo,0));
        check(roll.selected.contains(b.id.value)&&roll.selected.contains(neighbour.id.value)&&editor.id==id&&*d.project()==snapshot,"Drum note marquee spans clips without changing active clip or project");
        const juce::Point<float> from{nx+10,ay-10},to{ax-8,ay+3};
        editor.velocity.begin(from);check(editor.velocity.selecting,"Drum velocity supports marquee");
        editor.velocity.selectTo(to);editor.velocity.commit();
        check(roll.selected.contains(b.id.value)&&roll.selected.contains(neighbour.id.value)&&*d.project()==snapshot,"Drum velocity selects active and neighbouring notes");
        const auto selection=roll.selected;
        editor.velocity.begin({nx,ay});check(editor.velocity.grabbed&&editor.velocity.originalVelocity.size()==selection.size(),"Cross-clip drum velocity group is shared");
        editor.velocity.drag(-4.f);check(*d.project()==snapshot,"Cross-clip drum velocity preview is non-destructive");editor.velocity.commit();
        auto normalized=*d.project();
        for(auto& source:normalized.clips)if(source.midi)for(auto& n:source.midi->notes)if(selection.contains(n.id.value)){
            const auto originalClip=std::find_if(snapshot.clips.begin(),snapshot.clips.end(),[&](const auto& old){return old.id==source.id;});
            check(originalClip!=snapshot.clips.end(),"Velocity preserves clip identity");
            const auto old=std::find_if(originalClip->midi->notes.begin(),originalClip->midi->notes.end(),[&](const auto& note){return note.id==n.id;});
            check(old!=originalClip->midi->notes.end()&&n.velocity>old->velocity,"Selected drum velocity increases");n.velocity=old->velocity;
        }
        check(normalized==snapshot&&d.app.services().projects->state().revision==revision+1,"One atomic drum velocity command");
        check(d.app.undo()&&*d.project()==snapshot,"One Undo restores drum clips");
        check(d.app.redo(),"Redo cross-clip drum velocity");check(d.app.undo(),"Restore cross-clip fixture");
        d.app.remove_clips({neighbourId});roll.beatWidth=96.f;roll.sync();editor.viewport.setViewPosition(0,0);
    }
    d.view.midiFollowPlayhead=true;
    { const auto savedView=ViewSettings::decode(d.view.encode()); MidiClipPanel reopened(d,id);
      check(savedView.midiFollowPlayhead && reopened.roll.drums && reopened.follow.getToggleState(),"editor restores drum mode and follow toggle"); }
    editor.controllerLane.setVisible(true); editor.resized();
    const auto preferredVelocity=editor.velocityHeight;
    const auto preferredControllers=editor.laneHeight;
    editor.foldAll(true);
    const int expectedGridHeight=roll.getHeight()+editor.viewport.getScrollBarThickness();
    check(editor.viewport.getHeight()==expectedGridHeight && editor.blockDivider.getY()==editor.viewport.getBottom() &&
          editor.velocity.getHeight()>preferredVelocity && editor.velocityHeight==preferredVelocity && editor.laneHeight==preferredControllers,
          "short folded grid fills spare height with Velocity without changing saved sizes");
    editor.foldAll(false);
    check(editor.viewport.getHeight()>expectedGridHeight && editor.velocityHeight==preferredVelocity && editor.laneHeight==preferredControllers,
          "unfolding immediately recovers room for drum rows");
    const int beforeTop=editor.blockDivider.getY(), beforeCC=editor.controllerLane.getHeight();
    editor.setBlockHeight(editor.velocity.getHeight()+beforeCC+32);
    check(editor.blockDivider.getY()==beforeTop-32 && editor.controllerLane.getHeight()==beforeCC,"top splitter grows total lanes upwards");
    const int resizedTop=editor.blockDivider.getY();
    editor.setLaneHeight(beforeCC+16);
    check(editor.blockDivider.getY()==resizedTop && editor.controllerLane.getHeight()==beforeCC+16,"internal splitter redistributes fixed total height");
    editor.saveMidiLaneHeights();
    const auto savedSizes=ViewSettings::decode(d.view.encode());
    { MidiClipPanel reopened(d,id);reopened.setSize(1100,650);
      check(reopened.velocity.getHeight()==editor.velocity.getHeight() && savedSizes.midiVelocityHeight==editor.velocity.getHeight() &&
            savedSizes.midiControllerHeight==editor.controllerLane.getHeight(),"saved lane sizes survive reopening and preference round-trip"); }
    auto image=editor.createComponentSnapshot(editor.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
    auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("drum-grid-smoke.png").createOutputStream();
    check(stream&&stream->setPosition(0)&&stream->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(image,*stream),"write Drum Grid preview");
    editor.setDrumMode(false);check(roll.railWidth()==PianoRoll::keys&&roll.notes==original,"Piano Roll round trip");
    editor.setDrumMode(true);editor.foldAll(true);
    const auto bytes=mrs::persistence::encode(d.app.snapshot());const auto restored=mrs::persistence::decode_project(bytes);
    check(restored.project==*d.project()&&restored.project.clips.front().midi->notes==original,"project round trip preserves folds and events");
    editor.foldAll(false);
    const auto click=[&](juce::Point<float> point,int modifiers){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(modifiers),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,false);};
    constexpr int velocityMods=juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier;
    roll.selected={a.id.value,b.id.value};
    const auto grab=roll.noteRect(b).getCentre();
    roll.mouseDown(click(grab,velocityMods));roll.mouseDrag(click(grab.translated(3.f,-12.f),velocityMods));
    roll.mouseUp(click(grab.translated(3.f,-12.f),0));
    auto expected=original;expected[0].velocity+=8;expected[1].velocity+=8;
    check(roll.notes==expected,"Ctrl+Shift changes selected velocities without moving note starts or pitches");
    check(d.app.undo(),"undo Ctrl+Shift velocity");roll.sync();
    roll.selected={b.id.value};roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
    auto rowMove=original;rowMove[1].pitch=82;rowMove[1].channel=1;
    check(roll.notes==rowMove,"Up follows the preceding articulation across an instrument header and takes its MIDI channel");
    check(d.app.undo(),"undo Up articulation move");roll.sync();
    roll.selected={a.id.value};roll.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    rowMove=original;rowMove[0].pitch=82;rowMove[0].channel=1;
    check(roll.notes==rowMove,"Down follows the next articulation rather than the next MIDI pitch");
    check(d.app.undo(),"undo Down articulation move");roll.sync();
    check(MidiClipPanel::followedScrollX(105,100,100,500)==100 && MidiClipPanel::followedScrollX(200,100,100,500)==188 &&
          MidiClipPanel::followedScrollX(0,100,100,500)==0 && MidiClipPanel::followedScrollX(700,500,100,500)==500,"follow page and loop wrap clamp without redundant scroll");
    const auto p=roll.noteRect(a).getCentre().withX(roll.railWidth()+4*roll.beatWidth);
    roll.mouseDoubleClick(click(p,juce::ModifierKeys::leftButtonModifier));
    check(roll.notes.size()==5&&std::any_of(roll.notes.begin(),roll.notes.end(),[](const auto& note){return note.pitch==48&&note.start==4*mrs::ppq;}),"double click creates mapped note at snap grid");
    check(d.app.undo(),"undo creation");roll.sync();
    auto dense=original;for(int i=0;i<4096;++i)dense.push_back({{"dense-"+std::to_string(i)},i*3,3,i%128,84,0});
    d.app.set_midi_notes(id,std::move(dense));roll.sync();roll.selectVisible();
    check(roll.selected.size()==4100,"dense clip complete selection");editor.foldAll(true);
    check(roll.selected.size()==4100&&roll.notes.size()==4100,"dense fold keeps all displayed hits selected");
    editor.viewport.setViewPosition(200,480);editor.alignControllers();
    check(editor.viewport.getViewPositionX()>0&&editor.viewport.getViewPositionY()>0,"dense grid scrolls on both axes");
    // Same panel is reused by both the attached and separate editor.
    const auto keys=d.app.add_instrument_track("Keys");
    const auto keysClip=d.app.create_midi_clip(keys,20*mrs::ppq,2*mrs::ppq);
    const auto otherDrumClip=d.app.create_midi_clip(track,24*mrs::ppq,2*mrs::ppq);
    editor.activate(keysClip);check(!roll.drums&&editor.noteColors.getSelectedId()==1,"new track defaults to Piano Roll and Velocity colors, not previous track mode");
    editor.noteColors.setSelectedId(2,juce::sendNotificationSync);
    editor.activate(otherDrumClip);check(roll.drums&&editor.noteColors.getSelectedId()==3,"another clip on the same drum track restores Drum Grid and Instrument color");
    editor.activate(keysClip);check(!roll.drums&&editor.noteColors.getSelectedId()==2,"track switch restores Piano Roll and Clip color");
    editor.setDrumMode(true);check(roll.drums,"explicit grid on another track");
    editor.setDrumMode(false);check(!roll.drums,"explicit Piano Roll on second track");
    check(d.app.undo(),"undo track presentation");editor.restoreDrumMode();check(roll.drums,"undo restores active editor mode");
    check(d.app.redo(),"redo track presentation");editor.restoreDrumMode();check(!roll.drums,"redo restores active editor mode");
    editor.activate(id);check(roll.drums,"changing the second track does not affect original drum track");
    const auto views=mrs::persistence::decode_project(mrs::persistence::encode(d.app.snapshot())).project;
    const auto mode=[&](const auto& trackId){return std::find_if(views.tracks.begin(),views.tracks.end(),[&](const auto& t){return t.id==trackId;})->midi_drum_mode;};
    check(mode(track)&&!mode(keys),"project archive restores independent track presentations");
    const auto colors=[&](const auto& trackId){return std::find_if(views.tracks.begin(),views.tracks.end(),[&](const auto& t){return t.id==trackId;})->midi_note_color_mode;};
    check(colors(track)==mrs::MidiNoteColorMode::instrument&&colors(keys)==mrs::MidiNoteColorMode::clip,"project archive restores independent note colors");
    d.app.remove_clips({id});editor.setDrumMode(false);check(!roll.isEnabled(),"switch safely refused after clip deletion");
}
#endif

void controllerScrollSmoke(){
    auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Scroll fixture");
    const auto id=d.app.create_midi_clip(track,4*mrs::ppq,32*mrs::ppq);
    mrs::MidiNote note;note.id=mrs::new_id();note.start=8*mrs::ppq;note.length=mrs::ppq;note.pitch=60;d.app.set_midi_notes(id,{note});
    mrs::MidiChannelEvent point;point.id=mrs::new_id();point.kind=2;point.data1=64;point.data2=100;point.start=note.start;d.app.set_midi_events(id,{point});
    const mrs::Timeline timeline(d.project()->time,d.project()->sample_rate);
    d.app.trim_clip(id,timeline.to_samples(6*mrs::ppq),timeline.to_samples(36*mrs::ppq));
    d.view.controllersOpen=true;MidiClipPanel editor(d,id);editor.setSize(1000,800);editor.resized();
    auto& lane=editor.controllerLane;auto& graph=lane.graph;auto& viewport=editor.viewport;auto& roll=editor.roll;
    const auto before=*d.project();const auto revision=d.app.services().projects->state().revision;
    auto mouse=[](juce::Component& c,juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&c,&c,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,false);};
    auto scroll=[&](float dx,float dy,int mods){juce::MouseWheelDetails w{};w.deltaX=dx;w.deltaY=dy;graph.mouseWheelMove(mouse(graph,lane.plot().getCentre(),mods),w);};
    auto aligned=[&]{const auto noteX=roll.getX()+editor.viewport.getX()+roll.noteRect(note).getX();const auto pointX=lane.getX()+graph.getX()+lane.point(point).x;check(std::abs(noteX-pointX)<.1f,"controller/note pixels share timeline");};
    aligned();const int x=viewport.getViewPositionX(),y=viewport.getViewPositionY();scroll(0,-.5f,juce::ModifierKeys::shiftModifier);check(viewport.getViewPositionX()==x+80&&viewport.getViewPositionY()==y,"lane Shift-wheel pans shared time");aligned();
    scroll(0,.5f,juce::ModifierKeys::shiftModifier);check(viewport.getViewPositionX()==x,"lane wheel pans both directions");scroll(-.5f,0,0);check(viewport.getViewPositionX()==x+80,"native horizontal wheel pans shared time");aligned();
    const auto noteTick=7*mrs::ppq+mrs::ppq/4;
    const auto testX=roll.timelineX(noteTick)-viewport.getViewPositionX();
    check(lane.tickAt(testX)==roll.snapTime(noteTick)-roll.clip.start+roll.clip.source_offset,"controller Snap follows note grid at scrolled trimmed offset");
    const float timeScale=roll.beatWidth;const double anchor=lane.viewFirst+lane.viewLength*.5;scroll(0,.25f,juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier);check(roll.beatWidth>timeScale,"lane Ctrl-Shift-wheel time zoom");check(std::abs(anchor-lane.viewFirst-lane.viewLength*.5)<=mrs::ppq/roll.beatWidth,"time zoom keeps pointer anchor");aligned();
    for(juce::Component* pane:std::array<juce::Component*,2>{&editor.artLane,&editor.velocity}){
        juce::MouseWheelDetails w{};w.deltaY=.25f;
        const auto scale=roll.beatWidth;
        pane->mouseWheelMove(mouse(*pane,{300,40},juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier),w);
        check(roll.beatWidth>scale,"bottom pane Ctrl Shift zoom");aligned();
        const auto panX=viewport.getViewPositionX(),panY=viewport.getViewPositionY();
        w.deltaY=-.25f;
        pane->mouseWheelMove(mouse(*pane,{300,40},juce::ModifierKeys::shiftModifier),w);
        check(viewport.getViewPositionX()==panX+40&&viewport.getViewPositionY()==panY,"bottom pane Shift-wheel scrolls shared timeline");aligned();
        w.deltaY=0;w.deltaX=.25f;
        pane->mouseWheelMove(mouse(*pane,{300,40},0),w);
        check(viewport.getViewPositionX()==panX&&viewport.getViewPositionY()==panY,"bottom pane native horizontal wheel scrolls shared timeline");aligned();

    }
    const int oldY=viewport.getViewPositionY(),oldX=viewport.getViewPositionX();scroll(0,-.25f,0);check(viewport.getViewPositionX()==oldX&&viewport.getViewPositionY()>oldY,"plain lane wheel keeps vertical scroll");
    const float rows=roll.rowHeight;scroll(0,.25f,juce::ModifierKeys::ctrlModifier);check(roll.rowHeight>rows,"lane Ctrl-wheel keeps vertical zoom");aligned();
    scroll(0,1000,juce::ModifierKeys::shiftModifier);check(viewport.getViewPositionX()==0,"left scroll boundary");scroll(0,-1000,juce::ModifierKeys::shiftModifier);check(viewport.getViewPositionX()<=roll.getWidth()-viewport.getViewWidth(),"right scroll boundary");aligned();
    viewport.setViewPosition(x,y);editor.alignControllers();const auto p=lane.point(point);graph.mouseDown(mouse(graph,p,juce::ModifierKeys::leftButtonModifier));graph.mouseDrag(mouse(graph,p.translated(60,-10),juce::ModifierKeys::leftButtonModifier));scroll(0,-.25f,juce::ModifierKeys::shiftModifier);graph.mouseUp(mouse(graph,p,0));check(!lane.dragging&&lane.events==before.clips.front().midi->events,"scroll cancels point preview without commit");
    check(*d.project()==before&&d.app.services().projects->state().revision==revision,"scroll/zoom leave notes/controllers/history unchanged");
    viewport.setViewPosition(static_cast<int>(roll.noteRect(note).getX())-400,static_cast<int>(roll.noteRect(note).getY())-80);editor.alignControllers();aligned();
    for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-controller-scroll-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"controller scroll preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"controller scroll preview");}
}

void midiGrooveUiSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    auto desktopFixture=std::make_unique<Desktop>(true);auto& d=*desktopFixture;d.app.new_project(48000);d.app.disconnect();
    const auto track=d.app.add_instrument_track("Groove UI");
    const auto clip=d.app.create_midi_clip(track,0,4*mrs::ppq);
    auto editorFixture=std::make_unique<MidiClipPanel>(d,clip);auto& editor=*editorFixture;editor.setSize(1000,800);
    check(editor.grooveButton.isVisible()&&!editor.grooveButton.getBounds().isEmpty(),"#444 Groove enters via the shared toolbar");
    editor.setDrumMode(true,false);
    check(editor.grooveButton.isVisible()&&!editor.grooveButton.getBounds().isEmpty(),"#444 Drum Grid uses the shared Groove toolbar");
    const auto file=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-groove-ui",".txt");
    juce::TemporaryFile cleanup(file);
    const auto path=cleanup.getFile();
    const auto save=[&](const auto& groove,const std::string& replacedName){saveMidiGroove(path,groove,replacedName);};
    bool velocityApplied=false;
    auto manualFixture=std::make_unique<MidiGroovePanel>(d.theme,std::vector<midi_groove::Groove>{},false,MidiGroovePanel::Capture{},MidiGroovePanel::Apply{},save);auto& manual=*manualFixture;
    manual.create.onClick();
    manual.name.setText("Hi-hat accents");manual.length.setSelectedId(4,juce::sendNotificationSync);
    manual.grid.steps[0].velocity=95;manual.grid.steps[2].velocity=75;
    check(manual.perform(),"#444 manual Velocity-only groove saves with sparse steps");
    const auto saved=readMidiGrooves(path);
    check(saved.size()==1&&saved.front().steps.size()==4&&saved.front().steps[0].velocity==95&&
          !saved.front().steps[1].velocity&&!saved.front().steps[0].timing,"#444 local named library survives reopening with independent sparse values");
    auto restoredFixture=std::make_unique<MidiGroovePanel>(d.theme,saved,true,MidiGroovePanel::Capture{},
        [&](const auto& groove,bool timing,bool velocity,bool length){
            velocityApplied=!timing&&velocity&&!length&&groove.name=="Hi-hat accents";return velocityApplied;
        },save);auto& restored=*restoredFixture;
    restored.timing.setToggleState(false,juce::sendNotificationSync);
    check(restored.perform()&&velocityApplied,"#444 restored template applies Velocity without Timing");
    restored.velocity.setToggleState(false,juce::sendNotificationSync);
    check(!restored.perform(),"#444 all parameters disabled is a no-op");
    restored.edit.onClick();
    auto& editGrid=restored.grid;
    check(editGrid.isVisible()&&editGrid.steps[0].velocity==95,"#444 Edit opens the saved template in the note grid");
    const auto event=[&](juce::Point<float> point,juce::Point<float> down,int modifiers=juce::ModifierKeys::leftButtonModifier){
        const auto now=juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(modifiers),1.f,0.f,0.f,0.f,0.f,&editGrid,&editGrid,now,down,now,1,point!=down);
    };
    const auto drag=[&](juce::Point<float> from,juce::Point<float> to){
        editGrid.mouseDown(event(from,from));editGrid.mouseDrag(event(to,from));editGrid.mouseUp(event(to,from));
    };
    const auto slot=static_cast<float>(decltype(restored.grid)::slotWidth);
    const auto noteY=static_cast<float>(decltype(restored.grid)::notesTop+10);
    const auto barY=static_cast<float>(decltype(restored.grid)::velocityBottom-10);
    drag({slot-2.f,noteY},{slot+6.f,noteY});
    drag({slot*.5f+3.f,noteY},{slot*.5f+8.f,noteY});
    drag({slot*.5f,barY},{slot*.5f,barY-14.f});
    check(editGrid.steps[0].duration&&editGrid.steps[0].timing&&editGrid.steps[0].velocity!=95,
          "#444 grid end handle, note drag and velocity bar edit three independent values");
    // Shift precision through the real note-body mouse handlers. A 16th-note
    // grid has six ticks per pixel normally and 0.75 tick per pixel with Shift.
    const auto beforePrecision=editGrid.steps;
    const juce::Point<float> body{slot*.5f+3.f,noteY};
    const auto regularFlags=juce::ModifierKeys::leftButtonModifier;
    const auto fineFlags=regularFlags|juce::ModifierKeys::shiftModifier;
    editGrid.steps[0].timing=0;
    drag(body,body.translated(8.f,0.f));
    check(editGrid.steps[0].timing==48,"#444 ordinary note-body drag preserves existing sensitivity");
    editGrid.steps[0].timing=0;
    editGrid.mouseDown(event(body,body,fineFlags));
    const auto first=body.translated(8.f,0.f);
    editGrid.mouseDrag(event(first,body,fineFlags));
    check(editGrid.steps[0].timing==6,"#444 Shift note-body drag is eight times finer");
    editGrid.mouseDrag(event(first,body,regularFlags));
    check(editGrid.steps[0].timing==6,"#444 releasing Shift at the current pointer does not jump");
    const auto second=first.translated(4.f,0.f);
    editGrid.mouseDrag(event(second,body,regularFlags));
    check(editGrid.steps[0].timing==30,"#444 ordinary sensitivity resumes from the precise offset");
    editGrid.mouseDrag(event(second,body,fineFlags));
    check(editGrid.steps[0].timing==30,"#444 pressing Shift mid-drag does not jump");
    const auto third=second.translated(-1.f,0.f);
    editGrid.mouseDrag(event(third,body,fineFlags));editGrid.mouseUp(event(third,body,fineFlags));
    check(editGrid.steps[0].timing==29&&editGrid.steps[0].duration==beforePrecision[0].duration&&
          editGrid.steps[0].velocity==beforePrecision[0].velocity,"#444 single-tick Timing does not change End Note or Velocity");
    for(std::size_t i=1;i<beforePrecision.size();++i)
        check(editGrid.steps[i].timing==beforePrecision[i].timing&&editGrid.steps[i].duration==beforePrecision[i].duration&&
              editGrid.steps[i].velocity==beforePrecision[i].velocity,"#444 precise Timing leaves adjacent slots unchanged");
    // Ctrl-wheel interacts with the actual viewport and changes only the
    // horizontal projection, not the template's musical grid or attributes.
    const auto zoomBefore=editGrid.steps;
    juce::MouseWheelDetails zoomWheel{};zoomWheel.deltaY=1.f;
    const auto ctrlFlags=juce::ModifierKeys::ctrlModifier;
    for(int pass=0;pass<3;++pass){
        const auto pointer=juce::Point<float>{static_cast<float>(restored.rows.getViewPositionX())+120.f,noteY};
        editGrid.mouseWheelMove(event(pointer,pointer,ctrlFlags),zoomWheel);
    }
    check(editGrid.stepPixels()==320&&restored.rows.getViewPositionX()>0,
          "#444 Ctrl-wheel expands the horizontal step width and scrolls the viewport");
    const auto anchor=juce::Point<float>{static_cast<float>(restored.rows.getViewPositionX())+120.f,noteY};
    editGrid.mouseWheelMove(event(anchor,anchor,ctrlFlags),zoomWheel);
    check(editGrid.stepPixels()==640&&std::abs(static_cast<float>(restored.rows.getViewPositionX())-(anchor.x*2.f-120.f))<=1.f,
          "#444 zoom preserves the timeline position under the pointer away from the bounds");
    for(std::size_t i=0;i<zoomBefore.size();++i)
        check(editGrid.steps[i].timing==zoomBefore[i].timing&&editGrid.steps[i].duration==zoomBefore[i].duration&&
              editGrid.steps[i].velocity==zoomBefore[i].velocity,"#444 zoom never mutates the groove template");
    // The widened grid also reduces real mouse-drag sensitivity, rather
    // than merely scaling the artwork.
    restored.rows.setViewPosition(0,0);
    const auto zoomedBody=juce::Point<float>{320.f+29.f*640.f/240.f+3.f,noteY};
    drag(zoomedBody,zoomedBody.translated(8.f,0.f));
    check(editGrid.steps[0].timing==32&&editGrid.steps[0].duration==zoomBefore[0].duration&&
          editGrid.steps[0].velocity==zoomBefore[0].velocity,"#444 high-zoom drag provides finer real Timing without changing other attributes");
    editGrid.steps[0].timing=29;
    zoomWheel.deltaY=-1.f;
    for(int pass=0;pass<4;++pass){
        const auto pointer=juce::Point<float>{static_cast<float>(restored.rows.getViewPositionX())+120.f,noteY};
        editGrid.mouseWheelMove(event(pointer,pointer,ctrlFlags),zoomWheel);
    }
    check(editGrid.stepPixels()==decltype(restored.grid)::slotWidth,"#444 Ctrl-wheel returns to the default zoom");
    editGrid.setDrumMode(true);
    const auto drumPoint=juce::Point<float>{8.f+slot*.5f+static_cast<float>(*editGrid.steps[0].timing)*slot/static_cast<float>(mrs::ppq/4),
        static_cast<float>(decltype(restored.grid)::notesTop+13)};
    drag(drumPoint,drumPoint.translated(4.f,0.f));
    check(editGrid.steps[0].timing==53&&editGrid.steps[0].duration==zoomBefore[0].duration&&
          editGrid.steps[0].velocity==zoomBefore[0].velocity,"#444 Drum Grid diamond onset has its own timing hit target");
    editGrid.steps[0].timing=-mrs::ppq/8;
    const auto leftEdge=juce::Point<float>{8.f,static_cast<float>(decltype(restored.grid)::notesTop+13)};
    drag(leftEdge,leftEdge.translated(2.f,0.f));
    check(editGrid.steps[0].timing==-mrs::ppq/8+12&&editGrid.steps[0].duration==zoomBefore[0].duration&&
          editGrid.steps[0].velocity==zoomBefore[0].velocity,"#444 first diamond remains fully reachable at the earliest offset");
    editGrid.steps[0].timing=53;
    editGrid.setDrumMode(false);
    check(restored.perform(),"#444 Edit replaces the named template");
    const auto edited=readMidiGrooves(path);
    check(edited.size()==1&&edited.front().steps[0].duration==editGrid.steps[0].duration&&
          edited.front().steps[0].timing==editGrid.steps[0].timing&&edited.front().steps[0].velocity==editGrid.steps[0].velocity,
          "#444 duration, timing and velocity persist after editing and reopening");
    auto captureFixture=std::make_unique<MidiGroovePanel>(d.theme,edited,true,
        [](auto title,auto division,auto count)->std::optional<midi_groove::Groove>{
            auto groove=midi_groove::capture(std::move(title),division,count,0,{{0,85,42}});
            groove.sourceMeter=midi_groove::Meter{6,8};return groove;
        },MidiGroovePanel::Apply{},save);auto& capturePanel=*captureFixture;
    capturePanel.capture.onClick();capturePanel.name.setText("Length only");
    capturePanel.timing.setToggleState(false,juce::sendNotificationSync);
    capturePanel.velocity.setToggleState(false,juce::sendNotificationSync);
    capturePanel.endNote.setToggleState(true,juce::sendNotificationSync);
    check(capturePanel.perform(),"#444 From selection supports independent capture flags");
    const auto captures=readMidiGrooves(path);
    check(captures.size()==2&&!captures.back().steps[0].timing&&!captures.back().steps[0].velocity&&
          captures.back().steps[0].duration==42,"#444 From selection writes only the checked attributes");
    int explicitApplications=0;
    auto choiceFixture=std::make_unique<MidiGroovePanel>(d.theme,captures,true,MidiGroovePanel::Capture{},
        [&](const auto&,bool,bool,bool){++explicitApplications;return true;},save);auto& choicePanel=*choiceFixture;
    choicePanel.restoreApplyChoice("Length only",4);
    check(choicePanel.browser.getSelectedRow()==1&&choicePanel.endNote.getToggleState()&&
          !choicePanel.timing.getToggleState()&&!choicePanel.velocity.getToggleState(),
          "#444 menu restores last groove and its flags");
    std::string remembered;int rememberedFlags=0;
    choicePanel.applyChoiceChanged=[&](const std::string& named,int parameters){remembered=named;rememberedFlags=parameters;};
    check(choicePanel.browser.isVisible()&&choicePanel.browser.getRowHeight()==46&&
          choicePanel.getNumRows()==2&&choicePanel.grooveMetadata(captures.back()).contains("6/8")&&
          choicePanel.grooveMetadata(captures.back()).contains("1/16"),
          "#444 compact vertical list shows all grooves with their actual meter and grid");
    choicePanel.browser.selectRow(0);
    check(remembered=="Hi-hat accents"&&rememberedFlags==4&&explicitApplications==0&&
          choicePanel.grooveMetadata(captures.front()).contains("4 steps")&&!captures.front().sourceMeter,
          "#444 choosing a list row remembers it but does not apply; legacy meter remains unknown");
    // Compare the actual row painter in both editor modes. Use the same
    // stored pattern and verify a populated note/bar rather than a detached mock.
    const auto rowImage=[&](bool drumPreview){
        choicePanel.drums=drumPreview;
        juce::Image image(juce::Image::ARGB,416,46,true,juce::SoftwareImageType{});
        juce::Graphics graphics(image);choicePanel.paintListBoxItem(0,graphics,416,46,false);
        return image;
    };
    const auto brickImage=rowImage(false);
    const auto diamondImage=rowImage(true);
    const auto mark=177.f+static_cast<float>(static_cast<double>(*captures.front().steps.front().timing)/static_cast<double>(captures.front().grid))*66.f;
    check(brickImage.isValid()&&diamondImage.isValid()&&
          brickImage.getPixelAt(juce::roundToInt(mark)+5,9)!=diamondImage.getPixelAt(juce::roundToInt(mark)+5,9),
          "#444 Piano Roll shows note lengths while Drum Grid paints diamonds");
    check(diamondImage.getPixelAt(juce::roundToInt(mark),41)!=diamondImage.getPixelAt(243,41)&&
          choicePanel.previewOpacity(midi_groove::Step{0,127,{}})>choicePanel.previewOpacity(midi_groove::Step{0,1,{}}),
          "#444 compact velocity stems show populated velocity and note brightness follows accent strength");
    choicePanel.browser.selectRow(1);
    check(choicePanel.browser.getSelectedRow()==1&&remembered=="Length only"&&explicitApplications==0,
          "#444 navigating the vertical list does not apply");
    choicePanel.browser.selectRow(0);
    check(choicePanel.perform()&&explicitApplications==1,"#444 explicit Apply runs once after browsing");
    choicePanel.restoreApplyChoice("Missing groove",4);
    check(!choicePanel.perform()&&explicitApplications==1&&!choicePanel.confirm.isEnabled(),
          "#444 missing remembered default cannot apply another saved groove");
    choicePanel.browser.selectRow(0);
    check(choicePanel.browser.getSelectedRow()==0&&explicitApplications==1,
          "#444 explicit list navigation from no choice selects without applying");
    auto scrollLibrary=captures;
    while(scrollLibrary.size()<16){auto extra=captures.front();extra.name="Groove "+std::to_string(scrollLibrary.size());scrollLibrary.push_back(std::move(extra));}
    auto scrollFixture=std::make_unique<MidiGroovePanel>(d.theme,std::move(scrollLibrary),true,MidiGroovePanel::Capture{},
        [&](const auto&,bool,bool,bool){++explicitApplications;return true;},save,false);
    auto& scrollBrowser=scrollFixture->browser;
    scrollBrowser.selectRow(0);
    scrollBrowser.getViewport()->setViewPosition(0,6*scrollBrowser.getRowHeight());
    check(scrollBrowser.getViewport()->getViewPositionY()>0&&scrollBrowser.getSelectedRow()==0&&explicitApplications==1,
          "#444 scrolling a long list is vertical and does not change or apply the selection");
    const auto listWidth=scrollBrowser.getWidth(),listHeight=scrollBrowser.getHeight();
    scrollFixture->setSize(820,550);
    check(scrollBrowser.getWidth()>listWidth&&scrollBrowser.getHeight()>listHeight&&scrollBrowser.getRowHeight()==46,
          "#444 resize gives the pattern more horizontal space and displays more rows");
    choicePanel.setRemoveTemplate([&](const std::string& named){deleteMidiGroove(path,named);});
    std::string removed;
    choicePanel.templateRemoved=[&](const std::string& named){removed=named;};
    choicePanel.removeSaved.onClick();
    check(choicePanel.pendingDelete.has_value()&&readMidiGrooves(path).size()==2,"#444 first Delete click only asks for confirmation");
    choicePanel.cancelRemove.onClick();
    check(!choicePanel.pendingDelete&&readMidiGrooves(path).size()==2,"#444 cancel keeps both templates");
    choicePanel.deleteSaved("Length only");
    check(removed=="Length only"&&readMidiGrooves(path).size()==1&&readMidiGrooves(path).front().name=="Hi-hat accents",
          "#444 delete removes only the requested groove from the file");
    choicePanel.deleteSaved("Hi-hat accents");
    check(readMidiGrooves(path).empty(),"#444 deleting the last groove leaves a valid empty library");
    check(choicePanel.getNumRows()==0&&choicePanel.browser.getSelectedRow()<0&&
          !choicePanel.confirm.isEnabled()&&!choicePanel.perform(),
          "#444 empty library offers no implicit choice or Apply");

    using Kind=midi_groove::Kind;
    auto piano=captures.front();piano.name="Piano groove";piano.kind=Kind::pianoRoll;
    auto drumsPreset=captures.back();drumsPreset.name="Drum groove";drumsPreset.kind=Kind::drumGrid;
    auto legacy=piano;legacy.name="Legacy groove";legacy.kind=Kind::unassigned;
    midi_groove::Library categorized{{piano,drumsPreset,legacy},{{Kind::drumGrid,"Drums folder"}}};
    writeMidiGrooveLibrary(path,categorized);
    auto categoryFixture=std::make_unique<MidiGroovePanel>(d.theme,readMidiGrooveLibrary(path),true,MidiGroovePanel::Capture{},
        [&](const auto&,bool,bool,bool){++explicitApplications;return true;},save,false);
    auto& categories=*categoryFixture;
    categories.libraryChanged=[&](const auto& next){writeMidiGrooveLibrary(path,next);};
    categories.setRemoveTemplate([&](const auto& named){deleteMidiGroove(path,named);});
    check(categories.getNumRows()==2&&categories.getNameForRow(0)=="Piano groove"&&categories.getNameForRow(1)=="Legacy groove",
        "#444 category filters typed grooves while preserving old unassigned templates");
    check(categories.createFolder("Bass")&&categories.createFolder("Empty")&&categories.getNumRows()==5,
        "#444 create named empty folders, including a root drop target");
    const auto rowIndex=[&](const std::string& named){
        for(int i=0;i<categories.getNumRows();++i)if(categories.getNameForRow(i)==juce::String::fromUTF8(named.c_str()))return i;
        return -1;
    };
    const auto eventForRow=[&](int row,int initialRow){
        const auto point=juce::Point<float>{36.f,(row+.5f)*categories.browser.getRowHeight()};
        const auto down=juce::Point<float>{36.f,(initialRow+.5f)*categories.browser.getRowHeight()};
        const auto now=juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1.f,0.f,0.f,0.f,0.f,
            &categories.browser,&categories.browser,now,down,now,1,row!=initialRow);
    };
    categories.setSize(780,600);categories.browser.getViewport()->setViewPosition(0,0);
    const auto sourceRow=rowIndex("Piano groove"),folderRow=rowIndex("Bass");
    check(sourceRow>=0&&folderRow>=0,"#444 drag source and empty folder remain visible");
    categories.mouseDown(eventForRow(sourceRow,sourceRow));
    categories.mouseDrag(eventForRow(folderRow,sourceRow));
    categories.mouseUp(eventForRow(folderRow,sourceRow));
    auto organized=readMidiGrooveLibrary(path);
    check(organized.grooves.front().folder=="Bass"&&organized.folders.size()==3&&explicitApplications==1,
        "#444 dragging to an empty folder persists classification without applying any MIDI");
    check(categories.renameFolder("Bass","Keys")&&readMidiGrooveLibrary(path).grooves.front().folder=="Keys",
        "#444 renaming folder updates references atomically");
    categories.toggleFolder("Keys");
    check(rowIndex("Piano groove")<0,"#444 folding a folder hides only its templates");
    categories.toggleFolder("Keys");
    check(rowIndex("Piano groove")>=0&&categories.moveGroove("Piano groove",{}),
        "#444 unfolding and moving back to the library root");
    check(categories.moveGroove("Legacy groove","Keys")&&readMidiGrooveLibrary(path).grooves.back().kind==Kind::pianoRoll,
        "#444 dragging a legacy template into a category assigns the category without note changes");
    // Selecting Edit and changing its type keeps the template but moves it to the other list.
    categories.restoreApplyChoice("Piano groove",4);categories.edit.onClick();
    categories.kindBox.setSelectedId(static_cast<int>(Kind::drumGrid),juce::sendNotificationSync);
    check(categories.perform(),"#444 Edit changes the type while preserving the original musical data");
    organized=readMidiGrooveLibrary(path);
    check(organized.grooves.front().kind==Kind::drumGrid&&organized.grooves.front().steps[0].timing==piano.steps[0].timing&&
          organized.grooves.front().steps[0].velocity==piano.steps[0].velocity&&organized.grooves.front().steps[0].duration==piano.steps[0].duration,
        "#444 category and timing attributes survive file reopen");
    // Reopen with saved folders and verify deletion moves contents, not deletes them.
    auto drumCategoryFixture=std::make_unique<MidiGroovePanel>(d.theme,organized,true,MidiGroovePanel::Capture{},MidiGroovePanel::Apply{},save,true);
    auto& drumCategories=*drumCategoryFixture;
    check(drumCategories.getNumRows()==4&&drumCategories.getNameForRow(1)=="Piano groove"&&drumCategories.getNameForRow(2)=="Drum groove",
        "#444 Drum Grid sees only drum-category templates and its own folder");
    auto pianoCategoryFixture=std::make_unique<MidiGroovePanel>(d.theme,organized,true,MidiGroovePanel::Capture{},MidiGroovePanel::Apply{},save,false);
    auto& pianoCategories=*pianoCategoryFixture;
    pianoCategories.libraryChanged=[&](const auto& next){writeMidiGrooveLibrary(path,next);};
    pianoCategories.setRemoveTemplate([&](const auto& named){deleteMidiGroove(path,named);});
    check(pianoCategories.deleteFolder("Keys")&&readMidiGrooveLibrary(path).grooves.back().folder.empty()&&readMidiGrooveLibrary(path).grooves.size()==3,
        "#444 folder deletion never deletes its templates");
    deleteMidiGroove(path,"Drum groove");
    check(readMidiGrooveLibrary(path).folders.size()==2,"#444 deleting a groove preserves empty folders");

    struct GrooveFixtureDirectory {
        juce::File root;
        ~GrooveFixtureDirectory(){root.getChildFile("midi-grooves.txt").deleteFile();root.deleteFile();}
    } fixture{juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-groove-key","")};
    check(fixture.root.createDirectory().wasOk(),"#444 isolated shortcut fixture");
    d.prefsFile=std::filesystem::path(fixture.root.getChildFile("preferences.json").getFullPathName().toWideCharPointer());
    auto preset=captures.back();preset.steps.front().timing=7;preset.steps.front().velocity=110;preset.kind=Kind::pianoRoll;
    auto drumPreset=preset;drumPreset.name="Drum length";drumPreset.kind=Kind::drumGrid;drumPreset.steps.front().duration=84;
    saveMidiGroove(editor.grooveLibraryPath(),preset);
    saveMidiGroove(editor.grooveLibraryPath(),drumPreset);
    editor.rememberGrooveFor(false,"Length only",4);
    editor.rememberGrooveFor(true,"Drum length",4);
    d.view.midiGrooveWidth=640;d.view.midiGrooveHeight=440;
    const auto persisted=ViewSettings::decode(d.view.encode());
    check(persisted.lastMidiGroove=="Length only"&&persisted.midiGrooveParameters==4&&
          persisted.lastDrumGroove=="Drum length"&&persisted.drumGrooveParameters==4&&
          persisted.midiGrooveWidth==640&&persisted.midiGrooveHeight==440,
          "#444 independent category preferences and window size survive restart");
    const auto legacyPreferences=ViewSettings::decode("{\"version\":1,\"lastMidiGroove\":\"Legacy groove\",\"midiGrooveParameters\":2}");
    check(legacyPreferences.lastDrumGroove=="Legacy groove"&&legacyPreferences.drumGrooveParameters==2,
          "#444 legacy shared choice migrates without losing flags");
    d.view=persisted;
    const auto originalNote=mrs::MidiNote{mrs::new_id(),100,20,42,73,0};
    d.app.set_midi_notes(clip,{originalNote});editor.roll.sync();
    const auto originalRevision=d.app.services().projects->state().revision;
    check(editor.roll.keyPressed(juce::KeyPress('G'))&&d.app.services().projects->state().revision==originalRevision,
          "#444 shortcut with no selection is a no-op");
    editor.roll.selected={originalNote.id.value};
    check(editor.roll.keyPressed(juce::KeyPress('G')),"#444 G applies from the Drum Grid");
    editor.roll.sync();auto longer=originalNote;longer.length=84;
    check(editor.roll.notes.size()==1&&editor.roll.notes.front()==longer&&d.app.undo(),
          "#444 Drum Grid G applies its own remembered groove and supports undo");
    editor.setDrumMode(false,false);editor.roll.sync();editor.roll.selected={originalNote.id.value};longer.length=42;
    check(editor.roll.keyPressed(juce::KeyPress('G'))&&editor.roll.notes.front()==longer&&d.app.undo(),
          "#444 Piano Roll G applies its independent remembered groove");
    editor.rememberGrooveFor(false,"Drum length",4);
    editor.roll.sync();editor.roll.selected={originalNote.id.value};
    check(editor.roll.keyPressed(juce::KeyPress('G'))&&editor.roll.notes.front()==originalNote&&d.view.lastMidiGroove.isEmpty(),
          "#444 a hidden other-category template is never applied");
    editor.rememberGrooveFor(false,"Length only",4);
    deleteMidiGroove(editor.grooveLibraryPath(),"Length only");
    check(editor.roll.keyPressed(juce::KeyPress('G'))&&editor.roll.notes.front()==originalNote&&d.view.lastMidiGroove.isEmpty()&&d.view.lastDrumGroove=="Drum length",
          "#444 stale deleted selection clears without changing the other category");
    editor.openGroovePanel();
    check(editor.grooveWindow&&editor.grooveWindow->isVisible(),"#444 browser opens an actual resizable window");
    editor.grooveWindow->setContentComponentSize(740,480);
    editor.grooveWindow->closeButtonPressed();
    check(d.view.midiGrooveWidth==740&&d.view.midiGrooveHeight==480,"#444 closing remembers the actual resized browser");
    editor.openGroovePanel();
    check(editor.grooveWindow&&editor.grooveWindow->getContentComponent()->getWidth()==740&&
          editor.grooveWindow->getContentComponent()->getHeight()==480,"#444 reopening restores the resized browser");
    editor.closeGrooveWindow();

    check(path.replaceWithText("damaged archive"),"#444 damaged archive fixture");
    bool refused=false;
    try{save(saved.front(),saved.front().name);}catch(const std::exception&){refused=true;}
    check(refused&&path.loadFileAsString()=="damaged archive","#444 unreadable templates are not overwritten");
}

void noteEditorLayoutSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Layout fixture");
    const auto id=d.app.create_midi_clip(track,0,16*mrs::ppq);
    mrs::MidiNote n;n.id=mrs::new_id();n.start=2*mrs::ppq;n.pitch=60;n.length=mrs::ppq;
    auto lowest=n;lowest.id=mrs::new_id();lowest.pitch=0;
    d.app.set_midi_notes(id,{n,lowest});
    std::vector<mrs::MidiChannelEvent> events;for(int cc:{1,11,64}){mrs::MidiChannelEvent e;e.id=mrs::new_id();e.kind=2;e.data1=cc;e.data2=80;e.start=n.start;events.push_back(e);}d.app.set_midi_events(id,events);
    d.view.controllersOpen=true;MidiClipPanel editor(d,id);editor.setSize(1000,800);editor.setVisible(true);
    const auto before=*d.project();const auto revision=d.app.services().projects->state().revision;
    auto& lane=editor.controllerLane;auto& vp=editor.viewport;auto& roll=editor.roll;
    check(lane.channel.getSelectedId()==1&&lane.channel.getText()=="1","compact caption preserves MIDI channel selection");
    auto mouse=[](juce::Component& c,juce::Point<float> p,juce::Point<float> origin,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&c,&c,juce::Time::getCurrentTime(),origin,juce::Time::getCurrentTime(),1,true);};
    const auto checkBottomDock=[&]{
        const auto& scrollbar=vp.getHorizontalScrollBar();
        check(lane.getBottom()==editor.getHeight()&&lane.getY()==editor.divider.getBottom(),
              "controller pane reaches the editor bottom without a gap");
        check(vp.getBottom()==editor.divider.getY(),"piano roll ends at the divider without overlap or a gap");
        if(scrollbar.isVisible()){
            const auto point=vp.getPosition()+scrollbar.getBounds().getCentre();
            check(editor.getComponentAt(point)==&scrollbar,"horizontal scrollbar stays reachable above the divider");
        }
    };
    const auto bounds=vp.getBounds();const auto scroll=vp.getViewPosition();
    const auto lowestPoint=[&]{return editor.getLocalPoint(&roll,roll.noteRect(lowest).getCentre().toInt());};
    vp.setViewPosition(0,roll.getHeight());
    check(editor.getComponentAt(lowestPoint())==&roll,"lowest MIDI note is reachable with Controllers open");
    vp.setViewPosition(scroll);
    check(vp.getHorizontalScrollBar().isVisible(),"layout fixture has horizontal overflow");
    checkBottomDock();
    const float beatWidth=roll.beatWidth;
    roll.beatWidth=24.f;roll.sync();
    check(!vp.getHorizontalScrollBar().isVisible(),"zooming out removes horizontal overflow");
    checkBottomDock();
    roll.beatWidth=beatWidth;roll.sync();vp.setViewPosition(scroll);
    checkBottomDock();
    const auto origin=juce::Point<float>{300,10};
    editor.divider.mouseDown(mouse(editor.divider,origin,origin,juce::ModifierKeys::leftButtonModifier));
    editor.divider.mouseDrag(mouse(editor.divider,origin.translated(0,-120),origin,juce::ModifierKeys::leftButtonModifier));
    check(lane.getHeight()==300&&vp.getBounds()==bounds.withTrimmedBottom(120)&&vp.getViewPosition()==scroll,"growing the controller pane gives up roll height without changing its scroll origin");
    checkBottomDock();
    editor.divider.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));check(lane.getHeight()==180&&vp.getBounds()==bounds,"Escape restores both pane heights");
    editor.divider.keyPressed(juce::KeyPress(juce::KeyPress::upKey));check(lane.getHeight()==196&&vp.getBounds()==bounds.withTrimmedBottom(16),"keyboard resize updates both panes");
    vp.setViewPosition(0,roll.getHeight());
    editor.setLaneHeight(10000);
    check(editor.getComponentAt(lowestPoint())==&roll,"resizing at the bottom keeps the lowest note in view");
    editor.setLaneHeight(-100);check(lane.getHeight()==90,"controller pane minimum graph height");
    vp.setViewPosition(scroll);
    editor.setLaneHeight(220);
    check(editor.controllerKeys.size()==3&&editor.quickCC[0].getButtonText()=="Modulation"&&editor.quickCC[1].getButtonText()=="Expression"&&editor.quickCC[2].getButtonText()=="Sustain","named lanes derive from actual clip controllers");
    for(std::size_t i=0;i<editor.controllerKeys.size();++i){editor.quickCC[i].onClick();check(lane.currentLane()==editor.controllerKeys[i]&&lane.matches(events[i]),"quick CC selects correct lane");for(std::size_t j=0;j<editor.quickCC.size();++j)check(editor.quickCC[j].getToggleState()==(i==j),"CC button state follows lane");}
    lane.kind.setSelectedId(5,juce::sendNotificationSync);for(auto& b:editor.quickCC)check(!b.getToggleState(),"pitch bend clears CC toggle");
    lane.setEnabled(false);check(!lane.controlsContent().isEnabled(),"reparented controller form follows disabled state");lane.setEnabled(true);
    lane.selectCC(1);auto p=lane.point(events.front());lane.graph.mouseDown(mouse(lane.graph,p,p,juce::ModifierKeys::leftButtonModifier));lane.graph.mouseDrag(mouse(lane.graph,p.translated(50,-10),p,juce::ModifierKeys::leftButtonModifier));
    {
        auto image=lane.graph.createComponentSnapshot(lane.graph.getLocalBounds());
        auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-piano-point-held.png").createOutputStream();
        check(stream&&stream->setPosition(0)&&stream->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(image,*stream),"Piano Roll held value preview");
    }
    editor.quickCC[1].onClick();lane.graph.mouseUp(mouse(lane.graph,p,p,0));check(!lane.dragging&&lane.events==events,"switch CC cancels controller preview without commit");
    lane.selectCC(1);p=lane.point(events.front());lane.graph.mouseDown(mouse(lane.graph,p,p,juce::ModifierKeys::leftButtonModifier));lane.graph.mouseDrag(mouse(lane.graph,p.translated(40,-8),p,juce::ModifierKeys::leftButtonModifier));lane.controlsContent().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));lane.graph.mouseUp(mouse(lane.graph,p,p,0));check(!lane.dragging&&lane.events==events,"reparented form retains controller Escape route");
    const auto graphPoint=lane.getPosition()+lane.graph.getPosition()+lane.plot().getCentre().toInt();
    check(editor.getComponentAt(graphPoint)==&lane.graph,"automation pane retains hit testing");
    const auto exposed=juce::Point<int>{vp.getX()+100,vp.getY()+80};check(editor.getComponentAt(exposed)==&roll,"piano roll retains hit testing");
    const auto ccPoint=editor.divider.getPosition()+editor.quickCC.front().getBounds().getCentre();check(editor.getComponentAt(ccPoint)==&editor.quickCC.front(),"CC buttons own their hit region");
    const auto splitBounds=vp.getBounds();
    editor.details.onClick();check(editor.showDetails&&lane.isVisible(),"note fields coexist with controller lane");check(vp.getBounds()==splitBounds,"details do not shrink roll");
    editor.controllers.onClick();check(!lane.isVisible()&&!editor.divider.isVisible()&&vp.getBottom()==editor.getHeight(),"hiding automation gives the roll the full height");
    editor.controllers.onClick();check(vp.getBounds()==splitBounds,"reopening automation restores the split");
    editor.setSize(720,300);check(editor.sideViewport.getY()==editor.trackPicker.getBottom()+2&&editor.sideViewport.getBottom()<=editor.trackArm.getY()&&editor.sideBody.getHeight()>editor.sideViewport.getHeight(),"small editor scrolls all sidebar controls");
    editor.sideViewport.setViewPosition(0,10000);auto& form=lane.controlsContent();check(editor.sideViewport.getViewPositionY()>0&&form.getBottom()<=editor.sideBody.getHeight(),"controller controls reachable at sidebar bottom");
    roll.rowHeight=static_cast<float>(MidiClipPanel::maxRowHeight);roll.sync();vp.setViewPosition(0,roll.getHeight());
    editor.setLaneHeight(10000);
    checkBottomDock();
    const auto lowBounds=editor.getLocalArea(&roll,roll.noteRect(lowest).getSmallestIntegerContainer());
    check(lowBounds.getY()>=vp.getY()+PianoRoll::ruler&&editor.getComponentAt(lowestPoint())==&roll,
          "small editor at maximum zoom and lane height still exposes the full lowest pitch row");
    roll.rowHeight=18.f;roll.sync();
    editor.setSize(1000,800);editor.details.onClick();editor.sideViewport.setViewPosition(0,0);editor.setLaneHeight(220);
    vp.setViewPosition(0,static_cast<int>(roll.noteRect(n).getY())-100);editor.alignControllers();lane.selectCC(64);
    check(*d.project()==before&&d.app.services().projects->state().revision==revision,"layout/CC/resize preserve MIDI model and Undo revision");
    noteGridChecks(editor,d);
    for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-note-layout-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"note layout preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"note layout preview");}
    editor.setSize(720,300);editor.details.onClick();editor.sideViewport.setViewPosition(0,10000);
    vp.setViewPosition(0,roll.getHeight());
    auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-note-layout-small-preview.png").createOutputStream();check(stream!=nullptr,"small layout preview stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds(),true,1.f,juce::SoftwareImageType{}),*stream);
    auto* target=editor.getComponentAt(lowestPoint());
    check(target==&roll,"lowest note receives pointer input in the small editor");
    const auto from=roll.noteRect(lowest).getCentre(),to=from.translated(roll.beatWidth/4,0);
    const int left=juce::ModifierKeys::leftButtonModifier;
    target->mouseDown(mouse(*target,from,from,left));
    target->mouseDrag(mouse(*target,to,from,left));
    target->mouseUp(mouse(*target,to,from,0));
    check(std::any_of(roll.notes.begin(),roll.notes.end(),[&](const auto& note){return note.id==lowest.id&&note.pitch==0&&note.start==lowest.start+mrs::ppq/4;}),
          "lowest note can be moved with the controller pane open");
    d.app.undo();check(*d.project()==before,"Undo restores the lowest note and preserves controllers");
    // Real populated-lane catalogue, including arbitrary CCs and independent MIDI channels.
    auto many=events;
    for(int cc:{2,4,7,10,71,74,91,93,105}){auto e=events.front();e.id=mrs::new_id();e.data1=cc;many.push_back(e);}
    auto secondChannel=events.front();secondChannel.id=mrs::new_id();secondChannel.channel=2;many.push_back(secondChannel);
    for(int type:{3,4,5,6}){auto e=events.front();e.id=mrs::new_id();e.kind=type;e.data1=type==6?60:0;e.data2=type==5?64:70;if(type==3||type==4)e.data2=0;many.push_back(e);}
    auto repeated=events.front();repeated.id=mrs::new_id();repeated.start+=mrs::ppq;many.push_back(repeated);
    d.app.set_midi_events(id,many);editor.alignControllers();
    check(editor.controllerKeys.size()==17&&editor.controllerMenu.getNumItems()==17&&editor.controllerMenu.isVisible(),"controller overflow contains all distinct populated lanes, not all individual events");
    const auto chooseLane=[&](ControllerPanel::LaneKey key){const auto it=std::find(editor.controllerKeys.begin(),editor.controllerKeys.end(),key);check(it!=editor.controllerKeys.end(),"expected populated lane exists");editor.controllerMenu.setSelectedId(static_cast<int>(it-editor.controllerKeys.begin())+1,juce::sendNotificationSync);check(lane.currentLane()==key,"overflow selection changes graph type, channel and number");};
    chooseLane({2,2,1});check(lane.matches(secondChannel),"same CC on another channel selects independently");
    chooseLane({5,0,0});check(lane.matches(many[many.size()-3]),"Pitch Bend graph is selected");
    chooseLane({2,0,105});check(ControllerPanel::laneName(lane.currentLane())=="CC 105","unknown CC uses number");
    const auto other=d.app.create_midi_clip(track,20*mrs::ppq,4*mrs::ppq);
    auto expression=events[1];expression.id=mrs::new_id();expression.start=0;d.app.set_midi_events(other,{expression});
    editor.activate(other);
    check(editor.controllerKeys.size()==1&&lane.currentLane()==ControllerPanel::keyFor(expression)&&editor.quickCC[0].getButtonText()=="Expression","new clip replaces previous catalogue and selects populated lane");
    lane.selectCC(100);lane.position.setText("0");lane.value.setText("42");lane.add.onClick();
    check(editor.controllerKeys.size()==2&&std::find(editor.controllerKeys.begin(),editor.controllerKeys.end(),ControllerPanel::LaneKey{2,0,100})!=editor.controllerKeys.end(),"adding manual CC updates named catalogue");
    editor.activate(id);check(editor.controllerKeys.size()==17,"switching back restores original controller catalogue");

}

void pianoRoll214Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project(48000);
    const auto folder=juce::File::getCurrentWorkingDirectory(),fixture=folder.getChildFile("../../Release/mrs_vst3_fixture.vst3"),instrumentFile=folder.getChildFile("instrument.vst3");
    check(fixture.existsAsFile()&&fixture.copyFileTo(instrumentFile),"Isolated VST3 instrument fixture");
    const auto descriptor=mrs::processing::probe_vst3(instrumentFile.getFullPathName().toStdString()).front();
    mrs::NativeInsert synth;synth.id=mrs::new_id();synth.kind=mrs::InsertKind::vst3;synth.plugin_path=descriptor.path;synth.class_id=descriptor.class_id;synth.plugin_name=descriptor.name;
    const auto track=d.app.add_instrument_track("Piano / Ноты"),audio=d.app.add_audio_track("Native FX");d.app.set_inserts(track,{synth});
    mrs::NativeInsert gain;gain.id=mrs::new_id();gain.kind=mrs::InsertKind::gain;d.app.set_inserts(audio,{gain});
    const auto clipId=d.app.create_midi_clip(track,4*mrs::ppq,16*mrs::ppq);
    const std::vector<mrs::MidiNote> base{{mrs::new_id(),4*mrs::ppq,2*mrs::ppq,60,32,2},{mrs::new_id(),5*mrs::ppq,2*mrs::ppq,64,96,5},{mrs::new_id(),8*mrs::ppq,mrs::ppq,67,127,0}};
    d.app.set_midi_notes(clipId,base);
    const mrs::Timeline time(d.project()->time,d.project()->sample_rate);d.app.trim_clip(clipId,time.to_samples(6*mrs::ppq),time.to_samples(20*mrs::ppq));
    mrs::MidiChannelEvent cc;cc.id=mrs::new_id();cc.start=4*mrs::ppq;cc.kind=2;cc.data1=1;cc.data2=60;d.app.set_midi_events(clipId,{cc});d.app.set_clip_colors({clipId},0xb45df0);
    d.refresh(true);d.openInsert(audio,gain.id);check(!d.windows.empty(),"Native FX window");juce::Component::SafePointer<EditorWindow> native(d.windows.back().get());native->getProperties().set("mrs-pinned",true);
    MidiClipPanel editor(d,clipId);editor.setSize(1000,700);editor.setVisible(true);editor.resized();auto& roll=editor.roll;auto& vp=editor.viewport;
    check(editor.trackInstrument.isVisible()&&editor.trackInstrument.isEnabled()&&
          editor.getComponentAt(editor.trackInstrument.getBounds().getCentre())==&editor.trackInstrument,
          "Sidebar piano for the edited VST3 track is visible and clickable");
    editor.trackInstrument.onClick();check(d.windows.size()==2,"Sidebar piano opens the edited track instrument");
    juce::Component::SafePointer<EditorWindow> instrument(d.windows.back().get());instrument->getProperties().set("mrs-pinned",true);
    editor.trackInstrument.onClick();check(d.windows.size()==2&&d.windows.back().get()==instrument.getComponent(),"Sidebar piano raises the existing editor");
    const auto generation=d.app.insert_generation();
    const auto state=[&](){for(const auto& c:d.project()->clips)if(c.id==clipId)return c.midi->notes;throw std::runtime_error("Fixture clip missing");};
    const auto rev=[&](){return d.app.services().projects->state().revision;};
    const auto lifetime=[&](){check(d.app.insert_generation()==generation&&native&&native->isVisible()&&instrument&&instrument->isVisible(),"Note edit/history retains exact native/VST3 editors and DSP generation");for(const auto& c:d.project()->clips)if(c.id==clipId)check(c.midi->events==std::vector<mrs::MidiChannelEvent>{cc},"Note edits preserve controller events");};
    const auto selectGroup=[&](){roll.sync();roll.selected={base[0].id.value,base[1].id.value};};
    const auto undo=[&](const std::vector<mrs::MidiNote>& expected){check(d.app.history_preserves_plugins(false),"Toolbar Undo retains plugins");d.action(10);roll.sync();check(state()==expected,"One Undo restores complete note group");lifetime();};
    const auto mouse=[&](juce::Point<float> p,juce::Point<float> from,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,juce::Time::getCurrentTime(),from,juce::Time::getCurrentTime(),1,true);};
    const auto drag=[&](juce::Point<float> from,juce::Point<float> to,int mods){const auto revision=rev();roll.mouseDown(mouse(from,from,mods));roll.mouseDrag(mouse(to,from,mods));check(rev()==revision,"Drag remains local preview");roll.mouseUp(mouse(to,from,0));};
    const int left=juce::ModifierKeys::leftButtonModifier,shift=juce::ModifierKeys::shiftModifier,ctrl=juce::ModifierKeys::ctrlModifier,alt=juce::ModifierKeys::altModifier;
    check(roll.clip.source_offset==2*mrs::ppq,"Trimmed-source fixture");
    check(PianoRoll::noteName(60)=="C3"&&PianoRoll::noteName(61)=="C#3"&&PianoRoll::noteName(127)=="G8","Pitch labels use C3=60");
    auto sharp=base.front();sharp.pitch=61;
    const auto y=roll.noteRect(sharp).getCentreY();
    const auto originalScroll=vp.getViewPosition();
    vp.setViewPosition(0,static_cast<int>(y)-80);
    juce::Image initialKeyboard;
    for(const auto x:{0,173}){
        vp.setViewPosition(x,vp.getViewPositionY());
        check(vp.getViewPositionX()==x,"keyboard fixture can pan the timeline");
        const auto area=vp.getLocalBounds().withWidth(PianoRoll::keys).withTrimmedTop(PianoRoll::ruler).withHeight(108);
        const auto keyboard=vp.createComponentSnapshot(area,true,1.f,juce::SoftwareImageType{});
        const int keyY=static_cast<int>(y)-vp.getViewPositionY()-PianoRoll::ruler;
        check(keyboard.getPixelAt(8,keyY).getBrightness()<.35f&&keyboard.getPixelAt(38,keyY+3).getBrightness()>.8f,
              "a dark accidental covers only the left side of the white keys");
        if(x==0)initialKeyboard=keyboard;
        else for(int py=0;py<keyboard.getHeight();++py)for(int px=0;px<keyboard.getWidth();++px)
            check(keyboard.getPixelAt(px,py)==initialKeyboard.getPixelAt(px,py),"timeline scrolling never shows through the keyboard");
        const juce::Point<float> black{vp.getViewPositionX()+8.f,y},white{vp.getViewPositionX()+38.f,y+3.f};
        roll.mouseDown(mouse(black,black,left));check(roll.auditionPitch()==61,"short black key auditions C sharp");
        roll.mouseUp(mouse(black,black,0));
        roll.mouseDown(mouse(white,white,left));check(roll.auditionPitch()==60,"white key beside the black tip auditions C natural");
        roll.mouseUp(mouse(white,white,0));check(roll.auditionPitch()==-1,"keyboard mouse up releases the audition");
    }
    check(PianoRoll::keys==43,"keyboard width is one third shorter");
    vp.setViewPosition(originalScroll);
    auto point=roll.noteRect(base[0]).getCentre();roll.selected={base[2].id.value};const auto selectionRevision=rev();
    roll.mouseDown(mouse(point,point,left|shift));roll.mouseUp(mouse(point,point,0));check(roll.selected.size()==2&&roll.selected.contains(base[0].id.value),"Shift click adds note");
    roll.mouseDown(mouse(point,point,left|shift));check(roll.selected.size()==2,"Shift removal deferred until release");roll.mouseUp(mouse(point,point,0));check(roll.selected==std::set<std::string>{base[2].id.value},"Shift click removes note");
    const auto boxStart=roll.noteRect(base[0]).getTopLeft().withY(roll.noteRect(base[1]).getY()-3).translated(-8,0),boxEnd=roll.noteRect(base[1]).getBottomRight().withY(roll.noteRect(base[0]).getBottom()+3).translated(3,0);
    roll.mouseDown(mouse(boxStart,boxStart,left|shift));roll.mouseDrag(mouse(boxEnd,boxStart,left|shift));roll.mouseUp(mouse(boxEnd,boxStart,0));check(roll.selected.size()==3&&rev()==selectionRevision,"Shift rectangle adds group without history");
    selectGroup();drag(point,point.translated(24,-roll.rowHeight),left);auto moved=state();check(moved[0].start==base[0].start+mrs::ppq/4&&moved[1].pitch==base[1].pitch+1&&moved[2]==base[2],"Snapped group move preserves relative positions and unrelated note");lifetime();undo(base);
    selectGroup();point=roll.noteRect(base[0]).getCentre();const auto copyRevision=rev();roll.mouseDown(mouse(point,point,left|alt));roll.mouseDrag(mouse(point.translated(96,-roll.rowHeight),point,left|alt));
    check(rev()==copyRevision&&state()==base&&roll.notes.size()==5,"Alt group copy preview leaves model unchanged");const auto previewIds=roll.selected;roll.mouseDrag(mouse(point.translated(120,-roll.rowHeight),point,left|alt));check(roll.selected==previewIds,"Copy preview IDs stable");
    roll.mouseUp(mouse(point.translated(120,-roll.rowHeight),point,0));const auto copies=state();check(copies.size()==5&&std::equal(base.begin(),base.end(),copies.begin())&&rev()==copyRevision+1,"Alt copy commits once and retains originals");
    check(copies[3].id!=base[0].id&&copies[3].pitch==61&&copies[3].velocity==32&&copies[3].channel==2,"Copy preserves note metadata");undo(base);d.action(11);roll.sync();check(state()==copies,"Redo restores committed copy IDs");undo(base);
    selectGroup();point=roll.noteRect(base[0]).getCentre();const auto cancelRevision=rev();roll.mouseDown(mouse(point,point,left|alt));roll.mouseDrag(mouse(point.translated(96,0),point,left|alt));roll.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));roll.mouseUp(mouse(point,point,0));check(state()==base&&rev()==cancelRevision&&roll.selected.size()==2,"Escape cancels copied group and selection");
    roll.mouseDown(mouse(point,point,left));roll.mouseDrag(mouse(point.translated(96,0),point,left));roll.focusLost(juce::Component::focusChangedDirectly);roll.mouseUp(mouse(point,point,0));check(state()==base&&rev()==cancelRevision,"Focus loss cancels preview");
    roll.mouseDown(mouse(point,point,left|alt));roll.mouseUp(mouse(point,point,0));check(state()==base&&rev()==cancelRevision,"Alt click no-op has no copy/history");
    selectGroup();auto edge=roll.noteRect(base[0]).getCentre().withX(roll.noteRect(base[0]).getX()+1);roll.mouseMove(mouse(edge,edge,0));check(roll.getMouseCursor()==noteTrimCursor(false),"Left bracket cursor");
    drag(edge,edge.translated(24,0),left);auto trimmed=state();check(trimmed[0].start==base[0].start+mrs::ppq/4&&trimmed[0].start+trimmed[0].length==base[0].start+base[0].length&&trimmed[1].start+trimmed[1].length==base[1].start+base[1].length,"Left trim group preserves note ends");undo(base);
    selectGroup();edge=roll.noteRect(base[0]).getCentre().withX(roll.noteRect(base[0]).getRight()-1);roll.mouseMove(mouse(edge,edge,0));check(roll.getMouseCursor()==noteTrimCursor(true),"Right bracket cursor");drag(edge,edge.translated(24,0),left);check(state()[0].length==base[0].length+mrs::ppq/4&&state()[0].start==base[0].start,"Right trim group");undo(base);
    selectGroup();drag(edge,edge.translated(-10000,0),left);check(state()[0].length==1&&state()[1].length==1,"Group trim clamps to one tick");undo(base);
    selectGroup();point=roll.noteRect(base[0]).getCentre();drag(point,point.translated(0,-20),left|alt|ctrl);check(state().size()==3&&state()[0].velocity==46&&state()[1].velocity==110,"Ctrl Alt edits group velocity");undo(base);
    selectGroup();roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey,juce::ModifierKeys(shift),0));check(state()[0].pitch==72&&state()[1].pitch==76&&state()[0].start==base[0].start,"Shift Up moves group one octave");undo(base);
    selectGroup();roll.keyPressed(juce::KeyPress(juce::KeyPress::downKey,juce::ModifierKeys(shift|ctrl),0));check(state().size()==5&&state()[3].pitch==48&&state()[4].pitch==52&&state()[3].id!=base[0].id,"Ctrl Shift Down copies group one octave");undo(base);
    auto bounded=base;bounded[1].pitch=125;d.app.set_midi_notes(clipId,bounded);roll.sync();roll.selected={bounded[0].id.value,bounded[1].id.value};const auto boundRevision=rev();roll.transpose(12,true);check(state()==bounded&&rev()==boundRevision&&roll.selected.size()==2,"Octave copy rejects out of range group atomically");d.app.set_midi_notes(clipId,base);
    selectGroup();roll.duplicate();check(state().size()==5&&state()[3].start==8*mrs::ppq&&state()[4].start==9*mrs::ppq,"D duplicate follows musical group span");undo(base);
    selectGroup();roll.copy();roll.cursor=10*mrs::ppq;roll.paste();check(state().size()==5&&state()[3].start==10*mrs::ppq&&state()[4].start==11*mrs::ppq,"Clipboard paste keeps relative note positions");undo(base);
    selectGroup();roll.cursor=15*mrs::ppq;const auto pasteRevision=rev();roll.paste();check(state()==base&&rev()==pasteRevision&&roll.selected.size()==2,"Out of bounds paste rejects whole group");
    selectGroup();roll.keyPressed(juce::KeyPress('3'));check(roll.splitTool&&editor.split.getToggleState(),"Split tool shortcut and toolbar agree");
    const auto cut=11*mrs::ppq/2;point=roll.noteRect(base[0]).getCentre().withX(PianoRoll::keys+static_cast<float>(roll.clip.start+cut-roll.clip.source_offset)/mrs::ppq*roll.beatWidth);const auto splitRevision=rev();roll.mouseDown(mouse(point,point,left));roll.mouseUp(mouse(point,point,0));const auto halves=state();
    check(halves.size()==5&&halves[0].length==cut-base[0].start&&halves[3].start==cut&&halves[3].velocity==base[0].velocity&&halves[4].channel==base[1].channel&&rev()==splitRevision+1,"Split tool cuts selected group once, retaining velocity/channel");
    undo(base);d.action(11);roll.sync();check(state()==halves,"Split Redo retains new IDs");undo(base);roll.keyPressed(juce::KeyPress('1'));check(!roll.splitTool&&editor.pointer.getToggleState(),"Pointer shortcut");
    selectGroup();roll.cursor=base[0].start;const auto boundaryRevision=rev();roll.selected={base[0].id.value};roll.splitAt(roll.cursor);check(state()==base&&rev()==boundaryRevision,"Split at note boundary is no-op");
    editor.noteColors.setSelectedId(1,juce::sendNotificationSync);const auto visualRevision=rev();const auto p=d.project();const auto source=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==clipId;});check(roll.noteColour(base[0],*source)!=roll.noteColour(base[1],*source),"Velocity color gradation");
    editor.noteColors.setSelectedId(2,juce::sendNotificationSync);check(editor.currentTrack(*d.project())->midi_note_color_mode==mrs::MidiNoteColorMode::clip&&roll.noteColour(base[0],*source)==roll.noteColour(base[1],*source)&&rev()==visualRevision+1,"Clip color mode changes only track metadata");check(mrs::deserialize(mrs::serialize(*d.project()))==*d.project(),"Note color preference project roundtrip");
    check(roll.noteColour(base[0],*source)==juce::Colour(0xffb45df0),"Exact clip RGB mode");roll.selected.clear();
    {juce::Image image(juce::Image::ARGB,240,40,true,juce::SoftwareImageType{});{juce::Graphics g(image);auto n=base[0];n.velocity=64;roll.drawNote(g,*d.project(),n,*source,{10,6,200,24},true);}auto opacityOut=folder.getChildFile("piano214-opacity.png").createOutputStream();check(opacityOut!=nullptr,"Opacity preview");opacityOut->setPosition(0);opacityOut->truncate();juce::PNGImageFormat().writeImageToStream(image,*opacityOut);auto n=base[0];n.velocity=64;const int alpha=roll.displayedNoteColour(n,*source,true).getAlpha();check(std::abs(int(image.getPixelAt(70,26).getAlpha())-alpha)<=1&&std::abs(int(image.getPixelAt(190,26).getAlpha())-alpha)<=1,"Uniform note body follows velocity opacity");}
    std::vector<mrs::MidiNote> gallery;for(int i=0;i<5;++i){auto n=base[0];n.id=mrs::new_id();n.start=(4+i)*mrs::ppq;n.length=4*mrs::ppq;n.pitch=68-i*2;n.velocity=std::array{1,32,64,96,127}[static_cast<std::size_t>(i)];gallery.push_back(n);}d.app.set_midi_notes(clipId,gallery);roll.sync();roll.selected={gallery[2].id.value};editor.setSize(1000,700);editor.resized();vp.setViewPosition(static_cast<int>(6*roll.beatWidth),static_cast<int>(roll.noteRect(gallery.front()).getY())-60);
    const auto save=[&](juce::String name){for(float scale:{1.f,1.25f,1.5f,2.f}){auto out=folder.getChildFile(name+"-"+juce::String(juce::roundToInt(scale*100))+".png").createOutputStream();check(out!=nullptr,"Piano preview file");out->setPosition(0);out->truncate();check(juce::PNGImageFormat().writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*out),"Piano preview PNG");}};
    editor.noteColors.setSelectedId(1,juce::sendNotificationSync);save("piano214-velocity");editor.noteColors.setSelectedId(2,juce::sendNotificationSync);save("piano214-clip");
    roll.rowHeight=32;roll.beatWidth=144;roll.sync();vp.setViewPosition(static_cast<int>(6*roll.beatWidth),static_cast<int>(roll.noteRect(gallery.front()).getY())-60);save("piano214-labels");editor.setSize(720,300);editor.controllerLane.setVisible(false);editor.resized();save("piano214-minimum");lifetime();
    const auto file=folder.getChildFile("piano214-"+juce::String::fromUTF8(d.project()->id.value.c_str())+".mrsproject");d.app.save_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));const auto saved=mrs::persistence::load_project(std::filesystem::path(file.getFullPathName().toWideCharPointer())).project;
    roll.sync();roll.selected={gallery[0].id.value};point=roll.noteRect(gallery[0]).getCentre();roll.mouseDown(mouse(point,point,left));roll.mouseDrag(mouse(point.translated(48,0),point,left));d.closeEditors();d.app.open_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));roll.mouseUp(mouse(point,point,0));check(*d.project()==saved&&roll.gesture==0,"Store replacement cancels stale drag even with matching clip IDs/notes");
    controllerScrollSmoke();noteEditorLayoutSmoke();
    folder.getChildFile("piano214-results.txt").replaceWithText("PASS #214: group selection/move/copy/trim/velocity/octave/duplicate/paste/split, one Undo/Redo and stable IDs, boundaries/Escape/focus/stale Store, native+VST3 editors/DSP retained, controller events retained, color mode/preferences/80 percent fill, SaveOpen; controller scroll and editor layout regressions. Software100/125/150/200/minimum720x300. Physical ASIO/listening/MIDI keyboard/DPI NOT TESTED.\n");
}
class AudioClipPanel final : public juce::Component, private juce::Timer {
public:
    AudioClipPanel(Desktop& d,mrs::Id clip):owner(d),id(std::move(clip)),wave(*this){setLookAndFeel(&owner.theme);setName("Audio editor");setComponentID("audio-clip-editor");
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        for(auto* c:std::array<juce::Component*,7>{&wave,&attach,&pitch,&start,&end,&apply,&hint})addAndMakeVisible(c);
#else
        for(auto* c:std::array<juce::Component*,6>{&wave,&attach,&start,&end,&apply,&hint})addAndMakeVisible(c);
#endif
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        pitch.setTitle("Open native MR Pitch editor");pitch.setComponentID("pitch-editor-open");
        pitch.onClick=[this]{owner.run([this]{owner.openPitchEditor(id);});};
#endif
        if(!owner.standaloneLive){
            automation=std::make_unique<ClipPluginAutomationPanel>(owner);
            addChildComponent(*automation);addAndMakeVisible(chooseAutomation);
            chooseAutomation.setComponentID("audio-clip-automation-menu");
            chooseAutomation.onClick=[this]{choosePlugin();};
            lastTouch=std::make_unique<LastTouchedControl>(owner,[this]()->std::optional<mrs::Id>{
                const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
                return c==p->clips.end()||c->midi?std::optional<mrs::Id>{}:c->track;
            });
            lastTouch->onAdd=[this](auto key,auto steps){selectPluginAutomation(key,steps);};
            addAndMakeVisible(*lastTouch);
        }
        start.setTitle("Clip start (seconds)");start.setComponentID("audio-trim-start");end.setComponentID("audio-trim-end");end.setTitle("Clip end (seconds)");apply.setTitle("Apply audio trim");attach.setComponentID("editor-attach");apply.setComponentID("audio-trim-apply");attach.onClick=[this]{juce::Component::SafePointer<AudioClipPanel> safe(this);juce::MessageManager::callAsync([safe]{if(safe)safe->owner.attachClipEditor(safe,safe->id,!static_cast<bool>(safe->getProperties()["mrs-attached"]));});};apply.onClick=[this]{owner.run([&]{const auto p=owner.project();const auto parse=[](const juce::TextEditor& f){std::istringstream in(f.getText().toStdString());in.imbue(std::locale::classic());double n{};if(!(in>>n)||!std::isfinite(n)||n<0||n>static_cast<double>(mrs::max_sample)/192000)throw std::runtime_error("Enter valid trim seconds");in>>std::ws;if(!in.eof())throw std::runtime_error("Unexpected trim characters");return n;};owner.app.trim_clip(id,static_cast<mrs::Sample>(std::llround(parse(start)*p->sample_rate)),static_cast<mrs::Sample>(std::llround(parse(end)*p->sample_rate)));reload();});};setSize(1000,600);reload();startTimer(150);}
    bool keyPressed(const juce::KeyPress& key) override{return owner.workspaceShortcut(key);}
    ~AudioClipPanel() override{setLookAndFeel(nullptr);}
    void resized() override{attach.setBounds(getWidth()-122,8,106,26);
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        pitch.setBounds(getWidth()-236,8,106,26);pitch.setVisible(!owner.standaloneLive);
#endif
        attach.setButtonText(static_cast<bool>(getProperties()["mrs-attached"])?"Detach":"Attach");
        const bool secondRow=lastTouch&&getWidth()<760;
        const int contentTop=secondRow?76:44;
        auto waveArea=juce::Rectangle<int>{16,contentTop,getWidth()-32,std::max(0,getHeight()-contentTop-88)};
        titleBounds={16,8,std::max(0,getWidth()-250),26};
        if(automation){
            const int menuLeft=std::max(16,getWidth()-368);
            chooseAutomation.setBounds(menuLeft,8,124,26);
            titleBounds.setWidth(std::max(0,menuLeft-24));
            if(lastTouch){
                if(secondRow)lastTouch->setBounds(16,40,std::max(0,getWidth()-32),26);
                else {const int width=std::min(260,std::max(132,menuLeft-256));
                    lastTouch->setBounds(menuLeft-width-8,8,width,26);
                    titleBounds.setWidth(std::max(0,lastTouch->getX()-24));}
            }
            if(automation->isVisible()){
                const auto lane=waveArea.removeFromBottom(waveArea.getHeight()/2);
                automation->setBounds(lane);
                const auto source=clip.source_offset+(clip.stretch?clip.stretch->window_begin:0.);
                const auto duration=clip.stretch?clip.stretch->window_end-clip.stretch->window_begin:double(clip.length);
                automation->setTimeView(source,duration,36,16);
            }
        }
        wave.setBounds(waveArea);start.setBounds(16,getHeight()-76,150,26);end.setBounds(174,getHeight()-76,150,26);apply.setBounds(332,getHeight()-76,160,26);hint.setBounds(16,getHeight()-40,getWidth()-32,28);}
    void paint(juce::Graphics& g) override{g.fillAll(juce::Colour(background));g.setColour(juce::Colour(primaryText));g.drawFittedText("Audio editor - "+juce::String::fromUTF8(clip.name.c_str()),titleBounds,juce::Justification::left,1);}
private:
    struct Wave final:juce::Component {AudioClipPanel& owner;explicit Wave(AudioClipPanel& p):owner(p){}void paint(juce::Graphics& g) override{g.fillAll(juce::Colour(surface));if(const auto* waveform=owner.owner.app.waveform(owner.clip.source)){g.setColour(juce::Colours::skyblue);drawWaveform(g,*waveform,getLocalBounds().toFloat(),static_cast<double>(owner.clip.source_offset),static_cast<double>(owner.clip.length)/juce::jmax(1,getWidth()));}else{g.setColour(juce::Colours::lightgrey);g.drawText("Waveform unavailable",getLocalBounds(),juce::Justification::centred);}}};
    Desktop& owner;mrs::Id id;mrs::Clip clip;Wave wave;juce::TextButton attach{"Attach"},apply{"Apply trim"};
    std::unique_ptr<ClipPluginAutomationPanel> automation;
    std::unique_ptr<LastTouchedControl> lastTouch;
    juce::Rectangle<int> titleBounds;
    juce::TextButton chooseAutomation{"Automation"};
    void selectPluginAutomation(mrs::AutomationKey key,std::uint32_t steps){
        if(!automation)return;
        automation->select(id,std::move(key),steps);automation->setVisible(true);owner.refresh();resized();
    }
    void choosePlugin(){
        if(!automation)return;const auto choices=clipParameterChoices(owner,id);
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        std::map<juce::String,juce::PopupMenu> groups;
        for(std::size_t i=0;i<choices.size();++i)groups[choices[i].group].addItem(int(i)+1,choices[i].name);
        for(auto& [group,sub]:groups)menu.addSubMenu(group,sub);
        juce::Component::SafePointer<AudioClipPanel> safe(this);const auto store=owner.app.services().projects;
        menu.showMenuAsync(studioPopupOptions(&chooseAutomation),[safe,store,choices](int result){
            if(!safe||result<1||std::size_t(result)>choices.size()||safe->owner.app.services().projects!=store)return;
            safe->owner.run([&]{const auto& item=choices[std::size_t(result-1)];safe->selectPluginAutomation(item.key,item.steps);});
        });
    }
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    juce::TextButton pitch{"MR Pitch"};
#endif
    juce::TextEditor start,end;juce::Label hint;
    void reload(){const auto p=owner.project();const auto it=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});if(it==p->clips.end()||it->midi){setEnabled(false);return;}clip=*it;start.setText(juce::String(static_cast<double>(clip.start)/p->sample_rate,6));end.setText(juce::String(static_cast<double>(clip.start+clip.length)/p->sample_rate,6));hint.setText("Start / end in project seconds. Apply trim: one Undo. Ctrl+Z/Y in main window.",juce::dontSendNotification);wave.repaint();}
    void timerCallback() override{const auto p=owner.project();const auto it=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});if(it==p->clips.end()){setEnabled(false);return;}if(it->start!=clip.start||it->length!=clip.length||it->source_offset!=clip.source_offset){reload();resized();}wave.repaint();}
};
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
class PitchClipPanel final : public juce::Component, private juce::Timer {
    friend void pitchEditorSmoke();
    friend class Desktop;
    static constexpr int rulerHeight=32,railWidth=62;
    using TargetMode=mrs::pitch::TargetMode;
    struct ScaleOption {const char* name;std::uint16_t intervals;};
    static constexpr std::array<ScaleOption,14> scaleOptions{{
        {"Major",0x0ab5},{"Natural Minor",0x05ad},{"Dorian",0x06ad},{"Phrygian",0x05ab},
        {"Lydian",0x0ad5},{"Mixolydian",0x06b5},{"Locrian",0x056b},{"Blues",0x04e9},
        {"Harmonic Minor",0x09ad},{"Melodic Minor",0x0aad},{"Major Pentatonic",0x0295},
        {"Minor Pentatonic",0x04a9},{"Phrygian Dominant",0x05b3},{"Whole Tone",0x0555}
    }};
    static kit::ParameterSpec pitchShiftSpec(){
        return {"pitch-shift","Note delta",kit::Unit::none,-48.0,48.0,0.0,1.0,kit::Mapping::linear,0,false};
    }
    static kit::ParameterSpec pitchCentSpec(){
        return {"pitch-cent","Cent delta",kit::Unit::none,-100.0,100.0,0.0,1.0,kit::Mapping::linear,0,false};
    }
    static kit::ParameterSpec blobHeightSpec(){
        return {"pitch-blob-height","Blob height",kit::Unit::none,25.0,200.0,100.0,5.0,kit::Mapping::linear,0,false};
    }
    class Canvas final : public juce::Component {
        friend class PitchClipPanel;
        friend void pitchEditorSmoke();
        PitchClipPanel& panel;
        PlayheadLine playhead;
        juce::Rectangle<float> playheadBounds() const {
            const auto project=panel.owner.project();
            if(!project||panel.clip.length<=0)return {};
            const auto first=startTick(),last=endTick();
            const auto tick=static_cast<mrs::Tick>(std::llround(panel.owner.visualTick()));
            if(tick<first||tick>=last)return {};
            const float x=static_cast<float>(railWidth)+static_cast<float>(tick-first)/static_cast<float>(mrs::ppq)*panel.beatWidth;
            const auto view=panel.viewport.getViewArea();
            const int top=view.getY()+rulerHeight;
            if(x<static_cast<float>(view.getX()+railWidth)||x>=static_cast<float>(view.getRight()))return {};
            return {x,static_cast<float>(top),1.f,static_cast<float>(juce::jmax(0,view.getBottom()-top))};
        }
        static juce::String noteName(int midi){
            static constexpr const char* names[]{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
            midi=juce::jlimit(0,127,midi);
            return juce::String(names[midi%12])+juce::String(midi/12-1);
        }
        mrs::Tick startTick() const {
            const auto project=panel.owner.project();
            return mrs::Timeline(project->time,project->sample_rate).to_ticks(panel.rangeStart());
        }
        mrs::Tick endTick() const {
            const auto project=panel.owner.project();
            return mrs::Timeline(project->time,project->sample_rate).to_ticks(panel.rangeEnd());
        }
        float xForSource(const mrs::Clip& c,double sourceSample) const {
            return xForOutput(c,static_cast<double>(panel.visualOutput(c,static_cast<mrs::Sample>(std::llround(sourceSample)))));
        }
        float xForOutput(const mrs::Clip& c,double sourceSample) const {
            const auto project=panel.owner.project();
            const mrs::Timeline map(project->time,project->sample_rate);
            const auto first=startTick();
            const auto sample=static_cast<mrs::Sample>(std::llround(
                static_cast<double>(c.start)+sourceSample-static_cast<double>(c.source_offset)));
            const auto tick=map.to_ticks(sample);
            return static_cast<float>(railWidth)+static_cast<float>(tick-first)/static_cast<float>(mrs::ppq)*panel.beatWidth;
        }
        double sourceForX(const mrs::Clip& c,float x) const {
            return static_cast<double>(panel.visualSource(c,outputForX(c,x)));
        }
        mrs::Sample outputForX(const mrs::Clip& c,float x) const {
            const auto project=panel.owner.project();
            const mrs::Timeline map(project->time,project->sample_rate);
            const auto first=startTick();
            const auto tick=first+static_cast<mrs::Tick>(std::llround(
                static_cast<double>(x-railWidth)/panel.beatWidth*static_cast<double>(mrs::ppq)));
            const auto sample=map.to_samples(std::clamp(tick,mrs::Tick{0},mrs::max_tick));
            return c.source_offset+sample-c.start;
        }
        float yForPitch(double pitch) const {
            return static_cast<float>(rulerHeight)+(static_cast<float>(panel.pitchMax)-static_cast<float>(pitch)+.5f)*panel.rowHeight;
        }
        void drawGrid(juce::Graphics& g,const juce::Rectangle<int>& visible) {
            // Like Piano Roll, brighten active-track clip spans only.
            const auto body=visible.getIntersection({railWidth,rulerHeight,getWidth()-railWidth,getHeight()-rulerHeight});
            g.setColour(juce::Colour(background));g.fillRect(body);
            const auto project=panel.owner.project();
            const mrs::Timeline time(project->time,project->sample_rate);
            std::vector<std::pair<float,float>> spans;
            const auto addSpan=[&](const mrs::Clip& c){
                if(c.track!=panel.clip.track)return;
                const auto left=std::max(static_cast<float>(body.getX()),xForTick(time.to_ticks(c.start)));
                const auto right=std::min(static_cast<float>(body.getRight()),xForTick(time.to_ticks(c.start+c.length)));
                if(right>left)spans.emplace_back(left,right);
            };
            addSpan(panel.clip);
            if(panel.trackView)for(const auto& item:panel.extraClips)addSpan(item.clip);
            std::sort(spans.begin(),spans.end());
            std::vector<std::pair<float,float>> merged;
            for(const auto& span:spans){
                if(!merged.empty()&&span.first<=merged.back().second)merged.back().second=std::max(merged.back().second,span.second);
                else merged.push_back(span);
            }
            for(int pitch=panel.pitchMin;pitch<=panel.pitchMax;++pitch){
                const float y=yForPitch(pitch)-panel.rowHeight*.5f;
                const bool octave=pitch%12==0;
                if(y+panel.rowHeight<body.getY()||y>=body.getBottom())continue;
                const bool dark=panel.gridKeyIsDark(pitch);
                g.setColour(juce::Colour(outline).withAlpha(octave?.42f:.20f));
                g.drawHorizontalLine(static_cast<int>(std::lround(y)),static_cast<float>(body.getX()),static_cast<float>(body.getRight()));
                for(const auto& [left,right]:merged){
                    const auto gridFill=dark?0xff25292e:0xff30363c;
                    g.setColour(juce::Colour(gridFill));
                    g.fillRect(left,y,right-left,panel.rowHeight);
                    g.setColour(juce::Colour(outline).withAlpha(octave?.85f:.38f));
                    g.drawHorizontalLine(static_cast<int>(std::lround(y)),left,right);
                }
            }
            const auto first=startTick(),last=endTick();
            const auto visibleFirst=first+static_cast<mrs::Tick>(std::floor(
                std::max(0,visible.getX()-railWidth)/panel.beatWidth*static_cast<double>(mrs::ppq)));
            const auto visibleLast=first+static_cast<mrs::Tick>(std::ceil(
                std::max(0,visible.getRight()-railWidth)/panel.beatWidth*static_cast<double>(mrs::ppq)));
            visitDisplayGrid(project->time,std::max(first,visibleFirst),std::min(last,visibleLast),
                std::max<mrs::Tick>(mrs::ppq/4,static_cast<mrs::Tick>(std::ceil(8.0*mrs::ppq/panel.beatWidth))),
                [&](mrs::Tick tick,const mrs::MusicalPosition& position){
                    const float x=static_cast<float>(railWidth)+static_cast<float>(tick-first)/static_cast<float>(mrs::ppq)*panel.beatWidth;
                    const bool bar=position.beat==1&&position.tick==0;
                    const bool beat=position.tick==0;
                    g.setColour(juce::Colour(outline).withAlpha(bar?.95f:beat?.58f:.22f));
                    g.drawVerticalLine(static_cast<int>(std::lround(x)),static_cast<float>(rulerHeight),static_cast<float>(getHeight()));
                });
        }
        // Like PitchNet's independent keys and ruler, keep both axes in the
        // visible viewport while the note canvas scrolls underneath them.
        void drawAxes(juce::Graphics& g) {
            const auto view=panel.viewport.getViewArea();
            if(view.getWidth()<=railWidth||view.getHeight()<=rulerHeight)return;
            const int left=view.getX(),top=view.getY();
            const int keyRight=left+railWidth,rulerBottom=top+rulerHeight;
            const juce::Rectangle<int> keys(left,rulerBottom,railWidth,view.getHeight()-rulerHeight);
            const juce::Rectangle<int> ruler(keyRight,top,view.getWidth()-railWidth,rulerHeight);
            {
                juce::Graphics::ScopedSaveState save(g);
                g.reduceClipRegion(keys);
                g.setColour(juce::Colour(ui::panel));g.fillRect(keys);
                g.setFont(panel.owner.theme.font(11));
                for(int pitch=panel.pitchMin;pitch<=panel.pitchMax;++pitch){
                    const float y=yForPitch(pitch)-panel.rowHeight*.5f;
                    if(y+panel.rowHeight<=static_cast<float>(rulerBottom)||y>=static_cast<float>(view.getBottom()))continue;
                    const bool dark=panel.gridKeyIsDark(pitch);
                    g.setColour(juce::Colour(dark?background:surface));
                    g.fillRect(static_cast<float>(left),y,static_cast<float>(railWidth-1),panel.rowHeight);
                    g.setColour(juce::Colour(outline));
                    g.drawHorizontalLine(static_cast<int>(std::lround(y)),static_cast<float>(left),static_cast<float>(keyRight));
                    if(panel.rowHeight>=12.f||pitch%12==0){
                        const auto labelHeight=std::max(11,static_cast<int>(panel.rowHeight));
                        g.setColour(juce::Colour(pitch%12==0?primaryText:secondaryText));
                        g.drawText(noteName(pitch),left+3,static_cast<int>(std::lround(yForPitch(pitch)-labelHeight*.5f)),railWidth-9,
                                   labelHeight,juce::Justification::centredRight);
                    }
                }
            }
            {
                juce::Graphics::ScopedSaveState save(g);
                g.reduceClipRegion(ruler);
                g.setColour(juce::Colour(ui::panel));g.fillRect(ruler);
                g.setFont(panel.owner.theme.font(11));
                const auto project=panel.owner.project();
                const auto first=startTick(),last=endTick();
                const auto visibleFirst=first+static_cast<mrs::Tick>(std::floor(
                    std::max(0,keyRight-railWidth)/panel.beatWidth*static_cast<double>(mrs::ppq)));
                const auto visibleLast=first+static_cast<mrs::Tick>(std::ceil(
                    std::max(0,view.getRight()-railWidth)/panel.beatWidth*static_cast<double>(mrs::ppq)));
                visitDisplayGrid(project->time,std::max(first,visibleFirst),std::min(last,visibleLast),
                    std::max<mrs::Tick>(mrs::ppq/4,static_cast<mrs::Tick>(std::ceil(48.0*mrs::ppq/panel.beatWidth))),
                    [&](mrs::Tick tick,const mrs::MusicalPosition& position){
                        if(position.tick!=0)return;
                        const float x=static_cast<float>(railWidth)+static_cast<float>(tick-first)/static_cast<float>(mrs::ppq)*panel.beatWidth;
                        const bool bar=position.beat==1;
                        g.setColour(juce::Colour(outline).withAlpha(bar?1.f:.65f));
                        g.drawVerticalLine(static_cast<int>(std::lround(x)),static_cast<float>(rulerBottom-(bar?10:5)),static_cast<float>(rulerBottom));
                        g.setColour(juce::Colour(primaryText).withAlpha(bar?1.f:.65f));
                        g.drawText(juce::String(position.bar)+"."+juce::String(position.beat),
                            static_cast<int>(x+3),top+1,std::max(44,static_cast<int>(panel.beatWidth)-4),rulerHeight-9,juce::Justification::centredLeft);
                    });
            }
            g.setColour(juce::Colour(ui::panel));g.fillRect(left,top,railWidth,rulerHeight);
            g.setFont(panel.owner.theme.font(10));g.setColour(juce::Colour(primaryText));
            g.drawText("BAR / BEAT",left+3,top,railWidth-6,rulerHeight,juce::Justification::centred);
            g.setColour(juce::Colour(outline));
            g.drawVerticalLine(keyRight-1,static_cast<float>(top),static_cast<float>(view.getBottom()));
            g.drawHorizontalLine(rulerBottom-1,static_cast<float>(left),static_cast<float>(view.getRight()));
        }
        float xForTick(mrs::Tick tick) const {
            return static_cast<float>(railWidth)+static_cast<float>(tick-startTick())/
                static_cast<float>(mrs::ppq)*panel.beatWidth;
        }
        void drawReferences(juce::Graphics& g,const juce::Rectangle<int>& visible) {
            const auto project=panel.owner.project();
            const mrs::Timeline map(project->time,project->sample_rate);
            const auto first=startTick(),last=endTick();
            // The common project tick origin is shared by vocal and MIDI
            // guides. Clip source offsets are applied before tempo mapping.
            juce::Graphics::ScopedSaveState save(g);
            g.reduceClipRegion(visible.getIntersection({railWidth,rulerHeight,
                getWidth()-railWidth,getHeight()-rulerHeight}));
            for(const auto& item:panel.extraClips){
                if(!item.analysis||!item.clip.pitch)continue;
                const auto& c=item.clip;
                if(c.track==panel.clip.track)continue; // shared full-detail renderer below
                const bool reference=!panel.editable(c);
                const auto track=std::find_if(project->tracks.begin(),project->tracks.end(),
                    [&](const auto& t){return t.id==c.track;});
                const auto tint=track!=project->tracks.end()&&track->color?
                    juce::Colour(0xff000000u|*track->color):juce::Colour(reference?secondaryText:accent);
                const auto beginTick=map.to_ticks(c.start),endTick=map.to_ticks(c.start+c.length);
                if(endTick<=first||beginTick>=last)continue;
                const auto x0=xForTick(std::max(first,beginTick)),x1=xForTick(std::min(last,endTick));
                if(x1<visible.getX()||x0>visible.getRight())continue;
                if(!reference){
                    g.setColour(tint.withAlpha(.12f));
                    g.drawVerticalLine(static_cast<int>(x0),rulerHeight,static_cast<float>(getHeight()));
                    g.drawVerticalLine(static_cast<int>(x1),rulerHeight,static_cast<float>(getHeight()));
                }
                const auto sourceFirst=panel.visualSource(c,c.source_offset+std::max<mrs::Sample>(0,
                    map.to_samples(first+static_cast<mrs::Tick>(std::floor(
                        std::max(0,visible.getX()-railWidth)/panel.beatWidth*mrs::ppq)))-c.start));
                const auto count=panel.noteCount(c,*item.analysis);
                for(auto index=panel.firstEditorNote(c,*item.analysis,sourceFirst);index<count;++index){
                    const auto note=panel.editorNote(c,*item.analysis,index);
                    const auto begin=std::max(panel.visualOutput(c,note.begin),c.source_offset);
                    const auto end=std::min(panel.visualOutput(c,note.end),c.source_offset+c.length);
                    if(begin>=c.source_offset+c.length)break;
                    if(end<=begin)continue;
                    const auto a=std::max(first,map.to_ticks(c.start+begin-c.source_offset));
                    const auto b=std::min(last,map.to_ticks(c.start+end-c.source_offset));
                    if(b<=a)continue;
                    const auto left=xForTick(a),right=xForTick(b);
                    if(left>visible.getRight())break;
                    if(right<visible.getX())continue;
                    const bool selected=!reference&&panel.isSelected(c.id,index);
                    const auto pitch=note.midi_pitch+panel.displayedShift(c,note,index)+
                        (selected&&panel.dragging?panel.dragDelta:0.0);
                    if(pitch<panel.pitchMin-.5||pitch>panel.pitchMax+.5)continue;
                    const auto height=panel.rowHeight*(reference?.38f:.65f);
                    const juce::Rectangle<float> bounds(left,yForPitch(pitch)-height*.5f,
                        std::max(1.f,right-left),height);
                    const auto base=selected?juce::Colour(accent):tint;
                    const auto fill=reference?base:panel.intonationColour(c,note,pitch,base);
                    g.setColour(fill.withAlpha(reference?.22f:selected?.86f:.58f));
                    g.fillRoundedRectangle(bounds,2.f);
                    g.setColour((selected?juce::Colour(0xffb7dcff):tint).withAlpha(reference?.45f:.9f));
                    g.drawRoundedRectangle(bounds,2.f,selected?1.4f:.8f);
                }
            }
            if(panel.midiVisible)for(const auto& note:panel.midiNotes){
                if(note.begin_tick>=last||xForTick(note.begin_tick)>visible.getRight())break;
                if(note.end_tick<=first||note.pitch<panel.pitchMin||note.pitch>panel.pitchMax)continue;
                const auto left=xForTick(std::max(first,note.begin_tick)),right=xForTick(std::min(last,note.end_tick));
                if(right<visible.getX()||left>visible.getRight())continue;
                const auto height=std::max(2.f,panel.rowHeight*.22f);
                g.setColour(juce::Colour(0xffffd17c).withAlpha(.68f));
                g.drawRoundedRectangle({left,yForPitch(note.pitch)-height*.5f,std::max(1.f,right-left),height},1.f,1.f);
            }
        }
        void drawNoteEnvelope(juce::Graphics& g,const mrs::Clip& c,const mrs::pitch::AnalysisNote& note,std::size_t index,
                              const mrs::audio::Waveform& wave,const juce::Rectangle<int>& visible) {
            const auto first=std::max(note.begin,panel.visualSource(c,c.source_offset));
            const auto last=std::min(note.end,panel.visualSource(c,c.source_offset+c.length));
            if(last<=first)return;
            const auto pitch=note.midi_pitch+panel.displayedShift(c,note,index)+
                (panel.dragging&&panel.isSelected(c.id,index)?panel.dragDelta:0.0);
            if(pitch<panel.pitchMin-.5||pitch>panel.pitchMax+.5)return;
            const int left=static_cast<int>(std::floor(xForSource(c,static_cast<double>(first))));
            const int right=static_cast<int>(std::ceil(xForSource(c,static_cast<double>(last))));
            const int x0=std::max(left,visible.getX()),x1=std::min(right,visible.getRight());
            if(x1<=x0)return;
            const float centre=yForPitch(pitch);
            const auto maxHalf=panel.blobHalfHeight();
            if(centre+maxHalf<static_cast<float>(visible.getY())||
               centre-maxHalf>static_cast<float>(visible.getBottom()))return;
            std::vector<juce::Point<float>> upper,lower;
            upper.reserve(static_cast<std::size_t>(x1-x0+1));lower.reserve(upper.capacity());
            for(int x=x0;x<=x1;++x){
                const double sample=std::clamp(sourceForX(c,static_cast<float>(x)),static_cast<double>(first),static_cast<double>(last-1));
                const double span=std::max(1.0,sourceForX(c,static_cast<float>(x+1))-sample);
                float amplitude{};
                for(std::uint32_t channel=0;channel<wave.channels();++channel){
                    const auto peak=wave.display(sample,std::min(static_cast<double>(last),sample+span),channel);
                    amplitude=std::max(amplitude,std::max(std::abs(peak.minimum),std::abs(peak.maximum)));
                }
                // Display-only amplitude multiplier; pitch centre and curve
                // coordinates remain unchanged. The source is cached extrema.
                const float half=std::max(1.f,maxHalf*std::clamp(amplitude,0.f,1.f));
                upper.emplace_back(static_cast<float>(x),centre-half);
                lower.emplace_back(static_cast<float>(x),centre+half);
            }
            if(upper.empty())return;
            juce::Path silhouette;silhouette.startNewSubPath(upper.front());
            for(std::size_t i=1;i<upper.size();++i)silhouette.lineTo(upper[i]);
            for(auto i=lower.size();i-- >0;)silhouette.lineTo(lower[i]);
            silhouette.closeSubPath();
            const bool selected=panel.isSelected(c.id,index);
            const auto fill=panel.intonationColour(c,note,pitch,selected?juce::Colour(accent):panel.activeTint);
            g.setColour(fill.withAlpha(selected?.86f:.72f));g.fillPath(silhouette);
            g.setColour((selected?juce::Colour(0xffb7dcff):juce::Colour(0xffa8bac9)).withAlpha(.95f));
            g.strokePath(silhouette,juce::PathStrokeType(selected?1.4f:.8f));
        }
        juce::Path selectedTransitionCurve(const mrs::Clip& c,const mrs::desktop::PitchNetShapeCurve& shape) const {
            juce::Path result;
            if(!panel.transitionTarget||panel.transitionTarget->expected.id!=c.id||shape.hop<=0)return result;
            const auto& target=*panel.transitionTarget;
            const auto begin=std::max(c.source_offset,target.boundary-target.reach);
            const auto end=std::min(c.source_offset+c.length,target.boundary+target.reach);
            bool open=false;
            for(auto i=static_cast<std::size_t>((begin+shape.hop-1)/shape.hop);i<shape.target_midi.size();++i){
                const auto sample=static_cast<mrs::Sample>(i)*shape.hop;
                if(sample>=end)break;
                const auto pitch=shape.target_midi[i];
                if(!std::isfinite(pitch)){open=false;continue;}
                const auto point=juce::Point<float>{xForSource(c,static_cast<double>(sample)),yForPitch(pitch)};
                if(open)result.lineTo(point);
                else{result.startNewSubPath(point);open=true;}
            }
            return result;
        }
        void drawPitchCurve(juce::Graphics& g,const mrs::Clip& c,const mrs::pitch::Analysis& analysis,const juce::Rectangle<int>& visible) {
            const double visibleFirst=sourceForX(c,static_cast<float>(visible.getX()));
            const double visibleLast=sourceForX(c,static_cast<float>(visible.getRight()));
            const auto project=panel.owner.project();
            const mrs::Timeline map(project->time,project->sample_rate);
            const auto clipFirstTick=startTick();
            const auto xForSample=[&](mrs::Sample output){
                const auto sample=c.start+output-c.source_offset;
                const auto tick=map.to_ticks(sample);
                return static_cast<float>(railWidth)+static_cast<float>(tick-clipFirstTick)/
                    static_cast<float>(mrs::ppq)*panel.beatWidth;
            };
            const auto& frames=analysis.frames;
            const auto* shape=panel.displayedShape(c,analysis);
            const auto count=panel.noteCount(c,analysis);
            const auto first=std::lower_bound(frames.begin(),frames.end(),visibleFirst-1.0,
                [](const auto& frame,double sample){return static_cast<double>(frame.source_sample)<sample;});
            const auto last=std::upper_bound(first,frames.end(),visibleLast+1.0,
                [](double sample,const auto& frame){return sample<static_cast<double>(frame.source_sample);});
            auto noteIndex=panel.firstEditorNote(c,analysis,static_cast<mrs::Sample>(std::max(0.0,visibleFirst)));
            std::size_t cachedNote=count;double cachedShift{};
            double cachedNominal{};mrs::PitchContour cachedContour{};
            juce::Path curve;bool open=false;
            for(auto at=first;at!=last;++at){
                const auto& frame=*at;
                const auto sample=frame.source_sample;
                const auto output=panel.visualOutput(c,sample);
                if(output<c.source_offset||output>=c.source_offset+c.length||
                   frame.hz<=0.f||frame.confidence<=0.f||!std::isfinite(frame.confidence)){
                    open=false;continue;
                }
                while(noteIndex<count&&panel.editorNote(c,analysis,noteIndex).end<=frame.source_sample)++noteIndex;
                double shift{},contourShift{};
                const double original=69.0+12.0*std::log2(static_cast<double>(frame.hz)/440.0);
                if(noteIndex<count&&panel.editorNote(c,analysis,noteIndex).begin<=frame.source_sample){
                    const auto note=panel.editorNote(c,analysis,noteIndex);
                    if(cachedNote!=noteIndex){
                        cachedNote=noteIndex;cachedShift=panel.displayedShift(c,note,noteIndex);
                        cachedNominal=panel.shiftForClip(c,note);
                        cachedContour=panel.displayedContour(c,note,noteIndex);
                    }
                    const auto parts=panel.presentationAt(c,note,frame.source_sample);
                    shift=parts.manual+parts.center+cachedShift-cachedNominal+
                        (panel.dragging&&panel.isSelected(c.id,noteIndex)?panel.dragDelta:0.0);
                    const bool handleDraft=panel.noteHandles.getToggleState()&&panel.isSelected(c.id,noteIndex);
                    const auto modulation=handleDraft&&panel.vibratoHandle.gesturing()?cachedContour.modulation:parts.modulation;
                    const auto drawing=panel.drawingNote&&panel.drawingNote->clip==c.id&&panel.drawingNote->index==noteIndex?
                        mrs::drawn_pitch_offset(panel.drawingCurve,note.begin,note.end,frame.source_sample):parts.drawing;
                    contourShift=(modulation-1.0)*(original-parts.modAnchor)+drawing;
                }else cachedNote=count;
                const double midi=original+shift+contourShift+panel.shapeAt(shape,sample);
                if(!std::isfinite(midi)||midi<panel.pitchMin||midi>panel.pitchMax){open=false;continue;}
                const auto point=juce::Point<float>{xForSample(output),yForPitch(midi)};
                if(!open){curve.startNewSubPath(point);open=true;}else curve.lineTo(point);
            }
            g.setColour(juce::Colour(0xffffd17c));
            g.strokePath(curve,juce::PathStrokeType(1.6f));
            if(shape&&panel.transitionTarget&&panel.transitionTarget->expected.id==c.id){
                const auto guide=selectedTransitionCurve(c,*shape);
                g.setColour(kit::colour(panel,ColourRole::raised).withAlpha(.9f));
                g.strokePath(guide,juce::PathStrokeType(5.f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
                g.setColour(juce::Colour(accent));
                g.strokePath(guide,juce::PathStrokeType(2.6f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            }
        }
        void drawFullClip(juce::Graphics& g,const mrs::Clip& c,const mrs::pitch::Analysis& analysis,
                          const juce::Rectangle<int>& visible){
            const auto visibleFirst=std::max(static_cast<double>(panel.visualSource(c,c.source_offset)),sourceForX(c,static_cast<float>(visible.getX())));
            const auto visibleLast=std::min(static_cast<double>(panel.visualSource(c,c.source_offset+c.length)),sourceForX(c,static_cast<float>(visible.getRight())));
            if(visibleLast<=visibleFirst)return;
            if(const auto* wave=panel.owner.app.waveform(c.source)){
                const auto firstSample=static_cast<mrs::Sample>(std::max(0.0,std::floor(visibleFirst)));
                const auto lastSample=static_cast<mrs::Sample>(std::max(0.0,std::ceil(visibleLast)));
                const auto count=panel.noteCount(c,analysis);
                for(auto index=panel.firstEditorNote(c,analysis,firstSample);index<count;++index){
                    const auto note=panel.editorNote(c,analysis,index);
                    if(note.begin>lastSample)break;
                    drawNoteEnvelope(g,c,note,index,*wave,visible);
                }
            }else{
                g.setFont(panel.owner.theme.font(12));g.setColour(juce::Colour(secondaryText));
                const auto x=std::max(visible.getX(),static_cast<int>(xForSource(c,visibleFirst)));
                const auto right=std::min(visible.getRight(),static_cast<int>(xForSource(c,visibleLast)));
                g.drawText("Preparing source waveform...",x,rulerHeight+16,std::max(0,right-x),28,juce::Justification::centred);
            }
            drawPitchCurve(g,c,analysis,visible);
        }
    public:
        explicit Canvas(PitchClipPanel& p):panel(p),playhead([this]{return playheadBounds();}){
            setName("MR Pitch note canvas");setComponentID("mr-pitch-canvas");
            addAndMakeVisible(playhead);
        }
        void resized() override {playhead.update();}
        void refreshPlayhead(){playhead.update();}
        void paint(juce::Graphics& g) override {
            g.fillAll(juce::Colour(background));
            const auto visible=g.getClipBounds();
            drawGrid(g,visible);
            drawReferences(g,visible);
            // The focused and neighboring clips share exactly the same renderer.
            for(const auto& item:panel.extraClips)
                if(item.clip.track==panel.clip.track&&item.analysis)
                    drawFullClip(g,item.clip,*item.analysis,visible);
            if(panel.analysis)drawFullClip(g,panel.clip,*panel.analysis,visible);
            else if(panel.extraClips.empty()){
                g.setFont(panel.owner.theme.font(12));g.setColour(juce::Colour(secondaryText));
                g.drawText("Run PitchNet analysis to display notes and pitch curve",railWidth+16,rulerHeight+16,getWidth()-railWidth-32,28,juce::Justification::centred);
            }
            if(panel.marquee){
                const auto box=panel.selectionBox();
                g.setColour(juce::Colour(accent).withAlpha(.12f));g.fillRect(box);
                g.setColour(juce::Colour(accent));g.drawRect(box,1.f);
            }
            if(panel.drawingNote&&!panel.correctionGroups.empty()){
                const auto& group=panel.correctionGroups.front();
                const auto note=panel.editorNote(group.expected,*group.analysis,panel.drawingNote->index);
                const auto left=std::max(static_cast<double>(group.expected.source_offset),
                    sourceForX(group.expected,static_cast<float>(visible.getX())));
                const auto right=std::min(static_cast<double>(group.expected.source_offset+group.expected.length),
                    sourceForX(group.expected,static_cast<float>(visible.getRight())));
                g.setColour(juce::Colour(accent));
                for(const auto& point:panel.drawingCurve){
                    if(point.sample<left||point.sample>right)continue;
                    if(const auto baseline=panel.drawingReference(group,note,point.sample))
                        g.fillEllipse(xForSource(group.expected,static_cast<double>(point.sample))-2.f,
                            yForPitch(*baseline+point.semitones)-2.f,4.f,4.f);
                }
            }
            if(panel.separationTool.getToggleState()&&panel.separationHover&&
               panel.projectionRevision==panel.owner.app.services().projects->state().revision){
                const auto& hit=*panel.separationHover;
                g.setColour(juce::Colour(accent));
                g.drawLine(hit.guideX,hit.bounds.getY(),hit.guideX,hit.bounds.getBottom(),2.f);
            }
            if (const auto& timing=panel.timingDrag) {
                const auto x=xForOutput(timing->clip,static_cast<double>(timing->anchor+timing->delta));
                g.setColour(juce::Colour(accent));
                g.drawLine(x,static_cast<float>(std::max(rulerHeight,visible.getY())),x,
                           static_cast<float>(visible.getBottom()),2.f);
            }
            if(panel.breaths.getToggleState()){
                const auto view=panel.viewport.getViewArea();
                const auto y=static_cast<float>(view.getY()+rulerHeight);
                const auto left=static_cast<float>(view.getX()+railWidth),right=static_cast<float>(view.getRight());
                g.setColour(kit::colour(panel,ColourRole::raised).withAlpha(.94f));
                g.fillRect(left,y,std::max(0.f,right-left),22.f);
                g.setFont(panel.owner.theme.font(10));
                for(const auto span:panel.breathRanges){
                    const auto a=std::max({left,xForSource(panel.clip,static_cast<double>(span.begin)),
                        xForOutput(panel.clip,static_cast<double>(panel.clip.source_offset))});
                    const auto b=std::min({right,xForSource(panel.clip,static_cast<double>(span.end)),
                        xForOutput(panel.clip,static_cast<double>(panel.clip.source_offset+panel.clip.length))});
                    if(b<=a)continue;
                    const bool selected=std::find(panel.breathSelection.begin(),panel.breathSelection.end(),span)!=panel.breathSelection.end();
                    g.setColour(juce::Colour(accent).withAlpha(selected?.94f:.48f));
                    g.fillRoundedRectangle(a,y+3.f,std::max(2.f,b-a),16.f,2.f);
                    g.setColour(juce::Colour(primaryText));
                    if(b-a>28.f)g.drawText(juce::String(panel.breathGain(span),1)+" dB",
                        juce::Rectangle<float>{a,y+2.f,b-a,18.f}.toNearestInt(),juce::Justification::centred);
                }
                if(panel.breathRanges.empty()){
                    g.setColour(juce::Colour(secondaryText));
                    g.drawText(panel.breathJob.valid()?"Detecting breaths...":
                        panel.breathFailed?"Could not analyze breaths":"No independent breaths in this clip",
                        juce::Rectangle<float>{left+4.f,y,std::max(0.f,right-left-8.f),22.f}.toNearestInt(),juce::Justification::centredLeft);
                }
            }
            drawAxes(g);
        }
        void mouseMove(const juce::MouseEvent& e) override {
            panel.rememberZoomPointer(e.position.x);
            if(panel.breaths.getToggleState()&&e.y>=panel.viewport.getViewPositionY()+rulerHeight&&
               e.y<panel.viewport.getViewPositionY()+rulerHeight+22){
                panel.hideSpeaker();return;
            }
            if(panel.separationTool.getToggleState()){panel.hideSpeaker();panel.updateSeparationCursor(e.position);}
            else if(!panel.drawPitch.getToggleState()&&!panel.timingTool.getToggleState())panel.hoverNote(e.position);
        }
        void mouseExit(const juce::MouseEvent& e) override {
            if(panel.separationHover){panel.separationHover.reset();repaint();}
            if(!panel.listen.getBounds().contains(e.getPosition()))panel.hideSpeaker();
        }
        void mouseDown(const juce::MouseEvent& e) override {
            if(!e.mods.isLeftButtonDown()||e.getNumberOfClicks()>1)return;
            panel.rememberZoomPointer(e.position.x);
            const auto view=panel.viewport.getViewArea();
            panel.seekingRuler=e.x>=view.getX()+railWidth&&e.x<view.getRight()&&
                e.y>=view.getY()&&e.y<view.getY()+rulerHeight;
            panel.stopAudition();panel.hideSpeaker();
            if(panel.seekingRuler){panel.seekRuler(e.position.x);return;}
            if(panel.breaths.getToggleState()&&e.x>=view.getX()+railWidth&&
               e.y>=view.getY()+rulerHeight&&e.y<view.getY()+rulerHeight+22){
                panel.breathPointer=true;
                panel.selectBreath(static_cast<mrs::Sample>(std::llround(sourceForX(panel.clip,e.position.x))),
                    e.mods.isCtrlDown()||e.mods.isCommandDown());
                return;
            }
            if(panel.separationTool.getToggleState()){
                panel.separationClickSplit=false;panel.separateAt(e.position,false);return;
            }
            if(panel.drawPitch.getToggleState()){panel.grabKeyboardFocus();panel.beginDrawing(e.position);return;}
            if(panel.timingTool.getToggleState()){
                panel.grabKeyboardFocus();
                panel.beginTiming(e.position,e.mods);return;
            }
            panel.beginGesture(e.position,e.mods.isCtrlDown()||e.mods.isCommandDown());
        }
        void mouseDoubleClick(const juce::MouseEvent& e) override {
            if(!e.mods.isLeftButtonDown())return;
            if(panel.breaths.getToggleState()&&e.y>=panel.viewport.getViewPositionY()+rulerHeight&&
               e.y<panel.viewport.getViewPositionY()+rulerHeight+22)return;
            if(panel.separationTool.getToggleState()){
                if(!panel.separationClickSplit)panel.separateAt(e.position,true);
                panel.separationClickSplit=false;return;
            }
            if(!panel.drawPitch.getToggleState()&&!panel.timingTool.getToggleState())panel.snapNotesAt(e.position);
        }
        void mouseDrag(const juce::MouseEvent& e) override {
            if(panel.breathPointer)return;
            if(panel.seekingRuler){
                if(e.mods.isLeftButtonDown())panel.seekRuler(e.position.x,true);
                return;
            }
            if(panel.separationTool.getToggleState())return;
            if(panel.drawPitch.getToggleState()){if(panel.brushDown)panel.drawPoint(e.position);return;}
            if(panel.timingTool.getToggleState()&&!panel.marquee){
                panel.updateTiming(e.position.x,e.mods.isShiftDown());return;
            }
            panel.dragGesture(e.position,e.mods.isShiftDown());
        }
        void mouseUp(const juce::MouseEvent&) override {
            if(panel.breathPointer){panel.breathPointer=false;return;}
            if(panel.seekingRuler){panel.seekingRuler=false;panel.stopAudition();return;}
            if(panel.separationTool.getToggleState())return;
            if(panel.drawPitch.getToggleState()){panel.endDrawing();return;}
            if(panel.timingTool.getToggleState()&&!panel.marquee){panel.endTiming();return;}
            panel.endGesture();
        }
        void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& wheel) override {
            const float factor=wheel.deltaY>0.f?1.12f:.89f;
            if(e.mods.isCtrlDown()||e.mods.isCommandDown()){
                if(e.mods.isShiftDown()){panel.rememberZoomPointer(e.position.x);panel.zoomHorizontal(factor);}
                else panel.zoomVertical(factor);
                return;
            }
            const int delta=static_cast<int>(std::lround(wheel.deltaY*80.f));
            if(e.mods.isShiftDown())panel.viewport.setViewPosition(
                std::max(0,panel.viewport.getViewPositionX()-delta),panel.viewport.getViewPositionY());
            else panel.viewport.setViewPosition(panel.viewport.getViewPositionX(),
                std::max(0,panel.viewport.getViewPositionY()-delta));
        }
    };

    Desktop& owner;
    mrs::Id id,hostId;
    mrs::Clip clip;
    Canvas canvas;
    class PitchViewport final : public juce::Viewport {
    public:
        std::function<void()> changed;
        void visibleAreaChanged(const juce::Rectangle<int>&) override {if(changed)changed();}
    };
    PitchViewport viewport;
    struct OverviewWindow {double total{},start{},end{};};
    class Overview final : public juce::Component {
        PitchClipPanel& panel;
        enum class DragMode { none, move, left, right };
        DragMode mode{DragMode::none};
        OverviewWindow initial;
        float startX{};
        DragMode hit(float x) const {
            const auto view=panel.overviewVisibleArea();
            if(view.isEmpty())return DragMode::none;
            const auto handle=std::min(5.f,view.getWidth()*.25f);
            if(std::abs(x-view.getX())<=handle)return DragMode::left;
            if(std::abs(x-view.getRight())<=handle)return DragMode::right;
            if(x>=view.getX()&&x<=view.getRight())return DragMode::move;
            return DragMode::none;
        }
        void updateCursor(DragMode value){
            setMouseCursor(value==DragMode::left||value==DragMode::right?
                juce::MouseCursor::LeftRightResizeCursor:
                value==DragMode::move?juce::MouseCursor::DraggingHandCursor:juce::MouseCursor::NormalCursor);
        }
    public:
        explicit Overview(PitchClipPanel& p):panel(p){
            setName("MR Pitch overview");setComponentID("mr-pitch-overview");
        }
        void paint(juce::Graphics& g) override {panel.paintOverview(g);}
        void mouseMove(const juce::MouseEvent& e) override {updateCursor(hit(e.position.x));}
        void mouseExit(const juce::MouseEvent&) override {if(mode==DragMode::none)updateCursor(mode);}
        void mouseDown(const juce::MouseEvent& e) override {
            if(!e.mods.isLeftButtonDown()||panel.overviewArea().isEmpty())return;
            initial=panel.overviewWindow();
            if(initial.total<=0.0||initial.end<=initial.start)return;
            startX=e.position.x;mode=hit(startX);
            if(mode==DragMode::none){
                panel.navigateOverview(startX);
                initial=panel.overviewWindow();mode=DragMode::move;
            }
            updateCursor(mode);
        }
        void mouseDrag(const juce::MouseEvent& e) override {
            const auto area=panel.overviewArea();
            if(!e.mods.isLeftButtonDown()||area.isEmpty()||mode==DragMode::none)return;
            const double delta=(e.position.x-startX)/area.getWidth()*initial.total;
            if(mode==DragMode::move)panel.scrollOverviewTo(initial.start+delta);
            else if(mode==DragMode::left)panel.resizeOverview(initial.end,initial.start+delta,true);
            else if(mode==DragMode::right)panel.resizeOverview(initial.start,initial.end+delta,false);
        }
        void mouseUp(const juce::MouseEvent& e) override {mode=DragMode::none;updateCursor(hit(e.position.x));}
    };
    Overview overview;
    kit::MRButton autoFit{"Auto-fit"};
    kit::MRValueField blobHeightField{blobHeightSpec()};
    juce::Label blobHeightLabel;
    kit::MRButton analyze{"Analyze"},bypass{"Bypass"},reset{"Reset"},attach{"Detach"},zoomOut{"-"},zoomIn{"+"},follow{"Follow"},snap{"Snap"},cancel{"Cancel"};
    kit::MRButton restoreSelected{"Restore Original"},viewMenu{"View / Tracks"};
    kit::MRValueField pitchShift{pitchShiftSpec()},pitchCent{pitchCentSpec()};
    kit::MRButton correctionPreview{"Preview"},
        correctionApply{"Apply"},correctionCancel{"Cancel"};
    kit::MRButton correctionTarget{"Chromatic"};
    kit::MRButton correctCenter{"Pitch Center"},correctDrift{"Pitch Drift"};
    EditorDialLook correctionDialLook;
    kit::MRKnob centerStrength{{"pitch-correction-center","Pitch Center",kit::Unit::percent,0,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        driftStrength{{"pitch-correction-drift","Pitch Drift",kit::Unit::percent,0,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini};
    kit::MRButton noteHandles{"Note Handles"};
    kit::MRButton drawPitch{"Draw Pitch"},separationTool{"Separate"},timingTool{"Timing"},timingSnap{""};
    struct TimingDrag {
        mrs::Clip clip;
        std::shared_ptr<const mrs::pitch::Analysis> analysis;
        std::vector<mrs::pitch::TimingBoundary> edges;
        mrs::Sample anchor{},pointer{},delta{};
        std::optional<mrs::Sample> requested{};
        std::vector<mrs::PitchTimingAnchor> preview{};
    };
    std::optional<TimingDrag> timingDrag;
    kit::MRKnob fineHandle{{"pitch-handle-fine","Fine Pitch (ct)",kit::Unit::none,-4800,4800,0,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        driftHandle{{"pitch-handle-drift","Drift",kit::Unit::percent,0,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        vibratoHandle{{"pitch-handle-vibrato","Vibrato",kit::Unit::percent,0,200,100,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        leftSlopeHandle{{"pitch-handle-left","Left Slope (st)",kit::Unit::none,-12,12,0,.01,kit::Mapping::linear,2},kit::KnobSize::mini},
        rightSlopeHandle{{"pitch-handle-right","Right Slope (st)",kit::Unit::none,-12,12,0,.01,kit::Mapping::linear,2},kit::KnobSize::mini};
    std::array<double,5> handleBaseline{0,0,100,0,0};
    kit::MRKnob formantHandle{{"pitch-handle-formant","Formant (st)",kit::Unit::none,-12,12,0,.1,kit::Mapping::linear,1},kit::KnobSize::mini},
        levelHandle{{"pitch-handle-level","Level (dB)",kit::Unit::none,-60,24,0,.5,kit::Mapping::linear,1},kit::KnobSize::mini},
        balanceHandle{{"pitch-handle-balance","Sibilants",kit::Unit::percent,-100,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini},
        breathLevelHandle{{"pitch-handle-breath-level","Breath (dB)",kit::Unit::none,-60,24,0,.5,kit::Mapping::linear,1},kit::KnobSize::mini};
    kit::MRButton breaths{"Breaths"};
    using BreathSpan=mrs::PitchToneSpan;
    std::vector<BreathSpan> breathRanges,breathSelection;
    std::optional<mrs::PitchAnalysisKey> breathKey,breathJobKey;
    std::future<std::vector<BreathSpan>> breathJob;
    std::stop_source breathStop;
    std::uint64_t breathRevision{};
    bool breathPointer{},breathFailed{};
    std::array<double,3> toneBaseline{};
    std::vector<mrs::pitch::NoteSelection> correctionGroups;
    mrs::pitch::PhraseEdges correctionEdges;
    std::uint64_t correctionRevision{};
    struct NoteKey {
        mrs::Id clip;
        std::size_t index{};
        // The index is only a hint in the current projection. Splitting a
        // preceding note shifts it without changing this source interval.
        std::shared_ptr<const mrs::pitch::Analysis> source;
        mrs::Sample begin{},end{};
        bool operator==(const NoteKey& other) const {
            return clip==other.clip && source==other.source && begin==other.begin && end==other.end;
        }
    };
    struct SeparationHit {
        NoteKey key;
        std::optional<mrs::Sample> cut;
        juce::Rectangle<float> bounds;
        float guideX{};
    };
    std::optional<SeparationHit> separationHover;
    bool separationClickSplit{};
    std::vector<NoteKey> correctionSelection;
    std::optional<NoteKey> drawingNote;
    mrs::PitchCurve drawingCurve;
    std::optional<mrs::Sample> lastBrushSample;
    bool brushDown{};
    struct DrawingDraft {
        std::optional<NoteKey> note;
        mrs::PitchCurve curve;
        bool operator==(const DrawingDraft&) const=default;
    };
    std::optional<DrawingDraft> beforeStroke;
    std::vector<DrawingDraft> drawingUndo,drawingRedo;
    kit::MRKnob transitionHandle{{"pitch-handle-transition","Transition",kit::Unit::percent,-100,100,0,1,kit::Mapping::linear,0},kit::KnobSize::mini};
    struct TransitionTarget {
        mrs::Clip expected;
        mrs::Sample boundary{}, reach{};
        float pitch{};
    };
    std::optional<TransitionTarget> transitionTarget;
    int correctionDividerX{};
    bool resettingCorrection{};
    int recalledCenter{},recalledDrift{};
    struct Speaker final:kit::MRButton {
        Speaker():kit::MRButton(""){setTitle("Context Audition");setTooltip("Listen with neighbouring notes | Click again to stop");}
        void paintButton(juce::Graphics& g,bool hover,bool down) override {
            kit::MRButton::paintButton(g,hover,down);
            g.setColour(getToggleState()?juce::Colour(accent):juce::Colours::white);
            if(getToggleState()){g.fillRect(6,6,8,8);return;}
            juce::Path icon;
            icon.startNewSubPath(4,8);icon.lineTo(7,8);icon.lineTo(11,5);icon.lineTo(11,15);
            icon.lineTo(7,12);icon.lineTo(4,12);icon.closeSubPath();g.fillPath(icon);
            juce::Path wave;wave.startNewSubPath(13,6);wave.quadraticTo(18,10,13,14);
            g.strokePath(wave,juce::PathStrokeType(1.5f));
        }
    } listen;
    std::optional<NoteKey> hovered,playingNote,dragNote;
    std::uint64_t audition{},auditionRevision{};
    bool liveAudition{},scrubbing{true};
    std::optional<double> lastDragPreview;
    juce::Point<float> lastDragPoint;
    struct PauseTimer final:juce::Timer {
        PitchClipPanel& panel;
        explicit PauseTimer(PitchClipPanel& p):panel(p){}
        void timerCallback() override {
            if(!isTimerRunning())return;
            stopTimer();
            panel.previewDrag(true);
        }
    } pauseTimer{*this};
    double lastScrubMs{-100.};
    std::vector<NoteKey> selection,marqueeBase;
    std::vector<mrs::Id> enabledTracks;
    std::vector<mrs::pitch::NoteSelection> gestureGroups;
    std::shared_ptr<mrs::pitch::Session> gestureSession;
    std::vector<mrs::Id> gestureAllowed;
    std::uint64_t selectionRevision{~std::uint64_t{}};
    bool marquee{},marqueeToggle{};
    juce::Point<float> marqueeStart,marqueeEnd;
    kit::MRButton activeTrack{"Active track"};
    juce::Label noteDeltaLabel,centDeltaLabel;
    juce::String selectedTrackCaption;
    bool trackView{},midiVisible{};
    std::vector<mrs::Id> pinnedTracks;
    std::optional<mrs::Id> midiSource;
    bool midiEntireTrack{};
    std::vector<mrs::pitch::MidiReferenceNote> midiNotes;
    std::vector<mrs::Sample> midiLatestEnd;
    TargetMode targetMode{TargetMode::chromatic};
    int scaleRoot{},scaleMode{};
    bool scaleWhiteKeys{};
    struct ExtraClip {
        mrs::Clip clip;
        std::shared_ptr<const mrs::pitch::Analysis> analysis;
        std::uint64_t attempted{~std::uint64_t{}};
    };
    struct ExtraLookup {
        std::stop_source stop;
        std::shared_ptr<mrs::pitch::Session> session;
        mrs::Id clip;
        std::string source;
        mrs::PitchAnalysisKey key;
        std::future<std::shared_ptr<const mrs::pitch::Analysis>> result;
    };
    std::vector<ExtraClip> extraClips;
    std::shared_ptr<ExtraLookup> extraLookup;
    std::shared_ptr<mrs::pitch::Session> projectionSession;
    std::uint64_t projectionRevision{~std::uint64_t{}};
    mrs::Sample displayStart{},displayEnd{};
    bool projectionDirty{true};
    juce::String viewProjectKey;
    bool restoringViewport{true},focusHorizontalPending{true},focusVerticalPending{true};
    int savedXOffset{};
    std::optional<double> pendingPitchCentre;
    bool viewInitialized{};
    juce::Label selectedLabel,statusLabel;
    double progressValue{};
    juce::ProgressBar progress{progressValue};
    struct AnalysisLookup {
        std::stop_source stop;
        mrs::PitchAnalysisKey key;
        std::future<std::shared_ptr<const mrs::pitch::Analysis>> result;
    };
    std::shared_ptr<const mrs::pitch::Analysis> analysis;
    std::optional<mrs::PitchAnalysisKey> analysisKey;
    std::shared_ptr<AnalysisLookup> analysisLookup;
    std::vector<std::shared_ptr<AnalysisLookup>> retiredAnalysisLookups;
    std::uint64_t statusRevision{~std::uint64_t{}},uiStatusRevision{~std::uint64_t{}};
    std::set<std::string> readyWaveforms;
    int pitchMin{36},pitchMax{84};
    float beatWidth{72.f},rowHeight{20.f};
    float blobHeight{100.f};
    bool overviewVisible{true};
    bool parametersVisible{true};
    float zoomAnchorFraction{.5f};
    std::optional<mrs::Tick> manualNavigationTick;
    juce::Colour activeTint{0xff6d91ad};
    bool dragging{},seekingRuler{};
    float dragStartY{};
    double dragDelta{};

    static juce::String keyFor(const mrs::Id& id){return juce::String::fromUTF8(id.value.c_str());}
    double viewportPitchCentre() const {
        const auto view=viewport.getViewArea();
        return std::clamp(static_cast<double>(pitchMax)+.5-
            (view.getY()+(view.getHeight()-rulerHeight)*.5)/rowHeight,0.0,127.0);
    }
    int clipFocusX() const {
        const auto p=owner.project();
        const mrs::Timeline time(p->time,p->sample_rate);
        return static_cast<int>(std::llround(static_cast<double>(time.to_ticks(clip.start)-time.to_ticks(rangeStart()))/mrs::ppq*beatWidth));
    }
    void rememberView(){
        if(!viewInitialized||restoringViewport||viewProjectKey!=keyFor(owner.project()->id))return;
        auto& state=owner.view.pitchEditor(viewProjectKey);
        state.trackView=trackView;state.beatWidth=beatWidth;state.rowHeight=rowHeight;
        state.blobHeight=blobHeight;state.overviewVisible=overviewVisible;state.parametersVisible=parametersVisible;
        state.liveAudition=liveAudition;
        state.pitchTargetMode=static_cast<int>(targetMode);
        state.pitchScaleRoot=scaleRoot;state.pitchScaleMode=scaleMode;state.scaleWhiteKeys=scaleWhiteKeys;
        state.midiVisible=midiVisible;state.midiEntireTrack=midiEntireTrack;
        state.midiSource=midiSource?keyFor(*midiSource):juce::String{};
        state.pinnedTracks.clear();state.enabledTracks.clear();
        for(const auto& track:pinnedTracks)state.pinnedTracks.add(keyFor(track));
        for(const auto& track:enabledTracks)state.enabledTracks.add(keyFor(track));
        if(!focusHorizontalPending&&!focusVerticalPending&&viewport.getViewHeight()>rulerHeight&&clip.length>0){
            auto& saved=state.clip(keyFor(id));saved.viewportValid=true;
            saved.pitchCentre=viewportPitchCentre();
            saved.xOffset=viewport.getViewPositionX()-clipFocusX();
        }
    }
    void loadClipView(){
        const auto& saved=owner.view.pitchEditor(viewProjectKey).clip(keyFor(id));
        focusHorizontalPending=focusVerticalPending=true;
        savedXOffset=saved.viewportValid?saved.xOffset:0;
        pendingPitchCentre=saved.viewportValid?std::optional<double>{saved.pitchCentre}:std::nullopt;
    }
    void loadView(){
        viewProjectKey=keyFor(owner.project()->id);
        const auto& state=owner.view.pitchEditor(viewProjectKey);
        trackView=state.trackView;beatWidth=static_cast<float>(state.beatWidth);rowHeight=static_cast<float>(state.rowHeight);
        blobHeight=static_cast<float>(state.blobHeight);blobHeightField.setValue(blobHeight);
        parametersVisible=state.parametersVisible;
        liveAudition=state.liveAudition;
        targetMode=static_cast<TargetMode>(state.pitchTargetMode);
        scaleRoot=state.pitchScaleRoot;scaleMode=state.pitchScaleMode;scaleWhiteKeys=state.scaleWhiteKeys;
        correctionTarget.setButtonText(targetCaption());
        overviewVisible=state.overviewVisible;overview.setVisible(overviewVisible);
        zoomAnchorFraction=.5f;manualNavigationTick.reset();
        midiVisible=state.midiVisible;midiEntireTrack=state.midiEntireTrack;
        midiSource=state.midiSource.isNotEmpty()?std::optional<mrs::Id>{mrs::Id{state.midiSource.toStdString()}}:std::nullopt;
        pinnedTracks.clear();enabledTracks.clear();
        for(const auto& track:state.pinnedTracks)pinnedTracks.push_back(mrs::Id{track.toStdString()});
        for(const auto& track:state.enabledTracks)enabledTracks.push_back(mrs::Id{track.toStdString()});
        loadClipView();
    }
    void setTrackView(bool next){
        if(trackView==next)return;
        rememberView();trackView=next;
        clearSelection();projectionDirty=true;focusHorizontalPending=true;savedXOffset=0;
        updateSelectedControls();updateProjection(owner.app.stretch_status());rememberView();
    }
    mrs::Sample rangeStart() const {return trackView&&displayEnd>displayStart?displayStart:clip.start;}
    mrs::Sample rangeEnd() const {return trackView&&displayEnd>displayStart?displayEnd:clip.start+clip.length;}
    static mrs::Sample noteOutput(const mrs::Clip& c,mrs::Sample source) {
        return c.pitch&&!c.pitch->bypass?mrs::pitch::timing_output_sample(c.pitch->timing,source):source;
    }
    static mrs::Sample noteSource(const mrs::Clip& c,mrs::Sample output) {
        return c.pitch&&!c.pitch->bypass?mrs::pitch::timing_source_sample(c.pitch->timing,output):output;
    }
    mrs::Sample visualOutput(const mrs::Clip& c,mrs::Sample source) const {
        if(timingDrag&&timingDrag->clip.id==c.id&&timingDrag->requested)
            return mrs::pitch::timing_output_sample(timingDrag->preview,source);
        return noteOutput(c,source);
    }
    mrs::Sample visualSource(const mrs::Clip& c,mrs::Sample output) const {
        if(timingDrag&&timingDrag->clip.id==c.id&&timingDrag->requested)
            return mrs::pitch::timing_source_sample(timingDrag->preview,output);
        return noteSource(c,output);
    }
    bool pinned(const mrs::Id& track) const {
        return std::find(pinnedTracks.begin(),pinnedTracks.end(),track)!=pinnedTracks.end();
    }
    bool enabledTrack(const mrs::Id& track) const {
        return std::find(enabledTracks.begin(),enabledTracks.end(),track)!=enabledTracks.end();
    }
    bool editable(const mrs::Clip& c) const {
        return c.id==id||(trackView&&(c.track==clip.track||
            (!pinned(c.track)&&enabledTrack(c.track))));
    }
    bool isSelected(const mrs::Id& clipId,std::size_t index) const {
        return std::any_of(selection.begin(),selection.end(),[&](const auto& key){
            return key.clip==clipId&&key.index==index;
        });
    }
    void cancelGesture(){
        if(dragging)stopAudition();
        dragNote.reset();lastDragPreview.reset();
        if(marquee)selection=marqueeBase;
        marquee=false;dragging=false;dragDelta=0;marqueeBase.clear();
        gestureGroups.clear();gestureSession.reset();gestureAllowed.clear();
    }
    void clearSelection(){
        stopAudition();hideSpeaker();cancelGesture();selection.clear();syncCorrectionSelection();updateCorrectionControls();
    }
    template<class F> void visitEditable(F&& visit) const {
        if(clip.pitch&&analysis)visit(clip,analysis);
        for(const auto& item:extraClips)if(item.analysis&&item.clip.pitch&&editable(item.clip))
            visit(item.clip,item.analysis);
    }
    std::vector<mrs::Id> editableIds() const {
        std::vector<mrs::Id> ids;
        visitEditable([&](const auto& c,const auto&){ids.push_back(c.id);});
        return ids;
    }
    static bool hasCustomSegments(const mrs::Clip& c){
        return c.pitch&&(!c.pitch->segments.empty()||!c.pitch->segment_shifts.empty()||
            !c.pitch->segment_overrides.empty());
    }
    static std::size_t noteCount(const mrs::Clip& c,const mrs::pitch::Analysis& a){
        return c.pitch&&!c.pitch->segments.empty()?c.pitch->segments.size():a.notes.size();
    }
    static mrs::pitch::AnalysisNote editorNote(const mrs::Clip& c,const mrs::pitch::Analysis& a,std::size_t index){
        if(c.pitch&&!c.pitch->segments.empty()){
            const auto& segment=c.pitch->segments.at(index);
            return {segment.begin,segment.end,segment.midi_pitch};
        }
        return a.notes.at(index);
    }
    static std::size_t firstEditorNote(const mrs::Clip& c,const mrs::pitch::Analysis& a,mrs::Sample sample){
        const auto first=[&](const auto& notes){
            return static_cast<std::size_t>(std::lower_bound(notes.begin(),notes.end(),sample,
                [](const auto& note,mrs::Sample pos){return note.end<=pos;})-notes.begin());
        };
        return c.pitch&&!c.pitch->segments.empty()?first(c.pitch->segments):first(a.notes);
    }
    static NoteKey noteKey(const mrs::Clip& c,const std::shared_ptr<const mrs::pitch::Analysis>& a,
                           std::size_t index){
        const auto note=editorNote(c,*a,index);
        return {c.id,index,a,note.begin,note.end};
    }
    static std::optional<std::size_t> resolveNote(const NoteKey& key,const mrs::Clip& c,
            const std::shared_ptr<const mrs::pitch::Analysis>& a){
        if(!a||a!=key.source||key.clip!=c.id||!c.pitch||c.pitch->analysis!=a->key)return {};
        const auto matches=[&](std::size_t index){
            if(index>=noteCount(c,*a))return false;
            const auto note=editorNote(c,*a,index);
            return note.begin==key.begin&&note.end==key.end;
        };
        if(matches(key.index))return key.index;
        const auto index=firstEditorNote(c,*a,key.begin);
        if(matches(index))return index;
        return {};
    }
    void restoreSelection(std::vector<NoteKey> keys){
        selection.clear();
        // Keep only an intact selection. A split or merge of a target itself
        // invalidates the gesture instead of moving it to a neighbour.
        for(auto& key:keys){
            std::optional<std::size_t> current;
            visitEditable([&](const auto& c,const auto& a){
                if(c.id==key.clip && noteOutput(c,key.end)>c.source_offset &&
                   noteOutput(c,key.begin)<c.source_offset+c.length)
                    current=resolveNote(key,c,a);
            });
            if(!current)return;
            key.index=*current;
        }
        selection=std::move(keys);
    }
    std::vector<mrs::pitch::NoteSelection> selectedGroups() const {
        std::vector<mrs::pitch::NoteSelection> groups;
        visitEditable([&](const auto& c,const auto& a){
            mrs::pitch::NoteSelection group{c,a,{}};
            group.effective_segment_indices=hasCustomSegments(c);
            for(const auto& key:selection)if(auto index=resolveNote(key,c,a)){
                if(noteOutput(c,key.end)>c.source_offset&&noteOutput(c,key.begin)<c.source_offset+c.length)
                    group.notes.push_back(*index);
            }
            if(!group.notes.empty())groups.push_back(std::move(group));
        });
        // Never silently apply only the surviving part of a captured group.
        std::size_t resolved=0;
        for(const auto& group:groups)resolved+=group.notes.size();
        if(resolved!=selection.size())return {};
        return groups;
    }
    struct PointPresentation {
        double manual{},center{},strength{},drift{},modulation{1.0},modAnchor{},drawing{};
        double leftValue{},rightValue{};
        bool corrected{},hasStrength{};
    };
    static PointPresentation presentationAt(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note,mrs::Sample sample){
        PointPresentation result;result.modAnchor=note.midi_pitch;
        if(!c.pitch)return result;
        const auto& instance=*c.pitch;
        const auto found=std::lower_bound(instance.edits.begin(),instance.edits.end(),sample,
            [](const auto& edit,mrs::Sample at){return edit.end<=at;});
        if(found!=instance.edits.end()&&found->begin<=sample){
            result.manual=found->semitones;result.center=found->center_offset;
            result.strength=found->center_strength.value_or(0.0);result.hasStrength=found->center_strength.has_value();
            result.drift=found->drift_correction;result.modulation=found->contour.modulation;
            result.modAnchor=found->original_pitch;
            result.leftValue=found->contour.left_slope;result.rightValue=found->contour.right_slope;
            result.drawing=mrs::drawn_pitch_offset(found->drawn_curve,found->begin,found->end,sample);
            result.corrected=true;
        }
        using Parameter=mrs::PitchSegmentParameter;
        if(!instance.segment_overrides.empty())for(unsigned p=static_cast<unsigned>(Parameter::restore);p<=static_cast<unsigned>(Parameter::draw);++p){
            const auto parameter=static_cast<Parameter>(p);
            const auto& overrides=instance.segment_overrides;
            const auto at=std::lower_bound(overrides.begin(),overrides.end(),std::pair{parameter,sample},
                [](const auto& item,const auto& key){return item.parameter<key.first||
                    (item.parameter==key.first&&item.end<=key.second);});
            if(at==overrides.end()||at->parameter!=parameter||at->begin>sample)continue;
            switch(parameter){
                case Parameter::restore:result=PointPresentation{};result.modAnchor=note.midi_pitch;break;
                case Parameter::center:result.center=at->value;result.strength=at->reference;result.hasStrength=true;break;
                case Parameter::drift:result.drift=at->value;break;
                case Parameter::modulation:result.modulation=at->value;result.modAnchor=at->reference;break;
                case Parameter::left_slope:result.leftValue=at->value;break;
                case Parameter::right_slope:result.rightValue=at->value;break;
                case Parameter::draw:result.drawing=mrs::drawn_pitch_offset(at->curve,at->domain_begin,at->domain_end,sample);break;
            }
            result.corrected=true;
        }
        const auto& shifts=instance.segment_shifts;
        const auto shift=std::lower_bound(shifts.begin(),shifts.end(),sample,
            [](const auto& span,mrs::Sample at){return span.end<=at;});
        if(shift!=shifts.end()&&shift->begin<=sample){result.manual+=shift->semitones;result.corrected=true;}
        return result;
    }
    static const mrs::PitchNoteEdit* originalEdit(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note){
        if(!c.pitch)return nullptr;
        const auto& edits=c.pitch->edits;
        const auto at=std::lower_bound(edits.begin(),edits.end(),note.begin,
            [](const auto& e,mrs::Sample sample){return e.begin<sample;});
        return at!=edits.end()&&at->begin==note.begin&&at->end==note.end?&*at:nullptr;
    }
    static std::optional<mrs::PitchNoteEdit> editForClip(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note){
        if(!c.pitch)return {};
        if(!hasCustomSegments(c)){
            if(const auto* at=originalEdit(c,note))return mrs::PitchNoteEdit{at->begin,at->end,at->original_pitch,
                at->semitones,at->drift_correction,at->center_offset,at->center_strength,at->contour,{}};
            return {};
        }
        // Duration-weighted nominal parameters for a merged blob. The drawn
        // curve itself is evaluated at source samples, not from this summary.
        const auto& instance=*c.pitch;
        std::vector<mrs::Sample> boundaries{note.begin,note.end};
        const auto append=[&](const auto& span){
            boundaries.push_back(std::max(note.begin,span.begin));boundaries.push_back(std::min(note.end,span.end));
        };
        const auto appendSorted=[&](const auto& ranges){
            auto it=std::lower_bound(ranges.begin(),ranges.end(),note.begin,
                [](const auto& span,mrs::Sample pos){return span.end<=pos;});
            for(;it!=ranges.end()&&it->begin<note.end;++it)append(*it);
        };
        appendSorted(instance.edits);appendSorted(instance.segment_shifts);
        using Parameter=mrs::PitchSegmentParameter;
        for(unsigned p=static_cast<unsigned>(Parameter::restore);p<=static_cast<unsigned>(Parameter::draw);++p){
            const auto parameter=static_cast<Parameter>(p);
            const auto& ranges=instance.segment_overrides;
            auto it=std::lower_bound(ranges.begin(),ranges.end(),std::pair{parameter,note.begin},
                [](const auto& item,const auto& key){return item.parameter<key.first||
                    (item.parameter==key.first&&item.end<=key.second);});
            for(;it!=ranges.end()&&it->parameter==parameter&&it->begin<note.end;++it)append(*it);
        }
        std::sort(boundaries.begin(),boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
        mrs::PitchNoteEdit summary{note.begin,note.end,note.midi_pitch};
        summary.contour.modulation=0.0;
        bool present=false;double strength{};
        for(std::size_t i=1;i<boundaries.size();++i){
            const auto at=boundaries[i-1]+(boundaries[i]-boundaries[i-1])/2;
            const auto part=presentationAt(c,note,at);
            const auto weight=static_cast<double>(boundaries[i]-boundaries[i-1])/static_cast<double>(note.end-note.begin);
            present=present||part.corrected;
            summary.semitones+=part.manual*weight;summary.center_offset+=part.center*weight;
            summary.drift_correction+=part.drift*weight;summary.contour.modulation+=part.modulation*weight;
            strength+=part.strength*weight;
            if(part.hasStrength)summary.center_strength=0.0;
        }
        if(summary.center_strength)summary.center_strength=strength;
        summary.contour.left_slope=presentationAt(c,note,note.begin).leftValue;
        summary.contour.right_slope=presentationAt(c,note,note.end-1).rightValue;
        return present?std::optional<mrs::PitchNoteEdit>{std::move(summary)}:std::nullopt;
    }
    static double shiftForClip(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note){
        const auto edit=editForClip(c,note);
        return edit?edit->pitch_shift():0.0;
    }
    static mrs::PitchCurve drawingSeed(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note){
        if(!hasCustomSegments(c)){
            if(const auto* edit=originalEdit(c,note))return edit->drawn_curve;
            return {};
        }
        // Sample inherited drawing into the selected note's new drawing domain.
        // Merely opening the tool never publishes or rewrites the inherited curve.
        const auto spacing=std::max<mrs::Sample>(1,(note.end-note.begin)/
            static_cast<mrs::Sample>(mrs::max_pitch_curve_points)+1);
        mrs::PitchCurve result;
        bool nonzero=false;
        for(auto at=note.begin+spacing;at<note.end;at+=spacing){
            const auto value=presentationAt(c,note,at).drawing;
            nonzero=nonzero||std::abs(value)>1.e-9;
            result.push_back({at,value});
        }
        if(!nonzero)result.clear();
        return result;
    }
    bool gridKeyIsDark(int pitch) const{
        if(trackView&&scaleWhiteKeys){
            const auto pitchClass=(pitch-scaleRoot+12)%12;
            return (scaleOptions[static_cast<std::size_t>(scaleMode)].intervals&(1u<<pitchClass))==0;
        }
        constexpr unsigned blackKeys=0x054a;
        return (blackKeys&(1u<<(pitch%12)))!=0;
    }
    void indexMidiTargets(){
        midiLatestEnd.clear();midiLatestEnd.reserve(midiNotes.size());
        mrs::Sample latest{};
        for(const auto& note:midiNotes){
            latest=std::max(latest,note.end_sample);midiLatestEnd.push_back(latest);
        }
    }
    std::optional<int> targetPitch(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note,double center) const{
        if(!std::isfinite(center))return {};
        center=std::clamp(center,0.0,127.0);
        if(targetMode==TargetMode::chromatic)return static_cast<int>(std::round(center));
        if(targetMode==TargetMode::scale)
            return mrs::pitch::nearest_scale_pitch(center,scaleRoot,scaleOptions[static_cast<std::size_t>(scaleMode)].intervals);
        const auto first=std::max(note.begin,c.source_offset),end=std::min(note.end,c.source_offset+c.length);
        if(first>=end||midiNotes.empty())return {};
        const auto middle=c.start+(first-c.source_offset)+(end-first)/2;
        const auto last=std::upper_bound(midiNotes.begin(),midiNotes.end(),middle,
            [](mrs::Sample sample,const auto& guide){return sample<guide.begin_sample;});
        auto index=static_cast<std::size_t>(last-midiNotes.begin());
        std::optional<int> nearest;
        while(index>0&&midiLatestEnd[index-1]>middle){
            const auto& guide=midiNotes[--index];
            if(guide.end_sample<=middle||std::abs(guide.pitch-note.midi_pitch)>48)continue;
            if(!nearest||std::abs(center-guide.pitch)<std::abs(center-*nearest)||
                (std::abs(center-guide.pitch)==std::abs(center-*nearest)&&guide.pitch>*nearest))nearest=guide.pitch;
        }
        return nearest;
    }
    juce::Colour intonationColour(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note,
                                  double center,juce::Colour neutral) const{
        const auto target=targetPitch(c,note,center);
        if(!target)return neutral;
        const auto position=static_cast<float>(std::min(1.0,2.0*std::abs(center-*target)));
        const juce::Colour blue(0xff32aaff),violet(0xffbf55ff),red(0xffff3458);
        return position<.5f?blue.interpolatedWith(violet,position*2.f):violet.interpolatedWith(red,(position-.5f)*2.f);
    }
    void resolveCorrectionTargets(std::vector<mrs::pitch::NoteSelection>& groups,bool fromDisplayedCenter=false) const{
        for(auto& group:groups){
            group.center_targets.clear();
            if(targetMode==TargetMode::chromatic&&!fromDisplayedCenter)continue;
            for(const auto index:group.notes){
                const auto note=editorNote(group.expected,*group.analysis,index);
                const auto edit=editForClip(group.expected,note);
                const auto center=note.midi_pitch+(edit?(fromDisplayedCenter?edit->pitch_shift():edit->semitones):0.0);
                const auto target=targetPitch(group.expected,note,center);
                if(target&&std::abs(*target-note.midi_pitch)<=48)group.center_targets.emplace(index,*target);
            }
        }
    }
    double displayedShift(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note,std::size_t index) const{
        const auto edit=editForClip(c,note);
        if(fineHandle.gesturing()&&isSelected(c.id,index))
            return (edit?edit->pitch_shift():0.0)+(fineHandle.value()-handleBaseline[0])/100.0;
        if(!dragging&&!marquee&&correctCenter.getToggleState()&&centerStrength.value()!=recalledCenter&&correctionRevision==projectionRevision){
            const auto group=std::find_if(correctionGroups.begin(),correctionGroups.end(),
                [&](const auto& target){return target.expected.id==c.id;});
            if(group!=correctionGroups.end()&&std::binary_search(group->notes.begin(),group->notes.end(),index)){
                const auto manual=edit?edit->semitones:0.0;
                const auto strength=centerStrength.value()/100.0;
                if(targetMode==TargetMode::chromatic)
                    return manual+mrs::pitch::chromatic_center_offset(note.midi_pitch,manual,strength);
                if(const auto at=group->center_targets.find(index);at!=group->center_targets.end())
                    return manual+mrs::pitch::guided_center_offset(note.midi_pitch,manual,strength,at->second);
            }
        }
        return edit?edit->pitch_shift():0.0;
    }
    mrs::PitchContour displayedContour(const mrs::Clip& c,const mrs::pitch::AnalysisNote& note,std::size_t index) const{
        const auto edit=editForClip(c,note);
        auto value=edit?edit->contour:mrs::PitchContour{};
        if(!dragging&&!marquee&&noteHandles.getToggleState()&&isSelected(c.id,index)){
            if(vibratoHandle.gesturing())value.modulation=vibratoHandle.value()/100.0;
            const mrs::pitch::NoteAddress address{c.id,index};
            if(leftSlopeHandle.gesturing()&&correctionEdges.left==address)value.left_slope=leftSlopeHandle.value();
            if(rightSlopeHandle.gesturing()&&correctionEdges.right==address)value.right_slope=rightSlopeHandle.value();
        }
        return value;
    }
    // Cache the response used by playback. Rebuilding the grid requires no
    // synthesis or WAV access and only happens when the edit/draft changes.
    struct DisplayShape {
        mrs::PitchInstance instance;
        mrs::desktop::PitchNetShapeCurve curve;
    };
    std::map<std::string, DisplayShape> displayShapes;

    const mrs::desktop::PitchNetShapeCurve* displayedShape(const mrs::Clip& c,
                                                          const mrs::pitch::Analysis& clipAnalysis) {
        if (!c.pitch || c.pitch->bypass) return nullptr;
        auto instance = *c.pitch;
        try {
            if (!dragging && !marquee && correctionRevision == projectionRevision) {
                mrs::pitch::PitchCorrection correction;
                correction.drift = correctionStrength().drift;
                if (noteHandles.getToggleState()) {
                    if (driftHandle.gesturing()) correction.drift = driftHandle.value() / 100.0;
                    if (leftSlopeHandle.gesturing()) correction.left_slope = leftSlopeHandle.value();
                    if (rightSlopeHandle.gesturing()) correction.right_slope = rightSlopeHandle.value();
                }
                if ((correction.drift || correction.left_slope || correction.right_slope) &&
                    std::any_of(correctionGroups.begin(), correctionGroups.end(),
                        [&](const auto& group) { return group.expected == c; })) {
                    // Evaluate the same phrase selection as the actual command
                    // so only its outer edges get the corresponding Slope.
                    mrs::Project project;
                    for (const auto& group : correctionGroups) project.clips.push_back(group.expected);
                    mrs::pitch::EditSelectedNotes{correctionGroups, std::nullopt, correction}.apply(project);
                    const auto updated = std::find_if(project.clips.begin(), project.clips.end(),
                        [&](const auto& item) { return item.id == c.id; });
                    instance = std::move(*updated->pitch);
                }
            }
            if (transitionHandle.gesturing() && transitionTarget && transitionTarget->expected==c)
                setTransition(instance,*transitionTarget,transitionHandle.value()/100.0);
            const auto hasShape = std::any_of(instance.edits.begin(), instance.edits.end(),
                [](const auto& edit) {
                    return edit.drift_correction > 0.0 ||
                        edit.contour.left_slope != 0.0 || edit.contour.right_slope != 0.0;
                }) || std::any_of(instance.segment_overrides.begin(), instance.segment_overrides.end(),
                [](const auto& edit) {
                    using Parameter = mrs::PitchSegmentParameter;
                    return edit.value != 0.0 && (edit.parameter == Parameter::drift ||
                        edit.parameter == Parameter::left_slope || edit.parameter == Parameter::right_slope ||
                        edit.parameter == Parameter::transition);
                });
            if (!hasShape && (!transitionTarget || transitionTarget->expected.id!=c.id)) return nullptr;
            const auto previous = displayShapes.find(c.id.value);
            if (previous != displayShapes.end() && previous->second.instance == instance)
                return &previous->second.curve;
            auto curve = mrs::desktop::PitchNetProcessor::shape_curve(clipAnalysis, instance);
            return &displayShapes.insert_or_assign(c.id.value, DisplayShape{std::move(instance), std::move(curve)}).first->second.curve;
        } catch (const std::invalid_argument&) {
            return nullptr;
        } catch (const std::runtime_error&) {
            return nullptr;
        }
    }

    static double shapeAt(const mrs::desktop::PitchNetShapeCurve* curve, mrs::Sample sample) {
        if (!curve || curve->semitones.empty()) return 0.0;
        const double position = std::clamp(static_cast<double>(sample) / curve->hop, 0.0,
                                           static_cast<double>(curve->semitones.size() - 1));
        const auto first = static_cast<std::size_t>(position);
        const auto next = std::min(first + 1, curve->semitones.size() - 1);
        return std::lerp(static_cast<double>(curve->semitones[first]),
                        static_cast<double>(curve->semitones[next]), position - first);
    }

    void updateProjection(const mrs::desktop::Application::StretchStatus& state){
        const auto session=owner.app.pitch_session();
        const auto projectState=owner.app.services().projects->state();
        const auto& project=*projectState.project;
        if(viewInitialized&&viewProjectKey!=keyFor(project.id))return;
        if(session!=projectionSession){
            if(extraLookup)extraLookup->stop.request_stop();
            if(analysisLookup){analysisLookup->stop.request_stop();retiredAnalysisLookups.push_back(std::move(analysisLookup));}
            analysis.reset();statusRevision=~std::uint64_t{};
            projectionSession=session;extraClips.clear();midiNotes.clear();
            clearSelection();loadView();projectionDirty=true;
        }
        if(projectionDirty||projectionRevision!=projectState.revision){
            displayShapes.clear();
            projectionDirty=false;projectionRevision=projectState.revision;
            std::vector<NoteKey> priorSelection;
            if(selectionRevision!=projectState.revision){
                if(!dragging&&!marquee&&!timingDrag&&!drawingNote&&!correctionDirty())
                    priorSelection=selection;
                clearSelection();
                selectionRevision=projectState.revision;
            }
            auto previous=std::move(extraClips);extraClips.clear();
            displayStart=clip.start;displayEnd=clip.start+clip.length;
            std::erase_if(pinnedTracks,[&](const auto& track){
                return std::none_of(project.tracks.begin(),project.tracks.end(),
                    [&](const auto& t){return t.id==track;});
            });
            std::erase_if(enabledTracks,[&](const auto& track){
                return std::none_of(project.tracks.begin(),project.tracks.end(),[&](const auto& t){return t.id==track;});
            });
            if(session&&!session->closed()){
                for(const auto& v:session->instances(clip.track)){
                    if(v.clip==id||!(v.track==clip.track?trackView:pinned(v.track)||(trackView&&enabledTrack(v.track))))continue;
                    const auto c=session->find(v.clip);
                    if(!c||!c->pitch)continue;
                    if(trackView&&editable(*c)){
                        displayStart=std::min(displayStart,c->start);
                        displayEnd=std::max(displayEnd,c->start+c->length);
                    }
                    ExtraClip item{*c};
                    const auto old=std::find_if(previous.begin(),previous.end(),[&](const auto& entry){
                        return entry.clip.id==c->id&&entry.clip.source==c->source&&entry.clip.pitch&&
                            entry.clip.pitch->analysis==c->pitch->analysis;
                    });
                    if(old!=previous.end()){item.analysis=old->analysis;item.attempted=old->attempted;}
                    if(!item.analysis&&analysis&&clip.pitch&&c->source==clip.source&&
                        c->pitch->analysis==clip.pitch->analysis)item.analysis=analysis;
                    extraClips.push_back(std::move(item));
                }
                midiNotes=midiSource?session->midi_reference(*midiSource,midiEntireTrack):
                    std::vector<mrs::pitch::MidiReferenceNote>{};
            }else midiNotes.clear();
            if(!priorSelection.empty())restoreSelection(std::move(priorSelection));
            indexMidiTargets();resolveCorrectionTargets(correctionGroups);
            if(extraLookup&&std::none_of(extraClips.begin(),extraClips.end(),[&](const auto& item){
                return item.clip.id==extraLookup->clip&&item.clip.source==extraLookup->source&&item.clip.pitch&&
                    item.clip.pitch->analysis==extraLookup->key&&extraLookup->session==session;
            }))extraLookup->stop.request_stop();
            const auto t=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& track){return track.id==clip.track;});
            activeTint=t!=project.tracks.end()&&t->color?juce::Colour(0xff000000u|*t->color):juce::Colour(0xff6d91ad);
            viewMenu.setButtonText(trackView?"Track view":"Clip view");
            if(!dragging&&!marquee){fitPitchRangeToAnalysis();layoutCanvas();}
            updateSelectedControls();rememberView();
        }
        if(extraLookup&&extraLookup->result.wait_for(std::chrono::seconds(0))==std::future_status::ready){
            auto job=std::move(extraLookup);
            std::shared_ptr<const mrs::pitch::Analysis> verified;
            try{verified=job->result.get();}catch(const std::exception&){}
            if(verified&&job->session==session&&!job->stop.stop_requested())
                for(auto& item:extraClips)if(item.clip.id==job->clip&&item.clip.source==job->source&&
                    item.clip.pitch&&item.clip.pitch->analysis==job->key){
                    item.analysis=verified;if(!dragging&&!marquee){fitPitchRangeToAnalysis();layoutCanvas();}break;
                }
        }
        if(extraLookup||!session||session->closed())return;
        // At most one extra source-verification worker per editor. No
        // inference or hashing in paint, and no retry loop on stale media.
        for(auto& item:extraClips){
            if(item.analysis||!item.clip.pitch||item.attempted==state.revision)continue;
            item.attempted=state.revision;
            const auto instance=*item.clip.pitch;
            if(analysis&&clip.pitch&&item.clip.source==clip.source&&instance.analysis==clip.pitch->analysis){
                item.analysis=analysis;if(!dragging&&!marquee){fitPitchRangeToAnalysis();layoutCanvas();}continue;
            }
            if(!session->find_analysis(instance.analysis))continue;
            try{
                const auto path=owner.app.pitch_source_file(item.clip.id);
                auto job=std::make_shared<ExtraLookup>();job->session=session;job->clip=item.clip.id;
                job->source=item.clip.source;job->key=instance.analysis;
                const auto stop=job->stop;
                job->result=std::async(std::launch::async,[session,instance,path,stop]{
                    return mrs::desktop::find_current_pitch_analysis(session,instance,path,stop.get_token());
                });
                extraLookup=std::move(job);
            }catch(const std::exception&){}
            break;
        }
    }
    bool activatePitchClip(const mrs::Id& next){
        const auto p=owner.project();
        const auto target=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==next&&!c.midi;});
        if(target==p->clips.end()||viewProjectKey!=keyFor(p->id))return false;
        if(next==id)return true;
        rememberView();
        // Explicit activation temporarily overrides the saved reference role.
        // Keep the pin preference for when the original active track returns.
        id=next;hostId=next;clearSelection();seekingRuler=false;
        if(analysisLookup){analysisLookup->stop.request_stop();retiredAnalysisLookups.push_back(std::move(analysisLookup));}
        analysis.reset();analysisKey.reset();statusRevision=~std::uint64_t{};
        projectionDirty=true;loadClipView();
        reloadClip();updateSelectedControls();updateProjection(owner.app.stretch_status());
        canvas.repaint();return true;
    }
    void chooseTrack(const mrs::Id& track){
        const auto p=owner.project();
        const auto head=owner.app.engine()->state().sample;
        const mrs::Clip* first=nullptr;const mrs::Clip* atHead=nullptr;const mrs::Clip* current=nullptr;
        for(const auto& c:p->clips)if(c.track==track&&c.pitch&&!c.midi){
            if(!first||c.start<first->start)first=&c;
            if(c.start<=head&&head<c.start+c.length)atHead=&c;
            if(c.id==id)current=&c;
        }
        const auto* focus=current?current:atHead?atHead:first;
        if(!focus)return;
        const auto next=focus->id;
        setTrackView(true);
        if(!activatePitchClip(next))return;
        owner.selectedClip=next;owner.selectedTrack=track;owner.selectedClips={next.value};
        owner.view.pitchEditor(viewProjectKey).clip(keyFor(next)).editorMode=1;
        if(owner.dockedEditor.get()==this)owner.dockedClip=next;
        if(auto* window=findParentComponentOfClass<EditorWindow>())
            window->getProperties().set("mrs-midi-id",keyFor(next));
        rememberView();owner.refresh();owner.saveSettings();
    }
    void showActiveTrackMenu(){
        const auto store=owner.app.services().projects;const auto p=owner.project();
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        std::vector<mrs::Id> choices;
        for(const auto& track:p->tracks){
            if(track.id!=clip.track&&std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){
                return c.track==track.id&&c.pitch&&!c.midi;
            }))continue;
            choices.push_back(track.id);
            menu.addItem(static_cast<int>(choices.size()),juce::String::fromUTF8(track.name.c_str()),true,track.id==clip.track);
        }
        auto safe=juce::Component::SafePointer<PitchClipPanel>(this);
        menu.showMenuAsync(studioPopupOptions(&activeTrack),[safe,store,choices=std::move(choices)](int choice){
            if(!safe||store!=safe->owner.app.services().projects||choice<=0||choice>static_cast<int>(choices.size()))return;
            const auto& track=choices[static_cast<std::size_t>(choice-1)];
            if(track!=safe->clip.track)safe->chooseTrack(track);
        });
    }
    void toggleParameters(){
        parametersVisible=!parametersVisible;
        resized();
    }
    static constexpr std::array<const char*,12> scaleRoots{"C","C#","D","Eb","E","F","F#","G","Ab","A","Bb","B"};
    juce::String targetCaption() const{
        if(targetMode==TargetMode::midi_reference)return "MIDI Reference";
        if(targetMode==TargetMode::scale)return juce::String(scaleRoots[static_cast<std::size_t>(scaleRoot)])+" Scale";
        return "Chromatic";
    }
    void choosePitchTarget(TargetMode mode,int root,int scale){
        cancelGesture();stopAudition();
        targetMode=mode;scaleRoot=root;scaleMode=scale;
        correctionTarget.setButtonText(targetCaption());
        correctionTarget.setTooltip(mode==TargetMode::scale?
            targetCaption()+" | "+scaleOptions[static_cast<std::size_t>(scaleMode)].name:
            mode==TargetMode::midi_reference?"Choose the guide in View / Tracks > MIDI reference":"Correct to the nearest semitone");
        resolveCorrectionTargets(correctionGroups);
        rememberView();owner.saveSettings();redrawCorrection();
    }
    template<class Add> juce::PopupMenu makePitchTargetMenu(const Add& add){
        juce::PopupMenu targets,roots,scales;
        for(auto* menu:{&targets,&roots,&scales})menu->setLookAndFeel(&owner.theme);
        add(targets,"Chromatic",[](auto& p){p.choosePitchTarget(TargetMode::chromatic,p.scaleRoot,p.scaleMode);},true,targetMode==TargetMode::chromatic);
        add(targets,"Scale",[](auto& p){p.choosePitchTarget(TargetMode::scale,p.scaleRoot,p.scaleMode);},true,targetMode==TargetMode::scale);
        add(targets,"MIDI Reference",[](auto& p){p.choosePitchTarget(TargetMode::midi_reference,p.scaleRoot,p.scaleMode);},true,targetMode==TargetMode::midi_reference);
        for(std::size_t i=0;i<scaleRoots.size();++i){
            const auto code=static_cast<int>(i);
            add(roots,scaleRoots[i],[code](auto& p){p.choosePitchTarget(TargetMode::scale,code,p.scaleMode);},true,scaleRoot==code);
        }
        for(std::size_t i=0;i<scaleOptions.size();++i){
            const auto code=static_cast<int>(i);
            add(scales,scaleOptions[i].name,[code](auto& p){p.choosePitchTarget(TargetMode::scale,p.scaleRoot,code);},true,scaleMode==code);
        }
        targets.addSeparator();
        targets.addSubMenu("Scale Root",roots);
        targets.addSubMenu("Scale Mode",scales);
        return targets;
    }
    void showPitchTargetMenu(){
        std::vector<std::function<void(PitchClipPanel&)>> actions;
        const auto add=[&](juce::PopupMenu& menu,juce::String title,std::function<void(PitchClipPanel&)> action,bool enabled,bool checked){
            actions.push_back(std::move(action));menu.addItem(static_cast<int>(actions.size()),title,enabled,checked);
        };
        auto menu=makePitchTargetMenu(add);
        juce::Component::SafePointer<PitchClipPanel> safe(this);
        const auto session=projectionSession;
        menu.showMenuAsync(studioPopupOptions(&correctionTarget),[safe,session,actions=std::move(actions)](int choice){
            if(safe&&session==safe->owner.app.pitch_session()&&choice>0&&choice<=static_cast<int>(actions.size()))
                actions[static_cast<std::size_t>(choice-1)](*safe);
        });
    }
    void showViewMenu(){
        const auto session=owner.app.pitch_session();
        const auto store=owner.app.services().projects;const auto p=owner.project();
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        std::vector<std::function<void(PitchClipPanel&)>> actions;
        const auto add=[&](juce::PopupMenu& target,juce::String title,
                           std::function<void(PitchClipPanel&)> action,bool enabled=true,bool checked=false){
            actions.push_back(std::move(action));target.addItem(static_cast<int>(actions.size()),title,enabled,checked);
        };
        add(menu,"Clip only",[](auto& panel){panel.setTrackView(false);},true,!trackView);
        add(menu,"Entire track",[](auto& panel){panel.setTrackView(true);},true,trackView);
        add(menu,"Scale on white keys",[](auto& panel){
            panel.scaleWhiteKeys=!panel.scaleWhiteKeys;panel.canvas.repaint();
        },trackView,trackView&&scaleWhiteKeys);
        add(menu,"Live Audition",[](auto& panel){
            panel.liveAudition=!panel.liveAudition;
            if(!panel.liveAudition&&!panel.playingNote)panel.stopAudition();
        },true,liveAudition);
        add(menu,"Scrubbing",[](auto& panel){panel.scrubbing=!panel.scrubbing;},true,scrubbing);
        add(menu,"Show parameters",[](auto& panel){panel.toggleParameters();},true,parametersVisible);
        add(menu,"Show overview",[](auto& panel){
            panel.overviewVisible=!panel.overviewVisible;panel.overview.setVisible(panel.overviewVisible);panel.resized();
        },true,overviewVisible);
        add(menu,"Reset Blob Height",[](auto& panel){panel.setBlobHeight(100.0);},blobHeight!=100.f);
        menu.addSubMenu("Correction Target",makePitchTargetMenu(add));
        menu.addSeparator();
        juce::PopupMenu refs,edits,midi;
        for(auto* sub:{&refs,&edits,&midi})sub->setLookAndFeel(&owner.theme);
        add(refs,"Clear references",[](auto& panel){panel.pinnedTracks.clear();panel.clearSelection();panel.projectionDirty=true;},!pinnedTracks.empty());
        add(edits,"Only active track",[](auto& panel){panel.enabledTracks.clear();panel.clearSelection();panel.projectionDirty=true;},!enabledTracks.empty());
        for(const auto& track:p->tracks){
            if(std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.track==track.id&&c.pitch&&!c.midi;}))continue;
            const auto trackId=track.id;const auto name=juce::String::fromUTF8(track.name.c_str());
            if(track.id==clip.track)continue;
            add(refs,name,[trackId](auto& panel){
                if(panel.pinned(trackId))std::erase(panel.pinnedTracks,trackId);
                else{panel.pinnedTracks.push_back(trackId);std::erase(panel.enabledTracks,trackId);}
                panel.clearSelection();panel.projectionDirty=true;
            },true,pinned(trackId));
            add(edits,name+(pinned(trackId)?" (read-only reference)":""),[trackId](auto& panel){
                if(panel.pinned(trackId))return;
                if(panel.enabledTrack(trackId))std::erase(panel.enabledTracks,trackId);
                else panel.enabledTracks.push_back(trackId);
                panel.clearSelection();panel.projectionDirty=true;
            },!pinned(trackId),enabledTrack(trackId));
        }
         menu.addSubMenu("Vocal references (read-only)",refs);
        menu.addSubMenu("Additional editable tracks",edits,trackView);
        add(midi,"Show MIDI reference",[](auto& panel){panel.midiVisible=!panel.midiVisible;panel.projectionDirty=true;},midiSource.has_value(),midiVisible);
        add(midi,"Clear MIDI reference",[](auto& panel){panel.stopAudition();panel.midiSource.reset();panel.midiVisible=false;panel.projectionDirty=true;},midiSource.has_value());
        for(const auto& track:p->tracks){
            juce::PopupMenu sources;sources.setLookAndFeel(&owner.theme);
            if(std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.track==track.id&&c.midi;}))continue;
            const auto trackId=track.id;
            add(sources,"Entire track",[trackId](auto& panel){panel.stopAudition();panel.midiSource=trackId;panel.midiEntireTrack=true;panel.midiVisible=true;panel.projectionDirty=true;},true,midiSource&&*midiSource==trackId&&midiEntireTrack);
            for(const auto& c:p->clips)if(c.track==trackId&&c.midi){
                const auto clipId=c.id;
                add(sources,juce::String::fromUTF8(c.name.c_str()),[clipId](auto& panel){panel.stopAudition();panel.midiSource=clipId;panel.midiEntireTrack=false;panel.midiVisible=true;panel.projectionDirty=true;},true,midiSource&&*midiSource==clipId&&!midiEntireTrack);
            }
            midi.addSubMenu(juce::String::fromUTF8(track.name.c_str()),sources);
        }
        menu.addSubMenu("MIDI reference",midi);
        menu.addSeparator();
        add(menu,"Audio editor / trim",[](auto& panel){
            auto* desktop=&panel.owner;const auto clipId=panel.id;
            desktop->run([desktop,clipId]{desktop->openClipEditor(clipId,false,true);});
        });
        auto safe=juce::Component::SafePointer<PitchClipPanel>(this);
        menu.showMenuAsync(studioPopupOptions(&viewMenu),[safe,session,store,actions=std::move(actions)](int choice){
            if(!safe||choice<=0||choice>static_cast<int>(actions.size())||
               session!=safe->owner.app.pitch_session()||store!=safe->owner.app.services().projects)return;
            actions[static_cast<std::size_t>(choice-1)](*safe);
            if(safe){safe->updateProjection(safe->owner.app.stretch_status());safe->rememberView();safe->owner.saveSettings();}
        });
    }
    double shiftFor(const mrs::pitch::AnalysisNote& note) const {
        return shiftForClip(clip,note);
    }
    void fitPitchRangeToAnalysis(){
        double low=127.0,high=0.0;bool found=false;
        if(analysis)for(std::size_t i=0;i<noteCount(clip,*analysis);++i){
            const auto note=editorNote(clip,*analysis,i);
            const auto pitch=note.midi_pitch+shiftFor(note);
            if(!std::isfinite(pitch))continue;
            low=std::min(low,pitch);high=std::max(high,pitch);found=true;
        }
        if(analysis)for(const auto& frame:analysis->frames)if(frame.hz>0.f&&std::isfinite(frame.hz)&&
            frame.confidence>0.f&&std::isfinite(frame.confidence)){
            const auto pitch=69.0+12.0*std::log2(static_cast<double>(frame.hz)/440.0);
            if(!std::isfinite(pitch))continue;
            low=std::min(low,pitch);high=std::max(high,pitch);found=true;
        }
        for(const auto& item:extraClips)if(item.analysis)for(std::size_t i=0;i<noteCount(item.clip,*item.analysis);++i){
            const auto note=editorNote(item.clip,*item.analysis,i);
            if(note.end<=item.clip.source_offset||note.begin>=item.clip.source_offset+item.clip.length)continue;
            const auto pitch=note.midi_pitch+shiftForClip(item.clip,note);
            low=std::min(low,pitch);high=std::max(high,pitch);found=true;
        }
        if(midiVisible)for(const auto& note:midiNotes){
            low=std::min(low,static_cast<double>(note.pitch));high=std::max(high,static_cast<double>(note.pitch));found=true;
        }
        if(!found)return;
        int nextMin=juce::jlimit(0,127,static_cast<int>(std::floor(low))-5);
        int nextMax=juce::jlimit(0,127,static_cast<int>(std::ceil(high))+5);
        if(nextMax-nextMin<24){
            const int centre=(nextMin+nextMax)/2;
            nextMin=std::max(0,centre-12);nextMax=std::min(127,nextMin+24);
            nextMin=std::max(0,nextMax-24);
        }
        // A wider reference range must not move the pitch currently on screen.
        if(!focusVerticalPending&&viewport.getViewHeight()>rulerHeight){
            pendingPitchCentre=viewportPitchCentre();focusVerticalPending=true;
        }
        pitchMin=nextMin;pitchMax=nextMax;
    }
    void updateTrackCaption(){
        const auto project=owner.project();
        const auto nameFor=[&](const mrs::Id& id){
            const auto at=std::find_if(project->tracks.begin(),project->tracks.end(),[&](const auto& track){return track.id==id;});
            return at==project->tracks.end()?juce::String("No track"):juce::String::fromUTF8(at->name.c_str());
        };
        const auto active=nameFor(clip.track);
        juce::StringArray allowed,targets;allowed.add(active);
        if(trackView)for(const auto& track:project->tracks)
            if(track.id!=clip.track&&enabledTrack(track.id)&&!pinned(track.id))
                allowed.add(juce::String::fromUTF8(track.name.c_str()));
        if(!selection.empty()){
            std::vector<mrs::Id> selectedIds;
            for(const auto& key:selection)
                if(std::find(selectedIds.begin(),selectedIds.end(),key.clip)==selectedIds.end())selectedIds.push_back(key.clip);
            visitEditable([&](const auto& c,const auto&){
                if(std::find(selectedIds.begin(),selectedIds.end(),c.id)!=selectedIds.end())
                    targets.addIfNotAlreadyThere(nameFor(c.track));
            });
        }
        const auto caption="Active: "+active+"  ▾";
        if(activeTrack.getButtonText()!=caption)activeTrack.setButtonText(caption);
        selectedTrackCaption=targets.isEmpty()?juce::String{}:targets.joinIntoString(" + ");
        activeTrack.setTooltip("Choose active track | Active: "+active+" | Editable: "+allowed.joinIntoString(", ")+
            (targets.isEmpty()?juce::String{}:" | Selected: "+selectedTrackCaption));
        selectedLabel.setTooltip(targets.isEmpty()?juce::String("No note selected"):"Editing: "+selectedTrackCaption);
    }
    static bool isTransitionAt(const mrs::PitchSegmentOverride& edit,mrs::Sample boundary){
        return edit.parameter==mrs::PitchSegmentParameter::transition&&
               edit.domain_begin+(edit.domain_end-edit.domain_begin)/2==boundary;
    }
    static void setTransition(mrs::PitchInstance& instance,const TransitionTarget& target,double amount){
        std::erase_if(instance.segment_overrides,[&](const auto& edit){return isTransitionAt(edit,target.boundary);});
        if(amount==0.0)return;
        const auto first=target.boundary-target.reach,last=target.boundary+target.reach;
        using Parameter=mrs::PitchSegmentParameter;
        instance.segment_overrides.push_back({first,last,first,last,Parameter::transition,amount});
        std::sort(instance.segment_overrides.begin(),instance.segment_overrides.end(),[](const auto& a,const auto& b){
            return a.parameter==b.parameter?a.begin<b.begin:a.parameter<b.parameter;
        });
    }
    void positionTransitionHandle(){
        if(!transitionTarget){transitionHandle.setVisible(false);return;}
        const auto& target=*transitionTarget;
        const auto x=static_cast<int>(std::lround(canvas.xForSource(target.expected,static_cast<double>(target.boundary))));
        const auto y=static_cast<int>(std::lround(canvas.yForPitch(target.pitch)));
        const auto view=viewport.getViewArea();
        const auto left=view.getX()+railWidth;
        const auto top=view.getY()+rulerHeight;
        if(x<left||x>=view.getRight()||view.getWidth()<railWidth+76||view.getHeight()<rulerHeight+80){
            transitionHandle.setVisible(false);return;
        }
        transitionHandle.setBounds(std::clamp(x-38,left,view.getRight()-76),
                                   std::clamp(y-82,top,view.getBottom()-80),76,80);
        transitionHandle.setVisible(true);
    }
    void updateTransitionHandle(){
        if(transitionHandle.gesturing()){
            if(transitionTarget&&correctionGroups.size()==1&&selection.size()==2&&
               correctionGroups.front().expected==transitionTarget->expected&&
               !timingTool.getToggleState()&&!separationTool.getToggleState()&&!drawPitch.getToggleState()){
                positionTransitionHandle();return;
            }
            transitionHandle.cancelGesture();
        }
        transitionTarget.reset();
        if(!dragging&&!marquee&&!timingTool.getToggleState()&&!separationTool.getToggleState()&&
           !drawPitch.getToggleState()&&correctionGroups.size()==1&&selection.size()==2){
            const auto& group=correctionGroups.front();
            if(group.notes.size()==2&&!group.expected.pitch->bypass&&group.notes[1]==group.notes[0]+1){
                const auto left=editorNote(group.expected,*group.analysis,group.notes[0]);
                const auto right=editorNote(group.expected,*group.analysis,group.notes[1]);
                auto reach=std::min({(left.end-left.begin)/2,(right.end-right.begin)/2,
                                          static_cast<mrs::Sample>(group.analysis->key.sample_rate*70/1000)});
                for(const auto& edit:group.expected.pitch->segment_overrides){
                    if(edit.parameter!=mrs::PitchSegmentParameter::transition||isTransitionAt(edit,left.end))continue;
                    const auto gap=std::max({mrs::Sample{0},edit.begin-left.end,left.end-edit.end});
                    reach=std::min(reach,gap);
                }
                const auto& frames=group.analysis->frames;
                const auto join=std::lower_bound(frames.begin(),frames.end(),left.end,
                    [](const auto& frame,mrs::Sample boundary){return frame.source_sample<boundary;});
                const auto voiced=[](const auto& frame){return frame.hz>0.f&&frame.confidence>=.5f;};
                if(left.end==right.begin&&reach>=static_cast<mrs::Sample>(group.analysis->key.sample_rate*512/44100)&&join!=frames.begin()&&join!=frames.end()&&
                   voiced(*join)&&voiced(*std::prev(join))){
                    const auto pitch=(left.midi_pitch+shiftForClip(group.expected,left)+
                                      right.midi_pitch+shiftForClip(group.expected,right))/2.0;
                    transitionTarget=TransitionTarget{group.expected,left.end,reach,static_cast<float>(pitch)};
                    const auto& edits=group.expected.pitch->segment_overrides;
                    const auto existing=std::find_if(edits.begin(),edits.end(),[&](const auto& edit){return isTransitionAt(edit,left.end);});
                    transitionHandle.setValue(existing==edits.end()?0.0:existing->value*100.0);
                }
            }
        }
        positionTransitionHandle();
    }
    void commitTransition(double value){
        if(!transitionTarget||selectionRevision!=owner.app.services().projects->state().revision)return;
        auto target=*transitionTarget;
        auto next=*target.expected.pitch;
        setTransition(next,target,value/100.0);
        if(next==*target.expected.pitch)return;
        const auto keep=selection;
        bool committed=false;
        owner.run([&]{
            owner.app.set_pitch_instance(target.expected.id,std::move(next));
            committed=true;
        });
        reloadClip();projectionDirty=true;updateProjection(owner.app.stretch_status());
        if(committed){restoreSelection(keep);selectionRevision=projectionRevision;}
        updateSelectedControls();canvas.repaint();
    }
    void updateSelectedControls(){
        syncCorrectionSelection();
        updateTransitionHandle();
        updateCorrectionControls();
        updateTrackCaption();
        bypass.setToggleState(clip.pitch&&clip.pitch->bypass,juce::dontSendNotification);
        bypass.setEnabled(clip.pitch.has_value()&&static_cast<bool>(analysis));
        const auto resettingTiming=timingTool.getToggleState();
        reset.setTooltip(resettingTiming?"Reset timing for this clip":"Reset pitch corrections for this clip");
        reset.setEnabled(clip.pitch.has_value()&&(resettingTiming?!clip.pitch->timing.empty():
            !clip.pitch->edits.empty()||!clip.pitch->segment_shifts.empty()||
            !clip.pitch->segment_overrides.empty()||clip.pitch->bypass));
        bool canSeparate=false;
        visitEditable([&](const auto& c,const auto& a){canSeparate=canSeparate||noteCount(c,*a)>0;});
        separationTool.setEnabled(canSeparate);
        if(!canSeparate&&separationTool.getToggleState()){
            separationTool.setToggleState(false,juce::dontSendNotification);
            separationHover.reset();separationClickSplit=false;
            canvas.setMouseCursor(juce::MouseCursor::NormalCursor);
        }
        const auto count=selection.size();
        timingTool.setEnabled(canSeparate);
        const bool valid=count>0&&!dragging&&!marquee&&!drawPitch.getToggleState()&&!separationTool.getToggleState()&&!timingTool.getToggleState();
        for(auto* handle:handleControls())handle->setEnabled(valid&&!correctionGroups.empty());
        for(std::size_t i=0;i<3;++i)toneControls()[i]->setEnabled(valid&&!correctionGroups.empty());
        updateBreathControls();
        const auto showHandles=noteHandles.getToggleState();
        if(fineHandle.isVisible()!=showHandles)resized();
        pitchShift.setEnabled(valid);pitchCent.setEnabled(valid);restoreSelected.setEnabled(valid||!breathSelection.empty());
        if(!pitchShift.hasKeyboardFocus(true)||!valid)pitchShift.setValue(0.0);
        if(!pitchCent.hasKeyboardFocus(true)||!valid)pitchCent.setValue(0.0);
        pitchShift.setTooltip("Relative shift in semitones");
        pitchCent.setTooltip("Relative shift in cents");
        // Do not copy complete clip edit vectors at every pointer move.
        if(count==1){
            bool found=false;
            visitEditable([&](const auto& c,const auto& a){
                const auto& key=selection.front();
                if(key.clip!=c.id||key.index>=noteCount(c,*a))return;
                const auto note=editorNote(c,*a,key.index);
                const auto shift=displayedShift(c,note,key.index)+(dragging?dragDelta:0.0);
                const auto center=note.midi_pitch+shift;
                const auto target=targetPitch(c,note,center);
                const auto cents=target?" | "+juce::String(100.0*std::abs(center-*target),1)+" ct to target":juce::String{};
                const auto text="Note "+juce::String(center,2)+" | "+juce::String(shift,2)+" st"+cents+
                    (selectedTrackCaption.isEmpty()?juce::String{}:" | "+selectedTrackCaption);
                selectedLabel.setText(text,juce::dontSendNotification);
                selectedLabel.setTooltip(text);found=true;
            });
            if(found)return;
        }
        if(!breathSelection.empty()){
            const auto label=juce::String(static_cast<int>(breathSelection.size()))+" breaths";
            selectedLabel.setText(label,juce::dontSendNotification);selectedLabel.setTooltip(label);return;
        }
        selectedLabel.setText(count?juce::String(static_cast<int>(count))+" notes"+
            (dragging?" | "+juce::String(dragDelta,2)+" st":"")+
            (selectedTrackCaption.isEmpty()?juce::String{}:" | "+selectedTrackCaption):"No note selected",juce::dontSendNotification);
    }
    bool commitGroups(const std::shared_ptr<mrs::pitch::Session>& session,
                      const std::vector<mrs::Id>& allowed,
                      std::vector<mrs::pitch::NoteSelection> groups,std::optional<double> delta,
                      std::optional<mrs::pitch::PitchCorrection> correction={}){
        if(groups.empty())return false;
        const auto keep=selection;
        bool committed=false;
        owner.run([&]{
            owner.app.edit_pitch_notes(session,allowed,std::move(groups),delta,correction);
            committed=true;
        });
        reloadClip();projectionDirty=true;
        updateProjection(owner.app.stretch_status());
        if(committed){restoreSelection(keep);selectionRevision=owner.app.services().projects->state().revision;}
        updateSelectedControls();canvas.repaint();
        return committed;
    }
    void commitShift(std::optional<double> delta){
        if(dragging||marquee||(delta&&std::abs(*delta)<1.0e-9))return;
        if(selectionRevision!=owner.app.services().projects->state().revision){
            clearSelection();updateSelectedControls();canvas.repaint();return;
        }
        commitGroups(owner.app.pitch_session(),editableIds(),selectedGroups(),delta);
    }
    void syncCorrectionSelection(){
        if(marquee)return;
        if(correctionSelection==selection&&correctionRevision==selectionRevision)return;
        if(correctionDirty()&&!dragging)stopAudition();
        clearDrawing();
        correctionSelection=selection;
        correctionRevision=selectionRevision;
        correctionGroups=selectionRevision==owner.app.services().projects->state().revision?selectedGroups():
            std::vector<mrs::pitch::NoteSelection>{};
        if(std::any_of(correctionGroups.begin(),correctionGroups.end(),
            [](const auto& group){return group.expected.pitch->bypass;}))correctionGroups.clear();
        for(auto& group:correctionGroups)std::sort(group.notes.begin(),group.notes.end());
        correctionEdges=mrs::pitch::phrase_edges(correctionGroups);
        resolveCorrectionTargets(correctionGroups);
        recallCorrection();
        resetCorrection();
        recallNoteHandles();
        recallToneHandles();
    }
    std::array<kit::MRKnob*,4> toneControls(){
        return {&formantHandle,&levelHandle,&balanceHandle,&breathLevelHandle};
    }
    void recallToneHandles(){
        std::array<double,3> sum{};
        double total=0;
        for(const auto& group:correctionGroups)for(const auto index:group.notes){
            const auto note=editorNote(group.expected,*group.analysis,index);
            total+=static_cast<double>(note.end-note.begin);
            for(const auto& edit:group.expected.pitch->tone){
                if(edit.breath)continue;
                const auto duration=std::max<mrs::Sample>(0,std::min(edit.range.end,note.end)-std::max(edit.range.begin,note.begin));
                sum[0]+=duration*static_cast<double>(edit.formant);
                sum[1]+=duration*static_cast<double>(edit.level_db);
                sum[2]+=duration*static_cast<double>(edit.balance)*100.;
            }
        }
        const auto controls=toneControls();
        for(std::size_t i=0;i<3;++i){
            auto& handle=*controls[i];
            handle.cancelGesture();
            handle.setValue(total>0?sum[i]/total:0.);
            toneBaseline[i]=handle.value();
        }
    }
    void commitToneHandle(std::size_t index,double value){
        if(index==3){commitBreathLevel(value);return;}
        if(correctionGroups.empty()||correctionRevision!=owner.app.services().projects->state().revision||
           value==toneBaseline[index])return;
        stopAudition();
        mrs::pitch::PitchCorrection edit;
        if(index==0)edit.formant=value;
        if(index==1)edit.level_db=value;
        if(index==2)edit.balance=value/100.;
        commitGroups(projectionSession,editableIds(),correctionGroups,std::nullopt,edit);
        recallToneHandles();
    }
    double breathGain(BreathSpan span) const{
        if(!clip.pitch)return 0.;
        for(const auto& edit:clip.pitch->tone)if(edit.breath&&edit.range==span)return edit.level_db;
        return 0.;
    }
    void updateBreathControls(){
        const auto key=clip.pitch?std::optional<mrs::PitchAnalysisKey>{clip.pitch->analysis}:std::nullopt;
        if(key!=breathKey){breathRanges.clear();breathSelection.clear();breathKey.reset();breathFailed=false;}
        if(breathJob.valid()&&breathJobKey!=key)breathStop.request_stop();
        breaths.setEnabled(clip.pitch&&analysis&&!clip.pitch->bypass);
        const auto revision=owner.app.services().projects->state().revision;
        if(breathRevision!=revision){
            breathSelection.clear();breathRevision=revision;
        }
        breathLevelHandle.setEnabled(breaths.getToggleState()&&breaths.isEnabled()&&!breathSelection.empty());
        if(!breathLevelHandle.gesturing()&&!breathLevelHandle.hasKeyboardFocus(true)){
            double sum=0.;
            for(const auto& span:breathSelection)sum+=breathGain(span);
            breathLevelHandle.setValue(breathSelection.empty()?0.:sum/static_cast<double>(breathSelection.size()));
        }
    }
    void pollBreaths(){
        if(breathJob.valid()&&breathJob.wait_for(std::chrono::seconds(0))==std::future_status::ready){
            try{
                auto result=breathJob.get();
                if(clip.pitch&&breathJobKey==clip.pitch->analysis){
                    breathKey=breathJobKey;
                    breathRanges=std::move(result);breathFailed=false;
                }
            }catch(const std::exception&){
                if(clip.pitch&&breathJobKey==clip.pitch->analysis){
                    breathRanges.clear();breathKey=breathJobKey;breathFailed=true;
                }
            }
            breathJobKey.reset();canvas.repaint();
        }
        if(!breaths.getToggleState()||!clip.pitch||!analysis||breathJob.valid()||breathKey==clip.pitch->analysis)return;
        auto source=owner.app.source_lifetime(clip.source);
        std::filesystem::path sourcePath;
        if(!source){
            try{sourcePath=owner.app.pitch_source_file(clip.id);}
            catch(const std::exception&){breathKey=clip.pitch->analysis;breathFailed=true;canvas.repaint();return;}
        }
        breathJobKey=clip.pitch->analysis;
        breathStop=std::stop_source{};
        auto instance=*clip.pitch;
        auto captured=analysis;
        auto stop=breathStop.get_token();
        breathJob=std::async(std::launch::async,[source=std::move(source),sourcePath=std::move(sourcePath),captured=std::move(captured),instance=std::move(instance),stop]{
            if(stop.stop_requested())return std::vector<BreathSpan>{};
            if(source)return mrs::desktop::tone::independent_breaths(*source,*captured,instance,stop);
            const auto wav=mrs::audio::load_wav(sourcePath);
            return mrs::desktop::tone::independent_breaths(wav,*captured,instance,stop);
        });
    }
    void selectBreath(mrs::Sample sample,bool toggle){
        if(!clip.pitch||clip.pitch->bypass||breathKey!=clip.pitch->analysis||
           sample<visualSource(clip,clip.source_offset)||sample>=visualSource(clip,clip.source_offset+clip.length))return;
        grabKeyboardFocus();clearSelection();
        const auto revision=owner.app.services().projects->state().revision;
        if(breathRevision!=revision){breathSelection.clear();breathRevision=revision;}
        if(!toggle)breathSelection.clear();
        const auto hit=std::find_if(breathRanges.begin(),breathRanges.end(),[&](auto span){
            return span.begin<=sample&&sample<span.end;
        });
        if(hit!=breathRanges.end()){
            const auto at=std::find(breathSelection.begin(),breathSelection.end(),*hit);
            if(at!=breathSelection.end())breathSelection.erase(at);else breathSelection.push_back(*hit);
        }
        updateSelectedControls();
        if(!breathSelection.empty())selectedLabel.setText(juce::String(static_cast<int>(breathSelection.size()))+" breaths",juce::dontSendNotification);
        canvas.repaint();
    }
    void commitBreathLevel(double value){
        if(!clip.pitch||clip.pitch->bypass||breathSelection.empty()||
           breathRevision!=owner.app.services().projects->state().revision||breathKey!=clip.pitch->analysis)return;
        auto next=*clip.pitch;
        const auto keep=breathSelection;
        for(const auto span:keep){
            if(std::any_of(next.tone.begin(),next.tone.end(),[&](const auto& edit){
                return edit.range.begin<span.end&&edit.range.end>span.begin&&!(edit.breath&&edit.range==span);
            })){
                statusLabel.setText("Breath overlaps an existing note edit",juce::dontSendNotification);
                return;
            }
            std::erase_if(next.tone,[&](const auto& edit){return edit.breath&&edit.range==span;});
            if(value!=0.)next.tone.push_back({span,0.f,static_cast<float>(value),0.f,true});
        }
        std::sort(next.tone.begin(),next.tone.end(),[](const auto& a,const auto& b){return a.range.begin<b.range.begin;});
        if(next==*clip.pitch)return;
        stopAudition();
        owner.run([&]{owner.app.set_pitch_instance(clip.id,std::move(next));});
        reloadClip();projectionDirty=true;updateProjection(owner.app.stretch_status());
        breathRevision=owner.app.services().projects->state().revision;
        breathSelection=keep;
        updateSelectedControls();canvas.repaint();
    }
    void showRestoreMenu(){
        juce::PopupMenu menu;
        menu.addItem(1,"Pitch and contour",!correctionGroups.empty());
        menu.addItem(2,"Timing",!correctionGroups.empty());
        menu.addItem(3,"Formant",!correctionGroups.empty());
        menu.addItem(4,"Note level",!correctionGroups.empty());
        menu.addItem(5,"Sibilant balance",!correctionGroups.empty());
        menu.addItem(6,"All selected note edits",!correctionGroups.empty());
        menu.addItem(7,"Breath level",!breathSelection.empty());
        const auto revision=owner.app.services().projects->state().revision;
        const auto session=owner.app.pitch_session();
        const auto notes=selection;
        const auto selectedBreaths=breathSelection;
        juce::Component::SafePointer<PitchClipPanel> safe(this);
        menu.showMenuAsync(studioPopupOptions(&restoreSelected),[safe,revision,session,notes,selectedBreaths](int choice){
            if(!safe||!choice||safe->owner.app.pitch_session()!=session||
               safe->selection!=notes||safe->breathSelection!=selectedBreaths||
               safe->owner.app.services().projects->state().revision!=revision)return;
            if(choice==7){safe->commitBreathLevel(0);return;}
            if(choice==1){safe->commitShift(std::nullopt);return;}
            mrs::pitch::PitchCorrection edit;
            if(choice==2)edit.restore_timing=true;
            if(choice==3)edit.formant=0.;
            if(choice==4)edit.level_db=0.;
            if(choice==5)edit.balance=0.;
            if(choice==6)edit.restore_all=true;
            safe->commitGroups(session,safe->editableIds(),safe->correctionGroups,std::nullopt,edit);
        });
    }
    std::array<kit::MRKnob*,5> handleControls(){
        return {&fineHandle,&driftHandle,&vibratoHandle,&leftSlopeHandle,&rightSlopeHandle};
    }
    void recallNoteHandles(){
        std::array<double,5> sum{};
        std::size_t count{};
        for(const auto& group:correctionGroups)for(const auto index:group.notes){
            const auto edit=editForClip(group.expected,editorNote(group.expected,*group.analysis,index));
            ++count;
            if(edit){
                sum[0]+=edit->pitch_shift()*100.0;
                sum[1]+=edit->drift_correction*100.0;
                sum[2]+=edit->contour.modulation*100.0;
                const mrs::pitch::NoteAddress address{group.expected.id,index};
                if(correctionEdges.left==address)sum[3]=edit->contour.left_slope;
                if(correctionEdges.right==address)sum[4]=edit->contour.right_slope;
            }else sum[2]+=100.0;
        }
        const auto controls=handleControls();
        for(std::size_t i=0;i<controls.size();++i){
            auto& handle=*controls[i];
            handle.cancelGesture();
            const auto value=count?(i<3?sum[i]/static_cast<double>(count):sum[i]):handle.spec().initial;
            handle.setValue(std::clamp(value,handle.spec().minimum,handle.spec().maximum));
            handleBaseline[i]=handle.value();
        }
    }
    void commitNoteHandle(std::size_t index,double value){
        if(correctionGroups.empty()||correctionRevision!=owner.app.services().projects->state().revision||
           value==handleBaseline[index])return;
        stopAudition();
        if(index==0){
            commitShift((value-handleBaseline[0])/100.0);
        }else{
            mrs::pitch::PitchCorrection edit;
            if(index==1)edit.drift=value/100.0;
            if(index==2)edit.modulation=value/100.0;
            if(index==3)edit.left_slope=value;
            if(index==4)edit.right_slope=value;
            commitGroups(projectionSession,editableIds(),correctionGroups,std::nullopt,edit);
        }
        recallNoteHandles();
    }
    std::optional<double> storedCenterStrength(const mrs::PitchNoteEdit& edit,std::optional<int> target) const{
        if(edit.center_strength)return edit.center_strength;
        if(std::abs(edit.center_offset)<1e-9)return {};
        const auto manual=edit.original_pitch+edit.semitones;
        const auto deviation=manual-std::round(manual);
        const auto residual=deviation+edit.center_offset;
        if(std::abs(residual)<std::abs(deviation)&&residual*deviation>=-1e-9)
            return std::clamp(1.0-2.0*std::abs(residual),0.0,1.0);
        if(target&&std::abs(*target-manual)>1e-9){
            const auto estimated=edit.center_offset/(*target-manual);
            if(estimated>0&&estimated<=1.0+1e-9)return std::min(estimated,1.0);
        }
        return 1.0;
    }
    void recallCorrection(){
        double centerTotal{},driftTotal{};
        int centerCount{},driftCount{};
        for(const auto& group:correctionGroups)for(const auto index:group.notes){
            const auto edit=editForClip(group.expected,editorNote(group.expected,*group.analysis,index));
            if(!edit)continue;
            const auto target=group.center_targets.find(index);
            if(const auto strength=storedCenterStrength(*edit,target==group.center_targets.end()?std::optional<int>{}:target->second)){
                centerTotal+=*strength;++centerCount;
            }
            if(edit->drift_correction>0){driftTotal+=edit->drift_correction;++driftCount;}
        }
        recalledCenter=centerCount?static_cast<int>(std::lround(100.0*centerTotal/centerCount)):0;
        recalledDrift=driftCount?static_cast<int>(std::lround(100.0*driftTotal/driftCount)):0;
    }
    bool correctionDirty() const{return drawingNote||centerStrength.value()!=recalledCenter||driftStrength.value()!=recalledDrift;}
    void clearDrawing(){
        drawingNote.reset();drawingCurve.clear();lastBrushSample.reset();brushDown=false;
        beforeStroke.reset();drawingUndo.clear();drawingRedo.clear();
    }
    void resetCorrection(){
        const juce::ScopedValueSetter<bool> guard(resettingCorrection,true);
        centerStrength.cancelGesture();driftStrength.cancelGesture();
        centerStrength.setValue(recalledCenter);driftStrength.setValue(recalledDrift);
        correctCenter.setToggleState(true,juce::dontSendNotification);
        correctDrift.setToggleState(true,juce::dontSendNotification);
    }
    void cancelCorrection(){stopAudition();clearDrawing();resetCorrection();redrawCorrection();}
    const mrs::pitch::NoteSelection& correctionFocus() const{
        const auto active=std::find_if(correctionGroups.begin(),correctionGroups.end(),
            [&](const auto& group){return group.expected.id==id;});
        if(active!=correctionGroups.end())return *active;
        const auto track=std::find_if(correctionGroups.begin(),correctionGroups.end(),
            [&](const auto& group){return group.expected.track==clip.track;});
        return track==correctionGroups.end()?correctionGroups.front():*track;
    }
    void redrawCorrection(){
        updateSelectedControls();canvas.repaint();overview.repaint();
    }
    mrs::pitch::PitchCorrection correctionStrength() const{
        mrs::pitch::PitchCorrection result;
        result.mode=targetMode;
        if(drawPitch.getToggleState())return result;
        if(correctCenter.getToggleState()&&centerStrength.value()!=recalledCenter)result.center=centerStrength.value()/100.0;
        if(correctDrift.getToggleState()&&driftStrength.value()!=recalledDrift)result.drift=driftStrength.value()/100.0;
        return result;
    }
    void updateCorrectionControls(){
        const auto active=!correctionGroups.empty()&&!dragging&&!marquee&&!separationTool.getToggleState();
        const auto drawing=drawPitch.getToggleState();
        correctCenter.setEnabled(active&&!drawing);correctDrift.setEnabled(active&&!drawing);
        centerStrength.setEnabled(correctCenter.isEnabled()&&correctCenter.getToggleState());
        driftStrength.setEnabled(correctDrift.isEnabled()&&correctDrift.getToggleState());
        correctionPreview.setEnabled(active&&(drawing?drawingNote.has_value():correctCenter.getToggleState()||correctDrift.getToggleState()));
        correctionApply.setEnabled(correctionPreview.isEnabled());
        correctionCancel.setEnabled(active&&(!drawing||drawingNote.has_value()));
    }
    bool commitCorrectionStrengths(){
        return (!correctCenter.getToggleState()||centerStrength.field.commitText())&&
               (!correctDrift.getToggleState()||driftStrength.field.commitText());
    }
    void previewCorrection(){
        if(correctionGroups.empty()||correctionRevision!=owner.app.services().projects->state().revision)return;
        if(!drawPitch.getToggleState()&&!commitCorrectionStrengths())return;
        const auto strength=correctionStrength();
        stopAudition();
        auto group=correctionFocus();
        if(drawingNote)group.drawn_curves.emplace(drawingNote->index,drawingCurve);
        try{
            audition=owner.app.audition_pitch_correction(projectionSession,group,strength);
            auditionRevision=correctionRevision;
            if(!audition)statusLabel.setText("Preview unavailable | Stop playback and check audio",
                juce::dontSendNotification);
        }catch(const std::exception& e){
            statusLabel.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);
        }
    }
    void applyCorrection(){
        if(correctionGroups.empty())return;
        if(correctionRevision!=owner.app.services().projects->state().revision){cancelCorrection();return;}
        if(!drawPitch.getToggleState()&&!commitCorrectionStrengths())return;
        const auto strength=correctionStrength();
        if(!strength.center&&!strength.drift&&!drawingNote)return;
        auto groups=correctionGroups;
        stopAudition();
        if(drawingNote){
            groups.front().drawn_curves.emplace(drawingNote->index,drawingCurve);
            if(commitGroups(projectionSession,editableIds(),std::move(groups),std::nullopt,strength)){
                clearDrawing();redrawCorrection();
            }
            return;
        }
        resetCorrection();
        commitGroups(projectionSession,editableIds(),std::move(groups),std::nullopt,strength);
    }
    void hideSpeaker(){hovered.reset();listen.setVisible(false);}
    void stopAudition(){
        pauseTimer.stopTimer();
        if(audition)owner.app.engine()->stop_editor_preview(audition);
        audition=0;playingNote.reset();listen.setToggleState(false,juce::dontSendNotification);
    }
    void hoverNote(juce::Point<float> point){
        const auto view=viewport.getViewArea();
        if(dragging||marquee||point.x<view.getX()+railWidth||point.y<view.getY()+rulerHeight){
            hideSpeaker();return;
        }
        std::optional<NoteKey> hit;
        juce::Rectangle<float> box;
        visitNoteBounds([&](const NoteKey& key,const auto& bounds){
            if(bounds.contains(point)&&(!hit||std::abs(bounds.getCentreY()-point.y)<std::abs(box.getCentreY()-point.y))){
                hit=key;box=bounds;
            }
        });
        if(!hit){hideSpeaker();return;}
        hovered=hit;
        const auto x=std::clamp(juce::roundToInt(box.getX()),view.getX()+railWidth,
                                std::max(view.getX()+railWidth,view.getRight()-20));
        const auto y=juce::roundToInt(box.getY());
        listen.setBounds(x,y-20>=view.getY()+rulerHeight?y-20:juce::roundToInt(box.getBottom()),20,20);
        listen.setToggleState(playingNote==hit,juce::dontSendNotification);
        listen.setVisible(true);
    }
    static std::pair<mrs::Sample,mrs::Sample> noteWindow(const mrs::Clip& c,const mrs::pitch::Analysis& a,
                                                         std::size_t index,bool context){
        const auto left=context&&index?index-1:index;
        const auto right=context&&index+1<noteCount(c,a)?index+1:index;
        return {std::max(noteSource(c,c.source_offset),editorNote(c,a,left).begin),
                std::min(noteSource(c,c.source_offset+c.length),editorNote(c,a,right).end)};
    }
    void previewNote(NoteKey key,std::optional<double> shift={},bool afterDrag=false){
        const bool repeat=!shift&&playingNote==key&&owner.app.engine()->editor_preview_active(audition);
        stopAudition();
        if(repeat)return;
        if(projectionRevision!=owner.app.services().projects->state().revision)return;
        visitEditable([&](const auto& c,const auto& a){
            const auto resolved=resolveNote(key,c,a);
            if(!resolved)return;
            key.index=*resolved;
            const auto [first,end]=noteWindow(c,*a,key.index,!shift);
            std::optional<std::pair<std::size_t,double>> change;
            if(shift)change=std::pair{key.index,*shift};
            // Do not refresh the whole Desktop from inside visitEditable.
            try{audition=owner.app.audition_pitch(projectionSession,c,first,end,change,afterDrag);}
            catch(const std::exception& e){statusLabel.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);return;}
            if(audition){
                auditionRevision=projectionRevision;
                if(!shift){playingNote=key;listen.setToggleState(true,juce::dontSendNotification);}
            }else if(!shift)statusLabel.setText("Audition unavailable | Stop playback and check audio / pitch readiness",juce::dontSendNotification);
        });
    }
    void releaseDrag(){
        if(audition)owner.app.engine()->release_editor_preview(audition);
        audition=0;
    }
    void previewDrag(bool afterDrag){
        if(!liveAudition||!dragging||!dragNote||gestureSession!=projectionSession||
           lastDragPreview==dragDelta)return;
        previewNote(*dragNote,dragDelta,afterDrag);
        lastDragPreview=dragDelta;
    }
    void scrub(mrs::Sample position){
        if(!scrubbing||owner.app.engine()->state().playback==mrs::PlaybackState::playing)return;
        const auto now=juce::Time::getMillisecondCounterHiRes();
        if(now-lastScrubMs<40.&&audition)return;
        lastScrubMs=now;stopAudition();
        const auto length=static_cast<mrs::Sample>(owner.project()->sample_rate)*80/1000;
        visitEditable([&](const auto& c,const auto&){
            if(audition||c.track!=clip.track||position<c.start||position>=c.start+c.length)return;
            const auto first=c.source_offset+(position-c.start);
            audition=owner.app.audition_pitch(projectionSession,c,first,std::min(first+length,c.source_offset+c.length));
            auditionRevision=projectionRevision;
        });
    }
    void seekRuler(float x,bool draggingRuler=false){
        const auto project=owner.project();
        const auto view=viewport.getViewArea();
        if(!project||clip.length<=0||view.getWidth()<=railWidth)return;
        const mrs::Timeline timeline(project->time,project->sample_rate);
        const auto first=timeline.to_ticks(rangeStart());
        const auto last=timeline.to_ticks(rangeEnd());
        const auto visibleX=std::clamp(x,static_cast<float>(view.getX()+railWidth),
            static_cast<float>(view.getRight()-1));
        const auto raw=first+static_cast<mrs::Tick>(std::llround(
            static_cast<double>(visibleX-railWidth)/beatWidth*static_cast<double>(mrs::ppq)));
        const auto tick=std::clamp(raw,first,std::max(first,last-1));
        owner.run([&]{
            const auto position=timeline.to_samples(tick);
            owner.app.seek(position);
            if(draggingRuler)scrub(position);
        });
        canvas.refreshPlayhead();
    }
    // Shared project-space note bounds for hit testing and marquee selection.
    template<class F> void visitNoteBounds(F&& visit) const {
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        const auto first=time.to_ticks(rangeStart()),last=time.to_ticks(rangeEnd());
        const auto xAt=[&](mrs::Tick tick){return static_cast<float>(railWidth)+
            static_cast<float>(tick-first)/static_cast<float>(mrs::ppq)*beatWidth;};
        visitEditable([&](const auto& c,const auto& a){
            const auto count=noteCount(c,*a);
            for(auto index=firstEditorNote(c,*a,noteSource(c,c.source_offset));index<count;++index){
                const auto note=editorNote(c,*a,index);
                const auto begin=noteOutput(c,note.begin),end=noteOutput(c,note.end);
                if(begin>=c.source_offset+c.length)break;
                const auto aTick=std::max(first,time.to_ticks(c.start+std::max(begin,c.source_offset)-c.source_offset));
                const auto bTick=std::min(last,time.to_ticks(c.start+std::min(end,c.source_offset+c.length)-c.source_offset));
                if(bTick<=aTick)continue;
                const auto pitch=note.midi_pitch+shiftForClip(c,note);
                const auto y=static_cast<float>(rulerHeight)+(static_cast<float>(pitchMax)-static_cast<float>(pitch)+.5f)*rowHeight;
                const auto left=xAt(aTick),right=xAt(bTick);
                visit(noteKey(c,a,index),
                    juce::Rectangle<float>{left,y-rowHeight*.8f,std::max(1.f,right-left),rowHeight*1.6f});
            }
        });
    }
    juce::Rectangle<float> selectionBox() const {
        return juce::Rectangle<float>::leftTopRightBottom(std::min(marqueeStart.x,marqueeEnd.x),
            std::min(marqueeStart.y,marqueeEnd.y),std::max(marqueeStart.x,marqueeEnd.x),
            std::max(marqueeStart.y,marqueeEnd.y));
    }
    void toggleSelection(const NoteKey& key){
        if(isSelected(key.clip,key.index))std::erase(selection,key);
        else selection.push_back(key);
    }
    std::optional<NoteKey> noteAt(juce::Point<float> point) const{
        std::optional<NoteKey> hit;
        float distance=std::numeric_limits<float>::max();
        visitNoteBounds([&](const NoteKey& key,const auto& bounds){
            if(!bounds.contains(point))return;
            const auto d=std::abs(bounds.getCentreY()-point.y);
            // Active clip is visited first, and wins equal-distance overlap.
            if(d<distance){distance=d;hit=key;}
        });
        return hit;
    }
    std::optional<SeparationHit> separationHit(juce::Point<float> point) const{
        const auto view=viewport.getViewArea();
        if(point.x<view.getX()+railWidth||point.y<view.getY()+rulerHeight||
           projectionRevision!=owner.app.services().projects->state().revision)return {};
        std::optional<SeparationHit> hit;
        float distance=std::numeric_limits<float>::max();
        visitNoteBounds([&](const NoteKey& key,const auto& bounds){
            if(!bounds.expanded(4.f,0.f).contains(point))return;
            visitEditable([&](const auto& c,const auto& a){
                if(c.id!=key.clip||key.index>=noteCount(c,*a))return;
                const auto note=editorNote(c,*a,key.index);
                const auto near=std::min(4.f,bounds.getWidth()*.2f);
                const auto left=std::abs(point.x-bounds.getX()),right=std::abs(point.x-bounds.getRight());
                const auto visible=[&](std::size_t index){
                    if(index>=noteCount(c,*a))return false;
                    const auto n=editorNote(c,*a,index);
                    return noteOutput(c,n.end)>c.source_offset&&noteOutput(c,n.begin)<c.source_offset+c.length;
                };
                const auto score=std::abs(bounds.getCentreY()-point.y);
                if(score>=distance)return;
                if(left<=near||right<=near){
                    if(left<=right&&left<=near&&key.index>0&&noteOutput(c,note.begin)>=c.source_offset&&visible(key.index-1))
                        hit=SeparationHit{noteKey(c,a,key.index-1),std::nullopt,bounds,bounds.getX()};
                    else if(right<left&&right<=near&&noteOutput(c,note.end)<=c.source_offset+c.length&&visible(key.index+1))
                        hit=SeparationHit{key,std::nullopt,bounds,bounds.getRight()};
                    else return;
                }else{
                    if(!bounds.contains(point))return;
                    const auto sample=static_cast<mrs::Sample>(std::llround(canvas.sourceForX(c,point.x)));
                    if(sample<=std::max(note.begin,noteSource(c,c.source_offset))||
                       sample>=std::min(note.end,noteSource(c,c.source_offset+c.length)))return;
                    hit=SeparationHit{key,sample,bounds,canvas.xForSource(c,static_cast<double>(sample))};
                }
                distance=score;
            });
        });
        return hit;
    }
    void updateSeparationCursor(juce::Point<float> point){
        separationHover=separationHit(point);
        canvas.setMouseCursor(separationHover?separationHover->cut?juce::MouseCursor::CrosshairCursor:
            juce::MouseCursor::LeftRightResizeCursor:juce::MouseCursor::NormalCursor);
        canvas.repaint();
    }
    void separateAt(juce::Point<float> point,bool merge){
        const auto hit=separationHit(point);
        if(!hit||merge==hit->cut.has_value())return;
        std::optional<mrs::Clip> expected;
        std::shared_ptr<const mrs::pitch::Analysis> captured;
        visitEditable([&](const auto& c,const auto& a){
            if(c.id==hit->key.clip){expected=c;captured=a;}
        });
        if(!expected||!captured)return;
        const auto session=projectionSession;
        const auto allowed=editableIds();
        cancelGesture();cancelCorrection();stopAudition();hideSpeaker();
        bool committed=false;
        owner.run([&]{
            owner.app.resegment_pitch_note(session,allowed,*expected,captured,hit->key.index,hit->cut);
            committed=true;
        });
        reloadClip();projectionDirty=true;updateProjection(owner.app.stretch_status());
        if(committed){
            separationClickSplit=hit->cut.has_value();
            // The new right part is selected so the next pitch drag can
            // immediately edit it independently, not move both halves.
            selection.clear();
            visitEditable([&](const auto& c,const auto& a){
                if(c.id!=hit->key.clip||a!=captured)return;
                const auto begin=hit->cut.value_or(hit->key.begin);
                const auto index=firstEditorNote(c,*a,begin);
                if(index<noteCount(c,*a)&&editorNote(c,*a,index).begin==begin)
                    selection.push_back(noteKey(c,a,index));
            });
            selectionRevision=owner.app.services().projects->state().revision;
        }
        separationHover.reset();
        updateSelectedControls();canvas.repaint();overview.repaint();
    }
    void setSeparationMode(bool enabled){
        separationTool.setToggleState(enabled,juce::dontSendNotification);
        separationHover.reset();separationClickSplit=false;
        if(enabled){
            drawPitch.setToggleState(false,juce::dontSendNotification);
            timingTool.setToggleState(false,juce::dontSendNotification);
            timingDrag.reset();
        }
        hideSpeaker();cancelGesture();cancelCorrection();
        canvas.setMouseCursor(enabled?juce::MouseCursor::CrosshairCursor:juce::MouseCursor::NormalCursor);
        updateSelectedControls();canvas.repaint();
    }
    void setTimingMode(bool enabled) {
        timingTool.setToggleState(enabled,juce::dontSendNotification);
        timingDrag.reset();
        if (enabled) {
            drawPitch.setToggleState(false,juce::dontSendNotification);
            separationTool.setToggleState(false,juce::dontSendNotification);
            separationHover.reset();
        }
        cancelGesture();
        cancelCorrection();
        hideSpeaker();
        canvas.setMouseCursor(enabled?juce::MouseCursor::LeftRightResizeCursor:juce::MouseCursor::NormalCursor);
        updateSelectedControls();
        canvas.repaint();
    }
    void beginTiming(juce::Point<float> point,juce::ModifierKeys modifiers) {
        const auto revision=owner.app.services().projects->state().revision;
        if (projectionRevision!=revision) return;
        std::optional<NoteKey> hit;
        juce::Rectangle<float> hitBounds;
        visitNoteBounds([&](const NoteKey& key,const auto& bounds){
            if (bounds.expanded(4.f,0.f).contains(point)&&
                (!hit||std::abs(bounds.getCentreY()-point.y)<std::abs(hitBounds.getCentreY()-point.y))) {
                hit=key;
                hitBounds=bounds;
            }
        });
        const auto view=viewport.getViewArea();
        if(point.x<view.getX()+railWidth||point.y<view.getY()+rulerHeight)return;
        if (selectionRevision!=revision) selection.clear();
        selectionRevision=revision;
        if (!hit) {
            beginNoteMarquee(point,modifiers.isCtrlDown()||modifiers.isCommandDown());
            updateSelectedControls();canvas.repaint();return;
        }
        if (modifiers.isCtrlDown()||modifiers.isCommandDown()) {
            toggleSelection(*hit);updateSelectedControls();canvas.repaint();return;
        }
        using Edge=mrs::pitch::TimingEdge;
        const auto fromLeft=std::abs(point.x-hitBounds.getX());
        const auto fromRight=std::abs(point.x-hitBounds.getRight());
        const auto near=std::min(7.f,hitBounds.getWidth()*.33f);
        if (!modifiers.isAltDown()&&std::min(fromLeft,fromRight)>near) {
            selection={*hit};updateSelectedControls();canvas.repaint();return;
        }
        const auto edge=modifiers.isAltDown()?Edge::attack:fromLeft<=fromRight?Edge::begin:Edge::end;
        if (!isSelected(hit->clip,hit->index)) selection={*hit};
        const auto clicked=*hit;
        visitEditable([&](const auto& c,const auto& a){
            if (c.id!=clicked.clip||c.pitch->bypass) return;
            const auto note=editorNote(c,*a,clicked.index);
            std::optional<mrs::Sample> source=edge==Edge::begin?note.begin:note.end;
            if (edge==Edge::attack) source=mrs::pitch::timing_vowel_attack(*a,{note.begin,note.end,note.midi_pitch});
            if (!source) return;
            const auto anchor=mrs::pitch::timing_output_sample(c.pitch->timing,*source);
            if(anchor<c.source_offset||anchor>c.source_offset+c.length) return;
            TimingDrag drag{c,a,{},anchor,canvas.outputForX(c,point.x),0};
            for (const auto& key : selection)
                if (key.clip==c.id) drag.edges.push_back({key.index,edge});
            timingDrag=std::move(drag);
        });
        if (timingDrag&&edge==Edge::attack) {
            auto& drag=*timingDrag;
            const auto projectSample=drag.clip.start+drag.anchor-drag.clip.source_offset;
            drag.delta=owner.arrangement->snapSample(projectSample)-projectSample;
            endTiming();
        }
        updateSelectedControls();canvas.repaint();
    }
    void updateTiming(float x,bool bypassSnap) {
        if (!timingDrag) return;
        auto& drag=*timingDrag;
        auto target=drag.anchor+canvas.outputForX(drag.clip,x)-drag.pointer;
        if (owner.view.pitchTimingSnap&&!bypassSnap)
            target=owner.arrangement->snapSample(drag.clip.start+target-drag.clip.source_offset)
                -drag.clip.start+drag.clip.source_offset;
        const auto requested=target-drag.anchor;
        if(drag.requested==requested)return;
        try {
            auto plan=mrs::pitch::preview_note_timing(drag.clip,*drag.analysis,drag.edges,requested);
            drag.preview=std::move(plan.anchors);
            drag.delta=plan.delta;
            drag.requested=requested;
        } catch(const std::invalid_argument&) {
            // Keep the last legal preview when an existing anchor would collapse.
            return;
        }
        canvas.repaint();overview.repaint();
    }
    void endTiming() {
        if (!timingDrag) return;
        auto drag=std::move(*timingDrag);
        timingDrag.reset();
        if (drag.delta!=0) {
            owner.run([&]{
                owner.app.move_pitch_timing(projectionSession,editableIds(),drag.clip,drag.analysis,std::move(drag.edges),drag.delta);
            });
            reloadClip();projectionDirty=true;updateProjection(owner.app.stretch_status());
        }
        canvas.repaint();overview.repaint();
    }
    void beginDrawing(juce::Point<float> point){
        const auto view=viewport.getViewArea();
        if(point.x<view.getX()+railWidth||point.y<view.getY()+rulerHeight||
           projectionRevision!=owner.app.services().projects->state().revision)return;
        if(!drawingNote){
            if(const auto hit=noteAt(point)){
                selection={*hit};selectionRevision=projectionRevision;updateSelectedControls();
            }
            if(correctionGroups.size()!=1||correctionGroups.front().notes.size()!=1)return;
        }
        beforeStroke=DrawingDraft{drawingNote,drawingCurve};
        brushDown=true;
        lastBrushSample.reset();
        drawPoint(point);
    }
    void endDrawing(){
        brushDown=false;lastBrushSample.reset();
        if(beforeStroke&&*beforeStroke!=DrawingDraft{drawingNote,drawingCurve}){
            if(drawingUndo.size()==128)drawingUndo.erase(drawingUndo.begin());
            drawingUndo.push_back(std::move(*beforeStroke));drawingRedo.clear();
        }
        beforeStroke.reset();
    }
    bool traverseDrawingHistory(bool redo){
        if(!drawPitch.getToggleState()||(!brushDown&&!drawingNote&&drawingUndo.empty()&&drawingRedo.empty()))
            return false;
        endDrawing();
        auto& from=redo?drawingRedo:drawingUndo;
        auto& to=redo?drawingUndo:drawingRedo;
        if(!from.empty()){
            stopAudition();
            to.push_back({drawingNote,std::move(drawingCurve)});
            drawingNote=from.back().note;drawingCurve=std::move(from.back().curve);
            from.pop_back();
            updateCorrectionControls();canvas.repaint();
        }
        return true;
    }
    std::optional<double> drawingReference(const mrs::pitch::NoteSelection& group,
                                                  const mrs::pitch::AnalysisNote& note,mrs::Sample at){
        const auto& frames=group.analysis->frames;
        auto frame=std::lower_bound(frames.begin(),frames.end(),at,
            [](const auto& value,mrs::Sample time){return value.source_sample<time;});
        if(frame!=frames.begin()&&(frame==frames.end()||at-(frame-1)->source_sample<frame->source_sample-at))--frame;
        if(frame==frames.end()||frame->source_sample<note.begin||frame->source_sample>=note.end||
           frame->hz<=0.f||frame->confidence<.5f)return {};
        const auto original=69.0+12.0*std::log2(static_cast<double>(frame->hz)/440.0);
        auto baseline=original;
        const auto parts=presentationAt(group.expected,note,at);
        baseline+=parts.manual+parts.center+(parts.modulation-1.0)*(original-parts.modAnchor);
        return baseline+shapeAt(displayedShape(group.expected,*group.analysis),at);
    }
    void drawPoint(juce::Point<float> point){
        if(correctionGroups.size()!=1||correctionGroups.front().notes.size()!=1||
           correctionRevision!=owner.app.services().projects->state().revision)return;
        const auto& group=correctionGroups.front();
        const auto index=group.notes.front();
        const auto note=editorNote(group.expected,*group.analysis,index);
        const auto sample=static_cast<mrs::Sample>(std::llround(canvas.sourceForX(group.expected,point.x)));
        const auto first=std::max(note.begin+1,noteSource(group.expected,group.expected.source_offset));
        const auto end=std::min(note.end,noteSource(group.expected,group.expected.source_offset+group.expected.length));
        if(sample<first||sample>=end){lastBrushSample.reset();return;}
        const auto spacing=std::max<mrs::Sample>(group.analysis->key.sample_rate/200,
            (note.end-note.begin)/static_cast<mrs::Sample>(mrs::max_pitch_curve_points)+1);
        const auto at=std::clamp(note.begin+(sample-note.begin+spacing/2)/spacing*spacing,first,end-1);
        const auto baseline=drawingReference(group,note,at);
        if(!baseline){lastBrushSample.reset();return;}
        if(!drawingNote){
            drawingNote=noteKey(group.expected,group.analysis,index);
            drawingCurve=drawingSeed(group.expected,note);
        }
        const auto target=static_cast<double>(pitchMax)+.5-(point.y-rulerHeight)/rowHeight;
        const auto offset=std::clamp(target-*baseline,-12.0,12.0);
        const auto locate=[&](mrs::Sample time){return std::lower_bound(drawingCurve.begin(),drawingCurve.end(),time,
            [](const auto& value,mrs::Sample pos){return value.sample<pos;});};
        if(lastBrushSample&&*lastBrushSample!=at){
            const auto [low,high]=std::minmax(*lastBrushSample,at);
            drawingCurve.erase(locate(low+1),locate(high));
        }
        const auto position=locate(at);
        if(position!=drawingCurve.end()&&position->sample==at)position->semitones=offset;
        else if(drawingCurve.size()<mrs::max_pitch_curve_points)drawingCurve.insert(position,{at,offset});
        lastBrushSample=at;
        updateCorrectionControls();canvas.repaint();
    }
    void snapNotesAt(juce::Point<float> point){
        const auto view=viewport.getViewArea();
        if(point.x<view.getX()+railWidth||point.y<view.getY()+rulerHeight)return;
        cancelGesture();stopAudition();
        const auto revision=owner.app.services().projects->state().revision;
        if(projectionRevision!=revision){reloadClip();updateProjection(owner.app.stretch_status());}
        const auto hit=noteAt(point);
        if(!hit)return;
        if(selectionRevision!=revision||!isSelected(hit->clip,hit->index))selection={*hit};
        selectionRevision=revision;
        auto groups=selectedGroups();
        std::erase_if(groups,[](const auto& group){return group.expected.pitch->bypass;});
        resolveCorrectionTargets(groups,true);
        for(auto& group:groups)
            std::erase_if(group.notes,[&](std::size_t index){return !group.center_targets.contains(index);});
        std::erase_if(groups,[](const auto& group){return group.notes.empty();});
        if(groups.empty()){updateSelectedControls();canvas.repaint();return;}
        commitGroups(projectionSession,editableIds(),std::move(groups),std::nullopt,
            mrs::pitch::PitchCorrection{1.0,std::nullopt,targetMode});
    }
    void beginNoteMarquee(juce::Point<float> point,bool toggle) {
        marquee=true;
        marqueeToggle=toggle;
        marqueeBase=selection;
        marqueeStart=marqueeEnd=point;
        if(!toggle)selection.clear();
    }

    void beginGesture(juce::Point<float> point,bool toggle=false){
        breathSelection.clear();
        updateBreathControls();
        cancelGesture();
        const auto revision=owner.app.services().projects->state().revision;
        if(selectionRevision!=revision){selection.clear();selectionRevision=revision;}
        if(projectionRevision!=revision){reloadClip();updateProjection(owner.app.stretch_status());}
        const auto view=viewport.getViewArea();
        if(point.x<static_cast<float>(view.getX()+railWidth)||point.y<static_cast<float>(view.getY()+rulerHeight)){
            selection.clear();updateSelectedControls();canvas.repaint();return;
        }
        const auto hit=noteAt(point);
        if(hit){
            if(toggle){
                toggleSelection(*hit);updateSelectedControls();canvas.repaint();return;
            }
            if(!isSelected(hit->clip,hit->index))selection={*hit};
            gestureGroups=selectedGroups();gestureAllowed=editableIds();
            gestureSession=owner.app.pitch_session();
            dragNote=hit;dragging=!gestureGroups.empty();dragStartY=point.y;
            lastDragPoint=point;
            previewDrag(false);
        }else{
            beginNoteMarquee(point,toggle);
        }
        updateSelectedControls();canvas.repaint();
    }
    void dragGesture(juce::Point<float> point,bool fine){
        if(marquee){
            const auto view=viewport.getViewArea();
            marqueeEnd={std::max(point.x,static_cast<float>(view.getX()+railWidth)),
                std::max(point.y,static_cast<float>(view.getY()+rulerHeight))};
            selection=marqueeToggle?marqueeBase:std::vector<NoteKey>{};
            const auto box=selectionBox();
            if(box.getWidth()>1.f&&box.getHeight()>1.f)
                visitNoteBounds([&](const auto& key,const auto& bounds){
                    if(!box.intersects(bounds))return;
                    if(marqueeToggle)toggleSelection(key);
                    else if(!isSelected(key.clip,key.index))selection.push_back(key);
                });
        }else if(dragging){
            const double raw=static_cast<double>(dragStartY-point.y)/static_cast<double>(rowHeight);
            double low=-48.0,high=48.0;
            for(const auto& group:gestureGroups)for(const auto index:group.notes){
                const auto note=editorNote(group.expected,*group.analysis,index);
                const auto shift=shiftForClip(group.expected,note);
                low=std::max(low,std::max(-48.0-shift,-note.midi_pitch-shift));
                high=std::min(high,std::min(48.0-shift,127.0-note.midi_pitch-shift));
            }
            double delta=fine?raw*.1:raw;
            if(!fine&&owner.view.pitchSnapToSemitone&&dragNote){
                const auto group=std::find_if(gestureGroups.begin(),gestureGroups.end(),
                    [&](const auto& target){return target.expected.id==dragNote->clip;});
                if(group!=gestureGroups.end()){
                    const auto note=editorNote(group->expected,*group->analysis,dragNote->index);
                    const auto center=note.midi_pitch+shiftForClip(group->expected,note);
                    if(const auto target=targetPitch(group->expected,note,center+raw)){
                        const auto snapped=*target-center;
                        if(snapped>=low&&snapped<=high)delta=snapped;
                    }
                }
            }
            const auto previous=dragDelta;
            dragDelta=low<=high?std::clamp(delta,low,high):0.0;
            if(liveAudition&&(previous!=dragDelta||point!=lastDragPoint)){
                lastDragPoint=point;
                if(previous!=dragDelta){
                    releaseDrag();
                    // Returning to the original pitch also skips the attack.
                    lastDragPreview.reset();
                }
                // Continue waiting through movements within a snapped semitone.
                if(!lastDragPreview)pauseTimer.startTimer(100);
            }
        }else return;
        canvas.repaint();updateSelectedControls();
    }
    void endGesture(){
        if(marquee){marquee=false;marqueeBase.clear();updateSelectedControls();canvas.repaint();return;}
        if(!dragging)return;
        pauseTimer.stopTimer();releaseDrag();
        dragNote.reset();lastDragPreview.reset();
        dragging=false;
        const auto delta=dragDelta;dragDelta=0;
        auto groups=std::move(gestureGroups);auto allowed=std::move(gestureAllowed);
        auto session=std::move(gestureSession);
        if(std::abs(delta)>1.0e-6)commitGroups(session,allowed,std::move(groups),delta);
        else{updateSelectedControls();canvas.repaint();}
    }
    float blobHalfHeight() const {return std::max(1.f,rowHeight*1.5f*blobHeight/100.f);}
    void setBlobHeight(double value){
        if(!std::isfinite(value))return;
        blobHeight=static_cast<float>(juce::jlimit(25.0,200.0,value));
        blobHeightField.setValue(blobHeight);canvas.repaint();rememberView();owner.saveSettings();
    }
    void rememberZoomPointer(float canvasX){
        const auto view=viewport.getViewArea();
        const auto bodyWidth=view.getWidth()-railWidth;
        if(bodyWidth<=0)return;
        const auto x=canvasX-view.getX()-railWidth;
        if(x>=0.f&&x<=bodyWidth)zoomAnchorFraction=std::clamp(x/bodyWidth,0.f,1.f);
    }
    void suspendStationaryFollow(){
        manualNavigationTick=static_cast<mrs::Tick>(std::llround(owner.visualTick()));
    }
    void zoomHorizontal(float factor){
        const auto view=viewport.getViewArea();
        const auto bodyWidth=view.getWidth()-railWidth;
        if(bodyWidth<=0||!std::isfinite(factor)||factor<=0.f)return;
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        const double beats=static_cast<double>(time.to_ticks(rangeEnd())-time.to_ticks(rangeStart()))/mrs::ppq;
        const double anchorPixels=zoomAnchorFraction*bodyWidth;
        // Anchor in project tick space (the canvas is musical-time based);
        // clamp the cursor to actual material when it is over trailing padding.
        const double anchorBeats=std::clamp((view.getX()+anchorPixels)/beatWidth,0.0,std::max(0.0,beats));
        const auto next=juce::jlimit(.01f,240.f,beatWidth*factor);
        if(next==beatWidth)return;
        beatWidth=next;focusHorizontalPending=false;suspendStationaryFollow();
        layoutCanvas();
        const auto nextWidth=std::max(0,viewport.getViewWidth()-railWidth);
        const auto nextAnchor=std::min(anchorPixels,static_cast<double>(nextWidth));
        viewport.setViewPosition(std::max(0,static_cast<int>(std::llround(anchorBeats*beatWidth-nextAnchor))),
            viewport.getViewPositionY());
        if(nextWidth>0)zoomAnchorFraction=static_cast<float>(nextAnchor/nextWidth);
        canvas.refreshPlayhead();rememberView();
    }
    // One projection for the overview and Auto-fit: all displayed vocal
    // and MIDI notes, clipped to their source windows and the current timeline.
    template<class F> void visitDisplayedNotes(F&& visit) const {
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        const auto first=time.to_ticks(rangeStart()),last=time.to_ticks(rangeEnd());
        const auto vocal=[&](const mrs::Clip& c,const mrs::pitch::Analysis& a,juce::Colour tint){
            for(std::size_t i=0;i<noteCount(c,a);++i){
                const auto note=editorNote(c,a,i);
                const auto begin=std::max(visualOutput(c,note.begin),c.source_offset);
                const auto end=std::min(visualOutput(c,note.end),c.source_offset+c.length);
                if(end<=begin)continue;
                const auto left=std::max(first,time.to_ticks(c.start+begin-c.source_offset));
                const auto right=std::min(last,time.to_ticks(c.start+end-c.source_offset));
                const auto pitch=note.midi_pitch+displayedShift(c,note,i);
                if(right>left&&std::isfinite(pitch))visit(left,right,pitch,tint);
            }
        };
        if(analysis)vocal(clip,*analysis,activeTint);
        for(const auto& item:extraClips)if(item.analysis){
            const auto track=std::find_if(project->tracks.begin(),project->tracks.end(),[&](const auto& t){return t.id==item.clip.track;});
            const bool reference=!editable(item.clip);
            const auto tint=item.clip.track==clip.track?activeTint:
                track!=project->tracks.end()&&track->color?juce::Colour(0xff000000u|*track->color):juce::Colour(reference?secondaryText:accent);
            vocal(item.clip,*item.analysis,tint.withAlpha(reference?.45f:.9f));
        }
        if(midiVisible)for(const auto& note:midiNotes){
            const auto left=std::max(first,note.begin_tick),right=std::min(last,note.end_tick);
            if(right>left)visit(left,right,static_cast<double>(note.pitch),juce::Colour(0xffffd17c).withAlpha(.75f));
        }
    }
    juce::Rectangle<float> overviewArea() const {return overview.getLocalBounds().toFloat().reduced(3.f);}
    double overviewTotalBeats() const {
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        return std::max(0.0,static_cast<double>(time.to_ticks(rangeEnd())-time.to_ticks(rangeStart()))/mrs::ppq);
    }
    OverviewWindow overviewWindow() const {
        const auto total=overviewTotalBeats();
        const auto body=viewport.getViewWidth()-railWidth;
        if(total<=0.0||body<=0||beatWidth<=0.f)return {};
        const auto span=std::min(total,static_cast<double>(body)/beatWidth);
        const auto start=std::clamp(static_cast<double>(viewport.getViewPositionX())/beatWidth,0.0,total-span);
        return {total,start,start+span};
    }
    juce::Rectangle<float> overviewVisibleArea() const {
        const auto area=overviewArea();
        const auto window=overviewWindow();
        if(area.isEmpty()||window.total<=0.0)return {};
        const auto left=area.getX()+static_cast<float>(window.start/window.total)*area.getWidth();
        const auto right=area.getX()+static_cast<float>(window.end/window.total)*area.getWidth();
        // Keep a narrow time selection usable without creating a Y viewport.
        const auto width=std::min(area.getWidth(),std::max(8.f,right-left));
        const auto x=std::clamp((left+right-width)*.5f,area.getX(),area.getRight()-width);
        return {x,area.getY(),width,area.getHeight()};
    }
    void paintOverview(juce::Graphics& g) const {
        g.fillAll(juce::Colour(ui::panel));
        const auto area=overviewArea();if(area.isEmpty())return;
        g.setColour(juce::Colour(background));g.fillRoundedRectangle(area,3.f);
        juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(area.getSmallestIntegerContainer());
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        const auto first=time.to_ticks(rangeStart());
        const auto total=overviewTotalBeats();
        if(total<=0.0)return;
        // Overview is a projection of the complete displayed note range,
        // independent of the piano roll's zoom and vertical scroll.
        const auto rows=static_cast<float>(std::max(1,pitchMax-pitchMin+1));
        const auto x=[&](mrs::Tick tick){return area.getX()+area.getWidth()*static_cast<float>((static_cast<double>(tick-first)/mrs::ppq)/total);};
        visitDisplayedNotes([&](mrs::Tick left,mrs::Tick right,double pitch,juce::Colour tint){
            const auto y=area.getY()+area.getHeight()*(pitchMax-static_cast<float>(pitch)+.5f)/rows;
            g.setColour(tint);g.fillRect(x(left),y-1.f,std::max(1.f,x(right)-x(left)),2.f);
        });
        const auto visible=overviewVisibleArea();
        if(visible.isEmpty())return;
        g.setColour(juce::Colour(accent).withAlpha(.14f));g.fillRoundedRectangle(visible,3.f);
        g.setColour(juce::Colour(accent).withAlpha(.9f));g.drawRoundedRectangle(visible,3.f,1.f);
        if(visible.getHeight()>8.f){
            const auto inset=std::min(3.f,visible.getWidth()*.2f);
            const auto handleWidth=std::min(2.f,visible.getWidth()*.2f);
            g.fillRect(visible.getX()+inset,visible.getY()+4.f,handleWidth,visible.getHeight()-8.f);
            g.fillRect(visible.getRight()-inset-handleWidth,visible.getY()+4.f,handleWidth,visible.getHeight()-8.f);
        }
    }
    void scrollOverviewTo(double start){
        const auto window=overviewWindow();
        if(window.total<=0.0||!std::isfinite(start))return;
        const auto clamped=std::clamp(start,0.0,std::max(0.0,window.total-(window.end-window.start)));
        focusHorizontalPending=false;suspendStationaryFollow();
        viewport.setViewPosition(static_cast<int>(std::llround(clamped*beatWidth)),viewport.getViewPositionY());
        canvas.refreshPlayhead();rememberView();overview.repaint();
    }
    void navigateOverview(float x){
        const auto area=overviewArea();const auto window=overviewWindow();
        if(area.isEmpty()||window.total<=0.0)return;
        const auto fraction=std::clamp((x-area.getX())/area.getWidth(),0.f,1.f);
        scrollOverviewTo(fraction*window.total-(window.end-window.start)*.5);
    }
    void resizeOverview(double fixed,double moving,bool left){
        const auto window=overviewWindow();
        const auto body=viewport.getViewWidth()-railWidth;
        if(window.total<=0.0||body<=0||!std::isfinite(fixed)||!std::isfinite(moving))return;
        const auto available=left?fixed:window.total-fixed;
        const auto minimum=static_cast<double>(body)/240.0;
        if(available<minimum)return;
        const auto maximum=std::min(available,static_cast<double>(body)/.01);
        const auto span=std::clamp(left?fixed-moving:moving-fixed,minimum,maximum);
        const auto y=viewport.getViewPositionY();
        focusHorizontalPending=false;suspendStationaryFollow();
        beatWidth=juce::jlimit(.01f,240.f,static_cast<float>(body/span));
        layoutCanvas();
        // A scrollbar can change the usable width at the zoom boundary.
        // Recompute from the new width before anchoring the opposite edge.
        const auto nextBody=viewport.getViewWidth()-railWidth;
        if(nextBody>0&&nextBody!=body){
            beatWidth=juce::jlimit(.01f,240.f,static_cast<float>(nextBody/span));
            layoutCanvas();
        }
        viewport.setViewPosition(viewport.getViewPositionX(),y);
        const auto next=overviewWindow();
        scrollOverviewTo(left?fixed-(next.end-next.start):fixed);
    }
    void fitDisplayedMaterial(){
        if(dragging||marquee||clip.length<=0)return;
        const auto project=owner.project();
        const mrs::Timeline time(project->time,project->sample_rate);
        const auto first=time.to_ticks(rangeStart()),last=time.to_ticks(rangeEnd());
        if(last<=first)return;
        auto left=last,right=first;double low=127.0,high=0.0;bool found=false;
        visitDisplayedNotes([&](mrs::Tick begin,mrs::Tick end,double pitch,juce::Colour){
            left=std::min(left,begin);right=std::max(right,end);
            low=std::min(low,pitch);high=std::max(high,pitch);found=true;
        });
        if(!found){left=first;right=last;low=pitchMin;high=pitchMax;}
        const auto w=viewport.getViewWidth()-railWidth-16,h=viewport.getViewHeight()-rulerHeight-16;
        if(w<=0||h<=0)return;
        const auto beats=std::max(.25,static_cast<double>(right-left)/mrs::ppq);
        const auto rows=std::max(1.0,high-low+2.0+3.0*blobHeight/100.0);
        beatWidth=juce::jlimit(.01f,240.f,static_cast<float>(w/(beats*1.06)));
        rowHeight=juce::jlimit(1.f,36.f,static_cast<float>(h/rows));
        focusHorizontalPending=focusVerticalPending=false;pendingPitchCentre.reset();suspendStationaryFollow();
        layoutCanvas();
        const auto middle=static_cast<double>(left-first)+static_cast<double>(right-left)*.5;
        const auto x=static_cast<int>(std::llround(middle/mrs::ppq*beatWidth-(viewport.getViewWidth()-railWidth)*.5));
        const auto y=static_cast<int>(std::llround((pitchMax+.5-(low+high)*.5)*rowHeight-(viewport.getViewHeight()-rulerHeight)*.5));
        viewport.setViewPosition(std::max(0,x),std::max(0,y));
        canvas.refreshPlayhead();rememberView();owner.saveSettings();
    }
    void zoomVertical(float factor){
        if(!focusVerticalPending&&viewport.getViewHeight()>rulerHeight){
            pendingPitchCentre=viewportPitchCentre();focusVerticalPending=true;
        }
        rowHeight=juce::jlimit(1.f,36.f,rowHeight*factor);layoutCanvas();
    }
    void followPlayheadIfNeeded(){
        if(seekingRuler||!owner.view.midiFollowPlayhead||clip.length<=0)return;
        if(manualNavigationTick){
            const auto now=static_cast<mrs::Tick>(std::llround(owner.visualTick()));
            if(now==*manualNavigationTick)return;
            manualNavigationTick.reset();
        }
        const auto project=owner.project();
        const mrs::Timeline timeline(project->time,project->sample_rate);
        const auto first=timeline.to_ticks(rangeStart());
        const auto last=timeline.to_ticks(rangeEnd());
        const auto tick=static_cast<mrs::Tick>(std::llround(owner.visualTick()));
        if(tick<first||tick>=last||viewport.getWidth()<=0)return;
        const int x=railWidth+static_cast<int>(std::lround(static_cast<double>(tick-first)/mrs::ppq*beatWidth));
        const int left=viewport.getViewPositionX(),right=left+viewport.getWidth();
        if(x<left+32||x>right-32)
            viewport.setViewPosition(std::max(0,x-viewport.getWidth()/2),viewport.getViewPositionY());
    }
    void layoutCanvas(){
        const auto project=owner.project();
        const mrs::Timeline timeline(project->time,project->sample_rate);
        const auto first=timeline.to_ticks(rangeStart()),last=timeline.to_ticks(rangeEnd());
        const auto beats=std::max<double>(1.0,static_cast<double>(last-first)/mrs::ppq);
        const auto width=static_cast<int>(std::ceil(railWidth+beats*beatWidth+32.0));
        const auto height=rulerHeight+static_cast<int>(std::ceil((pitchMax-pitchMin+1)*rowHeight));
        {
            const juce::ScopedValueSetter<bool> guard(restoringViewport,true);
            canvas.setSize(std::max(width,viewport.getWidth()),std::max(height,viewport.getHeight()));
            if(!projectionDirty&&viewport.getViewWidth()>railWidth&&viewport.getViewHeight()>rulerHeight){
                auto x=viewport.getViewPositionX(),y=viewport.getViewPositionY();
                if(focusHorizontalPending&&clip.length>0){
                    const auto focus=clipFocusX();
                    const auto clipWidth=static_cast<int>(std::ceil(static_cast<double>(timeline.to_ticks(clip.start+clip.length)-timeline.to_ticks(clip.start))/mrs::ppq*beatWidth));
                    x=focus+savedXOffset;
                    if(x>=focus+clipWidth||x+viewport.getViewWidth()-railWidth<=focus)x=focus;
                    focusHorizontalPending=false;
                }
                if(focusVerticalPending&&(analysis||!clip.pitch)){
                    double centre=pendingPitchCentre.value_or(60.0);
                    if(!pendingPitchCentre&&analysis){
                        std::vector<double> pitches;
                        for(auto i=firstEditorNote(clip,*analysis,clip.source_offset);i<noteCount(clip,*analysis);++i){
                            const auto note=editorNote(clip,*analysis,i);
                            if(note.begin>=clip.source_offset+clip.length)break;
                            pitches.push_back(note.midi_pitch+shiftFor(note));
                        }
                        if(!pitches.empty()){
                            auto mid=pitches.begin()+static_cast<std::ptrdiff_t>(pitches.size()/2);
                            std::nth_element(pitches.begin(),mid,pitches.end());centre=*mid;
                        }
                    }
                    y=static_cast<int>(std::llround((pitchMax+.5-centre)*rowHeight-(viewport.getViewHeight()-rulerHeight)*.5));
                    pendingPitchCentre.reset();focusVerticalPending=false;
                }
                viewport.setViewPosition(std::max(0,x),std::max(0,y));
            }
        }
        positionTransitionHandle();canvas.repaint();overview.repaint();rememberView();
    }
    void reloadClip(){
        const auto project=owner.project();
        const auto found=std::find_if(project->clips.begin(),project->clips.end(),[&](const auto& value){return value.id==id;});
        if(viewInitialized&&viewProjectKey!=keyFor(project->id)){setEnabled(false);return;}
        if(found==project->clips.end()||found->midi){setEnabled(false);statusLabel.setText("Audio clip is no longer available",juce::dontSendNotification);return;}
        const auto oldSource=clip.source;
        const auto oldKey=analysisKey;
        const auto oldPitch=clip.pitch;
        const bool geometry=clip.start!=found->start||clip.length!=found->length||clip.source_offset!=found->source_offset;
        const bool sourceRangeChanged=clip.length!=found->length||clip.source_offset!=found->source_offset;
        const bool sourceChanged=oldSource!=found->source;
        const bool pitchChanged=oldPitch!=found->pitch;
        const bool stretchChanged=clip.stretch!=found->stretch;
        clip=*found;
        const auto nextKey=clip.pitch?std::optional<mrs::PitchAnalysisKey>{clip.pitch->analysis}:std::nullopt;
        if(sourceChanged||nextKey!=oldKey){
            if(!oldKey&&nextKey&&!focusVerticalPending){focusVerticalPending=true;pendingPitchCentre.reset();}
            analysis.reset();analysisKey=nextKey;clearSelection();statusRevision=~std::uint64_t{};
            if(analysisLookup){analysisLookup->stop.request_stop();retiredAnalysisLookups.push_back(std::move(analysisLookup));}
            updateSelectedControls();canvas.repaint();
        }
        if(sourceRangeChanged){clearSelection();updateSelectedControls();canvas.repaint();}
        setEnabled(true);
        analyze.setEnabled(!clip.stretch);
        if(pitchChanged||sourceChanged||nextKey!=oldKey||stretchChanged){
            if(clip.stretch)statusLabel.setText("Reset native Time Stretch before enabling MR Pitch",juce::dontSendNotification);
            else if(!clip.pitch)statusLabel.setText("Run MR Pitch analysis",juce::dontSendNotification);
            else if(!analysis)statusLabel.setText("Verifying source identity...",juce::dontSendNotification);
        }
        if(pitchChanged){
            if(clip.pitch){bypass.setToggleState(clip.pitch->bypass,juce::dontSendNotification);analyze.setButtonText("Re-analyze");}
            else{bypass.setToggleState(false,juce::dontSendNotification);analyze.setButtonText("Analyze");analysis.reset();analysisKey.reset();}
            bypass.setEnabled(clip.pitch.has_value());
            updateSelectedControls();fitPitchRangeToAnalysis();layoutCanvas();canvas.repaint();
        }
        if(geometry){clearSelection();projectionDirty=true;layoutCanvas();}
    }
    void pollAnalysisLookups(){
        std::erase_if(retiredAnalysisLookups,[](auto& job){
            if(job->result.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return false;
            try{(void)job->result.get();}catch(const std::exception&){}
            return true;
        });
        if(!analysisLookup||analysisLookup->result.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
        auto job=std::move(analysisLookup);
        std::shared_ptr<const mrs::pitch::Analysis> verified;
        try{verified=job->result.get();}catch(const std::exception&){}
        if(clip.pitch&&clip.pitch->analysis==job->key&&verified)
            analysis=std::move(verified);
        else analysis.reset();
        if(analysis){
            if(!dragging&&!marquee){updateSelectedControls();fitPitchRangeToAnalysis();layoutCanvas();}
            statusLabel.setText("Analysis ready | "+juce::String(static_cast<int>(noteCount(clip,*analysis)))+" notes",juce::dontSendNotification);
        }else{
            statusLabel.setText("Analysis unavailable or source changed | Analyze again",juce::dontSendNotification);
        }
        canvas.repaint();overview.repaint();
    }
    void refreshAnalysis(const mrs::desktop::Application::StretchStatus& state){
        if(!clip.pitch||analysis||analysisLookup)return;
        if(statusRevision==state.revision&&analysisKey&&*analysisKey==clip.pitch->analysis)return;
        statusRevision=state.revision;
        try{
            const auto session=owner.app.pitch_session();
            const auto instance=*clip.pitch;
            const auto path=owner.app.pitch_source_file(id);
            auto job=std::make_shared<AnalysisLookup>();job->key=instance.analysis;
            const auto stop=job->stop;
            job->result=std::async(std::launch::async,[session,instance,path,stop]{
                return mrs::desktop::find_current_pitch_analysis(session,instance,path,stop.get_token());
            });
            analysisLookup=std::move(job);
            statusLabel.setText("Verifying source identity...",juce::dontSendNotification);
        }catch(const std::exception&){
            statusLabel.setText("Source WAV unavailable | Analyze again",juce::dontSendNotification);
        }
    }
public:
    explicit PitchClipPanel(Desktop& d,mrs::Id clipId)
        :owner(d),id(clipId),hostId(std::move(clipId)),canvas(*this),overview(*this){
        setLookAndFeel(&owner.theme);setName("MR Pitch");setComponentID("mr-pitch-editor");setWantsKeyboardFocus(true);
        getProperties().set("mrs-pitch-editor",true);
        viewport.setComponentID("mr-pitch-viewport");addAndMakeVisible(viewport);viewport.setViewedComponent(&canvas,false);viewport.setScrollBarsShown(true,true);
        canvas.addChildComponent(listen);listen.setComponentID("mr-pitch-context-audition");
        listen.onClick=[this]{if(hovered)previewNote(*hovered);};
        viewport.changed=[this]{hideSpeaker();positionTransitionHandle();canvas.repaint();canvas.refreshPlayhead();overview.repaint();rememberView();};
        addAndMakeVisible(overview);
        addAndMakeVisible(autoFit);autoFit.setComponentID("mr-pitch-auto-fit");
        autoFit.setTooltip("Fit displayed vocal and MIDI notes to the editor");
        autoFit.onClick=[this]{fitDisplayedMaterial();};
        addAndMakeVisible(blobHeightLabel);blobHeightLabel.setText("Blob %",juce::dontSendNotification);
        addAndMakeVisible(blobHeightField);blobHeightField.setComponentID("mr-pitch-blob-height");
        blobHeightField.setTooltip("Waveform silhouette height only; 100% is original height");
        blobHeightField.onCommit=[this](double value){setBlobHeight(value);};
        analyze.setComponentID("mr-pitch-analyze");bypass.setComponentID("mr-pitch-bypass");reset.setComponentID("mr-pitch-reset");
        attach.setComponentID("mr-pitch-attach");zoomOut.setComponentID("mr-pitch-zoom-out");zoomIn.setComponentID("mr-pitch-zoom-in");
        follow.setComponentID("mr-pitch-follow");snap.setComponentID("mr-pitch-snap");cancel.setComponentID("mr-pitch-cancel");
        pitchShift.setComponentID("mr-pitch-shift");selectedLabel.setComponentID("mr-pitch-selection");
        statusLabel.setComponentID("mr-pitch-status");progress.setComponentID("mr-pitch-progress");
        for(auto* c:std::array<juce::Component*,11>{&analyze,&bypass,&reset,&attach,&zoomOut,&zoomIn,&follow,&snap,&cancel,&pitchShift,&selectedLabel})addAndMakeVisible(c);
        addAndMakeVisible(statusLabel);addAndMakeVisible(progress);
        activeTrack.setComponentID("mr-pitch-active-track");
        activeTrack.onClick=[this]{showActiveTrackMenu();};
        viewMenu.setComponentID("mr-pitch-view-menu");
        noteDeltaLabel.setText("Note (st)",juce::dontSendNotification);
        centDeltaLabel.setText("Cent",juce::dontSendNotification);
        noteDeltaLabel.setComponentID("mr-pitch-note-label");centDeltaLabel.setComponentID("mr-pitch-cent-label");
        for(auto* control:std::array<juce::Component*,6>{&viewMenu,&activeTrack,&restoreSelected,&pitchCent,&noteDeltaLabel,&centDeltaLabel})
            addAndMakeVisible(control);
        viewMenu.setTooltip("View mode, read-only references and additional editable tracks");
        viewMenu.onClick=[this]{showViewMenu();};
        restoreSelected.setComponentID("mr-pitch-restore-selected");pitchCent.setComponentID("mr-pitch-cent");
        restoreSelected.setTooltip("Restore original pitch, timing or individual tone parameters");
        restoreSelected.onClick=[this]{showRestoreMenu();};
        correctionTarget.setComponentID("mr-pitch-correction-target");
        correctionTarget.setTooltip("Correction target, scale root and scale mode");
        correctionTarget.onClick=[this]{showPitchTargetMenu();};
        addAndMakeVisible(correctionTarget);
        noteHandles.setComponentID("mr-pitch-note-handles");
        noteHandles.setClickingTogglesState(true);
        noteHandles.setTooltip("Show pitch controls for the selected notes | Double-click a dial to reset it");
        noteHandles.onClick=[this]{
            if(!noteHandles.getToggleState()){
                breaths.setToggleState(false,juce::dontSendNotification);
                breathSelection.clear();updateBreathControls();canvas.repaint();
            }
            resized();
        };
        addAndMakeVisible(noteHandles);
        drawPitch.setComponentID("mr-pitch-draw-pitch");
        drawPitch.setClickingTogglesState(true);
        drawPitch.setTooltip("Draw a pitch curve on one note, then Preview or Apply. Ctrl+Z and Ctrl+Y edit the draft history. Escape cancels the draft.");
        drawPitch.onClick=[this]{
            if(drawPitch.getToggleState()){
                separationTool.setToggleState(false,juce::dontSendNotification);
                timingTool.setToggleState(false,juce::dontSendNotification);
                timingDrag.reset();
                separationHover.reset();separationClickSplit=false;
            }
            hideSpeaker();cancelGesture();cancelCorrection();
            canvas.setMouseCursor(drawPitch.getToggleState()?juce::MouseCursor::CrosshairCursor:juce::MouseCursor::NormalCursor);
        };
        addAndMakeVisible(drawPitch);
        separationTool.setComponentID("mr-pitch-separation-tool");
        separationTool.setClickingTogglesState(true);
        separationTool.setTooltip("Separation Tool | Click inside a note to split; double-click a boundary to merge adjacent notes; Esc returns to pitch editing");
        separationTool.onClick=[this]{setSeparationMode(separationTool.getToggleState());};
        addAndMakeVisible(separationTool);
        timingTool.setComponentID("mr-pitch-timing-tool");
        timingTool.setClickingTogglesState(true);
        timingTool.setTooltip("Timing | Drag note edges. Ctrl-click selects a group. Shift bypasses Snap. Alt-click snaps the vowel attack.");
        timingTool.onClick=[this]{setTimingMode(timingTool.getToggleState());};
        addAndMakeVisible(timingTool);
        timingSnap.setComponentID("mr-pitch-timing-snap");
        timingSnap.setTitle("MR Pitch timing grid snap");
        timingSnap.setTooltip("Snap MR Pitch timing to the project grid | Hold Shift to bypass");
        timingSnap.getProperties().set("mrHostIcon","action_snap");
        timingSnap.getProperties().set("mrSmallToolbarIcon",true);
        timingSnap.setClickingTogglesState(true);
        timingSnap.setToggleState(owner.view.pitchTimingSnap,juce::dontSendNotification);
        timingSnap.onClick=[this]{owner.view.pitchTimingSnap=timingSnap.getToggleState();owner.saveSettings();};
        addAndMakeVisible(timingSnap);
        const auto handles=handleControls();
        for(std::size_t i=0;i<handles.size();++i){
            auto& handle=*handles[i];
            handle.setComponentID(handle.spec().id);
            handle.slider.setLookAndFeel(&correctionDialLook);
            handle.slider.setColour(juce::Slider::rotarySliderFillColourId,juce::Colour(0xff32aaff));
            handle.slider.setColour(juce::Slider::rotarySliderOutlineColourId,kit::colour(*this,ColourRole::border));
            handle.onEvent=[this,i,&handle](const kit::ControlEvent& event){
                handle.slider.repaint();
                if(event.phase==kit::Phase::commit)commitNoteHandle(i,event.value);
                if(event.phase!=kit::Phase::begin)canvas.repaint();
            };
            handle.setEnabled(false);addChildComponent(handle);
        }
        const auto tones=toneControls();
        for(std::size_t i=0;i<tones.size();++i){
            auto& handle=*tones[i];
            handle.setComponentID(handle.spec().id);
            handle.slider.setLookAndFeel(&correctionDialLook);
            handle.slider.setColour(juce::Slider::rotarySliderFillColourId,juce::Colour(0xff32aaff));
            handle.slider.setColour(juce::Slider::rotarySliderOutlineColourId,kit::colour(*this,ColourRole::border));
            handle.slider.setFocusOutlineVisible(false);
            handle.onEvent=[this,i](const kit::ControlEvent& event){
                if(event.phase==kit::Phase::commit)commitToneHandle(i,event.value);
                canvas.repaint();
            };
            handle.setEnabled(false);addChildComponent(handle);
        }
        balanceHandle.slider.setTooltip("Negative reduces sibilants, positive reduces the voiced part");
        breaths.setComponentID("mr-pitch-breath-notes");
        breaths.setClickingTogglesState(true);
        breaths.setTooltip("Show independent breath events on the active clip | Ctrl-click selects multiple breaths");
        breaths.onClick=[this]{
            if(!breaths.getToggleState())breathSelection.clear();
            else{
                if(breathFailed){breathKey.reset();breathFailed=false;}
                pollBreaths();
            }
            updateSelectedControls();canvas.repaint();
        };
        addChildComponent(breaths);
        transitionHandle.setComponentID(transitionHandle.spec().id);
        transitionHandle.slider.setTooltip("Transition | Negative sharpens, positive smooths. Double-click to reset.");
        transitionHandle.slider.getProperties().set("mrPitchTransitionDial",true);
        transitionHandle.slider.setColour(juce::Slider::rotarySliderOutlineColourId,
            kit::colour(*this,ColourRole::border).interpolatedWith(kit::colour(*this,ColourRole::text),.45f));
        transitionHandle.slider.setLookAndFeel(&correctionDialLook);
        transitionHandle.slider.setColour(juce::Slider::rotarySliderFillColourId,juce::Colour(0xff32aaff));
        transitionHandle.onEvent=[this](const kit::ControlEvent& event){
            if(event.phase==kit::Phase::commit)commitTransition(event.value);
            canvas.repaint();
        };
        canvas.addChildComponent(transitionHandle);
        correctCenter.setComponentID("mr-pitch-correction-center-enabled");
        fineHandle.slider.setRotaryDragUnitsPerPixel(.25);
        leftSlopeHandle.slider.setRotaryDragUnitsPerPixel(.01);
        rightSlopeHandle.slider.setRotaryDragUnitsPerPixel(.01);
        for(auto* handle:handleControls())handle->slider.setFocusOutlineVisible(false);
        correctDrift.setComponentID("mr-pitch-correction-drift-enabled");
        for(auto* toggle:{&correctCenter,&correctDrift}){
            toggle->setClickingTogglesState(true);
            toggle->setToggleState(true,juce::dontSendNotification);
            toggle->onClick=[this]{stopAudition();updateCorrectionControls();redrawCorrection();};
        }
        centerStrength.setComponentID("mr-pitch-correction-center");
        driftStrength.setComponentID("mr-pitch-correction-drift");
        centerStrength.slider.setComponentID("mr-pitch-correction-center-knob");
        driftStrength.slider.setComponentID("mr-pitch-correction-drift-knob");
        centerStrength.field.setComponentID("mr-pitch-correction-center-value");
        driftStrength.field.setComponentID("mr-pitch-correction-drift-value");
        for(auto* knob:{&centerStrength,&driftStrength}){
            knob->label.setVisible(false);
            knob->slider.setFocusOutlineVisible(false);
            knob->slider.setLookAndFeel(&correctionDialLook);
            knob->slider.setColour(juce::Slider::rotarySliderFillColourId,juce::Colour(0xff32aaff));
            knob->slider.setColour(juce::Slider::rotarySliderOutlineColourId,kit::colour(*this,ColourRole::border));
            knob->onEvent=[this,knob](const kit::ControlEvent& event){
                if(event.phase!=kit::Phase::preview)
                    knob->slider.getProperties().set("mrPitchDialGesture",event.phase==kit::Phase::begin);
                knob->slider.repaint();
                if(resettingCorrection||correctionGroups.empty())return;
                if(event.phase==kit::Phase::preview||event.phase==kit::Phase::cancel){
                    stopAudition();redrawCorrection();
                }
            };
        }
        correctionPreview.setComponentID("mr-pitch-correction-preview");
        correctionApply.setComponentID("mr-pitch-correction-apply");
        correctionCancel.setComponentID("mr-pitch-correction-cancel");
        correctionPreview.setTooltip("Hear corrected notes in the active selected clip");
        correctionPreview.onClick=[this]{previewCorrection();};
        correctionApply.onClick=[this]{applyCorrection();};
        correctionCancel.onClick=[this]{cancelCorrection();};
        centerStrength.field.onEscapeKey=[this]{cancelCorrection();};
        driftStrength.field.onEscapeKey=[this]{cancelCorrection();};
        for(auto* control:std::array<juce::Component*,7>{&correctCenter,&centerStrength,&correctDrift,&driftStrength,
                &correctionPreview,&correctionApply,&correctionCancel})addAndMakeVisible(control);
        updateCorrectionControls();
        pitchShift.setTooltip("Relative semitone shift for every selected note");
        pitchCent.setTooltip("Relative cent shift for every selected note");
        projectionSession=owner.app.pitch_session();
        loadView();
        configureStudioProgressBar(progress);
        pitchShift.onCommit=[this](double value){commitShift(value);pitchShift.setValue(0.0);};
        pitchCent.onCommit=[this](double value){commitShift(value/100.0);pitchCent.setValue(0.0);};
        follow.setClickingTogglesState(true);follow.setToggleState(owner.view.midiFollowPlayhead,juce::dontSendNotification);
        follow.setTooltip("Follow playback with the playhead");follow.onClick=[this]{owner.view.midiFollowPlayhead=follow.getToggleState();owner.saveSettings();};
        snap.setClickingTogglesState(true);snap.setToggleState(owner.view.pitchSnapToSemitone,juce::dontSendNotification);
        snap.setTooltip("Snap note drags to the current pitch target; hold Shift for fine adjustment");
        snap.onClick=[this]{owner.view.pitchSnapToSemitone=snap.getToggleState();owner.saveSettings();};
        analyze.onClick=[this]{owner.run([this]{owner.app.prepare_pitch(id);});};
        bypass.setClickingTogglesState(true);bypass.onClick=[this]{if(!clip.pitch)return;owner.run([this]{auto next=*clip.pitch;next.bypass=bypass.getToggleState();owner.app.set_pitch_instance(id,std::move(next));});reloadClip();updateSelectedControls();};
        reset.onClick=[this]{
            if(!clip.pitch)return;
            owner.run([this]{
                auto next=*clip.pitch;
                if(timingTool.getToggleState())next.timing.clear();
                else {
                    next.edits.clear();
                    next.segment_shifts.clear();
                    next.segment_overrides.clear();
                    next.bypass=false;
                }
                owner.app.set_pitch_instance(id,std::move(next));
            });
            reloadClip();updateSelectedControls();
        };
        attach.onClick=[this]{juce::Component::SafePointer<PitchClipPanel> safe(this);juce::MessageManager::callAsync([safe]{if(safe){const bool next=!static_cast<bool>(safe->getProperties()["mrs-attached"]);safe->owner.attachClipEditor(safe,safe->hostId,next);safe->attach.setButtonText(next?"Detach":"Attach");}});};
        zoomOut.setTooltip("Zoom out at last grid pointer (or centre) | Ctrl+wheel vertical, Ctrl+Shift+wheel horizontal");
        zoomIn.setTooltip("Zoom in at last grid pointer (or centre) | Ctrl+wheel vertical, Ctrl+Shift+wheel horizontal");
        zoomOut.onClick=[this]{zoomHorizontal(.8f);zoomVertical(.9f);};
        zoomIn.onClick=[this]{zoomHorizontal(1.25f);zoomVertical(1.1f);};
        cancel.setTooltip("Cancel current project Time / Pitch preparation");cancel.onClick=[this]{owner.run([this]{owner.app.cancel_stretch();});};
        bypass.setEnabled(false);reset.setEnabled(false);pitchShift.setEnabled(false);
        progress.setVisible(false);cancel.setVisible(false);
        setSize(1100,700);reloadClip();updateProjection(owner.app.stretch_status());
        viewInitialized=true;restoringViewport=false;layoutCanvas();startTimerHz(10);
    }
    ~PitchClipPanel() override {
        centerStrength.onEvent={};driftStrength.onEvent={};transitionHandle.onEvent={};
        centerStrength.slider.setLookAndFeel(nullptr);driftStrength.slider.setLookAndFeel(nullptr);transitionHandle.slider.setLookAndFeel(nullptr);
        for(auto* handle:handleControls()){handle->onEvent={};handle->slider.setLookAndFeel(nullptr);}
        for(auto* handle:toneControls()){handle->onEvent={};handle->slider.setLookAndFeel(nullptr);}
        breathStop.request_stop();if(breathJob.valid())breathJob.wait();
        stopAudition();rememberView();
        owner.saveSettings();
        if(extraLookup){extraLookup->stop.request_stop();if(extraLookup->result.valid())extraLookup->result.wait();}
        if(analysisLookup)analysisLookup->stop.request_stop();
        for(auto& job:retiredAnalysisLookups)job->stop.request_stop();
        if(analysisLookup&&analysisLookup->result.valid())analysisLookup->result.wait();
        for(auto& job:retiredAnalysisLookups)if(job->result.valid())job->result.wait();
        viewport.changed={};viewport.setViewedComponent(nullptr,false);setLookAndFeel(nullptr);
    }
    void visibilityChanged() override {
        if(!isVisible()&&viewInitialized){timingDrag.reset();cancelGesture();cancelCorrection();hideSpeaker();rememberView();owner.saveSettings();}
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const auto mods=key.getModifiers();
        const auto code=key.getKeyCode();
        if((mods.isCommandDown()||mods.isCtrlDown())&&!mods.isAltDown()){
            if((code=='Z'||code=='z')&&traverseDrawingHistory(mods.isShiftDown()))return true;
            if((code=='Y'||code=='y')&&traverseDrawingHistory(true))return true;
        }
        if(key==juce::KeyPress::escapeKey&&!breathSelection.empty()){
            breathSelection.clear();updateSelectedControls();canvas.repaint();return true;
        }
        if(key==juce::KeyPress::escapeKey&&timingTool.getToggleState()){
            if(marquee){cancelGesture();updateSelectedControls();canvas.repaint();}
            else if(timingDrag){timingDrag.reset();canvas.repaint();overview.repaint();}
            else setTimingMode(false);
            return true;
        }
        if(key==juce::KeyPress::escapeKey&&separationTool.getToggleState()){setSeparationMode(false);return true;}
        if(key==juce::KeyPress::escapeKey&&(correctionDirty()||!drawingRedo.empty())&&!dragging&&!marquee){cancelCorrection();return true;}
        if(key==juce::KeyPress::escapeKey&&audition&&!dragging){stopAudition();return true;}
        if(key==juce::KeyPress::escapeKey&&(dragging||marquee||!selection.empty())){if(dragging||marquee)cancelGesture();else clearSelection();updateSelectedControls();canvas.repaint();return true;}
        return owner.workspaceShortcut(key);
    }
    void resized() override {
        const auto place=[](juce::Rectangle<int> row,auto controls,auto widths){
            const auto total=std::accumulate(widths.begin(),widths.end(),0);
            const auto span=std::min(total,row.getWidth());
            int used{};
            for(std::size_t i=0;i<controls.size();++i){
                const int start=span*used/total;
                used+=widths[i];
                const int width=span*used/total-start;
                controls[i]->setBounds(row.withX(row.getX()+start).withWidth(width).reduced(2,0));
            }
        };
        correctionDividerX=std::clamp((getWidth()-24)*54/100,0,524);
        const auto leftWidth=std::max(0,correctionDividerX-14);
        const int rightX=correctionDividerX+6;
        const auto rightWidth=std::clamp(getWidth()-rightX-8,0,440);
        place({8,6,leftWidth,24},std::array<juce::Component*,12>{&analyze,&bypass,&reset,&attach,&zoomOut,&zoomIn,&follow,&snap,&drawPitch,&separationTool,&timingTool,&timingSnap},
            std::array{82,66,56,66,28,28,47,45,82,72,65,32});
        if(parametersVisible){
            place({8,34,leftWidth,24},std::array<juce::Component*,7>{&activeTrack,&viewMenu,&noteDeltaLabel,&pitchShift,
                &centDeltaLabel,&pitchCent,&restoreSelected},std::array{126,84,59,48,31,43,112});
        }else{
            const auto trackWidth=leftWidth/3;
            activeTrack.setBounds(8,34,trackWidth,24);
            viewMenu.setBounds(activeTrack.getRight()+4,34,leftWidth/5,24);
        }
        for(auto* control:std::array<juce::Component*,5>{&noteDeltaLabel,&pitchShift,&centDeltaLabel,&pitchCent,&restoreSelected})
            control->setVisible(parametersVisible);
        place({rightX,6,rightWidth,24},std::array<juce::Component*,4>{&correctCenter,&centerStrength,&correctDrift,&driftStrength},
            std::array{96,68,86,68});
        place({rightX,34,rightWidth,24},std::array<juce::Component*,5>{&correctionTarget,&correctionPreview,&correctionApply,&correctionCancel,&noteHandles},
            std::array{110,75,60,63,96});
        for(auto* knob:{&centerStrength,&driftStrength}){
            auto area=knob->getLocalBounds();
            const auto dial=area.removeFromLeft(std::min(area.getWidth()/2,26));
            knob->slider.setBounds(dial);
            knob->field.setBounds(area.removeFromLeft(std::min(area.getWidth(),40)));
        }
        const int statusX=parametersVisible?8:viewMenu.getRight()+6;
        const int statusY=parametersVisible?61:38;
        const int headerBottom=parametersVisible?84:64;
        const bool showHandles=noteHandles.getToggleState();
        constexpr int handlesTop=62;
        constexpr int handlesHeight=46;
        const auto handles=handleControls();
        const int handleWidth=rightWidth/static_cast<int>(handles.size());
        for(std::size_t i=0;i<handles.size();++i){
            auto& handle=*handles[i];
            handle.setVisible(showHandles);
            if(!showHandles)continue;
            handle.setBounds(rightX+2+static_cast<int>(i)*handleWidth,handlesTop,std::max(0,handleWidth-4),handlesHeight);
            auto area=handle.getLocalBounds();
            handle.label.setBounds(area.removeFromTop(19));
            handle.slider.setBounds(area.removeFromLeft(std::min(area.getWidth()/2,26)));
            const auto fieldWidth=std::min(area.getWidth(),42);
            handle.field.setBounds(area.removeFromLeft(fieldWidth).withSizeKeepingCentre(fieldWidth,24));
        }
        const auto tones=toneControls();
        for(std::size_t i=0;i<tones.size();++i){
            auto& handle=*tones[i];handle.setVisible(showHandles);
            if(!showHandles)continue;
            const auto column=i==3?4:static_cast<int>(i);
            handle.setBounds(rightX+2+column*handleWidth,handlesTop+handlesHeight+3,std::max(0,handleWidth-4),handlesHeight);
            auto area=handle.getLocalBounds();
            handle.label.setBounds(area.removeFromTop(19));
            handle.slider.setBounds(area.removeFromLeft(std::min(area.getWidth()/2,26)));
            const auto fieldWidth=std::min(area.getWidth(),42);
            handle.field.setBounds(area.removeFromLeft(fieldWidth).withSizeKeepingCentre(fieldWidth,24));
        }
        breaths.setVisible(showHandles);
        if(showHandles)breaths.setBounds(rightX+3*handleWidth+2,handlesTop+handlesHeight+20,std::max(0,handleWidth-4),22);
        const int editorTop=showHandles?std::max(headerBottom,handlesTop+2*handlesHeight+5):headerBottom;
        const int statusSpace=std::max(0,correctionDividerX-statusX-6);
        const int statusWidth=parametersVisible?statusSpace/2:statusSpace*3/5;
        statusLabel.setBounds(statusX,statusY,statusWidth,17);
        selectedLabel.setBounds(statusX+statusWidth+4,statusY,std::max(0,statusSpace-statusWidth-4),17);
        cancel.setBounds(std::max(statusX,correctionDividerX-78),statusY-1,72,20);
        progress.setBounds(8,editorTop-5,std::max(0,getWidth()-16),3);
        const int stripHeight=overviewVisible?52:30;
        const int bottom=std::max(editorTop,getHeight()-stripHeight);
        const int controlsWidth=std::min(184,std::max(0,getWidth()));
        const int controlsX=getWidth()-controlsWidth;
        const int controlsY=bottom+(stripHeight-24)/2;
        overview.setBounds(4,bottom+2,std::max(0,controlsX-8),std::max(0,getHeight()-bottom-4));
        autoFit.setBounds(std::max(0,getWidth()-74),controlsY,70,24);
        blobHeightLabel.setBounds(controlsX,controlsY,50,24);
        blobHeightField.setBounds(controlsX+50,controlsY,54,24);
        const auto nextBounds=juce::Rectangle<int>{0,editorTop,getWidth(),std::max(0,bottom-editorTop)};
        if(viewInitialized&&!focusVerticalPending&&viewport.getViewHeight()>rulerHeight&&viewport.getBounds()!=nextBounds){
            pendingPitchCentre=viewportPitchCentre();focusVerticalPending=true;
        }
        {
            const juce::ScopedValueSetter<bool> guard(restoringViewport,true);
            viewport.setBounds(nextBounds);
            layoutCanvas();
        }
        rememberView();
        attach.setButtonText(static_cast<bool>(getProperties()["mrs-attached"])?"Detach":"Attach");
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(background));
        g.setColour(owner.theme.role(ColourRole::border,outline));
        g.drawVerticalLine(correctionDividerX,6.f,noteHandles.getToggleState()?static_cast<float>(formantHandle.getBottom()):58.f);
    }
private:
    void timerCallback() override {
        if(projectionSession!=owner.app.pitch_session())clearSelection();
        if(viewProjectKey!=keyFor(owner.project()->id)){stopAudition();return;}
        if(audition&&(!owner.app.engine()->editor_preview_active(audition)||
           auditionRevision!=owner.app.services().projects->state().revision||
           projectionSession!=owner.app.pitch_session())){
            if(owner.app.library_preview_state().failed)
                statusLabel.setText("Audition failed | Check source audio",juce::dontSendNotification);
            stopAudition();
        }
        reloadClip();
        const auto state=owner.app.stretch_status();
        const bool pitchBusy=state.busy&&(state.message.find("Pitch")!=std::string::npos||state.message.find("pitch")!=std::string::npos);
        progressValue=pitchBusy?std::clamp(static_cast<double>(state.progress),0.0,1.0):0.0;
        progress.setVisible(pitchBusy);cancel.setVisible(pitchBusy);
        analyze.setEnabled(!pitchBusy&&!clip.stretch);
        if(state.revision!=uiStatusRevision){
            uiStatusRevision=state.revision;
            if(!state.busy&&(state.message.find("failed:")!=std::string::npos||
                state.message.find("changed")!=std::string::npos||
                state.message.find("unavailable")!=std::string::npos||
                state.message.find("cancelled")!=std::string::npos))
                statusLabel.setText(juce::String::fromUTF8(state.message.c_str()),juce::dontSendNotification);
        }
        pollAnalysisLookups();
        updateProjection(state);
        if(clip.pitch)refreshAnalysis(state);
        else if(clip.stretch)statusLabel.setText("Reset native Time Stretch before enabling MR Pitch",juce::dontSendNotification);
        else if(pitchBusy)statusLabel.setText(juce::String::fromUTF8(state.message.c_str()),juce::dontSendNotification);
        std::set<std::string> ready;
        const auto markReady=[&](const mrs::Clip& c){if(owner.app.waveform(c.source))ready.insert(c.source);};
        markReady(clip);
        for(const auto& item:extraClips)if(item.clip.track==clip.track)markReady(item.clip);
        if(ready!=readyWaveforms){readyWaveforms=std::move(ready);canvas.repaint();}
        pollBreaths();
        updateBreathControls();
        canvas.refreshPlayhead();followPlayheadIfNeeded();
        progress.repaint();
    }
};
void pitchEditorSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.demo();d.app.disconnect();d.refresh(true);
    const auto project=d.project();
    const auto clip=std::find_if(project->clips.begin(),project->clips.end(),
        [](const auto& value){return !value.midi&&!value.pitch;});
    check(clip!=project->clips.end(),"MR Pitch smoke audio clip");
    PitchClipPanel editor(d,clip->id);editor.setSize(720,420);editor.resized();
    const auto child=[&](const juce::String& id)->juce::Component*{
        for(int i=0;i<editor.getNumChildComponents();++i)
            if(auto* value=editor.getChildComponent(i);value&&value->getComponentID()==id)return value;
        return nullptr;
    };
    auto* analyze=dynamic_cast<juce::Button*>(child("mr-pitch-analyze"));
    auto* bypass=dynamic_cast<juce::Button*>(child("mr-pitch-bypass"));
    auto* reset=dynamic_cast<juce::Button*>(child("mr-pitch-reset"));
    auto* snap=dynamic_cast<juce::Button*>(child("mr-pitch-snap"));
    auto* follow=dynamic_cast<juce::Button*>(child("mr-pitch-follow"));
    auto* zoomIn=dynamic_cast<juce::Button*>(child("mr-pitch-zoom-in"));
    auto* viewport=dynamic_cast<juce::Viewport*>(child("mr-pitch-viewport"));
    auto* status=dynamic_cast<juce::Label*>(child("mr-pitch-status"));
    auto* separationButton=dynamic_cast<juce::Button*>(child("mr-pitch-separation-tool"));
    check(analyze&&bypass&&reset&&snap&&follow&&zoomIn&&viewport&&status&&separationButton&&child("mr-pitch-timing-tool"),
        "MR Pitch toolbar roles including Separation Tool and Timing Tool");
    auto* viewMenu=dynamic_cast<juce::Button*>(child("mr-pitch-view-menu"));
    auto* restoreSelected=dynamic_cast<juce::Button*>(child("mr-pitch-restore-selected"));
    auto* activeTrack=dynamic_cast<juce::Button*>(child("mr-pitch-active-track"));
    check(viewMenu&&restoreSelected&&activeTrack&&activeTrack->getButtonText().startsWith("Active: ")&&child("mr-pitch-cent")&&!restoreSelected->isEnabled(),
        "MR Pitch compact view menu and Multi Edit roles");
    const auto projectionRevision=d.app.services().projects->state().revision;
    editor.setTrackView(true);
    check(editor.trackView&&viewMenu->getButtonText()=="Track view"&&editor.rangeStart()==clip->start&&
        editor.rangeEnd()==clip->start+clip->length,"MR Pitch track view unprepared clip fallback");
    editor.setTrackView(false);
    check(!editor.trackView&&viewMenu->getButtonText()=="Clip view"&&
        d.app.services().projects->state().revision==projectionRevision,"MR Pitch mode switch is read-only");
    {
        ViewSettings settings;auto& state=settings.pitchEditor("project-test");
        state.trackView=true;state.midiVisible=true;state.midiEntireTrack=true;state.midiSource="midi-track";
        state.pinnedTracks.add("reference");state.enabledTracks.add("edit-track");state.beatWidth=96;state.rowHeight=24;
        state.blobHeight=155;state.overviewVisible=false;state.parametersVisible=false;state.liveAudition=true;
        state.pitchTargetMode=1;state.pitchScaleRoot=10;state.pitchScaleMode=2;state.scaleWhiteKeys=true;
        auto& saved=state.clip("clip-test");saved.editorMode=1;saved.viewportValid=true;saved.pitchCentre=67.5;saved.xOffset=24;
        state.rememberCorrection("lead-track",{82,35,true,true});
        state.rememberCorrection("back-track",{60,0,true,false});
        const auto restored=ViewSettings::decode(settings.encode());
        check(restored.pitchEditorViews.at("project-test")==state,"MR Pitch project-scoped view preferences roundtrip");
    }
    check(analyze->isEnabled()==!clip->stretch.has_value()&&!bypass->isEnabled()&&!reset->isEnabled(),
        "MR Pitch controls reflect native Time Stretch exclusion and unanalyzed state");
    check(status->getText().contains(clip->stretch?"Time Stretch":"analysis"),"MR Pitch analysis/exclusion state is visible");
    auto* canvas=viewport->getViewedComponent();
    check(canvas&&viewport->getWidth()>0&&viewport->getHeight()>0&&canvas->getHeight()>viewport->getHeight(),
        "MR Pitch viewport supports vertical scrolling");
    const auto expandedBounds=viewport->getBounds();
    editor.toggleParameters();
    check(!editor.pitchShift.isVisible()&&!editor.pitchCent.isVisible()&&!restoreSelected->isVisible()&&
        activeTrack->isVisible()&&editor.statusLabel.getX()>=activeTrack->getRight()&&
        viewport->getHeight()>expandedBounds.getHeight()&&viewport->getBottom()==expandedBounds.getBottom(),
        "MR Pitch hidden parameters free space and preserve track access");
    editor.toggleParameters();
    check(editor.pitchShift.isVisible()&&editor.pitchCent.isVisible()&&restoreSelected->isVisible()&&
        viewport->getBounds()==expandedBounds,"MR Pitch parameters restore the original layout");
    // Use real pointer events and the common transport, including the sticky
    // ruler after vertical scrolling. A note-area gesture must not seek.
    struct PitchRulerClock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"MR Pitch ruler fixture",{}, {"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}
        void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}
        mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };
    d.app.connect(std::make_unique<PitchRulerClock>(),{0,48000,128,{}, {0,1}});
    std::array<float,256> rulerAudio{};
    const auto render=[&]{d.app.engine()->process(nullptr,rulerAudio.data(),128);};
    const mrs::Timeline timeline(project->time,project->sample_rate);
    const auto firstTick=timeline.to_ticks(clip->start);
    const auto lastTick=timeline.to_ticks(clip->start+clip->length);
    check(lastTick>firstTick+2,"MR Pitch ruler fixture clip duration");
    viewport->setViewPosition(0,40);
    const auto view=viewport->getViewArea();
    check(view.getY()>0,"MR Pitch ruler fixture scroll");
    const auto maxVisibleTick=firstTick+static_cast<mrs::Tick>(
        (view.getWidth()-PitchClipPanel::railWidth-8)/editor.beatWidth*mrs::ppq);
    const auto endTick=std::min(lastTick-1,maxVisibleTick);
    check(endTick>firstTick+2,"MR Pitch ruler fixture visible timeline");
    const auto tick1=firstTick+(endTick-firstTick)/3;
    const auto tick2=firstTick+2*(endTick-firstTick)/3;
    const auto xAt=[&](mrs::Tick tick){return static_cast<float>(PitchClipPanel::railWidth)+
        static_cast<float>(tick-firstTick)/mrs::ppq*editor.beatWidth;};
    const auto eventAt=[&](juce::Point<float> point){
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,canvas,canvas,
            juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);
    };
    const auto revision=d.app.services().projects->state().revision;
    const auto down=eventAt({xAt(tick1),static_cast<float>(view.getY())+8.f});
    canvas->mouseDown(down);render();
    check(d.message.isEmpty()&&d.app.engine()->state().sample==timeline.to_samples(tick1),
        "MR Pitch sticky ruler seeks global transport");
    const auto drag=eventAt({xAt(tick2),static_cast<float>(view.getY())+40.f});
    canvas->mouseDrag(drag);render();canvas->mouseUp(drag);
    check(d.app.engine()->state().sample==timeline.to_samples(tick2),"MR Pitch ruler drag seeks transport");
    const auto grid=eventAt({xAt(tick1),static_cast<float>(view.getY())+60.f});
    canvas->mouseDown(grid);canvas->mouseDrag(grid);canvas->mouseUp(grid);render();
    check(d.app.engine()->state().sample==timeline.to_samples(tick2),"MR Pitch grid does not seek transport");
    check(d.app.services().projects->state().revision==revision,"MR Pitch ruler seek is not a project edit");
    const auto oldHeight=canvas->getHeight();
    zoomIn->onClick();
    check(canvas->getHeight()>oldHeight,"MR Pitch vertical zoom updates canvas geometry");
    check(child("mr-pitch-overview")&&child("mr-pitch-auto-fit")&&child("mr-pitch-blob-height"),
        "MR Pitch overview and independent height roles");
    const auto oldRow=editor.rowHeight,oldBeat=editor.beatWidth,oldHalf=editor.blobHalfHeight();
    const auto oldView=viewport->getViewPosition();
    editor.setBlobHeight(150);
    check(editor.blobHalfHeight()>oldHalf&&editor.rowHeight==oldRow&&editor.beatWidth==oldBeat&&
        viewport->getViewPosition()==oldView&&d.app.services().projects->state().revision==revision,
        "MR Pitch Blob Height changes only waveform presentation");
    editor.setBlobHeight(100);
    const auto oldTransport=d.app.engine()->state().sample;
    const auto body=viewport->getViewArea();
    const auto pointer=static_cast<float>(body.getX()+PitchClipPanel::railWidth)+
        (body.getWidth()-PitchClipPanel::railWidth)*.3f;
    editor.rememberZoomPointer(pointer);
    const double anchorBefore=(body.getX()+editor.zoomAnchorFraction*(body.getWidth()-PitchClipPanel::railWidth))/editor.beatWidth;
    editor.zoomHorizontal(1.25f);
    const auto zoomed=viewport->getViewArea();
    const double anchorAfter=(zoomed.getX()+editor.zoomAnchorFraction*(zoomed.getWidth()-PitchClipPanel::railWidth))/editor.beatWidth;
    if(zoomed.getX()>0&&zoomed.getRight()<canvas->getWidth())
        check(std::abs(anchorBefore-anchorAfter)<.06,"MR Pitch horizontal zoom preserves pointer tick away from boundaries");
    check(d.app.engine()->state().sample==oldTransport&&d.app.services().projects->state().revision==revision,
        "MR Pitch zoom leaves transport and project unchanged");
    const bool oldSnap=d.view.pitchSnapToSemitone;snap->setToggleState(!oldSnap,juce::dontSendNotification);snap->onClick();
    check(d.view.pitchSnapToSemitone!=oldSnap,"MR Pitch semitone snap toggle is bound");snap->setToggleState(oldSnap,juce::dontSendNotification);snap->onClick();
    const bool oldFollow=d.view.midiFollowPlayhead;follow->setToggleState(!oldFollow,juce::dontSendNotification);follow->onClick();
    check(d.view.midiFollowPlayhead!=oldFollow,"MR Pitch follow-playback toggle is bound");follow->setToggleState(oldFollow,juce::dontSendNotification);follow->onClick();
    // Synthetic projection fixture only: exercise the native GUI gesture
    // path without loading a model or mutating the real demo ProjectStore.
    editor.stopTimer();
    editor.clearSelection();editor.trackView=true;
    const auto window=std::min<mrs::Sample>(clip->length,project->sample_rate);
    check(window>8,"MR Pitch multi-edit fixture window");
    editor.clip=*clip;editor.clip.length=window;editor.clip.pitch=mrs::PitchInstance{};
    auto fixture=std::make_shared<mrs::pitch::Analysis>();
    fixture->notes.push_back({clip->source_offset+window/4,clip->source_offset+window/2,60.0});
    fixture->key.sample_rate=project->sample_rate;
    fixture->key.source_frames=editor.clip.source_offset+window;
    editor.clip.pitch->analysis=fixture->key;
    for(auto time=fixture->notes.front().begin;time<fixture->notes.front().end;time+=128)
        fixture->frames.push_back({time,261.62555f,1.0f});
    editor.analysis=fixture;
    auto neighbor=editor.clip;neighbor.id=mrs::Id{"pitch-smoke-neighbor"};
    neighbor.track=mrs::Id{"pitch-smoke-edit-track"};neighbor.start+=window;
    auto reference=neighbor;reference.id=mrs::Id{"pitch-smoke-reference"};
    reference.track=mrs::Id{"pitch-smoke-reference-track"};
    auto refAnalysis=std::make_shared<mrs::pitch::Analysis>(*fixture);refAnalysis->notes.front().midi_pitch=64.0;
    editor.enabledTracks={neighbor.track,reference.track};
    editor.pinnedTracks={reference.track};
    editor.extraClips={{neighbor,fixture},{reference,refAnalysis}};
    editor.displayStart=editor.clip.start;editor.displayEnd=neighbor.start+neighbor.length;
    editor.pitchMax=72;editor.pitchMin=48;editor.beatWidth=72.f;editor.rowHeight=20.f;
    editor.projectionRevision=revision;editor.selectionRevision=revision;
    editor.layoutCanvas();viewport->setViewPosition(0,0);
    std::vector<std::pair<PitchClipPanel::NoteKey,juce::Rectangle<float>>> bounds;
    editor.visitNoteBounds([&](const auto& key,const auto& rect){bounds.emplace_back(key,rect);});
    check(bounds.size()==2&&editor.editable(neighbor)&&!editor.editable(reference),
        "MR Pitch explicit edit tracks exclude pinned references");
    const auto a=bounds[0].second.getCentre(),b=bounds[1].second.getCentre();
    editor.hoverNote(a);
    check(editor.listen.isVisible()&&editor.hovered==bounds[0].first,"MR Pitch speaker follows editable note");
    editor.hideSpeaker();
    {
        const auto original=editor.clip;
        const auto& originalNote=fixture->notes.front();
        const auto cut=originalNote.begin+(originalNote.end-originalNote.begin)/2;
        editor.clip.pitch->analysis=fixture->key;
        editor.clip.pitch->segments={{originalNote.begin,cut,60.0},{cut,originalNote.end,60.0}};
        editor.clip.pitch->segment_shifts={{cut,originalNote.end,2.0}};
        editor.selection={bounds.front().first};
        check(editor.selectedGroups().empty(),"MR Pitch stale selection targeted a different note after Split");
        editor.selection.clear();
        editor.setSeparationMode(true);
        std::vector<std::pair<PitchClipPanel::NoteKey,juce::Rectangle<float>>> splitBounds;
        editor.visitNoteBounds([&](const auto& key,const auto& rect){splitBounds.emplace_back(key,rect);});
        check(splitBounds.size()==3&&splitBounds[0].first.index==0&&splitBounds[1].first.index==1&&
            splitBounds[0].second.getCentreY()>splitBounds[1].second.getCentreY(),
            "Separation Tool uses effective blob geometry and independent pitch");
        const auto middle=editor.separationHit(splitBounds[0].second.getCentre());
        check(middle&&middle->cut&&middle->key.index==0&&*middle->cut>originalNote.begin&&*middle->cut<cut,
            "Separation Tool maps interior click to source cut");
        const auto boundary=editor.separationHit({splitBounds[0].second.getRight(),splitBounds[0].second.getCentreY()});
        check(boundary&&!boundary->cut&&boundary->key.index==0,
            "Separation Tool reserves boundary double-click for same-clip merge");
        check(editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey))&&!separationButton->getToggleState(),
            "Escape leaves Separation Tool");
        const auto splitSegments=editor.clip.pitch->segments;
        const auto earlierCut=originalNote.begin+(cut-originalNote.begin)/2;
        editor.clip.pitch->segments={{originalNote.begin,earlierCut,60.0},{earlierCut,cut,60.0},splitSegments.back()};
        editor.restoreSelection({splitBounds[1].first,bounds[1].first});
        check(editor.selection.size()==2&&editor.selection.front().index==2&&
              editor.selection.front()==splitBounds[1].first&&editor.selection.back().index==0,
              "Unchanged note identity survives an earlier split across clips");
        editor.clip.pitch->segments.clear();
        editor.restoreSelection({splitBounds[1].first,bounds[1].first});
        check(editor.selection.empty(),"Merge must invalidate the entire stale group");
        editor.clip.pitch->segments=splitSegments;
        editor.selection={splitBounds[1].first};editor.selectionRevision=revision;editor.updateSelectedControls();
        const auto groups=editor.selectedGroups();
        check(groups.size()==1&&groups.front().effective_segment_indices&&groups.front().notes==std::vector<std::size_t>{1}&&
            editor.pitchShift.isEnabled()&&editor.restoreSelected.isEnabled()&&std::abs(editor.fineHandle.value()-200.0)<.01,
            "Separated blob routes pitch tools to its own index and recalls correction");
        editor.selection={splitBounds[0].first,splitBounds[1].first};editor.updateSelectedControls();
        check(editor.transitionTarget&&editor.transitionTarget->boundary==cut,
              "Selecting neighboring voiced notes offers one transition at their shared edge");
        auto joinedShape=*editor.clip.pitch;
        auto& transitionSlider=editor.transitionHandle.slider;
        check(editor.transitionHandle.isVisible()&&transitionSlider.getValue()==0.0,
              "The transition control is visible at neutral before touching it");
        juce::Image neutralDial(juce::Image::ARGB,transitionSlider.getWidth(),transitionSlider.getHeight(),true);
        {
            juce::Graphics graphics(neutralDial);
            transitionSlider.paintEntireComponent(graphics,false);
        }
        check(neutralDial.getPixelAt(neutralDial.getWidth()/2,neutralDial.getHeight()/2).getAlpha()>.5f,
              "The neutral Transition dial paints a visible face");
        const auto* target=editor.displayedShape(editor.clip,*fixture);
        check(target&&!editor.canvas.selectedTransitionCurve(editor.clip,*target).isEmpty(),
              "The selected voiced boundary shows a pitch curve at neutral");
        editor.setTransition(joinedShape,*editor.transitionTarget,-.75);
        check(joinedShape.segment_overrides.size()==1&&joinedShape.segment_overrides.front().value==-.75,
              "The transition control stores negative sharpening");
        editor.setTransition(joinedShape,*editor.transitionTarget,.75);
        check(joinedShape.segment_overrides.size()==1&&joinedShape.segment_overrides.front().value==.75,
              "The transition stores one width for the shared boundary");
        editor.setTransition(joinedShape,*editor.transitionTarget,0);
        check(joinedShape.segment_overrides.empty(),"Zero transition restores the original boundary");
        editor.setSeparationMode(true);
        editor.drawPitch.setToggleState(true,juce::dontSendNotification);editor.drawPitch.onClick();
        check(!separationButton->getToggleState(),"Draw Pitch and Separation Tool are exclusive");
        editor.drawPitch.setToggleState(false,juce::dontSendNotification);editor.drawPitch.onClick();
        editor.clip=original;editor.clearSelection();
        editor.updateSelectedControls();
        check(d.app.services().projects->state().revision==revision,"Separation Tool smoke did not publish fixture edits");
    }
    {
        editor.setTimingMode(true);
        const auto box=bounds[0].second.getUnion(bounds[1].second).expanded(4.f);
        const auto timingMouse=[&](juce::Point<float> point,bool down){
            const auto time=juce::Time::getCurrentTime();
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
                juce::ModifierKeys(down?juce::ModifierKeys::leftButtonModifier:0),1,0,0,0,0,
                &editor.canvas,&editor.canvas,time,box.getTopLeft(),time,1,point!=box.getTopLeft());
        };
        editor.canvas.mouseDown(timingMouse(box.getTopLeft(),true));
        editor.canvas.mouseDrag(timingMouse(box.getBottomRight(),true));
        check(editor.marquee&&editor.selection.size()==2&&!editor.timingDrag,
              "Timing LMB marquee captures editable notes only");
        editor.canvas.mouseUp(timingMouse(box.getBottomRight(),false));
        check(!editor.marquee&&editor.selection.size()==2&&
              d.app.services().projects->state().revision==revision,
              "Timing marquee preserves selection and creates no edit");
        editor.clearSelection();
        const auto arrangeSnap=d.snap;
        const auto savedTimingSnap=d.view.pitchTimingSnap;
        d.snap=true;
        editor.timingSnap.setToggleState(false,juce::dontSendNotification);
        editor.timingSnap.onClick();
        check(d.snap&&!d.view.pitchTimingSnap&&editor.timingSnap.getProperties()["mrHostIcon"].toString()=="action_snap",
              "MR Pitch timing Snap has the Arrange icon and its own preference");
        check(!ViewSettings::decode(d.view.encode()).pitchTimingSnap,
              "MR Pitch timing Snap preference survives settings reload");
        const auto frame=fixture->notes.front().begin+window/8;
        const auto before=editor.canvas.xForSource(editor.clip,static_cast<double>(frame));
        const auto curveRight=[&](const mrs::Clip& rendered){
            const auto width=editor.canvas.getWidth();
            const auto height=editor.canvas.getHeight();
            juce::Image image(juce::Image::ARGB,width,height,true,juce::SoftwareImageType{});
            {
                juce::Graphics graphics(image);
                editor.canvas.drawPitchCurve(graphics,rendered,*fixture,graphics.getClipBounds());
            }
            for(int x=width-1;x>=0;--x)
                for(int row=0;row<height;++row)
                    if(image.getPixelAt(x,row).getAlpha()>0)return x;
            return -1;
        };
        const auto beforeCurve=curveRight(editor.clip);
        const auto edge=juce::Point<float>{bounds[0].second.getRight()-1.f,bounds[0].second.getCentreY()};
        editor.beginTiming(edge,juce::ModifierKeys{});
        check(editor.timingDrag&&editor.timingDrag->edges.size()==1&&
              editor.timingDrag->edges.front().edge==mrs::pitch::TimingEdge::end,
              "Timing Tool captures the visible note edge");
        editor.updateTiming(edge.x+24.f,false);
        check(editor.timingDrag&&editor.timingDrag->delta>0,"Arrange Snap does not snap MR Pitch timing");
        const auto freeDelta=editor.timingDrag->delta;
        d.snap=false;
        editor.timingSnap.setToggleState(true,juce::dontSendNotification);
        editor.timingSnap.onClick();
        editor.updateTiming(edge.x+24.f,false);
        const auto snapped=mrs::pitch::preview_note_timing(editor.timingDrag->clip,*fixture,editor.timingDrag->edges,
            d.arrangement->snapSample(editor.clip.start+editor.timingDrag->anchor-editor.clip.source_offset+freeDelta)
                -(editor.clip.start+editor.timingDrag->anchor-editor.clip.source_offset));
        check(!d.snap&&editor.timingDrag->delta==snapped.delta,"MR Pitch Snap works with Arrange Snap off");
        editor.updateTiming(edge.x+24.f,true);
        check(editor.timingDrag->delta==freeDelta,"Shift bypasses MR Pitch timing Snap");
        const auto during=editor.canvas.xForSource(editor.clip,static_cast<double>(frame));
        const auto duringCurve=curveRight(editor.clip);
        check(during>before,"Timing drag moves source pitch coordinates");
        check(editor.visualOutput(editor.clip,fixture->notes.front().end)>
                  editor.noteOutput(editor.clip,fixture->notes.front().end),"Timing drag moves the visible note edge");
        if(beforeCurve<0||duringCurve<=beforeCurve)
            throw std::runtime_error("Timing drag must move the rendered F0 curve (before="+
                std::to_string(beforeCurve)+", during="+std::to_string(duringCurve)+")");
        check(d.app.services().projects->state().revision==revision,"Timing preview does not commit the edit");
        auto committed=editor.clip;
        committed.pitch->timing=editor.timingDrag->preview;
        check(editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey))&&!editor.timingDrag&&
              editor.canvas.xForSource(editor.clip,static_cast<double>(frame))==before&&
              d.app.services().projects->state().revision==revision,"Escape restores timing projection without an Undo entry");
        check(editor.canvas.xForSource(committed,static_cast<double>(frame))==during&&curveRight(committed)==duringCurve,
              "Committed pitch projection matches the timing drag preview");
        d.snap=arrangeSnap;
        editor.timingSnap.setToggleState(savedTimingSnap,juce::dontSendNotification);
        editor.timingSnap.onClick();
        editor.setTimingMode(false);
    }
    editor.drawPitch.setToggleState(true,juce::dontSendNotification);editor.drawPitch.onClick();
    editor.beginDrawing(a);
    check(editor.brushDown&&editor.drawingNote==bounds[0].first&&editor.drawingCurve.size()==1,
        "Draw Pitch captures a control point on the editable note");
    editor.drawPoint({a.x,a.y-editor.rowHeight});
    check(std::abs(editor.drawingCurve.front().semitones-1.0)<.01&&editor.correctionApply.isEnabled()&&
        editor.correctionPreview.isEnabled()&&!editor.centerStrength.isEnabled()&&
        d.app.services().projects->state().revision==revision,"Drawing changes the draft and keeps history unchanged");
    editor.endDrawing();
    const auto firstStroke=editor.drawingCurve;
    editor.beginDrawing({a.x,a.y+editor.rowHeight});editor.endDrawing();
    const auto secondStroke=editor.drawingCurve;
    const auto undoKey=juce::KeyPress('Z',juce::ModifierKeys::ctrlModifier,0);
    const auto redoKey=juce::KeyPress('Y',juce::ModifierKeys::ctrlModifier,0);
    check(firstStroke!=secondStroke&&editor.keyPressed(undoKey)&&editor.drawingCurve==firstStroke,
          "Draw Pitch Undo restores the previous point in the draft");
    check(editor.keyPressed(redoKey)&&editor.drawingCurve==secondStroke&&
          d.app.services().projects->state().revision==revision,
          "Draw Pitch Redo changes only the draft");
    check(editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey))&&!editor.drawingNote&&
        !editor.correctionApply.isEnabled(),"Escape cancels the drawn curve without leaving Draw Pitch");
    editor.drawPitch.setToggleState(false,juce::dontSendNotification);editor.drawPitch.onClick();
    editor.clearSelection();
    {
        auto trimmed=editor.clip;trimmed.source_offset=20;trimmed.length=55;
        mrs::pitch::Analysis notes;notes.notes={{0,25,60.},{30,50,62.},{60,80,64.},{85,100,65.}};
        check(editor.noteWindow(trimmed,notes,1,true)==std::pair<mrs::Sample,mrs::Sample>{20,75}&&
              editor.noteWindow(trimmed,notes,1,false)==std::pair<mrs::Sample,mrs::Sample>{30,50}&&
              editor.noteWindow(trimmed,notes,0,true)==std::pair<mrs::Sample,mrs::Sample>{20,50},
              "MR Pitch context respects trim, immediate neighbours and isolated drag");
    }
    editor.liveAudition=true;
    editor.beginGesture(a);
    const bool liveOnPress=editor.lastDragPreview==0.;
    editor.dragGesture({a.x,a.y-editor.rowHeight},false);
    check(!editor.lastDragPreview&&editor.pauseTimer.isTimerRunning(),"Pitch must wait for a pause");
    editor.dragGesture({a.x,a.y-editor.rowHeight*2.f},false);
    check(!editor.lastDragPreview,"Pitch restarted during motion");
    editor.pauseTimer.timerCallback();
    const bool liveOnMove=editor.lastDragPreview==2.&&!editor.pauseTimer.isTimerRunning();
    editor.dragGesture({a.x,a.y-editor.rowHeight*2.f},false);
    check(!editor.pauseTimer.isTimerRunning(),"Holding still retriggered pitch");
    editor.dragGesture(a,false);
    editor.pauseTimer.timerCallback();
    check(editor.lastDragPreview==0.,"Return to initial pitch must audition once");
    editor.dragGesture({a.x,a.y-editor.rowHeight},false);
    editor.cancelGesture();
    check(!editor.pauseTimer.isTimerRunning(),"Cancelled pitch still scheduled");
    editor.liveAudition=false;
    editor.beginGesture(a);editor.endGesture();
    check(editor.selection.size()==1,"MR Pitch click selects one note");
    editor.beginGesture(b,true);
    check(editor.selection.size()==2&&editor.selectedGroups().size()==2,"MR Pitch Ctrl adds independent clip");
    editor.beginGesture(b,true);
    check(editor.selection.size()==1,"MR Pitch Ctrl removes note");
    editor.clearSelection();
    check(editor.centerStrength.isVisible()&&!editor.centerStrength.isEnabled()&&
        editor.centerStrength.getX()>editor.correctionDividerX&&editor.restoreSelected.getRight()<editor.correctionDividerX,
        "Correct Pitch remains visible and disabled to the right of the other parameters");
    const auto editorWidth=editor.getWidth();
    const auto beforeResize=viewport->getViewPosition();
    editor.setSize(1000,editor.getHeight());
    const auto toolbarButtonBounds=editor.analyze.getBounds();
    editor.setSize(1220,editor.getHeight());
    check(editor.analyze.getBounds()==toolbarButtonBounds,"Widening the pitch editor does not stretch its left toolbar");
    editor.setSize(editorWidth,editor.getHeight());
    viewport->setViewPosition(beforeResize);
    const auto& note=fixture->notes.front();
    editor.clip.pitch->edits={{note.begin,note.end,note.midi_pitch,0.35}};
    const auto area=bounds[0].second.getUnion(bounds[1].second).expanded(4.f);
    editor.beginGesture(area.getTopLeft());
    editor.dragGesture(area.getBottomRight(),false);editor.endGesture();
    check(editor.selection.size()==2&&editor.selectedGroups().size()==2,"MR Pitch marquee selects editable clips only");
    auto& pitchPreferences=d.view.pitchEditor(editor.viewProjectKey);
    pitchPreferences.rememberCorrection(editor.keyFor(editor.clip.track),{70,38,true,true});
    pitchPreferences.rememberCorrection(editor.keyFor(neighbor.track),{95,0,true,false});
    check(editor.correctionGroups.size()==2&&editor.centerStrength.isVisible()&&editor.correctionApply.isVisible()&&
        editor.canvas.isEnabled()&&editor.centerStrength.isEnabled()&&editor.driftStrength.isEnabled()&&
        editor.centerStrength.value()==0&&editor.driftStrength.value()==0&&editor.correctionApply.isEnabled(),
        "Selecting editable notes activates the permanent correction controls at zero");
    check(editor.centerStrength.slider.getRight()<=editor.centerStrength.field.getX()&&
        editor.centerStrength.slider.getSliderStyle()==juce::Slider::RotaryHorizontalVerticalDrag&&
        editor.driftStrength.slider.getSliderStyle()==juce::Slider::RotaryHorizontalVerticalDrag,
        "Correct Pitch places rotary controls beside their numeric inputs");
    const auto blueRingPixels=[](kit::MRKnob& knob){
        const auto image=knob.slider.createComponentSnapshot(knob.slider.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
        int count{};
        for(int y=0;y<image.getHeight();++y)for(int x=0;x<image.getWidth();++x){
            const auto pixel=image.getPixelAt(x,y);
            if(pixel.getBlue()>pixel.getRed()+30&&pixel.getBlue()>pixel.getGreen()+10)++count;
        }
        return count;
    };
    editor.centerStrength.setValue(70);
    const auto idleArc=blueRingPixels(editor.centerStrength);
    editor.centerStrength.beginGesture();
    check(blueRingPixels(editor.centerStrength)>idleArc,"Pressing Pitch Center highlights its progress arc");
    editor.centerStrength.cancelGesture();
    editor.centerStrength.setValue(0);
    editor.centerStrength.beginGesture();
    editor.centerStrength.slider.setValue(0,juce::sendNotificationSync);
    const auto emptyRing=blueRingPixels(editor.centerStrength);
    editor.centerStrength.slider.setValue(100,juce::sendNotificationSync);
    check(editor.centerStrength.field.value()==100&&std::abs(editor.displayedShift(editor.clip,note,0))<1e-9&&
        editor.displayedShift(reference,refAnalysis->notes.front(),0)==0&&
        d.app.services().projects->state().revision==revision,
        "Correct Pitch rotation moves only selected notes toward the chromatic center without updating history");
    check(blueRingPixels(editor.centerStrength)>emptyRing+20,"Correct Pitch knob renders a growing blue arc");
    editor.centerStrength.cancelGesture();
    check(editor.centerStrength.value()==0&&std::abs(editor.displayedShift(editor.clip,note,0)-.35)<1e-9,
        "Cancelling a knob gesture restores the preceding visual preview");
    editor.centerStrength.field.setText("90 %",false);
    check(editor.centerStrength.field.commitText()&&editor.centerStrength.slider.getValue()==90&&
        std::abs(editor.displayedShift(editor.clip,note,0)-.035)<1e-9,
        "Numeric entry drives the same knob and selected-note preview");
    editor.correctCenter.setToggleState(false,juce::dontSendNotification);editor.correctCenter.onClick();
    editor.correctDrift.setToggleState(true,juce::dontSendNotification);editor.correctDrift.onClick();
    editor.driftStrength.setValue(75);
    check(!editor.correctionStrength().center&&editor.correctionStrength().drift==.75,
        "Correct Pitch can preview drift without applying center correction");
    {
        const auto originalFrames=fixture->frames;
        for (auto& frame : fixture->frames) {
            const double t=static_cast<double>(frame.source_sample-note.begin)/(note.end-note.begin);
            const auto semitones=1.5+2.0*t+0.12*std::sin(12.0*t);
            frame.hz=static_cast<float>(261.62555*std::exp2(semitones/12.0));
        }
        const auto middle=note.begin+(note.end-note.begin)/2;
        editor.driftStrength.setValue(100);
        const auto preview=editor.shapeAt(editor.displayedShape(editor.clip,*fixture),middle);
        auto applied=editor.clip;
        applied.pitch->edits.front().drift_correction=1.0;
        const auto committed=editor.shapeAt(editor.displayedShape(applied,*fixture),middle);
        check(preview < -1.0&&std::abs(preview-committed)<1e-6&&
              d.app.services().projects->state().revision==revision,
              "Pitch Drift macro preview and saved edit use the same DSP response without changing history");
        editor.driftStrength.setValue(0);
        check(editor.shapeAt(editor.displayedShape(editor.clip,*fixture),middle)==0.0,
              "Returning the macro to neutral restores its original display");
        editor.noteHandles.setToggleState(true,juce::dontSendNotification);editor.noteHandles.onClick();
        editor.driftHandle.beginGesture();editor.driftHandle.change(100);
        check(std::abs(editor.shapeAt(editor.displayedShape(editor.clip,*fixture),middle)-committed)<1e-6,
              "Drift handle shows the DSP response while dragging");
        editor.driftHandle.cancelGesture();
        check(editor.shapeAt(editor.displayedShape(editor.clip,*fixture),middle)==0.0,
              "Cancelling the Drift handle restores its previous curve");
        editor.noteHandles.setToggleState(false,juce::dontSendNotification);editor.noteHandles.onClick();
        fixture->frames=originalFrames;
        editor.displayShapes.clear();
        editor.driftStrength.setValue(75);
    }
    editor.correctionCancel.onClick();
    check(editor.correctionGroups.size()==2&&editor.correctionApply.isVisible()&&editor.correctionApply.isEnabled()&&editor.canvas.isEnabled()&&
        editor.selection.size()==2&&std::abs(editor.displayedShift(editor.clip,note,0)-.35)<1e-9&&
        pitchPreferences.trackCorrections.at(editor.keyFor(editor.clip.track)).center==70&&
        d.app.services().projects->state().revision==revision,
        "Cancelling Correct Pitch preserves selection and history");
    editor.centerStrength.change(90);editor.driftStrength.change(35);
    editor.toggleSelection(bounds[1].first);editor.updateSelectedControls();
    check(editor.centerStrength.value()==0&&editor.driftStrength.value()==0&&editor.centerStrength.isEnabled(),
        "A different selection resets both strength controls");
    editor.toggleSelection(bounds[1].first);editor.updateSelectedControls();
    editor.clearSelection();
    editor.clip.pitch->edits={{note.begin,note.end,note.midi_pitch,0.35,.38,-.20,.70}};
    editor.selection={bounds[0].first,bounds[1].first};editor.updateSelectedControls();
    check(editor.centerStrength.value()==70&&editor.driftStrength.value()==38&&
        !editor.correctionStrength().center&&!editor.correctionStrength().drift&&
        std::abs(editor.displayedShift(editor.clip,note,0)-.15)<1e-9,
        "A mixed selection recalls only applied values and leaves both notes untouched until an adjustment");
    editor.noteHandles.setToggleState(true,juce::dontSendNotification);editor.noteHandles.onClick();
    check(editor.noteHandles.isEnabled()&&editor.fineHandle.isVisible()&&editor.driftHandle.isVisible()&&
        editor.vibratoHandle.value()==100&&editor.leftSlopeHandle.value()==0&&editor.rightSlopeHandle.value()==0,
        "Selected notes offer the five contextual intonation controls with neutral defaults");
    check(editor.formantHandle.isVisible()&&editor.levelHandle.isVisible()&&editor.balanceHandle.isVisible()&&
          editor.breaths.isVisible()&&editor.breathLevelHandle.isVisible()&&editor.formantHandle.isEnabled()&&
          editor.levelHandle.isEnabled()&&editor.balanceHandle.isEnabled()&&!editor.breathLevelHandle.isEnabled()&&
          editor.formantHandle.getY()>editor.fineHandle.getBottom()&&editor.viewport.getY()>editor.formantHandle.getBottom(),
          "Tone controls use a separate compact row with independent breath selection");
    check(editor.formantHandle.value()==0&&editor.levelHandle.value()==0&&editor.balanceHandle.value()==0,
          "Unedited selected notes recall neutral tone controls");
    {
        const auto size=editor.getBounds();
        editor.setSize(1100,700);editor.resized();
        auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-mr-pitch-tone-preview.png").createOutputStream();
        check(stream&&stream->setPosition(0)&&stream->truncate().wasOk()&&
              juce::PNGImageFormat().writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds(),true,1.f,juce::SoftwareImageType{}),*stream),
              "MR Pitch Tone Handles GUI preview");
        editor.setBounds(size);editor.resized();
    }
    editor.vibratoHandle.beginGesture();editor.vibratoHandle.change(40);
    check(editor.displayedContour(editor.clip,note,0).modulation==.4&&d.app.services().projects->state().revision==revision,
        "The Vibrato dial updates the selected contour before any history command");
    editor.vibratoHandle.cancelGesture();
    check(editor.displayedContour(editor.clip,note,0)==mrs::PitchContour{},"Cancelling a handle gesture restores its original contour");
    {
        const auto start=note.begin+(note.end-note.begin)/5;
        const auto end=note.end-(note.end-note.begin)/5;
        const auto nominalCenter=editor.displayedShift(editor.clip,note,0);
        const auto bias=editor.shapeAt(editor.displayedShape(editor.clip,*fixture),start);
        editor.leftSlopeHandle.beginGesture();editor.leftSlopeHandle.change(.40);
        const auto* preview=editor.displayedShape(editor.clip,*fixture);
        const auto left=editor.shapeAt(preview,start);
        const auto right=editor.shapeAt(preview,end);
        auto applied=editor.clip;
        applied.pitch->edits.front().contour.left_slope=.40;
        const auto* after=editor.displayedShape(applied,*fixture);
        check(left>bias+.05&&right<bias-.05&&
              std::abs(editor.shapeAt(after,start)-left)<1e-6&&
              std::abs(editor.shapeAt(after,end)-right)<1e-6&&
              editor.displayedShift(editor.clip,note,0)==nominalCenter&&
              d.app.services().projects->state().revision==revision,
              "Slope preview compensates both edges identically to Apply without changing Pitch Center");
        editor.leftSlopeHandle.cancelGesture();
        check(std::abs(editor.shapeAt(editor.displayedShape(editor.clip,*fixture),start)-bias)<1e-6,
              "Slope cancellation restores the previous pitch curve");
    }
    const auto turn=[&](kit::MRKnob& knob){
        const auto pointer=[&](float x){
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),{x,6.f},
                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,
                &knob.slider,&knob.slider,juce::Time::getCurrentTime(),{6.f,6.f},juce::Time::getCurrentTime(),1,true);
        };
        knob.slider.mouseDown(pointer(6.f));
        for(int i=1;i<=20;++i)knob.slider.mouseDrag(pointer(6.f+static_cast<float>(i)));
        const auto value=knob.value();
        knob.cancelGesture();
        knob.slider.mouseUp(pointer(26.f));
        return value;
    };
    check(turn(editor.fineHandle)==editor.handleBaseline[0]+5,"Fine Pitch accumulates fractional pointer steps into a five-cent adjustment");
    check(std::abs(turn(editor.leftSlopeHandle)-.2)<1e-9&&std::abs(turn(editor.rightSlopeHandle)-.2)<1e-9,
        "Slope dials adjust by 20 cents across 20 pixels");
    check(editor.fineHandle.getX()>editor.correctionDividerX&&editor.fineHandle.getY()>editor.centerStrength.getBottom()&&
        editor.fineHandle.field.getWidth()<=42,"Note Handles use compact fields below Correct Pitch");
    editor.clearSelection();editor.updateSelectedControls();
    check(editor.noteHandles.isEnabled()&&editor.noteHandles.getToggleState()&&editor.fineHandle.isVisible()&&
        !editor.fineHandle.isEnabled(),"Note Handles stay open with disabled controls when the selection is cleared");
    check(!editor.formantHandle.isEnabled()&&!editor.levelHandle.isEnabled()&&!editor.balanceHandle.isEnabled(),
          "Tone controls cannot edit without a valid note selection");
    editor.selection={bounds[0].first,bounds[1].first};editor.updateSelectedControls();
    editor.noteHandles.setToggleState(false,juce::dontSendNotification);editor.noteHandles.onClick();
    editor.centerStrength.change(0);
    check(editor.correctionStrength().center==0.0,"Moving an existing correction to zero is an explicit reset");
    editor.cancelCorrection();
    check(editor.centerStrength.value()==70&&editor.driftStrength.value()==38,
        "Cancelling a draft restores the applied strengths");
    editor.clearSelection();
    editor.clip.pitch->edits.clear();
    editor.selection={bounds[0].first,bounds[1].first};editor.updateSelectedControls();
    editor.beginGesture(a);
    editor.dragGesture({a.x,a.y-editor.rowHeight*2.f},false);
    check(editor.dragging&&editor.gestureGroups.size()==2&&std::abs(editor.dragDelta-2.0)<1.0e-6,
        "MR Pitch group drag previews one relative interval");
    editor.cancelGesture();
    check(!editor.dragging&&editor.dragDelta==0.0&&d.app.services().projects->state().revision==revision,
        "MR Pitch cancelling group preview does not edit ProjectStore");
    const auto neutral=juce::Colour(0xff6d91ad);
    const auto blue=editor.intonationColour(editor.clip,note,60.0,neutral);
    const auto towardRed=editor.intonationColour(editor.clip,note,60.2,neutral);
    const auto red=editor.intonationColour(editor.clip,note,60.5,neutral);
    check(blue==juce::Colour(0xff32aaff)&&red==juce::Colour(0xffff3458)&&blue!=towardRed&&red!=towardRed&&
        editor.intonationColour(editor.clip,note,60.21,neutral)!=towardRed&&
        editor.intonationColour(editor.clip,note,59.8,neutral)==towardRed,
        "Correct Pitch maps symmetric center deviations to a smooth blue-to-red gradient");
    const auto originalSnap=d.view.pitchSnapToSemitone;
    d.view.pitchSnapToSemitone=true;
    editor.choosePitchTarget(PitchClipPanel::TargetMode::scale,10,0);
    editor.scaleWhiteKeys=true;
    check(!editor.gridKeyIsDark(63)&&editor.gridKeyIsDark(66),"Track view uses white rows for B-flat major tones");
    editor.scaleWhiteKeys=false;
    check(editor.gridKeyIsDark(63)&&editor.gridKeyIsDark(66),"The keyboard grid uses chromatic key colours");
    check(editor.targetPitch(editor.clip,note,63.0)==63&&editor.targetPitch(editor.clip,note,66.0)!=66&&
        editor.targetPitch(editor.clip,note,61.1)==62,"B-flat Major still selects the nearest scale tone");
    editor.beginGesture(a);
    editor.dragGesture({a.x,a.y-editor.rowHeight*1.1f},false);
    check(std::abs(editor.dragDelta-2.0)<1e-6,"Scale snap moves the selected group by one shared interval");
    editor.dragGesture({a.x,a.y-editor.rowHeight*1.1f},true);
    check(std::abs(editor.dragDelta-.11)<1e-5,"Shift temporarily overrides pitch snapping");
    editor.cancelGesture();d.view.pitchSnapToSemitone=originalSnap;
    const auto middle=editor.clip.start+(note.begin-editor.clip.source_offset)+(note.end-note.begin)/2;
    mrs::pitch::MidiReferenceNote midiGuide;
    midiGuide.begin_sample=middle-10;midiGuide.end_sample=middle+1;midiGuide.pitch=64;
    auto otherGuide=midiGuide;otherGuide.pitch=71;
    editor.midiNotes={midiGuide,otherGuide};editor.indexMidiTargets();
    editor.choosePitchTarget(PitchClipPanel::TargetMode::midi_reference,10,0);
    check(editor.targetPitch(editor.clip,note,60)==64&&!editor.targetPitch(neighbor,note,60)&&
        editor.intonationColour(neighbor,note,60,neutral)==neutral,
        "Correct Pitch follows the nearest simultaneous MIDI guide and leaves guide gaps neutral");
    auto midiGroups=editor.selectedGroups();editor.resolveCorrectionTargets(midiGroups);
    check(midiGroups.size()==2&&midiGroups[0].center_targets.at(0)==64&&midiGroups[1].center_targets.empty(),
        "A multi-clip correction resolves targets against each clip's project position");
    editor.midiNotes.clear();editor.indexMidiTargets();
    editor.choosePitchTarget(PitchClipPanel::TargetMode::chromatic,0,0);
    editor.clearSelection();
    int displayed=0;editor.visitDisplayedNotes([&](mrs::Tick,mrs::Tick,double,juce::Colour){++displayed;});
    check(displayed==3,"MR Pitch overview includes editable and read-only vocal notes");
    // A guide inside the displayed range participates; a guide outside it does not.
    const auto guideFirst=timeline.to_ticks(editor.displayStart);
    const auto guideLast=timeline.to_ticks(editor.displayEnd);
    mrs::pitch::MidiReferenceNote guide;guide.begin_tick=guideFirst;guide.end_tick=guideLast;guide.pitch=69;
    auto outside=guide;outside.begin_tick=guideLast;outside.end_tick=guideLast+mrs::ppq;
    editor.midiNotes={guide,outside};editor.midiVisible=true;
    displayed=0;editor.visitDisplayedNotes([&](mrs::Tick,mrs::Tick,double,juce::Colour){++displayed;});
    check(displayed==4,"MR Pitch overview includes only in-range visible MIDI references");
    editor.fitDisplayedMaterial();
    check(editor.overviewVisibleArea().getWidth()>0&&editor.overviewVisibleArea().getHeight()>0,
        "MR Pitch overview reflects fitted viewport");
    const auto fitted=viewport->getViewArea();
    editor.visitDisplayedNotes([&](mrs::Tick left,mrs::Tick right,double pitch,juce::Colour){
        const auto x0=PitchClipPanel::railWidth+static_cast<double>(left-guideFirst)/mrs::ppq*editor.beatWidth;
        const auto x1=PitchClipPanel::railWidth+static_cast<double>(right-guideFirst)/mrs::ppq*editor.beatWidth;
        const auto y=PitchClipPanel::rulerHeight+(editor.pitchMax-pitch+.5)*editor.rowHeight;
        check(x0>=fitted.getX()+PitchClipPanel::railWidth-2&&x1<=fitted.getRight()+2&&
            y>=fitted.getY()+PitchClipPanel::rulerHeight-2&&y<=fitted.getBottom()+2,
            "MR Pitch Auto-fit contains displayed vocal and MIDI notes");
    });
    editor.navigateOverview(editor.overviewArea().getCentreX());
    // Longer synthetic timeline with both scrollbars: the Overview frame
    // must depend on X only, and the two resize handles anchor opposite edges.
    editor.displayEnd=timeline.to_samples(guideFirst+32*mrs::ppq);
    editor.beatWidth=100.f;editor.rowHeight=24.f;editor.layoutCanvas();
    viewport->setViewPosition(300,70);
    const auto frame=editor.overviewVisibleArea();
    check(frame.getY()==editor.overviewArea().getY()&&frame.getHeight()==editor.overviewArea().getHeight(),
        "MR Pitch overview frame always fills overview height");
    viewport->setViewPosition(300,110);
    check(editor.overviewVisibleArea()==frame,"MR Pitch overview ignores vertical scroll");
    const auto pitchWheel=[&](int flags){
        const auto point=viewport->getViewArea().getCentre().toFloat();
        juce::MouseWheelDetails wheel{};wheel.deltaY=1.f;
        editor.canvas.mouseWheelMove(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
            point,juce::ModifierKeys(flags),1,0,0,0,0,&editor.canvas,&editor.canvas,
            juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,false),wheel);
    };
    pitchWheel(juce::ModifierKeys::ctrlModifier);
    check(editor.rowHeight>24.f&&editor.beatWidth==100.f,"Ctrl wheel vertical zoom");
    check(editor.overviewVisibleArea()==frame,"MR Pitch overview ignores vertical zoom");
    const auto zoomedRow=editor.rowHeight;
    pitchWheel(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier);
    check(editor.beatWidth>100.f&&editor.rowHeight==zoomedRow,"Ctrl Shift wheel horizontal zoom");
    const auto zoomedBeat=editor.beatWidth;
    pitchWheel(juce::ModifierKeys::altModifier);
    check(editor.rowHeight==zoomedRow&&editor.beatWidth==zoomedBeat,"Alt wheel must not zoom");
    viewport->setViewPosition(300,110);
    const auto yBefore=viewport->getViewPositionY();
    const auto windowBefore=editor.overviewWindow();
    const auto overviewEvent=[&](juce::Point<float> point){
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&editor.overview,&editor.overview,
            juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);
    };
    const auto dragOverview=[&](juce::Point<float> from,juce::Point<float> to){
        editor.overview.mouseDown(overviewEvent(from));
        editor.overview.mouseDrag(overviewEvent(to));
        editor.overview.mouseUp(overviewEvent(to));
    };
    const auto pixelsPerBeat=editor.overviewArea().getWidth()/static_cast<float>(windowBefore.total);
    auto handle=editor.overviewVisibleArea().getCentre();
    dragOverview(handle,{handle.x+2.f*pixelsPerBeat,handle.y+20.f});
    check(viewport->getViewPositionY()==yBefore&&std::abs(editor.overviewWindow().start-windowBefore.start-2.0)<.03,
        "MR Pitch overview move scrolls X only");
    auto windowAfter=editor.overviewWindow();
    const auto rowBefore=editor.rowHeight;
    auto selectionRect=editor.overviewVisibleArea();
    handle={selectionRect.getRight(),selectionRect.getCentreY()};
    dragOverview(handle,{handle.x-pixelsPerBeat,handle.y-15.f});
    auto resizedWindow=editor.overviewWindow();
    check(editor.rowHeight==rowBefore&&viewport->getViewPositionY()==yBefore&&
        std::abs(resizedWindow.start-windowAfter.start)<.03&&resizedWindow.end<windowAfter.end,
        "MR Pitch overview right handle zooms X and anchors left edge");
    windowAfter=resizedWindow;
    selectionRect=editor.overviewVisibleArea();
    handle={selectionRect.getX(),selectionRect.getCentreY()};
    dragOverview(handle,{handle.x+pixelsPerBeat,handle.y+15.f});
    resizedWindow=editor.overviewWindow();
    check(editor.rowHeight==rowBefore&&viewport->getViewPositionY()==yBefore&&
        std::abs(resizedWindow.end-windowAfter.end)<.03&&resizedWindow.start>windowAfter.start,
        "MR Pitch overview left handle zooms X and anchors right edge");
    check(d.app.engine()->state().sample==oldTransport&&d.app.services().projects->state().revision==revision,
        "MR Pitch overview and fit navigate without transport or project edits");
    editor.extraClips.clear();editor.enabledTracks.clear();editor.pinnedTracks.clear();
    editor.midiVisible=false;editor.midiNotes.clear();
    editor.analysis.reset();editor.clip=*clip;editor.trackView=true;
    editor.pitchMin=36;editor.pitchMax=84;editor.beatWidth=96.f;editor.rowHeight=24.f;editor.blobHeight=135.f;
    editor.projectionDirty=true;editor.updateProjection(d.app.stretch_status());editor.layoutCanvas();
    editor.toggleParameters();editor.liveAudition=true;
    viewport->setViewPosition(0,200);editor.rememberView();
    const auto savedCentre=editor.viewportPitchCentre();
    {
        PitchClipPanel reopened(d,clip->id);reopened.setSize(720,420);
        if(!reopened.liveAudition||!liveOnPress||!liveOnMove)
            throw std::runtime_error(std::string("Live Audition reopen/press/move: ")+
                (reopened.liveAudition?"PASS":"FAIL")+"/"+(liveOnPress?"PASS":"FAIL")+"/"+(liveOnMove?"PASS":"FAIL"));
        check(!reopened.parametersVisible&&!reopened.pitchCent.isVisible(),"MR Pitch restores hidden parameters");
        check(reopened.trackView&&reopened.beatWidth==96.f&&reopened.rowHeight==24.f&&reopened.blobHeight==135.f,
            "MR Pitch recreated editor restores project display mode and zoom");
        check(std::abs(reopened.viewportPitchCentre()-savedCentre)<.15,
            "MR Pitch recreated editor restores vertical pitch centre");
    }
    {
        // Paint projection fixture: no model inference, no playback substitution.
        mrs::Clip corrected=*clip;corrected.pitch=mrs::PitchInstance{};
        corrected.pitch->edits.push_back({0,64,60.0,1.0});corrected.source_offset=16;
        const mrs::audio::Waveform source(mrs::audio::sine_fixture(48000,1,512,220));
        const auto fallback=arrangeWaveformPreview(corrected,nullptr,&source,99.0,4.0,false);
        check(fallback.wave==&source&&fallback.pending&&fallback.pitchPending&&fallback.offset==16.0&&fallback.framesPerPixel==4.0,
            "MR Pitch pending PCM uses original waveform and source offset in Arrange");
        const auto ready=arrangeWaveformPreview(corrected,&source,&source,99.0,4.0,false);
        check(ready.wave==&source&&!ready.pending&&ready.offset==99.0,"MR Pitch prepared waveform takes precedence");
        corrected.pitch->edits.front()={0,64,60.0,0.0,0.0,0.0,.75};
        check(!arrangeWaveformPreview(corrected,nullptr,&source,99.0,4.0,false).pitchPending,
            "A recalled Center strength alone does not mark the waveform as awaiting PCM");
    }
    editor.updateSelectedControls();
    d.setSize(1600,1000);d.view.editorAttached=true;
    d.openPitchEditor(clip->id);
    check(d.clipEditorOpen(),"MR Pitch opens through the existing clip-editor workspace");
    auto* attached=d.dockedEditor.get();
    check(attached&&static_cast<bool>(attached->getProperties()["mrs-pitch-editor"]),"MR Pitch uses existing editor dock");
    d.resizeMixer(10000);
    check(d.arrangeArea.getHeight()==0&&d.mixerDivider.getY()==d.arrangeArea.getY()&&d.dockedEditor.get()==attached,"MR Pitch divider reaches top of Arrange");
    d.setSize(1600,800);
    check(d.arrangeArea.getHeight()==0&&d.dockedEditor.get()==attached,"MR Pitch full Arrange height clamps after window resize");
    d.resizeMixer(500);
    check(d.arrangeArea.getHeight()>0&&d.dockedEditor.get()==attached,"MR Pitch divider restores Arrange without replacing editor");
    d.toggleEditor();
    check(!d.clipEditorOpen(),"MR Pitch closes through the existing clip-editor workspace");
    d.openClipEditor(clip->id);
    check(d.dockedEditor&&static_cast<bool>(d.dockedEditor->getProperties()["mrs-pitch-editor"]),
        "MR Pitch mode restored through normal clip opening");
    d.openClipEditor(clip->id,false,true);
    check(d.dockedEditor&&!static_cast<bool>(d.dockedEditor->getProperties()["mrs-pitch-editor"]),
        "Explicit audio trim mode remains available");
}
#endif

void Desktop::syncMidiEditorTools(){
    if(standaloneLive)return;
    if(auto* midiEditor=dynamic_cast<MidiClipPanel*>(dockedEditor.get()))midiEditor->syncToolbarPreferences();
    for(const auto& window:windows)
        if(auto* midiEditor=dynamic_cast<MidiClipPanel*>(window->getContentComponent()))midiEditor->syncToolbarPreferences();
}
void Desktop::syncMidiEditorModes(){
    if(standaloneLive)return;
    if(dockedEditor&&dockedEditor->isVisible())
        if(auto* midiEditor=dynamic_cast<MidiClipPanel*>(dockedEditor.get()))midiEditor->restoreDrumMode();
    for(const auto& window:windows)if(window->isVisible())
        if(auto* midiEditor=dynamic_cast<MidiClipPanel*>(window->getContentComponent()))midiEditor->restoreDrumMode();
}
std::optional<mrs::Id> Desktop::activeMidiEditorTrack() const {
    if (dockedEditor && dockedEditor->isShowing())
        if (const auto* midiPanel = dynamic_cast<const MidiClipPanel*>(dockedEditor.get())) return midiPanel->roll.trackId();
    for (const auto& window : windows) if (window->isVisible())
        if (const auto* midiPanel = dynamic_cast<const MidiClipPanel*>(window->getContentComponent())) return midiPanel->roll.trackId();
    return {};
}
void Desktop::openMidiClip(mrs::Id id){openClipEditor(std::move(id));}
bool Desktop::clipEditorOpen() const{if(dockedEditor&&dockedClip&&dockedEditor->isVisible()&&!static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"]))return true;for(const auto& w:windows)if(w->isVisible()&&static_cast<bool>(w->getProperties()["mrs-midi-id"].isString())&&!w->getProperties()["mrs-midi-id"].toString().isEmpty())return true;return false;}
void Desktop::activateClip(mrs::Id id){arrangement->chords->clearSelection();arrangement->markers->clearSelection();selectedClip=id;selectedClips={id.value};const bool opened=clipEditorOpen();if(opened)openClipEditor(id);refresh();}
void Desktop::toggleEditor(){if(dockedEditor&&dockedClip&&static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"])) {setWorkspace(dockedEditor->isVisible()?mrs::desktop::Workspace::arrange:mrs::desktop::Workspace::edit);return;}if(clipEditorOpen()){if(dockedEditor)dockedEditor->setVisible(false);for(auto& w:windows)if(!w->getProperties()["mrs-midi-id"].toString().isEmpty())w->closeButtonPressed();setWorkspace(mrs::desktop::Workspace::arrange);}else openSelectedEditor();}
void Desktop::openClipEditor(mrs::Id id,bool focusMidi,bool forceAudio){
    arrangement->chords->clearSelection();arrangement->markers->clearSelection();
    const auto p=project();const auto clip=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});if(clip==p->clips.end())throw std::runtime_error("Select an audio or MIDI clip");selectedClip=id;selectedTrack=clip->track;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if(!standaloneLive&&!clip->midi){
        const auto projectKey=juce::String::fromUTF8(p->id.value.c_str()),clipKey=juce::String::fromUTF8(id.value.c_str());
        int mode{};
        if(const auto saved=view.pitchEditorViews.find(projectKey);saved!=view.pitchEditorViews.end())
            if(const auto item=saved->second.clips.find(clipKey);item!=saved->second.clips.end())mode=item->second.editorMode;
        if(forceAudio){view.pitchEditor(projectKey).clip(clipKey).editorMode=2;saveSettings();}
        else if(mode==1||(mode==0&&clip->pitch)){openPitchEditor(id);return;}
    }
#else
    (void)forceAudio;
#endif
    if(focusMidi&&clip->midi)selectedClips={id.value};
    const auto focus=[&](juce::Component* content){if(focusMidi)if(auto* midiPanel=dynamic_cast<MidiClipPanel*>(content))midiPanel->focusClip();};
    const auto create=[&]()->juce::Component*{return clip->midi?static_cast<juce::Component*>(new MidiClipPanel(*this,id)):static_cast<juce::Component*>(new AudioClipPanel(*this,id));};
    const bool fullscreenEditor=std::any_of(windows.begin(),windows.end(),[](const auto& w){return w->isVisible()&&w->isFullScreen()&&!w->getProperties()["mrs-midi-id"].toString().isEmpty();});
    if(view.editorAttached&&!fullscreenEditor){if(auto* midiPanel=dynamic_cast<MidiClipPanel*>(dockedEditor.get());midiPanel&&clip->midi)midiPanel->activate(id);else if(dockedClip!=id||!dockedEditor||static_cast<bool>(dockedEditor->getProperties()["mrs-pitch-editor"]))dockedEditor.reset(create());dockedClip=id;dockedEditor->getProperties().set("mrs-attached",true);addAndMakeVisible(dockedEditor.get());setWorkspace(mrs::desktop::Workspace::edit);focus(dockedEditor.get());return;}
    for(auto& w:windows)if(w->isVisible()&&!w->getProperties()["mrs-midi-id"].toString().isEmpty()){if(auto* midiPanel=dynamic_cast<MidiClipPanel*>(w->getContentComponent());midiPanel&&clip->midi)midiPanel->activate(id);else w->setContentOwned(create(),true);w->getProperties().set("mrs-midi-id",juce::String::fromUTF8(id.value.c_str()));w->getProperties().set("mrs-pitch-editor",false);w->setName(clip->midi?"Piano roll":"Audio editor");w->toFront(true);setWorkspace(mrs::desktop::Workspace::edit);focus(w->getContentComponent());return;}
    auto window=std::make_unique<EditorWindow>(clip->midi?"Piano roll":"Audio editor",create());window->setResizable(true,false);window->setResizeLimits(720,550,1800,1400);window->getProperties().set("mrs-midi-clip",true);window->getProperties().set("mrs-midi-id",juce::String::fromUTF8(id.value.c_str()));window->setOwner(*this);window->onClose=[this]{setWorkspace(mrs::desktop::Workspace::arrange);};auto* content=window->getContentComponent();windows.push_back(std::move(window));setWorkspace(mrs::desktop::Workspace::edit);focus(content);
}
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
void Desktop::openPitchEditor(mrs::Id id){
    if(standaloneLive)throw std::runtime_error("MR Pitch is available in MR Studio, not standalone MR Live");
    arrangement->chords->clearSelection();arrangement->markers->clearSelection();
    const auto p=project();
    const auto clip=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});
    if(clip==p->clips.end()||clip->midi)throw std::runtime_error("Select an audio clip for MR Pitch");
    selectedClip=id;selectedTrack=clip->track;
    auto& savedMode=view.pitchEditor(juce::String::fromUTF8(p->id.value.c_str())).clip(juce::String::fromUTF8(id.value.c_str())).editorMode;
    if(savedMode!=1){savedMode=1;saveSettings();}
    const auto create=[&]()->juce::Component*{return new PitchClipPanel(*this,id);};
    const bool fullscreenEditor=std::any_of(windows.begin(),windows.end(),[](const auto& w){
        return w->isVisible()&&w->isFullScreen()&&!w->getProperties()["mrs-midi-id"].toString().isEmpty();
    });
    if(view.editorAttached&&!fullscreenEditor){
        if(auto* existing=dynamic_cast<PitchClipPanel*>(dockedEditor.get());!existing||!existing->activatePitchClip(id))
            dockedEditor.reset(create());
        dockedClip=id;dockedEditor->getProperties().set("mrs-attached",true);
        addAndMakeVisible(dockedEditor.get());setWorkspace(mrs::desktop::Workspace::edit);dockedEditor->toFront(false);return;
    }
    for(auto& window:windows)if(window->isVisible()&&!window->getProperties()["mrs-midi-id"].toString().isEmpty()){
        if(auto* existing=dynamic_cast<PitchClipPanel*>(window->getContentComponent());existing&&existing->activatePitchClip(id)){
            window->getProperties().set("mrs-midi-id",juce::String::fromUTF8(id.value.c_str()));
            window->toFront(true);setWorkspace(mrs::desktop::Workspace::edit);return;
        }
        window->setContentOwned(create(),true);
        window->getProperties().set("mrs-midi-id",juce::String::fromUTF8(id.value.c_str()));
        window->getProperties().set("mrs-pitch-editor",true);
        window->setName("MR Pitch");
        window->toFront(true);setWorkspace(mrs::desktop::Workspace::edit);return;
    }
    auto window=std::make_unique<EditorWindow>("MR Pitch",create());
    window->setResizable(true,false);window->setResizeLimits(720,420,1800,1400);
    window->getProperties().set("mrs-midi-clip",true);
    window->getProperties().set("mrs-midi-id",juce::String::fromUTF8(id.value.c_str()));
    window->getProperties().set("mrs-pitch-editor",true);
    window->setOwner(*this);window->onClose=[this]{setWorkspace(mrs::desktop::Workspace::arrange);};
    windows.push_back(std::move(window));setWorkspace(mrs::desktop::Workspace::edit);
}
#endif

void Desktop::openSelectedEditor(){const auto p=project();if(!selectedClip){const auto head=app.engine()->state().sample;const mrs::Timeline time(p->time,p->sample_rate);for(const auto& c:p->clips)if((!selectedTrack||c.track==*selectedTrack)&&mrs::clip_start(c,time)<=head&&mrs::clip_end(c,time)>head){selectedClip=c.id;break;}}if(!selectedClip)throw std::runtime_error("Select an audio or MIDI clip, then press Edit");setWorkspace(mrs::desktop::Workspace::edit);openClipEditor(*selectedClip);}
void Desktop::attachClipEditor(juce::Component* content,mrs::Id id,bool attach,bool persist){
    view.editorAttached=attach;if(persist)saveSettings();
    if(attach){for(auto& w:windows)if(w->getContentComponent()==content){w->setContentNonOwned(content,false);w->clearContentComponent();w->setVisible(false);dockedEditor.reset(content);dockedClip=id;content->getProperties().set("mrs-attached",true);addAndMakeVisible(content);setWorkspace(mrs::desktop::Workspace::edit);return;}}
    else if(dockedEditor.get()==content){auto* editorContent=dockedEditor.release();dockedClip.reset();removeChildComponent(editorContent);editorContent->getProperties().set("mrs-attached",false);editorContent->setSize(1000,800);auto window=std::make_unique<EditorWindow>(editorContent->getName(),editorContent);window->setResizable(true,false);window->setResizeLimits(720,550,1800,1400);window->getProperties().set("mrs-midi-clip",true);window->getProperties().set("mrs-midi-id",juce::String::fromUTF8(id.value.c_str()));window->setOwner(*this);window->onClose=[this]{setWorkspace(mrs::desktop::Workspace::arrange);};windows.push_back(std::move(window));setWorkspace(mrs::desktop::Workspace::edit);}
}
}
