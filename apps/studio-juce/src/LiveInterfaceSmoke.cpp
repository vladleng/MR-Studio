#include "LiveWindowLayout.h"
#include "LiveWorkspace.h"
#include "../../../tests/live_playback_view_checks.hpp"
#include "../../../tests/live_timeline_edit_checks.hpp"
#include "../../../tests/live_clip_edit_checks.hpp"
#include "../../../tests/live_clip_patch_checks.hpp"
#include "../../../tests/live_performance_checks.hpp"
#include "../../../tests/live_performance_edit_checks.hpp"
#include "../../../tests/live_show_value_checks.hpp"
#include "../../../tests/live_patch_checks.hpp"
#include "../../../tests/live_subpatch_checks.hpp"
#include "../../../tests/live_patch_authoring_checks.hpp"
#include "../../../tests/live_edit_protocol_checks.hpp"
#include "../../../tests/live_show_context_import_checks.hpp"
#include "../../../tests/live_studio_one_reader_checks.hpp"
#include "../../../tests/live_studio_one_import_plan_checks.hpp"
#include "ProjectHome.h"
#include "LiveMedia.h"
#include "LiveStudioExportContext.h"
#include <fstream>
#include <windows.h>
#include "../../../tests/live_subpatch_runtime_checks.hpp"

namespace ui {
namespace {
// A manually driven test device: no second engine and no concurrent audio clock.
class LivePlaybackTestDevice final : public mrs::audio::IAudioDevice {
  public:
    inline static unsigned starts{},stops{};
    explicit LivePlaybackTestDevice(int count = 2) : outputs(count) {}
    std::vector<mrs::audio::DeviceInfo> enumerate() override {
        std::vector<std::string> names;
        for (int i = 0; i < outputs; ++i)
            names.push_back("Output " + std::to_string(i + 1));
        return {{0, "Live PCM test", {"Input 1","Input 2"}, names, 32, 2048, 128, -1}};
    }
    void control_panel(int) override {}
    void open(const mrs::audio::DeviceConfig &, std::shared_ptr<mrs::audio::AudioEngine>) override {
        phase = mrs::audio::DevicePhase::open;
    }
    void start() override { ++starts;phase = mrs::audio::DevicePhase::running; }
    void stop() override { ++stops;phase = mrs::audio::DevicePhase::stopped; }
    void close() noexcept override { phase = mrs::audio::DevicePhase::closed; }
    mrs::audio::DeviceStatus status() override { return {phase, 48000, 0, 0, 0, {}}; }

  private:
    int outputs{2};
    mrs::audio::DevicePhase phase{mrs::audio::DevicePhase::closed};
};
void liveCheck(bool condition, const char *text) {
    if (!condition)
        throw std::runtime_error(text);
}
void livePump() {
    const auto deadline = juce::Time::getMillisecondCounter() + 120;
    while (juce::Time::getMillisecondCounter() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        juce::Thread::sleep(1);
    }
}
juce::Component *liveComponent(juce::Component &root, const juce::String &id) {
    if (root.getComponentID() == id)
        return &root;
    for (auto *child : root.getChildren())
        if (auto *found = liveComponent(*child, id))
            return found;
    return nullptr;
}
void livePreview(juce::Component &component, const juce::String &name) {
    for (const float scale : {1.f, 1.25f, 1.5f, 2.f}) {
        auto stream = juce::File::getCurrentWorkingDirectory()
                          .getChildFile("juce-live-interface-" + name + "-" +
                                        juce::String(static_cast<int>(scale * 100)) + ".png")
                          .createOutputStream();
        liveCheck(stream != nullptr, "Live preview stream");
        stream->setPosition(0);
        stream->truncate();
        liveCheck(
            juce::PNGImageFormat().writeImageToStream(
                component.createComponentSnapshot(component.getLocalBounds(), true, scale, juce::SoftwareImageType{}),
                *stream),
            "Live preview export");
    }
}
// Regression for build 390's AudioEngine::state() exception escaping UI refresh.
// No vendor plugins/hardware: a single synthetic callback writer competes with
// the actual Playback, Timeline and Mixer display readers while stopped.
void liveDisplayPollingSmoke(const juce::File& fixture,const juce::File& wave){
    Desktop polling(true,false,true);polling.importLiveShow(fixture);polling.setSize(1200,800);
    polling.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{}, {0,1},1});
    const auto id=polling.liveDocument->interfaceState["currentItem"].toString();
    polling.attachLivePlayback(id,wave);
    const auto deadline=juce::Time::getMillisecondCounter()+5000;
    while(polling.livePlaybackLoading&&juce::Time::getMillisecondCounter()<deadline){
        polling.app.poll();polling.syncLivePlayback();juce::Thread::sleep(1);
    }
    liveCheck(polling.livePlaybackReady(),"Display polling fixture has a real prepared Playback row");
    auto* playbackPanelView=dynamic_cast<LivePlaybackPanel*>(liveComponent(polling,"live-playback-panel"));
    auto* timeline=dynamic_cast<LiveTimeline*>(liveComponent(polling,"live-show-timeline"));
    auto* mixer=dynamic_cast<LiveMixer*>(liveComponent(polling,"live-mixer"));
    liveCheck(playbackPanelView&&timeline&&mixer,"Concurrent display polling uses real Live components");
    playbackPanelView->sync();timeline->refresh();mixer->sync();
    const auto engine=polling.app.engine();
    std::atomic<bool> begin{};
    std::jthread callback([&]{
        std::array<float,256> output{};
        while(!begin.load())std::this_thread::yield();
        for(int block=0;block<50000;++block)engine->process(nullptr,output.data(),128);
    });
    begin=true;
    for(int refresh=0;refresh<300;++refresh){playbackPanelView->sync();timeline->refresh();mixer->sync();}
    callback.join();
    mrs::audio::RealtimeState head;
    liveCheck(engine->try_state(head)&&head.playback==mrs::PlaybackState::stopped,
              "Concurrent display refresh leaves stopped playback intact without an escaping busy-state exception");
}
// #31 Item Editor: native control notifications, scalar Undo and validated commits.
void liveItemEditorCommitSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);
    host.importLiveShow(fixture);
    const auto id = host.liveDocument->interfaceState["currentItem"].toString();
    const auto initial = live::find(host.liveDocument->interfaceState, "items", id);
    liveCheck(initial.isObject(), "#31 Item Editor fixture has a selected item");
    LiveItemEditor editor(host,id);
    auto* name = dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-item-name"));
    auto* key = dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-item-key"));
    auto* tempo = dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-item-tempo"));
    auto* duration = dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-item-duration"));
    auto* meter = dynamic_cast<juce::ComboBox*>(liveComponent(editor,"live-item-meter"));
    liveCheck(name&&key&&tempo&&duration&&meter,"#31 Item Editor exposes native controls");
    const auto originalName = initial["name"].toString();
    const auto beforeRevision = host.liveUiRevision;
    const auto beforeEditRevision = host.liveEdits.mutation;
    name->setText("Draft title",true);
    name->setText("Final item title",true);
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["name"].toString()==originalName &&
              host.liveUiRevision==beforeRevision,
              "#31 Typing must not edit show or clone VST3 state");
    name->onReturnKey();
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["name"].toString()=="Final item title" &&
              host.liveUiRevision==beforeRevision&&host.liveEdits.mutation==beforeEditRevision+1,
              "#31 Item name commits once via scalar Undo");
    host.undoLiveInterface();
    name->onFocusLost();
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["name"].toString()==originalName,
              "#31 Late focus loss cannot redo an undone edit");
    host.undoLiveInterface(true);
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["name"].toString()=="Final item title",
              "#31 Scalar name Redo works");
    key->setText("F#m",true);
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["key"].toString()!="F#m",
              "#31 Key draft stays local");
    key->onReturnKey();
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["key"].toString()=="F#m",
              "#31 Key commits through scalar Undo");
    key->setText("Bb",true);
    key->onFocusLost();
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["key"].toString()=="Bb",
              "#31 Key focus loss commits exactly once");
    bool oversizedKeyRejected=false;
    try { host.setLiveItemTextProperty(id,"key",juce::String::repeatedString("Z",25)); }
    catch (const std::exception&) { oversizedKeyRejected=true; }
    liveCheck(oversizedKeyRejected &&
              live::find(host.liveDocument->interfaceState,"items",id)["key"].toString()=="Bb",
              "#31 Key length guard rejects invalid metadata without mutating show");
    const auto originalTempo = static_cast<double>(live::find(host.liveDocument->interfaceState,"items",id)["tempo"]);
    tempo->setText("401",true);
    tempo->onReturnKey();
    liveCheck(static_cast<double>(live::find(host.liveDocument->interfaceState,"items",id)["tempo"])==originalTempo,
              "#31 Invalid BPM does not mutate the show");
    tempo->setText("146",true);
    liveCheck(static_cast<double>(live::find(host.liveDocument->interfaceState,"items",id)["tempo"])==originalTempo,
              "#31 Tempo draft stays local until confirmed");
    tempo->onReturnKey();
    liveCheck(static_cast<double>(live::find(host.liveDocument->interfaceState,"items",id)["tempo"])==146.,
              "#31 Tempo commit validates musical state");
    host.undoLiveInterface();
    liveCheck(static_cast<double>(live::find(host.liveDocument->interfaceState,"items",id)["tempo"])==originalTempo,
              "#31 Tempo Undo restores BPM");
    duration->setText("75",true);
    duration->onReturnKey();
    liveCheck(static_cast<double>(live::find(host.liveDocument->interfaceState,"items",id)["duration"])==75.,
              "#31 Duration commits only on finish");
    meter->setText("3/4",juce::sendNotificationSync);
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["meter"].toString()=="3/4",
              "#31 Meter uses validated selection commit");
    const auto savePath=fixture.getSiblingFile("item-editor-commit.mrlive");
    host.saveFile(savePath);
    const auto loaded=LiveDocument::read(savePath);
    const auto saved=live::find(loaded.interfaceState,"items",id);
    liveCheck(saved["name"].toString()=="Final item title" && saved["key"].toString()=="Bb" &&
              static_cast<double>(saved["duration"])==75. &&
              saved["meter"].toString()=="3/4",
              "#31 Name/Key/Duration/Meter survive Save/Reopen");
    savePath.deleteFile();
}
// #31 Organizer: prove no per-keystroke model/Undo edit, scalar commits,
// Undo/Redo, validation and persisted task/root workflow metadata.
void liveOrganizerCommitSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);
    host.importLiveShow(fixture);
    const auto id=host.liveDocument->interfaceState["currentItem"].toString();
    juce::String taskId;
    host.editLiveInterface("Organizer test setup",[&](auto& state) {
        live::array(live::map(live::performance(state),"itemTasks"),id).clear();
        taskId=live::addTask(state,id,{},"Original organizer title");
    });
    const auto task=[&]() {
        const auto values=live::tasks(host.liveDocument->interfaceState,id);
        if(const auto* rows=values.getArray())
            for(const auto& row:*rows)
                if(row["id"].toString()==taskId)return row;
        return juce::var();
    };
    LiveItemEditor editor(host,id);
    editor.setVisible(true);
    auto* title=dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-organizer-title-"+taskId));
    auto* percent=dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-organizer-progress-"+taskId));
    auto* status=dynamic_cast<LiveStatusBox*>(liveComponent(editor,"live-organizer-status-"+taskId));
    liveCheck(title&&percent&&status,"#31 Organizer task controls are native and discoverable");
    const auto before=host.liveUiRevision;
    const auto beforeEdit=host.liveEdits.mutation;
    title->setText("Typing draft",true);
    title->setText("Confirmed task title",true);
    liveCheck(task()["title"].toString()=="Original organizer title"&&host.liveUiRevision==before,
              "#31 Task title draft must not change show or Undo per keystroke");
    title->onReturnKey();
    liveCheck(task()["title"].toString()=="Confirmed task title"&&host.liveUiRevision==before&&host.liveEdits.mutation==beforeEdit+1,
              "#31 Task title commit uses scalar Undo exactly once");
    host.undoLiveInterface();
    title->onFocusLost();
    liveCheck(task()["title"].toString()=="Original organizer title",
              "#31 Task focus loss cannot overwrite Undo");
    host.undoLiveInterface(true);
    liveCheck(task()["title"].toString()=="Confirmed task title",
              "#31 Task title Redo restores value");
    const auto beforeProgress=host.liveUiRevision;
    percent->setText("42",true);
    liveCheck(static_cast<double>(task()["progress"])==0.&&host.liveUiRevision==beforeProgress,
              "#31 Task progress remains local while editing");
    percent->onReturnKey();
    liveCheck(static_cast<double>(task()["progress"])==42.,
              "#31 Task progress commits on Return");
    host.undoLiveInterface();
    percent->onFocusLost();
    liveCheck(static_cast<double>(task()["progress"])==0.,
              "#31 Task percent stale focus loss cannot overwrite Undo");
    host.undoLiveInterface(true);
    liveCheck(static_cast<double>(task()["progress"])==42.,
              "#31 Task percent Redo restores value");
    status->setSelectedId(4,juce::sendNotificationSync); // Wip
    liveCheck(task()["status"].toString()=="Wip",
              "#31 Task status updates via scalar commit");
    bool invalidTitle=false,invalidProgress=false;
    try {host.setLiveOrganizerField(id,taskId,"title",juce::String::repeatedString("X",121));}
    catch(const std::exception&){invalidTitle=true;}
    try {host.setLiveOrganizerField(id,taskId,"progress",101.);}
    catch(const std::exception&){invalidProgress=true;}
    liveCheck(invalidTitle&&invalidProgress&&task()["title"].toString()=="Confirmed task title"&&
              static_cast<double>(task()["progress"])==42.,
              "#31 Organizer rejects invalid metadata without mutation");
    const auto savedPath=fixture.getSiblingFile("organizer-commit.mrlive");
    host.saveFile(savedPath);
    const auto loaded=LiveDocument::read(savedPath);
    const auto entries=live::tasks(loaded.interfaceState,id);
    bool persisted=false;
    if(const auto* rows=entries.getArray())
        for(const auto& row:*rows)
            if(row["id"].toString()==taskId)
                persisted=row["title"].toString()=="Confirmed task title"&&
                    static_cast<double>(row["progress"])==42.&&row["status"].toString()=="Wip";
    liveCheck(persisted,"#31 Organizer task values survive Save/Reopen");
    savedPath.deleteFile();
    // Workflow root fields have independent scalar commits as well.
    Desktop rootHost(true,false,true);
    rootHost.importLiveShow(fixture);
    const auto rootId=rootHost.liveDocument->interfaceState["currentItem"].toString();
    rootHost.editLiveInterface("Clear test workflow tasks",[&](auto& state) {
        auto map=state["performance"]["itemTasks"];
        if(map.isObject())map.getDynamicObject()->removeProperty(juce::Identifier(rootId));
    });
    LiveItemEditor rootCard(rootHost,rootId);
    auto* rootProgress=dynamic_cast<juce::TextEditor*>(liveComponent(rootCard,"live-item-progress"));
    auto* rootPriority=dynamic_cast<juce::ComboBox*>(liveComponent(rootCard,"live-item-priority"));
    auto* rootStatus=dynamic_cast<LiveStatusBox*>(liveComponent(rootCard,"live-item-status"));
    liveCheck(rootProgress&&rootPriority&&rootStatus&&rootProgress->isEnabled(),
              "#31 Root workflow controls available without child tasks");
    const auto initialWorkflow=live::workflow(rootHost.liveDocument->interfaceState,rootId);
    const auto previousStatus=initialWorkflow["status"].toString();
    const auto originalProgress=live::progress(rootHost.liveDocument->interfaceState,rootId);
    const int nextProgress=originalProgress==63?64:63;
    const int nextPriority=initialWorkflow["priority"].toString()=="P1"?2:1;
    const int nextStatus=previousStatus=="Wait"?4:2;
    const auto changedStatus=nextStatus==4?juce::String("Wip"):juce::String("Wait");
    const auto changedPriority=nextPriority==2?juce::String("P2"):juce::String("P1");
    const auto rootBefore=rootHost.liveUiRevision;
    rootProgress->setText(juce::String(nextProgress),true);
    liveCheck(live::progress(rootHost.liveDocument->interfaceState,rootId)==originalProgress&&
              rootHost.liveUiRevision==rootBefore,
              "#31 Root workflow progress draft stays local");
    rootProgress->onFocusLost();
    liveCheck(live::progress(rootHost.liveDocument->interfaceState,rootId)==nextProgress,
              "#31 Root workflow progress commits once");
    rootPriority->setSelectedId(nextPriority,juce::sendNotificationSync);
    rootStatus->setSelectedId(nextStatus,juce::sendNotificationSync);
    const auto workflow=live::workflow(rootHost.liveDocument->interfaceState,rootId);
    liveCheck(workflow["priority"].toString()==changedPriority&&
              workflow["status"].toString()==changedStatus&&
              static_cast<double>(workflow["progress"])==nextProgress,
              "#31 Root status/priority commits do not overwrite progress");
    rootHost.undoLiveInterface();
    liveCheck(live::workflow(rootHost.liveDocument->interfaceState,rootId)["status"].toString()==previousStatus,
              "#31 Root workflow Undo restores status");
    rootHost.undoLiveInterface(true);
    liveCheck(live::workflow(rootHost.liveDocument->interfaceState,rootId)["status"].toString()==changedStatus,
              "#31 Root workflow Redo restores status");
    bool invalidRoot=false;
    try {rootHost.setLiveOrganizerField(rootId,{},"progress",-3.);}
    catch(const std::exception&){invalidRoot=true;}
    liveCheck(invalidRoot&&live::progress(rootHost.liveDocument->interfaceState,rootId)==nextProgress,
              "#31 Invalid root progress leaves workflow intact");
    const auto rootSave=fixture.getSiblingFile("organizer-root-commit.mrlive");
    rootHost.saveFile(rootSave);
    const auto rootLoad=LiveDocument::read(rootSave);
    liveCheck(live::workflow(rootLoad.interfaceState,rootId)["status"].toString()==changedStatus&&
              live::progress(rootLoad.interfaceState,rootId)==nextProgress,
              "#31 Workflow root Save/Reopen preserves committed values");
    rootSave.deleteFile();
}
// Fast Organizer structural Undo and Item edits must not
// replace the whole show (and its VST3 snapshots) on routine UI actions.
void liveOrganizerStructuralAndSharedItemSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);
    host.importLiveShow(fixture);
    const auto id=host.liveDocument->interfaceState["currentItem"].toString();
    // Keep this tree-view interaction deterministic: a newly appended row in
    // the large imported fixture can be outside the TreeView's visible range.
    host.editLiveInterface("Organizer structural smoke setup",[&](auto& state) {
        auto taskMap=state["performance"]["itemTasks"];
        if(taskMap.isObject())
            taskMap.getDynamicObject()->removeProperty(juce::Identifier(id));
    });
    const auto showChannels=host.liveDocument->interfaceState["channels"];
    const int initial=live::tasks(host.liveDocument->interfaceState,id).size();
    const auto revision=host.liveUiRevision;
    const auto editRevision=host.liveEdits.mutation;
    host.editLiveOrganizerTasks(id,"add");
    auto rows=live::tasks(host.liveDocument->interfaceState,id);
    liveCheck(rows.size()==initial+1&&host.liveUiRevision==revision&&host.liveEdits.mutation==editRevision+1&&
              host.liveDocument->interfaceState["channels"].getArray()==showChannels.getArray(),
              "#31 Fast add-root applies one small Undo and retains untouched VST3/channel state");
    const auto rootTask=rows[rows.size()-1]["id"].toString();
    LiveItemEditor editor(host,id);
    // JUCE TreeView creates TaskRow controls only once the host is visible.
    // Match liveOrganizerCommitSmoke: do not inspect a hidden test tree.
    editor.setVisible(true);
    auto* childButton=dynamic_cast<juce::TextButton*>(
        liveComponent(editor,"live-organizer-add-"+rootTask));
    liveCheck(childButton&&static_cast<bool>(childButton->onClick),
              "#31 Organizer exposes clickable add-child row action");
    childButton->onClick();
    rows=live::tasks(host.liveDocument->interfaceState,id);
    const auto childTask=rows[rows.size()-1]["id"].toString();
    liveCheck(rows.size()==initial+2&&rows[rows.size()-1]["parent"].toString()==rootTask,
              "#31 Fast add-child retains correct parent ID");
    host.undoLiveInterface();
    liveCheck(live::tasks(host.liveDocument->interfaceState,id).size()==initial+1,
              "#31 Add-child Undo restores task list");
    host.undoLiveInterface(true);
    liveCheck(live::tasks(host.liveDocument->interfaceState,id).size()==initial+2,
              "#31 Add-child Redo restores task list");
    host.editLiveOrganizerTasks(id,"remove",rootTask);
    liveCheck(live::tasks(host.liveDocument->interfaceState,id).size()==initial,
              "#31 Removing parent removes descendants without touching other tasks");
    host.undoLiveInterface();
    liveCheck(live::tasks(host.liveDocument->interfaceState,id).size()==initial+2,
              "#31 Parent removal Undo restores entire branch");
    host.undoLiveInterface(true);
    liveCheck(live::tasks(host.liveDocument->interfaceState,id).size()==initial,
              "#31 Parent removal Redo removes branch");
    const auto* rootAfter=host.liveDocument->interfaceState["channels"].getArray();
    liveCheck(rootAfter==showChannels.getArray(),"#31 Task add/remove never clones full show");
    juce::String alternateEntry;
    host.editLiveInterface("Second setlist shares the Item", [&](auto& state) {
        auto list=live::object();
        live::put(list,"id","shared-item-encore");
        live::put(list,"name","Encore");
        live::put(list,"entries",juce::Array<juce::var>{});
        live::array(state,"setlists").add(list);
        auto entry=live::object();
        alternateEntry=live::freshId();
        live::put(entry,"id",alternateEntry);
        live::put(entry,"itemId",id);
        live::array(list,"entries").add(entry);
    });
    const auto sharedChannels=host.liveDocument->interfaceState["channels"];
    const LiveLayout reference;
    LiveSetlist browser(host,true,reference.defaults["itemCardLayout"]);
    const auto oldTitle=live::find(host.liveDocument->interfaceState,"items",id)["name"].toString();
    const auto nextTitle=oldTitle+" (shared)";
    host.setLiveItemTextProperty(id,"name",nextTitle);
    browser.refresh();
    const auto* browserCard=liveComponent(browser,"live-browser-"+id);
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["name"].toString()==nextTitle&&
              host.liveDocument->interfaceState["channels"].getArray()==sharedChannels.getArray()&&
              browserCard&&browserCard->getName()==nextTitle&&
              !liveComponent(editor,"live-item-save-for-all"),
              "#499 Item rename uses the working row and the editor has no snapshot action");
    host.undoLiveInterface();
    liveCheck(live::find(host.liveDocument->interfaceState,"items",id)["name"].toString()==oldTitle,
              "#499 Undo restores the previous Item name");
    host.undoLiveInterface(true);
    const auto path=fixture.getSiblingFile("organizer-structure-save.mrlive");
    host.saveFile(path);
    const auto reloaded=LiveDocument::read(path);
    const auto secondList=live::find(reloaded.interfaceState,"setlists","shared-item-encore");
    liveCheck(live::find(secondList,"entries",alternateEntry)["itemId"].toString()==id&&
              live::tasks(reloaded.interfaceState,id).size()==initial&&
              live::find(reloaded.interfaceState,"items",id)["name"].toString()==nextTitle&&
              !juce::JSON::parse(path.loadFileAsString())["interface"].hasProperty("library"),
              "#499 Organizer and working Item survive Save/Reopen without snapshots");
    path.deleteFile();
    // Template remains six logical tasks and one Undo despite a nested pair.
    Desktop templateHost(true,false,true);
    templateHost.importLiveShow(fixture);
    const auto templateItem=templateHost.liveDocument->interfaceState["currentItem"].toString();
    const auto templateBefore=live::tasks(templateHost.liveDocument->interfaceState,templateItem).size();
    templateHost.editLiveOrganizerTasks(templateItem,"template");
    liveCheck(live::tasks(templateHost.liveDocument->interfaceState,templateItem).size()==templateBefore+6,
              "#31 Organizer template creates all six tasks in one operation");
    templateHost.undoLiveInterface();
    liveCheck(live::tasks(templateHost.liveDocument->interfaceState,templateItem).size()==templateBefore,
              "#31 Organizer template Undo restores original tasks");
    templateHost.undoLiveInterface(true);
    liveCheck(live::tasks(templateHost.liveDocument->interfaceState,templateItem).size()==templateBefore+6,
              "#31 Organizer template Redo restores original hierarchy");
}
// #31 fix7 — Notes sizing/latency and name-only Section/Chord fast Undo.
void liveNotesAndMusicalNameSmoke(const juce::File& fixture) {
    const auto settleStartup=[](Desktop& host) {
        // Desktop's first timer tick binds the current Setlist entry and may
        // activate its prepared Playback. Both legitimately advance the UI
        // revision. Capture Notes/card baselines only after that startup work.
        host.syncLivePlayback();
        const auto deadline=juce::Time::getMillisecondCounter()+5000;
        while(host.livePlaybackLoading&&juce::Time::getMillisecondCounter()<deadline) {
            livePump();
            host.syncLivePlayback();
        }
        liveCheck(!host.livePlaybackLoading,"#31 Notes/musical fixture completes Playback startup");
        livePump(); // Let the real workspace refresh its initial cards.
    };
    // The Notes and musical-lane regressions use independent Desktop sessions.
    // Reserve separate destinations; remove them only after both owners die.
    struct SavedShows {
        juce::File notes, musical;
        ~SavedShows() { notes.deleteFile(); musical.deleteFile(); }
    } savedShows{
        fixture.getSiblingFile("notes-musical-names-fix9-"+juce::Uuid().toString()+".mrlive"),
        fixture.getSiblingFile("sections-chords-fix9-"+juce::Uuid().toString()+".mrlive")
    };
    Desktop notesHost(true,false,true);
    notesHost.importLiveShow(fixture);
    settleStartup(notesHost);
    const auto itemId=notesHost.liveDocument->interfaceState["currentItem"].toString();
    const auto notesChannels=notesHost.liveDocument->interfaceState["channels"];
    const auto structure=notesHost.liveUiRevision;
    auto* list=dynamic_cast<LiveSetlist*>(liveComponent(notesHost,"live-setlist"));
    liveCheck(list!=nullptr,"#31 Notes fixture has real Setlist cards");
    list->refresh();
    juce::String entryId;
    for(const auto &entry:*live::activeSetlist(notesHost.liveDocument->interfaceState)["entries"].getArray())
        if(entry["itemId"].toString()==itemId){entryId=entry["id"].toString();break;}
    juce::Component::SafePointer<juce::Component> card(liveComponent(*list,"live-entry-"+entryId));
    liveCheck(card!=nullptr,"#31 Notes fixture captures a Setlist card");
    LiveItemEditor editor(notesHost,itemId);
    editor.setVisible(true);
    auto* notes=dynamic_cast<juce::TextEditor*>(liveComponent(editor,"live-item-notes"));
    liveCheck(notes!=nullptr&&notes->getWidth()>100,"#31 Notes editor has a measurable width");
    notes->setText("short",true);
    livePump();
    const int shortHeight=notes->getHeight();
    const int compactEditorHeight=editor.getHeight();
    liveCheck(shortHeight>=30&&shortHeight<=90,
              "#31 One-line Notes remains compact without unnecessary blank space");
    notes->setText("line one\nline two\nline three",true);
    livePump();
    const int threeLines=notes->getHeight();
    liveCheck(threeLines>=shortHeight&&threeLines<=180,
              "#31 Notes height follows three real lines, not a huge stale layout");
    juce::String longer;
    for(int i=0;i<18;++i)longer+="One line of the longer note "+juce::String(i)+"\n";
    notes->setText(longer,true);
    livePump();
    liveCheck(notes->getHeight()>threeLines&&editor.getHeight()>compactEditorHeight,
              "#31 Notes grows to longer wrapped paragraphs");
    notes->setText("short",true);
    livePump();
    liveCheck(notes->getHeight()==shortHeight,
              "#31 Notes contracts to one line after removing longer text");
    notesHost.setLiveItemNotes(itemId,"cached notes #1");
    notesHost.setLiveItemNotes(itemId,"cached notes #2");
    liveCheck(notesHost.liveCachedEditBytes()==live::editJsonBytes(notesHost.liveDocument->interfaceState)&&
              notesHost.liveDocument->interfaceState["channels"].getArray()==notesChannels.getArray(),
              "#31 Consecutive Notes updates retain exact budget and share untouched VST3/channel state");
    list->refresh();
    if(notesHost.liveUiRevision!=structure)
        throw std::runtime_error(("#31 Notes typing changed structural UI revision: before="+
            juce::String(static_cast<juce::int64>(structure))+", after="+
            juce::String(static_cast<juce::int64>(notesHost.liveUiRevision))).toStdString());
    liveCheck(card&&liveComponent(*list,"live-entry-"+entryId)==card.getComponent(),
              "#31 Notes typing preserves the original Setlist card");
    const auto prevRevision=notesHost.liveNotesRevision;
    notesHost.undoLiveInterface();
    liveCheck(notesHost.liveNotesRevision>prevRevision&&
              notesHost.liveCachedEditBytes()==live::editJsonBytes(notesHost.liveDocument->interfaceState),
              "#31 Notes Undo updates the shared byte budget without a structural refresh");
    const auto undone=live::find(notesHost.liveDocument->interfaceState,"items",itemId)["notes"].toString();
    notes->onFocusLost();
    liveCheck(live::find(notesHost.liveDocument->interfaceState,"items",itemId)["notes"].toString()==undone,
              "#31 Late Notes focus loss cannot reapply text after Undo");
    notesHost.undoLiveInterface(true);
    livePump();
    liveCheck(notes->getText()==live::find(notesHost.liveDocument->interfaceState,"items",itemId)["notes"].toString(),
              "#31 Separate Notes revision mirrors Redo into the editor");
    notesHost.saveFile(savedShows.notes);
    const auto reopened=LiveDocument::read(savedShows.notes);
    liveCheck(live::find(reopened.interfaceState,"items",itemId)["notes"].toString()==
                  live::find(notesHost.liveDocument->interfaceState,"items",itemId)["notes"].toString(),
              "#31 Notes text persists after Save/Open");
    const auto folded=live::playbackExpanded(notesHost.liveDocument->interfaceState);
    notesHost.setLivePlaybackStemsExpanded(!folded);
    notesHost.setLiveItemNotes(itemId,"Notes remain dirty after fold round trip");
    notesHost.setLivePlaybackStemsExpanded(folded);
    liveCheck(notesHost.liveDirty,
              "#31 Fold clean baseline cannot erase a newer Notes dirty state");
    liveCheck(notesHost.liveCachedEditBytes()==live::editJsonBytes(notesHost.liveDocument->interfaceState),
              "#31 Fold updates the same exact document byte budget as Notes");
    notesHost.setLiveItemNotes(itemId,"Short");
    liveCheck(notesHost.liveCachedEditBytes()==live::editJsonBytes(notesHost.liveDocument->interfaceState),
              "#31 Shrinking Notes updates the shared budget with a local delta");
    notesHost.setLiveItemNotes(itemId,"Short plus a growing note rebuilds the exact cache after fold");
    liveCheck(notesHost.liveCachedEditBytes()==live::editJsonBytes(notesHost.liveDocument->interfaceState),
              "#31 Growing Notes retains the exact JSON size budget after fold");
    Desktop musicalHost(true,false,true);
    musicalHost.importLiveShow(fixture);
    const auto musicalId=musicalHost.liveDocument->interfaceState["currentItem"].toString();
    musicalHost.editLiveInterface("Name-only smoke fixture",[&](auto& state) {
        live::put(live::require(state,"items",musicalId),"sections",juce::Array<juce::var>());
        live::put(live::map(live::performance(state),"chords"),musicalId,
                  juce::Array<juce::var>());
        live::setMusicalRows(state,musicalId,live::MusicalLane::sections,
            live::newMusicalSpan(state,musicalId,live::MusicalLane::sections,0.,16.,"Verse"));
        live::setMusicalRows(state,musicalId,live::MusicalLane::chords,
            live::newMusicalSpan(state,musicalId,live::MusicalLane::chords,0.,4.));
    });
    settleStartup(musicalHost);
    const auto sec=live::musicalRows(musicalHost.liveDocument->interfaceState,musicalId,
        live::MusicalLane::sections)[0]["id"].toString();
    const auto chord=live::musicalRows(musicalHost.liveDocument->interfaceState,musicalId,
        live::MusicalLane::chords)[0]["id"].toString();
    const auto musicalChannels=musicalHost.liveDocument->interfaceState["channels"];
    const auto revision=musicalHost.liveUiRevision;
    const auto musicalEdits=musicalHost.liveEdits.mutation;
    LiveMusicalEditor sectionEditor(musicalHost,musicalId,live::MusicalLane::sections,sec);
    auto* secName=dynamic_cast<juce::TextEditor*>(liveComponent(sectionEditor,"live-musical-name"));
    liveCheck(secName&&!liveComponent(sectionEditor,"live-musical-apply"),
              "#31 Unified Section editor exposes name without Apply");
    secName->setText("New Intro",true);
    livePump();
    const auto sectionRow=[&] {return live::spanById(live::musicalRows(
        musicalHost.liveDocument->interfaceState,musicalId,live::MusicalLane::sections),sec);};
    liveCheck(sectionRow()["name"].toString()=="New Intro" &&
              musicalHost.liveUiRevision==revision&&musicalHost.liveEdits.mutation==musicalEdits+1&&
              musicalHost.liveDocument->interfaceState["channels"].getArray()==musicalChannels.getArray(),
              "#31 Section typing immediately changes name through one scalar Undo");
    musicalHost.undoLiveInterface();
    liveCheck(sectionRow()["name"].toString()=="Verse","#31 Section rename Undo");
    musicalHost.undoLiveInterface(true);
    liveCheck(sectionRow()["name"].toString()=="New Intro","#31 Section rename Redo");
    LiveMusicalEditor chordEditor(musicalHost,musicalId,live::MusicalLane::chords,chord);
    auto* chordName=dynamic_cast<juce::TextEditor*>(liveComponent(chordEditor,"live-musical-name"));
    liveCheck(chordName&&!liveComponent(chordEditor,"live-musical-apply"),
              "#31 Unified Chord editor exposes symbol without Apply");
    chordName->setText("Dm9",true);
    livePump();
    const auto chordRow=[&] {return live::spanById(live::musicalRows(
        musicalHost.liveDocument->interfaceState,musicalId,live::MusicalLane::chords),chord);};
    liveCheck(chordRow()["symbol"].toString()=="Dm9"&&
              musicalHost.liveDocument->interfaceState["channels"].getArray()==musicalChannels.getArray(),
              "#31 Chord typing immediately changes symbol without cloning show");
    musicalHost.undoLiveInterface();
    liveCheck(chordRow()["symbol"].toString()=="Am","#31 Chord rename Undo");
    musicalHost.undoLiveInterface(true);
    liveCheck(chordRow()["symbol"].toString()=="Dm9","#31 Chord rename Redo");
    const auto colorBefore=sectionRow()["color"].toString();
    const auto startBefore=sectionRow()["start"],lengthBefore=sectionRow()["length"];
    auto* swatch=dynamic_cast<juce::TextButton*>(liveComponent(sectionEditor,"live-musical-color-green"));
    liveCheck(swatch!=nullptr,"#31 Section has visible named color swatches");
    swatch->onClick();
    liveCheck(sectionRow()["color"].toString()=="green" &&
              live::sameShowValue(startBefore,sectionRow()["start"])&&
              live::sameShowValue(lengthBefore,sectionRow()["length"])&&
              musicalHost.liveDocument->interfaceState["channels"].getArray()==musicalChannels.getArray() &&
              musicalHost.liveCachedEditBytes()==live::editJsonBytes(musicalHost.liveDocument->interfaceState),
              "#31 Color click applies a scalar edit, preserves bounds and exact size cache");
    musicalHost.undoLiveInterface();
    liveCheck(sectionRow()["color"].toString()==colorBefore,"#31 Section color Undo");
    musicalHost.undoLiveInterface(true);
    liveCheck(sectionRow()["color"].toString()=="green","#31 Section color Redo");
    auto* chordSwatch=dynamic_cast<juce::TextButton*>(liveComponent(chordEditor,"live-musical-color-red"));
    liveCheck(chordSwatch!=nullptr,"#31 Chord has the same color swatches");
    chordSwatch->onClick();
    liveCheck(chordRow()["color"].toString()=="red","#31 Chord color applies immediately");
    musicalHost.undoLiveInterface();
    liveCheck(chordRow()["color"].toString()=="blue","#31 Chord color Undo");
    musicalHost.undoLiveInterface(true);
    liveCheck(chordRow()["color"].toString()=="red","#31 Chord color Redo");
    auto* bounds=dynamic_cast<juce::TextEditor*>(liveComponent(chordEditor,"live-musical-end"));
    liveCheck(bounds!=nullptr,"#31 Unified Chord editor retains bounds");
    const auto chordLength=chordRow()["length"];
    bounds->setText("0",false);bounds->onReturnKey();
    liveCheck(live::sameShowValue(lengthBefore,sectionRow()["length"])&&
              live::sameShowValue(chordLength,chordRow()["length"]),
              "#31 Invalid bounds are rejected without changing musical spans");
    bool invalidColorRejected=false;
    try{musicalHost.setLiveMusicalColor(musicalId,sec,true,"invalid");}
    catch(const std::exception&){invalidColorRejected=true;}
    liveCheck(invalidColorRejected&&sectionRow()["color"].toString()=="green",
              "#31 Invalid palette token leaves show unchanged");
    musicalHost.setLiveMusicalName(musicalId,sec,true,"External edit");
    auto* staleSwatch=dynamic_cast<juce::TextButton*>(liveComponent(sectionEditor,"live-musical-color-blue"));
    liveCheck(staleSwatch!=nullptr,"#31 Stale editor has a palette target");
    staleSwatch->onClick();
    liveCheck(sectionRow()["name"].toString()=="External edit"&&sectionRow()["color"].toString()=="green",
              "#31 Stale unified editor cannot overwrite a concurrent event edit");
    musicalHost.setLiveMusicalName(musicalId,sec,true,"New Intro");
    bool invalidRejected=false;
    try {musicalHost.setLiveMusicalName(musicalId,sec,true,"");}
    catch(const std::exception&) {invalidRejected=true;}
    liveCheck(invalidRejected&&sectionRow()["name"].toString()=="New Intro",
              "#31 Blank Section names are rejected without mutation");
    musicalHost.saveFile(savedShows.musical);
    liveCheck(notesHost.documentFile()==savedShows.notes &&
              musicalHost.documentFile()==savedShows.musical &&
              savedShows.notes.existsAsFile() && savedShows.musical.existsAsFile(),
              "#31 Independent Notes and musical sessions own distinct saved Shows");
    const auto musicalReopened=LiveDocument::read(savedShows.musical);
    liveCheck(live::spanById(live::musicalRows(musicalReopened.interfaceState,musicalId,
                  live::MusicalLane::sections),sec)["name"].toString()=="New Intro"&&
              live::spanById(live::musicalRows(musicalReopened.interfaceState,musicalId,
                  live::MusicalLane::chords),chord)["symbol"].toString()=="Dm9"&&
              live::spanById(live::musicalRows(musicalReopened.interfaceState,musicalId,
                  live::MusicalLane::sections),sec)["color"].toString()=="green"&&
              live::spanById(live::musicalRows(musicalReopened.interfaceState,musicalId,
                  live::MusicalLane::chords),chord)["color"].toString()=="red",
              "#31 Section/Chord names and colors persist after Save/Open");
}
// #31 edit protocol integration: mixed scalar paths share one budget and keep
// unrelated view objects stable. Runtime/Core operations retain their own path.
void liveEditArchitectureSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);host.importLiveShow(fixture);
    const auto id=host.liveDocument->interfaceState["currentItem"].toString();
    host.editLiveInterface("Edit architecture fixture",[&](auto& state){
        live::put(live::require(state,"items",id),"notes","");
        auto opaque=live::object();live::put(opaque,"preset",juce::String::repeatedString("P",1024*1024));
        live::put(state,"auditOpaque",opaque);
    });
    host.syncLivePlayback();livePump();
    liveCheck(!host.livePlaybackLoading,"#31 Architecture fixture completes startup before edit counters");
    auto* list=dynamic_cast<LiveSetlist*>(liveComponent(host,"live-setlist"));
    liveCheck(list!=nullptr,"#31 Architecture fixture has Setlist");list->refresh();
    juce::String entry;
    for(const auto& row:*live::activeSetlist(host.liveDocument->interfaceState)["entries"].getArray())
        if(row["itemId"].toString()==id){entry=row["id"].toString();break;}
    juce::Component::SafePointer<juce::Component> card(liveComponent(*list,"live-entry-"+entry));
    liveCheck(card!=nullptr,"#31 Architecture fixture captures a real card");
    const auto channels=host.liveDocument->interfaceState["channels"];
    const auto opaque=host.liveDocument->interfaceState["auditOpaque"];
    host.setLiveItemNotes(id,"Warm budget");
    const auto fullMeasures=host.liveFullSizeMeasures;
    const auto structure=host.liveUiRevision;
    const auto timeline=host.liveEdits.timeline;
    for(int i=0;i<50;++i)host.setLiveItemNotes(id,"Audit Notes "+juce::String(i));
    host.setLiveItemTextProperty(id,"name","Architecture test item");
    host.setLiveOrganizerField(id,{},"status","Done");
    list->refresh();
    liveCheck(host.liveFullSizeMeasures==fullMeasures&&host.liveUiRevision==structure&&host.liveEdits.timeline==timeline,
              "#31 Warm Notes/name/workflow edits do not remeasure the show or rebuild Timeline");
    liveCheck(card&&liveComponent(*list,"live-entry-"+entry)==card.getComponent()&&
              host.liveDocument->interfaceState["channels"].getArray()==channels.getArray()&&
              host.liveDocument->interfaceState["auditOpaque"].getDynamicObject()==opaque.getDynamicObject(),
              "#31 Metadata edits retain Setlist controls, channel and opaque object identity");
    host.setLivePresentation("backToStart",true);
    host.setLivePlaybackStemsExpanded(!live::playbackExpanded(host.liveDocument->interfaceState));
    liveCheck(host.liveCachedEditBytes()==live::editJsonBytes(host.liveDocument->interfaceState),
              "#31 Mixed Notes/workflow/presentation share an exact JSON byte budget");
    host.undoLiveInterface();host.undoLiveInterface(true);
    liveCheck(host.liveCachedEditBytes()==live::editJsonBytes(host.liveDocument->interfaceState),
              "#31 Presentation Undo/Redo retains the exact mixed-edit budget");
    const auto count=host.liveLocalPatchApplications;
    host.setLiveItemNotes(id,live::find(host.liveDocument->interfaceState,"items",id)["notes"].toString());
    liveCheck(host.liveLocalPatchApplications==count,"#31 No-op edit creates no transaction or notification");
    const auto stale=live::valuePatch(host.liveDocument->interfaceState,{"items",live::EditStep::id(id),"notes"},"Wrong document");
    liveCheck(!host.applyLiveValuePatch(stale,live::EditImpact::notes,true,host.liveDocumentGeneration+1)&&
              host.liveLocalPatchApplications==count,"#31 Wrong document generation cannot apply a local action");
    const auto saved=fixture.getSiblingFile("edit-architecture-fix9.mrlive");host.saveFile(saved);
    const auto loaded=LiveDocument::read(saved);
    liveCheck(live::find(loaded.interfaceState,"items",id)["notes"].toString()=="Audit Notes 49"&&
              live::find(loaded.interfaceState,"items",id)["name"].toString()=="Architecture test item"&&
              static_cast<bool>(loaded.interfaceState["performance"]["backToStart"]),
              "#31 Mixed local edits survive Save/Open");
    saved.deleteFile();
}
void livePerformanceModeSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);host.importLiveShow(fixture);
    host.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{}, {0,1},1});
    host.editLiveInterface("Performance mode payload fixture",[&](auto& state){
        auto opaque=live::object();live::put(opaque,"state",juce::String::repeatedString("M",2*1024*1024));
        live::put(state,"auditOpaque",opaque);
        live::performance(state).getDynamicObject()->removeProperty("modes");
    });
    host.syncLivePlayback();
    const auto deadline=juce::Time::getMillisecondCounter()+5000;
    while(host.livePlaybackLoading&&juce::Time::getMillisecondCounter()<deadline){host.syncLivePlayback();juce::Thread::sleep(1);}
    const auto id=host.liveDocument->interfaceState["currentItem"].toString();
    const auto section=live::find(host.liveDocument->interfaceState,"items",id)["sections"][0]["id"].toString();
    const auto before=host.liveDocument->interfaceState;
    const auto channels=before["channels"],opaque=before["auditOpaque"];
    host.setLiveItemNotes(id,"Warm performance edit byte budget");
    const auto original=host.liveDocument->interfaceState;
    const auto measures=host.liveFullSizeMeasures,structure=host.liveUiRevision,layout=host.liveEdits.timeline;
    const auto applications=host.liveLocalPatchApplications;
    host.setLivePerformanceMode(id,id,mrs::PerformanceMode::stop);
    host.setLivePerformanceMode(id,section,mrs::PerformanceMode::loop);
    liveCheck(live::itemPerformanceMode(host.liveDocument->interfaceState,id)==mrs::PerformanceMode::stop&&
              live::itemPerformanceMode(host.liveDocument->interfaceState,section)==mrs::PerformanceMode::loop&&
              host.liveLocalPatchApplications==applications+2,
              "#31 Item and Section modes use typed local Undo transactions");
    liveCheck(host.liveFullSizeMeasures==measures&&host.liveUiRevision==structure&&host.liveEdits.timeline==layout&&
              host.liveDocument->interfaceState["channels"].getArray()==channels.getArray()&&
              host.liveDocument->interfaceState["auditOpaque"].getDynamicObject()==opaque.getDynamicObject(),
              "#31 Mode changes do not clone opaque/channel state, rescan the show or rebuild Timeline");
    host.undoLiveInterface();host.undoLiveInterface();
    liveCheck(live::sameShowValue(original,host.liveDocument->interfaceState),
              "#31 Mode Undo restores exact legacy absence of the modes container");
    host.undoLiveInterface(true);host.undoLiveInterface(true);
    const auto saved=fixture.getSiblingFile("performance-mode-fix14.mrlive");host.saveFile(saved);
    const auto loaded=LiveDocument::read(saved);saved.deleteFile();
    liveCheck(live::itemPerformanceMode(loaded.interfaceState,id)==mrs::PerformanceMode::stop&&
              live::itemPerformanceMode(loaded.interfaceState,section)==mrs::PerformanceMode::loop,
              "#31 Item and Section modes survive Save/Open");
    const auto afterSaveMeasures=host.liveFullSizeMeasures;
    host.setLivePerformanceMode(id,section,mrs::PerformanceMode::normal);
    liveCheck(!host.liveDocument->interfaceState["performance"]["modes"].hasProperty(juce::Identifier(section))&&
              !host.liveCachedEditBytes()&&host.liveFullSizeMeasures==afterSaveMeasures,
              "#31 Normal removes the override after Save without rescanning a shrinking document");
    host.setLivePerformanceMode(id,section,mrs::PerformanceMode::loop);
    liveCheck(host.liveCachedEditBytes()==live::editJsonBytes(host.liveDocument->interfaceState)&&
              host.liveFullSizeMeasures==afterSaveMeasures+1,
              "#31 The next growing mode edit rebuilds the exact cold byte budget once");
    host.setLivePerformanceMode(id,section,mrs::PerformanceMode::normal);
    liveCheck(host.liveCachedEditBytes()==live::editJsonBytes(host.liveDocument->interfaceState),
              "#31 Warm Normal removal keeps the shared byte budget exact");
    const auto noOp=host.liveLocalPatchApplications;
    host.setLivePerformanceMode(id,section,mrs::PerformanceMode::normal);
    liveCheck(host.liveLocalPatchApplications==noOp,"#31 Re-selecting Normal creates no Undo or UI notification");
    host.setLivePerformanceMode(id,id,mrs::PerformanceMode::normal);host.syncLivePlayback();
    std::array<float,256> output{};
    const auto render=[&]{host.app.engine()->process(nullptr,output.data(),128);};
    host.app.play();render();const auto playing=host.liveDocument->interfaceState;
    bool rejected=false;try{host.setLivePerformanceMode(id,id,mrs::PerformanceMode::loop);}catch(const std::exception&){rejected=true;}
    liveCheck(rejected&&live::sameShowValue(playing,host.liveDocument->interfaceState),
              "#31 Active mode edit during Play is rejected before model/history publication");
    host.app.pause();render();host.setLivePerformanceMode(id,id,mrs::PerformanceMode::stop);
    host.app.play();render();rejected=false;
    try{host.undoLiveInterface();}catch(const std::exception&){rejected=true;}
    liveCheck(rejected&&live::itemPerformanceMode(host.liveDocument->interfaceState,id)==mrs::PerformanceMode::stop,
              "#31 Mode Undo during Play retains the same transport guard");
    host.app.stop();render();
}
// #435: preserve the old document, copy all native references, use content
// identity across imports, and keep the new Show independent on disk.
void liveManagedMediaSmoke(const juce::File& wave) {
    liveCheck(live::mediaPathLabel("CON","Item")=="_CON"&&live::mediaPathLabel("A/B:C?","Item")=="A_B_C_"&&
              live::mediaPathLabel("...","Item")=="Item"&&live::mediaPathLabel("Song. ","Item")=="Song",
              "Windows-safe readable media labels");
    const auto root=wave.getParentDirectory().getChildFile("managed-media-"+juce::Uuid().toString());
    liveCheck(root.createDirectory().wasOk(),"Create managed media test root");
    const auto one=root.getChildFile("source-a").getChildFile("Drums.wav");
    const auto alias=root.getChildFile("source-a").getChildFile("Alias.wav");
    const auto two=root.getChildFile("source-b").getChildFile("Drums.wav");
    liveCheck(one.getParentDirectory().createDirectory().wasOk()&&two.getParentDirectory().createDirectory().wasOk()&&
              wave.copyFileTo(one)&&wave.copyFileTo(alias)&&wave.copyFileTo(two),"Independent WAV fixtures");
    {
        std::fstream changed(live::mediaFsPath(two),std::ios::in|std::ios::out|std::ios::binary);
        changed.seekp(44);changed.put(1);changed.put(2);
        liveCheck(changed.good(),"Change one PCM sample for collision test");
    }
    {
        Desktop host(true,false,true);
        const auto request=root.getChildFile("Original.mrlive");
        host.createLive(request);
        const auto show=host.documentFile();
        liveCheck(host.liveDocument->managedMedia&&LiveDocument::read(show).managedMedia&&
                  show.getSiblingFile("Media").isDirectory()&&!show.getSiblingFile("Mixdown").exists(),
                  "New native Show has explicit ownership and no Studio Mixdown folder");
        juce::String first,second;
        host.editLiveInterface("Two managed Items",[&](auto& state){
            first=live::addItem(state,"Original name");second=live::addItem(state,"Other");
        });
        host.attachLivePlayback(first,one);
        const auto firstFile=juce::File(live::playback(host.liveDocument->interfaceState,first)["file"].toString());
        liveCheck(firstFile.existsAsFile()&&firstFile.getParentDirectory()==show.getSiblingFile("Media").getChildFile("Original name")&&firstFile.getFileName()=="Drums.wav"&&firstFile!=one,
                  "Imported WAV is owned by Show");
        host.attachLivePlayback(second,alias);
        liveCheck(live::playback(host.liveDocument->interfaceState,second)["file"].toString()==firstFile.getFullPathName(),
                  "Same bytes with a different name are reused across imports");
        host.attachLivePlayback(first,two);
        const auto secondFile=juce::File(live::playback(host.liveDocument->interfaceState,first)["file"].toString());
        liveCheck(secondFile!=firstFile&&secondFile.getParentDirectory()==firstFile.getParentDirectory()&&secondFile.getFileName()=="Drums (2).wav"&&secondFile.existsAsFile()&&firstFile.existsAsFile(),
                  "Different bytes with the same name cannot overwrite an existing asset");
        host.undoLiveInterface();
        liveCheck(live::playback(host.liveDocument->interfaceState,first)["file"].toString()==firstFile.getFullPathName()&&secondFile.existsAsFile(),
                  "Undo restores binding without destructively deleting WAVs");
        host.undoLiveInterface(true);
        host.editLiveInterface("Rename Item",[&](auto& state){live::put(live::require(state,"items",first),"name","Renamed");});
        // Exported stems retain their working trim and gain on replacement.
        juce::String exported;
        host.editLiveInterface("Exported Item",[&](auto& state){exported=live::addItem(state,"Exported");});
        host.attachLivePlayback(exported,one);
        host.editLiveInterface("Export identity and working settings",[&](auto& state){
            auto row=live::playback(state,exported);
            live::put(row,"exportedStemId","stable-source-track");
            live::put(row,"gain",-8.);
            live::put(row,"trimEnd",.5);
        });
        host.attachLivePlayback(exported,two);
        const auto exportedBinding=[&]{
            return live::playback(host.liveDocument->interfaceState,exported);
        };
        liveCheck(exportedBinding()["file"].toString()==secondFile.getFullPathName()&&
                  static_cast<double>(exportedBinding()["gain"])==-8.&&
                  static_cast<double>(exportedBinding()["trimEnd"])==.5,
                  "Exported stem replacement preserves working trim and gain");
        host.undoLiveInterface();
        liveCheck(exportedBinding()["file"].toString()==firstFile.getFullPathName(),
                  "Undo restores exported stem binding");
        host.undoLiveInterface(true);
        liveCheck(exportedBinding()["file"].toString()==secondFile.getFullPathName(),
                  "Redo restores replacement stem binding");
        // WAV shorter than half a second, too short for the authored working trim.
        const auto shorter=root.getChildFile("Short.wav");
        liveCheck(one.copyFileTo(shorter),"Copy WAV for extent conflict");
        {
            constexpr std::uint32_t bytes=80000;
            std::fstream header(live::mediaFsPath(shorter),std::ios::in|std::ios::out|std::ios::binary);
            const auto u32=[&](std::uint32_t n){for(unsigned i=0;i<4;++i)header.put(static_cast<char>((n>>(8*i))&255));};
            header.seekp(4);u32(36+bytes);header.seekp(40);u32(bytes);
            liveCheck(header.good(),"Write short WAV header");
            header.close();
            std::filesystem::resize_file(live::mediaFsPath(shorter),44+bytes);
        }
        const auto beforeConflict=host.liveDocument->signature();
        bool extentRejected=false;
        try {host.attachLivePlayback(exported,shorter);} catch(const std::exception&) {extentRejected=true;}
        liveCheck(extentRejected&&host.liveDocument->signature()==beforeConflict&&
                  exportedBinding()["file"].toString()==secondFile.getFullPathName(),
                  "Short replacement cannot invalidate the working trim");
        host.saveFile(show);
        const auto originalBytes=show.loadFileAsString();
        const auto original=LiveDocument::read(show);
        const auto raw=juce::JSON::parse(originalBytes);
        const auto stored=live::playback(raw["interface"],first)["file"].toString();
        liveCheck(!juce::File::isAbsolutePath(stored)&&stored.startsWith("Media")&&
                  live::playback(original.interfaceState,first)["file"].toString()==secondFile.getFullPathName(),
                  "Rename and Save keep stable Item and portable media identity");
        const auto copyRequest=root.getChildFile("Copy.mrlive");
        host.saveLiveAs(copyRequest);
        const auto copy=host.documentFile();
        // Save As must transfer ownership to the copy, releasing the original.
        // Different named Shows may coexist, but a failed open must not
        // silently release the current session's lease.
        {
            Desktop peer(true,false,true);
            peer.openFile(show);
            liveCheck(peer.documentFile()==show&&host.documentFile()==copy,
                      "Save As releases the original Show and permits two distinct sessions");
            const auto copyBytes=copy.loadFileAsString();
            bool competingCopyRejected=false;
            try { peer.openFile(copy); } catch(const std::exception& error) {
                competingCopyRejected=juce::String::fromUTF8(error.what()).contains("Show is open or being exported");
            }
            liveCheck(competingCopyRejected&&peer.documentFile()==show&&host.documentFile()==copy&&
                      copy.loadFileAsString()==copyBytes&&show.loadFileAsString()==originalBytes,
                      "An occupied target does not replace the current Show or modify either file");
            bool originalStillOwned=false;
            try { live::LiveShowLease probe(show); } catch(const std::exception& error) {
                originalStillOwned=juce::String::fromUTF8(error.what()).contains("Show is open or being exported");
            }
            liveCheck(originalStillOwned,"Rejected Open keeps the previous Show lease");
            peer.newLiveShow();
            live::LiveShowLease released(show);
            liveCheck(released.matches(show),"New Show releases the previous named Show lease");
        }
        const auto read=LiveDocument::read(copy);
        const auto copied=juce::File(live::playback(read.interfaceState,first)["file"].toString());
        const auto copiedExported=live::playback(read.interfaceState,exported);
        liveCheck(copiedExported["exportedStemId"].toString()=="stable-source-track"&&
                  copiedExported["file"].toString()==copied.getFullPathName()&&
                  static_cast<double>(copiedExported["gain"])==-8.,
                  "Save As preserves the exported identity, shared media and working mix");
        liveCheck(copy!=show&&read.managedMedia&&copied!=secondFile&&
                  copied.getParentDirectory()==copy.getSiblingFile("Media").getChildFile("Renamed")&&
                  mrs::sha256_file(live::mediaFsPath(copied))==mrs::sha256_file(live::mediaFsPath(secondFile))&&
                  show.loadFileAsString()==originalBytes&&firstFile.existsAsFile()&&one.existsAsFile()&&two.existsAsFile(),
                  "Save As owns working media and leaves the original Show and files intact");
        // Legacy sources can be unavailable. Fail without changing the
        // original model, without a published partial Show, and retry safely.
        auto missing=original.clone();
        auto missingRow=live::playback(missing.interfaceState,second);
        live::put(missingRow,"file",root.getChildFile("missing.wav").getFullPathName());
        const auto before=missing.signature();
        const auto failRequest=root.getChildFile("Failed.mrlive");
        bool rejected=false;
        try { (void)live::writeManagedShowCopy(missing,failRequest); } catch(const std::exception&) { rejected=true; }
        liveCheck(rejected&&before==missing.signature()&&show.loadFileAsString()==originalBytes&&
                  !root.getChildFile("Failed").exists(),
                  "Failed Save As rolls back copied files and never publishes a partial Show");
        // Legacy v2 is still a normal external-reference Show. Open and
        // ordinary Save do not claim its directory or copy anything.
        auto legacy=original.clone();legacy.managedMedia=false;
        auto firstLegacyRow=live::playback(legacy.interfaceState,first),secondLegacyRow=live::playback(legacy.interfaceState,second);
        live::put(firstLegacyRow,"file",two.getFullPathName());
        live::put(secondLegacyRow,"file",alias.getFullPathName());
        const auto legacyFile=root.getChildFile("Legacy.mrlive");
        auto legacyJson=legacy.json(legacyFile);
        auto legacyState=legacyJson["interface"];
        auto obsolete=legacyState.clone();
        live::put(live::require(legacyState,"items",first),"notes","Latest working notes");
        auto workingStem=live::playback(legacyState,first);
        live::put(workingStem,"gain",-9.);
        live::put(workingStem,"trimEnd",.5);
        live::put(live::require(obsolete,"items",first),"name","Old snapshot name");
        auto obsoleteStem=live::playback(obsolete,first);
        live::put(obsoleteStem,"file",one.getRelativePathFrom(legacyFile.getParentDirectory()));
        live::put(obsolete,"items",juce::Array<juce::var>{live::find(obsolete,"items",first)});
        live::put(live::map(legacyState,"library"),first,juce::JSON::toString(obsolete,true,17));
        liveCheck(legacyFile.replaceWithText(juce::JSON::toString(legacyJson,false,17)), "Write old v2 fixture");
        host.openFile(legacyFile);
        liveCheck(!host.liveDocument->managedMedia&&!legacyFile.getSiblingFile("Media").exists()&&
                  live::find(host.liveDocument->interfaceState,"items",first)["name"].toString()=="Renamed"&&
                  live::find(host.liveDocument->interfaceState,"items",first)["notes"].toString()=="Latest working notes"&&
                  static_cast<double>(live::playback(host.liveDocument->interfaceState,first)["gain"])==-9.&&
                  static_cast<double>(live::playback(host.liveDocument->interfaceState,first)["trimEnd"])==.5&&
                  live::playback(host.liveDocument->interfaceState,first)["file"].toString()==two.getFullPathName(),
                  "Open legacy Show without in-place migration");
        host.saveFile(legacyFile);
        const auto legacyBytes=legacyFile.loadFileAsString();
        liveCheck(!LiveDocument::read(legacyFile).managedMedia&&!legacyFile.getSiblingFile("Media").exists()&&
                  !juce::JSON::parse(legacyBytes)["interface"].hasProperty("library")&&one.existsAsFile(),
                  "Ordinary legacy Save does not migrate");
        host.saveLiveAs(root.getChildFile("Legacy Copy.mrlive"));
        const auto legacyCopy=host.documentFile();
        const auto migrated=LiveDocument::read(legacyCopy);
        const auto migratedFile=juce::File(live::playback(migrated.interfaceState,first)["file"].toString());
        liveCheck(migrated.managedMedia&&migratedFile.isAChildOf(legacyCopy.getSiblingFile("Media"))&&
                  migratedFile.existsAsFile()&&legacyFile.loadFileAsString()==legacyBytes&&two.existsAsFile(),
                  "Only Save As creates portable copy of legacy Show, preserving original");
        host.newLiveShow();
        const auto moved=root.getChildFile("Moved");
        liveCheck(copy.getParentDirectory().moveFileTo(moved),"Move complete Show directory");
        const auto reopened=LiveDocument::read(moved.getChildFile(copy.getFileName()));
        liveCheck(reopened.managedMedia&&juce::File(live::playback(reopened.interfaceState,first)["file"].toString()).isAChildOf(moved.getChildFile("Media")),
                  "Moved project resolves owned WAV relative to new directory");
    }
    {
        Desktop host(true,false,true);
        host.createLive(root.getChildFile("Delete fixture.mrlive"));
        const auto show=host.documentFile();
        juce::String a,b,c;
        host.editLiveInterface("Delete fixture Items",[&](auto& state){
            a=live::addItem(state,"Shared original");b=live::addItem(state,"Shared reference");
            c=live::addItem(state,"Unique stems");
            live::addTask(state,a,{},"Remove Organizer task");
            live::insertEntry(state,a);live::insertEntry(state,a);live::insertEntry(state,b);
            const auto firstList=state["activeSetlist"];
            auto secondList=live::object();const auto listId=live::freshId();
            live::put(secondList,"id",listId);live::put(secondList,"name","Second list");
            live::put(secondList,"entries",juce::Array<juce::var>());
            live::array(state,"setlists").add(secondList);
            live::put(state,"activeSetlist",listId);live::insertEntry(state,a);
            live::put(state,"activeSetlist",firstList);
        });
        host.attachLivePlayback(a,one);host.attachLivePlayback(b,alias);host.attachLivePlayback(c,two);
        const auto shared=juce::File(live::playback(host.liveDocument->interfaceState,a)["file"].toString());
        const auto unique=juce::File(live::playback(host.liveDocument->interfaceState,c)["file"].toString());
        liveCheck(shared.existsAsFile()&&unique.existsAsFile()&&shared!=unique&&
                  live::playback(host.liveDocument->interfaceState,b)["file"].toString()==shared.getFullPathName(),
                  "#438 Delete fixture shares one WAV");
        bool rejected=false;try{host.deleteLiveItem(a);}catch(const std::exception&){rejected=true;}
        liveCheck(rejected&&shared.existsAsFile()&&live::find(host.liveDocument->interfaceState,"items",a).isObject(),
                  "#438 Unsaved deletion is refused without changing media");
        host.saveFile(show);
        host.deleteLiveItem(a);
        const auto after=LiveDocument::read(show);
        liveCheck(!live::find(after.interfaceState,"items",a).isObject()&&
                  after.interfaceState["performance"]["itemTasks"][juce::Identifier(a)].isVoid()&&
                  shared.existsAsFile()&&unique.existsAsFile()&&!host.liveUndo.canUndo(),
                  "#438 Delete removes Item and Organizer but preserves shared WAV");
        for(const auto& list:*after.interfaceState["setlists"].getArray())
            for(const auto& entry:*list["entries"].getArray())
                liveCheck(entry["itemId"].toString()!=a,"#438 All Setlist occurrences removed");
        // Verify authorization separately from actual filesystem deletion.
        // The temp root can use a Windows short-name alias.
        const auto canonicalUnique=live::mediaJuceFile(std::filesystem::canonical(live::mediaFsPath(unique)));
        liveCheck(live::safeStudioRetiredFile(show,unique),
                  ("#438 Owned WAV must pass path validation: "+unique.getFullPathName()+
                   " canonical="+canonicalUnique.getFullPathName()).toRawUTF8());
        auto afterUnique=after.interfaceState.clone();live::eraseBrowserItem(afterUnique,c);
        const auto retirement=live::studioRetirementPlan(show,afterUnique,{unique,shared,one});
        liveCheck(retirement.size()==1&&retirement.front()==unique,
                  "#438 Retirement plan authorizes only the unused owned WAV, not shared/external files");
        host.deleteLiveItem(c);
        liveCheck(!unique.exists(),
                  ("#438 Unique WAV removed: "+unique.getFullPathName()+"; "+host.message).toRawUTF8());
        liveCheck(!unique.getParentDirectory().exists(),
                  ("#438 Empty owned directory removed: "+unique.getParentDirectory().getFullPathName()+"; "+host.message).toRawUTF8());
        liveCheck(shared.existsAsFile(),"#438 Unique Item deletion preserves shared WAV");
        host.deleteLiveItem(b);
        liveCheck(!shared.exists(),("#438 Last reference retires shared WAV: "+host.message).toRawUTF8());
        liveCheck(!shared.getParentDirectory().exists(),("#438 Last empty directory removed: "+host.message).toRawUTF8());
        liveCheck(LiveDocument::read(show).interfaceState["items"].size()==0&&one.existsAsFile()&&two.existsAsFile(),
                  "#438 Last Item removed from saved Show; external originals survive");
    }
    liveCheck(root.deleteRecursively(),"Clean managed media fixtures");
}
void liveImportedAudioSelectionSmoke(const juce::File& fixture,const juce::File& wave) {
    const auto importedWave=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("import-audio-source",".wav",false);
    liveCheck(wave.copyFileTo(importedWave),"Import test WAV copy created");
    Desktop importing(true,false,true);importing.importLiveShow(fixture);importing.setSize(1200,800);
    importing.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{}, {0,1},1});
    const auto items=importing.liveDocument->interfaceState["items"];
    const auto targetId=items[0]["id"].toString(),otherId=items[1]["id"].toString();
    const auto settle=[&](const juce::String& id){
        importing.selectLiveItem(id);
        const auto until=juce::Time::getMillisecondCounter()+5000;
        while((importing.livePlaybackLoading||importing.liveDocument->interfaceState["currentItem"].toString()!=id)&&juce::Time::getMillisecondCounter()<until)livePump();
        liveCheck(importing.liveDocument->interfaceState["currentItem"].toString()==id&&!importing.livePlaybackLoading,
                  ("Imported audio Item remains selectable: "+importing.livePreloadError).toRawUTF8());
    };
    settle(otherId);importing.attachLivePlayback(targetId,importedWave);
    importing.editLiveInterface("Import existing-audio fixture",[&](auto& state){
        auto item=live::require(state,"items",targetId);live::put(item,"tempo",400.);live::put(item,"meter","1/4");
        auto region=live::object();live::put(region,"id","existing-region");live::put(region,"start",0.);
        live::put(region,"offset",0.);live::put(region,"length",1.);
        live::setPlaybackRegions(state,targetId,{},juce::Array<juce::var>{region});
    });
    const auto scanFor=[&](double bpm){
        live::StudioOneShowScan scan;live::ShowContextSong song;song.sourceItemOrdinal=0;
        song.sourceItemTitle="Imported attributes";song.sourceMeter="1/4";song.bpm=bpm;song.lengthBars=128.;scan.items.push_back(song);return scan;
    };
    const auto configure=[&](LiveStudioOneImportDialog& dialog){
        auto* selected=dynamic_cast<juce::ToggleButton*>(liveComponent(dialog,"live-show-import-item-0"));
        auto* destination=dynamic_cast<juce::ComboBox*>(liveComponent(dialog,"live-show-import-target"));
        juce::ToggleButton* tempoControl=nullptr;
        for(auto* child:dialog.getChildren())if(auto* toggle=dynamic_cast<juce::ToggleButton*>(child);toggle&&toggle->getButtonText()=="Tempo")tempoControl=toggle;
        liveCheck(selected&&destination&&tempoControl,"Import test controls exist");selected->onClick();
        destination->setSelectedId(3,juce::dontSendNotification);destination->onChange();
        tempoControl->setToggleState(true,juce::dontSendNotification);tempoControl->onClick();
        for(auto* child:dialog.getChildren())if(auto* toggle=dynamic_cast<juce::ToggleButton*>(child);toggle&&toggle->getButtonText()=="Length (bars)"){
            toggle->setToggleState(true,juce::dontSendNotification);toggle->onClick();
        }
    };
    const auto waitPreview=[&](LiveStudioOneImportDialog& dialog){
        auto* preview=dynamic_cast<juce::TextEditor*>(liveComponent(dialog,"live-show-import-preview-text"));
        return preview->getText();
    };
    const auto before=importing.liveDocument->interfaceState.clone();
    {
        const auto offline=importedWave.getSiblingFile(importedWave.getFileName()+".offline");
        liveCheck(importedWave.moveFileTo(offline),"Import fixture media taken offline");
        LiveStudioOneImportDialog preview(importing,scanFor(20.),"synthetic.show");configure(preview);
        const auto result=waitPreview(preview);
        auto* apply=dynamic_cast<juce::Button*>(liveComponent(preview,"live-show-import-apply"));
        const bool restored=offline.moveFileTo(importedWave);
        liveCheck(result.contains("VALIDATED")&&apply->isEnabled()&&
                  restored&&live::sameShowValue(before,importing.liveDocument->interfaceState),
                  ("Slower tempo and longer Item preview remains available with offline unchanged WAV: "+result).toRawUTF8());
    }
    {
        LiveStudioOneImportDialog stale(importing,scanFor(300.),"synthetic.show");configure(stale);
        importing.setLiveItemNotes(otherId,"External edit during import preview");
        auto* apply=dynamic_cast<juce::Button*>(liveComponent(stale,"live-show-import-apply"));apply->onClick();
        liveCheck(!apply->isEnabled()&&waitPreview(stale).contains("show changed"),"Stale import cannot commit after another edit");
    }
    importing.undoLiveInterface();
    liveCheck(live::sameShowValue(before,importing.liveDocument->interfaceState),"Cancelled/stale preview preserves original show and Undo");
    {
        LiveStudioOneImportDialog cancelled(importing,scanFor(300.),"synthetic.show");configure(cancelled);
    }
    importing.pollLivePreflightJobs();
    settle(targetId); // Failed preview must not make the existing Item unselectable.
    const auto beforeGood=importing.liveDocument->interfaceState.clone();
    const auto beforeRegions=live::playbackStemLayouts(beforeGood,targetId,48000).front().regions;
    {
        LiveStudioOneImportDialog accepted(importing,scanFor(20.),"synthetic.show");configure(accepted);waitPreview(accepted);
        auto* apply=dynamic_cast<juce::Button*>(liveComponent(accepted,"live-show-import-apply"));
        liveCheck(apply->isEnabled(),"Compatible existing-WAV attribute import is enabled");apply->onClick();
    }
    importing.syncLivePlayback();
    const auto importedRegions=live::playbackStemLayouts(importing.liveDocument->interfaceState,targetId,48000).front().regions;
    liveCheck(static_cast<double>(live::find(importing.liveDocument->interfaceState,"items",targetId)["tempo"])==20.&&
              importedRegions&&beforeRegions&&importedRegions->size()==beforeRegions->size()&&
              importedRegions->front().length==beforeRegions->front().length&&importedRegions->front().offset==beforeRegions->front().offset&&
              importedRegions->front().start==beforeRegions->front().start,
              "Import applies slower musical tempo and preserves exact source samples without stretching");
    settle(otherId);const auto focus=importing.liveTimelineFocusRevision;settle(targetId);
    liveCheck(importing.liveTimelineFocusRevision>focus&&importing.project()->time.tempos.front().bpm==20.&&
              importing.project()->clips.front().length==beforeRegions->front().length,
              "Valid imported audio Item activates with its new tempo and publishes focus");
    liveCheck(live::performanceEndBars(importing.liveDocument->interfaceState,targetId,0.)==128.&&
              128.*live::playbackSecondsPerBar(importing.liveDocument->interfaceState,targetId)>1.,
              "Long imported Item keeps its musical end beyond the WAV");
    importing.undoLiveInterface();liveCheck(live::sameShowValue(beforeGood,importing.liveDocument->interfaceState),"One Undo restores all imported attributes");
    importing.undoLiveInterface(true);importing.syncLivePlayback();
    const auto saved=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("imported-audio-check",".mrlive",false);
    importing.saveFile(saved);const auto reopened=LiveDocument::read(saved);saved.deleteFile();
    liveCheck(live::sameShowValue(reopened.interfaceState,importing.liveDocument->interfaceState),"Imported audio Item round-trips Save/Open");
    // Old already-imported documents have no stored clock. Do not guess their
    // old tempo or rewrite their attributes/trim; unavailable source is silence.
    importing.editLiveInterface("Legacy imported audio fixture",[&](auto& state){
        auto regions=live::storedPlaybackRegions(state,targetId,live::playback(state,targetId));
        for(auto& region:*regions.getArray()){
            region.getDynamicObject()->removeProperty("audioSecondsPerBar");live::put(region,"length",2.);
        }
    });
    importing.syncLivePlayback();settle(otherId);settle(targetId);
    liveCheck(importing.project()->clips.size()==1&&importing.project()->clips.front().length==48000&&
              importing.project()->time.tempos.front().bpm==20.,
              "Already imported legacy Item remains selectable with source-bounded audio and unchanged attributes");
    importedWave.deleteFile();
}
void liveSelectionRefreshSmoke(const juce::File& fixture,const juce::File& wave){
    Desktop navigation(true,false,true);navigation.importLiveShow(fixture);navigation.setSize(1200,800);
    navigation.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{}, {0,1},1});
    const auto values=navigation.liveDocument->interfaceState["items"];
    const auto first=values[0]["id"].toString(),second=values[1]["id"].toString(),third=values[2]["id"].toString();
    navigation.selectLiveItem(third);navigation.attachLivePlayback(first,wave);navigation.attachLivePlayback(second,wave);
    // Valid show limits: a one-second WAV spans seven 1/4 bars at 400 BPM.
    navigation.editLiveInterface("Cold waveform geometry fixture",[&](auto& state){
        for(const auto& id:{first,second,third}){auto item=live::require(state,"items",id);live::put(item,"bars",1.);live::put(item,"tempo",400.);live::put(item,"meter","1/4");live::setItemView(state,id,"scale",128.);}
    });navigation.syncLivePlayback();
    {
        LiveTimeline cold(navigation);cold.setSize(640,700);cold.refresh();
        auto* viewport=dynamic_cast<juce::Viewport*>(cold.getChildComponent(0));
        if(!viewport)for(auto* child:cold.getChildren())if(auto* candidate=dynamic_cast<juce::Viewport*>(child))viewport=candidate;
        liveCheck(viewport!=nullptr,"Cold timeline has a viewport");
        const auto deadline=juce::Time::getMillisecondCounter()+5000;
        while(cold.itemBounds(third).getX()<1000&&juce::Time::getMillisecondCounter()<deadline){cold.refresh();juce::Thread::sleep(1);}
        liveCheck(cold.itemBounds(third).getX()>1000,"Delayed WAV metadata expands preceding items");
        liveCheck(viewport->getViewArea().intersects(cold.itemBounds(third)),
                  "Waveform reflow keeps the selected entry visible instead of revealing a middle item");
        auto* body=viewport->getViewedComponent();const auto target=cold.itemBounds(second);
        viewport->setViewPosition(juce::jmax(0,target.getX()-12),0);
        const auto time=juce::Time::getCurrentTime();const juce::Point<float> point{static_cast<float>(target.getX()+60),16.f};
        body->mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,body,body,time,point,time,1,false));
        const auto clickDeadline=juce::Time::getMillisecondCounter()+5000;
        while(navigation.liveDocument->interfaceState["currentItem"].toString()!=second&&juce::Time::getMillisecondCounter()<clickDeadline)livePump();
        cold.refresh();
        liveCheck(navigation.liveDocument->interfaceState["currentItem"].toString()==second&&viewport->getViewArea().intersects(cold.itemBounds(second)),
                  "Timeline header click activates and reveals the clicked entry after asynchronous reflow");
    }
    auto* list=dynamic_cast<LiveSetlist*>(liveComponent(navigation,"live-setlist"));
    juce::String entry;for(const auto& row:*live::activeSetlist(navigation.liveDocument->interfaceState)["entries"].getArray())if(row["itemId"].toString()==first){entry=row["id"].toString();break;}
    liveCheck(list&&entry.isNotEmpty(),"Selection fixture has the first setlist entry");
    auto* card=liveComponent(*list,"live-entry-"+entry);liveCheck(card!=nullptr,"Setlist click target exists");
    const auto now=juce::Time::getCurrentTime();const juce::Point<float> pointer{8,8};
    const auto event=[&](int mods){return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),pointer,juce::ModifierKeys(mods),1,0,0,0,0,card,card,now,pointer,now,1,false);};
    liveCheck(!list->activationBlocked||!list->activationBlocked(),"Setlist click is not drag-blocked before any drag");
    liveCheck(!navigation.songDirty(),"Selection fixture does not require a Studio song-save dialog");
    card->mouseDown(event(juce::ModifierKeys::leftButtonModifier));card->mouseUp(event(0));
    liveCheck(list->hasPendingActivation(),"Setlist mouse release schedules its entry activation");
    const auto selectionRevision=navigation.liveSelectionRevision;
    ++navigation.liveUiRevision;list->refresh();
    liveCheck(list->hasPendingActivation(),"Row rebuild retains the scheduled activation"); // Destroy/recreate cards before delayed single-click fires.
    const auto deadline=juce::Time::getMillisecondCounter()+5000;
    while((navigation.liveDocument->interfaceState["currentItem"].toString()!=first||navigation.livePlaybackLoading)&&juce::Time::getMillisecondCounter()<deadline)livePump();
    if(navigation.liveDocument->interfaceState["currentItem"].toString()!=first||navigation.liveCurrentEntry!=entry)
        throw std::runtime_error(("Pending setlist click failed: current="+navigation.liveDocument->interfaceState["currentItem"].toString()+
            "; expected="+first+"; entry="+navigation.liveCurrentEntry+"; pending="+navigation.livePendingItem+
            "; scheduled="+juce::String(list->hasPendingActivation()?1:0)+
            "; selection revision="+juce::String(static_cast<juce::int64>(navigation.liveSelectionRevision))+"/"+juce::String(static_cast<juce::int64>(selectionRevision))+"; message="+navigation.message+"; preload="+navigation.livePreloadError).toStdString());
    card=liveComponent(*list,"live-entry-"+entry);liveCheck(card!=nullptr,"Activated setlist entry remains addressable");
    card->mouseDown(event(juce::ModifierKeys::leftButtonModifier));card->mouseUp(event(0));
    navigation.selectLiveItem(third);
    for(int i=0;i<5;++i)livePump();
    liveCheck(navigation.liveDocument->interfaceState["currentItem"].toString()==third&&!list->hasPendingActivation(),
              "New explicit selection supersedes the delayed setlist click");
    juce::String preview;
    navigation.editLiveInterface("Short Browser preview fixture",[&](auto& state){
        preview=live::addItem(state,"Short Browser preview");
        live::setItemView(state,preview,"scale",16.);
    });
    LiveTimeline focus(navigation);focus.setSize(1200,700);focus.refresh();
    auto* focusViewport=dynamic_cast<juce::Viewport*>(focus.getChildComponent(0));
    liveCheck(focusViewport!=nullptr,"Focus timeline has a viewport");
    const auto selectAndCheck=[&](const juce::String& item,const juce::String& entryId){
        navigation.selectLiveItem(item,entryId);
        const auto until=juce::Time::getMillisecondCounter()+5000;
        while((navigation.liveDocument->interfaceState["currentItem"].toString()!=item||navigation.livePlaybackLoading)&&juce::Time::getMillisecondCounter()<until)livePump();
        focus.refresh();
        const int headerX=focus.itemBounds(item).getX()-focusViewport->getViewPositionX();
        liveCheck(navigation.liveDocument->interfaceState["currentItem"].toString()==item&&headerX>=0&&headerX<=12,
                  "Explicit selection reveals the requested item header at the left, including a short final setlist item");
        for(int i=0;i<3;++i){livePump();focus.refresh();}
        const int settledX=focus.itemBounds(item).getX()-focusViewport->getViewPositionX();
        liveCheck(settledX>=0&&settledX<=12,"Selected header stays focused after asynchronous refresh");
    };
    liveCheck(live::entryIndex(navigation.liveDocument->interfaceState,preview)<0,"Preview item is outside the active setlist");
    auto* browser=dynamic_cast<LiveSetlist*>(liveComponent(navigation,"live-items-browser"));
    liveCheck(browser!=nullptr,"Items browser exists");
    // #31 P4: invoke the actual Browser DragAndDropTarget, not just the
    // model helper. Indicator and commit must resolve the same row/slot.
    browser->setSize(420,500);
    browser->refresh();
    auto* destination=liveComponent(*browser,"live-browser-"+first);
    liveCheck(destination!=nullptr,"Browser drag target card is available");
    const auto hit=browser->getLocalPoint(destination,juce::Point<int>(destination->getWidth()/2,2));
    auto payload=live::object();
    live::put(payload,"mrLiveRow",preview);
    live::put(payload,"kind","item");
    live::put(payload,"itemId",preview);
    juce::DragAndDropTarget::SourceDetails gesture(payload,browser,hit);
    const auto expected=browser->resolveBrowserDrop(gesture);
    liveCheck(expected.valid && expected.target==first &&
              expected.mode==live::BrowserDropMode::before,
              "#31 P4 Browser indicator resolves before target row");
    const auto unchanged=navigation.liveDocument->interfaceState.clone();
    const auto orderRevision=navigation.liveUiRevision;
    const auto localEdits=navigation.liveLocalPatchApplications;
    browser->itemDragMove(gesture);
    browser->itemDropped(gesture);
    browser->refresh();
    liveCheck(navigation.liveUiRevision==orderRevision&&navigation.liveLocalPatchApplications>localEdits,
              "#438 Browser ordering uses local Undo without structural refresh");
    const auto targetParent=live::find(navigation.liveDocument->interfaceState,"items",first)["folder"];
    const auto placed=live::browserSiblings(navigation.liveDocument->interfaceState,targetParent);
    int dropPreviewIndex=-1,firstIndex=-1;
    for(std::size_t i=0;i<placed.size();++i) {
        if(placed[i].id==preview)dropPreviewIndex=static_cast<int>(i);
        if(placed[i].id==first)firstIndex=static_cast<int>(i);
    }
    liveCheck(dropPreviewIndex>=0 && dropPreviewIndex+1==firstIndex,
              "#31 P4 Mouse drop inserts at the exact highlighted Browser slot");
    navigation.undoLiveInterface();
    liveCheck(live::sameShowValue(navigation.liveDocument->interfaceState,unchanged),
              "#31 P4 Browser drop Undo restores original folder and sibling order");
    browser->refresh();
    const auto beforeBrowser=navigation.liveDocument->interfaceState["currentItem"].toString();
    const auto beforeFocus=navigation.liveTimelineFocusRevision;
    const auto beforeSample=navigation.app.engine()->state().sample;
    const auto beforeEntry=navigation.liveCurrentEntry;
    const int beforeCount=focus.itemCount();
    browser->activate({preview,preview,"Short Browser preview",0,false,false});
    for(int i=0;i<3;++i)livePump();
    focus.refresh();
    liveCheck(navigation.liveBrowserItem==preview &&
              navigation.liveDocument->interfaceState["currentItem"].toString()==beforeBrowser&&
              navigation.liveTimelineFocusRevision==beforeFocus &&
              navigation.app.engine()->state().sample==beforeSample &&
              navigation.liveCurrentEntry==beforeEntry &&
              focus.itemCount()==beforeCount&&focus.itemBounds(preview).isEmpty()&&
              live::entryIndex(navigation.liveDocument->interfaceState,preview)<0,
              "Browser-only item selects for inspection without altering setlist, Core or timeline");
    // Even a library item already present in the setlist must not activate the show.
    browser->activate({first,first,"Fixture Alpha",0,false,false});
    for(int i=0;i<3;++i)livePump();
    focus.refresh();
    liveCheck(navigation.liveBrowserItem==first &&
              navigation.liveDocument->interfaceState["currentItem"].toString()==beforeBrowser &&
              navigation.liveCurrentEntry==beforeEntry &&
              navigation.liveTimelineFocusRevision==beforeFocus &&
              navigation.app.engine()->state().sample==beforeSample &&
              focus.itemCount()==beforeCount,
              "Browser inspection of existing setlist item never selects its timeline occurrence");
    auto* browserPlaybackPanel=dynamic_cast<LivePlaybackPanel*>(liveComponent(navigation,"live-playback-panel"));
    liveCheck(browserPlaybackPanel!=nullptr,"Browser inspection has Playback/Stems panel");
    browserPlaybackPanel->sync();
    auto* audition=dynamic_cast<juce::TextButton*>(liveComponent(*browserPlaybackPanel,"live-browser-audition"));
    liveCheck(browserPlaybackPanel->stemCount()>0 && audition && audition->isEnabled(),
              "Browser inspection displays WAV/stems and offers independent audition");
    selectAndCheck(first,entry);
    liveCheck(navigation.liveBrowserItem.isEmpty(),
              "Explicit Setlist selection restores show Playback/Stems inspection");
    navigation.editLiveInterface("Add short preview to end of setlist",[&](auto& state){live::insertEntry(state,preview);});
    const auto previewIndex=live::entryIndex(navigation.liveDocument->interfaceState,preview);
    const auto previewEntry=live::activeSetlist(navigation.liveDocument->interfaceState)["entries"][previewIndex]["id"].toString();
    selectAndCheck(preview,previewEntry);
    liveCheck(focus.itemBounds(preview).getWidth()==16*16+2,"New empty timeline item occupies sixteen bars at its current zoom");
    selectAndCheck(second,{});
    navigation.editLiveInterface("Repeat an item at the end",[&](auto& state){live::insertEntry(state,second);});
    const auto duplicateEntries=live::activeSetlist(navigation.liveDocument->interfaceState)["entries"];
    const auto duplicateEntry=duplicateEntries[duplicateEntries.size()-1]["id"].toString();
    navigation.selectLiveItem(second,duplicateEntry);
    const auto duplicateDeadline=juce::Time::getMillisecondCounter()+5000;
    while(navigation.livePlaybackLoading&&juce::Time::getMillisecondCounter()<duplicateDeadline)livePump();
    focus.refresh();
    const int duplicateX=focus.itemBounds(focus.itemCount()-1).getX()-focusViewport->getViewPositionX();
    liveCheck(navigation.liveCurrentEntry==duplicateEntry&&duplicateX>=0&&duplicateX<=12,
              "Selecting another occurrence of the same item focuses its exact entry after activation");
}
void liveTimelineAuthoringSmoke(const juce::File &fixture) {
    Desktop editing(true,false,true);editing.importLiveShow(fixture);editing.setSize(1200,800);
    const auto id=editing.liveDocument->interfaceState["items"][0]["id"].toString();
    editing.selectLiveItem(id);
    editing.editLiveInterface("Timeline test setup",[&](auto &state){
        live::put(live::require(state,"items",id),"sections",juce::Array<juce::var>());
        live::put(live::map(live::performance(state),"chords"),id,juce::Array<juce::var>());
        live::setItemView(state,id,"scale",32.);live::setItemView(state,id,"lead",2.);live::setItemView(state,id,"length",24.);
    });editing.refresh();
    auto *timeline=dynamic_cast<LiveTimeline *>(liveComponent(editing,"live-show-timeline"));
    liveCheck(timeline!=nullptr,"Authoring timeline exists");timeline->refresh();
    auto *body=liveComponent(editing,"live-timeline-items");liveCheck(body!=nullptr,"Authoring timeline body exists");
    auto bounds=timeline->itemBounds(id);
    const float origin=static_cast<float>(bounds.getX()+1+64);
    const auto event=[&](float x,float y,int clicks=1,juce::ModifierKeys mods=juce::ModifierKeys::leftButtonModifier){
        const auto now=juce::Time::getCurrentTime(); const juce::Point<float> point{x,y};
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,mods,1,0,0,0,0,body,body,now,point,now,clicks,false);
    };
    const auto beforeSectionCreation=editing.liveLocalPatchApplications;
    const auto originalSectionChannels=editing.liveDocument->interfaceState["channels"].getArray();
    body->mouseDoubleClick(event(origin+64.f,96.f,2));timeline->refresh();
    liveCheck(editing.liveLocalPatchApplications==beforeSectionCreation+1 &&
              editing.liveDocument->interfaceState["channels"].getArray()==originalSectionChannels,
              "#374 C: Section creation commits one local Undo without cloning VST3 state");
    auto rows=live::musicalRows(editing.liveDocument->interfaceState,id,live::MusicalLane::sections);
    liveCheck(rows.size()==1 && rows[0]["name"].toString()=="Verse" && static_cast<double>(rows[0]["start"])==2.,
              "Double-click empty Sections creates native Verse at common origin");
    const auto section=rows[0]["id"].toString();
    body->mouseDoubleClick(event(origin+80.f,96.f,2));
    liveCheck(!liveComponent(editing,"live-musical-editor"),
              "#31 Double-click existing section no longer opens a second properties window");
    body->mouseDown(event(origin+80.f,96.f,1,juce::ModifierKeys::rightButtonModifier));
    auto* unified=dynamic_cast<LiveMusicalEditor*>(liveComponent(editing,"live-musical-editor"));
    liveCheck(unified&&liveComponent(*unified,"live-musical-name")&&
              liveComponent(*unified,"live-musical-color-green")&&
              liveComponent(*unified,"live-setlist-context")&&!liveComponent(*unified,"live-musical-apply"),
              "#31 RMB opens one Section surface with fields, swatches and original menu actions");
    if(unified->close)unified->close();livePump();
    const auto before=editing.liveDocument->signature();
    const auto musicChannels=editing.liveDocument->interfaceState["channels"];
    const auto localApplications=editing.liveLocalPatchApplications;
    body->mouseDown(event(origin+80.f,96.f));body->mouseDrag(event(origin+144.f,96.f));
    liveCheck(editing.liveDocument->signature()==before,"Musical drag is preview only until release");
    body->mouseUp(event(origin+144.f,96.f));timeline->refresh();
    rows=live::musicalRows(editing.liveDocument->interfaceState,id,live::MusicalLane::sections);
    liveCheck(static_cast<double>(live::spanById(rows,section)["start"])==4.,"Section gesture commits snapped range");
    liveCheck(editing.liveLocalPatchApplications==localApplications+1 &&
              editing.liveDocument->interfaceState["channels"].getArray()==musicChannels.getArray(),
              "Musical drag commits one local patch without copying channel/FX state");
    editing.undoLiveInterface();timeline->refresh();
    liveCheck(editing.liveDocument->signature()==before,"One Undo restores complete section gesture");
    body->mouseDown(event(origin+80.f,96.f));body->mouseDrag(event(origin+112.f,96.f));
    body->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));body->mouseUp(event(origin+112.f,96.f));
    liveCheck(editing.liveDocument->signature()==before,"Escape cancels gesture without history or model writes");
    body->mouseMove(event(origin+64.f,96.f));
    liveCheck(body->getMouseCursor()==noteTrimCursor(false),"Free section edge uses bracket cursor");
    editing.editLiveInterface("Shared seam fixture",[&](auto& state){
        live::setMusicalRows(state,id,live::MusicalLane::sections,live::newMusicalSpan(state,id,live::MusicalLane::sections,10.,24.,"Chorus"));
    });timeline->refresh();
    const float seam=origin+320.f;
    body->mouseMove(event(seam-1.f,96.f));
    liveCheck(body->getMouseCursor()==juce::MouseCursor(juce::MouseCursor::LeftRightResizeCursor),"Touching section edges use shared resize arrow");
    body->mouseDown(event(seam,96.f));body->mouseDrag(event(seam+32.f,96.f));body->mouseUp(event(seam+32.f,96.f));timeline->refresh();
    rows=live::musicalRows(editing.liveDocument->interfaceState,id,live::MusicalLane::sections);
    liveCheck(static_cast<double>(rows[0]["length"])==9. && static_cast<double>(rows[1]["start"])==11. && static_cast<double>(rows[1]["length"])==7.,
              "Native seam drag commits both neighbouring boundaries together");
    editing.undoLiveInterface();editing.undoLiveInterface();timeline->refresh();
    liveCheck(editing.liveDocument->signature()==before,"Seam Undo and fixture Undo preserve original section data");
    // #374 Upd1: Section deletion and Undo must use the same local musical
    // row patch, not clone the whole Show with opaque plugin state.
    const auto sectionBeforeDelete=editing.liveDocument->signature();
    const auto sectionChannels=editing.liveDocument->interfaceState["channels"].getArray();
    const auto localBeforeSectionDelete=editing.liveLocalPatchApplications;
    body->mouseDown(event(origin+80.f,96.f));
    body->mouseUp(event(origin+80.f,96.f));
    liveCheck(body->keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)),
              "#374 Upd1: Backspace deletes selected Section");
    timeline->refresh();
    liveCheck(live::musicalRows(editing.liveDocument->interfaceState,id,live::MusicalLane::sections).size()==0 &&
              editing.liveLocalPatchApplications==localBeforeSectionDelete+1 &&
              editing.liveDocument->interfaceState["channels"].getArray()==sectionChannels,
              "#374 Upd1: Section deletion uses exactly one local patch without VST3 bank copy");
    editing.undoLiveInterface();timeline->refresh();
    liveCheck(editing.liveDocument->signature()==sectionBeforeDelete &&
              editing.liveLocalPatchApplications==localBeforeSectionDelete+2 &&
              editing.liveDocument->interfaceState["channels"].getArray()==sectionChannels,
              "#374 Upd1: one Undo restores Section through local patch path");
    const auto beforeChordCreation=editing.liveLocalPatchApplications;
    const auto originalChordChannels=editing.liveDocument->interfaceState["channels"].getArray();
    body->mouseDoubleClick(event(origin+32.f,136.f,2));timeline->refresh();
    liveCheck(editing.liveLocalPatchApplications==beforeChordCreation+1 &&
              editing.liveDocument->interfaceState["channels"].getArray()==originalChordChannels,
              "#374 C: Chord creation commits one local Undo without cloning VST3 state");
    rows=live::musicalRows(editing.liveDocument->interfaceState,id,live::MusicalLane::chords);
    liveCheck(rows.size()==1 && static_cast<double>(rows[0]["start"])==1.,"Chord creation shares the Sections origin");
    const auto chordBeforeDelete=editing.liveDocument->signature();
    const auto chordChannels=editing.liveDocument->interfaceState["channels"].getArray();
    const auto localBeforeChordDelete=editing.liveLocalPatchApplications;
    body->mouseDown(event(origin+48.f,136.f));
    body->mouseUp(event(origin+48.f,136.f));
    liveCheck(body->keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)),"Delete handles selected chord");timeline->refresh();
    liveCheck(live::musicalRows(editing.liveDocument->interfaceState,id,live::MusicalLane::chords).size()==0 &&
              editing.liveLocalPatchApplications==localBeforeChordDelete+1 &&
              editing.liveDocument->interfaceState["channels"].getArray()==chordChannels,
              "#374 Upd1: Chord Delete uses one bounded Undo without cloning VST3 state");
    editing.undoLiveInterface();timeline->refresh();
    liveCheck(editing.liveDocument->signature()==chordBeforeDelete &&
              editing.liveLocalPatchApplications==localBeforeChordDelete+2,
              "#374 Upd1: Chord Undo restores state with one local patch");
    const auto musical=live::canonical(live::musicalVersion(editing.liveDocument->interfaceState,id));
    bounds=timeline->itemBounds(id);
    // #374 A: the earlier upper-corner assertion was tied to the removed
    // 8px corner grip and did not even target an authored Patch block. Check
    // the lower-half Item trim here; an actual Patch edge receives its own
    // two-zone gesture regression below with a known Patch geometry.
    constexpr float itemTrimLowerY=245.f; // first timeline lane, lower half
    body->mouseMove(event(static_cast<float>(bounds.getRight()-2),itemTrimLowerY));
    liveCheck(body->getMouseCursor()==juce::MouseCursor(juce::MouseCursor::LeftRightResizeCursor),
              "#374 A: lower-half lane preserves independent Item trim");
    body->mouseDown(event(static_cast<float>(bounds.getRight()-2),itemTrimLowerY));
    body->mouseDrag(event(static_cast<float>(bounds.getRight()-130),itemTrimLowerY));
    body->mouseUp(event(static_cast<float>(bounds.getRight()-130),itemTrimLowerY));timeline->refresh();
    const auto view=editing.liveDocument->interfaceState["performance"]["arrangement"][juce::Identifier(id)];
    liveCheck(static_cast<double>(view["length"])==20. && static_cast<double>(view["scale"])==32.,
              "Right grip changes explicit item end without changing scale");
    liveCheck(live::canonical(live::musicalVersion(editing.liveDocument->interfaceState,id))==musical,
              "Shrinking item preserves hidden musical events");
    // Preview of the left item boundary must never mutate the live show
    // until mouse-up. The visual geometry updates at drag speed, Undo once.
    bounds=timeline->itemBounds(id);
    const auto beforeLead=editing.liveDocument->interfaceState.clone();
    const int oldItemWidth=bounds.getWidth();
    const float leadGrip=static_cast<float>(bounds.getX()+1+2*32);
    body->mouseDown(event(leadGrip,72.f));
    body->mouseDrag(event(leadGrip+32.f,72.f));
    liveCheck(live::sameShowValue(editing.liveDocument->interfaceState,beforeLead) &&
              timeline->itemBounds(id).getWidth()==oldItemWidth+32,
              "Left item edge previews geometry without a show edit");
    body->mouseUp(event(leadGrip+32.f,72.f));timeline->refresh();
    liveCheck(static_cast<double>(editing.liveDocument->interfaceState["performance"]
              ["arrangement"][juce::Identifier(id)]["lead"])==3.,
              "Left item edge commits once after mouse-up");
    editing.undoLiveInterface();timeline->refresh();
    liveCheck(live::sameShowValue(editing.liveDocument->interfaceState,beforeLead),
              "Left item edge Undo restores exact arrangement metadata");
    bounds=timeline->itemBounds(id);
    const auto beforeStart=editing.liveDocument->interfaceState.clone();
    const float headerLeft=static_cast<float>(bounds.getX()+1);
    body->mouseMove(event(headerLeft,18.f));
    liveCheck(body->getMouseCursor()==noteTrimCursor(false),"Item header left edge has trim bracket");
    body->mouseMove(event(static_cast<float>(bounds.getRight()-2),18.f));
    liveCheck(body->getMouseCursor()==noteTrimCursor(true),"Item header right edge has trim bracket");
    body->mouseDown(event(headerLeft,18.f));body->mouseDrag(event(headerLeft+32.f,18.f));
    liveCheck(live::sameShowValue(beforeStart,editing.liveDocument->interfaceState),"Item start gesture is preview only");
    body->mouseUp(event(headerLeft+32.f,18.f));timeline->refresh();
    liveCheck(static_cast<double>(editing.liveDocument->interfaceState["performance"]["arrangement"][juce::Identifier(id)]["start"])==1.,
              "Header left edge trims real Item start");
    editing.undoLiveInterface();timeline->refresh();
    liveCheck(live::sameShowValue(beforeStart,editing.liveDocument->interfaceState),"One Undo restores absent Item start exactly");
    editing.undoLiveInterface(true);timeline->refresh();
    const auto file=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("live-timeline-edit",".mrlive",false);
    editing.saveFile(file);const auto reopened=LiveDocument::read(file);file.deleteFile();
    liveCheck(live::canonical(reopened.interfaceState)==live::canonical(editing.liveDocument->interfaceState),
              "Native musical edits and explicit item end survive Save/Open");
    const auto beforeModes=editing.liveDocument->signature();const auto modeEngine=editing.app.engine();
    editing.editLiveInterface("Section mode fixture",[&](auto& state){live::setPerformanceMode(state,id,section,mrs::PerformanceMode::loop);});
    editing.editLiveInterface("Item mode fixture",[&](auto& state){live::setPerformanceMode(state,id,id,mrs::PerformanceMode::stop);});
    liveCheck(live::itemPerformanceMode(editing.liveDocument->interfaceState,section)==mrs::PerformanceMode::loop &&
              live::itemPerformanceMode(editing.liveDocument->interfaceState,id)==mrs::PerformanceMode::stop && editing.app.engine()==modeEngine,
              "Item/section modes are authored on the same show and Engine");
    editing.saveFile(file);const auto modeShow=LiveDocument::read(file);file.deleteFile();
    liveCheck(live::itemPerformanceMode(modeShow.interfaceState,section)==mrs::PerformanceMode::loop &&
              live::itemPerformanceMode(modeShow.interfaceState,id)==mrs::PerformanceMode::stop,"Performance modes survive native mrlive Save/Open");
    editing.undoLiveInterface();editing.undoLiveInterface();
    liveCheck(editing.liveDocument->signature()==beforeModes,"Show Undo restores both mode edits exactly");
    editing.saveFile(file);file.deleteFile();
    liveCheck(editing.liveSavedSnapshot.has_value() &&
              live::sameShowValue(editing.liveDocument->interfaceState,
                                  editing.liveSavedSnapshot->interfaceState) &&
              !editing.liveDirty,
              "Saved show and its exact baseline compare equal before Notes Undo");
    editing.liveUndo.clearUndoHistory();
    const auto oldNotes=live::find(editing.liveDocument->interfaceState,"items",id)["notes"].toString();
    const auto text=juce::String::repeatedString("notes ",150);
    const auto finalText=text+"\nNext line";
    const auto patchApplications=editing.liveLocalPatchApplications;
    const auto channelsBeforeNotes=editing.liveDocument->interfaceState["channels"];
    editing.setLiveItemNotes(id,text);editing.setLiveItemNotes(id,finalText);
    const int actions=editing.liveUndo.getNumActionsInCurrentTransaction();
    const int storedUnits=editing.liveUndo.getNumberOfUnitsTakenUpByStoredCommands();
    // History units now include the common action/container overhead as well
    // as retained text. Keep a small fixed descriptor allowance and separately
    // verify coalescing and the real local-path/unchanged-channel behavior.
    const auto maxUnits=static_cast<int>(oldNotes.getNumBytesAsUTF8()+finalText.getNumBytesAsUTF8()+1024);
    if(actions!=1||storedUnits>maxUnits||
       editing.liveLocalPatchApplications!=patchApplications+2||
       editing.liveDocument->interfaceState["channels"].getArray()!=channelsBeforeNotes.getArray())
        throw std::runtime_error(("Notes local Undo regression: actions="+juce::String(actions)+
            ", units="+juce::String(storedUnits)+", max="+juce::String(maxUnits)+
            ", patch applications="+juce::String(static_cast<juce::int64>(
                editing.liveLocalPatchApplications-patchApplications))).toStdString());
    editing.undoLiveInterface();
    if(editing.liveDirty) {
        const auto first=editing.liveSavedSnapshot ?
            live::firstShowDifference(editing.liveDocument->interfaceState,
                                      editing.liveSavedSnapshot->interfaceState)
            : juce::String("snapshot not present");
        throw std::runtime_error("Notes Undo stayed dirty: mismatch="+first.toStdString());
    }
    liveCheck(live::find(editing.liveDocument->interfaceState,"items",id)["notes"].toString()==oldNotes && !editing.liveDirty,
              "One Notes Undo restores saved text and clears the show dirty flag");

    // #374 RED->GREEN: authoring a patch in a different visible Item must not
    // select that Item, touch the audio engine or clone the VST3 channel bank.
    juce::String inactive,patchChannel,patchId,secondPatch,legacySubPatch;
    editing.editLiveInterface("Inactive patch authoring fixture",[&](auto& state) {
        patchChannel=live::addChannel(state,"Player","Offline patch edit");
        inactive=live::addItem(state,"Other item");
        live::insertEntry(state,inactive);
        auto& channel=live::require(state,"channels",patchChannel);
        patchId=live::addChannelPatch(state,channel,{},"Rhythm","blue");
        secondPatch=live::addChannelPatch(state,channel,{},"Solo","violet");
    });
    const auto activeBeforePatch=editing.liveDocument->interfaceState["currentItem"].toString();
    {
        // Compatibility fields still exist in accepted 0.9.2 shows. Reassigning
        // their Patch must never leave a Sub-patch reference owned by the old
        // Patch, or validation rejects the entire Undo transaction.
        editing.editLiveInterface("Legacy Item Patch assignment fixture",[&](auto& state) {
            legacySubPatch=live::createDefaultSubPatch(
                live::require(live::require(state,"channels",patchChannel),"patches",patchId),"blue");
            auto& item=live::require(state,"items",activeBeforePatch);
            for(auto& track:live::array(item,"tracks"))
                if(track["channelId"].toString()==patchChannel) {
                    live::put(track,"patchId",patchId);
                    live::put(track,"subPatchId",legacySubPatch);
                    return;
                }
            throw std::runtime_error("Missing legacy Item Patch track");
        });
        editing.assignLiveItemPatch(patchChannel,secondPatch);
        const auto reassigned=live::channelItemTrack(
            editing.liveDocument->interfaceState,activeBeforePatch,patchChannel);
        liveCheck(reassigned["patchId"].toString()==secondPatch &&
                  reassigned["subPatchId"].isVoid(),
                  "Changing a legacy Item Patch clears its dependent Sub-patch");
        editing.undoLiveInterface();
        const auto restored=live::channelItemTrack(
            editing.liveDocument->interfaceState,activeBeforePatch,patchChannel);
        liveCheck(restored["patchId"].toString()==patchId &&
                  restored["subPatchId"].toString()==legacySubPatch,
                  "One Undo restores the legacy Patch/Sub-patch assignment");
        editing.undoLiveInterface(true);
        liveCheck(live::channelItemTrack(editing.liveDocument->interfaceState,
                      activeBeforePatch,patchChannel)["subPatchId"].isVoid(),
                  "Redo clears the dependent legacy Sub-patch again");
        // Restore the original empty library fixture for the independent
        // Timeline authoring scenarios below.
        editing.undoLiveInterface();
        editing.undoLiveInterface();
    }
    {
        // #374 G: Update needs the explicitly loaded sound, not the Patch
        // that happens to be assigned to the current Item.
        const auto itemTrack=live::channelItemTrack(
            editing.liveDocument->interfaceState,activeBeforePatch,patchChannel);
        editing.liveLoadedPatches[patchChannel]={activeBeforePatch,patchId,{}};
        liveCheck(editing.livePatchLoadedForEditing(patchChannel,patchId,{}) &&
                  !editing.livePatchLoadedForEditing(patchChannel,secondPatch,{}) &&
                  itemTrack["patchId"].toString()!=patchId,
                  "#374 G: authoring load identity is separate from Item default");
        editing.liveLoadedPatches.clear();
    }
    {
        // A patch name is metadata: the rename must stay a local value patch
        // instead of cloning, validating and re-applying the whole show.
        const auto metadataBefore=editing.liveEdits.metadata;
        const auto structureBefore=editing.liveUiRevision;
        const auto localBefore=editing.liveLocalPatchApplications;
        const auto patchName=[&] {
            if(const auto* channels=editing.liveDocument->interfaceState["channels"].getArray())
                for(const auto& channel:*channels) {
                    if(channel["id"].toString()!=patchChannel)continue;
                    if(const auto* patches=channel["patches"].getArray())
                        for(const auto& patch:*patches)
                            if(patch["id"].toString()==patchId)return patch["name"].toString();
                }
            return juce::String();
        };
        const auto originalName=patchName();
        editing.renameLiveChannelPatch(patchChannel,patchId,"QA Renamed Patch");
        liveCheck(patchName()=="QA Renamed Patch" &&
                  editing.liveEdits.metadata==metadataBefore+1 &&
                  editing.liveUiRevision==structureBefore &&
                  editing.liveLocalPatchApplications==localBefore+1,
                  "Patch rename is a local metadata edit, not a full show re-apply");
        editing.undoLiveInterface();
        liveCheck(patchName()==originalName,"Patch rename Undo restores the previous name");
    }
    {
        // Colours follow the same local metadata path as names.
        const auto metadataBefore=editing.liveEdits.metadata;
        const auto structureBefore=editing.liveUiRevision;
        const auto patchColour=[&] {
            if(const auto* channels=editing.liveDocument->interfaceState["channels"].getArray())
                for(const auto& channel:*channels) {
                    if(channel["id"].toString()!=patchChannel)continue;
                    if(const auto* patches=channel["patches"].getArray())
                        for(const auto& patch:*patches)
                            if(patch["id"].toString()==patchId)return patch["color"].toString();
                }
            return juce::String();
        };
        const auto previousColour=patchColour();
        editing.setLiveChannelPatchColour(patchChannel,patchId,"teal");
        liveCheck(patchColour()=="teal" &&
                  editing.liveEdits.metadata==metadataBefore+1 &&
                  editing.liveUiRevision==structureBefore,
                  "Patch colour is a local metadata edit, not a full show re-apply");
        editing.undoLiveInterface();
        liveCheck(patchColour()==previousColour,"Patch colour Undo restores the previous colour");
    }
    {
        // Global zoom is a view factor: it must reach every Item without
        // rewriting the show, the authored Item scale or the Undo history.
        const auto scaleOf=[&](const juce::String& id) {
            const auto view=editing.liveDocument->interfaceState["performance"]["arrangement"]
                [juce::Identifier(id)];
            return live::number(view["scale"])?static_cast<double>(view["scale"]):16.;
        };
        juce::String zoomItem;
        if(const auto* items=editing.liveDocument->interfaceState["items"].getArray())
            if(!items->isEmpty())zoomItem=(*items)[0]["id"].toString();
        const auto previousScale=scaleOf(zoomItem);
        const auto previousWidth=timeline->itemBounds(zoomItem).getWidth();
        const auto previousUndo=editing.liveUndo.canUndo();
        const auto previousSignature=editing.liveDocument->signature();
        timeline->zoomAll(1.25,0);
        liveCheck(std::abs(timeline->timelineZoom()-1.25)<1.e-9 &&
                  timeline->itemBounds(zoomItem).getWidth()>previousWidth &&
                  std::abs(scaleOf(zoomItem)-previousScale)<1.e-9 &&
                  editing.liveUndo.canUndo()==previousUndo &&
                  editing.liveDocument->signature()==previousSignature,
                  "Timeline zoom scales every Item view without touching show, Item scale or Undo");
        timeline->resetZoom();
        liveCheck(std::abs(timeline->timelineZoom()-1.)<1.e-9 &&
                  timeline->itemBounds(zoomItem).getWidth()==previousWidth &&
                  std::abs(scaleOf(zoomItem)-previousScale)<1.e-9,
                  "Resetting the Timeline zoom restores the default factor");
    }
    {
        // A newly inserted Sub-patch strip asks for four bars inside its parent.
        auto parent=live::blockSpan(0.,16.);
        parent=live::fullDefaultSubPatchSpan(parent,"defaultSub");
        const auto next=live::addedSubPatchSpanAt(parent["subs"],16.,"variantSub",8.);
        double insertedLength=0.;
        if(const auto* subs=next.getDynamicObject())
            for(const auto& property:subs->getProperties())
                if(property.value["subPatchId"].toString()=="variantSub")
                    insertedLength=live::blockLength(property.value);
        liveCheck(std::abs(insertedLength-4.)<1.e-9,
                  "A new Sub-patch strip defaults to four bars inside its Patch");
    }
    const auto activeEntryBefore=editing.liveCurrentEntry;
    const auto engineBeforePatch=editing.app.engine();
    const auto channelBankBefore=editing.liveDocument->interfaceState["channels"].getArray();
    const auto localBeforePatch=editing.liveLocalPatchApplications;
    editing.addLivePatchBlock(patchChannel,patchId,2.,inactive);
    const auto inactiveSpan=[&] {
        return live::channelItemTrack(editing.liveDocument->interfaceState,inactive,patchChannel)
            ["spans"][juce::Identifier(patchId)];
    };
    liveCheck(inactiveSpan().isObject() && std::abs(live::blockStart(inactiveSpan())-2.)<1.e-9 &&
              !live::channelItemTrack(editing.liveDocument->interfaceState,activeBeforePatch,patchChannel)
                  ["spans"][juce::Identifier(patchId)].isObject(),
              "#374 RMB patch insertion edits the targeted inactive Item, not the active one");
    const auto inactiveBars=static_cast<double>(
        live::find(editing.liveDocument->interfaceState,"items",inactive)["bars"]);
    liveCheck(std::abs(live::blockLength(inactiveSpan()) -
                       juce::jmin(16.,inactiveBars-2.))<1.e-9,
              "A new Patch block defaults to sixteen bars, clamped by the Item");
    auto edited=live::editedPatchSpans(
        live::channelItemTrack(editing.liveDocument->interfaceState,inactive,patchChannel)["spans"],
        16.,patchId,2.,5.,false);
    editing.setLivePatchSpans(patchChannel,patchId,edited,"Resize inactive patch",inactive);
    liveCheck(std::abs(live::blockLength(inactiveSpan())-5.)<1.e-9,
              "#374 Patch resize commits to inactive Item without switching transport");
    editing.replaceLivePatchBlock(patchChannel,patchId,secondPatch,inactive);
    const auto secondSpan=live::channelItemTrack(editing.liveDocument->interfaceState,inactive,patchChannel)
        ["spans"][juce::Identifier(secondPatch)];
    liveCheck(secondSpan.isObject() && std::abs(live::blockLength(secondSpan)-5.)<1.e-9,
              "#374 Patch replacement targets clicked Item instead of show.currentItem");
    liveCheck(editing.liveDocument->interfaceState["channels"].getArray()==channelBankBefore,
              "#374 Local create/resize/replace preserve VST3 channel-bank identity");
    editing.saveFile(file);
    const auto reopenedInactive=LiveDocument::read(file);
    file.deleteFile();
    liveCheck(live::channelItemTrack(reopenedInactive.interfaceState,inactive,patchChannel)
                  ["spans"][juce::Identifier(secondPatch)].isObject(),
              "#374 Inactive Item patch geometry persists after Save/Reopen");
    editing.removeLivePatchBlock(patchChannel,secondPatch,inactive);
    liveCheck(!live::channelItemTrack(editing.liveDocument->interfaceState,inactive,patchChannel)
                  ["spans"][juce::Identifier(secondPatch)].isObject(),
              "#374 Patch deletion operates on inactive Item");
    editing.undoLiveInterface();
    liveCheck(live::channelItemTrack(editing.liveDocument->interfaceState,inactive,patchChannel)
                  ["spans"][juce::Identifier(secondPatch)].isObject(),
              "#374 One Undo restores the deleted block on the inactive Item");
    liveCheck(editing.liveDocument->interfaceState["currentItem"].toString()==activeBeforePatch &&
              editing.liveCurrentEntry==activeEntryBefore && editing.app.engine()==engineBeforePatch &&
              editing.liveLocalPatchApplications==localBeforePatch+5,
              "#374 Patch create/resize/replace/remove/Undo remains local, without transport or channel VST3 changes");
    {
        // The #586 test asserted the *removed* corner grip without an actual
        // Patch edge under the cursor. Build a real block and exercise both
        // halves of the lane, including the resulting Undo and unchanged Item.
        editing.addLivePatchBlock(patchChannel,patchId,2.,activeBeforePatch);
        auto activeSpans=live::channelItemTrack(editing.liveDocument->interfaceState,
                                                 activeBeforePatch,patchChannel)["spans"];
        activeSpans=live::editedPatchSpans(activeSpans,16.,patchId,2.,4.,false);
        editing.setLivePatchSpans(patchChannel,patchId,activeSpans,
                                 "Prepare two-zone Patch edge",activeBeforePatch);
        timeline->refresh();
        const auto laneRect=timeline->playbackStemLaneBounds(patchChannel);
        liveCheck(!laneRect.isEmpty(),"#374 A: authored Patch has a visible lane for cursor regression");
        const auto viewState=editing.liveDocument->interfaceState["performance"]["arrangement"]
            [juce::Identifier(activeBeforePatch)];
        const double scale=static_cast<double>(viewState["scale"]);
        const double lead=static_cast<double>(viewState["lead"]);
        const double start=viewState["start"].isVoid()?0.:static_cast<double>(viewState["start"]);
        const auto rect=timeline->itemBounds(activeBeforePatch);
        const float patchRight=static_cast<float>(rect.getX()+1+
            juce::roundToInt((lead-start+6.)*scale));
        const auto topY=static_cast<float>(laneRect.getY()+15);
        const auto bottomY=static_cast<float>(laneRect.getY()+92);
        body->mouseMove(event(patchRight-3.f,topY));
        liveCheck(body->getMouseCursor()==juce::MouseCursor(juce::MouseCursor::LeftRightResizeCursor),
                  "#374 A: top-half edge of an authored Patch shows Patch resize cursor");
        body->mouseMove(event(patchRight-3.f,bottomY));
        liveCheck(body->getMouseCursor()!=juce::MouseCursor(juce::MouseCursor::LeftRightResizeCursor),
                  "#374 A: lower-half Patch body does not capture Patch edge resize");
        const auto originalView=viewState.clone();
        body->mouseDown(event(patchRight-3.f,topY));
        body->mouseDrag(event(patchRight+29.f,topY));
        body->mouseUp(event(patchRight+29.f,topY));timeline->refresh();
        const auto resized=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(std::abs(live::blockLength(resized)-5.)<1.e-9 &&
                  live::sameShowValue(editing.liveDocument->interfaceState["performance"]["arrangement"]
                                     [juce::Identifier(activeBeforePatch)],originalView),
                  "#374 A: upper-half drag resizes only Patch, not Item");
        editing.undoLiveInterface();timeline->refresh();
        const auto restored=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(std::abs(live::blockLength(restored)-4.)<1.e-9,
                  "#374 A: one Undo restores a top-half Patch resize");
    }
    {
        // #374 Upd1: shared lower-half seam must resize BOTH blocks with
        // one Undo, and Backspace must remove selected timeline objects only.
        editing.addLivePatchBlock(patchChannel,secondPatch,6.,activeBeforePatch);
        const auto firstTracks=live::channelItemTrack(editing.liveDocument->interfaceState,activeBeforePatch,patchChannel);
        const auto secondSpans=live::editedPatchSpans(firstTracks["spans"],16.,secondPatch,6.,4.,false);
        editing.setLivePatchSpans(patchChannel,secondPatch,secondSpans,"Prepare shared seam",activeBeforePatch);
        timeline->refresh();
        const auto laneRect=timeline->playbackStemLaneBounds(patchChannel);
        const auto viewState=editing.liveDocument->interfaceState["performance"]["arrangement"]
            [juce::Identifier(activeBeforePatch)];
        const double scale=static_cast<double>(viewState["scale"]);
        const double lead=static_cast<double>(viewState["lead"]);
        const double start=viewState["start"].isVoid()?0.:static_cast<double>(viewState["start"]);
        const auto rect=timeline->itemBounds(activeBeforePatch);
        const float seamX=static_cast<float>(rect.getX()+1+
            juce::roundToInt((lead-start+6.)*scale));
        // The lower half of the *Patch header* owns its shared boundary.
        // The bottom Sub-patch rail starts at +73px and must never route
        // child/Base scissors or resize gestures to the parent Patch.
        const float seamY=static_cast<float>(laneRect.getY()+68);
        body->mouseMove(event(seamX-2.f,static_cast<float>(laneRect.getY()+92)));
        liveCheck(body->getMouseCursor()!=juce::MouseCursor::LeftRightResizeCursor,
                  "#374 E1: Sub-patch rail cannot resize the shared parent Patch seam");
        body->mouseMove(event(seamX-2.f,seamY));
        liveCheck(body->getMouseCursor()==juce::MouseCursor::LeftRightResizeCursor,
                  "#374 E1: shared Patch header seam displays coupled resize cursor");
        const auto originalView=viewState.clone();
        body->mouseDown(event(seamX-2.f,seamY));
        body->mouseDrag(event(seamX+30.f,seamY));
        body->mouseUp(event(seamX+30.f,seamY));timeline->refresh();
        const auto joinedTrack=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel);
        liveCheck(std::abs(live::blockLength(joinedTrack["spans"][juce::Identifier(patchId)])-5.)<1.e-9 &&
                  std::abs(live::blockStart(joinedTrack["spans"][juce::Identifier(secondPatch)])-7.)<1.e-9 &&
                  std::abs(live::blockLength(joinedTrack["spans"][juce::Identifier(secondPatch)])-3.)<1.e-9 &&
                  live::sameShowValue(editing.liveDocument->interfaceState["performance"]
                     ["arrangement"][juce::Identifier(activeBeforePatch)],originalView),
                  "#374 Upd1: lower-half seam changes both Patch lengths without touching Item");
        editing.undoLiveInterface();timeline->refresh();
        const auto unjoined=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel);
        liveCheck(std::abs(live::blockLength(unjoined["spans"][juce::Identifier(patchId)])-4.)<1.e-9 &&
                  std::abs(live::blockStart(unjoined["spans"][juce::Identifier(secondPatch)])-6.)<1.e-9,
                  "#374 Upd1: single Undo restores both coupled Patch boundaries");
        // #374 J: every visible Sub-patch interval has a library sound.
        // A real default fills the parent before adding one Rhythm strip.
        editing.editLiveInterface("Full Sub-patch rail fixture",[&](auto& state){
            auto& patch=live::require(live::require(state,"channels",patchChannel),"patches",patchId);
            const auto defaultId=live::createDefaultSubPatch(patch,"blue");
            auto sub=live::object();
            live::put(sub,"id","sub-backspace");
            live::put(sub,"name","Rhythm variation");
            live::put(sub,"inserts",patch["inserts"].clone());
            live::array(patch,"subPatches").add(sub);
            auto& item=live::require(state,"items",activeBeforePatch);
            for(auto& track:live::array(item,"tracks")) {
                if(track["channelId"].toString()!=patchChannel)continue;
                auto spans=track["spans"].clone();
                auto parent=spans[juce::Identifier(patchId)].clone();
                live::put(spans,juce::Identifier(patchId),
                    live::fullDefaultSubPatchSpan(parent,defaultId));
                live::put(track,"spans",spans);
                break;
            }
        });
        editing.addLiveSubPatchBlock(patchChannel,patchId,"sub-backspace",
                                    activeBeforePatch,0.);
        timeline->refresh();
        const auto first=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(live::subPatchRailCovered(first["subs"],4.) &&
                  live::orderedSpans(first["subs"]).size()==2 &&
                  live::subPatchBaseGaps(first).empty() && first["baseCuts"].isVoid(),
                  "#374 J: first Sub-patch splits default and preserves full coverage without Base");
        const float subY=static_cast<float>(laneRect.getY()+94);
        const float firstSubX=seamX-static_cast<float>(3.25*scale);
        juce::PopupMenu::dismissAllActiveMenus();
        livePump();
        body->mouseDown(event(firstSubX,subY));
        body->mouseUp(event(firstSubX,subY));
        liveCheck(!juce::PopupMenu::dismissAllActiveMenus(),
                  "#374: clicking the Sub-patch body selects without opening the sound chooser");
        const float chooserX=seamX-static_cast<float>(4.*scale)+12.f;
        const float chooserY=static_cast<float>(laneRect.getY()+84);
        body->mouseMove(event(chooserX,chooserY));
        liveCheck(body->getMouseCursor()==juce::MouseCursor::PointingHandCursor,
                  "#374: the left Sub-patch arrow has its own chooser hit target");
        const auto chooserRevision=editing.liveLocalPatchApplications;
        body->mouseDown(event(chooserX,chooserY));
        body->mouseUp(event(chooserX,chooserY));
        liveCheck(juce::PopupMenu::dismissAllActiveMenus(),
                  "#374: clicking the left Sub-patch arrow opens the sound chooser");
        livePump();
        liveCheck(editing.liveLocalPatchApplications==chooserRevision,
                  "#374: dismissing the Sub-patch chooser does not edit the block");
        liveCheck(body->keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)),
                  "#374 J: Backspace handles selected Sub-patch strip");
        const auto removed=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(live::subPatchRailCovered(removed["subs"],4.) &&
                  live::orderedSpans(removed["subs"]).size()==1 &&
                  !removed["subs"]["sub-backspace"].isObject() &&
                  live::find(live::find(live::find(editing.liveDocument->interfaceState,
                    "channels",patchChannel),"patches",patchId),"subPatches",
                    "sub-backspace").isObject(),
                  "#374 J: deleting a strip extends its neighbour and retains its library sound");
        editing.undoLiveInterface();timeline->refresh();
        const auto restored=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        const auto restoredSegments=live::orderedSpans(restored["subs"]);
        const bool restoredRhythm=std::any_of(restoredSegments.begin(),restoredSegments.end(),
            [](const auto& entry) {
                return live::subPatchLibraryId(entry.first,entry.second)=="sub-backspace";
            });
        liveCheck(live::subPatchRailCovered(restored["subs"],4.) &&
                  restoredSegments.size()==2 && restoredRhythm,
                  "#374 J: one Undo restores a Sub-patch library reference and full coverage");
        timeline->setClipScissors(true);
        body->mouseMove(event(firstSubX,subY));
        liveCheck(body->getMouseCursor()==juce::MouseCursor::CrosshairCursor,
                  "#374 J: Sub-patch Scissors hover targets its strip");
        body->mouseDown(event(firstSubX,subY));
        body->mouseUp(event(firstSubX,subY));timeline->refresh();
        const auto cutSub=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(live::subPatchRailCovered(cutSub["subs"],4.) &&
                  live::orderedSpans(cutSub["subs"]).size()==3,
                  "#374 J: Scissors produces two child instances without a Base gap");
        editing.undoLiveInterface();timeline->refresh();
        // The inserted strip keeps half of the four-bar Patch, so the default
        // sound now starts at bar 2 and the scissors must cut inside it.
        const float defaultX=seamX-static_cast<float>(1.*scale);
        body->mouseDown(event(defaultX,subY));
        body->mouseUp(event(defaultX,subY));timeline->refresh();
        const auto cutDefault=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(live::subPatchRailCovered(cutDefault["subs"],4.) &&
                  live::orderedSpans(cutDefault["subs"]).size()==3 &&
                  cutDefault["baseCuts"].isVoid(),
                  "#374 J: Scissors cuts the actual default Sub-patch, never synthetic Base");
        editing.saveFile(file);
        const auto reopenedSubPatchShow=LiveDocument::read(file);
        file.deleteFile();
        const auto reopenedSpan=live::channelItemTrack(reopenedSubPatchShow.interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        liveCheck(live::subPatchRailCovered(reopenedSpan["subs"],4.) &&
                  reopenedSpan["baseCuts"].isVoid(),
                  "#374 J: Scissors coverage survives Save/Reopen without Base");
        editing.undoLiveInterface();timeline->refresh();
        timeline->setClipScissors(false);

        // #374 J: shared seam is the ONLY resize gesture for Sub-patches.
        const float subSeamX=seamX-static_cast<float>(2.*scale);
        const float subSeamY=static_cast<float>(laneRect.getY()+103);
        body->mouseMove(event(subSeamX-2.f,subSeamY));
        liveCheck(body->getMouseCursor()==juce::MouseCursor::LeftRightResizeCursor,
                  "#374 J: shared Sub-patch boundary displays resize cursor");
        body->mouseDown(event(subSeamX-2.f,subSeamY));
        body->mouseDrag(event(subSeamX+static_cast<float>(scale/4)-2.f,subSeamY));
        body->mouseUp(event(subSeamX+static_cast<float>(scale/4)-2.f,subSeamY));
        timeline->refresh();
        const auto resized=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel)["spans"][juce::Identifier(patchId)];
        const auto subRows=live::orderedSpans(resized["subs"]);
        liveCheck(subRows.size()==2 &&
                  std::abs(live::blockLength(subRows[0].second)-2.25)<1.e-9 &&
                  std::abs(live::blockStart(subRows[1].second)-2.25)<1.e-9 &&
                  live::subPatchRailCovered(resized["subs"],4.),
                  "#374 J: joined Sub-patch resize keeps both endpoints attached");
        editing.undoLiveInterface();timeline->refresh();

        const float patchY=static_cast<float>(laneRect.getY()+37);
        body->mouseDown(event(seamX-40.f,patchY));
        body->mouseUp(event(seamX-40.f,patchY));
        const juce::ModifierKeys shiftLeft{
            juce::ModifierKeys::leftButtonModifier|juce::ModifierKeys::shiftModifier};
        body->mouseDown(event(seamX+30.f,patchY,1,shiftLeft));
        body->mouseUp(event(seamX+30.f,patchY,1,shiftLeft));
        const auto channelBank=editing.liveDocument->interfaceState["channels"].getArray();
        const auto deletionBase=editing.liveLocalPatchApplications;
        liveCheck(body->keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)),
                  "#374 Upd1: Backspace deletes multi-selected Patch blocks");
        const auto deleted=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel);
        liveCheck(deleted["patchOrder"].size()==0 &&
                  !deleted["spans"][juce::Identifier(patchId)].isObject() &&
                  !deleted["spans"][juce::Identifier(secondPatch)].isObject() &&
                  editing.liveDocument->interfaceState["channels"].getArray()==channelBank &&
                  editing.liveLocalPatchApplications==deletionBase+1,
                  "#374 Upd1: multi-Backspace uses one local Undo and retains both library Patches");
        editing.undoLiveInterface();timeline->refresh();
        const auto restoredBlocks=live::channelItemTrack(editing.liveDocument->interfaceState,
            activeBeforePatch,patchChannel);
        liveCheck(restoredBlocks["patchOrder"].size()==2 &&
                  restoredBlocks["spans"][juce::Identifier(patchId)].isObject() &&
                  restoredBlocks["spans"][juce::Identifier(secondPatch)].isObject() &&
                  editing.liveLocalPatchApplications==deletionBase+2,
                  "#374 Upd1: one Undo restores both selected Patch blocks");
        editing.undoLiveInterface(true);timeline->refresh();
        liveCheck(live::channelItemTrack(editing.liveDocument->interfaceState,
                      activeBeforePatch,patchChannel)["patchOrder"].size()==0,
                  "#374 Upd1: one Redo removes both Patch blocks");
        editing.undoLiveInterface();timeline->refresh();
        editing.saveFile(file);
        const auto savedBlocks=LiveDocument::read(file);
        file.deleteFile();
        liveCheck(live::channelItemTrack(savedBlocks.interfaceState,
                      activeBeforePatch,patchChannel)["patchOrder"].size()==2,
                  "#374 Upd1: group-deleted and Undo-restored blocks survive Show Save/Reopen");
    }
    {
        // #374 Windows Save regression: safely replace an existing show with a
        // large opaque VST3 blob through ONE sibling temporary file. The file
        // remains readable after two overwrites and no source show is changed.
        auto onDisk=editing.liveDocument->clone();
        const auto target=juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getNonexistentChildFile("live-save-overwrite",".mrlive",false);
        onDisk.write(target);
        liveCheck(target.existsAsFile()&&LiveDocument::read(target).interfaceState.isObject(),
                  "#374 First Save As produces a valid MR Live show");
        auto stateBlob=live::object();
        live::put(stateBlob,"component",juce::String::repeatedString("QUJD",262144));
        live::put(stateBlob,"controller","");
        live::put(live::map(onDisk.interfaceState,"patchStates"),
                  juce::Identifier("0123456789abcdef0123456789abcdef"),stateBlob);
        onDisk.write(target);
        const auto overwrittenShow=LiveDocument::read(target);
        liveCheck(overwrittenShow.interfaceState["patchStates"]
                      [juce::Identifier("0123456789abcdef0123456789abcdef")]
                      ["component"].toString().length()==1048576,
                  "#374 Save replaces existing show and keeps large VST3 state");
        onDisk.write(target);
        liveCheck(LiveDocument::read(target).signature()==onDisk.signature(),
                  "#374 A second Save replaces show without truncation or changed content");
        liveCheck(target.deleteFile(),"#374 Save test cleans its temporary show");
    }
}
// #309 point 4: native Studio-style channel DnD must be ONE show undo
// operation and must never reinterpret Backing as the next Playback root.
void liveChannelReorderSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);
    host.importLiveShow(fixture);
    host.setSize(1400,850);
    const auto root=live::primaryPlaybackId(host.liveDocument->interfaceState);
    liveCheck(root.isNotEmpty(),"#309 channel reorder fixture has primary Playback");
    auto* previewTimeline=dynamic_cast<LiveTimeline*>(liveComponent(host,"live-show-timeline"));
    liveCheck(previewTimeline!=nullptr,"#309 has native Timeline for drag preview");
    previewTimeline->refresh();
    const auto singleLane=previewTimeline->channelDragPreviewBounds(root);
    const auto dragImage=previewTimeline->channelDragPreview(root);
    liveCheck(!singleLane.isEmpty() && !dragImage.isNull() &&
              singleLane.getHeight()<=124 && dragImage.getHeight()==singleLane.getHeight() &&
              dragImage.getWidth()==singleLane.getWidth() &&
              dragImage.getHeight()<previewTimeline->getHeight(),
              "#309 Timeline drag thumbnail shows ONE channel, not the entire Timeline");
    // Mixer uses JUCE's default 60%-alpha ghost; the manually cropped
    // Timeline preview must match it so the insertion line is visible below.
    const int ghostAlpha=dragImage.getPixelAt(dragImage.getWidth()/2,
                                               dragImage.getHeight()/2).getAlpha();
    liveCheck(ghostAlpha>=150 && ghostAlpha<=155,
              "#309 Timeline one-channel drag ghost matches Mixer 60% opacity");
    juce::String alternate,player;
    host.editLiveInterface("Prepare channel order", [&](auto& state) {
        alternate=live::addChannel(state,"Playback","Alternate Backing");
        live::put(live::require(state,"channels",alternate),"playbackIndependent",true);
        player=live::addChannel(state,"Player","Reorder Player");
    });
    auto before=host.liveDocument->interfaceState.clone();
    std::map<juce::String,juce::String> originalChannels;
    for(const auto& row:*before["channels"].getArray())
        originalChannels[row["id"].toString()]=live::canonical(row);
    const auto channelIndex=[](const juce::var& show,const juce::String& channel) {
        if(const auto* rows=show["channels"].getArray())
            for(int i=0;i<rows->size();++i)
                if((*rows)[i]["id"].toString()==channel)return i;
        return -1;
    };
    const auto engine=host.app.engine();
    const auto revision=host.liveUiRevision;
    host.reorderLiveChannel(root,alternate,true);
    const auto& moved=host.liveDocument->interfaceState;
    liveCheck(channelIndex(moved,root)>channelIndex(moved,alternate) &&
              moved["performance"]["primaryPlaybackChannel"]==root &&
              live::primaryPlaybackId(moved)==root &&
              host.liveUiRevision==revision+1 &&
              host.app.engine()==engine,
              "#309 moving Backing below another Playback retains original primary identity and Core");
    for(const auto& row:*moved["channels"].getArray())
        liveCheck(originalChannels.at(row["id"].toString())==live::canonical(row),
                  "#309 reorder preserves each channel ID, mix, FX and routing");
    auto* timeline=dynamic_cast<LiveTimeline*>(liveComponent(host,"live-show-timeline"));
    auto* mixer=dynamic_cast<LiveMixer*>(liveComponent(host,"live-mixer"));
    liveCheck(timeline && mixer,"#309 uses real native Timeline and Mixer");
    timeline->refresh();mixer->sync();
    auto* rootStrip=liveComponent(*mixer,"live-mixer-strip-"+root);
    auto* alternateStrip=liveComponent(*mixer,"live-mixer-strip-"+alternate);
    liveCheck(rootStrip && alternateStrip,"#309 Mixer contains stable root and alternate strips");
    juce::DragAndDropTarget::SourceDetails primaryDrag(
        juce::var("mr-live-channel:"+root),mixer,{rootStrip->getX()+6,16});
    liveCheck(mixer->isInterestedInDragSource(primaryDrag),
              "#309 primary Playback root remains draggable from Mixer");
    liveCheck(rootStrip && alternateStrip &&
              rootStrip->getX()>alternateStrip->getX() &&
              timeline->playbackStemLaneBounds(root).getY()>
              timeline->playbackStemLaneBounds(alternate).getY(),
              "#309 Timeline and Mixer use the same new root channel order");
    host.undoLiveInterface();
    timeline->refresh();mixer->sync();
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,before) &&
              live::primaryPlaybackId(host.liveDocument->interfaceState)==root &&
              timeline->playbackStemLaneBounds(root).getY()<
              timeline->playbackStemLaneBounds(alternate).getY(),
              "#309 a single Undo restores all order and primary metadata");
    host.undoLiveInterface(true);
    timeline->refresh();mixer->sync();
    liveCheck(live::primaryPlaybackId(host.liveDocument->interfaceState)==root &&
              timeline->playbackStemLaneBounds(root).getY()>
              timeline->playbackStemLaneBounds(alternate).getY(),
              "#309 Redo restores both views without reassigning Playback");
    // Exercise the real Timeline drop target (not a direct model-only call).
    const auto bounds=timeline->playbackStemLaneBounds(alternate);
    // Channel lanes can extend beyond the visible viewport at 1400x850;
    // scroll the real JUCE viewport before sending a local-position drop.
    auto* timelineViewport=dynamic_cast<juce::Viewport*>(timeline->getChildComponent(0));
    liveCheck(timelineViewport!=nullptr,"#309 timeline exposes a scrolling channel viewport");
    timelineViewport->setViewPosition(timelineViewport->getViewPositionX(),
        juce::jmax(0,bounds.getY()-timeline->getHeight()/2));
    const int dropY=bounds.getY()+3-timelineViewport->getViewPositionY();
    liveCheck(dropY>=0 && dropY<timeline->getHeight(),
              "#309 synthetic drag target is inside the visible timeline");
    juce::DragAndDropTarget::SourceDetails fromTimeline(
        juce::var("mr-live-channel:"+root),timeline,{8,dropY});
    liveCheck(timeline->isInterestedInDragSource(fromTimeline),
              "#309 Timeline accepts channel drag payload");
    timeline->itemDropped(fromTimeline);
    livePump();timeline->refresh();mixer->sync();
    liveCheck(live::primaryPlaybackId(host.liveDocument->interfaceState)==root &&
              timeline->playbackStemLaneBounds(root).getY()<
              timeline->playbackStemLaneBounds(alternate).getY(),
              "#309 Timeline drop updates the same show order");
    // And the independent Mixer drop target, with stable channel IDs.
    auto* playerStrip=liveComponent(*mixer,"live-mixer-strip-"+player);
    rootStrip=liveComponent(*mixer,"live-mixer-strip-"+root);
    liveCheck(playerStrip && rootStrip,"#309 mixer keeps stable channel IDs after a drop");
    const int playerIndexBefore=channelIndex(host.liveDocument->interfaceState,player);
    juce::DragAndDropTarget::SourceDetails fromMixer(
        juce::var("mr-live-channel:"+player),mixer,{rootStrip->getX()+6,16});
    liveCheck(mixer->isInterestedInDragSource(fromMixer),
              "#309 Mixer accepts the same channel drag payload");
    mixer->itemDropped(fromMixer);
    livePump();timeline->refresh();mixer->sync();
    liveCheck(live::primaryPlaybackId(host.liveDocument->interfaceState)==root &&
              channelIndex(host.liveDocument->interfaceState,player)<
              channelIndex(host.liveDocument->interfaceState,root) &&
              channelIndex(host.liveDocument->interfaceState,player)!=playerIndexBefore,
              "#309 Mixer drop actually changes show order without changing Backing identity");
    const auto saved=fixture.getSiblingFile("live-channel-reorder-smoke.mrlive");
    host.saveFile(saved);
    const auto savedOrder=live::canonical(host.liveDocument->interfaceState["channels"]);
    host.openFile(saved);
    liveCheck(live::canonical(host.liveDocument->interfaceState["channels"])==savedOrder &&
              live::primaryPlaybackId(host.liveDocument->interfaceState)==root,
              "#309 Save/Reopen persists the order and stable Playback root");
    saved.deleteFile();
    // Synthesise Playback parent/stem metadata only in a detached model:
    // a stem may reorder within its group, but cannot escape its parent.
    auto grouped=host.liveDocument->interfaceState.clone();
    const auto firstStem=live::addChannel(grouped,"Playback","Stem 1");
    const auto nextStem=live::addChannel(grouped,"Playback","Stem 2");
    live::put(live::require(grouped,"channels",firstStem),"playbackParent",root);
    live::put(live::require(grouped,"channels",nextStem),"playbackParent",root);
    auto source=live::object(),stem1=live::object(),stem2=live::object();
    live::put(source,"file","root.wav");
    live::put(stem1,"id",firstStem);live::put(stem1,"file","stem1.wav");
    live::put(stem2,"id",nextStem);live::put(stem2,"file","stem2.wav");
    live::put(source,"stems",juce::Array<juce::var>{stem1,stem2});
    live::put(live::map(live::performance(grouped),"nativePlayback"),
              grouped["currentItem"].toString(),source);
    // Hidden stem lanes cannot originate a drag. Expand the group before
    // testing valid per-stem reordering (the native Timeline uses this flag).
    live::put(live::performance(grouped),"stemsExpanded",false);
    auto hiddenOrder=grouped["channels"].clone();
    liveCheck(!live::reorderChannel(hiddenOrder,grouped,nextStem,firstStem,false),
              "#309 collapsed Playback stems cannot start a hidden-lane reorder");
    live::put(live::performance(grouped),"stemsExpanded",true);
    auto rootOrder=grouped["channels"].clone();
    liveCheck(live::reorderChannel(rootOrder,grouped,root,alternate,true),
              "#309 primary Backing stays a draggable root even with a visible WAV/stem child");
    auto order=grouped["channels"].clone();
    liveCheck(live::reorderChannel(order,grouped,nextStem,firstStem,false),
              "#309 accepts a stem reorder inside its Playback group");
    live::put(grouped,"channels",order);
    auto invalid=grouped["channels"].clone();
    liveCheck(!live::reorderChannel(invalid,grouped,firstStem,player,true) &&
              live::canonical(invalid)==live::canonical(order) &&
              live::primaryPlaybackId(grouped)==root,
              "#309 rejects a stem drop outside its owning Playback group");
}
void liveEmptyStemChannelsSmoke(const juce::File& fixture) {
    Desktop host(true,false,true);
    host.importLiveShow(fixture);
    const auto root=live::primaryPlaybackId(host.liveDocument->interfaceState);
    const auto before=host.liveDocument->interfaceState.clone();
    juce::String stem;
    host.editLiveInterface("Add Stem Channel",[&](auto& state) {
        stem=live::addPlaybackStemChannel(state,root,"Planned stem");
    });
    liveCheck(live::find(host.liveDocument->interfaceState,"channels",stem)["playbackParent"].toString()==root &&
        live::canRemoveEmptyChannel(host.liveDocument->interfaceState,stem) &&
        !live::canRemoveEmptyChannel(host.liveDocument->interfaceState,root),
        "#508 empty child has stable ID and protects its parent without WAV");
    host.undoLiveInterface();
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,before),"#508 Add Stem Channel Undo");
    host.undoLiveInterface(true);
    liveCheck(live::find(host.liveDocument->interfaceState,"channels",stem).isObject(),"#508 Add Stem Channel Redo retains ID");
    host.renameLiveObject("channels",stem,"Renamed stem");
    liveCheck(live::find(host.liveDocument->interfaceState,"channels",stem)["name"].toString()=="Renamed stem",
        "#508 rename keeps child ID");
    struct SavedShow {
        juce::File file=juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getNonexistentChildFile("mr-live-empty-stem-508",".mrlive",false);
        ~SavedShow(){file.deleteFile();}
    } saved;
    host.liveDocument->write(saved.file);
    const auto reopened=LiveDocument::read(saved.file);
    liveCheck(live::sameShowValue(reopened.interfaceState,host.liveDocument->interfaceState),
        "#508 empty renamed channel and Item slots survive Save/Reopen");
    auto occupied=reopened.interfaceState.clone();
    const auto item=live::addItem(occupied,"Other Item");
    live::bindPlaybackSource(occupied,item,stem,"used.wav",false);
    liveCheck(!live::canRemoveEmptyChannel(occupied,stem),"#508 WAV used by another Item protects channel");
    bool rejected=false;
    try{live::removeEmptyChannel(occupied,stem);}catch(const std::exception&){rejected=true;}
    liveCheck(rejected && live::find(occupied,"channels",stem).isObject(),"#508 occupied channel cannot be removed programmatically");
    rejected=false;
    try{live::addPlaybackStemChannel(occupied,stem,"Nested");}catch(const std::exception&){rejected=true;}
    liveCheck(rejected,"#508 a child cannot become a nested Playback group");
    host.editLiveInterface("Remove empty channel",[&](auto& state){live::removeEmptyChannel(state,stem);});
    liveCheck(!live::find(host.liveDocument->interfaceState,"channels",stem).isObject(),"#508 remove free child");
    host.undoLiveInterface();
    liveCheck(live::find(host.liveDocument->interfaceState,"channels",stem)["name"].toString()=="Renamed stem",
        "#508 removing free child is undoable with ID and name intact");
}
void liveSeparateFirstStemSmoke(const juce::File& wave) {
    LiveDocument legacy;
    legacy.ensureInterface();
    auto& state=legacy.interfaceState;
    const auto group=live::addChannel(state,"Playback","Backing");
    const auto existing=live::addPlaybackStemChannel(state,group,"Drums");
    const auto otherGroup=live::addChannel(state,"Playback","Spare");
    auto backing=live::find(state,"channels",group);
    live::put(backing,"gain",-3.);
    live::put(backing,"pan",15.);
    const auto first=live::addItem(state,"First song");
    const auto second=live::addItem(state,"Second song");
    const auto unaffected=live::addItem(state,"Other song");
    live::insertEntry(state,first);
    live::insertEntry(state,second);
    for(const auto& item:{first,second}) {
        live::bindPlaybackSource(state,item,group,wave.getFullPathName(),false);
        auto source=live::playback(state,item);
        live::put(source,"gain",item==first?-7.:-10.);
        live::put(source,"outputs",juce::Array<juce::var>{0,1});
        live::put(live::map(live::require(state,"items",item),"playbackGroupGains"),group,-4.);
        live::setPlaybackRegions(state,item,{},live::defaultPlaybackRegions(source,.5,2.));
    }
    live::bindPlaybackSource(state,first,existing,wave.getFullPathName(),false);
    live::bindPlaybackSource(state,unaffected,otherGroup,wave.getFullPathName(),false);
    live::put(live::performance(state),"stemsExpanded",true);

    const auto original=wave.getSiblingFile("first-stem-legacy.mrlive");
    legacy.write(original);
    const auto originalDigest=mrs::sha256_file(live::mediaFsPath(original));
    const auto waveDigest=mrs::sha256_file(live::mediaFsPath(wave));
    const auto copy=live::writeManagedShowCopy(LiveDocument::read(original),wave.getSiblingFile("first-stem-copy.mrlive"));
    Desktop host(true,false,true);
    host.openFile(copy);
    const auto before=host.liveDocument->interfaceState.clone();
    liveCheck(live::hasPlaybackGroupWav(before,group),"#508 opening the old Show leaves its group WAVs bound");
    const auto copiedWave=juce::File(live::playback(before,first)["file"].toString());
    auto cueState=before.clone();
    auto cue=live::playback(cueState,second);
    live::put(cue,"cue",true);
    const auto beforeCue=cueState.clone();
    bool cueRejected=false;
    try{(void)live::separateFirstPlaybackStem(cueState,group,"Full Mix");}
    catch(const std::exception&){cueRejected=true;}
    liveCheck(cueRejected&&live::sameShowValue(cueState,beforeCue),"#508 group Cue prevents an ambiguous routing change");

    juce::String stem;
    host.editLiveInterface("Move group WAVs to first stem",[&](auto& model){
        stem=live::separateFirstPlaybackStem(model,group,"Full Mix");
    });
    const auto converted=host.liveDocument->interfaceState.clone();
    const auto channels=live::studioPlaybackChannels(converted,group);
    liveCheck(channels.size()==2&&channels[0]==stem&&channels[1]==existing&&
              !live::hasPlaybackGroupWav(converted,group)&&live::primaryPlaybackId(converted)==group,
              "#508 group header has no WAV and the moved stem is first in saved order");
    for(const auto& item:{first,second}) {
        const auto oldRow=live::playback(before,item);
        const auto newRow=live::playback(converted,item);
        liveCheck(live::playbackChannelId(converted,newRow)==stem&&newRow["file"]==oldRow["file"]&&
                  live::playbackRows(converted,item).size()==live::playbackRows(before,item).size()&&
                  live::sameShowValue(live::playbackRegions(converted,item,newRow),live::playbackRegions(before,item,oldRow))&&
                  live::playbackMix(converted,item,newRow)==live::playbackMix(before,item,oldRow)&&
                  live::playbackOutputs(newRow)==live::playbackOutputs(oldRow)&&
                  live::channelItemTrack(converted,item,stem)["playbackGain"]==oldRow["gain"],
                  "#508 conversion keeps WAV, clip timing, audible mix and routing for each Item");
    }
    liveCheck(live::sameShowValue(live::find(before,"channels",group),live::find(converted,"channels",group))&&
              live::sameShowValue(live::playback(before,unaffected),live::playback(converted,unaffected))&&
              live::sameShowValue(before["setlists"],converted["setlists"]),
              "#508 group settings and other Items remain intact");
    host.undoLiveInterface();
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,before),"#508 one Undo restores all legacy bindings");
    host.undoLiveInterface(true);
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,converted),"#508 Redo retains the new stem ID");
    host.renameLiveObject("channels",stem,"Concert mix");
    const auto renamed=host.liveDocument->interfaceState.clone();
    liveCheck(live::find(renamed,"channels",stem)["name"].toString()=="Concert mix"&&
              live::find(renamed,"channels",group)["name"].toString()=="Backing","#508 first stem renames independently");
    host.saveFile(copy);
    host.openFile(copy);
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,renamed)&&
              mrs::sha256_file(live::mediaFsPath(original))==originalDigest&&
              mrs::sha256_file(live::mediaFsPath(wave))==waveDigest&&
              mrs::sha256_file(live::mediaFsPath(copiedWave))==waveDigest,
              "#508 Save/Reopen preserves the conversion and the original Show and WAV are unchanged");
}
void liveEquivalentStemChannelsSmoke(const juce::File& wave) {
    Desktop host(true,false,true);
    host.createLive(wave.getSiblingFile("equivalent-stems.mrlive"));
    const auto show=host.documentFile();
    juce::String group,first,second,item,otherItem;
    host.editLiveInterface("Plan two stems",[&](auto& model){
        group=live::addChannel(model,"Playback","Backing");
        first=live::addPlaybackStemChannel(model,group,"First stem");
        second=live::addPlaybackStemChannel(model,group,"Second stem");
        item=live::addItem(model,"Move clips");
        otherItem=live::addItem(model,"Import directly");
        auto secondTrack=live::channelItemTrack(model,item,second);
        live::put(secondTrack,"playbackGain",-11.);
    });
    host.selectLiveItem(item);
    host.importLivePlaybackStem(item,first,wave);
    host.editLiveInterface("Split imported clip",[&](auto& model){
        auto binding=live::playback(model,item);
        live::put(binding,"gain",-5.);
        const auto whole=live::defaultPlaybackRegions(binding,.5,2.);
        live::setPlaybackRegions(model,item,{},live::splitPlaybackRegion(whole,"source",.25));
    });
    const auto before=host.liveDocument->interfaceState.clone();
    const auto originalClips=live::playbackRegions(before,item,live::playback(before,item));
    const auto selectedClip=originalClips[1]["id"].toString();
    const auto moved=host.moveLivePlaybackClip(item,{},second,selectedClip,.25,.5);
    const auto after=host.liveDocument->interfaceState.clone();
    const auto firstBinding=live::playback(after,item);
    const auto secondBinding=live::playbackStem(after,item,second);
    const auto firstClips=live::playbackRegions(after,item,firstBinding);
    const auto secondClips=live::playbackRegions(after,item,secondBinding);
    liveCheck(firstClips.size()==1&&secondClips.size()==1&&secondClips[0]["id"].toString()==moved&&
              secondClips[0]["start"]==juce::var(.5)&&firstBinding["file"]==secondBinding["file"]&&
              firstBinding["gain"]==juce::var(-5.)&&secondBinding["gain"]==juce::var(-11.)&&
              live::sameShowValue(before["channels"],after["channels"]),
              "#508 move only the selected clip sideways and in time without moving levels or copying media");
    bool rejected=false;
    try{(void)host.moveLivePlaybackClip(item,second,group,moved,0.,.5);}catch(const std::exception&){rejected=true;}
    liveCheck(rejected&&live::sameShowValue(host.liveDocument->interfaceState,after),"#508 Playback header rejects clip drops");
    host.undoLiveInterface();
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,before),"#508 one Undo restores both lanes");
    host.undoLiveInterface(true);
    const auto returned=host.moveLivePlaybackClip(item,second,first,moved,-.25,.5);
    const auto& roundTrip=host.liveDocument->interfaceState;
    const auto restored=live::playbackRegions(roundTrip,item,live::playback(roundTrip,item));
    liveCheck(returned==selectedClip&&live::sameShowValue(restored,originalClips)&&
              live::playbackRegions(roundTrip,item,live::playbackStem(roundTrip,item,second)).size()==0,
              "#508 the first stem also accepts a clip and the second no longer plays it");
    host.selectLiveItem(otherItem);
    host.importLivePlaybackStem(otherItem,second,wave);
    const auto beforeConflict=host.liveDocument->interfaceState.clone();
    const auto direct=live::playback(beforeConflict,otherItem);
    rejected=false;
    try{host.importLivePlaybackStem(otherItem,second,wave);}catch(const std::exception&){rejected=true;}
    liveCheck(rejected&&live::sameShowValue(host.liveDocument->interfaceState,beforeConflict)&&
              live::playbackChannelId(beforeConflict,direct)==second&&direct["exportedStemId"].isVoid()&&
              !live::playbackChannelHasSource(beforeConflict,otherItem,first),
              "#508 direct import targets the chosen second stem, stays manual and rejects overwrite");
    host.saveFile(show);
    host.openFile(show);
    liveCheck(live::sameShowValue(host.liveDocument->interfaceState,beforeConflict),
              "#508 first-stem moves and direct second-stem import survive Save/Reopen");
}
} // namespace
#ifdef MRS_HAS_VST3
static void liveInstrumentPoolSmoke(const juce::File& folder) {
    const auto fixture=juce::SystemStats::getEnvironmentVariable("MRS_LIVE_TEST_VST3",{});
    if(fixture.isEmpty())return;
    const auto module=folder.getChildFile("pool-instrument.vst3");
    liveCheck(juce::File(fixture).copyFileTo(module),"Copy hosted instrument fixture");
    const auto plugins=mrs::processing::probe_vst3(module.getFullPathName().toStdString());
    liveCheck(!plugins.empty(),"Probe hosted instrument fixture");
    mrs::NativeInsert instrument;
    instrument.id={"pool-instrument"};
    instrument.kind=mrs::InsertKind::vst3;
    instrument.plugin_path=plugins.front().path;
    instrument.class_id=plugins.front().class_id;
    instrument.plugin_name=plugins.front().name;
    const auto withSound=[&](float gain) {
        auto result=instrument;
        std::vector<std::byte> bytes(sizeof(gain));
        std::memcpy(bytes.data(),&gain,sizeof(gain));
        result.component_state=result.controller_state=mrs::SharedBytes(std::move(bytes));
        return result;
    };
    Desktop host(true,false,true);
    juce::String channel,itemA,itemB,patchA,alias,patchB,unused,missing,subB;
    host.editLiveInterface("Pool fixture",[&](auto& state) {
        channel=live::addChannel(state,"Instrument","Pool synth");
        itemA=live::addItem(state,"Pool A");
        itemB=live::addItem(state,"Pool B");
        const auto browserOnly=live::addItem(state,"Pool Browser only");
        auto& row=live::require(state,"channels",channel);
        patchA=live::addChannelPatch(state,row,{withSound(.25f)},"A","blue");
        alias=live::addChannelPatch(state,row,{withSound(.25f)},"Alias","blue");
        patchB=live::addChannelPatch(state,row,{withSound(.75f)},"B","blue");
        unused=live::addChannelPatch(state,row,{withSound(.4f)},"Unused","blue");
        auto absent=withSound(.6f);
        absent.plugin_path=folder.getChildFile("missing-instrument.vst3").getFullPathName().toStdString();
        missing=live::addChannelPatch(state,row,{absent},"Missing","blue");
        subB=live::createDefaultSubPatch(live::require(row,"patches",patchB),"blue");
        const auto assign=[&](const juce::String& item,const juce::String& patch,
                              double start,const juce::String& sub={}) {
            for(auto& track:live::array(live::require(state,"items",item),"tracks")) {
                if(track["channelId"].toString()!=channel)continue;
                auto block=live::blockSpan(start,2.);
                if(sub.isNotEmpty())block=live::fullDefaultSubPatchSpan(block,sub);
                auto& spans=live::property(track,"spans");
                live::put(spans,juce::Identifier(patch),block);
                live::array(track,"patchOrder").add(patch);
            }
        };
        assign(itemA,patchA,0.);
        assign(itemA,alias,2.);
        assign(itemA,patchB,4.,subB);
        assign(itemB,patchB,0.,subB);
        assign(itemB,missing,2.);
        assign(browserOnly,unused,0.);
        live::insertEntry(state,itemA);
        live::insertEntry(state,itemB);
        live::insertEntry(state,itemA);
    });
    const auto connect=[&](std::uint32_t block) {
        host.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,block,{}, {0,1},1});
    };
    connect(128);
    const auto counts=std::pair{LivePlaybackTestDevice::starts,LivePlaybackTestDevice::stops};
    const auto saved=live::canonical(host.liveDocument->interfaceState);
    const auto model=host.app.services().projects->state().project;
    const auto warm=[&] {
        for(int tick=0;tick<5;++tick)host.syncLiveInstrumentPool();
    };
    const auto graph=[&](const juce::String& patch,const juce::String& sub={}) {
        return host.liveInstrumentPool.at({channel,patch,sub})->graph;
    };
    warm();
    const auto a=graph(patchA),b=graph(patchB,subB);
    liveCheck(a&&b&&a==graph(alias)&&a!=b&&a->config().instrument,
              "Instrument pool shares identical sounds and keeps distinct vendor states apart");
    const auto value=[&](const auto& graph) {
        const auto parameters=graph->parameter_infos(instrument.id);
        const auto gain=std::find_if(parameters.begin(),parameters.end(),
                                    [](const auto& parameter){return parameter.id==100;});
        liveCheck(gain!=parameters.end(),"Prepared instrument exposes the fixture parameter");
        return gain->initial;
    };
    liveCheck(value(a)==.25f&&value(b)==.75f,"Each prepared VSTi restored its own vendor state");
    liveCheck(host.liveInstrumentPool.size()==4&&!graph(missing)&&
              host.liveInstrumentPool.at({channel,missing,{}})->error.isNotEmpty(),
              "Pool prepares only setlist references and retains missing-plugin failures");
    liveCheck(host.project()->tracks.empty()&&host.app.services().projects->state().project==model&&
              live::canonical(host.liveDocument->interfaceState)==saved&&
              counts==std::pair{LivePlaybackTestDevice::starts,LivePlaybackTestDevice::stops},
              "Pool warmup leaves Core tracks, transport device and show untouched");

    // Selection/transport do not own the warmed state. An edit does invalidate
    // the changed sound, while unrelated aliases retain their graph identity.
    live::put(host.liveDocument->interfaceState,"currentItem",itemB);
    ++host.liveUiRevision;
    host.app.play();
    std::array<float,256> output{};
    host.app.engine()->process(nullptr,output.data(),128);
    warm();
    host.app.stop();
    host.app.engine()->process(nullptr,output.data(),128);
    warm();
    liveCheck(graph(patchA)==a&&graph(patchB,subB)==b,
              "Prepared instruments survive Play, Stop and Item selection");
    host.editLiveInterface("Change prepared state",[&](auto& state) {
        auto& patch=live::require(live::require(state,"channels",channel),"patches",patchB);
        live::put(patch,"inserts",live::encodeLivePatchInserts(state,{withSound(.8f)}));
    });
    warm();
    const auto edited=graph(patchB,subB);
    liveCheck(graph(patchA)==a&&edited&&edited!=b&&value(edited)==.8f,
              "Updating opaque state replaces only the changed sound");
    host.undoLiveInterface(false);
    warm();
    const auto restored=graph(patchB,subB);
    liveCheck(graph(patchA)==a&&restored&&restored!=edited&&value(restored)==.75f,
              "Undo reconciles retained instruments with the restored state");
    connect(256);
    warm();
    liveCheck(graph(patchA)&&graph(patchA)!=a&&graph(patchA)->config().max_block==256,
              "Audio reconnect invalidates prepared instruments");

    const auto pooledA=graph(patchA),pooledB=graph(patchB,subB);
    mrs::Track track{mrs::Id{"live-input-"+channel.toStdString()},"Pool synth",mrs::TrackKind::instrument,{}};
    track.input=-2; // Core instruments have no physical audio input.
    track.inserts={withSound(.5f)};
    track.mix.gain=.5f;
    const auto trackId=track.id;
    host.app.update_live_channels({}, {track});
    host.liveChannelTracks.emplace(channel,trackId);
    auto& showState=host.liveDocument->interfaceState;
    auto& channelRow=live::require(showState,"channels",channel);
    live::put(channelRow,"liveInput",live::liveInputProfile(track,"","Live PCM test",track.inserts));
    const auto select=[&](const juce::String& item) {
        live::put(showState,"currentItem",item);
        host.livePlaybackItem=item;
        ++host.liveUiRevision;
        warm();
    };
    const auto handoffDevice=std::pair{LivePlaybackTestDevice::starts,LivePlaybackTestDevice::stops};
    const auto engine=host.app.engine();
    std::array<float,512> audio{};
    const auto block=[&] {engine->process(nullptr,audio.data(),256);};
    const auto tick=[&] {host.app.poll();host.syncLivePatchSchedule();block();host.app.poll();};
    const auto activeIdentity=[&] {return host.app.insert_runtime_identity(trackId);};
    const auto note=[&](mrs::processing::MidiKind kind,std::uint8_t key,std::uint8_t value) {
        liveCheck(engine->enqueue_live_midi({engine->midi_generation(),0,{0,kind,0,key,value}}),
                  "Queue hosted fixture MIDI");
    };
    select(itemB);
    host.applyLiveItemDefaultPatches();
    tick();
    liveCheck(activeIdentity()==pooledB->instance_identity(),"Item default adopts the exact pooled Sub-patch in Stop");
    host.loadStoppedLiveTimelinePatches(itemB,2.);
    tick();
    liveCheck(activeIdentity()==pooledB->instance_identity()&&host.livePreloadError.startsWith("Patch: "),
              "Missing VSTi leaves the previous instrument active");

    select(itemA);
    host.applyLiveItemDefaultPatches();
    tick();
    liveCheck(activeIdentity()==pooledA->instance_identity()&&host.project()->tracks.front().inserts==std::vector{withSound(.25f)},
              "Stop handoff publishes the corresponding Core insert state");
    const auto level=[&] {return (std::max)(std::abs(audio[510]),std::abs(audio[511]));};
    host.app.play();
    block();
    note(mrs::processing::MidiKind::note_on,61,127);
    block();
    const auto oneNote=level();
    note(mrs::processing::MidiKind::cc,64,127);
    block(); // Let the instrument observe pedal-down before releasing the key.
    note(mrs::processing::MidiKind::note_off,61,0);
    block();
    const auto sustained=level();
    note(mrs::processing::MidiKind::note_on,60,127);
    block();
    const auto twoNotes=level();
    std::cout<<"#498 outgoing VSTi levels: one="<<oneNote<<" sustained="<<sustained
             <<" held+sustained="<<twoNotes<<" transport="<<static_cast<int>(engine->state().playback)
             <<" droppedMidi="<<engine->midi_dropped()<<" fault="<<engine->metrics().processing_fault<<'\n';
    liveCheck(oneNote>.03f&&std::abs(sustained-oneNote)<.01f&&std::abs(twoNotes-2.f*oneNote)<.01f,
              "A audibly holds the first note via sustain and a second via the key before handoff");

    // Advance the actual transport across the B Sub-patch boundary. A seek or
    // Stop here would panic A and would mask a missing handoff release.
    for(int count=0;count<1700&&activeIdentity()!=pooledB->instance_identity();++count)tick();
    liveCheck(activeIdentity()==pooledB->instance_identity()&&engine->state().playback==mrs::PlaybackState::playing,
              "Play crossed into B on the retained graph with continuous transport");
    std::array<float,512> retiredOutput{};
    pooledA->process(retiredOutput.data(),256);
    liveCheck(retiredOutput.back()==0.f,"Detached A has already released held notes and sustain");
    note(mrs::processing::MidiKind::note_on,62,127);
    block();
    liveCheck(std::abs(level()-3.f*oneNote)<.02f,"Only B responds, with the original channel fader");
    host.app.stop();
    block();
    host.loadStoppedLiveTimelinePatches(itemA,0.);
    tick();
    liveCheck(activeIdentity()==pooledA->instance_identity()&&audio.back()==0.f&&
              handoffDevice==std::pair{LivePlaybackTestDevice::starts,LivePlaybackTestDevice::stops}&&
              host.project()->tracks.front().mix.gain==.5f&&
              live::decodeLiveInputProfile(channelRow["liveInput"]).inserts==track.inserts,
              "A returns silent and unchanged, with the same device, fader and authored profile");

    const live::InstrumentPatchReference rackA{channel,patchA,{}},rackB{channel,patchB,subB};
    host.syncLivePatchSchedule(); // publish the acknowledged A selection
    host.setLiveInstrumentOutput(rackA,{.5f,false});
    host.setLiveInstrumentOutput(rackB,{.25f,true});
    note(mrs::processing::MidiKind::note_on,63,127);
    block();block();
    liveCheck(std::abs(level()-.5f*oneNote)<.01f,"Rack gain scales only the instrument output");
    note(mrs::processing::MidiKind::cc,64,127);
    block();
    note(mrs::processing::MidiKind::note_off,63,0);
    block();
    liveCheck(level()>.01f,"Rack fixture holds a note under sustain before Bypass");
    host.setLiveInstrumentOutput(rackA,{.5f,true});
    block();block();
    liveCheck(level()==0.f&&host.project()->tracks.front().mix.gain==.5f,
              "Instrument Bypass silences its output independently of the fader");
    note(mrs::processing::MidiKind::cc,64,127);
    note(mrs::processing::MidiKind::note_on,65,127);
    block();
    host.undoLiveInterface(false);
    block();block();
    liveCheck(level()==0.f,"Rack Bypass releases held notes and blocks new input until re-enabled");
    note(mrs::processing::MidiKind::note_on,66,127);
    block();
    liveCheck(std::abs(level()-.5f*oneNote)<.01f,"Rack Undo restores MIDI and instrument output");

    warm();
    LiveMixer rack(host);
    const juce::Rectangle<int> originalStripBounds{320,220,780,400};
    constexpr int trackHeaderWidth=152;
    rack.setDockBounds(originalStripBounds,trackHeaderWidth);
    // A prepared alternate is bypassed in the Rack even when its saved
    // output settings enable it for a later Patch/Sub-patch transition.
    host.setLiveInstrumentOutput(rackB,{.25f,false});
    rack.sync();
    const auto* rackViewport=liveComponent(rack,"live-instrument-rack");
    const auto* stripViewport=liveComponent(rack,"live-mixer-strips");
    const auto activeKey=channel+"|"+patchA+"|";
    const auto inactiveKey=channel+"|"+patchB+"|"+subB;
    const auto* activeStatus=dynamic_cast<juce::Label*>(liveComponent(rack,"live-instrument-rack-status:"+activeKey));
    const auto* inactiveStatus=dynamic_cast<juce::Label*>(liveComponent(rack,"live-instrument-rack-status:"+inactiveKey));
    auto* open=dynamic_cast<juce::TextButton*>(liveComponent(rack,"live-instrument-rack-editor:"+inactiveKey));
    liveCheck(rackViewport&&rackViewport->isVisible()&&rackViewport->getRight()<=trackHeaderWidth&&
              stripViewport&&stripViewport->getBounds()+rack.getPosition()==originalStripBounds,
              "The Rack fits under track headers without shifting the Mixer strip viewport");
    liveCheck(activeStatus&&activeStatus->getText().startsWith("Active")&&
              inactiveStatus&&inactiveStatus->getText().startsWith("Bypass")&&
              inactiveStatus->getText().endsWith("Ready")&&open&&open->isEnabled(),
              "Loaded inactive VSTi reads Bypass and Ready even with saved output enabled");
    open->onClick();
    liveCheck(host.message.isEmpty()&&activeIdentity()==pooledA->instance_identity()&&
              !host.windows.empty()&&host.windows.back()->isVisible(),
              "Opening an inactive VSTi editor leaves A active");
    host.closeEditors();
    warm();
    const auto alternate=graph(patchB,subB);
    auto* power=dynamic_cast<juce::TextButton*>(liveComponent(rack,"live-instrument-rack-bypass:"+inactiveKey));
    liveCheck(power&&power->isEnabled()&&alternate,"Ready inactive instrument has a Power action");
    host.app.play();
    block();
    power->onClick();
    tick();tick();
    liveCheck(host.message.isEmpty()&&activeIdentity()==alternate->instance_identity()&&
              engine->state().playback==mrs::PlaybackState::playing,
              "Power activates the prepared alternate and keeps it selected within the current Timeline sound");
    host.app.stop();
    block();
    host.loadStoppedLiveTimelinePatches(itemA,0.);
    tick(); // The audio thread adopts A and Application acknowledges the graph.
    tick(); // Live publishes the acknowledged Patch identity before enabling authoring.
    liveCheck(activeIdentity()==pooledA->instance_identity()&&host.canAuthorLiveInstrument(),
              "Explicit Stop seek restores A and enables authoring after Live acknowledges the switch");
    host.setLiveInstrumentOutput(rackB,{.25f,true});

    const auto currentItemBeforeEditor=host.liveDocument->interfaceState["currentItem"].toString();
    const auto itemsBeforeEditor=host.liveDocument->interfaceState["items"].clone();
    warm();
    host.openLiveInsertEditor(channel,instrument.id);
    auto& editWindow=*host.windows.back();
    auto* patchMenu=dynamic_cast<juce::ComboBox*>(liveComponent(editWindow,"live-rack-editor-patch"));
    auto* subMenu=dynamic_cast<juce::ComboBox*>(liveComponent(editWindow,"live-rack-editor-sub-patch"));
    auto* updateButton=dynamic_cast<juce::TextButton*>(liveComponent(editWindow,"live-rack-editor-update"));
    liveCheck(patchMenu&&subMenu&&updateButton&&patchMenu->getText()=="A"&&
              subMenu->getText()=="Default (Patch)","Rack editor exposes its Patch and dependent base choice");
    for(int i=0;i<patchMenu->getNumItems();++i)
        if(patchMenu->getItemText(i)=="B") {
            patchMenu->setSelectedItemIndex(i,juce::sendNotificationSync);
            break;
        }
    liveCheck(patchMenu->getText()=="B"&&subMenu->getNumItems()==2,
              "Selecting another Patch refreshes the dependent Sub-patch list");
    subMenu->setSelectedItemIndex(1,juce::sendNotificationSync);
    const auto nativeParent=static_cast<HWND>(editWindow.getPeer()->getNativeHandle());
    const auto nativeHost=FindWindowExW(nativeParent,nullptr,L"STATIC",L"MR Live instrument");
    const auto nativeEditor=FindWindowExW(nativeHost,nullptr,L"MRSVstFixtureEditor",nullptr);
    liveCheck(nativeHost&&nativeEditor&&subMenu->getSelectedItemIndex()==1,
              "Sub-patch selection reattaches the original vendor editor");
    SendMessageW(nativeEditor,WM_COMMAND,MAKEWPARAM(2,BN_CLICKED),0);
    updateButton->onClick();
    liveCheck(host.message.isEmpty()&&host.liveInstrumentEditorInserts(rackB).front()==withSound(.625f)&&
              activeIdentity()==pooledA->instance_identity()&&
              handoffDevice==std::pair{LivePlaybackTestDevice::starts,LivePlaybackTestDevice::stops},
              "Update captures the inactive Sub-patch by ID without changing the routed VSTi or device");
    SendMessageW(nativeEditor,WM_COMMAND,MAKEWPARAM(2,BN_CLICKED),0);
    const auto savedMutation=host.liveEdits.mutation;
    updateButton->onClick();
    liveCheck(host.message.isEmpty()&&host.liveEdits.mutation==savedMutation,
              "Update succeeds without an Undo step when the vendor reports the same sound");
    SendMessageW(nativeEditor,WM_COMMAND,MAKEWPARAM(2,BN_CLICKED),0);
    editWindow.closeButtonPressed();
    liveCheck(!editWindow.isVisible()&&host.liveEdits.mutation==savedMutation,
              "A vendor edit notification without a state change does not prevent closing");
    host.closeEditors();
    host.undoLiveInterface(false);
    liveCheck(host.liveInstrumentEditorInserts(rackB).front()==withSound(.75f),"Rack Update is undoable");
    host.undoLiveInterface(true);
    liveCheck(host.liveInstrumentEditorInserts(rackB).front()==withSound(.625f),"Rack Redo restores the updated Sub-patch");
    warm();

    liveCheck(host.canAuthorLiveInstrument(),"Library Undo/Redo leaves the Rack editor available in Stop");
    auto author=host.prepareLiveInstrumentEditor(rackB);
    host.saveLiveInstrumentEditor(author,Desktop::LiveInstrumentEditorSave::newSubPatch,"Rack variation");
    const auto clonedSub=author.ref;
    liveCheck(clonedSub.patchId==patchB&&clonedSub.subPatchId!=subB&&
              host.liveInstrumentEditorInserts(clonedSub).front()==withSound(.625f),
              "New Sub-patch captures the selected sound under another ID");
    host.saveLiveInstrumentEditor(author,Desktop::LiveInstrumentEditorSave::newPatch,"Rack copy");
    const auto clonedPatch=author.ref;
    liveCheck(clonedPatch.patchId!=patchB&&clonedPatch.subPatchId.isEmpty()&&
              host.liveInstrumentEditorInserts(clonedPatch).front()==withSound(.625f)&&
              live::sameShowValue(itemsBeforeEditor,host.liveDocument->interfaceState["items"])&&
              host.liveDocument->interfaceState["currentItem"].toString()==currentItemBeforeEditor,
              "New Patch captures unchanged references and leaves Item timelines intact");

    const auto libraryChannel=live::find(host.liveDocument->interfaceState,"channels",channel);
    const auto libraryPatch=live::find(libraryChannel,"patches",clonedPatch.patchId);
    const auto defaultSub=libraryPatch["subPatches"][0]["id"].toString();
    const live::InstrumentPatchReference opaqueEdit{channel,clonedPatch.patchId,defaultSub};
    host.openLiveRackEditor(opaqueEdit);
    auto& opaqueWindow=*host.windows.back();
    auto* opaqueUpdate=dynamic_cast<juce::TextButton*>(liveComponent(opaqueWindow,"live-rack-editor-update"));
    const auto opaqueParent=static_cast<HWND>(opaqueWindow.getPeer()->getNativeHandle());
    const auto opaqueHost=FindWindowExW(opaqueParent,nullptr,L"STATIC",L"MR Live instrument");
    const auto opaqueView=FindWindowExW(opaqueHost,nullptr,L"MRSVstFixtureEditor",nullptr);
    liveCheck(opaqueHost&&opaqueView&&opaqueUpdate,"Open a Parameters Sub-patch in the Rack editor");
    SendMessageW(opaqueView,WM_COMMAND,MAKEWPARAM(3,BN_CLICKED),0);
    opaqueUpdate->onClick();
    liveCheck(host.message.isEmpty()&&host.liveInstrumentEditorInserts(opaqueEdit).front()==withSound(.875f),
              "Update saves an opaque vendor preset change even when exposed parameters match");
    host.closeEditors();

    const auto save=folder.getChildFile("instrument-rack.mrlive");
    host.liveDocument->write(save);
    const auto reopened=LiveDocument::read(save);
    const auto reopenedChannel=live::find(reopened.interfaceState,"channels",channel);
    const auto reopenedA=live::find(reopenedChannel,"patches",patchA);
    const auto reopenedB=live::find(reopenedChannel,"patches",patchB);
    const auto outputA=live::instrumentOutput(reopenedA);
    const auto outputB=live::instrumentOutput(reopenedB,live::find(reopenedB,"subPatches",subB));
    liveCheck(outputA.gain==.5f&&!outputA.bypass&&outputB.gain==.25f&&outputB.bypass,
              "Patch and Sub-patch preserve independent Rack controls through Save/Open");
    liveCheck(live::find(reopenedB,"subPatches",clonedSub.subPatchId).isObject()&&
              live::find(reopenedChannel,"patches",clonedPatch.patchId).isObject()&&
              live::sameShowValue(itemsBeforeEditor,reopened.interfaceState["items"]),
              "Rack editor saves new library IDs without rewriting Item assignments");
}
#endif

void liveInterfaceSmoke(const juce::File &fixture) {
    liveEmptyStemChannelsSmoke(fixture);
    live::test::playbackViews();
    live::test::timelineEditing();
    live::test::clipEditing();
    live::test::clipRegionPatches();
    live::test::clipRegionEditTimings();
    live::test::performancePolicies();
    live::test::performanceModeEdits();
    live::test::performanceModeEditTimings();
    live::test::showValueEquality();
    live::test::channelPatchLibrary();
    live::test::subPatchChainVariants();
    live::test::subPatchRailGeometry();
    live::test::subPatchAuthoringE();
    live::test::patchBlockAuthoring();
    live::test::editProtocol();
    live::test::showContextSelection();
    {
        auto moveState=live::empty();
        const auto groupId=live::addChannel(moveState,"Playback","Backing");
        const auto sourceLane=live::addChannel(moveState,"Playback","Bass");
        const auto targetLane=live::addChannel(moveState,"Playback","Bass new");
        const auto occupiedLane=live::addChannel(moveState,"Playback","Drums");
        for(const auto& lane:{sourceLane,targetLane,occupiedLane})
            live::put(live::require(moveState,"channels",lane),"playbackParent",groupId);
        const auto movedItem=live::addItem(moveState,"Stem move");
        live::bindPlaybackSource(moveState,movedItem,sourceLane,"bass.wav",false);
        live::bindPlaybackSource(moveState,movedItem,occupiedLane,"drums.wav",false);
        auto movedRow=live::playback(moveState,movedItem);
        live::put(movedRow,"exportedStemId","bass-source");
        live::put(movedRow,"gain",-3.);
        const auto authoredRegions=live::defaultPlaybackRegions(movedRow,1.,2.);
        live::setPlaybackRegions(moveState,movedItem,{},authoredRegions);
        live::put(live::performance(moveState),"stemsExpanded",true);
        const auto moveLanes=live::playbackLanes(moveState);
        liveCheck(std::any_of(moveLanes.begin(),moveLanes.end(),[&](const auto& lane){return lane.channel==targetLane&&lane.child;}),
                  "#437 empty named child visible as a drop target");
        const auto moveBefore=moveState.clone();
        bool collisionRejected=false;
        try{live::movePlaybackLane(moveState,movedItem,{},occupiedLane);}catch(const std::exception&){collisionRejected=true;}
        liveCheck(collisionRejected&&live::sameShowValue(moveState,moveBefore),"#437 occupied stem drop is nonmutating");
        live::movePlaybackLane(moveState,movedItem,{},targetLane);
        const auto moved=live::playback(moveState,movedItem);
        liveCheck(live::playbackChannelId(moveState,moved)==targetLane&&moved["exportedStemId"].toString()=="bass-source"&&
                  moved["gain"]==juce::var(-3.)&&!live::playbackChannelHasSource(moveState,movedItem,sourceLane)&&
                  live::sameShowValue(live::playbackRegions(moveState,movedItem,moved),authoredRegions),
                  "#437 moving a stem retains source ID, gain, and regions");
        live::validatePlayback(moveState);
        live::ShowContextSong nextTiming;
        nextTiming.sourceMeter="3/4";nextTiming.bpm=90.;nextTiming.lengthBars=2.;
        live::put(live::require(moveState,"items",movedItem),"bars",1.);
        live::put(live::require(moveState,"items",movedItem),"duration",2.);
        auto secondRow=live::playbackStem(moveState,movedItem,occupiedLane);
        live::put(secondRow,"exportedStemId","drum-source");
        const auto beforeTiming=live::canonical(moveState);
        bool partialRejected=false;
        try{live::studioUpdateTiming(moveState,movedItem,nextTiming,4.,1.e-7,{"bass-source"},true);}
        catch(const std::exception&){partialRejected=true;}
        liveCheck(partialRejected&&live::canonical(moveState)==beforeTiming,"#437 partial timing update cannot change concert state");
        live::studioUpdateTiming(moveState,movedItem,nextTiming,4.,1.e-7,{"bass-source","drum-source"},true);
        live::validateStudioUpdatedBounds(moveState,movedItem);
        liveCheck(live::find(moveState,"items",movedItem)["meter"].toString()=="3/4"&&
                  live::find(moveState,"items",movedItem)["tempo"]==juce::var(90.)&&
                  live::find(moveState,"items",movedItem)["duration"]==juce::var(4.)&&
                  live::sameShowValue(live::playbackRegions(moveState,movedItem,live::playback(moveState,movedItem)),authoredRegions),
                  "#437 compatible timing update retains audio seconds");
        auto rejectedDraft=moveState.clone();
        auto blockingSection=live::object();
        live::put(blockingSection,"id","timing-blocker");live::put(blockingSection,"name","Outro");
        live::put(blockingSection,"start",1.);live::put(blockingSection,"length",1.);
        live::setMusicalRows(rejectedDraft,movedItem,live::MusicalLane::sections,juce::Array<juce::var>{blockingSection});
        live::put(live::require(rejectedDraft,"items",movedItem),"bars",1.);
        bool extentRejected=false;
        try{live::validateStudioUpdatedBounds(rejectedDraft,movedItem);}catch(const std::exception&){extentRejected=true;}
        liveCheck(extentRejected,"#437 shortening cannot hide authored sections");
    }
    // Execute the Update Item musical merge in the targeted Live runtime,
    // rather than relying solely on the separate Studio export smoke.
    {
        auto musicalState=live::empty();
        const auto musicalItem=live::addItem(musicalState,"Musical update");
        auto authoredSection=live::object();
        live::put(authoredSection,"id","update-section");
        live::put(authoredSection,"name","Intro");
        live::put(authoredSection,"start",0.);
        live::put(authoredSection,"length",1.);
        live::put(authoredSection,"color","blue");
        live::setMusicalRows(musicalState,musicalItem,live::MusicalLane::sections,juce::Array<juce::var>{authoredSection});
        live::setPerformanceMode(musicalState,musicalItem,"update-section",mrs::PerformanceMode::loop);
        auto importedSection=authoredSection.clone();
        live::put(importedSection,"id","new-source-id");
        importedSection.getDynamicObject()->removeProperty("color");
        live::studioUpdateMusicalLane(musicalState,musicalItem,live::MusicalLane::sections,juce::Array<juce::var>{importedSection});
        liveCheck(live::sameShowValue(live::musicalRows(musicalState,musicalItem,live::MusicalLane::sections)[0],authoredSection)&&
                  live::itemPerformanceMode(musicalState,"update-section")==mrs::PerformanceMode::loop,
                  "#437 matching section retains ID, color and performance mode");
        const auto protectedState=live::canonical(musicalState);
        bool rejectedSection=false;
        try{live::studioUpdateMusicalLane(musicalState,musicalItem,live::MusicalLane::sections,juce::Array<juce::var>{});}
        catch(const std::exception&){rejectedSection=true;}
        liveCheck(rejectedSection&&live::canonical(musicalState)==protectedState,
                  "#437 protected section removal is rejected without mutation");
    }
    live::test::studioOneShowReader();
    live::test::studioOneImportPlan();
    // #309 point 5: left-of-centre advances naturally, then centred follow
    // starts, with a bounded first correction and no backwards/end jumps.
    liveCheck(LiveTimeline::followScrollX(80,0,400,1600)==0 &&
              LiveTimeline::followScrollX(199,0,400,1600)==0 &&
              LiveTimeline::followScrollX(264,0,400,1600)==64 &&
              LiveTimeline::followScrollX(360,64,400,1600,true)==160 &&
              LiveTimeline::followScrollX(300,160,400,1600,true)==160 &&
              LiveTimeline::followScrollX(2500,1450,400,1600,true)==1600,
              "#309 Follow Playhead waits for centre, follows, clamps end and never jumps backwards");
    liveChannelReorderSmoke(fixture);
    // 0.8.11-Upd3: Live dock preference is independent of Studio mixer,
    // backwards-compatible and never stored inside a .mrlive show.
    {
        ViewSettings preferences;
        preferences.mixerHeight=365;
        preferences.liveMixerHeight=620;
        const auto decoded=ViewSettings::decode(preferences.encode());
        liveCheck(decoded.liveMixerHeight==620 && decoded.mixerHeight==365,
                  "Live mixer height persists independently of Studio mixer");
        auto legacy=juce::JSON::parse(preferences.encode());
        legacy.getDynamicObject()->removeProperty("liveMixerHeight");
        liveCheck(ViewSettings::decode(juce::JSON::toString(legacy)).liveMixerHeight==340,
                  "Legacy settings use default Live mixer height");
        auto show=live::empty();
        const auto item=live::addItem(show,"Zoom regression");
        live::setItemView(show,item,"scale",16.*1.25);
        liveCheck(std::abs(static_cast<double>(
            show["performance"]["arrangement"][juce::Identifier(item)]["scale"])-20.)<1.e-7,
            "Live zoom-in matches Studio 1.25x gradation");
        live::setItemView(show,item,"scale",20.*.8);
        liveCheck(std::abs(static_cast<double>(
            show["performance"]["arrangement"][juce::Identifier(item)]["scale"])-16.)<1.e-7,
            "Live zoom-out matches Studio 0.8x gradation");
        live::validate(show);
    }
    // Save must clear dirty for realistic fractional channel/plugin values,
    // without JSON's default precision changing the comparison baseline.
    for(const double gainValue:{static_cast<double>(0.8912509f),static_cast<double>(0.001f),0.12345678901234566}){
        LiveDocument precisionShow;precisionShow.interfaceState=live::object();
        auto channel=live::object();live::put(channel,"gain",gainValue);
        live::put(precisionShow.interfaceState,"channels",juce::Array<juce::var>{channel});
        const auto baseline=precisionShow.savedComparisonSnapshot();
        const auto written=juce::JSON::parse(juce::JSON::toString(precisionShow.interfaceState,false,17));
        liveCheck(live::sameShowValue(precisionShow.interfaceState,baseline.interfaceState)&&
                  live::sameShowValue(precisionShow.interfaceState,written),
                  "Save baseline and written values agree for fractional mixer settings");
        live::put(precisionShow.interfaceState["channels"].getArray()->getReference(0),"gain",gainValue+.001);
        liveCheck(!live::sameShowValue(precisionShow.interfaceState,baseline.interfaceState),
                  "A real mixer edit after Save still differs from its independent baseline");
    }
    liveTimelineAuthoringSmoke(fixture);
    liveCheck(fixture.existsAsFile(), "Pass --show-fixture with the editor show fixture");
    const auto original = fixture.loadFileAsString();
    const auto imported = live::importDemo(original);
    const auto id = imported["items"][0]["id"].toString(), second = imported["items"][1]["id"].toString();
    liveCheck(imported["items"].size() == 3 && imported["folders"].size() == 2 && imported["channels"].size() == 4,
              "Import preserves authoring collections");
    liveCheck(static_cast<int>(imported["performance"]["itemCardLayout"]["height"]) == 53 &&
                  !static_cast<bool>(imported["performance"]["showOrganizer"]),
              "User card settings override bundled defaults");
    liveCheck(live::progress(imported, id) == 50, "Recursive organizer progress");
    for (const float dpi : {1.f, 1.25f, 1.5f, 2.f}) {
        const juce::Rectangle<int> work(0, 0, juce::roundToInt(1920.f / dpi), juce::roundToInt(1040.f / dpi));
        const juce::BorderSize<int> frame(32, 8, 8, 8);
        const auto fitted = live::fitWindow({-200, -100, 1920, 1080}, work, frame, true);
        liveCheck(work.contains(frame.addedTo(fitted)), "Full Live window including title bar fits work area at DPI");
        const auto restored = live::fitWindow({4000, -800, 1920, 1080}, work, frame, false);
        liveCheck(work.contains(frame.addedTo(restored)), "Off-screen saved window is recovered after display changes");
    }
    const juce::Rectangle<int> secondMonitor(-1280, 0, 1280, 984);
    liveCheck(secondMonitor.contains(
                  juce::BorderSize<int>(32, 8, 8, 8)
                      .addedTo(live::fitWindow({100, -100, 1920, 1080}, secondMonitor, {32, 8, 8, 8}, false))),
              "Negative-coordinate secondary monitor is supported");
    const juce::Rectangle<int> contextArea(0, 0, 1200, 700);
    for (const auto pointer : {juce::Point<int>{348, 117}, juce::Point<int>{-800, 260}}) {
        const auto target = liveContextTarget(pointer);
        liveCheck(target.getPosition() == pointer && target.getWidth() == 1 && target.getHeight() == 1,
                  "Context target preserves screen coordinates and uses a one-pixel size");
    }
    liveCheck(liveContextBounds({100, 120}, {600, 520}, contextArea).getPosition() == juce::Point<int>(102, 122),
              "Context opens to bottom right of pointer");
    for (const auto pointer : {juce::Point<int>{0, 0}, {1199, 699}, {1199, 0}, {0, 699}})
        liveCheck(contextArea.contains(liveContextBounds(pointer, {600, 520}, contextArea)),
                  "Context remains inside workspace at every corner");
    ViewSettings appearance;
    liveCheck(appearance.liveMenuOpacity == .9, "Live context defaults to ten percent transparency");
    auto oldAppearance = juce::JSON::parse(appearance.encode());
    oldAppearance.getDynamicObject()->removeProperty("liveContextStyleVersion");
    oldAppearance.getDynamicObject()->setProperty("liveMenuOpacity", .85);
    liveCheck(ViewSettings::decode(juce::JSON::toString(oldAppearance)).liveMenuOpacity == .9,
              "Previous Live defaults migrate to accepted context opacity");
    appearance.liveUiZoom = 1.25;
    appearance.liveMenuOpacity = .7;
    appearance.liveWindowOpacity = .8;
    const auto savedAppearance = ViewSettings::decode(appearance.encode());
    liveCheck(savedAppearance.liveUiZoom == 1.25 && savedAppearance.liveMenuOpacity == .7 &&
                  savedAppearance.liveWindowOpacity == .8,
              "Appearance preferences round-trip outside show metadata");
    Theme isolatedTheme;
    isolatedTheme.setPopupOpacity(.7f);
    Theme studioTheme;
    liveCheck(isolatedTheme.popupOpacity() == .7f && studioTheme.popupOpacity() == popupFillAlpha,
              "Live popup opacity does not change Studio defaults");
    LiveLayout layout;
    liveCheck(layout.bounds("show.setlist", 1920, 1080) == juce::Rectangle<int>(0, 80, 380, 624),
              "Native geometry uses accepted v5");
    liveCheck(layout.bounds("control.transport", 1920, 1080).isEmpty() &&
                  layout.bounds("input.patches", 1920, 1080).isEmpty(),
              "Legacy layout blocks stay hidden");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getNonexistentChildFile("mr-live-interface", "", false);
    liveCheck(folder.createDirectory().wasOk(), "Native show temporary folder");
    {
        // Freeze the pre-0.8.6 document shape without using the current writer/validator.
        auto legacy = live::object();
        live::put(legacy, "schema", "mr-live-show"); live::put(legacy, "version", 2);
        live::put(legacy, "title", "Legacy percent pan"); live::put(legacy, "active", -1);
        live::put(legacy, "projects", juce::Array<juce::var>()); live::put(legacy, "itemProjects", live::object());
        auto state = imported.clone();
        const double pans[]{-100., 1., 75., -1.};
        for (int i = 0; i < state["channels"].size(); ++i) {
            auto channel = state["channels"][i]; live::put(channel, "pan", pans[i]);
        }
        auto row = live::object(); live::put(row, "file", "legacy.wav"); live::put(row, "gain", 0.);
        live::put(row, "mute", false); live::put(row, "solo", false);
        live::put(live::map(live::performance(state), "nativePlayback"), id, row);
        live::put(legacy, "interface", state);
        const auto file = folder.getChildFile("legacy-percent-pan.mrlive");
        const auto bytes = juce::JSON::toString(legacy, false, 17);
        liveCheck(file.replaceWithText(bytes), "Prepare legacy percent-pan save");
        const auto loaded = LiveDocument::read(file);
        liveCheck(file.loadFileAsString() == bytes, "Opening a legacy save does not rewrite the original");
        for (int i = 0; i < state["channels"].size(); ++i)
            liveCheck(static_cast<double>(loaded.interfaceState["channels"][i]["pan"]) == pans[i] &&
                          std::abs(live::channelPan(loaded.interfaceState["channels"][i]) - pans[i] / 100.) < .000001,
                      "Legacy percent pan retains both extremes and near-centre values");
        liveCheck(std::abs(live::playbackMix(loaded.interfaceState, id, live::playback(loaded.interfaceState, id)).pan - .75f) < .000001f,
                  "Legacy Playback pan is normalized only at the Core boundary");
        const auto roundtrip = folder.getChildFile("legacy-percent-pan-roundtrip.mrlive");
        loaded.write(roundtrip);
        const auto reopened = LiveDocument::read(roundtrip);
        liveCheck(live::canonical(reopened.interfaceState) == live::canonical(loaded.interfaceState),
                  "Legacy show round-trips without converting authored pan");
        auto invalid = state.clone(); auto channel = invalid["channels"][0]; live::put(channel, "pan", 101.);
        bool rejected = false;
        try { live::validate(invalid); } catch (const std::exception &) { rejected = true; }
        liveCheck(rejected, "Out-of-range show pan still fails validation");
    }
    // #298: saved physical input, routed mix and plugin state are SHOW metadata,
    // not a hidden .mrsproject. Reading must never arm a monitor automatically.
    {
        mrs::Track input;
        input.id=mrs::new_id();
        input.name="Guitar";
        input.kind=mrs::TrackKind::audio;
        input.input=0;
        input.input_monitor=true; // must not be serialized as active monitoring
        input.hardware_outputs={0,1};
        input.mix.gain=.75f;
        input.mix.pan=-.25f;
        const auto encoded=live::liveInputProfile(input,"Physical Input 1","Test ASIO device",{});
        const auto decoded=live::decodeLiveInputProfile(encoded);
        liveCheck(decoded.input==0 && decoded.name=="Physical Input 1" &&
                  decoded.device=="Test ASIO device" &&
                  decoded.outputs==input.hardware_outputs && decoded.mix==input.mix &&
                  decoded.inserts.empty() && encoded["monitor"].isVoid(),
                  "Live Input profile encodes physical binding/mix but never armed monitoring");
        const std::vector<std::byte> sampleState{std::byte{0},std::byte{0x7f},std::byte{0xff}};
        liveCheck(live::liveInputBytes(live::liveInputB64(sampleState))==sampleState &&
                  live::liveInputBytes(juce::String{}).empty(),
                  "VST3 component/controller bytes round-trip without loss");
        auto source=imported.clone();
        const auto channelId=source["channels"][0]["id"].toString();
        live::put(live::require(source,"channels",channelId),"liveInput",encoded);
        LiveDocument doc;doc.title="Profile saved";doc.interfaceState=source;
        const auto file=folder.getChildFile("live-input-profile.mrlive");
        doc.write(file);
        const auto reopened=LiveDocument::read(file);
        const auto saved=reopened.interfaceState["channels"][0]["liveInput"];
        liveCheck(reopened.projects.empty() && reopened.active==-1 &&
                  live::canonical(saved)==live::canonical(encoded) &&
                  live::decodeLiveInputProfile(saved).input==0,
                  "Standalone .mrlive preserves Live Input profile without Studio song/project refs");
        // Reproduction of user save failure: sample/VSTi plugin state can
        // exceed 256 KiB. 7 MiB raw expands to >8 MiB Base64 JSON, so this
        // exercises both the Core state cap and the .mrlive file-size cap.
        mrs::NativeInsert largeVst3;
        largeVst3.id=mrs::new_id();largeVst3.kind=mrs::InsertKind::vst3;
        largeVst3.plugin_path="test-large-state.vst3";
        largeVst3.class_id="0123456789abcdef0123456789abcdef";
        largeVst3.plugin_name="Large VST3 State";
        largeVst3.component_state.assign(7u*1024u*1024u,std::byte{0x3f});
        largeVst3.validate();
        auto largeShow=doc.clone();
        const auto cleanBaseline=largeShow.savedComparisonSnapshot();
        liveCheck(live::sameShowValue(largeShow.interfaceState,cleanBaseline.interfaceState),
                  "Saved comparison snapshot matches a cloned small show before large VST3 assignment");
        live::put(live::require(largeShow.interfaceState,"channels",channelId),"liveInput",
                  live::liveInputProfile(input,"Physical Input 1","Test ASIO device",{largeVst3}));
        const auto largeFile=folder.getChildFile("large-vst3-state.mrlive");
        largeShow.write(largeFile);
        liveCheck(largeFile.getSize()>8ll*1024ll*1024ll,
                  "Large VST3 test must exceed previous 8 MiB show file limit");
        const auto largeLoaded=LiveDocument::read(largeFile);
        const auto roundtripState=live::decodeLiveInputProfile(
            live::find(largeLoaded.interfaceState,"channels",channelId)["liveInput"]);
        liveCheck(roundtripState.inserts.size()==1 &&
                  roundtripState.inserts[0].component_state==largeVst3.component_state &&
                  roundtripState.inserts[0].class_id==largeVst3.class_id,
                  "VST3 state greater than 256 KiB survives whole-show save/reopen");
        // Regression for UI starvation with large VSTi state: Playback's
        // 30 Hz mix key depends on scalar mixer values, not binary VST3 blobs.
        const auto selectedItem=largeLoaded.interfaceState["currentItem"].toString();
        const auto baselineMixKey=live::playbackMixKey(largeLoaded.interfaceState,selectedItem);
        liveCheck(baselineMixKey.getNumBytesAsUTF8()<16*1024,
                  "Playback polling key must remain small with multi-megabyte VST3 preset data");
        auto modifiedShow=largeLoaded.interfaceState.clone();
        liveCheck(live::sameShowValue(modifiedShow,largeLoaded.interfaceState),
                  "Deep-cloned show is unchanged without JSON serialization");
        {
            auto channel=live::require(modifiedShow,"channels",channelId);
            auto profile=channel["liveInput"];
            auto insert=profile["inserts"][0];
            live::put(insert,"component",juce::String("AA=="));
        }
        liveCheck(!live::sameShowValue(modifiedShow,largeLoaded.interfaceState),
                  "In-memory show comparison still detects modified VST3 component state");
        liveCheck(live::playbackMixKey(modifiedShow,selectedItem)==baselineMixKey,
                  "Large VST3 binary state is excluded from the Playback polling mix key");
        live::put(live::require(modifiedShow,"channels",channelId),"gain",-5.);
        liveCheck(live::playbackMixKey(modifiedShow,selectedItem)!=baselineMixKey,
                  "Playback mix key still tracks channel scalar gain");
        largeFile.deleteFile();
        bool oversizedStateRejected=false;
        try{(void)live::liveInputB64(std::vector<std::byte>(live::maximumLiveVst3StateBytes+1u));}
        catch(const std::exception&){oversizedStateRejected=true;}
        liveCheck(oversizedStateRejected,"Oversized VST3 binary state remains bounded");
        auto invalid=source.clone();
        auto invalidProfile=invalid["channels"][0]["liveInput"];
        live::put(invalidProfile,"input",-5);
        bool rejected=false;
        try {live::validateLiveInputProfiles(invalid);}catch(const std::exception&){rejected=true;}
        liveCheck(rejected, "Malformed saved physical input is rejected on validation");
        auto synth=input;synth.kind=mrs::TrackKind::instrument;synth.input=-1;synth.input_stereo=false;
        synth.midi_input="saved-midi-port";synth.midi_channel=15;synth.midi_monitor=true;
        const auto midiProfile=live::liveInputProfile(synth,"MIDI keyboard","Test ASIO device",{});
        const auto midiLoaded=live::decodeLiveInputProfile(midiProfile);
        liveCheck(midiLoaded.instrument && midiLoaded.midiInput=="saved-midi-port" && midiLoaded.midiChannel==15 &&
                  midiProfile["midiMonitor"].isVoid() && midiProfile["monitor"].isVoid(),
                  "MIDI descriptor preserves port/channel but not transient monitor state");
        const auto autoMidi=live::liveAutomaticMonitor(midiLoaded);
        auto midiOff=midiLoaded;midiOff.midiInput=juce::String{};
        liveCheck(!autoMidi.audio && autoMidi.midi &&
                  !live::liveAutomaticMonitor(midiOff).midi &&
                  live::liveAutomaticMonitor(live::decodeLiveInputProfile(encoded)).audio,
                  "Auto-monitor distinguishes Audio and MIDI; MIDI Off remains silent");
        // Saved .mrlive MIDI descriptors use -1, whereas the shared Core
        // Project::validate requires -2 for every non-audio track. Verify the
        // projection in both directions without changing the show schema.
        auto coreSynth=synth;
        coreSynth.input=live::liveCoreTrackInput(midiLoaded);
        const auto coreCaptured=live::liveInputProfile(coreSynth,"MIDI keyboard","Test ASIO device",{});
        liveCheck(midiLoaded.input==-1 && coreSynth.input==-2 &&
                  static_cast<int>(coreCaptured["input"])==-1 &&
                  live::decodeLiveInputProfile(coreCaptured).input==-1,
                  "MIDI channel maps saved input -1 to Core input -2 and back on capture");
        // Timeline Instrument owns MIDI input/channel/VSTi. Mixer owns FX, not
        // a second VSTi selector, and must not overwrite the .mrlive MIDI role.
        {
            Desktop uiPilot(true,false,true);uiPilot.importLiveShow(fixture);
            juce::String midiChannelId,playerChannelId;
            uiPilot.editLiveInterface("MIDI channel control UI",[&](auto& state) {
                midiChannelId=live::addChannel(state,"Instrument","Test MIDI");
                playerChannelId=live::addChannel(state,"Player","Test Guitar");
                live::put(live::require(state,"channels",midiChannelId),"liveInput",midiProfile.clone());
            });
            LiveMixer realMixer(uiPilot);
            realMixer.setSize(500,340);realMixer.sync();
            // #309 FX layout: one shared splitter aligns Playback, Player and
            // Instrument faders irrespective of VSTi or insert-row content.
            const auto playbackId=live::playbackContainer(uiPilot.liveDocument->interfaceState);
            auto* instrumentGain=liveComponent(realMixer,"live-mixer-gain-"+midiChannelId);
            auto* playerGain=liveComponent(realMixer,"live-mixer-gain-"+playerChannelId);
            auto* playbackGain=liveComponent(realMixer,"live-mixer-gain-"+playbackId);
            auto* fxViewport=liveComponent(realMixer,"live-mixer-inserts-"+midiChannelId);
            auto* faderDivider=liveComponent(realMixer,"live-mixer-fader-divider");
            liveCheck(instrumentGain && playerGain && playbackGain && fxViewport && faderDivider &&
                      instrumentGain->getY()==playerGain->getY() &&
                      instrumentGain->getY()==playbackGain->getY() &&
                      instrumentGain->getHeight()==playerGain->getHeight() &&
                      instrumentGain->getHeight()==playbackGain->getHeight(),
                      "#309 all mixer channel types share identical fader position and length");
            const int originalFader=instrumentGain->getHeight();
            const int originalInserts=fxViewport->getHeight();
            realMixer.setSize(500,540);
            liveCheck(instrumentGain->getHeight()==originalFader &&
                      fxViewport->getHeight()>originalInserts &&
                      instrumentGain->getHeight()==playerGain->getHeight() &&
                      instrumentGain->getHeight()==playbackGain->getHeight(),
                      "#309 expanding mixer dock grows inserts, not the lower fader zone");
            const int expandedInserts=fxViewport->getHeight();
            const int originalDivider=faderDivider->getY();
            realMixer.setFaderAreaHeight(realMixer.currentFaderHeight()+40);
            liveCheck(instrumentGain->getHeight()==originalFader+40 &&
                      playerGain->getHeight()==instrumentGain->getHeight() &&
                      playbackGain->getHeight()==instrumentGain->getHeight() &&
                      fxViewport->getHeight()==expandedInserts-40 &&
                      faderDivider->getY()==originalDivider-40,
                      "#309 inner divider independently resizes a single common fader zone");
            auto* instrumentPick=dynamic_cast<juce::TextButton*>(
                liveComponent(realMixer,"live-mixer-instrument-"+midiChannelId));
            liveCheck(instrumentPick && instrumentPick->isVisible() &&
                      instrumentPick->getButtonText()=="Choose VSTi",
                      "Instrument selector remains available in the mixer");
            // #309 user's layout refinement: routing belongs BELOW the
            // divider; Input/Instrument, Output, Balance, M/S, level, in that
            // order for every role. The insert '+' belongs to channel header.
            auto* playerInput=liveComponent(realMixer,"live-channel-input-"+playerChannelId);
            auto* playerOutput=liveComponent(realMixer,"live-channel-output-"+playerChannelId);
            auto* instrumentOutput=liveComponent(realMixer,"live-channel-output-"+midiChannelId);
            auto* playerPan=liveComponent(realMixer,"live-mixer-pan-"+playerChannelId);
            auto* instrumentPan=liveComponent(realMixer,"live-mixer-pan-"+midiChannelId);
            auto* playbackPan=liveComponent(realMixer,"live-mixer-pan-"+playbackId);
            auto* playerMute=liveComponent(realMixer,"live-mixer-mute-"+playerChannelId);
            auto* instrumentMute=liveComponent(realMixer,"live-mixer-mute-"+midiChannelId);
            auto* playbackMute=liveComponent(realMixer,"live-mixer-mute-"+playbackId);
            auto* insertAdd=liveComponent(realMixer,"live-mixer-add-insert-"+midiChannelId);
            auto* insertTitle=liveComponent(realMixer,"live-mixer-insert-title-"+midiChannelId);
            const auto yInMixer=[&](juce::Component* component) {
                return realMixer.getLocalPoint(component,juce::Point<int>{}).getY();
            };
            const auto xInMixer=[&](juce::Component* component) {
                return realMixer.getLocalPoint(component,juce::Point<int>{}).getX();
            };
            liveCheck(playerInput && playerOutput && instrumentOutput && playerPan &&
                      instrumentPan && playbackPan && playerMute && instrumentMute &&
                      playbackMute && insertAdd && insertTitle &&
                      playerInput->isVisible() && playerOutput->isVisible() &&
                      instrumentOutput->isVisible() &&
                      yInMixer(playerInput)==yInMixer(instrumentPick) &&
                      yInMixer(playerOutput)==yInMixer(instrumentOutput) &&
                      yInMixer(playerInput)>yInMixer(faderDivider) &&
                      yInMixer(playerInput)<yInMixer(playerOutput) &&
                      yInMixer(playerOutput)<yInMixer(playerPan) &&
                      yInMixer(playerPan)<yInMixer(playerMute) &&
                      yInMixer(playerMute)<yInMixer(playerGain) &&
                      yInMixer(playerPan)==yInMixer(instrumentPan) &&
                      yInMixer(playerPan)==yInMixer(playbackPan) &&
                      yInMixer(playerMute)==yInMixer(instrumentMute) &&
                      yInMixer(playerMute)==yInMixer(playbackMute),
                      "#309 mixer lower bank aligns Input/VSTi, Output, Balance, M/S, faders");
            liveCheck(insertAdd->isVisible() &&
                      yInMixer(insertAdd)<yInMixer(insertTitle) &&
                      xInMixer(insertAdd)>xInMixer(insertTitle),
                      "#309 insert plus resides on channel title, above FX rack");
            LiveTimeline realTimeline(uiPilot);
            realTimeline.setSize(600,540);realTimeline.refresh();
            auto* editorIcon=dynamic_cast<juce::Button*>(
                liveComponent(realTimeline,"live-timeline-editor-"+midiChannelId));
            liveCheck(editorIcon!=nullptr && !editorIcon->isEnabled(),
                      "Instrument timeline exposes an editor icon, disabled until VSTi is assigned");
            LiveChannelControls timeline(uiPilot,midiChannelId,LiveChannelControls::Surface::timeline);
            LiveChannelControls mixer(uiPilot,midiChannelId,LiveChannelControls::Surface::mixer);
            timeline.setBounds(0,0,220,44);mixer.setBounds(0,0,220,44);
            timeline.sync();mixer.sync();
            const auto getButton=[](LiveChannelControls& c,const juce::String& name) {
                return dynamic_cast<juce::TextButton*>(c.findChildWithID(name));
            };
            auto* midiInput=getButton(timeline,"live-channel-input-"+midiChannelId);
            auto* midiPort=getButton(timeline,"live-channel-output-"+midiChannelId);
            auto* instrumentButton=getButton(timeline,"live-channel-effects-"+midiChannelId);
            auto* mixerInput=getButton(mixer,"live-channel-input-"+midiChannelId);
            auto* mixerOutput=getButton(mixer,"live-channel-output-"+midiChannelId);
            auto* mixerFx=getButton(mixer,"live-channel-effects-"+midiChannelId);
            liveCheck(midiInput && midiInput->getButtonText()=="Missing MIDI" &&
                      midiPort && midiPort->getButtonText()=="MIDI Ch 16" &&
                      instrumentButton && instrumentButton->getButtonText()=="Choose Instrument",
                      "Timeline Instrument labels show MIDI port/channel and VSTi, not Master or audio FX");
            // synth inherits hardware_outputs={0,1} from the audio fixture.
            // A non-empty physical route must appear as "Out 1", not "Master";
            // MIDI Channel replaces Master ONLY on the Timeline surface.
            liveCheck(midiLoaded.outputs==std::vector<int>{0,1} &&
                      mixerInput && !mixerInput->isVisible() &&
                      mixerOutput && mixerOutput->isVisible() && mixerOutput->getButtonText()=="Out 1" &&
                      mixerFx && !mixerFx->isVisible() &&
                      liveComponent(realMixer,"live-mixer-add-insert-"+midiChannelId)!=nullptr,
                      "Instrument Mixer shows physical output plus dedicated FX insert rack, not the old popup button");
            // The same Mixer selector must display Master for an intentionally
            // empty physical output route (and never overwrite MIDI channel).
            // Regression for Windows #383: the original fixture has Out 1,
            // so asserting Master before clearing outputs is incorrect.
            uiPilot.editLiveInterface("Default Instrument output",[&](auto& state) {
                auto target=live::require(state,"channels",midiChannelId);
                auto savedProfile=target["liveInput"];
                live::put(savedProfile,"outputs",juce::Array<juce::var>{});
            });
            mixer.sync();timeline.sync();
            liveCheck(mixerOutput->getButtonText()=="Master" &&
                      midiPort->getButtonText()=="MIDI Ch 16",
                      "Default physical output is Master in Mixer while Timeline keeps MIDI Channel");
        }
        auto invalidMidi=midiProfile.clone();live::put(invalidMidi,"midiChannel",16);rejected=false;
        try{(void)live::decodeLiveInputProfile(invalidMidi);}catch(const std::exception&){rejected=true;}
        liveCheck(rejected,"Out-of-range saved MIDI channel rejects before activation");
        mrs::NativeInsert old;old.id=mrs::new_id();old.kind=mrs::InsertKind::vst3;
        old.plugin_path="fixture.vst3";old.class_id="fixture-class";
        auto current=old;current.component_state=sampleState;current.controller_state={std::byte{3}};
        current.parameters={{7,.75f}};
        auto bypassed=old;bypassed.bypass=true;
        std::vector<mrs::NativeInsert> edited{bypassed};
        live::retainCapturedPluginState(edited,{old},{current});
        liveCheck(edited[0].bypass && edited[0].component_state==current.component_state &&
                  edited[0].controller_state==current.controller_state && edited[0].parameters==current.parameters,
                  "Rack bypass retains fresh editor binary/controller/parameter state");
        auto replacement=old;replacement.id=mrs::new_id();edited={replacement};
        live::retainCapturedPluginState(edited,{old},{current});
        liveCheck(edited[0]==replacement,"Replacing a plugin never inherits a different instance's state");
        auto restored=old;restored.component_state={std::byte{9}};restored.parameters={{7,.25f}};edited={restored};
        live::retainCapturedPluginState(edited,{old},{current});
        liveCheck(edited[0].component_state==restored.component_state && edited[0].parameters==restored.parameters,
                  "Explicit restored state takes precedence over capture");
    }
    // #297/#300: an active monitored Core input must never be retired by
    // an item switch while playback is running. Stopped manual handoff now
    // belongs to #300 and is covered by the shared Live+WAV fixture below.
    {
        Desktop inputPilot(true,false,true);
        inputPilot.importLiveShow(fixture);
        // Regression for 0.8.9 crash log: Core rejects input=-1 on Instrument
        // even though it is the intentionally persisted MIDI descriptor value.
        auto midiCandidate=*inputPilot.project();
        mrs::Track candidateInstrument{mrs::new_id(),"MIDI core input regression",mrs::TrackKind::instrument,{}};
        candidateInstrument.input=live::liveCoreTrackInput(live::LiveInputLoaded{true});
        midiCandidate.tracks.push_back(candidateInstrument);
        midiCandidate.validate();
        midiCandidate.tracks.back().input=-1;
        bool invalidMidiCore=false;
        try{midiCandidate.validate();}catch(const std::exception&){invalidMidiCore=true;}
        liveCheck(invalidMidiCore,"Core refuses the saved MIDI -1 sentinel; Live projection must use -2");
        const auto engine=inputPilot.app.engine();
        const auto showChannel=inputPilot.liveDocument->interfaceState["channels"][1]["id"].toString();
        liveCheck(live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["type"].toString()=="Player",
                  "Physical Live Input acceptance uses a Player rather than an Instrument");
        const auto offlineShowBefore=live::canonical(inputPilot.liveDocument->interfaceState);
        bool rejectedOffline=false;
        try { inputPilot.startLiveAudioInput(0,showChannel); }
        catch (const std::exception&) { rejectedOffline=true; }
        liveCheck(rejectedOffline && !inputPilot.liveInputTrack() &&
                  live::canonical(inputPilot.liveDocument->interfaceState)==offlineShowBefore,
                  "Offline device rejects new input assignment without mutating show or Core");
        inputPilot.app.connect(std::make_unique<LivePlaybackTestDevice>(),
                               {0,48000,128,{0},{0,1}});
        inputPilot.startLiveAudioInput(0,showChannel);
        liveCheck(inputPilot.liveInputTrack().has_value() &&
                  inputPilot.project()->tracks.size()==1 &&
                  inputPilot.project()->tracks.front().kind==mrs::TrackKind::audio &&
                  inputPilot.project()->tracks.front().input==0 &&
                  inputPilot.project()->tracks.front().input_monitor &&
                  inputPilot.app.engine()==engine,
                  "Physical Live Input monitor uses the existing shared Core engine");
        // Consume queued transport commands on the fake device clock before
        // asserting the active-Play guard (the prior stopped-only assertion
        // conflicted with the deliberately enabled #300 manual handoff).
        std::array<float,128> pilotSilentInput{};
        std::array<float,256> pilotAudioOutput{};
        inputPilot.app.play();
        inputPilot.app.engine()->process(pilotSilentInput.data(),pilotAudioOutput.data(),128);
        liveCheck(inputPilot.app.engine()->state().playback==mrs::PlaybackState::playing,
                  "Live Input guard test must reach an active Playback state");
        bool switched=false;
        try { inputPilot.selectLiveItem("item-1"); switched=true; }
        catch (const std::exception&) {}
        liveCheck(!switched && inputPilot.liveDocument->interfaceState["currentItem"].toString()=="item-0" &&
                  inputPilot.liveInputTrack().has_value(),
                  "Active setlist switch cannot retire a monitored Live Input");
        inputPilot.app.stop();
        inputPilot.app.engine()->process(pilotSilentInput.data(),pilotAudioOutput.data(),128);
        LiveChannelControls inputPanel(inputPilot,showChannel);
        inputPanel.setSize(150,44);inputPanel.sync();
        liveCheck(liveComponent(inputPanel,"live-channel-input-"+showChannel)!=nullptr &&
                  liveComponent(inputPanel,"live-channel-output-"+showChannel)!=nullptr &&
                  liveComponent(inputPanel,"live-channel-effects-"+showChannel)!=nullptr,
                  "#302 channel embeds input, output and VST3 chain selectors");
        LiveMixer channelMixer(inputPilot);channelMixer.setSize(700,300);channelMixer.sync();
        // UI metering uses max per stereo side and must never sum Cue into
        // the standard Playback group, or smear peaks between channels.
        mrs::audio::StereoPeak peakA{},peakB{};
        peakA.left=.75f;peakA.right=.12f;peakB.left=.15f;peakB.right=.8f;
        live::includeLiveMeterPeak(peakA,peakB);
        liveCheck(peakA.left==.75f && peakA.right==.8f,
                  "#31 P3 shared mixer snapshot preserves independent L/R maximum peaks");
        auto* itemTimeline=dynamic_cast<LiveTimeline*>(liveComponent(inputPilot,"live-show-timeline"));
        liveCheck(itemTimeline && liveComponent(*itemTimeline,"live-channel-monitor-"+showChannel)==nullptr,
                  "#31 P2 Timeline does not expose the manual Monitor button");
        liveCheck(liveComponent(channelMixer,"live-channel-input-"+showChannel)!=nullptr &&
                  liveComponent(channelMixer,"live-channel-monitor-"+showChannel)==nullptr,
                  "#31 P2 Mixer keeps channel selectors and removes the manual Monitor button");
        liveCheck(live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"].isObject(),
                  "Channel input changes immediately belong to the show");
        const auto pilotSaved=folder.getChildFile("pilot-shared-core-save.mrlive");
        inputPilot.saveFile(pilotSaved);
        const auto pilotLoaded=LiveDocument::read(pilotSaved);
        liveCheck(pilotLoaded.projects.empty() && pilotLoaded.itemProjects.empty() &&
                  live::find(pilotLoaded.interfaceState,"channels",showChannel)["liveInput"].isObject(),
                  "Saving .mrlive with active monitor does not create a linked Studio project");
        inputPilot.releaseLiveInput();
        liveCheck(!inputPilot.liveInputTrack() &&
                  inputPilot.project()->tracks.empty() &&
                  inputPilot.app.engine()==engine,
                  "Disabling Live Input safely removes temporary Core monitoring without a second engine");
        inputPilot.activateLiveChannel(showChannel);
        liveCheck(inputPilot.liveInputTrack() &&
                  inputPilot.project()->tracks.size()==1 &&
                  inputPilot.project()->tracks.front().input_monitor &&
                  inputPilot.app.engine()==engine,
                  "Valid restored Audio Input automatically monitors through Core");
        inputPilot.releaseLiveInput();
        // #302 A1: use the existing Core stereo input and output routing commands
        // from the native channel inspector, without inventing a new audio host.
        inputPilot.startLiveAudioInput(0,showChannel,true);
        liveCheck(inputPilot.project()->tracks.front().input_stereo &&
                  inputPilot.project()->tracks.front().input==0,
                  "#302 stereo input selection reaches a real shared Core audio track");
        inputPilot.app.set_hardware_output(*inputPilot.liveInputTrack(),{0,1});
        inputPilot.saveFile(pilotSaved);
        const auto stereoProfile=live::decodeLiveInputProfile(
            live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"]);
        liveCheck(stereoProfile.stereo && stereoProfile.outputs==std::vector<int>{0,1} &&
                  stereoProfile.input==0,
                  "#302 channel stereo source and output routing belong to the saved show");
        juce::String secondChannel;
        inputPilot.editLiveInterface("Add second audio channel",[&](auto& state){secondChannel=live::addChannel(state,"Audio","Second input");});
        inputPilot.startLiveAudioInput(1,secondChannel,false);
        const auto firstCore=*inputPilot.liveInputTrack(showChannel),secondCore=*inputPilot.liveInputTrack(secondChannel);
        liveCheck(firstCore!=secondCore && inputPilot.project()->tracks.size()==2 && inputPilot.app.engine()==engine,
                  "#302 A2 maps two show channels to independent stable tracks on the original Core");
        const auto structuralRevision=inputPilot.liveUiRevision;
        const auto scalarRevision=inputPilot.liveChannelMixRevision;
        inputPilot.setLiveChannelMix(secondChannel,-6.,.25,false,false);
        liveCheck(inputPilot.liveUiRevision==structuralRevision &&
                  inputPilot.liveChannelMixRevision==scalarRevision+1,
                  "#31 P3 M/S uses scalar Undo without rebuilding structural show layout");
        inputPilot.undoLiveInterface();
        auto secondMix=[&]{for(const auto& track:inputPilot.project()->tracks)if(track.id==secondCore)return track.mix;return mrs::Track::Mix{};};
        liveCheck(std::abs(secondMix().gain-1.f)<.0001f &&
                  inputPilot.liveUiRevision==structuralRevision &&
                  inputPilot.liveChannelMixRevision==scalarRevision+2,
                  "#31 P3 scalar mix Undo restores Core without Setlist/Timeline rebuild");
        inputPilot.undoLiveInterface(true);
        liveCheck(std::abs(secondMix().gain-static_cast<float>(std::pow(10.,-.3)))<.0001f,"Channel mixer Redo reaches the real Core mix");
        const auto multiSaved=folder.getChildFile("multi-input-show.mrlive");inputPilot.saveFile(multiSaved);
        const auto multiLoaded=LiveDocument::read(multiSaved);
        liveCheck(live::find(multiLoaded.interfaceState,"channels",showChannel)["liveInput"].isObject() &&
                  live::find(multiLoaded.interfaceState,"channels",secondChannel)["liveInput"].isObject() && multiLoaded.projects.empty(),
                  "Ordinary Save persists every channel without separate channel Save actions");
        liveCheck(!inputPilot.liveDirty,"Saved show is clean before fast M/S toggles");
        const auto savedMixStructure=inputPilot.liveUiRevision;
        inputPilot.setLiveChannelMix(secondChannel,-6.,.25,true,false);
        liveCheck(inputPilot.liveDirty && inputPilot.liveUiRevision==savedMixStructure,
                  "#31 P3 M/S immediately marks show dirty without a structural rebuild");
        inputPilot.setLiveChannelMix(secondChannel,-6.,.25,false,false);
        liveCheck(!inputPilot.liveDirty && inputPilot.liveUiRevision==savedMixStructure,
                  "#31 P3 returning M/S to saved values restores clean status without full show scan");
        inputPilot.releaseLiveInput(secondChannel);inputPilot.releaseLiveInput(showChannel);
        inputPilot.openFile(multiSaved);
        liveCheck(inputPilot.liveChannelTracks.empty() && inputPilot.project()->tracks.empty(),
                  "Open with offline device retains profiles but cannot start monitoring");
        inputPilot.syncAutomaticLiveMonitoring();
        liveCheck(inputPilot.liveChannelTracks.empty()&&inputPilot.project()->tracks.empty(),
                  "Auto-monitor refuses the offline clock");
        inputPilot.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{0,1},{0,1}});
        inputPilot.syncAutomaticLiveMonitoring();
        liveCheck(inputPilot.liveInputTrack(showChannel) && inputPilot.liveInputTrack(secondChannel) &&
                  inputPilot.project()->tracks.size()==2 &&
                  std::all_of(inputPilot.project()->tracks.begin(),inputPilot.project()->tracks.end(),
                              [](const auto& track){return track.input_monitor;}),
                  "Reconnecting the correct device auto-monitors two saved audio channels independently");
        // Legacy descriptors may omit optional outputNames. Undo must restore
        // that absence while still checking device identity and enabled ports.
        {
            const auto saved=inputPilot.liveDocument->interfaceState.clone();
            const auto item=saved["currentItem"].toString();
            juce::String settingsPatch,settingsDefault;
            inputPilot.editLiveInterface("Stopped seek sound fixture",[&](auto& state) {
                auto& channel=live::require(state,"channels",showChannel);
                mrs::NativeInsert gain;gain.id=mrs::Id{"seek-gain"};
                gain.kind=mrs::InsertKind::gain;gain.gain=.25f;
                const auto seekPatchA=live::addChannelPatch(state,channel,{gain},"Seek A","blue");
                settingsPatch=seekPatchA;
                auto& library=live::require(channel,"patches",seekPatchA);
                settingsDefault=live::createDefaultSubPatch(library,"blue");
                // Existing same-chain snapshots must retain native settings too.
                auto solo=live::object();
                live::put(solo,"id","settings-solo");live::put(solo,"name","Settings Solo");
                live::put(solo,"color","violet");
                gain.gain=.5f;
                live::put(solo,"inserts",live::encodeLivePatchInserts(state,{gain}));
                live::array(library,"subPatches").add(solo);
                gain.gain=.75f;
                const auto seekPatchB=live::addChannelPatch(state,channel,{gain},"Seek B","violet");
                auto spans=live::object();
                live::put(spans,juce::Identifier(seekPatchA),live::blockSpan(0.,4.));
                live::put(spans,juce::Identifier(seekPatchB),live::blockSpan(4.,4.));
                auto& target=live::require(state,"items",item);
                live::put(target,"bars",juce::jmax(8.,static_cast<double>(target["bars"])));
                for(auto& track:live::array(target,"tracks"))
                    if(track["channelId"].toString()==showChannel) {
                        live::put(track,"spans",spans);
                        live::put(track,"patchOrder",juce::var(juce::Array<juce::var>{seekPatchA,seekPatchB}));
                    }
            });
            for(const double bar:{1.,5.,1.}) {
                inputPilot.loadStoppedLiveTimelinePatches(item,bar);
                const auto chain=inputPilot.captureLiveChannelInserts(showChannel,false,true);
                liveCheck(chain.size()==1 && std::abs(chain.front().gain-(bar<4.?.25f:.75f))<1.e-6f,
                          "Stopped seek loads Timeline sound A, B, then A on active Core channel");
            }
            inputPilot.loadLiveChannelPatch(showChannel,settingsPatch,settingsDefault);
            const auto settingsGeneration=inputPilot.app.insert_generation();
            const auto settingsOther=inputPilot.captureLiveChannelInserts(secondChannel,false,true);
            for(const auto& variant:juce::StringArray{"settings-solo",settingsDefault,"settings-solo"}) {
                inputPilot.loadLiveChannelPatch(showChannel,settingsPatch,variant);
                const auto chain=inputPilot.captureLiveChannelInserts(showChannel,false,true);
                liveCheck(chain.size()==1 && std::abs(chain.front().gain-
                              (variant==settingsDefault?.25f:.5f))<1.e-6f,
                          "#374 settings: Sub-patch applies its native state");
                liveCheck(inputPilot.app.insert_generation()==settingsGeneration,
                          "#374 settings RED: Sub-patch must not rebuild prepared plugin chains");
                liveCheck(inputPilot.captureLiveChannelInserts(secondChannel,false,true)==settingsOther,
                          "#374 settings: Sub-patch leaves other channels unchanged");
            }
            inputPilot.editLiveInterface("Restore stopped seek fixture",[&](auto& state){state=saved.clone();});
            inputPilot.liveLoadedPatches.clear();
        }
        inputPilot.editLiveInterface("Legacy output descriptor fixture",[&](auto& state){
            auto profile=live::find(state,"channels",showChannel)["liveInput"];
            profile.getDynamicObject()->removeProperty("outputNames");
        });
        const auto routeBefore=inputPilot.liveDocument->interfaceState;
        const auto routeStructure=inputPilot.liveUiRevision;
        const auto localRoute=inputPilot.liveLocalPatchApplications;
        const auto routeProfile=live::find(routeBefore,"channels",showChannel)["liveInput"];
        const auto routeInserts=routeProfile["inserts"];
        inputPilot.setLiveChannelOutputs(showChannel,{1});
        const auto changedProfile=live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"];
        liveCheck(static_cast<int>(changedProfile["outputs"][0])==1 && changedProfile["inserts"].getArray()==routeInserts.getArray() &&
                  inputPilot.liveLocalPatchApplications==localRoute+1 && inputPilot.liveUiRevision==routeStructure,
                  "Player Out commits one bounded route batch, retaining FX data and structural UI revision");
        const auto routeTrack=inputPilot.liveInputTrack(showChannel);
        liveCheck(routeTrack.has_value(),"Routed Player retains its Core track");
        const auto coreRoute=[&]{const auto project=inputPilot.project();return std::find_if(project->tracks.begin(),project->tracks.end(),[&](const auto& track){return track.id==*routeTrack;})->hardware_outputs;};
        liveCheck(coreRoute()==std::vector<int>{1},"Player route reaches Core");
        inputPilot.undoLiveInterface();
        liveCheck(live::sameShowValue(inputPilot.liveDocument->interfaceState,routeBefore)&&coreRoute()==live::decodeLiveInputProfile(routeProfile).outputs,
                  "One Undo restores both output ports/names and Core routing");
        inputPilot.undoLiveInterface(true);liveCheck(coreRoute()==std::vector<int>{1},"Player output Redo reaches Core");
        inputPilot.undoLiveInterface();
        inputPilot.releaseLiveInput(secondChannel);inputPilot.releaseLiveInput(showChannel);
        // #302/#281: preserve legacy Instrument audio profiles and use explicit Undoable conversion.
        juce::String legacyChannel;
        inputPilot.editLiveInterface("Create legacy Instrument fixture",[&](auto& state){
            legacyChannel=live::addChannel(state,"Instrument","Legacy Guitar");
            live::put(live::require(state,"channels",legacyChannel),"liveInput",
                      live::find(state,"channels",showChannel)["liveInput"].clone());
        });
        const auto legacyBefore=live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",legacyChannel)["liveInput"]);
        const auto itemsBeforeConversion=live::canonical(inputPilot.liveDocument->interfaceState["items"]);
        bool refused=false;
        try{inputPilot.configureLiveInput(legacyChannel,0,false,{});}catch(const std::exception&){refused=true;}
        liveCheck(refused,"Instrument rejects new physical audio input and keeps the legacy descriptor");
        refused=false;
        try{inputPilot.configureLiveMidi(legacyChannel,{},-1,{});}catch(const std::exception&){refused=true;}
        liveCheck(refused,"MIDI selection cannot silently replace a legacy Instrument audio chain");
        refused=false;
        try{inputPilot.activateLiveChannel(legacyChannel);}catch(const std::exception&){refused=true;}
        liveCheck(refused && !inputPilot.liveInputTrack(legacyChannel),
                  "Legacy Instrument audio remains inactive until explicit conversion");
        inputPilot.convertLegacyLiveInstrument(legacyChannel);
        liveCheck(live::find(inputPilot.liveDocument->interfaceState,"channels",legacyChannel)["type"].toString()=="Player" &&
                  live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",legacyChannel)["liveInput"])==legacyBefore &&
                  live::canonical(inputPilot.liveDocument->interfaceState["items"])==itemsBeforeConversion,
                  "Undoable role conversion preserves channel ID, audio profile and item/patch relationships");
        inputPilot.undoLiveInterface();
        liveCheck(live::find(inputPilot.liveDocument->interfaceState,"channels",legacyChannel)["type"].toString()=="Instrument" &&
                  live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",legacyChannel)["liveInput"])==legacyBefore,
                  "Undo restores the legacy Instrument role without deleting its profile");
        inputPilot.undoLiveInterface(true);
        liveCheck(live::find(inputPilot.liveDocument->interfaceState,"channels",legacyChannel)["type"].toString()=="Player",
                  "Redo re-applies the explicit Player conversion");
        // Metadata is keyed by plugin class ID, not display name or the VST3 module extension.
        mrs::NativeInsert fx;fx.id=mrs::new_id();fx.kind=mrs::InsertKind::vst3;
        fx.plugin_path="synthetic-shared.vst3";fx.class_id="0123456789abcdef0123456789abcdef";
        fx.plugin_name="Same Name";
        auto vsti=fx;vsti.id=mrs::new_id();vsti.class_id="fedcba9876543210fedcba9876543210";
        // Use legitimate 32-hex VST3 class IDs: invalid IDs fail NativeInsert::validate
        // before the metadata-based FX/VSTi assignment guards are exercised.
        fx.validate();
        vsti.validate();
        inputPilot.catalog.push_back({fx.plugin_path,fx.class_id,fx.plugin_name,"Synthetic Vendor","1",false});
        inputPilot.catalog.push_back({vsti.plugin_path,vsti.class_id,vsti.plugin_name,"Synthetic Vendor","1",true});
        std::vector<mrs::processing::VstPlugin> mixedCatalog{
            {"z.vst3","0000000000000000000000000000000a","ZZZ","Zed","1",false},
            {"a.vst3","00000000000000000000000000000002","Equal","Acme","1",false},
            {"b.vst3","00000000000000000000000000000001","Equal","acme","1",false},
            {"i.vst3","00000000000000000000000000000003","Equal","Acme","1",true},
            {"unknown.vst3","00000000000000000000000000000004","Unknown","Acme","1",std::nullopt}};
        const auto sortedFx=live::sortedPluginClasses(mixedCatalog,false);
        const auto sortedVsti=live::sortedPluginClasses(mixedCatalog,true);
        liveCheck(sortedFx==std::vector<std::size_t>{2,1,0} &&
                  sortedVsti==std::vector<std::size_t>{3} &&
                  live::findPluginClass(mixedCatalog,"b.vst3","00000000000000000000000000000001")==&mixedCatalog[2],
                  "Vendor/name case-insensitive sorting preserves exact class ID across mixed VSTi/FX names");
        liveCheck(live::findPluginClass(mixedCatalog,"unknown.vst3","00000000000000000000000000000004") &&
                  !live::findPluginClass(mixedCatalog,"unknown.vst3","00000000000000000000000000000004")->instrument.has_value(),
                  "Unknown plugin class stays distinct from a confirmed audio effect");
        inputPilot.setLiveInputEffects(showChannel,{fx});
        // #309 common enhancement 1: MR Studio MixerInsert parity. The Live
        // rack must expose the saved FX identity, editor and independent power
        // button; bypass must remain a normal Undoable .mrlive chain edit.
        channelMixer.sync();
        auto* liveFxRow=dynamic_cast<MixerInsert*>(liveComponent(
            channelMixer,"live-mixer-insert:"+juce::String::fromUTF8(fx.id.value.c_str())));
        auto* liveFxAdd=dynamic_cast<juce::TextButton*>(liveComponent(
            channelMixer,"live-mixer-add-insert-"+showChannel));
        liveCheck(liveFxRow && liveFxRow->editor.getButtonText()=="Same Name" &&
                  liveFxAdd && liveFxAdd->isEnabled() &&
                  liveFxRow->bypass.isEnabled() && !liveFxRow->bypass.getToggleState(),
                  "#309 Live Mixer renders each real FX insert with direct editor, add and bypass");
        liveFxRow->bypass.triggerClick();
        livePump();channelMixer.sync();
        const auto bypassProfile=live::decodeLiveInputProfile(
            live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"]);
        liveCheck(bypassProfile.inserts.size()==1 && bypassProfile.inserts.front().id==fx.id &&
                  bypassProfile.inserts.front().bypass,
                  "#309 Live insert power changes the saved chain without changing slot identity");
        inputPilot.undoLiveInterface();
        auto reverted=live::decodeLiveInputProfile(
            live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"]);
        liveCheck(reverted.inserts.size()==1 && !reverted.inserts.front().bypass,
                  "#309 Live Mixer FX power is Undoable");
        inputPilot.undoLiveInterface(true);
        const auto restored=live::decodeLiveInputProfile(
            live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"]);
        liveCheck(restored.inserts.size()==1 && restored.inserts.front().bypass,
                  "#309 Live Mixer FX power supports Redo without losing slot");
        inputPilot.undoLiveInterface();
        const auto fxBeforeRejected=live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"]);
        refused=false;
        try{inputPilot.setLiveInputEffects(showChannel,{vsti});}catch(const std::exception&){refused=true;}
        liveCheck(refused && live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"])==fxBeforeRejected,
                  "Player rejects VSTi with the same display name and does not change show/Undo");
        auto unknown=fx;unknown.id=mrs::new_id();unknown.class_id="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        unknown.validate(); // syntactically valid class, but absent from scanner catalog
        refused=false;
        try{inputPilot.setLiveInputEffects(showChannel,{unknown});}catch(const std::exception&){refused=true;}
        liveCheck(refused && live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"])==fxBeforeRejected,
                  "Unknown class ID cannot be treated as audio FX without scanner metadata");
        // The FX editor may be requested while the show holds an inert plugin
        // descriptor. A stale slot or missing vendor module must not activate
        // monitoring, mutate the show, or leave a partial Core track.
        refused=false;
        try{inputPilot.openLiveInsertEditor(showChannel,unknown.id);}catch(const std::exception&){refused=true;}
        liveCheck(refused && !inputPilot.liveInputTrack(showChannel),
                  "Stale Live plugin menu action cannot activate a channel");
        refused=false;
        try{inputPilot.openLiveInsertEditor(showChannel,fx.id);}catch(const std::exception&){refused=true;}
        liveCheck(refused && !inputPilot.liveInputTrack(showChannel) &&
                  live::canonical(live::find(inputPilot.liveDocument->interfaceState,"channels",showChannel)["liveInput"])==fxBeforeRejected,
                  "Unavailable VST3 editor request preserves inactive channel and saved plugin descriptor");
        inputPilot.releaseLiveInput();
    }
#ifdef MRS_HAS_VST3
    if(juce::SystemStats::getEnvironmentVariable("MRS_LIVE_TEST_VST3",{}).isNotEmpty()) {
        liveInstrumentPoolSmoke(folder);
        Desktop runtimePilot(true,false,true);runtimePilot.importLiveShow(fixture);
        const auto runtimeChannel=runtimePilot.liveDocument->interfaceState["channels"][1]["id"].toString();
        juce::String runtimeOther;
        runtimePilot.editLiveInterface("Sub-patch runtime second channel",[&](auto& state){
            runtimeOther=live::addChannel(state,"Player","Runtime other");
        });
        runtimePilot.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{0,1},{0,1}});
        runtimePilot.startLiveAudioInput(0,runtimeChannel);
        runtimePilot.startLiveAudioInput(1,runtimeOther);
        live::test::subPatchRuntime(runtimePilot,runtimeChannel,runtimeOther,folder,[](auto& host){
            host.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{0,1},{0,1}});
            host.syncAutomaticLiveMonitoring();
        },[]{return std::pair{LivePlaybackTestDevice::starts,LivePlaybackTestDevice::stops};});
    }
#endif
    Desktop desktop(true, true);
    desktop.importLiveShow(fixture);
    liveCheck(desktop.liveDocument && desktop.project()->tracks.empty() && !desktop.liveDocument->currentLinked(),
              "Editor channels do not create a second or simulated audio backend");
    const auto engine = desktop.app.engine();
    const auto store = desktop.app.services().projects;
    desktop.action(30);
    liveCheck(desktop.displayState().playback != mrs::PlaybackState::playing && !desktop.message.isEmpty(),
              "Unlinked editor items cannot play simulated audio");
    desktop.message.clear();
    desktop.editLiveInterface("Workflow", [&](auto &state) { live::setWorkflow(state, id, "Wait", "P2", 0); });
    liveCheck(live::workflow(desktop.liveDocument->interfaceState, id)["status"].toString() == "Wait" &&
                  desktop.documentDirty(),
              "Status/priority are working show metadata");
    desktop.action(10);
    liveCheck(live::workflow(desktop.liveDocument->interfaceState, id)["status"].toString() == "Todo",
              "Show metadata Undo");
    desktop.action(11);
    liveCheck(live::workflow(desktop.liveDocument->interfaceState, id)["status"].toString() == "Wait",
              "Show metadata Redo");
    const auto saved = folder.getChildFile("interface.mrlive");
    desktop.saveFile(saved);
    liveCheck(!desktop.documentDirty() && desktop.liveDocument->projects.empty(),
              "Metadata save creates no phantom song");
    desktop.editLiveInterface("Fractional mixer Save regression",[](auto& state){
        live::put(state["channels"].getArray()->getReference(0),"gain",static_cast<double>(0.8912509f));
    });
    desktop.action(3);desktop.app.poll();desktop.updateLiveDirty();
    liveCheck(!desktop.documentDirty()&&!desktop.projectCaption().endsWith(" *")&&
              live::sameShowValue(desktop.liveDocument->interfaceState,LiveDocument::read(saved).interfaceState),
              "Successful Save clears the star and matches the reopened file with fractional mixer settings");
    const auto savedBytes=saved.loadFileAsString();
    desktop.setPreview({},mrs::Track::Mix{},desktop.project()->master_gain,[]{return true;});
    desktop.action(3);
    liveCheck(desktop.message.contains("active edit")&&saved.loadFileAsString()==savedBytes,
              "Save during an active gesture reports why it is blocked instead of silently dropping the command");
    desktop.cancelPreview();desktop.action(3);
    liveCheck(desktop.message.isEmpty()&&!desktop.documentDirty(),"Save action works once the gesture finishes");
    desktop.run([&]{desktop.saveFile(saved.getChildFile("invalid.mrlive"));});
    liveCheck(desktop.message.isNotEmpty()&&desktop.documentFile()==saved&&saved.loadFileAsString()==savedBytes,
              "Failed save reports an error and preserves the original destination and saved file");
    desktop.message.clear();
    desktop.editLiveInterface(
        "Name", [&](auto &state) { live::put(live::require(state, "items", id), "name", "Edited Alpha"); });
    liveCheck(live::find(desktop.liveDocument->interfaceState,"items",id)["name"].toString()=="Edited Alpha",
              "Working Item holds the edit immediately");
    desktop.action(10);
    liveCheck(!desktop.documentDirty(), "Undo to saved metadata clears dirty state");
    desktop.action(11);
    auto *saveWorkspace = dynamic_cast<LiveWorkspace *>(liveComponent(desktop, "mr-live-workspace"));
    juce::TextButton *filesControl = nullptr;
    if (saveWorkspace)
        for (auto *child : saveWorkspace->getChildren())
            if (auto *button = dynamic_cast<juce::TextButton *>(child); button && button->getButtonText() == "Files")
                filesControl = button;
    liveCheck(saveWorkspace && filesControl, "Native Files toolbar exists");
    const auto clickTime = juce::Time::getCurrentTime();
    const juce::Point<float> clickPosition{5, 5};
    saveWorkspace->mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), clickPosition,
                                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                                              filesControl, filesControl, clickTime, clickPosition, clickTime, 1,
                                              false));
    desktop.saveFile(saved);
    liveCheck(desktop.liveShowEditing, "Files/Save preserves the show Undo context");
    desktop.action(10);
    liveCheck(desktop.documentDirty(),
              "Saving preserves metadata Undo and saved-point dirty tracking");
    desktop.action(11);
    liveCheck(!desktop.documentDirty(), "Redo after Save returns to saved metadata");
    desktop.editLiveInterface("Move folder",
                              [&](auto &state) { live::put(live::require(state, "items", id), "folder", {}); });
    const auto before = live::canonical(desktop.liveDocument->interfaceState);
    bool rejected = false;
    try {
        desktop.editLiveInterface("Cycle", [](auto &state) {
            live::put(live::require(state, "folders", "fixture-folder-a"), "parent", "fixture-folder-b");
        });
    } catch (const std::exception &) {
        rejected = true;
    }
    liveCheck(rejected && live::canonical(desktop.liveDocument->interfaceState) == before,
              "Folder cycles fail atomically");
    // #31 P4: Browser highlight, actual insertion and saved sibling order must
    // follow one shared before/after/into operation, not name-only sorting.
    {
        auto show=desktop.liveDocument->interfaceState.clone();
        const auto addFolder=[&](juce::String name,juce::var parent=juce::var()) {
            auto folderRow=live::object();const auto uid=live::freshId();
            live::put(folderRow,"id",uid);live::put(folderRow,"name",name);
            live::put(folderRow,"parent",parent);live::array(show,"folders").add(folderRow);
            return uid;
        };
        const auto a=addFolder("A Folder"),z=addFolder("Z Folder");
        const auto itemA=live::addItem(show,"A Item"),itemZ=live::addItem(show,"Z Item");
        auto root=[&]{return live::browserSiblings(show,{});};
        auto children=[&]{return live::browserSiblings(show,juce::var(z));};
        const auto indexOf=[](const auto& entries,const juce::String& key) {
            for(std::size_t i=0;i<entries.size();++i)if(entries[i].id==key)return static_cast<int>(i);
            return -1;
        };
        const auto natural=root();
        liveCheck(natural.size()>=4 && indexOf(natural,a)>=0 &&
                  indexOf(natural,z)>indexOf(natural,a),
                  "Legacy Browser starts folders-first in natural name order");
        const bool placedBefore=live::moveBrowserRow(show,itemZ,false,a,live::BrowserDropMode::before);
        liveCheck(placedBefore && indexOf(root(),itemZ)+1==indexOf(root(),a),
                  "#31 P4 Browser before-folder indicator persists exact sibling slot");
        liveCheck(live::moveBrowserRow(show,a,true,z,live::BrowserDropMode::into) &&
                  live::find(show,"folders",a)["parent"].toString()==z &&
                  children().front().id==a,
                  "#31 P4 Drop into folder changes parent and preserves folder identity");
        const auto cycleSnapshot=live::canonical(show);
        liveCheck(!live::browserDropAllowed(show,z,true,a,live::BrowserDropMode::into) &&
                  !live::moveBrowserRow(show,z,true,a,live::BrowserDropMode::into) &&
                  live::canonical(show)==cycleSnapshot,
                  "#31 P4 Nested folder cycles have no valid indicator and do not mutate show");
        liveCheck(live::moveBrowserRow(show,itemA,false,a,live::BrowserDropMode::before) &&
                  children().size()==2 && children()[0].id==itemA && children()[1].id==a,
                  "#31 P4 Before nested folder inserts into its parent's sibling order");
        liveCheck(live::moveBrowserRow(show,itemA,false,a,live::BrowserDropMode::after) &&
                  children()[0].id==a && children()[1].id==itemA,
                  "#31 P4 After-folder indicator means after complete folder subtree");
        liveCheck(live::moveBrowserRow(show,itemA,false,{},live::BrowserDropMode::appendRoot) &&
                  root().back().id==itemA && indexOf(root(),itemZ)>=0,
                  "#31 P4 Blank-space drop appends to root without alphabetical re-sorting");
        live::validate(show);
        auto persistent=desktop.liveDocument->clone();persistent.interfaceState=show;
        persistent.validate();
        const auto browserSaved=folder.getChildFile("browser-drop-order.mrlive");
        persistent.write(browserSaved);
        const auto restored=LiveDocument::read(browserSaved);
        const auto restoredRoot=live::browserSiblings(restored.interfaceState,{});
        liveCheck(restoredRoot.size()==root().size() && restoredRoot[0].id==itemZ &&
                  restoredRoot.back().id==itemA,
                  "#31 P4 Browser reorder survives Save/Reopen and retains original IDs");
    }
    desktop.editLiveInterface("Task status", [&](auto &state) {
        auto &task = live::require(live::map(live::performance(state), "itemTasks"), id, "task-b");
        live::put(task, "status", "Done");
    });
    liveCheck(live::progress(desktop.liveDocument->interfaceState, id) == 67,
              "Organizer branches recompute from working tasks");
    desktop.action(10);
    liveCheck(live::progress(desktop.liveDocument->interfaceState, id) == 50, "Organizer Undo");
    desktop.action(11);
    desktop.editLiveInterface("Remove task", [&](auto &state) { live::removeTask(state, id, "task-root-a"); });
    liveCheck(live::tasks(desktop.liveDocument->interfaceState, id).size() == 4, "Task removal includes descendants");
    desktop.action(10);
    liveCheck(live::tasks(desktop.liveDocument->interfaceState, id).size() == 7, "Task subtree Undo");
    liveCheck(desktop.app.engine() == engine && desktop.app.services().projects == store,
              "Show authoring retains shared engine and Project Model");
    desktop.editLiveInterface("Card layout", [](auto &state) {
        live::put(live::property(live::performance(state), "itemCardLayout"), "height", 64);
    });
    desktop.action(10);
    liveCheck(static_cast<int>(desktop.liveDocument->interfaceState["performance"]["itemCardLayout"]["height"]) == 53,
              "Card constructor one-step Undo");
    auto *native = dynamic_cast<LiveWorkspace *>(liveComponent(desktop, "mr-live-workspace"));
    liveCheck(native != nullptr, "Native show workspace exists");
    auto *timeline = dynamic_cast<LiveTimeline *>(liveComponent(desktop, "live-show-timeline"));
    liveCheck(timeline != nullptr, "Native show timeline exists");
    timeline->refresh();
    const auto beforeTimeline = live::canonical(desktop.liveDocument->interfaceState);
    liveCheck(timeline->itemCount() == 3 && timeline->channelCount() == 4,
              "Timeline uses active setlist and shared show channel definitions");
    const auto originalWidth = timeline->itemBounds(0).getWidth();
    liveCheck(timeline->itemBounds(1).getX() == timeline->itemBounds(0).getRight(),
              "Items form one horizontal sequence with aligned lanes");
    timeline->refresh();
    liveCheck(live::canonical(desktop.liveDocument->interfaceState) == beforeTimeline,
              "Native timeline projection does not alter imported show data");
    // #31 / 0.8.12-fix1: visual zoom and lead-in use item-local Undo,
    // not the full show validation/input reconciliation pipeline.
    const auto zoomBaseline = desktop.liveDocument->interfaceState.clone();
    const auto coreBeforeZoom = desktop.app.services().projects->state().revision;
    desktop.editLiveItemView(id, "scale", 20.);
    timeline->refresh();
    liveCheck(std::abs(static_cast<double>(desktop.liveDocument->interfaceState["performance"]
                      ["arrangement"][juce::Identifier(id)]["scale"]) - 20.) < 1.e-7 &&
              desktop.app.services().projects->state().revision == coreBeforeZoom,
              "Item zoom updates view without altering the shared Core project");
    desktop.undoLiveInterface();
    liveCheck(live::sameShowValue(desktop.liveDocument->interfaceState, zoomBaseline),
              "Fast item zoom Undo restores the exact show tree");
    desktop.undoLiveInterface(true);
    liveCheck(std::abs(static_cast<double>(desktop.liveDocument->interfaceState["performance"]
                      ["arrangement"][juce::Identifier(id)]["scale"]) - 20.) < 1.e-7,
              "Fast item zoom Redo restores its value");
    desktop.undoLiveInterface();
    desktop.editLiveItemView(id, "lead", 2.);
    desktop.undoLiveInterface();
    liveCheck(live::sameShowValue(desktop.liveDocument->interfaceState, zoomBaseline),
              "Fast left-edge lead-in Undo retains original arrangement shape");
    bool invalidViewRejected = false;
    try { desktop.editLiveItemView(id, "scale", 129.); }
    catch (const std::exception &) { invalidViewRejected = true; }
    liveCheck(invalidViewRejected && live::sameShowValue(desktop.liveDocument->interfaceState, zoomBaseline),
              "Out-of-range item zoom is rejected without changing show history");
    desktop.editLiveInterface("Timeline scale", [&](auto &state) {
        auto view = live::object();
        live::put(view, "scale", 8);
        live::put(view, "lead", 2);
        live::put(live::map(live::performance(state), "arrangement"), id, view);
    });
    timeline->refresh();
    liveCheck(timeline->itemBounds(0).getWidth() == 706, "Native timeline uses saved bar scale and lead-in");
    desktop.action(10);
    timeline->refresh();
    liveCheck(timeline->itemBounds(0).getWidth() == originalWidth, "Timeline follows metadata Undo");
    livePump();
    native->showBrowser(true);
    livePump();
    auto *playbackSurface = liveComponent(desktop, "live-playback-panel");
    liveCheck(playbackSurface != nullptr, "Browser dismissal test has Playback/Stems panel");
    // #309 common improvement 2 — reproduce the originally missing UI switch:
    // the panel can be hidden/reopened without deleting show or stem selection.
    auto *panelToggle=dynamic_cast<juce::Button*>(
        liveComponent(desktop,"live-playback-panel-toggle"));
    auto *panelSetlistSurface=liveComponent(desktop,"live-setlist");
    liveCheck(panelToggle && panelSetlistSurface && playbackSurface->isVisible() &&
                  panelToggle->getToggleState() && panelToggle->getButtonText().isEmpty(),
              "#309 Playback/Stems starts visible with an icon-only toggle in the toolbar");
    // #309 point 5: transport Follow is a real icon toggle, not a fake
    // playback command or an edit to the saved show/Undo.
    {
        auto* follow=dynamic_cast<juce::TextButton*>(
            liveComponent(desktop,"live-transport-follow-playhead"));
        liveCheck(follow && follow->isVisible() && follow->getButtonText().isEmpty() &&
                  follow->getTooltip().isNotEmpty() && !follow->getToggleState() &&
                  !timeline->followsPlayhead(),
                  "#309 Follow Playhead starts off as an accessible Transport icon");
        const auto sample=desktop.app.engine()->state().sample;
        const auto unchanged=desktop.liveDocument->signature();
        const auto history=desktop.liveUndo.canUndo();
        follow->triggerClick();
        livePump(); // JUCE Button::triggerClick delivers callbacks asynchronously.
        // Verify the *delivered* state, not an event still waiting in the queue.
        liveCheck(follow->getToggleState() && timeline->followsPlayhead() &&
                  desktop.app.engine()->state().sample==sample &&
                  desktop.liveDocument->signature()==unchanged &&
                  desktop.liveUndo.canUndo()==history,
                  "#309 enabling Follow changes only viewport policy, never Core, show or Undo");
        follow->triggerClick();
        livePump();
        liveCheck(!follow->getToggleState() && !timeline->followsPlayhead() &&
                  desktop.app.engine()->state().sample==sample,
                  "#309 disabling Follow restores original transport-independent view");
    }
    // #309 common improvement 3: icon-only Mixer/Fit, semantic toolbar
    // groups and non-interactive separators. Keep the old command IDs and
    // tooltips: this change is visual only, not a new edit or transport mode.
    {
        auto* mixerToolbar=dynamic_cast<juce::TextButton*>(
            liveComponent(desktop,"live-mixer-toggle"));
        auto* fitToolbar=dynamic_cast<juce::TextButton*>(
            liveComponent(desktop,"live-zoom-fit"));
        auto* resetToolbar=dynamic_cast<juce::TextButton*>(
            liveComponent(desktop,"live-zoom-reset"));
        auto* filesToolbar=liveComponent(desktop,"live-toolbar-files");
        auto* optionsToolbar=liveComponent(desktop,"live-toolbar-options");
        auto* pointerToolbar=liveComponent(desktop,"live-pointer-tool");
        auto* scissorsToolbar=liveComponent(desktop,"live-scissors-tool");
        auto* undoToolbar=liveComponent(desktop,"live-toolbar-undo");
        auto* redoToolbar=liveComponent(desktop,"live-toolbar-redo");
        auto* filesDivider=liveComponent(desktop,"live-toolbar-separator-files");
        auto* windowsDivider=liveComponent(desktop,"live-toolbar-separator-windows");
        auto* historyDivider=liveComponent(desktop,"live-toolbar-separator-history");
        liveCheck(mixerToolbar && fitToolbar && resetToolbar && filesToolbar && optionsToolbar &&
                  pointerToolbar && scissorsToolbar && undoToolbar && redoToolbar &&
                  filesDivider && windowsDivider && historyDivider &&
                  mixerToolbar->getButtonText().isEmpty() &&
                  fitToolbar->getButtonText().isEmpty() &&
                  fitToolbar->getProperties()["mrHostIcon"].toString()=="action_fit" &&
                  mixerToolbar->getTooltip().isNotEmpty() && fitToolbar->getTooltip().isNotEmpty() &&
                  resetToolbar->getTooltip().isNotEmpty(),
                  "#309 Mixer, Fit and zoom Reset use compact icons with accessible tooltips");
        const auto toolbarX=[native](juce::Component* component) {
            return native->getLocalPoint(component,juce::Point<int>{}).getX();
        };
        liveCheck(toolbarX(filesToolbar)<toolbarX(optionsToolbar) &&
                  toolbarX(optionsToolbar)<toolbarX(filesDivider) &&
                  toolbarX(filesDivider)<toolbarX(panelToggle) &&
                  toolbarX(panelToggle)<toolbarX(mixerToolbar) &&
                  toolbarX(mixerToolbar)<toolbarX(windowsDivider) &&
                  toolbarX(windowsDivider)<toolbarX(pointerToolbar) &&
                  toolbarX(pointerToolbar)<toolbarX(scissorsToolbar) &&
                  toolbarX(scissorsToolbar)<toolbarX(fitToolbar) &&
                  toolbarX(fitToolbar)<toolbarX(resetToolbar) &&
                  toolbarX(resetToolbar)<toolbarX(historyDivider) &&
                  toolbarX(historyDivider)<toolbarX(undoToolbar) &&
                  toolbarX(undoToolbar)<toolbarX(redoToolbar) &&
                  mixerToolbar->getWidth()==fitToolbar->getWidth(),
                  "#309 toolbar groups windows, pointer/zoom and Undo/Redo with separators");
        // The toolbar is just 380 design px at 1920 and scales down with
        // the Setlist. Assert that all actions still fit in smaller real
        // windows, rather than merely checking their relative X values.
        const juce::Point<int> originalWorkspaceSize{desktop.getWidth(),desktop.getHeight()};
        const std::array<juce::Component*,13> orderedControls{
            filesToolbar,optionsToolbar,filesDivider,panelToggle,mixerToolbar,
            windowsDivider,pointerToolbar,scissorsToolbar,fitToolbar,resetToolbar,
            historyDivider,undoToolbar,redoToolbar
        };
        for(const int windowWidth:{1200,1400,1920}) {
            desktop.setSize(windowWidth,originalWorkspaceSize.y);
            livePump();
            const auto region=LiveLayout().bounds("control.toolbar",
                native->getWidth(),native->getHeight());
            auto previousRight=region.getX();
            bool fits=region.getWidth()>0;
            for(auto* control:orderedControls) {
                const auto left=toolbarX(control);
                const auto right=left+control->getWidth();
                // Undo/Redo keep a usable hit area instead of collapsing to a sliver.
                const bool wide=control==undoToolbar||control==redoToolbar ?
                    control->getWidth()>=16 : control->getWidth()>0;
                fits=fits && wide &&
                    left>=previousRight && right<=region.getRight();
                previousRight=right;
            }
            if(!fits)
                throw std::runtime_error("#309 toolbar groups overflow at " +
                    std::to_string(windowWidth)+"px");
        }
        desktop.setSize(originalWorkspaceSize.x,originalWorkspaceSize.y);
        livePump();
        const auto priorMixerState=mixerToolbar->getToggleState();
        mixerToolbar->triggerClick();
        livePump();
        liveCheck(mixerToolbar->getToggleState()!=priorMixerState &&
                      mixerToolbar->getTooltip().isNotEmpty(),
                  "#309 icon Mixer still toggles its panel with a useful tooltip");
        mixerToolbar->triggerClick();
        livePump();
        liveCheck(mixerToolbar->getToggleState()==priorMixerState &&
                      static_cast<bool>(fitToolbar->onClick),
                  "#309 icon Mixer closes again and Fit retains its existing command");
    }
    const int visibleBottom=panelSetlistSurface->getBottom();
    const auto savedChannel=desktop.livePlaybackSelectedChannel;
    const auto savedStem=desktop.livePlaybackStem;
    const auto savedShow=live::canonical(desktop.liveDocument->interfaceState);
    const auto savedRevision=desktop.app.services().projects->state().revision;
    const auto savedUndo=desktop.liveUndo.canUndo();
    panelToggle->triggerClick();
    livePump();
    liveCheck(!playbackSurface->isVisible() && !panelToggle->getToggleState() &&
                  panelSetlistSurface->getBottom()>visibleBottom,
              "#309 hiding Playback/Stems releases vertical space for the setlist");
    panelToggle->triggerClick();
    livePump();
    liveCheck(playbackSurface->isVisible() && panelToggle->getToggleState() &&
                  panelSetlistSurface->getBottom()==visibleBottom &&
                  desktop.livePlaybackSelectedChannel==savedChannel &&
                  desktop.livePlaybackStem==savedStem &&
                  live::canonical(desktop.liveDocument->interfaceState)==savedShow &&
                  desktop.app.services().projects->state().revision==savedRevision &&
                  desktop.liveUndo.canUndo()==savedUndo,
              "#309 reopening Playback/Stems preserves show, WAV/stems selection, Core and Undo");
    const auto browserClick = [&](juce::Component *origin) {
        const auto when = juce::Time::getCurrentTime();
        const juce::Point<float> where{4.f, 4.f};
        const juce::MouseEvent event(
            juce::Desktop::getInstance().getMainMouseSource(), where,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
            origin, origin, when, where, when, 1, false);
        native->mouseDown(event);
    };
    browserClick(playbackSurface);
    liveCheck(native->itemsBrowserVisible(),
              "Playback/Stems click does not dismiss Browser inspection");
    browserClick(timeline);
    liveCheck(!native->itemsBrowserVisible(),
              "Timeline click explicitly dismisses Browser inspection");
    native->showBrowser(true);
    auto *list = dynamic_cast<LiveSetlist *>(liveComponent(desktop, "live-setlist"));
    liveCheck(list != nullptr, "Native Setlist exists");
    const int count = live::activeSetlist(desktop.liveDocument->interfaceState)["entries"].size();
    auto payload = live::object();
    live::put(payload, "mrLiveRow", second);
    live::put(payload, "kind", "item");
    live::put(payload, "itemId", second);
    juce::DragAndDropTarget::SourceDetails drag(payload, list, {12, 42});
    liveCheck(list->isInterestedInDragSource(drag), "Native setlist accepts Browser items");
    const auto beforeDropTimelineRevision=desktop.liveEdits.timeline;
    const auto beforeDropStructureRevision=desktop.liveUiRevision;
    const auto beforeDropLocalApplications=desktop.liveLocalPatchApplications;
    list->itemDropped(drag);
    liveCheck(desktop.liveEdits.timeline==beforeDropTimelineRevision+1&&
                  desktop.liveUiRevision==beforeDropStructureRevision&&
                  desktop.liveLocalPatchApplications==beforeDropLocalApplications+1,
              "#438 Setlist drop publishes one local Undo and invalidates Timeline without a global refresh");
    liveCheck(live::activeSetlist(desktop.liveDocument->interfaceState)["entries"].size() == count + 1 &&
                  desktop.liveDocument->interfaceState["items"].size() == 3,
              "Browser drop inserts a reference, not a copied item");
    timeline->refresh();
    liveCheck(timeline->itemCount() == 4, "Repeated setlist reference appears as a separate timeline item");
    desktop.action(10);
    timeline->refresh();
    liveCheck(timeline->itemCount() == 3 &&
                  live::activeSetlist(desktop.liveDocument->interfaceState)["entries"].size() == count,
              "Drop Undo restores both setlist and timeline");
    desktop.action(11);
    timeline->refresh();
    liveCheck(timeline->itemCount()==4&&
                  live::activeSetlist(desktop.liveDocument->interfaceState)["entries"].size()==count+1,
              "#438 Drop Redo restores the repeated entry and Timeline");
    desktop.action(10);
    timeline->refresh();
    liveCheck(timeline->itemCount()==3,"#438 second Drop Undo restores Timeline");
    desktop.editLiveInterface("Empty setlist",
                              [](auto &state) { live::activeEntries(state) = juce::Array<juce::var>(); });
    timeline->refresh();
    liveCheck(timeline->itemCount() == 0 && timeline->channelCount() == 4 &&
                  live::activeEntries(desktop.liveDocument->interfaceState).size() == 0,
              "Empty setlist has no timeline items and retains shared channels");
    desktop.action(10);
    timeline->refresh();
    desktop.app.new_project();
    desktop.app.add_audio_track("Real shared channel");
    const auto song = folder.getChildFile("song.mrsproject");
    desktop.app.save_project(std::filesystem::path(song.getFullPathName().toWideCharPointer()));
    desktop.bindLiveItem(id, song);
    liveCheck(desktop.liveDocument->currentLinked() && desktop.project()->tracks.size() == 1,
              "Explicit item binding loads real Studio project");
    desktop.saveFile(saved);
    const auto reopened = LiveDocument::read(saved);
    liveCheck(reopened.projectFor(id) == 0 && reopened.interfaceState["items"].size() == 3 &&
                  live::tasks(reopened.interfaceState, id).size() == 7,
              "Native v2 round-trips references and organizer");
    desktop.selectLiveItem(second);
    liveCheck(desktop.liveDocument->active == -1 && desktop.project()->tracks.empty(),
              "Unlinked selection clears previous project audio state");
    desktop.saveFile(saved);
    desktop.openFile(saved);
    liveCheck(!desktop.liveDocument->currentLinked() && desktop.project()->tracks.empty(),
              "Show reopens an unlinked current item without playing another song");
    desktop.selectLiveItem(id);
    livePump();
    native->showBrowser(true);
    livePump();
    for (const auto size : {juce::Point<int>{1200, 700}, juce::Point<int>{1920, 1080}}) {
        desktop.setSize(size.x, size.y);
        livePump();
        livePreview(desktop, "workspace-" + juce::String(size.x));
    }
    native->showBrowser(false);
    livePump();
    livePreview(desktop, "timeline-1920");
    LiveItemEditor card(desktop, id);
    card.setVisible(true);
    livePump();
    int taskFields = 0;
    std::function<void(juce::Component &)> countTasks = [&](juce::Component &rootComponent) {
        if (auto *field = dynamic_cast<juce::TextEditor *>(&rootComponent); field && field->getTitle() == "Task title")
            ++taskFields;
        for (auto *child : rootComponent.getChildren())
            countTasks(*child);
    };
    countTasks(card);
    liveCheck(taskFields == 7, "Native organizer creates all visible task editors");
    auto *notesField = dynamic_cast<juce::TextEditor *>(liveComponent(card, "live-item-notes"));
    auto *nameField = dynamic_cast<juce::TextEditor *>(liveComponent(card, "live-item-name"));
    auto *tempoField = dynamic_cast<juce::TextEditor *>(liveComponent(card, "live-item-tempo"));
    liveCheck(notesField && notesField->isVisible() && nameField && tempoField, "Item fields are visible without Properties or Apply");
    liveCheck(notesField->getY() < tempoField->getY(), "Notes are directly below tasks, above musical properties");
    int rootActions = 0;
    bool actionsShareRow = true;
    int actionsY = -1;
    juce::StringArray availableActions;
    int statusWidth = -1;
    for (auto *child : card.getChildren()) {
        if (auto *button = dynamic_cast<juce::TextButton *>(child)) {
            if (rootActions == 0)
                actionsY = button->getY();
            actionsShareRow = actionsShareRow && button->getY() == actionsY;
            ++rootActions;
            availableActions.add(button->getButtonText());
        }
        if (auto *statusBox = dynamic_cast<LiveStatusBox *>(child))
            statusWidth = statusBox->getWidth();
    }
    const bool hasOldItemAction = availableActions.contains("Save for All") ||
                       availableActions.contains("Priority / Progress...") ||
                       availableActions.contains("Add to Setlist") ||
                       availableActions.contains("Undo show") || availableActions.contains("Redo show");
    liveCheck(rootActions == 3 && actionsShareRow && !hasOldItemAction && statusWidth == 94,
              "#499 Item context puts its three actions in one row and keeps the compact Status control");
    const auto oldNotes = live::find(desktop.liveDocument->interfaceState, "items", id)["notes"].toString();
    card.addToDesktop(juce::ComponentPeer::windowIsTemporary);
    card.toFront(true); livePump();
    notesField->grabKeyboardFocus(); livePump();
    liveCheck(notesField->hasKeyboardFocus(true), "Notes input has native keyboard focus");
    notesField->setText("Immediate note", true);
    livePump();
    notesField->moveCaretToEnd();
    liveCheck(notesField->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "Notes handles Enter as a new line");
    livePump();
    notesField->insertTextAtCaret("Second line"); livePump();
    const auto actualNotes=live::find(desktop.liveDocument->interfaceState,"items",id)["notes"].toString();
    if(actualNotes != "Immediate note\nSecond line" || !desktop.liveDirty)
        throw std::runtime_error(("Notes input/model mismatch: field="+juce::JSON::toString(juce::var(notesField->getText()))+
            "; model="+juce::JSON::toString(juce::var(actualNotes))+"; dirty="+juce::String(desktop.liveDirty?1:0)).toStdString());
    // Once focus is outside the editor, a pending text notification still must
    // win over the panel's revision-driven refresh.
    const auto notesBeforePending=actualNotes;
    desktop.liveUndo.beginNewTransaction("Notes pending input");
    tempoField->grabKeyboardFocus();
    notesField->insertTextAtCaret(" pending"); ++desktop.liveUiRevision; livePump();
    liveCheck(live::find(desktop.liveDocument->interfaceState,"items",id)["notes"].toString()=="Immediate note\nSecond line pending",
              "Notes survive pending async notification after blur");
    const auto beforeNotesFocus=live::canonical(desktop.liveDocument->interfaceState);
    notesField->grabKeyboardFocus(); livePump();
    liveCheck(live::canonical(desktop.liveDocument->interfaceState)==beforeNotesFocus,
              "Leaving unchanged Tempo preserves stored JSON and does not create a spurious edit");
    desktop.undoLiveInterface();
    // A late focus notification must not write the old view over the model
    // before the revision timer can display the undone value.
    notesField->onFocusLost();
    livePump();
    for(int retry=0; retry<8 && notesField->getText()!=notesBeforePending; ++retry) livePump();
    const auto undoneNotes=live::find(desktop.liveDocument->interfaceState,"items",id)["notes"].toString();
    if(undoneNotes!=notesBeforePending || notesField->getText()!=notesBeforePending)
        throw std::runtime_error(("Notes focused Undo mismatch: expected="+juce::JSON::toString(juce::var(notesBeforePending))+
            "; model="+juce::JSON::toString(juce::var(undoneNotes))+"; field="+
            juce::JSON::toString(juce::var(notesField->getText()))).toStdString());
    desktop.setLiveItemNotes(id,oldNotes); livePump();
    tempoField->grabKeyboardFocus(); livePump();
    const auto oldName = live::find(desktop.liveDocument->interfaceState, "items", id)["name"].toString();
    nameField->grabKeyboardFocus(); livePump();
    nameField->setText("Immediate title", true); livePump();
    liveCheck(live::find(desktop.liveDocument->interfaceState, "items", id)["name"].toString() == oldName &&
              nameField->getText() == "Immediate title",
              "#31 Item title draft remains in the focused editor, without show-wide edit on typing");
    nameField->onReturnKey(); livePump();
    liveCheck(live::find(desktop.liveDocument->interfaceState, "items", id)["name"].toString() == "Immediate title",
              "#31 Item title commits once on Return");
    desktop.undoLiveInterface(); livePump();
    liveCheck(live::find(desktop.liveDocument->interfaceState, "items", id)["name"].toString() == oldName,
              "#31 Title Undo restores prior value after confirmed edit");
    card.removeFromDesktop();
    const int shortNotesHeight = notesField->getHeight();
    const int shortPanelHeight = card.getHeight();
    juce::String longNotes;
    for (int line = 0; line < 18; ++line)
        longNotes += "A longer note paragraph with wrapping and detail, line " +
                     juce::String(line) + "\n";
    notesField->setText(longNotes, true);
    livePump();
    if (notesField->getHeight() <= shortNotesHeight || card.getHeight() <= shortPanelHeight)
        throw std::runtime_error(("Notes auto-grow: previous field/panel " + juce::String(shortNotesHeight) +
            "/" + juce::String(shortPanelHeight) + ", current " + juce::String(notesField->getHeight()) +
            "/" + juce::String(card.getHeight()) + ", laid-out text " +
            juce::String(notesField->getTextHeight())).toStdString());
    notesField->setText(oldNotes, true);
    livePump();
    if (notesField->getHeight() != shortNotesHeight || card.getHeight() != shortPanelHeight)
        throw std::runtime_error(("Notes auto-shrink: previous field/panel " + juce::String(shortNotesHeight) +
            "/" + juce::String(shortPanelHeight) + ", current " + juce::String(notesField->getHeight()) +
            "/" + juce::String(card.getHeight()) + ", laid-out text " +
            juce::String(notesField->getTextHeight())).toStdString());
    livePreview(card, "organizer");
    auto *mixerToggle = dynamic_cast<juce::TextButton *>(liveComponent(desktop, "live-mixer-toggle"));
    liveCheck(mixerToggle, "Mixer has a toolbar toggle");
    mixerToggle->onClick(); livePump();
    auto *mixer = liveComponent(desktop, "live-mixer");
    liveCheck(mixer && mixer->isVisible(), "Mixer drawer opens independently of item Browser");
    const auto grid = layout.bounds("song.timeline", desktop.getWidth(), desktop.getHeight());
    const auto headers = layout.bounds("track.channels", desktop.getWidth(), desktop.getHeight());
    const auto* stripViewport = liveComponent(*mixer, "live-mixer-strips");
    liveCheck(mixer->getX() == headers.getX() && mixer->getRight() == grid.getRight() &&
                  stripViewport && mixer->getX() + stripViewport->getX() == grid.getX() &&
                  stripViewport->getWidth() == grid.getWidth(),
              "Mixer dock covers track headers, while channel strips start at the timeline grid");
    livePreview(desktop, "mixer");
    mixerToggle->onClick(); livePump();
    liveCheck(!mixer->isVisible(), "Repeated Mixer toggle closes drawer");
    auto *setlistMenu = dynamic_cast<juce::TextButton *>(liveComponent(desktop, "live-setlist-menu"));
    liveCheck(setlistMenu != nullptr, "Setlist provides an explicit menu anchor");
    const auto beforeMenus = desktop.liveDocument->signature();
    const auto checkMenu = [&](juce::Point<int> screen) {
        livePump();
        auto *menu = liveComponent(desktop, "live-setlist-context");
        liveCheck(menu != nullptr, "Setlist uses the owned context surface");
        auto *box = menu->findParentComponentOfClass<juce::CallOutBox>();
        const auto point = desktop.getLocalPoint(nullptr, screen);
        if (!box || box->getX() != point.x + 2 || box->getY() != point.y + 2) {
            livePreview(desktop, "setlist-anchor-failure");
            throw std::runtime_error(("Setlist menu anchor: expected " + point.translated(2, 2).toString() +
                "; actual " + (box ? box->getBounds().toString() : juce::String("missing box")) +
                "; horizontal scale " + juce::String(desktop.getTransform().mat00)).toStdString());
        }
        box->dismiss(); livePump();
    };
    setlistMenu->onClick(); checkMenu(setlistMenu->getScreenBounds().getBottomLeft());
    auto *setlistSurface = liveComponent(desktop, "live-setlist");
    const auto menuTime = juce::Time::getCurrentTime();
    for (const float scale : {1.f, .75f}) {
        desktop.setTransform(juce::AffineTransform::scale(scale));
        const juce::Point<float> point{32.f, 150.f};
        const juce::MouseEvent contextClick(juce::Desktop::getInstance().getMainMouseSource(), point,
            juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier), 1, 0, 0, 0, 0,
            setlistSurface, setlistSurface, menuTime, point, menuTime, 1, false);
        setlistSurface->mouseDown(contextClick); checkMenu(contextClick.getScreenPosition());
    }
    desktop.setTransform(juce::AffineTransform());
    liveCheck(desktop.liveDocument->signature() == beforeMenus, "Opening Setlist menus does not edit the show");

    const auto beforeContext = juce::JSON::toString(desktop.liveDocument->interfaceState);
    auto contextContent = std::make_unique<LiveItemEditor>(desktop, id);
    auto &contextBox = showLiveContext(std::move(contextContent), desktop, desktop.getScreenBounds().withSize(1, 1));
    livePump();
    liveCheck(contextBox.getParentComponent() == &desktop &&
                  dynamic_cast<Theme *>(&contextBox.getLookAndFeel())->liveContextStyle(),
              "Item editor uses an owned contextual surface");
    liveCheck(desktop.getLocalBounds().contains(contextBox.getBounds()), "Item contextual panel fits the workspace");
    livePreview(desktop, "item-context");
    contextBox.dismiss();
    livePump();
    liveCheck(juce::JSON::toString(desktop.liveDocument->interfaceState) == beforeContext,
              "Opening and dismissing item context preserves show data");
    LiveCardEditor cardLayout(desktop, layout.defaults["itemCardLayout"]);
    livePreview(cardLayout, "card-layout");
    const auto wrongName = folder.getChildFile("chosen-name.json");
    desktop.saveFile(wrongName);
    liveCheck(wrongName.withFileExtension("mrlive").existsAsFile() && !wrongName.existsAsFile(),
              "Native show save always uses .mrlive");
    LiveDocument legacy;
    legacy.projects = {song};
    legacy.active = 0;
    const auto old = folder.getChildFile("legacy.mrlive");
    legacy.write(old);
    liveCheck(LiveDocument::read(old).interfaceState["items"].size() == 1,
              "Native v1 files migrate to catalog metadata");
    liveCheck(fixture.loadFileAsString() == original, "Editor source export remains unchanged");
    {
        // Synthetic PCM only: exercise shared rendering without ASIO or personal media.
        const auto waveFile = folder.getChildFile("live-tone.wav");
        {
            std::ofstream out(std::filesystem::path(waveFile.getFullPathName().toWideCharPointer()), std::ios::binary);
            auto u16 = [&](unsigned value) {
                out.put(static_cast<char>(value & 255));
                out.put(static_cast<char>((value >> 8) & 255));
            };
            auto u32 = [&](unsigned value) {
                u16(value & 65535);
                u16(value >> 16);
            };
            out.write("RIFF", 4);
            u32(36 + 192000);
            out.write("WAVEfmt ", 8);
            u32(16);
            u16(1);
            u16(2);
            u32(48000);
            u32(192000);
            u16(4);
            u16(16);
            out.write("data", 4);
            u32(192000);
            for (int n = 0; n < 96000; ++n)
                u16(8192);
        }
        liveManagedMediaSmoke(waveFile);
        liveSeparateFirstStemSmoke(waveFile);
        liveEquivalentStemChannelsSmoke(waveFile);
        liveDisplayPollingSmoke(fixture,waveFile);
        liveItemEditorCommitSmoke(fixture);
    liveOrganizerCommitSmoke(fixture);
    liveOrganizerStructuralAndSharedItemSmoke(fixture);
    liveNotesAndMusicalNameSmoke(fixture);
    liveEditArchitectureSmoke(fixture);
    livePerformanceModeSmoke(fixture);
        liveImportedAudioSelectionSmoke(fixture,waveFile);
        liveSelectionRefreshSmoke(fixture,waveFile);
        // #300: one Core graph contains a physical Live Input + WAV simultaneously.
        // Manual switches are stopped/quiescent; #301 owns real-time seamless handoff.
        {
            Desktop combined(true,false,true);
            combined.importLiveShow(fixture);
            combined.app.connect(std::make_unique<LivePlaybackTestDevice>(),
                                 {0,48000,128,{0},{0,1},1});
            const auto player=combined.liveDocument->interfaceState["channels"][1]["id"].toString();
            liveCheck(live::find(combined.liveDocument->interfaceState,"channels",player)["type"].toString()=="Player",
                      "Shared Live + WAV uses the physical Player channel");
            combined.startLiveAudioInput(0,player);
            const auto combinedAnchorId=*combined.liveInputTrack(player);
            mrs::NativeInsert combinedNativeGain;combinedNativeGain.id=mrs::new_id();
            combinedNativeGain.kind=mrs::InsertKind::gain;combinedNativeGain.gain=.5f;
            combined.app.set_inserts(combinedAnchorId,{combinedNativeGain});
            const auto combinedInsertGeneration=combined.app.insert_generation();
            const auto combinedEngine=combined.app.engine();
            const auto combinedFirstItem=combined.liveDocument->interfaceState["currentItem"].toString();
            const auto combinedSecondItem=combined.liveDocument->interfaceState["items"][1]["id"].toString();
            combined.attachLivePlayback(combinedSecondItem,waveFile);
            combined.selectLiveItem(combinedSecondItem);
            const auto combinedPreparationDeadline=juce::Time::getMillisecondCounter()+5000;
            while(combined.livePlaybackLoading && juce::Time::getMillisecondCounter()<combinedPreparationDeadline) {
                combined.app.poll();combined.syncLivePlayback();juce::Thread::sleep(1);
            }
            liveCheck(combined.livePlaybackReady() && combined.project()->tracks.size()==2 &&
                      combined.project()->tracks.back().id==combinedAnchorId &&
                      combined.project()->tracks.back().input_monitor &&
                      combined.project()->tracks.back().inserts==std::vector<mrs::NativeInsert>{combinedNativeGain} &&
                      combined.app.insert_generation()==combinedInsertGeneration && combined.app.engine()==combinedEngine &&
                      combined.app.playback_sources().size()==1,
                      "Manual WAV handoff keeps the same Core monitor, insert runtime and source mapping");
            combined.app.validate_playback_regions(
                live::playbackStemLayouts(combined.liveDocument->interfaceState,combinedSecondItem,48000));
            liveCheck(combined.transientLiveRuntime(),
                      "Combined Live Input and Playback remain transient .mrlive runtime, not a Studio song");
            const auto combinedSavedShow=folder.getChildFile("combined-input-wav.mrlive");
            combined.saveFile(combinedSavedShow);
            liveCheck(LiveDocument::read(combinedSavedShow).projects.empty(),
                      "Saving combined Live + WAV does not create Studio project references");
            combined.app.play();
            std::array<float,128> combinedGuitarSignal{},combinedSilentInput{};
            std::array<float,256> combinedPlaybackOutput{},combinedMonitoredOutput{};
            for(int combinedBlock=0;combinedBlock<4;++combinedBlock)
                combined.app.engine()->process(combinedSilentInput.data(),combinedPlaybackOutput.data(),128);
            combinedGuitarSignal.fill(.5f);
            for(int combinedBlock=0;combinedBlock<4;++combinedBlock)
                combined.app.engine()->process(combinedGuitarSignal.data(),combinedMonitoredOutput.data(),128);
            liveCheck(combinedMonitoredOutput[24]>combinedPlaybackOutput[24]+.02f,
                      "One active Core callback mixes WAV and monitored guitar through retained insert");
            bool combinedSwitchBlocked=false;
            try{combined.selectLiveItem(combinedFirstItem);}catch(const std::exception&){combinedSwitchBlocked=true;}
            liveCheck(combinedSwitchBlocked && combined.project()->tracks.back().id==combinedAnchorId,
                      "Active Playback cannot rehome a live insert graph while audio runs");
            combined.app.stop();
            combined.app.engine()->process(combinedSilentInput.data(),combinedMonitoredOutput.data(),128);
            combined.selectLiveItem(combinedFirstItem);
            liveCheck(combined.project()->tracks.size()==1 &&
                      combined.project()->tracks.front().id==combinedAnchorId &&
                      combined.project()->tracks.front().input_monitor &&
                      combined.app.insert_generation()==combinedInsertGeneration &&
                      combined.app.engine()==combinedEngine,
                      "Returning to empty item preserves live DSP and releases WAV-only sources");
            combined.releaseLiveInput();
        }
        Desktop playbackDesktop(true, false, true);
        playbackDesktop.importLiveShow(fixture);
        playbackDesktop.app.disconnect();
        playbackDesktop.selectLiveItem(id);
        playbackDesktop.attachLivePlayback(id, waveFile);
        const auto waitPlayback = [&] {
            const auto deadline = juce::Time::getMillisecondCounter() + 5000;
            while (playbackDesktop.livePlaybackLoading && juce::Time::getMillisecondCounter() < deadline) {
                playbackDesktop.app.poll();
                playbackDesktop.syncLivePlayback();
                juce::Thread::sleep(1);
            }
        };
        waitPlayback();
        liveCheck(playbackDesktop.livePerformanceKey==live::performanceKey(playbackDesktop.liveDocument->interfaceState,id),
                  "Activation finishes performance plan synchronization before Play");
        liveCheck(playbackDesktop.livePlaybackReady() && playbackDesktop.project()->clips.size() == 1 &&
                      playbackDesktop.liveDocument->projects.empty(),
                  "WAV materializes into shared Core without Studio project references");

        liveCheck(playbackDesktop.project()->time.tempos.front().bpm == 92 &&
                      playbackDesktop.project()->sections.size() == 4,
                  "Native tempo and sections materialize in shared Project");
        playbackDesktop.app.connect(std::make_unique<LivePlaybackTestDevice>(), {0, 48000, 128, {}, {0, 1}, 1});
        auto *playbackTimeline = dynamic_cast<LiveTimeline *>(liveComponent(playbackDesktop, "live-show-timeline"));
        liveCheck(playbackTimeline != nullptr, "Playback has native timeline");
        playbackTimeline->refresh();
        auto *transportLine = dynamic_cast<PlayheadLine *>(liveComponent(*playbackTimeline, "live-transport-playhead"));
        liveCheck(transportLine != nullptr, "Timeline owns a real transport playhead");
        transportLine->update();
        const int startX = transportLine->getX();
        const float startPosition = playbackTimeline->playheadBounds().getX();
        std::array<float, 256> audio{};
        const auto render = [&] {
            for (int n = 0; n < 4; ++n)
                playbackDesktop.app.engine()->process(nullptr, audio.data(), 128);
        };
        for (auto *child : playbackTimeline->getChildren())
            if (auto *scroll = dynamic_cast<juce::Viewport *>(child))
                scroll->setViewPosition(1000, 0);
        playbackDesktop.action(30);
        playbackDesktop.syncLivePlayback();
        render();
        const float fullLevel = std::abs(audio[200]);
        playbackTimeline->refresh();
        for (auto *child : playbackTimeline->getChildren())
            if (auto *scroll = dynamic_cast<juce::Viewport *>(child))
                liveCheck(scroll->getViewPositionX() <= playbackTimeline->playheadBounds().getX(),
                          "Starting Playback reveals an off-screen playhead");
        transportLine->update();
        liveCheck(transportLine->getHeight() > 0 && playbackTimeline->playheadBounds().getX() > startPosition,
                  "Timeline playhead advances with rendered Core audio");
        liveCheck(fullLevel > .01f && playbackDesktop.app.engine()->state().sample > 0,
                  "Live transport produces actual PCM through shared AudioEngine");
        // A human scroll during Play overrides Follow instead of being
        // dragged back to the centre on the next 15 Hz refresh.
        auto* followTransport=dynamic_cast<juce::TextButton*>(
            liveComponent(playbackDesktop,"live-transport-follow-playhead"));
        juce::Viewport* followViewport=nullptr;
        for(auto* child:playbackTimeline->getChildren())
            if(auto* candidate=dynamic_cast<juce::Viewport*>(child))followViewport=candidate;
        liveCheck(followTransport && followViewport,"#309 Follow controls real native playback timeline");
        const auto runningSample=playbackDesktop.app.engine()->state().sample;
        followTransport->triggerClick();
        livePump();
        liveCheck(playbackTimeline->followsPlayhead() &&
                  playbackDesktop.app.engine()->state().sample==runningSample,
                  "#309 follow toggle while playing does not seek or restart audio");
        const int beforeManual=followViewport->getViewPositionX();
        followViewport->setViewPosition(beforeManual+90,followViewport->getViewPositionY());
        liveCheck(followViewport->getViewPositionX()!=beforeManual &&
                  playbackTimeline->followPausedByNavigation(),
                  "#309 manual horizontal Timeline scroll suspends Follow during Play");
        const int manuallyScrolled=followViewport->getViewPositionX();
        playbackTimeline->refresh();
        liveCheck(followViewport->getViewPositionX()==manuallyScrolled,
                  "#309 Follow does not undo manual navigation");
        followTransport->triggerClick();
        livePump();
        liveCheck(!playbackTimeline->followsPlayhead() &&
                  playbackDesktop.app.engine()->state().sample==runningSample,
                  "#309 switch Follow off without altering shared Core transport sample");
        playbackDesktop.setLivePlaybackMix(-6., false, true);
        render();
        liveCheck(std::abs(audio[200]) < fullLevel * .75f && playbackDesktop.project()->tracks.front().mix.solo,
                  "Item gain and Solo reach the Core mixer");
        // Shared Core explicitly prioritizes Solo over a stored Mute.
        playbackDesktop.setLivePlaybackMix(-6., true, false);
        render();
        liveCheck(playbackDesktop.project()->tracks.front().mix.mute &&
                      !playbackDesktop.project()->tracks.front().mix.solo &&
                      std::abs(audio[200]) < .0001f,
                  "Mute without Solo silences rendered audio");
        playbackDesktop.undoLiveInterface();
        playbackDesktop.syncLivePlayback();
        render();
        liveCheck(!playbackDesktop.project()->tracks.front().mix.mute &&
                      playbackDesktop.project()->tracks.front().mix.solo &&
                      std::abs(audio[200]) > .01f,
                  "Show Undo restores audible mixer state");
        playbackDesktop.setLivePlaybackMix(-6., true, true);
        render();
        liveCheck(playbackDesktop.project()->tracks.front().mix.mute &&
                      playbackDesktop.project()->tracks.front().mix.solo &&
                      std::abs(audio[200]) > .01f,
                  "Explicit Solo overrides stored Mute in the shared Core");
        playbackDesktop.undoLiveInterface();
        playbackDesktop.syncLivePlayback();
        render();
        liveCheck(!playbackDesktop.project()->tracks.front().mix.mute &&
                      playbackDesktop.project()->tracks.front().mix.solo &&
                      std::abs(audio[200]) > .01f,
                  "Show Undo restores unmuted Solo after Mute plus Solo");
        playbackDesktop.action(31);
        render();
        liveCheck(playbackDesktop.app.engine()->state().playback == mrs::PlaybackState::paused,
                  "Live Pause reaches shared Transport");
        transportLine->update();
        const int pausedX = transportLine->getX();
        render();
        transportLine->update();
        liveCheck(transportLine->getX() == pausedX, "Paused playhead stays at actual transport position");
        playbackDesktop.editLiveInterface("Stop returns to start fixture",[&](auto& state){live::put(live::performance(state),"backToStart",true);});
        playbackDesktop.syncLivePlayback();
        playbackDesktop.action(32);
        render();
        liveCheck(playbackDesktop.app.engine()->state().sample == 0, "Live Stop resets actual transport position");
        transportLine->update();
        liveCheck(transportLine->getX() == startX &&
                      std::abs(playbackTimeline->playheadBounds().getX() - startPosition) < .001f,
                  "Stop returns timeline playhead to item start");

        playbackDesktop.editLiveInterface("Zoom for clip editing", [&](auto &state) {
            live::put(live::performance(state), "stemsExpanded", true);
            auto &viewState = live::map(live::map(live::performance(state), "arrangement"), id);
            live::put(viewState, "scale", 128.);
        });
        playbackTimeline->refresh();
        auto *trimTimelineBody = liveComponent(*playbackTimeline, "live-timeline-items");
        const auto dragTime = juce::Time::getCurrentTime();
        const auto dragEvent = [&](float x) {
            const auto channel = live::playbackContainer(playbackDesktop.liveDocument->interfaceState);
            const juce::Point<float> point{x, static_cast<float>(playbackTimeline->playbackStemLaneBounds(channel).getY() + 20)};
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), point,
                                    juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                                    trimTimelineBody, trimTimelineBody, dragTime, point, dragTime, 1, false);
        };
        const auto untrimmed = playbackDesktop.project();
        trimTimelineBody->mouseDown(dragEvent(1.f));
        trimTimelineBody->mouseDrag(dragEvent(33.f));
        liveCheck(playbackDesktop.project() == untrimmed, "Trim drag previews without publishing per-frame Core edits");
        trimTimelineBody->mouseUp(dragEvent(33.f));
        liveCheck(playbackDesktop.project()->clips.front().start > 0 &&
                      playbackDesktop.project()->clips.front().start ==
                          playbackDesktop.project()->clips.front().source_offset,
                  "Releasing the left clip edge commits nondestructive trim");
        playbackDesktop.undoLiveInterface();
        playbackDesktop.syncLivePlayback();
        liveCheck(playbackDesktop.project()->clips.front().length == 48000,
                  "One show Undo reverses the whole edge drag");

        // Trim uses the existing Core source window; no destructive WAV rewrite or second audio path.
        auto *trimIn = dynamic_cast<juce::TextEditor *>(liveComponent(playbackDesktop, "live-trim-start"));
        auto *trimOut = dynamic_cast<juce::TextEditor *>(liveComponent(playbackDesktop, "live-trim-end"));
        auto *trimButton = dynamic_cast<juce::TextButton *>(liveComponent(playbackDesktop, "live-trim-apply"));
        liveCheck(trimIn && trimOut && trimButton, "Playback exposes precise source trim controls");
        trimIn->setText("0.02", false);
        trimOut->setText("0.08", false);
        trimButton->onClick();
        liveCheck(playbackDesktop.project()->clips.front().start == 960 &&
                      playbackDesktop.project()->clips.front().source_offset == 960 &&
                      playbackDesktop.project()->clips.front().length == 2880,
                  "Trim maps seconds into the real Core source window");
        const auto trimmedProject = playbackDesktop.project();
        bool trimRejected = false;
        try {
            playbackDesktop.setLivePlaybackTrim(.02, 2.);
        } catch (const std::exception &) {
            trimRejected = true;
        }
        liveCheck(trimRejected && playbackDesktop.project() == trimmedProject,
                  "Out-of-source trim is rejected without committing show or Core changes");
        playbackDesktop.undoLiveInterface();
        playbackDesktop.syncLivePlayback();
        liveCheck(playbackDesktop.project()->clips.front().start == 0 &&
                      playbackDesktop.project()->clips.front().source_offset == 0 &&
                      playbackDesktop.project()->clips.front().length == 48000,
                  "Show Undo restores the full original source extent");
        playbackDesktop.undoLiveInterface(true);
        playbackDesktop.syncLivePlayback();
        liveCheck(playbackDesktop.project()->clips.front().length == 2880, "Show Redo restores nondestructive trim");
        playbackDesktop.app.connect(std::make_unique<LivePlaybackTestDevice>(), {0, 48000, 128, {}, {0, 1}, 1});
        playbackDesktop.app.seek(0);
        playbackDesktop.app.play();
        render();
        liveCheck(std::abs(audio[200]) < .0001f, "Trimmed source prefix is silent on the actual timeline");
        const auto beforePlayingTrim = playbackDesktop.liveDocument->signature();
        trimRejected = false;
        try {
            playbackDesktop.setLivePlaybackTrim(0., 1.);
        } catch (const std::exception &) {
            trimRejected = true;
        }
        liveCheck(trimRejected && playbackDesktop.liveDocument->signature() == beforePlayingTrim,
                  "Playing trim guard preserves show history atomically");
        playbackDesktop.app.seek(960);
        render();
        liveCheck(std::abs(audio[200]) > .01f, "Trim retains audible original PCM inside the source window");
        playbackDesktop.app.stop();
        render();
        playbackTimeline->refresh();
        auto *channelMute = dynamic_cast<juce::TextButton *>(liveComponent(*playbackTimeline, "live-channel-mute"));
        auto *channelSolo = dynamic_cast<juce::TextButton *>(liveComponent(*playbackTimeline, "live-channel-solo"));
        auto *channelGain = dynamic_cast<juce::Slider *>(liveComponent(*playbackTimeline, "live-channel-gain"));
        liveCheck(channelMute && channelSolo && channelGain && channelMute->isEnabled(),
                  "Playback channel has bound mix controls");
        channelMute->setToggleState(true, juce::dontSendNotification);
        channelMute->onClick();
        liveCheck(playbackDesktop.project()->tracks.front().mix.mute,
                  "Channel Mute edits the same shared mixer as the Playback panel");
        playbackDesktop.undoLiveInterface();
        playbackDesktop.syncLivePlayback();
        playbackTimeline->refresh();
        liveCheck(!channelMute->getToggleState(), "Channel controls reflect show Undo");

        const auto playbackShow = folder.getChildFile("playback.mrlive");
        playbackDesktop.saveFile(playbackShow);
        const auto playbackSaved = LiveDocument::read(playbackShow);
        liveCheck(playbackSaved.projects.empty() &&
                      live::playback(playbackSaved.interfaceState, id)["file"].toString() ==
                          waveFile.getFullPathName() &&
                      static_cast<double>(live::playback(playbackSaved.interfaceState, id)["gain"]) == -6. &&
                      static_cast<double>(live::playback(playbackSaved.interfaceState, id)["trimStart"]) == .02 &&
                      static_cast<double>(live::playback(playbackSaved.interfaceState, id)["trimEnd"]) == .08 &&
                      !playbackDesktop.documentDirty(),
                  "Playback media and mix round-trip solely through mrlive");
        const auto savedJson = juce::JSON::parse(playbackShow.loadFileAsString());
        liveCheck(live::playback(savedJson["interface"], id)["file"].toString() == "live-tone.wav",
                  "Playback reference is relative to the show folder");

        const auto movedShow = folder.getChildFile("relocated").getChildFile("copy.mrlive");
        playbackSaved.write(movedShow);
        const auto moved = LiveDocument::read(movedShow);
        liveCheck(live::playback(moved.interfaceState, id)["file"].toString() == waveFile.getFullPathName(),
                  "Save As rebases working audio");
        playbackDesktop.openFile(playbackShow);
        playbackDesktop.syncLivePlayback();
        waitPlayback();
        liveCheck(playbackDesktop.livePlaybackReady() &&
                      playbackDesktop.project()->clips.front().source_offset == 960 &&
                      playbackDesktop.project()->clips.front().length == 2880,
                  "Reopened show materializes saved trim in shared Core");
        liveCheck(playbackDesktop.livePlaybackReady(), "Reopened show prepares its audio again");

        const auto projected = playbackDesktop.project();
        playbackDesktop.action(10);
        liveCheck(playbackDesktop.project() == projected && playbackDesktop.livePlaybackReady(),
                  "Show Undo never undoes generated Core projection after reopen");
        playbackDesktop.setLivePlaybackTrim(0., 1.);
        playbackDesktop.app.connect(std::make_unique<LivePlaybackTestDevice>(), {0, 48000, 128, {}, {0, 1}, 1});
        playbackDesktop.editLiveInterface("Musical context", [&](auto &state) {
            auto &item = live::require(state, "items", id);
            live::put(item, "tempo", 90.);
            live::put(item, "meter", "3/4");
            // One-second PCM exercises trim and natural audio extent above. Musical
            // navigation below needs an explicit show length covering Verse (bar 21.5).
            live::setItemView(state, id, "length", 86.);
            live::put(*live::property(item, "sections").getArray()->getRawDataPointer(), "length", 22.);
            auto chord = live::object();
            live::put(chord, "id", "native-chord-test");
            live::put(chord, "symbol", "C");
            live::put(chord, "start", 0.);
            live::put(chord, "length", 2.);
            juce::Array<juce::var> chords;
            chords.add(chord);
            live::put(live::map(live::performance(state), "chords"), id, chords);
        });
        playbackDesktop.syncLivePlayback();
        liveCheck(playbackDesktop.livePlaybackReady() && playbackDesktop.project()->time.tempos.front().bpm == 90 &&
                      playbackDesktop.project()->time.meters.front().numerator == 3 &&
                      playbackDesktop.project()->chords.size() == 1,
                  "Tempo meter and Chord Track use shared Project without reimporting audio");
        liveCheck(playbackDesktop.project()->sections[0].end == playbackDesktop.project()->sections[1].start &&
                      static_cast<double>(live::find(playbackDesktop.liveDocument->interfaceState, "items",
                                                     id)["sections"][0]["length"]) == 22.,
                  "Core resolves section overlap at next start without rewriting authored show spans");
        playbackDesktop.app.poll();
        liveCheck(playbackDesktop.app.musical().state().current_chord.has_value(),
                  "Shared musical context exposes authored chord");
        playbackDesktop.action(35);
        render();
        playbackDesktop.app.poll();
        const auto verse = playbackDesktop.project()->sections[1];
        const mrs::Timeline musicClock(playbackDesktop.project()->time, 48000);
        liveCheck(playbackDesktop.app.engine()->state().sample == musicClock.to_samples(verse.start) &&
                      playbackDesktop.app.musical().state().current_section->id == verse.id,
                  "Next Section seeks shared transport under item meter and tempo");
        playbackDesktop.action(36);
        render();
        liveCheck(
            playbackDesktop.app.engine()->state().loop ==
                std::optional<mrs::LoopRange>{{musicClock.to_samples(verse.start), musicClock.to_samples(verse.end)}},
            "Section Loop reaches real engine sample range");
        playbackDesktop.action(36);
        render();
        playbackDesktop.app.poll();
        playbackDesktop.action(34);
        render();
        playbackDesktop.app.poll();
        liveCheck(playbackDesktop.app.engine()->state().sample == 0 && !playbackDesktop.app.engine()->state().loop,
                  "Previous Section and Loop Off affect real transport");
        playbackTimeline->refresh();
        auto *timelineBody = liveComponent(*playbackTimeline, "live-timeline-items");
        liveCheck(timelineBody != nullptr, "Native timeline body exists");
        const auto view =
            playbackDesktop.liveDocument->interfaceState["performance"]["arrangement"][juce::Identifier(id)];
        const double viewScale = view.hasProperty("scale") ? static_cast<double>(view["scale"]) : 16.;
        const double viewLead = view.hasProperty("lead") ? static_cast<double>(view["lead"]) : 0.;
        const auto seekTime = juce::Time::getCurrentTime();
        const auto seekClick = [&](juce::Point<float> point) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), point,
                                    juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                                    timelineBody, timelineBody, seekTime, point, seekTime, 1, false);
        };
        const float rulerX = static_cast<float>(1. + (viewLead + 1.) * viewScale);
        timelineBody->mouseDown(seekClick({rulerX, 72.f}));
        render();
        playbackDesktop.app.poll();
        liveCheck(playbackDesktop.app.engine()->state().sample == musicClock.to_samples(3 * mrs::ppq),
                  "Timeline ruler seeks real audio under 3/4 meter");
        const float audioX = static_cast<float>(1. + (viewLead + .5 / 2.) * viewScale);
        int playbackLane = 0;
        for (const auto &channel : *playbackDesktop.liveDocument->interfaceState["channels"].getArray()) {
            if (channel["type"].toString() == "Playback")
                break;
            ++playbackLane;
        }
        timelineBody->mouseDown(seekClick({audioX, static_cast<float>(158 + playbackLane * 124 + 32)}));
        render();
        liveCheck(std::abs(playbackDesktop.app.engine()->state().sample - 24000) < 50,
                  "Clicking the real Playback lane seeks shared audio to that time");
        const float verseX = static_cast<float>(1. + (viewLead + 21.75) * viewScale);
        const auto beforeSectionClick=playbackDesktop.app.engine()->state().sample;
        timelineBody->mouseDown(seekClick({verseX, 100.f}));
        timelineBody->mouseUp(seekClick({verseX, 100.f}));render();
        liveCheck(playbackDesktop.app.engine()->state().sample==beforeSectionClick,
                  "Single Section click selects without moving transport");
        timelineBody->mouseDoubleClick(seekClick({verseX, 100.f}));
        render();
        playbackDesktop.app.poll();
        liveCheck(playbackDesktop.app.engine()->state().sample == musicClock.to_samples(verse.start),
                  "Section double-click within authored overlap seeks the same section as Core");
        playbackDesktop.action(32);
        render();
        playbackDesktop.app.poll();
        playbackDesktop.action(30);
        render();
        bool musicBlocked = false;
        try {
            playbackDesktop.editLiveInterface(
                "Unsafe tempo", [&](auto &state) { live::put(live::require(state, "items", id), "tempo", 100.); });
        } catch (const std::exception &) {
            musicBlocked = true;
        }
        liveCheck(musicBlocked && playbackDesktop.project()->time.tempos.front().bpm == 90 &&
                      static_cast<double>(
                          live::find(playbackDesktop.liveDocument->interfaceState, "items", id)["tempo"]) == 90,
                  "Playing tempo changes are rejected without mutating show or Core");
        playbackDesktop.action(32);
        render();
        playbackDesktop.app.poll();
        playbackDesktop.selectLiveItem(second);
        liveCheck(!playbackDesktop.livePlaybackReady() && playbackDesktop.project()->clips.empty(),
                  "Changing to an empty item clears previous audio");
        playbackTimeline->refresh();
        liveCheck(playbackTimeline->playheadBounds().isEmpty(), "Unbound item does not show a fake transport playhead");
        for (auto *child : playbackTimeline->getChildren())
            if (auto *scroll = dynamic_cast<juce::Viewport *>(child))
                liveCheck(scroll->getViewPositionX() > 0,
                          "Selecting next item reveals its start instead of retaining previous scroll");

        auto *browserWorkspace = dynamic_cast<LiveWorkspace *>(liveComponent(playbackDesktop, "mr-live-workspace"));
        liveCheck(browserWorkspace != nullptr, "Browser workspace exists");
        browserWorkspace->showBrowser(true);
        livePump();
        auto *browserCard = liveComponent(playbackDesktop, "live-browser-" + id);
        liveCheck(browserCard != nullptr, "Browser item exists");
        const auto t = juce::Time::getCurrentTime();
        const juce::Point<float> p{8, 8};
        const auto click = [&](int mods) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys(mods), 1,
                                    0, 0, 0, 0, browserCard, browserCard, t, p, t, 1, false);
        };
        const auto beforeInspectionItem = playbackDesktop.liveDocument->interfaceState["currentItem"].toString();
        const auto beforeInspectionEntry = playbackDesktop.liveCurrentEntry;
        const auto beforeInspectionFocus = playbackDesktop.liveTimelineFocusRevision;
        const auto beforeInspectionProject = playbackDesktop.project();
        const auto beforeInspectionSample = playbackDesktop.app.engine()->state().sample;
        const auto beforeInspectionShow = playbackDesktop.liveDocument->signature();
        browserCard->mouseDown(click(juce::ModifierKeys::leftButtonModifier));
        browserCard->mouseUp(click(0));
        liveCheck(playbackDesktop.liveBrowserItem == id &&
                      playbackDesktop.liveDocument->interfaceState["currentItem"].toString() == beforeInspectionItem &&
                      playbackDesktop.liveCurrentEntry == beforeInspectionEntry &&
                      playbackDesktop.liveTimelineFocusRevision == beforeInspectionFocus &&
                      playbackDesktop.project() == beforeInspectionProject &&
                      playbackDesktop.app.engine()->state().sample == beforeInspectionSample &&
                      playbackDesktop.liveDocument->signature() == beforeInspectionShow,
                  "Released-button Browser click inspects item without activating show or moving transport");
        auto *inspectedPlayback = dynamic_cast<LivePlaybackPanel *>(
            liveComponent(playbackDesktop, "live-playback-panel"));
        liveCheck(inspectedPlayback != nullptr, "Browser inspection displays Playback/Stems");
        inspectedPlayback->sync();
        auto *listenButton = dynamic_cast<juce::TextButton *>(
            liveComponent(*inspectedPlayback, "live-browser-audition"));
        liveCheck(inspectedPlayback->stemCount() > 0 && listenButton && listenButton->isEnabled(),
                  "Browser inspection exposes WAV and independent Listen control");
        playbackTimeline->refresh();
        livePump();
        browserCard = liveComponent(playbackDesktop, "live-browser-" + id);
        liveCheck(browserCard != nullptr, "Inspected Browser row survives refresh");
        for (auto *child : playbackTimeline->getChildren())
            if (auto *scroll = dynamic_cast<juce::Viewport *>(child))
                scroll->setViewPosition(1000, 0);
        browserCard->mouseDown(click(juce::ModifierKeys::leftButtonModifier));
        browserCard->mouseUp(click(0));
        playbackTimeline->refresh();
        liveCheck(playbackDesktop.liveBrowserItem == id &&
                      playbackDesktop.liveDocument->interfaceState["currentItem"].toString() == beforeInspectionItem &&
                      playbackDesktop.liveCurrentEntry == beforeInspectionEntry &&
                      playbackDesktop.liveTimelineFocusRevision == beforeInspectionFocus &&
                      playbackDesktop.project() == beforeInspectionProject &&
                      playbackDesktop.app.engine()->state().sample == beforeInspectionSample &&
                      playbackDesktop.liveDocument->signature() == beforeInspectionShow,
                  "Reclicking Browser item leaves show selection, Core graph and timeline focus unchanged");
        playbackDesktop.editLiveInterface("Library-only view",
                                          [](auto &state) { live::activeEntries(state) = juce::Array<juce::var>(); });
        playbackTimeline->refresh();
        liveCheck(playbackTimeline->itemCount() == 0 &&
                      live::activeEntries(playbackDesktop.liveDocument->interfaceState).size() == 0,
                  "Browser item outside active setlist is absent from timeline");
        playbackDesktop.selectLiveItem(second);
        const auto badWave = folder.getChildFile("invalid.wav");
        badWave.replaceWithText("not a WAV");
        playbackDesktop.attachLivePlayback(second, badWave);
        waitPlayback();
        liveCheck(!playbackDesktop.livePlaybackReady() && playbackDesktop.livePlaybackError.isNotEmpty() &&
                      playbackDesktop.project()->clips.empty(),
                  "Decode failure disables Playback and cannot retain old song audio");
        playbackDesktop.attachLivePlayback(second, waveFile);
        playbackDesktop.selectLiveItem(id);
        waitPlayback();
        liveCheck(playbackDesktop.livePlaybackReady() && playbackDesktop.livePlaybackItem == id,
                  "Rapid item switch cannot publish a stale import");
    }
    {
        // Opposite-phase PCM proves shared-sample alignment and independent physical routing.
        const auto positive = folder.getChildFile("live-multi-tone.wav"),
                   negative = folder.getChildFile("live-inverted.wav");
        for (const auto &target : {positive, negative}) {
            liveCheck(folder.getChildFile("live-tone.wav").copyFileTo(target), "Prepare synthetic stem header");
            std::fstream wave(std::filesystem::path(target.getFullPathName().toWideCharPointer()),
                              std::ios::in | std::ios::out | std::ios::binary);
            wave.seekp(44);
            for (int frame = 0; frame < 48000; ++frame) {
                const int value = (4096 + (frame * 137) % 4096) * (target == positive ? 1 : -1);
                const auto bits = static_cast<unsigned short>(value);
                for (int channel = 0; channel < 2; ++channel) {
                    wave.put(static_cast<char>(bits & 255));
                    wave.put(static_cast<char>((bits >> 8) & 255));
                }
            }
        }
        // #31 / 0.8.13-fix1: manually added Playback is a real import target.
        // Root promotion must not discard the independent lane or old show media.
        {
            Desktop direct(true,false,true);
            direct.importLiveShow(fixture);
            // The imported fixture already has a Backing Playback lane.
            // Adding a *second* Backing silently changes neither the default
            // root channel nor the user's selected target; use the actual root.
            const auto mainChannel=live::playbackContainer(direct.liveDocument->interfaceState);
            liveCheck(live::find(direct.liveDocument->interfaceState,"channels",mainChannel)["type"].toString()=="Playback",
                      "Independent Playback fixture has an existing primary channel");
            juce::String secondChannel;
            // Reproduce a second Backing created by an older build: it has
            // neither source nor playbackIndependent metadata. This was the
            // missing case in the previous smoke (which pre-marked the lane).
            direct.editLiveInterface("Create legacy empty Playback lane",[&](auto &state) {
                secondChannel=live::addChannel(state,"Playback","Other Playback");
            });
            liveCheck(live::find(direct.liveDocument->interfaceState,"channels",secondChannel)
                          ["playbackIndependent"].isVoid(),
                      "Regression begins with a pre-existing unmarked Playback lane");
            auto* selectionTimeline=dynamic_cast<LiveTimeline*>(
                liveComponent(direct,"live-show-timeline"));
            liveCheck(selectionTimeline!=nullptr,"Playback Timeline exists for channel selection smoke");
            selectionTimeline->refresh();
            selectionTimeline->selectPlaybackChannel(secondChannel);
            liveCheck(direct.livePlaybackSelectedChannel==secondChannel,
                      "Selecting empty second Playback must not silently fall back to Backing");
            direct.attachLivePlayback(id,positive,{},secondChannel);
            liveCheck(static_cast<bool>(live::find(direct.liveDocument->interfaceState,"channels",secondChannel)
                                          ["playbackIndependent"]),
                      "First WAV binding promotes legacy empty Playback to an independent group");
            auto independent=live::playbackRows(direct.liveDocument->interfaceState,id);
            direct.liveBrowserItem.clear();
            auto* playbackPanel=dynamic_cast<LivePlaybackPanel*>(
                liveComponent(direct,"live-playback-panel"));
            liveCheck(playbackPanel!=nullptr,"Playback panel exists for channel selection smoke");
            selectionTimeline->refresh();
            selectionTimeline->selectPlaybackChannel(mainChannel);
            playbackPanel->sync();
            liveCheck(direct.livePlaybackSelectedChannel==mainChannel && playbackPanel->stemCount()==0 &&
                      live::playbackGroupRows(direct.liveDocument->interfaceState,id,mainChannel).empty(),
                      "Empty Backing displays no WAV from the other group");
            selectionTimeline->selectPlaybackChannel(secondChannel);
            playbackPanel->sync();
            liveCheck(direct.livePlaybackSelectedChannel==secondChannel && playbackPanel->stemCount()==1 &&
                      live::playbackGroupRows(direct.liveDocument->interfaceState,id,secondChannel)[0]["file"].toString()==positive.getFullPathName(),
                      "Second Backing displays its own WAV");
            liveCheck(independent.size()==1 &&
                      live::playbackChannelId(direct.liveDocument->interfaceState,independent[0])==secondChannel,
                      "Second Playback lane can receive first WAV without stealing the primary channel");
            direct.attachLivePlayback(id,negative,{},mainChannel);
            independent=live::playbackRows(direct.liveDocument->interfaceState,id);
            direct.livePlaybackSelectedChannel=mainChannel;
            playbackPanel->sync();
            liveCheck(playbackPanel->stemCount()==1 &&
                      live::playbackGroupRows(direct.liveDocument->interfaceState,id,mainChannel)[0]["file"].toString()==negative.getFullPathName(),
                      "First Backing displays only its own WAV");
            direct.livePlaybackSelectedChannel=secondChannel;
            playbackPanel->sync();
            liveCheck(playbackPanel->stemCount()==1,
                      "Second Backing retains only its own WAV after channel switch");
            liveCheck(independent.size()==2 &&
                      live::playbackChannelId(direct.liveDocument->interfaceState,independent[0])==mainChannel &&
                      live::playbackChannelId(direct.liveDocument->interfaceState,independent[1])==secondChannel &&
                      independent[1]["file"].toString()==positive.getFullPathName(),
                      "Loading default Playback promotes root and preserves already attached second lane");
            direct.attachLivePlayback(id,positive,{},secondChannel);
            independent=live::playbackRows(direct.liveDocument->interfaceState,id);
            liveCheck(independent.size()==2 &&
                      independent[0]["file"].toString()==negative.getFullPathName() &&
                      independent[1]["file"].toString()==positive.getFullPathName(),
                      "Replacing second Playback WAV never replaces the primary source");
            direct.addLivePlaybackStems(id,{negative},secondChannel);
            independent=live::playbackRows(direct.liveDocument->interfaceState,id);
            direct.livePlaybackSelectedChannel=secondChannel;
            playbackPanel->sync();
            liveCheck(playbackPanel->stemCount()==2 &&
                      live::playbackGroupRows(direct.liveDocument->interfaceState,id,secondChannel).size()==2,
                      "Second Backing displays its WAV and added stems");
            direct.livePlaybackSelectedChannel=mainChannel;
            playbackPanel->sync();
            liveCheck(playbackPanel->stemCount()==1 &&
                      live::playbackGroupRows(direct.liveDocument->interfaceState,id,mainChannel).size()==1,
                      "First Backing does not inherit second channel stems");
            liveCheck(independent.size()==3 &&
                      live::find(direct.liveDocument->interfaceState,"channels",
                                 independent[2]["id"].toString())["playbackParent"].toString()==secondChannel,
                      "Add Stems allocates child stems under the selected Playback channel");
            const auto lanes=live::playbackLanes(direct.liveDocument->interfaceState);
            const auto secondLane=std::find_if(lanes.begin(),lanes.end(),
                [&](const auto &lane){return lane.channel==secondChannel && !lane.child;});
            liveCheck(secondLane!=lanes.end(),"Independent Playback remains visible as a main Timeline lane");
            const auto source=live::playbackStem(direct.liveDocument->interfaceState,id,secondChannel);
            direct.setLiveChannelMix(mainChannel,0.,0.,true,false);
            liveCheck(!live::playbackMix(direct.liveDocument->interfaceState,id,source).mute,
                      "Muting primary Playback does not mute an independent Playback channel");
            direct.undoLiveInterface();
            direct.undoLiveInterface(); // Undo channel mute and stem addition.
            liveCheck(live::playbackRows(direct.liveDocument->interfaceState,id).size()==2,
                      "Undo removes only added stems, retaining both independent WAV channels");
            direct.undoLiveInterface(true);
            liveCheck(live::playbackRows(direct.liveDocument->interfaceState,id).size()==3,
                      "Redo restores selected Playback stem assignments");
            // #279: Old item-wide levels are the audible fallback for both
            // groups, until a specific parent receives its own override.
            direct.editLiveInterface("Legacy Playback group level", [&](auto& state) {
                live::put(live::require(state,"items",id),"playbackGroupGain",-3.);
            });
            const auto groupGainFor=[&](const juce::String& channel) {
                const auto& show=direct.liveDocument->interfaceState;
                return live::itemPlaybackGain(show,id,channel);
            };
            const auto audioGainFor=[&](const juce::String& channel) {
                const auto& show=direct.liveDocument->interfaceState;
                for(const auto& row:live::playbackRows(show,id))
                    if(live::playbackChannelId(show,row)==channel)
                        return live::playbackMix(show,id,row).gain;
                throw std::runtime_error("Missing independent Playback test stem");
            };
            const auto childChannel=live::playbackRows(direct.liveDocument->interfaceState,id)[2]["id"].toString();
            const auto mainBaseline=audioGainFor(mainChannel);
            const auto secondBaseline=audioGainFor(secondChannel);
            const auto childBaseline=audioGainFor(childChannel);
            liveCheck(groupGainFor(mainChannel)==-3. && groupGainFor(secondChannel)==-3.,
                      "#279 legacy item level remains the fallback for both independent groups");
            const auto beforeGroupEdit=direct.liveDocument->signature();
            direct.setLiveItemPlaybackGainFor(id,-9.,mainChannel);
            liveCheck(groupGainFor(mainChannel)==-9. && groupGainFor(secondChannel)==-3. &&
                      std::abs(audioGainFor(mainChannel)-mainBaseline*std::pow(10.,-6./20.))<.00001 &&
                      std::abs(audioGainFor(secondChannel)-secondBaseline)<.00001 &&
                      std::abs(audioGainFor(childChannel)-childBaseline)<.00001,
                      "#279 first group's item gain changes only its own Core mix");
            direct.undoLiveInterface();
            liveCheck(direct.liveDocument->signature()==beforeGroupEdit &&
                      groupGainFor(mainChannel)==-3.,
                      "#279 group Undo removes the optional override without changing legacy data");
            direct.undoLiveInterface(true);
            direct.setLiveItemPlaybackGainFor(id,-12.,secondChannel);
            liveCheck(groupGainFor(mainChannel)==-9. && groupGainFor(secondChannel)==-12. &&
                      std::abs(audioGainFor(mainChannel)-mainBaseline*std::pow(10.,-6./20.))<.00001 &&
                      std::abs(audioGainFor(secondChannel)-secondBaseline*std::pow(10.,-9./20.))<.00001 &&
                      std::abs(audioGainFor(childChannel)-childBaseline*std::pow(10.,-9./20.))<.00001,
                      "#279 second group level includes its first source and child, not first Backing");
            auto* panelGroupGain=dynamic_cast<juce::Slider*>(liveComponent(*playbackPanel,"live-item-playback-gain"));
            liveCheck(panelGroupGain!=nullptr,"#279 Playback panel has a real group fader");
            direct.livePlaybackSelectedChannel=secondChannel;
            playbackPanel->sync();
            liveCheck(panelGroupGain->getValue()==-12.,"#279 panel reads selected second group level");
            direct.livePlaybackSelectedChannel=mainChannel;
            playbackPanel->sync();
            liveCheck(panelGroupGain->getValue()==-9.,"#279 panel restores selected first group level");
            const auto independentShow=folder.getChildFile("independent-playback.mrlive");
            direct.liveDocument->write(independentShow);
            const auto restored=LiveDocument::read(independentShow);
            const auto restoredRows=live::playbackRows(restored.interfaceState,id);
            liveCheck(restoredRows.size()==3 &&
                      live::playbackChannelId(restored.interfaceState,restoredRows[1])==secondChannel &&
                      live::find(restored.interfaceState,"channels",restoredRows[2]["id"].toString())
                        ["playbackParent"].toString()==secondChannel,
                      "Save/Reopen keeps manual Playback channels, sources and stem-group ownership");
            liveCheck(live::itemPlaybackGain(restored.interfaceState,id,mainChannel)==-9. &&
                      live::itemPlaybackGain(restored.interfaceState,id,secondChannel)==-12.,
                      "#279 Save/Reopen preserves separate group overrides and legacy fallback");
        }
        Desktop multi(true, false, true);
        multi.importLiveShow(fixture);
        multi.selectLiveItem(id);
        multi.addLivePlaybackStems(id, {positive, negative});
        const auto waitMulti = [&] {
            const auto until = juce::Time::getMillisecondCounter() + 5000;
            while (multi.livePlaybackLoading && juce::Time::getMillisecondCounter() < until) {
                multi.app.poll();
                multi.syncLivePlayback();
                juce::Thread::sleep(1);
            }
        };
        waitMulti();
        liveCheck(multi.livePlaybackReady() && multi.project()->tracks.size() == 2 &&
                      multi.project()->clips.size() == 2 && multi.project()->clips[0].start == 0 &&
                      multi.project()->clips[1].start == 0,
                  "Batch stem import publishes parallel Core clips at the same sample");
        const auto rows = live::playbackRows(multi.liveDocument->interfaceState, id);
        const auto stemKey = rows[1]["id"].toString();
        liveCheck(live::find(multi.liveDocument->interfaceState, "channels", stemKey)["type"].toString() == "Playback",
                  "Additional stem uses the shared show channel layout");
        LiveMixer aggregateMixer(multi); aggregateMixer.setSize(800,300); aggregateMixer.sync();
        liveCheck(liveComponent(aggregateMixer,"live-mixer-gain-"+live::playbackContainer(multi.liveDocument->interfaceState)) &&
                      !liveComponent(aggregateMixer,"live-mixer-gain-"+stemKey),
                  "Mixer exposes aggregate Playback without separate stem strips");
        {
            // #279: exercise the native controls, not just model setters.
            const auto root=live::primaryPlaybackId(multi.liveDocument->interfaceState);
            const bool wasExpanded=live::playbackExpanded(multi.liveDocument->interfaceState);
            multi.setLivePlaybackStemsExpanded(true);
            LiveTimeline levelTimeline(multi);
            levelTimeline.setSize(1400,1600);
            levelTimeline.refresh();
            auto* parentGain=dynamic_cast<juce::Slider*>(liveComponent(levelTimeline,"live-channel-gain"));
            auto* firstGain=dynamic_cast<juce::Slider*>(liveComponent(levelTimeline,"live-timeline-lane-gain-"+root));
            auto* otherGain=dynamic_cast<juce::Slider*>(liveComponent(levelTimeline,"live-timeline-lane-gain-"+stemKey));
            auto* firstMute=dynamic_cast<juce::TextButton*>(liveComponent(levelTimeline,"live-timeline-lane-mute-"+root));
            liveCheck(parentGain && firstGain && otherGain && firstMute &&
                      parentGain->getParentComponent()->isVisible() &&
                      firstGain->getParentComponent()->isVisible() &&
                      otherGain->getParentComponent()->isVisible() &&
                      parentGain->getParentComponent()->getY()<firstGain->getParentComponent()->getY(),
                      "#279 item group fader is on the parent row, separate from both source controls");
            const auto groupBefore=parentGain->getValue();
            const auto firstBefore=firstGain->getValue();
            const auto otherBefore=otherGain->getValue();
            const auto channelBefore=live::find(multi.liveDocument->interfaceState,"channels",root);
            const double mixerBefore=static_cast<double>(channelBefore["gain"]);
            const double mixerTarget=mixerBefore==-6.?-9.:-6.;
            const bool muteBefore=static_cast<bool>(channelBefore["mute"]);
            const bool soloBefore=static_cast<bool>(channelBefore["solo"]);
            multi.setLiveChannelMix(root,mixerTarget,live::channelPan(channelBefore),muteBefore,soloBefore);
            levelTimeline.refresh();
            liveCheck(parentGain->getValue()==groupBefore && firstGain->getValue()==firstBefore &&
                      otherGain->getValue()==otherBefore,
                      "#279 moving the show Mixer fader does not move the item or first stem faders");
            multi.undoLiveInterface();levelTimeline.refresh();
            const double groupTarget=groupBefore==-11.?-10.:-11.;
            parentGain->setValue(groupTarget,juce::sendNotificationSync);
            liveCheck(live::itemPlaybackGain(multi.liveDocument->interfaceState,id,root)==groupTarget &&
                      static_cast<double>(live::find(multi.liveDocument->interfaceState,"channels",root)["gain"])==mixerBefore &&
                      static_cast<double>(live::playback(multi.liveDocument->interfaceState,id)["gain"])==firstBefore &&
                      static_cast<double>(live::playbackStem(multi.liveDocument->interfaceState,id,stemKey)["gain"])==otherBefore,
                      "#279 Timeline parent fader writes only the selected item's group level");
            multi.undoLiveInterface();levelTimeline.refresh();
            const double firstTarget=firstBefore==-7.?-8.:-7.;
            firstGain->setValue(firstTarget,juce::sendNotificationSync);
            liveCheck(static_cast<double>(live::playback(multi.liveDocument->interfaceState,id)["gain"])==firstTarget &&
                      static_cast<double>(live::playbackStem(multi.liveDocument->interfaceState,id,stemKey)["gain"])==otherBefore &&
                      live::itemPlaybackGain(multi.liveDocument->interfaceState,id,root)==groupBefore &&
                      static_cast<double>(live::find(multi.liveDocument->interfaceState,"channels",root)["gain"])==mixerBefore,
                      "#279 first Timeline stem fader changes only its source, never the Mixer");
            multi.undoLiveInterface();levelTimeline.refresh();
            const double otherTarget=otherBefore==-8.?-9.:-8.;
            otherGain->setValue(otherTarget,juce::sendNotificationSync);
            liveCheck(static_cast<double>(live::playbackStem(multi.liveDocument->interfaceState,id,stemKey)["gain"])==otherTarget &&
                      static_cast<double>(live::playback(multi.liveDocument->interfaceState,id)["gain"])==firstBefore,
                      "#279 another Timeline stem writes only its own item source");
            multi.undoLiveInterface();levelTimeline.refresh();
            const bool firstMuteBefore=firstMute->getToggleState();
            firstMute->setToggleState(!firstMuteBefore,juce::dontSendNotification);
            firstMute->onClick();
            liveCheck(static_cast<bool>(live::playback(multi.liveDocument->interfaceState,id)["mute"])==!firstMuteBefore &&
                      static_cast<bool>(live::find(multi.liveDocument->interfaceState,"channels",root)["mute"])==muteBefore,
                      "#279 first Timeline stem Mute is not group Mute");
            multi.undoLiveInterface();levelTimeline.refresh();
            multi.setLivePlaybackStemsExpanded(false);
            levelTimeline.refresh();
            liveCheck(parentGain->getParentComponent()->isVisible() &&
                      !firstGain->getParentComponent()->isVisible() &&
                      !otherGain->getParentComponent()->isVisible(),
                      "#279 folding keeps group control visible and hides both stem controls");
            multi.setLivePlaybackStemsExpanded(wasExpanded);
            multi.syncLivePlayback();
        }
        multi.app.connect(std::make_unique<LivePlaybackTestDevice>(4), {0, 48000, 128, {0, 1}, {0, 1, 2, 3}, 1});
        std::array<float, 512> audio{};
        const auto renderMulti = [&] {
            for (int i = 0; i < 4; ++i)
                multi.app.engine()->process(nullptr, audio.data(), 128);
        };
        multi.app.play();
        renderMulti();
        liveCheck(std::all_of(audio.begin(), audio.end(), [](float value) { return std::abs(value) < .0001f; }),
                  "Opposite-phase stems cancel sample-locked through shared Core mixer");
        const auto aggregateChannel=live::playbackContainer(multi.liveDocument->interfaceState);
        multi.setLiveChannelMix(aggregateChannel,-6.,0.,false,false);renderMulti();
        liveCheck(std::abs(multi.project()->tracks[0].mix.gain-multi.project()->tracks[1].mix.gain)<.00001f &&
                      std::abs(audio[400])<.0001f,"Playback channel fader changes all musical stems while preserving their balance");
        multi.undoLiveInterface();multi.syncLivePlayback();renderMulti();
        multi.livePlaybackStem = stemKey;
        multi.setLivePlaybackMix(0., true, false);
        renderMulti();
        liveCheck(audio[400] > .03f && audio[401] > .03f, "Muting one stem leaves the other audible");
        multi.undoLiveInterface();
        multi.syncLivePlayback();
        renderMulti();
        liveCheck(std::abs(audio[400]) < .0001f, "Show Undo restores both synchronized stems");
        multi.app.seek(1234);
        renderMulti();
        liveCheck(std::all_of(audio.begin(), audio.end(), [](float value) { return std::abs(value) < .0001f; }) &&
                      multi.app.engine()->state().sample == 1746,
                  "Shared seek moves every stem to the same sample");
        multi.setLivePlaybackMix(0., false, true);
        renderMulti();
        liveCheck(audio[400] < -.03f, "Stem Solo excludes the other shared Core channel");
        multi.app.stop();
        renderMulti();
        multi.setLivePlaybackMix(0., false, false);
        multi.livePlaybackStem.clear();
        multi.setLivePlaybackOutputs({0, 1});
        multi.livePlaybackStem = stemKey;
        multi.setLivePlaybackOutputs({2, 3});
        multi.app.play();
        renderMulti();
        liveCheck(audio[400] > .03f && audio[401] > .03f && audio[402] < -.03f && audio[403] < -.03f,
                  "Physical output pairs carry separate stems without leaking to Master");
        // #31 P5 / 0.8.12-fix3: Live fader gestures must affect actual PCM
        // while the transport runs, but never alter the saved show or project
        // until the single release/commit action.
        // The fixture WAV has a position-dependent ramp/saw envelope. Compare
        // stable 128-frame RMS, not one PCM sample from different transport times.
        // A full 128-frame window covers >4 saw periods (bounded drift <5%).
        const auto outputRms=[&](std::size_t output) {
            double square=0.;
            for(std::size_t frame=0;frame<128;++frame) {
                const double sample=audio[frame*4+output];
                square+=sample*sample;
            }
            return std::sqrt(square/128.);
        };
        const auto beforeFaderShow=multi.liveDocument->signature();
        const double beforeMusic=outputRms(0),beforeStem=outputRms(2);
        const auto nearBaseline=[&](double value,double baseline) {
            return baseline>.03 && std::abs(value-baseline)<baseline*.08;
        };
        const auto beforeCoreMusic=multi.project()->tracks[0].mix.gain;
        multi.previewLiveItemPlaybackGain(id,-18.);
        renderMulti();
        liveCheck(outputRms(0)<beforeMusic*.2 &&
                  outputRms(2)<beforeStem*.2 &&
                  multi.liveDocument->signature()==beforeFaderShow &&
                  multi.project()->tracks[0].mix.gain==beforeCoreMusic,
                  "#31 P5 Item Playback fader applies audible PCM preview during Play without persistent changes");
        multi.app.cancel_mix_preview();renderMulti();
        liveCheck(nearBaseline(outputRms(0),beforeMusic) &&
                  nearBaseline(outputRms(2),beforeStem),
                  "#31 P5 Cancelling Item Playback preview restores the original live levels");
        multi.previewLivePlaybackStemMix(id,stemKey,-18.,false,false);
        renderMulti();
        liveCheck(nearBaseline(outputRms(0),beforeMusic) &&
                  outputRms(2)<beforeStem*.2 &&
                  multi.liveDocument->signature()==beforeFaderShow,
                  "#31 P5 Stem fader changes only its own routed audio during Play");
        multi.app.cancel_mix_preview();renderMulti();
        liveCheck(nearBaseline(outputRms(2),beforeStem),
                  "#31 P5 Cancelling stem preview restores unchanged PCM");
        multi.setLivePlaybackStemMix(id,stemKey,-6.,false,false);
        renderMulti();
        liveCheck(outputRms(2)<beforeStem*.55 &&
                  multi.liveDocument->signature()!=beforeFaderShow,
                  "#31 P5 Stem mouse-release commit updates Core and persistent show once");
        multi.undoLiveInterface();multi.syncLivePlayback();renderMulti();
        liveCheck(nearBaseline(outputRms(2),beforeStem) &&
                  multi.liveDocument->signature()==beforeFaderShow,
                  "#31 P5 Stem Undo restores saved level and Core PCM during Play");
        multi.setLiveItemPlaybackGainFor(id,-6.);
        renderMulti();
        liveCheck(outputRms(0)<beforeMusic*.55,
                  "#31 P5 Item Playback gain commit updates actual audio while running");
        multi.undoLiveInterface();multi.syncLivePlayback();renderMulti();
        liveCheck(nearBaseline(outputRms(0),beforeMusic) &&
                  multi.liveDocument->signature()==beforeFaderShow,
                  "#31 P5 Item Playback Undo restores running audio and show state");
        const auto beforeRoute = multi.liveDocument->signature();
        bool routeBlocked = false;
        try {
            multi.setLivePlaybackOutputs({0});
        } catch (const std::exception &) {
            routeBlocked = true;
        }
        liveCheck(routeBlocked && multi.liveDocument->signature() == beforeRoute,
                  "Playing routing changes preserve show atomically");
        multi.app.stop();
        renderMulti();
        routeBlocked = false;
        try {
            multi.setLivePlaybackOutputs({9});
        } catch (const std::exception &) {
            routeBlocked = true;
        }
        liveCheck(routeBlocked && multi.liveDocument->signature() == beforeRoute,
                  "Inactive output is rejected before state publication");
        multi.setLiveCue(true);
        auto liveClickSettings = live::liveClick(multi.liveDocument->interfaceState);
        multi.setLiveAudio(-6.020599913, liveClickSettings);
        multi.app.play();
        renderMulti();
        liveCheck(std::abs(audio[400] + audio[402] * .5f) < .0001f && audio[400] > .01f,
                  "Global Playback gain affects direct music outputs but leaves Cue at its own level");
        const double cueDuringPlay=outputRms(2),musicDuringPlay=outputRms(0);
        const auto cuePreviewSignature=multi.liveDocument->signature();
        multi.previewLiveItemPlaybackGain(id,-18.);
        renderMulti();
        liveCheck(outputRms(0)<musicDuringPlay*.2 &&
                  nearBaseline(outputRms(2),cueDuringPlay) &&
                  multi.liveDocument->signature()==cuePreviewSignature,
                  "#31 P5 Group preview while playing attenuates music but not independent Cue");
        multi.app.cancel_mix_preview();renderMulti();
        multi.undoLiveInterface();
        multi.syncLivePlayback();
        renderMulti();
        liveCheck(std::abs(audio[400] + audio[402]) < .0001f,
                  "Show Undo restores global Playback gain without changing Cue");
        const auto clickStopPosition=multi.app.engine()->state().sample;
        multi.app.stop();
        renderMulti();
        liveCheck(multi.app.engine()->state().sample==clickStopPosition,
                  "Stop holds the current position when Back to start is disabled");
        liveClickSettings.playback = true;
        liveClickSettings.output_left = 2;
        liveClickSettings.output_right = 3;
        multi.setLiveAudio(-6.020599913, liveClickSettings);
        multi.livePlaybackStem.clear();
        multi.setLivePlaybackMix(0., true, false);
        multi.livePlaybackStem = stemKey;
        multi.setLivePlaybackMix(0., true, false);
        // Route testing needs a known beat, independently of the Stop preference.
        multi.app.seek(0);
        multi.app.play();
        renderMulti();
        float clickPeak = 0.f;
        for (std::size_t frame = 0; frame < 128; ++frame) {
            liveCheck(std::abs(audio[frame * 4]) < .0001f && std::abs(audio[frame * 4 + 1]) < .0001f &&
                          audio[frame * 4 + 2] == audio[frame * 4 + 3],
                      "Routed Click stays out of Master and follows the same stereo pair");
            clickPeak = (std::max)(clickPeak, std::abs(audio[frame * 4 + 2]));
        }
        liveCheck(clickPeak > .001f, "Shared Core metronome reaches the dedicated Live Click outputs");
        auto reroutedClick = liveClickSettings;
        reroutedClick.output_left = 0;
        reroutedClick.output_right = 1;
        const auto beforeClickRoute = multi.liveDocument->signature();
        bool clickRouteBlocked = false;
        try {
            multi.setLiveAudio(0., reroutedClick);
        } catch (const std::exception &) {
            clickRouteBlocked = true;
        }
        liveCheck(clickRouteBlocked && multi.liveDocument->signature() == beforeClickRoute,
                  "Click route changes during Playback fail before show mutation");
        multi.app.stop();
        renderMulti();
        reroutedClick.output_left = 9;
        clickRouteBlocked = false;
        try {
            multi.setLiveAudio(0., reroutedClick);
        } catch (const std::exception &) {
            clickRouteBlocked = true;
        }
        liveCheck(clickRouteBlocked && multi.liveDocument->signature() == beforeClickRoute,
                  "Unavailable Click route is rejected before show publication");
        liveClickSettings.playback = false;
        // Keep Click on Master for the existing offline two-output reload fixture below.
        liveClickSettings.output_left = liveClickSettings.output_right = -1;
        multi.setLiveAudio(-6.020599913, liveClickSettings);
        multi.livePlaybackStem.clear();
        multi.setLivePlaybackMix(0., false, false);
        multi.livePlaybackStem = stemKey;
        multi.setLivePlaybackMix(0., false, false);
        multi.setLivePlaybackTrim(.02, .08);
        liveCheck(multi.project()->clips[0].length == 48000 && multi.project()->clips[1].source_offset == 960 &&
                      multi.project()->clips[1].length == 2880,
                  "Stem trim edits only its own source window");
        // Item group, stem and persistent channel levels remain independent.
        const auto musicChannel = live::playbackChannelId(multi.liveDocument->interfaceState, rows[0]);
        multi.setLiveChannelMix(musicChannel, -3., .25, false, false);
        multi.setLiveItemPlaybackGain(-6.);
        const auto expectedGain = std::pow(10., (-6.020599913 - 6. - 3.) / 20.);
        liveCheck(std::abs(multi.project()->tracks[0].mix.gain - expectedGain) < .00001 &&
                      std::abs(multi.project()->tracks[0].mix.pan - .25f) < .00001f,
                  "Core receives stem + item group + persistent channel gain and pan");
        liveCheck(std::abs(multi.project()->tracks[1].mix.gain - 1.f) < .00001f,
                  "Cue remains independent of item Playback group gain");
        multi.editLiveInterface("Another item Playback level", [&](auto &state) {
            live::put(live::require(state, "items", second), "playbackGroupGain", -12.);
        });
        liveCheck(live::itemPlaybackGain(multi.liveDocument->interfaceState, second) == -12. &&
                      live::itemPlaybackGain(multi.liveDocument->interfaceState, id) == -6., "Each item stores its own aggregate Playback level");
        multi.setLivePlaybackStemsExpanded(true);
        const auto foldStructure=multi.liveUiRevision;
        const auto foldRevision=multi.livePlaybackFoldRevision;
        multi.setLivePlaybackStemsExpanded(false);
        liveCheck(multi.liveUiRevision==foldStructure &&
                  multi.livePlaybackFoldRevision==foldRevision+1 &&
                  !live::playbackExpanded(multi.liveDocument->interfaceState),
                  "#31 extra Playback disclosure never clones or rebuilds structural show layout");
        multi.syncLivePlayback();
        liveCheck(multi.project()->clips.size() == 2 && std::abs(multi.project()->tracks[0].mix.gain - expectedGain) < .00001,
                  "Folding stems preserves Core clips and mix");
        multi.undoLiveInterface();
        liveCheck(live::playbackExpanded(multi.liveDocument->interfaceState) &&
                  multi.liveUiRevision==foldStructure,
                  "#31 extra Playback fold Undo restores expanded state without structural revision");
        multi.undoLiveInterface(true);
        liveCheck(!live::playbackExpanded(multi.liveDocument->interfaceState),
                  "#31 extra Playback fold Redo restores closed state");
        multi.setLivePlaybackStemsExpanded(true);
        // Preview uses existing Core publication without modifying show/history.
        const auto beforePreview = multi.liveDocument->signature();
        const live::PlaybackMixOverride previewMix{musicChannel,-9.,-.5,false,false};
        auto legacyState=multi.liveDocument->interfaceState.clone();
        auto& legacyChannel=live::require(legacyState,"channels",musicChannel);
        live::put(legacyChannel,"gain",-9.);
        live::put(legacyChannel,"pan",-50.);
        live::put(legacyChannel,"mute",false);
        live::put(legacyChannel,"solo",false);
        for(const auto& playbackRow:live::playbackRows(multi.liveDocument->interfaceState,id)) {
            const auto previous=live::playbackMix(legacyState,id,playbackRow);
            const auto optimized=live::playbackMix(multi.liveDocument->interfaceState,id,playbackRow,&previewMix);
            liveCheck(std::abs(previous.gain-optimized.gain)<.000001f &&
                      std::abs(previous.pan-optimized.pan)<.000001f &&
                      previous.mute==optimized.mute && previous.solo==optimized.solo,
                      "#31 extra Playback preview matches legacy mix math without a show clone");
        }
        multi.previewLiveChannelMix(musicChannel, -9., -.5, false, false);
        liveCheck(multi.liveDocument->signature() == beforePreview, "Mixer preview leaves persistent values unchanged");
        multi.app.cancel_mix_preview();
        const auto show = folder.getChildFile("stems.mrlive");
        multi.saveFile(show);
        liveCheck(!multi.liveDirty,"Saved Playback show is clean before fold-only gesture");
        const auto savedStructure=multi.liveUiRevision;
        const auto savedFoldRevision=multi.livePlaybackFoldRevision;
        multi.setLivePlaybackStemsExpanded(false);
        liveCheck(multi.liveDirty && multi.liveUiRevision==savedStructure &&
                  multi.livePlaybackFoldRevision==savedFoldRevision+1,
                  "#31 extra Playback fold dirties only presentation state");
        multi.undoLiveInterface();
        liveCheck(!multi.liveDirty && multi.liveUiRevision==savedStructure &&
                  live::playbackExpanded(multi.liveDocument->interfaceState),
                  "#31 extra Playback fold Undo returns to clean saved state with no VST3 scan");
        const auto stemSaved = LiveDocument::read(show);
        const auto savedRows = live::playbackRows(stemSaved.interfaceState, id);
        liveCheck(savedRows.size() == 2 &&
                      live::itemPlaybackGain(stemSaved.interfaceState, id) == -6. &&
                      live::itemPlaybackGain(stemSaved.interfaceState, second) == -12. &&
                      static_cast<double>(live::find(stemSaved.interfaceState, "channels", musicChannel)["gain"]) == -3. &&
                      savedRows[1]["file"].toString() == negative.getFullPathName() &&
                      static_cast<bool>(savedRows[1]["cue"]) &&
                      std::abs(live::playbackGain(stemSaved.interfaceState) + 6.020599913) < .000001 &&
                      live::playbackOutputs(savedRows[1]) == std::vector<int>({2, 3}),
                  "All stem paths, trims and routes survive mrlive round-trip");
        const auto relocated = folder.getChildFile("stems-save-as").getChildFile("show.mrlive");
        stemSaved.write(relocated);
        const auto moved = LiveDocument::read(relocated);
        liveCheck(live::playbackRows(moved.interfaceState, id)[1]["file"].toString() == negative.getFullPathName(),
                  "Save as rebases additional stem references");
        multi.removeLivePlaybackStem();
        waitMulti();
        liveCheck(multi.livePlaybackReady() && multi.project()->clips.size() == 1,
                  "Removing a stem reloads the remaining batch safely");
        multi.undoLiveInterface();
        multi.syncLivePlayback();
        waitMulti();
        liveCheck(multi.livePlaybackReady() && multi.app.active_outputs() == std::vector<int>({0, 1, 2, 3}),
                  "Stem reload and Undo preserve the same active physical output selection");
        // Explicit device change removes outputs 3/4; saved routing must still fail closed.
        multi.app.disconnect();
        multi.app.new_project();
        multi.app.connect(std::make_unique<LivePlaybackTestDevice>(), {0, 48000, 128, {}, {0, 1}, 1});
        multi.syncLivePlayback();
        waitMulti();
        liveCheck(!multi.livePlaybackReady() && multi.livePlaybackError.isNotEmpty(),
                  "Unavailable saved physical route blocks Playback rather than leaking to Master");
        multi.livePlaybackStem = stemKey;
        multi.setLivePlaybackOutputs({});
        liveCheck(multi.livePlaybackReady(), "Unavailable route can be repaired to Master without discarding media");
        multi.refresh();
        livePump(); // The sidebar synchronizes on its UI timer.
        auto *playbackSidebar = dynamic_cast<LivePlaybackPanel *>(liveComponent(multi, "live-playback-panel"));
        liveCheck(playbackSidebar && playbackSidebar->stemCount() == 2, "Playback sidebar shows all real stems simultaneously");
        auto *firstLevel = dynamic_cast<juce::Slider *>(liveComponent(*playbackSidebar, "live-stem-level-" + id + ":primary"));
        liveCheck(firstLevel != nullptr, "Each stem has its own compact horizontal fader");
        const auto selectedStem = multi.livePlaybackStem;
        firstLevel->setValue(-4., juce::sendNotificationSync);
        liveCheck(static_cast<double>(live::playback(multi.liveDocument->interfaceState, id)["gain"]) == -4. &&
                      multi.livePlaybackStem == selectedStem, "Sidebar fader edits its own stem without changing selection");
        multi.undoLiveInterface(); multi.syncLivePlayback();
        const auto sharedEngine = multi.app.engine();
        multi.attachLivePlayback(second, positive);
        const auto activeBeforePreload = multi.app.services().projects;
        const auto savedBeforePreload = multi.liveDocument->signature();
        multi.app.play();
        renderMulti();
        const auto preloadDeadline = juce::Time::getMillisecondCounter() + 5000;
        while (!multi.liveNextStatus.contains("audio ready") && juce::Time::getMillisecondCounter() < preloadDeadline) {
            multi.app.poll();
            multi.syncLivePlayback();
            renderMulti();
            juce::Thread::sleep(1);
        }
        liveCheck(multi.liveNextItem == second && multi.liveNextStatus.contains("audio ready") &&
                      multi.app.services().projects == activeBeforePreload &&
                      multi.liveDocument->signature() == savedBeforePreload &&
                      multi.app.engine()->state().playback == mrs::PlaybackState::playing,
                  "Next-item preload follows setlist order without publishing a project or editing the show");
        multi.stepLiveItem(1);
        liveCheck(multi.liveDocument->interfaceState["currentItem"].toString() == second &&
                      !multi.livePlaybackLoading && multi.livePlaybackReady() && multi.project()->clips.size() == 1 &&
                      multi.app.engine() == sharedEngine && multi.app.engine()->state().sample == 0,
                  "A ready next item switches synchronously through the same Core without reimport");
        liveCheck(std::abs(multi.project()->tracks[0].mix.gain - std::pow(10., (-6.020599913 - 12. - 3.) / 20.)) < .00001,
                  "Switching item restores its group gain while keeping the channel fader");
        multi.stepLiveItem(-1);
        liveCheck(std::abs(multi.project()->tracks[0].mix.gain - expectedGain) < .00001,
                  "Returning to previous item restores its independent Playback group");
        liveCheck(multi.livePlaybackReady() && multi.project()->clips.size() == 2 &&
                      multi.liveDocument->interfaceState["currentItem"].toString() == id,
                  "Warm previous-item selection restores its stems/trim/routes");
        const auto beforeAutomatic=multi.liveDocument->interfaceState.clone();
        multi.editLiveInterface("Automatic boundary fixture",[&](auto& state){
            live::put(live::map(live::map(live::performance(state),"arrangement"),id),"length",1.);
            live::setPerformanceMode(state,id,id,mrs::PerformanceMode::normal);
            live::setPerformanceMode(state,second,second,mrs::PerformanceMode::stop);
        });multi.syncLivePlayback();multi.app.play();renderMulti();multi.app.poll();multi.syncLivePlayback();
        const auto superseded=multi.liveAutoToken;
        const auto unchangedCurrent=multi.project();const auto playingState=multi.liveDocument->interfaceState;
        bool blockedMode=false;try{multi.setLivePerformanceMode(id,id,mrs::PerformanceMode::loop);}catch(const std::exception&){blockedMode=true;}
        liveCheck(blockedMode&&multi.liveAutoToken==superseded&&live::sameShowValue(playingState,multi.liveDocument->interfaceState),
                  "Active mode rejection preserves the prepared next graph during Play");
        multi.setLivePerformanceMode(second,second,mrs::PerformanceMode::loop);
        liveCheck(!multi.liveAutoToken&&multi.project()==unchangedCurrent&&multi.app.engine()->state().playback==mrs::PlaybackState::playing,
                  "Future Item mode edit cancels only its stale staged graph while current Playback continues");
        multi.setLivePerformanceMode(second,second,mrs::PerformanceMode::stop);multi.syncLivePreload();
        const auto automaticToken=multi.liveAutoToken;const auto automaticEntry=multi.liveAutoEntry;
        liveCheck(automaticToken!=0,"Next native graph is staged before the current item end");
        for(int block=0;block<2000&&multi.app.engine()->performance_status().token!=automaticToken;++block)
            multi.app.engine()->process(nullptr,audio.data(),128);
        blockedMode=false;try{multi.setLivePerformanceMode(second,second,mrs::PerformanceMode::loop);}catch(const std::exception&){blockedMode=true;}
        liveCheck(blockedMode&&live::itemPerformanceMode(multi.liveDocument->interfaceState,second)==mrs::PerformanceMode::stop,
                  "Mode edit cannot rewrite an already adopted transition before UI acknowledgement");
        multi.app.poll();multi.syncLivePlayback();
        liveCheck(multi.liveDocument->interfaceState["currentItem"].toString()==second&&multi.liveCurrentEntry==automaticEntry&&
                  multi.livePlaybackItem==second&&multi.livePlaybackReady()&&multi.app.engine()==sharedEngine&&
                  multi.app.engine()->state().playback==mrs::PlaybackState::playing,
                  "Native UI follows the Core boundary and entry identity without manual activation");
        liveCheck(!multi.songDirty(),"Automatic runtime projection does not trigger a Studio song-save guard");
        multi.app.stop();renderMulti();multi.stepLiveItem(-1);
        multi.editLiveInterface("Advance and wait fixture",[&](auto& state){live::setPerformanceMode(state,id,id,mrs::PerformanceMode::stop);});
        multi.syncLivePlayback();const auto waitingToken=multi.liveAutoToken;
        multi.app.play();
        for(int block=0;block<2000&&multi.app.engine()->performance_status().token!=waitingToken;++block)
            multi.app.engine()->process(nullptr,audio.data(),128);
        multi.app.poll();multi.syncLivePlayback();
        liveCheck(waitingToken&&multi.liveDocument->interfaceState["currentItem"].toString()==second&&
                  multi.app.engine()->state().sample==0&&multi.app.engine()->state().playback==mrs::PlaybackState::stopped,
                  "Item play-to-end advances the native playhead to its successor and waits for Play");
        multi.stepLiveItem(-1);multi.applyLiveInterface(beforeAutomatic);multi.syncLivePlayback();
        const auto third = multi.liveDocument->interfaceState["items"][2]["id"].toString();
        const auto broken = folder.getChildFile("preload-invalid.wav");
        broken.replaceWithText("invalid WAV");
        multi.attachLivePlayback(third, broken);
        const auto beforeFailedSwitch = multi.app.services().projects;
        multi.app.play();
        renderMulti();
        multi.selectLiveItem(third);
        waitMulti();
        liveCheck(multi.liveDocument->interfaceState["currentItem"].toString() == id &&
                      multi.app.services().projects == beforeFailedSwitch &&
                      multi.app.engine()->state().playback == mrs::PlaybackState::playing &&
                      multi.livePlaybackReady() && multi.livePreloadError.isNotEmpty(),
                  "Failed cold selection keeps the current item/audio and reports its preparation error");
        multi.editLiveInterface("Inactive trim before relink",[&](auto& state){auto row=live::playback(state,third);live::put(row,"trimStart",.01);live::put(row,"trimEnd",.08);});
        const auto beforeRepair=multi.liveDocument->interfaceState.clone();
        const auto repairProject=multi.app.services().projects;const auto repairToken=multi.app.playback_token();
        {
            LivePreflightPanel inspection(multi);
            const auto deadline=juce::Time::getMillisecondCounter()+5000;
            while(inspection.busy()&&juce::Time::getMillisecondCounter()<deadline){inspection.pollInspection();juce::Thread::sleep(1);}
            liveCheck(!inspection.busy()&&inspection.sourceCount()>=2&&multi.app.services().projects==repairProject,
                      "Show source inspection checks inactive media without replacing the active Core project");
        }
        const auto pollRepairs=[&]{const auto deadline=juce::Time::getMillisecondCounter()+5000;
            while(std::any_of(multi.livePreflightJobs.begin(),multi.livePreflightJobs.end(),[](const auto& job){return static_cast<bool>(job->completion);})&&juce::Time::getMillisecondCounter()<deadline){
                multi.pollLivePreflightJobs();renderMulti();juce::Thread::sleep(1);}
        };
        queueLiveRelink(multi,third,{},broken);pollRepairs();
        liveCheck(live::canonical(multi.liveDocument->interfaceState)==live::canonical(beforeRepair),
                  "Corrupt replacement is rejected before show bindings/history are changed");
        queueLiveRelink(multi,third,{},positive);pollRepairs();
        liveCheck(live::playback(multi.liveDocument->interfaceState,third)["file"].toString()==positive.getFullPathName()&&
                  multi.app.services().projects==repairProject&&multi.app.playback_token()==repairToken&&
                  multi.app.engine()->state().playback==mrs::PlaybackState::playing&&
                  static_cast<double>(live::playback(multi.liveDocument->interfaceState,third)["trimStart"])==.01&&
                  static_cast<double>(live::playback(multi.liveDocument->interfaceState,third)["trimEnd"])==.08,
                  "Inactive source relink preserves the active item, shared engine and running playback");
        multi.editLiveInterface("Unavailable inactive output fixture",[&](auto& state){auto row=live::playback(state,third);live::put(row,"outputs",juce::Array<juce::var>{99});});
        multi.repairLivePlaybackOutputs(third,{});
        liveCheck(live::playbackOutputs(live::playback(multi.liveDocument->interfaceState,third)).empty()&&multi.app.services().projects==repairProject,
                  "Inactive output can be explicitly repaired to Master without switching items");
        multi.undoLiveInterface();multi.syncLivePlayback();
        liveCheck(live::playbackOutputs(live::playback(multi.liveDocument->interfaceState,third))==std::vector<int>{99},
                  "Output repair remains a show Undo action");
        multi.applyLiveInterface(beforeRepair);multi.syncLivePlayback();
        multi.editLiveInterface("Repeat item entry", [&](auto &state) {
            auto repeated = live::object();
            live::put(repeated, "id", "repeat-alpha");
            live::put(repeated, "itemId", id);
            live::activeEntries(state).getArray()->insert(4, repeated);
        });
        multi.selectLiveItem(id);
        multi.stepLiveItem(1);
        multi.stepLiveItem(1);
        liveCheck(multi.liveCurrentEntry == "repeat-alpha" &&
                      multi.liveDocument->interfaceState["currentItem"].toString() == id &&
                      live::neighborItem(multi.liveDocument->interfaceState, 1, multi.liveCurrentEntry) == third,
                  "Repeated item references advance by entry identity rather than returning to the first occurrence");
        multi.stepLiveItem(-1);
        liveCheck(multi.liveDocument->interfaceState["currentItem"].toString() == second,
                  "Previous item across a repeated reference follows the actual setlist order");
    }
    {
        Desktop clickOnly(true, false, true);
        clickOnly.importLiveShow(fixture);
        clickOnly.selectLiveItem(id);
        clickOnly.app.connect(std::make_unique<LivePlaybackTestDevice>(4), {0, 48000, 128, {}, {1, 3}, 1});
        mrs::audio::ClickSettings clickOnlySettings;
        clickOnlySettings.playback = true;
        clickOnlySettings.output_left = 3;
        clickOnly.setLiveAudio(0., clickOnlySettings);
        liveCheck(clickOnly.liveTransportReady() && !clickOnly.livePlaybackReady(),
                  "Click-only item can run the shared Transport without a WAV");
        clickOnly.action(30);
        std::array<float, 256> clickOnlyAudio{};
        clickOnly.app.engine()->process(nullptr, clickOnlyAudio.data(), 128);
        float mappedPeak = 0.f;
        for (std::size_t frame = 0; frame < 128; ++frame) {
            liveCheck(clickOnlyAudio[frame * 2] == 0.f,
                      "Physical Click output does not leak into another stream channel");
            mappedPeak = (std::max)(mappedPeak, std::abs(clickOnlyAudio[frame * 2 + 1]));
        }
        liveCheck(mappedPeak > .001f, "Physical output 4 maps to stream channel 2 with nonconsecutive active outputs");
        clickOnly.app.stop();
        clickOnly.app.engine()->process(nullptr, clickOnlyAudio.data(), 128);
        const auto clickShow = folder.getChildFile("click.mrlive");
        clickOnly.saveFile(clickShow);
        const auto reopenedClick = LiveDocument::read(clickShow);
        liveCheck(live::liveClick(reopenedClick.interfaceState) == clickOnlySettings,
                  "Click enabled/accent/level/physical route survive mrlive round-trip");
        // A show requesting a missing Click output must not silently fall back to Master.
        clickOnly.app.disconnect();
        clickOnly.app.set_click_settings({});
        clickOnly.app.connect(std::make_unique<LivePlaybackTestDevice>(), {0, 48000, 128, {}, {0, 1}, 1});
        clickOnly.syncLivePlayback();
        liveCheck(!clickOnly.liveTransportReady() && clickOnly.livePlaybackError.isNotEmpty() &&
                      !clickOnly.app.click_settings().playback,
                  "Unavailable saved Click route stops Playback and disables the click fail-closed");
        clickOnlySettings.output_left = -1;
        clickOnly.setLiveAudio(0., clickOnlySettings);
        liveCheck(clickOnly.liveTransportReady(), "Missing Click output can be explicitly repaired to Master");
        LiveAudioPanel audioSettings(clickOnly);
        liveCheck(liveComponent(audioSettings, "live-audio-output") != nullptr,
                  "Live context exposes Click route settings through the native controls");
        {
            Desktop clipHost(true,false,true);clipHost.importLiveShow(fixture);
            clipHost.app.connect(std::make_unique<LivePlaybackTestDevice>(),{0,48000,128,{0,1},{0,1},1});clipHost.selectLiveItem(id);
            clipHost.editLiveInterface("Clip edit fixture",[&](auto& state){
                live::put(live::require(state,"items",id),"tempo",240.);
                live::setItemView(state,id,"scale",128.);live::setItemView(state,id,"lead",2.);live::setItemView(state,id,"length",8.);
                auto opaque=live::object();live::put(opaque,"state",juce::String::repeatedString("R",2*1024*1024));live::put(state,"auditOpaque",opaque);
            });
            std::vector<juce::String> inputChannels;
            for(const auto& row:*clipHost.liveDocument->interfaceState["channels"].getArray())
                if(row["type"].toString()=="Player"||row["type"].toString()=="Audio")inputChannels.push_back(row["id"].toString());
            liveCheck(inputChannels.size()>=2,"Clip editing fixture has two distinct live input channels");
            clipHost.configureLiveInput(inputChannels[0],0,false,{});clipHost.configureLiveInput(inputChannels[1],1,false,{});
            clipHost.attachLivePlayback(id,folder.getChildFile("live-tone.wav"));
            const auto readyUntil=juce::Time::getMillisecondCounter()+5000;
            while(juce::Time::getMillisecondCounter()<readyUntil){
                clipHost.app.poll();clipHost.syncLivePlayback();clipHost.refresh();
                if(clipHost.livePlaybackReady() && clipHost.app.clip_waveform(clipHost.app.playback_sources()[0]))break;
                juce::Thread::sleep(1);
            }
            liveCheck(clipHost.livePlaybackReady(),"Clip authoring has the prepared shared source");
            liveCheck(clipHost.liveChannelTracks.size()==2&&clipHost.project()->tracks.size()==3,
                      "Native region editing uses WAV plus two persistent Live inputs");
            clipHost.setLiveItemNotes(id,live::find(clipHost.liveDocument->interfaceState,"items",id)["notes"].toString()+" Clip edit budget");
            const auto structure=clipHost.liveUiRevision,fullMeasures=clipHost.liveFullSizeMeasures;
            const auto opaque=clipHost.liveDocument->interfaceState["auditOpaque"],channels=clipHost.liveDocument->interfaceState["channels"];
            auto* clipTimeline=dynamic_cast<LiveTimeline*>(liveComponent(clipHost,"live-show-timeline"));
            liveCheck(clipTimeline!=nullptr,"Clip authoring timeline exists");clipTimeline->refresh();
            auto* clipBody=liveComponent(*clipTimeline,"live-timeline-items");
            const auto clipBounds=clipTimeline->itemBounds(id);
            const auto channel=live::playbackContainer(clipHost.liveDocument->interfaceState);
            const float clipOrigin=static_cast<float>(clipBounds.getX()+1+256);
            const float clipY=static_cast<float>(clipTimeline->playbackStemLaneBounds(channel).getY()+20);
            const auto mouse=[&](float x){const auto now=juce::Time::getCurrentTime();const juce::Point<float> point{x,clipY};return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,juce::ModifierKeys::leftButtonModifier,1,0,0,0,0,clipBody,clipBody,now,point,now,1,false);};
            clipTimeline->setClipScissors(true);clipBody->mouseDown(mouse(clipOrigin+64.f));clipBody->mouseUp(mouse(clipOrigin+64.f));clipTimeline->refresh();
            liveCheck(clipHost.project()->clips.size()==2 && clipHost.project()->clips[1].source_offset==24000 && clipTimeline->clipScissors(),
                      "Native Scissors splits actual Core regions and stays selected");
            liveCheck(clipHost.liveUiRevision==structure&&clipHost.liveFullSizeMeasures==fullMeasures&&
                      clipHost.liveDocument->interfaceState["auditOpaque"].getDynamicObject()==opaque.getDynamicObject()&&
                      clipHost.liveDocument->interfaceState["channels"].getArray()==channels.getArray(),
                      "Native split retains opaque/channel state and warm byte budget without a full UI refresh");
            clipTimeline->setClipScissors(false);
            clipBody->mouseDown(mouse(clipOrigin+96.f));clipBody->mouseDrag(mouse(clipOrigin+160.f));
            clipTimeline->refresh();
            liveCheck(clipHost.project()->clips[1].start==24000,"Clip drag remains UI preview until release");
            clipBody->mouseUp(mouse(clipOrigin+160.f));clipTimeline->refresh();
            liveCheck(clipHost.project()->clips[1].start==48000 && clipHost.project()->clips[1].source_offset==24000,
                      "Native Pointer moves cut region without source slip");
            clipHost.undoLiveInterface();clipHost.syncLivePlayback();clipTimeline->refresh();
            liveCheck(clipHost.project()->clips[1].start==24000,"One show Undo reverses the whole region drag");
            clipBody->mouseDown(mouse(clipOrigin+128.f));clipBody->mouseDrag(mouse(clipOrigin+96.f));clipTimeline->refresh();
            clipBody->mouseUp(mouse(clipOrigin+96.f));clipTimeline->refresh();
            liveCheck(clipHost.project()->clips[1].length==12000&&clipHost.project()->clips[1].source_offset==24000,
                      "Native right-edge trim persists after refresh instead of restoring its old duration");
            clipHost.undoLiveInterface();clipHost.syncLivePlayback();clipTimeline->refresh();
            liveCheck(clipHost.project()->clips[1].length==24000,"Trim Undo restores the exact source range");
            clipHost.undoLiveInterface(true);clipHost.syncLivePlayback();clipTimeline->refresh();
            const auto regionRows=live::playbackRegions(clipHost.liveDocument->interfaceState,id,live::playback(clipHost.liveDocument->interfaceState,id));
            LiveClipEditor properties(clipHost,id,{},regionRows[1]["id"].toString(),regionRows,1.);
            auto* lengthField=dynamic_cast<juce::TextEditor*>(liveComponent(properties,"live-clip-length"));
            liveCheck(lengthField!=nullptr,"Native region properties expose the actual Length field");
            lengthField->setText("0.375",false);lengthField->onReturnKey();
            liveCheck(clipHost.project()->clips[1].length==18000,"Properties commit changes the real Core region with Live inputs active");
            const auto clipShow=folder.getChildFile("clip-edits.mrlive");clipHost.saveFile(clipShow);
            const auto savedClips=LiveDocument::read(clipShow);
            liveCheck(live::playbackRegions(savedClips.interfaceState,id,live::playback(savedClips.interfaceState,id)).size()==2,
                      "Native split arrangement survives mrlive Save/Open");
            liveCheck(static_cast<double>(live::playbackRegions(savedClips.interfaceState,id,live::playback(savedClips.interfaceState,id))[1]["length"])==.375,
                      "The trimmed region duration survives Save/Open");
            clipHost.invalidateLivePlayback(id);lengthField->setText("0.25",false);lengthField->onReturnKey();
            const auto* propertyError=dynamic_cast<juce::Label*>(liveComponent(properties,"live-clip-error"));
            liveCheck(propertyError&&propertyError->getText().contains("source changed")&&clipHost.project()->clips[1].length==18000,
                      "Same-path source reload invalidates old properties without applying stale geometry");
            // Exercise the public edit/Undo path after the existing region
            // gesture tests; the move carries every split region and its ID.
            juce::String destinationLane;
            clipHost.editLiveInterface("Create empty stem lane",[&](auto& model){
                destinationLane=live::addChannel(model,"Playback","Relocated stem");
                live::put(live::require(model,"channels",destinationLane),"playbackParent",live::primaryPlaybackId(model));
                auto sourceBinding=live::playback(model,id);
                live::put(sourceBinding,"exportedStemId","clip-move-source");
            });
            clipHost.setLivePlaybackStemsExpanded(true);
            const auto moveReadyUntil=juce::Time::getMillisecondCounter()+5000;
            while(juce::Time::getMillisecondCounter()<moveReadyUntil){
                clipHost.app.poll();clipHost.syncLivePlayback();clipHost.refresh();
                if(clipHost.livePlaybackReady()&&clipHost.app.clip_waveform(clipHost.app.playback_sources()[0]))break;
                juce::Thread::sleep(1);
            }
            liveCheck(clipHost.livePlaybackReady(),"#437 stem move source ready");
            const auto beforeLaneMove=clipHost.liveDocument->interfaceState.clone();
            const auto beforeLaneRegions=live::playbackRegions(beforeLaneMove,id,live::playback(beforeLaneMove,id));
            auto* moveTimeline=dynamic_cast<LiveTimeline*>(liveComponent(clipHost,"live-show-timeline"));
            liveCheck(moveTimeline!=nullptr,"#437 expanded stem timeline");
            moveTimeline->refresh();
            auto* moveBody=liveComponent(*moveTimeline,"live-timeline-items");
            liveCheck(moveBody!=nullptr,"#437 stem drop surface");
            const auto fromLaneBounds=moveTimeline->playbackStemLaneBounds(channel);
            const auto toLaneBounds=moveTimeline->playbackStemLaneBounds(destinationLane);
            liveCheck(!fromLaneBounds.isEmpty()&&!toLaneBounds.isEmpty(),"#437 visible source and empty target lanes");
            const juce::Point<float> startMove{clipOrigin+32.f,static_cast<float>(fromLaneBounds.getY()+20)};
            const juce::Point<float> endMove{startMove.x,static_cast<float>(toLaneBounds.getY()+20)};
            const auto moveMouse=[&](juce::Point<float> point,bool dragged){
                const auto eventTime=juce::Time::getCurrentTime();
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),point,
                    juce::ModifierKeys::leftButtonModifier,1,0,0,0,0,moveBody,moveBody,eventTime,startMove,eventTime,1,dragged);
            };
            moveBody->mouseDown(moveMouse(startMove,false));
            moveBody->mouseDrag(moveMouse(endMove,true));
            liveCheck(live::playbackChannelId(clipHost.liveDocument->interfaceState,live::playback(clipHost.liveDocument->interfaceState,id))==channel,
                      "#437 vertical drag is preview only");
            moveBody->mouseUp(moveMouse(endMove,true));
            liveCheck(live::playbackChannelId(clipHost.liveDocument->interfaceState,live::playback(clipHost.liveDocument->interfaceState,id))==destinationLane&&
                      live::sameShowValue(live::playbackRegions(clipHost.liveDocument->interfaceState,id,live::playback(clipHost.liveDocument->interfaceState,id)),beforeLaneRegions),
                      "#437 public move preserves all split regions");
            clipHost.undoLiveInterface();
            liveCheck(live::playbackChannelId(clipHost.liveDocument->interfaceState,live::playback(clipHost.liveDocument->interfaceState,id))==channel,
                      "#437 Undo restores original source lane");
            clipHost.undoLiveInterface(true);
            liveCheck(live::playbackChannelId(clipHost.liveDocument->interfaceState,live::playback(clipHost.liveDocument->interfaceState,id))==destinationLane,
                      "#437 Redo restores new source lane");
            clipHost.saveFile(clipShow);
            const auto savedLaneMove=LiveDocument::read(clipShow);
            liveCheck(live::playbackChannelId(savedLaneMove.interfaceState,live::playback(savedLaneMove.interfaceState,id))==destinationLane&&
                      live::playback(savedLaneMove.interfaceState,id)["exportedStemId"].toString()=="clip-move-source"&&
                      live::sameShowValue(live::playbackRegions(savedLaneMove.interfaceState,id,live::playback(savedLaneMove.interfaceState,id)),beforeLaneRegions),
                      "#437 stem assignment and regions survive Save/Reopen");
        }
        LiveWaveformCache displayCache;
        const auto source = folder.getChildFile("live-tone.wav").getFullPathName();
        const auto waitWave = [&] {
            const auto until = juce::Time::getMillisecondCounter() + 5000;
            while (juce::Time::getMillisecondCounter() < until) {
                displayCache.sync({source});
                const auto *entry = displayCache.find(source);
                if (entry && entry->wave)
                    return true;
                juce::Thread::sleep(5);
            }
            return false;
        };
        liveCheck(waitWave(), "Display-only cache prepares actual WAV peaks without activating an item");
        const auto *cached = displayCache.find(source);
        liveCheck(cached && cached->rate == 48000 && cached->wave->frames() == 48000,
                  "Inactive waveform retains original sample rate and duration");
        displayCache.sync({});
        liveCheck(displayCache.find(source) && displayCache.find(source)->wave,
                  "Waveform survives item deactivation / leaving the visible timeline");
    }
    desktop.home.reset();
    liveCheck(folder.deleteRecursively(), "Native interface fixture cleanup");
}
} // namespace ui
