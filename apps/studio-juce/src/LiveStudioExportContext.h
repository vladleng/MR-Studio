#pragma once
#include "LiveDocument.h"
#include "LiveMedia.h"
#include "LiveShowLease.h"
#include "LiveShowContextImport.h"
#include <mrs/core.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <stop_token>

// Studio -> native Live show. Do not approximate unsupported timing maps.
namespace ui::live {
struct StudioStemAssignment {
    mrs::Id source;
    juce::String channel;
};
inline juce::StringArray studioPlaybackGroups(const juce::var& state) {
    juce::StringArray result;
    for(const auto& channel:*state["channels"].getArray()) {
        const auto id=channel["id"].toString();
        if(isPlaybackGroup(state,id))result.add(id);
    }
    return result;
}
inline juce::StringArray studioPlaybackChannels(const juce::var& state,const juce::String& group) {
    juce::StringArray result;
    if(!isPlaybackGroup(state,group))return result;
    for(const auto& channel:*state["channels"].getArray()) {
        const auto id=channel["id"].toString();
        if(id!=group && channel["type"].toString()=="Playback" &&
           playbackGroupForChannel(state,{},id)==group)result.add(id);
    }
    return result;
}
// Source IDs identify renderer inputs only. The destination is always the
// explicitly selected Show channel ID, never a source ID or a WAV filename.
inline void validateStudioAssignments(const juce::var& state,const juce::String& group,
        std::span<const mrs::Id> selected,std::span<const StudioStemAssignment> assignments) {
    if(!isPlaybackGroup(state,group))throw std::runtime_error("Choose an existing Playback group");
    if(selected.empty()||selected.size()>32||assignments.size()!=selected.size())
        throw std::runtime_error("Assign every selected stem (1..32 stems)");
    const auto channels=studioPlaybackChannels(state,group);
    std::set<juce::String> destinations;
    std::set<std::string> sources;
    for(std::size_t i=0;i<selected.size();++i) {
        const auto& assignment=assignments[i];
        if(assignment.source!=selected[i]||!sources.insert(assignment.source.value).second)
            throw std::runtime_error("Missing or duplicate source in stem assignment");
        if(assignment.channel.isEmpty()||!channels.contains(assignment.channel))
            throw std::runtime_error("Assign every stem to an existing channel of this Playback");
        if(!destinations.insert(assignment.channel).second)
            throw std::runtime_error("Two stems cannot use the same Playback channel");
    }
}
struct StudioPlaybackAssignment {
    juce::String group;
    std::vector<StudioStemAssignment> stems;

    void validate(const juce::var& state,std::span<const mrs::Id> selected) const {
        validateStudioAssignments(state,group,selected,stems);
        for(const auto& stem:stems) {
            const auto channel=find(state,"channels",stem.channel);
            if(channel["playbackParent"].toString()!=group ||
               static_cast<bool>(channel["playbackIndependent"]))
                throw std::runtime_error("Legacy stem has no saved Playback parent. Assign an explicit child channel in MR Live.");
        }
    }
};
struct StudioShowPreview {
    juce::File file;
    LiveDocument document;
    std::string digest;
    static StudioShowPreview read(const juce::File& requested) {
        const auto savedFile=canonicalShowFile(requested);
        if(!savedFile.existsAsFile()||!savedFile.hasFileExtension("mrlive")||savedFile.getSize()>maximumShowBytes)
            throw std::runtime_error("Choose an existing .mrlive Show");
        auto savedDigest=mrs::sha256_file(mediaFsPath(savedFile));
        auto savedDocument=LiveDocument::read(savedFile);
        if(!savedDocument.managedMedia||!savedDocument.projects.empty())
            throw std::runtime_error("Save the target as a native managed Show first");
        StudioShowPreview result{savedFile,std::move(savedDocument),std::move(savedDigest)};
        result.requireCurrent();
        return result;
    }
    void requireCurrent()const {
        if(!file.existsAsFile()||file.getSize()>maximumShowBytes||
           mrs::sha256_file(mediaFsPath(file))!=digest)
            throw std::runtime_error("Show changed. Reload Show and confirm stem assignments again.");
    }
};
// Master mix has a reserved, stable identity separate from real track IDs.
// This synthetic Track exists only in detached export metadata, never in Core.
inline mrs::Id studioStereoMixId(const mrs::Project& project) {
    return {"mrstudio-master-mix:"+project.id.value};
}
inline bool studioStereoMixIdentity(const juce::var& id) {
    return id.toString().startsWith("mrstudio-master-mix:");
}
inline std::shared_ptr<const mrs::Project> studioStereoMixMetadata(std::shared_ptr<const mrs::Project> source) {
    auto copy=std::make_shared<mrs::Project>(*source);
    mrs::Track track;track.id=studioStereoMixId(*source);track.name="Stereo Mix";
    if(std::any_of(copy->tracks.begin(),copy->tracks.end(),[&](const auto& row){return row.id==track.id;}))
        throw std::runtime_error("Reserved Stereo Mix identity collides with a real track");
    copy->tracks.push_back(std::move(track));
    return copy;
}
// A manually planned Item is a valid first-export target, but an Item
// with manually attached audio must not be mistaken for an empty one.
inline bool studioEmptyUpdateTarget(const juce::var& state,const juce::String& itemId) {
    const auto item=find(state,"items",itemId);
    if(!item.isObject()||!playbackRows(state,itemId).empty())return false;
    if(const auto* tracks=item["tracks"].getArray())for(const auto& track:*tracks)
        if(!track["media"].isVoid()||track["recordTrack"].isObject())return false;
    return true;
}
inline bool studioUpdateModeCompatible(const juce::var& state,const juce::String& item,
                                       bool mix,const juce::String& identity={}) {
    const auto rows=playbackRows(state,item);
    if(rows.empty())return studioEmptyUpdateTarget(state,item);
    const bool hasMix=std::any_of(rows.begin(),rows.end(),[](const auto& row){return studioStereoMixIdentity(row["exportedStemId"]);});
    if(!mix)return !hasMix&&std::any_of(rows.begin(),rows.end(),[](const auto& row){return named(row["exportedStemId"]);});
    return rows.size()==1&&studioStereoMixIdentity(rows.front()["exportedStemId"])&&
           (identity.isEmpty()||rows.front()["exportedStemId"].toString()==identity);
}
inline std::vector<juce::String> studioPortableWavNames(const mrs::Project& project,std::span<const mrs::Id> selected) {
    juce::StringArray used;
    std::vector<juce::String> names;
    for(const auto& id:selected){
        const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& row){return row.id==id;});
        if(track==project.tracks.end())throw std::runtime_error("Missing export source track");
        const auto base=mediaPathLabel(juce::String::fromUTF8(track->name.c_str()),"Stem");
        auto name=base+".wav";
        for(int suffix=2;used.contains(name,true);++suffix)name=base+" ("+juce::String(suffix)+").wav";
        used.add(name);names.push_back(name);
    }
    return names;
}
inline ShowContextSong studioExportContext(const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
                                          const juce::String& title,bool includeSections=true,bool includeChords=true) {
    if(begin<0||end<=begin||end>mrs::max_sample)throw std::invalid_argument("Invalid Live export range");
    const mrs::Timeline timeline(project.time,project.sample_rate);
    const auto firstTick=timeline.to_ticks(begin);
    const auto firstPosition=timeline.musical_position(firstTick);
    if(firstPosition.beat!=1||firstPosition.tick!=0||timeline.to_samples(firstTick)!=begin)
        throw std::runtime_error("MR Live export must start on a bar boundary to preserve click and grid alignment");
    const auto tempo=std::find_if(project.time.tempos.rbegin(),project.time.tempos.rend(),
        [&](const auto& p){return timeline.to_samples(p.tick)<=begin;});
    const auto meter=std::find_if(project.time.meters.rbegin(),project.time.meters.rend(),
        [&](const auto& p){return p.bar<=firstPosition.bar;});
    if(tempo==project.time.tempos.rend()||meter==project.time.meters.rend())
        throw std::runtime_error("Missing source tempo or meter");
    for(const auto& point:project.time.tempos){
        const auto sample=timeline.to_samples(point.tick);
        if(sample>begin&&sample<end&&point.bpm!=tempo->bpm)
            throw std::runtime_error("MR Live does not yet support variable tempo within an item");
    }
    for(const auto& point:project.time.meters){
        const auto sample=timeline.to_samples(timeline.to_ticks(mrs::MusicalPosition{point.bar,1,0}));
        if(sample>begin&&sample<end&&(point.numerator!=meter->numerator||point.denominator!=meter->denominator))
            throw std::runtime_error("MR Live does not yet support meter changes within an item");
    }
    const double secondsPerBar=60./tempo->bpm*4.*meter->numerator/meter->denominator;
    const double samplesPerBar=secondsPerBar*project.sample_rate;
    const double barTicks=static_cast<double>(mrs::ppq)*4.*meter->numerator/meter->denominator;
    // Derive duration from the exact rendered interval, not a rounded tick.
    const double exactBars=static_cast<double>(end-begin)/samplesPerBar;
    // Sample rounding at a bar boundary must not reject an otherwise valid
    // minimum or maximum item. Keep all other fractional durations intact.
    const double tolerance=1./samplesPerBar;
    const double bars=std::abs(exactBars-1.)<=tolerance?1.:
        std::abs(exactBars-4096.)<=tolerance?4096.:exactBars;
    if(bars<1.||bars>4096.||tempo->bpm<20.||tempo->bpm>400.)
        throw std::runtime_error("Export range or tempo is outside MR Live item limits");
    ShowContextSong result;
    result.sourceItemOrdinal=0;result.sourceItemTitle=title;
    result.bpm=tempo->bpm;result.lengthBars=bars;
    result.sourceMeter=juce::String(meter->numerator)+"/"+juce::String(meter->denominator);
    juce::Array<juce::var> sections,chords;
    const auto append=[&](auto& rows,const auto& event,const char* key,const std::string& text){
        const double a=std::max(0.,static_cast<double>(event.start-firstTick)/barTicks);
        const double b=std::min(bars,static_cast<double>(event.end-firstTick)/barTicks);
        if(b<=a)return;
        // The destination enforces a quarter-bar minimum. Reject actual
        // short events; tolerate only floating-point arithmetic noise.
        const auto length=b-a;
        const auto normalizedLength=length<.25&&length>=.25-1.e-10?.25:length;
        auto row=object();
        put(row,"id",freshId());put(row,"start",a);put(row,"length",normalizedLength);
        put(row,key,juce::String::fromUTF8(text.c_str()));rows.add(row);
    };
    if(includeSections)for(const auto& event:project.sections)append(sections,event,"name",event.name);
    if(includeChords)for(const auto& event:project.chords)append(chords,event,"symbol",event.symbol);
    result.sections=juce::var(sections);result.chords=juce::var(chords);
    result.sourceSectionCount=sections.size();result.sourceChordCount=chords.size();
    validateMusicalRows(result.sections,MusicalLane::sections);
    validateMusicalRows(result.chords,MusicalLane::chords);
    return result;
}

// Build the new Item on a detached copy. The caller retains the media
// transaction and is responsible for locking/revalidating the target before
// any publication. No Setlist entries or active selection are changed.
struct StudioExportAppend {
    LiveDocument document;
    juce::String itemId;
};
inline StudioExportAppend appendStudioExportItem(const LiveDocument& target,
        const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
        const juce::String& title,std::span<const mrs::Id> selected,
        const juce::File& stagedDirectory,bool includeSections=true,bool includeChords=true,
        const StudioPlaybackAssignment* assignment=nullptr) {
    if(!target.managedMedia||!target.projects.empty())
        throw std::runtime_error("Save the target as a native managed Show before direct export");
    if(!named(juce::var(title))||selected.empty()||selected.size()>32)
        throw std::runtime_error("Choose an Item name and 1..32 stems");
    auto context=studioExportContext(project,begin,end,title,includeSections,includeChords);
    auto candidate=target.clone();
    candidate.ensureInterface();
    auto& show=candidate.interfaceState;
    std::vector<juce::String> names;
    std::vector<mrs::Id> usedTracks;
    for(const auto& id:selected) {
        const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),
            [&](const auto& t){return t.id==id;});
        if(track==project.tracks.end()||std::find(usedTracks.begin(),usedTracks.end(),id)!=usedTracks.end())
            throw std::runtime_error("Missing or duplicate selected track");
        usedTracks.push_back(id);
        names.push_back(juce::String::fromUTF8(track->name.c_str()));
    }
    std::vector<juce::String> channels;
    if(assignment) {
        assignment->validate(show,selected);
        for(const auto& stem:assignment->stems)channels.push_back(stem.channel);
    } else {
        // Reuse the Show's primary Playback and compatible named child channels.
        // Never rename/reconfigure an existing channel. New shared channels use
        // the normal addChannel contract (empty track slots in existing Items).
        auto primary=primaryPlaybackId(show);
        if(primary.isEmpty())primary=addChannel(show,"Playback","Playback");
        for(std::size_t i=0;i<names.size();++i) {
            juce::String channel;
            for(const auto& entry:*show["channels"].getArray()) {
                const auto id=entry["id"].toString();
                if(entry["type"].toString()=="Playback"&&entry["playbackParent"].toString()==primary&&
                   !static_cast<bool>(entry["playbackIndependent"])&&entry["name"].toString()==names[i]&&
                   std::find(channels.begin(),channels.end(),id)==channels.end()) {
                    channel=id;break;
                }
            }
            if(channel.isEmpty()) {
                channel=addChannel(show,"Playback",names[i]);
                put(require(show,"channels",channel),"playbackParent",primary);
            }
            channels.push_back(channel);
        }
    }
    context.targetItemId=addItem(show,title);
    put(require(show,"items",context.targetItemId),"meter",context.sourceMeter);
    applyShowContext(show,context,{includeSections,true,includeChords,true});
    put(require(show,"items",context.targetItemId),"duration",static_cast<double>(end-begin)/project.sample_rate);
    for(std::size_t i=0;i<selected.size();++i) {
        const auto staged=stagedDirectory.getChildFile("stem-"+juce::String(static_cast<int>(i+1))+".wav");
        bindPlaybackSource(show,context.targetItemId,channels[i],staged.getFullPathName(),false);
        auto row=playbackStem(show,context.targetItemId,playbackStemForChannel(show,context.targetItemId,channels[i]));
        put(row,"exportedStemId",juce::String::fromUTF8(selected[i].value.c_str()));
    }
    candidate.validate();
    return {std::move(candidate),context.targetItemId};
}

// A new source needs a compatible lane with an empty working Item slot.
// Preserve authored track media, clip and patch data.
inline bool studioNamedChild(const juce::var& channel,const juce::String& primary) {
    return channel["type"].toString()=="Playback"&&channel["playbackParent"].toString()==primary&&
           !static_cast<bool>(channel["playbackIndependent"]);
}
inline void appendStudioUpdateStem(juce::var& state,const juce::String& item,
                                  const juce::String& name,const juce::String& identity,
                                  const juce::File& file) {
    auto primary=primaryPlaybackId(state);
    if(primary.isEmpty()){
        if(!studioEmptyUpdateTarget(state,item))
            throw std::runtime_error("Missing Playback parent for new stem");
        primary=addChannel(state,"Playback","Playback");
    }
    juce::String lane;
    for(const auto& entry:*state["channels"].getArray()){
        const auto id=entry["id"].toString();
        if(studioNamedChild(entry,primary)&&entry["name"].toString()==name&&
           playbackSlotFree(state,item,id)){
            lane=id;break;
        }
    }
    if(lane.isEmpty()){
        lane=addChannel(state,"Playback",name);
        put(require(state,"channels",lane),"playbackParent",primary);
    }
    bindPlaybackSource(state,item,lane,file.getFullPathName(),false);
    auto row=playbackStem(state,item,playbackStemForChannel(state,item,lane));
    put(row,"exportedStemId",identity);
}

// Retain the Item Track slots. Their saved gain is also used when an
// empty destination receives a WAV again.
inline std::vector<juce::File> detachStudioExportedStems(juce::var& state,
        const juce::String& itemId,std::map<juce::String,juce::var>& previous) {
    std::vector<juce::File> retired;
    std::vector<juce::var> retained;
    for(const auto& row:playbackRows(state,itemId)) {
        auto source=row.clone();
        source.getDynamicObject()->removeProperty("stems");
        if(named(row["exportedStemId"])) {
            const auto channel=playbackChannelId(state,row);
            auto track=channelItemTrack(state,itemId,channel);
            if(track.isObject()&&number(row["gain"]))put(track,"playbackGain",row["gain"]);
            previous.emplace(channel,std::move(source));
            retired.emplace_back(row["file"].toString());
            resetPlaybackRegions(state,itemId,row);
        } else {
            retained.push_back(std::move(source));
        }
    }
    auto bindings=map(performance(state),"nativePlayback");
    if(retained.empty()) {
        bindings.getDynamicObject()->removeProperty(juce::Identifier(itemId));
    } else {
        auto root=retained.front();
        juce::Array<juce::var> children;
        for(std::size_t i=1;i<retained.size();++i)children.add(retained[i]);
        if(!children.isEmpty())put(root,"stems",children);
        put(bindings,itemId,root);
    }
    return retired;
}

inline void validateStudioUpdateSlots(const juce::var& state,const juce::String& itemId,
                                      const StudioPlaybackAssignment& assignment) {
    std::size_t retained=0;
    for(const auto& row:playbackRows(state,itemId))
        if(!named(row["exportedStemId"]))++retained;
    if(retained+assignment.stems.size()>32)
        throw std::runtime_error("Playback supports up to 32 sources, including manual WAVs");
    for(const auto& stem:assignment.stems) {
        const auto track=channelItemTrack(state,itemId,stem.channel);
        if(!track["media"].isVoid()||!track["recordTrack"].isVoid())
            throw std::runtime_error("Destination contains manually attached or recorded audio");
        if(playbackChannelHasSource(state,itemId,stem.channel)) {
            const auto row=playbackStem(state,itemId,playbackStemForChannel(state,itemId,stem.channel));
            if(!named(row["exportedStemId"]))
                throw std::runtime_error("Destination contains a manual WAV. Choose a different stem channel.");
        } else if(track.isObject()) {
            const auto clips=state["performance"]["clips"][juce::Identifier(track["id"].toString())];
            if(clips.size()>0)throw std::runtime_error("Destination contains existing clips");
        }
    }
}

// Musical data can change independently of audio and concert settings.
// Preserve exact existing spans' identity and visual metadata. A changed
// or removed performance-controlled section requires explicit reconciliation.
inline void studioUpdateMusicalLane(juce::var& state,const juce::String& item,
                                    MusicalLane lane,const juce::var& incoming) {
    validateMusicalRows(incoming,lane);
    const auto before=musicalRows(state,item,lane);
    auto next=incoming.clone();
    std::set<juce::String> retained;
    const auto* label=lane==MusicalLane::sections?"name":"symbol";
    for(auto& row:*next.getArray()){
        juce::var matched;
        int matches=0;
        if(const auto* entries=before.getArray())for(const auto& existing:*entries)
            if(existing[label]==row[label]&&
               std::abs(static_cast<double>(existing["start"])-static_cast<double>(row["start"]))<1.e-7&&
               std::abs(static_cast<double>(existing["length"])-static_cast<double>(row["length"]))<1.e-7){
                matched=existing;++matches;
            }
        if(matches==1&&retained.insert(matched["id"].toString()).second)
            row=matched.clone();
    }
    if(lane==MusicalLane::sections)
        if(const auto* entries=before.getArray())for(const auto& existing:*entries)
            if(!retained.contains(existing["id"].toString())&&
               itemPerformanceMode(state,existing["id"].toString())!=mrs::PerformanceMode::normal)
                throw std::runtime_error("Sections update conflicts with a concert performance mode: "+
                    existing["name"].toString().toStdString()+". Reconcile the section in MR Live first.");
    setMusicalRows(state,item,lane,next);
}

inline bool studioUpdateTimingMatches(const juce::var& item,const ShowContextSong& context,
                                     double duration,double tolerance) {
    return std::abs(duration-static_cast<double>(item["duration"]))<=tolerance&&
           context.sourceMeter==item["meter"].toString()&&
           std::abs(*context.bpm-static_cast<double>(item["tempo"]))<=1.e-7&&
           std::abs(*context.lengthBars-static_cast<double>(item["bars"]))<=1.e-6;
}
inline void studioUpdateTiming(juce::var& state,const juce::String& itemId,
                               const ShowContextSong& context,double duration,double tolerance,
                               const std::set<juce::String>& selected,bool enabled) {
    auto& item=require(state,"items",itemId);
    if(studioUpdateTimingMatches(item,context,duration,tolerance))return;
    if(!enabled)throw std::runtime_error("Source timing differs; select Timing / Length to update explicitly");
    for(const auto& row:playbackRows(state,itemId))
        if(!named(row["exportedStemId"])||!selected.contains(row["exportedStemId"].toString()))
            throw std::runtime_error("Timing changes require all existing exported stems; manual or unselected WAVs need reconciliation");
    const double bars=*context.lengthBars;
    const double oldBars=static_cast<double>(item["bars"]);
    // Patch bounds remain in bars, authored audio regions in seconds.
    if(const auto* tracks=item["tracks"].getArray())for(const auto& track:*tracks){
        if(track["recordTrack"].isObject()||!track["media"].isVoid())
            throw std::runtime_error("Timing change conflicts with recorded or manually attached track media");
        if(const auto* spans=track["spans"].getDynamicObject())
            for(const auto& span:spans->getProperties())
                if(static_cast<double>(span.value["start"])+static_cast<double>(span.value["length"])>bars+1.e-7)
                    throw std::runtime_error("New length would cut an existing Patch or Sub-patch block");
        const auto clipRows=state["performance"]["clips"][juce::Identifier(track["id"].toString())];
        if(clipRows.isArray()&&clipRows.size()>0&&!playbackChannelHasSource(state,itemId,track["channelId"].toString()))
            throw std::runtime_error("Timing change conflicts with non-Playback clip data");
    }
    const auto view=state["performance"]["arrangement"][juce::Identifier(itemId)];
    const double start=static_cast<double>(view["start"]);
    if(start>bars-.25+1.e-7)throw std::runtime_error("New length conflicts with Item start");
    if(!view["length"].isVoid()){
        const double length=static_cast<double>(view["length"]);
        if(std::abs(length-oldBars)>=1.e-6&&length>bars+1.e-7)
            throw std::runtime_error("New length conflicts with authored Item end");
    }
    pinLegacyPlaybackTimebase(state,itemId,playbackSecondsPerBar(state,itemId));
    if(!view["length"].isVoid()&&std::abs(static_cast<double>(view["length"])-oldBars)<1.e-6)
        setItemView(state,itemId,"length",bars);
    put(item,"tempo",*context.bpm);put(item,"meter",context.sourceMeter);
    put(item,"bars",bars);put(item,"duration",duration);
}
inline void validateStudioUpdatedBounds(const juce::var& state,const juce::String& itemId) {
    const double bars=static_cast<double>(find(state,"items",itemId)["bars"]);
    for(const auto lane:{MusicalLane::sections,MusicalLane::chords}){
        const auto rows=musicalRows(state,itemId,lane);
        if(const auto* entries=rows.getArray())for(const auto& row:*entries)
            if(static_cast<double>(row["start"])+static_cast<double>(row["length"])>bars+1.e-7)
                throw std::runtime_error("New length would hide an existing section or chord");
    }
    for(const auto& row:playbackRows(state,itemId)){
        const auto regions=playbackRegions(state,itemId,row);
        if(const auto* entries=regions.getArray())for(const auto& region:*entries)
            if(static_cast<double>(region["start"])+static_cast<double>(region["length"])>bars+1.e-7)
                throw std::runtime_error("New length would hide an authored Playback region");
    }
}

// Own the destination lease from before rendering until publication or abort.
// The detached document is the only model mutated on the export worker.
// Old/non-cooperating writers are checked by digest, but must not be used
// concurrently: only applications taking the lease can be serialized.
class StudioShowExportTarget {
public:
    explicit StudioShowExportTarget(const juce::File& file)
        : file_(canonicalShowFile(file)), lease_(file_) {
        if(!file_.hasFileExtension("mrlive")||!file_.existsAsFile()||
           file_.getSize()>maximumShowBytes)
            throw std::runtime_error("Choose an existing MR Live Show");
        digest_=mrs::sha256_file(mediaFsPath(file_));
        target_=LiveDocument::read(file_);
        if(!target_.managedMedia||!target_.projects.empty())
            throw std::runtime_error("Save the target as a native managed Show before direct export");
        const auto root=mediaFsPath(file_.getParentDirectory());
        const auto media=root/"Media";
        if(!fs::is_directory(media)||fs::is_symlink(media)||
           fs::canonical(media).parent_path()!=fs::canonical(root))
            throw std::runtime_error("Target Show requires its own Media directory");
        checkUnchanged();
    }
    // The selector is a read-only preview, not an ownership lease. Bind
    // its explicit Item choice to the exact bytes seen by the user.
    void requirePreviewDigest(const std::string& expected)const{
        if(expected.empty()||expected!=digest_)
            throw std::runtime_error("Target Show changed. Reload Show and confirm the destination again.");
        checkUnchanged();
    }
    std::optional<juce::String> publish(const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
        const juce::String& title,std::span<const mrs::Id> selected,const juce::File& staged,
        bool includeSections,bool includeChords,std::stop_token stop={},
        const StudioPlaybackAssignment* assignment=nullptr) {
        if(stop.stop_requested())return std::nullopt;
        checkUnchanged();
        auto prepared=appendStudioExportItem(target_,project,begin,end,title,selected,staged,
                                             includeSections,includeChords,assignment);
        auto& state=prepared.document.interfaceState;
        ShowMediaCopy media(file_);
        // Own only the new Item's WAVs. Existing Items are
        // untouched (except the standard empty slots for new shared channels).
        for(auto row:playbackRows(state,prepared.itemId)) {
            if(stop.stop_requested())return std::nullopt;
            const auto identity=row["exportedStemId"].toString();
            const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),
                [&](const auto& t){return juce::String::fromUTF8(t.id.value.c_str())==identity;});
            if(track==project.tracks.end())throw std::runtime_error("Missing exported source track");
            const juce::File source(row["file"].toString());
            const auto wav=mrs::audio::inspect_wav(mediaFsPath(source));
            if(wav.sample_rate!=48000||wav.bits!=24||wav.channels!=2)
                throw std::runtime_error("Invalid rendered Show stem format");
            validateExportedStemExtent(state,prepared.itemId,row,wav);
            const auto owned=media.own(source,state,prepared.itemId,juce::String::fromUTF8(track->name.c_str()));
            put(row,"file",owned.getFullPathName());
        }
        prepared.document.validate();
        checkUnchanged();
        if(stop.stop_requested())return std::nullopt;
        // write() stages and replaces the JSON last. Until it succeeds the
        // MediaCopy destructor rolls back only newly copied files.
        prepared.document.write(file_);
        media.commit(); // noexcept; the JSON now owns the media
        return prepared.itemId;
    }
    // Assigned exports replace the entire marked set. The unassigned
    // publisher retains the legacy source-identity update contract used
    // by Stereo Mix and existing regression fixtures.
    std::optional<juce::String> publishUpdate(const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
        const juce::String& itemId,std::span<const mrs::Id> selected,const juce::File& staged,
        std::stop_token stop={},bool includeSections=false,bool includeChords=false,bool includeTiming=false,
        const StudioPlaybackAssignment* assignment=nullptr) {
        if(stop.stop_requested())return std::nullopt;
        checkUnchanged();
        auto candidate=target_.clone();
        auto& state=candidate.interfaceState;
        const auto item=find(state,"items",itemId);
        if(itemId.isEmpty()||!item.isObject()||selected.empty()||selected.size()>32)
            throw std::runtime_error("Choose an existing Item and 1..32 exported stems to update");
        const bool mix=selected.size()==1&&selected.front()==studioStereoMixId(project);
        const auto mixIdentity=mix?juce::String::fromUTF8(selected.front().value.c_str()):juce::String();
        if(!studioUpdateModeCompatible(state,itemId,mix,mixIdentity))
            throw std::runtime_error("Choose an empty Item or a compatible previously exported Item; manual audio and incompatible export modes cannot be replaced");
        const auto context=studioExportContext(project,begin,end,item["name"].toString(),includeSections,includeChords);
        const double duration=static_cast<double>(end-begin)/project.sample_rate;
        const double tolerance=1./48000.+1./project.sample_rate;
        const bool timingChanged=!studioUpdateTimingMatches(item,context,duration,tolerance);
        std::map<juce::String,juce::var> previousByChannel;
        std::map<juce::String,juce::String> manualGroups;
        std::vector<juce::File> retired;
        if(assignment) {
            assignment->validate(state,selected);
            validateStudioUpdateSlots(state,itemId,*assignment);
            for(const auto& row:playbackRows(state,itemId))
                if(!named(row["exportedStemId"]))
                    manualGroups.emplace(playbackChannelId(state,row),playbackGroupForRow(state,itemId,row));
            retired=detachStudioExportedStems(state,itemId,previousByChannel);
        }
        std::set<juce::String> selectedIdentities;
        for(const auto& id:selected)selectedIdentities.insert(juce::String::fromUTF8(id.value.c_str()));
        studioUpdateTiming(state,itemId,context,duration,tolerance,selectedIdentities,includeTiming);
        if(includeSections)studioUpdateMusicalLane(state,itemId,MusicalLane::sections,context.sections);
        if(includeChords)studioUpdateMusicalLane(state,itemId,MusicalLane::chords,context.chords);
        if(timingChanged||includeSections||includeChords)validateStudioUpdatedBounds(state,itemId);
        ShowMediaCopy media(file_);
        std::set<juce::String> used;
        for(std::size_t i=0;i<selected.size();++i) {
            if(stop.stop_requested())return std::nullopt;
            const auto identity=juce::String::fromUTF8(selected[i].value.c_str());
            if(!used.insert(identity).second)throw std::runtime_error("Duplicate source track in update");
            const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),
                [&](const auto& value){return value.id==selected[i];});
            if(track==project.tracks.end())throw std::runtime_error("Missing source track in update");
            juce::var current;
            if(!assignment)
                for(const auto& row:playbackRows(state,itemId))
                    if(row["exportedStemId"].toString()==identity)current=row;
            const auto source=staged.getChildFile("stem-"+juce::String(static_cast<int>(i+1))+".wav");
            const auto wav=mrs::audio::inspect_wav(mediaFsPath(source));
            if(wav.sample_rate!=48000||wav.bits!=24||wav.channels!=2||
               std::abs(static_cast<double>(wav.frame_count)/wav.sample_rate-duration)>tolerance)
                throw std::runtime_error("Invalid rendered replacement WAV format or length");
            const auto trackName=juce::String::fromUTF8(track->name.c_str());
            if(assignment) {
                const auto& channel=assignment->stems[i].channel;
                const auto owned=media.own(source,state,itemId,trackName);
                bindPlaybackSource(state,itemId,channel,owned.getFullPathName(),false);
                auto row=playbackStem(state,itemId,playbackStemForChannel(state,itemId,channel));
                put(row,"exportedStemId",identity);
                if(const auto prior=previousByChannel.find(channel);prior!=previousByChannel.end()) {
                    for(const auto* key:{"gain","mute","solo","outputs"})
                        if(!prior->second[key].isVoid())put(row,key,prior->second[key]);
                }
                validateExportedStemExtent(state,itemId,row,wav);
            }else if(current.isObject()){
                const auto previous=mrs::audio::inspect_wav(mediaFsPath(juce::File(current["file"].toString())));
                if(!(includeTiming&&timingChanged)&&
                   std::abs(static_cast<double>(previous.frame_count)/previous.sample_rate-duration)>tolerance)
                    throw std::runtime_error("Replacement extent differs from existing source");
                retired.emplace_back(current["file"].toString());
                validateExportedStemExtent(state,itemId,current,wav);
                const auto owned=media.own(source,state,itemId,trackName);
                replaceExportedStemFile(state,itemId,current,owned);
            }else{
                const auto owned=media.own(source,state,itemId,trackName);
                appendStudioUpdateStem(state,itemId,trackName,identity,owned);
            }
        }
        if(assignment)
            for(const auto& row:playbackRows(state,itemId)) {
                const auto channel=playbackChannelId(state,row);
                const auto prior=manualGroups.find(channel);
                if(prior!=manualGroups.end() && playbackGroupForRow(state,itemId,row)!=prior->second)
                    throw std::runtime_error("Export would change the routing of a legacy manual WAV");
            }
        candidate.validate();
        checkUnchanged();
        if(stop.stop_requested())return std::nullopt;
        // Deletion is not part of the rollback transaction. Only retire
        // known superseded, unreferenced files after the new Show is durable.
        const auto retirement=studioRetirementPlan(file_,candidate.interfaceState,retired);
        candidate.write(file_);
        media.commit();
        retireStudioWavs(file_,retirement);
        return itemId;
    }
private:
    void checkUnchanged() const {
        if(!file_.existsAsFile()||file_.getSize()>maximumShowBytes||
           mrs::sha256_file(mediaFsPath(file_))!=digest_)
            throw std::runtime_error("Target Show changed during export; nothing was published. Retry.");
    }
    juce::File file_;
    LiveShowLease lease_;
    std::string digest_;
    LiveDocument target_;
};

// Prepare a detached document on the UI owner. Its file references are
// relative to the eventual export folder, and the existing serializer
// preserves that relationship.
inline LiveDocument studioExportDocument(const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
        const juce::String& title,std::span<const mrs::Id> selected,const juce::File& directory,
        bool includeSections=true,bool includeChords=true){
    if(selected.empty()||selected.size()>32)throw std::runtime_error("MR Live supports 1..32 stems");
    auto context=studioExportContext(project,begin,end,title,includeSections,includeChords);
    const auto names=studioPortableWavNames(project,selected);
    LiveDocument doc;doc.title=title;doc.ensureInterface();
    auto& show=doc.interfaceState;
    context.targetItemId=addItem(show,title);
    auto item=require(show,"items",context.targetItemId);
    put(item,"meter",context.sourceMeter);
    applyShowContext(show,context,{includeSections,true,includeChords,true});
    // applyShowContext replaces the candidate; reacquire the item object.
    item=require(show,"items",context.targetItemId);
    put(item,"duration",static_cast<double>(end-begin)/project.sample_rate);
    auto primary=primaryPlaybackId(show);
    if(primary.isEmpty())primary=addChannel(show,"Playback","Playback");
    std::vector<mrs::Id> used;
    for(std::size_t i=0;i<selected.size();++i){
        const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),
            [&](const auto& t){return t.id==selected[i];});
        if(track==project.tracks.end()||std::find(used.begin(),used.end(),selected[i])!=used.end())
            throw std::runtime_error("Missing or duplicate selected track");
        used.push_back(selected[i]);
        const auto channel=addChannel(show,"Playback",juce::String::fromUTF8(track->name.c_str()));
        put(require(show,"channels",channel),"playbackParent",primary);
        const auto file=directory.getChildFile(names[i]);
        bindPlaybackSource(show,context.targetItemId,channel,file.getFullPathName(),false);
        auto row=playbackStem(show,context.targetItemId,playbackStemForChannel(show,context.targetItemId,channel));
        // Stable source-track identity; filename, order, and channel title are not identity.
        put(row,"exportedStemId",juce::String::fromUTF8(track->id.value.c_str()));
    }
    // Browser only: never insert a performance entry or start playback.
    doc.validate();
    return doc;
}
}
