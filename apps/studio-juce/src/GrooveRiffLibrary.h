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
inline bool equivalentSource(Riff a,Riff b){a.warnings.clear();b.warnings.clear();return a==b;}
inline LibraryResult importLibrary(const juce::File& root,const juce::File& source,const SourceProfile& profile,const std::atomic<bool>& cancel){
    LibraryResult result;require(source!=root&&!source.isAChildOf(root)&&!root.isAChildOf(source)&&!source.isSymbolicLink(),"Select a source outside the Groove library");validateProfile(profile);
    std::size_t visited{},totalBytes{};
    auto importOne=[&](const juce::File& file,const juce::String& folder){
        if(cancel.load()){result.cancelled=true;return;}if(++visited>maxLibraryItems){result.limited=true;return;}
        try{
            auto input=readBoundedFile(file,maxSourceBytes);auto riff=importAmple(input,file.getFileNameWithoutExtension().toStdString(),profile);auto encoded=encode(riff);if(totalBytes+encoded.size()>maxLibraryBytes){result.limited=true;return;}
            auto destination=safeFolder(root,folder);auto stem=juce::File::createLegalFileName(string(riff.name)).substring(0,120);if(stem.isEmpty())stem="Groove";
            auto target=destination.getChildFile(stem+".mrgroove");
            // Same content in the same folder is an idempotent import. Never
            // overwrite an existing different riff or the original BRiff file.
            int suffix=2;while(target.exists()){if(!target.isSymbolicLink()&&target.existsAsFile()){
                // A stored legacy semantic role may decode to the same current
                // riff although the XML bytes differ. Preserve the existing file.
                try{const auto existing=readBoundedFile(target,maxStoredBytes);if(existing==encoded||equivalentSource(decode(existing),riff)){++result.duplicates;return;}}
                catch(const std::exception&){/* Preserve a corrupt/different file and import under a unique name. */}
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
