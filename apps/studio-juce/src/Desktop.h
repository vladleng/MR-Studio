#pragma once
#include "Controls.h"
#include "TrackHeaderLayout.h"
#include "MRControls.h"
#include "SendLevel.h"
#include "Settings.h"
#include "DrumGridRows.h"
#include "Playhead.h"
#include "LiveDocument.h"
#include "LiveShowLease.h"
#include "LiveEditProtocol.h"
#if defined(MRS_PROJECT_IMPORT_UI)
#include "ProjectImportCommit.h"
#endif
#include <mrs/desktop.hpp>
#include <mrs/midi_import.hpp>
#include <mrs/diagnostics.hpp>
#include <mrs/offline_device.hpp>
#include <mrs/vst3.hpp>
#include <future>
#include <limits>
#include <set>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace mr::separation {class ProjectJob;}
namespace ui {
// Both editors drag an on-curve handle. Store the outgoing control relative
// to the chord so that moving either endpoint keeps the gesture editable.
struct AutomationBend {
    float x,depth;
};
inline AutomationBend dragAutomationBend(double a,double b,double oldValue,float oldX,
        float start,float dx,float dy){
    const auto x=std::clamp((oldX?oldX:start)+dx,.04f,.96f);
    const auto t=std::clamp(start+dx,.01f,.99f);
    const auto chord=a+(b-a)*x;
    const auto depth=(oldValue-a-(b-a)*start)/mrs::bezier_weight(oldX?oldX:start,start)
                    +dy/mrs::bezier_weight(x,t);
    return {x,static_cast<float>(std::clamp(depth,-chord,1-chord))};
}
inline juce::Rectangle<int> automationValueBox(juce::Rectangle<int> area,juce::Point<float> point){
    const auto centre=point.roundToInt();
    auto box=juce::Rectangle<int>(76,17).withCentre(centre.translated(0,-17));
    // Keep the point visible when there is no room above it.
    if(box.getY()<area.getY())box=box.withCentre(centre.translated(0,17));
    return box.constrainedWithin(area);
}
inline void drawAutomationValue(juce::Graphics& g,juce::Rectangle<int> area,juce::Point<float> point,const juce::String& value){
    const auto box=automationValueBox(area,point);
    g.setColour(juce::Colours::white);g.setFont(Theme::detailFont());
    g.drawText(value,box,juce::Justification::centred);
}
class TranscriptionSetup;
struct LivePreflightJob;
namespace kit { class MRNativeParameterHost; }
class Desktop;
class Arrangement;
class ChordTrack;
class Strip;
class TrackFolderHeader;
class ChannelInspector;
class Browser;
class GrooveBrowser;
class LibraryFoundationPanel;
class FxPanel;
class ProjectHome;
class LiveWorkspace;
class EditorWindow final : public juce::DocumentWindow {
public:
    EditorWindow(juce::String,juce::Component*,bool show=true);
    void closeButtonPressed() override;
    std::function<void(juce::Point<int>)> onPosition;
    void moved() override {
        juce::DocumentWindow::moved();
        if(onPosition&&isVisible()&&!isMinimised())onPosition(getPosition());
    }
    void fitNativeEditor(int width,int height,int minimumContentWidth=1,int toolbarHeight=0);
    void setOwner(juce::Component&);
    std::function<void()> onClose;
};
class Desktop final : public juce::Component, private juce::Timer,
                      public juce::MenuBarModel, public juce::DragAndDropContainer, public juce::DragAndDropTarget {
public:
    explicit Desktop(bool testing=false,bool startAtHome=false,bool liveApplication=false);
    ~Desktop() override;
    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    bool keyPressed(const juce::KeyPress&) override;
    bool workspaceShortcut(const juce::KeyPress&);
    bool keyStateChanged(bool) override;
    void spaceKey(bool down,bool pausePlayback=false,std::function<void()> before={});
    void focusLost(FocusChangeType) override;
    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu getMenuForIndex(int,const juce::String&) override;
    void menuItemSelected(int,int) override;
    void action(int);
    bool toggleSelectedRiffAdapt(const std::optional<mrs::Id>& fallback={});
    static constexpr int exportAudioAction=721,exportToLiveAction=722;
    void showExportAudio(bool forLive=false);
    std::unique_ptr<EditorWindow> exportWindow;
#if defined(MRS_PROJECT_IMPORT_UI)
    static constexpr int previewDawprojectAction=718, previewSongAction=719;
    juce::PopupMenu projectImportMenu() const;
    void startProjectImportPreview(const juce::File&);
    void pollProjectImportPreview();
    std::future<mrs::project_import::Preview> projectImportPreview;
    void startProjectImportCreate(mrs::project_import::CreateRequest);
    void pollProjectImportCreate();
    void resolveProjectImportMedia(mrs::project_import::CreateRequest,std::vector<mrs::project_import::RelinkRequest>);
    std::optional<mrs::project_import::CreateRequest> projectImportRequest;
    std::future<mrs::project_import::CreateResult> projectImportCreate;
    std::stop_source projectImportStop;
    juce::File projectImportSource;
    juce::Component::SafePointer<juce::AlertWindow> projectImportDialog;
#endif
    void navigationMenu(bool sections);
    juce::ComboBox navigationMode;
    juce::PopupMenu channelMenu(std::optional<mrs::Id>);
    void showChannelMenu(std::optional<mrs::Id>,juce::Point<int>);
    void showFolderMenu(mrs::Id,juce::Point<int>);
    void selectTrack(mrs::Id,juce::ModifierKeys);
    std::vector<mrs::Id> folderSelection(std::optional<mrs::Id> fallback={}) const;
    void run(std::function<void()>);
    void refresh(bool force=false,bool preserveEditorsOnTrackAppend=false);
    void choose(int,std::function<void(const juce::File&)>,juce::String pattern="*");
    void textDialog(juce::String,juce::String,std::function<void(juce::String)>);
    void renameTrack(mrs::Id);
    // Freeze/unfreeze tracks with a cancellable progress window. The Freeze
    // selection is prepared and rendered as a batch; publish commits it as one
    // Undo entry, cancellation discards every staged render.
    void freezeTrack(std::optional<mrs::Id>,bool unfreeze,juce::Component* anchor=nullptr);
    // Freeze every selected track that supports it, asking one mode for the batch.
    void freezeSelection();
    // Renders the instrument alone or through its pre-fader insert chain.
    void chooseFreezeMode(std::vector<mrs::Id>,bool hasInserts,juce::Component* anchor=nullptr);
    void startFreeze(mrs::Id,mrs::FreezeMode,mrs::OfflineRenderSpeed);
    void startFreezeBatch(std::vector<mrs::Id>,mrs::FreezeMode,mrs::OfflineRenderSpeed);
    void startRenderInPlace(std::vector<mrs::Id>);
    bool freezeAvailable(const mrs::Track&) const;
    void editClipStretch(mrs::Id);
    void renameClips(std::vector<mrs::Id>);
    void confirmDiscard(std::function<void()>,bool songOnly=false);
    void confirmDeleteLiveItem(const juce::String& item);
    void deleteLiveItem(const juce::String& item);
    void openFile(const juce::File&);
    void saveFile(const juce::File&);
    void saveVersion(const juce::String& name);
    void saveLiveAs(const juce::File&);
    void reportSaveError(const juce::String&);
    void newLiveShow();
    void createLive(const juce::File&);
    void launchLive(const juce::File&,bool create);
    void launchLiveExecutable(const juce::File&,bool create,const juce::File&);
    void setLiveExecutable(const juce::File&);
    bool standaloneLive{};
    std::function<void(const juce::File&,bool)> liveLaunchOverride;
    void selectLiveProject(int);
    void addLiveProject(const juce::File&);
    void importLiveShow(const juce::File&);
    void selectLiveItem(const juce::String&, const juce::String &entry = {});
    void attachLivePlayback(const juce::String&,const juce::File&, const juce::String &stem = {},
                            const juce::String &channel = {});
    void importLivePlaybackStem(const juce::String& item,const juce::String& channel,const juce::File&);
    void addLivePlaybackStems(const juce::String&, const juce::Array<juce::File>&,
                              const juce::String &channel = {});
    void removeLivePlaybackStem();
    void setLivePlaybackOutputs(const std::vector<int>&);
    void repairLivePlaybackOutputs(const juce::String&,const juce::String&);
    void requireLiveRepair(const juce::String&,bool global=false);
    void commitLiveRelink(const juce::String&,const juce::String&,const juce::File&);
    void invalidateLivePlayback(const juce::String&);
    void pollLivePreflightJobs();
    void setLiveCue(bool);
    void setLiveAudio(double gain, mrs::audio::ClickSettings);
    juce::String liveAudioKey;
    std::size_t livePlaybackIndex() const;
    juce::String livePlaybackStem, livePlaybackSelectedChannel, livePlaybackMediaKey, livePlaybackDeviceKey;
    void setLivePlaybackMix(double,bool,bool);
    void setLivePlaybackStemMix(const juce::String&, const juce::String&, double, bool, bool);
    void previewLivePlaybackStemMix(const juce::String&, const juce::String&, double, bool, bool);
    void setLiveItemPlaybackGain(double);
    void setLiveItemPlaybackGainFor(const juce::String&, double, const juce::String& group = {});
    void previewLiveItemPlaybackGain(const juce::String&, double, const juce::String& group = {});
    void setLivePlaybackStemsExpanded(bool);
    void reorderLiveChannel(const juce::String& source, const juce::String& target, bool after);
    void setLiveChannelMix(const juce::String&, double, double, bool, bool);
    void previewLiveChannelMix(const juce::String&, double, double, bool, bool);
    // #302 A2: show-owned channels project to stable tracks in one shared Core.
    void startLiveAudioInput(int physicalInput, const juce::String& showChannel = {}, bool stereo = false);
    void releaseLiveInput(const juce::String& showChannel = {});
    void activateLiveChannel(const juce::String& showChannel);
    void openLiveInsertEditor(const juce::String& showChannel, const mrs::Id& slot);
    std::optional<mrs::Id> liveInputTrack(const juce::String& showChannel = {}) const;
    std::vector<mrs::Id> liveInputTracks() const;
    std::map<juce::String,mrs::Id> liveChannelTracks;
    std::uint64_t liveSavedPluginEdits{};
    void captureLiveInputs(juce::var& state);
    void reconcileLiveInputs(const juce::var& state,bool explicitParameters=false);
    void convertLegacyLiveInstrument(const juce::String&);
    void configureLiveInput(const juce::String&, int input, bool stereo, const std::vector<int>& outputs);
    void configureLiveMidi(const juce::String&, const juce::String& port, int channel, const std::vector<int>& outputs);
    // #31 P2: restore configured Audio/MIDI channels automatically when the
    // device is valid. Runtime monitor state is never serialized to .mrlive.
    void syncAutomaticLiveMonitoring();
    juce::String liveAutoMonitorError;
    void setLiveInputEffects(const juce::String&, std::vector<mrs::NativeInsert>);
    // #289 A - channel patch library. Renaming, colouring, deleting and setting
    // an item default are offline Undoable show edits; capturing the current
    // chain requires stopped transport and an activated channel, and applying a
    // captured chain needs a stopped, activated channel as well.
    void captureLiveChannelPatch(const juce::String&, const juce::String& name,
                                 const juce::String& colour = "blue",
                                 const juce::String& itemId={},double preferredBar=-1.);
    // Apply & assign Item default (existing behavior), or load only into the
    // current Live Input for Capture/Update without changing Item defaults.
    void applyLiveChannelPatch(const juce::String&, const juce::String& patchId,
                               const juce::String& subPatchId = {},bool assignItemDefault=true);
    void loadLiveChannelPatch(const juce::String&,const juce::String& patchId,
                              const juce::String& subPatchId = {});
    // At Stop, audition the sound assigned by a Patch/Sub-patch Timeline span.
    void loadStoppedLiveTimelinePatch(const juce::String& channel,
                                      const juce::String& itemId,double atBar);
    void loadStoppedLiveTimelinePatches(const juce::String& itemId,double atBar);
    struct LoadedLivePatch {
        juce::String itemId,patchId,subPatchId;
        std::uint64_t runtimeIdentity{};
        bool opaqueState{};
    };
    std::map<juce::String,LoadedLivePatch> liveLoadedPatches;
    bool livePatchLoadedForEditing(const juce::String& channel,const juce::String& patchId,
                                   const juce::String& subPatchId) const;
    // Lightweight UI-only VST3 parameter comparison for unsaved-state marker.
    bool liveSubPatchParametersDirty(const juce::String& channel,const juce::String& patchId,
                                     const juce::String& subPatchId) const;
    // #289 B - sub-patches: named parameter-override sets of the same captured
    // chain. Switching is stopped-only and uses the parameter-only Core path.
    void applyLiveChannelSubPatch(const juce::String&, const juce::String& patchId,
                                  const juce::String& subPatchId,
                                   const juce::var& spans={},const juce::String& itemId={},bool recordUndo=true);
    void commitLiveSubPatchParameters(const juce::String&,const LoadedLivePatch&,
        const std::vector<mrs::NativeInsert>&,const std::vector<live::ValuePatch>&,bool forward);
    // Shared perform/Undo/Redo operation; validates the active parent/runtime.
    void commitLiveSubPatchState(const juce::String&,const LoadedLivePatch&,
                                 const juce::var&,const std::vector<mrs::NativeInsert>&);
    // Insert a saved variation inside an existing full-length Sub-patch.
    void insertExistingLiveSubPatch(const juce::String& channel,
                                    const juce::String& patchId,
                                    const juce::String& subPatchId,
                                    const juce::String& itemId,
                                    const juce::String& patchBlockId,
                                    double clickOffset);
    void captureLiveChannelSubPatch(const juce::String&, const juce::String& patchId,
                                    const juce::String& name, const juce::String& colour = "violet",
                                    live::SubPatchCaptureMode mode=live::SubPatchCaptureMode::automatic,
                                    const juce::String& itemId={},const juce::String& blockId={},
                                    double preferredStart=0.,
                                    const juce::String& replaceSubBlockId={});
    // Explicit Save/Update of the currently applied patch. Shared library IDs
    // remain stable so every block keeps its reference; no runtime switch.
    void updateLiveChannelPatch(const juce::String&, const juce::String& patchId);
    void updateLiveChannelSubPatch(const juce::String&, const juce::String& patchId,
                                   const juce::String& subPatchId);
    void confirmLivePatchUpdate(const juce::String& channelId,const juce::String& patchId,
                                const juce::String& subPatchId,const juce::String& itemId);
    void renameLiveChannelSubPatch(const juce::String&, const juce::String& patchId,
                                   const juce::String& subPatchId, const juce::String& name);
    void deleteLiveChannelSubPatch(const juce::String&, const juce::String& patchId,
                                   const juce::String& subPatchId);
    // #289 C - geometry authoring targets the visible Item explicitly; an
    // omitted Item id preserves legacy/current-Item callers. Editing another
    // Item never changes transport, channel DSP or the active Item.
    void addLivePatchBlock(const juce::String&, const juce::String& patchId, double preferredStartBars,
                           const juce::String& itemId = {});
    void addLivePatchBlock(const juce::String& channel, const juce::String& patchId) {
        addLivePatchBlock(channel, patchId, -1.);
    }
    void addLiveSubPatchBlock(const juce::String&, const juce::String& patchId,
                               const juce::String& subPatchId, const juce::String& itemId = {},
                               double preferredStart = 0.);
    void replaceLivePatchBlock(const juce::String& channel, const juce::String& patchId,
                               const juce::String& replacementId, const juce::String& itemId = {});
    // Selected blocks must all belong to one channel's patch library; an
    // atomic local Undo edit updates references without changing time/length.
    void replaceSelectedLivePatchBlocks(
        const juce::String& channel,const juce::String& replacementId,
        const std::vector<std::pair<juce::String,juce::String>>& itemBlockIds);
    void removeLivePatchBlock(const juce::String&, const juce::String& patchId,
                              const juce::String& itemId = {});
    void removeLiveSubPatchBlock(const juce::String&, const juce::String& patchId,
                                 const juce::String& subPatchId, const juce::String& itemId = {});
    struct LivePatchBlockSelection {
        juce::String itemId,channelId,blockId,subId;
    };
    void removeSelectedLivePatchBlocks(const std::vector<LivePatchBlockSelection>&);
    void setLivePatchSpans(const juce::String&, const juce::String& patchId, juce::var spans,
                           const juce::String& label, const juce::String& itemId = {});
    void splitLivePatchBlock(const juce::String& channelId,const juce::String& blockId,
                             double atBar,const juce::String& itemId);
    void splitLiveSubPatchBlock(const juce::String& channelId,const juce::String& blockId,
                                const juce::String& subBlockId,double offsetBar,
                                const juce::String& itemId);
    std::vector<mrs::NativeInsert> captureLiveChannelInserts(const juce::String& channel,
                                                              bool includeExposedParameters=false,
                                                              bool parametersOnly=false);
    // #289 A-Upd1: after a stopped item switch, adopt the item's default
    // channel patches for activated channels (errors keep the current chain).
    void applyLiveItemDefaultPatches();
    void assignLiveItemPatch(const juce::String&, const juce::String& patchId);
    void renameLiveChannelPatch(const juce::String&, const juce::String& patchId, const juce::String& name);
    void setLiveChannelPatchColour(const juce::String&, const juce::String& patchId, const juce::String& colour);
    void setLiveChannelSubPatchColour(const juce::String&, const juce::String& patchId,
                                      const juce::String& subPatchId, const juce::String& colour);
    void deleteLiveChannelPatch(const juce::String&, const juce::String& patchId);
    void setLivePlaybackTrim(double startSeconds, double endSeconds);
    void syncLivePlayback();
    // #375: while Play runs, follow the Timeline's Patch/Sub-patch blocks.
    // Parameters switch bounded controls in the existing instance; Patch and
    // Snapshot prepare a complete graph off the audio thread and hand it over
    // at a block boundary. Show data and Undo are not edited during Play.
    void syncLivePatchSchedule();
    void resetLivePatchSchedule();
    struct LiveScheduledPatch {
        juce::String itemId,channelId,patchId,subPatchId;
        bool snapshot{};
    };
    struct PreparedLiveInstrument;
    struct LivePendingGraphChange {
        LiveScheduledPatch choice;
        std::shared_ptr<mrs::processing::PreparedGraph> graph;
        std::shared_ptr<PreparedLiveInstrument> instrument{};
    };
    bool stageLivePatchChanges();
    double livePatchTimelineBar(mrs::Sample) const;
    bool usesLiveInstrumentPool(const juce::String& item,const juce::String& channel) const;
    void queueLiveInstrumentPatch(const LiveScheduledPatch&);
    void retireEditedLiveInstrument(const juce::String& channel);
    live::InstrumentOutput liveInstrumentOutput(const live::InstrumentPatchReference&) const;
    bool liveInstrumentRefActive(const live::InstrumentPatchReference&) const;
    void previewLiveInstrumentOutput(const live::InstrumentPatchReference&,live::InstrumentOutput);
    void setLiveInstrumentOutput(const live::InstrumentPatchReference&,live::InstrumentOutput);
    void syncLiveInstrumentOutputs();
    void toggleLiveRackPower(const live::InstrumentPatchReference&);
    void openLiveRackEditor(const live::InstrumentPatchReference&);
    struct LiveInstrumentEditorSettings {
        std::vector<mrs::NativeInsert> inserts,exposed;
        bool operator==(const LiveInstrumentEditorSettings&) const=default;
    };
    struct LiveInstrumentEditorSound {
        live::InstrumentPatchReference ref;
        std::vector<mrs::NativeInsert> inserts;
        std::shared_ptr<mrs::processing::PreparedGraph> graph;
        std::uint64_t showGeneration{};
        std::optional<LiveInstrumentEditorSettings> saved;
    };
    enum class LiveInstrumentEditorSave { update, newPatch, newSubPatch };
    bool canAuthorLiveInstrument() const;
    std::vector<mrs::NativeInsert> liveInstrumentEditorInserts(const live::InstrumentPatchReference&) const;
    LiveInstrumentEditorSound prepareLiveInstrumentEditor(const live::InstrumentPatchReference&);
    LiveInstrumentEditorSettings captureLiveInstrumentEditor(const LiveInstrumentEditorSound&) const;
    void saveLiveInstrumentEditor(LiveInstrumentEditorSound&,LiveInstrumentEditorSave,const juce::String& name={});

    const std::vector<mrs::NativeInsert>* liveRuntimeInserts(const juce::String&,const mrs::Project&) const;
    struct LiveStoppedInstrumentTarget {juce::String itemId;double bar{};};
    std::map<juce::String,LiveStoppedInstrumentTarget> liveStoppedInstrumentTargets;
    std::map<juce::String,LiveScheduledPatch> liveScheduledPatches;
    std::map<juce::String,LiveScheduledPatch> liveRackTimelineAnchors;
    std::set<juce::String> liveRackLibraryRefresh;
    std::vector<LivePendingGraphChange> livePendingGraphChanges;
    struct LivePreparedPatchGraph {juce::String key;std::shared_ptr<mrs::processing::PreparedGraph> graph;};
    std::map<juce::String,LivePreparedPatchGraph> livePreparedPatchGraphs;
    std::map<juce::String,LivePreparedPatchGraph> liveLookaheadPatchGraphs;
    std::map<juce::String,juce::String> livePatchPrepareErrors;
    juce::String livePatchScheduleItem;
    // Own inactive instrument graphs for the open show's active setlist.
    // Preparation and retirement run on the control thread, outside handoff.
    void syncLiveInstrumentPool();
    struct PreparedLiveInstrument {
        std::vector<mrs::NativeInsert> inserts;
        bool explicitParameters{};
        std::shared_ptr<mrs::processing::PreparedGraph> graph;
        juce::String error;
    };
    std::map<live::InstrumentPatchReference,std::shared_ptr<PreparedLiveInstrument>> liveInstrumentPool;
    std::vector<std::shared_ptr<PreparedLiveInstrument>> liveInstrumentWarmup;
    std::optional<std::pair<std::uint64_t,std::uint64_t>> liveInstrumentPoolRevision;
    std::optional<mrs::processing::ProcessConfig> liveInstrumentPoolConfig;
    std::uint64_t liveInstrumentDeviceGeneration{};
    bool liveInstrumentPreparing{};
    bool livePlaybackReady() const;
    bool liveTransportReady() const;
    juce::String livePlaybackItem, livePlaybackFile, livePlaybackMixKey, livePlaybackRegionsKey, livePlaybackError, liveMusicalKey;
    bool livePlaybackLoading{};
    std::uint64_t liveTokenSerial{},liveRuntimeToken{},liveAutoToken{};
    juce::String liveAutoItem,liveAutoEntry,liveAutoKey,livePerformanceKey;
    struct LivePreparedItem {juce::String id,key;std::shared_ptr<mrs::desktop::Application::PlaybackPreparation> media;};
    std::vector<LivePreparedItem> livePreparedItems;
    std::vector<std::shared_ptr<LivePreflightJob>> livePreflightJobs;
    std::uint64_t liveSourceCheckEpoch{};
    std::shared_ptr<mrs::IProjectStore> livePlaybackStore;
    juce::String liveCurrentEntry, livePendingEntry;
    // Transient Browser inspection: independent of show selection, transport and Undo.
    juce::String liveBrowserItem;
    std::uint64_t liveSelectionRevision{};
    juce::String livePendingItem, liveFailedPlaybackKey, liveNextKey, liveNextItem, liveNextStatus, livePreloadError;
    // B1 diagnostics: monotonic start of the current Item switch, 0 when idle.
    juce::uint32 liveSwitchStartMs{};
    juce::String liveSwitchItem;
    std::shared_ptr<mrs::desktop::Application::PlaybackPreparation> prepareLivePlayback(const juce::String&);
    void syncLivePreload();
    void stepLiveItem(int direction);
    void cancelLiveSwitch();

    void bindLiveItem(const juce::String&,const juce::File&);
    void prepareLiveInterface(bool saved);
    void updateLiveDirty();
    void editLiveInterface(const juce::String&,std::function<void(juce::var&)>,bool coalesceTyping=false,bool captureInputs=false,bool explicitParameters=false);
    void editLiveItemView(const juce::String& itemId, const juce::Identifier& key, double value);
    void setLiveMusicalRows(const juce::String&,bool section,const juce::var&);
    void setLivePerformanceMode(const juce::String& item,const juce::String& target,mrs::PerformanceMode);
    void setLivePlaybackRegions(const juce::String& item,const juce::String& stem,const juce::var&,const juce::String& label);
    void moveLivePlaybackLane(const juce::String& item,const juce::String& stem,const juce::String& target);
    juce::String moveLivePlaybackClip(const juce::String& item,const juce::String& stem,const juce::String& target,
                                     const juce::String& region,double delta,double sourceBars);
    void setLiveItemExtent(const juce::String&,double start,double end);
    void setLiveChannelOutputs(const juce::String&,const std::vector<int>&);
    void performLiveValuePatches(const juce::String&,std::vector<live::ValuePatch>,live::EditImpact);
    bool applyLiveValuePatches(const std::vector<live::ValuePatch>&,live::EditImpact,bool,std::uint64_t);
    void performLiveValuePatch(const juce::String&,live::EditPath,const juce::var&,live::EditImpact,bool coalesce=false);
    bool applyLiveValuePatch(const live::ValuePatch&,live::EditImpact,bool forward,std::uint64_t generation);
    void renameLiveObject(const juce::String&,const juce::String&,const juce::String&,const juce::String& list={});
    void setLivePresentation(const juce::Identifier&,const juce::var&,const juce::String& entry={});
    live::EditRevisions liveEdits;
    live::EditByteBudget liveEditBudget;
    live::EditStamp liveEditStamp()const {
        return {liveDocumentGeneration,liveUiRevision,liveChannelMixRevision,livePlaybackFoldRevision,
                livePlaybackScalarRevision,liveEdits.mutation};
    }
    std::optional<std::int64_t> liveCachedEditBytes()const{return liveEditBudget.get(liveEditStamp());}
    std::uint64_t liveFullSizeMeasures{},liveLocalPatchApplications{};
    void setLiveItemNotes(const juce::String&,const juce::String&);
    void setLiveItemTextProperty(const juce::String&,const juce::Identifier&,const juce::String&);
    void setLiveMusicalName(const juce::String& itemId,const juce::String& eventId,
                            bool section,const juce::String& name);
    void setLiveMusicalColor(const juce::String& itemId,const juce::String& eventId,
                            bool section,const juce::String& color);
    void setLiveOrganizerField(const juce::String& itemId,const juce::String& taskId,
                               const juce::Identifier& field,const juce::var& value);
    void editLiveOrganizerTasks(const juce::String& itemId,const juce::String& operation,
                                const juce::String& taskId = {});
    juce::String liveTypingLabel;
    juce::uint32 liveTypingAt{};
    void applyLiveInterface(const juce::var&,bool explicitParameters=false);
    void undoLiveInterface(bool redo=false);
    juce::UndoManager liveUndo{32*1024*1024,1};
    std::optional<LiveDocument> liveSavedSnapshot;
    std::uint64_t liveUiRevision{}, liveTimelineFocusRevision{}, liveDocumentGeneration{};
    // Notes do not change Timeline geometry or Browser/Setlist structure.
    std::uint64_t liveNotesRevision{};
    // Scalar channel mix never changes structural lanes or item geometry.
    std::uint64_t liveChannelMixRevision{};
    // Scalar Playback item/stem edits must not reset clean mix/fold baselines.
    std::uint64_t livePlaybackScalarRevision{};
    // Fold is presentation-only, without structural show revision.
    std::uint64_t livePlaybackFoldRevision{};
    // When a clean show is modified only by scalar mix, Undo can restore
    // the clean state without rescanning large vendor VST3 preset blobs.
    std::optional<std::uint64_t> liveMixCleanBaseRevision;
    bool liveShowEditing{};
    juce::File documentFile() const;
    bool songDirty() const;
    bool transientLiveRuntime() const;
    bool documentDirty() const{return liveDirty||songDirty()||(liveDocument&&!liveChannelTracks.empty()&&liveSavedPluginEdits!=app.plugin_edit_revision());}
    std::optional<std::pair<std::uint64_t,std::uint64_t>> liveEmptyRevision;
    // Held for the entire named Show session, including unsaved edits.
    std::unique_ptr<live::LiveShowLease> liveShowLease;
    std::optional<LiveDocument> liveDocument;
    juce::File liveFile;
    bool liveDirty{},liveLayoutActive{};
    std::unique_ptr<LiveWorkspace> liveWorkspace;
    void showProjectHome(bool);
    bool projectHomeVisible() const{return homeVisible;}
    bool canReturnToProject() const{return projectSessionStarted;}
    double visualSample();
    mrs::audio::RealtimeState displayState() const noexcept;
    double visualTick();
    void importFiles(const juce::StringArray&);
    void importMidiFiles(const juce::StringArray&,std::optional<mrs::Id>,mrs::Tick);
    void resetDevice();
    void reconnectDevice(bool session=false);
    bool isInterestedInDragSource(const SourceDetails&) override;
    void itemDropped(const SourceDetails&) override;
    void dropTrack(const juce::String&,std::size_t boundary);
    void saveSettings();
    void editProjectTempos(const mrs::TimeMap&,std::vector<mrs::TempoPoint>);
    bool shortcutAllowed() const;
    bool shortcutAllowedFor(juce::Component*) const;
    ViewSettings view;
    bool knifeMode{}; // transient editing tool, never persisted
    void setKnifeMode(bool enabled);
    void closeEditors(bool keepMidi=false,bool keepRack=false);
    void refreshInsertEditors();
    void closeUnpinnedEditors();
    void audioSettings();
    void openPreferences(const juce::String& page = {});
    void aiPermissions();
    void aiAssistant();
    void setAiPermissions(mrs::ai::PermissionPolicy);
    void showProfiling();
    void openMidiClip(mrs::Id);
    void openClipEditor(mrs::Id,bool focusMidi=false,bool forceAudio=false);
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    void openPitchEditor(mrs::Id);
#endif
    void openSelectedEditor();
    void toggleEditor();
    bool clipEditorOpen() const;
    void activateClip(mrs::Id);
    void attachClipEditor(juce::Component*,mrs::Id,bool,bool persist=true);
    std::unique_ptr<juce::Component> dockedEditor;
    std::optional<mrs::Id> dockedClip;
    std::unique_ptr<juce::DocumentWindow> drumMapWindow;
    std::vector<std::unique_ptr<juce::DialogWindow>> articulationWindows;
    void openDrumMaps(std::optional<mrs::Id> track);
    std::optional<mrs::Id> activeMidiEditorTrack() const;
    void syncMidiEditorModes();
    void syncMidiEditorTools();
    std::vector<mrs::Clip> recordingPreview;
    std::vector<mrs::desktop::AudioRecordingPreview> audioRecordingPreview;
    void updateRecordingPreview();
    void insertMenu(std::optional<mrs::Id>,juce::Component* anchor=nullptr);
    void insertContextMenu(std::optional<mrs::Id>,mrs::Id,juce::Point<int>);
    void applyInsertChoice(std::optional<mrs::Id>,mrs::Id,int);
    void openInsert(std::optional<mrs::Id>,mrs::Id);
#ifdef MRS_HAS_ARA
    struct AraCandidate { std::string module; mrs::ara::Capability capability; };
    std::vector<AraCandidate> araCatalog;
    std::filesystem::path araCatalogFile;
    bool araCatalogScanned{},araScanSingle{};
    void loadAraCatalog();
    void publishAraTools();
    void saveAraCatalog();
    std::future<std::vector<AraCandidate>> araScanner;
    std::shared_ptr<std::atomic<bool>> araScanCancel{std::make_shared<std::atomic<bool>>(false)};
    std::optional<mrs::Id> araScanClip;
    juce::Point<int> araScanPopupPoint;
    std::shared_ptr<mrs::IProjectStore> araScanStore;
    std::shared_ptr<mrs::IProjectStore> araPreparationStore;
    std::uint64_t araPreparationModel{},araPreparationContent{};
    double araEditTime{};
    bool araPreparationAttempted{};
    void prepareAraWhenIdle(double now,bool interacting);
    struct AraPluginDrag {
        std::shared_ptr<mrs::IProjectStore> store;
        std::uint64_t revision{};
        mrs::processing::VstPlugin plugin;
        juce::String description;
        std::string generation;
        bool araOnly{};
    };
    struct AraDrop { AraPluginDrag drag; mrs::Clip clip; };
    std::optional<AraPluginDrag> araPluginDrag;
    std::optional<AraDrop> araDropPending;
    juce::var beginAraPluginDrag(mrs::processing::VstPlugin,bool araOnly,std::size_t index);
    bool isAraPluginDrag(const juce::var&) const;
    bool araDropCurrent(const AraDrop&) const;
    void dropAraPlugin(mrs::Id,const juce::var&);
    void applyAraDrop(AraDrop);
    juce::PopupMenu araMenu(mrs::Id) const;
    juce::PopupMenu araPluginsMenu(mrs::Id) const;
    void addAraMenus(juce::PopupMenu&,mrs::Id) const;
    void araChoice(mrs::Id,int);
    void scanAra(mrs::Id,std::optional<juce::File> file = {});
    void pollAra();
    void openAra(mrs::Id,bool activate=true);
    void followAra(mrs::Id);
    void attachAra(juce::Component*,bool);
    bool araEditorAttached{};
    void closeAra(const std::string&);
#endif
    void savePreset(std::optional<mrs::Id>,mrs::Id);
    void loadPreset(std::optional<mrs::Id>,mrs::Id);
    void refreshPresetLists();
    void resizeBrowser(int);
    void resizeMixer(int);
    void resizeSendArea(int);
    int sendAreaHeight{-1}; // Transient shared mixer divider; not project state.
    int mixerInsertHeight() const;
    void updatePerformance(const mrs::audio::DeviceStatus&,bool hardware);
    juce::String projectCaption() const;
    void loadPresetFile(std::optional<mrs::Id>,mrs::Id,const juce::File&);
    juce::PopupMenu pluginMenu(int base=10000) const;
    void addPlugin(std::optional<mrs::Id>,std::size_t,std::optional<std::size_t> position={});
    void addInstrument(std::size_t);
    void dropPlugin(std::optional<mrs::Id>,std::size_t,std::optional<std::size_t> position={});
    void replaceInstrument(mrs::Id,std::size_t);
    void routeMenu(mrs::Id,juce::Component* anchor=nullptr);
    void sendsMenu(mrs::Id,std::optional<mrs::Id> bus={},juce::Component* anchor=nullptr);
    juce::PopupMenu sendMenu(mrs::Id,std::optional<mrs::Id>,std::vector<mrs::Id>&) const;
    void applySendChoice(mrs::Id,std::optional<mrs::Id>,int,const std::vector<mrs::Id>&);
    std::vector<mrs::NativeInsert> chain(std::optional<mrs::Id>) const;
    void applyChain(std::optional<mrs::Id>,std::vector<mrs::NativeInsert>);
    void toggleInsertPower(std::optional<mrs::Id>);
    bool insertDropAllowed(std::optional<mrs::Id>) const;
    struct InsertDrag {std::shared_ptr<mrs::IProjectStore> store;std::uint64_t revision{};std::optional<mrs::Id> source;mrs::Id slot;};
    std::optional<InsertDrag> insertDrag;
    std::map<std::string,std::map<std::string,std::pair<bool,bool>>> insertPowerRecall;
    std::shared_ptr<mrs::IProjectStore> insertPowerProject;
    void scan(const juce::File&);
    void setWorkspace(mrs::desktop::Workspace);
    void setShellDesign(bool);
    void setAssetDesign(bool);
    const ConceptSkin* assetSkin()const{return assetTheme?assetTheme->conceptSkin():nullptr;}
    const TrackHeaderLayout* trackLayout()const noexcept { return trackHeaderLayout ? &*trackHeaderLayout : nullptr; }
    bool enableTrackHeaderLayout(const juce::File&, juce::String& error);
    void clearTrackHeaderLayout();
    void restoreBundledTrackHeaderLayout();
    void pollTrackHeaderLayout();
    bool isTrackHeaderReloadEnabled() const noexcept { return trackHeaderHotReload; }
    Theme* assetLookAndFeel()const{return assetTheme.get();}
    juce::Colour selectionColour()const{return assetTheme?assetTheme->role(ColourRole::focus,ConceptSkin::selection):juce::Colour(accent);}
    bool shellDesignEnabled()const{return shellTheme!=nullptr;}
    bool busyGesture() const;
    std::shared_ptr<const mrs::Project> project() const {return app.services().projects->state().project;}
    void setPreview(std::optional<mrs::Id>,mrs::Track::Mix,float,std::function<bool()>);
    void setSendPreview(mrs::Id,mrs::Id,float,std::function<bool()>);
    void cancelPreview();
    void finishPreview();
    mrs::desktop::Application app;
    std::unique_ptr<juce::Timer> midiControlTimer;
    Theme theme;
    std::unique_ptr<juce::DocumentWindow> separationModelsWindow; // Studio-only utility, no project state
    std::unique_ptr<juce::DocumentWindow> separationWindow;
    std::unique_ptr<juce::DocumentWindow> transcriptionWindow,transcriptionModelsWindow;
    std::unique_ptr<EditorWindow> preferencesWindow;
    std::shared_ptr<TranscriptionSetup> transcriptionSetup;
    std::shared_ptr<mr::separation::ProjectJob> separationJob;
    std::optional<TrackHeaderLayout> trackHeaderLayout; // UI-only, never project state.
    juce::File trackHeaderLayoutSource;
    juce::Time trackHeaderObservedStamp, trackHeaderPendingStamp;
    juce::int64 trackHeaderObservedBytes{-1}, trackHeaderPendingBytes{-1};
    int trackHeaderPollTick{};
    bool trackHeaderHotReload{}; // Session-only; OFF in every release/startup by default.
    bool reverbKitPilot{}; // Opt-in process/session state, never persisted.
    std::unique_ptr<kit::MRNativeParameterHost> controlHost;
    kit::MRNativeParameterHost& parameterHost();
    std::vector<mrs::MidiNote> noteClipboard;
    std::optional<mrs::Id> selectedTrack,selectedClip;
    std::optional<mrs::Id> selectedFolder; // UI-only folder selection for the inspector.
    std::set<std::string> selectedClips,selectedTracks;
    std::vector<mrs::processing::VstPlugin> catalog;
    std::array<mrs::audio::StereoPeak,mrs::audio::max_mixer_tracks> peaks{};
    mrs::audio::StereoPeak masterPeak{};
    std::unique_ptr<Arrangement> arrangement;
    juce::Rectangle<int> arrangeArea,mixArea;
    juce::Component browserDivider,mixerDivider;
    juce::Label projectTitle;
    mrs::MusicalContext displayedMusical; // one control snapshot for labels and all lane highlights
    void refreshMusicalContext();
    double audioCpu{};
    double displayedCpu{},cpuUpdateMs{};bool cpuMeasured{};
    juce::ProgressBar audioCpuBar{audioCpu};
    juce::Label cpuReadout,latencyReadout;
    class MusicalField final : public juce::ComboBox {
    public:
        std::function<void()> open;
        void showPopup() override {hidePopup();if(open&&isEnabled())open();}
    };
    MusicalField projectKeyButton,tempoReadout,meterReadout;
    void layoutMusicalFooter();
    int transportStart() const;
    juce::String footerStatus();
    static constexpr int faderHeight=145;
    std::vector<std::unique_ptr<Strip>> mixer;
    std::vector<std::unique_ptr<Strip>> mixerFolders; // unlinked presentation-only channels
    std::vector<int> mixerColumns,mixerFolderColumns;
    int mixerColumnCount{};
    void rebuildMixerFolders();
    std::unique_ptr<Strip> master;
    std::unique_ptr<ChannelInspector> channelInspector;
    bool inspectorVisible{};
    void syncInspector(bool projectChanged);
    void toggleInspector();
    bool inspectorPanelVisible() const;
    std::optional<mrs::Id> inspectorPanelChannel() const;
    std::optional<mrs::Id> inspectorPanelFolder() const;
    std::unique_ptr<Browser> browser;
    std::unique_ptr<ProjectHome> home;
    std::vector<std::unique_ptr<EditorWindow>> windows;
    mrs::desktop::Preferences prefs;
    std::filesystem::path prefsFile,cacheFile,viewFile;
    bool sidebar{true},testing{},snap{},snapEvents{};
    int browserWidth{260};
    juce::String message;
private:
    friend void assetDesignSmoke();
    std::unique_ptr<Theme> assetTheme;
    friend void shellDesignSmoke();
    friend void interface212Smoke();
    friend void channel213Smoke();
    friend void pianoRoll214Smoke();
    friend class MidiClipPanel;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    friend void pitchEditorSmoke();
#endif
    void layoutShell();
    void refreshShell();
    void paintShell(juce::Graphics&);
    std::unique_ptr<Theme> shellTheme;
    juce::Label shellStatus,shellTime;
    friend void stateBusySmoke();
    friend void musicalContextSmoke(bool);
    friend void clipCopySmoke();
    friend void clipStretchSmoke();
    mutable mrs::audio::RealtimeState lastDisplayState;
    void timerCallback() override;
    void remember();
    bool homeVisible{};
    bool projectSessionStarted{};
    VisualTransport visualTransport;
    const mrs::audio::AudioEngine* visualEngine{};
    double lastVisualSample{};
    bool spaceHeld{};unsigned previewTick{};
    std::uint64_t wavImportRevision{},stretchRevision{};
    bool resizingBrowser{},resizingMixer{};
    int mixerDragHeight{},mixerDragY{};
    void flushAraDockResize();
    std::optional<int> pendingAraDockHeight;
    juce::Component::SafePointer<juce::Component> resizingAraDock;
    juce::VBlankAttachment araDockResizeFrame;
    friend void araEditorSmoke(const juce::File&);
    std::shared_ptr<mrs::IProjectStore> displayedStore;
    std::uint64_t revision{~0ULL},editorGeneration{};
    std::vector<mrs::Id> ids;
    std::future<std::vector<mrs::processing::VstPlugin>> scanner;
    std::shared_ptr<std::atomic<bool>> scanCancel{std::make_shared<std::atomic<bool>>(false)};
    std::unique_ptr<juce::FileChooser> chooser;
    juce::MenuBarComponent menu{this};
    juce::Viewport mixerViewport;
    juce::Component mixerBody;
    kit::MRButton play{"Play"},pause{"Pause"},stop{"Stop"},record{"Record (R)"},
        previous{"< Section"},next{"Section >"},loop{"Loop section"},
        editButton{"Edit"},mixButton{"Mix"},brows{"BROWS"},inspectorButton{"i"},
        addTrack{"+ Track"},addBus{"+ Bus"},undo{"Undo"},redo{"Redo"},split{"Split (S)"},
        duplicate{"Duplicate"},remove{"Del clip"},zoomIn{"Zoom +"},zoomOut{"Zoom -"},fit{"Fit"},clickButton{"Click"},countButton{"Count off"},pointerTool{"Pointer (1)"},knifeTool{"Knife (3)"};
    struct SnapControl final : kit::MRButton {
        SnapControl():kit::MRButton("Snap off"){}
        std::function<void()> menu;
        void mouseDown(const juce::MouseEvent& e) override{
            if(e.mods.isPopupMenu()){if(menu)menu();return;}
            kit::MRButton::mouseDown(e);
        }
    } snapControl;
    kit::MRButton& snapButton{snapControl};
    int lastCountBars{1}; // Toolbar off/on restores the last enabled count in this session.
    unsigned diagnosticTick{};
    std::uint64_t reportedProcessingFault{},reportedProcessingRecovery{};
    struct MixPreview {std::optional<mrs::Id> target;mrs::Track::Mix mix;float master;std::function<bool()> active;std::optional<mrs::Id> sendBus{};float sendGain{};};
    std::optional<MixPreview> preview;
};

// North-star (Octicons) affordance for Instrument Freeze in the track header.
// Blue when the channel plays live DSP, white when the frozen render is active.
class FreezeButton final : public juce::Button {
public:
    FreezeButton();
    void paintButton(juce::Graphics&,bool hover,bool down) override;
    void setFrozen(bool value) {frozen=value;repaint();}
    void setAvailable(bool value) {available=value;repaint();}
private:
    std::unique_ptr<juce::Drawable> icon;
    bool frozen{},available{};
};
class Strip final : public juce::Component, public juce::DragAndDropTarget, public juce::SettableTooltipClient {
    friend void assetDesignSmoke();
public:
    Strip(Desktop&,std::optional<mrs::Id>,bool mini=false,std::optional<mrs::Id> folder={});
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    juce::Rectangle<int> nameBounds() const;
    TrackHeaderLayout::Type headerType() const;
    juce::String gainValueText() const;
    void mouseUp(const juce::MouseEvent&) override;
    void beginNameEdit();
    void resized() override;
    void paint(juce::Graphics&) override;
    void paintOverChildren(juce::Graphics&) override;
    void sync();
    void applyAssetDesign();
    void refreshArmState();
    void refreshMidiStatus();
    void refreshMixAutomation(const mrs::Project&,const mrs::Timeline*,mrs::Sample);
    bool isInterestedInDragSource(const SourceDetails&) override;
    void itemDropped(const SourceDetails&) override;
    void itemDragMove(const SourceDetails&) override;
    void itemDragEnter(const SourceDetails& s) override {itemDragMove(s);}
    void itemDragExit(const SourceDetails&) override;
    bool isEditingTrackName() const noexcept { return editingName; }
    bool active() const {if(resizingSends||gain.dragging()||pan.dragging())return true;for(const auto& b:sendButtons)if(b->dragging())return true;return false;}
    std::size_t pluginInsertionAt(juce::Point<int>) const;
    juce::Rectangle<int> pluginDropArea() const {return insertViewport.getBounds();}
    Handle gain,pan{false};
    std::optional<mrs::Id> target,folder;
private:
    const mrs::Track& track() const;
    mutable std::shared_ptr<const mrs::Project> trackSnapshot;
    mrs::Track::Mix adjusted(bool,double) const;
    void preview(bool,double);void commit(bool,double);
    void inputMenu();void insertList();void colorMenu();void openInstrument(juce::Component* anchor=nullptr);
    void syncFolderPresentation();
    juce::TextButton folderToggle,folderMenuButton{"..."};
    std::unique_ptr<juce::Drawable> folderIcon;
    Desktop& owner;
    bool mini{};
    bool dragTitle{},dropBefore{},trackHover{};
    bool volumeAutomationRead{},panAutomationRead{};
    std::optional<std::size_t> pluginHover;
    bool insertDropValid{true};juce::String insertDropMode;
    bool editingName{};
    juce::TextEditor nameEditor;
    void finishNameEdit(bool);
    juce::TextButton mute{"M"},solo{"S"},arm{"R"},monitor{"I"},input{"Input"},
        output{"Out: Master"},sends{"+ Send"},add{"+"},instrument{"Instrument"},piano{""};
    struct AutomationToggleButton final:juce::TextButton {
        std::function<void(juce::Point<int>)> popup;
        void mouseDown(const juce::MouseEvent& e) override{if(e.mods.isPopupMenu()){if(popup)popup(e.getScreenPosition());}else juce::TextButton::mouseDown(e);}
        void mouseUp(const juce::MouseEvent& e) override{if(!e.mods.isPopupMenu())juce::TextButton::mouseUp(e);}
    } automationToggle;
    FreezeButton freeze;
    class ColorField final:public juce::TextButton,private juce::Timer{
    public:
        ColorField();
        std::uint32_t rgb{ObjectPalette::defaultClip};
        juce::String channelName;
        std::function<void()> chooseColor,rename;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;
        void mouseDoubleClick(const juce::MouseEvent&) override;
        void paintButton(juce::Graphics&,bool hover,bool down) override;
    private:
        void timerCallback() override;
    } colorField;
    InsertPowerButton allPower;
    std::vector<std::unique_ptr<MixerInsert>> insertButtons;
    juce::Viewport insertViewport;
    juce::Component insertBody;
    std::vector<std::unique_ptr<SendLevel>> sendButtons;
    std::vector<mrs::Id> sendDestinations;
    juce::Viewport sendViewport;
    juce::Component sendBody;
    juce::Component sendDivider;
    bool resizingSends{};
    int sendDragY{},sendDragHeight{};
    void sendList();
};

class ClipPluginAutomationPanel;
class Arrangement final : public juce::Component, public juce::FileDragAndDropTarget, public juce::DragAndDropTarget, public juce::SettableTooltipClient {
public:
    explicit Arrangement(Desktop&);
    ~Arrangement() override;
    void paint(juce::Graphics&) override;
    void resized() override;
    void rebuild();
    void paintGrid(juce::Graphics&, float top, float bottom, bool labels = false) const;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void focusLost(FocusChangeType) override;
    bool keyPressed(const juce::KeyPress&) override;
    void cancelGesture();
    bool stretchDragging() const {return stretchDrag.has_value();}
    void mouseWheelMove(const juce::MouseEvent&,const juce::MouseWheelDetails&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    bool isInterestedInFileDrag(const juce::StringArray&) override;
    void filesDropped(const juce::StringArray&,int,int) override;
    void fileDragEnter(const juce::StringArray& f,int x,int y) override {fileDragMove(f,x,y);}
    void fileDragMove(const juce::StringArray&,int,int) override;
    void fileDragExit(const juce::StringArray&) override;
    void itemDragEnter(const SourceDetails& s) override {itemDragMove(s);}
    void itemDragMove(const SourceDetails&) override;
    void itemDragExit(const SourceDetails&) override;
    std::vector<juce::Rectangle<float>> midiDropRects() const;
    std::vector<juce::Rectangle<float>> wavDropRects() const;
    std::vector<juce::Rectangle<float>> pendingWavDropRects() const;
    bool isInterestedInDragSource(const SourceDetails&) override;
    void itemDropped(const SourceDetails&) override;
    void zoom(double);void fit();
    void wheel(float,juce::ModifierKeys,float,float);
    juce::Rectangle<float> clipRect(const mrs::Clip&) const;
    juce::Rectangle<float> riffAdaptBadge(const mrs::Project&,const mrs::Clip&,juce::Rectangle<float>) const;
    juce::Rectangle<float> automationBadge(const mrs::Project&,const mrs::Clip&,juce::Rectangle<float>) const;
    void automationMenu(const mrs::Id&,juce::Point<int>);
    void toggleClipAutomation(const mrs::Id&);
    bool clipInCollapsedFolder(const mrs::Clip&) const;
    mrs::Tick displaySpacing() const;
    mrs::Tick snapTick(mrs::Tick) const;
    mrs::Sample snapSample(mrs::Sample) const;
    mrs::Sample snapMotion(mrs::Sample anchor,mrs::Sample delta,
                           const std::set<int>* videoSelection=nullptr,mrs::Sample* guide=nullptr) const;
    mrs::Sample sampleAt(float,bool useSnap=true) const;
    mrs::Sample seekSampleAt(float) const;
    std::optional<mrs::LoopRange> rememberedLoop() const;
    bool selectingLoop() const {return rulerLoop.has_value();}
    int edgeAt(const mrs::Clip&,juce::Point<float>) const;
    std::optional<mrs::Id> clipAt(juce::Point<float>) const;
    void clipMenu(mrs::Id,juce::Point<int>);
    mrs::TranscriptionPlacement transcriptionRange(mrs::Id) const;
    struct AudioRange {mrs::Id clip; mrs::Sample offset{},length{};std::uint64_t revision{};};
    std::optional<AudioRange> selectedAudioRange;
    std::optional<mrs::Clip> rangeSource;
    bool rangeZone(const mrs::Clip&,const juce::MouseEvent&) const;
    mrs::Sample rangePoint(const mrs::Clip&,float x) const;
    int trackAt(float) const;
    int trackY(int) const;
    void rebuildFolderLayout();
    // One presentation row for a folder: a plain header, or the channel of its
    // linked Bus. folderMembers holds the descendant tracks used by the
    // collapsed aggregate preview.
    struct FolderRow {mrs::Folder folder;int y{},depth{},height{36},header{-1},channel{-1};};
    std::vector<FolderRow> folderRows;
    std::vector<std::vector<std::size_t>> folderMembers;
    std::vector<std::unique_ptr<TrackFolderHeader>> folderHeaders;
    std::vector<int> trackPositions, trackDepths;
    struct AutomationRow {
        mrs::Id track; mrs::AutomationKey target;int y{},height{mrs::TrackAutomationLane::default_height};
        juce::String title;float base{},minimum{},maximum{1};bool missing{};
    };
    struct ClipEnvelopeDrag {
        mrs::Id id; mrs::MidiClip original,preview;juce::Rectangle<float> bounds,area;
        juce::Point<float> origin;std::size_t index{},right{};bool curve{},created{};std::optional<mrs::MidiChannelEvent> anchor; mrs::Id sweepOrigin;std::vector<mrs::MidiChannelEvent> group{};
    };
    std::optional<ClipEnvelopeDrag> clipEnvelope;
    std::unique_ptr<ClipPluginAutomationPanel> clipPluginOverlay;
    void updateClipPluginOverlay();
    std::optional<mrs::Id> selectedEnvelopeClip;std::set<std::string> selectedEnvelopePoints;
    std::vector<mrs::MidiChannelEvent> midiAutomationClipboard;
    std::vector<mrs::TrackAutomationPoint> trackAutomationClipboard;
    std::optional<mrs::TrackAutomationTarget> trackAutomationClipboardKind;
    std::optional<int> midiAutomationClipboardKind;
    std::optional<AutomationRow> selectedAutomationRow;std::set<mrs::Tick> selectedAutomationTicks;
    bool deleteSelectedAutomation();bool automationClipboardAction(int action);void clearAutomationSelection(){selectedEnvelopeClip.reset();selectedEnvelopePoints.clear();selectedAutomationRow.reset();selectedAutomationTicks.clear();}
    bool clipEnvelopeDown(const juce::MouseEvent&,bool remove=false,bool hitOnly=false);
    void updateClipEnvelope(const juce::MouseEvent&);
    std::vector<AutomationRow> automationRows;
    struct AutomationDrag { AutomationRow row; mrs::TrackAutomationLane lane,original; std::size_t point{}; float fraction{}; juce::Point<float> origin; bool curve{},created{};std::optional<mrs::TrackAutomationPoint> anchor;std::vector<mrs::TrackAutomationPoint> group{}; };
    struct AutomationResize {AutomationRow row;int originY{},height{};};
    struct AutomationCurveHit {AutomationRow row;std::size_t point{};float fraction{};};
    std::optional<AutomationDrag> automationDrag;
    struct AutomationMarquee {std::optional<AutomationRow> row;std::optional<mrs::Id> clip;std::optional<mrs::MidiAutomationKey> key;juce::Point<float> origin;juce::Rectangle<float> box;std::set<mrs::Tick> ticks{};std::set<std::string> ids{};};
    std::optional<AutomationMarquee> automationMarquee;
    struct PendingAutomationClick { AutomationRow row; juce::Point<float> origin; bool snap; };
    std::optional<PendingAutomationClick> pendingAutomationClick;
    void updateAutomationMarquee(juce::Point<float>);

    std::optional<AutomationResize> automationResize;
    std::optional<AutomationCurveHit> automationHover;
    juce::Point<float> automationPoint(const AutomationRow&,const mrs::TrackAutomationPoint&)const;
    std::optional<std::size_t> automationPointHit(const AutomationRow&,const mrs::TrackAutomationLane&,juce::Point<float>)const;
    std::optional<AutomationCurveHit> automationCurveHit(const AutomationRow&,const mrs::TrackAutomationLane&,juce::Point<float>)const;
    juce::Point<float> automationCurvePosition(const AutomationRow&,const mrs::TrackAutomationLane&,std::size_t,float)const;
    void automationDoubleClick(const juce::MouseEvent&);
    std::optional<AutomationRow> automationRowAt(juce::Point<float>)const;
    mrs::TrackAutomationLane automationLane(const AutomationRow&)const;
    void paintTrackAutomation(juce::Graphics&);
    bool automationMouseDown(const juce::MouseEvent&);
    void updateAutomationDrag(const juce::MouseEvent&);
    void trackAutomationMenu(AutomationRow,juce::Point<int>,std::optional<std::size_t>);
    struct AutomationKnob {AutomationRow row;float fraction{};juce::Point<float> screen;bool captured{},moved{},wasPlaying{};std::shared_ptr<mrs::IProjectStore> project;};
    std::optional<AutomationKnob> automationKnob;
    juce::Rectangle<float> automationKnobRect(const AutomationRow&)const;
    float automationHeaderValue(const AutomationRow&, const mrs::TrackAutomationLane&, float base) const;
    void beginAutomationKnob(AutomationRow,bool capture,juce::Point<float> screen);
    void moveAutomationKnob(juce::Point<float> screen);
    void finishAutomationKnob(bool commit=true);
    void pollAutomationKnob();
    std::vector<juce::Range<int>> collapsedClipBands;
    void syncFolderChannels();
    int contentHeight{},layoutTrackHeight{};
    std::vector<std::unique_ptr<Strip>> rows;
    juce::Component rowsBody;
    double pixelsPerSecond{30},horizontal{};
    float vertical{};
    int trackHeight{128};
    static constexpr int header=165,left=250; // Default all-visible layout (legacy fixtures).
    int headerHeight()const;
    bool laneVisible(int index)const;
    void setLaneVisible(int index,bool visible);
    std::array<std::unique_ptr<juce::Button>,6> laneButtons;
    std::unique_ptr<class MeterTrack> meters;
    std::unique_ptr<class KeyTrack> keys;
    std::unique_ptr<class TempoTrack> tempos;
    std::unique_ptr<class SectionTrack> sections;
    std::unique_ptr<ChordTrack> chords;
    std::unique_ptr<class MarkerTrack> markers;
#ifdef MRS_VIDEO
    std::shared_ptr<class VideoLane> video;
#endif
private:
    Desktop& owner;
    // One bounded latest-request worker; no WAV I/O in drag/paint callbacks.
    struct DropWave {std::uint64_t frames{};std::uint32_t rate{};};
    struct PendingWavDrop {
        std::weak_ptr<mrs::IProjectStore> store;
        std::uint64_t importRevision{};
        std::optional<mrs::Id> target;
        mrs::Sample start{};
        juce::StringArray files;
        std::vector<DropWave> waves;
    };
    std::optional<PendingWavDrop> pendingWavDrop_;
    mutable std::mutex dropMutex;
    std::condition_variable_any dropWake;
    std::jthread dropWorker;
    juce::StringArray pendingDropFiles;
    std::vector<DropWave> dropWaves;
    std::uint64_t dropGeneration{};
    bool dropRequested{};
    juce::StringArray dropFiles;
    std::vector<mrs::MidiPart> dropParts;
    std::optional<juce::Point<int>> dropPoint;
    std::optional<juce::Point<int>> grooveDropPoint;
    std::optional<mrs::Id> araDropClip;
    // Cache per track/snapshot: the miniatures need the same map rows as Drum Grid,
    // but arrangement repaints must not rebuild map rows for every visible clip.
    std::weak_ptr<const mrs::Project> midiPreviewProject;
    std::map<std::string,DrumGridRows> midiPreviewRows;
    std::map<std::string,std::pair<double,std::vector<mrs::MidiNote>>> midiPreviewRiffs;
    std::optional<mrs::Id> midiDropTarget(int y) const;
    mrs::Tick midiDropTick(int x) const;
    struct StretchDrag {
        mrs::Clip original, preview;
        std::shared_ptr<mrs::IProjectStore> store;
        std::uint64_t revision;
        mrs::stretch::Backend backend;
        int edge;
        float originX;
    };
    std::optional<StretchDrag> stretchDrag;
    void updateStretchDrag(float x,bool useSnap);
    std::optional<mrs::Clip> drag;
    std::optional<mrs::Id> dragTrack;
    mrs::Sample dragStart{};
    mrs::Sample trimStart{},trimEnd{},dragSourceFrames{};
    void updateTrim(mrs::Sample delta,bool useSnap);
    bool rulerSeeking{};
    struct RulerLoopDrag {
        std::weak_ptr<mrs::IProjectStore> project;
        float originX;
        mrs::Sample anchor;
        std::optional<mrs::LoopRange> preview;
    };
    std::optional<RulerLoopDrag> rulerLoop;
    std::weak_ptr<mrs::IProjectStore> loopProject;
    std::optional<mrs::LoopRange> customLoop;
    void updateRulerLoop(float x);
    float dragX{},dragY{};
    int trim{};std::vector<mrs::Clip> dragGroup;int dragTrackDelta{};
    std::vector<mrs::Clip> trimPreviews;
    std::map<std::string,mrs::Sample> trimFrames;
    bool copyDrag{},dragMoved{};
    bool shiftRemove{},selectingAudioRange{},transcriptionDrop{};
    mrs::Sample audioRangeAnchor{};
    std::set<std::string> selectionBase;
    struct FadeDrag {
        mrs::Clip original;
        std::shared_ptr<mrs::IProjectStore> store;
        mrs::Sample in{},out{};
        mrs::FadeCurves curves{};
        bool right{},shape{};
        float originY{};
    };
    std::optional<FadeDrag> fadeDrag;
    bool selecting{};juce::Point<float> selectionOrigin;juce::Rectangle<float> selectionBox;
    PlayheadLine playhead;
};

class Browser final : public juce::Component,private juce::FileBrowserListener,private juce::Timer {
public:
    explicit Browser(Desktop&);
    ~Browser() override;
    void showFiles(bool);
    void showAssistant();
    void showLibrary();
    void showGrooves();
    bool hasGrooveDrag() const;
    mrs::Tick grooveDragLength() const;
    bool grooveDragMapMatches(const mrs::Track&) const;
    void grooveDropFeedback(const juce::String&,bool cancel=false);
    void dropGroove(const mrs::Id&,mrs::Tick);
    juce::Component* assistantComponent() const{return assistant.get();}
    void navigate(const juce::File&);
    juce::StringArray selectedSamples() const;
    juce::StringArray selectedLibrarySamples() const;
    bool samplePreviewReady() const {return wantedFile!=juce::File()&&preview.file==wantedFile;}
    void paint(juce::Graphics&) override;
    void resized() override;
    void rebuild();
    void applyAssetDesign();
    juce::TreeView tree;
private:
    friend void wavDrop263Smoke();
    juce::PopupMenu bookmarkMenu();
    void visibilityChanged() override;
    void selectionChanged() override;
    void fileClicked(const juce::File&,const juce::MouseEvent&) override {}
    void fileDoubleClicked(const juce::File& file) override {if(file.isDirectory())navigate(file);}
    void browserRootChanged(const juce::File&) override {}
    void timerCallback() override;
    struct Preview {juce::File file;juce::String info;std::array<float,256> levels{};};
    std::future<Preview> previewWorker;juce::File wantedFile;Preview preview;
    juce::ComboBox locations;std::vector<juce::File> locationPaths;
    juce::Viewport breadcrumbView;juce::Component breadcrumbBody;
    std::vector<std::unique_ptr<juce::TextButton>> crumbs;
    Desktop& owner;
    juce::TextButton scanButton{"Scan VST3..."};
    juce::TextEditor search;
    juce::TextButton vstTab{"VST3"},filesTab{"Files"},parentFolder{"Up"},chooseFolder{"Folder..."};
    juce::TextButton aiTab{"AI"},libraryTab{"Lib"},groovesTab{"Grooves"},bookmarksButton{"Bookmarks"};
    std::unique_ptr<LibraryFoundationPanel> libraryPanel;
    bool libraryVisible{};
    std::unique_ptr<GrooveBrowser> groovePanel;
    bool groovesVisible{};
    std::unique_ptr<juce::Component> assistant;
    bool assistantVisible{};
    juce::TextEditor folderPath;
    juce::TimeSliceThread fileThread{"MR Studio file browser"};
#ifdef MRS_VIDEO
    juce::WildcardFileFilter fileFilter{"*.wav;*.mp3;*.mid;*.midi;*.mp4;*.mov","*","Audio, MIDI and video"};
#else
    juce::WildcardFileFilter fileFilter{"*.wav;*.mp3;*.mid;*.midi","*","Audio and MIDI files"};
#endif
    juce::DirectoryContentsList directory{&fileFilter,fileThread};
    juce::FileTreeComponent fileTree{directory};
    bool filesVisible{};
    std::unique_ptr<juce::TreeViewItem> root;
};
void trackFolderSmoke();
void clipFadeSmoke();
void midiGrooveDropSmoke(const juce::File& fixture);
void trackRenameSmoke();
void mixerPanSmoke();
void wavDrop263Smoke();
void j2Smoke(Desktop&,const juce::File& fixture={});
void j2PluginSmoke(Desktop&,const juce::File&);
void j3Smoke(Desktop&);
void projectHomeSmoke();
#if defined(MRS_PROJECT_IMPORT_UI)
void dawprojectPreviewSmoke(const juce::File& screenshot);
#endif
void liveInterfaceSmoke(const juce::File&);
void controllerScrollSmoke();
void noteEditorLayoutSmoke();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
void pitchEditorSmoke();
#endif
void midi4aSmoke(Desktop&,const juce::File&);
void midi4bSmoke(Desktop&,const juce::File&);
void pianoAuditionSmoke(const juce::File&);
void pianoRoll214Smoke();
void midi4cSmoke(Desktop&,const juce::File&);
void j3AudioSmoke(Desktop&);
void profilingSmoke(Desktop&);
void thuDiagnostic(const juce::File&);
void retirePluginWindow(EditorWindow&);
void retireAraWindow(EditorWindow&);
void retireAraComponent(juce::Component&);
void araEditorSmoke(const juce::File&);
void performAraOperation(Desktop&,const std::function<void()>&);
void presetSelectorSmoke(Desktop&,mrs::Id,mrs::Id,const juce::File&);
void reconnectPluginWindow(EditorWindow&);
void aiPermissionsSmoke(Desktop&);
void aiAssistantSmoke(Desktop&);
void clipStretchSmoke();
std::unique_ptr<juce::Component> makeAiAssistant(Desktop&);
}
