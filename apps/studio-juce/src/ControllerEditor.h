#pragma once
#include "Desktop.h"
#include "NoteGrid.h"
#include "MidiAutomationNames.h"
#include "AutomationSweep.h"
#include "MusicalDuplicate.h"
#include <sstream>
#include <set>
#include <tuple>
namespace ui {
class ControllerPanel final : public juce::Component, private juce::Timer {
public:
    ControllerPanel(Desktop& d,mrs::Id clipId):owner(d),id(std::move(clipId)),graph(*this){
        setLookAndFeel(&owner.theme);setName("MIDI controller events");
        const std::array<juce::String,5> types{"CC / sustain","Program (0..127)","Channel pressure","Pitch bend (-8192..8191)","Poly pressure"};for(std::size_t i=0;i<types.size();++i)kind.addItem(types[i],static_cast<int>(i)+2);kind.setSelectedId(2);
        for(int ch=1;ch<=16;++ch)channel.addItem("Channel "+juce::String(ch),ch);channel.setSelectedId(1);number.setText("64");position.setText("0");value.setText("0");
        snap.addItem("Snap off",1);snap.addItem("1/4",2);snap.addItem("1/8",3);snap.addItem("1/16",4);snap.addItem("1/32",5);snap.setSelectedId(4);
        std::array<juce::Component*,12> controls{&kind,&channel,&number,&position,&value,&snap,&selector,&add,&apply,&remove,&graph,&hint};for(auto* c:controls)addAndMakeVisible(c);
        kind.setComponentID("controller-kind");channel.setComponentID("controller-channel");number.setComponentID("controller-number");position.setComponentID("controller-position");value.setComponentID("controller-value");selector.setComponentID("controller-selector");add.setComponentID("controller-add");apply.setComponentID("controller-apply");remove.setComponentID("controller-delete");graph.setComponentID("controller-lane");
        kind.setTitle("MIDI event type");channel.setTitle("MIDI channel");number.setTitle("CC number / poly pressure note (0..127)");position.setTitle("Source position in quarter-note beats");value.setTitle("MIDI value / signed pitch bend");selector.setTitle("All recorded controller events");snap.setTitle("Controller position snap");
        const std::array<juce::String,5> names{"Event type","Channel","CC / note #","Source beat","Value"};for(std::size_t i=0;i<labels.size();++i){labels[i].setText(names[i],juce::dontSendNotification);labels[i].setFont(owner.theme.font(12));addAndMakeVisible(labels[i]);}
        for(auto* field:{&number,&position,&value})field->setFont(owner.theme.font(13));hint.setFont(owner.theme.font(12));hint.setJustificationType(juce::Justification::topLeft);
        kind.onChange=channel.onChange=[this]{cancel();selection.clear();selected.reset();apply.setEnabled(false);remove.setEnabled(false);number.setEnabled(kind.getSelectedId()==2||kind.getSelectedId()==6);graph.repaint();if(laneChanged)laneChanged();};number.onTextChange=[this]{graph.repaint();if(laneChanged)laneChanged();};selector.onChange=[this]{cancel();loadSelected();if(selected)selection={selected->value};};
        add.onClick=[this]{edit(0);};apply.onClick=[this]{edit(1);};remove.onClick=[this]{edit(2);};reload();selectPopulatedLane();setSize(900,500);startTimer(150);
    }
    ~ControllerPanel() override{setLookAndFeel(nullptr);}
    void activate(mrs::Id next){cancel();liveControllerPreview=false;id=std::move(next);selected.reset();selection.clear();setEnabled(true);reload();selectPopulatedLane();}
    void setEmbedded(){
        embedded=true;form.setName("Controller controls");
        for(auto* c:std::array<juce::Component*,11>{&kind,&channel,&number,&position,&value,&snap,&selector,&add,&apply,&remove,&hint})form.addAndMakeVisible(c);
        for(auto& l:labels){form.addAndMakeVisible(l);l.setFont(Theme::channelFont());}
        for(auto* field:{&number,&position,&value})field->setFont(Theme::channelFont());
        for(auto* box:{&kind,&channel,&snap,&selector})box->getProperties().set("channelFont",true);
        // The adjacent label already says Channel; keep its value readable at 720px.
        const int selectedChannel=channel.getSelectedId();
        for(int ch=1;ch<=16;++ch)channel.changeItemText(ch,juce::String(ch));
        channel.setSelectedId(selectedChannel,juce::dontSendNotification);
        for(auto* button:{&add,&apply,&remove})button->getProperties().set("channelFont",true);
        selector.setTextWhenNothingSelected("Select event...");hint.setFont(Theme::channelFont());resized();
    }
    juce::Component& controlsContent(){return form;}
    void enablementChanged() override{if(embedded)form.setEnabled(isEnabled());}
    void layoutControls(int width){
        form.setSize(width,320);const int w=juce::jmax(80,width-12);
        labels[0].setBounds(6,0,w,18);kind.setBounds(6,18,w,24);
        labels[1].setBounds(6,46,66,24);channel.setBounds(72,46,w-66,24);
        for(int i=2;i<5;++i){const int y=74+(i-2)*28;labels[static_cast<std::size_t>(i)].setBounds(6,y,76,24);}
        number.setBounds(82,74,w-76,24);position.setBounds(82,102,w-76,24);value.setBounds(82,130,w-76,24);
        selector.setBounds(6,162,w,24);snap.setBounds(6,190,w,24);
        const int adjust=sharedGrid?28:0;
        add.setBounds(6,218-adjust,w,24);apply.setBounds(6,246-adjust,(w-4)/2,24);remove.setBounds(10+(w-4)/2,246-adjust,(w-4)/2,24);
        hint.setBounds(6,276-adjust,w,42);hint.setTooltip(hint.getText());
    }
    using LaneKey=mrs::MidiAutomationKey;
    static LaneKey keyFor(const mrs::MidiChannelEvent& e){return mrs::midi_automation_key(e);}
    LaneKey currentLane() const{return {kind.getSelectedId(),channel.getSelectedId()-1,(kind.getSelectedId()==2||kind.getSelectedId()==6)?number.getText().getIntValue():0};}
    std::vector<LaneKey> populatedLanes() const{return mrs::midi_automation_lanes(events);}
    static juce::String laneName(LaneKey key){return midi_automation::laneName(key);}
    static juce::String laneLabel(LaneKey key){return midi_automation::laneLabel(key);}
    static juce::String laneTooltip(LaneKey key){return midi_automation::laneTooltip(key);}
    void selectLane(LaneKey key){cancel();selection.clear();selected.reset();selector.setSelectedId(0,juce::dontSendNotification);kind.setSelectedId(key.type,juce::dontSendNotification);channel.setSelectedId(key.channel+1,juce::dontSendNotification);number.setText(juce::String(key.number),false);number.setEnabled(key.type==2||key.type==6);apply.setEnabled(false);remove.setEnabled(false);graph.repaint();if(laneChanged)laneChanged();}
    void selectCC(int cc){selectLane({2,channel.getSelectedId()-1,cc});}
    void selectPopulatedLane(){const auto lanes=populatedLanes();if(!lanes.empty()&&std::find(lanes.begin(),lanes.end(),currentLane())==lanes.end())selectLane(lanes.front());}
    int displayedCC() const{return kind.getSelectedId()==2?number.getText().getIntValue():-1;}
    void cancelGesture(){cancel();}
    std::function<void()> laneChanged;
    std::function<void(const juce::MouseEvent&,const juce::MouseWheelDetails&)> wheel;
    void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{if(wheel){cancel();wheel(e,w);}else juce::Component::mouseWheelMove(e,w);}
    void resized() override{if(embedded){graph.setBounds(getLocalBounds());return;}const int width=(getWidth()-32)/5;std::array<juce::Component*,5> fields{&kind,&channel,&number,&position,&value};for(std::size_t i=0;i<fields.size();++i){const int x=16+static_cast<int>(i)*width;labels[i].setBounds(x,8,width-8,20);fields[i]->setBounds(x,30,width-8,28);}selector.setBounds(16,68,getWidth()-32,28);snap.setBounds(16,104,120,26);add.setBounds(146,104,110,26);apply.setBounds(266,104,110,26);remove.setBounds(386,104,110,26);graph.setBounds(16,140,getWidth()-32,getHeight()-216);hint.setBounds(16,getHeight()-68,getWidth()-32,60);}
    void paint(juce::Graphics& g) override{g.fillAll(juce::Colour(background));}
    bool clipboardAction(int action){
        if(owner.standaloneLive)return false;cancel();if(owner.app.recording())return true;try{
            const auto p=owner.project();clip=current(*p);events=clip.events;
            std::vector<mrs::MidiChannelEvent> group;for(const auto& e:events)if(matches(e)&&selection.contains(e.id.value))group.push_back(e);
            auto* arrangement=owner.arrangement.get();if(!arrangement)return true;
            if(action==0){if(group.empty())return true;arrangement->midiAutomationClipboard=group;arrangement->midiAutomationClipboardKind=currentLane().type;arrangement->trackAutomationClipboard.clear();return true;}
            if(action==2){if(arrangement->midiAutomationClipboardKind!=currentLane().type)return true;group=arrangement->midiAutomationClipboard;}
            if(group.empty())return true;
            const auto first=std::ranges::min(group,{},&mrs::MidiChannelEvent::start).start;
            const auto last=std::ranges::max(group,{},&mrs::MidiChannelEvent::start).start;
            const mrs::Timeline time(p->time,p->sample_rate);const auto start=clip.start+first-clip.source_offset;
            const auto grid=sharedGrid.value_or(NoteGridSpec{snap.getSelectedId()==2?4:snap.getSelectedId()==3?8:snap.getSelectedId()==5?32:16,0,NoteGridSpec::Shape::straight});
            mrs::Tick delta{};
            if(action==1)delta=musicalDuplicateDelta(time,start,std::min(mrs::max_tick,start+last-first+1),group.size(),nextNoteGridDelta(grid,start));
            else {const auto head=time.to_ticks(owner.app.engine()->state().sample);delta=grid.snap(head)-start;}
            if(action==2){for(auto& event:group)event.id=mrs::new_id();} // paste is independent of source selection
            auto next=events;auto chosen=placeMidiAutomationGroup(next,group,currentLane(),clip.source_offset,clip.source_offset+clip.length,delta,0,true,action==2);
            if(!chosen.empty()&&next!=events){owner.app.set_midi_events(id,std::move(next));selection=std::move(chosen);selected.reset();owner.refresh();reload();}
        }catch(const std::exception& e){hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}return true;
    }
    bool keyPressed(const juce::KeyPress& key) override{if(!owner.standaloneLive){const auto c=key.getKeyCode();if(key.getModifiers().isCtrlDown()&&(c=='C'||c=='c'))return clipboardAction(0);if(key.getModifiers().isCtrlDown()&&(c=='V'||c=='v'))return clipboardAction(2);if(!key.getModifiers().isAnyModifierKeyDown()&&(c=='D'||c=='d'))return clipboardAction(1);}if(key==juce::KeyPress::escapeKey){cancel();return true;}if(key.getModifiers().isCtrlDown()&&(key.getKeyCode()=='Z'||key.getKeyCode()=='Y')){cancel();owner.run([&]{if(key.getKeyCode()=='Y'||key.getModifiers().isShiftDown())owner.app.redo();else owner.app.undo();owner.refresh();});reload();return true;}if(key.getKeyCode()==juce::KeyPress::deleteKey||key.getKeyCode()==juce::KeyPress::backspaceKey){if(!selection.empty()||selected)edit(2);return true;}return false;}
    static constexpr int timeViewRightInset=16;
    void setSharedGrid(NoteGridSpec spec,bool enabled){
        const bool firstShared=!sharedGrid;sharedGrid=spec;sharedSnap=enabled;
        if(firstShared){snap.setVisible(false);if(form.getWidth()>0)layoutControls(form.getWidth());}
        graph.repaint();
    }
    void setTimeView(double first,double length,int keyboardWidth){viewFirst=first;viewLength=length;timeViewKeyboardWidth=keyboardWidth;if(!dragging&&!selecting){const auto p=owner.project();const auto at=std::find_if(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==id;});if(at!=p->clips.end()&&at->midi&&*at->midi!=clip)reload();}graph.repaint();}
private:
    friend void stateBusySmoke();
    friend void controllerScrollSmoke();
    friend void controllerCurveSmoke();
    friend void noteEditorLayoutSmoke();
    // Reparenting the form must retain its controller shortcuts and ownership.
    struct Form final : juce::Component {
        ControllerPanel& owner;explicit Form(ControllerPanel& p):owner(p){}
        bool keyPressed(const juce::KeyPress& k) override{return owner.keyPressed(k);}
    } form{*this};
    double viewFirst{},viewLength{};int timeViewKeyboardWidth{};bool embedded{};
    std::optional<NoteGridSpec> sharedGrid;bool sharedSnap{};
    struct Graph final : juce::Component {
        explicit Graph(ControllerPanel& p):owner(p),playhead([this]{if(owner.viewLength<=0)return juce::Rectangle<float>{};const auto r=owner.plot();const float x=static_cast<float>(r.getX()+(owner.owner.visualTick()-owner.clip.start+owner.clip.source_offset-owner.viewFirst)/owner.viewLength*r.getWidth());return x>=r.getX()&&x<r.getRight()?juce::Rectangle<float>{x,r.getY(),1.f,r.getHeight()}:juce::Rectangle<float>{};}){setWantsKeyboardFocus(true);setName("Controller lane");addAndMakeVisible(playhead);}
        ControllerPanel& owner;
        PlayheadLine playhead;
        void resized() override{playhead.update();}
        void paint(juce::Graphics& g) override{owner.paintLane(g);}
        void mouseMove(const juce::MouseEvent& e) override{owner.hover(e.position);}
        void mouseExit(const juce::MouseEvent&) override{if(!owner.dragging)owner.hover({-100,-100});}
        void mouseDown(const juce::MouseEvent& e) override{grabKeyboardFocus();owner.laneDown(e);}
        void mouseDrag(const juce::MouseEvent& e) override{owner.laneDrag(e);}
        void mouseUp(const juce::MouseEvent&) override{owner.laneUp();}
        void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{owner.mouseWheelMove(e.getEventRelativeTo(&owner),w);}
        void mouseDoubleClick(const juce::MouseEvent& e) override{owner.laneDoubleClick(e);}
        void focusLost(FocusChangeType) override{owner.cancel();}
        bool keyPressed(const juce::KeyPress& k) override{return owner.keyPressed(k);}
    };
    Desktop& owner;mrs::Id id;Graph graph;juce::ComboBox kind,channel,snap,selector;juce::TextEditor number,position,value;std::array<juce::Label,5> labels;juce::TextButton add{"Add event"},apply{"Apply"},remove{"Delete"};juce::Label hint;
    mrs::MidiClip clip,baseline;bool liveControllerPreview{};std::vector<mrs::MidiChannelEvent> events;std::optional<mrs::Id> selected;bool dragging{},selecting{};std::set<std::string> selection,initialSelection;juce::Point<float> origin,cursor;juce::Rectangle<float> selectionBox;mrs::Id dragAnchor,sweepOrigin;
    const mrs::MidiClip& current(const mrs::Project& p) const{const auto at=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==id;});if(at==p.clips.end()||!at->midi)throw std::runtime_error("MIDI clip no longer exists");return *at->midi;}
    static double numberValue(const juce::TextEditor& field){std::istringstream in(field.getText().toStdString());in.imbue(std::locale::classic());double v{};if(!(in>>v)||!std::isfinite(v))throw std::invalid_argument("Enter a finite number");in>>std::ws;if(!in.eof())throw std::invalid_argument("Unexpected characters in field");return v;}
    bool matches(const mrs::MidiChannelEvent& e) const{return mrs::midi_automation_key(e)==currentLane();}
    void reload(){handle.reset();try{const auto p=owner.project();clip=current(*p);events=clip.events;selector.clear(juce::dontSendNotification);int chosen=0;for(std::size_t i=0;i<events.size();++i){const auto& e=events[i];selector.addItem("Beat "+juce::String(static_cast<double>(e.start)/mrs::ppq,3)+" | "+kind.getItemText(e.kind-2)+" | ch "+juce::String(e.channel+1)+" | # "+juce::String(e.data1)+" | value "+juce::String(mrs::midi_event_value(e)),static_cast<int>(i)+1);if(selected&&*selected==e.id)chosen=static_cast<int>(i)+1;}selector.setTextWhenNothingSelected(embedded?"Select event...":"All events - choose one, or add to the displayed lane");selector.setSelectedId(chosen,juce::dontSendNotification);if(!chosen)selected.reset();else loadSelected();std::erase_if(selection,[&](const auto& value){return std::none_of(events.begin(),events.end(),[&](const auto& e){return e.id.value==value;});});apply.setEnabled(selected.has_value());remove.setEnabled(selected.has_value()||!selection.empty());graph.repaint();hint.setText(juce::String(owner.standaloneLive?"Shift+drag: line. Drag hollow point: bend.":"Shift+drag: line. Ctrl+drag: bend.")+" Alt+click: straighten. Double click a point: delete. Double click empty space: add. Drag empty space: select.\nChoose an event above to show its lane. CC64: 0-63 off, 64-127 on. Program is MIDI 0-127.\nSource beats include trim offset. Ctrl+Z/Y in lane: Undo/Redo.",juce::dontSendNotification);}catch(const std::exception& e){hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);events.clear();selector.clear(juce::dontSendNotification);setEnabled(false);}if(laneChanged)laneChanged();}
    void loadSelected(){const int at=selector.getSelectedId()-1;if(at<0||at>=static_cast<int>(events.size()))return;const auto& e=events[static_cast<std::size_t>(at)];selected=e.id;kind.setSelectedId(e.kind,juce::dontSendNotification);channel.setSelectedId(e.channel+1,juce::dontSendNotification);number.setText(juce::String(e.kind==2||e.kind==6?e.data1:0));position.setText(juce::String(static_cast<double>(e.start)/mrs::ppq,6));value.setText(juce::String(mrs::midi_event_value(e)));number.setEnabled(e.kind==2||e.kind==6);apply.setEnabled(true);remove.setEnabled(true);graph.repaint();if(laneChanged)laneChanged();}
    void edit(int operation){try{cancel();const auto p=owner.project();auto next=current(*p).events;auto at=std::find_if(next.begin(),next.end(),[&](const auto& e){return selected&&e.id==*selected;});if(operation!=0&&at==next.end()&&(operation!=2||selection.empty()))throw std::invalid_argument("Select an event");if(operation==2){std::erase_if(next,[&](const auto& e){return selection.contains(e.id.value)||(selected&&e.id==*selected);});selected.reset();selection.clear();}else{mrs::MidiChannelEvent e;e.id=operation==0?mrs::new_id():at->id;e.kind=kind.getSelectedId();e.channel=channel.getSelectedId()-1;const auto beat=numberValue(position),v=numberValue(value);if(beat<0||beat>static_cast<double>(mrs::max_tick)/mrs::ppq||v<-8192||v>8191||std::floor(v)!=v)throw std::invalid_argument("Position/value outside range");e.start=static_cast<mrs::Tick>(std::llround(beat*mrs::ppq));if(e.kind==2||e.kind==6){const auto n=numberValue(number);if(n<0||n>127||std::floor(n)!=n)throw std::invalid_argument("CC/note must be 0..127");e.data1=static_cast<int>(n);}mrs::set_midi_event_value(e,static_cast<int>(v));if(operation==0)next.push_back(e);else{if(keyFor(e)==keyFor(*at)){e.bend=at->bend;e.control_x=at->control_x;}*at=e;}selected=e.id;selection={e.id.value};}owner.app.set_midi_events(id,std::move(next));owner.refresh();reload();}catch(const std::exception& e){hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}}
    juce::Rectangle<float> plot() const{
        const int left=viewLength>0?timeViewKeyboardWidth:45,right=viewLength>0?timeViewRightInset:45;
        return {static_cast<float>(left),26.f,static_cast<float>(graph.getWidth()-left-right),static_cast<float>(graph.getHeight())-52.f};
    }
    juce::Point<float> point(const mrs::MidiChannelEvent& e) const{auto r=plot();const double low=e.kind==5?-8192.:0.,range=e.kind==5?16383.:127.;return {r.getX()+static_cast<float>(static_cast<double>(e.start-(viewLength>0?viewFirst:clip.source_offset))/(viewLength>0?viewLength:clip.length))*r.getWidth(),r.getBottom()-static_cast<float>((mrs::midi_event_value(e)-low)/range)*r.getHeight()};}
    mrs::Tick tickAt(float x) const{auto r=plot();
        if(sharedGrid&&viewLength>0){
            auto tick=static_cast<mrs::Tick>(std::llround(viewFirst+(x-r.getX())/r.getWidth()*viewLength+clip.start-clip.source_offset));
            if(sharedSnap)tick=sharedGrid->snap(tick);
            return std::clamp(tick-clip.start+clip.source_offset,clip.source_offset,clip.source_offset+clip.length);
        }
        const std::array<mrs::Tick,5> grids{0,mrs::ppq,mrs::ppq/2,mrs::ppq/4,mrs::ppq/8};const auto grid=grids[static_cast<std::size_t>(snap.getSelectedId()-1)];auto tick=static_cast<mrs::Tick>(std::llround((x-r.getX())/r.getWidth()*(viewLength>0?viewLength:clip.length)));if(grid)tick=static_cast<mrs::Tick>(std::llround(static_cast<double>(tick)/grid))*grid;return std::clamp(static_cast<mrs::Tick>(viewLength>0?viewFirst:clip.source_offset)+tick,clip.source_offset,clip.source_offset+clip.length);}
    int valueAt(float y) const{const auto r=plot();const double low=kind.getSelectedId()==5?-8192.:0.,range=kind.getSelectedId()==5?16383.:127.;return static_cast<int>(std::llround(low+juce::jlimit(0.,1.,static_cast<double>((r.getBottom()-y)/r.getHeight()))*range));}
    struct Handle {std::size_t a,b;float fraction;};
    std::optional<Handle> handle;
    bool drawingLine{};
    std::optional<mrs::MidiChannelEvent> insertedPoint;
    bool curves() const{return owner.standaloneLive?mrs::continuous_cc(displayedCC()):!mrs::midi_automation_steps(currentLane());}
    juce::Point<float> onCurve(const Handle& h) const{
        const auto& a=events[h.a];const auto& b=events[h.b];
        const float value01=static_cast<float>(mrs::midi_automation_normalized_value(a,b,h.fraction));
        const auto r=plot();
        return {point(a).x+(point(b).x-point(a).x)*h.fraction,r.getBottom()-value01*r.getHeight()};
    }
    std::optional<Handle> hitCurve(juce::Point<float> pos) const{
        if(!plot().expanded(5).contains(pos))return {};
        std::optional<std::size_t> left,right;
        for(std::size_t i=0;i<events.size();++i){
            const auto& item=events[i];
            if(!matches(item))continue;
            const auto p=point(item);
            if(p.getDistanceFrom(pos)<9)return {};
            if(p.x<=pos.x){if(!left||events[*left].start<=item.start)left=i;}
            else if(!right||events[*right].start>item.start)right=i;
        }
        if(!left||!right)return {};
        const float x=point(events[*left]).x;
        const Handle h{*left,*right,(pos.x-x)/(point(events[*right]).x-x)};
        if(onCurve(h).getDistanceFrom(pos)>6)return {};
        return h;
    }
    void hover(juce::Point<float> pos){
        if(!owner.standaloneLive||dragging||selecting)return;
        handle=curves()?hitCurve(pos):std::nullopt;
        graph.setMouseCursor(handle?juce::MouseCursor::UpDownResizeCursor:juce::MouseCursor::NormalCursor);
        graph.repaint();
    }
    void drawPoints(juce::Graphics& g){
        std::vector<std::size_t> lane;
        for(std::size_t i=0;i<events.size();++i)if(matches(events[i]))lane.push_back(i);
        std::stable_sort(lane.begin(),lane.end(),[&](auto a,auto b){return events[a].start<events[b].start;});
        const auto r=plot();
        const auto clipX=[&](mrs::Tick t){mrs::MidiChannelEvent item;item.start=t;return point(item).x;};
        const auto x0=clipX(clip.source_offset),x1=clipX(clip.source_offset+clip.length);
        g.reduceClipRegion(r.expanded(5).getIntersection({x0-5,r.getY()-5,x1-x0+10,r.getHeight()+10}).toNearestInt());
        const auto prefs=owner.app.clip_automation_preferences();
        const auto found=prefs.find(id.value);
        const auto configured=found!=prefs.end()?found->second.color(currentLane()):std::uint32_t{0x91bbee};
        const auto ink=owner.standaloneLive?juce::Colours::skyblue:juce::Colour(0xff000000u|configured);
        g.setColour(ink);
        for(std::size_t i=1;i<lane.size();++i){
            const auto& a=events[lane[i-1]];const auto& b=events[lane[i]];
            const auto start=point(a),end=point(b);
            if(end.x<r.getX()||start.x>r.getRight())continue;
            if(mrs::midi_automation_steps(keyFor(a))){
                g.drawLine(start.x,start.y,end.x,start.y,1);g.drawLine(end.x,start.y,end.x,end.y,1);
            }else if((a.bend||a.control_x)&&end.x>start.x){
                juce::Path path;
                const auto first=juce::jmax(start.x,r.getX()-5),last=juce::jmin(end.x,r.getRight()+5);
                const auto sample=[&](float x){return onCurve({lane[i-1],lane[i],(x-start.x)/(end.x-start.x)});};
                path.startNewSubPath(sample(first));
                const auto step=owner.standaloneLive?2.f:1.f;
                for(float x=first+step;x<last;x+=step)path.lineTo(sample(x));
                path.lineTo(sample(last));g.strokePath(path,juce::PathStrokeType(1.5f));
            }else g.drawLine(juce::Line<float>(start,end),1.5f);
        }
        for(const auto i:lane){
            const auto& item=events[i];
            if(item.start<clip.source_offset||item.start>clip.source_offset+clip.length)continue;
            const auto p=point(item);
            g.setColour(selection.contains(item.id.value)||(selected&&*selected==item.id)?juce::Colours::white:ink);
            g.fillEllipse(p.x-4,p.y-4,8,8);
        }
        if(owner.standaloneLive&&handle&&handle->a<events.size()&&handle->b<events.size()&&matches(events[handle->a])){
            const auto p=onCurve(*handle);
            g.setColour(juce::Colour(surface));g.fillEllipse(p.x-5,p.y-5,10,10);
            g.setColour(juce::Colours::white);g.drawEllipse(p.x-5,p.y-5,10,10,1.6f);
        }
    }
    void previewLine(juce::Point<float> pos){
        const auto a=tickAt(origin.x),b=tickAt(pos.x);
        if(a==b)return;
        std::erase_if(events,[&](const auto& item){return matches(item)&&item.start>=std::min(a,b)&&item.start<=std::max(a,b);});
        events.push_back({lineStart,a,2,channel.getSelectedId()-1,displayedCC(),valueAt(origin.y)});
        events.push_back({lineEnd,b,2,channel.getSelectedId()-1,displayedCC(),valueAt(pos.y)});
    }
    mrs::Id lineStart,lineEnd;
    void paintSharedGrid(juce::Graphics& g,juce::Rectangle<float> r){
        if(!sharedGrid||viewLength<=0||r.getWidth()<=0)return;
        juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(r.toNearestInt());
        const auto gridOrigin=viewFirst+clip.start-clip.source_offset;
        const auto first=std::max(mrs::Tick{0},static_cast<mrs::Tick>(std::floor(gridOrigin)));
        const auto last=std::min(mrs::max_tick,static_cast<mrs::Tick>(std::ceil(gridOrigin+viewLength)));
        const auto draw=[&](mrs::Tick tick,bool meter,bool bar){
            const auto x=juce::roundToInt(r.getX()+(tick-gridOrigin)/viewLength*r.getWidth());
            g.setColour(juce::Colour(meter?(bar?outline:separatorColour):0xff30363c).withMultipliedAlpha(meter||sharedSnap?1.f:.55f));
            g.drawVerticalLine(x,r.getY(),r.getBottom());
        };
        visitNoteGrid(*sharedGrid,first,last,[&](mrs::Tick tick){draw(tick,false,false);});
        visitMeterGrid(owner.project()->time,first,last,spacingForGrid(r.getWidth()*mrs::ppq/viewLength),[&](mrs::Tick tick,mrs::MusicalPosition pos){draw(tick,true,pos.beat==1);});
    }
    void paintLane(juce::Graphics& g){g.fillAll(juce::Colour(surface));auto r=plot();paintSharedGrid(g,r);g.setFont(owner.theme.font(11));g.setColour(juce::Colours::lightgrey);g.drawText(kind.getText()+" / ch "+juce::String(channel.getSelectedId())+" / # "+number.getText(),0,0,graph.getWidth(),20,juce::Justification::centred);for(int i=0;i<=4;++i){const float y=r.getY()+i*r.getHeight()/4;g.setColour(juce::Colours::lightgrey);const int v=kind.getSelectedId()==5?8191-static_cast<int>(std::lround(i*16383./4)):127-static_cast<int>(std::lround(i*127./4));g.drawText(juce::String(v),0,static_cast<int>(y)-8,40,16,juce::Justification::centredRight);const auto tick=static_cast<mrs::Tick>((viewLength>0?viewFirst:clip.source_offset)+(viewLength>0?viewLength:clip.length)*i/4);g.drawText(juce::String(static_cast<double>(tick+(viewLength>0?clip.start-clip.source_offset:0))/mrs::ppq,2),juce::jlimit(0,juce::jmax(0,graph.getWidth()-50),static_cast<int>(r.getX()+i*r.getWidth()/4)-18),graph.getHeight()-22,50,18,juce::Justification::centred);}g.saveState();g.reduceClipRegion(r.expanded(5).toNearestInt());drawPoints(g);g.restoreState();
        if(dragging&&!drawingLine&&!handle&&!owner.standaloneLive){
            const auto anchor=std::ranges::find(events,dragAnchor,&mrs::MidiChannelEvent::id);
            if(anchor!=events.end())drawAutomationValue(g,graph.getLocalBounds(),cursor,juce::String(mrs::midi_event_value(*anchor)));
        }
        if(selecting){g.setColour(juce::Colours::skyblue.withAlpha(.12f));g.fillRect(selectionBox);g.setColour(juce::Colours::skyblue);g.drawRect(selectionBox,1.f);}if(graph.hasKeyboardFocus(true)){g.setColour(juce::Colours::skyblue);g.drawRect(graph.getLocalBounds(),1);}}
    void laneDoubleClick(const juce::MouseEvent& e){
        cancel();if(!e.mods.isLeftButtonDown()||!plot().expanded(5).contains(e.position)||owner.app.recording())return;
        try{if(owner.standaloneLive&&owner.app.engine()->state().playback==mrs::PlaybackState::playing)throw std::runtime_error("Pause or stop before editing controllers");const auto p=owner.project();clip=current(*p);events=clip.events;auto next=events;
            const auto hit=std::find_if(next.rbegin(),next.rend(),[&](const auto& event){return matches(event)&&point(event).getDistanceFrom(e.position)<9;});
            if(hit!=next.rend()){const auto deleted=hit->id;next.erase(std::next(hit).base());selection.erase(deleted.value);if(selected==deleted)selected.reset();owner.app.set_midi_events(id,std::move(next));owner.refresh();reload();return;}
            position.setText(juce::String(static_cast<double>(tickAt(e.position.x))/mrs::ppq,6));value.setText(juce::String(valueAt(e.position.y)));edit(0);
        }catch(const std::exception& ex){reload();hint.setText(juce::String::fromUTF8(ex.what()),juce::dontSendNotification);}
    }
    void laneDown(const juce::MouseEvent& e){cancel();if(!e.mods.isLeftButtonDown()||!plot().expanded(5).contains(e.position))return;try{if(owner.app.recording())throw std::runtime_error("End recording before editing controllers");if(owner.standaloneLive&&owner.app.engine()->state().playback==mrs::PlaybackState::playing)throw std::runtime_error("Pause or stop before editing controllers");const auto p=owner.project();clip=current(*p);events=clip.events;cursor=origin=e.position;
        if(mrs::continuous_cc(displayedCC())&&e.mods.isShiftDown()&&!e.mods.isCtrlDown()&&
           std::ranges::none_of(events,[&](const auto& item){return matches(item)&&point(item).getDistanceFrom(origin)<9;})){
            baseline=clip;dragging=drawingLine=true;lineStart=mrs::new_id();lineEnd=mrs::new_id();return;
        }
        if(!owner.standaloneLive&&!e.mods.isAnyModifierKeyDown()){
            if(const auto segment=hitCurve(origin)){
                auto item=events[segment->a];
                item.start=tickAt(origin.x);
                if(item.start<=events[segment->a].start||item.start>=events[segment->b].start)return;
                item.id=mrs::new_id();item.control_x=0;item.bend=0;
                mrs::set_midi_event_value(item,valueAt(origin.y));
                baseline=clip;insertedPoint=item;events.push_back(item);sweepOrigin=mrs::new_id();
                selected=dragAnchor=item.id;selection={item.id.value};dragging=true;graph.repaint();return;
            }
        }
        if(curves()&&(owner.standaloneLive?!e.mods.isCtrlDown():(e.mods.isCtrlDown()||e.mods.isAltDown()))&&(handle=hitCurve(origin))){
            baseline=clip;dragging=true;
            if(e.mods.isAltDown()){auto& a=events[handle->a];a.bend=0;a.control_x=a.kind==2?0.f:.5f;laneUp();}
            else if(!owner.standaloneLive)graph.setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
            return;
        }
        for(auto it=events.rbegin();it!=events.rend();++it)if(matches(*it)&&point(*it).getDistanceFrom(e.position)<9){if(e.mods.isCtrlDown()||e.mods.isShiftDown()){if(selection.contains(it->id.value)){selection.erase(it->id.value);selected.reset();graph.repaint();return;}selection.insert(it->id.value);}else if(!selection.contains(it->id.value))selection={it->id.value};selected=it->id;dragAnchor=it->id;sweepOrigin=mrs::new_id();reload();baseline=clip;dragging=true;return;}initialSelection=(e.mods.isCtrlDown()||e.mods.isShiftDown())?selection:std::set<std::string>{};selection=initialSelection;selected.reset();selector.setSelectedId(0,juce::dontSendNotification);apply.setEnabled(false);remove.setEnabled(!selection.empty());selecting=true;selectionBox={origin,origin};graph.repaint();}catch(const std::exception& ex){hint.setText(juce::String::fromUTF8(ex.what()),juce::dontSendNotification);}}
    void laneDrag(const juce::MouseEvent& e){if(selecting){selectionBox=juce::Rectangle<float>(origin,e.position).getIntersection(plot());selection=initialSelection;for(const auto& event:events)if(matches(event)&&selectionBox.expanded(.5f).contains(point(event)))selection.insert(event.id.value);remove.setEnabled(!selection.empty());graph.repaint();return;}if(!dragging)return;cursor=e.position;events=baseline.events;
        if(insertedPoint)events.push_back(*insertedPoint);
        if(drawingLine){previewLine(e.position);graph.repaint();return;}
        if(handle){
            auto& item=events[handle->a];
            if(!owner.standaloneLive){
                const auto& end=events[handle->b];
                const auto width=point(end).x-point(item).x;
                if(width<=0)return;
                const auto start=(origin.x-point(item).x)/width;
                if(start<=0||start>=1)return;
                const auto dx=(e.position.x-origin.x)/width;
                handle->fraction=std::clamp(start+dx,.01f,.99f);
                if(e.position.getDistanceFrom(origin)>=2.f){
                    const auto bend=dragAutomationBend(mrs::midi_automation_normalized_value(item),
                        mrs::midi_automation_normalized_value(end),mrs::midi_automation_normalized_value(item,end,start),
                        item.control_x,start,dx,(origin.y-e.position.y)/plot().getHeight());
                    item.control_x=bend.x;
                    item.bend=juce::roundToInt(bend.depth*(item.kind==5?16383:127));
                }
                graph.repaint();return;
            }
            const double t=handle->fraction;
            const auto delta=(origin.y-e.position.y)*127./plot().getHeight();
            item.bend=static_cast<int>(std::round(std::clamp(item.bend+delta/(4.*t*(1.-t)),-127.,127.)));
            graph.repaint();return;
        }
        const auto anchor=std::find_if(events.begin(),events.end(),[&](const auto& event){return event.id==dragAnchor;});if(anchor==events.end())return;const auto destination=point(*anchor)+(e.position-origin);auto dt=tickAt(destination.x)-anchor->start;int dv=valueAt(destination.y)-mrs::midi_event_value(*anchor);mrs::Tick low=-mrs::max_tick,high=mrs::max_tick;int vlow=-16383,vhigh=16383;for(const auto& event:events)if(selection.contains(event.id.value)){low=std::max(low,clip.source_offset-event.start);high=std::min(high,clip.source_offset+clip.length-event.start);const int v=mrs::midi_event_value(event);vlow=std::max(vlow,(event.kind==5?-8192:0)-v);vhigh=std::min(vhigh,(event.kind==5?8191:127)-v);}dt=std::clamp(dt,low,std::max(low,high));dv=std::clamp(dv,vlow,std::max(vlow,vhigh));if(!owner.standaloneLive&&selection.size()==1){const auto original=*anchor;auto moved=original;moved.start+=dt;mrs::set_midi_event_value(moved,mrs::midi_event_value(moved)+dv);sweepMidiAutomation(events,original,moved,sweepOrigin);}else if(!owner.standaloneLive){std::vector<mrs::MidiChannelEvent> group;for(const auto& item:events)if(selection.contains(item.id.value)&&matches(item))group.push_back(item);placeMidiAutomationGroup(events,group,currentLane(),clip.source_offset,clip.source_offset+clip.length,dt,dv,false);}else for(auto& event:events)if(selection.contains(event.id.value)){event.start+=dt;mrs::set_midi_event_value(event,mrs::midi_event_value(event)+dv);}graph.repaint();}
    void laneUp(){if(selecting){selecting=false;graph.repaint();return;}if(!dragging)return;dragging=false;drawingLine=false;handle.reset();insertedPoint.reset();graph.setMouseCursor(juce::MouseCursor::NormalCursor);try{const auto p=owner.project();if(current(*p)!=baseline)throw std::runtime_error("Clip changed during gesture; cancelled");if(events!=baseline.events){owner.app.set_midi_events(id,events);owner.refresh();}reload();}catch(const std::exception& e){reload();hint.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}}
    void cancel(){if(insertedPoint){insertedPoint.reset();selection.clear();selected.reset();}handle.reset();drawingLine=false;graph.setMouseCursor(juce::MouseCursor::NormalCursor);if(selecting){selecting=false;selection=initialSelection;}if(dragging){dragging=false;events=baseline.events;}graph.repaint();}
    void timerCallback() override{graph.repaint();mrs::audio::RealtimeState state;if((dragging||selecting)&&(owner.app.recording()||!owner.app.engine()->try_state(state)||(owner.standaloneLive&&state.playback==mrs::PlaybackState::playing)))cancel();if(dragging||selecting)return;try{const auto p=owner.project();if(auto live=owner.app.midi_controller_preview(id)){events=std::move(live->events);liveControllerPreview=true;if(laneChanged)laneChanged();}else if(liveControllerPreview||current(*p)!=clip){liveControllerPreview=false;reload();}}catch(...){cancel();setEnabled(false);}}
};
}
