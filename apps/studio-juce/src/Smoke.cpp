#include "MeterTrack.h"
#include "MidiAutomationNames.h"
#include "GrooveBrowser.h"
#include "KeyTrack.h"
#include <mrs/wav_resample.hpp>
#include "MusicalGrid.h"
#include "PianoRoll.h"
#include "ArticulationEditor.h"
#include "ChordTrack.h"
#include "SectionTrack.h"
#include "TempoTrack.h"
#include "MarkerTrack.h"
#include "ControllerEditor.h"
#include "LastTouchedControl.h"
#include "ClipPluginAutomationPanel.h"
#include "../../../tests/audio_state_test_access.hpp"
#include "J1Smoke.h"
#include "PluginPreset.h"
#include "ProjectHome.h"
#include "WaveformView.h"
#include <windows.h>
#include <thread>
#include <chrono>
namespace ui {
namespace {
void referencePreview(juce::Component& component,const juce::String& name){
    for(float scale:{1.f,1.5f}){auto output=juce::File::getCurrentWorkingDirectory().getChildFile("juce-"+name+"-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();
        if(!output||!output->setPosition(0)||output->truncate().failed()||!juce::PNGImageFormat().writeImageToStream(component.createComponentSnapshot(component.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*output))throw std::runtime_error("reference preview export");}
}
}

void arrangeFinalGesturesSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    struct Clock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Arrange fixture",{}, {"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };
    Desktop d(true);d.app.new_project();const auto instrument=d.app.add_instrument_track("Gesture MIDI");const auto midi=d.app.create_midi_clip(instrument,0,4*mrs::ppq);
    d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);d.setSize(1200,700);d.setVisible(true);d.snap=false;
    auto& a=*d.arrangement;a.pixelsPerSecond=100.;
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&a,&a,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    std::array<float,256> out{};auto flush=[&]{d.app.engine()->process(nullptr,out.data(),128);};
    a.mouseDown(mouse({450,8},juce::ModifierKeys::leftButtonModifier));flush();const auto rulerSample=d.app.engine()->state().sample;check(rulerSample==a.seekSampleAt(450),"ruler click seeks");
    a.mouseDrag(mouse({480,8},juce::ModifierKeys::leftButtonModifier));flush();check(d.app.engine()->state().sample==a.seekSampleAt(480),"ruler drag seeks");
    const auto beforeBody=d.app.engine()->state().sample;a.mouseDrag(mouse({550,100},juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse({550,100},0));flush();check(d.app.engine()->state().sample==beforeBody,"ruler drag outside ruler does not seek");
    juce::Button* loopButton=nullptr;
    for(auto* child:d.getChildren())if(auto* button=dynamic_cast<juce::Button*>(child);button&&button->getTitle()=="Toggle loop")loopButton=button;
    check(loopButton!=nullptr,"Loop button is present");
    const int selectLoop=juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier;
    const mrs::LoopRange custom{a.sampleAt(435),a.sampleAt(585)};
    const auto loopRevision=d.app.services().projects->state().revision;
    a.mouseDown(mouse({585,8},selectLoop));a.mouseDrag(mouse({435,8},selectLoop));flush();
    check(a.selectingLoop()&&!d.app.engine()->state().loop&&d.app.engine()->state().sample==beforeBody,"Loop drag previews without changing transport or playhead");
    a.mouseUp(mouse({435,8},0));flush();d.refresh();
    check(d.app.engine()->state().loop==custom&&loopButton->getToggleState()&&d.app.services().projects->state().revision==loopRevision,"Reverse ruler drag applies loop without a project edit");
    referencePreview(a,"ruler-loop");
    a.mouseDown(mouse({470,8},selectLoop));a.mouseDrag(mouse({620,8},selectLoop));
    a.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));a.mouseUp(mouse({620,8},0));flush();
    check(d.app.engine()->state().loop==custom,"Escape leaves the previous loop active");
    a.mouseDown(mouse({470,8},selectLoop));a.mouseUp(mouse({470,8},0));flush();
    check(d.app.engine()->state().loop==custom,"Shift-click without a drag leaves the loop unchanged");
    d.action(36);flush();d.refresh();check(!d.app.engine()->state().loop&&!loopButton->getToggleState(),"Loop button disables custom range");
    d.action(36);flush();check(d.app.engine()->state().loop==custom,"Loop button restores custom range");
    d.app.seek(custom.end-64);d.app.play();flush();
    check(d.app.engine()->state().sample==custom.start+64,"Playback wraps at the selected boundary");
    d.app.pause();flush();d.action(36);flush();d.app.seek(beforeBody);flush();
    d.snap=true;
    const mrs::LoopRange snapped{a.sampleAt(436),a.sampleAt(584)};
    a.mouseDown(mouse({436,8},selectLoop));a.mouseDrag(mouse({584,8},selectLoop));a.mouseUp(mouse({584,8},0));flush();
    check(d.app.engine()->state().loop==snapped,"Ruler loop uses visible Snap grid");
    d.action(36);flush();d.snap=false;
    for(float y:{32.f,52.f,230.f}){a.mouseDown(mouse({750,y},juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse({750,y},0));flush();check(d.app.engine()->state().sample==beforeBody,"section/chord/empty body clicks do not seek");}
    auto stored=[&](mrs::Id id){const auto p=d.project();return *std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});};
    auto resize=[&](mrs::Id id,bool right,float shift,bool cancel=false){
        d.selectedClip=id;d.selectedClips={id.value};const auto c=stored(id);const auto r=a.clipRect(c);const juce::Point<float> point{right?r.getRight()-2:r.getX()+2,r.getCentreY()};
        check(a.edgeAt(c,point)==(right?1:-1),"audio/MIDI edge hit area");a.mouseMove(mouse(point,0));check(!(a.getMouseCursor()==juce::MouseCursor(juce::MouseCursor::NormalCursor)),"bracket hover replaces normal pointer");
        const auto revision=d.app.services().projects->state().revision;a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(point.translated(shift,0),juce::ModifierKeys::leftButtonModifier));check(d.app.services().projects->state().revision==revision,"edge drag is preview only");
        if(cancel)a.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));a.mouseUp(mouse(point.translated(shift,0),0));
    };
    const auto initial=stored(midi);resize(midi,true,900);if(stored(midi).midi->length<=initial.midi->length*2)throw std::runtime_error("MIDI resize length "+std::to_string(stored(midi).midi->length)+", initial "+std::to_string(initial.midi->length)+", message: "+d.message.toStdString());d.action(10);check(stored(midi)==initial,"one Undo restores MIDI edge trim");
    resize(midi,true,-50,true);check(stored(midi)==initial,"Escape cancels MIDI edge preview");
    d.app.move_clip(midi,instrument,mrs::Timeline(d.project()->time,48000).to_samples(4*mrs::ppq));d.refresh();resize(midi,false,-1000);
    check(stored(midi).midi->start==0&&stored(midi).midi->length==8*mrs::ppq,"MIDI left edge extends beyond source toward timeline zero");d.action(10);d.action(10);check(stored(midi)==initial,"MIDI left extension and move each have one Undo");
    d.selectedClip=midi;d.selectedClips={midi.value};d.app.seek(mrs::Timeline(d.project()->time,48000).to_samples(mrs::ppq));flush();d.action(24);const auto midiRight=*d.selectedClip;
    check(midiRight!=midi&&d.selectedClips==std::set<std::string>{midiRight.value},"MIDI split selects only right clip");d.action(10);
    d.app.demo();d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.refresh(true);a.pixelsPerSecond=8.;a.horizontal=0;const auto audio=d.project()->clips.front().id;const auto original=stored(audio);
    resize(audio,true,-40);check(stored(audio).length<original.length,"audio edge shortens");resize(audio,true,900);check(stored(audio)==original&&d.message.isEmpty(),"audio extension clamps to original source without error");
    resize(audio,false,32);check(stored(audio).source_offset>0,"audio left trim advances source offset");resize(audio,false,-900);check(stored(audio)==original,"audio left edge restores original source only");
    const auto other=d.app.add_instrument_track("Other selected");const auto otherClip=d.app.create_midi_clip(other,0);d.refresh(true);d.selectedClip=audio;d.selectedClips={audio.value,otherClip.value};
    const auto edge=a.clipRect(stored(audio)).getTopRight().translated(-2,30);a.mouseDown(mouse(edge,juce::ModifierKeys::leftButtonModifier));check(d.selectedClips==std::set<std::string>{audio.value,otherClip.value},"edge trim retains group selection");a.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    d.selectedClips={audio.value};d.selectedClip=audio;d.app.seek(48000);flush();d.action(24);const auto audioRight=*d.selectedClip;check(audioRight!=audio&&d.selectedClips==std::set<std::string>{audioRight.value},"audio split selects only right clip");
    const auto before=stored(audioRight);resize(audioRight,true,-24);const auto shortened=stored(audioRight);check(shortened.length<before.length,"split audio right trim");d.action(10);check(stored(audioRight)==before,"one Undo restores audio trim");d.action(11);check(stored(audioRight)==shortened,"Redo restores audio trim");
    const auto temp=juce::File::getSpecialLocation(juce::File::tempDirectory),folder=temp.getNonexistentChildFile("mrs-upd8-gestures","",false);const auto file=folder.getChildFile("Gestures.mrsproject");
    d.app.save_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.app.open_project(d.app.path());d.refresh(true);check(stored(audioRight)==shortened,"trim survives Save/Open");d.app.disconnect();d.app.new_project();
    check(folder.getParentDirectory()==temp&&folder.getFileName().startsWith("mrs-upd8-gestures"),"gesture cleanup scope");folder.deleteRecursively();
}
void trackFolderSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.disconnect();d.app.new_project();const auto a=d.app.add_audio_track("Kick"),b=d.app.add_audio_track("Snare"),c=d.app.add_instrument_track("Keys");
    const auto clip=d.app.create_midi_clip(c,0);d.refresh(true);d.setSize(1400,1100);d.setWorkspace(mrs::desktop::Workspace::mix);
    d.selectTrack(a,{});d.selectTrack(b,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier));check(d.folderSelection()==std::vector<mrs::Id>{a,b},"Ctrl selects folder members");
    d.selectTrack(b,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier));check(d.folderSelection()==std::vector<mrs::Id>{a}&&d.selectedTrack==a,"Ctrl deselect keeps focus on a selected track");d.selectTrack(b,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier));
    const auto id=d.app.create_track_folder("Drums",d.folderSelection());d.refresh();auto& view=*d.arrangement;
    // No manual resized(), message pump, extra action or forced refresh may be
    // needed after the click: setBounds with identical bounds does not relayout.
    const int folderHeight=d.trackLayout()&&d.trackLayout()->hasVariant(TrackHeaderLayout::Type::folder)?view.trackHeight:36;
    check(view.folderRows.size()==1&&view.trackY(0)==folderHeight&&view.rows[0]->getY()==folderHeight,"folder creation immediately lays out Arrange rows");
    check(d.mixerFolders.size()==1,"unlinked mixer folder exists");auto* channelBody=d.mixerFolders.front()->getParentComponent();const auto arrangeBounds=view.getBounds(),mixBounds=channelBody->getBounds();
    check(d.mixerFolders.size()==1&&d.mixerColumnCount==4&&d.mixerColumns[0]==1&&d.mixerColumns[1]==2,"unlinked folder is a compact mixer channel before its members");
    check(!d.mixerFolders[0]->gain.isEnabled()&&!d.mixerFolders[0]->pan.isEnabled()&&!d.mixerFolders[0]->findChildWithID("mixer-add-insert")->isVisible()&&!d.mixerFolders[0]->findChildWithID("mixer-sends")->isVisible(),"unlinked folder has no active audio, insert or send controls");
    const auto master=d.project()->master_gain;const auto revision=d.app.services().projects->state().revision;d.mixerFolders[0]->gain.commit(.2);check(d.project()->master_gain==master&&d.app.services().projects->state().revision==revision,"unlinked folder cannot edit Master gain");
    check(view.trackAt(static_cast<float>(view.headerHeight()+10))==-1,"folder header is not an audio destination");
    const auto p=d.project();const auto stored=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& item){return item.id==clip;});
    check(stored!=p->clips.end()&&view.trackAt(view.clipRect(*stored).getCentreY())==2,"folder layout keeps clip hit and target aligned");
    auto* header=view.rowsBody.findChildWithID("track-folder-"+juce::String(id.value));check(header&&!header->getBounds().isEmpty(),"folder header has immediate mouse bounds");
    const juce::Point<float> point{12,12};const auto now=juce::Time::getCurrentTime();
    header->mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,header,header,now,point,now,1,false));
    check(d.project()->folders.back().collapsed&&!view.rows[0]->isVisible()&&!view.rows[1]->isVisible()&&view.rows[2]->getY()==folderHeight,"mouse click collapses Arrange immediately");
    check(!d.mixer[0]->isVisible()&&!d.mixer[1]->isVisible()&&d.mixerColumnCount==2&&d.mixerColumns[2]==1,"Arrange collapse immediately hides Mixer members and closes gaps");
    check(view.getBounds()==arrangeBounds&&channelBody->getBounds()==mixBounds,"collapse does not depend on changing window bounds");
    check(view.trackAt(view.clipRect(*stored).getCentreY())==2,"collapsed lanes do not shift clip target to hidden track");
    d.action(10);check(!d.project()->folders.back().collapsed&&view.rows[0]->isVisible()&&d.mixer[0]->isVisible()&&d.mixerColumnCount==4,"Undo immediately restores both folder views");
    d.app.link_folder_bus(id,{},true);d.refresh();const auto linkedProject=d.project();const auto bus=*linkedProject->folders.back().bus;const auto busIndex=static_cast<std::size_t>(std::find_if(linkedProject->tracks.begin(),linkedProject->tracks.end(),[&](const auto& track){return track.id==bus;})-linkedProject->tracks.begin());
    check(d.mixerFolders.empty()&&d.mixer[busIndex]->folder==id&&d.mixerColumns[busIndex]==0&&d.mixerColumnCount==4,"linked Bus becomes the folder channel without a duplicate strip");
    // Arrange presents the linked folder as that Bus channel: one row at the
    // folder position, no slim header, and no Bus lane at the end of the list.
    {
        int folderRow=-1;for(std::size_t i=0;i<view.folderRows.size();++i)if(view.folderRows[i].folder.id==id){folderRow=static_cast<int>(i);break;}
        check(folderRow>=0,"linked folder keeps one presentation row");
        const auto& row=view.folderRows[static_cast<std::size_t>(folderRow)];
        check(row.channel==static_cast<int>(busIndex)&&row.height==view.trackHeight,"linked folder row is the Bus channel at track height");
        check(view.trackY(static_cast<int>(busIndex))==row.y,"Bus row sits at the folder position");
        check(view.rowsBody.findChildWithID("track-folder-"+juce::String(id.value))==nullptr,"linked folder has no separate slim header");
        auto* channelRow=dynamic_cast<Strip*>(view.rowsBody.findChildWithID("arrange-folder-"+juce::String(id.value)));
        check(channelRow!=nullptr&&channelRow->isVisible()&&channelRow->folder==id&&channelRow->target==std::optional<mrs::Id>{bus},"Arrange folder row is the Bus channel");
        auto* channelToggle=dynamic_cast<juce::TextButton*>(channelRow->findChildWithID("mixer-folder-toggle"));
        check(channelToggle!=nullptr&&channelToggle->isVisible(),"Arrange folder channel exposes collapse control");
        check(channelRow->gain.isVisible()&&channelRow->gain.isEnabled(),"Arrange folder channel keeps its Bus gain control");
        const auto laneY=static_cast<float>(view.headerHeight()+row.y+6)-view.vertical;
        check(view.trackAt(laneY)==static_cast<int>(busIndex),"folder lane is the Bus channel hit target");
        check(d.mixer[busIndex]->isVisible()&&d.mixer[busIndex]->folder==std::optional<mrs::Id>{id},"mixer folder binding unchanged");
    }
    const auto checkBusFx=[&]{
        const auto& strip=*d.mixer[busIndex];
        auto* insert=strip.findChildWithID("mixer-add-insert");
        auto* sends=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-sends"));
        auto* addSend=sends?sends->getViewedComponent()->findChildWithID("mixer-add-send"):nullptr;
        check(strip.gain.isEnabled()&&strip.pan.isEnabled()&&insert&&insert->isVisible()&&addSend&&addSend->isVisible()&&sends->isVisible()&&!sends->getBounds().isEmpty(),"Bus strip exposes inserts and sends");
    };
    checkBusFx();
    {
        auto& strip=*d.mixer[busIndex];
        auto* inserts=strip.findChildWithID("mixer-inserts");
        auto* sends=strip.findChildWithID("mixer-sends");
        for(const auto* controlId:{"mixer-folder-toggle","mixer-folder-menu"}){
            auto* button=strip.findChildWithID(controlId);
            check(button&&button->isVisible()&&!button->getBounds().intersects(inserts->getBounds())&&!button->getBounds().intersects(sends->getBounds()),"folder actions do not cover FX controls");
        }
        check(strip.isInterestedInDragSource({juce::String("vst3:0"),nullptr,{}})&&!strip.isInterestedInDragSource({juce::String("mrs-track:")+juce::String(a.value),nullptr,{}}),"linked folder accepts FX drops, not track reorder drops");
    }
    const auto capture=[&](const juce::String& state){for(float scale:{1.f,1.25f,1.5f,2.f}){const auto file=juce::File::getCurrentWorkingDirectory().getChildFile("juce-folder-mixer-"+state+"-"+juce::String(static_cast<int>(scale*100))+".png");auto output=file.createOutputStream();check(output&&output->setPosition(0)&&output->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(channelBody->createComponentSnapshot({0,0,d.mixerColumnCount*88,channelBody->getHeight()},true,scale,juce::SoftwareImageType{}),*output),"folder mixer DPI preview export");}};
    capture("expanded");
    d.mixer[busIndex]->gain.commit(.7);check(std::abs(d.project()->tracks[busIndex].mix.gain-std::pow(10.f,(-60.f+72.f*.7f)/20.f))<.0001f&&d.project()->master_gain==master,"folder gain controls actual Bus only");
    const auto tracks=d.project()->tracks;const auto generation=d.app.insert_generation();
    auto toggle=dynamic_cast<juce::TextButton*>(d.mixer[busIndex]->findChildWithID("mixer-folder-toggle"));check(toggle!=nullptr,"linked folder has collapse control");toggle->onClick();
    check(d.mixer[busIndex]->isVisible()&&!d.mixer[0]->isVisible()&&!view.rows[0]->isVisible()&&d.mixerColumnCount==2,"Mixer collapse immediately updates Arrange and keeps Bus controls");
    check(d.project()->tracks==tracks&&d.app.insert_generation()==generation,"visual collapse preserves routing and DSP owners");capture("collapsed");
    {   // Collapsed folder shows its members compressed inside the folder lane.
        int folderRow=-1;for(std::size_t i=0;i<view.folderRows.size();++i)if(view.folderRows[i].folder.id==id){folderRow=static_cast<int>(i);break;}
        check(folderRow>=0&&!view.folderMembers[static_cast<std::size_t>(folderRow)].empty(),"collapsed folder keeps member tracks for the aggregate preview");
        check(view.rows[busIndex]->isVisible(),"collapsed folder keeps its channel row visible");
        check(!view.rows[0]->isVisible()&&!view.rows[1]->isVisible(),"collapsed folder hides the expanded member rows");
        auto snapshot=view.createComponentSnapshot(view.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
        auto output=juce::File::getCurrentWorkingDirectory().getChildFile("arrange-folder-collapsed.png").createOutputStream();
        check(output!=nullptr&&output->setPosition(0)&&output->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(snapshot,*output),"collapsed folder arrange preview export");
    }
    d.setWorkspace(mrs::desktop::Workspace::arrange);d.setWorkspace(mrs::desktop::Workspace::mix);check(d.mixerColumnCount==2&&!d.mixer[0]->isVisible(),"workspace switch retains shared collapse state");
    toggle=dynamic_cast<juce::TextButton*>(d.mixer[busIndex]->findChildWithID("mixer-folder-toggle"));toggle->onClick();
    mrs::Folder nested;nested.id=mrs::new_id();nested.name="Snares";nested.parent=id;d.app.services().projects->execute(mrs::CreateTrackFolder{nested,{b}});d.refresh();
    check(d.mixerFolders.size()==1&&d.mixerFolders[0]->folder==nested.id,"nested folder gets a channel inside its parent");
    auto nestedToggle=dynamic_cast<juce::TextButton*>(d.mixerFolders[0]->findChildWithID("mixer-folder-toggle"));nestedToggle->onClick();
    check(!d.mixer[1]->isVisible()&&d.mixer[0]->isVisible()&&!view.rows[1]->isVisible(),"nested collapse hides only its own members in both views");
    toggle->onClick();check(d.mixerFolders.empty()&&!d.mixer[0]->isVisible()&&d.mixer[busIndex]->isVisible(),"parent collapse hides nested folder channel and keeps its own Bus");
    toggle->onClick();check(d.mixerFolders.size()==1&&!d.mixer[1]->isVisible()&&d.mixer[0]->isVisible(),"parent expand preserves nested collapsed state");
    d.app.remove_track_folder(nested.id);d.app.remove_track_folder(id);d.refresh();check(view.folderRows.empty()&&view.rows[0]->getY()==0&&d.project()->tracks.size()==4&&d.mixerFolders.empty()&&d.mixerColumnCount==4&&!d.mixer[busIndex]->folder&&d.mixer[busIndex]->findChildWithID("mixer-add-insert")->isVisible(),"dissolve restores ordinary channels without losing Bus or tracks");
    const auto beforeDelete=*d.project();
    d.selectTrack(a,{});d.selectTrack(b,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier));
    d.action(23);check(d.project()->tracks.size()==2&&d.selectedTracks.empty()&&!d.selectedTrack,"Delete action removes all Ctrl-selected channels");
    d.action(10);check(*d.project()==beforeDelete,"One Undo restores the complete track selection and routing");
    d.action(11);check(d.project()->tracks.size()==2,"One Redo deletes the same channels");d.action(10);
    d.selectTrack(a,{});d.selectTrack(bus,juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
    d.action(23);check(d.project()->tracks.empty()&&d.project()->clips.empty(),"Shift range deletion includes MIDI clips and buses");
    d.action(10);check(*d.project()==beforeDelete,"Undo all-channel deletion restores stable clip and channel IDs");

    checkBusFx(); // Standalone Bus uses the same controls.
    const auto fxFolder=d.app.create_track_folder("FX group",{a,b});
    d.app.link_folder_bus(fxFolder,bus);d.refresh();checkBusFx();
    const mrs::NativeInsert effect{mrs::new_id(),mrs::InsertKind::gain};
    d.applyChain(bus,{effect});
    d.run([&]{d.applySendChoice(bus,{},1,{});});
    const auto afterFx=d.project();const auto& busTrack=afterFx->tracks[busIndex];
    check(busTrack.id==bus&&busTrack.inserts.size()==1&&busTrack.inserts.front().id==effect.id&&busTrack.sends.size()==1&&afterFx->tracks.back().id==busTrack.sends.front().bus&&afterFx->tracks.back().fx_channel,"insert and send edit the linked Bus");
    const auto checkFxRows=[&]{
        const auto& strip=*d.mixer[busIndex];
        auto* inserts=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-inserts"));
        auto* sends=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-sends"));
        check(inserts&&inserts->getViewedComponent()->findChildWithID("mixer-insert:"+juce::String(effect.id.value))&&sends&&sends->getViewedComponent()->findChildWithID("mixer-send:"+juce::String(busTrack.sends.front().bus.value)),"Bus strip displays the actual insert and send");
    };
    checkFxRows();
    d.app.link_folder_bus(fxFolder,{});d.refresh();
    check(!d.mixer[busIndex]->folder&&d.project()->tracks[busIndex]==busTrack,"detach keeps Bus FX and sends intact");
    checkBusFx();checkFxRows();
    {   // Detaching the Bus restores the ordinary Folder header, using the active layout.
        int folderRow=-1;for(std::size_t i=0;i<view.folderRows.size();++i)if(view.folderRows[i].folder.id==fxFolder){folderRow=static_cast<int>(i);break;}
        const int expectedFolderHeight=d.trackLayout()&&d.trackLayout()->hasVariant(TrackHeaderLayout::Type::folder)?view.trackHeight:36;
        check(folderRow>=0&&view.folderRows[static_cast<std::size_t>(folderRow)].channel==-1&&view.folderRows[static_cast<std::size_t>(folderRow)].height==expectedFolderHeight,"detached folder restores ordinary header at active layout height");
        check(view.rowsBody.findChildWithID("track-folder-"+juce::String(fxFolder.value))!=nullptr,"detached folder has its own header component");
    }
    // Channel inspector: Bus settings stay editable without the mixer dock.
    {
        d.selectTrack(bus,{});d.inspectorVisible=true;d.resized();d.refresh();
        check(d.inspectorPanelVisible()&&d.inspectorPanelChannel()==std::optional<mrs::Id>{bus},"inspector shows the selected Bus");
        auto* inspectorPanel=d.findChildWithID("channel-inspector");check(inspectorPanel!=nullptr,"inspector component present");
        check(inspectorPanel->getRight()<=d.arrangeArea.getX()&&inspectorPanel->getX()>0&&!inspectorPanel->getBounds().intersects(d.browser->getBounds()),"inspector docks to the left of the Arrange channels");
        {   // The toggle is the small "i" in the bottom-left corner, clear of the CPU readouts.
            juce::TextButton* toggleButton=nullptr;
            for(auto* child:d.getChildren())if(auto* candidate=dynamic_cast<juce::TextButton*>(child);candidate&&candidate->getButtonText()=="i")toggleButton=candidate;
            check(toggleButton!=nullptr&&toggleButton->getWidth()<=28&&toggleButton->getWidth()>=20&&toggleButton->getX()<=16,"inspector toggle is the small left-corner button");
            check(!toggleButton->getBounds().intersects(d.cpuReadout.getBounds())&&!toggleButton->getBounds().intersects(d.audioCpuBar.getBounds()),"CPU readouts stay clear of the inspector toggle");
        }
        auto* gain=dynamic_cast<Handle*>(inspectorPanel->findChildWithID("inspector-gain"));check(gain!=nullptr,"inspector gain control exists");
        for(int i=0;i<inspectorPanel->getNumChildComponents();++i){auto* child=inspectorPanel->getChildComponent(i);check(!child->isVisible()||inspectorPanel->getLocalBounds().contains(child->getBounds()),"inspector controls stay inside the dock");}
        const auto masterBefore=d.project()->master_gain;
        gain->commit(.7);check(std::abs(d.project()->tracks[busIndex].mix.gain-std::pow(10.f,(-60.f+72.f*.7f)/20.f))<.0001f&&d.project()->master_gain==masterBefore,"inspector gain edits only the Bus");
        auto* insertViewport=dynamic_cast<juce::Viewport*>(inspectorPanel->findChildWithID("inspector-inserts"));
        check(insertViewport&&insertViewport->isVisible()&&insertViewport->getViewedComponent()->findChildWithID("inspector-insert:"+juce::String(effect.id.value))!=nullptr,"inspector lists the Bus insert");
        // Keep the same selected channel while editing its insert chain.
        const mrs::NativeInsert extra{mrs::new_id(),mrs::InsertKind::gain};
        const auto extraId="inspector-insert:"+juce::String(extra.id.value);
        const auto hasExtra=[&]{return insertViewport->getViewedComponent()->findChildWithID(extraId)!=nullptr;};
        d.applyChain(bus,{effect,extra});
        check(d.inspectorPanelChannel()==std::optional<mrs::Id>{bus}&&hasExtra(),"inspector immediately lists newly added insert on unchanged channel");
        d.action(10);check(!hasExtra(),"inspector removes insert immediately on Undo");
        d.action(11);check(hasExtra(),"inspector restores insert immediately on Redo");
        d.applyChain(bus,{effect});check(!hasExtra(),"inspector immediately lists removal on unchanged channel");
        auto* sendViewport=dynamic_cast<juce::Viewport*>(inspectorPanel->findChildWithID("inspector-sends"));
        check(sendViewport&&sendViewport->isVisible()&&sendViewport->getViewedComponent()->findChildWithID("inspector-send:"+juce::String(busTrack.sends.front().bus.value))!=nullptr,"inspector lists the Bus send");
        check(inspectorPanel->findChildWithID("inspector-add-insert")->isVisible()&&inspectorPanel->findChildWithID("inspector-add-send")->isVisible(),"inspector can add an insert and a send");
        {
            auto desktopShot=d.createComponentSnapshot(d.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
            auto shotOutput=juce::File::getCurrentWorkingDirectory().getChildFile("channel-inspector.png").createOutputStream();
            check(shotOutput&&shotOutput->setPosition(0)&&shotOutput->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(desktopShot,*shotOutput),"inspector desktop preview export");
        }
        d.selectedFolder=fxFolder;d.selectedTrack.reset();d.refresh();
        check(d.inspectorPanelFolder()==std::optional<mrs::Id>{fxFolder}&&!d.inspectorPanelChannel(),"inspector follows a folder without Bus");
        check(inspectorPanel->findChildWithID("inspector-link-bus")->isVisible()&&!inspectorPanel->findChildWithID("inspector-gain")->isVisible(),"folder without Bus shows the link action instead of channel controls");
        const auto wideArrange=d.arrangeArea.getWidth();
        d.toggleInspector();check(!d.inspectorPanelVisible()&&d.arrangeArea.getWidth()>wideArrange,"inspector toggle returns the width to Arrange");
        d.toggleInspector();d.refresh();
        check(ViewSettings::decode(d.view.encode()).channelInspector&&d.inspectorPanelVisible(),"inspector dock state survives view settings");
        auto desktopShot=d.createComponentSnapshot(d.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
        auto shotOutput=juce::File::getCurrentWorkingDirectory().getChildFile("channel-inspector-folder.png").createOutputStream();
        check(shotOutput&&shotOutput->setPosition(0)&&shotOutput->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(desktopShot,*shotOutput),"folder inspector preview export");
    }
    // Collapsed folder paints its members' clips as compressed bands.
    {
        d.app.new_project();d.refresh(true);
        d.setSize(1400,1100);d.resized();
        const auto instrument=d.app.add_instrument_track("Keys");d.app.create_midi_clip(instrument,0);d.refresh(true);
        const auto band=d.app.create_track_folder("Band",{instrument});d.app.link_folder_bus(band,{},true);
        d.run([&]{d.app.update_track_folder(band,"Band",true);});d.refresh(true);
        int folderRow=-1;for(std::size_t i=0;i<view.folderRows.size();++i)if(view.folderRows[i].folder.id==band){folderRow=static_cast<int>(i);break;}
        check(folderRow>=0,"collapsed instrument folder keeps a row for the aggregate preview");
        const auto& row=view.folderRows[static_cast<std::size_t>(folderRow)];
        const auto& members=view.folderMembers[static_cast<std::size_t>(folderRow)];
        check(!members.empty()&&row.height==view.trackHeight,"collapsed folder knows its member tracks");
        const auto p2=d.project();const auto& memberTrack=p2->tracks[members.front()];
        auto memberClip=std::find_if(p2->clips.begin(),p2->clips.end(),[&](const auto& c){return c.track==memberTrack.id;});
        check(memberClip!=p2->clips.end(),"member clip exists for the compressed band");
        const auto laneTop=view.headerHeight()+row.y-static_cast<int>(view.vertical);
        const auto clipArea=view.clipRect(*memberClip);
        const auto image=view.createComponentSnapshot(view.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
        const int sampleX=juce::jlimit(view.left+2,view.getWidth()-70,juce::roundToInt(clipArea.getCentreX()));
        const auto bandPixel=image.getPixelAt(sampleX,laneTop+4);
        check(bandPixel!=juce::Colour(arrangementCanvas),"collapsed folder paints the member clip band");
        auto bandOutput=juce::File::getCurrentWorkingDirectory().getChildFile("arrange-folder-band.png").createOutputStream();
        check(bandOutput&&bandOutput->setPosition(0)&&bandOutput->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(image,*bandOutput),"collapsed band preview export");
    }
    {
        d.app.new_project();d.setWorkspace(mrs::desktop::Workspace::arrange);
        d.setSize(1400,1100);d.snap=false;
        const auto closedTrack=d.app.add_instrument_track("Closed A");
        const auto secondClosedTrack=d.app.add_instrument_track("Closed B");
        const auto openTrack=d.app.add_instrument_track("Open member");
        const auto outsideTrack=d.app.add_instrument_track("Outside");
        const auto firstFolder=d.app.create_track_folder("First collapsed",{closedTrack});
        const auto secondFolder=d.app.create_track_folder("Second collapsed",{secondClosedTrack});
        d.app.create_track_folder("Expanded",{openTrack});
        d.app.update_track_folder(firstFolder,"First collapsed",true);
        d.app.update_track_folder(secondFolder,"Second collapsed",true);
        const std::array clipIds{
            d.app.create_midi_clip(closedTrack,0),d.app.create_midi_clip(secondClosedTrack,0),
            d.app.create_midi_clip(openTrack,0),d.app.create_midi_clip(outsideTrack,0)};
        d.refresh(true);
        view.horizontal=0;
        view.vertical=0;
        view.resized();
        const auto storedClip=[&](const mrs::Id& clipId) {
            const auto snapshot=d.project();
            return *std::find_if(snapshot->clips.begin(),snapshot->clips.end(),[&](const auto& item){return item.id==clipId;});
        };
        const auto mouse=[&](juce::Point<float> position,juce::Point<float> origin,int mods) {
            const auto eventTime=juce::Time::getCurrentTime();
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),position,juce::ModifierKeys(mods),
                1,0,0,0,0,&view,&view,eventTime,origin,eventTime,1,position!=origin);
        };
        constexpr auto button=juce::ModifierKeys::leftButtonModifier;
        const auto first=view.clipRect(storedClip(clipIds[0])).getCentre();
        const auto last=view.clipRect(storedClip(clipIds[3])).getCentre();
        check(view.clipAt(first)==clipIds[0]&&view.clipAt(last)==clipIds[3],
            "collapsed band shares clip hit testing with regular lanes");
        const auto move=[&](juce::Point<float> origin) {
            const auto destination=origin.translated(48.f,0.f);
            view.mouseDown(mouse(origin,origin,button));
            view.mouseDrag(mouse(destination,origin,button));
            view.mouseUp(mouse(destination,origin,0));
        };
        move(first);
        check(storedClip(clipIds[0]).midi->start>0&&storedClip(clipIds[0]).track==closedTrack
            &&storedClip(clipIds[1]).midi->start==0,"move one clip in a collapsed folder preserves its track");
        d.action(10);
        check(storedClip(clipIds[0]).midi->start==0,"Undo single collapsed clip move");

        const juce::Point<float> from{static_cast<float>(view.left+1),view.clipRect(storedClip(clipIds[0])).getY()-1};
        const auto to=last.translated(20.f,1.f);
        view.mouseDown(mouse(from,from,button));
        view.mouseDrag(mouse(to,from,button));
        view.mouseUp(mouse(to,from,0));
        check(d.selectedClips.size()==clipIds.size(),"one marquee selects collapsed folders, open folder and outside clip");
        for(const auto& clipId:clipIds)check(d.selectedClips.contains(clipId.value),"mixed marquee retains every clip id");
        move(first);
        const auto commonStart=storedClip(clipIds[0]).midi->start;
        const std::array trackIds{closedTrack,secondClosedTrack,openTrack,outsideTrack};
        check(commonStart>0,"mixed group moves from a collapsed clip");
        for(std::size_t k=0;k<clipIds.size();++k){
            const auto member=storedClip(clipIds[k]);
            check(member.track==trackIds[k]&&member.midi->start==commonStart,"group move retains tracks and distance");
        }
        d.action(10);
        for(const auto& clipId:clipIds)check(storedClip(clipId).midi->start==0,"one Undo restores the folder group");
        d.action(11);
        for(const auto& clipId:clipIds)check(storedClip(clipId).midi->start==commonStart,"one Redo moves the folder group");
        const juce::KeyPress muteKey('M',juce::ModifierKeys(juce::ModifierKeys::shiftModifier),0);
        d.activateClip(clipIds[0]);
        check(d.keyPressed(muteKey),"Shift+M mutes the selected clip");
        check(storedClip(clipIds[0]).muted&&!storedClip(clipIds[1]).muted,"Shortcut mutes only the focused clip");
        for(const auto& clipId:clipIds)d.selectedClips.insert(clipId.value);
        check(d.keyPressed(muteKey),"Shift+M mutes mixed selection");
        for(const auto& clipId:clipIds)check(storedClip(clipId).muted,"all selected clips are muted");
        check(d.keyPressed(muteKey),"Shift+M unmutes mixed selection");
        for(const auto& clipId:clipIds)check(!storedClip(clipId).muted,"all selected clips are unmuted");

        view.setSize(1000,520);
        view.trackHeight=360;
        view.resized();
        const auto zoomAt=[&](float y,float delta){
            const juce::Point<float> cursor{500.f,y};
            juce::MouseWheelDetails details{};
            details.deltaY=delta;
            view.mouseWheelMove(mouse(cursor,cursor,juce::ModifierKeys::ctrlModifier),details);
        };
        // Legacy folders are fixed-height; the typed design uses track height.
        // Scroll the second collapsed folder into view before generating a real
        // wheel event. Anchor its relative point, not a hardcoded pixel offset.
        const auto findSecondFolder=[&]() -> const Arrangement::FolderRow& {
            const auto found=std::find_if(view.folderRows.begin(),view.folderRows.end(),
                [&](const auto& row){return row.folder.id==secondFolder;});
            check(found!=view.folderRows.end()&&found->folder.collapsed&&found->channel==-1,
                "zoom fixture retains the ordinary collapsed folder");
            return *found;
        };
        const bool typedFolder=d.trackLayout()&&d.trackLayout()->hasVariant(TrackHeaderLayout::Type::folder);
        check(findSecondFolder().height==(typedFolder?360:36),"collapsed folder uses the active layout height");
        constexpr float folderFraction=.25f;
        const float folderAnchor=findSecondFolder().y+folderFraction*findSecondFolder().height;
        const float folderViewportY=juce::jmin(juce::jmin(80.f,folderAnchor*.5f),
            static_cast<float>(view.getHeight()-view.headerHeight()-2));
        check(folderViewportY>0.f,"folder zoom fixture is inside the visible viewport");
        view.vertical=folderAnchor-folderViewportY;
        view.resized();
        const float folderCursor=view.headerHeight()+folderViewportY;
        const auto checkFolderAnchor=[&](int expectedHeight){
            const auto& row=findSecondFolder();
            check(view.trackHeight==expectedHeight&&row.height==(typedFolder?expectedHeight:36),
                "folder geometry follows zoom and active layout");
            check(std::abs(view.headerHeight()+row.y+folderFraction*row.height-view.vertical-folderCursor)<.01f,
                "vertical zoom keeps the same relative point of the collapsed folder under the cursor");
        };
        zoomAt(folderCursor,-1.f);
        checkFolderAnchor(264);
        zoomAt(folderCursor,1.f);
        checkFolderAnchor(360);

        view.wheel(-100.f,{},500.f,400.f);
        const float bottomY=static_cast<float>(view.headerHeight()+view.contentHeight)-view.vertical;
        check(std::abs(bottomY-view.getHeight())<.01f,"scroll to the end of the track list");
        // The last lane is a regular track. Choose an interior point that is
        // visible in both fixed and dynamic folder layouts.
        const float trackCursor=static_cast<float>(view.getHeight())-
            juce::jmin(180.f,static_cast<float>(view.getHeight()-view.headerHeight())*.5f);
        const int anchorTrack=view.trackAt(trackCursor);
        check(anchorTrack>=0&&anchorTrack<static_cast<int>(view.rows.size()),"zoom cursor is on a regular track");
        const float trackFraction=(trackCursor-view.headerHeight()+view.vertical-view.trackY(anchorTrack))/view.trackHeight;
        zoomAt(trackCursor,-1.f);
        const float newCursor=view.headerHeight()+view.trackY(anchorTrack)+trackFraction*view.trackHeight-view.vertical;
        check(std::abs(newCursor-trackCursor)<.01f&&view.trackAt(trackCursor)==anchorTrack,
            "vertical zoom keeps the same point in the track under the cursor");
        check(view.headerHeight()+view.contentHeight-view.vertical<view.getHeight()-20,
            "zooming out at the bottom leaves space after the last track");
        const float zoomScroll=view.vertical;
        view.wheel(.25f,{},500.f,400.f);
        check(std::abs(view.vertical-(zoomScroll-32.f))<.01f,"scrolling up from zoom preserves a continuous offset");
    }
}
void clipFadeSmoke(){
    const auto check=[](bool pass,const char* message){if(!pass)throw std::runtime_error(message);};
    Desktop d(true);
    d.app.disconnect();
    d.app.demo();
    d.setSize(1400,800);
    d.setWorkspace(mrs::desktop::Workspace::arrange);
    d.refresh(true);
    auto& view=*d.arrangement;
    view.pixelsPerSecond=18.;
    const auto stored=[&]{return d.project()->clips.front();};
    const auto original=stored();
    const auto rect=view.clipRect(original);
    check(rect.getWidth()>300.f&&rect.getRight()<view.getWidth(),"visible audio fade fixture");
    const auto mouse=[&](juce::Point<float> position,juce::Point<float> origin,int modifiers){
        const auto time=juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),position,juce::ModifierKeys(modifiers),
            1,0,0,0,0,&view,&view,time,origin,time,1,position!=origin);
    };
    constexpr auto down=juce::ModifierKeys::leftButtonModifier;
    for(const bool right:{false,true}){
        const auto edge=right?rect.getRight():rect.getX();
        const auto direction=right?-1.f:1.f;
        const juce::Point<float> start{edge+direction*6.f,rect.getY()+26.f},end{edge+direction*120.f,start.y};
        view.mouseDown(mouse(start,start,down));
        view.mouseDrag(mouse(end,start,down));
        view.mouseUp(mouse(end,start,0));
    }
    const auto sine=stored();
    check(sine.fade_in>0&&sine.fade_out>0&&sine.fade_curves==(mrs::FadeCurves{100,100}),"new fades use sine at both edges");
    const auto width=static_cast<float>(static_cast<double>(sine.fade_in)/sine.length*rect.getWidth());
    const juce::Point<float> knob{rect.getX()+width*.5f,rect.getBottom()-2.f-(rect.getHeight()-28.f)*.70710678f};
    const auto target=knob.translated(0.f,25.f);
    view.mouseDown(mouse(knob,knob,down));
    view.mouseDrag(mouse(target,knob,down));
    check(stored()==sine,"curve drag previews without history");
    view.mouseUp(mouse(target,knob,0));
    const auto changed=stored();
    check(changed.fade_curves.in<sine.fade_curves.in&&changed.fade_curves.out==sine.fade_curves.out&&
          changed.fade_in==sine.fade_in&&changed.fade_out==sine.fade_out,"curve drag leaves durations and other edge intact");
    d.action(10);check(stored()==sine,"fade curve one-step Undo");
    d.action(11);check(stored()==changed,"fade curve Redo");

    std::vector<float> pcm(256,1.f);
    for(std::size_t i=0;i<pcm.size();i+=2)pcm[i]=-1.f;
    mrs::audio::Waveform peaks(mrs::audio::AudioData{48000,1,std::move(pcm)});
    mrs::Clip envelope;envelope.length=256;envelope.fade_in=128;envelope.fade_curves.in=100;
    const auto capture=[&](const mrs::Clip* faded){
        juce::Image picture(juce::Image::RGB,128,80,true,juce::SoftwareImageType{});
        juce::Graphics graphics(picture);graphics.fillAll(juce::Colours::black);graphics.setColour(juce::Colours::white);
        drawWaveform(graphics,peaks,{0,0,128,80},0.,2.,faded);
        return picture;
    };
    const auto raw=capture(nullptr),painted=capture(&envelope);
    check(raw.getPixelAt(16,10)==juce::Colours::white&&painted.getPixelAt(16,10)==juce::Colours::black&&
          painted.getPixelAt(96,10)==raw.getPixelAt(96,10),"waveform amplitude follows fade only in the affected span");
}
void arrangeAudioSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.disconnect();d.app.new_project();auto initial=d.project()->time;initial.tempos={{0,120}};initial.meters={{1,4,4}};d.app.set_time_map(initial);d.app.add_audio_track("Audio");d.refresh(true);d.setSize(1200,700);d.setVisible(true);
    auto& a=*d.arrangement;const mrs::Timeline time(d.project()->time,d.project()->sample_rate);
    for(double zoom:{30.,123.45,2400.})for(double scroll:{0.,37.25}){
        a.pixelsPerSecond=zoom;a.horizontal=scroll;const auto bar=time.to_samples(4*mrs::ppq);
        const int x=250+static_cast<int>(static_cast<double>(bar)/d.project()->sample_rate*zoom-scroll);
        d.snap=false;for(int dx:{-6,-3,0,3,6})check(a.seekSampleAt(static_cast<float>(x+dx))==bar,"Snap off retains six-pixel bar capture");
        d.snap=true;for(int dx:{-6,-3,0,3,6}){const auto target=time.to_ticks(a.seekSampleAt(static_cast<float>(x+dx)));check(a.snapTick(target)==target,"Smart ruler captures a displayed grid tick");}check(a.seekSampleAt(static_cast<float>(x))==bar,"Smart ruler bar pixel remains exact");
    }
    a.pixelsPerSecond=240.;a.horizontal=0;d.snap=false;
    check(a.seekSampleAt(279.5f)==5900,"Snap off exact off-grid sample instead of truncation to ticks");
    d.snap=true;check(a.seekSampleAt(279.5f)==6000,"Smart Snap chooses nearest visible division");
    auto map=d.project()->time;map.tempos={{0,120},{4*mrs::ppq,90}};map.meters={{1,4,4},{3,3,4}};d.app.set_time_map(map);
    const mrs::Timeline changed(map,d.project()->sample_rate);const auto tick=changed.to_ticks(mrs::MusicalPosition{4,1,0}),sample=changed.to_samples(tick);
    a.horizontal=777.25;const int pixel=250+static_cast<int>(static_cast<double>(sample)/d.project()->sample_rate*a.pixelsPerSecond-a.horizontal);
    d.snap=false;check(a.seekSampleAt(static_cast<float>(pixel-5))==sample&&a.seekSampleAt(static_cast<float>(pixel+5))==sample,"Snap off bar capture follows tempo and meter changes");
    d.snap=true;for(int dx:{-5,0,5}){const auto snapped=changed.to_ticks(a.seekSampleAt(static_cast<float>(pixel+dx)));check(a.snapTick(snapped)==snapped,"Smart ruler follows changed tempo and meter grid");}
    a.horizontal=0;a.resized();const auto image=a.createComponentSnapshot(a.getLocalBounds(),true,1.,juce::SoftwareImageType{});
    check(image.getPixelAt(250,5)==juce::Colours::white&&image.getPixelAt(250,48)==juce::Colours::white,"playhead spans ruler and chord track");
    check(a.getComponentAt(250,5)==&a&&a.getComponentAt(250,80)==a.chords.get()&&a.getComponentAt(250,24)==a.markers.get(),
        "extended playhead is transparent to ruler and editable chord lane");
    d.app.demo();d.selectedClip.reset();d.selectedClips.clear();d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);a.pixelsPerSecond=240.;a.horizontal=0;
    const auto source=d.project()->clips.front().source;
    for(int attempt=0;attempt<200&&!d.app.waveform(source);++attempt){std::this_thread::sleep_for(std::chrono::milliseconds(5));d.app.poll();}
    check(d.app.waveform(source)!=nullptr,"arrangement waveform prepared before visual check");
    const auto clip=a.clipRect(d.project()->clips.front());const auto translucent=a.createComponentSnapshot(a.getLocalBounds(),true,1.,juce::SoftwareImageType{});
    const auto fill=juce::Colour(arrangementCanvas).overlaidWith(juce::Colour(0xff294d7e).withAlpha(.50f));
    const auto actual=translucent.getPixelAt(static_cast<int>(clip.getX()+17),static_cast<int>(clip.getY()+21));
    if(std::abs(actual.getRed()-fill.getRed())>2||std::abs(actual.getGreen()-fill.getGreen())>2||std::abs(actual.getBlue()-fill.getBlue())>2)throw std::runtime_error("audio clip opacity: got "+actual.toString().toStdString()+", expected "+fill.toString().toStdString());
    for(float scale:{1.f,1.5f}){auto picture=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-arrange-upd8-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"arrangement preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(picture,*stream),"arrangement snapshot");}
    struct Preview final:juce::Component{
        mrs::audio::Waveform peaks;Preview():peaks(mrs::audio::AudioData{48000,1,[]{std::vector<float> s(512);for(int i=0;i<512;++i)s[i]=static_cast<float>(std::sin(i*.03)*(.2+i/700.));return s;}()}){}
        void paint(juce::Graphics& g)override{g.fillAll(juce::Colour(arrangementCanvas));g.setColour(juce::Colours::skyblue);drawWaveform(g,peaks,getLocalBounds().toFloat(),0,.5);}
    } preview;preview.setSize(1024,180);
    for(float scale:{1.f,1.5f}){auto picture=preview.createComponentSnapshot(preview.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-waveform-smooth-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"smooth waveform preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(picture,*stream),"smooth waveform snapshot");}
}
void clipAutomationSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Automation MIDI");
    const auto clip=d.app.create_midi_clip(track,0,4*mrs::ppq);
    const auto empty=d.app.create_midi_clip(track,5*mrs::ppq,4*mrs::ppq);
    d.app.set_midi_notes(clip,{{mrs::new_id(),0,mrs::ppq,60,90,0}});
    d.app.set_midi_events(clip,{{mrs::new_id(),0,2,0,11,12,32},{mrs::new_id(),3*mrs::ppq,2,0,11,123},
        {mrs::new_id(),0,2,0,64,127},{mrs::new_id(),2*mrs::ppq,2,0,64,0}});
    d.setWorkspace(mrs::desktop::Workspace::arrange);d.setSize(1200,700);d.setVisible(true);d.refresh(true);
    d.selectTrack(track,{});d.activateClip(clip);
    auto& a=*d.arrangement;a.pixelsPerSecond=120.;a.repaint();
    const auto before=*d.project();
    const auto& c=before.clips.front();
    const auto rect=a.clipRect(c);const auto badge=a.automationBadge(before,c,rect);
    check(!badge.isEmpty()&&badge.getY()==rect.getY()+22.f,"MIDI automation badge below title");
    check(midi_automation::menuLabel({2,0,1})==juce::String::fromUTF8("CC1 \xe2\x80\x94 Modulation / Ch 1")&&
          midi_automation::menuLabel({2,0,11}).startsWith("CC11 ")&&midi_automation::menuLabel({2,0,105})=="CC105 / Ch 1"&&
          midi_automation::menuLabel({5,0,0})=="Pitch Bend / Ch 1"&&!midi_automation::menuLabel({4,0,0}).contains("CC"),"CC menu numbering");
    const juce::Rectangle<int> valueArea{0,0,320,100};
    const auto valueBox=automationValueBox(valueArea,{120,60});
    juce::Image overlay(juce::Image::ARGB,320,100,true);
    {juce::Graphics graphics(overlay);drawAutomationValue(graphics,valueArea,{120,60},"99");}
    check(overlay.getPixelAt(valueBox.getX()+6,valueBox.getCentreY()).isTransparent(),"no panel behind automation values");
    check(valueBox.getCentreX()==120&&valueBox.getBottom()<56&&valueArea.contains(automationValueBox(valueArea,{1,2}))&&
          automationValueBox(valueArea,{1,2}).getY()>5,"point label sits above point or clears top edge");
    check(!a.automationBadge(before,before.clips.back(),a.clipRect(before.clips.back())).isEmpty(),"empty MIDI can arm a new controller");
    check(before.clips.back().id==empty,"fixture ordering");
    const auto mouse=[&](juce::Point<float> pt,int mods){
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(mods),1,0,0,0,0,&a,&a,juce::Time::getCurrentTime(),pt,juce::Time::getCurrentTime(),1,true);
    };
    a.mouseDown(mouse(badge.getCentre(),juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(badge.getCentre(),0));
    const auto shown=d.app.clip_automation_preferences().at(clip.value);
    check(shown.visible&&shown.selected==mrs::MidiAutomationKey{2,0,11},"badge click shows real first controller");
    check(*d.project()==before,"display does not modify MIDI source");
    {
        const auto area=rect.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);
        const auto first=juce::Point<float>(rect.getX(),area.getBottom()-12.f/127*area.getHeight());
        const auto last=juce::Point<float>(rect.getX()+rect.getWidth()*.75f,area.getBottom()-123.f/127*area.getHeight());
        constexpr auto ctrl=juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::ctrlModifier;
        a.mouseDown(mouse(first,ctrl));a.mouseUp(mouse(first,0));a.mouseDown(mouse(last,ctrl));a.mouseUp(mouse(last,0));
        check(a.selectedEnvelopePoints.size()==2,"Ctrl click selects two clip automation points");
        check(a.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)),"Backspace routed to envelope selection");
        check(d.project()->clips.front().midi->events.size()==2,"Backspace preserves other MIDI lane");
        check(d.app.undo()&&*d.project()==before,"undo selected automation deletion");d.refresh();
        std::vector<mrs::MidiChannelEvent> points{{mrs::new_id(),0,2,0,1,10},{mrs::new_id(),120,2,0,1,30},{mrs::new_id(),240,2,0,1,50},{mrs::new_id(),360,2,0,1,70},{mrs::new_id(),180,2,0,11,90}};
        const auto start=points.front(),other=points.back(),end=points[3];auto moved=start;moved.start=300;moved.data2=80;
        sweepMidiAutomation(points,start,moved,mrs::new_id());
        check(points.size()==4&&std::ranges::find(points,other)!=points.end()&&std::ranges::find(points,end)!=points.end(),"MIDI sweep removes only intervening lane points");
        check(std::ranges::any_of(points,[](const auto& e){return e.start==0&&e.data1==1&&e.bend==0;}),"MIDI sweep leaves straight origin");
        std::vector<mrs::TrackAutomationPoint> trackPoints{{0,.2f},{120,.3f},{240,.4f},{360,.7f},{480,.9f}};
        auto anchor=trackPoints[3],newPoint=anchor;newPoint.tick=60;newPoint.value=.4f;
        const auto at=sweepTrackAutomation(trackPoints,anchor,newPoint,true);
        check(trackPoints.size()==4&&trackPoints[at].tick==60&&trackPoints[at].control_x==.5f&&trackPoints.back().tick==480,"reverse sweep keeps outside and straight dB segment");
        std::vector<mrs::TrackAutomationPoint> groupTrack{{0,.2f},{120,.3f},{240,.4f},{360,.7f},{480,.9f}};
        const std::vector<mrs::TrackAutomationPoint> selectedTrack{groupTrack[0],groupTrack[2]};
        const auto groupTicks=placeTrackAutomationGroup(groupTrack,selectedTrack,mrs::TrackAutomationTarget::pan,0,60,.05,false);
        check(groupTicks==std::set<mrs::Tick>{60,300}&&groupTrack.size()==5&&std::ranges::find(groupTrack,120,&mrs::TrackAutomationPoint::tick)!=groupTrack.end(),"track group movement does not sweep intervening points");
        std::vector<mrs::MidiChannelEvent> groupMidi{{mrs::new_id(),100,2,0,1,20},{mrs::new_id(),150,2,0,1,40},{mrs::new_id(),200,2,0,1,60},{mrs::new_id(),200,2,0,11,91}};
        const auto unrelated=groupMidi.back();const std::vector<mrs::MidiChannelEvent> selectedMidi{groupMidi[0],groupMidi[2]};
        const auto movedIds=placeMidiAutomationGroup(groupMidi,selectedMidi,{2,0,1},0,1000,25,10,false);
        check(movedIds.size()==2&&groupMidi.size()==4&&std::ranges::find(groupMidi,unrelated)!=groupMidi.end(),"MIDI group preserves unrelated lanes");
        std::vector<mrs::MidiChannelEvent> copiedMidi;for(const auto& item:groupMidi)if(movedIds.contains(item.id.value))copiedMidi.push_back(item);
        const auto copiedIds=placeMidiAutomationGroup(groupMidi,copiedMidi,{2,0,1},0,1000,400,0,true);
        check(copiedIds.size()==2&&groupMidi.size()==6,"group duplicate retains originals");

    }
    {
        const auto area=rect.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);
        const auto& events=c.midi->events;const auto level=mrs::midi_automation_normalized_value(events[0],events[1],.5);
        const juce::Point<float> onLine(rect.getX()+rect.getWidth()*.375f,area.getBottom()-float(level)*area.getHeight());
        constexpr auto leftClick=juce::ModifierKeys::leftButtonModifier;
        const auto saved=d.snap;d.snap=false;
        a.mouseDown(mouse(onLine,leftClick));check(a.clipEnvelope&&a.clipEnvelope->created,"click the MIDI curve, not the clip");
        a.mouseUp(mouse(onLine,0));check(d.project()->clips.front().midi->events.size()==5,"add shared MIDI point");
        check(d.app.undo()&&*d.project()==before,"undo clip overlay point");d.refresh();
        const juce::Point<float> endPoint(rect.getX()+rect.getWidth()*.75f,area.getBottom()-123.f/127*area.getHeight());
        const auto movedPoint=endPoint.translated(-12,18);
        a.mouseDown(mouse(endPoint,leftClick));a.mouseDrag(mouse(movedPoint,leftClick));referencePreview(a,"clip-point-held");a.mouseUp(mouse(movedPoint,0));
        const auto edited=d.project()->clips.front().midi->events[1];
        check(edited.id==events[1].id&&edited.start<events[1].start&&edited.data2<events[1].data2,"move shared point in clip");
        check(d.app.undo()&&*d.project()==before,"undo clip point drag");d.refresh();
        const auto shifted=onLine.translated(-18,10);
        a.mouseDown(mouse(onLine,leftClick|juce::ModifierKeys::ctrlModifier));a.mouseDrag(mouse(shifted,leftClick));a.mouseUp(mouse(shifted,0));
        check(d.project()->clips.front().midi->events.front().control_x>0&&d.project()->clips.front().midi->events.size()==4,"clip bend edits same events");
        referencePreview(a,"clip-envelope-edit");
        check(d.app.undo()&&*d.project()==before,"undo clip bend");d.refresh();
        // The unoccupied upper half is a cut/range surface, but the curve and badges keep priority.
        const juce::Point<float> away(rect.getCentreX(),rect.getY()+10.f);
        a.mouseMove(mouse(away,0));check(a.getMouseCursor()==juce::MouseCursor::CrosshairCursor,"automation MIDI upper area has range cursor");
        a.mouseMove(mouse(onLine,0));check(a.getMouseCursor()==juce::MouseCursor::NormalCursor,"automation clip curve hover uses normal cursor");
        a.mouseDoubleClick(mouse(onLine,leftClick));check(*d.project()==before,"double-click on curve cannot split clip");
        a.mouseDoubleClick(mouse(badge.getCentre(),leftClick));check(*d.project()==before,"badge cannot split clip");
        a.mouseDoubleClick(mouse(away,leftClick));check(d.project()->clips.size()==3,"double-click free upper half splits automation MIDI");
        check(d.app.undo()&&*d.project()==before,"undo automation MIDI split");d.refresh();d.activateClip(clip);
        const auto bottom=juce::Point<float>(rect.getCentreX(),rect.getBottom()-5.f);
        const auto movedClip=bottom.translated(24,0);
        a.mouseDown(mouse(bottom,leftClick));a.mouseDrag(mouse(movedClip,leftClick));a.mouseUp(mouse(movedClip,0));
        check(!a.clipEnvelope&&d.project()->clips.front().midi->start>0&&d.project()->clips.front().midi->events==events,"off-curve lower drag moves clip");
        check(d.app.undo()&&*d.project()==before,"undo off-curve drag");d.refresh();d.activateClip(clip);
        d.knifeMode=true;a.mouseMove(mouse(onLine,0));check(a.getMouseCursor()==juce::MouseCursor::CrosshairCursor,"knife cursor still works");
        a.mouseDown(mouse(onLine,leftClick));a.mouseUp(mouse(onLine,0));d.knifeMode=false;
        check(!a.clipEnvelope&&d.project()->clips.size()==3,"knife takes priority over envelope");
        check(d.app.undo()&&*d.project()==before,"undo knife");d.snap=saved;d.refresh();d.activateClip(clip);
    }
    auto color=shown;color.selected=mrs::MidiAutomationKey{2,0,64};color.colors[*color.selected]=0xf04459;
    d.app.set_clip_automation_preferences(clip,color);d.refresh();
    referencePreview(a,"clip-automation");
    a.mouseDown(mouse(badge.getCentre(),juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(badge.getCentre(),0));
    const auto hidden=d.app.clip_automation_preferences().at(clip.value);
    check(!hidden.visible&&hidden.selected==color.selected&&hidden.color(*hidden.selected)==0xf04459,"hide retains lane and colors");
    check(*d.project()==before,"toggle does not edit MIDI");
    a.mouseMove(mouse({rect.getCentreX(),rect.getY()+10.f},0));check(a.getMouseCursor()==juce::MouseCursor::CrosshairCursor,"range cursor returns when automation is hidden");
    const auto* initial=d.project()->tracks.data();check(!initial->automation_expanded,"track starts collapsed");
    auto* toggle=dynamic_cast<juce::TextButton*>(a.rows.front()->findChildWithID("track-automation-toggle"));
    check(toggle&&toggle->isVisible(),"track header automation toggle");toggle->onClick();
    check(d.project()->tracks.front().automation_expanded&&a.automationRows.size()==2,"track expands Volume and Pan");
    const auto row=a.automationRows.front();const float y=float(a.headerHeight()+row.y-a.vertical);
    const juce::Point<float> pt(float(a.left+30),y+25);
    const juce::Point<float> laneHeader(42.f,y+14.f);
    juce::PopupMenu::dismissAllActiveMenus();
    a.mouseDown(mouse(laneHeader,juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(laneHeader,0));
    check(!juce::PopupMenu::dismissAllActiveMenus(),"left click header does not open menu");
    a.mouseDown(mouse(laneHeader,juce::ModifierKeys::rightButtonModifier));
    check(juce::PopupMenu::dismissAllActiveMenus(),"right click header opens menu");
    a.mouseUp(mouse(laneHeader,0));
    a.mouseDown(mouse(pt,juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(pt,0));
    check(d.project()->tracks.front().automation.size()==1&&d.project()->tracks.front().automation.front().points.size()==1,"arrangement point creates real lane");
    mrs::TrackAutomationLane volume;volume.points={{0,.25f},{mrs::ppq,1.f},{3*mrs::ppq,.5f}};volume.color=0x65cc9a;
    d.app.set_track_automation(track,volume);mrs::TrackAutomationLane pan;pan.target=mrs::TrackAutomationTarget::pan;pan.color=0xe6b37a;pan.points={{0,-.7f},{2*mrs::ppq,.8f}};d.app.set_track_automation(track,pan);d.refresh();
    const auto volumeRow=a.automationRows.front();
    {
        constexpr auto ctrl=juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::ctrlModifier;
        for(const auto& selectedPoint:{volume.points.front(),volume.points[1]}){const auto position=a.automationPoint(volumeRow,selectedPoint);a.mouseDown(mouse(position,ctrl));a.mouseUp(mouse(position,0));}
        check(a.selectedAutomationTicks.size()==2,"select track automation points");
        const auto initialSnap=d.snap;d.snap=false;
        const auto anchorPoint=a.automationPoint(volumeRow,volume.points[1]);const auto movedGroupPoint=anchorPoint.translated(17,0);
        a.mouseDown(mouse(anchorPoint,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(movedGroupPoint,juce::ModifierKeys::leftButtonModifier));
        check(a.automationDrag&&a.automationDrag->point==1,"label follows the grabbed group member");
        a.mouseUp(mouse(movedGroupPoint,0));
        const auto groupMoved=d.project()->tracks.front().automation.front().points;
        check(groupMoved.size()==3&&groupMoved[0].tick>0&&groupMoved[1].tick-groupMoved[0].tick==mrs::ppq&&groupMoved[2]==volume.points[2],"group track drag retains interval and outside point");
        check(a.keyPressed(juce::KeyPress('D')),"D routes to selected automation points");
        check(d.project()->tracks.front().automation.front().points.size()==5,"D duplicates selected track group");
        check(d.app.undo()&&d.project()->tracks.front().automation.front().points==groupMoved,"one Undo reverses group duplicate");
        check(d.app.undo()&&d.project()->tracks.front().automation.front()==volume,"one Undo reverses group move");d.snap=initialSnap;d.refresh();a.clearAutomationSelection();
        for(const auto& selectedPoint:{volume.points.front(),volume.points[1]}){const auto position=a.automationPoint(volumeRow,selectedPoint);a.mouseDown(mouse(position,ctrl));a.mouseUp(mouse(position,0));}
        check(a.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)),"Backspace track automation points");
        check(d.project()->tracks.front().automation.front().points.size()==1,"delete selected track points only");check(d.app.undo(),"undo selected track deletion");d.refresh();
    }
    const auto curvePoint=a.automationCurvePosition(volumeRow,volume,0,.5f);const auto dragged=curvePoint.translated(0,-12);
    a.mouseMove(mouse(curvePoint,0));check(a.getMouseCursor()==juce::MouseCursor::NormalCursor,"normal track hover");
    a.mouseDown(mouse(curvePoint,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::ctrlModifier));
    check(a.getMouseCursor()==juce::MouseCursor::UpDownResizeCursor,"track bend cursor");
    referencePreview(a,"track-bending");a.mouseDrag(mouse(dragged,juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(dragged,0));
    auto curvedVolume=d.project()->tracks.front().automation.front();check(curvedVolume.points.size()==3&&curvedVolume.points.front().bend>0,"track curve committed without adding points");
    check(d.app.undo()&&d.project()->tracks.front().automation.front()==volume,"track curve Undo");check(d.app.redo()&&d.project()->tracks.front().automation.front()==curvedVolume,"track curve Redo");d.refresh();
    check(a.getMouseCursor()==juce::MouseCursor::NormalCursor,"track bend release");
    {
        // Drive the real transport without physical audio. Arrange and Mix must
        // follow exactly the same live readout, but never execute a mix command.
        d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});d.refresh();
        const mrs::Timeline time(d.project()->time,d.project()->sample_rate);
        const auto manual=d.project()->tracks.front().mix;
        const auto gainPosition=[](float v){return juce::jlimit(0.,1.,(20*std::log10(juce::jmax(.001f,v))+60)/72.);};
        std::array<float,256> audio{};const auto flush=[&]{d.app.engine()->process(nullptr,audio.data(),128);d.app.poll();d.refresh();};
        const auto controls=[&](double gain,double pan){
            for(const auto* strip:{a.rows.front().get(),d.mixer.front().get()})
                check(std::abs(strip->gain.value-gain)<.0001&&std::abs(strip->pan.value-pan)<.0001,"arrangement and mixer reflect identical automation values");
        };
        const auto projectRevision=d.app.services().projects->state().revision;
        const auto expected=[&](bool volumeRead){
            const auto sample=d.app.engine()->state().sample;
            const auto t=double(sample)/time.to_samples(mrs::ppq);
            const auto& left=curvedVolume.points.front();const auto& right=curvedVolume.points[1];
            const auto value=volumeRead?float(mrs::track_automation_curve(mrs::TrackAutomationTarget::volume,left.value,right.value,left.bend,t,left.control_x)):manual.gain;
            controls(gainPosition(value),(pan.points[0].value+(pan.points[1].value-pan.points[0].value)*double(sample)/time.to_samples(2*mrs::ppq)+1.)*.5);
        };
        d.app.seek(time.to_samples(mrs::ppq/4));d.app.play();flush();expected(true);
        d.app.seek(time.to_samples(mrs::ppq*3/4));flush();expected(true);
        check(d.app.services().projects->state().revision==projectRevision&&d.project()->tracks.front().mix==manual,"visual reads never write stored mix or Undo");
        referencePreview(a,"automation-faders-read");
        d.app.stop();flush();controls(gainPosition(manual.gain),(manual.pan+1.)*.5);
        auto off=curvedVolume;off.read=false;d.app.set_track_automation(track,off);d.refresh();
        d.app.seek(time.to_samples(mrs::ppq/2));d.app.play();flush();expected(false);
        d.app.stop();flush();check(d.app.undo(),"restore Volume Read after Off test");d.refresh();
        controls(gainPosition(manual.gain),(manual.pan+1.)*.5);
        // Drive the same mixer and track-header callbacks as a real user.
        const auto prior=d.project()->tracks.front().automation;
        d.app.set_automation_mode(track,mrs::TrackAutomationTarget::volume,mrs::desktop::AutomationMode::touch);
        d.app.set_automation_mode(track,mrs::TrackAutomationTarget::pan,mrs::desktop::AutomationMode::latch);
        d.app.seek(time.to_samples(mrs::ppq/4));d.app.play();flush();
        d.mixer.front()->gain.preview(gainPosition(.8f));flush();
        check(std::abs(a.rows.front()->gain.value-gainPosition(.8f))<.0001,"Touch write displayed on track from mixer");
        a.rows.front()->pan.commit(.25);flush();
        check(d.app.automation_write_value(track,mrs::TrackAutomationTarget::pan)==-.5f,"Latch holds after release");
        referencePreview(a,"automation-writing-latch");
        a.beginAutomationKnob(a.automationRows.front(),false,{0,0});a.moveAutomationKnob({0,-24});flush();
        check(d.app.automation_write_value(track,mrs::TrackAutomationTarget::volume).has_value(),"automation header knob uses Touch recorder");
        a.finishAutomationKnob();flush();check(!a.automationKnob&&!d.app.automation_write_value(track,mrs::TrackAutomationTarget::volume),"header release restores Read");
        d.mixer.front()->gain.commit(gainPosition(.6f));flush();
        check(!d.app.automation_write_value(track,mrs::TrackAutomationTarget::volume),"Touch returns to Read");
        d.app.stop();flush();
        check(d.project()->tracks.front().automation!=prior,"recorded automation committed on Stop");
        check(d.app.undo()&&d.project()->tracks.front().automation==prior,"one Undo restores the pass");
        d.app.set_automation_mode(track,mrs::TrackAutomationTarget::volume,mrs::desktop::AutomationMode::read);
        d.app.set_automation_mode(track,mrs::TrackAutomationTarget::pan,mrs::desktop::AutomationMode::read);d.refresh();
    }
    const auto handle=a.automationCurvePosition(volumeRow,curvedVolume,0,.5f);
    constexpr auto button=juce::ModifierKeys::leftButtonModifier;
    const bool savedSnap=d.snap;d.snap=false;
    const juce::Point<float> freePoint(float(a.getWidth()-80),float(a.headerHeight()+volumeRow.y-a.vertical+12));
    const auto revisionBeforeMarquee=d.app.services().projects->state().revision;
    a.mouseDown(mouse(freePoint,button));
    check(!a.automationDrag,"empty press must not preview an inserted point");
    a.mouseDrag(mouse(freePoint.translated(-8,5),button));
    check(a.automationMarquee&&!a.automationDrag,"empty drag starts marquee directly");
    const auto corner=juce::Point<float>(float(a.left),freePoint.y+volumeRow.height-14.f);
    a.mouseDrag(mouse(corner,button));a.mouseUp(mouse(corner,0));
    check(!a.selectedAutomationTicks.empty()&&d.app.services().projects->state().revision==revisionBeforeMarquee&&
          d.project()->tracks.front().automation.front()==curvedVolume,"marquee selects without changing history");
    a.mouseDown(mouse(freePoint,button));a.mouseUp(mouse(freePoint,0));
    check(d.project()->tracks.front().automation.front().points.size()==4,"empty click adds on release");
    check(d.app.undo()&&d.app.redo()&&d.app.undo(),"empty click undo and redo");d.refresh();
    a.mouseDown(mouse(handle,button));a.mouseUp(mouse(handle,0));d.snap=savedSnap;
    check(d.project()->tracks.front().automation.front().points.size()==4,"click curved track segment adds a point");
    check(d.app.undo(),"undo point insertion");d.refresh();
    for(float dx:{-6.f,6.f}){
        const auto moved=handle.translated(dx,0);
        a.mouseDown(mouse(handle,button|juce::ModifierKeys::ctrlModifier));a.mouseDrag(mouse(moved,button));a.mouseUp(mouse(moved,0));
        const auto shifted=d.project()->tracks.front().automation.front();
        check(shifted.points.size()==3&&(shifted.points.front().control_x-.5f)*dx>0&&
            shifted.points[1]==volume.points[1]&&shifted.points.front().value==volume.points.front().value,"horizontal track bend");
        check(d.app.undo(),"undo shift");d.refresh();
    }
    a.mouseDown(mouse(handle,button|juce::ModifierKeys::altModifier));a.mouseUp(mouse(handle,0));
    const auto flat=d.project()->tracks.front().automation.front();
    check(flat.points.front().bend==0&&std::abs(a.automationCurvePosition(volumeRow,flat,0,.5f).y-
        .5f*(a.automationPoint(volumeRow,flat.points[0]).y+a.automationPoint(volumeRow,flat.points[1]).y))<.01f,"straight in fader space");
    check(d.app.undo(),"undo straightening");d.refresh();
    const auto held=a.automationPoint(volumeRow,curvedVolume.points[1]);
    a.mouseDown(mouse(held,button));referencePreview(a,"volume-held");a.mouseUp(mouse(held,0));
    check(!a.automationDrag&&!a.automationHover,"release hides value and stale handle");
    const auto panHeld=a.automationPoint(a.automationRows.back(),pan.points.back());
    a.mouseDown(mouse(panHeld,button));referencePreview(a,"pan-held");a.mouseUp(mouse(panHeld,0));
    const auto deletePoint=a.automationPoint(a.automationRows.front(),curvedVolume.points.back());a.mouseDoubleClick(mouse(deletePoint,juce::ModifierKeys::leftButtonModifier));
    check(d.project()->tracks.front().automation.front().points.size()==2,"double click removes a track point");check(d.app.undo(),"double-click deletion is undoable");d.refresh();
    const auto resizeRow=a.automationRows.front();const auto resizeY=float(a.headerHeight()+resizeRow.y-a.vertical+resizeRow.height-2);const juce::Point<float> resizePoint(50.f,resizeY);
    a.mouseDown(mouse(resizePoint,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(resizePoint.translated(0,40),juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(resizePoint.translated(0,40),0));
    check(a.automationRows.front().height==resizeRow.height+40,"track lane resizes from lower header edge");curvedVolume.height=resizeRow.height+40;
    check(d.project()->tracks.front().automation.front()==curvedVolume,"resize stores only view height");
    const auto closeRow=a.automationRows.front();const juce::Point<float> closePoint(float(a.left-18),float(a.headerHeight()+closeRow.y-a.vertical+13));
    a.mouseDown(mouse(closePoint,juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(closePoint,0));
    check(a.automationRows.size()==1&&a.automationRows.front().target==mrs::TrackAutomationTarget::pan,"cross hides just Volume");
    curvedVolume.visible=false;check(d.project()->tracks.front().automation.front()==curvedVolume,"hide preserves curve and points");
    d.app.set_track_automation_view(track,mrs::TrackAutomationTarget::volume,true,curvedVolume.height);d.refresh();curvedVolume.visible=true;
    check(a.automationRows.size()==2&&d.project()->tracks.front().automation.front()==curvedVolume,"restore preserves points and height");
    referencePreview(a,"track-automation");
    check(d.project()->tracks.front().automation.size()==2,"both envelopes coexist");
    toggle=dynamic_cast<juce::TextButton*>(a.rows.front()->findChildWithID("track-automation-toggle"));toggle->onClick();
    check(a.automationRows.empty()&&d.project()->tracks.front().automation.size()==2,"collapse preserves automation");
    d.setSize(1200,1000);
    const auto source=d.app.add_audio_track("Source"),bus=d.app.add_bus("Return");
    d.app.set_track_sends(source,{{bus,.5f}});
    mrs::NativeInsert eq;eq.id=mrs::new_id();eq.kind=mrs::InsertKind::channel_eq;
    d.app.set_inserts(source,{eq});
    d.app.set_track_automation_expanded(source,true);
    d.app.set_track_automation_view(source,{mrs::TrackAutomationTarget::send,bus},true,60);
    mrs::TrackAutomationLane gate;gate.target={mrs::TrackAutomationTarget::plugin,eq.id,3};gate.steps=1;
    gate.points={{0,0},{mrs::ppq,1},{2*mrs::ppq,0}};d.app.set_track_automation(source,gate);d.refresh(true);
    check(a.automationRows.size()==4&&a.automationRows.back().target==gate.target,"plugin and Send lanes");
    check(!a.automationRows.back().missing&&a.automationRows.back().title.contains("Enabled"),"native discrete automation label");
    const auto discrete=a.automationRows.back();const auto enabled=a.automationPoint(discrete,gate.points[1]);
    a.mouseDown(mouse(enabled,button));referencePreview(a,"automation-targets");a.mouseUp(mouse(enabled,0));
    // Stopped automation feedback: a knob moves the empty baseline before
    // mouse-up; a point under the playhead updates the header during its drag.
    const auto sendRow=a.automationRows[a.automationRows.size()-2];
    const auto sendLane=a.automationLane(sendRow);
    check(sendLane.points.empty(),"empty Send envelope fixture");
    const auto revision=d.app.services().projects->state().revision;
    a.beginAutomationKnob(sendRow,false,{0,0});a.moveAutomationKnob({0,-24});
    check(a.automationKnob&&std::abs(a.automationHeaderValue(sendRow,sendLane,.5f)-.5f)>.001f,
          "empty automation baseline follows uncommitted knob preview");
    check(d.app.services().projects->state().revision==revision,"knob preview does not edit history");
    const auto knobFinal=a.automationHeaderValue(sendRow,sendLane,.5f);
    a.finishAutomationKnob();
    check(std::abs(a.automationHeaderValue(sendRow,sendLane,.5f)-knobFinal)<.0001f,
          "empty Send baseline keeps committed height immediately after mouse-up");
    check(d.app.undo(),"empty knob release is one Undo");d.refresh();
    const mrs::Timeline time(d.project()->time,d.project()->sample_rate);
    d.app.seek(time.to_samples(mrs::ppq));std::array<float,256> feedbackAudio{};d.app.engine()->process(nullptr,feedbackAudio.data(),128);d.app.poll();d.refresh();
    check(d.displayState().playback!=mrs::PlaybackState::playing&&a.automationHeaderValue(discrete,gate,0)==1.f,
          "stopped header reads envelope at playhead");
    a.mouseDown(mouse(enabled,button));a.mouseDrag(mouse(enabled.translated(0,float(discrete.height-14)),button));
    check(a.automationDrag&&a.automationHeaderValue(discrete,a.automationDrag->lane,0)==0.f,
          "stopped header follows point height before mouse-up");
    a.mouseUp(mouse(enabled.translated(0,float(discrete.height-14)),0));
    check(d.app.undo(),"point gesture remains one Undo");
    // Audio editor and arrangement share the same clip automation model and
    // Last Touched component. The active overlay must own the visible curve.
    Desktop audioDesktop(true);audioDesktop.app.demo();
    const auto ac=audioDesktop.project()->clips.front();
    mrs::NativeInsert fx;fx.id=mrs::new_id();fx.kind=mrs::InsertKind::reverb;
    audioDesktop.app.set_inserts(ac.track,{fx});fx.reverb.mix=.37f;audioDesktop.app.set_inserts(ac.track,{fx});
    const mrs::AutomationKey key{mrs::TrackAutomationTarget::plugin,fx.id,2};
    check(audioDesktop.app.last_touched(ac.track)==key,"audio FX Last Touched fixture");
    audioDesktop.setSize(1200,850);audioDesktop.setVisible(true);audioDesktop.refresh(true);
    audioDesktop.view.editorAttached=true;audioDesktop.openClipEditor(ac.id,false,true);
    auto* editor=audioDesktop.dockedEditor.get();check(editor&&editor->getComponentID()=="audio-clip-editor","audio editor attached");
    const auto findControl=[](juce::Component& root,const juce::String& search){
        const auto find=[&](auto&& self,juce::Component& component)->juce::Component*{
            if(component.getComponentID()==search)return &component;
            for(auto* child:component.getChildren())if(auto* found=self(self,*child))return found;
            return nullptr;};return find(find,root);
    };
    auto* touch=dynamic_cast<juce::TextButton*>(findControl(*editor,"last-touched-add-automation"));
    check(touch!=nullptr,"audio editor Last Touched button");
    auto* control=dynamic_cast<LastTouchedControl*>(touch->getParentComponent());
    check(control!=nullptr,"audio editor uses shared Last Touched control");
    control->sync();check(touch->isEnabled(),"audio Last Touched displays available parameter");touch->onClick();
    auto* graph=dynamic_cast<ClipPluginAutomationPanel*>(findControl(*editor,"clip-plugin-automation"));
    check(graph&&graph->isVisible()&&audioDesktop.project()->clips.front().automation.size()==1&&audioDesktop.project()->clips.front().automation.front().target==key,
          "audio Last Touched creates and opens clip automation");
    touch->onClick();check(audioDesktop.project()->clips.front().automation.size()==1,"audio Last Touched does not duplicate lane");
    auto lane=audioDesktop.project()->clips.front().automation.front();lane.color=0xe920dc;
    const auto t=ac.source_offset+ac.length/2;lane.points={{t,.5f}};
    audioDesktop.app.set_clip_plugin_automation(ac.id,lane);
    auto prefs=audioDesktop.app.clip_automation_preferences()[ac.id.value];prefs.visible=true;prefs.plugin_selected=key;
    audioDesktop.app.set_clip_automation_preferences(ac.id,prefs);
    audioDesktop.setWorkspace(mrs::desktop::Workspace::arrange);audioDesktop.activateClip(ac.id);audioDesktop.refresh(true);
    auto& arrange=*audioDesktop.arrangement;arrange.pixelsPerSecond=12.;arrange.horizontal=0;audioDesktop.snap=false;
    arrange.updateClipPluginOverlay();auto* audioOverlay=arrange.clipPluginOverlay.get();
    check(audioOverlay&&audioOverlay->drawsClip(ac.id,key),"audio clip active audioOverlay is sole renderer");
    const auto audioRect=arrange.clipRect(ac);const auto overlayBounds=audioOverlay->getBounds();
    const auto pos=juce::Point<float>(audioRect.getCentreX()-overlayBounds.getX(),overlayBounds.getHeight()*.5f);
    check(audioOverlay->getLocalBounds().contains(pos.toInt()),"audio automation point visible");
    const auto event=[&](juce::Point<float> pt,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(mods),1,0,0,0,0,audioOverlay,audioOverlay,juce::Time::getCurrentTime(),pos,juce::Time::getCurrentTime(),1,true);};
    const auto hasMagenta=[&](const juce::Image& image,juce::Point<int> pt){for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){const auto x=pt.x+dx,y=pt.y+dy;if(x<0||y<0||x>=image.getWidth()||y>=image.getHeight())continue;const auto pixel=image.getPixelAt(x,y);if(pixel.getRed()>140&&pixel.getBlue()>130&&pixel.getGreen()<105)return true;}return false;};
    const auto oldPixel=(pos+juce::Point<float>(float(overlayBounds.getX()),float(overlayBounds.getY()))).roundToInt();
    const auto beforeImage=arrange.createComponentSnapshot(arrange.getLocalBounds());
    check(hasMagenta(beforeImage,oldPixel),"original audio automation point rendered");
    const auto movedPos=pos.translated(0,-juce::jmax(5.f,overlayBounds.getHeight()*.24f));
    audioOverlay->mouseDown(event(pos,button));audioOverlay->mouseDrag(event(movedPos,button));
    const auto previewImage=arrange.createComponentSnapshot(arrange.getLocalBounds());
    check(!hasMagenta(previewImage,oldPixel),"audio automation drag does not paint old envelope underneath");
    audioOverlay->mouseUp(event(movedPos,0));
    check(audioDesktop.project()->clips.front().automation.front().points.front().value>.5f,"audio clip drag commits moved point");
}
void tempo83Smoke(){
    const auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    struct Clock final:mrs::audio::IAudioDevice{std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Tempo GUI fixture",{}, {"L","R"},16,8192,128,1}};}void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}};
    Desktop d(true);d.app.new_project();d.app.add_instrument_track("Tempo MIDI");d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.setVisible(true);d.refresh(true);auto& lane=*d.arrangement->tempos;d.arrangement->pixelsPerSecond=120;
    auto pump=[](){for(int n=0;n<10;++n){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    auto field=[&](juce::String name){auto* form=lane.popupEditor();check(form!=nullptr,"tempo popup opens");for(auto* child:form->getChildren())if(auto* editor=dynamic_cast<juce::TextEditor*>(child))if(editor->getName()==name)return editor;throw std::runtime_error("tempo field missing");};
    auto save=[&]{for(auto* child:lane.popupEditor()->getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child))if(button->getButtonText()=="Apply"){button->onClick();pump();return;}throw std::runtime_error("tempo Apply missing");};
    const auto checked=[&]{
        const auto menu=d.getMenuForIndex(2,"Edit");
        juce::PopupMenu::MenuItemIterator items(menu);
        while(items.next()){
            const auto& item=items.getItem();
            if(item.text=="Follow Tempo"&&item.itemID==947&&!item.subMenu)return item.isTicked;
        }
        throw std::runtime_error("Missing Follow Tempo checkbox");
    };
    const auto track=d.project()->tracks.front().id;
    const auto sourceId=d.app.create_midi_clip(track,0,2*mrs::ppq);
    d.selectTrack(track,{});d.activateClip(sourceId);if(!d.inspectorPanelVisible())d.toggleInspector();d.refresh(true);
    auto* inspector=d.findChildWithID("channel-inspector");check(inspector!=nullptr,"MIDI source tempo inspector");
    auto* source=dynamic_cast<juce::TextButton*>(inspector->findChildWithID("inspector-midi-source-tempo"));
    check(source&&source->isVisible(),"selected MIDI clip exposes source tempo");
    d.app.set_midi_source_tempo(sourceId,120);d.refresh(true);
    check(source->getButtonText().contains("120"),"inspector displays chosen source BPM");
    d.action(10);
    check(!checked()&&!d.view.followTempo,"Preserve Timing is the default");
    d.tempoReadout.open();field("BPM")->setText("115");save();
    check(d.project()->clips.front().midi->length==1840,"footer preserves elapsed time");
    d.action(10);
    d.action(947);
    lane.edit(mrs::TempoPoint{0,120});field("BPM")->setText("115");save();
    check(d.project()->time.tempos.front().bpm==115&&d.project()->clips.front().midi->length==1920,"lane follows tempo");
    d.action(10);
    check(checked()&&d.view.followTempo&&ViewSettings::decode(d.view.encode()).followTempo,"Follow Tempo preference round trip");
    d.action(947);
    check(!d.view.followTempo,"Follow Tempo toggle off");
    lane.edit(mrs::TempoPoint{0,120});check(field("Position")->isReadOnly(),"tempo anchor cannot move");field("BPM")->setText("125");save();check(d.project()->time.tempos.front().bpm==125&&d.message.isEmpty(),"tempo anchor BPM editable");d.action(10);check(d.project()->time.tempos.front().bpm==120,"tempo BPM Undo");
    lane.edit({},4*mrs::ppq);field("BPM")->setText("90");save();lane.edit({},8*mrs::ppq);field("BPM")->setText("140");save();check(d.project()->time.tempos==std::vector<mrs::TempoPoint>{{0,120},{4*mrs::ppq,90},{8*mrs::ppq,140}},"120/90/140 GUI map");
    const auto map=d.project()->time;const auto revision=d.app.services().projects->state().revision;lane.edit(map.tempos[1]);field("Position")->setText("1:1:0");save();check(d.project()->time==map&&d.app.services().projects->state().revision==revision&&!d.message.isEmpty(),"tempo duplicate atomic");
    lane.edit(map.tempos[1]);referencePreview(*lane.popupEditor()->getTopLevelComponent(),"tempo83-editor");field("BPM")->setText("0");save();check(d.project()->time==map,"invalid BPM atomic");
    auto mouse=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
    const auto point=juce::Point<float>{lane.xAt(4*mrs::ppq)+2,12};lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(point.translated(24,0),juce::ModifierKeys::leftButtonModifier));check(d.project()->time==map&&lane.dragging(),"tempo gesture preview only");lane.mouseUp(mouse(point.translated(24,0),0));check(d.project()->time!=map&&d.message.isEmpty(),"tempo point drag commits");d.action(10);check(d.project()->time==map,"tempo drag Undo");
    lane.mouseDown(mouse({lane.xAt(0)+2,12},juce::ModifierKeys::leftButtonModifier));lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->time==map&&!d.message.isEmpty(),"anchor delete refused");
    d.message.clear();d.refresh();referencePreview(d,"tempo83");
}
void meter84Smoke(){
    const auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    struct Clock final:mrs::audio::IAudioDevice{std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Meter GUI fixture",{}, {"L","R"},16,8192,128,1}};}void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}};
    Desktop d(true);d.app.new_project();d.app.add_instrument_track("Meter MIDI");d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.setVisible(true);d.refresh(true);auto& lane=*d.arrangement->meters;d.arrangement->pixelsPerSecond=120;
    auto pump=[](){for(int n=0;n<10;++n){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    auto field=[&](juce::String name){auto* form=lane.popupEditor();check(form!=nullptr,"meter popup opens");for(auto* child:form->getChildren())if(auto* editor=dynamic_cast<juce::TextEditor*>(child))if(editor->getName()==name)return editor;throw std::runtime_error("meter field missing");};
    auto save=[&]{for(auto* child:lane.popupEditor()->getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child))if(button->getButtonText()=="Apply"){button->onClick();pump();return;}throw std::runtime_error("meter Apply missing");};
    lane.edit(mrs::MeterPoint{1,4,4});check(field("Bar")->isReadOnly(),"meter anchor cannot move");field("Numerator")->setText("3");save();check(d.project()->time.meters.front().numerator==3&&d.message.isEmpty(),"meter anchor signature editable");d.action(10);check(d.project()->time.meters.front().numerator==4,"meter signature Undo");
    lane.edit({},3);field("Numerator")->setText("6");field("Denominator")->setText("8");save();lane.edit({},5);field("Numerator")->setText("3");field("Denominator")->setText("4");save();check(d.project()->time.meters==std::vector<mrs::MeterPoint>{{1,4,4},{3,6,8},{5,3,4}},"4/4 6/8 3/4 GUI map");
    const auto map=d.project()->time;const auto revision=d.app.services().projects->state().revision;lane.edit(map.meters[1]);field("Bar")->setText("1");save();check(d.project()->time==map&&d.app.services().projects->state().revision==revision&&!d.message.isEmpty(),"meter duplicate atomic");
    lane.edit(map.meters[1]);referencePreview(*lane.popupEditor()->getTopLevelComponent(),"meter84-editor");field("Denominator")->setText("3");save();check(d.project()->time==map,"invalid denominator atomic");
    auto mouse=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
    const auto point=juce::Point<float>{lane.xAt(3)+2,12};lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(point.translated(180,0),juce::ModifierKeys::leftButtonModifier));check(d.project()->time==map&&lane.dragging(),"meter gesture preview only");lane.mouseUp(mouse(point.translated(180,0),0));check(d.project()->time.meters[1].bar==4&&d.message.isEmpty(),"meter point drag commits at bar start");d.action(10);check(d.project()->time==map,"meter drag Undo");
    lane.mouseDown(mouse({lane.xAt(1)+2,12},juce::ModifierKeys::leftButtonModifier));lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->time==map&&!d.message.isEmpty(),"anchor delete refused");
    std::vector<mrs::MusicalPosition> beats;visitMeterGrid(map,8*mrs::ppq,11*mrs::ppq-1,1,[&](mrs::Tick tick,mrs::MusicalPosition pos){beats.push_back(pos);check(tick==8*mrs::ppq+(pos.beat-1)*mrs::ppq/2,"6/8 ruler has eighth-note beats");});check(beats.size()==6&&beats.back().beat==6,"all six denominator beats visible");
    d.message.clear();d.refresh();referencePreview(d,"meter84");
}

namespace {
void pumpSectionMenu(){
    for(int n=0;n<15;++n){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
}
juce::TextButton* sectionButton(juce::Component& form,const juce::String& name){
    for(auto* child:form.getChildren()){
        if(auto* button=dynamic_cast<juce::TextButton*>(child);button&&button->getName()==name)return button;
        if(auto* nested=sectionButton(*child,name))return nested;
    }
    return nullptr;
}
}
void sectionTemplateSmoke(Desktop& d){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    auto& lane=*d.arrangement->sections;
    const auto savedTemplates=d.view.sectionTemplates;
    const auto before=*d.project();
    d.view.sectionTemplates={{"Intro",0x123456u},{"Verse",0xABCDEFu}};
    const std::array<std::pair<juce::String,std::uint32_t>,9> templates{{{"Intro",0x123456u},{"Verse",0x00AAFFu},{"Pre-Chorus",0xE7BB00u},{"Chorus",0xAA33FFu},{"Bridge",0x33FF33u},{"Brake",0xFF6A00u},{"Solo",0xFF3399u},{"Outro",0x0033CCu},{"Verse (custom)",0xABCDEFu}}};
    const auto open=[&](std::optional<mrs::ArrangerSection> existing,mrs::Tick start){
        lane.edit(existing,start);auto* form=lane.popupEditor();check(form!=nullptr,"Section popup exists");return form;
    };
    const auto click=[&](juce::Component& form,const juce::String& name){
        auto* button=sectionButton(form,name);check(button!=nullptr,"Section template/palette button exists");button->onClick();pumpSectionMenu();
    };
    for(std::size_t i=0;i<templates.size();++i){
        const auto& [name,rgb]=templates[i];
        auto* form=open({},8*mrs::ppq);
        if(i<8){
            auto* swatch=sectionButton(*form,name);
            check(swatch&&swatch->findColour(juce::TextButton::buttonColourId).getARGB()==(0xff000000u|rgb),"Section palette matches template colour");
        }
        click(*form,"Template: "+name);
        const auto after=d.project();
        check(after->sections.size()==before.sections.size()+1,"One template click inserts a section");
        const auto& item=after->sections.back();
        check(item.name==(name=="Verse (custom)"?juce::String("Verse"):name).toStdString()&&item.color==rgb&&item.start==8*mrs::ppq&&item.end==12*mrs::ppq,"Template inserts name/color and one 4/4 measure");
        check(d.app.undo()&&*d.project()==before,"Template insert has one exact Undo");d.refresh();
    }
    auto* form=open({},8*mrs::ppq);click(*form,"Verse");
    check(d.project()->sections.back().name=="Section"&&d.project()->sections.back().color==0x00AAFFu,"Palette creates section with matching RGB and leaves name alone");
    auto section=d.project()->sections.back();
    form=open(section,section.start);click(*form,"Template: Chorus");
    const auto edited=d.project()->sections.back();
    check(edited.id==section.id&&edited.start==section.start&&edited.end==section.end&&edited.name=="Chorus"&&edited.color==0xAA33FFu,"Template edits existing section without changing ID or bounds");
    check(d.app.undo()&&d.app.undo()&&*d.project()==before,"Palette and template edit each have one Undo");d.refresh();
    d.app.set_meters(before.time,{{1,4,4},{4,6,8}});d.refresh();
    form=open({},12*mrs::ppq);click(*form,"Template: Solo");
    check(d.project()->sections.back().start==12*mrs::ppq&&d.project()->sections.back().end==15*mrs::ppq,"New section spans one 6/8 measure");
    check(d.app.undo()&&d.app.undo()&&*d.project()==before,"Compound-meter fixture restores project");d.refresh();
    form=open({},8*mrs::ppq);juce::PopupMenu::dismissAllActiveMenus();pumpSectionMenu();
    check(*d.project()==before,"Dismissed template menu does not insert");
    d.view.sectionTemplates=savedTemplates;
}

void section81Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    struct Clock final:mrs::audio::IAudioDevice{std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Sections fixture",{}, {"L","R"},16,8192,128,1}};}void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}};
    Desktop d(true);d.app.new_project();const auto fixtureTrack=d.app.add_audio_track("Section editor retention");mrs::NativeInsert fx;fx.id=mrs::new_id();d.app.set_inserts(fixtureTrack,{fx});d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.setVisible(true);d.refresh(true);d.arrangement->pixelsPerSecond=120;d.snap=true;auto& lane=*d.arrangement->sections;
    auto pump=[](){for(int n=0;n<15;++n){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    auto form=[&](){pump();auto* f=lane.popupEditor();check(f!=nullptr&&f->isShowing(),"section popup opens");check(dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent())==nullptr,"section editor is a popup, not AlertWindow");return f;};
    auto field=[&](const juce::String& name){for(auto* child:form()->getChildren())if(auto* e=dynamic_cast<juce::TextEditor*>(child))if(e->getName()==name)return e;throw std::runtime_error("section popup field missing");};
    auto button=[&](const juce::String& name){for(auto* child:form()->getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(child))if(b->getButtonText()==name||b->getName()==name){b->onClick();pump();return;}throw std::runtime_error("section popup button missing");};
    lane.edit({},0);field("Name")->setText("Intro");field("End")->setText("3:1:0");button("Apply");check(d.message.isEmpty()&&d.project()->sections.size()==1&&d.project()->sections[0].end==8*mrs::ppq,"section precise create");auto first=d.project()->sections[0];
    d.app.add_section("Припев",12*mrs::ppq,16*mrs::ppq,0xD5B63E);d.refresh();lane.edit(first);referencePreview(*form()->getParentComponent(),"sections81-editor");button("Bridge");check(d.project()->sections[0].color==0x33FF33u,"palette square commits template RGB");first=d.project()->sections[0];const auto revision=d.app.services().projects->state().revision;
    lane.edit(first);field("End")->setText("5:1:0");button("Apply");check(d.app.services().projects->state().revision==revision&&!d.message.isEmpty(),"overlap popup atomic");lane.edit(first);field("RGB")->setText("FFFFFF");juce::PopupMenu::dismissAllActiveMenus();pump();check(d.app.services().projects->state().revision==revision,"popup dismissal no history");
    auto mouse=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
    lane.mouseDown(mouse(lane.sectionRect(first).getCentre(),juce::ModifierKeys::rightButtonModifier));
    check(!field("Name")->isReadOnly(),"right click opens editable name");field("Name")->setText(juce::String::fromUTF8("ВступлениеX"));field("Name")->setCaretPosition(field("Name")->getTotalNumChars());field("Name")->keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->sections.size()==2,"Backspace in name field never deletes section");button("Apply");
    if(d.project()->sections[0].name!="Вступление"||d.project()->sections[0].id!=first.id)throw std::runtime_error("rename retains section ID: name="+d.project()->sections[0].name+" message="+d.message.toStdString());d.action(10);check(d.project()->sections[0]==first,"rename Undo exact");
    lane.mouseDown(mouse(lane.sectionRect(first).getCentre(),juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(lane.sectionRect(first).getCentre(),0));lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));
    check(d.project()->sections.size()==1&&d.project()->sections[0].id!=first.id,"Backspace deletes selected section only");d.action(10);check(d.project()->sections[0]==first,"delete Undo exact");d.action(11);check(d.project()->sections.size()==1,"delete Redo");d.action(10);
    lane.mouseDown(mouse(lane.sectionRect(first).getCentre(),juce::ModifierKeys::leftButtonModifier));lane.clearSelection();lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->sections.size()==2,"Backspace without selection does not delete");
    const auto center=lane.sectionRect(first).getCentre();lane.mouseDown(mouse(center,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(center.translated(30,0),juce::ModifierKeys::leftButtonModifier));
    check(d.project()->sections[0]==first&&lane.dragging(),"section body move is preview only");lane.mouseUp(mouse(center.translated(30,0),0));
    const auto moved=d.project()->sections[0];check(moved.start>first.start&&moved.end-moved.start==first.end-first.start,"section body drag preserves duration");d.action(10);check(d.project()->sections[0]==first,"section move Undo");
    lane.mouseDoubleClick(mouse(center,juce::ModifierKeys::leftButtonModifier));check(lane.renameEditor()!=nullptr,"section double click inline rename");lane.renameEditor()->setText("Verse");lane.renameEditor()->onEscapeKey();pump();check(d.project()->sections[0]==first,"inline rename Escape");
    lane.mouseDoubleClick(mouse(center,juce::ModifierKeys::leftButtonModifier));lane.renameEditor()->setText(juce::String::fromUTF8("Куплет"));lane.renameEditor()->onReturnKey();pump();check(d.project()->sections[0].name=="Куплет","section inline rename commit");d.action(10);
    const auto gestureRevision=d.app.services().projects->state().revision;
    d.openInsert(fixtureTrack,fx.id);check(!d.windows.empty(),"native insert editor open");auto* pluginWindow=d.windows.back().get();
    const auto right=lane.sectionRect(first).getTopRight().translated(-1,10);lane.mouseDown(mouse(right,juce::ModifierKeys::leftButtonModifier));check(lane.dragging(),"section edge hit");lane.mouseDrag(mouse(right.translated(50,0),juce::ModifierKeys::leftButtonModifier));check(d.app.services().projects->state().revision==gestureRevision,"section drag preview only");lane.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));lane.mouseUp(mouse(right.translated(50,0),0));check(d.app.services().projects->state().revision==gestureRevision,"Escape cancels drag");
    lane.mouseDown(mouse(right,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(right.translated(50,0),juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(right.translated(50,0),0));check(d.project()->sections[0].end>first.end&&d.app.services().projects->state().revision==gestureRevision+1,"edge drag single commit");d.action(10);check(d.project()->sections[0]==first&&pluginWindow->isVisible(),"edge Undo exact and keeps plugin editor");d.action(11);d.closeEditors();
    first=d.project()->sections[0];const auto left=lane.sectionRect(first).getTopLeft().translated(1,10);lane.mouseDown(mouse(left,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(left.translated(35,0),juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(left.translated(35,0),0));check(d.project()->sections[0].start>0,"left edge moves");d.action(10);
    const auto offGrid=d.app.add_section("Off-grid",18*mrs::ppq+mrs::ppq/2,20*mrs::ppq,0x487D52);d.refresh();
    for(double zoom:{90.,123.45,180.})for(double scroll:{0.,37.25,500.}){
        d.arrangement->pixelsPerSecond=zoom;d.arrangement->horizontal=scroll;
        const auto item=*std::find_if(d.project()->sections.begin(),d.project()->sections.end(),[&](const auto& item){return item.id==offGrid;});
        const auto r=lane.sectionRect(item);const mrs::Timeline t(d.project()->time,d.project()->sample_rate);
        check(std::abs(r.getX()-(Arrangement::left+static_cast<double>(t.to_samples(item.start))/d.project()->sample_rate*zoom-scroll))<.001,"section geometry preserves fractional start");
        check(r.getY()==1&&r.getBottom()==31,"section taller block geometry");
        if(r.getCentreX()>=Arrangement::left)check(lane.sectionAt(r.getCentre())->id==offGrid,"off-grid hit and paint agree");
    }
    d.arrangement->horizontal=40;for(double zoom:{90.,180.}){d.arrangement->pixelsPerSecond=zoom;lane.sync();const auto r=lane.sectionRect(d.project()->sections[0]);check(lane.sectionAt(r.getCentre()).has_value(),"zoom scroll section hit matches paint");}d.arrangement->horizontal=0;d.arrangement->pixelsPerSecond=120;d.refresh();referencePreview(d,"sections81");for(float scale:{2.f}){auto output=juce::File::getCurrentWorkingDirectory().getChildFile("juce-sections81-200-preview.png").createOutputStream();check(output&&output->setPosition(0)&&output->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*output),"sections200 preview");}
}

void arranger80Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Keys");d.app.create_midi_clip(track,0,4*mrs::ppq);d.app.add_section("Куплет",0,mrs::ppq,0x7050A0);d.refresh(true);d.setVisible(true);d.arrangement->pixelsPerSecond=120;d.snap=true;
    auto& a=*d.arrangement;auto& lane=*a.sections;const auto initial=*d.project();const auto source=initial.sections.front();
    const auto mouse=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
    const auto center=lane.sectionRect(source).getCentre();const auto alt=juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier;
    lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(120,0),alt));check(*d.project()==initial&&lane.dragging(),"Alt section copy preview only");referencePreview(d,"arranger80-copy-preview");lane.mouseUp(mouse(center.translated(120,0),0));
    check(d.message.isEmpty()&&d.project()->sections.size()==2&&d.project()->sections[0]==source&&d.project()->sections[1].id!=source.id&&d.project()->clips==initial.clips,"Alt copy commits section only");d.action(10);check(*d.project()==initial,"copy Undo exact");d.action(11);check(d.project()->sections.size()==2,"copy Redo");d.action(10);
    lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(120,0),alt));lane.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));lane.mouseUp(mouse(center.translated(120,0),0));check(*d.project()==initial,"copy Escape exact");
    lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(5,0),alt));lane.mouseUp(mouse(center.translated(5,0),0));check(*d.project()==initial,"overlap copy rejected");
    lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(-1000,0),alt));lane.mouseUp(mouse(center.translated(-1000,0),0));check(*d.project()==initial,"copy before timeline clamps safely without commit");
    lane.mouseDown(mouse(center,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(center,0));d.refresh();bool duplicateEnabled=false;for(auto* child:d.getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(child))if(b->getButtonText()=="Duplicate")duplicateEnabled=b->isEnabled();check(duplicateEnabled,"Duplicate enabled for sections");d.action(45);check(d.project()->sections.size()==2&&d.project()->sections[1].start==source.end,"toolbar duplicate adjoining section");d.action(10);
    const auto second=d.app.add_section("Chorus",3*mrs::ppq,4*mrs::ppq,0x487D52);d.refresh();const auto paired=*d.project();
    const auto chorus=paired.sections.back();
    lane.mouseDown(mouse(center,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(center,0));
    lane.mouseDown(mouse(lane.sectionRect(chorus).getCentre(),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));lane.mouseUp(mouse(center,0));check(lane.selectionCount()==2,"Shift adds section to group");
    lane.mouseDown(mouse(lane.sectionRect(chorus).getCentre(),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));check(lane.selectionCount()==1,"Shift toggles section out of group");
    lane.clearSelection();lane.mouseDown(mouse({Arrangement::left+300.f,2.f},juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse({Arrangement::left+1.f,30.f},juce::ModifierKeys::leftButtonModifier));check(lane.selectionCount()==2&&*d.project()==paired,"marquee selects sections without history");lane.mouseUp(mouse({Arrangement::left+1.f,30.f},0));
    lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(242,0),alt));referencePreview(d,"arranger80-upd1-group-shadow");lane.mouseUp(mouse(center.translated(242,0),0));
    check(d.project()->sections.size()==4&&lane.selectionCount()==2&&d.project()->sections[2].start==chorus.end,"group Alt copy captures touching boundary");check(d.project()->clips==paired.clips,"group copy leaves clips untouched");d.action(10);check(*d.project()==paired,"group copy one Undo");d.action(11);check(d.project()->sections.size()==4,"group Redo");d.action(10);
    lane.clearSelection();lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(59,0),alt));lane.mouseUp(mouse(center.translated(59,0),0));check(d.project()->sections.size()==3&&d.project()->sections[1].start==source.end,"single Alt copy exact adjacency despite pixel rounding");d.action(10);
    lane.clearSelection();lane.mouseDown(mouse(center,alt));lane.mouseDrag(mouse(center.translated(180,0),alt));referencePreview(d,"arranger80-upd1-invalid-shadow");lane.mouseUp(mouse(center.translated(180,0),0));check(*d.project()==paired&&!d.message.isEmpty(),"invalid copy remains visible and commits nothing");d.message.clear();
    lane.clearSelection();lane.mouseDown(mouse({Arrangement::left+300.f,2.f},juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse({Arrangement::left+1.f,30.f},juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse({Arrangement::left+1.f,30.f},0));lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->sections.empty(),"group Backspace atomic delete");d.action(10);check(*d.project()==paired,"group delete one Undo");d.app.remove_section(chorus);d.refresh();check(*d.project()==initial,"temporary group fixture restored");(void)second;
    for(auto* component:{static_cast<juce::Component*>(a.markers.get()),static_cast<juce::Component*>(a.sections.get()),static_cast<juce::Component*>(a.chords.get())}){bool plus=false;for(auto* child:component->getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(child))if(b->getButtonText()=="+"){plus=true;check(b->getX()==208&&b->getWidth()==34,"uniform lane add button bounds");}check(plus,"uniform plus button");}
    // A touching edge overrides coarse Snap using the raw pointer, including off-grid bounds.
    d.app.add_section("Off grid",2*mrs::ppq+80,3*mrs::ppq+80);d.refresh();const auto offGrid=d.project()->sections.back();a.pixelsPerSecond=600;d.snap=true;lane.clearSelection();const auto largeCenter=lane.sectionRect(source).getCentre();lane.mouseDown(mouse(largeCenter,alt));lane.mouseDrag(mouse(largeCenter.translated(325,0),alt));lane.mouseUp(mouse(largeCenter.translated(325,0),0));check(d.project()->sections.size()==3&&d.project()->sections[1].end==offGrid.start,"off-grid touching edge overrides coarse Snap");d.action(10);d.app.remove_section(offGrid);a.pixelsPerSecond=120;d.refresh();check(*d.project()==initial,"off-grid fixture restored");
    const auto revision=d.app.services().projects->state().revision;
    constexpr std::array<int,6> heights{24,33,24,32,32,32};const std::array<juce::Component*,6> lanes{a.markers.get(),a.sections.get(),a.chords.get(),a.tempos.get(),a.meters.get(),a.keys.get()};
    for(int mask=0;mask<64;++mask){for(int i=0;i<6;++i)a.setLaneVisible(i,(mask&(1<<i))!=0);int y=20;for(int i=0;i<6;++i){check(lanes[i]->isVisible()==((mask&(1<<i))!=0)&&a.laneButtons[i]->getToggleState()==lanes[i]->isVisible(),"lane toggle visibility");if(lanes[i]->isVisible()){check(lanes[i]->getY()==y&&lanes[i]->getHeight()==heights[i],"lane compact geometry");y+=heights[i];}}
        check(a.headerHeight()==y&&a.rowsBody.getY()==y,"dynamic rows header");const auto clip=a.clipRect(d.project()->clips.front());check(clip.getY()==y+1&&a.trackAt(clip.getCentreY())==0&&a.clipAt(clip.getCentre())==d.project()->clips.front().id,"clip paint/hit follows hidden lanes");check(ViewSettings::decode(d.view.encode()).musicalLanes==mask,"lane visibility preferences roundtrip");
    }
    check(d.app.services().projects->state().revision==revision&&*d.project()==initial,"visibility never edits project/history");
    a.laneButtons[0]->onClick();check(!a.markers->isVisible(),"icon click toggles lane");a.laneButtons[0]->onClick();
    lane.mouseDoubleClick(mouse(center,juce::ModifierKeys::leftButtonModifier));check(lane.renameEditor()!=nullptr,"rename before hiding");a.setLaneVisible(1,false);check(lane.renameEditor()==nullptr&&!lane.hasSelection(),"hide cancels inline rename/selection");referencePreview(d,"arranger80-lanes-hidden");a.setLaneVisible(1,true);referencePreview(d,"arranger80-lanes");
    auto old=juce::JSON::parse(d.view.encode());old.getDynamicObject()->removeProperty("musicalLanes");old.getDynamicObject()->removeProperty("keyLaneVisible");check(ViewSettings::decode(juce::JSON::toString(old)).musicalLanes==63,"legacy view settings show all lanes");
    bool rejected=false;old.getDynamicObject()->setProperty("musicalLanes",32);try{ViewSettings::decode(juce::JSON::toString(old));}catch(...){rejected=true;}check(rejected,"invalid lane mask rejected");
}

void unifiedLaneUpd2Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};Desktop d(true);d.app.new_project();d.setVisible(true);d.refresh(true);auto& a=*d.arrangement;a.pixelsPerSecond=120;d.snap=false;
    d.app.add_chord("Am",0,mrs::ppq);d.app.add_chord("C",3*mrs::ppq,4*mrs::ppq);d.app.add_marker("A",0);d.app.add_marker("B",3*mrs::ppq);d.refresh();const auto initial=*d.project();
    const auto test=[&](auto& lane,auto rect,auto values){
        const auto mouse=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
        const int left=juce::ModifierKeys::leftButtonModifier,shift=left|juce::ModifierKeys::shiftModifier,alt=left|juce::ModifierKeys::altModifier;const auto first=rect(values.front()).getCentre(),second=rect(values.back()).getCentre();
        lane.mouseDown(mouse(first,left));lane.mouseUp(mouse(first,0));lane.mouseDown(mouse(second,shift));lane.mouseUp(mouse(second,0));check(lane.selectionCount()==2,"unified Shift group selection");lane.mouseDown(mouse(second,shift));check(lane.selectionCount()==1,"unified Shift toggle off");
        lane.clearSelection();lane.mouseDown(mouse({Arrangement::left+450.f,1.f},left));lane.mouseDrag(mouse({Arrangement::left+1.f,23.f},left));lane.mouseUp(mouse({Arrangement::left+1.f,23.f},0));check(lane.selectionCount()==2,"unified marquee selection");
        lane.mouseDown(mouse(first,alt));lane.mouseDrag(mouse(first.translated(360,0),alt));check(*d.project()==initial&&lane.dragging(),"unified copy preview no publication");referencePreview(d,std::is_same_v<std::decay_t<decltype(values.front())>,mrs::Chord>?"unified-chord-shadow":"unified-marker-shadow");lane.mouseUp(mouse(first.translated(360,0),0));check(d.message.isEmpty()&&lane.selectionCount()==2,"unified group Alt-copy selects new IDs");d.action(10);check(*d.project()==initial,"unified group copy one Undo");d.action(11);d.action(10);
        lane.clearSelection();lane.mouseDown(mouse(first,alt));lane.mouseDrag(mouse(first.translated(-1000,0),alt));lane.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));lane.mouseUp(mouse(first.translated(-1000,0),0));check(*d.project()==initial,"unified negative/Escape safe");
        lane.mouseDown(mouse(first,left));lane.mouseUp(mouse(first,0));lane.mouseDown(mouse(second,shift));lane.mouseUp(mouse(second,0));d.action(45);check(lane.selectionCount()==2,"unified toolbar Duplicate group");d.action(10);check(*d.project()==initial,"unified Duplicate Undo");
        lane.clearSelection();lane.mouseDown(mouse(first,left));lane.mouseUp(mouse(first,0));lane.mouseDown(mouse(second,shift));lane.mouseUp(mouse(second,0));lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));d.action(10);check(*d.project()==initial,"unified group Delete Undo");
    };
    test(*a.chords,[&](const auto& c){return a.chords->chordRect(c);},initial.chords);
    test(*a.markers,[&](const auto& m){return juce::Rectangle<float>{a.markers->xAt(m.tick),1,6,22};},initial.markers);
    const auto closeId=d.app.add_marker("Close",mrs::ppq);d.refresh();auto& markers=*a.markers;markers.clearSelection();const auto markerMouse=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&markers,&markers,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};markers.mouseDown(markerMouse({900,23},juce::ModifierKeys::leftButtonModifier));markers.mouseDrag(markerMouse({315,1},juce::ModifierKeys::leftButtonModifier));markers.mouseUp(markerMouse({315,1},0));check(markers.selectionCount()==2,"marquee uses visible shortened marker badge bounds");markers.clearSelection();const auto close=*std::find_if(d.project()->markers.begin(),d.project()->markers.end(),[&](const auto& m){return m.id==closeId;});d.app.remove_marker(close);d.refresh();
    auto& lane=*a.chords;auto chord=initial.chords.front();const auto p=lane.chordRect(chord).getCentre();const auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    lane.mouseDown(mouse(p,juce::ModifierKeys::rightButtonModifier));const auto pump=[](){for(int n=0;n<15;++n){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};pump();check(lane.colorMenu()!=nullptr,"chord popup palette exists");referencePreview(*lane.colorMenu()->getTopLevelComponent(),"unified-chord-colors");bool clicked=false;for(auto* child:lane.colorMenu()->getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(child))if(b->getName()=="Teal"){b->onClick();clicked=true;break;}pump();check(clicked&&d.project()->chords.front().color==0x287B89u,"chord palette stores RGB");d.action(10);check(!d.project()->chords.front().color,"chord color Undo exact");d.action(11);referencePreview(d,"unified-lanes-upd2");
}

void browserFocus263Smoke(juce::Component& browser,juce::Component& results){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.addChildComponent(browser);
    check(!d.shortcutAllowedFor(&results),"Real library results block parent transport key-state routing");
    juce::Component inner;results.addChildComponent(inner);
    check(!d.shortcutAllowedFor(&inner),"Nested result rows inherit browser keyboard scope");
    check(d.shortcutAllowedFor(d.arrangement.get()),"Arrange retains its transport keyboard scope");
    results.removeChildComponent(&inner);d.removeChildComponent(&browser);
}

void wavDrop263Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project();d.setSize(1200,900);d.refresh(true);d.snap=true;
    const auto root=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-wav263","",false);
    check(root.createDirectory().wasOk(),"WAV drag fixture directory");
    struct Clean{juce::File file;~Clean(){file.deleteRecursively();}}clean{root};
    d.browser->showFiles(true);
    d.browser->navigate(root);
    const auto toggleBrowser=juce::KeyPress(juce::KeyPress::F5Key);
    check(d.keyPressed(toggleBrowser)&&!d.browser->isVisible(),"F5 closes the Studio browser");
    check(d.keyPressed(toggleBrowser)&&d.browser->isVisible(),"F5 reopens the Studio browser");
    auto* folder=dynamic_cast<juce::TextEditor*>(d.browser->findChildWithID("browser-folder-path"));
    check(folder&&folder->isVisible()&&folder->getText()==root.getFullPathName(),
          "Reopening the Studio browser preserves the Files tab and folder");
    const auto* bookmarkButton=d.browser->findChildWithID("browser-bookmarks");
    check(bookmarkButton&&bookmarkButton->isVisible(),"Files exposes its Bookmarks menu");
    const auto selectMenuItem=[](const juce::PopupMenu& menu,const juce::String& label){
        for(juce::PopupMenu::MenuItemIterator it(menu);it.next();){
            const auto& item=it.getItem();
            if(item.text==label&&item.isEnabled&&item.action){
                item.action();
                return true;
            }
        }
        return false;
    };
    check(selectMenuItem(d.browser->bookmarkMenu(),"Add current folder"),"Current folder can be bookmarked");
    check(!selectMenuItem(d.browser->bookmarkMenu(),"Add current folder"),"Duplicate bookmark is disabled");
    d.view=ViewSettings::decode(d.view.encode());
    check(d.view.fileBrowserBookmarks.size()==1&&d.view.fileBrowserBookmarks[0]==root.getFullPathName(),
          "Bookmark survives the view settings round trip");
    d.browser->navigate(root.getParentDirectory());
    check(selectMenuItem(d.browser->bookmarkMenu(),root.getFullPathName())&&folder->getText()==root.getFullPathName(),
          "Choosing a saved bookmark opens its folder");
    const auto bookmarksMenu=d.browser->bookmarkMenu();
    bool removed=false;
    for(juce::PopupMenu::MenuItemIterator it(bookmarksMenu);it.next();){
        const auto& item=it.getItem();
        if(item.text=="Remove bookmark"&&item.subMenu)
            removed=selectMenuItem(*item.subMenu,root.getFullPathName());
    }
    check(removed&&d.view.fileBrowserBookmarks.isEmpty(),"A bookmark can be removed without changing the folder");
    check(folder->getText()==root.getFullPathName()&&root.isDirectory(),"Removing a bookmark leaves the folder intact");
    juce::StringArray files;
    for(const auto* name:{"A.wav","B.wav"}){
        const auto file=root.getChildFile(name);files.add(file.getFullPathName());
        mrs::audio::Recorder recorder(std::filesystem::path(file.getFullPathName().toWideCharPointer()),44100,0,{0});
        std::vector<float> pcm(44100,.1f);recorder.capture(pcm.data(),1,44100,0);recorder.finish();
    }
    auto& a=*d.arrangement;a.pixelsPerSecond=120.;a.horizontal=17.;const int x=513,y=a.headerHeight()+20;
    const auto waitGhost=[&]{for(int i=0;i<500;++i){if(a.wavDropRects().size()==2)return;juce::Thread::sleep(2);}throw std::runtime_error("WAV drag metadata timed out");};
    a.fileDragMove(files,x,y);waitGhost();auto ghosts=a.wavDropRects();
    PlayheadLine* cursor=nullptr;for(auto* child:a.getChildren())if(auto* line=dynamic_cast<PlayheadLine*>(child))cursor=line;
    check(cursor&&!cursor->isVisible(),"WAV drag hides the vertical transport line");
    check(std::abs(ghosts[0].getWidth()-120.f)<.01f&&ghosts[1].getY()>ghosts[0].getY()&&ghosts[1].getX()==ghosts[0].getX(),"Empty Arrange WAV ghosts preserve duration through SRC and create separate tracks");
    referencePreview(d,"library261-wav-drop");
    const auto start=a.sampleAt(static_cast<float>(x));
    a.filesDropped(files,x,y);check(a.wavDropRects().empty()&&cursor->isVisible(),"WAV drop clears preview and restores transport cursor");
    check(a.pendingWavDropRects()==ghosts&&d.project()->clips.empty(),"Drop immediately replaces drag ghosts with pending import clips without publishing a fake project edit");
    a.fileDragExit(files);d.refresh(true);check(a.pendingWavDropRects()==ghosts,"Drag exit and UI refresh cannot hide queued import clips");
    referencePreview(d,"library261-wav-import-pending");
    for(int i=0;i<1000&&d.app.wav_import_status().busy;++i){d.app.poll();juce::Thread::sleep(2);}
    check(!d.app.wav_import_status().busy&&d.project()->clips.size()==2,"WAV drop imports asynchronously");
    check(a.pendingWavDropRects().empty(),"Pending import hands over to real project clips");
#if defined(MRS_PROJECT_IMPORT_UI)
    {
        const auto mp3=root.getChildFile("browser.MP3");
        const auto result=mrs::audio::export_mp3(std::filesystem::path(mp3.getFullPathName().toWideCharPointer()),44100,44100,
            [](const mrs::audio::OfflineRenderCallbacks& cb){
                std::vector<float> signal(88200);
                for(size_t i=0;i<signal.size();++i)signal[i]=.4f*static_cast<float>(std::sin((i/2)*.062));
                cb.write_stereo(signal);
                return mrs::audio::OfflineRenderResult{true,44100,.4f};
            });
        check(result.completed,"encode MP3 drop fixture");
        d.refresh(true);
        const auto before=*d.project();
        const auto tick=a.sampleAt(static_cast<float>(x+73));
        d.browser->navigate(root);
        d.browser->directory.refresh();
        for(int i=0;i<1000&&!d.browser->selectedSamples().contains(mp3.getFullPathName());++i){
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}
            d.browser->fileTree.setSelectedFile(mp3);juce::Thread::sleep(2);
        }
        juce::DragAndDropTarget::SourceDetails drop("mrs-sample-files",&d.browser->fileTree,{x+73,y});
        check(d.browser->selectedSamples().contains(mp3.getFullPathName())&&a.isInterestedInDragSource(drop),"browser selects MP3");
        a.fileDragMove(d.browser->selectedSamples(),x+73,y);
        for(int i=0;i<1000&&a.wavDropRects().empty();++i)juce::Thread::sleep(2);
        check(a.wavDropRects().size()==1,"MP3 drag preview");
        a.itemDropped(drop);
        for(int i=0;i<3000&&d.app.wav_import_status().busy;++i){d.app.poll();juce::Thread::sleep(2);}
        check(d.project()->clips.size()==3&&d.project()->clips.back().start==tick&&
              d.project()->clips.back().track==before.clips.front().track&&
              d.project()->clips.back().length>before.sample_rate*9/10,"MP3 imported on target track at drop position");
        check(d.app.undo()&&*d.project()==before,"MP3 drop Undo");
    }
#endif
    check(d.project()->clips.front().start==start&&d.project()->clips.front().length==d.project()->sample_rate,"WAV ghost matches imported start and SRC length");
    d.refresh(true);a.fileDragMove(files,x,y);waitGhost();ghosts=a.wavDropRects();
    check(ghosts[0].getY()==ghosts[1].getY()&&std::abs(ghosts[1].getX()-ghosts[0].getRight())<.01f,"Existing audio track previews sequential WAVs");
    a.fileDragExit(files);check(a.wavDropRects().empty(),"Drag exit clears WAV ghosts");
    a.fileDragMove(files,x,a.headerHeight()-1);check(a.wavDropRects().empty(),"No WAV ghost above ruler");a.fileDragExit(files);
    const auto beforeCancel=*d.project();a.filesDropped(files,x,y);
    check(a.pendingWavDropRects().size()==2,"Quick drop without metadata still shows loading clips");
    d.app.cancel_wav_import();check(a.pendingWavDropRects().empty()&&*d.project()==beforeCancel,"Escape cancellation clears pending clips without a project edit");
    a.filesDropped({root.getChildFile("missing.wav").getFullPathName()},x,y);
    for(int i=0;i<1000&&d.app.wav_import_status().busy;++i){d.app.poll();juce::Thread::sleep(2);}
    check(a.pendingWavDropRects().empty()&&*d.project()==beforeCancel&&d.app.wav_import_status().message.starts_with("WAV import failed:"),"Failed import removes loading clips and preserves the project");
    a.filesDropped(files,x,y);d.app.new_project();
    check(a.pendingWavDropRects().empty()&&d.project()->clips.empty(),"Pending import cannot enter another project");
    // Use the real Browser/Arrangement dispatch, not just GrooveBrowser::takeDrag.
    const auto source=root.getChildFile("Groove.briff"),library=root.getChildFile("Grooves");
    check(source.replaceWithText(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="2"><Note Begin="17" End="61" NoteID="48" Velocity="65" Articulation="Sus"/></String></Riff>)"),"Write isolated Groove note");
    const std::atomic<bool> cancel{false};check(groove_riff::importLibrary(library,source,{},cancel).imported==1,"Import drag fixture");
    const auto track=d.app.add_instrument_track("Groove target");d.setSize(1200,900);d.setVisible(true);d.refresh(true);
    d.browser->groovePanel=std::make_unique<GrooveBrowser>(library,[](bool,auto){},[&]{return GrooveBrowser::Target{d.project(),track};},[](const auto&,auto,const auto&,mrs::audio::RiffPreviewOptions){return false;},[](bool){},[]{return mrs::audio::RiffPreviewState{};});
    auto* grooveView=d.browser->groovePanel.get();d.browser->addChildComponent(grooveView);d.browser->showGrooves();
    juce::ListBox* grooveList=nullptr;for(auto* child:grooveView->getChildren())if(auto* box=dynamic_cast<juce::ListBox*>(child))grooveList=box;
    check(grooveList&&juce::DragAndDropContainer::findParentDragContainerFor(grooveList)==static_cast<juce::DragAndDropContainer*>(&d),"Groove ListBox uses native Desktop drag container");check(!d.shortcutAllowedFor(grooveList)&&d.shortcutAllowedFor(&a),"Grooves list owns Space; arranger transport remains available");
    for(int dispatch=0;dispatch<1000&&grooveView->getNumRows()==0;++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(2);}
    check(grooveView->getNumRows()==1,"Groove browser loads its imported source");
    juce::Label* instrumentLabel=nullptr;int comboCount=0;
    for(auto* child:grooveView->getChildren()){
        if(dynamic_cast<juce::ComboBox*>(child))++comboCount;
        if(auto* label=dynamic_cast<juce::Label*>(child);label&&label->getTitle()=="Instrument on selected track")instrumentLabel=label;
    }
    check(comboCount==1,"Groove header has only the folder selector");
    check(instrumentLabel!=nullptr,"Groove instrument label exists");
    check(instrumentLabel->getText()=="No instrument loaded","Groove header identifies selected instrument track with no plugin");
    check(!grooveList->getListBoxModel()->mayDragToExternalWindows(),"Groove drag remains inside Studio");
    grooveList->selectRow(0);auto drag=[&](juce::Point<int> targetPoint){return juce::DragAndDropTarget::SourceDetails(grooveList->getListBoxModel()->getDragSourceDescription(grooveList->getSelectedRows()),grooveList,targetPoint);};
    const auto beforeGroove=*d.project();const auto beforeRevision=d.app.services().projects->state().revision;
    const auto point=juce::Point<int>{513,a.headerHeight()+20};
    auto details=drag(point);check(a.isInterestedInDragSource(details),"Arrangement accepts Groove ListBox payload");
    auto* actualTarget=static_cast<juce::DragAndDropTarget*>(nullptr);
    const auto unresolved=juce::DragAndDropTarget::SourceDetails(details.description,grooveList,{});
    for(auto* hit=d.getComponentAt(d.arrangeArea.getTopLeft()+point);hit;hit=hit->getParentComponent())if(auto* candidate=dynamic_cast<juce::DragAndDropTarget*>(hit);candidate&&candidate->isInterestedInDragSource(unresolved)){actualTarget=candidate;break;}
    check(actualTarget==&a,"JUCE recognizes Arrangement as Groove drop target");
    a.itemDragMove(details);check(a.midiDropRects().size()==1&&a.midiDropRects().front().getWidth()>2.f,"Groove drag shows duration-matched placement ghost");
    const auto tick=mrs::Timeline(beforeGroove.time,beforeGroove.sample_rate).to_ticks(a.sampleAt(static_cast<float>(point.x)));
    a.itemDropped(details);
    check(d.project()->clips.size()==1&&!d.browser->hasGrooveDrag()&&a.midiDropRects().empty(),"Groove drop creates clip and clears drag");
    const auto& clip=d.project()->clips.front();
    check(clip.track==track&&clip.midi&&clip.midi->start==tick&&clip.midi->notes.size()==1&&clip.midi->notes.front().start==34&&clip.midi->notes.front().pitch==48&&d.app.services().projects->state().revision==beforeRevision+1,"Groove drop preserves exact MIDI and placement in one command");
    const auto afterGroove=*d.project();const auto installed=std::ranges::find(afterGroove.tracks,track,&mrs::Track::id);
    check(installed!=afterGroove.tracks.end()&&!installed->articulations&&clip.midi->articulations.empty(),"Drop without a map keeps ordinary MIDI notes and does not install a map");
    check(d.app.undo()&&*d.project()==beforeGroove&&d.app.redo()&&*d.project()==afterGroove,"Groove drop Undo/Redo without map assignment");
    a.itemDropped(drag({513,10}));check(!d.browser->hasGrooveDrag()&&*d.project()==afterGroove,"Invalid Groove destination does not mutate project or retain stale payload");
    d.browser->showFiles(false);d.browser->groovePanel.reset();
}

void midiGrooveDropSmoke(const juce::File& fixture){
    const auto check=[](bool ok,const char* why){if(!ok)throw std::runtime_error(why);};
    check(fixture.existsAsFile(),"Missing VST3 fixture");
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-groove-drop","",false);
    check(folder.createDirectory().wasOk(),"Cannot create groove drop fixture directory");
    struct Cleanup{juce::File folder;~Cleanup(){folder.deleteRecursively();}} cleanup{folder};
    const auto plugin=folder.getChildFile("instrument.vst3");
    check(fixture.copyFileTo(plugin),"Cannot copy instrument fixture");
    const auto groove=folder.getChildFile("Groove.mid");
    const unsigned char midi[]{0x4d,0x54,0x68,0x64,0,0,0,6,0,0,0,1,1,0xe0,0x4d,0x54,0x72,0x6b,0,0,0,13,0,0x99,36,100,0x83,0x60,0x89,36,0,0,0xff,0x2f,0};
    check(groove.replaceWithData(midi,sizeof(midi)),"Cannot write MIDI groove");
    Desktop owner(true);
    owner.app.new_project();
    const auto track=owner.app.add_instrument_track("Groove source");
    const auto descriptors=mrs::processing::probe_vst3(plugin.getFullPathName().toStdString());
    check(!descriptors.empty(),"Cannot probe instrument fixture");
    mrs::NativeInsert instrument;
    instrument.id=mrs::new_id();instrument.kind=mrs::InsertKind::vst3;
    instrument.plugin_path=descriptors.front().path;instrument.class_id=descriptors.front().class_id;
    instrument.plugin_name=descriptors.front().name;
    owner.app.set_inserts(track,{instrument});
    owner.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});
    owner.setSize(1200,850);owner.addToDesktop(0);owner.setVisible(true);owner.refresh(true);
    owner.openInsert(track,instrument.id);
    check(owner.message.isEmpty()&&!owner.windows.empty(),"Cannot open source plug-in editor");
    juce::Component::SafePointer<EditorWindow> editor(owner.windows.back().get());
    check(editor&&editor->isVisible()&&editor->getPeer()&&static_cast<bool>(editor->getProperties()["mrs-native-editor"]),
          "Fixture did not open a native VST3 editor");
    const auto peer=editor->getPeer()->getNativeHandle();
    const auto bounds=editor->getBounds();
    const auto generation=owner.app.insert_generation();
    const auto remainsOpen=[&]{
        check(editor&&editor->isVisible()&&editor->getPeer()&&editor->getPeer()->getNativeHandle()==peer
              &&editor->getBounds()==bounds&&owner.app.insert_generation()==generation,
              "MIDI drop closed or recreated the source plug-in editor");
    };
    auto& arrange=*owner.arrangement;
    const auto firstY=arrange.headerHeight()+20;
    arrange.filesDropped({groove.getFullPathName()},500,firstY);
    check(owner.message.isEmpty()&&owner.project()->clips.size()==1&&owner.project()->clips.front().track==track,
          "MIDI drop did not add the groove to the instrument track");
    remainsOpen();
    const auto below=arrange.headerHeight()+arrange.contentHeight+20;
    arrange.filesDropped({groove.getFullPathName()},500,below);
    check(owner.message.isEmpty()&&owner.project()->tracks.size()==2&&owner.project()->clips.size()==2,
          "MIDI drop into empty space did not append an instrument track");
    remainsOpen();
    const auto invalid=folder.getChildFile("Invalid.mid");
    check(invalid.replaceWithText("not MIDI"),"Cannot write malformed MIDI fixture");
    arrange.filesDropped({invalid.getFullPathName()},500,firstY);
    check(owner.message.isNotEmpty()&&owner.project()->clips.size()==2,"Malformed MIDI should preserve the project");
    remainsOpen();
    owner.closeEditors();
    owner.app.disconnect();
    owner.removeFromDesktop();
}

void midiImport149Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};Desktop d(true);d.app.new_project();d.refresh(true);
    const auto root=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-midi-ui","",false);check(root.createDirectory().wasOk(),"MIDI UI temp directory");
    struct Clean{juce::File file;~Clean(){file.deleteRecursively();}}clean{root};const auto file=root.getChildFile("Keys.mid");
    const unsigned char raw[]={0x4d,0x54,0x68,0x64,0,0,0,6,0,0,0,1,1,0xe0,0x4d,0x54,0x72,0x6b,0,0,0,13,0,0x90,60,100,0x83,0x60,0x80,60,0,0,0xff,0x2f,0};check(file.replaceWithData(raw,sizeof(raw)),"MIDI UI fixture");
    juce::StringArray files{file.getFullPathName()};check(d.arrangement->isInterestedInFileDrag(files),"MIDI external drop accepted");
    d.browser->navigate(root);d.browser->showFiles(true);
    juce::FileTreeComponent* fileTree=nullptr;for(auto* child:d.browser->getChildren())if(auto* tree=dynamic_cast<juce::FileTreeComponent*>(child))fileTree=tree;check(fileTree!=nullptr,"Files tree available");fileTree->setSelectedFile(file);
    for(int dispatch=0;dispatch<100&&d.browser->selectedSamples().isEmpty();++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(10);}
    check(d.browser->selectedSamples()==files,"Files browser displays and selects MIDI");
    d.arrangement->fileDragMove(files,500,Arrangement::header+20);const auto rects=d.arrangement->midiDropRects();check(rects.size()==1&&rects[0].getWidth()>2,"MIDI ghost has real duration");referencePreview(d,"midi-drop-shadow");
    const auto before=*d.project();d.arrangement->filesDropped(files,500,Arrangement::header+20);check(d.message.isEmpty()&&d.project()->tracks.size()==1&&d.project()->clips.size()==1&&d.project()->clips[0].midi&&d.arrangement->midiDropRects().empty(),"MIDI drop creates track and clears ghost");
    const auto assigned=*d.project();d.action(10);check(*d.project()==before,"MIDI UI single Undo");d.action(11);check(*d.project()==assigned,"MIDI UI Redo");
    d.arrangement->fileDragMove(files,650,Arrangement::header+20);check(d.arrangement->midiDropRects()[0].getY()==rects[0].getY(),"MIDI ghost targets existing instrument row");d.arrangement->filesDropped(files,650,Arrangement::header+20);check(d.project()->tracks.size()==1&&d.project()->clips.size()==2,"MIDI drop reuses existing track");
    d.arrangement->fileDragExit(files);check(d.arrangement->midiDropRects().empty(),"MIDI drag exit clears ghost");
    const auto revision=d.app.services().projects->state().revision;auto details=juce::DragAndDropTarget::SourceDetails("mrs-sample-files",d.browser.get(),{50,50});check(d.mixer.front()->isInterestedInDragSource(details),"Mixer channel accepts MIDI browser drag");d.mixer.front()->itemDropped(details);
    for(int dispatch=0;dispatch<10;++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
    check(d.project()->tracks.size()==1&&d.project()->clips.size()==3&&d.app.services().projects->state().revision==revision+1,"Mixer MIDI drop imports at project start");

}

void navigation86Smoke(){
    auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    struct Clock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Navigation fixture",{"Mic"},{"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };
    Desktop d(true);d.app.connect(std::make_unique<Clock>(),{0,48000,128,{0},{0,1}});d.setSize(1200,900);d.setVisible(true);d.refresh(true);
    std::array<float,256> output{};std::array<float,128> input{};auto flush=[&]{d.app.engine()->process(input.data(),output.data(),128);d.app.poll();d.refresh();};
    const auto original=d.displayedMusical;d.action(35);check(d.displayedMusical==original,"navigation UI waits for ack");flush();check(d.displayedMusical.current_section&&d.displayedMusical.current_section->id==mrs::Id{"section-verse"},"section arrow ack");
    check(d.displayState().playback==mrs::PlaybackState::stopped,"navigation does not start playback");
    d.navigationMode.setSelectedId(2,juce::sendNotificationSync);
    for(auto* child:d.getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(child))if(b->getButtonText()=="Section >")b->onClick();
    flush();check(d.displayedMusical.current_marker&&d.displayedMusical.current_marker->id==mrs::Id{"cue-chorus"},"marker mode arrow");
    d.app.play();flush();d.action(48);flush();check(d.displayState().playback==mrs::PlaybackState::playing&&d.displayedMusical.current_marker->id==mrs::Id{"cue-chorus"},"marker previous restarts current anchor during play");
    d.app.musical().seek_marker({"cue-vocal"});flush();check(d.displayState().playback==mrs::PlaybackState::playing&&d.displayedMusical.current_marker->id==mrs::Id{"cue-vocal"},"marker ID seek preserves play");
    d.app.pause();flush();d.action(49);flush();check(d.displayState().playback==mrs::PlaybackState::paused,"marker seek preserves pause");
    const auto before=d.displayedMusical;while(d.app.engine()->enqueue({mrs::audio::ControlKind::pause})){}d.action(34);check(d.message.contains("queue full")&&d.displayedMusical==before,"queue full leaves UI at confirmed position");flush();
    referencePreview(d,"navigation86");
    d.app.stop();flush();d.app.set_track_armed(d.project()->tracks.front().id,true);auto settings=d.app.click_settings();settings.count_bars=1;d.app.set_click_settings(settings);flush();
    const auto file=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("mrs-navigation-"+juce::String(mrs::new_id().value)+".wav");
    struct Cleanup{juce::File file;~Cleanup(){file.deleteFile();}} cleanup{file};
    d.app.start_recording(std::filesystem::path(file.getFullPathName().toWideCharPointer()));flush();d.refresh();check(d.app.recording()&&!d.navigationMode.isEnabled(),"record count disables navigation UI");
    bool refused=false;const auto position=d.displayState().sample;try{d.app.musical().seek_marker({"cue-chorus"});}catch(const std::exception&){refused=true;}check(refused&&d.displayState().sample==position,"shared command recording guard");d.app.stop_recording();d.app.stop();flush();
}

void upd14Smoke(){
    auto check=[](bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);};
    Desktop d(true,true);d.action(1);d.setSize(1200,900);d.setVisible(true);d.setWorkspace(mrs::desktop::Workspace::mix);
    for(auto* child:d.getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child))if(button->getButtonText()=="+ Track"||button->getButtonText()=="+ Bus"||button->getButtonText()=="Del clip")check(!button->isVisible(),"upd14 toolbar controls removed");
    d.action(20);d.action(21);d.action(29);const auto fx=*d.selectedTrack;
    auto role=[&]{return d.project()->tracks.back().fx_channel;};check(role(),"FX role created");
    check(mrs::deserialize(mrs::serialize(*d.project()))==*d.project(),"FX role round trip");
    d.action(10);check(d.project()->tracks.size()==2,"FX add Undo");d.action(11);check(role(),"FX add Redo role");
    auto menu=d.channelMenu(fx);juce::PopupMenu::MenuItemIterator items(menu);bool del=false;while(items.next())if(items.getItem().itemID==23)del=items.getItem().text=="Del FX channel";check(del,"typed FX delete menu");
    d.selectedTrack=fx;d.action(23);check(d.project()->tracks.size()==2,"FX deletion");d.action(10);check(role(),"FX deletion Undo");
    d.app.set_track_output(d.project()->tracks.front().id,fx);d.selectedTrack=fx;d.action(23);d.action(10);check(d.project()->tracks.front().output==fx,"delete Undo restores routing");
    referencePreview(d,"upd14-mixer");
    const auto temp=juce::File::getSpecialLocation(juce::File::tempDirectory);const auto fixtureRoot=temp.getChildFile("mrs-upd14-"+juce::String(mrs::new_id().value));check(fixtureRoot.getParentDirectory()==temp&&!fixtureRoot.exists()&&fixtureRoot.createDirectory().wasOk(),"upd14 fixture scope");auto savedFile=fixtureRoot.getChildFile("Close.mrsproject");
    struct RemoveFixture{juce::File folder;~RemoveFixture(){folder.deleteRecursively();}} cleanup{fixtureRoot};
    d.saveFile(savedFile);savedFile=juce::File(juce::String(d.app.path().wstring().c_str()));d.app.rename_track(fx,"Dirty FX");

    d.action(8);check(juce::ModalComponentManager::getInstance()->getNumModalComponents()==1,"dirty Close asks save/discard/cancel");
    auto* alert=dynamic_cast<juce::AlertWindow*>(juce::ModalComponentManager::getInstance()->getModalComponent(0));check(alert!=nullptr,"close confirmation");alert->exitModalState(0);
    {const auto deadline=juce::Time::getMillisecondCounter()+30;while(juce::Time::getMillisecondCounter()<deadline){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}}check(!d.projectHomeVisible()&&d.project()->tracks.size()==3,"Close Cancel preserves project");
    d.action(8);alert=dynamic_cast<juce::AlertWindow*>(juce::ModalComponentManager::getInstance()->getModalComponent(0));check(alert!=nullptr,"close discard confirmation");alert->exitModalState(2);
    {const auto deadline=juce::Time::getMillisecondCounter()+30;while(juce::Time::getMillisecondCounter()<deadline){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}}check(d.projectHomeVisible()&&!d.canReturnToProject()&&d.project()->tracks.empty()&&d.app.path().empty(),"Close Discard releases project and goes home");
    d.openFile(savedFile);check(d.project()->tracks.back().fx_channel,"FX role actual file reopen");d.app.rename_track(fx,"Saved FX");
    d.action(8);alert=dynamic_cast<juce::AlertWindow*>(juce::ModalComponentManager::getInstance()->getModalComponent(0));check(alert!=nullptr,"close save confirmation");alert->exitModalState(1);
    {const auto deadline=juce::Time::getMillisecondCounter()+40;while(juce::Time::getMillisecondCounter()<deadline){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}}
    check(d.projectHomeVisible()&&!d.canReturnToProject(),"Close Save goes home");d.openFile(savedFile);check(d.project()->tracks.back().name=="Saved FX","Close Save persists changes");d.action(8);check(d.projectHomeVisible()&&!d.canReturnToProject(),"clean Close no prompt");

}

void projectHomeSmoke(){
    trackFolderSmoke();
    arrangeFinalGesturesSmoke();
    arrangeAudioSmoke();
    auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    juce::Component canvas;canvas.setSize(100,40);canvas.setVisible(true);float cursorX=10.25f;PlayheadLine line([&]{return juce::Rectangle<float>{cursorX,5.f,1.f,20.f};});canvas.addAndMakeVisible(line);line.update();auto first=canvas.createComponentSnapshot(canvas.getLocalBounds(),true,1.f,juce::SoftwareImageType{});check(first.getPixelAt(10,15).getAlpha()>0,"fractional cursor renders");cursorX=30.75f;line.update();auto moved=canvas.createComponentSnapshot(canvas.getLocalBounds(),true,1.f,juce::SoftwareImageType{});check(moved.getPixelAt(10,15).getAlpha()==0,"moving cursor clears old stripe");check(moved.getPixelAt(31,15).getAlpha()>0,"moving cursor paints new stripe");check(canvas.getComponentAt(31,15)==&canvas,"cursor does not intercept gestures");
    for(double rate:{44100.,48000.,96000.}){
        VisualTransport visual;mrs::audio::RealtimeState state;state.playback=mrs::PlaybackState::playing;
        check(visual.sample(state,rate,0)==0,"visual starts at audio head");state.sample=static_cast<mrs::Sample>(rate*.02);visual.sample(state,rate,20);
        const auto middle=visual.sample(state,rate,30);check(middle>0&&middle<state.sample,"visual interpolates between observed samples");
        check(visual.sample(state,rate,200)==state.sample,"stalled audio does not extrapolate");state.playback=mrs::PlaybackState::paused;state.sample=123;check(visual.sample(state,rate,201)==123,"Pause exact sample");
        state.playback=mrs::PlaybackState::playing;visual.sample(state,rate,202);state.sample=120;check(visual.sample(state,rate,203)==120,"backward Seek snaps");
        state.sample=static_cast<mrs::Sample>(rate*10);check(visual.sample(state,rate,204)==state.sample,"forward Seek snaps");state.loop=mrs::LoopRange{0,1000};state.sample=990;visual.sample(state,rate,205);state.sample=10;check(visual.sample(state,rate,206)==10,"loop wrap snaps instead of sweeping backward");
        state.playback=mrs::PlaybackState::stopped;state.sample=0;check(visual.sample(state,rate,207)==0,"Stop exact return");
        for(int frames:{128,256,2048}){visual.reset();state={};state.playback=mrs::PlaybackState::playing;double previous=0;for(int frame=0;frame<180;++frame){const double now=frame*1000./60;state.sample=static_cast<mrs::Sample>(std::floor(now*.001*rate/frames))*frames;const auto head=visual.sample(state,rate,now);check(std::isfinite(head)&&head>=previous&&head<=state.sample,"60Hz visual bounded monotonic for callback size");previous=head;}}
    }
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-home-upd6","",false);check(folder.createDirectory().wasOk(),"home temporary root");
    Desktop home(true,true);check(home.projectHomeVisible()&&home.project()->tracks.empty()&&!home.arrangement->isVisible(),"startup home without demo tracks");bool initialClose=false;home.confirmDiscard([&]{initialClose=true;});check(initialClose,"initial home has no invisible-project save prompt");
    home.app.new_project(48000,"First project");const auto a=folder.getChildFile("Projects/Album/First/First.mrsproject");home.app.save_project(std::filesystem::path(a.getFullPathName().toWideCharPointer()));
    home.app.new_project(48000,"Duplicate name");const auto b=folder.getChildFile("Projects/Album/Second/First.MRSPROJECT");home.app.save_project(std::filesystem::path(b.getFullPathName().toWideCharPointer()));
    check(folder.getChildFile("directory.mrsproject").createDirectory().wasOk(),"folder with project suffix");check(folder.getChildFile("notes.txt").replaceWithText("not a project"),"home unrelated file fixture");
    auto found=findHomeProjects(folder);check(found.error.isEmpty()&&found.files.size()==2&&found.files[0].relative!=found.files[1].relative,"recursive case-insensitive files only, duplicates retained");
    home.home->scanRoot(folder);for(int attempt=0;attempt<200&&home.home->loading();++attempt){std::this_thread::sleep_for(std::chrono::milliseconds(5));home.home->pollScan();}check(!home.home->loading()&&home.home->projectCount()==2,"asynchronous library scan");
    for(auto* c:home.home->getChildren())if(c->getComponentID()=="home-search"){auto* search=dynamic_cast<juce::TextEditor*>(c);search->setText("Second",false);search->onTextChange();check(home.home->projectCount()==1,"home filter matches relative path");search->clear();search->onTextChange();}
    for(auto size:std::array<juce::Point<int>,2>{juce::Point<int>{1200,700},juce::Point<int>{1400,850}}){home.setSize(size.x,size.y);for(float scale:{1.f,1.25f,1.5f,2.f}){auto image=home.createComponentSnapshot(home.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-home-"+juce::String(size.x)+"-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"home preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(image,*stream),"home snapshot");}}
    juce::ListBox* homeList=nullptr;for(auto* child:home.home->getChildren())if(child->getComponentID()=="home-project-list")homeList=dynamic_cast<juce::ListBox*>(child);
    check(homeList&&homeList->getMouseCursor()==juce::MouseCursor(juce::MouseCursor::NormalCursor),"home list blank area has normal cursor");
    check(homeList->getListBoxModel()->getNumRows()==1&&homeList->getListBoxModel()->getNameForRow(0).endsWith("Album"),"only actual groups, initially closed");
    home.home->openRow(0);
    check(homeList->getListBoxModel()->getNumRows()==3,"group contains projects without wrapper directories");
    int projectRow=0;
    while(projectRow<homeList->getListBoxModel()->getNumRows()&&!homeList->getListBoxModel()->getNameForRow(projectRow).endsWithIgnoreCase("First.mrsproject"))++projectRow;
    check(projectRow==1&&projectRow<homeList->getListBoxModel()->getNumRows(),"HOME hierarchy above first project");
    {
        auto& page=*home.home;
        const int parent=projectRow-1;
        const auto dir=page.projects[page.visible[parent]].file;
        check(dir==a.getParentDirectory().getParentDirectory(),"project resources excluded from folder rows");
        page.openRow(parent);
        check(page.getNumRows()==1,"collapse project folder");
        page.openRow(parent);
        auto sibling=page.projects[page.visible[projectRow]];
        sibling.file=dir.getChildFile("Alpha.mrsproject");
        sibling.relative=sibling.file.getRelativePathFrom(folder);
        sibling.modified+=1000;
        const auto other=page.projects[0].file==b?0:1;
        const auto originalTime=page.projects[other].modified;
        page.projects[other].modified=page.projects[1-other].modified-1000;
        sibling.modified=page.projects[1-other].modified+1000;
        page.projects.insert(page.projects.begin()+page.fileCount,sibling);
        ++page.fileCount;
        for(int order=0;order<4;++order){
            page.order=order;page.applyFilter();
            check(page.projects[page.visible[parent]].file==dir&&
                  page.projects[page.visible[order%2==0?projectRow:projectRow+2]].file==sibling.file&&
                  page.projects[page.visible[order%2==0?projectRow+1:projectRow]].file==(order==1?b:a),"four sort modes within folder");
        }
        page.projects[other].modified=originalTime;
        page.projects.erase(page.projects.begin()+ --page.fileCount);
        page.order=0;page.applyFilter();
        const auto cover=juce::File::getCurrentWorkingDirectory().getChildFile("juce-home-1200-100-preview.png");
        page.settings=folder.getChildFile("home-test.xml");
        page.covers[dir.getFullPathName()]=cover.getFullPathName();
        page.view.onClick();page.sort.onClick();page.flushWrites();
        page.cards=false;page.order=0;page.covers.clear();page.restoreSettings();
        check(page.cards&&page.order==1&&page.covers[dir.getFullPathName()]==cover.getFullPathName(),"restore cover, sort and view");
        page.settings=juce::File();
        page.rescan();
        for(int n=0;n<400&&page.loading();++n){juce::Thread::sleep(5);page.pollScan();}
        check(!page.loading()&&page.projects[page.visible[parent]].image.isValid(),"load assigned folder cover");
        check(page.tile(0).getWidth()*9==page.tile(0).getHeight()*16,"16:9 folder");
        page.openRow(0);
        check(page.back.isVisible()&&page.visible.size()==2&&page.getNumRows()==1&&page.columns>=2,"group opens into project grid");
        check(page.tile(1).getWidth()*9==page.tile(1).getHeight()*16&&!page.tile(0).intersects(page.tile(1)),"16:9 projects");
        page.columnIndex=1;homeList->selectRow(0);
        check(page.itemAt(homeList->getSelectedRow())==1,"select second project in row");
        auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("home-cards.png").createOutputStream();
        check(stream!=nullptr,"create cards snapshot");stream->setPosition(0);stream->truncate();
        check(juce::PNGImageFormat().writeImageToStream(home.createComponentSnapshot(home.getLocalBounds()),*stream),"cards snapshot");
        page.back.onClick();check(page.visible.size()==1&&!page.back.isVisible(),"return to root group");
        page.view.onClick();page.order=0;page.applyFilter();
    }
    homeList->scrollToEnsureRowIsOnscreen(projectRow);
    auto* firstRow=homeList->getComponentForRowNumber(projectRow);check(firstRow!=nullptr,"home custom name row");
    auto* nameLink=dynamic_cast<juce::TextButton*>(firstRow->getChildComponent(0));
    check(nameLink&&nameLink->getComponentID()=="home-project-name"&&nameLink->getMouseCursor()==juce::MouseCursor(juce::MouseCursor::PointingHandCursor)&&nameLink->getWidth()<firstRow->getWidth()/2,"hand cursor is scoped to actual project name");
    const auto normalName=nameLink->createComponentSnapshot(nameLink->getLocalBounds(),true,1.f,juce::SoftwareImageType{});nameLink->setState(juce::Button::buttonOver);
    const auto hoverName=nameLink->createComponentSnapshot(nameLink->getLocalBounds(),true,1.f,juce::SoftwareImageType{});bool highlighted=false;
    for(int y=0;y<normalName.getHeight();++y)for(int x=0;x<normalName.getWidth();++x)highlighted=highlighted||normalName.getPixelAt(x,y)!=hoverName.getPixelAt(x,y);
    check(highlighted,"home filename highlights on hover");
    for(const float hoverScale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(hoverScale==1.f?"juce-home-hover-100-preview.png":"juce-home-hover-150-preview.png").createOutputStream();check(stream!=nullptr,"hover snapshot stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(home.createComponentSnapshot(home.getLocalBounds(),true,hoverScale,juce::SoftwareImageType{}),*stream);}nameLink->setState(juce::Button::buttonNormal);
    nameLink->onClick();const auto until=juce::Time::getMillisecondCounter()+30;while(juce::Time::getMillisecondCounter()<until){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}check(!home.projectHomeVisible()&&!home.app.path().empty()&&home.arrangement->isVisible(),"single filename click opens project via shared loading");
    home.saveFile(home.documentFile());
    const auto thumbnail=homeThumbnail(home.documentFile());
    for(int n=0;n<200&&!thumbnail.existsAsFile();++n)juce::Thread::sleep(5);
    const auto original=juce::ImageFileFormat::loadFrom(thumbnail);
    check(original.isValid()&&original.getBounds()==home.arrangement->getLocalBounds(),"full-size saved arrangement thumbnail");
    {
        const auto plain=folder.getChildFile("BrowserTest");
        const auto direct=plain.getChildFile("Projects/Song/Song.mrsproject");
        check(direct.getParentDirectory().createDirectory().wasOk()&&home.documentFile().copyFileTo(direct),"direct project fixture");
        const auto flat=findHomeProjects(plain);
        check(flat.folders.empty()&&flat.files.size()==1&&flat.files.front().group==plain,"skip standard Projects container");
        check(plain.deleteRecursively(),"remove direct project fixture");
    }
    home.showProjectHome(true);
    home.home->openSnapshot(home.documentFile());
    for(int n=0;n<400&&!home.home->snapshot;++n){
        MSG message{};
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
        juce::Thread::sleep(5);
    }
    auto* viewer=home.home->snapshot.get();
    check(viewer&&viewer->isVisible()&&viewer->getPeer()&&viewer->isResizable(),"open resizable native arrangement viewer");
    const auto initial=viewer->getContentComponent()->getLocalBounds();
    check(std::abs(initial.getWidth()-original.getWidth()*.30)<=1&&std::abs(initial.getHeight()-original.getHeight()*.30)<=1,"viewer starts at 30 percent");
    viewer->getConstrainer()->setBoundsForComponent(viewer,viewer->getBounds().withWidth(initial.getWidth()+100),false,false,false,true);
    auto enlarged=viewer->getContentComponent()->getLocalBounds();
    check(enlarged.getWidth()>initial.getWidth()&&std::abs(enlarged.getHeight()-double(enlarged.getWidth())*original.getHeight()/original.getWidth())<=1,"right edge scales image proportionally");
    {
        auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("home-arrangement.png").createOutputStream();
        check(stream!=nullptr,"viewer screenshot stream");stream->setPosition(0);stream->truncate();
        check(juce::PNGImageFormat().writeImageToStream(viewer->createComponentSnapshot(viewer->getLocalBounds()),*stream),"viewer screenshot");
    }
    viewer->closeButtonPressed();
    check(!viewer->isVisible()&&home.projectHomeVisible(),"closing preview leaves HOME visible");
    home.showProjectHome(false);
    check(!home.home->snapshot,"leaving HOME releases preview");
    const auto single=findHomeProjects(home.documentFile().getParentDirectory().getParentDirectory());
    check(single.folders.empty()&&single.files.size()==2&&std::any_of(single.files.begin(),single.files.end(),[&](const auto& item){
        return item.file==home.documentFile()&&item.image.isValid()&&item.group==folder.getChildFile("Projects/Album");
    }),"ungrouped projects shown directly with saved arrangement");
    home.openFile(home.documentFile());
    check(homeThumbnail(home.documentFile())==thumbnail,"reopen saved project");
    {
        const auto baseVersion=home.documentFile();const auto firstId=home.project()->id;
        const auto sharedMix=baseVersion.getSiblingFile("Mixdown").getChildFile("shared.wav");
        check(sharedMix.replaceWithText("mix fixture"),"shared mixdown fixture");
        home.app.add_audio_track("Version only");home.saveVersion("Alternative");
        const auto alternate=home.documentFile();
        check(alternate!=baseVersion&&alternate.getParentDirectory()==baseVersion.getParentDirectory()&&
              home.project()->id!=firstId&&!home.app.dirty(),"Save as Version switches current project");
        home.home->flushWrites();
        check(homeThumbnail(alternate).existsAsFile()&&homeThumbnail(baseVersion)==thumbnail&&thumbnail.existsAsFile(),
              "Each version owns its thumbnail");
        const auto versions=findHomeProjects(baseVersion.getParentDirectory());
        check(versions.files.size()==2&&std::all_of(versions.files.begin(),versions.files.end(),[&](const auto& item){
            return item.image.isValid()&&item.mixes.size()==1&&item.mixes.front()==sharedMix;
        }),"HOME lists versions separately with shared Mixdown and own previews");
        home.openFile(baseVersion);check(home.project()->id==firstId&&home.project()->tracks.empty(),"Original project unchanged");
    }
    home.action(6);check(home.projectHomeVisible()&&home.canReturnToProject(),"File Project home returns to library");for(auto* c:home.home->getChildren())if(c->getComponentID()=="home-resume"){check(c->isVisible(),"Resume available for loaded project");dynamic_cast<juce::TextButton*>(c)->onClick();}check(!home.projectHomeVisible(),"Resume returns to same project");home.action(6);const auto previous=home.app.path();home.run([&]{home.openFile(folder.getChildFile("missing.mrsproject"));});check(home.projectHomeVisible()&&home.app.path()==previous&&!home.message.isEmpty(),"missing project preserves session and library error");
    const auto bad=folder.getChildFile("corrupt.mrsproject");check(bad.replaceWithText("not a project"),"corrupt fixture");home.run([&]{home.openFile(bad);});check(home.projectHomeVisible()&&home.app.path()==previous&&!home.message.isEmpty(),"corrupt project preserves loaded session");
    home.action(1);check(!home.projectHomeVisible()&&home.app.path().empty()&&home.project()->tracks.empty(),"New project leaves home with empty workspace");
    auto map=home.project()->time;map.tempos={{0,120},{mrs::ppq,60},{2*mrs::ppq,180}};home.app.set_time_map(map);home.app.seek(36025);std::array<float,256> silence{};home.app.engine()->process(nullptr,silence.data(),128);check(std::abs(home.visualTick()-1200.5)<.001,"visual MIDI position keeps fractional ticks across tempo change");
    const auto requestedShow=folder.getChildFile("Lives/First.mrlive");
    const auto showFile=folder.getChildFile("Lives/First/First.mrlive");
    home.createLive(requestedShow);check(home.liveDocument.has_value()&&showFile.existsAsFile()&&home.documentFile()==showFile&&home.app.workspace()==mrs::desktop::Workspace::live,"Home creates a native Live document");
    check(showFile.getSiblingFile("Media").isDirectory()&&!requestedShow.exists(),"New Show owns its project folder and Media");
    const auto createdShowBytes=showFile.loadFileAsString();
    bool collisionRejected=false;
    try { home.createLive(requestedShow); } catch(const std::exception&) { collisionRejected=true; }
    check(collisionRejected&&home.documentFile()==showFile&&showFile.loadFileAsString()==createdShowBytes,"New Show never overwrites a previous Show");
    check(!home.documentDirty(),"new empty show has no phantom song changes");
    home.saveFile(showFile);check(LiveDocument::read(showFile).projects.empty(),"saving empty show does not manufacture a song");
    home.openFile(showFile);check(!home.documentDirty(),"empty show reopens cleanly");
    home.addLiveProject(a);home.app.add_audio_track("Live input");home.saveFile(showFile);
    const auto document=LiveDocument::read(showFile);check(document.projects.size()==1&&document.projects.front()==a&&document.active==0,"show persists relative Studio reference");
    const auto shared=home.app.services().projects;const auto engine=home.app.engine();
    home.setWorkspace(mrs::desktop::Workspace::arrange);home.action(9);
    check(home.app.services().projects==shared&&home.app.engine()==engine&&home.app.workspace()==mrs::desktop::Workspace::live,"Live cannot become Studio Arrange; common Core is retained");
    home.openFile(showFile);check(home.liveDocument.has_value()&&home.app.path()==std::filesystem::path(a.getFullPathName().toWideCharPointer()),"show reopens active Studio song");
    const auto nativeUntil=juce::Time::getMillisecondCounter()+100;
    while(juce::Time::getMillisecondCounter()<nativeUntil){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
    juce::Component* liveView=nullptr;for(auto* c:home.getChildren())if(c->getComponentID()=="mr-live-workspace")liveView=c;
    check(liveView&&liveView->isVisible()&&!home.arrangement->isVisible(),"show uses native Live workspace");
    juce::TextButton* muteControl=nullptr;std::function<void(juce::Component&)> findMute=[&](juce::Component& root){for(auto* child:root.getChildren()){if(auto* candidate=dynamic_cast<juce::TextButton*>(child);candidate&&candidate->getButtonText()=="M")muteControl=candidate;findMute(*child);}};findMute(*liveView);
    check(muteControl!=nullptr,"native channel control binds loaded project");muteControl->onClick();
    check(home.project()->tracks.front().mix.mute,"native mute changes shared Project Model");home.action(10);
    check(!home.project()->tracks.front().mix.mute,"native mute supports common Undo");home.message.clear();
    for(const float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-live-entry-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"native Live snapshot stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(home.createComponentSnapshot(home.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"native Live snapshot");}
    const auto preserved=home.app.services().projects;
    const auto broken=folder.getChildFile("broken.mrlive");check(broken.replaceWithText("{}"),"invalid show fixture");
    home.run([&]{home.openFile(broken);});check(home.app.services().projects==preserved&&home.liveFile==showFile&&!home.message.isEmpty(),"invalid show preserves current model/document");
    auto missing=LiveDocument::read(showFile);missing.projects[0]=folder.getChildFile("absent.mrsproject");missing.write(broken);
    home.run([&]{home.openFile(broken);});check(home.app.services().projects==preserved&&home.liveFile==showFile,"missing song preserves open show");
    auto all=findHomeProjects(folder);check(all.files.size()==6,"Home discovers versions, show and Studio documents");
    home.home->scanRoot(folder);for(int attempt=0;attempt<200&&home.home->loading();++attempt){std::this_thread::sleep_for(std::chrono::milliseconds(5));home.home->pollScan();}
    check(home.home->projectCount()==4,"Studio tab includes version and excludes same-name Live show");
    for(auto* c:home.home->getChildren())if(c->getComponentID()=="home-live-tab")dynamic_cast<juce::TextButton*>(c)->onClick();
    check(home.home->projectCount()==2&&home.home->projectFile(0).hasFileExtension("mrlive"),"MR Live tab contains only shows");
    for(auto* c:home.home->getChildren())if(c->getComponentID()=="home-studio-tab")dynamic_cast<juce::TextButton*>(c)->onClick();
    check(home.home->projectCount()==4&&home.home->projectFile(0).hasFileExtension("mrsproject"),"switching back restores Studio list");
    home.openFile(a);check(!home.liveDocument&&home.app.workspace()==mrs::desktop::Workspace::arrange,"ordinary project leaves Live document mode");
    home.home.reset();check(folder.deleteRecursively(),"home fixture cleanup");
}
void controllerCurveSmoke(){
    const auto check=[](bool ok,const char* why){if(!ok)throw std::runtime_error(why);};
    Desktop d(true);d.app.new_project(48000);
    const auto track=d.app.add_instrument_track("Expression");
    const auto clipId=d.app.create_midi_clip(track,0,4*mrs::ppq);
    ControllerPanel lane(d,clipId);lane.selectCC(11);
    auto& graph=lane.graph;
    const auto mouse=[&](juce::Point<float> pt,int mods){
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,juce::ModifierKeys(mods),
            1,0,0,0,0,&graph,&graph,juce::Time::getCurrentTime(),pt,juce::Time::getCurrentTime(),1,true);
    };
    const auto r=lane.plot();
    const auto start=r.getRelativePoint(.25f,.75f),finish=r.getRelativePoint(.75f,.25f);
    constexpr int left=juce::ModifierKeys::leftButtonModifier;
    constexpr int shift=left|juce::ModifierKeys::shiftModifier;
    graph.mouseDown(mouse(start,shift));graph.mouseDrag(mouse(finish,shift));
    check(lane.events.size()==2&&lane.current(*d.project()).events.empty(),"line previews without commit");
    graph.mouseUp(mouse(finish,0));
    const auto straight=lane.current(*d.project()).events;
    check(straight.size()==2&&straight.front().start==mrs::ppq&&straight.back().start==3*mrs::ppq,"one straight segment");
    const auto mid=r.getCentre(),bent=mid.translated(0,-40);
    graph.mouseMove(mouse(mid,0));check(!lane.handle&&graph.getMouseCursor()==juce::MouseCursor::NormalCursor,"normal CC hover");
    graph.mouseDown(mouse(mid,left|juce::ModifierKeys::ctrlModifier));graph.mouseDrag(mouse(bent,left));
    check(graph.getMouseCursor()==juce::MouseCursor::UpDownResizeCursor,"CC bend cursor");
    referencePreview(graph,"cc-bending");
    check(lane.events[0].bend>0&&lane.current(*d.project()).events==straight,"curve preview");
    graph.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    check(lane.events==straight,"escape restores line");
    graph.mouseDown(mouse(mid,left|juce::ModifierKeys::ctrlModifier));graph.mouseDrag(mouse(bent,left));graph.mouseUp(mouse(bent,0));
    const auto curved=lane.current(*d.project()).events;
    check(curved.size()==2&&curved.front().bend>0,"bend leaves two nodes");
    const auto onArc=lane.onCurve({0,1,.5f});graph.mouseMove(mouse(onArc,0));check(!lane.handle&&graph.getMouseCursor()==juce::MouseCursor::NormalCursor,"CC bend release");
    referencePreview(graph,"expression-curve");
    check(d.app.undo()&&lane.current(*d.project()).events==straight,"undo bend");
    check(d.app.redo()&&lane.current(*d.project()).events==curved,"redo bend");
    lane.reload();
    graph.mouseDown(mouse(onArc,left));graph.mouseUp(mouse(onArc,0));
    check(lane.current(*d.project()).events.size()==3,"click curved CC segment adds a point");
    check(d.app.undo()&&lane.current(*d.project()).events==curved,"undo CC point insertion");lane.reload();
    for(float dx:{-35.f,35.f}){
        const auto moved=onArc.translated(dx,0);
        graph.mouseDown(mouse(onArc,left|juce::ModifierKeys::ctrlModifier));graph.mouseDrag(mouse(moved,left));graph.mouseUp(mouse(moved,0));
        const auto shifted=lane.current(*d.project()).events;
        check(shifted.size()==2&&(shifted[0].control_x-.5f)*dx>0&&shifted[1]==straight[1]&&
            shifted[0].start==straight[0].start&&shifted[0].data2==straight[0].data2,"horizontal CC bend");
        check(d.app.undo(),"undo CC shift");lane.reload();
    }
    graph.mouseDown(mouse(onArc,left|juce::ModifierKeys::altModifier));
    check(lane.current(*d.project()).events==straight,"Alt resets bend");
    const auto deletePoint=lane.point(lane.current(*d.project()).events.front());
    graph.mouseDown(mouse(deletePoint,left));referencePreview(graph,"cc-held");
    graph.mouseDrag(mouse(deletePoint.translated(0,-18),left));referencePreview(graph,"cc-drag");
    lane.cancel();check(!lane.dragging&&lane.events==straight,"cancel point drag");
    graph.mouseDoubleClick(mouse(deletePoint,left));check(lane.current(*d.project()).events.size()==1,"Piano Roll double-click deletes point");
    check(d.app.undo()&&lane.current(*d.project()).events==straight,"MIDI point deletion is undoable");lane.reload();
    const auto emptyPoint=lane.plot().getRelativePoint(.5f,.9f);graph.mouseDoubleClick(mouse(emptyPoint,left));check(lane.current(*d.project()).events.size()==3,"Piano Roll double-click empty space still adds");check(d.app.undo()&&lane.current(*d.project()).events==straight,"added point is undoable");lane.reload();
    {
        const std::vector<mrs::MidiChannelEvent> dense{{mrs::new_id(),mrs::ppq,2,0,11,30},{mrs::new_id(),mrs::ppq*3/2,2,0,11,70},{mrs::new_id(),2*mrs::ppq,2,0,11,20},{mrs::new_id(),3*mrs::ppq,2,0,11,90},{mrs::new_id(),2*mrs::ppq,2,0,1,55}};
        d.app.set_midi_events(clipId,dense);lane.reload();lane.selectCC(11);
        constexpr auto ctrl=left|juce::ModifierKeys::ctrlModifier;
        for(const auto& item:{dense[0],dense[2]}){const auto point=lane.point(item);graph.mouseDown(mouse(point,ctrl));graph.mouseUp(mouse(point,0));}
        check(lane.selection.size()==2,"Piano Roll Ctrl-select controller points");
        graph.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(lane.current(*d.project()).events.size()==3,"Piano Roll Backspace deletes selected points");
        check(d.app.undo()&&lane.current(*d.project()).events==dense,"Piano Roll Backspace Undo");lane.reload();lane.selectCC(11);
        const auto first=lane.point(dense.front());auto target=dense.front();target.start=5*mrs::ppq/2;target.data2=80;
        const auto last=lane.point(target);graph.mouseDown(mouse(first,left));graph.mouseDrag(mouse(last,left));graph.mouseUp(mouse(last,0));
        const auto swept=lane.current(*d.project()).events;
        check(swept.size()==4&&std::ranges::find(swept,dense.back())!=swept.end()&&std::ranges::find(swept,dense[3])!=swept.end(),"Piano Roll sweep removes crossed points only");
        check(d.app.undo()&&lane.current(*d.project()).events==dense,"Piano Roll sweep single Undo");d.app.set_midi_events(clipId,straight);lane.reload();
    }
    lane.selectCC(64);check(!lane.curves(),"pedal has no bend tool");
    d.app.set_midi_events(clipId,{{mrs::new_id(),mrs::ppq,5,0,0,32},{mrs::new_id(),3*mrs::ppq,5,0,0,96}});
    lane.reload();lane.selectLane({5,0,0});
    const auto pitchHeld=lane.point(lane.events.front());
    graph.mouseDown(mouse(pitchHeld,left));referencePreview(graph,"pitch-held");graph.mouseUp(mouse(pitchHeld,0));
    check(!lane.dragging&&mrs::midi_event_value(lane.events.front())==-4096,"14-bit pitch hold");
    graph.mouseDown(mouse(mid,left|juce::ModifierKeys::ctrlModifier));graph.mouseDrag(mouse(bent,left));graph.mouseUp(mouse(bent,0));
    check(lane.events.size()==2&&lane.events[0].bend>127,"14-bit pitch curve");
}
void trackAutomationMenuSmoke(Desktop&,const mrs::Track&,bool);
void abjAutomationSmoke(const juce::File& plugin){
    const auto descriptors=mrs::processing::probe_vst3(plugin.getFullPathName().toStdString());
    if(descriptors.empty()||descriptors.front().name!="Ample Bass J")throw std::runtime_error("Expected Ample Bass J");
    const auto& info=descriptors.front();
    Desktop d(true);d.catalog=descriptors;d.app.new_project(48000);
    const auto track=d.app.add_instrument_track("ABJ automation");
    mrs::NativeInsert synth;synth.id=mrs::new_id();synth.kind=mrs::InsertKind::vst3;
    synth.plugin_path=info.path;synth.class_id=info.class_id;synth.plugin_name=info.name;
    d.app.set_inserts(track,{synth});
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});
    trackAutomationMenuSmoke(d,d.project()->tracks.front(),true);
}
void pianoAuditionSmoke(const juce::File& fixture){
    controllerCurveSmoke();
    auto check=[](bool ok,const char* why){if(!ok)throw std::runtime_error(why);};
    check(fixture.existsAsFile(),"Missing VST3 instrument fixture");
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-piano-audition","",false);
    check(folder.createDirectory(),"Cannot create audition fixture directory");
    struct Cleanup{juce::File folder;~Cleanup(){folder.deleteRecursively();}} cleanup{folder};
    // The synthetic VST3 enables its MIDI input only under this filename.
    const auto plugin=folder.getChildFile("instrument.vst3");
    check(fixture.copyFileTo(plugin),"Cannot copy VST3 instrument fixture");
    const auto descriptors=mrs::processing::probe_vst3(plugin.getFullPathName().toStdString());
    check(!descriptors.empty(),"Cannot probe VST3 instrument fixture");
    const auto& info=descriptors.front();
    Desktop d(true);d.app.new_project(48000);
    const auto track=d.app.add_instrument_track("Piano audition");
    mrs::NativeInsert synth;synth.id=mrs::new_id();synth.kind=mrs::InsertKind::vst3;synth.plugin_path=info.path;synth.class_id=info.class_id;synth.plugin_name=info.name;
    d.app.set_inserts(track,{synth});
    const auto clip=d.app.create_midi_clip(track,0,4*mrs::ppq);
    const std::vector<mrs::MidiNote> notes{{mrs::new_id(),0,mrs::ppq,67,100,0}};
    d.app.set_midi_notes(clip,notes);
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});
    trackAutomationMenuSmoke(d,d.project()->tracks.front(),false);
    PianoRoll roll(d,clip);d.addAndMakeVisible(roll);
    auto mouse=[&](juce::Point<float> p,int mods,int heldMs=0){const auto now=juce::Time::getCurrentTime();return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,&roll,&roll,now,p,now-juce::RelativeTime::milliseconds(heldMs),1,false);};
    std::array<float,256> audio{};
    auto render=[&](int blocks){for(int i=0;i<blocks;++i)d.app.engine()->process(nullptr,audio.data(),128);return audio.back();};
    const auto left=juce::ModifierKeys::leftButtonModifier;
    const auto note=roll.noteRect(notes.front()).getCentre();
    const juce::Point<float> key{3.f,note.y};
    const auto revision=d.app.services().projects->state().revision;
    render(1);
    for(const auto tap:{note,key}){
        roll.mouseDown(mouse(tap,left));roll.mouseUp(mouse(tap,0));
        check(render(1)>0,"Quick click starts audition even in one audio block");
        check(render(729)>0,"Quick click audition is still audible just before two seconds");
        check(render(35)==0,"Quick click audition has ended just after two seconds");
    }
    roll.mouseDown(mouse(key,left));
    check(render(75)>0,"Held key keeps sounding until release");
    roll.mouseUp(mouse(key,0,200));
    check(render(10)>0&&render(21)==0,"Long press keeps the ordinary soft release");
    roll.mouseDown(mouse(key,left));roll.mouseUp(mouse(key,0));
    check(render(1)>0,"First tap enters release tail");
    roll.mouseDown(mouse(key,left));
    check(render(75)>0,"Retrigger of the same pitch is not cut by previous release");
    roll.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    check(render(1)==0&&d.app.services().projects->state().revision==revision,"Escape releases held key and audition does not edit project");
    d.setSize(1200,850);d.addToDesktop(0);d.setVisible(true);d.refresh(true);
    auto* window=openArticulationEditor(d,track);
    check(window&&window->isShowing()&&!window->isCurrentlyModal(),"modeless map");
    auto* side=dynamic_cast<juce::TextEditor*>(window->getContentComponent()->findChildWithID("art-side-pitch"));
    check(side!=nullptr,"articulation note field");
    side->setText("F#3",false);side->onTextChange();
    d.openInsert(track,synth.id);
    if(!d.message.isEmpty())throw std::runtime_error(d.message.toStdString());
    check(!d.windows.empty()&&d.windows.back()->isShowing(),"open VSTi next to the map");
    d.windows.back()->toFront(true);
    const auto pluginHwnd=static_cast<HWND>(d.windows.back()->getPeer()->getNativeHandle());
    SetFocus(pluginHwnd);
    check(GetFocus()==pluginHwnd||IsChild(pluginHwnd,GetFocus()),"native VSTi receives focus");
    check(!d.windows.back()->isCurrentlyBlockedByAnotherModalComponent()&&window->isShowing()&&window->isAlwaysOnTop()
          &&side->getText()=="F#3"&&d.app.services().projects->state().revision==revision,"VSTi accessible with intact unsaved map");
    window->setVisible(false);d.closeEditors();
    const auto infos=d.app.plugin_parameters(track,synth.id);
    const auto param=std::ranges::find_if(infos,[](const auto& i){return i.automatable&&!i.hidden&&i.maximum>i.minimum;});
    check(param!=infos.end(),"fixture automatable parameter");
    float next=std::lerp(param->minimum,param->maximum,.37f);
    if(next==param->initial)next=std::lerp(param->minimum,param->maximum,.71f);
    d.app.set_plugin_parameter(track,synth.id,param->id,next);
    const mrs::AutomationKey target{mrs::TrackAutomationTarget::plugin,synth.id,param->id};
    check(d.app.last_touched(track)==target,"Last Touched identifies VST parameter");
    const auto findControl=[](juce::Component& root,const juce::String& search){
        const auto find=[&](auto&& self,juce::Component& component)->juce::Component*{
            if(component.getComponentID()==search)return &component;
            for(auto* child:component.getChildren())if(auto* found=self(self,*child))return found;
            return nullptr;};
        return find(find,root);
    };
    d.openInsert(track,synth.id);
    auto* trackButton=dynamic_cast<juce::TextButton*>(findControl(*d.windows.back()->getContentComponent(),"last-touched-add-automation"));
    check(trackButton!=nullptr,"host Last Touched button");
    auto* hostControl=dynamic_cast<LastTouchedControl*>(trackButton->getParentComponent());
    check(hostControl!=nullptr,"shared Last Touched component");
    hostControl->sync();check(trackButton->isEnabled(),"host parameter displayed");
    trackButton->onClick();
    check(std::ranges::any_of(d.project()->tracks.front().automation,[&](const auto& lane){return lane.target==target;}),"host creates track automation");
    d.closeEditors();d.openMidiClip(clip);
    juce::Component* editor=nullptr;
    for(auto& w:d.windows)if(w->isVisible()&&findControl(*w->getContentComponent(),"piano-automation-catalogue"))editor=w->getContentComponent();
    if(!editor&&d.dockedEditor&&findControl(*d.dockedEditor,"piano-automation-catalogue"))editor=d.dockedEditor.get();
    check(editor!=nullptr,"MIDI editor FX catalogue");
    auto* clipButton=dynamic_cast<juce::TextButton*>(findControl(*editor,"last-touched-add-automation"));
    check(clipButton!=nullptr,"MIDI editor Last Touched button");
    auto* clipControl=dynamic_cast<LastTouchedControl*>(clipButton->getParentComponent());check(clipControl!=nullptr,"shared MIDI control");
    clipControl->sync();check(clipButton->isEnabled(),"MIDI parameter displayed");clipButton->onClick();
    const auto lanes=d.project()->clips.front().automation;
    check(lanes.size()==1&&lanes.front().target==target,"MIDI Last Touched creates clip parameter");
    auto* graph=dynamic_cast<ClipPluginAutomationPanel*>(findControl(*editor,"clip-plugin-automation"));
    check(graph&&graph->isVisible(),"clip FX automation editor opened");
    clipButton->onClick();check(d.project()->clips.front().automation.size()==1,"repeated Last Touched does not duplicate lanes");
    d.closeEditors();
}
void midi4bSmoke(Desktop& d,const juce::File& fixture){
    auto check=[](bool b,const char* text){if(!b)throw std::runtime_error(text);};
    if(!fixture.existsAsFile())return; auto stage=[](const char* text){juce::File::getCurrentWorkingDirectory().getChildFile("midi-clips-smoke-stage.txt").replaceWithText(text);};stage("begin");
    const auto temp=juce::File::getSpecialLocation(juce::File::tempDirectory);const auto folder=temp.getNonexistentChildFile("mrs-midi4b","",false);folder.createDirectory();const auto plugin=folder.getChildFile("instrument.vst3");check(fixture.copyFileTo(plugin),"MIDI playback fixture copy");
    const bool peer=d.getPeer()==nullptr;if(peer)d.addToDesktop(0);
    d.closeEditors();d.view.editorAttached=false;d.view.controllersOpen=true;d.app.new_project();const auto track=d.app.add_instrument_track("MIDI clip playback");auto info=mrs::processing::probe_vst3(plugin.getFullPathName().toStdString()).front();mrs::NativeInsert fx;fx.id=mrs::new_id();fx.kind=mrs::InsertKind::vst3;fx.plugin_path=info.path;fx.class_id=info.class_id;fx.plugin_name=info.name;d.app.set_inserts(track,{fx});d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});d.selectedTrack=track;d.refresh(true);stage("create editor");d.action(43);
    check(d.message.isEmpty()&&d.selectedClip&&d.project()->clips.size()==1&&!d.windows.empty(),"MIDI clip menu and editor");const auto clip=*d.selectedClip;auto* notePanel=d.windows.back()->getContentComponent();
    auto control=[&](const char* id)->juce::Component*{std::function<juce::Component*(juce::Component&)> find=[&](juce::Component& parent)->juce::Component*{if(parent.getComponentID()==id)return &parent;for(auto* child:parent.getChildren())if(auto* match=find(*child))return match;return nullptr;};if(auto* result=find(*notePanel))return result;throw std::runtime_error("MIDI field missing");};
    auto* add=dynamic_cast<juce::TextButton*>(control("midi-note-add"));check(add!=nullptr,"MIDI add action");stage("add note");add->onClick();check(d.project()->clips.front().midi->notes.size()==1,"MIDI note enters shared model");const auto note=d.project()->clips.front().midi->notes.front().id;
    dynamic_cast<juce::TextEditor*>(control("midi-note-0"))->setText("67");dynamic_cast<juce::TextButton*>(control("midi-note-apply"))->onClick();check(d.project()->clips.front().midi->notes.front().pitch==67&&d.project()->clips.front().midi->notes.front().id==note,"MIDI form keeps note ID");
    stage("edit validation");const auto revision=d.app.services().projects->state().revision;dynamic_cast<juce::TextEditor*>(control("midi-note-3"))->setText("0");dynamic_cast<juce::TextButton*>(control("midi-note-apply"))->onClick();check(d.app.services().projects->state().revision==revision,"invalid MIDI form is atomic");dynamic_cast<juce::TextEditor*>(control("midi-note-3"))->setText("100");dynamic_cast<juce::TextButton*>(control("midi-note-apply"))->onClick();
    stage("piano roll gestures");PianoRoll* roll=nullptr;for(auto* child:notePanel->getChildren())if(auto* viewport=dynamic_cast<juce::Viewport*>(child))if(auto* piano=dynamic_cast<PianoRoll*>(viewport->getViewedComponent()))roll=piano;check(roll!=nullptr,"piano roll viewport");for(auto* child:notePanel->getChildren())check(child->getComponentID()!="editor-play"&&child->getComponentID()!="editor-pause"&&child->getComponentID()!="editor-stop","no duplicate editor transport buttons");
    const auto settingsBefore=d.app.click_settings();
    auto toolbar=[&](const char* title){for(auto* child:d.getChildren())if(child->getTitle()==title)if(auto* button=dynamic_cast<juce::TextButton*>(child)){button->onClick();return;}throw std::runtime_error("Toolbar toggle missing");};
    toolbar("Toggle metronome");check(d.app.click_settings().playback==!(settingsBefore.playback||settingsBefore.recording)&&d.app.click_settings().recording==d.app.click_settings().playback,"Click toggles without popup");
    toolbar("Toggle metronome");d.action(513);toolbar("Toggle recording count-in");check(d.app.click_settings().count_bars==0,"Count toolbar disables count");toolbar("Toggle recording count-in");check(d.app.click_settings().count_bars==3,"Count restores chosen bars without popup");d.app.set_click_settings(settingsBefore);
    const auto savedNotes=d.project()->clips.front().midi->notes;const auto origin=roll->noteRect(roll->notes.front()).getCentre();
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,roll,roll,juce::Time::getCurrentTime(),origin,juce::Time::getCurrentTime(),1,true);};
    const auto insertGeneration=d.app.insert_generation();
    const auto rev=d.app.services().projects->state().revision;roll->mouseDown(mouse(origin,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(origin.translated(24,-18),juce::ModifierKeys::leftButtonModifier));check(d.app.services().projects->state().revision==rev,"piano drag is preview only");roll->mouseUp(mouse(origin.translated(24,-18),0));check(d.project()->clips.front().midi->notes.front().pitch==68&&d.project()->clips.front().midi->notes.front().start==mrs::ppq/4,"piano snapped move");
    check(d.app.insert_generation()==insertGeneration,"piano move retains instrument instance");
    check(roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0)),"piano Undo shortcut");check(d.project()->clips.front().midi->notes==savedNotes,"piano shared Undo restores gesture");
    const auto stableInstrument=d.app.insert_generation();std::array<float,256> dragAudio{};
    for(int repeat=0;repeat<32;++repeat){roll->sync();const auto from=roll->noteRect(roll->notes.front()).getCentre();const float direction=repeat%2?-1.f:1.f;const auto to=from.translated(direction*24,-direction*18);roll->mouseDown(mouse(from,juce::ModifierKeys::leftButtonModifier));d.app.engine()->process(nullptr,dragAudio.data(),128);roll->mouseDrag(mouse(to,juce::ModifierKeys::leftButtonModifier));d.app.engine()->process(nullptr,dragAudio.data(),128);roll->mouseUp(mouse(to,0));d.app.engine()->process(nullptr,dragAudio.data(),128);check(d.app.insert_generation()==stableInstrument,"repeated drag retains VST3 lifetime");}
    check(d.project()->clips.front().midi->notes==savedNotes,"32 auditioned drags return notes unchanged");
    roll->sync();roll->selected={note.value};roll->copy();roll->cursor=2*mrs::ppq;roll->paste();check(d.project()->clips.front().midi->notes.size()==2,"piano paste creates note");check(d.project()->clips.front().midi->notes.back().id!=note,"piano paste fresh ID");
    roll->selected.clear();for(const auto& n:roll->notes)roll->selected.insert(n.id.value);const auto groupBefore=roll->notes;auto point=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(point.translated(24,-36),juce::ModifierKeys::leftButtonModifier));roll->mouseUp(mouse(point.translated(24,-36),0));check(d.project()->clips.front().midi->notes.front().pitch==69&&d.project()->clips.front().midi->notes.back().pitch==69,"piano group move");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));check(d.project()->clips.front().midi->notes==groupBefore,"one Undo restores whole group");
    roll->sync();point=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(point.translated(80,-100),juce::ModifierKeys::leftButtonModifier));roll->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));check(d.project()->clips.front().midi->notes==groupBefore&&roll->notes==groupBefore,"Escape cancels preview");
    roll->selected={d.project()->clips.front().midi->notes.back().id.value};roll->erase();check(d.project()->clips.front().midi->notes==savedNotes,"piano selected delete");
    roll->sync();point=roll->noteRect(roll->notes.front()).withWidth(roll->noteRect(roll->notes.front()).getWidth()-1).getTopRight().translated(0,8);roll->mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(point.translated(24,0),juce::ModifierKeys::leftButtonModifier));roll->mouseUp(mouse(point.translated(24,0),0));check(d.project()->clips.front().midi->notes.front().length==mrs::ppq+mrs::ppq/4,"piano right-edge resize");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));
    roll->sync();point=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier|juce::ModifierKeys::ctrlModifier));roll->mouseDrag(mouse(point.translated(0,-20),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier|juce::ModifierKeys::ctrlModifier));roll->mouseUp(mouse(point.translated(0,-20),0));check(d.project()->clips.front().midi->notes.front().velocity==114,"piano velocity gesture");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));
    roll->sync();point=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(point.translated(-10000,-10000),juce::ModifierKeys::leftButtonModifier));roll->mouseUp(mouse(point.translated(-10000,-10000),0));check(d.project()->clips.front().midi->notes.front().start==0&&d.project()->clips.front().midi->notes.front().pitch==127,"piano edge clamp");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));
    stage("upd1 gestures");const auto beforeZoom=roll->rowHeight;roll->wheel(.5f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),origin.x,origin.y);check(roll->rowHeight>beforeZoom,"Ctrl wheel vertical piano zoom");roll->wheel(-.5f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),origin.x,origin.y);const auto beatBefore=roll->beatWidth;roll->wheel(.25f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier),origin.x,origin.y);check(roll->beatWidth>beatBefore,"Ctrl Shift wheel horizontal piano zoom");roll->wheel(-.25f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier),origin.x,origin.y);roll->sync();for(auto* child:notePanel->getChildren())if(auto* viewport=dynamic_cast<juce::Viewport*>(child);viewport&&dynamic_cast<PianoRoll*>(viewport->getViewedComponent()))viewport->setViewPosition(0,static_cast<int>(roll->noteRect(roll->notes.front()).getY())-60);roll->mouseDoubleClick(mouse(roll->noteRect(roll->notes.front()).getCentre(),juce::ModifierKeys::leftButtonModifier));check(d.project()->clips.front().midi->notes.empty(),"double left click removes note");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));check(d.project()->clips.front().midi->notes==savedNotes,"double click delete Undo");
    stage("fix1 right click and audition");roll->sync();auto audiblePoint=roll->noteRect(roll->notes.front()).getCentre();const auto rightRevision=d.app.services().projects->state().revision;roll->mouseDown(mouse(audiblePoint,juce::ModifierKeys::rightButtonModifier));check(d.app.services().projects->state().revision==rightRevision&&d.project()->clips.front().midi->notes==savedNotes,"right click does not delete");std::array<float,256> auditionAudio{};d.app.engine()->process(nullptr,auditionAudio.data(),128);roll->mouseDown(mouse(audiblePoint,juce::ModifierKeys::leftButtonModifier));d.app.engine()->process(nullptr,auditionAudio.data(),128);const auto originalAudition=auditionAudio.back();check(originalAudition>0&&roll->auditionPitch()==67,"original drag note audition");roll->mouseDrag(mouse(audiblePoint.translated(0,-18),juce::ModifierKeys::leftButtonModifier));d.app.engine()->process(nullptr,auditionAudio.data(),128);check(roll->auditionPitch()==68&&std::abs(auditionAudio.back()-originalAudition)<.01f,"drag retunes one voice without retaining old note");roll->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));d.app.engine()->process(nullptr,auditionAudio.data(),128);check(auditionAudio.back()==0&&d.project()->clips.front().midi->notes==savedNotes,"Escape releases retuned audition");
    stage("upd4 note movement");auto offGrid=savedNotes;offGrid.front().start=73;d.app.set_midi_notes(clip,offGrid);d.refresh();roll->sync();roll->selected={note.value};auto noteOrigin=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(noteOrigin,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(noteOrigin.translated(8,-roll->rowHeight),juce::ModifierKeys::leftButtonModifier));roll->mouseUp(mouse(noteOrigin.translated(8,-roll->rowHeight),0));check(roll->notes.front().start==73&&roll->notes.front().pitch==68,"vertical drag preserves off-grid time");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));roll->sync();noteOrigin=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(noteOrigin,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(noteOrigin.translated(24,0),juce::ModifierKeys::leftButtonModifier));roll->mouseUp(mouse(noteOrigin.translated(24,0),0));check(roll->notes.front().start%mrs::Tick(roll->grid)==0&&roll->notes.front().pitch==67,"horizontal drag snaps note start");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));roll->keyPressed(juce::KeyPress(juce::KeyPress::upKey));check(roll->notes.front().pitch==68&&roll->notes.front().start==73,"Up transposes selected note one semitone");roll->keyPressed(juce::KeyPress(juce::KeyPress::downKey));check(roll->notes==offGrid,"Down restores pitch without shifting time");roll->sync();noteOrigin=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(noteOrigin,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(noteOrigin.translated(7,0),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));roll->mouseUp(mouse(noteOrigin.translated(7,0),0));check(roll->notes.front().start==73+static_cast<mrs::Tick>(std::llround(7/roll->beatWidth*mrs::ppq))&&roll->grid==mrs::ppq/4,"Shift note drag bypasses snap and small-horizontal deadzone without changing grid");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys::ctrlModifier,0));roll->sync();noteOrigin=roll->noteRect(roll->notes.front()).getCentre();roll->mouseDown(mouse(noteOrigin,juce::ModifierKeys::leftButtonModifier));roll->mouseDrag(mouse(noteOrigin.translated(7,0),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));roll->mouseDrag(mouse(noteOrigin.translated(24,0),juce::ModifierKeys::leftButtonModifier));roll->mouseUp(mouse(noteOrigin.translated(24,0),0));check(roll->notes.front().start%roll->grid==0,"releasing Shift during note drag resumes piano snap");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys::ctrlModifier,0));d.app.set_midi_notes(clip,savedNotes);d.refresh();roll->sync();
    stage("musical edit dialog");roll->selected={note.value};auto* music=dynamic_cast<juce::TextButton*>(control("musical-edit-open"));check(music!=nullptr,"musical edit entry");music->onClick();auto* musicalPanel=d.windows.back()->getContentComponent();auto musicalControl=[&](const char* name)->juce::Component*{for(auto* child:musicalPanel->getChildren())if(child->getComponentID()==name)return child;throw std::runtime_error("musical control missing");};
    auto* op=dynamic_cast<juce::ComboBox*>(musicalControl("musical-operation"));op->setSelectedId(2,juce::sendNotificationSync);dynamic_cast<juce::TextEditor*>(musicalControl("musical-value"))->setText("12");auto* musicalApply=dynamic_cast<juce::TextButton*>(musicalControl("musical-apply"));musicalApply->onClick();check(d.project()->clips.front().midi->notes.front().pitch==79,"musical transpose UI applies command");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));check(d.project()->clips.front().midi->notes==savedNotes,"musical UI single Undo");
    dynamic_cast<juce::TextEditor*>(musicalControl("musical-value"))->setText("oops");const auto musicalRevision=d.app.services().projects->state().revision;musicalApply->onClick();check(d.app.services().projects->state().revision==musicalRevision,"musical invalid input atomic");
    roll->selected.clear();dynamic_cast<juce::TextEditor*>(musicalControl("musical-value"))->setText("-12");musicalApply->onClick();check(d.app.services().projects->state().revision==musicalRevision,"empty selection does not target whole clip");dynamic_cast<juce::ComboBox*>(musicalControl("musical-scope"))->setSelectedId(2,juce::sendNotificationSync);musicalApply->onClick();check(d.project()->clips.front().midi->notes.front().pitch==55,"whole clip musical scope");roll->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));const auto noOpRevision=d.app.services().projects->state().revision;
    op->setSelectedId(1,juce::sendNotificationSync);dynamic_cast<juce::TextEditor*>(musicalControl("musical-strength"))->setText("0");musicalApply->onClick();check(d.app.services().projects->state().revision==noOpRevision,"zero strength UI no-op");
    for(float scale:{1.f,1.5f}){auto image=musicalPanel->createComponentSnapshot(musicalPanel->getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-musical-100-preview.png":"juce-musical-150-preview.png").createOutputStream();check(stream!=nullptr,"musical preview stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);}
    stage("controller event editor");auto* controllerPanel=control("embedded-controllers");check(controllerPanel->isShowing(),"controllers integrated below piano roll");auto controllerControl=[&](const char* name)->juce::Component*{return control(name);};auto* eventAdd=dynamic_cast<juce::TextButton*>(controllerControl("controller-add"));dynamic_cast<juce::TextEditor*>(controllerControl("controller-value"))->setText("127");eventAdd->onClick();check(d.project()->clips.front().midi->events.size()==1&&d.project()->clips.front().midi->events.front().data1==64,"controller sustain add");const auto sustainId=d.project()->clips.front().midi->events.front().id;
    dynamic_cast<juce::TextEditor*>(controllerControl("controller-position"))->setText("0.5");dynamic_cast<juce::TextEditor*>(controllerControl("controller-value"))->setText("0");dynamic_cast<juce::TextButton*>(controllerControl("controller-apply"))->onClick();check(d.project()->clips.front().midi->events.front().start==mrs::ppq/2&&d.project()->clips.front().midi->events.front().id==sustainId,"controller move retains ID");controllerPanel->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));check(d.project()->clips.front().midi->events.front().data2==127,"controller shared Undo");
    dynamic_cast<juce::ComboBox*>(controllerControl("controller-kind"))->setSelectedId(5,juce::sendNotificationSync);dynamic_cast<juce::TextEditor*>(controllerControl("controller-value"))->setText("8191");eventAdd->onClick();check(d.project()->clips.front().midi->events.size()==2&&d.project()->clips.front().midi->events.back().data1==127&&d.project()->clips.front().midi->events.back().data2==127,"14-bit bend UI");const auto controllerRevision=d.app.services().projects->state().revision;dynamic_cast<juce::TextEditor*>(controllerControl("controller-value"))->setText("8192");dynamic_cast<juce::TextButton*>(controllerControl("controller-apply"))->onClick();check(d.app.services().projects->state().revision==controllerRevision,"invalid bend atomic");
    dynamic_cast<juce::ComboBox*>(controllerControl("controller-kind"))->setSelectedId(3,juce::sendNotificationSync);dynamic_cast<juce::TextEditor*>(controllerControl("controller-value"))->setText("12");eventAdd->onClick();check(d.project()->clips.front().midi->events.back().kind==3&&d.project()->clips.front().midi->events.back().data1==12,"Program UI");dynamic_cast<juce::TextButton*>(controllerControl("controller-delete"))->onClick();check(d.project()->clips.front().midi->events.size()==2,"controller delete");
    dynamic_cast<juce::ComboBox*>(controllerControl("controller-selector"))->setSelectedId(1,juce::sendNotificationSync);auto* lane=controllerControl("controller-lane");const juce::Point<float> eventPoint{static_cast<float>(PianoRoll::keys),26};auto controllerMouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,lane,lane,juce::Time::getCurrentTime(),eventPoint,juce::Time::getCurrentTime(),1,true);};const auto eventBaseline=d.project()->clips.front().midi->events;const auto dragRevision=d.app.services().projects->state().revision;lane->mouseDown(controllerMouse(eventPoint,juce::ModifierKeys::leftButtonModifier));lane->mouseDrag(controllerMouse(eventPoint.translated(200,50),juce::ModifierKeys::leftButtonModifier));check(d.app.services().projects->state().revision==dragRevision,"controller drag preview only");lane->mouseUp(controllerMouse(eventPoint.translated(200,50),0));check(d.project()->clips.front().midi->events.front().start>0&&d.project()->clips.front().midi->events.front().data2<127,"controller gesture position/value");controllerPanel->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));check(d.project()->clips.front().midi->events==eventBaseline,"one Undo restores controller drag");lane->mouseDown(controllerMouse(eventPoint,juce::ModifierKeys::leftButtonModifier));lane->mouseDrag(controllerMouse(eventPoint.translated(250,80),juce::ModifierKeys::leftButtonModifier));lane->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));lane->mouseUp(controllerMouse(eventPoint.translated(250,80),0));check(d.project()->clips.front().midi->events==eventBaseline,"controller Escape cancels gesture");
    dynamic_cast<juce::ComboBox*>(controllerControl("controller-kind"))->setSelectedId(2,juce::sendNotificationSync);dynamic_cast<juce::TextEditor*>(controllerControl("controller-number"))->setText("1");for(const auto [beat,val]:std::array<std::pair<int,int>,3>{{{0,10},{1,127},{2,20}}}){dynamic_cast<juce::TextEditor*>(controllerControl("controller-position"))->setText(juce::String(beat));dynamic_cast<juce::TextEditor*>(controllerControl("controller-value"))->setText(juce::String(val));eventAdd->onClick();}check(d.project()->clips.front().midi->events.back().data1==1,"continuous CC1 lane data");
    stage("upd4 controller group");{auto ccBefore=d.project()->clips.front().midi->events;auto controllerPlot=juce::Rectangle<float>(PianoRoll::keys,26,static_cast<float>(lane->getWidth()-PianoRoll::keys-16),static_cast<float>(lane->getHeight())-52);auto cp=[&](const mrs::MidiChannelEvent& event){return juce::Point<float>{controllerPlot.getX()+static_cast<float>(static_cast<double>(roll->clip.start+event.start-roll->clip.source_offset)/mrs::ppq)*roll->beatWidth-roll->findParentComponentOfClass<juce::Viewport>()->getViewPositionX(),controllerPlot.getBottom()-mrs::midi_event_value(event)/127.f*controllerPlot.getHeight()};};std::vector<mrs::MidiChannelEvent> cc;for(const auto& event:ccBefore)if(event.kind==2&&event.data1==1)cc.push_back(event);check(cc.size()==3,"CC group fixture");const auto boxStart=controllerPlot.getTopLeft().translated(-4,-4),boxEnd=controllerPlot.getBottomRight().translated(4,4);lane->mouseDown(controllerMouse(boxStart,juce::ModifierKeys::leftButtonModifier));lane->mouseDrag(controllerMouse(boxEnd,juce::ModifierKeys::leftButtonModifier));lane->mouseUp(controllerMouse(boxEnd,0));const auto groupRevision=d.app.services().projects->state().revision;const auto anchorPoint=cp(cc.front());lane->mouseDown(controllerMouse(anchorPoint,juce::ModifierKeys::leftButtonModifier));lane->mouseDrag(controllerMouse(anchorPoint.translated(80,0),juce::ModifierKeys::leftButtonModifier));check(d.app.services().projects->state().revision==groupRevision,"CC group preview does not edit model");lane->mouseUp(controllerMouse(anchorPoint.translated(80,0),0));auto ccAfter=d.project()->clips.front().midi->events;mrs::Tick shift=-1;for(const auto& original:cc){const auto found=std::find_if(ccAfter.begin(),ccAfter.end(),[&](const auto& event){return event.id==original.id;});check(found!=ccAfter.end(),"group keeps event ID");if(shift<0)shift=found->start-original.start;check(shift>0&&found->start-original.start==shift&&mrs::midi_event_value(*found)==mrs::midi_event_value(original),"CC group preserves timing and values");}controllerPanel->keyPressed(juce::KeyPress('Z',juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),0));check(d.project()->clips.front().midi->events==ccBefore,"single Undo restores CC group");lane->mouseDown(controllerMouse(anchorPoint,juce::ModifierKeys::leftButtonModifier));lane->mouseDrag(controllerMouse(anchorPoint.translated(100,30),juce::ModifierKeys::leftButtonModifier));lane->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));lane->mouseUp(controllerMouse(anchorPoint,0));check(d.project()->clips.front().midi->events==ccBefore,"Escape cancels CC group drag");}
    for(float scale:{1.f,1.5f}){auto image=controllerPanel->createComponentSnapshot(controllerPanel->getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-controller-100-preview.png":"juce-controller-150-preview.png").createOutputStream();check(stream!=nullptr,"controller preview stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);}
    d.app.set_midi_events(clip,{});d.refresh();
    stage("pump timer");const auto until=juce::Time::getMillisecondCounter()+100;while(juce::Time::getMillisecondCounter()<until){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}check(notePanel->isShowing(),"MIDI editor survives engine rebuild timer");
    stage("playback");d.app.play();std::array<float,256> audio{};d.app.engine()->process(nullptr,audio.data(),128);check(audio.back()>0,"authored MIDI plays through VST3");d.app.pause();d.app.engine()->process(nullptr,audio.data(),128);d.app.poll();check(audio.back()==0,"MIDI pause releases notes");
    d.setWorkspace(mrs::desktop::Workspace::arrange);d.arrangement->pixelsPerSecond=240;d.refresh(true);auto rect=d.arrangement->clipRect(d.project()->clips.front());check(rect.getWidth()>400,"MIDI clip tick range visible");
    stage("snapshots");for(float scale:{1.f,1.5f}){auto image=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-midi-clips-100-preview.png":"juce-midi-clips-150-preview.png").createOutputStream();check(stream!=nullptr,"MIDI arrange preview stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);auto editorImage=notePanel->createComponentSnapshot(notePanel->getLocalBounds(),true,scale,juce::SoftwareImageType{});auto editorStream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-midi-notes-100-preview.png":"juce-midi-notes-150-preview.png").createOutputStream();check(editorStream!=nullptr,"MIDI notes preview stream");editorStream->setPosition(0);editorStream->truncate();juce::PNGImageFormat().writeImageToStream(editorImage,*editorStream);}
    stage("upd4 full screen");auto pump=[](){const auto end=juce::Time::getMillisecondCounter()+80;while(juce::Time::getMillisecondCounter()<end){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};auto* full=dynamic_cast<juce::TextButton*>(control("editor-fullscreen"));full->onClick();pump();check(notePanel->findParentComponentOfClass<EditorWindow>()->isFullScreen(),"floating MIDI full screen");full->onClick();pump();check(!notePanel->findParentComponentOfClass<EditorWindow>()->isFullScreen(),"full screen restore");
    stage("dock editor");d.selectedClip=clip;d.openSelectedEditor();d.attachClipEditor(notePanel,clip,true);check(d.dockedEditor.get()==notePanel&&d.app.workspace()==mrs::desktop::Workspace::edit,"Edit dock replaces mixer");check(roll->clip.notes==d.project()->clips.front().midi->notes,"dock preserves editor instance");const auto originalMixHeight=d.view.mixerHeight;const auto originalEditHeight=d.view.editorHeight;d.resizeMixer(620);check(d.view.editorHeight>=500&&d.view.mixerHeight==originalMixHeight,"editor resize does not resize mixer");d.setWorkspace(mrs::desktop::Workspace::mix);const auto keptEditHeight=d.view.editorHeight;d.resizeMixer(340);check(d.view.mixerHeight>=340&&d.view.mixerHeight<=380&&d.view.editorHeight==keptEditHeight,"mixer resize does not resize editor");d.setWorkspace(mrs::desktop::Workspace::edit);d.resizeMixer(originalEditHeight);d.setWorkspace(mrs::desktop::Workspace::mix);d.resizeMixer(originalMixHeight);d.setWorkspace(mrs::desktop::Workspace::edit);full->onClick();pump();check(!d.dockedEditor&&d.view.editorAttached&&notePanel->findParentComponentOfClass<EditorWindow>()->isFullScreen(),"attached editor full screen preserves Attach preference and same instance");full->onClick();pump();check(d.dockedEditor.get()==notePanel&&d.view.editorAttached,"full screen restores Attach");d.setWorkspace(mrs::desktop::Workspace::mix);check(!notePanel->isVisible()&&d.master->isVisible(),"Mix replaces attached editor");d.setWorkspace(mrs::desktop::Workspace::edit);check(notePanel->isVisible()&&!d.master->isVisible(),"Edit restores attached panel");for(float scale:{1.f,1.5f}){auto image=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-edit-dock-100-preview.png":"juce-edit-dock-150-preview.png").createOutputStream();stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);}d.attachClipEditor(notePanel,clip,false);check(!d.dockedEditor&&notePanel->isShowing(),"Detach retains editor instance");
    stage("fix1 global timeline");d.app.move_clip(clip,track,mrs::Timeline(d.project()->time,d.project()->sample_rate).to_samples(2*mrs::ppq));const auto ghost=d.app.create_midi_clip(track,10*mrs::ppq,2*mrs::ppq);mrs::MidiNote ghostNote;ghostNote.id=mrs::new_id();ghostNote.pitch=67;ghostNote.start=0;ghostNote.length=mrs::ppq;d.app.set_midi_notes(ghost,{ghostNote});d.refresh();roll->sync();check(roll->contextClips.size()==2&&roll->clip.start==2*mrs::ppq,"same-track clips in global piano timeline");check(std::abs(roll->noteRect(roll->notes.front()).getX()-(PianoRoll::keys+2*roll->beatWidth))<.01f,"active note global offset");const auto ghostRevision=d.app.services().projects->state().revision;roll->mouseDoubleClick(mouse({PianoRoll::keys+10.5f*roll->beatWidth,roll->noteRect(roll->notes.front()).getCentreY()},juce::ModifierKeys::leftButtonModifier));check(d.app.services().projects->state().revision==ghostRevision,"inactive clip stays read-only");roll->mouseDown(mouse({PianoRoll::keys+10.5f*roll->beatWidth,roll->noteRect(roll->notes.front()).getCentreY()},juce::ModifierKeys::leftButtonModifier));check(d.selectedClip==ghost&&roll->clip.start==10*mrs::ppq,"click ghost activates same editor");dynamic_cast<juce::TextButton*>(control("controller-edit-open"))->onClick();check(!d.view.controllersOpen&&!control("embedded-controllers")->isVisible(),"Controllers closed setting");d.activateClip(clip);check(roll->clip.start==2*mrs::ppq&&!control("embedded-controllers")->isVisible(),"Controllers state follows active clip");dynamic_cast<juce::TextButton*>(control("controller-edit-open"))->onClick();d.app.seek(72000);d.app.engine()->process(nullptr,audio.data(),128);check(roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),"Space starts shared transport");d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::playing&&roll->playheadTick()==mrs::Timeline(d.project()->time,d.project()->sample_rate).to_ticks(d.app.engine()->state().sample),"editor Play and playhead share global transport");check(roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),"editor consumes auto-repeat");d.spaceKey(true);d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::playing,"same held Space cannot retrigger from editor or desktop");d.spaceKey(false);check(roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),"new Space pauses shared transport");d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::paused,"editor Pause shares transport");roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::paused,"auto-repeat cannot restart paused editor");d.spaceKey(false);const auto pausedAt=d.app.engine()->state().sample;roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::playing&&d.app.engine()->state().sample>pausedAt,"Resume continues from the pause position");d.spaceKey(false);d.action(31);d.app.engine()->process(nullptr,audio.data(),128);d.app.seek(72000);d.app.engine()->process(nullptr,audio.data(),128);auto* stopMode=dynamic_cast<juce::TextButton*>(control("midi-playhead-mode"));check(stopMode!=nullptr,"MIDI playback mode control");stopMode->onClick();check(!d.view.midiResumePlayback,"Return mode selected");roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));d.app.engine()->process(nullptr,audio.data(),128);d.spaceKey(false);roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::stopped&&d.app.engine()->state().sample==72000,"Return mode stops at last playback start");roll->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"auto-repeat cannot restart Return mode");d.spaceKey(false);stopMode->onClick();roll->wheel(-.5f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier),0,0);for(auto* child:notePanel->getChildren())if(auto* viewport=dynamic_cast<juce::Viewport*>(child);viewport&&dynamic_cast<PianoRoll*>(viewport->getViewedComponent()))viewport->setViewPosition(0,static_cast<int>(roll->noteRect(roll->notes.front()).getY())-80);for(float scale:{1.f,1.5f}){auto image=notePanel->createComponentSnapshot(notePanel->getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-editor-timeline-100-preview.png":"juce-editor-timeline-150-preview.png").createOutputStream();stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);}d.action(32);d.app.engine()->process(nullptr,audio.data(),128);d.app.remove_clip(ghost);d.app.move_clip(clip,track,0);d.refresh();roll->sync();
    stage("upd2 editor preferences");d.attachClipEditor(notePanel,clip,true);check(d.view.editorAttached,"Attach remembered");d.toggleEditor();check(!d.clipEditorOpen(),"Edit toggles attached panel closed");d.toggleEditor();check(d.clipEditorOpen()&&d.dockedClip==clip&&d.dockedEditor.get()==notePanel,"Edit reopens attached panel");d.attachClipEditor(notePanel,clip,false);check(!d.view.editorAttached,"Detach remembered");d.toggleEditor();check(!d.clipEditorOpen(),"Edit toggles floating editor closed");d.toggleEditor();check(d.clipEditorOpen()&&!d.dockedEditor,"Edit reopens detached editor");
    stage("duplicate");d.closeEditors();d.action(45);check(d.project()->clips.size()==2&&d.project()->clips.back().midi->start==4*mrs::ppq,"duplicate MIDI menu");d.action(10);check(d.project()->clips.size()==1,"MIDI duplicate undo");d.selectedClip=clip;d.action(46);d.app.engine()->process(nullptr,audio.data(),128);check(d.app.engine()->state().loop.has_value(),"MIDI clip loop menu");
    stage("audio Edit");d.closeEditors();d.app.disconnect();d.app.new_project();const auto wav=folder.getChildFile("audio.wav");{juce::FileOutputStream stream(wav);stream.write("RIFF",4);stream.writeInt(36+192000);stream.write("WAVEfmt ",8);stream.writeInt(16);stream.writeShort(1);stream.writeShort(1);stream.writeInt(48000);stream.writeInt(96000);stream.writeShort(2);stream.writeShort(16);stream.write("data",4);stream.writeInt(192000);for(int i=0;i<96000;++i)stream.writeShort(static_cast<short>(10000*std::sin(i*.05)));}d.app.import_wavs({std::filesystem::path(wav.getFullPathName().toStdString())});d.refresh(true);d.selectedClip=d.project()->clips.front().id;d.openSelectedEditor();auto* audioEditor=d.windows.back()->getContentComponent();check(audioEditor->getComponentID()=="audio-clip-editor","Edit opens audio editor");juce::TextButton* audioApply=nullptr;for(auto* child:audioEditor->getChildren()){if(child->getComponentID()=="audio-trim-start")dynamic_cast<juce::TextEditor*>(child)->setText("0.25");if(child->getComponentID()=="audio-trim-apply")audioApply=dynamic_cast<juce::TextButton*>(child);}check(audioApply!=nullptr,"audio trim action");const auto audioBefore=d.project()->clips.front();audioApply->onClick();check(d.project()->clips.front().start==12000,"audio editor trims through shared command");d.app.undo();d.refresh();check(d.project()->clips.front().start==audioBefore.start&&d.project()->clips.front().length==audioBefore.length,"audio editor shared Undo");d.attachClipEditor(audioEditor,*d.selectedClip,true);check(d.dockedEditor.get()==audioEditor,"audio Attach");for(float scale:{1.f,1.5f}){auto image=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-audio-edit-100-preview.png":"juce-audio-edit-150-preview.png").createOutputStream();stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);}d.attachClipEditor(audioEditor,*d.selectedClip,false);
    stage("upd2 mixed clip selection");d.closeEditors();const auto audioId=d.project()->clips.front().id;const auto selectionTrack=d.app.add_instrument_track("Selection keys");const auto selectionMidi=d.app.create_midi_clip(selectionTrack,0,2*mrs::ppq);d.refresh(true);d.arrangement->pixelsPerSecond=180;d.arrangement->horizontal=0;d.arrangement->vertical=0;d.arrangement->setSize(1200,650);d.arrangement->resized();auto arrangementMouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,d.arrangement.get(),d.arrangement.get(),juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};d.selectedClip=audioId;d.openSelectedEditor();const auto midiRect=d.arrangement->clipRect(d.project()->clips.back());d.arrangement->mouseDown(arrangementMouse(midiRect.getCentre(),juce::ModifierKeys::leftButtonModifier));d.arrangement->mouseUp(arrangementMouse(midiRect.getCentre(),0));check(d.selectedClip==selectionMidi&&d.clipEditorOpen(),"Arrange click changes open editor audio to MIDI");const auto sampleBeforeSelection=d.app.engine()->state().sample;const auto selectionRevision=d.app.services().projects->state().revision;d.arrangement->mouseDown(arrangementMouse({900,600},juce::ModifierKeys::leftButtonModifier));d.arrangement->mouseDrag(arrangementMouse({251,71},juce::ModifierKeys::leftButtonModifier));for(float scale:{1.f,1.5f}){auto image=d.arrangement->createComponentSnapshot(d.arrangement->getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-clip-selection-100-preview.png":"juce-clip-selection-150-preview.png").createOutputStream();juce::PNGImageFormat().writeImageToStream(image,*stream);}d.arrangement->mouseUp(arrangementMouse({251,71},0));check(d.selectedClips.size()==2&&d.selectedClips.contains(audioId.value)&&d.selectedClips.contains(selectionMidi.value)&&d.app.engine()->state().sample==sampleBeforeSelection&&d.app.services().projects->state().revision==selectionRevision,"left drag selects audio and MIDI without seek or mutation");const auto clipsBeforeMove=d.project()->clips;const auto groupPoint=d.arrangement->clipRect(clipsBeforeMove.front()).getCentre();d.arrangement->mouseDown(arrangementMouse(groupPoint,juce::ModifierKeys::leftButtonModifier));d.arrangement->mouseDrag(arrangementMouse(groupPoint.translated(90,0),juce::ModifierKeys::leftButtonModifier));check(d.project()->clips==clipsBeforeMove,"group move preview does not mutate model");for(float scale:{1.f,1.5f}){auto image=d.arrangement->createComponentSnapshot(d.arrangement->getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-clip-group-100-preview.png":"juce-clip-group-150-preview.png").createOutputStream();juce::PNGImageFormat().writeImageToStream(image,*stream);}d.arrangement->mouseUp(arrangementMouse(groupPoint.translated(90,0),0));const mrs::Timeline groupTime(d.project()->time,d.project()->sample_rate);for(std::size_t i=0;i<clipsBeforeMove.size();++i)check(mrs::clip_start(d.project()->clips[i],groupTime)==mrs::clip_start(clipsBeforeMove[i],groupTime)+24000,"group move preserves relative audio MIDI position");d.action(10);check(d.project()->clips==clipsBeforeMove,"one Undo restores group move");d.action(11);check(d.project()->clips!=clipsBeforeMove,"group move Redo");d.action(10);d.arrangement->mouseDown(arrangementMouse(groupPoint,juce::ModifierKeys::leftButtonModifier));d.arrangement->mouseDrag(arrangementMouse(groupPoint.translated(90,0),juce::ModifierKeys::leftButtonModifier));check(d.arrangement->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)),"Escape cancels group gesture");d.arrangement->mouseUp(arrangementMouse(groupPoint.translated(90,0),0));check(d.project()->clips==clipsBeforeMove,"cancelled group move does not commit");const auto groupRevision=d.app.services().projects->state().revision;bool badGroup=false;try{d.app.move_clips({audioId,selectionMidi},-1);}catch(const std::exception&){badGroup=true;}check(badGroup&&d.app.services().projects->state().revision==groupRevision&&d.project()->clips==clipsBeforeMove,"negative group move rejected atomically");d.action(25);check(d.project()->clips.empty(),"Delete selection removes both clips");d.action(10);check(d.project()->clips.size()==2,"one Undo restores selected clips");
    stage("cleanup");d.closeEditors();d.app.disconnect();d.app.new_project();d.refresh(true);check(folder.getParentDirectory()==temp&&folder.getFileName().startsWith("mrs-midi4b"),"MIDI smoke cleanup scope");folder.deleteRecursively();if(peer)d.removeFromDesktop();stage("passed");
}
void midi4aSmoke(Desktop& d,const juce::File& fixture){
    auto stage=[](const char* text){juce::File::getCurrentWorkingDirectory().getChildFile("midi-fix1-smoke-stage.txt").replaceWithText(text);};stage("begin");
    auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    if(fixture==juce::File())return;
    const bool addedPeer=!d.getPeer();if(addedPeer)d.addToDesktop(0);
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-midi4a","",false);folder.createDirectory();
    const auto generator=folder.getChildFile("instrument.vst3");check(fixture.copyFileTo(generator),"instrument fixture copied");
    {
        Desktop dropUI(true);dropUI.app.new_project();dropUI.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},2});dropUI.refresh(true);
        dropUI.catalog=mrs::processing::probe_vst3(generator.getFullPathName().toStdString());
        auto details=[&](juce::String text,juce::Point<int> point){return juce::DragAndDropTarget::SourceDetails(text,dropUI.browser.get(),point);};
        auto drop=details("vst3:0",{500,Arrangement::header+10});const auto empty=*dropUI.project();const auto revision=dropUI.app.services().projects->state().revision;
        check(dropUI.arrangement->isInterestedInDragSource(drop),"empty Arrange accepts VST3 drop");
        check(!dropUI.arrangement->isInterestedInDragSource(details("vst3:999",{500,Arrangement::header+10}))&&!dropUI.arrangement->isInterestedInDragSource(details("vst3:x",{500,Arrangement::header+10})),"invalid browser payload rejected");
        dropUI.setVisible(true);
        // JUCE findTarget passes SourceDetails before it computes target-local cursor coordinates.
        const auto unresolved=juce::DragAndDropTarget::SourceDetails("vst3:0",dropUI.browser.get(),{});
        auto discover=[&](juce::Point<int> point){for(auto* hit=dropUI.getComponentAt(point);hit;hit=hit->getParentComponent())if(auto* target=dynamic_cast<juce::DragAndDropTarget*>(hit))if(target->isInterestedInDragSource(unresolved))return target;return static_cast<juce::DragAndDropTarget*>(nullptr);};
        check(discover(dropUI.arrangeArea.getTopLeft()+drop.localPosition)==dropUI.arrangement.get(),"JUCE finds empty Arrange target before local cursor is supplied");
        check(discover(dropUI.mixArea.getCentre())==static_cast<juce::DragAndDropTarget*>(&dropUI),"JUCE finds empty Mix target before local cursor is supplied");
        dropUI.arrangement->itemDropped(details("vst3:0",{500,10}));check(*dropUI.project()==empty,"ruler drop still leaves project unchanged");
        dropUI.arrangement->itemDropped(drop);dropUI.closeEditors();
        check(dropUI.project()->tracks.size()==1&&dropUI.project()->tracks.back().kind==mrs::TrackKind::instrument&&dropUI.project()->tracks.back().inserts.size()==1&&dropUI.selectedTrack==dropUI.project()->tracks.back().id,"one drop creates selected assigned instrument track");
        check(dropUI.app.services().projects->state().revision==revision+1,"create assign is one command");
        check(dropUI.arrangement->isInterestedInDragSource(drop),"instrument timeline accepts replacement drop");
        const auto assigned=*dropUI.project();dropUI.action(10);check(*dropUI.project()==empty,"single drop Undo removes complete track");dropUI.action(11);check(*dropUI.project()==assigned,"drop Redo restores track and plugin");
        dropUI.setSize(1400,1200);dropUI.catalog=mrs::processing::probe_vst3(fixture.getFullPathName().toStdString());auto below=details("vst3:0",{500,Arrangement::header+dropUI.arrangement->trackHeight+20});
        const auto errorRevision=dropUI.app.services().projects->state().revision;dropUI.arrangement->itemDropped(below);
        check(*dropUI.project()==assigned&&dropUI.app.services().projects->state().revision==errorRevision&&!dropUI.message.isEmpty(),"effect drop reports error without partial track");
        auto existing=details("vst3:0",{50,50});check(dropUI.arrangement->rows.front()->isInterestedInDragSource(existing),"compact Arrange strip accepts plugin drops");dropUI.mixer.front()->itemDropped(existing);
        // Mixer drops commit after JUCE releases its drag source/target pointers.
        for(int dispatch=0;dispatch<10;++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
        dropUI.closeEditors();
        check(dropUI.project()->tracks.size()==1&&dropUI.project()->tracks.front().inserts.size()==2,"existing mixer channel drop preserves insert behavior");dropUI.action(10);
        dropUI.catalog=mrs::processing::probe_vst3(generator.getFullPathName().toStdString());dropUI.arrangement->itemDropped(below);dropUI.closeEditors();
        check(dropUI.project()->tracks.size()==2&&dropUI.project()->tracks.back().kind==mrs::TrackKind::instrument,"blank area below existing tracks creates one more instrument");
        const auto instrument=dropUI.project()->tracks.back().id;
        auto effects=dropUI.chain(instrument);mrs::NativeInsert gain;gain.id=mrs::new_id();effects.push_back(gain);dropUI.app.set_inserts(instrument,effects);dropUI.refresh(true);
        const auto original=*dropUI.project();const auto originalRevision=dropUI.app.services().projects->state().revision;
        dropUI.dropPlugin(instrument,0);
        juce::AlertWindow* replace=nullptr;for(int n=0;n<juce::Component::getNumCurrentlyModalComponents();++n)if(auto* a=dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent(n)))replace=a;
        check(replace!=nullptr&&replace->getButton(0)->getButtonText()=="Replace"&&replace->getButton(1)->getButtonText()=="Do not touch","instrument replacement dialog choices");
        replace->exitModalState(0);for(int dispatch=0;dispatch<10;++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
        check(*dropUI.project()==original&&dropUI.app.services().projects->state().revision==originalRevision,"Do not touch leaves state unchanged");
        dropUI.dropPlugin(instrument,0);replace=nullptr;for(int n=0;n<juce::Component::getNumCurrentlyModalComponents();++n)if(auto* a=dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent(n)))replace=a;check(replace!=nullptr,"second replacement dialog");replace->exitModalState(1);
        for(int dispatch=0;dispatch<10;++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
        dropUI.closeEditors();check(dropUI.chain(instrument).size()==2&&dropUI.chain(instrument).back()==gain&&dropUI.chain(instrument).front().id!=original.tracks.back().inserts.front().id,"replacement keeps downstream effects");dropUI.action(10);check(*dropUI.project()==original,"replacement single Undo");dropUI.action(11);
        dropUI.setSize(1400,1100);auto leftBlank=details("vst3:0",{10,Arrangement::header+static_cast<int>(dropUI.project()->tracks.size())*dropUI.arrangement->trackHeight+10});check(dropUI.arrangement->isInterestedInDragSource(leftBlank),"blank left header accepts VSTi");dropUI.arrangement->itemDropped(leftBlank);dropUI.closeEditors();check(dropUI.project()->tracks.size()==3,"left blank creates instrument");dropUI.action(10);
        auto mixBlank=details("vst3:0",dropUI.mixArea.getCentre());check(dropUI.isInterestedInDragSource(mixBlank),"empty mixer accepts VSTi");dropUI.itemDropped(mixBlank);for(int dispatch=0;dispatch<10;++dispatch){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}dropUI.closeEditors();check(dropUI.project()->tracks.size()==3,"empty mixer creates instrument");dropUI.action(10);
        const auto save=folder.getChildFile("drop.mrsproject");const auto savePath=std::filesystem::path(save.getFullPathName().toWideCharPointer());dropUI.app.save_project(savePath);dropUI.app.open_project(savePath);dropUI.refresh(true);
        check(dropUI.project()->tracks.size()==2&&dropUI.project()->tracks.back().inserts.front().class_id==dropUI.catalog.front().class_id,"drop Save Open retains instrument assignment");
        for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-instrument-drop-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"drop preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(dropUI.createComponentSnapshot(dropUI.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"drop preview");}
        dropUI.app.disconnect();
    }
    d.closeEditors();d.app.new_project();d.refresh(true);d.action(28);
    check(d.project()->tracks.size()==1&&d.project()->tracks.front().kind==mrs::TrackKind::instrument,"instrument track menu");
    const auto id=d.project()->tracks.front().id;
    d.app.disconnect(); // reproduce the user's disconnected editor path
    stage("add disconnected instrument");
    auto original=d.catalog;d.catalog=mrs::processing::probe_vst3(generator.getFullPathName().toStdString());d.addPlugin(id,0);
    check(d.message.isEmpty()&&!d.windows.empty(),"instrument opens from disconnected state");
    auto* editor=d.windows.back().get();check(static_cast<bool>(editor->getProperties()["mrs-native-editor"]),"disconnected instrument gets native GUI, not generic fallback");
    stage("native owner");
    const auto editorHwnd=static_cast<HWND>(editor->getPeer()->getNativeHandle());const auto dawHwnd=GetAncestor(static_cast<HWND>(d.getPeer()->getNativeHandle()),GA_ROOT);
    check(GetWindow(editorHwnd,GW_OWNER)==dawHwnd,"instrument editor owned by DAW");
    auto host=reinterpret_cast<HWND>(static_cast<std::intptr_t>(static_cast<juce::int64>(editor->getProperties()["mrs-native-host"])));check(IsWindow(GetWindow(host,GW_CHILD)),"instrument native child attached");
    for(int i=0;i<editor->getContentComponent()->getNumChildComponents();++i)if(auto* b=dynamic_cast<juce::TextButton*>(editor->getContentComponent()->getChildComponent(i));b&&b->getButtonText()=="Parameters")b->onClick();
    stage("generic owner");
    auto* generic=d.windows.back().get();check(generic!=editor&&GetWindow(static_cast<HWND>(generic->getPeer()->getNativeHandle()),GW_OWNER)==dawHwnd,"generic parameters also owned by DAW");
    d.toFront(false);check(editor->isVisible()&&generic->isVisible()&&IsWindow(GetWindow(host,GW_CHILD)),"DAW focus retains both editor views");d.closeEditors();
    stage("manual device");
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1},1});
    d.app.set_midi_input(id,"unavailable-fixture-port",-1,true);d.refresh(true);
    check(d.mixer.front()->pluginInsertionAt(d.mixer.front()->pluginDropArea().getTopLeft())==1,"effect drop preserves instrument first slot");
    check(d.app.engine()->enqueue_live_midi({d.app.engine()->midi_generation(),0,{0,mrs::processing::MidiKind::note_on,0,60,127}}),"live note ingress");
    // Let route reconfiguration's panic settle before the deterministic manual callback.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));std::array<float,256> audio{};d.app.engine()->process(nullptr,audio.data(),128);
    d.app.engine()->enqueue_live_midi({d.app.engine()->midi_generation(),0,{0,mrs::processing::MidiKind::note_on,0,60,127}});d.app.engine()->process(nullptr,audio.data(),128);
    check(audio.back()>0,"instrument sounds while transport stopped");d.action(42);d.app.engine()->process(nullptr,audio.data(),128);check(audio.back()==0,"panic menu");
    d.app.set_midi_input(id,"",-1,false);d.refresh(true);d.arrangement->rows.front()->refreshMidiStatus();
    stage("disconnected MIDI status");
    d.app.disconnect();d.app.set_midi_input(id,"winmm:0:0:Komplete Kontrol A49 regression:0",2,true);d.app.poll();
    const auto status=d.app.midi_status(id);check(status.find("Komplete Kontrol A49 regression")!=std::string::npos&&status.find("audio disconnected")!=std::string::npos&&status!="MIDI: off","selected MIDI port retained while audio disconnected");d.refresh(true);
    d.setWorkspace(mrs::desktop::Workspace::mix);d.selectedTrack=id;d.refresh(true);
    stage("snapshots");
    for(float scale:{1.f,1.5f}){auto snapshot=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});check(snapshot.getWidth()==juce::roundToInt(d.getWidth()*scale),"MIDI UI DPI snapshot");auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-midi-100-preview.png":"juce-midi-150-preview.png").createOutputStream();if(stream){stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(snapshot,*stream);}}
    d.catalog=original;d.app.disconnect();d.app.new_project();d.refresh(true);check(folder.getParentDirectory()==juce::File::getSpecialLocation(juce::File::tempDirectory)&&folder.getFileName().startsWith("mrs-midi4a"),"MIDI fixture cleanup scope");folder.deleteRecursively();
    stage("passed");
    if(addedPeer)d.removeFromDesktop();
}
void transportFocusSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.setSize(1400,900);
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto track=d.project()->tracks.front().id;
    std::array<float,256> audio{};
    auto render=[&]{d.app.engine()->process(nullptr,audio.data(),128);d.app.poll();};
    auto pump=[] {for(int i=0;i<10;++i){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    {
        d.addToDesktop(0);
        d.setVisible(true);d.toFront(true);d.app.stop();render();
        d.selectTrack(track,{});d.inspectorVisible=true;d.resized();d.refresh();
        auto* inspector=d.findChildWithID("channel-inspector");
        auto* button=inspector?inspector->findChildWithID("inspector-mute"):nullptr;
        check(button&&button->isShowing(),"inspector mute shown");
        const auto root=static_cast<HWND>(d.getPeer()->getNativeHandle());
        SetFocus(root);button->grabKeyboardFocus();
        check(button->hasKeyboardFocus(true),"inspector mute focus");
        for(auto state:{mrs::PlaybackState::playing,mrs::PlaybackState::stopped}){
            PostMessageW(root,WM_KEYDOWN,VK_SPACE,1);PostMessageW(root,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
            check(d.app.engine()->state().playback==state,"inspector button Space transport");
        }
        d.inspectorVisible=false;d.resized();
    }
    mrs::NativeInsert effect;effect.id=mrs::new_id();effect.kind=mrs::InsertKind::eq;
    d.applyChain(track,{effect});d.openInsert(track,effect.id);
    check(!d.windows.empty(),"effect window opens");
    auto* window=d.windows.back().get();
    auto* editor=window->getContentComponent();
    auto* value=dynamic_cast<juce::TextEditor*>(editor->findChildWithID("native-gain"));
    auto* apply=editor->findChildWithID("apply-native");
    check(value&&apply,"effect controls");
    window->toFront(true);
    const auto root=static_cast<HWND>(window->getPeer()->getNativeHandle());
    SetFocus(root);apply->grabKeyboardFocus();
    check(apply->hasKeyboardFocus(true),"effect button focus");
    for(auto state:{mrs::PlaybackState::playing,mrs::PlaybackState::stopped}){
        PostMessageW(root,WM_KEYDOWN,VK_SPACE,1);
        PostMessageW(root,WM_KEYDOWN,VK_SPACE,LPARAM{1}<<30);
        PostMessageW(root,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
        check(d.app.engine()->state().playback==state,"effect button Space toggles once");
    }
    value->grabKeyboardFocus();
    PostMessageW(root,WM_KEYDOWN,VK_SPACE,1);PostMessageW(root,WM_CHAR,L' ',1);
    PostMessageW(root,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
    check(value->getText().containsChar(' ')&&d.app.engine()->state().playback==mrs::PlaybackState::stopped,"effect text Space preserved");
    d.closeEditors();
}

void j2Smoke(Desktop& d,const juce::File& fixture){
    auto check=[](bool b,const char* text){if(!b)throw std::runtime_error(text);};
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    const auto first=d.project()->tracks.front().id;
    d.action(20);check(d.project()->tracks.size()==2,"add track binding");
    auto second=d.project()->tracks.back().id;d.app.rename_track(second,"Stereo guitar");
    d.action(21);auto bus=d.project()->tracks.back().id;
    d.app.set_track_output(first,bus);d.app.set_track_sends(second,{{bus,.5f,true}});d.refresh(true);
    check(d.mixer.size()==3&&d.arrangement->rows.size()==3,"multiple channel views");
    auto pump=[] {for(int i=0;i<10;++i){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    auto mixerInsert=[&](juce::Component& strip,const mrs::Id& slot){
        std::function<MixerInsert*(juce::Component&)> find=[&](juce::Component& node)->MixerInsert*{if(node.getComponentID()=="mixer-insert:"+juce::String(slot.value))return dynamic_cast<MixerInsert*>(&node);for(auto* child:node.getChildren())if(auto* found=find(*child))return found;return nullptr;};
        auto* row=find(strip);check(row!=nullptr,"mixer insert row found by stable slot identity");return row;
    };
    const auto beforeReorder=*d.project();
    const auto targetBounds=d.mixer[2]->getLocalBounds();
    juce::DragAndDropTarget::SourceDetails outsideDrop("mrs-track:"+juce::String(first.value),d.arrangement->rows[0].get(),{targetBounds.getRight()+1,targetBounds.getCentreY()});
    d.mixer[2]->itemDropped(outsideDrop);pump();check(*d.project()==beforeReorder,"outside mixer drop cannot reorder tracks");
    juce::DragAndDropTarget::SourceDetails trackDrop("mrs-track:"+juce::String(first.value),d.arrangement->rows[0].get(),{targetBounds.getRight()-2,targetBounds.getCentreY()});
    check(d.mixer[2]->isInterestedInDragSource(trackDrop),"mixer accepts track drag from arrangement");d.mixer[2]->itemDropped(trackDrop);pump();
    check(d.project()->tracks.back().id==first&&d.mixer.back()->target==first&&d.arrangement->rows.back()->target==first,"reorder synchronizes both views");
    check(d.project()->clips==beforeReorder.clips,"reorder retains clip identities and positions");d.action(10);check(*d.project()==beforeReorder,"reorder undo");
    juce::DragAndDropTarget::SourceDetails reverseDrop("mrs-track:"+juce::String(bus.value),d.mixer[2].get(),{400,Arrangement::header});
    check(d.arrangement->isInterestedInDragSource(reverseDrop),"arrangement accepts mixer track drag");d.arrangement->itemDropped(reverseDrop);pump();
    check(d.project()->tracks.front().id==bus&&d.mixer.front()->target==bus&&d.arrangement->rows.front()->target==bus,"reverse reorder synchronizes views");d.action(10);
    const auto reorderRevision=d.app.services().projects->state().revision;d.dropTrack("mrs-track:"+juce::String(first.value),1);pump();check(d.app.services().projects->state().revision==reorderRevision,"same position drag is no-op");
    d.app.set_track_armed(second,true);d.app.set_track_input(second,-1);d.refresh(true);
    check(d.app.track_armed(second),"arm binding");
    auto& fader=d.mixer[1]->gain;const auto initial=d.app.services().projects->state();const auto point=fader.knob().getCentre();
    auto event=[&](juce::Point<float> position,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),position,juce::ModifierKeys(mods),1,0,0,0,0,&fader,&fader,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    fader.mouseDown(event(point,juce::ModifierKeys::leftButtonModifier));fader.mouseDrag(event(point.translated(0,10),juce::ModifierKeys::leftButtonModifier));
    check(d.app.services().projects->state().revision==initial.revision,"mixer preview history");fader.mouseUp(event(point.translated(0,10),0));
    check(d.app.services().projects->state().revision==initial.revision+1,"mixer one undo");d.action(10);
    check(d.project()->tracks[1].mix==initial.project->tracks[1].mix,"shared strip undo");
    auto beforeHeight=d.arrangement->trackHeight;d.arrangement->wheel(.25f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier),500,300);
    check(d.arrangement->trackHeight>beforeHeight,"vertical zoom");
    const double scale=d.arrangement->pixelsPerSecond;d.arrangement->wheel(.25f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier),500,300);
    check(d.arrangement->pixelsPerSecond>scale,"horizontal zoom");
    d.arrangement->wheel(-.25f,juce::ModifierKeys(juce::ModifierKeys::shiftModifier),500,300);check(d.arrangement->horizontal>0,"horizontal scroll");
    d.setWorkspace(mrs::desktop::Workspace::arrange);check(!d.master->isVisible(),"arrange hides docked mixer");
    d.setWorkspace(mrs::desktop::Workspace::mix);check(d.master->isVisible(),"mix shows docked mixer");
    d.sidebar=false;d.resized();int width=d.arrangeArea.getWidth();d.sidebar=true;d.resized();check(d.arrangeArea.getWidth()<width,"browser resizes arrangement");
    // An ARA-enabled build always has an empty ARA 2 category, even when no
    // plugins are scanned. Only vendor/plugin entries must be absent here.
    auto* emptyRoot=d.browser->tree.getRootItem();
#ifdef MRS_HAS_ARA
    check(emptyRoot->getNumSubItems()==1&&emptyRoot->getSubItem(0)->getUniqueName()=="ARA 2"&&emptyRoot->getSubItem(0)->getNumSubItems()==0,"empty ARA browser category");
#else
    check(emptyRoot->getNumSubItems()==0,"empty browser");
#endif
    d.catalog={{"missing.vst3","00000000000000000000000000000001","Example","Example vendor","1"}};d.browser->rebuild();
    auto* populatedRoot=d.browser->tree.getRootItem();
    check(populatedRoot->getNumSubItems()>0&&!populatedRoot->getSubItem(populatedRoot->getNumSubItems()-1)->isOpen(),"vendors initially collapsed");d.catalog.clear();d.browser->rebuild();
    auto originalClip=d.project()->clips.front();d.app.move_clip(originalClip.id,second,4800);d.selectedClip=originalClip.id;d.app.seek(10000);
    std::array<float,256> audio{};auto render=[&]{d.app.engine()->process(nullptr,audio.data(),128);d.app.poll();};render();d.action(24);
    check(d.project()->clips.size()==2,"split binding");d.action(10);check(d.project()->clips.size()==1,"split undo");
    const auto emptyFaderHeight=d.mixer[1]->gain.getHeight();const auto emptyMixerHeight=d.mixArea.getHeight();
    // A channel colour swatch is a deliberately custom-painted TextButton,
    // not a flat mixer button. All ordinary buttons still share flat chrome.
    auto checkFlatButtons=[&](Strip& strip,const char* failure){
        // Locate the deliberately custom-painted swatch through Component's public API;
        // this smoke test must not depend on Strip's private implementation details.
        auto* swatch=strip.findChildWithID("channel-color");
        check(swatch!=nullptr&&dynamic_cast<juce::TextButton*>(swatch)!=nullptr,"Channel custom swatch identity");
        for(auto* child:strip.getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child)){
            if(child==swatch)continue;
            check(static_cast<bool>(button->getProperties()["flatMixerButton"]),failure);
        }
    };
    for(const auto& strip:d.mixer)checkFlatButtons(*strip,"channel buttons use flat mixer style");
    checkFlatButtons(*d.master,"Master buttons use flat mixer style");
    {juce::TextButton flat;flat.setLookAndFeel(&d.theme);flat.getProperties().set("flatMixerButton",true);flat.setSize(80,28);const auto picture=flat.createComponentSnapshot(flat.getLocalBounds(),true,1.f,juce::SoftwareImageType{});const auto expected=juce::Colour(raised);check(picture.getPixelAt(4,8)==expected&&picture.getPixelAt(4,20)==expected,"flat mixer button uses reference raised fill without bevel");flat.setLookAndFeel(nullptr);}
    for(auto* strip:std::array<Strip*,3>{d.mixer[0].get(),d.mixer[1].get(),d.master.get()}){
        const auto snapshot=strip->createComponentSnapshot(strip->getLocalBounds(),true,1.f,juce::SoftwareImageType{});
        check(snapshot.getPixelAt(strip->getWidth()-2,35)==juce::Colour(panel),"Mix/Master background matches track channel");
    }
    {juce::Image image(juce::Image::ARGB,100,60,true,juce::SoftwareImageType{});{juce::Graphics g(image);d.theme.drawPopupMenuBackground(g,100,60);}
        check(std::abs(image.getPixelAt(20,20).getFloatAlpha()-.95f)<.01f&&image.getPixelAt(0,20)==juce::Colour(menuBorder),"menu browser surface and subtle border");}
    {
        auto menu=d.pluginMenu();menu.setLookAndFeel(&d.theme);menu.addSeparator();menu.addItem(9001,"Disabled item",false);menu.addItem(9002,"Selected item",true,true);
        if(!d.getPeer())d.addToDesktop(0);d.setVisible(true);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&d).withParentComponent(&d).withMinimumWidth(280),[](int){});
        auto* popup=d.getChildComponent(d.getNumChildComponents()-1);check(popup!=nullptr,"plugin popup renders with shared theme");
        for(float previewScale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-plugin-menu-"+juce::String(static_cast<int>(previewScale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"plugin menu snapshot stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(popup->createComponentSnapshot(popup->getLocalBounds(),true,previewScale,juce::SoftwareImageType{}),*stream),"plugin menu snapshot");}
        juce::PopupMenu::dismissAllActiveMenus();
    }
    mrs::NativeInsert eq;eq.id=mrs::new_id();eq.kind=mrs::InsertKind::channel_eq;d.applyChain(second,{eq});
    check(d.mixer[1]->gain.getHeight()==emptyFaderHeight&&d.mixArea.getHeight()>emptyMixerHeight,"inserts grow header without shrinking faders");
    {
        const auto generation=d.app.insert_generation();const auto revision=d.app.services().projects->state().revision;
        auto* row=mixerInsert(*d.mixer[1],eq.id);const auto visibleEditors=std::count_if(d.windows.begin(),d.windows.end(),[](const auto& w){return w->isVisible();});
        check(row->getComponentAt(row->bypass.getBounds().getCentre())==&row->bypass&&row->getComponentAt(row->editor.getBounds().getCentre())==&row->editor,"mixer bypass/editor hit regions are separate");
        check(row->bypass.getParentComponent()==&row->editor&&row->editor.getBounds()==row->getLocalBounds()&&row->bypass.getRight()<17,"power lies inside shared plugin surface before text inset");
        check(row->bypass.getWidth()==13&&row->bypass.getHeight()==13&&row->bypass.getButtonText().isEmpty()&&row->bypass.iconColour()==juce::Colour(0xff3098ee)&&row->bypass.iconColour().getPerceivedBrightness()>juce::Colour(0xff006dcc).getPerceivedBrightness(),"compact transparent power icon is brighter than the original mixer blue");
        // Slate changed the global accent, not the power glyph or its reference blue.
        const auto surfaceColour=row->editor.findColour(juce::TextButton::buttonColourId);
        check(row->bypass.iconColour().getPerceivedBrightness()>surfaceColour.getPerceivedBrightness(),"active power icon contrasts with insert surface");
        row->bypass.triggerClick();pump();render();
        check(d.chain(second).front().bypass&&d.app.services().projects->state().revision==revision+1&&d.app.insert_generation()==generation,"native mixer bypass single Undo without graph rebuild");
        check(mixerInsert(*d.mixer[1],eq.id)->bypass.getToggleState()&&std::count_if(d.windows.begin(),d.windows.end(),[](const auto& w){return w->isVisible();})==visibleEditors,"mixer bypass reflects model and does not open editor");
        check(mixerInsert(*d.mixer[1],eq.id)->bypass.iconColour()==juce::Colour(0xffbdc6cf),"bypassed power icon is brighter neutral grey");
        check(mrs::deserialize(mrs::serialize(*d.project()))==*d.project(),"mixer bypass project serialization round trip");
        d.action(10);check(!d.chain(second).front().bypass&&!mixerInsert(*d.mixer[1],eq.id)->bypass.getToggleState(),"mixer bypass Undo refresh");
        d.action(11);check(d.chain(second).front().bypass&&mixerInsert(*d.mixer[1],eq.id)->bypass.getToggleState(),"mixer bypass Redo refresh");d.action(10);
        d.app.play();render();mixerInsert(*d.mixer[1],eq.id)->onPower(true);pump();render();
        check(!d.chain(second).front().full_bypass&&mixerInsert(*d.mixer[1],eq.id)->bypass.iconColour()==juce::Colour(ConceptSkin::amber),"Ctrl+click keeps latency and shows yellow");
        check(d.chain(second).front().bypass&&d.app.engine()->state().playback==mrs::PlaybackState::playing,"native mixer bypass during playback");d.app.stop();render();d.action(10);
        auto busFx=eq;busFx.id=mrs::new_id();auto masterFx=eq;masterFx.id=mrs::new_id();d.applyChain(bus,{busFx});d.applyChain(std::nullopt,{masterFx});
        mixerInsert(*d.mixer[2],busFx.id)->bypass.triggerClick();pump();mixerInsert(*d.master,masterFx.id)->bypass.triggerClick();pump();render();
        check(d.chain(bus).front().bypass&&d.chain(std::nullopt).front().bypass&&!d.chain(second).front().bypass,"bus/Master mixer bypass targets isolated");
        for(const float bypassScale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(bypassScale==1.f?"juce-mixer-bypass-100-preview.png":"juce-mixer-bypass-150-preview.png").createOutputStream();check(stream!=nullptr,"mixer bypass preview stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,bypassScale,juce::SoftwareImageType{}),*stream);}
        d.applyChain(bus,{});d.applyChain(std::nullopt,{});
        // A queued click must not mutate a slot removed before dispatch.
        mixerInsert(*d.mixer[1],eq.id)->bypass.onClick();d.applyChain(second,{});const auto retiredRevision=d.app.services().projects->state().revision;pump();
        check(d.app.services().projects->state().revision==retiredRevision&&d.message.isEmpty(),"retired mixer insert queued action is harmless");d.applyChain(second,{eq});
    }
    std::vector<mrs::NativeInsert> longChain{eq};for(int i=0;i<7;++i){auto effect=eq;effect.id=mrs::new_id();longChain.push_back(effect);}d.applyChain(second,longChain);
    check(d.mixer[1]->gain.getHeight()==emptyFaderHeight&&d.mixer[0]->gain.getHeight()==emptyFaderHeight,"long insert chain retains equal fixed fader heights");
    const auto originalMixerSetting=d.view.mixerHeight;const auto originalEditorSetting=d.view.editorHeight;
    d.resizeMixer(10000);check(d.mixArea.getHeight()==d.getHeight()-292-20,"mixer maximum follows window, not insert count");
    const auto largestDock=d.mixArea.getHeight();d.resizeMixer(260);
    check(d.mixArea.getHeight()<largestDock&&d.mixer[1]->gain.getHeight()==emptyFaderHeight&&d.master->gain.getHeight()==emptyFaderHeight,"dock contraction does not change track or Master faders");
    const auto insertTop=d.mixer[1]->getLocalPoint(mixerInsert(*d.mixer[1],eq.id),juce::Point<int>{});
    d.resizeMixer(10000);check(d.mixer[1]->getLocalPoint(mixerInsert(*d.mixer[1],eq.id),juce::Point<int>{})==insertTop,"insert rows stay pinned to top while empty area expands");d.applyChain(second,{eq});
    d.action(10);check(d.mixer[1]->gain.getHeight()==emptyFaderHeight,"insert Undo keeps fixed fader");d.action(11);
    d.resizeMixer(10000);check(d.mixArea.getHeight()==largestDock,"short chain permits same free expansion as long chain");
    auto otherChain=longChain;for(auto& effect:otherChain)effect.id=mrs::new_id();
    d.applyChain(bus,otherChain);d.resizeMixer(10000);check(d.mixArea.getHeight()==largestDock,"Bus does not impose content cap");d.applyChain(bus,{});
    for(auto& effect:otherChain)effect.id=mrs::new_id();
    d.applyChain(std::nullopt,otherChain);d.resizeMixer(10000);check(d.mixArea.getHeight()==largestDock,"Master does not impose content cap");
    const auto savedWindow=d.getBounds();d.setSize(1200,700);d.resizeMixer(10000);
    check(d.arrangeArea.getHeight()>=140&&d.master->gain.getHeight()==emptyFaderHeight&&d.master->gain.getY()>50&&d.master->gain.getBottom()<d.master->getHeight(),"small window keeps fixed faders and arrangement usable");
    for(const float heightScale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(heightScale==1.f?"juce-mixer-height-small-100-preview.png":"juce-mixer-height-small-150-preview.png").createOutputStream();check(stream!=nullptr,"mixer height snapshot stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,heightScale,juce::SoftwareImageType{}),*stream);}
    d.setBounds(savedWindow);d.applyChain(std::nullopt,{});d.applyChain(second,{});d.resizeMixer(10000);
    check(d.mixArea.getHeight()==largestDock,"empty inserts area freely expands to window limit");
    d.applyChain(second,{eq});d.resizeMixer(originalMixerSetting);
    check(d.view.editorHeight==originalEditorSetting,"mixer limit does not alter saved Edit height");d.openInsert(second,eq.id);
    check(!d.windows.empty()&&d.windows.back()->isVisible(),"native editor bridge");d.closeEditors();
    d.openInsert(second,eq.id);auto* editor=d.windows.back()->getContentComponent();referencePreview(*editor,"native-eq-theme");
    auto eqEvent=[&](juce::Point<float> p,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(mods),1,0,0,0,0,editor,editor,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true);};
    const auto eqRevision=d.app.services().projects->state().revision;d.app.play();render();
    const float midX=24+static_cast<float>(std::log(1000./20)/std::log(1000.))*660;
    editor->mouseDown(eqEvent({midX,193},juce::ModifierKeys::leftButtonModifier));editor->mouseDrag(eqEvent({midX+30,173},juce::ModifierKeys::leftButtonModifier));
    check(d.app.services().projects->state().revision==eqRevision,"live EQ preview");editor->mouseUp(eqEvent({midX+30,173},0));render();
    check(d.chain(second).front().bands[2].gain>0&&d.app.services().projects->state().revision==eqRevision+1,"live EQ commit");
    d.app.stop();render();d.closeEditors();
    auto effects=d.chain(second);mrs::NativeInsert legacy;legacy.id=mrs::new_id();legacy.kind=mrs::InsertKind::eq;legacy.gain=4;effects.push_back(legacy);d.applyChain(second,effects);d.openInsert(second,legacy.id);
    auto* legacyEditor=d.windows.back()->getContentComponent();auto* valueEditor=dynamic_cast<juce::TextEditor*>(legacyEditor->findChildWithID("native-gain"));auto* applyButton=dynamic_cast<juce::TextButton*>(legacyEditor->findChildWithID("apply-native"));
    check(valueEditor&&applyButton&&valueEditor->getText().getFloatValue()==4,"legacy EQ dB display");valueEditor->setText("6",false);applyButton->onClick();check(d.chain(second).back().gain==6,"legacy EQ dB commit");
    {
        auto* effectWindow=d.windows.back().get();effectWindow->toFront(true);legacyEditor->grabKeyboardFocus();
        const auto root=static_cast<HWND>(effectWindow->getPeer()->getNativeHandle());SetFocus(root);d.app.stop();render();
        auto space=[&](bool repeat=false){PostMessageW(root,WM_KEYDOWN,VK_SPACE,repeat?(LPARAM{1}<<30):1);};
        space();space(true);PostMessageW(root,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
        check(d.app.engine()->state().playback==mrs::PlaybackState::playing,"audio effect parameter editor Space starts once");
        space();PostMessageW(root,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
        check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"audio effect parameter editor Space stops");
        valueEditor->grabKeyboardFocus();valueEditor->setCaretPosition(valueEditor->getText().length());space();PostMessageW(root,WM_CHAR,L' ',1);PostMessageW(root,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
        check(valueEditor->getText().containsChar(' ')&&d.app.engine()->state().playback==mrs::PlaybackState::stopped,"audio parameter text Space preserved");
        legacyEditor->grabKeyboardFocus();space();MSG queued{};check(PeekMessageW(&queued,root,WM_KEYDOWN,WM_KEYDOWN,PM_REMOVE)!=0,"queued effect Space fixture");
        d.closeEditors();pump();render();check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"retired audio editor cancels queued Space");
    }
    effects.pop_back();d.applyChain(second,effects);
    if(fixture!=juce::File()){
        d.catalog=mrs::processing::probe_vst3(std::string(fixture.getFullPathName().toUTF8()));check(!d.catalog.empty(),"fixture probe");
        juce::DragAndDropTarget::SourceDetails drop("vst3:0",d.browser.get(),{50,50});
        const auto revision=d.app.services().projects->state().revision;d.mixer[1]->itemDropped(drop);pump();
        check(d.app.services().projects->state().revision==revision+1,"plugin drop commits once");
        d.closeEditors();d.resetDevice();
        // resetDevice starts the threaded Offline clock. All render() calls in
        // this regression must instead have a single, manually driven owner.
        d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
        d.applyChain(second,d.chain(second));
        auto plugin=d.chain(second).back();d.openInsert(second,plugin.id);check(d.windows.back()->isVisible()&&static_cast<bool>(d.windows.back()->getProperties()["mrs-native-editor"]),"VST3 HWND bridge after offline insert rebuild");
        auto* pluginWindow=d.windows.back().get();
        {
            const auto host=reinterpret_cast<HWND>(static_cast<std::intptr_t>(static_cast<juce::int64>(pluginWindow->getProperties()["mrs-native-host"])));
            const auto child=GetWindow(host,GW_CHILD);check(child!=nullptr,"Space fixture native child");
            pluginWindow->toFront(true);SetFocus(child);d.app.stop();render();
            auto postSpace=[&](HWND target,bool repeat=false){PostMessageW(target,WM_KEYDOWN,VK_SPACE,repeat?(LPARAM{1}<<30):1);};
            postSpace(child);postSpace(child,true);PostMessageW(child,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
            check(d.app.engine()->state().playback==mrs::PlaybackState::playing,"native editor Space starts once, repeat ignored");
            postSpace(child);PostMessageW(child,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
            check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"native editor Space uses shared stop policy");
            auto edit=CreateWindowW(L"EDIT",L"",WS_CHILD|WS_VISIBLE,0,0,100,20,host,nullptr,GetModuleHandleW(nullptr),nullptr);check(edit!=nullptr,"native text fixture");SetFocus(edit);
            postSpace(edit);PostMessageW(edit,WM_CHAR,L' ',1);PostMessageW(edit,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();wchar_t text[8]{};GetWindowTextW(edit,text,8);
            check(text[0]==L' '&&d.app.engine()->state().playback==mrs::PlaybackState::stopped,"native text field keeps Space without transport");DestroyWindow(edit);SetFocus(child);
            BYTE keys[256]{};GetKeyboardState(keys);auto modified=std::array<BYTE,256>{};std::copy_n(keys,256,modified.begin());modified[VK_CONTROL]=0x80;SetKeyboardState(modified.data());postSpace(child);PostMessageW(child,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();SetKeyboardState(keys);render();
            check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"modified native Space is not transport");
            juce::Component modal;modal.enterModalState(false);postSpace(child);PostMessageW(child,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
            check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"modal native Space is not transport");modal.exitModalState(0);pump();
            const auto outside=CreateWindowW(L"STATIC",L"Unrelated fixture window",WS_POPUP,0,0,20,20,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);SetFocus(outside);postSpace(outside);PostMessageW(outside,WM_KEYUP,VK_SPACE,LPARAM{1}<<31);pump();render();
            check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"unrelated native window is untouched");DestroyWindow(outside);SetFocus(child);
        }
        RECT client{};GetClientRect(reinterpret_cast<HWND>(static_cast<std::intptr_t>(static_cast<juce::int64>(pluginWindow->getProperties()["mrs-native-host"]))),&client);
        check(std::abs(client.right-320)<=1&&std::abs(client.bottom-120)<=1,"native plugin physical dimensions");
        for(const double editorScale:{1.,1.5,2.}){pluginWindow->getPeer()->setCustomPlatformScaleFactor(editorScale);pluginWindow->fitNativeEditor(320,120);
            // A forced peer scale does not change Windows non-client metrics. Check the
            // JUCE content conversion here; real HWND client dimensions above use OS DPI.
            auto* content=pluginWindow->getContentComponent();if(std::abs(content->getWidth()*editorScale-320)>1||std::abs(content->getHeight()*editorScale-120)>1)throw std::runtime_error("native editor content DPI conversion "+std::to_string(editorScale)+" "+std::to_string(content->getWidth())+","+std::to_string(content->getHeight()));}
        pluginWindow->getPeer()->setCustomPlatformScaleFactor({});pluginWindow->fitNativeEditor(320,120);
        const auto count=d.windows.size();d.openInsert(second,plugin.id);check(d.windows.size()==count,"editor repeated-click reuse");
        d.closeEditors();
        auto fixStage=[](const char* text){juce::File::getCurrentWorkingDirectory().getChildFile("fix1-editor-stage.txt").replaceWithText(text);};fixStage("prepare second plugin");
        auto peerPlugin=plugin;peerPlugin.id=mrs::new_id();d.applyChain(std::nullopt,{peerPlugin});
        if(!d.getPeer())d.addToDesktop(0);
        fixStage("open pin");
        d.openInsert(second,plugin.id);auto* pinned=d.windows.back().get();
        auto button=[&](EditorWindow* w,const juce::String& id){for(int i=0;i<w->getContentComponent()->getNumChildComponents();++i)if(auto* b=dynamic_cast<juce::TextButton*>(w->getContentComponent()->getChildComponent(i));b&&b->getComponentID()==id)return b;return static_cast<juce::TextButton*>(nullptr);};
        fixStage("pin button");
        check(GetWindow(static_cast<HWND>(pinned->getPeer()->getNativeHandle()),GW_OWNER)==static_cast<HWND>(d.getPeer()->getNativeHandle()),"plugin editor is owned by MR Studio HWND");
        auto* pin=button(pinned,"plugin-pin");check(pin!=nullptr,"native editor exposes Pin");pin->setToggleState(true,juce::dontSendNotification);pin->onClick();
        {auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-plugin-pin-preview.png").createOutputStream();if(stream){stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(pinned->getContentComponent()->createComponentSnapshot(pinned->getContentComponent()->getLocalBounds(),true,1.f,juce::SoftwareImageType{}),*stream);}}
        referencePreview(*pinned->getContentComponent(),"host-editor-theme");fixStage("other editor");
        d.openInsert(std::nullopt,peerPlugin.id);auto* other=d.windows.back().get();
        auto hostOf=[](EditorWindow* w){return reinterpret_cast<HWND>(static_cast<std::intptr_t>(static_cast<juce::int64>(w->getProperties()["mrs-native-host"])));};
        check(pinned->isVisible()&&other->isVisible()&&IsWindow(GetWindow(hostOf(pinned),GW_CHILD))&&IsWindow(GetWindow(hostOf(other),GW_CHILD)),"Pin permits two independent native editors");
        {
            const auto original=d.chain(second);auto reordered=original;std::reverse(reordered.begin(),reordered.end());
            const auto generation=d.app.insert_generation();const auto child=GetWindow(hostOf(pinned),GW_CHILD);const auto otherChild=GetWindow(hostOf(other),GW_CHILD);
            const auto store=d.app.services().projects;const auto dropRevision=store->state().revision;d.insertDrag=Desktop::InsertDrag{store,dropRevision,second,plugin.id};
            const auto area=d.mixer[1]->pluginDropArea();juce::DragAndDropTarget::SourceDetails details(juce::var("mrs-insert:"+juce::String::fromUTF8(plugin.id.value.c_str())),mixerInsert(*d.mixer[1],plugin.id),{area.getX()+2,area.getY()+2});
            d.mixer[1]->itemDragEnter(details);check(store->state().revision==dropRevision,"#210 drop preview does not mutate project");
            {auto image=d.mixer[1]->createComponentSnapshot(d.mixer[1]->getLocalBounds(),true,1.f,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-insert210-drop.png").createOutputStream();if(stream){stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(image,*stream);}}
            d.mixer[1]->itemDropped(details);pump();render();check(d.chain(second)==reordered,"#210 Mixer drop commits at preview boundary");d.action(10);render();
            d.insertDrag->revision=dropRevision;check(!d.insertDropAllowed(second),"#210 stale drag dropRevision rejected");d.insertDrag.reset();
            d.applyChain(second,reordered);render();pump();check(d.message.isEmpty()&&d.app.insert_generation()==generation&&GetWindow(hostOf(pinned),GW_CHILD)==child&&GetWindow(hostOf(other),GW_CHILD)==otherChild,"#210 reorder retains exact VST3 editor and unrelated chain");
            d.action(10);render();check(d.chain(second)==original&&pinned->isVisible()&&GetWindow(hostOf(pinned),GW_CHILD)==child,"#210 reorder Undo retains native view");
            d.action(11);render();check(d.chain(second)==reordered&&GetWindow(hostOf(pinned),GW_CHILD)==child,"#210 reorder Redo retains native view");d.action(10);render();
            auto mixed=d.chain(second);mixed.front().bypass=true;d.applyChain(second,mixed);render();
            d.toggleInsertPower(second);render();const auto disabled=d.chain(second);check(std::all_of(disabled.begin(),disabled.end(),[](const auto& fx){return fx.bypass;}),"#210 group power disables FX");
            d.toggleInsertPower(second);render();check(d.chain(second)==mixed&&GetWindow(hostOf(pinned),GW_CHILD)==child,"#210 group power restores mixed mask and native view");
            d.action(10);render();check(pinned->isVisible()&&GetWindow(hostOf(pinned),GW_CHILD)==child,"#210 power Undo retains editor");d.action(11);render();d.applyChain(second,original);render();
            const auto encoded=ViewSettings::decode(d.view.encode());check(encoded.nativeEditorViews.at(juce::String::fromUTF8(plugin.id.value.c_str())).pinned,"#210 pin persists in encoded preferences");
            pinned->closeButtonPressed();d.openInsert(second,plugin.id);pinned=d.windows.back().get();pin=button(pinned,"plugin-pin");check(pin->getToggleState()&&static_cast<bool>(pinned->getProperties()["mrs-pinned"]),"#210 pin survives close/reopen");d.openInsert(std::nullopt,peerPlugin.id);other=d.windows.back().get();
        }
        fixStage("bypass loops");
        const auto bypassGeneration=d.app.insert_generation();const auto bypassChild=GetWindow(hostOf(pinned),GW_CHILD);
        for(int i=0;i<4;++i){const bool bypassBefore=d.chain(second).back().bypass;button(pinned,"plugin-bypass")->onClick();check(d.chain(second).back().bypass!=bypassBefore,"bypass button commits project state");render();pump();
            check(d.message.isEmpty()&&pinned->isVisible()&&other->isVisible()&&IsWindow(GetWindow(hostOf(pinned),GW_CHILD))&&IsWindow(GetWindow(hostOf(other),GW_CHILD)),"bypass reconnects both native views without white host");}
        {
            const auto windowsBefore=d.windows.size();const auto latency=d.app.engine()->compensation().output;
            check(d.app.insert_generation()==bypassGeneration&&GetWindow(hostOf(pinned),GW_CHILD)==bypassChild,"bypass retains graph and exact editor child");
            check(latency>=14,"fixture track plus Master PDC active");
            mixerInsert(*d.mixer[1],plugin.id)->bypass.triggerClick();pump();render();
            check(d.chain(second).back().full_bypass&&d.app.plugin_latency(second,plugin.id)==0,"full bypass removes only the fixture contribution");
            check(d.app.engine()->compensation().output<=latency,"full bypass does not increase global PDC");
            mixerInsert(*d.mixer[1],plugin.id)->onPower(true);pump();render();
            check(d.chain(second).back().bypass&&!d.chain(second).back().full_bypass&&d.app.engine()->compensation().output==latency,"yellow VST3 bypass retains PDC");
            for(int wait=0;wait<20&&!static_cast<bool>(button(pinned,"plugin-bypass")->getProperties()["mrDelayedBypass"]);++wait)pump();
            check(static_cast<bool>(button(pinned,"plugin-bypass")->getProperties()["mrDelayedBypass"])&&
                  mixerInsert(*d.mixer[1],plugin.id)->bypass.iconColour()==juce::Colour(ConceptSkin::amber),
                  "yellow bypass synchronized across mixer and editor");
            referencePreview(*d.mixer[1],"insert-bypass-yellow");
            mixerInsert(*d.mixer[1],plugin.id)->bypass.triggerClick();pump();render();
            check(d.chain(second).back().full_bypass,"yellow to grey bypass");
            check(d.windows.size()==windowsBefore&&pinned->isVisible()&&other->isVisible()&&IsWindow(GetWindow(hostOf(pinned),GW_CHILD))&&IsWindow(GetWindow(hostOf(other),GW_CHILD)),"mixer bypass reconnects existing native views without opening editor");
            mixerInsert(*d.mixer[1],plugin.id)->bypass.triggerClick();pump();render();check(!d.chain(second).back().bypass&&d.app.engine()->compensation().output==latency,"mixer VST3 enable restores PDC");
            d.app.play();render();const auto playingRevision=d.app.services().projects->state().revision;
            mixerInsert(*d.mixer[1],plugin.id)->onPower(true);pump();render();
            check(!d.chain(second).back().full_bypass&&d.app.engine()->compensation().output==latency,"playing yellow bypass retains PDC");
            check(d.chain(second).back().bypass&&mixerInsert(*d.mixer[1],plugin.id)->bypass.getToggleState()&&d.app.services().projects->state().revision==playingRevision+1&&d.message.isEmpty(),"playing VST3 bypass keeps processor and PDC");
            d.message.clear();d.app.stop();render();
        }
        {
            auto control=[&](Strip& strip,const char* id){for(auto* child:strip.getChildren())if(child->getComponentID()==id)return dynamic_cast<juce::TextButton*>(child);return static_cast<juce::TextButton*>(nullptr);};
            d.app.set_track_armed(second,false);d.app.set_track_monitoring(second,false);render();
            const auto generation=d.app.insert_generation();const auto child=GetWindow(hostOf(pinned),GW_CHILD);
            d.app.set_track_armed(second,true);d.refresh(true);render();pump();
            auto* r=control(*d.mixer[1],"track-arm");auto* i=control(*d.mixer[1],"track-monitor");
            check(r&&i&&r->isVisible()&&i->isVisible()&&r->getToggleState()&&i->getToggleState(),"mixer R enables I and reflects arrangement state");
            check(r->findColour(juce::TextButton::buttonOnColourId)==juce::Colour(0xffd94747)&&r->getY()>d.mixer[1]->gain.getBottom(),"armed R is red below M/S");
            for(float irPreviewScale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-mixer-ir-"+juce::String(static_cast<int>(irPreviewScale*100))+"-preview.png").createOutputStream();if(stream){stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,irPreviewScale,juce::SoftwareImageType{}),*stream);}}
            d.app.set_track_monitoring(second,false);d.refresh(true);render();d.action(10);render();d.action(11);render();
            d.app.set_track_armed(second,false);d.app.set_track_monitoring(second,true);render();d.app.set_track_monitoring(second,false);render();d.refresh(true);pump();
            check(d.app.insert_generation()==generation&&pinned->isVisible()&&GetWindow(hostOf(pinned),GW_CHILD)==child,"I/R and monitor history retain exact native editor and processor");
            auto* plus=control(*d.mixer[1],"mixer-add-insert");
            auto* power=control(*d.mixer[1],"mixer-inserts-power");
            const auto title=d.mixer[1]->nameBounds();
            check(plus&&power&&plus->isVisible()&&power->isVisible()&&plus->getY()<24&&
                  plus->getX()>=power->getRight()&&plus->getRight()==d.mixer[1]->getWidth()-6&&
                  title.getY()>plus->getBottom()&&title.getRight()==plus->getRight(),
                  "insert header has power left and add right, aligned with the channel name below");
            for(auto* c:d.mixer[1]->getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(c))check(!b->getButtonText().startsWith("Inserts"),"obsolete Inserts button removed");
            const auto area=d.mixer[1]->pluginDropArea();const auto middle=juce::Point<int>(area.getCentreX(),area.getY()+20);
            check(d.mixer[1]->pluginInsertionAt(middle)==1,"drop between first and second insert");
            juce::DragAndDropTarget::SourceDetails insertDrop("vst3:0",d.browser.get(),middle);
            auto noDropImage=d.mixer[1]->createComponentSnapshot(d.mixer[1]->getLocalBounds(),true,1.f,juce::SoftwareImageType{});
            d.mixer[1]->itemDragEnter(insertDrop);auto image=d.mixer[1]->createComponentSnapshot(d.mixer[1]->getLocalBounds(),true,1.f,juce::SoftwareImageType{});
            check(image.getPixelAt(area.getX()+2,area.getY()+20)==juce::Colour(accent),"drop insertion line visible over child buttons");
            check(image.getPixelAt(area.getX()+2,area.getBottom()-5)==noDropImage.getPixelAt(area.getX()+2,area.getBottom()-5),"drop leaves insert area unfilled");
            d.browser->rebuild();
            // Studio with ARA enabled lists ARA 2 before the VST3 vendors.
            const auto childNamed=[](juce::TreeViewItem* parent,const std::string& name){
                for(int i=0;i<parent->getNumSubItems();++i){
                    auto* child=parent->getSubItem(i);
                    if(child->getUniqueName()==juce::String::fromUTF8(name.c_str()))return child;
                }
                return static_cast<juce::TreeViewItem*>(nullptr);
            };
            auto* vendorNode=childNamed(d.browser->tree.getRootItem(),d.catalog.front().vendor);
            check(vendorNode!=nullptr,"fixture vendor in browser");vendorNode->setOpen(true);
            auto* pluginNode=childNamed(vendorNode,d.catalog.front().name);
            check(pluginNode!=nullptr,"fixture plugin in browser");pluginNode->setSelected(true,true);
            check(pluginNode->isSelected(),"VST3 browser selection state");referencePreview(*d.browser,"vst3-theme");
            juce::Image selectedNode(juce::Image::ARGB,200,24,true);{juce::Graphics selectedGraphics(selectedNode);pluginNode->paintItem(selectedGraphics,200,24);}
            auto selectedStream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-browser-selected-preview.png").createOutputStream();if(selectedStream)juce::PNGImageFormat().writeImageToStream(selectedNode,*selectedStream);
            const auto* browserTheme=dynamic_cast<const Theme*>(&d.browser->tree.getLookAndFeel());
            const auto selectionColour=browserTheme&&browserTheme->conceptSkin()?ConceptSkin::selection:accent;
            check(selectedNode.getPixelAt(198,12)==juce::Colour(selectionColour),"VST3 browser selected name has accent background");
            for(float irPreviewScale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-mixer-drop-"+juce::String(static_cast<int>(irPreviewScale*100))+"-preview.png").createOutputStream();if(stream){stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(d.mixer[1]->createComponentSnapshot(d.mixer[1]->getLocalBounds(),true,irPreviewScale,juce::SoftwareImageType{}),*stream);}}

            d.mixer[1]->itemDragExit(insertDrop);
            const auto original=d.chain(second);d.mixer[1]->itemDropped(insertDrop);pump();
            const auto added=d.chain(second);check(added.size()==original.size()+1&&added.front().id==original.front().id&&added[2].id==original[1].id,"browser drop inserts at highlighted boundary");
            d.closeEditors();d.action(10);check(d.chain(second)==original,"positional plugin insert Undo");
            d.openInsert(second,plugin.id);pinned=d.windows.back().get();pin=button(pinned,"plugin-pin");pin->setToggleState(true,juce::dontSendNotification);pin->onClick();d.openInsert(std::nullopt,peerPlugin.id);other=d.windows.back().get();
        }
        fixStage("close other");
        other->closeButtonPressed();check(pinned->isVisible()&&IsWindow(GetWindow(hostOf(pinned),GW_CHILD)),"closing one editor retains pinned native view");
        fixStage("hover");
        SendMessageW(hostOf(pinned),WM_MOUSEMOVE,0,MAKELPARAM(5,5));SendMessageW(hostOf(pinned),WM_MOUSELEAVE,0,0);d.toFront(false);pump();
        check(pinned->isVisible()&&IsWindow(GetWindow(hostOf(pinned),GW_CHILD)),"hover and focus changes retain editor");
        fixStage("unpin");
        pin->setToggleState(false,juce::dontSendNotification);pin->onClick();d.openInsert(std::nullopt,peerPlugin.id);
        check(!pinned->isVisible(),"unpin restores close on opening another plugin");
        fixStage("cleanup");
        d.closeEditors();d.applyChain(std::nullopt,{});
        auto savedPreset=d.app.capture_insert(second,plugin.id);d.app.load_insert_preset(second,savedPreset);d.openInsert(second,plugin.id);
        auto* presetWindow=d.windows.back().get();auto host=reinterpret_cast<HWND>(static_cast<std::intptr_t>(static_cast<juce::int64>(presetWindow->getProperties()["mrs-native-host"])));
        auto child=GetWindow(host,GW_CHILD);check(child!=nullptr,"preset fixture native child");
        SendMessageW(child,WM_COMMAND,MAKEWPARAM(1,BN_CLICKED),0);d.app.poll();
        check(d.app.capture_insert(second,plugin.id).component_state!=savedPreset.component_state,"fixture edits DSP before preset load");
        const auto presetFile=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-preset-load",".mrspreset",false);
        publishSettings(presetFile,encodePreset(savedPreset));d.refreshPresetLists();
        check(presetWindow->isVisible()&&IsWindow(child),"preset list refresh keeps native editor alive");
        const auto beforeLoad=d.app.services().projects->state().revision;d.loadPresetFile(second,plugin.id,presetFile);
        check(d.message.isEmpty()&&d.app.services().projects->state().revision==beforeLoad+1,"same snapshot preset restores DSP and records newly selected name once");
        auto* presetSelector=dynamic_cast<juce::ComboBox*>(presetWindow->getContentComponent()->findChildWithID("preset-library"));
        check(presetSelector&&presetSelector->getWidth()==300&&presetSelector->getHeight()==24&&presetSelector->getText()==presetLabel(presetFile,presetFolder(savedPreset)),"compact selector displays current preset");
        const auto namedRevision=d.app.services().projects->state().revision;d.loadPresetFile(second,plugin.id,presetFile);
        check(d.message.isEmpty()&&d.app.services().projects->state().revision==namedRevision,"same named preset retains no-op history");
        for(float previewScale:{1.f,1.5f}){auto output=juce::File::getCurrentWorkingDirectory().getChildFile(previewScale==1.f?"juce-preset-selector-100-preview.png":"juce-preset-selector-150-preview.png").createOutputStream();if(output){output->setPosition(0);output->truncate();juce::PNGImageFormat format;format.writeImageToStream(presetSelector->createComponentSnapshot(presetSelector->getLocalBounds(),true,previewScale,juce::SoftwareImageType{}),*output);}}
        check(presetWindow->isVisible()&&IsWindow(child)&&d.windows.back().get()==presetWindow,"preset load preserves editor HWND and window identity");
        check(d.app.capture_insert(second,plugin.id).component_state==savedPreset.component_state,"preset equal to project snapshot replaces edited live DSP");
        auto badPreset=savedPreset;badPreset.component_state={std::byte{0},std::byte{0},std::byte{0},std::byte{0x40}}; // fixture rejects gain 2.0
        publishSettings(presetFile,encodePreset(badPreset));d.loadPresetFile(second,plugin.id,presetFile);
        check(!d.message.isEmpty()&&IsWindow(child)&&d.app.capture_insert(second,plugin.id).component_state==savedPreset.component_state,"failed in-place preset restores previous DSP and retains editor");d.message.clear();
        SendMessageW(child,WM_COMMAND,MAKEWPARAM(1,BN_CLICKED),0);d.app.poll();const auto liveBeforeBuffer=d.app.capture_insert(second,plugin.id);
        check(liveBeforeBuffer.component_state!=savedPreset.component_state,"buffer regression starts with unsaved native editor edits");
        d.closeEditors();d.app.connect(std::make_unique<ManualDevice>(),{0,48000,256,{}, {0,1}});
        const auto liveAfterBuffer=d.app.capture_insert(second,plugin.id);
        check(liveAfterBuffer.component_state==liveBeforeBuffer.component_state&&liveAfterBuffer.controller_state==liveBeforeBuffer.controller_state,"buffer reconnect preserves live component/controller state");
        check(d.chain(second).back().component_state==liveBeforeBuffer.component_state,"buffer reconnect updates project plugin snapshot");
        presetFile.deleteFile();d.app.set_plugin_parameter(second,plugin.id,100,.25f);render();
    }
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-juce-j2","",false);folder.createDirectory();
    const auto file=folder.getChildFile("roundtrip.mrsproject");
    const auto wav=folder.getChildFile("stereo.wav");
    {mrs::audio::Recorder recorder(std::filesystem::path(wav.getFullPathName().toWideCharPointer()),48000,0,{0,1});std::array<float,1024> samples{};
        for(std::size_t i=0;i<samples.size();i+=2){samples[i]=.25f;samples[i+1]=-.5f;}recorder.capture(samples.data(),2,512,0);recorder.finish();}
    d.browser->showFiles(true);d.browser->navigate(folder);
    check(!d.arrangement->isInterestedInFileDrag({folder.getFullPathName()})&&d.arrangement->isInterestedInFileDrag({wav.getFullPathName()}),"sample browser rejects folders and accepts WAV");
    auto* fileTree=dynamic_cast<juce::FileTreeComponent*>(d.browser->getChildComponent(d.browser->getNumChildComponents()-1));
    for(int i=0;i<d.browser->getNumChildComponents();++i)if(auto* candidate=dynamic_cast<juce::FileTreeComponent*>(d.browser->getChildComponent(i)))fileTree=candidate;
    check(fileTree!=nullptr,"file browser tree exists");
    for(int i=0;i<500&&d.browser->selectedSamples().isEmpty();++i){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}fileTree->setSelectedFile(wav);juce::Thread::sleep(1);}
    juce::DragAndDropTarget::SourceDetails sampleDrop("mrs-sample-files",fileTree,{400,Arrangement::header+19});
    check(d.arrangement->isInterestedInDragSource(sampleDrop),"internal WAV browser drag accepted");
    const auto tracksBeforeDrop=d.project()->tracks.size();const auto clipsBeforeDrop=d.project()->clips.size();const auto revisionBeforeDrop=d.app.services().projects->state().revision;
    const auto finishWavImport=[&]{const auto until=juce::Time::getMillisecondCounter()+10000;while(d.app.wav_import_status().busy&&juce::Time::getMillisecondCounter()<until){d.app.poll();juce::Thread::sleep(1);}check(!d.app.wav_import_status().busy,"background WAV import finishes");};
    d.arrangement->itemDropped(sampleDrop);finishWavImport();
    check(d.project()->tracks.size()==tracksBeforeDrop&&d.project()->clips.size()==clipsBeforeDrop+1,"sample drop uses existing audio track");
    check(d.project()->clips.back().track==first&&d.project()->clips.back().start==d.arrangement->sampleAt(400),"sample drop follows track and cursor time");
    check(d.app.services().projects->state().revision==revisionBeforeDrop+1,"existing track import is one command");
    d.action(10);check(d.project()->clips.size()==clipsBeforeDrop&&d.project()->tracks.size()==tracksBeforeDrop,"sample import undo restores clips without removing track");
    d.arrangement->filesDropped({wav.getFullPathName()},400,Arrangement::header+static_cast<int>(tracksBeforeDrop)*d.arrangement->trackHeight+4);
    finishWavImport();fileTree->setSelectedFile(wav);
    {const auto until=juce::Time::getMillisecondCounter()+2000;while(!d.browser->samplePreviewReady()&&juce::Time::getMillisecondCounter()<until){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}}
    check(d.browser->samplePreviewReady(),"background WAV metadata and waveform preview completes");
    {auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-files-preview.png").createOutputStream();juce::PNGImageFormat format;if(stream){stream->setPosition(0);stream->truncate();format.writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,1.f,juce::SoftwareImageType{}),*stream);}}
    referencePreview(d,"files-theme");d.browser->showFiles(false);check(d.project()->tracks.size()==4,"WAV import track");
    const auto imported=d.project()->clips.back();
    d.saveFile(file);const auto saved=mrs::persistence::load_project(d.app.path()).project;d.app.rename_track(second,"Changed");d.openFile(juce::File(juce::String(d.app.path().wstring().c_str())));
    check(*d.project()==saved,"project roundtrip");
    check(d.projectTitle.getText().startsWith("roundtrip"),"saved filename displayed in menu bar");
    auto other=mrs::persistence::load_project(d.app.path());other.project.title="Different session";other.project.tracks[0].name="Different track";
    const auto alternate=juce::File(juce::String(d.app.path().wstring().c_str())).getSiblingFile("other.mrsproject");mrs::persistence::save_project(std::filesystem::path(alternate.getFullPathName().toWideCharPointer()),other);
    auto originalPath=d.app.path();d.openFile(alternate);
    check(d.projectTitle.getText()=="other"&&d.arrangement->rows.front()->gain.getTitle().contains("Different track"),"same track IDs in another project refresh title and channel views");
    d.openFile(juce::File(juce::String(originalPath.wstring().c_str())));
    std::string source;for(const auto& c:d.project()->clips)if(c.name==imported.name)source=c.source;
    for(int i=0;i<500&&!d.app.waveform(source);++i){d.app.poll();juce::Thread::sleep(1);}
    for(const auto& c:d.project()->clips)if(c.name=="stereo.wav"){const auto* wave=d.app.waveform(c.source);check(wave&&wave->channels()==2,"stereo waveform channels");check(wave->range(0,512,0).maximum>.2f&&wave->range(0,512,1).minimum<-.4f,"independent L/R waveform");}
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});d.app.seek(4800);render();d.action(30);render();d.action(32);render();
    check(d.app.engine()->state().sample==4800,"stop returns to start");
    d.spaceKey(true);render();check(d.app.engine()->state().playback==mrs::PlaybackState::playing,"space starts");d.spaceKey(true);render();check(d.app.engine()->state().playback==mrs::PlaybackState::playing,"space repeat rejected");
    d.spaceKey(false);d.spaceKey(true);render();check(d.app.engine()->state().playback==mrs::PlaybackState::stopped,"space stops");d.spaceKey(false);
    d.selectedClip=d.project()->clips.front().id;const auto clips=d.project()->clips.size();check(d.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)),"Backspace binding handled");check(d.project()->clips.size()+1==clips,"Backspace deletes selected clip");d.action(10);
    d.setSize(1200,700);check(d.arrangeArea.getWidth()>0&&d.mixArea.getHeight()>0,"minimum layout");d.setSize(1400,850);d.arrangement->fit();
    d.app.play();for(int i=0;i<8;++i)render();d.app.stop();render();
    const auto meter=d.app.engine()->take_meters();d.peaks=meter.tracks;d.masterPeak=meter.master;
    for(const auto& clip:d.project()->clips){for(int i=0;i<1000&&!d.app.waveform(clip.source);++i){d.app.poll();juce::Thread::sleep(1);}check(d.app.waveform(clip.source)!=nullptr,"visible waveform prepared");}
    for(const auto& clip:d.project()->clips)if(clip.source=="mrs:demo-tone")check(d.app.waveform(clip.source)->range(0,48000,0).maximum>.05f,"demo waveform data");
    // Leave the second-track waveform probe inside Arrange with the additional Tempo lane.
    d.setSize(1400,900);d.resizeMixer(260);
    // Fixture is under a unique temporary directory created by this test only.
    check(folder.getParentDirectory()==juce::File::getSpecialLocation(juce::File::tempDirectory)&&folder.getFileName().startsWith("mrs-juce-j2"),"fixture cleanup scope");folder.deleteRecursively();
}
void stateBusySmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Snapshot fixture");const auto clip=d.app.create_midi_clip(track,0,4*mrs::ppq);
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    auto* engine=d.app.engine().get();std::array<float,256> out{};
    d.app.seek(4800);engine->process(nullptr,out.data(),128);d.refresh(true);d.setSize(1200,700);d.setVisible(true);
    PianoRoll roll(d,clip);ControllerPanel controllers(d,clip);roll.setSize(800,600);controllers.setSize(800,280);
    const auto expected=d.displayState();const auto visual=d.visualSample();const auto revision=d.app.services().projects->state().revision;
    {
        mrs::audio::AudioEngineTestAccess::Busy busy(*engine);
        bool oldReadThrows=false;try{(void)engine->state();}catch(const std::runtime_error&){oldReadThrows=true;}
        check(oldReadThrows,"fixture reproduces old throwing state read");
        check(d.displayState().sample==expected.sample&&d.visualSample()==visual,"busy display retains coherent last head");
        juce::Image image(juce::Image::ARGB,1200,700,true);juce::Graphics graphics(image);d.paint(graphics);d.refresh();d.timerCallback();
        check(roll.playheadTick()==mrs::Timeline(d.project()->time,48000).to_ticks(expected.sample),"busy piano playhead holds previous head");
        check(!roll.editable(),"busy state cannot authorize note editing");
        roll.gesture=4;roll.timerCallback();check(!roll.gesture,"busy piano timer cancels gesture safely");
        controllers.selecting=true;controllers.timerCallback();check(!controllers.selecting,"busy controller timer cancels gesture safely");
        d.spaceKey(true);d.spaceKey(false);check(!d.message.isEmpty(),"busy Space is reported without escaping event callback");
        roll.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));d.spaceKey(false);
        check(d.app.services().projects->state().revision==revision,"busy UI does not modify project or Undo");
    }
    d.app.seek(9600);engine->process(nullptr,out.data(),128);check(d.displayState().sample==9600,"UI recovers on next coherent publication");
    d.resetDevice();check(d.lastDisplayState.sample==0,"new session clears display cache");
}
    struct ClipCopyClock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Copy fixture",{}, {"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };

void clipRangeSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.demo();d.app.connect(std::make_unique<ClipCopyClock>(),{0,48000,128,{}, {0,1}});
    const auto keys=d.app.add_instrument_track("Copy MIDI"),midi=d.app.create_midi_clip(keys,mrs::ppq/3,mrs::ppq);
    d.app.set_midi_notes(midi,{{mrs::new_id(),0,mrs::ppq/2,60,90,0}});
    d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);d.setSize(1200,900);d.setVisible(true);d.snap=false;
    auto& a=*d.arrangement;a.pixelsPerSecond=30.;
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&a,&a,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    auto stored=[&](mrs::Id id){const auto p=d.project();return *std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});};
    const auto audio=d.project()->clips.front().id;
    a.pixelsPerSecond=240.;a.horizontal=0;
    for(const auto id:{audio,midi})for(bool grid:{false,true}){
        d.snap=grid;
        d.activateClip(id);
        const auto original=stored(id);
        const auto count=d.project()->clips.size();
        const auto r=a.clipRect(original);
        const auto first=juce::Point<float>{r.getX()+26.f,r.getY()+r.getHeight()*.32f};
        const auto last=first.translated(61.f,0);
        const int left=juce::ModifierKeys::leftButtonModifier,alt=left|juce::ModifierKeys::altModifier;
        const mrs::Timeline time(d.project()->time,d.project()->sample_rate);
        const auto start=mrs::clip_start(original,time);
        const auto lo=a.sampleAt(first.x),hi=a.sampleAt(last.x);
        a.mouseMove(mouse(first,0));
        check(a.getMouseCursor()==juce::MouseCursor::CrosshairCursor,"Upper half range cursor");
        const auto cut=first.translated(29.f,0);
        const auto expected=a.sampleAt(cut.x);
        a.mouseDown(mouse(cut,left));a.mouseUp(mouse(cut,0));
        check(d.project()->clips.size()==count,"single click preserves clip");
        a.mouseDoubleClick(mouse(cut,left));
        check(d.project()->clips.size()==count+1&&std::abs(mrs::clip_end(stored(id),time)-expected)<=time.to_samples(1),"upper double click splits at snapped position");
        check(d.app.undo()&&stored(id)==original&&d.project()->clips.size()==count,"single undo restores split");
        d.refresh(true);
        a.mouseDown(mouse(last,left));a.mouseDrag(mouse(first,left));a.mouseUp(mouse(first,0));
        const auto range=a.transcriptionRange(id);
        check(range.range_offset==lo-start&&range.range_length==hi-lo&&hi>lo,"Reverse range selection respects snap");
        const auto grab=first.translated(30.f,0),drop=grab.translated(330.f,0);
        a.mouseDown(mouse(grab,alt));a.mouseDrag(mouse(drop,alt));
        check(stored(id)==original&&d.project()->clips.size()==count,"Range drag is preview only");
        a.mouseUp(mouse(drop,0));
        check(d.selectedClip&&*d.selectedClip!=id&&stored(id)==original&&d.project()->clips.size()==count+1,"Copy range preserves source");
        const auto copy=stored(*d.selectedClip);
        if(original.midi){
            check(copy.midi&&copy.midi->source_offset==time.to_ticks(lo)-original.midi->start&&
                  copy.midi->length==time.to_ticks(hi)-time.to_ticks(lo),"MIDI copied source window");
        }else check(copy.source_offset==original.source_offset+lo-start&&copy.length==hi-lo,"Audio copied source window");
        check(mrs::clip_start(copy,time)>hi,"Range moved to drop position");
        d.action(10);
        check(stored(id)==original&&d.project()->clips.size()==count,"Range copy one Undo");
        d.action(11);
        check(stored(copy.id)==copy&&stored(id)==original,"Range copy Redo");
        d.action(10);
    }
}
void clipCopySmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.demo();d.app.connect(std::make_unique<ClipCopyClock>(),{0,48000,128,{}, {0,1}});
    const auto keys=d.app.add_instrument_track("Copy MIDI"),midi=d.app.create_midi_clip(keys,mrs::ppq/3,mrs::ppq);
    d.app.set_midi_notes(midi,{{mrs::new_id(),0,mrs::ppq/2,60,90,0}});
    d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);d.setSize(1200,900);d.setVisible(true);d.snap=false;
    auto& a=*d.arrangement;a.pixelsPerSecond=30.;
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&a,&a,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    auto stored=[&](mrs::Id id){const auto p=d.project();return *std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});};
    check(d.duplicate.isVisible()&&d.duplicate.getComponentID()=="duplicate-clip","Duplicate toolbar available");
    const auto audio=d.project()->clips.front().id;
    {
        const auto initialRevision=d.app.services().projects->state().revision;const auto audioRect=a.clipRect(stored(audio)),midiRect=a.clipRect(stored(midi));
        a.mouseDown(mouse(audioRect.getCentre(),juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(audioRect.getCentre(),0));
        a.mouseDown(mouse(midiRect.getCentre(),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));a.mouseUp(mouse(midiRect.getCentre(),0));check(d.selectedClips.contains(audio.value)&&d.selectedClips.contains(midi.value),"#211 Shift adds mixed clip to selection");
        a.mouseDown(mouse(midiRect.getCentre(),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));a.mouseUp(mouse(midiRect.getCentre(),0));check(d.selectedClips.size()==1&&d.selectedClips.contains(audio.value)&&d.app.services().projects->state().revision==initialRevision,"#211 Shift repeat removes without history");
        const auto original=stored(audio);const juce::Point<float> handle{audioRect.getX()+6,audioRect.getY()+26},target{audioRect.getX()+audioRect.getWidth()*.2f,audioRect.getY()+26};
        a.mouseDown(mouse(handle,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(target,juce::ModifierKeys::leftButtonModifier));check(stored(audio)==original,"#211 fade preview is not project state");
        const bool hadAssets=d.assetSkin()!=nullptr;d.setAssetDesign(true);
        for(const auto scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"clip211-fade-100.png":"clip211-fade-150.png").createOutputStream();check(stream!=nullptr,"#211 preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"#211 preview PNG");}d.setAssetDesign(hadAssets);
        a.mouseUp(mouse(target,0));check(d.message.isEmpty()&&stored(audio).fade_in>0,"#211 fade handle commits once");d.action(10);check(stored(audio)==original,"#211 fade Undo");d.action(11);const auto faded=stored(audio);
        const auto beforeCancel=d.app.services().projects->state().revision;const auto fadeHandle=juce::Point<float>{audioRect.getX()+static_cast<float>(static_cast<double>(faded.fade_in)/faded.length*audioRect.getWidth()),audioRect.getY()+26};a.mouseDown(mouse(fadeHandle,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(fadeHandle.translated(15,0),juce::ModifierKeys::leftButtonModifier));a.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));a.mouseUp(mouse(fadeHandle,0));check(stored(audio)==faded&&d.app.services().projects->state().revision==beforeCancel,"#211 Escape cancels fade");d.action(10);check(stored(audio)==original,"#211 original restored");
        if(!d.mixer.empty()){const auto* power=d.mixer.front()->findChildWithID("mixer-inserts-power");check(power&&power->getWidth()==13&&power->getRight()<=d.mixer.front()->nameBounds().getX(),"#210 follow-up power is slot-sized and left of channel name");}
    }
    for(const auto id:{audio,midi}){
        d.activateClip(id);const auto original=stored(id);const auto count=d.project()->clips.size();
        d.duplicate.onClick();check(d.message.isEmpty()&&d.project()->clips.size()==count+1&&d.selectedClip!=id,"Duplicate button copies audio/MIDI and selects copy");
        d.action(10);check(d.project()->clips.size()==count&&stored(id)==original,"Duplicate one Undo");
        d.selectedClip=id;d.selectedClips={id.value};const auto r=a.clipRect(original);const auto point=r.getCentre();const auto moved=point.translated(180,0);
        const auto revision=d.app.services().projects->state().revision;
        a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));a.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));
        check(stored(id)==original&&d.app.services().projects->state().revision==revision,"Alt drag keeps source/model unchanged");
        const auto preview=a.createComponentSnapshot(a.getLocalBounds(),true,1.,juce::SoftwareImageType{});
        check(preview.getPixelAt(static_cast<int>(r.getX()+181),static_cast<int>(r.getCentreY())).getBrightness()>.7f,"Alt copy ghost white outline is visible");
        for(float scale:{1.f,1.5f}){const auto image=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-clip-copy-"+juce::String(id==midi?"midi":"audio")+"-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"copy preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(image,*stream),"copy preview image");}
        a.mouseUp(mouse(moved,0));check(d.message.isEmpty()&&d.project()->clips.size()==count+1&&stored(id)==original,"Alt release commits copy only");
        const auto copy=stored(*d.selectedClip);check(copy.id!=id&&copy.track==original.track,"Alt copied selection and track");
        d.action(10);check(d.project()->clips.size()==count,"Alt one Undo");d.action(11);check(stored(copy.id)==copy,"Alt Redo stable IDs");d.action(10);
        d.selectedClip=id;d.selectedClips={id.value};a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));a.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));a.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));a.mouseUp(mouse(moved,0));check(d.project()->clips.size()==count,"Escape cancels copy");
        a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));a.mouseUp(mouse(point,0));check(d.project()->clips.size()==count,"Alt click without movement makes no copy");
    }
    d.snap=true;a.pixelsPerSecond=60.;a.horizontal=0;
    for(const auto id:{audio,midi}){d.activateClip(id);const auto original=stored(id);const mrs::Timeline time(d.project()->time,d.project()->sample_rate);const auto start=mrs::clip_start(original,time);const auto point=a.clipRect(original).getCentre().roundToInt().toFloat();const auto freePoint=point.translated(7,0);
        a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(freePoint,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));check(stored(id)==original,"Shift clip drag remains preview only");a.mouseUp(mouse(freePoint,0));
        const auto expected=original.midi?time.to_samples(time.to_ticks(start+5600)):start+5600;check(mrs::clip_start(stored(id),time)==expected&&d.snap,"Shift after mouse-down bypasses clip grid without changing Snap setting");d.action(10);check(stored(id)==original,"Shift clip drag one Undo");d.action(11);check(mrs::clip_start(stored(id),time)==expected,"Shift clip drag Redo");d.action(10);
        const auto resumed=point.translated(21,0);a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(freePoint,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier));a.mouseDrag(mouse(resumed,juce::ModifierKeys::leftButtonModifier));a.mouseUp(mouse(resumed,0));check(mrs::clip_start(stored(id),time)==a.snapSample(start+16800)&&d.snap,"releasing Shift during clip drag resumes Smart Snap");d.action(10);
    }
    // Scissors use the same grid as clip editing, except while Shift is held.
    a.pixelsPerSecond=120.;d.setKnifeMode(true);
    for(const auto id:{audio,midi}){
        const auto original=stored(id);const mrs::Timeline time(d.project()->time,d.project()->sample_rate);
        const auto r=a.clipRect(original);const auto point=r.getCentre().roundToInt().toFloat().translated(3,0);
        d.snap=false;const auto raw=a.sampleAt(point.x);d.snap=true;const auto snapped=a.sampleAt(point.x);
        check(raw!=snapped&&raw>mrs::clip_start(original,time)&&raw<mrs::clip_end(original,time)&&snapped>mrs::clip_start(original,time)&&snapped<mrs::clip_end(original,time),"off-grid scissors fixture");
        for(const bool shift:{true,false}){
            d.activateClip(id);d.selectedClips={id.value};const auto beforeSplit=*d.project();
            a.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier|(shift?juce::ModifierKeys::shiftModifier:0)));
            a.mouseUp(mouse(point,0));
            const auto cut=shift?raw:snapped;const auto expected=original.midi?time.to_samples(time.to_ticks(cut)):cut;
            check(d.message.isEmpty()&&d.selectedClip&&d.project()->clips.size()==beforeSplit.clips.size()+1&&mrs::clip_start(stored(*d.selectedClip),time)==expected&&d.snap,"scissors Shift bypass and normal Snap preserve global setting");
            d.action(10);check(*d.project()==beforeSplit,"scissors split one Undo");
        }
    }
    d.setKnifeMode(false);
    d.activateClip(midi);const auto before=*d.project();check(d.keyPressed(juce::KeyPress('D')),"D Duplicate shortcut");const auto copy=*d.selectedClip;check(d.project()->clips.size()==before.clips.size()+1,"D duplicates clip");
    d.selectedClips={midi.value,copy.value};check(d.keyPressed(juce::KeyPress('G')),"G Merge shortcut");const auto joined=*d.project();check(joined.clips.size()==before.clips.size()&&stored(*d.selectedClip).midi.has_value(),"G merges selected MIDI clips");
    d.action(10);check(d.project()->clips.size()==before.clips.size()+1,"Merge one Undo");d.action(11);check(*d.project()==joined,"Merge Redo stable IDs");d.action(10);d.action(10);check(*d.project()==before,"Duplicate/merge history restores original");
    d.addToDesktop(0);d.toFront(true);juce::TextEditor text;d.addAndMakeVisible(text);text.setBounds(20,20,180,30);text.grabKeyboardFocus();check(text.hasKeyboardFocus(true),"keyboard guard fixture owns real focus");const auto revision=d.app.services().projects->state().revision;check(!d.keyPressed(juce::KeyPress('D'))&&!d.keyPressed(juce::KeyPress('G'))&&d.app.services().projects->state().revision==revision,"D/G guarded while typing");d.removeChildComponent(&text);a.grabKeyboardFocus();d.removeFromDesktop();
    for(bool snapping:{false,true})for(double zoom:{5.,12.,24.,30.,37.5,90.,2400.}){d.snap=snapping;a.pixelsPerSecond=zoom;a.horizontal=37.25;juce::Image grid(juce::Image::RGB,1200,100,true,juce::SoftwareImageType{});{juce::Graphics graphics(grid);a.paintGrid(graphics,20,100,false);}std::set<int> bars;const auto gridProject=d.project();const mrs::Timeline gridTime(gridProject->time,gridProject->sample_rate);visitDisplayGrid(gridProject->time,gridTime.to_ticks(a.sampleAt(static_cast<float>(Arrangement::left))),gridTime.to_ticks(a.sampleAt(static_cast<float>(a.getWidth()))),a.displaySpacing(),[&](auto tick,auto pos){if(pos.beat==1&&pos.tick==0)bars.insert(Arrangement::left+juce::roundToInt(static_cast<double>(gridTime.to_samples(tick))/gridProject->sample_rate*zoom-a.horizontal));});
        int previous=-100,count=0;for(int x=Arrangement::left;x<1200;++x)if(grid.getPixelAt(x,80)!=juce::Colours::black){check(x-previous>=10||bars.contains(x)||bars.contains(previous),"only mandatory bar boundaries may shorten nominal grid spacing");previous=x;++count;}if(!count)throw std::runtime_error("zoom grid visible: zoom="+std::to_string(zoom)+" width="+std::to_string(a.getWidth())+" height="+std::to_string(a.getHeight()));
        if(!snapping&&(zoom==24.||zoom==30.))for(float scale:{1.f,1.5f}){auto image=a.createComponentSnapshot(a.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-midi-grid-"+juce::String(static_cast<int>(zoom))+"-"+juce::String(static_cast<int>(scale*100))+".png").createOutputStream();juce::PNGImageFormat().writeImageToStream(image,*stream);}}
    for(mrs::Tick spacing:{1,30,240,241,480,481,960,961,1920,1921,3840,3841}){const auto step=displayGridStep(mrs::ppq,4*mrs::ppq,spacing);check(step>=mrs::ppq/4&&step>=spacing,"grid never finer than sixteenth and satisfies pixel threshold");}
    check(displayGridStep(mrs::ppq,3*mrs::ppq,1000)==2*mrs::ppq&&displayGridStep(mrs::ppq,3*mrs::ppq,2000)==3*mrs::ppq,"odd meter half then measure");
    mrs::TimeMap odd;odd.meters={{1,3,4}};std::vector<mrs::Tick> oddLines;visitDisplayGrid(odd,0,6*mrs::ppq,1000,[&](auto tick,auto){oddLines.push_back(tick);});check(oddLines==std::vector<mrs::Tick>{0,2*mrs::ppq,3*mrs::ppq,5*mrs::ppq,6*mrs::ppq},"half-note grid retains odd-meter bar boundaries");
    const auto oddNeighbours=displayGridNeighbours(odd,3*mrs::ppq-1,1000);check(oddNeighbours.first==2*mrs::ppq&&oddNeighbours.second==3*mrs::ppq,"odd-meter snap shares half-note/bar lines");
    check(displayGridStep(60,180,1)==360,"short meters use whole bars without going below sixteenth minimum");
    auto map=d.project()->time;map.tempos={{0,80}};map.meters={{1,4,4}};d.app.set_time_map(map);d.snap=true;a.horizontal=0;
    for(const auto [zoom,step]:{std::pair{2400.,mrs::ppq/4},std::pair{60.,mrs::ppq/4},std::pair{32.,mrs::ppq/2},std::pair{30.,mrs::ppq/2},std::pair{24.,mrs::ppq},std::pair{12.,2*mrs::ppq},std::pair{7.,2*mrs::ppq},std::pair{6.,4*mrs::ppq},std::pair{2.,8*mrs::ppq}}){a.pixelsPerSecond=zoom;check(displayGridStep(mrs::ppq,4*mrs::ppq,a.displaySpacing())==step,"Smart grid sixteenth/eighth/quarter/half/bar progression");
        const mrs::Timeline time(d.project()->time,d.project()->sample_rate);for(mrs::Tick tick=0;tick<12*mrs::ppq;tick+=137){const auto target=a.snapTick(tick);check(target%step==0,"Smart Snap only visible grid ticks");const auto sample=time.to_samples(tick);const auto x=static_cast<float>(Arrangement::left+static_cast<double>(sample)/d.project()->sample_rate*zoom);check(time.to_ticks(a.sampleAt(x))%step==0&&time.to_ticks(a.seekSampleAt(x))%step==0,"clips/drops/ruler share visible grid");}
        if(zoom==60.||zoom==30.||zoom==24.||zoom==12.||zoom==7.||zoom==6.){d.refresh();referencePreview(a,"smart-grid-"+juce::String(static_cast<int>(zoom)));}}
    a.pixelsPerSecond=12.;a.horizontal=37.25;const float zoomCursor=497.f;const auto anchorSeconds=(zoomCursor-Arrangement::left+a.horizontal)/a.pixelsPerSecond;
    a.wheel(1.f,juce::ModifierKeys(juce::ModifierKeys::ctrlModifier|juce::ModifierKeys::shiftModifier),zoomCursor,300);check(std::abs((zoomCursor-Arrangement::left+a.horizontal)/a.pixelsPerSecond-anchorSeconds)<1./d.project()->sample_rate,"Smart zoom preserves raw cursor anchor when resolution changes");
    check(a.snapTick(-1)==0&&a.snapTick(mrs::max_tick+1)<=mrs::max_tick,"Smart Snap clamps outside project tick limits");
    map.tempos={{0,80},{3*mrs::ppq,140}};map.meters={{1,7,8},{4,3,4},{8,5,16}};d.app.set_time_map(map);a.pixelsPerSecond=15.;
    std::vector<mrs::Tick> painted;visitDisplayGrid(map,0,50*mrs::ppq,a.displaySpacing(),[&](auto tick,auto){painted.push_back(tick);});
    for(mrs::Tick tick=0;tick<40*mrs::ppq;tick+=137){const auto target=a.snapTick(tick);check(std::find(painted.begin(),painted.end(),target)!=painted.end(),"tempo/meter Smart Snap belongs to painted grid");check(a.snapTick(target)==target,"Smart grid snap idempotent");}
    mrs::TimeMap meters;meters.meters={{1,7,8},{4,3,4},{8,5,16}};std::vector<mrs::Tick> ticks;visitDisplayGrid(meters,0,40*mrs::ppq,1000,[&](auto tick,auto){ticks.push_back(tick);});check(std::is_sorted(ticks.begin(),ticks.end())&&std::adjacent_find(ticks.begin(),ticks.end())==ticks.end(),"meter display grid monotonic unique");
    d.app.disconnect();
}
void externalMidiSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Внешний синтезатор");
    d.app.set_midi_output(track,"fixture-missing-external-output",4);d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);d.setSize(1200,700);d.setVisible(true);
    for(int n=0;n<200&&d.app.midi_output_status(track).find("missing")==std::string::npos;++n){d.app.poll();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
    check(d.app.midi_output_status(track).find("missing")!=std::string::npos,"missing external output status instead of choose VST3");
    d.refresh();bool visibleStatus=false;for(auto& row:d.arrangement->rows){row->refreshMidiStatus();for(auto* child:row->getChildren())if(child->getComponentID()=="midi-input-status"){auto* button=dynamic_cast<juce::TextButton*>(child);visibleStatus=button&&button->isVisible()&&button->getButtonText().contains("MIDI out: missing");}}
    check(visibleStatus,"external MIDI status is visible in Arrange");
    const auto before=*d.project();d.app.set_midi_output(track,{},-1);d.refresh();check(d.app.undo()&&*d.project()==before,"external MIDI setting Undo");
    for(int n=0;n<200&&d.app.midi_output_status(track).find("missing")==std::string::npos;++n){d.app.poll();std::this_thread::sleep_for(std::chrono::milliseconds(2));}d.refresh();for(auto& row:d.arrangement->rows)row->refreshMidiStatus();
    for(float scale:{1.f,1.5f}){auto image=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-external-midi-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"external MIDI preview stream");stream->setPosition(0);stream->truncate();check(juce::PNGImageFormat().writeImageToStream(image,*stream),"external MIDI preview");}
    d.app.midi_panic();d.app.disconnect();
}
void mixerPanSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.disconnect();d.app.new_project();
    const auto track=d.app.add_audio_track("Pan"),bus=d.app.add_bus("Return");
    mrs::NativeInsert effect;effect.id=mrs::new_id();effect.kind=mrs::InsertKind::gain;d.app.set_inserts(track,{effect});
    d.app.set_track_sends(track,{{bus,.5f,false}});
    d.setSize(1200,900);d.setWorkspace(mrs::desktop::Workspace::mix);d.refresh(true);
    auto& strip=*d.mixer[0];
    check(strip.pan.rotary,"Mixer pan is drawn as a rotary knob");
    const auto knob=strip.pan.knob();
    check(std::abs(knob.getWidth()-knob.getHeight())<.01f,"Pan knob is circular");
    check(std::abs(knob.getWidth()-static_cast<float>(strip.getWidth()/3))<=1.01f,"Pan knob spans a third of the channel width");
    check(strip.getLocalBounds().contains(strip.pan.getBounds()),"Pan knob stays inside the channel strip");
    auto* sends=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-sends"));
    auto* inserts=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-inserts"));
    check(sends&&inserts&&inserts->getHeight()>0&&sends->getHeight()>0&&sends->getBottom()<=strip.pan.getY()&&!strip.pan.getBounds().intersects(strip.gain.getBounds())&&strip.gain.getY()>strip.pan.getY(),"Pan knob sits between sends and the fixed fader");
    auto makeEvent=[&](juce::Component& target,juce::Point<float> point,int clicks){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&target,&target,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),clicks,true);};
    auto event=[&](juce::Point<float> point,int clicks){return makeEvent(strip.pan,point,clicks);};
    const auto baseline=d.project()->tracks.front().mix.pan;const auto revision=d.app.services().projects->state().revision;
    const auto centre=strip.pan.knob().getCentre();
    strip.pan.mouseDown(event(centre,1));strip.pan.mouseDrag(event(centre.translated(48,0),1));
    check(d.project()->tracks.front().mix.pan==baseline&&d.app.services().projects->state().revision==revision&&strip.pan.dragging(),"Pan drag previews without touching the model");
    strip.pan.mouseUp(event(centre.translated(48,0),1));
    const auto moved=d.project()->tracks.front().mix.pan;
    check(moved>baseline+.05f&&d.app.services().projects->state().revision==revision+1,"Pan drag commits one history entry to the right");
    d.action(10);check(std::abs(d.project()->tracks.front().mix.pan-baseline)<1.e-6f,"Pan gesture Undo restores the model");
    {
        const auto grab=[&](juce::Point<float> p){strip.pan.mouseDown(event(p,1));};
        const auto dragTo=[&](juce::Point<float> p){strip.pan.mouseDrag(event(p,1));};
        const auto release=[&](juce::Point<float> p){strip.pan.mouseUp(event(p,1));};
        const auto sensitivity=[&](juce::Point<float> from,juce::Point<float> to){
            const auto start=strip.pan.value;grab(from);dragTo(to);const auto movedValue=strip.pan.value;release(to);d.action(10);strip.pan.value=start;return movedValue-start;};
        const auto horizontal=sensitivity(centre,centre.translated(60,0));
        const auto upward=sensitivity(centre,centre.translated(0,-60));
        const auto downward=sensitivity(centre,centre.translated(0,60));
        const auto diagonal=sensitivity(centre,centre.translated(30,-30));
        check(horizontal>.2f&&std::abs(upward-horizontal)<1.e-4f&&std::abs(downward+horizontal)<1.e-4f,"Vertical drag turns the knob exactly like horizontal");
        check(std::abs(diagonal-horizontal)<1.e-4f,"Diagonal drag is not accelerated");
    }
    {
        // The same gesture change must leave the vertical gain fader untouched.
        auto& gain=strip.gain;const auto gainBefore=d.project()->tracks.front().mix.gain;const auto centreGain=gain.knob().getCentre();
        gain.mouseDown(makeEvent(gain,centreGain,1));gain.mouseDrag(makeEvent(gain,centreGain.translated(0,-40),1));gain.mouseUp(makeEvent(gain,centreGain.translated(0,-40),1));
        check(d.project()->tracks.front().mix.gain>gainBefore,"Vertical gain fader still follows upward pointer movement");
        d.action(10);check(std::abs(d.project()->tracks.front().mix.gain-gainBefore)<1.e-6f,"Gain fader Undo after vertical drag");
        gain.mouseDown(makeEvent(gain,centreGain,1));gain.mouseDrag(makeEvent(gain,centreGain.translated(40,0),1));gain.mouseUp(makeEvent(gain,centreGain.translated(40,0),1));
        check(std::abs(d.project()->tracks.front().mix.gain-gainBefore)<1.e-6f,"Horizontal movement does not move the vertical gain fader");
    }
    strip.pan.mouseDown(event(knob.getTopLeft(),1));check(!strip.pan.dragging(),"Click outside the round knob does not start a pan gesture");
    for(const bool skin:{false,true}){
        d.setAssetDesign(skin);d.refresh(true);
        auto& control=d.mixer[0]->pan;const auto area=control.knob().getSmallestIntegerContainer();
        control.value=0.;const auto left=control.createComponentSnapshot(control.getLocalBounds());
        control.value=1.;const auto right=control.createComponentSnapshot(control.getLocalBounds());
        control.value=.5;
        int changed=0;for(int y=area.getY();y<area.getBottom();++y)for(int x=area.getX();x<area.getRight();++x)if(left.getPixelAt(x,y)!=right.getPixelAt(x,y))++changed;
        check(area.getWidth()>=12&&changed>=6,"Pan knob indicator and arc follow the value");
    }
    d.setAssetDesign(false);d.refresh(true);
    for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-mixer-pan-350-"+juce::String(static_cast<int>(scale*100))+".png").createOutputStream();check(stream!=nullptr,"Pan preview stream");check(juce::PNGImageFormat().writeImageToStream(strip.createComponentSnapshot(strip.getLocalBounds(),true,scale),*stream),"Pan preview image");}
    d.app.set_midi_control(track,{"winmm:1:2:MIDI Captain:0",-1,{},{}});
    d.refresh(true);
    auto* inputButton=dynamic_cast<juce::TextButton*>(d.arrangement->rows.front()->findChildWithID("audio-midi-input"));
    check(inputButton&&inputButton->getButtonText().contains("MIDI Captain")&&
          inputButton->getButtonText().contains("Default"),"MIDI and audio inputs share the visible label");
    d.app.learn_track_automation(track,mrs::TrackAutomationTarget::pan);
    d.app.receive_control({"winmm:1:2:MIDI Captain:0",3,10,127});
    d.mixer[0]->refreshMixAutomation(*d.project(),nullptr,0);
    check(d.mixer[0]->pan.value==1.,"MIDI Control moves mixer pan on Stop");
    d.app.receive_control({"winmm:1:2:MIDI Captain:0",4,10,0});
    d.mixer[0]->refreshMixAutomation(*d.project(),nullptr,0);
    check(d.mixer[0]->pan.value==1.,"Learned channel is isolated");
    d.app.receive_control({"winmm:1:2:MIDI Captain:0",3,10,0});
    d.mixer[0]->refreshMixAutomation(*d.project(),nullptr,0);
    check(d.mixer[0]->pan.value==0.,"MIDI Control reaches the left endpoint");
    d.removeFromDesktop();
}
void trackRenameSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    auto pump=[](){for(int pass=0;pass<12;++pass){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    Desktop d(true);d.app.new_project();const auto audio=d.app.add_audio_track("Original"),keys=d.app.add_instrument_track("Keys"),bus=d.app.add_bus("Bus");
    mrs::NativeInsert effect;effect.id=mrs::new_id();effect.kind=mrs::InsertKind::channel_eq;d.app.set_inserts(audio,{effect});
    d.setSize(1200,800);d.setWorkspace(mrs::desktop::Workspace::mix);d.refresh(true);d.addToDesktop(0);d.setVisible(true);
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-rename-ui","",false);check(folder.createDirectory(),"rename fixture directory");
    const auto file=std::filesystem::path(folder.getChildFile("Rename.mrsproject").getFullPathName().toWideCharPointer());
    auto name=[&](mrs::Id id){const auto p=d.project();return std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;})->name;};
    auto event=[](juce::Component& component,juce::Point<float> point,int mods,int clicks){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&component,&component,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),clicks,false);};
    const auto waitForClicks=[&]{const auto until=juce::Time::getMillisecondCounter()+static_cast<unsigned>(juce::MouseEvent::getDoubleClickTimeout()+60);while(juce::Time::getMillisecondCounter()<until)pump();};
    const auto clickColor=[&](Strip& strip,int clicks){
        auto* field=strip.findChildWithID("channel-color");
        check(field&&field->isVisible()&&field->getBounds().contains(strip.nameBounds())&&field->getBottom()==strip.getHeight(),"name sits inside the lower color field");
        const auto e=event(*field,field->getLocalBounds().getCentre().toFloat(),juce::ModifierKeys::leftButtonModifier,clicks);
        field->mouseDown(e);field->mouseUp(e);if(clicks>1)field->mouseDoubleClick(e);
    };
    const auto modal=[] {return juce::ModalComponentManager::getInstance()->getNumModalComponents();};
    auto& firstMixer=*d.mixer[0];
    d.toFront(true);d.grabKeyboardFocus();pump();
    auto* colorButton=dynamic_cast<juce::Button*>(firstMixer.findChildWithID("channel-color"));
    check(colorButton&&colorButton->isShowing()&&colorButton->isEnabled(),"color field shown and enabled");
    const auto showPalette=colorButton->onClick;
    int colorClicks=0;bool paletteOpened=false;
    colorButton->onClick=[&]{++colorClicks;showPalette();paletteOpened=modal()>0;};
    clickColor(firstMixer,1);check(!modal()&&colorClicks==0,"first release waits for a possible double click");
    const auto deadline=juce::Time::getMillisecondCounter()+static_cast<unsigned>(juce::MouseEvent::getDoubleClickTimeout()+500);
    while(colorClicks==0&&juce::Time::getMillisecondCounter()<deadline){pump();juce::Timer::callPendingTimersSynchronously();}
    check(colorClicks==1,"single click dispatches the color action exactly once");
    check(paletteOpened,"color action opens the palette");juce::PopupMenu::dismissAllActiveMenus();pump();
    colorButton->onClick=showPalette;
    const auto preview=juce::File::getCurrentWorkingDirectory().getChildFile("juce-mixer-names-350.png");
    {auto stream=preview.createOutputStream();check(stream&&stream->setPosition(0)&&stream->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(firstMixer.getParentComponent()->createComponentSnapshot({0,0,264,firstMixer.getHeight()}),*stream),"mixer name preview");}
    juce::Component::SafePointer<juce::TextEditor> editor;
    auto finish=[&](juce::String text,bool accept){check(editor&&editor->isVisible(),"inline editor active");const auto revision=d.app.services().projects->state().revision;editor->setText(text);check(d.app.services().projects->state().revision==revision,"typing does not edit model");check(static_cast<juce::Component*>(editor.getComponent())->keyPressed(juce::KeyPress(accept?juce::KeyPress::returnKey:juce::KeyPress::escapeKey)),"rename Enter/Escape handled");pump();check(!editor||!editor->isVisible(),"inline editor closes");};
    auto open=[&](Strip& strip){if(strip.getParentComponent()==d.mixer.front()->getParentComponent()){clickColor(strip,1);clickColor(strip,2);}else{const auto e=event(strip,strip.nameBounds().getCentre().toFloat(),juce::ModifierKeys::leftButtonModifier,2);strip.mouseDown(e);strip.mouseDoubleClick(e);}check(!d.isDragAndDropActive(),"double click does not reorder track");editor=dynamic_cast<juce::TextEditor*>(strip.findChildWithID("track-name-editor"));check(editor&&editor->isVisible()&&editor->getBounds()==strip.nameBounds(),"inline editor stays in name field");check(!d.shortcutAllowedFor(editor.getComponent()),"typing blocks transport/delete shortcuts");check(!juce::ModalComponentManager::getInstance()->getNumModalComponents(),"rename opens no dialog");};
    const auto initial=d.app.services().projects->state().revision;auto& first=*d.arrangement->rows[0];first.mouseDown(event(first,first.nameBounds().getCentre().toFloat(),juce::ModifierKeys::leftButtonModifier,1));check(d.selectedTrack==audio&&!juce::ModalComponentManager::getInstance()->getNumModalComponents(),"single click only selects track");first.mouseDoubleClick(event(first,first.nameBounds().getCentre().toFloat(),juce::ModifierKeys::rightButtonModifier,2));check(!juce::ModalComponentManager::getInstance()->getNumModalComponents(),"right double click ignored");open(first);check(editor->getText()=="Original","current name initialized");finish("Ignored",false);check(name(audio)=="Original"&&d.app.services().projects->state().revision==initial,"Escape leaves model/history intact");
    open(*d.arrangement->rows[0]);finish(juce::String::fromUTF8("Дорожка — длинное имя 123456789"),true);check(name(audio)!= "Original"&&d.app.services().projects->state().revision==initial+1,"Enter commits one shared rename command");check(d.mixer[0]->gain.getTitle().contains(juce::String::fromUTF8("Дорожка")),"Mix follows Arrange rename");
    d.action(10);check(name(audio)=="Original","rename Undo");d.action(11);const auto renamed=name(audio);check(renamed!="Original","rename Redo");
    open(*d.mixer[1]);waitForClicks();check(!modal()&&editor&&editor->isVisible(),"double click cancels the pending palette and keeps the editor open");finish("New Keys",true);check(name(keys)=="New Keys"&&d.arrangement->rows[1]->gain.getTitle().contains("New Keys"),"Arrange follows Mix instrument rename");open(*d.mixer[2]);finish("New Bus",true);check(name(bus)=="New Bus","bus name editable");
    const auto unchanged=d.app.services().projects->state().revision;open(*d.mixer[2]);finish("New Bus",true);check(d.app.services().projects->state().revision==unchanged,"unchanged rename is no-op");
    open(*d.mixer[2]);finish("  ",true);check(name(bus)=="New Bus"&&d.app.services().projects->state().revision==unchanged,"empty name cancels");
    d.renameTrack(bus);editor=dynamic_cast<juce::TextEditor*>(d.mixer[2]->findChildWithID("track-name-editor"));check(editor&&editor->isVisible(),"menu also edits inline");editor->setText("Focus Bus");editor->onFocusLost();pump();check(name(bus)=="Focus Bus","click outside commits");d.action(10);
    for(auto* strip:{d.master.get(),d.mixer[0].get()}){const auto p=strip==d.master.get()?strip->nameBounds().getCentre().toFloat():juce::Point<float>{8,60};strip->mouseDoubleClick(event(*strip,p,juce::ModifierKeys::leftButtonModifier,2));check(!juce::ModalComponentManager::getInstance()->getNumModalComponents(),"Master/body double click does not rename");}
    auto fonts=[&](Strip& strip){for(auto* child:strip.getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child)){const auto f=d.theme.getTextButtonFont(*button,button->getHeight());check(f.getHeight()==Theme::stripFont().getHeight()&&f.getTypefaceName()==Theme::stripFont().getTypefaceName(),"all channel buttons match insert font");}};
    for(auto& strip:d.mixer)fonts(*strip);for(auto& strip:d.arrangement->rows)fonts(*strip);fonts(*d.master);check(Theme::stripFont().getHeight()==12.f,"reference body logical font size");
    d.app.save_project(file);d.app.open_project(file);d.refresh(true);check(name(audio)==renamed&&name(keys)=="New Keys"&&name(bus)=="New Bus","renames survive actual Save/Open");
    open(*d.mixer[0]);for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-track-inline-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"channel font preview stream");check(juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"channel font preview");}finish("Ignored",false);
    open(*d.mixer[0]);editor->setText("Stale editor");editor->onReturnKey();d.app.new_project();d.refresh(true);const auto fresh=*d.project();pump();check(*d.project()==fresh,"old inline edit cannot rename replacement project");d.removeFromDesktop();check(folder.getParentDirectory()==juce::File::getSpecialLocation(juce::File::tempDirectory)&&folder.getFileName().startsWith("mrs-rename-ui"),"rename cleanup scope");folder.deleteRecursively();
}
void mixerSendsSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.demo();const auto source=d.project()->tracks.front().id;
    const auto first=d.app.add_bus("Room"),second=d.app.add_bus("Delay"),third=d.app.add_bus("Alternate");
    d.app.set_track_sends(source,{{first,.5f,true},{second,.25f,false}});
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    d.setWorkspace(mrs::desktop::Workspace::mix);d.refresh(true);d.setSize(1400,850);d.addToDesktop(0);d.setVisible(true);
    auto row=[&](mrs::Id bus)->SendLevel&{
        auto* viewport=dynamic_cast<juce::Viewport*>(d.mixer.front()->findChildWithID("mixer-sends"));check(viewport!=nullptr,"send viewport exists");
        auto* control=dynamic_cast<SendLevel*>(viewport->getViewedComponent()->findChildWithID("mixer-send:"+juce::String(bus.value)));check(control!=nullptr,"named send row exists");return *control;
    };
    auto sends=[&]{return d.project()->tracks.front().sends;};
    auto event=[](SendLevel& c,float x,float y,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),{x,y},juce::ModifierKeys(mods),1,0,0,0,0,&c,&c,juce::Time::getCurrentTime(),{x,y},juce::Time::getCurrentTime(),1,true);};
    std::array<float,256> out{};auto render=[&]{d.app.engine()->process(nullptr,out.data(),128);};
    check(d.mixer.front()->findChildWithID("mixer-sends")->getHeight()>0,"default mixer reserves space for sends even without inserts");
    auto& control=row(second);check(control.destination=="Delay"&&control.gain==.25f&&SendLevel::level(0)==0&&SendLevel::level(1)==16,"destination names and full send range");
    check(control.rail().getHeight()==5,"send rail visibly thicker");control.mouseDown(event(control,40,10,juce::ModifierKeys::leftButtonModifier));check(control.dragging(),"expanded send hit region");control.focusLost(juce::Component::focusChangedDirectly);
    d.app.play();render();const auto sendGeneration=d.app.insert_generation();
    std::size_t powerFirst{},powerSecond{},powerIndex{};for(const auto& track:d.project()->tracks)if(track.kind!=mrs::TrackKind::midi){if(track.id==first)powerFirst=powerIndex;if(track.id==second)powerSecond=powerIndex;++powerIndex;}
    const auto beforePower=d.app.services().projects->state().revision;control.power.onClick();
    const auto powerDeadline=juce::Time::getMillisecondCounter()+1000;
    while(!sends()[1].bypass&&juce::Time::getMillisecondCounter()<powerDeadline){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}
    render();render();d.app.engine()->take_meters();render();const auto bypassMeters=d.app.engine()->take_meters();
    check(sends()[1].bypass&&sends()[1].gain==.25f&&control.power.getToggleState()&&d.app.services().projects->state().revision==beforePower+1,"send power commits bypass preserving level");
    check(bypassMeters.tracks[powerSecond].left==0&&bypassMeters.tracks[powerFirst].left>0&&d.app.insert_generation()==sendGeneration,"power silences only selected return without DSP rebuild");
    check(d.app.preview_send_gain(source,second,1),"bypassed send preview accepted");render();render();d.app.engine()->take_meters();render();check(d.app.engine()->take_meters().tracks[powerSecond].left==0,"level preview cannot unmute bypass");d.app.cancel_mix_preview();
    d.action(10);render();check(!sends()[1].bypass&&sends()[1].gain==.25f,"send power Undo during playback");d.action(11);render();check(sends()[1].bypass,"send power Redo during playback");d.action(10);render();
    d.app.pause();render();
    const auto original=sends();const auto revision=d.app.services().projects->state().revision;d.app.play();render();
    std::size_t firstIndex=0,secondIndex=0,index=0;for(const auto& track:d.project()->tracks)if(track.kind!=mrs::TrackKind::midi){if(track.id==first)firstIndex=index;if(track.id==second)secondIndex=index;++index;}
    d.app.engine()->take_meters();check(d.app.preview_send_gain(source,second,0),"send preview accepted by engine");render();render();d.app.engine()->take_meters();render();const auto silent=d.app.engine()->take_meters();
    check(silent.tracks[secondIndex].left==0&&silent.tracks[firstIndex].left>0,"preview silences only selected return DSP");
    d.app.cancel_mix_preview();render();const auto restored=d.app.engine()->take_meters();check(restored.tracks[secondIndex].left>0,"preview cancellation restores actual send DSP");
    control.mouseDown(event(control,40,2,juce::ModifierKeys::leftButtonModifier));control.mouseDrag(event(control,85,2,juce::ModifierKeys::leftButtonModifier));render();
    check(sends()==original&&d.app.services().projects->state().revision==revision&&d.busyGesture(),"send drag previews without history during playback");
    const auto previewGain=control.gain;control.mouseUp(event(control,85,2,0));render();
    check(d.message.isEmpty()&&sends()[0]==original[0]&&sends()[1].gain==previewGain&&d.app.services().projects->state().revision==revision+1,"one mouse-up edits only matching send");
    d.action(10);render();check(sends()==original,"send gain one Undo during playback");d.action(11);render();check(sends()[1].gain==previewGain,"send gain Redo during playback");
    control.mouseDown(event(control,5,2,juce::ModifierKeys::leftButtonModifier));control.mouseDrag(event(control,65,2,juce::ModifierKeys::leftButtonModifier));check(control.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)),"Escape handles send preview");render();control.mouseUp(event(control,65,2,0));check(sends()[1].gain==previewGain&&!d.busyGesture(),"Escape restores committed gain without Undo");
    control.mouseDown(event(control,25,2,juce::ModifierKeys::leftButtonModifier));control.focusLost(juce::Component::focusChangedDirectly);render();check(sends()[1].gain==previewGain&&!d.busyGesture(),"focus loss cancels preview");
    control.keyPressed(juce::KeyPress(juce::KeyPress::homeKey));render();check(sends()[1].gain==0,"keyboard exact silence");control.keyPressed(juce::KeyPress(juce::KeyPress::endKey));render();check(sends()[1].gain==16,"keyboard maximum");
    d.app.pause();render();d.action(10);d.action(10);render();
    const auto bodyRevision=d.app.services().projects->state().revision;control.mouseDown(event(control,45,15,juce::ModifierKeys::leftButtonModifier));control.mouseUp(event(control,45,15,0));check(d.app.services().projects->state().revision==bodyRevision,"button caption click does not change level");
    control.mouseDown(event(control,45,15,juce::ModifierKeys::rightButtonModifier));juce::PopupMenu::dismissAllActiveMenus();
    std::vector<mrs::Id> choices;auto menu=d.sendMenu(source,second,choices);bool duplicateDisabled=false,currentChecked=false;
    juce::PopupMenu::MenuItemIterator items(menu);while(items.next()){const auto& item=items.getItem();if(item.itemID>=10){const auto id=choices[static_cast<std::size_t>(item.itemID-10)];if(id==first)duplicateDisabled=!item.isEnabled;if(id==second)currentChecked=item.isTicked;}}
    check(duplicateDisabled&&currentChecked,"menu marks selected bus and rejects duplicate destinations");
    const auto choice=10+static_cast<int>(std::find(choices.begin(),choices.end(),third)-choices.begin());d.run([&]{d.applySendChoice(source,second,choice,choices);});
    check(sends()[1].bus==third&&sends()[1].gain==previewGain&&!sends()[1].pre_fader,"destination replacement keeps gain/pre/post");
    const auto staleRevision=d.app.services().projects->state().revision;d.run([&]{d.applySendChoice(source,second,3,choices);});check(d.app.services().projects->state().revision==staleRevision,"stale menu cannot remove a different send");
    d.run([&]{d.applySendChoice(source,third,2,choices);});check(sends()[1].pre_fader,"pre/post menu edits shared model");d.action(10);d.action(10);check(sends()[1].bus==second,"routing Undo restores destination");
    d.app.rename_track(second,"Long renamed return destination");d.refresh();check(row(second).destination=="Long renamed return destination","send follows bus rename");
    std::vector<mrs::NativeInsert> inserts;for(int i=0;i<8;++i)inserts.push_back({mrs::new_id(),mrs::InsertKind::gain});d.app.set_inserts(source,inserts);
    auto all=sends();for(int i=0;i<6;++i){const auto bus=d.app.add_bus("Return "+std::to_string(i+3));all.push_back({bus,.1f,false});}d.app.set_track_sends(source,all);d.refresh(true);
    const auto faderHeight=d.mixer.front()->gain.getHeight();for(int height:{700,1050}){
        d.setSize(1200,height);d.resizeMixer(height);d.resized();auto& strip=*d.mixer.front();auto* sendView=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-sends"));auto* insertView=dynamic_cast<juce::Viewport*>(strip.findChildWithID("mixer-inserts"));
        check(sendView&&insertView&&sendView->getY()>=insertView->getBottom()&&sendView->getBottom()<strip.gain.getY()&&strip.gain.getHeight()==faderHeight,"sends below inserts above fixed faders");
        if(height==700)check(sendView->getViewedComponent()->getHeight()>sendView->getHeight()&&insertView->getViewedComponent()->getHeight()>insertView->getHeight(),"both lists scroll when mixer has overflow");
    }
    auto& splitStrip=*d.mixer.front();auto* divider=splitStrip.findChildWithID("mixer-send-divider");auto* splitSend=splitStrip.findChildWithID("mixer-sends");auto* splitInsert=splitStrip.findChildWithID("mixer-inserts");
    const auto splitRevision=d.app.services().projects->state().revision;const int beforeHeight=splitSend->getHeight();
    auto splitMouse=[&](float y){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),{4,y},juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,divider,divider,juce::Time::getCurrentTime(),{4,2},juce::Time::getCurrentTime(),1,true);};
    splitStrip.mouseDown(splitMouse(2));splitStrip.mouseDrag(splitMouse(-28));splitStrip.mouseUp(splitMouse(2));
    check(splitSend->getHeight()>beforeHeight&&splitInsert->getHeight()>=24&&d.app.services().projects->state().revision==splitRevision,"divider expands sends upward without project mutation");
    for(const auto& strip:d.mixer)check(strip->findChildWithID("mixer-send-divider")->getY()==divider->getY(),"divider aligned across mixer channels");
    d.resizeSendArea(100000);check(splitInsert->getHeight()==24,"send expansion retains minimum insert height");d.resizeSendArea(-100000);check(splitSend->getHeight()==24,"send collapse retains minimum send height");d.resizeSendArea(beforeHeight+30);
    const auto menuChain=d.chain(source);const auto menuSlot=menuChain[1].id;const auto menuGeneration=d.app.insert_generation();
    auto* menuRow=dynamic_cast<MixerInsert*>(dynamic_cast<juce::Viewport*>(splitInsert)->getViewedComponent()->findChildWithID("mixer-insert:"+juce::String(menuSlot.value)));check(menuRow&&menuRow->menu,"insert supports context menu");
    d.insertContextMenu(source,menuSlot,splitStrip.localPointToGlobal(juce::Point<int>{15,50}));juce::PopupMenu::dismissAllActiveMenus();
    d.run([&]{d.applyInsertChoice(source,menuSlot,3);});check(d.chain(source)[1].bypass&&d.app.insert_generation()==menuGeneration,"context bypass retains instances");d.action(10);check(d.chain(source)==menuChain,"context bypass Undo");
    d.run([&]{d.applyInsertChoice(source,menuSlot,2);});check(!d.windows.empty(),"context Editor opens existing window");
    d.run([&]{d.applyInsertChoice(source,menuSlot,1);});check(d.chain(source).size()==7&&std::none_of(d.windows.begin(),d.windows.end(),[](const auto& window){return window->isVisible();}),"context Remove closes editors and removes chosen slot");
    const auto staleInsertRevision=d.app.services().projects->state().revision;d.run([&]{d.applyInsertChoice(source,menuSlot,1);});check(d.app.services().projects->state().revision==staleInsertRevision,"stale insert menu cannot remove neighbour");d.action(10);check(d.chain(source)==menuChain,"context Remove Undo restores chain");
    for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-mixer-sends-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();check(stream!=nullptr,"send preview stream");check(juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"send preview image");}
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-send-ui","",false);const auto file=folder.getChildFile("Sends.mrsproject");
    d.app.save_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));const auto saved=*d.project();d.app.open_project(d.app.path());d.refresh(true);check(*d.project()==saved&&row(second).gain==previewGain,"send UI gain/routing Save/Open");
    d.app.disconnect();d.removeFromDesktop();check(folder.getParentDirectory()==juce::File::getSpecialLocation(juce::File::tempDirectory)&&folder.getFileName().startsWith("mrs-send-ui"),"send cleanup scope");folder.deleteRecursively();
}
void bassPianoRollToolsSmoke(Desktop&,const mrs::Id&);
void chordTrackSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    {
        Desktop guide(true);
        guide.app.new_project();
        const auto track=guide.app.add_instrument_track("Root colours");
        const auto clip=guide.app.create_midi_clip(track,0,4*mrs::ppq);
        guide.app.add_chord("Dm7",0,mrs::ppq);
        guide.app.add_chord("E7",2*mrs::ppq,3*mrs::ppq);
        guide.setWorkspace(mrs::desktop::Workspace::arrange);
        guide.refresh(true);
        PianoRoll roll(guide,clip);
        const auto render=[&](bool enabled){
            guide.view.midiShowHarmonyGuide=enabled;
            juce::Image image(juce::Image::ARGB,400,2400,true);
            juce::Graphics graphics(image);
            roll.paint(graphics);
            return image;
        };
        const auto off=render(false),on=render(true);
        const auto palette=mrs::parse_chord_harmony("C7(9,#11)");
        check(palette.has_value(),"guide palette chord");
        for(auto [pitch,argb]:std::array<std::pair<int,juce::uint32>,6>{{
            {60,0x185bc6ff},{64,0x18ffda38},{67,0x184cde91},{70,0x18b477ff},{74,0x18ff922e},{78,0x18ff4242}}})
            check(PianoRoll::guideColour(*palette,pitch).getARGB()==argb,"six subtle chord colours");
        guide.app.add_chord("C",3*mrs::ppq,4*mrs::ppq);
        guide.app.add_chord("Am",4*mrs::ppq,5*mrs::ppq);
        const auto source=guide.project();
        auto midi=*source->clips.front().midi;
        midi.start=3*mrs::ppq;midi.source_offset=mrs::ppq;
        mrs::MidiNote e{mrs::new_id(),mrs::ppq,mrs::ppq,64,90,0};
        check(PianoRoll::noteCaption(*source,midi,e,true)=="3"&&PianoRoll::noteCaption(*source,midi,e,false)=="E3","E over C and disabled guide");
        e.start+=3*mrs::ppq/4;
        check(PianoRoll::noteCaption(*source,midi,e,true,mrs::ppq/4.)=="5"&&
              PianoRoll::noteCaption(*source,midi,e,true,mrs::ppq/8.)=="3"&&
              PianoRoll::noteCaption(*source,midi,e,false,25.)=="E3","syncopated E follows pre-listen");
        check(!mrs::desktop::prelisten_harmony(*source,2*mrs::ppq-1,25.),"pre-listen preserves gaps");
        e.start+=mrs::ppq/4;check(PianoRoll::noteCaption(*source,midi,e,true)=="5","E over Am");
        e.start+=mrs::ppq;check(PianoRoll::noteCaption(*source,midi,e,true)=="E3","note name outside chords");
        for(int pitch=0;pitch<128;++pitch){
            const int y=PianoRoll::ruler+static_cast<int>((127-pitch+.5f)*roll.rowHeight);
            for(int beat=0;beat<3;++beat){
                const int x=roll.railWidth()+static_cast<int>(beat*roll.beatWidth)+17;
                const auto color=on.getPixelAt(x,y);
                if(beat==1)check(color==off.getPixelAt(x,y),"No harmony overlay in gap");
                else if(pitch%12==(beat?4:2))
                    check(color.getBlue()>color.getGreen()&&color.getGreen()>color.getRed()&&color!=off.getPixelAt(x,y),
                          "Light blue tonic in each octave");
            }
        }
    }
    struct Clock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Chord fixture",{}, {"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };
    Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("Keys");
    const auto harmonyTrack=d.app.add_instrument_track("Harmony keys");
    d.app.create_midi_clip(track,0,4*mrs::ppq);d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});
    d.setSize(1200,800);d.setWorkspace(mrs::desktop::Workspace::arrange);d.setVisible(true);d.refresh(true);
    d.addToDesktop(juce::ComponentPeer::windowIsTemporary);
    auto& a=*d.arrangement;auto& lane=*a.chords;a.pixelsPerSecond=120;a.horizontal=0;d.snap=false;
    auto pump=[](){for(int pass=0;pass<15;++pass){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    auto form=[&](){auto* alert=dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());check(alert!=nullptr,"chord form opens");return alert;};
    d.selectedTrack=track;d.refresh(true);
    const auto findControl=[](auto&& visit,juce::Component& parent,const char* id)->juce::Component*{
        if(parent.getComponentID()==id)return &parent;
        for(auto* child:parent.getChildren())if(auto* control=visit(visit,*child,id))return control;
        return nullptr;
    };
    const auto control=[&](const char* id){return findControl(findControl,d,id);};
    {
        Desktop host(true);host.app.new_project();
        const auto lead=host.app.add_instrument_track("Pre-listen");
        const auto clip=host.app.create_midi_clip(lead,0,4*mrs::ppq);
        host.app.add_chord("C",0,mrs::ppq);host.app.add_chord("Am",mrs::ppq,4*mrs::ppq);
        host.app.set_midi_notes(clip,{{mrs::new_id(),3*mrs::ppq/4,mrs::ppq,64,90,0}});
        host.setSize(1280,920);host.setVisible(true);host.selectedTrack=lead;
        host.view.editorAttached=true;host.view.midiShowHarmonyGuide=true;host.inspectorVisible=true;
        host.setWorkspace(mrs::desktop::Workspace::arrange);host.refresh(true);host.openClipEditor(clip,true);
        const auto knob=[&](const char* key){
            auto* result=dynamic_cast<Handle*>(findControl(findControl,host,key));
            check(result&&result->isVisible()&&result->rotary,"visible linked Pre-listen knob");
            return result;
        };
        auto* compact=knob("piano-prelisten");
        const auto before=host.project();
        compact->value=.8;compact->commit(.8);
        check(host.app.track_prelisten(lead)==20.&&host.project()==before,"Piano Roll timing without arranger");
        host.app.select_smart_voicing_main(lead,lead);host.refresh(true);
        auto* inspector=knob("inspector-bass-prelisten");
        check(host.dockedEditor!=nullptr,"docked Smart Voicing editor");
        referencePreview(*host.dockedEditor,"prelisten-voicing");
        check(inspector->value==.8,"Smart Voicing inherits Piano Roll timing");
        const auto base=[&](const char* key){
            auto* result=dynamic_cast<juce::ComboBox*>(findControl(findControl,host,key));
            check(result&&result->isVisible(),"visible linked Pre-listen division");
            return result;
        };
        base("inspector-prelisten-base")->setSelectedId(8,juce::sendNotificationSync);
        check(base("piano-prelisten-base")->getSelectedId()==8&&host.app.prelisten_division(lead)==8,"inspector division updates Piano Roll");
        base("piano-prelisten-base")->setSelectedId(mrs::desktop::prelisten_off,juce::sendNotificationSync);
        check(base("inspector-prelisten-base")->getSelectedId()==mrs::desktop::prelisten_off&&host.app.prelisten_ticks(lead)==0.&&!knob("inspector-bass-prelisten")->isEnabled(),"Piano Roll Off disables early harmony in both views");
        base("piano-prelisten-base")->setSelectedId(16,juce::sendNotificationSync);
        check(base("inspector-prelisten-base")->getSelectedId()==16&&knob("inspector-bass-prelisten")->isEnabled(),"both views restore the selected duration");
        inspector=knob("inspector-bass-prelisten");
        inspector->value=1.;inspector->commit(1.);
        check(knob("piano-prelisten")->value==1.,"inspector updates compact knob");
        auto modeValue=host.project()->smart_arrangers.front();
        modeValue.enabled=false;host.app.set_smart_arranger(modeValue);host.refresh(true);
        compact=knob("piano-prelisten");compact->value=.6;compact->commit(.6);
        check(knob("inspector-bass-prelisten")->value==.6,"Piano Roll updates bypassed inspector");
        modeValue.enabled=true;modeValue.type=mrs::SmartArrangerType::bass;modeValue.bass_strings=4;
        host.app.set_smart_arranger(modeValue);host.refresh(true);
        check(knob("inspector-bass-prelisten")->value==.6&&knob("piano-prelisten")->value==.6,"Bass inherits lead timing");
        check(host.dockedEditor!=nullptr,"docked pre-listen editor");
        referencePreview(*host.dockedEditor,"prelisten-piano");
        host.closeEditors();
    }
    auto* arranger=dynamic_cast<juce::TextButton*>(control("inspector-smart-arranger"));
    auto* mode=dynamic_cast<juce::ComboBox*>(control("inspector-arranger-mode"));
    auto* bassRecord=dynamic_cast<juce::TextButton*>(control("inspector-bass-record-degrees"));
    auto* bassChromatic=dynamic_cast<juce::TextButton*>(control("inspector-bass-chromatic"));
    auto* role=dynamic_cast<juce::ComboBox*>(control("inspector-arranger-role"));
    auto* advanced=dynamic_cast<juce::TextButton*>(control("inspector-arranger-advanced"));
    auto* presets=control("inspector-arranger-routing");
    check(arranger&&role&&mode&&advanced&&presets&&role->isVisible()&&role->getSelectedId()==1&&
          arranger->getButtonText().contains(juce::String::fromUTF8("Добавить")),"MIDI tools and own clips");
    arranger->onClick();
    juce::PopupMenu::dismissAllActiveMenus();pump();
    d.run([&]{d.app.select_smart_voicing_main(track,track);});
    auto choice=[&](int note){
        const auto id=juce::String("inspector-arranger-key-")+juce::String(note);
        auto* button=dynamic_cast<juce::TextButton*>(control(id.toRawUTF8()));
        check(button&&button->getTitle().contains(juce::String(note)),"keyswitch choice and MIDI number");
        return button;
    };
    for(int note=32;note<=45;++note)choice(note);
    check(mode->isVisible()&&mode->getText().contains("Smart Voicing")&&!role->isVisible()&&
          advanced->isVisible()&&!presets->isVisible(),"advanced controls initially collapsed");
    advanced->onClick();
    check(presets->isVisible()&&choice(36)->getToggleState()&&choice(43)->getToggleState(),"Closed and Clean");
    choice(37)->onClick();choice(44)->onClick();
    check(choice(37)->getToggleState()&&!choice(36)->getToggleState()&&choice(44)->getToggleState()&&
          !choice(43)->getToggleState(),"Drop 2 and Color are independent");
    auto* choicesPreview=choice(44)->getParentComponent();
    const auto oldBounds=choicesPreview->getBounds();
    choicesPreview->setSize(220,244);
    referencePreview(*choicesPreview,"smart-arranger");
    choicesPreview->setBounds(oldBounds);
    choice(45)->onClick();
    check(choice(45)->getToggleState()&&!choice(44)->getToggleState(),"Rich selected");
    d.selectedTrack=harmonyTrack;d.refresh(true);
    const auto first=d.project()->smart_arrangers.front().id;
    check(role->isVisible()&&role->getNumItems()==5&&!mode->isVisible()&&!advanced->isVisible(),"accompaniment");
    role->setSelectedId(3,juce::sendNotificationSync);
    check(role->getSelectedId()==3&&d.message.isEmpty()&&
          std::ranges::find(d.project()->tracks,harmonyTrack,&mrs::Track::id)->arranger_part==
          mrs::ArrangerPartSource(first,"v2"),"assign Voice 2 from the receiving track");
    role->setSelectedId(1,juce::sendNotificationSync);
    check(!std::ranges::find(d.project()->tracks,harmonyTrack,&mrs::Track::id)->arranger_part,"own clips");
    d.run([&]{d.app.select_smart_voicing_main(harmonyTrack,harmonyTrack);});
    check(d.project()->smart_arrangers.size()==2&&d.project()->smart_arrangers.back().name=="Smart Arranger 2",
          "a second MIDI tool creates a separately named instance");
    d.selectedTrack=track;d.refresh(true);
    check(presets->isVisible()&&choice(37)->getToggleState()&&choice(45)->getToggleState(),
          "returning to the first instance preserves its open panel and choices");
    d.selectedTrack=harmonyTrack;d.refresh(true);
    check(!presets->isVisible()&&choice(36)->getToggleState(),"second instance stays collapsed");
    mode->setSelectedId(2,juce::sendNotificationSync);
    check(mode->getText()=="Bass"&&!advanced->isVisible()&&!presets->isVisible()&&
          d.project()->smart_arrangers.back().type==mrs::SmartArrangerType::bass&&
          d.project()->smart_arrangers.front().type==mrs::SmartArrangerType::smart_voicing,"independent Bass selector");
    check(!control("inspector-bass-range")&&d.project()->smart_arrangers.back().bass_strings==0,"Bass has no string selector");
    const bool showInspector=d.inspectorVisible;
    d.inspectorVisible=true;d.resized();d.refresh();
    check(d.inspectorPanelVisible()&&mode->isShowing()&&mode->getWidth()>80&&mode->getHeight()>0,"Bass mode layout");
    auto* timing=dynamic_cast<Handle*>(control("inspector-bass-prelisten"));
    check(timing&&timing->isVisible()&&bassRecord,"pre-listen available before degree recording");
    const auto timingTrack=*d.project()->smart_arrangers.back().lead;
    const auto beforeTiming=d.project();
    bassRecord->onClick();
    check(timing->isShowing()&&timing->rotary&&timing->getWidth()>=28&&timing->value==0.,"pre-listen knob defaults to zero");
    timing->value=1.;timing->commit(1.);
    check(d.app.track_prelisten(timingTrack)==25.&&d.app.track_prelisten(track)==0.&&d.project()==beforeTiming,"per-instance input timing without project edits");
    referencePreview(*mode->getParentComponent(),"bass-inspector");
    bassRecord->onClick();
    check(timing->isVisible()&&d.app.track_prelisten(timingTrack)==25.,"degree switch preserves timing");
    d.inspectorVisible=showInspector;d.resized();
    d.selectedTrack=track;d.refresh(true);
    advanced->onClick();
    d.selectedTrack=harmonyTrack;d.refresh(true);d.selectedTrack=track;d.refresh(true);
    check(!presets->isVisible()&&choice(45)->getToggleState(),"explicit collapse retained");
    auto field=[&](const char* id){return form()->getCustomComponent(0)->findChildWithID(id);};
    auto input=[&](const char* id){auto* editor=dynamic_cast<juce::TextEditor*>(field(id));check(editor!=nullptr,"chord input");return editor;};
    const auto formatPosition=[&](mrs::Tick tick){
        const auto p=d.project();const auto value=mrs::Timeline(p->time,p->sample_rate).musical_position(tick);
        return juce::String(value.bar)+":"+juce::String(value.beat)+":"+juce::String(value.tick);
    };
    auto save=[&](juce::String symbol,mrs::Tick start,mrs::Tick end,int result=1){
        auto* alert=form();
        input("symbol")->setText(symbol);
        input("start")->setText(formatPosition(start));input("end")->setText(formatPosition(end));
        check(!d.shortcutAllowedFor(input("symbol")),"chord form guards transport/delete shortcuts");
        alert->exitModalState(result);pump();
    };
    lane.add.onClick();check(form()->getHeight()<450,"chord form uses compact horizontal layout");
    auto* swatch=dynamic_cast<juce::TextButton*>(field("chord-color-0"));check(swatch!=nullptr,"chord form palette");
    swatch->onClick();
    save("Am",0,4*mrs::ppq);
    check(d.message.isEmpty()&&d.project()->chords.size()==1&&d.project()->chords.front().color==ObjectPalette::tags[0].rgb,
        "form creates one colored chord");
    check(d.app.undo()&&d.project()->chords.empty()&&d.app.redo(),"new chord and color are one Undo");d.refresh(true);
    lane.edit({},8*mrs::ppq);save("C/G",8*mrs::ppq,12*mrs::ppq);
    auto stored=[&](mrs::Id id){for(const auto& c:d.project()->chords)if(c.id==id)return c;throw std::runtime_error("chord missing");};
    const auto c=d.project()->chords.front();const auto clips=d.project()->clips;
    check(c.harmony && c.harmony->root==9,"selector persists authored harmony");
    const auto slash=d.project()->chords.back();
    check(slash.harmony && slash.harmony->root==0 && slash.harmony->bass==7,"selector persists slash bass");
    lane.edit(c,c.start);
    auto* selector=form();
    dynamic_cast<juce::TextButton*>(field("chord-root-7"))->onClick();
    dynamic_cast<juce::ComboBox*>(field("quality"))->setSelectedItemIndex(8,juce::sendNotificationSync);
    dynamic_cast<juce::ComboBox*>(field("extension"))->setSelectedItemIndex(1,juce::sendNotificationSync);
    check(input("symbol")->getText()=="G7(b9)","selector builds altered dominant symbol");
    for(const float scale:{1.f,1.5f}){
        auto file=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-chord-selector-100-preview.png":"juce-chord-selector-150-preview.png");
        auto stream=file.createOutputStream();check(stream!=nullptr,"chord selector preview");
        stream->setPosition(0);stream->truncate();
        juce::PNGImageFormat().writeImageToStream(selector->createComponentSnapshot(selector->getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream);
    }
    selector->exitModalState(1);pump();
    const auto altered=stored(c.id);
    check(altered.harmony && (altered.harmony->intervals&(1u<<13)) &&
          altered.start==c.start && altered.end==c.end && d.project()->clips==clips,
          "selector saves flat ninth without changing event position or clips");
    check(d.app.undo() && stored(c.id)==c,"altered chord is one Undo");d.refresh(true);
    lane.edit(c,c.start);save(juce::String::fromUTF8("Авторский аккорд"),0,3*mrs::ppq);
    check(stored(c.id).symbol=="Авторский аккорд"&&stored(c.id).end==3*mrs::ppq,"form exact UTF-8/time edit keeps ID");
    check(d.app.undo()&&stored(c.id)==c&&d.app.redo(),"form Undo/Redo");d.app.undo();d.refresh(true);
    const auto revision=d.app.services().projects->state().revision;
    lane.edit(c,c.start);save("Cancel",0,mrs::ppq,0);check(stored(c.id)==c&&d.app.services().projects->state().revision==revision,"form Cancel no mutation");
    lane.edit(c,c.start);save("",0,mrs::ppq);check(!d.message.isEmpty()&&stored(c.id)==c,"form invalid symbol rejected");
    lane.edit(c,c.start);save("Overlap",0,9*mrs::ppq);check(!d.message.isEmpty()&&stored(c.id)==c,"form overlap rejected");
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    const juce::Point<float> empty{610,12}; // tick 5760, midway through the gap
    lane.mouseDoubleClick(mouse(empty,juce::ModifierKeys::leftButtonModifier));
    check(juce::Component::getCurrentlyModalComponent()==nullptr&&d.project()->chords.size()==3,"empty double click creates without a form");
    const auto created=d.project()->chords[1];
    check(created.symbol=="Am"&&created.start==6*mrs::ppq&&created.end==8*mrs::ppq,"direct creation stops at next chord");
    lane.mouseDoubleClick(mouse(lane.chordRect(created).getCentre(),juce::ModifierKeys::leftButtonModifier));
    save("Cancelled edit",created.start,created.end,0);check(stored(created.id)==created,"chord double click opens cancellable editor");
    check(d.app.undo()&&d.project()->chords.size()==2,"direct create one Undo");
    check(d.app.redo()&&stored(created.id)==created,"direct create Redo retains ID");d.app.undo();d.refresh(true);
    auto copyPoint=lane.chordRect(c).getCentre();auto copyTarget=copyPoint.translated(240,0);
    const auto copyRevision=d.app.services().projects->state().revision;
    lane.mouseDown(mouse(copyPoint,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));
    lane.mouseDrag(mouse(copyTarget,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));
    check(lane.copyDrag&&d.app.services().projects->state().revision==copyRevision&&stored(c.id)==c,"Alt-copy ghost does not mutate project");
    lane.mouseUp(mouse(copyTarget,0));
    check(d.message.isEmpty()&&d.project()->chords.size()==3&&stored(c.id)==c,"Alt-drag copies and preserves source");
    const auto copied=d.project()->chords[1];
    check(copied.id!=c.id&&copied.start==c.end&&copied.end==8*mrs::ppq&&copied.symbol==c.symbol,"Alt-copy fresh ID and exact duration");
    check(d.app.undo()&&d.project()->chords.size()==2&&d.app.redo()&&stored(copied.id)==copied,"Alt-copy single Undo/Redo");
    d.app.undo();d.refresh(true);
    lane.mouseDown(mouse(copyPoint,juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));
    lane.mouseDrag(mouse(copyPoint.translated(60,0),juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::altModifier));
    const auto invalidCopyRevision=d.app.services().projects->state().revision;
    lane.mouseUp(mouse(copyPoint.translated(60,0),0));
    check(!d.message.isEmpty()&&d.app.services().projects->state().revision==invalidCopyRevision&&d.project()->chords.size()==2,"overlapping copy fails atomically");
    lane.mouseDown(mouse(copyPoint,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(copyPoint,0));
    d.action(45);check(d.message.isEmpty()&&d.project()->chords.size()==3&&stored(c.id)==c,"toolbar Duplicate targets selected chord");
    d.action(25);check(d.project()->chords.size()==2&&d.project()->clips==clips,"toolbar deletion targets chord rather than clip");
    d.app.undo();d.app.undo();d.refresh(true);
    auto point=lane.chordRect(c).getCentre();auto moved=point.translated(120,0);
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));
    lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));
    check(stored(c.id)==c&&lane.dragging()&&d.busyGesture(),"chord gesture is preview only");
    lane.mouseUp(mouse(moved,0));check(d.message.isEmpty()&&stored(c.id).start==2*mrs::ppq,"chord move commits tick displacement");
    check(d.app.undo()&&stored(c.id)==c,"one Undo restores chord drag");check(d.app.redo()&&stored(c.id).start==2*mrs::ppq,"move Redo keeps ID");d.app.undo();d.refresh(true);
    point={lane.chordRect(c).getRight()-2,12};moved=point.translated(-60,0);
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(moved,0));
    check(stored(c.id).end==3*mrs::ppq,"right edge resizes duration");d.app.undo();d.refresh(true);
    point={lane.chordRect(c).getX()+2,12};moved=point.translated(60,0);
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(moved,0));
    check(stored(c.id).start==mrs::ppq&&stored(c.id).end==c.end,"left edge resizes duration");d.app.undo();d.refresh(true);
    point=lane.chordRect(c).getCentre();moved=point.translated(30,0);
    for(bool escape:{true,false}){
        lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));
        if(escape)lane.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));else lane.focusLost(juce::Component::focusChangedDirectly);
        lane.mouseUp(mouse(moved,0));check(stored(c.id)==c,"Escape/focus loss cancel chord preview");
    }
    d.snap=true;moved=point.translated(17,0);lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));
    lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(moved,0));
    check(d.arrangement->snapTick(stored(c.id).start)==stored(c.id).start,"chord drag uses Arrange snap");d.app.undo();d.snap=false;d.refresh(true);
    auto offgrid=c;offgrid.start=15;d.app.update_chord(c,offgrid);d.refresh(true);d.snap=true;
    point=lane.chordRect(offgrid).getCentre();moved=point.translated(17,0);
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(moved,0));
    check(d.arrangement->snapTick(stored(c.id).start)==stored(c.id).start,"snap moves an off-grid chord onto the grid");
    d.app.undo();d.app.undo();d.snap=false;d.refresh(true);point=lane.chordRect(c).getCentre();moved=point.translated(30,0);
    lane.edit(c,c.start);auto newer=c;newer.symbol="Newer";d.app.update_chord(c,newer);
    save("Stale",0,c.end);check(stored(c.id)==newer&&!d.message.isEmpty(),"stale form cannot overwrite updated chord");d.app.undo();d.refresh(true);
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(moved,juce::ModifierKeys::leftButtonModifier));
    d.app.update_chord(c,newer);lane.mouseUp(mouse(moved,0));check(stored(c.id)==newer&&!d.message.isEmpty(),"stale gesture fails atomically");d.app.undo();d.refresh(true);
    std::array<float,256> out{};
    auto position=[&](mrs::Tick tick){const mrs::Timeline time(d.project()->time,d.project()->sample_rate);d.app.seek(time.to_samples(tick));d.app.engine()->process(nullptr,out.data(),128);d.app.poll();d.refresh();};
    position(c.start);check(lane.currentChord()==c.id,"current highlight at inclusive start");
    position(c.end);check(!lane.currentChord(),"gap has no current highlight");
    position(8*mrs::ppq);check(lane.currentChord()==d.project()->chords.back().id,"next chord inclusive start");
    for(double zoom:{30.,120.,300.})for(double scroll:{0.,150.}){
        a.pixelsPerSecond=zoom;a.horizontal=scroll;const auto r=lane.chordRect(c);
        if(r.getCentreX()>=Arrangement::left)check(lane.chordAt(r.getCentre())->id==c.id,"zoom/scroll hit-test matches drawing");
    }
    a.pixelsPerSecond=120;a.horizontal=0;position(0);
    lane.grabKeyboardFocus();const auto laneImage=lane.createComponentSnapshot(lane.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
    check(laneImage.getPixelAt(551,0)==juce::Colour(arrangementCanvas),"focused chord lane has no region outline");
    check(laneImage.getPixelAt(551,3)==juce::Colour(arrangementCanvas),"chord lane shares Arrange canvas colour");
    check(laneImage.getPixelAt(550,3)!=laneImage.getPixelAt(551,3),"shared grid is visible in chord gaps");
    check(laneImage.getPixelAt(310,3)!=laneImage.getPixelAt(311,3),"translucent chord reveals underlying grid");
    d.message.clear();d.refresh();
    for(float scale:{1.f,1.5f}){
        auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-chord-track-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();
        check(stream&&stream->setPosition(0)&&stream->truncate().wasOk(),"replace previous chord preview rather than append PNG data");
        check(stream&&juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"chord preview export");
    }
    lane.mouseDown(mouse(lane.chordRect(c).getCentre(),juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(lane.chordRect(c).getCentre(),0));
    lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->chords.size()==1,"Backspace chord, not clip");
    check(d.app.undo()&&stored(c.id)==c&&d.project()->clips==clips,"deletion Undo and clips unchanged");
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("mrs-chords-"+juce::Uuid().toString());folder.createDirectory();
    const auto file=folder.getChildFile("Chords.mrsproject");const auto all=d.project()->chords;
    d.app.stop();d.app.engine()->process(nullptr,out.data(),128);
    d.app.save_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.app.open_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.refresh(true);
    check(d.project()->chords==all&&!lane.selected,"save/open preserves chords and clears transient selection");
    lane.edit(d.project()->chords.front(),0);d.app.new_project();d.refresh(true);save("Other project",0,mrs::ppq);
    check(d.project()->chords.empty()&&!d.message.isEmpty(),"old project form cannot write to replacement");
    const auto bassTrack=d.app.add_instrument_track("Bass");
    d.app.select_smart_voicing_main(bassTrack,bassTrack);
    auto bassMode=d.project()->smart_arrangers.front();bassMode.type=mrs::SmartArrangerType::bass;
    d.app.set_smart_arranger(bassMode);
    d.app.add_chord("G13(b9)",0,2*mrs::ppq);
    d.app.add_chord("Bm7b5",2*mrs::ppq,4*mrs::ppq);
    d.selectedTrack=bassTrack;d.selectedClip.reset();d.refresh(true);
    check(bassRecord&&bassRecord->isVisible()&&bassRecord->isEnabled()&&!bassRecord->getToggleState()&&
          d.project()->clips.empty(),"Bass input is available before the first clip");
    bassRecord->onClick();
    check(bassRecord->getToggleState()&&d.app.bass_record_degrees(bassMode.id),"Bass track switch");
    const auto labelFor=[](const char* chord,int pitch){
        return PianoRoll::bassDegreeLabel(pitch,mrs::audio::bass_degree(mrs::parse_chord_harmony(chord),pitch));
    };
    check(labelFor("G7",37).isEmpty()&&labelFor("G7(b9)",37)==juce::String::fromUTF8("♭9")&&
          labelFor("G7",38).isEmpty()&&labelFor("G7",36).isNotEmpty()&&
          PianoRoll::bassDegreeLabel(36,mrs::audio::bass_degree({},36)).isEmpty(),"Only chord members have labels");
    const auto bassClip=d.app.create_midi_clip(bassTrack,0,4*mrs::ppq);
    const mrs::MidiNote fifth{mrs::new_id(),2*mrs::ppq,mrs::ppq,43,86,0};
    d.app.set_midi_notes(bassClip,{{mrs::new_id(),0,mrs::ppq,37,86,0},fifth});
    d.refresh(true);
    PianoRoll bassRoll(d,bassClip);
    check(bassRoll.previewPitch(37)==32&&bassRoll.previewPitch(43,&fifth)==43,"Bass keyboard maps input, MIDI edits audition actual notes");
    check(PianoRoll::bassWhiteDegree(24)==1&&PianoRoll::bassWhiteDegree(35)==7&&
          PianoRoll::bassWhiteDegree(36)==8&&PianoRoll::bassWhiteDegree(47)==14&&
          PianoRoll::bassWhiteDegree(37)==0,"Bass degrees 1–7 and 8–14 on white keys only");
    referencePreview(bassRoll,"bass-roll");
    d.selectedTrack=bassTrack;d.selectedClip=bassClip;d.refresh(true);
    check(bassRoll.previewPitch(24)==19&&bassRoll.previewPitch(24,&fifth)==24,"Legacy Bass preserves ordinary notes");
    check(bassChromatic&&bassChromatic->isVisible()&&bassChromatic->getToggleState(),"Bass chromatic control");
    check(bassRoll.previewPitch(39)==34,"Chromatic ON auditions unsupported black keys");
    bassChromatic->onClick();
    check(!bassChromatic->getToggleState()&&bassRoll.previewPitch(37)==32&&bassRoll.previewPitch(39)<0&&
          bassRoll.previewPitch(43,&fifth)==43,"Chromatic OFF retains explicit alterations only");
    bassChromatic->onClick();
    auto* layout=dynamic_cast<juce::ComboBox*>(control("inspector-bass-layout"));
    check(layout&&layout->isVisible()&&layout->getSelectedId()==1,"Legacy Bass opens in degree mode");
    layout->setSelectedId(2,juce::sendNotificationSync);
    check(!bassChromatic->isVisible()&&bassRoll.previewPitch(24)==19&&bassRoll.previewPitch(35)==30,"Root chromatic octave");
    layout->setSelectedId(1,juce::sendNotificationSync);
    check(bassChromatic->isVisible()&&bassChromatic->getToggleState(),"Return to original accidental policy");
    {const auto currentProject=d.project();
    const auto active=std::ranges::find_if(currentProject->smart_arrangers,[&](const auto& a){return a.type==mrs::SmartArrangerType::bass&&a.lead==bassTrack;});
    check(active!=currentProject->smart_arrangers.end(),"Bass arranger exists");
    const auto arrangerId=active->id;
    d.app.set_smart_arranger_bass_options(arrangerId,true,48);
    check(bassRoll.previewPitch(24)==43&&bassRoll.previewPitch(24,&fifth)==24,"Legacy record tessitura remains compatible");
    d.app.set_smart_arranger_bass_options(arrangerId,true,-1);}
    using Role=mrs::audio::BassRole;
    const auto guideChord=mrs::parse_chord_harmony("G13(b9)/Db");
    const auto halfDim=mrs::parse_chord_harmony("Bm7b5");
    check(guideChord&&halfDim&&PianoRoll::harmonicGuideRole(*guideChord,61)==Role::core&&
          PianoRoll::harmonicGuideRole(*guideChord,64)==Role::extension&&
          PianoRoll::harmonicGuideRole(*guideChord,68)==Role::alteration&&
          PianoRoll::harmonicGuideRole(*halfDim,65)==Role::core,"Ordinary guide marks slash bass, extensions, alterations and structural flat fifth");
    { // Bipolar tessitura gestures use actual editor selection; one Undo restores previous pitches.
        const auto initialNotes=bassRoll.notes;
        bassRoll.selected={initialNotes.front().id.value};
        const auto immutableBefore=d.project();
        bassRoll.beginTessituraPreview();
        bassRoll.previewTessitura(100,false);
        check(d.project()==immutableBefore&&bassRoll.notes==initialNotes&&
            bassRoll.displayedPitch(initialNotes.front())==initialNotes.front().pitch+12&&
            bassRoll.displayedPitch(initialNotes.back())==initialNotes.back().pitch,"Live tessitura moves only selected displayed notes before commit");
        bassRoll.clearTessituraPreview();
        check(d.project()==immutableBefore&&bassRoll.displayedPitch(initialNotes.front())==initialNotes.front().pitch,"Cancel restores display without editing project");
        bassRoll.beginTessituraPreview();bassRoll.previewTessitura(100,false);bassRoll.commitTessituraPreview(100,false);
        check(bassRoll.notes.front().pitch==initialNotes.front().pitch+12&&bassRoll.notes.back().pitch==initialNotes.back().pitch&&bassRoll.tessituraSettings().first==100,"Tessitura raises only selected notes");
        check(d.app.undo(),"Undo selected tessitura gesture");bassRoll.sync();
        bassRoll.selected.clear();bassRoll.setTessitura(-50);
        check(bassRoll.notes.front().pitch==initialNotes.front().pitch&&bassRoll.notes.back().pitch==initialNotes.back().pitch-12,"Negative tessitura lowers highest note first");
        bassRoll.setTessitura(100);
        check(bassRoll.notes.front().pitch==initialNotes.front().pitch+12&&bassRoll.notes.back().pitch==initialNotes.back().pitch+12,"Positive full tessitura raises entire clip");
        bassRoll.setTessitura(0);
        check(bassRoll.notes==initialNotes,"Neutral tessitura restores original pitches and metadata");
        check(d.app.undo(),"Undo neutral gesture");bassRoll.sync();
        check(d.app.undo(),"Undo whole clip tessitura gesture");bassRoll.sync();
        check(d.app.undo(),"Undo highest-note gesture");bassRoll.sync();
        check(bassRoll.notes==initialNotes,"Tessitura Undo restores source pitch and metadata");
    }
    bassPianoRollToolsSmoke(d,bassClip);
    bassRecord->onClick();
    check(!bassRecord->getToggleState()&&bassRoll.previewPitch(37)==37,"Switch off restores literal keyboard");
    bassRecord->onClick();
    const auto neighbour=d.app.create_midi_clip(bassTrack,2*mrs::ppq,mrs::ppq);
    const mrs::MidiNote raw{mrs::new_id(),0,mrs::ppq,24,91,0};
    d.app.set_midi_notes(neighbour,{raw});
    bassRoll.sync();
    check(bassRoll.previewPitch(raw.pitch,&raw)==raw.pitch&&bassRoll.previewPitch(24,&fifth)==24,
          "Both ordinary clips audition their actual notes");
    d.app.disconnect();d.removeFromDesktop();check(folder.getParentDirectory()==juce::File::getSpecialLocation(juce::File::tempDirectory)&&folder.getFileName().startsWith("mrs-chords-"),"chord fixture cleanup scope");folder.deleteRecursively();
}
void markerTrackSmoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    Desktop d(true);d.app.new_project();d.setSize(1200,800);d.setWorkspace(mrs::desktop::Workspace::arrange);d.setVisible(true);d.refresh(true);
    d.addToDesktop(juce::ComponentPeer::windowIsTemporary);auto& a=*d.arrangement;auto& lane=*a.markers;a.pixelsPerSecond=120;a.horizontal=0;d.snap=false;
    auto pump=[](){for(int pass=0;pass<15;++pass){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    auto form=[&](){auto* alert=dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());check(alert!=nullptr,"marker form opens");return alert;};
    auto save=[&](juce::String name,mrs::Tick tick,int kind,int result=1){auto* alert=form();alert->getTextEditor("name")->setText(name);alert->getTextEditor("tick")->setText(juce::String(tick));
        alert->getComboBoxComponent("kind")->setSelectedItemIndex(kind);check(!d.shortcutAllowedFor(alert->getTextEditor("name")),"marker form guards project shortcuts");alert->exitModalState(result);pump();};
    auto stored=[&](mrs::Id id){for(const auto& m:d.project()->markers)if(m.id==id)return m;throw std::runtime_error("marker missing");};
    for(int kind=0;kind<6;++kind){lane.edit({},2*mrs::ppq);save("Marker "+juce::String(kind),2*mrs::ppq,kind);}
    check(d.message.isEmpty()&&d.project()->markers.size()==6&&lane.list.getNumItems()==6,"all kinds and coincident markers in selector");
    const auto all=d.project()->markers;
    for(int i=0;i<6;++i){lane.list.setSelectedId(i+1,juce::sendNotificationSync);check(lane.selected==all[static_cast<std::size_t>(i)].id,"each coincident ID selectable");}
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    const auto source=all[2];lane.select(source.id);auto point=juce::Point<float>{lane.xAt(source.tick),12};
    lane.mouseDoubleClick(mouse(point,juce::ModifierKeys::leftButtonModifier));check(lane.renameEditor()!=nullptr,"marker double click inline rename");lane.renameEditor()->setText(juce::String::fromUTF8("Русский маркер"));lane.renameEditor()->onReturnKey();pump();
    auto edited=stored(source.id);check(edited.name=="Русский маркер"&&edited.kind==source.kind&&d.project()->markers[2].id==source.id,"form keeps ID and tie order");
    check(d.app.undo()&&stored(source.id)==source&&d.app.redo()&&stored(source.id)==edited,"marker form Undo/Redo");
    const auto revision=d.app.services().projects->state().revision;lane.edit(edited,edited.tick);save("Cancel",0,0,0);
    check(d.app.services().projects->state().revision==revision,"marker Cancel no mutation");
    lane.edit(edited,edited.tick);save("",0,0);check(stored(source.id)==edited&&!d.message.isEmpty(),"invalid name rejected");
    lane.edit(edited,edited.tick);save("Negative",-1,0);check(stored(source.id)==edited&&!d.message.isEmpty(),"negative tick rejected");
    lane.edit(edited,edited.tick);save("No op",edited.tick,3,0);
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(point.translated(60,0),juce::ModifierKeys::leftButtonModifier));
    check(stored(source.id)==edited&&d.busyGesture(),"marker drag preview only");lane.mouseUp(mouse(point.translated(60,0),0));
    check(d.message.isEmpty()&&stored(source.id).tick==3*mrs::ppq,"marker drag commits tick position");
    check(d.app.undo()&&stored(source.id)==edited&&d.app.redo()&&stored(source.id).tick==3*mrs::ppq,"marker gesture one Undo/Redo");d.app.undo();d.refresh();
    for(bool escape:{true,false}){lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(point.translated(30,0),juce::ModifierKeys::leftButtonModifier));
        if(escape)lane.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));else lane.focusLost(juce::Component::focusChangedDirectly);
        lane.mouseUp(mouse(point.translated(30,0),0));check(stored(source.id)==edited,"marker Escape/focus cancels preview");}
    d.snap=true;lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(point.translated(17,0),juce::ModifierKeys::leftButtonModifier));lane.mouseUp(mouse(point.translated(17,0),0));
    check(stored(source.id).tick%(mrs::ppq/4)==0,"marker uses Arrange snap");d.app.undo();d.snap=false;d.refresh();
    lane.edit(edited,edited.tick);auto newer=edited;newer.name="Newer";d.app.update_marker(edited,newer);save("Stale",edited.tick,3);
    check(stored(source.id)==newer&&!d.message.isEmpty(),"stale marker form rejects overwrite");d.app.undo();d.refresh();
    lane.mouseDown(mouse(point,juce::ModifierKeys::leftButtonModifier));lane.mouseDrag(mouse(point.translated(30,0),juce::ModifierKeys::leftButtonModifier));d.app.update_marker(edited,newer);lane.mouseUp(mouse(point.translated(30,0),0));
    check(stored(source.id)==newer&&!d.message.isEmpty(),"stale marker gesture rejects overwrite");d.app.undo();d.refresh();
    for(double zoom:{30.,120.,300.})for(double scroll:{0.,70.}){a.pixelsPerSecond=zoom;a.horizontal=scroll;const auto x=lane.xAt(source.tick);if(x>=Arrangement::left)check(lane.markersAt(x).size()==6,"marker zoom/scroll hit test keeps ties");}
    a.pixelsPerSecond=120;a.horizontal=0;lane.select(source.id);lane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));check(d.project()->markers.size()==5,"Backspace deletes selected marker only");check(d.app.undo()&&stored(source.id)==edited,"marker delete Undo restores order");d.refresh();
    lane.mouseDoubleClick(mouse({lane.xAt(5*mrs::ppq),12},juce::ModifierKeys::leftButtonModifier));save("Navigation",5*mrs::ppq,5);check(d.project()->markers.size()==7,"empty marker double click creates via form");
    lane.select(source.id);lane.mouseDown(mouse(point,juce::ModifierKeys::rightButtonModifier));check(lane.paletteEditor!=nullptr,"marker right click palette");
    referencePreview(*lane.paletteEditor->getTopLevelComponent(),"marker-menu-upd2");bool paletteClicked=false;for(auto* child:lane.paletteEditor->getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child))if(button->getName()=="Teal"){button->onClick();paletteClicked=true;break;}pump();
    check(paletteClicked&&stored(source.id).color==0x287B89u,"marker color square commits");check(d.app.undo()&&stored(source.id)==edited&&d.app.redo()&&stored(source.id).color==0x287B89u,"marker color Undo/Redo");
    d.message.clear();d.refresh();for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-marker-track-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();
        check(stream&&stream->setPosition(0)&&stream->truncate().wasOk()&&juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream),"marker preview export");}
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("mrs-markers-"+juce::Uuid().toString());folder.createDirectory();const auto file=folder.getChildFile("Markers.mrsproject");const auto expected=d.project()->markers;
    d.app.save_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.app.open_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.refresh(true);
    check(d.project()->markers==expected&&!lane.selected,"marker Save/Open and transient selection reset");
    lane.edit(expected.front(),expected.front().tick);d.app.new_project();d.refresh(true);save("Other project",0,0);check(d.project()->markers.empty()&&!d.message.isEmpty(),"replacement project rejects old marker form");
    d.removeFromDesktop();check(folder.getParentDirectory()==juce::File::getSpecialLocation(juce::File::tempDirectory)&&folder.getFileName().startsWith("mrs-markers-"),"marker cleanup scope");folder.deleteRecursively();
}
void musicalContextSmoke(bool checkArrangeGeometry){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    struct Clock final:mrs::audio::IAudioDevice{
        std::vector<mrs::audio::DeviceInfo> enumerate()override{return {{0,"Context fixture",{}, {"L","R"},16,8192,128,1}};}
        void control_panel(int)override{}void open(const mrs::audio::DeviceConfig&,std::shared_ptr<mrs::audio::AudioEngine>)override{}
        void start()override{}void stop()override{}void close()noexcept override{}mrs::audio::DeviceStatus status()override{return {mrs::audio::DevicePhase::running,48000};}
    };
    Desktop d(true);d.app.new_project();const auto upper=d.app.add_instrument_track("Upper");const auto lower=d.app.add_instrument_track("Lower");d.app.create_midi_clip(upper,0,8*mrs::ppq);d.app.create_midi_clip(lower,0,8*mrs::ppq);
    auto p=*d.project();p.chords={{{"ctx-a"},"Am",0,4*mrs::ppq},{{"ctx-b"},"C/G",5*mrs::ppq,8*mrs::ppq}};
    p.time.tempos={{0,120.},{4*mrs::ppq,90.}};
    p.time.meters={{1,4,4},{2,3,4}};
    p.sections={{{"ctx-intro"},"Вступление",0,4*mrs::ppq,0x4056d6},{{"ctx-verse"},"Verse",5*mrs::ppq,8*mrs::ppq,0x7050a0}};
    p.markers={{{"ctx-first"},"First",4*mrs::ppq,mrs::MarkerKind::cue},{{"ctx-tie"},"Последний",4*mrs::ppq,mrs::MarkerKind::action},{{"ctx-last"},"End",8*mrs::ppq,mrs::MarkerKind::navigation}};
    d.app.services().projects->execute(mrs::SetMusicalData{p.time,p.chords,p.sections,p.markers});
    d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);d.setSize(1200,700);d.setVisible(true);
    const mrs::Timeline clock(p.time,p.sample_rate);std::array<float,256> output{};
    auto acknowledge=[&]{d.app.engine()->process(nullptr,output.data(),128);d.app.poll();d.refresh();};
    check(d.projectKeyButton.isVisible()&&d.projectKeyButton.getText()=="Unset"&&
          d.tempoReadout.getText()=="120 BPM"&&d.meterReadout.getText()=="4/4","footer musical fields initially visible");
    d.app.set_project_key(mrs::ProjectKey{9,mrs::ProjectMode::minor});d.refresh();
    check(d.projectKeyButton.getText()=="Am","footer project key follows command");
    d.app.undo();d.refresh();check(d.projectKeyButton.getText()=="Unset","footer key Undo");
    d.app.redo();d.refresh();check(d.projectKeyButton.getText()=="Am","footer key Redo");
    const auto initialKeys=d.project()->keys;
    auto keys=initialKeys;keys.push_back({2,mrs::ProjectKey{2,mrs::ProjectMode::minor}});
    d.app.set_keys(initialKeys,keys);d.refresh();
    check(d.arrangement->keys->isVisible(),"Key lane visible");
    const auto headerHeight=d.arrangement->headerHeight();
    d.arrangement->setLaneVisible(5,false);
    check(!d.arrangement->keys->isVisible()&&d.arrangement->headerHeight()==headerHeight-32,"hidden key lane releases height");
    d.arrangement->setLaneVisible(5,true);
    check(d.arrangement->keys->isVisible()&&d.project()->keys==keys,"key visibility does not edit map");
    auto& keyLane=*d.arrangement->keys;
    const auto keyPosition=[&](std::int64_t bar){
        return juce::Point<float>{static_cast<float>(Arrangement::left+clock.to_samples(clock.to_ticks({bar,1,0}))/
            static_cast<double>(p.sample_rate)*d.arrangement->pixelsPerSecond-d.arrangement->horizontal+8),12.f};
    };
    const auto keyMouse=[&](juce::Point<float> point,int mods){
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),
            1,0,0,0,0,&keyLane,&keyLane,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);
    };
    keyLane.mouseDown(keyMouse(keyPosition(2),juce::ModifierKeys::leftButtonModifier));
    keyLane.mouseDrag(keyMouse(keyPosition(3),juce::ModifierKeys::leftButtonModifier));
    keyLane.mouseUp(keyMouse(keyPosition(3),0));
    check(d.project()->keys.back().bar==3,"key marker drag snaps to bar");
    d.app.undo();d.refresh();check(d.project()->keys==keys,"key marker move Undo");
    keyLane.mouseDown(keyMouse(keyPosition(2),juce::ModifierKeys::leftButtonModifier));
    keyLane.mouseUp(keyMouse(keyPosition(2),0));
    keyLane.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey));
    check(d.project()->keys==initialKeys,"key marker delete");
    d.app.undo();d.refresh();check(d.project()->keys==keys,"key marker delete Undo");
    check(d.projectKeyButton.getX()>d.countButton.getRight()&&d.tempoReadout.getX()==d.projectKeyButton.getRight()+4&&
          d.meterReadout.getX()==d.tempoReadout.getRight()+4&&d.meterReadout.getRight()<d.editButton.getX(),"compact fields follow transport");
    auto& chordList=d.arrangement->chords->navigation();
    auto& sectionList=d.arrangement->sections->navigation();
    auto& markerList=d.arrangement->markers->navigation();
    auto& tempoList=d.arrangement->tempos->navigation();
    check(chordList.getText()==juce::String::fromUTF8("Am  →  C/G")&&
        sectionList.getText().contains(juce::String::fromUTF8("Вступление"))&&
        markerList.getText().contains("First")&&
        tempoList.getText()==juce::String::fromUTF8("120  →  90 BPM"),
        "transport context shown inside all four lane dropdowns");
    check(chordList.getX()==sectionList.getX()&&sectionList.getX()==markerList.getX()&&
        markerList.getBounds().withY(chordList.getY())==chordList.getBounds()&&
        tempoList.getBounds().withY(chordList.getY())==chordList.getBounds(),"lane dropdowns aligned");
    chordList.setSelectedId(2,juce::sendNotificationSync);acknowledge();
    check(d.displayedMusical.tick==5*mrs::ppq&&chordList.getText()=="C/G",
        "chord dropdown seeks and displays acknowledged chord");
    markerList.setSelectedId(3,juce::sendNotificationSync);acknowledge();
    check(d.displayedMusical.tick==8*mrs::ppq&&markerList.getText()=="End","marker dropdown seeks");
    sectionList.setSelectedId(2,juce::sendNotificationSync);acknowledge();
    check(d.displayedMusical.tick==5*mrs::ppq&&sectionList.getText()=="Verse","section dropdown seeks");
    tempoList.setSelectedId(2,juce::sendNotificationSync);acknowledge();
    check(d.displayedMusical.tick==4*mrs::ppq&&tempoList.getText()=="90 BPM","tempo dropdown seeks");
    check(d.tempoReadout.getText()=="90 BPM"&&d.meterReadout.getText()=="3/4"&&d.projectKeyButton.getText()=="Dm","footer follows acknowledged tempo, meter and key");
    auto editFooter=[&](auto& field,auto& lane,const char* label,const char* value){
        field.showPopup();
        auto* form=lane.popupEditor();check(form!=nullptr,"footer opens point editor");
        juce::TextEditor* input=nullptr;juce::TextButton* apply=nullptr;
        for(auto* child:form->getChildren()){
            if(auto* text=dynamic_cast<juce::TextEditor*>(child);text){
                if(text->getName()==label)input=text;
                if(text->getName()=="Position"||text->getName()=="Bar")check(text->isReadOnly(),"footer point position locked");
            }
            if(auto* button=dynamic_cast<juce::TextButton*>(child);button&&button->getButtonText()=="Apply")apply=button;
        }
        check(input&&apply,"footer editor has value and apply");input->setText(value,false);apply->onClick();
        for(int n=0;n<10;++n){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}d.refresh();
    };
    editFooter(d.tempoReadout,*d.arrangement->tempos,"BPM","100");
    check(d.project()->time.tempos[0].bpm==120&&d.project()->time.tempos[1].bpm==100,"footer edits active tempo only");
    d.app.undo();acknowledge();
    editFooter(d.meterReadout,*d.arrangement->meters,"Numerator","5");
    check(d.project()->time.meters[0].numerator==4&&d.project()->time.meters[1].numerator==5,"footer edits active meter only");
    d.app.undo();acknowledge();
    chordList.setSelectedId(1,juce::sendNotificationSync);acknowledge();
    check(d.displayedMusical.tick==0,"chord dropdown can return to the first event");
    const auto before=d.displayedMusical;d.app.seek(clock.to_samples(4*mrs::ppq));d.refresh();
    check(d.displayedMusical==before,"context queued seek is not optimistic");acknowledge();
    check(!d.displayedMusical.current_chord&&!d.displayedMusical.current_section&&d.displayedMusical.next_chord->symbol=="C/G","context exact ends and gap");
    check(!d.displayedMusical.harmony,"seek into gap clears harmony");
    check(d.visualSample()==static_cast<double>(d.displayedMusical.transport.sample),"visual head resets interpolation at musical boundary");
    check(d.displayedMusical.current_marker->id==mrs::Id{"ctx-tie"}&&d.displayedMusical.next_marker->id==mrs::Id{"ctx-last"},"context tied marker order");
    {mrs::audio::AudioEngineTestAccess::Busy busy(*d.app.engine());d.refresh();check(d.displayedMusical.tick==4*mrs::ppq,"context busy retains acknowledged position");}
    d.app.seek(clock.to_samples(5*mrs::ppq));acknowledge();check(d.arrangement->chords->currentChord()==mrs::Id{"ctx-b"},"lane uses same context snapshot");
    check(d.displayedMusical.harmony && d.displayedMusical.harmony->bass==7,"seek restores slash bass");
    const auto current=*d.displayedMusical.current_chord;auto edited=current;edited.symbol="Доминанта";const auto generation=d.app.insert_generation();
    d.app.update_chord(current,edited);d.refresh();check(chordList.getText().contains(juce::String::fromUTF8("Доминанта")),"context edit refresh");
    d.app.undo();d.refresh();check(d.displayedMusical.current_chord->symbol=="C/G","context Undo");d.app.redo();d.refresh();
    check(d.app.insert_generation()==generation,"context has no DSP rebuild");
    d.app.musical().loop_section({"ctx-verse"});d.app.seek(clock.to_samples(8*mrs::ppq)-64);d.app.play();acknowledge();
    check(d.displayedMusical.current_section->id==mrs::Id{"ctx-verse"}&&d.displayedMusical.tick>=5*mrs::ppq&&d.displayedMusical.tick<8*mrs::ppq,"context loop wrap");
    check(!d.displayedMusical.harmony,"loop returns to unrecognized label without stale harmony");
    d.app.stop();acknowledge();d.app.musical().clear_loop();acknowledge();
    const auto file=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-context",".mrsproject",false);
    d.app.save_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.app.new_project();d.refresh(true);check(!d.displayedMusical.current_chord&&!d.displayedMusical.next_marker,"replacement clears context");
    d.app.open_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));d.app.connect(std::make_unique<Clock>(),{0,48000,128,{}, {0,1}});d.refresh(true);check(d.displayedMusical.current_chord->symbol=="Am"&&d.project()->keys==keys,"Open context and key map restored");file.deleteFile();
    d.app.seek(clock.to_samples(8*mrs::ppq));acknowledge();check(!d.displayedMusical.current_chord&&!d.displayedMusical.next_chord&&!d.displayedMusical.current_section&&!d.displayedMusical.next_section&&!d.displayedMusical.next_marker,"end context clears fields");
    if(checkArrangeGeometry){
        mrs::Clip top,bottom;top.track=d.project()->tracks[0].id;bottom.track=d.project()->tracks[1].id;top.length=bottom.length=48000;
        for(const int height:{40,56,128,200}){d.arrangement->trackHeight=height;d.arrangement->vertical=17;const auto a=d.arrangement->clipRect(top),b=d.arrangement->clipRect(bottom);check(b.getY()-a.getBottom()==2.f,"adjacent clip gap exactly two logical pixels, matching Mixer");}
        for(auto* child:d.getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child))check(button->getButtonText()!="Arrange"&&button->getButtonText()!="Audio settings","obsolete toolbar buttons removed");
    }
    d.arrangement->trackHeight=128;d.arrangement->vertical=0;d.app.seek(clock.to_samples(5*mrs::ppq));acknowledge();
    for(auto* child:d.arrangement->getChildren())if(auto* line=dynamic_cast<PlayheadLine*>(child))line->update();
    for(const float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(scale==1.f?"juce-context-100-preview.png":"juce-context-150-preview.png").createOutputStream();check(stream!=nullptr,"context preview stream");stream->setPosition(0);stream->truncate();juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream);}
}
void backlog150Smoke(){
    const auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};Desktop d(true);d.app.new_project();const auto track=d.app.add_instrument_track("0.4 MIDI");const auto first=d.app.create_midi_clip(track,0,4*mrs::ppq),second=d.app.create_midi_clip(track,0,4*mrs::ppq);d.refresh(true);d.setSize(1400,850);d.setVisible(true);d.snap=false;auto& a=*d.arrangement;a.pixelsPerSecond=120.;
    auto mouse=[&](juce::Point<float> point,int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(mods),1,0,0,0,0,&a,&a,juce::Time::getCurrentTime(),point,juce::Time::getCurrentTime(),1,true);};
    const auto before=*d.project();d.selectedClip=second;d.selectedClips={first.value,second.value};const auto r=a.clipRect(before.clips.back());const juce::Point<float> edge{r.getRight()-2,r.getCentreY()};a.mouseDown(mouse(edge,juce::ModifierKeys::leftButtonModifier));a.mouseDrag(mouse(edge.translated(-24,0),juce::ModifierKeys::leftButtonModifier));check(*d.project()==before,"group length gesture is preview only");a.mouseUp(mouse(edge.translated(-24,0),0));check(d.project()->clips[0].midi->length==d.project()->clips[1].midi->length&&d.project()->clips[0].midi->length<4*mrs::ppq,"group length edits both MIDI clips");d.action(10);check(*d.project()==before,"group length one Undo");
    d.selectedClips.clear();d.selectedClip.reset();check(d.keyPressed(juce::KeyPress('3'))&&d.knifeMode,"3 selects knife");a.mouseDown(mouse({r.getX()+r.getWidth()*.5f,r.getCentreY()},juce::ModifierKeys::leftButtonModifier));check(d.project()->clips.size()==3&&d.message.isEmpty(),"knife splits clicked MIDI clip");check(d.keyPressed(juce::KeyPress('1'))&&!d.knifeMode,"1 restores pointer");d.action(10);check(*d.project()==before,"knife Undo exact");
    auto color=std::make_shared<std::uint32_t>(0);MenuColourPalette palette(d.theme,0,color,true);int w{},h{};palette.getIdealSize(w,h);palette.setSize(w,h);check(palette.getNumChildComponents()==14,"clip palette has twice marker colors");referencePreview(palette,"backlog150-clip-palette");
    ViewSettings settings;settings.sectionTemplates={{"Припев",0xF15E62}};check(ViewSettings::decode(settings.encode()).sectionTemplates==settings.sectionTemplates,"section template settings round trip");
    auto section=d.app.add_section("Verse",0,4*mrs::ppq,0x4056D6);d.refresh();const auto original=*d.project();a.sections->edit(d.project()->sections.front());auto* form=a.sections->popupEditor();check(form!=nullptr,"section template popup");
    for(auto* child:form->getChildren())if(auto* input=dynamic_cast<juce::TextEditor*>(child)){if(input->getName()=="Name")input->setText("Template150");if(input->getName()=="RGB")input->setText("F15E62");}
    for(auto* child:form->getChildren())if(auto* button=dynamic_cast<juce::TextButton*>(child))if(button->getName()=="Save section template")button->onClick();
    check(d.view.sectionTemplates.size()==1&&d.view.sectionTemplates.front().name=="Template150"&&*d.project()==original,"saving template changes settings only");
    for(auto* child:form->getChildren())if(auto* input=dynamic_cast<juce::TextEditor*>(child))if(input->getName()=="Name")input->setText("Temporary");
    auto* custom=sectionButton(*form,"Template: Template150");check(custom!=nullptr,"saved custom template is immediately available");
    referencePreview(*form->getTopLevelComponent(),"backlog150-section-template");custom->onClick();pumpSectionMenu();
    check(d.project()->sections.front().id==section&&d.project()->sections.front().name=="Template150"&&d.project()->sections.front().color==0xF15E62u&&d.project()->sections.front().start==original.sections.front().start&&d.project()->sections.front().end==original.sections.front().end,"saved template applies directly to existing section");
    check(d.app.undo()&&*d.project()==original,"custom template edit has one Undo");d.refresh();
    d.app.set_clip_colors({first,second},0x23C9CF);d.refresh();referencePreview(d,"backlog150-main");
}
void j3Smoke(Desktop& d){
    backlog150Smoke();
    musicalContextSmoke(true);
    markerTrackSmoke();
    chordTrackSmoke();
    controllerScrollSmoke();
    noteEditorLayoutSmoke();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    pitchEditorSmoke();
#endif
    trackRenameSmoke();
    mixerSendsSmoke();
    {
        const auto original=d.getBounds();
        auto button=[&](juce::String text)->juce::TextButton*{for(auto* child:d.getChildren())if(auto* b=dynamic_cast<juce::TextButton*>(child);b&&b->getButtonText()==text)return b;throw std::runtime_error("footer control missing");};
        const auto play=button("Play"),brows=button("BROWS"),loop=button("Loop section"),edit=button("Edit");
        for(int width:{1200,1400,1920}){d.setSize(width,800);d.resized();
            if(play->getBottom()!=d.getHeight()-4||brows->getBottom()!=d.getHeight()-4||
                d.latencyReadout.getX()!=d.audioCpuBar.getRight()+6||
                d.latencyReadout.getBounds().intersects(play->getBounds())||loop->getRight()>edit->getX())throw std::runtime_error("compact footer geometry/overlap");
            if(d.master&&d.app.workspace()==mrs::desktop::Workspace::mix&&d.master->getBottom()!=d.mixArea.getBottom())throw std::runtime_error("mixer reaches bottom of dock without gap");
            for(float scale:{1.f,1.5f}){auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-footer-"+juce::String(width)+"-"+juce::String(static_cast<int>(scale*100))+"-preview.png").createOutputStream();if(!stream||!juce::PNGImageFormat().writeImageToStream(d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{}),*stream))throw std::runtime_error("footer preview");}
        }
        if(!d.footerStatus().contains("PDC"))throw std::runtime_error("footer diagnostics retained");
        d.setBounds(original);d.resized();
    }
    externalMidiSmoke();
    clipCopySmoke();
    stateBusySmoke();
    projectHomeSmoke();
    upd14Smoke();
    navigation86Smoke();
    midiImport149Smoke();
    section81Smoke();arranger80Smoke();unifiedLaneUpd2Smoke();
    tempo83Smoke();meter84Smoke();
    auto check=[](bool ok,const char* text){if(!ok)throw std::runtime_error(text);};
    const auto fileMenu=d.getMenuForIndex(0,"File");bool diagnosticEntry=false;juce::PopupMenu::MenuItemIterator menuItems(fileMenu);
    while(menuItems.next())if(menuItems.getItem().itemID==7)diagnosticEntry=menuItems.getItem().isEnabled&&menuItems.getItem().text=="Open diagnostics folder";
    check(diagnosticEntry,"File diagnostics entry");
    if(!mrs::diagnostics::folder().empty()){const auto revision=d.app.services().projects->state().revision;d.action(7);check(d.message.isEmpty()&&d.app.services().projects->state().revision==revision,"diagnostics action is not a project edit");mrs::diagnostics::event("gui_diagnostics_menu_smoke");}
    mrs::audio::DeviceStatus performance{mrs::audio::DevicePhase::running,48000,2.7,5.4,.5,{}};d.cpuMeasured=false;
    d.updatePerformance(performance,true);check(d.cpuReadout.getText()=="CPU 50.0%"&&d.audioCpu==.5&&d.latencyReadout.getText()=="Latency I 2.70 / O 5.40 ms","driver load and latency readouts");
    performance.cpu_load=1.25;d.cpuUpdateMs-=100;d.updatePerformance(performance,true);check(d.displayedCpu>.5&&d.displayedCpu<1.25,"CPU display smooths jumps");d.cpuMeasured=false;d.updatePerformance(performance,true);check(d.cpuReadout.getText()=="CPU 125.0%"&&d.audioCpu==1.,"overload readout exceeds 100 while bar saturates");
    d.updatePerformance(performance,false);check(d.cpuReadout.getText()=="CPU --%"&&d.latencyReadout.getText().contains("--")&&d.audioCpu==0,"offline clock does not claim measured hardware CPU or latency");
    j3AudioSmoke(d);profilingSmoke(d);
    auto dividerEvent=[&](juce::Point<float> point){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&d.browserDivider,&d.browserDivider,juce::Time::getCurrentTime(),{4,20},juce::Time::getCurrentTime(),1,true);};
    d.mouseDown(dividerEvent({4,20}));d.mouseDrag(dividerEvent({-336,20}));d.mouseUp(dividerEvent({4,20}));check(d.browserWidth==604,"browser divider drag uses local coordinates");
    d.resizeBrowser(600);check(d.browserWidth==600&&d.browserDivider.getBounds().getRight()==d.browser->getX(),"browser widens with usable divider");
    d.resizeBrowser(2000);check(d.browserWidth<=700&&d.arrangeArea.getWidth()>=680,"browser maximum keeps arrangement usable");d.resizeBrowser(260);
    const auto mixerSetting=d.view.mixerHeight;d.resizeMixer(260);const auto mixerBefore=d.mixArea.getHeight();const auto fixedFader=d.master->gain.getHeight();
    auto mixerEvent=[&](juce::Point<float> point){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,&d.mixerDivider,&d.mixerDivider,juce::Time::getCurrentTime(),{30,2},juce::Time::getCurrentTime(),1,true);};
    d.mouseDown(mixerEvent({30,2}));d.mouseDrag(mixerEvent({30,-48}));d.mouseUp(mixerEvent({30,2}));
    check(d.mixArea.getHeight()>mixerBefore&&d.arrangeArea.getHeight()>=140&&d.master->gain.getHeight()==fixedFader,"mixer divider freely grows insert area without stretching faders");d.resizeMixer(mixerSetting);

    d.grabKeyboardFocus();d.setWorkspace(mrs::desktop::Workspace::arrange);check(d.keyPressed(juce::KeyPress(juce::KeyPress::F3Key))&&d.app.workspace()==mrs::desktop::Workspace::mix,"F3 opens mixer");check(d.keyPressed(juce::KeyPress(juce::KeyPress::F3Key))&&d.app.workspace()==mrs::desktop::Workspace::arrange,"F3 closes mixer");const bool browserBeforeKey=d.sidebar;check(d.keyPressed(juce::KeyPress(juce::KeyPress::F5Key))&&d.sidebar!=browserBeforeKey,"F5 toggles browser");d.keyPressed(juce::KeyPress(juce::KeyPress::F5Key));d.selectedClip=d.project()->clips.front().id;check(d.keyPressed(juce::KeyPress(juce::KeyPress::F2Key))&&d.clipEditorOpen(),"F2 opens selected editor");d.grabKeyboardFocus();check(d.keyPressed(juce::KeyPress(juce::KeyPress::F2Key))&&!d.clipEditorOpen(),"F2 closes editor");d.setWorkspace(mrs::desktop::Workspace::mix);
    auto oldCatalog=d.catalog;d.catalog={{"a.vst3","00000000000000000000000000000001","A","Vendor A","1"},{"b.vst3","00000000000000000000000000000002","B","Vendor A","1"},{"c.vst3","00000000000000000000000000000003","C","Vendor B","1"}};
    auto vendorMenu=d.pluginMenu();check(vendorMenu.getNumItems()==2,"insert menu grouped by vendor");d.browser->rebuild();
    {auto stream=juce::File::getCurrentWorkingDirectory().getChildFile("juce-vendors-preview.png").createOutputStream();juce::PNGImageFormat format;if(stream){stream->setPosition(0);stream->truncate();format.writeImageToStream(d.browser->createComponentSnapshot(d.browser->getLocalBounds(),true,1.f,juce::SoftwareImageType{}),*stream);}}
    d.catalog=oldCatalog;d.browser->rebuild();
    for(const auto& track:d.project()->tracks)for(const auto& fx:track.inserts){
        if(fx.kind!=mrs::InsertKind::channel_eq&&fx.kind!=mrs::InsertKind::vst3)continue;
        auto captured=d.app.capture_insert(track.id,fx.id);auto text=encodePreset(captured);auto loaded=decodePreset(text,fx);
        check(loaded.id==fx.id&&loaded.component_state==captured.component_state&&loaded.bands==captured.bands,"native/VST preset state roundtrip");
        auto another=fx;another.id=mrs::new_id();another.bypass=!fx.bypass;auto remapped=decodePreset(text,another);
        check(remapped.id==another.id&&remapped.bypass==another.bypass,"preset slot identity and bypass preserved");
        if(fx.kind==mrs::InsertKind::vst3){another.class_id="00000000000000000000000000000000";bool rejected=false;try{decodePreset(text,another);}catch(...){rejected=true;}check(rejected,"wrong plugin preset rejected");}
    }
    {
        auto temp=juce::File::getSpecialLocation(juce::File::tempDirectory);auto folder=temp.getNonexistentChildFile("mrs-preset-library","",false);
        mrs::NativeInsert effect;effect.id=mrs::new_id();effect.kind=mrs::InsertKind::gain;effect.gain=.25f;
        auto pluginFolder=presetFolder(effect,folder);check(pluginFolder.createDirectory().wasOk(),"preset library folder created");
        publishSettings(pluginFolder.getChildFile("Clean.mrspreset"),encodePreset(effect));
        auto files=presetFiles(effect,folder);check(files.size()==1&&decodePreset(files[0].loadFileAsString(),effect).gain==.25f,"saved preset discoverable and reloadable");
        auto nested=presetChild(pluginFolder,"Keys/Warm/Clean",true);check(nested.getParentDirectory().createDirectory().wasOk(),"nested preset folder created");
        auto alternative=effect;alternative.gain=.75f;publishSettings(nested,encodePreset(alternative));
        auto empty=presetChild(pluginFolder,"Empty",false);check(empty.createDirectory().wasOk(),"empty preset folder created");
        files=presetFiles(effect,folder);check(files.size()==2,"root and nested preset files discovered");
        check(presetLabel(nested,pluginFolder)=="Keys/Warm/Clean","relative nested preset label");
        auto menu=presetMenu(files,pluginFolder,"Keys/Warm/Clean");int leaves=0,ticked=0;for(juce::PopupMenu::MenuItemIterator it(menu,true);it.next();){auto& item=it.getItem();if(item.itemID>0&&item.isEnabled){++leaves;check(item.text=="Clean","duplicate basenames remain separate leaves");if(item.isTicked){++ticked;check(files[item.itemID-1]==nested,"nested selected menu maps to exact file");}}}check(leaves==2&&ticked==1,"folder menu exact mapping and current checkmark");
        {
            PresetMenuTheme popupTheme;menu.setLookAndFeel(&popupTheme);
            if(!d.getPeer())d.addToDesktop(0);d.setVisible(true);const auto countBefore=d.getNumChildComponents();
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&d).withParentComponent(&d).withMinimumWidth(280).withStandardItemHeight(22).withMaximumNumColumns(1),[](int){});
            auto pumpMenu=[](){for(int pass=0;pass<10;++pass){MSG msg{};int limit=0;while(limit++<200&&PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
            check(d.getNumChildComponents()>countBefore,"preset popup renders");
            auto* popup=d.getChildComponent(d.getNumChildComponents()-1);check(popup&&popup->getWidth()>=280&&popup->getWidth()<380,"compact preset popup width");
            for(float previewScale:{1.f,1.5f}){auto output=juce::File::getCurrentWorkingDirectory().getChildFile(previewScale==1.f?"juce-preset-menu-100-preview.png":"juce-preset-menu-150-preview.png").createOutputStream();if(output){output->setPosition(0);output->truncate();juce::PNGImageFormat format;format.writeImageToStream(popup->createComponentSnapshot(popup->getLocalBounds(),true,previewScale,juce::SoftwareImageType{}),*output);}}
            juce::PopupMenu::dismissAllActiveMenus();pumpMenu();
        }
        for(const auto& bad:{"../escape","C:/escape","/escape","A//B","A/../B","CON","LPT1","A/Bad."}){bool rejected=false;try{presetChild(pluginFolder,bad,true);}catch(...){rejected=true;}check(rejected,"unsafe preset path rejected");}
        check(presetChild(pluginFolder,"Clean.1",true).getFileName()=="Clean.1.mrspreset","dots in preset names retained");
        d.closeEditors();auto target=d.project()->tracks.front().id;auto chain=d.chain(target);auto namedEffect=effect;namedEffect.id=mrs::new_id();chain.push_back(namedEffect);d.app.set_inserts(target,chain);
        const auto generation=d.app.insert_generation();d.app.name_insert_preset(target,namedEffect.id,"Keys/Warm/Clean");
        check(d.app.insert_generation()==generation&&d.chain(target).back().preset_name=="Keys/Warm/Clean","preset naming is metadata only");
        check(mrs::deserialize(mrs::serialize(*d.project())).tracks.front().inserts.back().preset_name=="Keys/Warm/Clean","preset label project restore");
        d.app.undo();check(d.chain(target).back().preset_name.empty(),"preset name Undo");d.app.redo();check(d.chain(target).back().preset_name=="Keys/Warm/Clean","preset name Redo");
        presetSelectorSmoke(d,target,namedEffect.id,pluginFolder);
        d.openInsert(target,namedEffect.id);auto* selector=dynamic_cast<juce::ComboBox*>(d.windows.back()->getContentComponent()->findChildWithID("preset-library"));check(selector&&selector->getText()=="Keys/Warm/Clean","reopened editor displays durable preset name");d.closeEditors();chain.pop_back();d.app.set_inserts(target,chain);
        auto other=effect;other.kind=mrs::InsertKind::channel_eq;check(presetFiles(other,folder).isEmpty(),"preset library separates processors");
        check(folder.getParentDirectory()==temp&&folder.getFileName().startsWith("mrs-preset-library"),"preset cleanup scope");folder.deleteRecursively();
    }
    d.addToDesktop(0);
    auto* handler=d.mixer.front()->gain.getAccessibilityHandler();check(handler&&handler->getRole()==juce::AccessibilityRole::slider&&!handler->getTitle().isEmpty(),"named accessible fader");
    auto* value=handler->getValueInterface();check(value&&value->getRange().isValid(),"accessible fader range");
    auto history=d.app.services().projects->state().revision;value->setValue(.7);check(d.app.services().projects->state().revision==history+1,"UI Automation fader uses one shared command");d.action(10);
    juce::TextEditor text;d.addChildComponent(text);auto count=d.project()->tracks.size();check(!d.shortcutAllowedFor(&text),"text input blocks global shortcuts");
    juce::Component external;check(!d.shortcutAllowedFor(&external),"editor window blocks arrangement shortcuts");check(d.shortcutAllowedFor(&d.mixer.front()->gain),"mixer allows transport shortcuts");d.removeChildComponent(&text);
    check(!d.keyPressed(juce::KeyPress('R',juce::ModifierKeys::ctrlModifier,0))&&d.project()->tracks.size()==count,"unassigned modified shortcuts ignored");
    ViewSettings settings;settings.sidebar=false;settings.snap=true;settings.browserWidth=440;settings.trackHeight=320;settings.mixerHeight=440;settings.editorHeight=620;settings.pixelsPerSecond=1200;settings.inputs="1,2";settings.controllersOpen=false;settings.editorAttached=true;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    settings.pitchSnapToSemitone=true;
#endif
    auto decoded=ViewSettings::decode(settings.encode());check(!decoded.sidebar&&decoded.snap&&decoded.browserWidth==440&&decoded.trackHeight==320&&decoded.pixelsPerSecond==1200&&decoded.inputs=="1,2"&&!decoded.controllersOpen&&decoded.editorAttached
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        &&decoded.pitchSnapToSemitone
#endif
        ,"view settings roundtrip including MR Pitch semitone snap");
    check(decoded.mixerHeight==440&&decoded.editorHeight==620,"independent editor/mixer height settings roundtrip");
    settings.mixerHeight=1800;check(ViewSettings::decode(settings.encode()).mixerHeight==1800,"tall-window mixer height survives settings reload");
    bool rejected=false;try{ViewSettings::decode("{broken}");}catch(...){rejected=true;}check(rejected,"malformed settings rejected");
    auto file=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-j3-settings",".json",false);
    publishSettings(file,settings.encode());publishSettings(file,settings.encode());check(ViewSettings::decode(file.loadFileAsString()).inputs=="1,2","atomic settings publication");file.deleteFile();
    for(const auto scale:{1.f,1.5f,2.f}){auto image=d.createComponentSnapshot(d.getLocalBounds(),true,scale,juce::SoftwareImageType{});check(image.getWidth()==juce::roundToInt(d.getWidth()*scale)&&image.getHeight()==juce::roundToInt(d.getHeight()*scale),"DPI snapshot dimensions");}
    d.setSize(1200,700);d.sidebar=true;d.browserWidth=450;d.resized();check(d.arrangeArea.getWidth()>250&&d.master->getBounds().getRight()<=d.arrangeArea.getRight(),"minimum layout with widest browser");
    d.browserWidth=260;d.setSize(1400,850);d.resized();d.removeFromDesktop();
}
void thuDiagnostic(const juce::File& file){
    auto project=mrs::persistence::load_project(std::filesystem::path(file.getFullPathName().toWideCharPointer())).project;
    std::vector<mrs::NativeInsert> effects=project.master_inserts;for(const auto& track:project.tracks)effects.insert(effects.end(),track.inserts.begin(),track.inserts.end());
    auto found=std::find_if(effects.begin(),effects.end(),[](const auto& n){return n.kind==mrs::InsertKind::vst3&&n.plugin_name=="TH-U";});if(found==effects.end())throw std::runtime_error("TH-U insert not found in project");
    auto graph=mrs::processing::insert_graph(std::array{*found});auto node=graph.nodes.front();
    auto run=[&](bool activeRestore){auto plugin=mrs::processing::vst3_factory(node);plugin->prepare({project.sample_rate,2,128});
        if(activeRestore){plugin->warm();plugin->restore(node.plugin);}else {plugin->restore(node.plugin);plugin->warm();}
        auto captured=plugin->capture();juce::String result="component bytes="+juce::String(static_cast<int>(captured.component.size()))+" exact="+juce::String(captured.component==node.plugin.component?1:0);
        std::array<float,256> audio{};mrs::processing::MidiBuffer midi;double energy=0;std::vector<float> rendered;rendered.reserve(256*256);
        for(int block=0;block<256;++block){for(int sample=0;sample<128;++sample){const auto time=static_cast<float>(block*128+sample);audio[sample*2]=audio[sample*2+1]=.035f*std::sin(time*.0288f)+.015f*std::sin(time*.087f);}
            plugin->process({audio,128,2,{}, {},midi,block*128,true,120,0});for(auto value:audio){if(!std::isfinite(value))throw std::runtime_error("TH-U non-finite audio");energy+=value*value;rendered.push_back(value);}}
        result+=" RMS="+juce::String(std::sqrt(energy/rendered.size()),9);return std::pair{result,rendered};};
    auto before=run(false),repeatBefore=run(false),after=run(true),repeatAfter=run(true);
    auto difference=[](const auto& left,const auto& right){double error=0,reference=0;for(std::size_t i=0;i<left.second.size();++i){auto diff=left.second[i]-right.second[i];error+=diff*diff;reference+=right.second[i]*right.second[i];}return std::sqrt(error/juce::jmax(1.e-20,reference));};
    auto log="Normal prepare / restore / warm: "+before.first+"\nExplicit restore after warm: "+after.first+"\nRelative audio difference: "+juce::String(difference(before,after),9)+"\nRepeat restore-first difference: "+juce::String(difference(before,repeatBefore),9)+"\nRepeat activate-first difference: "+juce::String(difference(after,repeatAfter),9)+"\n";
    juce::File::getCurrentWorkingDirectory().getChildFile("thu-audio-diagnostic.log").replaceWithText(log);
}
void j2PluginSmoke(Desktop& d,const juce::File& module){
    auto check=[](bool b,const char* text){if(!b)throw std::runtime_error(text);};
    const auto log=juce::File::getCurrentWorkingDirectory().getChildFile("juce-plugin-smoke.log");log.replaceWithText(module.getFullPathName()+"\n");
    auto stage=[&](const char* s){log.appendText(juce::String(s)+"\n");};
    d.app.connect(std::make_unique<ManualDevice>(),{0,48000,128,{}, {0,1}});
    stage("probe");
    d.catalog=mrs::processing::probe_vst3(module.getFullPathName().toStdString());check(!d.catalog.empty(),"external probe");
    d.resetDevice();
    stage("load offline");auto track=d.project()->tracks.front().id;d.addPlugin(track,0);check(d.chain(track).size()==1,"external load");auto slot=d.chain(track).front().id;
    stage("open editor");
    d.openInsert(track,slot);check(!d.windows.empty()&&static_cast<bool>(d.windows.back()->getProperties()["mrs-native-editor"]),"external native editor");
    stage("reuse and close editor");const auto count=d.windows.size();d.openInsert(track,slot);check(d.windows.size()==count,"external editor reuse");
    auto pump=[] {const auto until=juce::Time::getMillisecondCounter()+80;while(juce::Time::getMillisecondCounter()<until){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}juce::Thread::sleep(1);}};
    pump();check(d.windows.back()->isVisible()&&static_cast<bool>(d.windows.back()->getProperties()["mrs-native-editor"]),"external editor survives offline UI timer");
    d.closeEditors();
    std::array<float,256> audio{};d.app.play();for(int i=0;i<4;++i){d.app.engine()->process(nullptr,audio.data(),128);d.app.poll();}d.app.stop();d.app.engine()->process(nullptr,audio.data(),128);d.app.poll();
    check(std::all_of(audio.begin(),audio.end(),[](float v){return std::isfinite(v);}),"external finite process");
    stage("capture project");const auto temp=juce::File::getSpecialLocation(juce::File::tempDirectory);auto folder=temp.getNonexistentChildFile("mrs-juce-plugin","",false);folder.createDirectory();d.saveFile(folder.getChildFile("plugin.mrsproject"));
    const auto saved=mrs::persistence::load_project(d.app.path()).project;check(!saved.tracks.front().inserts.front().component_state.empty(),"opaque component capture");
    pump();stage("reopen project");d.openFile(juce::File(d.app.path().wstring().c_str()));check(d.project()->tracks.front().inserts.front().component_state==saved.tracks.front().inserts.front().component_state,"opaque component reopen");
    stage("reopen editor");
    d.openInsert(track,slot);check(static_cast<bool>(d.windows.back()->getProperties()["mrs-native-editor"]),"external reopened editor offline");pump();check(d.windows.back()->isVisible(),"external reopened editor remains visible");d.closeEditors();
    check(folder.getParentDirectory()==temp&&folder.getFileName().startsWith("mrs-juce-plugin"),"external cleanup scope");folder.deleteRecursively();
    stage("passed");
}
}
