#pragma once
#include "GrooveRiff.h"
#include <atomic>
#include <tuple>

namespace ui::groove_riff {
inline constexpr std::size_t maxLibraryItems=10000;
inline constexpr std::size_t maxLibraryBytes=64*1024*1024;
struct LibraryEntry {juce::File file;std::string folder;Riff riff;};
struct LibraryResult {std::vector<LibraryEntry> entries;std::vector<std::string> errors;std::size_t imported{},duplicates{},failed{};bool cancelled{},limited{};};
inline std::string readBoundedFile(const juce::File& file,std::size_t max){
    require(file.existsAsFile()&&!file.isSymbolicLink()&&file.getSize()>0&&file.getSize()<=static_cast<juce::int64>(max),"Missing, linked or oversized riff file");
    juce::MemoryBlock bytes;require(file.loadFileAsData(bytes)&&bytes.getSize()>0&&bytes.getSize()<=max,"Cannot read riff file");return {static_cast<const char*>(bytes.getData()),bytes.getSize()};
}
inline void recordError(LibraryResult& r,const juce::File& file,const char* message){++r.failed;if(r.errors.size()<30)r.errors.push_back(file.getFileName().toStdString()+": "+message);}
inline juce::File safeFolder(const juce::File& library,const juce::String& relative){
    require(!library.isSymbolicLink()&&library.createDirectory().wasOk(),"Cannot create Groove library");
    auto result=library;auto pieces=juce::StringArray::fromTokens(relative,"/\\","");
    for(auto part:pieces){require(part.isNotEmpty()&&part!="."&&part!="..","Invalid Groove folder");result=result.getChildFile(part);require(result.isAChildOf(library)&&!result.isSymbolicLink()&&result.createDirectory().wasOk(),"Cannot create Groove subfolder");}return result;
}
inline void scanLibrary(const juce::File& root,LibraryResult& result,const std::atomic<bool>& cancel){
    if(!root.isDirectory()||root.isSymbolicLink())return;
    std::size_t bytes{},visited{};
    for(const auto& entry:juce::RangedDirectoryIterator(root,true,"*.mrgroove",juce::File::findFiles,juce::File::FollowSymlinks::no)){
        if(cancel.load()){result.cancelled=true;break;}if(++visited>maxLibraryItems){result.limited=true;break;}
        auto file=entry.getFile();const auto size=file.getSize();if(size<=0||size>static_cast<juce::int64>(maxStoredBytes)){recordError(result,file,"Invalid stored file size");continue;}
        if(bytes+static_cast<std::size_t>(size)>maxLibraryBytes){result.limited=true;break;}bytes+=static_cast<std::size_t>(size);
        try{auto folder=file.getParentDirectory()==root?std::string{}:file.getParentDirectory().getRelativePathFrom(root).toStdString();result.entries.push_back({file,std::move(folder),decode(readBoundedFile(file,maxStoredBytes))});}catch(const std::exception& e){recordError(result,file,e.what());}
    }
    std::sort(result.entries.begin(),result.entries.end(),[](const LibraryEntry& a,const LibraryEntry& b){return std::tuple{a.folder,a.riff.name,a.file.getFullPathName()}<std::tuple{b.folder,b.riff.name,b.file.getFullPathName()};});
}
inline LibraryResult loadLibrary(const juce::File& root,const std::atomic<bool>& cancel){LibraryResult r;scanLibrary(root,r,cancel);return r;}
// Diagnostics are derived from the importer, not source content. Ignore
// warning wording/order changes for deduplication, but preserve all source
// timing, controller metadata, notes and chords in the equality contract.
inline bool equivalentSource(Riff a,Riff b){
    a.warnings.clear();b.warnings.clear();
    // The tuning label is entered text, not music or source instrument data.
    // Numeric open-string pitches still participate in the equality contract.
    a.profile.name.clear();b.profile.name.clear();return a==b;
}
// Only request open-string pitches that could resolve an actually sounding
// event. Explicit FX and silent source events do not need a tuning prompt.
using MissingOpenStrings=std::map<int,int>; // string ID -> largest missing fret
inline MissingOpenStrings missingOpenStrings(const Riff& riff){
    MissingOpenStrings result;
    for(const auto& event:riff.events)if(event.kind==EventKind::unresolved&&event.stringId&&event.fret&&event.velocity&&
        !string(get(event.source,"Muted")).equalsIgnoreCase("true"))
        result[*event.stringId]=std::max(result[*event.stringId],*event.fret);
    return result;
}
struct TuningRequest {juce::File file;MissingOpenStrings strings;};
struct TuningScan {std::vector<TuningRequest> requests;bool cancelled{},limited{};};
using TuningAssignments=std::map<juce::File,SourceProfile>;
inline void validateTuningSource(const juce::File& root,const juce::File& source){
    require(source!=root&&!source.isAChildOf(root)&&!root.isAChildOf(source)&&!source.isSymbolicLink(),"Select a source outside the Groove library");
}
// Read-only bounded preflight, before any library directory is created. Broken
// files are diagnosed by the ordinary importer; no tuning can repair bad XML.
inline TuningScan scanSourceTuning(const juce::File& root,const juce::File& source,const std::atomic<bool>& cancel){
    TuningScan result;validateTuningSource(root,source);
    std::size_t visited{},bytes{};
    const auto inspect=[&](const juce::File& file){
        if(cancel.load()){result.cancelled=true;return;}
        if(++visited>maxLibraryItems){result.limited=true;return;}
        try{
            const auto input=readBoundedFile(file,maxSourceBytes);
            if(input.size()>maxLibraryBytes-bytes){result.limited=true;return;}
            bytes+=input.size();
            const auto riff=importAmple(input,file.getFileNameWithoutExtension().toStdString());
            auto missing=missingOpenStrings(riff);
            if(!missing.empty())result.requests.push_back({file,std::move(missing)});
        }catch(const std::exception&){/* The import pass reports malformed files. */}
    };
    if(source.isDirectory()){
        for(const auto& item:juce::RangedDirectoryIterator(source,true,"*",juce::File::findFiles,juce::File::FollowSymlinks::no)){
            if(cancel.load()){result.cancelled=true;break;}
            if(result.limited)break;
            const auto file=item.getFile();if(file.hasFileExtension("briff"))inspect(file);
        }
    }else if(source.hasFileExtension("briff"))inspect(source);
    else throw std::invalid_argument("Select a BRiff file or folder");
    if(cancel.load())result.cancelled=true;
    std::sort(result.requests.begin(),result.requests.end(),[](const auto& a,const auto& b){return a.file.getFullPathName()<b.file.getFullPathName();});
    return result;
}
inline void validateMissingTuning(const SourceProfile& profile,const MissingOpenStrings& missing){
    require(profile.openStrings.size()==missing.size(),"Enter exactly the requested source string IDs");
    for(const auto& [id,fret]:missing){
        const auto found=profile.openStrings.find(id);
        require(found!=profile.openStrings.end()&&found->second+fret<=127,"Missing string ID or pitch/fret outside MIDI range");
    }
}
inline bool canResolvePriorImport(Riff previous,const Riff& next){
    if(previous.events.size()!=next.events.size())return false;
    bool improved{};
    for(std::size_t i=0;i<previous.events.size();++i){
        auto& old=previous.events[i];const auto& replacement=next.events[i];
        if(old.kind==EventKind::unresolved&&old.stringId&&old.fret&&replacement.kind==EventKind::note&&replacement.pitch){
            old.kind=replacement.kind;old.pitch=replacement.pitch;improved=true;
        }
    }
    if(!improved)return false;
    for(const auto& [id,pitch]:previous.profile.openStrings){
        const auto at=next.profile.openStrings.find(id);
        if(at==next.profile.openStrings.end()||at->second!=pitch)return false;
    }
    previous.profile=next.profile;
    return equivalentSource(std::move(previous),next);
}
inline LibraryResult importLibrary(const juce::File& root,const juce::File& source,const SourceProfile& profile,const std::atomic<bool>& cancel,
                                   const TuningAssignments* assignments=nullptr){
    LibraryResult result;validateTuningSource(root,source);validateProfile(profile);
    std::size_t visited{},totalBytes{};
    auto importOne=[&](const juce::File& file,const juce::String& folder){
        if(cancel.load()){result.cancelled=true;return;}if(++visited>maxLibraryItems){result.limited=true;return;}
        try{
            auto sourceProfile=profile;
            if(assignments)if(const auto at=assignments->find(file);at!=assignments->end())sourceProfile=at->second;
            auto input=readBoundedFile(file,maxSourceBytes);auto riff=importAmple(input,file.getFileNameWithoutExtension().toStdString(),sourceProfile);
            // File content may have changed since preflight; never silently
            // write a newly unresolved sounding pitch in contextual mode.
            if(assignments)require(missingOpenStrings(riff).empty(),"Source tuning changed; reimport with the missing string pitches");
            auto encoded=encode(riff);if(totalBytes+encoded.size()>maxLibraryBytes){result.limited=true;return;}
            auto destination=safeFolder(root,folder);auto stem=juce::File::createLegalFileName(string(riff.name)).substring(0,120);if(stem.isEmpty())stem="Groove";
            auto target=destination.getChildFile(stem+".mrgroove");
            // Same content in the same folder is an idempotent import. Never
            // overwrite an existing different riff or the original BRiff file.
            int suffix=2;while(target.exists()){if(!target.isSymbolicLink()&&target.existsAsFile()){
                // A stored legacy semantic role may decode to the same current
                // riff although the XML bytes differ. Preserve the existing file.
                bool upgrade=false;
                try{const auto existing=readBoundedFile(target,maxStoredBytes);const auto decoded=decode(existing);if(existing==encoded||equivalentSource(decoded,riff)){++result.duplicates;return;}upgrade=canResolvePriorImport(decoded,riff);}
                catch(const std::exception&){/* Preserve a corrupt/different file and import under a unique name. */}
                if(upgrade){
                    juce::TemporaryFile temporary(target);require(temporary.getFile().replaceWithData(encoded.data(),encoded.size())&&temporary.overwriteTargetFileWithTemporary(),"Cannot update previously unresolved riff");totalBytes+=encoded.size();++result.imported;return;
                }
            }require(suffix<=10000,"Too many duplicate riff names");target=destination.getChildFile(stem+" ("+juce::String(suffix++)+").mrgroove");}
            juce::TemporaryFile temporary(target);require(temporary.getFile().replaceWithData(encoded.data(),encoded.size())&&!target.exists()&&temporary.overwriteTargetFileWithTemporary(),"Cannot save imported riff");totalBytes+=encoded.size();++result.imported;
        }catch(const std::exception& e){recordError(result,file,e.what());}
    };
    if(source.isDirectory()){
        for(const auto& item:juce::RangedDirectoryIterator(source,true,"*",juce::File::findFiles,juce::File::FollowSymlinks::no)){
            if(cancel.load()){result.cancelled=true;break;}if(result.limited)break;auto file=item.getFile();if(!file.hasFileExtension("briff"))continue;
            auto parent=file.getParentDirectory();auto folder=source.getFileName();if(parent!=source)folder+="/"+parent.getRelativePathFrom(source);importOne(file,folder);
        }
    }else if(source.hasFileExtension("briff"))importOne(source,source.getParentDirectory().getFileName());else throw std::invalid_argument("Select a BRiff file or folder");
    // Cancellation stops imports, not the catalogue reload needed for consistent display.
    std::atomic<bool> neverCancel{false};scanLibrary(root,result,result.cancelled?neverCancel:cancel);return result;
}
inline SourceProfile parseTuning(juce::String input){SourceProfile profile;input=input.trim();if(input.isEmpty())return profile;profile.name=input.toStdString();auto parts=juce::StringArray::fromTokens(input,",; ","");for(const auto& part:parts){const auto text=part.toStdString();const auto split=text.find('=');require(split!=std::string::npos,"Source tuning: use stringID=MIDI, separated by commas");require(profile.openStrings.emplace(integer(std::string_view(text).substr(0,split),0,15),integer(std::string_view(text).substr(split+1),0,127)).second,"Duplicate source string ID");}require(!profile.openStrings.empty(),"Enter a source tuning");validateProfile(profile);return profile;}
} // namespace ui::groove_riff
