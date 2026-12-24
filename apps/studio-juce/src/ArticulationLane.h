#pragma once
#include "ArticulationEditor.h"

namespace ui {
class ArticulationLane final : public juce::Component,public juce::SettableTooltipClient {
    friend void articulationSmoke();
    friend void noteGridSmoke();
    using Event=mrs::ArticulationEvent;
    using Tick=mrs::Tick;
    Desktop& owner;
    PianoRoll& roll;
    juce::Viewport& view;
    mrs::Id& clipId;
    juce::TextButton fold{juce::String::fromUTF8("− Артикуляции")};
    ArticulationPicker picker{owner};
    juce::TextButton edit{"..."},variation,plus{"+"},minus{"-"};
    int active{},firstLane{};
    struct LaneChoice {
        std::string row;
        std::unordered_map<std::string,Tick> lengths;
        std::unordered_map<std::string,int> velocities;
    };
    std::vector<LaneChoice> choices;
    LaneChoice& laneChoice(int lane){
        if(static_cast<int>(choices.size())<=lane)choices.resize(lane+1);
        return choices[lane];
    }
    std::string& choice(){return laneChoice(active).row;}
    void remember(const Event& event,bool duration=true){
        auto& state=laneChoice(event.lane);
        if(duration)state.lengths[event.row]=event.length;
        // Zero deliberately keeps the map's velocity instead of freezing its value.
        state.velocities[event.row]=event.velocity;
    }
    juce::TextEditor label;
    int editing{-1},requestedRows{3},availableRows{1},resizeOrigin{},resizeRows{};
    bool resizing{},boxing{};
    std::optional<juce::Point<int>> anchor;
    juce::Rectangle<int> box;
    struct Pick {mrs::Id clip; Event event;};
    std::vector<Pick> group;
    // The model guarantees one event per (clip, tick, lane).
    static auto pickKey(const mrs::Id& id,const Event& event){
        return std::tuple{std::string_view(id.value),event.start,event.lane};
    }
    bool inGroup(const mrs::Id& id,const Event& event) const{
        const auto& picks=groupPlan?groupPlan->picks:group;
        const auto key=pickKey(id,event);
        const auto it=std::ranges::lower_bound(picks,key,{},[](const Pick& p){return pickKey(p.clip,p.event);});
        return it!=picks.end()&&it->clip==id&&it->event==event;
    }
    std::vector<std::string> names() const{
        const auto p=owner.project();
        const auto it=std::ranges::find(p->tracks,roll.trackId(),&mrs::Track::id);
        return it==p->tracks.end()?std::vector<std::string>{}:it->articulation_lane_names;
    }
    void finishName(bool commit){
        if(editing<0)return;
        const int index=std::exchange(editing,-1);
        label.setVisible(false);
        if(!commit||boundClip!=clipId||index>=laneCount())return;
        auto labels=names();
        const auto before=labels;
        if(static_cast<int>(labels.size())<=index)labels.resize(index+1);
        labels[index]=label.getText().trim().toStdString();
        while(!labels.empty()&&labels.back().empty())labels.pop_back();
        if(labels!=before)owner.run([&]{
            owner.app.edit_track_articulations(roll.trackId(),{},0,std::move(labels));
            roll.sync();repaint();
        });
    }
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
        anchor.reset();boxing=resizing=false;original.reset();preview.reset();groupAnchor.reset();groupPlan.reset();copying=false;initialVelocity=0;dial.setVisible(false);repaint();
    }
    static constexpr int rowH=24;
    using Edit=mrs::desktop::Application::ArticulationEdit;
    struct GroupPlan {std::vector<Edit> edits;std::vector<Pick> picks;};
    std::optional<Pick> groupAnchor;
    std::optional<GroupPlan> groupPlan;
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
    int visibleRows() const{return std::min({requestedRows,availableRows,laneCount()});}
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
            auto labels=names();
            if(delta<0&&active<static_cast<int>(labels.size()))labels.erase(labels.begin()+active);
            owner.app.edit_track_articulations(roll.trackId(),std::move(edits),count,std::move(labels));
            if(delta<0&&active<static_cast<int>(choices.size()))choices.erase(choices.begin()+active);
            expanded=true;fold.setButtonText(artText("− Артикуляции"));
            group.clear();selection.reset();roll.sync();focusLane(delta>0?count-1:active);getParentComponent()->resized();update();
        });
    }
    std::optional<Event> original,preview;
    std::shared_ptr<const mrs::Project> source;
    int grab{};
    static constexpr int grip=5,header=24+grip;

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
    const mrs::Clip* clipAtTick(Tick at) const{
        for(auto it=roll.contextClips.rbegin();it!=roll.contextClips.rend();++it)
            if(at>=it->midi->start&&at<it->midi->start+it->midi->length)return &*it;
        return nullptr;
    }
    Tick tick(const mrs::MidiClip& c,int px,bool end=false,bool freeResize=false,bool forceSnap=false) const{
        auto raw=static_cast<Tick>(std::llround((px+view.getViewPositionX()-roll.railWidth())/roll.beatWidth*mrs::ppq));
        if(forceSnap||(roll.snapGrid&&!freeResize))raw=roll.snapTime(raw);
        return c.source_offset+std::clamp<Tick>(raw-c.start,0,c.length-(end?0:1));
    }
    void submit(std::optional<Event> old,std::optional<Event> next,mrs::Id dest={},bool preserveRequestedLength=false){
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
            if(next){
                // An insertion at a clip edge may be shortened: do not replace
                // the requested duration with that clipped length.
                remember(*next,!preserveRequestedLength);
                if(!old||old->row!=next->row||old->lane!=next->lane||old->length!=next->length||old->velocity!=next->velocity){
                    active=next->lane;choice()=next->row;
                }
            }
            group.clear();selectedClip=dest;selection=next;roll.sync();
        });
    }
    void chooseVariation(const std::string& id,std::optional<Event> old={}){
        choice()=id;
        if(old){
            auto changed=*old;
            if(changed.row!=id)changed.velocity=0;
            changed.row=id;submit(old,changed);
        }
        update();
    }
    void assignNotes(const std::string& row){
        std::vector<Edit> edits;
        for(const auto& item:roll.contextClips){
            const auto& c=*item.midi;
            Tick first=c.source_offset+c.length,last=c.source_offset;
            for(const auto& n:c.notes)if(roll.selected.contains(n.id.value)&&roll.noteDisplayedIn(n,c)){
                first=std::min(first,std::max(n.start,c.source_offset));
                last=std::max(last,std::min(n.start+n.length,c.source_offset+c.length));
            }
            if(first>=last)continue;
            auto events=c.articulations;
            std::erase_if(events,[&](const Event& ev){return ev.start==first&&ev.lane==active;});
            events.push_back({first,last-first,row,active});
            edits.push_back({item.id,std::move(events)});
        }
        if(!edits.empty())owner.run([&]{
            owner.app.edit_track_articulations(roll.trackId(),std::move(edits));
            choice()=row;laneChoice(active).velocities[row]=0;group.clear();selection.reset();roll.sync();update();
        });
    }
    void insertAt(const mrs::Id& dest,Tick at,const std::string& row){
        const auto* c=midi(dest);
        if(!c||row.empty()||at<c->source_offset||at>=c->source_offset+c->length)return;
        const auto& state=laneChoice(active);
        const auto length=state.lengths.contains(row)?state.lengths.at(row):mrs::ppq;
        const auto* map=binding(*owner.project());
        if(!map)return;
        const auto rowDefinition=std::ranges::find(map->rows,row,&mrs::Articulation::id);
        if(rowDefinition==map->rows.end())return;
        const int velocity=rowDefinition->momentary&&state.velocities.contains(row)?state.velocities.at(row):0;
        submit({},Event{at,std::min<Tick>(length,c->source_offset+c->length-at),row,active,velocity},dest,true);
    }
    static constexpr int rowBase=100;
    void addRows(juce::PopupMenu& popup,const mrs::ArticulationMap& map,const std::string& current){
        int n=rowBase;
        for(const auto& r:map.rows){
            const auto ink=juce::Colour(0xff000000u|r.rgb);
            juce::Image icon(juce::Image::ARGB,14,14,true);
            juce::Graphics g(icon);g.setColour(ink);g.fillRoundedRectangle(1.f,1.f,12.f,12.f,2.f);
            popup.addItem(++n,juce::String(r.name)+artText("  ·  ")+juce::String(r.pitch),true,current==r.id,icon);
        }
    }
    PianoRoll::MenuHandler noteMenu(juce::PopupMenu& parent){
        const auto p=owner.project();
        const auto* map=binding(*p);
        if(!map||roll.selected.empty()||clipId.value.empty())return {};
        juce::PopupMenu sub;sub.setLookAndFeel(&owner.theme);
        addRows(sub,*map,choice());
        parent.addSubMenu(artText("Артикуляции"),sub);
        parent.addSeparator();
        return [safe=juce::Component::SafePointer<ArticulationLane>(this),p,map,clip=clipId,lane=active,notes=roll.selected](int result){
            if(!safe||safe->owner.project()!=p||safe->clipId!=clip||safe->active!=lane||safe->roll.selected!=notes)return;
            if(result>rowBase&&result<=rowBase+static_cast<int>(map->rows.size()))
                safe->assignNotes(map->rows[static_cast<std::size_t>(result-rowBase-1)].id);
        };
    }
    // The full selection is edited in one existing track-articulation transaction.
    template<class Change> bool changeSelected(const std::vector<Pick>& picks,Change change){
        if(picks.empty())return false;
        auto changed=picks;std::vector<Edit> edits;
        for(auto& pick:changed){
            const auto* c=midi(pick.clip);if(!c)return false;
            auto at=std::ranges::find(edits,pick.clip,&Edit::clip);
            if(at==edits.end()){edits.push_back({pick.clip,c->articulations});at=std::prev(edits.end());}
            auto event=std::ranges::find(at->events,pick.event);if(event==at->events.end())return false;
            change(*event);pick.event=*event;
        }
        bool committed=false;
        owner.run([&]{
            owner.app.edit_track_articulations(roll.trackId(),std::move(edits));
            if(changed.size()==1){selectedClip=changed.front().clip;selection=changed.front().event;group.clear();}
            else{group=std::move(changed);selection.reset();}
            roll.sync();update();repaint();committed=true;
        });return committed;
    }
    PianoRoll::MenuHandler laneMenu(juce::PopupMenu& popup,std::optional<Event> old,std::optional<Tick> at){
        source=owner.project();
        const auto* map=binding(*source);
        if(!map)return {};
        auto picks=group;if(picks.empty()&&old)picks.push_back({selectedClip,*old});
        addRows(popup,*map,old?old->row:choice());
        const auto found=old?std::ranges::find(map->rows,old->row,&mrs::Articulation::id):map->rows.end();
        const auto color=std::make_shared<std::uint32_t>(old?old->color.value_or(found==map->rows.end()?0x414c58u:found->rgb):0x414c58u);
        if(old){
            popup.addSeparator();
            if(std::ranges::any_of(picks,[](const Pick& pick){return pick.event.velocity!=0;}))popup.addItem(1001,artText("Вернуть Velocity карты"));
            popup.addItem(1000,artText("Удалить выделенные блоки"));
            popup.addItem(1002,artText("Дублировать (D)"));
            popup.addItem(1003,artText("Цвет карты"));
            auto palette=std::make_unique<MenuColourPalette>(owner.theme,*color,color,false,owner.assetSkin()!=nullptr);
            popup.addCustomItem(1004,std::move(palette),nullptr,"Articulation colors");
        }
        return [safe=juce::Component::SafePointer<ArticulationLane>(this),old,at,
            p=source,clip=clipId,target=selectedClip,map,lane=active,picks,color](int result){
            if(!safe||!result||safe->active!=lane||safe->clipId!=clip||safe->selectedClip!=target||p!=safe->owner.project())return;
            safe->source=p;
            if(result==1001&&old){if(!safe->changeSelected(picks,[](Event& ev){ev.velocity=0;}))return;for(const auto& pick:picks){auto ev=pick.event;ev.velocity=0;safe->remember(ev);}return;}
            if(result==1000){safe->editSelection(false);return;}
            if(result==1002){safe->editSelection(true);return;}
            if(result==1003||result==1004){safe->changeSelected(picks,[&](Event& ev){ev.color=result==1003?std::nullopt:std::optional<std::uint32_t>{*color};});return;}
            if(result<=rowBase||result>rowBase+static_cast<int>(map->rows.size()))return;
            const auto& row=map->rows[static_cast<std::size_t>(result-rowBase-1)].id;
            if(at)safe->insertAt(target,*at,row);
            else if(picks.size()>1){
                if(!safe->changeSelected(picks,[&](Event& ev){if(ev.row!=row){ev.row=row;ev.velocity=0;}}))return;
                for(auto pick:picks){if(pick.event.row!=row){pick.event.row=row;pick.event.velocity=0;}safe->remember(pick.event);safe->laneChoice(pick.event.lane).row=row;}
            }else safe->chooseVariation(row,old);
        };
    }
    void menu(juce::PopupMenu::Options options,std::optional<Event> old={},std::optional<Tick> at={}){
        juce::PopupMenu popup;popup.setLookAndFeel(&owner.theme);
        if(auto handle=laneMenu(popup,old,at))popup.showMenuAsync(options,std::move(handle));
    }
    int laneAt(int y) const{return std::clamp(firstLane+(y-header)/rowH,0,laneCount()-1);}
    int blockEnd(const mrs::MidiClip& c,const Event& ev) const{return std::min(timelineX(c.start+c.length),std::max(x(c,ev.start)+7,x(c,ev.start+ev.length)));}
public:
    void install(juce::Component& side){
        roll.addArticulationMenu=[this](juce::PopupMenu& parent){return noteMenu(parent);};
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
        if(e.mods.isShiftDown()||std::abs(w.deltaX)>std::abs(w.deltaY)){
            cancel();roll.mouseWheelMove(e.getEventRelativeTo(&roll),w);return;
        }
        if(expanded&&laneCount()>visibleRows()&&w.deltaY!=0){
            finishName(true);
            firstLane=std::clamp(firstLane+(w.deltaY<0?1:-1),0,laneCount()-visibleRows());
            active=std::clamp(active,firstLane,firstLane+visibleRows()-1);update();
        }else juce::Component::mouseWheelMove(e,w);
    }
    ArticulationLane(Desktop& d,PianoRoll& r,juce::Viewport& v,mrs::Id& id):owner(d),roll(r),view(v),clipId(id){
        setComponentID("articulation-lane");setWantsKeyboardFocus(true);
        setTooltip(artText("Щелчок — поставить блок, Двойной щелчок — удалить, ПКМ — выбрать артикуляцию. Края — длина, Shift — без привязки, D — дубликат, Alt + перетаскивание — копия. Ctrl + Shift + ЛКМ вверх/вниз — Velocity Momentary."));
        addAndMakeVisible(fold);addAndMakeVisible(plus);addAndMakeVisible(minus);
        addChildComponent(label);label.setComponentID("art-lane-name");
        label.setInputRestrictions(64);
        label.onReturnKey=[this]{finishName(true);if(isShowing())grabKeyboardFocus();};
        label.onEscapeKey=[this]{finishName(false);if(isShowing())grabKeyboardFocus();};
        label.onFocusLost=[this]{finishName(true);};
        plus.setComponentID("art-add-lane");minus.setComponentID("art-remove-lane");
        plus.setTooltip(artText("Добавить ряд"));minus.setTooltip(artText("Удалить выбранный пустой ряд"));
        plus.onClick=[this]{changeCount(1);};minus.onClick=[this]{changeCount(-1);};
        fold.onClick=[this]{
            expanded=!expanded;fold.setButtonText(expanded?juce::String::fromUTF8("− Артикуляции"):juce::String::fromUTF8("+ Артикуляции"));
            getParentComponent()->resized();
        };
    }
    void limitHeight(int pixels){
        availableRows=std::max(1,(pixels-header)/rowH);
        focusLane(active);
    }
    int height() const{return !owner.standaloneLive&&binding(*owner.project())&&!clipId.value.empty()?(expanded?header+visibleRows()*rowH:24):0;}
    void update(){
        if(owner.standaloneLive)return;
        const auto p=owner.project();const auto* map=binding(*p);
        const auto track=std::ranges::find(p->tracks,roll.trackId(),&mrs::Track::id);
        const bool available=track!=p->tracks.end()&&track->kind==mrs::TrackKind::instrument&&!p->freeze_for(track->id);
        picker.bind(available?&*track:nullptr);picker.setEnabled(available&&!owner.app.recording());
        edit.setEnabled(picker.isEnabled());variation.setEnabled(map!=nullptr);
        if(boundClip!=clipId){finishName(false);cancel();boundClip=clipId;active=firstLane=0;group.clear();selection.reset();}
        if(choiceTrack!=roll.trackId()||!map||choiceMap!=map->name){
            choiceTrack=roll.trackId();choiceMap=map?map->name:"";
            choices.clear();
        }
        if(!map){finishName(false);variation.setButtonText(artText("Выберите карту"));variation.removeColour(juce::TextButton::buttonColourId);return;}
        focusLane(active);
        if(choice().empty()){
            Tick latest=-1;
            const Event* previous=nullptr;
            for(const auto& item:roll.contextClips){
                const auto& c=*item.midi;
                for(const auto& event:c.articulations){
                    const Tick at=c.start+event.start-c.source_offset;
                    if(event.lane==active&&at>latest){latest=at;previous=&event;}
                }
            }
            if(previous){choice()=previous->row;remember(*previous);}
        }
        auto current=std::ranges::find(map->rows,choice(),&mrs::Articulation::id);
        if(current==map->rows.end())current=std::ranges::find(map->rows,map->default_id,&mrs::Articulation::id);
        if(current==map->rows.end())current=map->rows.begin();
        choice()=current->id;
        variation.setButtonText(juce::String(current->name)+"  "+juce::String(current->pitch)+artText(" ▾"));
        variation.setColour(juce::TextButton::buttonColourId,juce::Colour(0xff000000u|current->rgb).darker(.6f));
        plus.setEnabled(laneCount()<mrs::max_articulation_lanes);
        minus.setEnabled(laneCount()>1&&!occupied());
        repaint();
    }
    void resized() override{
        const int top=expanded?grip:0;
        fold.setBounds(0,top,144,24);plus.setBounds(148,top,26,24);minus.setBounds(176,top,26,24);
        minus.setVisible(expanded);
    }
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(studioDialogBackground));
        const auto p=owner.project();const auto* map=binding(*p);
        if(!expanded||!map)return;
        g.setColour(juce::Colour(secondaryText).withAlpha(.6f));
        g.fillRoundedRectangle(getWidth()*.5f-24.f,1.f,48.f,3.f,1.5f);
        const auto labels=names();
        const int left=roll.railWidth();
        g.setColour(juce::Colour(secondaryText));g.setFont(HomeDesign::projectPathFont(10.f));
        if(getWidth()>300)g.drawText(juce::String(map->name)+"   "+juce::String(active+1)+" / "+juce::String(laneCount()),
            208,grip,getWidth()-220,24,juce::Justification::centredRight);
        for(int i=0;i<visibleRows();++i){
            const int y=header+i*rowH;
            g.setColour(juce::Colour(i+firstLane==active?raised:contentSurface));g.fillRect(0,y,getWidth(),rowH-1);
            g.setColour(juce::Colour(i+firstLane==active?accent:secondaryText));
            const int index=firstLane+i;
            const auto title=index<static_cast<int>(labels.size())&&!labels[index].empty()
                ?juce::String::fromUTF8(labels[index].c_str()):juce::String(index+1);
            g.drawText(title,4,y,left-8,rowH,juce::Justification::centredLeft);
        }
        g.reduceClipRegion(left,header,getWidth()-left,getHeight()-header);
        roll.visitLaneGrid(view.getViewPositionX(),getWidth(),[&](int pixel,bool meter,bool bar){
            g.setColour(juce::Colour(meter?(bar?outline:separatorColour):0xff30363c).withMultipliedAlpha(meter||roll.snapGrid?1.f:.55f));
            g.drawVerticalLine(pixel,static_cast<float>(header),static_cast<float>(getHeight()));
        });
        const auto lastLane=firstLane+visibleRows();
        for(const auto& item:roll.contextClips){
            const auto& c=*item.midi;
            const int begin=timelineX(c.start),end=timelineX(c.start+c.length);
            if(end<=left||begin>=getWidth())continue;
            juce::Graphics::ScopedSaveState saved(g);
            g.reduceClipRegion(begin,header,end-begin,getHeight()-header);
            paintClip(g,*map,item,left,end,lastLane);
        }
        if(boxing){
            g.setColour(juce::Colour(accent).withAlpha(.18f));g.fillRect(box);
            g.setColour(juce::Colour(accent));g.drawRect(box);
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
        const std::vector<Event>* eventsPtr=changing?&changed:&c.articulations;
        if(groupPlan){
            const auto planned=std::ranges::find(groupPlan->edits,item.id,&Edit::clip);
            if(planned!=groupPlan->edits.end())eventsPtr=&planned->events;
        }
        const auto& events=*eventsPtr;
        g.setFont(HomeDesign::projectPathFont(10.f));
        std::array<int,mrs::max_articulation_lanes> boundary;
        boundary.fill(end);
        for(auto it=events.rbegin();it!=events.rend();++it){
            if(it->start>=c.source_offset+c.length||it->lane<firstLane||it->lane>=lastLane)continue;
            const auto r=std::ranges::find(map.rows,it->row,&mrs::Articulation::id);
            const bool known=r!=map.rows.end(),moment=known&&r->momentary;
            const auto ink=it->color?juce::Colour(0xff000000u|*it->color):juce::Colour(known?0xff000000u|r->rgb:secondaryText);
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
            if(inGroup(item.id,*it)||
               (selectedClip==item.id&&selection==*it)||(previewClip==item.id&&preview==*it)){g.setColour(juce::Colour(primaryText));g.drawRoundedRectangle(rect.toFloat(),3.f,1.5f);}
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
        setMouseCursor(expanded&&e.y<grip?Cursor::UpDownResizeCursor:!ev?Cursor::NormalCursor:e.mods.isAltDown()?Cursor::CopyingCursor:
            (group.size()>1&&inGroup(item->id,*ev))?Cursor::DraggingHandCursor:
            edgeAt(*item->midi,*ev,e.x)?Cursor::LeftRightResizeCursor:Cursor::DraggingHandCursor);
    }
    void selectBox(juce::Point<int> point){
        boxing=true;
        box=juce::Rectangle<int>(*anchor,point);
        box.setSize(box.getWidth()+1,box.getHeight()+1);
        group.clear();
        const auto area=box.getIntersection(getLocalBounds().withTrimmedTop(header).withTrimmedLeft(roll.railWidth()));
        for(const auto& item:roll.contextClips){
            const auto& c=*item.midi;
            std::array<int,mrs::max_articulation_lanes> boundary;
            boundary.fill(timelineX(c.start+c.length));
            for(auto it=c.articulations.rbegin();it!=c.articulations.rend();++it){
                if(it->lane<firstLane||it->lane>=firstLane+visibleRows()||it->start>=c.source_offset+c.length)continue;
                const int a=x(c,it->start),y=header+(it->lane-firstLane)*rowH;
                const int b=std::min(std::exchange(boundary[it->lane],a),blockEnd(c,*it));
                const auto rect=juce::Rectangle<int>(a,y+2,std::max(1,b-a-1),rowH-5);
                if(b>a&&area.intersects(rect.withLeft(std::max(a,timelineX(c.start)))))group.push_back({item.id,*it});
            }
        }
        std::ranges::sort(group,{},[](const Pick& p){return pickKey(p.clip,p.event);});
        repaint();
    }
    std::optional<GroupPlan> planGroupMove(const mrs::Clip& target,Tick targetTick,int targetLane,bool copy) const{
        if(!groupAnchor||!source||source!=owner.project())return {};
        const auto* origin=midi(groupAnchor->clip);
        if(!origin)return {};
        const Tick shift=target.midi->start+targetTick-target.midi->source_offset-
                         (origin->start+groupAnchor->event.start-origin->source_offset);
        const int laneShift=targetLane-groupAnchor->event.lane;
        if(shift==0&&laneShift==0)return {};
        GroupPlan plan;
        auto editEvents=[&](const mrs::Id& id,const mrs::MidiClip& c)->std::vector<Event>&{
            auto it=std::ranges::find(plan.edits,id,&Edit::clip);
            if(it==plan.edits.end()){plan.edits.push_back({id,c.articulations});return plan.edits.back().events;}
            return it->events;
        };
        // Remove all originals before testing destination collisions. A shift
        // may legitimately land one member at another member's old position.
        for(const auto& pick:group){
            const auto* c=midi(pick.clip);
            if(!c||std::ranges::find(c->articulations,pick.event)==c->articulations.end())return {};
            if(!copy&&!std::erase(editEvents(pick.clip,*c),pick.event))return {};
        }
        for(const auto& pick:group){
            const auto& c=*midi(pick.clip);
            const Tick at=c.start+pick.event.start-c.source_offset+shift;
            const auto* dest=clipAtTick(at);
            if(!dest)return {};
            const auto& d=*dest->midi;
            auto ev=pick.event;
            ev.start=d.source_offset+at-d.start;ev.lane+=laneShift;
            if(ev.lane<0||ev.lane>=laneCount()||ev.length>d.start+d.length-at)return {};
            auto& events=editEvents(dest->id,d);
            if(std::ranges::any_of(events,[&](const Event& other){return other.lane==ev.lane&&other.start==ev.start;}))return {};
            events.push_back(ev);plan.picks.push_back({dest->id,ev});
        }
        for(auto& change:plan.edits)std::ranges::sort(change.events,{},[](const Event& e){return std::pair{e.start,e.lane};});
        std::ranges::sort(plan.picks,{},[](const Pick& p){return pickKey(p.clip,p.event);});
        return plan;
    }
    void editSelection(bool duplicate){
        auto picks=group;
        if(selection)picks.push_back({selectedClip,*selection});
        if(picks.empty())return;
        Tick first=std::numeric_limits<Tick>::max(),last=0;
        for(const auto& pick:picks){
            const auto* c=midi(pick.clip);
            if(!c||std::ranges::find(c->articulations,pick.event)==c->articulations.end())return;
            const auto start=c->start+pick.event.start-c->source_offset;
            first=std::min(first,start);last=std::max(last,start+pick.event.length);
        }
        const auto delta=duplicate?roll.duplicateDelta(first,last,picks.size()):0;
        if(duplicate&&delta<1)return;
        std::vector<Edit> edits;
        for(auto& pick:picks){
            const auto& c=*midi(pick.clip);
            auto it=std::ranges::find(edits,pick.clip,&Edit::clip);
            if(it==edits.end()){
                edits.push_back({pick.clip,c.articulations});
                it=std::prev(edits.end());
            }
            auto& ev=pick.event;
            if(!duplicate){std::erase(it->events,ev);continue;}
            ev.start+=delta;
            if(ev.start<c.source_offset||ev.start+ev.length>c.source_offset+c.length||
               std::ranges::any_of(it->events,[&](const Event& other){return other.lane==ev.lane&&other.start==ev.start;}))return;
            it->events.push_back(ev);
        }
        owner.run([&]{
            owner.app.edit_track_articulations(roll.trackId(),std::move(edits));
            selection.reset();group.clear();
            if(duplicate)group=std::move(picks);
            roll.sync();repaint();
        });
    }
    bool keyPressed(const juce::KeyPress& k) override{
        if(label.isVisible())return false;
        if(k.getKeyCode()==juce::KeyPress::escapeKey){cancel();group.clear();selection.reset();return true;}
        if(original||anchor||resizing||groupAnchor)return true;
        if(!k.getModifiers().isAnyModifierKeyDown()&&(k.isKeyCode('D')||k.isKeyCode(juce::KeyPress::deleteKey)||k.isKeyCode(juce::KeyPress::backspaceKey))){
            editSelection(k.isKeyCode('D'));
            return true;
        }
        return false;
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override{
        if(!expanded||e.y<header||e.mods.isPopupMenu())return;
        if(e.x>=roll.railWidth()){
            const auto [item,found]=hit(e);
            if(!found)return;
            cancel();source=owner.project();selectedClip=item->id;
            submit(*found,{});
            return;
        }
        editing=laneAt(e.y);
        const auto labels=names();
        label.setText(editing<static_cast<int>(labels.size())?juce::String::fromUTF8(labels[editing].c_str()):juce::String(),false);
        label.setBounds(0,header+(editing-firstLane)*rowH,roll.railWidth(),rowH);
        label.setVisible(true);if(isShowing())label.grabKeyboardFocus();label.selectAll();
    }
    void mouseDown(const juce::MouseEvent& e) override{
        finishName(true);cancel();source=owner.project();
        if(expanded&&e.y<grip&&e.mods.isLeftButtonDown()){
            resizing=true;resizeOrigin=e.getScreenPosition().y;resizeRows=visibleRows();return;
        }
        const auto* map=binding(*source);
        if(!expanded||!map||e.y<header)return;
        if(isShowing())grabKeyboardFocus();
        active=laneAt(e.y);
        const auto [item,found]=hit(e);
        const bool velocityGesture=e.mods.isCtrlDown()&&e.mods.isShiftDown()&&e.mods.isLeftButtonDown();
        if(found&&inGroup(item->id,*found)&&e.mods.isPopupMenu()){
            selection.reset();selectedClip=previewClip=item->id;update();
            menu(studioPopupOptions(this,e.getScreenPosition()),*found);return;
        }
        if(found&&group.size()>1&&inGroup(item->id,*found)&&e.mods.isLeftButtonDown()&&!e.mods.isPopupMenu()&&!velocityGesture){
            selection.reset();update();
            groupAnchor=Pick{item->id,*found};
            grab=e.x-x(*item->midi,found->start);copying=e.mods.isAltDown();
            return;
        }
        group.clear();selection.reset();update();
        if(e.x<roll.railWidth())return;
        if(!found&&e.mods.isLeftButtonDown()&&!e.mods.isAltDown()&&!e.mods.isPopupMenu()&&
           !(e.mods.isCtrlDown()&&e.mods.isShiftDown())){
            anchor=e.getPosition();return;
        }
        if(!item)return;
        selectedClip=previewClip=item->id;
        const auto& c=*item->midi;
        if(!found&&e.mods.isPopupMenu()){
            menu(studioPopupOptions(this,e.getScreenPosition()),{},tick(c,e.x,false,false,true));
            return;
        }
        if(found){
            const auto event=*found;
            selection=event;remember(event);update();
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
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(resizing){
            requestedRows=std::clamp(resizeRows+juce::roundToInt((resizeOrigin-e.getScreenPosition().y)/float(rowH)),1,availableRows);
            getParentComponent()->resized();update();return;
        }
        if(anchor){
            if(boxing||e.mouseWasDraggedSinceMouseDown())selectBox(e.getPosition());
            return;
        }
        if(groupAnchor){
            if(source!=owner.project()){cancel();return;}
            if(!e.mouseWasDraggedSinceMouseDown())return;
            groupPlan.reset();
            if(const auto* target=clipAt(e.x-grab))
                groupPlan=planGroupMove(*target,tick(*target->midi,e.x-grab,false,e.mods.isShiftDown()),laneAt(e.y),copying);
            repaint();return;
        }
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
        if(anchor){
            const auto point=*anchor;
            const bool insert=!boxing&&source==owner.project();
            cancel();
            const auto* item=clipAt(point.x);
            if(insert&&item)insertAt(item->id,tick(*item->midi,point.x),choice());
            return;
        }
        if(groupAnchor){
            auto plan=std::move(groupPlan);cancel();
            if(plan&&source==owner.project())owner.run([&]{
                owner.app.edit_track_articulations(roll.trackId(),std::move(plan->edits));
                selection.reset();group=std::move(plan->picks);roll.sync();repaint();
            });
            return;
        }
        const auto old=original,next=preview;
        const bool copy=copying;cancel();
        if(next&&(next!=old||selectedClip!=previewClip)){
            active=next->lane;submit(copy?std::nullopt:old,next,previewClip);
        }
    }
};
}
