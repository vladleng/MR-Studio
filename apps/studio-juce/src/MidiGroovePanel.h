#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include "Controls.h"
#include "MidiGroove.h"
#include "MidiGrooveTimingDrag.h"

namespace ui {

inline std::vector<midi_groove::Groove> readMidiGrooves(const juce::File& file){
    if(!file.existsAsFile())return {};
    if(file.getSize()>static_cast<juce::int64>(midi_groove::maxEncodedBytes))
        throw std::runtime_error("MIDI Groove library is too large");
    const auto text=file.loadFileAsString().toStdString();
    bool parsed=false;
    auto library=midi_groove::decode(text,&parsed);
    if(!parsed)
        throw std::runtime_error("MIDI Groove library could not be read; the file was not changed.");
    return library;
}

inline void writeMidiGrooves(const juce::File& file,const std::vector<midi_groove::Groove>& library){
    const auto encoded=midi_groove::encode(library);
    if(file.getParentDirectory().createDirectory().failed())throw std::runtime_error("Could not create the MIDI Groove folder");
    juce::TemporaryFile temporary(file);
    if(!temporary.getFile().replaceWithText(juce::String::fromUTF8(encoded.c_str()))||
       !temporary.overwriteTargetFileWithTemporary())
        throw std::runtime_error("Could not save the MIDI Groove library");
}

inline void saveMidiGroove(const juce::File& file,const midi_groove::Groove& groove,const std::string& replacedName={}){
    auto library=readMidiGrooves(file);
    const auto sameName=std::ranges::find_if(library,[&](const auto& saved){return saved.name==groove.name;});
    if(replacedName.empty()){
        if(sameName!=library.end())throw std::runtime_error("That name is already in use.");
        if(library.size()>=midi_groove::maxGrooves)throw std::runtime_error("MIDI Groove library is full");
        library.push_back(groove);
    }else{
        const auto previous=std::ranges::find_if(library,[&](const auto& saved){return saved.name==replacedName;});
        if(previous==library.end())throw std::runtime_error("The original groove no longer exists.");
        if(sameName!=library.end()&&sameName!=previous)throw std::runtime_error("That name is already in use.");
        *previous=groove;
    }
    writeMidiGrooves(file,library);
}

inline void deleteMidiGroove(const juce::File& file,const std::string& named){
    auto library=readMidiGrooves(file);
    const auto found=std::ranges::find_if(library,[&](const auto& saved){return saved.name==named;});
    if(found==library.end())throw std::runtime_error("That groove no longer exists.");
    library.erase(found);
    writeMidiGrooves(file,library);
}

class MidiGroovePanel final : public juce::Component {
public:
    using Groove=midi_groove::Groove;
    using Capture=std::function<std::optional<Groove>(std::string,mrs::Tick,std::size_t)>;
    using Apply=std::function<bool(const Groove&,bool,bool,bool)>;
    using Save=std::function<void(const Groove&,const std::string&)>;

    MidiGroovePanel(Theme& theme,std::vector<Groove> grooves,bool selection,Capture captureCallback,Apply apply,Save save)
        :library(std::move(grooves)),hasSelection(selection),
         captureTemplate(std::move(captureCallback)),applyTemplate(std::move(apply)),saveTemplate(std::move(save)){
        setLookAndFeel(&theme);
        setName("MIDI Groove");setComponentID("midi-groove-popup");
        for(auto* c:std::array<juce::Component*,16>{&choose,&capture,&create,&edit,&removeSaved,&cancelRemove,&templateBox,&timing,&velocity,&endNote,
                                                  &name,&division,&length,&rows,&stepTitle,&confirm})
            addAndMakeVisible(*c);
        addAndMakeVisible(status);
        for(auto* c:std::array<juce::Component*,5>{&previousGroove,&nextGroove,&previewInfo,&previewLegend,&previewView})
            addAndMakeVisible(*c);
        previousGroove.setTitle("Previous saved groove");previousGroove.setTooltip("Previous saved groove");
        nextGroove.setTitle("Next saved groove");nextGroove.setTooltip("Next saved groove");
        previousGroove.setComponentID("midi-groove-previous");nextGroove.setComponentID("midi-groove-next");
        previousGroove.onClick=[this]{browseSaved(-1);};
        nextGroove.onClick=[this]{browseSaved(1);};
        preview.setComponentID("midi-groove-preview");preview.setName("Read-only groove preview");
        previewView.setViewedComponent(&preview,false);
        previewView.setScrollBarsShown(false,true);
        preview.browse=[this](int direction){browseSaved(direction);};
        preview.scroll=[this](float amount){
            previewView.setViewPosition(previewView.getViewPositionX()+juce::roundToInt(-amount*120.f),0);
        };
        configureStudioDialogLabel(previewInfo,StudioDialogText::body);
        configureStudioDialogLabel(previewLegend,StudioDialogText::secondary);
        previewLegend.setText("Grid: straight positions   |   Dots: Timing (ticks)   |   Bars: Velocity",juce::dontSendNotification);
        rows.setViewedComponent(&grid,false);
        rows.setScrollBarsShown(false,true);
        grid.setComponentID("midi-groove-step-grid");
        for(auto* c:{&stepTitle,&status})configureStudioDialogLabel(*c,StudioDialogText::secondary);
        name.setTitle("Groove name");name.setTextToShowWhenEmpty("Groove name",juce::Colour(secondaryText));
        templateBox.setTitle("Saved MIDI Groove");templateBox.setTextWhenNothingSelected("Choose a saved groove");
        rebuildTemplateBox(0);
        division.setTitle("Straight groove grid");division.setTooltip("Straight note division for each step");
        for(int i=0;i<7;++i)division.addItem("1/"+juce::String(1<<i),i+1);
        division.setSelectedId(5,juce::dontSendNotification);
        length.setTitle("Groove length in steps");length.setTooltip("Length of the repeating groove in grid steps");
        for(int i=1;i<=128;++i)length.addItem(juce::String(i)+" steps",i);
        length.setSelectedId(16,juce::dontSendNotification);
        length.onChange=[this]{syncMode();};division.onChange=[this]{syncMode();};
        timing.setToggleState(true,juce::dontSendNotification);velocity.setToggleState(true,juce::dontSendNotification);
        const auto updateFlags=[this]{syncMode();notifyApplyChoice();};
        timing.onClick=updateFlags;velocity.onClick=updateFlags;endNote.onClick=updateFlags;
        templateBox.onChange=[this]{clearDeletePrompt();syncMode();notifyApplyChoice();};
        configureStudioDialogPrimary(confirm);
        choose.onClick=[this]{setMode(Mode::apply);};
        capture.onClick=[this]{replacedName.clear();name.clear();setMode(Mode::capture);};
        create.onClick=[this]{
            replacedName.clear();draftMeter.reset();name.clear();grid.steps.clear();
            division.setSelectedId(5,juce::dontSendNotification);length.setSelectedId(16,juce::dontSendNotification);
            setMode(Mode::manual);rows.setViewPosition(0,0);
        };
        edit.onClick=[this]{loadDraft();};
        removeSaved.onClick=[this]{confirmDelete();};
        cancelRemove.onClick=[this]{clearDeletePrompt();syncMode();};
        confirm.onClick=[this]{if(perform()&&completed)completed();};
        setMode(Mode::apply);
        setSize(536,360);
    }
    ~MidiGroovePanel() override{rows.setViewedComponent(nullptr,false);previewView.setViewedComponent(nullptr,false);setLookAndFeel(nullptr);}
    std::function<void()> completed;
    std::function<void(const std::string&)> templateRemoved;
    std::function<void(const std::string&,int)> applyChoiceChanged;
    void restoreApplyChoice(const std::string& named,int parameters){
        const auto found=std::ranges::find(library,named,&Groove::name);
        if(found==library.end()){templateBox.setSelectedId(0,juce::dontSendNotification);syncMode();return;}
        templateBox.setSelectedId(static_cast<int>(std::distance(library.begin(),found))+1,juce::dontSendNotification);
        timing.setToggleState((parameters&1)!=0,juce::dontSendNotification);
        velocity.setToggleState((parameters&2)!=0,juce::dontSendNotification);
        endNote.setToggleState((parameters&4)!=0,juce::dontSendNotification);
        syncMode();
    }
    void setRemoveTemplate(std::function<void(const std::string&)> operation){
        removeTemplate=std::move(operation);
        syncMode();
    }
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
            auto saved=body.removeFromTop(28);
            removeSaved.setBounds(saved.removeFromRight(68));
            saved.removeFromRight(4);
            auto& alternate=pendingDelete?cancelRemove:edit;
            alternate.setBounds(saved.removeFromRight(64));
            saved.removeFromRight(4);
            nextGroove.setBounds(saved.removeFromRight(28));saved.removeFromRight(3);
            previousGroove.setBounds(saved.removeFromRight(28));saved.removeFromRight(3);
            templateBox.setBounds(saved);
            layoutFlags(body.removeFromTop(32));
            previewInfo.setBounds(body.removeFromTop(24));
            previewLegend.setBounds(body.removeFromTop(20));
            previewView.setBounds(body);
            resizePreview();
            return;
        }
        name.setBounds(body.removeFromTop(28));body.removeFromTop(4);
        auto shape=body.removeFromTop(28);
        division.setBounds(shape.removeFromLeft(shape.getWidth()/2).reduced(0,1));
        length.setBounds(shape.withTrimmedLeft(4).reduced(0,1));body.removeFromTop(4);
        if(mode==Mode::manual){
            stepTitle.setBounds(body.removeFromTop(40));
            rows.setBounds(body);
        }else{
            layoutFlags(body.removeFromTop(32));
            stepTitle.setBounds(body.removeFromTop(42));
        }
    }
private:
    friend void midiGrooveUiSmoke();
    enum class Mode{apply,capture,manual};
    // Non-editable visualization: render positions and optional attributes from
    // the saved template itself. A horizontal scrollbar keeps dense/long cycles
    // legible without dropping empty slots or changing the MIDI selection.
    class GroovePreview final : public juce::Component {
    public:
        std::function<void(int)> browse;
        std::function<void(float)> scroll;
        void show(const Groove* saved){groove=saved;repaint();}
        int contentWidth(int available)const{
            return groove?juce::jmax(available,static_cast<int>(groove->steps.size())*24+2):available;
        }
        void mouseWheelMove(const juce::MouseEvent& event,const juce::MouseWheelDetails& wheel) override{
            if(wheel.isInertial)return;
            if(event.mods.isShiftDown()||std::abs(wheel.deltaX)>std::abs(wheel.deltaY)){
                if(scroll)scroll(std::abs(wheel.deltaX)>std::abs(wheel.deltaY)?wheel.deltaX:wheel.deltaY);
            }else if(wheel.deltaY!=0&&browse)browse(wheel.deltaY<0?1:-1);
        }
        void paint(juce::Graphics& g) override{
            const auto ink=juce::Colour(secondaryText);
            const auto previewAccent=juce::Colour(ConceptSkin::selection);
            g.fillAll(juce::Colour(surface).darker(.12f));
            g.setFont(Theme::detailFont());
            if(!groove){
                g.setColour(ink);g.drawText("Choose a groove to preview its pattern.",getLocalBounds(),juce::Justification::centred);return;
            }
            const auto total=groove->steps.size();
            if(total==0)return;
            const auto cellWidth=static_cast<float>(getWidth()-2)/static_cast<float>(total);
            const float bottom=static_cast<float>(getHeight())-4.f;
            const float noteY=37.f, velocityY=91.f;
            if(bottom<=velocityY)return;
            const auto visible=g.getClipBounds();
            // The complete cycle, including all empty slots, remains in order.
            // A duration can extend beyond its own slot; iterate all starts for
            // intersection with the visible viewport.
            for(std::size_t i=0;i<total;++i){
                const auto nominal=1.f+(static_cast<float>(i)+.5f)*cellWidth;
                const auto xpos=nominal-cellWidth*.5f;
                const auto& step=groove->steps[i];
                const auto shifted=nominal+static_cast<float>(static_cast<double>(step.timing.value_or(0))/static_cast<double>(groove->grid))*cellWidth;
                const auto noteLength=step.duration?static_cast<float>(static_cast<double>(*step.duration)/static_cast<double>(groove->grid))*cellWidth:0.f;
                const auto pixelEnd=juce::jmin(static_cast<float>(getWidth())-1.f,shifted+noteLength);
                if(nominal+cellWidth<static_cast<float>(visible.getX())&&pixelEnd<static_cast<float>(visible.getX()))continue;
                if(xpos-cellWidth>static_cast<float>(visible.getRight()))break;
                const auto quarter=(static_cast<mrs::Tick>(i)*groove->grid)%mrs::ppq==0;
                g.setColour(ink.withAlpha(quarter?.39f:.17f));
                g.drawVerticalLine(juce::roundToInt(nominal),18.f,bottom);
                g.setColour(ink.withAlpha(.82f));
                g.drawText(juce::String(static_cast<int>(i)+1),juce::roundToInt(xpos),0,juce::roundToInt(cellWidth),16,juce::Justification::centred);
                if(step.timing||step.duration||step.velocity){
                    if(step.duration){
                        g.setColour(previewAccent.withAlpha(step.timing?.68f:.32f));
                        g.fillRect(shifted,noteY+10.f,juce::jmax(1.f,pixelEnd-shifted),6.f);
                    }
                    if(step.timing){
                        g.setColour(ink.withAlpha(.70f));
                        g.drawHorizontalLine(juce::roundToInt(noteY),juce::jmin(nominal,shifted),juce::jmax(nominal,shifted));
                        g.setColour(previewAccent);g.fillEllipse(shifted-3.f,noteY-3.f,6.f,6.f);
                        if(cellWidth>=28.f){
                            const auto offset=(*step.timing>0?juce::String("+"):juce::String{})+juce::String(static_cast<juce::int64>(*step.timing));
                            g.setColour(ink);
                            g.drawText(offset,juce::roundToInt(xpos),50,juce::roundToInt(cellWidth),16,juce::Justification::centred);
                        }
                    }else{
                        g.setColour(previewAccent.withAlpha(.65f));g.drawEllipse(nominal-3.f,noteY-3.f,6.f,6.f,1.f);
                    }
                    if(step.velocity){
                        const auto barHeight=1.f+static_cast<float>(*step.velocity-1)/126.f*(bottom-velocityY-1.f);
                        const auto barWidth=juce::jmin(12.f,cellWidth*.4f);
                        g.setColour(previewAccent.withAlpha(.78f));
                        g.fillRect(nominal-barWidth*.5f,bottom-barHeight,barWidth,barHeight);
                        if(cellWidth>=28.f){
                            g.setColour(ink);
                            g.drawText(juce::String(*step.velocity),juce::roundToInt(xpos),juce::roundToInt(velocityY)-15,juce::roundToInt(cellWidth),15,juce::Justification::centred);
                        }
                    }else{
                        g.setColour(ink.withAlpha(.65f));g.drawHorizontalLine(juce::roundToInt(bottom)-1,nominal-4.f,nominal+4.f);
                    }
                }
            }
            g.setColour(ink.withAlpha(.24f));g.drawHorizontalLine(67,0.f,static_cast<float>(getWidth()));
            g.drawHorizontalLine(juce::roundToInt(bottom),0.f,static_cast<float>(getWidth()));
        }
    private:
        const Groove* groove{};
    };
    void resizePreview(){
        const auto width=previewView.getWidth();
        if(width<=0||previewView.getHeight()<=0)return;
        const auto fullWidth=preview.contentWidth(width);
        preview.setSize(fullWidth,juce::jmax(1,previewView.getHeight()-(fullWidth>width?previewView.getScrollBarThickness():0)));
    }
    void syncPreview(){
        const int chosen=selectedTemplate();
        const auto* saved=chosen>=0?&library[static_cast<std::size_t>(chosen)]:nullptr;
        // A change of attributes does not need to reset the horizontal view.
        if(previewChoice!=chosen){
            previewChoice=chosen;previewView.setViewPosition(0,0);
        }
        preview.show(saved);
        if(saved){
            const auto cycleTicks=saved->grid*static_cast<mrs::Tick>(saved->steps.size());
            juce::String divisionLabel=juce::String(static_cast<juce::int64>(saved->grid))+" ticks";
            for(int i=1;i<=7;++i)if(divisionFor(i)==saved->grid){divisionLabel="1/"+juce::String(1<<(i-1));break;}
            const auto meter=saved->sourceMeter?juce::String(saved->sourceMeter->numerator)+"/"+juce::String(saved->sourceMeter->denominator):juce::String("unknown");
            previewInfo.setText(juce::String(chosen+1)+"/"+juce::String(static_cast<int>(library.size()))+
                "  |  "+juce::String(static_cast<int>(saved->steps.size()))+" steps  |  "+
                juce::String(static_cast<double>(cycleTicks)/static_cast<double>(mrs::ppq),3)+" quarter beats  |  Grid "+divisionLabel+
                "  |  Source meter "+meter,juce::dontSendNotification);
        }else previewInfo.setText("No groove selected",juce::dontSendNotification);
        resizePreview();
    }
    void browseSaved(int direction){
        if(mode!=Mode::apply||pendingDelete||deletePosted||library.empty())return;
        const int chosen=selectedTemplate();
        const int last=static_cast<int>(library.size())-1;
        const int next=chosen<0?(direction>0?0:last):std::clamp(chosen+direction,0,last);
        if(next!=chosen)templateBox.setSelectedId(next+1,juce::sendNotificationSync);
    }
    class GrooveGrid final : public juce::Component {
    public:
        static constexpr int slotWidth=40, notesTop=24,notesBottom=59,velocityTop=78,velocityBottom=139;
        std::vector<midi_groove::Step> steps;
        void configure(mrs::Tick divisionTicks,std::size_t stepsInView){
            const auto priorTicks=ticks;
            if(divisionTicks!=priorTicks){
                for(auto& step:steps){
                    if(step.timing)step.timing=std::clamp(scaleTicks(*step.timing,divisionTicks,priorTicks),-divisionTicks/2,divisionTicks/2);
                    if(step.duration)step.duration=std::clamp(scaleTicks(*step.duration,divisionTicks,priorTicks),mrs::Tick{1},midi_groove::maxDuration);
                }
            }
            ticks=divisionTicks;count=stepsInView;
            if(steps.size()<count)steps.resize(count);
            setSize(static_cast<int>(count)*slotWidth+slotWidth,velocityBottom+5);
            repaint();
        }
        void load(const Groove& groove){
            steps=groove.steps;ticks=groove.grid;configure(groove.grid,groove.steps.size());
        }
        void paint(juce::Graphics& g) override{
            g.fillAll(juce::Colour(surface).darker(.12f));
            const auto grooveAccent=juce::Colour(ConceptSkin::selection);
            const auto subtle=juce::Colour(secondaryText);
            g.setColour(subtle);g.setFont(Theme::detailFont());
            g.drawText("Velocity",3,velocityTop-18,62,18,juce::Justification::centredLeft);
            for(std::size_t i=0;i<count;++i){
                const int slot=static_cast<int>(i)*slotWidth;
                const int mark=slot+slotWidth/2;
                g.setColour(subtle.withAlpha(.2f));
                g.drawVerticalLine(mark,static_cast<float>(notesTop),static_cast<float>(notesBottom));
                g.drawVerticalLine(mark,static_cast<float>(velocityTop),static_cast<float>(velocityBottom));
                g.setColour(subtle.withAlpha(.58f));
                g.drawText(juce::String(static_cast<int>(i)+1),slot,0,slotWidth,13,juce::Justification::centred);
                const auto& step=steps[i];
                if(step.timing||step.duration||step.velocity){
                    const auto block=noteBounds(i);
                    if(step.timing)g.setColour(grooveAccent.withAlpha(.86f));
                    else g.setColour(grooveAccent.withAlpha(.32f));
                    g.fillRoundedRectangle(block,3.f);
                    g.setColour(grooveAccent.withAlpha(step.timing?.95f:.48f));
                    g.drawRoundedRectangle(block,3.f,1.f);
                    g.setColour(step.duration?juce::Colours::white.withAlpha(.8f):subtle.withAlpha(.5f));
                    g.drawVerticalLine(static_cast<int>(block.getRight()-3.f),block.getY()+3.f,block.getBottom()-3.f);
                }
                if(step.velocity){
                    const auto barHeight=1.f+static_cast<float>(*step.velocity-1)/126.f*static_cast<float>(velocityBottom-velocityTop-1);
                    g.setColour(grooveAccent.withAlpha(.74f));g.fillRect(static_cast<float>(mark)-5.f,static_cast<float>(velocityBottom)-barHeight,10.f,barHeight);
                }else if(step.timing||step.duration){
                    g.setColour(subtle.withAlpha(.6f));
                    g.drawHorizontalLine(velocityBottom-1,static_cast<float>(mark)-4.f,static_cast<float>(mark)+4.f);
                }
            }
            g.setColour(subtle.withAlpha(.3f));
            g.drawHorizontalLine(notesBottom,0.f,static_cast<float>(getWidth()));
            g.drawHorizontalLine(velocityBottom,0.f,static_cast<float>(getWidth()));
        }
        void mouseDown(const juce::MouseEvent& e) override{
            if(count==0)return;
            dragging=Drag::none;
            const auto position=e.position;
            const bool noteLane=position.y>=notesTop&&position.y<notesBottom;
            const bool velocityLane=position.y>=velocityTop&&position.y<=velocityBottom;
            if(!noteLane&&!velocityLane)return;
            auto at=static_cast<std::size_t>(std::clamp(static_cast<int>(position.x)/slotWidth,0,static_cast<int>(count)-1));
            bool handle=false;
            if(noteLane){
                // Hit any visible right handle first; a long note can cross later slots.
                for(std::size_t i=count;i>0;--i){
                    const auto index=i-1;
                    const auto& step=steps[index];
                    if(!step.timing&&!step.duration&&!step.velocity)continue;
                    const auto area=noteBounds(index);
                    if(area.contains(position)&&area.getRight()-position.x<=7.f){at=index;handle=true;break;}
                    if(area.contains(position)&&!noteBounds(at).contains(position))at=index;
                }
            }
            if(e.mods.isPopupMenu()){openStepMenu(at);return;}
            if(!e.mods.isLeftButtonDown())return;
            active=at;anchorX=position.x;
            auto& step=steps[active];
            if(velocityLane){
                dragging=Drag::velocity;setVelocity(position.y);
            }else if(handle){
                dragging=Drag::duration;
                initial=static_cast<mrs::Tick>(std::llround(static_cast<double>(noteBounds(active).getWidth())*static_cast<double>(ticks)/slotWidth));

            }else{
                dragging=Drag::timing;
                timingDrag.begin(step.timing.value_or(0),position.x,e.mods.isShiftDown());
                if(!step.timing&&!step.duration&&!step.velocity)step.timing=0;
            }
            repaint();
        }
        void mouseDrag(const juce::MouseEvent& e) override{
            if(active>=count||dragging==Drag::none)return;
            auto& step=steps[active];
            if(dragging==Drag::velocity)setVelocity(e.position.y);
            else if(dragging==Drag::timing)
                step.timing=timingDrag.move(e.position.x,e.mods.isShiftDown(),ticks,slotWidth);
            else{
                const auto delta=static_cast<mrs::Tick>(std::llround(static_cast<double>(e.position.x-anchorX)*static_cast<double>(ticks)/slotWidth));
                step.duration=std::clamp(initial+delta,mrs::Tick{1},midi_groove::maxDuration);
            }
            repaint();
        }
        void mouseUp(const juce::MouseEvent&) override{dragging=Drag::none;}
    private:
        enum class Drag{none,timing,duration,velocity};
        static mrs::Tick scaleTicks(mrs::Tick value,mrs::Tick newTicks,mrs::Tick oldTicks){
            return static_cast<mrs::Tick>(std::llround(static_cast<double>(value)*static_cast<double>(newTicks)/static_cast<double>(oldTicks)));
        }
        juce::Rectangle<float> noteBounds(std::size_t index)const{
            const auto& step=steps[index];
            const auto toPixel=[this](mrs::Tick value){return static_cast<float>(static_cast<double>(value)/static_cast<double>(ticks)*slotWidth);};
            const auto start=static_cast<float>(index)*slotWidth+slotWidth*.5f+toPixel(step.timing.value_or(0));
            const auto span=(std::max)(8.f,toPixel(step.duration.value_or((std::max)(mrs::Tick{1},ticks/2))));
            return {start,static_cast<float>(notesTop+5),(std::min)(span,(std::max)(8.f,static_cast<float>(getWidth())-start-2.f)),static_cast<float>(notesBottom-notesTop-10)};
        }
        void setVelocity(float atY){
            const auto strength=std::clamp((static_cast<float>(velocityBottom)-atY)/static_cast<float>(velocityBottom-velocityTop),0.f,1.f);
            steps[active].velocity=1+static_cast<int>(std::round(strength*126.f));
        }
        void openStepMenu(std::size_t index){
            const auto& step=steps[index];
            juce::PopupMenu menu;
            menu.addItem(1,"Clear Timing",step.timing.has_value());
            menu.addItem(2,"Clear End Note",step.duration.has_value());
            menu.addItem(3,"Clear Velocity",step.velocity.has_value());
            menu.addSeparator();
            menu.addItem(4,"Remove step",step.timing||step.duration||step.velocity);
            const juce::Component::SafePointer<GrooveGrid> safe(this);
            const auto mouse=juce::Desktop::getMousePosition();
            menu.showMenuAsync(studioPopupOptions(nullptr,mouse),
                [safe,index](int action){
                    if(!safe||index>=safe->count||action==0)return;
                    auto& target=safe->steps[index];
                    switch(action){case 1:target.timing.reset();break;case 2:target.duration.reset();break;
                        case 3:target.velocity.reset();break;case 4:target={};break;default:return;}
                    safe->repaint();
                });
        }
        mrs::Tick ticks{mrs::ppq/4},initial{};
        std::size_t count{},active{};
        float anchorX{};
        midi_groove::TimingDrag timingDrag;
        Drag dragging{Drag::none};
    };
    void layoutFlags(juce::Rectangle<int> options){
        const auto third=options.getWidth()/3;
        timing.setBounds(options.removeFromLeft(third));velocity.setBounds(options.removeFromLeft(third));endNote.setBounds(options);
    }
    bool anyFlag()const{return timing.getToggleState()||velocity.getToggleState()||endNote.getToggleState();}
    static mrs::Tick divisionFor(int choice){return static_cast<mrs::Tick>(4*mrs::ppq/(mrs::Tick{1}<<(choice-1)));}
    int selectedTemplate()const{
        const int chosen=templateBox.getSelectedId()-1;
        return chosen>=0&&static_cast<std::size_t>(chosen)<library.size()?chosen:-1;
    }
    void notifyApplyChoice(){
        const int chosen=selectedTemplate();
        if(mode!=Mode::apply||chosen<0||!applyChoiceChanged)return;
        const int parameters=(timing.getToggleState()?1:0)|(velocity.getToggleState()?2:0)|(endNote.getToggleState()?4:0);
        applyChoiceChanged(library[static_cast<std::size_t>(chosen)].name,parameters);
    }
    void rebuildTemplateBox(std::size_t priorIndex){
        templateBox.clear(juce::dontSendNotification);
        for(std::size_t i=0;i<library.size();++i)
            templateBox.addItem(juce::String::fromUTF8(library[i].name.c_str()),static_cast<int>(i)+1);
        if(!library.empty())templateBox.setSelectedId(static_cast<int>((std::min)(priorIndex,library.size()-1))+1,juce::dontSendNotification);
    }
    void clearDeletePrompt(){
        pendingDelete.reset();
        status.setTooltip({});
    }
    void confirmDelete(){
        const int chosen=selectedTemplate();
        if(chosen<0||!removeTemplate||deletePosted)return;
        if(!pendingDelete){
            pendingDelete=library[static_cast<std::size_t>(chosen)].name;
            syncMode();
            return;
        }
        const auto named=*pendingDelete;
        const juce::Component::SafePointer<MidiGroovePanel> safe(this);
        deletePosted=true;
        syncMode();
        if(!juce::MessageManager::callAsync([safe,named]{
            if(!safe)return;
            safe->deletePosted=false;
            safe->clearDeletePrompt();
            safe->syncMode();
            safe->deleteSaved(named);
        })){
            deletePosted=false;
            syncMode();
        }
    }
    void deleteSaved(std::string named){
        if(!removeTemplate)return;
        const auto found=std::ranges::find_if(library,[&](const auto& saved){return saved.name==named;});
        if(found==library.end())return;
        const auto removedIndex=static_cast<std::size_t>(std::distance(library.begin(),found));
        const int prior=selectedTemplate();
        auto nextIndex=prior<0?removedIndex:static_cast<std::size_t>(prior);
        if(nextIndex>removedIndex)--nextIndex;
        try{removeTemplate(named);}
        catch(const std::exception& e){const auto message=juce::String::fromUTF8(e.what());status.setText(message,juce::dontSendNotification);status.setTooltip(message);return;}
        preview.show(nullptr);previewChoice=-1;
        library.erase(found);
        rebuildTemplateBox(nextIndex);
        if(prior>=0&&static_cast<std::size_t>(prior)==removedIndex)templateBox.setSelectedId(0,juce::dontSendNotification);
        syncMode();
        status.setText(library.empty()?"No saved grooves yet.":"Groove deleted.",juce::dontSendNotification);
        status.setTooltip({});
        if(templateRemoved)templateRemoved(named);
    }
    void loadDraft(){
        const int chosen=selectedTemplate();if(chosen<0)return;
        const auto& saved=library[static_cast<std::size_t>(chosen)];
        int choice=1;while(choice<=7&&divisionFor(choice)!=saved.grid)++choice;
        if(choice>7||saved.steps.size()>128){
            status.setText("This groove uses an unsupported editor grid or length.",juce::dontSendNotification);return;
        }
        replacedName=saved.name;
        draftMeter=saved.sourceMeter;
        name.setText(juce::String::fromUTF8(saved.name.c_str()));
        grid.load(saved);
        division.setSelectedId(choice,juce::dontSendNotification);
        length.setSelectedId(static_cast<int>(saved.steps.size()),juce::dontSendNotification);
        setMode(Mode::manual);rows.setViewPosition(0,0);
    }
    void setMode(Mode next){
        if(next!=mode){
            clearDeletePrompt();
            if(mode!=Mode::manual){
                auto& priorFlags=mode==Mode::apply?applyFlags:captureFlags;
                priorFlags={timing.getToggleState(),velocity.getToggleState(),endNote.getToggleState()};
            }
            if(next!=Mode::manual){
                const auto& nextFlags=next==Mode::apply?applyFlags:captureFlags;
                timing.setToggleState(nextFlags[0],juce::dontSendNotification);
                velocity.setToggleState(nextFlags[1],juce::dontSendNotification);
                endNote.setToggleState(nextFlags[2],juce::dontSendNotification);
            }
        }
        mode=next;syncMode();resized();
    }
    void syncMode(){
        const bool applying=mode==Mode::apply,manual=mode==Mode::manual;
        choose.setToggleState(applying,juce::dontSendNotification);
        capture.setToggleState(mode==Mode::capture,juce::dontSendNotification);
        create.setToggleState(manual&&replacedName.empty(),juce::dontSendNotification);
        const bool confirming=applying&&pendingDelete.has_value();
        templateBox.setVisible(applying);templateBox.setEnabled(!confirming);
        for(auto* c:std::array<juce::Component*,5>{&previousGroove,&nextGroove,&previewInfo,&previewLegend,&previewView})c->setVisible(applying);
        const int previewIndex=selectedTemplate();
        previousGroove.setEnabled(!confirming&&!library.empty()&&previewIndex!=0);
        nextGroove.setEnabled(!confirming&&!library.empty()&&previewIndex<static_cast<int>(library.size())-1);
        if(applying)syncPreview();
        else preview.show(nullptr);
        edit.setVisible(applying&&!confirming);edit.setEnabled(selectedTemplate()>=0);
        removeSaved.setVisible(applying);removeSaved.setEnabled(!deletePosted&&selectedTemplate()>=0&&static_cast<bool>(removeTemplate));
        removeSaved.setButtonText(confirming?"Confirm":"Delete");
        cancelRemove.setVisible(confirming);cancelRemove.setEnabled(!deletePosted);
        for(auto* option:{&timing,&velocity,&endNote}){option->setVisible(!manual);option->setEnabled(!confirming);}
        for(auto* c:std::array<juce::Component*,4>{&name,&division,&length,&stepTitle})c->setVisible(!applying);
        rows.setVisible(manual);
        stepTitle.setText(manual?"Drag notes to move; Shift-drag for fine Timing. Drag the right edge for End Note, bars for Velocity. Right-click for step options.":"Capture the checked attributes from selected notes.",juce::dontSendNotification);
        confirm.setButtonText(applying?"Apply":manual?(replacedName.empty()?"Save":"Save changes"):"Capture & Save");
        confirm.setEnabled(applying?!confirming&&hasSelection&&selectedTemplate()>=0&&anyFlag():manual||(hasSelection&&anyFlag()));
        if(confirming){
            const auto question="Delete \"" + juce::String::fromUTF8(pendingDelete->c_str()) + "\" from the library?";
            status.setText(question,juce::dontSendNotification);status.setTooltip(question);
        }else status.setText(!manual&&!hasSelection?"Select notes first.":applying&&library.empty()?"No saved grooves yet.":"",juce::dontSendNotification);
        if(applying)resized();
        if(manual&&division.getSelectedId()>0&&length.getSelectedId()>0)
            grid.configure(divisionFor(division.getSelectedId()),static_cast<std::size_t>(length.getSelectedId()));
    }
    bool perform(){
        try{
            if(mode==Mode::apply){
                const int index=selectedTemplate();
                if(index<0||pendingDelete||!hasSelection||!anyFlag())return false;
                if(!applyTemplate(library[static_cast<std::size_t>(index)],timing.getToggleState(),velocity.getToggleState(),endNote.getToggleState()))
                    throw std::runtime_error("No changes to the selected notes.");
                return true;
            }
            const auto title=name.getText().trim().toStdString();
            if(title.empty()||title.size()>midi_groove::maxNameBytes)throw std::runtime_error("Enter a short, non-empty groove name.");
            const int shape=division.getSelectedId(),count=length.getSelectedId();
            if(shape<1||shape>7||count<1||count>128)throw std::runtime_error("Choose a grid and a groove length.");
            const auto divisionTicks=divisionFor(shape);
            if(mode==Mode::capture){
                if(!anyFlag())return false;
                auto groove=captureTemplate(title,divisionTicks,static_cast<std::size_t>(count));
                if(!groove)throw std::runtime_error("Select notes to capture.");
                for(auto& step:groove->steps){
                    if(!timing.getToggleState())step.timing.reset();
                    if(!velocity.getToggleState())step.velocity.reset();
                    if(!endNote.getToggleState())step.duration.reset();
                }
                saveTemplate(*groove,{});
                return true;
            }
            Groove groove{title,divisionTicks,grid.steps,draftMeter};
            groove.steps.resize(static_cast<std::size_t>(count));
            if(!std::ranges::any_of(groove.steps,[](const auto& step){return step.timing||step.velocity||step.duration;})||
               !midi_groove::valid(groove))throw std::runtime_error("Enter at least one valid groove step.");
            saveTemplate(groove,replacedName);
            return true;
        }catch(const std::exception& e){const auto message=juce::String::fromUTF8(e.what());status.setText(message,juce::dontSendNotification);status.setTooltip(message);return false;}
    }
    Mode mode{Mode::apply};
    std::vector<Groove> library;
    bool hasSelection{};
    std::array<bool,3> applyFlags{true,true,false},captureFlags{true,true,false};
    Capture captureTemplate;
    Apply applyTemplate;
    Save saveTemplate;
    std::function<void(const std::string&)> removeTemplate;
    std::optional<std::string> pendingDelete;
    bool deletePosted{};
    std::string replacedName;
    std::optional<midi_groove::Meter> draftMeter;
    int previewChoice{-1};
    juce::TextButton previousGroove{"<"},nextGroove{">"};
    juce::Label previewInfo,previewLegend;
    GroovePreview preview;
    juce::Viewport previewView;
    juce::TextButton choose{"Saved"},capture{"From selection"},create{"Create manually"},edit{"Edit"},removeSaved{"Delete"},cancelRemove{"Cancel"},confirm{"Apply"};
    juce::ComboBox templateBox,division,length;
    juce::ToggleButton timing{"Timing"},velocity{"Velocity"},endNote{"End Note"};
    juce::TextEditor name;
    juce::Label stepTitle,status;
    GrooveGrid grid;
    juce::Viewport rows;
};

}
