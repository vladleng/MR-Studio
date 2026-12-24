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

class MidiGroovePanel final : public juce::Component, private juce::ListBoxModel {
public:
    using Groove=midi_groove::Groove;
    using Capture=std::function<std::optional<Groove>(std::string,mrs::Tick,std::size_t)>;
    using Apply=std::function<bool(const Groove&,bool,bool,bool)>;
    using Save=std::function<void(const Groove&,const std::string&)>;

    MidiGroovePanel(Theme& theme,std::vector<Groove> grooves,bool selection,Capture captureCallback,Apply apply,Save save,bool drumMode=false)
        :library(std::move(grooves)),hasSelection(selection),drums(drumMode),
         captureTemplate(std::move(captureCallback)),applyTemplate(std::move(apply)),saveTemplate(std::move(save)){
        setLookAndFeel(&theme);
        setName("MIDI Groove");setComponentID("midi-groove-popup");
        for(auto* c:std::array<juce::Component*,16>{&choose,&capture,&create,&edit,&removeSaved,&cancelRemove,&browser,&timing,&velocity,&endNote,
                                                  &name,&division,&length,&rows,&stepTitle,&confirm})
            addAndMakeVisible(*c);
        addAndMakeVisible(status);
        browser.setComponentID("midi-groove-browser");
        browser.setName("Saved MIDI Grooves");
        browser.setRowHeight(browserRowHeight);
        browser.setColour(juce::ListBox::backgroundColourId,juce::Colour(surface).darker(.12f));
        browser.setModel(this);
        browser.setMultipleSelectionEnabled(false);
        rows.setViewedComponent(&grid,false);
        grid.setDrumMode(drums);
        rows.setScrollBarsShown(false,true);
        grid.setComponentID("midi-groove-step-grid");
        for(auto* c:{&stepTitle,&status})configureStudioDialogLabel(*c,StudioDialogText::secondary);
        name.setTitle("Groove name");name.setTextToShowWhenEmpty("Groove name",juce::Colour(secondaryText));
        rebuildBrowser(0);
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
    ~MidiGroovePanel() override{rows.setViewedComponent(nullptr,false);browser.setModel(nullptr);setLookAndFeel(nullptr);}
    std::function<void()> completed;
    std::function<void(const std::string&)> templateRemoved;
    std::function<void(const std::string&,int)> applyChoiceChanged;
    void restoreApplyChoice(const std::string& named,int parameters){
        const auto found=std::ranges::find(library,named,&Groove::name);
        if(found==library.end()){restoreBrowserRow(-1);syncMode();return;}
        restoreBrowserRow(static_cast<int>(std::distance(library.begin(),found)));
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
            auto saved=body.removeFromBottom(28);
            removeSaved.setBounds(saved.removeFromRight(76));
            saved.removeFromRight(4);
            auto& alternate=pendingDelete?cancelRemove:edit;
            alternate.setBounds(saved.removeFromRight(64));
            saved.removeFromRight(8);
            layoutFlags(saved);
            body.removeFromBottom(4);
            browser.setBounds(body);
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
    static constexpr int browserRowHeight=46;
    int getNumRows() override {return static_cast<int>(library.size());}
    juce::String getNameForRow(int row) override {
        return row>=0&&row<getNumRows()?juce::String::fromUTF8(library[static_cast<std::size_t>(row)].name.c_str()):juce::String{};
    }
    juce::String getTooltipForRow(int row) override {
        return row>=0&&row<getNumRows()?getNameForRow(row)+" | "+grooveMetadata(library[static_cast<std::size_t>(row)]):juce::String{};
    }
    static juce::String grooveMetadata(const Groove& saved){
        juce::String gridLabel=juce::String(static_cast<juce::int64>(saved.grid))+" ticks";
        for(int i=1;i<=7;++i)if(divisionFor(i)==saved.grid){gridLabel="1/"+juce::String(1<<(i-1));break;}
        const auto meter=saved.sourceMeter?juce::String(saved.sourceMeter->numerator)+"/"+juce::String(saved.sourceMeter->denominator):juce::String("?");
        return meter+"  |  "+gridLabel+"  |  "+juce::String(static_cast<int>(saved.steps.size()))+" steps";
    }
    static float previewOpacity(const midi_groove::Step& step){
        return step.velocity?.25f+.75f*static_cast<float>(*step.velocity-1)/126.f:.56f;
    }
    // Every visible row renders its own full cycle. The thin grid lines are
    // straight positions; the note shapes and Velocity bars use actual offsets.
    void paintListBoxItem(int row,juce::Graphics& g,int width,int height,bool chosen) override {
        if(row<0||row>=getNumRows()||width<24)return;
        const auto& saved=library[static_cast<std::size_t>(row)];
        const auto ink=juce::Colour(secondaryText);
        const auto previewAccent=juce::Colour(ConceptSkin::selection);
        g.fillAll(juce::Colour(chosen?raised:surface).darker(.12f));
        g.setColour(ink.withAlpha(.22f));g.drawHorizontalLine(height-1,0.f,static_cast<float>(width));
        if(chosen){g.setColour(previewAccent);g.fillRect(0,0,2,height-1);}
        const int metaWidth=juce::jmin(192,width/2);
        g.setFont(Theme::detailFont());
        g.setColour(juce::Colour(primaryText));
        g.drawText(getNameForRow(row),8,0,width-metaWidth-13,15,juce::Justification::centredLeft,true);
        g.setColour(ink);g.drawText(grooveMetadata(saved),width-metaWidth-5,0,metaWidth,15,juce::Justification::centredRight,true);
        if(saved.steps.empty()||saved.grid<1||height<40)return;
        constexpr float left=8.f,noteY=22.f,barBottom=43.f;
        const float patternWidth=static_cast<float>(width)-16.f;
        const float cellWidth=patternWidth/static_cast<float>(saved.steps.size());
        for(std::size_t i=0;i<saved.steps.size();++i){
            const auto nominal=left+(static_cast<float>(i)+.5f)*cellWidth;
            const auto& step=saved.steps[i];
            const bool quarter=(static_cast<mrs::Tick>(i)*saved.grid)%mrs::ppq==0;
            if(quarter||cellWidth>=4.f){
                g.setColour(ink.withAlpha(quarter?.31f:.14f));
                g.drawVerticalLine(juce::roundToInt(nominal),16.f,barBottom);
            }
            if(!step.timing&&!step.duration&&!step.velocity)continue;
            const auto shifted=nominal+static_cast<float>(static_cast<double>(step.timing.value_or(0))/static_cast<double>(saved.grid))*cellWidth;
            const auto strength=previewOpacity(step);
            const auto drawWidth=juce::jmax(1.f,juce::jmin(6.f,cellWidth*.65f));
            g.setColour(previewAccent.withAlpha(strength));
            if(drums){
                juce::Path diamond;
                diamond.startNewSubPath(shifted,noteY-3.f);
                diamond.lineTo(shifted+drawWidth*.5f,noteY);
                diamond.lineTo(shifted,noteY+3.f);
                diamond.lineTo(shifted-drawWidth*.5f,noteY);diamond.closeSubPath();
                g.fillPath(diamond);
            }else{
                const auto duration=static_cast<float>(static_cast<double>(step.duration.value_or(juce::jmax(midi_groove::Tick{1},saved.grid/2)))/static_cast<double>(saved.grid))*cellWidth;
                const auto end=juce::jmin(left+patternWidth,shifted+juce::jmax(1.f,duration));
                g.fillRect(shifted,noteY-3.f,juce::jmax(1.f,end-shifted),6.f);
            }
            if(step.velocity){
                const auto barHeight=1.f+static_cast<float>(*step.velocity-1)/126.f*13.f;
                g.fillRect(shifted-drawWidth*.5f,barBottom-barHeight,drawWidth,barHeight);
            }
        }
        g.setColour(ink.withAlpha(.23f));g.drawHorizontalLine(43,left,left+patternWidth);
    }
    void selectedRowsChanged(int) override {
        if(syncingBrowser||mode!=Mode::apply||pendingDelete||deletePosted)return;
        clearDeletePrompt();syncMode();notifyApplyChoice();
    }
    void restoreBrowserRow(int index){
        syncingBrowser=true;
        if(index<0)browser.deselectAllRows();
        else browser.selectRow(index);
        syncingBrowser=false;
    }
    class GrooveGrid final : public juce::Component {
    public:
        static constexpr int slotWidth=40, notesTop=24,notesBottom=59,velocityTop=78,velocityBottom=139;
        std::vector<midi_groove::Step> steps;
        void setDrumMode(bool drumMode){drumHits=drumMode;resizeGrid();repaint();}
        int stepPixels()const{return pixelsPerStep;}
        void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{
            if(!e.mods.isCtrlDown()){juce::Component::mouseWheelMove(e,w);return;}
            if(w.isInertial||dragging!=Drag::none||w.deltaY==0.f)return;
            const auto prior=pixelsPerStep;
            const auto factor=std::pow(2.0,std::clamp(static_cast<double>(w.deltaY),-1.0,1.0));
            pixelsPerStep=std::clamp(juce::roundToInt(prior*factor),slotWidth,640);
            if(prior==pixelsPerStep)return;
            auto* viewport=findParentComponentOfClass<juce::Viewport>();
            const auto oldViewX=viewport?viewport->getViewPositionX():0;
            const auto anchorInView=static_cast<double>(e.position.x)-oldViewX;
            resizeGrid();
            if(viewport){
                const auto scaled=slotOrigin()+(static_cast<double>(e.position.x)-slotOrigin())*pixelsPerStep/prior;
                viewport->setViewPosition(juce::roundToInt(scaled-anchorInView),viewport->getViewPositionY());
            }
            repaint();
        }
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
            resizeGrid();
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
                const int slot=slotOrigin()+static_cast<int>(i)*pixelsPerStep;
                const int mark=slot+pixelsPerStep/2;
                g.setColour(subtle.withAlpha(.2f));
                g.drawVerticalLine(mark,static_cast<float>(notesTop),static_cast<float>(notesBottom));
                g.drawVerticalLine(mark,static_cast<float>(velocityTop),static_cast<float>(velocityBottom));
                g.setColour(subtle.withAlpha(.58f));
                g.drawText(juce::String(static_cast<int>(i)+1),slot,0,pixelsPerStep,13,juce::Justification::centred);
                const auto& step=steps[i];
                if(step.timing||step.duration||step.velocity){
                    const auto block=noteBounds(i);
                    const auto opacity=previewOpacity(step);
                    g.setColour(grooveAccent.withAlpha(opacity));
                    if(drumHits){
                        const auto centre=hitCentre(block);
                        juce::Path hit;
                        hit.startNewSubPath(centre.x,centre.y-7.f);
                        hit.lineTo(centre.x+7.f,centre.y);
                        hit.lineTo(centre.x,centre.y+7.f);
                        hit.lineTo(centre.x-7.f,centre.y);
                        hit.closeSubPath();
                        g.fillPath(hit);
                        // A narrow separate end handle preserves duration editing
                        // without disguising the hit itself as a Piano Roll note.
                        g.fillRect(block.getX(),block.getBottom()-4.f,block.getWidth(),2.f);
                        g.setColour(step.duration?juce::Colours::white.withAlpha(.8f):subtle.withAlpha(.5f));
                        g.fillRect(block.getRight()-3.f,block.getBottom()-7.f,2.f,8.f);
                    }else{
                        g.fillRoundedRectangle(block,3.f);
                        g.setColour(grooveAccent.withAlpha(opacity));
                        g.drawRoundedRectangle(block,3.f,1.f);
                        g.setColour(step.duration?juce::Colours::white.withAlpha(.8f):subtle.withAlpha(.5f));
                        g.drawVerticalLine(static_cast<int>(block.getRight()-3.f),block.getY()+3.f,block.getBottom()-3.f);
                    }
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
            auto at=static_cast<std::size_t>(std::clamp((static_cast<int>(position.x)-slotOrigin())/pixelsPerStep,0,static_cast<int>(count)-1));
            bool handle=false;
            if(noteLane){
                // Hit any visible right handle first; a long note can cross later slots.
                for(std::size_t i=count;i>0;--i){
                    const auto index=i-1;
                    const auto& step=steps[index];
                    if(!step.timing&&!step.duration&&!step.velocity)continue;
                    const auto area=noteBounds(index);
                    if(drumHits){
                        const auto centre=hitCentre(area);
                        const auto distance=std::abs(position.x-centre.x)+std::abs(position.y-centre.y);
                        if(distance<=9.f){at=index;handle=false;break;}
                        if(area.withTop(area.getBottom()-9.f).expanded(2.f,2.f).contains(position)&&
                           std::abs(area.getRight()-position.x)<=7.f){at=index;handle=true;break;}
                    }else{
                        if(area.contains(position)&&area.getRight()-position.x<=7.f){at=index;handle=true;break;}
                        if(area.contains(position)&&!noteBounds(at).contains(position))at=index;
                    }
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
                initial=step.duration.value_or((std::max)(mrs::Tick{1},ticks/2));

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
                step.timing=timingDrag.move(e.position.x,e.mods.isShiftDown(),ticks,pixelsPerStep);
            else{
                const auto delta=static_cast<mrs::Tick>(std::llround(static_cast<double>(e.position.x-anchorX)*static_cast<double>(ticks)/pixelsPerStep));
                step.duration=std::clamp(initial+delta,mrs::Tick{1},midi_groove::maxDuration);
            }
            repaint();
        }
        void mouseUp(const juce::MouseEvent&) override{dragging=Drag::none;}
    private:
        int slotOrigin()const{return drumHits?8:0;}
        void resizeGrid(){setSize(slotOrigin()+(static_cast<int>(count)+1)*pixelsPerStep,velocityBottom+5);}
        static juce::Point<float> hitCentre(juce::Rectangle<float> block){
            return {block.getX(),block.getY()+8.f};
        }
        enum class Drag{none,timing,duration,velocity};
        static mrs::Tick scaleTicks(mrs::Tick value,mrs::Tick newTicks,mrs::Tick oldTicks){
            return static_cast<mrs::Tick>(std::llround(static_cast<double>(value)*static_cast<double>(newTicks)/static_cast<double>(oldTicks)));
        }
        juce::Rectangle<float> noteBounds(std::size_t index)const{
            const auto& step=steps[index];
            const auto toPixel=[this](mrs::Tick value){return static_cast<float>(static_cast<double>(value)/static_cast<double>(ticks)*pixelsPerStep);};
            const auto start=static_cast<float>(slotOrigin())+static_cast<float>(index)*pixelsPerStep+pixelsPerStep*.5f+toPixel(step.timing.value_or(0));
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
        int pixelsPerStep{slotWidth};
        bool drumHits{};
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
        const int chosen=browser.getSelectedRow();
        return chosen>=0&&static_cast<std::size_t>(chosen)<library.size()?chosen:-1;
    }
    void notifyApplyChoice(){
        const int chosen=selectedTemplate();
        if(mode!=Mode::apply||chosen<0||!applyChoiceChanged)return;
        const int parameters=(timing.getToggleState()?1:0)|(velocity.getToggleState()?2:0)|(endNote.getToggleState()?4:0);
        applyChoiceChanged(library[static_cast<std::size_t>(chosen)].name,parameters);
    }
    void rebuildBrowser(std::size_t priorIndex){
        syncingBrowser=true;
        browser.deselectAllRows();
        browser.updateContent();
        if(!library.empty())browser.selectRow(static_cast<int>((std::min)(priorIndex,library.size()-1)));
        syncingBrowser=false;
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
        library.erase(found);
        rebuildBrowser(nextIndex);
        if(prior>=0&&static_cast<std::size_t>(prior)==removedIndex)restoreBrowserRow(-1);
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
        browser.setVisible(applying);browser.setEnabled(!confirming&&!deletePosted);
        edit.setVisible(applying&&!confirming);edit.setEnabled(selectedTemplate()>=0);
        removeSaved.setVisible(applying);removeSaved.setEnabled(!deletePosted&&selectedTemplate()>=0&&static_cast<bool>(removeTemplate));
        removeSaved.setButtonText(confirming?"Confirm":"Delete");
        cancelRemove.setVisible(confirming);cancelRemove.setEnabled(!deletePosted);
        for(auto* option:{&timing,&velocity,&endNote}){option->setVisible(!manual);option->setEnabled(!confirming);}
        for(auto* c:std::array<juce::Component*,4>{&name,&division,&length,&stepTitle})c->setVisible(!applying);
        rows.setVisible(manual);
        stepTitle.setText(manual?"Ctrl+wheel to zoom; Shift-drag for fine Timing. Drag the end handle for End Note, bars for Velocity. Right-click for step options.":"Capture the checked attributes from selected notes.",juce::dontSendNotification);
        confirm.setButtonText(applying?"Apply":manual?(replacedName.empty()?"Save":"Save changes"):"Capture & Save");
        confirm.setEnabled(applying?!confirming&&!deletePosted&&hasSelection&&selectedTemplate()>=0&&anyFlag():manual||(hasSelection&&anyFlag()));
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
                if(index<0||pendingDelete||deletePosted||!hasSelection||!anyFlag())return false;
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
    bool hasSelection{},drums{},syncingBrowser{};
    std::array<bool,3> applyFlags{true,true,false},captureFlags{true,true,false};
    Capture captureTemplate;
    Apply applyTemplate;
    Save saveTemplate;
    std::function<void(const std::string&)> removeTemplate;
    std::optional<std::string> pendingDelete;
    bool deletePosted{};
    std::string replacedName;
    std::optional<midi_groove::Meter> draftMeter;
    juce::ListBox browser;
    juce::TextButton choose{"Saved"},capture{"From selection"},create{"Create manually"},edit{"Edit"},removeSaved{"Delete"},cancelRemove{"Cancel"},confirm{"Apply"};
    juce::ComboBox division,length;
    juce::ToggleButton timing{"Timing"},velocity{"Velocity"},endNote{"End Note"};
    juce::TextEditor name;
    juce::Label stepTitle,status;
    GrooveGrid grid;
    juce::Viewport rows;
};

}
