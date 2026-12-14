#pragma once
#include "Controls.h"

namespace ui {
inline void layoutMusicalLaneControls(juce::ComboBox& list,juce::Button& add,int height){
    const int top=(height-22)/2;
    list.setBounds(78,top,124,22);
    add.setBounds(208,top,34,22);
}
inline void updateMusicalLaneCaption(juce::ComboBox& list,const juce::String& text){
    if(list.getTextWhenNothingSelected()==text)return;
    list.setTextWhenNothingSelected(text);
    list.setText(text,juce::dontSendNotification);
    list.setTooltip(text+"\nChoose a point from the list");
}
inline void restoreMusicalLaneCaption(juce::ComboBox& list){
    list.setText(list.getTextWhenNothingSelected(),juce::dontSendNotification);
}
}
