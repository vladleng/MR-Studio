#include "Desktop.h"
#include "LivePluginCatalog.h"
#include "LiveLayout.h"
#include "LiveMusicalState.h"
#include "LiveTimelineEditState.h"
#include "LiveClipProjection.h"
#include "LivePerformanceEdit.h"
#include "LiveClipEdit.h"
#include "LiveMedia.h"
#include "LiveLaunch.h"
#include <vector>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace ui::live {
// Keep Windows SDK macros out of shared UI headers.
juce::String expandLiveLinkTarget(juce::String value) {
#if JUCE_WINDOWS
    if(value.containsChar('%')){
        const auto required=ExpandEnvironmentStringsW(value.toWideCharPointer(),nullptr,0);
        if(required>0&&required<=32768){
            std::vector<wchar_t> expanded(required);
            const auto written=ExpandEnvironmentStringsW(value.toWideCharPointer(),expanded.data(),required);
            if(written>0&&written<=required)value=juce::String(expanded.data());
        }
    }
#endif
    return value;
}
} // namespace ui::live

namespace {
// B1: switch-phase timings for the local diagnostic journal. UI thread only.
double livePhaseMs(juce::uint32 start) {
    if (start == 0) return 0.;
    return static_cast<double>(juce::Time::getMillisecondCounter() - start);
}
void livePhaseEvent(const char* phase, const juce::String& item, double ms,
                    const std::string& detail = {}) {
    std::string line = std::string("live_switch_phase ") + phase + " item=" + item.toStdString() +
                       " ms=" + std::to_string(ms);
    if (!detail.empty()) line += " " + detail;
    mrs::diagnostics::event(line);
}
}

namespace ui {
namespace {
mrs::desktop::Application::PlaybackLayout performanceLayout(const juce::var& state,const juce::String& id,std::uint32_t rate,std::uint64_t token){
    const auto projection=live::musicalProjection(live::musicalVersion(state,id));
    mrs::desktop::Application::PlaybackLayout layout;
    layout.time=projection.time;layout.chords=projection.chords;layout.sections=projection.sections;
    layout.stems=live::playbackStemLayouts(state,id,rate);layout.click=live::liveClick(state);
    layout.extend_to_audio=state["performance"]["arrangement"][juce::Identifier(id)]["length"].isVoid();
    const auto& musicalMeter=projection.time.meters.front();
    layout.musical_end=mrs::Timeline(projection.time,rate).to_samples(static_cast<mrs::Tick>(std::llround(
        live::authoredMusicalEndBars(state,id)*4.*mrs::ppq*musicalMeter.numerator/musicalMeter.denominator)));
    // Preserve all authored sections until Core knows the actual audio extent.
    double preparingAudio=0.;
    if(layout.extend_to_audio&&!live::playbackRows(state,id).empty()){
        preparingAudio=live::performanceEndBars(state,id,0.);
        const auto& meter=projection.time.meters.front();
        const double ticksPerBar=4.*mrs::ppq*meter.numerator/meter.denominator;
        for(const auto& section:projection.sections)preparingAudio=(std::max)(preparingAudio,static_cast<double>(section.end)/ticksPerBar);
    }
    layout.performance=live::preparePerformancePlan(state,id,projection.time,projection.sections,rate,preparingAudio);
    layout.token=token;return layout;
}
void validateMusicalEdit(Desktop &owner, const juce::var &copy) {
    if (owner.liveDocument->projects.empty()) {
        const auto prior = owner.liveDocument->interfaceState["currentItem"].toString();
        const auto id = live::find(copy, "items", prior).isObject() ? prior : juce::String();
        const auto music = live::musicalVersion(copy, id);
        if (live::canonical(music) !=
            live::canonical(live::musicalVersion(owner.liveDocument->interfaceState,
                                                 owner.liveDocument->interfaceState["currentItem"].toString()))) {
            if (owner.app.recording() || owner.app.engine()->state().playback != mrs::PlaybackState::stopped ||
                owner.app.engine()->state().loop)
                throw std::runtime_error("Stop Playback and turn off section loop before changing musical data");
            const auto projection = live::musicalProjection(music);
            auto candidate = *owner.project();
            mrs::SetMusicalData{projection.time, projection.chords, projection.sections, {}}.apply(candidate);
            candidate.validate();
        }
    }
}
// Preflight before committing show history, including Undo/Redo. Core owns the source extent.
void validatePlaybackEdit(Desktop &owner, const juce::var &copy) {
    live::validatePlayback(copy);
    if(owner.liveAutoToken){
        const auto target=owner.liveAutoItem;
        const auto graphKey=[&](const juce::var& value){return live::playbackMediaKey(value,target)+live::playbackMixKey(value,target)+
            live::playbackRegionsKey(value,target)+live::canonical(live::musicalVersion(value,target))+live::performanceKey(value,target)+
            live::canonical(live::liveAudio(value));};
        const auto nextEntry=live::nextPerformanceEntry(copy,owner.liveCurrentEntry)["id"].toString();
        if(graphKey(copy)!=graphKey(owner.liveDocument->interfaceState)||nextEntry!=owner.liveAutoEntry){
            // Withdraw before committing show edits, so an already prepared
            // successor can never become audible with superseded bindings.
            if(!owner.app.cancel_staged_playback()||owner.app.playback_token()==owner.liveAutoToken)
                throw std::runtime_error("Item transition in progress; retry the edit after it completes");
            owner.liveAutoKey.clear();owner.liveAutoToken=0;
        }
    }
    const auto current=owner.liveDocument->interfaceState["currentItem"].toString();
    if(live::performanceKey(copy,current)!=live::performanceKey(owner.liveDocument->interfaceState,current)&&
       (owner.app.recording()||owner.app.engine()->state().playback==mrs::PlaybackState::playing))
        throw std::runtime_error("Pause or stop before changing active performance modes");
    const auto oldClick = live::liveClick(owner.liveDocument->interfaceState), newClick = live::liveClick(copy);
    if (newClick != oldClick) {
        if (owner.app.recording())
            throw std::runtime_error("Stop recording before changing Click");
        if (newClick.output_left != oldClick.output_left || newClick.output_right != oldClick.output_right) {
            if (owner.app.engine()->state().playback == mrs::PlaybackState::playing)
                throw std::runtime_error("Pause or stop before routing Click");
            const auto enabled = owner.app.active_outputs();
            for (int output : {newClick.output_left, newClick.output_right})
                if (output >= 0 && std::find(enabled.begin(), enabled.end(), output) == enabled.end())
                    throw std::runtime_error("Enable the Click output in Audio settings first");
        }
    }
    if (!owner.livePlaybackReady())
        return;
    const auto id = owner.liveDocument->interfaceState["currentItem"].toString();
    const auto before = live::playbackRows(owner.liveDocument->interfaceState, id);
    const auto after = live::playbackRows(copy, id);
    if (live::playbackMediaKey(owner.liveDocument->interfaceState, id) != live::playbackMediaKey(copy, id))
        return;
    const auto project = owner.project();
    const auto active = owner.app.active_outputs();
    for (std::size_t i = 0; i < after.size(); ++i) {
        const bool trimChanged =
            before[i]["trimStart"] != after[i]["trimStart"] || before[i]["trimEnd"] != after[i]["trimEnd"];
        const bool routeChanged = live::playbackOutputs(before[i]) != live::playbackOutputs(after[i]);
        const bool regionsChanged=live::canonical(live::playbackRegions(owner.liveDocument->interfaceState,id,before[i])) !=
            live::canonical(live::playbackRegions(copy,id,after[i])) ||
            live::playbackSecondsPerBar(owner.liveDocument->interfaceState,id)!=live::playbackSecondsPerBar(copy,id);
        if (!trimChanged && !routeChanged && !regionsChanged)
            continue;
        if (owner.app.recording() || owner.app.engine()->state().playback == mrs::PlaybackState::playing)
            throw std::runtime_error("Pause or stop Playback before trimming or routing audio");
        const auto frames = owner.app.source_frames(owner.app.playback_sources()[i].id);
        const auto start =
            static_cast<mrs::Sample>(std::llround(static_cast<double>(after[i]["trimStart"]) * project->sample_rate));
        const auto end = after[i]["trimEnd"].isVoid()
                             ? frames
                             : static_cast<mrs::Sample>(
                                   std::llround(static_cast<double>(after[i]["trimEnd"]) * project->sample_rate));
        if (start < 0 || end <= start || end > frames)
            throw std::runtime_error("Trim must stay inside the original WAV source");
        const auto settings=live::playbackStemLayout(copy,id,after[i],project->sample_rate);
        if(settings.regions)for(const auto& region:*settings.regions)
            if(!mrs::audio::playback_region_length(region.offset,region.length,frames,region.legacy_silent_tail))
                throw std::runtime_error("Region must stay inside the original WAV source");
        for (const auto channel : live::playbackOutputs(after[i]))
            if (std::find(active.begin(), active.end(), channel) == active.end())
                throw std::runtime_error("Enable the physical output in Audio settings first");
    }
    if(live::playbackRegionsKey(owner.liveDocument->interfaceState,id)!=live::playbackRegionsKey(copy,id))
        owner.app.validate_playback_regions(live::playbackStemLayouts(copy,id,project->sample_rate));
}
// #31 P3: Audio/Instrument and Playback M/S must not clone or validate the
// entire show (including VST3 component state) for four scalar mix values.
// The action retains precisely the channel values needed for Undo/Redo.
struct LiveMixValues {
    double gain{},pan{};
    bool mute{},solo{};
};
LiveMixValues liveMixValues(const juce::var& row) {
    return {static_cast<double>(row["gain"]),live::channelPan(row),
            static_cast<bool>(row["mute"]),static_cast<bool>(row["solo"])};
}
bool sameLiveMix(const LiveMixValues& a,const LiveMixValues& b) noexcept {
    return a.gain==b.gain&&a.pan==b.pan&&a.mute==b.mute&&a.solo==b.solo;
}
class LiveChannelMixEdit final : public juce::UndoableAction {
 public:
    LiveChannelMixEdit(Desktop& desktop,juce::String channel,LiveMixValues oldMix,LiveMixValues newMix)
        : owner(&desktop),id(std::move(channel)),before(oldMix),after(newMix),generation(desktop.liveDocumentGeneration){}
    bool perform() override {return apply(after);}
    bool undo() override {return apply(before);}
    int getSizeInUnits() override {return 128;}
 private:
    bool apply(const LiveMixValues& values) {
        if(!owner||!owner->liveDocument||generation!=owner->liveDocumentGeneration)return false;
        auto channel=live::find(owner->liveDocument->interfaceState,"channels",id);
        if(!channel.isObject())return false;
        mrs::Track::Mix mix;
        mix.gain=static_cast<float>(std::pow(10.,values.gain/20.));
        mix.pan=static_cast<float>(values.pan);
        mix.mute=values.mute;mix.solo=values.solo;
        mix.validate();
        const auto target=owner->liveInputTrack(id);
        if(target)owner->app.set_track_mix(*target,mix);
        auto& editable=live::require(owner->liveDocument->interfaceState,"channels",id);
        live::put(editable,"gain",values.gain);
        live::put(editable,"pan",values.pan*100.);
        live::put(editable,"mute",values.mute);
        live::put(editable,"solo",values.solo);
        // Track a clean baseline for *mix-only* edits. All unrelated show
        // changes advance liveUiRevision and invalidate the fast comparison.
        // This keeps repeated M/S toggles and their Undo instantaneous.
        if(!owner->liveDirty && owner->liveSavedSnapshot)
            owner->liveMixCleanBaseRevision=owner->liveUiRevision;
        if(owner->liveSavedSnapshot && owner->liveMixCleanBaseRevision &&
           *owner->liveMixCleanBaseRevision==owner->liveUiRevision) {
            bool hasMixDiff=false;
            if(const auto* channels=owner->liveDocument->interfaceState["channels"].getArray())
                for(const auto& item:*channels) {
                    const auto saved=live::find(owner->liveSavedSnapshot->interfaceState,
                                                "channels",item["id"].toString());
                    if(!saved.isObject() || !sameLiveMix(liveMixValues(item),liveMixValues(saved))) {
                        hasMixDiff=true;break;
                    }
                }
            owner->liveDirty=hasMixDiff;
        } else if(owner->liveSavedSnapshot) {
            const auto saved=live::find(owner->liveSavedSnapshot->interfaceState,"channels",id);
            if(saved.isObject()&&sameLiveMix(liveMixValues(saved),values))
                owner->updateLiveDirty();
            else owner->liveDirty=true;
        } else owner->liveDirty=true;
        ++owner->liveChannelMixRevision;
        if(!target)owner->syncLivePlayback(); // Playback group/stems need Core mix projection.
        return true;
    }
    juce::Component::SafePointer<Desktop> owner;
    juce::String id;
    LiveMixValues before,after;
    std::uint64_t generation{};
};
class LiveSubPatchParametersEdit final:public juce::UndoableAction {
public:
    LiveSubPatchParametersEdit(Desktop& host,juce::String id,Desktop::LoadedLivePatch oldLoaded,
        Desktop::LoadedLivePatch newLoaded,std::vector<mrs::NativeInsert> oldValues,
        std::vector<mrs::NativeInsert> newValues,std::vector<live::ValuePatch> edits)
        :owner(&host),channel(std::move(id)),beforeLoaded(std::move(oldLoaded)),afterLoaded(std::move(newLoaded)),
         before(std::move(oldValues)),after(std::move(newValues)),patches(std::move(edits)),generation(host.liveDocumentGeneration){}
    bool perform()override{return apply(afterLoaded,after,true);}
    bool undo()override{return apply(beforeLoaded,before,false);}
    int getSizeInUnits()override{return 1024;}
private:
    bool apply(const Desktop::LoadedLivePatch& loaded,const std::vector<mrs::NativeInsert>& values,bool forward) {
        if(!owner||!owner->liveDocument||generation!=owner->liveDocumentGeneration)return false;
        owner->commitLiveSubPatchParameters(channel,loaded,values,patches,forward);return true;
    }
    juce::Component::SafePointer<Desktop> owner;
    juce::String channel;
    Desktop::LoadedLivePatch beforeLoaded,afterLoaded;
    std::vector<mrs::NativeInsert> before,after;
    std::vector<live::ValuePatch> patches;
    std::uint64_t generation{};
};
class LiveSubPatchEdit final : public juce::UndoableAction {
public:
    LiveSubPatchEdit(Desktop& desktop,juce::String channelId,Desktop::LoadedLivePatch oldLoaded,
                     Desktop::LoadedLivePatch newLoaded,juce::var oldState,juce::var newState,
                     std::vector<mrs::NativeInsert> oldChain,std::vector<mrs::NativeInsert> newChain)
        :owner(&desktop),channel(std::move(channelId)),beforeLoaded(std::move(oldLoaded)),
         afterLoaded(std::move(newLoaded)),before(std::move(oldState)),after(std::move(newState)),
         beforeChain(std::move(oldChain)),afterChain(std::move(newChain)),generation(desktop.liveDocumentGeneration){}
    bool perform() override{return apply(afterLoaded,after,afterChain);}
    bool undo() override{return apply(beforeLoaded,before,beforeChain);}
    int getSizeInUnits() override{return 1024;}
private:
    bool apply(const Desktop::LoadedLivePatch& loaded,const juce::var& state,
               const std::vector<mrs::NativeInsert>& chain) {
        if(!owner||!owner->liveDocument||owner->liveDocumentGeneration!=generation)return false;
        owner->commitLiveSubPatchState(channel,loaded,state,chain);return true;
    }
    juce::Component::SafePointer<Desktop> owner;
    juce::String channel;
    Desktop::LoadedLivePatch beforeLoaded,afterLoaded;
    juce::var before,after;
    std::vector<mrs::NativeInsert> beforeChain,afterChain;
    std::uint64_t generation{};
};
class LiveInterfaceEdit final : public juce::UndoableAction {
  public:
    LiveInterfaceEdit(Desktop &desktop, const juce::var &oldState, const juce::var &newState,bool authoritative=false)
        : owner(&desktop), before(oldState.clone()), after(newState.clone()),generation(desktop.liveDocumentGeneration),explicitParameters(authoritative) {}
    bool perform() override {
        if (!owner || !owner->liveDocument || generation!=owner->liveDocumentGeneration)
            return false;
        owner->applyLiveInterface(after,explicitParameters);
        return true;
    }
    bool undo() override {
        if (!owner || !owner->liveDocument || generation!=owner->liveDocumentGeneration)
            return false;
        owner->applyLiveInterface(before,explicitParameters);
        return true;
    }
    juce::UndoableAction *createCoalescedAction(juce::UndoableAction *next) override {
        const auto *edit = dynamic_cast<LiveInterfaceEdit *>(next);
        if (!edit || owner != edit->owner || generation!=edit->generation || explicitParameters!=edit->explicitParameters || !live::sameShowValue(after,edit->before)) return nullptr;
        return owner ? new LiveInterfaceEdit(*owner, before, edit->after,explicitParameters) : nullptr;
    }
    // Undo snapshots share String backing storage for VST3 state. Avoid
    // encoding multi-megabyte blobs just to estimate UndoManager units.
    int getSizeInUnits() override { return 1024; }

  private:
    juce::Component::SafePointer<Desktop> owner;
    juce::var before, after;
    std::uint64_t generation{};
    bool explicitParameters{};
};

// #31 P5: Playback / Stems levels are scalar audio controls. Do not clone,
// JSON-validate or snapshot the entire show (including vendor VST3 states)
// for an individual M/S click or a fader commit. Preview never calls this.
struct LivePlaybackScalarValues {
    juce::var gain;
    bool mute{},solo{};
};
bool sameLivePlaybackScalar(const LivePlaybackScalarValues& a,const LivePlaybackScalarValues& b,bool group) {
    return a.gain==b.gain&&(group||(a.mute==b.mute&&a.solo==b.solo));
}
LivePlaybackScalarValues livePlaybackValues(const juce::var& row,bool group,const juce::String& groupId={}) {
    // Capture the raw optional override, not its effective legacy fallback,
    // so Undo restores even the absence of the new property exactly.
    return {group ? row["playbackGroupGains"][juce::Identifier(groupId)] : row["gain"],
            group?false:static_cast<bool>(row["mute"]),
            group?false:static_cast<bool>(row["solo"])};
}
class LivePlaybackScalarEdit final : public juce::UndoableAction {
 public:
    LivePlaybackScalarEdit(Desktop& desktop,juce::String item,juce::String stem,bool isGroup,
                           LivePlaybackScalarValues previous,LivePlaybackScalarValues next)
      : owner(&desktop),itemId(std::move(item)),stemId(std::move(stem)),group(isGroup),
        before(std::move(previous)),after(std::move(next)),generation(desktop.liveDocumentGeneration) {}
    bool perform() override {return apply(after);}
    bool undo() override {return apply(before);}
    int getSizeInUnits() override {return 128;}
 private:
    bool apply(const LivePlaybackScalarValues& value) {
        if(!owner||!owner->liveDocument||owner->liveDocumentGeneration!=generation)return false;
        auto& state=owner->liveDocument->interfaceState;
        auto row=group?live::find(state,"items",itemId):live::playbackStem(state,itemId,stemId);
        if(!row.isObject())return false;
        if(group) {
            // stemId is the stable Playback parent ID in a group edit.
            const auto groupKey=juce::Identifier(stemId);
            auto gains=row["playbackGroupGains"];
            if(value.gain.isVoid()) {
                if(auto* object=gains.getDynamicObject()) {
                    object->removeProperty(groupKey);
                    if(object->getProperties().size()==0)
                        row.getDynamicObject()->removeProperty(juce::Identifier("playbackGroupGains"));
                }
            } else {
                if(!gains.isObject()) {
                    gains=live::object();
                    live::put(row,"playbackGroupGains",gains);
                }
                live::put(gains,groupKey,value.gain);
            }
        } else {
            live::put(row,"gain",value.gain);
            live::put(row,"mute",value.mute);
            live::put(row,"solo",value.solo);
        }
        owner->liveDirty=true;
        if(owner->liveSavedSnapshot) {
            const auto& saved=owner->liveSavedSnapshot->interfaceState;
            const auto savedRow=group?live::find(saved,"items",itemId):
                live::playbackStem(saved,itemId,stemId);
            // Only the rare Undo-to-saved path needs a full dirty comparison.
            // Ordinary fader commits never serialize a VST3-heavy show.
            if(savedRow.isObject()&&sameLivePlaybackScalar(livePlaybackValues(savedRow,group,stemId),value,group))
                owner->updateLiveDirty();
        }
        ++owner->livePlaybackScalarRevision;
        ++owner->liveUiRevision;
        owner->syncLivePlayback();
        return true;
    }
    juce::Component::SafePointer<Desktop> owner;
    juce::String itemId,stemId;
    bool group{};
    LivePlaybackScalarValues before,after;
    std::uint64_t generation{};
};
class LiveValuePatchBatchEdit final:public juce::UndoableAction {
 public:
    LiveValuePatchBatchEdit(Desktop& desktop,std::vector<live::ValuePatch> values,live::EditImpact effects)
        :owner(&desktop),patches(std::move(values)),impact(effects),generation(desktop.liveDocumentGeneration){}
    bool perform()override{return owner&&owner->applyLiveValuePatches(patches,impact,true,generation);}
    bool undo()override{return owner&&owner->applyLiveValuePatches(patches,impact,false,generation);}
    int getSizeInUnits()override {
        std::size_t bytes=128;
        for(const auto& patch:patches)bytes+=live::editUndoUnits(patch.before.value)+live::editUndoUnits(patch.after.value);
        return static_cast<int>((std::min)(bytes,static_cast<std::size_t>((std::numeric_limits<int>::max)())));
    }
 private:
    juce::Component::SafePointer<Desktop> owner;
    std::vector<live::ValuePatch> patches;
    live::EditImpact impact;
    std::uint64_t generation{};
};
void applyLocalRuntime(Desktop&,const juce::var&,live::EditImpact);
// All local document changes share one bounded, generation-guarded Undo action.
class LiveValuePatchEdit final:public juce::UndoableAction {
 public:
    LiveValuePatchEdit(Desktop& desktop,live::ValuePatch patch,live::EditImpact effects,bool merge)
        :owner(&desktop),value(std::move(patch)),impact(effects),coalesce(merge),
         generation(desktop.liveDocumentGeneration){}
    bool perform()override{return owner&&owner->applyLiveValuePatch(value,impact,true,generation);}
    bool undo()override{return owner&&owner->applyLiveValuePatch(value,impact,false,generation);}
    juce::UndoableAction* createCoalescedAction(juce::UndoableAction* next)override {
        const auto* edit=dynamic_cast<LiveValuePatchEdit*>(next);
        if(!edit||!coalesce||!edit->coalesce||!owner||owner!=edit->owner||generation!=edit->generation||
           impact!=edit->impact||value.path!=edit->value.path||!live::sameEditValue(value.after,edit->value.before))return nullptr;
        return new LiveValuePatchEdit(*owner,{value.path,value.before,edit->value.after},impact,true);
    }
    int getSizeInUnits()override {
        const auto bytes=128+live::editUndoUnits(value.before.value)+live::editUndoUnits(value.after.value);
        return static_cast<int>((std::min)(bytes,static_cast<std::size_t>((std::numeric_limits<int>::max)())));
    }
 private:
    juce::Component::SafePointer<Desktop> owner;
    live::ValuePatch value;
    live::EditImpact impact;
    bool coalesce{};
    std::uint64_t generation{};
};
} // namespace
bool Desktop::applyLiveValuePatch(const live::ValuePatch& patch,live::EditImpact impact,
                                  bool forward,std::uint64_t generation) {
    return applyLiveValuePatches({patch},impact,forward,generation);
}
bool Desktop::applyLiveValuePatches(const std::vector<live::ValuePatch>& patches,live::EditImpact impact,
                                    bool forward,std::uint64_t generation) {
    if(!liveDocument||generation!=liveDocumentGeneration)return false;
    const auto& state=liveDocument->interfaceState;
    auto updated=state;
    std::int64_t delta=0;
    const auto apply=[&](const live::ValuePatch& patch){
        delta+=live::patchByteDelta(updated,patch,forward);
        updated=patch.apply(updated,forward);
    };
    if(forward)for(const auto& patch:patches)apply(patch);
    else for(auto it=patches.rbegin();it!=patches.rend();++it)apply(*it);
    const auto cached=liveCachedEditBytes();
    auto bytes=cached.value_or(0);
    if(!cached&&delta>0){bytes=live::editJsonBytes(state);++liveFullSizeMeasures;}
    if(cached||delta>0)live::checkedEditBytes(bytes,delta);
    applyLocalRuntime(*this,updated,impact); // Validate/publish before committing show or history.
    liveDocument->interfaceState=std::move(updated);
    // Central invalidation: a local edit cannot leave a mix/fold clean baseline valid.
    liveMixCleanBaseRevision.reset();
    liveDirty=true;
    if(liveSavedSnapshot) {
        try {
            if(std::all_of(patches.begin(),patches.end(),[&](const auto& patch){return live::sameEditValue(live::editValue(liveSavedSnapshot->interfaceState,patch.path),forward?patch.after:patch.before);}))
                updateLiveDirty();
        }catch(const std::exception&){/* Missing saved row is necessarily dirty. */}
    }
    liveEdits.publish(impact);
    if(live::affects(impact,live::EditImpact::notes))++liveNotesRevision;
    if(live::affects(impact,live::EditImpact::fold))++livePlaybackFoldRevision;
    // Keep Mixer/Timeline structural card signatures in step with BOTH the
    // edit and its Undo/Redo. No Core or plugin graph rebuild is needed.
    if(live::affects(impact,live::EditImpact::channelOrder))++liveUiRevision;
    if(cached||delta>0)liveEditBudget.remember(liveEditStamp(),bytes+delta);
    if(live::affects(impact,live::EditImpact::instrumentLibrary))
        for(const auto& patch:patches)
            if(patch.path.size()==3&&patch.path.front().key=="channels")
                liveRackLibraryRefresh.insert(patch.path[1].key);
    if(std::any_of(patches.begin(),patches.end(),[](const auto& patch) {
        return !patch.path.empty()&&patch.path.back().key=="instrumentOutput";
    }))syncLiveInstrumentOutputs();
    ++liveLocalPatchApplications;
    return true;
}
void Desktop::performLiveValuePatches(const juce::String& label,std::vector<live::ValuePatch> patches,live::EditImpact impact) {
    std::erase_if(patches,[](const auto& patch){return !patch.changed();});
    if(patches.empty())return;
    liveUndo.beginNewTransaction(label);liveShowEditing=true;
    if(!liveUndo.perform(new LiveValuePatchBatchEdit(*this,std::move(patches),impact)))
        throw std::runtime_error("Could not apply document edit");
    liveTypingLabel.clear();liveUndo.beginNewTransaction();
}
void Desktop::performLiveValuePatch(const juce::String& label,live::EditPath path,const juce::var& value,
                                    live::EditImpact impact,bool coalesce) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    auto patch=live::valuePatch(liveDocument->interfaceState,std::move(path),value);
    if(!patch.changed())return;
    const auto editStart=juce::Time::getMillisecondCounter();
    const auto now=editStart;
    if(!coalesce||liveTypingLabel!=label||now-liveTypingAt>800)liveUndo.beginNewTransaction(label);
    liveShowEditing=true;
    if(!liveUndo.perform(new LiveValuePatchEdit(*this,std::move(patch),impact,coalesce)))
        throw std::runtime_error("Could not apply document edit");
    liveTypingLabel=coalesce?label:juce::String();liveTypingAt=now;
    if(!coalesce)liveUndo.beginNewTransaction();
    const auto elapsed=livePhaseMs(editStart);
    if(elapsed>=16. || label.contains("Rename"))
        livePhaseEvent("edit",label,elapsed,"label="+label.toStdString());
}
void Desktop::renameLiveObject(const juce::String& kind,const juce::String& id,
                               const juce::String& proposed,const juce::String& list) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto name=proposed.trim();
    if(!live::named(juce::var(name)))throw std::runtime_error("Name must contain 1..120 characters");
    live::EditPath path;
    if(kind=="folders"||kind=="setlists"||kind=="channels")path={kind,live::EditStep::id(id),"name"};
    else if(kind=="divider") {
        path={"setlists",live::EditStep::id(list),"entries",live::EditStep::id(id)};
        const auto row=live::editValue(liveDocument->interfaceState,path).value;
        if(row["type"].toString()!="divider")throw std::runtime_error("Divider no longer exists");
        path.emplace_back("name");
    }else throw std::runtime_error("Unsupported rename target");
    performLiveValuePatch("Rename "+kind,std::move(path),name,live::EditImpact::cards|live::EditImpact::timeline);
}
// Only the channels' visual order changes. Reuse the local value-patch
// protocol rather than copying the entire show, recompiling Core, or
// reallocating audio/FX instances when a channel is dropped.
void Desktop::reorderLiveChannel(const juce::String& source,const juce::String& target,bool after) {
    if(!liveDocument || app.recording())return;
    const auto& state=liveDocument->interfaceState;
    auto updated=state["channels"].clone();
    if(!live::reorderChannel(updated,state,source,target,after))return;
    std::vector<live::ValuePatch> patches;
    patches.push_back(live::valuePatch(state,{"channels"},updated));
    const auto primary=live::primaryPlaybackId(state);
    if(primary.isNotEmpty() &&
       state["performance"]["primaryPlaybackChannel"].toString()!=primary)
        patches.push_back(live::valuePatch(state,{"performance","primaryPlaybackChannel"},primary));
    performLiveValuePatches("Reorder Live channel",std::move(patches),
        live::EditImpact::timeline|live::EditImpact::channelOrder);
}
void Desktop::setLivePresentation(const juce::Identifier& key,const juce::var& value,const juce::String& entry) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    live::EditPath path{"performance",key.toString()};
    auto impact=live::EditImpact::none;
    if(key==juce::Identifier("itemCardLayout")) {
        live::validateLayout(value);impact=live::EditImpact::cards;
    }else {
        if(!value.isBool())throw std::runtime_error("Presentation option must be boolean");
        if(key==juce::Identifier("collapsedItems")) {
            bool found=false;
            for(const auto& list:*liveDocument->interfaceState["setlists"].getArray())
                if(const auto* entries=list["entries"].getArray())for(const auto& row:*entries)
                    if(row["id"].toString()==entry)found=true;
            if(!found)throw std::runtime_error("Setlist entry no longer exists");
            path.emplace_back(entry);impact=live::EditImpact::timeline;
        }else if(key==juce::Identifier("showOrganizer"))impact=live::EditImpact::cards;
        else if(key==juce::Identifier("stemsExpanded"))impact=live::EditImpact::timeline|live::EditImpact::fold;
        else if(key!=juce::Identifier("backToStart"))throw std::runtime_error("Unsupported presentation option");
    }
    performLiveValuePatch("View "+key.toString(),std::move(path),value,impact);
}
void Desktop::editLiveOrganizerTasks(const juce::String& itemId,const juce::String& operation,
                                     const juce::String& taskId) {
    if(!liveDocument||!live::find(liveDocument->interfaceState,"items",itemId).isObject())
        throw std::runtime_error("Organizer item no longer exists");
    const auto& state=liveDocument->interfaceState;
    const auto map=state["performance"]["itemTasks"];
    const auto rows=map[juce::Identifier(itemId)];
    if(!rows.isVoid()&&!rows.isArray())throw std::runtime_error("Invalid organizer task list");
    const juce::var before=rows.isArray()?rows.clone():juce::var();
    // Run established add/remove helpers on a miniature isolated task map.
    // Never duplicate media, project state, VST3 snapshots or channel state.
    auto scratch=live::object(),perf=live::object(),taskMap=live::object();
    live::put(taskMap,itemId,rows.isArray()?rows.clone():juce::var(juce::Array<juce::var>()));
    live::put(perf,"itemTasks",taskMap);
    live::put(scratch,"performance",perf);
    auto& entries=live::array(live::map(live::performance(scratch),"itemTasks"),itemId);
    const auto taskExists=[&](const juce::String& target) {
        for(const auto& row:entries)
            if(row["id"].toString()==target)return true;
        return false;
    };
    if(operation=="add") {
        if(entries.size()>=200)throw std::runtime_error("Organizer allows at most 200 tasks");
        if(taskId.isNotEmpty()) {
            if(!taskExists(taskId))throw std::runtime_error("Parent task no longer exists");
            int depth=1;
            auto parent=taskId;
            while(parent.isNotEmpty()) {
                if(++depth>8)throw std::runtime_error("Organizer hierarchy is too deep");
                juce::String nextParentId;
                for(const auto& row:entries)
                    if(row["id"].toString()==parent) {nextParentId=row["parent"].toString();break;}
                parent=nextParentId;
            }
        }
        live::addTask(scratch,itemId,taskId.isNotEmpty()?juce::var(taskId):juce::var(),"New sub-item");
    } else if(operation=="remove") {
        if(!taskExists(taskId))throw std::runtime_error("Task no longer exists");
        live::removeTask(scratch,itemId,taskId);
    } else if(operation=="template") {
        if(entries.size()>194)throw std::runtime_error("Organizer allows at most 200 tasks");
        for(const auto& name:juce::StringArray::fromTokens(
                juce::String::fromUTF8("Композиция|Гармония|Инструментовка|Рыба"),"|","")) {
            const auto parent=live::addTask(scratch,itemId,{},name);
            if(name==juce::String::fromUTF8("Рыба")) {
                live::addTask(scratch,itemId,parent,"Drums");
                live::addTask(scratch,itemId,parent,"Bass");
            }
        }
    } else throw std::runtime_error("Unsupported Organizer operation");
    const auto after=live::tasks(scratch,itemId).clone();
    if(live::sameShowValue(before,after))return;
    performLiveValuePatch("Organizer "+operation,{"performance","itemTasks",itemId},after,
                          live::EditImpact::metadata|live::EditImpact::editor);
}
void Desktop::setLiveOrganizerField(const juce::String& itemId,const juce::String& taskId,
                                     const juce::Identifier& key,const juce::var& input) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto& state=liveDocument->interfaceState;
    if(!live::find(state,"items",itemId).isObject())
        throw std::runtime_error("Organizer item no longer exists");
    const bool root=taskId.isEmpty();
    const bool title=key==juce::Identifier("title");
    const bool status=key==juce::Identifier("status");
    const bool priority=key==juce::Identifier("priority");
    const bool progress=key==juce::Identifier("progress");
    if(!((root&&(status||priority||progress))||(!root&&(title||status||progress))))
        throw std::runtime_error("Unsupported Organizer property");
    juce::var value=input;
    if(title) {
        value=input.toString().trim();
        if(!live::named(value))
            throw std::runtime_error("Task title must contain 1..120 characters");
    } else if(status && !live::status(input.toString()))
        throw std::runtime_error("Invalid task status");
    else if(priority && !(input.toString()=="P1"||input.toString()=="P2"||
                          input.toString()=="P3"||input.toString()=="P4"))
        throw std::runtime_error("Invalid item priority");
    else if(progress) {
        if(!live::number(input)||static_cast<double>(input)<0.||
           static_cast<double>(input)>100.)
            throw std::runtime_error("Progress must be 0..100");
        value=static_cast<double>(input);
    }
    juce::var before,after;
    if(root) {
        before=state["performance"]["itemWorkflow"][juce::Identifier(itemId)];
        after=live::workflow(state,itemId);
        if(before.isObject())before=before.clone();
        live::put(after,key,value);
        if(before.isObject()&&live::sameShowValue(before,after))return;
    } else {
        const auto rows=live::tasks(state,itemId);
        if(const auto* entries=rows.getArray())
            for(const auto& row:*entries)
                if(row["id"].toString()==taskId) {
                    before=row[key];break;
                }
        if(before.isVoid())
            throw std::runtime_error("Organizer task no longer exists");
        if(before==value)return;
        after=value;
    }
    live::EditPath path{"performance",root?"itemWorkflow":"itemTasks",itemId};
    if(!root){path.push_back(live::EditStep::id(taskId));path.emplace_back(key.toString());}
    performLiveValuePatch("Organizer "+key.toString(),std::move(path),after,
                          live::EditImpact::metadata|live::EditImpact::editor);
}
void Desktop::setLiveItemTextProperty(const juce::String& id, const juce::Identifier& key,
                                      const juce::String& text) {
    if (!liveDocument) throw std::runtime_error("Open a MR Live show first");
    const bool isName = key == juce::Identifier("name");
    if (!isName && key != juce::Identifier("key"))
        throw std::runtime_error("Unsupported quick item property");
    const auto value = isName ? text.trim() : text;
    if ((isName && !live::named(juce::var(value))) || (!isName && value.length() > 24))
        throw std::runtime_error(isName ? "Item name must contain 1..120 characters" :
                                         "Item key must be at most 24 characters");
    const auto item = live::find(liveDocument->interfaceState, "items", id);
    if (!item.isObject()) throw std::runtime_error("Show item no longer exists");
    const auto before = item[key].toString();
    if (before == value) return;
    auto impact=live::EditImpact::metadata|live::EditImpact::paint|live::EditImpact::editor;
    if(isName)impact=impact|live::EditImpact::browser; // Search/order includes authored names.
    performLiveValuePatch("Item "+key.toString(),{"items",live::EditStep::id(id),key.toString()},value,impact);
}
void Desktop::setLiveItemNotes(const juce::String &id, const juce::String &text) {
    if (!liveDocument || text.length() > 4000) throw std::runtime_error("Notes must be at most 4000 characters");
    const auto item=live::find(liveDocument->interfaceState,"items",id);
    if(!item.isObject())throw std::runtime_error("Show item no longer exists");
    const auto before=item["notes"].toString();
    if(before==text)return;
    performLiveValuePatch("Item notes "+id,{"items",live::EditStep::id(id),"notes"},text,
                          live::EditImpact::notes,true);
}
void Desktop::setLiveMusicalRows(const juce::String& item,bool section,const juce::var& rows) {
    if(!liveDocument||!live::find(liveDocument->interfaceState,"items",item).isObject())
        throw std::runtime_error("Show item no longer exists");
    live::validateMusicalRows(rows,section?live::MusicalLane::sections:live::MusicalLane::chords);
    auto path=section?live::EditPath{"items",live::EditStep::id(item),"sections"}:live::EditPath{"performance","chords",item};
    performLiveValuePatch("Edit musical span",std::move(path),rows,
        live::EditImpact::metadata|live::EditImpact::paint|live::EditImpact::musical);
}
void Desktop::setLiveItemExtent(const juce::String& item,double start,double end) {
    if(!liveDocument||!live::find(liveDocument->interfaceState,"items",item).isObject()||
       !std::isfinite(start)||!std::isfinite(end)||start<0.||end-start<.25||end>4096.)
        throw std::runtime_error("Item range must stay within 0..4096 bars (minimum 1/4 bar)");
    auto path=live::EditPath{"performance","arrangement",item};
    auto extentDraft=live::editValue(liveDocument->interfaceState,path).value.clone();
    if(!extentDraft.isObject())extentDraft=live::object();
    live::put(extentDraft,"start",start);live::put(extentDraft,"length",end);
    performLiveValuePatch("Item range",std::move(path),extentDraft,
        live::EditImpact::metadata|live::EditImpact::timeline|live::EditImpact::extent);
}
void Desktop::setLivePerformanceMode(const juce::String& item,const juce::String& target,mrs::PerformanceMode mode) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto patch=live::performanceModePatch(liveDocument->interfaceState,item,target,mode);
    if(!patch)return;
    performLiveValuePatches(item==target?"Item performance mode":"Section performance mode",{*patch},
        live::EditImpact::metadata|live::EditImpact::paint|live::EditImpact::performance);
}
void Desktop::setLivePlaybackRegions(const juce::String& item,const juce::String& stem,const juce::var& rows,const juce::String& label) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto patch=live::playbackRegionPatch(liveDocument->interfaceState,item,stem,rows);
    if(!patch.changed())return;
    performLiveValuePatches(label,{patch},
        live::EditImpact::metadata|live::EditImpact::timeline|live::EditImpact::regions);
    syncLivePlayback();
}
void Desktop::moveLivePlaybackLane(const juce::String& item,const juce::String& stem,const juce::String& target) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop Playback before moving stems");
    editLiveInterface("Move Playback stem",[&](auto& draft){live::movePlaybackLane(draft,item,stem,target);});
    livePlaybackStem=live::playbackStemForChannel(liveDocument->interfaceState,item,target);
    livePlaybackSelectedChannel=live::playbackGroupForChannel(liveDocument->interfaceState,item,target);
    syncLivePlayback();
}
juce::String Desktop::moveLivePlaybackClip(const juce::String& item,const juce::String& stem,const juce::String& target,
                                         const juce::String& region,double delta,double sourceBars) {
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop Playback before moving clips");
    juce::String moved;
    editLiveInterface("Move Playback clip",[&](auto& draft){
        moved=live::movePlaybackClip(draft,item,stem,target,region,delta,sourceBars);
    });
    livePlaybackStem=live::playbackStemForChannel(liveDocument->interfaceState,item,target);
    livePlaybackSelectedChannel=live::explicitPlaybackStemGroup(liveDocument->interfaceState,target);
    syncLivePlayback();
    return moved;
}
void Desktop::setLiveMusicalName(const juce::String& itemId,const juce::String& eventId,
                                 bool section,const juce::String& proposedName) {
    if(!liveDocument||!live::find(liveDocument->interfaceState,"items",itemId).isObject())
        throw std::runtime_error("Show item no longer exists");
    const auto name=proposedName.trim();
    if(!live::named(juce::var(name),120))
        throw std::runtime_error("Musical event name must contain 1..120 characters");
    auto& state=liveDocument->interfaceState;
    const auto lane=section?live::MusicalLane::sections:live::MusicalLane::chords;
    const auto rows=live::musicalRows(state,itemId,lane);
    const auto existing=live::spanById(rows,eventId);
    if(!existing.isObject())throw std::runtime_error("Musical event no longer exists");
    const juce::Identifier key(section?"name":"symbol");
    const auto before=existing[key].toString();
    if(before==name)return;
    // Keep the existing musical lane constraints without a global show clone.
    auto changedRows=rows.clone();
    if(auto* entries=changedRows.getArray())
        for(auto& row:*entries)
            if(row["id"].toString()==eventId) {live::put(row,key,name);break;}
    live::validateMusicalRows(changedRows,lane);
    if(itemId==state["currentItem"].toString() &&
       (app.recording()||app.engine()->state().playback!=mrs::PlaybackState::stopped||
        app.engine()->state().loop))
        throw std::runtime_error("Stop Playback and turn off section loop before changing musical data");
    live::EditPath path=section?live::EditPath{"items",live::EditStep::id(itemId),"sections"}:
        live::EditPath{"performance","chords",itemId};
    path.push_back(live::EditStep::id(eventId));path.emplace_back(key.toString());
    performLiveValuePatch((section?juce::String("Rename Section "):juce::String("Rename Chord "))+itemId+"/"+eventId,
                          std::move(path),name,live::EditImpact::metadata|live::EditImpact::paint,true);
}
void Desktop::setLiveMusicalColor(const juce::String& itemId,const juce::String& eventId,
                                  bool section,const juce::String& color) {
    if(!liveDocument||!live::find(liveDocument->interfaceState,"items",itemId).isObject())
        throw std::runtime_error("Show item no longer exists");
    if(!juce::StringArray{"graphite","blue","teal","green","amber","red","violet"}.contains(color))
        throw std::runtime_error("Invalid musical color");
    auto& state=liveDocument->interfaceState;
    const auto lane=section?live::MusicalLane::sections:live::MusicalLane::chords;
    const auto rows=live::musicalRows(state,itemId,lane);
    const auto existing=live::spanById(rows,eventId);
    if(!existing.isObject())throw std::runtime_error("Musical event no longer exists");
    const auto before=existing["color"];
    if(before.toString()==color)return;
    auto changedRows=rows.clone();
    for(auto& row:*changedRows.getArray())
        if(row["id"].toString()==eventId){live::put(row,"color",color);break;}
    live::validateMusicalRows(changedRows,lane);
    if(itemId==state["currentItem"].toString() &&
       (app.recording()||app.engine()->state().playback!=mrs::PlaybackState::stopped||
        app.engine()->state().loop))
        throw std::runtime_error("Stop Playback and turn off section loop before changing musical data");
    live::EditPath path=section?live::EditPath{"items",live::EditStep::id(itemId),"sections"}:
        live::EditPath{"performance","chords",itemId};
    path.push_back(live::EditStep::id(eventId));path.emplace_back("color");
    performLiveValuePatch(section?"Section color":"Chord color",std::move(path),color,
                          live::EditImpact::metadata|live::EditImpact::paint);
}
void Desktop::editLiveItemView(const juce::String &id, const juce::Identifier &key, double value) {
    if (!liveDocument || !live::find(liveDocument->interfaceState, "items", id).isObject())
        throw std::runtime_error("Show item no longer exists");
    const bool scale = key == juce::Identifier("scale");
    const bool lead = key == juce::Identifier("lead");
    if ((!scale && !lead) || !std::isfinite(value) ||
        value < (scale ? 4. : 0.) || value > (scale ? 128. : 4096.))
        throw std::runtime_error("Invalid item view range");
    const auto arrangementState = liveDocument->interfaceState["performance"]["arrangement"];
    const auto prior = arrangementState[juce::Identifier(id)];
    auto updatedView = prior.isObject() ? prior.clone() : live::object();
    // Match live::setItemView defaults, including the exact Undo baseline
    // when a legacy item has no arrangement entry yet.
    if (updatedView["scale"].isVoid()) live::put(updatedView, "scale", 16.);
    if (updatedView["lead"].isVoid()) live::put(updatedView, "lead", 0.);
    live::put(updatedView, key, value);
    if (live::sameShowValue(prior, updatedView)) return;
    performLiveValuePatch("Item "+key.toString(),{"performance","arrangement",id},updatedView,live::EditImpact::timeline);
}
namespace {
juce::Array<juce::File> liveDesktopFolders() {
    juce::Array<juce::File> result;
    result.addIfNotAlreadyThere(juce::File::getSpecialLocation(juce::File::userDesktopDirectory));
#if JUCE_WINDOWS
    // Ask Windows for the actual personal and common filesystem Desktop,
    // including Known Folder redirection (e.g. OneDrive).
    for(const int folder:{CSIDL_DESKTOPDIRECTORY,CSIDL_COMMON_DESKTOPDIRECTORY}){
        wchar_t path[MAX_PATH]{};
        if(SUCCEEDED(SHGetFolderPathW(nullptr,folder,nullptr,SHGFP_TYPE_CURRENT,path)))
            result.addIfNotAlreadyThere(juce::File(juce::String(path)));
    }
#endif
    return result;
}
}
void Desktop::setLiveExecutable(const juce::File& executable) {
    if(executable!=juce::File()&&!live::validLiveExecutable(executable))
        throw std::runtime_error("Select an existing MR Live.exe");
    view.liveExecutable=executable==juce::File()?juce::String():executable.getFullPathName();
    saveSettings();
}
void Desktop::launchLive(const juce::File &file, bool create) {
    if (liveLaunchOverride) {
        liveLaunchOverride(file, create);
        return;
    }
    if (standaloneLive)
        throw std::runtime_error("MR Live is already running");
    if (app.recording()||app.export_active())
        throw std::runtime_error("Stop recording or export before launching MR Live");
    const auto targets=live::liveLaunchTargets(view.liveExecutable,liveDesktopFolders());
    if(targets.size()==1){
        launchLiveExecutable(file,create,targets[0]);
        return;
    }
    // Do not disconnect audio until the user chooses a verified executable.
    juce::PopupMenu launchMenu;launchMenu.setLookAndFeel(&theme);
    if(targets.isEmpty())
        launchMenu.addSectionHeader(view.liveExecutable.isNotEmpty()?"Saved MR Live path unavailable":"No valid MR Live desktop shortcut found");
    else{
        launchMenu.addSectionHeader("Choose the MR Live installation");
        for(int i=0;i<targets.size();++i)launchMenu.addItem(i+1,targets[i].getFullPathName());
        launchMenu.addSeparator();
    }
    const auto browse=targets.size()+1;
    launchMenu.addItem(browse,"Choose MR Live.exe...");
    juce::Component::SafePointer<Desktop> safe(this);
    launchMenu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
        [safe,file,create,targets,browse](int selected){
            if(!safe||selected==0)return;
            safe->run([&]{
                if(selected==browse){
                    safe->choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
                        [safe,file,create](const juce::File& executable){
                            if(!safe)return;
                            safe->setLiveExecutable(executable);
                            safe->launchLiveExecutable(file,create,executable);
                        },"*.exe");
                }else if(selected>0&&selected<=targets.size()){
                    const auto executable=targets[selected-1];
                    safe->setLiveExecutable(executable);
                    safe->launchLiveExecutable(file,create,executable);
                }
            });
        });
}
void Desktop::launchLiveExecutable(const juce::File& file,bool create,const juce::File& executable) {
    if(standaloneLive||app.recording()||app.export_active())
        throw std::runtime_error("Stop recording or export before launching MR Live from Studio");
    if(!live::validLiveExecutable(executable))
        throw std::runtime_error("The selected MR Live.exe is no longer available. Choose it again.");
    const bool session = app.audio_name() != "Offline clock (no sound)" && app.audio_name() != "Disconnected";
    app.pause();
    app.disconnect();
    if (!executable.startAsProcess((create ? "--new-show " : "--open-show ") + file.getFullPathName().quoted())) {
        reconnectDevice(session);
        throw std::runtime_error("Could not launch MR Live");
    }
    refresh();
}
void Desktop::newLiveShow() {
    if (!standaloneLive)
        throw std::runtime_error("A blank Live show belongs to the MR Live application");
    if (app.recording())
        throw std::runtime_error("Stop recording before creating a new show");
    const bool session = app.audio_name() != "Offline clock (no sound)" && app.audio_name() != "Disconnected";
    closeEditors();
    cancelPreview();
    app.set_click_settings({});
    liveAudioKey.clear();
    app.new_project(session ? prefs.rate : 48000);
    liveDocument.emplace();
    liveFile = juce::File();
    liveShowLease.reset();
    prepareLiveInterface(true); // Clean untitled document; first edit enables Save/close confirmation.
    selectedTrack.reset();
    selectedClip.reset();
    selectedClips.clear();
    resetDevice();
    app.workspace(mrs::desktop::Workspace::live);
    liveEmptyRevision = std::pair{app.services().projects->state().revision, app.graphs()->state().revision};
    showProjectHome(false);
    refresh(true);
    reconnectDevice(session);
}
void Desktop::prepareLiveInterface(bool saved) {
    ++liveDocumentGeneration;
    ++liveSourceCheckEpoch;++liveSelectionRevision;
    view.liveTimelineZoom=1.; // Global zoom belongs to the show that was open.
    for (const auto &entry : livePreparedItems)
        app.cancel_playback(entry.media);
    livePreparedItems.clear();
    liveCurrentEntry.clear();
    livePendingEntry.clear();
    liveBrowserItem.clear();
    liveChannelTracks.clear(); // Previous Core project replaced.
    liveLoadedPatches.clear(); // Authoring sound identity is not a saved Patch.
    resetLivePatchSchedule();
    liveInstrumentWarmup.clear();
    liveInstrumentPool.clear();
    liveInstrumentPoolRevision.reset();
    liveAutoMonitorError.clear();
    app.stop_library_preview();
    livePlaybackStore.reset();
    livePendingItem.clear();
    liveFailedPlaybackKey.clear();
    liveNextKey.clear();
    liveNextItem.clear();
    liveNextStatus.clear();
    livePreloadError.clear();
    livePlaybackItem.clear();
    livePlaybackStem.clear();
    livePlaybackMediaKey.clear();
    livePlaybackDeviceKey.clear();
    livePlaybackFile.clear();
    livePlaybackError.clear();
    livePlaybackMixKey.clear();
    liveMusicalKey.clear();livePerformanceKey.clear();liveAutoKey.clear();liveAutoToken=liveRuntimeToken=0;
    app.cancel_staged_playback();
    liveAudioKey.clear();
    app.set_click_settings({});
    livePlaybackLoading = false;
    liveUndo.clearUndoHistory();
    liveTypingLabel.clear();
    liveShowEditing = false;
    if (liveDocument) {
        const LiveLayout reference;
        liveDocument->ensureInterface(reference.defaults);
        auto &perf = live::performance(liveDocument->interfaceState);
        if (!perf["itemCardLayout"].isObject())
            live::put(perf, "itemCardLayout", reference.defaults["itemCardLayout"].clone());
        if (!perf["showOrganizer"].isBool())
            live::put(perf, "showOrganizer", reference.defaults["showOrganizer"]);
        liveDocument->validate();
    }
    liveSavedSnapshot = saved && liveDocument ? std::optional<LiveDocument>(liveDocument->savedComparisonSnapshot()) : std::nullopt;
    liveSavedPluginEdits=app.plugin_edit_revision();
    updateLiveDirty();
    ++liveUiRevision;
}
void Desktop::updateLiveDirty() {
    if(!liveDocument) {liveDirty=false;return;}
    if(!liveSavedSnapshot) {liveDirty=true;return;}
    const auto& saved=*liveSavedSnapshot;
    liveDirty=liveDocument->title!=saved.title ||
        liveDocument->active!=saved.active ||
        liveDocument->managedMedia!=saved.managedMedia ||
        liveDocument->projects!=saved.projects ||
        liveDocument->itemProjects!=saved.itemProjects ||
        !live::sameShowValue(liveDocument->interfaceState,saved.interfaceState);
}
void Desktop::applyLiveInterface(const juce::var &value,bool explicitParameters) {
    if (!liveDocument)
        throw std::runtime_error("Open a MR Live show first");
    auto copy = value.clone();
    const auto current = liveDocument->interfaceState["currentItem"],
               set = liveDocument->interfaceState["activeSetlist"];
    live::put(copy, "currentItem", live::find(copy, "items", current.toString()).isObject() ? current : juce::var());
    if (live::find(copy, "setlists", set.toString()).isObject())
        live::put(copy, "activeSetlist", set);
    live::validate(copy);
    auto bindings = copy["performance"]["nativePlayback"];
    if (bindings.isObject()) {
        juce::StringArray removed;
        for (const auto &pair : bindings.getDynamicObject()->getProperties())
            if (!live::find(copy, "items", pair.name.toString()).isObject())
                removed.add(pair.name.toString());
        for (const auto &key : removed)
            bindings.getDynamicObject()->removeProperty(key);
    }
    live::validatePlayback(copy);
    validateMusicalEdit(*this, copy);
    validatePlaybackEdit(*this, copy);
    auto transaction = liveDocument->clone();
    transaction.interfaceState = copy;
    transaction.validate();
    reconcileLiveInputs(copy,explicitParameters);
    liveDocument->interfaceState = copy;
    // Undo/Redo and channel selection use the same show-wide scalar mix.
    for(const auto& [channel,id]:liveChannelTracks) {
        const auto row=live::find(copy,"channels",channel);mrs::Track::Mix mix;
        mix.gain=static_cast<float>(std::pow(10.,static_cast<double>(row["gain"])/20.));
        mix.pan=static_cast<float>(live::channelPan(row));mix.mute=static_cast<bool>(row["mute"]);mix.solo=static_cast<bool>(row["solo"]);
        app.set_track_mix(id,mix);
    }
    updateLiveDirty();
    ++liveUiRevision;
}
void Desktop::editLiveInterface(const juce::String &label, std::function<void(juce::var &)> edit, bool coalesceTyping, bool captureInputs,bool explicitParameters) {
    const auto started=juce::Time::getHighResolutionTicks();
    if (!liveDocument)
        throw std::runtime_error("Create or open a MR Live show first");
    auto before = captureInputs ? liveDocument->interfaceState.clone() : liveDocument->interfaceState;
    if(captureInputs)captureLiveInputs(before);
    auto draft = before.clone();
    edit(draft);
    live::preservePlaybackTimebases(before,draft);
    const auto prepared=juce::Time::getHighResolutionTicks();
    // Avoid redundant full-show JSON validation for no-op UI actions.
    if(live::sameShowValue(draft,liveDocument->interfaceState))return;
    live::validate(draft);
    validateMusicalEdit(*this,draft);
    validatePlaybackEdit(*this,draft);
    const auto validated=juce::Time::getHighResolutionTicks();
    liveShowEditing = true;
    const auto now = juce::Time::getMillisecondCounter();
    if (!coalesceTyping || liveTypingLabel != label || now - liveTypingAt > 800) liveUndo.beginNewTransaction(label);
    liveUndo.perform(new LiveInterfaceEdit(*this, before, draft,explicitParameters));
    liveTypingLabel = coalesceTyping ? label : juce::String();
    liveTypingAt = now;
    if (!coalesceTyping) liveUndo.beginNewTransaction();
    const auto completed=juce::Time::getHighResolutionTicks();
    const auto elapsedMs=juce::Time::highResolutionTicksToSeconds(completed-started)*1000.;
    // Scoped diagnostics only on unusually slow UI edits, at most once per
    // second; never add work or locks in the AudioEngine callback.
    static juce::uint32 lastSlowEditReport{};
    const auto nowMs=juce::Time::getMillisecondCounter();
    if(elapsedMs>=16. && nowMs-lastSlowEditReport>=1000u) {
        lastSlowEditReport=nowMs;
        const auto ms=[](juce::int64 ticks){return std::to_string(juce::Time::highResolutionTicksToSeconds(ticks)*1000.);};
        mrs::diagnostics::event("live_ui_slow_edit label="+label.toStdString()+
            " total_ms="+std::to_string(elapsedMs)+
            " prepare_ms="+ms(prepared-started)+
            " validate_ms="+ms(validated-prepared)+
            " undo_ms="+ms(completed-validated));
    }
}
void Desktop::undoLiveInterface(bool redoAction) {
    liveTypingLabel.clear();
    // Settings history validates its active parent. Structural reconciliation
    // below invalidates identities only when their actual runtime is replaced.
    liveShowEditing = true;
    if (redoAction)
        liveUndo.redo();
    else
        liveUndo.undo();
    refresh();
}
void Desktop::importLiveShow(const juce::File &file) {
    if (!file.existsAsFile() || file.getSize() > 1024 * 1024)
        throw std::runtime_error("Missing or oversized editor show JSON");
    LiveDocument imported;
    imported.interfaceState = live::importDemo(file.loadFileAsString());
    imported.title = live::activeSetlist(imported.interfaceState)["name"].toString();
    imported.validate();
    const bool session = app.audio_name() != "Offline clock (no sound)" && app.audio_name() != "Disconnected";
    closeEditors();
    cancelPreview();
    app.set_click_settings({});
    liveAudioKey.clear();
    app.new_project(session ? prefs.rate : 48000);
    resetDevice();
    liveDocument = std::move(imported);
    liveFile = juce::File();
    liveShowLease.reset();
    app.workspace(mrs::desktop::Workspace::live);
    prepareLiveInterface(false);
    selectedTrack.reset();
    selectedClip.reset();
    refresh(true);
    showProjectHome(false);
    reconnectDevice(session);
    liveEmptyRevision = std::pair{app.services().projects->state().revision, app.graphs()->state().revision};
}
void Desktop::selectLiveItem(const juce::String &id, const juce::String &entry) {
    if (!liveChannelTracks.empty() && liveDocument &&
        id != liveDocument->interfaceState["currentItem"].toString() &&
        app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop Playback before changing items with Live Input; seamless switching awaits #301");
    // Authoring loads are temporary to the current Item: changing Items
    // invalidates the loaded-sound identity.
    if(liveDocument && liveDocument->interfaceState["currentItem"].toString()!=id)
        liveLoadedPatches.clear();
    // Explicit show selection exits Browser inspection and its independent audition.
    liveBrowserItem.clear();
    app.stop_library_preview();
    ++liveSelectionRevision;
    if (!liveDocument || !live::find(liveDocument->interfaceState, "items", id).isObject())
        throw std::runtime_error("Missing show item");
    if (liveDocument->projects.empty()) {
        if (app.recording())
            throw std::runtime_error("Stop recording before changing items");
        livePreloadError.clear();
        liveFailedPlaybackKey.clear();
        const auto index =
            live::entryIndex(liveDocument->interfaceState, id, entry.isNotEmpty() ? entry : liveCurrentEntry);
        livePendingEntry = index < 0
                               ? juce::String()
                               : live::activeSetlist(liveDocument->interfaceState)["entries"][index]["id"].toString();
        const bool anotherEntry = entry.isNotEmpty() && livePendingEntry != liveCurrentEntry;
        if (liveDocument->interfaceState["currentItem"].toString() != id || livePlaybackItem != id || anotherEntry)
            livePendingItem = id;
        else {
            livePendingItem.clear();
            livePendingEntry.clear();
            livePlaybackLoading = false;
        }
        if (livePendingItem.isEmpty()) {
            ++liveTimelineFocusRevision;
            const auto projection=live::musicalProjection(live::musicalVersion(liveDocument->interfaceState,id));
            const auto plan=live::preparePerformancePlan(liveDocument->interfaceState,id,projection.time,projection.sections,
                project()->sample_rate,live::performanceEndBars(liveDocument->interfaceState,id,0.));
            app.seek(plan.start);
        }
        syncLivePlayback();
        refresh();
        return;
    }
    const int index = liveDocument->projectFor(id);
    if (index >= 0) {
        selectLiveProject(index);
        live::put(liveDocument->interfaceState, "currentItem", id);
    } else {
        if (app.recording())
            throw std::runtime_error("Stop recording before changing items");
        const bool session = app.audio_name() != "Offline clock (no sound)" && app.audio_name() != "Disconnected";
        closeEditors();
        cancelPreview();
        app.set_click_settings({});
        liveAudioKey.clear();
        app.new_project(session ? prefs.rate : 48000);
        resetDevice();
        liveDocument->active = -1;
        live::put(liveDocument->interfaceState, "currentItem", id);
        selectedTrack.reset();
        selectedClip.reset();
        refresh(true);
        reconnectDevice(session);
        liveEmptyRevision = std::pair{app.services().projects->state().revision, app.graphs()->state().revision};
    }
    ++liveTimelineFocusRevision;
    livePlaybackItem.clear();
    syncLivePlayback();
    liveShowEditing = true;
    updateLiveDirty();
    ++liveUiRevision;
    refresh();
}
void Desktop::bindLiveItem(const juce::String &id, const juce::File &file) {
    if (standaloneLive)
        throw std::runtime_error("Studio project loading is not a MR Live workflow");
    if (!liveDocument || !live::find(liveDocument->interfaceState, "items", id).isObject() ||
        !file.hasFileExtension("mrsproject"))
        throw std::runtime_error("Select a Studio project for this item");
    if (liveDocument->projects.size() >= 1024 &&
        std::find(liveDocument->projects.begin(), liveDocument->projects.end(), file) == liveDocument->projects.end())
        throw std::runtime_error("Too many project references");
    const bool session = app.audio_name() != "Offline clock (no sound)" && app.audio_name() != "Disconnected";
    closeEditors();
    cancelPreview();
    app.open_project(std::filesystem::path(file.getFullPathName().toWideCharPointer()));
    resetDevice();
    const auto found = std::find(liveDocument->projects.begin(), liveDocument->projects.end(), file);
    int index = static_cast<int>(found - liveDocument->projects.begin());
    if (found == liveDocument->projects.end()) {
        liveDocument->projects.push_back(file);
        index = static_cast<int>(liveDocument->projects.size()) - 1;
    }
    liveDocument->itemProjects[id] = index;
    liveDocument->active = index;
    live::put(liveDocument->interfaceState, "currentItem", id);
    liveUndo.clearUndoHistory();
    liveShowEditing = true;
    updateLiveDirty();
    ++liveUiRevision;
    selectedTrack.reset();
    selectedClip.reset();
    liveEmptyRevision.reset();
    refresh(true);
    reconnectDevice(session);
}
} // namespace ui

namespace ui {
namespace {
juce::String addPlaybackChannel(juce::var &state, const juce::String &name) {
    return live::addChannel(state, "Playback", name);
}
void ensurePlaybackChannel(juce::var &state) {
    for (const auto &channel : *state["channels"].getArray())
        if (channel["type"].toString() == "Playback")
            return;
    addPlaybackChannel(state, "Backing");
}
} // namespace
void Desktop::addLivePlaybackStems(const juce::String &id,const juce::Array<juce::File> &files,
                                    const juce::String &preferredChannel) {
    if (!liveDocument || !live::find(liveDocument->interfaceState,"items",id).isObject())
        throw std::runtime_error("Select a Live item first");
    if (app.recording())throw std::runtime_error("Stop recording before changing stems");
    if(files.isEmpty())return;
    for(const auto &file:files)
        if(!file.existsAsFile() || !file.hasFileExtension("wav"))
            throw std::runtime_error("Select existing WAV files");
    auto media=live::beginOwnedMedia(*liveDocument,liveFile);
    juce::String selected;
    editLiveInterface("Add Playback stems",[&](auto &state) {
        ensurePlaybackChannel(state);
        const auto primary=live::playbackChannelId(state,juce::var());
        selected=live::find(state,"channels",preferredChannel)["type"].toString()=="Playback"?
            preferredChannel:primary;
        live::ensureIndependentPlaybackTarget(state,id,selected);
        const auto existing=live::playbackRows(state,id);
        if(existing.size()+static_cast<std::size_t>(files.size())>32)
            throw std::runtime_error("Playback supports up to 32 stems");
        const auto childOnly=live::playbackGroupHasExplicitChildren(state,selected)&&!live::hasPlaybackGroupWav(state,selected);
        std::set<juce::String> used;
        for(const auto &row:existing)used.insert(live::playbackChannelId(state,row));
        for(const auto &file:files) {
            juce::String target;
            if(!childOnly&&!used.contains(selected))target=selected;
            if(target.isEmpty())
                for(const auto &channel:*state["channels"].getArray()) {
                    if(channel["type"].toString()!="Playback" ||
                       used.contains(channel["id"].toString()) ||
                       static_cast<bool>(channel["playbackIndependent"]))continue;
                    const auto parent=channel["playbackParent"].toString();
                    if(childOnly&&(parent!=selected||!live::playbackSlotFree(state,id,channel["id"].toString())))continue;
                    if(parent.isNotEmpty() && parent!=selected)continue;
                    if(parent.isEmpty() && selected!=primary)continue;
                    target=channel["id"].toString();break;
                }
            if(target.isEmpty()) {
                target=addPlaybackChannel(state,file.getFileNameWithoutExtension());
                auto created=live::find(state,"channels",target);
                live::put(created,"playbackParent",selected);
            }
            // A primary lane cannot become a child of a separate Playback group.
            if(target==primary && selected!=primary && used.contains(selected))
                throw std::runtime_error("Invalid Playback group channel");
            const auto owned=media?media->own(file,state,id):file;
            live::bindPlaybackSource(state,id,target,owned.getFullPathName(),false);
            used.insert(target);
        }
    });
    if(media)media->commit();
    if(selected.isNotEmpty())livePlaybackSelectedChannel=selected;
    syncLivePlayback();
}
void Desktop::importLivePlaybackStem(const juce::String& item,const juce::String& channel,const juce::File& file) {
    if(!liveDocument||item.isEmpty()||liveDocument->interfaceState["currentItem"].toString()!=item)
        throw std::runtime_error("Select the Item again before loading this WAV");
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop Playback before loading a stem WAV");
    const auto& state=liveDocument->interfaceState;
    if(live::explicitPlaybackStemGroup(state,channel).isEmpty())
        throw std::runtime_error("Choose a stem channel");
    if(!live::playbackSlotFree(state,item,channel))
        throw std::runtime_error("This stem channel already contains audio or edits. Choose an empty stem channel.");
    attachLivePlayback(item,file,{},channel);
}
void Desktop::attachLivePlayback(const juce::String &id,const juce::File &file,
                                 const juce::String &stem,const juce::String &preferredChannel) {
    if (!liveDocument || !live::find(liveDocument->interfaceState,"items",id).isObject())
        throw std::runtime_error("Select a Live item first");
    if(app.recording())throw std::runtime_error("Stop recording before changing Playback");
    if(!file.existsAsFile() || !file.hasFileExtension("wav"))
        throw std::runtime_error("Select an existing WAV file");
    auto media=live::beginOwnedMedia(*liveDocument,liveFile);
    juce::String selected;
    editLiveInterface("Attach Playback WAV",[&](auto &state) {
        ensurePlaybackChannel(state);
        const auto requested=preferredChannel.isNotEmpty()?preferredChannel:stem;
        const auto primary=live::playbackChannelId(state,juce::var());
        if(requested.isNotEmpty() &&
           live::find(state,"channels",requested)["type"].toString()!="Playback")
            throw std::runtime_error("Playback channel was removed");
        selected=requested.isNotEmpty()?requested:primary;
        live::ensureIndependentPlaybackTarget(state,id,selected);
        const auto owned=media?media->own(file,state,id):file;
        auto existing=live::playbackStem(state,id,live::playbackStemForChannel(state,id,selected));
        if(existing.isObject()&&live::playbackChannelId(state,existing)==selected&&
           live::named(existing["exportedStemId"]))
            live::replaceExportedStemFile(state,id,existing,owned);
        else
            live::bindPlaybackSource(state,id,selected,owned.getFullPathName(),true);
    });
    if(media)media->commit();
    livePlaybackSelectedChannel=selected;
    livePlaybackStem=live::playbackStemForChannel(liveDocument->interfaceState,id,selected);
    invalidateLivePlayback(id);syncLivePlayback();
}
void Desktop::invalidateLivePlayback(const juce::String& id){
    ++liveSourceCheckEpoch; // Same-path source reload also invalidates open source editors/checks.
    // Choosing a WAV explicitly refreshes even a same-path preparation after an external edit.
    for (auto it = livePreparedItems.begin(); it != livePreparedItems.end();) {
        if (it->id == id) {
            app.cancel_playback(it->media);
            it = livePreparedItems.erase(it);
        } else
            ++it;
    }
    liveFailedPlaybackKey.clear();
    if (liveDocument->interfaceState["currentItem"].toString() == id)
        livePlaybackItem.clear();
    if (liveNextItem == id)
        liveNextKey.clear();
}
void Desktop::commitLiveRelink(const juce::String& item,const juce::String& stem,const juce::File& file){
    requireLiveRepair(item);
    if(!file.existsAsFile())throw std::runtime_error("Replacement WAV is missing");
    auto media=live::beginOwnedMedia(*liveDocument,liveFile);
    editLiveInterface("Relink Playback WAV",[&](auto& state){auto row=live::playbackStem(state,item,stem);
        if(!row.isObject())throw std::runtime_error("Playback source was removed");
        const auto owned=media?media->own(file,state,item):file;
        if(live::named(row["exportedStemId"]))live::replaceExportedStemFile(state,item,row,owned);
        else live::put(row,"file",owned.getFullPathName());
    });
    if(media)media->commit();
    invalidateLivePlayback(item);syncLivePlayback();
}

void Desktop::setLivePlaybackMix(double gain, bool mute, bool solo) {
    if (!liveDocument || !livePlaybackReady())
        throw std::runtime_error("Playback is not ready");
    setLivePlaybackStemMix(liveDocument->interfaceState["currentItem"].toString(), livePlaybackStem, gain, mute, solo);
}
void Desktop::setLivePlaybackStemMix(const juce::String &id, const juce::String &stem, double gain, bool mute, bool solo) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto row=live::playbackStem(liveDocument->interfaceState,id,stem);
    if(!row.isObject())throw std::runtime_error("Playback stem was removed");
    if(!std::isfinite(gain)||gain < -60.||gain > 12.)
        throw std::runtime_error("Invalid Playback stem level");
    const auto before=livePlaybackValues(row,false);
    const LivePlaybackScalarValues after{gain,mute,solo};
    if(sameLivePlaybackScalar(before,after,false)) {
        app.cancel_mix_preview();return;
    }
    liveShowEditing=true;liveTypingLabel.clear();
    liveUndo.beginNewTransaction("Playback stem mix");
    liveUndo.perform(new LivePlaybackScalarEdit(*this,id,stem,false,before,after));
    liveUndo.beginNewTransaction();
}
void Desktop::previewLivePlaybackStemMix(const juce::String &id,const juce::String &stem,
                                         double gain,bool mute,bool solo) {
    if(!liveDocument||!livePlaybackReady()||livePlaybackLoading||
       livePlaybackItem!=id||liveDocument->interfaceState["currentItem"].toString()!=id||
       !std::isfinite(gain)||gain < -60.||gain > 12.)return;
    const auto& state=liveDocument->interfaceState;
    const auto rows=live::playbackRows(state,id);
    const auto current=project();
    for(std::size_t i=0;i<rows.size()&&i<current->tracks.size();++i) {
        if((stem.isEmpty()&&i==0)||(i>0&&rows[i]["id"].toString()==stem)) {
            const live::PlaybackLevelOverride levelOverride{false,gain,mute,solo};
            const auto mix=live::playbackMix(state,id,rows[i],nullptr,&levelOverride);
            app.preview_mix(current->tracks[i].id,mix,current->master_gain);
            return;
        }
    }
}
void Desktop::setLivePlaybackStemsExpanded(bool expanded) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto prior=live::playbackExpanded(liveDocument->interfaceState);
    if(prior==expanded)return;
    setLivePresentation("stemsExpanded",expanded);
}
void Desktop::setLiveItemPlaybackGain(double gain) {
    if(liveDocument)setLiveItemPlaybackGainFor(liveDocument->interfaceState["currentItem"].toString(),gain);
}
void Desktop::setLiveItemPlaybackGainFor(const juce::String &id,double gain,const juce::String& group) {
    if(!liveDocument)return;
    const auto& state=liveDocument->interfaceState;
    const auto row=live::find(state,"items",id);
    if(!row.isObject())throw std::runtime_error("Playback item was removed");
    const auto target=group.isEmpty()?live::primaryPlaybackId(state):group;
    if(target.isEmpty() || live::find(state,"channels",target)["type"].toString()!="Playback" ||
       live::playbackGroupForChannel(state,id,target)!=target)
        throw std::runtime_error("Playback group was removed");
    if(!std::isfinite(gain)||gain < -60.||gain > 12.)
        throw std::runtime_error("Invalid Item Playback level");
    const auto before=livePlaybackValues(row,true,target);
    const LivePlaybackScalarValues after{gain,false,false};
    if(live::itemPlaybackGain(state,id,target)==gain) {
        app.cancel_mix_preview();return;
    }
    liveShowEditing=true;liveTypingLabel.clear();
    liveUndo.beginNewTransaction("Item Playback level");
    liveUndo.perform(new LivePlaybackScalarEdit(*this,id,target,true,before,after));
    liveUndo.beginNewTransaction();
}
void Desktop::previewLiveItemPlaybackGain(const juce::String& id,double gain,const juce::String& group) {
    if(!liveDocument||!livePlaybackReady()||livePlaybackLoading||
       livePlaybackItem!=id||liveDocument->interfaceState["currentItem"].toString()!=id||
       !std::isfinite(gain)||gain < -60.||gain > 12.)return;
    const auto& state=liveDocument->interfaceState;
    const auto rows=live::playbackRows(state,id);
    const auto current=project();
    const auto target=group.isEmpty()?live::primaryPlaybackId(state):group;
    if(target.isEmpty() || live::find(state,"channels",target)["type"].toString()!="Playback" ||
       live::playbackGroupForChannel(state,id,target)!=target)return;
    const live::PlaybackLevelOverride levelOverride{true,gain,false,false,target};
    std::vector<std::pair<mrs::Id,mrs::Track::Mix>> mixes;
    for(std::size_t i=0;i<rows.size()&&i<current->tracks.size();++i)
        mixes.emplace_back(current->tracks[i].id,live::playbackMix(state,id,rows[i],nullptr,&levelOverride));
    if(!mixes.empty())app.preview_mixes(mixes,current->master_gain);
}
std::optional<mrs::Id> Desktop::liveInputTrack(const juce::String& channel) const {
    if(channel.isEmpty()) return liveChannelTracks.empty()?std::nullopt:std::optional<mrs::Id>{liveChannelTracks.begin()->second};
    const auto at=liveChannelTracks.find(channel);
    return at==liveChannelTracks.end()?std::nullopt:std::optional<mrs::Id>{at->second};
}
std::vector<mrs::Id> Desktop::liveInputTracks() const {
    std::vector<mrs::Id> result;
    // Match actual Core tail order, independently of map ordering.
    for(const auto& track:project()->tracks)
        for(const auto& [channel,id]:liveChannelTracks) if(track.id==id) {result.push_back(id);break;}
    return result;
}
namespace {
void stampLivePorts(Desktop& owner,juce::var& profile) {
    const auto inputs=owner.app.input_names();const auto outputs=owner.app.output_names();
    const int input=static_cast<int>(profile["input"]);
    if(static_cast<bool>(profile["stereo"]) && input>=0 && static_cast<std::size_t>(input+1)<inputs.size())
        live::put(profile,"inputRightName",juce::String::fromUTF8(inputs[static_cast<std::size_t>(input+1)].c_str()));
    juce::Array<juce::var> names;
    for(const auto& port:*profile["outputs"].getArray()) {
        const int index=static_cast<int>(port);
        if(index<0 || static_cast<std::size_t>(index)>=outputs.size())throw std::runtime_error("Channel output unavailable");
        names.add(juce::String::fromUTF8(outputs[static_cast<std::size_t>(index)].c_str()));
    }
    live::put(profile,"outputNames",names);
}
juce::String inputChannel(Desktop& owner,juce::String channel) {
    if(!owner.liveDocument || !owner.liveDocument->projects.empty() || (!owner.standaloneLive && !owner.testing))
        throw std::runtime_error("Live channels require the standalone MR Live show");
    if(channel.isEmpty()) for(const auto& row:*owner.liveDocument->interfaceState["channels"].getArray())
        if(row["type"].toString()!="Playback") {channel=row["id"].toString();break;}
    const auto row=live::find(owner.liveDocument->interfaceState,"channels",channel);
    if(!row.isObject() || row["type"].toString()=="Playback")
        throw std::runtime_error("Choose a non-Playback show channel");
    return channel;
}
mrs::Track liveTrack(const juce::var& state,const juce::String& channel,const mrs::Id& id) {
    const auto row=live::find(state,"channels",channel);
    const auto profile=live::decodeLiveInputProfile(row["liveInput"]);
    mrs::Track track{id,row["name"].toString().toStdString(),profile.instrument?mrs::TrackKind::instrument:mrs::TrackKind::audio,{}};
    track.midi_input=profile.midiInput.toStdString();track.midi_channel=profile.midiChannel;
    const auto monitoring=live::liveAutomaticMonitor(profile);
    track.input_monitor=monitoring.audio;track.midi_monitor=monitoring.midi;
    // .mrlive Instrument descriptors keep input=-1; Core non-audio tracks
    // require input=-2. Always project the saved role onto Core semantics.
    track.input=live::liveCoreTrackInput(profile);track.input_stereo=profile.stereo;track.hardware_outputs=profile.outputs;
    track.inserts=profile.inserts;
    // Show mixer is the sole authority; old A1 profile.mix remains readable.
    track.mix.gain=static_cast<float>(std::pow(10.,static_cast<double>(row["gain"])/20.));
    track.mix.pan=static_cast<float>(live::channelPan(row));
    track.mix.mute=static_cast<bool>(row["mute"]);track.mix.solo=static_cast<bool>(row["solo"]);
    return track;
}
void validateLiveRole(const juce::var& row,const live::LiveInputLoaded& profile) {
    const auto kind=row["type"].toString();
    if(kind=="Instrument"&&!profile.instrument)
        throw std::runtime_error("Legacy Instrument audio profile: explicitly convert this channel to Player");
    if((kind=="Player"||kind=="Audio")&&profile.instrument)
        throw std::runtime_error("VSTi / MIDI input requires an Instrument channel");
    if(kind!="Instrument"&&kind!="Player"&&kind!="Audio")
        throw std::runtime_error("Playback cannot have a Live Input");
}
void validateLivePluginClasses(const Desktop& owner,const live::LiveInputLoaded& profile) {
    if(profile.instrument && !profile.inserts.empty() && profile.inserts.front().kind!=mrs::InsertKind::vst3)
        throw std::runtime_error("Instrument slot must contain a VST3 instrument");
    for(std::size_t i=0;i<profile.inserts.size();++i) {
        const auto& fx=profile.inserts[i];
        if(fx.kind!=mrs::InsertKind::vst3)continue; // Native gain processors are audio FX.
        const auto* entry=live::findPluginClass(owner.catalog,fx.plugin_path,fx.class_id);
        if(!entry || !entry->instrument.has_value())
            throw std::runtime_error("VST3 class type unavailable in catalog; rescan plugins before assigning or monitoring");
        if(*entry->instrument!=(profile.instrument && i==0))
            throw std::runtime_error("VST3 instrument belongs in the first Instrument slot; audio channels/FX accept effects only");
    }
}
void validateLiveHardware(Desktop& owner,const live::LiveInputLoaded& profile) {
    validateLivePluginClasses(owner,profile);
    if(owner.app.audio_name()=="Offline clock (no sound)" || owner.app.audio_name()=="Disconnected" || !owner.app.audio_running())
        throw std::runtime_error("Connect the intended audio device in Audio settings");
    if(profile.device!=juce::String::fromUTF8(owner.app.audio_name().c_str()))
        throw std::runtime_error("Saved audio device is unavailable; explicitly select a new input");
    if(profile.instrument) {
        if(profile.inserts.empty())throw std::runtime_error("Choose a VST3 instrument on the channel first");
        if(profile.midiInput.isNotEmpty()) {
            const auto ports=mrs::desktop::MidiInputs::ports();
            if(std::none_of(ports.begin(),ports.end(),[&](const auto& port){return port.id==profile.midiInput.toStdString();}))
                throw std::runtime_error("Saved MIDI input is unavailable; select a connected port");
        }
    }
    const auto inputs=owner.app.input_names();
    if(!profile.instrument && (profile.input<0 || static_cast<std::size_t>(profile.input)>=inputs.size() ||
       (profile.stereo && static_cast<std::size_t>(profile.input+1)>=inputs.size()) ||
       juce::String::fromUTF8(inputs[static_cast<std::size_t>(profile.input)].c_str())!=profile.name))
        throw std::runtime_error("Saved physical input is unavailable or its name changed");
    if(profile.stereo && profile.rightName.isNotEmpty() &&
       juce::String::fromUTF8(inputs.at(static_cast<std::size_t>(profile.input+1)).c_str())!=profile.rightName)
        throw std::runtime_error("Saved stereo partner name changed; explicitly select the intended pair");
    const auto outputs=owner.app.output_names();
    for(std::size_t i=0;i<profile.outputNames.size();++i) {
        const auto port=static_cast<std::size_t>(profile.outputs[i]);
        if(port>=outputs.size() || juce::String::fromUTF8(outputs[port].c_str())!=profile.outputNames[i])
            throw std::runtime_error("Saved output name changed; explicitly select the intended output");
    }
    for(const auto& fx:profile.inserts)
        if(fx.kind==mrs::InsertKind::vst3 && !juce::File(juce::String::fromUTF8(fx.plugin_path.c_str())).exists())
            throw std::runtime_error("Saved VST3 module is missing; channel settings are retained");
}
}
void Desktop::captureLiveInputs(juce::var& state) {
    if(!liveChannelTracks.empty()) {
        app.poll();
        if(app.live_insert_switch_state()==mrs::desktop::Application::LiveInsertSwitchState::pending)
            throw std::runtime_error("Finish the instrument switch before capturing the channel");
    }
    const auto snapshot=project();
    for(const auto& [channel,id]:liveChannelTracks) {
        const auto at=std::find_if(snapshot->tracks.begin(),snapshot->tracks.end(),[&](const auto& t){return t.id==id;});
        if(at==snapshot->tracks.end())throw std::runtime_error("Live channel Core track is missing");
        auto row=live::find(state,"channels",channel);if(!row.isObject())continue;
        const auto saved=live::decodeLiveInputProfile(row["liveInput"]);
        std::vector<mrs::NativeInsert> captured;
        for(const auto& fx:at->inserts)captured.push_back(app.capture_insert(id,fx.id));
        auto profile=live::liveInputProfile(*at,saved.name,saved.device,captured);
        const auto prior=row["liveInput"];
        if(!prior["inputRightName"].isVoid())live::put(profile,"inputRightName",prior["inputRightName"].clone());
        if(live::canonical(prior["outputs"])==live::canonical(profile["outputs"])) {
            if(!prior["outputNames"].isVoid())live::put(profile,"outputNames",prior["outputNames"].clone());
        } else {
            if(saved.device!=juce::String::fromUTF8(app.audio_name().c_str()))throw std::runtime_error("Cannot capture changed routes from a different audio device");
            stampLivePorts(*this,profile);
        }
        live::put(row,"liveInput",profile);
    }
}
void Desktop::reconcileLiveInputs(const juce::var& state,bool explicitParameters) {
    if(liveChannelTracks.empty())return;
    const auto snapshot=project();auto channelTracks=liveChannelTracks;
    std::vector<mrs::Track> tracks;
    bool changed=false;
    for(const auto& [channel,id]:liveChannelTracks) {
        const auto row=live::find(state,"channels",channel);
        const auto old=live::find(liveDocument->interfaceState,"channels",channel);
        const auto at=std::find_if(snapshot->tracks.begin(),snapshot->tracks.end(),[&](const auto& t){return t.id==id;});
        if(at==snapshot->tracks.end())throw std::runtime_error("Live channel Core track is missing");
        if(!row.isObject() || !row["liveInput"].isObject()) {channelTracks.erase(channel);changed=true;continue;}
        if(live::sameShowValue(row["liveInput"],old["liveInput"])) {
            tracks.push_back(*at); // mix is updated separately without rebuilding DSP
            continue;
        }
        const auto profile=live::decodeLiveInputProfile(row["liveInput"]);
        validateLiveRole(row,profile);
        if(profile.instrument && profile.inserts.empty()) {channelTracks.erase(channel);changed=true;continue;}
        validateLiveHardware(*this,profile);
        auto track=liveTrack(state,channel,id);
        const auto monitoring=live::liveAutomaticMonitor(profile);
        track.input_monitor=monitoring.audio;track.midi_monitor=monitoring.midi;
        tracks.push_back(std::move(track));changed=true;
    }
    if(changed) {
        if(livePendingItem.isNotEmpty() || livePlaybackLoading)throw std::runtime_error("Finish the item transition first");
        closeEditors();app.update_live_channels(liveInputTracks(),std::move(tracks),explicitParameters);liveChannelTracks=std::move(channelTracks);
        std::erase_if(liveLoadedPatches,[&](const auto& entry){
            const auto track=liveInputTrack(entry.first);
            return !track || app.insert_runtime_identity(track)!=entry.second.runtimeIdentity;
        });
    }
}
void Desktop::convertLegacyLiveInstrument(const juce::String& requested) {
    const auto channel=inputChannel(*this,requested);
    if(app.recording() || app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop playback before converting a Live channel");
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    if(row["type"].toString()!="Instrument" || !row["liveInput"].isObject() ||
       live::decodeLiveInputProfile(row["liveInput"]).instrument)
        throw std::runtime_error("Only legacy Instrument channels with audio profiles can be converted");
    // Change the role only. Stable channel ID, item/patch associations, mix,
    // physical input and VST3 descriptors are preserved by the show Undo transaction.
    editLiveInterface("Convert legacy Instrument audio to Player",[&](auto& state) {
        live::put(live::require(state,"channels",channel),"type","Player");
    },false,true);
}
void Desktop::setLiveChannelOutputs(const juce::String& requested,const std::vector<int>& outputs) {
    const auto channel=inputChannel(*this,requested);
    const auto profile=live::find(liveDocument->interfaceState,"channels",channel)["liveInput"];
    if(!profile.isObject())throw std::runtime_error("Choose a channel input first");
    juce::Array<juce::var> ports,names;
    const auto active=app.active_outputs();const auto labels=app.output_names();
    if(outputs.size()>2)throw std::runtime_error("Choose a mono or stereo output");
    std::set<int> unique;
    for(int port:outputs){
        if(!unique.insert(port).second||port<0||static_cast<std::size_t>(port)>=labels.size()||
           std::find(active.begin(),active.end(),port)==active.end())
            throw std::runtime_error("Enable the intended physical output in Audio settings first");
        ports.add(port);names.add(juce::String::fromUTF8(labels[static_cast<std::size_t>(port)].c_str()));
    }
    const auto& state=liveDocument->interfaceState;
    performLiveValuePatches("Channel output",{
        live::valuePatch(state,{"channels",live::EditStep::id(channel),"liveInput","outputs"},ports),
        live::valuePatch(state,{"channels",live::EditStep::id(channel),"liveInput","outputNames"},names)},
        live::EditImpact::routes|live::EditImpact::paint);
}
namespace {
void applyLocalRuntime(Desktop& owner,const juce::var& next,live::EditImpact impact) {
    if(live::affects(impact,live::EditImpact::setlistOrder)&&owner.liveAutoToken&&
       live::nextPerformanceEntry(next,owner.liveCurrentEntry)["id"].toString()!=owner.liveAutoEntry){
        if(!owner.app.cancel_staged_playback()||owner.app.playback_token()==owner.liveAutoToken)
            throw std::runtime_error("Item transition in progress; retry the Setlist edit after it completes");
        owner.liveAutoKey.clear();owner.liveAutoToken=0;
    }
    if(live::affects(impact,live::EditImpact::regions))validatePlaybackEdit(owner,next);
    if(live::affects(impact,live::EditImpact::performance)){
        const auto& before=owner.liveDocument->interfaceState;
        const auto change=live::validatePerformanceModeChange(before,next);
        if(change.effective&&change.item==before["currentItem"].toString()&&
           (owner.app.recording()||owner.app.engine()->state().playback==mrs::PlaybackState::playing))
            throw std::runtime_error("Pause or stop before changing active performance modes");
        const auto projection=live::musicalProjection(live::musicalVersion(next,change.item));
        (void)live::preparePerformancePlan(next,change.item,projection.time,projection.sections,owner.project()->sample_rate,0.);
        if(owner.liveAutoToken&&((change.effective&&change.item==owner.liveAutoItem)||
           live::nextPerformanceEntry(next,owner.liveCurrentEntry)["id"].toString()!=owner.liveAutoEntry)){
            if(!owner.app.cancel_staged_playback()||owner.app.playback_token()==owner.liveAutoToken)
                throw std::runtime_error("Item transition in progress; retry the edit after it completes");
            owner.liveAutoKey.clear();owner.liveAutoToken=0;
        }
    }
    if(live::affects(impact,live::EditImpact::musical)) {
        validateMusicalEdit(owner,next);
        validatePlaybackEdit(owner,next);
    }
    if(live::affects(impact,live::EditImpact::extent)) {
        const auto current=next["currentItem"].toString();
        const auto projection=live::musicalProjection(live::musicalVersion(next,current));
        (void)live::preparePerformancePlan(next,current,projection.time,projection.sections,owner.project()->sample_rate,
                                         live::performanceEndBars(next,current,0.));
        validatePlaybackEdit(owner,next);
    }
    if(!live::affects(impact,live::EditImpact::routes))return;
    if(owner.app.recording()||owner.app.engine()->state().playback==mrs::PlaybackState::playing||
       owner.livePendingItem.isNotEmpty()||owner.livePlaybackLoading)
        throw std::runtime_error("Pause or stop and finish the item transition before routing audio");
    const auto& before=owner.liveDocument->interfaceState;
    const auto active=owner.app.active_outputs();const auto names=owner.app.output_names();
    // A route command changes exactly one channel. Preflight all descriptors
    // before publishing Core state; Undo uses the same device/name checks.
    juce::String changed;std::vector<int> ports;
    for(const auto& row:*next["channels"].getArray()) {
        const auto id=row["id"].toString();const auto profile=row["liveInput"];
        const auto old=live::find(before,"channels",id)["liveInput"];
        if(live::sameShowValue(old["outputs"],profile["outputs"])&&
           live::sameShowValue(old["outputNames"],profile["outputNames"]))continue;
        if(changed.isNotEmpty())throw std::runtime_error("Only one channel route can change at once");
        changed=id;
        if(!profile.isObject()||profile["deviceName"].toString()!=juce::String::fromUTF8(owner.app.audio_name().c_str()))
            throw std::runtime_error("Saved audio device unavailable; reconnect it before routing");
        if(!profile["outputs"].isArray()||profile["outputs"].size()>2||
           (!profile["outputNames"].isVoid()&&(!profile["outputNames"].isArray()||profile["outputNames"].size()!=profile["outputs"].size())))
            throw std::runtime_error("Invalid saved output route");
        for(int i=0;i<profile["outputs"].size();++i){
            const int port=static_cast<int>(profile["outputs"][i]);
            if(port<0||static_cast<std::size_t>(port)>=names.size()||std::find(active.begin(),active.end(),port)==active.end()||
               (!profile["outputNames"].isVoid()&&profile["outputNames"][i].toString()!=juce::String::fromUTF8(names[static_cast<std::size_t>(port)].c_str())))
                throw std::runtime_error("Saved output unavailable or renamed; reconnect the intended device");
            ports.push_back(port);
        }
    }
    if(changed.isEmpty())return;
    if(const auto at=owner.liveChannelTracks.find(changed);at!=owner.liveChannelTracks.end())
        owner.app.set_live_hardware_output(at->second,ports);
}
}
void Desktop::configureLiveInput(const juce::String& requested,int input,bool stereo,const std::vector<int>& outputs) {
    const auto channel=inputChannel(*this,requested);
    if(live::find(liveDocument->interfaceState,"channels",channel)["type"].toString()=="Instrument")
        throw std::runtime_error("Instrument uses MIDI / VSTi, not a physical audio input; convert legacy audio to Player");
    // A new physical assignment is not a saved descriptor restore: require
    // a running hardware device before mutating the show. The offline clock
    // can expose placeholder names but must never create a live route.
    if(!app.audio_running() || app.audio_name()=="Offline clock (no sound)" ||
       app.audio_name()=="Disconnected")
        throw std::runtime_error("Connect the intended audio device before selecting a physical input");
    const auto names=app.input_names();
    if(input<0 || static_cast<std::size_t>(input)>=names.size() ||
       (stereo && static_cast<std::size_t>(input+1)>=names.size()))
        throw std::runtime_error("Selected physical mono/stereo input is unavailable");
    auto draft=liveDocument->interfaceState.clone();captureLiveInputs(draft);
    const auto row=live::find(draft,"channels",channel);
    auto track=mrs::Track{mrs::Id{"live-input-"+channel.toStdString()},row["name"].toString().toStdString(),mrs::TrackKind::audio,{}};
    track.input=input;track.input_stereo=stereo;track.hardware_outputs=outputs;
    if(row["liveInput"].isObject()) {const auto saved=live::decodeLiveInputProfile(row["liveInput"]);if(!saved.instrument)track.inserts=saved.inserts;}
    auto profile=live::liveInputProfile(track,juce::String::fromUTF8(names[static_cast<std::size_t>(input)].c_str()),
        juce::String::fromUTF8(app.audio_name().c_str()),track.inserts);
    stampLivePorts(*this,profile);
    editLiveInterface("Channel audio input / output",[&](auto& state){
        live::put(live::require(state,"channels",channel),"liveInput",profile);
    },false,true);
    liveLoadedPatches.erase(channel);
    syncAutomaticLiveMonitoring();
}
void Desktop::configureLiveMidi(const juce::String& requested,const juce::String& port,int midiChannel,const std::vector<int>& outputs) {
    const auto channel=inputChannel(*this,requested);
    const auto current=live::find(liveDocument->interfaceState,"channels",channel);
    if(current["type"].toString()!="Instrument")
        throw std::runtime_error("MIDI / VSTi requires an Instrument channel");
    if(current["liveInput"].isObject() && !live::decodeLiveInputProfile(current["liveInput"]).instrument)
        throw std::runtime_error("Legacy Instrument audio profile is preserved; convert to Player before choosing MIDI");
    auto draft=liveDocument->interfaceState.clone();captureLiveInputs(draft);
    const auto row=live::find(draft,"channels",channel);
    mrs::Track track{mrs::Id{"live-input-"+channel.toStdString()},row["name"].toString().toStdString(),mrs::TrackKind::instrument,{}};
    track.input=-1;track.midi_input=port.toStdString();track.midi_channel=midiChannel;track.hardware_outputs=outputs;
    if(row["liveInput"].isObject()) {
        const auto saved=live::decodeLiveInputProfile(row["liveInput"]);
        if(saved.instrument)track.inserts=saved.inserts;
    }
    if(midiChannel < -1 || midiChannel>15)throw std::runtime_error("Invalid MIDI channel");
    juce::String name;for(const auto& p:mrs::desktop::MidiInputs::ports())if(p.id==track.midi_input)name=juce::String::fromUTF8(p.name.c_str());
    auto profile=live::liveInputProfile(track,name,juce::String::fromUTF8(app.audio_name().c_str()),track.inserts);
    stampLivePorts(*this,profile);
    editLiveInterface("Channel MIDI input / output",[&](auto& state){live::put(live::require(state,"channels",channel),"liveInput",profile);},false,true);
    liveLoadedPatches.erase(channel);
    syncAutomaticLiveMonitoring();
}
void Desktop::setLiveInputEffects(const juce::String& requested,std::vector<mrs::NativeInsert> effects) {
    const auto channel=inputChannel(*this,requested);
    auto original=live::decodeLiveInputProfile(live::find(liveDocument->interfaceState,"channels",channel)["liveInput"]);
    if(const auto* chain=liveRuntimeInserts(channel,*project()))original.inserts=*chain;
    auto draft=liveDocument->interfaceState.clone();captureLiveInputs(draft);
    auto row=live::find(draft,"channels",channel);
    const auto saved=live::decodeLiveInputProfile(row["liveInput"]);
    validateLiveRole(row,saved);
    auto forValidation=saved;
    forValidation.inserts=effects;
    validateLivePluginClasses(*this,forValidation); // Backend enforcement, not just menu filtering.
    live::retainCapturedPluginState(effects,original.inserts,saved.inserts);
    auto track=liveTrack(draft,channel,mrs::Id{"live-input-"+channel.toStdString()});
    auto profile=live::liveInputProfile(track,saved.name,saved.device,effects);
    for(const auto* key:{"inputRightName","outputNames"})if(!row["liveInput"][key].isVoid())live::put(profile,key,row["liveInput"][key].clone());
    editLiveInterface("Channel effect chain",[&](auto& state){live::put(live::require(state,"channels",channel),"liveInput",profile);},false,true);
    liveLoadedPatches.erase(channel);
    syncAutomaticLiveMonitoring();
}
void Desktop::captureLiveChannelPatch(const juce::String& requested,const juce::String& name,
                                       const juce::String& colour,const juce::String& itemId,
                                       double preferredBar) {
    const auto channel=inputChannel(*this,requested);
    if(!live::patchColour(colour))throw std::runtime_error("Invalid channel patch colour");
    if(app.recording() || app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop playback before capturing a channel patch");
    if(livePendingItem.isNotEmpty() || livePlaybackLoading)
        throw std::runtime_error("Finish the item transition before capturing a channel patch");
    if(!liveInputTrack(channel))
        throw std::runtime_error("Activate the channel input before capturing its chain");
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    if(!row["liveInput"].isObject())
        throw std::runtime_error("Configure the channel input first");
    // Baseline values are reference metadata, never inserted into the opaque
    // component/controller state restoration path.
    // Capture actual Core/host insert states, not a stale persisted Live Input.
    const auto captured=captureLiveChannelInserts(channel);
    const auto exposed=live::encodeLivePatchParameterBaseline(
        captureLiveChannelInserts(channel,true));
    editLiveInterface("Capture channel patch",[&](auto& state){
        auto& target=live::require(state,"channels",channel);
        if(!target["liveInput"].isObject())
            throw std::runtime_error("Configure the channel input first");
        const auto id=live::addChannelPatch(state,target,captured,name,colour);
        auto& patch=live::require(target,"patches",id);
        live::put(patch,"parameterBaseline",exposed.clone());
        const auto defaultId=live::createDefaultSubPatch(patch,colour);
        if(itemId.isNotEmpty()) {
            auto& item=live::require(state,"items",itemId);
            auto& tracks=live::array(item,"tracks");
            juce::var* track=nullptr;
            for(auto& entry:tracks)
                if(entry["channelId"].toString()==channel){track=&entry;break;}
            if(track==nullptr) {
                auto row=live::object();
                live::put(row,"id",live::freshId());
                live::put(row,"channelId",channel);
                live::put(row,"spans",live::object());
                live::put(row,"patchOrder",juce::var(juce::Array<juce::var>{}));
                tracks.add(row);
                track=&tracks.getReference(tracks.size()-1);
            }
            const auto original=(*track)["spans"];
            const auto bars=static_cast<double>(item["bars"]);
            auto next=preferredBar>=0.?
                live::addedPatchSpanAt(original,bars,id,preferredBar,live::newPatchBlockBars):
                live::addedPatchSpan(original,bars,id,live::newPatchBlockBars);
            auto span=next[juce::Identifier(id)].clone();
            if(!span.isObject())throw std::runtime_error("No free space for a new Patch");
            span=live::fullDefaultSubPatchSpan(span,defaultId);
            live::put(next,juce::Identifier(id),span);
            live::put(*track,"spans",next);
            auto order=(*track)["patchOrder"].isArray()?(*track)["patchOrder"].clone():
                juce::var(juce::Array<juce::var>{});
            order.getArray()->add(id);
            live::put(*track,"patchOrder",order);
        }
    },false,true);
}
void Desktop::applyLiveChannelPatch(const juce::String& requested,const juce::String& patchId,
                                    const juce::String& subPatchId,bool assignItemDefault) {
    const auto channel=inputChannel(*this,requested);
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto patch=live::find(row,"patches",patchId);
    if(!patch.isObject())throw std::runtime_error("Choose a patch from the channel library");
    const auto subPatch=subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",subPatchId);
    if(subPatchId.isNotEmpty()&&!subPatch.isObject())
        throw std::runtime_error("Choose a sub-patch from the channel library");
    if(!liveInputTrack(channel))
        throw std::runtime_error("Activate the channel input before applying a patch");
    if(app.recording() || app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Pause or stop before changing the channel chain");
    if(livePendingItem.isNotEmpty() || livePlaybackLoading)
        throw std::runtime_error("Finish the item transition before changing the channel chain");
    // Decoding validates the captured state against the shared blob store; the
    // applied profile keeps the show-owned input, device, mix and outputs.
    // #289 B: a selected sub-patch contributes its same-chain state variant.
    const auto inserts=live::completeLiveSubPatchInserts(liveDocument->interfaceState,patch,subPatch);
    auto draft=liveDocument->interfaceState.clone();captureLiveInputs(draft);
    auto draftChannel=live::find(draft,"channels",channel);
    if(!draftChannel["liveInput"].isObject())
        throw std::runtime_error("Configure the channel input first");
    const auto saved=live::decodeLiveInputProfile(draftChannel["liveInput"]);
    validateLiveRole(draftChannel,saved);
    auto forValidation=saved;
    forValidation.inserts=inserts;
    validateLivePluginClasses(*this,forValidation);
    auto track=liveTrack(draft,channel,mrs::Id{"live-input-"+channel.toStdString()});
    auto updated=live::liveInputProfile(track,saved.name,saved.device,inserts);
    for(const auto* key:{"inputRightName","outputNames"})
        if(!draftChannel["liveInput"][key].isVoid())
            live::put(updated,key,draftChannel["liveInput"][key].clone());
    const auto itemId=liveDocument->interfaceState["currentItem"].toString();
    // The authored profile can already equal this patch while performance
    // has projected a different chain. An explicit editor load must reset
    // the running channel even when the show edit itself is a no-op.
    if(!assignItemDefault&&live::sameShowValue(row["liveInput"],updated)) {
        const auto snapshot=project();
        if(const auto* active=liveRuntimeInserts(channel,*snapshot);active&&*active!=inserts) {
            const auto owners=liveInputTracks();
            std::vector<mrs::Track> channels;
            for(const auto& owned:snapshot->tracks)
                if(std::find(owners.begin(),owners.end(),owned.id)!=owners.end()) {
                    auto configured=owned;
                    if(owned.id==*liveInputTrack(channel))configured.inserts=inserts;
                    channels.push_back(std::move(configured));
                }
            closeEditors();
            app.update_live_channels(owners,std::move(channels),subPatch["overrides"].isArray());
        }
    }
    liveStoppedInstrumentTargets.erase(channel);
    editLiveInterface(assignItemDefault?"Apply channel patch":"Load Patch for editing",
        [&](auto& state){
            live::commitLoadedPatchToShow(state,channel,updated,itemId,patchId,
                                          subPatchId,assignItemDefault);
        },false,true,subPatch["overrides"].isArray());
    liveLoadedPatches[channel]={itemId,patchId,subPatchId,app.insert_runtime_identity(liveInputTrack(channel)),live::opaqueSubPatch(subPatch)};
    syncLiveInstrumentOutputs();
    syncAutomaticLiveMonitoring();
}
void Desktop::loadLiveChannelPatch(const juce::String& requested,const juce::String& patchId,
                                   const juce::String& subPatchId) {
    const auto channel=inputChannel(*this,requested);
    const auto loaded=liveLoadedPatches.find(channel);
    if(subPatchId.isNotEmpty() && loaded!=liveLoadedPatches.end() &&
       loaded->second.patchId==patchId &&
       loaded->second.itemId==liveDocument->interfaceState["currentItem"].toString()) {
        applyLiveChannelSubPatch(channel,patchId,subPatchId);return;
    }
    applyLiveChannelPatch(channel,patchId,subPatchId,false);
}
// At Stop an explicit Timeline selection can load its VST3 sound. Musical
// scheduling while playing is strictly a separate #375 responsibility.
void Desktop::loadStoppedLiveTimelinePatch(const juce::String& channel,
                                           const juce::String& itemId,double atBar) {
    if(!liveDocument ||
       liveDocument->interfaceState["currentItem"].toString()!=itemId ||
       app.recording() ||
       app.engine()->state().playback!=mrs::PlaybackState::stopped)
        return;
    liveRackTimelineAnchors.erase(channel);
    const auto selected=live::timelinePatchAtBar(
        liveDocument->interfaceState,itemId,channel,atBar);
    if(selected.patchId.isEmpty()){liveStoppedInstrumentTargets.erase(channel);return;}
    if(usesLiveInstrumentPool(itemId,channel)) {
        liveStoppedInstrumentTargets[channel]={itemId,atBar};
        return;
    }
    const auto loaded=liveLoadedPatches.find(channel);
    if(loaded!=liveLoadedPatches.end()&&loaded->second.itemId==itemId&&
       loaded->second.patchId==selected.patchId&&
       app.insert_runtime_identity(liveInputTrack(channel))==loaded->second.runtimeIdentity) {
        // Seeking within the same sound is a pure playhead operation, including
        // after editing a knob. Only explicit reselection reapplies saved values.
        if(loaded->second.subPatchId==selected.subPatchId)return;
        const auto patch=live::find(live::find(liveDocument->interfaceState,"channels",channel),"patches",selected.patchId);
        const auto sub=live::find(patch,"subPatches",selected.subPatchId);
        if(loaded->second.opaqueState||live::opaqueSubPatch(sub)) {
            livePreloadError="Patch: Snapshot requires explicit selection at Stop";return;
        }
        applyLiveChannelSubPatch(channel,selected.patchId,selected.subPatchId,{}, {},false);return;
    }
    loadLiveChannelPatch(channel,selected.patchId,selected.subPatchId);
}
void Desktop::loadStoppedLiveTimelinePatches(const juce::String& itemId,double atBar) {
    if(!liveDocument || app.recording() ||
       app.engine()->state().playback!=mrs::PlaybackState::stopped ||
       liveDocument->interfaceState["currentItem"].toString()!=itemId)return;
    if(livePreloadError.startsWith("Patch: "))livePreloadError.clear();
    // UI/control thread only. Copy IDs because loading may reconcile runtime tracks.
    std::vector<juce::String> channels;
    for(const auto& entry:liveChannelTracks)channels.push_back(entry.first);
    for(const auto& channel:channels) {
        try { loadStoppedLiveTimelinePatch(channel,itemId,atBar); }
        catch(const std::exception& error) {
            livePreloadError="Patch: "+juce::String::fromUTF8(error.what());
        }
    }
}
bool Desktop::livePatchLoadedForEditing(const juce::String& channel,
                                        const juce::String& patchId,
                                        const juce::String& subPatchId) const {
    if(!liveDocument)return false;
    const auto at=liveLoadedPatches.find(channel);
    return at!=liveLoadedPatches.end() &&
           at->second.itemId==liveDocument->interfaceState["currentItem"].toString() &&
           at->second.patchId==patchId && at->second.subPatchId==subPatchId;
}
bool Desktop::liveSubPatchParametersDirty(const juce::String& channel,
                                          const juce::String& patchId,
                                          const juce::String& subPatchId) const {
    if(!livePatchLoadedForEditing(channel,patchId,subPatchId)||
       !liveInputTrack(channel) || app.recording() ||
       app.engine()->state().playback==mrs::PlaybackState::playing)
        return false;
    const auto& state=liveDocument->interfaceState;
    const auto patch=live::find(live::find(state,"channels",channel),"patches",patchId);
    const auto sub=live::find(patch,"subPatches",subPatchId);
    if(!patch.isObject()||!sub.isObject())return false;
    const auto* primary=patch["parameterBaseline"].getArray();
    const auto* monitor=sub["parameterMonitor"].getArray();
    if(!primary && !monitor)return false;
    const auto track=*liveInputTrack(channel);
    const auto inserts=live::decodeLivePatchInserts(state,patch);
    for(const auto& fx:inserts) {
        if(fx.kind!=mrs::InsertKind::vst3)continue;
        const auto id=juce::String::fromUTF8(fx.id.value.c_str());
        for(const auto& parameter:app.plugin_parameters(track,fx.id)) {
            if(!parameter.automatable || parameter.hidden ||
               !std::isfinite(parameter.initial))continue;
            bool found=false;double expected=0.;
            const auto scan=[&](const juce::Array<juce::var>* rows) {
                if(!rows)return;
                for(const auto& row:*rows)
                    if(row["insertId"].toString()==id)
                        if(const auto* values=row["parameters"].getArray())
                            for(const auto& entry:*values)
                                if(static_cast<juce::int64>(entry["id"])==
                                   static_cast<juce::int64>(parameter.id)) {
                                    expected=static_cast<double>(entry["value"]);
                                    found=true;
                                }
            };
            scan(primary);
            scan(monitor); // Snapshot's captured current parameter values.
            if(const auto* overrides=sub["overrides"].getArray())
                for(const auto& value:*overrides)
                    if(value["insertId"].toString()==id &&
                       static_cast<juce::int64>(value["parameterId"])==
                           static_cast<juce::int64>(parameter.id)) {
                        expected=static_cast<double>(value["value"]);
                        found=true;
                    }
            if(found && std::abs(expected-static_cast<double>(parameter.initial))>1.e-5)
                return true;
        }
    }
    return false;
}
std::vector<mrs::NativeInsert> Desktop::captureLiveChannelInserts(const juce::String& channel,
                                                                   bool includeExposedParameters,
                                                                   bool parametersOnly) {
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    if(!row["liveInput"].isObject())
        throw std::runtime_error("Configure the channel input first");
    const auto trackId=liveInputTrack(channel);
    if(!trackId)throw std::runtime_error("Activate the channel input before capturing its chain");
    const auto snapshot=project();
    const auto current=std::find_if(snapshot->tracks.begin(),snapshot->tracks.end(),
        [&](const auto& track){return track.id==*trackId;});
    if(current==snapshot->tracks.end())throw std::runtime_error("Live channel Core track is missing");
    auto inserts=current->inserts;
    if(!parametersOnly)
        for(auto& fx:inserts)fx=app.capture_insert(*trackId,fx.id);
    if(includeExposedParameters) {
        const auto track=liveInputTrack(channel);
        if(!track)throw std::runtime_error("Activate the channel input before capturing VST3 parameters");
        for(auto& fx:inserts) {
            if(fx.kind!=mrs::InsertKind::vst3)continue;
            const auto exposed=app.plugin_parameters(track,fx.id);
            // Do not overwrite saved opaque state with a complete host
            // parameter list. These values are exclusively for comparing
            // Sub-patch overrides to the separately captured Base baseline.
            fx.parameters.clear();
            for(const auto& info:exposed)
                if(info.automatable && !info.hidden && std::isfinite(info.initial) &&
                   info.initial>=0.f && info.initial<=1.f)
                    fx.parameters.push_back({info.id,info.initial});
        }
    }
    return inserts;
}
void Desktop::commitLiveSubPatchParameters(const juce::String& channel,const LoadedLivePatch& loaded,
    const std::vector<mrs::NativeInsert>& values,const std::vector<live::ValuePatch>& patches,bool forward) {
    if(app.recording()||app.engine()->state().playback!=mrs::PlaybackState::stopped)
        throw std::runtime_error("Stop playback and recording before applying Sub-patch parameters");
    if(livePendingItem.isNotEmpty()||livePlaybackLoading)throw std::runtime_error("Finish the item transition first");
    const auto track=liveInputTrack(channel);const auto active=liveLoadedPatches.find(channel);
    if(!track||active==liveLoadedPatches.end()||active->second.patchId!=loaded.patchId||
       active->second.itemId!=loaded.itemId||loaded.itemId!=liveDocument->interfaceState["currentItem"].toString()||
       active->second.opaqueState||app.insert_runtime_identity(track)!=loaded.runtimeIdentity)
        throw std::runtime_error("Sub-patch parent/runtime is not active");
    const auto patch=live::find(live::find(liveDocument->interfaceState,"channels",channel),"patches",loaded.patchId);
    live::requireLivePatchLayout(patch,values);
    auto updated=liveDocument->interfaceState;
    for(const auto& edit:patches)updated=edit.apply(updated,forward);
    // Only a bounded parameter batch. No capture/setState, device lifecycle,
    // full-show validation/clone or generic channel reconciliation on this path.
    retireEditedLiveInstrument(channel);
    app.apply_insert_parameters(track,values);
    liveDocument->interfaceState=std::move(updated);active->second=loaded;
    syncLiveInstrumentOutputs();
    if(!patches.empty()) {
        liveShowEditing=true;liveDirty=true;liveMixCleanBaseRevision.reset();
        liveEdits.publish(live::EditImpact::timeline|live::EditImpact::paint);++liveLocalPatchApplications;
    }
}
void Desktop::commitLiveSubPatchState(const juce::String& channel,const LoadedLivePatch& loaded,
                                       const juce::var& state,const std::vector<mrs::NativeInsert>& chain) {
    if(app.recording() || app.engine()->state().playback!=mrs::PlaybackState::stopped)
        throw std::runtime_error("Stop playback and recording before applying a Sub-patch");
    if(livePendingItem.isNotEmpty() || livePlaybackLoading)
        throw std::runtime_error("Finish the item transition before applying a Sub-patch");
    const auto track=liveInputTrack(channel);
    const auto active=liveLoadedPatches.find(channel);
    if(!track || active==liveLoadedPatches.end() ||
       active->second.patchId!=loaded.patchId || active->second.itemId!=loaded.itemId ||
       loaded.itemId!=liveDocument->interfaceState["currentItem"].toString() ||
       active->second.runtimeIdentity!=loaded.runtimeIdentity ||
       app.insert_runtime_identity(track)!=loaded.runtimeIdentity)
        throw std::runtime_error("Sub-patch parent Patch is not active on this channel; load the parent Patch first");
    const auto patch=live::find(live::find(state,"channels",channel),"patches",loaded.patchId);
    if(!patch.isObject() || !live::sameInsertStructure(live::decodeLivePatchInserts(state,patch),chain))
        throw std::runtime_error("Sub-patch chain differs from its parent Patch");
    live::validate(state);live::validatePlayback(state);
    validateMusicalEdit(*this,state);validatePlaybackEdit(*this,state);
    auto committed=state.clone(); // History must not alias mutable current-Item UI state.
    retireEditedLiveInstrument(channel);
    app.apply_insert_settings(track,chain);
    // All fallible work precedes publication of the chosen sound and segment.
    liveDocument->interfaceState=std::move(committed);
    active->second=loaded;
    syncLiveInstrumentOutputs();
    liveShowEditing=true;updateLiveDirty();++liveUiRevision;
}
void Desktop::applyLiveChannelSubPatch(const juce::String& requested,const juce::String& patchId,
                                       const juce::String& subPatchId,const juce::var& spans,
                                       const juce::String& requestedItem,bool recordUndo) {
    const auto channel=inputChannel(*this,requested);
    if(app.recording() || app.engine()->state().playback!=mrs::PlaybackState::stopped)
        throw std::runtime_error("Stop playback and recording before applying a Sub-patch");
    if(livePendingItem.isNotEmpty() || livePlaybackLoading)
        throw std::runtime_error("Finish the item transition before applying a Sub-patch");
    const auto active=liveLoadedPatches.find(channel);
    if(active==liveLoadedPatches.end() || active->second.patchId!=patchId ||
       active->second.itemId!=liveDocument->interfaceState["currentItem"].toString() ||
       !liveInputTrack(channel) ||
       app.insert_runtime_identity(liveInputTrack(channel))!=active->second.runtimeIdentity)
        throw std::runtime_error("Sub-patch parent Patch is not active; load the parent Patch first");
    const auto oldLoaded=active->second;
    const auto patch=live::find(live::find(liveDocument->interfaceState,"channels",channel),"patches",patchId);
    const auto sub=live::find(patch,"subPatches",subPatchId);
    if(!sub.isObject())throw std::runtime_error("Choose a Sub-patch of the active Patch");
    if(!oldLoaded.opaqueState&&!live::opaqueSubPatch(sub)) {
        auto before=app.insert_parameter_settings(liveInputTrack(channel));
        auto target=live::liveSubPatchParameterTarget(patch,sub,before);
        std::vector<live::ValuePatch> edits;
        if(spans.isObject()) {
            if(requestedItem!=oldLoaded.itemId)throw std::runtime_error("Sub-patch selection belongs to another Item");
            const auto row=live::channelItemTrack(liveDocument->interfaceState,requestedItem,channel);
            if(!row.isObject())throw std::runtime_error("Sub-patch Timeline track is missing");
            const auto stable=row["id"].toString();
            if(stable.isNotEmpty())edits.push_back(live::valuePatch(liveDocument->interfaceState,
                {"items",live::EditStep::id(requestedItem),"tracks",live::EditStep::id(stable),"spans"},spans));
            else {
                const auto item=live::find(liveDocument->interfaceState,"items",requestedItem);
                auto rows=live::shallowEditCopy(item["tracks"]);
                for(auto& value:*rows.getArray())if(value["channelId"].toString()==channel){value=live::shallowEditCopy(value);live::put(value,"id",live::freshId());live::put(value,"spans",spans);break;}
                edits.push_back(live::valuePatch(liveDocument->interfaceState,{"items",live::EditStep::id(requestedItem),"tracks"},rows));
            }
            std::erase_if(edits,[](const auto& edit){return !edit.changed();});
        }
        auto nextLoaded=oldLoaded;nextLoaded.subPatchId=subPatchId;nextLoaded.opaqueState=false;
        if(!recordUndo){commitLiveSubPatchParameters(channel,nextLoaded,target,edits,true);return;}
        liveTypingLabel.clear();liveUndo.beginNewTransaction("Select Sub-patch");
        liveUndo.perform(new LiveSubPatchParametersEdit(*this,channel,oldLoaded,nextLoaded,std::move(before),std::move(target),std::move(edits)));
        liveUndo.beginNewTransaction();return;
    }
    // Restore the complete parent state on every slot, then its sparse variant.
    // This also handles default and repeated selection after editing a plugin.
    auto target=live::completeLiveSubPatchInserts(liveDocument->interfaceState,patch,sub);
    // Only old opaque snapshots carry the historical full parameter mirror.
    // Modern overrides remain explicit even when they cover every parameter.
    const bool legacyState=sub["inserts"].isArray() ||
        (!patch["parameterBaseline"].isArray() && !sub["overrides"].isArray());
    if(legacyState)for(auto& fx:target) {
        if(fx.kind!=mrs::InsertKind::vst3 || fx.component_state.empty() || fx.parameters.size()<2)continue;
        const auto infos=app.plugin_parameters(liveInputTrack(channel),fx.id);
        if(fx.parameters.size()==static_cast<std::size_t>(std::count_if(infos.begin(),infos.end(),[](const auto& info){return info.automatable;})) &&
           std::all_of(fx.parameters.begin(),fx.parameters.end(),[&](const auto& value){return std::any_of(infos.begin(),infos.end(),[&](const auto& info){return info.id==value.id&&info.automatable;});}))
            fx.parameters.clear();
    }
    auto before=liveDocument->interfaceState.clone();captureLiveInputs(before);
    auto after=before.clone();
    auto row=live::find(after,"channels",channel);
    const auto saved=live::decodeLiveInputProfile(row["liveInput"]);
    if(!live::sameInsertStructure(saved.inserts,target))
        throw std::runtime_error("Sub-patch slots, order or plugin classes differ from the active chain");
    const auto track=liveTrack(after,channel,*liveInputTrack(channel));
    const auto profile=live::liveInputProfile(track,saved.name,saved.device,target);
    auto updated=row["liveInput"].clone();live::put(updated,"inserts",profile["inserts"].clone());
    live::put(row,"liveInput",updated);
    if(spans.isObject()) {
        if(requestedItem!=oldLoaded.itemId)throw std::runtime_error("Sub-patch selection belongs to another Item");
        bool found=false;
        for(auto& itemTrack:live::array(live::require(after,"items",requestedItem),"tracks"))
            if(itemTrack["channelId"].toString()==channel){live::put(itemTrack,"spans",spans.clone());found=true;break;}
        if(!found)throw std::runtime_error("Sub-patch Timeline track is missing");
    }
    live::validate(after);live::validatePlayback(after);
    const auto oldChain=live::decodeLiveInputProfile(live::find(before,"channels",channel)["liveInput"]).inserts;
    auto nextLoaded=oldLoaded;nextLoaded.subPatchId=subPatchId;nextLoaded.opaqueState=live::opaqueSubPatch(sub);
    liveTypingLabel.clear();liveUndo.beginNewTransaction("Select Sub-patch");
    liveUndo.perform(new LiveSubPatchEdit(*this,channel,oldLoaded,nextLoaded,before,after,oldChain,target));
    liveUndo.beginNewTransaction();
}
void Desktop::captureLiveChannelSubPatch(const juce::String& requested,const juce::String& patchId,
                                         const juce::String& name,const juce::String& colour,
                                         live::SubPatchCaptureMode mode,
                                         const juce::String& itemId,const juce::String& blockId,
                                         double preferredStart,const juce::String& /*replaceSubBlockId*/) {
    const auto channel=inputChannel(*this,requested);
    if(!live::patchColour(colour))throw std::runtime_error("Invalid sub-patch colour");
    if(app.recording()||app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Stop playback before capturing a sub-patch");
    if(livePendingItem.isNotEmpty()||livePlaybackLoading)
        throw std::runtime_error("Finish the item transition before capturing a sub-patch");
    if(!liveInputTrack(channel))
        throw std::runtime_error("Activate the channel input before capturing its parameters");
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto patch=live::find(row,"patches",patchId);
    if(!patch.isObject()||live::legacyPatch(patch))
        throw std::runtime_error("Choose a captured patch before capturing a sub-patch");
    const auto trimmed=name.trim();
    if(!live::named(trimmed))throw std::runtime_error("Invalid sub-patch name");
    // User edits the current VST3 controls directly. There is no separate
    // Patch Load or Apply command in the Timeline authoring workflow.
    // Snapshot needs only opaque Base state; Parameters uses captured values
    // from a new Patch.
    const bool readParameters=mode!=live::SubPatchCaptureMode::snapshot &&
                               patch["parameterBaseline"].isArray();
    const auto current=captureLiveChannelInserts(channel,readParameters);
    editLiveInterface("Capture sub-patch",[&](auto& state){
        auto& target=live::require(live::require(state,"channels",channel),"patches",patchId);
        auto& subs=live::array(target,"subPatches");
        if(subs.size()>=live::maximumSubPatches)
            throw std::runtime_error("Sub-patch limit reached (32)");
        for(const auto& existing:subs)
            if(existing["name"].toString().compareIgnoreCase(trimmed)==0)
                throw std::runtime_error("A sub-patch with this name already exists");
        juce::var sub;
        try {
            sub=live::captureSubPatchFromBase(state,target,current,mode);
        } catch(const std::runtime_error& error) {
            // Creating an editable variation from unchanged current sound is
            // meaningful: a named Sub-patch can be tweaked and Updated later.
            const auto message=juce::String::fromUTF8(error.what());
            if(message.startsWith("No exposed VST3 parameter changes") ||
               message.startsWith("No VST3 state changes detected")) {
                sub=live::object();
                live::put(sub,"type","parameters");
                live::put(sub,"formatVersion",2);
                live::put(sub,"overrides",juce::var(juce::Array<juce::var>{}));
            } else throw;
        }
        const auto variantId=live::freshId();
        live::put(sub,"id",variantId);
        live::put(sub,"name",trimmed);
        live::put(sub,"color",colour);
        live::put(sub,"parameterMonitor",
                  live::encodeLivePatchParameterBaseline(current));
        subs.add(sub);
        if(blockId.isNotEmpty()) {
            if(itemId.isEmpty())
                throw std::runtime_error("Missing target Item for captured Sub-patch");
            auto& item=live::require(state,"items",itemId);
            bool placed=false;
            for(auto& track:live::array(item,"tracks")) {
                if(track["channelId"].toString()!=channel)continue;
                auto spans=track["spans"].clone();
                auto parent=spans[juce::Identifier(blockId)].clone();
                if(!parent.isObject()||live::patchLibraryId(blockId,parent)!=patchId)
                    throw std::runtime_error("Captured Sub-patch target Patch is missing");
                // Always splice at the click. The selected original segment
                // survives on both sides; a new library variant never silently
                // replaces the whole old region or creates a Base gap.
                const auto children=live::addedSubPatchSpanAt(parent["subs"],
                    live::blockLength(parent),variantId,preferredStart);
                live::put(parent,"subs",children);
                live::put(spans,juce::Identifier(blockId),parent);
                live::put(track,"spans",spans);
                placed=true;
                break;
            }
            if(!placed)throw std::runtime_error("Target channel not found on Item");
        }
    });
}
// Patch/Sub-patch update is a deliberate library edit, not a DSP switch.
// Capturing is performed only at Stop on the control thread. The block stays
// bound to its existing library ID and every reference remains valid.
void Desktop::updateLiveChannelPatch(const juce::String& requested,const juce::String& patchId) {
    const auto channel=inputChannel(*this,requested);
    if(app.recording() || app.engine()->state().playback==mrs::PlaybackState::playing ||
       livePendingItem.isNotEmpty() || livePlaybackLoading)
        throw std::runtime_error("Stop Live transport and finish item transition before Update");
    if(!liveInputTrack(channel))
        throw std::runtime_error("Activate the channel input before updating the Patch");
    const auto state=liveDocument->interfaceState;
    const auto patch=live::find(live::find(state,"channels",channel),"patches",patchId);
    if(!patch.isObject() || live::legacyPatch(patch))
        throw std::runtime_error("Patch no longer exists");
    // Patch Update records the *current* insert chain. No additional Load
    // action or prior Item-default assignment is required.
    const auto captured=captureLiveChannelInserts(channel);
    const auto exposed=live::encodeLivePatchParameterBaseline(
        captureLiveChannelInserts(channel,true));
    editLiveInterface("Update channel patch",[&](auto& model) {
        live::replaceCapturedPatch(model,channel,patchId,captured,exposed);
    });
}
void Desktop::updateLiveChannelSubPatch(const juce::String& requested,const juce::String& patchId,
                                        const juce::String& subPatchId) {
    const auto channel=inputChannel(*this,requested);
    if(app.recording() || app.engine()->state().playback==mrs::PlaybackState::playing ||
       livePendingItem.isNotEmpty() || livePlaybackLoading)
        throw std::runtime_error("Stop Live transport and finish item transition before Update");
    if(!liveInputTrack(channel))
        throw std::runtime_error("Activate the channel input before updating a Sub-patch");
    const auto state=liveDocument->interfaceState;
    const auto patch=live::find(live::find(state,"channels",channel),"patches",patchId);
    const auto sub=live::find(patch,"subPatches",subPatchId);
    if(!sub.isObject() || live::legacyPatch(patch))
        throw std::runtime_error("Sub-patch no longer exists");
    const bool parametersOnly=sub["type"].toString()=="parameters" &&
                              patch["parameterBaseline"].isArray();
    auto captured=captureLiveChannelInserts(channel,patch["parameterBaseline"].isArray(),parametersOnly);
    if(parametersOnly) {
        // Do not serialize vendor state for a parameter-only edit. Preserve
        // the Base bytes so Auto cannot mistake stale Core bytes for a preset change.
        const auto base=live::decodeLivePatchInserts(state,patch);
        if(!live::sameInsertStructure(base,captured))
            throw std::runtime_error("Sub-patch cannot change the plugin chain; create a new Patch");
        for(std::size_t i=0;i<captured.size();++i) {
            captured[i].component_state=base[i].component_state;
            captured[i].controller_state=base[i].controller_state;
        }
        auto reference=base;
        live::applyLivePatchParameterBaseline(reference,patch["parameterBaseline"]);
        juce::var fresh;
        auto captureState=live::object();
        try {
            fresh=live::captureSubPatchVariant(captureState,reference,captured,
                                               live::SubPatchCaptureMode::parameters);
        } catch(const std::runtime_error& error) {
            if(!juce::String::fromUTF8(error.what()).startsWith("No exposed VST3 parameter changes"))throw;
            fresh=live::object();
            live::put(fresh,"overrides",juce::var(juce::Array<juce::var>{}));
        }
        if(live::sameShowValue(sub["overrides"],fresh["overrides"]))
            throw std::runtime_error("Sub-patch already contains these changes");
        auto updated=sub.clone();
        live::put(updated,"overrides",fresh["overrides"]);
        live::put(updated,"parameterMonitor",live::encodeLivePatchParameterBaseline(captured));
        performLiveValuePatch("Update sub-patch",
            {"channels",live::EditStep::id(channel),"patches",live::EditStep::id(patchId),
             "subPatches",live::EditStep::id(subPatchId)},updated,
            live::EditImpact::timeline|live::EditImpact::cards);
        return;
    }
    editLiveInterface("Update sub-patch",[&](auto& model) {
        live::replaceCapturedSubPatch(model,channel,patchId,subPatchId,captured);
    });
}
void Desktop::renameLiveChannelSubPatch(const juce::String& requested,const juce::String& patchId,
                                        const juce::String& subPatchId,const juce::String& name) {
    const auto channel=inputChannel(*this,requested);
    const auto trimmed=name.trim();
    if(!live::named(trimmed))throw std::runtime_error("Invalid sub-patch name");
    // Same metadata-only path as the Patch rename: no global show apply.
    const auto bank=live::find(liveDocument->interfaceState,"channels",channel)["patches"];
    juce::var patch;
    if(const auto* rows=bank.getArray())
        for(const auto& row:*rows)
            if(row["id"].toString()==patchId) {patch=row;break;}
    if(!patch.isObject())throw std::runtime_error("Channel patch no longer exists");
    bool found=false;
    if(const auto* subs=patch["subPatches"].getArray())
        for(const auto& sub:*subs) {
            if(sub["id"].toString()==subPatchId) {
                found=true;
                if(sub["name"].toString()==trimmed)return;
                continue;
            }
            if(sub["name"].toString().compareIgnoreCase(trimmed)==0)
                throw std::runtime_error("A sub-patch with this name already exists");
        }
    if(!found)throw std::runtime_error("Sub-patch no longer exists");
    live::EditPath path{"channels",live::EditStep::id(channel),"patches",live::EditStep::id(patchId),
                        "subPatches",live::EditStep::id(subPatchId),"name"};
    performLiveValuePatch("Rename sub-patch",std::move(path),trimmed,
                          live::EditImpact::metadata|live::EditImpact::paint,true);
}
void Desktop::deleteLiveChannelSubPatch(const juce::String& requested,const juce::String& patchId,
                                        const juce::String& subPatchId) {
    const auto channel=inputChannel(*this,requested);
    editLiveInterface("Delete sub-patch",[&](auto& state){
        auto& subs=live::array(live::require(live::require(state,"channels",channel),"patches",patchId),
                               "subPatches");
        int index=-1;
        for(int i=0;i<subs.size();++i)
            if(subs[i]["id"].toString()==subPatchId) {index=i;break;}
        if(index<0)throw std::runtime_error("Sub-patch no longer exists");
        if(subs.size()<=1)
            throw std::runtime_error("A Patch needs one Sub-patch. Delete the Patch instead");
        const auto fallback=subs[index==0?1:0]["id"].toString();
        // Do not leave Base holes: all existing Item strips of the removed
        // shared library variant now refer to the surviving first variant.
        for(auto& item:live::array(state,"items"))
            for(auto& track:live::array(item,"tracks")) {
                if(track["channelId"].toString()!=channel)continue;
                if(track["subPatchId"].toString()==subPatchId)
                    live::put(track,"subPatchId",fallback);
                auto spans=track["spans"].isObject()?track["spans"].clone():live::object();
                bool changed=false;
                for(const auto& pair:live::orderedSpans(spans)) {
                    if(live::patchLibraryId(pair.first,pair.second)!=patchId)continue;
                    auto parent=pair.second.clone();
                    auto children=parent["subs"].isObject()?parent["subs"].clone():live::object();
                    for(const auto& child:live::orderedSpans(children))
                        if(live::subPatchLibraryId(child.first,child.second)==subPatchId) {
                            auto updated=child.second.clone();
                            live::put(updated,"subPatchId",fallback);
                            live::put(children,juce::Identifier(child.first),updated);
                            changed=true;
                        }
                    if(changed) {
                        live::put(parent,"subs",children);
                        live::put(spans,juce::Identifier(pair.first),parent);
                    }
                }
                if(changed)live::put(track,"spans",spans);
            }
        subs.remove(index);
        live::prunePatchStates(state);
    });
}
namespace {
// Patch authoring is an offline show edit. The item under the pointer is NOT
// necessarily the currently playing/selected item; never switch transport to
// make an inactive item's geometry editable.
juce::String livePatchTargetItem(const Desktop& owner,const juce::String& requested) {
    if(!owner.liveDocument)throw std::runtime_error("Open a MR Live show first");
    const auto itemId=requested.isNotEmpty()?requested:
        owner.liveDocument->interfaceState["currentItem"].toString();
    if(!live::find(owner.liveDocument->interfaceState,"items",itemId).isObject())
        throw std::runtime_error("Patch target Item no longer exists");
    return itemId;
}
double livePatchItemBars(const Desktop& owner,const juce::String& itemId) {
    const auto item=live::find(owner.liveDocument->interfaceState,"items",itemId);
    return live::number(item["bars"])?static_cast<double>(item["bars"]):0.;
}
// The accepted #31 local-edit protocol clones only the small Item-track
// geometry/IDs. The channel-owned VST3 state and unrelated Items remain shared.
// Order and geometry changes are one Undo transaction; absent legacy track IDs
// are upgraded through a single Item-local tracks edit, never a whole-show clone.
void commitLivePatchTrack(Desktop& owner,const juce::String& itemId,
                          const juce::String& channel,const juce::var& spans,
                          const juce::String& label,const juce::var& order={}) {
    const auto& state=owner.liveDocument->interfaceState;
    const auto track=live::channelItemTrack(state,itemId,channel);
    const auto stableId=track["id"].toString();
    if(track.isObject()&&stableId.isNotEmpty()) {
        std::vector<live::ValuePatch> edits;
        edits.push_back(live::valuePatch(state,
            {"items",live::EditStep::id(itemId),"tracks",live::EditStep::id(stableId),"spans"},spans));
        if(order.isArray())edits.push_back(live::valuePatch(state,
            {"items",live::EditStep::id(itemId),"tracks",live::EditStep::id(stableId),"patchOrder"},order));
        owner.performLiveValuePatches(label,std::move(edits),live::EditImpact::timeline);
        return;
    }
    // Older imported shows can have a channel Item track without its stable
    // row ID. Preserve it and the channel link, or create only the missing row.
    const auto item=live::find(state,"items",itemId);
    const auto existing=item["tracks"];
    juce::var next=existing.isArray()?live::shallowEditCopy(existing):
        juce::var(juce::Array<juce::var>{});
    auto updated=track.isObject()?track.clone():live::object();
    if(updated["id"].toString().isEmpty())live::put(updated,"id",live::freshId());
    live::put(updated,"channelId",channel);
    live::put(updated,"spans",spans);
    if(order.isArray())live::put(updated,"patchOrder",order);
    auto* rows=next.getArray();
    bool replaced=false;
    for(int i=0;i<rows->size();++i)
        if((*rows)[i]["channelId"].toString()==channel) {
            rows->set(i,updated);replaced=true;break;
        }
    if(!replaced)rows->add(updated);
    owner.performLiveValuePatch(label,{"items",live::EditStep::id(itemId),"tracks"},
                               next,live::EditImpact::timeline);
}
}
// Sub-patch menu can reuse an existing library variation without capturing
// the VST3 editor. This commits only the clicked Item's lightweight geometry.
void Desktop::insertExistingLiveSubPatch(const juce::String& requested,
                                          const juce::String& patchId,
                                          const juce::String& subPatchId,
                                          const juce::String& requestedItem,
                                          const juce::String& patchBlockId,
                                          double clickOffset) {
    const auto channel=inputChannel(*this,requested);
    if(app.recording() ||
       app.engine()->state().playback!=mrs::PlaybackState::stopped)
        throw std::runtime_error("Stop Live transport before inserting a Sub-patch");
    const auto patch=live::find(live::find(liveDocument->interfaceState,
                                         "channels",channel),"patches",patchId);
    if(!patch.isObject() || !live::find(patch,"subPatches",subPatchId).isObject())
        throw std::runtime_error("Choose an existing Sub-patch of this Patch");
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    auto spans=track["spans"].isObject()?track["spans"].clone():live::object();
    auto parent=spans[juce::Identifier(patchBlockId)].clone();
    if(!parent.isObject() ||
       live::patchLibraryId(patchBlockId,parent)!=patchId)
        throw std::runtime_error("Clicked Patch block no longer exists");
    live::put(parent,"subs",live::addedSubPatchSpanAt(parent["subs"],
        live::blockLength(parent),subPatchId,clickOffset));
    live::put(spans,juce::Identifier(patchBlockId),parent);
    if(liveDocument->interfaceState["currentItem"].toString()==itemId)
        applyLiveChannelSubPatch(channel,patchId,subPatchId,spans,itemId);
    else commitLivePatchTrack(*this,itemId,channel,spans,"Insert existing Sub-patch");
}
void Desktop::addLivePatchBlock(const juce::String& requested,const juce::String& patchId,
                                double preferredStartBars,const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto patch=live::find(row,"patches",patchId);
    if(!patch.isObject()||live::legacyPatch(patch))
        throw std::runtime_error("Choose a captured patch before adding its block");
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    const auto spans=track.isObject()&&track["spans"].isObject()?track["spans"]:live::object();
    if(spans[juce::Identifier(patchId)].isObject())
        throw std::runtime_error("This patch block is already on the Item");
    const auto itemBars=livePatchItemBars(*this,itemId);
    auto nextSpans=preferredStartBars>=0.
        ? live::addedPatchSpanAt(spans,itemBars,patchId,preferredStartBars,live::newPatchBlockBars)
        : live::addedPatchSpan(spans,itemBars,patchId,live::newPatchBlockBars);
    if(!nextSpans[juce::Identifier(patchId)].isObject())
        throw std::runtime_error("No free space for the patch block on this Item");
    if(const auto* variants=patch["subPatches"].getArray())
        if(!variants->isEmpty()) {
            const auto initial=(*variants)[0]["id"].toString();
            const auto span=live::fullDefaultSubPatchSpan(
                nextSpans[juce::Identifier(patchId)].clone(),initial);
            live::put(nextSpans,juce::Identifier(patchId),span);
        }
    juce::var order=track["patchOrder"].isArray()?track["patchOrder"].clone():
        juce::var(juce::Array<juce::var>{});
    if(!order.getArray()->contains(juce::var(patchId)))order.getArray()->add(patchId);
    commitLivePatchTrack(*this,itemId,channel,nextSpans,"Add patch block",order);
}
void Desktop::replaceLivePatchBlock(const juce::String& requested,const juce::String& patchId,
                                    const juce::String& replacementId,const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto replacement=live::find(row,"patches",replacementId);
    if(!replacement.isObject()||live::legacyPatch(replacement))
        throw std::runtime_error("Choose a captured patch as the replacement");
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    const auto spans=track["spans"];
    const auto geometry=spans[juce::Identifier(patchId)];
    if(!geometry.isObject())throw std::runtime_error("This patch block is not on the target Item");
    auto replacementSpans=spans.clone();
    auto order=track["patchOrder"].clone();
    const bool independentInstance=geometry["patchId"].isString()||
        spans[juce::Identifier(replacementId)].isObject();
    auto updated=geometry.clone();
    // Old sub-strip library IDs belong to the previous sound, never reuse.
    if(auto* object=updated.getDynamicObject())object->removeProperty("subs");
    if(const auto* variants=replacement["subPatches"].getArray())
        if(!variants->isEmpty())
            updated=live::fullDefaultSubPatchSpan(updated,(*variants)[0]["id"].toString());
    if(independentInstance) {
        live::put(updated,"patchId",replacementId);
        live::put(replacementSpans,juce::Identifier(patchId),updated);
    } else {
        replacementSpans=live::removedPatchSpan(spans,patchId);
        live::put(replacementSpans,juce::Identifier(replacementId),updated);
        bool changed=false;
        if(auto* orderEntries=order.getArray())
            for(auto& entry:*orderEntries)
                if(entry.toString()==patchId){entry=juce::var(replacementId);changed=true;}
        if(!changed)throw std::runtime_error("Patch order no longer contains the target block");
    }
    commitLivePatchTrack(*this,itemId,channel,replacementSpans,"Replace patch block",order);
}
void Desktop::replaceSelectedLivePatchBlocks(
    const juce::String& requested,const juce::String& replacementId,
    const std::vector<std::pair<juce::String,juce::String>>& itemBlockIds) {
    if(!liveDocument || itemBlockIds.empty() || itemBlockIds.size()>256)
        throw std::runtime_error("Select 1..256 Patch blocks for group assignment");
    const auto channel=inputChannel(*this,requested);
    const auto& state=liveDocument->interfaceState;
    const auto patch=live::find(live::find(state,"channels",channel),"patches",replacementId);
    if(!patch.isObject() || live::legacyPatch(patch))
        throw std::runtime_error("Selected replacement Patch is not captured in this channel");
    struct Draft {
        juce::String itemId,trackId;
        juce::var originSpans;
        std::vector<juce::String> blocks;
    };
    std::vector<Draft> drafts;
    drafts.reserve(itemBlockIds.size());
    for(const auto& entry:itemBlockIds) {
        const auto& itemId=entry.first;
        const auto& blockId=entry.second;
        if(!live::find(state,"items",itemId).isObject())
            throw std::runtime_error("Selected Patch Item no longer exists");
        auto found=std::find_if(drafts.begin(),drafts.end(),
            [&](const Draft& draft){return draft.itemId==itemId;});
        if(found==drafts.end()) {
            const auto track=live::channelItemTrack(state,itemId,channel);
            if(!track.isObject() || track["id"].toString().isEmpty())
                throw std::runtime_error("Selected Item has no stable track ID for group Undo");
            drafts.push_back({itemId,track["id"].toString(),track["spans"],{}});
            found=std::prev(drafts.end());
        }
        if(std::find(found->blocks.begin(),found->blocks.end(),blockId)!=found->blocks.end())
            continue;
        if(!found->originSpans[juce::Identifier(blockId)].isObject())
            throw std::runtime_error("Selected Patch block belongs to another channel or no longer exists");
        found->blocks.push_back(blockId);
    }
    std::vector<live::ValuePatch> edits;
    edits.reserve(drafts.size());
    for(const auto& draft:drafts) {
        const auto updated=live::assignedPatchBlocks(draft.originSpans,draft.blocks,replacementId);
        edits.push_back(live::valuePatch(state,
            {"items",live::EditStep::id(draft.itemId),"tracks",
             live::EditStep::id(draft.trackId),"spans"},updated));
    }
    // All references are prevalidated before the first mutation. One Undo
    // covers multiple Items but never touches their musical time or Core DSP.
    performLiveValuePatches("Apply Patch to selected blocks",std::move(edits),
                            live::EditImpact::timeline);
}
void Desktop::addLiveSubPatchBlock(const juce::String& requested,const juce::String& patchId,
                                   const juce::String& subPatchId,const juce::String& requestedItem,
                                   double preferredStart) {
    const auto channel=inputChannel(*this,requested);
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    const auto spans=track["spans"];
    const auto span=spans[juce::Identifier(patchId)];
    if(!span.isObject())
        throw std::runtime_error("Add the patch block before its sub-patch strip");
    const auto patch=live::find(row,"patches",live::patchLibraryId(patchId,span));
    if(!patch.isObject()||live::legacyPatch(patch))
        throw std::runtime_error("Choose a captured Patch first");
    if(!live::find(patch,"subPatches",subPatchId).isObject())
        throw std::runtime_error("Choose a Sub-patch from this Patch library");
    const double parentLength=live::blockLength(span);
    const auto subs=live::addedSubPatchSpanAt(span["subs"],parentLength,subPatchId,preferredStart);
    if(live::sameShowValue(subs,span["subs"]))
        throw std::runtime_error("No free space for a sub-patch strip");
    auto nextSpans=spans.clone();
    auto updated=nextSpans[juce::Identifier(patchId)];
    live::put(updated,"subs",subs);
    live::put(nextSpans,juce::Identifier(patchId),updated);
    commitLivePatchTrack(*this,itemId,channel,nextSpans,"Add sub-patch strip");
}
void Desktop::removeLivePatchBlock(const juce::String& requested,const juce::String& patchId,
                                   const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    const auto spans=track["spans"];
    if(!spans[juce::Identifier(patchId)].isObject())
        throw std::runtime_error("This patch block is not on the target Item");
    const auto nextSpans=live::removedPatchSpan(spans,patchId);
    auto order=track["patchOrder"].clone();
    if(auto* orderEntries=order.getArray())
        for(int i=orderEntries->size();--i>=0;)
            if((*orderEntries)[i].toString()==patchId)orderEntries->remove(i);
    commitLivePatchTrack(*this,itemId,channel,nextSpans,"Remove patch block",order);
}
void Desktop::removeLiveSubPatchBlock(const juce::String& requested,const juce::String& patchId,
                                      const juce::String& subPatchId,const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    const auto spans=track["spans"];
    const auto span=spans[juce::Identifier(patchId)];
    if(!span.isObject()||!span["subs"][juce::Identifier(subPatchId)].isObject())
        throw std::runtime_error("Sub-patch strip is not on the target Item");
    auto nextSpans=spans.clone();
    auto updated=nextSpans[juce::Identifier(patchId)];
    live::put(updated,"subs",live::removedPatchSpan(updated["subs"],subPatchId));
    live::put(nextSpans,juce::Identifier(patchId),updated);
    commitLivePatchTrack(*this,itemId,channel,nextSpans,"Remove sub-patch strip");
}
void Desktop::removeSelectedLivePatchBlocks(const std::vector<LivePatchBlockSelection>& selected) {
    if(!liveDocument || selected.empty() || selected.size()>256)
        throw std::runtime_error("Select 1..256 Patch/Sub-patch blocks to delete");
    const auto& state=liveDocument->interfaceState;
    struct Target {
        juce::String itemId,channelId,trackId;
        juce::var spans,order;
        std::vector<LivePatchBlockSelection> blocks;
    };
    std::vector<Target> targets;
    for(const auto& choice:selected) {
        if(!live::find(state,"items",choice.itemId).isObject() ||
           !live::find(state,"channels",choice.channelId).isObject())
            throw std::runtime_error("Selected Patch Item/channel no longer exists");
        auto at=std::find_if(targets.begin(),targets.end(),[&](const Target& t) {
            return t.itemId==choice.itemId && t.channelId==choice.channelId;});
        if(at==targets.end()) {
            const auto track=live::channelItemTrack(state,choice.itemId,choice.channelId);
            if(!track.isObject() || track["id"].toString().isEmpty() ||
               !track["spans"].isObject()||!track["patchOrder"].isArray())
                throw std::runtime_error("Selected Patch track no longer supports local Undo");
            targets.push_back({choice.itemId,choice.channelId,track["id"].toString(),
                               track["spans"].clone(),track["patchOrder"].clone(),{}});
            at=std::prev(targets.end());
        }
        if(!at->spans[juce::Identifier(choice.blockId)].isObject())
            throw std::runtime_error("Selected Patch block no longer exists");
        if(choice.subId.isNotEmpty() &&
           !at->spans[juce::Identifier(choice.blockId)]["subs"]
               [juce::Identifier(choice.subId)].isObject())
            throw std::runtime_error("Selected Sub-patch strip no longer exists");
        if(std::none_of(at->blocks.begin(),at->blocks.end(),[&](const auto& earlier) {
            return earlier.blockId==choice.blockId && earlier.subId==choice.subId;}))
            at->blocks.push_back(choice);
    }
    std::vector<live::ValuePatch> edits;
    for(auto& target:targets) {
        for(const auto& choice:target.blocks) {
            if(choice.subId.isNotEmpty()) {
                // Selecting a parent explicitly wins over its children, but
                // selecting a Base/child alone never removes the parent.
                if(std::any_of(target.blocks.begin(),target.blocks.end(),[&](const auto& other) {
                    return other.blockId==choice.blockId && other.subId.isEmpty();}))
                    continue;
                auto parent=target.spans[juce::Identifier(choice.blockId)].clone();
                const auto remainingSubs=live::removedSubPatchSpan(parent["subs"],
                                    live::blockLength(parent),choice.subId);
                live::put(parent,"subs",remainingSubs);
                live::put(target.spans,juce::Identifier(choice.blockId),parent);
            } else {
                target.spans=live::removedPatchSpan(target.spans,choice.blockId);
                if(auto* orderEntries=target.order.getArray())
                    for(int i=orderEntries->size();--i>=0;)
                        if((*orderEntries)[i].toString()==choice.blockId)orderEntries->remove(i);
            }
        }
        edits.push_back(live::valuePatch(state,
            {"items",live::EditStep::id(target.itemId),"tracks",
             live::EditStep::id(target.trackId),"spans"},target.spans));
        edits.push_back(live::valuePatch(state,
            {"items",live::EditStep::id(target.itemId),"tracks",
             live::EditStep::id(target.trackId),"patchOrder"},target.order));
    }
    performLiveValuePatches("Remove selected Patch blocks",std::move(edits),live::EditImpact::timeline);
}
void Desktop::setLivePatchSpans(const juce::String& requested,const juce::String& patchId,
                                juce::var spans,const juce::String& label,
                                const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    if(!track.isObject() || !track["spans"][juce::Identifier(patchId)].isObject())
        throw std::runtime_error("Patch block is no longer on the target Item");
    commitLivePatchTrack(*this,itemId,channel,spans,label);
}
void Desktop::splitLivePatchBlock(const juce::String& requested,const juce::String& blockId,
                                  double atBar,const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    if(!track.isObject())throw std::runtime_error("Patch track no longer exists");
    const auto splitResult=live::splitPatchBlock(track["spans"],track["patchOrder"],blockId,atBar);
    commitLivePatchTrack(*this,itemId,channel,splitResult.spans,"Split patch block",splitResult.order);
}
void Desktop::splitLiveSubPatchBlock(const juce::String& requested,const juce::String& blockId,
                                     const juce::String& subBlockId,double atBar,
                                     const juce::String& requestedItem) {
    const auto channel=inputChannel(*this,requested);
    const auto itemId=livePatchTargetItem(*this,requestedItem);
    const auto track=live::channelItemTrack(liveDocument->interfaceState,itemId,channel);
    if(!track.isObject())throw std::runtime_error("Patch track no longer exists");
    const auto splitResult=live::splitSubPatchBlock(track["spans"],blockId,subBlockId,atBar);
    commitLivePatchTrack(*this,itemId,channel,splitResult.spans,"Split sub-patch strip");
}
void Desktop::applyLiveItemDefaultPatches() {
    // #289 A-Upd1: switching a song while stopped adopts that song's default
    // channel patches. Only activated channels with a connected device can be
    // rewritten, and a failure (missing plugin/state) keeps the current chain.
    if(!liveDocument||!liveDocument->projects.empty())
        return;
    if(livePendingItem.isNotEmpty()||livePlaybackLoading)
        return;
    if(app.recording()||app.engine()->state().playback!=mrs::PlaybackState::stopped)
        return;
    if(!app.audio_running()||app.audio_name()=="Offline clock (no sound)"||app.audio_name()=="Disconnected")
        return;
    const auto itemId=liveDocument->interfaceState["currentItem"].toString();
    if(itemId.isEmpty())
        return;
    for(const auto& target:live::itemDefaultPatches(liveDocument->interfaceState,itemId)) {
        const auto& channel=target.first;
        if(const auto it=liveLoadedPatches.find(channel);it!=liveLoadedPatches.end()) {
            if(it->second.itemId==itemId)
                continue; // An explicit authoring load must not be undone.
            liveLoadedPatches.erase(it);
        }
        const auto& patchId=target.second;
        if(liveChannelTracks.find(channel)==liveChannelTracks.end())
            continue;
        const auto row=live::find(liveDocument->interfaceState,"channels",channel);
        if(!row["liveInput"].isObject())
            continue;
        const auto patch=live::find(row,"patches",patchId);
        if(!patch.isObject())
            continue;
        // #289 B: an item may also remember a sub-patch of the same chain.
        const auto subPatchId=live::timelinePatchAtBar(
            liveDocument->interfaceState,itemId,channel,0.).subPatchId;
        const auto subPatch=subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",subPatchId);
        if(usesLiveInstrumentPool(itemId,channel)) {
            liveStoppedInstrumentTargets[channel]={itemId,0.};
            continue;
        }
        bool differs=false;
        try {
            differs=live::decodeLiveInputProfile(row["liveInput"]).inserts!=
                    live::patchInsertsWithSubPatch(liveDocument->interfaceState,patch,subPatch);
        } catch(const std::exception& error) {
            if(livePreloadError.isEmpty())
                livePreloadError="Patch: "+juce::String::fromUTF8(error.what());
            continue;
        }
        if(!differs)
            continue;
        try {
            loadLiveChannelPatch(channel,patchId,subPatch.isObject()?subPatchId:juce::String());
        } catch(const std::exception& error) {
            if(livePreloadError.isEmpty())
                livePreloadError="Patch: "+juce::String::fromUTF8(error.what());
        }
    }
}
void Desktop::assignLiveItemPatch(const juce::String& requested,const juce::String& patchId) {
    const auto channel=inputChannel(*this,requested);
    if(patchId.isNotEmpty() &&
       !live::find(live::find(liveDocument->interfaceState,"channels",channel),"patches",patchId).isObject())
        throw std::runtime_error("Choose a patch from the channel library");
    const auto itemId=liveDocument->interfaceState["currentItem"].toString();
    if(itemId.isEmpty())throw std::runtime_error("Select a song item first");
    liveLoadedPatches.erase(channel);
    editLiveInterface("Item default patch",[&](auto& state){
        auto& item=live::require(state,"items",itemId);
        for(auto& track:live::array(item,"tracks"))
            if(track["channelId"].toString()==channel) {
                if(patchId.isEmpty() || track["patchId"].toString()!=patchId)
                    if(auto* object=track.getDynamicObject())object->removeProperty("subPatchId");
                if(patchId.isEmpty()) {
                    if(auto* object=track.getDynamicObject())object->removeProperty("patchId");
                } else live::put(track,"patchId",patchId);
                return;
            }
        throw std::runtime_error("The current item has no track for this channel");
    });
}
void Desktop::renameLiveChannelPatch(const juce::String& requested,const juce::String& patchId,const juce::String& name) {
    const auto channel=inputChannel(*this,requested);
    const auto trimmed=name.trim();
    if(!live::named(trimmed))throw std::runtime_error("Invalid channel patch name");
    // A name is metadata: publish one bounded value patch instead of cloning,
    // validating and re-applying the whole show for a single string.
    const auto bank=live::find(liveDocument->interfaceState,"channels",channel)["patches"];
    bool found=false;
    if(const auto* rows=bank.getArray())
        for(const auto& patch:*rows) {
            if(patch["id"].toString()==patchId) {
                found=true;
                if(patch["name"].toString()==trimmed)return;
                continue;
            }
            if(patch["name"].toString().compareIgnoreCase(trimmed)==0)
                throw std::runtime_error("A channel patch with this name already exists");
        }
    if(!found)throw std::runtime_error("Channel patch no longer exists");
    live::EditPath path{"channels",live::EditStep::id(channel),"patches",
                        live::EditStep::id(patchId),"name"};
    performLiveValuePatch("Rename channel patch",std::move(path),trimmed,
                          live::EditImpact::metadata|live::EditImpact::paint,true);
}
void Desktop::setLiveChannelPatchColour(const juce::String& requested,const juce::String& patchId,const juce::String& colour) {
    const auto channel=inputChannel(*this,requested);
    if(!live::patchColour(colour))throw std::runtime_error("Invalid channel patch colour");
    const auto bank=live::find(liveDocument->interfaceState,"channels",channel)["patches"];
    bool found=false;
    if(const auto* rows=bank.getArray())
        for(const auto& patch:*rows)
            if(patch["id"].toString()==patchId) {
                found=true;
                if(patch["color"].toString()==colour)return;
                break;
            }
    if(!found)throw std::runtime_error("Channel patch no longer exists");
    live::EditPath path{"channels",live::EditStep::id(channel),"patches",
                        live::EditStep::id(patchId),"color"};
    performLiveValuePatch("Channel patch colour",std::move(path),colour,
                          live::EditImpact::metadata|live::EditImpact::paint,true);
}
void Desktop::setLiveChannelSubPatchColour(const juce::String& requested,const juce::String& patchId,
                                           const juce::String& subPatchId,const juce::String& colour) {
    const auto channel=inputChannel(*this,requested);
    if(!live::patchColour(colour))throw std::runtime_error("Invalid sub-patch colour");
    const auto bank=live::find(liveDocument->interfaceState,"channels",channel)["patches"];
    juce::var patch;
    if(const auto* rows=bank.getArray())
        for(const auto& row:*rows)
            if(row["id"].toString()==patchId) {patch=row;break;}
    if(!patch.isObject())throw std::runtime_error("Channel patch no longer exists");
    bool found=false;
    if(const auto* subs=patch["subPatches"].getArray())
        for(const auto& sub:*subs)
            if(sub["id"].toString()==subPatchId) {
                found=true;
                if(sub["color"].toString()==colour)return;
                break;
            }
    if(!found)throw std::runtime_error("Sub-patch no longer exists");
    live::EditPath path{"channels",live::EditStep::id(channel),"patches",live::EditStep::id(patchId),
                        "subPatches",live::EditStep::id(subPatchId),"color"};
    performLiveValuePatch("Sub-patch colour",std::move(path),colour,
                          live::EditImpact::metadata|live::EditImpact::paint,true);
}
void Desktop::deleteLiveChannelPatch(const juce::String& requested,const juce::String& patchId) {
    const auto channel=inputChannel(*this,requested);
    editLiveInterface("Delete channel patch",[&](auto& state){
        auto& bank=live::array(live::require(state,"channels",channel),"patches");
        int index=-1;
        for(int i=0;i<bank.size();++i)
            if(bank[i]["id"].toString()==patchId) {index=i;break;}
        if(index<0)throw std::runtime_error("Channel patch no longer exists");
        // Item references are cleared in the
        // same Undo step and unreferenced opaque state is dropped, so a deleted
        // patch cannot leave stale data behind.
        live::clearChannelPatchReferences(state,channel,patchId);
        bank.remove(index);
        live::prunePatchStates(state);
    });
}
void Desktop::activateLiveChannel(const juce::String& requested) {
    const auto channel=inputChannel(*this,requested);
    if(liveInputTrack(channel))return;
    if(livePendingItem.isNotEmpty() || livePlaybackLoading)throw std::runtime_error("Finish the item transition first");
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto profile=live::decodeLiveInputProfile(row["liveInput"]);
    validateLiveRole(row,profile);
    validateLiveHardware(*this,profile);
    auto tracks=std::vector<mrs::Track>{};
    const auto trackIds=liveInputTracks();const auto snapshot=project();
    for(const auto& id:trackIds)for(const auto& track:snapshot->tracks)if(track.id==id)tracks.push_back(track);
    const mrs::Id id{"live-input-"+channel.toStdString()};
    tracks.push_back(liveTrack(liveDocument->interfaceState,channel,id));
    auto channelTracks=liveChannelTracks;channelTracks.emplace(channel,id); // allocate before publishing Core
    app.update_live_channels(trackIds,std::move(tracks));liveChannelTracks=std::move(channelTracks);
    liveAutoToken=0;liveAutoKey.clear();++liveUiRevision;
}
void Desktop::openLiveInsertEditor(const juce::String& requested,const mrs::Id& slot) {
    const auto channel=inputChannel(*this,requested);
    const auto row=live::find(liveDocument->interfaceState,"channels",channel);
    const auto profile=live::decodeLiveInputProfile(row["liveInput"]);
    validateLiveRole(row,profile);
    if(app.live_insert_switch_state()==mrs::desktop::Application::LiveInsertSwitchState::pending)
        throw std::runtime_error("Finish the instrument switch before opening its editor");
    const auto snapshot=project();
    const auto* active=liveRuntimeInserts(channel,*snapshot);
    const auto& inserts=active?*active:profile.inserts;
    auto at=std::find_if(inserts.begin(),inserts.end(),
        [&](const auto& fx){return fx.id==slot;});
    // The Timeline editor glyph addresses the channel's configured instrument
    // slot. The loaded Patch can supply a different VSTi and insert ID.
    if(profile.instrument&&active&&!active->empty()&&!profile.inserts.empty()&&
       slot==profile.inserts.front().id)
        at=inserts.begin();
    if(at==inserts.end())throw std::runtime_error("Channel plugin changed; reopen the FX menu");
    if(at->kind!=mrs::InsertKind::vst3)throw std::runtime_error("Choose a VST3 plugin editor");
    if(profile.instrument&&at==inserts.begin()&&canAuthorLiveInstrument()) {
        const auto loaded=liveLoadedPatches.find(channel);
        if(loaded!=liveLoadedPatches.end()) {
            const live::InstrumentPatchReference ref{channel,loaded->second.patchId,loaded->second.subPatchId};
            if(liveInstrumentRefActive(ref)) {
                openLiveRackEditor(ref);
                return;
            }
        }
    }

    // An explicit editor request may prepare a channel when a saved VST3 is
    // available. Monitor follows valid Audio/MIDI input routing; transport stays stopped.
    if(!liveInputTrack(channel))activateLiveChannel(channel);
    const auto track=liveInputTrack(channel);
    if(!track)throw std::runtime_error("Cannot activate the channel plugin editor");
    retireEditedLiveInstrument(channel);
    openInsert(*track,at->id);
}
void Desktop::syncAutomaticLiveMonitoring() {
    if (!liveDocument || !liveDocument->projects.empty() ||
        (!standaloneLive && !testing) || app.recording() ||
        livePendingItem.isNotEmpty() || livePlaybackLoading ||
        !app.audio_running() || app.audio_name()=="Offline clock (no sound)" ||
        app.audio_name()=="Disconnected")
        return;
    liveAutoMonitorError.clear();
    const auto show=liveDocument->interfaceState;
    if(const auto* channels=show["channels"].getArray())for(const auto& row:*channels) {
        const auto channel=row["id"].toString();
        if(row["type"].toString()=="Playback" || !row["liveInput"].isObject() ||
           liveInputTrack(channel)) continue;
        try {
            const auto profile=live::decodeLiveInputProfile(row["liveInput"]);
            // Instrument requires both an explicit MIDI port and its VSTi.
            // MIDI Off / incomplete presets never start a synth by surprise.
            if(profile.instrument && (profile.midiInput.isEmpty() || profile.inserts.empty()))continue;
            activateLiveChannel(channel); // Validates device/ports/routes/plugins before publication.
        } catch(const std::exception& error) {
            if(liveAutoMonitorError.isNotEmpty())liveAutoMonitorError+="\n";
            liveAutoMonitorError+=row["name"].toString()+": "+juce::String::fromUTF8(error.what());
            mrs::diagnostics::event("live_auto_monitor_skipped "+channel.toStdString()+" "+error.what());
        }
    }
}
void Desktop::startLiveAudioInput(int input,const juce::String& requested,bool stereo) {
    const auto channel=inputChannel(*this,requested);
    configureLiveInput(channel,input,stereo,{});
}
void Desktop::releaseLiveInput(const juce::String& requested) {
    const auto channel=requested.isEmpty()?(liveChannelTracks.empty()?juce::String{}:liveChannelTracks.begin()->first):requested;
    if(!liveInputTrack(channel))return;
    auto state=liveDocument->interfaceState.clone();captureLiveInputs(state);
    const auto snapshot=project();std::vector<mrs::Track> tracks;
    for(const auto& [other,id]:liveChannelTracks)if(other!=channel)
        for(const auto& track:snapshot->tracks)if(track.id==id)tracks.push_back(track);
    closeEditors();app.update_live_channels(liveInputTracks(),std::move(tracks));liveChannelTracks.erase(channel);
    liveLoadedPatches.erase(channel);
    liveDocument->interfaceState=state;updateLiveDirty();++liveUiRevision;
}
void Desktop::setLiveChannelMix(const juce::String &id, double gain, double pan, bool mute, bool solo) {
    if(!liveDocument)throw std::runtime_error("Open a MR Live show first");
    auto row=live::find(liveDocument->interfaceState,"channels",id);
    if(!row.isObject())throw std::runtime_error("Live channel no longer exists");
    const auto oldMix=liveMixValues(row);
    const LiveMixValues newMix{gain,pan,mute,solo};
    if(sameLiveMix(oldMix,newMix))return;
    if(!std::isfinite(gain)||!std::isfinite(pan)||gain < -60.||gain > 12.||pan < -1.||pan > 1.)
        throw std::runtime_error("Invalid Live channel mix");
    app.cancel_mix_preview();
    liveShowEditing=true;
    liveUndo.beginNewTransaction("Channel mix");
    liveUndo.perform(new LiveChannelMixEdit(*this,id,oldMix,newMix));
    liveUndo.beginNewTransaction();
}
void Desktop::previewLiveChannelMix(const juce::String &id, double gain, double pan, bool mute, bool solo) {
    if (const auto target=liveInputTrack(id)) {
        mrs::Track::Mix mix;
        mix.gain=static_cast<float>(std::pow(10.,gain/20.));
        mix.pan=static_cast<float>(pan);mix.mute=mute;mix.solo=solo;
        if(std::isfinite(gain) && std::isfinite(pan) && mix.gain>=0.f &&
           mix.gain<=mrs::Track::Mix::maximum_gain && mix.pan>=-1.f && mix.pan<=1.f)
            app.preview_mix(*target,mix,project()->master_gain);
        return;
    }
    if (!liveDocument || !livePlaybackReady()) return;
    if(!std::isfinite(gain)||!std::isfinite(pan)||gain < -60.||gain > 12.||pan < -1.||pan > 1.)
        return;
    const auto& state=liveDocument->interfaceState;
    if(!live::find(state,"channels",id).isObject())return;
    const live::PlaybackMixOverride transientMix{id,gain,pan,mute,solo};
    const auto item=state["currentItem"].toString();
    const auto rows=live::playbackRows(state,item);
    std::vector<std::pair<mrs::Id,mrs::Track::Mix>> mixes;
    const auto current=project();
    for(std::size_t i=0;i<rows.size() && i<current->tracks.size();++i) {
        const auto mix=live::playbackMix(state,item,rows[i],&transientMix);
        mix.validate();
        mixes.emplace_back(current->tracks[i].id,mix);
    }
    app.preview_mixes(mixes,current->master_gain);
}
void Desktop::setLivePlaybackTrim(double start, double end) {
    if (!livePlaybackReady())
        throw std::runtime_error("Playback is not ready");
    if (!std::isfinite(start) || !std::isfinite(end) || start < 0. || end <= start)
        throw std::runtime_error("Invalid Playback trim range");
    const auto id = liveDocument->interfaceState["currentItem"].toString();
    editLiveInterface("Trim Playback", [&](auto &state) {
        auto row = live::playbackStem(state, id, livePlaybackStem);
        live::put(row, "trimStart", start);
        live::put(row, "trimEnd", end);
    });
    syncLivePlayback();
}
std::size_t Desktop::livePlaybackIndex() const {
    if (!liveDocument || livePlaybackStem.isEmpty())
        return 0;
    const auto rows =
        live::playbackRows(liveDocument->interfaceState, liveDocument->interfaceState["currentItem"].toString());
    for (std::size_t i = 1; i < rows.size(); ++i)
        if (rows[i]["id"].toString() == livePlaybackStem)
            return i;
    return 0;
}
void Desktop::requireLiveRepair(const juce::String& item,bool global){
    if(!liveDocument||app.recording())throw std::runtime_error("Open a show and stop recording before repairing sources");
    if(liveAutoToken&&(liveAutoItem==item||global)){
        if(!app.cancel_staged_playback())throw std::runtime_error("Item transition in progress; retry repair");
        if(app.playback_token()==liveAutoToken)syncLivePlayback();
        else{liveAutoKey.clear();liveAutoToken=0;}
    }
    if((global||liveDocument->interfaceState["currentItem"].toString()==item)&&app.engine()->state().playback==mrs::PlaybackState::playing)
        throw std::runtime_error("Pause or stop before repairing active outputs or media");
}
void Desktop::repairLivePlaybackOutputs(const juce::String& item,const juce::String& stem){
    requireLiveRepair(item);const bool active=liveDocument->interfaceState["currentItem"].toString()==item;
    editLiveInterface("Repair Playback output",[&](auto& state){auto row=live::playbackStem(state,item,stem);
        if(!row.isObject())throw std::runtime_error("Playback source was removed");
        live::put(row,"outputs",juce::Array<juce::var>());
    });
    if(active)livePlaybackError.clear();
    liveFailedPlaybackKey.clear();syncLivePlayback();
}
void Desktop::setLivePlaybackOutputs(const std::vector<int> &outputs) {
    if (!liveDocument || app.recording() || app.engine()->state().playback == mrs::PlaybackState::playing)
        throw std::runtime_error("Pause or stop Playback before routing audio");
    const auto active = app.active_outputs();
    for (const auto output : outputs)
        if (std::find(active.begin(), active.end(), output) == active.end())
            throw std::runtime_error("Enable the physical output in Audio settings first");
    const auto id = liveDocument->interfaceState["currentItem"].toString();
    if (!live::playbackStem(liveDocument->interfaceState, id, livePlaybackStem).isObject())
        throw std::runtime_error("Choose a Playback stem first");
    editLiveInterface("Playback output", [&](auto &state) {
        auto row = live::playbackStem(state, id, livePlaybackStem);
        juce::Array<juce::var> channels;
        for (int output : outputs)
            channels.add(output);
        live::put(row, "outputs", channels);
    });
    if (!project()->clips.empty())
        livePlaybackError.clear();
    syncLivePlayback();
}
void Desktop::setLiveCue(bool cue) {
    if (app.recording())
        throw std::runtime_error("Stop recording before changing Cue");
    if (!liveDocument)
        throw std::runtime_error("Open a show first");
    const auto id = liveDocument->interfaceState["currentItem"].toString();
    if (!live::playbackStem(liveDocument->interfaceState, id, livePlaybackStem).isObject())
        throw std::runtime_error("Choose a stem first");
    editLiveInterface("Playback / Cue role", [&](auto &state) {
        auto stem = live::playbackStem(state, id, livePlaybackStem);
        live::put(stem, "cue", cue);
    });
    syncLivePlayback();
}
void Desktop::setLiveAudio(double gain, mrs::audio::ClickSettings click) {
    if (app.recording())
        throw std::runtime_error("Stop recording before changing Live audio");
    click.validate();
    editLiveInterface("Live Playback / Click", [&](auto &state) {
        auto settings = live::map(live::performance(state), "nativeLiveAudio");
        live::put(settings, "gain", gain);
        auto value = live::object();
        live::put(value, "enabled", click.playback);
        live::put(value, "accent", click.accent);
        live::put(value, "level", click.level);
        juce::Array<juce::var> outputs;
        if (click.output_left >= 0)
            outputs.add(click.output_left);
        if (click.output_right >= 0)
            outputs.add(click.output_right);
        live::put(value, "outputs", outputs);
        live::put(settings, "click", value);
    });
    livePlaybackError.clear();
    syncLivePlayback();
}
void Desktop::removeLivePlaybackStem() {
    if (!liveDocument || livePlaybackStem.isEmpty())
        throw std::runtime_error("The primary Playback cannot be removed here");
    const auto id = liveDocument->interfaceState["currentItem"].toString(), stem = livePlaybackStem;
    editLiveInterface("Remove Playback stem", [&](auto &state) {
        auto stems = live::playback(state, id)["stems"];
        for (int i = stems.size(); --i >= 0;)
            if (stems[i]["id"].toString() == stem)
                stems.getArray()->remove(i);
    });
    livePlaybackStem.clear();
    syncLivePlayback();
}
bool Desktop::livePlaybackReady() const {
    if (!liveDocument || livePlaybackLoading || livePlaybackError.isNotEmpty() || app.wav_import_status().busy)
        return false;
    const auto id = liveDocument->interfaceState["currentItem"].toString();
    const auto rows = live::playbackRows(liveDocument->interfaceState, id);
    return id == livePlaybackItem && !rows.empty() &&
           livePlaybackMediaKey == live::playbackMediaKey(liveDocument->interfaceState, id) &&
           project()->tracks.size() == rows.size() + liveChannelTracks.size() &&
           app.playback_sources().size() == rows.size();
}
bool Desktop::liveTransportReady() const {
    if (livePlaybackReady())
        return true;
    if (!liveDocument || livePlaybackLoading || livePlaybackError.isNotEmpty())
        return false;
    const auto &state = liveDocument->interfaceState;
    const auto id = state["currentItem"].toString();
    return live::find(state, "items", id).isObject() && live::playbackRows(state, id).empty() &&
           live::liveClick(state).playback && liveMusicalKey == live::canonical(live::musicalVersion(state, id));
}
std::shared_ptr<mrs::desktop::Application::PlaybackPreparation> Desktop::prepareLivePlayback(const juce::String &id) {
    const auto &state = liveDocument->interfaceState;
    const auto key = live::playbackMediaKey(state, id) + ":" + juce::String(project()->sample_rate);
    for (auto &entry : livePreparedItems)
        if (entry.id == id && entry.key == key) {
            livePhaseEvent("prepare_media", id, 0., "source=cache");
            return entry.media;
        }
    for (auto it = livePreparedItems.begin(); it != livePreparedItems.end();) {
        if (it->id == id) {
            app.cancel_playback(it->media);
            it = livePreparedItems.erase(it);
        } else
            ++it;
    }
    std::vector<std::filesystem::path> paths;
    for (const auto &row : live::playbackRows(state, id))
        paths.emplace_back(row["file"].toString().toWideCharPointer());
    const auto mediaStart = juce::Time::getMillisecondCounter();
    auto media = app.prepare_playback(paths);
    livePhaseEvent("prepare_media", id, livePhaseMs(mediaStart),
                   "source=decode files=" + std::to_string(paths.size()));
    livePreparedItems.push_back({id, key, media});
    while (livePreparedItems.size() > 3) {
        auto victim = std::find_if(livePreparedItems.begin(), livePreparedItems.end(), [&](const auto &entry) {
            return entry.id != state["currentItem"].toString() && entry.id != livePendingItem && entry.id != id;
        });
        if (victim == livePreparedItems.end())
            break;
        app.cancel_playback(victim->media);
        livePreparedItems.erase(victim);
    }
    return media;
}
void Desktop::syncLivePreload() {
    if (!liveDocument || !liveDocument->projects.empty())
        return;
    if (!liveChannelTracks.empty()) {
        // WAV-only prepared graph handoff cannot retire a running monitor/VST3.
        // Keep the current shared Engine and input graph alive, never stage the next WAV.
        app.cancel_staged_playback();
        liveAutoKey.clear(); liveAutoToken = 0;
        // This is a next-Item scheduling status, not an error from
        // Patch/Sub-patch Capture or VST3 authoring.
        liveNextStatus = "Next Item: automatic transition unavailable with active Live Input; stop before changing Items";
        return;
    }
    const auto &state = liveDocument->interfaceState;
    const auto nextEntry = live::nextPerformanceEntry(state, liveCurrentEntry);
    const auto id = nextEntry["itemId"].toString();
    const auto key = nextEntry["id"].toString() + id + live::playbackMediaKey(state, id) + ":" +
                     juce::String(project()->sample_rate);
    try {
        if (key != liveNextKey) {
            liveNextKey = key;
            liveNextItem = id;
            liveNextStatus.clear();
            if (id.isNotEmpty())
                prepareLivePlayback(id);
        }
        if (id.isEmpty()) { app.cancel_staged_playback();liveAutoKey.clear();liveAutoToken=0;return; }
        const auto found = std::find_if(livePreparedItems.begin(), livePreparedItems.end(),
                                        [&](const auto &entry) { return entry.id == id; });
        if (found == livePreparedItems.end())
            return;
        const auto status = app.playback_preparation(found->media);
        const auto name = live::find(state, "items", id)["name"].toString();
        liveNextStatus = "Next: " + name + " вЂ” " +
                         (status.busy ? "preparing " + juce::String(static_cast<int>(status.progress * 100)) + "%"
                          : status.message.empty() ? "media ready"
                                                   : "unavailable: " + juce::String::fromUTF8(status.message.c_str()));
        const auto stageKey=key+live::canonical(live::musicalVersion(state,id))+live::playbackMixKey(state,id)+live::playbackRegionsKey(state,id)+
            live::performanceKey(state,id)+live::performanceKey(state,livePlaybackItem)+live::playbackMixKey(state,livePlaybackItem)+
            live::canonical(live::liveAudio(state));
        if(!status.busy&&status.message.empty()&&liveRuntimeToken&&app.audio_running()&&livePendingItem.isEmpty()&&
           (liveAutoKey!=stageKey||app.staged_playback_token()==0)){
            const auto token=++liveTokenSerial;
            app.stage_playback(found->media,performanceLayout(state,id,project()->sample_rate,token),liveRuntimeToken);
            liveAutoToken=token;liveAutoItem=id;liveAutoEntry=nextEntry["id"].toString();liveAutoKey=stageKey;
        }
        if(app.staged_playback_token())liveNextStatus="Next: "+name+" вЂ” audio ready; graph prepared";
        const auto boundary=app.engine()->performance_status();
        if((boundary.action==mrs::PerformanceAction::next||boundary.action==mrs::PerformanceAction::next_stopped)&&
           app.engine()->state().playback==mrs::PlaybackState::stopped)
            liveNextStatus+="; waiting at item end";

    } catch (const std::exception &error) {
        liveNextStatus = "Next: unavailable вЂ” " + juce::String::fromUTF8(error.what());
    }
}
void Desktop::cancelLiveSwitch() {
    const auto id = livePendingItem;
    if (id.isEmpty())
        return;
    for (auto it = livePreparedItems.begin(); it != livePreparedItems.end();) {
        if (it->id == id) {
            app.cancel_playback(it->media);
            it = livePreparedItems.erase(it);
        } else
            ++it;
    }
    livePendingItem.clear();
    livePendingEntry.clear();
    livePlaybackLoading = false;
    liveSwitchStartMs = 0;
    liveSwitchItem.clear();
    livePreloadError = "Item switch cancelled";
    if (liveNextItem == id)
        liveNextStatus = "Next: cancelled";
}
void Desktop::stepLiveItem(int direction) {
    if (!liveDocument)
        return;
    const auto entry = live::neighborEntry(liveDocument->interfaceState, direction, liveCurrentEntry);
    const auto id = entry["itemId"].toString();
    if (id.isNotEmpty())
        selectLiveItem(id, entry["id"].toString());
}
void Desktop::syncLivePlayback() {
    if (!liveDocument || !liveDocument->projects.empty())
        return;
    app.poll_playback_transition();
    if(liveAutoToken&&app.playback_token()==liveAutoToken){
        const auto id=liveAutoItem;liveRuntimeToken=liveAutoToken;liveAutoToken=0;liveAutoKey.clear();
        live::put(liveDocument->interfaceState,"currentItem",id);liveCurrentEntry=liveAutoEntry;
        livePlaybackItem=id;livePlaybackStore=app.services().projects;
        livePlaybackMediaKey=live::playbackMediaKey(liveDocument->interfaceState,id);
        livePlaybackFile=live::playback(liveDocument->interfaceState,id)["file"].toString();
        liveMusicalKey=live::canonical(live::musicalVersion(liveDocument->interfaceState,id));
        livePerformanceKey=live::performanceKey(liveDocument->interfaceState,id);
        livePlaybackMixKey=live::playbackMixKey(liveDocument->interfaceState,id);
        livePlaybackRegionsKey=live::playbackRegionsKey(liveDocument->interfaceState,id);
        livePlaybackError.clear();
        liveEmptyRevision=std::pair{app.services().projects->state().revision,app.graphs()->state().revision};
        visualTransport.reset();lastVisualSample=0;lastDisplayState={};
        selectedTrack.reset();selectedClip.reset();++liveUiRevision;++liveTimelineFocusRevision;refresh(true);
    }
    bool changed = false;
    const auto selectedId = liveDocument->interfaceState["currentItem"].toString();
    const auto selectedIndex = live::entryIndex(liveDocument->interfaceState, selectedId, liveCurrentEntry);
    const auto selectedEntry =
        selectedIndex < 0
            ? juce::String()
            : live::activeSetlist(liveDocument->interfaceState)["entries"][selectedIndex]["id"].toString();
    if (selectedEntry != liveCurrentEntry) {
        liveCurrentEntry = selectedEntry;
        ++liveUiRevision;
        ++liveTimelineFocusRevision;
    }
    const auto id =
        livePendingItem.isNotEmpty() ? livePendingItem : liveDocument->interfaceState["currentItem"].toString();
    if (!live::find(liveDocument->interfaceState, "items", id).isObject()) {
        livePendingItem.clear();
        livePlaybackLoading = false;
        if (livePlaybackItem.isNotEmpty()) {
            auto empty = app.prepare_playback({});
            app.activate_playback(empty, {});
            livePlaybackItem.clear();
            livePlaybackFile.clear();
            livePlaybackMediaKey.clear();
            liveMusicalKey.clear();
            liveAudioKey.clear();
            liveEmptyRevision = std::pair{app.services().projects->state().revision, app.graphs()->state().revision};
            refresh(true);
        }
        syncLivePreload();
        return;
    }
    const auto row = live::playback(liveDocument->interfaceState, id);
    const auto rows = live::playbackRows(liveDocument->interfaceState, id);
    const auto file = row["file"].toString();
    const auto mediaKey = live::playbackMediaKey(liveDocument->interfaceState, id);
    juce::String deviceKey;
    for (int output : app.active_outputs())
        deviceKey += juce::String(output) + ":";
    const auto music = live::musicalVersion(liveDocument->interfaceState, id);
    const auto musicKey = live::canonical(music);
    const auto failureKey = id + live::canonical(row) + live::canonical(live::liveAudio(liveDocument->interfaceState)) +
                            musicKey + deviceKey + live::playbackRegionsKey(liveDocument->interfaceState,id)+live::performanceKey(liveDocument->interfaceState,id);
    const bool mediaChanged = (livePendingItem.isNotEmpty() && livePendingEntry != liveCurrentEntry) ||
                              livePlaybackStore != app.services().projects || livePlaybackItem != id ||
                              livePlaybackMediaKey != mediaKey ||
                              (livePlaybackError.isNotEmpty() && livePlaybackDeviceKey != deviceKey);
    if (!mediaChanged)
        livePlaybackLoading = false;
    if (mediaChanged) {
        if (liveFailedPlaybackKey == failureKey)
            return;
        if (liveSwitchStartMs == 0 || liveSwitchItem != id) {
            liveSwitchStartMs = juce::Time::getMillisecondCounter();
            liveSwitchItem = id;
            mrs::diagnostics::event("live_switch_start item=" + id.toStdString());
        }
        if (app.recording())
            throw std::runtime_error("Stop recording before changing Playback");
        std::shared_ptr<mrs::desktop::Application::PlaybackPreparation> media;
        try {
            media = prepareLivePlayback(id);
            const auto status = app.playback_preparation(media);
            livePlaybackLoading = status.busy;
            if (status.busy)
                return; // Existing Core graph/device continues until the entire batch is ready.
            if (!status.message.empty())
                throw std::runtime_error(status.message);
            app.poll_live_insert_switch();
            if(app.live_insert_switch_state()==mrs::desktop::Application::LiveInsertSwitchState::pending)return;
            livePhaseEvent("media_ready", id, livePhaseMs(liveSwitchStartMs));
            auto layout=performanceLayout(liveDocument->interfaceState,id,project()->sample_rate,++liveTokenSerial);
            layout.live_tracks=liveInputTracks();
            const auto installStart = juce::Time::getMillisecondCounter();
            closeEditors(false,true);cancelPreview();app.activate_playback(media,layout);
            livePhaseEvent("install", id, livePhaseMs(installStart));
            liveRuntimeToken=layout.token;livePerformanceKey=live::performanceKey(liveDocument->interfaceState,id);
            visualTransport.reset();lastVisualSample=0;lastDisplayState={};
            liveAutoKey.clear();liveAutoToken=0;
            const bool selected = liveDocument->interfaceState["currentItem"].toString() != id;
            live::put(liveDocument->interfaceState, "currentItem", id);
            const auto entryIndex = live::entryIndex(
                liveDocument->interfaceState, id, livePendingEntry.isNotEmpty() ? livePendingEntry : liveCurrentEntry);
            liveCurrentEntry =
                entryIndex < 0
                    ? juce::String()
                    : live::activeSetlist(liveDocument->interfaceState)["entries"][entryIndex]["id"].toString();
            livePendingEntry.clear();
            livePendingItem.clear();
            livePlaybackLoading = false;
            livePreloadError.clear();
            livePlaybackError.clear();
            liveFailedPlaybackKey.clear();
            livePlaybackItem = id;
            livePlaybackFile = file;
            livePlaybackMediaKey = mediaKey;
            livePlaybackStore = app.services().projects;
            livePlaybackDeviceKey = deviceKey;
            livePlaybackMixKey.clear();
            // activate_playback already installed these exact regions and plan.
            livePlaybackRegionsKey=live::playbackRegionsKey(liveDocument->interfaceState,id);
            liveMusicalKey = musicKey;
            liveAudioKey.clear();
            selectedTrack.reset();
            selectedClip.reset();
            if (livePlaybackIndex() == 0)
                livePlaybackStem.clear();
            if (selected) {
                liveShowEditing = true;
                updateLiveDirty();
            }
            // #289 A-Upd1: the item switch is complete; adopt its default
            // channel patches. Failures keep the previous chain audible.
            const auto patchStart = juce::Time::getMillisecondCounter();
            const auto insertsBefore = app.insert_generation();
            applyLiveItemDefaultPatches();
            livePhaseEvent("patches", id, livePhaseMs(patchStart),
                           "insert_generation=" + std::to_string(insertsBefore) + "->" +
                               std::to_string(app.insert_generation()));
            // Completion is the focus boundary, including another occurrence
            // of the same item whose media preparation finished asynchronously.
            ++liveTimelineFocusRevision;
            ++liveUiRevision;
            changed = true;
            refresh(true);
            livePhaseEvent("total", id, livePhaseMs(liveSwitchStartMs));
            liveSwitchStartMs = 0;
            liveSwitchItem.clear();
        } catch (const std::exception &error) {
            livePlaybackLoading = false;
            const auto reason = juce::String::fromUTF8(error.what());
            livePhaseEvent("failed", id, livePhaseMs(liveSwitchStartMs), error.what());
            liveSwitchStartMs = 0;
            liveSwitchItem.clear();
            if (livePendingItem.isNotEmpty()) {
                livePreloadError = "Cannot switch: " + reason;
                if (id == liveNextItem)
                    liveNextStatus = livePreloadError;
                livePendingItem.clear();
                livePendingEntry.clear();
            } else {
                livePlaybackError = reason;
                liveFailedPlaybackKey = failureKey;
            }
            for (auto it = livePreparedItems.begin(); it != livePreparedItems.end();) {
                if (it->id == id && (!media || !app.playback_preparation(media).message.empty())) {
                    app.cancel_playback(it->media);
                    it = livePreparedItems.erase(it);
                } else
                    ++it;
            }
            return;
        }
    } else if (musicKey != liveMusicalKey) {
        const auto projection = live::musicalProjection(music);
        app.set_musical_data(projection.time, projection.chords, projection.sections);
        liveMusicalKey = musicKey;livePerformanceKey.clear();
        changed = true;
    }
    const auto audioKey = live::canonical(live::liveAudio(liveDocument->interfaceState)) + deviceKey;
    if (audioKey != liveAudioKey) {
        try {
            app.set_click_settings(live::liveClick(liveDocument->interfaceState));
            liveAudioKey = audioKey;
        } catch (const std::exception &error) {
            app.stop();
            app.set_click_settings({});
            liveAudioKey = audioKey; // Retry only after an explicit settings/device change.
            livePlaybackError = juce::String::fromUTF8(error.what());
            return;
        }
    }
    if (livePlaybackReady()) {
        const auto key = live::playbackMixKey(liveDocument->interfaceState, id);
        if (key != livePlaybackMixKey) {
            const auto snapshot = project();
            const auto active = app.active_outputs();
            // Validate the complete batch before any Core trim/route is published.
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto frames = app.source_frames(app.playback_sources()[i].id);
                const auto start = static_cast<mrs::Sample>(
                    std::llround(static_cast<double>(rows[i]["trimStart"]) * snapshot->sample_rate));
                const auto end = rows[i]["trimEnd"].isVoid()
                                     ? frames
                                     : static_cast<mrs::Sample>(std::llround(static_cast<double>(rows[i]["trimEnd"]) *
                                                                             snapshot->sample_rate));
                bool valid = start >= 0 && end > start && end <= frames;
                for (const auto output : live::playbackOutputs(rows[i]))
                    valid = valid && std::find(active.begin(), active.end(), output) != active.end();
                if (!valid) {
                    livePlaybackError =
                        "Playback trim or output is unavailable. Check WAV sources and active Audio outputs.";
                    app.stop();
                    liveEmptyRevision =
                        std::pair{app.services().projects->state().revision, app.graphs()->state().revision};
                    return;
                }
            }
            const auto regionsKey=live::playbackRegionsKey(liveDocument->interfaceState,id);
            if(regionsKey!=livePlaybackRegionsKey){
                app.set_playback_regions(live::playbackStemLayouts(liveDocument->interfaceState,id,snapshot->sample_rate));
                livePlaybackRegionsKey=regionsKey;livePerformanceKey.clear();
            }
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto outputs = live::playbackOutputs(rows[i]);
                if (project()->tracks[i].hardware_outputs != outputs)
                    app.set_hardware_output(project()->tracks[i].id, outputs);
                auto mix = live::playbackMix(liveDocument->interfaceState, id, rows[i]);
                app.set_track_mix(project()->tracks[i].id, mix);
            }
            livePlaybackMixKey = key;
            changed = true;
        }
    }
    // Region publication can change the implicit item end. Finish its plan in
    // this synchronization pass, before callers can start playback.
    const auto policyKey=live::performanceKey(liveDocument->interfaceState,id);
    if(policyKey!=livePerformanceKey){
        const auto projection=live::musicalProjection(music);
        const auto snapshot=project();mrs::Sample end{};for(const auto& clip:snapshot->clips)end=(std::max)(end,clip.start+clip.length);
        const mrs::Timeline clock(projection.time,snapshot->sample_rate);const auto& meter=projection.time.meters.front();
        const auto renderedBars=static_cast<double>(clock.to_ticks(end))/(4.*mrs::ppq*meter.numerator/meter.denominator);
        auto policy=live::preparePerformancePlan(liveDocument->interfaceState,id,projection.time,projection.sections,snapshot->sample_rate,renderedBars);
        if(end>0&&liveDocument->interfaceState["performance"]["arrangement"][juce::Identifier(id)]["length"].isVoid()){
            const auto musicalEnd=clock.to_samples(static_cast<mrs::Tick>(std::llround(
                live::authoredMusicalEndBars(liveDocument->interfaceState,id)*4.*mrs::ppq*meter.numerator/meter.denominator)));
            policy.end=(std::min)((std::max)(end,musicalEnd),clock.to_samples(static_cast<mrs::Tick>(4096.*4.*mrs::ppq*meter.numerator/meter.denominator)));
            std::erase_if(policy.sections,[&](const auto& section){return section.start>=policy.end;});
            for(auto& section:policy.sections)if(section.end>policy.end){
                section.end=policy.end;
                if(section.mode==mrs::PerformanceMode::stop||section.mode==mrs::PerformanceMode::loop)section.mode=mrs::PerformanceMode::normal;
            }
        }
        app.set_performance_plan(std::move(policy));livePerformanceKey=policyKey;
    }
    if (changed)
        liveEmptyRevision = std::pair{app.services().projects->state().revision, app.graphs()->state().revision};
    syncLivePatchSchedule();
    syncLivePreload();
}
void Desktop::syncLiveInstrumentPool() {
    // Hosted processors are created/retired on the same thread as the other
    // Live insert graphs. A vendor may pump window messages during loading.
    if(liveInstrumentPreparing)return;
    const juce::ScopedValueSetter<bool> preparing(liveInstrumentPreparing,true);
    const auto config=liveDocument&&liveDocument->projects.empty()
        ? app.live_instrument_graph_config() : std::nullopt;
    const auto device=app.audio_device_generation();
    if(config!=liveInstrumentPoolConfig||device!=liveInstrumentDeviceGeneration) {
        liveInstrumentWarmup.clear();
        liveInstrumentPool.clear();
        liveInstrumentPoolRevision.reset();
        liveInstrumentPoolConfig=config;
        liveInstrumentDeviceGeneration=device;
    }
    if(!config||app.recording()||livePlaybackLoading||livePendingItem.isNotEmpty())return;
    mrs::audio::RealtimeState head;
    if(!app.engine()->try_state(head)||!app.audio_running())return;

    const auto poolRevision=std::pair{liveUiRevision,liveEdits.mutation};
    if(liveInstrumentPoolRevision!=poolRevision) {
        const auto& state=liveDocument->interfaceState;
        decltype(liveInstrumentPool) reconciledPool;
        std::map<juce::String,std::vector<std::shared_ptr<PreparedLiveInstrument>>> sounds;
        for(const auto& [ref,sound]:liveInstrumentPool)
            if(!sound->inserts.empty())
                sounds[ref.channelId].push_back(sound);
        std::vector<std::shared_ptr<PreparedLiveInstrument>> warmup;
        std::set<PreparedLiveInstrument*> queued;
        for(const auto& ref:live::setlistInstrumentPatches(state)) {
            auto sound=std::make_shared<PreparedLiveInstrument>();
            const auto patch=live::find(live::find(state,"channels",ref.channelId),"patches",ref.patchId);
            const auto sub=ref.subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",ref.subPatchId);
            try {
                if(ref.subPatchId.isNotEmpty()&&!sub.isObject())
                    throw std::runtime_error("Timeline references a missing Sub-patch");
                auto inserts=live::completeLiveSubPatchInserts(state,patch,sub);
                if(inserts.empty()||inserts.front().kind!=mrs::InsertKind::vst3)
                    throw std::runtime_error("The first Live instrument slot requires a VST3 instrument");
                const bool explicitParameters=sub["overrides"].isArray()&&sub["overrides"].size()>0;
                auto& known=sounds[ref.channelId];
                const auto equivalent=std::find_if(known.begin(),known.end(),[&](const auto& saved) {
                    return saved->explicitParameters==explicitParameters&&saved->inserts==inserts;
                });
                if(equivalent!=known.end())sound=*equivalent;
                else {
                    sound->inserts=std::move(inserts);
                    sound->explicitParameters=explicitParameters;
                    known.push_back(sound);
                }
                if(!sound->graph&&sound->error.isEmpty()&&queued.insert(sound.get()).second)
                    warmup.push_back(sound);
            } catch(const std::exception& error) {
                sound->error=juce::String::fromUTF8(error.what());
            }
            reconciledPool.emplace(ref,std::move(sound));
        }
        // Retiring one reference must leave a shared sound alive if another
        // block still needs it. Preparation order follows the setlist.
        liveInstrumentPool.swap(reconciledPool);
        std::reverse(warmup.begin(),warmup.end());
        liveInstrumentWarmup.swap(warmup);
        liveInstrumentPoolRevision=poolRevision;
    }
    if(head.playback!=mrs::PlaybackState::stopped||liveInstrumentWarmup.empty())return;
    auto sound=std::move(liveInstrumentWarmup.back());
    liveInstrumentWarmup.pop_back();
    try {
        auto graph=app.prepare_live_instrument_graph(sound->inserts,sound->explicitParameters);
        // Hosted VST3 graphs report live_safe=false. That report is not a
        // preparation failure; routing and handoff eligibility are separate.
        if(!graph)throw std::runtime_error("The prepared instrument is unavailable");
        sound->graph=std::move(graph);
    } catch(const std::exception& error) {
        sound->error=juce::String::fromUTF8(error.what());
    }
}
const std::vector<mrs::NativeInsert>* Desktop::liveRuntimeInserts(
    const juce::String& channel,const mrs::Project& snapshot) const {
    const auto id=liveInputTrack(channel);
    if(!id)return nullptr;
    const auto track=std::find_if(snapshot.tracks.begin(),snapshot.tracks.end(),
                                  [&](const auto& row){return row.id==*id;});
    return track==snapshot.tracks.end()?nullptr:&track->inserts;
}
bool Desktop::usesLiveInstrumentPool(const juce::String& item,const juce::String& channel) const {
    const auto& state=liveDocument->interfaceState;
    const auto row=live::find(state,"channels",channel);
    return row["type"].toString()=="Instrument"&&static_cast<int>(row["liveInput"]["version"])==2&&
           live::entryIndex(state,item,liveCurrentEntry)>=0;
}
void Desktop::retireEditedLiveInstrument(const juce::String& channel) {
    const auto identity=app.insert_runtime_identity(liveInputTrack(channel));
    const auto dropped=std::erase_if(liveInstrumentPool,[&](const auto& entry) {
        const auto& graph=entry.second->graph;
        return entry.first.channelId==channel&&graph&&graph->instance_identity()==identity;
    });
    if(dropped)liveInstrumentPoolRevision.reset();
}
live::InstrumentOutput Desktop::liveInstrumentOutput(const live::InstrumentPatchReference& ref) const {
    if(!liveDocument)return {};
    const auto row=live::find(liveDocument->interfaceState,"channels",ref.channelId);
    const auto patch=live::find(row,"patches",ref.patchId);
    const auto sub=ref.subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",ref.subPatchId);
    return live::instrumentOutput(patch,sub);
}
bool Desktop::liveInstrumentRefActive(const live::InstrumentPatchReference& ref) const {
    const auto active=liveLoadedPatches.find(ref.channelId);
    const auto track=liveInputTrack(ref.channelId);
    return track&&active!=liveLoadedPatches.end()&&active->second.runtimeIdentity!=0&&
           active->second.runtimeIdentity==app.insert_runtime_identity(track)&&
           active->second.patchId==ref.patchId&&active->second.subPatchId==ref.subPatchId;
}
void Desktop::previewLiveInstrumentOutput(const live::InstrumentPatchReference& ref,live::InstrumentOutput output) {
    if(liveInstrumentRefActive(ref))
        if(const auto track=liveInputTrack(ref.channelId))
            app.set_live_instrument_output(*track,output.gain,output.bypass);
}
void Desktop::syncLiveInstrumentOutputs() {
    for(const auto& [channel,loaded]:liveLoadedPatches) {
        const live::InstrumentPatchReference ref{channel,loaded.patchId,loaded.subPatchId};
        previewLiveInstrumentOutput(ref,liveInstrumentOutput(ref));
    }
}
void Desktop::setLiveInstrumentOutput(const live::InstrumentPatchReference& ref,live::InstrumentOutput output) {
    if(app.recording())throw std::runtime_error("Stop recording before editing instrument output");
    auto settings=live::object();
    live::put(settings,"gain",static_cast<double>(output.gain));
    live::put(settings,"bypass",output.bypass);
    live::validateInstrumentOutput(settings);
    live::EditPath path{"channels",live::EditStep::id(ref.channelId),"patches",live::EditStep::id(ref.patchId)};
    if(ref.subPatchId.isNotEmpty()) {
        path.emplace_back("subPatches");
        path.push_back(live::EditStep::id(ref.subPatchId));
    }
    path.emplace_back("instrumentOutput");
    performLiveValuePatch("Instrument output",std::move(path),settings,live::EditImpact::editor);
}
double Desktop::livePatchTimelineBar(mrs::Sample sample) const {
    const auto snapshot=project();
    const auto& meter=snapshot->time.meters.front();
    const double ticksPerBar=4.*mrs::ppq*meter.numerator/meter.denominator;
    return static_cast<double>(mrs::Timeline(snapshot->time,snapshot->sample_rate).to_ticks(sample))/ticksPerBar;
}
void Desktop::toggleLiveRackPower(const live::InstrumentPatchReference& ref) {
    if(!liveDocument||app.recording()||livePlaybackLoading||livePendingItem.isNotEmpty()||
       !livePendingGraphChanges.empty())return;
    auto output=liveInstrumentOutput(ref);
    if(liveInstrumentRefActive(ref)) {
        output.bypass=!output.bypass;
        setLiveInstrumentOutput(ref,output);
        return;
    }
    const auto& state=liveDocument->interfaceState;
    const auto item=state["currentItem"].toString();
    if(item.isEmpty()||item!=livePlaybackItem||!usesLiveInstrumentPool(item,ref.channelId))return;
    mrs::audio::RealtimeState head;
    if(!app.engine()->try_state(head)||head.count_remaining)return;
    const auto timeline=live::timelinePatchAtBar(state,item,ref.channelId,livePatchTimelineBar(head.sample));
    const auto patch=live::find(live::find(state,"channels",ref.channelId),"patches",ref.patchId);
    const auto sub=live::find(patch,"subPatches",ref.subPatchId);
    queueLiveInstrumentPatch({item,ref.channelId,ref.patchId,ref.subPatchId,live::opaqueSubPatch(sub)});
    if(livePendingGraphChanges.empty()&&!liveInstrumentRefActive(ref))return;
    if(output.bypass) {
        output.bypass=false;
        try { setLiveInstrumentOutput(ref,output); }
        catch(...) { livePendingGraphChanges.clear(); throw; }
    }
    if(!livePendingGraphChanges.empty()&&!stageLivePatchChanges())return;
    liveRackTimelineAnchors[ref.channelId]={item,ref.channelId,timeline.patchId,timeline.subPatchId};
}
bool Desktop::canAuthorLiveInstrument() const {
    mrs::audio::RealtimeState transport;
    return liveDocument&&liveDocument->projects.empty()&&!app.recording()&&
           app.engine()->try_state(transport)&&transport.playback==mrs::PlaybackState::stopped&&
           !livePlaybackLoading&&livePendingItem.isEmpty()&&livePendingGraphChanges.empty()&&
           app.live_insert_switch_state()!=mrs::desktop::Application::LiveInsertSwitchState::pending;
}
std::vector<mrs::NativeInsert> Desktop::liveInstrumentEditorInserts(
    const live::InstrumentPatchReference& ref) const {
    if(!liveDocument)throw std::runtime_error("Open an MR Live show first");
    const auto& state=liveDocument->interfaceState;
    const auto channel=live::find(state,"channels",ref.channelId);
    const auto patch=live::find(channel,"patches",ref.patchId);
    const auto sub=ref.subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",ref.subPatchId);
    if(channel["type"].toString()!="Instrument"||!patch.isObject()||live::legacyPatch(patch)||
       (ref.subPatchId.isNotEmpty()&&!sub.isObject()))
        throw std::runtime_error("The instrument sound no longer exists");
    auto inserts=live::completeLiveSubPatchInserts(state,patch,sub);
    if(inserts.empty()||inserts.front().kind!=mrs::InsertKind::vst3)
        throw std::runtime_error("The selected sound has no VST3 instrument");
    return inserts;
}
Desktop::LiveInstrumentEditorSound Desktop::prepareLiveInstrumentEditor(
    const live::InstrumentPatchReference& ref) {
    if(!canAuthorLiveInstrument())
        throw std::runtime_error("Stop Live transport before opening or selecting an instrument sound");
    auto inserts=liveInstrumentEditorInserts(ref);
    const auto& state=liveDocument->interfaceState;
    const auto patch=live::find(live::find(state,"channels",ref.channelId),"patches",ref.patchId);
    const auto sub=live::find(patch,"subPatches",ref.subPatchId);
    const bool explicitParameters=sub["overrides"].isArray()&&sub["overrides"].size()>0;
    const auto pooled=liveInstrumentPool.find(ref);
    const auto track=liveInputTrack(ref.channelId);
    const auto routed=track?app.live_instrument_graph(*track):nullptr;
    std::shared_ptr<mrs::processing::PreparedGraph> graph;
    if(pooled!=liveInstrumentPool.end()&&pooled->second->inserts==inserts&&
       pooled->second->explicitParameters==explicitParameters)
        graph=pooled->second->graph;
    // The edit view owns a graph that cannot be adopted by the audio scheduler.
    // VST3 state capture flushes parameters off-thread and requires this isolation.
    if(graph&&graph!=routed&&!graph->failed()) {
        std::erase_if(liveInstrumentPool,[&](const auto& entry){return entry.second->graph==graph;});
        liveInstrumentPoolRevision.reset();
    } else {
        graph=app.prepare_live_instrument_graph(inserts,explicitParameters);
    }
    return {ref,std::move(inserts),std::move(graph),liveDocumentGeneration,{}};
}
Desktop::LiveInstrumentEditorSettings Desktop::captureLiveInstrumentEditor(
    const LiveInstrumentEditorSound& sound) const {
    // Rack editor graphs are detached from the audio scheduler.
    (void)sound.graph->consume_edits();
    const auto capturedGraph=sound.graph->capture();
    auto captured=sound.inserts;
    auto exposed=captured;
    for(std::size_t i=0;i<captured.size();++i) {
        auto& fx=captured[i];
        if(fx.kind!=mrs::InsertKind::vst3)continue;
        const auto& node=capturedGraph.nodes.at(i);
        if(node.id!=fx.id||node.processor_id!=fx.plugin_path||node.plugin.class_id!=fx.class_id)
            throw std::runtime_error("The editor no longer matches the instrument slot");
        fx.component_state=node.plugin.component;
        fx.controller_state=node.plugin.controller;
        fx.parameters.clear();
        exposed[i]=fx;
        for(const auto& info:sound.graph->parameter_infos(fx.id))
            if(info.automatable&&!info.hidden&&std::isfinite(info.initial)&&info.initial>=0.f&&info.initial<=1.f)
                exposed[i].parameters.push_back({info.id,info.initial});
    }
    return {std::move(captured),std::move(exposed)};
}
void Desktop::saveLiveInstrumentEditor(LiveInstrumentEditorSound& sound,LiveInstrumentEditorSave operation,
                                      const juce::String& name) {
    if(!canAuthorLiveInstrument())
        throw std::runtime_error("Stop Live transport before saving an instrument sound");
    if(sound.showGeneration!=liveDocumentGeneration||!sound.graph||
       sound.inserts!=liveInstrumentEditorInserts(sound.ref))
        throw std::runtime_error("This sound changed in the library. Reload it before saving");
    auto settings=captureLiveInstrumentEditor(sound);
    if(operation==LiveInstrumentEditorSave::update&&sound.saved==settings)return;

    const auto& state=liveDocument->interfaceState;
    auto draft=state.clone();
    const auto& ref=sound.ref;
    auto nextRef=ref;
    auto& channel=live::require(draft,"channels",ref.channelId);
    auto& patch=live::require(channel,"patches",ref.patchId);
    const auto colour=patch["color"].toString();
    const auto parameterBaseline=live::encodeLivePatchParameterBaseline(settings.exposed);
    juce::String action;
    if(operation==LiveInstrumentEditorSave::newPatch) {
        nextRef.patchId=live::addChannelPatch(draft,channel,settings.inserts,name,colour);
        nextRef.subPatchId.clear();
        auto& added=live::require(channel,"patches",nextRef.patchId);
        live::put(added,"parameterBaseline",parameterBaseline);
        live::createDefaultSubPatch(added,colour);
        action="New instrument Patch";
    } else if(operation==LiveInstrumentEditorSave::newSubPatch) {
        const auto trimmed=name.trim();
        if(!live::named(trimmed))throw std::runtime_error("Invalid sub-patch name");
        auto& subs=live::array(patch,"subPatches");
        if(subs.size()>=live::maximumSubPatches)throw std::runtime_error("Sub-patch limit reached (32)");
        for(const auto& existing:subs)
            if(existing["name"].toString().compareIgnoreCase(trimmed)==0)
                throw std::runtime_error("A sub-patch with this name already exists");
        juce::var variant;
        try {
            variant=live::captureSubPatchFromBase(draft,patch,settings.exposed,live::SubPatchCaptureMode::snapshot);
        } catch(const std::runtime_error& error) {
            const auto reason=juce::String::fromUTF8(error.what());
            if(!reason.startsWith("No exposed VST3 parameter changes")&&
               !reason.startsWith("No VST3 state changes detected"))throw;
            variant=live::object();
            live::put(variant,"formatVersion",2);
            live::put(variant,"type","parameters");
            live::put(variant,"overrides",juce::var(juce::Array<juce::var>{}));
        }
        nextRef.subPatchId=live::freshId();
        live::put(variant,"id",nextRef.subPatchId);
        live::put(variant,"name",trimmed);
        live::put(variant,"color",colour);
        live::put(variant,"parameterMonitor",parameterBaseline);
        subs.add(variant);
        action="New instrument Sub-patch";
    } else if(ref.subPatchId.isEmpty()) {
        live::replaceCapturedPatch(draft,ref.channelId,ref.patchId,settings.inserts,parameterBaseline,true);
        action="Update instrument Patch";
    } else {
        const auto sub=live::find(patch,"subPatches",ref.subPatchId);
        auto mode=live::SubPatchCaptureMode::automatic;
        // Vendor preset changes may live exclusively in opaque VST3 state.
        const bool opaqueOnly=sound.saved&&settings.inserts!=sound.saved->inserts&&
            live::sameShowValue(parameterBaseline,live::encodeLivePatchParameterBaseline(sound.saved->exposed));
        if(live::opaqueSubPatch(sub)||opaqueOnly)mode=live::SubPatchCaptureMode::snapshot;
        else if(sub["type"].toString()=="parameters"&&patch["parameterBaseline"].isArray())
            mode=live::SubPatchCaptureMode::parameters;
        auto variant=settings.exposed;
        if(mode==live::SubPatchCaptureMode::parameters) {
            const auto base=live::decodeLivePatchInserts(draft,patch);
            for(std::size_t i=0;i<base.size();++i) {
                variant[i].component_state=base[i].component_state;
                variant[i].controller_state=base[i].controller_state;
            }
        }
        live::replaceCapturedSubPatch(draft,ref.channelId,ref.patchId,ref.subPatchId,variant,mode,true);
        action="Update instrument Sub-patch";
    }
    live::validate(draft);
    const live::EditPath statesPath{"patchStates"};
    performLiveValuePatches(action,{
        live::valuePatch(state,{"channels",live::EditStep::id(ref.channelId),"patches"},channel["patches"]),
        {statesPath,live::editValue(state,statesPath),live::editValue(draft,statesPath)}},
        live::EditImpact::editor|live::EditImpact::timeline|live::EditImpact::cards|live::EditImpact::instrumentLibrary);
    sound.ref=nextRef;
    sound.inserts=liveInstrumentEditorInserts(nextRef);
    sound.saved=std::move(settings);
}
void Desktop::queueLiveInstrumentPatch(const LiveScheduledPatch& target) {
    const auto track=liveInputTrack(target.channelId);
    if(!track)return;
    const auto report=[&](const juce::String& reason) {
        if(livePreloadError.isEmpty()||livePreloadError.startsWith("Patch: "))livePreloadError="Patch: "+reason;
    };
    if(liveInstrumentPoolRevision!=std::pair{liveUiRevision,liveEdits.mutation}||
       liveInstrumentDeviceGeneration!=app.audio_device_generation()||
       liveInstrumentPoolConfig!=app.live_instrument_graph_config()) {
        report("preparing instrument for this setlist");
        return;
    }
    const auto found=liveInstrumentPool.find({target.channelId,target.patchId,target.subPatchId});
    if(found==liveInstrumentPool.end()) {report("instrument state is not in this setlist");return;}
    const auto& sound=found->second;
    if(!sound->graph||sound->graph->failed()) {
        report(sound->error.isNotEmpty()?sound->error:sound->graph?"instrument processing failed":"preparing instrument");
        if(sound->error.isNotEmpty()||sound->graph)liveStoppedInstrumentTargets.erase(target.channelId);
        return;
    }
    if(app.insert_runtime_identity(track)==sound->graph->instance_identity()) {
        liveLoadedPatches[target.channelId]={target.itemId,target.patchId,target.subPatchId,
                                             sound->graph->instance_identity(),target.snapshot};
        const auto output=liveInstrumentOutput({target.channelId,target.patchId,target.subPatchId});
        sound->graph->set_instrument_output(output.gain,output.bypass);
        const auto stopped=liveStoppedInstrumentTargets.find(target.channelId);
        if(stopped!=liveStoppedInstrumentTargets.end())liveStoppedInstrumentTargets.erase(stopped);
        return;
    }
    livePendingGraphChanges.push_back({target,sound->graph,sound});
}
bool Desktop::stageLivePatchChanges() {
    if(livePendingGraphChanges.empty())return false;
    std::vector<mrs::desktop::Application::LiveInsertGraphRequest> requests;
    for(const auto& change:livePendingGraphChanges) {
        const auto track=liveInputTrack(change.choice.channelId);
        if(track) {
            const auto& choice=change.choice;
            const auto output=change.instrument
                ? liveInstrumentOutput({choice.channelId,choice.patchId,choice.subPatchId}):live::InstrumentOutput{};
            requests.push_back({track,change.graph,change.instrument?&change.instrument->inserts:nullptr,
                                output.gain,output.bypass});
        }
    }
    if(requests.empty()){livePendingGraphChanges.clear();return false;}
    closeEditors(false,true);
    try {
        if(!app.stage_insert_graphs_live(requests))livePendingGraphChanges.clear();
    } catch(const std::exception& error) {
        for(const auto& change:livePendingGraphChanges)
            liveStoppedInstrumentTargets.erase(change.choice.channelId);
        livePendingGraphChanges.clear();
        livePreloadError="Patch: "+juce::String::fromUTF8(error.what());
    }
    return !livePendingGraphChanges.empty();
}
void Desktop::resetLivePatchSchedule() {
    liveRackTimelineAnchors.clear();
    liveRackLibraryRefresh.clear();
    liveScheduledPatches.clear();
    livePendingGraphChanges.clear();
    liveStoppedInstrumentTargets.clear();
    livePreparedPatchGraphs.clear();
    liveLookaheadPatchGraphs.clear();
    livePatchPrepareErrors.clear();
    livePatchScheduleItem.clear();
    app.cancel_live_insert_switch();
}
void Desktop::syncLivePatchSchedule() {
    if(!liveDocument || !liveDocument->projects.empty())return;
    mrs::audio::RealtimeState head;
    if(!app.engine()->try_state(head))return;
    if(livePlaybackLoading||livePendingItem.isNotEmpty()||app.recording())return;
    const auto& state=liveDocument->interfaceState;
    const auto itemId=state["currentItem"].toString();
    if(itemId.isEmpty()||itemId!=livePlaybackItem)return;
    const auto switchState=app.live_insert_switch_state();
    if(switchState==mrs::desktop::Application::LiveInsertSwitchState::applied &&
       !livePendingGraphChanges.empty()) {
        for(const auto& pending:livePendingGraphChanges) {
            const auto track=liveInputTrack(pending.choice.channelId);
            if(!track)continue;
            liveRackLibraryRefresh.erase(pending.choice.channelId);
            liveScheduledPatches[pending.choice.channelId]=pending.choice;
            liveLoadedPatches[pending.choice.channelId]={pending.choice.itemId,pending.choice.patchId,
                pending.choice.subPatchId,app.insert_runtime_identity(track),pending.choice.snapshot};

        }
        livePendingGraphChanges.clear();
        syncLiveInstrumentOutputs();
        if(livePreloadError.startsWith("Patch: "))livePreloadError.clear();
    } else if(switchState==mrs::desktop::Application::LiveInsertSwitchState::failed) {
        if(!livePendingGraphChanges.empty() &&
           (livePreloadError.isEmpty()||livePreloadError.startsWith("Patch: ")))
            livePreloadError="Patch: prepared chain was rejected; kept the previous sound";
        for(const auto& pending:livePendingGraphChanges)liveRackTimelineAnchors.erase(pending.choice.channelId);
        livePendingGraphChanges.clear();
    } else if(switchState==mrs::desktop::Application::LiveInsertSwitchState::pending) {
        return;
    }
    livePendingGraphChanges.clear();
    if(head.playback!=mrs::PlaybackState::playing||itemId!=livePatchScheduleItem) {
        liveScheduledPatches.clear();
        livePreparedPatchGraphs.clear();
        liveLookaheadPatchGraphs.clear();
        livePatchPrepareErrors.clear();
        livePatchScheduleItem=itemId;
    }
    if(head.playback==mrs::PlaybackState::stopped) {
        std::erase_if(liveStoppedInstrumentTargets,[&](const auto& entry){return entry.second.itemId!=itemId;});
        for(auto it=liveStoppedInstrumentTargets.begin();it!=liveStoppedInstrumentTargets.end();) {
            if(livePendingGraphChanges.size()==8)break;
            const auto channel=it->first;
            const auto bar=(it++)->second.bar;
            const auto choice=live::timelinePatchAtBar(state,itemId,channel,bar);
            if(choice.patchId.isEmpty()||!liveInputTrack(channel)||!usesLiveInstrumentPool(itemId,channel)) {
                liveStoppedInstrumentTargets.erase(channel);
                continue;
            }
            const auto patch=live::find(live::find(state,"channels",channel),"patches",choice.patchId);
            const auto sub=live::find(patch,"subPatches",choice.subPatchId);
            queueLiveInstrumentPatch({itemId,channel,choice.patchId,choice.subPatchId,live::opaqueSubPatch(sub)});
        }
        std::erase_if(liveRackLibraryRefresh,[&](const auto& channel) {
            if(liveStoppedInstrumentTargets.contains(channel)||livePendingGraphChanges.size()==8)return false;
            const auto loaded=liveLoadedPatches.find(channel);
            if(loaded==liveLoadedPatches.end()||loaded->second.itemId!=itemId||
               !usesLiveInstrumentPool(itemId,channel))return true;
            const auto& choice=loaded->second;
            const auto found=liveInstrumentPool.find({channel,choice.patchId,choice.subPatchId});
            if(found==liveInstrumentPool.end())return true;
            if(!found->second->graph)return found->second->error.isNotEmpty();
            const auto track=liveInputTrack(channel);
            if(!track||app.insert_runtime_identity(track)==found->second->graph->instance_identity())return true;
            const auto running=project();
            if(const auto* inserts=liveRuntimeInserts(channel,*running);
               inserts&&*inserts==found->second->inserts)return true;
            queueLiveInstrumentPatch({itemId,channel,choice.patchId,choice.subPatchId,choice.opaqueState});
            return false;
        });
        stageLivePatchChanges();
        return;
    }
    if(head.playback!=mrs::PlaybackState::playing)return;
    liveStoppedInstrumentTargets.clear();
    const double bar=livePatchTimelineBar(head.sample);
    const double secondsPerBar=live::playbackSecondsPerBar(state,itemId);
    const double lookaheadBars=secondsPerBar>0.?juce::jmax(.5,2./secondsPerBar):.5;
    auto choiceKey=[](const LiveScheduledPatch& choice) {
        return choice.itemId+"|"+choice.channelId+"|"+choice.patchId+"|"+choice.subPatchId;
    };
    for(const auto& entry:liveChannelTracks) {
        const auto& channel=entry.first;
        const auto track=liveInputTrack(channel);
        if(!track)continue;
        live::TimelinePatchChoice choice;
        try { choice=live::timelinePatchAtBar(state,itemId,channel,bar); }
        catch(const std::exception& error) {
            if(livePreloadError.isEmpty()||livePreloadError.startsWith("Patch: "))
                livePreloadError="Patch: "+juce::String::fromUTF8(error.what());
            continue;
        }
        if(const auto manual=liveRackTimelineAnchors.find(channel);manual!=liveRackTimelineAnchors.end()) {
            const auto& anchor=manual->second;
            if(anchor.itemId==itemId&&anchor.patchId==choice.patchId&&anchor.subPatchId==choice.subPatchId)
                continue;
            liveRackTimelineAnchors.erase(manual);
        }
        if(choice.patchId.isEmpty())continue;
        const auto patch=live::find(live::find(state,"channels",channel),"patches",choice.patchId);
        if(!patch.isObject())continue;
        const auto sub=choice.subPatchId.isEmpty()?juce::var{}:live::find(patch,"subPatches",choice.subPatchId);
        if(choice.subPatchId.isNotEmpty()&&!sub.isObject())continue;
        LiveScheduledPatch target{itemId,channel,choice.patchId,choice.subPatchId,
                                  choice.subPatchId.isNotEmpty()&&live::opaqueSubPatch(sub)};
        if(usesLiveInstrumentPool(itemId,channel)) {
            const auto loaded=liveLoadedPatches.find(channel);
            if(loaded!=liveLoadedPatches.end()&&loaded->second.itemId==itemId&&
               loaded->second.patchId==target.patchId&&loaded->second.subPatchId==target.subPatchId&&
               loaded->second.runtimeIdentity==app.insert_runtime_identity(track))continue;
            if(livePendingGraphChanges.size()<8)queueLiveInstrumentPatch(target);
            continue;
        }
        // Warm the next Patch/Snapshot while the current block still plays.
        // Preparation is the expensive part; adoption stays at a block boundary.
        live::TimelinePatchChoice ahead;
        try { ahead=live::timelinePatchAtBar(state,itemId,channel,bar+lookaheadBars); }
        catch(const std::exception&) { ahead={}; }
        if(!ahead.patchId.isEmpty() && (ahead.patchId!=target.patchId || ahead.subPatchId!=target.subPatchId)) {
            try {
                const auto aheadPatch=live::find(live::find(state,"channels",channel),"patches",ahead.patchId);
                const auto aheadSub=ahead.subPatchId.isEmpty()?juce::var{}:
                    live::find(aheadPatch,"subPatches",ahead.subPatchId);
                const bool aheadSnapshot=ahead.subPatchId.isNotEmpty()&&live::opaqueSubPatch(aheadSub);
                const bool aheadNeedsGraph=aheadSnapshot||ahead.patchId!=target.patchId;
                if(aheadPatch.isObject() && (ahead.subPatchId.isEmpty()||aheadSub.isObject()) && aheadNeedsGraph) {
                    LiveScheduledPatch aheadTarget{itemId,channel,ahead.patchId,ahead.subPatchId,aheadSnapshot};
                    const auto aheadKey=choiceKey(aheadTarget);
                    if(livePatchPrepareErrors.contains(aheadKey))continue;
                    const auto cached=liveLookaheadPatchGraphs.find(channel);
                    if(cached==liveLookaheadPatchGraphs.end() || cached->second.key!=aheadKey) {
                        try {
                            const auto inserts=live::completeLiveSubPatchInserts(state,aheadPatch,aheadSub);
                            auto graph=app.prepare_insert_graph(track,inserts,
                                ahead.patchId==target.patchId&&!aheadSnapshot);
                            if(inserts.empty()||(graph&&graph->latency().live_safe))
                                liveLookaheadPatchGraphs[channel]=LivePreparedPatchGraph{aheadKey,std::move(graph)};
                            else livePatchPrepareErrors[aheadKey]="the next Patch has a non-live-safe plugin";
                        } catch(const std::exception& error) {
                            livePatchPrepareErrors[aheadKey]=juce::String::fromUTF8(error.what());
                        }
                    }
                }
            } catch(const std::exception&) {
                // The boundary path prepares synchronously if this guess is stale.
            }
        }
        auto active=liveScheduledPatches.find(channel);
        if(active==liveScheduledPatches.end()) {
            // Play may start on the already loaded sound; do not rebuild it just
            // to rediscover the same Patch at the current bar.
            const auto loaded=liveLoadedPatches.find(channel);
            if(loaded!=liveLoadedPatches.end() && loaded->second.itemId==itemId &&
               loaded->second.patchId==target.patchId &&
               app.insert_runtime_identity(track)==loaded->second.runtimeIdentity) {
                liveScheduledPatches[channel]=LiveScheduledPatch{itemId,channel,target.patchId,
                    loaded->second.subPatchId,loaded->second.opaqueState};
                active=liveScheduledPatches.find(channel);
            }
        }
        const bool same=active!=liveScheduledPatches.end() &&
            active->second.patchId==target.patchId && active->second.subPatchId==target.subPatchId;
        if(same)continue;
        const bool parameterOnly=!target.snapshot;
        if(active!=liveScheduledPatches.end() && !active->second.snapshot &&
           active->second.patchId==target.patchId && parameterOnly) {
            try {
                auto values=app.insert_parameter_settings(track);
                values=live::liveSubPatchParameterTarget(patch,sub,std::move(values));
                if(!app.apply_insert_parameters_live(track,values))
                    throw std::runtime_error("parameter batch is not ready");
                liveScheduledPatches[channel]=target;
                liveLoadedPatches[channel]={itemId,target.patchId,target.subPatchId,
                    app.insert_runtime_identity(track),false};
                continue;
            } catch(const std::exception&) {
                // No complete baseline: prepare the same chain with explicit state.
            }
        }
        const auto key=choiceKey(target);
        if(const auto failed=livePatchPrepareErrors.find(key);failed!=livePatchPrepareErrors.end()) {
            if(livePreloadError.isEmpty()||livePreloadError.startsWith("Patch: "))
                livePreloadError="Patch: "+failed->second;
            continue;
        }
        auto prepared=livePreparedPatchGraphs.find(channel);
        if(prepared==livePreparedPatchGraphs.end() || prepared->second.key!=key) {
            auto aheadGraph=liveLookaheadPatchGraphs.find(channel);
            if(aheadGraph!=liveLookaheadPatchGraphs.end() && aheadGraph->second.key==key) {
                livePreparedPatchGraphs[channel]=std::move(aheadGraph->second);
                liveLookaheadPatchGraphs.erase(aheadGraph);
                prepared=livePreparedPatchGraphs.find(channel);
            }
            if(prepared==livePreparedPatchGraphs.end() || prepared->second.key!=key) {
                try {
                    const auto inserts=live::completeLiveSubPatchInserts(state,patch,sub);
                    const bool explicitParameters=active!=liveScheduledPatches.end() &&
                        active->second.patchId==target.patchId && !target.snapshot;
                    auto graph=app.prepare_insert_graph(track,inserts,explicitParameters);
                    if(!inserts.empty() && !graph)
                        throw std::runtime_error("prepared chain is unavailable");
                    if(graph && !graph->latency().live_safe)
                        throw std::runtime_error("the next Patch has a non-live-safe plugin");
                    livePreparedPatchGraphs[channel]=LivePreparedPatchGraph{key,std::move(graph)};
                    prepared=livePreparedPatchGraphs.find(channel);
                    livePatchPrepareErrors.erase(key);
                } catch(const std::exception& error) {
                    const auto reason=juce::String::fromUTF8(error.what());
                    livePatchPrepareErrors[key]=reason;
                    if(livePreloadError.isEmpty()||livePreloadError.startsWith("Patch: "))
                        livePreloadError="Patch: "+reason;
                    continue;
                }
            }
        }
        if(livePendingGraphChanges.size()<8)livePendingGraphChanges.push_back({target,prepared->second.graph});
    }
    stageLivePatchChanges();
}
} // namespace ui
