#pragma once
#include "PianoRoll.h"

namespace ui {
class ArticulationLane final : public juce::Component,public juce::SettableTooltipClient {
    using Event=mrs::ArticulationEvent;
    using Tick=mrs::Tick;
    Desktop& owner;
    PianoRoll& roll;
    juce::Viewport& view;
    mrs::Id& clipId;
    juce::TextButton fold{juce::String::fromUTF8("− Артикуляции")},assign{juce::String::fromUTF8("Назначить выделенным нотам")};
    bool expanded{true},resizeEnd{};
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
            std::erase_if(events,[&](const Event& e){return e.start==next->start;});
            events.push_back(*next);
        }
        owner.run([&]{owner.app.set_articulations(clipId,std::move(events));roll.sync();});
    }
    void menu(juce::PopupMenu::Options options,Tick at,Tick length,std::optional<Event> old){
        source=owner.project();
        const auto* map=binding(*source);
        if(!map)return;
        juce::PopupMenu popup;
        int choice=0;
        for(const auto& r:map->rows)popup.addColouredItem(++choice,juce::String(r.name)+juce::String::fromUTF8("   ·   ")+juce::String(r.pitch),
            juce::Colour(0xff000000u|r.rgb).brighter(.25f),true,old&&old->row==r.id);
        if(old){popup.addSeparator();popup.addItem(1000,juce::String::fromUTF8("Удалить"));}
        popup.showMenuAsync(options,[safe=juce::Component::SafePointer<ArticulationLane>(this),old,at,length,
            p=source,clip=clipId,map](int result){
            if(!safe||!result||safe->clipId!=clip||p!=safe->owner.project())return;
            safe->source=p;
            if(result==1000)safe->submit(old,{});
            else safe->submit(old,Event{at,length,map->rows.at(static_cast<std::size_t>(result-1)).id});
        });
    }
public:
    ArticulationLane(Desktop& d,PianoRoll& r,juce::Viewport& v,mrs::Id& id):owner(d),roll(r),view(v),clipId(id){
        setComponentID("articulation-lane");
        setTooltip(juce::String::fromUTF8("Щелчок — выбрать артикуляцию. Перетащите метку или правую границу удержания. ПКМ — заменить или удалить."));
        addAndMakeVisible(fold);addAndMakeVisible(assign);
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
            if(first<last)menu(studioPopupOptions(&assign),first,last-first,{});
        };
    }
    int height() const{return !owner.standaloneLive&&binding(*owner.project())&&!clipId.value.empty()?(expanded?62:header):0;}
    void update(){
        if(getHeight()==0)return;
        assign.setEnabled(!roll.selected.empty()&&std::ranges::any_of(roll.clip.notes,[&](const auto& n){return roll.selected.contains(n.id.value)&&roll.noteDisplayed(n);}));
        repaint();
    }
    void resized() override{
        fold.setBounds(0,0,144,header);assign.setBounds(150,0,238,header);assign.setVisible(expanded);
    }
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(studioDialogBackground));
        const auto p=owner.project();const auto* map=binding(*p);
        if(!expanded||!map)return;
        const int left=roll.railWidth(),h=getHeight()-header;
        g.setColour(juce::Colour(secondaryText));g.setFont(HomeDesign::projectPathFont(10.f));
        if(getWidth()>420)g.drawText(juce::String(map->name),402,0,getWidth()-414,header,juce::Justification::centredRight);
        g.reduceClipRegion(left,header,getWidth()-left,h);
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
        for(auto it=events.begin();it!=events.end();++it){
            if(it->start>=roll.clip.source_offset+roll.clip.length)break;
            const auto r=std::ranges::find(map->rows,it->row,&mrs::Articulation::id);
            const bool known=r!=map->rows.end(),moment=known&&r->momentary;
            const auto ink=juce::Colour(known?0xff000000u|r->rgb:secondaryText);
            const int a=x(it->start),next=it+1==events.end()?getWidth():x((it+1)->start);
            const int b=moment?std::max(a+2,x(it->start+it->length)):next;
            if(b<left||a>getWidth())continue;
            g.setColour(ink.withAlpha(moment?.44f:.23f));g.fillRect(a,header,b-a,h);
            g.setColour(ink);g.fillRect(a,header,4,h);
            if(moment){g.fillRect(a,header+h-4,b-a,4);g.fillRect(b-3,header,3,h);}
            const auto start=std::max(a,left)+6;
            const int width=std::max(0,std::min(next,getWidth())-start-3);
            g.setColour(juce::Colour(primaryText));
            g.drawText(known?juce::String(r->name):juce::String("? ")+juce::String(it->row),start,header,width,h,juce::Justification::centredLeft);
        }
    }
    void mouseDown(const juce::MouseEvent& e) override{
        original.reset();preview.reset();source=owner.project();
        const auto* map=binding(*source);
        if(!expanded||!map||e.y<header||e.x<roll.railWidth())return;
        const auto& c=roll.clip;
        for(const auto& event:c.articulations){
            const auto row=std::ranges::find(map->rows,event.row,&mrs::Articulation::id);
            const int a=x(event.start),b=x(event.start+event.length);
            resizeEnd=row!=map->rows.end()&&row->momentary&&std::abs(e.x-b)<=5;
            if(resizeEnd||std::abs(e.x-a)<=6){
                if(e.mods.isPopupMenu())menu(studioPopupOptions(this,e.getScreenPosition()),event.start,event.length,event);
                else{original=event;grab=e.x-(resizeEnd?b:a);}
                return;
            }
        }
        if(e.x<x(c.source_offset)||e.x>=x(c.source_offset+c.length))return;
        auto at=tick(e.x);
        menu(studioPopupOptions(this,e.getScreenPosition()),at,std::min<Tick>(mrs::ppq,c.source_offset+c.length-at),{});
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(!original||!e.mouseWasDraggedSinceMouseDown())return;
        preview=original;
        if(resizeEnd)preview->length=std::max<Tick>(1,tick(e.x-grab,true)-original->start);
        else preview->start=tick(e.x-grab);
        repaint();
    }
    void mouseUp(const juce::MouseEvent& e) override{
        const auto old=original,next=preview;original.reset();preview.reset();repaint();
        if(next)submit(old,next);
        else if(old)menu(studioPopupOptions(this,e.getScreenPosition()),old->start,old->length,old);
    }
};
}
