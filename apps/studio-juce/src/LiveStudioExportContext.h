#pragma once
#include "LiveDocument.h"
#include "LiveShowContextImport.h"
#include <mrs/core.hpp>
#include <algorithm>
#include <cmath>

// Studio -> native Live show. Do not approximate unsupported timing maps.
namespace ui::live {
inline ShowContextSong studioExportContext(const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
                                          const juce::String& title) {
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
    for(const auto& event:project.sections)append(sections,event,"name",event.name);
    for(const auto& event:project.chords)append(chords,event,"symbol",event.symbol);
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
        const juce::File& stagedDirectory,bool includeSections=true,bool includeChords=true) {
    if(!target.managedMedia||!target.projects.empty())
        throw std::runtime_error("Save the target as a native managed Show before direct export");
    if(!named(juce::var(title))||selected.empty()||selected.size()>32)
        throw std::runtime_error("Choose an Item name and 1..32 stems");
    auto context=studioExportContext(project,begin,end,title);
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
    // Reuse the Show's primary Playback and compatible named child channels.
    // Never rename/reconfigure an existing channel. New shared channels use
    // the normal addChannel contract (empty track slots in existing Items).
    auto primary=primaryPlaybackId(show);
    if(primary.isEmpty())primary=addChannel(show,"Playback","Playback");
    std::vector<juce::String> channels{primary};
    for(std::size_t i=1;i<names.size();++i) {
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
    saveItem(show,context.targetItemId);
    candidate.validate();
    return {std::move(candidate),context.targetItemId};
}

// Prepare a detached document on the UI owner. Its file references are
// relative to the eventual export folder, and the existing serializer
// preserves that relationship in both working and Browser saved versions.
inline LiveDocument studioExportDocument(const mrs::Project& project,mrs::Sample begin,mrs::Sample end,
        const juce::String& title,std::span<const mrs::Id> selected,const juce::File& directory){
    if(selected.empty()||selected.size()>32)throw std::runtime_error("MR Live supports 1..32 stems");
    auto context=studioExportContext(project,begin,end,title);
    LiveDocument doc;doc.title=title;doc.ensureInterface();
    auto& show=doc.interfaceState;
    context.targetItemId=addItem(show,title);
    auto item=require(show,"items",context.targetItemId);
    put(item,"meter",context.sourceMeter);
    applyShowContext(show,context,{true,true,true,true});
    // applyShowContext replaces the candidate; reacquire the item object.
    item=require(show,"items",context.targetItemId);
    put(item,"duration",static_cast<double>(end-begin)/project.sample_rate);
    std::vector<mrs::Id> used;
    for(std::size_t i=0;i<selected.size();++i){
        const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),
            [&](const auto& t){return t.id==selected[i];});
        if(track==project.tracks.end()||std::find(used.begin(),used.end(),selected[i])!=used.end())
            throw std::runtime_error("Missing or duplicate selected track");
        used.push_back(selected[i]);
        const auto channel=addChannel(show,"Playback",juce::String::fromUTF8(track->name.c_str()));
        if(i>0)put(require(show,"channels",channel),"playbackParent",primaryPlaybackId(show));
        const auto file=directory.getChildFile("stem-"+juce::String(static_cast<int>(i+1))+".wav");
        bindPlaybackSource(show,context.targetItemId,channel,file.getFullPathName(),false);
        auto row=playbackStem(show,context.targetItemId,playbackStemForChannel(show,context.targetItemId,channel));
        // Stable source-track identity; filename, order, and channel title are not identity.
        put(row,"exportedStemId",juce::String::fromUTF8(track->id.value.c_str()));
    }
    saveItem(show,context.targetItemId);
    // Browser only: never insert a performance entry or start playback.
    doc.validate();
    return doc;
}
}
