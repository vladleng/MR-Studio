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
    mrs::Id boundClip;
    std::optional<Event> selection;
    bool expanded{true},resizeEnd{};
    static constexpr int rowH=30;
    int visibleRows() const{return std::min(3,roll.clip.articulation_lanes);}
    void focusLane(int lane){
        active=std::clamp(lane,0,roll.clip.articulation_lanes-1);
        firstLane=std::clamp(firstLane,std::max(0,active-visibleRows()+1),std::min(active,roll.clip.articulation_lanes-visibleRows()));
    }
    void changeCount(int delta){
        const auto& c=roll.clip;
        if(!clipId.value.size()||c.articulation_lanes+delta<1||c.articulation_lanes+delta>mrs::max_articulation_lanes)return;
        if(delta<0&&std::ranges::any_of(c.articulations,[&](const Event& ev){return ev.lane==active;}))return;
        auto events=c.articulations;
        if(delta<0)for(auto& ev:events)if(ev.lane>active)--ev.lane;
        int count=c.articulation_lanes+delta;
        owner.run([&]{
            owner.app.set_articulations(clipId,std::move(events),count);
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
    int x(Tick t) const{
        return juce::roundToInt(roll.timelineX(t-roll.clip.source_offset+roll.clip.start))-view.getViewPositionX();
    }
    Tick tick(int px,bool end=false) const{
        const auto& c=roll.clip;
        auto raw=static_cast<Tick>(std::llround((px+view.getViewPositionX()-roll.railWidth())/roll.beatWidth*mrs::ppq));
        if(roll.snapGrid)raw=roll.gridSpec.snap(raw);
        return c.source_offset+std::clamp<Tick>(raw-c.start,0,c.length-(end?0:1));
    }
    void submit(std::optional<Event> old,std::optional<Event> next){
        if(!source||source!=owner.project())return;
        auto events=roll.clip.articulations;
        if(old)std::erase(events,*old);
        if(next){
            if(old&&std::ranges::any_of(events,[&](const Event& e){return e.lane==next->lane&&e.start==next->start;}))return;
            std::erase_if(events,[&](const Event& e){return e.lane==next->lane&&e.start==next->start;});
            events.push_back(*next);
        }
        owner.run([&]{owner.app.set_articulations(clipId,std::move(events));selection=next;roll.sync();});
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
        if(old){popup.addSeparator();popup.addItem(1000,artText("Удалить блок"));}
        popup.showMenuAsync(options,[safe=juce::Component::SafePointer<ArticulationLane>(this),old,
            p=source,clip=clipId,map](int result){
            if(!safe||!result||safe->clipId!=clip||p!=safe->owner.project())return;
            safe->source=p;
            if(result==1000){safe->submit(old,{});return;}
            safe->choice=map->rows.at(static_cast<std::size_t>(result-1)).id;
            if(old){auto changed=*old;changed.row=safe->choice;safe->submit(old,changed);}
            safe->update();
        });
    }
    int laneAt(int y) const{return std::clamp(firstLane+(y-header)/rowH,0,roll.clip.articulation_lanes-1);}
    int blockEnd(const Event& ev) const{return std::max(x(ev.start)+7,x(ev.start+ev.length));}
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
        if(expanded&&roll.clip.articulation_lanes>visibleRows()&&w.deltaY!=0){
            firstLane=std::clamp(firstLane+(w.deltaY<0?1:-1),0,roll.clip.articulation_lanes-visibleRows());
            active=std::clamp(active,firstLane,firstLane+visibleRows()-1);update();
        }else juce::Component::mouseWheelMove(e,w);
    }
    ArticulationLane(Desktop& d,PianoRoll& r,juce::Viewport& v,mrs::Id& id):owner(d),roll(r),view(v),clipId(id){
        setComponentID("articulation-lane");
        setTooltip(artText("Щелчок — поставить блок, ПКМ — заменить или удалить. Перетащите блок или правый край."));
        addAndMakeVisible(fold);addAndMakeVisible(assign);addAndMakeVisible(plus);addAndMakeVisible(minus);
        plus.setComponentID("art-add-lane");minus.setComponentID("art-remove-lane");
        plus.setTooltip(artText("Добавить ряд"));minus.setTooltip(artText("Удалить выбранный пустой ряд"));
        plus.onClick=[this]{changeCount(1);};minus.onClick=[this]{changeCount(-1);};
        fold.onClick=[this]{
            expanded=!expanded;fold.setButtonText(expanded?juce::String::fromUTF8("− Артикуляции"):juce::String::fromUTF8("+ Артикуляции"));
            getParentComponent()->resized();
        };
        assign.onClick=[this]{
            const auto& c=roll.clip;
            Tick first=c.source_offset+c.length,last=c.source_offset;
            for(const auto& n:c.notes)if(roll.selected.contains(n.id.value)&&roll.noteDisplayed(n)){
                first=std::min(first,std::max(n.start,c.source_offset));
                last=std::max(last,std::min(n.start+n.length,c.source_offset+c.length));
            }
            if(first<last&&!choice.empty()){
                source=owner.project();submit({},Event{first,last-first,choice,active});
            }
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
        if(boundClip!=clipId){boundClip=clipId;active=firstLane=0;selection.reset();choice.clear();}
        if(!map){variation.setButtonText(artText("Выберите карту"));variation.removeColour(juce::TextButton::buttonColourId);return;}
        focusLane(active);
        auto current=std::ranges::find(map->rows,choice,&mrs::Articulation::id);
        if(current==map->rows.end())current=std::ranges::find(map->rows,map->default_id,&mrs::Articulation::id);
        if(current==map->rows.end())current=map->rows.begin();
        choice=current->id;
        variation.setButtonText(juce::String(current->name)+"  "+juce::String(current->pitch)+artText(" ▾"));
        variation.setColour(juce::TextButton::buttonColourId,juce::Colour(0xff000000u|current->rgb).darker(.6f));
        plus.setEnabled(roll.clip.articulation_lanes<mrs::max_articulation_lanes);
        minus.setEnabled(roll.clip.articulation_lanes>1&&!std::ranges::any_of(roll.clip.articulations,[&](const Event& ev){return ev.lane==active;}));
        assign.setEnabled(!roll.selected.empty()&&std::ranges::any_of(roll.clip.notes,[&](const auto& n){return roll.selected.contains(n.id.value)&&roll.noteDisplayed(n);}));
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
        if(getWidth()>460)g.drawText(juce::String(map->name)+"   "+juce::String(active+1)+" / "+juce::String(roll.clip.articulation_lanes),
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
            g.drawVerticalLine(x(t+roll.clip.source_offset-roll.clip.start),static_cast<float>(header),static_cast<float>(getHeight()));
        }
        std::vector<Event> changed;
        if(original&&preview){
            auto& events=changed;
            events=roll.clip.articulations;
            std::erase(events,*original);events.push_back(*preview);
            std::ranges::sort(events,{},&Event::start);
        }
        const auto& events=preview?changed:roll.clip.articulations;
        g.setFont(HomeDesign::projectPathFont(10.f));
        std::array<int,mrs::max_articulation_lanes> boundary;
        boundary.fill(getWidth());
        for(auto it=events.rbegin();it!=events.rend();++it){
            if(it->start>=roll.clip.source_offset+roll.clip.length||it->lane<firstLane||it->lane>=firstLane+visibleRows())continue;
            const auto r=std::ranges::find(map->rows,it->row,&mrs::Articulation::id);
            const bool known=r!=map->rows.end(),moment=known&&r->momentary;
            const auto ink=juce::Colour(known?0xff000000u|r->rgb:secondaryText);
            const int a=x(it->start),y=header+(it->lane-firstLane)*rowH;
            const int next=std::exchange(boundary[static_cast<std::size_t>(it->lane)],a);
            const int b=std::min(next,blockEnd(*it));
            if(a>getWidth()||next<left)continue;
            if(!moment){g.setColour(ink.withAlpha(.22f));g.fillRect(a,y,next-a,rowH-1);}
            if(b<=left||b<=a)continue;
            auto rect=juce::Rectangle<int>(a,y+2,std::max(1,b-a-1),rowH-5);
            g.setColour(ink);g.fillRoundedRectangle(rect.toFloat(),3.f);
            g.setColour(ink.contrasting());g.setFont(HomeDesign::projectPathFont(10.f));
            g.drawText(known?juce::String(r->name):juce::String("? ")+juce::String(it->row),rect.reduced(5,0),juce::Justification::centredLeft);
            if(!moment)g.fillRect(a+2,y+5,2,rowH-11);
            if(b-a>14)g.fillRect(b-5,y+8,2,rowH-17);
            if(selection==*it||preview==*it){g.setColour(juce::Colour(primaryText));g.drawRoundedRectangle(rect.toFloat(),3.f,1.5f);}
        }
    }
    void mouseDown(const juce::MouseEvent& e) override{
        original.reset();preview.reset();source=owner.project();
        if(!expanded||!binding(*source)||e.y<header)return;
        active=laneAt(e.y);selection.reset();update();
        if(e.x<roll.railWidth())return;
        const auto& c=roll.clip;
        for(auto it=c.articulations.rbegin();it!=c.articulations.rend();++it){
            const auto& event=*it;
            if(event.lane!=active||event.start>=c.source_offset+c.length)continue;
            const int a=x(event.start),b=blockEnd(event);
            if(e.x<a||e.x>b+2)continue;
            selection=event;choice=event.row;update();
            resizeEnd=e.x>=b-5&&e.x>a+2;
            if(e.mods.isPopupMenu())menu(studioPopupOptions(this,e.getScreenPosition()),event);
            else{original=event;grab=e.x-(resizeEnd?b:a);}
            return;
        }
        if(e.x<x(c.source_offset)||e.x>=x(c.source_offset+c.length)||choice.empty()||e.mods.isPopupMenu())return;
        const auto at=tick(e.x);
        submit({},Event{at,std::min<Tick>(mrs::ppq,c.source_offset+c.length-at),choice,active});
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(!original||!e.mouseWasDraggedSinceMouseDown())return;
        preview=original;
        if(resizeEnd)preview->length=std::max<Tick>(1,tick(e.x-grab,true)-original->start);
        else{
            preview->start=tick(e.x-grab);
            preview->lane=laneAt(e.y);
        }
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override{
        const auto old=original,next=preview;original.reset();preview.reset();repaint();
        if(next){active=next->lane;submit(old,next);}
    }
};
}
