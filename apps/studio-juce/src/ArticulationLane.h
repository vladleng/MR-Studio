#pragma once
#include "ArticulationEditor.h"

namespace ui {
class ArticulationLane final : public juce::Component,public juce::SettableTooltipClient {
    using Event=mrs::ArticulationEvent;
    using Tick=mrs::Tick;
    Desktop& owner;
    PianoRoll& roll;
    juce::Viewport& view;
    mrs::Id& clipId;
    juce::TextButton fold{juce::String::fromUTF8("− Артикуляции")},assign{juce::String::fromUTF8("Назначить выделенным нотам")};
    ArticulationPicker picker{owner};
    juce::TextButton edit{"..."},variation,plus{"+"},minus{"-"};
    int active{},firstLane{};
    std::string choice;
    std::unordered_map<std::string,Tick> lengths;
    mrs::Id choiceTrack;
    std::string choiceMap;
    mrs::Id boundClip;
    std::optional<Event> selection;
    bool expanded{true},copying{};
    int edge{},initialVelocity{};
    struct VelocityPanel final : juce::Component {
        kit::MRKnob knob{{"art-velocity","Velocity",kit::Unit::none,1,127,100,1,kit::Mapping::linear,0},kit::KnobSize::mini};
        VelocityPanel(){
            setComponentID("art-velocity-panel");setInterceptsMouseClicks(false,false);
            addAndMakeVisible(knob);setSize(84,108);knob.setBounds(getLocalBounds().reduced(2));
        }
        void paint(juce::Graphics& g) override{
            g.fillAll(juce::Colour(studioDialogBackground));drawStudioDialogSection(g,getLocalBounds());
        }
    } dial;
    void cancel(){
        original.reset();preview.reset();copying=false;initialVelocity=0;dial.setVisible(false);repaint();
    }
    static constexpr int rowH=30;
    using Edit=mrs::desktop::Application::ArticulationEdit;
    mrs::Id selectedClip,previewClip;
    int laneCount() const{
        int count=1;
        for(const auto& item:roll.contextClips)count=std::max(count,item.midi->articulation_lanes);
        return count;
    }
    bool occupied() const{
        return std::ranges::any_of(roll.contextClips,[&](const auto& item){
            return std::ranges::any_of(item.midi->articulations,[&](const Event& ev){return ev.lane==active;});
        });
    }
    int visibleRows() const{return std::min(3,laneCount());}
    void focusLane(int lane){
        active=std::clamp(lane,0,laneCount()-1);
        firstLane=std::clamp(firstLane,std::max(0,active-visibleRows()+1),std::min(active,laneCount()-visibleRows()));
    }
    void changeCount(int delta){
        const int count=laneCount()+delta;
        if(clipId.value.empty()||count<1||count>mrs::max_articulation_lanes||(delta<0&&occupied()))return;
        std::vector<Edit> edits;
        if(delta<0)for(const auto& item:roll.contextClips){
            auto events=item.midi->articulations;
            for(auto& ev:events)if(ev.lane>active)--ev.lane;
            edits.push_back({item.id,std::move(events)});
        }
        owner.run([&]{
            owner.app.edit_track_articulations(roll.trackId(),std::move(edits),count);
            expanded=true;fold.setButtonText(artText("− Артикуляции"));
            selection.reset();roll.sync();focusLane(delta>0?count-1:active);getParentComponent()->resized();update();
        });
    }
    std::optional<Event> original,preview;
    std::shared_ptr<const mrs::Project> source;
    int grab{};
    static constexpr int header=24;

    const mrs::ArticulationMap* binding(const mrs::Project& p) const{
        const auto track=std::ranges::find(p.tracks,roll.trackId(),&mrs::Track::id);
        return track!=p.tracks.end()&&track->articulations?&*track->articulations:nullptr;
    }
    int timelineX(Tick t) const{
        return juce::roundToInt(roll.timelineX(t))-view.getViewPositionX();
    }
    int x(const mrs::MidiClip& c,Tick t) const{return timelineX(c.start+t-c.source_offset);}
    const mrs::MidiClip* midi(const mrs::Id& id) const{
        const auto it=std::ranges::find(roll.contextClips,id,&mrs::Clip::id);
        return it==roll.contextClips.end()?nullptr:&*it->midi;
    }
    const mrs::Clip* clipAt(int px) const{
        for(auto it=roll.contextClips.rbegin();it!=roll.contextClips.rend();++it)
            if(px>=timelineX(it->midi->start)&&px<timelineX(it->midi->start+it->midi->length))return &*it;
        return nullptr;
    }
    Tick tick(const mrs::MidiClip& c,int px,bool end=false,bool freeResize=false) const{
        auto raw=static_cast<Tick>(std::llround((px+view.getViewPositionX()-roll.railWidth())/roll.beatWidth*mrs::ppq));
        if(roll.snapGrid&&!freeResize)raw=roll.gridSpec.snap(raw);
        return c.source_offset+std::clamp<Tick>(raw-c.start,0,c.length-(end?0:1));
    }
    void submit(std::optional<Event> old,std::optional<Event> next,mrs::Id dest={}){
        if(!source||source!=owner.project())return;
        if(dest.value.empty())dest=selectedClip;
        const auto* target=midi(dest);
        if(!target)return;
        std::vector<Edit> edits;
        auto events=target->articulations;
        if(old){
            const auto* from=midi(selectedClip);
            if(!from)return;
            if(dest==selectedClip){if(!std::erase(events,*old))return;}
            else{
                auto previous=from->articulations;
                if(!std::erase(previous,*old))return;
                edits.push_back({selectedClip,std::move(previous)});
            }
        }
        if(next){
            if(std::ranges::any_of(events,[&](const Event& e){return e.lane==next->lane&&e.start==next->start;}))return;
            events.push_back(*next);
        }
        edits.push_back({dest,std::move(events)});
        owner.run([&]{
            owner.app.edit_track_articulations(roll.trackId(),std::move(edits));
            if(old&&next&&(old->length!=next->length||old->row!=next->row))
                lengths[next->row]=next->length;
            selectedClip=dest;selection=next;roll.sync();
        });
    }
    void menu(juce::PopupMenu::Options options,std::optional<Event> old={}){
        source=owner.project();
        const auto* map=binding(*source);
        if(!map)return;
        juce::PopupMenu popup;popup.setLookAndFeel(&owner.theme);
        int n=0;
        for(const auto& r:map->rows){
            const auto ink=juce::Colour(0xff000000u|r.rgb);
            juce::Image icon(juce::Image::ARGB,14,14,true);
            juce::Graphics g(icon);g.setColour(ink);g.fillRoundedRectangle(1.f,1.f,12.f,12.f,2.f);
            popup.addItem(++n,juce::String(r.name)+artText("  ·  ")+juce::String(r.pitch),true,(old?old->row:choice)==r.id,icon);
        }
        if(old){popup.addSeparator();if(old->velocity)popup.addItem(1001,artText("Вернуть Velocity карты"));popup.addItem(1000,artText("Удалить блок"));}
        popup.showMenuAsync(options,[safe=juce::Component::SafePointer<ArticulationLane>(this),old,
            p=source,clip=clipId,target=selectedClip,map](int result){
            if(!safe||!result||safe->clipId!=clip||safe->selectedClip!=target||p!=safe->owner.project())return;
            safe->source=p;
            if(result==1001&&old){auto changed=*old;changed.velocity=0;safe->submit(old,changed);return;}
            if(result==1000){safe->submit(old,{});return;}
            safe->choice=map->rows.at(static_cast<std::size_t>(result-1)).id;
            if(old){auto changed=*old;if(changed.row!=safe->choice)changed.velocity=0;changed.row=safe->choice;safe->submit(old,changed);}
            safe->update();
        });
    }
    int laneAt(int y) const{return std::clamp(firstLane+(y-header)/rowH,0,laneCount()-1);}
    int blockEnd(const mrs::MidiClip& c,const Event& ev) const{return std::min(timelineX(c.start+c.length),std::max(x(c,ev.start)+7,x(c,ev.start+ev.length)));}
public:
    void install(juce::Component& side){
        side.addAndMakeVisible(picker);side.addAndMakeVisible(edit);side.addAndMakeVisible(variation);
        picker.setComponentID("piano-articulation-map");variation.setComponentID("piano-articulation-choice");
        edit.setTooltip(artText("Редактор карт артикуляций"));
        edit.onClick=[this]{openArticulationEditor(owner,roll.trackId());};
        variation.onClick=[this]{menu(studioPopupOptions(&variation));};
        update();
    }
    void layoutSide(int y,int width){
        picker.setBounds(6,y,width-31,24);edit.setBounds(10+width-31,y,27,24);
        variation.setBounds(6,y+28,width,24);
    }
    void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override{
        if(e.mods.isCtrlDown()&&e.mods.isShiftDown()){
            cancel();roll.mouseWheelMove(e.getEventRelativeTo(&roll),w);return;
        }
        if(expanded&&laneCount()>visibleRows()&&w.deltaY!=0){
            firstLane=std::clamp(firstLane+(w.deltaY<0?1:-1),0,laneCount()-visibleRows());
            active=std::clamp(active,firstLane,firstLane+visibleRows()-1);update();
        }else juce::Component::mouseWheelMove(e,w);
    }
    ArticulationLane(Desktop& d,PianoRoll& r,juce::Viewport& v,mrs::Id& id):owner(d),roll(r),view(v),clipId(id){
        setComponentID("articulation-lane");setWantsKeyboardFocus(true);
        setTooltip(artText("Щелчок — поставить блок, ПКМ — заменить или удалить. Края — длина, Shift — без привязки, D — дубликат, Alt + перетаскивание — копия. Ctrl + Shift + ЛКМ вверх/вниз — Velocity Momentary."));
        addAndMakeVisible(fold);addAndMakeVisible(assign);addAndMakeVisible(plus);addAndMakeVisible(minus);
        assign.setComponentID("art-assign");
        plus.setComponentID("art-add-lane");minus.setComponentID("art-remove-lane");
        plus.setTooltip(artText("Добавить ряд"));minus.setTooltip(artText("Удалить выбранный пустой ряд"));
        plus.onClick=[this]{changeCount(1);};minus.onClick=[this]{changeCount(-1);};
        fold.onClick=[this]{
            expanded=!expanded;fold.setButtonText(expanded?juce::String::fromUTF8("− Артикуляции"):juce::String::fromUTF8("+ Артикуляции"));
            getParentComponent()->resized();
        };
        assign.onClick=[this]{
            std::vector<Edit> edits;
            for(const auto& item:roll.contextClips){
                const auto& c=*item.midi;
                Tick first=c.source_offset+c.length,last=c.source_offset;
                for(const auto& n:c.notes)if(roll.selected.contains(n.id.value)&&roll.noteDisplayedIn(n,c)){
                    first=std::min(first,std::max(n.start,c.source_offset));
                    last=std::max(last,std::min(n.start+n.length,c.source_offset+c.length));
                }
                if(first>=last||choice.empty())continue;
                auto events=c.articulations;
                std::erase_if(events,[&](const Event& ev){return ev.start==first&&ev.lane==active;});
                events.push_back({first,last-first,choice,active});
                edits.push_back({item.id,std::move(events)});
            }
            if(!edits.empty())owner.run([&]{
                owner.app.edit_track_articulations(roll.trackId(),std::move(edits));
                selection.reset();roll.sync();
            });
        };
    }
    int height() const{return !owner.standaloneLive&&binding(*owner.project())&&!clipId.value.empty()?(expanded?header+visibleRows()*rowH:header):0;}
    void update(){
        if(owner.standaloneLive)return;
        const auto p=owner.project();const auto* map=binding(*p);
        const auto track=std::ranges::find(p->tracks,roll.trackId(),&mrs::Track::id);
        const bool available=track!=p->tracks.end()&&track->kind==mrs::TrackKind::instrument&&!p->freeze_for(track->id);
        picker.bind(available?&*track:nullptr);picker.setEnabled(available&&!owner.app.recording());
        edit.setEnabled(picker.isEnabled());variation.setEnabled(map!=nullptr);
        if(boundClip!=clipId){cancel();boundClip=clipId;active=firstLane=0;selection.reset();}
        if(choiceTrack!=roll.trackId()||!map||choiceMap!=map->name){
            choiceTrack=roll.trackId();choiceMap=map?map->name:"";
            choice.clear();lengths.clear();
        }
        if(!map){variation.setButtonText(artText("Выберите карту"));variation.removeColour(juce::TextButton::buttonColourId);return;}
        focusLane(active);
        auto current=std::ranges::find(map->rows,choice,&mrs::Articulation::id);
        if(current==map->rows.end())current=std::ranges::find(map->rows,map->default_id,&mrs::Articulation::id);
        if(current==map->rows.end())current=map->rows.begin();
        choice=current->id;
        variation.setButtonText(juce::String(current->name)+"  "+juce::String(current->pitch)+artText(" ▾"));
        variation.setColour(juce::TextButton::buttonColourId,juce::Colour(0xff000000u|current->rgb).darker(.6f));
        plus.setEnabled(laneCount()<mrs::max_articulation_lanes);
        minus.setEnabled(laneCount()>1&&!occupied());
        assign.setEnabled(!roll.selected.empty()&&std::ranges::any_of(roll.contextClips,[&](const auto& item){
            return std::ranges::any_of(item.midi->notes,[&](const auto& n){
                return roll.selected.contains(n.id.value)&&roll.noteDisplayedIn(n,*item.midi);
            });
        }));
        repaint();
    }
    void resized() override{
        fold.setBounds(0,0,144,header);plus.setBounds(148,0,26,header);minus.setBounds(176,0,26,header);
        assign.setBounds(206,0,214,header);assign.setVisible(expanded);minus.setVisible(expanded);
    }
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(studioDialogBackground));
        const auto p=owner.project();const auto* map=binding(*p);
        if(!expanded||!map)return;
        const int left=roll.railWidth();
        g.setColour(juce::Colour(secondaryText));g.setFont(HomeDesign::projectPathFont(10.f));
        if(getWidth()>460)g.drawText(juce::String(map->name)+"   "+juce::String(active+1)+" / "+juce::String(laneCount()),
            426,0,getWidth()-438,header,juce::Justification::centredRight);
        for(int i=0;i<visibleRows();++i){
            const int y=header+i*rowH;
            g.setColour(juce::Colour(i+firstLane==active?raised:contentSurface));g.fillRect(0,y,getWidth(),rowH-1);
            g.setColour(juce::Colour(i+firstLane==active?accent:secondaryText));
            g.drawText(juce::String(firstLane+i+1),0,y,left,rowH,juce::Justification::centred);
        }
        g.reduceClipRegion(left,header,getWidth()-left,getHeight()-header);
        const auto step=std::max(1.,roll.gridSpec.step())*roll.beatWidth/mrs::ppq;
        const auto stride=std::max(1,static_cast<int>(std::ceil(5./step)));
        for(int i=static_cast<int>(view.getViewPositionX()/step);i*step<view.getViewPositionX()+getWidth();i+=stride){
            const auto t=roll.gridSpec.position(i);
            g.setColour(juce::Colour(secondaryText).withAlpha(t%mrs::ppq==0?.32f:.12f));
            g.drawVerticalLine(timelineX(t),static_cast<float>(header),static_cast<float>(getHeight()));
        }
        const auto lastLane=firstLane+visibleRows();
        for(const auto& item:roll.contextClips){
            const auto& c=*item.midi;
            const int begin=timelineX(c.start),end=timelineX(c.start+c.length);
            if(end<=left||begin>=getWidth())continue;
            juce::Graphics::ScopedSaveState saved(g);
            g.reduceClipRegion(begin,header,end-begin,getHeight()-header);
            g.setColour(juce::Colour(secondaryText).withAlpha(.55f));
            g.fillRect(begin,header,1,getHeight()-header);
            g.fillRect(end-1,header,1,getHeight()-header);
            paintClip(g,*map,item,left,end,lastLane);
        }
    }
    void paintClip(juce::Graphics& g,const mrs::ArticulationMap& map,const mrs::Clip& item,int left,int end,int lastLane) const{
        const auto& c=*item.midi;
        std::vector<Event> changed;
        const bool changing=original&&preview&&(selectedClip==item.id||previewClip==item.id);
        if(changing){
            changed=c.articulations;
            if(!copying&&selectedClip==item.id)std::erase(changed,*original);
            if(previewClip==item.id)changed.push_back(*preview);
            std::ranges::sort(changed,{},&Event::start);
        }
        const auto& events=changing?changed:c.articulations;
        g.setFont(HomeDesign::projectPathFont(10.f));
        std::array<int,mrs::max_articulation_lanes> boundary;
        boundary.fill(end);
        for(auto it=events.rbegin();it!=events.rend();++it){
            if(it->start>=c.source_offset+c.length||it->lane<firstLane||it->lane>=lastLane)continue;
            const auto r=std::ranges::find(map.rows,it->row,&mrs::Articulation::id);
            const bool known=r!=map.rows.end(),moment=known&&r->momentary;
            const auto ink=juce::Colour(known?0xff000000u|r->rgb:secondaryText);
            const int a=x(c,it->start),y=header+(it->lane-firstLane)*rowH;
            const int next=std::exchange(boundary[static_cast<std::size_t>(it->lane)],a);
            const int b=std::min(next,blockEnd(c,*it));
            if(a>getWidth()||next<left)continue;
            if(!moment){g.setColour(ink.withAlpha(.22f));g.fillRect(a,y,next-a,rowH-1);}
            if(b<=left||b<=a)continue;
            auto rect=juce::Rectangle<int>(a,y+2,std::max(1,b-a-1),rowH-5);
            const float alpha=moment?.22f+.78f*static_cast<float>(it->velocity?it->velocity:r->velocity)/127.f:1.f;
            const auto fill=ink.withAlpha(alpha);
            g.setColour(fill);g.fillRoundedRectangle(rect.toFloat(),3.f);
            g.setColour(juce::Colour(contentSurface).overlaidWith(fill).contrasting());g.setFont(HomeDesign::projectPathFont(10.f));
            g.drawText(known?juce::String(r->name):juce::String("? ")+juce::String(it->row),rect.reduced(5,0),juce::Justification::centredLeft);
            if(!moment)g.fillRect(a+2,y+5,2,rowH-11);
            if(b-a>14)g.fillRect(b-5,y+8,2,rowH-17);
            if((selectedClip==item.id&&selection==*it)||(previewClip==item.id&&preview==*it)){g.setColour(juce::Colour(primaryText));g.drawRoundedRectangle(rect.toFloat(),3.f,1.5f);}
        }
    }
    struct Hit {const mrs::Clip* item{};const Event* event{};};
    Hit hit(const juce::MouseEvent& e) const{
        if(!expanded||e.y<header||e.x<roll.railWidth())return {};
        const auto lane=laneAt(e.y);
        Hit result;
        for(auto it=roll.contextClips.rbegin();it!=roll.contextClips.rend();++it){
            const auto& c=*it->midi;
            if(e.x<timelineX(c.start)||e.x>=timelineX(c.start+c.length))continue;
            if(!result.item)result.item=&*it;
            for(auto ev=c.articulations.rbegin();ev!=c.articulations.rend();++ev){
                if(ev->lane==lane&&ev->start<c.source_offset+c.length&&ev->start+ev->length>c.source_offset&&
                   e.x>=x(c,ev->start)&&e.x<=blockEnd(c,*ev)+2)return {&*it,&*ev};
            }
        }
        return result;
    }
    int edgeAt(const mrs::MidiClip& c,const Event& ev,int px) const{
        const int a=x(c,ev.start),b=blockEnd(c,ev),zone=std::min(5,(b-a)/3);
        return px>=b-zone?1:px<=a+zone?-1:0;
    }
    void mouseMove(const juce::MouseEvent& e) override{
        const auto [item,ev]=hit(e);
        using Cursor=juce::MouseCursor;
        setMouseCursor(!ev?Cursor::NormalCursor:e.mods.isAltDown()?Cursor::CopyingCursor:
            edgeAt(*item->midi,*ev,e.x)?Cursor::LeftRightResizeCursor:Cursor::DraggingHandCursor);
    }
    bool keyPressed(const juce::KeyPress& k) override{
        if(k.getKeyCode()==juce::KeyPress::escapeKey){cancel();selection.reset();return true;}
        if(original)return true;
        if(!k.getModifiers().isAnyModifierKeyDown()&&(k.isKeyCode('D')||k.isKeyCode(juce::KeyPress::deleteKey)||k.isKeyCode(juce::KeyPress::backspaceKey))){
            const auto* target=midi(selectedClip);
            if(!target)return true;
            const auto& c=*target;
            if(!selection||std::ranges::find(c.articulations,*selection)==c.articulations.end())return true;
            source=owner.project();
            if(!k.isKeyCode('D'))submit(selection,{});
            else{
                auto ev=*selection;ev.start+=ev.length;
                if(ev.start+ev.length<=c.source_offset+c.length)submit({},ev);
            }
            return true;
        }
        return false;
    }
    void mouseDown(const juce::MouseEvent& e) override{
        cancel();source=owner.project();
        const auto* map=binding(*source);
        if(!expanded||!map||e.y<header)return;
        if(isShowing())grabKeyboardFocus();
        active=laneAt(e.y);selection.reset();update();
        if(e.x<roll.railWidth())return;
        const auto [item,found]=hit(e);
        if(!item)return;
        selectedClip=previewClip=item->id;
        const auto& c=*item->midi;
        const bool velocityGesture=e.mods.isCtrlDown()&&e.mods.isShiftDown()&&e.mods.isLeftButtonDown();
        if(found){
            const auto event=*found;
            selection=event;choice=event.row;lengths[choice]=event.length;update();
            if(e.mods.isPopupMenu()){menu(studioPopupOptions(this,e.getScreenPosition()),event);return;}
            if(velocityGesture){
                const auto row=std::ranges::find(map->rows,event.row,&mrs::Articulation::id);
                if(row==map->rows.end()||!row->momentary)return;
                initialVelocity=event.velocity?event.velocity:row->velocity;
                dial.knob.setValue(initialVelocity);
                auto* dialHost=getParentComponent();
                dialHost->addAndMakeVisible(dial);
                dial.setTopLeftPosition(std::clamp(getX()+e.x-42,0,std::max(0,dialHost->getWidth()-dial.getWidth())),
                                        std::max(0,getY()+e.y-dial.getHeight()-18));
                dial.toFront(false);
            }
            copying=e.mods.isAltDown()&&!velocityGesture;
            edge=copying?0:edgeAt(c,event,e.x);
            original=event;grab=e.x-(edge>0?blockEnd(c,event):x(c,event.start));
            return;
        }
        if(velocityGesture||e.mods.isAltDown())return;
        if(choice.empty()||e.mods.isPopupMenu())return;
        const auto at=tick(c,e.x);
        submit({},Event{at,std::min<Tick>(lengths.contains(choice)?lengths.at(choice):mrs::ppq,c.source_offset+c.length-at),choice,active});
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(!original||!e.mouseWasDraggedSinceMouseDown())return;
        const auto* origin=midi(selectedClip);
        if(!origin||source!=owner.project()){cancel();return;}
        previewClip=selectedClip;
        preview=original;
        if(initialVelocity){
            const int v=std::clamp(initialVelocity-e.getDistanceFromDragStartY(),1,127);
            dial.knob.setValue(v);
            if(v!=initialVelocity)preview->velocity=v;
        }else if(edge<0){
            const auto end=original->start+original->length;
            preview->start=std::min(end-1,tick(*origin,e.x-grab,false,e.mods.isShiftDown()));preview->length=end-preview->start;
        }else if(edge>0)preview->length=std::max<Tick>(1,tick(*origin,e.x-grab,true,e.mods.isShiftDown())-original->start);
        else{
            const auto* target=clipAt(e.x-grab);
            if(!target){preview.reset();repaint();return;}
            previewClip=target->id;
            preview->start=tick(*target->midi,e.x-grab);
            preview->lane=laneAt(e.y);
        }
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override{
        const auto old=original,next=preview;
        const bool copy=copying;cancel();
        if(next&&(next!=old||selectedClip!=previewClip)){
            active=next->lane;submit(copy?std::nullopt:old,next,previewClip);
        }
    }
};
}
