#pragma once
#include "LiveShowState.h"
#include <mrs/core.hpp>
#include <algorithm>
#include <cstring>

namespace ui::live {
// A rack edit changes order/bypass/identity, while the editor owns the latest
// binary and parameter state. Preserve that state for surviving instances.
inline void retainCapturedPluginState(std::vector<mrs::NativeInsert>& edited,
                                     const std::vector<mrs::NativeInsert>& original,
                                     const std::vector<mrs::NativeInsert>& captured) {
    for(auto& fx:edited) {
        if(fx.kind!=mrs::InsertKind::vst3)continue;
        const auto same=[&](const auto& old){return old.id==fx.id && old.kind==fx.kind &&
            old.plugin_path==fx.plugin_path && old.class_id==fx.class_id;};
        const auto before=std::find_if(original.begin(),original.end(),same);
        const auto current=std::find_if(captured.begin(),captured.end(),same);
        if(before==original.end() || current==captured.end())continue;
        if(fx.component_state==before->component_state)fx.component_state=current->component_state;
        if(fx.controller_state==before->controller_state)fx.controller_state=current->controller_state;
        if(fx.parameters==before->parameters)fx.parameters=current->parameters;
    }
}
// Show-owned VST3 descriptors; stable Core tracks are runtime projections. Capturing
// current processor states must happen on the control thread while stopped.
// Large VSTi (Omnisphere, sample instruments) can exceed the old 256 KiB cap;
// match the bounded Core VST3 state allowance and the whole-show file budget.
inline constexpr std::size_t maximumLiveVst3StateBytes=16u*1024u*1024u;
inline constexpr std::size_t maximumLiveVst3Base64Length=((maximumLiveVst3StateBytes+2u)/3u)*4u;
// Shared by the Live Input profile and the #289 channel patch snapshots: a
// descriptor is {id, bypass} plus either native gain fields or a VST3
// path/class/name with inline component+controller state and parameters.
inline juce::String liveInputB64(const std::vector<std::byte>& bytes) {
    if (bytes.size() > maximumLiveVst3StateBytes)
        throw std::runtime_error("Live VST3 state exceeds 16 MiB");
    return bytes.empty() ? juce::String() : juce::Base64::toBase64(bytes.data(), bytes.size());
}
inline std::vector<std::byte> liveInputBytes(const juce::var& value) {
    if (!value.isString() || static_cast<std::size_t>(value.toString().length()) > maximumLiveVst3Base64Length)
        throw std::runtime_error("Invalid Live VST3 state encoding");
    if (value.toString().isEmpty()) return {};
    juce::MemoryOutputStream output;
    if (!juce::Base64::convertFromBase64(output, value.toString()) || output.getDataSize() > maximumLiveVst3StateBytes)
        throw std::runtime_error("Invalid Live VST3 state data");
    std::vector<std::byte> result(output.getDataSize());
    if (!result.empty()) std::memcpy(result.data(), output.getData(), result.size());
    return result;
}
inline std::vector<mrs::NativeInsert> decodeLiveInsertDescriptors(const juce::Array<juce::var>& descriptors) {
    std::vector<mrs::NativeInsert> inserts;
    std::set<std::string> uniqueIds;
    for(const auto& value : descriptors) {
        if(value["kind"].toString()=="gain") {
            if(!value.isObject() || !named(value["id"],128) || !number(value["gain"]) || !value["bypass"].isBool())
                throw std::runtime_error("Invalid Live native gain descriptor");
            mrs::NativeInsert fx;fx.id=mrs::Id{value["id"].toString().toStdString()};fx.kind=mrs::InsertKind::gain;
            if(!uniqueIds.insert(fx.id.value).second)throw std::runtime_error("Duplicate Live insert ID");
            fx.gain=static_cast<float>(static_cast<double>(value["gain"]));fx.bypass=static_cast<bool>(value["bypass"]);
            fx.validate();inserts.push_back(std::move(fx));continue;
        }
        if (!value.isObject() || !named(value["id"], 128) || !named(value["path"], 4096) ||
            !named(value["classId"], 256) || !value["name"].isString() ||
            !value["bypass"].isBool() || !value["parameters"].isArray() ||
            value["parameters"].size()>2048)
            throw std::runtime_error("Invalid Live Input VST3 descriptor");
        mrs::NativeInsert fx;
        fx.id=mrs::Id{value["id"].toString().toStdString()};
        if(!uniqueIds.insert(fx.id.value).second)
            throw std::runtime_error("Duplicate Live Input VST3 insert");
        fx.kind=mrs::InsertKind::vst3;
        fx.plugin_path=value["path"].toString().toStdString();
        fx.class_id=value["classId"].toString().toStdString();
        fx.plugin_name=value["name"].toString().toStdString();
        fx.bypass=static_cast<bool>(value["bypass"]);
        fx.component_state=liveInputBytes(value["component"]);
        fx.controller_state=liveInputBytes(value["controller"]);
        for(const auto& parameter : *value["parameters"].getArray()) {
            if(!parameter.isObject() || !number(parameter["id"]) || !number(parameter["value"]))
                throw std::runtime_error("Invalid Live Input plugin parameter");
            const auto id=static_cast<double>(parameter["id"]);
            const auto level=static_cast<double>(parameter["value"]);
            if(!std::isfinite(id) || id<0 || id>4294967295. || std::floor(id)!=id ||
               !std::isfinite(level) || level<0 || level>1)
                throw std::runtime_error("Invalid Live Input plugin parameter range");
            fx.parameters.push_back({static_cast<std::uint32_t>(id),static_cast<float>(level)});
        }
        fx.validate();
        inserts.push_back(std::move(fx));
    }
    return inserts;
}

inline juce::var liveInputProfile(const mrs::Track& track, const juce::String& physicalName,
                                  const juce::String& deviceName, const std::vector<mrs::NativeInsert>& captured) {
    if ((track.kind != mrs::TrackKind::audio && track.kind != mrs::TrackKind::instrument) ||
        (track.kind == mrs::TrackKind::audio && (track.input < 0 || physicalName.isEmpty())) ||
        physicalName.length() > 256 || !named(deviceName, 256) || captured.size() > 8)
        throw std::runtime_error("Invalid Live Input track/profile");
    auto profile = object();
    put(profile, "version", track.kind==mrs::TrackKind::instrument ? 2 : 1);
    if(track.kind==mrs::TrackKind::instrument) {
        put(profile,"kind","instrument");
        put(profile,"midiInput",juce::String::fromUTF8(track.midi_input.c_str()));
        put(profile,"midiChannel",track.midi_channel);
    }
    // Core uses -2 for tracks with no physical audio input, whereas the
    // existing .mrlive MIDI descriptor uses -1. Keep saved shows compatible
    // when capturing state from an activated Instrument channel.
    put(profile, "input", track.kind==mrs::TrackKind::instrument ? -1 : track.input);
    put(profile, "inputName", physicalName);
    put(profile, "deviceName", deviceName);
    put(profile, "stereo", track.input_stereo);
    auto mix = object();
    put(mix, "gain", track.mix.gain);
    put(mix, "pan", track.mix.pan);
    put(mix, "mute", track.mix.mute);
    put(mix, "solo", track.mix.solo);
    put(profile, "mix", mix);
    juce::Array<juce::var> outputs;
    for (int channel : track.hardware_outputs) outputs.add(channel);
    put(profile, "outputs", outputs);
    juce::Array<juce::var> plugins;
    for (const auto& fx : captured) {
        if(fx.kind==mrs::InsertKind::gain) {
            fx.validate();auto entry=object();
            put(entry,"kind","gain");put(entry,"id",juce::String::fromUTF8(fx.id.value.c_str()));
            put(entry,"gain",fx.gain);put(entry,"bypass",fx.bypass);plugins.add(entry);continue;
        }
        if (fx.kind != mrs::InsertKind::vst3 || fx.plugin_path.empty() ||
            fx.class_id.empty() || fx.id.value.empty())
            throw std::runtime_error("Live Input v1 accepts VST3 effects only");
        fx.validate();
        auto entry = object();
        put(entry, "id", juce::String::fromUTF8(fx.id.value.c_str()));
        put(entry, "path", juce::String::fromUTF8(fx.plugin_path.c_str()));
        put(entry, "classId", juce::String::fromUTF8(fx.class_id.c_str()));
        put(entry, "name", juce::String::fromUTF8(fx.plugin_name.c_str()));
        put(entry, "bypass", fx.bypass);
        put(entry, "component", liveInputB64(fx.component_state));
        put(entry, "controller", liveInputB64(fx.controller_state));
        juce::Array<juce::var> parameters;
        for (const auto& parameter : fx.parameters) {
            auto p = object();
            put(p, "id", static_cast<juce::int64>(parameter.id));
            put(p, "value", parameter.value);
            parameters.add(p);
        }
        put(entry, "parameters", parameters);
        plugins.add(entry);
    }
    put(profile, "inserts", plugins);
    return profile;
}
struct LiveInputLoaded {
    bool instrument{};
    juce::String midiInput;
    int midiChannel{-1};
    int input{-1};
    juce::String name, device, rightName;
    std::vector<juce::String> outputNames;
    bool stereo{};
    std::vector<int> outputs;
    mrs::Track::Mix mix;
    std::vector<mrs::NativeInsert> inserts;
};
// A saved Audio/MIDI assignment implies monitoring at runtime; MIDI Off is silent.
// Audio channels retain their existing Core MIDI flag for compatibility.
struct LiveAutomaticMonitor { bool audio{}, midi{}; };
inline LiveAutomaticMonitor liveAutomaticMonitor(const LiveInputLoaded& profile) noexcept {
    return {!profile.instrument, !profile.instrument || profile.midiInput.isNotEmpty()};
}
inline int liveCoreTrackInput(const LiveInputLoaded& profile) noexcept {
    // Instrument consumes MIDI, never a physical audio device input. Core
    // Project::validate accepts -2 for every non-audio track, not -1.
    return profile.instrument ? -2 : profile.input;
}
inline LiveInputLoaded decodeLiveInputProfile(const juce::var& state) {
    if (!state.isObject() || !state["version"].isInt() || (static_cast<int>(state["version"]) != 1 && static_cast<int>(state["version"]) != 2) ||
        !state["input"].isInt() || !state["inputName"].isString() || state["inputName"].toString().length()>256 ||
        !named(state["deviceName"], 256) ||
        !state["stereo"].isBool() || !state["mix"].isObject() ||
        !state["outputs"].isArray() || state["outputs"].size() > 2 ||
        !state["inserts"].isArray() || state["inserts"].size() > 8)
        throw std::runtime_error("Invalid saved Live Input profile");
    LiveInputLoaded result;
    result.input=static_cast<int>(state["input"]);
    result.instrument=static_cast<int>(state["version"])==2;
    if(result.instrument) {
        if(state["kind"].toString()!="instrument" || !state["midiInput"].isString() ||
           state["midiInput"].toString().length()>256 || !state["midiChannel"].isInt() ||
           static_cast<int>(state["midiChannel"]) < -1 || static_cast<int>(state["midiChannel"])>15)
            throw std::runtime_error("Invalid Live MIDI input");
        result.midiInput=state["midiInput"].toString();result.midiChannel=static_cast<int>(state["midiChannel"]);
    } else if(result.input<0 || result.input>=64 || state["inputName"].toString().isEmpty())
        throw std::runtime_error("Invalid Live Input index/name");
    result.name=state["inputName"].toString();
    result.device=state["deviceName"].toString();
    result.stereo=static_cast<bool>(state["stereo"]);
    if((!result.instrument && result.stereo && result.input>=63) ||
       (result.instrument && (result.input!=-1 || result.stereo)))
        throw std::runtime_error("Invalid Live input kind / stereo pair");
    if(!state["inputRightName"].isVoid()) {
        if(!named(state["inputRightName"],256))throw std::runtime_error("Invalid stereo port name");
        result.rightName=state["inputRightName"].toString();
    }
    auto mix=state["mix"];
    if (!number(mix["gain"]) || !number(mix["pan"]) ||
        !mix["mute"].isBool() || !mix["solo"].isBool())
        throw std::runtime_error("Invalid Live Input mix");
    result.mix.gain=static_cast<float>(static_cast<double>(mix["gain"]));
    result.mix.pan=static_cast<float>(static_cast<double>(mix["pan"]));
    result.mix.mute=static_cast<bool>(mix["mute"]);
    result.mix.solo=static_cast<bool>(mix["solo"]);
    result.mix.validate();
    std::set<int> uniqueOutputs;
    for(const auto& value : *state["outputs"].getArray()) {
        if(!value.isInt() || static_cast<int>(value)<0 || static_cast<int>(value)>=64 ||
           !uniqueOutputs.insert(static_cast<int>(value)).second)
            throw std::runtime_error("Invalid Live Input output routing");
        result.outputs.push_back(static_cast<int>(value));
    }
    if(!state["outputNames"].isVoid()) {
        if(!state["outputNames"].isArray() || state["outputNames"].size()!=state["outputs"].size())
            throw std::runtime_error("Invalid output port names");
        for(const auto& name:*state["outputNames"].getArray()) {
            if(!named(name,256))throw std::runtime_error("Invalid output port name");
            result.outputNames.push_back(name.toString());
        }
    }
    result.inserts=decodeLiveInsertDescriptors(*state["inserts"].getArray());
    return result;
}
inline void validateLiveInputProfiles(const juce::var& state) {
    if(const auto* channels=state["channels"].getArray())
        for(const auto& channel:*channels) {
            const auto profile=channel["liveInput"];
            if(!profile.isVoid()) {
                if(channel["type"].toString()=="Playback")
                    throw std::runtime_error("Playback is not a Live Input");
                const auto decoded=decodeLiveInputProfile(profile);
                if(decoded.instrument && channel["type"].toString()!="Instrument")
                    throw std::runtime_error("MIDI / VSTi requires an Instrument show channel");
            }
        }
}
// #289 A - channel patch snapshots. The patch itself keeps plugin descriptors
// (identity, order, bypass, parameters) and a 32-hex digest of its opaque VST3
// state; the bytes live once in `patchStates`. Identical chains therefore share
// one blob and saved item versions stay small.
// Dedupe key only: a stable 128-bit FNV-1a digest (two independent streams), not
// a security hash. A collision would only reuse an identical-looking blob.
inline juce::String livePatchStateHash(const std::vector<std::byte>& component,
                                       const std::vector<std::byte>& controller) {
    const auto digest=[&](std::uint64_t seed,const std::vector<std::byte>& first,
                          const std::vector<std::byte>& second) {
        auto value=seed;
        const auto feed=[&](const std::vector<std::byte>& bytes) {
            value^=static_cast<std::uint64_t>(bytes.size());
            value*=1099511628211ull;
            for(const auto byte:bytes) {
                value^=static_cast<std::uint64_t>(static_cast<unsigned>(byte));
                value*=1099511628211ull;
            }
        };
        feed(first);feed(second);
        return value;
    };
    const auto high=digest(1469598103934665603ull,component,controller);
    const auto low=digest(1099511628211ull,controller,component);
    std::string hex;
    hex.reserve(32);
    constexpr char digits[]="0123456789abcdef";
    const auto append=[&](std::uint64_t value) {
        for(int shift=60;shift>=0;shift-=4)
            hex.push_back(digits[(value>>static_cast<unsigned>(shift))&0xFu]);
    };
    append(high);append(low);
    return juce::String(hex);
}
inline juce::String putLivePatchState(juce::var& state,const mrs::NativeInsert& fx) {
    const auto hash=livePatchStateHash(fx.component_state,fx.controller_state);
    auto& store=map(state,"patchStates");
    auto* values=store.getDynamicObject();
    if(values==nullptr)throw std::runtime_error("Invalid channel patch state store");
    if(values->hasProperty(juce::Identifier(hash)))
        return hash;
    if(static_cast<std::size_t>(values->getProperties().size())>=maximumPatchStates)
        throw std::runtime_error("Channel patch state limit reached (512)");
    auto blob=object();
    put(blob,"component",liveInputB64(fx.component_state));
    put(blob,"controller",liveInputB64(fx.controller_state));
    put(store,juce::Identifier(hash),blob);
    return hash;
}
inline juce::var encodeLivePatchInserts(juce::var& state,const std::vector<mrs::NativeInsert>& inserts) {
    if(inserts.size()>static_cast<std::size_t>(maximumPatchInserts))
        throw std::runtime_error("Live channel supports at most eight inserts");
    juce::Array<juce::var> encoded;
    for(const auto& fx:inserts) {
        auto entry=object();
        put(entry,"id",juce::String::fromUTF8(fx.id.value.c_str()));
        put(entry,"bypass",fx.bypass);
        if(fx.kind==mrs::InsertKind::gain) {
            put(entry,"kind","gain");
            put(entry,"gain",static_cast<double>(fx.gain));
        } else if(fx.kind==mrs::InsertKind::vst3) {
            put(entry,"kind","vst3");
            put(entry,"path",juce::String::fromUTF8(fx.plugin_path.c_str()));
            put(entry,"classId",juce::String::fromUTF8(fx.class_id.c_str()));
            put(entry,"name",juce::String::fromUTF8(fx.plugin_name.c_str()));
            put(entry,"state",putLivePatchState(state,fx));
            juce::Array<juce::var> parameters;
            for(const auto& parameter:fx.parameters) {
                auto row=object();
                put(row,"id",static_cast<juce::int64>(parameter.id));
                put(row,"value",static_cast<double>(parameter.value));
                parameters.add(row);
            }
            put(entry,"parameters",parameters);
        } else {
            throw std::runtime_error("Only gain and VST3 inserts can be captured in a Live channel patch");
        }
        encoded.add(entry);
    }
    return juce::var(encoded);
}
inline std::vector<mrs::NativeInsert> decodeLivePatchInserts(const juce::var& state,const juce::var& patch) {
    if(legacyPatch(patch))
        throw std::runtime_error("Legacy patch has no captured chain; capture the current chain");
    if(!patch["inserts"].isArray())
        throw std::runtime_error("Channel patch has no captured chain");
    juce::Array<juce::var> expanded;
    for(const auto& insert:*patch["inserts"].getArray()) {
        auto entry=insert.clone();
        if(entry["kind"].toString()=="vst3") {
            const auto hash=entry["state"].toString();
            const auto blob=state["patchStates"][juce::Identifier(hash)];
            if(!blob.isObject())
                throw std::runtime_error("Patch state is missing; capture the current chain again");
            put(entry,"component",blob["component"]);
            put(entry,"controller",blob["controller"]);
        }
        expanded.add(entry);
    }
    return decodeLiveInsertDescriptors(expanded);
}
// Captures the passed (live, already captured) chain as a named channel patch.
// `channel` must be the mutable show channel row; blobs go to the show root.
inline juce::String addChannelPatch(juce::var& state,juce::var& channel,
                                    const std::vector<mrs::NativeInsert>& inserts,
                                    const juce::String& name,const juce::String& colour) {
    const auto trimmed=name.trim();
    if(!named(trimmed))
        throw std::runtime_error("Invalid channel patch name");
    if(!patchColour(colour))
        throw std::runtime_error("Invalid channel patch colour");
    auto& bank=array(channel,"patches");
    if(bank.size()>=maximumChannelPatches)
        throw std::runtime_error("Channel patch limit reached (64)");
    for(const auto& patch:bank)
        if(patch["name"].toString().compareIgnoreCase(trimmed)==0)
            throw std::runtime_error("A channel patch with this name already exists");
    auto patch=object();
    const auto id=freshId();
    put(patch,"id",id);
    put(patch,"name",trimmed);
    put(patch,"color",colour);
    put(patch,"version",1);
    put(patch,"inserts",encodeLivePatchInserts(state,inserts));
    bank.add(patch);
    return id;
}
// Every newly authored Patch begins with exactly one editable Sub-patch.
 // It is a real library entry, not a visual Base gap or a second plugin chain.
inline juce::String createDefaultSubPatch(juce::var& patch,const juce::String& colour) {
    auto& subs=array(patch,"subPatches");
    if(!subs.isEmpty())throw std::runtime_error("The Patch already contains Sub-patches");
    auto row=object();
    const auto id=freshId();
    put(row,"id",id);
    put(row,"name","default");
    put(row,"color",colour);
    put(row,"type","parameters");
    put(row,"formatVersion",2);
    put(row,"overrides",juce::var(juce::Array<juce::var>{}));
    subs.add(row);
    return id;
}
inline juce::var fullDefaultSubPatchSpan(juce::var parent,const juce::String& defaultId) {
    if(!parent.isObject()||defaultId.isEmpty())
        throw std::runtime_error("Cannot attach default Sub-patch to a missing Patch");
    auto children=object();
    put(children,juce::Identifier(defaultId),blockSpan(0.,blockLength(parent)));
    put(parent,"subs",children);
    return parent;
}
enum class SubPatchCaptureMode { automatic, parameters, snapshot };
// #289 B: a Sub-patch stores *only* VST3 parameter overrides keyed by
// captured insert ID and real VST3 parameter ID. Plugin state/chain belong to
// the shared base Patch. Older (0.9.2) Sub-patches holding "inserts" remain
// readable until explicitly updated, without silently discarding vendor state.
inline bool sameInsertStructure(const std::vector<mrs::NativeInsert>& left,
                                const std::vector<mrs::NativeInsert>& right) {
    if(left.size()!=right.size())
        return false;
    for(std::size_t i=0;i<left.size();++i)
        if(left[i].id!=right[i].id||left[i].kind!=right[i].kind||
           left[i].plugin_path!=right[i].plugin_path||left[i].class_id!=right[i].class_id)
            return false;
    return true;
}
// Loading an authoring sound into an active Live Input is distinct from
// assigning an Item default. A single model edit may update the channel's
// current insert profile without rewriting the Item's Patch/Sub-patch choice.
inline void commitLoadedPatchToShow(juce::var& state,const juce::String& channel,
                                    const juce::var& profile,const juce::String& itemId,
                                    const juce::String& patchId,const juce::String& subPatchId,
                                    bool assignItemDefault) {
    put(require(state,"channels",channel),"liveInput",profile.clone());
    if(!assignItemDefault || itemId.isEmpty() || !find(state,"items",itemId).isObject())
        return;
    for(auto& track:array(require(state,"items",itemId),"tracks"))
        if(track["channelId"].toString()==channel) {
            put(track,"patchId",patchId);
            if(subPatchId.isEmpty()) {
                if(auto* obj=track.getDynamicObject())obj->removeProperty("subPatchId");
            } else put(track,"subPatchId",subPatchId);
            return;
        }
}
inline std::vector<mrs::NativeInsert> patchInsertsWithSubPatch(
    const juce::var& state,const juce::var& patch,const juce::var& subPatch) {
    auto inserts=decodeLivePatchInserts(state,patch);
    if(subPatch.isVoid())return inserts;
    if(!subPatch.isObject())throw std::runtime_error("Invalid channel sub-patch");
    if(const auto* states=subPatch["states"].getArray()) {
        // Full opaque state for changed slots; never a different insert chain.
        for(const auto& row:*states) {
            const auto id=row["insertId"].toString().toStdString();
            const auto hash=row["state"].toString();
            auto at=std::find_if(inserts.begin(),inserts.end(),[&](const auto& fx){
                return fx.id.value==id && fx.kind==mrs::InsertKind::vst3;});
            const auto blob=state["patchStates"][juce::Identifier(hash)];
            if(at==inserts.end()||!blob.isObject())
                throw std::runtime_error("Snapshot sub-patch refers to a missing VST3 insert/state");
            at->component_state=liveInputBytes(blob["component"]);
            at->controller_state=liveInputBytes(blob["controller"]);
            // The opaque state is authoritative: do not replay a complete
            // parameter list after restoring a vendor preset.
            at->parameters.clear();
        }
        return inserts;
    }
    if(const auto* overrides=subPatch["overrides"].getArray()) {
        for(const auto& overrideValue:*overrides) {
            const auto insertId=overrideValue["insertId"].toString().toStdString();
            const auto parameterId=static_cast<std::uint32_t>(static_cast<juce::int64>(overrideValue["parameterId"]));
            const float value=static_cast<float>(static_cast<double>(overrideValue["value"]));
            auto at=std::find_if(inserts.begin(),inserts.end(),[&](const auto& fx){
                return fx.id.value==insertId && fx.kind==mrs::InsertKind::vst3;});
            if(at==inserts.end())throw std::runtime_error("Sub-patch override references missing VST3 insert");
            auto param=std::find_if(at->parameters.begin(),at->parameters.end(),[&](const auto& p){
                return p.id==parameterId;});
            // Base is restored from opaque VST3 state. A newly captured
            // Patch stores its full parameter baseline only as metadata,
            // so apply *sparse* overrides instead of replaying every Base value.
            if(param==at->parameters.end())
                at->parameters.push_back({parameterId,value});
            else param->value=value;
        }
        return inserts;
    }
    // Backward-compatible legacy 0.9.2 opaque-state variant, retained only
    // when loading existing shows. Never generate this format for a new Update.
    if(!subPatch["inserts"].isArray())throw std::runtime_error("Invalid channel sub-patch");
    auto legacy=decodeLivePatchInserts(state,subPatch);
    if(!sameInsertStructure(inserts,legacy))
        throw std::runtime_error("Sub-patch chain differs from its base patch");
    return legacy;
}
// Capture a control-thread parameter baseline separately from VST3 opaque
// component/controller state. These values are comparison references only;
// never replay the entire baseline as host overrides on preset restoration.
inline juce::var encodeLivePatchParameterBaseline(const std::vector<mrs::NativeInsert>& inserts) {
    juce::Array<juce::var> result;
    for(const auto& insert:inserts) {
        if(insert.kind!=mrs::InsertKind::vst3)continue;
        auto row=object();
        put(row,"insertId",juce::String::fromUTF8(insert.id.value.c_str()));
        juce::Array<juce::var> values;
        for(const auto& param:insert.parameters) {
            auto entry=object();
            put(entry,"id",static_cast<juce::int64>(param.id));
            put(entry,"value",static_cast<double>(param.value));
            values.add(entry);
        }
        put(row,"parameters",juce::var(values));
        result.add(row);
    }
    return juce::var(result);
}
inline void applyLivePatchParameterBaseline(std::vector<mrs::NativeInsert>& inserts,
                                            const juce::var& baseline) {
    if(!baseline.isArray()) {
        // Old patches with explicit parameters remain usable. Never invent
        // a "baseline" from the currently modified plugin's state.
        for(const auto& fx:inserts)
            if(fx.kind==mrs::InsertKind::vst3 && fx.parameters.empty())
                throw std::runtime_error(
                    "This Patch has no VST3 parameter baseline. Re-capture the Base Patch before creating Sub-patches");
        return;
    }
    for(auto& fx:inserts) {
        if(fx.kind!=mrs::InsertKind::vst3)continue;
        fx.parameters.clear();
        bool found=false;
        for(const auto& row:*baseline.getArray()) {
            if(row["insertId"].toString()!=juce::String::fromUTF8(fx.id.value.c_str()))
                continue;
            found=true;
            const auto* entries=row["parameters"].getArray();
            if(!entries)throw std::runtime_error("Invalid Patch VST3 parameter baseline");
            for(const auto& entry:*entries) {
                if(!number(entry["id"])||!number(entry["value"]))
                    throw std::runtime_error("Invalid Patch VST3 parameter baseline");
                const double id=static_cast<double>(entry["id"]);
                const double value=static_cast<double>(entry["value"]);
                if(id<0||id>4294967295.||std::floor(id)!=id||
                   !std::isfinite(value)||value<0||value>1.)
                    throw std::runtime_error("Invalid Patch VST3 parameter baseline");
                fx.parameters.push_back({static_cast<std::uint32_t>(id),
                                         static_cast<float>(value)});
            }
            break;
        }
        if(!found)throw std::runtime_error("Patch VST3 parameter baseline is missing an insert");
    }
}
// Metadata/control-only resolution. Never decode patchStates or vendor blobs.
inline bool opaqueSubPatch(const juce::var& sub) {
    if(const auto* states=sub["states"].getArray())return !states->isEmpty();
    if(const auto* inserts=sub["inserts"].getArray())
        for(const auto& fx:*inserts)if(fx["kind"].toString()=="vst3")return true;
    return false;
}
inline void requireLivePatchLayout(const juce::var& patch,const std::vector<mrs::NativeInsert>& actual) {
    const auto* rows=patch["inserts"].getArray();
    if(!rows||rows->size()!=static_cast<int>(actual.size()))throw std::runtime_error("Sub-patch insert count differs from its active parent");
    for(std::size_t i=0;i<actual.size();++i) {
        const auto& row=(*rows)[static_cast<int>(i)];const auto& fx=actual[i];
        if(row["id"].toString().toStdString()!=fx.id.value ||
           row["kind"].toString()!=(fx.kind==mrs::InsertKind::vst3?"vst3":"gain") ||
           (fx.kind==mrs::InsertKind::vst3 && (row["path"].toString().toStdString()!=fx.plugin_path || row["classId"].toString().toStdString()!=fx.class_id)))
            throw std::runtime_error("Sub-patch slot/order/plugin class differs from its active parent");
    }
}
inline std::vector<mrs::NativeInsert> liveSubPatchParameterTarget(const juce::var& patch,
    const juce::var& sub,std::vector<mrs::NativeInsert> current) {
    requireLivePatchLayout(patch,current);
    if(opaqueSubPatch(sub))throw std::runtime_error("Snapshot requires explicit stopped state restoration");
    const auto& rows=*patch["inserts"].getArray();
    const bool vst=std::any_of(current.begin(),current.end(),[](const auto& fx){return fx.kind==mrs::InsertKind::vst3;});
    if(vst&&!patch["parameterBaseline"].isArray())
        throw std::runtime_error("This Patch has no complete parameter baseline; use an explicit Snapshot or capture the Patch");
    if(vst)applyLivePatchParameterBaseline(current,patch["parameterBaseline"]);
    for(std::size_t i=0;i<current.size();++i) {
        auto& fx=current[i];const auto& row=rows[static_cast<int>(i)];
        fx.bypass=static_cast<bool>(row["bypass"]);
        if(fx.kind==mrs::InsertKind::gain)fx.gain=static_cast<float>(static_cast<double>(row["gain"]));
    }
    if(const auto* overrides=sub["overrides"].getArray())for(const auto& value:*overrides) {
        const auto id=value["insertId"].toString().toStdString();
        const auto at=std::find_if(current.begin(),current.end(),[&](const auto& fx){return fx.id.value==id&&fx.kind==mrs::InsertKind::vst3;});
        if(at==current.end())throw std::runtime_error("Sub-patch parameter slot is missing");
        const auto parameter=static_cast<std::uint32_t>(static_cast<juce::int64>(value["parameterId"]));
        const auto p=std::find_if(at->parameters.begin(),at->parameters.end(),[&](const auto& v){return v.id==parameter;});
        if(p==at->parameters.end())throw std::runtime_error("Sub-patch parameter is absent from the captured baseline");
        p->value=static_cast<float>(static_cast<double>(value["value"]));
    }
    // Older native-only variations contain their scalar gain/bypass directly.
    if(const auto* legacy=sub["inserts"].getArray()) {
        if(legacy->size()!=static_cast<int>(current.size()))throw std::runtime_error("Legacy Sub-patch chain differs");
        for(std::size_t i=0;i<current.size();++i) {
            const auto& row=(*legacy)[static_cast<int>(i)];auto& fx=current[i];
            if(row["id"].toString().toStdString()!=fx.id.value||row["kind"].toString()!="gain")throw std::runtime_error("Legacy Sub-patch changes its native chain");
            fx.gain=static_cast<float>(static_cast<double>(row["gain"]));fx.bypass=static_cast<bool>(row["bypass"]);
        }
    }
    return current;
}
inline std::vector<mrs::NativeInsert> completeLiveSubPatchInserts(
    const juce::var& state,const juce::var& patch,const juce::var& sub) {
    auto target=patchInsertsWithSubPatch(state,patch,sub);
    // A parameter-only parent without opaque state needs its complete captured
    // baseline. Never inherit omitted controls from the previously active sound.
    if(std::any_of(target.begin(),target.end(),[](const auto& fx){return fx.kind==mrs::InsertKind::vst3 && fx.component_state.empty() && fx.controller_state.empty();})) {
        if(!patch["parameterBaseline"].isArray())
            throw std::runtime_error("Parent Patch has neither complete VST3 state nor a parameter baseline; capture the parent Patch first");
        auto baseline=decodeLivePatchInserts(state,patch);
        applyLivePatchParameterBaseline(baseline,patch["parameterBaseline"]);
        for(std::size_t i=0;i<target.size();++i) {
            auto& fx=target[i];
            if(fx.kind!=mrs::InsertKind::vst3 || !fx.component_state.empty() || !fx.controller_state.empty())continue;
            const auto overrides=fx.parameters;fx.parameters=baseline[i].parameters;
            for(const auto& value:overrides) {
                auto at=std::find_if(fx.parameters.begin(),fx.parameters.end(),[&](const auto& p){return p.id==value.id;});
                if(at==fx.parameters.end())fx.parameters.push_back(value);else *at=value;
            }
        }
    }
    return target;
}
// Only explicit, normalized VST3 parameter differences are eligible.
// Non-exposed preset changes require a separate full Patch, never an opaque
// Sub-patch clone. Capture/validation happens on the control thread at Stop.
inline juce::var subPatchChain(juce::var& /*state*/,const std::vector<mrs::NativeInsert>& base,
                               const std::vector<mrs::NativeInsert>& current) {
    if(!sameInsertStructure(base,current))
        throw std::runtime_error("Sub-patch cannot change the plugin chain; create a new Patch");
    juce::Array<juce::var> overrides;
    for(std::size_t i=0;i<base.size();++i) {
        const auto& original=base[i];
        const auto& edited=current[i];
        if(original.kind!=mrs::InsertKind::vst3) {
            if(original!=edited)throw std::runtime_error("Sub-patch cannot modify non-VST3 inserts; create a new Patch");
            continue;
        }
        if(original.bypass!=edited.bypass)
            throw std::runtime_error("Sub-patch bypass changes require a separate Patch");
        if(original.parameters.size()!=edited.parameters.size())
            throw std::runtime_error("Sub-patch parameter list differs from its base Patch");
        for(const auto& parameter:edited.parameters) {
            const auto before=std::find_if(original.parameters.begin(),original.parameters.end(),
                [&](const auto& p){return p.id==parameter.id;});
            if(before==original.parameters.end())
                throw std::runtime_error("Sub-patch parameter is not exposed in the base Patch");
            if(std::abs(static_cast<double>(parameter.value)-static_cast<double>(before->value))<=1.e-6)
                continue;
            if(!std::isfinite(parameter.value)||parameter.value<0.f||parameter.value>1.f)
                throw std::runtime_error("Sub-patch parameter value is outside normalized VST3 range");
            auto overrideValue=object();
            put(overrideValue,"insertId",juce::String::fromUTF8(edited.id.value.c_str()));
            put(overrideValue,"parameterId",static_cast<juce::int64>(parameter.id));
            put(overrideValue,"value",static_cast<double>(parameter.value));
            overrides.add(overrideValue);
        }
    }
    if(overrides.isEmpty()) {
        bool changedOpaque=false;
        for(std::size_t i=0;i<base.size();++i)
            if(base[i].kind==mrs::InsertKind::vst3 &&
               (base[i].component_state!=current[i].component_state ||
                base[i].controller_state!=current[i].controller_state))
                changedOpaque=true;
        throw std::runtime_error(changedOpaque?
            "VST3 changed only an internal preset/state, not exposed parameters. Capture a separate Patch":
            "No exposed VST3 parameter changes. Change an automatable parameter and capture again");
    }
    if(overrides.size()>maximumSubPatchOverrides)
        throw std::runtime_error("Sub-patch parameter override limit reached");
    auto result=object();
    put(result,"overrides",overrides);
    return result;
}
// Hybrid authoring: Auto prefers a cheap sparse parameter override when
// eligible changes exist, otherwise retains opaque state of changed VST3 slots.
// Snapshot is also user-selectable when parameter changes do not reproduce
// a vendor preset. The chain itself is immutable, and this runs only at Stop.
inline juce::var captureSubPatchVariant(juce::var& state,
    const std::vector<mrs::NativeInsert>& base,
    const std::vector<mrs::NativeInsert>& current,
    SubPatchCaptureMode mode=SubPatchCaptureMode::automatic) {
    if(!sameInsertStructure(base,current))
        throw std::runtime_error("Sub-patch cannot change the plugin chain; create a new Patch");
    for(std::size_t i=0;i<base.size();++i)
        if(base[i].bypass!=current[i].bypass ||
           (base[i].kind!=mrs::InsertKind::vst3 && base[i]!=current[i]))
            throw std::runtime_error("Sub-patch cannot change bypass/non-VST3 inserts; create a new Patch");
    if(mode!=SubPatchCaptureMode::snapshot) {
        try {
            auto parameterVariant=subPatchChain(state,base,current);
            put(parameterVariant,"type","parameters");
            put(parameterVariant,"formatVersion",2);
            return parameterVariant;
        } catch(const std::runtime_error& e) {
            if(mode==SubPatchCaptureMode::parameters)throw;
            // Do not hide incompatible chains, malformed values or illegal
            // authoring operations behind an opaque Snapshot fallback.
            const juce::String message=juce::String::fromUTF8(e.what());
            if(!message.startsWith("No exposed VST3 parameter changes") &&
               !message.startsWith("VST3 changed only an internal preset") &&
               !message.startsWith("Sub-patch parameter list differs"))
                throw;
        }
    }
    juce::Array<juce::var> states;
    for(std::size_t i=0;i<base.size();++i) {
        if(base[i].kind!=mrs::InsertKind::vst3)continue;
        if(base[i].component_state==current[i].component_state &&
           base[i].controller_state==current[i].controller_state)continue;
        auto row=object();
        put(row,"insertId",juce::String::fromUTF8(current[i].id.value.c_str()));
        put(row,"state",putLivePatchState(state,current[i]));
        states.add(row);
    }
    if(states.isEmpty())
        throw std::runtime_error("No VST3 state changes detected. Try Parameters or change a plugin control");
    auto result=object();
    put(result,"formatVersion",2);
    put(result,"type","snapshot");
    put(result,"states",juce::var(states));
    return result;
}
// Create an authoring variation from a captured Patch, not from a currently
// modified plugin. Parameters need the Base parameter metadata; Snapshot only
// needs the authoritative opaque Base state. No legacy-baseline migration.
inline juce::var captureSubPatchFromBase(juce::var& state,const juce::var& patch,
    const std::vector<mrs::NativeInsert>& captured,
    SubPatchCaptureMode mode=SubPatchCaptureMode::automatic) {
    auto base=decodeLivePatchInserts(state,patch);
    if(mode!=SubPatchCaptureMode::snapshot) {
        if(patch["parameterBaseline"].isArray())
            applyLivePatchParameterBaseline(base,patch["parameterBaseline"]);
        else if(mode==SubPatchCaptureMode::parameters)
            throw std::runtime_error(
                "Parameters requires a new Patch with VST3 baseline. Use Snapshot or capture a new Patch");
        else
            mode=SubPatchCaptureMode::snapshot;
    }
    return captureSubPatchVariant(state,base,captured,mode);
}
// Library state updates preserve IDs/names/colors and every timeline reference.
// Both helpers operate on a disposable show draft in one Undo transaction.
inline void replaceCapturedPatch(juce::var& state,const juce::String& channelId,
                                 const juce::String& patchId,
                                 const std::vector<mrs::NativeInsert>& captured,
                                 const juce::var& parameterBaseline={},bool allowUnchanged=false) {
    auto& target=require(require(state,"channels",channelId),"patches",patchId);
    const auto before=decodeLivePatchInserts(state,target);
    if(before==captured &&
       (!parameterBaseline.isArray()||
        sameShowValue(target["parameterBaseline"],parameterBaseline))) {
        if(allowUnchanged)return;
        throw std::runtime_error("No plugin changes to save in this Patch");
    }
    // The Patch owns the common chain; Update can add/remove inserts, but every
    // Sub-patch retains its per-insert state only for the *same* plugin slot.
    // Newly added inserts inherit their Patch state in every variation.
    const auto retained=[&](const juce::String& id) {
        const auto old=std::find_if(before.begin(),before.end(),[&](const auto& fx){
            return juce::String::fromUTF8(fx.id.value.c_str())==id;});
        const auto now=std::find_if(captured.begin(),captured.end(),[&](const auto& fx){
            return juce::String::fromUTF8(fx.id.value.c_str())==id;});
        return old!=before.end() && now!=captured.end() &&
            old->kind==now->kind && old->plugin_path==now->plugin_path &&
            old->class_id==now->class_id;
    };
    if(auto* subs=target["subPatches"].getArray())
        for(auto& sub:*subs) {
            if(const auto* existing=sub["overrides"].getArray()) {
                juce::Array<juce::var> filtered;
                for(const auto& row:*existing) {
                    const auto id=row["insertId"].toString();
                    bool known=retained(id);
                    if(known && parameterBaseline.isArray()) {
                        known=false;
                        for(const auto& baseline:*parameterBaseline.getArray())
                            if(baseline["insertId"].toString()==id)
                                if(const auto* params=baseline["parameters"].getArray())
                                    for(const auto& parameter:*params)
                                        if(parameter["id"]==row["parameterId"])known=true;
                    }
                    if(known)filtered.add(row.clone());
                }
                put(sub,"overrides",juce::var(filtered));
            }
            if(const auto* entries=sub["states"].getArray()) {
                juce::Array<juce::var> filtered;
                for(const auto& row:*entries)
                    if(retained(row["insertId"].toString()))filtered.add(row.clone());
                if(filtered.isEmpty()) {
                    // A Snapshot whose last modified insert was removed now
                    // inherits the updated Patch, like a fresh variation.
                    if(auto* object=sub.getDynamicObject())object->removeProperty("states");
                    put(sub,"type","parameters");
                    put(sub,"overrides",juce::var(juce::Array<juce::var>{}));
                } else put(sub,"states",juce::var(filtered));
            }
        }
    put(target,"inserts",encodeLivePatchInserts(state,captured));
    if(parameterBaseline.isArray())
        put(target,"parameterBaseline",parameterBaseline.clone());
    prunePatchStates(state);
}
inline void replaceCapturedSubPatch(juce::var& state,const juce::String& channelId,
                                    const juce::String& patchId,const juce::String& subId,
                                    const std::vector<mrs::NativeInsert>& captured,
                                    SubPatchCaptureMode mode=SubPatchCaptureMode::automatic,
                                    bool allowUnchanged=false) {
    auto& patch=require(require(state,"channels",channelId),"patches",patchId);
    auto& sub=require(patch,"subPatches",subId);
    juce::var fresh;
    try {
        fresh=captureSubPatchFromBase(state,patch,captured,mode);
    } catch(const std::runtime_error& error) {
        const auto message=juce::String::fromUTF8(error.what());
        if(!message.startsWith("No exposed VST3 parameter changes") &&
           !message.startsWith("No VST3 state changes detected"))
            throw;
        fresh=object();
        put(fresh,"type","parameters");
        put(fresh,"formatVersion",2);
        put(fresh,"overrides",juce::var(juce::Array<juce::var>{}));
    }
    if(sameShowValue(sub["overrides"],fresh["overrides"]) &&
       sameShowValue(sub["states"],fresh["states"]) &&
       sub["type"].toString()==fresh["type"].toString()) {
        if(allowUnchanged)return;
        throw std::runtime_error("Sub-patch already contains these changes");
    }
    if(auto* obj=sub.getDynamicObject()) {
        obj->removeProperty("inserts");obj->removeProperty("overrides");
        obj->removeProperty("states");
    }
    if(fresh["overrides"].isArray())put(sub,"overrides",fresh["overrides"]);
    if(fresh["states"].isArray())put(sub,"states",fresh["states"]);
    put(sub,"type",fresh["type"]);
    put(sub,"formatVersion",2);
    put(sub,"parameterMonitor",encodeLivePatchParameterBaseline(captured));
    prunePatchStates(state);
}
} // namespace ui::live
