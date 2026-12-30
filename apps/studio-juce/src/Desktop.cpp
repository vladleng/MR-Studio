#include <thread>
#if defined(MRS_PROJECT_IMPORT_UI)
#include <juce_audio_formats/juce_audio_formats.h>
#endif
#include "MusicalGrid.h"
#include "MusicalDuplicate.h"
#include "MeterTrack.h"
#include "KeyTrack.h"
#include "Desktop.h"
#include "ClipPluginAutomationPanel.h"
#include "AutomationSweep.h"
#include "ArticulationEditor.h"
#include "ExportAudio.h"
#include "MidiAutomationNames.h"
#include <mrs/recording.hpp>
#if defined(MRS_DRUM_MAP_UI)
#include "DrumMapEditor.h"
#endif
#if defined(MRS_TRANSCRIPTION_UI)
#include "TranscriptionView.h"
#endif
#if defined(MRS_SEPARATION_UI)
#include "SeparationModelsView.h"
#include "SeparationView.h"
#endif
#include "LibraryFoundationPanel.h"
#include "GrooveBrowser.h"
#include <MRTrackHeaderAssets.h>
#include "ChannelBackgrounds.h"
#include "MRControlBinding.h"
#include "ChordTrack.h"
#include "SectionTrack.h"
#include "TempoTrack.h"
#include "MarkerTrack.h"
#ifdef MRS_VIDEO
#include "VideoLane.h"
#endif
#include "MusicalLaneControls.h"
#include "ProjectHome.h"
#include "LiveWorkspace.h"
#include "LiveLayout.h"
#include "LiveMedia.h"
#include "LiveLaunch.h"
#include "WaveformView.h"
#include <fstream>
#include <charconv>
#include <cmath>
#include <sstream>

namespace ui {
namespace {
constexpr int arrangeTop=70;
constexpr int mixerNameExtra=18;
const ChannelBackgrounds& studioBackgrounds(){
    static const auto colors=ChannelBackgrounds::bundled().value_or(ChannelBackgrounds{});
    return colors;
}
class StudioAlertWindow : public juce::AlertWindow {
public:
    StudioAlertWindow(Desktop& owner,const juce::String& title,const juce::String& message,juce::MessageBoxIconType icon)
        :juce::AlertWindow(title,message,icon,&owner),dialogTheme(!owner.standaloneLive){
        if(!owner.standaloneLive){
            setLookAndFeel(&dialogTheme);
        }else if(owner.assetSkin()){
            auto tokens=DesignTokens::target();tokens.colours[static_cast<std::size_t>(ColourRole::raised)]=ConceptSkin::channelButton;
            dialogTheme.applyPreview(tokens);
            dialogTheme.setColour(juce::AlertWindow::backgroundColourId,tokens.colour(ColourRole::window));
            dialogTheme.setColour(juce::AlertWindow::textColourId,tokens.colour(ColourRole::text));
            dialogTheme.setColour(juce::AlertWindow::outlineColourId,tokens.colour(ColourRole::border));
            dialogTheme.setColour(juce::TextEditor::focusedOutlineColourId,tokens.colour(ColourRole::focus));
            setLookAndFeel(&dialogTheme);
        }
    }
    ~StudioAlertWindow() override {setLookAndFeel(nullptr);}
private:
    Theme dialogTheme;
};
// Own the scoped theme for the entire progress-window lifetime, including cancel.
class StudioFreezeProgressWindow : public juce::ThreadWithProgressWindow {
public:
    StudioFreezeProgressWindow(Desktop& owner,const juce::String& title)
        :juce::ThreadWithProgressWindow(title,true,true),dialogTheme(!owner.standaloneLive){
        if(!owner.standaloneLive)if(auto* alert=getAlertWindow()){
            alert->setLookAndFeel(&dialogTheme);
            for(auto* child:alert->getChildren())if(auto* bar=dynamic_cast<juce::ProgressBar*>(child))configureStudioProgressBar(*bar);
        }
    }
    ~StudioFreezeProgressWindow() override{if(auto* alert=getAlertWindow())alert->setLookAndFeel(nullptr);}
private:Theme dialogTheme;
};
juce::String label(const std::string& s){return juce::String::fromUTF8(s.c_str());}
#if defined(MRS_PROJECT_IMPORT_UI)
class ProjectImportAlert final : public StudioAlertWindow, private juce::ListBoxModel {
    using Preview=mrs::project_import::Preview;
    Preview result;
    juce::ListBox rows{"DAWproject compatibility details",this};
    juce::String rowText(int i) const {
        using mrs::project_import::Support;
        const auto& session=*result.session;
        const auto index=static_cast<std::size_t>(i);
        if(index<session.warnings.size())return "Warning  |  "+label(session.warnings[index]);
        const auto& object=session.objects[index-session.warnings.size()];
        const auto status=object.support==Support::supported?"Supported":object.support==Support::partial?"Partial":"Unsupported";
        auto name=label(object.name.empty()?object.id:object.name).replaceCharacters("\r\n\t","   ").substring(0,100);
        auto row=juce::String(status)+"  |  "+label(object.type);
        if(name.isNotEmpty())row+="  "+name;
        if(!object.detail.empty())row+="  -  "+label(object.detail);
        return row;
    }
    static juce::String count(std::size_t n){return juce::String(static_cast<int>(n));}
    static juce::String summary(const Preview& p){
        if(!p.session)return "Cannot read the selected project.\n\n"+label(p.error)+"\n\nNo project was changed.";
        if(p.session->sourceFormat=="StudioOneSong"){
            using mrs::project_import::Kind;
            const auto countKind=[&](Kind kind){return count(static_cast<std::size_t>(std::count_if(p.session->objects.begin(),p.session->objects.end(),[&](const auto& o){return o.kind==kind;})));};
            return label(p.session->title).replaceCharacters("\r\n\t","   ").substring(0,100)
                +"  |  Studio One / Studio Pro\n"+countKind(Kind::section)+" sections  /  "+countKind(Kind::chord)+" chords  /  "+countKind(Kind::marker)+" markers"
                +"\n"+count(static_cast<std::size_t>(std::count_if(p.session->objects.begin(),p.session->objects.end(),[](const auto& o){return o.kind==Kind::clip&&o.type=="AudioEvent";})))+" audio clips  /  "
                +count(static_cast<std::size_t>(std::count_if(p.session->objects.begin(),p.session->objects.end(),[](const auto& o){return o.kind==Kind::clip&&o.type=="MusicPart";})))+" MIDI clips  /  "+countKind(Kind::note)+" notes"
                +"\n"+count(p.tracks)+" tracks  /  "+count(p.plugins)+" VST3 plug-ins\nVST3 matched against local scanner catalogue; unmatched presets retained. Other routing and automation not restored.\nCreate a separate project; the current project stays open.";
        }
        return label(p.session->title).replaceCharacters("\r\n\t","   ").substring(0,100)+"  |  "
            +label(p.session->application).substring(0,60)+" "+label(p.session->applicationVersion).substring(0,24)
            +"\n"+count(p.projects)+" project  /  "+count(p.tracks)+" tracks  /  "+count(p.clips)+" clips  /  "+count(p.plugins)+" plug-ins"
            +"\n\nCreate a separate project with supported audio and MIDI.\nThe current project stays open. Plug-ins and mixer settings are not imported.";
    }
    int getNumRows() override {return result.session?static_cast<int>(result.session->warnings.size()+result.session->objects.size()):0;}
    juce::String getNameForRow(int row) override {return row>=0&&row<getNumRows()?rowText(row):juce::String{};}
    juce::String getTooltipForRow(int row) override {return getNameForRow(row);}
    void paintListBoxItem(int row,juce::Graphics& g,int w,int h,bool selected) override {
        if(selected)g.fillAll(findColour(juce::TextEditor::highlightColourId));
        g.setColour(findColour(juce::AlertWindow::textColourId));
        g.setFont(Theme::detailFont());
        g.drawText(getNameForRow(row),juce::Rectangle<int>(8,0,w-16,h),juce::Justification::centredLeft,true);
    }
public:
    ProjectImportAlert(Desktop& owner,Preview p)
        :StudioAlertWindow(owner,"Import Project Preview",summary(p),p.session?juce::MessageBoxIconType::NoIcon:juce::MessageBoxIconType::WarningIcon),result(std::move(p)){
        setComponentID("dawproject-preview");
        if(getNumRows()>0){
            rows.setComponentID("dawproject-preview-details");
            rows.setRowHeight(22);rows.setSize(610,juce::jmin(242,22*getNumRows()+2));
            rows.updateContent();addCustomComponent(&rows);
        }
        if(result.session)addButton("Create Project",1);
        addButton("Close",0,juce::KeyPress(juce::KeyPress::escapeKey),juce::KeyPress(juce::KeyPress::returnKey));
    }
    ~ProjectImportAlert() override {if(getNumCustomComponents()>0)removeCustomComponent(0);rows.setModel(nullptr);}
};
#endif
std::filesystem::path path(const juce::File& f){return std::filesystem::path(f.getFullPathName().toWideCharPointer());}
juce::String insertName(const mrs::NativeInsert& n){
    if(n.kind==mrs::InsertKind::vst3)return label(n.plugin_name);
    if(n.kind==mrs::InsertKind::mr_strip)return "MR Strip";
    if(n.kind==mrs::InsertKind::channel_eq)return "Channel EQ";
    if(n.kind==mrs::InsertKind::cab_ir)return "Cab IR";
    if(n.kind==mrs::InsertKind::rig)return "MR Rig";
    if(n.kind==mrs::InsertKind::cab_collection)return "MR Rig Models";
    if(n.kind==mrs::InsertKind::reverb)return "MR Reverb";
    if(n.kind==mrs::InsertKind::highpass)return "High pass";
    if(n.kind==mrs::InsertKind::lowpass)return "Low pass";
    return n.kind==mrs::InsertKind::eq ? "EQ" : "Gain";
}
// ABJ exposes hidden MIDI inputs separately from its automatable controls.
// Match the tested CC configuration only. A reassignment invalidates this table.
static bool verifiedAbjMap(const mrs::NativeInsert& fx,const std::vector<mrs::processing::VstPlugin>& catalog){
    if(fx.class_id!="56535441626A74616D706C6520626173")return false;
    const auto match=std::ranges::find_if(catalog,[&](const auto& item){
        return item.class_id==fx.class_id&&item.path==fx.plugin_path&&item.version=="4.0.1"&&item.instrument==true;
    });
    if(match==catalog.end())return false;
    const auto file=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Ample Sound/ABJ/Configs/ABJ_user.xml");
    if(!file.existsAsFile()||file.getSize()>65536)return false;
    const auto xml=juce::XmlDocument::parse(file);
    if(!xml||!xml->hasTagName("PROPERTIES"))return false;
    const auto* cc=xml->getChildByAttribute("name","CC");
    return cc&&static_cast<juce::uint64>(cc->getStringAttribute("val").hashCode64())==0x9fb220629245072aULL;
}
static int abjController(const mrs::processing::ParameterInfo& info){
    // Confirmed by alternating CC 0/127 on an isolated instance, not inferred from parameter IDs.
    struct Binding {std::uint32_t id;const char* name;int cc;};
    static constexpr Binding bindings[]{
        {1598,"M-Vibrato",1},{1571,"M-FA Gain",2},{50,"M-Master Vol",7},
        {51,"M-Pan",10},{49774,"Hold Pedal Tog",64}
    };
    for(const auto& item:bindings)if(info.id==item.id&&info.name==item.name)return item.cc;
    return -1;
}
struct LaneChoice {
    mrs::AutomationKey key;juce::String group,name;float base{},low{},high{1};std::uint32_t steps{};
    juce::String title()const{return group.isEmpty()?name:group+" / "+name;}
};
std::vector<LaneChoice> automationChoices(Desktop& owner,const mrs::Track& track,bool menu){
    using T=mrs::TrackAutomationTarget;using K=mrs::InsertKind;
    std::vector<LaneChoice> choices{{T::volume,{},"Volume",track.mix.gain},{T::pan,{},"Pan",track.mix.pan}};
    if(!menu&&track.automation.empty())return choices;
    const auto p=owner.project();
    for(const auto& send:track.sends){
        const auto bus=std::ranges::find(p->tracks,send.bus,&mrs::Track::id);
        if(bus!=p->tracks.end())choices.push_back({{T::send,send.bus},"Sends",label(bus->name),send.gain});
    }
    int number=0;
    for(const auto& fx:track.inserts){
        ++number;
        if(!menu&&std::ranges::none_of(track.automation,[&](const auto& lane){return lane.target.instance==fx.id;}))continue;
        const auto group=juce::String(number)+". "+insertName(fx);
        auto infos=owner.app.plugin_parameters(track.id,fx.id);
        const bool abj=menu&&!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live&&
            track.kind==mrs::TrackKind::instrument&&number==1&&fx.kind==K::vst3&&verifiedAbjMap(fx,owner.catalog);
        const auto native=fx.kind!=K::vst3?mrs::processing::insert_graph(std::span<const mrs::NativeInsert>(&fx,1)).nodes.front().parameters:std::vector<mrs::processing::ParameterValue>{};
        for(auto& info:infos){
            if(info.hidden||!info.automatable||info.maximum<=info.minimum)continue;
            const mrs::AutomationKey key{T::plugin,fx.id,info.id};
            if(!menu&&std::ranges::find(track.automation,key,&mrs::TrackAutomationLane::target)==track.automation.end())continue;
            auto name=label(info.name);
            if(fx.kind==K::channel_eq){
                static constexpr const char* fields[]{"Frequency","Q","Gain","Enabled"};
                name="Band "+juce::String(int(info.id/4)+1)+" "+fields[info.id%4];
                if(info.id%4==3)info.steps=1;
            }else if(fx.kind!=K::vst3){
                if(name.isEmpty())name=fx.kind==K::gain?"Gain":info.id==0?"Frequency":info.id==1?"Q":"Gain";
                if((fx.kind==K::reverb&&info.id==3)||(fx.kind!=K::reverb&&info.id==4))info.steps=1;
            }
            if(name.isEmpty())name="Parameter "+juce::String(juce::int64(info.id));
            if(menu)name=midi_automation::numberedName(abj&&info.midi_cc==-1?abjController(info):info.midi_cc,name);
            const auto v=std::ranges::find(native,info.id,&mrs::processing::ParameterValue::id);
            const auto base=((v==native.end()?info.initial:v->value)-info.minimum)/(info.maximum-info.minimum);
            choices.push_back({key,group,name,base,info.minimum,info.maximum,info.steps});
        }
    }
    return choices;
}

// GUI-only evaluation at the delivered transport sample. Use the same curve
// and same-sample last-wins semantics as compile_track_automation/AutomationCursor.
std::optional<float> mixAutomationValue(const mrs::Track& track,mrs::AutomationKey target,
                                        const mrs::Timeline* time,mrs::Sample sample){
    if(!time)return {};
    const auto lane=std::ranges::find(track.automation,target,&mrs::TrackAutomationLane::target);
    if(lane==track.automation.end()||!lane->read||lane->points.empty())return {};
    const auto& points=lane->points;
    const auto after=[&](mrs::Sample at,auto first){return std::upper_bound(first,points.end(),at,
        [&](mrs::Sample s,const mrs::TrackAutomationPoint& p){return s<time->to_samples(p.tick);});};
    const auto next=after(sample,points.begin());
    if(next==points.end())return points.back().value;
    const auto rightSample=time->to_samples(next->tick);
    const auto& right=*std::prev(after(rightSample,next));
    if(next==points.begin())return right.value;
    const auto& left=*std::prev(next);
    const auto leftSample=time->to_samples(left.tick);
    const auto fraction=double(sample-leftSample)/double(rightSample-leftSample);
    return left.bend==0&&!left.control_x?left.value+(right.value-left.value)*float(fraction):
        float(mrs::track_automation_curve(target.kind,left.value,right.value,left.bend,fraction,left.control_x));
}
struct MixAutomationDisplay {
    bool volume{},pan{};
    void update(const mrs::Track& track,const mrs::Timeline* time,mrs::Sample sample,Handle& gainHandle,Handle& panHandle,juce::Component& parent,const mrs::desktop::Application& app){
        const auto updateOne=[&](Handle& handle,bool& wasRead,std::optional<float> automated,float manual,bool gain){
            // Direct display only; never invoke preview/commit or mutate the manual mix.
            if(handle.dragging()||(!automated&&!wasRead))return;
            wasRead=automated.has_value();
            const auto v=automated.value_or(manual);
            const double normalized=gain?juce::jlimit(0.,1.,(20*std::log10(juce::jmax(.001f,v))+60)/72.):(v+1)/2.;
            if(handle.value==normalized)return;
            handle.value=normalized;handle.repaint();parent.repaint();
            if(gain)handle.setTooltip(juce::String(-60+normalized*72,1)+" dB - drag the fill endpoint; Ctrl fine; arrows");
            else {const int percent=juce::roundToInt(normalized*200-100);handle.setTooltip((percent==0?"Pan centre":percent<0?"Pan L "+juce::String(-percent)+"%":"Pan R "+juce::String(percent)+"%")+" - drag up/down or sideways; Ctrl fine; arrows");}
        };
        const auto value=[&](mrs::TrackAutomationTarget target){const auto live=app.automation_write_value(track.id,target);return live?live:mixAutomationValue(track,target,time,sample);};
        updateOne(gainHandle,volume,value(mrs::TrackAutomationTarget::volume),track.mix.gain,true);
        updateOne(panHandle,pan,value(mrs::TrackAutomationTarget::pan),track.mix.pan,false);
    }
};
juce::PopupMenu::Options popup(juce::Component* c){return studioPopupOptions(c);}
}
EditorWindow::EditorWindow(juce::String name,juce::Component* content,bool show)
    :DocumentWindow(name,juce::Colour(background),closeButton){
    setUsingNativeTitleBar(true);setContentOwned(content,true);centreWithSize(content->getWidth(),content->getHeight());
    setVisible(show);
}
void EditorWindow::closeButtonPressed(){if(onClose)onClose();if(static_cast<bool>(getProperties().getWithDefault("mrs-hide-on-close",true)))setVisible(false);}
void EditorWindow::fitNativeEditor(int width,int height,int minimumContentWidth,int toolbarHeight){
    const double scale=getPeer()?getPeer()->getPlatformScaleFactor():1.;
    if(width<1||height<1||width>4096||height>4096||!std::isfinite(scale)||scale<=0)
        throw std::runtime_error("Invalid native editor dimensions");
    setResizeLimits(1,1,8192,8192);
    setContentComponentSize(juce::jmax(minimumContentWidth,juce::roundToInt(width/scale)),
                            juce::jmax(1,juce::roundToInt(height/scale))+toolbarHeight);
}

// Persistent channel inspector. Every control calls the existing Application
// command for the selected channel, so the panel owns no project state: it is a
// wider, always-available view of the same mix/inserts/sends data as the strip.
class NativeEditorSpace;
std::shared_ptr<NativeEditorSpace> makeInspectorSpace(Desktop&,juce::Component&);

class ChannelInspector final : public juce::Component {
public:
    explicit ChannelInspector(Desktop& d):owner(d){
        if(!owner.standaloneLive)spaceBridge=makeInspectorSpace(owner,*this);
        setComponentID("channel-inspector");setTitle("Channel inspector");
        heading.setFont(ui::Theme::browserFont());heading.setInterceptsMouseClicks(false,false);
        detail.setFont(ui::Theme::detailFont());detail.setColour(juce::Label::textColourId,juce::Colour(secondaryText));detail.setInterceptsMouseClicks(false,false);
        insertsLabel.setFont(ui::Theme::detailFont());insertsLabel.setColour(juce::Label::textColourId,juce::Colour(secondaryText));insertsLabel.setInterceptsMouseClicks(false,false);
        sendsLabel.setFont(ui::Theme::detailFont());sendsLabel.setColour(juce::Label::textColourId,juce::Colour(secondaryText));sendsLabel.setInterceptsMouseClicks(false,false);
        insertsLabel.setText("Inserts",juce::dontSendNotification);sendsLabel.setText("Sends",juce::dontSendNotification);
        for(auto* label:{&heading,&detail,&insertsLabel,&sendsLabel})addAndMakeVisible(*label);
        gain.setComponentID("inspector-gain");gain.setTitle("Channel gain");gain.setDescription("Drag the fill; Ctrl for fine adjustment; arrows for keyboard");
        addAndMakeVisible(gain);pan.rotary=true;pan.setComponentID("inspector-pan");pan.setTitle("Channel pan");pan.setDescription("Drag up/down or sideways; Ctrl for fine adjustment");
        addAndMakeVisible(pan);
        mute.setComponentID("inspector-mute");solo.setComponentID("inspector-solo");output.setComponentID("inspector-output");
        instrument.setComponentID("inspector-instrument");addInsert.setComponentID("inspector-add-insert");addSend.setComponentID("inspector-add-send");
        linkBus.setComponentID("inspector-link-bus");folderMenu.setComponentID("inspector-folder-menu");
        mute.setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd94747));
        solo.setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd5b63e));solo.setColour(juce::TextButton::textColourOnId,juce::Colour(0xff212830));
        for(auto* b:{&mute,&solo,&output,&instrument,&arranger,&addInsert,&addSend,&linkBus,&folderMenu}){addAndMakeVisible(*b);b->getProperties().set("stripFont",true);}
        folderMenu.setButtonText("...");folderMenu.setTitle("Track folder menu");folderMenu.setTooltip("Folder: rename, move tracks, link or dissolve");
        mute.setTitle("Mute");mute.setTooltip("Mute this channel");solo.setTitle("Solo");solo.setTooltip("Solo this channel");
        addInsert.setButtonText("+ Insert");addInsert.setTooltip("Add an insert to this channel");
        addSend.setButtonText("+ Send");addSend.setTooltip("Add a send from this channel");
        linkBus.setButtonText("Create and link Bus");linkBus.setTooltip("Create one Bus channel and route this folder into it");
        instrument.setButtonText("Instrument");instrument.setTooltip("Open this channel instrument");
        addAndMakeVisible(artMap);
        artMap.setComponentID("inspector-articulations");
        addAndMakeVisible(artEdit);artEdit.setButtonText("...");
        artEdit.setTooltip(artText("Редактор артикуляций"));
        artEdit.onClick=[this]{if(targetTrack)openArticulationEditor(owner,*targetTrack);};
        arranger.setComponentID("inspector-smart-arranger");
        arranger.setTitle(label("MIDI-инструменты"));
        arranger.setTooltip(label("Добавить MIDI-инструмент или изменить существующий"));
        arranger.onClick=[this]{arrangerInstrumentMenu();};
        setupArrangerControls();
        allPower.setComponentID("inspector-inserts-power");allPower.setTitle("Insert FX power");addAndMakeVisible(allPower);
        addAndMakeVisible(insertViewport);insertViewport.setComponentID("inspector-inserts");insertViewport.setViewedComponent(&insertBody,false);insertViewport.setScrollBarsShown(true,false);
        addAndMakeVisible(sendViewport);sendViewport.setComponentID("inspector-sends");sendViewport.setViewedComponent(&sendBody,false);sendViewport.setScrollBarsShown(true,false);
        gain.preview=[this](double v){previewMix(true,v);};gain.commit=[this](double v){commitMix(true,v);};
        pan.preview=[this](double v){previewMix(false,v);};pan.commit=[this](double v){commitMix(false,v);};
        gain.cancel=[this]{if(targetTrack)owner.app.release_automation_touch(*targetTrack,mrs::TrackAutomationTarget::volume);owner.cancelPreview();sync();};
        pan.cancel=[this]{if(targetTrack)owner.app.release_automation_touch(*targetTrack,mrs::TrackAutomationTarget::pan);owner.cancelPreview();sync();};
        mute.onClick=[this]{if(!targetTrack)return;const auto id=*targetTrack;owner.run([&]{auto mix=readMix();mix.mute=!mix.mute;owner.app.set_track_mix(id,mix);});};
        solo.onClick=[this]{if(!targetTrack)return;const auto id=*targetTrack;owner.run([&]{auto mix=readMix();mix.solo=!mix.solo;owner.app.set_track_mix(id,mix);});};
        output.onClick=[this]{if(targetTrack)owner.routeMenu(*targetTrack,&output);};
        stretchLabel.setText("Time stretch",juce::dontSendNotification);
        stretchLabel.setFont(ui::Theme::detailFont());stretchLabel.setColour(juce::Label::textColourId,juce::Colour(secondaryText));
        stretchLabel.setInterceptsMouseClicks(false,false);addAndMakeVisible(stretchLabel);
        stretchMode.setComponentID("inspector-stretch-mode");stretchMode.setTitle("Time stretch model");
        stretchMode.setTooltip("Model for Time / Pitch and Alt-drag on an audio clip edge");
        stretchMode.addItem("Signalsmith",1);stretchMode.addItem("MR Timestretch Drums",2);addAndMakeVisible(stretchMode);
        sourceTempo.setComponentID("inspector-midi-source-tempo");
        sourceTempo.setTooltip("Set original MIDI BPM and preserve the source timing. Does not change project tempo.");
        sourceTempo.getProperties().set("stripFont",true);addAndMakeVisible(sourceTempo);
        sourceTempo.onClick=[this]{
            const auto p=owner.project();if(!owner.selectedClip)return;
            const auto c=std::ranges::find(p->clips,*owner.selectedClip,&mrs::Clip::id);
            if(c==p->clips.end()||!c->midi)return;
            const auto id=c->id;const auto store=owner.app.services().projects;
            const auto revision=store->state().revision;
            const auto bpm=c->midi->source_bpm>0?c->midi->source_bpm:120.0;
            juce::Component::SafePointer<ChannelInspector> safe(this);
            owner.textDialog("MIDI Source Tempo (BPM)",juce::String(bpm,3),[safe,id,store,revision](juce::String value){
                if(!safe||safe->owner.app.services().projects!=store||store->state().revision!=revision)
                    throw std::runtime_error("MIDI clip changed; reopen Source Tempo");
                const auto text=value.trim().toStdString();std::size_t used{};
                const auto bpm=std::stod(text,&used);
                if(used!=text.size())throw std::invalid_argument("Enter a valid source tempo");
                safe->owner.app.set_midi_source_tempo(id,bpm);safe->sync();
            });
        };
        stretchMode.onChange=[this]{
            if(!targetTrack||!stretchMode.isVisible()||!stretchMode.getSelectedId())return;
            const auto id=*targetTrack;const auto model=stretchMode.getSelectedId()==2?mrs::stretch::Backend::drums:mrs::stretch::Backend::signalsmith;
            const auto p=owner.project();
            for(const auto& t:p->tracks)if(t.id==id&&t.kind==mrs::TrackKind::audio&&t.stretch_backend!=model){
                owner.run([&]{owner.app.set_track_stretch_backend(id,model);});break;
            }
            syncStretchSelection(); // Restore the actual selection if the model change was rejected.
        };
        instrument.onClick=[this]{if(!targetTrack)return;const auto id=*targetTrack;
            // The header button is also the Unfreeze affordance while frozen:
            // the instrument itself is not instantiated and its editor is gone.
            if(owner.project()->freeze_for(id)){owner.freezeTrack(id,true);return;}
            instrumentMenu(id);};
        addInsert.onClick=[this]{if(targetTrack)owner.insertMenu(*targetTrack,&addInsert);};
        addSend.onClick=[this]{if(targetTrack)owner.sendsMenu(*targetTrack,{},&addSend);};
        linkBus.onClick=[this]{if(!targetFolder)return;const auto id=*targetFolder;owner.run([&]{owner.closeEditors();owner.app.link_folder_bus(id,{},true);});};
        folderMenu.onClick=[this]{if(targetFolder)owner.showFolderMenu(*targetFolder,folderMenu.getScreenBounds().getBottomLeft());};
        allPower.onClick=[this]{if(!targetTrack)return;juce::Component::SafePointer<ChannelInspector> safe(this);const auto store=owner.app.services().projects;const auto revision=store->state().revision;const auto id=*targetTrack;
            juce::MessageManager::callAsync([safe,store,revision,id]{if(safe&&safe->owner.app.services().projects==store&&store->state().revision==revision)safe->owner.run([&]{safe->owner.toggleInsertPower(id);});});};
        sync();
    }
    void setTargets(std::optional<mrs::Id> track,std::optional<mrs::Id> folderId,bool projectChanged){
        const bool clipChanged=owner.selectedClip!=tempoSelection;tempoSelection=owner.selectedClip;
        if(track==targetTrack&&folderId==targetFolder){if(projectChanged||clipChanged)sync();return;}
        stretchMode.hidePopup();
        arrangerRole.hidePopup();arrangerMode.hidePopup();bassLayout.hidePopup();
        targetTrack=track;targetFolder=folderId;sync();
    }
    void refreshMixAutomation(const mrs::Project& p,const mrs::Timeline* time,mrs::Sample sample){
        if(!targetTrack)return;
        const auto t=std::ranges::find(p.tracks,*targetTrack,&mrs::Track::id);
        if(t!=p.tracks.end()){
            mixAutomationDisplay.update(*t,time,sample,gain,pan,*this,owner.app);
            for(std::size_t i=0;i<sendButtons.size()&&i<t->sends.size();++i){auto& control=*sendButtons[i];const auto& send=t->sends[i];if(control.dragging())continue;
                const mrs::AutomationKey key{mrs::TrackAutomationTarget::send,send.bus};const auto live=owner.app.automation_write_value(t->id,key);
                const auto value=live.value_or(mixAutomationValue(*t,key,time,sample).value_or(send.gain));
                if(value!=control.gain)control.sync(control.destination,value,send.bypass);
            }
        }
    }
    void syncStretchAvailability(){
        const bool stopped=!owner.app.recording()&&owner.displayState().playback!=mrs::PlaybackState::playing;
        stretchMode.setEnabled(stopped);sourceTempo.setEnabled(stopped);
        artMap.setEnabled(stopped);artEdit.setEnabled(stopped);
        arranger.setEnabled(stopped);arrangerRouting.setEnabled(stopped);
        arrangerRole.setEnabled(stopped);arrangerMode.setEnabled(stopped);
        bassLayout.setEnabled(stopped);bassChromatic.setEnabled(stopped);
        const auto instance=currentArranger();
        const bool editable=stopped||(instance&&instance->input==mrs::SmartArrangerInput::track);
        choices.setEnabled(editable);
    }
    void syncStretchSelection(){
        if(!targetTrack||!stretchMode.isVisible())return;
        const auto p=owner.project();
        for(const auto& t:p->tracks)if(t.id==*targetTrack&&t.kind==mrs::TrackKind::audio){
            stretchMode.setSelectedId(t.stretch_backend==mrs::stretch::Backend::drums?2:1,juce::dontSendNotification);return;
        }
    }
    std::optional<mrs::Id> channel() const {return targetTrack;}
    std::optional<mrs::Id> folder() const {return targetFolder;}
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(panel));
        g.setColour(juce::Colour(outline));g.drawRect(getLocalBounds(),1);
        if(targetTrack){const auto p=owner.project();for(const auto& t:p->tracks)if(t.id==*targetTrack){const auto fill=juce::Colour(0xff000000|t.color.value_or(ObjectPalette::defaultClip));g.setColour(fill);g.fillRoundedRectangle(juce::Rectangle<float>(8.f,8.f,4.f,16.f),2.f);break;}}
        g.setColour(juce::Colour(separatorColour));g.drawHorizontalLine(gain.getBounds().getBottom()+4,8.f,static_cast<float>(getWidth()-8));
        if(insertViewport.isVisible()){g.drawHorizontalLine(insertsLabel.getBounds().getY()-3,8.f,static_cast<float>(getWidth()-8));}
        if(sendViewport.isVisible()){g.drawHorizontalLine(sendsLabel.getBounds().getY()-3,8.f,static_cast<float>(getWidth()-8));}
    }
    void resized() override {
        auto area=getLocalBounds().reduced(10,8);
        heading.setBounds(area.removeFromTop(20).withTrimmedLeft(10));
        detail.setBounds(area.removeFromTop(18).withTrimmedLeft(10));
        area.removeFromTop(6);
        gain.setBounds(area.removeFromTop(26));
        area.removeFromTop(6);
        auto mixRow=area.removeFromTop(44);
        pan.setBounds(mixRow.removeFromLeft(44));
        mixRow.removeFromLeft(10);
        auto toggles=mixRow.withSizeKeepingCentre(mixRow.getWidth(),24);
        mute.setBounds(toggles.removeFromLeft(32));toggles.removeFromLeft(4);
        solo.setBounds(toggles.removeFromLeft(32));toggles.removeFromLeft(10);
        instrument.setBounds(toggles);
        area.removeFromTop(6);
        if(output.isVisible())output.setBounds(area.removeFromTop(24));

        if(artMap.isVisible()){
            area.removeFromTop(4);auto line=area.removeFromTop(24);
            artEdit.setBounds(line.removeFromRight(28));line.removeFromRight(3);artMap.setBounds(line);
        }
        if(arranger.isVisible()){
            area.removeFromTop(4);midiHeading.setBounds(area.removeFromTop(18));
            arranger.setBounds(area.removeFromTop(24));
        }
        if(arrangerRole.isVisible()){
            area.removeFromTop(4);partHeading.setBounds(area.removeFromTop(18));
            arrangerRole.setBounds(area.removeFromTop(24));
        }
        if(arrangerMode.isVisible()){
            area.removeFromTop(4);
            auto modeRow=area.removeFromTop(24);
            modeHeading.setBounds(modeRow.removeFromLeft(50));
            arrangerMode.setBounds(modeRow);
            area.removeFromTop(4);
            const auto detailRow=area.removeFromTop(24);
            advanced.setBounds(detailRow);bassRecord.setBounds(detailRow);
            if(prelisten.isVisible()){
                auto row=area.removeFromTop(32);
                prelisten.setBounds(row.removeFromRight(32));
                prelistenBase.setBounds(row.removeFromRight(62).reduced(2,4));
                prelistenLabel.setBounds(row);
            }
            if(bassLayout.isVisible()){
                bassLayout.setBounds(area.removeFromTop(24));
                if(bassChromatic.isVisible()){
                    area.removeFromTop(4);
                    bassChromatic.setBounds(area.removeFromTop(24));
                }

            }
        }
        if(choices.isVisible()){
            area.removeFromTop(4);
            choices.setBounds(area.removeFromTop(juce::jlimit(106,244,area.getHeight()-174)));
            area.removeFromTop(4);arrangerRouting.setBounds(area.removeFromTop(24));
        }
        if(sourceTempo.isVisible()){area.removeFromTop(4);sourceTempo.setBounds(area.removeFromTop(24));}
        if(stretchMode.isVisible()){
            area.removeFromTop(4);auto row=area.removeFromTop(24);
            stretchLabel.setBounds(row.removeFromLeft(78));stretchMode.setBounds(row);
        }
        area.removeFromTop(4);
        if(linkBus.isVisible()){auto folderRow=area.removeFromTop(26);folderMenu.setBounds(folderRow.removeFromRight(26));folderRow.removeFromRight(4);linkBus.setBounds(folderRow);area.removeFromTop(4);}
        auto insertRow=area.removeFromTop(20);
        insertsLabel.setBounds(insertRow.removeFromLeft(juce::jmax(0,insertRow.getWidth()-92)));
        allPower.setBounds(insertRow.removeFromLeft(16).reduced(1));
        addInsert.setBounds(insertRow.removeFromRight(88));
        insertViewport.setBounds(area.removeFromTop(juce::jmax(60,area.getHeight()/2-16)));
        area.removeFromTop(8);
        auto sendRow=area.removeFromTop(20);
        sendsLabel.setBounds(sendRow.removeFromLeft(juce::jmax(0,sendRow.getWidth()-92)));
        addSend.setBounds(sendRow.removeFromRight(88));
        sendViewport.setBounds(area);
        const int insertWidth=juce::jmax(1,insertViewport.getWidth()-(static_cast<int>(insertButtons.size())*22>insertViewport.getHeight()?insertViewport.getScrollBarThickness():0));
        insertBody.setSize(insertWidth,static_cast<int>(insertButtons.size())*22);
        for(std::size_t i=0;i<insertButtons.size();++i)insertButtons[i]->setBounds(0,static_cast<int>(i)*22,insertWidth,20);
        const int sendWidth=juce::jmax(1,sendViewport.getWidth()-(static_cast<int>(sendButtons.size())*24>sendViewport.getHeight()?sendViewport.getScrollBarThickness():0));
        sendBody.setSize(sendWidth,static_cast<int>(sendButtons.size())*24);
        for(std::size_t i=0;i<sendButtons.size();++i)sendButtons[i]->setBounds(0,static_cast<int>(i)*24,sendWidth,22);
    }
    void sync(){
        const auto p=owner.project();
        const mrs::Track* channel=nullptr;if(targetTrack)for(const auto& t:p->tracks)if(t.id==*targetTrack){channel=&t;break;}
        if(!channel&&targetTrack){targetTrack.reset();}
        const mrs::Folder* folderInfo=nullptr;if(targetFolder)for(const auto& f:p->folders)if(f.id==*targetFolder){folderInfo=&f;break;}
        if(!folderInfo&&targetFolder){targetFolder.reset();}
        // A Bus row is the folder's channel: name it by the folder that owns it.
        if(channel&&!folderInfo&&channel->kind==mrs::TrackKind::bus)for(const auto& f:p->folders)if(f.bus==channel->id){folderInfo=&f;break;}
        juce::String name="No channel",subtitle="Select a track, Bus or folder";
        if(channel){
            name=label(channel->name);
            subtitle=channel->fx_channel?"FX return":channel->kind==mrs::TrackKind::bus?"Bus":channel->kind==mrs::TrackKind::audio?"Audio":channel->kind==mrs::TrackKind::instrument?"Instrument":"MIDI";
            if(folderInfo)subtitle+="  ·  Folder "+label(folderInfo->name);
        }else if(folderInfo){
            name=label(folderInfo->name);
            subtitle=folderInfo->bus?"Track folder  ·  Bus linked":"Track folder  ·  no Bus";
        }
        heading.setText(name,juce::dontSendNotification);detail.setText(subtitle,juce::dontSendNotification);
        const bool hasChannel=channel!=nullptr;
        gain.setVisible(hasChannel);pan.setVisible(hasChannel);mute.setVisible(hasChannel);solo.setVisible(hasChannel);
        output.setVisible(hasChannel);addInsert.setVisible(hasChannel);allPower.setVisible(hasChannel);
        addSend.setVisible(hasChannel);insertsLabel.setVisible(hasChannel);sendsLabel.setVisible(hasChannel);
        insertViewport.setVisible(hasChannel);sendViewport.setVisible(hasChannel);
        linkBus.setVisible(!hasChannel&&folderInfo&&!folderInfo->bus);
        folderMenu.setVisible(!hasChannel&&folderInfo!=nullptr);
        instrument.setVisible(hasChannel&&channel->kind==mrs::TrackKind::instrument);
        syncArranger(*p,channel);

        const bool audio=hasChannel&&channel->kind==mrs::TrackKind::audio;
        const auto selected=owner.selectedClip?std::ranges::find(p->clips,*owner.selectedClip,&mrs::Clip::id):p->clips.end();
        const bool sourceVisible=!owner.standaloneLive&&selected!=p->clips.end()&&selected->midi&&channel&&selected->track==channel->id;
        sourceTempo.setVisible(sourceVisible);
        if(sourceVisible)sourceTempo.setButtonText("Source Tempo: "+(selected->midi->source_bpm>0?juce::String(selected->midi->source_bpm,2)+" BPM":juce::String("Set BPM…")));
        stretchLabel.setVisible(audio);stretchMode.setVisible(audio);syncStretchAvailability();
        stretchMode.setSelectedId(!audio?0:channel->stretch_backend==mrs::stretch::Backend::drums?2:1,juce::dontSendNotification);
        if(!hasChannel){insertButtons.clear();sendButtons.clear();insertViewport.setVisible(false);sendViewport.setVisible(false);resized();repaint();return;}
        gain.setEnabled(true);pan.setEnabled(true);
        const auto mix=channel->mix;
        if(!gain.dragging())gain.value=juce::jlimit(0.,1.,(20*std::log10(juce::jmax(.001f,mix.gain))+60)/72.);
        if(!pan.dragging())pan.value=(mix.pan+1)/2.;
        gain.setTooltip(juce::String(-60+gain.value*72,1)+" dB — drag the fill endpoint; Ctrl fine; arrows");
        {const int percent=juce::roundToInt(pan.value*200-100);pan.setTooltip((percent==0?"Pan centre":percent<0?"Pan L "+juce::String(-percent)+"%":"Pan R "+juce::String(percent)+"%")+" — drag up/down or sideways; Ctrl fine; arrows");}
        mute.setToggleState(mix.mute,juce::dontSendNotification);
        solo.setToggleState(mix.solo,juce::dontSendNotification);
        juce::String out=channel->output?"Out: Missing":"Out: Master";
        if(channel->output)for(const auto& t:p->tracks)if(t.id==channel->output)out="Out: "+label(t.name);
        if(!channel->hardware_outputs.empty()){juce::String channels;for(const auto ch:channel->hardware_outputs){if(channels.isNotEmpty())channels+=",";channels+=juce::String(ch+1);}out="Out: HW "+channels;}
        output.setButtonText(out);output.setTitle(label(channel->name)+" output: "+out);
        insertList();sendList();resized();repaint();
    }
private:
    struct Choice final:juce::TextButton {
        juce::String key;
        juce::Colour indicator{0xff94c8d5},fill{0xff35454b};
        void paintButton(juce::Graphics& g,bool over,bool down) override{
            const bool active=getToggleState();
            const auto bounds=getLocalBounds();
            const float cy=getHeight()*.5f;
            if(!isEnabled())g.beginTransparencyLayer(.42f);
            if(active||over||down){
                g.setColour(active?fill:juce::Colour(0xff292c2f).brighter(.08f));
                g.fillRoundedRectangle(bounds.toFloat(),3.f);
            }
            g.setColour(active?indicator:juce::Colour(0xff687377));
            g.drawEllipse(4.5f,cy-4.5f,9.f,9.f,1.2f);
            if(active)g.fillEllipse(7.f,cy-2.f,4.f,4.f);
            auto choiceArea=bounds.withTrimmedLeft(18).withTrimmedRight(3);
            auto keyArea=choiceArea.removeFromRight(40);
            g.setColour(active?juce::Colour(0xfff1f4f4):juce::Colour(0xffb9c2c5));
            g.setFont(ui::Theme::detailFont().withHeight(12.f).withStyle(active?juce::Font::bold:juce::Font::plain));
            g.drawFittedText(getButtonText(),choiceArea,juce::Justification::centredLeft,1);
            g.setColour(active?indicator:juce::Colour(0xff95a0a4));
            g.setFont(10.5f);
            g.drawFittedText(key,keyArea,juce::Justification::centredRight,1);
            if(hasKeyboardFocus(false)){g.setColour(indicator);g.drawRoundedRectangle(bounds.toFloat().reduced(.5f),3.f,1.f);}
            if(!isEnabled())g.endTransparencyLayer();
        }
    };
    struct Choices final:juce::Component {
        using Type=mrs::SmartVoicingType;
        static constexpr std::array order{Type::closed,Type::drop2,Type::drop3,Type::drop24,Type::spread,
            Type::quartal,Type::ust,Type::cluster,Type::unison,Type::octaves,Type::doubling};
        std::array<Choice,order.size()> voicing;
        std::array<Choice,3> tension;
        juce::Component rows;
        juce::Viewport scroll;
        int split() const{return getWidth()*55/100;}
        Choices(){
            addAndMakeVisible(scroll);
            scroll.setViewedComponent(&rows,false);
            scroll.setScrollBarsShown(true,false);
            scroll.setScrollBarThickness(7);
            for(auto& button:voicing)rows.addAndMakeVisible(button);
            for(auto& button:tension)addAndMakeVisible(button);
            tension[1].indicator=juce::Colour(0xffe2a161);tension[1].fill=juce::Colour(0xff4a392d);
            tension[2].indicator=juce::Colour(0xffe06d68);tension[2].fill=juce::Colour(0xff4b3032);
        }
        void paint(juce::Graphics& g) override{
            g.fillAll(juce::Colour(0xff292c2f));
            g.setColour(juce::Colour(0xff95a0a4));
            g.setFont(ui::Theme::detailFont().withHeight(10.5f).boldened());
            g.drawText(label("ВОЙСИНГ"),6,0,split()-8,19,juce::Justification::centredLeft);
            g.drawText("TENSIONS",split()+5,0,getWidth()-split()-6,19,juce::Justification::centredLeft);
            g.setColour(juce::Colour(0xff404549));g.fillRect(4,19,getWidth()-8,1);
        }
        void resized() override{
            const int h=juce::jmax(0,getHeight()-24);
            const int step=juce::jlimit(18,20,h/static_cast<int>(order.size()));
            const int total=step*static_cast<int>(order.size());
            scroll.setBounds(2,22,split()-4,h);
            rows.setSize(scroll.getWidth()-(total>h?scroll.getScrollBarThickness():0),total);
            int y=0;
            for(auto& button:voicing){button.setBounds(0,y,rows.getWidth(),step);y+=step;}
            y=22;
            for(auto& button:tension){button.setBounds(split(),y,getWidth()-split()-2,step);y+=step+3;}
        }
        void select(const mrs::SmartVoicingSettings& settings){
            for(std::size_t i=0;i<order.size();++i){
                const bool active=settings.type==order[i];
                auto& button=voicing[i];
                if(active&&!button.getToggleState()){
                    const int top=scroll.getViewPositionY();
                    if(button.getY()<top||button.getBottom()>top+scroll.getHeight())
                        scroll.setViewPosition(0,button.getY());
                }
                button.setToggleState(active,juce::dontSendNotification);
            }
            for(std::size_t i=0;i<tension.size();++i)
                tension[i].setToggleState(static_cast<std::size_t>(settings.tension)==i+1,juce::dontSendNotification);
        }
    };
    void setupArrangerControls(){
        const auto configure=[this](juce::ComboBox& box,const char* id,const char* title,
                                    const juce::StringArray& items){
            box.setComponentID(id);box.setTitle(title);box.setTooltip(title);
            box.addItemList(items,1);box.setSelectedId(1,juce::dontSendNotification);
            addChildComponent(box);
        };
        configure(arrangerMode,"inspector-arranger-mode","Режим",{"Smart Voicing","Bass"});
        configure(bassLayout,"inspector-bass-layout","Раскладка баса",{});
        bassLayout.addItem(label("Ступени аккорда"),1);
        bassLayout.addItem(label("Хроматика от тоники аккорда"),2);
        bassLayout.onChange=[this]{
            auto next=currentArranger();
            if(!next||next->type!=mrs::SmartArrangerType::bass)return;
            next->bass_root_chromatic=bassLayout.getSelectedId()==2;
            applyArranger(std::move(*next));
        };
        bassChromatic.setComponentID("inspector-bass-chromatic");
        bassChromatic.setTitle(label("Чёрные клавиши в режиме ступеней"));
        bassChromatic.setTooltip(label("Вкл.: все чёрные клавиши звучат. Выкл.: звучат только альтерации текущего аккорда."));
        bassChromatic.getProperties().set("stripFont",true);
        addChildComponent(bassChromatic);
        bassChromatic.onClick=[this]{
            const auto next=currentArranger();
            if(!next||next->type!=mrs::SmartArrangerType::bass)return;
            owner.run([&]{owner.app.set_smart_arranger_bass_options(next->id,!next->bass_chromatic,next->bass_tessitura);});
            sync();
        };
        modeHeading.setText(label("Режим"),juce::dontSendNotification);
        modeHeading.setFont(ui::Theme::detailFont());
        addChildComponent(modeHeading);
        bassRecord.setComponentID("inspector-bass-record-degrees");
        bassRecord.setTitle(label("Запись по ступеням"));
        bassRecord.setTooltip(label("Применять аккорд к входным нотам. В MIDI записывается звучащая высота."));
        bassRecord.getProperties().set("stripFont",true);
        addChildComponent(bassRecord);
        prelisten.rotary=true;
        prelisten.setComponentID("inspector-bass-prelisten");
        prelisten.setTitle("Pre-listen");
        prelisten.setTooltip(label("Дополнительное опережение от базовой длительности (0–25%)."));
        prelistenLabel.setFont(Theme::detailFont());
        addChildComponent(prelisten);addChildComponent(prelistenLabel);addChildComponent(prelistenBase);
        prelistenBase.setComponentID("inspector-prelisten-base");
        prelistenBase.setTitle("Pre-listen duration");
        prelistenBase.addItem("Off",mrs::desktop::prelisten_off);
        for(int division:{32,16,8,4})prelistenBase.addItem("1/"+juce::String(division),division);
        prelistenBase.onChange=[this]{
            const auto next=currentArranger();if(!next||!next->lead)return;
            owner.run([&]{owner.app.set_track_prelisten(*next->lead,owner.app.track_prelisten(*next->lead),prelistenBase.getSelectedId());});
            sync();owner.syncMidiEditorTools();
        };
        prelisten.preview=[this](double value){showPrelisten(value);};
        prelisten.cancel=[this]{showPrelisten(prelisten.value);};
        prelisten.commit=[this](double value){
            const auto next=currentArranger();
            if(!next||!next->lead)return;
            owner.run([&]{owner.app.set_track_prelisten(*next->lead,value*mrs::desktop::max_prelisten);});
            showPrelisten(prelisten.value);owner.syncMidiEditorTools();
        };
        bassRecord.onClick=[this]{
            const auto next=currentArranger();
            if(!next||next->type!=mrs::SmartArrangerType::bass)return;
            owner.run([&]{owner.app.set_bass_record_degrees(next->id,!owner.app.bass_record_degrees(next->id));});
            sync();owner.syncMidiEditorTools();
        };
        arrangerMode.onChange=[this]{
            auto next=currentArranger();
            if(!next||!arrangerMode.getSelectedId())return;
            const auto type=static_cast<mrs::SmartArrangerType>(arrangerMode.getSelectedId());
            next->type=type;
            next->input=mrs::SmartArrangerInput::track;
            applyArranger(std::move(*next));
        };
        midiHeading.setText(label("MIDI-инструменты"),juce::dontSendNotification);
        partHeading.setText(label("Партия"),juce::dontSendNotification);
        for(auto* sectionLabel:{&midiHeading,&partHeading}){
            sectionLabel->setFont(ui::Theme::detailFont());
            addChildComponent(*sectionLabel);
        }
        advanced.setComponentID("inspector-arranger-advanced");
        advanced.getProperties().set("stripFont",true);
        addChildComponent(advanced);
        advanced.onClick=[this]{
            const auto instance=currentArranger();
            if(!instance)return;
            if(std::erase(openArrangers,instance->id)==0)openArrangers.push_back(instance->id);
            sync();
        };
        addChildComponent(choices);
        configure(arrangerRole,"inspector-arranger-role","Партия",{});
        arrangerRouting.setComponentID("inspector-arranger-routing");
        arrangerRouting.setTooltip("Smart Voicing presets");
        arrangerRouting.getProperties().set("stripFont",true);
        addChildComponent(arrangerRouting);
        arrangerRouting.onClick=[this]{arrangerMenu(true);};
        const auto changeSettings=[this](bool isTension,std::size_t i){
            auto next=currentArranger();
            if(!next||!arrangerMode.isVisible())return;
            if(isTension)next->settings.tension=static_cast<mrs::SmartVoicingTension>(i+1);
            else next->settings.type=Choices::order[i];
            if(next->input!=mrs::SmartArrangerInput::track){
                next->input=mrs::SmartArrangerInput::track;
                applyArranger(std::move(*next));
                return;
            }
            owner.run([&]{
                if(!owner.app.set_smart_voicing_settings(next->id,next->settings))
                    throw std::runtime_error("Pause playback to change Smart Voicing on this device");
            });
            sync();
        };
        const auto configureChoice=[changeSettings](Choice& button,const char* name,int note,bool isTension,std::size_t i){
            button.setComponentID(juce::String("inspector-arranger-key-")+juce::String(note));
            button.setButtonText(name);
            button.key=keyswitchLabel(note);
            button.setTitle(button.getButtonText()+" "+button.key);
            button.setTooltip(button.getTitle());
            button.setWantsKeyboardFocus(true);
            button.onClick=[changeSettings,isTension,i]{changeSettings(isTension,i);};
        };
        constexpr std::array names{"Closed","Drop 2","Drop 3","Drop 2+4","Spread","Quartal","UST","Cluster","Unison","Octaves","Doubling"};
        constexpr std::array levels{"Clean","Color","Rich"};
        for(std::size_t i=0;i<names.size();++i)
            configureChoice(choices.voicing[i],names[i],mrs::audio::arranger_voicing_key(Choices::order[i]),false,i);
        for(std::size_t i=0;i<levels.size();++i)
            configureChoice(choices.tension[i],levels[i],43+static_cast<int>(i),true,i);
        arrangerRole.onChange=[this]{
            const auto choice=arrangerRole.getSelectedId();
            if(!targetTrack||choice<1||choice>static_cast<int>(arrangerSources.size()))return;
            const auto track=*targetTrack;
            const auto source=arrangerSources[static_cast<std::size_t>(choice-1)];
            owner.run([&]{owner.app.set_track_arranger_part(track,source);});
            sync();
        };
    }

    std::optional<mrs::SmartArranger> currentArranger() const{
        const auto project=owner.project();
        const auto at=std::ranges::find_if(project->smart_arrangers,[&](const auto& value){return value.owner==arrangerOwner;});
        if(at==project->smart_arrangers.end())return {};
        return *at;
    }
    void applyArranger(mrs::SmartArranger value){
        owner.run([&]{owner.app.set_smart_arranger(std::move(value));});
        sync();
    }
    void syncArranger(const mrs::Project& project,const mrs::Track* track){
        const bool studio=!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live;
        const bool instrumentTrack=studio&&track&&track->kind==mrs::TrackKind::instrument&&!project.freeze_for(track->id);
        artMap.setVisible(instrumentTrack);artEdit.setVisible(instrumentTrack);
        artMap.bind(instrumentTrack?track:nullptr);
        const bool midiOwner=studio&&track&&(track->kind==mrs::TrackKind::instrument||track->kind==mrs::TrackKind::midi);
        arrangerOwner=studio&&targetFolder?targetFolder:midiOwner?targetTrack:std::nullopt;
        if(midiOwner&&!targetFolder&&!currentArranger()){
            const auto groupMain=std::ranges::find_if(project.smart_arrangers,[&](const auto& value){
                return value.lead==track->id&&(!track->arranger_part||
                    track->arranger_part==mrs::ArrangerPartSource{value.id,"v1"});
            });
            if(groupMain!=project.smart_arrangers.end())arrangerOwner=groupMain->owner;
        }
        const auto current=currentArranger();
        arranger.setVisible(arrangerOwner.has_value());
        midiHeading.setVisible(arranger.isVisible());
        const auto store=owner.app.services().projects;
        if(openProject.lock()!=store){openArrangers.clear();openProject=store;}
        const bool bass=current&&current->type==mrs::SmartArrangerType::bass;
        const bool expanded=current&&!bass&&std::ranges::find(openArrangers,current->id)!=openArrangers.end();
        arranger.setButtonText(current?label(current->name)+(current->enabled?"":" (Bypass)"):label("+ Добавить"));
        arranger.setToggleState(current&&current->enabled,juce::dontSendNotification);
        arrangerMode.setVisible(current.has_value());
        modeHeading.setVisible(current.has_value());
        bassRecord.setVisible(bass);
        const bool showTiming=current&&current->lead.has_value();
        prelisten.setVisible(showTiming);prelistenLabel.setVisible(showTiming);prelistenBase.setVisible(showTiming);
        if(showTiming){
            prelistenBase.setSelectedId(owner.app.prelisten_division(*current->lead),juce::dontSendNotification);
            prelisten.setEnabled(prelistenBase.getSelectedId()!=mrs::desktop::prelisten_off);
        }
        if(showTiming&&!prelisten.dragging()){
            prelisten.value=owner.app.track_prelisten(*current->lead)/mrs::desktop::max_prelisten;
            showPrelisten(prelisten.value);prelisten.repaint();
        }
        bassLayout.setVisible(bass);
        bassLayout.setSelectedId(bass?(current->bass_root_chromatic?2:1):0,juce::dontSendNotification);
        bassChromatic.setVisible(bass&&!current->bass_root_chromatic);
        if(bass){
            const bool degrees=owner.app.bass_record_degrees(current->id);
            bassRecord.setEnabled(current->enabled&&current->lead.has_value());
            bassRecord.setToggleState(degrees,juce::dontSendNotification);
            bassRecord.setButtonText(label(current->bass_root_chromatic?
                (degrees?"Запись хроматики: вкл.":"Запись хроматики: выкл."):degrees?"Запись по ступеням: вкл.":"Запись по ступеням: выкл."));
            bassChromatic.setToggleState(current->bass_chromatic,juce::dontSendNotification);
            bassChromatic.setButtonText(label(current->bass_chromatic?"Все чёрные клавиши":"Только альтерации"));
        }
        advanced.setVisible(current&&!bass);
        advanced.setButtonText(label(expanded?"− Дополнительно":"+ Дополнительно"));
        arrangerRouting.setVisible(expanded);
        choices.setVisible(expanded);
        if(current){
            arrangerMode.setSelectedId(static_cast<int>(current->type),juce::dontSendNotification);
            arrangerMode.setItemEnabled(2,current->lead&&std::ranges::any_of(project.tracks,[&](const auto& t){
                return t.id==current->lead&&t.kind==mrs::TrackKind::instrument;
            }));
            choices.select(current->settings);
            arrangerRouting.setButtonText(label("Пресеты"));
        }
        const bool part=instrumentTrack&&!current;
        partHeading.setVisible(part);
        arrangerRole.setVisible(part);
        arrangerSources={std::nullopt};
        arrangerRole.clear(juce::dontSendNotification);
        arrangerRole.addItem(label("Свои MIDI-клипы"),1);
        int selected=1;
        if(instrumentTrack){
            for(const auto& instance:project.smart_arrangers)if(instance.type==mrs::SmartArrangerType::smart_voicing)for(int voice=1;voice<=4;++voice){
                arrangerSources.push_back(mrs::ArrangerPartSource{instance.id,"v"+std::to_string(voice)});
                const auto item=static_cast<int>(arrangerSources.size());
                arrangerRole.addItem(label(instance.name)+label(" → Голос ")+juce::String(voice)+(instance.enabled?"":" (Bypass)"),item);
                if(track->arranger_part==arrangerSources.back())selected=item;
            }
            if(track->arranger_part&&selected==1){
                arrangerRole.addItem(label("Не назначено"),static_cast<int>(arrangerSources.size()+1));
                selected=static_cast<int>(arrangerSources.size()+1);
            }
        }
        arrangerRole.setSelectedId(selected,juce::dontSendNotification);
        auto chain=track?owner.chain(track->id):std::vector<mrs::NativeInsert>{};
        if(instrumentTrack)instrument.setButtonText(chain.empty()?"Choose instrument":insertName(chain.front()));
        else if(track&&project.freeze_for(track->id))instrument.setButtonText("Unfreeze");
    }
    static juce::String keyswitchLabel(int note){
        static constexpr std::array names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
        const auto key=juce::String(names[static_cast<std::size_t>(note%12)])+juce::String(note/12-1);
        return key+" / "+juce::String(note);
    }
    struct MidiTool {
        const char* name;
        void (*add)(ChannelInspector&,const mrs::Id&);
    };
    void arrangerInstrumentMenu(){
        if(!arrangerOwner)return;
        if(currentArranger()){arrangerMenu(false);return;}
        static constexpr MidiTool tools[]{
            {"Smart Arranger",[](ChannelInspector& self,const mrs::Id& id){
                self.owner.app.select_smart_voicing_main(id,self.targetTrack);
            }}
        };
        const auto id=*arrangerOwner;
        const auto store=owner.app.services().projects;
        const auto revision=store->state().revision;
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        int index=0;
        for(const auto& tool:tools)menu.addItem(++index,tool.name);
        juce::Component::SafePointer<ChannelInspector> safe(this);
        menu.showMenuAsync(ui::studioPopupOptions(&arranger),[safe,id,store,revision](int item){
            if(!safe||item<1||item>static_cast<int>(std::size(tools))||safe->arrangerOwner!=id||
               safe->owner.app.services().projects!=store||store->state().revision!=revision)return;
            safe->owner.run([&]{tools[item-1].add(*safe,id);});
            safe->sync();
        });
    }
    void instrumentMenu(const mrs::Id& track){
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        const auto chain=owner.chain(track);
        const auto catalog=owner.catalog;
        if(!chain.empty())menu.addItem(1,"Open instrument");
        for(std::size_t index=0;index<catalog.size();++index)
            if(catalog[index].instrument.value_or(false))menu.addItem(static_cast<int>(index)+2,label(catalog[index].name));
        if(menu.getNumItems()==0)menu.addItem(0x7000,"No instruments in the VST browser",false);
        const auto store=owner.app.services().projects;
        const auto revision=store->state().revision;
        juce::Component::SafePointer<ChannelInspector> safe(this);
        menu.showMenuAsync(ui::studioPopupOptions(&instrument),[safe,track,store,revision,chain,catalog](int item){
            if(!safe||!item||safe->owner.app.services().projects!=store||store->state().revision!=revision)return;
            if(item==1){if(!chain.empty())safe->owner.openInsert(track,chain.front().id);}
            else {
                const auto index=static_cast<std::size_t>(item-2);
                if(index>=catalog.size())return;
                const auto selected=std::ranges::find(safe->owner.catalog,catalog[index]);
                if(selected!=safe->owner.catalog.end())
                    safe->owner.dropPlugin(track,static_cast<std::size_t>(selected-safe->owner.catalog.begin()));
            }
        });
    }
    void arrangerMenu(bool presets){
        const auto instance=currentArranger();if(!instance)return;
        const auto project=owner.project();
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        std::vector<std::function<void(ChannelInspector&)>> actions;
        const auto add=[&](juce::PopupMenu& target,juce::String text,bool tick,auto action){
            actions.emplace_back(std::move(action));
            target.addItem(static_cast<int>(actions.size()),text,true,tick);
        };
        if(presets){
            add(menu,"Save Smart Voicing preset...",false,[value=*instance](auto& self){
                const auto bytes=mrs::audio::encode_smart_voicing_preset({value.input,value.settings,value.distribution});
                self.owner.choose(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles|
                    juce::FileBrowserComponent::warnAboutOverwriting,[bytes](const juce::File& file){
                        if(!file.withFileExtension("mrsvoicing").replaceWithText(juce::String::fromUTF8(bytes.c_str())))
                            throw std::runtime_error("Could not save Smart Voicing preset");
                    },"*.mrsvoicing");
            });
            add(menu,"Load Smart Voicing preset...",false,[id=instance->id](auto& self){
                const auto store=self.owner.app.services().projects;
                juce::Component::SafePointer<ChannelInspector> safe(&self);
                self.owner.choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
                    [safe,store,id](const juce::File& file){
                        if(!safe||safe->owner.app.services().projects!=store)return;
                        auto current=safe->currentArranger();
                        if(!current||current->id!=id)return;
                        const auto size=file.getSize();
                        if(size<=0||size>4096)throw std::runtime_error("Invalid Smart Voicing preset size");
                        const auto preset=mrs::audio::decode_smart_voicing_preset(file.loadFileAsString().toStdString());
                        current->input=mrs::SmartArrangerInput::track;current->settings=preset.settings;
                        safe->applyArranger(std::move(*current));
                    },"*.mrsvoicing");
            });
        }else{
            if(instance->type==mrs::SmartArrangerType::smart_voicing)add(menu,"Smart Voicing",instance->input==mrs::SmartArrangerInput::track,[value=*instance](auto& self){
                self.owner.run([&]{self.owner.app.select_smart_voicing_main(value.owner,value.lead);});self.sync();
            });
            if(targetFolder){
                juce::PopupMenu leads;leads.setLookAndFeel(&owner.theme);
                for(const auto& track:project->tracks)if(track.kind==mrs::TrackKind::instrument||track.kind==mrs::TrackKind::midi){
                    add(leads,label(track.name),instance->lead==track.id,[value=*instance,id=track.id](auto& self){
                        self.owner.run([&]{self.owner.app.select_smart_voicing_main(value.owner,id);});self.sync();
                    });
                }
                menu.addSubMenu(label("Ведущая дорожка"),leads,leads.getNumItems()>0);
            }
            add(menu,label("Переименовать..."),false,[value=*instance](auto& self){
                const auto store=self.owner.app.services().projects;
                juce::Component::SafePointer<ChannelInspector> safe(&self);
                self.owner.textDialog("Rename Smart Arranger",label(value.name),[safe,store,value](auto text) mutable{
                    if(!safe||safe->owner.app.services().projects!=store||text.trim().isEmpty())return;
                    auto current=safe->currentArranger();
                    if(!current||current->id!=value.id)return;
                    current->name=text.trim().toStdString();safe->applyArranger(std::move(*current));
                });
            });
            add(menu,"Bypass",!instance->enabled,[value=*instance](auto& self) mutable{
                value.enabled=!value.enabled;self.applyArranger(std::move(value));
            });
            add(menu,label("Удалить Smart Arranger"),false,[id=instance->id](auto& self){
                self.owner.run([&]{self.owner.app.remove_smart_arranger(id);});self.sync();
            });
        }
        const auto store=owner.app.services().projects;const auto revision=store->state().revision;
        juce::Component::SafePointer<ChannelInspector> safe(this);
        menu.showMenuAsync(ui::studioPopupOptions(presets?&arrangerRouting:&arranger),[safe,store,revision,actions=std::move(actions)](int item){
            if(safe&&item>0&&item<=static_cast<int>(actions.size())&&safe->owner.app.services().projects==store&&store->state().revision==revision)
                actions[static_cast<std::size_t>(item-1)](*safe);
        });
    }

    mrs::Track::Mix readMix() const {
        const auto p=owner.project();for(const auto& t:p->tracks)if(targetTrack&&t.id==*targetTrack)return t.mix;return {};
    }
    mrs::Track::Mix adjusted(bool volume,double value) const {
        auto mix=readMix();if(volume)mix.gain=static_cast<float>(std::pow(10.,(-60+72*value)/20));else mix.pan=static_cast<float>(2*value-1);return mix;
    }
    void previewMix(bool volume,double value){
        if(!targetTrack)return;
        const auto mix=adjusted(volume,value);const auto key=volume?mrs::TrackAutomationTarget::volume:mrs::TrackAutomationTarget::pan;
        if(owner.app.write_automation_value(*targetTrack,key,volume?mix.gain:mix.pan,false))return;
        owner.setPreview(targetTrack,mix,owner.project()->master_gain,[this]{return gain.dragging()||pan.dragging();});
    }
    void commitMix(bool volume,double value){
        if(!targetTrack)return;const auto id=*targetTrack;
        owner.run([&]{owner.finishPreview();const auto mix=adjusted(volume,value);
            if(!owner.app.write_automation_value(id,volume?mrs::TrackAutomationTarget::volume:mrs::TrackAutomationTarget::pan,volume?mix.gain:mix.pan,true))
                owner.app.set_track_mix(id,mix);
            owner.app.poll();owner.refresh(true);});
    }
    void insertList(){
        const auto chain=targetTrack?owner.chain(targetTrack):std::vector<mrs::NativeInsert>{};
        const std::size_t start=(targetTrack&&std::any_of(owner.project()->tracks.begin(),owner.project()->tracks.end(),[&](const auto& t){return t.id==*targetTrack&&t.kind==mrs::TrackKind::instrument;}))?std::min(std::size_t{1},chain.size()):0;
        const bool allOff=chain.size()>start&&std::all_of(chain.begin()+static_cast<std::ptrdiff_t>(start),chain.end(),[](const auto& fx){return fx.bypass;});
        const bool mixed=!allOff&&chain.size()>start&&std::any_of(chain.begin()+static_cast<std::ptrdiff_t>(start),chain.end(),[](const auto& fx){return fx.bypass;});
        allPower.setEnabled(chain.size()>start&&!owner.app.recording());allPower.setToggleState(allOff,juce::dontSendNotification);
        allPower.getProperties().set("mrMixedPower",mixed);
        allPower.setTooltip(allOff?"Restore insert FX power states":mixed?"Mixed FX power states — bypass all insert FX":"Bypass all insert FX");
        insertButtons.clear();
        const auto source=targetTrack;const auto store=owner.app.services().projects;
        for(std::size_t slotIndex=start;slotIndex<chain.size();++slotIndex){const auto& fx=chain[slotIndex];
            auto chip=std::make_unique<MixerInsert>(insertName(fx),fx.bypass,fx.full_bypass);const auto slot=fx.id;
            chip->setComponentID("inspector-insert:"+label(slot.value));
            juce::Component::SafePointer<MixerInsert> control(chip.get());
            chip->editor.onClick=[this,slot,control,source]{if(control&&!control->dragged)owner.openInsert(source,slot);};
            chip->beginDrag=[this,slot,control,source,store]{if(!control||owner.isDragAndDropActive()||owner.app.recording())return;
                owner.insertDrag=Desktop::InsertDrag{store,store->state().revision,source,slot};owner.startDragging("mrs-insert:"+label(slot.value),control.getComponent());};
            chip->menu=[this,slot,source](juce::Point<int> point){owner.insertContextMenu(source,slot,point);};
            chip->onPower=[this,slot,source,store](bool ctrl){
                juce::Component::SafePointer<ChannelInspector> safe(this);
                juce::MessageManager::callAsync([safe,source,slot,store,ctrl]{if(!safe||safe->owner.app.services().projects!=store)return;
                    safe->owner.run([&]{auto effects=safe->owner.chain(source);auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& fx){return fx.id==slot;});
                        if(at==effects.end())return;at->toggle_bypass(ctrl);safe->owner.applyChain(source,std::move(effects));});});};
            insertBody.addAndMakeVisible(*chip);insertButtons.push_back(std::move(chip));}
    }
    void sendList(){
        std::vector<mrs::Id> destinations;if(targetTrack){const auto p=owner.project();for(const auto& t:p->tracks)if(t.id==*targetTrack)for(const auto& send:t.sends)destinations.push_back(send.bus);}
        if(destinations!=sendDestinations){
            for(auto& row:sendButtons)row->abort();sendButtons.clear();sendDestinations=destinations;
            const auto source=targetTrack;const auto store=owner.app.services().projects;
            if(source)for(const auto& bus:destinations){
                auto row=std::make_unique<ui::SendLevel>();juce::Component::SafePointer<ui::SendLevel> control(row.get());
                row->setComponentID("inspector-send:"+label(bus.value));
                row->preview=[this,control,source,bus](float value){owner.setSendPreview(*source,bus,value,[control]{return control&&control->dragging();});};
                row->cancel=[this]{owner.cancelPreview();};
                row->commit=[this,source,bus](float value){owner.run([&]{owner.finishPreview();const auto p=owner.project();
                    for(const auto& t:p->tracks)if(t.id==*source)for(std::size_t i=0;i<t.sends.size();++i)if(t.sends[i].bus==bus){owner.app.set_send_gain(*source,i,value);return;}
                    owner.cancelPreview();});};
                row->menu=[this,control,source,bus]{owner.run([&]{owner.sendsMenu(*source,bus,control.getComponent());});};
                row->toggleBypass=[this,source,bus,store]{
                    juce::Component::SafePointer<ChannelInspector> safe(this);
                    juce::MessageManager::callAsync([safe,source,bus,store]{if(!safe||safe->owner.app.services().projects!=store)return;
                        safe->owner.run([&]{safe->owner.cancelPreview();const auto p=safe->owner.project();
                            for(const auto& t:p->tracks)if(t.id==*source)for(std::size_t i=0;i<t.sends.size();++i)if(t.sends[i].bus==bus){safe->owner.app.set_send_bypassed(*source,i,!t.sends[i].bypass);return;}});});};
                sendBody.addAndMakeVisible(*row);sendButtons.push_back(std::move(row));}}
        if(sendButtons.size()!=destinations.size()){sendDestinations.clear();return;}
        const auto p=owner.project();for(std::size_t i=0;i<destinations.size();++i){juce::String name="Missing send";
            for(const auto& t:p->tracks)if(t.id==destinations[i])name=label(t.name);
            if(targetTrack)for(const auto& t:p->tracks)if(t.id==*targetTrack)for(const auto& send:t.sends)if(send.bus==destinations[i])sendButtons[i]->sync(name,send.gain,send.bypass);}
        addSend.setEnabled(destinations.size()<8);
    }
    Desktop& owner;
    std::shared_ptr<NativeEditorSpace> spaceBridge;
    std::optional<mrs::Id> targetTrack,targetFolder,tempoSelection;
    juce::Label heading,detail,insertsLabel,sendsLabel,stretchLabel;
    juce::ComboBox stretchMode;
    juce::TextButton sourceTempo;
    std::optional<mrs::Id> arrangerOwner;
    std::vector<std::optional<mrs::ArrangerPartSource>> arrangerSources;
    juce::Label modeHeading,midiHeading,partHeading;
    juce::TextButton advanced;
    std::weak_ptr<mrs::IProjectStore> openProject;
    std::vector<mrs::Id> openArrangers;
    Choices choices;
    juce::ComboBox arrangerRole,arrangerMode,bassLayout;
    juce::TextButton bassRecord,bassChromatic;
    Handle prelisten{false};
    juce::Label prelistenLabel;
    juce::ComboBox prelistenBase;
    void showPrelisten(double value){
        prelistenLabel.setText("Pre-listen",juce::dontSendNotification);
        prelisten.setTooltip("Pre-listen +"+juce::String(value*mrs::desktop::max_prelisten,2)+"%");
    }
    ArticulationPicker artMap{owner};
    juce::TextButton artEdit;
    juce::TextButton arrangerRouting{"Parts / Setup"};
    Handle gain{false},pan{false};
    MixAutomationDisplay mixAutomationDisplay;
    juce::TextButton mute{"M"},solo{"S"},output{"Out: Master"},instrument{"Instrument"},arranger{"Smart Arranger"},
        addInsert{"+ Insert"},addSend{"+ Send"},linkBus{"Create and link Bus"},folderMenu{"..."};
    InsertPowerButton allPower;
    juce::Viewport insertViewport,sendViewport;
    juce::Component insertBody,sendBody;
    std::vector<std::unique_ptr<MixerInsert>> insertButtons;
    std::vector<std::unique_ptr<ui::SendLevel>> sendButtons;
    std::vector<mrs::Id> sendDestinations;
};

Desktop::Desktop(bool test,bool startAtHome,bool liveApplication):standaloneLive(liveApplication),theme(!liveApplication),testing(test){
    if(!standaloneLive)(void)studioBackgrounds();
#ifdef MRS_HAS_ARA
    juce::Component::SafePointer<Desktop> araOwner(this);
    app.set_ai_ara_editor_handler([araOwner](mrs::Id id){if(!araOwner)throw std::runtime_error("Editor owner closed");const auto p=araOwner->project();const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==id;});if(c==p->clips.end())throw std::runtime_error("ARA target changed");araOwner->selectedClip=id;araOwner->selectedTrack=c->track;araOwner->openAra(id);araOwner->refresh();},[araOwner](mrs::Id id){if(araOwner){const auto p=araOwner->project();const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==id;});if(c!=p->clips.end())araOwner->closeAra(c->source);}});
#endif
    getProperties().set("mrPopupRoot",true);setLookAndFeel(&theme);setWantsKeyboardFocus(true);setTitle(standaloneLive?"MR Live":"Moon River Studio workspace");setFocusContainerType(FocusContainerType::keyboardFocusContainer);
    const auto config=juce::File(juce::SystemStats::getEnvironmentVariable("LOCALAPPDATA",juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getFullPathName())).getChildFile("MoonRiverStudio");
    viewFile=path(config.getChildFile(standaloneLive?"mr-live-view.json":"juce-view.json"));prefsFile=path(config.getChildFile(standaloneLive?"mr-live-preferences.json":"juce-preferences.json"));cacheFile=path(config.getChildFile("vst3.cache"));
#ifdef MRS_HAS_ARA
    if(!testing)araCatalogFile=path(config.getChildFile("ara-catalog.json"));
    if(!testing)try{loadAraCatalog();}catch(const std::exception& e){message=label(e.what());}
#endif
    if(!testing)try{const auto readPrefs=std::filesystem::exists(prefsFile)?prefsFile:path(config.getChildFile("desktop.cfg"));std::ifstream in(readPrefs,std::ios::binary);if(in){std::string bytes((std::istreambuf_iterator<char>(in)),{});prefs=mrs::desktop::decode_preferences(bytes);}
        catalog=mrs::processing::load_vst3_cache(cacheFile);}catch(const std::exception& e){message=label(e.what());}
    if(!testing)try{juce::File file(juce::String(viewFile.wstring().c_str()));if(file.existsAsFile())view=ViewSettings::decode(file.loadFileAsString());}catch(const std::exception& e){message=label(e.what());}
    sidebar=view.sidebar;browserWidth=view.browserWidth;snap=view.snap;inspectorVisible=view.channelInspector;
    if(view.cabRoot.isNotEmpty())app.set_cab_root(path(juce::File(view.cabRoot)),view.cabManifest.toStdString());
    if(view.reverbRoot.isNotEmpty())app.set_reverb_root(path(juce::File(view.reverbRoot)));
    projectSessionStarted=testing&&!startAtHome&&!standaloneLive;if(projectSessionStarted)app.demo();else app.new_project();resetDevice();
    app.set_stretch_workers(static_cast<unsigned>(view.timePitchWorkers));
    app.set_click_settings(prefs.click);
    app.set_ai_permissions(prefs.ai);
    arrangement=std::make_unique<Arrangement>(*this);browser=std::make_unique<Browser>(*this);
    channelInspector=std::make_unique<ChannelInspector>(*this);addChildComponent(*channelInspector);
    // Normal Studio/Live/Release startup uses the user-approved v1 layout.
    // This is embedded in the binary and has no filesystem/Hot Reload dependency.
    restoreBundledTrackHeaderLayout();
    addAndMakeVisible(browserDivider);browserDivider.setTitle("Resize browser");browserDivider.setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);browserDivider.addMouseListener(this,false);
    addAndMakeVisible(mixerDivider);mixerDivider.setTitle("Resize mixer");mixerDivider.setMouseCursor(juce::MouseCursor::UpDownResizeCursor);mixerDivider.addMouseListener(this,false);
    for(auto* c:{static_cast<juce::Component*>(&menu),static_cast<juce::Component*>(arrangement.get()),static_cast<juce::Component*>(browser.get()),static_cast<juce::Component*>(&mixerViewport)})addAndMakeVisible(c);
    mixerBody.addMouseListener(this,false);mixerViewport.setViewedComponent(&mixerBody,false);mixerViewport.setScrollBarsShown(false,true);
    addAndMakeVisible(projectTitle);projectTitle.setJustificationType(juce::Justification::centred);projectTitle.setInterceptsMouseClicks(false,false);projectTitle.setFont(theme.font(13));
    for(auto* component:{static_cast<juce::Component*>(&audioCpuBar),static_cast<juce::Component*>(&cpuReadout),static_cast<juce::Component*>(&latencyReadout)})addAndMakeVisible(component);
    addChildComponent(shellStatus);addChildComponent(shellTime);shellStatus.setComponentID("shell-transport-state");shellStatus.setTitle("Transport and device status");shellStatus.setInterceptsMouseClicks(false,false);shellTime.setComponentID("shell-time");shellTime.setTitle("Transport position in seconds");shellTime.setInterceptsMouseClicks(false,false);
    cpuReadout.setFont(theme.font(12));latencyReadout.setFont(theme.font(12));
    for(auto* field:{&projectKeyButton,&tempoReadout,&meterReadout})addAndMakeVisible(*field);
    projectKeyButton.setComponentID("project-key");projectKeyButton.setTitle("Key at playhead");
    tempoReadout.setComponentID("project-tempo");tempoReadout.setTitle("Tempo at playhead");
    meterReadout.setComponentID("project-meter");meterReadout.setTitle("Meter at playhead");
    projectKeyButton.setTooltip("Edit the active key point");
    tempoReadout.setTooltip("Edit the active tempo point (pause or stop; loop off)");
    meterReadout.setTooltip("Edit the active meter point (pause or stop; loop off)");
    projectKeyButton.open=[this]{run([&]{refreshMusicalContext();arrangement->keys->edit(displayedMusical.key_point,displayedMusical.key_point.bar,&projectKeyButton);});};
    tempoReadout.open=[this]{run([&]{refreshMusicalContext();arrangement->tempos->edit(displayedMusical.tempo,displayedMusical.tempo.tick,{},&tempoReadout);});};
    meterReadout.open=[this]{run([&]{refreshMusicalContext();arrangement->meters->edit(displayedMusical.meter,displayedMusical.meter.bar,{},&meterReadout);});};
    cpuReadout.setTitle("Audio CPU load percent");audioCpuBar.setTitle("Audio processing budget usage");latencyReadout.setTitle("Device input and output latency in milliseconds");
    cpuReadout.setDescription("Audio callback CPU load as a percentage of the buffer processing deadline; not whole-computer CPU usage.");
    latencyReadout.setDescription("Driver-reported input/output latency. Plugin delay compensation is shown separately as PDC.");
    audioCpuBar.setPercentageDisplay(false);audioCpuBar.setColour(juce::ProgressBar::backgroundColourId,juce::Colour(0xff121619));
    updatePerformance(app.device_status(),false);
    for(auto* b:{&play,&pause,&stop,&record,&previous,&next,&loop,&editButton,&mixButton,&brows,&inspectorButton,&addTrack,&addBus,&undo,&redo,&split,&duplicate,&remove,&zoomIn,&zoomOut,&fit,&snapButton})addAndMakeVisible(b);
    auto bind=[this](juce::TextButton& b,int cmd){b.onClick=[this,cmd]{action(cmd);};};
    bind(play,30);bind(pause,31);bind(stop,32);bind(record,33);bind(previous,34);bind(next,35);bind(loop,36);
    addAndMakeVisible(pointerTool);addAndMakeVisible(knifeTool);pointerTool.getProperties().set("mrHostIcon","tool_pointer");knifeTool.getProperties().set("mrHostIcon","tool_split");split.getProperties().set("mrHostIcon","tool_split");pointerTool.setTooltip("Pointer (1)");knifeTool.setTooltip("Split (3): click a clip, chord or section");pointerTool.onClick=[this]{setKnifeMode(false);};knifeTool.onClick=[this]{setKnifeMode(true);};pointerTool.setToggleState(true,juce::dontSendNotification);for(auto* tool:{&pointerTool,&knifeTool,&duplicate})tool->getProperties().set("mrSmallToolbarIcon",true);
    for(auto item:{std::pair{&undo,"action_undo"},std::pair{&redo,"action_redo"},std::pair{&duplicate,"action_duplicate"},std::pair{&zoomIn,"action_zoom_in"},std::pair{&zoomOut,"action_zoom_out"},std::pair{&fit,"action_fit"},std::pair{&snapButton,"action_snap"},std::pair{&clickButton,"metronome"},std::pair{&countButton,"count_off"}}){item.first->getProperties().set("mrHostIcon",item.second);item.first->getProperties().set("mrSmallToolbarIcon",true);}
    bind(addTrack,20);bind(addBus,21);bind(undo,10);bind(redo,11);bind(split,24);bind(duplicate,45);bind(remove,25);duplicate.setComponentID("duplicate-clip");duplicate.setTooltip("Duplicate (D)");
    for(auto* b:{&clickButton,&countButton}){addAndMakeVisible(b);b->setTitle(b==&clickButton?"Toggle metronome":"Toggle recording count-in");b->setTooltip("Toggle on/off. Settings: Transport → Metronome / count-in");}
    clickButton.onClick=[this]{action(503);};countButton.onClick=[this]{action(504);};
    editButton.onClick=[this]{run([&]{toggleEditor();});};
    mixButton.onClick=[this]{setWorkspace(app.workspace()==mrs::desktop::Workspace::mix?mrs::desktop::Workspace::arrange:mrs::desktop::Workspace::mix);};
    brows.onClick=[this]{sidebar=!sidebar;resized();repaint();};
    inspectorButton.onClick=[this]{toggleInspector();};
    inspectorButton.setToggleState(inspectorVisible,juce::dontSendNotification);
    zoomIn.onClick=[this]{arrangement->zoom(1.25);};zoomOut.onClick=[this]{arrangement->zoom(.8);};fit.onClick=[this]{arrangement->fit();};
    snapButton.setButtonText(snap ? "Snap smart" : "Snap off");snapButton.setToggleState(snap,juce::dontSendNotification);
    arrangement->trackHeight=view.trackHeight;arrangement->pixelsPerSecond=view.pixelsPerSecond;
    addAndMakeVisible(navigationMode);navigationMode.addItem("Sections",1);navigationMode.addItem("Markers",2);navigationMode.setSelectedId(1,juce::dontSendNotification);navigationMode.setTitle("Navigation target");navigationMode.setComponentID("navigation-mode");
    previous.onClick=[this]{action(navigationMode.getSelectedId()==2?48:34);};next.onClick=[this]{action(navigationMode.getSelectedId()==2?49:35);};
    navigationMode.onChange=[this]{const bool markers=navigationMode.getSelectedId()==2;previous.setTooltip(markers?"Previous marker":"Previous section");next.setTooltip(markers?"Next marker":"Next section");};
    int focus=1;for(auto* b:{&undo,&redo,&addTrack,&addBus,&split,&duplicate,&remove,&zoomIn,&zoomOut,&fit,&snapButton,&play,&pause,&stop,&record,&previous,&next,&loop,&editButton,&mixButton,&brows,&inspectorButton}){b->setTitle(b->getButtonText());b->setTooltip(b->getButtonText());b->setExplicitFocusOrder(focus++);}
    loop.setTitle("Toggle loop");loop.setTooltip("Toggle loop. Shift-drag on the ruler to select a range.");
    inspectorButton.setTitle("Channel inspector");inspectorButton.setTooltip("Show or hide the channel inspector, left of the Arrange channels");
    snapControl.menu=[this]{
        juce::PopupMenu menu;
        menu.addItem(1,"Snap to Events",true,snapEvents);
        menu.showMenuAsync(studioPopupOptions(&snapButton),[safe=juce::Component::SafePointer<Desktop>(this)](int id){
            if(safe && id==1)safe->snapEvents=!safe->snapEvents;
        });
    };
    snapButton.setTitle("Smart snap");snapButton.setTooltip(snap?"Snap enabled":"Snap disabled");snapButton.onClick=[this]{snap=!snap;snapButton.setButtonText(snap ? "Snap smart" : "Snap off");snapButton.setToggleState(snap,juce::dontSendNotification);snapButton.setTooltip(snap?"Snap enabled":"Snap disabled");};
    setSize(1400,850);refresh(true);setWorkspace(standaloneLive?mrs::desktop::Workspace::live:testing?mrs::desktop::Workspace::mix:prefs.workspace==mrs::desktop::Workspace::live?mrs::desktop::Workspace::arrange:prefs.workspace);
    liveWorkspace=std::make_unique<LiveWorkspace>(*this);addChildComponent(*liveWorkspace);
    home=std::make_unique<ProjectHome>(*this);addChildComponent(*home);if(!standaloneLive&&(!testing||startAtHome)){showProjectHome(true);if(!testing)home->rescan();}if(standaloneLive){liveDocument.emplace();prepareLiveInterface(true);showProjectHome(false);liveEmptyRevision=std::pair{app.services().projects->state().revision,app.graphs()->state().revision};}startTimerHz(30);
}
Desktop::~Desktop(){
    midiControlTimer.reset();
    articulationWindows.clear();
    preferencesWindow.reset();
    exportWindow.reset(); // joins offline worker before Application/theme retirement
#if defined(MRS_PROJECT_IMPORT_UI)
    projectImportStop.request_stop();
    if(auto* alert=projectImportDialog.getComponent())delete alert;
#endif
#if defined(MRS_TRANSCRIPTION_UI)
    closeTranscription(*this);
#endif
    separationWindow.reset();separationJob.reset();
    separationModelsWindow.reset();
    araDockResizeFrame={};pendingAraDockHeight.reset();resizingAraDock=nullptr;
#ifdef MRS_HAS_ARA
    *araScanCancel=true;
#endif
setAssetDesign(false);setShellDesign(false);juce::PopupMenu::dismissAllActiveMenus();try{saveSettings();}catch(...){}stopTimer();*scanCancel=true;chooser.reset();closeEditors();dockedEditor.reset();home.reset();liveWorkspace.reset();
    if(scanner.valid())scanner.wait();setLookAndFeel(nullptr);mixerViewport.setViewedComponent(nullptr,false);}
void Desktop::run(std::function<void()> f){if(app.export_active())return;try{message.clear();performAraOperation(*this,f);if(!app.recording()){recordingPreview.clear();audioRecordingPreview.clear();}else if(recordingPreview.empty()&&audioRecordingPreview.empty())updateRecordingPreview();refresh();}catch(const std::exception& e){mrs::diagnostics::event(std::string("ui_error ")+e.what());refresh();message=label(e.what());repaint();}}
void Desktop::resetDevice(){visualTransport.reset();lastDisplayState={};lastVisualSample=0;app.connect(mrs::audio::make_offline_device(),{0,project()->sample_rate,128,{}, {0,1}});}
mrs::audio::RealtimeState Desktop::displayState() const noexcept{app.engine()->try_state(lastDisplayState);return lastDisplayState;}
double Desktop::visualSample(){const auto* engine=app.engine().get();if(liveDocument&&liveDocument->projects.empty()&&liveRuntimeToken&&engine->performance_status().token!=liveRuntimeToken){visualTransport.reset();return lastVisualSample=0;}if(engine!=visualEngine){visualEngine=engine;visualTransport.reset();}mrs::audio::RealtimeState state;if(!engine->try_state(state))return lastVisualSample;return lastVisualSample=visualTransport.sample(state,project()->sample_rate,juce::Time::getMillisecondCounterHiRes());}
double Desktop::visualTick(){const auto p=project();double sample=visualSample(),tick=0;for(std::size_t i=0;i<p->time.tempos.size();++i){const auto& tempo=p->time.tempos[i];const double perTick=60.*p->sample_rate/(tempo.bpm*mrs::ppq);if(i+1==p->time.tempos.size())return tick+sample/perTick;const double length=static_cast<double>(p->time.tempos[i+1].tick-tempo.tick),frames=length*perTick;if(sample<frames)return tick+sample/perTick;sample-=frames;tick+=length;}return 0;}
void Desktop::showProjectHome(bool visible){if(!home||(standaloneLive&&visible))return;homeVisible=visible;if(!visible)projectSessionStarted=true;for(auto* child:getChildren())if(child!=home.get())child->setVisible(!visible);home->setVisible(visible);if(visible){closeEditors();home->toFront(false);}resized();repaint();}
void Desktop::editProjectTempos(const mrs::TimeMap& time,std::vector<mrs::TempoPoint> values){
    if(standaloneLive||app.workspace()==mrs::desktop::Workspace::live){
        app.set_tempos(time,std::move(values));
        return;
    }
    const auto previousTempos=time.tempos;
    app.edit_project_tempos(time,std::move(values),view.followTempo);
    if(view.followTempo&&!project()->video.empty()&&previousTempos!=project()->time.tempos)
        message="Follow Tempo: video speed is unchanged. Check audio/video sync.";
}
void Desktop::saveSettings(){if(testing)return;
    prefs.workspace=app.workspace();view.sidebar=sidebar;view.browserWidth=browserWidth;view.snap=snap;view.channelInspector=inspectorVisible;
    if(arrangement){view.trackHeight=arrangement->trackHeight;view.pixelsPerSecond=arrangement->pixelsPerSecond;}
    // Preference persistence must never abort the action that triggered it: a protected or
    // read-only Documents folder used to make project opening look broken.
    try{
        publishSettings(juce::File(juce::String(prefsFile.wstring().c_str())),label(mrs::desktop::encode_preferences(prefs)));
        publishSettings(juce::File(juce::String(viewFile.wstring().c_str())),view.encode());
    }catch(const std::exception& e){mrs::diagnostics::event(std::string("settings_write_failed ")+e.what());}
}
void Desktop::remember(){if(standaloneLive&&liveFile.existsAsFile())view.lastLiveShow=liveFile.getFullPathName();if(testing)return;mrs::desktop::remember_project(prefs,path(documentFile()));saveSettings();}
void Desktop::reconnectDevice(bool session){if(testing||(!session&&!prefs.reconnect_audio)||prefs.device_name.empty())return;
#ifdef MRS_HAS_ASIO
    auto device=mrs::audio::make_asio_device();auto infos=device->enumerate();
    auto found=std::find_if(infos.begin(),infos.end(),[&](const auto& info){return info.name==prefs.device_name;});
    if(found==infos.end())throw std::runtime_error("Saved ASIO device unavailable; running offline. Review Audio settings.");
    if(!view.deviceChannels.isEmpty()&&view.deviceChannels!=deviceLayout(*found))
        throw std::runtime_error("ASIO channel names changed; running offline. Review Audio settings.");
    mrs::audio::DeviceConfig config{found->index,project()->sample_rate,prefs.buffer,{},prefs.outputs,prefs.processing_workers,prefs.process_buffer_frames};
    if(!view.inputs.trim().isEmpty())config.inputs=mrs::desktop::parse_outputs(view.inputs.toStdString());
    else if(prefs.monitor_input>=0)config.inputs={prefs.monitor_input};
    try{
        app.connect(std::move(device),config);prefs.rate=config.sample_rate;saveSettings();
        if(standaloneLive&&liveDocument)syncAutomaticLiveMonitoring();
    }catch(...){resetDevice();throw;}
#endif
}
void Desktop::openFile(const juce::File& f){if(!standaloneLive&&!testing&&f.hasFileExtension("mrlive")){launchLive(f,false);return;}if(standaloneLive&&!f.hasFileExtension("mrlive"))throw std::runtime_error("MR Live opens .mrlive show documents");mrs::diagnostics::event("project_open_begin "+f.getFullPathName().toStdString());const bool session=app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected";closeEditors();cancelPreview();if(f.hasFileExtension("mrlive")){
    auto nextLease=(!liveShowLease||!liveShowLease->matches(f))?std::make_unique<live::LiveShowLease>(f):nullptr;
    auto showState=LiveDocument::read(f);if(standaloneLive&&!showState.projects.empty())throw std::runtime_error("This development show uses obsolete Studio project references");
    if(showState.active>=0)app.open_project(path(showState.projects.at(static_cast<std::size_t>(showState.active))));else app.new_project(session?prefs.rate:48000);
    livePlaybackItem.clear();livePlaybackFile.clear();liveDocument=std::move(showState);liveFile=f;if(nextLease)liveShowLease=std::move(nextLease);prepareLiveInterface(true);app.workspace(mrs::desktop::Workspace::live);
}else{const bool leavingLive=liveDocument.has_value()||app.workspace()==mrs::desktop::Workspace::live;app.open_project(path(f));liveDocument.reset();liveFile=juce::File();liveShowLease.reset();prepareLiveInterface(false);if(leavingLive)app.workspace(mrs::desktop::Workspace::arrange);}
resetDevice();selectedClip.reset();selectedTrack.reset();remember();refresh(true);arrangement->fit();showProjectHome(false);reconnectDevice(session);if(liveDocument&&liveDocument->active<0)liveEmptyRevision=std::pair{app.services().projects->state().revision,app.graphs()->state().revision};else liveEmptyRevision.reset();mrs::diagnostics::event("project_open_end");}
bool Desktop::transientLiveRuntime() const{
    if(!standaloneLive || !liveDocument || !liveDocument->projects.empty())return false;
    const auto p=project();const auto trackIds=liveInputTracks();const auto& sources=app.playback_sources();
    if(trackIds.size()!=liveChannelTracks.size() || !p->master_inserts.empty() || p->tracks.size()!=sources.size()+trackIds.size())return false;
    for(std::size_t i=0;i<sources.size();++i)if(p->tracks[i].id!=sources[i].track)return false;
    return true;
}
bool Desktop::songDirty() const{
    if(transientLiveRuntime()) return false;
    if(liveDocument&&liveDocument->active<0&&liveEmptyRevision&&
       liveEmptyRevision->first==app.services().projects->state().revision&&
       liveEmptyRevision->second==app.graphs()->state().revision)return false;
    return app.dirty();
}
juce::File Desktop::documentFile() const{return liveDocument?liveFile:juce::File(juce::String(app.path().wstring().c_str()));}
void Desktop::createLive(const juce::File& requested){
    if(!standaloneLive&&!testing){launchLive(requested.withFileExtension("mrlive"),true);return;}
    const auto selected=requested.withFileExtension("mrlive");
    const auto name=selected.getFileNameWithoutExtension();
    if(name.trim().isEmpty() || name=="." || name=="..")
        throw std::runtime_error("Choose a Show name");
    const auto root=selected.getParentDirectory().getFileName()==name
        ? selected.getParentDirectory() : selected.getParentDirectory().getChildFile(name);
    const auto file=root.getChildFile(selected.getFileName());
    // A named Show owns its directory. Never overwrite a previous Show or
    // adopt a folder that may already contain unrelated user files.
    if(selected.exists() || root.exists())
        throw std::runtime_error("Show destination exists; choose a new Show name");
    LiveDocument showState;showState.title=name;showState.managedMedia=true;showState.ensureInterface(LiveLayout().defaults);
    if(app.recording())throw std::runtime_error("Stop recording before creating a new show");
    std::filesystem::create_directories(path(root.getParentDirectory()));
    if(!std::filesystem::create_directory(path(root)))
        throw std::runtime_error("Show destination exists; choose a new Show name");
    const auto media=root.getChildFile("Media");
    bool madeMedia=false;
    std::unique_ptr<live::LiveShowLease> nextLease;
    try {
        nextLease=std::make_unique<live::LiveShowLease>(file);
        madeMedia=std::filesystem::create_directory(path(media));
        if(!madeMedia)throw std::runtime_error("Cannot create Show Media directory");
        showState.write(file);
    } catch (...) {
        // Remove only our empty directories. Never delete an existing file,
        // even if an external process has written into the new directory.
        std::error_code ec;
        if(madeMedia)std::filesystem::remove(path(media),ec);
        std::filesystem::remove(path(root),ec);
        throw;
    }
    const bool session=app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected";
    closeEditors();cancelPreview();app.new_project(session?prefs.rate:48000);liveDocument=std::move(showState);liveFile=file;liveShowLease=std::move(nextLease);prepareLiveInterface(true);
    resetDevice();app.workspace(mrs::desktop::Workspace::live);remember();refresh(true);showProjectHome(false);reconnectDevice(session);
    liveEmptyRevision=std::pair{app.services().projects->state().revision,app.graphs()->state().revision};
}
void Desktop::selectLiveProject(int index){
    if(standaloneLive)throw std::runtime_error("Studio project loading is not a MR Live workflow");
    if(!liveDocument)throw std::runtime_error("No MR Live show is open");
    const auto file=liveDocument->projects.at(static_cast<std::size_t>(index));
    const bool session=app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected";
    closeEditors();cancelPreview();app.open_project(path(file));resetDevice();liveDocument->active=index;
    if(liveDocument->interfaceState.isObject()&&liveDocument->projectFor(liveDocument->interfaceState["currentItem"].toString())!=index)for(const auto& [id,binding]:liveDocument->itemProjects)if(binding==index){live::put(liveDocument->interfaceState,"currentItem",id);break;}
    updateLiveDirty();++liveUiRevision;
    selectedClip.reset();selectedTrack.reset();refresh(true);reconnectDevice(session);
}
void Desktop::addLiveProject(const juce::File& file){
    if(standaloneLive)throw std::runtime_error("Studio project loading is not a MR Live workflow");
    if(!liveDocument||!file.hasFileExtension("mrsproject"))throw std::runtime_error("Select a Studio project for this show");
    if(liveDocument->projects.size()>=1024)throw std::runtime_error("Too many project references");
    const bool session=app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected";
    closeEditors();cancelPreview();app.open_project(path(file));resetDevice();
    liveDocument->ensureInterface(LiveLayout().defaults);liveDocument->projects.push_back(file);liveDocument->active=static_cast<int>(liveDocument->projects.size())-1;
    const auto itemId=live::addItem(liveDocument->interfaceState,LiveDocument::projectLabel(file));live::insertEntry(liveDocument->interfaceState,itemId);live::put(liveDocument->interfaceState,"currentItem",itemId);liveDocument->itemProjects[itemId]=liveDocument->active;liveUndo.clearUndoHistory();updateLiveDirty();++liveUiRevision;
    selectedClip.reset();selectedTrack.reset();refresh(true);reconnectDevice(session);
}
void Desktop::reportSaveError(const juce::String& reason){
    message=reason;mrs::diagnostics::event("ui_save_error "+reason.toStdString());repaint();
    if(standaloneLive&&!testing){
        auto* alert=new StudioAlertWindow(*this,"Cannot save MR Live show",reason,juce::MessageBoxIconType::WarningIcon);
        alert->addButton("OK",1,juce::KeyPress(juce::KeyPress::returnKey));
        alert->enterModalState(true,nullptr,true);
    }
}
void Desktop::saveFile(const juce::File& f) try {
    const bool transientInputOnly=transientLiveRuntime();
    // A transient Live Input track is NOT an MRS project link. Save only its
    // explicitly captured show profile; never create a Studio song on Save.
    if(standaloneLive&&songDirty()&&!transientInputOnly)
        throw std::runtime_error("Cannot save audio changes in this development build");
    if(liveDocument){
        auto showState=liveDocument->clone();captureLiveInputs(showState.interfaceState);auto file=f.withFileExtension("mrlive");
        auto nextLease=(!liveShowLease||!liveShowLease->matches(file))?std::make_unique<live::LiveShowLease>(file):nullptr;
        if(songDirty()&&!transientInputOnly){
            liveDirty=true; // Keep unsaved references pending if publishing the show fails.
            auto song=app.path();
            if(song.empty()){
                auto candidate=file.getSiblingFile(file.getFileNameWithoutExtension()+" song.mrsproject");
                candidate=candidate.getNonexistentSibling();song=mrs::desktop::project_folder_file(path(candidate));
                if(std::filesystem::exists(song))throw std::runtime_error("Song destination exists; choose another show filename with Save as");
            }
            app.save_project(song);const juce::File saved(juce::String(app.path().wstring().c_str()));
            if(showState.active<0){showState.projects.push_back(saved);showState.active=static_cast<int>(showState.projects.size())-1;
                auto itemId=showState.interfaceState["currentItem"].toString();if(itemId.isEmpty()){itemId=live::addItem(showState.interfaceState,LiveDocument::projectLabel(saved));live::insertEntry(showState.interfaceState,itemId);live::put(showState.interfaceState,"currentItem",itemId);}showState.itemProjects[itemId]=showState.active;
            }
            else showState.projects.at(static_cast<std::size_t>(showState.active))=saved;
        }
        if(showState.active<0&&!app.path().empty()){
            showState.projects.emplace_back(juce::String(app.path().wstring().c_str()));showState.active=static_cast<int>(showState.projects.size())-1;
            auto itemId=showState.interfaceState["currentItem"].toString();if(itemId.isEmpty()){itemId=live::addItem(showState.interfaceState,LiveDocument::projectLabel(juce::File(juce::String(app.path().wstring().c_str()))));live::insertEntry(showState.interfaceState,itemId);live::put(showState.interfaceState,"currentItem",itemId);}showState.itemProjects[itemId]=showState.active;
        }
        const bool bindingsChanged=showState.itemProjects!=liveDocument->itemProjects;showState.write(file);if(bindingsChanged)liveUndo.clearUndoHistory();liveDocument=std::move(showState);liveFile=file;if(nextLease)liveShowLease=std::move(nextLease);liveSavedSnapshot=liveDocument->savedComparisonSnapshot();liveSavedPluginEdits=app.plugin_edit_revision();updateLiveDirty();++liveUiRevision;remember();refresh();return;
    }
    auto destination=path(f);if(destination!=app.path())destination=mrs::desktop::project_folder_file(destination);app.save_project(destination);remember();refresh();
    if(!standaloneLive&&home)home->capture(documentFile(),*arrangement);}
catch(const std::exception& error){
    reportSaveError(juce::String::fromUTF8(error.what()));
    throw; // Callers must retain dirty state and stop pending close/open actions.
}
void Desktop::saveVersion(const juce::String& name){
    if(standaloneLive||liveDocument)throw std::runtime_error("Save as Version is available for Studio projects only");
    const auto version=app.create_project_version(std::filesystem::path(name.trim().toWideCharPointer()));
    const juce::File file(juce::String(version.wstring().c_str()));
    if(home)home->capture(file,*arrangement);
    openFile(file);
    message="Saved new version: "+file.getFileNameWithoutExtension();
}
void Desktop::saveLiveAs(const juce::File& requested) try {
    if(!standaloneLive||!liveDocument)throw std::runtime_error("Open a native Show first");
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing||
       livePlaybackLoading||livePendingItem.isNotEmpty()||liveAutoToken)
        throw std::runtime_error("Stop Playback and finish the Item switch before Save As");
    if(songDirty()&&!transientLiveRuntime())
        throw std::runtime_error("Cannot save unsupported audio changes in a native Show");
    auto candidate=liveDocument->clone();
    captureLiveInputs(candidate.interfaceState);
    if(candidate.managedMedia && liveFile!=juce::File()) {
        const auto parent=liveFile.getParentDirectory();
        const auto selected=requested.withFileExtension("mrlive");
        const auto root=selected.getParentDirectory().getFileName()==selected.getFileNameWithoutExtension()
            ? selected.getParentDirectory():selected.getParentDirectory().getChildFile(selected.getFileNameWithoutExtension());
        const auto source=std::filesystem::weakly_canonical(path(parent));
        const auto target=std::filesystem::weakly_canonical(path(root));
        const auto relative=target.lexically_relative(source);
        if(source==target||(!relative.empty()&&!relative.is_absolute()&&*relative.begin()!=".."))
            throw std::runtime_error("Save As must create an independent Show outside the current Show folder");
    }
    const auto file=live::writeManagedShowCopy(candidate,requested);
    // A different Show owns a different Undo/preload session. Use the existing
    // Open lifecycle so no historical edit can restore a path into the source.
    openFile(file);
} catch(const std::exception& error) {
    reportSaveError(juce::String::fromUTF8(error.what()));
    throw;
}
void Desktop::importFiles(const juce::StringArray& files){closeEditors();std::vector<std::filesystem::path> paths;for(const auto& f:files)paths.push_back(path(juce::File(f)));app.queue_wav_import(paths);refresh(true);}
void Desktop::choose(int chooserOptions,std::function<void(const juce::File&)> callback,juce::String pattern){
    const auto studio=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio").getChildFile("Projects");
    const bool showFiles=pattern=="*.mrlive";auto initial=showFiles?(liveFile==juce::File()?studio.getSiblingFile("Lives"):liveFile):(app.path().empty()?studio:juce::File(juce::String(app.path().wstring().c_str())));
    // New Show and Save As should default to sibling projects, not create a
    // new project inside the currently open managed Show.
    if(showFiles && (chooserOptions&juce::FileBrowserComponent::saveMode) && liveFile!=juce::File() &&
       liveFile.getParentDirectory().getFileName()==liveFile.getFileNameWithoutExtension())
        initial=liveFile.getParentDirectory().getParentDirectory();
    if(pattern=="*.exe"){
        initial=juce::File::isAbsolutePath(view.liveExecutable)?juce::File(view.liveExecutable):juce::File::getSpecialLocation(juce::File::userDesktopDirectory);
        if(!initial.exists())initial=juce::File::getSpecialLocation(juce::File::userDesktopDirectory);
    }
    chooser=std::make_unique<juce::FileChooser>(pattern=="*.exe"?"Choose MR Live.exe":standaloneLive?"MR Live":"Moon River Studio",initial,pattern,true);
    juce::Component::SafePointer<Desktop> safe(this);
    chooser->launchAsync(chooserOptions,[safe,callback=std::move(callback)](const juce::FileChooser& result){
        if(safe && result.getResult()!=juce::File())safe->run([&]{callback(result.getResult());});
    });
}
#if defined(MRS_PROJECT_IMPORT_UI)
juce::PopupMenu Desktop::projectImportMenu() const {
    juce::PopupMenu formats;
    formats.addItem(previewDawprojectAction,"DAWproject (.dawproject)...",!projectImportPreview.valid()&&!projectImportCreate.valid()&&!projectImportDialog);
    formats.addItem(previewSongAction,"Studio One / Studio Pro (.song)...",!projectImportPreview.valid()&&!projectImportCreate.valid()&&!projectImportDialog);
    return formats;
}
void Desktop::startProjectImportPreview(const juce::File& file){
    if(standaloneLive||projectImportPreview.valid()||projectImportCreate.valid()||projectImportDialog)return;
    projectImportSource=file;
    try {
        projectImportPreview=std::async(std::launch::async,[source=path(file)]{return mrs::project_import::MRSProjectImport::preview(source);});
        message="Reading project preview...";
    }catch(const std::exception& e){message=label(e.what());}
    repaint();
}
void Desktop::pollProjectImportPreview(){
    if(!projectImportPreview.valid()||projectImportPreview.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
    auto result=projectImportPreview.get();
    if(message=="Reading project preview...")message.clear();
    auto* alert=new ProjectImportAlert(*this,std::move(result));
    projectImportDialog=alert;
    juce::Component::SafePointer<Desktop> safe(this);
    const auto source=projectImportSource;
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,source](int answer){
        if(safe&&answer==1){
            const auto projects=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio").getChildFile("Projects");
            safe->startProjectImportCreate({path(source),path(projects),{},false});
        }
    }),true);
    repaint();
}
void Desktop::startProjectImportCreate(mrs::project_import::CreateRequest request){
    if(standaloneLive||projectImportCreate.valid())return;
    projectImportStop=std::stop_source{};
    const auto token=projectImportStop.get_token();
    try{
        request.pluginCatalog.clear();
        for(const auto& plugin:catalog)request.pluginCatalog.push_back({plugin.class_id,plugin.path,plugin.instrument});
        projectImportRequest=request;
        projectImportCreate=std::async(std::launch::async,[request=std::move(request),token]{return mrs::project_import::createProject(request,token);});
    }catch(const std::exception& e){projectImportRequest.reset();message=label(e.what());repaint();return;}
    auto* progress=new StudioAlertWindow(*this,"Importing project","Copying media and preparing a separate project…\nThe current project will not be changed.",juce::MessageBoxIconType::NoIcon);
    projectImportDialog=progress;
    progress->addButton("Cancel",1,juce::KeyPress(juce::KeyPress::escapeKey));
    progress->enterModalState(true,juce::ModalCallbackFunction::create([cancellation=projectImportStop](int answer) mutable {if(answer==1)cancellation.request_stop();}),true);
}
void Desktop::resolveProjectImportMedia(mrs::project_import::CreateRequest request,std::vector<mrs::project_import::RelinkRequest> missing){
    auto* alert=new StudioAlertWindow(*this,"Locate Missing Audio","No project was created. Choose the exact WAV for the selected source, or explicitly skip unresolved audio.",juce::MessageBoxIconType::NoIcon);
    projectImportDialog=alert;
    juce::StringArray options;
    for(const auto& item:missing)options.add(label(item.reference)+" — "+label(item.reason));
    alert->addComboBox("source",options,"Unresolved audio");
    alert->addButton("Locate WAV…",1);alert->addButton("Skip unresolved",2);alert->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Desktop> safe(this);
    juce::Component::SafePointer<juce::AlertWindow> dialog(alert);
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,dialog,request=std::move(request),missing=std::move(missing)](int answer) mutable {
        if(!safe||!dialog||answer==0)return;
        if(answer==2){request.skipMissing=true;safe->startProjectImportCreate(std::move(request));return;}
        const auto selected=dialog->getComboBoxComponent("source")->getSelectedItemIndex();
        if(selected<0||static_cast<std::size_t>(selected)>=missing.size())return;
        const auto key=missing[static_cast<std::size_t>(selected)].reference;
        safe->chooser=std::make_unique<juce::FileChooser>("Locate source WAV",juce::File{},"*.wav",true);
        safe->chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
            [safe,key,request=std::move(request),missing=std::move(missing)](const juce::FileChooser& choice) mutable {
                if(!safe)return;
                if(choice.getResult()==juce::File()){safe->resolveProjectImportMedia(std::move(request),std::move(missing));return;}
                request.relinks[key]=path(choice.getResult());safe->startProjectImportCreate(std::move(request));
            });
    }),true);
}
void Desktop::pollProjectImportCreate(){
    if(!projectImportCreate.valid()||projectImportCreate.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
    auto result=projectImportCreate.get();
    auto request=std::exchange(projectImportRequest,std::nullopt);
    if(auto* progress=projectImportDialog.getComponent())delete progress;
    if(result.cancelled){message="Project import cancelled; no project was created.";repaint();return;}
    if(!result.missing.empty()&&result.projectFile.empty()&&request){resolveProjectImportMedia(std::move(*request),std::move(result.missing));return;}
    const bool created=!result.projectFile.empty();
    if(created)home->rescan();
    const auto info=created?juce::String("A new project is available on Project Home. The current project was not changed.\n\n")+juce::String(result.projectFile.filename().wstring().c_str()):"No project was created.\n\n"+label(result.error);
    auto* alert=new StudioAlertWindow(*this,created?"Project Created":"Project Import Failed",info,juce::MessageBoxIconType::NoIcon);
    if(!result.warnings.empty()){
        juce::StringArray lines;for(const auto& warning:result.warnings)lines.add(label(warning));
        alert->addTextBlock(lines.joinIntoString("\n"));
    }
    projectImportDialog=alert;alert->addButton("Close",0,juce::KeyPress(juce::KeyPress::escapeKey),juce::KeyPress(juce::KeyPress::returnKey));alert->enterModalState(true,nullptr,true);
}
#endif
void Desktop::textDialog(juce::String title,juce::String initial,std::function<void(juce::String)> callback){
    auto* alert=new StudioAlertWindow(*this,title,"",juce::MessageBoxIconType::NoIcon);
    alert->addTextEditor("value",initial);alert->addButton("OK",1,juce::KeyPress(juce::KeyPress::returnKey));alert->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Desktop> safe(this);
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,alert,callback](int r){if(safe && r==1)safe->run([&]{callback(alert->getTextEditorContents("value"));});}),true);
}
void Desktop::confirmLivePatchUpdate(const juce::String& channelId,const juce::String& patchId,
                                     const juce::String& subPatchId,const juce::String& itemId) {
    if(!liveDocument)return;
    const auto generation=liveDocumentGeneration;
    const auto state=liveDocument->interfaceState;
    const auto currentItem=state["currentItem"].toString();
    if(itemId!=currentItem)
        throw std::runtime_error("Activate this Item before updating its sound. Other Items stay editable offline.");
    if(!livePatchLoadedForEditing(channelId,patchId,subPatchId))
        throw std::runtime_error(
            "Load this Patch/Sub-patch into Live Input before updating. "
            "Selection on the Timeline does not load its sound");
    if(app.recording() || app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop playback before updating a Patch");
    const auto patch=live::find(live::find(state,"channels",channelId),"patches",patchId);
    const auto sub=subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",subPatchId);
    if(!patch.isObject() || (subPatchId.isNotEmpty()&&!sub.isObject()))
        throw std::runtime_error("Patch/Sub-patch no longer exists");
    const juce::String label=subPatchId.isEmpty()?"Patch":"Sub-patch";
    const auto name=subPatchId.isEmpty()?patch["name"].toString():sub["name"].toString();
    const auto confirmationText=juce::String("Capture the current sound into ")+name+
        "? All blocks using this library entry will change. "+
        juce::String("Choose Save as new Patch for an independent sound.");
    auto* alert=new StudioAlertWindow(*this,juce::String("Update ")+label,
                                      confirmationText,juce::MessageBoxIconType::QuestionIcon);
    alert->addButton("Update",1);
    alert->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Desktop> safe(this);
    alert->enterModalState(true,juce::ModalCallbackFunction::create(
        [safe,generation,channelId,patchId,subPatchId,itemId](int result) {
            if(result!=1||!safe||!safe->liveDocument||safe->liveDocumentGeneration!=generation)return;
            safe->run([&]{
                if(safe->liveDocument->interfaceState["currentItem"].toString()!=itemId)
                    throw std::runtime_error("Item changed while confirming Update");
                if(subPatchId.isEmpty())safe->updateLiveChannelPatch(channelId,patchId);
                else safe->updateLiveChannelSubPatch(channelId,patchId,subPatchId);
            });
        }),true);
}
void Desktop::renameClips(std::vector<mrs::Id> clipIds){
    if(clipIds.empty())return;const auto store=app.services().projects;const auto revisionAtDialog=store->state().revision;const auto p=project();const auto first=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==clipIds.front();});if(first==p->clips.end())return;
    juce::Component::SafePointer<Desktop> safe(this);textDialog(clipIds.size()>1?"Rename clips: base name + 01, 02...":"Rename clip",label(first->name),[safe,store,revisionAtDialog,clipIds](auto text){if(!safe)return;safe->run([&]{if(safe->app.services().projects!=store||store->state().revision!=revisionAtDialog)throw std::runtime_error("Project changed; retry rename");if(text.trim().isNotEmpty())safe->app.rename_clips(clipIds,text.trim().toStdString());});});
}
void Desktop::renameTrack(mrs::Id id){
    auto& strips=app.workspace()==mrs::desktop::Workspace::mix?mixer:arrangement->rows;
    for(auto& strip:strips)if(strip->target==id){strip->beginNameEdit();return;}
}
bool Desktop::freezeAvailable(const mrs::Track& track) const{
    const auto p=project();
    if(p->freeze_for(track.id)||track.input_monitor)return false;
    if(track.kind==mrs::TrackKind::audio)return std::any_of(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.track==track.id&&!clip.midi;});
    return track.kind==mrs::TrackKind::instrument&&!track.inserts.empty()&&track.inserts.front().kind==mrs::InsertKind::vst3&&
        !track.inserts.front().bypass&&track.midi_output.empty();
}
void Desktop::freezeTrack(std::optional<mrs::Id> target,bool unfreeze,juce::Component* anchor){
    if(app.export_active())return;
    if(!target)return;
    const auto store=app.services().projects;const auto expected=app.services().projects->state().revision;
    const auto p=project();
    const auto at=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*target;});
    if(at==p->tracks.end())return;
    // The mode choice belongs to #461; without a chain there is nothing to bake.
    if(!unfreeze&&!freezeAvailable(*at)){
        message=project()->freeze_for(at->id)?"Already frozen — Unfreeze first":"Choose an audio track with clips and monitoring off, or an active VST3 instrument without external MIDI output";
        repaint();return;
    }
    if(unfreeze&&!project()->freeze_for(at->id)){message="Track is not frozen";repaint();return;}
    if(unfreeze){
        run([&]{if(store!=app.services().projects||store->state().revision!=expected)throw std::runtime_error("Project changed; retry Unfreeze");
            app.unfreeze_instrument(*target);message="Track unfrozen";refresh(true);});
        return;
    }
    const bool hasInserts=at->inserts.size()>(at->kind==mrs::TrackKind::instrument?1u:0u);
    chooseFreezeMode({*target},hasInserts,anchor);
}
void Desktop::chooseFreezeMode(std::vector<mrs::Id> targets,bool hasInserts,juce::Component* anchor){
    const auto speeds=[](int first){
        juce::PopupMenu menu;
        menu.addItem(first,"Fast Offline");
        menu.addItem(first+1,"Real Time (1×)");
        return menu;
    };
    juce::PopupMenu modes;
    if(hasInserts){
        modes.addSubMenu("Freeze without inserts",speeds(1));
        modes.addSubMenu("Freeze with inserts",speeds(3));
    }else modes=speeds(1);
    modes.addSeparator();
    modes.addItem(5,"Cancel");
    if(!standaloneLive)modes.setLookAndFeel(&theme);
    juce::Component::SafePointer<Desktop> safe(this);
    const auto store=app.services().projects;
    modes.showMenuAsync(studioPopupOptions(anchor).withInitiallySelectedItem(1),
        [safe,store,targets=std::move(targets)](int choice) mutable {
            if(!safe||choice<1||choice>4||store!=safe->app.services().projects)return;
            const auto mode=choice>=3?mrs::FreezeMode::with_inserts:mrs::FreezeMode::instrument_only;
            const auto speed=choice%2?mrs::OfflineRenderSpeed::fast:mrs::OfflineRenderSpeed::realtime;
            if(targets.size()==1)safe->startFreeze(targets.front(),mode,speed);
            else safe->startFreezeBatch(std::move(targets),mode,speed);
        });
}
void Desktop::startFreeze(mrs::Id target,mrs::FreezeMode mode,mrs::OfflineRenderSpeed speed){
    if(app.export_active())return;
    std::shared_ptr<mrs::desktop::Application::PreparedInstrumentFreeze> plan;
    try{plan=app.prepare_instrument_freeze(target,mode,speed);}
    catch(const std::exception& e){message=label(e.what());repaint();return;}
    // The worker renders the immutable plan; finish runs on this control thread
    // in threadComplete, exactly once, also after cancellation or failure.
    struct Render final:public StudioFreezeProgressWindow {
        juce::Component::SafePointer<Desktop> owner;
        std::shared_ptr<mrs::desktop::Application::PreparedInstrumentFreeze> plan;
        std::string error;
        bool completed{};
        Render(Desktop& desktop,std::shared_ptr<mrs::desktop::Application::PreparedInstrumentFreeze> shared,mrs::FreezeMode mode)
            :StudioFreezeProgressWindow(desktop,mode==mrs::FreezeMode::with_inserts?"Freezing track and inserts":"Freezing track"),
             owner(&desktop),plan(std::move(shared)){
            setStatusMessage(mode==mrs::FreezeMode::with_inserts?
                "Rendering the track through its insert chain, including the release tail...":
                "Rendering the track without inserts...");
        }
        void run()override{
            try{
                mrs::audio::WavExportCallbacks callbacks;
                callbacks.continue_render=[this](const auto& progress){
                    const auto total=juce::jmax<mrs::Sample>(1,progress.total);
                    setProgress(static_cast<double>(progress.processed)/static_cast<double>(total));
                    return !threadShouldExit();
                };
                completed=plan->render(callbacks).completed&&!threadShouldExit();
            }catch(const std::exception& e){error=e.what();}
        }
        void threadComplete(bool userPressedCancel)override{
            bool ok=completed&&!userPressedCancel;
            if(owner){
                std::string failure=error;
                try{owner->app.finish_instrument_freeze(plan,ok);}
                catch(const std::exception& e){failure=e.what();ok=false;}
                if(!failure.empty()){owner->message=label(failure);owner->repaint();}
                else if(ok){
                    owner->message=plan->tail_not_silent()?"Frozen. Signal remains at the end; use fade-out if needed.":
                        plan->mode()==mrs::FreezeMode::with_inserts?"Track and inserts frozen":"Track frozen";
                    owner->refresh(true);
                }
                else {owner->message="Freeze cancelled";owner->repaint();}
            }
            delete this;
        }
    };
    (new Render(*this,std::move(plan),mode))->launchThread();
}
void Desktop::startRenderInPlace(std::vector<mrs::Id> clips){
    if(app.export_active()||clips.empty())return;
    std::shared_ptr<mrs::desktop::Application::PreparedClipRender> plan;
    try{plan=app.prepare_clip_render(clips,mrs::OfflineRenderSpeed::fast);}
    catch(const std::exception& e){message=label(e.what());repaint();return;}
    struct Render final:public StudioFreezeProgressWindow {
        juce::Component::SafePointer<Desktop> owner;
        std::shared_ptr<mrs::desktop::Application::PreparedClipRender> plan;
        std::string error;
        bool completed{};
        Render(Desktop& desktop,std::shared_ptr<mrs::desktop::Application::PreparedClipRender> shared)
            :StudioFreezeProgressWindow(desktop,"Render in Place"),owner(&desktop),plan(std::move(shared)){
            setStatusMessage("Rendering selected audio clips...");
        }
        void run()override{
            try{
                mrs::audio::WavExportCallbacks callbacks;
                callbacks.continue_render=[this](const auto& progress){
                    const auto total=juce::jmax<mrs::Sample>(1,progress.total);
                    setProgress(juce::jlimit(0.0,1.0,
                        static_cast<double>(progress.processed)/static_cast<double>(total)));
                    return !threadShouldExit();
                };
                completed=plan->render(callbacks).completed&&!threadShouldExit();
            }catch(const std::exception& e){error=e.what();}
        }
        void threadComplete(bool userPressedCancel)override{
            bool ok=completed&&!userPressedCancel&&error.empty();
            if(owner){
                std::string failure=error;
                try{owner->app.finish_clip_render(plan,ok);}
                catch(const std::exception& e){failure=e.what();ok=false;}
                if(!failure.empty()){owner->message=label(failure);owner->repaint();}
                else if(ok){
                    const auto rendered=plan->rendered_clip();
                    owner->refresh(true);
                    owner->selectedClip=rendered;
                    owner->selectedClips.clear();
                    owner->selectedClips.insert(rendered.value);
                    owner->message="Render in Place complete";
                    owner->repaint();
                }else{owner->message="Render in Place cancelled";owner->repaint();}
            }
            delete this;
        }
    };
    (new Render(*this,std::move(plan)))->launchThread();
}
void Desktop::freezeSelection(){
    if(app.export_active())return;
    const auto p=project();
    std::vector<mrs::Id> targets;
    bool chain=false;
    for(const auto& id:folderSelection(selectedTrack)){
        const auto at=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});
        if(at==p->tracks.end()||!freezeAvailable(*at))continue;
        targets.push_back(id);
        if(at->inserts.size()>(at->kind==mrs::TrackKind::instrument?1u:0u))chain=true;
    }
    if(targets.empty()){
        message="Choose audio tracks with clips and monitoring off, or active VST3 instruments without external MIDI output";
        repaint();return;
    }
    chooseFreezeMode(std::move(targets),chain);
}
void Desktop::startFreezeBatch(std::vector<mrs::Id> targets,mrs::FreezeMode mode,mrs::OfflineRenderSpeed speed){
    if(app.export_active())return;
    std::shared_ptr<mrs::desktop::Application::PreparedFreezeBatch> batch;
    try{batch=app.prepare_freeze_batch(targets,mode,speed);}
    catch(const std::exception& e){message=label(e.what());repaint();return;}
    // One worker renders every staged track in order; finish publishes the
    // whole batch as one Undo entry, or discards it when cancelled.
    struct Render final:public StudioFreezeProgressWindow {
        juce::Component::SafePointer<Desktop> owner;
        std::shared_ptr<mrs::desktop::Application::PreparedFreezeBatch> batch;
        std::string error;
        bool completed{};
        Render(Desktop& desktop,std::shared_ptr<mrs::desktop::Application::PreparedFreezeBatch> shared)
            :StudioFreezeProgressWindow(desktop,"Freezing selected tracks"),owner(&desktop),batch(std::move(shared)){
            setStatusMessage("Rendering selected tracks...");
        }
        void run()override{
            try{
                const auto count=batch->size();
                completed=true;
                for(std::size_t i=0;i<count;++i){
                    if(threadShouldExit()){completed=false;return;}
                    const auto name=batch->track_name(i);
                    setStatusMessage(juce::String("Freezing track ")+juce::String(static_cast<int>(i+1))+
                        juce::String(" of ")+juce::String(static_cast<int>(count))+": "+
                        juce::String::fromUTF8(name.data(),static_cast<int>(name.size())));
                    mrs::audio::WavExportCallbacks callbacks;
                    callbacks.continue_render=[this,i,count](const auto& progress){
                        const auto total=juce::jmax<mrs::Sample>(1,progress.total);
                        const auto overall=(static_cast<double>(i)+static_cast<double>(progress.processed)/static_cast<double>(total))/
                            static_cast<double>(juce::jmax<std::size_t>(1,count));
                        setProgress(juce::jlimit(0.0,1.0,overall));
                        return !threadShouldExit();
                    };
                    if(!batch->render(i,callbacks).completed){completed=false;return;}
                }
            }catch(const std::exception& e){completed=false;error=e.what();}
        }
        void threadComplete(bool userPressedCancel)override{
            bool ok=completed&&!userPressedCancel&&error.empty();
            if(owner){
                std::string failure=error;
                try{owner->app.finish_freeze_batch(batch,ok);}
                catch(const std::exception& e){failure=e.what();ok=false;}
                if(!failure.empty()){owner->message=label(failure);owner->repaint();}
                else if(ok){
                    owner->message=batch->tail_not_silent()?
                        "Tracks frozen. Signal remains at the end of at least one render; use fade-out if needed.":
                        "Selected tracks frozen";
                    owner->refresh(true);
                }
                else {owner->message="Freeze cancelled";owner->repaint();}
            }
            delete this;
        }
    };
    (new Render(*this,std::move(batch)))->launchThread();
}
void Desktop::confirmDiscard(std::function<void()> nextAction,bool songOnly){if(app.export_active())return;if(app.recording()){run([&]{app.pause();});if(app.recording()||!message.isEmpty())return;}if(!projectSessionStarted||!(songOnly?songDirty():documentDirty())){nextAction();return;}
    auto* alert=new StudioAlertWindow(*this,songOnly?"Save song changes?":liveDocument?"Save show changes?":"Save project changes?",liveDocument?liveDocument->title:label(project()->title),juce::MessageBoxIconType::NoIcon);
    alert->addButton("Save",1);alert->addButton("Discard",2);alert->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Desktop> safe(this);alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,nextAction](int n){if(!safe)return;
        if(n==2)nextAction();else if(n==1)safe->run([&]{if(safe->documentFile()!=juce::File()){safe->saveFile(safe->documentFile());nextAction();}
            else safe->choose(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::warnAboutOverwriting,[safe,nextAction](auto f){if(safe){if(safe->standaloneLive)safe->saveLiveAs(f);else safe->saveFile(f.withFileExtension(safe->liveDocument?"mrlive":"mrsproject"));nextAction();}},safe->liveDocument?"*.mrlive":"*.mrsproject");});
    }),true);
}
void Desktop::confirmDeleteLiveItem(const juce::String& id) {
    if(!liveDocument||!live::find(liveDocument->interfaceState,"items",id).isObject())
        throw std::runtime_error("Item no longer exists");
    if(liveFile==juce::File()||documentDirty())
        throw std::runtime_error("Save the Show first before permanently deleting an Item");
    if(app.recording()||app.engine()->state().playback!=mrs::PlaybackState::stopped||
       livePlaybackLoading||livePendingItem.isNotEmpty()||liveAutoToken)
        throw std::runtime_error("Stop Playback and finish the Item switch before deleting");
    const auto& state=liveDocument->interfaceState;
    juce::StringArray affected;
    for(const auto& list:*state["setlists"].getArray())
        for(const auto& entry:*list["entries"].getArray())
            if(entry["itemId"].toString()==id){affected.add(list["name"].toString());break;}
    auto* alert=new StudioAlertWindow(*this,"Delete Item?",
        live::find(state,"items",id)["name"].toString()+"\n\nDelete this Item and unused owned stems.\nSetlists: "+
        (affected.isEmpty()?juce::String("None"):affected.joinIntoString(", "))+
        "\nThis saves the Show and clears its Undo history. Shared media is kept.",
        juce::MessageBoxIconType::WarningIcon);
    alert->addButton("Delete",1);alert->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Desktop> safe(this);
    const auto generation=liveDocumentGeneration,expectedUiRevision=liveUiRevision,mutation=liveEdits.mutation;
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,id,generation,expectedUiRevision,mutation](int result){
        if(result==1&&safe&&safe->liveDocumentGeneration==generation&&safe->liveUiRevision==expectedUiRevision&&safe->liveEdits.mutation==mutation)
            safe->run([&]{safe->deleteLiveItem(id);});
    }),true);
}
void Desktop::deleteLiveItem(const juce::String& id) {
    if(!liveDocument||!liveDocument->projects.empty()||!liveDocument->itemProjects.empty()||
       liveFile==juce::File()||!liveShowLease||!liveShowLease->matches(liveFile))
        throw std::runtime_error("Save a native Show before deleting an Item");
    if(documentDirty())throw std::runtime_error("Save Show changes before deleting an Item");
    if(app.recording()||app.engine()->state().playback!=mrs::PlaybackState::stopped||
       livePlaybackLoading||livePendingItem.isNotEmpty()||liveAutoToken||busyGesture())
        throw std::runtime_error("Stop Playback and finish pending edits before deleting an Item");
    const auto media=live::deletedItemMedia(*liveDocument,liveFile,id);
    auto candidate=liveDocument->clone();
    live::eraseBrowserItem(candidate.interfaceState,id);
    candidate.validate();
    // Atomic JSON first; failure leaves current model, Undo and WAVs intact.
    candidate.write(liveFile);
    liveDocument=std::move(candidate);
    liveUndo.clearUndoHistory();liveTypingLabel.clear();++liveDocumentGeneration;++liveSelectionRevision;
    liveMixCleanBaseRevision.reset();
    if(liveBrowserItem==id)liveBrowserItem.clear();
    app.stop_library_preview();
    invalidateLivePlayback(id);
    liveSavedSnapshot=liveDocument->savedComparisonSnapshot();
    liveSavedPluginEdits=app.plugin_edit_revision();
    updateLiveDirty();++liveUiRevision;++liveTimelineFocusRevision;
    syncLivePlayback();refresh(true);
    message=live::retireDeletedItemMedia(liveFile,media);
    repaint();
}
juce::StringArray Desktop::getMenuBarNames(){return {"File","Options","Edit","Track","Transport","AI: "+label(std::string(app.ai_permissions().enabled?mrs::ai::permission_name(app.ai_permissions().mode):std::string_view("OFF")))};}
juce::PopupMenu Desktop::getMenuForIndex(int n,const juce::String&){juce::PopupMenu m;
    if(n==1){
#if defined(MRS_DRUM_MAP_UI)
        if (!standaloneLive) m.addItem(720, "Drum Maps...", !app.recording());
#endif
        m.addItem(710,"Load Track Header JSON...",!app.recording());
        m.addItem(711,"Hot Reload Track Header JSON",trackHeaderLayoutSource!=juce::File() && !app.recording(),
                  trackHeaderHotReload);
        m.addItem(712,"Restore Default Track Header",trackHeaderLayoutSource!=juce::File() && !app.recording());
#if defined(MRS_SEPARATION_UI)
        m.addSeparator();m.addItem(716,"Separation results...",!standaloneLive);
#endif
        return m;
    }
    // Existing menus retain their action IDs after inserting Options next to File.
    const int originalIndex = n > 1 ? n - 1 : n;
    if(originalIndex==0){m.addItem(6,"Project home");m.addItem(8,"Close project",projectSessionStarted);m.addItem(1,"New project");m.addItem(2,"Open project...");m.addItem(3,"Save");m.addItem(4,"Save as...");if(!standaloneLive&&!liveDocument&&!homeVisible)m.addItem(61901,"Save as Version...",!app.recording()&&!app.export_active()&&app.engine()->state().playback!=mrs::PlaybackState::playing);m.addItem(5,"Import WAV...");
#ifdef MRS_VIDEO
    if(!standaloneLive&&!homeVisible)m.addItem(54801,"Import video...");
#endif
    if(!standaloneLive){const bool canExport=!homeVisible&&!liveDocument&&!app.recording()&&!app.export_active()&&app.engine()->state().playback!=mrs::PlaybackState::playing;m.addItem(exportAudioAction,"Export... (Ctrl+E)",canExport);
        m.addItem(exportToLiveAction,"Export to MR Live...",canExport);}
#if defined(MRS_PROJECT_IMPORT_UI)
        if(!standaloneLive)m.addSubMenu("Import Project...",projectImportMenu());
#endif
        juce::PopupMenu recent;for(std::size_t i=0;i<prefs.recent_projects.size();++i)recent.addItem(1000+static_cast<int>(i),label(prefs.recent_projects[i]));m.addSubMenu("Open recent project",recent);m.addSeparator();m.addItem(7,"Open diagnostics folder");}
    if(originalIndex==1){m.addItem(10,"Undo",app.services().projects->state().can_undo);m.addItem(11,"Redo",app.services().projects->state().can_redo);if(!standaloneLive&&app.workspace()!=mrs::desktop::Workspace::live)m.addItem(947,"Follow Tempo",true,view.followTempo);m.addItem(24,"Split selected clip (S)");m.addItem(25,"Delete selected clip (Backspace)");m.addItem(43,"Create MIDI clip at cursor",selectedTrack.has_value());m.addItem(44,"Edit MIDI clip notes",selectedClip.has_value());m.addItem(45,"Duplicate selected clip (D)",selectedClip.has_value());m.addItem(52,"Merge MIDI clips (G)",selectedClips.size()>=2);m.addItem(46,"Loop selected clip",selectedClip.has_value());}
    if(originalIndex==1&&!standaloneLive){m.addSeparator();m.addItem(717,"Preferences... (Ctrl+,)",!app.recording());}
    if(originalIndex==2){m.addItem(20,"Add audio track");m.addItem(28,"Add instrument track");m.addItem(21,"Add bus");m.addItem(22,"Rename track");m.addItem(23,folderSelection(selectedTrack).size()>1?"Delete selected tracks":"Delete track",selectedTrack.has_value()&&!app.recording());m.addItem(26,"Move track up");m.addItem(27,"Move track down");
        m.addSeparator();
        const auto selection=folderSelection(selectedTrack);
        std::size_t freezeable=0;bool frozen=false;
        for(const auto& id:selection){
            const auto at=std::find_if(project()->tracks.begin(),project()->tracks.end(),[&](const auto& t){return t.id==id;});
            if(at==project()->tracks.end())continue;
            if(freezeAvailable(*at))++freezeable;
            if(project()->freeze_for(id))frozen=true;
        }
        const bool enabled=!app.recording()&&!app.export_active()&&app.engine()->state().playback!=mrs::PlaybackState::playing;
        m.addItem(60,selection.size()>1?"Freeze selected tracks...":"Freeze track...",enabled&&freezeable>0);
        m.addItem(61,"Unfreeze track",enabled&&frozen);}
    if(originalIndex==3){m.addItem(30,"Play");m.addItem(31,"Pause");m.addItem(32,"Stop");m.addItem(33,"Record");m.addItem(34,"Previous section");m.addItem(35,"Next section");m.addItem(36,"Toggle loop");m.addItem(48,"Previous marker",!app.recording());m.addItem(49,"Next marker",!app.recording());m.addItem(50,"Go to section...",!app.recording());m.addItem(51,"Go to marker...",!app.recording());if(standaloneLive)m.addItem(40,"Audio settings...");m.addItem(41,"Engine profiling...");m.addItem(42,"MIDI panic / all notes off");m.addItem(47,"Project tempo...");
        const auto c=app.click_settings();juce::PopupMenu click,count,level;const bool enabled=!app.recording();
        click.addItem(500,"During playback",enabled,c.playback);click.addItem(501,"During recording",enabled,c.recording);click.addItem(502,"Accent first beat",enabled,c.accent);
        for(const auto value:{10,20,35,50,75,100})level.addItem(600+value,juce::String(value)+"%",enabled,c.level==value);click.addSubMenu("Level",level);
        for(int bars=0;bars<=4;++bars)count.addItem(510+bars,bars?juce::String(bars)+" bar(s)":"Off",enabled,c.count_bars==bars);
        click.addSubMenu("Count-in before recording",count);m.addSubMenu("Metronome / count-in",click);}
    if(originalIndex==4){m.addItem(54,"Assistant...");m.addItem(52,"Permissions...");m.addItem(53,"Marker Apply requires preview",false);}
    return m;
}
void Desktop::selectTrack(mrs::Id id,juce::ModifierKeys mods){
    const auto p=project();selectedFolder.reset();
    if(selectedTracks.empty()&&selectedTrack)selectedTracks.insert(selectedTrack->value);
    if(mods.isShiftDown()&&selectedTrack){auto a=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*selectedTrack;});auto b=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});
        if(a!=p->tracks.end()&&b!=p->tracks.end()){if(a>b)std::swap(a,b);for(;a<=b;++a)selectedTracks.insert(a->id.value);}}
    else if(mods.isCommandDown()){if(selectedTracks.erase(id.value)){if(selectedTrack==id)selectedTrack=selectedTracks.empty()?std::nullopt:std::optional<mrs::Id>{mrs::Id{*selectedTracks.begin()}};return;}selectedTracks.insert(id.value);}
    else {selectedTracks.clear();selectedTracks.insert(id.value);}
    selectedTrack=id;
}
std::vector<mrs::Id> Desktop::folderSelection(std::optional<mrs::Id> fallback) const{
    std::vector<mrs::Id> result;
    if(fallback&&!selectedTracks.contains(fallback->value))return {*fallback};
    for(const auto& track:project()->tracks)if(selectedTracks.contains(track.id.value))result.push_back(track.id);
    if(result.empty()&&fallback)result.push_back(*fallback);return result;
}
void Desktop::showFolderMenu(mrs::Id id,juce::Point<int> position){
    const auto p=project();const auto at=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& f){return f.id==id;});if(at==p->folders.end())return;
    const auto folder=*at;juce::PopupMenu folderPopup;folderPopup.setLookAndFeel(&theme);const bool enabled=!app.recording()&&!busyGesture();
    folderPopup.addItem(1,folder.collapsed?"Expand folder":"Collapse folder",enabled);folderPopup.addItem(2,"Rename folder...",enabled);
    folderPopup.addItem(3,"Move selected tracks into folder",enabled&&!folderSelection(selectedTrack).empty());
    folderPopup.addSeparator();folderPopup.addItem(4,"Create and link Bus",enabled&&!folder.bus);juce::PopupMenu buses;std::vector<mrs::Id> busIds;
    for(const auto& track:p->tracks)if(track.kind==mrs::TrackKind::bus){busIds.push_back(track.id);buses.addItem(100+static_cast<int>(busIds.size()),label(track.name),true,folder.bus==track.id);}
    folderPopup.addSubMenu("Link existing Bus",buses,enabled&&!busIds.empty());folderPopup.addItem(5,"Detach Bus (keep routing)",enabled&&folder.bus.has_value());
    folderPopup.addSeparator();folderPopup.addItem(6,"Dissolve folder (keep tracks and routing)",enabled);
    folderPopup.addItem(7,"Duplicate folder",enabled&&!standaloneLive&&displayState().playback!=mrs::PlaybackState::playing);
    juce::Component::SafePointer<Desktop> safe(this);const auto store=app.services().projects;
    folderPopup.showMenuAsync(studioPopupOptions(nullptr,position),[safe,store,folder,busIds](int choice){if(!safe||!choice||safe->app.services().projects!=store)return;safe->run([&]{
        if(choice==1)safe->app.update_track_folder(folder.id,folder.name,!folder.collapsed);
        else if(choice==2)safe->textDialog("Rename track folder",label(folder.name),[safe,store,folder](auto text){if(safe&&safe->app.services().projects==store&&text.trim().isNotEmpty())safe->app.update_track_folder(folder.id,text.trim().toStdString(),folder.collapsed);});
        else if(choice==3)safe->app.move_tracks_to_folder(safe->folderSelection(safe->selectedTrack),folder.id);
        else if(choice==4){safe->closeEditors();safe->app.link_folder_bus(folder.id,{},true);}
        else if(choice==5)safe->app.link_folder_bus(folder.id,{});
        else if(choice==6)safe->app.remove_track_folder(folder.id);
        else if(choice==7){safe->selectedFolder=safe->app.duplicate_arranger_tracks(folder.id);safe->selectedTrack.reset();safe->selectedTracks.clear();}
        else if(choice>=101&&choice<101+static_cast<int>(busIds.size())){safe->closeEditors();safe->app.link_folder_bus(folder.id,busIds[static_cast<std::size_t>(choice-101)]);}
    });});
}
juce::PopupMenu Desktop::channelMenu(std::optional<mrs::Id> target){
    juce::PopupMenu channelPopup;channelPopup.setLookAndFeel(&theme);const bool enabled=!app.recording()&&!busyGesture();
    channelPopup.addItem(20,"Add audio channel",enabled);channelPopup.addItem(29,"Add FX channel",enabled);channelPopup.addItem(21,"Add Bus channel",enabled);
    if(target){for(const auto& t:project()->tracks)if(t.id==*target){channelPopup.addSeparator();channelPopup.addItem(23,folderSelection(target).size()>1?"Delete selected channels":t.fx_channel?"Del FX channel":t.kind==mrs::TrackKind::bus?"Del Bus channel":"Del channel",enabled);
            channelPopup.addItem(72,"Duplicate track",enabled&&!standaloneLive&&displayState().playback!=mrs::PlaybackState::playing&&!project()->freeze_for(t.id));
            if(t.kind==mrs::TrackKind::instrument||t.kind==mrs::TrackKind::audio){
                const bool ready=enabled&&app.engine()->state().playback!=mrs::PlaybackState::playing;
                const auto selection=folderSelection(target);
                std::size_t freezeable=0;bool frozen=false;
                for(const auto& id:selection){
                    const auto found=std::find_if(project()->tracks.begin(),project()->tracks.end(),[&](const auto& c){return c.id==id;});
                    if(found==project()->tracks.end())continue;
                    if(freezeAvailable(*found))++freezeable;
                    if(project()->freeze_for(id))frozen=true;
                }
                channelPopup.addItem(60,selection.size()>1?"Freeze selected tracks...":"Freeze track...",ready&&freezeable>0);
                channelPopup.addItem(61,"Unfreeze track",ready&&frozen);
            }
            break;}}
    channelPopup.addSeparator();channelPopup.addItem(70,"Group selected tracks in folder...",enabled&&!folderSelection(target?target:selectedTrack).empty());
    if(target){channelPopup.addItem(71,"Move selected tracks out of folder",enabled);juce::PopupMenu folders;int n=0;for(const auto& f:project()->folders)folders.addItem(2000+n++,label(f.name));channelPopup.addSubMenu("Move selected tracks into folder",folders,enabled&&n>0);}
    return channelPopup;
}
void Desktop::showChannelMenu(std::optional<mrs::Id> target,juce::Point<int> position){
    auto channelPopup=channelMenu(target);juce::Component::SafePointer<Desktop> safe(this);const auto store=app.services().projects;std::vector<mrs::Id> folderIds;for(const auto& f:project()->folders)folderIds.push_back(f.id);const auto members=folderSelection(target?target:selectedTrack);
    channelPopup.showMenuAsync(studioPopupOptions(nullptr,position),[safe,target,store,folderIds,members](int choice){if(!safe||!choice||safe->app.services().projects!=store)return;
        if(choice==70){safe->textDialog("Group tracks in folder","Tracks",[safe,store,members](auto text){if(safe&&safe->app.services().projects==store&&text.trim().isNotEmpty())safe->app.create_track_folder(text.trim().toStdString(),members);});return;}
        if(choice==71){safe->run([&]{safe->app.move_tracks_to_folder(members,{});});return;}
        if(choice==72&&target){safe->run([&]{safe->selectedTrack=safe->app.duplicate_arranger_tracks(*target);safe->selectedTracks.clear();});return;}
        if(choice>=2000&&choice<2000+static_cast<int>(folderIds.size())){safe->run([&]{safe->app.move_tracks_to_folder(members,folderIds[static_cast<std::size_t>(choice-2000)]);});return;}
        if((choice==60||choice==61)&&target&&!safe->selectedTracks.contains(target->value)){
            safe->selectedTracks.clear();safe->selectedTracks.insert(target->value);safe->selectedTrack=target;
        }
        if(choice==23){if(!target)return;const auto p=safe->project();if(std::none_of(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*target;}))return;safe->selectedTrack=target;}safe->action(choice);});
}
void Desktop::navigationMenu(bool sections){
    if(busyGesture()||app.recording()){message="Finish editing/recording before navigating";repaint();return;}
    auto& list=sections?arrangement->sections->navigation():arrangement->markers->navigation();
    if(list.isShowing()){list.showPopup();return;}
    auto choices=*list.getRootMenu();
    if(choices.getNumItems()==0)choices.addItem(1,sections?"No sections":"No markers",false);
    choices.setLookAndFeel(&theme);
    juce::Component::SafePointer<juce::ComboBox> target(&list);
    juce::Component::SafePointer<Desktop> safe(this);
    const auto projectAtOpen=project();
    choices.showMenuAsync(studioPopupOptions(&menu),[safe,target,projectAtOpen](int result){
        if(result>0&&safe&&target&&safe->project()==projectAtOpen)target->setSelectedId(result,juce::sendNotificationSync);
    });
}
#if defined(MRS_DRUM_MAP_UI)
void Desktop::openDrumMaps(std::optional<mrs::Id> target) {
    if (standaloneLive || app.recording()) return;
    if (drumMapWindow && drumMapWindow->isVisible()) { drumMapWindow->toFront(true); return; }
    const auto p = project();
    const auto track = std::find_if(p->tracks.begin(), p->tracks.end(), [&](const auto& t) {
        return target && t.id == *target && t.kind == mrs::TrackKind::instrument;
    });
    std::function<bool(int, int)> audition;
    std::optional<mrs::DrumMapProfile> initial;
    if (track != p->tracks.end()) {
        if (track->drum_map) initial = track->drum_map->snapshot;
        juce::Component::SafePointer<Desktop> safe(this);
        const auto store = app.services().projects;
        audition = [safe, store, id = track->id](int pitch, int channel) {
            if (!safe || safe->app.services().projects != store || !safe->app.audition_note(id, pitch, 96, channel)) return false;
            return safe->app.audition_note(id, pitch, 96, channel, false, 2000);
        };
    }
    auto feedback = [safe = juce::Component::SafePointer<Desktop>(this), store = app.services().projects, target,
                     previous = target ? app.live_note_activity(*target) : 0ULL]() mutable {
        if (!safe || !target || safe->app.services().projects != store) return -1;
        const auto input = safe->app.live_note_activity(*target);
        const auto output = safe->app.take_instrument_output_note(*target);
        if (input != previous) { previous = input; if (input) return static_cast<int>(input & 2047); }
        return output;
    };
    drumMapWindow = makeDrumMapEditor(*this, prefsFile.parent_path() / "DrumMaps", std::move(audition), std::move(initial), std::move(feedback));
    drumMapWindow->setVisible(true);
}
#endif
void Desktop::menuItemSelected(int n,int){action(n);}
void Desktop::action(int n){
    if(app.export_active())return;
#ifdef MRS_VIDEO
    if(n==54801 && arrangement->video){arrangement->video->importVideo();return;}
#endif
    if(n==exportAudioAction||n==exportToLiveAction){run([&]{showExportAudio(n==exportToLiveAction);});return;}
#if defined(MRS_DRUM_MAP_UI)
    if (n == 720) {
        auto track = activeMidiEditorTrack();
        openDrumMaps(track ? track : selectedTrack);
        return;
    }
#endif
#if defined(MRS_PROJECT_IMPORT_UI)
    if(n==previewDawprojectAction||n==previewSongAction){
        if(!standaloneLive&&!projectImportPreview.valid()&&!projectImportCreate.valid()&&!projectImportDialog){
            chooser=std::make_unique<juce::FileChooser>(n==previewSongAction?"Choose a Studio One / Studio Pro song":"Choose a DAWproject export",juce::File{},n==previewSongAction?"*.song":"*.dawproject",true);
            juce::Component::SafePointer<Desktop> safe(this);
            chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe](const juce::FileChooser& selection){
                if(safe&&selection.getResult()!=juce::File())safe->startProjectImportPreview(selection.getResult());
            });
        }
        return;
    }
#endif
    if(busyGesture()){if(n==3||n==4){reportSaveError("Finish the active edit before saving the show");return;}if(n==34||n==35||n==48||n==49||n==50||n==51){message="Finish editing before navigating";repaint();}return;}mrs::diagnostics::event("ui_action="+std::to_string(n));run([&]{if(standaloneLive&&n==1){action(701);return;}if(standaloneLive&&(n==6||n==8))return;if(standaloneLive&&n==2){confirmDiscard([this]{choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const auto& file){openFile(file);},"*.mrlive");});return;}
#if defined(MRS_SEPARATION_UI)
    if(n==716){if(!standaloneLive)showSeparation(*this);return;}
#endif
    if(n==710){
        if(app.recording())return;
        choose(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
               [this](const juce::File& file){
                   juce::String error;
                   if(!enableTrackHeaderLayout(file,error)){
                       message="Track Header layout rejected: "+error;
                       repaint();
                   } else {
                       trackHeaderHotReload=false; // Choosing a file never silently starts watching.
                       message="Track Header JSON loaded. Options > Hot Reload to watch for edits.";
                       repaint();
                   }
               },"*.json");
        return;
    }
    if(n==711){
        if(!app.recording()&&trackHeaderLayout && trackHeaderLayoutSource!=juce::File()
           && (trackHeaderHotReload || trackHeaderLayoutSource.existsAsFile())){
            // Disabling a watch must remain possible after a file was moved/deleted.
            trackHeaderHotReload=!trackHeaderHotReload;
            trackHeaderPendingBytes=-1;
            message=trackHeaderHotReload?"Track Header Hot Reload ON":"Track Header Hot Reload OFF";
            repaint();
        }
        return;
    }
    if(n==712){
        if(!app.recording())clearTrackHeaderLayout();
        return;
    }
    if(n==7){const auto logs=mrs::diagnostics::folder();if(logs.empty())throw std::runtime_error("Diagnostics unavailable; see package README");if(!testing)juce::File(juce::String(logs.wstring().c_str())).revealToUser();return;}
    if(n>=500&&n<=700){auto c=app.click_settings();if(n==500)c.playback=!c.playback;else if(n==501)c.recording=!c.recording;else if(n==502)c.accent=!c.accent;else if(n==503)c.playback=c.recording=!(c.playback||c.recording);else if(n==504){if(c.count_bars){lastCountBars=c.count_bars;c.count_bars=0;}else c.count_bars=lastCountBars;}else if(n>=510&&n<=514)c.count_bars=n-510;else if(n>=600)c.level=n-600;else return;app.set_click_settings(c);if(c.count_bars)lastCountBars=c.count_bars;prefs.click=c;saveSettings();return;}
    if(n==717){if(!standaloneLive&&!app.recording())openPreferences();return;}
    if(n==9)return;
    if(n==702){confirmDiscard([this]{choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const auto& file){importLiveShow(file);},"*.json");});return;}
    if(n==701){
        auto createShow=[this]{choose(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::warnAboutOverwriting,[this](const auto& file){createLive(file);},"*.mrlive");};
        if(standaloneLive)confirmDiscard(createShow);else createShow();
        return;
    }
    if(n==8){confirmDiscard([this]{run([&]{closeEditors();cancelPreview();app.pause();app.new_project();liveDocument.reset();liveFile=juce::File();liveShowLease.reset();prepareLiveInterface(false);app.workspace(mrs::desktop::Workspace::arrange);resetDevice();selectedTrack.reset();selectedClip.reset();selectedClips.clear();refresh(true);showProjectHome(true);projectSessionStarted=false;home->rescan();});});return;}
    if(n==6){app.pause();showProjectHome(true);home->rescan();return;}
    if(n==61901){
        if(standaloneLive||liveDocument||homeVisible)return;
        if(app.path().empty()){action(4);return;}
        const auto original=app.path();
        textDialog("Save as Version",documentFile().getFileNameWithoutExtension()+" - Version",[this,original](juce::String name){
            if(app.path()!=original)throw std::runtime_error("Project changed; reopen Save as Version");
            saveVersion(name);
        });return;
    }
    if(n>=1000){auto at=static_cast<std::size_t>(n-1000);if(at<prefs.recent_projects.size()){const auto f=juce::File(label(prefs.recent_projects[at]));confirmDiscard([this,f]{run([&]{openFile(f);});});}return;}
    if(n==1 || n==2){confirmDiscard([this,n]{run([&]{if(n==1){const bool session=app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected";closeEditors();const bool leavingLive=liveDocument.has_value()||app.workspace()==mrs::desktop::Workspace::live;app.new_project(session?prefs.rate:48000);liveDocument.reset();liveFile=juce::File();liveShowLease.reset();prepareLiveInterface(false);if(leavingLive)app.workspace(mrs::desktop::Workspace::arrange);resetDevice();selectedClip.reset();selectedTrack.reset();refresh(true);showProjectHome(false);reconnectDevice(session);}else choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const auto& f){openFile(f);},"*.mrsproject;*.mrlive");});});}
    else if(n==3){if(documentFile()==juce::File())action(4);else saveFile(documentFile());}
    else if(n==4)choose(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::warnAboutOverwriting,[this](const auto& f){if(standaloneLive)saveLiveAs(f);else saveFile(f.withFileExtension(liveDocument?"mrlive":"mrsproject"));},liveDocument?"*.mrlive":"*.mrsproject");
    else if(n==5)choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const auto& f){importFiles({f.getFullPathName()});},"*.wav");
    else if((n==10||n==11)&&app.workspace()==mrs::desktop::Workspace::live&&(liveShowEditing||(liveDocument&&liveDocument->projects.empty()))){undoLiveInterface(n==11);}
    else if(n==10 || n==11){if(!app.history_preserves_plugins(n==11))closeEditors(true);if(n==10)app.undo();else app.redo();refresh(true);}
    else if(n==20)selectedTrack=app.add_audio_track("Audio "+std::to_string(project()->tracks.size()+1));
    else if(n==28)selectedTrack=app.add_instrument_track("Instrument "+std::to_string(project()->tracks.size()+1));
    else if(n==42)app.midi_panic();
    else if(n==29)selectedTrack=app.add_fx_channel("FX "+std::to_string(project()->tracks.size()+1));
    else if(n==21)selectedTrack=app.add_bus("Bus "+std::to_string(project()->tracks.size()+1));
    else if(n==22 && selectedTrack)renameTrack(*selectedTrack);
    else if(n==60)freezeSelection();
    else if(n==61)freezeTrack(selectedTrack,true);
    else if(n==23 && selectedTrack){const auto tracks=folderSelection(selectedTrack);closeEditors();app.remove_tracks(tracks);selectedTracks.clear();selectedTrack.reset();selectedClip.reset();}
    else if((n==26 || n==27) && selectedTrack){const auto p=project();for(std::size_t i=0;i<p->tracks.size();++i)if(p->tracks[i].id==selectedTrack && ((n==26&&i>0)||(n==27&&i+1<p->tracks.size())))app.reorder_track(*selectedTrack,n==26?i-1:i+1);}
    else if(n==947){view.followTempo=!view.followTempo;saveSettings();}
    else if(n==47){textDialog("Project tempo (BPM at project start)",juce::String(project()->time.tempos.front().bpm),[this](juce::String text){std::size_t used{};const auto value=std::stod(text.toStdString(),&used);if(used!=static_cast<std::size_t>(text.length()))throw std::runtime_error("Enter a valid BPM number");const auto time=project()->time;auto points=time.tempos;points.front().bpm=value;editProjectTempos(time,std::move(points));});}
    else if(n==43 && selectedTrack){const mrs::Timeline t(project()->time,project()->sample_rate);selectedClip=app.create_midi_clip(*selectedTrack,t.to_ticks(app.engine()->state().sample));openMidiClip(*selectedClip);}
    else if(n==44 && selectedClip){openMidiClip(*selectedClip);}
    else if(n==45 && juce::Component::getCurrentlyFocusedComponent()==arrangement.get()&&arrangement->automationClipboardAction(1)){}
    else if(n==45 && arrangement->markers->hasSelection()){arrangement->markers->duplicateSelected();}
    else if(n==45 && arrangement->sections->hasSelection()){arrangement->sections->duplicateSelected();}
    else if(n==45 && arrangement->chords->hasSelection()){arrangement->chords->duplicateSelected();}
    else if(n==45 && selectedClip){
        if(standaloneLive){activateClip(app.duplicate_clip(*selectedClip));}
        else {
            const auto p=project();const mrs::Timeline time(p->time,p->sample_rate);
            std::vector<mrs::Id> ids;mrs::Tick first=mrs::max_tick,last{};
            for(const auto& c:p->clips)if(c.id==selectedClip||selectedClips.contains(c.id.value)){
                ids.push_back(c.id);
                const auto start=mrs::clip_start(c,time),end=mrs::clip_end(c,time);
                const auto at=c.midi?c.midi->start:time.to_ticks(start);
                auto finish=c.midi?c.midi->start+c.midi->length:time.to_ticks(end);
                if(!c.midi&&finish<mrs::max_tick&&time.to_samples(finish)<end)++finish;
                first=std::min(first,at);last=std::max(last,finish);
            }
            if(!ids.empty()){
                const auto delta=musicalDuplicateDelta(time,first,last,ids.size(),nextArrangerGridDelta(p->time,first,arrangement->displaySpacing()),true);
                if(delta>0){
                    const auto copies=app.duplicate_clips_at_ticks(std::move(ids),delta);
                    activateClip(copies.front());selectedClips.clear();for(const auto& id:copies)selectedClips.insert(id.value);
                }
            }
        }
    }
    else if(n==52){std::vector<mrs::Id> ids;for(const auto& c:project()->clips)if(selectedClips.contains(c.id.value)||c.id==selectedClip)ids.push_back(c.id);activateClip(app.merge_midi_clips(std::move(ids)));}
    else if(n==46 && selectedClip){if(app.recording())throw std::runtime_error("Stop recording before changing loop");const auto p=project();const mrs::Timeline t(p->time,p->sample_rate);auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==*selectedClip;});if(c!=p->clips.end())app.services().transport->set_loop(mrs::LoopRange{mrs::clip_start(*c,t),mrs::clip_end(*c,t)});}
    else if(n==24 && arrangement->sections->hasSelection()){arrangement->sections->splitSelected(mrs::Timeline(project()->time,project()->sample_rate).to_ticks(app.engine()->state().sample));}
    else if(n==24 && arrangement->chords->hasSelection()){arrangement->chords->splitSelected(mrs::Timeline(project()->time,project()->sample_rate).to_ticks(app.engine()->state().sample));}
    else if(n==24 && selectedClip){std::vector<mrs::Id> ids;for(const auto& c:project()->clips)if(selectedClips.contains(c.id.value)||c.id==selectedClip)ids.push_back(c.id);const auto rights=app.split_clips(std::move(ids),app.engine()->state().sample);activateClip(rights.front());selectedClips.clear();for(const auto& id:rights)selectedClips.insert(id.value);}
    else if(n==25 && arrangement->keys->hasSelection()){arrangement->keys->removeSelected();}
    else if(n==25 && arrangement->meters->hasSelection()){arrangement->meters->removeSelected();}
    else if(n==25 && arrangement->tempos->hasSelection()){arrangement->tempos->removeSelected();}
    else if(n==25 && arrangement->sections->hasSelection()){arrangement->sections->removeSelected();}
    else if(n==25 && arrangement->markers->hasSelection()){arrangement->markers->removeSelected();}
    else if(n==25 && arrangement->chords->hasSelection()){arrangement->chords->removeSelected();}
    else if(n==25 && selectedClip){std::vector<mrs::Id> clips;for(const auto& c:project()->clips)if(selectedClips.contains(c.id.value)||c.id==selectedClip)clips.push_back(c.id);app.remove_clips(std::move(clips));selectedClip.reset();selectedClips.clear();}
    else if(n==30){if(app.workspace()==mrs::desktop::Workspace::live&&liveDocument&&!liveDocument->currentLinked()&&!liveTransportReady())throw std::runtime_error("Playback is not available for this item");app.stop_library_preview();app.play();}else if(n==31){if(arrangement)arrangement->finishAutomationKnob();app.pause();}else if(n==32){if(arrangement)arrangement->finishAutomationKnob();if(app.recording())app.stop_recording();app.stop();}
    else if(n==33){if(app.workspace()==mrs::desktop::Workspace::live&&liveDocument&&!liveDocument->currentLinked())throw std::runtime_error("Recording is not available for this item");if(app.recording()){app.stop_recording();app.stop();refresh(true);}else app.start_project_recording(path(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio").getChildFile("Projects")));}
    else if(n==48)app.musical().previous_marker();else if(n==49)app.musical().next_marker();else if(n==50||n==51)navigationMenu(n==50);
    else if(n==34)app.musical().previous_section();else if(n==35)app.musical().next_section();
    else if(n==36){if(app.recording())throw std::runtime_error("Stop recording before changing loop");if(displayState().loop)app.musical().clear_loop();else if(const auto range=arrangement->rememberedLoop())app.services().transport->set_loop(range);else if(app.musical().state().current_section)app.musical().loop_section(app.musical().state().current_section->id);}
    else if(n==40)audioSettings();
    else if(n==52)aiPermissions();
    else if(n==54)aiAssistant();
    else if(n==41)showProfiling();
});}
void Desktop::setKnifeMode(bool enabled){knifeMode=enabled;arrangement->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));arrangement->sections->cancel();arrangement->chords->cancel();pointerTool.setToggleState(!enabled,juce::dontSendNotification);knifeTool.setToggleState(enabled,juce::dontSendNotification);arrangement->setMouseCursor(enabled?juce::MouseCursor::CrosshairCursor:juce::MouseCursor::NormalCursor);}
void Desktop::setWorkspace(mrs::desktop::Workspace w){if((standaloneLive||liveDocument)&&w!=mrs::desktop::Workspace::live)return;app.workspace(w);prefs.workspace=w;if(dockedEditor&&dockedClip)dockedEditor->setVisible(w==mrs::desktop::Workspace::edit);resized();refresh();}
juce::String Desktop::projectCaption() const{return (liveDocument?liveDocument->title:app.path().empty()?label(project()->title):juce::String(app.path().stem().wstring().c_str()))+(documentDirty()?" *":"");}
void Desktop::resized(){if(homeVisible&&home){for(auto* child:getChildren())if(child!=home.get())child->setVisible(false);home->setBounds(getLocalBounds());home->toFront(false);return;}
    if(liveWorkspace && app.workspace()==mrs::desktop::Workspace::live){liveLayoutActive=true;for(auto* child:getChildren())child->setVisible(child==liveWorkspace.get());liveWorkspace->setBounds(getLocalBounds());liveWorkspace->toFront(false);return;}
    if(liveLayoutActive){for(auto* child:getChildren())if(child!=home.get()&&child!=liveWorkspace.get())child->setVisible(true);liveLayoutActive=false;}
    if(home)home->setVisible(false);if(liveWorkspace)liveWorkspace->setVisible(false);
    menu.setBounds(0,0,getWidth(),26);projectTitle.setBounds(440,0,juce::jmax(0,getWidth()-880),26);int x=8;
    addTrack.setVisible(false);addBus.setVisible(false);remove.setVisible(false);

    split.setVisible(false);for(auto* b:{&pointerTool,&knifeTool,&undo,&redo,&duplicate,&zoomIn,&zoomOut,&fit,&snapButton}){const int width=32;b->setBounds(x,34,width,28);x+=width+5;if(b==&knifeTool)x+=8;}
    clickButton.setBounds(getWidth()-340,getHeight()-34,30,30);countButton.setBounds(getWidth()-306,getHeight()-34,30,30);
    browserWidth=juce::jlimit(200,juce::jmax(200,juce::jmin(700,getWidth()-700)),browserWidth);
    const int inspectorZone=inspectorVisible?juce::jlimit(0,360,getWidth()-(sidebar?browserWidth:0)-16-480):0;
    const int inspectorWidth=inspectorVisible?juce::jmin(juce::jlimit(240,360,view.channelInspectorWidth),inspectorZone):0;
    const int inspectorGap=inspectorWidth?6:0;
    // The inspector is a left dock: the Arrange channels keep their position
    // relative to the arrangement, the dock precedes them.
    const int inspectorIndent=inspectorWidth+inspectorGap;
    const int available=getWidth()-(sidebar?browserWidth:0)-16-inspectorIndent;
    const bool showMix=app.workspace()==mrs::desktop::Workspace::mix;
    const bool showEdit=app.workspace()==mrs::desktop::Workspace::edit&&dockedClip&&dockedEditor&&dockedEditor->isVisible();
    const bool instrumentChannels=std::any_of(project()->tracks.begin(),project()->tracks.end(),[](const auto& track){return track.kind==mrs::TrackKind::instrument;});
    const int footerHeight=standaloneLive&&getWidth()>=1500?42:58;
    const bool araDock=showEdit&&static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"]);
    const bool fullHeightEditor=araDock||(showEdit&&!standaloneLive&&
        (static_cast<bool>(dockedEditor->getProperties()["mrs-midi-editor"])||
         static_cast<bool>(dockedEditor->getProperties()["mrs-pitch-editor"])));
    const int maxHeight=fullHeightEditor?juce::jmax(0,getHeight()-arrangeTop-footerHeight):juce::jmax(instrumentChannels?436+(showMix?mixerNameExtra:0):260,getHeight()-292);
    const int insertHeight=mixerInsertHeight();
    // mixerHeight remains the legacy base height, not the total dock height.
    // Keep the fixed fader/pan and lower controls; reserve one visible send row on tracks.
    const int baseHeight=juce::jmax(juce::jmax(260,(project()->tracks.empty()?352:instrumentChannels?436:380)+mixerNameExtra-insertHeight),view.mixerHeight);
    const int mixerHeight=showEdit?juce::jmin(maxHeight,view.editorHeight):showMix ? juce::jmin(maxHeight,baseHeight+insertHeight) : 0;
    const int mixerShift=showMix?14:0; // Move the whole mixer down, keeping strip/fader dimensions.
    arrangeArea={8+inspectorIndent,arrangeTop,available,getHeight()-arrangeTop-footerHeight-mixerHeight+mixerShift};arrangement->setBounds(arrangeArea);
    if(channelInspector){const bool show=inspectorVisible&&inspectorWidth>0&&!homeVisible;channelInspector->setVisible(show);
        if(show)channelInspector->setBounds(8,arrangeTop,inspectorWidth,getHeight()-arrangeTop-footerHeight);}
    mixArea={8+inspectorIndent,arrangeArea.getBottom()+6,available,mixerHeight-6-mixerShift};
    mixerDivider.setVisible(showMix||showEdit);mixerDivider.setBounds(8+inspectorIndent,arrangeArea.getBottom(),available,6);
    if(dockedEditor){dockedEditor->setVisible(showEdit);if(showEdit)dockedEditor->setBounds(mixArea);}
    mixerViewport.setVisible(showMix);if(master)master->setVisible(showMix);
    if(showMix){mixerViewport.setBounds(mixArea.withTrimmedRight(88));mixerBody.setSize(juce::jmax(mixerViewport.getWidth(),mixerColumnCount*88),mixArea.getHeight());
        for(std::size_t i=0;i<mixer.size();++i)if(i<mixerColumns.size()&&mixerColumns[i]>=0){mixer[i]->setBounds(mixerColumns[i]*88,0,86,mixerBody.getHeight());mixer[i]->resized();}
        for(std::size_t i=0;i<mixerFolders.size();++i){mixerFolders[i]->setBounds(mixerFolderColumns[i]*88,0,86,mixerBody.getHeight());mixerFolders[i]->resized();}
        if(master){master->setBounds(mixArea.getRight()-86,mixArea.getY(),86,mixArea.getHeight());master->resized();}}
    browserWidth=juce::jlimit(200,juce::jmax(200,juce::jmin(700,getWidth()-700)),browserWidth);
    browserDivider.setVisible(sidebar);browserDivider.setBounds(getWidth()-browserWidth-8,arrangeTop,8,getHeight()-arrangeTop-footerHeight);
    browser->setVisible(sidebar);browser->setBounds(getWidth()-browserWidth,arrangeTop,browserWidth-8,getHeight()-arrangeTop-footerHeight);
    x=transportStart();navigationMode.setBounds(x,getHeight()-34,86,30);x+=96;for(auto* b:{&play,&pause,&stop,&record,&previous,&next,&loop}){b->setBounds(x,getHeight()-34,36,30);x+=40;}for(auto* b:{&clickButton,&countButton}){b->setBounds(x,getHeight()-34,32,30);x+=36;}
    x=getWidth()-260;for(auto* b:{&editButton,&mixButton,&brows}){b->setBounds(x,getHeight()-34,78,30);x+=84;}
    inspectorButton.setBounds(8,getHeight()-30,24,24);
    cpuReadout.setBounds(40,getHeight()-29,88,20);audioCpuBar.setBounds(132,getHeight()-21,90,4);
    latencyReadout.setBounds(228,getHeight()-29,188,20);
    shellStatus.setVisible(shellTheme!=nullptr);shellTime.setVisible(shellTheme!=nullptr);if(shellTheme)layoutShell();
    layoutMusicalFooter();
}
int Desktop::transportStart() const {
    const int preferred=juce::jmax(400,(getWidth()-520)/2);
    return standaloneLive?preferred:juce::jmin(preferred,getWidth()-260-448-246);
}
void Desktop::layoutMusicalFooter(){
    for(auto* field:{&projectKeyButton,&tempoReadout,&meterReadout})field->setVisible(!standaloneLive);
    if(standaloneLive)return;
    const int x=countButton.getRight()+6,y=countButton.getY()+(countButton.getHeight()-22)/2;
    projectKeyButton.setBounds(x,y,72,22);
    tempoReadout.setBounds(x+76,y,90,22);
    meterReadout.setBounds(x+170,y,72,22);
    if(!shellTheme){
        const int width=juce::jmax(0,navigationMode.getX()-228-8);
        latencyReadout.setBounds(228,getHeight()-29,juce::jmin(188,width),20);
        if(width<150)latencyReadout.setBounds(40,getHeight()-50,juce::jmax(0,navigationMode.getX()-48),16);
    }
}
juce::String Desktop::footerStatus(){
    auto s=message.isEmpty()?(app.recording()?juce::String("RECORDING | ")+label(app.audio_name()):label(app.audio_name())):message;
    const auto head=displayState();if(head.count_remaining)s="COUNT-IN "+juce::String(static_cast<double>(head.count_remaining)/project()->sample_rate,1)+" s | "+label(app.audio_name());
    if(app.engine()->profile().enabled)s+=" | PROF";
    if(message.isEmpty()){const auto samples=app.engine()->compensation().output;s+="  |  PDC "+juce::String(static_cast<double>(samples)*1000/project()->sample_rate,2)+" ms";
        const auto metrics=app.engine()->metrics();const bool hardware=app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected";
        if(hardware){s+="  |  B "+(metrics.callbacks?juce::String(metrics.min_frames)+(metrics.min_frames==metrics.max_frames?juce::String():"-"+juce::String(metrics.max_frames)):juce::String("--"));
            s+="  |  XR "+juce::String(static_cast<juce::int64>(metrics.input_underflows+metrics.input_overflows+metrics.output_underflows+metrics.output_overflows));
            s+="  |  Late "+juce::String(static_cast<juce::int64>(metrics.deadline_misses));
            s+="  |  D "+juce::String(static_cast<juce::int64>(metrics.disk_underruns));
            s+="  |  W "+juce::String(metrics.processing_workers);if(metrics.process_buffer_frames)s+="  |  A "+juce::String(metrics.anticipation_active?metrics.ahead_buffered_frames:0)+"/"+juce::String(metrics.process_buffer_frames)+(metrics.mixed_anticipation?" mixed":metrics.anticipation_active?juce::String():" direct")+" U"+juce::String(static_cast<juce::int64>(metrics.ahead_underruns));if(metrics.processing_fault)s+=metrics.worker_timeouts?" PROCESSING FAULT (worker timeout): reconnect audio":" PROCESSING FAULT: reconnect audio";}}
    return s;
}
void Desktop::paint(juce::Graphics& g){g.fillAll(juce::Colour(surface));if(shellTheme&&!homeVisible)paintShell(g);g.setFont(theme.font(12));
    if(assetSkin()&&!homeVisible){g.setColour(juce::Colour(surface));g.fillRect(mixArea);}
    const auto head=displayState();
    // Keep errors/count-in visible; routine driver/counter status lives in CPU tooltip.
    if(!message.isEmpty()||head.count_remaining){g.setColour(message.isEmpty()?juce::Colours::lightgrey:juce::Colours::orange);g.drawText(message.isEmpty()?"COUNT-IN "+juce::String(static_cast<double>(head.count_remaining)/project()->sample_rate,1)+" s":message,10,getHeight()-55,getWidth()-512,16,juce::Justification::left);}
    if(sidebar){g.setColour(juce::Colour(separatorColour));g.fillRect(browserDivider.getX()+3,browserDivider.getY(),2,browserDivider.getHeight());}
    if(mixerDivider.isVisible()){g.setColour(juce::Colour(separatorColour));g.fillRect(mixerDivider.getBounds().withHeight(1).translated(0,2));}
    if(!shellTheme){g.setColour(juce::Colours::whitesmoke);g.drawText(juce::String(static_cast<double>(head.sample)/project()->sample_rate,2)+" s",play.getX()-86,getHeight()-(!standaloneLive||getWidth()<1500?56:33),80,28,juce::Justification::right);}
}
void Desktop::mouseDown(const juce::MouseEvent& e){const auto local=e.getEventRelativeTo(this);if(e.mods.isPopupMenu()&&mixArea.contains(local.getPosition())){showChannelMenu({},e.getScreenPosition());return;}resizingBrowser=sidebar&&browserDivider.getBounds().contains(local.getPosition());resizingMixer=mixerDivider.isVisible()&&mixerDivider.getBounds().contains(local.getPosition());mixerDragHeight=app.workspace()==mrs::desktop::Workspace::edit?mixArea.getHeight()+6:mixArea.getHeight()+20-mixerInsertHeight();mixerDragY=local.y;
    araDockResizeFrame={};pendingAraDockHeight.reset();resizingAraDock=nullptr;
    if(resizingMixer&&app.workspace()==mrs::desktop::Workspace::edit&&dockedEditor&&static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"])){
        resizingAraDock=dockedEditor.get();araDockResizeFrame=juce::VBlankAttachment(this,[this](double){flushAraDockResize();});
    }
}
void Desktop::resizeBrowser(int width){browserWidth=juce::jlimit(200,juce::jmax(200,juce::jmin(700,getWidth()-700)),width);resized();repaint();}
int Desktop::mixerInsertHeight() const {
    std::size_t rows=project()->master_inserts.size();
    int height=static_cast<int>(rows)*20;
    for(const auto& track:project()->tracks)height=std::max(height,static_cast<int>(track.inserts.size())*20+static_cast<int>(track.sends.size())*24+24);
    return height; // Inserts and bottom send rows share the expandable area.
}
void Desktop::resizeSendArea(int height){
    int maximum=0;for(const auto& strip:mixer)maximum=juce::jmax(maximum,strip->gain.getY()-56-8-24);
    sendAreaHeight=juce::jlimit(juce::jmin(24,maximum),maximum,height);
    for(auto& strip:mixer){strip->resized();strip->repaint();}if(master){master->resized();master->repaint();}
}
void Desktop::resizeMixer(int height){
    const auto previousHeight=app.workspace()==mrs::desktop::Workspace::edit?view.editorHeight:view.mixerHeight;
    if(app.workspace()==mrs::desktop::Workspace::edit){
        const bool araDock=dockedEditor&&static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"]);
        const bool fullHeightEditor=araDock||(!standaloneLive&&dockedEditor&&
            (static_cast<bool>(dockedEditor->getProperties()["mrs-midi-editor"])||
             static_cast<bool>(dockedEditor->getProperties()["mrs-pitch-editor"])));
        const int maximum=fullHeightEditor?juce::jmax(0,getHeight()-arrangeTop-(standaloneLive&&getWidth()>=1500?42:58)):juce::jmax(500,getHeight()-290);
        view.editorHeight=juce::jlimit(juce::jmin(500,maximum),maximum,height);
    }
    else {
        const int inserts=mixerInsertHeight();
        const bool instrumentChannels=std::any_of(project()->tracks.begin(),project()->tracks.end(),[](const auto& track){return track.kind==mrs::TrackKind::instrument;});
        const int minimum=juce::jmax(260,(project()->tracks.empty()?352:instrumentChannels?436:380)+mixerNameExtra-inserts);
        const int maximum=juce::jmax(minimum,getHeight()-292-inserts);
        view.mixerHeight=juce::jlimit(minimum,maximum,height);
    }
    if(previousHeight==(app.workspace()==mrs::desktop::Workspace::edit?view.editorHeight:view.mixerHeight))return;
    resized();repaint();
}
void Desktop::updatePerformance(const mrs::audio::DeviceStatus& status,bool hardware){
    const bool running=hardware&&status.phase==mrs::audio::DevicePhase::running;
    const bool measured=running&&std::isfinite(status.cpu_load)&&status.cpu_load>=0;
    const auto now=juce::Time::getMillisecondCounterHiRes();
    if(measured){const auto dt=juce::jlimit(0.,1.,(now-cpuUpdateMs)/1000.);displayedCpu=cpuMeasured?displayedCpu+(1-std::exp(-dt/.7))*(status.cpu_load-displayedCpu):status.cpu_load;}else displayedCpu=0;
    cpuUpdateMs=now;cpuMeasured=measured;audioCpu=juce::jlimit(0.,1.,displayedCpu);
    const auto diagnostic=footerStatus();
    cpuReadout.setTooltip("Driver callback wall time / deadline; excludes summed parallel worker CPU. Engine profiling is in the Transport menu.\n"+diagnostic);
    audioCpuBar.setTooltip(diagnostic);
    cpuReadout.setText(measured?"CPU "+juce::String(displayedCpu*100,1)+"%":"CPU --%",juce::dontSendNotification);
    audioCpuBar.setColour(juce::ProgressBar::foregroundColourId,juce::Colour(accent));
    auto latency=[&](double value){return running&&std::isfinite(value)&&value>=0?juce::String(value,2):juce::String("--");};
    auto text="Latency I "+latency(status.input_latency_ms)+" / O "+latency(status.output_latency_ms)+" ms";
    const auto metrics=app.engine()->metrics();
    if(metrics.monitoring_available)text+=" | Mon "+latency(status.input_latency_ms+status.output_latency_ms+static_cast<double>(metrics.monitoring_compensation_frames)*1000/project()->sample_rate);
    latencyReadout.setText(text,juce::dontSendNotification);
    latencyReadout.setTooltip("I/O: driver-reported ms. Mon: estimated input + output + fixed PDC; no Process Buffer hold on live input. Not a measured acoustic round trip. High-latency inserts remain active.");
}
void Desktop::flushAraDockResize(){
    if(!pendingAraDockHeight)return;const int height=*pendingAraDockHeight;pendingAraDockHeight.reset();
    if(resizingMixer&&resizingAraDock&&dockedEditor.get()==resizingAraDock.getComponent()&&app.workspace()==mrs::desktop::Workspace::edit)resizeMixer(height);
}
void Desktop::mouseDrag(const juce::MouseEvent& e){const auto local=e.getEventRelativeTo(this);if(resizingBrowser)resizeBrowser(getWidth()-local.x);if(resizingMixer){const int height=mixerDragHeight+mixerDragY-local.y;if(resizingAraDock)pendingAraDockHeight=height;else resizeMixer(height);}}
void Desktop::mouseUp(const juce::MouseEvent&){flushAraDockResize();araDockResizeFrame={};pendingAraDockHeight.reset();resizingAraDock=nullptr;if(resizingBrowser||resizingMixer)saveSettings();resizingBrowser=resizingMixer=false;}
void Desktop::refresh(bool force,bool preserveEditorsOnTrackAppend){
    // Native Live owns its own visible UI via LiveWorkspace (15 Hz). Updating
    // the hidden Studio arrange/mixer tree on every Live click or 30 Hz tick
    // can trigger expensive UI rebuilds unrelated to the performed gesture.
    // Preserve full Studio refresh for explicit force loads/transitions.
    if(!force && standaloneLive && liveDocument &&
       app.workspace()==mrs::desktop::Workspace::live) {
        app.musical().refresh();
        return;
    }
    mrs::ai::Selection aiSelection;if(selectedTrack)aiSelection.entities.push_back({mrs::ai::EntityKind::track,*selectedTrack});if(selectedClip)aiSelection.entities.push_back({mrs::ai::EntityKind::clip,*selectedClip});app.set_ai_selection(std::move(aiSelection));
    if(insertPowerProject!=app.services().projects){insertPowerRecall.clear();insertPowerProject=app.services().projects;}
    if(insertDrag&&insertDrag->store!=app.services().projects)insertDrag.reset();if(!app.recording()){recordingPreview.clear();audioRecordingPreview.clear();}std::erase_if(selectedClips,[&](const auto& value){const auto p=project();return std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id.value==value;});});const auto p=project();const auto state=app.services().projects->state();
    std::vector<mrs::Id> current;for(const auto& t:p->tracks)current.push_back(t.id);
    const bool replaced=displayedStore!=app.services().projects;
    if(replaced){selectedTracks.clear();displayedStore=app.services().projects;visualTransport.reset();revision=~0ULL;peaks={};masterPeak={};arrangement->horizontal=0;arrangement->vertical=0;mixerViewport.setViewPosition(0,0);}
    if(replaced||current!=ids){auto oldIds=ids,newIds=current;const auto byId=[](const auto& a,const auto& b){return a.value<b.value;};std::sort(oldIds.begin(),oldIds.end(),byId);std::sort(newIds.begin(),newIds.end(),byId);const bool reorder=!replaced&&oldIds==newIds;
        const bool appendWithRetainedInserts=preserveEditorsOnTrackAppend&&!replaced&&editorGeneration==app.insert_generation()
            &&current.size()>ids.size()&&std::equal(ids.begin(),ids.end(),current.begin());
        if(!reorder&&!appendWithRetainedInserts)closeEditors();cancelPreview();ids=current;if(reorder){std::vector<std::unique_ptr<Strip>> ordered;for(const auto& id:current){auto at=std::find_if(mixer.begin(),mixer.end(),[&](const auto& s){return s&&s->target==id;});ordered.push_back(std::move(*at));}mixer=std::move(ordered);arrangement->rebuild();resized();}else{mixer.clear();for(const auto& t:p->tracks){auto s=std::make_unique<Strip>(*this,t.id);mixerBody.addAndMakeVisible(*s);mixer.push_back(std::move(s));}
        master=std::make_unique<Strip>(*this,std::nullopt);addAndMakeVisible(*master);arrangement->rows.clear();arrangement->rebuild();resized();}}
    const bool projectChanged=force||revision!=state.revision;
    if(projectChanged){
        // Keep pedal delivery independent of the 30 Hz repaint cycle.
        if(!standaloneLive&&std::ranges::any_of(p->tracks,[](const auto& t){return !t.control.port.empty();})){
            struct ControlTimer final:juce::Timer {
                Desktop& desktop;
                explicit ControlTimer(Desktop& d):desktop(d){startTimer(8);}
                void timerCallback()override{
                    try{desktop.app.poll_controls();}
                    catch(const std::exception& e){desktop.message=label(e.what());}
                }
            };
            if(!midiControlTimer)midiControlTimer=std::make_unique<ControlTimer>(*this);
        }else midiControlTimer.reset();
        mrs::diagnostics::event("project_snapshot title="+p->title+" tracks="+std::to_string(p->tracks.size())+" clips="+std::to_string(p->clips.size())+" revision="+std::to_string(state.revision)+" insert_generation="+std::to_string(app.insert_generation()));
        for(const auto& t:p->tracks)for(const auto& fx:t.inserts)if(fx.kind==mrs::InsertKind::vst3)mrs::diagnostics::event("plugin track="+t.name+" name="+fx.plugin_name+" path="+fx.plugin_path+" class="+fx.class_id);
        for(const auto& fx:p->master_inserts)if(fx.kind==mrs::InsertKind::vst3)mrs::diagnostics::event("plugin master name="+fx.plugin_name+" path="+fx.plugin_path+" class="+fx.class_id);
        std::erase_if(selectedTracks,[&](const auto& id){return std::none_of(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id.value==id;});});arrangement->rebuildFolderLayout();arrangement->syncFolderChannels();arrangement->resized();rebuildMixerFolders();
        try{app.prepare_waveforms();}catch(const std::exception& e){message="Missing or unreadable media: "+juce::String::fromUTF8(e.what());}
        for(auto& s:mixer)s->sync();for(auto& s:mixerFolders)s->sync();for(auto& s:arrangement->rows)s->sync();if(master)master->sync();refreshPresetLists();if(channelInspector)channelInspector->syncStretchSelection();revision=state.revision;syncMidiEditorModes();resized();}
    // Arm is transient host state and may change without a project revision.
    if(assetSkin()){for(auto& s:mixer)s->refreshArmState();for(auto& s:arrangement->rows)s->refreshArmState();}
    navigationMode.setEnabled(!app.recording());previous.setEnabled(!app.recording());next.setEnabled(!app.recording());
    refreshMusicalContext();
    projectTitle.setText(projectCaption(),juce::dontSendNotification);
    undo.setEnabled(state.can_undo);redo.setEnabled(state.can_redo);
    arrangement->keys->sync(replaced);arrangement->meters->sync(replaced);arrangement->tempos->sync(replaced);arrangement->sections->sync(replaced);
    arrangement->chords->sync(replaced);
    arrangement->markers->sync(replaced);
    duplicate.setEnabled((selectedClip.has_value()||arrangement->chords->hasSelection()||arrangement->sections->hasSelection()||arrangement->markers->hasSelection())&&!app.recording());
    remove.setButtonText(arrangement->markers->hasSelection()?"Del mark":arrangement->chords->hasSelection()?"Del chord":"Del clip");
    editButton.setToggleState(clipEditorOpen(),juce::dontSendNotification);
    mixButton.setToggleState(app.workspace()==mrs::desktop::Workspace::mix,juce::dontSendNotification);
    record.setToggleState(app.recording(),juce::dontSendNotification);loop.setToggleState(displayState().loop.has_value(),juce::dontSendNotification);
    const auto click=app.click_settings();clickButton.setToggleState(click.playback||click.recording,juce::dontSendNotification);clickButton.setEnabled(!app.recording());countButton.setEnabled(!app.recording());countButton.setButtonText(click.count_bars?"Count "+juce::String(click.count_bars):"Count off");countButton.setToggleState(click.count_bars>0,juce::dontSendNotification);
    brows.setToggleState(sidebar,juce::dontSendNotification);inspectorButton.setToggleState(inspectorVisible,juce::dontSendNotification);if(shellTheme)refreshShell();syncInspector(projectChanged);
    if(!standaloneLive&&app.workspace()!=mrs::desktop::Workspace::live){
        const auto head=displayState();
        std::optional<mrs::Timeline> time;
        if(head.playback==mrs::PlaybackState::playing&&!head.count_remaining&&std::ranges::any_of(p->tracks,[](const auto& t){return !t.automation.empty();}))time.emplace(p->time,p->sample_rate);
        const auto update=[&](auto& strips){for(auto& strip:strips)strip->refreshMixAutomation(*p,time?&*time:nullptr,head.sample);};
        update(mixer);update(arrangement->rows);
        if(channelInspector)channelInspector->refreshMixAutomation(*p,time?&*time:nullptr,head.sample);
    }
    repaint();arrangement->repaint();
}
void Desktop::syncInspector(bool projectChanged){if(!channelInspector)return;channelInspector->setTargets(selectedTrack,selectedFolder,projectChanged);channelInspector->syncStretchAvailability();}
void Desktop::toggleInspector(){inspectorVisible=!inspectorVisible;view.channelInspector=inspectorVisible;inspectorButton.setToggleState(inspectorVisible,juce::dontSendNotification);resized();repaint();saveSettings();}
bool Desktop::inspectorPanelVisible() const{return channelInspector&&channelInspector->isVisible();}
std::optional<mrs::Id> Desktop::inspectorPanelChannel() const{return channelInspector?channelInspector->channel():std::nullopt;}
std::optional<mrs::Id> Desktop::inspectorPanelFolder() const{return channelInspector?channelInspector->folder():std::nullopt;}
void Desktop::refreshMusicalContext(){
    app.musical().refresh();
    const auto& nextContext=app.musical().state();
    const bool labelsChanged=displayedMusical.project!=nextContext.project||
        displayedMusical.current_chord!=nextContext.current_chord||displayedMusical.next_chord!=nextContext.next_chord||
        displayedMusical.current_section!=nextContext.current_section||displayedMusical.next_section!=nextContext.next_section||
        displayedMusical.current_marker!=nextContext.current_marker||displayedMusical.next_marker!=nextContext.next_marker;
    const auto id=[](const auto& value)->std::optional<mrs::Id>{return value?std::optional<mrs::Id>(value->id):std::nullopt;};
    // Interpolation must not leave the line on the old side of a musical boundary.
    if(id(displayedMusical.current_chord)!=id(nextContext.current_chord)||
       id(displayedMusical.current_section)!=id(nextContext.current_section)||
       id(displayedMusical.current_marker)!=id(nextContext.current_marker))visualTransport.reset();
    displayedMusical=nextContext;
    projectKeyButton.setText(keyCaption(displayedMusical.key),juce::dontSendNotification);
    projectKeyButton.setEnabled(!app.recording());
    const auto& head=displayedMusical.transport;
    const bool timingEditable=!app.recording()&&head.playback!=mrs::PlaybackState::playing&&!head.loop&&!displayState().count_remaining;
    tempoReadout.setEnabled(timingEditable);meterReadout.setEnabled(timingEditable);
    arrangement->keys->updateCaption(displayedMusical.key_point);
    tempoReadout.setText(juce::String(displayedMusical.bpm,displayedMusical.bpm==std::floor(displayedMusical.bpm)?0:2)+" BPM",juce::dontSendNotification);
    meterReadout.setText(juce::String(displayedMusical.meter.numerator)+"/"+juce::String(displayedMusical.meter.denominator),juce::dontSendNotification);
    arrangement->tempos->updateCaption(displayedMusical.tick);
    if(!labelsChanged)return;
    const auto caption=[](const auto& current,const auto& next,auto display,const char* empty){
        if(!current&&!next)return juce::String(empty);
        auto text=current?display(*current):juce::String("-");
        if(next)text+=juce::String::fromUTF8("  →  ")+display(*next);
        return text;
    };
    const auto chord=[](const auto& c){return label(c.symbol);};
    const auto named=[](const auto& c){return label(c.name);};
    updateMusicalLaneCaption(arrangement->chords->navigation(),caption(displayedMusical.current_chord,displayedMusical.next_chord,chord,"Chord points"));
    updateMusicalLaneCaption(arrangement->sections->navigation(),caption(displayedMusical.current_section,displayedMusical.next_section,named,"Section points"));
    updateMusicalLaneCaption(arrangement->markers->navigation(),caption(displayedMusical.current_marker,displayedMusical.next_marker,named,"Marker points"));
}
bool Desktop::busyGesture() const{if(resizingMixer||resizingBrowser||arrangement->stretchDragging()||arrangement->selectingLoop()||arrangement->keys->dragging()||arrangement->meters->dragging()||arrangement->tempos->dragging()||arrangement->sections->dragging()||arrangement->chords->dragging()||arrangement->markers->dragging())return true;for(const auto& strip:mixer)if(strip->active())return true;if(master&&master->active())return true;if(preview&&preview->active())return true;return false;}
void Desktop::setPreview(std::optional<mrs::Id> t,mrs::Track::Mix m,float gain,std::function<bool()> active){preview=MixPreview{t,m,gain,std::move(active)};app.preview_mix(t,m,gain);}
void Desktop::cancelPreview(){if(preview&&preview->sendBus&&preview->target)app.release_automation_touch(*preview->target,{mrs::TrackAutomationTarget::send,*preview->sendBus});preview.reset();app.cancel_mix_preview();}
void Desktop::finishPreview(){preview.reset();}
void Desktop::setSendPreview(mrs::Id source,mrs::Id bus,float gain,std::function<bool()> active){
    preview=MixPreview{source,{},project()->master_gain,std::move(active),bus,gain};app.preview_send_gain(source,bus,gain);
}
bool Desktop::shortcutAllowed() const {return shortcutAllowedFor(juce::Component::getCurrentlyFocusedComponent());}
bool Desktop::shortcutAllowedFor(juce::Component* focused) const {
    if(juce::Component::getCurrentlyModalComponent()!=nullptr)return false;
    if(focused && focused!=this && !isParentOf(focused))return false;
    for(auto* c=focused;c&&c!=this;c=c->getParentComponent())if(c->getComponentID()=="mr-library-browser"||c->getComponentID()=="mr-groove-results"||dynamic_cast<juce::TextEditor*>(c)||dynamic_cast<juce::ComboBox*>(c))return false;
    return true;
}
bool Desktop::workspaceShortcut(const juce::KeyPress& k){if(standaloneLive)return false;if(homeVisible||k.getModifiers().isAnyModifierKeyDown()||juce::Component::getCurrentlyModalComponent())return false;
    if(k.getKeyCode()==juce::KeyPress::F2Key){run([&]{toggleEditor();});return true;}if(k.getKeyCode()==juce::KeyPress::F3Key){const bool open=app.workspace()!=mrs::desktop::Workspace::mix;if(open&&clipEditorOpen())toggleEditor();setWorkspace(open?mrs::desktop::Workspace::mix:mrs::desktop::Workspace::arrange);return true;}if(k.getKeyCode()==juce::KeyPress::F5Key){sidebar=!sidebar;resized();repaint();return true;}return false;}
bool Desktop::toggleSelectedRiffAdapt(const std::optional<mrs::Id>& fallback){
    if(standaloneLive||app.workspace()==mrs::desktop::Workspace::live||app.recording())return false;
    const auto p=project();std::vector<mrs::Id> clipIds;
    for(const auto& clip:p->clips)if((selectedClips.contains(clip.id.value)||(selectedClips.empty()&&selectedClip==clip.id))&&mrs::desktop::Application::riff_adapt_eligible(*p,clip))clipIds.push_back(clip.id);
    if(clipIds.empty()&&fallback){const auto at=std::ranges::find(p->clips,*fallback,&mrs::Clip::id);if(at!=p->clips.end()&&mrs::desktop::Application::riff_adapt_eligible(*p,*at))clipIds.push_back(*fallback);}
    if(clipIds.empty())return false;
    run([&]{app.toggle_clip_riff_adapt(std::move(clipIds));});return true;
}
bool Desktop::keyPressed(const juce::KeyPress& k){if(workspaceShortcut(k))return true;if(!shortcutAllowed())return false;
    if(!standaloneLive&&!app.recording()&&k.getModifiers().isCtrlDown()&&!k.getModifiers().isAltDown()&&!k.getModifiers().isShiftDown()&&k.getKeyCode()==','){action(717);return true;}
    if(k.getKeyCode()==juce::KeyPress::escapeKey&&livePendingItem.isNotEmpty()){cancelLiveSwitch();return true;}
    if(k.getKeyCode()==juce::KeyPress::escapeKey&&app.stretch_status().busy){app.cancel_stretch();return true;}
    if(k.getKeyCode()==juce::KeyPress::escapeKey&&app.wav_import_status().busy){app.cancel_wav_import();return true;}
#if defined(MRS_SEPARATION_UI)
    if(k.getKeyCode()==juce::KeyPress::escapeKey&&separationJob&&(separationJob->status().state==mr::separation::State::running||separationJob->status().state==mr::separation::State::ready)){separationJob->cancel();return true;}
#endif
    if(homeVisible){if(k.getModifiers().isCtrlDown()&&k.getKeyCode()=='O'){action(2);return true;}if(k.getModifiers().isCtrlDown()&&k.getKeyCode()=='N'){action(1);return true;}return false;}
    auto c=k.getKeyCode();if(k.getModifiers().isAltDown())return false;if(k.getModifiers().isCtrlDown()){if((c=='G'||c=='g')&&!k.getModifiers().isShiftDown())return toggleSelectedRiffAdapt();if(c=='D'&&(arrangement->sections->hasSelection()||arrangement->chords->hasSelection()||arrangement->markers->hasSelection())){action(45);return true;}if(c=='E'&&!standaloneLive){action(exportAudioAction);return true;}if((c=='C'||c=='V')&&juce::Component::getCurrentlyFocusedComponent()==arrangement.get()&&arrangement->automationClipboardAction(c=='C'?0:2))return true;if(c=='Z'){action(10);return true;}if(c=='Y'){action(11);return true;}if(c=='S'){action(3);return true;}if(c=='O'){action(2);return true;}if(c=='N'){action(1);return true;}return false;}
    if(k.getModifiers().isShiftDown()){
        if(c!='M'||k.getModifiers().isCommandDown()||standaloneLive||
           app.workspace()==mrs::desktop::Workspace::live||app.recording())return false;
        std::vector<mrs::Id> clips;
        for(const auto& clip:project()->clips)
            if(selectedClips.contains(clip.id.value)||(selectedClips.empty()&&selectedClip==clip.id))
                clips.push_back(clip.id);
        if(clips.empty())return false;
        run([&]{app.toggle_clip_mute(std::move(clips));});
        return true;
    }
    if(c=='1'){setKnifeMode(false);return true;}if(c=='3'){setKnifeMode(true);return true;}if(c=='D'){action(45);return true;}if(c=='G'){action(52);return true;}if(c=='S'){action(24);return true;}if(c=='R'){action(33);return true;}if(c==juce::KeyPress::backspaceKey||c==juce::KeyPress::deleteKey){if(juce::Component::getCurrentlyFocusedComponent()==arrangement.get()&&arrangement->deleteSelectedAutomation())return true;action(25);return true;}return c==juce::KeyPress::spaceKey;
}
bool Desktop::keyStateChanged(bool){
    const bool down=juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey);
    if(!down){spaceKey(false);return false;}
    if(homeVisible||!shortcutAllowed()||juce::ModifierKeys::getCurrentModifiersRealtime().isAnyModifierKeyDown())return false;
    spaceKey(true);return true;
}
void Desktop::spaceKey(bool down,bool pausePlayback,std::function<void()> before){
    if(!down){spaceHeld=false;return;}
    if(spaceHeld)return;
    // Latch before invoking transport: nested UI messages must not retrigger it.
    spaceHeld=true;
    run([&]{if(before)before();action(app.engine()->state().playback==mrs::PlaybackState::playing?(pausePlayback?31:32):30);});
}
void Desktop::updateRecordingPreview(){
    recordingPreview=app.midi_recording_preview();auto nextWaveforms=app.audio_recording_preview();
    for(auto& takePreview:nextWaveforms)if(!takePreview.waveform){const auto old=std::find_if(audioRecordingPreview.begin(),audioRecordingPreview.end(),[&](const auto& item){return item.clip.id==takePreview.clip.id;});if(old!=audioRecordingPreview.end())takePreview.waveform=old->waveform;}
    audioRecordingPreview=std::move(nextWaveforms);
}
void Desktop::focusLost(FocusChangeType){if(!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey))spaceKey(false);}
void Desktop::timerCallback(){
    // Recover a missed key-up (e.g. focus moved out of the editor/window).
    if(spaceHeld&&!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey))spaceKey(false);
    if(app.export_active())return;try{const bool wasRecording=app.recording();app.poll();if(arrangement)arrangement->pollAutomationKnob();
    if(wasRecording&&!app.recording()&&!app.recording_stop_report().empty())
        mrs::diagnostics::event(app.recording_stop_report());
    const auto fault=app.processing_fault_report();
    if(fault.sequence!=reportedProcessingFault) {
        reportedProcessingFault=fault.sequence;
        mrs::diagnostics::event("processing_fault worker_timeouts="+std::to_string(fault.worker_timeouts)+
            " plugin_failed="+std::to_string(fault.plugin_failed)+" device="+app.audio_name()+
            " workers="+std::to_string(prefs.processing_workers)+" buffer="+std::to_string(prefs.buffer));
    }
    const auto recovered=app.processing_recovery_count();
    if(recovered!=reportedProcessingRecovery) {
        reportedProcessingRecovery=recovered;
        mrs::diagnostics::event("processing_recovered count="+std::to_string(recovered));
    }
    syncLivePlayback();pollLivePreflightJobs();
    syncLiveInstrumentPool();
#if defined(MRS_PROJECT_IMPORT_UI)
    pollProjectImportPreview();pollProjectImportCreate();
#endif
    const auto importing=app.wav_import_status();
    if(importing.busy)message="Preparing WAV import: "+juce::String(static_cast<int>(importing.progress*100.f))+"% (Esc to cancel)";
    else if(wavImportRevision!=importing.revision)message=label(importing.message);
    wavImportRevision=importing.revision;
    const auto stretching=app.stretch_status();
    if(!importing.busy){if(stretching.busy)message=label(stretching.message)+": "+juce::String(static_cast<int>(stretching.progress*100.f))+"% (Esc to cancel)";else if(stretchRevision!=stretching.revision)message=label(stretching.message);}
    stretchRevision=stretching.revision;
    // One cheap metadata check every 500ms, and only if explicitly enabled.
    if(++trackHeaderPollTick>=15){trackHeaderPollTick=0;pollTrackHeaderLayout();}if(wasRecording&&!app.recording()&&!app.recording_error().empty())message=label(app.recording_error());if(++previewTick%3==0)updateRecordingPreview();if(!app.recording()){recordingPreview.clear();audioRecordingPreview.clear();}if(dockedEditor&&!dockedClip)dockedEditor.reset();if(preview){if(preview->active()){if(preview->sendBus&&preview->target)app.preview_send_gain(*preview->target,*preview->sendBus,preview->sendGain);else app.preview_mix(preview->target,preview->mix,preview->master);}else cancelPreview();}
    updatePerformance(app.device_status(),app.audio_name()!="Offline clock (no sound)"&&app.audio_name()!="Disconnected");
    if(++diagnosticTick%150==0){mrs::audio::RealtimeState head;if(app.engine()->try_state(head))mrs::diagnostics::event("heartbeat device="+app.audio_name()+" rate="+std::to_string(project()->sample_rate)+" requested_buffer="+std::to_string(prefs.buffer)+" workers="+std::to_string(prefs.processing_workers)+" process="+std::to_string(prefs.process_buffer_frames)+" playback="+std::to_string(static_cast<int>(head.playback))+" sample="+std::to_string(head.sample)+" recording="+std::to_string(app.recording()));}
    if(editorGeneration!=app.insert_generation()){refreshInsertEditors();editorGeneration=app.insert_generation();}
    #ifdef MRS_HAS_ARA
    pollAra();
#endif
    std::erase_if(windows,[](const auto& w){return !w->isVisible();});
    if(scanner.valid()&&scanner.wait_for(std::chrono::seconds(0))==std::future_status::ready){catalog=scanner.get();browser->rebuild();}
    const auto meter=app.engine()->take_meters();for(std::size_t i=0;i<peaks.size();++i){peaks[i].left=juce::jmax(meter.tracks[i].left,peaks[i].left*.86f);peaks[i].right=juce::jmax(meter.tracks[i].right,peaks[i].right*.86f);}
    masterPeak={juce::jmax(meter.master.left,masterPeak.left*.86f),juce::jmax(meter.master.right,masterPeak.right*.86f)};
    const bool nativeLive=standaloneLive && liveDocument &&
        app.workspace()==mrs::desktop::Workspace::live;
    if(!nativeLive) {
        for(auto& s:mixer)s->repaint();
        for(auto& s:arrangement->rows){s->refreshMidiStatus();s->repaint();}
        if(master)master->repaint();
    }
    refresh();if(homeVisible&&home)home->repaint();
}catch(const std::exception& e){message=label(e.what());repaint();}}

bool Desktop::enableTrackHeaderLayout(const juce::File& file, juce::String& error) {
    // Only called from the JUCE message thread; never modifies project state.
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    auto candidate = TrackHeaderLayout::readFile(file, error);
    if (!candidate) return false; // Atomic last-known-good / built-in fallback.
    trackHeaderLayout = std::move(*candidate);
    trackHeaderLayoutSource = file;
    trackHeaderObservedStamp = file.getLastModificationTime();
    trackHeaderObservedBytes = file.getSize();
    trackHeaderPendingBytes = -1;
    if (arrangement) {
        for (auto& row : arrangement->rows) row->sync();
        arrangement->rebuildFolderLayout();
        arrangement->resized();
    }
    return true;
}

void Desktop::restoreBundledTrackHeaderLayout(){
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    // Reset only UI geometry and dev-file selection. Do not touch host bindings,
    // transport, project or audio-engine state. On failure, legacy geometry remains.
    trackHeaderHotReload=false;
    trackHeaderLayoutSource=juce::File();
    trackHeaderObservedBytes=trackHeaderPendingBytes=-1;
    int resourceSize=0;
    // JUCE mangles punctuation in BinaryData identifiers, so the source-file
    // spelling is not a safe getNamedResource key. This dedicated bundle
    // deliberately contains exactly one approved JSON layout.
    const auto* resource = MRTrackHeaderAssets::namedResourceListSize == 1
        ? MRTrackHeaderAssets::getNamedResource(MRTrackHeaderAssets::namedResourceList[0],resourceSize)
        : nullptr;
    juce::String error;
    if (!resource || resourceSize<=0)
        error="MRTrackHeaderAssets must contain exactly one non-empty JSON resource";
    auto bundled=resource && resourceSize>0
        ? TrackHeaderLayout::parse(juce::String::fromUTF8(resource,resourceSize),error)
        : std::optional<TrackHeaderLayout>{};
    if(bundled){
        trackHeaderLayout=std::move(*bundled);
    }else{
        trackHeaderLayout.reset(); // Legacy layout is always the final fallback.
        juce::Logger::writeToLog("Bundled Track Header JSON unavailable; legacy geometry active: "+error);
    }
    if(arrangement){
        for(auto& row:arrangement->rows)row->sync();
        arrangement->rebuildFolderLayout();
        arrangement->resized();
    }
}

void Desktop::clearTrackHeaderLayout(){
    restoreBundledTrackHeaderLayout();
    message=trackHeaderLayout?"Bundled Track Header restored":"Legacy Track Header restored";
    repaint();
}

void Desktop::pollTrackHeaderLayout(){
    // Development-only opt-in behavior; never active at default Release startup.
    // Do not apply new bounds while recording, editing names or dragging controls.
    if(!trackHeaderHotReload || !trackHeaderLayout || trackHeaderLayoutSource==juce::File()
       || app.recording() || busyGesture() || !arrangement) return;
    for(const auto& strip:arrangement->rows)
        if(strip && (strip->active() || strip->isEditingTrackName()))return;
    const auto file=trackHeaderLayoutSource;
    if(!file.existsAsFile())return; // Deleted/temporarily renamed by atomic save: retain last good.
    const auto stamp=file.getLastModificationTime();
    const auto size=file.getSize();
    if(stamp==trackHeaderObservedStamp && size==trackHeaderObservedBytes){
        trackHeaderPendingBytes=-1;
        return;
    }
    // Observe the same metadata twice before parsing, to avoid partially written
    // exports during file replacement. Failed JSON never touches the active layout.
    if(stamp!=trackHeaderPendingStamp || size!=trackHeaderPendingBytes){
        trackHeaderPendingStamp=stamp;
        trackHeaderPendingBytes=size;
        return;
    }
    trackHeaderObservedStamp=stamp;
    trackHeaderObservedBytes=size;
    trackHeaderPendingBytes=-1;
    juce::String error;
    if(!enableTrackHeaderLayout(file,error)){
        message="Hot Reload rejected JSON; previous Track Header retained: "+error;
        juce::Logger::writeToLog(message);
    }else message="Track Header layout reloaded";
    repaint();
}

static void addTrackAutomationItems(juce::PopupMenu& menu,const mrs::Track& track,const std::vector<LaneChoice>& choices){
    for(std::size_t i=0;i<choices.size();){
        const auto group=choices[i].group;juce::PopupMenu sub;
        do{
            const auto& item=choices[i];const auto lane=std::ranges::find(track.automation,item.key,&mrs::TrackAutomationLane::target);
            const bool shown=lane==track.automation.end()?item.key.instance.value.empty():lane->visible;
            (group.isEmpty()?menu:sub).addItem(int(i)+1,item.name,true,shown);++i;
        }while(i<choices.size()&&choices[i].group==group);
        if(group.isNotEmpty())menu.addSubMenu(group,sub);
    }
}

void trackAutomationMenuSmoke(Desktop& desktop,const mrs::Track& track,bool abj){
    juce::PopupMenu menu;
    addTrackAutomationItems(menu,track,automationChoices(desktop,track,true));
    juce::PopupMenu::MenuItemIterator groups(menu);
    while(groups.next()){
        const auto& group=groups.getItem();
        if(!group.subMenu||group.text!="1. "+insertName(track.inserts.front()))continue;
        juce::PopupMenu::MenuItemIterator items(*group.subMenu);
        std::set<juce::String> numbered;
        while(items.next())if(items.getItem().text.startsWith("CC"))numbered.insert(items.getItem().text);
        const auto dash=juce::String::fromUTF8(" \xe2\x80\x94 ");
        if(abj){
            if(numbered!=std::set<juce::String>{"CC1"+dash+"M-Vibrato","CC2"+dash+"M-FA Gain",
                "CC7"+dash+"M-Master Vol","CC10"+dash+"M-Pan","CC64"+dash+"Hold Pedal Tog"})
                throw std::runtime_error("Unexpected Ample Bass J Track Header CC assignments");
        }else if(numbered!=std::set<juce::String>{"CC64"+dash+"Sustain"})
            throw std::runtime_error("Unexpected fixture Track Header CC assignments");
        return;
    }
    throw std::runtime_error("Missing Track Header instrument submenu");
}

Strip::ColorField::ColorField(){onClick=[this]{stopTimer();if(chooseColor)chooseColor();};}
void Strip::ColorField::mouseDown(const juce::MouseEvent& e){
    if(rename){if(!e.mods.isLeftButtonDown()||e.mods.isPopupMenu())return;if(e.getNumberOfClicks()>1)stopTimer();}
    juce::TextButton::mouseDown(e);
}
void Strip::ColorField::mouseUp(const juce::MouseEvent& e){
    if(!rename){juce::TextButton::mouseUp(e);return;}
    if(!e.mods.isLeftButtonDown()||e.mods.isPopupMenu())return;
    const bool inside=getLocalBounds().contains(e.getPosition());
    setState(inside?buttonOver:buttonNormal);
    // Pointer releases are handled here rather than by Button's immediate click.
    if(isEnabled()&&e.getNumberOfClicks()==1&&inside&&!e.mouseWasDraggedSinceMouseDown())
        startTimer(juce::MouseEvent::getDoubleClickTimeout());
}
void Strip::ColorField::mouseDoubleClick(const juce::MouseEvent& e){
    if(!rename||!isEnabled()||!e.mods.isLeftButtonDown()||e.mods.isPopupMenu()||!getLocalBounds().contains(e.getPosition())||e.mouseWasDraggedSinceMouseDown())return;
    stopTimer();rename();
}
void Strip::ColorField::timerCallback(){stopTimer();if(isShowing()&&isEnabled()&&onClick)onClick();}
void Strip::ColorField::paintButton(juce::Graphics& g,bool hover,bool down){
    const auto fill=juce::Colour(0xff000000|rgb).withMultipliedBrightness(down?.8f:hover?1.12f:1.f);
    const auto bounds=getLocalBounds();g.setColour(fill.withAlpha(isEnabled()?1.f:.55f));g.fillRoundedRectangle(bounds.toFloat().reduced(1),2);
    const auto ink=fill.getPerceivedBrightness()>.58f?juce::Colours::black:juce::Colours::white;
    if(channelName.isNotEmpty()){g.setColour(ink);g.setFont(ui::Theme::stripFont());g.drawText(channelName,bounds.reduced(5,0),juce::Justification::centred,true);}
    if(hasKeyboardFocus(true)){g.setColour(ink);g.drawRoundedRectangle(bounds.toFloat().reduced(1.5f),2,1);}
}

FreezeButton::FreezeButton():juce::Button("Freeze instrument"){
    int size{};
    if(const auto* data=MRConceptAssets::getNamedResource("northstar16_svg",size))
        icon=juce::Drawable::createFromImageData(data,static_cast<size_t>(size));
    setComponentID("track-freeze");setTitle("Instrument Freeze");
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
}
void FreezeButton::paintButton(juce::Graphics& g,bool hover,bool down){
    auto area=getLocalBounds().toFloat().reduced(2.f);
    const auto side=juce::jmin(area.getWidth(),area.getHeight());
    area=juce::Rectangle<float>(side,side).withCentre(getLocalBounds().toFloat().getCentre());
    if(down)area=area.reduced(.5f);
    const auto tint=!isEnabled()?juce::Colour(0xff66707c):frozen?juce::Colours::white:available?juce::Colour(0xff8fd8ff):juce::Colour(0xff66707c);
    if(hover&&isEnabled()){g.setColour(tint.withAlpha(.16f));g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1.f),3.f);}
    if(!icon)return;
    if(auto drawable=icon->createCopy()){
        drawable->replaceColour(juce::Colours::black,tint);
        drawable->drawWithin(g,area,juce::RectanglePlacement::centred,isEnabled()?1.f:.55f);
    }
}
Strip::Strip(Desktop& d,std::optional<mrs::Id> id,bool small,std::optional<mrs::Id> folderId):gain(!small),target(id),folder(std::move(folderId)),owner(d),mini(small){
    for(auto* button:{&folderToggle,&folderMenuButton}){button->getProperties().set("stripFont",true);button->getProperties().set("flatMixerButton",!mini);addChildComponent(*button);}
    folderToggle.setComponentID("mixer-folder-toggle");folderMenuButton.setComponentID("mixer-folder-menu");
    folderToggle.onClick=[this]{if(!folder)return;const auto p=owner.project();const auto f=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& item){return item.id==*folder;});if(f==p->folders.end())return;const auto value=*f;owner.run([&]{owner.app.update_track_folder(value.id,value.name,!value.collapsed);});};
    folderMenuButton.onClick=[this]{if(folder)owner.showFolderMenu(*folder,folderMenuButton.getScreenBounds().getBottomLeft());};
    addChildComponent(nameEditor);nameEditor.setComponentID("track-name-editor");nameEditor.setTitle("Track name");
    nameEditor.setMultiLine(false);nameEditor.setFont(ui::Theme::stripFont());nameEditor.setIndents(0,0);
    nameEditor.setColour(juce::TextEditor::backgroundColourId,juce::Colour(panel));
    nameEditor.setColour(juce::TextEditor::focusedOutlineColourId,juce::Colour(accent));
    nameEditor.onReturnKey=[this]{finishNameEdit(true);};nameEditor.onEscapeKey=[this]{finishNameEdit(false);};
    nameEditor.onFocusLost=[this]{finishNameEdit(true);};
    pan.rotary=true;gain.setTitle("Channel gain");pan.setTitle("Channel pan");
    gain.setDescription("Arrow keys adjust gain; Ctrl for fine adjustment");pan.setDescription("Arrow keys adjust pan; Ctrl for fine adjustment");
    mute.setTitle("Mute");solo.setTitle("Solo");arm.setTitle("Arm recording");monitor.setTitle("Input monitoring");
    for(auto* c:{static_cast<juce::Component*>(&gain),static_cast<juce::Component*>(&pan)})addAndMakeVisible(c);
    for(auto* b:{&mute,&solo,&arm,&monitor,&input,&output,&add}){b->getProperties().set("stripFont",true);b->getProperties().set("flatMixerButton",!mini);addAndMakeVisible(b);}
    mute.onClick=[this]{owner.run([&]{auto m=track().mix;m.mute=!m.mute;owner.app.set_track_mix(*target,m);});};
    solo.onClick=[this]{owner.run([&]{auto m=track().mix;m.solo=!m.solo;owner.app.set_track_mix(*target,m);});};
    arm.onClick=[this]{owner.run([&]{owner.app.set_track_armed(*target,!owner.app.track_armed(*target));sync();});};
    monitor.onClick=[this]{owner.run([&]{const auto& t=track();if(t.kind==mrs::TrackKind::instrument)owner.app.set_midi_input(*target,t.midi_input,t.midi_channel,!t.midi_monitor);else owner.app.set_track_monitoring(*target,!t.input_monitor);});};
    arm.setComponentID("track-arm");monitor.setComponentID("track-monitor");add.setComponentID("mixer-add-insert");
    addAndMakeVisible(freeze);
    addChildComponent(automationToggle);automationToggle.setComponentID("track-automation-toggle");automationToggle.setTitle("Track automation");automationToggle.setTooltip("Show automation; right-click for Sends, plugins and Last Touched");
    automationToggle.getProperties().set("mrHostIcon","automation");automationToggle.getProperties().set("mrSmallToolbarIcon",true);
    automationToggle.onClick=[this]{if(!target)return;const auto id=*target;const bool expanded=!track().automation_expanded;owner.run([&]{owner.app.set_track_automation_expanded(id,expanded);});};
    automationToggle.popup=[this](juce::Point<int> position){
        if(!target)return;const auto id=*target;const auto snapshot=owner.project();const auto t=std::ranges::find(snapshot->tracks,id,&mrs::Track::id);if(t==snapshot->tracks.end())return;
        juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
        auto choices=automationChoices(owner,*t,true);
        const auto touched=owner.app.last_touched(id);
        const auto recent=touched?std::ranges::find(choices,*touched,&LaneChoice::key):choices.end();
        const int recentId=recent==choices.end()?0:int(recent-choices.begin())+1;
        if(recentId)menu.addItem(100001,"Last Touched: "+recent->title());
        else menu.addItem(100000,"Last Touched",false,false);
        menu.addSeparator();
        for(const auto& lane:t->automation)if(std::ranges::find(choices,lane.target,&LaneChoice::key)==choices.end())
            choices.push_back({lane.target,"Unavailable",label(lane.target.instance.value)+" #"+juce::String(juce::int64(lane.target.parameter))});
        std::vector<mrs::AutomationKey> learnTargets;
        if(t->kind==mrs::TrackKind::audio&&!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live){
            juce::PopupMenu control;
            const auto add=[&](const mrs::AutomationKey& key,juce::String title,bool available){
                const auto binding=std::ranges::find(t->control.bindings,key,&mrs::MidiBinding::target);
                const bool assigned=binding!=t->control.bindings.end();
                const bool waiting=owner.app.learning_control(id,key);
                const int item=200000+2*static_cast<int>(learnTargets.size());
                learnTargets.push_back(key);
                juce::PopupMenu actions;
                if(assigned){
                    title+="  [Ch "+juce::String(binding->channel+1)+" CC "+juce::String(binding->cc)+"]";
                    actions.addItem(item+1,"Remove assignment");
                }
                actions.addItem(item,waiting?"Cancel Learn":assigned?"Reassign MIDI CC":"Learn MIDI CC",
                                available&&!t->control.port.empty());
                control.addSubMenu(title,actions);
            };
            if(t->control.port.empty())control.addItem(199999,"Select MIDI Control in Input",false);
            for(const auto& choice:choices){
                const auto& key=choice.key;
                if(key.kind==mrs::TrackAutomationTarget::plugin){
                    const auto fx=std::ranges::find(t->inserts,key.instance,&mrs::NativeInsert::id);
                    if(fx==t->inserts.end()||fx->kind!=mrs::InsertKind::vst3)continue;
                    if(touched!=key&&std::ranges::find(t->control.bindings,key,&mrs::MidiBinding::target)==t->control.bindings.end())continue;
                }
                add(key,(touched==key?"Last Touched: ":"")+choice.title(),choice.group!="Unavailable");
            }
            for(const auto& b:t->control.bindings)if(std::ranges::find(learnTargets,b.target)==learnTargets.end())
                add(b.target,"Unavailable #"+juce::String(juce::int64(b.target.parameter)),false);
            menu.addSubMenu("MIDI Control",control);
            menu.addSeparator();
        }
        addTrackAutomationItems(menu,*t,choices);
        const auto store=owner.app.services().projects;juce::Component::SafePointer<Strip> safe(this);
        menu.showMenuAsync(studioPopupOptions(nullptr,position),[safe,store,id,recentId,choices=std::move(choices),learnTargets=std::move(learnTargets)](int result){
            if(result>=200000){
                const auto i=static_cast<std::size_t>((result-200000)/2);
                if(!safe||i>=learnTargets.size()||store!=safe->owner.app.services().projects)return;
                safe->owner.run([&]{
                    const auto project=safe->owner.project();
                    const auto tr=std::ranges::find(project->tracks,id,&mrs::Track::id);
                    if(tr==project->tracks.end())return;
                    if(result%2){
                        auto next=tr->control;
                        std::erase_if(next.bindings,[&](const auto& b){return b.target==learnTargets[i];});
                        safe->owner.app.set_midi_control(id,std::move(next));
                    }else safe->owner.app.learn_control(id,learnTargets[i]);
                });
                return;
            }
            const bool last=result==100001;if(last)result=recentId;
            if(!safe||result<1||result>int(choices.size()))return;
            safe->owner.run([&]{
                if(store!=safe->owner.app.services().projects)return;
                const auto project=safe->owner.project();const auto tr=std::ranges::find(project->tracks,id,&mrs::Track::id);
                if(tr==project->tracks.end())return;
                const auto& item=choices[std::size_t(result-1)];
                const auto lane=std::ranges::find(tr->automation,item.key,&mrs::TrackAutomationLane::target);
                const bool visible=last||(lane==tr->automation.end()?!item.key.instance.value.empty():!lane->visible);
                safe->owner.app.set_track_automation_view(id,item.key,visible,lane==tr->automation.end()?mrs::TrackAutomationLane::default_height:lane->height,item.steps);
                if(visible&&!tr->automation_expanded)safe->owner.app.set_track_automation_expanded(id,true);
            });
        });
    };
    freeze.onClick=[this]{
        if(!target||owner.app.export_active())return;
        const auto id=*target;
        // Frozen channels offer the same affordance as Unfreeze in the menu.
        if(owner.project()->freeze_for(id))owner.freezeTrack(id,true);else owner.freezeTrack(id,false,&freeze);
    };
    mute.setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd94747));solo.setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd5b63e));solo.setColour(juce::TextButton::textColourOnId,juce::Colour(0xff212830));
    arm.setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xffd94747));
    arm.setTooltip("Arm recording (enables input monitoring)");monitor.setTooltip("Input monitoring");add.setTooltip("Add insert");
    input.onClick=[this]{inputMenu();};add.onClick=[this]{owner.insertMenu(target,&add);};
    for(auto* b:{&instrument,&piano}){addAndMakeVisible(b);b->onClick=[this,b]{openInstrument(b);};}
    instrument.setComponentID("channel-instrument");piano.setComponentID("channel-piano");piano.setTitle("Open instrument");piano.setTooltip("Open or raise this channel's instrument");
    instrument.getProperties().set("stripFont",true);instrument.getProperties().set("flatMixerButton",true);
    // The instrument shortcut uses the same flat mixer chrome in normal mode.
    piano.getProperties().set("stripFont",true);piano.getProperties().set("flatMixerButton",true);
    colorField.setComponentID("channel-color");colorField.setTitle("Channel color");colorField.setTooltip(mini?"Choose channel color (32 colors)":"Click to choose channel color; double-click to rename");addAndMakeVisible(colorField);colorField.chooseColor=[this]{colorMenu();};
    colorField.getProperties().set("stripFont",true);
    if(!mini)colorField.rename=[this]{beginNameEdit();};
    output.onClick=[this]{if(target)owner.routeMenu(*target,&output);else owner.textDialog("Master hardware outputs (1,2...)","1,2",[this](auto s){owner.app.set_hardware_output({},mrs::desktop::parse_outputs(s.toStdString()));});};
    sends.getProperties().set("stripFont",true);sends.getProperties().set("flatMixerButton",true);
    sends.setComponentID("mixer-add-send");sends.setTooltip("Add send; choose destination");sendBody.addAndMakeVisible(sends);
    sends.onClick=[this]{owner.run([&]{if(target)owner.sendsMenu(*target,{},&sends);});};
    addAndMakeVisible(sendViewport);sendViewport.setComponentID("mixer-sends");sendViewport.setViewedComponent(&sendBody,false);sendViewport.setScrollBarsShown(true,false);
    insertViewport.setComponentID("mixer-inserts");
    allPower.getProperties().set("flatMixerButton",true);allPower.getProperties().set("stripFont",true);allPower.setComponentID("mixer-inserts-power");allPower.setTitle("Insert FX power");addAndMakeVisible(allPower);
    juce::Component::SafePointer<Strip> powerSafe(this);allPower.onClick=[powerSafe]{if(!powerSafe)return;const auto store=powerSafe->owner.app.services().projects;const auto revision=store->state().revision;const auto destination=powerSafe->target;juce::MessageManager::callAsync([powerSafe,store,revision,destination]{if(powerSafe&&powerSafe->owner.app.services().projects==store&&store->state().revision==revision)powerSafe->owner.run([&]{powerSafe->owner.toggleInsertPower(destination);});});};
    addChildComponent(sendDivider);sendDivider.setComponentID("mixer-send-divider");sendDivider.setTitle("Resize inserts and sends");
    sendDivider.setMouseCursor(juce::MouseCursor::UpDownResizeCursor);sendDivider.addMouseListener(this,false);sendDivider.setVisible(!mini);
    gain.preview=[this](double v){preview(true,v);};pan.preview=[this](double v){preview(false,v);};
    gain.commit=[this](double v){commit(true,v);};pan.commit=[this](double v){commit(false,v);};
    addAndMakeVisible(insertViewport);insertViewport.setViewedComponent(&insertBody,false);insertViewport.addMouseListener(this,true);insertViewport.setScrollBarsShown(true,false);insertViewport.setVisible(!mini);
    gain.cancel=[this]{if(target)owner.app.release_automation_touch(*target,mrs::TrackAutomationTarget::volume);owner.cancelPreview();sync();};
    pan.cancel=[this]{if(target)owner.app.release_automation_touch(*target,mrs::TrackAutomationTarget::pan);owner.cancelPreview();sync();};sync();
}
const mrs::Track& Strip::track() const{trackSnapshot=owner.project();if(target)for(const auto& t:trackSnapshot->tracks)if(t.id==target)return t;static const mrs::Track master;return master;}
TrackHeaderLayout::Type Strip::headerType() const {
    using Type = TrackHeaderLayout::Type;
    if(folder) return target ? Type::folderBus : Type::folder;
    const auto& t=track();
    if(t.fx_channel)return Type::fx;
    if(t.kind==mrs::TrackKind::bus)return Type::bus;
    if(t.kind==mrs::TrackKind::instrument)return Type::instrument;
    return Type::audio;
}
juce::Rectangle<int> Strip::nameBounds() const{
    if(!mini)return {6,getHeight()-mixerNameExtra-5,juce::jmax(0,getWidth()-12),mixerNameExtra+3};
    if (target) if (const auto* layout = owner.trackLayout())
        if (const auto* item = layout->find(getHeight(), "name", headerType()))
            return layout->rectangle(getHeight(), getWidth(), *item, "name", headerType());
    if(owner.assetSkin()&&mini)return {32,3,juce::jmax(0,getWidth()-144),21};
    return {mini?8:25,3,juce::jmax(0,mini?getWidth()-145:getWidth()-53),21};
}
void Strip::mouseDown(const juce::MouseEvent& e){
    if(e.mods.isPopupMenu()){if(dynamic_cast<juce::Button*>(e.eventComponent)||e.eventComponent->findParentComponentOfClass<juce::Button>())return;if(folder)owner.showFolderMenu(*folder,e.getScreenPosition());else owner.showChannelMenu(target,e.getScreenPosition());return;}
    if(e.eventComponent==&sendDivider&&e.mods.isLeftButtonDown()){resizingSends=true;sendDragY=e.getScreenY();sendDragHeight=sendViewport.getHeight();return;}
    if(target)owner.selectTrack(*target,e.mods);else owner.selectedTrack.reset();dragTitle=target&&!folder&&!owner.app.recording()&&e.mods.isLeftButtonDown()&&e.getNumberOfClicks()==1&&(e.eventComponent==this||e.eventComponent==&insertBody||e.eventComponent==&sendBody||e.eventComponent==&insertViewport);owner.refresh();
}
void Strip::mouseDoubleClick(const juce::MouseEvent& e){dragTitle=false;if(target&&e.mods.isLeftButtonDown()&&nameBounds().contains(e.getPosition()))beginNameEdit();else if(folder)owner.showFolderMenu(*folder,e.getScreenPosition());}
void Strip::beginNameEdit(){
    if(!target||owner.app.recording()||editingName)return;
    owner.selectedTrack=target;dragTitle=false;editingName=true;
    nameEditor.setText(mini?label(track().name):colorField.channelName,false);nameEditor.setBounds(nameBounds());nameEditor.setVisible(true);nameEditor.toFront(false);
    nameEditor.grabKeyboardFocus();nameEditor.selectAll();repaint();
}
void Strip::finishNameEdit(bool accept){
    if(!editingName)return;editingName=false;
    const auto text=nameEditor.getText();const auto id=target;const auto folderId=folder;const auto store=owner.app.services().projects;
    nameEditor.setVisible(false);repaint();
    if(!accept||!id||text.trim().isEmpty())return;
    juce::Component::SafePointer<Strip> safe(this);
    // Refresh may replace strips: leave the TextEditor callback before committing.
    juce::MessageManager::callAsync([safe,store,id,folderId,text]{
        if(!safe||safe->owner.app.services().projects!=store||safe->owner.app.recording()||safe->folder!=folderId)return;
        const auto p=safe->owner.project();
        if(folderId){
            const auto at=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& f){return f.id==folderId&&f.bus==id;});
            if(at!=p->folders.end()&&text!=label(at->name))safe->owner.run([&]{safe->owner.app.update_track_folder(*folderId,text.toStdString(),at->collapsed);});
            return;
        }
        const auto at=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});
        if(at==p->tracks.end()||text==label(at->name))return;
        safe->owner.run([&]{safe->owner.app.rename_track(*id,text.toStdString());});
    });
}
void Strip::mouseDrag(const juce::MouseEvent& e){if(resizingSends){owner.resizeSendArea(sendDragHeight+sendDragY-e.getScreenY());return;}if(dragTitle&&target&&e.getDistanceFromDragStart()>5&&!owner.isDragAndDropActive())owner.startDragging("mrs-track:"+label(target->value),this);}
void Strip::mouseUp(const juce::MouseEvent&){resizingSends=false;dragTitle=false;}
mrs::Track::Mix Strip::adjusted(bool volume,double v) const{auto m=track().mix;if(volume)m.gain=static_cast<float>(std::pow(10.,(-60+72*v)/20));else m.pan=static_cast<float>(2*v-1);return m;}
void Strip::preview(bool volume,double v){if(folder&&!target)return;const auto mix=adjusted(volume,v);
    if(!(target&&owner.app.write_automation_value(*target,volume?mrs::TrackAutomationTarget::volume:mrs::TrackAutomationTarget::pan,volume?mix.gain:mix.pan,false)))
        owner.setPreview(target,mix,target?owner.project()->master_gain:mix.gain,[this]{return active();});if(mini&&volume)repaint();}
void Strip::commit(bool volume,double v){if(folder&&!target)return;owner.run([&]{owner.finishPreview();const auto mix=adjusted(volume,v);
    if(target){if(!owner.app.write_automation_value(*target,volume?mrs::TrackAutomationTarget::volume:mrs::TrackAutomationTarget::pan,volume?mix.gain:mix.pan,true))owner.app.set_track_mix(*target,mix);}
    else owner.app.set_master_gain(mix.gain);owner.app.poll();owner.refresh(true);});}
void Strip::refreshMixAutomation(const mrs::Project& p,const mrs::Timeline* time,mrs::Sample sample){
    if(!target)return;
    const auto t=std::ranges::find(p.tracks,*target,&mrs::Track::id);
    if(t==p.tracks.end())return;
    MixAutomationDisplay readout{volumeAutomationRead,panAutomationRead};
    readout.update(*t,time,sample,gain,pan,*this,owner.app);
    volumeAutomationRead=readout.volume;panAutomationRead=readout.pan;
    for(std::size_t i=0;i<sendButtons.size()&&i<t->sends.size();++i){auto& control=*sendButtons[i];const auto& send=t->sends[i];if(control.dragging())continue;
        const mrs::AutomationKey key{mrs::TrackAutomationTarget::send,send.bus};const auto live=owner.app.automation_write_value(t->id,key);
        const auto value=live.value_or(mixAutomationValue(*t,key,time,sample).value_or(send.gain));
        if(value!=control.gain)control.sync(control.destination,value,send.bypass);
    }
}
void Strip::refreshMidiStatus(){const auto& t=track();if(t.kind==mrs::TrackKind::instrument){const auto status=label(owner.app.midi_status(t.id));input.setButtonText(status);input.setTooltip(status+" — click to select MIDI port / channel");}}
void Strip::syncFolderPresentation(){
    const bool isFolder=folder.has_value();folderToggle.setVisible(isFolder);folderMenuButton.setVisible(isFolder);
    if(!isFolder)return;
    if(!folderIcon)folderIcon=juce::Drawable::createFromImageData(MRConceptAssets::folder_svg,MRConceptAssets::folder_svgSize);
    setComponentID((mini?"arrange-folder-":"mixer-folder-")+label(folder->value));
    // A linked folder is the Bus strip; only a folder without a Bus hides channel controls.
    if(!target){
        for(auto* component:{static_cast<juce::Component*>(&insertViewport),static_cast<juce::Component*>(&sendViewport),static_cast<juce::Component*>(&sendDivider),static_cast<juce::Component*>(&allPower),static_cast<juce::Component*>(&add),static_cast<juce::Component*>(&sends),static_cast<juce::Component*>(&input),static_cast<juce::Component*>(&output),static_cast<juce::Component*>(&arm),static_cast<juce::Component*>(&monitor),static_cast<juce::Component*>(&instrument),static_cast<juce::Component*>(&piano),static_cast<juce::Component*>(&colorField)})component->setVisible(false);
        for(auto* component:{static_cast<juce::Component*>(&gain),static_cast<juce::Component*>(&pan),static_cast<juce::Component*>(&mute),static_cast<juce::Component*>(&solo)}){component->setVisible(true);component->setEnabled(false);}
    }
    const auto p=owner.project();for(const auto& f:p->folders)if(f.id==*folder){if(target)colorField.channelName=label(f.name);folderToggle.setButtonText(f.collapsed?">":"v");folderToggle.setTitle(f.collapsed?"Expand folder":"Collapse folder");folderToggle.setTooltip(folderToggle.getTitle());setTooltip(label(f.name)+(target?" — Bus: "+label(track().name):" — link a Bus to enable channel controls"));break;}
    folderMenuButton.setTitle("Track folder menu");folderToggle.setEnabled(!owner.app.recording());folderMenuButton.setEnabled(!owner.app.recording());
}
void Strip::sync(){
    if(folder&&!target){applyAssetDesign();gain.value=60./72.;pan.value=.5;mute.setToggleState(false,juce::dontSendNotification);solo.setToggleState(false,juce::dontSendNotification);syncFolderPresentation();resized();repaint();return;}
    folderToggle.setVisible(false);folderMenuButton.setVisible(false);if(!folder)setComponentID("");
    gain.setEnabled(true);pan.setEnabled(true);mute.setEnabled(target.has_value());solo.setEnabled(target.has_value());insertViewport.setVisible(!mini);sendDivider.setVisible(!mini);
    const auto& t=track();gain.setTitle(label(t.name)+" gain");pan.setTitle(label(t.name)+" pan");const auto mix=t.mix;float v=target?mix.gain:owner.project()->master_gain;
    applyAssetDesign();
    if(editingName&&owner.app.recording())finishNameEdit(false);
    if(!gain.dragging())gain.value=juce::jlimit(0.,1.,(20*std::log10(juce::jmax(.001f,v))+60)/72.);if(!pan.dragging())pan.value=(mix.pan+1)/2.;
    gain.setTooltip(juce::String(-60+gain.value*72,1)+" dB — drag the fill endpoint; Ctrl fine; arrows; compact double-click resets 0 dB");
    {const int percent=juce::roundToInt(pan.value*200-100);pan.setTooltip((percent==0?"Pan centre":percent<0?"Pan L "+juce::String(-percent)+"%":"Pan R "+juce::String(percent)+"%")+" — drag up/down or sideways; Ctrl fine; arrows");}
    mute.setVisible(target.has_value());solo.setVisible(target.has_value());pan.setVisible(target.has_value());
    arm.setVisible(target&&(t.kind==mrs::TrackKind::audio||t.kind==mrs::TrackKind::instrument));monitor.setVisible(arm.isVisible());input.setVisible(monitor.isVisible()&&(mini||t.kind==mrs::TrackKind::instrument));instrument.setVisible(!mini&&target&&t.kind==mrs::TrackKind::instrument);piano.setVisible(target&&t.kind==mrs::TrackKind::instrument);colorField.setVisible(target.has_value());colorField.setEnabled(!owner.app.recording());colorField.rgb=t.color.value_or(ObjectPalette::defaultClip);colorField.repaint();const auto insertSnapshot=owner.project();const auto& instrumentChain=target?t.inserts:insertSnapshot->master_inserts;const auto* frozen=target?owner.project()->freeze_for(t.id):nullptr;
    instrument.setButtonText(frozen?"Frozen — Unfreeze to edit":instrumentChain.empty()?"Choose instrument":insertName(instrumentChain.front()));
    instrument.setTooltip(frozen?"Instrument and MIDI are frozen; Unfreeze restores them":instrumentChain.empty()?"No instrument — choose from instrument browser":label(owner.app.midi_status(t.id))+" — "+instrument.getButtonText());
    instrument.setEnabled(true);arm.setEnabled(!frozen);monitor.setEnabled(!frozen);piano.setEnabled(!frozen);add.setEnabled(!frozen);
    freeze.setVisible(target&&(t.kind==mrs::TrackKind::instrument||t.kind==mrs::TrackKind::audio));freeze.setFrozen(frozen!=nullptr);freeze.setAvailable(owner.freezeAvailable(t));freeze.setEnabled(!owner.app.recording()&&!owner.app.export_active());freeze.setTooltip(frozen?"Frozen render active - click to Unfreeze":"Freeze track (cancellable render)");
    add.setVisible(!mini);output.setVisible(!mini);sends.setVisible(!mini&&target.has_value());
    mute.setToggleState(mix.mute,juce::dontSendNotification);solo.setToggleState(mix.solo,juce::dontSendNotification);
    arm.setToggleState(target&&owner.app.track_armed(*target),juce::dontSendNotification);monitor.setToggleState(t.kind==mrs::TrackKind::instrument?t.midi_monitor:t.input_monitor,juce::dontSendNotification);
    setTooltip(label(t.name)+" — "+(t.fx_channel?"FX return":t.kind==mrs::TrackKind::bus?"Bus":t.kind==mrs::TrackKind::audio?"Audio":t.kind==mrs::TrackKind::instrument?"Instrument":"MIDI"));
    input.setButtonText(t.input==-2?"Input: default":t.input==-1?"Input: off":juce::String(t.input_stereo?"Stereo ":"Mono ")+juce::String(t.input+1));
    if(t.kind!=mrs::TrackKind::instrument)input.setTooltip(input.getButtonText()+" — select audio input");
    const bool audioControl=t.kind==mrs::TrackKind::audio&&!t.control.port.empty()&&!owner.standaloneLive&&
        owner.app.workspace()!=mrs::desktop::Workspace::live;
    input.setComponentID(t.kind==mrs::TrackKind::instrument?"midi-input-status":audioControl?"audio-midi-input":"");
    if(audioControl){
        auto name=label(t.control.port);
        if(name.startsWith("winmm:")){
            for(int i=0;i<3;++i)name=name.fromFirstOccurrenceOf(":",false,false);
            name=name.upToLastOccurrenceOf(":",false,false);
        }
        const auto channel=t.control.channel<0?juce::String("All"):"Ch "+juce::String(t.control.channel+1);
        const auto physical=input.getButtonText();
        const auto audioName=t.input==-2?juce::String("Default"):t.input==-1?juce::String("Off"):physical;
        input.setButtonText(name+" / "+audioName);
        input.setTooltip(physical+"\nMIDI Control: "+name+" / "+channel+" - "+label(owner.app.midi_status(t.id)));
    }
    if(t.kind==mrs::TrackKind::instrument){input.setButtonText(label(owner.app.midi_status(t.id)));input.setTooltip("MIDI input / channel; instrument button below Sends in Mix");}
    juce::String out=t.output?"Out: Missing":"Out: Master";if(t.output)for(const auto& x:owner.project()->tracks)if(x.id==t.output)out="Out: "+label(x.name);
    const auto& physical=target?t.hardware_outputs:owner.project()->master_outputs;
    juce::String channels;for(const auto channel:physical){if(channels.isNotEmpty())channels+=",";channels+=juce::String(channel+1);}
    if(channels.isNotEmpty())out="Out: HW "+channels;
    output.setButtonText(target?out:channels.isEmpty()?"Out: Default":out);
    output.setTooltip((target?label(t.name):juce::String("Master"))+" → "+(target?out:channels.isEmpty()?juce::String("first selected hardware outputs"):out)+"; click to choose output");
    output.setTitle(output.getTooltip());
    colorField.channelName=mini?juce::String{}:label(t.name);
    sendViewport.setVisible(!mini&&target.has_value());insertList();sendList();syncFolderPresentation();colorField.repaint();resized();repaint();gain.repaint();pan.repaint();
}
void Strip::insertList(){const auto insertSnapshot=owner.project();const auto& chain=target?track().inserts:insertSnapshot->master_inserts;
    // A baked chain lives in the freeze record: show it, but keep it read-only until Unfreeze.
    const auto* baked=target?insertSnapshot->freeze_for(track().id):nullptr;
    const bool locked=baked&&baked->mode==mrs::FreezeMode::with_inserts;
    const auto& shown=locked?baked->inserts:chain;
    const auto start=target&&track().kind==mrs::TrackKind::instrument&&(!baked||locked)?std::min(std::size_t{1},shown.size()):0;
    const bool allOff=shown.size()>start&&std::all_of(shown.begin()+static_cast<std::ptrdiff_t>(start),shown.end(),[](const auto& fx){return fx.bypass;});
    allPower.setVisible(!mini);allPower.setEnabled(!locked&&shown.size()>start&&!owner.app.recording());allPower.setToggleState(allOff,juce::dontSendNotification);
    const bool mixed=!allOff&&shown.size()>start&&std::any_of(shown.begin()+static_cast<std::ptrdiff_t>(start),shown.end(),[](const auto& fx){return fx.bypass;});
    allPower.getProperties().set("mrMixedPower",mixed);allPower.setTooltip(locked?"Unfreeze to change the baked insert chain":allOff?"Restore insert FX power states":mixed?"Mixed FX power states — bypass all insert FX":"Bypass all insert FX (instrument unchanged)");insertButtons.clear();if(mini)return;
    for(std::size_t slotIndex=start;slotIndex<shown.size();++slotIndex){const auto& n=shown[slotIndex];auto b=std::make_unique<MixerInsert>(insertName(n),n.bypass,n.full_bypass);const auto slot=n.id;
        if(locked){
            b->setEnabled(false);b->editor.setTooltip("Baked into the Freeze render — Unfreeze to edit");b->bypass.setTooltip("Baked into the Freeze render — Unfreeze to edit");
            insertBody.addAndMakeVisible(*b);insertButtons.push_back(std::move(b));continue;
        }
        b->setComponentID("mixer-insert:"+label(slot.value));juce::Component::SafePointer<MixerInsert> control(b.get());b->editor.onClick=[this,slot,control]{if(control&&!control->dragged)owner.openInsert(target,slot);};
        b->beginDrag=[this,slot,control]{if(!control||owner.isDragAndDropActive()||owner.app.recording())return;
            const auto store=owner.app.services().projects;owner.insertDrag=Desktop::InsertDrag{store,store->state().revision,target,slot};owner.startDragging("mrs-insert:"+label(slot.value),control.getComponent());};
        juce::Component::SafePointer<Strip> safe(this);const auto store=owner.app.services().projects;
        b->menu=[safe,store,slot](juce::Point<int> point){if(safe&&safe->owner.app.services().projects==store)safe->owner.insertContextMenu(safe->target,slot,point);};
        b->onPower=[safe,store,slot](bool ctrl){
            // applyChain refreshes and replaces these buttons. Run after the click
            // returns; reject actions queued for a closed strip or different project.
            juce::MessageManager::callAsync([safe,store,slot,ctrl]{if(!safe||safe->owner.app.services().projects!=store)return;
                safe->owner.run([&]{auto effects=safe->owner.chain(safe->target);auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& effect){return effect.id==slot;});
                    if(at==effects.end())return;at->toggle_bypass(ctrl);safe->owner.applyChain(safe->target,std::move(effects));});
            });
        };
        insertBody.addAndMakeVisible(*b);insertButtons.push_back(std::move(b));}
}
void Strip::sendList(){
    if(mini||!target)return;const auto& t=track();std::vector<mrs::Id> destinations;for(const auto& send:t.sends)destinations.push_back(send.bus);
    if(destinations!=sendDestinations){
        for(auto& button:sendButtons)button->abort();sendButtons.clear();sendDestinations=destinations;
        const auto source=*target;const auto store=owner.app.services().projects;juce::Component::SafePointer<Strip> safe(this);
        for(const auto& bus:destinations){auto button=std::make_unique<SendLevel>();juce::Component::SafePointer<SendLevel> control(button.get());
            button->setComponentID("mixer-send:"+label(bus.value));
            button->preview=[safe,control,store,source,bus](float value){if(safe&&safe->owner.app.services().projects==store)
                safe->owner.setSendPreview(source,bus,value,[control]{return control&&control->dragging();});};
            button->cancel=[safe]{if(safe)safe->owner.cancelPreview();};
            button->commit=[safe,store,source,bus](float value){if(!safe||safe->owner.app.services().projects!=store)return;
                safe->owner.run([&]{safe->owner.finishPreview();const auto p=safe->owner.project();
                    for(const auto& track:p->tracks)if(track.id==source)for(std::size_t i=0;i<track.sends.size();++i)if(track.sends[i].bus==bus){safe->owner.app.set_send_gain(source,i,value);return;}
                    safe->owner.cancelPreview();});};
            button->menu=[safe,control,store,source,bus]{if(safe&&safe->owner.app.services().projects==store)safe->owner.run([&]{safe->owner.sendsMenu(source,bus,control.getComponent());});};
            button->toggleBypass=[safe,store,source,bus]{juce::MessageManager::callAsync([safe,store,source,bus]{
                if(!safe||safe->owner.app.services().projects!=store)return;
                safe->owner.run([&]{safe->owner.cancelPreview();const auto p=safe->owner.project();
                    for(const auto& track:p->tracks)if(track.id==source)for(std::size_t i=0;i<track.sends.size();++i)if(track.sends[i].bus==bus){safe->owner.app.set_send_bypassed(source,i,!track.sends[i].bypass);return;}});
            });};
            sendBody.addAndMakeVisible(*button);sendButtons.push_back(std::move(button));
        }
    }
    const auto p=owner.project();for(std::size_t i=0;i<t.sends.size();++i){juce::String name="Missing send";for(const auto& bus:p->tracks)if(bus.id==t.sends[i].bus)name=label(bus.name);sendButtons[i]->sync(name,t.sends[i].gain,t.sends[i].bypass);}
    sends.setEnabled(t.sends.size()<8);
}
void Strip::resized(){const int w=getWidth(),h=getHeight()-(mini?0:mixerNameExtra);if(mini){mute.setBounds(w-132,4,28,24);solo.setBounds(w-102,4,28,24);arm.setBounds(w-72,4,28,24);monitor.setBounds(w-42,4,28,24);
        gain.setBounds(8,32,w-70,36);pan.setBounds(w-64,34,58,32);input.setBounds(8,h-30,w-18,24);}
    else {allPower.setBounds(8,7,13,13);add.setBounds(w-26,4,20,19);
        const int top=h-108-owner.faderHeight;
        // Circular pan knob one third of the channel width; the hit box keeps the
        // same number of pixels free above the fader as the former bar.
        const int panSize=juce::jlimit(18,32,w/3),panBox=panSize+4;
        gain.setBounds(37,top,34,owner.faderHeight);pan.setBounds((w-panBox)/2,top-panBox-1,panBox,panBox);
        const bool hasInstrument=target&&track().kind==mrs::TrackKind::instrument;const int areaHeight=juce::jmax(0,top-28-panBox-(hasInstrument?48:0)),sendContent=static_cast<int>(sendButtons.size())*24+20;
        const int gap=juce::jmin(8,areaHeight);
        const int maximum=juce::jmax(0,areaHeight-gap-24),minimum=juce::jmin(24,maximum);
        const int sendHeight=juce::jlimit(minimum,maximum,owner.sendAreaHeight<0?areaHeight/3:owner.sendAreaHeight);
        insertViewport.setBounds(6,27,w-12,areaHeight-sendHeight-gap);
        sendViewport.setBounds(6,27+areaHeight-sendHeight,w-12,sendHeight);
        sendDivider.setBounds(0,sendViewport.getY()-gap,w,gap);if(hasInstrument){instrument.setBounds(6,sendViewport.getBottom()+4,w-12,20);input.setBounds(6,instrument.getBottom()+2,w-12,20);}
        const int sendWidth=juce::jmax(1,w-12-(sendContent>sendHeight?sendViewport.getScrollBarThickness():0));
        sendBody.setSize(sendWidth,sendContent);
        for(std::size_t i=0;i<sendButtons.size();++i)sendButtons[i]->setBounds(0,static_cast<int>(i)*24,sendWidth,22);
        sends.setBounds(0,static_cast<int>(sendButtons.size())*24,sendWidth,20);
        const int insertWidth=w-12-(static_cast<int>(insertButtons.size())*20>insertViewport.getHeight()?insertViewport.getScrollBarThickness():0);
        insertBody.setSize(insertWidth,static_cast<int>(insertButtons.size())*20);
        for(std::size_t i=0;i<insertButtons.size();++i)insertButtons[i]->setBounds(0,static_cast<int>(i)*20,insertWidth,18);
        mute.setBounds(6,h-82,31,21);solo.setBounds(40,h-82,31,21);arm.setBounds(6,h-56,31,21);monitor.setBounds(40,h-56,31,21);output.setBounds(6,h-30,w-12,21);}
    if(owner.assetSkin()){
        if(mini){if(h<124){gain.setBounds(8,26,juce::jmax(40,w-110),26);pan.setBounds(w-98,27,24,24);input.setBounds(w-70,28,60,22);}else gain.setBounds(8,32,w-76,36);}
        constexpr int side=20,gap=4;
        if(mini){int x=w-12-(4*side+3*gap);for(auto* b:{&mute,&solo,&arm,&monitor}){b->setBounds(x,4,side,side);x+=side+gap;}}
        else{const int x=(w-(2*side+gap))/2;
            mute.setBounds(x,h-82,side,side);solo.setBounds(x+side+gap,h-82,side,side);
            arm.setBounds(x,h-56,side,side);monitor.setBounds(x+side+gap,h-56,side,side);}
    }
    if(mini){gain.compact=h<84;gain.setVisible(true);if(gain.compact)gain.setBounds(8,25,w-20,juce::jmin(16,h-26));pan.setVisible(!gain.compact);input.setVisible(!gain.compact&&monitor.isVisible());}
    gain.trackHeaderVisual.reset();
    if(folder){const int y=target?arm.getY():30;folderToggle.setBounds(6,y,24,24);folderMenuButton.setBounds(w-30,y,24,24);}
    colorField.setBounds(mini?juce::Rectangle<int>(w-6,2,6,h-4):juce::Rectangle<int>(2,h-6,w-4,mixerNameExtra+6));piano.setBounds(mini?juce::Rectangle<int>(6,2,22,22):juce::Rectangle<int>(7,h-107,20,18));
    if(target&&freeze.isVisible()){const auto anchorBounds=mute.getBounds();freeze.setBounds(juce::jmax(2,anchorBounds.getX()-20),anchorBounds.getY()+(anchorBounds.getHeight()-16)/2,16,16);}
    if (mini && target) if (const auto* layout = owner.trackLayout()) {
        // The layout selects visuals only; all channel, MIDI, FX and folder
        // callbacks and enabled states remain bound to the existing model.
        const auto type=headerType();
        const auto& t=track();
        const bool recordable=t.kind==mrs::TrackKind::audio||t.kind==mrs::TrackKind::instrument;
        const bool typed=layout->hasVariant(type);
        const auto apply = [&](const char* role, juce::Component& component, bool available, bool fallback=false) {
            if (const auto* item = layout->find(h, role, type)) {
                component.setBounds(layout->rectangle(h, w, *item, role, type));
                component.setVisible(available && item->visible);
            } else component.setVisible(available && fallback);
        };
        apply("mute",mute,true);apply("solo",solo,true);
        apply("record",arm,recordable);apply("monitor",monitor,recordable);
        apply("gain",gain,true);apply("pan",pan,true);
        apply("input",input,recordable);apply("output",output,true);
        apply("freeze",freeze,recordable,true);apply("color",colorField,true,true);
        if(!layout->find(h,"freeze",type)&&recordable){
            const auto anchorBounds=mute.getBounds();
            freeze.setBounds(juce::jmax(2,anchorBounds.getX()-20),anchorBounds.getY()+(anchorBounds.getHeight()-16)/2,16,16);
        }
        apply("instrument-editor",piano,t.kind==mrs::TrackKind::instrument,!typed);
        if(folder && typed){apply("folder-toggle",folderToggle,true);apply("folder-menu",folderMenuButton,true);}
        else if(folder){folderToggle.setVisible(true);folderMenuButton.setVisible(true);}
        if (const auto* item = layout->find(h, "gain", type)) {
            gain.compact = (item->style == "micro");
            gain.trackHeaderVisual = item->faderVisual;
        }
    }
    automationToggle.setVisible(mini&&target&&!owner.standaloneLive&&track().kind!=mrs::TrackKind::midi);
    if(automationToggle.isVisible()){
        automationToggle.setBounds(12,juce::jmax(0,h-19),18,18);
        if(const auto* layout=owner.trackLayout())if(const auto* item=layout->find(h,"automation",headerType())){automationToggle.setBounds(layout->rectangle(h,w,*item,"automation",headerType()));automationToggle.setVisible(item->visible);}
        automationToggle.setToggleState(track().automation_expanded,juce::dontSendNotification);
        for(auto* c:std::array<juce::Component*,3>{&input,&output,&gain})if(automationToggle.isVisible()&&c->isVisible()&&c->getBounds().intersects(automationToggle.getBounds())){auto r=c->getBounds();const auto end=r.getRight();if(end>automationToggle.getRight()+3)c->setBounds(automationToggle.getRight()+3,r.getY(),end-automationToggle.getRight()-3,r.getHeight());}
    }
    nameEditor.setBounds(nameBounds());
}
void Strip::paint(juce::Graphics& g){const int footerBase=getHeight()-(mini?0:mixerNameExtra);const bool selected=target&&(owner.selectedTrack==target||owner.selectedTracks.contains(target->value));
    const auto* trackDesign = (mini && target) ? owner.trackLayout() : nullptr;
    const auto* skin=owner.assetSkin();
    const bool styledChannel=skin&&!owner.standaloneLive&&(target||folder);
    const auto type=(trackDesign||styledChannel)?headerType():TrackHeaderLayout::Type::audio;
    const auto base=styledChannel?studioBackgrounds().forType(type):juce::Colour(skin?ConceptSkin::channel:panel);
    drawCard(g,getLocalBounds().toFloat(),base);if(selected){g.setColour(owner.selectionColour());g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(.5f),cornerRadius,borderWidth);}
    if(!mini){g.setColour(skin?base.interpolatedWith(owner.selectionColour(),selected?.08f:0.f):juce::Colour(selected?raised:panel));g.fillRoundedRectangle(juce::Rectangle<float>(1,1,static_cast<float>(getWidth()-2),22),cornerRadius);
        g.setColour(juce::Colour(separatorColour));g.fillRect(0,24,getWidth(),1);
        g.fillRect(6,footerBase-88,getWidth()-12,1);
        if(sendDivider.isVisible()){const auto split=sendDivider.getBounds();g.setColour(base);g.fillRect(split);
        g.setColour(juce::Colour(separatorColour));g.fillRect(split.getX(),split.getCentreY(),split.getWidth(),1);}}
    if(trackHover){g.setColour(owner.selectionColour());if(mini)g.fillRect(0,dropBefore?0:getHeight()-3,getWidth(),3);else g.fillRect(dropBefore?0:getWidth()-3,0,3,getHeight());}
    const auto& t=track();g.setFont(ui::Theme::stripFont());g.setColour(target||folder?juce::Colours::whitesmoke:juce::Colours::gold);
    if (skin && trackDesign && t.kind != mrs::TrackKind::instrument) {
        if (const auto* item = trackDesign->find(getHeight(), "icon", type); item && item->visible) {
            const auto id = item->assetId.fromLastOccurrenceOf("/", false, false);
            const auto icon = !trackDesign->hasVariant(type)
                ? juce::String(t.fx_channel?"plugin_fx":t.kind==mrs::TrackKind::bus?"bus":"wave") : id;
            skin->draw(g,icon,trackDesign->rectangle(getHeight(),getWidth(),*item,"icon",type).toFloat());
        }
    } else if(skin&&mini&&t.kind!=mrs::TrackKind::instrument){
        const auto icon=!target?"track_master":t.fx_channel?"plugin_fx":t.kind==mrs::TrackKind::bus?"bus":t.kind==mrs::TrackKind::audio?"wave":"track_synth";
        skin->draw(g,icon,{static_cast<float>(mini?8:6),5,16,16});}
    juce::String channelName=target?label(t.name):"MASTER";if(folder)for(const auto& f:owner.project()->folders)if(f.id==*folder){channelName=label(f.name);break;}
    if(mini){const auto* name=trackDesign?trackDesign->find(getHeight(),"name",type):nullptr;
        if(!editingName&&(!name||name->visible))g.drawText(channelName,nameBounds(),juce::Justification::left,true);}
    // Snowflake badge: the channel plays a frozen render, not the live instrument.
    if(target&&owner.project()->freeze_for(t.id)){
        const auto* item=trackDesign?trackDesign->find(getHeight(),"frozen",type):nullptr;
        if(!item||item->visible){
            const auto area=item?trackDesign->rectangle(getHeight(),getWidth(),*item,"frozen",type).toFloat()
                :juce::Rectangle<float>(mini?static_cast<float>(getWidth()-13):7.f,6.f,12.f,12.f);
            const float cx=area.getCentreX(),cy=area.getCentreY(),r=juce::jmax(.5f,juce::jmin(area.getWidth(),area.getHeight())*.5f-.5f);
            g.setColour(juce::Colour(0xff8fd8ff));
            for(int spoke=0;spoke<3;++spoke){
                const auto a=static_cast<float>(spoke)*3.14159265f/3.f;
                g.drawLine(cx-r*std::cos(a),cy-r*std::sin(a),cx+r*std::cos(a),cy+r*std::sin(a),1.3f);
            }
        }
    }
    else if(!mini&&!target){g.setColour(juce::Colour(raised));g.fillRoundedRectangle(nameBounds().toFloat().expanded(3,0),2.f);g.setColour(folder?juce::Colours::whitesmoke:juce::Colours::gold);g.drawText(channelName,nameBounds(),juce::Justification::centred,true);}
    else if(!mini){g.setColour(juce::Colour(secondaryText));g.drawText("Inserts",25,3,juce::jmax(0,getWidth()-53),21,juce::Justification::left,true);}
    if(folder&&(!trackDesign||!trackDesign->hasVariant(type))){if(folderIcon)folderIcon->drawWithin(g,{static_cast<float>(getWidth()/2-10),static_cast<float>(folderToggle.getY()+2),20.f,20.f},juce::RectanglePlacement::centred,1.f);
        if(!target){g.setColour(juce::Colour(secondaryText));const int captionHeight=juce::jlimit(0,32,pan.getY()-64);if(captionHeight>=12)g.drawFittedText("Link Bus",6,60,getWidth()-12,captionHeight,juce::Justification::centred,2);}}
    mrs::audio::StereoPeak p=folder&&!target?mrs::audio::StereoPeak{}:owner.masterPeak;if(target){const auto tracks=owner.project()->tracks;for(std::size_t i=0;i<tracks.size();++i)if(tracks[i].id==target)p=owner.peaks[i];}
    for(int i=0;i<2;++i){const float peak=i==0?p.left:p.right;const auto level=juce::jlimit(0.f,1.f,(20.f*std::log10(juce::jmax(.000001f,peak))+60.f)/60.f);
        if (trackDesign && !trackDesign->find(getHeight(), "meter",type)) continue;
        if (!trackDesign && mini && getHeight()<84)continue;
        juce::Rectangle<int> r;
        if (trackDesign) {
            const auto* item = trackDesign->find(getHeight(), "meter",type);
            if (!item->visible) continue;
            const auto area = trackDesign->rectangle(getHeight(), getWidth(), *item, "meter",type);
            const int line = juce::jmax(1, (area.getHeight()-1)/2);
            r = {area.getX(), area.getY()+i*(line+1), area.getWidth(), line};
        } else r = mini?juce::Rectangle<int>(10,skin?(getHeight()<124?70:68)+i*6:70+i*7,getWidth()-82,skin?4:5):juce::Rectangle<int>(8+i*12,gain.getY(),8,gain.getHeight());
        if(skin){ConceptSkin::meter(g,r,level,mini,isEnabled());continue;}
        g.setColour(juce::Colour(0xff111518));g.fillRect(r);g.setColour(peak>.95f?juce::Colours::orange:juce::Colour(0xff38cbbf));
        if(mini)g.fillRect(r.withWidth(static_cast<int>(r.getWidth()*level)));else g.fillRect(r.withTop(r.getBottom()-static_cast<int>(r.getHeight()*level)));
    }
    const auto valueBounds=juce::Rectangle<int>(mini?10:6,mini?(skin?(getHeight()<124?52:80):82):footerBase-107,mini?100:getWidth()-12,skin&&mini?14:18);
    if(skin&&!mini&&t.kind!=mrs::TrackKind::instrument){const auto icon=!target?"track_master":t.kind==mrs::TrackKind::bus?"bus":t.kind==mrs::TrackKind::audio?"wave":"track_synth";
        skin->draw(g,icon,{static_cast<float>(valueBounds.getX()+3),static_cast<float>(valueBounds.getY()+2),14,14});}
    auto textBounds=skin?valueBounds.reduced(5,0):valueBounds;if(skin&&!mini)textBounds.removeFromLeft(16);
    if((!trackDesign||!trackDesign->find(getHeight(),"gain-value",type))&&(!skin||!mini||getHeight()>=72)){
        g.setFont(ui::Theme::stripFont());g.setColour(juce::Colours::whitesmoke);g.drawText(juce::String(-60+gain.value*72,1)+" dB",textBounds,juce::Justification::left);
    }
}
void Strip::colorMenu(){if(!target||owner.app.recording())return;
    const auto id=*target;const auto store=owner.app.services().projects;const auto color=std::make_shared<std::uint32_t>(track().color.value_or(ObjectPalette::defaultClip));
    juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);menu.addItem(1,"Default channel color");
    auto palette=std::make_unique<MenuColourPalette>(owner.theme,*color,color,true,true);palette->setName("Channel colors");menu.addCustomItem(10,std::move(palette),nullptr,"Channel colors (32)");
    juce::Component::SafePointer<Strip> safe(this);menu.showMenuAsync(popup(&colorField),[safe,id,store,color](int result){if(!safe||!result||safe->owner.app.services().projects!=store)return;safe->owner.run([&]{safe->owner.app.set_track_color(id,result==1?std::nullopt:std::optional<std::uint32_t>{*color});});});
}
void Strip::openInstrument(juce::Component* anchor){if(!target||track().kind!=mrs::TrackKind::instrument)return;
    const auto effects=owner.chain(target);if(!effects.empty()){owner.openInsert(target,effects.front().id);return;}
    juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);for(std::size_t i=0;i<owner.catalog.size();++i)if(owner.catalog[i].instrument.value_or(false))menu.addItem(1+static_cast<int>(i),label(owner.catalog[i].name));
    if(menu.getNumItems()==0)menu.addItem(0,"No instruments scanned — scan the plugin browser",false);
    const auto store=owner.app.services().projects;const auto id=*target;juce::Component::SafePointer<Strip> safe(this);
    menu.showMenuAsync(popup(owner.standaloneLive||!anchor?&instrument:anchor),[safe,store,id](int result){if(safe&&result&&safe->owner.app.services().projects==store&&safe->owner.chain(id).empty())safe->owner.dropPlugin(id,static_cast<std::size_t>(result-1));});
}
void Strip::inputMenu(){if(!target)return;
    if(track().kind==mrs::TrackKind::instrument){
        const auto current=track();const auto ports=mrs::desktop::MidiInputs::ports();juce::PopupMenu midi;
        midi.addItem(1,"MIDI input: off",true,current.midi_input.empty());
        for(std::size_t i=0;i<ports.size();++i)midi.addItem(10+static_cast<int>(i),label(ports[i].name),true,current.midi_input==ports[i].id);
        if(!current.midi_input.empty()&&std::none_of(ports.begin(),ports.end(),[&](const auto& port){return port.id==current.midi_input;}))midi.addItem(3,"Missing: "+label(current.midi_input),false,true);
        juce::PopupMenu channels;channels.addItem(1000,"All channels",true,current.midi_channel<0);
        for(int ch=0;ch<16;++ch)channels.addItem(1001+ch,"Channel "+juce::String(ch+1),true,current.midi_channel==ch);
        midi.addSubMenu("Input channel",channels);
        const auto outputs=mrs::desktop::MidiOutputs::ports();juce::PopupMenu out,outputChannels;
        out.addItem(2000,"Off",true,current.midi_output.empty());
        for(std::size_t i=0;i<outputs.size();++i)out.addItem(2010+static_cast<int>(i),label(outputs[i].name),outputs[i].id!=current.midi_input,current.midi_output==outputs[i].id);
        if(!current.midi_output.empty()&&std::none_of(outputs.begin(),outputs.end(),[&](const auto& p){return p.id==current.midi_output;}))out.addItem(2002,"Missing: "+label(current.midi_output),false,true);
        outputChannels.addItem(3000,"Original channels",true,current.midi_output_channel<0);
        for(int ch=0;ch<16;++ch)outputChannels.addItem(3001+ch,"Channel "+juce::String(ch+1),true,current.midi_output_channel==ch);
        midi.addSubMenu("External MIDI output",out);midi.addSubMenu("Output channel",outputChannels);
        midi.addItem(4000,"Panic — all notes off");midi.addItem(4001,"Reconnect MIDI ports",!owner.app.recording());
        midi.addSeparator();midi.addItem(2,label(owner.app.midi_status(current.id)),false);
        midi.setLookAndFeel(&owner.theme);midi.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&input),[safe=juce::Component::SafePointer<Strip>(this),ports,outputs,current](int selected){if(!safe||!selected||selected==2||selected==2002)return;safe->owner.run([&]{
            if(selected==4000){safe->owner.app.midi_panic();return;}if(selected==4001){safe->owner.app.reconnect_midi();return;}
            if(selected>=3000){safe->owner.app.set_midi_output(current.id,current.midi_output,selected==3000?-1:selected-3001);return;}
            if(selected>=2000){auto output=current.midi_output;if(selected==2000)output.clear();else if(static_cast<std::size_t>(selected-2010)<outputs.size())output=outputs[static_cast<std::size_t>(selected-2010)].id;safe->owner.app.set_midi_output(current.id,output,current.midi_output_channel);return;}
            auto port=current.midi_input;auto channel=current.midi_channel;if(selected==1)port.clear();else if(selected>=1000)channel=selected==1000?-1:selected-1001;else if(selected>=10&&static_cast<std::size_t>(selected-10)<ports.size())port=ports[static_cast<std::size_t>(selected-10)].id;safe->owner.app.set_midi_input(current.id,port,channel,current.midi_monitor);
        });});return;
    }
juce::PopupMenu m;m.addItem(1,"Default");m.addItem(2,"Off");const auto names=owner.app.input_names();
    for(std::size_t i=0;i<names.size();++i){m.addItem(10+static_cast<int>(i),"Mono "+label(names[i]));if(i+1<names.size())m.addItem(100+static_cast<int>(i),"Stereo "+label(names[i])+" / "+label(names[i+1]));}
    const auto current=track();
    const auto store=owner.app.services().projects;
    std::vector<mrs::desktop::MidiInputPort> ports;
    if(current.kind==mrs::TrackKind::audio&&!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live){
        const auto& c=current.control;
        juce::PopupMenu control,channels,effects;
        ports=mrs::desktop::MidiInputs::ports();
        control.addItem(10000,"Off",true,c.port.empty());
        for(std::size_t i=0;i<ports.size();++i)
            control.addItem(11000+int(i),label(ports[i].name),true,c.port==ports[i].id);
        if(!c.port.empty()&&std::ranges::find(ports,c.port,&mrs::desktop::MidiInputPort::id)==ports.end())
            control.addItem(10001,"Missing: "+label(c.port),false,true);
        channels.addItem(10100,"All",true,c.channel<0);
        for(int ch=0;ch<16;++ch)channels.addItem(10101+ch,"Channel "+juce::String(ch+1),true,c.channel==ch);
        control.addSubMenu("Channel",channels);
        for(std::size_t i=0;i<current.inserts.size();++i){
            const auto& fx=current.inserts[i];
            if(fx.kind!=mrs::InsertKind::vst3)continue;
            const bool selected=std::ranges::find(c.effects,fx.id)!=c.effects.end();
            effects.addItem(10200+int(i),juce::String(int(i+1))+". "+insertName(fx),
                            selected||owner.app.accepts_control_cc(current.id,fx.id),selected);
        }
        if(effects.getNumItems())control.addSubMenu("Send CC to FX",effects);
        if(!c.port.empty())control.addItem(10002,label(owner.app.midi_status(current.id)),false);
        m.addSeparator();m.addSubMenu("MIDI Control",control);
    }
    m.setLookAndFeel(&owner.theme);juce::Component::SafePointer<Strip> safe(this);
    m.showMenuAsync(popup(&input),[safe,current,store,ports=std::move(ports)](int n){
        if(!safe||!n||safe->target!=current.id||store!=safe->owner.app.services().projects)return;
        safe->owner.run([&]{
            if(n<10000)safe->owner.app.set_track_input(current.id,n==1?-2:n==2?-1:n>=100?n-100:n-10,n>=100);
            else{
                auto next=safe->track().control;
                if(n==10000){next.port.clear();next.channel=-1;}
                else if(n>=11000){
                    next.port=ports.at(std::size_t(n-11000)).id;
                    if(next.effects.empty())for(const auto& fx:safe->track().inserts)
                        if(fx.kind==mrs::InsertKind::vst3&&safe->owner.app.accepts_control_cc(current.id,fx.id))
                            next.effects.push_back(fx.id);
                }
                else if(n>=10200){
                    const auto fx=current.inserts.at(std::size_t(n-10200)).id;
                    if(!std::erase(next.effects,fx))next.effects.push_back(fx);
                }else if(n>=10100)next.channel=n-10101;
                else return;
                safe->owner.app.set_midi_control(current.id,std::move(next));
            }
            safe->sync();
        });
    });
}
bool Strip::isInterestedInDragSource(const SourceDetails& s){
    if(folder&&!target)return false;
    const auto text=s.description.toString();if(text.startsWith("mrs-insert:"))return !mini&&owner.insertDrag.has_value();
    if(text=="mrs-sample-files"){const auto files=owner.browser->selectedSamples();return target&&track().kind==mrs::TrackKind::instrument&&!files.isEmpty()&&juce::File(files[0]).hasFileExtension("mid;midi");}
    if(text.startsWith("mrs-track:"))return target.has_value()&&!folder;
    const auto number=text.substring(5);return text.startsWith("vst3:")&&!number.isEmpty()&&number.containsOnly("0123456789");
}
std::size_t Strip::pluginInsertionAt(juce::Point<int> point) const {
    const auto count=insertButtons.size();const auto offset=target&&track().kind==mrs::TrackKind::instrument&&!track().inserts.empty()?std::size_t{1}:0;
    auto position=count;
    if(insertViewport.getBounds().contains(point))position=static_cast<std::size_t>(juce::jlimit(0,static_cast<int>(count),(point.y-insertViewport.getY()+insertViewport.getViewPositionY()+10)/20));
    // Translate the visible FX boundary to the existing chain's instrument offset.
    return position+offset;
}
juce::String Strip::gainValueText()const{return juce::String(-60+gain.value*72,1)+" dB";}
void Strip::paintOverChildren(juce::Graphics& g){
    if(mini&&target)if(const auto* layout=owner.trackLayout()){
        const auto type=headerType();
        if(const auto* item=layout->find(getHeight(),"gain-value",type);item&&item->visible){
            g.setColour(juce::Colours::whitesmoke);g.setFont(Theme::stripFont());
            g.drawFittedText(gainValueText(),
                layout->rectangle(getHeight(),getWidth(),*item,"gain-value",type),juce::Justification::centredLeft,1,.6f);
        }
    }
    if(!pluginHover)return;const auto area=insertViewport.getBounds();if(area.isEmpty())return;
    juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(area);
    g.setColour(juce::Colour(insertDropValid?accent:0xffe68f88));
    const int y=juce::jlimit(area.getY()+1,area.getBottom()-2,area.getY()+static_cast<int>(*pluginHover-(target&&track().kind==mrs::TrackKind::instrument&&!track().inserts.empty()?1:0))*20-insertViewport.getViewPositionY());
    g.fillRect(area.getX()+1,y,area.getWidth()-2,2);
    if(insertDropMode.isNotEmpty()){g.setFont(10.f);g.drawText(insertDropMode,area.withY(juce::jlimit(area.getY(),area.getBottom()-14,y+2)).withHeight(14),juce::Justification::centredRight);}
}
void Strip::itemDragMove(const SourceDetails& s){
    trackHover=target&&s.description.toString().startsWith("mrs-track:");
    if(insertViewport.getBounds().contains(s.localPosition))insertViewport.autoScroll(s.localPosition.x-insertViewport.getX(),s.localPosition.y-insertViewport.getY(),12,4);
    insertDropMode.clear();insertDropValid=true;pluginHover.reset();
    if(s.description.toString().startsWith("mrs-insert:")&&isInterestedInDragSource(s)){pluginHover=pluginInsertionAt(s.localPosition);insertDropValid=owner.insertDropAllowed(target);insertDropMode=insertDropValid?(owner.insertDrag->source==target?"Reorder":juce::ModifierKeys::getCurrentModifiersRealtime().isShiftDown()?"Move":"Copy"):"Invalid drop";}
    if(!trackHover&&s.description.toString().startsWith("vst3:")&&isInterestedInDragSource(s)&&insertButtons.size()<8&&!owner.app.recording())pluginHover=pluginInsertionAt(s.localPosition);
    dropBefore=mini?s.localPosition.y<getHeight()/2:s.localPosition.x<getWidth()/2;repaint();
}
void Strip::itemDragExit(const SourceDetails&){trackHover=false;pluginHover.reset();repaint();}
void Strip::itemDropped(const SourceDetails& s){
    if(!getLocalBounds().contains(s.localPosition))return;
    trackHover=false;pluginHover.reset();repaint();if(!isInterestedInDragSource(s))return;
    const auto text=s.description.toString();
    if(text.startsWith("mrs-insert:")){if(!owner.insertDropAllowed(target))return;const auto drag=*owner.insertDrag;const auto destination=target;const auto boundary=pluginInsertionAt(s.localPosition);const bool move=juce::ModifierKeys::getCurrentModifiersRealtime().isShiftDown();
        juce::Component::SafePointer<Desktop> safe(&owner);juce::MessageManager::callAsync([safe,drag,destination,boundary,move]{if(!safe||safe->app.services().projects!=drag.store||drag.store->state().revision!=drag.revision)return;safe->run([&]{if(drag.source!=destination)safe->closeEditors(true);safe->app.transfer_insert(drag.source,drag.slot,destination,boundary,move);safe->refresh(true);});});return;}
    if(text=="mrs-sample-files"){const auto files=owner.browser->selectedSamples();const auto destination=target;juce::Component::SafePointer<Desktop> safe(&owner);juce::MessageManager::callAsync([safe,files,destination]{if(safe)safe->run([&]{safe->importMidiFiles(files,destination,0);});});}
    else if(text.startsWith("mrs-track:")){const auto p=owner.project();for(std::size_t i=0;i<p->tracks.size();++i)if(p->tracks[i].id==target){const bool before=mini?s.localPosition.y<getHeight()/2:s.localPosition.x<getWidth()/2;owner.dropTrack(text,i+(before?0:1));break;}}
    else {
        const auto position=pluginInsertionAt(s.localPosition);const auto destination=target;
        const auto store=owner.app.services().projects;const auto revision=store->state().revision;
        juce::Component::SafePointer<Desktop> safe(&owner);const auto plugin=static_cast<std::size_t>(text.substring(5).getIntValue());
        if(plugin>=owner.catalog.size())return;const auto descriptor=owner.catalog[plugin];
        // Refresh destroys strip/source pointers: defer until JUCE releases the drag.
        juce::MessageManager::callAsync([safe,destination,position,plugin,descriptor,store,revision]{if(safe&&safe->app.services().projects==store&&store->state().revision==revision&&plugin<safe->catalog.size()&&safe->catalog[plugin]==descriptor)safe->dropPlugin(destination,plugin,position);});
    }
}

void Desktop::dropTrack(const juce::String& description,std::size_t boundary){const auto p=project();const mrs::Id id{description.substring(10).toStdString()};const auto found=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});if(found==p->tracks.end())return;
    const auto source=static_cast<std::size_t>(found-p->tracks.begin());boundary=std::min(boundary,p->tracks.size());const auto index=boundary-(source<boundary?1:0);if(index==source)return;
    // Defer past JUCE's drag callback; reject a drop queued for a stale document.
    const auto store=app.services().projects;const auto dropRevision=store->state().revision;
    juce::Component::SafePointer<Desktop> safe(this);juce::MessageManager::callAsync([safe,id,index,store,dropRevision]{if(safe&&safe->app.services().projects==store&&store->state().revision==dropRevision)safe->run([&]{safe->app.reorder_track(id,index);safe->selectedTrack=id;});});
}
bool Desktop::isInterestedInDragSource(const SourceDetails& s){return (s.description.toString().startsWith("mrs-track:")||s.description.toString().startsWith("vst3:")||(s.description.toString()=="mrs-sample-files"&&!browser->selectedSamples().isEmpty()&&juce::File(browser->selectedSamples()[0]).hasFileExtension("mid;midi")));}
void Desktop::itemDropped(const SourceDetails& s){if(!isInterestedInDragSource(s)||!mixArea.contains(s.localPosition))return;if(s.description.toString().startsWith("mrs-track:"))dropTrack(s.description.toString(),project()->tracks.size());else if(s.description.toString()=="mrs-sample-files"){const auto files=browser->selectedSamples();juce::Component::SafePointer<Desktop> safe(this);juce::MessageManager::callAsync([safe,files]{if(safe)safe->run([&]{safe->importMidiFiles(files,{},0);});});}else {const auto index=static_cast<std::size_t>(s.description.toString().substring(5).getLargeIntValue());juce::Component::SafePointer<Desktop> safe(this);juce::MessageManager::callAsync([safe,index]{if(safe)safe->addInstrument(index);});}}

namespace {
class LaneButton final:public juce::Button {
public:
    LaneButton(Desktop& desktop,juce::String name,int kind):Button(name),owner(desktop),kind(kind){setTitle(name);setTooltip("Show/hide "+name);setDescription("Toggle musical lane visibility");}
    void paintButton(juce::Graphics& g,bool hover,bool down)override{
        auto r=getLocalBounds().toFloat().reduced(1.f);
        if(!owner.assetSkin()||kind>=4){g.setColour((getToggleState()?owner.selectionColour():juce::Colour(raised)).withMultipliedBrightness(hover||down?1.15f:1.f));g.fillRoundedRectangle(r,3.f);}
        if(owner.assetSkin()&&getToggleState()&&kind<4){g.setColour(owner.selectionColour());g.fillEllipse(r.getCentreX()-1,r.getBottom()-2,2,2);}
        g.setColour(owner.assetSkin()?(kind>=4&&getToggleState()?juce::Colour(ConceptSkin::canvas):getToggleState()?owner.selectionColour():juce::Colour(primaryText)):juce::Colour(primaryText));const float x=getWidth()/2.f,y=getHeight()/2.f;juce::Path p;
        if(kind==0){p.startNewSubPath(x-4,y+5);p.lineTo(x-4,y-5);p.lineTo(x+5,y-5);p.lineTo(x+2,y-1);p.lineTo(x-4,y-1);}
        else if(kind==1){if(owner.assetSkin()){p.addRectangle(x-6,y-4,5.f,8.f);p.addRectangle(x+1,y-4,5.f,8.f);}else{g.drawRect(x-6,y-4,5.f,8.f,1.f);g.drawRect(x+1,y-4,5.f,8.f,1.f);}}
        else if(kind==2){if(owner.assetSkin()){p.addRectangle(x-6,y-5,12.f,10.f);for(int i=0;i<3;++i){p.startNewSubPath(x-3+i*3,y-5);p.lineTo(x-3+i*3,y+5);}}else{g.drawRect(x-6,y-5,12.f,10.f,1.f);for(int i=0;i<3;++i)g.drawVerticalLine(juce::roundToInt(x-3+i*3),y-5,y+5);}}
        else if(kind==3){p.startNewSubPath(x-5,y+5);p.lineTo(x,y-6);p.lineTo(x+5,y+5);p.closeSubPath();p.startNewSubPath(x,y+3);p.lineTo(x+4,y-4);}
        else{g.setFont(Theme::detailFont());g.drawText(kind==4?"3/4":"Key",getLocalBounds(),juce::Justification::centred);}
        if(owner.assetSkin()&&getToggleState()&&kind<4)ConceptSkin::glow([&](juce::Point<float> offset,float a){juce::Graphics::ScopedSaveState s(g);g.addTransform(juce::AffineTransform::translation(offset.x,offset.y));g.setOpacity(a);g.strokePath(p,juce::PathStrokeType(1.f));});
        g.strokePath(p,juce::PathStrokeType(1.f));if(hasKeyboardFocus(false)){g.setColour(juce::Colours::white);if(owner.assetSkin()&&kind<4)g.drawLine(4.f,getHeight()-1.f,getWidth()-4.f,getHeight()-1.f,1.f);else g.drawRoundedRectangle(r,3.f,1.f);}
    }
private:Desktop& owner;int kind;
};
}
bool Arrangement::laneVisible(int index)const{return index>=0&&index<6&&(index!=5||!owner.standaloneLive)&&(owner.view.musicalLanes&(1<<index));}
int Arrangement::headerHeight()const{constexpr std::array<int,6> heights{24,33,24,32,32,32};int y=20;
#ifdef MRS_VIDEO
    if(video && !owner.project()->video.empty())y+=video->laneHeight();
#endif
    for(int i=0;i<6;++i)if(laneVisible(i))y+=heights[i];return y;}
void Arrangement::setLaneVisible(int index,bool visible){
    if(index<0||index>=6||(index==5&&owner.standaloneLive)||visible==laneVisible(index))return;
    juce::PopupMenu::dismissAllActiveMenus();keys->sync(true);meters->sync(true);tempos->sync(true);sections->sync(true);chords->sync(true);markers->sync(true);
    drag.reset();dragGroup.clear();dragTrack.reset();copyDrag=dragMoved=selecting=rulerSeeking=false;selectionBox={};fileDragExit({});
    if(visible)owner.view.musicalLanes|=1<<index;else owner.view.musicalLanes&=~(1<<index);
    resized();repaint();owner.refresh();owner.saveSettings();
}
class TrackFolderHeader final:public juce::Component {
    Arrangement& arrangement;Desktop& owner;mrs::Folder folder;int depth{};std::unique_ptr<juce::Drawable> icon;
    Handle gain{false},pan{false};
    juce::TextButton mute{"M"},solo{"S"};
    using Type=TrackHeaderLayout::Type;
    const TrackHeaderLayout* design() const {
        const auto* layout=owner.trackLayout();
        return layout&&layout->hasVariant(Type::folder)?layout:nullptr;
    }
    juce::Rectangle<int> roleBounds(const TrackHeaderLayout& layout,const TrackHeaderLayout::Element& item,const char* role)const{
        return layout.rectangle(getHeight(),getWidth(),item,role,Type::folder);
    }
public:
    TrackFolderHeader(Arrangement& a,Desktop& d,const Arrangement::FolderRow& row):arrangement(a),owner(d),folder(row.folder),depth(row.depth),icon(juce::Drawable::createFromImageData(MRConceptAssets::folder_svg,MRConceptAssets::folder_svgSize)){
        setComponentID("track-folder-"+label(folder.id.value));setTitle(label(folder.name));setWantsKeyboardFocus(true);
        gain.setComponentID("folder-gain");pan.setComponentID("folder-pan");
        mute.setComponentID("folder-mute");solo.setComponentID("folder-solo");
        for(auto* button:{&mute,&solo}){
            button->getProperties().set("stripFont",true);
            button->getProperties().set("mrConceptChannel",true);
            button->getProperties().set("mrChannelPlate",true);
            button->getProperties().set("mrConceptIcon",button==&mute?"button_mute":"button_solo");
        }
        gain.value=60./72.;gain.getProperties().set("mrConceptGain",true);pan.value=.5;pan.rotary=true;
        for(auto* c:{static_cast<juce::Component*>(&gain),static_cast<juce::Component*>(&pan),static_cast<juce::Component*>(&mute),static_cast<juce::Component*>(&solo)}){
            addChildComponent(*c);c->setEnabled(false);c->setWantsKeyboardFocus(false);c->setInterceptsMouseClicks(false,false);
        }
    }
    void resized() override{
        const auto* layout=design();
        const auto apply=[&](const char* role,juce::Component& c){
            const auto* item=layout?layout->find(getHeight(),role,Type::folder):nullptr;
            if(item)c.setBounds(roleBounds(*layout,*item,role));
            c.setVisible(item&&item->visible);
        };
        gain.trackHeaderVisual.reset();
        if(layout)if(const auto* item=layout->find(getHeight(),"gain",Type::folder)){
            gain.compact=item->style=="micro";gain.trackHeaderVisual=item->faderVisual;
        }
        apply("gain",gain);apply("pan",pan);apply("mute",mute);apply("solo",solo);
    }
    void paint(juce::Graphics& g) override{
        g.fillAll(owner.assetSkin()&&!owner.standaloneLive?studioBackgrounds().forType(Type::folder):juce::Colour(panel));
        g.setColour(juce::Colour(outline));g.drawHorizontalLine(getHeight()-1,0.f,static_cast<float>(getWidth()));
        g.setColour(juce::Colour(primaryText));g.setFont(Theme::stripFont());
        if(const auto* layout=design()){
            const auto paintText=[&](const char* role,const juce::String& text,juce::Justification justification){
                if(const auto* item=layout->find(getHeight(),role,Type::folder);item&&item->visible)
                    g.drawFittedText(text,roleBounds(*layout,*item,role),justification,1,.6f);
            };
            paintText("folder-toggle",folder.collapsed?">":"v",juce::Justification::centred);
            if(const auto* item=layout->find(getHeight(),"icon",Type::folder);item&&item->visible){
                const auto area=roleBounds(*layout,*item,"icon").toFloat();
                if(const auto* skin=owner.assetSkin())skin->draw(g,item->assetId.fromLastOccurrenceOf("/",false,false),area);
                else if(icon)icon->drawWithin(g,area,juce::RectanglePlacement::centred,1.f);
            }
            paintText("name",label(folder.name),juce::Justification::centredLeft);
            paintText("folder-menu","...",juce::Justification::centred);
            paintText("link-bus","Link Bus",juce::Justification::centredLeft);
            return;
        }
        const int x=8+depth*12;g.drawText(folder.collapsed?">":"v",x,0,12,getHeight(),juce::Justification::centred);
        if(icon)icon->drawWithin(g,{static_cast<float>(x+16),7.f,22.f,22.f},juce::RectanglePlacement::centred,1.f);
        juce::String caption=label(folder.name);if(folder.bus)for(const auto& t:owner.project()->tracks)if(t.id==*folder.bus)caption+="  > "+label(t.name);
        g.drawText(caption,x+44,0,getWidth()-x-70,getHeight(),juce::Justification::centredLeft,true);g.drawText("...",getWidth()-26,0,22,getHeight(),juce::Justification::centred);
    }
    void toggle(){owner.run([&]{owner.app.update_track_folder(folder.id,folder.name,!folder.collapsed);});}
    void mouseDown(const juce::MouseEvent& e) override{
        owner.selectedFolder=folder.id;owner.selectedTrack.reset();
        bool menuHit=e.x>getWidth()-30;
        if(const auto* layout=design()){
            const auto* item=layout->find(getHeight(),"folder-menu",Type::folder);
            menuHit=item&&item->visible&&roleBounds(*layout,*item,"folder-menu").contains(e.getPosition());
        }
        if(e.mods.isPopupMenu()||menuHit)owner.showFolderMenu(folder.id,e.getScreenPosition());else toggle();
    }
    bool keyPressed(const juce::KeyPress& k) override{if(k==juce::KeyPress::returnKey||k==juce::KeyPress::spaceKey){toggle();return true;}return false;}
};
void Arrangement::rebuildFolderLayout(){
    const auto p=owner.project();trackPositions.assign(p->tracks.size(),-1);trackDepths.assign(p->tracks.size(),0);collapsedClipBands.assign(p->tracks.size(),{});folderRows.clear();folderHeaders.clear();folderMembers.clear();automationRows.clear();contentHeight=0;layoutTrackHeight=trackHeight;
    const auto appendAutomation=[&](int i){
        const auto& track=p->tracks[static_cast<std::size_t>(i)];
        if(owner.standaloneLive||track.kind==mrs::TrackKind::midi||!track.automation_expanded)return;
        const auto choices=automationChoices(owner,track,false);
        const auto add=[&](const mrs::AutomationKey& target){
            const auto lane=std::ranges::find(track.automation,target,&mrs::TrackAutomationLane::target);
            if(lane!=track.automation.end()&&!lane->visible)return;
            int height=lane==track.automation.end()?mrs::TrackAutomationLane::default_height:lane->height;
            if(automationResize&&automationResize->row.track==track.id&&automationResize->row.target==target)height=automationResize->height;
            AutomationRow row{track.id,target,contentHeight,height};
            const auto choice=std::ranges::find(choices,target,&LaneChoice::key);
            if(choice!=choices.end()){row.title=choice->title();row.base=choice->base;row.minimum=choice->low;row.maximum=choice->high;}
            else{row.missing=true;row.title="Unavailable #"+juce::String(juce::int64(target.parameter));}
            automationRows.push_back(std::move(row));contentHeight+=height;
        };
        add(mrs::TrackAutomationTarget::volume);add(mrs::TrackAutomationTarget::pan);
        for(const auto& lane:track.automation)if(!lane.target.instance.value.empty())add(lane.target);
    };
    // A Bus linked to a folder is that folder's channel, so it never becomes a
    // second row at the end of the track list.
    std::set<std::string> linked;
    for(const auto& folder:p->folders)if(folder.bus)linked.insert(folder.bus->value);
    struct Task{std::optional<mrs::Id> folder;int track{-1},depth{};};
    const auto children=[&](std::optional<mrs::Id> parent,int depth){std::vector<Task> result;std::set<std::string> emitted;
        for(std::size_t i=0;i<p->tracks.size();++i){const auto& track=p->tracks[i];if(linked.contains(track.id.value))continue;
            if(track.folder==parent){result.push_back({{},static_cast<int>(i),depth});continue;}
            auto ancestor=track.folder;std::optional<mrs::Id> child;
            for(std::size_t n=0;ancestor&&n<p->folders.size();++n){const auto f=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& v){return v.id==*ancestor;});if(f==p->folders.end())break;if(f->parent==parent){child=f->id;break;}ancestor=f->parent;}
            if(child&&emitted.insert(child->value).second)result.push_back({child,-1,depth});}
        for(const auto& folder:p->folders)if(folder.parent==parent&&emitted.insert(folder.id.value).second)result.push_back({folder.id,-1,depth});return result;};
    auto roots=children({},0);std::vector<Task> tasks(roots.rbegin(),roots.rend());
    while(!tasks.empty()){const auto task=tasks.back();tasks.pop_back();if(task.track>=0){trackDepths[static_cast<std::size_t>(task.track)]=task.depth;trackPositions[static_cast<std::size_t>(task.track)]=contentHeight;contentHeight+=trackHeight;appendAutomation(task.track);continue;}
        const auto f=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& v){return task.folder==v.id;});if(f==p->folders.end())continue;
        FolderRow row;row.folder=*f;row.y=contentHeight;row.depth=task.depth;row.height=owner.trackLayout()&&owner.trackLayout()->hasVariant(TrackHeaderLayout::Type::folder)?trackHeight:36;
        if(f->bus){const auto at=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*f->bus&&t.kind==mrs::TrackKind::bus;});
            if(at!=p->tracks.end()){row.channel=static_cast<int>(at-p->tracks.begin());row.height=trackHeight;trackDepths[static_cast<std::size_t>(row.channel)]=row.depth;trackPositions[static_cast<std::size_t>(row.channel)]=contentHeight;}}
        auto& members=folderMembers.emplace_back();
        for(std::size_t t=0;t<p->tracks.size();++t){
            auto parent=p->tracks[t].folder;
            for(std::size_t n=0;parent&&n<p->folders.size();++n){
                if(*parent==f->id){members.push_back(t);break;}
                const auto ancestor=std::find_if(p->folders.begin(),p->folders.end(),[&](const auto& item){return item.id==*parent;});
                if(ancestor==p->folders.end())break;
                parent=ancestor->parent;
            }
        }
        if(f->collapsed&&!members.empty()){
            // Keep each member separately hittable, even in a dense folder.
            const auto count=static_cast<int>(members.size());
            row.height=std::max(row.height,6+count*3);
            const auto usable=row.height-6;
            for(int member=0;member<count;++member){
                const auto top=row.y+3+member*usable/count;
                const auto bottom=row.y+3+(member+1)*usable/count-1;
                collapsedClipBands[members[static_cast<std::size_t>(member)]]={top,bottom};
            }
        }
        folderRows.push_back(row);contentHeight+=row.height;if(row.channel>=0)appendAutomation(row.channel);
        if(!f->collapsed){const auto next=children(f->id,task.depth+1);tasks.insert(tasks.end(),next.rbegin(),next.rend());}}
    for(std::size_t i=0;i<folderRows.size();++i){if(folderRows[i].channel>=0)continue;auto component=std::make_unique<TrackFolderHeader>(*this,owner,folderRows[i]);rowsBody.addAndMakeVisible(*component);folderRows[i].header=static_cast<int>(folderHeaders.size());folderHeaders.push_back(std::move(component));}
}
void Arrangement::syncFolderChannels(){
    const auto p=owner.project();
    for(auto& row:rows){if(!row||!row->target)continue;std::optional<mrs::Id> folder;
        for(const auto& item:p->folders)if(item.bus==*row->target){folder=item.id;break;}
        if(row->folder==folder)continue;row->folder=folder;row->sync();}
}
void Desktop::rebuildMixerFolders(){
    const auto p=project();mixerColumns.assign(mixer.size(),-1);mixerFolderColumns.clear();mixerColumnCount=0;
    for(auto& channel:mixer)channel->folder.reset();
    struct Entry{int y;int track;const mrs::Folder* folder;};std::vector<Entry> entries;std::set<std::string> linked;
    for(const auto& folder:p->folders)if(folder.bus)linked.insert(folder.bus->value);
    for(std::size_t i=0;i<p->tracks.size();++i)if(i<arrangement->trackPositions.size()&&arrangement->trackPositions[i]>=0&&!linked.contains(p->tracks[i].id.value))entries.push_back({arrangement->trackPositions[i],static_cast<int>(i),nullptr});
    for(const auto& row:arrangement->folderRows)for(const auto& folder:p->folders)if(folder.id==row.folder.id){entries.push_back({row.y,-1,&folder});break;}
    std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return a.y<b.y;});
    std::vector<std::unique_ptr<Strip>> folderChannels;
    for(const auto& entry:entries){
        if(!entry.folder){mixerColumns[static_cast<std::size_t>(entry.track)]=mixerColumnCount++;continue;}
        const auto& folder=*entry.folder;
        if(folder.bus){for(std::size_t i=0;i<p->tracks.size();++i)if(p->tracks[i].id==*folder.bus){mixerColumns[i]=mixerColumnCount++;mixer[i]->folder=folder.id;break;}}
        else{auto at=std::find_if(mixerFolders.begin(),mixerFolders.end(),[&](const auto& item){return item&&item->folder==folder.id;});
            if(at!=mixerFolders.end())folderChannels.push_back(std::move(*at));else{auto channel=std::make_unique<Strip>(*this,std::nullopt,false,folder.id);mixerBody.addAndMakeVisible(*channel);folderChannels.push_back(std::move(channel));}
            mixerFolderColumns.push_back(mixerColumnCount++);}
    }
    mixerFolders=std::move(folderChannels);
    for(std::size_t i=0;i<mixer.size();++i)mixer[i]->setVisible(mixerColumns[i]>=0);
}
int Arrangement::trackY(int index) const{
    if(index<0)return -1000000;
    if(index>=static_cast<int>(trackPositions.size()))return contentHeight+(index-static_cast<int>(trackPositions.size()))*trackHeight;
    const int y=trackPositions[static_cast<std::size_t>(index)];return y<0?-1000000:y;
}
#if defined(MRS_PROJECT_IMPORT_UI)
static std::unique_ptr<juce::AudioFormatReader> openMp3(const juce::File& input){
    juce::MP3AudioFormat format;
    auto stream=input.createInputStream();
    if(!stream)throw std::runtime_error("Cannot open MP3");
    std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(stream.release(),true));
    if(!reader||reader->lengthInSamples<=0||reader->numChannels<1||reader->numChannels>2)
        throw std::runtime_error("Invalid MP3");
    return reader;
}
#endif
Arrangement::Arrangement(Desktop& d):owner(d),playhead([this]{const float x=static_cast<float>(left+owner.visualSample()/owner.project()->sample_rate*pixelsPerSecond-horizontal);return x>=left&&x<getWidth()?juce::Rectangle<float>{x,0.f,1.f,static_cast<float>(getHeight())}:juce::Rectangle<float>{};}){setWantsKeyboardFocus(true);addAndMakeVisible(rowsBody);rowsBody.setInterceptsMouseClicks(false,true);meters=std::make_unique<MeterTrack>(owner,*this);addAndMakeVisible(*meters);keys=std::make_unique<KeyTrack>(owner,*this);addAndMakeVisible(*keys);tempos=std::make_unique<TempoTrack>(owner,*this);addAndMakeVisible(*tempos);sections=std::make_unique<SectionTrack>(owner,*this);addAndMakeVisible(*sections);chords=std::make_unique<ChordTrack>(owner,*this);addAndMakeVisible(*chords);markers=std::make_unique<MarkerTrack>(owner,*this);addAndMakeVisible(*markers);
#ifdef MRS_VIDEO
    if(!owner.standaloneLive){video=std::make_shared<VideoLane>(owner,*this);addAndMakeVisible(*video);}
#endif
    addAndMakeVisible(playhead);
    const juce::Component::SafePointer<Arrangement> safe(this);
    dropWorker=std::jthread([this,safe](std::stop_token stop){
        for(;;){
            juce::StringArray files;std::uint64_t generation{};
            {std::unique_lock lock(dropMutex);dropWake.wait(lock,stop,[this]{return dropRequested;});
                if(stop.stop_requested())return;
                files=pendingDropFiles;generation=dropGeneration;dropRequested=false;}
            std::vector<DropWave> waves;
            try{for(const auto& file:files){
                {std::lock_guard lock(dropMutex);if(stop.stop_requested()||generation!=dropGeneration)break;}
#if defined(MRS_PROJECT_IMPORT_UI)
                if(juce::File(file).hasFileExtension("mp3")){
                    const auto mp3=openMp3(juce::File(file));
                    waves.push_back({static_cast<std::uint64_t>(mp3->lengthInSamples),static_cast<std::uint32_t>(mp3->sampleRate)});
                    continue;
                }
#endif
                const auto wav=mrs::audio::inspect_wav(path(juce::File(file)));
                waves.push_back({static_cast<std::uint64_t>(wav.frame_count),wav.sample_rate});
            }}catch(...){waves.clear();}
            {std::lock_guard lock(dropMutex);if(stop.stop_requested())return;
                if(generation!=dropGeneration)continue;
                dropWaves=std::move(waves);}
            juce::MessageManager::callAsync([safe]{if(safe)safe->repaint();});
        }
    });
    const std::array<juce::String,6> names{"Markers","Sections","Chord Track","Tempo","Meter","Key Track"};
    for(int i=0;i<6;++i){laneButtons[i]=std::make_unique<LaneButton>(owner,names[i],i);addAndMakeVisible(*laneButtons[i]);laneButtons[i]->onClick=[this,i]{setLaneVisible(i,!laneVisible(i));};}
}
Arrangement::~Arrangement(){finishAutomationKnob(false);dropWorker.request_stop();dropWake.notify_all();if(dropWorker.joinable())dropWorker.join();}
void Arrangement::rebuild(){fileDragExit({});std::vector<std::unique_ptr<Strip>> next;for(const auto& t:owner.project()->tracks){auto at=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row&&row->target==t.id;});if(at!=rows.end())next.push_back(std::move(*at));else{auto row=std::make_unique<Strip>(owner,t.id,true);rowsBody.addAndMakeVisible(*row);next.push_back(std::move(row));}}rows=std::move(next);rebuildFolderLayout();syncFolderChannels();resized();}
void Arrangement::resized(){if(layoutTrackHeight!=trackHeight)rebuildFolderLayout();vertical=juce::jlimit(0.f,static_cast<float>(juce::jmax(0,contentHeight-1)),vertical);
    const std::array<juce::Component*,6> lanes{markers.get(),sections.get(),chords.get(),tempos.get(),meters.get(),keys.get()};
    constexpr std::array<int,6> heights{24,33,24,32,32,32};int laneY=20;
#ifdef MRS_VIDEO
    if(video){const bool active=!owner.project()->video.empty();video->setVisible(active);video->setBounds(0,20,getWidth(),video->laneHeight());if(active)laneY+=video->laneHeight();}
#endif
    for(int i=0;i<6;++i){const bool visible=laneVisible(i);lanes[i]->setVisible(visible);lanes[i]->setBounds(0,laneY,getWidth(),visible?heights[i]:0);if(visible)laneY+=heights[i];laneButtons[i]->setVisible(i!=5||!owner.standaloneLive);laneButtons[i]->setBounds((owner.standaloneLive?112:96)+i*26,0,24,20);laneButtons[i]->setToggleState(visible,juce::dontSendNotification);}
    rowsBody.setBounds(0,headerHeight(),left-6,juce::jmax(0,getHeight()-headerHeight()));
    const bool typed=owner.trackLayout()&&owner.trackLayout()->hasVariant(TrackHeaderLayout::Type::folder);
    // Design Lab groupGeometry: indent the whole header, keeping its right edge fixed.
    const auto offset=[typed](int depth){return typed?juce::jmin(6,depth)*12:0;};
    for(std::size_t i=0;i<rows.size();++i){
        const int y=trackY(static_cast<int>(i))-static_cast<int>(vertical);
        const int x=offset(i<trackDepths.size()?trackDepths[i]:0);
        rows[i]->setBounds(x,y,rowsBody.getWidth()-x,trackHeight-2);
        rows[i]->setVisible(y+trackHeight>0 && y<rowsBody.getHeight());
    }
    for(const auto& row:folderRows){
        if(row.header<0)continue;
        auto& folderHeader=folderHeaders[static_cast<std::size_t>(row.header)];
        const int y=row.y-static_cast<int>(vertical),x=offset(row.depth);
        folderHeader->setBounds(x,y,rowsBody.getWidth()-x,row.height-(typed?2:1));
        folderHeader->setVisible(y+row.height>0&&y<rowsBody.getHeight());
    }
    updateClipPluginOverlay();playhead.update();playhead.toFront(false);}
int Arrangement::trackAt(float y) const{const float local=y-headerHeight()+vertical;if(local<0)return -1;for(std::size_t i=0;i<trackPositions.size();++i)if(trackPositions[i]>=0&&local>=trackPositions[i]&&local<trackPositions[i]+trackHeight)return static_cast<int>(i);return local>=contentHeight?static_cast<int>(trackPositions.size()):-1;}
namespace {
juce::MouseCursor bracketCursor(bool right,bool stretch=false){
    static const auto create=[](bool reverse,bool clock){
        juce::Image image(juce::Image::ARGB,clock?36:24,24,true);juce::Graphics g(image);juce::Path p;
        const float stem=reverse?14.f:10.f,arm=reverse?8.f:16.f;p.startNewSubPath(arm,4);p.lineTo(stem,4);p.lineTo(stem,20);p.lineTo(arm,20);
        g.setColour(juce::Colours::black);g.strokePath(p,juce::PathStrokeType(4.f));g.setColour(juce::Colours::white);g.strokePath(p,juce::PathStrokeType(2.f));
        if(clock){
            const juce::Rectangle<float> face{19,5,14,14};
            g.setColour(juce::Colours::black);g.fillEllipse(face.expanded(1));
            g.setColour(juce::Colours::white);g.drawEllipse(face,1.4f);
            g.drawLine(26,8,26,12,1.4f);g.drawLine(26,12,29,13.5f,1.4f);
        }
        return juce::MouseCursor(image,static_cast<int>(stem),12);
    };
    static const auto left=create(false,false),rightCursor=create(true,false);
    static const auto stretchLeft=create(false,true),stretchRight=create(true,true);
    return stretch?(right?stretchRight:stretchLeft):(right?rightCursor:left);
}
}
juce::MouseCursor noteTrimCursor(bool right){return bracketCursor(right);}
juce::Rectangle<float> Arrangement::riffAdaptBadge(const mrs::Project& p,const mrs::Clip& c,juce::Rectangle<float> r) const{
    if(owner.standaloneLive||owner.app.workspace()==mrs::desktop::Workspace::live||clipInCollapsedFolder(c)||
       r.getWidth()<30.f||r.getHeight()<38.f||!mrs::desktop::Application::riff_adapt_eligible(p,c))return {};
    // Keep the 7 px clip trim handles intact and the top title separate.
    return {r.getX()+8.f,r.getY()+22.f,14.f,14.f};
}
juce::Rectangle<float> Arrangement::automationBadge(const mrs::Project& p,const mrs::Clip& c,juce::Rectangle<float> r) const{
    if(owner.standaloneLive||owner.app.workspace()==mrs::desktop::Workspace::live||clipInCollapsedFolder(c)||
       r.getHeight()<38.f)return {};
    const auto x=r.getX()+(riffAdaptBadge(p,c,r).isEmpty()?8.f:25.f);
    if(x+21.f>r.getRight())return {};
    return {x,r.getY()+22.f,14.f,14.f};
}
namespace {
mrs::desktop::ClipAutomationPreferences automationPrefs(const mrs::desktop::ClipAutomationPreferencesMap& all,const mrs::Id& id){
    const auto at=all.find(id.value);return at!=all.end()?at->second:mrs::desktop::ClipAutomationPreferences{};
}
std::optional<mrs::MidiAutomationKey> resolvedAutomation(const mrs::MidiClip& midi,const mrs::desktop::ClipAutomationPreferences& prefs){
    if(prefs.plugin_selected)return {};
    auto lanes=mrs::midi_automation_lanes(midi.events);
    if(prefs.selected&&std::ranges::find(lanes,*prefs.selected)!=lanes.end())return prefs.selected;
    if(lanes.empty())return {};
    return lanes.front();
}
const mrs::TrackAutomationLane* resolvedPluginAutomation(const mrs::Clip& c,const mrs::desktop::ClipAutomationPreferences& prefs){
    if(!prefs.plugin_selected)return nullptr;
    const auto at=std::ranges::find(c.automation,*prefs.plugin_selected,&mrs::TrackAutomationLane::target);
    return at==c.automation.end()?nullptr:&*at;
}
void paintPluginClipAutomation(juce::Graphics& g,const mrs::Clip& c,const mrs::TrackAutomationLane& lane,
                               const mrs::Timeline& time,juce::Rectangle<float> r){
    const auto area=r.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);
    if((lane.points.empty()&&lane.clip_regions.empty())||area.getWidth()<=1||area.getHeight()<=1)return;
    const auto begin=c.midi?c.midi->source_offset:c.source_offset+(c.stretch?mrs::Sample(std::llround(c.stretch->window_begin)):0);
    const auto end=c.midi?begin+c.midi->length:c.source_offset+(c.stretch?mrs::Sample(std::llround(c.stretch->window_end)):c.length);
    const auto start=mrs::clip_start(c,time),duration=std::max<mrs::Sample>(1,mrs::clip_end(c,time)-start);
    const auto xAt=[&](mrs::Tick t){
        if(c.midi)return r.getX()+float(double(time.to_samples(c.midi->start+t-begin)-start)/duration*r.getWidth());
        return r.getX()+float(double(t-begin)*mrs::audio_time_ratio(c)/duration*r.getWidth());
    };
    const auto yAt=[&](double v){return area.getBottom()-static_cast<float>(std::clamp(v,0.,1.))*area.getHeight();};
    juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(area.expanded(3).getIntersection(r).toNearestInt());
    const auto ink=juce::Colour(0xff000000u|lane.color).withAlpha(c.muted||!lane.read?.45f:.98f);
    g.setColour(ink);
    const auto draw=[&](mrs::Tick lo,mrs::Tick hi,const auto& points,bool read){
        if(points.empty()||lo>=hi)return;
        g.setColour(ink.withAlpha(read?ink.getFloatAlpha():.35f));
        for(const auto& item:points)if(item.tick>=lo&&item.tick<=hi)g.fillEllipse(xAt(item.tick)-3.f,yAt(item.value)-3.f,6,6);
        mrs::TrackAutomationLane shaped;shaped.target=lane.target;shaped.steps=lane.steps;shaped.points=points;
        const int count=std::clamp(int(std::ceil(std::abs(xAt(hi)-xAt(lo))/3.f)),2,512);
        juce::Path path;
        for(int i=0;i<=count;++i){
            const auto t=lo+static_cast<mrs::Tick>(std::llround(double(hi-lo)*i/count));
            const auto value=mrs::desktop::envelope_value(shaped,t,points.front().value);
            const auto x=xAt(t),y=yAt(value);
            if(i==0)path.startNewSubPath(x,y);else path.lineTo(x,y);
        }
        g.strokePath(path,juce::PathStrokeType(1.5f));
    };
    if(lane.clip_regions.empty())draw(begin,end,lane.points,lane.read);
    else for(const auto& region:lane.clip_regions)draw(std::max(begin,region.begin),std::min(end,region.end),region.points,lane.read&&region.read);
}
}
void Arrangement::updateClipPluginOverlay(){
    if(owner.standaloneLive||owner.app.workspace()==mrs::desktop::Workspace::live||!owner.selectedClip){if(clipPluginOverlay)clipPluginOverlay->clear();return;}
    if(!clipPluginOverlay){
        clipPluginOverlay=std::make_unique<ClipPluginAutomationPanel>(owner);
        clipPluginOverlay->setOverlay(true);addChildComponent(*clipPluginOverlay);
        clipPluginOverlay->wheel=[this](const auto& e,const auto& w){mouseWheelMove(e.getEventRelativeTo(this),w);};
    }
    const auto p=owner.project();const auto c=std::ranges::find(p->clips,*owner.selectedClip,&mrs::Clip::id);
    if(c==p->clips.end()||clipInCollapsedFolder(*c)){clipPluginOverlay->clear();return;}
    const auto prefs=automationPrefs(owner.app.clip_automation_preferences(),c->id);
    const auto plug=resolvedPluginAutomation(*c,prefs);
    if(!prefs.visible||!plug){clipPluginOverlay->clear();return;}
    const auto rect=clipRect(*c);
    const auto area=rect.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);
    const auto bounds=area.toNearestInt().getIntersection({left,headerHeight(),getWidth()-left,getHeight()-headerHeight()});
    // Reserve the clip badge strip and title; the shared editor uses the remaining curve area.
    if(bounds.getWidth()<8||bounds.getHeight()<8){clipPluginOverlay->setVisible(false);return;}
    clipPluginOverlay->displayExisting(c->id,plug->target);
    clipPluginOverlay->setBounds(bounds);
    auto blocked=automationBadge(*p,*c,rect).toNearestInt();
    if(const auto riff=riffAdaptBadge(*p,*c,rect).toNearestInt();!riff.isEmpty())blocked=blocked.getUnion(riff);
    clipPluginOverlay->setBlocked(blocked.translated(-bounds.getX(),-bounds.getY()));
    clipPluginOverlay->setCutBoundary(rect.getCentreY()-bounds.getY());
    const auto id=c->id;const mrs::Timeline time(p->time,p->sample_rate);
    const auto start=mrs::clip_start(*c,time),duration=std::max<mrs::Sample>(1,mrs::clip_end(*c,time)-start);
    const auto source=c->midi?c->midi->source_offset:c->source_offset+(c->stretch?mrs::Sample(std::llround(c->stretch->window_begin)):0);
    const auto ratio=mrs::audio_time_ratio(*c);
    const auto isMidi=c->midi.has_value();const auto midiStart=isMidi?c->midi->start:0;
    clipPluginOverlay->setMapping([time,source,ratio,start,duration,isMidi,midiStart,rect,bounds](mrs::Tick t){
        if(isMidi){const auto tick=std::clamp<mrs::Tick>(midiStart+t-source,0,mrs::max_tick);return rect.getX()-bounds.getX()+float(double(time.to_samples(tick)-start)/duration*rect.getWidth());}
        return rect.getX()-bounds.getX()+float(double(t-source)*ratio/duration*rect.getWidth());
    },[this,time,source,ratio,start,isMidi,midiStart,bounds](float x){
        const auto sample=sampleAt(x+bounds.getX(),owner.snap);
        return isMidi?source+time.to_ticks(sample)-midiStart:source+static_cast<mrs::Sample>(std::llround(double(sample-start)/ratio));
    });
    clipPluginOverlay->onMenu=[this,id](auto point){automationMenu(id,point);};
    clipPluginOverlay->setVisible(true);clipPluginOverlay->toFront(false);playhead.toFront(false);
}
void Arrangement::toggleClipAutomation(const mrs::Id& id){
    const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
    if(c==p->clips.end())return;
    auto prefs=automationPrefs(owner.app.clip_automation_preferences(),id);
    if(!resolvedPluginAutomation(*c,prefs)){
        prefs.plugin_selected.reset();
        if(c->midi)prefs.selected=resolvedAutomation(*c->midi,prefs);
        else prefs.selected.reset();
        if(!prefs.selected&&!c->automation.empty())prefs.plugin_selected=c->automation.front().target;
        if(!prefs.selected&&!prefs.plugin_selected){owner.openClipEditor(id,false,true);return;}
    }
    prefs.visible=!prefs.visible;owner.app.set_clip_automation_preferences(id,std::move(prefs));owner.activateClip(id);owner.refresh();updateClipPluginOverlay();
}
void Arrangement::automationMenu(const mrs::Id& id,juce::Point<int> point){
    const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
    if(c==p->clips.end())return;
    const auto lanes=c->midi?mrs::midi_automation_lanes(c->midi->events):std::vector<mrs::MidiAutomationKey>{};
    const auto prefs=automationPrefs(owner.app.clip_automation_preferences(),id);
    const auto active=c->midi?resolvedAutomation(*c->midi,prefs):std::optional<mrs::MidiAutomationKey>{};
    const auto plugin=resolvedPluginAutomation(*c,prefs);
    const auto choices=clipParameterChoices(owner,id);
    std::vector<mrs::AutomationKey> usedPlugins;
    juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
    for(std::size_t i=0;i<lanes.size();++i)menu.addItem(int(i)+1,midi_automation::menuLabel(lanes[i]),true,active==lanes[i]);
    constexpr int pluginBase=10000;
    for(const auto& lane:c->automation){
        const auto choice=std::ranges::find(choices,lane.target,&ClipParameterChoice::key);
        auto title=choice==choices.end()?"Unavailable parameter":choice->group+" / "+choice->name;
        menu.addItem(pluginBase+int(usedPlugins.size()),title,true,prefs.plugin_selected==lane.target);
        usedPlugins.push_back(lane.target);
    }
    if(lanes.empty()&&usedPlugins.empty())menu.addItem(49000,"Open clip automation editor");
    constexpr int modeBase=51000;constexpr const char* modeNames[]{"Off","Read","Touch","Latch","Write"};
    if(active){menu.addSeparator();const auto mode=owner.app.midi_automation_mode(id,*active);for(int i=0;i<5;++i)menu.addItem(modeBase+i,modeNames[i],true,static_cast<int>(mode)==i);
        const auto mapping=owner.app.temporary_cc_label(id,*active);menu.addItem(52000,mapping.empty()?juce::String("Temporary MIDI Learn"):("MIDI Learn: "+label(mapping)));menu.addItem(52001,"Remove temporary MIDI assignment",!mapping.empty());}
    if(plugin){menu.addSeparator();const auto mode=owner.app.clip_plugin_automation_mode(id,plugin->target);
        for(int i=0;i<5;++i)menu.addItem(modeBase+i,modeNames[i],true,static_cast<int>(mode)==i);
        const auto mapping=owner.app.temporary_clip_plugin_cc_label(id,plugin->target);menu.addItem(52000,mapping.empty()?juce::String("Temporary MIDI Learn"):"MIDI Learn: "+label(mapping));menu.addItem(52001,"Remove temporary MIDI assignment",!mapping.empty());menu.addItem(49000,"Open clip automation editor");}
    auto color=std::make_shared<std::uint32_t>(active?prefs.color(*active):plugin?plugin->color:0x91bbee);
    constexpr int paletteId=50000;
    if(active||plugin){menu.addSeparator();auto palette=std::make_unique<MenuColourPalette>(owner.theme,*color,color,true,owner.assetSkin()!=nullptr);
        menu.addCustomItem(paletteId,std::move(palette),nullptr,"Automation color");}
    const auto store=owner.app.services().projects;juce::Component::SafePointer<Arrangement> safe(this);
    const auto activePlugin=plugin?std::optional<mrs::AutomationKey>{plugin->target}:std::nullopt;
    menu.showMenuAsync(studioPopupOptions(nullptr,point),[safe,store,id,lanes,active,activePlugin,usedPlugins,color](int result){
        if(!safe||!result)return;
        safe->owner.run([&]{
            if(store!=safe->owner.app.services().projects)throw std::runtime_error("Project changed; reopen automation menu");
            auto prefs=automationPrefs(safe->owner.app.clip_automation_preferences(),id);
            if(result==49000){safe->owner.openClipEditor(id,false,true);return;}
            if(result==52000&&active){safe->owner.app.learn_midi_automation(id,*active);safe->owner.message="Move MIDI controller...";safe->repaint();return;}
            if(result==52000&&activePlugin){safe->owner.app.learn_clip_plugin_automation(id,*activePlugin);safe->owner.message="Move MIDI controller...";safe->repaint();return;}
            if(result==52001){safe->owner.app.clear_temporary_cc();safe->repaint();return;}
            if(result>=modeBase&&result<modeBase+5&&active){safe->owner.app.set_midi_automation_mode(id,*active,static_cast<mrs::desktop::AutomationMode>(result-modeBase));prefs=automationPrefs(safe->owner.app.clip_automation_preferences(),id);}
            else if(activePlugin&&result>=modeBase&&result<modeBase+5){safe->owner.app.set_clip_plugin_automation_mode(id,*activePlugin,static_cast<mrs::desktop::AutomationMode>(result-modeBase));}
            else if(activePlugin&&result==paletteId){
                const auto p=safe->owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);if(c==p->clips.end())return;
                const auto at=std::ranges::find(c->automation,*activePlugin,&mrs::TrackAutomationLane::target);if(at==c->automation.end())return;
                auto lane=*at;if(result==paletteId)lane.color=*color;else lane.read=result==modeBase+1;
                safe->owner.app.set_clip_plugin_automation(id,std::move(lane));
            }
            else if(result==paletteId&&active){prefs.selected=active;prefs.colors[*active]=*color;}
            else if(result>=pluginBase&&static_cast<std::size_t>(result-pluginBase)<usedPlugins.size()){
                safe->clearAutomationSelection();prefs.plugin_selected=usedPlugins[static_cast<std::size_t>(result-pluginBase)];
            }
            else if(result>=1&&static_cast<std::size_t>(result)<=lanes.size()){
                safe->clearAutomationSelection();prefs.plugin_selected.reset();prefs.selected=lanes[static_cast<std::size_t>(result-1)];}
            else return;
            prefs.visible=true;safe->owner.app.set_clip_automation_preferences(id,std::move(prefs));safe->owner.activateClip(id);safe->owner.refresh();safe->updateClipPluginOverlay();
        });
    });
}
namespace {
float automationFraction(const mrs::AutomationKey& target,float v){
    return static_cast<float>(mrs::automation_fraction(target.kind,v));
}
float automationValue(const mrs::TrackAutomationLane& lane,float fraction){
    const auto value=static_cast<float>(mrs::automation_value(lane.target.kind,juce::jlimit(0.f,1.f,fraction)));
    return lane.steps?float(std::round(double(value)*lane.steps)/lane.steps):value;
}
}
std::optional<Arrangement::AutomationRow> Arrangement::automationRowAt(juce::Point<float> pt)const{
    if(pt.y<headerHeight()||pt.y>=getHeight())return {};
    for(const auto& row:automationRows){const auto y=headerHeight()+row.y-vertical;if(pt.y>=y&&pt.y<y+row.height)return row;}
    return {};
}
mrs::TrackAutomationLane Arrangement::automationLane(const AutomationRow& row)const{
    const auto p=owner.project();const auto t=std::ranges::find(p->tracks,row.track,&mrs::Track::id);
    if(t!=p->tracks.end()){const auto lane=std::ranges::find(t->automation,row.target,&mrs::TrackAutomationLane::target);if(lane!=t->automation.end())return *lane;}
    mrs::TrackAutomationLane lane;lane.target=row.target;lane.color=row.target==mrs::TrackAutomationTarget::volume?0x91bbee:0xe4b879;return lane;
}
juce::Point<float> Arrangement::automationPoint(const AutomationRow& row,const mrs::TrackAutomationPoint& pt)const{
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const float y=headerHeight()+row.y-vertical;
    return {float(left+double(time.to_samples(pt.tick))/p->sample_rate*pixelsPerSecond-horizontal),y+row.height-7.f-automationFraction(row.target,pt.value)*(row.height-14.f)};
}
std::optional<std::size_t> Arrangement::automationPointHit(const AutomationRow& row,const mrs::TrackAutomationLane& lane,juce::Point<float> pos)const{
    std::optional<std::size_t> hit;float best=8.f;const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const float y=headerHeight()+row.y-vertical;
    for(std::size_t i=0;i<lane.points.size();++i){const auto& pt=lane.points[i];const auto px=float(left+double(time.to_samples(pt.tick))/p->sample_rate*pixelsPerSecond-horizontal);if(px<pos.x-8)continue;if(px>pos.x+8)break;const auto py=y+row.height-7.f-automationFraction(row.target,pt.value)*(row.height-14.f);const auto d=pos.getDistanceFrom({px,py});if(d<best){best=d;hit=i;}}
    return hit;
}
juce::Point<float> Arrangement::automationCurvePosition(const AutomationRow& row,const mrs::TrackAutomationLane& lane,std::size_t point,float fraction)const{
    const auto& a=lane.points[point];const auto& b=lane.points[point+1];const auto x1=automationPoint(row,a).x,x2=automationPoint(row,b).x;
    const auto value=static_cast<float>(mrs::track_automation_curve(row.target.kind,a.value,b.value,a.bend,fraction,a.control_x));const float y=headerHeight()+row.y-vertical;
    return {x1+(x2-x1)*fraction,y+row.height-7.f-automationFraction(row.target,value)*(row.height-14.f)};
}
std::optional<Arrangement::AutomationCurveHit> Arrangement::automationCurveHit(const AutomationRow& row,const mrs::TrackAutomationLane& lane,juce::Point<float> pos)const{
    if(lane.steps||pos.x<left||automationPointHit(row,lane,pos))return {};
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const auto x=[&](const mrs::TrackAutomationPoint& pt){return float(left+double(time.to_samples(pt.tick))/p->sample_rate*pixelsPerSecond-horizontal);};
    const auto right=std::upper_bound(lane.points.begin(),lane.points.end(),pos.x,[&](float px,const auto& pt){return px<x(pt);});if(right==lane.points.begin()||right==lane.points.end())return {};
    const auto i=static_cast<std::size_t>(right-lane.points.begin()-1);const auto ax=x(lane.points[i]),bx=x(*right);if(bx<=ax||pos.x<=ax||pos.x>=bx)return {};
    const auto fraction=(pos.x-ax)/(bx-ax);if(automationCurvePosition(row,lane,i,fraction).getDistanceFrom(pos)<7.f)return AutomationCurveHit{row,i,fraction};
    return {};
}
juce::Rectangle<float> Arrangement::automationKnobRect(const AutomationRow& row)const{
    const float y=headerHeight()+row.y-vertical,side=std::min(32.f,float(row.height)-12.f);
    return {float(left-62),y+(row.height-side)*.5f,side,side};
}
float Arrangement::automationHeaderValue(const AutomationRow& row,const mrs::TrackAutomationLane& lane,float base)const{
    if(automationKnob&&automationKnob->row.track==row.track&&automationKnob->row.target==row.target)
        return automationValue(lane,automationKnob->fraction);
    if(row.missing)return base;
    if(const auto active=owner.app.automation_write_value(row.track,row.target))return *active;
    // The row catalogue is rebuilt on layout refresh, not on every knob commit.
    // An empty envelope must read the committed control rather than that stale base.
    if(lane.points.empty()||(!lane.read&&row.target.kind==mrs::TrackAutomationTarget::plugin))try{return owner.app.automation_control_value(row.track,row.target);}
    catch(const std::exception&){return base;}
    // The edit preview is the same envelope as the curve being painted. The
    // stopped playhead is a valid read position; no playback is needed.
    if(lane.read){const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
        return mrs::desktop::envelope_value(lane,time.to_ticks(owner.displayState().sample),base);}
    return base;
}
void Arrangement::beginAutomationKnob(AutomationRow row,bool capture,juce::Point<float> screen){
    finishAutomationKnob();if(row.missing||owner.app.recording())return;
    float value{};try{value=owner.app.automation_control_value(row.track,row.target);}catch(const std::exception& e){owner.message=label(e.what());repaint();return;}
    automationKnob=AutomationKnob{row,automationFraction(row.target,value),screen,capture,false,owner.displayState().playback==mrs::PlaybackState::playing,owner.app.services().projects};
    if(capture){
        grabKeyboardFocus();setMouseCursor(juce::MouseCursor::NoCursor);
        automationKnob->screen=localPointToGlobal(automationKnobRect(row).getCentre());
        juce::Desktop::getInstance().getMainMouseSource().setScreenPosition(automationKnob->screen);
    }
    repaint();
}
void Arrangement::moveAutomationKnob(juce::Point<float> screen){
    if(!automationKnob)return;auto& state=*automationKnob;
    if(state.project!=owner.app.services().projects){finishAutomationKnob(false);return;}
    const auto delta=screen-state.screen;if(std::abs(delta.x)+std::abs(delta.y)<.5f)return;
    const auto next=std::clamp(state.fraction+(delta.x-delta.y)/240.f,0.f,1.f);
    if(next!=state.fraction){
        state.fraction=next;state.moved=true;
        const auto lane=automationLane(state.row);
        try{owner.app.set_automation_control(state.row.track,state.row.target,automationValue(lane,next),false);}
        catch(const std::exception& e){owner.message=label(e.what());finishAutomationKnob(false);return;}
    }
    if(state.captured)juce::Desktop::getInstance().getMainMouseSource().setScreenPosition(state.screen);
    else state.screen=screen;
    repaint();
}
void Arrangement::finishAutomationKnob(bool commit){
    if(!automationKnob)return;const auto state=*automationKnob;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    if(state.project==owner.app.services().projects)try{
        if(state.moved&&commit){
            if(state.wasPlaying&&owner.displayState().playback!=mrs::PlaybackState::playing){owner.app.release_automation_touch(state.row.track,state.row.target);}
            else owner.app.set_automation_control(state.row.track,state.row.target,automationValue(automationLane(state.row),state.fraction),true);
        }else {owner.app.release_automation_touch(state.row.track,state.row.target);if(!state.wasPlaying)owner.app.cancel_mix_preview();}
    }catch(const std::exception& e){owner.message=label(e.what());}
    automationKnob.reset();repaint();
}
void Arrangement::pollAutomationKnob(){
    if(!automationKnob)return;
    if(automationKnob->project!=owner.app.services().projects||!isShowing()){finishAutomationKnob(false);return;}
    const bool playing=owner.displayState().playback==mrs::PlaybackState::playing;
    if(automationKnob->wasPlaying&&!playing){finishAutomationKnob();return;}
    if(playing)automationKnob->wasPlaying=true;
    if(automationKnob->captured)moveAutomationKnob(juce::Desktop::getInstance().getMainMouseSource().getScreenPosition());
}
void Arrangement::paintTrackAutomation(juce::Graphics& g){
    const auto p=owner.project();mrs::Timeline time(p->time,p->sample_rate);
    g.saveState();g.reduceClipRegion(0,headerHeight(),getWidth(),getHeight()-headerHeight());
    const auto x=[&](mrs::Tick t){return static_cast<float>(left+double(time.to_samples(t))/p->sample_rate*pixelsPerSecond-horizontal);};
    for(const auto& row:automationRows){
        const float y=headerHeight()+row.y-vertical;if(y+row.height<=headerHeight()||y>=getHeight())continue;
        const auto lane=automationDrag&&automationDrag->row.track==row.track&&automationDrag->row.target==row.target?automationDrag->lane:owner.app.automation_write_lane(row.track,row.target).value_or(automationLane(row));
        const auto t=std::ranges::find(p->tracks,row.track,&mrs::Track::id);if(t==p->tracks.end())continue;
        const float base=row.target==mrs::TrackAutomationTarget::volume?t->mix.gain:row.target==mrs::TrackAutomationTarget::pan?t->mix.pan:row.base;
        const auto py=[&](float v){return y+row.height-7.f-automationFraction(row.target,v)*(row.height-14.f);};
        const auto color=juce::Colour(0xff000000u|lane.color);
        g.setColour(juce::Colour(panel));g.fillRect(0.f,y,float(left-5),float(row.height-1));
        g.setColour(color);g.fillRoundedRectangle(8.f,y+10.f,9.f,9.f,2.f);g.setFont(Theme::detailFont());
        g.drawText(row.title,23,int(y+2),left-56,23,juce::Justification::centredLeft);
        const auto mode=owner.app.automation_mode(row.track,row.target);const bool taking=owner.app.automation_write_value(row.track,row.target).has_value();
        constexpr std::array<const char*,5> modeNames{"Off","Read","Touch","Latch","Write"};
        owner.theme.drawAutomationModeGlyph(g,{8.f,y+26.f,12.f,12.f},static_cast<int>(mode));
        g.setColour(taking?juce::Colours::red:juce::Colour(secondaryText));
        g.drawText(row.missing?"Unavailable":modeNames[static_cast<std::size_t>(mode)],23,int(y+25),100,16,juce::Justification::centredLeft);
        const bool captured=automationKnob&&automationKnob->row.track==row.track&&automationKnob->row.target==row.target;
        const auto headerValue=automationHeaderValue(row,lane,base);
        const auto fraction=automationFraction(row.target,headerValue);
        ConceptSkin::pan(g,automationKnobRect(row).reduced(2),fraction,!row.missing,captured);
        auto learned=owner.app.temporary_cc_label(row.track,row.target);
        if(owner.app.learning_control(row.track,row.target))learned="Move CC...";
        else if(const auto b=std::ranges::find(t->control.bindings,row.target,&mrs::MidiBinding::target);b!=t->control.bindings.end()){
            const bool active=t->control.port==b->port&&(t->control.channel<0||t->control.channel==b->channel);
            learned=(active?"CC":"Off CC")+std::to_string(b->cc)+" / ch "+std::to_string(b->channel+1);
        }
        if(captured&&automationKnob->captured){g.setColour(juce::Colour(ConceptSkin::selection));g.drawText("Captured · Esc / Stop",75,int(y+25),left-149,16,juce::Justification::centredLeft);}
        else if(!learned.empty()){g.setColour(juce::Colour(ConceptSkin::selection));g.drawText(label(learned),75,int(y+25),left-149,16,juce::Justification::centredLeft);}
        // Small close glyph: hides the view only. Restore from the track's automation menu.
        g.setColour(juce::Colour(secondaryText));const auto closeX=float(left-18);g.drawLine(closeX-4,y+9,closeX+4,y+17,1.3f);g.drawLine(closeX+4,y+9,closeX-4,y+17,1.3f);
        g.setColour(juce::Colour(panel).withAlpha(.35f));g.fillRect(float(left),y,float(getWidth()-left),float(row.height-1));
        g.setColour(juce::Colour(separatorColour));g.drawHorizontalLine(int(y+row.height-1),0.f,float(getWidth()));
        g.saveState();g.reduceClipRegion(left,int(y),getWidth()-left,row.height);
        g.setColour(color.withAlpha(lane.read?.9f:.35f));
        if(lane.points.empty()){g.drawHorizontalLine(int(py(headerValue)),float(left),float(getWidth()));}
        else{
            const auto first=lane.points.front(),last=lane.points.back();g.drawLine(float(left),py(first.value),x(first.tick),py(first.value),1.4f);
            for(std::size_t i=0;i+1<lane.points.size();++i){const auto& a=lane.points[i];const auto& b=lane.points[i+1];const auto ax=x(a.tick),bx=x(b.tick);if(bx<=ax||bx<left||ax>getWidth())continue;
                if(lane.steps){g.drawLine(ax,py(a.value),bx,py(a.value),1.4f);g.drawLine(bx,py(a.value),bx,py(b.value),1.4f);continue;}
                const auto from=std::max(float(left),ax),to=std::min(float(getWidth()),bx);const auto drawY=[&](float px){return py(static_cast<float>(mrs::track_automation_curve(row.target.kind,a.value,b.value,a.bend,(px-ax)/(bx-ax),a.control_x)));};
                juce::Path path;path.startNewSubPath(from,drawY(from));for(float px=from+1;px<to;px+=1)path.lineTo(px,drawY(px));path.lineTo(to,drawY(to));g.strokePath(path,juce::PathStrokeType(1.4f));}
            g.drawLine(x(last.tick),py(last.value),float(getWidth()),py(last.value),1.4f);
            for(const auto& pt:lane.points){const auto px=x(pt.tick);g.setColour(selectedAutomationRow&&selectedAutomationRow->track==row.track&&selectedAutomationRow->target==row.target&&selectedAutomationTicks.contains(pt.tick)?juce::Colours::white:color.withAlpha(lane.read?.9f:.35f));if(px>=left-4&&px<getWidth()+4)g.fillEllipse(px-3.5f,py(pt.value)-3.5f,7,7);}
        }
        g.restoreState();
    }
    if(automationDrag&&!automationDrag->curve){
        const auto& dragState=*automationDrag;
        const auto v=dragState.lane.points[dragState.point].value;
        const auto& row=dragState.row;
        const auto label=row.target.kind==mrs::TrackAutomationTarget::plugin?
            (dragState.lane.steps==1?juce::String(v>=.5f?"On":"Off"):
             juce::String(double(row.minimum)+(row.maximum-row.minimum)*double(v),3)):
            row.target!=mrs::TrackAutomationTarget::pan?
            (v>0?juce::String(20.*std::log10(v),2)+" dB":juce::String("-inf dB")):
            juce::String(juce::roundToInt(std::abs(v)*100))+(v<0?"% L":v>0?"% R":"%");
        drawAutomationValue(g,getLocalBounds().withTrimmedTop(headerHeight()),automationPoint(row,dragState.lane.points[dragState.point]),label);
    }
    g.restoreState();
}
bool Arrangement::automationMouseDown(const juce::MouseEvent& e){
    const auto row=automationRowAt(e.position);if(!row)return false;
    automationHover.reset();
    const auto p=owner.project();mrs::Timeline time(p->time,p->sample_rate);auto lane=automationLane(*row);const auto original=lane;
    const float y=headerHeight()+row->y-vertical;
    if(e.x<left&&e.mods.isLeftButtonDown()){
        if(e.position.y>=y+row->height-5.f){automationResize=AutomationResize{*row,e.getScreenY(),row->height};setMouseCursor(juce::MouseCursor::UpDownResizeCursor);return true;}
        if(automationKnobRect(*row).contains(e.position)){beginAutomationKnob(*row,false,e.getScreenPosition().toFloat());return true;}
        if(e.x>=left-30&&e.x<left-5&&e.position.y<y+25){owner.run([&]{owner.app.set_track_automation_view(row->track,row->target,false,lane.height);});return true;}
    }
    const auto hit=automationPointHit(*row,lane,e.position);
    if(e.mods.isRightButtonDown()){trackAutomationMenu(*row,e.getScreenPosition(),hit);return true;}
    if(e.x<left)return true; // Left header clicks may only resize or hide the lane.
    if(!e.mods.isLeftButtonDown()||owner.app.recording())return true;
    if(e.getNumberOfClicks()>1)return true; // double-click handler owns deletion
    if(!hit&&lane.steps&&(e.mods.isCtrlDown()||e.mods.isAltDown()))return true;
    if(!hit&&!e.mods.isShiftDown()&&(e.mods.isCtrlDown()||e.mods.isAltDown()))if(const auto curve=automationCurveHit(*row,lane,e.position)){
        if(e.mods.isAltDown()){lane.points[curve->point].bend=0;lane.points[curve->point].control_x=(row->target==mrs::TrackAutomationTarget::volume||row->target.kind==mrs::TrackAutomationTarget::send)?.5f:0.f;owner.run([&]{owner.app.set_track_automation(row->track,std::move(lane));});return true;}
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        automationDrag=AutomationDrag{*row,lane,original,curve->point,curve->fraction,e.position,true,false};repaint();return true;
    }
    if(!hit&&e.mods.isCtrlDown()){
        selectedEnvelopeClip.reset();selectedEnvelopePoints.clear();
        if(!selectedAutomationRow||selectedAutomationRow->track!=row->track||selectedAutomationRow->target!=row->target){selectedAutomationRow=*row;selectedAutomationTicks.clear();}
        automationMarquee=AutomationMarquee{*row,{},{},e.position,{e.position,e.position},selectedAutomationTicks,{}};repaint();return true;
    }
    if(!hit&&!automationCurveHit(*row,lane,e.position)){
        clearAutomationSelection();
        pendingAutomationClick=PendingAutomationClick{*row,e.position,!e.mods.isShiftDown()};
        repaint();return true;
    }
    if(hit){selectedEnvelopeClip.reset();selectedEnvelopePoints.clear();if(!selectedAutomationRow||selectedAutomationRow->track!=row->track||selectedAutomationRow->target!=row->target){selectedAutomationRow=*row;selectedAutomationTicks.clear();}std::erase_if(selectedAutomationTicks,[&](mrs::Tick t){return std::ranges::find(lane.points,t,&mrs::TrackAutomationPoint::tick)==lane.points.end();});const auto tick=lane.points[*hit].tick;if(e.mods.isCtrlDown()){if(!selectedAutomationTicks.erase(tick))selectedAutomationTicks.insert(tick);repaint();return true;}if(!selectedAutomationTicks.contains(tick))selectedAutomationTicks={tick};}else clearAutomationSelection();
    auto index=hit;bool created=false;const auto tick=time.to_ticks(sampleAt(e.position.x,!e.mods.isShiftDown()));
    if(!index){if(lane.points.size()>=8192)return true;auto at=std::lower_bound(lane.points.begin(),lane.points.end(),tick,[](const auto& pt,mrs::Tick t){return pt.tick<t;});index=static_cast<std::size_t>(at-lane.points.begin());if(at==lane.points.end()||at->tick!=tick){lane.points.insert(at,{tick,automationValue(lane,(y+row->height-7.f-e.position.y)/(row->height-14.f))});created=true;}}
    automationDrag=AutomationDrag{*row,std::move(lane),original,*index,0.f,e.position,false,created};automationDrag->anchor=automationDrag->lane.points[*index];selectedAutomationRow=*row;
    if(hit&&selectedAutomationTicks.size()>1){for(const auto& item:original.points)if(selectedAutomationTicks.contains(item.tick))automationDrag->group.push_back(item);}
    else selectedAutomationTicks={automationDrag->anchor->tick};
    repaint();return true;
}
void Arrangement::updateAutomationDrag(const juce::MouseEvent& e){
    if(!automationDrag)return;auto& gesture=*automationDrag;const auto p=owner.project();mrs::Timeline time(p->time,p->sample_rate);auto& points=gesture.lane.points;
    const auto y=headerHeight()+gesture.row.y-vertical;
    if(gesture.curve){
        if(e.position.getDistanceFrom(gesture.origin)<2.f){
            points[gesture.point]=gesture.original.points[gesture.point];repaint();return;
        }
        const auto& a=gesture.original.points[gesture.point];const auto& b=gesture.original.points[gesture.point+1];
        const float width=automationPoint(gesture.row,b).x-automationPoint(gesture.row,a).x;
        if(width<=0)return;
        const auto target=gesture.row.target;
        const auto start=(gesture.origin.x-automationPoint(gesture.row,a).x)/width;
        if(start<=0||start>=1)return;
        const auto dx=(e.position.x-gesture.origin.x)/width;
        const auto base=mrs::track_automation_curve(target.kind,a.value,b.value,a.bend,start,a.control_x);
        const auto bend=dragAutomationBend(automationFraction(target,a.value),automationFraction(target,b.value),
            mrs::automation_fraction(target.kind,base),a.control_x,start,dx,(gesture.origin.y-e.position.y)/(gesture.row.height-14.f));
        gesture.fraction=std::clamp(start+dx,.01f,.99f);
        points[gesture.point].bend=bend.depth;points[gesture.point].control_x=bend.x;repaint();return;
    }
    if(gesture.group.size()>1&&gesture.anchor){
        points=gesture.original.points;gesture.point=std::ranges::find(points,gesture.anchor->tick,&mrs::TrackAutomationPoint::tick)-points.begin();const auto delta=time.to_ticks(sampleAt(juce::jmax(float(left),e.position.x),!e.mods.isShiftDown()))-gesture.anchor->tick;
        const double dv=(gesture.origin.y-e.position.y)/(gesture.row.height-14.f);
        if(gesture.origin.getDistanceFrom(e.position)<2.f){selectedAutomationTicks.clear();for(const auto& item:gesture.group)selectedAutomationTicks.insert(item.tick);repaint();return;}
        selectedAutomationTicks=placeTrackAutomationGroup(points,gesture.group,gesture.row.target.kind,gesture.lane.steps,delta,dv,false);
        const auto anchorTick=*selectedAutomationTicks.begin()+(gesture.anchor->tick-gesture.group.front().tick);
        const auto first=std::ranges::find(points,anchorTick,&mrs::TrackAutomationPoint::tick);
        gesture.point=static_cast<std::size_t>(first-points.begin());repaint();return;
    }
    if(!gesture.created&&e.position.getDistanceFrom(gesture.origin)<2.f){points=gesture.original.points;if(gesture.anchor){gesture.point=std::ranges::find(points,gesture.anchor->tick,&mrs::TrackAutomationPoint::tick)-points.begin();selectedAutomationTicks={gesture.anchor->tick};}repaint();return;}
    auto tick=time.to_ticks(sampleAt(juce::jmax(float(left),e.position.x),!e.mods.isShiftDown()));
    if(!gesture.anchor)return;auto moved=*gesture.anchor;
    moved.tick=std::clamp(tick,mrs::Tick{0},mrs::max_tick);moved.value=automationValue(gesture.lane,(y+gesture.row.height-7.f-e.position.y)/(gesture.row.height-14.f));
    points=gesture.original.points;if(gesture.created)points.push_back(*gesture.anchor);
    gesture.point=sweepTrackAutomation(points,*gesture.anchor,moved,gesture.row.target==mrs::TrackAutomationTarget::volume||gesture.row.target.kind==mrs::TrackAutomationTarget::send);selectedAutomationTicks={moved.tick};repaint();
}
void Arrangement::automationDoubleClick(const juce::MouseEvent& e){
    const auto row=automationRowAt(e.position);if(!row||e.x<left||!e.mods.isLeftButtonDown()||owner.app.recording())return;
    automationDrag.reset();automationHover.reset();clearAutomationSelection();setMouseCursor(juce::MouseCursor::NormalCursor);auto lane=automationLane(*row);if(const auto hit=automationPointHit(*row,lane,e.position)){lane.points.erase(lane.points.begin()+*hit);owner.run([&]{owner.app.set_track_automation(row->track,std::move(lane));});}repaint();
}
void Arrangement::trackAutomationMenu(AutomationRow row,juce::Point<int> position,std::optional<std::size_t> point){
    const auto lane=automationLane(row);juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
    const auto mode=owner.app.automation_mode(row.track,row.target);
    constexpr std::array<const char*,5> modeNames{"Off","Read","Touch","Latch","Write"};
    const bool stopped=owner.displayState().playback!=mrs::PlaybackState::playing&&!owner.app.recording();
    for(std::size_t i=0;i<modeNames.size();++i)menu.addItem(10+static_cast<int>(i),modeNames[i],stopped&&(!row.missing||i<2),static_cast<std::size_t>(mode)==i);
    const auto learned=owner.app.temporary_cc_label(row.track,row.target);
    menu.addSeparator();menu.addItem(20,"Capture pointer",!row.missing&&!owner.app.recording());
    const auto project=owner.project();
    const auto t=std::ranges::find(project->tracks,row.track,&mrs::Track::id);
    const bool persistent=t!=project->tracks.end()&&t->kind==mrs::TrackKind::audio&&!t->control.port.empty()&&
        (row.target.kind!=mrs::TrackAutomationTarget::plugin||std::ranges::any_of(t->inserts,[&](const auto& fx){
            return fx.id==row.target.instance&&fx.kind==mrs::InsertKind::vst3;
        }));
    if(persistent){
        const bool assigned=std::ranges::find(t->control.bindings,row.target,&mrs::MidiBinding::target)!=t->control.bindings.end();
        menu.addItem(21,owner.app.learning_control(row.track,row.target)?"Cancel MIDI Learn":
                        assigned?"Reassign MIDI CC":"MIDI Learn",!row.missing);
        if(assigned)menu.addItem(23,"Remove MIDI assignment");
    }else menu.addItem(21,learned.empty()?juce::String("Temporary MIDI Learn"):("Temporary MIDI Learn: "+label(learned)),!row.missing);
    if(!learned.empty())menu.addItem(22,"Remove temporary MIDI assignment");
    menu.addSeparator();menu.addItem(2,"Delete point",point.has_value()&&stopped);menu.addItem(3,"Clear envelope",!lane.points.empty()&&stopped);
    auto color=std::make_shared<std::uint32_t>(lane.color);menu.addSeparator();menu.addCustomItem(4,std::make_unique<MenuColourPalette>(owner.theme,*color,color,true,owner.assetSkin()!=nullptr),nullptr,"Automation color");
    const auto store=owner.app.services().projects;juce::Component::SafePointer<Arrangement> safe(this);
    menu.showMenuAsync(studioPopupOptions(nullptr,position),[safe,store,row,lane,point,color](int result){if(!safe||!result)return;safe->owner.run([&]{if(store!=safe->owner.app.services().projects||safe->automationLane(row)!=lane)throw std::runtime_error("Automation changed; reopen menu");auto next=lane;if(result==20){safe->beginAutomationKnob(row,true,safe->localPointToGlobal(safe->automationKnobRect(row).getCentre()));return;}else if(result==21){
            const auto cancel=safe->owner.app.learning_control(row.track,row.target);
            safe->owner.app.learn_track_automation(row.track,row.target);
            safe->owner.message=cancel?"MIDI Learn cancelled":"Move MIDI controller...";
            safe->repaint();return;
        }else if(result==23){
            const auto p=safe->owner.project();
            const auto track=std::ranges::find(p->tracks,row.track,&mrs::Track::id);
            if(track==p->tracks.end())return;
            auto config=track->control;
            std::erase_if(config.bindings,[&](const auto& b){return b.target==row.target;});
            safe->owner.app.set_midi_control(row.track,std::move(config));
            safe->repaint();return;
        }else if(result==22){safe->owner.app.clear_temporary_cc();safe->repaint();return;}else if(result>=10&&result<=14){safe->owner.app.set_automation_mode(row.track,row.target,static_cast<mrs::desktop::AutomationMode>(result-10));safe->owner.refresh(true);return;}else if(result==2&&point&&*point<next.points.size())next.points.erase(next.points.begin()+*point);else if(result==3)next.points.clear();else if(result==4)next.color=*color;else return;safe->owner.app.set_track_automation(row.track,std::move(next));});});
}
int Arrangement::edgeAt(const mrs::Clip& c,juce::Point<float> point) const{
    const auto r=clipRect(c);if(clipInCollapsedFolder(c)||!r.contains(point))return 0;
    const auto l=point.x-r.getX(),right=r.getRight()-point.x;
    return std::min(l,right)<7.f?(l<=right?-1:1):0;
}
std::optional<mrs::Id> Arrangement::clipAt(juce::Point<float> point) const{
    if(point.x<left||point.y<headerHeight())return {};
    const auto p=owner.project();
    // Match paint order: selected clips on top, then reverse insertion order.
    for(bool selected:{true,false})for(auto i=p->clips.rbegin();i!=p->clips.rend();++i){const bool active=i->id==owner.selectedClip||owner.selectedClips.contains(i->id.value);if(active==selected&&clipRect(*i).contains(point))return i->id;}
    return {};
}
namespace {
struct FadeGeometry {
    juce::Rectangle<float> bounds;
    float width;
    int curve;
    bool right;

    FadeGeometry(const mrs::Clip& clip,juce::Rectangle<float> rect,bool fadeOut)
        :bounds(rect),width(static_cast<float>(static_cast<double>(fadeOut?clip.fade_out:clip.fade_in)/clip.length*rect.getWidth())),
         curve(fadeOut?clip.fade_curves.out:clip.fade_curves.in),right(fadeOut){}

    float x(float offset) const {return right?bounds.getRight()-offset:bounds.getX()+offset;}
    float height() const {return bounds.getHeight()-28.f;}
    juce::Point<float> point(float progress) const {
        return {x(progress*width),bounds.getBottom()-2.f-height()*mrs::fade_curve_gain(progress,curve)};
    }
    juce::Point<float> lengthHandle() const {
        return {x(juce::jlimit(6.f,juce::jmax(6.f,bounds.getWidth()-6.f),width)),bounds.getY()+26.f};
    }
    bool shapeVisible() const {return width>=24.f&&height()>=18.f;}
};
struct FadeHit {bool right{},shape{};};
std::optional<FadeHit> fadeHit(const mrs::Clip& clip,juce::Rectangle<float> rect,juce::Point<float> pointer,bool showShape,bool endOnly){
    if(rect.getWidth()<24.f)return {};
    const FadeGeometry in(clip,rect,false),out(clip,rect,true);
    const auto lengthIn=pointer-in.lengthHandle(),lengthOut=pointer-out.lengthHandle();
    const bool hitIn=!endOnly&&std::abs(lengthIn.x)<=5.f&&std::abs(lengthIn.y)<=5.f;
    const bool hitOut=std::abs(lengthOut.x)<=5.f&&std::abs(lengthOut.y)<=5.f;
    if(hitIn||hitOut)return FadeHit{hitOut&&(!hitIn||std::abs(lengthOut.x)<std::abs(lengthIn.x)),false};
    if(showShape){
        const auto shapeIn=!endOnly&&in.shapeVisible()?pointer.getDistanceFrom(in.point(.5f)):100.f;
        const auto shapeOut=out.shapeVisible()?pointer.getDistanceFrom(out.point(.5f)):100.f;
        if(std::min(shapeIn,shapeOut)<=6.f)return FadeHit{shapeOut<shapeIn,true};
    }
    return {};
}
}
bool Arrangement::rangeZone(const mrs::Clip& c,const juce::MouseEvent& e) const{
    if(owner.standaloneLive||owner.knifeMode||owner.app.recording()||e.mods.isAnyModifierKeyDown()||
       clipInCollapsedFolder(c)||edgeAt(c,e.position)||e.position.y>=clipRect(c).getCentreY())return false;
    // The badges and envelope have priority; the remaining upper half is the
    // same range/cut surface for MIDI and audio.
    const auto p=owner.project();const auto rect=clipRect(c);
    if(automationBadge(*p,c,rect).contains(e.position)||riffAdaptBadge(*p,c,rect).contains(e.position))return false;
    return true;
}
mrs::Sample Arrangement::rangePoint(const mrs::Clip& c,float x) const{
    const auto p=owner.project();
    const mrs::Timeline time(p->time,p->sample_rate);
    const auto start=mrs::clip_start(c,time);
    return std::clamp(sampleAt(x)-start,mrs::Sample{0},mrs::clip_end(c,time)-start);
}
void Arrangement::mouseMove(const juce::MouseEvent& e){
    if(automationKnob&&automationKnob->captured){moveAutomationKnob(e.getScreenPosition().toFloat());return;}
    const bool hadAutomationHover=automationHover.has_value();automationHover.reset();if(const auto row=automationRowAt(e.position)){const float y=headerHeight()+row->y-vertical;
        if(e.x<left&&e.position.y>=y+row->height-5){setTooltip("Drag to resize automation lane");setMouseCursor(juce::MouseCursor::UpDownResizeCursor);}
        else if(automationKnobRect(*row).contains(e.position)){setTooltip("Automation value; right-click to capture pointer or MIDI Learn");setMouseCursor(juce::MouseCursor::UpDownResizeCursor);}
        else if(e.x>=left-30&&e.x<left-5&&e.position.y<y+25){setTooltip("Hide automation lane; restore from track automation menu");setMouseCursor(juce::MouseCursor::PointingHandCursor);}
        else if(e.x>=left&&(automationHover=automationCurveHit(*row,automationLane(*row),e.position))){setTooltip("Click to add; Ctrl-drag to bend; Alt-click to straighten");setMouseCursor(juce::MouseCursor::NormalCursor);}
        else{setTooltip(e.x<left?"Right-click for automation settings":"Click to add; double-click a point to delete");setMouseCursor(juce::MouseCursor::NormalCursor);}repaint();return;}
    if(hadAutomationHover)repaint();
    if(!owner.standaloneLive&&e.x>=left&&e.y>=0&&e.y<20){
        setTooltip("Click to seek. Shift-drag to select a loop range.");
        setMouseCursor(e.mods.isShiftDown()&&!owner.app.recording()?juce::MouseCursor::CrosshairCursor:juce::MouseCursor::NormalCursor);
        return;
    }
    if(!owner.assetSkin())setTooltip({});
    if(owner.assetSkin()){juce::String text;if(const auto id=clipAt(e.position)){const auto project=owner.project();for(const auto& clip:project->clips)if(clip.id==*id){text=label(clip.name)+(clip.midi?" — MIDI":" — Audio");break;}}setTooltip(text);}
    if(owner.knifeMode){setMouseCursor(juce::MouseCursor::CrosshairCursor);return;}
    if(owner.app.recording()){setMouseCursor(juce::MouseCursor::NormalCursor);return;}
    if(const auto id=clipAt(e.position)){
        const auto p=owner.project();const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==*id;});
        if(!e.mods.isAnyModifierKeyDown()&&automationBadge(*p,*c,clipRect(*c)).contains(e.position)){
            setTooltip("Automation: click to show/hide; right-click to select lane or color");
            setMouseCursor(juce::MouseCursor::PointingHandCursor);return;
        }
        if(!e.mods.isAnyModifierKeyDown()&&riffAdaptBadge(*p,*c,clipRect(*c)).contains(e.position)){
            setTooltip(c->midi->riff_adapt_enabled?"Disable Riff Adapt (Ctrl+G)":"Enable Riff Adapt (Ctrl+G)");
            setMouseCursor(juce::MouseCursor::PointingHandCursor);return;
        }
        if(!c->midi&&!clipInCollapsedFolder(*c)&&!e.mods.isAnyModifierKeyDown()&&
           (!owner.standaloneLive||owner.app.engine()->state().playback!=mrs::PlaybackState::playing)){
            const bool selected=c->id==owner.selectedClip||owner.selectedClips.contains(c->id.value);
            const auto target=fadeHit(*c,clipRect(*c),e.position,selected&&!owner.standaloneLive,p->freeze_for(c->track)!=nullptr);
            if(target){
                setTooltip(target->shape?"Drag up or down to change the fade curve":"Drag left or right to set the fade length");
                setMouseCursor(target->shape?juce::MouseCursor::UpDownResizeCursor:juce::MouseCursor::LeftRightResizeCursor);
                return;
            }
        }
        if(clipEnvelopeDown(e,false,true)){setMouseCursor(juce::MouseCursor::NormalCursor);return;}
        const auto edge=edgeAt(*c,e.position);
        if(rangeZone(*c,e)){setMouseCursor(juce::MouseCursor::CrosshairCursor);return;}
        // JUCE also sends a mouse move at the current position on modifier changes.
        const bool stretch=edge&&e.mods.isAltDown()&&!e.mods.isCtrlDown()&&!c->midi&&!owner.standaloneLive
            &&owner.app.engine()->state().playback!=mrs::PlaybackState::playing;
        setMouseCursor(edge?bracketCursor(edge>0,stretch):juce::MouseCursor(juce::MouseCursor::NormalCursor));
    }else setMouseCursor(juce::MouseCursor::NormalCursor);
}
void Arrangement::mouseExit(const juce::MouseEvent&){if(automationKnob&&automationKnob->captured)return;automationHover.reset();repaint();setTooltip({});if(!drag&&!stretchDrag)setMouseCursor(juce::MouseCursor::NormalCursor);}
void Arrangement::updateStretchDrag(float x,bool useSnap){
    auto& gesture=*stretchDrag;
    const auto& clip=gesture.original;
    gesture.preview=clip;
    if(x==gesture.originX||owner.app.services().projects!=gesture.store||gesture.store->state().revision!=gesture.revision)return;
    const auto rate=owner.project()->sample_rate;
    const auto fixed=gesture.edge<0?clip.start+clip.length:clip.start;
    const auto initial=gesture.edge<0?clip.start:clip.start+clip.length;
    const auto delta=std::llround((x-gesture.originX)/pixelsPerSecond*rate);
    auto endpoint=std::clamp<mrs::Sample>(initial+delta,0,mrs::max_sample);
    if(useSnap)endpoint=snapSample(endpoint);
    const auto available=gesture.edge<0?fixed:mrs::max_sample-fixed;
    const auto wanted=std::clamp<mrs::Sample>(gesture.edge<0?fixed-endpoint:endpoint-fixed,1,available);
    if(wanted==clip.length)return;
    const auto span=clip.stretch?clip.stretch->window_end-clip.stretch->window_begin:static_cast<double>(clip.length);
    auto parameters=clip.stretch?clip.stretch->parameters:mrs::stretch::Parameters{};
    const bool drums=gesture.backend==mrs::stretch::Backend::drums;
    const double lo=drums?.25:.125;
    const double hi=std::min({drums?4.:8.,available/span,static_cast<double>(mrs::max_sample)/mrs::audio_source_span(clip)});
    if(hi<lo)return;
    parameters.enabled=true;
    parameters.duration_ratio=std::clamp(wanted/span,lo,hi);
    if(!mrs::stretch::supports(gesture.backend,parameters))return;
    auto preview=clip;
    try {
        mrs::stretch_audio_source(preview,parameters,gesture.edge<0?mrs::StretchAnchor::end:mrs::StretchAnchor::start);
    } catch(const std::invalid_argument&) {
        // Rounding two source-window boundaries can produce an empty or out-of-bounds clip.
        return;
    }
    if(preview.length!=clip.length)gesture.preview=std::move(preview);
}
void Arrangement::updateTrim(mrs::Sample delta,bool useSnap){
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    if(drag->midi){const auto& m=*drag->midi;auto tick=time.to_ticks(std::max(mrs::Sample{0},(trim<0?drag->start:drag->start+drag->length)+delta));
        if(useSnap)tick=snapTick(tick);
        if(trim<0){mrs::Tick prefix=mrs::max_tick;for(const auto& n:m.notes)prefix=std::min(prefix,mrs::max_tick-n.start-n.length);for(const auto& e:m.events)prefix=std::min(prefix,mrs::max_tick-e.start);tick=std::clamp(tick,std::max(mrs::Tick{0},m.start-m.source_offset-prefix),m.start+m.length-1);}
        else tick=std::clamp(tick,m.start+1,std::min(mrs::max_tick,m.start+mrs::max_tick-m.source_offset));
        trimStart=trim<0?time.to_samples(tick):drag->start;trimEnd=trim>0?time.to_samples(tick):drag->start+drag->length;
    }else{
        auto sample=std::max(mrs::Sample{0},(trim<0?drag->start:drag->start+drag->length)+delta);
        if(useSnap)sample=snapSample(sample);
        trimStart=trim<0?std::clamp(sample,std::max(mrs::Sample{0},drag->start-mrs::audio_output_offset(*drag)),drag->start+drag->length-1):drag->start;
        trimEnd=trim>0?std::clamp(sample,drag->start+1,std::min(mrs::max_sample,drag->start+(drag->stretch?mrs::audio_output_extent(*drag):dragSourceFrames)-mrs::audio_output_offset(*drag))):drag->start+drag->length;
    }
    auto sharedDelta=trim<0?trimStart-drag->start:trimEnd-drag->start-drag->length;
    mrs::Sample low=-mrs::max_sample,high=mrs::max_sample;
    for(const auto& c:dragGroup){const auto start=mrs::clip_start(c,time),end=mrs::clip_end(c,time);
        if(c.midi){const auto& m=*c.midi;if(trim<0){mrs::Tick prefix=mrs::max_tick;for(const auto& n:m.notes)prefix=std::min(prefix,mrs::max_tick-n.start-n.length);for(const auto& e:m.events)prefix=std::min(prefix,mrs::max_tick-e.start);low=std::max(low,time.to_samples(std::max(mrs::Tick{0},m.start-m.source_offset-prefix))-start);high=std::min(high,time.to_samples(m.start+m.length-1)-start);}else{low=std::max(low,time.to_samples(m.start+1)-end);high=std::min(high,time.to_samples(std::min(mrs::max_tick,m.start+mrs::max_tick-m.source_offset))-end);}}
        else if(trim<0){low=std::max(low,std::max(mrs::Sample{0},start-mrs::audio_output_offset(c))-start);high=std::min(high,end-start-1);}else{low=std::max(low,start+1-end);high=std::min(high,start+(c.stretch?mrs::audio_output_extent(c):trimFrames.at(c.id.value))-mrs::audio_output_offset(c)-end);}
    }
    sharedDelta=std::clamp(sharedDelta,low,high);trimStart=drag->start+(trim<0?sharedDelta:0);trimEnd=drag->start+drag->length+(trim>0?sharedDelta:0);trimPreviews=dragGroup;
    for(auto& c:trimPreviews){const auto start=mrs::clip_start(c,time),end=mrs::clip_end(c,time);if(c.midi)mrs::trim_midi_source(*c.midi,time.to_ticks(start+(trim<0?sharedDelta:0)),time.to_ticks(end+(trim>0?sharedDelta:0)));else mrs::trim_audio_source(c,start+(trim<0?sharedDelta:0),end+(trim>0?sharedDelta:0),trimFrames.at(c.id.value));}
}
mrs::Tick Arrangement::displaySpacing() const {
    double fastest=0;for(const auto& tempo:owner.project()->time.tempos)fastest=std::max(fastest,tempo.bpm);
    return std::max(mrs::Tick{1},static_cast<mrs::Tick>(std::ceil(fastest*mrs::ppq*minimumGridPixels/(60*pixelsPerSecond))));
}
mrs::Tick Arrangement::snapTick(mrs::Tick tick) const {
    tick=std::clamp(tick,mrs::Tick{0},mrs::max_tick);
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const auto [a,b]=displayGridNeighbours(p->time,tick,displaySpacing());
    const auto position=time.to_samples(tick),leftSample=time.to_samples(a),rightSample=time.to_samples(b);return position-leftSample<=rightSample-position?a:b;
}
mrs::Sample Arrangement::snapSample(mrs::Sample sample) const {
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const auto [a,b]=displayGridNeighbours(p->time,time.to_ticks(sample),displaySpacing());
    const auto leftSample=time.to_samples(a),rightSample=time.to_samples(b);return sample-leftSample<=rightSample-sample?leftSample:rightSample;
}
mrs::Sample Arrangement::snapMotion(mrs::Sample anchor,mrs::Sample delta,
                                    const std::set<int>* videoSelection,mrs::Sample* guide) const{
    using Sample=mrs::Sample;
    Sample target=snapSample(std::max<Sample>(0,anchor+delta));
    Sample result=target-anchor;
    if(owner.snapEvents || videoSelection){
        const auto p=owner.project();
        const mrs::Timeline time(p->time,p->sample_rate);
        std::vector<Sample> moving;
        std::set<decltype(mrs::Id{}.value)> ids;
        if(videoSelection){
            for(int index:*videoSelection){
                const auto& c=p->video[index];
                moving.push_back(c.start+delta);moving.push_back(c.start+c.length+delta);
            }
        }else for(const auto& clip:dragGroup){
            ids.insert(clip.id.value);
            moving.push_back(mrs::clip_start(clip,time)+delta);
            moving.push_back(mrs::clip_end(clip,time)+delta);
        }
        std::sort(moving.begin(),moving.end());
        Sample best=static_cast<Sample>(6*p->sample_rate/pixelsPerSecond);
        auto consider=[&](Sample edge){
            auto match=[&](Sample point){
                const auto diff=edge-point;
                if(std::abs(diff)<=best && delta+diff>=-anchor){
                    best=std::abs(diff);target=edge;result=delta+diff;
                }
            };
            auto it=std::lower_bound(moving.begin(),moving.end(),edge);
            if(it!=moving.end())match(*it);
            if(it!=moving.begin())match(*std::prev(it));
        };
        if(owner.snapEvents)for(const auto& clip:p->clips)if(!ids.contains(clip.id.value)){
            consider(mrs::clip_start(clip,time));consider(mrs::clip_end(clip,time));
        }
        for(int i=0;i<int(p->video.size());++i)if(!videoSelection || !videoSelection->contains(i)){
            const auto& clip=p->video[i];consider(clip.start);consider(clip.start+clip.length);
        }
    }
    if(guide)*guide=target;
    return result;
}
mrs::Sample Arrangement::sampleAt(float x,bool useSnap) const{auto sample=static_cast<mrs::Sample>(juce::jmax(0.,(x-left+horizontal)/pixelsPerSecond)*owner.project()->sample_rate);
    if(owner.snap&&useSnap)sample=snapSample(sample);return sample;}
mrs::Sample Arrangement::seekSampleAt(float x) const{
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    const auto raw=static_cast<mrs::Sample>(std::llround(juce::jmax(0.,(x-left+horizontal)/pixelsPerSecond)*p->sample_rate));
    if(owner.snap)return snapSample(raw);
    const auto tick=time.to_ticks(raw),bar=time.musical_position(tick).bar;
    // Capture either side of a bar's painted pixel, independent of Snap.
    // The nearest bar wins even when zoom makes capture areas overlap.
    double distance=6.001;std::optional<mrs::Sample> captured;
    for(auto b=juce::jmax<std::int64_t>(1,bar-1);b<=bar+1;++b){
        const auto sample=time.to_samples(time.to_ticks(mrs::MusicalPosition{b,1,0}));
        const int pixel=left+static_cast<int>(static_cast<double>(sample)/p->sample_rate*pixelsPerSecond-horizontal);
        const double d=std::abs(x-pixel);if(d<=6.&&d<distance){distance=d;captured=sample;}
    }
    if(captured)return *captured;
    return raw;
}
bool Arrangement::clipInCollapsedFolder(const mrs::Clip& clip) const {
    const auto p=owner.project();
    const auto track=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& row){return row.id==clip.track;});
    const auto index=static_cast<std::size_t>(track-p->tracks.begin());
    return track!=p->tracks.end()&&index<collapsedClipBands.size()&&!collapsedClipBands[index].isEmpty();
}
namespace {
juce::Rectangle<float> arrangeClipRect(const Arrangement& view,const mrs::Project& project,
                                       const mrs::Timeline& time,const mrs::Clip& clip,bool visibleOnly){
    const double rate=project.sample_rate;
    const auto start=mrs::clip_start(clip,time);
    const auto x=static_cast<float>(Arrangement::left+start/rate*view.pixelsPerSecond-view.horizontal);
    if(visibleOnly&&x>=view.getWidth())return {};
    const auto end=mrs::clip_end(clip,time);
    const auto width=juce::jmax(2.f,static_cast<float>((end-start)/rate*view.pixelsPerSecond));
    if(visibleOnly&&x+width<=0.f)return {};

    const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& row){return row.id==clip.track;});
    const auto index=static_cast<std::size_t>(track-project.tracks.begin());
    if(track==project.tracks.end()||index>=view.trackPositions.size())return {};
    auto y=view.trackPositions[index]+1;
    auto height=view.trackHeight-2;
    if(view.trackPositions[index]<0){
        const auto band=view.collapsedClipBands[index];
        if(band.isEmpty())return {};
        y=band.getStart();
        height=band.getLength();
    }
    return {x,view.headerHeight()+y-view.vertical,width,static_cast<float>(height)};
}
}
juce::Rectangle<float> Arrangement::clipRect(const mrs::Clip& clip) const {
    const auto p=owner.project();
    return arrangeClipRect(*this,*p,mrs::Timeline(p->time,p->sample_rate),clip,false);
}
std::optional<mrs::LoopRange> Arrangement::rememberedLoop() const {
    return loopProject.lock()==owner.app.services().projects?customLoop:std::nullopt;
}
void Arrangement::updateRulerLoop(float x){
    auto& gesture=*rulerLoop;
    gesture.preview.reset();
    if(std::abs(x-gesture.originX)<4.f||gesture.project.lock()!=owner.app.services().projects||owner.app.recording())return;
    const auto endpoint=sampleAt(juce::jlimit(static_cast<float>(left),static_cast<float>(juce::jmax(left,getWidth())),x));
    if(endpoint!=gesture.anchor)gesture.preview=mrs::LoopRange{std::min(endpoint,gesture.anchor),std::max(endpoint,gesture.anchor)};
}
void Arrangement::paintGrid(juce::Graphics& g,float top,float bottom,bool labels) const {
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    const auto rawTick=[&](double x){return time.to_ticks(static_cast<mrs::Sample>(std::clamp((x-left+horizontal)/pixelsPerSecond*p->sample_rate,0.,static_cast<double>(mrs::max_sample))));};
    const auto first=rawTick(left),last=rawTick(getWidth());int lastLabel=left-70;
    const auto spacing=displaySpacing();
    visitDisplayGrid(p->time,first,last,spacing,[&](mrs::Tick tick,mrs::MusicalPosition pos){const int x=left+juce::roundToInt(static_cast<double>(time.to_samples(tick))/p->sample_rate*pixelsPerSecond-horizontal);if(x<left)return;g.setColour(juce::Colour(pos.tick==0&&pos.beat==1?outline:separatorColour).withAlpha(pos.tick==0?1.f:.35f));g.drawVerticalLine(x,top,bottom);if(labels&&pos.tick==0&&x-lastLabel>=60){g.setColour(juce::Colours::lightgrey);g.drawText(juce::String(pos.bar)+":"+juce::String(pos.beat),x+2,0,58,20,juce::Justification::left);lastLabel=x;}});
}
namespace {
void drawClipMute(juce::Graphics& g,juce::Rectangle<float> bounds,juce::Colour ink){
    const auto size=std::min({12.f,bounds.getWidth()-2.f,bounds.getHeight()-2.f});
    if(size<6.f)return;
    const auto x=bounds.getRight()-size-2.f,y=bounds.getBottom()-size-2.f;
    juce::Path speaker;
    speaker.startNewSubPath(.08f,.38f);
    speaker.lineTo(.29f,.38f);speaker.lineTo(.56f,.17f);speaker.lineTo(.56f,.83f);
    speaker.lineTo(.29f,.62f);speaker.lineTo(.08f,.62f);speaker.closeSubPath();
    g.setColour(ink);
    g.fillPath(speaker,juce::AffineTransform::scale(size).translated(x,y));
    g.drawLine(x+.63f*size,y+.34f*size,x+.96f*size,y+.66f*size,1.2f);
    g.drawLine(x+.96f*size,y+.34f*size,x+.63f*size,y+.66f*size,1.2f);
}
}
void Arrangement::paint(juce::Graphics& g){g.fillAll(juce::Colour(arrangementCanvas));g.setColour(juce::Colour(surface));g.fillRect(0,0,left,getHeight());g.setFont(Theme::detailFont());g.setColour(juce::Colours::lightgrey);
    const auto p=owner.project();mrs::Timeline time(p->time,p->sample_rate);
    const auto automationViews=owner.standaloneLive?mrs::desktop::ClipAutomationPreferencesMap{}:owner.app.clip_automation_preferences();
    if(!owner.standaloneLive&&midiPreviewProject.lock()!=p){midiPreviewProject=p;midiPreviewRows.clear();midiPreviewRiffs.clear();}
    g.drawText("Tracks",8,0,90,20,juce::Justification::left);
    if(!owner.standaloneLive){
        const auto active=owner.displayState().loop;
        const auto preview=rulerLoop?rulerLoop->preview:std::nullopt;
        const auto range=preview?preview:active?active:rememberedLoop();
        if(range){
            const auto x=[&](mrs::Sample sample){return static_cast<float>(std::clamp(left+static_cast<double>(sample)/p->sample_rate*pixelsPerSecond-horizontal,static_cast<double>(left),static_cast<double>(juce::jmax(left,getWidth()))));};
            const auto a=x(range->start),b=x(range->end);
            if(b>a){
                const auto colour=owner.selectionColour();
                g.setColour(colour.withAlpha(preview?.36f:active?.26f:.10f));g.fillRect(a,0.f,b-a,20.f);
                g.setColour(colour.withAlpha(preview||active?1.f:.44f));g.fillRect(a,17.f,b-a,3.f);
            }
        }
    }
    g.setFont(ui::Theme::channelFont());paintGrid(g,20,static_cast<float>(getHeight()),true);
    g.setFont(Theme::detailFont());
    paintTrackAutomation(g);

    g.saveState();g.reduceClipRegion(left,headerHeight(),getWidth()-left,getHeight()-headerHeight());
    g.setFont(Theme::stripFont());
    for(std::size_t i=0;i<p->tracks.size();++i){int y=headerHeight()+trackY(static_cast<int>(i))-static_cast<int>(vertical);g.setColour(juce::Colour(separatorColour));g.drawHorizontalLine(y,static_cast<float>(left),static_cast<float>(getWidth()));}
    for(std::size_t i=0;i<folderRows.size();++i){const auto& row=folderRows[i];const int y=headerHeight()+row.y-static_cast<int>(vertical);const int height=row.height;
        g.setColour(row.channel<0?juce::Colour(panel):juce::Colour(surface).withAlpha(.45f));g.fillRect(left,y,getWidth()-left,height-1);
        g.setColour(juce::Colour(outline));g.drawHorizontalLine(y+height-1,static_cast<float>(left),static_cast<float>(getWidth()));
        if(!row.folder.collapsed||folderMembers[i].empty())continue;
        const auto& members=folderMembers[i];
        if(height>=24){const auto caption=juce::String(static_cast<int>(members.size()))+(members.size()==1?" track":" tracks");
            const auto chip=juce::Rectangle<float>(static_cast<float>(getWidth()-66),static_cast<float>(y+3),60.f,static_cast<float>(juce::jmin(16,height-8)));
            g.setColour(juce::Colour(panel).withAlpha(.88f));g.fillRoundedRectangle(chip,2.f);
            g.setColour(juce::Colour(secondaryText));g.setFont(ui::Theme::detailFont());g.drawText(caption,chip.toNearestInt(),juce::Justification::centred);}
    }
    g.setFont(Theme::detailFont());
    // Paint selected clips last; both audio and MIDI reveal overlapping clips.
    constexpr float arrangeClipFillAlpha=.50f;
    const auto clipViewport=getLocalBounds().toFloat();
    std::optional<juce::Point<float>> heldClipPoint;
    const auto paintClip=[&](const mrs::Clip& stored,bool selected,bool ghost){
        // Resolve preview positions before culling: a drag can bring an offscreen clip into view.
        const bool fading=fadeDrag&&fadeDrag->original.id==stored.id;
        const bool moving=drag&&!transcriptionDrop&&(!copyDrag||ghost)&&
            (drag->id==stored.id||std::any_of(dragGroup.begin(),dragGroup.end(),[&](const auto& item){return item.id==stored.id;}));
        const bool stretching=stretchDrag&&stretchDrag->original.id==stored.id;
        std::optional<mrs::Clip> editedClip;
        if(fading){
            editedClip=stored;
            editedClip->fade_in=fadeDrag->in;
            editedClip->fade_out=fadeDrag->out;
            editedClip->fade_curves=fadeDrag->curves;
        }
        if(moving&&trim){
            const auto at=std::find_if(trimPreviews.begin(),trimPreviews.end(),[&](const auto& item){return item.id==stored.id;});
            if(at!=trimPreviews.end())editedClip=*at;
        }else if(moving){
            if(!editedClip)editedClip=stored;
            const auto start=mrs::clip_start(stored,time)+dragStart-drag->start;
            if(editedClip->midi)editedClip->midi->start=time.to_ticks(start);
            else editedClip->start=start;
            const auto at=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==stored.track;});
            editedClip->track=p->tracks[static_cast<std::size_t>(static_cast<int>(at-p->tracks.begin())+dragTrackDelta)].id;
        }
        const auto& c=stretching?stretchDrag->preview:editedClip?*editedClip:stored;
        auto r=arrangeClipRect(*this,*p,time,c,true);
        if(!r.intersects(clipViewport))return;
        const auto& midi=c.midi?c.midi:stored.midi;
        const auto defaultColor=owner.assetSkin()?ObjectPalette::defaultClip:(selected?0x3266ac:0x294d7e);
        const auto mutedColor=juce::Colour(0xff63676b);
        const auto clipOutline=c.muted?(selected?juce::Colour(primaryText):juce::Colour(secondaryText))
                                      :(selected?owner.selectionColour():juce::Colour(outline));
        if(clipInCollapsedFolder(c)){
            const auto track=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& item){return item.id==c.track;});
            const auto color=c.color.value_or(track->color.value_or(ObjectPalette::defaultClip));
            g.setColour((c.muted?mutedColor:juce::Colour(0xff000000|color)).withAlpha(selected?.85f:.55f));g.fillRoundedRectangle(r,2.f);
            g.setColour(clipOutline.withAlpha(selected?1.f:.65f));
            g.drawRoundedRectangle(r.reduced(.25f),2.f,selected?1.f:.5f);
            if(c.muted)drawClipMute(g,r,juce::Colour(primaryText));
            return;
        }
        g.setColour((c.muted?mutedColor:juce::Colour(0xff000000|c.color.value_or(defaultColor))).withAlpha(arrangeClipFillAlpha));g.fillRoundedRectangle(r,cornerRadius);if(selected){g.setColour((c.muted?juce::Colours::white:owner.selectionColour()).withAlpha(.10f));g.fillRoundedRectangle(r,cornerRadius);}g.setColour(clipOutline);g.drawRoundedRectangle(r.reduced(.5f),cornerRadius,borderWidth);g.setColour(juce::Colour(primaryText));
        const auto clipInk=c.muted?juce::Colour(primaryText):owner.assetSkin()?ObjectPalette::ink(c.color.value_or(defaultColor),arrangeClipFillAlpha,arrangementCanvas):c.color&&juce::Colour(0xff000000|*c.color).getPerceivedBrightness()>.65f?juce::Colour(0xff16212a):juce::Colour(primaryText);g.setColour(clipInk);
        if(owner.assetSkin()){
            juce::Graphics::ScopedSaveState clipScope(g);g.reduceClipRegion(r.toNearestInt().reduced(1));
            const auto clipHeader=r.withHeight(20);g.setColour(clipInk.withAlpha(.08f));g.fillRect(clipHeader);
            g.setColour(clipInk.withAlpha(.25f));g.drawHorizontalLine(juce::roundToInt(clipHeader.getBottom()),clipHeader.getX(),clipHeader.getRight());
            auto title=clipHeader.toNearestInt().reduced(5,0);
            // Type comes from actual clip data; waveform and note previews keep
            // their existing sample/tick mapping and source offsets.
            if(r.getWidth()>=48){owner.assetSkin()->draw(g,midi?"track_synth":"wave",{r.getX()+4,r.getY()+3,14,14},1.f,false,clipInk.getBrightness()<.5f);title.removeFromLeft(18);}
            if(r.getWidth()>=160){auto badge=title.removeFromRight(42);g.setColour(clipInk);g.drawText(midi?"MIDI":"AUDIO",badge,juce::Justification::centredRight,true);title.removeFromRight(6);}
            if(title.getWidth()>12){g.setColour(clipInk);g.drawText(label(c.name)+(ghost?" [Copy]":""),title,juce::Justification::centredLeft,true);}
        }else g.drawText(label(c.name)+(ghost?" [Copy]":""),r.toNearestInt().withHeight(20).reduced(5,0),juce::Justification::left);
        if(ghost){g.setColour(juce::Colours::white);g.drawRoundedRectangle(r.reduced(1.f),cornerRadius,1.5f);g.setColour(juce::Colour(0xff8ac3ff));}
        if(midi&&owner.standaloneLive){g.saveState();g.reduceClipRegion(r.toNearestInt().reduced(1));for(const auto& n:midi->notes){const auto begin=std::max(n.start,midi->source_offset),end=std::min(n.start+n.length,midi->source_offset+midi->length);if(begin>=end)continue;const double total=static_cast<double>(time.to_samples(midi->start+midi->length)-time.to_samples(midi->start));const float x=r.getX()+static_cast<float>((time.to_samples(midi->start+begin-midi->source_offset)-time.to_samples(midi->start))/juce::jmax(1.,total)*r.getWidth());const float w=static_cast<float>((time.to_samples(midi->start+end-midi->source_offset)-time.to_samples(midi->start+begin-midi->source_offset))/juce::jmax(1.,total)*r.getWidth());const float y=r.getY()+25+(127-n.pitch)/127.f*juce::jmax(1.f,r.getHeight()-32);g.setColour(c.muted?juce::Colour(secondaryText):ObjectPalette::midiVelocityColour(n.velocity));g.fillRect(x,y,juce::jmax(2.f,w),3.f);}g.restoreState();if(c.muted)drawClipMute(g,r,clipInk);return;}
        if(midi){
            const auto track=std::ranges::find(p->tracks,c.track,&mrs::Track::id);
            const bool drums=track!=p->tracks.end()&&track->midi_drum_mode;
            const auto mode=track!=p->tracks.end()?track->midi_note_color_mode:mrs::MidiNoteColorMode::velocity;
            const DrumGridRows* rows=nullptr;
            if(track!=p->tracks.end()&&(drums||mode==mrs::MidiNoteColorMode::instrument)){
                auto [at,inserted]=midiPreviewRows.try_emplace(c.track.value);
                if(inserted){
                    DrumGridRows::UsedAddresses used{};
                    for(const auto& item:p->clips)if(item.track==c.track&&item.midi)DrumGridRows::collectUsed(used,*item.midi);
                    at->second.rebuildUsed(track->drum_map?&*track->drum_map:nullptr,used);
                }
                rows=&at->second;
            }
            const auto top=r.getY()+22.f,bottom=r.getBottom()-2.f;
            if(bottom>top){
                juce::Graphics::ScopedSaveState previewScope(g);
                for(const auto badge:{riffAdaptBadge(*p,c,r),automationBadge(*p,c,r)})
                    if(!badge.isEmpty())g.excludeClipRegion(badge.expanded(1.f).getSmallestIntegerContainer());
                g.reduceClipRegion(r.withTop(top).withBottom(bottom).toNearestInt().reduced(1,0));
                const auto clipStart=time.to_samples(midi->start);
                const auto total=juce::jmax(1.,static_cast<double>(time.to_samples(midi->start+midi->length)-clipStart));
                const auto xAt=[&](mrs::Tick noteTick){
                    return r.getX()+static_cast<float>((time.to_samples(midi->start+noteTick-midi->source_offset)-clipStart)/total*r.getWidth());
                };
                const auto previewEnd=midi->source_offset+midi->length;
                const std::vector<mrs::MidiNote>* displayNotes=&midi->notes;
                std::vector<mrs::MidiNote> gestureNotes;
                if(midi->riff_adapt_enabled||(!c.smart_arranger_enabled&&mrs::audio::bass_arranger(*p,c.track))){
                    const auto advance=owner.app.prelisten_ticks(c.track);
                    if(editedClip||ghost||stretching){
                        gestureNotes=mrs::audio::adapt_riff_notes(*p,c,advance);displayNotes=&gestureNotes;
                    }else{
                        const auto entry=midiPreviewRiffs.find(c.id.value);
                        if(entry==midiPreviewRiffs.end()||entry->second.first!=advance)
                            midiPreviewRiffs.insert_or_assign(c.id.value,std::pair{advance,mrs::audio::adapt_riff_notes(*p,c,advance)});
                        displayNotes=&midiPreviewRiffs.at(c.id.value).second;
                    }
                }
                for(const auto& n:*displayNotes){
                    const auto begin=std::max(n.start,midi->source_offset),end=std::min(n.start+n.length,previewEnd);
                    if(drums?(n.start<midi->source_offset||n.start>=previewEnd):begin>=end)continue;
                    const float x=xAt(begin);
                    float lane=(127-n.pitch)/127.f;
                    if(drums&&rows){
                        const auto row=std::max(rows->index(n.pitch,n.channel),rows->summaryIndex(n.pitch,n.channel));
                        if(row>=0)lane=(static_cast<float>(row)+.5f)/static_cast<float>(rows->rows.size());
                    }
                    const auto color=c.color.value_or(ObjectPalette::defaultClip);
                    const auto rowColor=rows?rows->color(n.pitch,n.channel):std::nullopt;
                    g.setColour(c.muted?juce::Colour(secondaryText):mode==mrs::MidiNoteColorMode::velocity?
                        ObjectPalette::studioMidiVelocityColour(n.velocity):
                        juce::Colour(0xff000000u|(mode==mrs::MidiNoteColorMode::instrument?rowColor.value_or(color):color)));
                    const auto y=top+lane*juce::jmax(0.f,bottom-top-3.f);
                    if(drums){
                        constexpr float radius=2.5f;
                        const float cy=y+1.5f;
                        juce::Path hit;hit.startNewSubPath(x,cy-radius);hit.lineTo(x+radius,cy);
                        hit.lineTo(x,cy+radius);hit.lineTo(x-radius,cy);hit.closeSubPath();g.fillPath(hit);
                    }else g.fillRect(x,y,juce::jmax(2.f,xAt(end)-x),3.f);
                }
            }
            if(!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live&&!clipInCollapsedFolder(c)){
                const auto prefs=automationPrefs(automationViews,c.id);
                if(prefs.visible)if(const auto plugin=resolvedPluginAutomation(c,prefs))
                    if(!clipPluginOverlay||!clipPluginOverlay->drawsClip(c.id,plugin->target))paintPluginClipAutomation(g,c,*plugin,time,r);
                if(prefs.visible)if(const auto key=resolvedAutomation(*midi,prefs)){
                    const auto area=r.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);
                    if(area.getWidth()>1&&area.getHeight()>1){
                        juce::Graphics::ScopedSaveState drawing(g);g.reduceClipRegion(area.expanded(3.f).getIntersection(r).toNearestInt());
                        std::vector<const mrs::MidiChannelEvent*> lane;
                        const auto live=owner.app.midi_controller_preview(c.id);
                        const auto& source=clipEnvelope&&clipEnvelope->id==c.id?clipEnvelope->preview.events:live?live->events:midi->events;
                        for(const auto& event:source)if(mrs::midi_automation_key(event)==*key)lane.push_back(&event);
                        std::stable_sort(lane.begin(),lane.end(),[](auto a,auto b){return a->start<b->start;});
                        const auto begin=midi->source_offset,end=begin+midi->length;
                        const auto clipStart=time.to_samples(midi->start);
                        const auto duration=juce::jmax(1.,static_cast<double>(time.to_samples(midi->start+midi->length)-clipStart));
                        const auto xAt=[&](mrs::Tick t){return r.getX()+static_cast<float>((time.to_samples(midi->start+t-begin)-clipStart)/duration*r.getWidth());};
                        const auto yAt=[&](double v){return area.getBottom()-static_cast<float>(std::clamp(v,0.,1.))*area.getHeight();};
                        const auto ink=juce::Colour(0xff000000u|prefs.color(*key)).withAlpha(c.muted?.45f:.98f);
                        g.setColour(ink);
                        for(std::size_t i=0;i<lane.size();++i){
                            const auto& a=*lane[i];
                            if(clipEnvelope&&!ghost&&!clipEnvelope->curve&&clipEnvelope->id==c.id&&
                               clipEnvelope->index<source.size()&& &a==&source[clipEnvelope->index])
                                heldClipPoint=juce::Point<float>{xAt(a.start),yAt(mrs::midi_automation_normalized_value(a))};
                            if(a.start>=begin&&a.start<=end){g.setColour(selectedEnvelopeClip==c.id&&selectedEnvelopePoints.contains(a.id.value)?juce::Colours::white:ink);g.fillEllipse(xAt(a.start)-3.f,yAt(mrs::midi_automation_normalized_value(a))-3.f,6,6);g.setColour(ink);}
                            if(a.start>end)break;
                            if(i+1==lane.size()){
                                const auto l=std::max(begin,a.start);if(l<end)g.drawLine(xAt(l),yAt(mrs::midi_automation_normalized_value(a)),xAt(end),yAt(mrs::midi_automation_normalized_value(a)),1.4f);
                                continue;
                            }
                            const auto& b=*lane[i+1];const auto l=std::max(begin,a.start),h=std::min(end,b.start);
                            if(h<l)continue;
                            if(mrs::midi_automation_steps(*key)){
                                const auto y=yAt(mrs::midi_automation_normalized_value(a));g.drawLine(xAt(l),y,xAt(h),y,1.4f);
                                if(b.start>=begin&&b.start<=end)g.drawLine(xAt(b.start),y,xAt(b.start),yAt(mrs::midi_automation_normalized_value(b)),1.4f);
                            }else if(b.start>a.start){
                                const auto sample=[&](mrs::Tick tick){return juce::Point<float>{xAt(tick),yAt(mrs::midi_automation_normalized_value(a,b,double(tick-a.start)/double(b.start-a.start)))};};
                                const int count=std::clamp(static_cast<int>(std::ceil(std::abs(xAt(h)-xAt(l))/3.f)),1,64);
                                juce::Path path;path.startNewSubPath(sample(l));for(int j=1;j<=count;++j)path.lineTo(sample(l+static_cast<mrs::Tick>(std::llround(double(h-l)*j/count))));
                                g.strokePath(path,juce::PathStrokeType(1.5f));
                            }else if(a.start>=begin&&a.start<=end){const auto x=xAt(a.start);g.drawLine(x,yAt(mrs::midi_automation_normalized_value(a)),x,yAt(mrs::midi_automation_normalized_value(b)),1.4f);}
                        }
                    }
                }
                if(const auto badge=automationBadge(*p,c,r);!badge.isEmpty()){
                    g.setColour(juce::Colour(surface).withAlpha(.94f));g.fillRoundedRectangle(badge,2.f);
                    if(const auto plugin=resolvedPluginAutomation(c,prefs))owner.theme.drawAutomationModeGlyph(g,badge.reduced(1.f),static_cast<int>(owner.app.clip_plugin_automation_mode(c.id,plugin->target)));
                    else if(const auto key=resolvedAutomation(*midi,prefs))owner.theme.drawAutomationModeGlyph(g,badge.reduced(1.f),static_cast<int>(owner.app.midi_automation_mode(c.id,*key,prefs.disabled.contains(*key))));
                    else owner.theme.drawAutomationModeGlyph(g,badge.reduced(1.f),0);
                    if(prefs.visible){g.setColour(juce::Colour(ConceptSkin::selection));g.drawRoundedRectangle(badge,2.f,1.f);}
                    if(const auto key=resolvedAutomation(*midi,prefs);key&&!owner.app.temporary_cc_label(c.id,*key).empty()){g.setColour(juce::Colour(ConceptSkin::selection));g.fillEllipse(badge.getRight()-4.f,badge.getY(),4.f,4.f);}
                }
            }
            if(const auto badge=riffAdaptBadge(*p,c,r);!badge.isEmpty()){
                g.setColour(juce::Colour(surface).withAlpha(.94f));g.fillRoundedRectangle(badge,2.f);
                owner.theme.drawRiffAdaptGlyph(g,badge.reduced(1.f),midi->riff_adapt_enabled);
                if(midi->riff_adapt_enabled){g.setColour(juce::Colour(ConceptSkin::selection));g.drawRoundedRectangle(badge,2.f,1.f);}
            }
            if(c.muted)drawClipMute(g,r,clipInk);
            return;
        }
        const auto& waveClip=stretching?stretchDrag->original:c;
        const auto* rendered=owner.app.clip_waveform(waveClip);
        const bool pendingStretch=!rendered&&waveClip.stretch&&!mrs::stretch::neutral(waveClip.stretch->parameters);
        const auto preview=arrangeWaveformPreview(waveClip,rendered,rendered?nullptr:owner.app.waveform(waveClip.source),
            static_cast<double>(owner.app.clip_playback_offset(waveClip)),
            p->sample_rate/pixelsPerSecond*static_cast<double>(waveClip.length)/c.length,pendingStretch);
        const auto* wave=preview.wave;
        const auto pending=preview.pending,pendingPitch=preview.pitchPending;
        const auto waveOffset=preview.offset,framesPerPixel=preview.framesPerPixel;
        if(wave){
            const auto waveInk=c.muted?juce::Colour(primaryText):ObjectPalette::ink(c.color.value_or(defaultColor),1.f,arrangementCanvas);
            g.setColour(waveInk.withAlpha(pending?arrangeClipFillAlpha*.55f:arrangeClipFillAlpha));
            drawWaveform(g,*wave,r.withTrimmedTop(22),waveOffset,framesPerPixel,&c);
        }
        if(pending&&r.getWidth()>=100){
            const auto status=owner.app.stretch_status();
            g.setColour(clipInk.withAlpha(.9f));
            g.drawText(status.busy?label(status.message):juce::String(pendingPitch?"MR Pitch PCM not ready":"Time / pitch not ready"),r.toNearestInt().reduced(4).removeFromBottom(16),juce::Justification::centredLeft,true);
        }
        if(!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live&&!clipInCollapsedFolder(c)){
            const auto prefs=automationPrefs(automationViews,c.id);
            if(prefs.visible)if(const auto plugin=resolvedPluginAutomation(c,prefs))
                    if(!clipPluginOverlay||!clipPluginOverlay->drawsClip(c.id,plugin->target))paintPluginClipAutomation(g,c,*plugin,time,r);
            if(const auto badge=automationBadge(*p,c,r);!badge.isEmpty()){
                g.setColour(juce::Colour(surface).withAlpha(.94f));g.fillRoundedRectangle(badge,2.f);
                const auto plugin=resolvedPluginAutomation(c,prefs);owner.theme.drawAutomationModeGlyph(g,badge.reduced(1.f),plugin?static_cast<int>(owner.app.clip_plugin_automation_mode(c.id,plugin->target)):0);
                if(prefs.visible){g.setColour(juce::Colour(ConceptSkin::selection));g.drawRoundedRectangle(badge,2.f,1.f);}
            }
        }
        if(araDropClip&&c.id==*araDropClip){g.setColour(owner.selectionColour());g.drawRoundedRectangle(r.reduced(2.f),cornerRadius,2.f);g.drawText("ARA 2",r.toNearestInt().reduced(6).removeFromBottom(20),juce::Justification::centredRight);}
        if(r.getWidth()>=24){
            const bool showHandles=selected;
            g.setColour(clipInk.withAlpha(.8f));
            for(const bool right:{false,true}){
                if(!right&&p->freeze_for(c.track))continue;
                const FadeGeometry fade(c,r,right);
                if(fade.width>0.f){
                    juce::Path curvePath;
                    curvePath.startNewSubPath(fade.point(0.f));
                    for(int i=1;i<=24;++i)curvePath.lineTo(fade.point(static_cast<float>(i)/24.f));
                    g.strokePath(curvePath,juce::PathStrokeType(1.f));
                }
                if(showHandles){
                    const auto handle=fade.lengthHandle();
                    g.fillRect(handle.x-3.f,handle.y-3.f,6.f,6.f);
                    if(!owner.standaloneLive&&fade.shapeVisible()){
                        const auto knob=fade.point(.5f);
                        g.fillEllipse(knob.x-3.5f,knob.y-3.5f,7.f,7.f);
                    }
                }
            }
        }

        if(c.muted)drawClipMute(g,r,clipInk);
    };
    const auto isSelected=[&](const mrs::Clip& c){return c.id==owner.selectedClip||owner.selectedClips.contains(c.id.value);};
    std::vector<const mrs::Clip*> selectedLayer;
    for(const auto& clip:p->clips){
        if(isSelected(clip))selectedLayer.push_back(&clip);
        else paintClip(clip,false,false);
    }
    for(const auto* clip:selectedLayer)paintClip(*clip,true,false);
    if(copyDrag&&dragMoved)for(const auto& clip:dragGroup)paintClip(clip,isSelected(clip),true);
    if(selectedAudioRange&&selectedAudioRange->revision==owner.app.services().projects->state().revision)for(const auto& c:p->clips)if(c.id==selectedAudioRange->clip){auto r=clipRect(c);r.setX(r.getX()+static_cast<float>(selectedAudioRange->offset/static_cast<double>(p->sample_rate)*pixelsPerSecond));r.setWidth(static_cast<float>(selectedAudioRange->length/static_cast<double>(p->sample_rate)*pixelsPerSecond));g.setColour(owner.selectionColour().withAlpha(.24f));g.fillRect(r);}
    if(heldClipPoint)
        drawAutomationValue(g,getLocalBounds(),*heldClipPoint,juce::String(mrs::midi_event_value(clipEnvelope->preview.events[clipEnvelope->index])));
    if(transcriptionDrop&&drag&&dragTrack){auto preview=*drag;preview.track=*dragTrack;preview.start=dragStart;const auto placement=transcriptionRange(drag->id);preview.length=placement.range_length.value_or(drag->length);const auto r=clipRect(preview);g.setColour(owner.selectionColour().withAlpha(.18f));g.fillRoundedRectangle(r,4);g.setColour(owner.selectionColour());g.drawRoundedRectangle(r,4,1.5f);g.drawText(juce::String::fromUTF8("MIDI · Convert stem"),r.toNearestInt().reduced(8),juce::Justification::centredLeft);}
    {juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(juce::Rectangle<int>(left,headerHeight(),getWidth()-left,getHeight()-headerHeight()));
        const auto ghosts=wavDropRects();
        for(std::size_t i=0;i<ghosts.size();++i){const auto& rect=ghosts[i];
            g.setColour(owner.selectionColour().withAlpha(.25f));g.fillRoundedRectangle(rect,cornerRadius);
            g.setColour(owner.selectionColour().withAlpha(.8f));g.drawRoundedRectangle(rect.reduced(.5f),cornerRadius,1.f);
            g.drawText(juce::File(dropFiles[static_cast<int>(i)]).getFileName(),rect.toNearestInt().withHeight(20).reduced(5,0),juce::Justification::left);
        }
        const auto pending=pendingWavDropRects();
        for(std::size_t i=0;i<pending.size();++i){const auto& rect=pending[i];
            g.setColour(owner.selectionColour().withAlpha(.25f));g.fillRoundedRectangle(rect,cornerRadius);
            g.setColour(owner.selectionColour());g.drawRoundedRectangle(rect.reduced(.5f),cornerRadius,1.f);
            const auto percent=juce::String(static_cast<int>(owner.app.wav_import_status().progress*100.f));
            g.drawText("Importing "+percent+"% - "+juce::File(pendingWavDrop_->files[static_cast<int>(i)]).getFileName(),rect.toNearestInt().withHeight(20).reduced(5,0),juce::Justification::left);
        }
    }
    {juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(juce::Rectangle<int>(left,headerHeight(),getWidth()-left,getHeight()-headerHeight()));for(const auto& rect:midiDropRects()){g.setColour(owner.selectionColour().withAlpha(.25f));g.fillRoundedRectangle(rect,cornerRadius);g.setColour(owner.selectionColour().withAlpha(.8f));g.drawRoundedRectangle(rect.reduced(.5f),cornerRadius,1.f);g.drawText("MIDI",rect.toNearestInt().withHeight(20).reduced(5,0),juce::Justification::left);}}
    for(const auto& c:owner.recordingPreview){auto r=clipRect(c);g.setColour(juce::Colour(0xff683741).withAlpha(.72f));g.fillRoundedRectangle(r,cornerRadius);g.setColour(juce::Colours::salmon);g.drawRoundedRectangle(r.reduced(.5f),cornerRadius,borderWidth);if(clipInCollapsedFolder(c))continue;g.drawText("Recording MIDI",r.toNearestInt().withHeight(20).reduced(5,0),juce::Justification::left);g.saveState();g.reduceClipRegion(r.toNearestInt().reduced(1));for(const auto& n:c.midi->notes){const auto begin=std::max(n.start,c.midi->source_offset),end=std::min(n.start+n.length,c.midi->source_offset+c.midi->length);if(begin>=end)continue;const float x=static_cast<float>(left+static_cast<double>(time.to_samples(c.midi->start+begin-c.midi->source_offset))/p->sample_rate*pixelsPerSecond-horizontal);const float width=static_cast<float>(static_cast<double>(time.to_samples(c.midi->start+end-c.midi->source_offset)-time.to_samples(c.midi->start+begin-c.midi->source_offset))/p->sample_rate*pixelsPerSecond);g.fillRect(x,r.getY()+25+(127-n.pitch)/127.f*juce::jmax(1.f,r.getHeight()-32),juce::jmax(2.f,width),3.f);}g.restoreState();}
    for(const auto& preview:owner.audioRecordingPreview){auto r=clipRect(preview.clip);g.setColour(juce::Colour(0xff683741).withAlpha(.72f));g.fillRoundedRectangle(r,cornerRadius);g.setColour(juce::Colours::salmon);g.drawRoundedRectangle(r.reduced(.5f),cornerRadius,borderWidth);if(clipInCollapsedFolder(preview.clip))continue;g.drawText("Recording audio",r.toNearestInt().withHeight(20).reduced(5,0),juce::Justification::left);if(preview.waveform)drawRecordingWaveform(g,*preview.waveform,r.withTrimmedTop(22),p->sample_rate/pixelsPerSecond,static_cast<double>(preview.clip.source_offset));}
    if(automationMarquee){g.setColour(juce::Colours::skyblue.withAlpha(.12f));g.fillRect(automationMarquee->box);g.setColour(juce::Colours::skyblue);g.drawRect(automationMarquee->box,1.f);}
    if(selecting){g.setColour((owner.assetSkin()?owner.selectionColour():juce::Colours::skyblue).withAlpha(.12f));g.fillRect(selectionBox);g.setColour(owner.assetSkin()?owner.selectionColour():juce::Colours::skyblue);g.drawRect(selectionBox,1.f);}
    g.restoreState();
}
void Desktop::editClipStretch(mrs::Id id){
    const auto store=app.services().projects;const auto projectRevision=store->state().revision;
    const auto p=project();const auto it=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});
    if(it==p->clips.end()||it->midi)return;
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)throw std::runtime_error("Stop playback before editing time / pitch");
    const auto parameters=it->stretch?it->stretch->parameters:mrs::stretch::Parameters{};
    const auto sourceFrames=it->stretch?it->stretch->window_end-it->stretch->window_begin:static_cast<double>(it->length);
    auto* alert=new StudioAlertWindow(*this,"Clip Time / Pitch",
        "Source: "+juce::String(sourceFrames/p->sample_rate,3)+" s  |  Clip: "+juce::String(static_cast<double>(it->length)/p->sample_rate,3)+" s\n"
        "Experimental. Sharp transients may move slightly; audition critical material.",juce::MessageBoxIconType::NoIcon);
    alert->addComboBox("enabled",{"Enabled","Bypassed"},"Processing");alert->getComboBoxComponent("enabled")->setSelectedId(parameters.enabled?1:2);
    const auto number=[&](const char* key,double value,const char* caption){alert->addTextEditor(key,juce::String(value,17),caption);};
    number("ratio",parameters.duration_ratio,"Duration ratio (0.125 .. 8; 1 = original)");
    number("pitch",parameters.semitones,"Pitch (-24 .. +24 semitones, including cents)");
    number("cents",parameters.cents,"Fine pitch (-100 .. +100 cents)");
    alert->addComboBox("formants",{"Follow pitch","Preserve","Shift"},"Formants");alert->getComboBoxComponent("formants")->setSelectedId(static_cast<int>(parameters.formants)+1);
    number("shift",parameters.formant_semitones,"Formant shift (-12 .. +12 semitones; Shift mode)");
    number("base",parameters.formant_base_hz,"Formant base (20 .. 2000 Hz; 0 = default)");
    alert->addComboBox("quality",{"Balanced","Economical"},"Quality");alert->getComboBoxComponent("quality")->setSelectedId(static_cast<int>(parameters.quality)+1);
    alert->addButton("Apply",1,juce::KeyPress(juce::KeyPress::returnKey));alert->addButton("Reset",2);alert->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Desktop> safe(this);
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,alert,store,projectRevision,id,parameters](int result){
        if(!safe||!result)return;
        safe->run([&]{
            if(safe->app.services().projects!=store||store->state().revision!=projectRevision)throw std::runtime_error("Project changed; reopen Time / Pitch");
            if(result==2){safe->app.set_clip_stretch(id,parameters,true);return;}
            auto value=parameters;
            const auto read=[&](const char* key){auto text=alert->getTextEditorContents(key).trim().toStdString();if(text.starts_with('+'))text.erase(0,1);double n{};
                const auto parsed=std::from_chars(text.data(),text.data()+text.size(),n);
                if(parsed.ec!=std::errc{}||parsed.ptr!=text.data()+text.size()||!std::isfinite(n))throw std::runtime_error("Enter a finite number using a decimal point");return n;};
            value.enabled=alert->getComboBoxComponent("enabled")->getSelectedId()==1;
            value.duration_ratio=read("ratio");value.semitones=read("pitch");value.cents=read("cents");
            value.formants=static_cast<mrs::stretch::Formants>(alert->getComboBoxComponent("formants")->getSelectedId()-1);
            value.formant_semitones=read("shift");value.formant_base_hz=read("base");
            value.quality=static_cast<mrs::stretch::Quality>(alert->getComboBoxComponent("quality")->getSelectedId()-1);
            safe->app.set_clip_stretch(id,value);
        });
    }),true);
}
void Arrangement::clipMenu(mrs::Id id,juce::Point<int> point){
    const auto store=owner.app.services().projects;const auto p=owner.project();const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});if(c==p->clips.end())return;
    auto ids=std::vector<mrs::Id>{};if(owner.selectedClips.contains(id.value)){for(const auto& item:p->clips)if(owner.selectedClips.contains(item.id.value))ids.push_back(item.id);}else{owner.activateClip(id);ids.push_back(id);}
    const auto color=std::make_shared<std::uint32_t>(c->color.value_or(owner.assetSkin()?ObjectPalette::defaultClip:0x294d7e));juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);const bool enabled=!owner.app.recording();
#ifdef MRS_HAS_ARA
    if(!c->midi&&ids.size()==1)owner.addAraMenus(menu,id);
#endif
    if(!owner.standaloneLive&&owner.app.workspace()!=mrs::desktop::Workspace::live){
        const auto renderTrack=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& track){return track.id==c->track;});
        const bool sameAudioTrack=!c->midi&&std::all_of(ids.begin(),ids.end(),[&](const auto& selectedId){
            const auto selected=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==selectedId;});
            return selected!=p->clips.end()&&!selected->midi&&selected->track==c->track;
        });
        const bool canRender=enabled&&!owner.app.export_active()&&
            owner.displayState().playback!=mrs::PlaybackState::playing&&sameAudioTrack&&
            renderTrack!=p->tracks.end()&&renderTrack->kind==mrs::TrackKind::audio&&
            !renderTrack->input_monitor&&!p->freeze_for(c->track)&&p->ara_bindings.empty();
        menu.addItem(24,ids.size()>1?"Render selected clips in place":"Render in Place",canRender);
    }
    if(!c->midi&&ids.size()==1)menu.addItem(20,"Time / Pitch...",enabled&&owner.displayState().playback!=mrs::PlaybackState::playing);
#if defined(MRS_SEPARATION_UI)
    if(!c->midi&&!owner.standaloneLive&&ids.size()==1){menu.addItem(21,"Separate into Stems...",enabled);menu.addItem(22,"Separation results...",enabled);}
#endif
#if defined(MRS_TRANSCRIPTION_UI)
    if(!c->midi&&!owner.standaloneLive&&ids.size()==1)menu.addItem(23,"Convert this clip to MIDI...",enabled);
#endif
    menu.addItem(1,"Split selected clips (S)",enabled);menu.addItem(2,"Duplicate (D)",enabled);menu.addItem(3,"Merge MIDI clips (G)",enabled&&(ids.size()>1||(c->midi&&(c->midi->riff_adapt_enabled||!c->midi->source_chords.empty()||(c->smart_arranger_enabled&&mrs::audio::bass_arranger(*p,c->track))))));menu.addItem(4,"Delete selected clips",enabled);menu.addItem(5,"Default color",enabled);menu.addItem(6,"Rename selected clips...",enabled);menu.addSeparator();auto palette=std::make_unique<MenuColourPalette>(owner.theme,*color,color,true,owner.assetSkin()!=nullptr);palette->setEnabled(enabled);menu.addCustomItem(10,std::move(palette),nullptr,"Clip colors");
    const auto cut=sampleAt(static_cast<float>(getLocalPoint(nullptr,point).x));juce::Component::SafePointer<Arrangement> safe(this);
    menu.showMenuAsync(studioPopupOptions(nullptr,point),[safe,store,ids,color,cut,id](int result){if(!safe||!result)return;safe->owner.run([&]{if(store!=safe->owner.app.services().projects)throw std::runtime_error("Project changed; reopen clip menu");
#ifdef MRS_HAS_ARA
        if(result>=300){safe->owner.araChoice(id,result);return;}
#endif
        if(result==24){safe->owner.startRenderInPlace(ids);return;}
        if(result==20){safe->owner.editClipStretch(id);return;}
#if defined(MRS_SEPARATION_UI)
        if(result==21||result==22){showSeparation(safe->owner,id);return;}
#endif
#if defined(MRS_TRANSCRIPTION_UI)
        if(result==23){showTranscription(safe->owner,id,safe->transcriptionRange(id));return;}
#endif
        if(result==6){safe->owner.renameClips(ids);return;}if(result==10||result==5)safe->owner.app.set_clip_colors(ids,result==5?std::nullopt:std::optional<std::uint32_t>{*color});else if(result==1)safe->owner.app.split_clips(ids,cut);else if(result==2){const auto current=safe->owner.project();std::vector<mrs::Id> chosen;for(const auto& item:current->clips)if(safe->owner.selectedClips.contains(item.id.value)||item.id==safe->owner.selectedClip)chosen.push_back(item.id);if(chosen!=ids)throw std::runtime_error("Selection changed; reopen clip menu");safe->owner.action(45);}else if(result==3)safe->owner.activateClip(safe->owner.app.merge_midi_clips(ids));else if(result==4)safe->owner.app.remove_clips(ids);});});
}
mrs::TranscriptionPlacement Arrangement::transcriptionRange(mrs::Id clip)const{
    mrs::TranscriptionPlacement p;if(selectedAudioRange&&selectedAudioRange->clip==clip&&selectedAudioRange->revision==owner.app.services().projects->state().revision){p.range_offset=selectedAudioRange->offset;p.range_length=selectedAudioRange->length;}return p;
}
bool Arrangement::clipEnvelopeDown(const juce::MouseEvent& e,bool remove,bool hitOnly){
    if(owner.standaloneLive||owner.knifeMode||owner.app.recording()||(!hitOnly&&!e.mods.isLeftButtonDown())||
       e.x<left||e.y<headerHeight()||owner.app.workspace()==mrs::desktop::Workspace::live)return false;
    const auto id=clipAt(e.position);if(!id)return false;
    const auto p=owner.project();const auto c=std::ranges::find(p->clips,*id,&mrs::Clip::id);
    if(c==p->clips.end()||!c->midi||clipInCollapsedFolder(*c))return false;
    const auto prefs=automationPrefs(owner.app.clip_automation_preferences(),*id);
    if(!prefs.visible)return false;
    const auto r=clipRect(*c),area=r.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);
    if(area.getHeight()<=1||!area.expanded(5).contains(e.position)||automationBadge(*p,*c,r).contains(e.position)||
       riffAdaptBadge(*p,*c,r).contains(e.position))return false;
    const auto& m=*c->midi;const auto key=resolvedAutomation(m,prefs);if(!key)return false;
    const mrs::Timeline time(p->time,p->sample_rate);
    const auto tick=m.source_offset+time.to_ticks(sampleAt(e.position.x,false))-m.start;
    const auto begin=m.source_offset,end=begin+m.length;
    const auto y=[&](double v){return area.getBottom()-float(v)*area.getHeight();};
    std::optional<std::size_t> hit,a,b;float distance=6.f;
    for(std::size_t i=0;i<m.events.size();++i){
        const auto& item=m.events[i];if(mrs::midi_automation_key(item)!=*key)continue;
        if(item.start>=begin&&item.start<=end){
            const auto x=float(left+double(time.to_samples(m.start+item.start-begin))/p->sample_rate*pixelsPerSecond-horizontal);
            const auto d=e.position.getDistanceFrom({x,y(mrs::midi_automation_normalized_value(item))});
            if(d<distance){hit=i;distance=d;}
        }
        if(item.start<=tick){if(!a||item.start>=m.events[*a].start)a=i;}
        else if(!b||item.start<m.events[*b].start)b=i;
    }
    if(hitOnly&&hit)return true;
    if(remove){
        if(!hit)return false;
        clipEnvelope.reset();clearAutomationSelection();auto events=m.events;events.erase(events.begin()+*hit);
        owner.run([&]{owner.app.set_midi_events(*id,std::move(events));});repaint();return true;
    }
    if(!hit){
        if(!a){
            if(hitOnly)return false;
            if(e.mods.isCtrlDown()&&!remove){selectedAutomationRow.reset();selectedAutomationTicks.clear();if(selectedEnvelopeClip!=*id){selectedEnvelopeClip=*id;selectedEnvelopePoints.clear();}automationMarquee=AutomationMarquee{{},*id,*key,e.position,{e.position,e.position},{},selectedEnvelopePoints};repaint();return true;}return false;
        }
        const auto& first=m.events[*a];
        const auto value=b?mrs::midi_automation_normalized_value(first,m.events[*b],double(tick-first.start)/(m.events[*b].start-first.start)):
                           mrs::midi_automation_normalized_value(first);
        if(std::abs(e.position.y-y(value))>5){
            if(hitOnly)return false;
            if(e.mods.isCtrlDown()&&!remove){selectedAutomationRow.reset();selectedAutomationTicks.clear();if(selectedEnvelopeClip!=*id){selectedEnvelopeClip=*id;selectedEnvelopePoints.clear();}automationMarquee=AutomationMarquee{{},*id,*key,e.position,{e.position,e.position},{},selectedEnvelopePoints};repaint();return true;}return false;
        }
    }
    if(hitOnly||e.getNumberOfClicks()>1)return true;
    if(hit){selectedAutomationRow.reset();selectedAutomationTicks.clear();if(selectedEnvelopeClip!=*id){selectedEnvelopeClip=*id;selectedEnvelopePoints.clear();}std::erase_if(selectedEnvelopePoints,[&](const auto& value){return std::ranges::none_of(m.events,[&](const auto& item){return item.id.value==value;});});const auto& event=m.events[*hit];if(e.mods.isCtrlDown()){if(!selectedEnvelopePoints.erase(event.id.value))selectedEnvelopePoints.insert(event.id.value);repaint();return true;}if(!selectedEnvelopePoints.contains(event.id.value))selectedEnvelopePoints={event.id.value};}else clearAutomationSelection();
    const bool bend=!hit&&(e.mods.isCtrlDown()||e.mods.isAltDown());
    if(bend&&(!b||mrs::midi_automation_steps(*key)))return true;
    ClipEnvelopeDrag gesture{*id,m,m,r,area,e.position,hit?*hit:*a,b.value_or(0),bend,!hit&&!bend};
    if(bend&&e.mods.isAltDown()){
        auto& item=gesture.preview.events[*a];item.bend=0;item.control_x=item.kind==2?0.f:.5f;
        owner.run([&]{owner.app.set_midi_events(*id,std::move(gesture.preview.events));});repaint();return true;
    }
    if(gesture.created){
        const auto snapped=std::clamp(begin+time.to_ticks(sampleAt(e.position.x,!e.mods.isShiftDown()))-m.start,begin,end);
        if(snapped<=m.events[*a].start||(b&&snapped>=m.events[*b].start)||m.events.size()>=8192)return true;
        auto item=m.events[*a];item.id=mrs::new_id();item.start=snapped;item.control_x=0;item.bend=0;
        gesture.index=m.events.size();gesture.preview.events.push_back(item);
    }
    if(!bend){gesture.anchor=gesture.preview.events[gesture.index];gesture.sweepOrigin=mrs::new_id();selectedEnvelopeClip=*id;
        if(hit&&selectedEnvelopePoints.size()>1){for(const auto& item:m.events)if(selectedEnvelopePoints.contains(item.id.value)&&mrs::midi_automation_key(item)==*key)gesture.group.push_back(item);}
        else selectedEnvelopePoints={gesture.anchor->id.value};}
    drag.reset();dragTrack.reset();dragGroup.clear();clipEnvelope=std::move(gesture);
    setMouseCursor(bend?juce::MouseCursor::UpDownResizeCursor:juce::MouseCursor::NormalCursor);
    updateClipEnvelope(e);return true;
}
void Arrangement::updateClipEnvelope(const juce::MouseEvent& e){
    auto& gesture=*clipEnvelope;
    const auto& m=gesture.original;
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    const auto tick=[&](float x,bool snap){return m.source_offset+time.to_ticks(sampleAt(x,snap))-m.start;};
    if(!gesture.created&&gesture.origin.getDistanceFrom(e.position)<2.f){gesture.preview.events=m.events;if(gesture.anchor){gesture.index=std::ranges::find(gesture.preview.events,gesture.anchor->id,&mrs::MidiChannelEvent::id)-gesture.preview.events.begin();}repaint();return;}
    if(gesture.curve){auto& item=gesture.preview.events[gesture.index];item=m.events[gesture.index];
        const auto& last=m.events[gesture.right];
        const auto width=double(last.start-item.start);
        const auto start=float((tick(gesture.origin.x,false)-item.start)/width);
        if(start<=0||start>=1)return;
        const auto shape=dragAutomationBend(mrs::midi_automation_normalized_value(item),mrs::midi_automation_normalized_value(last),
            mrs::midi_automation_normalized_value(item,last,start),item.control_x,start,
            float((tick(e.position.x,false)-tick(gesture.origin.x,false))/width),(gesture.origin.y-e.position.y)/gesture.area.getHeight());
        item.control_x=shape.x;item.bend=juce::roundToInt(shape.depth*(item.kind==5?16383:127));
    }else{
        if(!gesture.anchor)return;auto item=*gesture.anchor;
        if(gesture.group.size()>1){
            auto delta=tick(e.position.x,!e.mods.isShiftDown())-item.start;
            const auto dv=juce::roundToInt((gesture.origin.y-e.position.y)/gesture.area.getHeight()*(item.kind==5?16383:127));
            gesture.preview.events=m.events;selectedEnvelopePoints=placeMidiAutomationGroup(gesture.preview.events,gesture.group,mrs::midi_automation_key(item),m.source_offset,m.source_offset+m.length,delta,dv,false);
            gesture.index=std::ranges::find(gesture.preview.events,item.id,&mrs::MidiChannelEvent::id)-gesture.preview.events.begin();repaint();return;
        }
        item.start=std::clamp(tick(e.position.x,!e.mods.isShiftDown()),m.source_offset,m.source_offset+m.length);
        const auto v=std::clamp((gesture.area.getBottom()-e.position.y)/gesture.area.getHeight(),0.f,1.f);
        mrs::set_midi_event_value(item,item.kind==5?juce::roundToInt(v*16383)-8192:juce::roundToInt(v*127));
        gesture.preview.events=m.events;if(gesture.created)gesture.preview.events.push_back(*gesture.anchor);
        sweepMidiAutomation(gesture.preview.events,*gesture.anchor,item,gesture.sweepOrigin);
        gesture.index=std::ranges::find(gesture.preview.events,item.id,&mrs::MidiChannelEvent::id)-gesture.preview.events.begin();
    }
    repaint();
}
void Arrangement::updateAutomationMarquee(juce::Point<float> pt){
    if(!automationMarquee)return;
    auto& box=*automationMarquee;box.box=juce::Rectangle<float>(box.origin,pt);const auto p=owner.project();
    if(box.row){const auto& row=*box.row;const auto lane=automationLane(row);const float y=headerHeight()+row.y-vertical;box.box=box.box.getIntersection({float(left),y,float(getWidth()-left),float(row.height)});
        selectedAutomationTicks=box.ticks;for(const auto& item:lane.points)if(box.box.expanded(.5f).contains(automationPoint(row,item)))selectedAutomationTicks.insert(item.tick);
    }else if(box.clip&&box.key){
        const auto c=std::ranges::find(p->clips,*box.clip,&mrs::Clip::id);if(c==p->clips.end()||!c->midi)return;
        const auto r=clipRect(*c),area=r.withTrimmedTop(23.f).withTrimmedBottom(3.f).reduced(2.f,3.f);box.box=box.box.getIntersection(area.expanded(4));
        const auto& m=*c->midi;const mrs::Timeline time(p->time,p->sample_rate);
        selectedEnvelopePoints=box.ids;for(const auto& item:m.events)if(mrs::midi_automation_key(item)==*box.key&&item.start>=m.source_offset&&item.start<=m.source_offset+m.length){
            const auto x=float(left+double(time.to_samples(m.start+item.start-m.source_offset))/p->sample_rate*pixelsPerSecond-horizontal);
            const auto y=area.getBottom()-static_cast<float>(mrs::midi_automation_normalized_value(item))*area.getHeight();if(box.box.expanded(.5f).contains(juce::Point<float>{x,y}))selectedEnvelopePoints.insert(item.id.value);}
    }repaint();
}
void Arrangement::mouseDown(const juce::MouseEvent& e){
    if(automationKnob&&automationKnob->captured){finishAutomationKnob();return;}
    grabKeyboardFocus();rulerSeeking=false;fadeDrag.reset();shiftRemove=false;
    if(automationMouseDown(e)||clipEnvelopeDown(e))return;
    clearAutomationSelection();
    if(!owner.knifeMode&&!owner.app.recording()&&(e.mods.isPopupMenu()||(!e.mods.isAnyModifierKeyDown()&&e.mods.isLeftButtonDown()))){
        if(const auto id=clipAt(e.position)){const auto p=owner.project();const auto c=std::ranges::find(p->clips,*id,&mrs::Clip::id);
            if(c!=p->clips.end()&&automationBadge(*p,*c,clipRect(*c)).contains(e.position)){
                drag.reset();dragTrack.reset();dragGroup.clear();
                if(e.mods.isPopupMenu())automationMenu(*id,e.getScreenPosition());else owner.run([&]{toggleClipAutomation(*id);});
                repaint();return;
            }
        }
    }
    if(e.mods.isPopupMenu()){if(const auto id=clipAt(e.position))clipMenu(*id,e.getScreenPosition());return;}if(e.x<left||!e.mods.isLeftButtonDown())return;
    if(e.y<headerHeight()){if(sections->isVisible()&&sections->getBounds().contains(e.getPosition())){const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const auto sample=std::clamp<mrs::Sample>(static_cast<mrs::Sample>(std::llround((e.position.x-left+horizontal)*p->sample_rate/pixelsPerSecond)),0,mrs::max_sample);for(const auto& section:p->sections)if(time.to_samples(section.start)<=sample&&sample<time.to_samples(section.end)){owner.run([&]{owner.app.musical().seek_section(section.id);});break;}return;}if(e.y<20){
            if(e.mods.isShiftDown()&&!owner.standaloneLive){
                if(!owner.app.recording()){
                    rulerLoop=RulerLoopDrag{owner.app.services().projects,e.position.x,sampleAt(e.position.x),{}};
                    setMouseCursor(juce::MouseCursor::CrosshairCursor);
                }
                return;
            }
            rulerSeeking=!owner.app.recording();owner.run([&]{owner.app.seek(seekSampleAt(e.position.x));});
        }return;}
    chords->clearSelection();
    markers->clearSelection();
    sections->clearSelection();
    keys->clearSelection();meters->clearSelection();tempos->clearSelection();
    const auto p=owner.project();const int index=trackAt(e.position.y);if(index>=0&&index<static_cast<int>(p->tracks.size()))owner.selectTrack(p->tracks[static_cast<std::size_t>(index)].id,e.mods);
    rangeSource.reset();dragGroup.clear();dragTrackDelta=0;copyDrag=false;dragMoved=false;transcriptionDrop=false;selectingAudioRange=false;
    if(const auto id=clipAt(e.position)){
        const auto c=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& clip){return clip.id==*id;});
        if(!owner.knifeMode&&!owner.app.recording()&&!e.mods.isCtrlDown()&&!e.mods.isAltDown()&&!e.mods.isShiftDown()&&riffAdaptBadge(*p,*c,clipRect(*c)).contains(e.position)){
            drag.reset();dragGroup.clear();owner.activateClip(c->id);
            owner.run([&]{owner.app.set_clip_riff_adapt_enabled(c->id,!c->midi->riff_adapt_enabled);});repaint();return;
        }
        if(e.mods.isCtrlDown()&&!c->midi&&!owner.app.recording()&&!owner.standaloneLive){
            owner.activateClip(c->id);drag.reset();dragGroup.clear();selectingAudioRange=true;
            audioRangeAnchor=rangePoint(*c,e.position.x);
            selectedAudioRange=AudioRange{c->id,audioRangeAnchor,0,owner.app.services().projects->state().revision};repaint();return;
        }
        if(selectedAudioRange&&selectedAudioRange->clip!=c->id)selectedAudioRange.reset();
        if(owner.knifeMode){std::vector<mrs::Id> ids;if(owner.selectedClips.contains(c->id.value)){for(const auto& item:p->clips)if(owner.selectedClips.contains(item.id.value))ids.push_back(item.id);}else ids.push_back(c->id);owner.run([&]{const auto right=owner.app.split_clips(ids,sampleAt(e.position.x,!e.mods.isShiftDown()));owner.activateClip(right.front());owner.selectedClips.clear();for(const auto& id:right)owner.selectedClips.insert(id.value);});return;}
        const auto edge=edgeAt(*c,e.position);
        if(e.mods.isAltDown()&&edge&&!c->midi&&!owner.standaloneLive){
            owner.activateClip(c->id);
            if(owner.app.recording()||owner.app.engine()->state().playback==mrs::PlaybackState::playing)return;
            const auto store=owner.app.services().projects;
            stretchDrag=StretchDrag{*c,*c,store,store->state().revision,owner.app.clip_stretch_backend(*c),edge,e.position.x};
            setMouseCursor(bracketCursor(edge>0,true));repaint();return;
        }
        copyDrag=e.mods.isAltDown();trim=copyDrag?0:edge;auto selection=owner.selectedClips;if(owner.selectedClip)selection.insert(owner.selectedClip->value);
        const bool wasSelected=selection.contains(c->id.value);
        shiftRemove=e.mods.isShiftDown()&&!copyDrag&&wasSelected;
        if(e.mods.isShiftDown())selection.insert(c->id.value);else if(!selection.contains(c->id.value))selection={c->id.value};
        owner.activateClip(c->id);owner.selectedClips=std::move(selection);if(owner.app.recording())return;
        if(!clipInCollapsedFolder(*c)&&!c->midi&&!copyDrag&&!e.mods.isShiftDown()&&
           (!owner.standaloneLive||owner.app.engine()->state().playback!=mrs::PlaybackState::playing)){
            if(const auto target=fadeHit(*c,clipRect(*c),e.position,wasSelected&&!owner.standaloneLive,p->freeze_for(c->track)!=nullptr)){
                fadeDrag=FadeDrag{*c,owner.app.services().projects,c->fade_in,c->fade_out,c->fade_curves,
                                  target->right,target->shape,e.position.y};
                drag.reset();dragGroup.clear();repaint();return;
            }
        }

        if(rangeZone(*c,e)){
            drag.reset();
            owner.selectedClips={c->id.value};
            selectingAudioRange=true;
            audioRangeAnchor=rangePoint(*c,e.position.x);
            selectedAudioRange=AudioRange{c->id,audioRangeAnchor,0,owner.app.services().projects->state().revision};
            setMouseCursor(juce::MouseCursor::CrosshairCursor);
            repaint();return;
        }
        if(copyDrag&&selectedAudioRange&&selectedAudioRange->clip==c->id&&
           selectedAudioRange->revision==owner.app.services().projects->state().revision){
            const mrs::Timeline timeline(p->time,p->sample_rate);
            const auto first=mrs::clip_start(*c,timeline)+selectedAudioRange->offset;
            const auto last=first+selectedAudioRange->length;
            const auto hit=sampleAt(e.position.x,false);
            if(hit>=first&&hit<last){
                auto part=*c;
                bool ready=false;
                owner.run([&]{
                    if(part.midi)mrs::trim_midi_source(*part.midi,timeline.to_ticks(first),timeline.to_ticks(last));
                    else mrs::trim_audio_source(part,first,last,owner.app.source_frames(c->id));
                    ready=true;
                });
                if(!ready)return;
                rangeSource=*c;
                dragGroup.push_back(std::move(part));
                owner.selectedClips={c->id.value};
            }
        }
        if(!rangeSource){
            if(!copyDrag)selectedAudioRange.reset();
            for(const auto& item:p->clips)if(owner.selectedClips.contains(item.id.value))dragGroup.push_back(item);
        }
        drag=*c;const mrs::Timeline time(p->time,p->sample_rate);drag->start=mrs::clip_start(*c,time);drag->length=mrs::clip_end(*c,time)-drag->start;
        if(rangeSource){drag->start+=selectedAudioRange->offset;drag->length=selectedAudioRange->length;}
        dragX=e.position.x;dragY=e.position.y;dragStart=trimStart=drag->start;trimEnd=drag->start+drag->length;
        trimPreviews.clear();trimFrames.clear();if(trim){bool ready=false;owner.run([&]{for(const auto& item:dragGroup)if(!item.midi)trimFrames[item.id.value]=owner.app.source_frames(item.id);dragSourceFrames=c->midi?0:trimFrames.at(c->id.value);ready=true;});if(!ready){drag.reset();dragGroup.clear();return;}trimPreviews=dragGroup;}
        setMouseCursor(trim?bracketCursor(trim>0):juce::MouseCursor(juce::MouseCursor::NormalCursor));repaint();return;
    }
    selectedAudioRange.reset();drag.reset();dragTrack.reset();selecting=true;selectionOrigin=e.position;selectionBox={e.position,e.position};selectionBase=e.mods.isShiftDown()?owner.selectedClips:std::set<std::string>{};if(e.mods.isShiftDown()&&owner.selectedClip)selectionBase.insert(owner.selectedClip->value);owner.selectedClips=selectionBase;if(selectionBase.empty())owner.selectedClip.reset();repaint();
}
void Arrangement::mouseDrag(const juce::MouseEvent& e){
    if(automationMarquee){updateAutomationMarquee(e.position);return;}
    if(pendingAutomationClick){
        const auto& origin=pendingAutomationClick->origin;
        if(origin.getDistanceFrom(e.position)<2.f)return;
        selectedAutomationRow=pendingAutomationClick->row;
        automationMarquee=AutomationMarquee{selectedAutomationRow,{},{},origin,{origin,origin},{},{}};
        pendingAutomationClick.reset();
        updateAutomationMarquee(e.position);return;
    }
    if(automationKnob){moveAutomationKnob(e.getScreenPosition().toFloat());return;}
    if(clipEnvelope){updateClipEnvelope(e);return;}
    if(automationResize){automationResize->height=std::clamp(automationResize->row.height+e.getScreenY()-automationResize->originY,mrs::TrackAutomationLane::minimum_height,mrs::TrackAutomationLane::maximum_height);rebuildFolderLayout();resized();repaint();return;}
    if(automationDrag){updateAutomationDrag(e);return;}
    if(rulerLoop){updateRulerLoop(e.position.x);repaint();return;}
    if(stretchDrag){updateStretchDrag(e.position.x,owner.snap&&!e.mods.isShiftDown());repaint();return;}
    if(selectingAudioRange&&selectedAudioRange){for(const auto& c:owner.project()->clips)if(c.id==selectedAudioRange->clip){const auto end=rangePoint(c,e.position.x);selectedAudioRange->offset=std::min(audioRangeAnchor,end);selectedAudioRange->length=std::abs(end-audioRangeAnchor);}repaint();return;}
    if(drag&&!trim&&!drag->midi&&dragGroup.size()==1&&!owner.standaloneLive&&!clipInCollapsedFolder(*drag)){const auto p=owner.project();const auto target=trackAt(e.position.y);if(e.x>=left&&target>=0&&target<static_cast<int>(p->tracks.size())&&p->tracks[static_cast<std::size_t>(target)].kind==mrs::TrackKind::instrument&&e.getDistanceFromDragStart()>=2){transcriptionDrop=true;dragTrack=p->tracks[static_cast<std::size_t>(target)].id;dragStart=sampleAt(e.position.x);dragMoved=true;setMouseCursor(juce::MouseCursor::CopyingCursor);setTooltip(juce::String::fromUTF8("Convert stem to MIDI · Instrument Track"));repaint();return;}transcriptionDrop=false;}
    if(fadeDrag){
        auto& fade=*fadeDrag;
        const auto rect=clipRect(fade.original);
        auto& duration=fade.right?fade.out:fade.in;
        auto& curve=fade.right?fade.curves.out:fade.curves.in;
        const auto originalCurve=fade.right?fade.original.fade_curves.out:fade.original.fade_curves.in;
        if(fade.shape){
            constexpr auto full=mrs::FadeCurves::sine;
            const auto middleRange=mrs::fade_curve_gain(.5f,full)-mrs::fade_curve_gain(.5f,-full);
            const FadeGeometry geometry(fade.original,rect,fade.right);
            const float limit=static_cast<float>(full);
            const float units=2.f*limit/(middleRange*juce::jmax(1.f,geometry.height()));
            const float value=static_cast<float>(originalCurve)+(fade.originY-e.position.y)*units;
            curve=juce::roundToInt(juce::jlimit(-limit,limit,value));
        }else{
            const auto pixels=static_cast<double>(fade.right?rect.getRight()-e.position.x:e.position.x-rect.getX());
            const auto fraction=std::clamp(pixels/juce::jmax(1.,static_cast<double>(rect.getWidth())),0.,1.);
            duration=static_cast<mrs::Sample>(std::llround(fraction*static_cast<double>(fade.original.length)));
            const auto originalDuration=fade.right?fade.original.fade_out:fade.original.fade_in;
            const auto defaultCurve=owner.standaloneLive?0:mrs::FadeCurves::sine;
            curve=duration?(originalDuration?originalCurve:defaultCurve):0;
        }
        repaint();return;
    }
    if(rulerSeeking){if(e.x>=left&&e.y>=0&&e.y<20)owner.run([&]{owner.app.seek(seekSampleAt(e.position.x));});return;}if(selecting){selectionBox=juce::Rectangle<float>(selectionOrigin,e.position).getIntersection(juce::Rectangle<float>(static_cast<float>(left),static_cast<float>(headerHeight()),static_cast<float>(getWidth()-left),static_cast<float>(getHeight()-headerHeight())));owner.selectedClips=selectionBase;owner.selectedClip=selectionBase.empty()?std::nullopt:std::optional<mrs::Id>{mrs::Id{*selectionBase.begin()}};for(const auto& c:owner.project()->clips)if(clipRect(c).intersects(selectionBox)){owner.selectedClips.insert(c.id.value);if(!owner.selectedClip)owner.selectedClip=c.id;}repaint();return;}if(!drag)return;
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);auto delta=static_cast<mrs::Sample>((e.x-dragX)/pixelsPerSecond*p->sample_rate);if(trim){updateTrim(delta,owner.snap&&!e.mods.isShiftDown());repaint();return;}if(!trim){mrs::Sample low=-mrs::max_sample,high=mrs::max_sample;for(const auto& c:dragGroup){const auto start=mrs::clip_start(c,time);low=std::max(low,-start);high=std::min(high,mrs::max_sample-mrs::clip_end(c,time));}delta=std::clamp(delta,low,high);// Vertical audio moves retain even an off-grid start until deliberate horizontal motion.
        if(!drag->midi && std::abs(e.position.x-dragX)<5.f && (std::abs(e.position.y-dragY)>=5 || delta==0))delta=0;
        else if(owner.snap&&!e.mods.isShiftDown())delta=std::clamp(snapMotion(drag->start,delta),low,high);
    }dragStart=juce::jmax<mrs::Sample>(0,drag->start+delta);
    dragMoved=dragMoved||std::abs(e.x-dragX)>=2;
    if(clipInCollapsedFolder(*drag)){repaint();return;}

    const auto anchor=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==drag->track;});if(anchor==p->tracks.end()){keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));return;}const int targetIndex=trackAt(e.position.y);if(targetIndex<0){repaint();return;}
    // A folder's Bus row is a channel, not a clip lane: keep the last valid target.
    if(targetIndex<static_cast<int>(p->tracks.size())&&p->tracks[static_cast<std::size_t>(targetIndex)].kind==mrs::TrackKind::bus){repaint();return;}int wanted=targetIndex-static_cast<int>(anchor-p->tracks.begin()),low=0,high=static_cast<int>(p->tracks.size())-1;if(!dragGroup.empty()){low=-static_cast<int>(p->tracks.size());high=static_cast<int>(p->tracks.size());for(const auto& c:dragGroup){const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& item){return item.id==c.track;});const int at=static_cast<int>(t-p->tracks.begin());low=std::max(low,-at);high=std::min(high,static_cast<int>(p->tracks.size())-1-at);}}dragTrackDelta=std::clamp(wanted,low,high);dragTrack=p->tracks[static_cast<std::size_t>(static_cast<int>(anchor-p->tracks.begin())+dragTrackDelta)].id;dragMoved=dragMoved||std::abs(e.x-dragX)>=2||dragTrackDelta!=0;repaint();
}
void Arrangement::mouseUp(const juce::MouseEvent& e){
    if(pendingAutomationClick){
        const auto [row,origin,snap]=*pendingAutomationClick;
        pendingAutomationClick.reset();
        if(origin.getDistanceFrom(e.position)>=2.f||owner.app.recording())return;
        const auto project=owner.project();
        const auto tick=mrs::Timeline(project->time,project->sample_rate).to_ticks(sampleAt(origin.x,snap));
        auto lane=automationLane(row);
        const auto at=std::ranges::lower_bound(lane.points,tick,{},&mrs::TrackAutomationPoint::tick);
        if(at==lane.points.end()||at->tick!=tick){
            if(lane.points.size()>=8192)return;
            const auto y=headerHeight()+row.y-vertical;
            lane.points.insert(at,{tick,automationValue(lane,(y+row.height-7.f-origin.y)/(row.height-14.f))});
            owner.run([&]{owner.app.set_track_automation(row.track,std::move(lane));});
        }
        selectedAutomationRow=row;selectedAutomationTicks={tick};repaint();return;
    }
    if(automationMarquee){updateAutomationMarquee(e.position);automationMarquee.reset();repaint();return;}
    if(automationKnob){if(!automationKnob->captured)finishAutomationKnob();return;}
    if(clipEnvelope){
        updateClipEnvelope(e);auto change=std::move(*clipEnvelope);clipEnvelope.reset();
        setMouseCursor(juce::MouseCursor::NormalCursor);
        if(change.preview.events!=change.original.events&&!owner.app.recording())owner.run([&]{
            const auto p=owner.project();const auto c=std::ranges::find(p->clips,change.id,&mrs::Clip::id);
            if(c!=p->clips.end()&&c->midi&&*c->midi==change.original)owner.app.set_midi_events(change.id,std::move(change.preview.events));
        });
        repaint();return;
    }
    if(automationResize){const auto change=*automationResize;automationResize.reset();owner.run([&]{owner.app.set_track_automation_view(change.row.track,change.row.target,true,change.height);});rebuildFolderLayout();resized();repaint();return;}
    if(automationDrag){updateAutomationDrag(e);auto change=std::move(*automationDrag);automationDrag.reset();setMouseCursor(juce::MouseCursor::NormalCursor);if(change.lane!=change.original)owner.run([&]{owner.app.set_track_automation(change.row.track,std::move(change.lane));});repaint();return;}
    if(rulerLoop){
        updateRulerLoop(e.position.x);
        const auto range=rulerLoop->preview;
        rulerLoop.reset();mouseMove(e);repaint();
        if(range)owner.run([&]{
            owner.app.services().transport->set_loop(range);
            loopProject=owner.app.services().projects;customLoop=range;
        });
        return;
    }
    if(stretchDrag){
        updateStretchDrag(e.position.x,owner.snap&&!e.mods.isShiftDown());
        const auto gesture=std::move(*stretchDrag);
        stretchDrag.reset();mouseMove(e);repaint();
        if(gesture.preview.length!=gesture.original.length)owner.run([&]{
            if(owner.app.services().projects!=gesture.store||gesture.store->state().revision!=gesture.revision)
                throw std::runtime_error("Project changed; retry time stretch");
            owner.app.set_clip_stretch(gesture.original.id,gesture.preview.stretch->parameters,false,
                gesture.edge<0?mrs::StretchAnchor::end:mrs::StretchAnchor::start);
        });
        return;
    }
    if(selectingAudioRange){
        selectingAudioRange=false;
        if(selectedAudioRange&&!selectedAudioRange->length)selectedAudioRange.reset();
        repaint();return;
    }
#if defined(MRS_TRANSCRIPTION_UI)
    if(transcriptionDrop&&drag&&dragTrack){
        const auto clip=drag->id;const auto baseline=dragGroup.front();auto placement=transcriptionRange(clip);placement.target_track=dragTrack;placement.position=sampleAt(e.position.x);
        const auto p=owner.project();const auto row=trackAt(e.position.y);const bool valid=e.x>=left&&row>=0&&row<static_cast<int>(p->tracks.size())&&p->tracks[static_cast<std::size_t>(row)].id==*dragTrack;
        cancelGesture();if(valid)owner.run([&]{const auto current=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==clip;});if(current==p->clips.end()||*current!=baseline)throw std::runtime_error("Source clip changed; retry conversion");showTranscription(owner,clip,placement,e.getScreenPosition());});return;
    }
#endif

    if(fadeDrag){
        auto fade=std::move(*fadeDrag);
        fadeDrag.reset();
        owner.run([&]{
            if(owner.app.services().projects!=fade.store)throw std::runtime_error("Project changed; retry fade");
            owner.app.set_clip_fades(fade.original,fade.in,fade.out,fade.curves);
        });
        repaint();return;
    }
    if(drag&&shiftRemove&&!dragMoved&&std::abs(e.x-dragX)<2){owner.selectedClips.erase(drag->id.value);owner.selectedClip=owner.selectedClips.empty()?std::nullopt:std::optional<mrs::Id>{mrs::Id{*owner.selectedClips.begin()}};drag.reset();dragGroup.clear();shiftRemove=false;repaint();return;}
    shiftRemove=false;
    if(rulerSeeking){rulerSeeking=false;return;}
    if(selecting){selecting=false;selectionBox={};owner.refresh();return;}
    if(!drag)return;const auto c=*drag;const auto delta=dragStart-c.start,begin=trimStart,end=trimEnd;const auto trackDelta=dragTrackDelta,edge=trim;const bool copy=copyDrag;
#ifdef MRS_HAS_ARA
    if(!copy&&!dragMoved&&std::abs(e.x-dragX)<2)owner.followAra(c.id);
#endif
    const auto source=std::move(rangeSource);
    rangeSource.reset();
    const auto baseline=dragGroup;std::vector<mrs::Id> group;for(const auto& clip:baseline)group.push_back(clip.id);
    drag.reset();dragTrack.reset();dragGroup.clear();dragTrackDelta=0;trim=0;copyDrag=false;dragMoved=false;setMouseCursor(juce::MouseCursor::NormalCursor);
    if(source){
        if(selectedAudioRange&&(std::abs(e.x-dragX)>=2||trackDelta!=0))owner.run([&]{
            if(selectedAudioRange->revision!=owner.app.services().projects->state().revision)
                throw std::runtime_error("Project changed; reselect the range");
            const auto id=owner.app.copy_clip_range(*source,selectedAudioRange->offset,c.length,dragStart,trackDelta);
            selectedAudioRange.reset();
            owner.activateClip(id);owner.selectedClips={id.value};
        });
    }else if(edge){if(begin!=c.start||end!=c.start+c.length)owner.run([&]{owner.app.trim_clips(baseline,edge<0?begin-c.start:end-c.start-c.length,edge<0);});}
    else if(std::abs(e.x-dragX)>=2||trackDelta!=0)owner.run([&]{if(copy){const auto p=owner.project();for(const auto& original:baseline){const auto current=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& item){return item.id==original.id;});if(current==p->clips.end()||*current!=original)throw std::runtime_error("Source clip changed; retry copy drag");}const auto copied=owner.app.copy_clips(std::move(group),delta,trackDelta);owner.activateClip(copied.front());owner.selectedClips.clear();for(const auto& id:copied)owner.selectedClips.insert(id.value);}else owner.app.move_clips(std::move(group),delta,trackDelta);});
    repaint();
}
bool Arrangement::automationClipboardAction(int action){
    if(owner.standaloneLive||owner.app.recording())return false;
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    if(selectedAutomationRow&&(!selectedAutomationTicks.empty()||action==2)){
        const auto row=*selectedAutomationRow;auto lane=automationLane(row);std::vector<mrs::TrackAutomationPoint> group;
        for(const auto& item:lane.points)if(selectedAutomationTicks.contains(item.tick))group.push_back(item);
        if(action==0){if(group.empty())return false;trackAutomationClipboard=group;trackAutomationClipboardKind=row.target.kind;midiAutomationClipboard.clear();return true;}
        if(action==2){if(trackAutomationClipboardKind!=row.target.kind||trackAutomationClipboard.empty())return false;group=trackAutomationClipboard;}
        if(group.empty())return false;
        const auto first=std::ranges::min(group,{},&mrs::TrackAutomationPoint::tick).tick,last=std::ranges::max(group,{},&mrs::TrackAutomationPoint::tick).tick;
        const auto delta=action==1?musicalDuplicateDelta(time,first,std::min(mrs::max_tick,last+1),group.size(),nextArrangerGridDelta(p->time,first,displaySpacing())):snapTick(time.to_ticks(owner.app.engine()->state().sample))-first;
        auto selected=placeTrackAutomationGroup(lane.points,group,row.target.kind,lane.steps,delta,0,true,action==2);
        if(!selected.empty())owner.run([&]{owner.app.set_track_automation(row.track,std::move(lane));selectedAutomationTicks=std::move(selected);});repaint();return true;
    }
    if(selectedEnvelopeClip&&(!selectedEnvelopePoints.empty()||action==2)){
        const auto id=*selectedEnvelopeClip;const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
        if(c==p->clips.end()||!c->midi)return false;const auto& m=*c->midi;
        const auto prefs=automationPrefs(owner.app.clip_automation_preferences(),id);const auto key=resolvedAutomation(m,prefs);if(!key)return false;
        std::vector<mrs::MidiChannelEvent> group;for(const auto& item:m.events)if(selectedEnvelopePoints.contains(item.id.value)&&mrs::midi_automation_key(item)==*key)group.push_back(item);
        if(action==0){if(group.empty())return false;midiAutomationClipboard=group;midiAutomationClipboardKind=key->type;trackAutomationClipboard.clear();return true;}
        if(action==2){if(midiAutomationClipboardKind!=key->type||midiAutomationClipboard.empty())return false;group=midiAutomationClipboard;}
        if(group.empty())return false;const auto first=std::ranges::min(group,{},&mrs::MidiChannelEvent::start).start,last=std::ranges::max(group,{},&mrs::MidiChannelEvent::start).start;
        const auto start=m.start+first-m.source_offset;
        const auto delta=action==1?musicalDuplicateDelta(time,start,std::min(mrs::max_tick,start+last-first+1),group.size(),nextArrangerGridDelta(p->time,start,displaySpacing())):snapTick(time.to_ticks(owner.app.engine()->state().sample))-start;
        auto events=m.events;auto selected=placeMidiAutomationGroup(events,group,*key,m.source_offset,m.source_offset+m.length,delta,0,true,action==2);
        if(!selected.empty())owner.run([&]{owner.app.set_midi_events(id,std::move(events));selectedEnvelopePoints=std::move(selected);});repaint();return true;
    }return false;
}
bool Arrangement::deleteSelectedAutomation(){
    if(owner.app.recording())return false;
    if(selectedAutomationRow&&!selectedAutomationTicks.empty()){
        const auto row=*selectedAutomationRow;auto lane=automationLane(row);
        std::erase_if(lane.points,[&](const auto& p){return selectedAutomationTicks.contains(p.tick);});
        clearAutomationSelection();owner.run([&]{owner.app.set_track_automation(row.track,std::move(lane));});repaint();return true;
    }
    if(selectedEnvelopeClip&&!selectedEnvelopePoints.empty()){
        const auto id=*selectedEnvelopeClip;const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
        if(c==p->clips.end()||!c->midi){clearAutomationSelection();return true;}
        auto events=c->midi->events;std::erase_if(events,[&](const auto& e){return selectedEnvelopePoints.contains(e.id.value);});
        clearAutomationSelection();owner.run([&]{owner.app.set_midi_events(id,std::move(events));});repaint();return true;
    }return false;
}
bool Arrangement::keyPressed(const juce::KeyPress& key){const auto c=key.getKeyCode();
    if(key.getModifiers().isCtrlDown()&&(c=='C'||c=='c'))return automationClipboardAction(0);
    if(key.getModifiers().isCtrlDown()&&(c=='V'||c=='v'))return automationClipboardAction(2);
    if(!key.getModifiers().isAnyModifierKeyDown()&&(c=='D'||c=='d')&&automationClipboardAction(1))return true;
    if(key.getKeyCode()==juce::KeyPress::backspaceKey||key.getKeyCode()==juce::KeyPress::deleteKey)return deleteSelectedAutomation();if(key.getKeyCode()!=juce::KeyPress::escapeKey)return false;if(rulerLoop||stretchDrag){cancelGesture();return true;}if(owner.app.wav_import_status().busy)owner.app.cancel_wav_import();if(owner.app.stretch_status().busy)owner.app.cancel_stretch();
#if defined(MRS_SEPARATION_UI)
if(owner.separationJob)owner.separationJob->cancel();
#endif
cancelGesture();clearAutomationSelection();return true;}
void Arrangement::cancelGesture(){pendingAutomationClick.reset();finishAutomationKnob();if(automationMarquee){selectedAutomationTicks=automationMarquee->ticks;selectedEnvelopePoints=automationMarquee->ids;automationMarquee.reset();}clipEnvelope.reset();automationDrag.reset();automationHover.reset();if(automationResize){automationResize.reset();rebuildFolderLayout();resized();}rangeSource.reset();if(selectingAudioRange)selectedAudioRange.reset();rulerLoop.reset();stretchDrag.reset();transcriptionDrop=false;selectingAudioRange=false;rulerSeeking=false;fadeDrag.reset();shiftRemove=false;setMouseCursor(juce::MouseCursor::NormalCursor);drag.reset();dragTrack.reset();dragGroup.clear();copyDrag=false;dragMoved=false;selecting=false;selectionBox={};repaint();}
void Arrangement::focusLost(FocusChangeType){cancelGesture();}
void Arrangement::wheel(float delta,juce::ModifierKeys mods,float x,float y){
    if(rulerLoop||stretchDrag)return;
    if(mods.isCtrlDown()&&mods.isShiftDown()){
        const auto before=static_cast<mrs::Sample>(std::clamp((x-left+horizontal)/pixelsPerSecond*owner.project()->sample_rate,0.,static_cast<double>(mrs::max_sample)));
        pixelsPerSecond=juce::jlimit(.1,2400.,pixelsPerSecond*std::pow(1.25,delta*4));
        horizontal=juce::jmax(0.,static_cast<double>(before)/owner.project()->sample_rate*pixelsPerSecond-(x-left));
    }else if(mods.isCtrlDown()){
        const int nextHeight=juce::jlimit(40,360,trackHeight+static_cast<int>(delta*96));
        if(nextHeight==trackHeight)return;

        const float cursorY=juce::jlimit(0.f,static_cast<float>(juce::jmax(0,getHeight()-headerHeight()-1)),y-headerHeight());
        const float anchor=vertical+cursorY;
        // Folder rows can be fixed-height headers or taller than a track.
        // Capture the offset within the actual row before rebuilding the layout.
        const auto folder=std::find_if(folderRows.begin(),folderRows.end(),[anchor](const auto& row){
            return anchor>=row.y&&anchor<row.y+row.height;
        });
        const auto folderIndex=static_cast<std::size_t>(folder-folderRows.begin());
        const bool inFolder=folder!=folderRows.end();
        const int track=inFolder?-1:trackAt(cursorY+headerHeight());
        const bool inTrack=track>=0&&track<static_cast<int>(trackPositions.size());
        const int rowTop=inFolder?folder->y:inTrack?trackY(track):contentHeight;
        const int rowHeight=inFolder?folder->height:inTrack?trackHeight:1;
        const float offset=(anchor-rowTop)/rowHeight;

        trackHeight=nextHeight;
        rebuildFolderLayout();
        const int nextTop=inFolder?folderRows[folderIndex].y:inTrack?trackY(track):contentHeight;
        const int nextRowHeight=inFolder?folderRows[folderIndex].height:inTrack?trackHeight:1;
        vertical=nextTop+offset*nextRowHeight-cursorY;
    }else if(mods.isShiftDown()){
        horizontal=juce::jmax(0.,horizontal-delta*160);
    }else{
        // A zoom can leave space after the last row. Regular scrolling can
        // move back from there without snapping or adding more empty space.
        const auto bottom=static_cast<float>(juce::jmax(0,contentHeight-juce::jmax(0,getHeight()-headerHeight())));
        vertical=juce::jlimit(0.f,juce::jmax(bottom,vertical),vertical-delta*128);
    }
    resized();repaint();
}
void Arrangement::mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w){const bool horizontalWheel=std::abs(w.deltaX)>std::abs(w.deltaY);wheel(horizontalWheel?w.deltaX:w.deltaY,horizontalWheel?juce::ModifierKeys(e.mods.getRawFlags()|juce::ModifierKeys::shiftModifier):e.mods,e.position.x,e.position.y);updateClipPluginOverlay();}
void Arrangement::mouseDoubleClick(const juce::MouseEvent& e){
    if(clipEnvelopeDown(e,true)||clipEnvelopeDown(e,false,true))return;
    if(automationRowAt(e.position)){automationDoubleClick(e);return;}
    if(stretchDrag||owner.knifeMode||!e.mods.isLeftButtonDown())return;
    if(const auto id=clipAt(e.position)){const auto p=owner.project();const auto c=std::ranges::find(p->clips,*id,&mrs::Clip::id);
        if(c!=p->clips.end()&&(automationBadge(*p,*c,clipRect(*c)).contains(e.position)||riffAdaptBadge(*p,*c,clipRect(*c)).contains(e.position)))return;
    }
    drag.reset();dragTrack.reset();dragGroup.clear();
    owner.run([&]{const auto p=owner.project();for(const auto& c:p->clips)if(clipRect(c).contains(e.position)){
        if(rangeZone(c,e)){
            selectingAudioRange=false;selectedAudioRange.reset();
            const auto cut=sampleAt(e.position.x);
            const mrs::Timeline time(p->time,p->sample_rate);
            if(cut<=mrs::clip_start(c,time)||cut>=mrs::clip_end(c,time))return;
            if(c.midi&&(time.to_ticks(cut)<=c.midi->start||time.to_ticks(cut)>=c.midi->start+c.midi->length))return;
            const auto right=owner.app.split_clips({c.id},cut).front();
            owner.activateClip(right);owner.selectedClips={right.value};return;
        }
        owner.selectedClip=c.id;
#ifdef MRS_HAS_ARA
        if(!c.midi&&owner.app.ara_status(c.source)!="unbound"){
            owner.selectedTrack=c.track;owner.selectedClips={c.id.value};owner.openAra(c.id);return;
        }
#endif
        owner.openClipEditor(c.id,c.midi.has_value()&&!owner.standaloneLive);return;
    }
    const int at=trackAt(e.position.y);if(e.x<left||e.y<headerHeight()||at<0||at>=static_cast<int>(p->tracks.size()))return;const auto& track=p->tracks[static_cast<std::size_t>(at)];if(track.kind==mrs::TrackKind::instrument){const mrs::Timeline t(p->time,p->sample_rate);owner.selectedClip=owner.app.create_midi_clip(track.id,t.to_ticks(sampleAt(e.position.x)));owner.openClipEditor(*owner.selectedClip,!owner.standaloneLive);}});
}
void Arrangement::zoom(double factor){const double anchor=juce::jmax(0.,(getWidth()-left)*.5);const auto before=(horizontal+anchor)/pixelsPerSecond;pixelsPerSecond=juce::jlimit(.1,2400.,pixelsPerSecond*factor);horizontal=juce::jmax(0.,before*pixelsPerSecond-anchor);resized();repaint();}
void Arrangement::fit(){const auto p=owner.project();const mrs::Timeline t(p->time,p->sample_rate);mrs::Sample end=p->sample_rate*16;for(const auto& c:p->clips)end=juce::jmax(end,mrs::clip_end(c,t));horizontal=0;pixelsPerSecond=juce::jlimit(.1,2400.,(getWidth()-left)*static_cast<double>(p->sample_rate)/end);repaint();}
bool Arrangement::isInterestedInFileDrag(const juce::StringArray& files){if(files.isEmpty())return false;
#ifdef MRS_VIDEO
    if(video && files.size()==1 && juce::File(files[0]).hasFileExtension("mp4;mov"))return true;
#endif
    bool midi=juce::File(files[0]).hasFileExtension("mid;midi");for(const auto& f:files)if(!juce::File(f).hasFileExtension(midi?"mid;midi":owner.standaloneLive?"wav":"wav;mp3"))return false;return true;}
std::optional<mrs::Id> Arrangement::midiDropTarget(int y) const {const int at=trackAt(static_cast<float>(y));const auto p=owner.project();if(y>=headerHeight()&&at>=0&&at<static_cast<int>(p->tracks.size())&&p->tracks[static_cast<std::size_t>(at)].kind==mrs::TrackKind::instrument)return p->tracks[static_cast<std::size_t>(at)].id;return {};}
mrs::Tick Arrangement::midiDropTick(int x) const {const auto p=owner.project();return mrs::Timeline(p->time,p->sample_rate).to_ticks(x<left?0:sampleAt(static_cast<float>(x)));}
void Arrangement::fileDragMove(const juce::StringArray& files,int x,int y){
    if(files!=dropFiles){dropFiles=files;dropParts.clear();
        {std::lock_guard lock(dropMutex);++dropGeneration;dropRequested=false;dropWaves.clear();pendingDropFiles.clear();
            if(isInterestedInFileDrag(files)&&files.size()<=128&&juce::File(files[0]).hasFileExtension("wav;mp3")){pendingDropFiles=files;dropRequested=true;dropWake.notify_one();}}
        if(isInterestedInFileDrag(files)&&juce::File(files[0]).hasFileExtension("mid;midi")){try{for(const auto& file:files){auto parts=mrs::load_midi_file(path(juce::File(file)));if(dropParts.size()+parts.size()>128)throw std::runtime_error("Too many MIDI parts");dropParts.insert(dropParts.end(),std::make_move_iterator(parts.begin()),std::make_move_iterator(parts.end()));}}catch(...){dropParts.clear();}}}
    dropPoint=y>=headerHeight()?std::optional<juce::Point<int>>{{x,y}}:std::nullopt;
    playhead.setVisible(files.isEmpty()||!juce::File(files[0]).hasFileExtension("wav;mp3"));repaint();
}
void Arrangement::fileDragExit(const juce::StringArray&){{std::lock_guard lock(dropMutex);++dropGeneration;dropRequested=false;pendingDropFiles.clear();dropWaves.clear();}dropFiles.clear();dropParts.clear();dropPoint.reset();playhead.setVisible(true);playhead.update();repaint();}
void Arrangement::itemDragMove(const SourceDetails& s){
    if(s.description.toString()=="mrs-groove-riff"){
        grooveDropPoint.reset();
        if(s.localPosition.x>=left&&getLocalBounds().contains(s.localPosition)){
            if(const auto destination=midiDropTarget(s.localPosition.y)){
                const auto p=owner.project();const auto track=std::ranges::find(p->tracks,*destination,&mrs::Track::id);
                if(track!=p->tracks.end()&&!p->freeze_for(*destination)&&owner.browser->grooveDragMapMatches(*track))grooveDropPoint=s.localPosition;
            }
        }
        repaint();return;
    }
#ifdef MRS_HAS_ARA
    araDropClip.reset();if(owner.isAraPluginDrag(s.description)){const auto id=clipAt(s.localPosition.toFloat());if(id){const auto p=owner.project();if(std::any_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==*id&&!c.midi;}))araDropClip=id;}}repaint();
#endif
    if(s.description.toString()=="mrs-sample-files")fileDragMove(owner.browser->selectedSamples(),s.localPosition.x,s.localPosition.y);
    if(s.description.toString()=="mrs-library-wav")fileDragMove(owner.browser->selectedLibrarySamples(),s.localPosition.x,s.localPosition.y);}
void Arrangement::itemDragExit(const SourceDetails&){grooveDropPoint.reset();araDropClip.reset();fileDragExit({});repaint();}
std::vector<juce::Rectangle<float>> Arrangement::midiDropRects() const {
    std::vector<juce::Rectangle<float>> result;
    if(grooveDropPoint){
        const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const auto tick=midiDropTick(grooveDropPoint->x),duration=owner.browser->grooveDragLength();const auto target=midiDropTarget(grooveDropPoint->y);
        if(!target||duration<=0||duration>mrs::max_tick-tick)return result;
        const auto start=time.to_samples(tick),end=time.to_samples(tick+duration);const auto row=trackAt(static_cast<float>(grooveDropPoint->y));
        result.push_back({static_cast<float>(left+static_cast<double>(start)/p->sample_rate*pixelsPerSecond-horizontal),static_cast<float>(headerHeight()+trackY(row)-vertical+1),std::max(2.f,static_cast<float>(static_cast<double>(end-start)/p->sample_rate*pixelsPerSecond)),static_cast<float>(trackHeight-2)});return result;
    }
    if(!dropPoint)return result;const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);const auto tick=midiDropTick(dropPoint->x);const auto target=midiDropTarget(dropPoint->y);int next=static_cast<int>(p->tracks.size());
    for(std::size_t i=0;i<dropParts.size();++i){int row=next++;if(i==0&&target){--next;row=trackAt(static_cast<float>(dropPoint->y));}if(dropParts[i].midi.length>mrs::max_tick-tick)continue;const auto begin=time.to_samples(tick),end=time.to_samples(tick+dropParts[i].midi.length);result.push_back({static_cast<float>(left+static_cast<double>(begin)/p->sample_rate*pixelsPerSecond-horizontal),static_cast<float>(headerHeight()+trackY(row)-vertical+1),std::max(2.f,static_cast<float>(static_cast<double>(end-begin)/p->sample_rate*pixelsPerSecond)),static_cast<float>(trackHeight-2)});}
    return result;
}
std::vector<juce::Rectangle<float>> Arrangement::wavDropRects() const {
    std::vector<juce::Rectangle<float>> result;
    if(!dropPoint||dropFiles.isEmpty()||!juce::File(dropFiles[0]).hasFileExtension("wav;mp3"))return result;
    const auto p=owner.project();const int at=trackAt(static_cast<float>(dropPoint->y));
    const bool target=at>=0&&at<static_cast<int>(p->tracks.size());
    if(target&&p->tracks[static_cast<std::size_t>(at)].kind!=mrs::TrackKind::audio)return result;
    std::vector<DropWave> waves;{std::lock_guard lock(dropMutex);waves=dropWaves;}
    if(waves.size()!=static_cast<std::size_t>(dropFiles.size()))return result;
    mrs::Sample start=dropPoint->x<left?0:sampleAt(static_cast<float>(dropPoint->x));
    int row=target?at:static_cast<int>(p->tracks.size());
    for(const auto& wave:waves){
        if(!wave.rate||!wave.frames)return {};
        const auto frames=(wave.frames*p->sample_rate+wave.rate-1)/wave.rate;
        if(frames>static_cast<std::uint64_t>(mrs::max_sample-start))return {};
        result.push_back({static_cast<float>(left+static_cast<double>(start)/p->sample_rate*pixelsPerSecond-horizontal),
            static_cast<float>(headerHeight()+trackY(row)-vertical+1),
            std::max(2.f,static_cast<float>(static_cast<double>(frames)/p->sample_rate*pixelsPerSecond)),static_cast<float>(trackHeight-2)});
        if(target)start+=static_cast<mrs::Sample>(frames);else ++row;
    }
    return result;
}
std::vector<juce::Rectangle<float>> Arrangement::pendingWavDropRects() const {
    std::vector<juce::Rectangle<float>> result;
    const auto status=owner.app.wav_import_status();
    if(!pendingWavDrop_||!status.busy||status.revision!=pendingWavDrop_->importRevision||pendingWavDrop_->store.lock()!=owner.app.services().projects)return result;
    const auto& drop=*pendingWavDrop_;const auto p=owner.project();
    int row=static_cast<int>(p->tracks.size());
    if(drop.target){const auto at=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*drop.target;});
        if(at==p->tracks.end())return result;row=static_cast<int>(std::distance(p->tracks.begin(),at));}
    double x=left+static_cast<double>(drop.start)/p->sample_rate*pixelsPerSecond-horizontal;
    for(int i=0;i<drop.files.size();++i){
        // Metadata is reused from the drag worker. A quick drop with no metadata
        // still shows a labelled placeholder; paint never opens the WAV file.
        float width=120.f;
        if(static_cast<std::size_t>(i)<drop.waves.size()){const auto& wave=drop.waves[static_cast<std::size_t>(i)];
            if(wave.rate&&wave.frames){const auto frames=(wave.frames*p->sample_rate+wave.rate-1)/wave.rate;
                width=std::max(2.f,static_cast<float>(static_cast<double>(frames)/p->sample_rate*pixelsPerSecond));}}
        result.push_back({static_cast<float>(x),static_cast<float>(headerHeight()+trackY(row)-vertical+1),width,static_cast<float>(trackHeight-2)});
        if(drop.target)x+=width;else ++row;
    }
    return result;
}
#if defined(MRS_PROJECT_IMPORT_UI)
void decodeMp3(const std::filesystem::path& input,const std::filesystem::path& output,std::stop_token stop){
    auto reader=openMp3(juce::File(juce::String(input.wstring().c_str())));
    std::unique_ptr<juce::OutputStream> out=juce::File(juce::String(output.wstring().c_str())).createOutputStream();
    if(!out)throw std::runtime_error("Cannot create decoded audio");
    auto writer=juce::WavAudioFormat{}.createWriterFor(out,juce::AudioFormatWriterOptions{}
        .withSampleRate(reader->sampleRate).withNumChannels(static_cast<int>(reader->numChannels)).withBitsPerSample(24));
    if(!writer)throw std::runtime_error("Cannot create WAV writer");
    for(juce::int64 pos=0;pos<reader->lengthInSamples;pos+=32768){
        if(stop.stop_requested())throw std::runtime_error("MP3 import cancelled");
        const auto count=std::min<juce::int64>(32768,reader->lengthInSamples-pos);
        if(!writer->writeFromAudioReader(*reader,pos,count))throw std::runtime_error("MP3 decode failed");
    }
    if(!writer->flush())throw std::runtime_error("Cannot finish decoded audio");
}
#endif
void Arrangement::filesDropped(const juce::StringArray& files,int x,int y){
#ifdef MRS_VIDEO
    if(video && files.size()==1 && juce::File(files[0]).hasFileExtension("mp4;mov")){fileDragExit(files);video->drop(files[0],x);return;}
#endif
    std::vector<DropWave> waves;{std::lock_guard lock(dropMutex);if(files==dropFiles)waves=dropWaves;}
    fileDragExit(files);owner.run([&]{
    if(!isInterestedInFileDrag(files)||y<headerHeight())throw std::runtime_error("Drop WAV, MP3 or MIDI files below the ruler");
    if(juce::File(files[0]).hasFileExtension("mid;midi")){
        owner.importMidiFiles(files,midiDropTarget(y),midiDropTick(x));
        return;
    }
    std::vector<std::filesystem::path> paths;for(const auto& file:files)paths.push_back(path(juce::File(file)));
    {std::optional<mrs::Id> target;const int at=trackAt(static_cast<float>(y));if(at>=0&&at<static_cast<int>(owner.project()->tracks.size()))target=owner.project()->tracks[static_cast<std::size_t>(at)].id;
        const auto start=x<left?0:sampleAt(static_cast<float>(x));owner.closeEditors();owner.app.queue_wav_import(paths,target,start
#if defined(MRS_PROJECT_IMPORT_UI)
            ,decodeMp3
#endif
        );
        pendingWavDrop_=PendingWavDrop{owner.app.services().projects,owner.app.wav_import_status().revision,target,start,files,std::move(waves)};}
    owner.refresh(true);
});}
bool Arrangement::isInterestedInDragSource(const SourceDetails& details){
    const auto text=details.description.toString();
#ifdef MRS_HAS_ARA
    if(text.startsWith("ara2:"))return owner.isAraPluginDrag(details.description);
#endif
    if(text.startsWith("vst3:")){
        const auto index=text.substring(5);
        return !index.isEmpty()&&index.length()<=10&&index.containsOnly("0123456789")&&index.getLargeIntValue()<static_cast<juce::int64>(owner.catalog.size());
    }
    return text.startsWith("mrs-track:")||(text=="mrs-groove-riff"&&owner.browser->hasGrooveDrag())||
        (text=="mrs-sample-files"&&!owner.browser->selectedSamples().isEmpty())||
        (text=="mrs-library-wav"&&!owner.browser->selectedLibrarySamples().isEmpty());
}
void Arrangement::itemDropped(const SourceDetails& details){
#ifdef MRS_VIDEO
    if(video && details.description.toString()=="mrs-sample-files"){
        const auto files=owner.browser->selectedSamples();
        if(files.size()==1 && juce::File(files[0]).hasFileExtension("mp4;mov")){filesDropped(files,details.localPosition.x,details.localPosition.y);return;}
    }
#endif
    if(details.description.toString()=="mrs-groove-riff"){
        grooveDropPoint.reset();repaint();
        if(!owner.browser->hasGrooveDrag())return;
        if(getLocalBounds().contains(details.localPosition)&&details.localPosition.x>=left){
            if(const auto destination=midiDropTarget(details.localPosition.y)){owner.browser->dropGroove(*destination,midiDropTick(details.localPosition.x));return;}
        }
        owner.browser->grooveDropFeedback("Drop on the timeline of an instrument track",true);return;
    }
    if(!getLocalBounds().contains(details.localPosition)||details.localPosition.y<headerHeight())return;
    araDropClip.reset();repaint();
#ifdef MRS_HAS_ARA
    if(details.description.toString().startsWith("ara2:")||details.description.toString().startsWith("vst3:")){
        const auto id=clipAt(details.localPosition.toFloat());if(id){const auto p=owner.project();if(std::any_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==*id&&!c.midi;})){owner.dropAraPlugin(*id,details.description);return;}}
        if(details.description.toString().startsWith("ara2:"))return;
    }
#endif
    if(details.description.toString().startsWith("mrs-track:")){const auto y=details.localPosition.y;if(trackAt(static_cast<float>(y))<0)return;const auto index=juce::jlimit(0,static_cast<int>(owner.project()->tracks.size()),trackAt(static_cast<float>(y))+(y-headerHeight()+vertical-trackY(trackAt(static_cast<float>(y)))>=trackHeight*.5f?1:0));owner.dropTrack(details.description.toString(),static_cast<std::size_t>(index));}else if(isInterestedInDragSource(details)){if(details.description.toString().startsWith("vst3:")){const auto point=details.localPosition;if(!getLocalBounds().contains(point)||point.y<headerHeight()||(trackAt(static_cast<float>(point.y))<static_cast<int>(owner.project()->tracks.size())&&!midiDropTarget(point.y)))return;const auto index=static_cast<std::size_t>(details.description.toString().substring(5).getLargeIntValue());const auto target=midiDropTarget(details.localPosition.y);if(target)owner.dropPlugin(target,index);else owner.addInstrument(index);}else filesDropped(details.description.toString()=="mrs-library-wav"?
    owner.browser->selectedLibrarySamples():owner.browser->selectedSamples(),
    details.localPosition.x,details.localPosition.y);}}


namespace {
class BrowserNode final : public juce::TreeViewItem {
public:
    BrowserNode(juce::String text,int id=-1,std::function<juce::var()> describe={}):name(std::move(text)),plugin(id),describeDrag(std::move(describe)){}
    bool mightContainSubItems() override{return plugin<0;}
    juce::String getUniqueName() const override{return name;}
    void paintItem(juce::Graphics& g,int width,int height) override{
        const auto* view=getOwnerView();const auto* theme=view?dynamic_cast<const Theme*>(&view->getLookAndFeel()):nullptr;
        const bool themed=theme&&theme->conceptSkin();
        if(isSelected()){g.setColour(juce::Colour(themed?ConceptSkin::selection:accent));g.fillRect(0,0,width,height);}
        g.setColour(themed&&isSelected()?juce::Colour(ConceptSkin::canvas):juce::Colours::whitesmoke);g.setFont(ui::Theme::browserFont());g.drawText(name,2,0,width-4,height,juce::Justification::left);
    }
    juce::var getDragSourceDescription() override{if(describeDrag)return describeDrag();return plugin<0?juce::var():juce::var("vst3:"+juce::String(plugin));}
    juce::String name;int plugin;std::function<juce::var()> describeDrag;
};
}
Browser::Browser(Desktop& d):owner(d){
    search.setComponentID("browser-search");folderPath.setComponentID("browser-folder-path");fileTree.setComponentID("browser-files");
    for(auto item:{std::pair{&vstTab,"browser_fx"},std::pair{&filesTab,"browser_folder"},std::pair{&aiTab,"assistant"}}){item.first->getProperties().set("mrHostIcon",item.second);item.first->getProperties().set("mrSmallToolbarIcon",true);item.first->setTooltip(item.first==&vstTab?"FX plugins":item.first==&filesTab?"Files":"AI assistant");}vstTab.setComponentID("browser-vst-tab");filesTab.setComponentID("browser-files-tab");aiTab.setComponentID("browser-ai-tab");
    addAndMakeVisible(aiTab);aiTab.setTitle("AI Assistant tab");aiTab.onClick=[this]{showAssistant();};
    addAndMakeVisible(libraryTab);libraryTab.setComponentID("browser-library-tab");
    libraryTab.setTitle("MR Library WAV sources");libraryTab.setTooltip("Local WAV catalogue");
    libraryTab.onClick=[this]{showLibrary();};
    addChildComponent(groovesTab);groovesTab.setVisible(!owner.standaloneLive);groovesTab.setComponentID("browser-grooves-tab");groovesTab.setTitle("Grooves library tab");groovesTab.setTooltip("Imported performance MIDI riffs");groovesTab.onClick=[this]{showGrooves();};
    addAndMakeVisible(locations);addAndMakeVisible(breadcrumbView);breadcrumbView.setViewedComponent(&breadcrumbBody,false);breadcrumbView.setScrollBarsShown(false,false);
    auto addLocation=[&](juce::String name,juce::File file){if(file.isDirectory()){locationPaths.push_back(file);locations.addItem(name,static_cast<int>(locationPaths.size()));}};
    addLocation("Desktop",juce::File::getSpecialLocation(juce::File::userDesktopDirectory));addLocation("Documents",juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));
    addLocation("Music",juce::File::getSpecialLocation(juce::File::userMusicDirectory));addLocation("MR Studio",juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio"));
    juce::Array<juce::File> drives;juce::File::findFileSystemRoots(drives);for(const auto& drive:drives)addLocation("Volume "+drive.getFullPathName(),drive);
    locations.setTitle("Quick folders and volumes");breadcrumbView.setTitle("Folder breadcrumbs");locations.setTextWhenNothingSelected("Folders");locations.onChange=[this]{const auto index=locations.getSelectedId()-1;if(index>=0&&index<static_cast<int>(locationPaths.size()))owner.run([&]{navigate(locationPaths[static_cast<std::size_t>(index)]);});};
    fileTree.addListener(this);startTimerHz(10);

    for(auto* component:{static_cast<juce::Component*>(&vstTab),static_cast<juce::Component*>(&filesTab),static_cast<juce::Component*>(&parentFolder),static_cast<juce::Component*>(&chooseFolder),static_cast<juce::Component*>(&folderPath),static_cast<juce::Component*>(&fileTree)})addAndMakeVisible(component);
    vstTab.onClick=[this]{showFiles(false);};filesTab.onClick=[this]{showFiles(true);};
    parentFolder.onClick=[this]{navigate(directory.getDirectory().getParentDirectory());};
    juce::Component::SafePointer<Browser> safe(this);chooseFolder.onClick=[safe]{if(safe)safe->owner.choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectDirectories,[safe](const auto& file){if(safe)safe->navigate(file);});};
    addChildComponent(bookmarksButton);
    bookmarksButton.setComponentID("browser-bookmarks");
    bookmarksButton.setTooltip("Save and open bookmarked folders");
    bookmarksButton.onClick=[this]{bookmarkMenu().showMenuAsync(popup(&bookmarksButton));};
    folderPath.setFont(Theme::browserFont());folderPath.setTitle("Computer folder path");folderPath.onReturnKey=[this]{owner.run([&]{navigate(juce::File(folderPath.getText()));});};
    fileTree.setColour(juce::TreeView::selectedItemBackgroundColourId,juce::Colour(0xff375a80));
    fileTree.setColour(juce::DirectoryContentsDisplayComponent::highlightColourId,juce::Colour(0xff375a80));fileTree.setColour(juce::DirectoryContentsDisplayComponent::highlightedTextColourId,juce::Colours::white);
    fileTree.setColour(juce::TreeView::backgroundColourId,juce::Colour(surface));fileTree.setColour(juce::DirectoryContentsDisplayComponent::textColourId,juce::Colours::whitesmoke);
    fileTree.setTitle("Computer folders, WAV and MIDI files");fileTree.setDragAndDropDescription("mrs-sample-files");fileTree.setMultiSelectEnabled(true);
    fileThread.startThread();navigate(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));showFiles(false);
search.setTitle("Search VST3 plugins");search.setTextToShowWhenEmpty("Search VST3...",juce::Colours::grey);tree.setTitle("VST3 plugins by vendor");addAndMakeVisible(tree);addAndMakeVisible(scanButton);search.setFont(Theme::browserFont());addAndMakeVisible(search);tree.setDefaultOpenness(false);tree.setRootItemVisible(false);
    search.setTextToShowWhenEmpty("Search VST3...",juce::Colours::grey);search.onTextChange=[this]{rebuild();};
    scanButton.onClick=[this]{owner.choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectDirectories,[this](const auto& f){owner.scan(f);});};rebuild();}
Browser::~Browser(){stopTimer();fileTree.removeListener(this);breadcrumbView.setViewedComponent(nullptr,false);tree.setRootItem(nullptr);fileThread.stopThread(2000);}
void Browser::navigate(const juce::File& folder){if(!folder.isDirectory())throw std::runtime_error("Folder is unavailable");directory.setDirectory(folder,true,true);folderPath.setText(folder.getFullPathName(),false);
    crumbs.clear();std::vector<juce::File> parents;auto current=folder;for(int i=0;i<32;++i){parents.push_back(current);auto parent=current.getParentDirectory();if(parent==current)break;current=parent;}
    int x=0;for(auto it=parents.rbegin();it!=parents.rend();++it){auto file=*it;auto text=file.getFileName().isEmpty()?file.getFullPathName():file.getFileName();auto button=std::make_unique<juce::TextButton>(text+"  >");const int width=juce::jlimit(62,170,text.length()*7+28);button->setBounds(x,0,width,24);x+=width+2;
        button->setLookAndFeel(owner.assetLookAndFeel());juce::Component::SafePointer<Browser> safe(this);button->onClick=[safe,file]{juce::MessageManager::callAsync([safe,file]{if(safe)safe->owner.run([&]{safe->navigate(file);});});};breadcrumbBody.addAndMakeVisible(*button);crumbs.push_back(std::move(button));}
    breadcrumbBody.setSize(x,24);breadcrumbView.setViewPosition(juce::jmax(0,x-breadcrumbView.getWidth()),0);
}
juce::PopupMenu Browser::bookmarkMenu(){
    juce::PopupMenu menu;
    menu.setLookAndFeel(owner.assetLookAndFeel());
    const auto folder=directory.getDirectory();
    const auto currentPath=folder.getFullPathName();
    const auto& bookmarks=owner.view.fileBrowserBookmarks;
    const bool ignoreCase=!juce::File::areFileNamesCaseSensitive();
    juce::Component::SafePointer<Browser> safe(this);
    menu.addItem("Add current folder",folder.isDirectory()&&!bookmarks.contains(currentPath,ignoreCase),false,
        [safe,folder,ignoreCase]{
            if(!safe||!folder.isDirectory())return;
            auto& saved=safe->owner.view.fileBrowserBookmarks;
            const auto savedPath=folder.getFullPathName();
            if(saved.contains(savedPath,ignoreCase))return;
            saved.add(savedPath);
            safe->owner.saveSettings();
        });
    if(bookmarks.isEmpty())return menu;

    menu.addSeparator();
    juce::PopupMenu removal;
    for(const auto& savedPath:bookmarks){
        const juce::File savedFolder(savedPath);
        menu.addItem(savedPath,true,savedFolder==folder,[safe,savedFolder]{
            if(safe)safe->owner.run([&]{safe->navigate(savedFolder);});
        });
        removal.addItem(savedPath,[safe,savedPath,ignoreCase]{
            if(!safe)return;
            safe->owner.view.fileBrowserBookmarks.removeString(savedPath,ignoreCase);
            safe->owner.saveSettings();
        });
    }
    menu.addSeparator();
    menu.addSubMenu("Remove bookmark",removal);
    return menu;
}
void Browser::selectionChanged(){const auto files=selectedSamples();wantedFile=files.isEmpty()?juce::File():juce::File(files[0]);if(wantedFile==juce::File()){preview={};repaint();}}
void Browser::timerCallback(){
    const auto selected=selectedSamples();wantedFile=selected.isEmpty()?juce::File():juce::File(selected[0]);
    if(previewWorker.valid()){if(previewWorker.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;auto result=previewWorker.get();if(result.file==wantedFile){preview=std::move(result);repaint();}}
    if(wantedFile==juce::File()||preview.file==wantedFile)return;auto file=wantedFile;
    previewWorker=std::async(std::launch::async,[file]{Preview result;result.file=file;try{if(file.hasFileExtension("mid;midi")){auto parts=mrs::load_midi_file(path(file));std::size_t notes{};mrs::Tick end{};for(const auto& part:parts){notes+=part.midi.notes.size();end=std::max(end,part.midi.length);}result.info="MIDI | "+juce::String(static_cast<int>(parts.size()))+" parts | "+juce::String(static_cast<int>(notes))+" notes\n"+juce::String(static_cast<double>(end)/mrs::ppq,2)+" beats | Project tempo";return result;}
#if defined(MRS_PROJECT_IMPORT_UI)
        if(file.hasFileExtension("mp3")){
            const auto mp3=openMp3(file);
            result.info="MP3 | "+juce::String(mp3->sampleRate/1000.,1)+" kHz | "+(mp3->numChannels==1?"Mono":"Stereo")+
                "\n"+juce::String(mp3->lengthInSamples/mp3->sampleRate,2)+" s";
            return result;
        }
#endif
        auto wav=mrs::audio::inspect_wav(path(file));result.info=juce::String(wav.sample_rate/1000.,1)+" kHz | "+juce::String(wav.bits)+" bit | "+(wav.channels==1?"Mono":wav.channels==2?"Stereo":juce::String(wav.channels)+" channels")+"\nWAV | "+juce::String(static_cast<double>(wav.frame_count)/wav.sample_rate/60,2)+" min | "+file.getLastModificationTime().formatted("%d.%m.%Y %H:%M");
        for(std::size_t bin=0;bin<result.levels.size();++bin){const auto first=wav.frame_count*static_cast<mrs::Sample>(bin)/static_cast<mrs::Sample>(result.levels.size());const auto count=std::min<mrs::Sample>(128,wav.frame_count-first);if(count<=0)continue;std::vector<float> block(static_cast<std::size_t>(count)*wav.channels);wav.read(first,block);for(float value:block)if(std::isfinite(value))result.levels[bin]=std::max(result.levels[bin],std::abs(value));}
    }catch(const std::exception& e){result.info=label(e.what());}return result;});
}

void Browser::visibilityChanged(){
    if(!isVisible()&&libraryVisible&&libraryPanel)libraryPanel->stopAudition();
    if(!isVisible()&&groovePanel)groovePanel->stopPreview();
}
void Browser::showFiles(bool files){if(libraryVisible&&libraryPanel)libraryPanel->stopAudition();filesVisible=files;libraryVisible=false;groovesVisible=false;if(groovePanel)groovePanel->setVisible(false);groovesTab.setToggleState(false,juce::dontSendNotification);
    if(libraryPanel)libraryPanel->setVisible(false);
    libraryTab.setToggleState(false,juce::dontSendNotification);bookmarksButton.setVisible(files&&!owner.standaloneLive);locations.setVisible(files);breadcrumbView.setVisible(files);for(auto* component:{static_cast<juce::Component*>(&fileTree),static_cast<juce::Component*>(&folderPath),static_cast<juce::Component*>(&parentFolder),static_cast<juce::Component*>(&chooseFolder)})component->setVisible(files);
    assistantVisible=false;if(assistant)assistant->setVisible(false);aiTab.setToggleState(false,juce::dontSendNotification);
    tree.setVisible(!files);scanButton.setVisible(!files);search.setVisible(!files);vstTab.setToggleState(!files,juce::dontSendNotification);filesTab.setToggleState(files,juce::dontSendNotification);repaint();}
juce::StringArray Browser::selectedSamples() const {juce::StringArray files;for(int i=0;i<fileTree.getNumSelectedFiles();++i){auto file=fileTree.getSelectedFile(i);if(file.existsAsFile()&&file.hasFileExtension("wav;mp3;mid;midi;mp4;mov"))files.add(file.getFullPathName());}return files;}
juce::StringArray Browser::selectedLibrarySamples() const {
    return libraryPanel?libraryPanel->selectedLibrarySamples():juce::StringArray{};
}
void Browser::showLibrary(){
    showFiles(false);
    libraryVisible=true;
    tree.setVisible(false);scanButton.setVisible(false);search.setVisible(false);
    vstTab.setToggleState(false,juce::dontSendNotification);
    filesTab.setToggleState(false,juce::dontSendNotification);
    aiTab.setToggleState(false,juce::dontSendNotification);
    libraryTab.setToggleState(true,juce::dontSendNotification);
    if(!libraryPanel){
        libraryPanel=std::make_unique<LibraryFoundationPanel>(
            [this](const std::filesystem::path& file,double position){
                return owner.app.play_library_preview(file,position);
            },
            [this]{owner.app.stop_library_preview();},
            [this]{
                const auto state=owner.app.library_preview_state();
                return std::tuple{state.playing,state.progress,state.failed};
            });
        addChildComponent(libraryPanel.get());
        libraryPanel->setLookAndFeel(owner.assetLookAndFeel());
    }
    libraryPanel->setVisible(true);
    resized();repaint();
}
void Browser::showGrooves(){
    if(owner.standaloneLive)return;
    showFiles(false);groovesVisible=true;tree.setVisible(false);scanButton.setVisible(false);search.setVisible(false);
    vstTab.setToggleState(false,juce::dontSendNotification);groovesTab.setToggleState(true,juce::dontSendNotification);
    if(!groovePanel){juce::Component::SafePointer<Browser> safe(this);
        const auto library=juce::File(juce::String(owner.prefsFile.parent_path().wstring().c_str())).getChildFile("Grooves");
        groovePanel=std::make_unique<GrooveBrowser>(library,[safe](bool directory,std::function<void(const juce::File&)> picked){
            if(safe)safe->owner.choose(juce::FileBrowserComponent::openMode|(directory?juce::FileBrowserComponent::canSelectDirectories:juce::FileBrowserComponent::canSelectFiles),std::move(picked),directory?"*":"*.briff");},[safe]{return safe?GrooveBrowser::Target{safe->owner.project(),safe->owner.selectedTrack}:GrooveBrowser::Target{};},
            [safe](const mrs::Id& id,mrs::MidiClip clip,const std::optional<mrs::ArticulationMap>& map,mrs::audio::RiffPreviewOptions options){return safe&&safe->owner.app.preview_riff(id,std::move(clip),map,options);},
            [safe](bool stopTransport){if(safe){if(stopTransport)safe->owner.run([&]{safe->owner.app.stop();});else safe->owner.app.stop_riff_preview();}},[safe]{return safe?safe->owner.app.riff_preview_state():mrs::audio::RiffPreviewState{};},
            [safe](const mrs::Track& track){return safe?groove_riff::trackAmpleBassProfile(track,safe->owner.catalog):groove_riff::InstrumentProfile::unverified;});
        addChildComponent(groovePanel.get());groovePanel->setLookAndFeel(owner.assetLookAndFeel());
    }
    groovePanel->setVisible(true);resized();repaint();
}
bool Browser::hasGrooveDrag() const{return groovePanel&&groovePanel->hasDrag();}
mrs::Tick Browser::grooveDragLength() const{return groovePanel?groovePanel->dragLength():0;}
bool Browser::grooveDragMapMatches(const mrs::Track& track) const{return groovePanel&&groovePanel->dragMapMatches(track);}
void Browser::grooveDropFeedback(const juce::String& text,bool cancel){if(groovePanel){groovePanel->dropFeedback(text);if(cancel)groovePanel->clearDrag();}}
void Browser::dropGroove(const mrs::Id& target,mrs::Tick tick){
    if(!groovePanel||!groovePanel->hasDrag())return;
    if(owner.app.export_active()){grooveDropFeedback("Wait until export completes",true);return;}
    bool committed=false;juce::String feedback="Groove added";
    owner.run([&]{const auto project=owner.project();const auto track=std::ranges::find(project->tracks,target,&mrs::Track::id);if(track==project->tracks.end()||track->kind!=mrs::TrackKind::instrument)throw std::runtime_error("Drop the groove on an instrument track");
        auto drop=groovePanel->takeDrag(*track);if(!drop.warnings.empty())feedback+=" | Techniques unavailable";for(const auto& warning:drop.warnings)feedback+="\n"+groove_riff::string(warning);owner.closeEditors();const auto id=owner.app.import_riff_clip(target,tick,std::move(drop.name),std::move(drop.midi),drop.map);owner.refresh();owner.activateClip(id);committed=true;});
    grooveDropFeedback(committed?feedback:owner.message,true);
}
void Browser::showAssistant(){showFiles(false);assistantVisible=true;if(!assistant){assistant=makeAiAssistant(owner);addChildComponent(assistant.get());}assistant->setVisible(true);tree.setVisible(false);scanButton.setVisible(false);search.setVisible(false);vstTab.setToggleState(false,juce::dontSendNotification);aiTab.setToggleState(true,juce::dontSendNotification);resized();repaint();}
void Browser::resized(){if(!owner.standaloneLive&&getWidth()<230){vstTab.setBounds(4,0,28,28);filesTab.setBounds(34,0,28,28);aiTab.setBounds(64,0,28,28);libraryTab.setBounds(94,0,31,28);groovesTab.setBounds(127,0,juce::jmax(1,getWidth()-131),28);}else{vstTab.setBounds(8,0,32,28);filesTab.setBounds(42,0,32,28);aiTab.setBounds(76,0,32,28);libraryTab.setBounds(110,0,44,28);groovesTab.setBounds(156,0,66,28);}if(groovePanel)groovePanel->setBounds(4,30,getWidth()-8,getHeight()-34);if(libraryPanel)libraryPanel->setBounds(4,30,getWidth()-8,getHeight()-34);if(assistant)assistant->setBounds(4,30,getWidth()-8,getHeight()-34);scanButton.setBounds(8,32,getWidth()-16,26);search.setBounds(8,64,getWidth()-16,26);tree.setBounds(8,98,getWidth()-16,getHeight()-122);
    locations.setBounds(8,32,getWidth()-132,26);parentFolder.setBounds(getWidth()-118,32,44,26);chooseFolder.setBounds(getWidth()-68,32,60,26);chooseFolder.setButtonText("...");
    auto pathRow=getLocalBounds().withY(64).withHeight(26).reduced(8,0);
    if(!owner.standaloneLive){
        bookmarksButton.setBounds(pathRow.removeFromRight(88));
        pathRow.removeFromRight(4);
    }
    folderPath.setBounds(pathRow);breadcrumbView.setBounds(8,98,getWidth()-16,24);fileTree.setBounds(4,126,getWidth()-8,juce::jmax(30,getHeight()-278));}
void Browser::paint(juce::Graphics& g){drawCard(g,getLocalBounds().toFloat(),owner.assetSkin()?juce::Colour(surface):juce::Colour(panel));g.setColour(juce::Colours::whitesmoke);g.setFont(Theme::browserFont());
    if(filesVisible){auto area=juce::Rectangle<int>(0,getHeight()-148,getWidth(),124);g.setColour(owner.assetSkin()?juce::Colour(surface):juce::Colour(panel));g.fillRect(area);g.setColour(juce::Colours::whitesmoke);g.drawText(preview.file==juce::File()?"Select an audio or MIDI file":preview.file.getFileNameWithoutExtension(),area.removeFromTop(28).reduced(8,0),juce::Justification::left);
        {auto information=area.removeFromTop(42).reduced(8,0);const auto lines=juce::StringArray::fromLines(preview.info);for(int line=0;line<juce::jmin(2,lines.size());++line)g.drawText(lines[line],information.removeFromTop(21),juce::Justification::centredLeft,true);}auto wave=area.reduced(8,4).toFloat();g.setColour(juce::Colour(0xff929ba4));for(int x=0;x<static_cast<int>(wave.getWidth());++x){const auto index=static_cast<std::size_t>(x*256/juce::jmax(1,static_cast<int>(wave.getWidth())));const auto height=juce::jlimit(1.f,wave.getHeight(),preview.levels[index]*wave.getHeight());g.drawVerticalLine(static_cast<int>(wave.getX())+x,wave.getCentreY()-height/2,wave.getCentreY()+height/2);}
    }
    if(filesVisible)g.drawText("Drag audio / MIDI onto a track or empty space",8,getHeight()-23,getWidth()-16,20,juce::Justification::left);}
void Browser::rebuild(){tree.setRootItem(nullptr);root=std::make_unique<BrowserNode>("root");std::map<std::string,BrowserNode*> vendors;
#ifdef MRS_HAS_ARA
    auto* araGroup=new BrowserNode("ARA 2");root->addSubItem(araGroup);
    for(const auto& candidate:owner.araCatalog){const auto& c=candidate.capability;if(c.status!=mrs::ara::CapabilityStatus::available||(!search.getText().isEmpty()&&!label(c.name).containsIgnoreCase(search.getText())))continue;
        mrs::processing::VstPlugin plugin{candidate.module,c.class_id,c.name,"",c.version,false};juce::Component::SafePointer<Desktop> safe(&owner);
        araGroup->addSubItem(new BrowserNode(label(c.name),0,[safe,plugin]{return safe?safe->beginAraPluginDrag(plugin,true,0):juce::var();}));}
#endif
    for(std::size_t i=0;i<owner.catalog.size();++i){const auto& p=owner.catalog[i];if(!search.getText().isEmpty()&&!label(p.name+" "+p.vendor).containsIgnoreCase(search.getText()))continue;
        if(!vendors.contains(p.vendor)){auto* node=new BrowserNode(label(p.vendor));root->addSubItem(node);node->setOpen(false);vendors[p.vendor]=node;}
#ifdef MRS_HAS_ARA
        juce::Component::SafePointer<Desktop> safe(&owner);vendors[p.vendor]->addSubItem(new BrowserNode(label(p.name),static_cast<int>(i),[safe,plugin=p,i]{return safe?safe->beginAraPluginDrag(plugin,false,i):juce::var();}));
#else
        vendors[p.vendor]->addSubItem(new BrowserNode(label(p.name),static_cast<int>(i)));
#endif
    }
    tree.setRootItem(root.get());root->setOpen(true);
}
void browserDialogSmoke(Desktop& owner){
    auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    const auto before=*owner.project();owner.browser->showFiles(false);
    for(const auto* id:{"browser-search","browser-folder-path","browser-files","browser-ai-tab"}){
        const auto* control=owner.browser->findChildWithID(id);
        check(control&&&control->getLookAndFeel()==owner.assetLookAndFeel(),"P4 Browser controls borrow scoped Theme");
    }
    auto* selected=new BrowserNode("P4 selected plugin",0);owner.browser->tree.getRootItem()->addSubItem(selected);selected->setSelected(true,true);
    const auto save=[](juce::Component& component,const char* name){
        auto stream=juce::File::getCurrentWorkingDirectory().getChildFile(name).createOutputStream();
        if(!stream||!juce::PNGImageFormat().writeImageToStream(component.createComponentSnapshot(component.getLocalBounds()),*stream))throw std::runtime_error("P4 screenshot");
    };
    save(*owner.browser,"p4-browser-vst.png");owner.browser->rebuild();owner.browser->showFiles(true);save(*owner.browser,"p4-browser-files.png");
    {
        StudioAlertWindow dialog(owner,"MR Studio / project name","",juce::MessageBoxIconType::NoIcon);
        dialog.addTextEditor("value",juce::String::fromUTF8("Название проекта"));dialog.addButton("OK",1,juce::KeyPress(juce::KeyPress::returnKey));dialog.addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
        check(dialog.getTextEditorContents("value")==juce::String::fromUTF8("Название проекта"),"P4 dialog preserves Unicode input");
        check(dialog.getLookAndFeel().findColour(juce::AlertWindow::backgroundColourId)==juce::Colour(studioDialogBackground),"P4 dialog scoped Slate palette (#481)");
        check(dialog.getLookAndFeel().getAlertWindowMessageFont().getHeight()==HomeDesign::projectPathFont().getHeight(),"Dialog typography matches Studio menu");
        save(dialog,"p4-dialog.png");
    }
    owner.browser->showFiles(false);check(*owner.project()==before,"P4 visuals do not edit project");
}
void Desktop::scan(const juce::File& root){if(scanner.valid())throw std::runtime_error("Scan already running");*scanCancel=false;const auto folder=path(root);const auto helper=path(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("mrs_vst3_scan.exe"));
    auto cache=cacheFile;auto cancel=scanCancel;scanner=std::async(std::launch::async,[folder,helper,cache,cancel]{return mrs::processing::scan_vst3(folder,helper,cache,cancel);});}
std::vector<mrs::NativeInsert> Desktop::chain(std::optional<mrs::Id> t) const{const auto p=project();if(!t)return p->master_inserts;for(const auto& track:p->tracks)if(track.id==t)return track.inserts;throw std::runtime_error("Track no longer exists");}
void Desktop::closeEditors(bool keepMidi,bool keepRack){if(dockedEditor&&(!keepMidi||static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"]))){retireAraComponent(*dockedEditor);dockedEditor->setVisible(false);dockedClip.reset();}app.engine()->set_profiling(false);app.close_plugin_editors();for(auto& w:windows){if((keepMidi&&static_cast<bool>(w->getProperties()["mrs-midi-clip"]))||
    (keepRack&&w->getProperties().contains("mrs-rack-editor")))continue;retirePluginWindow(*w);retireAraWindow(*w);w->setVisible(false);
    // Retire the native parent HWND while its plugin module is still alive.
    // Keep the C++ window until the next timer turn so an editor callback can return safely.
    if(static_cast<bool>(w->getProperties()["mrs-native-editor"]))w->removeFromDesktop();}}
void Desktop::closeUnpinnedEditors(){if(dockedEditor&&static_cast<bool>(dockedEditor->getProperties()["mrs-ara-editor"])&&!static_cast<bool>(dockedEditor->getProperties()["mrs-pinned"])){retireAraComponent(*dockedEditor);dockedEditor->setVisible(false);dockedClip.reset();}for(auto& w:windows)if(w->isVisible()&&!static_cast<bool>(w->getProperties()["mrs-pinned"]))w->closeButtonPressed();}
void Desktop::applyChain(std::optional<mrs::Id> target,std::vector<mrs::NativeInsert> effects){
    if(insertPowerProject!=app.services().projects){insertPowerRecall.clear();insertPowerProject=app.services().projects;}
    app.set_inserts(target,std::move(effects));
    editorGeneration=app.insert_generation();
    refresh(true);
}
bool Desktop::insertDropAllowed(std::optional<mrs::Id> destination) const{
    if(!insertDrag||app.services().projects!=insertDrag->store||insertDrag->store->state().revision!=insertDrag->revision||app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)return false;
    try{const auto from=chain(insertDrag->source),to=chain(destination);const auto at=std::find_if(from.begin(),from.end(),[&](const auto& fx){return fx.id==insertDrag->slot;});if(at==from.end())return false;
        const auto p=project();for(const auto& t:p->tracks){if(t.id==destination&&t.kind==mrs::TrackKind::midi)return false;if(t.id==insertDrag->source&&t.kind==mrs::TrackKind::instrument&&at==from.begin())return false;}
        return destination==insertDrag->source||to.size()<8;
    }catch(const std::exception&){return false;}
}
void Desktop::toggleInsertPower(std::optional<mrs::Id> target){
    if(insertPowerProject!=app.services().projects){insertPowerRecall.clear();insertPowerProject=app.services().projects;}
    auto effects=chain(target);const auto p=project();const bool instrument=target&&std::any_of(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==target&&t.kind==mrs::TrackKind::instrument;});const std::size_t start=instrument?1:0;if(effects.size()<=start)return;
    const auto key=target?target->value:std::string{};const bool off=std::all_of(effects.begin()+static_cast<std::ptrdiff_t>(start),effects.end(),[](const auto& fx){return fx.bypass;});
    auto recall=insertPowerRecall[key];
    if(off){for(std::size_t i=start;i<effects.size();++i){const auto at=recall.find(effects[i].id.value);effects[i].bypass=at!=recall.end()&&at->second.first;
        effects[i].full_bypass=at!=recall.end()&&at->second.second;}}
    else{recall.clear();for(std::size_t i=start;i<effects.size();++i){recall[effects[i].id.value]={effects[i].bypass,effects[i].full_bypass};effects[i].bypass=true;}}
    // The actual bypass remains project/Undo state. Recall is a session utility,
    // separate from parameters and presets; new FX keep their own power state.
    app.set_inserts(target,std::move(effects));insertPowerRecall[key]=std::move(recall);editorGeneration=app.insert_generation();refresh(true);
}
void Desktop::addPlugin(std::optional<mrs::Id> target,std::size_t i,std::optional<std::size_t> position){run([&]{if(i>=catalog.size())throw std::runtime_error("Unknown browser plugin");auto effects=chain(target);if(effects.size()>=8)throw std::runtime_error("Insert chain supports up to eight effects");closeEditors();const auto& p=catalog[i];mrs::NativeInsert n;n.id=mrs::new_id();n.kind=mrs::InsertKind::vst3;n.plugin_name=p.name;n.plugin_path=p.path;n.class_id=p.class_id;effects.insert(effects.begin()+static_cast<std::ptrdiff_t>(std::min(position.value_or(effects.size()),effects.size())),n);applyChain(target,std::move(effects));openInsert(target,n.id);});}
void Desktop::importMidiFiles(const juce::StringArray& files,std::optional<mrs::Id> target,mrs::Tick tick){
    std::vector<std::filesystem::path> paths;
    for(const auto& file:files)paths.push_back(path(juce::File(file)));
    const auto trackCount=project()->tracks.size();
    const auto clips=app.import_midi(paths,target,tick,standaloneLive||view.followTempo);
    // MIDI import retains existing insert chains, including the drag source.
    // Reconcile appended rows before clip activation triggers a normal refresh.
    if(project()->tracks.size()!=trackCount)refresh(true,true);
    const auto p=project();const auto imported=std::ranges::find(p->clips,clips.front(),&mrs::Clip::id);
    if(imported!=p->clips.end())selectTrack(imported->track,{});
    activateClip(clips.front());
}
void Desktop::addInstrument(std::size_t i){run([&]{
    if(i>=catalog.size())throw std::runtime_error("Unknown browser plugin");
    const auto& plugin=catalog[i];mrs::NativeInsert insert;insert.id=mrs::new_id();insert.kind=mrs::InsertKind::vst3;
    insert.plugin_name=plugin.name;insert.plugin_path=plugin.path;insert.class_id=plugin.class_id;
    // Editors must detach before any engine preparation, including rollback.
    closeEditors();selectedTrack=app.add_instrument_track(plugin.name,insert);refresh(true);
    openInsert(selectedTrack,insert.id);
});}
void Desktop::replaceInstrument(mrs::Id target,std::size_t i){
    if(i>=catalog.size())throw std::runtime_error("Unknown browser instrument");
    const auto p=project();const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==target;});
    if(t==p->tracks.end()||t->kind!=mrs::TrackKind::instrument)throw std::runtime_error("Instrument track no longer exists");
    auto effects=t->inserts;const auto& plugin=catalog[i];mrs::NativeInsert n;n.id=mrs::new_id();n.kind=mrs::InsertKind::vst3;n.plugin_name=plugin.name;n.plugin_path=plugin.path;n.class_id=plugin.class_id;
    if(effects.empty())effects.push_back(n);else effects.front()=n;
    closeEditors();applyChain(target,std::move(effects));openInsert(target,n.id);
}
void Desktop::dropPlugin(std::optional<mrs::Id> target,std::size_t i,std::optional<std::size_t> position){run([&]{
    if(i>=catalog.size())throw std::runtime_error("Unknown browser plugin");
    // Old cache entries have no category. Resolve only the chosen module, off audio threads.
    if(!catalog[i].instrument){const auto found=mrs::processing::probe_vst3(catalog[i].path);const auto selected=std::find_if(found.begin(),found.end(),[&](const auto& p){return p.class_id==catalog[i].class_id;});if(selected==found.end())throw std::runtime_error("Plugin class no longer exists");catalog[i].instrument=selected->instrument;}
    if(!catalog[i].instrument.value_or(false)){addPlugin(target,i,position);return;}
    if(!target){addInstrument(i);return;}
    const auto p=project();const auto t=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==*target;});
    if(t==p->tracks.end()||t->kind!=mrs::TrackKind::instrument)throw std::runtime_error("Drop VSTi on an instrument track or empty space");
    if(t->inserts.empty()){replaceInstrument(*target,i);return;}
    const auto store=app.services().projects;const auto revision=store->state().revision;const auto descriptor=catalog[i];juce::Component::SafePointer<Desktop> safe(this);
    auto* alert=new StudioAlertWindow(*this,"Replace instrument?","Replace the instrument on "+label(t->name)+"? Effects after the instrument will be kept.",juce::MessageBoxIconType::QuestionIcon);
    alert->addButton("Replace",1,juce::KeyPress(juce::KeyPress::returnKey));alert->addButton("Do not touch",0,juce::KeyPress(juce::KeyPress::escapeKey));
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,store,revision,target,i,descriptor](int result){if(result==1&&safe&&safe->app.services().projects==store&&store->state().revision==revision&&i<safe->catalog.size()&&safe->catalog[i]==descriptor)safe->run([&]{safe->replaceInstrument(*target,i);});}),true);
});}
void Desktop::routeMenu(mrs::Id id,juce::Component* anchor){juce::PopupMenu m;m.setLookAndFeel(&theme);auto p=project();
    const auto source=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});if(source==p->tracks.end())return;
    m.addItem(1,"Master",true,!source->output&&source->hardware_outputs.empty());
    for(std::size_t i=0;i<p->tracks.size();++i)if(p->tracks[i].kind==mrs::TrackKind::bus&&p->tracks[i].id!=id)m.addItem(10+static_cast<int>(i),label(p->tracks[i].name),true,source->output==p->tracks[i].id);
    m.addItem(2,"Hardware outputs...",true,!source->hardware_outputs.empty());
    juce::Component::SafePointer<Desktop> safe(this);m.showMenuAsync(standaloneLive?popup(this):studioPopupOptions(anchor),[safe,id,p](int n){if(!safe||!n)return;safe->run([&]{if(n==2)safe->textDialog("Hardware outputs (1,2...)","1,2",[safe,id](auto s){if(safe)safe->app.set_hardware_output(id,mrs::desktop::parse_outputs(s.toStdString()));});else safe->app.set_track_output(id,n==1?std::optional<mrs::Id>{}:p->tracks[static_cast<std::size_t>(n-10)].id);});});}
juce::PopupMenu Desktop::sendMenu(mrs::Id id,std::optional<mrs::Id> bus,std::vector<mrs::Id>& choices) const{
    juce::PopupMenu options;choices.clear();const auto p=project();const auto source=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});if(source==p->tracks.end())return options;
    const auto selected=std::find_if(source->sends.begin(),source->sends.end(),[&](const auto& s){return bus&&s.bus==*bus;});if(bus&&selected==source->sends.end())return options;
    mrs::audio::RealtimeState state;const bool stopped=app.engine()->try_state(state)&&state.playback!=mrs::PlaybackState::playing&&!app.recording();
    options.addItem(1,"New return / send...",stopped&&source->sends.size()<8);
    for(const auto& destination:p->tracks)if(destination.kind==mrs::TrackKind::bus){
        choices.push_back(destination.id);bool valid=stopped&&(bus.has_value()||source->sends.size()<8);
        auto candidate=*p;auto& sends=candidate.tracks[static_cast<std::size_t>(source-p->tracks.begin())].sends;
        if(bus)sends[static_cast<std::size_t>(selected-source->sends.begin())].bus=destination.id;else sends.push_back({destination.id,1,false});
        try{candidate.validate();}catch(...){valid=false;}
        options.addItem(10+static_cast<int>(choices.size()-1),label(destination.name),valid,bus&&destination.id==*bus);
    }
    if(bus){options.addSeparator();options.addItem(2,selected->pre_fader?"Use post fader":"Use pre fader",stopped);options.addItem(3,"Remove send",stopped);}
    return options;
}
void Desktop::applySendChoice(mrs::Id id,std::optional<mrs::Id> bus,int choice,const std::vector<mrs::Id>& choices){
    if(!choice)return;const auto p=project();const auto source=std::find_if(p->tracks.begin(),p->tracks.end(),[&](const auto& t){return t.id==id;});if(source==p->tracks.end())return;
    auto sends=source->sends;const auto selected=std::find_if(sends.begin(),sends.end(),[&](const auto& s){return bus&&s.bus==*bus;});if(bus&&selected==sends.end())return;
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)throw std::runtime_error("Pause or stop playback before changing send destinations");
    if(choice==1){if(sends.size()>=8)return;closeEditors();app.add_return_send(id,"Return");return;}
    if(choice==2&&bus)selected->pre_fader=!selected->pre_fader;
    else if(choice==3&&bus)sends.erase(selected);
    else if(choice>=10&&static_cast<std::size_t>(choice-10)<choices.size()){
        const auto destination=choices[static_cast<std::size_t>(choice-10)];if(bus&&destination==*bus)return;
        if(bus)selected->bus=destination;else sends.push_back({destination,1,false});
    }else return;
    auto candidate=*p;candidate.tracks[static_cast<std::size_t>(source-p->tracks.begin())].sends=sends;candidate.validate();
    closeEditors();cancelPreview();app.set_track_sends(id,std::move(sends));
}
void Desktop::sendsMenu(mrs::Id id,std::optional<mrs::Id> bus,juce::Component* anchor){
    std::vector<mrs::Id> choices;auto options=sendMenu(id,bus,choices);options.setLookAndFeel(&theme);
    const auto store=app.services().projects;juce::Component::SafePointer<Desktop> safe(this);
    options.showMenuAsync(standaloneLive?popup(anchor?anchor:this):studioPopupOptions(anchor),[safe,store,id,bus,choices](int choice){if(safe&&safe->app.services().projects==store)safe->run([&]{safe->applySendChoice(id,bus,choice,choices);});});
}
}

namespace ui {
// Exercise actual modal and worker via the File menu binding, without ASIO.
void exportAudioSmoke(){
    const auto check=[](bool ok,const char* message){if(!ok)throw std::runtime_error(message);};
    struct TemporaryDirectory {
        juce::File root=juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getNonexistentChildFile("mrs-export-smoke","",false);
        ~TemporaryDirectory(){root.deleteRecursively();}
    } temp;
    check(temp.root.createDirectory().wasOk(),"create export smoke directory");
    // Real Windows .lnk fixtures, independent of the machine's actual desktop.
    {
        const auto personal=temp.root.getChildFile("Personal Desktop");
        const auto common=temp.root.getChildFile("Public Desktop");
        const auto first=temp.root.getChildFile("First/MR Live.exe");
        const auto second=temp.root.getChildFile("Second/MR Live.exe");
        const auto wrong=temp.root.getChildFile("Other.exe");
        check(personal.createDirectory().wasOk()&&common.createDirectory().wasOk()&&
              first.getParentDirectory().createDirectory().wasOk()&&second.getParentDirectory().createDirectory().wasOk()&&
              first.replaceWithText("fixture")&&second.replaceWithText("fixture")&&wrong.replaceWithText("fixture"),
              "#439 Create shortcut target fixtures");
        const juce::Array<juce::File> roots{personal,common};
        check(live::liveLaunchTargets({},roots).isEmpty(),"#439 No shortcut requires manual selection");
        check(first.createShortcut("",common.getChildFile("Concert application.lnk"))&&
              wrong.createShortcut("",personal.getChildFile("MR Live.lnk")),
              "#439 Create real shortcuts with arbitrary names");
        auto targets=live::liveLaunchTargets({},roots);
        check(targets.size()==1&&live::sameLiveExecutable(targets[0],first),"#439 Resolve public desktop link by executable, not shortcut name");
        check(first.createShortcut("",personal.getChildFile("Alternate link.lnk")),
              "#439 Create duplicate desktop shortcut");
        check(live::liveLaunchTargets({},roots).size()==1,"#439 Duplicate links to same install are unambiguous");
        check(second.createShortcut("",personal.getChildFile("Another version.lnk")),
              "#439 Create second install shortcut");
        check(live::liveLaunchTargets({},roots).size()==2,"#439 Multiple installs require selection");
        targets=live::liveLaunchTargets(first.getFullPathName(),roots);
        check(targets.size()==1&&targets[0]==first,"#439 Explicit launch preference wins");
        ViewSettings settings;settings.liveExecutable=first.getFullPathName();
        check(ViewSettings::decode(settings.encode()).liveExecutable==settings.liveExecutable,
              "#439 MR Live path preference roundtrip");
        check(first.deleteFile(),"#439 Remove target of stale shortcut");
        check(live::liveLaunchTargets(settings.liveExecutable,roots).isEmpty(),
              "#439 Stale explicit choice must not silently select another install");
        targets=live::liveLaunchTargets({},roots);
        check(targets.size()==1&&live::sameLiveExecutable(targets[0],second),"#439 Automatic discovery ignores missing targets");
    }
    {
        mrs::Project musical;musical.sample_rate=48000;
        musical.time.tempos={{0,100.},{4*mrs::ppq,120.},{16*mrs::ppq,90.}};
        musical.time.meters={{1,4,4},{5,3,4}};
        musical.sections={{mrs::new_id(),"Verse",0,8*mrs::ppq},{mrs::new_id(),"Chorus",8*mrs::ppq,16*mrs::ppq}};
        musical.chords={{mrs::new_id(),"Dm7",3*mrs::ppq,5*mrs::ppq},{mrs::new_id(),"G7",7*mrs::ppq,9*mrs::ppq}};
        const mrs::Timeline timing(musical.time,musical.sample_rate);
        const auto begin=timing.to_samples(4*mrs::ppq),end=timing.to_samples(12*mrs::ppq);
        const auto context=live::studioExportContext(musical,begin,end,"Song");
        check(context.bpm&&*context.bpm==120.&&context.sourceMeter=="4/4"&&context.lengthBars&&*context.lengthBars==2.,"rebased active tempo meter and length");
        check(context.sections.size()==2&&static_cast<double>(context.sections[0]["start"])==0.&&static_cast<double>(context.sections[1]["length"])==1.,"clip and rebase sections");
        check(context.chords.size()==2&&static_cast<double>(context.chords[0]["start"])==0.&&static_cast<double>(context.chords[0]["length"])==.25&&context.chords[0]["symbol"].toString()=="Dm7","clip and rebase authored chords");
        bool rejected=false;try{(void)live::studioExportContext(musical,0,end,"Song");}catch(const std::exception&){rejected=true;}
        check(rejected,"variable tempo rejected");
        rejected=false;try{(void)live::studioExportContext(musical,begin+1,end,"Song");}catch(const std::exception&){rejected=true;}
        check(rejected,"off-grid range rejected");
    }
    const auto source=temp.root.getChildFile("input.wav");
    const auto sourcePath=std::filesystem::path(source.getFullPathName().toWideCharPointer());
    std::vector<float> tone(96000,.125f);
    {mrs::audio::Recorder writer(sourcePath,48000,0,{0});
     for(std::size_t first=0;first<tone.size();first+=4096)
        writer.capture(tone.data()+first,1,static_cast<std::uint32_t>(std::min<std::size_t>(4096,tone.size()-first)),first);
     writer.finish();}
    Desktop d(true);
    d.app.import_wav(sourcePath);
    d.app.set_track_color(d.project()->tracks.front().id,0x25a7cd);
    d.refresh(true);d.showProjectHome(false);
    d.app.save_project(std::filesystem::path(temp.root.getChildFile("Demo.mrsproject").getFullPathName().toWideCharPointer()));
    d.view.exportFormat=1;d.view.exportRange=1;
    d.action(Desktop::exportAudioAction);
    check(d.exportWindow&&d.exportWindow->isVisible(),"File menu opens export window");
    auto* exportPanel=dynamic_cast<ExportAudioPanel*>(d.exportWindow->getContentComponent());
    check(exportPanel&&exportPanel->selectedRange()==mrs::LoopRange{0,96000},"export range reflects source");
    check(exportPanel->start.isEnabled(),"valid export ready");
    check(exportPanel->renderSpeed.getSelectedId()==1&&exportPanel->renderSpeed.getNumItems()==2,"Master Out defaults to Fast Offline");
    exportPanel->mp3.onClick();check(exportPanel->format==2&&exportPanel->mp3.getToggleState(),"MP3 selection");
    exportPanel->wav.onClick();check(exportPanel->format==1&&exportPanel->wav.getToggleState(),"WAV selection");
    for(auto* component:std::array<juce::Component*,9>{&exportPanel->wav,&exportPanel->mp3,&exportPanel->name,&exportPanel->range,&exportPanel->renderSpeed,&exportPanel->folder,&exportPanel->bar,&exportPanel->detail,&exportPanel->start})
        check(!component->getBounds().isEmpty()&&exportPanel->getLocalBounds().contains(component->getBounds()),"export control bounds");
    const auto before=d.app.services().projects->state();
    check(juce::File(exportPanel->folder.getText()).getFileName()=="Mixdown","default Studio Mixdown");
    check(juce::File(exportPanel->folder.getText())==temp.root.getChildFile("Mixdown"),"Mixdown beside saved project");
    exportPanel->name.setText("mix",false);exportPanel->updateRange();exportPanel->start.onClick();
    if(!exportPanel->busy||!d.app.export_active())throw std::runtime_error("export worker did not start: "+exportPanel->detail.getText().toStdString());
    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(exportPanel->busy&&std::chrono::steady_clock::now()<limit){
        exportPanel->timerCallback();std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(exportPanel->busy||!exportPanel->finished||d.app.export_active())throw std::runtime_error("export did not complete: "+exportPanel->detail.getText().toStdString());
    const auto result=temp.root.getChildFile("Mixdown/mix.wav");
    check(exportPanel->output==result&&!temp.root.getChildFile("Exports").exists(),"export reveal target and no Exports");
    const auto info=mrs::audio::inspect_wav(std::filesystem::path(result.getFullPathName().toWideCharPointer()));
    check(info.sample_rate==48000&&info.bits==24&&info.channels==2&&info.frame_count==96000,"WAV produced through dialog");
    check(d.app.services().projects->state().project==before.project,"export preserves project");
    {
        const auto library=findHomeProjects(temp.root);
        check(std::any_of(library.files.begin(),library.files.end(),[&](const auto& entry){
            return entry.file.getFileName()=="Demo.mrsproject"&&entry.mixes==std::vector<juce::File>{result};
        }),"HOME finds exported mix beside project");
        auto previewEngine=std::make_unique<mrs::audio::AudioEngine>();
        auto& engine=*previewEngine;
        engine.prepare({48000,0,2,128},{});
        engine.play_library_preview(std::filesystem::path(result.getFullPathName().toWideCharPointer()));
        std::array<float,256> block{};
        bool heard=false;
        for(int n=0;n<300&&!heard;++n){
            engine.process(nullptr,block.data(),128);
            heard=std::any_of(block.begin(),block.end(),[](float v){return std::abs(v)>.0001f;});
            if(!heard)juce::Thread::sleep(2);
        }
        check(heard,"preview exported mix without opening a project");
        engine.stop_library_preview();
        check(!engine.library_preview_state().playing,"preview stops");
    }
    exportPanel->start.onClick();
    check(!exportPanel->busy&&exportPanel->operation.getText()=="Export failed"&&result.existsAsFile(),"dialog refuses overwrite");
    d.exportWindow->closeButtonPressed();
    check(!d.exportWindow->isVisible()&&!d.app.export_active(),"close export window");
    d.showExportAudio();check(d.exportWindow&&d.exportWindow->isVisible(),"reopen export window");
    d.exportWindow->closeButtonPressed();
    d.action(Desktop::exportToLiveAction);
    check(d.exportWindow&&d.exportWindow->isVisible(),"File menu opens stem export window");
    auto* stems=dynamic_cast<ExportAudioPanel*>(d.exportWindow->getContentComponent());
    check(stems&&stems->liveExport&&stems->stemRows.size()==1&&stems->directMode(),"stem mode defaults to existing Show");
    check(stems->renderSpeed.getSelectedId()==1&&!stems->renderSpeed.getBounds().isEmpty(),"Export to MR Live defaults to Fast Offline");
    auto uncoloured=d.project()->tracks.front();uncoloured.color.reset();
    check(ExportAudioPanel::stemTrackColour(uncoloured)==juce::Colour(0xff000000|ObjectPalette::defaultClip),
          "#439 Uncoloured source uses the existing track palette default");
    const auto& swatch=stems->stemRows.front();
    check(swatch.strip->colour==juce::Colour(0xff25a7cd)&&swatch.strip->getWidth()==5&&
          swatch.strip->getRight()<=swatch.toggle->getX()&&swatch.strip->getHeight()<swatch.toggle->getHeight(),
          "#439 Stem colour matches source and is left of the checkbox");
    stems->liveDestination.setSelectedId(2,juce::sendNotificationSync);
    check(!stems->start.isEnabled(),"empty stem selection disables export");
    stems->selectAll.onClick();check(stems->selectedTracks().size()==1&&stems->start.isEnabled(),"All selects eligible tracks");
    stems->selectNone.onClick();check(stems->selectedTracks().empty()&&!stems->start.isEnabled(),"None clears selection");
    check(swatch.strip->colour==juce::Colour(0xff25a7cd)&&swatch.strip->isVisible(),
          "#439 Deselection keeps track colour visible");
    stems->selectAll.onClick();
    check(!stems->trackViewport.getBounds().isEmpty()&&!stems->stemRows[0].toggle->getBounds().isEmpty(),"stem list layout");
    stems->folder.setText(temp.root.getFullPathName(),false);
    stems->name.setText("backing",false);stems->updateRange();stems->start.onClick();
    check(stems->busy&&d.app.export_active(),"stem worker started");
    const auto stemLimit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(stems->busy&&std::chrono::steady_clock::now()<stemLimit){
        stems->timerCallback();std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(stems->busy||!stems->finished||d.app.export_active())throw std::runtime_error("stem export did not complete: "+stems->detail.getText().toStdString());
    const auto portableNames=live::studioPortableWavNames(*d.project(),stems->selectedTracks());
    const auto portableStemFile=temp.root.getChildFile("backing").getChildFile(portableNames.front());
    const auto stemInfo=mrs::audio::inspect_wav(live::mediaFsPath(portableStemFile));
    const auto stemFile=temp.root.getChildFile("numbered-fixture").getChildFile("stem-1.wav");
    check(stemFile.getParentDirectory().createDirectory().wasOk()&&portableStemFile.copyFileTo(stemFile),"stage numbered renderer fixture");
    check(stemInfo.sample_rate==48000&&stemInfo.bits==24&&stemInfo.channels==2&&stemInfo.frame_count==96000,"stem WAV produced through dialog");
    const auto liveFile=temp.root.getChildFile("backing").getChildFile("Item.mrlive");
    const auto exported=LiveDocument::read(liveFile);
    check(exported.interfaceState["items"].size()==1,"one native item exported");
    const auto item=exported.interfaceState["items"][0]["id"].toString();
    const auto rows=live::playbackRows(exported.interfaceState,item);
    check(rows.size()==1&&rows[0]["file"].toString()==portableStemFile.getFullPathName(),"native item relinks exported WAV");
    check(rows[0]["exportedStemId"].toString()==juce::String::fromUTF8(stems->selectedTracks().front().value.c_str()),"export persists stable source track identity");
    check(exported.interfaceState["setlists"][0]["entries"].size()==0,"export does not insert performance entry");
    // Direct export preparation must preserve the target's existing contents
    // and selection, while adding a distinct Item.
    auto target=exported.clone();target.managedMedia=true;
    live::insertEntry(target.interfaceState,item);
    live::put(target.interfaceState,"currentItem",item);
    const auto namedLane=live::playbackChannelId(target.interfaceState,rows[0]);
    check(live::find(target.interfaceState,"channels",live::primaryPlaybackId(target.interfaceState))["name"].toString()=="Playback"&&
          live::find(target.interfaceState,"channels",namedLane)["playbackParent"].toString()==live::primaryPlaybackId(target.interfaceState),
          "#438 Portable Item uses a Playback container and named child");
    const auto oldState=target.signature();
    const auto oldItem=live::find(target.interfaceState,"items",item).clone();
    const auto oldChannels=target.interfaceState["channels"].clone();
    const auto oldLists=target.interfaceState["setlists"].clone();
    const auto prepared=live::appendStudioExportItem(target,*d.project(),0,96000,
        "backing",stems->selectedTracks(),stemFile.getParentDirectory(),false,false);
    check(target.signature()==oldState&&prepared.itemId!=item,"append creates detached Item with stable distinct identity");
    const auto& appended=prepared.document.interfaceState;
    check(appended["items"].size()==2&&appended["currentItem"].toString()==item&&
          live::sameShowValue(appended["setlists"],oldLists)&&live::sameShowValue(appended["channels"],oldChannels)&&
          live::sameShowValue(live::find(appended,"items",item),oldItem),
          "direct export keeps existing Item, channel, Setlist and selection");
    const auto appendedRows=live::playbackRows(appended,prepared.itemId);
    check(appendedRows.size()==1&&appendedRows[0]["exportedStemId"]==rows[0]["exportedStemId"]&&
          live::playbackChannelId(appended,appendedRows[0])==namedLane&&
          live::find(appended,"items",prepared.itemId)["name"].toString()=="backing",
          "new Item retains source identity without replacing a same-name Item");
    bool rejected=false;
    try{auto legacy=target.clone();legacy.managedMedia=false;
        (void)live::appendStudioExportItem(legacy,*d.project(),0,96000,"backing",stems->selectedTracks(),stemFile.getParentDirectory());
    }catch(const std::exception&){rejected=true;}
    check(rejected&&target.signature()==oldState,"legacy target requires Save As before direct export");
    const auto concert=live::writeManagedShowCopy(target,temp.root.getChildFile("Concert.mrlive"));
    const auto beforeAppend=LiveDocument::read(concert);
    const auto initialDigest=mrs::sha256_file(live::mediaFsPath(concert));
    {
        live::LiveShowLease open(concert);
        rejected=false;
        try{live::StudioShowExportTarget blocked(concert);}catch(const std::exception&){rejected=true;}
        check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==initialDigest,"open Show rejects direct export");
    }
    juce::String newItem;
    {
        live::StudioShowExportTarget destination(concert);
        std::stop_source cancel;cancel.request_stop();
        check(!destination.publish(*d.project(),0,96000,"backing",stems->selectedTracks(),
              stemFile.getParentDirectory(),false,false,cancel.get_token()),"cancelled direct export");
        check(mrs::sha256_file(live::mediaFsPath(concert))==initialDigest,"cancel preserves target bytes");
        const auto publishedItem=destination.publish(*d.project(),0,96000,"backing",stems->selectedTracks(),
            stemFile.getParentDirectory(),false,false);
        check(publishedItem.has_value(),"direct export publishes existing managed Show");
        newItem=*publishedItem;
    }
    const auto reopened=LiveDocument::read(concert);
    check(reopened.interfaceState["items"].size()==2&&newItem!=item&&
          live::sameShowValue(reopened.interfaceState["setlists"],beforeAppend.interfaceState["setlists"])&&
          live::sameShowValue(reopened.interfaceState["channels"],beforeAppend.interfaceState["channels"])&&
          live::sameShowValue(live::find(reopened.interfaceState,"items",item),oldItem),
          "direct export Save/Reopen preserves existing concert data");
    const auto directRows=live::playbackRows(reopened.interfaceState,newItem);
    const auto originalRows=live::playbackRows(reopened.interfaceState,item);
    check(directRows.size()==1&&directRows[0]["file"]==originalRows[0]["file"]&&
          juce::File(directRows[0]["file"].toString()).existsAsFile(),"direct export reuses identical Show WAV");
    {
        live::StudioShowExportTarget destination(concert);
        auto external=LiveDocument::read(concert);external.title="External edit";external.write(concert);
        const auto externalDigest=mrs::sha256_file(live::mediaFsPath(concert));
        rejected=false;
        try{(void)destination.publish(*d.project(),0,96000,"backing",stems->selectedTracks(),
            stemFile.getParentDirectory(),false,false);}catch(const std::exception&){rejected=true;}
        check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==externalDigest,
              "changed target rejected without overwriting external edit");
    }
    // #437 Audio-only Update Item keeps concert settings and a shared original WAV.
    {
        auto edit=LiveDocument::read(concert);
        auto& editState=edit.interfaceState;
        const auto secondaryLane=live::addChannel(editState,"Playback","Update fixture second stem");
        live::put(live::require(editState,"channels",secondaryLane),"playbackParent",live::primaryPlaybackId(editState));
        live::bindPlaybackSource(editState,newItem,secondaryLane,directRows[0]["file"].toString(),false);
        auto otherStem=live::playbackStem(editState,newItem,live::playbackStemForChannel(editState,newItem,secondaryLane));
        live::put(otherStem,"exportedStemId","update-fixture-other");
        live::put(otherStem,"gain",-3.);
        live::insertEntry(editState,newItem);
        auto currentUpdateStem=live::playback(editState,newItem);
        live::put(currentUpdateStem,"gain",-7.);
        edit.write(concert);
        const auto baseline=LiveDocument::read(concert);
        const auto beforeUpdate=mrs::sha256_file(live::mediaFsPath(concert));
        const auto staging=temp.root.getChildFile("update-staging");
        check(staging.createDirectory().wasOk(),"#437 update staging folder");
        const auto replacement=staging.getChildFile("stem-1.wav");
        juce::MemoryBlock changedSamples;
        check(stemFile.loadFileAsData(changedSamples)&&changedSamples.getSize()>44,"#437 load synthetic PCM fixture");
        static_cast<unsigned char*>(changedSamples.getData())[changedSamples.getSize()-1]^=1;
        check(replacement.replaceWithData(changedSamples.getData(),changedSamples.getSize()),"#437 write different PCM fixture");
        {
            live::StudioShowExportTarget destination(concert);
            std::stop_source stopped;stopped.request_stop();
            check(!destination.publishUpdate(*d.project(),0,96000,newItem,stems->selectedTracks(),staging,stopped.get_token()),
                  "#437 cancelled update");
            rejected=false;
            try{(void)destination.publishUpdate(*d.project(),0,96000,"missing-item",stems->selectedTracks(),staging);}
            catch(const std::exception&){rejected=true;}
            check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==beforeUpdate,
                  "#437 missing target cannot create or overwrite an Item");
            rejected=false;
            try{(void)destination.publishUpdate(*d.project(),0,192000,newItem,stems->selectedTracks(),staging);}
            catch(const std::exception&){rejected=true;}
            check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==beforeUpdate,
                  "#437 incompatible length cannot silently resize a Show");
        }
        // Fail on the second source after the first replacement was copied.
        // A rolled-back copy must not accumulate an owned file.
        auto updateProject=*d.project();
        auto extra=updateProject.tracks.front();extra.id=mrs::Id{"update-fixture-other"};extra.name="Update fixture second stem";
        updateProject.tracks.push_back(extra);
        auto updateIds=stems->selectedTracks();updateIds.push_back(extra.id);
        const auto mediaFolder=concert.getParentDirectory().getChildFile("Media");
        const auto originalFileCount=mediaFolder.findChildFiles(juce::File::findFiles,true,"*.wav").size();
        {
            live::StudioShowExportTarget destination(concert);
            rejected=false;
            try{(void)destination.publishUpdate(updateProject,0,96000,newItem,updateIds,staging);}
            catch(const std::exception&){rejected=true;}
            check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==beforeUpdate&&
                  mediaFolder.findChildFiles(juce::File::findFiles,true,"*.wav").size()==originalFileCount,
                  "#437 missing second replacement rolls back WAV and document");
        }
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(*d.project(),0,96000,newItem,stems->selectedTracks(),staging)==std::optional<juce::String>(newItem),
                  "#437 updates explicit Item identity");
        }
        const auto updated=LiveDocument::read(concert);
        const auto updatedRows=live::playbackRows(updated.interfaceState,newItem);
        const auto baselineRows=live::playbackRows(baseline.interfaceState,newItem);
        const auto newFile=juce::File(updatedRows[0]["file"].toString());
        check(updatedRows.size()==2&&newFile!=juce::File(baselineRows[0]["file"].toString())&&
              mrs::sha256_file(live::mediaFsPath(newFile))==mrs::sha256_file(live::mediaFsPath(replacement))&&
              updatedRows[0]["gain"]==juce::var(-7.)&&
              live::sameShowValue(updatedRows[1],baselineRows[1])&&
              live::sameShowValue(updated.interfaceState["items"],baseline.interfaceState["items"])&&
              live::sameShowValue(updated.interfaceState["channels"],baseline.interfaceState["channels"])&&
              live::sameShowValue(updated.interfaceState["setlists"],baseline.interfaceState["setlists"])&&
              live::playbackRows(updated.interfaceState,item)[0]["file"]==originalRows[0]["file"]&&
              juce::File(originalRows[0]["file"].toString()).existsAsFile(),
              "#437 selective update preserves other stems, shared media, IDs, channel mix and working stem gain");
        auto expanded=updated.clone();
        auto& expandedState=expanded.interfaceState;
        const auto reusableLane=live::addChannel(expandedState,"Playback","Update fixture free lane");
        live::put(live::require(expandedState,"channels",reusableLane),"playbackParent",live::primaryPlaybackId(expandedState));
        expanded.write(concert);
        auto addedProject=*d.project();
        auto newSource=addedProject.tracks.front();newSource.id=mrs::Id{"update-fixture-new"};
        newSource.name="Update fixture free lane";addedProject.tracks.push_back(newSource);
        auto collidingSource=newSource;collidingSource.id=mrs::Id{"update-fixture-collision"};
        collidingSource.name="Update fixture second stem";addedProject.tracks.push_back(collidingSource);
        const std::vector<mrs::Id> addedIds{newSource.id,collidingSource.id};
        check(replacement.copyFileTo(staging.getChildFile("stem-2.wav")),"#437 stage second new source");
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(addedProject,0,96000,newItem,addedIds,staging)==std::optional<juce::String>(newItem),
                  "#437 new sources added to existing Item");
        }
        const auto expandedDoc=LiveDocument::read(concert);
        const auto expandedRows=live::playbackRows(expandedDoc.interfaceState,newItem);
        check(expandedRows.size()==4&&
              expandedRows[2]["exportedStemId"].toString()=="update-fixture-new"&&
              live::playbackChannelId(expandedDoc.interfaceState,expandedRows[2])==reusableLane&&
              expandedRows[3]["exportedStemId"].toString()=="update-fixture-collision"&&
              live::playbackChannelId(expandedDoc.interfaceState,expandedRows[3])!=secondaryLane&&
              live::sameShowValue(expandedRows[1],updatedRows[1])&&
              expandedRows[0]["file"]==updatedRows[0]["file"]&&
              expandedRows[0]["gain"]==juce::var(-7.)&&
              live::sameShowValue(expandedDoc.interfaceState["setlists"],updated.interfaceState["setlists"]),
              "#437 named lane reuse, occupied-name collision, preserve concert mix and audio");
        // Retire only now-unreferenced replacements; the additional
        // stems deliberately share the first replacement and keep it alive.
        const auto replacement2=staging.getChildFile("retirement").getChildFile("stem-1.wav");
        check(replacement2.getParentDirectory().createDirectory().wasOk(),"#437 retirement stage");
        static_cast<unsigned char*>(changedSamples.getData())[changedSamples.getSize()-1]^=2;
        check(replacement2.replaceWithData(changedSamples.getData(),changedSamples.getSize()),"#437 write next PCM fixture");
        const auto sharedBefore=LiveDocument::read(concert);
        const auto sharedPath=juce::File(live::playbackRows(sharedBefore.interfaceState,newItem)[0]["file"].toString());
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(*d.project(),0,96000,newItem,stems->selectedTracks(),replacement2.getParentDirectory()).has_value(),
                  "#437 publish next replacement before retirement");
        }
        const auto retiredDoc=LiveDocument::read(concert);
        const auto activePath=juce::File(live::playbackRows(retiredDoc.interfaceState,newItem)[0]["file"].toString());
        check(sharedPath.existsAsFile()&&activePath.existsAsFile()&&activePath!=sharedPath&&
              juce::File(originalRows[0]["file"].toString()).existsAsFile(),
              "#437 shared old media survives replacement");
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(*d.project(),0,96000,newItem,stems->selectedTracks(),staging).has_value(),
                  "#437 restore prior identical content");
        }
        check(!activePath.existsAsFile()&&sharedPath.existsAsFile(),"#437 unreferenced superseded WAV retired after commit");
        auto musicalUpdateProject=*d.project();
        musicalUpdateProject.sections={{mrs::new_id(),"Intro",0,4*mrs::ppq}};
        musicalUpdateProject.chords={{mrs::new_id(),"Dm7",0,4*mrs::ppq}};
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(musicalUpdateProject,0,96000,newItem,stems->selectedTracks(),staging,{},true,false)==std::optional<juce::String>(newItem),
                  "#437 update selected Sections only");
        }
        auto afterSections=LiveDocument::read(concert);
        const auto sectionRows=live::musicalRows(afterSections.interfaceState,newItem,live::MusicalLane::sections);
        const auto sectionId=sectionRows[0]["id"].toString();
        check(sectionRows.size()==1&&sectionRows[0]["name"].toString()=="Intro"&&
              live::sameShowValue(live::musicalRows(afterSections.interfaceState,newItem,live::MusicalLane::chords),
                                  live::musicalRows(expandedDoc.interfaceState,newItem,live::MusicalLane::chords)),
              "#437 unchecked Chords unchanged");
        live::setPerformanceMode(afterSections.interfaceState,newItem,sectionId,mrs::PerformanceMode::loop);
        afterSections.write(concert);
        const auto protectedDigest=mrs::sha256_file(live::mediaFsPath(concert));
        auto conflictingProject=musicalUpdateProject;
        conflictingProject.sections.clear();
        {
            live::StudioShowExportTarget destination(concert);
            rejected=false;
            try{(void)destination.publishUpdate(conflictingProject,0,96000,newItem,stems->selectedTracks(),staging,{},true,false);}
            catch(const std::exception&){rejected=true;}
            check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==protectedDigest,
                  "#437 removing performance-controlled section is atomic conflict");
        }
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(musicalUpdateProject,0,96000,newItem,stems->selectedTracks(),staging,{},false,true)==std::optional<juce::String>(newItem),
                  "#437 update selected Chords only");
        }
        const auto afterChords=LiveDocument::read(concert);
        const auto chordRows=live::musicalRows(afterChords.interfaceState,newItem,live::MusicalLane::chords);
        check(chordRows.size()==1&&chordRows[0]["symbol"].toString()=="Dm7"&&
              live::sameShowValue(live::musicalRows(afterChords.interfaceState,newItem,live::MusicalLane::sections),sectionRows)&&
              live::itemPerformanceMode(afterChords.interfaceState,sectionId)==mrs::PerformanceMode::loop,
              "#437 selected Chords update the Item; existing section and mode retained");
        // A changed meter/tempo at equal seconds, with ALL selected existing
        // identities. Keep the protected section and concert settings.
        auto timingProject=addedProject;
        timingProject.tracks.push_back(extra);
        timingProject.time.tempos={{0,90.}};
        timingProject.time.meters={{1,3,4}};
        auto timingIds=stems->selectedTracks();timingIds.push_back(extra.id);
        timingIds.insert(timingIds.end(),addedIds.begin(),addedIds.end());
        check(replacement.copyFileTo(staging.getChildFile("stem-3.wav"))&&
              replacement.copyFileTo(staging.getChildFile("stem-4.wav")),"#437 stage all timing stems");
        const auto timingDigest=mrs::sha256_file(live::mediaFsPath(concert));
        {
            live::StudioShowExportTarget destination(concert);
            rejected=false;
            try{(void)destination.publishUpdate(timingProject,0,96000,newItem,stems->selectedTracks(),staging,{},false,false,true);}
            catch(const std::exception&){rejected=true;}
            check(rejected&&mrs::sha256_file(live::mediaFsPath(concert))==timingDigest,
                  "#437 partial timing update rejected atomically");
        }
        {
            live::StudioShowExportTarget destination(concert);
            check(destination.publishUpdate(timingProject,0,96000,newItem,timingIds,staging,{},false,false,true).has_value(),
                  "#437 compatible timing update published");
        }
        const auto timingDoc=LiveDocument::read(concert);
        check(live::find(timingDoc.interfaceState,"items",newItem)["meter"].toString()=="3/4"&&
              live::find(timingDoc.interfaceState,"items",newItem)["tempo"]==juce::var(90.)&&
              live::sameShowValue(live::musicalRows(timingDoc.interfaceState,newItem,live::MusicalLane::sections),sectionRows)&&
              live::itemPerformanceMode(timingDoc.interfaceState,sectionId)==mrs::PerformanceMode::loop&&
              live::sameShowValue(timingDoc.interfaceState["setlists"],afterChords.interfaceState["setlists"]),
              "#437 timing update preserves the working grid without altering unselected musical data or setlist");
    }
    // A missing second staged stem fails after copying the first new WAV.
    // MediaCopy must roll back the owned file and leave the original JSON.
    LiveDocument blank;blank.ensureInterface();blank.managedMedia=true;
    const auto rollbackShow=live::writeManagedShowCopy(blank,temp.root.getChildFile("Rollback.mrlive"));
    const auto rollbackDigest=mrs::sha256_file(live::mediaFsPath(rollbackShow));
    auto twoTracks=*d.project();
    auto second=twoTracks.tracks.front();second.id=mrs::Id{"direct-export-missing-stem"};second.name="Missing stem";
    twoTracks.tracks.push_back(second);
    auto twoIds=stems->selectedTracks();twoIds.push_back(second.id);
    {
        live::StudioShowExportTarget destination(rollbackShow);
        rejected=false;
        try{(void)destination.publish(twoTracks,0,96000,"New Item",twoIds,
            stemFile.getParentDirectory(),false,false);}catch(const std::exception&){rejected=true;}
        check(rejected&&mrs::sha256_file(live::mediaFsPath(rollbackShow))==rollbackDigest,
              "failed multi-stem publication leaves Show JSON intact");
    }
    check(rollbackShow.getParentDirectory().getChildFile("Media").findChildFiles(juce::File::findFiles,true,"*.wav").isEmpty(),
          "failed multi-stem publication removes newly copied WAV");
    {
        LiveDocument assignmentShow;assignmentShow.ensureInterface();assignmentShow.managedMedia=true;
        auto& state=assignmentShow.interfaceState;
        const auto first=live::addChannel(state,"Playback","First Playback");
        const auto bass=live::addPlaybackStemChannel(state,first,"Bass");
        const auto drums=live::addPlaybackStemChannel(state,first,"Drums");
        const auto other=live::addChannel(state,"Playback","Second Playback");
        live::put(live::require(state,"channels",other),"playbackIndependent",true);
        const auto otherBass=live::addPlaybackStemChannel(state,other,"Bass");
        const auto plannedItem=live::addItem(state,"Planned Item");
        const auto show=live::writeManagedShowCopy(assignmentShow,temp.root.getChildFile("Assignment.mrlive"));
        const auto digest=mrs::sha256_file(live::mediaFsPath(show));
        // Older Show stems can inherit the primary group without an explicit
        // playbackParent. Resolve them without rewriting the saved structure.
        auto legacy=state.clone();
        const auto legacyItem=legacy["items"][0]["id"].toString();
        live::bindPlaybackSource(legacy,legacyItem,first,"root.wav",false);
        live::bindPlaybackSource(legacy,legacyItem,bass,"bass.wav",false);
        live::bindPlaybackSource(legacy,legacyItem,drums,"drums.wav",false);
        for(const auto& lane:{bass,drums})
            live::require(legacy,"channels",lane).getDynamicObject()->removeProperty("playbackParent");
        const auto legacyBefore=live::canonical(legacy);
        check(live::studioPlaybackGroups(legacy).size()==2&&live::studioPlaybackChannels(legacy,first).size()==2&&
              live::canonical(legacy)==legacyBefore,"#508 legacy grouping is read without a format migration");
        stems->liveDestination.setSelectedId(1,juce::sendNotificationSync);
        stems->showFile=show.getFullPathName();stems->folder.setText(stems->showFile,false);
        stems->reloadShow.onClick();
        check(stems->playbackIds.size()==2&&stems->selectedPlaybackId().isEmpty()&&stems->channelIds.isEmpty(),
              "#508 saved Show lists groups separately and requires explicit Playback choice");
        stems->playbackGroup.setSelectedId(stems->playbackIds.indexOf(first)+1,juce::sendNotificationSync);
        check(stems->folder.getBottom()<=stems->playbackGroup.getY()&&
              stems->playbackGroup.getBottom()<=stems->liveDestination.getY()&&
              stems->liveDestination.getBottom()<=stems->name.getY()&&
              stems->stemRows.front().toggle->getRight()<stems->stemRows.front().destination->getX(),
              "#508 Show, Playback, operation, Item and separate assignment columns follow the intended layout");
        check(stems->channelIds.size()==2&&stems->channelIds.contains(bass)&&stems->channelIds.contains(drums)&&
              !stems->channelIds.contains(otherBass)&&stems->stemRows.front().destination->getSelectedId()==0,
              "#508 destinations include empty children of selected group only; no automatic assignment");
        stems->checkAssignments.onClick();
        check(stems->assignmentStatus.getText().contains("Assign every stem"),"#508 missing assignment explained");
        stems->stemRows.front().destination->setSelectedId(stems->channelIds.indexOf(bass)+1,juce::sendNotificationSync);
        stems->name.setText("Assigned Item",false);stems->updateRange();
        stems->checkAssignments.onClick();
        check(stems->selectedAssignments().front().channel==bass&&stems->assignmentStatus.getText().contains("no conflicts")&&
              stems->start.isEnabled(),"#508 a valid assignment by channel ID enables export");
        const std::vector<live::StudioStemAssignment> conflict{{twoIds[0],bass},{twoIds[1],bass}};
        rejected=false;
        try{live::validateStudioAssignments(state,first,twoIds,conflict);}catch(const std::exception&){rejected=true;}
        check(rejected,"#508 two sources cannot silently share one destination");
        auto valid=conflict;valid[1].channel=drums;
        live::validateStudioAssignments(state,first,twoIds,valid);
        valid[1].channel=otherBass;rejected=false;
        try{live::validateStudioAssignments(state,first,twoIds,valid);}catch(const std::exception&){rejected=true;}
        check(rejected,"#508 cross-group channel assignment rejected");
        valid[1].channel="deleted-channel";rejected=false;
        try{live::validateStudioAssignments(state,first,twoIds,valid);}catch(const std::exception&){rejected=true;}
        check(rejected,"#508 deleted channel assignment rejected");
        auto unsaved=LiveDocument::read(show);
        live::put(live::require(unsaved.interfaceState,"channels",bass),"name","Bass renamed");
        check(stems->showPreview->document.interfaceState["channels"][1]["name"].toString()=="Bass"&&
              mrs::sha256_file(live::mediaFsPath(show))==digest,"#508 unsaved Live structure does not change saved preview");
        unsaved.write(show);
        const auto renamedDigest=mrs::sha256_file(live::mediaFsPath(show));
        stems->checkAssignments.onClick();
        check(stems->assignmentStatus.getText().contains("Show changed"),"#508 saved changes invalidate assignment map");
        stems->start.onClick();
        check(!stems->busy&&!d.app.export_active()&&stems->detail.getText().contains("Show changed"),
              "#508 stale assignment is rejected before renderer preparation");
        stems->reloadShow.onClick();
        check(stems->selectedPlaybackId().isEmpty()&&stems->selectedAssignments().front().channel.isEmpty(),
              "#508 reload requires explicit group and assignments again");
        stems->playbackGroup.setSelectedId(stems->playbackIds.indexOf(first)+1,juce::sendNotificationSync);
        check(stems->channelIds.contains(bass)&&stems->stemRows.front().destination->getItemText(stems->channelIds.indexOf(bass)).contains("Bass renamed"),
              "#508 reload sees saved rename with same channel ID");
        stems->stemRows.front().destination->setSelectedId(stems->channelIds.indexOf(bass)+1,juce::sendNotificationSync);
        stems->playbackGroup.setSelectedId(stems->playbackIds.indexOf(other)+1,juce::sendNotificationSync);
        check(stems->channelIds.size()==1&&stems->channelIds.contains(otherBass)&&
              stems->stemRows.front().destination->getSelectedId()==0,"#508 changing Playback clears earlier assignments");
        stems->liveRenderMode.setSelectedId(2,juce::sendNotificationSync);
        check(!stems->playbackGroup.isVisible()&&!stems->checkAssignments.isVisible()&&!stems->stemRows.front().destination->isVisible(),
              "#508 Stereo Mix has no assignment UI");
        stems->liveRenderMode.setSelectedId(1,juce::sendNotificationSync);
        stems->liveDestination.setSelectedId(2,juce::sendNotificationSync);
        check(!stems->playbackGroup.isVisible()&&!stems->stemRows.front().destination->isVisible(),
              "#508 Portable Item has no Show assignment UI");
        check(mrs::sha256_file(live::mediaFsPath(show))==renamedDigest,
              "#508 selection does not write Show");
        const auto renderAssigned=[&]{
            check(stems->start.isEnabled(),"#508 assigned export enabled");
            stems->start.onClick();
            if(!stems->busy)throw std::runtime_error("#508 assigned worker did not start: "+stems->detail.getText().toStdString());
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(stems->busy&&std::chrono::steady_clock::now()<deadline) {
                stems->timerCallback();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if(stems->busy||!stems->finished||d.app.export_active())
                throw std::runtime_error("#508 assigned export failed: "+stems->detail.getText().toStdString());
        };
        const auto chooseChannel=[&](const juce::String& group,const juce::String& channel){
            stems->playbackGroup.setSelectedId(stems->playbackIds.indexOf(group)+1,juce::sendNotificationSync);
            stems->stemRows.front().destination->setSelectedId(stems->channelIds.indexOf(channel)+1,juce::sendNotificationSync);
        };
        stems->liveDestination.setSelectedId(1,juce::sendNotificationSync);
        chooseChannel(other,otherBass);
        renderAssigned();
        const auto afterNew=LiveDocument::read(show);
        const auto newId=afterNew.interfaceState["items"][1]["id"].toString();
        const auto newRows=live::playbackRows(afterNew.interfaceState,newId);
        check(newRows.size()==1&&live::playbackChannelId(afterNew.interfaceState,newRows.front())==otherBass&&
              live::sameShowValue(afterNew.interfaceState["channels"],unsaved.interfaceState["channels"])&&
              live::sameShowValue(afterNew.interfaceState["items"][0],unsaved.interfaceState["items"][0]),
              "#508 New Item uses assigned channel and keeps other Item and Show channels");
        stems->liveDestination.setSelectedId(3,juce::sendNotificationSync);
        stems->updateItem.setSelectedId(stems->updateIds.indexOf(plannedItem)+1,juce::sendNotificationSync);
        check(stems->transferTiming.getToggleState(),"#508 first assigned fill defaults Timing / Length on");
        chooseChannel(first,bass);
        renderAssigned();
        auto afterFill=LiveDocument::read(show);
        auto& filled=afterFill.interfaceState;
        const auto fill=live::playbackRows(filled,plannedItem);
        check(fill.size()==1&&live::playbackChannelId(filled,fill.front())==bass&&
              live::sameShowValue(filled["setlists"],afterNew.interfaceState["setlists"]),
              "#508 assigned first fill keeps Item identity and Setlist");
        live::put(live::map(live::require(filled,"items",plannedItem),"playbackGroupGains"),first,-4.);
        auto oldExport=fill.front();
        live::put(oldExport,"gain",-7.);
        const auto manual=fill.front()["file"].toString();
        const auto manualSlot=live::addPlaybackStemChannel(filled,first,"Manual mix");
        live::bindPlaybackSource(filled,plannedItem,manualSlot,manual,false);
        // Keep the manual binding and move the old marked export to a third lane.
        const auto movedSlot=live::addPlaybackStemChannel(filled,first,"Moved stem");
        live::movePlaybackLane(filled,plannedItem,{},movedSlot);
        auto emptyBass=live::channelItemTrack(filled,plannedItem,bass);
        live::put(emptyBass,"playbackGain",-9.);
        afterFill.write(show);
        const auto beforeReplacement=mrs::sha256_file(live::mediaFsPath(show));
        const live::StudioPlaybackAssignment collision{first,{{twoIds[0],manualSlot}}};
        const live::StudioPlaybackAssignment missing{first,{{twoIds[0],bass},{twoIds[1],drums}}};
        const auto incomplete=temp.root.getChildFile("incomplete-assigned");
        const std::vector<float> silence(2*96000,0.f);
        check(mrs::audio::export_stem_wavs24(live::mediaFsPath(incomplete),48000,96000,1,
            [&](const mrs::audio::OfflineStemRenderCallbacks& sink){
                sink.write_stem(0,silence);
                return mrs::audio::OfflineRenderResult{true,96000,0.f};
            }).completed,"#508 create distinct WAV for rollback");
        const auto mediaDirectory=show.getParentDirectory().getChildFile("Media");
        const auto mediaBefore=mediaDirectory.findChildFiles(juce::File::findFiles,true,"*.wav");
        {
            live::StudioShowExportTarget destination(show);
            rejected=false;
            try{(void)destination.publishUpdate(twoTracks,0,96000,plannedItem,stems->selectedTracks(),
                stemFile.getParentDirectory(),{},false,false,false,&collision);}
            catch(const std::exception&){rejected=true;}
            check(rejected,"#508 manual WAV destination is protected");
            rejected=false;
            try{(void)destination.publishUpdate(twoTracks,0,96000,plannedItem,twoIds,incomplete,
                {},false,false,false,&missing);}
            catch(const std::exception&){rejected=true;}
            const auto mediaAfter=mediaDirectory.findChildFiles(juce::File::findFiles,true,"*.wav");
            check(rejected&&mrs::sha256_file(live::mediaFsPath(show))==beforeReplacement&&mediaBefore==mediaAfter,
                  "#508 failed assigned replacement leaves previous Show and Media intact");
        }
        auto renamed=*d.project();
        renamed.tracks.front().id=mrs::Id{"recreated-studio-source"};
        renamed.tracks.front().name="Recreated Studio source";
        const std::vector<mrs::Id> renamedIds{renamed.tracks.front().id};
        const live::StudioPlaybackAssignment backToBass{first,{{renamedIds.front(),bass}}};
        {
            live::StudioShowExportTarget destination(show);
            check(destination.publishUpdate(renamed,0,96000,plannedItem,renamedIds,stemFile.getParentDirectory(),
                {},false,false,false,&backToBass).has_value(),"#508 replacement after Studio track recreation");
        }
        const auto replaced=LiveDocument::read(show);
        const auto& saved=replaced.interfaceState;
        const auto replacementRows=live::playbackRows(saved,plannedItem);
        const auto bassRow=live::playbackStem(saved,plannedItem,live::playbackStemForChannel(saved,plannedItem,bass));
        check(replacementRows.size()==2&&!live::playbackChannelHasSource(saved,plannedItem,movedSlot)&&
              bassRow["gain"]==juce::var(-9.)&&bassRow["exportedStemId"].toString()=="recreated-studio-source"&&
              live::channelItemTrack(saved,plannedItem,movedSlot)["playbackGain"]==juce::var(-7.)&&
              live::itemPlaybackGain(saved,plannedItem,first)==-4.&&juce::File(manual).existsAsFile(),
              "#508 replacement removes the moved export and retains manual audio and channel levels after reopening");
    }
    // Keep regression fixtures for the pre-assignment publisher. The dialog
    // requires an explicit destination and cannot enter that legacy path.
    stems->liveDestination.setSelectedId(1,juce::sendNotificationSync);
    stems->showFile=rollbackShow.getFullPathName();
    stems->folder.setText(stems->showFile,false);
    stems->name.setText("Direct Item",false);
    stems->transferSections.setToggleState(false,juce::dontSendNotification);
    stems->transferChords.setToggleState(false,juce::dontSendNotification);
    stems->refreshUpdateItems();stems->updateRange();
    check(!stems->start.isEnabled(),"#508 checkpoint 2 blocks legacy direct Multitrack export");
    stems->start.onClick();
    check(!stems->busy&&!d.app.export_active()&&mrs::sha256_file(live::mediaFsPath(rollbackShow))==rollbackDigest,
          "#508 programmatic Export cannot bypass assignment gate or render");
    {
        live::StudioShowExportTarget destination(rollbackShow);
        check(destination.publish(*d.project(),0,96000,"Direct Item",stems->selectedTracks(),
            stemFile.getParentDirectory(),false,false).has_value(),"legacy direct publisher fixture");
    }
    const auto directDoc=LiveDocument::read(rollbackShow);
    check(directDoc.interfaceState["items"].size()==1&&directDoc.interfaceState["setlists"][0]["entries"].size()==0,
          "direct dialog creates Browser Item only");
    const auto directId=directDoc.interfaceState["items"][0]["id"].toString();
    const auto publishedRows=live::playbackRows(directDoc.interfaceState,directId);
    check(publishedRows.size()==1&&live::playbackChannelId(directDoc.interfaceState,publishedRows.front())!=live::primaryPlaybackId(directDoc.interfaceState)&&
          live::find(directDoc.interfaceState,"channels",live::playbackChannelId(directDoc.interfaceState,publishedRows.front()))["name"].toString()==juce::String::fromUTF8(d.project()->tracks.front().name.c_str()),
          "#437 Missing named child is created for first exported stem");
    const auto directFile=juce::File(publishedRows[0]["file"].toString());
    const auto expectedName=live::mediaPathLabel(juce::String::fromUTF8(d.project()->tracks.front().name.c_str()),"Stem")+".wav";
    check(directFile.existsAsFile()&&directFile.getFileName()==expectedName&&
          directFile.getParentDirectory().getFileName()=="Direct Item","direct dialog publishes readable owned WAV");
    // Update through the actual Studio modal and renderer. Never infer
    // the target from a same-name Item or auto-select the first entry.
    stems->liveDestination.setSelectedId(3,juce::sendNotificationSync);
    check(stems->updateMode()&&stems->updateItem.getNumItems()==1&&!stems->start.isEnabled()&&
          stems->transferSections.isVisible()&&stems->transferChords.isVisible()&&
          !stems->transferSections.getToggleState()&&!stems->transferChords.getToggleState()&&
          stems->transferTiming.isVisible()&&!stems->transferTiming.getToggleState(),
          "#437 Update mode requires an explicit target; musical data and timing opt-in");
    stems->updateItem.setSelectedId(1,juce::sendNotificationSync);
    check(stems->selectedUpdateId()==directId&&!stems->start.isEnabled(),"#508 selected Item retains ID while direct Multitrack publication is gated");
    const auto previewDigest=stems->updateDigest;
    {
        auto externallyChanged=LiveDocument::read(rollbackShow);
        externallyChanged.title="Changed after Item selection";
        externallyChanged.write(rollbackShow);
        live::StudioShowExportTarget destination(rollbackShow);
        rejected=false;
        try{destination.requirePreviewDigest(previewDigest);}catch(const std::exception&){rejected=true;}
        check(rejected,"#437 stale Item selection rejected before render");
    }
    stems->refreshUpdateItems();stems->updateRange();
    check(!stems->start.isEnabled(),"#437 refreshed preview requires explicit selection");
    stems->updateItem.setSelectedId(1,juce::sendNotificationSync);
    stems->start.onClick();
    check(!stems->busy&&!d.app.export_active(),"#508 direct Update cannot start the old renderer path");
    {
        live::StudioShowExportTarget destination(rollbackShow);
        check(destination.publishUpdate(*d.project(),0,96000,directId,stems->selectedTracks(),
            stemFile.getParentDirectory()).has_value(),"legacy Update publisher fixture");
    }
    const auto updatedDirect=LiveDocument::read(rollbackShow);
    check(updatedDirect.interfaceState["items"].size()==1&&
          updatedDirect.interfaceState["items"][0]["id"].toString()==directId&&
          updatedDirect.interfaceState["setlists"][0]["entries"].size()==0&&
          live::playbackRows(updatedDirect.interfaceState,directId)[0]["file"]==directFile.getFullPathName()&&
          !stems->start.isEnabled(),"#437 publisher Update preserves Item identity and deduplicates identical WAV");
    stems->liveRenderMode.setSelectedId(2,juce::sendNotificationSync);
    check(stems->updateItem.getNumItems()==0&&!stems->start.isEnabled()&&!stems->trackViewport.isVisible(),
          "#438 Stereo Mix cannot update a multitrack Item");
    stems->liveDestination.setSelectedId(2,juce::sendNotificationSync);
    stems->folder.setText(temp.root.getFullPathName(),false);
    stems->name.setText("Stereo package",false);stems->updateRange();
    const auto renderLiveMix=[&]{
        check(stems->start.isEnabled(),"#438 Stereo Mix export enabled");
        stems->start.onClick();check(stems->busy,"#438 Stereo Mix worker started");
        const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(stems->busy&&std::chrono::steady_clock::now()<limit){
            stems->timerCallback();std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if(stems->busy||!stems->finished||d.app.export_active())
            throw std::runtime_error("#438 Stereo Mix failed: "+stems->detail.getText().toStdString());
    };
    renderLiveMix();
    const auto mixPackage=temp.root.getChildFile("Stereo package");
    const auto mixDoc=LiveDocument::read(mixPackage.getChildFile("Item.mrlive"));
    const auto mixRows=live::playbackRows(mixDoc.interfaceState,mixDoc.interfaceState["items"][0]["id"].toString());
    const auto mixIdentity=juce::String::fromUTF8(live::studioStereoMixId(*d.project()).value.c_str());
    check(mixRows.size()==1&&mixRows.front()["exportedStemId"].toString()==mixIdentity&&
          mixPackage.getChildFile("Stereo Mix.wav").existsAsFile(),"#438 Portable Stereo Mix uses stable identity and named WAV");
    stems->liveDestination.setSelectedId(1,juce::sendNotificationSync);
    stems->folder.setText(rollbackShow.getFullPathName(),false);
    stems->name.setText("Stereo Item",false);stems->updateRange();renderLiveMix();
    const auto directMixDoc=LiveDocument::read(rollbackShow);
    check(directMixDoc.interfaceState["items"].size()==2,"#438 Stereo Mix adds separate Browser Item");
    stems->liveDestination.setSelectedId(3,juce::sendNotificationSync);
    check(stems->updateItem.getNumItems()==1,"#438 Only compatible Stereo Mix target offered");
    stems->updateItem.setSelectedId(1,juce::sendNotificationSync);
    const auto directMixId=stems->selectedUpdateId();
    renderLiveMix();
    const auto updatedMix=LiveDocument::read(rollbackShow);
    check(updatedMix.interfaceState["items"].size()==2&&
          live::playbackRows(updatedMix.interfaceState,directMixId).size()==1&&
          live::playbackRows(updatedMix.interfaceState,directMixId).front()["exportedStemId"].toString()==mixIdentity,
          "#438 Stereo Mix update preserves stable Item and source identity");
    // #508: manually planned Items have no Playback sources or export identity.
    // Start with no Playback channels, as a newly created Show can be empty.
    LiveDocument planned;planned.ensureInterface();planned.managedMedia=true;
    const auto plannedStems=live::addItem(planned.interfaceState,"Planned stems");
    const auto plannedMix=live::addItem(planned.interfaceState,"Planned mix");
    live::put(live::require(planned.interfaceState,"items",plannedStems),"notes","Keep concert notes");
    live::insertEntry(planned.interfaceState,plannedStems);
    live::insertEntry(planned.interfaceState,plannedMix);
    const auto plannedFile=live::writeManagedShowCopy(planned,temp.root.getChildFile("Planned.mrlive"));
    const auto plannedBefore=LiveDocument::read(plannedFile);
    const auto plannedDigest=mrs::sha256_file(live::mediaFsPath(plannedFile));
    {
        live::StudioShowExportTarget destination(plannedFile);
        rejected=false;
        try{(void)destination.publishUpdate(*d.project(),0,96000,plannedStems,
            stems->selectedTracks(),stemFile.getParentDirectory());}
        catch(const std::exception&){rejected=true;}
        check(rejected&&mrs::sha256_file(live::mediaFsPath(plannedFile))==plannedDigest,
              "#508 first fill requires explicit timing when the placeholder grid differs");
    }
    {
        live::StudioShowExportTarget destination(plannedFile);
        rejected=false;
        try{(void)destination.publishUpdate(twoTracks,0,96000,plannedStems,twoIds,
            stemFile.getParentDirectory(),{},false,false,true);}
        catch(const std::exception&){rejected=true;}
        check(rejected&&mrs::sha256_file(live::mediaFsPath(plannedFile))==plannedDigest&&
              plannedFile.getParentDirectory().getChildFile("Media").findChildFiles(juce::File::findFiles,true,"*.wav").isEmpty(),
              "#508 failed first fill rolls back media and Show");
    }
    stems->showFile=plannedFile.getFullPathName();
    stems->folder.setText(stems->showFile,false);
    stems->refreshUpdateItems();stems->updateRange();
    check(stems->stereoMixMode()&&stems->updateItem.getNumItems()==2&&
          stems->emptyUpdateIds.contains(plannedStems)&&stems->emptyUpdateIds.contains(plannedMix),
          "#508 empty Items available for Stereo Mix");
    stems->liveRenderMode.setSelectedId(1,juce::sendNotificationSync);
    check(stems->updateItem.getNumItems()==2&&!stems->start.isEnabled(),
          "#508 empty Items available for Multitrack without implicit selection");
    const auto choosePlanned=[&](const juce::String& id){
        const auto index=stems->updateIds.indexOf(id);
        check(index>=0,"#508 planned target available");
        stems->updateItem.setSelectedId(index+1,juce::sendNotificationSync);
        check(stems->selectedUpdateId()==id&&stems->start.isEnabled()==stems->stereoMixMode(),"#508 explicit target selection; Multitrack requires a channel map");
    };
    choosePlanned(plannedStems);
    check(stems->transferTiming.getToggleState()&&!stems->transferSections.getToggleState()&&
          !stems->transferChords.getToggleState(),"#508 first fill timing defaults on, other musical data remains opt-in");
    {
        live::StudioShowExportTarget destination(plannedFile);
        check(destination.publishUpdate(*d.project(),0,96000,plannedStems,stems->selectedTracks(),
            stemFile.getParentDirectory(),{},false,false,stems->transferTiming.getToggleState()).has_value(),
            "#508 legacy first/repeated fill publisher remains covered");
    }
    stems->refreshUpdateItems();
    const auto filledStems=LiveDocument::read(plannedFile);
    const auto filledRows=live::playbackRows(filledStems.interfaceState,plannedStems);
    check(filledStems.interfaceState["items"].size()==2&&filledRows.size()==1&&
          filledRows.front()["exportedStemId"].toString()==juce::String::fromUTF8(stems->selectedTracks().front().value.c_str())&&
          juce::File(filledRows.front()["file"].toString()).existsAsFile()&&
          live::primaryPlaybackId(filledStems.interfaceState).isNotEmpty()&&
          live::find(filledStems.interfaceState,"items",plannedStems)["notes"].toString()=="Keep concert notes"&&
          live::sameShowValue(filledStems.interfaceState["setlists"],plannedBefore.interfaceState["setlists"]),
          "#508 first Multitrack fill creates only needed channels and preserves Item/Setlist");
    choosePlanned(plannedStems);
    check(!stems->transferTiming.getToggleState(),"#508 ordinary update does not inherit empty-target timing default");
    {
        live::StudioShowExportTarget destination(plannedFile);
        check(destination.publishUpdate(*d.project(),0,96000,plannedStems,stems->selectedTracks(),
            stemFile.getParentDirectory(),{},false,false,stems->transferTiming.getToggleState()).has_value(),
            "#508 legacy first/repeated fill publisher remains covered");
    }
    stems->refreshUpdateItems();
    const auto repeatedStems=LiveDocument::read(plannedFile);
    check(repeatedStems.interfaceState["items"].size()==2&&
          live::playbackRows(repeatedStems.interfaceState,plannedStems).size()==1&&
          live::playbackRows(repeatedStems.interfaceState,plannedStems).front()["file"]==filledRows.front()["file"],
          "#508 repeated Multitrack update preserves target and deduplicates WAV");
    stems->liveRenderMode.setSelectedId(2,juce::sendNotificationSync);
    check(stems->updateItem.getNumItems()==1&&!stems->updateIds.contains(plannedStems),
          "#508 populated Multitrack Item not offered in Stereo Mix mode");
    choosePlanned(plannedMix);
    check(stems->transferTiming.getToggleState(),"#508 first Stereo Mix fill defaults timing on");
    renderLiveMix();
    const auto filledMix=LiveDocument::read(plannedFile);
    check(filledMix.interfaceState["items"].size()==2&&
          live::playbackRows(filledMix.interfaceState,plannedMix).size()==1&&
          live::playbackRows(filledMix.interfaceState,plannedMix).front()["exportedStemId"].toString()==mixIdentity&&
          live::sameShowValue(filledMix.interfaceState["setlists"],plannedBefore.interfaceState["setlists"]),
          "#508 first Stereo Mix fill preserves planned Item and Setlist");
    choosePlanned(plannedMix);
    check(!stems->transferTiming.getToggleState(),"#508 repeated Stereo Mix update keeps timing opt-in");
    renderLiveMix();
    auto withManual=LiveDocument::read(plannedFile);
    check(withManual.interfaceState["items"].size()==2&&
          live::playbackRows(withManual.interfaceState,plannedMix).size()==1&&
          live::playbackRows(withManual.interfaceState,plannedMix).front()["exportedStemId"].toString()==mixIdentity,
          "#508 repeated Stereo Mix update preserves identity");
    auto& manualState=withManual.interfaceState;
    const auto manualId=live::addItem(manualState,"Manually imported WAV");
    const auto sourceItem=live::find(manualState,"items",plannedStems);
    for(const auto* key:{"tempo","meter","duration","bars"})
        live::put(live::require(manualState,"items",manualId),key,sourceItem[key]);
    live::bindPlaybackSource(manualState,manualId,live::primaryPlaybackId(manualState),filledRows.front()["file"].toString(),false);
    withManual.write(plannedFile);
    const auto manualDigest=mrs::sha256_file(live::mediaFsPath(plannedFile));
    stems->refreshUpdateItems();stems->updateRange();
    check(stems->updateItem.getNumItems()==1&&stems->updateIds.contains(plannedMix)&&
          !stems->updateIds.contains(manualId),"#508 manual-only WAV not offered for Stereo Mix");
    stems->liveRenderMode.setSelectedId(1,juce::sendNotificationSync);
    check(stems->updateItem.getNumItems()==1&&stems->updateIds.contains(plannedStems)&&
          !stems->updateIds.contains(manualId),"#508 manual-only WAV and Stereo Mix excluded for Multitrack");
    {
        live::StudioShowExportTarget destination(plannedFile);
        rejected=false;
        try{(void)destination.publishUpdate(*d.project(),0,96000,manualId,
            stems->selectedTracks(),stemFile.getParentDirectory(),{},false,false,true);}
        catch(const std::exception&){rejected=true;}
        check(rejected&&mrs::sha256_file(live::mediaFsPath(plannedFile))==manualDigest,
              "#508 publisher rejects manual-only audio without changing Show");
    }
    check(d.app.services().projects->state().project==before.project,"stem export preserves project");
    d.exportWindow->closeButtonPressed();
}
}

// Keep Win32 caption macros out of all JUCE headers and GUI implementation.
#include "GraphiteWindow.h"
void ui::Desktop::showExportAudio(bool forLive){
    if(standaloneLive||homeVisible||liveDocument||app.workspace()==mrs::desktop::Workspace::live||app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing||busyGesture())return;
    if(exportWindow&&exportWindow->isVisible()){exportWindow->toFront(true);return;}
    exportWindow.reset();
    auto* content=new ExportAudioPanel(*this,forLive);
    exportWindow=std::make_unique<EditorWindow>(forLive?"Export to MR Live":"Export",content,false);
    exportWindow->setLookAndFeel(&theme);exportWindow->setResizable(true,false);exportWindow->setResizeLimits(forLive?700:520,forLive?700:530,1000,900);
    exportWindow->setOwner(*this);exportWindow->getProperties().set("mrs-hide-on-close",false);
    exportWindow->onClose=[content]{content->requestClose();};
    exportWindow->setVisible(true);applyGraphiteWindowCaption(*exportWindow);exportWindow->enterModalState(true,nullptr,false);
}

#ifdef MRS_VIDEO
namespace ui {
void videoSmoke(std::function<void(juce::String)> done){
    try{
        const auto root=juce::File::getCurrentWorkingDirectory();
        auto desktop=std::make_shared<Desktop>(true);
        auto& d=*desktop;
        d.app.disconnect();d.app.new_project();
        d.app.import_wav(std::filesystem::path(root.getChildFile("mix.wav").getFullPathName().toWideCharPointer()));
        d.app.add_marker("Start",mrs::ppq*5/2);
        d.app.add_marker("End",mrs::ppq*8);
        d.setWorkspace(mrs::desktop::Workspace::arrange);d.refresh(true);
        d.setSize(1280,800);d.addToDesktop(juce::ComponentPeer::windowIsTemporary);d.setVisible(true);
        auto& a=*d.arrangement;
        a.pixelsPerSecond=100.;
        a.filesDropped({root.getChildFile("test.mov").getFullPathName()},a.left,200);
        juce::Timer::callAfterDelay(1800,[desktop,done,root]{
            try{
                auto& view=*desktop;
                auto& lane=*view.arrangement->video;
                if(view.project()->video.empty() || !lane.window || !lane.window->isVisible())
                    throw std::runtime_error(("Video import: "+view.message).toStdString());
                if(!lane.window->screen.getImage().isValid())throw std::runtime_error("Player has no decoded frame");
                if(lane.thumbs.empty() || !lane.thumbs.begin()->second.isValid())throw std::runtime_error("Thumbnail missing");
                if(!lane.sound.getToggleState()||!lane.window->isAlwaysOnTop())throw std::runtime_error("Camera or floating player default");
                const auto shot=view.createComponentSnapshot(view.getLocalBounds());
                juce::FileOutputStream stream(root.getChildFile("video-ui.png"));
                juce::PNGImageFormat{}.writeImageToStream(shot,stream);
                const auto beforeCut=view.project()->video;
                auto adjacent=beforeCut;
                adjacent[0].length=48000;
                auto second=adjacent[0];
                second.start=48000;second.fps=30;
                second.source=root.getChildFile("next.mov").getFullPathName().toStdString();
                adjacent.push_back(second);
                view.app.set_video(adjacent);
                lane.timerCallback();
                const auto begin=juce::Time::getMillisecondCounterHiRes();
                VideoReader cold;
                cold.open(second.source);
                if(!cold.read(0,1280).isValid())throw std::runtime_error("Second decoder");
                root.getChildFile("switch.txt").replaceWithText("cold open + frame ms="+
                    juce::String(juce::Time::getMillisecondCounterHiRes()-begin,3));
                if(juce::JUCEApplication::getInstance()->getCommandLineParameters().contains("--video-switch")){
                    view.app.connect(mrs::audio::make_offline_device(),{0,48000,128,{}, {0,1}});
                    view.app.services().transport->set_loop(mrs::LoopRange{0,96000});
                    view.app.play();
                    struct Probe final : juce::Timer {
                        std::function<void()> tick;
                        void timerCallback() override{tick();}
                    };
                    auto probe=std::make_shared<Probe>();
                    struct Data {
                        uint64_t token{};
                        double boundary{},frame{},maxGap{},lastAdvance{};
                        float progress{};
                        bool restarted{},prepared{};
                    };
                    auto data=std::make_shared<Data>();
                    probe->tick=[desktop,data]{
                        auto& v=*desktop->arrangement->video;
                        const auto t=juce::Time::getMillisecondCounterHiRes();
                        const auto pos=desktop->visualSample();
                        if(pos<24000 || pos>72000)return;
                        if(v.warm && v.warm->ready.load())data->prepared=true;
                        if(!data->token)data->token=v.monitorToken;
                        if(data->token && v.monitorToken!=data->token)data->restarted=true;
                        if(pos>=48000 && !data->boundary)data->boundary=t;
                        if(!data->frame && v.previous.find("next.mov@")!=std::string::npos)data->frame=t;
                        const auto p=desktop->app.engine()->library_preview_state().progress;
                        if(p!=data->progress){
                            if(data->lastAdvance)data->maxGap=juce::jmax(data->maxGap,t-data->lastAdvance);
                            data->progress=p;data->lastAdvance=t;
                        }
                    };
                    probe->startTimer(2);
                    juce::Timer::callAfterDelay(1650,[desktop,probe,data,root,done]{
                        probe->stopTimer();
                        const auto m=desktop->app.engine()->metrics();
                        const auto info=juce::String(" display update ms=")+juce::String(data->frame-data->boundary,2)
                            +" prepared="+juce::String(int(data->prepared))+" camera restart="+juce::String(int(data->restarted))+" max observed progress interval ms="+juce::String(data->maxGap,2)
                            +" callbacks="+juce::String((juce::int64)m.callbacks)+" deadline misses="+juce::String((juce::int64)m.deadline_misses);
                        root.getChildFile("switch.txt").appendText(info);
                        desktop->app.seek(84000);
                        juce::Timer::callAfterDelay(600,[desktop,data,done,info]{
                            const auto state=desktop->app.engine()->state();
                            desktop->app.stop();desktop->app.disconnect();
                            done(data->token && data->prepared && !data->restarted && data->frame && data->boundary && data->progress>0 &&
                                state.loop && state.sample<48000?juce::String{}:info);
                        });
                    });
                    return;
                }
                view.app.set_video(beforeCut);
                lane.timerCallback();
                const auto event=[&](int x,int origin,int y=30,int mods=0){
                    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                        {float(lane.a.left+x),float(y)},juce::ModifierKeys::leftButtonModifier|mods,
                        1,0,0,0,0,&lane,&lane,juce::Time::getCurrentTime(),
                        {float(lane.a.left+origin),float(y)},juce::Time::getCurrentTime(),1,true);
                };
                view.knifeMode=true;view.snap=false;
                lane.mouseDown(event(200,200));lane.mouseUp(event(200,200));
                view.knifeMode=false;
                auto split=view.project()->video;
                if(split.size()!=2 || split[1].offset!=2*lane.rate() || split[0].length!=split[1].start)
                    throw std::runtime_error("Video Cut/offset failed");
                view.action(10);
                if(view.project()->video!=beforeCut)throw std::runtime_error("Video undo failed");
                view.action(11);
                if(view.project()->video!=split)throw std::runtime_error("Video redo failed");
                const auto wave=lane.waves.find(beforeCut.front().source);
                if(wave==lane.waves.end() || !wave->second || wave->second->size()!=6000 ||
                    wave->second->at(500)<.05f)throw std::runtime_error("Camera waveform unavailable");
                const auto slide=[&](int from,int to){
                    lane.mouseDown(event(from,from));lane.mouseDrag(event(to,from));lane.mouseUp(event(to,from));
                };
                const auto oldHeight=lane.laneHeight();
                auto bottom=event(120,120,oldHeight-2);
                lane.mouseDown(bottom);
                auto taller=bottom.withNewPosition(bottom.position.translated(0,30));
                lane.mouseDrag(taller);lane.mouseUp(taller);
                if(lane.laneHeight()!=oldHeight+30)throw std::runtime_error("Wave height drag");
                lane.mute.setToggleState(true,juce::dontSendNotification);lane.mute.onClick();
                lane.solo.setToggleState(true,juce::dontSendNotification);lane.solo.onClick();
                if(lane.mute.getToggleState() || !lane.solo.getToggleState())throw std::runtime_error("Camera Solo");
                lane.solo.setToggleState(false,juce::dontSendNotification);lane.solo.onClick();
                lane.mouseDown(event(100,100));lane.mouseUp(event(100,100));
                lane.mouseDown(event(300,300,30,juce::ModifierKeys::ctrlModifier));lane.mouseUp(event(300,300));
                slide(300,317);
                auto grouped=split;
                for(auto& region:grouped)region.start+=8160;
                if(view.project()->video!=grouped)throw std::runtime_error("Video group move");
                view.action(10);
                if(view.project()->video!=split)throw std::runtime_error("Video group undo");
                view.action(11);
                if(view.project()->video!=grouped)throw std::runtime_error("Video group redo");
                auto& timeline=lane.a;
                const auto audioBefore=view.project()->clips.front();
                const auto originalPoint=timeline.clipRect(audioBefore).getCentre();
                auto horizontal=[&](juce::Point<float> base,int dx){
                    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                        base.translated(float(dx),0),juce::ModifierKeys::leftButtonModifier,
                        1,0,0,0,0,&timeline,&timeline,juce::Time::getCurrentTime(),base,juce::Time::getCurrentTime(),1,true);
                };
                view.snap=view.snapEvents=true;
                timeline.mouseDown(horizontal(originalPoint,0));timeline.mouseDrag(horizontal(originalPoint,14));timeline.mouseUp(horizontal(originalPoint,14));
                if(view.project()->clips.front().start!=8160)throw std::runtime_error("Audio to off-grid video snap");
                view.action(10);
                const auto keys=view.app.add_instrument_track("Event snap");
                const auto midi=view.app.create_midi_clip(keys,4*mrs::ppq,mrs::ppq);
                view.refresh(true);
                auto midiClip=[&]{
                    const auto p=view.project();
                    for(const auto& clip:p->clips)if(clip.id==midi)return clip;
                    throw std::runtime_error("MIDI clip missing");
                };
                const auto midiPoint=timeline.clipRect(midiClip()).getCentre();
                timeline.mouseDown(horizontal(midiPoint,0));timeline.mouseDrag(horizontal(midiPoint,14));timeline.mouseUp(horizontal(midiPoint,14));
                const mrs::Timeline time(view.project()->time,view.project()->sample_rate);
                if(midiClip().midi->start!=time.to_ticks(grouped[1].start))throw std::runtime_error("MIDI to video event snap");
                view.action(10);view.action(10);view.action(10);
                lane.mouseDown(event(100,100));lane.mouseUp(event(100,100));
                lane.mouseDown(event(300,300,30,juce::ModifierKeys::ctrlModifier));lane.mouseUp(event(300,300));
                if(lane.selection.size()!=2)throw std::runtime_error("Video range selection");
                slide(300,287);
                if(view.project()->video!=split)throw std::runtime_error("Video to audio event snap");
                view.snap=view.snapEvents=false;
                lane.timerCallback();
                slide(201,221);
                auto edit=view.project()->video;
                if(edit[1].start!=105600 || edit[1].offset!=105600 || edit[1].length!=182400)
                    throw std::runtime_error("Left video trim");
                slide(221,201);
                if(view.project()->video!=split)throw std::runtime_error("Restore left trim");
                slide(599,559);
                if(view.project()->video[1].length!=172800)throw std::runtime_error("Right video trim");
                slide(559,599);
                if(view.project()->video!=split)throw std::runtime_error("Restore right trim");
                slide(310,327);
                if(view.project()->video[1].start!=104160 || view.project()->video[1].offset!=96000)
                    throw std::runtime_error("Free video move");
                view.snap=true;
                slide(327,312);
                if(view.project()->video!=split)throw std::runtime_error("Edge snap");
                slide(310,363);
                if(view.project()->video[1].start!=lane.a.snapSample(121440))throw std::runtime_error("Grid snap");
                const auto saved=view.project()->video;
                const auto destination=view.app.add_audio_track("Drop");
                view.refresh(true);
                auto& arrange=lane.a;
                const auto originalAudio=view.project()->clips.front();
                const auto origin=arrange.clipRect(originalAudio).getCentre();
                auto mouse=[&](juce::Point<float> pt){
                    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pt,
                        juce::ModifierKeys::leftButtonModifier,1,0,0,0,0,&arrange,&arrange,
                        juce::Time::getCurrentTime(),origin,juce::Time::getCurrentTime(),1,true);
                };
                view.snap=false;
                const auto dropPoint=origin.translated(3,128);
                arrange.mouseDown(mouse(origin));arrange.mouseDrag(mouse(dropPoint));arrange.mouseUp(mouse(dropPoint));
                if(view.project()->clips.front().track!=destination || view.project()->clips.front().start!=originalAudio.start)
                    throw std::runtime_error("Vertical audio placement "+std::to_string(view.project()->clips.front().start)+" "+view.message.toStdString());
                view.action(10);view.action(10);
                view.app.save_project(std::filesystem::path(root.getChildFile("Video/Video.mrsproject").getFullPathName().toWideCharPointer()));
                view.app.open_project(view.app.path());view.refresh(true);
                if(view.project()->video!=saved)throw std::runtime_error("Video save/open");
                view.app.set_video(beforeCut);
                lane.timerCallback();
                VideoReader reader,rot180,rot90;
                reader.open(root.getChildFile("test.mov").getFullPathName().toStdString());
                rot180.open(root.getChildFile("rot180.mov").getFullPathName().toStdString());
                rot90.open(root.getChildFile("rot90.mov").getFullPathName().toStdString());
                const auto normal=reader.read(0,128);
                const auto upside=rot180.read(0,128);
                const auto portrait=rot90.read(0,128);
                if(upside.getWidth()!=normal.getWidth()||upside.getHeight()!=normal.getHeight()||
                   upside.getPixelAt(7,11)!=normal.getPixelAt(normal.getWidth()-8,normal.getHeight()-12)||
                   portrait.getWidth()!=normal.getHeight()||portrait.getHeight()!=normal.getWidth()||
                   portrait.getPixelAt(7,11)!=normal.getPixelAt(normal.getWidth()-12,7))
                    throw std::runtime_error("Display matrix rotation failed");
                auto exportFile=[&](juce::File file,bool camera=false,bool abort=false){
                    view.action(Desktop::exportAudioAction);
                    auto* exportPanel=view.exportWindow?dynamic_cast<ExportAudioPanel*>(view.exportWindow->getContentComponent()):nullptr;
                    if(!exportPanel || !exportPanel->videoTab.isEnabled())throw std::runtime_error("Missing video export tab");
                    exportPanel->videoTab.onClick();
                    const auto wait=[&]{
                        for(int i=0;i<2000 && (exportPanel->busy||exportPanel->probe.valid());++i){
                            juce::Thread::sleep(5);exportPanel->timerCallback();
                        }
                    };
                    wait();
                    exportPanel->container.setSelectedId(file.hasFileExtension("mp4")?2:1,juce::dontSendNotification);
                    exportPanel->streams.setSelectedId(camera?2:1,juce::dontSendNotification);
                    exportPanel->folder.setText(root.getFullPathName(),false);
                    exportPanel->name.setText(file.getFileNameWithoutExtension(),false);exportPanel->updateRange();
                    if(!exportPanel->start.isEnabled() || exportPanel->range.getSelectedId()!=2 || !exportPanel->video ||
                       exportPanel->video->interval.start!=48000 || exportPanel->video->interval.end!=192000)
                        throw std::runtime_error(("Video range: "+exportPanel->detail.getText()).toStdString());
                    if(abort){
                        juce::FileOutputStream stream(root.getChildFile("export-ui.png"));
                        juce::PNGImageFormat{}.writeImageToStream(exportPanel->createComponentSnapshot(exportPanel->getLocalBounds()),stream);
                    }
                    exportPanel->start.onClick();
                    if(abort)exportPanel->cancel.onClick();
                    wait();
                    if(exportPanel->busy || (abort?(file.exists()||exportPanel->operation.getText()!="Export cancelled"):
                       (!exportPanel->finished||!exportPanel->reveal.isVisible()||exportPanel->output!=file)))
                        throw std::runtime_error(("Video export: "+exportPanel->operation.getText()+" "+exportPanel->detail.getText()).toStdString());
                    exportPanel->requestClose();
                };
                exportFile(root.getChildFile("cancel.mov"),true,true);
                for(const auto* name:{"render.mov","render.mp4"}){
                    auto file=root.getChildFile(name);
                    exportFile(file,true);
                    if(file.getSize()==0)throw std::runtime_error(("Export: "+view.message).toStdString());
                }
                exportFile(root.getChildFile("render-mix.mov"));
                if(root.getChildFile("render-mix.mov").getSize()==0)throw std::runtime_error("Mix-only export failed");
                const auto original=view.project()->video;
                auto rotated=original;rotated.front().source=root.getChildFile("rot180.mov").getFullPathName().toStdString();
                view.app.set_video(rotated);
                exportFile(root.getChildFile("render-rot.mov"),true);
                if(root.getChildFile("render-rot.mov").getSize()==0)throw std::runtime_error(("Rotated export: "+view.message).toStdString());
                view.app.set_video(original);
#ifdef MRS_HAS_ASIO
                if(juce::JUCEApplication::getInstance()->getCommandLineParameters().contains("--video-asio")){
                    auto device=mrs::audio::make_asio_device();
                    const auto devices=device->enumerate();
                    const auto it=std::find_if(devices.begin(),devices.end(),[](const auto& dev){
                        return juce::String(dev.name).containsIgnoreCase("Komplete Audio");
                    });
                    if(it==devices.end())throw std::runtime_error("Komplete Audio ASIO unavailable");
                    view.app.set_master_gain(0.f);
                    view.app.connect(std::move(device),{it->index,48000,128,{}, {0,1}});
                    view.app.services().transport->set_loop(mrs::LoopRange{0,96000});
                    view.app.play();
                    juce::Timer::callAfterDelay(1100,[desktop]{
                        desktop->run([&]{desktop->app.seek(72000);});
                    });
                    juce::Timer::callAfterDelay(5400,[desktop,done,root]{
                        try{
                            auto& app=desktop->app;
                            const auto s=app.device_status();
                            const auto state=app.engine()->state();
                            const auto m=app.engine()->metrics();
                            app.stop();app.disconnect();
                            const auto info=juce::String("rate=")+juce::String(s.sample_rate)+" frames="+juce::String(m.min_frames)+".."+juce::String(m.max_frames)
                                +" callbacks="+juce::String((juce::int64)m.callbacks)+" max_ns="+juce::String((juce::int64)m.max_callback_ns)
                                +" misses="+juce::String((juce::int64)m.deadline_misses)
                                +" xruns="+juce::String((juce::int64)(m.output_overflows+m.output_underflows+m.input_overflows+m.input_underflows))
                                +" position="+juce::String((juce::int64)state.sample);
                            root.getChildFile("asio.txt").replaceWithText(info);
                            done(s.sample_rate==48000 && m.min_frames==128 && m.max_frames==128 && m.callbacks>1000 &&
                                !m.output_overflows && !m.output_underflows && !m.input_overflows && !m.input_underflows &&
                                !m.deadline_misses && state.loop && state.sample<96000 && state.playback==mrs::PlaybackState::playing?juce::String{}:info);
                        }catch(const std::exception& e){done(juce::String::fromUTF8(e.what()));}
                    });
                    return;
                }
#endif
                auto trimmed=original;trimmed.front().start=48000;trimmed.front().offset=24000;trimmed.front().length=96000;
                view.app.set_video(trimmed);lane.extractAudio(0);
                juce::Timer::callAfterDelay(1800,[desktop,done]{
                    try{
                        auto& view=*desktop;
                        const auto& p=*view.project();
                        if(view.app.wav_import_status().busy||!p.video.front().camera_detached||p.clips.size()!=2||
                           p.clips.back().start!=48000||p.clips.back().source_offset!=24000||p.clips.back().length!=96000)
                            throw std::runtime_error(("Camera extraction: "+juce::String(view.app.wav_import_status().message)).toStdString());
                        done({});
                    }catch(const std::exception& e){done(juce::String::fromUTF8(e.what()));}
                });
            }catch(const std::exception& e){done(juce::String::fromUTF8(e.what()));}
        });
    }catch(const std::exception& e){done(juce::String::fromUTF8(e.what()));}
}
}
#endif
