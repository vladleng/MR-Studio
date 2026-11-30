#pragma once
#include <juce_core/juce_core.h>
#include <filesystem>
#include <vector>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ui::live {
// A saved explicit choice is authoritative. In automatic mode inspect link
// targets, not their displayed names; never pick between different installs.
inline bool validLiveExecutable(const juce::File& file) {
    return file!=juce::File()&&file.existsAsFile()&&file.getFileName().equalsIgnoreCase("MR Live.exe");
}
inline bool sameLiveExecutable(const juce::File& a,const juce::File& b) {
    if(a==b)return true;
    std::error_code ec;
    return std::filesystem::equivalent(
        std::filesystem::path(a.getFullPathName().toWideCharPointer()),
        std::filesystem::path(b.getFullPathName().toWideCharPointer()),ec);
}
inline juce::String expandLiveLinkTarget(juce::String value) {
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
inline juce::Array<juce::File> liveLaunchTargets(const juce::String& preference,
                                               const juce::Array<juce::File>& desktops) {
    juce::Array<juce::File> result;
    if(preference.isNotEmpty()){
        if(juce::File::isAbsolutePath(preference)){
            const juce::File selected(preference);
            if(validLiveExecutable(selected))result.add(selected);
        }
        return result; // stale explicit choice requires a new explicit choice
    }
    for(const auto& desktop:desktops){
        if(!desktop.isDirectory())continue;
        for(const auto& link:desktop.findChildFiles(juce::File::findFiles,false,"*.lnk")){
            // Native target is read without ShellLink::Resolve's ANY_MATCH
            // behavior, which could redirect a broken link to another build.
            const auto native=expandLiveLinkTarget(link.getNativeLinkedTarget());
            if(!juce::File::isAbsolutePath(native))continue;
            const juce::File target(native);
            if(!validLiveExecutable(target))continue;
            bool duplicate=false;
            for(const auto& existing:result)
                if(sameLiveExecutable(existing,target)){duplicate=true;break;}
            if(!duplicate)result.add(target);
        }
    }
    return result;
}
} // namespace ui::live
