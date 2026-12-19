#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include "Controls.h"
#include "MidiGroove.h"

namespace ui {

inline std::vector<midi_groove::Groove> readMidiGrooves(const juce::File& file){
    if(!file.existsAsFile())return {};
    if(file.getSize()>static_cast<juce::int64>(midi_groove::maxEncodedBytes))
        throw std::runtime_error("MIDI Groove library is too large");
    const auto text=file.loadFileAsString().toStdString();
    auto library=midi_groove::decode(text);
    if(library.empty()&&text!=midi_groove::encode({}))
        throw std::runtime_error("MIDI Groove library could not be read; the file was not changed.");
    return library;
}

inline void saveMidiGroove(const juce::File& file,const midi_groove::Groove& groove){
    auto library=readMidiGrooves(file);
    if(std::ranges::any_of(library,[&](const auto& saved){return saved.name==groove.name;}))
        throw std::runtime_error("That name is already in use. Choose a different name.");
    if(library.size()>=midi_groove::maxGrooves)throw std::runtime_error("MIDI Groove library is full");
    library.push_back(groove);
    const auto encoded=midi_groove::encode(library);
    if(file.getParentDirectory().createDirectory().failed())throw std::runtime_error("Could not create the MIDI Groove folder");
    juce::TemporaryFile temporary(file);
    if(!temporary.getFile().replaceWithText(juce::String::fromUTF8(encoded.c_str()))||
       !temporary.overwriteTargetFileWithTemporary())
        throw std::runtime_error("Could not save the MIDI Groove library");
}

class MidiGroovePanel final : public juce::Component {
public:
    using Groove=midi_groove::Groove;
    using Capture=std::function<std::optional<Groove>(std::string,mrs::Tick,std::size_t)>;
    using Apply=std::function<bool(const Groove&,bool,bool)>;
    using Save=std::function<void(const Groove&)>;

    MidiGroovePanel(Theme& theme,std::vector<Groove> grooves,bool selection,Capture captureCallback,Apply apply,Save save)
        :library(std::move(grooves)),hasSelection(selection),
         captureTemplate(std::move(captureCallback)),applyTemplate(std::move(apply)),saveTemplate(std::move(save)){
        setLookAndFeel(&theme);
        setName("MIDI Groove");setComponentID("midi-groove-popup");
        for(auto* c:std::array<juce::Component*,16>{&choose,&capture,&create,&templateBox,&timing,&velocity,&name,&division,&length,&rows,&stepTitle,&stepIndex,&stepTiming,&stepVelocity,&status,&confirm})
            addAndMakeVisible(*c);
        rows.setViewedComponent(&stepBody,false);
        rows.setScrollBarsShown(true,false);
        for(auto* c:{&stepTitle,&stepIndex,&stepTiming,&stepVelocity,&status})configureStudioDialogLabel(*c,StudioDialogText::secondary);
        stepTitle.setText("Leave a field blank to skip that parameter.",juce::dontSendNotification);
        stepIndex.setText("Step",juce::dontSendNotification);
        stepTiming.setText("Timing (ticks)",juce::dontSendNotification);
        stepVelocity.setText("Velocity (1–127)",juce::dontSendNotification);
        name.setTitle("Groove name");name.setTextToShowWhenEmpty("Groove name",juce::Colour(secondaryText));
        templateBox.setTitle("Saved MIDI Groove");templateBox.setTextWhenNothingSelected("Choose a saved groove");
        for(std::size_t i=0;i<library.size();++i)templateBox.addItem(juce::String::fromUTF8(library[i].name.c_str()),static_cast<int>(i)+1);
        if(!library.empty())templateBox.setSelectedId(1,juce::dontSendNotification);
        division.setTitle("Straight groove grid");
        division.setTooltip("Straight note division for each step");
        for(int i=0;i<7;++i)division.addItem("1/"+juce::String(1<<i),i+1);
        division.setSelectedId(5,juce::dontSendNotification);
        length.setTitle("Groove length in steps");length.setTooltip("Length of the repeating groove in grid steps");
        for(int i=1;i<=128;++i)length.addItem(juce::String(i)+" steps",i);
        length.setSelectedId(16,juce::dontSendNotification);
        length.onChange=[this]{syncMode();};
        timing.setToggleState(true,juce::dontSendNotification);velocity.setToggleState(true,juce::dontSendNotification);
        timing.onClick=[this]{syncMode();};velocity.onClick=[this]{syncMode();};
        templateBox.onChange=[this]{syncMode();};
        configureStudioDialogPrimary(confirm);
        choose.onClick=[this]{setMode(Mode::apply);};capture.onClick=[this]{setMode(Mode::capture);};create.onClick=[this]{setMode(Mode::manual);};
        confirm.onClick=[this]{if(perform()&&completed)completed();};
        setMode(Mode::apply);
        setSize(360,352);
    }
    ~MidiGroovePanel() override{rows.setViewedComponent(nullptr,false);setLookAndFeel(nullptr);}
    std::function<void()> completed;
    void paint(juce::Graphics& g) override{
        drawPopupSurface(g,getWidth(),getHeight(),popupFillAlpha,juce::Colour(surface),juce::Colour(menuBorder),
                         studioPopupCornerRadius);
    }
    void resized() override{
        auto body=getLocalBounds().reduced(9);
        auto modes=body.removeFromTop(28);
        const auto third=modes.getWidth()/3;
        choose.setBounds(modes.removeFromLeft(third).reduced(2,0));
        capture.setBounds(modes.removeFromLeft(third).reduced(2,0));
        create.setBounds(modes.reduced(2,0));
        body.removeFromTop(7);
        auto buttonLine=body.removeFromBottom(30);
        confirm.setBounds(buttonLine.removeFromRight(116));status.setBounds(buttonLine.reduced(2,0));
        body.removeFromBottom(6);
        if(mode==Mode::apply){
            templateBox.setBounds(body.removeFromTop(28));
            auto optionRow=body.removeFromTop(32);
            timing.setBounds(optionRow.removeFromLeft(optionRow.getWidth()/2));
            velocity.setBounds(optionRow);
            return;
        }
        name.setBounds(body.removeFromTop(28));body.removeFromTop(4);
        auto shape=body.removeFromTop(28);
        division.setBounds(shape.removeFromLeft(shape.getWidth()/2).reduced(0,1));
        length.setBounds(shape.withTrimmedLeft(4).reduced(0,1));body.removeFromTop(4);
        if(mode==Mode::manual){
            stepTitle.setBounds(body.removeFromTop(24));
            auto header=body.removeFromTop(22);
            const int remaining=header.getWidth()-46;
            stepIndex.setBounds(header.removeFromLeft(46));stepTiming.setBounds(header.removeFromLeft(remaining/2));stepVelocity.setBounds(header);
            rows.setBounds(body);layoutSteps();
        }else stepTitle.setBounds(body.removeFromTop(42));
    }
private:
    friend void midiGrooveUiSmoke();
    enum class Mode{apply,capture,manual};
    struct StepFields {
        juce::Label index;
        juce::TextEditor timing,velocity;
        StepFields(int number){
            configureStudioDialogLabel(index,StudioDialogText::secondary);
            index.setText(juce::String(number),juce::dontSendNotification);
            timing.setTitle("Timing ticks for step "+juce::String(number));
            velocity.setTitle("Velocity for step "+juce::String(number));
            timing.setInputRestrictions(8,"-+0123456789");velocity.setInputRestrictions(3,"0123456789");
        }
    };
    void setMode(Mode next){mode=next;syncMode();resized();}
    void syncMode(){
        const bool applying=mode==Mode::apply,manual=mode==Mode::manual;
        choose.setToggleState(applying,juce::dontSendNotification);
        capture.setToggleState(mode==Mode::capture,juce::dontSendNotification);
        create.setToggleState(manual,juce::dontSendNotification);
        for(auto* c:std::array<juce::Component*,3>{&templateBox,&timing,&velocity})c->setVisible(applying);
        for(auto* c:std::array<juce::Component*,4>{&name,&division,&length,&stepTitle})c->setVisible(!applying);
        for(auto* c:std::array<juce::Component*,4>{&rows,&stepIndex,&stepTiming,&stepVelocity})c->setVisible(manual);
        stepTitle.setText(manual?"Leave a field blank to skip that parameter.":"Capture the timing and velocity of selected notes.",juce::dontSendNotification);
        confirm.setButtonText(applying?"Apply":manual?"Save":"Capture & Save");
        confirm.setEnabled(applying?hasSelection&&templateBox.getSelectedId()>0&&(timing.getToggleState()||velocity.getToggleState()):manual||hasSelection);
        status.setText(!manual&&!hasSelection?"Select notes first.":applying&&library.empty()?"No saved grooves yet.":"",juce::dontSendNotification);
        if(manual)layoutSteps();
    }
    void layoutSteps(){
        const auto count=static_cast<std::size_t>(length.getSelectedId());
        while(steps.size()<count){
            auto fields=std::make_unique<StepFields>(static_cast<int>(steps.size())+1);
            stepBody.addChildComponent(fields->index);
            stepBody.addChildComponent(fields->timing);
            stepBody.addChildComponent(fields->velocity);
            steps.push_back(std::move(fields));
        }
        const int width=std::max(0,rows.getWidth()-rows.getScrollBarThickness());
        stepBody.setSize(width,static_cast<int>(count)*28);
        for(std::size_t i=0;i<steps.size();++i){
            auto& step=*steps[i];const bool visible=i<count;
            step.index.setVisible(visible);step.timing.setVisible(visible);step.velocity.setVisible(visible);
            if(!visible)continue;
            auto cell=juce::Rectangle<int>{0,static_cast<int>(i)*28,width,28}.reduced(0,2);
            step.index.setBounds(cell.removeFromLeft(46));
            step.timing.setBounds(cell.removeFromLeft(cell.getWidth()/2).withTrimmedRight(4));
            step.velocity.setBounds(cell);
        }
    }
    static std::optional<int> number(const juce::TextEditor& editor){
        const auto raw=editor.getText().trim().toStdString();
        if(raw.empty())return std::nullopt;
        int n{};
        const auto* begin=raw.data()+(raw.front()=='+'?1:0);
        const auto* end=raw.data()+raw.size();
        const auto parsed=std::from_chars(begin,end,n);
        if(parsed.ec!=std::errc{}||parsed.ptr!=end)throw std::runtime_error("Enter whole numbers or leave the field blank.");
        return n;
    }
    bool perform(){
        try{
            if(mode==Mode::apply){
                const int index=templateBox.getSelectedId()-1;
                if(index<0||static_cast<std::size_t>(index)>=library.size()||!hasSelection||(!timing.getToggleState()&&!velocity.getToggleState()))return false;
                if(!applyTemplate(library[static_cast<std::size_t>(index)],timing.getToggleState(),velocity.getToggleState()))
                    throw std::runtime_error("No changes to the selected notes.");
                return true;
            }
            const auto title=name.getText().trim().toStdString();
            if(title.empty()||title.size()>midi_groove::maxNameBytes)throw std::runtime_error("Enter a short, non-empty groove name.");
            const int shape=division.getSelectedId(),count=length.getSelectedId();
            if(shape<1||shape>7||count<1||count>128)throw std::runtime_error("Choose a grid and a groove length.");
            const auto grid=static_cast<mrs::Tick>(4*mrs::ppq/(mrs::Tick{1}<<(shape-1)));
            if(mode==Mode::capture){
                auto groove=captureTemplate(title,grid,static_cast<std::size_t>(count));
                if(!groove)throw std::runtime_error("Select notes to capture.");
                saveTemplate(*groove);
                return true;
            }
            Groove groove{title,grid,{}};
            groove.steps.resize(static_cast<std::size_t>(count));
            bool populated=false;
            for(std::size_t i=0;i<groove.steps.size();++i){
                auto& step=groove.steps[i];
                if(const auto value=number(steps[i]->timing)){
                    if(*value < -grid/2||*value > grid/2)throw std::runtime_error("Timing must be within half a grid step.");
                    step.timing=*value;populated=true;
                }
                if(const auto value=number(steps[i]->velocity)){
                    if(*value<1||*value>127)throw std::runtime_error("Velocity must be between 1 and 127.");
                    step.velocity=*value;populated=true;
                }
            }
            if(!populated||!midi_groove::valid(groove))throw std::runtime_error("Enter a valid timing or velocity value.");
            saveTemplate(groove);
            return true;
        }catch(const std::exception& e){const auto message=juce::String::fromUTF8(e.what());status.setText(message,juce::dontSendNotification);status.setTooltip(message);return false;}
    }
    Mode mode{Mode::apply};
    std::vector<Groove> library;
    bool hasSelection{};
    Capture captureTemplate;
    Apply applyTemplate;
    Save saveTemplate;
    juce::TextButton choose{"Saved"},capture{"From selection"},create{"Create manually"},confirm{"Apply"};
    juce::ComboBox templateBox,division,length;
    juce::ToggleButton timing{"Timing"},velocity{"Velocity"};
    juce::TextEditor name;
    juce::Label stepTitle,stepIndex,stepTiming,stepVelocity,status;
    std::vector<std::unique_ptr<StepFields>> steps;
    juce::Component stepBody;
    juce::Viewport rows;
};

}
