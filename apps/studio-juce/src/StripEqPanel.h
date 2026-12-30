#pragma once
#include "Desktop.h"
#include "MRControlBinding.h"
#include <mrs/mr_strip.hpp>
#include <mrs/strip_spectrum.hpp>

namespace ui {
class StripEqPanel final : public juce::Component, private juce::Timer {
    // Instance-only rotary appearance; MRKnob retains its native interaction and host binding.
    class StripKnobSkin final : public juce::LookAndFeel_V4 {
    public:
        void drawRotarySlider(juce::Graphics& g,int x,int y,int width,int height,float pos,float start,float end,juce::Slider& slider) override {
            const auto id=std::uint32_t(int(slider.getProperties().getWithDefault("stripParameter",0)));
            const bool filter=id<10,gain=!filter&&(id-10)%5==1,frequency=!filter&&(id-10)%5==0;
            const auto colour=juce::Colour(0xffff9a32).withAlpha(slider.isEnabled()?1.f:.35f);
            const auto textColour=juce::Colour(0xffb8b8bd).withAlpha(slider.isEnabled()?1.f:.35f);
            if(!filter&&!gain){
                const auto v=slider.getValue();g.setFont(Theme::detailFont().withHeight(frequency?11.f:10.f));
                const auto value=frequency?(v>=1000?juce::String(v/1000,2)+" kHz":juce::String(int(std::round(v)))+" Hz"):"Q "+juce::String(v,2);
                g.setColour(frequency?colour:juce::Colour(0xff85858b));g.drawText(value,x,y,width,height,juce::Justification::centred);return;
            }
            auto r=juce::Rectangle<float>(float(x),float(y),float(width),float(height)).reduced(filter?3.f:4.f);
            const auto side=juce::jmin(r.getWidth(),r.getHeight());r=r.withSizeKeepingCentre(side,side);
            const auto c=r.getCentre();const auto rad=side*.5f-1.f,angle=start+pos*(end-start);
            juce::Path trackArc;trackArc.addCentredArc(c.x,c.y,rad,rad,0,start,end,true);
            g.setColour(juce::Colour(0xff515156));g.strokePath(trackArc,juce::PathStrokeType(filter?1.4f:1.8f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            juce::Path valueArc;
            if(angle>start+.001f)valueArc.addCentredArc(c.x,c.y,rad,rad,0,start,angle,true);
            g.setColour(colour);g.strokePath(valueArc,juce::PathStrokeType(filter?3.2f:4.f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            const auto name=id==3?"HP":id==5?"LP":id<15?"LF":id<20?"LMF":id<25?"HMF":"HF";
            g.setColour(textColour);g.setFont(Theme::detailFont().withHeight(filter?11.f:9.f));
            if(filter)g.drawText(name,r.toNearestInt(),juce::Justification::centred);
            else {g.drawText(name,int(c.x)-22,int(c.y)-12,44,12,juce::Justification::centred);
                g.setColour(colour);g.setFont(Theme::detailFont().withHeight(12.f));const auto v=slider.getValue();
                g.drawText((v>0?"+":"")+juce::String(v,1),int(c.x)-23,int(c.y),46,13,juce::Justification::centred);}
        }
    };
    StripKnobSkin knobSkin;
    struct Knob { std::uint32_t id{}; std::unique_ptr<kit::MRKnob> control; std::unique_ptr<kit::MRControlBinding> binding; };
    struct Switch { std::uint32_t id{}; std::unique_ptr<kit::MRButton> control; };
    struct GraphDrag { std::uint32_t id{}; mrs::NativeInsert original, preview; juce::Point<float> last; std::uint64_t revision{}, generation{}; };
    Desktop& owner;
    std::optional<mrs::Id> track;
    mrs::Id slot;
    juce::ComboBox model, analyzer;
    juce::Label modelLabel;
    std::vector<Knob> knobs;
    std::vector<Switch> switches;
    std::optional<GraphDrag> drag;
    std::uint32_t selected{15}, hovered{};
    std::shared_ptr<mrs::processing::StripSpectrumTap> tap;
    std::uint64_t spectrumIdentity{};
    mrs::processing::StripSpectrumFrame spectrumFrame;
    mrs::processing::StripSpectrumBins spectrumTarget, spectrumDisplay;
    int spectrumIdle{};
    void clearSpectrum(){spectrumTarget.pre.fill(-120.f);spectrumTarget.post.fill(-120.f);spectrumDisplay=spectrumTarget;spectrumIdle=0;}
    void releaseSpectrum(){if(tap)tap->set_enabled(false);tap.reset();spectrumIdentity=0;clearSpectrum();}
    static constexpr std::array<std::uint32_t,6> points{3,10,15,20,25,5};
    static juce::Colour bandColour(std::uint32_t) {return juce::Colour(0xffff9a32);}
    static juce::String bandName(std::uint32_t id) {return id==3?"HP":id==5?"LP":id<15?"LF":id<20?"LMF":id<25?"HMF":"HF";}
    mrs::NativeInsert current() const {
        auto effects=owner.chain(track);
        const auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& f){return f.id==slot;});
        if(at==effects.end()||at->kind!=mrs::InsertKind::mr_strip)throw std::runtime_error("MR Strip was removed");
        return *at;
    }
    void change(std::uint32_t id,float value) {
        owner.run([&]{
            cancelGraph();
            auto effects=owner.chain(track);
            const auto at=std::find_if(effects.begin(),effects.end(),[&](const auto& f){return f.id==slot;});
            if(at==effects.end()||at->kind!=mrs::InsertKind::mr_strip)return;
            if(mrs::strip::value(*at,id)==value)return;
            mrs::strip::set(*at,id,value);
            owner.applyChain(track,std::move(effects));sync();
        });
    }
    juce::Rectangle<int> graphCard() const {return getLocalBounds().reduced(8).withTrimmedTop(38);}
    juce::Rectangle<int> console() const {auto card=graphCard();const int w=int(card.getWidth()*.74f);return {card.getCentreX()-w/2,card.getBottom()-123,w,98};}
    juce::Rectangle<float> plot() const {return graphCard().withTrimmedTop(32).withTrimmedBottom(137).withTrimmedLeft(42).withTrimmedRight(42).toFloat();}
    float xAt(double hz) const {const auto r=plot();return r.getX()+float(std::log(hz/20.)/std::log(1000.)*r.getWidth());}
    float yAt(double db) const {const auto r=plot();return r.getCentreY()-float(std::clamp(db,-24.,24.))*r.getHeight()/48.f;}
    juce::Point<float> point(const mrs::NativeInsert& fx,std::uint32_t id) const {
        return {xAt(mrs::strip::value(fx,id)),yAt(id<10?0.:mrs::strip::value(fx,id+1))};
    }
    bool enabled(const mrs::NativeInsert& fx,std::uint32_t id) const {
        return mrs::strip::value(fx,id<10?id-1:id+3)==1&&mrs::strip::value(fx,1)==1&&!fx.bypass;
    }
    std::uint32_t hit(juce::Point<float> p) const {
        auto fx=displayed();float distance=14.f;std::uint32_t result{};
        for(auto id:points){const auto d=point(fx,id).getDistanceFrom(p);if(d<distance){distance=d;result=id;}}
        return result;
    }
    mrs::NativeInsert displayed() const {
        if(drag)return drag->preview;
        auto fx=current();
        for(const auto& k:knobs)if(k.binding->active())mrs::strip::set(fx,k.id,float(k.control->value()));
        return fx;
    }
    void place(std::uint32_t id,juce::Rectangle<int> b) {
        for(auto& k:knobs)if(k.id==id){
            auto& control=*k.control;control.setBounds(b);control.label.setVisible(false);
            if(id<10){auto r=control.getLocalBounds();control.field.setVisible(true);control.field.setBounds(r.removeFromBottom(15));
                control.slider.setBounds(r.withSizeKeepingCentre(38,38));}
            else {control.field.setVisible(false);control.slider.setBounds(control.getLocalBounds());}
            return;
        }
        for(auto& k:switches)if(k.id==id){k.control->setBounds(b);return;}
    }
    void updateSpectrum() {
        const auto identity=owner.app.insert_runtime_identity(track);
        if(identity!=spectrumIdentity){releaseSpectrum();spectrumIdentity=identity;if(identity)tap=mrs::processing::find_strip_spectrum(identity,slot);}
        const bool active=analyzer.getSelectedId()!=4&&isShowing();
        if(tap)tap->set_enabled(active);
        if(!active){clearSpectrum();return;}
        if(tap&&tap->latest(spectrumFrame)){spectrumTarget=mrs::processing::analyse_strip_spectrum(spectrumFrame);spectrumIdle=0;}
        else if(++spectrumIdle>8){spectrumTarget.pre.fill(-120.f);spectrumTarget.post.fill(-120.f);}
        const auto smooth=[](auto& values,const auto& target){for(std::size_t i=0;i<values.size();++i){const auto next=target[i];values[i]+= (next-values[i])*(next>values[i]?.70f:.23f);}};
        smooth(spectrumDisplay.pre,spectrumTarget.pre);smooth(spectrumDisplay.post,spectrumTarget.post);
    }
    void drawSpectrum(juce::Graphics& g,juce::Rectangle<float> r) const {
        const auto mode=analyzer.getSelectedId();if(mode==4||!tap)return;
        const auto rate=double(tap->sample_rate());
        const auto y=[&](double v){return r.getY()+float((-std::clamp(v,-90.,0.))/90.)*r.getHeight();};
        const auto trace=[&](const auto& spectrum,juce::Colour c){
            juce::Path curve;float lastX=r.getX();bool started=false;
            for(int i=0;i<=int(r.getWidth());++i){
                const auto hz=20*std::pow(1000.,i/double(r.getWidth()));
                const auto bin=hz*mrs::processing::strip_fft_size/rate;
                if(bin>=double(spectrum.size()-1))break;
                const auto low=static_cast<std::size_t>(bin);const auto frac=bin-low;
                const auto v=std::lerp(double(spectrum[low]),double(spectrum[low+1]),frac);
                const auto x=r.getX()+float(i);lastX=x;
                if(!started){curve.startNewSubPath(x,y(v));started=true;}else curve.lineTo(x,y(v));
            }
            if(!started)return;
            auto fill=curve;fill.lineTo(lastX,r.getBottom());fill.lineTo(r.getX(),r.getBottom());fill.closeSubPath();
            g.setColour(c.withAlpha(.25f));g.fillPath(fill);g.setColour(c.withAlpha(.58f));g.strokePath(curve,juce::PathStrokeType(.8f));
        };
        if(mode==1||mode==2)trace(spectrumDisplay.pre,juce::Colour(0xff77777d));
        if(mode==1||mode==3)trace(spectrumDisplay.post,juce::Colour(0xffb3b3b9));
    }
    bool graphCurrent() const {return drag&&owner.app.services().projects->state().revision==drag->revision&&owner.app.insert_generation()==drag->generation;}
    void cancelGraph() {
        if(!drag)return;
        drag.reset();owner.app.cancel_insert_preview();
        for(auto& k:knobs)k.binding->sync();
        repaint();
    }
    void timerCallback() override {
        try {
            if(drag&&!graphCurrent())cancelGraph();
            if(drag)for(auto& k:knobs)if(!k.binding->active())k.control->setAuthoritativeValue(mrs::strip::value(drag->preview,k.id));
            for(auto& k:knobs)if(k.binding->active()&&k.id>=10)selected=10+((k.id-10)/5)*5;
            updateSpectrum();repaint(graphCard());
        }catch(const std::exception&){/* The editor is about to be retired. */}
    }
public:
    StripEqPanel(Desktop& d,std::optional<mrs::Id> t,mrs::Id s):owner(d),track(t),slot(s) {
        setComponentID("mr-strip-eq");setTitle("MR Strip EQ");setWantsKeyboardFocus(true);
        setDescription("Drag EQ points: frequency and gain; Ctrl fine; wheel Q; Escape cancels");
        modelLabel.setText("EQ Model",juce::dontSendNotification);
        addAndMakeVisible(modelLabel);addAndMakeVisible(model);model.setComponentID("strip-eq-model");model.setTitle("EQ Model");
        for(const auto& m:mrs::dsp::ConsoleEq::models)model.addItem(juce::String(m.name.data()),int(m.id)+1);
        model.onChange=[this]{const int id=model.getSelectedId();if(id>0)change(0,float(id-1));};
        analyzer.setComponentID("strip-eq-analyzer");analyzer.setTitle("Spectrum analyzer");
        analyzer.addItem("Analyzer: Both",1);analyzer.addItem("Analyzer: Pre",2);analyzer.addItem("Analyzer: Post",3);analyzer.addItem("Analyzer: Off",4);
        analyzer.setSelectedId(1,juce::dontSendNotification);addAndMakeVisible(analyzer);
        analyzer.onChange=[this]{clearSpectrum();updateSpectrum();repaint();};clearSpectrum();
        auto& host=owner.parameterHost();
        for(const auto& p:mrs::strip::parameters){
            if(p.unit==mrs::strip::Unit::model)continue;
            if(p.unit==mrs::strip::Unit::boolean){
                Switch sw;sw.id=p.id;
                const auto buttonLabel=p.id==1?"EQ":p.id==2?"HP":p.id==4?"LP":p.id==14||p.id==29?"Bell / Shelf":"On";
                sw.control=std::make_unique<kit::MRButton>(buttonLabel);
                sw.control->setComponentID("strip-eq-switch-"+juce::String(int(p.id)));
                sw.control->setTitle(p.name);sw.control->setTooltip(p.name);sw.control->setClickingTogglesState(true);
                                sw.control->setColour(juce::TextButton::buttonColourId,juce::Colour(0xff252527));
                sw.control->setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xff40301f));
                sw.control->setColour(juce::TextButton::textColourOnId,bandColour(p.id));
                sw.control->setColour(juce::TextButton::textColourOffId,juce::Colour(0xff85858b));
                auto* b=sw.control.get();b->onClick=[this,id=p.id,b]{change(id,b->getToggleState()?1.f:0.f);};
                addAndMakeVisible(*b);switches.push_back(std::move(sw));continue;
            }
            Knob k;k.id=p.id;
            kit::MRHostParameterKey key{track,slot,{},p.id};
            k.control=std::make_unique<kit::MRKnob>(host.describe(key).control,kit::KnobSize::mini);
            k.control->setComponentID("strip-eq-knob-"+juce::String(int(p.id)));
            k.control->label.setText(p.unit==mrs::strip::Unit::hz?"Freq":p.unit==mrs::strip::Unit::db?"Gain":"Q",juce::dontSendNotification);
            k.control->label.setJustificationType(juce::Justification::centred);k.control->label.setFont(Theme::detailFont().withHeight(11.f));k.control->field.setIndents(2,2);k.control->field.setJustification(juce::Justification::centred);k.control->field.setFont(Theme::detailFont().withHeight(11.f));k.control->field.applyFontToAllText(Theme::detailFont().withHeight(11.f));k.control->slider.setLookAndFeel(&knobSkin);k.control->slider.getProperties().set("stripParameter",int(p.id));k.control->field.setColour(juce::TextEditor::textColourId,bandColour(p.id));k.control->field.setColour(juce::TextEditor::backgroundColourId,juce::Colours::transparentBlack);k.control->field.setColour(juce::TextEditor::outlineColourId,juce::Colours::transparentBlack);
            k.control->slider.setColour(juce::Slider::rotarySliderFillColourId,bandColour(p.id));
            k.control->slider.setColour(juce::Slider::thumbColourId,bandColour(p.id));
            k.control->slider.setTooltip(p.name);addAndMakeVisible(*k.control);
            k.binding=std::make_unique<kit::MRControlBinding>(host,key,*k.control);
            knobs.push_back(std::move(k));
        }
        sync();startTimerHz(20);
    }
    ~StripEqPanel() override {stopTimer();releaseSpectrum();cancel();for(auto& k:knobs)k.control->slider.setLookAndFeel(nullptr);}
    void cancel(){try{cancelGraph();}catch(const std::exception&){}for(auto& k:knobs)k.control->cancelGesture();}
    void sync(){
        auto fx=displayed();
        model.setSelectedId(int(mrs::strip::value(fx,0))+1,juce::dontSendNotification);
        for(auto& s:switches){
            const auto v=mrs::strip::value(fx,s.id);
            s.control->setToggleState(v==1,juce::dontSendNotification);
            if(s.id==14||s.id==29)s.control->setButtonText(v==1?"Bell":"Shelf");
            else if(s.id!=1)s.control->setButtonText(v==1?juce::String::charToString(0x25cf):juce::String::charToString(0x25cb));
        }
        for(auto& k:knobs){
            if(k.id==12||k.id==27)k.control->setEnabled(mrs::strip::value(fx,k.id==12?14:29)==1);
            k.binding->sync();
            if(drag&&!k.binding->active())k.control->setAuthoritativeValue(mrs::strip::value(fx,k.id));
        }
        repaint();
    }
    void resized() override {
        auto area=getLocalBounds().reduced(8);
        auto top=area.removeFromTop(30);modelLabel.setBounds(top.removeFromLeft(90));
        model.setBounds(top.removeFromLeft(145));place(1,top.removeFromRight(58));
        top.removeFromRight(8);analyzer.setBounds(top.removeFromRight(145));
        auto row=console().reduced(5,2);
        const auto unit=double(row.getWidth())/5.6;
        for(unsigned i=0;i<6;++i){
            const auto id=points[i];auto col=i==5?row:row.removeFromLeft(int(unit*(i==0?.8:1.)));
            const auto cx=col.getCentreX(),y=col.getY();
            const auto power=id<10?id-1:id+3;
            place(power,{cx-10,y,20,14});
            if(id==10||id==25){place(id+4,{cx+14,y,43,14});}
            if(id<10){place(id,{cx-34,y+19,68,70});}
            else {
                // Larger flat gain arcs, frequency and Q directly draggable as numbers.
                place(id+1,{cx-28,y+12,56,56});
                place(id,{cx-37,y+67,74,15});
                place(id+2,{cx-33,y+82,66,13});
            }
        }
    }
    // Shared by pointer events and the native editor regression.
    bool beginPoint(std::uint32_t id,juce::Point<float> p) {
        if(std::find(points.begin(),points.end(),id)==points.end()||owner.app.export_active())return false;
        cancel();
        auto fx=current();selected=id;
        drag=GraphDrag{id,fx,fx,p,owner.app.services().projects->state().revision,owner.app.insert_generation()};
        repaint();return true;
    }
    void movePoint(juce::Point<float> p,bool fine=false) {
        if(!drag)return;
        if(!graphCurrent()){cancelGraph();return;}
        auto& d=*drag;const auto delta=p-d.last;d.last=p;const auto r=plot();const auto scale=fine?.1:1.;
        if(r.getWidth()<=0||r.getHeight()<=0)return;
        const double hz=mrs::strip::value(d.preview,d.id)*std::pow(1000.,double(delta.x)*scale/r.getWidth());
        mrs::strip::set(d.preview,d.id,float(std::clamp(hz,20.,20000.)));
        if(d.id>=10){const double db=mrs::strip::value(d.preview,d.id+1)-double(delta.y)*scale*48./r.getHeight();mrs::strip::set(d.preview,d.id+1,float(std::clamp(db,-18.,18.)));}
        auto effects=owner.chain(track);
        for(auto& fx:effects)if(fx.id==slot){fx=d.preview;break;}
        owner.app.preview_inserts(track,effects);
        for(auto& k:knobs)if(!k.binding->active())k.control->setAuthoritativeValue(mrs::strip::value(d.preview,k.id));
        repaint();
    }
    void finishPoint() {
        if(!drag)return;
        if(!graphCurrent()){cancelGraph();return;}
        auto d=std::move(*drag);drag.reset();
        if(d.preview==d.original){owner.app.cancel_insert_preview();sync();return;}
        auto effects=owner.chain(track);
        for(auto& fx:effects)if(fx.id==slot){fx=d.preview;break;}
        owner.applyChain(track,std::move(effects));sync();
    }
    void mouseDown(const juce::MouseEvent& e) override {
        if(!e.mods.isLeftButtonDown())return;
        try{const auto id=hit(e.position);if(id){grabKeyboardFocus();beginPoint(id,e.position);}}catch(const std::exception&){cancel();}
    }
    void mouseDrag(const juce::MouseEvent& e) override {try{movePoint(e.position,e.mods.isCtrlDown());}catch(const std::exception&){cancel();}}
    void mouseUp(const juce::MouseEvent&) override {try{finishPoint();}catch(const std::exception&){cancel();}}
    void mouseMove(const juce::MouseEvent& e) override {
        try{const auto id=hit(e.position);if(id!=hovered){hovered=id;setMouseCursor(id?juce::MouseCursor::DraggingHandCursor:juce::MouseCursor::NormalCursor);repaint(graphCard());}}catch(const std::exception&){}
    }
    void mouseExit(const juce::MouseEvent&) override {hovered=0;setMouseCursor(juce::MouseCursor::NormalCursor);repaint(graphCard());}
    void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override {
        try{const auto id=hit(e.position);if(id<10)return;const auto fx=current();
            if((id==10&&mrs::strip::value(fx,14)==0)||(id==25&&mrs::strip::value(fx,29)==0))return;
            selected=id;change(id+2,float(std::clamp(double(mrs::strip::value(fx,id+2))*std::pow(1.2,double(w.deltaY)*4),.25,8.)));
        }catch(const std::exception&){}
    }
    bool keyPressed(const juce::KeyPress& k) override {if(k==juce::KeyPress::escapeKey&&drag){cancel();return true;}return false;}
    void focusLost(FocusChangeType) override {cancel();}
    void paint(juce::Graphics& g) override {
        try{
            const auto fx=displayed();auto state=mrs::strip::read(fx);
            mrs::dsp::ConsoleEq eq;
            const auto rate=owner.project()->sample_rate;
            if(!eq.prepare(rate,state.effective()))return;
            const auto r=plot();
            if(r.getWidth()<=0||r.getHeight()<=0)return;
            g.setColour(juce::Colour(0xff19191b));g.fillRoundedRectangle(graphCard().toFloat(),5.f);
            g.setColour(juce::Colour(secondaryText));g.setFont(Theme::detailFont());
            g.drawText("FREQUENCY RESPONSE",graphCard().withHeight(27).reduced(12,0),juce::Justification::centredLeft);
            g.drawText("Drag: Freq / Gain   |   Wheel: Q   |   Ctrl: fine",graphCard().withHeight(27).reduced(12,0),juce::Justification::centredRight);
            for(int db:{-24,-18,-12,-6,0,6,12,18,24}){
                const auto y=yAt(db);g.setColour(juce::Colour(db==0?0xff56606a:separatorColour));g.drawHorizontalLine(int(y),r.getX(),r.getRight());
                g.setColour(juce::Colour(secondaryText));g.setFont(11.f);
                g.drawText((db>0?"+":"")+juce::String(db),int(r.getX())-34,int(y)-8,29,16,juce::Justification::centredRight);
            }
            for(double hz:{20.,50.,100.,200.,500.,1000.,2000.,5000.,10000.,20000.}){
                const auto x=xAt(hz);g.setColour(juce::Colour(separatorColour));g.drawVerticalLine(int(x),r.getY(),float(graphCard().getBottom()-18));
                g.setColour(juce::Colour(secondaryText));g.setFont(11.f);
                g.drawText(hz>=1000?juce::String(int(hz/1000))+"k":juce::String(int(hz)),int(x)-17,graphCard().getBottom()-16,34,14,juce::Justification::centred);
            }
            if(analyzer.getSelectedId()!=4){
                g.setFont(10.f);g.setColour(juce::Colour(0xff77777d));g.drawText("dBFS",int(r.getRight())+2,int(r.getY())-17,36,14,juce::Justification::centredRight);
                for(int db:{0,-15,-30,-45,-60,-75,-90})g.drawText(juce::String(db),int(r.getRight())+2,int(r.getY()-double(db)/90.*r.getHeight())-7,33,14,juce::Justification::centredRight);
                drawSpectrum(g,r);
            }
            auto response=[&](const mrs::dsp::ConsoleEq& filter,bool bypass){
                juce::Path path;
                for(int x=0;x<=int(r.getWidth());++x){
                    const double hz=20*std::pow(1000.,x/double(r.getWidth()));
                    const auto y=yAt(bypass?0.:filter.magnitudeDb(hz));
                    if(x==0)path.startNewSubPath(r.getX(),y);else path.lineTo(r.getX()+x,y);
                }return path;
            };
            for(unsigned i=0;i<4;++i){
                const auto id=std::uint32_t(10+i*5);if(!enabled(fx,id)||id!=selected)continue;
                auto cfg=state.effective();cfg.hpOn=cfg.lpOn=false;
                for(unsigned j=0;j<4;++j)cfg.bands[j].enabled=i==j;
                mrs::dsp::ConsoleEq isolated;if(!isolated.prepare(rate,cfg))continue;
                auto curve=response(isolated,false);auto fill=curve;
                fill.lineTo(r.getRight(),yAt(0));fill.lineTo(r.getX(),yAt(0));fill.closeSubPath();
                const auto c=bandColour(id);g.setColour(c.withAlpha(id==selected?.25f:.14f));g.fillPath(fill);
                g.setColour(c.withAlpha(id==selected?.95f:.55f));g.strokePath(curve,juce::PathStrokeType(1.f));
            }
            g.setColour(juce::Colour(fx.bypass||!state.enabled?0xff69717a:0xffff9a32));g.strokePath(response(eq,fx.bypass),juce::PathStrokeType(2.f));
            for(auto id:points){
                const auto p=point(fx,id);const bool active=enabled(fx,id),highlighted=id==selected||id==hovered;
                const auto c=active?bandColour(id):juce::Colour(0xff69717a);const float rad=highlighted?6.5f:5.f;
                if(highlighted){g.setColour(c.withAlpha(.22f));g.fillEllipse(p.x-10,p.y-10,20,20);}
                g.setColour(juce::Colour(0xff22262b));g.fillEllipse(p.x-rad,p.y-rad,2*rad,2*rad);
                g.setColour(c);g.drawEllipse(p.x-rad,p.y-rad,2*rad,2*rad,highlighted?2.f:1.5f);
                if(highlighted){g.setFont(11.f);const auto value=bandName(id)+"  "+juce::String(int(mrs::strip::value(fx,id)))+" Hz"+(id>=10?"  "+juce::String(mrs::strip::value(fx,id+1),1)+" dB":juce::String{});
                    auto labelRect=juce::Rectangle<int>(int(p.x)-66,int(p.y)-27,132,19).constrainedWithin(graphCard().reduced(6));g.setColour(juce::Colour(0xff24282d));g.fillRoundedRectangle(labelRect.toFloat(),4.f);g.setColour(c);g.drawText(value,labelRect,juce::Justification::centred);}
            }
            const auto consoleBounds=console().toFloat();
            g.setColour(juce::Colour(0xff202023).withAlpha(.62f));g.fillRoundedRectangle(consoleBounds,5.f);
            g.setColour(juce::Colour(0xff323236).withAlpha(.75f));g.drawRoundedRectangle(consoleBounds.reduced(.5f),5.f,1.f);
        }catch(const std::exception&){/* Stale editor may receive a final paint. */}
    }
};
}
