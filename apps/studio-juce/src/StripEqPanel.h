#pragma once
#include "Desktop.h"
#include "MRControlBinding.h"
#include <mrs/mr_strip.hpp>

namespace ui {
class StripEqPanel final : public juce::Component, private juce::Timer {
    // Instance-only rotary appearance; MRKnob retains its native interaction and host binding.
    class StripKnobSkin final : public juce::LookAndFeel_V4 {
    public:
        void drawRotarySlider(juce::Graphics& g,int x,int y,int width,int height,float pos,float start,float end,juce::Slider& slider) override {
            auto r=juce::Rectangle<float>(float(x),float(y),float(width),float(height)).reduced(3.f);
            const auto side=juce::jmin(r.getWidth(),r.getHeight());r=r.withSizeKeepingCentre(side,side);
            const auto c=r.getCentre();const auto rad=side*.5f-1.f;
            const auto a=start+pos*(end-start);
            const auto colour=slider.findColour(juce::Slider::rotarySliderFillColourId).withAlpha(slider.isEnabled()?1.f:.32f);
            juce::Path trackArc;trackArc.addCentredArc(c.x,c.y,rad,rad,0,start,end,true);
            g.setColour(juce::Colour(0xff17191c));g.strokePath(trackArc,juce::PathStrokeType(3.2f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            juce::Path valueArc;
            const auto zero=slider.getMinimum()<0&&slider.getMaximum()>0?start+.5f*(end-start):start;
            if(std::abs(a-zero)>.005f)valueArc.addCentredArc(c.x,c.y,rad,rad,0,juce::jmin(a,zero),juce::jmax(a,zero),true);
            g.setColour(colour);g.strokePath(valueArc,juce::PathStrokeType(2.5f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            const auto body=r.reduced(6.f);
            g.setColour(juce::Colour(0xff17191c));g.fillEllipse(body.translated(0,1.3f));
            g.setGradientFill(juce::ColourGradient(juce::Colour(0xff50555b),body.getX(),body.getY(),juce::Colour(0xff25282d),body.getRight(),body.getBottom(),false));g.fillEllipse(body);
            g.setColour(juce::Colour(0xff777d83).withAlpha(.55f));g.drawEllipse(body,.7f);
            g.setColour(colour);g.drawLine(c.x+std::sin(a)*(rad*.37f),c.y-std::cos(a)*(rad*.37f),c.x+std::sin(a)*(rad*.72f),c.y-std::cos(a)*(rad*.72f),2.2f);
        }
    };
    StripKnobSkin knobSkin;
    struct Knob { std::uint32_t id{}; std::unique_ptr<kit::MRKnob> control; std::unique_ptr<kit::MRControlBinding> binding; };
    struct Switch { std::uint32_t id{}; std::unique_ptr<kit::MRButton> control; };
    struct GraphDrag { std::uint32_t id{}; mrs::NativeInsert original, preview; juce::Point<float> last; std::uint64_t revision{}, generation{}; };
    Desktop& owner;
    std::optional<mrs::Id> track;
    mrs::Id slot;
    juce::ComboBox model;
    juce::Label modelLabel;
    std::vector<Knob> knobs;
    std::vector<Switch> switches;
    std::optional<GraphDrag> drag;
    std::uint32_t selected{15}, hovered{};
    std::array<juce::Rectangle<int>,5> cards{};
    static constexpr std::array<std::uint32_t,6> points{3,10,15,20,25,5};
    static constexpr std::array<juce::uint32,4> bandColors{0xff80a7bd,0xffb6a16e,0xff8ab29b,0xffb69bbd};
    static juce::Colour bandColour(std::uint32_t id) {return juce::Colour(id<10?0xffa4adb7:bandColors[(id-10)/5]);}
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
    juce::Rectangle<int> graphCard() const {return getLocalBounds().reduced(12).withTrimmedTop(38).removeFromTop(juce::jmax(130,getHeight()-225));}
    juce::Rectangle<float> plot() const {return graphCard().withTrimmedTop(29).withTrimmedBottom(24).withTrimmedLeft(42).withTrimmedRight(17).toFloat();}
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
        for(auto& k:knobs)if(k.id==id){k.control->setBounds(b);auto inner=k.control->getLocalBounds().reduced(2);k.control->label.setBounds(inner.removeFromTop(19));k.control->field.setBounds(inner.removeFromBottom(25));k.control->slider.setBounds(inner.withSizeKeepingCentre(48,48));return;}
        for(auto& k:switches)if(k.id==id){k.control->setBounds(b);return;}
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
            repaint(graphCard());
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
        auto& host=owner.parameterHost();
        for(const auto& p:mrs::strip::parameters){
            if(p.unit==mrs::strip::Unit::model)continue;
            if(p.unit==mrs::strip::Unit::boolean){
                Switch sw;sw.id=p.id;
                const auto buttonLabel=p.id==1?"EQ":p.id==2?"HP":p.id==4?"LP":p.id==14||p.id==29?"Bell / Shelf":"On";
                sw.control=std::make_unique<kit::MRButton>(buttonLabel);
                sw.control->setComponentID("strip-eq-switch-"+juce::String(int(p.id)));
                sw.control->setTitle(p.name);sw.control->setTooltip(p.name);sw.control->setClickingTogglesState(true);
                if(p.id>=10)sw.control->setColour(juce::TextButton::buttonOnColourId,bandColour(p.id).withAlpha(.35f));
                auto* b=sw.control.get();b->onClick=[this,id=p.id,b]{change(id,b->getToggleState()?1.f:0.f);};
                addAndMakeVisible(*b);switches.push_back(std::move(sw));continue;
            }
            Knob k;k.id=p.id;
            kit::MRHostParameterKey key{track,slot,{},p.id};
            k.control=std::make_unique<kit::MRKnob>(host.describe(key).control,kit::KnobSize::mini);
            k.control->setComponentID("strip-eq-knob-"+juce::String(int(p.id)));
            k.control->label.setText(p.unit==mrs::strip::Unit::hz?"Freq":p.unit==mrs::strip::Unit::db?"Gain":"Q",juce::dontSendNotification);
            k.control->label.setJustificationType(juce::Justification::centred);k.control->label.setFont(Theme::detailFont().withHeight(11.f));k.control->field.setIndents(2,2);k.control->field.setJustification(juce::Justification::centred);k.control->field.setFont(Theme::detailFont().withHeight(11.f));k.control->field.applyFontToAllText(Theme::detailFont().withHeight(11.f));k.control->slider.setLookAndFeel(&knobSkin);
            k.control->slider.setColour(juce::Slider::rotarySliderFillColourId,bandColour(p.id));
            k.control->slider.setColour(juce::Slider::thumbColourId,bandColour(p.id));
            k.control->slider.setTooltip(p.name);addAndMakeVisible(*k.control);
            k.binding=std::make_unique<kit::MRControlBinding>(host,key,*k.control);
            knobs.push_back(std::move(k));
        }
        sync();startTimerHz(20);
    }
    ~StripEqPanel() override {stopTimer();cancel();for(auto& k:knobs)k.control->slider.setLookAndFeel(nullptr);}
    void cancel(){try{cancelGraph();}catch(const std::exception&){}for(auto& k:knobs)k.control->cancelGesture();}
    void sync(){
        auto fx=displayed();
        model.setSelectedId(int(mrs::strip::value(fx,0))+1,juce::dontSendNotification);
        for(auto& s:switches){
            const auto v=mrs::strip::value(fx,s.id);
            s.control->setToggleState(v==1,juce::dontSendNotification);
            if(s.id==14||s.id==29)s.control->setButtonText(v==1?"Bell":"Shelf");
            else if(s.id>=10)s.control->setButtonText(v==1?"On":"Off");
        }
        for(auto& k:knobs){
            if(k.id==12||k.id==27)k.control->setEnabled(mrs::strip::value(fx,k.id==12?14:29)==1);
            k.binding->sync();
            if(drag&&!k.binding->active())k.control->setAuthoritativeValue(mrs::strip::value(fx,k.id));
        }
        repaint();
    }
    void resized() override {
        auto area=getLocalBounds().reduced(12);
        auto top=area.removeFromTop(30);modelLabel.setBounds(top.removeFromLeft(90));
        model.setBounds(top.removeFromLeft(150));top.removeFromLeft(8);place(1,top.removeFromRight(70));
        area.setY(graphCard().getBottom()+8);area.setBottom(getHeight()-12);
        const int filterWidth=144, col=(area.getWidth()-filterWidth)/4;
        cards[0]=area.removeFromLeft(filterWidth).reduced(2,0);
        auto filters=cards[0].reduced(5,6);
        filters.removeFromTop(16);
        auto hp=filters.removeFromLeft(filters.getWidth()/2);
        place(2,hp.removeFromTop(23).reduced(3,0));place(3,hp.removeFromTop(108));
        place(4,filters.removeFromTop(23).reduced(3,0));place(5,filters.removeFromTop(108));
        for(unsigned i=0;i<4;++i){
            auto& box=cards[i+1];box=(i==3?area:area.removeFromLeft(col)).reduced(2,0);
            auto r=box.reduced(5,6);const auto base=std::uint32_t(10+i*5);
            auto bar=r.removeFromTop(23);bar.removeFromLeft(34);
            place(base+3,bar.removeFromRight(42).reduced(2,0));
            if(i==0||i==3)place(base+4,bar.removeFromRight(57).reduced(2,0));
            r.removeFromTop(4);
            const int w=r.getWidth()/3;
            for(unsigned j=0;j<3;++j)place(base+j,(j==2?r:r.removeFromLeft(w)).removeFromTop(108));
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
            drawCard(g,graphCard().toFloat(),juce::Colour(0xff14171a));
            g.setColour(juce::Colour(secondaryText));g.setFont(Theme::detailFont());
            g.drawText("FREQUENCY RESPONSE",graphCard().withHeight(27).reduced(12,0),juce::Justification::centredLeft);
            g.drawText("Drag: Freq / Gain   |   Wheel: Q   |   Ctrl: fine",graphCard().withHeight(27).reduced(12,0),juce::Justification::centredRight);
            for(int db:{-24,-18,-12,-6,0,6,12,18,24}){
                const auto y=yAt(db);g.setColour(juce::Colour(db==0?0xff56606a:separatorColour));g.drawHorizontalLine(int(y),r.getX(),r.getRight());
                g.setColour(juce::Colour(secondaryText));g.setFont(11.f);
                g.drawText((db>0?"+":"")+juce::String(db),int(r.getX())-34,int(y)-8,29,16,juce::Justification::centredRight);
            }
            for(double hz:{20.,50.,100.,200.,500.,1000.,2000.,5000.,10000.,20000.}){
                const auto x=xAt(hz);g.setColour(juce::Colour(separatorColour));g.drawVerticalLine(int(x),r.getY(),r.getBottom());
                g.setColour(juce::Colour(secondaryText));g.setFont(11.f);
                g.drawText(hz>=1000?juce::String(int(hz/1000))+"k":juce::String(int(hz)),int(x)-17,int(r.getBottom())+3,34,14,juce::Justification::centred);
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
                const auto id=std::uint32_t(10+i*5);if(!enabled(fx,id))continue;
                auto cfg=state.effective();cfg.hpOn=cfg.lpOn=false;
                for(unsigned j=0;j<4;++j)cfg.bands[j].enabled=i==j;
                mrs::dsp::ConsoleEq isolated;if(!isolated.prepare(rate,cfg))continue;
                auto curve=response(isolated,false);auto fill=curve;
                fill.lineTo(r.getRight(),yAt(0));fill.lineTo(r.getX(),yAt(0));fill.closeSubPath();
                const auto c=bandColour(id);g.setColour(c.withAlpha(id==selected?.25f:.14f));g.fillPath(fill);
                g.setColour(c.withAlpha(id==selected?.95f:.55f));g.strokePath(curve,juce::PathStrokeType(1.f));
            }
            g.setColour(juce::Colour(fx.bypass||!state.enabled?0xff69717a:0xffe6edf2));g.strokePath(response(eq,fx.bypass),juce::PathStrokeType(2.f));
            for(auto id:points){
                const auto p=point(fx,id);const bool active=enabled(fx,id),highlighted=id==selected||id==hovered;
                const auto c=active?bandColour(id):juce::Colour(0xff69717a);const float rad=highlighted?6.5f:5.f;
                if(highlighted){g.setColour(c.withAlpha(.22f));g.fillEllipse(p.x-10,p.y-10,20,20);}
                g.setColour(juce::Colour(0xff22262b));g.fillEllipse(p.x-rad,p.y-rad,2*rad,2*rad);
                g.setColour(c);g.drawEllipse(p.x-rad,p.y-rad,2*rad,2*rad,highlighted?2.f:1.5f);
                if(highlighted){g.setFont(11.f);const auto value=bandName(id)+"  "+juce::String(int(mrs::strip::value(fx,id)))+" Hz"+(id>=10?"  "+juce::String(mrs::strip::value(fx,id+1),1)+" dB":juce::String{});
                    auto labelRect=juce::Rectangle<int>(int(p.x)-66,int(p.y)-27,132,19).constrainedWithin(graphCard().reduced(6));g.setColour(juce::Colour(0xff24282d));g.fillRoundedRectangle(labelRect.toFloat(),4.f);g.setColour(c);g.drawText(value,labelRect,juce::Justification::centred);}
            }
            for(unsigned i=0;i<cards.size();++i){
                const auto box=cards[i].toFloat();drawCard(g,box,juce::Colour(0xff292d32));
                const auto c=i?bandColour(std::uint32_t(10+(i-1)*5)):juce::Colour(0xffa4adb7);
                g.setColour(c.withAlpha(.8f));g.fillRoundedRectangle(box.withHeight(2).reduced(2,0),1.f);
                g.setFont(Theme::detailFont().boldened());
                g.setColour(c);g.drawText(i?bandName(std::uint32_t(10+(i-1)*5)):"FILTERS",cards[i].withHeight(26).reduced(8,0),juce::Justification::centredLeft);
            }
        }catch(const std::exception&){/* Stale editor may receive a final paint. */}
    }
};
}
