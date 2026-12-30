#pragma once
#include "Desktop.h"
#include "AutomationSweep.h"
#include "NoteGrid.h"
#include "MusicalDuplicate.h"
#include <mrs/arrangement.hpp>
#include <mrs/automation_write.hpp>

namespace ui {
struct ClipParameterChoice {
    mrs::AutomationKey key;
    juce::String group,name;
    std::uint32_t steps{};
};
inline std::vector<ClipParameterChoice> clipParameterChoices(Desktop& owner,const mrs::Id& id){
    const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
    if(c==p->clips.end())return {};
    const auto t=std::ranges::find(p->tracks,c->track,&mrs::Track::id);
    if(t==p->tracks.end())return {};
    std::vector<ClipParameterChoice> choices;
    int index=0;
    for(const auto& fx:t->inserts){
        ++index;
        const auto label=fx.plugin_name.empty()?std::string(fx.kind==mrs::InsertKind::gain?"Gain":fx.kind==mrs::InsertKind::reverb?"MR Reverb":fx.kind==mrs::InsertKind::channel_eq?"Channel EQ":fx.kind==mrs::InsertKind::mr_strip?"MR Strip":fx.kind==mrs::InsertKind::rig?"MR Rig":"Effect"):fx.plugin_name;
        const auto group=juce::String(index)+". "+juce::String::fromUTF8(label.c_str());
        // The host catalogue supplies stable parameter IDs and real display names.
        for(const auto& info:owner.app.plugin_parameters(t->id,fx.id)){
            if(info.hidden||!info.automatable||info.maximum<=info.minimum)continue;
            juce::String name=juce::String::fromUTF8(info.name.c_str());
            if(info.midi_cc>=0)name="CC"+juce::String(info.midi_cc)+" "+name;
            choices.push_back({{mrs::TrackAutomationTarget::plugin,fx.id,info.id},group,name,info.steps});
        }
    }
    for(const auto& lane:c->automation)
        if(std::ranges::none_of(choices,[&](const auto& v){return v.key==lane.target;}))
            choices.push_back({lane.target,"Unavailable","Parameter "+juce::String(juce::int64(lane.target.parameter)),lane.steps});
    return choices;
}
class ClipPluginAutomationPanel final : public juce::Component,private juce::Timer {
public:
    explicit ClipPluginAutomationPanel(Desktop& d):owner(d){
        setName("Clip plugin automation");setComponentID("clip-plugin-automation");
        setWantsKeyboardFocus(true);startTimerHz(15);
    }
    void select(mrs::Id clip,mrs::AutomationKey key,std::uint32_t steps){
        cancel();id=std::move(clip);selectedKey=std::move(key);activeRegion.reset();selection.clear();
        const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
        if(c==p->clips.end())return;
        auto at=std::ranges::find(c->automation,*selectedKey,&mrs::TrackAutomationLane::target);
        if(at==c->automation.end()){
            mrs::TrackAutomationLane fresh;fresh.target=*selectedKey;fresh.steps=steps;
            owner.app.set_clip_plugin_automation(id,std::move(fresh));
        }
        auto prefs=owner.app.clip_automation_preferences()[id.value];prefs.plugin_selected=selectedKey;
        owner.app.set_clip_automation_preferences(id,std::move(prefs));reload(true);repaint();
    }
    void displayExisting(mrs::Id clip,mrs::AutomationKey key){
        if(id==clip&&selectedKey==key)return;
        cancel();id=std::move(clip);selectedKey=std::move(key);activeRegion.reset();selection.clear();reload(true);
    }
    void setOverlay(bool value){overlay=value;repaint();}
    void setBlocked(juce::Rectangle<int> r){blocked=r;repaint();}
    void setCutBoundary(float y){cutBoundary=y;}
    void setMapping(std::function<float(mrs::Tick)> toX,std::function<mrs::Tick(float)> toTick){
        mapX=std::move(toX);mapTick=std::move(toTick);
    }
    std::function<void(juce::Point<int>)> onMenu;
    bool hitTest(int x,int y) override {
        if(overlay&&(owner.knifeMode||blocked.contains(x,y)||!area().contains(float(x),float(y))))return false;
        if(overlay&&float(y)<cutBoundary&&!juce::ModifierKeys::getCurrentModifiers().isAnyModifierKeyDown()
           &&!curveHit({float(x),float(y)}))return false;
        return juce::Component::hitTest(x,y);
    }
    void clear(){cancel();selectedKey.reset();activeRegion.reset();selection.clear();setVisible(false);}
    bool selected()const{return selectedKey.has_value();}
    bool drawsClip(const mrs::Id& clip,const mrs::AutomationKey& key)const{return overlay&&isVisible()&&id==clip&&selectedKey==key;}
    void setTimeView(double start,double duration,int left=0,int right=16){
        first=start;length=duration;rail=left;inset=right;repaint();
    }
    void setGrid(NoteGridSpec spec,bool snap){grid=spec;snapping=snap;}
    std::function<void(const juce::MouseEvent&,const juce::MouseWheelDetails&)> wheel;
    void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w) override {if(wheel){cancel();wheel(e,w);}}
    void cancel(){if(gesture){lane=baseline;gesture=false;if(anchor)selection=dragSelection;}box=false;repaint();}
    void paint(juce::Graphics& g) override{
        if(!overlay)g.fillAll(juce::Colour(surface));
        const auto plot=area();if(plot.isEmpty()||!selectedKey)return;
        g.setColour(juce::Colour(secondaryText));g.setFont(Theme::channelFont());
        if(!overlay)g.drawText(title,getLocalBounds().removeFromTop(20),juce::Justification::centred);
        if(!overlay)for(int i=0;i<5;++i){
            const auto y=plot.getY()+plot.getHeight()*i/4;
            g.setColour(juce::Colour(menuBorder));g.drawHorizontalLine(int(y),plot.getX(),plot.getRight());
            g.setColour(juce::Colour(secondaryText));g.drawText(juce::String(100-25*i),0,int(y)-7,std::max(30,rail-4),14,juce::Justification::centredRight);
        }
        g.saveState();g.reduceClipRegion(plot.expanded(4).toNearestInt());if(overlay)g.excludeClipRegion(blocked);
        if(!lane.clip_regions.empty())for(std::size_t i=0;i<lane.clip_regions.size();++i){
            if(activeRegion==i)continue;
            const auto& region=lane.clip_regions[i];if(region.points.empty())continue;
            const auto a=std::max(clipBegin,region.begin),b=std::min(clipEnd,region.end);if(a>=b)continue;
            mrs::TrackAutomationLane curveLane;curveLane.target=lane.target;curveLane.steps=lane.steps;curveLane.points=region.points;
            g.setColour(juce::Colour(0xff000000u|lane.color).withAlpha(region.read&&lane.read?.7f:.3f));
            juce::Path path;
            for(int j=0;j<=96;++j){const auto t=a+static_cast<mrs::Tick>(std::llround(double(b-a)*j/96));
                const auto pos=point({t,mrs::desktop::envelope_value(curveLane,t,curveLane.points.front().value)});
                if(j==0)path.startNewSubPath(pos);else path.lineTo(pos);}
            g.strokePath(path,juce::PathStrokeType(1.3f));
            for(const auto& item:region.points)if(item.tick>=a&&item.tick<=b){auto pos=point(item);g.fillEllipse(pos.x-2.f,pos.y-2.f,4,4);}
        }
        if(activeRegion){
            const auto x0=point({visibleBegin,0}).x,x1=point({visibleEnd,0}).x;
            g.reduceClipRegion(juce::Rectangle<float>{x0,plot.getY()-4,x1-x0,plot.getHeight()+8}.toNearestInt());
        }
        g.setColour(juce::Colour(0xff000000u|lane.color).withAlpha(lane.read?1.f:.35f));
        // The active overlay replaces the static curve, including its constant
        // extension to the visible source boundaries (also for a single point).
        if(!lane.points.empty()){
            const auto& a=lane.points.front();const auto& b=lane.points.back();
            if(visibleBegin<a.tick)g.drawLine(juce::Line<float>{point({visibleBegin,a.value}),point(a)},1.3f);
            if(visibleEnd>b.tick)g.drawLine(juce::Line<float>{point(b),point({visibleEnd,b.value})},1.3f);
        }
        for(std::size_t i=1;i<lane.points.size();++i){
            const auto a=lane.points[i-1],b=lane.points[i];const auto left=point(a),right=point(b);
            if(right.x<plot.getX()||left.x>plot.getRight())continue;
            if(lane.steps){g.drawLine(left.x,left.y,right.x,left.y,1.3f);g.drawLine(right.x,left.y,right.x,right.y,1.3f);}
            else{
                juce::Path path;const int count=std::clamp(int(right.x-left.x),2,200);
                for(int j=0;j<=count;++j){const auto t=double(j)/count;
                    const float x=left.x+(right.x-left.x)*float(t);
                    const auto v=mrs::track_automation_curve(lane.target.kind,a.value,b.value,a.bend,t,a.control_x);
                    const float y=plot.getBottom()-static_cast<float>(v)*plot.getHeight();
                    if(j==0)path.startNewSubPath(x,y);else path.lineTo(x,y);
                }g.strokePath(path,juce::PathStrokeType(1.3f));
            }
        }
        for(const auto& item:lane.points){
            const auto pos=point(item);
            if(item.tick<visibleBegin||item.tick>visibleEnd||!plot.expanded(3).contains(pos))continue;
            g.setColour(selection.contains(item.tick)?juce::Colours::white:juce::Colour(0xff000000u|lane.color));
            g.fillEllipse(pos.x-3.5f,pos.y-3.5f,7,7);
            if(gesture&&selection.contains(item.tick)){
                drawAutomationValue(g,getLocalBounds(),pos,juce::String(item.value*100,1)+"%");
            }
        }
        if(box){g.setColour(juce::Colours::skyblue.withAlpha(.12f));g.fillRect(selectionBox);g.setColour(juce::Colours::skyblue);g.drawRect(selectionBox,1.f);}
        g.restoreState();
    }
    void mouseDown(const juce::MouseEvent& e) override{
        if(e.mods.isPopupMenu()){if(onMenu)onMenu(e.getScreenPosition());else menu(e.getScreenPosition());return;}
        if(!selectedKey||!e.mods.isLeftButtonDown()||!area().expanded(3).contains(e.position))return;
        if(owner.app.recording()||owner.app.engine()->state().playback==mrs::PlaybackState::playing)return;
        grabKeyboardFocus();reload();if(!lane.clip_regions.empty())chooseRegion(rawAt(e.position.x));baseline=lane;origin=e.position;gesture=true;box=false;anchor.reset();curve.reset();changed=false;
        for(const auto& item:lane.points)if(item.tick>=visibleBegin&&item.tick<=visibleEnd&&point(item).getDistanceFrom(origin)<8.f){
            if(e.getNumberOfClicks()>1){const auto removed=item.tick;std::erase_if(lane.points,[&](const auto& v){return v.tick==removed;});selection.clear();commit();return;}
            if(e.mods.isCtrlDown()||e.mods.isShiftDown()){if(selection.contains(item.tick))selection.erase(item.tick);else selection.insert(item.tick);}
            else if(!selection.contains(item.tick))selection={item.tick};
            if(selection.contains(item.tick))anchor=item;
            dragSelection=selection;
            repaint();return;
        }
        if(e.mods.isCtrlDown()&&!lane.steps)for(std::size_t i=1;i<lane.points.size();++i){
            const auto left=point(lane.points[i-1]),right=point(lane.points[i]);
            if(origin.x<=left.x||origin.x>=right.x)continue;
            const auto t=(origin.x-left.x)/(right.x-left.x);const auto& a=lane.points[i-1];const auto& b=lane.points[i];
            const auto y=area().getBottom()-static_cast<float>(mrs::track_automation_curve(lane.target.kind,a.value,b.value,a.bend,t,a.control_x))*area().getHeight();
            if(std::abs(y-origin.y)<8){curve=i-1;return;}
        }
        initial=e.mods.isCtrlDown()?selection:std::set<mrs::Tick>{};selection=initial;
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(!gesture)return;
        const auto delta=e.position-origin;
        if(!anchor&&!curve){
            if(delta.getDistanceFromOrigin()<4&&!box)return;
            box=true;selectionBox=juce::Rectangle<float>(origin,e.position).getIntersection(area());selection=initial;
            for(const auto& item:lane.points)if(item.tick>=visibleBegin&&item.tick<=visibleEnd&&selectionBox.contains(point(item)))selection.insert(item.tick);
            repaint();return;
        }
        lane=baseline;
        if(curve){
            auto& a=lane.points[*curve];const auto& b=lane.points[*curve+1];const auto dx=point(b).x-point(a).x;
            if(dx>0){const auto t=(origin.x-point(a).x)/dx;
                const auto bend=dragAutomationBend(a.value,b.value,mrs::track_automation_curve(lane.target.kind,a.value,b.value,a.bend,t,a.control_x),a.control_x,t,delta.x/dx,-delta.y/area().getHeight());
                a.control_x=bend.x;a.bend=bend.depth;changed=true;}
        }else if(anchor){
            auto moved=*anchor;const auto dest=point(*anchor)+delta;
            const auto tick=at(dest.x);const auto value=valueAt(dest.y);
            auto dt=tick-anchor->tick;auto dv=double(value-anchor->value);
            for(const auto& item:baseline.points)if(dragSelection.contains(item.tick)){
                dt=std::clamp(dt,visibleBegin-item.tick,visibleEnd-item.tick);
                dv=std::clamp(dv,-double(item.value),1.-item.value);
            }
            if(dragSelection.size()==1){moved.tick+=dt;moved.value=static_cast<float>(moved.value+dv);sweepTrackAutomation(lane.points,*anchor,moved);selection={moved.tick};}
            else {std::vector<mrs::TrackAutomationPoint> group;for(const auto& item:baseline.points)if(dragSelection.contains(item.tick))group.push_back(item);
                selection=placeTrackAutomationGroup(lane.points,group,mrs::TrackAutomationTarget::plugin,lane.steps,dt,dv,false);}
            changed=lane!=baseline;
        }
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override{
        if(!gesture)return;
        if(box){box=false;gesture=false;repaint();return;}
        if(!anchor&&!curve){mrs::TrackAutomationPoint value{at(origin.x),valueAt(origin.y)};
            std::erase_if(lane.points,[&](const auto& p){return p.tick==value.tick;});lane.points.push_back(value);
            std::ranges::sort(lane.points,{},&mrs::TrackAutomationPoint::tick);selection={value.tick};changed=true;}
        if(changed)commit();else {gesture=false;repaint();}
    }
    bool keyPressed(const juce::KeyPress& k) override{
        if(!selectedKey)return false;
        if(k==juce::KeyPress::escapeKey){cancel();return true;}
        if(k==juce::KeyPress::backspaceKey||k==juce::KeyPress::deleteKey){
            reload();std::erase_if(lane.points,[&](const auto& p){return selection.contains(p.tick);});selection.clear();commit();return true;
        }
        if(k.getModifiers().isCtrlDown()&&(k.getKeyCode()=='C'||k.getKeyCode()=='c')){
            reload();clipboard.clear();for(const auto& p:lane.points)if(selection.contains(p.tick))clipboard.push_back(p);return true;
        }
        const bool paste=k.getModifiers().isCtrlDown()&&(k.getKeyCode()=='V'||k.getKeyCode()=='v');
        const bool duplicate=!k.getModifiers().isAnyModifierKeyDown()&&(k.getKeyCode()=='D'||k.getKeyCode()=='d');
        if(paste||duplicate){
            reload();std::vector<mrs::TrackAutomationPoint> group;
            if(paste)group=clipboard;else for(const auto& p:lane.points)if(selection.contains(p.tick))group.push_back(p);
            if(group.empty())return true;
            const auto firstPoint=group.front().tick,lastPoint=group.back().tick;
            mrs::Tick delta{};
            if(paste){
                const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
                if(c==p->clips.end())return true;
                const mrs::Timeline time(p->time,p->sample_rate);
                const auto sample=static_cast<mrs::Sample>(owner.visualSample());
                const auto source=midi?time.to_ticks(sample)-offset:visibleBegin+sample-c->start;
                delta=std::clamp(source,visibleBegin,visibleEnd)-firstPoint;
            }else if(midi){
                const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
                delta=musicalDuplicateDelta(time,firstPoint+offset,lastPoint+offset+1,group.size(),nextNoteGridDelta(grid,firstPoint+offset));
            }else delta=std::max<mrs::Tick>(1,lastPoint-firstPoint+1);
            if(firstPoint+delta<visibleBegin||lastPoint+delta>visibleEnd)return true;
            const auto next=placeTrackAutomationGroup(lane.points,group,mrs::TrackAutomationTarget::plugin,lane.steps,delta,0,true,paste);
            if(!next.empty()){selection=next;commit();}
            return true;
        }
        return owner.workspaceShortcut(k);
    }
private:
    bool curveHit(juce::Point<float> pos)const{
        const auto hit=[&](const auto& points,mrs::Tick lo,mrs::Tick hi){
            if(points.empty()||lo>=hi||pos.x<point({lo,0}).x-7||pos.x>point({hi,0}).x+7)return false;
            for(const auto& item:points)if(item.tick>=lo&&item.tick<=hi&&point(item).getDistanceFrom(pos)<8.f)return true;
            const auto right=std::upper_bound(points.begin(),points.end(),pos.x,[&](float x,const auto& item){return x<point(item).x;});
            float value{};
            if(right==points.begin())value=right->value;
            else if(right==points.end())value=points.back().value;
            else{
                const auto& a=*(right-1);const auto& b=*right;const auto pa=point(a),pb=point(b);
                if(lane.steps&&std::abs(pos.x-pb.x)<7.f&&pos.y>=std::min(pa.y,pb.y)-7.f&&pos.y<=std::max(pa.y,pb.y)+7.f)return true;
                const auto fraction=pb.x>pa.x?std::clamp((pos.x-pa.x)/(pb.x-pa.x),0.f,1.f):0.f;
                value=lane.steps?a.value:static_cast<float>(mrs::track_automation_curve(lane.target.kind,a.value,b.value,a.bend,fraction,a.control_x));
            }
            return std::abs(pos.y-(area().getBottom()-value*area().getHeight()))<7.f;
        };
        if(lane.clip_regions.empty())return hit(lane.points,visibleBegin,visibleEnd);
        for(std::size_t i=0;i<lane.clip_regions.size();++i){const auto& region=lane.clip_regions[i];
            if(hit(activeRegion==i?lane.points:region.points,std::max(clipBegin,region.begin),std::min(clipEnd,region.end)))return true;}
        return false;
    }
    juce::Rectangle<float> area() const{if(overlay)return getLocalBounds().toFloat();return getLocalBounds().toFloat().withTrimmedTop(22).withTrimmedBottom(8).withTrimmedLeft(float(std::max(36,rail))).withTrimmedRight(float(inset));}
    juce::Point<float> point(const mrs::TrackAutomationPoint& p)const{
        auto r=area();return {mapX?mapX(p.tick):r.getX()+float((p.tick-first)/std::max(1.,length))*r.getWidth(),r.getBottom()-p.value*r.getHeight()};}
    mrs::Tick rawAt(float x)const{
        if(mapTick)return std::clamp(mapTick(x),clipBegin,clipEnd);
        const auto r=area();auto t=static_cast<mrs::Tick>(std::llround(first+double((x-r.getX())/std::max(1.f,r.getWidth()))*length));
        if(snapping&&midi)t=grid.snap(t+offset)-offset;
        return std::clamp(t,clipBegin,clipEnd);}
    mrs::Tick at(float x)const{return std::clamp(rawAt(x),visibleBegin,visibleEnd);}
    void activateRegion(std::size_t index){
        activeRegion=index;const auto& region=lane.clip_regions[index];
        lane.points=region.points;visibleBegin=std::max(clipBegin,region.begin);visibleEnd=std::min(clipEnd,region.end);
    }
    void chooseRegion(mrs::Tick t){
        std::optional<std::size_t> chosen;
        for(std::size_t i=0;i<lane.clip_regions.size();++i){const auto& region=lane.clip_regions[i];
            if(region.begin<=t&&t<region.end&&(!chosen||region.begin>=lane.clip_regions[*chosen].begin))chosen=i;}
        if(!chosen){
            auto begin=clipBegin,end=clipEnd;
            for(const auto& region:lane.clip_regions){
                if(region.end<=t)begin=std::max(begin,region.end);
                if(region.begin>t)end=std::min(end,region.begin);
            }
            if(begin>=end)return;
            lane.clip_regions.push_back({begin,end,true,{}});chosen=lane.clip_regions.size()-1;
        }
        if(activeRegion!=chosen)selection.clear();activateRegion(*chosen);
    }
    float valueAt(float y)const{auto v=std::clamp(double((area().getBottom()-y)/std::max(1.f,area().getHeight())),0.,1.);if(lane.steps)v=std::round(v*lane.steps)/lane.steps;return float(v);}
    void reload(bool updateTitle=false){
        if(!selectedKey)return;
        const auto p=owner.project();const auto c=std::ranges::find(p->clips,id,&mrs::Clip::id);
        if(c==p->clips.end()){clear();return;}
        const auto found=std::ranges::find(c->automation,*selectedKey,&mrs::TrackAutomationLane::target);
        if(found==c->automation.end()){clear();return;}
        lane=owner.app.clip_plugin_automation_preview(id,*selectedKey).value_or(*found);midi=c->midi.has_value();offset=midi?c->midi->start-c->midi->source_offset:0;
        visibleBegin=midi?c->midi->source_offset:c->source_offset+ (c->stretch?mrs::Sample(std::llround(c->stretch->window_begin)):0);
        visibleEnd=midi?visibleBegin+c->midi->length:c->source_offset+(c->stretch?mrs::Sample(std::llround(c->stretch->window_end)):c->length);
        clipBegin=visibleBegin;clipEnd=visibleEnd;
        if(!lane.clip_regions.empty()){
            if(!activeRegion||*activeRegion>=lane.clip_regions.size()||lane.clip_regions[*activeRegion].end<=clipBegin||lane.clip_regions[*activeRegion].begin>=clipEnd){
                activeRegion.reset();
                for(std::size_t i=0;i<lane.clip_regions.size();++i)if(lane.clip_regions[i].begin<clipEnd&&lane.clip_regions[i].end>clipBegin){activeRegion=i;break;}
            }
            if(activeRegion)activateRegion(*activeRegion);
        }else activeRegion.reset();
        std::erase_if(selection,[&](auto tick){return std::ranges::find(lane.points,tick,&mrs::TrackAutomationPoint::tick)==lane.points.end();});
        if(updateTitle){const auto choices=clipParameterChoices(owner,id);const auto target=std::ranges::find(choices,*selectedKey,&ClipParameterChoice::key);title=target==choices.end()?"Unavailable parameter":target->name;}
    }
    void menu(juce::Point<int> position){
        if(!selectedKey)return;juce::PopupMenu popup;popup.setLookAndFeel(&owner.theme);
        constexpr const char* names[]{"Off","Read","Touch","Latch","Write"};
        const auto key=*selectedKey;const auto mode=owner.app.clip_plugin_automation_mode(id,key);
        for(int i=0;i<5;++i)popup.addItem(i+1,names[i],true,static_cast<int>(mode)==i);
        const auto mapping=owner.app.temporary_clip_plugin_cc_label(id,key);
        popup.addSeparator();popup.addItem(10,mapping.empty()?juce::String("Temporary MIDI Learn"):"MIDI Learn: "+juce::String::fromUTF8(mapping.c_str()));popup.addItem(11,"Remove temporary MIDI assignment",!mapping.empty());
        auto color=std::make_shared<std::uint32_t>(lane.color);auto palette=std::make_unique<MenuColourPalette>(owner.theme,*color,color,true,owner.assetSkin()!=nullptr);
        popup.addCustomItem(12,std::move(palette),nullptr,"Automation color");
        juce::Component::SafePointer<ClipPluginAutomationPanel> safe(this);const auto clip=id;const auto store=owner.app.services().projects;
        popup.showMenuAsync(studioPopupOptions(nullptr,position),[safe,clip,store,key,color](int result){if(!safe||!result||safe->id!=clip||safe->selectedKey!=key||safe->owner.app.services().projects!=store)return;
            safe->owner.run([&]{if(result>=1&&result<=5)safe->owner.app.set_clip_plugin_automation_mode(clip,key,static_cast<mrs::desktop::AutomationMode>(result-1));
                else if(result==10)safe->owner.app.learn_clip_plugin_automation(clip,key);
                else if(result==11)safe->owner.app.clear_temporary_cc();
                else if(result==12){safe->lane.color=*color;safe->commit();}
                safe->owner.refresh();});if(safe){safe->reload();safe->repaint();}
        });
    }
    void commit(){gesture=false;box=false;auto committed=lane;
        if(activeRegion&&*activeRegion<committed.clip_regions.size()){committed.clip_regions[*activeRegion].points=committed.points;committed.points.clear();}
        owner.run([&]{owner.app.set_clip_plugin_automation(id,std::move(committed));owner.refresh();});reload();repaint();}
    void timerCallback()override{if(isShowing()&&!gesture){reload();repaint();}}
    Desktop& owner;mrs::Id id;std::optional<mrs::AutomationKey> selectedKey;
    mrs::TrackAutomationLane lane,baseline;std::optional<mrs::TrackAutomationPoint> anchor;std::optional<std::size_t> curve,activeRegion;
    std::set<mrs::Tick> selection,initial,dragSelection;std::vector<mrs::TrackAutomationPoint> clipboard;juce::Rectangle<float> selectionBox;juce::Point<float> origin;
    juce::String title;double first{},length{1};int rail{},inset{16};mrs::Tick visibleBegin{},visibleEnd{},offset{},clipBegin{},clipEnd{};NoteGridSpec grid{};
    bool snapping{},midi{},gesture{},box{},changed{},overlay{};juce::Rectangle<int> blocked;float cutBoundary{};
    std::function<float(mrs::Tick)> mapX;std::function<mrs::Tick(float)> mapTick;
};
}
