#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <mrs/device.hpp>
#include <array>
#include <cmath>
#include <map>
namespace ui {
inline juce::String deviceLayout(const mrs::audio::DeviceInfo& info) {
    juce::Array<juce::var> inputs,outputs;
    for(const auto& name:info.inputs)inputs.add(juce::String::fromUTF8(name.c_str()));
    for(const auto& name:info.outputs)outputs.add(juce::String::fromUTF8(name.c_str()));
    juce::Array<juce::var> layout;layout.add(inputs);layout.add(outputs);return juce::JSON::toString(layout,true);
}
struct ViewSettings {
    int exportFormat{1},exportRange{1}; // user preferences, not project state
    struct NativeEditorView {
        std::optional<juce::Point<int>> instrumentPosition;
        int band{1};bool options{},pinned{};juce::String search,folder;
        int rigTab{1},rigRole{1};bool rigFavorites{},rigFiles{};juce::String rigSearch,rigTag;
        bool operator==(const NativeEditorView&)const=default;
    };
    std::map<juce::String,NativeEditorView> nativeEditorViews;
    NativeEditorView& nativeEditor(const juce::String& id){
        if(!nativeEditorViews.contains(id)&&nativeEditorViews.size()>=256)nativeEditorViews.erase(nativeEditorViews.begin());
        return nativeEditorViews[id];
    }
    struct CabBrowserView {
        int role{1};juce::String search;std::array<juce::String,6> facets;
        bool favoritesOnly{},unavailable{};
        bool operator==(const CabBrowserView&)const=default;
    };
    std::map<juce::String,CabBrowserView> cabBrowserViews; // Per insert ID; UI preference, not DSP/project state.
    struct SectionTemplate{juce::String name;std::uint32_t color{};bool operator==(const SectionTemplate&)const=default;};
    std::vector<SectionTemplate> sectionTemplates;
    bool sidebar{true},snap{},controllersOpen{true},editorAttached{};
    int transcriptionCpuThreads{};
    int transcriptionBackend{1}; // Python only; legacy native selections migrate to 1
    bool transcriptionCompatibility{},transcriptionQuantize{};
    int transcriptionGrid{3},transcriptionStrength{100},transcriptionVelocity{100};
    int separationCpuThreads{}; // 0 Auto; user intent, not an affinity-capped count
    bool separationSmallChunk{}; // default chunk unless explicitly requested and supported
    juce::String preferencesPage{"Audio"};
    bool followTempo{};
    int timePitchWorkers{}; // 0 Auto; independent of device processing workers
    juce::String separationModel; // Stable catalogue ID; app preference, never project state
    bool noteClipColors{}, noteInstrumentColors{}; // Legacy/global standalone Live preference; Studio stores its mode per track.
    bool midiFollowPlayhead{},midiResumePlayback{true},midiQuantizeOpen{};
    juce::String lastMidiGroove;
    int midiGrooveParameters{3}; // Timing=1, Velocity=2, End Note=4.
    juce::String lastDrumGroove;
    int drumGrooveParameters{3};
    // Content dimensions of the shared Groove browser, independent of musical data.
    int midiGrooveWidth{600},midiGrooveHeight{420};
    bool midiShowSections{},midiShowChords{},midiVelocityOpen{},midiShowHarmonyGuide{}; // Studio UI preferences, not project data.
    int midiVelocityHeight{62}, midiControllerHeight{180};
    // Piano roll / drum grid snap grid: note value divisor, shape and swing
    // percentage. A view preference only; it never enters the project.
    int midiGridDivisor{16}, midiGridShape{}, midiGridSwing{}; bool midiGridSnap{true};
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    bool pitchSnapToSemitone{}; // MR Pitch note-drag preference; UI-only, never project audio state.
    bool pitchTimingSnap{true};
    struct PitchClipView {
        int editorMode{}; // 0 automatic, 1 MR Pitch, 2 audio trim
        bool viewportValid{};
        double pitchCentre{60.0};
        int xOffset{}; // relative to the focused clip, not absolute canvas origin
        bool operator==(const PitchClipView&)const=default;
    };
    struct PitchCorrectionView {
        int center{100},drift{};
        bool centerEnabled{true},driftEnabled{};
        bool operator==(const PitchCorrectionView&)const=default;
    };
    struct PitchEditorView {
        bool trackView{},midiVisible{},midiEntireTrack{};
        double beatWidth{72.0},rowHeight{20.0},blobHeight{100.0};
        bool overviewVisible{true};
        bool parametersVisible{true};
        bool liveAudition{};
        int pitchTargetMode{},pitchScaleRoot{},pitchScaleMode{};
        bool scaleWhiteKeys{};
        juce::String midiSource;
        juce::StringArray pinnedTracks,enabledTracks;
        std::map<juce::String,PitchClipView> clips;
        std::map<juce::String,PitchCorrectionView> trackCorrections;
        void rememberCorrection(const juce::String& track,PitchCorrectionView correction){
            if(!trackCorrections.contains(track)&&trackCorrections.size()>=256)
                trackCorrections.erase(trackCorrections.begin());
            trackCorrections.insert_or_assign(track,correction);
        }
        PitchClipView& clip(const juce::String& id){
            if(!clips.contains(id)&&clips.size()>=256)clips.erase(clips.begin());
            return clips[id];
        }
        bool operator==(const PitchEditorView&)const=default;
    };
    std::map<juce::String,PitchEditorView> pitchEditorViews;
    PitchEditorView& pitchEditor(const juce::String& id){
        if(!pitchEditorViews.contains(id)&&pitchEditorViews.size()>=32)pitchEditorViews.erase(pitchEditorViews.begin());
        return pitchEditorViews[id];
    }
#endif
    int browserWidth{260},trackHeight{128},mixerHeight{365},editorHeight{500};
    juce::StringArray fileBrowserBookmarks;
    bool channelInspector{};int channelInspectorWidth{288}; // UI-only dock for the selected channel.
    bool liveRestoreLastShow{true};
    juce::String lastLiveShow;
    juce::String liveExecutable; // explicit Studio launch preference; empty means desktop auto-discovery
    juce::String lastStudioOneShow; // Last validated .show import source; never part of project data.
    double liveUiZoom{}, liveMenuOpacity{.9}, liveWindowOpacity{1.};
    // Global timeline zoom is a view factor: it never enters the show document,
    // Undo or the saved settings, and resets when another show is opened.
    double liveTimelineZoom{1.};
    int liveMixerHeight{340}; // Independent MR Live dock height; MR Studio mixerHeight unchanged.
    int liveMixerFaderHeight{240}; // Shared bottom routing/balance/M-S/fader zone; never show/DSP state.
    double pixelsPerSecond{30};
    int musicalLanes{63}; // UI only: Markers, Sections, Chords, Tempo, Meter, Key.
    juce::String windowState,inputs,deviceChannels;
    juce::String cabRoot,cabManifest,toneLibrary,rigLibrary;juce::StringArray cabFavorites;
    juce::String reverbRoot;bool reverbQuadConfirmed{}; // global user library, never per-instance
    juce::String encode() const {
        auto* object=new juce::DynamicObject;
        object->setProperty("liveRestoreLastShow",liveRestoreLastShow);object->setProperty("lastLiveShow",lastLiveShow);
        object->setProperty("lastStudioOneShow",lastStudioOneShow);
        object->setProperty("liveExecutable",liveExecutable);
        object->setProperty("liveContextStyleVersion",1);object->setProperty("liveUiZoom",liveUiZoom);object->setProperty("liveMenuOpacity",liveMenuOpacity);object->setProperty("liveWindowOpacity",liveWindowOpacity);
        object->setProperty("liveMixerHeight",liveMixerHeight);
        object->setProperty("liveMixerFaderHeight",liveMixerFaderHeight);
        object->setProperty("version",1);object->setProperty("sidebar",sidebar);
        object->setProperty("exportFormat",exportFormat);object->setProperty("exportRange",exportRange);
        object->setProperty("musicalLanes",musicalLanes&31);
        object->setProperty("keyLaneVisible",(musicalLanes&32)!=0);
        juce::Array<juce::var> templates;for(const auto& item:sectionTemplates){auto* entry=new juce::DynamicObject;entry->setProperty("name",item.name);entry->setProperty("color",static_cast<int>(item.color));templates.add(juce::var(entry));}object->setProperty("sectionTemplates",templates);
        object->setProperty("snap",snap);object->setProperty("browserWidth",browserWidth);
        juce::Array<juce::var> bookmarks;
        for(const auto& folder:fileBrowserBookmarks)
            bookmarks.add(folder);
        object->setProperty("fileBrowserBookmarks",bookmarks);
        object->setProperty("noteClipColors",noteClipColors); object->setProperty("noteInstrumentColors",noteInstrumentColors);
        object->setProperty("midiFollowPlayhead",midiFollowPlayhead);
        object->setProperty("midiResumePlayback",midiResumePlayback);
        object->setProperty("midiQuantizeOpen",midiQuantizeOpen);
        object->setProperty("lastMidiGroove",lastMidiGroove);
        object->setProperty("midiGrooveParameters",midiGrooveParameters);
        object->setProperty("lastDrumGroove",lastDrumGroove);
        object->setProperty("drumGrooveParameters",drumGrooveParameters);
        object->setProperty("midiGrooveWidth",midiGrooveWidth);
        object->setProperty("midiGrooveHeight",midiGrooveHeight);
        object->setProperty("midiShowSections",midiShowSections);object->setProperty("midiShowChords",midiShowChords);object->setProperty("midiShowHarmonyGuide",midiShowHarmonyGuide);object->setProperty("midiVelocityOpen",midiVelocityOpen);
        object->setProperty("midiVelocityHeight",midiVelocityHeight); object->setProperty("midiControllerHeight",midiControllerHeight);
        object->setProperty("midiGridDivisor",midiGridDivisor); object->setProperty("midiGridShape",midiGridShape);
        object->setProperty("midiGridSwing",midiGridSwing); object->setProperty("midiGridSnap",midiGridSnap);
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        object->setProperty("pitchSnapToSemitone",pitchSnapToSemitone);
        object->setProperty("pitchTimingSnap",pitchTimingSnap);
        juce::Array<juce::var> pitchViews;
        for(const auto& [id,state]:pitchEditorViews){
            auto* entry=new juce::DynamicObject;entry->setProperty("id",id);
            entry->setProperty("trackView",state.trackView);entry->setProperty("midiVisible",state.midiVisible);
            entry->setProperty("midiEntireTrack",state.midiEntireTrack);entry->setProperty("midiSource",state.midiSource);
            entry->setProperty("beatWidth",state.beatWidth);entry->setProperty("rowHeight",state.rowHeight);
            entry->setProperty("blobHeight",state.blobHeight);entry->setProperty("overviewVisible",state.overviewVisible);
            entry->setProperty("parametersVisible",state.parametersVisible);
            entry->setProperty("liveAudition",state.liveAudition);
            entry->setProperty("pitchTargetMode",state.pitchTargetMode);
            entry->setProperty("pitchScaleRoot",state.pitchScaleRoot);
            entry->setProperty("pitchScaleMode",state.pitchScaleMode);
            entry->setProperty("scaleWhiteKeys",state.scaleWhiteKeys);
            juce::Array<juce::var> refs,edits,clips,corrections;
            for(const auto& track:state.pinnedTracks)refs.add(track);
            for(const auto& track:state.enabledTracks)edits.add(track);
            for(const auto& [clipId,view]:state.clips){
                auto* item=new juce::DynamicObject;item->setProperty("id",clipId);
                item->setProperty("editorMode",view.editorMode);item->setProperty("viewportValid",view.viewportValid);
                item->setProperty("pitchCentre",view.pitchCentre);item->setProperty("xOffset",view.xOffset);
                clips.add(juce::var(item));
            }
            entry->setProperty("pinnedTracks",refs);entry->setProperty("enabledTracks",edits);
            for(const auto& [track,correction]:state.trackCorrections){
                auto* item=new juce::DynamicObject;
                item->setProperty("track",track);
                item->setProperty("center",correction.center);item->setProperty("drift",correction.drift);
                item->setProperty("centerEnabled",correction.centerEnabled);
                item->setProperty("driftEnabled",correction.driftEnabled);
                corrections.add(juce::var(item));
            }
            entry->setProperty("trackCorrections",corrections);
            entry->setProperty("clips",clips);pitchViews.add(juce::var(entry));
        }
        object->setProperty("pitchEditorViews",pitchViews);
#endif
        object->setProperty("transcriptionCpuThreads",transcriptionCpuThreads);object->setProperty("transcriptionBackend",1);object->setProperty("transcriptionCompatibility",transcriptionCompatibility);
        object->setProperty("transcriptionQuantize",transcriptionQuantize);object->setProperty("transcriptionGrid",transcriptionGrid);object->setProperty("transcriptionStrength",transcriptionStrength);object->setProperty("transcriptionVelocity",transcriptionVelocity);
        object->setProperty("followTempo",followTempo);
        object->setProperty("timePitchWorkers",timePitchWorkers);
        object->setProperty("separationCpuThreads",separationCpuThreads);object->setProperty("separationModel",separationModel);
        object->setProperty("separationSmallChunk",separationSmallChunk);object->setProperty("preferencesPage",preferencesPage);
        object->setProperty("trackHeight",trackHeight);object->setProperty("pixelsPerSecond",pixelsPerSecond);
        object->setProperty("channelInspector",channelInspector);object->setProperty("channelInspectorWidth",channelInspectorWidth);
        object->setProperty("mixerHeight",mixerHeight);object->setProperty("editorHeight",editorHeight);object->setProperty("controllersOpen",controllersOpen);object->setProperty("editorAttached",editorAttached);
        object->setProperty("windowState",windowState);object->setProperty("inputs",inputs);
        object->setProperty("deviceChannels",deviceChannels);
        object->setProperty("rigLibrary",rigLibrary);object->setProperty("toneLibrary",toneLibrary);object->setProperty("cabManifest",cabManifest);object->setProperty("cabRoot",cabRoot);juce::Array<juce::var> favorites;for(const auto& f:cabFavorites)favorites.add(f);object->setProperty("cabFavorites",favorites);
        juce::Array<juce::var> cabViews;for(const auto& [id,state]:cabBrowserViews){auto* entry=new juce::DynamicObject;entry->setProperty("id",id);entry->setProperty("role",state.role);entry->setProperty("search",state.search);entry->setProperty("favoritesOnly",state.favoritesOnly);entry->setProperty("unavailable",state.unavailable);juce::Array<juce::var> filters;for(const auto& f:state.facets)filters.add(f);entry->setProperty("facets",filters);cabViews.add(juce::var(entry));}object->setProperty("cabBrowserViews",cabViews);
        object->setProperty("reverbRoot",reverbRoot);object->setProperty("reverbQuadConfirmed",reverbQuadConfirmed);
        juce::Array<juce::var> nativeViews;for(const auto& [id,state]:nativeEditorViews){auto* entry=new juce::DynamicObject;entry->setProperty("id",id);if(state.instrumentPosition){
            entry->setProperty("instrumentX",state.instrumentPosition->x);
            entry->setProperty("instrumentY",state.instrumentPosition->y);
        }
        entry->setProperty("band",state.band);entry->setProperty("options",state.options);entry->setProperty("pinned",state.pinned);entry->setProperty("rigTab",state.rigTab);entry->setProperty("rigRole",state.rigRole);entry->setProperty("rigFavorites",state.rigFavorites);entry->setProperty("rigFiles",state.rigFiles);entry->setProperty("rigSearch",state.rigSearch);entry->setProperty("rigTag",state.rigTag);entry->setProperty("search",state.search);entry->setProperty("folder",state.folder);nativeViews.add(juce::var(entry));}object->setProperty("nativeEditorViews",nativeViews);
        return juce::JSON::toString(juce::var(object));
    }
    static ViewSettings decode(const juce::String& bytes) {
        ViewSettings result;juce::var value;
        if(bytes.length()>32*1024*1024||juce::JSON::parse(bytes,value).failed()||!value.isObject()||static_cast<int>(value["version"])!=1)
            throw std::runtime_error("Invalid JUCE view settings");
        if(value["exportFormat"].isInt())result.exportFormat=juce::jlimit(1,2,static_cast<int>(value["exportFormat"]));
        if(value["exportRange"].isInt())result.exportRange=juce::jlimit(1,3,static_cast<int>(value["exportRange"]));
        if(value.hasProperty("liveRestoreLastShow")){if(!value["liveRestoreLastShow"].isBool())throw std::runtime_error("Invalid Live startup mode");result.liveRestoreLastShow=static_cast<bool>(value["liveRestoreLastShow"]);}
        if(value["transcriptionCpuThreads"].isInt()){const auto n=static_cast<int>(value["transcriptionCpuThreads"]);if(n>=0&&n<=32)result.transcriptionCpuThreads=n;}
        if(value["transcriptionCompatibility"].isBool())result.transcriptionCompatibility=static_cast<bool>(value["transcriptionCompatibility"]);
        if(value["transcriptionQuantize"].isBool())result.transcriptionQuantize=static_cast<bool>(value["transcriptionQuantize"]);
        for(const auto& key:{"transcriptionGrid","transcriptionStrength","transcriptionVelocity"})if(value[key].isInt()){const int n=static_cast<int>(value[key]);if(juce::String(key)=="transcriptionGrid"&&n>=1&&n<=6)result.transcriptionGrid=n;else if(juce::String(key)=="transcriptionStrength"&&n>=0&&n<=100)result.transcriptionStrength=n;else if(juce::String(key)=="transcriptionVelocity"&&n>=1&&n<=127)result.transcriptionVelocity=n;}
        if(value["followTempo"].isBool())result.followTempo=static_cast<bool>(value["followTempo"]);
        if(value["timePitchWorkers"].isInt()){const auto n=static_cast<int>(value["timePitchWorkers"]);if(n>=0&&n<=16)result.timePitchWorkers=n;}
        if(value["separationCpuThreads"].isInt()){
            const auto n=static_cast<int>(value["separationCpuThreads"]);
            if(n==0||n==1||n==2||n==4||n==8||n==16||n==32)result.separationCpuThreads=n;
        }
        if(value["separationSmallChunk"].isBool())result.separationSmallChunk=static_cast<bool>(value["separationSmallChunk"]);
        if(value["preferencesPage"].isString())result.preferencesPage=value["preferencesPage"].toString().substring(0,64);
        if(value["separationModel"].isString())result.separationModel=value["separationModel"].toString().substring(0,128);
        result.lastLiveShow=value["lastLiveShow"].toString().substring(0,32768);
        result.lastStudioOneShow=value["lastStudioOneShow"].toString().substring(0,32768);
        if(value["liveExecutable"].isString())result.liveExecutable=value["liveExecutable"].toString().substring(0,32768);
        if(value.hasProperty("liveMixerHeight")) {const auto h=value["liveMixerHeight"];
            if(!h.isInt() || static_cast<int>(h)<180 || static_cast<int>(h)>1600)
                throw std::runtime_error("Invalid Live mixer dock height");
            result.liveMixerHeight=static_cast<int>(h);
        }
        if(value.hasProperty("liveMixerFaderHeight")) {
            const auto h=value["liveMixerFaderHeight"];
            if(!h.isInt() || static_cast<int>(h)<184 || static_cast<int>(h)>1400)
                throw std::runtime_error("Invalid Live mixer fader zone height");
            result.liveMixerFaderHeight=static_cast<int>(h);
        }
        if(value.hasProperty("controllersOpen"))result.controllersOpen=static_cast<bool>(value["controllersOpen"]);if(value.hasProperty("editorAttached"))result.editorAttached=static_cast<bool>(value["editorAttached"]);
        if(value.hasProperty("noteClipColors")){if(!value["noteClipColors"].isBool())throw std::runtime_error("Invalid note color mode");result.noteClipColors=static_cast<bool>(value["noteClipColors"]);}
        if(value["noteInstrumentColors"].isBool())result.noteInstrumentColors=static_cast<bool>(value["noteInstrumentColors"]);
        if(value["midiFollowPlayhead"].isBool())result.midiFollowPlayhead=static_cast<bool>(value["midiFollowPlayhead"]);
        if(value["midiResumePlayback"].isBool())result.midiResumePlayback=static_cast<bool>(value["midiResumePlayback"]);
        if(value["midiQuantizeOpen"].isBool())result.midiQuantizeOpen=static_cast<bool>(value["midiQuantizeOpen"]);
        if(value["lastMidiGroove"].isString())result.lastMidiGroove=value["lastMidiGroove"].toString();
        if(value["midiGrooveParameters"].isInt()){
            const auto settings=static_cast<int>(value["midiGrooveParameters"]);
            if(settings>=0&&settings<=7)result.midiGrooveParameters=settings;
        }
        // A pre-category preference was shared; keep it available in both
        // editors until the next explicit choice. An explicitly empty value
        // must not fall back after a category-specific deletion.
        result.lastDrumGroove=value["lastDrumGroove"].isString()?value["lastDrumGroove"].toString():result.lastMidiGroove;
        result.drumGrooveParameters=result.midiGrooveParameters;
        if(value["drumGrooveParameters"].isInt()){
            const auto flags=static_cast<int>(value["drumGrooveParameters"]);
            if(flags>=0&&flags<=7)result.drumGrooveParameters=flags;
        }
        if(value["midiGrooveWidth"].isInt())result.midiGrooveWidth=juce::jlimit(540,1800,static_cast<int>(value["midiGrooveWidth"]));
        if(value["midiGrooveHeight"].isInt())result.midiGrooveHeight=juce::jlimit(360,1200,static_cast<int>(value["midiGrooveHeight"]));
        if(value["midiShowSections"].isBool())result.midiShowSections=static_cast<bool>(value["midiShowSections"]);
        if(value["midiVelocityOpen"].isBool())result.midiVelocityOpen=static_cast<bool>(value["midiVelocityOpen"]);
        if(value["midiShowChords"].isBool())result.midiShowChords=static_cast<bool>(value["midiShowChords"]);
        if(value["midiShowHarmonyGuide"].isBool())result.midiShowHarmonyGuide=static_cast<bool>(value["midiShowHarmonyGuide"]);
        if(value["midiVelocityHeight"].isInt())result.midiVelocityHeight=juce::jlimit(24,8192,static_cast<int>(value["midiVelocityHeight"]));
        if(value["midiControllerHeight"].isInt())result.midiControllerHeight=juce::jlimit(1,8192,static_cast<int>(value["midiControllerHeight"]));
        if(value["midiGridDivisor"].isInt())result.midiGridDivisor=juce::jlimit(1,64,static_cast<int>(value["midiGridDivisor"]));
        if(value["midiGridShape"].isInt())result.midiGridShape=juce::jlimit(0,4,static_cast<int>(value["midiGridShape"]));
        if(value["midiGridSwing"].isInt())result.midiGridSwing=juce::jlimit(0,100,static_cast<int>(value["midiGridSwing"]));
        if(value["midiGridSnap"].isBool())result.midiGridSnap=static_cast<bool>(value["midiGridSnap"]);
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        if(value["pitchSnapToSemitone"].isBool())result.pitchSnapToSemitone=static_cast<bool>(value["pitchSnapToSemitone"]);
        if(value["pitchTimingSnap"].isBool())result.pitchTimingSnap=static_cast<bool>(value["pitchTimingSnap"]);
        if(const auto* views=value["pitchEditorViews"].getArray())for(const auto& entry:*views){
            if(result.pitchEditorViews.size()>=32)break;
            const auto id=entry["id"].toString();
            if(!entry.isObject()||id.isEmpty()||id.length()>256)continue;
            PitchEditorView state;state.trackView=static_cast<bool>(entry["trackView"]);
            state.midiVisible=static_cast<bool>(entry["midiVisible"]);state.midiEntireTrack=static_cast<bool>(entry["midiEntireTrack"]);
            state.midiSource=entry["midiSource"].toString().substring(0,256);
            const auto number=[&](const char* key,double low,double high,double fallback){
                const auto v=entry[key];if(!v.isDouble()&&!v.isInt())return fallback;
                const auto n=static_cast<double>(v);return std::isfinite(n)?juce::jlimit(low,high,n):fallback;
            };
            state.beatWidth=number("beatWidth",.01,240.0,72.0);state.rowHeight=number("rowHeight",1.0,36.0,20.0);
            state.blobHeight=number("blobHeight",25.0,200.0,100.0);
            if(entry["liveAudition"].isBool())state.liveAudition=static_cast<bool>(entry["liveAudition"]);
            state.pitchTargetMode=juce::jlimit(0,2,static_cast<int>(entry["pitchTargetMode"]));
            state.pitchScaleRoot=juce::jlimit(0,11,static_cast<int>(entry["pitchScaleRoot"]));
            state.pitchScaleMode=juce::jlimit(0,13,static_cast<int>(entry["pitchScaleMode"]));
            if(entry["scaleWhiteKeys"].isBool())state.scaleWhiteKeys=static_cast<bool>(entry["scaleWhiteKeys"]);
            if(entry["parametersVisible"].isBool())state.parametersVisible=static_cast<bool>(entry["parametersVisible"]);
            if(entry["overviewVisible"].isBool())state.overviewVisible=static_cast<bool>(entry["overviewVisible"]);
            const auto readTracks=[&](const char* key,juce::StringArray& list){
                if(const auto* items=entry[key].getArray())for(const auto& item:*items){
                    if(list.size()>=128)break;const auto track=item.toString();
                    if(item.isString()&&track.isNotEmpty()&&track.length()<=256)list.addIfNotAlreadyThere(track);
                }
            };
            readTracks("pinnedTracks",state.pinnedTracks);readTracks("enabledTracks",state.enabledTracks);
            if(const auto* corrections=entry["trackCorrections"].getArray())for(const auto& item:*corrections){
                if(state.trackCorrections.size()>=256)break;
                const auto track=item["track"].toString();
                if(!item.isObject()||!item["track"].isString()||track.isEmpty()||track.length()>256||
                   !item["center"].isInt()||!item["drift"].isInt()||
                   !item["centerEnabled"].isBool()||!item["driftEnabled"].isBool())continue;
                state.trackCorrections.emplace(track,PitchCorrectionView{
                    juce::jlimit(0,100,static_cast<int>(item["center"])),
                    juce::jlimit(0,100,static_cast<int>(item["drift"])),
                    static_cast<bool>(item["centerEnabled"]),static_cast<bool>(item["driftEnabled"])});
            }
            if(const auto* clips=entry["clips"].getArray())for(const auto& item:*clips){
                if(state.clips.size()>=256)break;const auto clipId=item["id"].toString();
                if(!item.isObject()||clipId.isEmpty()||clipId.length()>256)continue;
                PitchClipView view;view.editorMode=juce::jlimit(0,2,static_cast<int>(item["editorMode"]));
                const auto centre=static_cast<double>(item["pitchCentre"]);
                view.viewportValid=static_cast<bool>(item["viewportValid"])&&std::isfinite(centre)&&centre>=0&&centre<=127;
                if(view.viewportValid)view.pitchCentre=centre;
                view.xOffset=juce::jlimit(-10000000,10000000,static_cast<int>(item["xOffset"]));
                state.clips.emplace(clipId,view);
            }
            result.pitchEditorViews.emplace(id,std::move(state));
        }
#endif
        if(value.hasProperty("musicalLanes")){const auto mask=value["musicalLanes"];if(!mask.isInt()||static_cast<int>(mask)<0||static_cast<int>(mask)>31)throw std::runtime_error("Invalid musical lane visibility");result.musicalLanes=static_cast<int>(mask)|32;}
        if(value.hasProperty("keyLaneVisible")){const auto visible=value["keyLaneVisible"];if(!visible.isBool())throw std::runtime_error("Invalid key lane visibility");if(!static_cast<bool>(visible))result.musicalLanes&=~32;}
        if(value.hasProperty("sectionTemplates")){const auto* entries=value["sectionTemplates"].getArray();if(!entries||entries->size()>64)throw std::runtime_error("Invalid section templates");for(const auto& entry:*entries){const auto name=entry["name"].toString();const auto color=entry["color"];if(!entry.isObject()||name.trim().isEmpty()||name.length()>128||!color.isInt()||static_cast<int>(color)<0||static_cast<int>(color)>0xFFFFFF)throw std::runtime_error("Invalid section template");result.sectionTemplates.push_back({name,static_cast<std::uint32_t>(static_cast<int>(color))});}}
        for (const auto& key : {"liveUiZoom", "liveMenuOpacity", "liveWindowOpacity"}) {
            if (!value.hasProperty(key) || (juce::String(key)=="liveMenuOpacity"&&!value.hasProperty("liveContextStyleVersion"))) continue;
            const auto v=value[key];
            if (!(v.isInt()||v.isDouble())||!std::isfinite(static_cast<double>(v)))
                throw std::runtime_error("Invalid Live appearance preference");
            const double number=v;
            if (juce::String(key)=="liveUiZoom") {
                if (number!=0.&&(number<.75||number>1.5)) throw std::runtime_error("Invalid Live UI zoom");
                result.liveUiZoom=number;
            } else {
                if(number<.7||number>1.) throw std::runtime_error("Invalid Live opacity");
                if(juce::String(key)=="liveMenuOpacity")result.liveMenuOpacity=number;else result.liveWindowOpacity=number;
            }
        }
        result.sidebar=static_cast<bool>(value["sidebar"]);result.snap=static_cast<bool>(value["snap"]);
        result.browserWidth=juce::jlimit(200,700,static_cast<int>(value["browserWidth"]));
        if(const auto* bookmarks=value["fileBrowserBookmarks"].getArray()){
            for(const auto& entry:*bookmarks){
                if(!entry.isString())continue;
                const auto folder=entry.toString();
                if(folder.length()<=32768 && juce::File::isAbsolutePath(folder))
                    result.fileBrowserBookmarks.addIfNotAlreadyThere(
                        juce::File(folder).getFullPathName(),!juce::File::areFileNamesCaseSensitive());
            }
        }
        result.trackHeight=juce::jlimit(40,360,static_cast<int>(value["trackHeight"]));
        if(value.hasProperty("channelInspector"))result.channelInspector=static_cast<bool>(value["channelInspector"]);
        if(value["channelInspectorWidth"].isInt())result.channelInspectorWidth=juce::jlimit(240,360,static_cast<int>(value["channelInspectorWidth"]));
        if(value.hasProperty("mixerHeight"))result.mixerHeight=juce::jlimit(260,2160,static_cast<int>(value["mixerHeight"]));
        if(value.hasProperty("editorHeight"))result.editorHeight=juce::jmax(500,static_cast<int>(value["editorHeight"]));
        auto scale=static_cast<double>(value["pixelsPerSecond"]);
        result.pixelsPerSecond=std::isfinite(scale)?juce::jlimit(.1,2400.,scale):30.;
        result.windowState=value["windowState"].toString().substring(0,1024);
        result.rigLibrary=value["rigLibrary"].toString().substring(0,16*1024*1024);result.toneLibrary=value["toneLibrary"].toString().substring(0,16*1024*1024);result.cabManifest=value["cabManifest"].toString().substring(0,16*1024*1024);result.cabRoot=value["cabRoot"].toString().substring(0,32768);if(auto* a=value["cabFavorites"].getArray())for(const auto& f:*a)if(result.cabFavorites.size()<10000)result.cabFavorites.add(f.toString().substring(0,4096));
        if(const auto* views=value["cabBrowserViews"].getArray())for(const auto& entry:*views){if(result.cabBrowserViews.size()>=256)break;const auto id=entry["id"].toString();if(!entry.isObject()||id.isEmpty()||id.length()>256)continue;CabBrowserView state;state.role=juce::jlimit(1,4,static_cast<int>(entry["role"]));state.search=entry["search"].toString().substring(0,1024);state.favoritesOnly=static_cast<bool>(entry["favoritesOnly"]);state.unavailable=static_cast<bool>(entry["unavailable"]);if(const auto* filters=entry["facets"].getArray())for(int i=0;i<juce::jmin(6,filters->size());++i)state.facets[static_cast<std::size_t>(i)]=filters->getReference(i).toString().substring(0,4096);result.cabBrowserViews[id]=std::move(state);}
        result.reverbRoot=value["reverbRoot"].toString().substring(0,32768);
        if(const auto* views=value["nativeEditorViews"].getArray())for(const auto& entry:*views){if(result.nativeEditorViews.size()>=256)break;const auto id=entry["id"].toString();if(!entry.isObject()||id.isEmpty()||id.length()>256)continue;NativeEditorView state;
            if(entry["instrumentX"].isInt()&&entry["instrumentY"].isInt())
                state.instrumentPosition=juce::Point<int>{static_cast<int>(entry["instrumentX"]),static_cast<int>(entry["instrumentY"])};
            state.band=juce::jlimit(0,4,static_cast<int>(entry["band"]));state.options=static_cast<bool>(entry["options"]);state.pinned=static_cast<bool>(entry["pinned"]);state.rigTab=entry.hasProperty("rigTab")?juce::jlimit(1,3,static_cast<int>(entry["rigTab"])):1;state.rigRole=entry.hasProperty("rigRole")?juce::jlimit(1,4,static_cast<int>(entry["rigRole"])):1;state.rigFavorites=static_cast<bool>(entry["rigFavorites"]);state.rigFiles=static_cast<bool>(entry["rigFiles"]);state.rigSearch=entry["rigSearch"].toString().substring(0,1024);state.rigTag=entry["rigTag"].toString().substring(0,128);state.search=entry["search"].toString().substring(0,1024);state.folder=entry["folder"].toString().substring(0,4096);result.nativeEditorViews[id]=std::move(state);}
        result.reverbQuadConfirmed=static_cast<bool>(value["reverbQuadConfirmed"]);
        result.inputs=value["inputs"].toString().substring(0,256);
        result.deviceChannels=value["deviceChannels"].toString().substring(0,32768);return result;
    }
};
inline void publishSettings(const juce::File& file,const juce::String& bytes) {
    if(!file.getParentDirectory().createDirectory())throw std::runtime_error("Cannot create settings folder");
    juce::TemporaryFile temporary(file);
    if(!temporary.getFile().replaceWithText(bytes)||!temporary.overwriteTargetFileWithTemporary())
        throw std::runtime_error("Cannot publish settings file");
}
}
