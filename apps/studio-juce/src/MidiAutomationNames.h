#pragma once
#include <mrs/midi_automation.hpp>
#include <juce_core/juce_core.h>
namespace ui::midi_automation {
    inline juce::String laneName(mrs::MidiAutomationKey key){
        juce::String name;
        if(key.type==2){
            switch(key.number){
            case 0:name="Bank Select";break;case 1:name="Modulation";break;case 2:name="Breath";break;case 4:name="Foot";break;
            case 5:name="Portamento Time";break;case 6:name="Data Entry";break;case 7:name="Volume";break;case 8:name="Balance";break;
            case 10:name="Pan";break;case 11:name="Expression";break;case 12:name="Effect 1";break;case 13:name="Effect 2";break;
            case 32:name="Bank Select LSB";break;case 64:name="Sustain";break;case 65:name="Portamento";break;case 66:name="Sostenuto";break;
            case 67:name="Soft Pedal";break;case 68:name="Legato";break;case 69:name="Hold 2";break;case 70:name="Sound Variation";break;
            case 71:name="Resonance";break;case 72:name="Release";break;case 73:name="Attack";break;case 74:name="Brightness";break;
            case 75:name="Decay";break;case 76:name="Vibrato Rate";break;case 77:name="Vibrato Depth";break;case 78:name="Vibrato Delay";break;
            case 91:name="Reverb";break;case 92:name="Tremolo";break;case 93:name="Chorus";break;case 94:name="Celeste";break;case 95:name="Phaser";break;
            default:name="CC "+juce::String(key.number);break;
            }
        }else if(key.type==3)name="Program Change";
        else if(key.type==4)name="Channel Aftertouch";
        else if(key.type==5)name="Pitch Bend";
        else if(key.type==6)name="Poly Aftertouch "+juce::String(key.number);
        else name="Controller";
        return name;
    }
    inline juce::String numberedName(int cc,juce::String name){
        if(cc<0||cc>127)return name;
        const auto prefix="CC"+juce::String(cc);
        if(name=="CC "+juce::String(cc)||name==prefix)return prefix;
        if(name.startsWithIgnoreCase(prefix+" "))return name;
        return prefix+juce::String::fromUTF8(" \xe2\x80\x94 ")+name;
    }
    inline juce::String menuLabel(mrs::MidiAutomationKey key){
        return numberedName(key.type==2?key.number:-1,laneName(key))+" / Ch "+juce::String(key.channel+1);
    }
    inline juce::String laneLabel(mrs::MidiAutomationKey key){return laneName(key)+" / Ch "+juce::String(key.channel+1);}
    inline juce::String laneTooltip(mrs::MidiAutomationKey key){return laneLabel(key)+(key.type==2?" (CC "+juce::String(key.number)+")":juce::String{});}
}
