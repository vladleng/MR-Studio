#include "LibraryBrowserView.h"
#include "Desktop.h"
#ifdef MRS_VIDEO
namespace ui { void videoSmoke(std::function<void(juce::String)>); }
#endif
namespace ui { void abjAutomationSmoke(const juce::File&); void clipAutomationSmoke(); void tempo83Smoke(); void clipCopySmoke(); void clipRangeSmoke(); void noteGridSmoke(); void exportAudioSmoke(); void chordTrackSmoke(); void musicalContextSmoke(bool checkArrangeGeometry); }
#if defined(MRS_DRUM_MAP_UI)
#include "DrumMapEditor.h"
namespace ui { void drumGridSmoke(); void articulationSmoke(); }
#endif
#if defined(MRS_TRANSCRIPTION_UI)
#include "TranscriptionView.h"
#endif
#include "Gallery.h"
#include "BindingCheck.h"
#include "ReverbKit.h"
#include "ShellChrome.h"
#include "AssetDesign.h"
#include "GraphiteWindow.h"
#include "J1Smoke.h"
#include "ReverbBrowser.h"
#include "ToneBrowser.h"
#include "RigPanel.h"
#include "SeparationModelsView.h"
#include "SeparationView.h"
#include <mrs/version.hpp> // Shared application/package version (compact note editor update).
#include <mrs/diagnostics.hpp>
#include <stdexcept>
namespace {
class Window final : public juce::DocumentWindow {
public:
    explicit Window(bool kitPilot=false,bool fixture=false,bool shell=false,bool assets=false,juce::String trackLayoutPath={}):DocumentWindow("Moon River Studio "+juce::String(mrs::desktop::application_version.data())+" MIDI — JUCE J3",juce::Colour(ui::surface),allButtons) {
        setUsingNativeTitleBar(true);setContentOwned(new ui::Desktop(fixture),true);
        setResizable(true,false);setResizeLimits(1200,700,3840,2160);centreWithSize(1400,850);auto* desktop=dynamic_cast<ui::Desktop*>(getContentComponent());
        if(desktop){desktop->reverbKitPilot=kitPilot;desktop->setShellDesign(shell);}
        if(shell)setName("MR Studio / UDS Shell P1");
        if(desktop&&assets){desktop->setAssetDesign(true);setName("MR Studio");}
        if(desktop&&trackLayoutPath.isNotEmpty()){
            juce::String error;
            const auto path=juce::File::getCurrentWorkingDirectory().getChildFile(trackLayoutPath);
            if(!desktop->enableTrackHeaderLayout(path,error))
                juce::Logger::writeToLog("MR Design Lab layout rejected; legacy Track Header retained: "+error);
            else setName("MR Studio / Track Header JSON v1 preview");
        }
        const auto state=desktop&&!fixture?desktop->view.windowState:juce::String{};
        // On Windows restoreWindowStateFromString("fs ...") calls ShowWindow itself.
        // Keep the native peer hidden from the compositor until its first layout is painted.
        const auto hwnd=static_cast<HWND>(getPeer()->getNativeHandle());
        auto library=state.startsWithIgnoreCase("fs ")?LoadLibraryW(L"dwmapi.dll"):nullptr;
        using Attribute=HRESULT(WINAPI *)(HWND,DWORD,LPCVOID,DWORD);
        const auto set=library?std::bit_cast<Attribute>(GetProcAddress(library,"DwmSetWindowAttribute")):nullptr;
        const BOOL enable=TRUE,disable=FALSE;
        constexpr DWORD cloak=13,transitionsForcedDisabled=3;
        if(set){
            set(hwnd,transitionsForcedDisabled,&enable,sizeof(enable));
            set(hwnd,cloak,&enable,sizeof(enable));
        }
        ui::applyGraphiteWindowCaption(*this);
        if(state.isNotEmpty())restoreWindowStateFromString(state);
        setVisible(true);
        if(set){
            UpdateWindow(hwnd);
            set(hwnd,cloak,&disable,sizeof(disable));
            set(hwnd,transitionsForcedDisabled,&disable,sizeof(disable));
        }
        if(library)FreeLibrary(library);
        if(fixture&&desktop&&kitPilot)ui::setupReverbKitPreview(*desktop);
    }
    ~Window() override {auto* desktop=dynamic_cast<ui::Desktop*>(getContentComponent());if(desktop){desktop->view.windowState=getWindowStateAsString();try{desktop->saveSettings();}catch(...){} }}
    void closeButtonPressed() override {
        auto* desktop=dynamic_cast<ui::Desktop*>(getContentComponent());
        if(desktop)desktop->confirmDiscard([this,desktop]{desktop->run([&]{desktop->view.windowState=getWindowStateAsString();desktop->saveSettings();juce::JUCEApplication::getInstance()->quit();});});else juce::JUCEApplication::getInstance()->quit();
    }
};
class Studio final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override {return "Moon River Studio JUCE";}
    const juce::String getApplicationVersion() override {return juce::String(mrs::desktop::application_version.data());}
    void initialise(const juce::String& args) override {
#ifdef MRS_VIDEO
        if(args.contains("--video-smoke")){
            ui::videoSmoke([this](juce::String error){
                juce::File::getCurrentWorkingDirectory().getChildFile("video-result.txt").replaceWithText(error.isEmpty()?"PASS":error);
                setApplicationReturnValue(error.isEmpty()?0:1);quit();
            });return;
        }
#endif
        if(args.contains("--export-audio-smoke")){try{ui::exportAudioSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("export-audio-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
#if defined(MRS_TRANSCRIPTION_UI)
        if(args.contains("--transcription-smoke")){try{const auto tokens=juce::StringArray::fromTokens(args,true);const auto at=tokens.indexOf("--transcription-smoke");if(at<0||at+1>=tokens.size())throw std::runtime_error("Missing native fake engine");ui::transcriptionSmoke(juce::File(tokens[at+1].unquoted()));setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("transcription-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
#endif
        if(args.contains("--separation-project-smoke")){try{ui::separationProjectSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("separation-project-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--separation-models-smoke")){try{ui::separationModelsSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("separation-models-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--abj-automation-smoke")){
            try{
                const auto tokens=juce::StringArray::fromTokens(args,true);
                const int at=tokens.indexOf("--abj-automation-smoke");
                if(at<0||at+1>=tokens.size())throw std::runtime_error("Missing ABJ fixture");
                ui::abjAutomationSmoke(juce::File(tokens[at+1].unquoted()));
                setApplicationReturnValue(0);
            }catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("abj-automation-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--piano-audition-smoke")){
            try{
                const auto tokens=juce::StringArray::fromTokens(args,true);
                const int at=tokens.indexOf("--piano-audition-smoke");
                ui::pianoAuditionSmoke(at>=0&&at+1<tokens.size()?juce::File(tokens[at+1].unquoted()):juce::File());
                setApplicationReturnValue(0);
            }catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("piano-audition-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--piano214-smoke")){try{ui::pianoRoll214Smoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("piano214-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--channel213-smoke")){try{ui::channel213Smoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("channel213-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--compact-fader215-smoke")){try{ui::compactFader215Smoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("compact215-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--interface212-smoke")){try{ui::interface212Smoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("interface212-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--track-layout-smoke")){
            try{
                const auto tokens=juce::StringArray::fromTokens(args,true);
                const int at=tokens.indexOf("--track-layout-smoke");
                if(at<0||at+1>=tokens.size())throw std::runtime_error("missing Track Header layout path");
                juce::String error;
                const auto file=juce::File::getCurrentWorkingDirectory().getChildFile(tokens[at+1].unquoted());
                const auto loaded=ui::TrackHeaderLayout::readFile(file,error);
                if(!loaded)throw std::runtime_error(error.toStdString());
                using Type=ui::TrackHeaderLayout::Type;
                constexpr std::array<int,3> referenceProbe{60,110,166};
                for(const auto type:ui::TrackHeaderLayout::types){
                    if(!loaded->hasVariant(type))throw std::runtime_error("Bundled typed header missing");
                    for(const auto h:{38,60,83,84,110,123,124,166,358}){
                        const auto* gain=loaded->find(h,"gain",type);
                        if(!loaded->find(h,"name",type)||!gain)throw std::runtime_error("profile semantic controls missing");
                        for(const auto& el:loaded->profile(h,type).elements){
                            const auto role=el.id.fromFirstOccurrenceOf("-",false,false);
                            const auto rect=loaded->rectangle(h,244,el,role.toRawUTF8(),type);
                            if(rect.isEmpty()||rect.getBottom()>h||rect.getRight()>244)throw std::runtime_error("typed Track Header bounds out of range");
                        }
                    }
                    for(const auto probe:referenceProbe){
                        const auto& p=loaded->profile(probe,type);
                        for(const auto& el:p.elements){
                            const auto role=el.id.fromFirstOccurrenceOf("-",false,false);
                            if(loaded->rectangle(p.referenceHeight,244,el,role.toRawUTF8(),type)!=el.bounds)
                                throw std::runtime_error("Saved reference geometry changed");
                        }
                    }
                }
                juce::String invalidError;
                if(ui::TrackHeaderLayout::parse("{}",invalidError))throw std::runtime_error("invalid layout accepted");
                const auto original=file.loadFileAsString();
                auto legacy=juce::JSON::parse(original);
                legacy.getDynamicObject()->removeProperty("trackTypes");
                const auto old=ui::TrackHeaderLayout::parse(juce::JSON::toString(legacy),error);
                if(!old||old->hasVariant(Type::bus)||old->find(110,"name",Type::bus)!=old->find(110,"name"))
                    throw std::runtime_error("Legacy Audio profile fallback failed");
                ui::Desktop desktop(true);
                if(desktop.getMenuBarNames()[1]!="Options" || desktop.getMenuForIndex(1,{}).getNumItems()<4)
                    throw std::runtime_error("Options menu or Track Header actions missing");
                if(desktop.isTrackHeaderReloadEnabled()||!desktop.trackLayout())
                    throw std::runtime_error("Bundled layout/default Hot Reload state incorrect");
                for(const auto type:ui::TrackHeaderLayout::types)for(const auto probe:referenceProbe)
                    if(!desktop.trackLayout()->hasVariant(type)||
                        desktop.trackLayout()->profile(probe,type).referenceHeight!=loaded->profile(probe,type).referenceHeight)
                        throw std::runtime_error("Embedded layout differs from source type");
                juce::TemporaryFile fixture(".json");
                if(!fixture.getFile().replaceWithText(original)||!desktop.enableTrackHeaderLayout(fixture.getFile(),error))
                    throw std::runtime_error("Cannot activate exact source layout");
                desktop.action(711);
                if(!desktop.isTrackHeaderReloadEnabled())throw std::runtime_error("Hot Reload toggle failed");
                auto changed=juce::JSON::parse(original);
                auto elements=changed.getProperty("trackTypes",{}).getProperty("instrument",{}).getProperty("medium",{}).getProperty("elements",{});
                for(auto& el:*elements.getArray())if(el.getProperty("id",{}).toString()=="medium-gain-value")
                    el.getDynamicObject()->setProperty("visible",false);
                if(!fixture.getFile().replaceWithText(juce::JSON::toString(changed)))throw std::runtime_error("Write hot reload fixture");
                desktop.pollTrackHeaderLayout();desktop.pollTrackHeaderLayout();
                if(desktop.trackLayout()->find(110,"gain-value",Type::instrument)->visible)
                    throw std::runtime_error("Typed Hot Reload did not apply");
                if(!fixture.getFile().replaceWithText("{}"))throw std::runtime_error("Write invalid fixture");
                desktop.pollTrackHeaderLayout();desktop.pollTrackHeaderLayout();
                if(desktop.trackLayout()->find(110,"gain-value",Type::instrument)->visible)
                    throw std::runtime_error("Invalid Hot Reload changed last-good layout");
                if(!fixture.getFile().replaceWithText(original))throw std::runtime_error("Restore exact JSON");
                desktop.pollTrackHeaderLayout();desktop.pollTrackHeaderLayout();
                if(!desktop.trackLayout()->find(110,"gain-value",Type::instrument)->visible)
                    throw std::runtime_error("Exact JSON hot reload failed");
                desktop.clearTrackHeaderLayout();
                if(!desktop.trackLayout()||!desktop.trackLayout()->hasVariant(Type::instrument)||desktop.isTrackHeaderReloadEnabled())
                    throw std::runtime_error("Options restore bundled default failed");
                setApplicationReturnValue(0);
            }catch(const std::exception& e){
                juce::File::getCurrentWorkingDirectory().getChildFile("track-layout-smoke-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));
                setApplicationReturnValue(1);
            }
            quit();return;
        }
        if(args.contains("--uds-assets-smoke")){try{ui::assetDesignSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("assets-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--uds-assets-preview")){window=std::make_unique<Window>(false,true,true,true);return;}
        if(args.contains("--uds-shell-smoke")){try{ui::shellDesignSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("shell205-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--uds-shell-preview")){window=std::make_unique<Window>(false,true,true);return;}
        if(args.contains("--reverb-kit-smoke")){try{ui::reverbKitSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("pilot195-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--reverb-kit-preview")){window=std::make_unique<Window>(true,true);return;}
        if(args.contains("--control-binding-smoke")){try{ui::controlBindingSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("binding194-failure.txt").replaceWithText(e.what());setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--control-binding-preview")){gallery=ui::createBindingCheckWindow([this]{quit();});return;}
        // Explicit design-only entry: return before diagnostics, Desktop and audio setup.
        if(args.contains("--ui-gallery-smoke")){try{ui::gallerySmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("gallery193-entry-failure.txt").replaceWithText(e.what());setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--ui-gallery")){gallery=ui::createGalleryWindow([this]{quit();});return;}
        // Focused acceptance for the Project Home redesign: runs only the Home smoke
        // (no Live fixture, no audio), writes juce-home-*.png next to the executable.
        if(args.contains("--project-home-smoke")){try{ui::projectHomeSmoke();setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("project-home-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--ara-smoke")){juce::File::getCurrentWorkingDirectory().getChildFile("ara179-gui-failure.txt").deleteFile();try{const auto tokens=juce::StringArray::fromTokens(args,true);ui::araEditorSmoke(juce::File(tokens[tokens.indexOf("--ara-smoke")+1].unquoted()));setApplicationReturnValue(0);}catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("ara179-gui-failure.txt").replaceWithText(juce::String(e.what()));setApplicationReturnValue(1);}quit();return;}
        if(args.contains("--clip-fade-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("clip-fade-failure.txt");
            failure.deleteFile();
            try{ui::clipFadeSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--clip-stretch-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("stretch-gui-failure.txt");failure.deleteFile();
            try{ui::clipStretchSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--dawproject-preview-smoke")){
            const auto folder=juce::File::getCurrentWorkingDirectory();
            const auto failure=folder.getChildFile("dawproject-preview-failure.txt");
            failure.deleteFile();
            try{ui::dawprojectPreviewSmoke(folder.getChildFile("dawproject-preview.png"));setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--wav-drop-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("wav-drop-failure.txt");failure.deleteFile();
            try{ui::wavDrop263Smoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--mixer-pan-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("mixer-pan-failure.txt");failure.deleteFile();
            try{ui::mixerPanSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--track-rename-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("track-rename-failure.txt");failure.deleteFile();
            try{ui::trackRenameSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--clip-copy-smoke")||args.contains("--clip-range-smoke")){
            try{
                if(args.contains("--clip-range-smoke"))ui::clipRangeSmoke();
                else ui::clipCopySmoke();
                setApplicationReturnValue(0);
            }
            catch(const std::exception& e){
                juce::File::getCurrentWorkingDirectory().getChildFile(args.contains("--clip-range-smoke")?"clip-range-failure.txt":"clip-copy-failure.txt").replaceWithText(e.what());
                setApplicationReturnValue(1);
            }
            quit();return;
        }
        if(args.contains("--clip-automation-smoke")){
            try{ui::clipAutomationSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("clip-automation-failure.txt").replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--tempo-smoke")){
            try{ui::tempo83Smoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){
                juce::File::getCurrentWorkingDirectory().getChildFile("tempo-failure.txt").replaceWithText(e.what());
                setApplicationReturnValue(1);
            }
            quit();return;
        }
        if(args.contains("--chord-track-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("chord-track-failure.txt");
            failure.deleteFile();
            try {
                ui::chordTrackSmoke();
                ui::musicalContextSmoke(false);
                setApplicationReturnValue(0);
            } catch (const std::exception& e) {
                failure.replaceWithText(e.what());
                setApplicationReturnValue(1);
            }
            quit();return;
        }
        if(args.contains("--midi-groove-drop-smoke")){
            try{
                const auto tokens=juce::StringArray::fromTokens(args,true);
                const auto at=tokens.indexOf("--midi-groove-drop-smoke");
                ui::midiGrooveDropSmoke(juce::File(tokens[at+1].unquoted()));
                setApplicationReturnValue(0);
            }catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("midi-groove-drop-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--track-folders-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("folders266-failure.txt");failure.deleteFile();
            try{ui::trackFolderSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--note-grid-smoke")){
            try{
                ui::noteGridSmoke();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
                // The Studio candidate executes note_grid, not the broad j3
                // suite. Exercise the native Pitch dock in that same profile.
                ui::pitchEditorSmoke();
#endif
                setApplicationReturnValue(0);}
            catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("note-grid-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}
            quit();return;
        }
#if defined(MRS_DRUM_MAP_UI)
        if(args.contains("--articulation-smoke")){
            try{ui::articulationSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("articulation-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));setApplicationReturnValue(1);}
            quit();return;
        }
        if (args.contains("--drum-grid-smoke")) {
            try { ui::drumGridSmoke(); setApplicationReturnValue(0); }
            catch (const std::exception& e) { juce::File::getCurrentWorkingDirectory().getChildFile("drum-grid-failure.txt").replaceWithText(juce::String::fromUTF8(e.what())); setApplicationReturnValue(1); }
            quit(); return;
        }
        if (args.contains("--drum-map-editor-smoke")) {
            try { ui::drumMapEditorSmoke(); setApplicationReturnValue(0); }
            catch (const std::exception& e) {
                juce::File::getCurrentWorkingDirectory().getChildFile("drum-map-editor-failure.txt").replaceWithText(juce::String::fromUTF8(e.what()));
                setApplicationReturnValue(1);
            }
            quit(); return;
        }
#endif
        if(args.contains("--library-browser-smoke")){
            juce::File::getCurrentWorkingDirectory().getChildFile("library261-failure.txt").deleteFile();
            try{ui::libraryBrowserSmoke();setApplicationReturnValue(0);}
            catch(const std::exception& e){juce::File::getCurrentWorkingDirectory().getChildFile("library261-failure.txt").replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        if(args.contains("--live-entry-smoke")){
            const auto failure=juce::File::getCurrentWorkingDirectory().getChildFile("live-entry-failure.txt");failure.deleteFile();
            try{ui::projectHomeSmoke();const auto tokens=juce::StringArray::fromTokens(args,true);const int position=tokens.indexOf("--show-fixture");const auto fixture=position>=0&&position+1<tokens.size()?juce::File(tokens[position+1].unquoted()):juce::File();ui::liveInterfaceSmoke(fixture);
                juce::ChildProcess liveProcess;const auto liveExecutable=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("MR Live.exe");
                if(!liveExecutable.existsAsFile()||!liveProcess.start(juce::StringArray{liveExecutable.getFullPathName(),"--live-application-smoke","--show-fixture",fixture.getFullPathName()})||!liveProcess.waitForProcessToFinish(30000)||liveProcess.getExitCode()!=0)throw std::runtime_error("Dedicated MR Live application launch smoke failed");setApplicationReturnValue(0);}
            catch(const std::exception& e){failure.replaceWithText(e.what());setApplicationReturnValue(1);}
            quit();return;
        }
        const bool aiSmoke=args.contains("--rig-shell-smoke")||args.contains("--tone-library-smoke")||args.contains("--ai-permissions-smoke")||args.contains("--ai-assistant-smoke");
        const bool smoke=aiSmoke||(args.contains("--cab-editor-smoke")||args.contains("--native-editors-smoke"))||(args.contains("--reverb-browser-smoke")||args.contains("--reverb-editor-smoke"))||args.contains("--j3-smoke")||args.contains("--j1-smoke")||args.contains("--smoke-test")||args.contains("--plugin-smoke")||args.contains("--thu-diagnostic");
        if(!smoke||args.contains("--diagnostics-smoke")){
            const auto primary=args.contains("--diagnostics-smoke")?juce::File::getCurrentWorkingDirectory().getChildFile("diagnostics-gui-smoke"):
                juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio").getChildFile("Logs");
            // A read-only or policy-protected Documents folder must not disable diagnostics or
            // block project opening; fall back to the per-user application data directory.
            const auto fallback=juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("MR Studio").getChildFile("Logs");
            const auto helper=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("mrs_crash_reporter.exe");
            juce::File used;
            for(const auto& candidate:{primary,fallback}){
                diagnostics=std::make_unique<mrs::diagnostics::Session>(std::filesystem::path(candidate.getFullPathName().toWideCharPointer()),std::filesystem::path(helper.getFullPathName().toWideCharPointer()),mrs::desktop::application_version.data());
                if(diagnostics->available()){used=candidate;break;}
                diagnostics.reset();
            }
            diagnosticsFolder=used;
            mrs::diagnostics::event("application_initialise");
        }
        if((args.contains("--cab-editor-smoke")||args.contains("--native-editors-smoke")) || aiSmoke || (args.contains("--reverb-browser-smoke")||args.contains("--reverb-editor-smoke")) || args.contains("--thu-diagnostic") || args.contains("--j3-smoke") || args.contains("--smoke-test") || args.contains("--j1-smoke") || args.contains("--plugin-smoke")) {
            juce::File::getCurrentWorkingDirectory().getChildFile("juce-j2-failure.txt").deleteFile();
            try {
                if(args.contains("--rig-shell-smoke")){ui::rigShellSmoke();}
                else if(args.contains("--tone-library-smoke")){ui::toneLibrarySmoke();}
                else if(aiSmoke){ui::Desktop desktop(true);if(args.contains("--ai-assistant-smoke"))ui::aiAssistantSmoke(desktop);else ui::aiPermissionsSmoke(desktop);}
                else if(args.contains("--native-editors-smoke")){ui::nativeEditorSmoke();}
                else if(args.contains("--cab-editor-smoke")){ui::cabEditorSmoke();}
                else if((args.contains("--reverb-browser-smoke")||args.contains("--reverb-editor-smoke"))){if(args.contains("--reverb-editor-smoke"))ui::reverbEditorSmoke();else ui::reverbBrowserSmoke();}
                else if(args.contains("--thu-diagnostic")){auto tokens=juce::StringArray::fromTokens(args,true);int at=tokens.indexOf("--thu-diagnostic");ui::thuDiagnostic(juce::File(tokens[at+1].unquoted()));}
                else if(args.contains("--j1-smoke")){ui::Surface surface;ui::smoke(surface);}
                else if(args.contains("--plugin-smoke")){auto tokens=juce::StringArray::fromTokens(args,true);int at=tokens.indexOf("--plugin-smoke");ui::Desktop surface(true);ui::j2PluginSmoke(surface,juce::File(tokens[at+1].unquoted()));}
                else {ui::Desktop surface(true);auto tokens=juce::StringArray::fromTokens(args,true);int at=tokens.indexOf("--fixture");
                    ui::j2Smoke(surface,at>=0&&at+1<tokens.size()?juce::File(tokens[at+1].unquoted()):juce::File());if(args.contains("--j3-smoke")){ui::j3Smoke(surface);ui::midi4aSmoke(surface,at>=0&&at+1<tokens.size()?juce::File(tokens[at+1].unquoted()):juce::File());ui::midi4bSmoke(surface,at>=0&&at+1<tokens.size()?juce::File(tokens[at+1].unquoted()):juce::File());ui::midi4cSmoke(surface,at>=0&&at+1<tokens.size()?juce::File(tokens[at+1].unquoted()):juce::File());}auto image=surface.createComponentSnapshot(surface.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
                    for(const auto& clip:surface.project()->clips)if(clip.source=="mrs:demo-tone"){
                        auto r=surface.arrangement->clipRect(clip);int x=surface.arrangeArea.getX()+static_cast<int>(r.getX())+100;
                        int y=surface.arrangeArea.getY()+static_cast<int>(r.getY()+22+(r.getHeight()-22)/4);
                        if(image.getPixelAt(x,y)!=juce::Colour(0xff8ac3ff))throw std::runtime_error("visible waveform pixels at "+std::to_string(x)+","+std::to_string(y)+" color="+image.getPixelAt(x,y).toString().toStdString()+" clip="+clip.name+" arrangement bottom="+std::to_string(surface.arrangeArea.getBottom()));
                    }
                    auto file=juce::File::getCurrentWorkingDirectory().getChildFile("juce-j2-preview.png");auto stream=file.createOutputStream();if(stream){stream->setPosition(0);stream->truncate();}
                    if(!stream)throw std::runtime_error("snapshot stream");stream->setPosition(0);stream->truncate();
                    if(!juce::PNGImageFormat().writeImageToStream(image,*stream))throw std::runtime_error("snapshot export");}
                setApplicationReturnValue(0);
            }catch(const std::exception& e){const auto message=juce::String::fromUTF8(e.what());const auto folder=juce::File::getCurrentWorkingDirectory();folder.getChildFile("juce-j2-failure.txt").replaceWithText(message);
                // Later smoke invocations clear the shared file. Keep each failure
                // so a full CTest run cannot erase its earliest useful diagnostic.
                const auto scenario=aiSmoke?"ai":args.contains("--j3-smoke")?"j3":args.contains("--smoke-test")?"j2":"other";
                folder.getChildFile("juce-smoke-failure-"+juce::String(scenario)+"-"+juce::String(juce::Time::currentTimeMillis())+".txt").replaceWithText(message);setApplicationReturnValue(1);}
            quit();return;
        }
        // Explicit, session-scoped prototype: --track-layout "C:\\path\\mr-track-panel-layout-v1.json".
        // No browser/localStorage/network access, and no changes to project persistence.
        const auto tokens=juce::StringArray::fromTokens(args,true);
        const int layoutArg=tokens.indexOf("--track-layout");
        const auto layoutFile=layoutArg>=0&&layoutArg+1<tokens.size() ? tokens[layoutArg+1].unquoted() : juce::String();
        window=std::make_unique<Window>(args.contains("--reverb-kit"),false,args.contains("--uds-shell")||!args.contains("--legacy-ui"),!args.contains("--legacy-ui"),layoutFile);
        if(diagnostics){
            if(!diagnostics||!diagnostics->available()||!diagnostics->crash_capture_available()){const auto detail=juce::String(mrs::diagnostics::status())+"\nLogs: "+(diagnosticsFolder.getFullPathName().isNotEmpty()?diagnosticsFolder.getFullPathName():juce::String("(no writable folder)"));juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Diagnostics",detail,"OK",window->getContentComponent());}
            else if(const auto report=diagnostics->previous_report();!report.empty())juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Crash report available","A previous session ended unexpectedly. A local report is available.\nFile > Open diagnostics folder. Reports may contain project/plugin paths and private stack data. No automatic upload.","OK",window->getContentComponent(),juce::ModalCallbackFunction::create([report](int){if(!mrs::diagnostics::acknowledge_report(report))mrs::diagnostics::event("crash_notice_acknowledge_failed");}));
        }
    }
    void shutdown() override {mrs::diagnostics::event("application_shutdown_begin");gallery.reset();window.reset();mrs::diagnostics::event("application_shutdown_end");diagnostics.reset();}
private:
    std::unique_ptr<juce::DocumentWindow> gallery;
    std::unique_ptr<Window> window;
    std::unique_ptr<mrs::diagnostics::Session> diagnostics;
    juce::File diagnosticsFolder;
};
}
START_JUCE_APPLICATION(Studio)
