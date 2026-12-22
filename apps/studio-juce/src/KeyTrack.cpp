#include "KeyTrack.h"
#include "Desktop.h"
#include "MeterTrack.h"
#include "TempoTrack.h"
#include "ChordTrack.h"
#include "SectionTrack.h"
#include "MarkerTrack.h"
#include "MusicalLaneControls.h"
#include <algorithm>
namespace ui {
namespace {
constexpr std::array<const char*,12> keyNames{"C","C#","D","Eb","E","F","F#","G","Ab","A","Bb","B"};
}
juce::String keyCaption(const std::optional<mrs::ProjectKey>& key) {
    if(!key)return "Unset";
    return juce::String(keyNames[static_cast<std::size_t>(key->tonic)])+
        (key->mode==mrs::ProjectMode::minor?"m":"");
}
KeyTrack::KeyTrack(Desktop& d,Arrangement& a):owner(d),arrangement(a) {
    setWantsKeyboardFocus(true);setTitle("Key Track");
    setDescription("Double/right click to edit; drag to move between bars. Backspace removes. Bar 1 stays.");
    addAndMakeVisible(list);addAndMakeVisible(add);
    list.setTitle("Key points");list.setComponentID("key-navigation");
    add.setTooltip("Add key point at playhead bar");
    add.onClick=[this]{owner.run([&]{
        const auto bar=owner.app.musical().state().transport.musical.bar;
        const auto& keys=owner.project()->keys;
        const auto at=std::ranges::find(keys,bar,&mrs::KeyPoint::bar);
        edit(at==keys.end()?std::optional<mrs::KeyPoint>{}:*at,bar,&add);
    });};
    list.onChange=[this]{
        const int index=list.getSelectedId()-1;
        restoreMusicalLaneCaption(list);
        const auto project=owner.project();
        if(index<0||index>=static_cast<int>(listed.size())||listed!=project->keys)return;
        owner.run([&]{
            if(owner.busyGesture()||owner.app.recording())throw std::runtime_error("Finish editing or recording before navigating");
            selectOnly();selected=listed[static_cast<std::size_t>(index)].bar;
            const mrs::Timeline time(project->time,project->sample_rate);
            owner.app.seek(time.to_samples(time.to_ticks({*selected,1,0})));
            grabKeyboardFocus();
        });
    };
}
void KeyTrack::resized(){layoutMusicalLaneControls(list,add,getHeight());}
void KeyTrack::selectOnly(){
    arrangement.meters->clearSelection();arrangement.tempos->clearSelection();
    arrangement.sections->clearSelection();arrangement.chords->clearSelection();arrangement.markers->clearSelection();
    owner.selectedClip.reset();owner.selectedClips.clear();
}
void KeyTrack::cancel(){original.reset();preview.reset();store.reset();repaint();}
void KeyTrack::sync(bool replaced){
    const auto p=owner.project();
    if(replaced){selected.reset();cancel();}
    if(original&&(store!=owner.app.services().projects||captured!=p->keys||capturedTime!=p->time||
        zoom!=arrangement.pixelsPerSecond||scroll!=arrangement.horizontal))cancel();
    if(selected&&std::ranges::find(p->keys,*selected,&mrs::KeyPoint::bar)==p->keys.end())selected.reset();
    if(replaced||listed!=p->keys){
        listed=p->keys;list.clear(juce::dontSendNotification);
        int i=0;for(const auto& point:listed)list.addItem("Bar "+juce::String(point.bar)+" / "+keyCaption(point.key),++i);
    }
    add.setEnabled(!owner.app.recording());repaint();
}
void KeyTrack::updateCaption(const mrs::KeyPoint& point){
    const auto& keys=owner.project()->keys;
    const auto next=std::upper_bound(keys.begin(),keys.end(),point.bar,[](auto bar,const auto& item){return bar<item.bar;});
    auto caption=keyCaption(point.key);
    if(next!=keys.end())caption+=juce::String::fromUTF8("  →  ")+keyCaption(next->key);
    updateMusicalLaneCaption(list,caption);
}
float KeyTrack::xAt(std::int64_t bar)const{
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    return static_cast<float>(Arrangement::left+static_cast<double>(time.to_samples(time.to_ticks({bar,1,0})))/p->sample_rate*arrangement.pixelsPerSecond-arrangement.horizontal);
}
std::int64_t KeyTrack::barAt(float x)const{
    const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
    return time.musical_position(time.to_ticks(arrangement.sampleAt(x))).bar;
}
std::optional<mrs::KeyPoint> KeyTrack::pointAt(float x)const{
    if(x<Arrangement::left)return {};
    const auto& points=owner.project()->keys;
    for(std::size_t i=points.size();i>0;--i){
        const auto index=i-1;const auto left=xAt(points[index].bar);
        const auto right=i<points.size()?std::min(left+104.f,xAt(points[i].bar)):left+104.f;
        if(std::abs(x-left)<=6||(x>=left&&x<right))return points[index];
    }
    return {};
}
void KeyTrack::paint(juce::Graphics& g){
    g.fillAll(juce::Colour(arrangementCanvas));g.setColour(juce::Colour(surface));
    g.fillRect(0,0,Arrangement::left,getHeight());g.setFont(Theme::browserFont());
    g.setColour(juce::Colour(primaryText));g.drawText("Key",8,0,60,getHeight(),juce::Justification::centredLeft);
    juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(Arrangement::left,0,std::max(0,getWidth()-Arrangement::left),getHeight());
    arrangement.paintGrid(g,0,static_cast<float>(getHeight()));g.setFont(Theme::browserFont());
    const auto& points=owner.project()->keys;
    for(std::size_t i=0;i<points.size();++i){
        const auto point=preview&&original&&points[i]==*original?*preview:points[i];
        const float x=xAt(point.bar);if(x>getWidth()||x<Arrangement::left-104)continue;
        const float next=i+1<points.size()?xAt(points[i+1].bar):static_cast<float>(getWidth());
        const float width=std::max(0.f,std::min(100.f,next-x-3));
        g.setColour(owner.selectionColour());g.drawVerticalLine(static_cast<int>(x),3,29);
        if(width>8){
            const juce::Rectangle<float> r{x+3,3,width,26};
            drawCard(g,r,selected==points[i].bar?owner.selectionColour():juce::Colour(raised));
            g.setColour(owner.assetSkin()&&selected==points[i].bar?juce::Colour(ConceptSkin::canvas):juce::Colour(primaryText));
            g.drawText(keyCaption(point.key),r.toNearestInt().reduced(5,0),juce::Justification::centredLeft,true);
        }
    }
}
void KeyTrack::edit(std::optional<mrs::KeyPoint> expected,std::int64_t bar,juce::Component* anchor,
                    std::optional<juce::Point<int>> screen){
    cancel();if(anchor!=&owner.projectKeyButton)selectOnly();juce::PopupMenu::dismissAllActiveMenus();
    const auto project=owner.project();const auto projectStore=owner.app.services().projects;
    if(!expected){const auto at=std::ranges::find(project->keys,bar,&mrs::KeyPoint::bar);if(at!=project->keys.end())expected=*at;}
    if(expected)bar=expected->bar;
    const auto current=expected?expected->key:mrs::key_at_bar(*project,bar).key;
    juce::PopupMenu menu;menu.setLookAndFeel(&owner.theme);
    menu.addItem(1,"Unset",true,!current);
    for(int mode=0;mode<2;++mode){
        juce::PopupMenu submenu;
        for(int tonic=0;tonic<12;++tonic){
            const mrs::ProjectKey key{tonic,mode==0?mrs::ProjectMode::major:mrs::ProjectMode::minor};
            submenu.addItem(2+mode*12+tonic,keyCaption(key),true,current==key);
        }
        menu.addSubMenu(mode==0?"Major":"Minor",submenu);
    }
    if(expected&&bar!=1&&anchor!=&owner.projectKeyButton){menu.addSeparator();menu.addItem(26,"Remove key point");}
    juce::Component::SafePointer<KeyTrack> safe(this);
    menu.showMenuAsync(studioPopupOptions(anchor,screen),[safe,projectStore,keys=project->keys,expected,bar,selectLane=anchor!=&owner.projectKeyButton](int result){
        if(!safe||!result)return;
        safe->owner.run([&]{
            if(projectStore!=safe->owner.app.services().projects)throw std::runtime_error("Project changed; reopen the key editor");
            auto values=keys;
            if(expected)std::erase(values,*expected);
            if(result!=26){
                std::optional<mrs::ProjectKey> key;
                if(result>=2&&result<26)key=mrs::ProjectKey{(result-2)%12,result<14?mrs::ProjectMode::major:mrs::ProjectMode::minor};
                values.push_back({bar,key});
                if(selectLane)safe->selected=bar;
            }else safe->selected.reset();
            safe->owner.app.set_keys(keys,std::move(values));
        });
    });
}
void KeyTrack::removeSelected(){
    if(!selected)return;
    if(*selected==1)throw std::invalid_argument("Anchor bar 1 cannot be removed");
    const auto keys=owner.project()->keys;auto values=keys;
    std::erase_if(values,[&](const auto& point){return point.bar==*selected;});
    owner.app.set_keys(keys,std::move(values));selected.reset();
}
void KeyTrack::mouseDown(const juce::MouseEvent& e){
    cancel();selectOnly();grabKeyboardFocus();
    if(e.x<Arrangement::left)return;
    const auto point=pointAt(e.position.x);
    if(e.mods.isPopupMenu()){owner.run([&]{edit(point,barAt(e.position.x),nullptr,e.getScreenPosition());});return;}
    if(!e.mods.isLeftButtonDown())return;
    selected=point?std::optional<std::int64_t>{point->bar}:std::nullopt;
    if(!point||point->bar==1||owner.app.recording()){repaint();return;}
    original=preview=point;captured=owner.project()->keys;capturedTime=owner.project()->time;
    store=owner.app.services().projects;zoom=arrangement.pixelsPerSecond;scroll=arrangement.horizontal;
    dragX=e.position.x;dragBar=barAt(dragX);repaint();
}
void KeyTrack::mouseDrag(const juce::MouseEvent& e){
    sync();if(owner.app.recording()){cancel();return;}if(!original)return;
    auto point=*original;point.bar=std::max<std::int64_t>(2,point.bar+barAt(e.position.x)-dragBar);
    try{const mrs::Timeline time(capturedTime,owner.project()->sample_rate);(void)time.to_ticks({point.bar,1,0});}catch(const std::exception&){return;}
    if(point.bar!=original->bar&&std::ranges::find(captured,point.bar,&mrs::KeyPoint::bar)!=captured.end())return;
    preview=point;repaint();
}
void KeyTrack::mouseUp(const juce::MouseEvent& e){
    sync();if(!original)return;
    const auto expected=*original,value=*preview;const auto keys=captured;const auto projectStore=store;
    const bool moved=std::abs(e.position.x-dragX)>=2;cancel();
    if(!moved||value==expected)return;
    owner.run([&]{
        if(projectStore!=owner.app.services().projects)throw std::runtime_error("Project changed; retry key gesture");
        auto values=keys;*std::ranges::find(values,expected)=value;
        owner.app.set_keys(keys,std::move(values));selected=value.bar;
    });
}
void KeyTrack::mouseDoubleClick(const juce::MouseEvent& e){
    if(e.mods.isLeftButtonDown()&&e.x>=Arrangement::left)owner.run([&]{edit(pointAt(e.position.x),barAt(e.position.x),nullptr,e.getScreenPosition());});
}
bool KeyTrack::keyPressed(const juce::KeyPress& key){
    if(key.getKeyCode()==juce::KeyPress::escapeKey){cancel();return true;}
    if(original)return true;
    if(!key.getModifiers().isAnyModifierKeyDown()&&(key.getKeyCode()==juce::KeyPress::backspaceKey||key.getKeyCode()==juce::KeyPress::deleteKey)){
        owner.run([&]{removeSelected();});return true;
    }
    return owner.workspaceShortcut(key);
}
}
