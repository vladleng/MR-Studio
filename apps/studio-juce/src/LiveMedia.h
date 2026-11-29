#pragma once
#include "LiveDocument.h"
#include <mrs/project_folders.hpp>
#include <mrs/sha256.hpp>
#include <mrs/audio.hpp>
#include <filesystem>
#include <memory>

namespace ui::live {
namespace fs = std::filesystem;

inline fs::path mediaFsPath(const juce::File& file) {
    return fs::path(file.getFullPathName().toWideCharPointer());
}
inline juce::File mediaJuceFile(const fs::path& path) {
    return juce::File(juce::String(path.wstring().c_str()));
}

// Change only the WAV reference of a known exported stem. The caller owns
// the detached Show edit and MediaCopy transaction. Keep concert settings,
// including trims/regions, and reject incompatible source lengths. Legacy
// manually imported WAVs do not acquire an identity by name or position.
inline void validateExportedStemExtent(const juce::var& state,const juce::String& item,
                                      const juce::var& row,const mrs::audio::WavFile& wav) {
    const auto seconds=static_cast<double>(wav.frame_count)/wav.sample_rate;
    const auto tolerance=1./wav.sample_rate;
    if(static_cast<double>(row["trimStart"])>=seconds||
       (!row["trimEnd"].isVoid()&&static_cast<double>(row["trimEnd"])>seconds+tolerance))
        throw std::runtime_error("Replacement WAV is too short for the Item trim");
    const auto regions=playbackRegions(state,item,row);
    if(const auto* entries=regions.getArray())
        for(const auto& region:*entries) {
            const auto end=(static_cast<double>(region["offset"])+static_cast<double>(region["length"]))*
                playbackSecondsPerBar(state,item);
            if(end>seconds+tolerance)
                throw std::runtime_error("Replacement WAV is too short for an Item region");
        }
}
inline void replaceExportedStemFile(juce::var& state,const juce::String& item,
                                    juce::var current,const juce::File& file) {
    const auto identity=current["exportedStemId"];
    if(!named(identity))throw std::runtime_error("Missing exported stem identity");
    const auto wav=mrs::audio::inspect_wav(mediaFsPath(file));
    validateExportedStemExtent(state,item,current,wav);
    const auto stored=state["library"][juce::Identifier(item)];
    if(stored.isString()) {
        auto saved=juce::JSON::parse(stored.toString());
        bool changed=false;
        for(auto row:playbackRows(saved,item)) {
            if(row["exportedStemId"]!=identity)continue;
            validateExportedStemExtent(saved,item,row,wav);
            if(row["file"]!=file.getFullPathName()) {
                put(row,"file",file.getFullPathName());
                changed=true;
            }
        }
        if(changed) {
            validatePlayback(saved);
            put(map(state,"library"),item,juce::JSON::toString(saved,true,17));
        }
    }
    put(current,"file",file.getFullPathName());
}

// Readable path labels are not identity. Limit each component, preserve Unicode,
// and reject Windows device names even on non-Windows hosts.
inline juce::String mediaPathLabel(juce::String label, const juce::String& fallback,int limit=80) {
    label=label.trim().substring(0,limit);
    const auto forbidden=juce::String::fromUTF8("<>:\"/\\|?*");
    for(int i=0;i<forbidden.length();++i)
        label=label.replaceCharacter(forbidden[i],'_');
    for(juce::juce_wchar c=1;c<32;++c)
        label=label.replaceCharacter(c,'_');
    label=label.trim();
    while(label.endsWithChar('.')||label.endsWithChar(' '))
        label=label.dropLastCharacters(1);
    if(label.isEmpty()||label=="."||label=="..")label=fallback;
    const auto device=label.upToFirstOccurrenceOf(".",false,false).trim().toUpperCase();
    if(device=="CON"||device=="PRN"||device=="AUX"||device=="NUL"||
       device=="CONIN$"||device=="CONOUT$"||
       ((device.startsWith("COM")||device.startsWith("LPT"))&&
        device.length()==4&&((device[3]>='1'&&device[3]<='9')||
        device[3]==0xb9||device[3]==0xb2||device[3]==0xb3)))
        label="_"+label;
    return label;
}
inline bool insideShowMedia(const fs::path& path,const fs::path& root) {
    const auto relative=path.lexically_relative(root);
    return !relative.empty()&&!relative.is_absolute()&&*relative.begin()!=".."&&relative!=".";
}
inline fs::path mediaComponent(const juce::String& name) {
    return fs::path(name.toWideCharPointer());
}

// Stable Item ID -> allocated folder label is Show-level metadata, never
// part of a Browser saved Item snapshot. A rename does not move live WAVs:
// shared refs and Undo remain valid. Save As allocates from current names.
// SHA-256 remains content identity; reuse identical bytes across all Items,
// including existing hash-named folders. Never follow directory symlinks.
class ShowMediaCopy {
public:
    explicit ShowMediaCopy(const juce::File& show)
        : root_(mediaFsPath(show.getParentDirectory())), copies_(root_,false) {}
    juce::File own(const juce::File& file,juce::var& state,const juce::String& item,
                   const juce::String& stemName={}) {
        if (!file.existsAsFile() || !file.hasFileExtension("wav"))
            throw std::runtime_error("Missing or unsupported Show WAV: "+file.getFullPathName().toStdString());
        const auto source=mediaFsPath(file);
        const auto canonical=fs::canonical(source);
        const auto mediaRoot=fs::canonical(root_/"Media");
        if(const auto found=resolved_.find(canonical);found!=resolved_.end())
            return mediaJuceFile(found->second);
        if(insideShowMedia(canonical,mediaRoot)) {
            const auto target=root_/"Media"/canonical.lexically_relative(mediaRoot);
            resolved_.emplace(canonical,target);
            return mediaJuceFile(target);
        }
        const auto digest=mrs::sha256_file(canonical);
        const auto bytes=fs::file_size(canonical);
        // Size is a cheap filter; matching bytes are confirmed by SHA-256.
        // Do not trust an old directory name or user-edited WAV as a hash.
        for(auto it=fs::recursive_directory_iterator(mediaRoot),last=fs::recursive_directory_iterator();
            it!=last;++it) {
            if(it->is_symlink()) {it.disable_recursion_pending();continue;}
            if(it->is_directory()) {
                if(!insideShowMedia(fs::canonical(it->path()),mediaRoot))it.disable_recursion_pending();
                continue;
            }
            if(!it->is_regular_file()||!mediaJuceFile(it->path()).hasFileExtension("wav")||
               it->file_size()!=bytes)continue;
            const auto existing=fs::canonical(it->path());
            if(!insideShowMedia(existing,mediaRoot)||mrs::sha256_file(existing)!=digest)continue;
            const auto target=root_/"Media"/existing.lexically_relative(mediaRoot);
            resolved_.emplace(canonical,target);
            return mediaJuceFile(target);
        }
        const auto folder=folderFor(state,item);
        const auto absoluteFolder=root_/folder;
        const auto base=mediaPathLabel(stemName.isNotEmpty()?stemName:file.getFileNameWithoutExtension(),"Stem");
        auto filename=base+".wav";
        for(int suffix=2;nameExists(absoluteFolder,filename);++suffix) {
            if(suffix>10000)throw std::runtime_error("Too many WAV name collisions");
            filename=base+" ("+juce::String(suffix)+").wav";
        }
        const auto destination=copies_.verified(canonical,folder/mediaComponent(filename),digest);
        resolved_.emplace(canonical,destination);
        return mediaJuceFile(destination);
    }
    void commit() noexcept { copies_.commit(); }

    // Includes saved Browser snapshots, but allocates directories using
    // the CURRENT Item name, not a historical name in a saved snapshot.
    void ownAll(juce::var& state) {
        state.getDynamicObject()->removeProperty("mediaFolders");
        ownBindings(state,state);
        const auto library=state["library"];
        if(library.isObject()) {
            juce::StringArray keys;
            for(const auto& pair:library.getDynamicObject()->getProperties())
                if(pair.value.isString())keys.add(pair.name.toString());
            for(const auto& key:keys) {
                auto saved=juce::JSON::parse(library[juce::Identifier(key)].toString());
                if(!saved["performance"]["nativePlayback"].isObject())continue;
                validatePlayback(saved);
                ownBindings(saved,state);
                put(map(state,"library"),key,juce::JSON::toString(saved,true,17));
            }
        }
    }
private:
    static bool nameExists(const fs::path& directory,const juce::String& name) {
        if(!fs::exists(directory))return false;
        if(fs::is_symlink(directory)||!fs::is_directory(directory))
            throw std::runtime_error("Invalid Show media directory");
        for(const auto& entry:fs::directory_iterator(directory))
            if(juce::String(entry.path().filename().wstring().c_str()).equalsIgnoreCase(name))return true;
        return false;
    }
    fs::path folderFor(juce::var& state,const juce::String& id) {
        const auto item=find(state,"items",id);
        if(!item.isObject())throw std::runtime_error("Missing Item for Show media");
        auto& folders=map(state,"mediaFolders");
        const auto assigned=folders[juce::Identifier(id)].toString();
        auto label=assigned;
        const auto used=[&](const juce::String& name) {
            for(const auto& entry:folders.getDynamicObject()->getProperties())
                if(entry.name.toString()!=id&&entry.value.toString().equalsIgnoreCase(name))return true;
            return false;
        };
        if(label.isNotEmpty()) {
            // Validate the complete allocated component (including suffix).
            if(label.length()>96||mediaPathLabel(label,"Item",96)!=label||used(label))
                throw std::runtime_error("Invalid or conflicting Item media folder");
        } else {
            const auto base=mediaPathLabel(item["name"].toString(),"Item");
            label=base;
            for(int suffix=2;used(label)||nameExists(root_/"Media",label);++suffix) {
                if(suffix>10000)throw std::runtime_error("Too many Item media folder collisions");
                label=base+" ("+juce::String(suffix)+")";
            }
            put(folders,id,label);
        }
        const auto relative=fs::path("Media")/mediaComponent(label);
        const auto absolute=root_/relative;
        if(fs::is_symlink(absolute)||(fs::exists(absolute)&&
           (!fs::is_directory(absolute)||!insideShowMedia(fs::canonical(absolute),fs::canonical(root_/"Media")))))
            throw std::runtime_error("Unsafe Item media directory");
        return relative;
    }
    void ownBindings(juce::var& bindingsState,juce::var& ownerState) {
        const auto bindings=bindingsState["performance"]["nativePlayback"];
        if(bindings.isObject())
            for(const auto& pair:bindings.getDynamicObject()->getProperties()) {
                const auto id=pair.name.toString();
                for(auto row:playbackRows(bindingsState,id))
                    put(row,"file",own(juce::File(row["file"].toString()),ownerState,id).getFullPathName());
            }
    }
    fs::path root_;
    mrs::desktop::MediaCopy copies_;
    std::map<fs::path,fs::path> resolved_;
};

// Only known superseded export WAVs may be retired. Inspect persisted
// references including saved Browser snapshots and recorded takes.
inline void collectStudioWavReferences(const juce::var& value,const juce::File& folder,
                                       std::vector<juce::File>& refs) {
    if(const auto* entries=value.getArray()){
        for(const auto& entry:*entries)collectStudioWavReferences(entry,folder,refs);
    }else if(const auto* obj=value.getDynamicObject()){
        for(const auto& pair:obj->getProperties())
            collectStudioWavReferences(pair.value,folder,refs);
    }else if(value.isString()){
        const auto path=value.toString();
        if(path.length()<=4096&&path.endsWithIgnoreCase(".wav")){
            const auto file=folder.getChildFile(path);
            refs.push_back(file);
            if(file.existsAsFile())refs.push_back(mediaJuceFile(fs::canonical(mediaFsPath(file))));
        }
    }
}
// Compare the relative path below Media, not the spelling of the Show's
// ancestors (Windows temp directories may have an 8.3 alias). A redirected
// child, including a junction to another owned directory, is still rejected.
inline bool safeOwnedMediaPath(const fs::path& root,const fs::path& path) {
    if(!insideShowMedia(path,root)||fs::is_symlink(root)||fs::is_symlink(path))return false;
    for(auto parent=path.parent_path();parent!=root;parent=parent.parent_path()){
        if(parent.empty()||parent==parent.parent_path()||fs::is_symlink(parent))return false;
    }
    const auto relative=path.lexically_relative(root);
    for(const auto& component:relative)if(component==".."||component==".")return false;
    const auto canonicalRoot=fs::canonical(root),canonicalPath=fs::canonical(path);
    return insideShowMedia(canonicalPath,canonicalRoot)&&
           mediaJuceFile(canonicalPath)==mediaJuceFile(canonicalRoot/relative);
}
inline bool safeStudioRetiredFile(const juce::File& show,const juce::File& file) {
    const auto root=mediaFsPath(show.getParentDirectory().getChildFile("Media"));
    const auto path=mediaFsPath(file);
    return file.hasFileExtension("wav")&&file.existsAsFile()&&fs::is_regular_file(path)&&
           safeOwnedMediaPath(root,path);
}
inline void logMediaRetirement(const juce::String& reason,const juce::File& file) {
    juce::Logger::writeToLog("live_media_retirement: "+reason+" ["+file.getFullPathName()+"]");
}
inline std::vector<juce::File> studioRetirementPlan(const juce::File& show,const juce::var& state,
                                                  const std::vector<juce::File>& retired) noexcept {
    try{
        if(retired.empty())return {};
        const auto folder=show.getParentDirectory();
        // A private managed folder should contain exactly one Show.
        for(const auto& other:folder.findChildFiles(juce::File::findFiles,false,"*.mrlive"))
            if(other!=show)return {};
        std::vector<juce::File> refs;
        collectStudioWavReferences(state,folder,refs);
        if(const auto* library=state["library"].getDynamicObject())
            for(const auto& pair:library->getProperties()){
                juce::var snapshot;
                if(!pair.value.isString()||juce::JSON::parse(pair.value.toString(),snapshot).failed()||!snapshot.isObject())return {};
                collectStudioWavReferences(snapshot,folder,refs);
            }
        std::vector<juce::File> result;
        for(const auto& file:retired){
            if(!safeStudioRetiredFile(show,file)){
                logMediaRetirement("retained: not a verified owned WAV",file);
                continue;
            }
            // The reference collector records both spellings. Check both
            // candidate spellings too, so an alias cannot bypass protection.
            const auto canonicalFile=mediaJuceFile(fs::canonical(mediaFsPath(file)));
            if(std::find(refs.begin(),refs.end(),file)!=refs.end()||
               std::find(refs.begin(),refs.end(),canonicalFile)!=refs.end()){
                logMediaRetirement("retained: referenced by published Show",file);
                continue;
            }
            if(std::find(result.begin(),result.end(),file)==result.end())
                result.push_back(file);
        }
        return result;
    }catch(const std::exception& e){
        logMediaRetirement("plan aborted: "+juce::String::fromUTF8(e.what()),show);
        return {};
    }catch(...){return {};}
}
inline void retireStudioWavs(const juce::File& show,const std::vector<juce::File>& retired) noexcept {
    try{
        if(retired.empty())return;
        const auto published=LiveDocument::read(show);
        const auto safe=studioRetirementPlan(show,published.interfaceState,retired);
        for(const auto& file:safe)if(safeStudioRetiredFile(show,file)){
            std::error_code ec;
            if(!fs::remove(mediaFsPath(file),ec)&&ec)
                logMediaRetirement("WAV removal failed: "+juce::String(ec.message()),file);
        }
    }catch(const std::exception& e){
        logMediaRetirement("cleanup aborted: "+juce::String::fromUTF8(e.what()),show);
    }catch(...){}
}

struct DeletedItemMedia {
    std::vector<juce::File> wavs;
    juce::File folder;
    bool managed{};
};
inline DeletedItemMedia deletedItemMedia(const LiveDocument& doc,const juce::File& show,const juce::String& item) {
    DeletedItemMedia result;
    if(!doc.managedMedia||show==juce::File())return result;
    result.managed=true;
    const auto& state=doc.interfaceState;
    const auto append=[&](const juce::var& version){
        for(const auto& row:playbackRows(version,item)){
            const auto path=row["file"].toString();
            if(juce::File::isAbsolutePath(path))result.wavs.emplace_back(path);
        }
    };
    append(state);
    const auto stored=state["library"][juce::Identifier(item)];
    if(stored.isString()){
        juce::var saved;
        if(juce::JSON::parse(stored.toString(),saved).failed()||!saved.isObject())
            throw std::runtime_error("Cannot inspect saved Item media");
        append(saved);
    }
    const auto label=state["mediaFolders"][juce::Identifier(item)].toString();
    if(label.isNotEmpty()&&mediaPathLabel(label,"Item",96)==label)
        result.folder=show.getParentDirectory().getChildFile("Media").getChildFile(label);
    return result;
}
// Post-commit: never destroy shared or unknown files in an Item directory.
inline juce::String retireDeletedItemMedia(const juce::File& show,const DeletedItemMedia& media) noexcept {
    try{
        if(!media.managed)return "Item deleted. External/unmanaged media retained.";
        retireStudioWavs(show,media.wavs);
        bool retained=false;
        const auto root=show.getParentDirectory().getChildFile("Media");
        std::vector<juce::File> folders;
        if(media.folder!=juce::File())folders.push_back(media.folder);
        for(const auto& file:media.wavs){
            if(file.existsAsFile())retained=true;
            const auto parent=file.getParentDirectory();
            if(parent.getParentDirectory()==root&&std::find(folders.begin(),folders.end(),parent)==folders.end())
                folders.push_back(parent);
        }
        const auto current=LiveDocument::read(show);
        bool privateFolder=true;
        for(const auto& other:show.getParentDirectory().findChildFiles(juce::File::findFiles,false,"*.mrlive"))
            if(other!=show)privateFolder=false;
        for(const auto& directory:folders){
            if(!directory.exists())continue;
            bool assigned=false;
            if(auto* obj=current.interfaceState["mediaFolders"].getDynamicObject())
                for(const auto& property:obj->getProperties())
                    if(root.getChildFile(property.value.toString())==directory)assigned=true;
            const auto folder=mediaFsPath(directory);
            if(privateFolder&&!assigned&&directory.getParentDirectory()==root&&
               fs::is_directory(folder)&&safeOwnedMediaPath(mediaFsPath(root),folder)){
                std::error_code ec;
                if(!fs::remove(folder,ec)&&ec) // empty directory ONLY
                    logMediaRetirement("directory retained: "+juce::String(ec.message()),directory);
            }
            if(directory.exists())retained=true;
        }
        return retained?"Item deleted. Shared, external, unknown or locked media retained.":"Item and unused owned stems deleted.";
    }catch(...){return "Item deleted; media cleanup incomplete. Remaining files were retained.";}
}

inline std::unique_ptr<ShowMediaCopy> beginOwnedMedia(const LiveDocument& document,const juce::File& show) {
    if(!document.managedMedia||show==juce::File())return {};
    return std::make_unique<ShowMediaCopy>(show);
}

// Save As is a new document, never an in-place migration. Reserve its folder
// exclusively and publish the JSON only after all referenced media are copied.
inline juce::File writeManagedShowCopy(const LiveDocument& source,const juce::File& requested) {
    auto document=source.clone();
    if(!document.projects.empty())throw std::runtime_error("Linked Studio projects cannot be copied as native Shows");
    const auto selected=requested.withFileExtension("mrlive");
    const auto name=selected.getFileNameWithoutExtension();
    if(name.trim().isEmpty()||name=="."||name=="..")throw std::runtime_error("Choose a Show name");
    const auto root=selected.getParentDirectory().getFileName()==name
        ? selected.getParentDirectory():selected.getParentDirectory().getChildFile(name);
    const auto file=root.getChildFile(selected.getFileName());
    if(selected.exists()||root.exists())throw std::runtime_error("Show destination exists; choose a new Show name");
    fs::create_directories(mediaFsPath(root.getParentDirectory()));
    if(!fs::create_directory(mediaFsPath(root)))throw std::runtime_error("Show destination exists");
    try {
        ShowMediaCopy media(file);
        document.title=name;
        document.managedMedia=true;
        media.ownAll(document.interfaceState);
        document.write(file);
        media.commit();
    } catch (...) {
        // MediaCopy has rolled back newly published WAVs. Remove only empty
        // directories, never files or a directory with unexpected contents.
        std::error_code ec;
        const auto mediaRoot=mediaFsPath(root.getChildFile("Media"));
        for(fs::directory_iterator it(mediaRoot,ec),end;!ec&&it!=end;it.increment(ec)) {
            std::error_code ignored;
            if(!it->is_symlink(ignored)&&it->is_directory(ignored))
                fs::remove(it->path(),ignored);
        }
        ec.clear();fs::remove(mediaRoot,ec);
        ec.clear();fs::remove(mediaFsPath(root),ec);
        throw;
    }
    return file;
}
} // namespace ui::live
