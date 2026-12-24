#pragma once

#include <algorithm>
#include <juce_core/juce_core.h>
#include "MidiGroove.h"

namespace ui {

inline midi_groove::Library readMidiGrooveLibrary(const juce::File& file){
    if(!file.exists())return {};
    if(!file.existsAsFile())throw std::runtime_error("MIDI Groove library is not a file");
    if(file.getSize()>static_cast<juce::int64>(midi_groove::maxEncodedBytes))
        throw std::runtime_error("MIDI Groove library is too large");
    juce::MemoryBlock bytes;
    if(!file.loadFileAsData(bytes)||bytes.getSize()==0||bytes.getSize()>midi_groove::maxEncodedBytes)
        throw std::runtime_error("MIDI Groove library could not be read; the file was not changed.");
    bool parsed=false;
    const auto text=std::string_view(static_cast<const char*>(bytes.getData()),bytes.getSize());
    auto library=midi_groove::decodeLibrary(text,&parsed);
    if(!parsed)
        throw std::runtime_error("MIDI Groove library could not be read; the file was not changed.");
    return library;
}

inline std::vector<midi_groove::Groove> readMidiGrooves(const juce::File& file){
    return readMidiGrooveLibrary(file).grooves;
}

inline void writeMidiGrooveLibrary(const juce::File& file,const midi_groove::Library& library){
    const auto encoded=midi_groove::encodeLibrary(library);
    if(file.getParentDirectory().createDirectory().failed())throw std::runtime_error("Could not create the MIDI Groove folder");
    juce::TemporaryFile temporary(file);
    if(!temporary.getFile().replaceWithData(encoded.data(),encoded.size())||
       !temporary.overwriteTargetFileWithTemporary())
        throw std::runtime_error("Could not save the MIDI Groove library");
}

inline void saveMidiGroove(const juce::File& file,const midi_groove::Groove& groove,const std::string& replacedName={}){
    auto library=readMidiGrooveLibrary(file);
    auto& grooves=library.grooves;
    const auto sameName=std::ranges::find_if(grooves,[&](const auto& saved){return saved.name==groove.name;});
    if(replacedName.empty()){
        if(sameName!=grooves.end())throw std::runtime_error("That name is already in use.");
        if(grooves.size()>=midi_groove::maxGrooves)throw std::runtime_error("MIDI Groove library is full");
        grooves.push_back(groove);
    }else{
        const auto previous=std::ranges::find_if(grooves,[&](const auto& saved){return saved.name==replacedName;});
        if(previous==grooves.end())throw std::runtime_error("The original groove no longer exists.");
        if(sameName!=grooves.end()&&sameName!=previous)throw std::runtime_error("That name is already in use.");
        *previous=groove;
    }
    writeMidiGrooveLibrary(file,library);
}

inline void deleteMidiGroove(const juce::File& file,const std::string& named){
    auto library=readMidiGrooveLibrary(file);
    auto& grooves=library.grooves;
    const auto found=std::ranges::find_if(grooves,[&](const auto& saved){return saved.name==named;});
    if(found==grooves.end())throw std::runtime_error("That groove no longer exists.");
    grooves.erase(found);
    writeMidiGrooveLibrary(file,library);
}

} // namespace ui
