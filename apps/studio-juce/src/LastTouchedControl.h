#pragma once
#include "Desktop.h"

namespace ui {
class LastTouchedControl final : public juce::Component, private juce::Timer {
public:
    using Track = std::function<std::optional<mrs::Id>()>;
    LastTouchedControl(Desktop& d,Track provider,std::optional<mrs::Id> slot={})
        :owner(d),track(std::move(provider)),filter(std::move(slot)) {
        addAndMakeVisible(icon);addAndMakeVisible(name);
        icon.setComponentID("last-touched-add-automation");
        icon.getProperties().set("mrHostIcon","automation");
        icon.getProperties().set("mrSmallToolbarIcon",true);
        icon.setTitle("Add automation for last touched parameter");
        icon.setTooltip("Add or reveal automation for the last touched parameter");
        icon.setEnabled(false);
        name.setComponentID("last-touched-parameter");name.setText("Last touched",juce::dontSendNotification);
        name.setFont(Theme::channelFont());name.setJustificationType(juce::Justification::centredLeft);
        icon.onClick=[this]{sync();if(selected&&onAdd)owner.run([&]{onAdd(*selected,steps);});};
        startTimerHz(8);
    }
    void resized() override {
        auto r=getLocalBounds();icon.setBounds(r.removeFromLeft(std::min(28,r.getWidth())));
        name.setBounds(r.reduced(3,0));
    }
    std::function<void(mrs::AutomationKey,std::uint32_t)> onAdd;
    void sync(){
        if(owner.standaloneLive){clear();return;}
        const auto current=track();const auto store=owner.app.services().projects;
        if(current!=lastTrack||store!=identity.lock()){
            clear();lastTrack=current;identity=store;
        }
        if(!current){clear();return;}
        const auto latest=owner.app.last_touched(*current);
        if(latest&&latest->kind==mrs::TrackAutomationTarget::plugin&&(!filter||latest->instance==*filter)&&latest!=selected){
            const auto infos=owner.app.plugin_parameters(*current,latest->instance);
            const auto at=std::ranges::find(infos,latest->parameter,&mrs::processing::ParameterInfo::id);
            if(at==infos.end()||at->hidden||!at->automatable||at->maximum<=at->minimum){clear();return;}
            selected=latest;steps=at->steps;
            const auto caption=juce::String::fromUTF8(at->name.c_str());
            name.setText(caption,juce::dontSendNotification);name.setTooltip(caption);
            icon.setEnabled(true);
        }else if(!filter&&(!latest||latest->kind!=mrs::TrackAutomationTarget::plugin))clear();
        if(selected){
            const auto p=owner.project();const auto t=std::ranges::find(p->tracks,*current,&mrs::Track::id);
            if(t==p->tracks.end()||std::ranges::find(t->inserts,selected->instance,&mrs::NativeInsert::id)==t->inserts.end())clear();
        }
    }
private:
    void clear(){selected.reset();steps=0;icon.setEnabled(false);name.setText("Last touched",juce::dontSendNotification);name.setTooltip({});}
    void timerCallback() override {if(isShowing())try{sync();}catch(...){clear();}}
    Desktop& owner;Track track;std::optional<mrs::Id> filter,lastTrack;
    std::weak_ptr<mrs::IProjectStore> identity;
    std::optional<mrs::AutomationKey> selected;std::uint32_t steps{};
    juce::TextButton icon;juce::Label name;
};
}
