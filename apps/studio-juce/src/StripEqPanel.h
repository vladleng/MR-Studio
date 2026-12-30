#pragma once
#include "Desktop.h"
#include "MRControlBinding.h"
#include <mrs/mr_strip.hpp>

namespace ui {
class StripEqPanel final : public juce::Component {
    struct Knob { std::uint32_t id{}; std::unique_ptr<kit::MRKnob> control; std::unique_ptr<kit::MRControlBinding> binding; };
    struct Switch { std::uint32_t id{}; std::unique_ptr<kit::MRButton> control; };
    Desktop& owner;
    std::optional<mrs::Id> track;
    mrs::Id slot;
    juce::ComboBox model;
    juce::Label modelLabel;
    std::vector<Knob> knobs;
    std::vector<Switch> switches;
    mrs::NativeInsert current() const {
        auto effects=owner.chain(track);
        const auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& f){return f.id==slot;});
        if(at==effects.end()||at->kind!=mrs::InsertKind::mr_strip)throw std::runtime_error("MR Strip was removed");
        return *at;
    }
    void change(std::uint32_t id,float value) {
        owner.run([&]{
            auto effects=owner.chain(track);
            const auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& f){return f.id==slot;});
            if(at==effects.end()||at->kind!=mrs::InsertKind::mr_strip)return;
            if(mrs::strip::value(*at,id)==value)return;
            mrs::strip::set(*at,id,value);
            owner.applyChain(track,std::move(effects));sync();
        });
    }
    juce::Rectangle<int> plot() const {return getLocalBounds().reduced(12).withTrimmedTop(42).removeFromTop(176);}
    void place(std::uint32_t id,juce::Rectangle<int> b) {
        for(auto& k:knobs)if(k.id==id){k.control->setBounds(b);return;}
        for(auto& k:switches)if(k.id==id){k.control->setBounds(b);return;}
    }
public:
    StripEqPanel(Desktop& d,std::optional<mrs::Id> t,mrs::Id s):owner(d),track(t),slot(s) {
        setComponentID("mr-strip-eq");setTitle("MR Strip EQ");
        modelLabel.setText("EQ Model",juce::dontSendNotification);
        addAndMakeVisible(modelLabel);addAndMakeVisible(model);model.setComponentID("strip-eq-model");model.setTitle("EQ Model");
        for(const auto& m:mrs::dsp::ConsoleEq::models)model.addItem(juce::String(m.name.data()),int(m.id)+1);
        model.onChange=[this]{const int id=model.getSelectedId();if(id>0)change(0,float(id-1));};
        auto& host=owner.parameterHost();
        for(const auto& p:mrs::strip::parameters){
            if(p.unit==mrs::strip::Unit::model)continue;
            if(p.unit==mrs::strip::Unit::boolean){
                Switch sw;sw.id=p.id;
                const auto buttonLabel=p.id==1?"EQ":p.id==2?"HP":p.id==4?"LP":p.id==14||p.id==29?"Bell / Shelf":"Band";
                sw.control=std::make_unique<kit::MRButton>(buttonLabel);
                sw.control->setComponentID("strip-eq-switch-"+juce::String(int(p.id)));
                sw.control->setTitle(p.name);sw.control->setTooltip(p.name);sw.control->setClickingTogglesState(true);
                auto* b=sw.control.get();b->onClick=[this,id=p.id,b]{change(id,b->getToggleState()?1.f:0.f);};
                addAndMakeVisible(*b);switches.push_back(std::move(sw));continue;
            }
            Knob k;k.id=p.id;
            kit::MRHostParameterKey key{track,slot,{},p.id};
            k.control=std::make_unique<kit::MRKnob>(host.describe(key).control,kit::KnobSize::mini);
            k.control->setComponentID("strip-eq-knob-"+juce::String(int(p.id)));
            k.control->slider.setTooltip(p.name);addAndMakeVisible(*k.control);
            k.binding=std::make_unique<kit::MRControlBinding>(host,key,*k.control);
            knobs.push_back(std::move(k));
        }
        sync();
    }
    ~StripEqPanel() override {cancel(); }
    void cancel(){for(auto& k:knobs)k.control->cancelGesture();}
    void sync(){
        auto fx=current();
        model.setSelectedId(int(mrs::strip::value(fx,0))+1,juce::dontSendNotification);
        for(auto& s:switches){
            const auto v=mrs::strip::value(fx,s.id);
            s.control->setToggleState(v==1,juce::dontSendNotification);
            if(s.id==14||s.id==29)s.control->setButtonText(v==1?"Bell":"Shelf");
        }
        // Parameters stay editable even if the EQ module is bypassed.
        for(auto& k:knobs){
            // Q is meaningful only in bell mode for the outer bands.
            if(k.id==12||k.id==27)k.control->setEnabled(mrs::strip::value(fx,k.id==12?14:29)==1);
            k.binding->sync();
        }
        repaint();
    }
    void resized() override {
        auto area=getLocalBounds().reduced(12);
        auto top=area.removeFromTop(30);modelLabel.setBounds(top.removeFromLeft(100));
        model.setBounds(top.removeFromLeft(150));top.removeFromLeft(10);place(1,top.removeFromLeft(70));
        area.removeFromTop(188);
        const int col=area.getWidth()/6;
        for(int i=0;i<6;++i){
            auto r=i==5?area:area.removeFromLeft(col);r=r.reduced(5,2);
            if(i==0){place(2,r.removeFromTop(26));place(3,r.removeFromTop(102));}
            else if(i==5){place(4,r.removeFromTop(26));place(5,r.removeFromTop(102));}
            else{
                const auto base=std::uint32_t(10+(i-1)*5);
                auto bar=r.removeFromTop(26);
                if(i==1||i==4){place(base+3,bar.removeFromLeft(bar.getWidth()/2).reduced(2,0));place(base+4,bar.reduced(2,0));}
                else place(base+3,bar.reduced(2,0));
                for(unsigned j=0;j<3;++j)place(base+j,r.removeFromTop(102));
            }
        }
    }
    void paint(juce::Graphics& g) override {
        try{
            const auto fx=current();auto state=mrs::strip::read(fx);
            for(auto& k:knobs)if(k.binding->active())(void)state.set(k.id,float(k.control->value()));
            mrs::dsp::ConsoleEq eq;
            if(!eq.prepare(owner.project()->sample_rate,state.effective()))return;
            const auto r=plot().toFloat();
            drawCard(g,r);
            g.setColour(juce::Colour(separatorColour));
            for(int i=1;i<6;++i)g.drawHorizontalLine(int(r.getY()+r.getHeight()*i/6),r.getX(),r.getRight());
            const auto xAt=[&](double hz){return r.getX()+float(std::log(hz/20.)/std::log(1000.)*r.getWidth());};
            for(double hz:{50.,100.,200.,500.,1000.,2000.,5000.,10000.})g.drawVerticalLine(int(xAt(hz)),r.getY(),r.getBottom());
            juce::Path response;
            for(int x=0;x<=int(r.getWidth());++x){
                const double hz=20*std::pow(1000.,x/double(r.getWidth()));
                const double db=fx.bypass?0.:eq.magnitudeDb(hz);
                const float y=r.getCentreY()-float(std::clamp(db,-24.,24.))*r.getHeight()/48.f;
                if(x==0)response.startNewSubPath(r.getX(),y);else response.lineTo(r.getX()+x,y);
            }
            g.setColour(juce::Colours::skyblue);g.strokePath(response,juce::PathStrokeType(2.f));
        }catch(const std::exception&){/* Stale editor may receive a final paint. */}
    }
};
}
